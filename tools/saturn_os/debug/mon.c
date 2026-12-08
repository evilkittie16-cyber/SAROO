/*
 * Saturn OS game debugger (public domain).
 *
 * Runs in CS0 cart RAM (0x22360000) while a game runs; see crt.S. It stops
 * the game's master CPU on:
 *   - the reset button (NMI; the firmware turned the button into an NMI with
 *     SMPC RESENAB, and mon_install does it again),
 *   - a breakpoint: an invalid instruction (0xFFFF) written over the game's
 *     code while it runs and taken out again while it is stopped,
 *   - a step: breakpoints on the next instruction(s) (code in ROM: the CPU's
 *     user break controller, which waits while the game masks interrupts),
 *   - a watchpoint: the user break controller, channel B, on a write,
 *   - a crash: illegal instruction, address error.
 * Then it shows its own screen on VDP2 NBG0 (12 KB of VDP2 RAM and 128 bytes
 * of colour RAM saved first and put back when the game runs again) and reads
 * the pad through the SMPC. The VDP2 registers can't be read back: the game's
 * own settings come back when it writes them again (most games do every
 * frame); the screen mode (TVMD) isn't touched unless Z is pressed.
 */
typedef unsigned int   u32;
typedef signed int     s32;
typedef unsigned short u16;
typedef signed short   s16;
typedef unsigned char  u8;
typedef signed char    s8;

#define R8(a)   (*(volatile u8  *)(a))
#define R16(a)  (*(volatile u16 *)(a))
#define R32(a)  (*(volatile u32 *)(a))

#include "font.h"

/* ---- state shared with crt.S and the OS ---- */

typedef struct
{
    u32 r[16];
    u32 pc, sr, pr, gbr, vbr, mach, macl, type;
} frame_t;

typedef struct
{
    u32  magic, version, install, flags;
    char game[32];
    u32  end, spare[3];
} header_t;

#define HDR         ((volatile header_t *)0x22360000u)
#define FLAG_START  1
#define FLAG_LOAD(f) (((f) >> 8) & 15u)             /* slot + 1 to load once the game is set up (the OS's Games drawer) */
#define AUTO_FRAMES 300                             /* VBLANKs from the game's first one: its CD and screen set up */

/* the last stop, for the OS (DEBUG.LOG at its next start) */
typedef struct
{
    u32  magic, stops;
    frame_t f;
    char why[20];
    char game[32];
    u32  lines, clock;
    u32  vreadable;                                 /* the VDP2 registers read back (1), or not (0) */
    u16  vregs[0x90];                               /* the VDP2 registers as read at the stop (or from the game's copy) */
    u32  vcopy;                                     /* where the game's copy was found (0: none) */
    u32  nrec, nrec_writes;                         /* VDP2 registers seen written by the game, and the writes */
    u32  rec_pc[8];                                 /* where the first traps landed (bit 0: its store found) */
    u32  game_vbi;                                  /* the game's VBLANK-IN handler, run at level 14 (0: none seen) */
    u32  sreg_rec, sreg_ram, sreg_guess;            /* the screen's registers: recorded, from the game's RAM, guessed */
    u16  guessed[16];                               /* the guessed ones' offsets */
    u16  left[16];                                  /* the ones the screen left alone (only for looks, not known) */
    u32  vbi_traps, vbi_fulls, vbi_cut, vbi_offs, vbi_waited;  /* VBLANK handler: traps, full entries, handlers cut short, off spells, VBLANKs that waited */
    u32  ist, smpc_busy;                            /* at the stop: SCU interrupts waiting, SMPC busy (the game's pad read) */
    u32  int_pc, int_sr;                            /* reset button: where the VBLANK interrupt came (the game's main loop) */
    u16  int_code[24];                              /* the code there, from int_pc - 16 */
    u32  dmac[11];                                  /* at the stop: CPU DMA SAR0 DAR0 TCR0 CHCR0 SAR1 DAR1 TCR1 CHCR1 DMAOR, SCU DSTA PPAF */
    u32  slave[24];                                 /* the last load's slave job: result, function, mailbox, tries;
                                                       at the stop: the mailbox, 3 spare, the slave's stack 0x06000FC0-0x06000FFF */
    u32  meas[92];                                 /* the trap count (see meas_snap): frames, first trap's frame, traps
                                                       VDP2 SCU VDP1 not known, most in a frame, its frame, most ticks
                                                       in a frame, ticks, TCR, frames with traps, traps not at the 32
                                                       places, on now, then 8 counts of frames by traps (0, 1-7, 8-15
                                                       ... 256+), 32 places (PC), their traps (bits 30-31 the capture
                                                       there: 0.95 0 not learnt, 1 learnt, 2 the full entry, 3 no store
                                                       near; before, the block), traps without a match flag, traps
                                                       timed (0.95), 2 spare, timings dropped, traps in the stop's
                                                       frame; ticks in clock/8 ticks */
    u32  cap_w[5];                                  /* the capture (step 2): VDP2 registers written since the start, a bit each */
    u32  cap_n[8];                                  /* mon_cap[0-7] */
    u32  cap_diff[60];                              /* 0x80000000 | offset << 16 | the old ways' value, where the shadow
                                                       differed (0: the end; 64 before 1.00) */
    u32  fast[4];                                   /* 1.00: store breakpoint hits taken by mon_sbp_fast timed (mon_tk[7]),
                                                       their ticks ([8]), not timed ([9]); places learnt with their store
                                                       in a call's delay slot (cap_prn) */
    u32  cap_x[8];                                  /* mon_cap[8-15] (0.95) */
    u32  loop[4];                                   /* 0.98, the copy-loop skip: mon_lp[1-4], skips cut short, skips, words
                                                       put in the shadow at the exits, skips not worked out */
    u32  tk[2];                                     /* 0.99: store breakpoint hits' ticks (mon_tk[5]), full entries and hits
                                                       not timed (mon_tk[6]); the rest of mon_tk in meas[88-89], slave[5-7] */
} snap_t;
typedef char snap_fits[sizeof(snap_t) <= 0x600 ? 1 : -1];  /* (below 0x223BF600: BIOSINT.BIN) */

#define SNAP        ((volatile snap_t *)0x223BF000u)
#define SNAP_MAGIC  0x534E4150u                     /* 'SNAP' */

frame_t         mon_frame;
volatile u32    mon_busy;                           /* crt.S: the exception the debugger is in (common sets it, the way
                                                       out clears it once mon_frame is read); 0: the game runs */
u32             mon_game_vbi;                       /* the game's VBLANK-IN handler, called by vbi_entry */
u32             mon_stack[2048];
u32             mon_vec_fix;                        /* 1.02: exception vectors put back after the game wrote its own (vec_keep) */
extern const u32 mon_vec_tab[];                     /* crt.S: vector offset, the debugger's entry; 0 ends it */
extern u32      mon_bss_start[], mon_bss_end[];
extern void     ginst_entry(void), sinst_entry(void), caddr_entry(void), daddr_entry(void), nmi_entry(void), ubr_entry(void),
                vbi_entry(void);

void *memset(void *d, int c, unsigned int n)
{
    u8 *p = d;

    while (n--)
        *p++ = (u8)c;
    return d;
}

void *memcpy(void *d, const void *s, unsigned int n)
{
    u8 *p = d;
    const u8 *q = s;

    while (n--)
        *p++ = *q++;
    return d;
}

/* ---- text ---- */

static char *s_cpy(char *p, const char *s)
{
    while (*s)
        *p++ = *s++;
    *p = 0;
    return p;
}

static char *s_hex(char *p, u32 v, int digits)
{
    int i;

    for (i = digits - 1; i >= 0; i--)
        *p++ = "0123456789ABCDEF"[(v >> (i * 4)) & 15];
    *p = 0;
    return p;
}

static char *s_dec(char *p, s32 v)
{
    char b[12];
    int  n = 0;
    u32  u = v < 0 ? (u32)-v : (u32)v;

    if (v < 0)
        *p++ = '-';
    do
    {
        b[n++] = (char)('0' + u % 10u);
        u /= 10u;
    } while (u);
    while (n)
        *p++ = b[--n];
    *p = 0;
    return p;
}

static char *s_reg(char *p, int r)
{
    *p++ = 'r';
    return s_dec(p, r);
}

/* ---- memory the debugger may read and write ---- */

static int readable(u32 a)
{
    u32 x = a & 0x0FFFFFFFu;

    if (a >= 0xFFFFFE00u)
        return 1;
    if ((a & 0xF0000000u) != 0 && (a & 0xF0000000u) != 0x20000000u)
        return 0;
    return x < 0x00080000u ||                       /* BIOS ROM */
           (x >= 0x00200000u && x < 0x00300000u) || /* low work RAM */
           (x >= 0x02000000u && x < 0x05000000u) || /* cart CS0, CS1 */
           (x >= 0x05A00000u && x < 0x05A80000u) || /* sound RAM */
           (x >= 0x05C00000u && x < 0x05CC0000u) || /* VDP1 RAM, frame buffer */
           (x >= 0x05E00000u && x < 0x05E80000u) || /* VDP2 RAM */
           (x >= 0x05F00000u && x < 0x05F01000u) || /* colour RAM */
           (x >= 0x06000000u && x < 0x08000000u);   /* high work RAM */
}

static int patchable(u32 a)                         /* RAM a breakpoint can go in (never the SAROO's CS1, nor the debugger) */
{
    u32 x = a & 0x0FFFFFFFu;

    if ((a & 0xF0000000u) != 0 && (a & 0xF0000000u) != 0x20000000u)
        return 0;
    if (x >= 0x02360000u && x < 0x023C0000u)
        return 0;                                   /* (its code, data, stack, the last stop) */
    return (x >= 0x00200000u && x < 0x00300000u) || (x >= 0x02000000u && x < 0x04000000u) ||
           (x >= 0x06000000u && x < 0x08000000u);
}

static int codeable(u32 a)                          /* memory code runs from, read without side effects (no registers) */
{
    return (a & 0x0FFFFFFFu) < 0x00080000u ? (a & 0xF0000000u) == 0 || (a & 0xF0000000u) == 0x20000000u :
           patchable(a);
}

/* code goes in through the cached address: the CPU's cache is write-through and
   takes the new word if it holds the line */
#define CODE(a)     R16((a) & 0x0FFFFFFEu)
#define BP_OP       0xFFFFu                         /* not an SH-2 instruction: general illegal instruction */

/* ---- SMPC: commands and the pad ---- */

#define SMPC_IREG(n) R8(0x20100001u + 2u * (n))
#define SMPC_OREG(n) R8(0x20100021u + 2u * (n))
#define SMPC_COM     R8(0x2010001Fu)
#define SMPC_SF      R8(0x20100063u)

static void smpc_wait(void)
{
    int i;

    for (i = 0; i < 300000 && (SMPC_SF & 1); i++)
        ;
}

static void smpc_cmd(int c)
{
    smpc_wait();
    SMPC_SF = 1;
    SMPC_COM = (u8)c;
    smpc_wait();
}

enum
{
    K_RIGHT = 0x8000, K_LEFT = 0x4000, K_DOWN = 0x2000, K_UP = 0x1000, K_START = 0x0800, K_A = 0x0400,
    K_C = 0x0200, K_B = 0x0100, K_R = 0x0080, K_X = 0x0040, K_Y = 0x0020, K_Z = 0x0010, K_L = 0x0008
};

/* pad 1 (or 2) as the SAROO menu reads it: INTBACK, peripheral data only */
static u32 pad_read(void)
{
    u32 bits = 0;
    int p = 0, i;

    smpc_wait();
    SMPC_SF = 1;
    SMPC_IREG(0) = 0x00;
    SMPC_IREG(1) = 0x08;
    SMPC_IREG(2) = 0xF0;
    SMPC_COM = 0x10;
    for (i = 0; i < 300000 && (SMPC_SF & 1); i++)
        ;
    for (i = 0; i < 2; i++)
    {
        u8 id = SMPC_OREG(p);

        if (id == 0xF1)
        {
            bits |= ((u32)SMPC_OREG(p + 2) << 8 | SMPC_OREG(p + 3)) ^ 0xFFFFu;
            p += (SMPC_OREG(p + 1) & 0x0F) + 2;
        }
        else if (id == 0x16 && SMPC_OREG(p + 1) == 0x02)
        {
            bits |= ((u32)SMPC_OREG(p + 2) << 8 | SMPC_OREG(p + 3)) ^ 0xFFFFu;
            break;
        }
        else
            p += 1;
        if (p > 28)
            break;
    }
    SMPC_IREG(0) = 0x40;                            /* break: no more data */
    return bits & 0xFFF8u;
}

/* ---- VDP2: the debugger's screen ---- */

#define VREG(o)     R16(0x25F80000u + (o))
#define TVSTAT      R16(0x25F80004u)
#define VRAM        0x25E00000u
#define MAP_OFF     0x1C000u                        /* 64 x 64 cells, 1 word each (8 KB page) */
#define CHR_OFF     0x1E000u                        /* 128 characters, 4 bits per dot */
#define BACK_OFF    0x1EFFEu                        /* the back screen colour */
#define SAVE_OFF    0x1C000u
#define SAVE_LEN    0x3000u
#define CHR_BASE    (CHR_OFF / 32u)
#define CRAM_OFF    0xF80u                          /* palettes 12-15 of colour bank 7 (2048-colour mode) */
#define CRAM_LEN    0x80u
#define COLS        38                              /* centred: TVs crop the edges (the first column was cut off) */
#define ROWS        28

enum { P_WHITE = 12, P_YELLOW, P_GREEN, P_RED };

static u16  save_vram[SAVE_LEN / 2], save_cram[CRAM_LEN / 2];
static u32  save_ist, save_sf;                      /* the SCU interrupts waiting at the stop, SMPC busy then */
/* The game's sprites: their priorities (0F0-0F6) are written only if known,
   and Metal Slug, which draws nearly everything with sprites over the text,
   sets them once by DMA (guessed in 0.48: its sprites never came back). VDP1
   RAM reads back, so its first command (where every drawing starts) gets the
   END bit while the debugger is up: a game whose VDP1 draws each frame by
   itself shows no sprites then. The word is put back exactly.
   A game that swaps VDP1's frame buffers itself (Metal Slug: its last frame
   stays up while it's stopped) gets them swapped: the one being drawn (the
   only one the CPU sees) is saved in cart RAM, cleared and shown; when the
   game runs on they're swapped back and it's put back, so both are as they
   were. Found by a mark in that buffer surviving a VBLANK (VDP1 swapping by
   itself would have shown it). */
#define VDP1_CMD0   0x25C00000u
#define VDP1_FB     0x25C80000u
#define VDP1_FBCR   R16(0x25D00002u)
#define VDP1_EDSR   R16(0x25D00010u)
#define FB_LEN      0x40000u
#define FB_SAVE     0x22C00000u                     /* CS0, past the game's RAM cart (up to 4 MB at 0x22400000) and the
                                                       CD buffer copy at 0x22800000: free while a game runs (the OS's
                                                       pool is only used on the desktop). It was at 0x22370000, which
                                                       held the debugger to 64 KB */
#define FB_MARK     (VDP1_FB + FB_LEN - 2u)         /* off screen */
static u16  save_cmd0;
static int  fb_swapped;
static void wait_vblank(void);

static void fb_hide(void)
{
    u32 i;
    u16 m;

    fb_swapped = 0;
    for (i = 0; i < 400000 && !(VDP1_EDSR & 2); i++)   /* its drawing over */
        ;
    m = R16(FB_MARK);
    R16(FB_MARK) = 0x5A3C;
    wait_vblank();
    for (i = 0; i < 400000 && (TVSTAT & 8); i++)    /* (a swap is over once VBLANK is) */
        ;
    if (R16(FB_MARK) != 0x5A3C)                     /* VDP1 swaps by itself: left alone */
        return;
    R16(FB_MARK) = m;
    for (i = 0; i < FB_LEN; i += 4)
    {
        R32(FB_SAVE + i) = R32(VDP1_FB + i);
        R32(VDP1_FB + i) = 0;
    }
    VDP1_FBCR = 3;                                  /* manual: swapped at the next VBLANK */
    fb_swapped = 1;
}

static void fb_back(void)                           /* (after VDP1_FBCR = 3 and a VBLANK) */
{
    u32 i;

    if (!fb_swapped)
        return;
    for (i = 0; i < 400000 && (TVSTAT & 8); i++)
        ;
    for (i = 0; i < FB_LEN; i += 4)
        R32(VDP1_FB + i) = R32(FB_SAVE + i);
    fb_swapped = 0;
}
static u32  int_pc, int_sr;                         /* reset button: where the VBLANK interrupt came (mon_main) */
#define SCU_IST     R32(0x25FE00A4u)                /* (written: a 0 bit clears it) */
#define IST_SMPC    0x0180u                         /* System Manager, PAD: the debugger's pad reads raise them */
static int  screen_up, forced, x0;
static int  hires, ddens;                           /* the game's mode (TVMD, VF2: 81C3 = 704 dots, double-density interlace) */
static u32  clock, lines;

static void wait_vblank(void)
{
    int i;

    for (i = 0; i < 400000 && (TVSTAT & 8); i++)
        ;
    for (i = 0; i < 400000 && !(TVSTAT & 8); i++)
        ;
}

static void measure(void)                           /* the game's clock (BIOS) and its lines (the VDP2 line counter as VBLANK starts) */
{
    int i;

    clock = R32(0x06000324u);                       /* 0: 320/640 dots, 1: 352/704 */
    if (clock > 1)
        clock = 0;
    for (i = 0; i < 400000 && (TVSTAT & 8); i++)
        ;
    for (i = 0; i < 400000 && !(TVSTAT & 8); i++)
        ;
    (void)TVSTAT;
    lines = R16(0x25F8000Au) & 0x3FFu;
}

/* The only VDP2 registers the debugger's screen writes (TVMD aside, which
   reads back), and what it writes: NBG0 alone, on top, plain. Everything
   else keeps the game's value, and only these are put back when it runs on.
   The third column: 1 = needed for the screen to show at all, written even
   if the game's value isn't known (then guessed from its copy in RAM);
   0 = only for looks (other layers, sprites, colour effects hidden),
   written only if the game's value is known, so it can be put back. BGON
   is last. */
static const u16 sregs[][3] =
{
    { 0x0E, 0x1000, 1 },                            /* RAMCTL: 2048 colours, banks not split (reads back) */
    { 0x10, 0x04FF, 1 },                            /* CYCA0L: T0 NBG0 names, T1 NBG0 characters */
    { 0x12, 0xFFFF, 1 },                            /* CYCA0U */
    { 0x22, 0, 0 },                                 /* MZCTL: no mosaic */
    { 0x28, 0, 1 },                                 /* CHCTLA: NBG0 16 colours, 1x1 cells */
    { 0x30, 0xC000, 1 },                            /* PNCN0: 1-word names, 12-bit character numbers */
    { 0x3A, 0, 1 },                                 /* PLSZ: 1x1 planes */
    { 0x3C, 0, 1 },                                 /* MPOFN */
    { 0x40, (MAP_OFF / 0x2000u) * 0x0101u, 1 },     /* MPABN0, MPCDN0: the one page */
    { 0x42, (MAP_OFF / 0x2000u) * 0x0101u, 1 },
    { 0x70, 0, 1 }, { 0x72, 0, 1 }, { 0x74, 0, 1 }, { 0x76, 0, 1 },    /* NBG0 scroll 0 */
    { 0x78, 1, 1 }, { 0x7A, 0, 1 }, { 0x7C, 1, 1 }, { 0x7E, 0, 1 },    /* zoom 1.0 */
    { 0x98, 0, 0 },                                 /* ZMCTL */
    { 0x9A, 0, 1 },                                 /* SCRCTL: no line or cell scroll */
    { 0xAC, 0, 0 },                                 /* back screen: one colour */
    { 0xAE, BACK_OFF / 2u, 0 },
    { 0xD0, 0, 0 },                                 /* WCTLA: no windows on NBG0 */
    { 0xE2, 0, 0 },                                 /* SDCTL: no shadow */
    { 0xE4, 7, 1 },                                 /* CRAOFA: NBG0 in colour bank 7 */
    { 0xE8, 0, 0 },                                 /* LNCLEN: no line colour */
    { 0xEA, 0, 0 },                                 /* SFPRMD */
    { 0xEC, 0, 0 },                                 /* CCCTL: no colour calculation */
    { 0xF0, 0, 0 }, { 0xF2, 0, 0 }, { 0xF4, 0, 0 }, { 0xF6, 0, 0 },    /* sprite priorities 0: hidden (only if known: guessed, */
                                                    /* 0.48, Metal Slug's sprites never came back; see vdp1_off) */
    { 0xF8, 7, 1 },                                 /* PRINA: NBG0 at the top */
    { 0x110, 0, 0 },                                /* CLOFEN: no colour offset */
    { 0x20, 1, 1 },                                 /* BGON: NBG0 only */
};
#define N_SREGS     (int)(sizeof sregs / sizeof sregs[0])
static u8   sreg_on[N_SREGS];                       /* written by the screen this stop (set by screen_on) */

static void screen_regs(void)
{
    static const u16 pal[4] = { 0x7FFF, 0x03FF, 0x03E0, 0x001F };   /* white, yellow, green, red (BGR555) */
    int c, y, x;

    wait_vblank();
    for (c = 0; c < N_SREGS; c++)
        if (sreg_on[c])
            VREG(sregs[c][0]) = sregs[c][1];
    R16(VRAM + BACK_OFF) = 0x3082;                  /* dark blue */
    for (c = 0; c < 128; c++)
        for (y = 0; y < 8; y++)
        {
            u32 w = 0, bits = font8[c * 8 + y];

            for (x = 0; x < 8; x++)
                if (bits & (0x80u >> x))
                    w |= 1u << (28 - 4 * x);
            R32(VRAM + CHR_OFF + c * 32 + y * 4) = w;
        }
    for (c = 0; c < 4; c++)
    {
        R16(0x25F00000u + CRAM_OFF + (c * 16) * 2) = 0;
        R16(0x25F00000u + CRAM_OFF + (c * 16 + 1) * 2) = pal[c];
    }
    if (forced)
        VREG(0x00) = (u16)(0x8000u | (clock ? 1u : 0u));
    else                                            /* the game's own mode: NBG0 doubled to fit it */
    {
        if (hires)                                  /* 640/704 dots: each dot twice (zoom 0.5) */
        {
            VREG(0x78) = 0;
            VREG(0x7A) = 0x8000;
        }
        if (ddens)                                  /* double-density interlace (448/480 lines): each line twice */
        {
            VREG(0x7C) = 0;
            VREG(0x7E) = 0x8000;
        }
    }
}

/* The VDP2 registers as read before the debugger's screen, and whether reads
   give back what was written (tested on three registers the screen sets): if
   they do, the game's settings are written back when it runs on. */
#define N_VREGS     0x90
static u16  vregs[N_VREGS], vrb[3];
static int  vreadable = -1;                         /* -1: not tested yet */

/* On hardware only TVMD and RAMCTL (and the status registers) read back. Most
   games keep a copy of all the registers in work RAM and copy it to the VDP2
   in VBLANK (SGL does): found by those two values and a sane layout, it
   gives the rest. 0: none found. */
static u32  vcopy;

static int copy_score(u32 a, u16 tv, u16 rc)
{
    u16 bgon;
    int i, s = 0;

    if (R16(a) != tv || R16(a + 0x0E) != rc)
        return -1;
    bgon = R16(a + 0x20);
    if (bgon == 0 || (bgon & ~0x1F3Fu))
        return -1;
    for (i = 0x10; i < 0x20; i += 2)                /* the VRAM cycle patterns: set by every game */
        if (R16(a + (u32)i) != 0)
            s++;
    if (s < 4)
        return -1;
    if (R16(a + 0xF8) || R16(a + 0xFA) || R16(a + 0xFC))   /* layer priorities */
        s += 4;
    if (R16(a + 0xF0) || R16(a + 0xF2))                    /* sprite priorities */
        s += 2;
    return s;
}

static void find_copy(void)
{
    static const u32 area[2][2] = { { 0x06000000u, 0x06100000u }, { 0x00200000u, 0x00300000u } };
    u16 tv = vregs[0], rc = vregs[7];
    int best = -1, k, s;
    u32 a;

    vcopy = 0;
    for (k = 0; k < 2; k++)
        for (a = area[k][0]; a < area[k][1] - 0x120; a += 2)
            if (R16(a) == tv && (s = copy_score(a, tv, rc)) > best)
            {
                best = s;
                vcopy = a;
            }
    if (vcopy)                                      /* the registers that can't be read: from the copy */
        for (k = 1; k < N_VREGS; k++)
            if (k != 7 && (k < 2 || k > 5))
                vregs[k] = R16(vcopy + (u32)k * 2);
}

/* The game's own writes to the VDP2 registers, recorded as it makes them:
   the user break controller's channel B traps every CPU write to the
   registers (while no watch is set), and the store instruction just before
   the trap gives the address and value. Writes by SCU DMA, or by the slave
   CPU, aren't seen. */
static u16  rec[N_VREGS];
static u32  rec_have[(N_VREGS + 31) / 32];
static int  nrec;                                   /* registers recorded */
static u32  nrec_writes;                            /* traps taken */
static u32  rec_win[(N_VREGS + 31) / 32];           /* recorded since the reset button was last pressed */
static u32  src_of[N_VREGS];                        /* where in work RAM the game copies each one from (0: not seen) */
static int  watch_on, ubc_step;                     /* (the user break controller's other uses) */
static u32  auto_slot, auto_vec;                    /* a load from the desktop waiting: slot + 1; the VBLANK vector watched */
static int  rec_on;                                 /* recording (a few frames after the reset button) */
static int  rec_bg = 0;                             /* and in the background the rest of the time: off. Its traps slowed
                                                       Metal Slug's main loop enough that it missed frames (every other
                                                       one stretched, flickering) before any stop; without it a stop
                                                       still resumes cleanly (the frames after the reset button, the
                                                       game's RAM, the zoom guess). 1: on again, with the VBLANK rules below */
static int  rec_record;                             /* a replayed store may be recorded (background, not a late trap) */
u32         mon_bg_on;                              /* vbi_entry (crt.S): channel B off while the VBLANK handler runs */
u32         mon_vbi_save[2];                        /* the interrupted PC, SR, for vbi_exit */
u32         mon_vbi[5];                             /* vbi_entry: in the VBLANK handler, frames, frames left with channel B off in it,
                                                       a VBLANK waiting for the handler to end, how many waited */
int mon_rec_fast(const u32 *r, u32 pc);

/* The background also traps the writes made in the game's VBLANK handler,
   where most games set up their screen (Metal Slug: only there, when a scene
   changes). A game that copies many registers every frame would pay for it
   every frame: a handler with VBI_CAP traps is heavy, and after VBI_HEAVY
   heavy ones close together channel B is left off in the handler for
   VBI_OFF frames (those games are caught in the frames after the reset
   button anyway). 1: channel B off now, for the rest of this handler. */
#define VBI_CAP     24
#define VBI_HEAVY   3
#define VBI_OFF     64
#define VBI_MAX     200                             /* never more in one handler (a whole setup is 0x90 registers; a VBLANK
                                                       coming in a slowed handler waits for it, see crt.S) */
#define VBI_FULL    200                             /* nor more full entries (a new PC: searched, slower; a scene's setup,
                                                       written once, is many new places: 4 lost Metal Slug's NBG0 zoom) */
static u32  vbi_cur, vbi_n, vbi_nfull, vbi_last_heavy, vbi_nheavy, vbi_offs;
static u32  vbi_traps, vbi_fulls, vbi_cut;          /* (for DEBUG.LOG) */

static int vbi_count(int full)
{
    u32 fr = mon_vbi[1];

    if (!mon_vbi[0])
        return 0;
    if (fr != vbi_cur)
    {
        vbi_cur = fr;
        vbi_n = 0;
        vbi_nfull = 0;
    }
    vbi_traps++;
    if (full)
    {
        vbi_fulls++;
        if (++vbi_nfull == VBI_FULL)
        {
            vbi_cut++;
            return 1;
        }
    }
    if (++vbi_n == VBI_MAX)
    {
        vbi_cut++;
        return 1;
    }
    if (vbi_n != VBI_CAP)
        return 0;
    if (fr - vbi_last_heavy > VBI_OFF + 8)          /* quiet a while: start counting again */
        vbi_nheavy = 0;
    vbi_last_heavy = fr;
    if (++vbi_nheavy < VBI_HEAVY)
        return 0;
    mon_vbi[2] = VBI_OFF;
    vbi_offs++;
    return 1;
}

/* the breakpoints (see ui, step_arm), here for real_code */
#define MAX_BP      8

static u32  bp[MAX_BP], start_bp;
static u16  bp_old[MAX_BP];
static int  nbp, bps_in;
static u32  tmp[2];
static u16  tmp_old[2];
static int  ntmp;
static u32  step_from;                              /* the instruction a step (or the pass over a breakpoint) runs */
static u32  step_nx[2];                             /* where it goes next (step_record: stopped right after it) */
static int  step_nn;

/* store breakpoints (see sbp_put) */
#define MAX_SBP     32
#define SBP_TRIES   8                               /* hits without a watched write: taken out */
#define SBP_AGE     60                              /* frames without a watched write: may give its place to another */
static u32  sbp[MAX_SBP];
static u16  sbp_old[MAX_SBP];
static u8   sbp_hits[MAX_SBP], sbp_vdp[MAX_SBP];
static u32  sbp_seen[MAX_SBP];                      /* mon_frames when planted or last hit by a watched write */
typedef struct
{
    u16 x;                                          /* displacement */
    u8  base, vreg, xr, pre, sz, pad;               /* base 16: GBR; xr: + R0; pre: @-Rn; sz 0: not decoded yet */
} sbpd_t;
static sbpd_t sbp_d[MAX_SBP];                       /* 1.00: each one's store as its first hit decoded it (sbp_hit), for
                                                       mon_sbp_fast */
static int  nsbp;
static u8   sbp_gen = 1;                            /* counts the stops (sbps_remove): cap_t.gen */

/* Full capture, step 2 (CAPTURE-DESIGN.md): the last value the game wrote
   to each VDP2 register since its start. meas_fast (crt.S) looks each trap's
   PC up in mon_capt (hashed as mon_mpc: PC >> 1 & 255) and puts a VDP2
   write in mon_capv / mon_capw itself. A PC not there goes through the full
   entry, where cap_learn looks at the stores that can have made the trap
   (window): one it can work out, on a straight path to the trap, is learnt;
   with none near, the trap is only counted (kind 3: held while the game
   masked interrupts, or a store in a delay slot elsewhere); the rest get
   store breakpoints, which record exactly (sbp_hit), and the writes it
   could work out are recorded. Stores in delay slots can't have a store
   breakpoint: recorded only where they can be worked out. A stop puts back
   what's in the shadow (cap_merge). The shadow has only what was certain;
   the old ways (rec_put: the reset button's frames, the game's RAM, its
   copy) are kept apart, for DEBUG.LOG's list of where they differ. With
   the capture on, the reset button's frames reach the old ways only
   through store breakpoints (sbp_hit): their other writes go to the
   shadow alone (meas_fast, cap_learn). */
