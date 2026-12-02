
#include "main.h"
#include "smpc.h"


/**********************************************************/

static int (*cdp_boot_game)(void);
static int sk0, sk1;
static int bios_ver;
static int disc_type;


void (*sys_bup_init)(u8*, u8*, void*);
int use_sys_load = 0;

static void (*orig_func)(void);

int my_bios_loadcd_read(void);
int my_bios_loadcd_init(void);


/**********************************************************/


static int ipstat = -1;


static int cdp_auth(void)
{
	if(ipstat<0){
		ipstat = 0;
	}

	int cdstat = (CR1>>8)&0x0f;
	printk("cdp_auth: ipstat=%d  cdstat=%02x\n", ipstat, cdstat);

	if(cdstat==STATUS_OPEN || cdstat==STATUS_NODISC){
		// 开盖了
		return -2;
	}
	if(cdstat>=STATUS_RETRY){
		// 发生错误，复位重试
		ipstat = 0;
	}

	if(ipstat==0){
		// 复位cdblock
		cdblock_off();
		cdblock_on(0);
		ipstat = 1;
	}else if(ipstat==1){
		// 等待cdblock进入工作状态
		if(cdstat==STATUS_PAUSE){
			my_bios_loadcd_init();
			ipstat = 2;
		}
	}else if(ipstat==2){
		// 等待reset_selector完成
		if(cdstat==STATUS_PAUSE){
			ipstat = 3;
		}
	}else if(ipstat>=3 && ipstat<11){
		// 执行伪认证，重试8次
		int retv = jhl_auth_hack(100000);
		if(retv==2){
			ipstat = 12;
		}else{
			ipstat += 1;
		}
	}else if(ipstat==11){
		// 认证失败
		ipstat = 0;
		return -1;
	}else if(ipstat>=12 && ipstat<16){
		// 读IP，重试4次
		int retv = my_bios_loadcd_read();
		if(retv==0){
			ipstat = 0;
			return 0;
		}
		ipstat += 1;
	}else{
		// 读IP失败
		ipstat = 0;
		return -2;
	}

	return 1;
}


/**********************************************************/


static void cdp_hook(void)
{
	sk0 = *(u16*)0x06020232;
	sk1 = *(u16*)0x06020236;
	orig_func();
}


static void hook_getkey(void)
{
	if(bios_ver==0){
		if(*(u32*)(0x0604cd18) == 0x0604406c){
			orig_func = (void*)0x0604406c;
			*(u32*)(0x0604cd18) = (u32)cdp_hook;
		}else if(*(u32*)(0x0604ccf4) == 0x0604406c){
			// V-Saturn 1.00
			orig_func = (void*)0x0604406c;
			*(u32*)(0x0604ccf4) = (u32)cdp_hook;
		}
	}else if(bios_ver==1){
		if(*(u32*)(0x0604d8e0) == 0x06044204){
			orig_func = (void*)0x06044204;
			*(u32*)(0x0604d8e0) = (u32)cdp_hook;
		}else if(*(u32*)(0x0604d8b0) == 0x06044204){
			// V-Saturn 1.01
			orig_func = (void*)0x06044204;
			*(u32*)(0x0604d8b0) = (u32)cdp_hook;
		}else if(*(u32*)(0x0604ecec) == 0x06044ae0){
			// 1.00a(U)
			orig_func = (void*)0x06044ae0;
			*(u32*)(0x0604ecec) = (u32)cdp_hook;
		}else if(*(u32*)(0x0604ed0c) == 0x06044ae0){
			// 1.01a(U)
			orig_func = (void*)0x06044ae0;
			*(u32*)(0x0604ed0c) = (u32)cdp_hook;
		}else if(*(u32*)(0x0604ed28) == 0x06044ae0){
			// Samsung-Saturn
			orig_func = (void*)0x06044ae0;
			*(u32*)(0x0604ed28) = (u32)cdp_hook;
		}
	}else{
		printk("Unkonw BIOS ver!\n");
	}
}


static int cdp_boot(void)
{
	int pad = (sk0)? sk0 : sk1;
	printk("\ncdp_boot! PAD=%04x\n", pad);

	hook_getkey();

	if(pad & PAD_START){
		void (*go)(void) = (void*)(0x02000f00);
		go();
	}

	if(pad & PAD_C){
		// SAROO启动，但用系统存档
		bios_cd_cmd(disc_type|0x80);
	}else if(pad & PAD_A){
		// SAROO启动
		bios_cd_cmd(disc_type);
	}

	return 0;
}



