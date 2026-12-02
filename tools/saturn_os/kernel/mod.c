/*
 * Saturn OS: tracker music player (public domain).
 *
 * Plays ProTracker MOD (31 samples, 4-32 channels: M.K., xCHN, xxCH ...)
 * and Scream Tracker 3 S3M files from the hard disk on the SCSP, driven from
 * the SH-2 (the 68000 is off). The samples are copied into sound RAM once;
 * each tracker channel is one SCSP slot that plays its sample in hardware,
 * so no mixing is done by the CPU: every tick only the pitch, the volume and
 * the panning of the slots are updated. Samples longer than the SCSP's
 * 65535-sample loop limit, or more than sound RAM holds, are halved in rate
 * (and 16-bit samples made 8-bit) until they fit.
 *
 * Both formats are read into one effect model. Periods are kept in fine
 * units: 1/16 of an ST3 period (= 1/64 of a MOD period), so slides of both
 * formats are 64 units per step. Ticks come from the SAROO's microsecond
 * timer and are run once a frame (up to one frame late).
 *
 * Effects: arpeggio, portamento up/down (fine, extra fine), tone portamento,
 * vibrato (fine), tremolo, the volume slides, set volume, sample offset,
 * pattern jump/break/loop/delay, speed, tempo, global volume, panning,
 * retrigger (with volume change), note cut, note delay.
 * Not yet: tremor, glissando, finetune changes, panbrello, global volume
 * slide, Amiga filter.
 */
#include "mod.h"

#ifdef MOD_PC_TEST
#include "mod_pc.h"                                 /* PC test harness: the SCSP and the cart RAM as arrays */
#else
#include "saroo_dev.h"

#define SND_RAM     0x25A00000u
#define SLOT(n)     ((volatile unsigned short *)(0x25B00000u + (n) * 0x20u))
#define MVOL        (*(volatile unsigned short *)0x25B00400u)
#define SMPC_COM    (*(volatile unsigned char *)0x2010001Fu)
#define SMPC_SF     (*(volatile unsigned char *)0x20100063u)
#include "cmem.h"
#include "snd.h"
#define pc_keyon(c) ((void)0)
#endif
#ifdef MOD_PC_TEST
#define snd_borrow()    ((void)0)
#define snd_return()    ((void)0)
#endif

static unsigned char *mod_buf;                      /* the file, in cart RAM (cmem) while it is open */
#define MOD_BUF     mod_buf

#define SRAM_FIRST  0x01000u                        /* sound RAM for the samples */
#define SRAM_END    0x80000u

#define MAX_CH      32
#define MAX_SMP     100
#define MAX_ORD     256
#define KEY_CUT     0xFFFFu
#define K_S3M       340419984u                      /* 14317056 Hz * 2^20 / 44100 */
#define K_MOD       337341403u                      /* 14187580 Hz (PAL Amiga x 4) * 2^20 / 44100 */

enum { F_MOD, F_S3M };

enum
{
    OP_NONE, OP_ARP, OP_PSLIDE, OP_FPSLIDE, OP_TPORTA, OP_VIB, OP_TREM, OP_PAN, OP_VS, OP_JUMP, OP_SETVOL,
    OP_BREAK, OP_SPEED, OP_TEMPO, OP_LOOP, OP_RETRIG, OP_CUT, OP_DELAY, OP_PATDELAY, OP_GVOL, OP_VIBWAVE,
    OP_TREMWAVE, OP_OFFSET
};

typedef struct
{
    unsigned int    sa;                 /* sound RAM byte address; 0: no sample */
    unsigned short  lsa, lea;           /* loop start, loop end (or length) in stored frames */
    unsigned char   loop, bits16, shift, vol, finetune;
    unsigned int    c2spd;
} sample;

typedef struct
{
    unsigned short  key;                /* 0 none, KEY_CUT; S3M: note + 1 (octave * 12 + semitone); MOD: period */
    unsigned char   ins, vol, fx, param;    /* vol 255: none */
} cell;

typedef struct
{
    int     op, a, b;                   /* the effect, made format-neutral */
    int     vs, fvs;                    /* volume slide per tick, fine volume slide once */
} plan;

typedef struct
{
    int             smp, ins;           /* sample playing, last instrument number */
    unsigned int    period, target;
    int             porta_speed, vol, pan;
    int             vib_pos, vib_speed, vib_depth, vib_type, vib_shift;
    int             trem_pos, trem_speed, trem_depth, trem_type;
    int             vib_add, trem_add, arp_add;
    int             pslide, tporta, vib, trem, vslide, arp, retrig, retrig_vol, retrig_count, cut_tick, delay_tick;
    int             last, last_offset;
    cell            delayed;
    unsigned short  base0, hw_pitch, hw_pan, hw_tl;
} channel;

static sample       smp[MAX_SMP];
static channel      chs[MAX_CH];
static cell         cells[MAX_CH];
static unsigned char orders[MAX_ORD];
static int          fmt, nch, nord, nsmp, npat, is_open, playing;
static unsigned int file_size, pat_base, kconst, headroom;
static int          ord, row, tick, speed, tempo, gvol, patdelay, patdelay_set, need_advance;
static int          jump_order, break_row, loop_row, loop_count, loop_jump;
static int          init_speed, init_tempo, init_gvol, init_pan[MAX_CH];
static int          s3m_pat = -1, s3m_row;
static unsigned int s3m_ptr, s3m_end;
static unsigned int last_us, acc_us, ms_rem, played_ms;
static char         info[40], title[32];

