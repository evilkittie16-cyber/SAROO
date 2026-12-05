/*
 * [MENU_WRAM] Helpers used by both the menu (in work RAM) and the resident
 * game-side code (in the cart): moved here unchanged from main.c and
 * sci_shell.c. This file is linked into both images, so each has its own copy
 * and the resident code never calls into the menu (which a game overwrites).
 */

#include <stdarg.h>
#include "main.h"
#include "smpc.h"
#include "vdp2.h"

int gets_from_stm32 = 0;	// was in sci_shell.c

u32 debug_flag;
int bios_type;

/**********************************************************/


u32 BE32(void *ptr)
{
	u8 *b = (u8*)ptr;
	return (b[0]<<24) | (b[1]<<16) | (b[2]<<8) | b[3];
}


u32 LE16(void *ptr)
{
	u8 *b = (u8*)ptr;
	return (b[1]<<8) | b[0];
}


u32 LE32(void *ptr)
{
	u8 *b = (u8*)ptr;
	return (b[3]<<24) | (b[2]<<16) | (b[1]<<8) | b[0];
}

void LE32W(void *ptr, u32 val)
{
	u8 *b = (u8*)ptr;
	b[0] = (val>> 0)&0xff;
	b[1] = (val>> 8)&0xff;
	b[2] = (val>>16)&0xff;
	b[3] = (val>>24)&0xff;
}

/**********************************************************/

int smpc_cmd(int cmd)
{
	printk("SMPC_CMD(%02x) ...\n", cmd);
	// wait busy state
	while(SF&0x01);

	SF = 0x01;
	COMREG = cmd;
	while(SF&0x01);

	printk("    done. SS=%02x\n", SR);
	return SR;
}

/**********************************************************/


void stm32_puts(char *str)
{
	u32 stm32_base = TMPBUFF_ADDR;
	int len;

	len = strlen(str);
	LE32W((void*)(stm32_base+0), len);

	memcpy((void*)stm32_base+0x10, str, len+1);

	SS_CMD = 0x0001;
	while(SS_CMD);
}


/**********************************************************/

/* [PHASE5] Timeouts use the FPGA's free-running 1 us counter (0x2589700C),
   read and never written: the SH-2's free-running timer (FRT) belongs to the
   game or homebrew. The old code reprogrammed the FRT (TCR, FRC, FTCSR) at
   every reset_timer(), so a program calling read_file() through the SAROO
   table lost its own FRT timing. get_timer() = microseconds since the last
   reset_timer(), as before (1 tick = 1 us). */
const int HZ = 1000000;
static u32 timer_base;

static u32 ss_timer_now(void)
{
	u32 h1, h2, l;
	do{		/* the two halves are separate bus reads: retry on a carry */
		/* the 0x258070xx alias: through 0x258970xx (the CD block's register
		   area) the +2 half-word read returns the +0 one (hardware) */
		h1 = REG16(0x2580700c);
		l  = REG16(0x2580700e);
		h2 = REG16(0x2580700c);
	}while(h1!=h2);
	return (h1<<16) | l;
}

void reset_timer(void)
{
	timer_base = ss_timer_now();
}

u32 get_timer(void)
{
	return ss_timer_now() - timer_base;
}


void usleep(u32 us)
{
	u32 start = ss_timer_now();

	if(us==0)
		us = 1;
	while(ss_timer_now()-start < us);
}

void msleep(u32 ms)
{
	u32 start = ss_timer_now();

	if(ms==0)
		ms = 1;
	while(ss_timer_now()-start < ms*1000);
}

/**********************************************************/

// clk = 26874880
// bps = ((clk/32)/n)/(BRR+1)

void sci_init(void)
{
	SCR = 0x00;     /* set TE,RE to 0 */
	SMR = 0x00;     /* set SMR to 8n1 async mode */
//	BRR = 0x15;     /* set BRR to 9600 bps */
//	BRR = 0x01;     /* set BRR to 104980 bps */
	BRR = 0x00;     /* set BRR to 209960 bps */
	SCR = 0xcd;     /* set TIE RIE MPIE TEIE CKE1 CKE0 */
	SCR = 0x31;     /* set TE RE to 1 */

	printk_putc = sci_putc;
}

void sci_putc(int ch)
{
	while((SSR&0x80)==0);
	TDR = ch;
	SSR &= 0x7f;
}

