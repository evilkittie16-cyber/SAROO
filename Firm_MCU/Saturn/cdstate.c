
/*
 * [CDSTATE] The emulated CD drive's state in a save state
 * (tools/saturn_os/debug/CD-STATE-DESIGN.md).
 *
 * SSCMD_CDSAVE writes the whole drive into a file at an offset: its buffer
 * (each sector held, with its FAD and subheader), filters, partitions,
 * sector lengths, play range and position, the CD block file system's
 * directory, HIRQ. SSCMD_CDLOAD reads it back and puts the drive as it
 * was, playing again if it was playing. The record never goes through the
 * FIFO: the STM32 reads and writes the file itself.
 *
 * Request payload (as FILERD's): offset (-1: the end of the file), max
 * size / size (0: any), flags (unused, 0), all big-endian, then the file
 * name. Answer: blk_end(retv, bytes), retv 0 or < 0:
 *   -1 bad request, -2 another disc or firmware / not a CD state,
 *   -3 the drive didn't pause, -4 file error, -5 bigger than max size.
 *
 * Only the debugger calls these, with the game stopped and no CD transfer
 * open (refused then with SS_ARG 0xA55A, as the file calls are).
 *
 * The record is the STM32's own: the cdb fields as they are in memory, so a
 * record is only taken back by firmware with the same CDBLOCK layout (its
 * size is in the header). After CDST_HDR, each block in partition order
 * (order[]): its first 12 bytes (size, fad, cn, fn, sm, ci) and 2352 bytes
 * of data.
 */

#include <stddef.h>
#include "main.h"
#include "ff.h"
#include "cdc.h"

// run once per save or load: as small as it can be (ITCM is 64 KB)
#pragma clang attribute push (__attribute__((minsize)), apply_to = function)

void append_block(PARTITION *part, BLOCK *block);	// saturn_cdc.c
int  blk_recv_req(u8 *buf, int max);			// ssblock.c
void blk_turn(void);

#define CDST_MAGIC   0x54534443		// 'CDST'
#define CDST_VERSION 1

#define OFS(f) ((u16)offsetof(CDBLOCK, f))

// the cdb fields saved, as byte ranges [from, to)
static const u16 cds_rng[][2] = {
	{ OFS(cddev_filter), OFS(part) },		// cddev_filter, auth, filter[]
	{ OFS(fad),          OFS(trans_type) },		// fad, status ... iflag
	{ OFS(last_buffer),  OFS(FINFO) },		// last_buffer, sector lengths, file system, fi[]
	{ OFS(scan_dir),     OFS(scan_dir)+1 },
	{ OFS(play_type),    OFS(play_track) },		// play_type ... max_repeat
};
#define NRNG (sizeof(cds_rng)/sizeof(cds_rng[0]))
#define RNG_BYTES ( (OFS(part)-OFS(cddev_filter)) + (OFS(trans_type)-OFS(fad)) \
                  + (OFS(FINFO)-OFS(last_buffer)) + 1 + (OFS(play_track)-OFS(play_type)) )

typedef struct {
	u32 magic;
	u32 version;
	u32 layout;		// sizeof(CDBLOCK)
	u32 total;		// bytes, blocks included
	u32 disc;		// TOC checksum
	u32 nblk;
	s32 play_track;		// index in cdb.tracks, -1: none
	s32 play_type;		// as before the pause for the save
	u16 hirq;
	u8  status;		// as before the pause
	u8  pad;
	s32 psize[MAX_SELECTORS];
	u8  pnum[MAX_SELECTORS];
	u8  order[MAX_BLOCKS];	// block indices, partition 0's first
	u8  cdb[(RNG_BYTES+3)&~3];
} CDST_HDR;

#define BLK_META 12
#define BLK_REC  (BLK_META+2352)

// REQ_BUF (SRAM3, 34 KB): the request at 0, the header at 0x100, blocks
// staged after it, so the card is read and written in big pieces
#define REQ_BUF   ((u8*)REQBUF_ADDR)
#define HDR       ((CDST_HDR*)(REQBUF_ADDR+0x100))
#define STAGE     ((u8*)(REQBUF_ADDR+0x1300))
#define STAGE_N   ((REQBUF_SIZE-0x1300)/BLK_REC)

typedef char cdst_hdr_fits[(sizeof(CDST_HDR)<=0x1200)? 1: -1];
typedef char cdst_meta[(offsetof(BLOCK, next)==BLK_META)? 1: -1];

static u32 get_be32(u8 *p)
{
	return (p[0]<<24) | (p[1]<<16) | (p[2]<<8) | p[3];
}

static u32 disc_sum(void)
{
	u32 s = cdb.track_num;
	int i;
	if(cdb.TOC){
		for(i=0; i<102; i++)
			s = s*31 + cdb.TOC[i];
	}
	return s;
}

