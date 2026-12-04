/* Saturn OS: the game debugger (public domain). See dbg.c. */
#ifndef DBG_H
#define DBG_H

void dbg_install(const char *game, int break_at_start, int load_slot);  /* before booting a game with the debugger on
                                                                       (load_slot 1-4: that save state loaded once
                                                                       the game is set up; 0: none) */
void dbg_clear(void);                                       /* no debugger for the next game */
int  dbg_last_stop(char *buf, int size);                    /* the last stop as text (DEBUG.LOG); 0: none */

#endif