int sci_getc(int timeout)
{
	int ch;

	timeout *= 1500;
	while(timeout){
		if(SSR&0x40){
			ch = RDR;
			SSR &= 0xbf;
			return ch;
		}
		timeout -= 1;
	}

	return -1;
}


/**********************************************************/


void cpu_dmemcpy(void *dst, void *src, int size, int ch)
{
	int chcr = 0x5a11;

	if(((u32)src&0xfff8703f)==0x25800000){
		// CDBLOCK的DATA_PORT
		chcr &= 0xcfff;
	}

	while((CHCR0&0x03)==0x01);
	CHCR0 = 0;
	DMAOR = 1;

	SAR0 = (u32)src;
	DAR0 = (u32)dst;
	TCR0 = (size+3)>>2;
	CHCR0 = chcr;
}

#if 1
void scu_dmemcpy(void *dst, void *src, int size, int ch)
{
	volatile SCUDMA_REG *sdma = (SCUDMA_REG *)(SCU_DMA_BASE+ch*0x20);
	int mask  = 0x0030;
	int maskh = 0x0001;

	if(ch>0){ mask <<= 4; maskh <<= 1; }
	if(ch>1){ mask <<= 4; maskh   = 0; }
	mask |= maskh<<16;
	while(SDSTAT&mask); // 等待传输结束

	sdma->src = (u32)src;
	sdma->dst = (u32)dst;
	sdma->count = size;
	sdma->addv = (((u32)dst&0x00f00000)==0) ? 0x102 : 0x101;
	sdma->mode = 0x07;
	sdma->enable = 0x101;
}

#else

void scu_dmemcpy(void *dst, void *src, int size, int ch)
{
	while(SDSTAT&0x10030); // 等待传输结束

	SD0R = (u32)src;
	SD0W = (u32)dst;
	SD0C = size;
	SD0AD = (((u32)dst&0x00f00000)==0) ? 0x102 : 0x101;
	SD0MD = 0x07;
	SD0EN = 0x101;
}

#endif

/**********************************************************/

/*
 * [SDRAM_OWN] Phase 2: block transfers with the STM32 through the CD data FIFO
 * (Firm_MCU/Saturn/ssblock.c), so the STM32 never writes or reads the cart's
 * SDRAM for the menu's data. STM32 -> Saturn: blocks of 'B','K',0,0 | dst |
 * len | data, ended by 'B','E',0,0 | retv | aux; the Saturn copies each block
 * to its address. Saturn -> STM32: write SS_ARG=0 and the command, wait for
 * SS_ARG=0x5AA5, then send a length long and the payload. The CD data port is
 * always used 32 bits at a time (16-bit reads lost words on hardware).
 */
#define CDC_DPORT32 (*(volatile u32*)0x25818000)

static int blk_fifo_count(void)
{
	int s = SS_STAT;
	return (s&0x0800)? 2048 : (s&0x07ff);
}

/* Receive blocks until the end block. Returns its retv; *aux gets its aux.
   -0x100: nothing came within first_ms (an mcuapp.bin without this protocol),
   -0x101: bad header, -0x102: the data stopped. */
int blk_recv(int first_ms, u32 *aux)
{
	u32 h0, h1, h2, v;
	int ms = first_ms;

	reset_timer();
	while(1){
		while(blk_fifo_count()<6){
			/* [SDRAM_OWN] step 2: done the old way (CD transfer was open) */
			if(SS_CMD==0 && SS_ARG==0xa55a)
				return -0x120;
			if(get_timer()>MS2TICK(ms))
				return -0x100;
		}
		h0 = CDC_DPORT32;
		h1 = CDC_DPORT32;
		h2 = CDC_DPORT32;
		if(h0==0x42450000){		// 'B','E': end
			if(aux)
				*aux = h2;
			return (int)h1;
		}
		if(h0!=0x424b0000)		// 'B','K': data block
			return -0x101;

		u8 *dst = (u8*)h1;
		int len = h2;
		int longs = (len+3)>>2;
		reset_timer();
		while(longs){
			int n = blk_fifo_count()/2;
			if(n==0){
				if(get_timer()>MS2TICK(1000))
					return -0x102;
				continue;
			}
			reset_timer();
			if(n>longs)
				n = longs;
			longs -= n;
			while(n--){
				v = CDC_DPORT32;
				if(len>=4 && ((u32)dst&3)==0){
					*(u32*)dst = v;
					dst += 4;
					len -= 4;
				}else{
					int k;
					for(k=24; k>=0 && len>0; k-=8){
						*dst++ = v>>k;
						len--;
					}
				}
			}
		}
		ms = 1000;
		reset_timer();
	}
}