// the cdb ranges to (dir 0) or from (dir 1) the header
static void cds_copy(CDST_HDR *h, int dir)
{
	u8 *p = h->cdb;
	int i;
	for(i=0; i<NRNG; i++){
		int n = cds_rng[i][1]-cds_rng[i][0];
		u8 *c = (u8*)&cdb + cds_rng[i][0];
		if(dir)
			memcpy(c, p, n);
		else
			memcpy(p, c, n);
		p += n;
	}
}

static u8  was_status;	// the drive before the pause
static int was_type;

// the disk task stopped between two sectors (as LOADDISC stops it); the
// drive as it was before, in was_type/was_status
static int cds_pause(void)
{
	int t;
	// (the RTX tick is 10 ms: osDelay(1) = 10 ms, wait_pause_ok() up to 20 ms;
	// both limits are about 2 s, not the 20 s the old 1 ms-tick counts gave)
	for(t=0; t<200 && cdb.play_type==PLAYTYPE_DIR; t++)
		osDelay(1);
	if(cdb.play_type==PLAYTYPE_DIR)
		return -3;
	// noted here, after any directory read has ended (noted before, a
	// finished one came back as a status still BUSY/PLAY)
	was_status = cdb.status;
	was_type = cdb.play_type;
	if(cdb.play_type){
		cdb.pause_request = 1;
		cdb.play_wait = 0;
		disk_task_wakeup();
		for(t=0; t<100 && cdb.pause_request; t++)
			wait_pause_ok();
		if(cdb.pause_request){
			cdb.pause_request = 0;
			return -3;
		}
		// the play reached its end (and stopped by itself) before the pause
		// was taken: not playing
		if(cdb.fad>=cdb.play_fad_end)
			was_type = 0;
	}
	return 0;
}

// the disk task as h has it: playing again if it was
static void cds_resume(CDST_HDR *h)
{
	int irqs = disable_irq();
	cdb.status = h->status;
	cdb.pause_request = 0;
	cdb.play_type = 0;
	if(h->play_type){
		// the track by its index; none (a repeat had just gone back to the
		// start when the pause came): found from the FAD, as get_sector does
		int t = h->play_track;
		if(t<0 || t>=cdb.track_num)
			t = fad_to_track(cdb.fad)-1;
		if(t>=0 && t<cdb.track_num){
			cdb.play_track = &cdb.tracks[t];
			cdb.play_type = h->play_type;
		}
	}
	restore_irq(irqs);
	if(cdb.play_type)
		disk_task_wakeup();
	set_report(cdb.status);
}

// h holds the drive as it was before the pause: it goes on unchanged
static void cds_cancel(CDST_HDR *h)
{
	h->play_type = was_type;
	h->status = (was_type)? was_status : cdb.status;
	h->play_track = (cdb.play_track && cdb.tracks)? (cdb.play_track-cdb.tracks) : -1;
}

// the request; the drive paused, the file open (fs locked). Returns 0, or
// retv (the answer sent, the drive going on).
static int cds_open(FIL *fp, int write, int *offset, int *size)
{
	int retv;

	if(cdb.trans_type){
		SS_ARG = 0xA55A;	// a transfer open: the FIFO is the game's
		return 0xA55A;
	}
	retv = blk_recv_req(REQ_BUF, 0x80);
	blk_turn();
	if(retv<16){
		blk_end(-1, 0);
		return -1;
	}
	*offset = get_be32(REQ_BUF+0);
	*size   = get_be32(REQ_BUF+4);
	REQ_BUF[0x7f] = 0;

	if(cds_pause()){
		blk_end(-3, 0);
		return -3;
	}
	fs_lock();
	retv = f_open(fp, (char*)(REQ_BUF+12), write? (FA_OPEN_ALWAYS|FA_WRITE) : FA_READ);
	if(retv==FR_OK){
		if(*offset<0)
			*offset = f_size(fp);
		f_lseek(fp, *offset);
		return 0;
	}
	fs_unlock();
	cds_cancel(HDR);
	cds_resume(HDR);
	blk_end(-4, 0);
	return -4;
}

