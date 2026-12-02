/*
 * Saturn OS: CD block driver for the CD player (public domain).
 * The same commands work on the SAROO's emulated drive and on the console's
 * own (select it with saroo_cd_select()). Based on the SAROO's cdblock.c.
 * The TOC is read 32 bits at a time from the data port, as the SAROO needs.
 */
#include "cd.h"

#define REG16(a)    (*(volatile unsigned short *)(a))
#define HIRQ        REG16(0x25890008)
#define CR1         REG16(0x25890018)
#define CR2         REG16(0x2589001c)
#define CR3         REG16(0x25890020)
#define CR4         REG16(0x25890024)
#define DPORT32     (*(volatile unsigned int *)0x25818000)

#define HIRQ_CMOK   0x0001
#define HIRQ_DRDY   0x0002
#define HIRQ_ESEL   0x0040

static int wait_hirq(int mask)
{
    int i;

    for (i = 0; i < 0x200000; i++)
        if (HIRQ & mask)
            return 0;
    return -3;
}

/* one command; resp gets CR1..CR4. 0, or < 0 (timeout, rejected, busy) */
static int cmd(int c1, int c2, int c3, int c4, int wait, unsigned short *resp)
{
    unsigned short r1;

    HIRQ = (unsigned short)~(wait | HIRQ_CMOK);
    CR1 = (unsigned short)c1;
    CR2 = (unsigned short)c2;
    CR3 = (unsigned short)c3;
    CR4 = (unsigned short)c4;
    if (wait_hirq(HIRQ_CMOK))
        return -3;
    r1 = CR1;
    if (resp)
    {
        resp[0] = r1;
        resp[1] = CR2;
        resp[2] = CR3;
        resp[3] = CR4;
    }
    if ((r1 >> 8) == 0xff)
        return -5;
    if ((r1 >> 8) & 0x80)
        return -6;
    if (wait && wait_hirq(wait))
        return -4;
    return 0;
}

int cd_status(int *status, int *track, int *fad)
{
    unsigned short r[4];
    int retv = cmd(0x0000, 0, 0, 0, 0, r);

    if (retv)
        return retv;
    if (status)
        *status = (r[0] >> 8) & 0x0f;
    if (track)
        *track = r[1] & 0xff;
    if (fad)
        *fad = ((r[2] & 0xff) << 16) | r[3];
    return 0;
}

int cd_init(void)
{
    unsigned short r[4];

    return cmd(0x0401, 0x0000, 0x0000, 0x040f, HIRQ_ESEL, r);  /* initialise, standby time default */
}

int cd_toc(unsigned int *toc)
{
    unsigned short r[4];
    int i, retv = cmd(0x0200, 0, 0, 0, HIRQ_DRDY, r);

    if (retv)
        return retv;
    for (i = 0; i < CD_TOC_WORDS; i++)
        toc[i] = DPORT32;
    cmd(0x0600, 0, 0, 0, 0, r);                     /* end transfer */
    HIRQ = (unsigned short)~HIRQ_DRDY;
    return 0;
}

int cd_play(int start_fad, int end_fad)
{
    unsigned short r[4];
    int range = end_fad - start_fad;

    return cmd(0x1080 | (start_fad >> 16), start_fad & 0xffff,
               0x0080 | (range >> 16), range & 0xffff, 0, r);   /* play by FAD, no repeat */
}

int cd_pause(void)
{
    unsigned short r[4];

    return cmd(0x11ff, 0xffff, 0x0000, 0x0000, 0, r);          /* seek to "here": pause */
}

int cd_resume(void)
{
    unsigned short r[4];

    return cmd(0x10ff, 0xffff, 0xffff, 0xffff, 0, r);          /* play from here, nothing changed */
}

int cd_stop(void)
{
    unsigned short r[4];

    return cmd(0x1100, 0x0000, 0x0000, 0x0000, 0, r);          /* seek to 0: stop */
}

/* CD audio through the sound chip: direct input level and the master volume
   (the SAROO menu sets the same at start-up) */
void cd_sound_on(void)
{
    *(volatile unsigned char *)0x25b00217 = 0xc0;
    *(volatile unsigned char *)0x25b00237 = 0xc0;
    *(volatile unsigned short *)0x25b00400 = 0x020f;
}