/* Send len bytes to the STM32 (FIFO already turned round), as whole longs. */
static int blk_send(void *src, int len)
{
	u8 *p = (u8*)src;
	while(len>0){
		u32 v;
		reset_timer();
		while(blk_fifo_count()>2040){
			if(get_timer()>MS2TICK(1000))
				return -1;
		}
		if(((u32)p&3)==0 && len>=4){
			v = *(u32*)p;
		}else{
			v = (p[0]<<24) | ((len>1?p[1]:0)<<16) | ((len>2?p[2]:0)<<8) | (len>3?p[3]:0);
		}
		CDC_DPORT32 = v;
		p += 4;
		len -= 4;
	}
	return 0;
}

/* Pop whatever an earlier transfer left in the FIFO (bounded: in the
   Saturn -> STM32 direction the Saturn's reads don't pop). */
static void blk_drain(void)
{
	int i;
	for(i=0; i<1100 && blk_fifo_count()>=2; i++)
		(void)CDC_DPORT32;
}

/* Wait until the STM32 has read the request and turned the FIFO round. */
static int blk_wait_turn(void)
{
	reset_timer();
	while(SS_ARG==0x5aa5){
		if(get_timer()>MS2TICK(3000))
			return -0x111;
	}
	return 0;
}

static void blk_cmd_done(void)
{
	reset_timer();
	while(SS_CMD && get_timer()<MS2TICK(1000));
}

/**********************************************************/
/* [OS] API level 2: what a program (the OS) needs to list, show and boot the
   games, through the function table (game_load.c res_fill_table). */

/* Lists the games of a category (0 = the first, or all when there are no
   categories) into IMGINFO (CS1 0x24080000, read-only for programs): +0 the
   count, +4 an offset per game, each to its zero-terminated name. Returns the
   count, or < 0. */
int res_list_discs(int category)
{
	int retv = blk_cmd(SSCMD_LISTDISC, category, 5000, NULL);
	if(retv<0)
		return retv;
	return LE32((u8*)IMGINFO_ADDR);
}

/* The cover of game index (of the last list) into buf: the 1 KB palette
   (256 x B,G,R,0) then width*height 8-bit pixels. Returns width<<16 | height,
   0 for no cover, < 0 on an error or when buf (size bytes) is too small (the
   cover is then read and dropped). */
int res_get_cover(int index, void *buf, int size)
{
	int n, longs, k;
	u32 *p = (u32*)buf, v;
	u16 hdr[8];

	while(blk_fifo_count()>=2)
		v = CDC_DPORT32;
	while(blk_fifo_count())
		n = REG16(0x25818000);

	SS_ARG = index;
	SS_CMD = SSCMD_COVER;

	reset_timer();
	while(blk_fifo_count()<8){
		if(get_timer()>MS2TICK(3000))
			return -2;
	}
	for(k=0; k<8; k+=2){
		v = CDC_DPORT32;
		hdr[k]   = v>>16;
		hdr[k+1] = v;
	}
	int w = hdr[1];
	int h = hdr[2];
	if(hdr[0]!=0x4356 || w>512 || h>256)
		return -1;

	longs = (w && h)? (0x0400 + w*h + 3)/4 : 0;
	int room = (((u32)buf&3)==0 && size>0)? size/4 : 0;
	int fits = (longs<=room);
	reset_timer();
	while(longs){
		n = blk_fifo_count()/2;
		if(n==0){
			if(get_timer()>MS2TICK(1000))
				return -1;
			continue;
		}
		reset_timer();
		if(n>longs)
			n = longs;
		longs -= n;
		while(n--){
			v = CDC_DPORT32;
			if(fits)
				*p++ = v;
		}
	}
	reset_timer();
	while(SS_CMD && get_timer()<MS2TICK(1000));

	if(!fits && w && h)
		return -3;
	return (w && h)? ((w<<16) | h) : 0;
}

/* Boot request, kept across a console reset in the SAROO's own memory (the
   last 16 bytes of the IMGINFO area, which game lists never reach). */
#define BOOT_REQ   ((volatile u32*)(IMGINFO_ADDR+0x22ff0))
#define BOOT_MAGIC 0x53524254	/* 'SRBT' */

