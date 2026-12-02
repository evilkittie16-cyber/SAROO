/* Saturn OS: tracker music player, ProTracker MOD and Scream Tracker 3 S3M (public domain) */
#ifndef SATURN_OS_MOD_H
#define SATURN_OS_MOD_H

#include <jo/jo.h>
#include "ff.h"

int          mod_open(const char *name);    /* 0, or < 0: -1 can't read, -2 not a MOD/S3M, -3 too big, -4 no samples fit */
void         mod_close(void);
void         mod_play(void);
void         mod_pause(void);
void         mod_stop(void);
void         mod_step(void);                /* every frame */
int          mod_is_open(void);
int          mod_is_playing(void);
const char  *mod_info(void);                /* "S3M, 12 CHANNELS" */
const char  *mod_title(void);               /* the song name in the file */
unsigned int mod_position_s(void);
int          mod_order(void);               /* position in the order list */
int          mod_orders(void);
int          mod_row(void);

#endif