typedef struct
{
    u32 pc;                                         /* 0: empty */
    u16 op;                                         /* the code at pc when learnt (meas_fast checks it) */
    u8  kind, base;                                 /* kind 0: the full entry (store breakpoints), 1 word, 2 long, 3 no store
                                                       near (counted); base 16: GBR */
    s16 add;                                        /* the address: R[base] + add (+ R[xreg]) */
    u8  vreg, xreg;                                 /* the value's register; xreg 0xFF: none */
    u16 op_s;                                       /* the store's code, at pc + soff * 2 (meas_fast checks it) */
    s8  soff;
    u8  gen;                                        /* kind 0: store breakpoints planted for it since the last stop (sbp_gen);
                                                       kinds 1, 2: 0x80 | m for a copy loop's store, its value loaded from
                                                       @Rm+ (meas_fast: it must still be the word, the long, at R[m] - size,
                                                       else the trap isn't from a later pass), else 0 */
} cap_t;
typedef char cap_t_fits[sizeof(cap_t) == 16 && __builtin_offsetof(cap_t, add) == 8 && __builtin_offsetof(cap_t, vreg) == 10 &&
                        __builtin_offsetof(cap_t, xreg) == 11 && __builtin_offsetof(cap_t, op_s) == 12 &&
                        __builtin_offsetof(cap_t, soff) == 14 ? 1 : -1];    /* (meas_fast's offsets) */
#define CAP_N       256
#define CAP_KEEP    60                              /* frames a learnt place keeps its slot from another, unused */
cap_t       mon_capt[CAP_N];
u32         mon_capu[CAP_N];                        /* the frame each slot's place was last taken by meas_fast (or learnt) */
u32         mon_capx[CAP_N];                        /* 0.98: a copy loop's place (gen 0x80 | m): the loop's exit (loop_exit),
                                                       where channel A traps while channel B is off (mon_loop_arm); 0: none */
u32         mon_lp[9];                              /* 0.98, the copy-loop skip: [0] the exit armed (0: none), [1] skips cut
                                                       short (a VBLANK came, vbi_entry; the break unit set again, a stop),
                                                       [2] skips, [3] words put in the shadow at their exits, [4] skips whose
                                                       words couldn't be worked out at the exit, then the armed one's [5]
                                                       slot, [6] its first word's source, [7] its address, [8] size */
u32         mon_tk[10];                             /* 0.99, each trap kind timed (clock/8 FRT ticks, as meas_fast): [0]
                                                       copy-loop exit traps (crt.S), [1] their ticks, [2] full entries (type
                                                       12), [3] their ticks, [4] store breakpoint hits, [5] their ticks (both
                                                       mon_main: the entry's and way out's assembly not in it), [6] those two
                                                       not timed (0x1000 ticks or more: the FRC cleared, or a stop); 1.00:
                                                       [7] store breakpoint hits taken by mon_sbp_fast, [8] their ticks
                                                       (its C only), [9] not timed */
static u32  cap_prn;                                /* 1.00: places learnt with their store in a call's delay slot (cap_prput) */
u16         mon_capv[N_VREGS];
u8          mon_capw[N_VREGS];
u32         mon_cap[16];                            /* [0] VDP2 writes recorded by meas_fast, [1] its writes to the other
                                                       blocks (SCU, VDP1: step 3), [2] times a place was learnt, [3]
                                                       traps (full entry, self, step, a stop) with a store not worked
                                                       out (counted; store breakpoints on the stores where they can
                                                       go, once a stop), [4] recorded at store breakpoints, [5]
                                                       traps sent to the full entry, [6] pauses (the break unit used for
                                                       something else, from the game's start too: a desktop load
                                                       waiting; a state load, the shadow then what the state knew), [7]
                                                       registers put back from the shadow at the
                                                       last stop, [8] traps with no store near that wrote a watched
                                                       address (held, a store in a delay slot elsewhere, a learnt
                                                       place's store that wrote work RAM this time), [9] traps that came
                                                       inside the debugger's own entry (crt.S), [10] store breakpoints
                                                       refused (the table full), [11] held traps seen at the full entry
                                                       (after an ldc to SR, a return), or held at a stop's entry (their
                                                       flags cleared there: they may never come), [12] VDP2 writes
                                                       recorded at full entries (worked out from the registers), [13]
                                                       learns refused: the slot another place's, in use (CAP_KEEP; a
                                                       place's first trap in a frame there, a second takes it), [14]
                                                       the BIOS dispatcher's last IMS write's traps, held to the PC
                                                       its interrupt came at (crt.S ubr_entry: skipped, not in the
                                                       trap counts), [15] 1: its code the BIOS's (disp_known) */
u32         mon_trap_flags;                         /* meas_fast: the trap's match flags (BRCR & 0x8080), for cap_learn */
u32         mon_self;                               /* crt.S: a capture trap came inside the debugger's own entry
                                                       (the stack pointer there) */
u32         mon_arm_b;                              /* crt.S's way out: BBRB to set after its own writes to the game's
                                                       stack (a watch: they'd match it), else 0 */
u32         mon_nmi;                                /* crt.S: the reset button came while the debugger ran (or in its own
                                                       code): taken when it's done */
static u32  cap_diff[64];                           /* at that stop: 0x80000000 | offset << 16 | the value the old ways gave */
static int  ncap_diff, cap_was_on;
static int  meas_on(void);
static int  sbp_find(u32 a);
static int  bp_find(u32 a);

static int watched(u32 a)                           /* an address the capture's break channels match (crt.S: the same masks) */
{
    return (a & 0xDFFFFE00u) == 0x05F80000u;        /* channel B: 0x05F8/0x25F8 xxxx, the first 0x200 bytes (0.97: VDP2's
                                                       registers only; channel A no longer VDP1's) */
}

static int is_vreg(u32 a)                           /* a VDP2 register the shadow keeps */
{
    return (a & 0xDFFFFE00u) == 0x05F80000u && (a & 0x1FFu) < N_VREGS * 2u;
}

/* the game's code at a, under any of the debugger's breakpoints */
static u16 real_code(u32 a)
{
    u16 o = CODE(a);
    int i;

    if (o != BP_OP)
        return o;
    if ((i = sbp_find(a)) >= 0)
        return sbp_old[i];
    if (bps_in && (i = bp_find(a)) >= 0)
        return bp_old[i];
    for (i = 0; i < ntmp; i++)
        if (tmp[i] == (a & ~1u))
            return tmp_old[i];
    return o;
}

static void cap_set(u32 a, u16 v)                   /* the shadow: VDP2 register at a written with v */
{
    if (!is_vreg(a))
        return;
    mon_capv[(a & 0x1FFu) / 2] = v;
    mon_capw[(a & 0x1FFu) / 2] = 1;
}

static void rec_put(u32 a, u16 v)                   /* the old ways: recorded (not the shadow) */
{
    u32 o = (a & 0x1FFu) / 2;

    if ((a & 0x1FFFFE00u) != 0x05F80000u || o >= N_VREGS)
        return;
    if (!(rec_have[o >> 5] & (1u << (o & 31))))
    {
        rec_have[o >> 5] |= 1u << (o & 31);
        nrec++;
    }
    rec_win[o >> 5] |= 1u << (o & 31);
    rec[o] = v;
}

/* The trap comes a few instructions after the store, and never between a
   branch and its delay slot: in a copy loop it lands at the loop's top or
   exit, with the pointer already moved on (Metal Slug: mov.w r2,@r4; bf/s;
   add #2,r4). So the store is looked for around the trap, and the
   instructions run since it are replayed for the registers it used: an
   add #imm to its pointer is taken off again; any other change to the
   pointer or the value, and that write is skipped rather than guessed. */
#define REC_BACK    8                               /* instructions looked at before the trap */
#define REC_AHEAD   5                               /* and from it on (a loop's top) */
static u32  rec_pc[8];                              /* the first places traps landed, for DEBUG.LOG */
static int  nrec_pc;

/* what op does to register r: 0 nothing, 1 changes it, 2 adds *imm to it */
static int reg_effect(u16 op, u32 r, s32 *imm)
{
    u32 n = (op >> 8) & 15, m = (op >> 4) & 15, lo = op & 15, lb = op & 255;

    switch (op >> 12)
    {
    case 0x0:
        if (lo == 0xF && (n == r || m == r))        /* mac.l @Rm+,@Rn+ */
            return 1;
        if (n != r)                                 /* mov.x @(R0,Rm),Rn; stc; sts; movt */
            return 0;
        return lo == 0xC || lo == 0xD || lo == 0xE || lb == 0x02 || lb == 0x12 || lb == 0x22 ||
               lb == 0x0A || lb == 0x1A || lb == 0x2A || lb == 0x29;
    case 0x2:
        if (n == r && (lo == 4 || lo == 5 || lo == 6))
        {
            *imm = lo == 4 ? -1 : lo == 5 ? -2 : -4;
            return 2;
        }
        return n == r && (lo == 9 || lo == 0xA || lo == 0xB || lo == 0xD);
    case 0x3:
        return n == r && (lo == 4 || lo == 8 || lo == 0xA || lo == 0xB || lo == 0xC || lo == 0xE || lo == 0xF);
    case 0x4:
        if (lo == 0xF && m == r)                    /* mac.w @Rm+,@Rn+ */
            return 1;
        if (n != r)
            return 0;
        if (lb == 0x02 || lb == 0x03 || lb == 0x12 || lb == 0x13 || lb == 0x22 || lb == 0x23)
        {
            *imm = -4;
            return 2;
        }
        if (lb == 0x06 || lb == 0x07 || lb == 0x16 || lb == 0x17 || lb == 0x26 || lb == 0x27)
        {
            *imm = 4;
            return 2;
        }
        return lb == 0x00 || lb == 0x01 || lb == 0x04 || lb == 0x05 || lb == 0x08 || lb == 0x09 ||
               lb == 0x10 || lb == 0x18 || lb == 0x19 || lb == 0x20 || lb == 0x21 || lb == 0x24 ||
               lb == 0x25 || lb == 0x28 || lb == 0x29 || lo == 0xF;
    case 0x5:
    case 0x9:
    case 0xD:
    case 0xE:
        return n == r;
    case 0x6:
        if (n == r)
            return 1;
        if (m == r && (lo == 4 || lo == 5 || lo == 6))
        {
            *imm = lo == 4 ? 1 : lo == 5 ? 2 : 4;
            return 2;
        }
        return 0;
    case 0x7:
        if (n != r)
            return 0;
        *imm = (s8)(op & 255);
        return 2;
    case 0x8:
        return r == 0 && (n == 4 || n == 5);
    case 0xC:
        return r == 0 && ((n >= 4 && n <= 7) || n == 9 || n == 0xA || n == 0xB);
    default:
        return 0;
    }
}

static int replay(u32 from, u32 to, u32 base, int vreg, int xreg, s32 *delta)    /* 0: can't tell (vreg -1: not looked at) */
{
    u32 pc;

    for (pc = from; pc != to; pc += 2)
    {
        u16 o;
        s32 imm = 0;
        int e;

        if (!readable(pc) || pc - from > 64)
            return 0;
        o = real_code(pc);
        if (base == 16 && ((o & 0xF0FF) == 0x401E || (o & 0xF0FF) == 0x4017))
            return 0;                               /* (ldc Rm,GBR; ldc.l @Rm+,GBR: the base changed) */
        if (base < 16)
        {
            e = reg_effect(o, base, &imm);
            if (e == 1)
                return 0;
            if (e == 2)
                *delta += imm;
        }
        if ((vreg >= 0 && reg_effect(o, (u32)vreg, &imm)) || (xreg >= 0 && reg_effect(o, (u32)xreg, &imm)))
            return 0;
    }
    return 1;
}

/* A store decoded: which registers give its address and value. All of it
   depends only on the code (the replay of the instructions since the store
   gives a fixed delta), so it is worked out once per trap PC and kept;
   each later trap there takes the registers' values and is done. */
typedef struct
{
    u32 pc;                                         /* the trap's PC; 0: an empty entry */
    u16 op_t, op_s;                                 /* the code at the trap and the store, checked on each use */
    u32 s;                                          /* the store; 0: nothing found for this trap */
    s32 delta;                                      /* added to the base since the store */
    u16 x;                                          /* displacement */
    s8  base, vreg, xreg, lng;                      /* base 16: GBR; xreg -1: none */
} memo_t;

/* the store at s, then the instructions from..to and from2..to2 (not
   including the ends): 1 if it is a word or long store whose registers
   weren't changed since (other than the base moved by a known amount;
   val 0: the address's registers only, its value's may have changed) */
static int rec_decode(u32 s, u16 op, u32 from, u32 to, u32 from2, u32 to2, int val, memo_t *d)
{
    u32 n, m, x, base;
    int lng, vreg, xreg;
    s32 delta = 0;

    if (!readable(s) || !readable(s + 1) || (s & 1))
        return 0;
    n = (op >> 8) & 15;
    m = (op >> 4) & 15;
    vreg = (int)m;
    xreg = -1;
    x = 0;
    switch (op >> 12)
    {
    case 0x2:                                       /* mov.w/l Rm,@Rn and @-Rn (Rn already decremented) */
        if ((op & 15) != 1 && (op & 15) != 2 && (op & 15) != 5 && (op & 15) != 6)
            return 0;
        base = n;
        lng = (op & 15) == 2 || (op & 15) == 6;
        break;
    case 0x0:                                       /* mov.w/l Rm,@(R0,Rn) */
        if ((op & 15) != 5 && (op & 15) != 6)
            return 0;
        base = n;
        xreg = 0;
        lng = (op & 15) == 6;
        break;
    case 0x1:                                       /* mov.l Rm,@(disp,Rn) */
        base = n;
        x = (op & 15u) * 4;
        lng = 1;
        break;
    case 0x8:                                       /* mov.w R0,@(disp,Rn) */
        if (n != 1)
            return 0;
        base = m;
        x = (op & 15u) * 2;
        vreg = 0;
        lng = 0;
        break;
    case 0xC:                                       /* mov.w/l R0,@(disp,GBR) */
        if (n != 1 && n != 2)
            return 0;
        lng = n == 2;
        base = 16;                                  /* GBR: no instruction here changes it */
        x = (op & 255u) * (lng ? 4u : 2u);
        vreg = 0;
        break;
    default:
        return 0;
    }
    if (!replay(from, to, base, val ? vreg : -1, xreg, &delta) || !replay(from2, to2, base, val ? vreg : -1, xreg, &delta))
        return 0;                                   /* (replayed: what changed the registers since) */
    d->op_s = op;
    d->s = s;
    d->delta = delta;
    d->x = (u16)x;
    d->base = (s8)base;
    d->vreg = (s8)vreg;
    d->xreg = (s8)xreg;
    d->lng = (s8)lng;
    return 1;
}

static u32 store_addr(const memo_t *d, const u32 *r, u32 gbr)   /* where the decoded store wrote, with these registers */
{
    return (d->base < 16 ? r[(int)d->base] : gbr) - (u32)d->delta + d->x + (d->xreg >= 0 ? r[0] : 0u);
}

/* the decoded store with these register values (r0-r15, gbr): 1 if it
   wrote a VDP2 register. Recorded (the old ways) only in the background
   (rec_record): in the frames after the reset button the store
   breakpoints, which are exact, record instead. A trap held while the game
   masked interrupts lands where it unmasks them (an ldc to SR just before):
   not recorded (trap_late), as the replay can't see how far the game went
   meanwhile. */
static int rec_apply(const memo_t *d, const u32 *r, u32 gbr)
{
    u32 a, v;

    a = store_addr(d, r, gbr);
    if ((a & 0x1FFFFE00u) != 0x05F80000u || (a & 0x1FFu) >= N_VREGS * 2u)
        return 0;
    if (rec_record)
    {
        v = r[(int)d->vreg];
        if (d->lng)
        {
            rec_put(a, (u16)(v >> 16));
            rec_put(a + 2, (u16)v);
        }
        else
            rec_put(a, (u16)v);
    }
    return 1;
}

static int is_ldc_sr(u16 o)                         /* ldc Rm,SR; ldc.l @Rm+,SR */
{
    return (o & 0xF0FF) == 0x400E || (o & 0xF0FF) == 0x4007;
}

/* The trap was held while the game masked interrupts and came as it
   unmasked them: the CPU takes no interrupt right after an ldc to SR, so
   one instruction after it; after the BIOS's rts; ldc r1,sr one after the
   return (pr: the trap at the return address + 2, or at it). Its store
   may be anywhere before (Virtua Fighter 2, 06056F2E). The trap of the
   BIOS's interrupt dispatcher's last IMS write, held until its rte, lands
   at any PC of the game: crt.S skips it there (its frame below the stack
   pointer, mon_cap[14]; also a frame an interrupt nested in the
   dispatcher's last instructions overwrote in part, only its whole words
   compared; counted in mon_cap[11] too while VBLANK-IN's level entry is
   15), never seen here while the dispatcher is the BIOS's (mon_cap[15]);
   else it is taken as the stores near that PC,
   recorded again after the handler's writes (one to the same register
   lost), or counted (none near). The same with a game handler's own rte
   (one it put in its vector, the VBLANK handler too): its trap, held
   until the rte or a store just before it, lands at the interrupted PC
   and is taken as the stores there (meas_fast's too at a learnt place):
   the handler's write lost, not counted (CAPTURE-DESIGN.md: not seen at
   all). */
static int trap_late(u32 t, u32 pr)
{
    if (!readable(t - 4) || (t & 1))
        return 1;
    return is_ldc_sr(real_code(t - 2)) || is_ldc_sr(real_code(t - 4)) || pr == t || pr == t - 2;
}

/* What was found for each trap PC (or that nothing was): games write their
   VDP2 registers from the same few places every frame, hundreds of times. */
#define REC_MEMO 32
static memo_t memo[REC_MEMO];
static int memo_next;

static memo_t *memo_find(u32 t)
{
    int i;

    for (i = 0; i < REC_MEMO; i++)
        if (memo[i].pc == t && t)
        {
            memo_t *d = &memo[i];

            if (real_code(t) == d->op_t && (!d->s || real_code(d->s) == d->op_s))
                return d;
            d->pc = 0;                              /* the code there changed (another part of the game loaded) */
        }
    return 0;
}

static void memo_put(u32 t, const memo_t *d)
{
    memo_t *e;
    int i;

    for (i = 0; i < REC_MEMO; i++)                  /* (one entry a PC: the newest) */
        if (memo[i].pc == t)
            memo[i].pc = 0;
    e = &memo[memo_next];
    memo_next = (memo_next + 1) % REC_MEMO;
    if (d)
        *e = *d;
    else
        e->s = 0;
    e->op_t = real_code(t);
    e->pc = t;
}

static int rec_try(const frame_t *f, u32 s, u32 from, u32 to, u32 from2, u32 to2)
{
    memo_t d;

    if (!readable(s) || (s & 1) || !rec_decode(s, real_code(s), from, to, from2, to2, 1, &d) || !rec_apply(&d, f->r, f->gbr))
        return 0;
    memo_put(f->pc, &d);
    return 1;
}

static int rec_search(const frame_t *f)             /* the store behind this trap, looked for */
{
    u32 t = f->pc, s, b, e, top;
    int k;

    for (k = 1; k <= REC_BACK; k++)                 /* before the trap: it ran, then everything up to the trap */
        if (rec_try(f, t - (u32)k * 2, t - (u32)k * 2 + 2, t, t, t))
            return 1;
    for (k = 0; k < REC_AHEAD; k++)                 /* from the trap on: a loop's store, then its branch back */
    {
        u16 o;

        s = t + (u32)k * 2;
        for (b = s + 2; b < s + 12 && readable(b + 3); b += 2)
        {
            o = real_code(b);
            if ((o & 0xFD00) == 0x8D00 || (o & 0xFD00) == 0x8900 || (o >> 12) == 0xA)
                break;                              /* bt(/s), bf(/s), bra: a branch with its target known */
        }
        if (b >= s + 12 || !readable(b + 3))
            continue;
        o = real_code(b);
        if ((o >> 12) == 0xA)
            top = b + 4 + (u32)(((s32)((u32)o << 20)) >> 19);
        else
            top = b + 4 + (u32)((s32)(s8)(o & 255) * 2);
        e = b + ((o & 0x0400) || (o >> 12) == 0xA ? 4u : 2u);   /* delayed: the slot too */
        if (top > t || top + 64 < t)                /* back to the loop's top, at or before the trap */
            continue;
        if (rec_try(f, s, s + 2, e, top, t))        /* the rest of the loop, then its top up to the trap */
            return 1;
    }
    if (readable(t) && !(t & 1))
        memo_put(t, 0);                             /* nothing found here: not searched again */
    return 0;
}

static int rec_trap(const frame_t *f)               /* the store behind this trap: 1 if found and recorded */
{
    memo_t *d = readable(f->pc) && !(f->pc & 1) ? memo_find(f->pc) : 0;

    if (d)
    {
        if (!d->s)
            return 0;
        if (rec_apply(d, f->r, f->gbr))
            return 1;
        d->pc = 0;                                  /* (not a VDP2 write this time: searched again) */
    }
    return rec_search(f);
}

/* Recording runs only for a few frames after the reset button is pressed,
   then the game stops (trapping every write all the time slowed games enough
   to spoil their picture). For the stores the replay can't work out (the
   address register reloaded before the trap lands), the store instructions
   around the trap get a breakpoint: when one is reached the registers are
   exact; the store is done by the debugger and the game goes on after it. */
#define REC_FRAMES  4                               /* the first finds the stores, the rest record them exactly */
u32         mon_rec_frames;                         /* counted down by vbi_entry (crt.S): 0 = stop */
extern u32  mon_frames;

static int delayed_branch(u16 o)
{
    return (o >> 12) == 0xA || (o >> 12) == 0xB || (o & 0xFF00) == 0x8D00 || (o & 0xFF00) == 0x8F00 ||
           (o & 0xF0FF) == 0x0003 || (o & 0xF0FF) == 0x0023 || (o & 0xF0FF) == 0x400B ||
           (o & 0xF0FF) == 0x402B || o == 0x000B || o == 0x002B;
}

static int store_size(u16 o)                        /* word or long stores the debugger can do: 2 or 4, else 0 */
{
    switch (o >> 12)
    {
    case 0x2:
        return (o & 15) == 1 || (o & 15) == 5 ? 2 : (o & 15) == 2 || (o & 15) == 6 ? 4 : 0;
    case 0x0:
        return (o & 15) == 5 ? 2 : (o & 15) == 6 ? 4 : 0;
    case 0x1:
        return 4;
    case 0x8:
        return (o & 0x0F00) == 0x0100 ? 2 : 0;
    case 0xC:
        return (o & 0x0F00) == 0x0100 ? 2 : (o & 0x0F00) == 0x0200 ? 4 : 0;
    default:
        return 0;
    }
}

static int writes_mem(u16 o)                        /* the stores the capture looks at: 1 byte, 2 word, 4 long, else 0 */
{
    switch (o >> 12)
    {
    case 0x2:
        return (o & 15) == 0 || (o & 15) == 4 ? 1 : store_size(o);
    case 0x0:
        return (o & 15) == 4 ? 1 : store_size(o);
    case 0x8:
    case 0xC:
        return (o & 0x0F00) == 0 ? 1 : store_size(o);
    default:
        return store_size(o);
    }
}

static int store_base(u16 o)                        /* a store's base register (16: GBR) */
{
    return (o >> 12) == 0xC ? 16 : (o >> 12) == 0x8 ? (int)((o >> 4) & 15) : (int)((o >> 8) & 15);
}

static void sbp_forget(int i)                       /* out of the table (the code there the game's again) */
{
    nsbp--;
    sbp[i] = sbp[nsbp];
    sbp_old[i] = sbp_old[nsbp];
    sbp_hits[i] = sbp_hits[nsbp];
    sbp_vdp[i] = sbp_vdp[nsbp];
    sbp_seen[i] = sbp_seen[nsbp];
    sbp_d[i] = sbp_d[nsbp];
}

static int sbp_find(u32 a)
{
    int i;

    for (i = 0; i < nsbp; i++)
        if (sbp[i] == a)
        {
            if (CODE(a) == BP_OP)
                return i;
            sbp_forget(i);                          /* the game loaded other code over it: not one any more */
            return -1;
        }
    return -1;
}

/* A VDP2 register store at s (registers exact, before it runs) whose value
   was loaded just before from work RAM (mov.w/l @Rm or @Rm+, as games copy
   their register buffer): where from is kept, so at a stop the game's
   current value can be read there even if it wasn't written lately. */
static void rec_learn(const frame_t *f, u32 s, const memo_t *d, u32 a, int size)
{
    int k;

    for (k = 1; k <= 4; k++)
    {
        u32 l = s - (u32)k * 2, n, m, p, src;
        u16 o;
        s32 dm = 0, imm = 0;

        if (!readable(l))
            return;
        o = real_code(l);
        if (delayed_branch(o) || (o & 0xFD00) == 0x8900)
            return;                                 /* (only a straight path: no branch in between) */
        n = (o >> 8) & 15;
        m = (o >> 4) & 15;
        if ((int)n == d->vreg && ((o & 0xF00F) == (size == 4 ? 0x6002u : 0x6001u) || (o & 0xF00F) == (size == 4 ? 0x6006u : 0x6005u)))
        {
            if (m == n || m == 15)
                return;                             /* (not the stack: gone by the stop) */
            if (o & 4)
                dm = size;                          /* @Rm+ */
            for (p = l + 2; p < s; p += 2)
            {
                u16 q = real_code(p);
                int e = reg_effect(q, m, &imm);

                if (e == 1 || reg_effect(q, n, &imm))
                    return;
                if (e == 2)
                    dm += imm;
            }
            src = f->r[m] - (u32)dm;
            if ((src & 1) || (!((src & 0x0FFFFFFFu) >= 0x06000000u && (src & 0x0FFFFFFFu) < 0x06100000u) &&
                              !((src & 0x0FFFFFFFu) >= 0x00200000u && (src & 0x0FFFFFFFu) < 0x00300000u)))
                return;
            src_of[(a & 0x1FFu) / 2] = src;
            if (size == 4 && (a & 0x1FFu) / 2 + 1 < N_VREGS)
                src_of[(a & 0x1FFu) / 2 + 1] = src + 2;
            return;
        }
        if (reg_effect(o, (u32)d->vreg, &imm))
            return;                                 /* the value made some other way */
    }
}

static void sbp_drop(int i)                         /* the game's instruction put back (if the breakpoint is still there) */
{
    if (CODE(sbp[i]) == BP_OP)
        CODE(sbp[i]) = sbp_old[i];
    sbp_forget(i);
}

static void gen_wrap(void);

static void sbps_remove(void)
{
    while (nsbp)
        sbp_drop(nsbp - 1);
    if (++sbp_gen == 0)                             /* (the places' store breakpoints planted again at their next trap) */
    {
        sbp_gen = 1;
        gen_wrap();                                 /* (wrapped: what holds an old count forgotten) */
    }
}

static int ends_path(u16 o)                         /* bra, braf, jmp, rts, rte: what follows (after the slot) may be data */
{
    return (o >> 12) == 0xA || (o & 0xF0FF) == 0x0023 || (o & 0xF0FF) == 0x402B || o == 0x000B || o == 0x002B;
}

static int is_call(u16 o)                           /* bsr, bsrf, jsr */
{
    return (o >> 12) == 0xB || (o & 0xF0FF) == 0x0003 || (o & 0xF0FF) == 0x400B;
}

static int branch_to(u32 p, u16 o, u32 *to)         /* bt, bf, bt/s, bf/s, bra, bsr at p: 1, and where to */
{
    if ((o & 0xF900) == 0x8900)
        *to = p + 4 + (u32)((s32)(s8)(o & 255) * 2);
    else if ((o >> 12) == 0xA || (o >> 12) == 0xB)
        *to = p + 4 + (u32)(((s32)((u32)o << 20)) >> 19);
    else
        return 0;
    return 1;
}

/* A store breakpoint on the store at s (the game's code, a word or long
   store, not in a delay slot: the debugger couldn't go on after it). The
   table full: the one longest without a watched write gives its place, if
   that's SBP_AGE frames; else refused (counted). 1: in. */
static int sbp_put(u32 s)
{
    u16 o;
    int i, old = -1;

    if (sbp_find(s) >= 0)
        return 1;
    if (!patchable(s) || !patchable(s - 2) || (s & 1))
        return 0;
    o = CODE(s);
    if (!store_size(o) || delayed_branch(real_code(s - 2)))
        return 0;                                   /* (or another of the debugger's breakpoints there) */
    if (nsbp >= MAX_SBP)
    {
        for (i = 0; i < nsbp; i++)
            if (mon_frames - sbp_seen[i] > SBP_AGE && (old < 0 || mon_frames - sbp_seen[i] > mon_frames - sbp_seen[old]))
                old = i;
        if (old < 0)
        {
            mon_cap[10]++;
            return 0;
        }
        sbp_drop(old);
    }
    sbp[nsbp] = s;
    sbp_old[nsbp] = o;
    sbp_hits[nsbp] = 0;
    sbp_vdp[nsbp] = 0;
    sbp_seen[nsbp] = mon_frames;
    sbp_d[nsbp].sz = 0;                             /* (decoded at its first hit, through the full entry) */
    nsbp++;
    CODE(s) = BP_OP;
    return 1;
}