/* Reads and clears a boot request. 1: *category, *index set. */
int res_take_boot_request(int *category, int *index)
{
	u32 m = BOOT_REQ[0], c = BOOT_REQ[1], i = BOOT_REQ[2], x = BOOT_REQ[3];
	BOOT_REQ[0] = 0;
	if(m!=BOOT_MAGIC || x!=~(c^i))
		return 0;
	*category = c;
	*index = i;
	return 1;
}

/* Boots game index of category: leaves a boot request and resets the console
   (SMPC SYSRES). The SAROO then starts as after the reset button, takes the
   request and boots the game exactly as its menu does. Never returns.
   category -1: the SAROO menu instead (auto-boot skipped once). */
void res_boot_disc(int category, int index)
{
	u32 sr;
	__asm volatile ( "stc sr,%0" : "=r" (sr) );
	sr |= 0xf0;
	__asm volatile ( "ldc %0,sr" : : "r" (sr) );

	BOOT_REQ[1] = category;
	BOOT_REQ[2] = index;
	BOOT_REQ[3] = ~(category^index);
	BOOT_REQ[0] = BOOT_MAGIC;

	smpc_cmd(SYSRES);
	while(1);
}

/* [OS] API level 3: mounts game index of category in the SAROO's CD drive
   without booting it: the CD block emulation then has that disc (TOC, CD
   audio tracks, data sectors), as for the CD player. Returns 0 or < 0. */
int res_mount_disc(int category, int index)
{
	int retv = blk_cmd(SSCMD_LISTDISC, category, 5000, NULL);
	if(retv<0)
		return retv;
	return blk_cmd(SSCMD_LOADDISC, index, 5000, NULL);
}

/* 1: the console's own CD drive (the SAROO steps aside: no file or disk
   calls until 0), 0: the SAROO's emulated drive. */
int res_cd_select(int real)
{
	if(real)
		cdblock_on(1);
	else
		cdblock_off();
	return 0;
}

/* Issue cmd and send a payload of total bytes; the caller then sends them.
   arg goes in SS_ARG with the command. Returns -0x120 when the STM32 answered
   0xA55A instead of 0x5AA5: a CD transfer was open, so it did the job the old
   way (through the cart's SDRAM) and wants no payload ([SDRAM_OWN] step 2). */
static int blk_req_arg(int cmd, int total, int arg)
{
	blk_drain();	/* nothing old left over */

	SS_ARG = arg;
	SS_CMD = cmd;
	reset_timer();
	while(1){
		int a = SS_ARG;
		if(a==0x5aa5)
			break;
		if(a==0xa55a){
			blk_cmd_done();
			return -0x120;
		}
		if(get_timer()>MS2TICK(3000))
			return -0x110;
	}
	CDC_DPORT32 = total;
	return 0;
}

static int blk_req(int cmd, int total)
{
	return blk_req_arg(cmd, total, 0);
}

/* Run a command whose answer is a block stream (list, game load ...). */
int blk_cmd(int cmd, int arg, int first_ms, u32 *aux)
{
	blk_drain();
	SS_ARG = arg;
	SS_CMD = cmd;
	int retv = blk_recv(first_ms, aux);
	blk_cmd_done();
	return retv;
}


/* Run a command with a payload (len bytes) whose answer is a block stream. */
int blk_request(int cmd, void *payload, int len, u32 *aux)
{
	if(blk_req(cmd, len) || blk_send(payload, len) || blk_wait_turn())
		return -0x110;
	int retv = blk_recv(5000, aux);
	blk_cmd_done();
	return retv;
}


/* [SDRAM_OWN] step 2: send save data to the STM32 (SSCMD_SSAVE / SSCMD_SMEMS),
   in chunks of up to 32KB: header {kind, offset, flag, last} + data. */
int blk_save(int cmd, int kind, int flag, u8 *data, int len)
{
	int off = 0, retv = 0;

	while(off<len){
		int n = len-off;
		if(n>0x8000)
			n = 0x8000;
		u32 hdr[4];
		hdr[0] = kind;
		hdr[1] = off;
		hdr[2] = flag;
		hdr[3] = (off+n>=len)? 1 : 0;
		int r = blk_req_arg(cmd, 16+n, flag);
		if(r==-0x120)
			return r;	/* the STM32 flushed everything the old way */
		if(r || blk_send(hdr, 16) || blk_send(data+off, n) || blk_wait_turn())
			return -0x110;
		retv = blk_recv(5000, NULL);
		blk_cmd_done();
		if(retv<0)
			return retv;
		off += n;
	}
	return retv;
}