static const unsigned char tl_table[65] =
{
    255, 96, 80, 71, 64, 59, 55, 51, 48, 45, 43, 41, 39, 37, 35, 34, 32, 31, 29, 28, 27, 26, 25, 24, 23, 22,
    21, 20, 19, 18, 18, 17, 16, 15, 15, 14, 13, 13, 12, 11, 11, 10, 10, 9, 9, 8, 8, 7, 7, 6, 6, 5, 5, 4, 4, 4,
    3, 3, 2, 2, 1, 1, 1, 0, 0
};
static const unsigned short st3_period[12] = { 1712, 1616, 1524, 1440, 1356, 1280, 1208, 1140, 1076, 1016, 960, 907 };
static const unsigned short fine_tuning[16] =       /* MOD finetune -8..7, Q12 */
    { 4340, 4308, 4277, 4247, 4216, 4186, 4156, 4126, 4096, 4067, 4037, 4008, 3979, 3951, 3922, 3894 };
static const unsigned short arp_tuning[16] =        /* 2^(-n/12), Q12 */
    { 4096, 3866, 3649, 3444, 3251, 3069, 2896, 2734, 2580, 2435, 2299, 2170, 2048, 1933, 1825, 1722 };
static const unsigned char sine_table[32] =
    { 0, 24, 49, 74, 97, 120, 141, 161, 180, 197, 212, 224, 235, 244, 250, 253,
      255, 253, 250, 244, 235, 224, 212, 197, 180, 161, 141, 120, 97, 74, 49, 24 };

static unsigned int rd16(unsigned int o) { return MOD_BUF[o] | (MOD_BUF[o + 1] << 8); }
static unsigned int rd32(unsigned int o) { return rd16(o) | (rd16(o + 2) << 16); }
static unsigned int be16(unsigned int o) { return (MOD_BUF[o] << 8) | MOD_BUF[o + 1]; }

static int clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

/* ---- the SCSP ---- */

static void sound_cpu_off(void)
{
    int i;

    for (i = 0; i < 100000 && (SMPC_SF & 1); i++)
        ;
    SMPC_SF = 1;
    SMPC_COM = 0x07;                                /* SNDOFF */
    for (i = 0; i < 100000 && (SMPC_SF & 1); i++)
        ;
}

static void all_slots_off(void)
{
    int n, w;

    for (n = 0; n < 32; n++)
        for (w = 0; w < 16; w++)
            SLOT(n)[w] = 0;
    SLOT(0)[0] = 0x1000u;                           /* KYONEX with every KYONB clear */
    for (n = 0; n < MAX_CH; n++)
        chs[n].base0 = 0;
}

/* OCT/FNS for a period (fine units); shift: the sample is stored at 1/2^shift of its rate */
static unsigned short pitch_word(unsigned int p, int shift)
{
    unsigned int r;
    int oct = shift;

    if (p < 64)
        p = 64;
    r = kconst * 8u / p;                            /* the playback ratio, Q19 */
    if (r == 0)
        r = 1;
    while (r >= (1u << 20))
    {
        r >>= 1;
        ++oct;
    }
    while (r < (1u << 19))
    {
        r <<= 1;
        --oct;
    }
    if (oct > 7)
        return (unsigned short)((7 << 11) | 1023);
    if (oct < -8)
        return (unsigned short)(8 << 11);
    return (unsigned short)(((oct & 0xF) << 11) | ((r >> 9) - 1024));
}

static unsigned short dipan(int p)                  /* 0 left .. 15 right -> DIPAN */
{
    if (p < 7)
        return (unsigned short)(0x10 | ((7 - p) * 2));
    if (p > 8)
        return (unsigned short)((p - 8) * 2);
    return 0;
}

static void key_off(int c)
{
    SLOT(c)[0] = (unsigned short)(chs[c].base0 | 0x1000u);
}

static unsigned int out_period(channel *ch)
{
    int p = (int)ch->period + ch->vib_add;

    if (p < 64)
        p = 64;
    if (ch->arp_add)
        p = (int)(((unsigned int)p >> 4) * arp_tuning[ch->arp_add] >> 8);
    return (unsigned int)p;
}

static unsigned short out_tl(channel *ch)
{
    int v = clamp(ch->vol + ch->trem_add, 0, 64) * gvol / 64, tl = tl_table[v] + (int)headroom;

    return (unsigned short)(v ? (tl > 255 ? 255 : tl) : 255);
}

/* starts sample s on channel c, offset frames in */
static void key_on(int c, int s, unsigned int offset)
{
    channel *ch = &chs[c];
    const sample *sp = &smp[s];
    volatile unsigned short *v = SLOT(c);
    unsigned int sa = sp->sa, lsa = sp->lsa, lea = sp->lea, off = offset >> sp->shift;

    if (off)
    {
        if (off >= lea)
        {
            if (!sp->loop)
            {
                key_off(c);
                ch->smp = 0;
                return;
            }
            off = lsa;
        }
        sa += off << sp->bits16;
        lea -= off;
        lsa = lsa > off ? lsa - off : 0;
    }
    key_off(c);
    ch->base0 = (unsigned short)((sp->loop ? 0x20u : 0) | (sp->bits16 ? 0 : 0x10u) | ((sa >> 16) & 0xFu));
    ch->hw_pitch = pitch_word(out_period(ch), sp->shift);
    ch->hw_tl = out_tl(ch);
    ch->hw_pan = dipan(ch->pan);
    v[0] = ch->base0;
    v[1] = (unsigned short)(sa & 0xFFFFu);
    v[2] = (unsigned short)lsa;
    v[3] = (unsigned short)lea;
    v[4] = 0x001F;                                  /* attack at once, no decay */
    v[5] = (0xF << 10) | 0x1F;                      /* no key scaling, fast release */
    v[6] = ch->hw_tl;
    v[7] = 0;
    v[8] = ch->hw_pitch;
    v[9] = 0;
    v[10] = 0;
    v[11] = (unsigned short)(0xC000u | (ch->hw_pan << 8));  /* direct out at 6/7 */
    v[0] = (unsigned short)(ch->base0 | 0x1800u);   /* KYONB + KYONEX */
    pc_keyon(c);
    ch->smp = s;
}

