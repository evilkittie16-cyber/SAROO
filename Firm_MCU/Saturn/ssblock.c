
/*
 * [SDRAM_OWN] Phase 2 of the Saturn-owned SDRAM plan: after power-up the
 * STM32 no longer writes the Saturn's SDRAM (except the save area). Results
 * that used to be written into the cart RAM go through the CD data FIFO as
 * blocks; the Saturn copies each block to its address itself.
 *
 * STM32 -> Saturn stream (FIFO direction 0, as for covers):
 *   block:  'B','K',0,0 | dst (big-endian) | len (big-endian) | data, padded to 4
 *   end:    'B','E',0,0 | retv (big-endian) | aux (big-endian)
 * The Saturn reads the CD data port 32 bits at a time, so everything is whole
 * longs. Bytes keep their order in both directions.
 *
 * Saturn -> STM32 request (FIFO direction 1): the Saturn writes SS_ARG=0 and
 * the command; the STM32 turns the FIFO round, writes SS_ARG=0x5AA5, and the
 * Saturn writes a long with the payload length followed by the payload.
 */

#include "main.h"
#include "ff.h"
#include "cdc.h"

// [CDSTATE] built for size: these wait on the FIFO and the card anyway, and
// ITCM (64 KB) is full
#pragma clang attribute push (__attribute__((minsize)), apply_to = function)

int cover_fifo_push(u8 *p, int n);	// saturn_utils.c

static void put_be32(u8 *p, u32 v)
{
	p[0] = v>>24; p[1] = v>>16; p[2] = v>>8; p[3] = v;
}

static int blk_hdr(u8 t, u32 a, u32 b)
{
	u8 h[12];
	h[0] = 'B'; h[1] = t; h[2] = 0; h[3] = 0;
	put_be32(h+4, a);
	put_be32(h+8, b);
	return cover_fifo_push(h, 12);
}

// FIFO: STM32 -> Saturn, data interrupt off, empty
void blk_begin(void)
{
	int key = disable_irq();
	ST_CTRL &= ~(STIRQ_DAT|0x0200);
	ST_CTRL |=  0x0100;
	ST_CTRL &= ~0x0100;
	restore_irq(key);
	FIFO_RCNT = 0;
}

int blk_put(u32 dst, void *src, int len)
{
	if(len<=0)
		return 0;
	if(blk_hdr('K', dst, len))
		return -1;
	return cover_fifo_push(src, (len+3)&~3);
}

static u8 blk_chunk[2048];

// a block whose data comes from a file: len bytes from the current position
int blk_put_file(u32 dst, FIL *fp, int len)
{
	u32 nread;

	if(len<=0)
		return 0;
	if(blk_hdr('K', dst, len))
		return -1;
	len = (len+3)&~3;
	while(len>0){
		int n = (len>2048)? 2048 : len;
		// [FS_LOCK] FatFs isn't reentrant (one shared sector window): the disk
		// task reads the disc image under fs_lock while this waits on the card.
		// Locked per chunk, not across the FIFO push, so CD audio keeps playing.
		fs_lock();
		if(f_read(fp, blk_chunk, n, &nread)!=FR_OK)
			nread = 0;
		fs_unlock();
		if(nread<n)
			memset(blk_chunk+nread, 0, n-nread);
		if(cover_fifo_push(blk_chunk, n))
			return -1;
		len -= n;
	}
	return 0;
}

int blk_end(int retv, int aux)
{
	return blk_hdr('E', retv, aux);
}

// Saturn -> STM32 payload into buf (max bytes). Returns its length, or -1.
int blk_recv_req(u8 *buf, int max)
{
	int key = disable_irq();
	ST_CTRL &= ~STIRQ_DAT;
	ST_CTRL |=  0x0200;		// FIFO: Saturn -> STM32
	ST_CTRL |=  0x0100;
	ST_CTRL &= ~0x0100;
	restore_irq(key);
	FIFO_RCNT = 0;
	SS_ARG = 0x5AA5;		// the Saturn may send now

	u16 lw[2];
	int got = 0, len = -1, wait = 0, i;
	while(1){
		int avail = FIFO_STAT&0x0fff;
		if(avail&0x0800)
			avail = 2048;
		if(avail==0){
			if(++wait > 4000000)
				return -1;
			continue;
		}
		wait = 0;
		for(i=0; i<avail; i++){
			u16 w = FIFO_DATA;
			if(len<0){
				lw[got++] = w;
				if(got==2){
					// the length long, bytes in Saturn (big-endian) order
					u8 *b = (u8*)lw;
					len = (b[0]<<24) | (b[1]<<16) | (b[2]<<8) | b[3];
					if(len<0 || len>max)
						return -1;
					got = 0;
					if(len==0)
						return 0;
				}
			}else{
				*(u16*)(buf+got) = w;
				got += 2;
				if(got >= ((len+3)&~3))
					return len;
			}
		}
	}
}