int read_file (char *name, int offset, int size, void *buf)
{
	u32 req[32];
	u32 got = 0;

	req[0] = offset;
	req[1] = size;
	req[2] = (u32)buf;
	strncpy((char*)&req[3], name, 115);
	((char*)req)[127] = 0;
	int len = 12 + strlen((char*)&req[3]) + 1;

	if(blk_req(SSCMD_FILERD, len) || blk_send(req, len) || blk_wait_turn())
		return -1;
	int retv = blk_recv(5000, &got);
	blk_cmd_done();
	if(retv<0)
		return retv;
	return got;
}


/* [PHASE5] offset: >= 0 write there, -1 create (truncate) and write from 0,
   -2 append to the end of the file (created if it isn't there). */
int write_file(char *name, int offset, int size, void *buf)
{
	u32 req[32];
	u32 put, total = 0;
	u8 *p = (u8*)buf;

	/* the STM32's request buffer takes 0x80 bytes of header + 0x8000 of data */
	do{
		int n = (size>0x8000)? 0x8000 : size;
		memset(req, 0, sizeof(req));
		req[0] = offset;
		req[1] = n;
		strncpy((char*)&req[3], name, 115);

		if(blk_req(SSCMD_FILEWR, 0x80+n) || blk_send(req, 0x80) || blk_send(p, n) || blk_wait_turn())
			return -1;
		put = 0;
		int retv = blk_recv(5000, &put);
		blk_cmd_done();
		if(retv<0)
			return retv;

		total += put;
		p += n;
		size -= n;
		if(offset!=-2)		// [PHASE5] -2 = append: every chunk goes to the end
			offset = ((offset<0)? 0 : offset) + n;
	}while(size>0 && put>0);

	return total;
}


/* [CDSTATE] API level 6: the emulated CD drive's whole state (its buffer and
   every sector in it, filters, partitions, sector lengths, play range, the
   CD block file system, HIRQ) written into a file by the STM32 itself, and
   read back (Firm_MCU/Saturn/cdstate.c). For save states: call with the
   program stopped and no CD transfer open (-0x120 then).
   cd_state_save: at offset (-1: the end of the file); returns the bytes
   written, or < 0. cd_state_load: the record at offset, size bytes (0: any);
   the drive is as it was then, playing again if it was. Returns 0, or < 0:
   -2 another disc (nothing changed), -4 file error. */
static int cd_state_req(int cmd, char *name, int offset, int size, u32 *aux)
{
	u32 req[32];

	memset(req, 0, sizeof(req));
	req[0] = offset;
	req[1] = size;
	strncpy((char*)&req[3], name, 115);
	int len = 12 + strlen((char*)&req[3]) + 1;

	int r = blk_req(cmd, len);
	if(r)
		return r;
	if(blk_send(req, len) || blk_wait_turn())
		return -0x110;
	int retv = blk_recv(10000, aux);
	blk_cmd_done();
	return retv;
}

int cd_state_save(char *name, int offset)
{
	u32 got = 0;
	int retv = cd_state_req(SSCMD_CDSAVE, name, offset, 0, &got);
	return (retv<0)? retv : (int)got;
}

int cd_state_load(char *name, int offset, int size)
{
	return cd_state_req(SSCMD_CDLOAD, name, offset, size, NULL);
}


/* [PHASE5] append text to /SAROO/saroo.log on the SD card (debug console
   without a serial adapter). Returns the bytes written or < 0. */
int saroo_log(const char *text)
{
	return write_file("/SAROO/saroo.log", -2, strlen(text), (void*)text);
}

/* [PHASE5] printf-style saroo_log (max 255 characters per call). */
int saroo_logf(const char *fmt, ...)
{
	static char lbuf[256];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(lbuf, sizeof(lbuf), (char*)fmt, ap);
	va_end(ap);
	return saroo_log(lbuf);
}

/* [PHASE5] Crash dump. The SH-2 exception vectors for illegal instruction,
   illegal slot instruction and CPU / DMA address error point here once a game
   or BIN has started (res_fill_table). Colour 0 turns red, the registers, the
   stack and the code at PC go to /SAROO/saroo.log, and the CPU stops. A
   crash during an open CD transfer can't be logged (the FIFO belongs to it). */