static void update_hw(int c)
{
    channel *ch = &chs[c];
    volatile unsigned short *v = SLOT(c);
    unsigned short w;

    if (!ch->smp)
        return;
    w = pitch_word(out_period(ch), smp[ch->smp].shift);
    if (w != ch->hw_pitch)
        v[8] = ch->hw_pitch = w;
    w = out_tl(ch);
    if (w != ch->hw_tl)
        v[6] = ch->hw_tl = w;
    w = dipan(ch->pan);
    if (w != ch->hw_pan)
    {
        ch->hw_pan = w;
        v[11] = (unsigned short)(0xC000u | (w << 8));
    }
}

/* ---- notes and effects ---- */

static unsigned int note_period(unsigned int key, const sample *s)
{
    if (fmt == F_S3M)
    {
        unsigned int n = key - 1, oct = n / 12, c2 = s->c2spd;

        if (c2 < 1000)
            c2 = 1000;
        if (c2 > 65535)
            c2 = 65535;
        if (oct > 9)
            oct = 9;
        return 8363u * 256u * st3_period[n % 12] / (c2 << oct);
    }
    return key * fine_tuning[s->finetune & 15] >> 6;   /* MOD period x 64 */
}

static int waveform(int phase, int type)
{
    int a;

    switch (type & 3)
    {
    case 0:
        a = sine_table[phase & 31];
        return (phase & 32) ? -a : a;
    case 1:
        return 255 - (((phase + 32) & 63) << 3);
    case 2:
        return (phase & 32) ? -255 : 255;
    default:
        return ((phase * 73 + 41) & 511) - 255;
    }
}

static void trigger(int c, const cell *n, int porta, unsigned int offset)
{
    channel *ch = &chs[c];

    if (n->ins && n->ins < nsmp)
    {
        ch->ins = n->ins;
        if (smp[n->ins].sa)
            ch->vol = smp[n->ins].vol;
    }
    if (n->key == KEY_CUT)
    {
        key_off(c);
        ch->smp = 0;
    }
    else if (n->key && ch->ins && smp[ch->ins].sa)
    {
        ch->target = note_period(n->key, &smp[ch->ins]);
        if (!porta || !ch->smp)
        {
            ch->period = ch->target;
            if (ch->vib_type < 4)
                ch->vib_pos = 0;
            if (ch->trem_type < 4)
                ch->trem_pos = 0;
            ch->vib_add = ch->arp_add = 0;
            key_on(c, ch->ins, offset);
        }
    }
    if (n->vol != 255)
        ch->vol = n->vol > 64 ? 64 : n->vol;
}

static void s3m_volslide(int p, plan *pl)
{
    int x = p >> 4, y = p & 15;

    if (y == 15 && x)
        pl->fvs = x;
    else if (x == 15 && y)
        pl->fvs = -y;
    else if (y == 0)
        pl->vs = x;
    else
        pl->vs = -y;
}

static plan decode_s3m(channel *ch, const cell *n)
{
    plan pl = { OP_NONE, 0, 0, 0, 0 };
    int fx = n->fx, p = n->param, x, y;

    if (fx == 4 || fx == 5 || fx == 6 || fx == 9 || fx == 10 || fx == 11 || fx == 12 || fx == 17 || fx == 18 || fx == 19)
    {
        if (p)
            ch->last = p;                           /* ST3 shares one memory between these */
        else
            p = ch->last;
    }
    x = p >> 4;
    y = p & 15;
    switch (fx)
    {
    case 1:  pl.op = OP_SPEED; pl.a = p; break;
    case 2:  pl.op = OP_JUMP; pl.a = p; break;
    case 3:  pl.op = OP_BREAK; pl.a = x * 10 + y; break;
    case 4:  s3m_volslide(p, &pl); break;
    case 5:
    case 6:
        if (p >= 0xF0)
            pl.op = OP_FPSLIDE, pl.a = y * 64;
        else if (p >= 0xE0)
            pl.op = OP_FPSLIDE, pl.a = y * 16;
        else
            pl.op = OP_PSLIDE, pl.a = p * 64;
        if (fx == 6)
            pl.a = -pl.a;                           /* F: up = shorter period */
        break;
    case 7:  pl.op = OP_TPORTA; pl.a = p * 64; break;
    case 8:  pl.op = OP_VIB; pl.a = x; pl.b = y; break;
    case 10: pl.op = OP_ARP; pl.a = p; break;
    case 11: pl.op = OP_VIB; s3m_volslide(p, &pl); break;
    case 12: pl.op = OP_TPORTA; s3m_volslide(p, &pl); break;
    case 15: pl.op = OP_OFFSET; pl.a = p; break;
    case 17: pl.op = OP_RETRIG; pl.a = x; pl.b = y; break;
    case 18: pl.op = OP_TREM; pl.a = x; pl.b = y; break;
    case 19:
        switch (x)
        {
        case 3:  pl.op = OP_VIBWAVE; pl.a = y; break;
        case 4:  pl.op = OP_TREMWAVE; pl.a = y; break;
        case 8:  pl.op = OP_PAN; pl.a = y; break;
        case 11: pl.op = OP_LOOP; pl.a = y; break;
        case 12: pl.op = OP_CUT; pl.a = y; break;
        case 13: pl.op = OP_DELAY; pl.a = y; break;
        case 14: pl.op = OP_PATDELAY; pl.a = y; break;
        }
        break;
    case 20: pl.op = OP_TEMPO; pl.a = p; break;
    case 21: pl.op = OP_VIB; pl.a = x; pl.b = y; pl.vs = 0; ch->vib_shift = 3; return pl;  /* fine vibrato */
    case 22: pl.op = OP_GVOL; pl.a = p; break;
    case 24: pl.op = OP_PAN; pl.a = p >= 0x80 ? (p == 0x80 ? 15 : 7) : p >> 3; break;
    }
    if (pl.op == OP_VIB)
        ch->vib_shift = 1;
    return pl;
}