/* The stores that can have made the trap at f->pc (cap_learn, mon_self, the
   frames after the reset button): in cand[]. The trap comes 2-3
   instructions after its store (REC_LAT: up to 5 allowed), never between a
   branch and its delay slot. Looked at:
   - before the trap, the straight code into it: from after a call, or
     after a jump only from a branch's target (what follows a jump may be
     literal data: a word there that looks like a call is one only if code
     reaches it, or PR came from it), and not a word a PC-relative load
     reads; in the first 64 instructions of a called function (PR: the
     call, before it calls anything) or of the game's VBLANK handler
     (vbi_entry's rte goes there, PR left as the code the interrupt came in
     had it), from the nearer start; at a called function's first
     instructions, the caller's last ones too: the call's delay slot (where
     compilers put a store) and before it;
   - from the trap on, a short loop's store (the trap at the loop's top,
     the store before its branch back: Metal Slug's copy loop).
   Each is worked out with the registers now (the instructions since
   replayed): one that wrote somewhere else isn't a candidate (nor one
   whose value's register changed since but whose address wasn't watched).
   known: it wrote a watched address (a word or long store, aligned);
   straight: nothing goes into the code between it and the trap (a bt/bf
   from 256 bytes, a bra/bsr from 4 KB, a long near holding the address: a
   jmp's literal, a jump table), else it may not have run just before. The
   caller's: nothing into the function's start up to the trap (a long
   holding the start too, unless the call is known to go there: a bsr, a
   jsr or bsrf whose register a literal loaded just before, call_lit; a
   bsr sets PR, so it's not this trap's way), nor into its own code from
   the store to the call, and no code falling into the start (falls_into:
   falling in leaves PR as an earlier call to it set it). Where a jsr's
   register was computed, the function is where it points now (it may
   have changed it); if that's not near the trap, where the call went
   isn't known: when the code into the trap begins within 4 instructions
   (not at a call's return), it may be that function's start, so a store
   in the call's slot or just before it is counted and the place never
   learnt (another caller's may make a later trap: us). A loop's store is
   straight only if nothing goes into the loop from the trap on (but its
   own branch back), its top can't have been reached by falling in with a
   store, a call or an ldc to SR just before (its first pass: its store
   hasn't run yet), the trap isn't within 4 instructions of a called
   function's start or the VBLANK handler's, the code from it running
   into the trap (the call's slot, the code before: the first pass's
   trap), nor us, and only a copy's, its value
   loaded from @Rm+ and still the word (long) at R[m] - size (loop_src:
   meas_fast checks the same for a learnt one; it tells a later pass from
   a trap from elsewhere at the first, the BIOS's held ones). A held trap
   (late) keeps only known ones (its own store may be anywhere), a loop's
   not straight. A candidate on the code into the trap that a PC-relative
   load reads too (most likely a literal's half read as one) is dropped:
   counted, never learnt. The other ways into the code just before the
   trap (win_ways: a loop's own branch back too, its slot and the rest of
   its pass; at a function's first instructions, into the caller's before
   its call too): a store on one soon enough before the trap may have made
   it (win_slot: counted), or may make a later one there (win_other: never
   learnt); the ways into that way's code too (a while loop's test, a
   join: 2 deep; one from where not known, a long, a bsr: counted), and
   past the called function's start, PR's call's slot and before (another
   caller's: win_other); so may another caller's slot store there, or a
   store in the code falling into a start (the VBLANK handler's, or a
   called function's that code can fall into: this trap's too, fall_in).
   Jumps worked out at run time (braf, jmp @Rn from a register computed)
   into the code can't be seen, nor ways into a way's code from a branch
   further than the targets scanned (t - 160 .. t + 32). */
#define REC_LAT     5                               /* instructions from a store to its trap, at most (6 or 8 bytes seen) */
#define WIN_JUMP    64                              /* instructions looked back for the jump before the trap */
#define WIN_TLO     160                             /* the branch targets that matter: t - 160 .. t + 32 */
#define WIN_THI     32
#define WIN_BLO     418                             /* branches looked at in t - 418 .. t + 286 (a bt/bf reaches 258 on, */
#define WIN_BHI     288                             /* 252 back) */
#define WIN_LIT     1056                            /* PC-relative loads looked at from t - 1056 (a mov.l reaches 1024 on) */
#define WIN_FLO     4258                            /* bra/bsr further away: from t - 4258 .. t + 4124 (they reach 4 KB) */
#define WIN_FHI     4124
#define MAX_CAND    12
#define MAX_TGT     40
#define MAX_OTH     4

typedef struct
{
    u32    s;
    u8     known, straight, plant, fixed;           /* fixed: at a set place from the trap (it can be learnt) */
    u32    lb, le, ltop;                            /* a loop's store: its branch back, the end of its slot, its top */
    s8     lsrc;                                    /* a copy loop's: its value loaded from @R[lsrc]+ (loop_src; -1: none) */
    memo_t d;
} cand_t;

static cand_t cand[MAX_CAND];
static int    ncand;
static u32    tgt[MAX_TGT], tgt_from[MAX_TGT];      /* branch targets near a place, where from (odd: a long holding it) */
static int    ntgt, tgt_over;
static u32    lit_at, lit;                          /* words lit_at - 32 .. lit_at + 30 a PC-relative load reads: a bit each */
static int    win_else, win_slot, win_other;        /* a store near that isn't a candidate but may write a watched address
                                                       another time (it wrote somewhere else; a held trap's not worked
                                                       out; where the code starts not known): not kind 3; a store on
                                                       another way into the code just before the trap that may have made
                                                       it (counted, win_ways); another way in a store may make a later
                                                       trap there from (never learnt, not counted) */
static int    win_kept;                             /* the far branches around the trap or PR's call: a list kept from
                                                       before */
static u32    oth_s[MAX_OTH];                       /* stores near that wrote somewhere else, their address worked out
                                                       (cap_same) */
static memo_t oth_d[MAX_OTH];
static int    noth;

#define TGT_MANY    0xFFFFFFFEu                     /* tgt_from: more than one branch (into() counts it whatever it skips) */
#define TGT_BSRS    0xFFFFFFFCu                     /* tgt_from: more than one far bsr (their slots not known: win_ways) */

/* a branch target near t: one into the code just before t (t - 10 .. t)
   kept for each branch (its slot and the code before it matter, win_slot),
   another once (a switch's join: TGT_MANY), a bsr's only with another
   bsr's (TGT_BSRS: a called function's start, its callers' slots not
   known; a branch back to the start beside them is walked, src_walk), a
   long's only with another long's (one kept: any is from where not known) */
static int tgt_bsr(u32 from)                        /* a bsr's entry (one, or more: TGT_BSRS) */
{
    return from == TGT_BSRS || (!(from & 1) && from != TGT_MANY && (real_code(from) >> 12) == 0xB);
}

static void tgt_add(u32 to, u32 from, u32 t)
{
    int i;

    if (to + REC_LAT * 2 < t || to > t)
        for (i = 0; i < ntgt; i++)
            if (tgt[i] == to && (tgt_from[i] & 1) == (from & 1) && tgt_bsr(tgt_from[i]) == tgt_bsr(from))
            {
                if (tgt_from[i] != from && !(from & 1))
                    tgt_from[i] = tgt_bsr(from) ? TGT_BSRS : TGT_MANY;
                return;
            }
    if (ntgt < MAX_TGT)
    {
        tgt[ntgt] = to;
        tgt_from[ntgt++] = from;
    }
    else
        tgt_over = 1;
}

/* the branches near into t - 160 .. t + 32 (bt/bf, bra/bsr from t - 418 ..
   t + 286), the literals near t (loads from t - 1056: a bit each in lit).
   Memory code can't run from isn't looked at (no branch from it). */
static void win_scan(u32 t)
{
    u32 p, to, lo = t > WIN_LIT ? t - WIN_LIT : 0, hi = t + WIN_BHI;
    int k, ok = 0;

    ntgt = 0;
    tgt_over = 0;
    lit_at = t;
    lit = 0;
    for (p = lo; p < hi; p += 2)
    {
        u16 o;

        if (p == lo || !(p & 0xFFF))
            ok = codeable(p) && codeable(p | 0xFFE);
        if (!ok)
            continue;
        o = CODE(p);
        if (o == BP_OP)
            o = real_code(p);
        if (p + WIN_BLO >= t && branch_to(p, o, &to) && to + WIN_TLO >= t && to <= t + WIN_THI)
            tgt_add(to, p, t);
        if ((o >> 12) == 0xD || (o & 0xFF00) == 0xC700)     /* mov.l @(disp,PC),Rn; mova */
        {
            to = (p & ~3u) + 4 + (u32)(o & 255) * 4;
            k = 2;
        }
        else if ((o >> 12) == 0x9)                  /* mov.w @(disp,PC),Rn */
        {
            to = p + 4 + (u32)(o & 255) * 2;
            k = 1;
        }
        else
            continue;
        for (; k > 0; k--, to += 2)
            if (to + 32 >= t + 2 && to < t + 32)    /* (t - 30 .. t + 30) */
                lit |= 1u << ((to + 32 - t) / 2);
    }
}

static int is_lit(u32 a)                            /* a word a PC-relative load reads (near the place scanned) */
{
    return a + 30 >= lit_at && a < lit_at + 32 && ((lit >> ((a + 32 - lit_at) / 2)) & 1);
}

/* bra/bsr from further away (4 KB) into t - 160 .. t + 32, and the longs
   within that reach holding an address there (a literal for a jmp @Rn, a
   jump table): added to tgt[]. A long scan, so kept for each place until
   the next stop (more than FAR_TG: tgt_over; a learn looks again: code may
   have been loaded since, cap_learn). A target reached by more longs is
   kept once, by more bsr once (a function called from many places; from
   different ones, TGT_BSRS), by more bra once (a switch's join: from more
   than one, TGT_MANY, counted where a way's walk meets it, as near ones) unless
   it's in t - 10 .. t (each bra's slot and the code before it matter
   there: win_slot); never one kind for another (a bra's entry would hide
   a long's, a bsr's way in). 1: the list kept from before. */
#define FAR_N       16
#define FAR_TG      8
static u32  far_pc[FAR_N], far_tg[FAR_N][FAR_TG], far_src[FAR_N][FAR_TG];
static u16  far_op[FAR_N];
static u8   far_n[FAR_N], far_gen[FAR_N];           /* far_n 0xFF: more than FAR_TG */
static int  far_next;

static int far_kind(u32 from)                       /* 2: a long's, 1: a bsr's (more: TGT_BSRS), 0: a bra's (more:
                                                       TGT_MANY) */
{
    return (from & 1) ? 2 : tgt_bsr(from);
}

static void far_put(int i, int *n, u32 to, u32 from, int once)
{
    int k;

    for (k = 0; once && k < *n && k < FAR_TG; k++)
        if (far_tg[i][k] == to && far_kind(far_src[i][k]) == far_kind(from))
        {
            if (far_src[i][k] != from && far_kind(from) != 2)
                far_src[i][k] = far_kind(from) ? TGT_BSRS : TGT_MANY;
            return;
        }
    if (*n < FAR_TG)
    {
        far_tg[i][*n] = to;
        far_src[i][*n] = from;
    }
    (*n)++;
}

static void far_forget(u32 t)                       /* t's list scanned again at its next use */
{
    int i;

    for (i = 0; i < FAR_N; i++)
        if (far_pc[i] == t)
            far_pc[i] = 0;
}

static int win_far(u32 t)
{
    u32 lo = t > WIN_FLO ? (t - WIN_FLO) & ~3u : 0, hi = t + WIN_FHI, p, to, v, tc = t & 0xDFFFFFFFu;
    int i, k, n, ok = 0, kept = 1;
    u16 h[2];

    for (i = 0; i < FAR_N; i++)
        if (far_pc[i] == t && far_gen[i] == sbp_gen && far_op[i] == real_code(t))
            break;
    if (i == FAR_N)
    {
        kept = 0;
        i = far_next;
        far_next = (far_next + 1) % FAR_N;
        for (p = lo, n = 0; p <= hi && n <= FAR_TG; p += 4)
        {
            if (p == lo || !(p & 0xFFF))
                ok = codeable(p) && codeable(p | 0xFFE);
            if (!ok)
                continue;                           /* (code can't run there: no branch from it) */
            for (k = 0; k < 2; k++)
            {
                u32 a = p + (u32)k * 2;

                h[k] = CODE(a);
                if (h[k] == BP_OP)
                    h[k] = real_code(a);
                if ((h[k] >> 12) >= 0xA && (h[k] >> 12) <= 0xB && (a + WIN_BLO < t || a >= t + WIN_BHI) &&
                    branch_to(a, h[k], &to) && to + WIN_TLO >= t && to <= t + WIN_THI)
                    far_put(i, &n, to, a, (h[k] >> 12) == 0xB || to + REC_LAT * 2 < t || to > t);
                                                    /* (the near ones: win_scan; a bsr's source doesn't
                                                       matter: win_ways) */
            }
            v = ((u32)h[0] << 16 | h[1]) & 0xDFFFFFFFu;
            if (v + WIN_TLO >= tc && v <= tc + WIN_THI && !(v & 1))
                far_put(i, &n, v | (t & 0x20000000u), p | 1, 1);  /* (either cache area, as t's) */
        }
        far_pc[i] = t;
        far_op[i] = real_code(t);
        far_gen[i] = sbp_gen;
        far_n[i] = (u8)(n > FAR_TG ? 0xFF : n);
    }
    if (far_n[i] == 0xFF)
        tgt_over = 1;
    else
        for (k = 0; k < far_n[i]; k++)
            tgt_add(far_tg[i][k], far_src[i][k], t);
    return kept;
}

static int into(u32 lo, u32 hi, u32 skip)           /* a branch (but the one at skip) going into lo + 2 .. hi */
{
    int i;

    if (tgt_over)
        return 1;
    for (i = 0; i < ntgt; i++)
        if (tgt[i] > lo && tgt[i] <= hi && tgt_from[i] != skip)
            return 1;
    return 0;
}

/* where the straight code into t begins (not below stop): after a call, or
   after a jump from a branch's target only. A word after a jump that looks
   like a call may be literal data (0x0603xxxx reads as bsrf r6, 0xBxxx as
   bsr): it ends the code only if code reaches it (a target, or stop,
   between the jump and it, or it's the call PR came from: pr4, it ran);
   else the code begins at the first target. */
static u32 code_from(u32 t, u32 stop, u32 pr4)
{
    u32 p, x, call = 0;
    int i;

    for (p = t - 2; p >= stop && p + WIN_JUMP * 2 >= t; p -= 2)
    {
        u16 o;

        if (!codeable(p))
            break;
        o = real_code(p);
        if (ends_path(o))
        {
            if (tgt_over)
                return t;
            for (x = t, i = 0; i < ntgt; i++)       /* after a jump: only from a branch's target */
                if (tgt[i] >= p + 4 && tgt[i] < x)
                    x = tgt[i];
            return call && (x <= call || call == pr4) ? call + 4 : x;
        }
        if (is_call(o) && !call)
            call = p;                               /* (code from its return on: its slot ran before the call) */
    }
    return call ? call + 4 : p + 2;
}

/* the store at s (its code o) worked out with the instructions from..to,
   from2..to2 replayed, and the address it wrote with f's registers in *a:
   1, or 0 if it can't be (val 0: the address only). A byte store as the
   word one, the displacement halved (d->lng -1). */
static int win_decode(const frame_t *f, u32 s, u16 o, u32 from, u32 to, u32 from2, u32 to2, int val, memo_t *d, u32 *a)
{
    u16 w = o;
    int sz = writes_mem(o);

    memset(d, 0, sizeof(*d));
    if (sz == 1)
        w = (o >> 12) == 0x8 || (o >> 12) == 0xC ? (u16)(o | 0x0100) : (u16)(o + 1);
    if (!rec_decode(s, w, from, to, from2, to2, val, d))
        return 0;
    if (sz == 1)
    {
        d->lng = -1;
        d->op_s = o;
        if ((o >> 12) == 0x8 || (o >> 12) == 0xC)
            d->x /= 2;
    }
    *a = store_addr(d, f->r, f->gbr);
    return 1;
}

/* a loop's top can't have been reached by falling in with a store that may
   have made the trap just before (its first pass, the loop's store not run
   yet): before top, back to a jump's slot (past it only a branch comes in:
   into() looks), no call, no ldc to SR right before, no store but to the
   stack. Not worked out with the registers now: the place is learnt, and
   a first pass another time may have other registers (a pointer the loop
   moves on, an argument): meas_fast would take the store before the loop
   as the loop's, its value check passing by chance (a zero word). */
static int fall_ok(u32 top)
{
    u32 p;
    int k;

    for (k = 1; k <= REC_LAT + 1; k++)
    {
        u16 o;

        p = top - (u32)k * 2;
        if (!codeable(p) || !codeable(p - 2))
            return 0;
        if (ends_path(real_code(p - 2)))
            return 1;                               /* (p its slot: nothing falls in past it) */
        o = real_code(p);
        if (is_call(o) || (k <= 2 && is_ldc_sr(o)))
            return 0;
        if (k <= REC_LAT && writes_mem(o) && store_base(o) != 15)
            return 0;
    }
    return 1;
}

/* the call at c (o: a jsr @Rn, a bsrf Rn) whose Rn a mov.l @(disp,PC),Rn
   loaded on the straight code just before it: 1, where it went in *to
   (the literal; bsrf: from c + 4), whatever Rn holds now (the function may
   have changed it); 2 if a branch from outside the load .. the call comes
   into the code after the load (a join: the literal one way's only; a
   loop's branch back to its call, Rn loaded before the loop: both may
   carry it; a bt/bf between them passes the load both ways): trusted only
   while Rn holds it now (window). 0 if a PC-relative load reads the word
   (data), or it's in a jump's slot, or just after one with no branch to
   it (a pool word, a jump not seen to the call: a bra jumping over a pool
   to the call reads its last word as the load); else where it went isn't
   known for sure (Rn computed: now it may hold anything). (tgt[], lit:
   scanned around c here, far ways in too, the far list kept scanned again
   before a learn; window scans around the trap again before it uses them.) */
static int call_join(u32 p, u32 c)                  /* a branch from outside p .. c into p + 2 .. c */
{
    int i;

    if (tgt_over)
        return 1;
    for (i = 0; i < ntgt; i++)
        if (tgt[i] > p && tgt[i] <= c && ((tgt_from[i] & 1) || tgt_from[i] == TGT_MANY || tgt_from[i] == TGT_BSRS ||
                                          tgt_from[i] < p || tgt_from[i] >= c))
            return 1;
    return 0;
}

static int call_lit(u32 c, u16 o, u32 *to)
{
    u32 p, l, n = (o >> 8) & 15;
    s32 imm;
    int k;

    if ((o & 0xF0FF) != 0x400B && (o & 0xF0FF) != 0x0003)
        return 0;
    for (k = 1; k <= 8; k++)
    {
        u16 q;

        p = c - (u32)k * 2;
        if (!codeable(p))
            return 0;
        q = real_code(p);
        if (is_call(q) || ends_path(q))
            return 0;
        if ((q >> 12) == 0xD && ((q >> 8) & 15) == n)
        {
            l = (p & ~3u) + 4 + (u32)(q & 255) * 4;
            if (!codeable(l))
                return 0;
            win_scan(c);
            win_kept |= win_far(c);
            if (is_lit(p) || !codeable(p - 4) || ends_path(real_code(p - 2)) ||
                (ends_path(real_code(p - 4)) && !into(p - 2, p, 0)))
                return 0;                           /* (data; the load in a jump's slot, or after one with no branch to it:
                                                       maybe a pool word, a jump not seen to the call) */
            *to = ((u32)real_code(l) << 16 | real_code(l + 2)) + ((o & 0xF0FF) == 0x0003 ? c + 4 : 0);
            return call_join(p, c) ? 2 : 1;
        }
        if (reg_effect(q, n, &imm))
            return 0;
    }
    return 0;
}

static int is_cand(u32 p)                           /* a store in cand[] (recorded, or counted as unsure, itself) */
{
    int k;

    for (k = 0; k < ncand; k++)
        if (cand[k].s == p)
            return 1;
    return 0;
}

/* the call at c's slot n instructions before the trap, then the code
   before the call: a store there but to the stack (not a candidate:
   recorded or counted itself), a call or a jump (what ran before it isn't
   known): 1 */
static int caller_store(u32 c, int n)
{
    u32 p;

    for (p = c + 2; n <= REC_LAT; p -= 2, n++)
    {
        u16 o;

        if (!codeable(p))
            return 1;
        o = real_code(p);
        if (p < c && (is_call(o) || ends_path(o)))
            return 1;
        if (writes_mem(o) && store_base(o) != 15 && !is_cand(p))
            return 1;
    }
    return 0;
}

/* a store that may have written a watched address runs so soon before the
   trap on the way in through the branch at b (the instruction before its
   end n instructions before the trap) that it may have made it (REC_LAT):
   in the branch's slot, or on the straight code before it (to: worked out
   with the registers now, that way in replayed, to..ref on to the trap;
   0: any store but to the stack), a candidate not (a loop's own store,
   before its branch back); a call or a jump there (what ran just before it
   not known): 1 too. Another branch into that code (a while loop's test,
   a join): its own way looked at as well (depth: how many more deep), but
   one from where not known (a long, several branches, a bsr): 1. A branch
   into fs (the called function's start; with PR's call's target not
   known, where the code into the trap may start: window) is such a join
   too (a loop's back edge to it, its slot); a call into fs isn't (PR's
   call: below; another caller's: win_other): a bsr (it sets PR), a long
   only when PR's call is known to go to fs (else it may be a sibcall's
   jmp literal, PR left: from where not known, 1). Below fs, on a walk from
   code past it (what ran before fs there is the call's slot and the
   caller's code, or another caller's): 1 (another caller's may make a
   later trap), dec: 1 if PR's call's slot or the code before it has a
   store (caller_store), or code before fs can fall into it (falls_into:
   that code's, not looked at). Ways into the code near a branch further
   than the targets scanned around the trap (t - 160 .. t + 32) aren't
   seen. */
static int falls_into(u32 start);
static int win_fsd;                                 /* window: PR's call known to go to fs (direct) */

static int src_walk(const frame_t *f, u32 b, int n, u32 to, u32 ref, u32 fs, int dec, int depth)
{
    u32 e = b + (delayed_branch(real_code(b)) ? 4u : 2u), p, a;
    int i;
    memo_t d;

    for (p = e - 2; n <= REC_LAT; p -= 2, n++)
    {
        u16 o;

        for (i = 0; p < b && i < ntgt; i++)         /* another way into p + 2: what ran just before it there */
            if (tgt[i] == p + 2 && tgt_from[i] != b)
            {
                u32 j = tgt_from[i];

                if (fs && p + 2 == fs && ((j & 1) ? win_fsd : j == TGT_BSRS || (j != TGT_MANY && (real_code(j) >> 12) == 0xB)))
                    continue;                       /* (a call into fs: PR's, caller_store below; another caller's,
                                                       win_other; a long only with PR's call known to go to fs, else
                                                       maybe a jmp's literal, PR left as it was: from where not known) */
                if ((j & 1) || j == TGT_MANY || j == TGT_BSRS || (real_code(j) >> 12) == 0xB || !depth ||
                    src_walk(f, j, n, 0, 0, fs, dec, depth - 1))
                    return 1;
            }
        if (fs && p < fs && e > fs)
            return dec ? caller_store(f->pr - 4, n) || falls_into(fs) : 1;
        if (!codeable(p))
            return 1;
        o = real_code(p);
        if (p < b && (is_call(o) || ends_path(o)))
            return 1;
        if (writes_mem(o) && store_base(o) != 15 && !is_cand(p) &&
            (!dec || !to || !win_decode(f, p, o, p + 2, e, to, ref, 0, &d, &a) || watched(a)))
            return 1;
    }
    return 0;
}

static int src_store(const frame_t *f, u32 b, u32 to, u32 ref, int base, u32 fs, int dec)
{
    return src_walk(f, b, base + (int)((ref - to) / 2) + 1, to, ref, fs, dec, 2);
}

/* The other ways into the straight code just before ref (base: ref's
   place, in instructions before the trap; tgt[] scanned around ref, lo
   where code_from said that code begins), each coming to ref straight:
   - a branch (a loop's own back too: its slot, the rest of its pass), with
     a store but to the stack (not a candidate) in its slot or on the
     straight code before it, soon enough before the trap: a later trap may
     come from it (win_other: never learnt), this one too if it may have
     written a watched address (own: worked out with the registers now;
     win_slot: counted);
   - a bsr: another caller (win_other); in the trap's own code (own) not
     this trap's way (PR tells: the caller's stores looked at), but for
     PR's call over the VBLANK handler's start (ovr: where it went) its
     slot and before as a branch's; in the caller's, several far ones
     (TGT_BSRS): win_slot;
   - a long holding an address there (a jmp's, a call's, from where not
     known): win_other, and win_slot unless it holds start and start's way
     in is known (way);
   - a call's return (lo): its function's last instructions, unseen
     (win_slot), soon enough before the trap straight or past a forward
     branch in that code (one hop). */
static int straight_to(u32 to, u32 ref)             /* the code from to runs into ref (no call, no jump) */
{
    u32 p;

    for (p = to; p < ref; p += 2)
        if (is_call(real_code(p)) || ends_path(real_code(p)))
            return 0;
    return 1;
}

static void way_store(const frame_t *f, u32 b, u32 to, u32 ref, int base, int own, u32 fs)
{
    if (src_store(f, b, to, ref, base, fs, 0))
    {
        win_other = 1;
        if (!own || src_store(f, b, to, ref, base, fs, 1))
            win_slot = 1;
    }
}

/* the function the call at c went to, its last instructions (its rts's
   slot n instructions before the trap, the code before it on): a store
   but to the stack there, or not known (not a bsr, its code not straight
   to an rts within 32 instructions): 1 */
static int tail_store(u32 c, int n)
{
    u32 g, p, r = 0;
    u16 o = real_code(c);

    if ((o >> 12) != 0xB || !branch_to(c, o, &g))
        return 1;
    for (p = g; p < g + 64; p += 2)
    {
        if (!codeable(p))
            return 1;
        o = real_code(p);
        if (o == 0x000B)
        {
            r = p;
            break;
        }
        if (is_call(o) || ends_path(o) || (o & 0xF900) == 0x8900)
            return 1;
    }
    if (!r)
        return 1;
    for (p = r + 2; p >= g && n <= REC_LAT; p -= 2, n++)
    {
        o = real_code(p);
        if (writes_mem(o) && store_base(o) != 15)
            return 1;
    }
    return 0;
}

/* (fs: the called function's start, if the trap is in its first
   instructions: src_walk) */
static void win_ways(const frame_t *f, u32 ref, int base, u32 lo, u32 start, int way, int own, u32 ovr, u32 fs)
{
    int i;

    for (i = 0; i < ntgt; i++)
    {
        u32 to = tgt[i], b = tgt_from[i];

        if (to > ref || base + (int)((ref - to) / 2) + 1 > REC_LAT || !straight_to(to, ref))
            continue;
        if ((b & 1) || b == TGT_MANY)
        {
            win_other = 1;
            if (!(way && to == start))
                win_slot = 1;
            continue;
        }
        if (b == TGT_BSRS || (real_code(b) >> 12) == 0xB)
        {
            win_other = 1;
            if (own)
                continue;
            if (b == TGT_BSRS)
            {
                win_slot = 1;                       /* (their slots not known) */
                continue;
            }
        }
        way_store(f, b, to, ref, base, own, fs);    /* (a loop's own back too: its slot, the rest of its pass) */
    }
    if (ovr && ovr <= ref && base + (int)((ref - ovr) / 2) + 1 <= REC_LAT && straight_to(ovr, ref))
    {
        win_other = 1;
        way_store(f, f->pr - 4, ovr, ref, base, own, 0);
    }
    if (lo != start && lo >= 4 && lo <= ref && codeable(lo - 4) && is_call(real_code(lo - 4)))
    {
        if (base + (int)((ref - lo) / 2) + 1 <= REC_LAT)
            win_slot = 1;
        else
            for (i = 0; i < ntgt; i++)              /* a forward branch in the code from lo: a shorter way to ref */
            {
                u32 b = tgt_from[i];
                int n;

                if (!(b & 1) && b < TGT_BSRS && b >= lo && b < tgt[i] && tgt[i] <= ref)
                {
                    n = base + (int)((b - lo) / 2) + (delayed_branch(real_code(b)) ? 2 : 1) + (int)((ref - tgt[i]) / 2) + 1;
                    if (n <= REC_LAT && tail_store(lo - 4, n))
                        win_slot = 1;
                }
            }
    }
}

/* code before the VBLANK handler's start (where the code into the trap at
   t starts; nothing tells how it came there: PR is the code the interrupt
   came in's), or before a called function's start that code can fall into
   (falls_into: PR may be left from an earlier call), that falls into it,
   not past a jump's slot nor a literal (data): a store but to the stack
   soon enough before the trap to make one there may make a later trap
   (win_other), and may have made this one if it may have written a
   watched address (win_slot: worked out with the registers now, the code
   from it to the trap replayed); a call (its function's last
   instructions, unseen), a jump: both. (At a called function's start
   nothing falls into, PR tells the call was the way in; another caller's
   is another way: win_other, set for any start that near. With PR's call
   into the code falling into the handler, ovr, its stores are these
   too.) */
static void fall_in(const frame_t *f, u32 start, u32 t)
{
    u32 p, a;
    int n;
    memo_t d;

    for (p = start - 2, n = (int)((t - start) / 2) + 1; n <= REC_LAT; p -= 2, n++)
    {
        u16 o;

        if (!codeable(p) || !codeable(p - 2) || ends_path(real_code(p - 2)) || is_lit(p))
            return;
        o = real_code(p);
        if (is_call(o) || ends_path(o))
        {
            win_other = win_slot = 1;
            return;
        }
        if (writes_mem(o) && store_base(o) != 15)
        {
            win_other = 1;
            if (!straight_to(start, t) || !win_decode(f, p, o, p + 2, t, t, t, 0, &d, &a) || watched(a))
                win_slot = 1;
        }
    }
}

/* code before a called function's start can run into it (lit: scanned
   around the trap): not after a jump's slot (padding nops passed over),
   nor data (a literal; 0x0000, no instruction). Falling in leaves PR as an
   earlier call to it set it: that call may not be this trap's way in. */
static int falls_into(u32 start)
{
    u32 p = start - 2;
    int k;

    for (k = 0; k < 8; k++, p -= 2)                 /* (16-byte alignment's padding at most) */
    {
        u16 o;

        if (!codeable(p) || !codeable(p - 2) || ends_path(real_code(p - 2)) || is_lit(p))
            return 0;
        o = real_code(p);
        if (o == 0x0000)
            return 0;
        if (o != 0x0009)
            return 1;
    }
    return 1;
}

/* into(entry - 2, t, 0) for the caller's stores, but a long holding entry
   (the call is known to go there: a bsr, call_lit; the call's own literal
   is one) and a bsr (it sets PR: not this trap's way in, PR the call at
   c) */
static int into_call(u32 entry, u32 t)
{
    int i;

    if (tgt_over)
        return 1;
    for (i = 0; i < ntgt; i++)
    {
        u32 b = tgt_from[i];

        if (tgt[i] > entry - 2 && tgt[i] <= t && !((b & 1) && tgt[i] == entry) &&
            b != TGT_BSRS && ((b & 1) || b == TGT_MANY || (real_code(b) >> 12) != 0xB))
            return 1;
    }
    return 0;
}

/* a copy loop's source register (cand_t.lsrc): the store's value loaded by
   mov @Rm+ between the trap and the store, and R[m] not changed again on
   the way round to the trap (so R[m] - size still points at it there);
   -1 if not */