static int crash_addr_ok(u32 a)
{
	u32 b = a & 0x0fffffff;
	if(a & 3)
		return 0;
	return (b>=0x00200000 && b<0x00300000) || (b>=0x06000000 && b<0x06100000) ||
	       (b>=0x02000000 && b<0x05000000);
}

static void crash_words(const char *what, u32 a)
{
	u32 *p;
	if(!crash_addr_ok(a))
		return;
	p = (u32*)(a | 0x20000000);	/* cache-through */
	saroo_logf("%s %08x: %08x %08x %08x %08x %08x %08x %08x %08x\n", what, a,
		p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7]);
}

void crash_dump(REGS *r, int type)
{
	static int busy;
	const char *name;
	int t = type & 0x7f;

	if(busy)
		while(1);
	busy = 1;
	/* red screen: interrupts off (so the program's vblank code can't undo it),
	   every background layer and the sprites off, colour effects off, and the
	   back screen pointed at the last word of VDP2 VRAM, set to red. VDP2's
	   registers are write-only: nothing here reads one (hardware: reading
	   BKTAU/BKTAL to find the program's back screen colour gave black) */
	{
		u32 sr;
		__asm volatile ( "stc sr,%0" : "=r" (sr) );
		sr |= 0xf0;
		__asm volatile ( "ldc %0,sr" : : "r" (sr) );
		REG16(0x25f80020) = 0;					/* BGON: no layers */
		REG16(0x25f800f0) = 0; REG16(0x25f800f2) = 0;		/* PRISA-D: sprites */
		REG16(0x25f800f4) = 0; REG16(0x25f800f6) = 0;		/*   priority 0 = hidden */
		REG16(0x25f800ec) = 0;					/* CCCTL: no colour calc */
		REG16(0x25f80110) = 0;					/* CLOFEN: no colour offset */
		REG16(0x25e7fffe) = 0x801f;				/* red, in VRAM's last word */
		REG16(0x25f800ac) = 0x0003;				/* BKTAU: one colour, */
		REG16(0x25f800ae) = 0xffff;				/* BKTAL: at word 0x3ffff */
		REG16(0x25f00000) = 0x001f;				/* colour 0 red */
	}

	name = (t==ISR_GEN_INST)? "ILLEGAL INSTRUCTION" : (t==ISR_SLOT_INST)? "ILLEGAL SLOT INSTRUCTION" :
	       (t==ISR_CPU_ADDR)? "CPU ADDRESS ERROR" : (t==ISR_DMA_ADDR)? "DMA ADDRESS ERROR" : "EXCEPTION";
	saroo_logf("\n*** CRASH: %s (%s CPU) ***\n", name, (type & 0x80)? "SLAVE" : "MASTER");
	saroo_logf("PC =%08x PR =%08x SR =%08x GBR=%08x VBR=%08x\n", r->pc, r->pr, r->sr, r->gbr, r->vbr);
	saroo_logf("R0 =%08x R1 =%08x R2 =%08x R3 =%08x\n", r->r0, r->r1, r->r2, r->r3);
	saroo_logf("R4 =%08x R5 =%08x R6 =%08x R7 =%08x\n", r->r4, r->r5, r->r6, r->r7);
	saroo_logf("R8 =%08x R9 =%08x R10=%08x R11=%08x\n", r->r8, r->r9, r->r10, r->r11);
	saroo_logf("R12=%08x R13=%08x R14=%08x R15=%08x MACH=%08x MACL=%08x\n", r->r12, r->r13, r->r14, r->r15, r->mach, r->macl);
	crash_words("STACK", r->r15);
	crash_words("CODE ", (r->pc & ~3) - 8);
	saroo_log("*** stopped ***\n");
	while(1);
}

/**********************************************************/
/* from sci_shell.c */

static char hbuf[128];
static int hblen = 0;
#define PROMPT "SS"

