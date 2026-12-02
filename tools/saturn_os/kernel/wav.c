/*
 * Saturn OS: WAV player (public domain).
 *
 * Plays a PCM WAV file (8 or 16 bits, mono or stereo, 4000 to 88200 Hz) from
 * the hard disk through jo engine's audio stream: the 68000 sound driver plays
 * a ring of samples in sound RAM and counts what it played, so the timing
 * comes from the sound CPU, not from the frames. Every frame the free room of
 * the ring is filled from the file. WAV is little-endian and interleaved, the
 * stream wants big-endian 16-bit (or signed 8-bit) samples, the left channel's
 * then the right one's: the samples are converted on the way.
 */
#include "wav.h"
#include "snd.h"

#define RING        32768                           /* samples per channel in the stream's ring */
#define CHUNK       2048                            /* frames read and written at a time */
#define FEED        ((unsigned char *)0x00240000u)  /* low work RAM: one chunk of file data (<= 8 KB) */

#define BLOCK       4096                            /* the stream counts what it played in blocks of samples */

static FIL          f;
static int          is_open, playing, at_end;
static unsigned int ch, bits, rate, block, data_off, data_len;
static unsigned int start_frame, fed;               /* fed: frames given to the stream since it opened */
static unsigned int real_end;                       /* fed when the data ended: silence follows it */
static char         info[48];
static short        out16[CHUNK * 2];               /* one chunk, planar: left samples then right samples */

static unsigned int rd16(const unsigned char *p) { return p[0] | (p[1] << 8); }
static unsigned int rd32(const unsigned char *p) { return rd16(p) | (rd16(p + 2) << 16); }

static unsigned int total_frames(void) { return data_len / block; }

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
    if (!data_off || (ch != 1 && ch != 2) || (bits != 8 && bits != 16) || rate < 4000 || rate > 88200)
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
    return is_open ? total_frames() / rate : 0;
}

static unsigned int played_frames(void)
{
    unsigned int p = jo_audio_stream_played();

    return p < fed ? p : fed;
}

unsigned int wav_position_s(void)
{
    if (!is_open)
        return 0;
    return (start_frame + (playing ? played_frames() : 0)) / rate;
}

/* up to frames frames from the file into the stream; 0 at the end of the data */
static unsigned int feed(unsigned int frames)
{
    unsigned int left = total_frames() - (start_frame + fed), i;
    UINT got = 0;

    if (frames > left)
        frames = left;
    if (frames > CHUNK)
        frames = CHUNK;
    if (!frames || f_read(&f, FEED, frames * block, &got) != FR_OK)
        return 0;
    frames = got / block;
    for (i = 0; i < frames; i++)
    {
        const unsigned char *p = FEED + i * block;

        if (bits == 16)
        {
            out16[i] = (short)((p[1] << 8) | p[0]);                        /* little-endian in, big-endian out */
            if (ch == 2)
                out16[frames + i] = (short)((p[3] << 8) | p[2]);
        }
        else                                        /* 8 bits: unsigned in WAV, signed in the stream */
        {
            ((signed char *)out16)[i] = (signed char)(p[0] ^ 0x80);
            if (ch == 2)
                ((signed char *)out16)[frames + i] = (signed char)(p[1] ^ 0x80);
        }
    }
    if (frames && !jo_audio_stream_write(out16, frames))
        return 0;
    fed += frames;
    return frames;
}

/* the ring filled as far as there is room: the data, then silence to the
   end of its block and one block more (the ring loops: without it the old
   samples would play again before the stream closes) */
static void fill(void)
{
    unsigned int room = jo_audio_stream_room();

    while (room >= 256)
    {
        unsigned int n;

        if (!at_end)
        {
            n = feed(room);
            if (!n)
            {
                at_end = 1;
                real_end = fed;
                continue;
            }
        }
        else
        {
            unsigned int goal = (real_end + BLOCK - 1) / BLOCK * BLOCK + BLOCK;

            if (fed >= goal)
                break;
            n = goal - fed;
            if (n > room)
                n = room;
            if (n > CHUNK)
                n = CHUNK;
            jo_memset(out16, 0, sizeof(out16));
            if (!jo_audio_stream_write(out16, n))
                break;
            fed += n;
        }
        room = room > n ? room - n : 0;
    }
}

void wav_play(void)
{
    if (!is_open || playing)
        return;
    if (!snd_owned())                               /* (a player that borrowed the chip is closed first) */
        snd_return();
    if (start_frame >= total_frames())
        start_frame = 0;
    if (!jo_audio_stream_open(bits == 16 ? JoAudioStreamPcm16 : JoAudioStreamPcm8, (int)ch, (int)rate, RING))
        return;
    jo_audio_stream_set_volume(JO_MAX_AUDIO_VOLUME);
    f_lseek(&f, data_off + start_frame * block);
    fed = 0;
    at_end = 0;
    real_end = 0;
    fill();                                         /* the ring full before it starts */
    jo_audio_stream_play();
    playing = 1;
}

void wav_pause(void)                                /* stops, keeping the position */
{
    if (!playing)
        return;
    start_frame += played_frames();
    jo_audio_stream_close();
    playing = 0;
}

void wav_stop(void)
{
    if (playing)
        jo_audio_stream_close();
    playing = 0;
    start_frame = 0;
}

/* every frame: the ring topped up; at the end, stop once everything was played */
void wav_step(void)
{
    if (!playing)
        return;
    fill();
    if (at_end && played_frames() >= real_end)      /* the last real sample played; silence plays now */
        wav_stop();
}