static int loop_src(u32 t, const cand_t *x)
{
    u32 p, l = 0, m;
    s32 imm;
    u16 o;

    for (p = x->s; p > t; )
    {
        p -= 2;
        if (reg_effect(real_code(p), (u32)x->d.vreg, &imm))
        {
            l = p;
            break;
        }
    }
    if (!l)
        return -1;
    o = real_code(l);
    if ((o & 0xF00F) != (x->d.lng ? 0x6006 : 0x6005))
        return -1;                                  /* (mov.l @Rm+,Rn; mov.w @Rm+,Rn) */
    m = (o >> 4) & 15;
    if (m == (u32)x->d.vreg || m == 15 || (s32)m == x->d.base || (s32)m == x->d.xreg)
        return -1;
    for (p = l + 2; p < x->le; p += 2)
        if (reg_effect(real_code(p), m, &imm))
            return -1;
    for (p = x->ltop; p < t; p += 2)
        if (reg_effect(real_code(p), m, &imm))
            return -1;
    return (int)m;
}

/* a copy loop's store: its value still the word (long) at R[lsrc] - size,
   in work RAM (meas_fast: the same check) */
static int src_ok(const frame_t *f, const cand_t *x)
{
    u32 z = x->d.lng ? 4u : 2u, a;

    if (x->lsrc < 0)
        return 0;
    a = f->r[(int)x->lsrc] - z;
    if (((a & 0xDFF00000u) != 0x06000000u && (a & 0xDFF00000u) != 0x00200000u) || (a & (z - 1)))
        return 0;
    return x->d.lng ? R32(a) == f->r[(int)x->d.vreg] : R16(a) == (u16)f->r[(int)x->d.vreg];
}

static void win_add(const frame_t *f, u32 s, u32 from, u32 to, u32 from2, u32 to2, int fixed, int late)
{
    u16 o;
    int sz, ok, known;
    memo_t d;
    cand_t *c;
    u32 a = 0;

    if (!codeable(s) || (s & 1))
        return;
    o = real_code(s);
    sz = writes_mem(o);
    if (!sz || ncand >= MAX_CAND || store_base(o) == 15)
        return;                                     /* (not a store; the stack) */
    ok = win_decode(f, s, o, from, to, from2, to2, 1, &d, &a);
    if (ok ? !watched(a) : win_decode(f, s, o, from, to, from2, to2, 0, &d, &a) && !watched(a))
    {                                               /* it wrote somewhere else (its address worked out, its value
                                                       too or not) */
        win_else = 1;
        if (noth < MAX_OTH)
        {
            oth_s[noth] = s;
            oth_d[noth++] = d;
        }
        return;
    }
    if (!ok)
        memset(&d, 0, sizeof(d));
    known = ok && sz > 1 && !(a & (u32)(sz - 1));
    if (late && !known)
    {
        win_else = 1;                               /* (a store near all the same: not kind 3) */
        return;
    }
    c = &cand[ncand++];
    c->s = s;
    c->d = d;
    c->known = (u8)known;
    c->straight = 1;
    c->fixed = (u8)fixed;
    c->plant = (u8)(sz > 1 && patchable(s) && patchable(s - 2) && (CODE(s) == o || sbp_find(s) >= 0) &&
                    !delayed_branch(real_code(s - 2)));
    c->lb = 0;
    c->lsrc = -1;
}

static int mid_fn(u32 lo)                           /* a bt/bf from before lo goes to it: inside a function, not a start */
{
    int i;

    for (i = 0; i < ntgt; i++)
        if (tgt[i] == lo && !(tgt_from[i] & 1) && tgt_from[i] < lo && (real_code(tgt_from[i]) & 0xF900) == 0x8900)
            return 1;
    return 0;
}

static void window(const frame_t *f, int late)
{
    u32 t = f->pc, c = f->pr - 4, entry = 0, start, s, b, e, top = 0, to, lo, p, ovr = 0;
    int k, i, n, direct = 0, way, fell, unres = 0, us;
    u16 o;

    ncand = noth = 0;
    win_else = win_slot = win_other = win_kept = 0;
    if (codeable(c) && codeable(c + 2) && !(c & 1))  /* a called function's first instructions: PR - 4 the call */
    {
        o = real_code(c);
        to = 1;
        if ((o >> 12) == 0xB)                       /* bsr */
            direct = branch_to(c, o, &to);
        else if ((k = call_lit(c, o, &to)) && (to == f->r[(o >> 8) & 15] + ((o & 0xF0FF) == 0x0003 ? c + 4 : 0) ||
                                               (k == 1 && !(to & 1) && to <= t && to + WIN_JUMP * 2 >= t && to != c + 4)))
            direct = 1;                             /* jsr @Rn, bsrf Rn: Rn from a literal just before, the literal
                                                       Rn now or (no join after the load) near the trap */
        else if ((o & 0xF0FF) == 0x400B || (o & 0xF0FF) == 0x0003)
        {                                           /* else Rn now (jsr; bsrf: from c + 4), unless the function changed
                                                       it: if it doesn't point here, where the call went isn't known;
                                                       but a literal with no join after its load is where it went: far
                                                       from the trap, not the trap's function (Rn changed since) */
            to = f->r[(o >> 8) & 15] + ((o & 0xF0FF) == 0x0003 ? c + 4 : 0);
            unres = k != 1;
        }
        if (!(to & 1) && to <= t && to + WIN_JUMP * 2 >= t && to != c + 4)
        {
            entry = to;
            unres = 0;
        }
        else
            direct = 0;
    }
    start = entry;                                  /* where the code into the trap starts, if known */
    way = direct;                                   /* (the way into start known) */
    if (mon_game_vbi && !(mon_game_vbi & 1) && mon_game_vbi <= t && mon_game_vbi + WIN_JUMP * 2 >= t &&
        mon_game_vbi > entry)
    {                                               /* the VBLANK handler's first instructions, nearer than a call's
                                                       start: PR is the code the interrupt came in's (no caller) */
        start = mon_game_vbi;
        ovr = entry;                                /* (PR's call, if it went just before: win_ways) */
        entry = 0;
        unres = 0;
        way = 1;                                    /* (vbi_entry's rte) */
    }
    for (k = 1; k <= REC_LAT; k++)                  /* before the trap */
    {
        s = t - (u32)k * 2;
        if ((start && s < start) || !codeable(s))
            break;
        o = real_code(s);
        if (is_call(o) || ends_path(o))
            break;
        win_add(f, s, s + 2, t, t, t, 1, late);
    }
    if (entry && t - entry <= REC_LAT * 2)          /* the caller: the call's slot, then before the call */
    {
        n = (int)((t - entry) / 2);                 /* (instructions run in the function) */
        if (n + 1 <= REC_LAT)
            win_add(f, c + 2, c + 4, c + 4, entry, t, 0, late);
        for (k = 1; n + 2 + k <= REC_LAT; k++)
        {
            s = c - (u32)k * 2;
            if (!codeable(s))
                break;
            o = real_code(s);
            if (is_call(o) || ends_path(o))
                break;                              /* (past a bt or bf: it fell into the call) */
            win_add(f, s, s + 2, c + 4, entry, t, 0, late);
        }
    }
    for (k = 0; k < REC_AHEAD; k++)                 /* from the trap on: a short loop's store */
    {
        s = t + (u32)k * 2;
        if (!codeable(s) || !codeable(s + 14))
            break;
        o = real_code(s);
        if (is_call(o) || ends_path(o) || (o & 0xF900) == 0x8900)
            break;
        if (!writes_mem(o))
            continue;
        for (b = s + 2; b < s + 12; b += 2)         /* its branch back to the top, at or before the trap */
        {
            o = real_code(b);
            if (is_call(o) || (ends_path(o) && (o >> 12) != 0xA))
                b = s + 12;
            else if ((o >> 12) != 0xB && branch_to(b, o, &top))
                break;
        }
        if (b >= s + 12 || top > t || top + 64 < t)
            continue;
        e = b + (delayed_branch(o) ? 4u : 2u);
        if ((e - s - 2) / 2 + (t - top) / 2 > REC_LAT - 1)
            continue;                               /* (too far from the trap) */
        for (p = top; p < t; p += 2)                /* the loop's top up to the trap: straight */
            if (is_call(real_code(p)) || ends_path(real_code(p)))
                break;
        if (p < t)
            continue;
        i = ncand;
        win_add(f, s, s + 2, e, top, t, 1, late);
        if (ncand > i)
        {
            cand[i].lb = b;
            cand[i].le = e;
            cand[i].ltop = top;
            cand[i].lsrc = (s8)(cand[i].known ? loop_src(t, &cand[i]) : -1);
        }
    }
    if (!ncand)
        return;
    win_scan(t);                                    /* the code around the trap */
    win_kept |= win_far(t);                         /* (and PR's call's, call_lit) */
    fell = entry && falls_into(entry);              /* code before the function's start runs into it: PR may be left
                                                       from an earlier call (the caller's stores not straight; the
                                                       fall-in, fall_in) */
    lo = code_from(t, start ? start : t - WIN_JUMP * 2, f->pr - 4);
    us = unres && t - lo <= (REC_LAT - 1) * 2 && !(codeable(lo - 4) && is_call(real_code(lo - 4))) && !mid_fn(lo);
    if (us)                                         /* where PR's call went isn't known, and the code into the trap begins
                                                       so near (not at a call's return, nor at a label a bt/bf from the
                                                       code before reaches) it may be that function's first
                                                       instructions: another caller's slot store may make a later trap
                                                       here (never learnt; a loop's first pass's too), and a store in
                                                       the call's slot or just before it may have made this one
                                                       (counted) */
    {
        win_other = 1;
        if (caller_store(c, (int)((t - lo) / 2) + 1))
            win_slot = 1;
    }
    for (i = 0; i < ncand; i++)
    {
        cand_t *x = &cand[i];

        if (x->lb)                                  /* a loop's: no other way into its rest from the trap on (to its
                                                       slot) nor its top up to the trap, nor the code falling into the
                                                       top; not after an ldc to SR; not near a called function's start
                                                       nor the VBLANK handler's, the code from it running into the
                                                       trap (the call's slot, the caller's code, the code the
                                                       interrupt came in may have made its first pass's trap), nor
                                                       where PR's call went isn't known (us); a copy's, its value still
                                                       at its source */
            x->straight = (u8)(!late && !into(t, x->le - 2, x->lb) &&
                               !into(x->ltop - 2 - REC_LAT * 2, t, x->lb) && fall_ok(x->ltop) && src_ok(f, x) &&
                               !(start && lo == start && t - start <= (REC_LAT - 1) * 2) && !us);
        else if (x->fixed)
            x->straight = (u8)!into(x->s, t, 0);
        else                                        /* the caller's: straight from the function's start (a branch back
                                                       to it included; a long holding it too, unless the call is known
                                                       to go there), nothing falling into it */
            x->straight = (u8)(!fell && !(direct ? into_call(entry, t) : into(entry - 2, t, 0)));
        if (x->fixed && !x->lb && x->s < lo)
        {
            if (tgt_over)
                win_else = 1;                       /* (where the code starts not known: not kind 3) */
            else if (!is_lit(x->s) && (!ends_path(real_code(x->s - 2)) || is_lit(x->s - 2)))
                win_other = win_slot = 1;           /* (code after a jump, a way into it not seen: a braf or jmp
                                                       table's case, a caller further than 4 KB; it may have run:
                                                       counted, never learnt, not planted; a jump's slot goes to its
                                                       target, not here; a literal's word that decodes as a jump is
                                                       data, not one) */
            x->s = 0;                               /* (not code on the way to the trap) */
        }
        else if (x->fixed && (is_lit(x->s) || (x->lb && is_lit(x->lb))))
        {                                           /* code on the way to the trap, yet a word a PC-relative load reads:
                                                       most likely data read as one (a literal's half), so it may have
                                                       run: not recorded (nor planted: it may be data), counted, never
                                                       learnt */
            win_other = win_slot = 1;
            x->s = 0;
        }
    }
    win_fsd = direct;
    win_ways(f, t, 0, lo, start, way, 1, ovr,           /* the other ways into the code just before the trap; where PR's */
             entry ? entry : unres && !(codeable(lo - 4) && is_call(real_code(lo - 4))) && !mid_fn(lo) ? lo : 0);
                                                    /* call went not known, lo (not a call's return, nor a bt/bf's
                                                       target from before) may be its start:
                                                       a way's walk past it looks at the call's slot and before, by
                                                       the way's own count (not t - lo: a branch in the code from lo
                                                       may make it shorter) */
    if (entry && t - entry <= (REC_LAT - 1) * 2)
        win_other = 1;                              /* (another caller's slot store may make a later trap here) */
    if (start && (!entry || fell) && t - start <= (REC_LAT - 1) * 2)
        fall_in(f, start, t);                       /* (the VBLANK handler's, a function's: code before it falling in) */
    if (entry && t - entry <= (REC_LAT - 3) * 2)    /* the caller's code just before its call (the call the trap's
                                                       REC_LAT - 2 instructions on at most): its stores from straight
                                                       code there too, and its other ways in */
    {
        win_scan(c);
        win_far(c);
        if (tgt_over)
            win_slot = 1;                           /* (too many ways into the caller's code to know) */
        lo = code_from(c, c - WIN_JUMP * 2, 0);
        for (i = 0; i < ncand; i++)
            if (!cand[i].fixed && cand[i].s && cand[i].s < c)
            {
                if (cand[i].s < lo)
                {
                    if (!tgt_over && !is_lit(cand[i].s) && (!ends_path(real_code(cand[i].s - 2)) || is_lit(cand[i].s - 2)))
                        win_other = win_slot = 1;   /* (as above: the caller's start a way not seen reaches) */
                    cand[i].s = 0;
                }
                else if (is_lit(cand[i].s))
                {
                    win_other = win_slot = 1;       /* (as above) */
                    cand[i].s = 0;
                }
                else if (into(cand[i].s, c + 2, 0))
                    cand[i].straight = 0;
            }
        win_ways(f, c, (int)((t - entry) / 2) + 2, lo, 0, 0, 0, 0, 0);
    }
    for (i = k = 0; i < ncand; i++)                 /* the ones dropped out */
        if (cand[i].s)
            cand[k++] = cand[i];
    ncand = k;
}

/* the decoded store d, with these registers (after it ran): its write put
   in the shadow if it went to a VDP2 register (mon_cap[12]) */
static void cap_record(const memo_t *d, const u32 *r, u32 gbr)
{
    u32 a = store_addr(d, r, gbr), v = r[(int)d->vreg];

    if (d->lng < 0 || (a & (d->lng ? 3u : 1u)) || !is_vreg(a))
        return;
    if (d->lng)
    {
        cap_set(a, (u16)(v >> 16));
        cap_set(a + 2, (u16)v);
    }
    else
        cap_set(a, (u16)v);
    mon_cap[12]++;
}

/* on the stores around a trap the replay couldn't explain (the frames after
   the reset button with the capture off): the window's */
static void sbp_plant(const frame_t *f)
{
    int i;

    window(f, 0);
    for (i = 0; i < ncand; i++)
        if (cand[i].plant)
            sbp_put(cand[i].s);
}

/* the game reached a store breakpoint: the store recorded (if it's to the
   VDP2 registers) and done, and the game on after it */
static void sbp_hit(frame_t *f, int i)
{
    u16 op = sbp_old[i];
    int size = store_size(op), predec = (op >> 12) == 0x2 && ((op & 15) == 5 || (op & 15) == 6);
    memo_t d;
    u32 a, v;

    if (!rec_decode(f->pc, op, f->pc, f->pc, f->pc, f->pc, 1, &d))
    {
        sbp_drop(i);                                /* (can't happen) the game runs it itself */
        return;
    }
    a = (d.base < 16 ? f->r[(int)d.base] : f->gbr) + d.x + (d.xreg >= 0 ? f->r[0] : 0u) - (predec ? (u32)size : 0u);
    v = f->r[(int)d.vreg];
    if (predec && d.vreg == d.base)
        v -= (u32)size;                             /* (mov.l rn,@-rn stores rn already decremented) */
    if ((a & (u32)(size - 1)) || ((a & 0x0F000000u) == 0x04000000u && (a >> 28) <= 2))
    {
        sbp_drop(i);                                /* an address error, or the SAROO's CS1: the game runs it itself */
        return;
    }
    sbp_d[i].x = d.x;                               /* 1.00: its next hits mon_sbp_fast's (rec_learn below only at this
                                                       first one: where the game copies the value from rarely changes) */
    sbp_d[i].base = (u8)d.base;
    sbp_d[i].vreg = (u8)d.vreg;
    sbp_d[i].xr = d.xreg >= 0;
    sbp_d[i].pre = (u8)predec;
    sbp_d[i].sz = (u8)size;
    if (is_vreg(a))
    {
        cap_set(a, size == 4 ? (u16)(v >> 16) : (u16)v);
        if (size == 4)
            cap_set(a + 2, (u16)v);
        if (rec_on)                                 /* (the old ways: the reset button's frames) */
        {
            rec_put(a, size == 4 ? (u16)(v >> 16) : (u16)v);
            if (size == 4)
                rec_put(a + 2, (u16)v);
            nrec_writes++;
        }
        mon_cap[4]++;
        rec_learn(f, f->pc, &d, a, size);
    }
    if (size == 4)
        R32(a) = v;
    else
        R16(a) = (u16)v;
    if (predec)
        f->r[(int)d.base] -= (u32)size;
    f->pc += 2;
    if (watched(a))
    {                                               /* stays while it writes the watched registers */
        sbp_vdp[i] = 1;
        sbp_hits[i] = 0;
        sbp_seen[i] = mon_frames;
    }
    else if (++sbp_hits[i] >= SBP_TRIES)            /* (a store to work RAM most of the time: out) */
        sbp_drop(i);
}

/* the window's known, straight stores recorded (cap_record) in the order
   they ran: the caller's, a loop's (its last pass), the ones before the
   trap (cand[] has each group nearest first, but a loop's): 1 if any;
   *unsure: one isn't known and straight, or a slot store may have made
   the trap (win_slot) */
static int win_record(const frame_t *f, int *unsure)
{
    int i, n = 0;

    *unsure = win_slot;
    for (i = 0; i < ncand; i++)
        if (!cand[i].known || !cand[i].straight)
            *unsure = 1;
    for (i = ncand - 1; i >= 0; i--)
        if (!cand[i].fixed && cand[i].known && cand[i].straight)
        {
            cap_record(&cand[i].d, f->r, f->gbr);
            n++;
        }
    for (i = 0; i < ncand; i++)
        if (cand[i].lb && cand[i].known && cand[i].straight)
        {
            cap_record(&cand[i].d, f->r, f->gbr);
            n++;
        }
    for (i = ncand - 1; i >= 0; i--)
        if (cand[i].fixed && !cand[i].lb && cand[i].known && cand[i].straight)
        {
            cap_record(&cand[i].d, f->r, f->gbr);
            n++;
        }
    return n > 0;
}

/* the slot holds another place's learnt store that meas_fast took lately
   (CAP_KEEP frames): it isn't given up for t */
static int cap_busy(const cap_t *e, int ix, u32 t)
{
    return e->pc && e->pc != t && (e->kind == 1 || e->kind == 2) && mon_frames - mon_capu[ix] < CAP_KEEP;
}

/* t's slot another place's in use (cap_busy; or a place with no store
   near, kind 3, that meas_fast counted lately: its traps would all take
   the full entry), and t not refused yet in this frame: cap_put refuses it
   for now */
#define CAP_RN      16
static u32 cap_rpc[CAP_RN], cap_rfr[CAP_RN];        /* places refused lately, the frame */
static int cap_rnext;

static int cap_held(u32 t)
{
    int ix = (int)((t >> 1) & (CAP_N - 1)), k;
    const cap_t *e = &mon_capt[ix];

    if (!cap_busy(e, ix, t) && !(e->pc && e->pc != t && e->kind == 3 && mon_frames - mon_capu[ix] < CAP_KEEP))
        return 0;
    for (k = 0; k < CAP_RN; k++)
        if (cap_rpc[k] == t && cap_rfr[k] == mon_frames)
            return 0;
    return 1;
}

/* 1.00: cap_t.soff for a store in the delay slot of the call into the
   function the trap came in (cap_prput): at PR - 2 */
#define CAP_PR      (-128)
static u32  cap_pr;                                 /* the trap's PR (cap_learn) */

static u32 cap_sat(const cap_t *e, u32 t)           /* where the store learnt for t is */
{
    return e->soff == CAP_PR ? cap_pr - 2 : t + (u32)((s32)e->soff * 2);
}

/* the store learnt for t (e) is the decoded store at s */
static int cap_fits(const cap_t *e, u32 t, u32 s, const memo_t *d)
{
    return s == cap_sat(e, t) && d->lng >= 0 && (d->lng ? 2 : 1) == e->kind && (u8)d->base == e->base &&
           (s32)d->x - d->delta == e->add && (u8)d->vreg == e->vreg &&
           (d->xreg >= 0 ? (u8)d->xreg : 0xFF) == e->xreg && d->op_s == e->op_s;
}

static int cap_same(const cap_t *e, u32 t)          /* t's learnt store among the window's (it ran, wherever it wrote) */
{
    int i;

    for (i = 0; i < ncand; i++)
        if (cand[i].known && cap_fits(e, t, cand[i].s, &cand[i].d))
            return 1;
    for (i = 0; i < noth; i++)
        if (cap_fits(e, t, oth_s[i], &oth_d[i]))
            return 1;
    return 0;
}

/* the store learnt for the trap at t (kind 1, 2): 1; 0: it doesn't fit;
   -1: the slot another place's, in use, and this t's first trap there in
   this frame (cap_held): refused for now (its store recorded by the full
   entry, no store breakpoints: they'd take its stores from then on, and it
   would never come here again). Its second trap in the frame (a hot place,
   a loop) takes the slot, whatever other places were refused meanwhile:
   the other place, if it's as hot, takes it back the same way. */
static u32 cap_loop(const frame_t *f, const cand_t *c);

static int cap_put(u32 t, const cand_t *c, u32 x)  /* x: its copy loop's exit (cap_loop), 0: none */
{
    int ix = (int)((t >> 1) & (CAP_N - 1));
    cap_t *e = &mon_capt[ix];
    s32 add = (s32)c->d.x - c->d.delta, so = ((s32)c->s - (s32)t) / 2;

    if (add < -32768 || add > 32767 || so < -127 || so > 127)
        return 0;                                   /* (-128: CAP_PR) */
    if (cap_held(t))
    {
        cap_rpc[cap_rnext] = t;
        cap_rfr[cap_rnext] = mon_frames;
        cap_rnext = (cap_rnext + 1) % CAP_RN;
        mon_cap[13]++;
        return -1;
    }
    e->pc = 0;
    e->op = real_code(t);
    e->kind = (u8)(c->d.lng ? 2 : 1);
    e->base = (u8)c->d.base;
    e->add = (s16)add;
    e->vreg = (u8)c->d.vreg;
    e->xreg = c->d.xreg >= 0 ? (u8)c->d.xreg : 0xFF;
    e->op_s = c->d.op_s;
    e->soff = (s8)so;
    e->gen = (u8)(c->lb ? 0x80 | c->lsrc : 0);
    mon_capx[ix] = c->lb ? x : 0;
    e->pc = t;
    mon_capu[ix] = mon_frames;
    mon_cap[2]++;
    return 1;
}

/* 1.00: a trap k instructions (0-2) into a function called by jsr @Rn,
   whose delay slot (PR - 2) has a word or long store: learnt with soff
   CAP_PR, gen 0x40 | k << 4 | n. Each later trap at t meas_fast takes if
   R[n] + 2k is t (Rn still the function's start: the jsr just ran), PR - 4
   is that jsr and the store there the one learnt. Metal Slug's 0607BB2E
   writes a VDP2 register in a jsr's slot, into its copy routine (0607BC70,
   the trap at 0607BC74): the window counts several ways into that routine,
   and the full entry took it every frame. Only with nothing else that can
   have made the trap: from the function's start to t no branch, no store
   but to the stack, Rn and the store's registers unchanged (or its base by
   a known amount); before the jsr, within REC_LAT of the trap, no branch
   and no store but to the stack; the store wrote a watched address (the
   trap's write). Recorded here too. 1: learnt; 0: not such a trap, or the
   slot another place's in use (its first trap in this frame noted, as
   cap_put's: the second takes the slot). */
static int cap_prput(const frame_t *f, u32 t)
{
    int ix = (int)((t >> 1) & (CAP_N - 1)), n, k, j;
    cap_t *e = &mon_capt[ix];
    u32 pr = f->pr, c0, p, a, v;
    u16 oc, os, o;
    s32 add, imm;
    memo_t d;

    if ((pr & 1) || ((pr ^ t) & 0xFFF00000u) || !readable(pr - 4) || !readable(pr - 1))
        return 0;
    oc = real_code(pr - 4);
    if ((oc & 0xF0FF) != 0x400B)
        return 0;                                   /* (jsr @Rn) */
    n = (int)((oc >> 8) & 15);
    c0 = f->r[n];
    if (c0 > t || t - c0 > 4 || (c0 & 1))
        return 0;
    k = (int)((t - c0) / 2);
    for (p = c0; p < t; p += 2)
    {
        if (!readable(p))
            return 0;
        o = real_code(p);
        if (delayed_branch(o) || (o & 0xF900) == 0x8900 || (writes_mem(o) && store_base(o) != 15) || reg_effect(o, (u32)n, &imm))
            return 0;
    }
    for (j = k + 2, p = pr - 6; j < REC_LAT; j++, p -= 2)
    {
        if (!readable(p))
            return 0;
        o = real_code(p);
        if (delayed_branch(o) || (o & 0xF900) == 0x8900 || (writes_mem(o) && store_base(o) != 15))
            return 0;
    }
    for (p = c0 - 4096; p < c0 + 4096; p += 2)     /* a branch (not a call) into the function's start up to t: a way
                                                       there without the jsr, PR and Rn left from it (a loop at the start;
                                                       data that looks like one: refused all the same) */
    {
        u32 to;

        if (readable(p) && branch_to(p, o = real_code(p), &to) && (o >> 12) != 0xB && to >= c0 && to <= t)
            return 0;
    }
    os = real_code(pr - 2);
    if (!store_size(os) || !rec_decode(pr - 2, os, c0, t, t, t, 1, &d) || d.base == 15)
        return 0;
    a = store_addr(&d, f->r, f->gbr);
    v = f->r[(int)d.vreg];
    add = (s32)d.x - d.delta;
    if (!watched(a) || (a & (d.lng ? 3u : 1u)) || add < -32768 || add > 32767)
        return 0;
    if (!(e->pc == t && e->soff == CAP_PR && e->op == real_code(t) && e->op_s == os && e->gen == (u8)(0x40 | k << 4 | n)) &&
        cap_held(t))
    {                                               /* (learnt already: meas_fast's checks failed this once, recorded below) */
        cap_rpc[cap_rnext] = t;
        cap_rfr[cap_rnext] = mon_frames;
        cap_rnext = (cap_rnext + 1) % CAP_RN;
        mon_cap[13]++;
        return 0;
    }
    if (is_vreg(a))
    {
        cap_set(a, d.lng ? (u16)(v >> 16) : (u16)v);
        if (d.lng)
            cap_set(a + 2, (u16)v);
        mon_cap[12]++;
    }
    if (e->pc == t && e->soff == CAP_PR && e->op == real_code(t) && e->op_s == os && e->gen == (u8)(0x40 | k << 4 | n))
        return 1;
    e->pc = 0;
    e->op = real_code(t);
    e->kind = (u8)(d.lng ? 2 : 1);
    e->base = (u8)d.base;
    e->add = (s16)add;
    e->vreg = (u8)d.vreg;
    e->xreg = d.xreg >= 0 ? (u8)d.xreg : 0xFF;
    e->op_s = os;
    e->soff = CAP_PR;
    e->gen = (u8)(0x40 | k << 4 | n);
    mon_capx[ix] = 0;
    e->pc = t;
    mon_capu[ix] = mon_frames;
    mon_cap[2]++;
    cap_prn++;
    return 1;
}

static cap_t *cap_kind(u32 t, int kind, int again)  /* kind 0 (again: it records something) or 3 for t; never over another
                                                       place's learnt store in use (0) */
{
    int ix = (int)((t >> 1) & (CAP_N - 1));
    cap_t *e = &mon_capt[ix];

    if (cap_busy(e, ix, t))
        return 0;
    if (e->pc != t || e->kind != kind)
        e->gen = 0;
    e->pc = 0;
    mon_capx[ix] = 0;
    e->op = real_code(t);
    e->kind = (u8)kind;
    e->vreg = (u8)again;
    e->pc = t;
    return e;
}

/* places whose store breakpoints were planted since the last stop, their
   slot another place's (cap_kind 0), or learnt (the other stores there):
   planted once a stop all the same */
#define PL_N        16
static u32 pl_pc[PL_N];
static u8  pl_gen[PL_N];
static int pl_next;

static int pl_find(u32 t)
{
    int i;

    for (i = 0; i < PL_N; i++)
        if (pl_pc[i] == t && pl_gen[i] == sbp_gen)
            return 1;
    return 0;
}

static void pl_add(u32 t)
{
    pl_pc[pl_next] = t;
    pl_gen[pl_next] = sbp_gen;
    pl_next = (pl_next + 1) % PL_N;
}

static void gen_wrap(void)                          /* sbp_gen wrapped (sbps_remove): an old count would match again */
{
    int i;

    for (i = 0; i < FAR_N; i++)
        far_pc[i] = 0;
    for (i = 0; i < PL_N; i++)
        pl_pc[i] = 0;
    for (i = 0; i < CAP_N; i++)
        if (!mon_capt[i].kind)
            mon_capt[i].gen = 0;
}

/* the window's one store can be learnt (cap_learn's test, before its
   recording) */
static int win_learnable(int late, u32 flags)
{
    return !late && flags && !win_slot && !win_other && ncand == 1 && cand[0].fixed && cand[0].known && cand[0].straight;
}

/* A capture trap meas_fast couldn't take (the full entry; flags: its match
   flags, 0 for a trap right after another's): what the window can tell is
   recorded; one store it can work out, on a straight path, not a held trap,
   is learnt (meas_fast takes its traps from now on; its slot another
   place's in use: at its second trap in a frame, cap_put; the far
   branches scanned again first if the list was kept from an earlier trap:
   code may have been loaded since); none near: kind 3, counted (meas_fast
   counts them too), unless a store near wrote somewhere else (it may write
   a watched address next time); else kind 0: store breakpoints on the
   stores (once a stop), and the traps through here. A learnt place stays
   learnt while its store is in the window (the trap came from another
   store, or meas_fast's checks failed): the known straight stores there
   recorded; only when one can't be worked out or isn't straight, or
   another way's store may have made the trap (unsure), the trap counted
   and the other stores given store breakpoints, once a stop; else it's
   worked out again. */
