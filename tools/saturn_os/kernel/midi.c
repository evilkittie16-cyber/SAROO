/*
 * Saturn OS: MIDI player (public domain).
 *
 * Plays a Standard MIDI File (type 0 or 1) from the hard disk on the SCSP,
 * driven from the SH-2 (the 68000 is off). No sound bank: the instruments
 * are made in code, chiptune style. Short looping waveforms (sine, triangle,
 * square, saw) and a noise sample are built in sound RAM; each General MIDI
 * family (program / 8) picks a waveform and an envelope that the SCSP runs in
 * hardware; channel 10 plays drums from pitched sine and noise. 30 voices
 * (SCSP slots 2-31; slots 0-1 belong to the WAV player), the oldest note gives
 * way. Events: note on/off, program change, controllers 7 (volume),
 * 10 (pan), 11 (expression), 120/123 (all off), tempo. Timing: the SAROO's
 * microsecond timer, events handled once a frame.
 */
#include "midi.h"
#include "saroo_dev.h"

#define SND_RAM     0x25A00000u
#define SLOT(n)     ((volatile unsigned short *)(0x25B00000u + (n) * 0x20u))
#define MVOL        (*(volatile unsigned short *)0x25B00400u)
#define SMPC_COM    (*(volatile unsigned char *)0x2010001Fu)
#define SMPC_SF     (*(volatile unsigned char *)0x20100063u)

#include "cmem.h"
#include "snd.h"

static unsigned char *midi_buf;                    /* the whole file, in cart RAM (cmem) while it is open */
#define FILE_BUF    midi_buf

#define FIRST_SLOT  2
#define NSLOTS      30
#define WAVE_LEN    256u                            /* samples per waveform cycle */
#define WAVE_BASE   0x30000u                        /* sound RAM: 4 waveforms, then noise */
#define NOISE_LEN   32768u
#define NOISE_SA    (WAVE_BASE + 4u * WAVE_LEN * 2u)
#define MAX_TRACKS  32

enum { W_SINE, W_TRI, W_SQUARE, W_SAW, W_NOISE };

typedef struct
{
    unsigned char wave, ar, d1r, dl, d2r, rr, level;    /* level: extra attenuation (TL) */
} instrument;

/* the 16 General MIDI families */
static const instrument family[16] =
{
    { W_TRI,    31, 12,  8, 4, 14,  8 },    /* piano */
    { W_SINE,   31, 14, 16, 6, 16,  4 },    /* chromatic percussion */
    { W_SQUARE, 28,  0,  0, 0, 18, 28 },    /* organ */
    { W_TRI,    31, 13, 10, 5, 15,  8 },    /* guitar */
    { W_TRI,    31, 10,  6, 3, 16,  2 },    /* bass */
    { W_SAW,    18,  0,  0, 0, 12, 24 },    /* strings */
    { W_SAW,    18,  0,  0, 0, 12, 24 },    /* ensemble */
    { W_SAW,    24,  6,  4, 0, 16, 22 },    /* brass */
    { W_SQUARE, 26,  0,  0, 0, 16, 28 },    /* reed */
    { W_SINE,   22,  0,  0, 0, 14,  4 },    /* pipe */
    { W_SQUARE, 31,  0,  0, 0, 18, 30 },    /* synth lead */
    { W_SAW,    16,  0,  0, 0, 10, 26 },    /* synth pad */
    { W_SAW,    20,  4,  6, 2, 12, 24 },    /* synth effects */
    { W_TRI,    31, 12,  8, 4, 14,  8 },    /* ethnic */
    { W_SINE,   31, 16, 31, 8, 18,  4 },    /* percussive */
    { W_NOISE,  31, 14, 31, 8, 18, 20 },    /* sound effects */
};

typedef struct
{
    int             used, ch, note;
    unsigned int    age;
} voice;

typedef struct
{
    const unsigned char *p, *end;
    unsigned int    next_tick;
    unsigned char   status;
    int             done;
} track;

static voice        voices[NSLOTS];
static unsigned int age_counter;
static unsigned char program[16], volume[16], expression[16], pan[16];
static track        tracks[MAX_TRACKS];
static int          ntracks, division, is_open, playing, ready_waves;
static unsigned int tempo, tick, tick_frac, last_us, played_ms, ms_rem;
static char         info[48];

/* note frequency in 1/256 Hz: C-1 = 8.1758 Hz, semitones from a Q16 table */
static const unsigned int semi_q16[12] =
    { 65536, 69433, 73562, 77936, 82570, 87480, 92682, 98193, 104032, 110218, 116772, 123715 };

static unsigned int note_freq_q8(int n)
{
    if (n < 0)
        n = 0;
    if (n > 127)
        n = 127;
    return ((2093u * semi_q16[n % 12]) >> 16) << (n / 12);
}

