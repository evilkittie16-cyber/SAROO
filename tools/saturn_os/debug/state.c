/*
 * Saturn OS game debugger: save states (public domain). Included by mon.c.
 *
 * Stage 1: save. The STATE view (L/R) lists 4 slots; C saves the stopped
 * game to /STATE/<game>.S1-S4 on the SD card (the folder must exist: the
 * SAROO creates files, not folders), through the SAROO's file calls (the
 * function table at 0x02000F00, as saroo_dev.h). About 4.2 MB, ~5 s.
 *
 * File (big-endian, as the Saturn): a 512-byte header (st_head_t), then the
 * sections it lists, each with its 4-letter id, offset, size and the Saturn
 * address it came from:
 *   CPUM  master SH-2: the stop frame (R0-R15 PC SR PR GBR VBR MACH MACL,
 *         type), then its on-chip registers 0xFFFFFE00-0xFFFFFFFF (bytes to
 *         0xFEFF, longs after)
 *   HWRM  work RAM high, 1 MB          LWRM  work RAM low, 1 MB
 *   VD1V  VDP1 RAM, 512 KB             VD1R  VDP1 status (EDSR LOPR COPR MODR)
 *   FB_D  VDP1 frame buffer being drawn (256 KB)
 *   FB_S  the one shown (only when the game swaps them itself: flag 2)
 *   VD2V  VDP2 RAM, 512 KB             CRAM  colour RAM, 4 KB
 *   VD2R  VDP2 registers as best known: 0x90 words (as put back on run), 0x90
 *         bytes how each is known (1 read, 2 recorded, 3 the game's RAM, 4 the
 *         copy, 0 not), then TVSTAT, HCNT, VCNT
 *   SCUR  SCU: DSTA PPAF IST AIACK ASR0 ASR1 AREF RSEL VER, then the DSP's
 *         data RAM (4 x 64 longs; 0 if the DSP was running)
 *   SCSP  sound registers 0x000-0xFFF (MIDI input not read: it pops)
 *   SNDR  sound RAM, 512 KB
 *   M68K  sound CPU: D0-D7 A0-A6 USP SSP SR PC, then 1 if captured
 *   SMPC  0x20100001-0x2010007F, the odd bytes (64)
 *   CDBL  CD block: HIRQ, mask, CR1-CR4
 *   BRAM  internal backup RAM, 32 KB
 *   DBGI  the debugger's own record of the stop (snap_t, as DEBUG.LOG)
 * What the debugger changed for its screen (12 KB of VDP2 RAM, 128 bytes of
 * colour RAM, the first VDP1 command, the frame buffers) is saved as the game
 * had it. Not captured: the slave SH-2 (flag 8: it keeps running), the
 * write-only VDP1/SCU/SCSP registers beyond those above, the CD drive's
 * position.
 *
 * The sound CPU is captured by interrupting it at level 7 (the SCSP's main
 * CPU interrupt, SCIPD bit 5, its level set to 7: not maskable) into a small
 * routine put in the last 256 bytes of sound RAM: it stores its registers and
 * waits there while the state is written, then returns. Those 256 bytes and
 * the level 7 vector are saved as they were.
 */

#define ST_SLOTS    4
#define ST_BUF      0x223B0000u                     /* CS0 to 0x223BF000 (its last stop): the small sections */
#define ST_BUF_END  0x223BF000u
#define SND_RAM     0x25A00000u
#define SND_STUB    0x7FF00u                        /* (as the sound CPU sees it) */
#define SCSP        0x25B00000u
#define SAROO_FN(o) (*(volatile u32 *)(0x22000F00u + (o)))

typedef int (*st_file_fn)(char *name, int offset, int size, void *buf);

typedef struct
{
    char id[4];
    u32  off, size, addr;
} st_sec_t;

typedef struct
{
    char     magic[8];                              /* "SATSTATE" */
    u32      version, hsize;
    char     game[32];
    u32      flags;                                 /* 1 sound CPU captured, 2 both frame buffers, 4 VDP2 registers read back,
                                                       8 slave SH-2 not captured */
    u32      nsec, slot, spare;
    st_sec_t sec[28];
} st_head_t;                                        /* 512 bytes */

#define STF_M68K    1
#define STF_FB2     2
#define STF_VREAD   4
#define STF_NOSLAVE 8