static void cap_learn(const frame_t *f, u32 flags)
{
    u32 t = f->pc;
    cap_t *e = &mon_capt[(t >> 1) & (CAP_N - 1)];
    int late, i, unsure, again, learnt;

    cap_pr = f->pr;
    if (!readable(t) || (t & 1))
    {
        mon_cap[3]++;
        return;
    }
    if (flags && !trap_late(t, f->pr) && cap_prput(f, t))
        return;                                     /* 1.00: a store in a call's delay slot, learnt and recorded */
    if (e->pc == t && e->op == real_code(t) && !e->kind && !e->vreg && e->gen == sbp_gen)
    {                                               /* nothing to work out there, its store breakpoints in */
        mon_cap[3]++;
        return;
    }
    late = trap_late(t, f->pr);
    if (late)
        mon_cap[11]++;
    window(f, late);
    learnt = e->pc == t && e->op == real_code(t) && (e->kind == 1 || e->kind == 2);
    if (win_kept && win_learnable(late, flags) && !(learnt && cap_same(e, t)) && !cap_held(t))
    {
        far_forget(t);                              /* (about to learn on a far list kept from an earlier trap: t's, PR's
                                                       call's) */
        far_forget(f->pr - 4);
        window(f, late);
    }
    if (!ncand)
    {
        mon_cap[8]++;
        if (learnt ? !cap_same(e, t) : !win_else)
            cap_kind(t, learnt ? 0 : 3, 0);         /* (a learnt place whose store isn't there: worked out again) */
        return;
    }
    again = win_record(f, &unsure);
    if (learnt && cap_same(e, t))
    {
        if (unsure)
        {
            mon_cap[3]++;
            if (!pl_find(t))                        /* the other stores there: store breakpoints (the learnt one left
                                                       to meas_fast, and one at t: its code there checked) */
            {
                for (i = 0; i < ncand; i++)
                    if (cand[i].plant && cand[i].s != cap_sat(e, t) && cand[i].s != t)
                        sbp_put(cand[i].s);
                pl_add(t);
            }
        }
        return;
    }
    if (!late && flags && !unsure && !win_other && ncand == 1 && cand[0].fixed && cap_put(t, &cand[0], cap_loop(f, &cand[0])))
        return;                                     /* (learnt; or refused for now, recorded above) */
    if (unsure)
        mon_cap[3]++;
    e = cap_kind(t, 0, again);
    if (e ? e->gen == sbp_gen : pl_find(t))
        return;                                     /* (planted already since the last stop) */
    for (i = 0; i < ncand; i++)
        if (cand[i].plant)
            sbp_put(cand[i].s);
    if (e)
        e->gen = sbp_gen;
    else
        pl_add(t);
}

/* A capture trap came inside the entry of the exception at f (crt.S:
   mon_self, cleared there): the stores just before t recorded from the
   registers now, where they can be worked out; the rest counted, as
   cap_learn does. plant (a store breakpoint at t): store breakpoints on
   them, so the next pass records exactly; t's own store hasn't run there
   (sbp_hit runs it next): not one of them. */
static void self_record(const frame_t *f, u32 t, int plant)
{
    frame_t g = *f;
    int i, k, late, unsure;

    g.pc = t;
    late = trap_late(t, f->pr);
    if (late)
        mon_cap[11]++;
    window(&g, late);
    for (i = k = 0; i < ncand; i++)
        if (!plant || cand[i].s != t)
            cand[k++] = cand[i];
    ncand = k;
    if (!ncand)
    {
        mon_cap[8]++;
        return;
    }
    win_record(&g, &unsure);
    if (unsure)
        mon_cap[3]++;
    for (i = 0; plant && i < ncand; i++)
        if (cand[i].plant)
            sbp_put(cand[i].s);
}

/* A step ran a store (or a pass over a breakpoint, a step in ROM): its
   trap, if the capture was on, came in the step's breakpoint's entry and
   was cleared there (or the capture was off). The store at step_from (or
   in the slot after it: a branch) from the registers now, if the step
   stopped right after it (step_nx: a step in ROM waits while the game
   masks interrupts, and may stop much later); else counted. 1: a store
   there (but to the stack), recorded or counted. */
static int step_record(const frame_t *f)
{
    u32 s = step_from;
    int k, at = 0;

    for (k = 0; k < step_nn; k++)
        if (f->pc == step_nx[k])
            at = 1;
    for (k = 0; k < 2; k++, s += 2)
    {
        memo_t d;
        u32 a;
        u16 o;

        if (!readable(s) || (s & 1))
            return 0;
        o = real_code(s);
        if (k == 0 && delayed_branch(o))
            continue;                               /* (a branch: the store in its slot ran too) */
        if (!writes_mem(o) || store_base(o) == 15)
            return 0;
        if (!at || !win_decode(f, s, o, s, s, s, s, 1, &d, &a))
            mon_cap[3]++;
        else if (d.lng >= 0)
            cap_record(&d, f->r, f->gbr);
        else if (watched(a))
            mon_cap[3]++;                           /* (a byte store to a watched register: not recorded) */
        return 1;
    }
    return 0;
}

static void rec_start(void)
{
    int i;

    for (i = 0; i < REC_MEMO; i++)                  /* (searched again) */
        memo[i].pc = 0;
    for (i = 0; i < (N_VREGS + 31) / 32; i++)
        rec_win[i] = 0;
    rec_on = 1;
    mon_rec_frames = REC_FRAMES;
}

static void rec_end(void)
{
    rec_on = 0;
    mon_rec_frames = 0;
    sbps_remove();
}

/* Full capture, step 1 (CAPTURE-DESIGN.md): what does a lean trap cost?
   From the game's start channel B traps every CPU write to the VDP2 and SCU
   registers (one mask: 0x25F8-0x25FE, the first 0x200 bytes), channel A to
   VDP1's. Each trap is taken by meas_fast in crt.S, in assembly on the
   game's stack: counted (by channel, by frame, by place in a table hashed on
   the PC) and timed with the FRT, then straight back to the game. No copy
   loop is skipped: every write is one trap. Paused while the user break
   controller has another use (a watch, a step in ROM, a load from the
   desktop waiting); 0.95 on in the frames after the reset button too.
   0.77-0.88 counted in C through the full entry (about 25 us a trap). */
#ifndef MEAS
#define MEAS        1                               /* 1: on (0.77-0.88 the C count; 0.93 the assembly one) */
#endif
#define MEAS_PCS    32
#define MPC_N       256
u32         mon_frames;                             /* VBLANK-INs (vbi_entry) */
u32         mon_mf[16];                             /* meas_fast (crt.S): [0] on, [1] the current frame, [2] its traps,
                                                       [3] its ticks, [4] channel B traps (VDP2, SCU), [5] channel A
                                                       (VDP1), [6] ticks, [7] traps at places not kept, [8] traps
                                                       without a match flag, [9] started, [10] the first trap's
                                                       frame, [11] timings dropped (the FRC cleared meanwhile),
                                                       [12] traps timed (those sent to the full entry aren't) */
u32         mon_mpc[MPC_N * 2];                     /* meas_fast: PC, its traps (entry PC >> 1 & 255) */
u32         mon_mfr[17];                            /* meas_fast: the game's R[0..15], GBR (0.96: here, not on the game's
                                                       stack; a game's stack may have little room below its pointer: 0.94
                                                       and 0.95 took 80 bytes there, 116 for a trap the full entry took,
                                                       and games crashed or hung from their first frames) */
u32         mon_mfstk[48];                          /* meas_fast: the stack mon_mf_frame_end runs on (1.00: also
                                                       mon_loop_end and mon_sbp_fast; 32 words before) */
static u32  ms_max, ms_max_at, ms_tmax, ms_busy;
static u32  ms_hist[8];
static u32  dl_cd;                                  /* after a desktop load: CD block accesses still to note (see dl_note) */

static int meas_on(void)                            /* (the frames after the reset button too: recorded in the shadow) */
{
    return MEAS && !watch_on && !ubc_step && !(auto_slot && auto_vec) && !dl_cd;
}

/* from meas_fast (crt.S), the first trap in a new frame: the last one's
   traps and ticks (clock/8 FRT ticks) into the totals */
void mon_mf_frame_end(void)
{
    u32 n = mon_mf[2];
    int b;

    if (!n)
        return;
    ms_busy++;
    if (n > ms_max)
    {
        ms_max = n;
        ms_max_at = mon_mf[1];
    }
    if (mon_mf[3] > ms_tmax)
        ms_tmax = mon_mf[3];
    for (b = 1; b < 7 && n >= (1u << (b + 2)); b++)
        ;
    ms_hist[b]++;
    mon_mf[2] = 0;
    mon_mf[3] = 0;
}

static int store_class(u16 o, const u32 *r)         /* a store's block from its base register: 0 VDP2, 1 SCU, 2 VDP1,
                                                       3 elsewhere; -1: not a store */
{
    u32 b;

    switch (o >> 12)
    {
    case 0x2:                                       /* mov.x Rm,@Rn / @-Rn */
        if ((o & 15) == 3 || (o & 15) > 6)
            return -1;
        b = r[(o >> 8) & 15];
        break;
    case 0x0:                                       /* mov.x Rm,@(R0,Rn) */
        if ((o & 15) < 4 || (o & 15) > 6)
            return -1;
        b = r[(o >> 8) & 15];
        break;
    case 0x1:                                       /* mov.l Rm,@(disp,Rn) */
        b = r[(o >> 8) & 15];
        break;
    case 0x8:                                       /* mov.b/w R0,@(disp,Rn) */
        if (o & 0x0E00)
            return -1;
        b = r[(o >> 4) & 15];
        break;
    case 0xC:                                       /* mov.x R0,@(disp,GBR) */
        if ((o & 0x0F00) > 0x0200)
            return -1;
        b = r[16];
        break;
    default:
        return -1;
    }
    b &= 0x0FFF0000u;
    if (b == 0x05F80000u)
        return 0;
    if (b == 0x05FE0000u)
        return 1;
    if (b == 0x05D00000u)
        return 2;
    return 3;
}

/* A copy loop (Metal Slug's VDP2 registers, 96 words every frame from its
   buffer in work RAM, in its VBLANK handler: each a trap, its frame buffer
   change came too late and the picture broke): the trap lands in a short
   loop, closed by a backward bt/bf (/s), with no other branch in it and a
   store to the watched registers. 0.98: at its trap there channel B goes
   off and channel A traps at the loop's exit (before it runs), where the
   words copied meanwhile are read from the source into the shadow and
   channel B comes on again: two traps a copy instead of one a word
   (mon_loop_arm, mon_loop_end). The exit (0: not such a loop); *cls: the
   store's block. Work RAM only (the code is read). */
#define LOOP_MAX    24                              /* instructions, at most, in the loop */

static u32 loop_exit(const u32 *r, u32 pc, int *cls)
{
    u32 b;

    if ((pc & 1) || (!(pc >= 0x06000000u && pc < 0x06100000u) && !(pc >= 0x26000000u && pc < 0x26100000u) &&
                     !(pc >= 0x00200000u && pc < 0x00300000u) && !(pc >= 0x20200000u && pc < 0x20300000u)))
        return 0;
    for (b = pc; b < pc + 2 * LOOP_MAX; b += 2)    /* (from pc: a branch before it, the guard round the loop, isn't
                                                       the loop's; pc is never a delay slot) */
    {
        u16 o = real_code(b);

        if ((o & 0xF900) == 0x8900)                 /* bt, bf, bt/s, bf/s */
        {
            s32 d = (s32)(signed char)(o & 0xFF);
            u32 t = b + 4 + (u32)(d * 2), e = b + ((o & 0x0400) ? 4u : 2u), a;
            int c = -1, x;

            if (d >= 0 || t > pc || b - t > 2u * LOOP_MAX || pc >= e)
                return 0;
            for (a = t; a < e; a += 2)
            {
                u16 q = real_code(a);

                if (a != b && (delayed_branch(q) || (q & 0xF900) == 0x8900 || q == 0x001B))
                    return 0;                       /* another way out (or sleep) */
                x = store_class(q, r);
                if (x >= 0 && x < 3)
                    c = x;
            }
            if (c < 0)
                return 0;
            *cls = c;
            return e;
        }
        if (delayed_branch(o) || o == 0x001B)
            return 0;
    }
    return 0;
}

/* the exit of the copy loop the trap at f lands in, for the store c learnt
   there (cap_put: its value loaded from @Rm+), if it writes VDP2's
   registers; else 0 */
static u32 cap_loop(const frame_t *f, const cand_t *c)
{
    u32 r[17];
    int i, cls = -1;
    u32 e;

    if (!c->lb || c->lsrc < 0)                      /* (gen 0xFF: a loop's store not copied from @Rm+) */
        return 0;
    for (i = 0; i < 16; i++)
        r[i] = f->r[i];
    r[16] = f->gbr;
    e = loop_exit(r, f->pc, &cls);
    return cls == 0 && e == c->le ? e : 0;          /* (the window's loop the same: its end) */
}

static void meas_snap(volatile u32 *m)
{
    u32 used[MPC_N / 32], hist[8], n = mon_mf[2], max = ms_max, max_at = ms_max_at, tmax = ms_tmax, busy = ms_busy;
    u32 listed = 0;
    int i, k;

    for (i = 0; i < 8; i++)
        hist[i] = ms_hist[i];
    if (n)                                          /* the stop's frame so far, as if it ended (mon_mf_frame_end; the game's
                                                       own numbers left alone: the frame goes on) */
    {
        busy++;
        if (n > max)
        {
            max = n;
            max_at = mon_mf[1];
        }
        if (mon_mf[3] > tmax)
            tmax = mon_mf[3];
        for (k = 1; k < 7 && n >= (1u << (k + 2)); k++)
            ;
        hist[k]++;
    }
    m[0] = mon_frames;
    m[1] = mon_mf[10];
    m[2] = 0;                                       /* (the fast path doesn't tell VDP2 from the SCU: */
    m[3] = 0;                                       /* both are channel B, counted as not known) */
    m[4] = mon_mf[5];
    m[5] = mon_mf[4];
    m[6] = max;
    m[7] = max_at;
    m[8] = tmax;
    m[9] = mon_mf[6];
    m[10] = R8(0xFFFFFE16u);                        /* TCR: the FRT's clock */
    m[11] = busy;
    m[13] = (u32)meas_on() | (mon_mf[9] ? 2u : 0u) | 4u | 8u | 16u | 32u | 64u | 128u;    /* 4: counted by meas_fast (0.93); 8: 0.95
                                                                   (traps timed, the places' capture, [12] all the
                                                                   rest); 16: 0.97 (VDP2's registers only); 32: 0.98
                                                                   (the copy-loop skip: snap_t.loop); 64: 0.99 (each trap kind timed:
                                                                   m[88], m[89], slave[5-7], tk); 128: 1.00
                                                                   (snap_t.fast; cap_diff 60) */
    for (i = 0; i < 8; i++)
        m[14 + i] = hist[i];
    for (i = 0; i < MPC_N / 32; i++)
        used[i] = 0;
    for (i = 0; i < MEAS_PCS; i++)                  /* the 32 busiest places */
    {
        int best = -1;
        u32 pc, how;
        const cap_t *e;

        for (k = 0; k < MPC_N; k++)
            if (mon_mpc[k * 2] && !(used[k >> 5] & (1u << (k & 31))) &&
                (best < 0 || mon_mpc[k * 2 + 1] > mon_mpc[best * 2 + 1]))
                best = k;
        m[22 + i] = 0;
        m[54 + i] = 0;
        if (best < 0)
            continue;
        used[best >> 5] |= 1u << (best & 31);
        pc = mon_mpc[best * 2];
        e = &mon_capt[(pc >> 1) & (CAP_N - 1)];     /* (the same hash) */
        how = e->pc != pc ? 0u : e->kind == 3 ? 3u : e->kind ? 1u : 2u;
        m[22 + i] = pc;
        m[54 + i] = (mon_mpc[best * 2 + 1] & 0x3FFFFFFFu) | how << 30;
        listed += mon_mpc[best * 2 + 1];
    }
    m[12] = mon_mf[4] + mon_mf[5] - listed;         /* traps elsewhere: the other places, and those not kept */
    m[86] = mon_mf[8];
    m[87] = mon_mf[12];
    m[88] = mon_tk[0];                              /* 0.99: copy-loop exit traps timed, their ticks */
    m[89] = mon_tk[1];
    m[90] = mon_mf[11];
    m[91] = n;                                      /* traps in the frame of the stop, so far */
}

/* From ubr_entry (crt.S), before anything else: a trap for a VDP2 register
   write at a PC seen before is handled here, on the game's stack, without
   the debugger's full entry. r: the game's r0-r15, then GBR. 0: take the
   full entry (anything else, a new PC, every 64th trap). */
int mon_rec_fast(const u32 *r, u32 pc)
{
    memo_t *d;
    u16 brcr = R16(0xFFFFFF78u);                    /* BRCR */

    if (mon_mf[0] || mon_nmi)
        return 0;                                   /* (the capture: cap_learn; the reset button waiting: taken there) */
    if (dl_cd && !rec_on)
        return 0;                                   /* (a CD block access: noted by mon_main) */
    if (mon_busy || !(rec_on || rec_bg) || watch_on || ubc_step || !(brcr & 0x0080) || (pc & 1) || (nrec_writes & 63) == 63)
        return 0;
    if (!(pc >= 0x06000000u && pc < 0x06100000u) && !(pc >= 0x00200000u && pc < 0x00300000u) &&
        !(pc >= 0x26000000u && pc < 0x26100000u) && !(pc >= 0x20200000u && pc < 0x20300000u))
        return 0;                                   /* (work RAM only: the memo check reads the code) */
    d = memo_find(pc);
    if (!d)
        return 0;
    rec_record = !rec_on && !trap_late(pc, r[19]);  /* (r[19]: PR) */
    if (d->s && !rec_apply(d, r, r[16]))
    {
        rec_record = 0;
        return 0;
    }
    rec_record = 0;
    nrec_writes++;
    R16(0xFFFFFF78u) = (u16)(brcr & ~0x00C0u);                  /* channel B's match flags cleared: armed again */
    if (!rec_on && vbi_count(0))
        R16(0xFFFFFF68u) = 0;                       /* BBRB: off for the rest of this VBLANK handler */
    return 1;
}

static int cap_has(u32 k)                           /* the shadow has VDP2 register k (word index; not the status ones) */
{
    return k < N_VREGS && mon_capw[k] && (k < 2 || k > 5);
}

static int reg_known(u32 k)                         /* the game's value of VDP2 register k (word index) is known */
{
    return k == 0 || k == 7 || vreadable > 0 || cap_has(k) || (rec_have[k >> 5] & (1u << (k & 31))) || src_of[k];
}

static int nsrc(void)
{
    int i, n = 0;

    for (i = 0; i < N_VREGS; i++)
        if (src_of[i])
            n++;
    return n;
}

/* the screen's registers: how many of those it writes are recorded, read
   from the game's RAM, or guessed (g: their offsets, up to 16) */
static void sreg_count(int *nr, int *nm, int *ng, u16 *g)
{
    int i;

    *nr = *nm = *ng = 0;
    for (i = 0; i < N_SREGS; i++)
    {
        u32 k = sregs[i][0] / 2;

        if (!sreg_on[i] || k == 7)
            continue;
        if (cap_has(k))                             /* (the shadow: over the rest, see cap_merge) */
            (*nr)++;
        else if (src_of[k] && !(rec_win[k >> 5] & (1u << (k & 31))))
            (*nm)++;
        else if (rec_have[k >> 5] & (1u << (k & 31)))
            (*nr)++;
        else if (vreadable <= 0)
        {
            if (g && *ng < 16)
                g[*ng] = sregs[i][0];
            (*ng)++;
        }
    }
}

/* The capture's shadow: every VDP2 register the game wrote since its start
   (not the status ones) beats the old ways (the frames after the reset
   button, the game's RAM, its copy, a guess). diff (the screen just up):
   where they differ, the old value kept for DEBUG.LOG; else (the screen
   stayed up through a step) only what the step wrote comes over. The old
   ways' own records are left as they are (reg_known, sreg_count and
   screen_off look at the shadow itself). */
static void cap_merge(int diff)
{
    u32 i;

    if (diff)
        ncap_diff = 0;
    mon_cap[7] = 0;
    for (i = 0; i < N_VREGS; i++)
        if (cap_has(i))
        {
            if (diff && vregs[i] != mon_capv[i] && ncap_diff < 60)
                cap_diff[ncap_diff++] = 0x80000000u | i * 2u << 16 | vregs[i];
            vregs[i] = mon_capv[i];
            mon_cap[7]++;
        }
}

static int cap_any(void)                            /* the shadow has a register */
{
    u32 i;

    for (i = 0; i < N_VREGS; i++)
        if (cap_has(i))
            return 1;
    return 0;
}

static void screen_on(void)
{
    u32 i;

    if (!screen_up)
    {
        for (i = 0; i < N_VREGS; i++)
            vregs[i] = VREG(i * 2);
        if (vreadable <= 0)
            find_copy();
        for (i = 0; i < N_VREGS; i++)               /* what the game wrote beats the copy and what was read (not the status) */
            if (i < 2 || i > 5)
            {
                if (rec_have[i >> 5] & (1u << (i & 31)))
                    vregs[i] = rec[i];                  /* (TVMD, RAMCTL too: they may not read back either) */
                if (i == 0 || i == 7)
                    continue;
                if (src_of[i] && !(rec_win[i >> 5] & (1u << (i & 31))))
                    vregs[i] = R16(src_of[i]);      /* not written in the last frames: the game's value now, where it copies it from */
            }
        cap_merge(1);                               /* the capture's shadow over all of that */
        for (i = 0x78 / 2; i <= 0x7C / 2; i += 2)   /* NBG0's zoom guessed as 0 (never set so: no copy of it): 1.0, as most games have it */
            if (!reg_known(i) && !reg_known(i + 1) && vregs[i] == 0 && vregs[i + 1] == 0)
                vregs[i] = 1;
        for (i = 0; i < (u32)N_SREGS; i++)          /* the screen changes what it needs, and what it can put back */
            sreg_on[i] = (u8)(sregs[i][2] || reg_known(sregs[i][0] / 2));
        for (i = 0; i < SAVE_LEN / 2; i++)
            save_vram[i] = R16(VRAM + SAVE_OFF + i * 2);
        for (i = 0; i < CRAM_LEN / 2; i++)
            save_cram[i] = R16(0x25F00000u + CRAM_OFF + i * 2);
        /* (the sound isn't muted: MVOL shares its register with MEM4MB, the
           sound RAM's size, and it doesn't read back; writing it back as
           read changed the sound CPU's memory under its program) */
        save_cmd0 = R16(VDP1_CMD0);                 /* the game's sprites hidden: its command table ends at once */
        R16(VDP1_CMD0) = (u16)(save_cmd0 | 0x8000u);
        fb_hide();
        save_ist = SCU_IST;
        save_sf = SMPC_SF & 1;
        measure();
        hires = (vregs[0] & 2) != 0;                /* HRESO 2, 3: 640, 704 dots (the columns as 320, 352: clock) */
        ddens = ((vregs[0] >> 6) & 3) == 3 || lines > 300;  /* LSMD 3, or the line counter counting both fields */
        smpc_wait();
        SMPC_IREG(0) = 0x40;                        /* the game's own pad read, if one was going on: ended */
        screen_up = 1;
    }
    else                                            /* up through a step: a register it wrote, from the shadow, put back */
        cap_merge(0);                               /* at screen_off (the screen's own set again below) */
    x0 = clock ? 3 : 1;                            /* the 38 columns in the middle of 40 (320 dots) or 44 (352) */
    screen_regs();
    if (vreadable < 0)
    {
        vrb[0] = VREG(0x20);                        /* written 0x0001, 0x0007, 0x0E0E just now */
        vrb[1] = VREG(0xF8);
        vrb[2] = VREG(0x40);
        vreadable = vrb[0] == 0x0001 && vrb[1] == 0x0007 && vrb[2] == (MAP_OFF / 0x2000u) * 0x0101u;
    }
}

static u8  st_vhow[N_VREGS];                        /* a state was loaded (st_load): how its VDP2 registers were known */
static int st_vload, st_vtvmd, st_vn;                    /* (all known written on run; TVMD if it's another mode) */

static void screen_off(void)
{
    u32 i;

    if (!screen_up)
        return;
    if (fb_swapped)
        VDP1_FBCR = 3;                              /* the game's frame buffers swapped back at this VBLANK */
    wait_vblank();
    R16(VDP1_CMD0) = save_cmd0;
    for (i = 0; i < SAVE_LEN / 2; i++)
        R16(VRAM + SAVE_OFF + i * 2) = save_vram[i];
    for (i = 0; i < CRAM_LEN / 2; i++)
        R16(0x25F00000u + CRAM_OFF + i * 2) = save_cram[i];
    if (vreadable > 0 || vcopy || nrec || nsrc() || cap_any())  /* the game's own values back, only where the screen wrote;
                                                                   the mode last */
    {
        for (i = 0; i < (u32)N_SREGS; i++)
            if (sreg_on[i])
                VREG(sregs[i][0]) = vregs[sregs[i][0] / 2];
    }
    else                                            /* only what reads back */
        VREG(0x0E) = vregs[7];
    if (st_vload)                                   /* a loaded state: all its known registers */
    {
        for (i = 1; i < N_VREGS; i++)
            if (st_vhow[i] && (i < 2 || i > 5))
                VREG(i * 2) = vregs[i];
        if (st_vtvmd)
            VREG(0x00) = vregs[0];
        st_vload = st_vtvmd = 0;
    }
    if (forced)                                   /* TVMD only if the screen changed it: written back as read, */
        VREG(0x00) = vregs[0];                      /* Metal Slug's levels flickered, stretched (it doesn't read back) */
    fb_back();
    smpc_wait();                                   /* the debugger's last pad read over: its interrupts not passed */
    SCU_IST = ~(IST_SMPC & ~save_ist);              /* to the game (its handler would read the debugger's data, out of step) */
    screen_up = 0;
    forced = 0;
}

#include "state.c"                                  /* save states (the STATE view) */

/* After a load from the desktop Metal Slug showed its picture for a moment,
   went black, and neither the reset button nor START did anything; switched
   off, the last stop in cart RAM was gone. So for a while after such a load
   the debugger leaves notes in /SAROO/saroo.log, which survives: where the
   game was at 30, 90 and 300 VBLANKs after it (vbi_entry counts them as it
   counts the frames after the reset button; the game's VBLANK handler runs
   after the note), and every exception that reaches it (the reset button,
   a crash). No note: those VBLANKs never came, or the reset button's NMI
   never reached the debugger. Not while CD data waits in the FIFO (a file
   call would drop it): counted, and said in the next one. */
#define DL_NOTES    32
static u32  dl_on, dl_frames, dl_notes, dl_beat;
static const u16 dl_wait[3] = { 1, 29, 270 };     /* VBLANKs: notes at 1, 30 and 300 */
static u32  dl_cdn, dl_cdlast;                      /* CD block writes since the load, the last one's place */

/* The game's CD commands since the load (0.87): its CR1-CR4 writes, the
   values decoded from the store behind each trap (rec_decode). Kept in
   the save scratch area, unused while the game runs; written to saroo.log
   only at the reset button or a crash. 0.86's Metal Slug stopped 58 s
   after a desktop load in its CD library, asking for sectors that never
   came (Get Sector Number: 0). 0.85 noted the CD block's accesses as they
   came, and a note between the game's CR writes froze the console. */
#define CDR         ((volatile u32 *)0x223BE000u)   /* [0] commands; then 128 of VBLANK, CR1<<16|CR2, CR3<<16|CR4 */
#define CDR_N       128
static u32  cdr_cr[2];

static void cd_put(u32 t, u32 a, u32 b)
{
    volatile u32 *e = CDR + 1 + (CDR[0] % CDR_N) * 3;

    e[0] = t;
    e[1] = a;
    e[2] = b;
    CDR[0]++;
}

/* Metal Slug's CD library writes the command with interrupts masked (SR
   0xF0), so the trap is held until it unmasks them (trap_late), the
   command done and its registers gone: then the answer (CR1-CR4 as read
   now) is kept instead, marked A in the dump (C: a command decoded). */
static void cd_rec(const frame_t *f)
{
    memo_t d;
    u32 a, v, s, k;

    for (k = 1; k <= 6; k++)
    {
        s = f->pc - k * 2;
        if (!rec_decode(s, CODE(s), s + 2, f->pc, f->pc, f->pc, 1, &d))
            continue;
        a = (d.base < 16 ? f->r[(int)d.base] : f->gbr) - (u32)d.delta + d.x + (d.xreg >= 0 ? f->r[0] : 0u);
        v = f->r[(int)d.vreg] & 0xFFFFu;
        a = (a & 0x1FFFFFFFu) - 0x05890018u;        /* CR1-CR4: 0, 4, 8, 12 */
        if (a == 0)
            cdr_cr[0] = v << 16;
        else if (a == 4)
            cdr_cr[0] |= v;
        else if (a == 8)
            cdr_cr[1] = v << 16;
        else if (a == 12)                           /* CR4: the command goes */
            cd_put(mon_frames - dl_frames, cdr_cr[0], cdr_cr[1] | v);
        return;
    }
    cd_put((mon_frames - dl_frames) | 0x80000000u, (u32)CD_CR(0) << 16 | CD_CR(1), (u32)CD_CR(2) << 16 | CD_CR(3));
}

static void cd_dump(st_file_fn w)                   /* the commands kept, to saroo.log */
{
    char *b = (char *)ST_BUF, *p = b;
    u32 n = CDR[0], i, j;

    p = s_cpy(p, "DEBUGGER: CD COMMANDS SINCE THE DESKTOP LOAD ");
    p = s_dec(p, (s32)n);
    p = s_cpy(p, ", THE LAST ONES (C COMMAND / A ANSWER, VBLANK, CR1 CR2 CR3 CR4):\r\n");
    for (i = n > CDR_N ? n - CDR_N : 0; i < n; i++)
    {
        volatile u32 *e = CDR + 1 + (i % CDR_N) * 3;

        p = s_cpy(p, e[0] >> 31 ? " A " : " C ");
        p = s_dec(p, (s32)(e[0] & 0x7FFFFFFFu));
        for (j = 0; j < 4; j++)
        {
            *p++ = ' ';
            p = s_hex(p, (j & 1 ? e[1 + j / 2] : e[1 + j / 2] >> 16) & 0xFFFFu, 4);
        }
        *p++ = '\r';
        *p++ = '\n';
    }
    w("/SAROO/saroo.log", -2, (int)(p - b), b);
}
static u32  auto_wait;                              /* VBLANKs the load waited for a quiet CD drive (see cd_quiet) */

/* [USB_LINK U3a] Live text for the PC (sarlink.py watch): "@D " lines through
   the SAROO's printk (table slot 0x3C), which sends them to the MCU (SSCMD
   PRINTF), which prints them on its UART and its USB serial. Seen only with
   "debug = 8" in saroocfg.txt: otherwise that printk prints nothing (harmless).
   Its buffer is 128 bytes, so a long line goes in pieces, the rest as "@D+ ".
   Dropped (counted) when the SAROO is busy (SS_CMD set: it waits for it) or
   the game stopped in the cart's code (the SAROO's own code, maybe halfway
   through filling TMPBUFF). Never from the fast paths: notes and stops only. */