static int cdp_read_ip(void)
{
	if(debug_flag&1)
		sci_init();
	hook_getkey();

	printk("\ncdp_read_ip!\n");

	if(disc_type==0){
		// SAROO ISO
		int (*go)(void) = (void*)0x1874;
		int status = go();
		if((status==-8)||(status==-4)){
			status = 0;
		}
		return status;
	}else{
		// 光盘
		return cdp_auth();
	}
}


static int cdp_init(void)
{
	printk("\ncdp_init! HIRQ=%04x STAT=%04x\n", HIRQ, CR1);

	if(disc_type==0){
		int (*go)() = (void*)0x1904;
		return go();
	}

	if(HIRQ&HIRQ_DCHG){
		ipstat = 0;
	}else{
		ipstat = 12;
	}

	return 0;
}


/**********************************************************/


static void (*orig_0344)(int, int);

static void my_0344(int and, int or)
{
	hook_getkey();
	orig_0344(and, or);
}


// 调用04c8的代码必须在内部RAM中运行。
static void _call_04c8(void)
{
	void (*go)(void) = (void*)(0x04c8);
	go();
	*(u32*)(0x25fe00b0) = SAROO_ASR0;
}

void my_cdplayer(void)
{
	void (*go)(int);

	if(debug_flag&1) sci_init();
	printk("\nLoad my multiPlayer ...\n");


	*(u8*)(0xfffffe92)  =  0x10;
	*(u8*)(0xfffffe92)  =  0x1;

	*(u32*)(0xffffff40) = 0x00;
	*(u32*)(0xffffff44) = 0x00;
	*(u16*)(0xffffff48) = 0x00;
	*(u32*)(0xffffff60) = 0x00;
	*(u32*)(0xffffff64) = 0x00;
	*(u16*)(0xffffff68) = 0x00;	
	*(u32*)(0xffffff70) = 0x00;
	*(u32*)(0xffffff74) = 0x00;
	*(u16*)(0xffffff78) = 0x00;	

	*(u8*)(0xfffffe71)  =  0x0;
	*(u8*)(0xfffffe72)  =  0x0;

	*(u32*)(0xffffff80) = 0x00;	
	*(u32*)(0xffffff84) = 0x00;	
	*(u32*)(0xffffff88) = 0x01;	
	*(u32*)(0xffffff8c) = 0x00;	
	*(u32*)(0xffffff90) = 0x00;	
	*(u32*)(0xffffff94) = 0x00;	
	*(u32*)(0xffffff98) = 0x01;	
	*(u32*)(0xffffff9c) = 0x00;	

	*(u32*)(0xffffff08) = 0x00;
	*(u32*)(0xffffffb0) = 0x00;

	go = (void*)*(u32*)(0x060002dc);
	go(3);


	*(u32*)(0x06000348) = 0xffffffff;

	memcpy((u8*)0x00280000, _call_04c8, 64);
	go = (void*)0x00280000;
	go(0);

	if(debug_flag&1) sci_init();
	*(u32*)(0xffffffb0) = 0;
	*(u8 *)(0x2010001f) = 0x1a;

	memset((u8*)0x0600a000, 0, 0xf6000);
	memset((u8*)0x06000c00, 0, 0x09400);
	memset((u8*)0x06000b00, 0, 0x00100);
	memcpy((u8*)0x06000000, (u8*)0x20000600, 0x0210);
	memcpy((u8*)0x06000220, (u8*)0x20000820, 0x08e0);
	memcpy((u8*)0x06001100, (u8*)0x20001100, 0x0700);
	memcpy((u8*)0x060002c0, (u8*)0x20001100, 0x0020);

	*(u32*)(0x06000358) = (u32)bup_init;

	if(use_sys_load==0){
		if(*(u32*)(0x06001340)==0x18a8){
			// 1.00
			bios_ver = 0;
			cdp_boot_game = (void*)0x18a8;
			*(u32*)(0x06001340) = (u32)cdp_boot;
			*(u32*)(0x06001344) = (u32)cdp_read_ip;
			*(u32*)(0x06001348) = (u32)cdp_init;
		}else if(*(u32*)(0x0600134c)==0x18a8){
			// 1.01 1.02
			bios_ver = 1;
			cdp_boot_game = (void*)0x18a8;
			*(u32*)(0x0600134c) = (u32)cdp_boot;
			*(u32*)(0x06001350) = (u32)cdp_read_ip;
			*(u32*)(0x06001354) = (u32)cdp_init;
		}else if(*(u32*)(0x060013d8)==0x19b8){
			// 1.03
			bios_ver = 2;
			cdp_boot_game = (void*)0x19b8;
			*(u32*)(0x060013d8) = (u32)cdp_boot;
			*(u32*)(0x060013dc) = (u32)cdp_read_ip;
			*(u32*)(0x060013e0) = (u32)cdp_init;
		}

		orig_0344 = (void*)*(u32*)(0x06000344);
		*(u32*)(0x06000344) = (u32)my_0344;
	}

	*(u32*)(0x06000234) = 0x02ac;
	*(u32*)(0x06000238) = 0x02bc;
	*(u32*)(0x0600023c) = 0x0350;
	*(u32*)(0x06000328) = 0x04c8;
	*(u32*)(0x0600024c) = 0x4843444d;

	go = (void*)0x06000680;
	go(0);
}


