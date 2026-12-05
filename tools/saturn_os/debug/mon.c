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
                                                       in a frame, ticks, TCR, frames with traps, places not kept, on now,
                                                       then 8 counts of frames by traps (0, 1-7, 8-15 ... 256+), 32 places
                                                       (PC), their traps (block in bits 30-31), traps without a match flag, copy
                                                       loops skipped, their ends seen, the exit waited for at the stop, 2 spare;
                                                       ticks in clock/8 ticks */
    u32  cap_w[5];                                  /* the capture (step 2): VDP2 registers written since the start, a bit each */
    u32  cap_n[8];                                  /* mon_cap */
    u32  cap_diff[64];                              /* 0x80000000 | offset << 16 | the old ways' value, where the shadow
                                                       differed (0: the end) */
} snap_t;
typedef char snap_fits[sizeof(snap_t) <= 0x600 ? 1 : -1];  /* (below 0x223BF600: BIOSINT.BIN) */

#define SNAP        ((volatile snap_t *)0x223BF000u)
#define SNAP_MAGIC  0x534E4150u                     /* 'SNAP' */

frame_t         mon_frame;
volatile u32    mon_busy;
u32             mon_game_vbi;                       /* the game's VBLANK-IN handler, called by vbi_entry */
u32             mon_stack[2048];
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