int cdstate_save(void)
{
	CDST_HDR *h = HDR;
	FIL fp;
	u32 wsize;
	int offset, max, i, p, n, retv, total = 0;

	retv = cds_open(&fp, 1, &offset, &max);
	if(retv)
		return retv;

	memset(h, 0, sizeof(CDST_HDR));
	h->magic = CDST_MAGIC;
	h->version = CDST_VERSION;
	h->layout = sizeof(CDBLOCK);
	h->disc = disc_sum();
	// the pause cleared play_type and set PAUSE: as they were before it
	cds_cancel(h);
	h->hirq = HIRQ;
	cds_copy(h, 0);

	n = 0;
	for(p=0; p<MAX_SELECTORS; p++){
		BLOCK *b = cdb.part[p].head;
		h->psize[p] = cdb.part[p].size;
		for(i=0; i<cdb.part[p].numblocks && b && n<MAX_BLOCKS; i++){
			h->order[n++] = b-cdb.block;
			b = b->next;
		}
		h->pnum[p] = i;
	}
	h->nblk = n;
	h->total = sizeof(CDST_HDR) + n*BLK_REC;

	if(max>0 && h->total>(u32)max){
		retv = -5;
	}else{
		retv = f_write(&fp, h, sizeof(CDST_HDR), &wsize);
		total = wsize;
		if(wsize!=sizeof(CDST_HDR))
			retv = FR_DENIED;	// the card full: not a short record taken as one
		for(i=0; retv==FR_OK && i<n; ){
			int k;
			u8 *s = STAGE;
			for(k=0; k<STAGE_N && i<n; k++, i++){
				BLOCK *b = &cdb.block[h->order[i]];
				memcpy(s, b, BLK_META);
				memcpy(s+BLK_META, b->data, 2352);
				s += BLK_REC;
			}
			retv = f_write(&fp, STAGE, s-STAGE, &wsize);
			total += wsize;
			if(wsize!=(u32)(s-STAGE))
				retv = FR_DENIED;
		}
		retv = (retv==FR_OK)? 0 : -4;
	}
	if(f_close(&fp)!=FR_OK && retv==0)
		retv = -4;		// (it writes the file's size and the last data)
	fs_unlock();

	cds_resume(h);
	SSLOG(_INFO, "\nCDSAVE: retv=%d blocks=%d size=%08x\n", retv, n, total);
	blk_end(retv, total);
	return retv;
}

int cdstate_load(void)
{
	CDST_HDR *h = HDR;
	FIL fp;
	u32 rsize;
	int offset, size, i, j, p, n, retv;

	retv = cds_open(&fp, 0, &offset, &size);
	if(retv)
		return retv;

	retv = f_read(&fp, h, sizeof(CDST_HDR), &rsize);
	n = h->nblk;
	for(p=0, i=0; p<MAX_SELECTORS; p++)
		i += h->pnum[p];
	for(p=0; p<n && p<MAX_BLOCKS && h->order[p]<MAX_BLOCKS; p++)
		;
	if(retv!=FR_OK || rsize!=sizeof(CDST_HDR) || h->magic!=CDST_MAGIC || h->version!=CDST_VERSION
	   || h->layout!=sizeof(CDBLOCK) || h->disc!=disc_sum() || n>MAX_BLOCKS || i!=n || p!=n
	   || h->total!=sizeof(CDST_HDR)+n*BLK_REC || (size>0 && h->total>(u32)size)){
		// nothing changed: the drive goes on as it was
		f_close(&fp);
		fs_unlock();
		cds_cancel(h);
		cds_resume(h);
		blk_end(-2, 0);
		return -2;
	}

	// the buffer emptied, every partition reset
	{
		int irqs = disable_irq();
		cdb.trans_type = 0;
		cdb.cdwnum = 0;
		for(i=0; i<MAX_BLOCKS; i++)
			cdb.block[i].size = -1;
		for(p=0; p<MAX_SELECTORS; p++){
			cdb.part[p].size = -1;
			cdb.part[p].numblocks = 0;
			cdb.part[p].head = NULL;
			cdb.part[p].tail = NULL;
		}
		restore_irq(irqs);
	}

	// the blocks, each into the slot it had (its data pointer stays)
	for(i=0; retv==FR_OK && i<n; ){
		int k, m = (n-i>STAGE_N)? STAGE_N : n-i;
		u8 *s = STAGE;
		retv = f_read(&fp, STAGE, m*BLK_REC, &rsize);
		if(rsize!=(u32)(m*BLK_REC))
			retv = FR_DENIED;
		for(k=0; retv==FR_OK && k<m; k++, i++){
			BLOCK *b = &cdb.block[h->order[i]];
			memcpy(b, s, BLK_META);
			memcpy(b->data, s+BLK_META, 2352);
			s += BLK_REC;
		}
	}
	f_close(&fp);
	fs_unlock();
	retv = (retv==FR_OK)? 0 : -4;

	// linked into their partitions: all of them, or those read
	{
		int irqs = disable_irq();
		cds_copy(h, 1);
		cdb.pause_request = 0;
		cdb.play_type = 0;
		cdb.subrw_wp = 0;
		cdb.subrw_rp = 0;
		for(p=0, j=0; p<MAX_SELECTORS; p++){
			for(n=0; n<h->pnum[p] && j<i; n++, j++)
				append_block(&cdb.part[p], &cdb.block[h->order[j]]);
			cdb.part[p].size = h->psize[p];
			if(retv){
				BLOCK *b;
				cdb.part[p].size = (cdb.part[p].numblocks)? 0 : -1;
				for(b=cdb.part[p].head; b; b=b->next)
					cdb.part[p].size += b->size;
			}
		}
		cdb.block_free = MAX_BLOCKS-j;
		restore_irq(irqs);
	}

	// HIRQ as saved: its bits set, the rest cleared
	HIRQ_CLR = (u16)~h->hirq;
	HIRQ = h->hirq;

	if(retv)
		h->play_type = 0;	// part of the buffer missing: not played on
	cds_resume(h);
	SSLOG(_INFO, "\nCDLOAD: retv=%d blocks=%d\n", retv, i);
	blk_end(retv, h->total);
	return retv;
}

#pragma clang attribute pop