typedef int (*pk_fn)(const char *fmt, ...);
static u32 link_drop;                               /* lines not sent */

static void link_puts(const frame_t *f, const char *s)
{
    char piece[112];
    u32 b = f->pc & 0x0FFFFFFFu;
    pk_fn pk;
    int n;

    if (!saroo_ok() || R16(0x25897010u) || (b >= 0x02000000u && b < 0x05000000u))
    {
        link_drop++;
        return;
    }
    pk = (pk_fn)SAROO_FN(0x3C);
    s_cpy(piece, "@D ");
    n = 3;
    while (*s)
    {
        int cut;

        while (*s && *s != '\r' && *s != '\n' && n < 108)
            piece[n++] = *s++;
        cut = *s && *s != '\r' && *s != '\n';       /* the line goes on in the next piece */
        while (*s == '\r' || *s == '\n')
            s++;
        piece[n++] = '\n';
        piece[n] = 0;
        pk("%s", piece);
        s_cpy(piece, cut ? "@D+ " : "@D ");
        n = cut ? 4 : 3;
    }
}

static char *s_regs(char *p, const char *name, const u32 *v, int n)
{
    int i;

    p = s_cpy(p, name);
    for (i = 0; i < n; i++)
    {
        *p++ = ' ';
        p = s_hex(p, v[i], 8);
    }
    *p++ = '\n';
    *p = 0;
    return p;
}

static void link_stop(const frame_t *f, const char *what)    /* a full stop: what and where, for the PC */
{
    static char t[420];
    char *p = t;
    int i;

    p = s_cpy(p, "STOP ");
    p = s_cpy(p, what);
    p = s_cpy(p, " IN ");
    for (i = 0; i < 31 && HDR->game[i]; i++)
        *p++ = HDR->game[i];
    p = s_cpy(p, ", LINES NOT SENT ");
    p = s_dec(p, (s32)link_drop);
    if (mon_vec_fix)                                /* 1.02: the game's own exception handlers replaced ours (vec_keep) */
    {
        p = s_cpy(p, ", EXCEPTION VECTORS PUT BACK ");
        p = s_dec(p, (s32)mon_vec_fix);
    }
    *p++ = '\n';
    p = s_cpy(p, "PC ");
    p = s_hex(p, f->pc, 8);
    p = s_regs(p, " SR/PR/GBR/VBR/MACH/MACL", &f->sr, 6);
    p = s_regs(p, "R0-R7", f->r, 8);
    p = s_regs(p, "R8-R15", f->r + 8, 8);
    p = s_cpy(p, "CODE PC-8..PC+8");
    for (i = -4; i <= 4; i++)
    {
        u32 a = (f->pc & ~1u) + (u32)(i * 2);

        *p++ = ' ';
        if (readable(a))
            p = s_hex(p, CODE(a), 4);
        else
            p = s_cpy(p, "----");
    }
    *p = 0;
    link_puts(f, t);
}

/* Written even with CD data waiting in the FIFO (0.82's notes stopped
   after the game's first CD read, the reset button's too: the SAROO refuses
   a file call with a transfer open). The transfer is ended first, as the
   game's own End Data Transfer would, and the note says so. */
static void dl_note(const frame_t *f, const char *what)
{
    static char line[480];                          /* (320 until 1.01: the first note, with a 31-letter
                                                       name, the CD writes and an ended transfer, is ~420) */
    st_file_fn w = (st_file_fn)SAROO_FN(0x0C);
    char *p = line;
    u32 fifo;
    int i;

    if (dl_notes >= DL_NOTES || !saroo_ok())
        return;
    fifo = st_fifo();
    p = s_cpy(p, "DEBUGGER: ");
    for (i = 0; i < 31 && HDR->game[i]; i++)
        *p++ = HDR->game[i];
    p = s_cpy(p, " AFTER THE DESKTOP LOAD, ");
    p = s_dec(p, (s32)(mon_frames - dl_frames));
    p = s_cpy(p, " VBLANKS: ");
    p = s_cpy(p, what);
    p = s_cpy(p, " AT ");
    p = s_hex(p, f->pc, 8);
    p = s_cpy(p, " SR ");
    p = s_hex(p, f->sr, 8);
    p = s_cpy(p, " PR ");
    p = s_hex(p, f->pr, 8);
    p = s_cpy(p, ", R0-R5");
    for (i = 0; i < 6; i++)
    {
        *p++ = ' ';
        p = s_hex(p, f->r[i], 8);
    }
    p = s_cpy(p, ", SCU IST ");
    p = s_hex(p, R32(0x25FE00A4u), 8);
    p = s_cpy(p, ", CD HIRQ ");
    p = s_hex(p, CD_HIRQ, 4);
    p = s_cpy(p, " CR1-4");
    for (i = 0; i < 4; i++)
    {
        *p++ = ' ';
        p = s_hex(p, CD_CR(i), 4);
    }
    p = s_cpy(p, " FIFO ");
    p = s_dec(p, (s32)fifo);
    if (dl_cd)                                      /* (not kept when the CD drive came back exactly) */
    {
        p = s_cpy(p, ", CD WRITES ");
        p = s_dec(p, (s32)dl_cdn);
        p = s_cpy(p, " LAST AT ");
        p = s_hex(p, dl_cdlast, 8);
    }
    if (dl_notes == 0)
    {
        p = s_cpy(p, ", WAITED ");
        p = s_dec(p, (s32)auto_wait);
        p = s_cpy(p, " VBLANKS FOR A QUIET CD DRIVE, BUFFERS EMPTIED");
    }
    if (fifo)
        p = s_cpy(p, ", ITS CD TRANSFER ENDED FOR THIS NOTE");
    *p++ = '\r';
    *p++ = '\n';
    dl_notes++;
    if (fifo)
        st_cd_end();
    w("/SAROO/saroo.log", -2, (int)(p - line), line);
    *p = 0;
    link_puts(f, line + 10);                        /* [USB_LINK] (without "DEBUGGER: ") */
    if (f->type < 12 && dl_cd)                      /* the reset button, a crash */
        cd_dump(w);
}

/* The game's VBLANK handler next, as vbi_entry would have gone on (a frame
   for its rte built below the interrupt's, I=14), when a type 13 stop from
   vbi_entry was only a note or a check. */
static void vbi_into(frame_t *f)
{
    u32 sp = f->r[15] - 8;

    R32(sp) = f->pc;
    R32(sp + 4) = f->sr;
    f->r[15] = sp;
    f->pc = mon_game_vbi;
    f->sr = (f->sr & 0x0Fu) | 0xE0u;
}

/* A load from the desktop waits for a quiet CD drive. At 300 VBLANKs Metal
   Slug's boot was still reading the disc (10 sectors held in the CD block's
   buffers): its level loaded over that froze the whole console a frame
   later, the reset button too, every time; its loads in the game, over a
   quiet drive, work. Quiet: the drive's periodic report (no command
   answer in CR1-CR4) says pause, standby or playing an audio track, and
   nothing waits in the FIFO. At most AUTO_WAIT more VBLANKs, then it loads
   anyway. The buffers are emptied before the load (Reset Selector). */
#define AUTO_WAIT   1800                            /* 30 seconds (auto_wait: with the notes) */

static int cd_quiet(void)
{
    u16 c1 = CD_CR(0), s = (u16)((c1 >> 8) & 0x0Fu);

    return (CD_HIRQ & 1) && (c1 & 0xF000u) == 0x2000u && !st_fifo() &&
           (s == 1 || s == 2 || (s == 3 && !(CD_CR(1) & 0x4000u)));
}

static void put(int c, int r, const char *s, int pal)
{
    volatile u16 *m = (volatile u16 *)(VRAM + MAP_OFF) + r * 64 + c + x0;

    for (; *s && c < COLS; s++, c++)
        *m++ = (u16)(pal << 12 | (CHR_BASE + (*s & 0x7F)));
}

static void clear(void)
{
    volatile u16 *m = (volatile u16 *)(VRAM + MAP_OFF);
    int i;

    for (i = 0; i < 64 * 32; i++)
        m[i] = (u16)(P_WHITE << 12 | (CHR_BASE + ' '));
}

/* ---- SH-2 disassembler ---- */

typedef struct
{
    const char *pat, *fmt;
} op_t;

/* n: bits 11-8, m: bits 7-4 (as registers); %s signed #imm, %x #$imm, %b/%w @(disp,Rm bits 7-4) byte/word,
   %D/%E @(disp*4,Rn/Rm), %B/%W/%G @(disp,gbr), %P/%Q PC-relative word/long, %8/%C branch targets */
static const op_t ops[] =
{
    { "0000000000001001", "nop" },          { "0000000000001011", "rts" },          { "0000000000101011", "rte" },
    { "0000000000001000", "clrt" },         { "0000000000011000", "sett" },         { "0000000000101000", "clrmac" },
    { "0000000000011011", "sleep" },        { "0000000000011001", "div0u" },
    { "0000nnnn00000010", "stc sr,%n" },    { "0000nnnn00010010", "stc gbr,%n" },   { "0000nnnn00100010", "stc vbr,%n" },
    { "0000nnnn00001010", "sts mach,%n" },  { "0000nnnn00011010", "sts macl,%n" },  { "0000nnnn00101010", "sts pr,%n" },
    { "0000nnnn00101001", "movt %n" },      { "0000nnnn00000011", "bsrf %n" },      { "0000nnnn00100011", "braf %n" },
    { "0000nnnnmmmm0100", "mov.b %m,@(r0,%n)" }, { "0000nnnnmmmm0101", "mov.w %m,@(r0,%n)" },
    { "0000nnnnmmmm0110", "mov.l %m,@(r0,%n)" }, { "0000nnnnmmmm0111", "mul.l %m,%n" },
    { "0000nnnnmmmm1100", "mov.b @(r0,%m),%n" }, { "0000nnnnmmmm1101", "mov.w @(r0,%m),%n" },
    { "0000nnnnmmmm1110", "mov.l @(r0,%m),%n" }, { "0000nnnnmmmm1111", "mac.l @%m+,@%n+" },
    { "0001nnnnmmmmdddd", "mov.l %m,%D" },
    { "0010nnnnmmmm0000", "mov.b %m,@%n" }, { "0010nnnnmmmm0001", "mov.w %m,@%n" }, { "0010nnnnmmmm0010", "mov.l %m,@%n" },
    { "0010nnnnmmmm0100", "mov.b %m,@-%n" }, { "0010nnnnmmmm0101", "mov.w %m,@-%n" }, { "0010nnnnmmmm0110", "mov.l %m,@-%n" },
    { "0010nnnnmmmm0111", "div0s %m,%n" },  { "0010nnnnmmmm1000", "tst %m,%n" },    { "0010nnnnmmmm1001", "and %m,%n" },
    { "0010nnnnmmmm1010", "xor %m,%n" },    { "0010nnnnmmmm1011", "or %m,%n" },     { "0010nnnnmmmm1100", "cmp/str %m,%n" },
    { "0010nnnnmmmm1101", "xtrct %m,%n" },  { "0010nnnnmmmm1110", "mulu.w %m,%n" }, { "0010nnnnmmmm1111", "muls.w %m,%n" },
    { "0011nnnnmmmm0000", "cmp/eq %m,%n" }, { "0011nnnnmmmm0010", "cmp/hs %m,%n" }, { "0011nnnnmmmm0011", "cmp/ge %m,%n" },
    { "0011nnnnmmmm0100", "div1 %m,%n" },   { "0011nnnnmmmm0101", "dmulu.l %m,%n" }, { "0011nnnnmmmm0110", "cmp/hi %m,%n" },
    { "0011nnnnmmmm0111", "cmp/gt %m,%n" }, { "0011nnnnmmmm1000", "sub %m,%n" },    { "0011nnnnmmmm1010", "subc %m,%n" },
    { "0011nnnnmmmm1011", "subv %m,%n" },   { "0011nnnnmmmm1100", "add %m,%n" },    { "0011nnnnmmmm1101", "dmuls.l %m,%n" },
    { "0011nnnnmmmm1110", "addc %m,%n" },   { "0011nnnnmmmm1111", "addv %m,%n" },
    { "0100nnnn00000000", "shll %n" },      { "0100nnnn00000001", "shlr %n" },      { "0100nnnn00000010", "sts.l mach,@-%n" },
    { "0100nnnn00000011", "stc.l sr,@-%n" }, { "0100nnnn00000100", "rotl %n" },     { "0100nnnn00000101", "rotr %n" },
    { "0100nnnn00000110", "lds.l @%n+,mach" }, { "0100nnnn00000111", "ldc.l @%n+,sr" }, { "0100nnnn00001000", "shll2 %n" },
    { "0100nnnn00001001", "shlr2 %n" },     { "0100nnnn00001010", "lds %n,mach" },  { "0100nnnn00001011", "jsr @%n" },
    { "0100nnnn00001110", "ldc %n,sr" },    { "0100nnnn00010000", "dt %n" },        { "0100nnnn00010001", "cmp/pz %n" },
    { "0100nnnn00010010", "sts.l macl,@-%n" }, { "0100nnnn00010011", "stc.l gbr,@-%n" }, { "0100nnnn00010101", "cmp/pl %n" },
    { "0100nnnn00010110", "lds.l @%n+,macl" }, { "0100nnnn00010111", "ldc.l @%n+,gbr" }, { "0100nnnn00011000", "shll8 %n" },
    { "0100nnnn00011001", "shlr8 %n" },     { "0100nnnn00011010", "lds %n,macl" },  { "0100nnnn00011011", "tas.b @%n" },
    { "0100nnnn00011110", "ldc %n,gbr" },   { "0100nnnn00100000", "shal %n" },      { "0100nnnn00100001", "shar %n" },
    { "0100nnnn00100010", "sts.l pr,@-%n" }, { "0100nnnn00100011", "stc.l vbr,@-%n" }, { "0100nnnn00100100", "rotcl %n" },
    { "0100nnnn00100101", "rotcr %n" },     { "0100nnnn00100110", "lds.l @%n+,pr" }, { "0100nnnn00100111", "ldc.l @%n+,vbr" },
    { "0100nnnn00101000", "shll16 %n" },    { "0100nnnn00101001", "shlr16 %n" },    { "0100nnnn00101010", "lds %n,pr" },
    { "0100nnnn00101011", "jmp @%n" },      { "0100nnnn00101110", "ldc %n,vbr" },   { "0100nnnnmmmm1111", "mac.w @%m+,@%n+" },
    { "0101nnnnmmmmdddd", "mov.l %E,%n" },
    { "0110nnnnmmmm0000", "mov.b @%m,%n" }, { "0110nnnnmmmm0001", "mov.w @%m,%n" }, { "0110nnnnmmmm0010", "mov.l @%m,%n" },
    { "0110nnnnmmmm0011", "mov %m,%n" },    { "0110nnnnmmmm0100", "mov.b @%m+,%n" }, { "0110nnnnmmmm0101", "mov.w @%m+,%n" },
    { "0110nnnnmmmm0110", "mov.l @%m+,%n" }, { "0110nnnnmmmm0111", "not %m,%n" },   { "0110nnnnmmmm1000", "swap.b %m,%n" },
    { "0110nnnnmmmm1001", "swap.w %m,%n" }, { "0110nnnnmmmm1010", "negc %m,%n" },   { "0110nnnnmmmm1011", "neg %m,%n" },
    { "0110nnnnmmmm1100", "extu.b %m,%n" }, { "0110nnnnmmmm1101", "extu.w %m,%n" }, { "0110nnnnmmmm1110", "exts.b %m,%n" },
    { "0110nnnnmmmm1111", "exts.w %m,%n" },
    { "0111nnnniiiiiiii", "add %s,%n" },
    { "10000000mmmmdddd", "mov.b r0,%b" },  { "10000001mmmmdddd", "mov.w r0,%w" },
    { "10000100mmmmdddd", "mov.b %b,r0" },  { "10000101mmmmdddd", "mov.w %w,r0" },
    { "10001000iiiiiiii", "cmp/eq %s,r0" }, { "10001001dddddddd", "bt %8" },        { "10001011dddddddd", "bf %8" },
    { "10001101dddddddd", "bt/s %8" },      { "10001111dddddddd", "bf/s %8" },
    { "1001nnnndddddddd", "mov.w %P,%n" },
    { "1010dddddddddddd", "bra %C" },       { "1011dddddddddddd", "bsr %C" },
    { "11000000dddddddd", "mov.b r0,%B" },  { "11000001dddddddd", "mov.w r0,%W" },  { "11000010dddddddd", "mov.l r0,%G" },
    { "11000011iiiiiiii", "trapa %x" },     { "11000100dddddddd", "mov.b %B,r0" },  { "11000101dddddddd", "mov.w %W,r0" },
    { "11000110dddddddd", "mov.l %G,r0" },  { "11000111dddddddd", "mova %Q,r0" },
    { "11001000iiiiiiii", "tst %x,r0" },    { "11001001iiiiiiii", "and %x,r0" },    { "11001010iiiiiiii", "xor %x,r0" },
    { "11001011iiiiiiii", "or %x,r0" },     { "11001100iiiiiiii", "tst.b %x,@(r0,gbr)" }, { "11001101iiiiiiii", "and.b %x,@(r0,gbr)" },
    { "11001110iiiiiiii", "xor.b %x,@(r0,gbr)" }, { "11001111iiiiiiii", "or.b %x,@(r0,gbr)" },
    { "1101nnnndddddddd", "mov.l %Q,%n" },
    { "1110nnnniiiiiiii", "mov %s,%n" },
};
#define N_OPS   (int)(sizeof(ops) / sizeof(ops[0]))

static u16 op_mask[N_OPS], op_match[N_OPS];
static int ops_ready;

static void ops_init(void)
{
    int i, b;

    for (i = 0; i < N_OPS; i++)
    {
        u16 mk = 0, mt = 0;

        for (b = 0; b < 16; b++)
        {
            char ch = ops[i].pat[b];

            mk <<= 1;
            mt <<= 1;
            if (ch == '0' || ch == '1')
            {
                mk |= 1;
                mt |= (u16)(ch == '1');
            }
        }
        op_mask[i] = mk;
        op_match[i] = mt;
    }
    ops_ready = 1;
}

static char *s_disp(char *p, u32 d, const char *base)
{
    p = s_cpy(p, "@(");
    p = s_dec(p, (s32)d);
    *p++ = ',';
    p = s_cpy(p, base);
    return s_cpy(p, ")");
}

static void disasm(u32 pc, u16 op, char *out)
{
    const char *f;
    char  rb[4];
    int   i, n = (op >> 8) & 15, m = (op >> 4) & 15;
    u32   d4 = op & 15u, d8 = op & 0xFFu;
    s32   s8v = (s8)(op & 0xFF), s12 = ((s32)((u32)op << 20)) >> 20;
    char *p = out;

    if (!ops_ready)
        ops_init();
    for (i = 0; i < N_OPS; i++)
        if ((op & op_mask[i]) == op_match[i])
            break;
    if (i == N_OPS)
    {
        p = s_cpy(p, ".word $");
        s_hex(p, op, 4);
        return;
    }
    for (f = ops[i].fmt; *f; f++)
    {
        if (*f != '%')
        {
            *p++ = *f;
            continue;
        }
        switch (*++f)
        {
        case 'n': p = s_reg(p, n); break;
        case 'm': p = s_reg(p, m); break;
        case 's': *p++ = '#'; p = s_dec(p, s8v); break;
        case 'x': p = s_cpy(p, "#$"); p = s_hex(p, d8, 2); break;
        case 'b': s_reg(rb, m); p = s_disp(p, d4, rb); break;
        case 'w': s_reg(rb, m); p = s_disp(p, d4 * 2, rb); break;
        case 'D': s_reg(rb, n); p = s_disp(p, d4 * 4, rb); break;
        case 'E': s_reg(rb, m); p = s_disp(p, d4 * 4, rb); break;
        case 'B': p = s_disp(p, d8, "gbr"); break;
        case 'W': p = s_disp(p, d8 * 2, "gbr"); break;
        case 'G': p = s_disp(p, d8 * 4, "gbr"); break;
        case 'P': p = s_cpy(p, "@($"); p = s_hex(p, pc + 4 + d8 * 2, 8); *p++ = ')'; break;
        case 'Q': p = s_cpy(p, "@($"); p = s_hex(p, (pc & ~3u) + 4 + d8 * 4, 8); *p++ = ')'; break;
        case '8': *p++ = '$'; p = s_hex(p, pc + 4 + (u32)(s8v * 2), 8); break;
        case 'C': *p++ = '$'; p = s_hex(p, pc + 4 + (u32)(s12 * 2), 8); break;
        }
    }
    *p = 0;
}

/* a branch with a delay slot (the instruction after it runs first) */
static int delayed(u16 op)
{
    return (op & 0xE000) == 0xA000 ||                               /* bra, bsr */
           (op & 0xF0DF) == 0x0003 ||                               /* bsrf, braf */
           (op & 0xF0DF) == 0x400B ||                               /* jsr, jmp */
           op == 0x000B || op == 0x002B ||                          /* rts, rte */
           (op & 0xFD00) == 0x8D00;                                 /* bt/s, bf/s */
}

/* where the instruction at pc goes next (up to 2 places) */
static int next_pcs(const frame_t *f, u32 pc, u32 *out)
{
    u16 op = CODE(pc);
    int n = (op >> 8) & 15;
    s32 d8 = (s8)(op & 0xFF), d12 = ((s32)((u32)op << 20)) >> 20;

    if ((op & 0xFF00) == 0x8900 || (op & 0xFF00) == 0x8B00)        /* bt, bf */
    {
        out[0] = pc + 2;
        out[1] = pc + 4 + (u32)(d8 * 2);
        return 2;
    }
    if ((op & 0xFF00) == 0x8D00 || (op & 0xFF00) == 0x8F00)        /* bt/s, bf/s: after the delay slot */
    {
        out[0] = pc + 4;
        out[1] = pc + 4 + (u32)(d8 * 2);
        return 2;
    }
    if ((op & 0xE000) == 0xA000)                                   /* bra, bsr */
        out[0] = pc + 4 + (u32)(d12 * 2);
    else if ((op & 0xF0FF) == 0x0023 || (op & 0xF0FF) == 0x0003)   /* braf, bsrf */
        out[0] = pc + 4 + f->r[n];
    else if ((op & 0xF0FF) == 0x402B || (op & 0xF0FF) == 0x400B)   /* jmp, jsr */
        out[0] = f->r[n];
    else if (op == 0x000B)                                         /* rts */
        out[0] = f->pr;
    else if (op == 0x002B)                                         /* rte: the PC on the stack */
        out[0] = readable(f->r[15]) ? R32(f->r[15] & ~3u) : 0;
    else if ((op & 0xFF00) == 0xC300)                              /* trapa */
        out[0] = R32(f->vbr + (op & 0xFFu) * 4);
    else
        out[0] = pc + 2;
    return 1;
}

/* ---- breakpoints, steps, the watchpoint (their tables: before real_code) ---- */

static int  mode;                                   /* what the temporary breakpoints are for */
enum { M_NONE, M_STEP, M_PASS };                     /* M_PASS: past a breakpoint, then on without stopping */
static u32  watch;
static u32  ubc_step_pc;

#define BARA        R32(0xFFFFFF40u)
#define BAMRA       R32(0xFFFFFF44u)
#define BBRA        R16(0xFFFFFF48u)
#define BARB        R32(0xFFFFFF60u)
#define BAMRB       R32(0xFFFFFF64u)
#define BBRB        R16(0xFFFFFF68u)
#define BRCR        R16(0xFFFFFF78u)

static void cap_upd(u32 a, u16 v)                  /* 0.99: as cap_set, only what changed written (cart RAM writes
                                                       are slow; reads come from the cache) */
{
    u32 o;

    if (!is_vreg(a))
        return;
    o = (a & 0x1FFu) / 2;
    if (mon_capv[o] != v)
        mon_capv[o] = v;
    if (!mon_capw[o])
        mon_capw[o] = 1;
}

static inline __attribute__((always_inline)) int src_ram(u32 a)    /* work RAM, high or low, cached or not (a copy loop's
                                                                      source; 1.00: inline, mon_loop_end's code together) */
{
    return (a >= 0x06000000u && a < 0x06100000u) || (a >= 0x26000000u && a < 0x26100000u) ||
           (a >= 0x00200000u && a < 0x00300000u) || (a >= 0x20200000u && a < 0x20300000u);
}

/* 0.98, the copy-loop skip. From meas_fast (crt.S, on mon_mfstk), a VDP2
   write recorded at a copy loop's place (slot ix, cap_t.gen 0x80 | m) whose
   exit is known (mon_capx): the word just recorded is the loop's first
   (its source R[m] - size, its address from R[] as meas_fast worked it
   out); channel B goes off, channel A traps at the exit, before it runs.
   Metal Slug copies 96 VDP2 registers from its buffer every frame in its
   VBLANK handler: a trap each (28 us at least) outlasted the VBLANK and the
   picture broke. Not while channel A is in use (a step) or background
   recording turns channel B off and on itself. */
#ifdef LOOP_ARM_C                                   /* 0.99: done in crt.S (cap_mark); this its reference, for the PC tests */
void mon_loop_arm(u32 ix)
{
    const cap_t *e = &mon_capt[ix & (CAP_N - 1)];
    u32 x = mon_capx[ix & (CAP_N - 1)], sz = e->kind == 2 ? 4u : 2u, d;

    if (mon_lp[0] || !x || !(e->gen & 0x80) || (e->gen & 15) == 15 || (e->kind != 1 && e->kind != 2) || !mon_mf[0] ||
        mon_bg_on || BBRA)
        return;
    d = mon_mfr[e->base] + (u32)(s32)e->add;        /* (base 16: GBR, R[16]) */
    if (e->xreg != 0xFF)
        d += mon_mfr[e->xreg & 15];
    mon_lp[5] = ix & (CAP_N - 1);
    mon_lp[6] = mon_mfr[e->gen & 15] - sz;
    mon_lp[7] = d;
    mon_lp[8] = sz;
    mon_lp[0] = x;
    mon_lp[2]++;
    BBRB = 0;                                       /* channel B off */
    BARA = x;                                       /* channel A: the exit's instruction fetch, before it runs (BRCR's
                                                       PCBA 0: its trap's PC the exit) */
    BAMRA = 0;
    BBRA = 0x0054;
}
#endif

/* From meas_fast, channel A's trap at the armed exit: the words the loop
   copied after the first, from the source (unchanged: the loop read it),
   into the shadow, if R[] now says the loop went on from the first word
   as one copy (the source and the address moved on together, a whole
   number of words); else counted, and the capture paused (mon_cap[6]: the
   shadow not exact). Channel A off, channel B on again. */
void mon_loop_end(void)
{
    const cap_t *e = &mon_capt[mon_lp[5] & (CAP_N - 1)];
    u32 sz = mon_lp[8], s0 = mon_lp[6], d0 = mon_lp[7], s, d, n, k, o;

    mon_lp[0] = 0;
    BBRA = 0;
    BBRB = 0x0068;
    s = mon_mfr[e->gen & 15] - sz;
    d = mon_mfr[e->base] + (u32)(s32)e->add;
    if (e->xreg != 0xFF)
        d += mon_mfr[e->xreg & 15];
    n = sz == 4 ? (s - s0) >> 2 : (s - s0) >> 1;    /* (no division, no shift by a variable: library calls on the trap
                                                       path, more code cold in the cache) */
    if (!(e->gen & 0x80) || (e->kind == 2 ? 4u : 2u) != sz || s < s0 || ((s - s0) & (sz - 1)) || n > 256 ||
        d - d0 != n * sz || !src_ram(s0) || !src_ram(s) || !watched(d0) || !watched(d))
    {
        mon_lp[4]++;                                /* (in the snap's pauses, cap_n[6]: the shadow not exact) */
        return;
    }
    n *= sz / 2;                                    /* registers after the first word (a long is two) */
    s0 += sz;
    o = ((d0 & 0x1FFu) + sz) / 2;                   /* (1.00: the shadow written here, not by a cap_upd call a
                                                       register: 241 us an exit in 0.99; past 0x1FF: not VDP2's) */
    for (k = 0; k < n && o + k < N_VREGS; k++)
    {
        u16 v = R16(s0 + k * 2);

        if (mon_capv[o + k] != v)                   /* (only what changed written: cart RAM writes are slow) */
            mon_capv[o + k] = v;
        if (!mon_capw[o + k])
            mon_capw[o + k] = 1;
    }
    mon_lp[3] += n;
}

/* 1.00: from crt.S's illegal instruction entry (ginst_entry, on mon_mfstk,
   the game's registers in R[] as meas_fast's), a store breakpoint whose
   store its first hit decoded (sbp_hit: sbp_d) taken here, not through the
   full entry: recorded (a VDP2 register: the shadow), done (channel B off
   around the debugger's own write), the game on after it. 0.99 timed hits
   through the full entry at 1.3 ms each or more (its code cold in the
   cache, read over the cart bus): Metal Slug has about 9 a frame. 0: the
   full entry takes it (not one, its first hit, a capture trap that came in
   the entry's first instructions, the capture off, a watch or a step, the
   reset button's frames, the reset button pressed, an address error, the
   SAROO's CS1, the debugger, the 16 bytes below the game's stack pointer;
   @-R0 or @-R15, which R[] can't give back: crt.S's way out takes R0 from
   the game's stack, R15 from the exception's frame). pcp: the game's PC on
   its stack. rec_learn isn't run here (its first hit ran it). */
static int in_debugger(u32 a);

