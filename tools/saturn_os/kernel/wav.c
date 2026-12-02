/*
 * Saturn OS: WAV player (public domain).
 *
 * Plays a PCM WAV file from the hard disk through the SCSP, driven from the
 * SH-2 (the 68000 is switched off). One SCSP voice per channel loops over a
 * buffer of WAV_BUF samples in sound RAM; while one half plays, the other is
 * refilled from the file. The play position comes from the SAROO's
 * microsecond timer. WAV is little-endian, the SCSP big-endian: 16-bit
 * samples are byte-swapped, 8-bit ones (unsigned in WAV) get their sign bit
 * flipped. Rates other than 44.1 kHz play by pitch (OCT/FNS).
 */
#include "wav.h"
#include "saroo_dev.h"

#define SND_RAM     0x25A00000u
#define SLOT(n)     ((volatile unsigned short *)(0x25B00000u + (n) * 0x20u))
#define MVOL        (*(volatile unsigned short *)0x25B00400u)
#define SMPC_COM    (*(volatile unsigned char *)0x2010001Fu)
#define SMPC_SF     (*(volatile unsigned char *)0x20100063u)

#define WAV_BUF     32768u                          /* samples per channel in sound RAM */
#define WAV_HALF    (WAV_BUF / 2)
#define BUF_L       0x10000u                        /* sound RAM offsets of the two channel buffers */
#define BUF_R       0x20000u
#define FEED        ((unsigned char *)0x00240000u)  /* low work RAM: one half of file data (<= 64 KB) */

static FIL          f;
static int          is_open, playing;
static unsigned int ch, bits, rate, block, data_off, data_len;
static unsigned int start_frame, fed, refills, start_us;
static char         info[48];

static unsigned int rd16(const unsigned char *p) { return p[0] | (p[1] << 8); }

/* frames played since start_us (seconds and the rest apart: no 32-bit overflow) */
static unsigned int played_frames(void)
{
    unsigned int ms = (saroo_time_us() - start_us) / 1000u;

    return ms / 1000u * rate + ms % 1000u * rate / 1000u;
}
static unsigned int rd32(const unsigned char *p) { return rd16(p) | (rd16(p + 2) << 16); }

static void sound_cpu_off(void)                     /* SMPC SNDOFF: the 68000 stops; the SCSP runs on */
{
    int i;

    for (i = 0; i < 100000 && (SMPC_SF & 1); i++)
        ;
    SMPC_SF = 1;
    SMPC_COM = 0x07;
    for (i = 0; i < 100000 && (SMPC_SF & 1); i++)
        ;
}

static void key(int on)
{
    unsigned int n;

    for (n = 0; n < 2; n++)
        SLOT(n)[0] = (unsigned short)((SLOT(n)[0] & ~0x1800u) | ((on && n < ch) ? 0x0800u : 0));
    SLOT(0)[0] = (unsigned short)(SLOT(0)[0] | 0x1000u);   /* KYONEX: apply the key bits */
}

static void voice_setup(void)
{
    int r = (int)(rate * 1024u / 44100u), oct = 0, fns;
    unsigned int n;

    while (r < 1024)
    {
        r *= 2;
        --oct;
    }
    while (r >= 2048)
    {
        r /= 2;
        ++oct;
    }
    fns = r - 1024;
    for (n = 0; n < 2; n++)
    {
        volatile unsigned short *s = SLOT(n);
        unsigned int sa = n ? BUF_R : BUF_L;
        int pan = ch == 1 ? 0x00 : (n ? 0x0F : 0x1F);   /* centre, or right / left */

        s[0] = (unsigned short)((1u << 5) | (bits == 8 ? 0x10u : 0) | (sa >> 16));  /* forward loop */
        s[1] = (unsigned short)(sa & 0xFFFF);
        s[2] = 0;                                   /* loop start */
        s[3] = (unsigned short)(WAV_BUF - 1);       /* loop end */
        s[4] = 0x001F;                              /* attack at once, no decay */
        s[5] = (0xF << 10) | 0x1F;                  /* no key scaling, fast release */
        s[6] = 0x0000;                              /* full level */
        s[7] = 0;
        s[8] = (unsigned short)(((oct & 0xF) << 11) | fns);
        s[9] = 0;
        s[10] = 0;
        s[11] = (unsigned short)(0xE000 | (pan << 8));  /* direct out, full */
    }
    MVOL = 0x020F;
}