static plan decode_mod(const cell *n)
{
    plan pl = { OP_NONE, 0, 0, 0, 0 };
    int p = n->param, x = p >> 4, y = p & 15;

    switch (n->fx)
    {
    case 0x0: if (p) { pl.op = OP_ARP; pl.a = p; } break;
    case 0x1: pl.op = OP_PSLIDE; pl.a = -p * 64; break;
    case 0x2: pl.op = OP_PSLIDE; pl.a = p * 64; break;
    case 0x3: pl.op = OP_TPORTA; pl.a = p * 64; break;
    case 0x4: pl.op = OP_VIB; pl.a = x; pl.b = y; break;
    case 0x5: pl.op = OP_TPORTA; pl.vs = x ? x : -y; break;
    case 0x6: pl.op = OP_VIB; pl.vs = x ? x : -y; break;
    case 0x7: pl.op = OP_TREM; pl.a = x; pl.b = y; break;
    case 0x8: pl.op = OP_PAN; pl.a = p >> 4; break;
    case 0x9: pl.op = OP_OFFSET; pl.a = p; break;
    case 0xA: pl.vs = x ? x : -y; break;
    case 0xB: pl.op = OP_JUMP; pl.a = p; break;
    case 0xC: pl.op = OP_SETVOL; pl.a = p; break;
    case 0xD: pl.op = OP_BREAK; pl.a = x * 10 + y; break;
    case 0xE:
        switch (x)
        {
        case 0x1: pl.op = OP_FPSLIDE; pl.a = -y * 64; break;
        case 0x2: pl.op = OP_FPSLIDE; pl.a = y * 64; break;
        case 0x4: pl.op = OP_VIBWAVE; pl.a = y; break;
        case 0x6: pl.op = OP_LOOP; pl.a = y; break;
        case 0x7: pl.op = OP_TREMWAVE; pl.a = y; break;
        case 0x8: pl.op = OP_PAN; pl.a = y; break;
        case 0x9: pl.op = OP_RETRIG; pl.a = 0; pl.b = y; break;
        case 0xA: pl.fvs = y; break;
        case 0xB: pl.fvs = -y; break;
        case 0xC: pl.op = OP_CUT; pl.a = y; break;
        case 0xD: pl.op = OP_DELAY; pl.a = y; break;
        case 0xE: pl.op = OP_PATDELAY; pl.a = y; break;
        }
        break;
    case 0xF:
        if (p >= 32)
            pl.op = OP_TEMPO, pl.a = p;
        else if (p)
            pl.op = OP_SPEED, pl.a = p;
        break;
    }
    return pl;
}

static void retrig_volume(channel *ch)
{
    int x = ch->retrig_vol, v = ch->vol;

    if (x >= 1 && x <= 5)
        v -= 1 << (x - 1);
    else if (x == 6)
        v = v * 2 / 3;
    else if (x == 7)
        v >>= 1;
    else if (x >= 9 && x <= 13)
        v += 1 << (x - 9);
    else if (x == 14)
        v = v * 3 / 2;
    else if (x == 15)
        v *= 2;
    ch->vol = clamp(v, 0, 64);
}