static int  st_used[ST_SLOTS], st_known;            /* the slots' files there (st_known: looked) */
static char st_name[128];
static u32  st_bump;
static int  st_err;

/* ---- the sound CPU ---- */

static const u16 m68k_stub[] =                      /* at 0x7FF00 (68000, assembled by hand) */
{
    0x48F9, 0x7FFF, 0x0007, 0xFF80,                 /* 00 movem.l d0-d7/a0-a6,$7FF80 */
    0x4E68,                                         /* 08 move    usp,a0 */
    0x23C8, 0x0007, 0xFFBC,                         /* 0A move.l  a0,$7FFBC */
    0x23CF, 0x0007, 0xFFC0,                         /* 10 move.l  sp,$7FFC0 (SR, PC on top) */
    0x33FC, 0x0001, 0x0007, 0xFFC8,                 /* 16 move.w  #1,$7FFC8: here */
    0x4A79, 0x0007, 0xFFCA,                         /* 1E tst.w   $7FFCA: let go? */
    0x67F8,                                         /* 24 beq.s   1E */
    0x4CF9, 0x7FFF, 0x0007, 0xFF80,                 /* 26 movem.l $7FF80,d0-d7/a0-a6 */
    0x4E73                                          /* 2E rte */
};
static u16  snd_old[128], snd_vec7[2], scsp_old[4];
static u32  m68k[20];                               /* D0-D7 A0-A6 USP SSP SR PC, captured */
static int  m68k_held;

#define SNDW(a)     R16(SND_RAM + (a))

static u32 snd_long(u32 a)
{
    return (u32)SNDW(a) << 16 | SNDW(a + 2);
}

static void m68k_undo(void)                         /* the vector, the routine's place, the SCSP back */
{
    u32 i;

    R16(SCSP + 0x424) = scsp_old[1];
    R16(SCSP + 0x426) = scsp_old[2];
    R16(SCSP + 0x428) = scsp_old[3];
    R16(SCSP + 0x41E) = scsp_old[0];
    SNDW(0x7C) = snd_vec7[0];
    SNDW(0x7E) = snd_vec7[1];
    for (i = 0; i < 128; i++)
        SNDW(SND_STUB + i * 2) = snd_old[i];
}

static int m68k_capture(void)
{
    u32 i, sp;

    m68k_held = 0;
    for (i = 0; i < 128; i++)
        snd_old[i] = SNDW(SND_STUB + i * 2);
    snd_vec7[0] = SNDW(0x7C);
    snd_vec7[1] = SNDW(0x7E);
    scsp_old[0] = R16(SCSP + 0x41E);                /* SCIEB */
    scsp_old[1] = R16(SCSP + 0x424);                /* SCILV0-2 */
    scsp_old[2] = R16(SCSP + 0x426);
    scsp_old[3] = R16(SCSP + 0x428);
    for (i = 0; i < 128; i++)
        SNDW(SND_STUB + i * 2) = 0;
    for (i = 0; i < sizeof m68k_stub / 2; i++)
        SNDW(SND_STUB + i * 2) = m68k_stub[i];
    SNDW(0x7C) = 0x0007;                            /* level 7 autovector: the routine */
    SNDW(0x7E) = (u16)SND_STUB;
    R16(SCSP + 0x424) = (u16)(scsp_old[1] | 0x20);  /* the main CPU's interrupt (bit 5) at level 7 */
    R16(SCSP + 0x426) = (u16)(scsp_old[2] | 0x20);
    R16(SCSP + 0x428) = (u16)(scsp_old[3] | 0x20);
    R16(SCSP + 0x41E) = (u16)(scsp_old[0] | 0x20);
    R16(SCSP + 0x420) = 0x20;                       /* SCIPD: raised */
    for (i = 0; i < 3000000 && SNDW(0x7FFC8) != 1; i++)
        ;
    R16(SCSP + 0x422) = 0x20;                       /* SCIRE: taken (or given up) */
    if (SNDW(0x7FFC8) != 1)                         /* sound CPU off, or not taking it */
    {
        m68k_undo();
        return 0;
    }
    for (i = 0; i < 15; i++)
        m68k[i] = snd_long(0x7FF80 + i * 4);
    m68k[15] = snd_long(0x7FFBC);                   /* USP */
    sp = snd_long(0x7FFC0) & 0x7FFFFu;
    m68k[16] = sp + 6;                              /* SSP before the interrupt */
    m68k[17] = SNDW(sp);                            /* SR */
    m68k[18] = snd_long(sp + 2);                    /* PC */
    m68k[19] = 1;
    m68k_held = 1;
    return 1;
}