static int patchable(u32 a)                         /* RAM a breakpoint can go in (never the SAROO's CS1) */
{
    u32 x = a & 0x0FFFFFFFu;

    if ((a & 0xF0000000u) != 0 && (a & 0xF0000000u) != 0x20000000u)
        return 0;
    return (x >= 0x00200000u && x < 0x00300000u) || (x >= 0x02000000u && x < 0x04000000u) ||
           (x >= 0x06000000u && x < 0x08000000u);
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

/* Full capture, step 2 (CAPTURE-DESIGN.md): the last value the game wrote
   to each VDP2 register since its start. meas_fast (crt.S) looks each trap's
   PC up in mon_capt (hashed as mon_mpc: PC >> 1 & 255) and puts a VDP2
   write in mon_capv / mon_capw itself. A PC not there goes through the full
   entry, where cap_learn finds its store (rec_search) and puts it in;
   stores it can't work out get store breakpoints, which record exactly
   (sbp_hit). A stop puts back what's in the shadow (cap_merge). */
typedef struct
{
    u32 pc;                                         /* 0: empty */
    u16 op;                                         /* the code at pc when learnt (meas_fast checks it) */
    u8  kind, base;                                 /* kind 0: not worked out (the full entry), 1 word, 2 long; base 16: GBR */
    s32 add;                                        /* the address: R[base] + add (+ R[xreg]) */
    u8  vreg, xreg;                                 /* the value's register; xreg 0xFF: none */
    u16 pad;
} cap_t;
#define CAP_N       256
cap_t       mon_capt[CAP_N];
u16         mon_capv[N_VREGS];
u8          mon_capw[N_VREGS];
u32         mon_cap[8];                             /* [0] VDP2 writes recorded by meas_fast, [1] its writes to the other
                                                       blocks (SCU, VDP1: step 3), [2] places learnt, [3] writes missed
                                                       (store breakpoints planted), [4] recorded at store breakpoints,
                                                       [5] traps sent to the full entry, [6] pauses (the break unit used
                                                       for something else), [7] registers put back from the shadow at
                                                       the last stop */
static u32  cap_diff[64];                           /* at that stop: 0x80000000 | offset << 16 | the value the old ways gave */
static int  ncap_diff, rec_any, cap_was_on;
static int  meas_on(void);

static void rec_put(u32 a, u16 v)
{
    u32 o = (a & 0x1FFu) / 2;

    if ((a & 0x1FFFFE00u) != 0x05F80000u || o >= N_VREGS)
        return;
    mon_capv[o] = v;                                /* (the capture's shadow too) */
    mon_capw[o] = 1;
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

static int replay(u32 from, u32 to, u32 base, int vreg, int xreg, s32 *delta)    /* 0: can't tell */
{
    u32 pc;

    for (pc = from; pc != to; pc += 2)
    {
        u16 o;
        s32 imm = 0;
        int e;

        if (!readable(pc) || pc - from > 64)
            return 0;
        o = CODE(pc);
        if (base < 16)
        {
            e = reg_effect(o, base, &imm);
            if (e == 1)
                return 0;
            if (e == 2)
                *delta += imm;
        }
        if (reg_effect(o, (u32)vreg, &imm) || (xreg >= 0 && reg_effect(o, (u32)xreg, &imm)))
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
   weren't changed since (other than the base moved by a known amount) */
static int rec_decode(u32 s, u16 op, u32 from, u32 to, u32 from2, u32 to2, memo_t *d)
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
    if (!replay(from, to, base, vreg, xreg, &delta) || !replay(from2, to2, base, vreg, xreg, &delta))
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

/* the decoded store with these register values (r0-r15, gbr): 1 if it
   wrote a VDP2 register. Recorded only in the background (rec_record): in
   the frames after the reset button the store breakpoints, which are
   exact, record instead. A trap held while the game masked interrupts
   lands where it unmasks them (an ldc to SR just before): not recorded
   (trap_late), as the replay can't see how far the game went meanwhile. */
static int rec_apply(const memo_t *d, const u32 *r, u32 gbr)
{
    u32 a, v;

    a = (d->base < 16 ? r[(int)d->base] : gbr) - (u32)d->delta + d->x + (d->xreg >= 0 ? r[0] : 0u);
    if ((a & 0x1FFFFE00u) != 0x05F80000u || (a & 0x1FFu) >= N_VREGS * 2u)
        return rec_any && ((a & 0x0FF00000u) == 0x05F00000u || (a & 0x0FFF0000u) == 0x05D00000u);
                                                    /* (cap_learn: a store to another watched block is learnt too) */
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

static int trap_late(u32 t)                         /* the trap came as the game unmasked interrupts (ldc Rm,SR; ldc.l @Rm+,SR) */
{
    u16 o;

    if (!readable(t - 2) || (t & 1))
        return 1;
    o = CODE(t - 2);
    return (o & 0xF0FF) == 0x400E || (o & 0xF0FF) == 0x4007;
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

            if (CODE(t) == d->op_t && (!d->s || CODE(d->s) == d->op_s))
                return d;
            d->pc = 0;                              /* the code there changed (another part of the game loaded) */
            return 0;
        }
    return 0;
}

static void memo_put(u32 t, const memo_t *d)
{
    memo_t *e = &memo[memo_next];

    memo_next = (memo_next + 1) % REC_MEMO;
    if (d)
        *e = *d;
    else
        e->s = 0;
    e->op_t = CODE(t);
    e->pc = t;
}

static int rec_try(const frame_t *f, u32 s, u32 from, u32 to, u32 from2, u32 to2)
{
    memo_t d;

    if (!readable(s) || (s & 1) || !rec_decode(s, CODE(s), from, to, from2, to2, &d) || !rec_apply(&d, f->r, f->gbr))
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
            o = CODE(b);
            if ((o & 0xFD00) == 0x8D00 || (o & 0xFD00) == 0x8900 || (o >> 12) == 0xA)
                break;                              /* bt(/s), bf(/s), bra: a branch with its target known */
        }
        if (b >= s + 12 || !readable(b + 3))
            continue;
        o = CODE(b);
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
#define MAX_SBP     32
#define SBP_TRIES   8                               /* hits without a VDP2 write: taken out */
u32         mon_rec_frames;                         /* counted down by vbi_entry (crt.S): 0 = stop */
static u32  sbp[MAX_SBP];
static u16  sbp_old[MAX_SBP];
static u8   sbp_hits[MAX_SBP], sbp_vdp[MAX_SBP];
static int  nsbp;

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

static int sbp_find(u32 a)
{
    int i;

    for (i = 0; i < nsbp; i++)
        if (sbp[i] == a)
            return i;
    return -1;
}

static u16 code_at(u32 a)                           /* the game's code, under any store breakpoint */
{
    int i = sbp_find(a);

    return i >= 0 ? sbp_old[i] : CODE(a);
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
        o = code_at(l);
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
                u16 q = code_at(p);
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

static void sbp_drop(int i)                         /* the game's instruction put back */
{
    CODE(sbp[i]) = sbp_old[i];
    nsbp--;
    sbp[i] = sbp[nsbp];
    sbp_old[i] = sbp_old[nsbp];
    sbp_hits[i] = sbp_hits[nsbp];
    sbp_vdp[i] = sbp_vdp[nsbp];
}

static void sbps_remove(void)
{
    while (nsbp)
        sbp_drop(nsbp - 1);
}

static int ends_path(u16 o)                         /* bra, braf, jmp, rts, rte: what follows (after the slot) may be data */
{
    return (o >> 12) == 0xA || (o & 0xF0FF) == 0x0023 || (o & 0xF0FF) == 0x402B || o == 0x000B || o == 0x002B;
}

static void sbp_put(u32 s)
{
    u16 o;

    if (nsbp >= MAX_SBP || !patchable(s) || !patchable(s - 2) || sbp_find(s) >= 0)
        return;
    o = CODE(s);
    if (!store_size(o) || delayed_branch(CODE(s - 2)))
        return;                                     /* (not in a delay slot: the debugger couldn't go on after it) */
    sbp[nsbp] = s;
    sbp_old[nsbp] = o;
    sbp_hits[nsbp] = 0;
    sbp_vdp[nsbp] = 0;
    nsbp++;
    CODE(s) = BP_OP;
}

/* on the stores around a trap the replay couldn't explain: only on the
   straight path into and out of it, never past a jump (literal data) */
static void sbp_plant(u32 t)
{
    u32 s;
    int k;

    for (k = 1; k <= REC_BACK && readable(t - (u32)k * 2 - 2); k++)
    {
        s = t - (u32)k * 2;
        if (ends_path(CODE(s)) || ends_path(CODE(s - 2)))
            break;
        sbp_put(s);
    }
    for (s = t; s < t + REC_AHEAD * 2 + 8 && readable(s); s += 2)
    {
        if (ends_path(CODE(s)))
            break;
        sbp_put(s);
    }
}

/* the game reached a store breakpoint: the store recorded (if it's to the
   VDP2 registers) and done, and the game on after it */
static void sbp_hit(frame_t *f, int i)
{
    u16 op = sbp_old[i];
    int size = store_size(op), predec = (op >> 12) == 0x2 && ((op & 15) == 5 || (op & 15) == 6);
    memo_t d;
    u32 a, v;

    if (!rec_decode(f->pc, op, f->pc, f->pc, f->pc, f->pc, &d))
    {
        sbp_drop(i);                                /* (can't happen) the game runs it itself */
        return;
    }
    a = (d.base < 16 ? f->r[(int)d.base] : f->gbr) + d.x + (d.xreg >= 0 ? f->r[0] : 0u) - (predec ? (u32)size : 0u);
    v = f->r[(int)d.vreg];
    if ((a & (u32)(size - 1)) || ((a & 0x0F000000u) == 0x04000000u && (a >> 28) <= 2))
    {
        sbp_drop(i);                                /* an address error, or the SAROO's CS1: the game runs it itself */
        return;
    }
    if ((a & 0x1FFFFE00u) == 0x05F80000u && (a & 0x1FFu) < N_VREGS * 2u)
    {
        rec_put(a, size == 4 ? (u16)(v >> 16) : (u16)v);
        if (size == 4)
            rec_put(a + 2, (u16)v);
        sbp_vdp[i] = 1;
        nrec_writes++;
        if (meas_on())
            mon_cap[4]++;
        rec_learn(f, f->pc, &d, a, size);
    }
    else if (meas_on() && ((a & 0x0FF00000u) == 0x05F00000u || (a & 0x0FFF0000u) == 0x05D00000u))
        sbp_vdp[i] = 1;                             /* (the capture: the other watched blocks' stores stay too) */
    if (size == 4)
        R32(a) = v;
    else
        R16(a) = (u16)v;
    if (predec)
        f->r[(int)d.base] -= (u32)size;
    f->pc += 2;
    if (!sbp_vdp[i] && ++sbp_hits[i] >= SBP_TRIES)
        sbp_drop(i);
}

static void cap_put(u32 t, const memo_t *d)
{
    cap_t *e = &mon_capt[(t >> 1) & (CAP_N - 1)];

    e->pc = 0;
    e->op = CODE(t);
    e->kind = d ? (u8)(d->lng ? 2 : 1) : 0;
    e->base = d ? (u8)d->base : 0;
    e->add = d ? (s32)d->x - d->delta : 0;
    e->vreg = d ? (u8)d->vreg : 0;
    e->xreg = (d && d->xreg >= 0) ? (u8)d->xreg : 0xFF;
    e->pc = t;
}

/* a capture trap meas_fast couldn't take (full entry): the store behind it
   found and learnt (and this write recorded), or store breakpoints planted
   around it (one it can't work out: a trap held while the game masked
   interrupts, a register changed since the store) */
static void cap_learn(const frame_t *f)
{
    u32 t = f->pc;
    cap_t *e = &mon_capt[(t >> 1) & (CAP_N - 1)];
    memo_t *d;

    if (!readable(t) || (t & 1))
    {
        mon_cap[3]++;
        return;
    }
    if (e->pc == t && e->op == CODE(t) && !e->kind)
    {                                               /* known as one it can't work out: its store breakpoints again */
        mon_cap[3]++;                               /* (they go at each stop) */
        sbp_plant(t);
        return;
    }
    if (!trap_late(t))
    {
        rec_any = 1;
        rec_record = 1;
        if (rec_search(f) && (d = memo_find(t)) != 0 && d->s)
        {
            rec_any = 0;
            rec_record = 0;
            mon_cap[2]++;
            cap_put(t, d);
            return;
        }
        rec_any = 0;
        rec_record = 0;
    }
    mon_cap[3]++;
    sbp_plant(t);
    cap_put(t, 0);
}

static void rec_start(void)
{
    int i;

    for (i = 0; i < REC_MEMO; i++)                  /* (searched again: the store breakpoints went at the last stop) */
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
   controller has another use (a watch, the frames after the reset button, a
   step in ROM, a load from the desktop waiting). 0.77-0.88 counted in C
   through the full entry (about 25 us a trap). */
#ifndef MEAS
#define MEAS        1                               /* 1: on (0.77-0.88 the C count; 0.93 the assembly one) */
#endif
#define MEAS_PCS    32
#define MPC_N       256
u32         mon_frames;                             /* VBLANK-INs (vbi_entry) */
u32         mon_mf[12];                             /* meas_fast (crt.S): [0] on, [1] the current frame, [2] its traps,
                                                       [3] its ticks, [4] channel B traps (VDP2, SCU), [5] channel A
                                                       (VDP1), [6] ticks, [7] traps at places not kept, [8] traps
                                                       without a match flag, [9] started, [10] the first trap's
                                                       frame, [11] timings dropped (the FRC cleared meanwhile) */
u32         mon_mpc[MPC_N * 2];                     /* meas_fast: PC, its traps (entry PC >> 1 & 255) */
static u32  ms_max, ms_max_at, ms_tmax, ms_busy;
static u32  ms_hist[8];
static u32  dl_cd;                                  /* after a desktop load: CD block accesses still to note (see dl_note) */

static int meas_on(void)
{
    return MEAS && !watch_on && !rec_on && !ubc_step && !(auto_slot && auto_vec) && !dl_cd;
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
   store to the watched registers. Channel B goes off and channel A traps
   after the loop's exit instruction, where channel B comes on again: two
   traps instead of one a word. The exit (0: not such a loop); *cls: the
   store's block. Work RAM only (the code is read). */
#define LOOP_MAX    24                              /* instructions, at most, in the loop */

static u32 __attribute__((unused)) loop_exit(const u32 *r, u32 pc, int *cls)    /* (for step 3: the copy loops rebuilt) */
{
    u32 b;

    if ((pc & 1) || (!(pc >= 0x06000000u && pc < 0x06100000u) && !(pc >= 0x26000000u && pc < 0x26100000u) &&
                     !(pc >= 0x00200000u && pc < 0x00300000u) && !(pc >= 0x20200000u && pc < 0x20300000u)))
        return 0;
    for (b = pc - 2; b < pc + 2 * LOOP_MAX; b += 2)
    {
        u16 o = CODE(b);

        if ((o & 0xF900) == 0x8900)                 /* bt, bf, bt/s, bf/s */
        {
            s32 d = (s32)(signed char)(o & 0xFF);
            u32 t = b + 4 + (u32)(d * 2), e = b + ((o & 0x0400) ? 4u : 2u), a;
            int c = -1, x;

            if (d >= 0 || t > pc || b - t > 2u * LOOP_MAX || pc >= e)
                return 0;
            for (a = t; a < e; a += 2)
            {
                u16 q = CODE(a);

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

static void meas_snap(volatile u32 *m)
{
    u32 used[MPC_N / 32];
    int i, k;

    m[0] = mon_frames;
    m[1] = mon_mf[10];
    m[2] = 0;                                       /* (the fast path doesn't tell VDP2 from the SCU: */
    m[3] = 0;                                       /* both are channel B, counted as not known) */
    m[4] = mon_mf[5];
    m[5] = mon_mf[4];
    m[6] = ms_max;
    m[7] = ms_max_at;
    m[8] = ms_tmax;
    m[9] = mon_mf[6];
    m[10] = R8(0xFFFFFE16u);                        /* TCR: the FRT's clock */
    m[11] = ms_busy;
    m[12] = mon_mf[7];
    m[13] = (u32)meas_on() | (mon_mf[9] ? 2u : 0u) | 4u;    /* 4: counted by meas_fast (0.93) */
    for (i = 0; i < 8; i++)
        m[14 + i] = ms_hist[i];
    for (i = 0; i < MPC_N / 32; i++)
        used[i] = 0;
    for (i = 0; i < MEAS_PCS; i++)                  /* the 32 busiest places */
    {
        int best = -1;

        for (k = 0; k < MPC_N; k++)
            if (mon_mpc[k * 2] && !(used[k >> 5] & (1u << (k & 31))) &&
                (best < 0 || mon_mpc[k * 2 + 1] > mon_mpc[best * 2 + 1]))
                best = k;
        m[22 + i] = 0;
        m[54 + i] = 0;
        if (best < 0)
            continue;
        used[best >> 5] |= 1u << (best & 31);
        m[22 + i] = mon_mpc[best * 2];
        m[54 + i] = (mon_mpc[best * 2 + 1] & 0x3FFFFFFFu) | (mon_mpc[best * 2] >= 0x80000000u ? 0u : 3u << 30);
    }
    m[86] = mon_mf[8];
    m[87] = 0;
    m[88] = 0;
    m[89] = 0;
    m[90] = mon_mf[11];
    m[91] = mon_mf[2];                              /* traps in the frame of the stop, so far */
}

/* From ubr_entry (crt.S), before anything else: a trap for a VDP2 register
   write at a PC seen before is handled here, on the game's stack, without
   the debugger's full entry. r: the game's r0-r15, then GBR. 0: take the
   full entry (anything else, a new PC, every 64th trap). */
int mon_rec_fast(const u32 *r, u32 pc)
{
    memo_t *d;
    u16 brcr = R16(0xFFFFFF78u);                    /* BRCR */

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
    rec_record = !rec_on && !trap_late(pc);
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

static int reg_known(u32 k)                         /* the game's value of VDP2 register k (word index) is known */
{
    return k == 0 || k == 7 || vreadable > 0 || (rec_have[k >> 5] & (1u << (k & 31))) || src_of[k];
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
        if (src_of[k] && !(rec_win[k >> 5] & (1u << (k & 31))))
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
   button, the game's RAM, its copy, a guess); where they differ, the old
   value is kept for DEBUG.LOG. Marked recorded, so the screen puts them back. */
static void cap_merge(void)
{
    int i;

    ncap_diff = 0;
    mon_cap[7] = 0;
    for (i = 0; i < N_VREGS; i++)
        if (mon_capw[i] && (i < 2 || i > 5))
        {
            if (vregs[i] != mon_capv[i] && ncap_diff < 64)
                cap_diff[ncap_diff++] = 0x80000000u | (u32)i * 2u << 16 | vregs[i];
            vregs[i] = mon_capv[i];
            rec[i] = mon_capv[i];
            if (!(rec_have[i >> 5] & (1u << (i & 31))))
            {
                rec_have[i >> 5] |= 1u << (i & 31);
                nrec++;
            }
            rec_win[i >> 5] |= 1u << (i & 31);
            mon_cap[7]++;
        }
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
        cap_merge();                                /* the capture's shadow over all of that */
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
    x0 = clock ? 3 : 1;                             /* the 38 columns in the middle of 40 (320 dots) or 44 (352) */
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
    if (vreadable > 0 || vcopy || nrec || nsrc())   /* the game's own values back, only where the screen wrote; the mode last */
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
        if (!rec_decode(s, CODE(s), s + 2, f->pc, f->pc, f->pc, &d))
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

/* Written even with CD data waiting in the FIFO (0.82's notes stopped
   after the game's first CD read, the reset button's too: the SAROO refuses
   a file call with a transfer open). The transfer is ended first, as the
   game's own End Data Transfer would, and the note says so. */
static void dl_note(const frame_t *f, const char *what)
{
    static char line[320];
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

/* ---- breakpoints, steps, the watchpoint ---- */

#define MAX_BP      8

static u32  bp[MAX_BP], start_bp;
static u16  bp_old[MAX_BP];
static int  nbp, bps_in;
static u32  tmp[2];
static u16  tmp_old[2];
static int  ntmp;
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

static void ubc_apply(void)
{
    u16 brcr = 0x1000;

    if (ubc_step)                                   /* channel A: after the instruction at ubc_step_pc */
    {
        BARA = ubc_step_pc;
        BAMRA = 0;
        BBRA = 0x0054;                              /* CPU, instruction fetch, read */
        brcr |= 0x0400;
    }
    else if (meas_on())                             /* or: the trap count, any CPU write to VDP1's registers */
    {
        BARA = 0x25D00000u;
        BAMRA = 0x2000001Fu;
        BBRA = 0x0068;
    }
    else
        BBRA = 0;
    if (meas_on())                                  /* channel B: the trap count, VDP2's and the SCU's registers */
    {
        BARB = 0x25F80000u;
        BAMRB = 0x200601FFu;                        /* 0x25F8, 0x25FA, 0x25FC, 0x25FE (and 0x05..), the first 0x200 bytes */
        BBRB = 0x0068;
    }
    else if (watch_on)                              /* channel B: a CPU write in the 8 bytes at watch */
    {
        BARB = watch;
        BAMRB = 7;
        BBRB = 0x0068;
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
    if (MEAS && cap_was_on && !meas_on() && !rec_on)
        mon_cap[6]++;                               /* the capture paused (a watch, a step in ROM): writes may be missed */
    cap_was_on = meas_on() || rec_on;
    BRCR = brcr;
}

static void ubc_off(void)
{
    mon_mf[0] = 0;
    mon_bg_on = 0;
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
        CODE(bp[i]) = bp_old[i];
    bps_in = 0;
}

static int tmps_remove(u32 pc)                      /* 1 if the game stopped on one of them */
{
    int i, hit = 0;

    for (i = ntmp - 1; i >= 0; i--)
    {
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
        else if (nrec_writes || nsrc())             /* the screen's registers: recorded, from the game's RAM, guessed */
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
        s->cap_n[i] = mon_cap[i];
    for (i = 0; i < 64; i++)
        s->cap_diff[i] = i < ncap_diff ? cap_diff[i] : 0;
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
    ubc_apply();
}

/* The game's VBLANK-IN handler (vector 0x40) run through vbi_entry (crt.S)
   at interrupt level 14, so the VDP2 register writes it makes can be trapped
   as they happen: put back in place whenever the game sets its own. */
static void vbi_hook(u32 vbr)
{
    u32 v;

    if (!readable(vbr + 0x100) || (vbr & 3))
        return;
    v = R32(vbr + 0x100);
    /* Installed through the BIOS (SYS_SETSINT): the vector is the BIOS's
       dispatcher in RAM, which sets SR from a table at 0x06000980 (vector x 4:
       SR in the top half, SCU mask bits ORed in below) before it calls the
       game. VBLANK-IN is 00F0FFFF there: level 15, every SCU interrupt
       masked. 00E0FFFF is level 14 with still every SCU interrupt masked. */
    if (v == 0x06000840u && CODE(0x06000840u) == 0x2F06 && CODE(0x06000844u) == 0xE040 &&
        CODE(0x060008F4u) == 0x2F16 && R32(0x06000960u) == 0x06000980u)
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

/* from crt.S, with the game's state in f */
void mon_main(frame_t *f)
{
    u16 brcr = BRCR;
    int was_tmp, was_bp;

    mon_busy = 1;
    {
        /* The reset button's NMI sets DMAOR's NMIF, which halts the CPU's
           DMA: a transfer under way stopped where it was, and a game that
           waits for it (Virtua Fighter 2, in its VBLANK handler and its main
           loop) hung in the frames run after the button, and stopped there
           every time. NMIF cleared (read as 1, then 0): the transfer goes on. */
        u32 d = R32(0xFFFFFFB0u);

        if (d & 2u)
            R32(0xFFFFFFB0u) = d & ~2u;
    }
    ubc_off();
    vbi_hook(f->vbr);
    if (f->type == 12 && dl_cd && !rec_on && !watch_on && !(ubc_step && (brcr & 0x8000)))
    {                                               /* after a desktop load: a CD block write (or one right after
                                                       another, no flag), a command kept (cd_rec) */
        dl_cdn++;
        dl_cdlast = f->pc;
        cd_rec(f);
        ubc_apply();
        mon_busy = 0;
        return;
    }
    if (f->type == 13 && auto_slot && !rec_on && auto_wait < AUTO_WAIT && !cd_quiet())
    {                                               /* a load from the desktop: the CD drive still busy, the next VBLANK */
        auto_wait++;
        vbi_into(f);
        mon_rec_frames = 1;
        ubc_apply();
        mon_busy = 0;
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
            mon_busy = 0;
            return;
        }
    }
    if (f->type == 12 && auto_slot && !watch_on && !rec_on && !ubc_step && (brcr & 0x0080))
    {                                               /* the game set its VBLANK vector: hooked again above, on */
        ubc_apply();
        mon_busy = 0;
        return;
    }
    if (f->type == 12 && meas_on())
    {                                               /* (a capture trap meas_fast didn't take: learnt, on) */
        cap_learn(f);
        ubc_apply();
        mon_busy = 0;
        return;
    }
    if (f->type == 11 && auto_slot)                 /* the reset button before the load from the desktop: no load */
        auto_slot = 0;
    if (f->type == 4 && (rec_on || meas_on()))      /* a store breakpoint: recorded, done, and on */
    {
        int i = sbp_find(f->pc);

        if (i >= 0)
        {
            sbp_hit(f, i);
            ubc_apply();
            mon_busy = 0;
            return;
        }
    }
    if (f->type == 11 && !rec_on && mon_game_vbi && (f->vbr & 3) == 0 && readable(f->vbr + 0x100) &&
        R32(f->vbr + 0x100) == (u32)vbi_entry)
    {
        rec_start();                                /* the reset button: the VDP2 writes recorded for a few frames, then the stop */
        ubc_apply();
        mon_busy = 0;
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
        int found, i;

        rec_record = !rec_on && !trap_late(f->pc);  /* (background: the replay records) */
        found = rec_trap(f);
        rec_record = 0;
        if (rec_on)
            sbp_plant(f->pc);                       /* after the reset button the store breakpoints take it: exact, and where from */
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
            mon_busy = 0;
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
    if (mode == M_PASS && was_tmp)                  /* past the breakpoint: on, without stopping */
    {
        mode = M_NONE;
        bps_insert();
        ubc_apply();
        mon_busy = 0;
        return;
    }
    rec_end();                                      /* stopping: no more recording, the store breakpoints out */
    if (f->type == 13 && auto_slot)
        why = "LOAD FROM THE DESKTOP";
    else if (f->type == 11 || f->type == 13)
        why = "RESET BUTTON";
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
        int i = bp_find(start_bp);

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
            dl_cd = !st_cdst_on;                    /* and the game's CD commands kept (cd_rec), unless the whole
                                                       drive came back (CDST): each is a trap through the full entry,
                                                       and Metal Slug's (~20 a frame while its helicopter's sprites
                                                       came from the CD buffer) slowed it to a crawl in 0.91 */
            CDR[0] = 0;
            dl_cdn = 0;
            dl_cdlast = 0;
            screen_off();
            bps_insert();
            ubc_apply();
            mon_busy = 0;
            return;
        }
        s_cpy(msg, e);
        dtop = (f->pc & ~1u) - 8;
    }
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
    ubc_apply();
    mon_busy = 0;
}