/**********************************************************/


int my_bios_loadcd_init(void)
{
	printk("\nmy_bios_loadcd_init!\n");

	*(u32*)(0x06000278) = 0;
	*(u32*)(0x0600027c) = 0;

	cdc_abort_file();
	cdc_end_trans(NULL);
	cdc_reset_selector(0xfc, 0);
	cdc_set_size(0);

	// This is needed for Yabause: Clear the diskChange flag.
	int status;
	cdc_get_hwinfo(&status);

	return 0;
}


int my_bios_loadcd_read(void)
{
	int status, tm;
	u8 *sbuf = (u8*)0x06002000;
	char ipstr[64];

	printk("\nmy_bios_loadcd_read!\n");

	cdc_reset_selector(0, 0);
	cdc_cddev_connect(0);
	cdc_play_fad(0, 150, 16);

	HIRQ = 0x0f00;
	tm = 10000000;
	while(tm){
		if(HIRQ&HIRQ_PEND)
			break;
		tm -= 1;
	}
	if(tm==0){
		printk("  PLAY timeout! HIRQ=%04x CR1=%04x\n", HIRQ, CR1);
		cdc_dump(10000000);
		return -1;
	}

	cdc_get_del_data(0, 0, 16);
	cdc_trans_data(sbuf, 2048*16);
	cdc_end_trans(&status);

	if(strncmp("SEGA SEGASATURN ", (char*)0x06002000, 16)){
		printk("Not a gamedisc!\n");
		return -2;
	}

	if(bios_type<=BIOS_100V){
		// 1.00j and V-Saturn 1.00
		*(u16*)(0x06000380) = 1;
	}else{
		*(u16*)(0x060003a0) = 1;
	}

	memcpy(ipstr, (u8*)0x06002020, 16);
	ipstr[16] = 0;
	printk("\nLoad game: %s\n", ipstr);
	memcpy(ipstr, (u8*)0x06002060, 32);
	ipstr[32] = 0;
	printk("  %s\n\n", ipstr);

	return 0;
}


static u16 code_06b8[10] = {
	0xd102, // mov.l #0x25fe00b0, r1
	0xd203, // mov.l #SAROO_GAME_ASR0, r2
	0x2122, // mov.l r2, @r1
	0xd103, // mov.l next_call, r1
	0x412b, // jmp   @r1
	0x4f26, // lds.l @r15+, pr
	0x25fe,0x00b0,
	(SAROO_GAME_ASR0>>16)&0xffff, SAROO_GAME_ASR0&0xffff,
	// 060006cc: .long next_call
};


static void my_06b0(void)
{
	if(debug_flag&1) sci_init();
	printk("\nbios_set_clock_speed(%d)!\n", *(u32*)(0x06000324));

	void (*go)(void) = (void*)0x1800;
	go();

	*(u32*)(0x25fe00b0) = SAROO_GAME_ASR0;

	SF = 1;
	COMREG = 0x19;
	while(SF&1);
}