int mon_sbp_fast(u32 *pcp)
{
    u32 pc = *pcp, s = mon_mfr[15], a, v, t0, dt, c;
    u16 b = 0;
    u8 temp;
    int i, sz, w;
    const sbpd_t *d;

    if (!mon_mf[0] || watch_on || ubc_step || rec_on || rec_bg || mon_nmi ||
        (mon_self && mon_self + 8 <= s && mon_self + 16 >= s))
        return 0;
    for (i = 0; i < nsbp && sbp[i] != pc; i++)
        ;
    if (i == nsbp || !sbp_d[i].sz || CODE(pc) != BP_OP)
        return 0;
    d = &sbp_d[i];
    sz = d->sz;
    a = mon_mfr[d->base] + d->x + (d->xr ? mon_mfr[0] : 0u) - (d->pre ? (u32)sz : 0u);    /* (base 16: GBR, R[16]) */
    v = mon_mfr[d->vreg];
    if (d->pre && d->vreg == d->base)
        v -= (u32)sz;                               /* (mov.l rn,@-rn stores rn already decremented) */
    if ((a & (u32)(sz - 1)) || ((a & 0x0F000000u) == 0x04000000u && (a >> 28) <= 2) || in_debugger(a) ||
        (d->pre && (d->base == 0 || d->base == 15)) || (a < s && a + (u32)sz > s - 16))
        return 0;
    temp = R8(0xFFFFFE13u);                         /* the FRT's TEMP, for the game (see mon_main) */
    t0 = (u32)R8(0xFFFFFE12u) << 8;
    t0 |= R8(0xFFFFFE13u);
    if (is_vreg(a))
    {
        cap_upd(a, sz == 4 ? (u16)(v >> 16) : (u16)v);
        if (sz == 4)
            cap_upd(a + 2, (u16)v);
        mon_cap[4]++;
    }
    w = watched(a);
    if (w)
    {
        b = BBRB;
        BBRB = 0;                                   /* (else the debugger's own write traps) */
    }
    if (sz == 4)
        R32(a) = v;
    else
        R16(a) = (u16)v;
    if (w)
    {
        (void)BRCR;
        BBRB = b;
    }
    if (d->pre)
        mon_mfr[d->base] -= (u32)sz;
    *pcp = pc + 2;
    if (w)
    {                                               /* stays while it writes the watched registers (as sbp_hit) */
        sbp_vdp[i] = 1;
        sbp_hits[i] = 0;
        sbp_seen[i] = mon_frames;
    }
    else if (++sbp_hits[i] >= SBP_TRIES)
        sbp_drop(i);
    dt = (((u32)R8(0xFFFFFE12u) << 8 | R8(0xFFFFFE13u)) - t0) & 0xFFFFu;
    c = R8(0xFFFFFE16u) & 3;                        /* TCR: in clock/8 ticks */
    if (dt >= 0x1000u)
        mon_tk[9]++;
    else
    {
        mon_tk[7]++;
        mon_tk[8] += c == 1 ? dt << 2 : c == 2 ? dt << 4 : dt;
    }
    R8(0xFFFFFE12u) = temp;
    return 1;
}

static void ubc_apply(void)
{
    u16 brcr = 0x1000;

    if (mon_lp[0])                                  /* a copy-loop skip cut short: its words not recorded */
    {
        mon_lp[0] = 0;
        mon_lp[1]++;                                /* (in the snap's pauses) */
    }
    mon_arm_b = 0;
    if (ubc_step)                                   /* channel A: after the instruction at ubc_step_pc */
    {
        BARA = ubc_step_pc;
        BAMRA = 0;
        BBRA = 0x0054;                              /* CPU, instruction fetch, read */
        brcr |= 0x0400;
    }
    else                                            /* (0.97: no longer VDP1's registers for the trap count) */
        BBRA = 0;
    if (meas_on())                                  /* channel B: the capture, VDP2's registers only (0.97: not the
                                                       SCU's too: every trap at a write the capture doesn't keep went
                                                       to the full entry, the BIOS dispatcher's IMS write each
                                                       interrupt, so Virtua Fighter 2's VBLANK handlers, which let
                                                       interrupts in, outlasted a frame and nested until the stack
                                                       ran over the game's data) */
    {
        BARB = 0x25F80000u;
        BAMRB = 0x200001FFu;                        /* 0x05F8/0x25F8, the first 0x200 bytes */
        BBRB = 0x0068;
    }
    else if (watch_on)                              /* channel B: a CPU write in the 8 bytes at watch, armed by crt.S's
                                                       way out after its own writes to the game's stack (mon_arm_b:
                                                       on the game's 16 bytes below its stack pointer they'd match,
                                                       and the game stop at once again at its PC) */
    {
        BARB = watch;
        BAMRB = 7;
        BBRB = 0;
        mon_arm_b = 0x0068;
    }
    else if (rec_on || rec_bg)                      /* or: any CPU write to the VDP2 registers, recorded */
    {
        BARB = 0x25F80000u;
        BAMRB = 0x200001FFu;                        /* 0x05F8/0x25F8, the first 0x200 bytes */
        BBRB = 0x0068;
    }
    else if (dl_cd && !rec_on)                      /* or: after a desktop load, CPU writes to the CD block
                                                       (0x25890000 registers, 0x25818000 data: one mask) */
    {
        BARB = 0x25890000u;
        BAMRB = 0x2008FFFFu;
        BBRB = 0x0068;
    }
    else if (auto_slot && auto_vec)                 /* or: a load from the desktop waiting, the game setting its own
                                                       VBLANK vector (vbi_entry counts the frames: hooked again) */
    {
        BARB = auto_vec;
        BAMRB = 0x20000003u;
        BBRB = 0x0068;
    }
    else
        BBRB = 0;
    mon_bg_on = !watch_on && !rec_on && rec_bg;     /* (vbi_entry turns it off for the VBLANK handler, vbi_exit on) */
    mon_mf[0] = (u32)meas_on();                     /* (ubr_entry: the trap count's traps to meas_fast) */
    if (MEAS && cap_was_on && !meas_on())
        mon_cap[6]++;                               /* the capture paused (a watch, a step in ROM): writes may be missed */
    cap_was_on = meas_on();
    BRCR = brcr;
}

static void ubc_off(void)
{
    if (mon_lp[0])                                  /* (a copy-loop skip cut short) */
    {
        mon_lp[0] = 0;
        mon_lp[1]++;
    }
    mon_mf[0] = 0;
    mon_bg_on = 0;
    mon_arm_b = 0;
    BBRA = 0;
    BBRB = 0;
    BRCR = 0;
}

static int bp_find(u32 a)
{
    int i;

    for (i = 0; i < nbp; i++)
        if (bp[i] == a)
            return i;
    return -1;
}

static void bps_insert(void)
{
    int i;

    if (bps_in)
        return;
    for (i = 0; i < nbp; i++)
    {
        bp_old[i] = CODE(bp[i]);
        CODE(bp[i]) = BP_OP;
    }
    bps_in = 1;
}

static void bps_remove(void)
{
    int i;

    if (!bps_in)
        return;
    for (i = nbp - 1; i >= 0; i--)
        if (CODE(bp[i]) == BP_OP)                   /* (else the game loaded other code there: left alone) */
            CODE(bp[i]) = bp_old[i];
    bps_in = 0;
}

static int tmps_remove(u32 pc)                      /* 1 if the game stopped on one of them */
{
    int i, hit = 0;

    for (i = ntmp - 1; i >= 0; i--)
    {
        if (CODE(tmp[i]) == BP_OP)
            CODE(tmp[i]) = tmp_old[i];
        if (tmp[i] == pc)
            hit = 1;
    }
    ntmp = 0;
    return hit;
}

/* 1 if an illegal instruction at a (or the one before: the CPU may save the
   address after it) is one of this debugger's own: a store breakpoint
   (recording after the reset button), a step's, a breakpoint, the game's
   start. After a desktop load each of those was noted in saroo.log as a
   crash (0.91: 27 notes of 130 lines from Metal Slug's VDP2 copy loop, the
   frames after the reset button crawling while they were written). */
static int own_trap(u32 a)
{
    int k, i;

    for (k = 0; k < 2; k++, a -= 2)
    {
        for (i = 0; i < ntmp; i++)
            if (tmp[i] == a)
                return 1;
        if (sbp_find(a) >= 0 || bp_find(a) >= 0 || a == start_bp)
            return 1;
    }
    return 0;
}

/* breakpoints on the next instruction(s); in ROM: the user break controller */
static void step_arm(const frame_t *f, int m)
{
    u32 nx[2];
    int i, k = next_pcs(f, f->pc, nx);

    mode = m;
    ntmp = 0;
    step_from = f->pc;                              /* (step_record: a store it runs, recorded) */
    step_nn = k;
    for (i = 0; i < k; i++)
        step_nx[i] = nx[i];
    for (i = 0; i < k; i++)
        if (!patchable(nx[i]))
        {
            ubc_step = 1;                           /* (waits while the game masks interrupts) */
            ubc_step_pc = f->pc;
            return;
        }
    for (i = 0; i < k; i++)
        if (i == 0 || nx[1] != nx[0])
        {
            tmp[ntmp] = nx[i];
            tmp_old[ntmp] = CODE(nx[i]);
            CODE(nx[i]) = BP_OP;
            ntmp++;
        }
}

/* ---- the screen ---- */

#define VIEW_TOP    14
#define VIEW_N      10

static int  view, cur, editing, edig, quit_armed, vtop;   /* view: 0 code, 1 memory, 2 VDP2 registers, 3 save states */
static u32  dtop, mtop, eval;
static char msg[44];
static const char *why;

static const char *const rname[23] =
{
    "R0", "R1", "R2", "R3", "R4", "R5", "R6", "R7", "R8", "R9", "R10", "R11", "R12", "R13", "R14", "R15",
    "PC", "SR", "PR", "GBR", "VBR", "MCH", "MCL"
};

static u32 cur_addr(void)
{
    return view ? mtop + (u32)cur * 8 : dtop + (u32)cur * 2;
}

static void draw(const frame_t *f)
{
    char b[48], *p;
    const u32 *regs = (const u32 *)f;
    int  i, r;

    clear();
    p = s_cpy(b, "DEBUGGER  ");
    for (i = 0; i < 28 && HDR->game[i]; i++)
        *p++ = HDR->game[i];
    *p = 0;
    put(0, 1, b, P_YELLOW);
    p = s_cpy(b, "STOPPED: ");
    p = s_cpy(p, why);
    put(0, 2, b, (f->type == 4 && mode == M_NONE && bp_find(f->pc) < 0 && f->pc != start_bp) || f->type == 6 ||
                 f->type == 9 || f->type == 10 ? P_RED : P_WHITE);
    for (i = 0; i < 23; i++)                        /* R0-R15, then PC SR PR GBR VBR MACH MACL: 3 a row */
    {
        p = s_cpy(b, rname[i]);
        while (p < b + 4)                           /* label, value, then a space before the next column */
            *p++ = ' ';
        s_hex(p, regs[i], 8);
        put((i % 3) * 13, 4 + i / 3, b, i == 16 ? P_GREEN : P_WHITE);
    }
    p = s_cpy(b, "T=");
    p = s_dec(p, (s32)(f->sr & 1));
    p = s_cpy(p, " S=");
    p = s_dec(p, (s32)((f->sr >> 1) & 1));
    p = s_cpy(p, " I=");
    s_dec(p, (s32)((f->sr >> 4) & 15));
    put(26, 11, b, P_WHITE);

    if (view == 2)
    {
        if (vreadable > 0)
            p = s_cpy(b, "VDP2 REGISTERS: READ BACK");
        else if (nrec_writes || nsrc() || cap_any())    /* the screen's registers: recorded, from the game's RAM, guessed */
        {
            int nr, nm, ng;

            sreg_count(&nr, &nm, &ng, 0);
            p = s_cpy(b, "VDP2: ");
            p = s_dec(p, nr);
            p = s_cpy(p, " REC ");
            p = s_dec(p, nm);
            p = s_cpy(p, " FROM RAM ");
            p = s_dec(p, ng);
            p = s_cpy(p, " GUESSED");
        }
        else if (vcopy)
        {
            p = s_cpy(b, "VDP2 REGISTERS: GAME COPY AT ");
            p = s_hex(p, vcopy, 8);
        }
        else
            p = s_cpy(b, "VDP2: NO COPY FOUND, 2 REGISTERS ONLY");
    }
    else if (view == 3)
        p = s_cpy(b, "SAVE STATES   C: SAVE  Y: LOAD");
    else
    {
        p = s_cpy(b, view ? "MEMORY" : "CODE");
        p = s_cpy(p, view ? "   C: WATCH WRITES" : "     C: BREAKPOINT");
    }
    if (watch_on && view == 1)
    {
        p = s_cpy(p, " (");
        p = s_hex(p, watch, 8);
        s_cpy(p, ")");
    }
    put(0, 13, b, P_YELLOW);
    r = 0;
    if (view == 3)                                  /* the slots, then what a state holds */
    {
        if (!st_known)
            st_look();
        for (r = 0; r < ST_SLOTS; r++)
        {
            p = s_cpy(b, r == cur ? "> SLOT " : "  SLOT ");
            *p++ = st_digit(r);
            s_cpy(p, st_busy ? "  ? (CD BUSY)" : st_used[r] ? "  SAVED" : "  EMPTY");
            put(0, VIEW_TOP + r, b, r == cur ? P_YELLOW : P_WHITE);
        }
        put(0, VIEW_TOP + 5, "RAM, VDP1/2, SOUND, CPU: ABOUT 4 MB", P_GREEN);
        put(0, VIEW_TOP + 6, "NOT THE SLAVE CPU (RESTARTED ON LOAD)", P_GREEN);
        put(0, VIEW_TOP + 7, "IN /STATE ON THE CARD (MAKE IT ONCE)", P_GREEN);
        r = VIEW_N;
    }
    for (; r < VIEW_N; r++)
    {
        int pal = r == cur ? P_YELLOW : P_WHITE;

        if (view == 0)
        {
            u32 a = dtop + (u32)r * 2;
            int isbp = bp_find(a) >= 0;

            b[0] = a == f->pc ? '>' : ' ';
            b[1] = isbp ? '*' : ' ';
            p = s_hex(b + 2, a, 8);
            *p++ = ' ';
            if (readable(a))
            {
                u16 op = R16(a & ~1u);

                p = s_hex(p, op, 4);
                *p++ = ' ';
                disasm(a, op, p);
                b[40] = 0;
            }
            else
                s_cpy(p, "--");
            if (isbp && r != cur)
                pal = P_RED;
            else if (a == f->pc && r != cur)
                pal = P_GREEN;
        }
        else if (view == 2)                         /* 8 registers a row: offset (green, no space: 38 columns), then 4 pairs */
        {
            int row = vtop + r;

            s_hex(b, (u32)row * 16, 3);
            b[3] = 0;
            put(0, VIEW_TOP + r, b, r == cur ? P_YELLOW : P_GREEN);
            p = b;
            for (i = 0; i < 8 && row * 8 + i < N_VREGS; i++)
            {
                if (i % 2 == 0 && i)
                    *p++ = ' ';
                p = s_hex(p, vregs[row * 8 + i], 4);
            }
            *p = 0;
            put(3, VIEW_TOP + r, b, pal);
            continue;
        }
        else
        {
            u32 a = mtop + (u32)r * 8;

            p = s_hex(b, a, 8);
            for (i = 0; i < 8; i++)
            {
                if (i % 4 == 0)
                    *p++ = ' ';
                if (readable(a + (u32)i))
                    p = s_hex(p, R8(a + (u32)i), 2);
                else
                    p = s_cpy(p, "--");
            }
            *p++ = ' ';
            for (i = 0; i < 8; i++)
            {
                u8 c = readable(a + (u32)i) ? R8(a + (u32)i) : '.';

                *p++ = (char)(c >= 32 && c < 127 ? c : '.');
            }
            *p = 0;
            if (watch_on && (watch & ~7u) == a && r != cur)
                pal = P_RED;
        }
        put(0, VIEW_TOP + r, b, pal);
    }
    if (editing)
    {
        put(0, 24, "GO TO", P_WHITE);
        for (i = 0; i < 8; i++)
        {
            b[0] = "0123456789ABCDEF"[(eval >> ((7 - i) * 4)) & 15];
            b[1] = 0;
            put(7 + i, 24, b, i == edig ? P_YELLOW : P_WHITE);
        }
        put(16, 24, "A OK  B CANCEL", P_WHITE);
    }
    else
        put(0, 24, msg, P_YELLOW);
    put(0, 25, "A RUN B STEP X GO TO Y PC/SP L R VIEW", P_WHITE);
    put(0, 26, "Z PICTURE  START RETURN TO DESKTOP", P_WHITE);
}

static void move(int d)                             /* the cursor d rows down (up when < 0) */
{
    u32 step = view ? 8 : 2;

    if (view == 3)                                  /* the 4 slots */
    {
        cur += d;
        if (cur < 0)
            cur = 0;
        if (cur >= ST_SLOTS)
            cur = ST_SLOTS - 1;
        return;
    }
    if (view == 2)                                  /* the registers: 18 rows */
    {
        cur += d;
        while (cur < 0)
        {
            vtop--;
            cur++;
        }
        while (cur >= VIEW_N)
        {
            vtop++;
            cur--;
        }
        if (vtop < 0)
            vtop = 0;
        if (vtop > N_VREGS / 8 - VIEW_N)
            vtop = N_VREGS / 8 - VIEW_N;
        return;
    }
    cur += d;
    if (cur < 0)
    {
        if (view)
            mtop += (u32)cur * step;
        else
            dtop += (u32)cur * step;
        cur = 0;
    }
    else if (cur >= VIEW_N)
    {
        if (view)
            mtop += (u32)(cur - VIEW_N + 1) * step;
        else
            dtop += (u32)(cur - VIEW_N + 1) * step;
        cur = VIEW_N - 1;
    }
}

/* RETURN TO DESKTOP without a reset: as it booted the game the OS left its
   kernel (code and initial data), the BIOS's RAM, its interrupt set-up and the
   SAROO's CS0 mode in cart RAM (OSRET, layout in kernel/main.c
   save_os_return()). The game is stopped (slave CPU off, SCU and CPU DMA,
   SCU DSP, watchdog), all that is put back and the kernel started at its
   entry: its clock change resets the VDPs, the SCU and the slave CPU. Returns
   only if there's no OSRET (an OS without it): then the reset as before. */
#define OSRET ((volatile u32 *)0x22084000u)

static void os_return(void)
{
    volatile u32 *b = OSRET;
    u32 i, n;

    if (b[0] != 0x4F535254u || b[2] != 0x06004000u || b[3] == 0 || b[3] > 0x70000u ||
        b[1] < 0x22001000u || b[1] + b[3] > b[4] || b[4] + 0x4000u > 0x22084000u)
        return;
#ifdef __sh__                                       /* (not in the PC test) */
    __asm__ volatile ("ldc %0, sr" : : "r" (0xF0) : "memory");
#endif
    smpc_cmd(0x03);                                /* SSHOFF: the game's slave CPU stopped */
    R32(0x25FE00A0u) = 0x0000BFFFu;                 /* SCU: interrupts masked */
    R32(0x25FE0010u) = 0;                           /* its DMA channels off */
    R32(0x25FE0030u) = 0;
    R32(0x25FE0050u) = 0;
    R32(0x25FE0080u) = 0;                           /* its DSP stopped */
    R32(0x25FE0098u) = 0;                           /* timer 1 off */
    R32(0xFFFFFFB0u) = 0;                           /* CPU DMA: DMAOR, CHCR0/1 off */
    R32(0xFFFFFF8Cu) = 0;
    R32(0xFFFFFF9Cu) = 0;
    R16(0xFFFFFE80u) = 0xA518u;                     /* watchdog stopped */
    for (i = 0; i < 20000u; i++)                    /* an SCU DMA under way ends */
        (void)R32(0x25FE007Cu);
    R32(0x25FE00A4u) = 0;                           /* SCU: what was waiting cleared */
    R16(0x25897004u) = (u16)((R16(0x25897004u) & ~0x3000u) | (b[5] & 0x3000u));   /* CS0 as the OS had it */
    n = 0x4000u / 4;
    for (i = 0; i < n; i++)
        R32(0x06000000u + i * 4) = R32(b[4] + i * 4);
    n = (b[3] + 3) / 4;
    for (i = 0; i < n; i++)
        R32(0x06004000u + i * 4) = R32(b[1] + i * 4);
    R16(0xFFFFFEE2u) = (u16)b[6];                   /* the OS's interrupt priorities and vectors */
    R16(0xFFFFFE60u) = (u16)b[7];
    R16(0xFFFFFE62u) = (u16)b[8];
    R16(0xFFFFFE64u) = (u16)b[9];
    R16(0xFFFFFE66u) = (u16)b[10];
    R16(0xFFFFFE68u) = (u16)b[11];
    R16(0xFFFFFEE4u) = (u16)b[12];
    R32(0xFFFFFF0Cu) = b[13];
    R32(0xFFFFFFA0u) = b[14];
    R32(0xFFFFFFA8u) = b[15];
    R8(0xFFFFFE10u) = (u8)b[16];
    R8(0xFFFFFE16u) = (u8)b[17];
    R8(0xFFFFFE17u) = (u8)b[18];
    R32(0x06000348u) = 0xFFFFFFFFu;                 /* the BIOS's SCU mask copy: all masked, as after a reset */
    R32(0x223BFFF0u) = 0;                           /* not the OS's screen-switch restart */
#ifdef __sh__
    __asm__ volatile ("ldc %0, vbr" : : "r" (0x06000000u));
#endif
    R8(0xFFFFFE92u) = 0x10;                         /* cache purged (the kernel's code is new) */
    R8(0xFFFFFE92u) = (u8)(b[19] & 0x0F) | 0x01;
    ((void (*)(void))0x06004000u)();                /* the kernel's start: stack, .bss, main */
}

static void quit_to_desktop(void)
{
    int s;

    bps_remove();
    rec_end();
    ubc_off();
    st_cd_end();                                    /* a CD transfer left open ended (the OS's file calls need it) */
    /* the game's CD audio stopped: the drive (the SAROO's) goes on playing
       through a SYSRES, and was heard again once the OS set up the sound */
    R16(0x25890008u) = (u16)~0x0001u;               /* HIRQ: CMOK cleared */
    R16(0x25890018u) = 0x1100;                      /* seek to 0: stop */
    R16(0x2589001Cu) = 0;
    R16(0x25890020u) = 0;
    R16(0x25890024u) = 0;
    for (s = 0; s < 0x200000 && !(R16(0x25890008u) & 0x0001); s++)
        ;
    smpc_cmd(0x07);                                 /* SNDOFF: the game's sound CPU stopped (SYSRES leaves it running) */
    for (s = 0; s < 32; s++)                        /* every SCSP slot keyed off */
        R16(0x25B00000u + (u32)s * 0x20) = (u16)(R16(0x25B00000u + (u32)s * 0x20) & ~0x1800u);
    R16(0x25B00000u) = (u16)(R16(0x25B00000u) | 0x1000u);   /* KYONEX: applied */
    for (s = 0; s < 0x400 / 2; s++)                 /* the slots cleared (their direct and effect sends too) */
        R16(0x25B00000u + (u32)s * 2) = 0;
    for (s = 0; s < 0x400 / 2; s++)                 /* and the game's DSP program (reverb) */
        R16(0x25B00800u + (u32)s * 2) = 0;
    os_return();                                    /* straight back to the OS, if it left the way */
    R16(0x25B00400u) = (u16)(R16(0x25B00400u) & ~0x000Fu);  /* and the volume off (the reset follows) */
    smpc_cmd(0x0D);                                 /* SYSRES: the SAROO starts the OS again */
    for (;;)
        ;
}

enum { A_RUN, A_STEP };

static int ui(frame_t *f)
{
    u32 prev = pad_read(), held = 0;
    int age = 0;

    msg[0] = 0;
    editing = 0;
    quit_armed = 0;
    for (;;)
    {
        u32 k, down;

        draw(f);
        wait_vblank();
        k = pad_read();
        down = k & ~prev;
        if (k & (K_UP | K_DOWN | K_LEFT | K_RIGHT))
        {
            if ((k & held) == 0 || held != (k & (K_UP | K_DOWN | K_LEFT | K_RIGHT)))
            {
                held = k & (K_UP | K_DOWN | K_LEFT | K_RIGHT);
                age = 0;
            }
            else if (++age > 18 && (age & 3) == 0)
                down |= held;                       /* held: repeats */
        }
        else
            held = 0;
        prev = k;
        if (!down)
            continue;
        if (quit_armed)
        {
            if (down & K_START)
                quit_to_desktop();
            quit_armed = 0;
            msg[0] = 0;
            continue;
        }
        if (editing)
        {
            u32 sh = (u32)(7 - edig) * 4, dg = (eval >> sh) & 15;

            if (down & K_UP)
                eval = (eval & ~(15u << sh)) | (((dg + 1) & 15) << sh);
            if (down & K_DOWN)
                eval = (eval & ~(15u << sh)) | (((dg + 15) & 15) << sh);
            if ((down & K_LEFT) && edig > 0)
                edig--;
            if ((down & K_RIGHT) && edig < 7)
                edig++;
            if (down & K_A)
            {
                if (view)
                    mtop = eval & ~7u;
                else
                    dtop = eval & ~1u;
                cur = 0;
                editing = 0;
            }
            if (down & K_B)
                editing = 0;
            continue;
        }
        msg[0] = 0;
        if (down & K_A)
            return A_RUN;
        if (down & K_B)
            return A_STEP;
        if (down & K_UP)
            move(-1);
        if (down & K_DOWN)
            move(1);
        if (down & K_LEFT)
            move(-VIEW_N);
        if (down & K_RIGHT)
            move(VIEW_N);
        if (down & (K_L | K_R))
        {
            view = (view + ((down & K_R) ? 1 : 3)) % 4;
            cur = 0;
        }
        if (down & ~(u32)K_C)
            st_carm = 0;
        if (view == 3 && (down & K_C) && st_fifo() && st_carm != cur + 1)
        {                                           /* the game's CD data waiting: the file calls drop it */
            char *p = s_cpy(msg, "CD FIFO: ");

            p = s_hex(p, st_fifo(), 3);
            s_cpy(p, " WORDS. C AGAIN ENDS, SAVES");
            st_carm = cur + 1;
            down &= ~(u32)K_C;
        }
        if (view == 3 && (down & K_C))              /* save the stopped game to the slot */
        {
            const char *e;

            st_carm = 0;
            st_fifo_ok = 1;
            st_cd_end();                            /* the game's CD transfer ended: the file calls refuse it open */
            s_cpy(msg, "SAVING... (ABOUT 5 SECONDS)");
            draw(f);
            e = st_save(f, cur);
            st_fifo_ok = 0;
            st_note("SAVE S", cur, e);
            if (e)
                s_cpy(msg, e);
            else
            {
                char *p = s_cpy(msg, "SAVED TO SLOT ");

                *p++ = st_digit(cur);
                *p = 0;
            }
        }
        if (view == 3 && (down & K_Y) && st_arm != cur + 1)     /* load: Y twice (it replaces the game as it is) */
        {
            char *p = s_cpy(msg, "Y AGAIN: LOAD SLOT ");

            *p++ = st_digit(cur);
            *p = 0;
            if (st_fifo())                          /* (the game's CD data waiting: dropped) */
            {
                p = s_cpy(p, ", ENDS CD ");
                p = s_hex(p, st_fifo(), 3);
                s_cpy(p, " LOST");
            }
            st_arm = cur + 1;
            down &= ~(u32)K_Y;
        }
        else if (view == 3 && (down & K_Y))
        {
            const char *e;

            st_arm = 0;
            st_fifo_ok = 1;
            st_cd_end();
            s_cpy(msg, "LOADING... (ABOUT 2 SECONDS)");
            draw(f);
            sj_res = 0;
            e = st_load(f, cur);
            st_fifo_ok = 0;
            st_note("LOAD S", cur, e);
            if (e)
                s_cpy(msg, e);
            else
            {
                char *p = s_cpy(msg, "LOADED SLOT ");

                *p++ = st_digit(cur);
                p = s_cpy(p, " (");
                p = s_hex(p, (u32)st_vn, 2);
                s_cpy(p, " VDP2 REGS): A RUNS");
            }
            dtop = (f->pc & ~1u) - 8;               /* the code view at the loaded PC */
        }
        else if (down)
            st_arm = 0;
        if (view >= 2)
            down &= ~(u32)(K_X | K_Y | K_C);         /* nothing to go to or mark there */
        if (down & K_X)
        {
            editing = 1;
            edig = 0;
            eval = cur_addr();
        }
        if (down & K_Y)
        {
            if (view)
                mtop = f->r[15] & ~7u;
            else
                dtop = (f->pc & ~1u) - 8;
            cur = view ? 0 : 4;
        }
        if (down & K_Z)
        {
            forced = 1;
            screen_regs();
            s_cpy(msg, "PICTURE SET: 224 LINES, DISPLAY ON");
        }
        if (down & K_C)
        {
            u32 a = cur_addr();

            if (view)
            {
                if (watch_on && watch == a)
                    watch_on = 0;
                else
                {
                    watch = a;
                    watch_on = 1;
                }
                s_cpy(msg, watch_on ? "WATCHING WRITES TO THESE 8 BYTES" : "WATCH OFF");
            }
            else
            {
                int i = bp_find(a);

                if (i >= 0)
                {
                    for (; i < nbp - 1; i++)
                        bp[i] = bp[i + 1];
                    nbp--;
                    s_cpy(msg, "BREAKPOINT OFF");
                }
                else if (!patchable(a))
                    s_cpy(msg, "NOT IN RAM: NO BREAKPOINT HERE");
                else if (delayed(CODE(a - 2)))
                    s_cpy(msg, "DELAY SLOT: NO BREAKPOINT HERE");
                else if (nbp >= MAX_BP)
                    s_cpy(msg, "8 BREAKPOINTS ALREADY");
                else
                {
                    bp[nbp++] = a;
                    s_cpy(msg, "BREAKPOINT ON");
                }
            }
        }
        if (down & K_START)
        {
            quit_armed = 1;
            s_cpy(msg, "START AGAIN: RETURN TO DESKTOP");
        }
    }
}

