/*
 * Saturn OS: the sound service (public domain).
 *
 * jo engine's 68000 sound driver (JO_COMPILE_WITH_AUDIO_DRIVER_MODULE) owns
 * the SCSP from start-up: the WAV player streams through it (wav.c) and the
 * interface sounds are its tones, made by the SCSP with no sample. The tracker
 * and the MIDI player drive the slots from the SH-2 with the 68000 off: they
 * borrow the chip (snd_borrow) and give it back when they close (snd_return),
 * which starts jo's driver again (jo_audio_init(): the 68000 program, the
 * slots keyed off).
 */
#include <jo/jo.h>
#include "snd.h"

#define UI_CHANNEL  12                              /* jo channel of the interface sounds */
#define SMPC_COM    (*(volatile unsigned char *)0x2010001Fu)
#define SMPC_SF     (*(volatile unsigned char *)0x20100063u)

static int          owned = 1, sounds = 1;          /* jo_core_init() started the driver */

/* jo's tone volume is in steps of 0.75 dB below full (TL = (127 - volume) x 2, 0.375 dB each): 112 is about
   -11 dB, 120 about -5 dB (56 and 80 were -53 and -35 dB: not heard) */

/* the click of a button or a menu item: a short high sine */
static const jo_audio_tone click_tone = { 1600, 0, 0, 40, 112, 0, 0, 0, 4, 0, 0, JoToneSine };

/* a requester: two notes, a fourth apart, with a little FM for a bell */
static const jo_audio_note chime_notes[2] =
{
    { 0,  { 880,  0, 0, 260, 120, 0, 0, 12, 14, 0, 0, JoToneSine } },
    { 90, { 1175, 0, 0, 420, 120, 0, 0, 12, 14, 0, 0, JoToneSine } },
};

void snd_init(int sounds_on)
{
    owned = 1;
    sounds = sounds_on;
}

int snd_owned(void)
{
    return owned;
}

void snd_borrow(void)
{
    int c;

    if (!owned)
        return;
    jo_audio_stream_close();
    for (c = 0; c < JO_SOUND_MAX_CHANNEL; c++)
        jo_audio_stop_channel((unsigned char)c);
    owned = 0;                                      /* the player switches the 68000 off itself */
}

void snd_return(void)
{
    if (owned)
        return;
    jo_audio_init();                                /* the driver again; the slots keyed off */
    owned = 1;
}

void snd_off(void)
{
    int i;

    snd_borrow();
    for (i = 0; i < 100000 && (SMPC_SF & 1); i++)
        ;
    SMPC_SF = 1;
    SMPC_COM = 0x07;                                /* SNDOFF: the 68000 stops, as at power-on */
    for (i = 0; i < 100000 && (SMPC_SF & 1); i++)
        ;
}

void snd_set_sounds(int on)
{
    sounds = on;
    if (!on && owned)
        jo_audio_stop_channel(UI_CHANNEL);
}

void snd_click(void)
{
    if (!sounds || !owned)
        return;
    jo_audio_stop_channel(UI_CHANNEL);              /* (a tone doesn't start on a busy channel) */
    jo_audio_play_tone(&click_tone, UI_CHANNEL);
}

void snd_chime(void)
{
    if (!sounds || !owned)
        return;
    jo_audio_stop_channel(UI_CHANNEL);
    jo_audio_play_tune(chime_notes, 2, UI_CHANNEL);
}
