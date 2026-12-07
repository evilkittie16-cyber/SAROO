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
 *   SCSP  sound registers 0x000-0xFFF as read (MIDI input not read: it pops);
 *         most don't read back (the slots all read the same, the DSP and
 *         the write-only common ones 0), so only SCIEB is loaded
 *   SNDR  sound RAM, 512 KB
 *   M68K  sound CPU: D0-D7 A0-A6 USP SSP SR PC, then 1 if captured
 *   SMPC  0x20100001-0x2010007F, the odd bytes (64)
 *   CDBL  CD block: HIRQ, mask, CR1-CR4
 *   BRAM  internal backup RAM, 32 KB
 *   DBGI  the debugger's own record of the stop (snap_t, as DEBUG.LOG)
 *   CRT0/CRT1 or CRT4  the RAM cart (1 MB as two banks, or 4 MB)
 *   CDBF  the CD block's buffer through its commands (API level 5 firmware)
 *   CDST  the whole CD drive, written and read by the SAROO's MCU itself
 *         (API level 6: cd_state_save/load); the last section
 * What the debugger changed for its screen (12 KB of VDP2 RAM, 128 bytes of
 * colour RAM, the first VDP1 command, the frame buffers) is saved as the game
 * had it. Not captured: the slave SH-2 (flag 8: it keeps running), the
 * write-only VDP1/SCU/SCSP registers beyond those above, the CD drive's
 * position (on level 5 firmware; CDST has it).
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
#define CDBF_BUF    0x22800000u                     /* CS0, past the game's RAM cart (up to 4 MB at 0x22400000): */
static u32 st_cdbuf_get(void);                      /* the CD block's buffer (see st_cdbuf_get) */
#define SND_RAM     0x25A00000u
#define SND_STUB    0x7FF00u                        /* (as the sound CPU sees it) */
#define SCSP        0x25B00000u
#define SAROO_FN(o) (*(volatile u32 *)(0x22000F00u + (o)))

typedef int (*st_file_fn)(char *name, int offset, int size, void *buf);
typedef int (*st_cds_fn)(char *name, int offset);  /* API level 6: the CD drive's state (cd_state_save/load) */
typedef int (*st_cdl_fn)(char *name, int offset, int size);
#define ST_API6()   (SAROO_FN(0x18) >= 6u)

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
static int  st_busy;                                /* the slots couldn't be looked at: a CD transfer open */
static int  st_carm, st_fifo_ok;                    /* save asked for with CD data waiting: slot + 1; go on anyway (once) */
static int  st_arm;                                 /* load asked for once: slot + 1 (Y again loads) */

/* ---- the sound CPU ---- */

static const u16 m68k_stub[] =                      /* at 0x7FF00 (68000, assembled by hand) */
{
    0x46FC, 0x2700,                                 /* 00 move.w  #$2700,sr: no other interrupt in here */
    0x48F9, 0x7FFF, 0x0007, 0xFF80,                 /* 04 movem.l d0-d7/a0-a6,$7FF80 */
    0x4E68,                                         /* 0C move    usp,a0 */
    0x23C8, 0x0007, 0xFFBC,                         /* 0E move.l  a0,$7FFBC */
    0x23CF, 0x0007, 0xFFC0,                         /* 14 move.l  sp,$7FFC0 (SR, PC on top) */
    0x33FC, 0x0001, 0x0007, 0xFFC8,                 /* 1A move.w  #1,$7FFC8: here */
    0x4A79, 0x0007, 0xFFCA,                         /* 22 tst.w   $7FFCA: let go? */
    0x67F8,                                         /* 28 beq.s   22 */
    0x4CF9, 0x7FFF, 0x0007, 0xFF80,                 /* 2A movem.l $7FF80,d0-d7/a0-a6 */
    0x4E73                                          /* 32 rte (the SR the interrupt saved) */
};
static u16  snd_old[128], snd_vec[14], scieb_old, dsp_old[0x200];
static u32  m68k[20];                               /* D0-D7 A0-A6 USP SSP SR PC, captured */
static int  m68k_held, m68k_ilv;                    /* m68k_ilv: caught through SCILV (the fallback) */

#define SNDW(a)     R16(SND_RAM + (a))

static u32 snd_long(u32 a)
{
    return (u32)SNDW(a) << 16 | SNDW(a + 2);
}

/* The DSP's program paused (MPRO all 0: no MW, nothing written to its ring
   buffer) while the routine is at the end of sound RAM: Virtua Fighter 2's
   ring buffer is 0x70000-0x7FFFF (RBP 0x38, RBL 64 KB) and its DSP wrote
   over the routine as the sound CPU ran it. */
static void dsp_pause(void)
{
    u32 i;

    for (i = 0; i < 0x200; i++)
    {
        dsp_old[i] = R16(SCSP + 0x800 + i * 2);
        R16(SCSP + 0x800 + i * 2) = 0;
    }
}

static void dsp_resume(void)
{
    u32 i;

    for (i = 0; i < 0x200; i++)
        R16(SCSP + 0x800 + i * 2) = dsp_old[i];
}

static void m68k_undo(void)                         /* the vectors, the routine's place, the DSP back */
{
    u32 i;

    R16(SCSP + 0x41E) = 0;                          /* no interrupt while the vectors change */
    if (m68k_ilv)                                   /* (the fallback: the levels as they read, 0) */
    {
        R16(SCSP + 0x424) = 0;
        R16(SCSP + 0x426) = 0;
        R16(SCSP + 0x428) = 0;
    }
    for (i = 0; i < 14; i++)
        SNDW(0x64 + i * 2) = snd_vec[i];
    for (i = 0; i < 20000; i++)                     /* it leaves the routine (it may have come back in once) */
        (void)TVSTAT;
    for (i = 0; i < 128; i++)
        SNDW(SND_STUB + i * 2) = snd_old[i];
    dsp_resume();
    R16(SCSP + 0x41E) = scieb_old;
}

/* The sound CPU caught in a routine at the end of sound RAM, its registers
   read. Through its own interrupts: the 7 autovectors point at the routine,
   and the driver's next timer interrupt goes there (the interrupt stays
   pending: its handler runs once the vectors are back). SCILV (the
   interrupts' levels) is write-only and reads 0: 0.52-0.64 put the main
   CPU's interrupt at level 7 there and wrote back the 0s, which switched
   off Virtua Fighter 2's timer interrupts (levels 1-3): no sound, and a
   match never loaded (the game waits for the sound CPU). That's now only
   the fallback, for a driver with no interrupt enabled. */