static void read_1st(void)
{
	printk("Read main ...\n");

	void (*go)(void) = (void*) *(u32*)(0x06000284);
	go();

	patch_game((char*)0x06002020);
	if(need_bup){
		*(u32*)(0x06000358) = (u32)bup_init;
		*(u32*)(0x0600026c) = (u32)my_cdplayer;
	}

	// 有些游戏没有正确初始化VDP1。这里特殊处理一下。
	memset((u8*)0x25c00200, 0x00, 0x80000-0x200);
	for(int i=0; i<0x80000; i+=0x20){
		*(u16*)(0x25c00000+i) = 0x8000;
	}


	// 0x06000320: 0x060006b0  bios_set_clock_speed
	memcpy((u8*)0x060006b8, code_06b8, sizeof(code_06b8));
	*(u32*)(0x060006cc) = (u32)my_06b0;

	// [PHASE5] again, now that the BIOS has booted the game: its boot routine
	// puts its own exception vectors back (hardware: no crash dump otherwise)
	res_fill_table();


	if(game_break_pc){
		set_break_pc(game_break_pc, 0);
		install_ubr_isr();
//		install_isr(ISR_NMI);
//		void reloc_vbr(void);
//		reloc_vbr();
		to_stm32 = 1;
		gets_from_stm32 = 1;
		*(u32*)(0x22820000) = 0;
	}
}


/* [OS] API level 4: start a game without a console reset (fast start).
   res_boot_disc_fast masks the interrupts and moves the stack to low work
   RAM (the game loads over high work RAM, where a program's stack is), then
   boot_fast_body puts back what the BIOS set up at power-on (its work area
   and vectors from the ROM, as my_cdplayer does; the VBR; the 320 mode clock,
   which also resets the VDPs and the slave CPU; the SAROO's cart timing) and
   boots the game as the menu does. On a failure: a reset into the menu. */
/* runs from low work RAM (copied): the BIOS clock change, then the cart's timing */
static void _call_clock320(void)
{
	void (*go)(int) = (void (*)(int))*(u32*)(0x06000320);
	go(0);
	*(u32*)(0x25fe00b0) = SAROO_ASR0;
}

