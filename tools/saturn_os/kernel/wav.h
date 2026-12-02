/* Saturn OS: WAV player (public domain) */
#ifndef SATURN_OS_WAV_H
#define SATURN_OS_WAV_H

#include <jo/jo.h>
#include "ff.h"

int          wav_open(const char *name);    /* 0, or < 0: not found / not a PCM WAV */
void         wav_close(void);
void         wav_play(void);
void         wav_pause(void);
void         wav_stop(void);
void         wav_step(void);                /* every frame */
int          wav_is_open(void);
int          wav_is_playing(void);
const char  *wav_info(void);
unsigned int wav_length_s(void);
unsigned int wav_position_s(void);

#endif