/* OCT/FNS for playing len-sample cycles at freq (1/256 Hz) */
static unsigned short pitch_word(unsigned int freq_q8, unsigned int len)
{
    unsigned int r = freq_q8 * (len * 4u) / 44100u;  /* Q10 ratio (fits 32 bits for 256-sample cycles) */
    int oct = 0;

    if (r == 0)
        r = 1;
    while (r < 1024 && oct > -8)
    {
        r *= 2;
        --oct;
    }
    while (r >= 2048 && oct < 7)
    {
        r /= 2;
        ++oct;
    }
    if (r >= 2048)
        r = 2047;
    if (r < 1024)
        r = 1024;
    return (unsigned short)(((oct & 0xF) << 11) | (r - 1024));
}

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

static void make_waves(void)
{
    volatile short *w = (volatile short *)(SND_RAM + WAVE_BASE);
    unsigned int i, seed = 12345;

    for (i = 0; i < WAVE_LEN; i++)
    {
        int h = (int)(i & 127), s = 24000 * 4 * h * (128 - h) / 16384;     /* a parabola per half: close to a sine */

        w[0 * WAVE_LEN + i] = (short)(i < 128 ? s : -s);                    /* sine */
        w[1 * WAVE_LEN + i] = (short)(i < 128 ? -24000 + (int)i * 375 : 24000 - (int)(i - 128) * 375);  /* triangle */
        w[2 * WAVE_LEN + i] = (short)(i < 128 ? 14000 : -14000);            /* square */
        w[3 * WAVE_LEN + i] = (short)(-16000 + (int)i * 125);               /* saw */
    }    w = (volatile short *)(SND_RAM + NOISE_SA);
    for (i = 0; i < NOISE_LEN; i++)
    {
        seed = seed * 1103515245u + 12345u;
        w[i] = (short)((int)((seed >> 16) & 0x7FFF) - 16384);
    }
    ready_waves = 1;
}

static unsigned short base0[32];                    /* word 0 of each slot as written (no read-back) */

static void key_slot(int slot, int on)
{
    SLOT(slot)[0] = (unsigned short)(base0[slot] | (on ? 0x0800u : 0) | 0x1000u);   /* KYONB + KYONEX */
}

/* every MIDI slot to zero, then a key-off for all of them (as DOOM's sound start-up) */
static void clear_slots(void)
{
    int n, w;

    for (n = FIRST_SLOT; n < FIRST_SLOT + NSLOTS; n++)
    {
        for (w = 0; w < 16; w++)
            SLOT(n)[w] = 0;
        base0[n] = 0;
    }
    SLOT(FIRST_SLOT)[0] = 0x1000u;
}

static void all_off(void)
{
    int i;

    for (i = 0; i < NSLOTS; i++)
    {
        if (voices[i].used)
            key_slot(FIRST_SLOT + i, 0);
        voices[i].used = 0;
    }
}

static int pan_bits(int p)                          /* MIDI 0..127 -> SCSP DIPAN (0 centre) */
{
    if (p < 60)
        return 0x10 | ((64 - p) >> 2);              /* left */
    if (p > 68)
        return (p - 64) >> 2;                       /* right */
    return 0;
}

