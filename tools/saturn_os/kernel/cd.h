/* Saturn OS: CD block driver (public domain) */
#ifndef SATURN_OS_CD_H
#define SATURN_OS_CD_H

/* TOC: 99 track entries, then first track, last track, lead-out; each word
   = control/ADR (top byte) << 24 | FAD (24 bits); 0xFFFFFFFF = no track */
#define CD_TOC_WORDS    102
#define CD_TOC_FIRST    99
#define CD_TOC_LAST     100
#define CD_TOC_LEADOUT  101
#define CD_FAD(w)       ((int)((w) & 0x00FFFFFFu))
#define CD_IS_DATA(w)   (((w) >> 24) & 0x40)

/* status codes (cd_status) */
#define CD_BUSY     0
#define CD_PAUSE    1
#define CD_STANDBY  2
#define CD_PLAY     3
#define CD_SEEK     4
#define CD_SCAN     5
#define CD_OPEN     6
#define CD_NODISC   7
#define CD_RETRY    8
#define CD_ERROR    9
#define CD_FATAL    10

int  cd_status(int *status, int *track, int *fad);
int  cd_init(void);
int  cd_toc(unsigned int *toc);
int  cd_play(int start_fad, int end_fad);
int  cd_pause(void);
int  cd_resume(void);
int  cd_stop(void);
void cd_sound_on(void);

#endif