/* tick 0 of a row for channel c */
static void channel_row(int c)
{
    channel *ch = &chs[c];
    const cell *n = &cells[c];
    plan pl;
    unsigned int offset = 0;

    ch->pslide = ch->tporta = ch->vib = ch->trem = ch->vslide = ch->retrig = 0;
    ch->arp = ch->cut_tick = ch->delay_tick = -1;
    ch->vib_add = ch->trem_add = ch->arp_add = 0;
    pl = fmt == F_S3M ? decode_s3m(ch, n) : decode_mod(n);
    if (fmt == F_MOD && pl.op == OP_VIB)
        ch->vib_shift = 1;
    if (pl.op == OP_OFFSET)
    {
        if (pl.a)
            ch->last_offset = pl.a;
        offset = (unsigned int)ch->last_offset << 8;
    }
    if (pl.op == OP_DELAY && pl.a)
    {
        ch->delay_tick = pl.a;
        ch->delayed = *n;
    }
    else
        trigger(c, n, pl.op == OP_TPORTA, offset);

    switch (pl.op)
    {
    case OP_ARP:      ch->arp = pl.a; break;
    case OP_PSLIDE:   ch->pslide = pl.a; break;
    case OP_FPSLIDE:  ch->period = (unsigned int)clamp((int)ch->period + pl.a, 64, 0x7FFFFFF); break;
    case OP_TPORTA:   if (pl.a) ch->porta_speed = pl.a; ch->tporta = 1; break;
    case OP_VIB:
        if (pl.a)
            ch->vib_speed = pl.a;
        if (pl.b)
            ch->vib_depth = pl.b;
        ch->vib = 1;
        ch->vib_add = waveform(ch->vib_pos, ch->vib_type) * ch->vib_depth >> ch->vib_shift;
        break;
    case OP_TREM:
        if (pl.a)
            ch->trem_speed = pl.a;
        if (pl.b)
            ch->trem_depth = pl.b;
        ch->trem = 1;
        ch->trem_add = waveform(ch->trem_pos, ch->trem_type) * ch->trem_depth >> 6;
        break;
    case OP_PAN:      ch->pan = clamp(pl.a, 0, 15); break;
    case OP_JUMP:     jump_order = pl.a; break;
    case OP_SETVOL:   ch->vol = pl.a > 64 ? 64 : pl.a; break;
    case OP_BREAK:    break_row = pl.a < 64 ? pl.a : 0; break;
    case OP_SPEED:    if (pl.a) speed = pl.a; break;
    case OP_TEMPO:    if (pl.a >= 32) tempo = pl.a; break;
    case OP_LOOP:
        if (pl.a == 0)
            loop_row = row;
        else if (loop_count == 0)
        {
            loop_count = pl.a;
            loop_jump = loop_row;
        }
        else if (--loop_count > 0)
            loop_jump = loop_row;
        break;
    case OP_RETRIG:   ch->retrig = pl.b; ch->retrig_vol = pl.a; ch->retrig_count = 0; break;
    case OP_CUT:      if (pl.a) ch->cut_tick = pl.a; else ch->vol = 0; break;
    case OP_PATDELAY: if (!patdelay_set) { patdelay = pl.a; patdelay_set = 1; } break;
    case OP_GVOL:     gvol = pl.a > 64 ? 64 : pl.a; break;
    case OP_VIBWAVE:  ch->vib_type = pl.a & 7; break;
    case OP_TREMWAVE: ch->trem_type = pl.a & 7; break;
    }
    ch->vslide = pl.vs;
    if (pl.fvs)
        ch->vol = clamp(ch->vol + pl.fvs, 0, 64);
}

static void channel_tick(int c)
{
    channel *ch = &chs[c];

    if (ch->pslide)
        ch->period = (unsigned int)clamp((int)ch->period + ch->pslide, 64, 0x7FFFFFF);
    if (ch->tporta)
    {
        if (ch->period < ch->target)
            ch->period = ch->period + ch->porta_speed > ch->target ? ch->target : ch->period + ch->porta_speed;
        else if (ch->period > ch->target)
            ch->period = ch->period < ch->target + ch->porta_speed ? ch->target : ch->period - ch->porta_speed;
    }
    if (ch->vib)
    {
        ch->vib_pos += ch->vib_speed;
        ch->vib_add = waveform(ch->vib_pos, ch->vib_type) * ch->vib_depth >> ch->vib_shift;
    }
    if (ch->trem)
    {
        ch->trem_pos += ch->trem_speed;
        ch->trem_add = waveform(ch->trem_pos, ch->trem_type) * ch->trem_depth >> 6;
    }
    if (ch->vslide)
        ch->vol = clamp(ch->vol + ch->vslide, 0, 64);
    if (ch->arp >= 0)
    {
        int k = tick % 3;

        ch->arp_add = k == 0 ? 0 : k == 1 ? ch->arp >> 4 : ch->arp & 15;
    }
    if (ch->retrig && ++ch->retrig_count >= ch->retrig)
    {
        ch->retrig_count = 0;
        retrig_volume(ch);
        if (ch->smp)
            key_on(c, ch->smp, 0);
    }
    if (ch->cut_tick == tick)
        ch->vol = 0;
    if (ch->delay_tick == tick)
        trigger(c, &ch->delayed, 0, 0);
}

/* ---- patterns ---- */

static void read_row_mod(void)
{
    const unsigned char *p = MOD_BUF + pat_base + ((unsigned int)orders[ord] * 64u + (unsigned int)row) * (unsigned int)nch * 4u;
    int c;

    for (c = 0; c < nch; c++, p += 4)
    {
        cells[c].key = (unsigned short)(((p[0] & 0x0F) << 8) | p[1]);
        cells[c].ins = (unsigned char)((p[0] & 0xF0) | (p[2] >> 4));
        cells[c].vol = 255;
        cells[c].fx = p[2] & 0x0F;
        cells[c].param = p[3];
    }
}

static signed char s3m_map[32];                     /* S3M channel -> our channel, -1: off */
static unsigned int s3m_para_ins, s3m_para_pat;