void boot_fast_body(int category, int index)
{
	int retv;
	void (*go)(int);

	*(u32*)(0x25fe00a0) = 0x0000bfff;	/* SCU: every interrupt masked */
	*(u32*)(0x25fe00a4) = 0;
	smpc_cmd(SSHOFF);			/* slave CPU off */
	saroo_log("fast start: 1 masked\n");

	/* the BIOS set up again, as my_cdplayer does before the BIOS CD player */
	*(u8*)(0xfffffe92)  = 0x10;		/* cache purge, on */
	*(u8*)(0xfffffe92)  = 0x01;
	*(u32*)(0xffffff40) = 0x00;		/* division unit, DMA channels */
	*(u32*)(0xffffff44) = 0x00;
	*(u16*)(0xffffff48) = 0x00;
	*(u32*)(0xffffff60) = 0x00;
	*(u32*)(0xffffff64) = 0x00;
	*(u16*)(0xffffff68) = 0x00;
	*(u32*)(0xffffff70) = 0x00;
	*(u32*)(0xffffff74) = 0x00;
	*(u16*)(0xffffff78) = 0x00;
	*(u8*)(0xfffffe71)  = 0x0;
	*(u8*)(0xfffffe72)  = 0x0;
	*(u32*)(0xffffff80) = 0x00;
	*(u32*)(0xffffff84) = 0x00;
	*(u32*)(0xffffff88) = 0x01;
	*(u32*)(0xffffff8c) = 0x00;
	*(u32*)(0xffffff90) = 0x00;
	*(u32*)(0xffffff94) = 0x00;
	*(u32*)(0xffffff98) = 0x01;
	*(u32*)(0xffffff9c) = 0x00;
	*(u32*)(0xffffff08) = 0x00;
	*(u32*)(0xffffffb0) = 0x00;

	*(u32*)(0x060002dc) = *(u32*)(0x2000111c);
	go = (void*)*(u32*)(0x060002dc);
	go(3);
	*(u32*)(0x06000348) = 0xffffffff;
	memcpy((u8*)0x00280000, _call_04c8, 64);	/* 0x04c8 must run from RAM; sets the cart timing after */
	go = (void*)0x00280000;
	go(0);
	*(u32*)(0xffffffb0) = 0;
	saroo_log("fast start: 2 BIOS init\n");

	memset((u8*)0x0600a000, 0, 0xf6000);
	memset((u8*)0x06000c00, 0, 0x09400);
	memset((u8*)0x06000b00, 0, 0x00100);
	memcpy((u8*)0x06000000, (u8*)0x20000600, 0x0210);
	memcpy((u8*)0x06000220, (u8*)0x20000820, 0x08e0);
	memcpy((u8*)0x06001100, (u8*)0x20001100, 0x0700);
	memcpy((u8*)0x060002c0, (u8*)0x20001100, 0x0020);
	*(u32*)(0x06000358) = (u32)bup_init;
	*(u32*)(0x06000288) = 0x000018a8;	/* as _main: bios_loadcd_boot, readip, init */
	*(u32*)(0x0600028c) = 0x00001874;
	*(u32*)(0x0600029c) = 0x00001904;
	*(u32*)(0x060002dc) = *(u32*)(0x2000111c);
	__asm volatile ( "ldc %0,vbr" : : "r" (0x06000000) );
	saroo_log("fast start: 3 BIOS memory\n");

	/* the 320 mode clock (VDPs, SCU and slave reset). It also resets the cart
	   timing (ASR0), so it is called from RAM like 0x04c8: back in the cart
	   with the BIOS timing, the next fetch was garbage (hardware: hung here) */
	{	/* the interrupt state after a reset (saved by _main): the clock change
		   waits on it (hardware: hung here with everything masked) */
		u32 sr, ims = *(u32*)(IMGINFO_ADDR+0x22fe4);
		*(u32*)(0x06000348) = ims;
		*(u32*)(0x25fe00a0) = ims;
		__asm volatile ( "stc sr,%0" : "=r" (sr) );
		sr = (sr & ~0xf0) | (*(u32*)(IMGINFO_ADDR+0x22fe0) & 0xf0);
		__asm volatile ( "ldc %0,sr" : : "r" (sr) );
		saroo_logf("fast start: 3b sr %08x scu mask %08x\n", sr, ims);
	}
	memcpy((u8*)0x00280000, _call_clock320, 96);
	go = (void*)0x00280000;
	go(0);
	saroo_log("fast start: 4 clock\n");

	cdblock_off();
	blk_cmd(SSCMD_LISTDISC, category, 5000, NULL);
	retv = blk_cmd(SSCMD_LOADDISC, index, 5000, NULL);
	saroo_logf("fast start: 5 disc loaded (%d)\n", retv);
	if(retv==0){
		/* the interrupt mask the menu ran with after the reset (_main) */
		u32 sr;
		__asm volatile ( "stc sr,%0" : "=r" (sr) );
		sr = (sr & ~0xf0) | (*(u32*)(IMGINFO_ADDR+0x22fe0) & 0xf0);
		__asm volatile ( "ldc %0,sr" : : "r" (sr) );
		retv = bios_cd_cmd(0);
	}
	saroo_logf("fast start failed: %d\n", retv);
	res_boot_disc(-1, 0);			/* back to the SAROO menu */
}
__asm__(
"	.text\n"
"	.align	2\n"
"	.global	_res_boot_disc_fast\n"
"_res_boot_disc_fast:\n"
"	mov	#-16, r0\n"			/* SR.I = 15 */
"	extu.b	r0, r0\n"
"	ldc	r0, sr\n"
"	mov.l	1f, r15\n"			/* stack: low work RAM */
"	mov.l	2f, r0\n"
"	jmp	@r0\n"				/* category, index stay in r4, r5 */
"	nop\n"
"	.align	2\n"
"1:	.long	0x002bff00\n"
"2:	.long	_boot_fast_body\n"
);


/* [PHASE5] The SAROO function table at 0x02000F04 (homebrew calls through it,
   see saroo_dev.h). The menu fills it with its own copies, which live in low
   work RAM that a game is free to overwrite; this points the entries a running
   program may use at the resident copies (CS1) instead. Called when a game or
   a BIN starts. 0x02000F40 = 'SR05': the table is there; 0x02000F18 = API level. */