static void m68k_release(void)
{
    u32 i;

    if (!m68k_held)
        return;
    SNDW(0x7FFCA) = 1;                              /* let go: it returns where it was */
    for (i = 0; i < 200000; i++)                    /* (a few microseconds would do) */
        (void)TVSTAT;
    m68k_undo();
    m68k_held = 0;
}

/* ---- the file ---- */

static char st_digit(int n)
{
    return (char)('1' + n);
}

static void st_make_name(int slot)
{
    char *p = s_cpy(st_name, "/STATE/");
    char *s = p;
    int  i;

    for (i = 0; i < 31 && HDR->game[i]; i++)
    {
        char c = HDR->game[i];

        if (c < 0x20 || c > 0x7E || c == '\\' || c == '/' || c == ':' || c == '*' || c == '?' || c == '"' ||
            c == '<' || c == '>' || c == '|')
            c = '_';
        *p++ = c;
    }
    while (p > s && (p[-1] == ' ' || p[-1] == '.'))
        p--;
    if (p == s)
        p = s_cpy(p, "GAME");
    *p++ = '.';
    *p++ = 'S';
    *p++ = st_digit(slot);
    *p = 0;
}

static int saroo_ok(void)
{
    return R16(0x25807000u) == 0x5253u && SAROO_FN(0x40) == 0x53523035u;
}

static int st_write(int off, const void *src, u32 len)    /* off -1: create; -2: append */
{
    st_file_fn w = (st_file_fn)SAROO_FN(0x0C);

    if (st_err)
        return 0;
    if (w(st_name, off, (int)len, (void *)src) != (int)len)
        st_err = 1;
    return !st_err;
}

static u32 st_alloc(u32 n)                          /* in ST_BUF, cache-through, long-aligned */
{
    u32 a = st_bump;

    st_bump += (n + 3u) & ~3u;
    return a;
}

static void st_look(void)                           /* which slots have a file */
{
    st_file_fn r = (st_file_fn)SAROO_FN(0x08);
    int i;

    st_known = 1;
    if (R16(0x25897008u) & 0x0FFFu)                 /* the game's CD data in the FIFO: a file call would drop it */
        return;
    for (i = 0; i < ST_SLOTS; i++)
    {
        st_used[i] = 0;
        if (!saroo_ok())
            continue;
        st_make_name(i);
        st_used[i] = r(st_name, 0, 16, (void *)ST_BUF) == 16 && R32(ST_BUF) == 0x53415453u;   /* "SATS" */
    }
}

static st_head_t *st_h;

static void st_sec(const char *id, u32 size, u32 addr)
{
    st_sec_t *s = &st_h->sec[st_h->nsec];

    s->id[0] = id[0];
    s->id[1] = id[1];
    s->id[2] = id[2];
    s->id[3] = id[3];
    s->off = st_h->nsec ? st_h->sec[st_h->nsec - 1].off + st_h->sec[st_h->nsec - 1].size : sizeof(st_head_t);
    s->size = size;
    s->addr = addr;
    st_h->nsec++;
}

static u32 vreg_how(u32 k)                          /* VD2R: how register k is known */
{
    if (k == 0 || k == 7 || vreadable > 0)
        return 1;
    if (src_of[k] && !(rec_win[k >> 5] & (1u << (k & 31))))
        return 3;
    if (rec_have[k >> 5] & (1u << (k & 31)))
        return 2;
    if (vcopy)
        return 4;
    return 0;
}