static void snapshot(const frame_t *f)
{
    volatile snap_t *s = SNAP;
    int i;

    if (s->magic != SNAP_MAGIC)
        s->stops = 0;
    s->stops++;
    memcpy((void *)&s->f, f, sizeof(*f));
    for (i = 0; i < 19 && why[i]; i++)
        s->why[i] = why[i];
    s->why[i] = 0;
    for (i = 0; i < 31 && HDR->game[i]; i++)
        s->game[i] = HDR->game[i];
    s->game[i] = 0;
    s->lines = lines;
    s->clock = clock;
    s->vreadable = vreadable > 0;
    for (i = 0; i < 0x90; i++)
        s->vregs[i] = vregs[i];
    s->vcopy = vcopy;
    s->nrec = (u32)nrec;
    s->nrec_writes = nrec_writes;
    for (i = 0; i < 8; i++)
        s->rec_pc[i] = i < nrec_pc ? rec_pc[i] : 0;
    s->game_vbi = mon_game_vbi;
    {
        int nr, nm, ng, nl = 0;
        u16 g[16];

        for (i = 0; i < 16; i++)
            g[i] = 0;
        sreg_count(&nr, &nm, &ng, g);
        s->sreg_rec = (u32)nr;
        s->sreg_ram = (u32)nm;
        s->sreg_guess = (u32)ng;
        for (i = 0; i < 16; i++)
            s->guessed[i] = g[i];
        for (i = 0; i < 16; i++)
            s->left[i] = 0;
        for (i = 0; i < N_SREGS; i++)
            if (!sreg_on[i] && nl < 16)
                s->left[nl++] = sregs[i][0];
    }
    s->vbi_traps = vbi_traps;
    s->vbi_fulls = vbi_fulls;
    s->vbi_cut = vbi_cut;
    s->vbi_offs = vbi_offs;
    s->vbi_waited = mon_vbi[4];
    s->ist = save_ist;
    s->smpc_busy = save_sf;
    s->int_pc = f->type == 13 ? int_pc : 0;
    s->int_sr = int_sr;
    for (i = 0; i < 24; i++)
        s->int_code[i] = (f->type == 13 && readable(int_pc - 16 + (u32)i * 2) && !(int_pc & 1)) ? CODE(int_pc - 16 + (u32)i * 2) : 0;
    for (i = 0; i < 8; i++)                         /* the CPU's DMA channels (a game waiting for one: Virtua Fighter 2 after a load) */
        s->dmac[i] = R32(0xFFFFFF80u + (u32)i * 4); /* SAR0 DAR0 TCR0 CHCR0, then channel 1 at 0xFFFFFF90 */
    s->dmac[8] = R32(0xFFFFFFB0u);                  /* DMAOR (NMIF: the reset button) */
    s->dmac[9] = R32(0x25FE007Cu);                  /* SCU DSTA: its DMA and DSP DMA busy */
    s->dmac[10] = R32(0x25FE0080u);                 /* SCU PPAF: its DSP running */
    s->slave[0] = sj_res;                           /* the slave after a load (Virtua Fighter 2 froze waiting for it) */
    s->slave[1] = sj_func;
    s->slave[2] = sj_mbox;
    s->slave[3] = sj_tries;
    meas_snap(s->meas);
    for (i = 0; i < 5; i++)
        s->cap_w[i] = 0;
    for (i = 0; i < N_VREGS; i++)
        if (mon_capw[i])
            s->cap_w[i >> 5] |= 1u << (i & 31);
    for (i = 0; i < 8; i++)
    {
        s->cap_n[i] = mon_cap[i];
        s->cap_x[i] = mon_cap[8 + i];
    }
    s->cap_n[6] += mon_lp[1] + mon_lp[4];            /* 0.98: copy-loop skips cut short, or not worked out at the exit: the
                                                       capture paused (the shadow not exact) */
    for (i = 0; i < 4; i++)
        s->loop[i] = mon_lp[1 + i];
    s->slave[5] = mon_tk[2];                        /* 0.99 (slave[5-7] spare): full entries timed, their ticks, store
                                                       breakpoint hits timed */
    s->slave[6] = mon_tk[3];
    s->slave[7] = mon_tk[4];
    s->tk[0] = mon_tk[5];
    s->tk[1] = mon_tk[6];
    for (i = 0; i < 60; i++)
        s->cap_diff[i] = i < ncap_diff ? cap_diff[i] : 0;
    s->fast[0] = mon_tk[7];                         /* 1.00 */
    s->fast[1] = mon_tk[8];
    s->fast[2] = mon_tk[9];
    s->fast[3] = cap_prn;
    s->slave[4] = sj_mbox ?R32((sj_mbox & 0x07FFFFFFu) | 0x20000000u) : 0;
    for (i = 0; i < 16; i++)
        s->slave[8 + i] = R32(0x26000FC0u + (u32)i * 4);
    for (i = 0; i < 512; i++)                       /* 2 KB from 0x06000800 (the BIOS's interrupt code in RAM): BIOSINT.BIN */
        R32(0x223BF600u + (u32)i * 4) = R32(0x06000800u + (u32)i * 4);
    s->magic = SNAP_MAGIC;
}

/* ---- entry points ---- */

static void vbi_hook(u32 vbr);

/* from the firmware, before the game starts (its code is loaded) */
void mon_install(u32 vbr)
{
    u32 *p;

    R8(0xFFFFFE92u) = R8(0xFFFFFE92u) | 0x10;       /* cache purge: the debugger runs cached (0x02360000), written through 0x22360000 */
    HDR->magic = 0;                                 /* once: only the game the OS booted (not a later one from the SAROO menu) */
    for (p = mon_bss_start; p < mon_bss_end; p++)
        *p = 0;
    R32(vbr + 4 * 4) = (u32)ginst_entry;
    R32(vbr + 6 * 4) = (u32)sinst_entry;
    R32(vbr + 9 * 4) = (u32)caddr_entry;
    R32(vbr + 10 * 4) = (u32)daddr_entry;
    R32(vbr + 11 * 4) = (u32)nmi_entry;
    R32(vbr + 12 * 4) = (u32)ubr_entry;
    ubc_off();
    smpc_cmd(0x19);                                 /* RESENAB: the reset button gives an NMI */
    if (HDR->flags & FLAG_START)
    {
        u32 e = R32(0x060020F0u);                   /* the first read address (IP.BIN) */

        if (patchable(e) && !(e & 1))
        {
            start_bp = e;
            bp[nbp++] = e;
            bps_insert();
        }
    }
    vbi_hook(vbr);                                  /* from the start: games set their screen up in their first VBLANKs
                                                       (Metal Slug: PRINA, SCRCTL, never again; at level 15 their traps
                                                       came after the handler, too late) */
    auto_slot = FLAG_LOAD(HDR->flags);
    if (auto_slot > ST_SLOTS)
        auto_slot = 0;
    if (auto_slot)                                  /* a load from the desktop: vbi_entry counts the frames, then a stop (type 13) */
    {
        auto_vec = vbr + 0x100;
        mon_rec_frames = AUTO_FRAMES;
    }
    cap_was_on = MEAS;                              /* (the game's start: a capture off from it, a desktop load waiting,
                                                       is a pause, mon_cap[6]) */
    ubc_apply();
}

/* The BIOS's interrupt dispatcher in RAM (each vector's entry from
   0x06000840: mov.l r0,@-r15; bra; mov #vector,r0; then this common code):
   it pushes r1, r2, r3, the BIOS's IMS copy (0x06000348), r4-r7, PR, GBR,
   writes IMS, calls the game's handler, pops them, raises the level to 15,
   writes IMS back (from the copy it puts back) and returns with rte. The
   user break is level 15: that last write's trap is held until the rte and
   taken at the PC the interrupt came at, with nothing of the game's to
   record, the dispatcher's frame just below the game's stack pointer (the
   registers it popped). crt.S (ubr_entry) tells it by that frame and skips
   it (mon_cap[14]) when mon_cap[15] says the code here is the BIOS's,
   also under an interrupt nested in its tail (0x0600092A .. 0x0600093C,
   the nested frame over the words already popped: only the whole ones
   compared), and spoils the frame's r3 word so it is taken once. */
static const u16 disp_code[45] =
{
    0x2F16, 0xD118, 0x2F26, 0x6212, 0x2F36, 0x2F26, 0x2F46, 0xD317, 0x2F56, 0x4008, 0x033E, 0xD514, 0x6433, 0x4329,
    0x430E, 0x644F, 0x224B, 0x2122, 0x2522, 0xD313, 0x2F66, 0x063E, 0x2F76, 0x4F22, 0x460B, 0x4F13, 0x4F17, 0x4F26,
    0x67F6, 0x9011, 0x66F6, 0xD309, 0x65F6, 0xD109, 0x64F6, 0x62F6, 0x400E, 0x2322, 0x63F6, 0x2122, 0x62F6, 0x61F6,
    0x60F6, 0x002B, 0x0009                          /* 0x060008F4 .. its rte's slot at 0x0600094C */
};

static int disp_known(void)
{
    int i;

    if (!readable(0x06000840u) || !readable(0x0600095Cu) || real_code(0x06000840u) != 0x2F06 ||
        R16(0x06000954u) != 0x00F0 || R32(0x06000958u) != 0x06000348u || R32(0x0600095Cu) != 0x25FE00A0u)
        return 0;                                   /* (its literals: level 15, the IMS copy, IMS) */
    for (i = 0; i < 45; i++)
        if (real_code(0x060008F4u + (u32)i * 2) != disp_code[i])
            return 0;
    return 1;
}

/* 1.02: the debugger's exception vectors (illegal instruction, slot illegal,
   CPU and DMA address error, the reset button's NMI, user break) put back
   wherever the game wrote its own. Cotton Boomerang's start-up writes its
   crash handlers to 0x06000010/18/24/28 after mon_install: the next store
   breakpoint (BP_OP) went to the game's handler, which loops forever (the
   screen black, and the reset button's stop waits for VBLANKs that never
   came). Checked here (every full entry, mon_install) and in vbi_entry
   (crt.S, every VBLANK-IN, the same table: mon_vec_tab); a trap between the
   game's write and the next of those still goes to the game. mon_vec_fix:
   how many were put back. */
static void vec_keep(u32 vbr)
{
    const u32 *t;

    if ((vbr & 3) || !readable(vbr + 0x30))
        return;
    for (t = mon_vec_tab; *t; t += 2)
        if (R32(vbr + t[0]) != t[1])
        {
            R32(vbr + t[0]) = t[1];
            mon_vec_fix++;
        }
}

/* The game's VBLANK-IN handler (vector 0x40) run through vbi_entry (crt.S)
   at interrupt level 14, so the VDP2 register writes it makes can be trapped
   as they happen: put back in place whenever the game sets its own. (The
   BIOS's dispatcher looked at here too, at the start and each entry;
   mon_stop looks again as a stop ends, after a state load.) */
static void vbi_hook(u32 vbr)
{
    u32 v;

    vec_keep(vbr);
    mon_cap[15] = (u32)disp_known();
    if (!readable(vbr + 0x100) || (vbr & 3))
        return;
    v = R32(vbr + 0x100);
    /* Installed through the BIOS (SYS_SETSINT): the vector is the BIOS's
       dispatcher in RAM, which sets SR from a table at 0x06000980 (vector x 4:
       SR in the top half, SCU mask bits ORed in below) before it calls the
       game. VBLANK-IN is 00F0FFFF there: level 15, every SCU interrupt
       masked. 00E0FFFF is level 14 with still every SCU interrupt masked. */
    if ((v == 0x06000840u || (v == (u32)vbi_entry && mon_game_vbi == 0x06000840u)) &&
        CODE(0x06000840u) == 0x2F06 && CODE(0x06000844u) == 0xE040 &&
        CODE(0x060008F4u) == 0x2F16 && R32(0x06000960u) == 0x06000980u)
                                                    /* (hooked already: set back to 15 since, put right again; until
                                                       then its traps counted as held, crt.S) */
    {
        u32 e = R32(0x06000A80u);

        if ((e >> 16) == 0x00F0)
            R32(0x06000A80u) = (e & 0xFFFFu) | 0x00E00000u;
    }
    if (v == (u32)vbi_entry || !v || (v & 1) || !readable(v))
        return;
    mon_game_vbi = v;
    R32(vbr + 0x100) = (u32)vbi_entry;
}

/* ---- the reset button while the debugger runs ---- */

extern const u16 mon_exit_pop[], mon_exit_last[];   /* crt.S: the way out once mon_busy is cleared, up to its rte */
extern const u16 mon_vbi_pop[];                     /* crt.S: vbi_entry's (and vbi_exit's) end from its mon_nmi test on
                                                       (mon_nmi already read): tst, bf, then the pops and rte as
                                                       mon_exit_last's */
extern const u16 mon_mf_tail[], mon_mf_rte[];       /* crt.S: meas_fast's end from its mon_nmi test (the value already
                                                       loaded) up to its rte */

static int in_debugger(u32 a)                       /* the debugger's own code and data (crt.S's test: cached or not) */
{
    a &= 0x1FFFFFFFu;
    return a >= 0x02360000u && a < ((u32)mon_bss_end & 0x1FFFFFFFu);
}

/* The reset button's NMI sets DMAOR's NMIF, which halts the CPU's DMA: a
   transfer under way stopped where it was, and a game that waits for it
   (Virtua Fighter 2, in its VBLANK handler and its main loop) hung in the
   frames run after the button, and stopped there every time. NMIF cleared
   (read as 1, then 0): the transfer goes on. */
static void nmif_clear(void)
{
    u32 d = R32(0xFFFFFFB0u);

    if (d & 2u)
        R32(0xFFFFFFB0u) = d & ~2u;
}

static void nmi_drop(void)                          /* the reset button pressed on a stop's screen: not another stop */
{
    nmif_clear();
    mon_nmi = 0;
}

/* The reset button came on the way out (crt.S, _mon_exit_pop up to its
   rte), mon_busy already cleared, or in vbi_entry's end from its mon_nmi
   test on (mon_nmi already read; its tst and bf, then the pops as
   _mon_exit_last's, the stack the same): that way out finished on f first
   (the game's r1, r0, PC and SR from its stack), so it's taken at the
   game's PC. */
static void exit_unwind(frame_t *f)
{
    u32 p = f->pc & 0x1FFFFFFFu, pop = (u32)mon_exit_pop & 0x1FFFFFFFu, last = (u32)mon_exit_last & 0x1FFFFFFFu;
    u32 vpop = (u32)mon_vbi_pop & 0x1FFFFFFFu, sp = f->r[15];

    if (p >= vpop && p <= vpop + 8)
        p = last + (p < vpop + 4 ? 0u : p - vpop - 4);
    if (p < pop || p > last + 4)
        return;
    if (p <= last)                                  /* the stack: r1, r0, PC, SR */
    {
        f->r[1] = R32(sp);
        sp += 4;
    }
    if (p <= last + 2)                              /* r0, PC, SR (r1 popped) */
    {
        f->r[0] = R32(sp);
        sp += 4;
    }
    f->pc = R32(sp);                                /* PC, SR: the rte's */
    f->sr = R32(sp + 4);
    f->r[15] = sp + 8;
}

/* The reset button came in meas_fast's last instructions (crt.S,
   _mon_mf_tail up to its rte), from its mon_nmi test on (the value already
   loaded): that end finished on f first (r1-r14 from R[] in mon_mfr, r0
   from its push, then the rte's PC and SR), so it's taken at the game's
   PC. */
static void mf_unwind(frame_t *f)
{
    u32 p = f->pc & 0x1FFFFFFFu, a = (u32)mon_mf_tail & 0x1FFFFFFFu, b = (u32)mon_mf_rte & 0x1FFFFFFFu;
    u32 sp = f->r[15];
    int k;

    if (p < a || p > b || b - a != 36)              /* (tst, bf, then mf_restore: 16 instructions) */
        return;
    if (p < b)                                      /* before the pop: the game's stack the pushed r0, PC, SR (r1-r14
                                                       loaded from R[] or still to be: the same values) */
    {
        for (k = 1; k <= 14; k++)
            f->r[k] = mon_mfr[k];
        f->r[0] = R32(sp);
        sp += 4;
    }
    f->pc = R32(sp);
    f->sr = R32(sp + 4);
    f->r[15] = sp + 8;
}

/* A capture trap came inside this entry (crt.S: mon_self, the stack
   pointer where it came, after the exception's PC and SR and maybe r0 and
   r1: in this entry's first instructions, not in one nested in it from a
   game interrupt, which leaves it): 1, its store recorded from the
   registers here. (A game interrupt taken in those first instructions,
   whose handler's last store traps after its rte, back in them, comes with
   the same stack pointer: taken as this entry's, a gap.) With the watch on
   (the capture off: crt.S doesn't count it in mon_cap[9], nor an older note
   it writes over) it was the watch's break, a write the game made just
   before this exception, its flag cleared in crt.S: *brcr gets it back (a
   watch stop), 0; but not on the 16 bytes below the game's stack pointer,
   where this entry wrote (PC, SR, r0, r1: own_push). With neither the
   capture nor the watch (a desktop load's vector watch, a step in ROM): 0,
   nothing, unless the reset button's frames trap the VDP2 registers. */
static int own_push(u32 s)                          /* the watch on the 16 bytes below the game's stack pointer s, where an
                                                       entry writes before it can turn the watch off */
{
    u32 w = watch & ~7u;

    return w < s && w + 8 > s - 16;
}

static int self_take(const frame_t *f, u16 *brcr)
{
    u32 s = f->r[15];

    if (!mon_self || mon_self + 8 > s || mon_self + 16 < s)
        return 0;
    mon_self = 0;
    if (watch_on)
    {
        if (!own_push(s))
            *brcr |= 0x0080;
        return 0;
    }
    return mon_mf[0] || rec_on || rec_bg;           /* channel B on the VDP2 registers: the capture, or with it off the
                                                       reset button's frames (a step in ROM pending): its store recorded
                                                       below; else a desktop load's vector watch, a ROM step's break:
                                                       nothing, not counted */
}

/* the watch on the 16 bytes below the game's stack pointer: its flag at an
   entry came from the entry's own writes there (the exception's PC and SR,
   crt.S's r0 and r1, before it turns the watch off: own_push; with the
   game's interrupts masked the trap was held, so no self trap took it):
   cleared, the stop what the entry was (a breakpoint, a step) and not a
   WATCH stop; not at the watch's own break (a user break with no step's
   flag: the game's write). A game write there, below its own stack
   pointer, is lost. */
static u16 step_own(const frame_t *f, u16 brcr)
{
    if (watch_on && own_push(f->r[15]) && (f->type != 12 || (ubc_step && (brcr & 0x8000))))
        brcr &= (u16)~0x0080u;
    return brcr;
}

/* an entry not a capture trap's with a capture trap's match flag set: it
   was held (the game's interrupts masked before), and ubc_off's clear may
   drop it: counted (a trap that came in the entry's first instructions had
   its flags cleared there, crt.S: one still set is another trap) */
static void held_count(const frame_t *f, u16 brcr)
{
    if (f->type != 12 && meas_on() && (brcr & 0x8080))
        mon_cap[11]++;
}

/* the store a trap that came inside this entry (self) came from: a step's
   (was_tmp; its instruction no store, an ldc or rte letting a held one in,
   from anywhere: counted), else worked out at the PC */
static void stop_record(const frame_t *f, int was_tmp, int self)
{
    if (was_tmp)
    {
        if (!step_record(f) && self)
            mon_cap[3]++;
    }
    else if (self)
        self_record(f, f->pc, 0);
}

static void self_drop(u32 cap_on)                   /* stopping: a trap inside an entry this stop came in (nested in its
                                                       first instructions), never recorded: counted (as crt.S, only
                                                       with the capture on: else a note is no capture trap) */
{
    if (mon_self && cap_on)
        mon_cap[3]++;
    mon_self = 0;
}

/* the game reached the store breakpoint i at f->pc: a store just before it
   whose trap came in this entry recorded first (self: its sbp_put may move
   this one in the table, or put it out: then the game runs its store
   itself), then this one */
static void sbp_take(frame_t *f, int i, int self)
{
    if (self)
    {
        self_record(f, f->pc, 1);
        i = sbp_find(f->pc);
    }
    if (i >= 0)
        sbp_hit(f, i);
}

/* one exception (mon_main) */
static void mon_stop(frame_t *f)
{
    u16 brcr = BRCR;
    u32 cap_on = mon_mf[0];                         /* the capture as crt.S saw it (ubc_off clears it) */
    int was_tmp, was_bp, self, wh, i;

    if (f->type == 11)                              /* the reset button */
    {
        exit_unwind(f);
        mf_unwind(f);
        if (in_debugger(f->pc))
        {                                           /* in the debugger's own code (meas_fast, an entry before it set
                                                       mon_busy): taken once that's done (mon_nmi: meas_fast's end,
                                                       the way out, mon_main) */
            mon_nmi = 11;
            return;
        }
        mon_nmi = 0;
    }
    if (f->type == 13 && in_debugger(f->pc))
    {                                               /* the reset button's frames ended in one of the debugger's entries
                                                       (VBLANK-IN before it raised the interrupt level): the game's
                                                       VBLANK handler, the entry on after it, the stop at the next */
        vbi_into(f);
        mon_rec_frames = 1;
        return;
    }
    self = self_take(f, &brcr);                     /* a capture trap came inside this entry: its store recorded below */
    held_count(f, brcr);
    brcr = step_own(f, brcr);
    wh = watch_on && (brcr & 0x0080);               /* the watch's address written */
    ubc_off();
    vbi_hook(f->vbr);
    if (f->type == 12 && dl_cd && !rec_on && !watch_on && !(ubc_step && (brcr & 0x8000)))
    {                                               /* after a desktop load: a CD block write (or one right after
                                                       another, no flag), a command kept (cd_rec) */
        dl_cdn++;
        dl_cdlast = f->pc;
        cd_rec(f);
        ubc_apply();
        return;
    }
    if (f->type == 13 && auto_slot && !rec_on && auto_wait < AUTO_WAIT && !cd_quiet())
    {                                               /* a load from the desktop: the CD drive still busy, the next VBLANK */
        auto_wait++;
        vbi_into(f);
        mon_rec_frames = 1;
        ubc_apply();
        return;
    }
    if (dl_on && f->type != 12 && !(f->type == 4 && own_trap(f->pc)))  /* after a load from the desktop: a note in
                                                       saroo.log (not for this debugger's own breakpoints) */
    {
        static const char *const ex[12] = { 0, 0, 0, 0, "ILLEGAL INSTRUCTION", 0, "SLOT ILLEGAL INSTRUCTION", 0, 0,
                                            "ADDRESS ERROR", "DMA ADDRESS ERROR", "RESET BUTTON" };

        dl_note(f, f->type == 13 ? (rec_on ? "STOPPING AFTER THE RESET BUTTON'S FRAMES" : "RUNNING, VBLANK CAME")
                                 : (f->type < 12 && ex[f->type]) ? ex[f->type] : "EXCEPTION");
        if (f->type == 13 && !rec_on && dl_beat)    /* only a note: on, into the game's VBLANK handler (as type 13 below) */
        {
            vbi_into(f);
            mon_rec_frames = dl_beat < 3 ? dl_wait[dl_beat] : 0;
            if (++dl_beat > 3)
                dl_beat = 0;
            ubc_apply();
            return;
        }
    }
    if (f->type == 12 && auto_slot && !watch_on && !rec_on && !ubc_step && (brcr & 0x0080))
    {                                               /* the game set its VBLANK vector: hooked again above, on */
        ubc_apply();
        return;
    }
    if (f->type == 12 && meas_on())
    {                                               /* (a capture trap meas_fast didn't take: learnt, on) */
        cap_learn(f, mon_trap_flags);
        ubc_apply();
        return;
    }
    if (f->type == 12 && !(brcr & 0x8080) && !watch_on && !ubc_step)
    {                                               /* no match flag: a write right after another, whose trap was taken
                                                       (0.94 stopped there as USER BREAK, as in the frames after the
                                                       reset button with the capture off), on */
        ubc_apply();
        return;
    }
    if (f->type == 11 && auto_slot)                 /* the reset button before the load from the desktop: no load */
        auto_slot = 0;
    if (f->type == 4 && (i = sbp_find(f->pc)) >= 0) /* a store breakpoint: recorded, done, and on */
    {
        sbp_take(f, i, self);
        ubc_apply();
        return;
    }
    if (f->type == 11 && !rec_on && mon_game_vbi && (f->vbr & 3) == 0 && readable(f->vbr + 0x100) &&
        R32(f->vbr + 0x100) == (u32)vbi_entry)
    {
        rec_start();                                /* the reset button: the VDP2 writes recorded for a few frames, then the stop */
        ubc_apply();
        return;
    }
    if (f->type == 13)                              /* those frames are over (vbi_entry, at the next VBLANK-IN) */
    {
        u32 sp = f->r[15] - 8;                      /* stopped at the start of the game's VBLANK handler, as vbi_entry would have gone on */

        int_pc = f->pc;
        int_sr = f->sr;
        R32(sp) = f->pc;
        R32(sp + 4) = f->sr;
        f->r[15] = sp;
        f->pc = mon_game_vbi;
        f->sr = (f->sr & 0x0Fu) | 0xE0u;
    }
    if (f->type == 12 && (brcr & 0x0080) && !watch_on && (rec_on || rec_bg))    /* the game wrote a VDP2 register: noted, and on */
    {
        int found;

        rec_record = !rec_on && !trap_late(f->pc, f->pr);   /* (background: the replay records) */
        found = rec_trap(f);
        rec_record = 0;
        if (rec_on)
            sbp_plant(f);                           /* after the reset button the store breakpoints take it: exact, and where from */
        for (i = 0; i < nrec_pc && rec_pc[i] != (f->pc | (u32)found); i++)
            ;
        if (i == nrec_pc && nrec_pc < 8)
            rec_pc[nrec_pc++] = f->pc | (u32)found;     /* (bit 0: a store was found for it) */
        nrec_writes++;
        if (!(ubc_step && (brcr & 0x8000)))
        {
            int off = !rec_on && vbi_count(1);

            ubc_apply();
            if (off && mon_bg_on)
                BBRB = 0;                           /* the rest of this VBLANK handler */
            return;
        }
    }
    if (f->type == 4 && CODE(f->pc) != BP_OP && f->pc >= 2 && patchable(f->pc - 2) && CODE(f->pc - 2) == BP_OP)
        f->pc -= 2;                                 /* (if the CPU saved the address after it) */
    was_tmp = tmps_remove(f->pc);
    was_bp = bps_in && bp_find(f->pc) >= 0;
    bps_remove();
    sbps_remove();                                  /* (the capture's store breakpoints: not in the game's code at a stop,
                                                       nor in a state; planted again at their next trap) */
    if (f->type == 12 && ubc_step && (brcr & 0x8000))
        was_tmp = 1;
    ubc_step = 0;
    stop_record(f, was_tmp, self);                  /* a store the step ran (its trap, if any, came in its entry) */
    if (mode == M_PASS && was_tmp && !wh)           /* past the breakpoint: on, without stopping (not past a
                                                       watch's write) */
    {
        mode = M_NONE;
        bps_insert();
        ubc_apply();
        return;
    }
    rec_end();                                      /* stopping: no more recording, the store breakpoints out */
    self_drop(cap_on);
    if (f->type == 13 && auto_slot)
        why = "LOAD FROM THE DESKTOP";
    else if (f->type == 11 || f->type == 13)
        why = "RESET BUTTON";
    else if (wh && (was_tmp || was_bp))             /* (its write just before the step's or the breakpoint's stop) */
        why = "WATCH: WRITE";
    else if (f->type == 4 && was_tmp)
        why = "STEP";
    else if (f->type == 4 && f->pc == start_bp)
        why = "GAME START";
    else if (f->type == 4 && was_bp)
        why = "BREAKPOINT";
    else if (f->type == 4)
        why = "ILLEGAL INSTRUCTION";
    else if (f->type == 6)
        why = "ILLEGAL IN DELAY SLOT";
    else if (f->type == 9)
        why = "ADDRESS ERROR";
    else if (f->type == 10)
        why = "DMA ADDRESS ERROR";
    else if (was_tmp)
        why = "STEP";
    else if (brcr & 0x0080)
        why = "WATCH: WRITE";
    else
        why = "USER BREAK";
    mode = M_NONE;
    if (f->pc == start_bp && start_bp)              /* the start breakpoint is used once */
    {
        i = bp_find(start_bp);
        if (i >= 0)
        {
            for (; i < nbp - 1; i++)
                bp[i] = bp[i + 1];
            nbp--;
        }
        start_bp = 0;
    }
    screen_on();
    snapshot(f);                                    /* (after screen_on: the VDP2 registers as read) */
    if (!was_tmp || f->pc < dtop || f->pc >= dtop + VIEW_N * 2)
    {
        dtop = (f->pc & ~1u) - 8;
        cur = 4;
    }
    else
        cur = (int)((f->pc - dtop) / 2);
    if (!mtop)
        mtop = f->r[15] & ~7u;
    if (f->type == 13 && auto_slot)                 /* the load from the desktop: the game is set up, the slot loaded, run on */
    {
        const char *e;
        int n = (int)auto_slot - 1;
        char *p;

        auto_slot = 0;
        view = 3;                                   /* (a failure is shown there) */
        cur = n;
        p = s_cpy(msg, "LOADING SLOT ");
        *p++ = st_digit(n);
        s_cpy(p, " FROM THE DESKTOP...");
        draw(f);
        st_fifo_ok = 1;
        st_cd_end();                                /* (the game's CD transfer: the file calls refuse it open) */
        cd_cmd(0x4804u, 0, 0xFF00u, 0);             /* Reset Selector: every partition emptied (filters kept) */
        sj_res = 0;
        e = st_load(f, n);
        st_fifo_ok = 0;
        st_note("DESKTOP LOAD S", n, e);
        if (!e)
        {
            dl_on = 1;                              /* notes in saroo.log for a while (see dl_note) */
            dl_frames = mon_frames;
            dl_notes = 0;
            dl_beat = 1;
            mon_rec_frames = dl_wait[0];
            dl_cd = !MEAS && !st_cdst_on;           /* and the game's CD commands kept (cd_rec), unless the whole
                                                       drive came back (CDST): each is a trap through the full entry,
                                                       and Metal Slug's (~20 a frame while its helicopter's sprites
                                                       came from the CD buffer) slowed it to a crawl in 0.91. Not
                                                       with the capture, which it turned off for good (CDST, 0.92
                                                       on, fixed what the trace was for) */
            CDR[0] = 0;
            dl_cdn = 0;
            dl_cdlast = 0;
            screen_off();
            bps_insert();
            mon_cap[15] = (u32)disp_known();        /* (the state may have brought other code there) */
            nmi_drop();
            ubc_apply();
            return;
        }
        s_cpy(msg, e);
        dtop = (f->pc & ~1u) - 8;
    }
    link_stop(f, why);                              /* [USB_LINK U3a] */
    if (ui(f) == A_STEP)
        step_arm(f, M_STEP);                        /* the screen stays up */
    else
    {
        screen_off();
        if (bp_find(f->pc) >= 0)
            step_arm(f, M_PASS);                    /* first past the breakpoint here */
        else
            bps_insert();
    }
    mon_cap[15] = (u32)disp_known();                /* (after a state load, a memory edit: looked at again) */
    nmi_drop();
    ubc_apply();
}

/* from crt.S, with the game's state in f (common: at interrupt level 15,
   mon_busy set, so an exception now returns at once: the reset button
   noted in mon_nmi) */
static u32 frc_now(void)                            /* the FRC (FRCH first: it latches FRCL) */
{
    u32 h = R8(0xFFFFFE12u);

    return h << 8 | R8(0xFFFFFE13u);
}

void mon_main(frame_t *f)
{
    u8 temp = R8(0xFFFFFE13u);                      /* the FRT's TEMP (an FRCL read with no FRCH read before it) */
    u32 t0 = frc_now(), dt, c;
    int k = f->type == 12 ? 1 : (f->type == 4 && sbp_find(f->pc) >= 0) ? 2 : 0;    /* 0.99: timed (mon_tk) */

    nmif_clear();
    mon_stop(f);
    while (mon_nmi && !in_debugger(f->pc))          /* the reset button came meanwhile: taken now, at the game's PC */
    {
        nmif_clear();
        f->type = 11;
        mon_stop(f);
    }
    if (k)
    {
        dt = (frc_now() - t0) & 0xFFFFu;
        c = R8(0xFFFFFE16u) & 3;                    /* TCR: in clock/8 ticks, as meas_fast */
        if (dt >= 0x1000u)
            mon_tk[6]++;
        else
        {
            mon_tk[k * 2]++;
            mon_tk[k * 2 + 1] += c == 1 ? dt << 2 : c == 2 ? dt << 4 : dt;
        }
    }
    R8(0xFFFFFE12u) = temp;                         /* back for the game, which may be between its two byte accesses
                                                       (an FRCH write only loads TEMP) */
}
