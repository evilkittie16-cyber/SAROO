/* Saturn OS: the sound service (public domain) */
#ifndef SATURN_OS_SND_H
#define SATURN_OS_SND_H

/* jo engine's 68000 sound driver owns the SCSP. The WAV player streams through
   it and the interface sounds are its tones. The tracker and the MIDI player
   program the SCSP slots themselves (the 68000 off): they borrow the chip and
   give it back when they close, which starts jo's driver again. */

void snd_init(int sounds_on);                       /* after jo_core_init() */
void snd_borrow(void);                              /* a player takes the SCSP (sound RAM and slots) */
void snd_return(void);                              /* ...and gives it back */
int  snd_owned(void);                               /* 1 while jo's driver has the SCSP */
void snd_off(void);                                 /* before a game or the SAROO menu: the 68000 off, as at power-on */
void snd_set_sounds(int on);                        /* interface sounds on or off */

void snd_click(void);                               /* a button, a menu item */
void snd_chime(void);                               /* a requester opens */

#endif