// back to STM32 -> Saturn for the answer; SS_ARG != 0x5AA5 tells the Saturn
// the request has been read and it may start reading the answer
void blk_turn(void)
{
	blk_begin();
	SS_ARG = 0x0001;
}

static u32 get_be32(u8 *p)
{
	return (p[0]<<24) | (p[1]<<16) | (p[2]<<8) | p[3];
}

/******************************************************************************/

extern int total_disc;

// the game list: table of string offsets + the strings
int blk_send_imginfo(void)
{
	int i, end = 0x2800;
	int *disc_path = (int*)(IMGINFO_ADDR+4);

	for(i=0; i<total_disc; i++){
		int e = disc_path[i] + strlen((char*)(IMGINFO_ADDR+disc_path[i])) + 1;
		if(e>end)
			end = e;
	}
	if(blk_put(SAT_IMGINFO, (void*)IMGINFO_ADDR, 4+4*total_disc))
		return -1;
	return blk_put(SAT_IMGINFO+0x2800, (void*)(IMGINFO_ADDR+0x2800), end-0x2800);
}

int blk_send_sysinfo(void)
{
	return blk_put(SAT_SYSINFO, (void*)SYSINFO_ADDR, 0x1000);
}

/******************************************************************************/
/* File read/write requests: payload = offset, size, dst/flags (big-endian),  */
/* then the name (zero-terminated); FILEWR: the data follows at +0x80.        */
/******************************************************************************/

#define REQ_BUF  ((u8*)REQBUF_ADDR)

// [PHASE5] A CD data transfer is open: the FIFO belongs to it. Refuse a file
// request (SS_ARG = 0xA55A, no payload taken): the Saturn's read_file /
// write_file return an error instead of mixing the two in the FIFO.
static int blk_file_busy(void)
{
	if(cdb.trans_type==0)
		return 0;
	SS_ARG = 0xA55A;
	return 1;
}

int blk_file_read(void)
{
	FIL fp;
	u32 rsize = 0;
	if(blk_file_busy())
		return 0xA55A;	// the caller puts it in SS_ARG
	int n = blk_recv_req(REQ_BUF, 0x80);
	blk_turn();
	if(n<16){
		blk_end(-1, 0);
		return -1;
	}
	int offset = get_be32(REQ_BUF+0);
	int size   = get_be32(REQ_BUF+4);
	u32 dst    = get_be32(REQ_BUF+8);
	char *name = (char*)(REQ_BUF+12);
	REQ_BUF[0x7f] = 0;

	fs_lock();		// [FS_LOCK] (blk_put_file locks each read itself)
	int retv = f_open(&fp, name, FA_READ);
	if(retv==FR_OK){
		// unsigned: a 2 GB disk image is one past the largest int (it read
		// as negative and every read failed). Files over 4 GB: their first 4 GB.
		FSIZE_t fs64 = f_size(&fp);
		u32 fsize = (fs64>0xffffffffu)? 0xffffffffu : (u32)fs64;
		if((u32)offset>fsize)
			offset = fsize;
		if(size==0 || (u32)size>fsize-(u32)offset)
			size = fsize-(u32)offset;
		f_lseek(&fp, offset);
		fs_unlock();
		retv = blk_put_file(dst, &fp, size)? FR_DISK_ERR : FR_OK;
		rsize = size;
		fs_lock();
		f_close(&fp);
	}
	fs_unlock();
	SSLOG(_INFO, "\nFILERD: retv=%d size=%08x  %s\n", retv, rsize, name);
	blk_end(-retv, rsize);
	return -retv;
}