static void note_on(int ch, int note, int vel)
{
    int i, best = 0, tl;
    unsigned int sa, len, oldest = 0xFFFFFFFFu;
    instrument in;
    volatile unsigned short *s;
    unsigned short pw;

    for (i = 0; i < NSLOTS; i++)                    /* a free voice, else the oldest */
    {
        if (!voices[i].used)
        {
            best = i;
            break;
        }
        if (voices[i].age < oldest)
        {
            oldest = voices[i].age;
            best = i;
        }
    }
    if (voices[best].used)
        key_slot(FIRST_SLOT + best, 0);

    if (ch == 9)                                    /* drums */
    {
        int n = note;

        if (n == 35 || n == 36)                     /* kick */
        {
            in = (instrument){ W_SINE, 31, 18, 31, 10, 20, 0 };
            pw = pitch_word(note_freq_q8(28), WAVE_LEN);
        }
        else if (n == 41 || n == 43 || n == 45 || n == 47 || n == 48 || n == 50)   /* toms */
        {
            in = (instrument){ W_SINE, 31, 16, 31, 9, 18, 2 };
            pw = pitch_word(note_freq_q8(n - 6), WAVE_LEN);
        }
        else if (n == 42 || n == 44 || n == 46)     /* hi-hats */
        {
            in = (instrument){ W_NOISE, 31, n == 46 ? 15 : 21, 31, 12, 20, 16 };
            pw = (unsigned short)((1 << 11) | 512);     /* noise at 1.5x */
        }
        else if (n == 49 || n == 51 || n == 52 || n == 55 || n == 57 || n == 59)   /* cymbals */
        {
            in = (instrument){ W_NOISE, 31, 12, 31, 8, 14, 14 };
            pw = (unsigned short)((1 << 11) | 256);
        }
        else                                        /* snare and the rest */
        {
            in = (instrument){ W_NOISE, 31, 17, 31, 10, 18, 8 };
            pw = 0;                                 /* noise as recorded */
        }
    }
    else
    {
        in = family[program[ch] >> 3];
        pw = in.wave == W_NOISE ? (unsigned short)0 : pitch_word(note_freq_q8(note), WAVE_LEN);
    }
    sa = in.wave == W_NOISE ? NOISE_SA : WAVE_BASE + in.wave * WAVE_LEN * 2u;
    len = in.wave == W_NOISE ? NOISE_LEN : WAVE_LEN;
    tl = in.level + ((127 - vel) >> 2) + ((127 - (volume[ch] * expression[ch] / 127)) >> 2);
    if (tl > 255)
        tl = 255;

    s = SLOT(FIRST_SLOT + best);
    base0[FIRST_SLOT + best] = (unsigned short)((1u << 5) | (sa >> 16));    /* forward loop, 16-bit */
    s[0] = base0[FIRST_SLOT + best];                                        /* KB=0 while programming */
    s[1] = (unsigned short)(sa & 0xFFFF);
    s[2] = 0;
    s[3] = (unsigned short)(len - 1);
    s[4] = (unsigned short)((in.d2r << 11) | (in.d1r << 6) | in.ar);
    s[5] = (unsigned short)((0xF << 10) | (in.dl << 5) | in.rr);
    s[6] = (unsigned short)tl;
    s[7] = 0;
    s[8] = pw;
    s[9] = 0;
    s[10] = 0;
    s[11] = (unsigned short)(0xE000 | (pan_bits(pan[ch]) << 8)); /* direct out, full */
    key_slot(FIRST_SLOT + best, 1);

    voices[best].used = 1;
    voices[best].ch = ch;
    voices[best].note = note;
    voices[best].age = ++age_counter;
}

static void note_off(int ch, int note)
{
    int i;

    for (i = 0; i < NSLOTS; i++)
        if (voices[i].used && voices[i].ch == ch && voices[i].note == note)
        {
            key_slot(FIRST_SLOT + i, 0);
            voices[i].used = 0;
        }
}

/* ---- the file ---- */

static unsigned int be32(const unsigned char *p) { return (p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3]; }

static unsigned int varlen(const unsigned char **pp, const unsigned char *end)
{
    unsigned int v = 0;
    const unsigned char *p = *pp;

    while (p < end)
    {
        unsigned char b = *p++;

        v = (v << 7) | (b & 0x7F);
        if (!(b & 0x80))
            break;
    }
    *pp = p;
    return v;
}

static void reset_channels(void)
{
    int c;

    for (c = 0; c < 16; c++)
    {
        program[c] = 0;
        volume[c] = 100;
        expression[c] = 127;
        pan[c] = 64;
    }
}

static void rewind_tracks(void)
{
    const unsigned char *p = FILE_BUF + 14;
    int t;

    for (t = 0; t < ntracks; t++)
    {
        unsigned int len = be32(p + 4);

        tracks[t].p = p + 8;
        tracks[t].end = p + 8 + len;
        tracks[t].status = 0;
        tracks[t].done = 0;
        tracks[t].next_tick = varlen(&tracks[t].p, tracks[t].end);
        p += 8 + len;
    }
    tick = tick_frac = played_ms = ms_rem = 0;
    tempo = 500000;
    reset_channels();
}

static int open_fail(int r)                        /* midi_open() gives up: the buffer back */
{
    cmem_free(midi_buf);
    midi_buf = 0;
    return r;
}

int midi_open(const char *name)
{
    FIL f;
    UINT n = 0;
    unsigned int size, t;
    const unsigned char *p;

    midi_close();
    if (f_open(&f, name, FA_READ) != FR_OK)
        return -1;
    size = (unsigned int)f_size(&f);
    midi_buf = size >= 22 ? (unsigned char *)cmem_alloc(size) : 0;
    if (!midi_buf)
    {
        f_close(&f);
        return size < 22 ? -3 : -4;
    }
    f_read(&f, FILE_BUF, size, &n);
    f_close(&f);
    if (n != size || FILE_BUF[0] != 'M' || FILE_BUF[1] != 'T' || FILE_BUF[2] != 'h' || FILE_BUF[3] != 'd')
        return open_fail(-3);
    ntracks = (FILE_BUF[10] << 8) | FILE_BUF[11];
    division = (FILE_BUF[12] << 8) | FILE_BUF[13];
    if (division & 0x8000 || division == 0)        /* SMPTE timing: not supported */
        return open_fail(-2);
    if (ntracks > MAX_TRACKS)
        ntracks = MAX_TRACKS;
    p = FILE_BUF + 14;                              /* check the track chunks fit */
    for (t = 0; t < (unsigned int)ntracks; t++)
    {
        if (p + 8 > FILE_BUF + size || p[0] != 'M' || p[1] != 'T' || p[2] != 'r' || p[3] != 'k')
            return open_fail(-3);
        p += 8 + be32(p + 4);
        if (p > FILE_BUF + size)
            return open_fail(-3);
    }
    rewind_tracks();
    is_open = 1;
    jo_sprintf(info, "MIDI TYPE %d, %d TRACKS", (FILE_BUF[8] << 8) | FILE_BUF[9], ntracks);
    return 0;
}