void res_fill_table(void)
{
	*(u32*)(0x02000f04) = (u32)cdc_read_sector;
	*(u32*)(0x02000f08) = (u32)read_file;
	*(u32*)(0x02000f0c) = (u32)write_file;
	*(u32*)(0x02000f10) = (u32)saroo_log;
	*(u32*)(0x02000f14) = (u32)saroo_logf;
	*(u32*)(0x02000f3c) = (u32)printk;
	*(u32*)(0x02000f1c) = (u32)res_list_discs;	// [OS] level 2: list, boot, cover, CD drive
	*(u32*)(0x02000f20) = (u32)res_boot_disc;
	*(u32*)(0x02000f28) = (u32)res_get_cover;
	*(u32*)(0x02000f2c) = (u32)res_cd_select;
	*(u32*)(0x02000f24) = (u32)res_mount_disc;	// level 3 (was the menu's conio_getc, dead once a program runs)
	*(u32*)(0x02000f34) = (u32)res_boot_disc_fast;	// level 4 (was the menu's page_update)
	*(u32*)(0x02000f18) = 4;		// API level: 1 = saroo_logf, crash dumps, FPGA timer free for programs; 2 = + games (list, boot, cover), CD drive select; 3 = + mount a game without booting it; 4 = + fast start (no reset)
	*(u32*)(0x02000f40) = 0x53523035;	// 'SR05': the table is there (kept for programs built against level 0)

	// [PHASE5] crash dumps: point the master's and the slave's exception
	// vectors (illegal instruction, illegal slot instruction, CPU / DMA
	// address error) at crt0's entries -> exc_handle -> crash_dump. A program
	// that installs its own handlers later replaces these.
	{
		extern void m_ginst_isr_entry(void), m_sinst_isr_entry(void), m_caddr_isr_entry(void), m_daddr_isr_entry(void);
		extern void s_ginst_isr_entry(void), s_sinst_isr_entry(void), s_caddr_isr_entry(void), s_daddr_isr_entry(void);
		u32 mvbr, svbr = 0x06000400;
		__asm volatile ( "stc\tvbr,%0": "=r" (mvbr) );
		*(u32*)(mvbr+ISR_GEN_INST*4)  = (u32)m_ginst_isr_entry;
		*(u32*)(mvbr+ISR_SLOT_INST*4) = (u32)m_sinst_isr_entry;
		*(u32*)(mvbr+ISR_CPU_ADDR*4)  = (u32)m_caddr_isr_entry;
		*(u32*)(mvbr+ISR_DMA_ADDR*4)  = (u32)m_daddr_isr_entry;
		*(u32*)(svbr+ISR_GEN_INST*4)  = (u32)s_ginst_isr_entry;
		*(u32*)(svbr+ISR_SLOT_INST*4) = (u32)s_sinst_isr_entry;
		*(u32*)(svbr+ISR_CPU_ADDR*4)  = (u32)s_caddr_isr_entry;
		*(u32*)(svbr+ISR_DMA_ADDR*4)  = (u32)s_daddr_isr_entry;
	}
}

int bios_cd_cmd(int type)
{
	int retv, ip_size;

	use_sys_bup = (type&0x80)>>7;
	use_sys_load = 0;
	type &= 0x7f;
	disc_type = type;

	printk("bios_cd_cmd: type=%02x\n", type);

#if 0
	if(type!=2){
		// 0:ISO, 4:光盘
		bios_loadcd_init();
		while(1){
			ip_size = bios_loadcd_read();
			if(ip_size==0x8000)
				break;
		}

		char ipstr[64];

		memcpy(ipstr, (u8*)0x06002020, 16);
		ipstr[16] = 0;
		printk("\nLoad game: %s\n", ipstr);
		memcpy(ipstr, (u8*)0x06002060, 32);
		ipstr[32] = 0;
		printk("  %s\n\n", ipstr);
	}else
#endif
	{
		// 2: 刻录游戏盘
		my_bios_loadcd_init();
		retv = my_bios_loadcd_read();
		if(retv<0){
			if(retv==-2){
				use_sys_load = 1;
				my_cdplayer();
			}
			return retv;
		}

		// emulate bios_loadcd_boot
		*(u32*)(0x06000290) = 3;
		ip_size = bios_loadcd_read();//1912读取ip文件
	}

	if(type>0 && use_sys_bup==0){
		// 光盘游戏。需要通知MCU加载SAVE。
		// [SDRAM_OWN] the game id goes to the STM32 through the CD FIFO
		u32 gid[5];
		memcpy(gid, (u8*)0x06002020, 16);
		((u8*)gid)[16] = 0;
		blk_request(SSCMD_LSAVE, gid, 17, NULL);
	}

	// 模拟执行1A3c()
	// 跳过各种验证
	memcpy((u8*)0x060002a0, (u8*)0x060020e0, 32);
	memcpy((u8*)0x06000c00, (u8*)0x06002000, 256);
	*(u32*)(0x06000254) = 0x6002100;

	// 模拟执行18fe()
	cdc_change_dir(0, 0xffffff);
	cdc_read_file(0, 2, 0);

	*(u32*)(0x06002270) = (u32)read_1st;
	*(u32*)(0x02000f04) = (u32)cdc_read_sector;
	res_fill_table();	// [PHASE5] the homebrew table points at resident code (CS1)
	*(u16*)(0x0600220c) = 9;

	int (*go)(void) = (void*)0x18d2;
	retv = go();

	printk("bios_loadcd_boot  retv=%d\n", retv);

	return retv;
}


/**********************************************************/