int blk_file_write(void)
{
	FIL fp;
	u32 wsize = 0;
	if(blk_file_busy())
		return 0xA55A;	// the caller puts it in SS_ARG
	int n = blk_recv_req(REQ_BUF, REQBUF_SIZE);
	blk_turn();
	if(n<0x80){
		blk_end(-1, 0);
		return -1;
	}
	int offset = get_be32(REQ_BUF+0);
	int size   = get_be32(REQ_BUF+4);
	char *name = (char*)(REQ_BUF+12);
	REQ_BUF[0x7f] = 0;
	if(size>n-0x80)
		size = n-0x80;

	int flags = (offset==-1)? FA_CREATE_ALWAYS : FA_OPEN_ALWAYS;
	fs_lock();		// [FS_LOCK] the data is already here: locked throughout
	int retv = f_open(&fp, name, flags|FA_WRITE);
	if(retv==FR_OK){
		if(offset==-2)		// [PHASE5] append
			offset = f_size(&fp);
		else if(offset<0)
			offset = 0;
		f_lseek(&fp, offset);
		retv = f_write(&fp, REQ_BUF+0x80, size, &wsize);
		f_close(&fp);
	}
	fs_unlock();
	SSLOG(_INFO, "\nFILEWR: retv=%d wsize=%08x  %s\n", retv, wsize, name);
	blk_end(-retv, wsize);
	return -retv;
}

// [SDRAM_OWN] step 2: SSAVE / SMEMS. The Saturn sends the save data itself
// (it used to stay in the cart's SDRAM for the STM32 to read). Payload =
// kind, offset, flag, last (big-endian longs) + up to 32KB of data.
// 1: save loads go through the FIFO; 0: the old way, into the cart's SDRAM
// (load_smems in saturn_utils.c looks at it)
int blk_mode = 1;

// Sets SS_ARG itself (the caller only clears SS_CMD).
void blk_save_write(int cmd)
{
	// A CD data transfer is still open: the FIFO belongs to it. Don't touch
	// it; flush the old way (from the cart's SDRAM, where the save also is)
	// and tell the Saturn with SS_ARG = 0xA55A ("done, the old way").
	if(cdb.trans_type){
		int flag = SS_ARG;
		int ob = sdram_bank(SDRAM_BANK_SAROO);	// [PHASE4] save area in bank 2
		if(cmd==SSCMD_SSAVE)
			flush_savefile();
		else
			flush_smems(flag);
		sdram_bank(ob);
		SS_ARG = 0xA55A;
		return;
	}

	int n = blk_recv_req(REQ_BUF, REQBUF_SIZE);
	blk_turn();
	if(n<16){
		blk_end(-1, 0);
		SS_ARG = -1;
		return;
	}
	int retv = save_write_block(cmd, get_be32(REQ_BUF+0), get_be32(REQ_BUF+4),
				get_be32(REQ_BUF+8), get_be32(REQ_BUF+12), REQ_BUF+16, n-16);
	blk_end(retv, 0);
	SS_ARG = retv;
}

// LMEMS. Sets SS_ARG itself.
void blk_load_mems(int id)
{
	int retv;
	if(cdb.trans_type){
		// CD transfer open: load into the cart's SDRAM the old way
		int ob = sdram_bank(SDRAM_BANK_SAROO);	// [PHASE4] save area in bank 2
		blk_mode = 0;
		load_smems(id);
		blk_mode = 1;
		sdram_bank(ob);
		SS_ARG = 0xA55A;
		return;
	}
	blk_begin();
	retv = load_smems(id);
	blk_end(retv, 0);
	SS_ARG = retv;
}

// LSAVE: payload = the game id (as TMPBUFF+0x10 was)
int blk_load_save(void)
{
	int n = blk_recv_req(REQ_BUF, 0x40);
	blk_turn();
	if(n<=0){
		blk_end(-1, 0);
		return -1;
	}
	REQ_BUF[(n<0x3f)? n : 0x3f] = 0;
	int retv = load_savefile((char*)REQ_BUF);
	if(retv==0)
		send_savefile();
	blk_end(retv, 0);
	return retv;
}

#pragma clang attribute pop