void midi_close(void)
{
    if (playing)
        midi_stop();
    is_open = 0;
    cmem_free(midi_buf);                            /* the cart RAM back to the pool */
    midi_buf = 0;
    snd_return();                                   /* and the SCSP to jo's driver */
}

int midi_is_open(void) { return is_open; }
int midi_is_playing(void) { return playing; }
const char *midi_info(void) { return is_open ? info : ""; }
unsigned int midi_position_s(void) { return played_ms / 1000u; }
void midi_play(void)
{
    if (!is_open || playing)
        return;
    snd_borrow();                                   /* the SCSP from jo's driver until the file closes */
    sound_cpu_off();
    MVOL = 0x020F;
    clear_slots();
    make_waves();                                   /* every time: nothing else may have them */
    last_us = saroo_time_us();
    playing = 1;
}

void midi_pause(void)
{
    if (!playing)
        return;
    all_off();
    playing = 0;
}

void midi_stop(void)
{
    all_off();
    playing = 0;
    if (is_open)
        rewind_tracks();
}

static void event(track *tr)
{
    unsigned char st, a, b;

    if (tr->p >= tr->end)
    {
        tr->done = 1;
        return;
    }
    st = *tr->p;
    if (st & 0x80)
        ++tr->p;
    else
        st = tr->status;                            /* running status */
    if (st == 0xFF)                                 /* meta */
    {
        unsigned char type = *tr->p++;
        unsigned int len = varlen(&tr->p, tr->end);

        if (type == 0x51 && len == 3)
            tempo = (tr->p[0] << 16) | (tr->p[1] << 8) | tr->p[2];
        else if (type == 0x2F)
            tr->done = 1;
        tr->p += len;
        return;
    }
    if (st == 0xF0 || st == 0xF7)                   /* sysex */
    {
        tr->p += varlen(&tr->p, tr->end);
        return;
    }
    tr->status = st;
    a = *tr->p++;
    switch (st & 0xF0)
    {
    case 0x80:
        ++tr->p;
        note_off(st & 15, a);
        break;
    case 0x90:
        b = *tr->p++;
        if (b)
            note_on(st & 15, a, b);
        else
            note_off(st & 15, a);
        break;
    case 0xA0:
    case 0xE0:                                      /* aftertouch, pitch bend: not yet */
        ++tr->p;
        break;
    case 0xB0:
        b = *tr->p++;
        if (a == 7)
            volume[st & 15] = b;
        else if (a == 10)
            pan[st & 15] = b;
        else if (a == 11)
            expression[st & 15] = b;
        else if (a == 120 || a == 123)
        {
            int i;

            for (i = 0; i < NSLOTS; i++)
                if (voices[i].used && voices[i].ch == (st & 15))
                    note_off(st & 15, voices[i].note);
        }
        break;
    case 0xC0:
        program[st & 15] = a;
        break;
    default:                                        /* 0xD0 channel aftertouch */
        break;
    }
}

/* every frame: advances the clock and plays the events that are due */
void midi_step(void)
{
    unsigned int now, us, t;

    if (!playing)
        return;
    now = saroo_time_us();
    us = now - last_us;
    last_us = now;
    if (us > 100000u)                               /* after a long stall: no overflow below */
        us = 100000u;
    ms_rem += us;                                   /* keep the sub-millisecond part */
    played_ms += ms_rem / 1000u;
    ms_rem %= 1000u;
    /* ticks = us * division / tempo, keeping the remainder */
    tick_frac += us * (unsigned int)division;
    tick += tick_frac / tempo;
    tick_frac %= tempo;
    for (t = 0; t < (unsigned int)ntracks; t++)
    {
        track *tr = &tracks[t];

        while (!tr->done && tr->next_tick <= tick)
        {
            event(tr);
            if (!tr->done && tr->p < tr->end)
                tr->next_tick += varlen(&tr->p, tr->end);
            else
                tr->done = 1;
        }
    }
    for (t = 0; t < (unsigned int)ntracks; t++)
        if (!tracks[t].done)
            return;
    midi_stop();                                    /* every track finished */
}