static int m68k_capture(void)
{
    u32 i, sp;

    m68k_held = m68k_ilv = 0;
    scieb_old = R16(SCSP + 0x41E);                  /* SCIEB (reads back) */
    R16(SCSP + 0x41E) = 0;                          /* none while the vectors change */
    dsp_pause();
    for (i = 0; i < 128; i++)
        snd_old[i] = SNDW(SND_STUB + i * 2);
    for (i = 0; i < 14; i++)
        snd_vec[i] = SNDW(0x64 + i * 2);
    for (i = 0; i < 128; i++)
        SNDW(SND_STUB + i * 2) = 0;
    for (i = 0; i < sizeof m68k_stub / 2; i++)
        SNDW(SND_STUB + i * 2) = m68k_stub[i];
    for (i = 0; i < 7; i++)                         /* autovectors 1-7: the routine */
    {
        SNDW(0x64 + i * 4) = 0x0007;
        SNDW(0x66 + i * 4) = (u16)SND_STUB;
    }
    R16(SCSP + 0x41E) = scieb_old;
    if (scieb_old & ~0x20u)
        for (i = 0; i < 3000000 && SNDW(0x7FFC8) != 1; i++)
            ;
    if (SNDW(0x7FFC8) != 1)                         /* no interrupt came: the main CPU's, at level 7 */
    {
        m68k_ilv = 1;
        R16(SCSP + 0x424) = 0x20;
        R16(SCSP + 0x426) = 0x20;
        R16(SCSP + 0x428) = 0x20;
        R16(SCSP + 0x41E) = (u16)(scieb_old | 0x20);
        R16(SCSP + 0x420) = 0x20;                   /* SCIPD: raised */
        for (i = 0; i < 3000000 && SNDW(0x7FFC8) != 1; i++)
            ;
        R16(SCSP + 0x422) = 0x20;                   /* SCIRE: taken (or given up) */
    }
    if (SNDW(0x7FFC8) != 1)                         /* sound CPU off, or not taking it */
    {
        m68k_undo();
        return 0;
    }
    R16(SCSP + 0x41E) = 0;                          /* caught: no more (SCIEB back in m68k_undo) */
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

static u32 st_fifo(void)                            /* the words of the game's CD data waiting in the SAROO's FIFO */
{
    u32 s = R16(0x25897008u);

    return (s & 0x0800u) ? 0x800u : (s & 0x07FFu);
}

static int saroo_ok(void)
{
    return R16(0x25807000u) == 0x5253u && SAROO_FN(0x40) == 0x53523035u;
}

/* A file call fails now and then (the CD FIFO hand-shake with the SAROO's
   MCU timing out: "LOAD FAILED (READ ERROR): STATE MIXED" on a state that
   loads the next time). Each is tried 3 times. An append is written at the
   offset it would land on, so a retried one can't land twice. */
#define ST_TRIES 3
static u32 st_wpos;                                 /* the file's length so far (st_save) */
static u32 st_retries;                              /* failed file calls tried again (this save or load) */

static int st_write(int off, const void *src, u32 len)    /* off -1: create; -2: append */
{
    st_file_fn w = (st_file_fn)SAROO_FN(0x0C);
    int k;

    if (st_err)
        return 0;
    if (off == -1)
        st_wpos = 0;
    else if (off == -2)
        off = (int)st_wpos;
    for (k = 0; k < ST_TRIES; k++, st_retries++)
        if (w(st_name, off, (int)len, (void *)src) == (int)len)
        {
            st_wpos += len;
            return 1;
        }
    st_err = 1;
    return 0;
}

/* The CD drive's whole state (API level 6, 0.91): the SAROO's MCU writes it
   into the state file itself at off (save), or puts it back from there
   (load): its buffer with every sector's FAD and subheader, filters,
   partitions, sector lengths, play range and repeat count, file system,
   HIRQ (CD-STATE-DESIGN.md). Returns the bytes saved / 0, or < 0 (-2:
   another disc or firmware, nothing changed). */
static int st_cdst, st_cdst_on;                     /* for the note: the result; 1 if called */

static int st_cdstate(int load, u32 off, u32 size)
{
    int k, r = -1;

    st_cdst_on = 1;
    for (k = 0; k < ST_TRIES; k++, st_retries++)
        if ((r = load ? ((st_cdl_fn)SAROO_FN(0x38))(st_name, (int)off, (int)size)
                      : ((st_cds_fn)SAROO_FN(0x30))(st_name, (int)off)) >= 0 || r == -2)
            break;
    return st_cdst = r;
}

static u32 st_alloc(u32 n)                         /* in ST_BUF, cache-through, long-aligned */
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
    st_busy = st_fifo() != 0;                       /* the game's CD data in the FIFO: a file call would drop it */
    if (st_busy)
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
    if (cap_has(k))                                 /* the capture's shadow (vregs has its value: cap_merge) */
        return 2;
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

/* The RAM cart the SAROO gives the game (its ID at the top of CS1, read
   only: never written there), in MB: 1, 4, or 0 (none). Metal Slug uses
   the 1 MB one; a state without it, loaded from the desktop over a fresh
   boot, froze the whole console a frame later (its loads in the game kept
   the cart as it was). Saved as CRT0/CRT1 (the two 512 KB banks) or CRT4. */
static int cart_mb(void)
{
    u8 id = R8(0x24FFFFFFu);

    return id == 0x5A ? 1 : id == 0x5C ? 4 : 0;
}

/* Saves the stopped game to slot n. Returns 0, or why not (a message). */
static const char *st_save(const frame_t *f, int n)
{
    u32 cpum, vd1r, vd1h, vd2r, cram, scur, scsp, vec, m68r, smpc, cdbl, bram, cdbf;
    u32 i;
    int fb2 = fb_swapped, sound, cart = cart_mb();

    if (!saroo_ok())
        return "NO SAROO FILE CALLS";
    if (st_fifo() && !st_fifo_ok)                   /* the CD data FIFO in use: the game's CD read (ui: C twice) */
        return "CD TRANSFER OPEN: RUN ON, TRY AGAIN";
    st_fifo_ok = 0;
    st_make_name(n);
    st_err = 0;
    st_retries = 0;
    st_cdst_on = 0;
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
    cdbf = st_cdbuf_get();                          /* after CDBL (its commands' answers replace the drive's report:
                                                       0.89 saved those, and its loads paused the music), before
                                                       any file call (it uses the FIFO too) */
    bram = st_alloc(0x8000);
    for (i = 0; i < 0x8000; i++)
        R8(bram + i) = R8(0x20180001u + i * 2);

    /* the sound CPU held in its routine while the rest is saved */
    sound = m68k_capture();
    scsp = st_alloc(0x1000);
    for (i = 0; i < 0x1000; i += 2)
        R16(scsp + i) = i == 0x404 ? 0 : R16(SCSP + i);
    if (sound)                                      /* as the game had them: SCIEB, the DSP's program */
    {
        R16(scsp + 0x41E) = scieb_old;
        for (i = 0; i < 0x200; i++)
            R16(scsp + 0x800 + i * 2) = dsp_old[i];
    }
    vec = st_alloc(28);                             /* the autovectors (1-7) as the game had them */
    for (i = 0; i < 14; i++)
        R16(vec + i * 2) = sound ? snd_vec[i] : SNDW(0x64 + i * 2);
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
    st_h->spare = (u32)vbi_entry;                   /* this debugger's VBLANK hook, as found in the saved RAM (st_load) */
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
    if (cart == 1)
    {
        st_sec("CRT0", 0x80000, 0x02400000u);
        st_sec("CRT1", 0x80000, 0x02600000u);
    }
    else if (cart == 4)
        st_sec("CRT4", 0x400000, 0x02400000u);
    if (cdbf)                                       /* (0 on level 6: CDST instead) */
        st_sec("CDBF", cdbf, 0);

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
    st_write(-2, (void *)SND_RAM, 0x64);
    st_write(-2, (void *)vec, 28);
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
    if (cart == 1)
    {
        st_write(-2, (void *)0x22400000u, 0x80000);
        st_write(-2, (void *)0x22600000u, 0x80000);
    }
    else if (cart == 4)
        st_write(-2, (void *)0x22400000u, 0x400000);
    if (cdbf)
        st_write(-2, (void *)CDBF_BUF, cdbf);
    if (!st_err && ST_API6())                       /* the CD drive, last: CDST, then the header again */
    {
        const st_sec_t *l = &st_h->sec[st_h->nsec - 1];

        if (st_cdstate(0, l->off + l->size, 0) > 0)
        {
            st_sec("CDST", (u32)st_cdst, 0);
            st_write(0, st_h, sizeof(st_head_t));
        }
    }
    m68k_release();
    if (st_err)
        return "SAVE FAILED: IS THERE A /STATE FOLDER?";
    st_used[n] = 1;
    if (st_cdst_on && st_cdst <= 0)
        return "SAVED, BUT NOT THE CD DRIVE";
    return sound ? 0 : "SAVED, BUT NOT THE SOUND CPU (OFF?)";
}

/* ---- stage 2: load (the same game, stopped) ---- */

static const u16 m68k_start[] =                     /* at 0x7FF00: the sound CPU's reset goes here */
{
    0x2079, 0x0007, 0xFFBC,                         /* 00 movea.l $7FFBC,a0 */
    0x4E60,                                         /* 06 move    a0,usp */
    0x4CF9, 0x7FFF, 0x0007, 0xFF80,                 /* 08 movem.l $7FF80,d0-d7/a0-a6 */
    0x33FC, 0x0001, 0x0007, 0xFFC8,                 /* 10 move.w  #1,$7FFC8: here */
    0x4A79, 0x0007, 0xFFCA,                         /* 18 tst.w   $7FFCA: go? */
    0x67F8,                                         /* 1E beq.s   18 */
    0x4E73                                          /* 20 rte: SR, PC where the state caught it */
};

static const st_sec_t *st_find(const char *id)
{
    u32 i;

    for (i = 0; i < st_h->nsec && i < 28; i++)
        if (st_h->sec[i].id[0] == id[0] && st_h->sec[i].id[1] == id[1] && st_h->sec[i].id[2] == id[2] &&
            st_h->sec[i].id[3] == id[3])
            return &st_h->sec[i];
    return 0;
}

static int st_read(const char *id, u32 from, u32 len, u32 dst)     /* len bytes of section id, from its byte from */
{
    st_file_fn r = (st_file_fn)SAROO_FN(0x08);
    const st_sec_t *s = st_find(id);
    int k;

    if (st_err || !s || from + len > s->size)
    {
        st_err = 1;
        return 0;
    }
    for (k = 0; k < ST_TRIES; k++, st_retries++)
        if (r(st_name, (int)(s->off + from), (int)len, (void *)dst) == (int)len)
            return 1;
    st_err = 1;
    return 0;
}

static void st_onchip(u32 c)                        /* the master's interrupt set-up and FRT, as saved (c: its 0x200 bytes) */
{
    static const u16 w16[] = { 0x60, 0x62, 0x64, 0x66, 0x68, 0xE2, 0xE4 };     /* IPRB VCRA-D IPRA VCRWDT */
    static const u16 w32[] = { 0x10C, 0x1A0, 0x1A8 };                         /* VCRDIV VCRDMA0-1 */
    u32 i;

    for (i = 0; i < sizeof w16 / 2; i++)
        R16(0xFFFFFE00u + w16[i]) = (u16)(R8(c + w16[i]) << 8 | R8(c + w16[i] + 1));
    for (i = 0; i < sizeof w32 / 2; i++)
        R32(0xFFFFFE00u + w32[i]) = R32(c + w32[i]);
    R8(0xFFFFFE16u) = R8(c + 0x16);                 /* TCR */
    R8(0xFFFFFE17u) = R8(c + 0x17);                 /* TOCR */
    R8(0xFFFFFE10u) = R8(c + 0x10);                 /* TIER */

    /* the DMA controller: the reset button's NMI sets DMAOR's NMIF, which
       halts its transfers, and Virtua Fighter 2 waits for channel 1 to end
       (CHCR1 DE and not TE) before it clears that: after a load it froze.
       Its channels as saved, but not started (DE off; TE can only be
       cleared, so it's left), then DMAOR with NMIF/AE cleared (read, then 0). */
    (void)R32(0xFFFFFFB0u);
    R32(0xFFFFFFB0u) = 0;                           /* DMAOR: off */
    for (i = 0; i < 2; i++)
    {
        u32 r = 0xFFFFFF80u + i * 0x10u, s = c + 0x180u + i * 0x10u;

        (void)R32(r + 12);
        R32(r + 12) = 0;                            /* CHCR: off (TE read, cleared) */
        R32(r) = R32(s);                            /* SAR */
        R32(r + 4) = R32(s + 4);                    /* DAR */
        R32(r + 8) = R32(s + 8);                    /* TCR */
        R32(r + 12) = R32(s + 12) & ~1u;            /* CHCR, DE off */
    }
    R8(0xFFFFFE71u) = R8(c + 0x71);                 /* DRCR0-1 */
    R8(0xFFFFFE72u) = R8(c + 0x72);
    R32(0xFFFFFFB0u) = R32(c + 0x1B0) & ~6u;        /* DMAOR as saved, no NMIF/AE */
}

#define CD_HIRQ     R16(0x25890008u)
#define CD_CR(n)    R16(0x25890018u + (n) * 4u)     /* CR1-CR4: n 0-3 */

static int cd_cmd(u16 c1, u16 c2, u16 c3, u16 c4)   /* one CD block command (its answer not used) */
{
    u32 i;

    for (i = 0; i < 2000000 && !(CD_HIRQ & 1); i++) /* CMOK: none going on */
        ;
    if (!(CD_HIRQ & 1))
        return 0;
    CD_HIRQ = 0xFFFEu;                              /* (writing 0 clears a bit) */
    CD_CR(0) = c1;
    CD_CR(1) = c2;
    CD_CR(2) = c3;
    CD_CR(3) = c4;
    for (i = 0; i < 2000000 && !(CD_HIRQ & 1); i++)
        ;
    return (CD_HIRQ & 1) != 0;
}

/* A CD transfer the game left open (its data in the FIFO) ended, as the game's
   own End Data Transfer would: the SAROO's file calls refuse to run with one
   open (the STM32 answers 0xA55A: Virtua Fighter 2 in a fight, SAVE FAILED),
   and they'd drop its data anyway. */
static void st_cd_end(void)
{
    if (st_fifo())
        cd_cmd(0x0600u, 0, 0, 0);
    st_known = 0;                                   /* the slots looked at again */
}

/* The CD block's buffer (0.89): the sectors a game read ahead and keeps
   there. Metal Slug reads a stage's next graphics into partition 0 (192
   of its 200 sectors were held when it saved before the helicopter), plays
   its music, and takes them when the helicopter comes; after a load, in
   game or from the desktop, they weren't there and it waited for good.
   Saved as CDBF: the partitions held, each its number, sectors, words
   (Calculate/Get Actual Size: the sector size the game read them at) and
   the data (Get Sector Data, which leaves them there; the data port read
   word by word as the FIFO fills). Put back with Put Sector Data at that
   size, after every partition is emptied. A sector's FAD and subheader
   (Get Sector Info) can't be put back. HIRQ is left as it was. */
static u32 st_cdbuf_why, st_cdbuf_at;              /* the save note: why the copy stopped (0: it didn't), where */

static u32 st_cdbuf_get(void)                       /* the buffer into CDBF_BUF: its bytes (0: on level 6) */
{
    u32 *q = (u32 *)CDBF_BUF + 1, k, n, w, i, t, *d;
    u16 h0 = CD_HIRQ;

    R32(CDBF_BUF) = 0;
    st_cdbuf_why = 0;
    /* End Data Transfer first: the SAROO refuses Get Sector Data while a
       transfer is open, and only this closes one. Metal Slug leaves its
       last one open, all read (the FIFO empty): 0.89 copied nothing. Its
       file calls refuse too, so level 6 needs it as well (then CDST). */
    cd_cmd(0x0600u, 0, 0, 0);
    if (ST_API6())
        k = 24;
    else
        k = 0;
    for (; k < 24; k++)
    {
        if (!cd_cmd(0x5100u, 0, (u16)(k << 8), 0) || !(n = CD_CR(3)))
            continue;
        st_cdbuf_at = k;
        st_cdbuf_why = 1;                           /* 1: Calculate/Get Actual Size */
        if (!cd_cmd(0x5200u, 0, (u16)(k << 8), (u16)n) || !cd_cmd(0x5300u, 0, 0, 0))
            break;
        w = (u32)(CD_CR(0) & 0xFFu) << 16 | CD_CR(1);
        st_cdbuf_at = w;
        st_cdbuf_why = 2;                           /* 2: the size (words) out of range */
        if (!w || w > 200u * 1176u)
            break;
        st_cdbuf_why = 3;                           /* 3: Get Sector Data */
        if (!cd_cmd(0x6100u, 0, (u16)(k << 8), (u16)n))
            break;
        d = q + 3;                                  /* the data port read 32 bits at a time (0.90 read 16: half the data) */
        for (i = 0; i < w; i += 2)                  /* (w words: always even, a sector being whole longs) */
        {
            for (t = 0; t < 2000000 && st_fifo() < 2; t++)
                ;
            if (st_fifo() < 2)
                break;
            d[i / 2] = R32(0x25818000u);
        }
        cd_cmd(0x0600u, 0, 0, 0);                   /* End Data Transfer: the sectors stay */
        st_cdbuf_at = i;
        st_cdbuf_why = 4;                           /* 4: the data stopped coming, after this many words */
        if (i < w)
            break;
        st_cdbuf_why = 0;
        q[0] = k;
        q[1] = n;
        q[2] = w;
        q += 3 + (w + 1) / 2;
        R32(CDBF_BUF) += 1;
    }
    CD_HIRQ = h0;                                   /* (0 clears: the bits these commands set) */
    return ST_API6() ? 0 : (u32)q - CDBF_BUF;
}

static void st_cdbuf_put(void)                      /* CDBF_BUF (read from the state) into the CD block */
{
    u32 *q = (u32 *)CDBF_BUF + 1, m, n, w, i, t, sz;
    u16 h0 = CD_HIRQ;
    const u32 *d;

    cd_cmd(0x4804u, 0, 0xFF00u, 0);                 /* Reset Selector: every partition emptied (filters kept) */
    for (m = R32(CDBF_BUF); m && m < 25; m--)
    {
        n = q[1];
        w = q[2];
        if (!n || w > 200u * 1176u)
            break;
        sz = w * 2 / n;                             /* a sector: 2048, 2336, 2340 or 2352 bytes */
        cd_cmd(0x60FFu, (u16)((sz >= 2352 ? 3u : sz >= 2340 ? 2u : sz >= 2336 ? 1u : 0u) << 8), 0, 0);
        if (!cd_cmd(0x6400u, 0, (u16)(q[0] << 8), (u16)n))  /* Set Sector Length (put only), Put Sector Data */
            break;
        d = q + 3;
        for (i = 0; i < w; i += 2)
        {
            for (t = 0; t < 2000000 && st_fifo() >= 0x7FEu; t++)
                ;
            R32(0x25818000u) = d[i / 2];
        }
        cd_cmd(0x0600u, 0, 0, 0);                   /* End Data Transfer: the last sector taken */
        q += 3 + (w + 1) / 2;
    }
    CD_HIRQ = h0;
}

/* The CD audio as the state had it: the saved CR1-CR4 are the drive's
   periodic report (status 0x2X), PLAY (3) on an audio track (control bit 6
   clear): played again from that FAD to the end of the track, repeated
   (the game's own end and repeat count aren't known; a stage's music loops).
   Else audio playing now is paused. Data reads aren't touched. Returns 1:
   played, 2: paused, 0: nothing, -1: the CD block didn't take it. */
static int st_cd(u32 cdbl)
{
    u16 c1 = R16(cdbl + 4), c2 = R16(cdbl + 6), c3 = R16(cdbl + 8), c4 = R16(cdbl + 10);
    u16 n1 = CD_CR(0), n2 = CD_CR(1);

    if ((c1 & 0x2F00u) == 0x2300u && !(c2 & 0x4000u) && (c2 & 0xFFu))
        return cd_cmd((u16)(0x1080u | (c3 & 0x0Fu)), c4,             /* start: FAD (bit 23) */
                      0x0F00u, (u16)((c2 & 0xFFu) << 8 | 0x63u)) ? 1 : -1;   /* repeat 15, end: track, index 99 */
    if ((n1 & 0x0F00u) == 0x0300u && !(n2 & 0x4000u))
        return cd_cmd(0x11FFu, 0xFFFFu, 0, 0) ? 2 : -1;              /* seek to 0xFFFFFF: pause */
    return 0;
}

/* SEGA's sound driver (SDDRV, seen: Ver2.04) keeps its CD audio level (EFSDL/
   EFPAN of slots 16-17, the CD inputs) in its work RAM and writes the SCSP
   only when it changes: loaded over a game whose level is another (Metal
   Slug's menu: 0, in a level E0), the music stays silent. Its own copy put
   in the SCSP, found in its code: lea $base.w,a6 near its start, then
   move.b d0,$x(a6); move.b d0,$217(a5) (and $237). Returns 1 if found. */
static int sddrv_cdlev(void)
{
    u32 a, base = 0, xl = 0, xr = 0;

    for (a = 0x1000; a < 0x1200 && !base; a += 2)
        if (SNDW(a) == 0x4DF8u)
            base = SNDW(a + 2);
    for (a = 0x1000; a < 0x10000 && (!xl || !xr); a += 2)
        if (SNDW(a) == 0x1D40u && SNDW(a + 4) == 0x1B40u)
        {
            if (SNDW(a + 6) == 0x0217u)
                xl = SNDW(a + 2);
            if (SNDW(a + 6) == 0x0237u)
                xr = SNDW(a + 2);
        }
    if (!base || !xl || !xr || base + xl >= 0x80000u || base + xr >= 0x80000u)
        return 0;
    R8(SCSP + 0x217) = R8(SND_RAM + base + xl);
    R8(SCSP + 0x237) = R8(SND_RAM + base + xr);
    return 1;
}

/* Loads slot n into the stopped game (f: its frame, replaced). Returns 0, or why not. */
/* The literal a "mov.l @(disp,PC),Rn" at a loads, 0 if it isn't one. */
static u32 pc_lit(u32 a)
{
    u16 op = R16(a);

    if ((op & 0xF000u) != 0xD000u)
        return 0;
    return R32((((a + 4) & ~3u) + (op & 0xFFu) * 4) | 0x20000000u);
}

#define SAME_RAM(x, y) (((x) & 0x07FFFFFFu) == ((y) & 0x07FFFFFFu))

/* The slave restarted at its entry waits in its idle loop for a job: SGL's
   polls the FRT's input capture and calls what its mailbox holds. A job the
   game gave it once that never returns is lost then: Virtua Fighter 2 starts
   the slave's command-list loop (0605AC94) at boot and waits each frame for
   it to catch up, so a loaded state froze there. Found by the game's own
   hand-over (the mailbox's address, then a constant function in high work
   RAM, then the 0x21000000 write that signals the slave) and by a return
   address into that function on the slave's stack (it was running it when
   saved). Looked for before SSHON: the slave starting up pushes over the
   top of its stack (0.69 looked after it, and a second load found nothing).
   Given back the same way after SSHON. */
static u32 sj_res, sj_func, sj_mbox, sj_tries;     /* for DEBUG.LOG: 0 no load yet, 1 none found, 2 started, 3 not */

static void slave_find(void)                        /* sets sj_func (0: none) and sj_mbox */
{
    u32 entry = R32(0x26000250u), mbox = 0, func = 0, a, b, lit, k;
    int nf = 0;

    sj_res = 1;
    sj_func = sj_mbox = sj_tries = 0;

    if ((entry & 0x07F00000u) != 0x06000000u)
        return;
    entry |= 0x20000000u;
    for (a = entry; a < entry + 0x40 && !mbox; a += 2)   /* the idle loop: tst #$80 (ICF), then the mailbox */
        if (R16(a) == 0xC880u)
            for (k = 1; k <= 4 && !mbox; k++)
                mbox = pc_lit(a + 2 * k);
    if (!mbox)
        return;
    for (a = 0x26000000u; a < 0x260FFFF0u; a += 2)
    {
        if (!(lit = pc_lit(a)) || !SAME_RAM(lit, mbox))
            continue;
        for (k = 1, lit = 0; k <= 3 && !lit; k++)
        {
            lit = pc_lit(a + 2 * k);
            if ((lit & 0xFFF00001u) != 0x06000000u)
                lit = 0;
        }
        if (!lit)
            continue;
        for (b = a + 2 * k; b < a + 16; b += 2)      /* then the signal */
            if (pc_lit(b) == 0x21000000u)
                break;
        if (b >= a + 16)
            continue;
        for (b = 0x26000800u; b < 0x26001000u; b += 4)   /* the slave's stack: in it when saved? */
        {
            u32 r = R32(b);

            if (r > lit && r < lit + 0x400)
                break;
        }
        if (b >= 0x26001000u || lit == func)
            continue;
        func = lit;
        nf++;
    }
    sj_mbox = mbox;
    sj_func = nf == 1 ? func : 0;
}

/* The SMPC idle before a command: a pad read (the game's, or this
   debugger's) with more data to come is ended. A command sent while it was
   busy can be lost: a lost SSHOFF leaves the slave running the job it had,
   so it never looks at its mailbox (0.71: "DIDN'T TAKE ITS JOB"). */
static void smpc_idle(void)
{
    smpc_wait();
    if (R8(0x20100061u) & 0x20)                     /* SR: more peripheral data */
    {
        SMPC_IREG(0) = 0x40;                        /* break */
        smpc_wait();
    }
}

/* The job is started without the mailbox: 0.69-0.72 put it there and
   signalled the slave (0x21000000, its FRT input capture) as the game does,
   but after some loads the slave sat in its idle loop and never saw the
   signal (200 of them, two restarts: DEBUG.LOG). Now the slave's entry
   (0x06000250) points at this routine in cart RAM while it starts: it puts
   the game's entry back, sets the flag, masks interrupts as the idle loop
   does, and jumps into the job. */
static u32 sj_tramp[10];

static void slave_prep(void)                        /* before SSHON */
{
    if (!sj_func)
        return;
    sj_tramp[0] = 0xE0F0400Eu;                      /* mov #-16,r0; ldc r0,sr */
    sj_tramp[1] = 0xD103D204u;                      /* mov.l @(0x14),r1 (0x26000250); mov.l @(0x18),r2 (the entry) */
    sj_tramp[2] = 0x2122D104u;                      /* mov.l r2,@r1; mov.l @(0x1C),r1 (the flag) */
    sj_tramp[3] = 0x2112D004u;                      /* mov.l r1,@r1; mov.l @(0x20),r0 (the job) */
    sj_tramp[4] = 0x402B0009u;                      /* jmp @r0; nop */
    sj_tramp[5] = 0x26000250u;
    sj_tramp[6] = R32(0x26000250u);
    sj_tramp[7] = (u32)&sj_tramp[9] | 0x20000000u;
    sj_tramp[8] = sj_func;
    sj_tramp[9] = 0;
    R32(0x26000250u) = (u32)sj_tramp | 0x20000000u;
}

static int slave_give(void)                         /* after SSHON. 1: started, 0: none found, -1: not */
{
    u32 r, t, entry = sj_tramp[6];
    volatile u32 *flag = (volatile u32 *)((u32)&sj_tramp[9] | 0x20000000u);

    if (!sj_func)
        return 0;
    for (r = 0; r < 3; r++)
    {
        if (r)                                      /* not started: the slave off and on again */
        {
            smpc_idle();
            smpc_cmd(0x03);
            R32(0x26000250u) = (u32)sj_tramp | 0x20000000u;
            smpc_idle();
            smpc_cmd(0x02);
        }
        for (t = 0; t < 200 && !*flag; t++)
        {
            volatile u32 w;

            for (w = 0; w < 20000; w++)
                ;
        }
        sj_tries = r << 24 | t;
        if (*flag)
        {
            sj_res = 2;
            return 1;
        }
    }
    R32(0x26000250u) = entry;                       /* the game's entry back */
    sj_res = 3;
    return -1;
}

/* One line in /SAROO/saroo.log after each save and load: the debugger's own
   record at 0x223BF000 is gone if the console has to be switched off (a
   game that hung after a load, the reset button dead too). */
static void st_note(const char *what, int n, const char *msg)
{
    static char line[192];
    st_file_fn w = (st_file_fn)SAROO_FN(0x0C);
    char *p = s_cpy(line, "DEBUGGER: ");
    int i;
    u32 k;

    if (!saroo_ok())
        return;
    for (i = 0; i < 31 && HDR->game[i]; i++)
        *p++ = HDR->game[i];
    *p++ = ' ';
    p = s_cpy(p, what);
    *p++ = st_digit(n);
    p = s_cpy(p, ": ");
    p = s_cpy(p, msg ? msg : "OK");
    p = s_cpy(p, ", RETRIES ");
    p = s_dec(p, (s32)st_retries);
    if (what[0] == 'L' || what[0] == 'D')           /* a load (from the debugger or the desktop) */
    {
        static const char *const res[4] = { "-", "NONE FOUND", "STARTED", "DIDN'T START" };

        p = s_cpy(p, ", SLAVE JOB ");
        p = s_cpy(p, res[sj_res & 3]);
        if (sj_res >= 2)
        {
            p = s_cpy(p, " (WAITED ");
            p = s_dec(p, (s32)(sj_tries & 0xFFFu));
            p = s_cpy(p, ", RESTARTS ");
            p = s_dec(p, (s32)(sj_tries >> 24));
            *p++ = ')';
        }
    }
    /* The CD block's buffer (0.88, a test): Metal Slug froze after its
       loads, in game and from the desktop, where the helicopter comes:
       asking for sectors in a partition while CD audio played, as if read
       there before. Not saved: is anything held there when it saves? */
    if (st_cdst_on)                                 /* level 6: the CD drive's state, bytes saved or the load's result */
    {
        p = s_cpy(p, ", CD STATE ");
        p = s_dec(p, st_cdst);
    }
    else if (what[0] == 'S' && !msg)                /* a save that worked: the buffer's copy (st_cdbuf_get) */
    {
        p = s_cpy(p, ", CD BUFFER SAVED ");
        p = s_dec(p, (s32)st_h->sec[st_h->nsec - 1].size);
        p = s_cpy(p, " BYTES");
        if (st_cdbuf_why)
        {
            p = s_cpy(p, " (STOPPED: ");
            p = s_dec(p, (s32)st_cdbuf_why);
            *p++ = ' ';
            p = s_dec(p, (s32)st_cdbuf_at);
            *p++ = ')';
        }
    }
    p = s_cpy(p, ", CD BUFFER: FREE ");
    p = s_dec(p, cd_cmd(0x5000u, 0, 0, 0) ? (s32)CD_CR(1) : -1);
    for (k = 0; k < 24 && p < line + 170; k++)
        if (cd_cmd(0x5100u, 0, (u16)(k << 8), 0) && CD_CR(3))
        {
            p = s_cpy(p, ", PARTITION ");
            p = s_dec(p, (s32)k);
            *p++ = ' ';
            p = s_dec(p, (s32)CD_CR(3));
        }
    *p++ = '\r';
    *p++ = '\n';
    w("/SAROO/saroo.log", -2, (int)(p - line), line);
}

static const char *st_load(frame_t *f, int n)
{
    u32 i, buf, scsp, mon_vbi_old, gvbi;
    int sound, m68k_ok, cd, dsp_ok;
    st_file_fn r = (st_file_fn)SAROO_FN(0x08);
    const st_sec_t *cdst;

    if (!saroo_ok())
        return "NO SAROO FILE CALLS";
    if (st_fifo() && !st_fifo_ok)
        return "CD TRANSFER OPEN: RUN ON, TRY AGAIN";
    st_fifo_ok = 0;
    st_make_name(n);
    st_err = 0;
    st_retries = 0;
    st_cdst_on = 0;
    st_bump = ST_BUF;
    st_h = (st_head_t *)st_alloc(sizeof(st_head_t));
    for (i = 0; i < ST_TRIES && r(st_name, 0, sizeof(st_head_t), st_h) != (int)sizeof(st_head_t); i++)
        ;
    if (i == ST_TRIES || R32(st_h->magic) != 0x53415453u ||
        st_h->version != 1)
        return "NO STATE IN THAT SLOT";
    for (i = 0; i < 31 && (HDR->game[i] || st_h->game[i]); i++)
        if (HDR->game[i] != st_h->game[i])
            return "THAT STATE IS FOR ANOTHER GAME";
    if (!st_find("HWRM") || !st_find("SNDR") || !st_find("CPUM"))
        return "STATE FILE INCOMPLETE";
    buf = st_alloc(0x1000);
    mon_vbi_old = st_h->spare;                      /* the saving debugger's vbi_entry (0: before 0.53) */

    /* nothing else running on what's replaced */
    /* The slave CPU off, then restarted from the game's slave entry in the
       loaded RAM (SSHON at the end). Left running (0.59-0.61), Virtua Fighter
       2's slave went on with its cache full of the code it had: loading its
       menu over a fight blacked the screen and even the reset button died.
       (0.58's freeze was the DMA controller, not this.) */
    smpc_idle();
    smpc_cmd(0x03);                                 /* SSHOFF: the slave CPU */
    smpc_idle();
    smpc_cmd(0x07);                                 /* SNDOFF: the sound CPU */

    st_read("HWRM", 0, 0x100000, 0x26000000u);      /* (cache-through: purged below) */
    st_read("LWRM", 0, 0x100000, 0x20200000u);
    for (i = 0; i < CAP_N; i++)                     /* the capture's learnt places: worked out again in the code loaded */
        mon_capt[i].pc = 0;
    if (st_find("CRT0") && cart_mb() == 1)          /* the RAM cart, if the state and the game both have it */
    {
        st_read("CRT0", 0, 0x80000, 0x22400000u);
        st_read("CRT1", 0, 0x80000, 0x22600000u);
    }
    else if (st_find("CRT4") && cart_mb() == 4)
        st_read("CRT4", 0, 0x400000, 0x22400000u);
    st_read("VD1V", 0, 0x80000, 0x25C00000u);
    save_cmd0 = R16(VDP1_CMD0);                     /* put back on run; hidden while the debugger is up */
    R16(VDP1_CMD0) = (u16)(save_cmd0 | 0x8000u);
    if (fb_swapped)
    {
        st_read("FB_D", 0, FB_LEN, FB_SAVE);        /* the one drawn: put back by fb_back */
        st_read(st_find("FB_S") ? "FB_S" : "FB_D", 0, FB_LEN, VDP1_FB);    /* the one shown */
    }
    else
        st_read("FB_D", 0, FB_LEN, VDP1_FB);
    st_read("VD2V", 0, SAVE_OFF, VRAM);
    st_read("VD2V", SAVE_OFF, SAVE_LEN, (u32)save_vram);
    st_read("VD2V", SAVE_OFF + SAVE_LEN, 0x80000 - SAVE_OFF - SAVE_LEN, VRAM + SAVE_OFF + SAVE_LEN);
    st_read("CRAM", 0, 0x1000, buf);
    for (i = 0; i < 0x1000; i += 2)
        if (i < CRAM_OFF || i >= CRAM_OFF + CRAM_LEN)
            R16(0x25F00000u + i) = R16(buf + i);
        else
            save_cram[(i - CRAM_OFF) / 2] = R16(buf + i);
    if (st_err)
        return "LOAD FAILED (READ ERROR): STATE MIXED";

    /* the VDP2 registers: those the state knows, written on run (screen_off) */
    if (st_read("VD2R", 0, N_VREGS * 3, buf))
    {
        u16 tvmd = vregs[0];

        for (i = 0; i < N_VREGS; i++)               /* only the sure ones: recorded (2), the game's RAM (3), read back (1, */
        {                                           /* RAMCTL, or all if they read back); not the copy's guesses (4: */
            u8 how = R8(buf + N_VREGS * 2 + i);     /* Metal Slug's copy isn't one, and the picture went black) */

            if (how == 1 && i != 7 && !(st_h->flags & STF_VREAD))
                how = 0;                            /* (TVMD: below) */
            st_vhow[i] = (u8)(how == 1 || how == 2 || how == 3 ? how : 0);
            if (st_vhow[i] && (i < 2 || i > 5))
                vregs[i] = R16(buf + i * 2);
        }
        /* The copy's values too (4), if the copy is the game's real one: it
           agrees with every register the state knows for sure (recorded,
           from RAM or read back), and there are at least 2. Virtua Fighter
           2's (SGL, 060FFCC0) does (TVMD, RAMCTL), and loaded over its menu
           it needs them: the menu's VRAM cycle patterns stayed, and its
           fight froze writing VRAM by CPU DMA (channel 1 stuck after 64
           bytes). Metal Slug's (06028590) isn't one: it differs from the
           recorded ones from 0x028 on. */
        {
            u32 vc = 0, agree = 0, differ = 0;

            if (st_read("DBGI", (u32)((u32)&((snap_t *)0)->vcopy), 4, buf + 0x800) && (vc = R32(buf + 0x800)) != 0 &&
                ((vc >=0x06000000u && vc < 0x060FFEE0u) || (vc >= 0x00200000u && vc < 0x002FFEE0u)) && !(vc & 1))
            {
                vc |= 0x20000000u;                  /* (cache-through: the RAM just loaded) */
                for (i = 0; i < N_VREGS; i++)
                {
                    u8 how = R8(buf + N_VREGS * 2 + i);

                    if ((how == 1 || how == 2 || how == 3) && (i < 2 || i > 5))
                    {
                        if (R16(vc + i * 2) == R16(buf + i * 2))
                            agree++;
                        else
                            differ++;
                    }
                }
                if (!differ && agree >= 2)
                    for (i = 1; i < N_VREGS; i++)
                        if (R8(buf + N_VREGS * 2 + i) == 4 && !st_vhow[i] && i > 5)
                        {
                            st_vhow[i] = 4;
                            vregs[i] = R16(buf + i * 2);
                        }
            }
        }
        for (st_vn = 0, i = 1; i < N_VREGS; i++)
            st_vn += st_vhow[i] && (i < 2 || i > 5);
        st_vtvmd = st_vhow[0] == 2 && vregs[0] != tvmd; /* TVMD: only recorded, and another mode */
        if (st_vhow[0] != 2)
            vregs[0] = tvmd;
        st_vload = 1;
        for (i = 0; i < N_VREGS; i++)               /* the capture's shadow: what the state knew, nothing more */
        {                                           /* (until SHDW in states, step 5) */
            mon_capv[i] = vregs[i];
            mon_capw[i] = (u8)(st_vhow[i] != 0);
        }
    }
    mon_cap[6]++;                                   /* the shadow not this capture's writes now (what the state knew, or
                                                       none: the old game's): counted as a pause, no SHADOW EXACT */

    /* the sound: the SCSP registers that read back, RAM, then the sound CPU
       started where it was. Read back: the 32 slots (Virtua Fighter 2's differ
       slot by slot; its driver sets some once per scene, and its fight loaded
       over its menu sounded wrong with the menu's), the DSP's COEF, MADRS and
       MPRO (Metal Slug doesn't use it: 0), SCIEB. The slots without KYONEX
       (no key-on: the driver keys its notes). Not the write-only common
       registers (RBP/RBL, timers, SCILV, MCIEB read 0): writing those back
       (0.53-0.54) silenced Metal Slug's sound effects; they stay as the
       running game's driver set them. The DSP's program is held at 0 until
       the sound CPU has been through the routine at the end of sound RAM
       (Virtua Fighter 2's DSP ring buffer is there). */
    scsp = st_alloc(0x1000);
    dsp_ok = st_read("SCSP", 0, 0xC00, scsp);
    if (dsp_ok)
    {
        for (i = 0; i < 0x400; i += 2)
            R16(SCSP + i) = (u16)(R16(scsp + i) & ((i & 0x1F) ? 0xFFFFu : 0xEFFFu));
        for (i = 0x700; i < 0x800; i += 2)          /* COEF, MADRS; the program after the sound CPU's start */
            R16(SCSP + i) = R16(scsp + i);
        for (i = 0x800; i < 0xC00; i += 2)          /* (paused meanwhile: its ring buffer may hold the routine) */
            R16(SCSP + i) = 0;
        R16(SCSP + 0x41E) = R16(scsp + 0x41E);
    }
    st_read("SNDR", 0, 0x80000, SND_RAM);
    m68k_ok = 0;
    sound = st_read("M68K", 0, 80, buf) && R32(buf + 76) == 1;
    if (sound)
    {
        u16 vec[4];

        for (i = 0; i < 4; i++)
            vec[i] = SNDW(i * 2);
        for (i = 0; i < 128; i++)
            snd_old[i] = SNDW(SND_STUB + i * 2);
        for (i = 0; i < 128; i++)
            SNDW(SND_STUB + i * 2) = 0;
        for (i = 0; i < sizeof m68k_start / 2; i++)
            SNDW(SND_STUB + i * 2) = m68k_start[i];
        for (i = 0; i < 16; i++)                    /* D0-D7 A0-A6, USP */
        {
            SNDW(0x7FF80 + i * 4) = (u16)(R32(buf + i * 4) >> 16);
            SNDW(0x7FF82 + i * 4) = (u16)R32(buf + i * 4);
        }
        i = R32(buf + 64) - 6;                      /* the stack as the interrupt left it: SR, PC on top */
        SNDW(0) = (u16)(i >> 16);
        SNDW(2) = (u16)i;
        SNDW(4) = 0x0007;
        SNDW(6) = (u16)SND_STUB;
        smpc_cmd(0x06);                             /* SNDON: it starts at the routine */
        for (i = 0; i < 3000000 && SNDW(0x7FFC8) != 1; i++)
            ;
        m68k_ok = SNDW(0x7FFC8) == 1;
        SNDW(0x7FFCA) = 1;
        for (i = 0; i < 200000; i++)
            (void)TVSTAT;
        for (i = 0; i < 4; i++)
            SNDW(i * 2) = vec[i];
        for (i = 0; i < 128; i++)
            SNDW(SND_STUB + i * 2) = snd_old[i];
    }
    else
        smpc_cmd(0x06);                             /* (not captured: its program starts again) */
    if (dsp_ok)                                     /* the DSP's program, now the routine is gone */
        for (i = 0x800; i < 0xC00; i += 2)
            R16(SCSP + i) = R16(scsp + i);
    sddrv_cdlev();                                 /* the CD audio's level in the SCSP, as the loaded driver has it */
    cdst = ST_API6() ? st_find("CDST") : 0;         /* the CD drive's whole state: its play too (below) */
    cd = !cdst && st_read("CDBL", 0, 12, buf) ? st_cd(buf) : 0;    /* else the CD audio guessed */

    /* the master CPU */
    if (st_read("CPUM", 0, sizeof(frame_t) + 0x200, buf))
    {
        memcpy(f, (const void *)buf, sizeof(frame_t));
        st_onchip(buf + sizeof(frame_t));
    }
    R8(0xFFFFFE92u) = R8(0xFFFFFE92u) | 0x10;       /* cache purge: work RAM was written past it */
    gvbi = 0;
    if (st_read("DBGI", (u32)((u32)&((snap_t *)0)->game_vbi), 4, buf))
        gvbi = R32(buf);
    if (cdst)                                       /* after the last file call: the drive as saved */
    {
        cd_cmd(0x0600u, 0, 0, 0);                   /* (a transfer open would be refused) */
        if (st_cdstate(1, cdst->off, cdst->size) < 0)
            cd = -2;
    }
    else
    {
        const st_sec_t *s = st_find("CDBF");        /* the CD block's buffer, after the last file call */

        if (s && s->size <= 0x80000u && st_read("CDBF", 0, s->size, CDBF_BUF))
            st_cdbuf_put();
    }
    R32(f->vbr + 4 * 4) = (u32)ginst_entry;         /* the debugger's vectors (the state may come from another build) */
    R32(f->vbr + 6 * 4) = (u32)sinst_entry;
    R32(f->vbr + 9 * 4) = (u32)caddr_entry;
    R32(f->vbr + 10 * 4) = (u32)daddr_entry;
    R32(f->vbr + 11 * 4) = (u32)nmi_entry;
    R32(f->vbr + 12 * 4) = (u32)ubr_entry;
    if (mon_vbi_old && R32(f->vbr + 0x100) == mon_vbi_old && gvbi)
    {
        mon_game_vbi = gvbi;                        /* the game's VBLANK handler, through this debugger's hook */
        R32(f->vbr + 0x100) = (u32)vbi_entry;
    }
    slave_find();                                   /* before the slave's start-up writes over its stack */
    slave_prep();
    smpc_idle();
    smpc_cmd(0x02);                                /* SSHON: the slave starts at the game's slave entry, cache clear */
    smpc_idle();
    smpc_cmd(0x19);                                 /* RESENAB: the SMPC isn't loaded, and a game that switched the
                                                       reset button off (loaded from the desktop in Metal Slug's boot:
                                                       black, and reset did nothing) would keep it off */
    if (slave_give() < 0)
        return "LOADED, BUT THE SLAVE CPU DIDN'T START ITS JOB";
    if (st_err)
        return "LOADED, BUT A SECTION FAILED TO READ";
    if (sound && !m68k_ok)
        return "LOADED, BUT THE SOUND CPU DIDN'T START";
    if (cd == -2)
        return "LOADED, BUT NOT THE CD DRIVE";
    if (cd < 0)
        return "LOADED, BUT THE CD DIDN'T TAKE PLAY";
    return 0;
}