static void read_row_s3m(void)
{
    int c, pat = orders[ord];

    for (c = 0; c < nch; c++)
    {
        cells[c].key = 0;
        cells[c].ins = 0;
        cells[c].vol = 255;
        cells[c].fx = cells[c].param = 0;
    }
    if (pat >= npat)
        return;
    if (pat != s3m_pat || row != s3m_row)           /* from the top of the pattern */
    {
        unsigned int off = rd16(s3m_para_pat + 2u * (unsigned int)pat) * 16u;

        s3m_pat = pat;
        s3m_row = 0;
        s3m_ptr = off + 2;
        s3m_end = off && off + 2 <= file_size ? file_size : 0;     /* 64 rows end it; the length word isn't trusted */
        while (s3m_row < row && s3m_ptr < s3m_end)   /* skip to the row */
        {
            unsigned char w = MOD_BUF[s3m_ptr++];

            if (!w)
                ++s3m_row;
            else
                s3m_ptr += ((w & 32) ? 2 : 0) + ((w & 64) ? 1 : 0) + ((w & 128) ? 2 : 0);
        }
        if (s3m_row < row)
            return;
    }
    while (s3m_ptr < s3m_end)
    {
        unsigned char w = MOD_BUF[s3m_ptr++];
        cell *n;

        if (!w)
            break;
        c = s3m_map[w & 31];
        n = c >= 0 ? &cells[c] : 0;
        if (w & 32)
        {
            unsigned char note = MOD_BUF[s3m_ptr], ins = MOD_BUF[s3m_ptr + 1];

            if (n)
            {
                n->key = note == 254 ? KEY_CUT : note < 254 ? (unsigned short)((note >> 4) * 12 + (note & 15) + 1) : 0;
                n->ins = ins;
            }
            s3m_ptr += 2;
        }
        if (w & 64)
        {
            if (n)
                n->vol = MOD_BUF[s3m_ptr];
            s3m_ptr += 1;
        }
        if (w & 128)
        {
            if (n)
            {
                n->fx = MOD_BUF[s3m_ptr];
                n->param = MOD_BUF[s3m_ptr + 1];
            }
            s3m_ptr += 2;
        }
    }
    ++s3m_row;
}

static int seek_order(void)                         /* 0: the song has ended */
{
    while (ord < nord && orders[ord] == 254)        /* S3M "+++" markers */
        ++ord;
    return ord < nord && orders[ord] != 255;
}

static int next_row(void)
{
    if (jump_order >= 0 || break_row >= 0)
    {
        ord = jump_order >= 0 ? jump_order : ord + 1;
        row = break_row >= 0 ? break_row : 0;
        jump_order = break_row = -1;
        loop_row = 0;
    }
    else if (loop_jump >= 0)
    {
        row = loop_jump;
        loop_jump = -1;
    }
    else if (++row >= 64)
    {
        row = 0;
        ++ord;
        loop_row = 0;
    }
    return seek_order();
}

static void do_tick(void)
{
    int c;

    if (tick == 0)
    {
        if (need_advance && !next_row())
        {
            mod_stop();
            return;
        }
        need_advance = 0;
        patdelay_set = 0;
        if (fmt == F_S3M)
            read_row_s3m();
        else
            read_row_mod();
        for (c = 0; c < nch; c++)
            channel_row(c);
    }
    else
        for (c = 0; c < nch; c++)
            channel_tick(c);
    for (c = 0; c < nch; c++)
        update_hw(c);
    if (++tick >= speed * (1 + patdelay))
    {
        tick = 0;
        patdelay = 0;
        need_advance = 1;
    }
}

static void reset_song(void)
{
    int c;

    ord = row = tick = patdelay = patdelay_set = need_advance = 0;
    jump_order = break_row = loop_jump = -1;
    loop_row = loop_count = 0;
    speed = init_speed;
    tempo = init_tempo;
    gvol = init_gvol;
    s3m_pat = -1;
    played_ms = ms_rem = acc_us = 0;
    for (c = 0; c < MAX_CH; c++)
    {
        jo_memset(&chs[c], 0, sizeof(chs[c]));
        chs[c].pan = init_pan[c];
        chs[c].arp = chs[c].cut_tick = chs[c].delay_tick = -1;
        chs[c].vib_shift = 1;
    }
    seek_order();
}

/* ---- loading ---- */

typedef struct
{
    unsigned int    data, len, ls, le;  /* file offset, frames, loop (le = 0: no loop) */
    int             bits16, is_unsigned;
} raw_sample;

static raw_sample   raw[MAX_SMP];

/* copies the samples into sound RAM, shrinking them until they fit; 0 if none fit */
static int upload_samples(void)
{
    unsigned int avail = SRAM_END - SRAM_FIRST, total = 0, cursor = SRAM_FIRST, i, f;
    int force8 = 0, gshift = 0, any = 0;

    for (;;)
    {
        total = 0;
        for (i = 1; i < (unsigned int)nsmp; i++)
        {
            unsigned int frames = raw[i].len >> gshift;

            while (frames > 65535u)
                frames >>= 1;
            total += ((frames << (raw[i].bits16 && !force8)) + 1) & ~1u;
        }
        if (total <= avail || gshift >= 4)
            break;
        if (!force8)
            force8 = 1;
        else
            ++gshift;
    }
    for (i = 1; i < (unsigned int)nsmp; i++)
    {
        raw_sample *r = &raw[i];
        sample *s = &smp[i];
        unsigned int sh = (unsigned int)gshift, frames, bytes;
        int b16 = r->bits16 && !force8;
        volatile unsigned short *dst;

        s->sa = 0;
        if (!r->len)
            continue;
        while ((r->len >> sh) > 65535u)
            ++sh;
        frames = r->len >> sh;
        if (!frames)
            continue;
        bytes = ((frames << b16) + 1) & ~1u;
        if (cursor + bytes > SRAM_END)
            continue;                               /* doesn't fit: silent */
        dst = (volatile unsigned short *)(SND_RAM + cursor);
        if (b16)
            for (f = 0; f < frames; f++)
            {
                const unsigned char *p = MOD_BUF + r->data + ((f << sh) << 1);

                dst[f] = (unsigned short)(((p[1] << 8) | p[0]) ^ (r->is_unsigned ? 0x8000u : 0));
            }
        else
            for (f = 0; f < frames; f += 2)
            {
                unsigned int k, w = 0;

                for (k = 0; k < 2; k++)
                {
                    unsigned int b = 0;

                    if (f + k < frames)
                    {
                        unsigned int j = (f + k) << sh;

                        b = r->bits16 ? MOD_BUF[r->data + 2 * j + 1] : MOD_BUF[r->data + j];
                        if (r->is_unsigned)
                            b ^= 0x80;
                    }
                    w = (w << 8) | b;
                }
                dst[f >> 1] = (unsigned short)w;
            }
        s->sa = cursor;
        s->bits16 = (unsigned char)b16;
        s->shift = (unsigned char)sh;
        s->loop = 0;
        s->lsa = 0;
        s->lea = (unsigned short)frames;
        if (r->le)
        {
            unsigned int ls = r->ls >> sh, le = r->le >> sh;

            if (le > frames)
                le = frames;
            if (le >= ls + 2)
            {
                s->loop = 1;
                s->lsa = (unsigned short)ls;
                s->lea = (unsigned short)le;
            }
        }
        cursor += bytes;
        any = 1;
    }
    return any;
}