/* Saves the stopped game to slot n. Returns 0, or why not (a message). */
static const char *st_save(const frame_t *f, int n)
{
    u32 cpum, vd1r, vd1h, vd2r, cram, scur, scsp, vec, m68r, smpc, cdbl, bram;
    u32 i;
    int fb2 = fb_swapped, sound;

    if (!saroo_ok())
        return "NO SAROO FILE CALLS";
    if (R16(0x25897008u) & 0x0FFFu)                 /* the CD data FIFO in use: the game's CD read */
        return "CD TRANSFER OPEN: RUN ON, TRY AGAIN";
    st_make_name(n);
    st_err = 0;
    st_bump = ST_BUF;
    st_h = (st_head_t *)st_alloc(sizeof(st_head_t));
    memset(st_h, 0, sizeof(st_head_t));

    /* the small sections first, into ST_BUF */
    cpum = st_alloc(sizeof(frame_t) + 0x200);
    memcpy((void *)cpum, f, sizeof(frame_t));
    for (i = 0; i < 0x100; i++)
        R8(cpum + sizeof(frame_t) + i) = R8(0xFFFFFE00u + i);
    for (i = 0x100; i < 0x200; i += 4)
        R32(cpum + sizeof(frame_t) + i) = R32(0xFFFFFE00u + i);
    vd1r = st_alloc(8);
    for (i = 0; i < 4; i++)
        R16(vd1r + i * 2) = R16(0x25D00010u + i * 2);
    vd1h = st_alloc(32);                            /* VDP1 RAM's first command, as the game had it */
    for (i = 0; i < 32; i += 2)
        R16(vd1h + i) = R16(0x25C00000u + i);
    R16(vd1h) = save_cmd0;
    vd2r = st_alloc(N_VREGS * 3 + 6);
    for (i = 0; i < N_VREGS; i++)
    {
        R16(vd2r + i * 2) = vregs[i];
        R8(vd2r + N_VREGS * 2 + i) = (u8)vreg_how(i);
    }
    R16(vd2r + N_VREGS * 3) = TVSTAT;
    R16(vd2r + N_VREGS * 3 + 2) = R16(0x25F80008u);
    R16(vd2r + N_VREGS * 3 + 4) = R16(0x25F8000Au);
    cram = st_alloc(0x1000);
    for (i = 0; i < 0x1000; i += 2)
        R16(cram + i) = R16(0x25F00000u + i);
    for (i = 0; i < CRAM_LEN / 2; i++)
        R16(cram + CRAM_OFF + i * 2) = save_cram[i];
    scur = st_alloc(9 * 4 + 0x400);
    {
        static const u16 sr[9] = { 0x7C, 0x80, 0xA4, 0xA8, 0xB0, 0xB4, 0xB8, 0xC4, 0xC8 };

        for (i = 0; i < 9; i++)
            R32(scur + i * 4) = R32(0x25FE0000u + sr[i]);
        if (!(R32(0x25FE0080u) & 0x00010000u))      /* the DSP stopped: its data RAM */
            for (i = 0; i < 4; i++)
            {
                u32 k;

                R32(0x25FE0088u) = i << 6;          /* PDA: bank i, address 0 */
                for (k = 0; k < 64; k++)
                    R32(scur + 36 + (i * 64 + k) * 4) = R32(0x25FE008Cu);
            }
        else
            memset((void *)(scur + 36), 0, 0x400);
    }
    smpc = st_alloc(64);
    for (i = 0; i < 64; i++)
        R8(smpc + i) = R8(0x20100001u + i * 2);
    cdbl = st_alloc(12);
    R16(cdbl) = R16(0x25890008u);
    R16(cdbl + 2) = R16(0x2589000Cu);
    for (i = 0; i < 4; i++)
        R16(cdbl + 4 + i * 2) = R16(0x25890018u + i * 4);
    bram = st_alloc(0x8000);
    for (i = 0; i < 0x8000; i++)
        R8(bram + i) = R8(0x20180001u + i * 2);

    /* the sound CPU held in its routine while the rest is saved */
    sound = m68k_capture();
    scsp = st_alloc(0x1000);
    for (i = 0; i < 0x1000; i += 2)
        R16(scsp + i) = i == 0x404 ? 0 : R16(SCSP + i);
    if (sound)                                      /* as the game had them */
    {
        R16(scsp + 0x41E) = scsp_old[0];
        R16(scsp + 0x424) = scsp_old[1];
        R16(scsp + 0x426) = scsp_old[2];
        R16(scsp + 0x428) = scsp_old[3];
    }
    vec = st_alloc(4);
    R16(vec) = sound ? snd_vec7[0] : SNDW(0x7C);
    R16(vec + 2) = sound ? snd_vec7[1] : SNDW(0x7E);
    m68r = st_alloc(20 * 4);
    for (i = 0; i < 20; i++)
        R32(m68r + i * 4) = sound ? m68k[i] : 0;

    /* the header */
    s_cpy(st_h->magic, "SATSTAT");
    st_h->magic[7] = 'E';
    st_h->version = 1;
    st_h->hsize = sizeof(st_head_t);
    for (i = 0; i < 31 && HDR->game[i]; i++)
        st_h->game[i] = HDR->game[i];
    st_h->flags = (sound ? STF_M68K : 0) | (fb2 ? STF_FB2 : 0) | (vreadable > 0 ? STF_VREAD : 0) | STF_NOSLAVE;
    st_h->slot = (u32)n + 1;
    st_sec("CPUM", sizeof(frame_t) + 0x200, 0xFFFFFE00u);
    st_sec("HWRM", 0x100000, 0x06000000u);
    st_sec("LWRM", 0x100000, 0x00200000u);
    st_sec("VD1V", 0x80000, 0x05C00000u);
    st_sec("VD1R", 8, 0x05D00010u);
    st_sec("FB_D", FB_LEN, 0x05C80000u);
    if (fb2)
        st_sec("FB_S", FB_LEN, 0x05C80000u);
    st_sec("VD2V", 0x80000, 0x05E00000u);
    st_sec("CRAM", 0x1000, 0x05F00000u);
    st_sec("VD2R", N_VREGS * 3 + 6, 0x05F80000u);
    st_sec("SCUR", 9 * 4 + 0x400, 0x05FE0000u);
    st_sec("SCSP", 0x1000, 0x05B00000u);
    st_sec("SNDR", 0x80000, 0x05A00000u);
    st_sec("M68K", 20 * 4, 0);
    st_sec("SMPC", 64, 0x00100001u);
    st_sec("CDBL", 12, 0x05890008u);
    st_sec("BRAM", 0x8000, 0x00180001u);
    st_sec("DBGI", sizeof(snap_t), 0x003BF000u);

    /* written in that order */
    st_write(-1, st_h, sizeof(st_head_t));
    st_write(-2, (void *)cpum, sizeof(frame_t) + 0x200);
    st_write(-2, (void *)0x26000000u, 0x100000);
    st_write(-2, (void *)0x20200000u, 0x100000);
    st_write(-2, (void *)vd1h, 32);
    st_write(-2, (void *)0x25C00020u, 0x80000 - 32);
    st_write(-2, (void *)vd1r, 8);
    if (fb2)
    {
        st_write(-2, (void *)FB_SAVE, FB_LEN);      /* the one being drawn, saved by fb_hide */
        st_write(-2, (void *)VDP1_FB, FB_LEN);      /* the one shown, now the CPU's */
    }
    else
        st_write(-2, (void *)VDP1_FB, FB_LEN);
    st_write(-2, (void *)VRAM, SAVE_OFF);
    st_write(-2, save_vram, SAVE_LEN);
    st_write(-2, (void *)(VRAM + SAVE_OFF + SAVE_LEN), 0x80000 - SAVE_OFF - SAVE_LEN);
    st_write(-2, (void *)cram, 0x1000);
    st_write(-2, (void *)vd2r, N_VREGS * 3 + 6);
    st_write(-2, (void *)scur, 9 * 4 + 0x400);
    st_write(-2, (void *)scsp, 0x1000);
    st_write(-2, (void *)SND_RAM, 0x7C);
    st_write(-2, (void *)vec, 4);
    if (sound)
    {
        st_write(-2, (void *)(SND_RAM + 0x80), SND_STUB - 0x80);
        st_write(-2, snd_old, 256);
    }
    else
        st_write(-2, (void *)(SND_RAM + 0x80), 0x80000 - 0x80);
    st_write(-2, (void *)m68r, 20 * 4);
    st_write(-2, (void *)smpc, 64);
    st_write(-2, (void *)cdbl, 12);
    st_write(-2, (void *)bram, 0x8000);
    st_write(-2, (const void *)SNAP, sizeof(snap_t));
    m68k_release();
    if (st_err)
        return "SAVE FAILED: IS THERE A /STATE FOLDER?";
    st_used[n] = 1;
    return sound ? 0 : "SAVED, BUT NOT THE SOUND CPU (OFF?)";
}