int gets(char *buf, int len)
{
	int n, ch, esc;

	if(gets_from_stm32){
		while(1){
			n = *(volatile u8*)TMPBUFF_ADDR;
			if(n)
				break;
		}

		strcpy(buf, (u8*)(TMPBUFF_ADDR+0x10));
		buf[n] = 0;
		return n;
	}

	printk(PROMPT "> ");
	n = 0;
	esc = 0;
	while(1){
		while((ch=sci_getc(1000))<0);
		if(ch==0x0d || ch==0x0a){
			break;
		}

		if(esc==0 && ch==0x1b){
			esc = 1;
			continue;
		}
		if(esc==1){
			if(ch==0x5b){
				esc = 2;
			}else{
				printk("<ESC1 %02x>", ch);
				esc = 0;
			}
			continue;
		}
		if(esc==2){
			esc = 0;
			if(ch==0x41 || ch==0x43){
				// UP:0x41  RIGHT:0x43
				if(hblen){
					int sn = n;
					n = hblen;
					memcpy(buf, hbuf, hblen);
					printk("\r" PROMPT "> %s", hbuf);
					while(hblen<sn){
						printk(" ");
						hblen += 1;
					}
					if(ch==0x43){
						break;
					}
				}
			}else{
				printk("<ESC2 %02x>", ch);
			}
		}else if(ch==0x08){
			if(n){
				n -= 1;
				printk("\b \b");
			}
		}else if(ch>=0x20){
			printk("%c", ch);
			buf[n] = ch;
			n++;
			if(n==len)
				break;
		}else{
			printk("{%02x}", ch);
		}
	}

	if(n){
		memcpy(hbuf, buf, n);
		hbuf[n] = 0;
		hblen = n;
	}

	printk("\r\n");
	buf[n] = 0;
	return n;
}


int arg_base = 16;	/* [MENU_WRAM] not static: sci_shell.c sets it */

int str2hex(char *str, int *hex)
{
	int n, p, ch, base;

	base = arg_base;
	n = 0;
	p = 0;
	hex[0] = 0;
	while(1){
		ch = *str++;
		if(ch==' '){
			if(p){
				n++;
				hex[n] = 0;
				p = 0;
			}
			continue;
		}else if((ch=='0' && *str=='x')){
			str += 1;
			base = 16;
		}else if((ch>='0' && ch<='9')){
			ch -= '0';
		}else if((base==16 && ch>='a' && ch<='f')){
			ch = ch-'a'+10;
		}else if((base==16 && ch>='A' && ch<='F')){
			ch = ch-'A'+10;
		}else{
			if(p)
				n++;
			return n;
		}
		hex[n] = hex[n]*base + ch;
		p++;
	}
}


/**********************************************************/

static int dump_width = 2;
static int dump_addr = 0x00200000;

void dump(int argc, int *args, int width)
{
	int i, c, p, addr, len;
	u32 d;
	u8 sbuf[16];

	addr = (argc>=1)? args[0] : dump_addr;
	len  = (argc>=2)? args[1] : 256;
	if(width==0)
		width = dump_width;

	c = 0;
	p = 0;
	while(1){
		if((p%16)==0 || p>=len){
			if(c){
				printk(" ");
				for(i=0; i<c; i++){
					if(sbuf[i]>0x20 && sbuf[i]<0x80){
						printk("%c", sbuf[i]);
					}else{
						printk(".");
					}
				}
				c = 0;
			}
			if(p>=len){
				printk("\n");
			}else{
				printk("\n%08x:  ", addr);
			}
		}else if((p%8)==0){
			printk("- ");
		}
		if(p>=len)
			break;

		if(width==1){
			d = *(u8*)(addr);
			sbuf[c++] = d;
			printk("%02x ", d);
		}else if(width==2){
			d = *(u16*)(addr);
			sbuf[c++] = d>>8; // big endian
			sbuf[c++] = d;
			printk("%04x ", d);
		}else{
			d = *(u32*)(addr);
			sbuf[c++] = d>>24; // big endian
			sbuf[c++] = d>>16;
			sbuf[c++] = d>>8;
			sbuf[c++] = d;
			printk("%08x ", d);
		}
		p += width;
		addr += width;
	}

	dump_width = width;
	dump_addr = addr;
}


void mem_dump(char *str, void *vaddr, int size)
{
	u8 *addr = (u8*)vaddr;
	int i, j, c;

	if(str){
		printk("%s:\n", str);
	}

	for(i=0; i<size; i+=16){
		printk("%04x: ", i);
		for(j=0; j<16; j++){
			printk("%02x ", addr[j]);
		}
		printk(" ");
		for(j=0; j<16; j++){
			c = addr[j];
			if(c>0x20 && c<0x80){
				printk("%c", c);
			}else{
				printk(".");
			}
		}
		printk("\n");
		addr += 16;
	}
}