static int load_s3m(void)
{
    unsigned int ordnum = rd16(0x20), insnum = rd16(0x22), patnum = rd16(0x24), ffi = rd16(0x2A), i, k;
    unsigned int mv = MOD_BUF[0x33], dp = MOD_BUF[0x35], pan_off;

    fmt = F_S3M;
    kconst = K_S3M;
    nord = (int)(ordnum > MAX_ORD ? MAX_ORD : ordnum);
    nsmp = (int)(insnum + 1 > MAX_SMP ? MAX_SMP : insnum + 1);
    npat = (int)patnum;
    if (0x60 + ordnum + insnum * 2 + patnum * 2 > file_size)
        return -2;
    for (i = 0; i < (unsigned int)nord; i++)
        orders[i] = MOD_BUF[0x60 + i];
    s3m_para_ins = 0x60 + ordnum;
    s3m_para_pat = s3m_para_ins + insnum * 2;
    pan_off = s3m_para_pat + patnum * 2;
    nch = 0;
    for (k = 0; k < 32; k++)
    {
        unsigned int set = MOD_BUF[0x40 + k];

        s3m_map[k] = -1;
        if (set < 16)
        {
            int p = set < 8 ? 3 : 12;

            if (dp == 252 && pan_off + 32 <= file_size && (MOD_BUF[pan_off + k] & 0x20))
                p = MOD_BUF[pan_off + k] & 15;
            if (!(mv & 0x80))
                p = 7;                              /* a mono song */
            init_pan[nch] = p;
            s3m_map[k] = (signed char)nch++;
        }
    }
    for (i = 1; i < (unsigned int)nsmp; i++)
    {
        unsigned int b = rd16(s3m_para_ins + 2 * (i - 1)) * 16u, flags, len;

        raw[i].len = 0;
        smp[i].vol = 0;
        smp[i].c2spd = 8363;
        if (!b || b + 0x50 > file_size || MOD_BUF[b] != 1 || MOD_BUF[b + 30] != 0)
            continue;                               /* not a sample, or ADPCM-packed */
        flags = MOD_BUF[b + 31];
        raw[i].data = ((unsigned int)MOD_BUF[b + 13] << 16 | rd16(b + 14)) * 16u;
        len = rd32(b + 16);
        raw[i].bits16 = (flags & 4) != 0;
        raw[i].is_unsigned = ffi == 2;
        if (raw[i].data >= file_size)
            continue;
        if (raw[i].data + (len << raw[i].bits16) > file_size)
            len = (file_size - raw[i].data) >> raw[i].bits16;
        raw[i].len = len;
        raw[i].ls = rd32(b + 20);
        raw[i].le = (flags & 1) ? rd32(b + 24) : 0;
        smp[i].vol = MOD_BUF[b + 28] > 64 ? 64 : MOD_BUF[b + 28];
        smp[i].c2spd = rd32(b + 32);
    }
    init_speed = MOD_BUF[0x31] ? MOD_BUF[0x31] : 6;
    init_tempo = MOD_BUF[0x32] >= 32 ? MOD_BUF[0x32] : 125;
    init_gvol = MOD_BUF[0x30] > 64 ? 64 : MOD_BUF[0x30];
    for (i = 0; i < 28 && MOD_BUF[i]; i++)
        title[i] = MOD_BUF[i] >= 32 && MOD_BUF[i] < 127 ? (char)MOD_BUF[i] : ' ';
    title[i] = 0;
    return 0;
}

static int mod_channels(void)
{
    unsigned char a = MOD_BUF[1080], b = MOD_BUF[1081], c = MOD_BUF[1082], d = MOD_BUF[1083];

    if ((a == 'M' && c == 'K') || (a == 'F' && b == 'L' && c == 'T' && d == '4') || (a == 'N' && b == '.' && c == 'T'))
        return 4;
    if ((a == 'O' && b == 'C' && c == 'T' && d == 'A') || (a == 'C' && b == 'D' && c == '8' && d == '1'))
        return 8;
    if (b == 'C' && c == 'H' && d == 'N' && a >= '1' && a <= '9')
        return a - '0';
    if (c == 'C' && d == 'H' && a >= '1' && a <= '3' && b >= '0' && b <= '9')
        return (a - '0') * 10 + (b - '0');
    return 0;
}

