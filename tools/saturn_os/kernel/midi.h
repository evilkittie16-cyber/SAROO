/* Saturn OS: MIDI player (public domain) */
#ifndef SATURN_OS_MIDI_H
#define SATURN_OS_MIDI_H

#include <jo/jo.h>
#include "ff.h"

int          midi_open(const char *name);   /* 0, or < 0: -1 can't read, -2 SMPTE, -3 not a MIDI, -4 too big */
void         midi_close(void);
void         midi_play(void);
void         midi_pause(void);
void         midi_stop(void);
void         midi_step(void);               /* every frame */
int          midi_is_open(void);
int          midi_is_playing(void);
const char  *midi_info(void);
unsigned int midi_position_s(void);
const char  *midi_debug(void);              /* test builds */

#endif