/* one half (h = 0, 1) of the sound RAM buffers from the file; silence past the end */
static void feed_half(int h)
{
    unsigned int frames = WAV_HALF, want, got_frames, i;
    UINT got = 0;
    volatile unsigned char *l8 = (volatile unsigned char *)(SND_RAM + BUF_L) + h * WAV_HALF;
    volatile unsigned char *r8 = (volatile unsigned char *)(SND_RAM + BUF_R) + h * WAV_HALF;
    volatile unsigned short *l16 = (volatile unsigned short *)(SND_RAM + BUF_L) + h * WAV_HALF;
    volatile unsigned short *r16 = (volatile unsigned short *)(SND_RAM + BUF_R) + h * WAV_HALF;

    want = (fed < data_len / block) ? data_len / block - fed : 0;
    if (want > frames)
        want = frames;
    if (want)
        f_read(&f, FEED, want * block, &got);
    got_frames = got / block;
    for (i = 0; i < frames; i++)
    {
        const unsigned char *p = FEED + i * block;

        if (bits == 16)
        {
            unsigned short a = i < got_frames ? (unsigned short)((p[1] << 8) | p[0]) : 0;

            l16[i] = a;
            if (ch == 2)
                r16[i] = i < got_frames ? (unsigned short)((p[3] << 8) | p[2]) : 0;
        }
        else
        {
            l8[i] = i < got_frames ? (unsigned char)(p[0] ^ 0x80) : 0;
            if (ch == 2)
                r8[i] = i < got_frames ? (unsigned char)(p[1] ^ 0x80) : 0;
        }
    }
    fed += frames;
}

int wav_open(const char *name)
{
    unsigned char h[64];
    UINT n;
    unsigned int pos = 12, len;

    wav_close();
    if (f_open(&f, name, FA_READ) != FR_OK)
        return -1;
    if (f_read(&f, h, 12, &n) != FR_OK || n != 12 || h[0] != 'R' || h[8] != 'W')
    {
        f_close(&f);
        return -2;
    }
    data_off = 0;
    ch = 0;
    while (f_lseek(&f, pos) == FR_OK && f_read(&f, h, 8, &n) == FR_OK && n == 8)   /* the chunks */
    {
        len = rd32(h + 4);
        if (h[0] == 'f' && h[1] == 'm' && h[2] == 't')
        {
            f_read(&f, h, 16, &n);
            if (rd16(h) != 1)                       /* PCM only */
                break;
            ch = rd16(h + 2);
            rate = rd32(h + 4);
            block = rd16(h + 12);
            bits = rd16(h + 14);
        }
        else if (h[0] == 'd' && h[1] == 'a' && h[2] == 't' && h[3] == 'a')
        {
            data_off = pos + 8;
            data_len = len;
            break;
        }
        pos += 8 + len + (len & 1);
    }
    if (!data_off || (ch != 1 && ch != 2) || (bits != 8 && bits != 16) || rate < 4000 || rate > 96000)
    {
        f_close(&f);
        return -3;
    }
    is_open = 1;
    start_frame = 0;
    jo_sprintf(info, "%u HZ %s %u BIT", rate, ch == 2 ? "STEREO" : "MONO", bits);
    return 0;
}

void wav_close(void)
{
    if (playing)
        wav_stop();
    if (is_open)
        f_close(&f);
    is_open = 0;
}

int wav_is_open(void) { return is_open; }
int wav_is_playing(void) { return playing; }
const char *wav_info(void) { return is_open ? info : ""; }

unsigned int wav_length_s(void)
{
    return is_open ? data_len / block / rate : 0;
}

unsigned int wav_position_s(void)
{
    unsigned int now;

    if (!is_open)
        return 0;
    if (!playing)
        return start_frame / rate;
    now = start_frame + played_frames();
    return now / rate;
}

void wav_play(void)
{
    if (!is_open || playing)
        return;
    if (start_frame >= data_len / block)
        start_frame = 0;
    sound_cpu_off();
    key(0);
    f_lseek(&f, data_off + start_frame * block);
    fed = start_frame;
    feed_half(0);
    feed_half(1);
    refills = 0;
    voice_setup();
    key(1);
    start_us = saroo_time_us();
    playing = 1;
}

void wav_pause(void)                                /* stops, keeping the position */
{
    if (!playing)
        return;
    start_frame += played_frames();
    key(0);
    playing = 0;
}

void wav_stop(void)
{
    if (playing)
        key(0);
    playing = 0;
    start_frame = 0;
}

/* call every frame: refills the half that has just finished playing */
void wav_step(void)
{
    unsigned int played;

    if (!playing)
        return;
    played = played_frames();
    if (start_frame + played >= data_len / block)
    {
        wav_stop();
        return;
    }
    while (played >= (refills + 1) * WAV_HALF)      /* half (refills & 1) is done: its next frames */
    {
        feed_half((int)(refills & 1));
        ++refills;
    }
}