static int load_mod(void)
{
    unsigned int i, data;

    fmt = F_MOD;
    kconst = K_MOD;
    nch = mod_channels();
    if (nch <= 0 || nch > MAX_CH)
        return -2;
    nord = MOD_BUF[950] & 0x7F;
    npat = 0;
    for (i = 0; i < 128; i++)
    {
        if ((int)(MOD_BUF[952 + i] & 0x7F) >= npat)
            npat = (MOD_BUF[952 + i] & 0x7F) + 1;
        if (i < (unsigned int)nord)
            orders[i] = MOD_BUF[952 + i] & 0x7F;
    }
    pat_base = 1084;
    data = pat_base + (unsigned int)npat * 64u * (unsigned int)nch * 4u;
    if (data > file_size || nord == 0)
        return -2;
    nsmp = 32;
    for (i = 1; i < 32; i++)
    {
        unsigned int o = 20 + (i - 1) * 30, len = be16(o + 22) * 2, ft = MOD_BUF[o + 24] & 15;
        unsigned int ls = be16(o + 26) * 2, ll = be16(o + 28) * 2;

        if (ls + ll > len)
        {
            if (ls / 2 + ll <= len)
                ls /= 2;                            /* old modules: loop start in bytes */
            else
                ll = len > ls ? len - ls : 0;
        }
        raw[i].data = data;
        raw[i].len = data + len <= file_size ? len : (data < file_size ? file_size - data : 0);
        raw[i].ls = ls;
        raw[i].le = ll > 2 ? ls + ll : 0;
        raw[i].bits16 = raw[i].is_unsigned = 0;
        smp[i].vol = MOD_BUF[o + 25] > 64 ? 64 : MOD_BUF[o + 25];
        smp[i].finetune = (unsigned char)((ft & 7) - (ft & 8) + 8);
        smp[i].c2spd = 8363;
        data += len;
    }
    for (i = 0; i < (unsigned int)nch; i++)          /* Amiga L R R L, a little softened */
        init_pan[i] = ((i & 3) == 0 || (i & 3) == 3) ? 4 : 11;
    init_speed = 6;
    init_tempo = 125;
    init_gvol = 64;
    for (i = 0; i < 20 && MOD_BUF[i]; i++)
        title[i] = MOD_BUF[i] >= 32 && MOD_BUF[i] < 127 ? (char)MOD_BUF[i] : ' ';
    title[i] = 0;
    return 0;
}

int mod_open(const char *name)
{
    FIL f;
    UINT n = 0;
    int r;

    mod_close();
    if (f_open(&f, name, FA_READ) != FR_OK)
        return -1;
    file_size = (unsigned int)f_size(&f);
    mod_buf = (unsigned char *)cmem_alloc(file_size);  /* as big as the free cart RAM allows */
    if (!mod_buf)
    {
        f_close(&f);
        return -3;
    }
    f_read(&f, MOD_BUF, file_size, &n);
    f_close(&f);
    r = n != file_size ? -1 : 0;
    if (!r)
    {
        jo_memset(smp, 0, sizeof(smp));
        jo_memset(raw, 0, sizeof(raw));
        jo_memset(init_pan, 0, sizeof(init_pan));
        title[0] = 0;
        if (file_size >= 0x70 && MOD_BUF[0x2C] == 'S' && MOD_BUF[0x2D] == 'C' && MOD_BUF[0x2E] == 'R' && MOD_BUF[0x2F] == 'M')
            r = load_s3m();
        else if (file_size >= 1084)
            r = load_mod();
        else
            r = -2;
    }
    if (!r && nch <= 0)
        r = -2;
    if (!r)
    {
        headroom = nch <= 4 ? 0 : nch <= 8 ? 8 : nch <= 16 ? 18 : 26;  /* TL steps of 0.375 dB */
        snd_borrow();                               /* the SCSP from jo's driver while the module is open */
        sound_cpu_off();
        all_slots_off();
        if (!upload_samples())
            r = -4;
    }
    if (r)
    {
        cmem_free(mod_buf);
        mod_buf = 0;
        snd_return();
        return r;
    }
    reset_song();
    is_open = 1;
    jo_sprintf(info, "%s, %d CHANNELS", fmt == F_S3M ? "S3M" : "MOD", nch);
    return 0;
}

void mod_close(void)
{
    if (playing)
        mod_stop();
    is_open = 0;
    cmem_free(mod_buf);                             /* the cart RAM back to the pool */
    mod_buf = 0;
    snd_return();                                   /* and the SCSP to jo's driver */
}

int mod_is_open(void) { return is_open; }
int mod_is_playing(void) { return playing; }
const char *mod_info(void) { return is_open ? info : ""; }
const char *mod_title(void) { return is_open ? title : ""; }
unsigned int mod_position_s(void) { return played_ms / 1000u; }
int mod_order(void) { return ord; }
int mod_orders(void) { return nord; }
int mod_row(void) { return row; }

void mod_play(void)
{
    if (!is_open || playing)
        return;
    sound_cpu_off();
    MVOL = 0x020F;
    all_slots_off();
    last_us = saroo_time_us();
    playing = 1;
}

void mod_pause(void)                                /* stops the sound, keeps the position */
{
    int c;

    if (!playing)
        return;
    for (c = 0; c < nch; c++)
    {
        key_off(c);
        chs[c].smp = 0;
    }
    playing = 0;
}

void mod_stop(void)
{
    mod_pause();
    playing = 0;
    if (is_open)
        reset_song();
}

void mod_step(void)
{
    unsigned int now, us, tick_us, n = 0;

    if (!playing)
        return;
    now = saroo_time_us();
    us = now - last_us;
    last_us = now;
    if (us > 100000u)
        us = 100000u;
    ms_rem += us;
    played_ms += ms_rem / 1000u;
    ms_rem %= 1000u;
    acc_us += us;
    tick_us = 2500000u / (unsigned int)tempo;
    while (playing && acc_us >= tick_us && n++ < 16)
    {
        acc_us -= tick_us;
        do_tick();
        tick_us = 2500000u / (unsigned int)tempo;
    }
}
