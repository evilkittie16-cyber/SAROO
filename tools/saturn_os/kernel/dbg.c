/*
 * Saturn OS: the game debugger (public domain).
 *
 * The debugger itself is a separate program (tools/saturn_os/debug), built
 * into this file as dbgmon.h. Before a game boots with the debugger on, it is
 * copied to CS0 cart RAM at 0x22360000 (past the icon cache, below the
 * restart copy; games that use a RAM cart start at 0x22400000). The SAROO
 * firmware (API level 5) finds its header just before the game starts and
 * calls it. The header's magic is written last, and cleared when the
 * debugger is off, so a half-copied or old debugger never runs.
 *
 * At each stop the debugger leaves the CPU state at 0x223BF000; the OS turns
 * it into DEBUG.LOG at its next start (after the reset that ends the game).
 */
#include <jo/jo.h>
#include "dbg.h"
#include "dbgmon.h"

#define DBG_BASE    0x22360000u
#define DBG_MAGIC   0x53444247u                     /* 'SDBG' */
#define SNAP_BASE   0x223BF000u
#define SNAP_MAGIC  0x534E4150u                     /* 'SNAP' */

void dbg_install(const char *game, int break_at_start, int load_slot)
{
    volatile unsigned int *dst = (volatile unsigned int *)DBG_BASE;
    const unsigned int *src = (const unsigned int *)dbgmon_bin;
    volatile char *name = (volatile char *)(DBG_BASE + 0x10);
    unsigned int i;

    dst[0] = 0;
    for (i = 1; i < (DBGMON_SIZE + 3) / 4; i++)
        dst[i] = src[i];
    dst[3] = (break_at_start ? 1u : 0u) |           /* flags: 1 break at start, bits 8-11 slot to load (1-4) */
             ((load_slot >= 1 && load_slot <= 4) ? (unsigned int)load_slot << 8 : 0u);
    for (i = 0; i < 31 && game[i]; i++)
        name[i] = game[i];
    for (; i < 32; i++)
        name[i] = 0;
    dst[0] = DBG_MAGIC;
}

void dbg_clear(void)
{
    *(volatile unsigned int *)DBG_BASE = 0;
}

static char *put_hex(char *p, unsigned int v)
{
    int i;

    for (i = 7; i >= 0; i--)
        *p++ = "0123456789ABCDEF"[(v >> (i * 4)) & 15];
    return p;
}

int dbg_last_stop(char *buf, int size)
{
    static const char *const names[23] =
    {
        "R0", "R1", "R2", "R3", "R4", "R5", "R6", "R7", "R8", "R9", "R10", "R11", "R12", "R13", "R14", "R15",
        "PC", "SR", "PR", "GBR", "VBR", "MACH", "MACL"
    };
    volatile unsigned int *s = (volatile unsigned int *)SNAP_BASE;
    const volatile char *why = (const volatile char *)(SNAP_BASE + 8 + 24 * 4);
    const volatile char *game = why + 20;
    char *p = buf;
    int  i;

    if (s[0] != SNAP_MAGIC || size < 4096)
        return 0;
    s[0] = 0;                                       /* written once */
    p += jo_sprintf(p, "SATURN OS DEBUGGER: LAST STOP\r\n\r\nGAME     ");
    for (i = 0; i < 31 && game[i]; i++)
        *p++ = game[i];
    p += jo_sprintf(p, "\r\nSTOPPED  ");
    for (i = 0; i < 19 && why[i]; i++)
        *p++ = why[i];
    p += jo_sprintf(p, "\r\nSTOPS    %u\r\n\r\n", s[1]);
    for (i = 0; i < 23; i++)                        /* the frame: R0-R15, PC SR PR GBR VBR MACH MACL */
    {
        const char *n = names[i];
        int k = 0;

        while (n[k])
            *p++ = n[k++];
        for (; k < 5; k++)
            *p++ = ' ';
        p = put_hex(p, s[2 + i]);
        p += jo_sprintf(p, (i % 4 == 3 || i == 22) ? "\r\n" : "   ");
    }
    /* after the frame (24 words) and the two names (52 bytes): lines, clock */
    p += jo_sprintf(p, "\r\nSCREEN   CLOCK %u, LINE AT VBLANK %u\r\n", s[2 + 24 + 14], s[2 + 24 + 13]);
    /* then: VDP2 registers read back (1/0), and the 0x90 VDP2 registers as read at the stop */
    p += jo_sprintf(p, "\r\nVDP2 REGISTERS READ BACK: %s\r\n", s[2 + 24 + 15] ? "YES: RESTORED ON RUN" : "NO");
    /* after the 0x90 registers (72 words): where the game's own copy of them was found */
    if (s[2 + 24 + 16 + 72])
        p += jo_sprintf(p, "GAME'S COPY OF THEM AT %08X: USED FOR THE ONES THAT DON'T READ BACK, RESTORED ON RUN\r\n", s[2 + 24 + 16 + 72]);
    else if (!s[2 + 24 + 15])
        p += jo_sprintf(p, "NO COPY OF THEM FOUND IN WORK RAM\r\n");
    /* then: the registers the game was seen writing (these beat the copy), and its writes */
    p += jo_sprintf(p, "RECORDED FROM THE GAME'S WRITES (THE OLD WAYS, NOT THE CAPTURE): %u REGISTERS, %u WRITES\r\n",
                    s[2 + 24 + 16 + 72 + 1], s[2 + 24 + 16 + 72 + 2]);
    /* then: where the first traps landed (bit 0 set: the store behind it was found) */
    if (s[2 + 24 + 16 + 72 + 3])
    {
        p += jo_sprintf(p, "TRAPS AT (+: STORE FOUND)");
        for (i = 0; i < 8 && s[2 + 24 + 16 + 72 + 3 + i]; i++)
            p += jo_sprintf(p, " %08X%c", s[2 + 24 + 16 + 72 + 3 + i] & ~1u, (s[2 + 24 + 16 + 72 + 3 + i] & 1) ? '+' : '-');
        p += jo_sprintf(p, "\r\n");
    }
    if (s[2 + 24 + 16 + 72 + 11] == 0x06000840u)
        p += jo_sprintf(p, "GAME'S VBLANK HANDLER: THROUGH THE BIOS (06000840), ITS LEVEL TABLE SET TO 14\r\n");
    else if (s[2 + 24 + 16 + 72 + 11])
        p += jo_sprintf(p, "GAME'S VBLANK HANDLER %08X: RUN AT LEVEL 14 SO ITS WRITES CAN BE TRAPPED\r\n", s[2 + 24 + 16 + 72 + 11]);
    /* then: the debugger screen's registers, how their values were known (put back when the game runs on) */
    {
        const volatile unsigned int *q = s + 2 + 24 + 16 + 72 + 12;
        const volatile unsigned short *g = (const volatile unsigned short *)(q + 3);
        const volatile unsigned short *l = g + 16;

        p += jo_sprintf(p, "SCREEN'S REGISTERS PUT BACK: %u RECORDED, %u FROM THE GAME'S RAM, %u GUESSED\r\n", q[0], q[1], q[2]);
        if (q[2])
        {
            p += jo_sprintf(p, "GUESSED (FROM THE COPY):");
            for (i = 0; i < 16 && g[i]; i++)
                p += jo_sprintf(p, " %03X", g[i]);
            p += jo_sprintf(p, "\r\n");
        }
        if (l[0])
        {
            p += jo_sprintf(p, "LEFT AS THE GAME HAD THEM (NOT KNOWN):");
            for (i = 0; i < 16 && l[i]; i++)
                p += jo_sprintf(p, " %03X", l[i]);
            p += jo_sprintf(p, "\r\n");
        }
        /* after them: the traps in the game's VBLANK handler */
        p += jo_sprintf(p, "VBLANK HANDLER: %u TRAPS (%u NEW PLACES), %u CUT SHORT, %u TIMES LEFT ALONE 64 FRAMES, %u VBLANKS WAITED\r\n",
                        q[19], q[20], q[21], q[22], q[23]);
        p += jo_sprintf(p, "AT THE STOP: SCU INTERRUPTS WAITING %08X, SMPC %s\r\n", q[24], q[25] ? "BUSY (THE GAME'S PAD READ)" : "IDLE");
        if (q[26])                                  /* reset button: where the game was when its VBLANK came */
        {
            const volatile unsigned short *c = (const volatile unsigned short *)(q + 28);

            p += jo_sprintf(p, "GAME WAS AT %08X (SR %08X) WHEN ITS VBLANK CAME, CODE FROM %08X:\r\n", q[26], q[27], q[26] - 16);
            for (i = 0; i < 24; i++)
                p += jo_sprintf(p, (i % 8 == 7) ? " %04X\r\n" : " %04X", c[i]);
        }
        /* after the code (12 words): the CPU's DMA channels, DMAOR, the SCU's DSTA and PPAF */
        p += jo_sprintf(p, "CPU DMA 0: SAR %08X DAR %08X TCR %08X CHCR %08X\r\n", q[40], q[41], q[42], q[43]);
        p += jo_sprintf(p, "CPU DMA 1: SAR %08X DAR %08X TCR %08X CHCR %08X\r\n", q[44], q[45], q[46], q[47]);
        p += jo_sprintf(p, "DMAOR %08X (NMIF %u, AE %u), SCU DSTA %08X, SCU DSP PPAF %08X\r\n",
                        q[48], (q[48] >> 1) & 1, (q[48] >> 2) & 1, q[49], q[50]);
        /* after them: the last state load's slave job, the slave's mailbox and stack at the stop */
        {
            static const char *const res[4] = { "NO LOAD THIS GAME", "NONE FOUND", "STARTED", "DIDN'T START" };

            p += jo_sprintf(p, "SLAVE JOB AT THE LAST LOAD: %s, FUNCTION %08X, MAILBOX %08X, WAITED %u (OF 200), SLAVE RESTARTED %u MORE TIMES; MAILBOX NOW %08X\r\n",
                            res[q[51] & 3], q[52], q[53], q[54] & 0xFFF, q[54] >> 24, q[55]);
            p += jo_sprintf(p, "SLAVE STACK 06000FC0:");
            for (i = 0; i < 16; i++)
                p += jo_sprintf(p, (i == 8) ? "\r\n                     %08X" : " %08X", q[59 + i]);
            p += jo_sprintf(p, "\r\n");
        }
        /* after them: the trap count (phase A: every CPU write to the VDP2, SCU, VDP1 registers from the game's start) */
        {
            const volatile unsigned int *m = q + 75;
            static const char *const blk[4] = { "VDP2", "SCU ", "VDP1", "?   " };
            static const char *const how[4] = { "-     ", "LEARNT", "FULL  ", "NONE  " };   /* 0.95: the capture there */
            static const unsigned int div[4] = { 8, 32, 128, 8 };
            unsigned int d = div[m[10] & 3], n = m[0] - m[1] + 1, tr = m[2] + m[3] + m[4] + m[5];
            unsigned int avg = n && (m[13] & 2) ? (unsigned int)((unsigned long long)tr * 100u / n) : 0;

            p += jo_sprintf(p, "\r\nTRAP COST (EVERY CPU WRITE TO THE %s REGISTERS, COUNTED FROM THE GAME'S START): %s\r\n",
                            (m[13] & 16) ? "VDP2" : "VDP2, SCU AND VDP1",       /* 0.97: VDP2's only */
                            !(m[13] & 2) ? "NO TRAPS" : (m[13] & 1) ? "ON AT THE STOP" : "PAUSED AT THE STOP");
            if (m[13] & 2)
            {
                p += jo_sprintf(p, "FRAMES %u (FIRST TRAP AT %u OF %u), TRAPS %u: VDP2 %u, SCU %u, VDP1 %u, BLOCK NOT KNOWN %u\r\n",
                                n, m[1], m[0], tr, m[2], m[3], m[4], m[5]);
                p += jo_sprintf(p, "PER FRAME: AVERAGE %u.%02u, MOST %u (FRAME %u); %u TRAPS CAME RIGHT AFTER ANOTHER (NO MATCH FLAG)\r\n",
                                avg / 100, avg % 100, m[6], m[7], m[86]);
                p += jo_sprintf(p, "FRAMES BY TRAPS: NONE %u, 1-7 %u, 8-15 %u, 16-31 %u, 32-63 %u, 64-127 %u, 128-255 %u, 256+ %u\r\n",
                                n > m[11] ? n - m[11] : 0, m[15], m[16], m[17], m[18], m[19], m[20], m[21]);
                if (m[13] & 4)                      /* 0.93: the assembly fast path, no loop skipped */
                {
                    unsigned int full = q[172 + 5], old = tr > m[90] + full ? tr - m[90] - full : 0;
                    unsigned int timed = (m[13] & 8) ? m[87] : old;     /* (0.95 counts them; before, the full entry's
                                                                           traps were in the count, never timed) */
                    unsigned int ns = timed ? (unsigned int)((unsigned long long)m[9] * 8000u / 27u / timed) : 0;

                    p += jo_sprintf(p, "FAST PATH (ASSEMBLY, EVERY WRITE ONE TRAP, NO LOOP SKIPPED). TIME FROM ITS FIRST FRC READ TO THE SECOND:\r\n"
                                       "%u CLOCK/8 FRT TICKS IN ALL, %u TRAPS TIMED (%u DROPPED: THE FRT CLEARED MEANWHILE; THE FULL ENTRY'S NOT\r\n"
                                       "TIMED): ABOUT %u.%02u US A TRAP; MOST IN ONE FRAME %u TICKS, ABOUT %u US OF A 16683 US FRAME. A LOWER BOUND:\r\n"
                                       "ABOUT 100 INSTRUCTIONS AROUND THE TIMED PART (REGISTER SAVES AND RESTORES, THE TIMING ITSELF) AND THE CPU'S\r\n"
                                       "OWN EXCEPTION ENTRY AND RTE NOT INCLUDED (THE FRT IS AT CLOCK/%u NOW)\r\n",
                                    m[9], timed, m[90], ns / 1000, ns % 1000 / 10, m[8], m[8] * 8 / 27, d);
                    if (m[13] & 64)                 /* 0.99: each trap kind timed (m[88-89], slave[5-7], snap_t.tk) */
                    {
                        unsigned int nk[4], tk[4], us[4], j;

                        nk[0] = timed; tk[0] = m[9];                    /* the fast path (copy loops' first words too) */
                        nk[1] = m[88]; tk[1] = m[89];                   /* copy-loop exits (also in MOST IN ONE FRAME) */
                        nk[2] = q[56]; tk[2] = q[57];                   /* full entries (mon_main only) */
                        nk[3] = q[58]; tk[3] = q[256];                  /* store breakpoint hits (mon_main only) */
                        for (j = 0; j < 4; j++)
                            us[j] = nk[j] ? (unsigned int)((unsigned long long)tk[j] * 8u / 27u / nk[j]) : 0;
                        p += jo_sprintf(p, "TIME BY TRAP KIND (ABOUT US EACH; ALL TICKS, US IN ALL): FAST PATH %u TRAPS, %u US (%u, %u US);\r\n"
                                           "COPY-LOOP EXITS %u, %u US (%u, %u US); FULL ENTRIES %u, %u US (%u, %u US); STORE BREAKPOINT HITS\r\n"
                                           "%u, %u US (%u, %u US); FULL ENTRIES AND HITS NOT TIMED %u (0x1000 TICKS OR MORE). THE LAST TWO\r\n"
                                           "TIMED IN MON_MAIN ONLY (ITS ENTRY'S AND WAY OUT'S ASSEMBLY NOT IN IT)\r\n",
                                        nk[0], us[0], tk[0], (unsigned int)((unsigned long long)tk[0] * 8u / 27u),
                                        nk[1], us[1], tk[1], (unsigned int)((unsigned long long)tk[1] * 8u / 27u),
                                        nk[2], us[2], tk[2], (unsigned int)((unsigned long long)tk[2] * 8u / 27u),
                                        nk[3], us[3], tk[3], (unsigned int)((unsigned long long)tk[3] * 8u / 27u), q[257]);
                        if (m[13] & 128)            /* 1.00: snap_t.fast, after cap_diff (60) */
                        {
                            const volatile unsigned int *fs = q + 240;

                            p += jo_sprintf(p, "1.00: STORE BREAKPOINT HITS ON THE FAST WAY (NOT THE FULL ENTRY; ITS FIRST HIT EACH THE FULL\r\n"
                                               "ENTRY'S, ABOVE) %u, %u US EACH (%u TICKS, %u US IN ALL; ITS C ONLY), NOT TIMED %u. PLACES LEARNT WITH\r\n"
                                               "THEIR STORE IN A CALL'S DELAY SLOT (THE FAST PATH TAKES THEIR TRAPS) %u\r\n",
                                            fs[0], fs[0] ? (unsigned int)((unsigned long long)fs[1] * 8u / 27u / fs[0]) : 0, fs[1],
                                            (unsigned int)((unsigned long long)fs[1] * 8u / 27u), fs[2], fs[3]);
                        }
                    }
                }
                else
                {
                    p += jo_sprintf(p, "COPY LOOPS SKIPPED (2 TRAPS INSTEAD OF ONE A WORD): %u, THEIR ENDS SEEN %u%s\r\n",
                                    m[87], m[88], m[89] ? ", ONE WAITED FOR AT THE STOP" : "");
                    p += jo_sprintf(p, "TIME IN THE COUNTING CODE: %u CLOCK/8 FRT TICKS IN ALL, MOST IN ONE FRAME %u (ABOUT %u US OF A 16683 US FRAME;\r\n"
                                       "THE ENTRY AND EXIT ADD ABOUT 4 US A TRAP: THE BUSIEST FRAME ABOUT %u US; THE FRT IS AT CLOCK/%u NOW)\r\n",
                                    m[9], m[8], m[8] * 8 / 27, m[8] * 8 / 27 + m[6] * 4, d);
                }
                if (m[13] & 8)                      /* 0.95: the capture at each place */
                    p += jo_sprintf(p, "PLACES (PC, THE CAPTURE THERE, TRAPS; LEARNT: THE FAST PATH RECORDS IT, FULL: THE FULL ENTRY EACH\r\n"
                                       "TIME, NONE: NO STORE NEAR, COUNTED ONLY, -: NOT KEPT), %u TRAPS AT THE OTHER PLACES:\r\n", m[12]);
                else
                    p += jo_sprintf(p, "PLACES (PC BLOCK TRAPS), %u TRAPS ELSEWHERE:\r\n", m[12]);
                for (i = 0; i < 32 && m[22 + i]; i++)
                    p += jo_sprintf(p, (i % 4 == 3) ? " %08X %s %u\r\n" : " %08X %s %u,",
                                    m[22 + i], (m[13] & 8) ? how[m[54 + i] >> 30] : blk[m[54 + i] >> 30], m[54 + i] & 0x3FFFFFFFu);
                if (i % 4)
                    p += jo_sprintf(p, "\r\n");
            }
        }
        /* after it: the capture (step 2, 0.94): the VDP2 registers' shadow */
        if (q[75 + 13] & 4)
        {
            const volatile unsigned int *w = q + 167, *n = q + 172, *df = q + 180, *x = q + 244;
            const volatile unsigned short *v = (const volatile unsigned short *)(SNAP_BASE + (2 + 24 + 16) * 4);
            unsigned int nw = 0, k;

            for (k = 0; k < 0x90; k++)
                nw += (w[k >> 5] >> (k & 31)) & 1;
            p += jo_sprintf(p, "\r\nCAPTURE (EVERY VDP2 REGISTER WRITE FROM THE GAME'S START, INTO A SHADOW): %u OF 144 REGISTERS WRITTEN,\r\n"
                               "%u PUT BACK FROM IT AT THIS STOP\r\n", nw, n[7]);
            if (q[75 + 13] & 8)                     /* 0.95 */
            {
                p += jo_sprintf(p, "WRITES RECORDED BY THE FAST PATH %u, ITS WRITES TO THE OTHER BLOCKS (SCU, VDP1) %u, TIMES A PLACE\r\n"
                                   "WAS LEARNT %u, LEARNS REFUSED %u (THE SLOT ANOTHER PLACE'S, IN USE),\r\n"
                                   "TRAPS SENT TO THE FULL ENTRY %u: VDP2 WRITES RECORDED THERE %u, TRAPS WITH A STORE NOT WORKED OUT %u\r\n"
                                   "(COUNTED; STORE BREAKPOINTS ON THE STORES WHERE THEY CAN GO), RECORDED AT STORE BREAKPOINTS %u,\r\n"
                                   "STORE BREAKPOINTS REFUSED %u (THE TABLE FULL); PAUSES %u (A STATE LOAD COUNTS AS ONE)\r\n",
                                n[0], n[1], n[2], x[5], n[5], x[4], n[3], n[4], x[2], n[6]);
                p += jo_sprintf(p, "TRAPS WITH NO STORE NEAR THAT WROTE A WATCHED ADDRESS %u: NOT RECORDED, COUNTED ONLY (HELD WHILE\r\n"
                                   "THE GAME MASKED INTERRUPTS, A STORE IN A DELAY SLOT ELSEWHERE, A LEARNT PLACE'S STORE THAT WROTE\r\n"
                                   "ELSEWHERE THAT TIME). HELD TRAPS SEEN AT THE FULL ENTRY OR AT A STOP %u (AFTER AN LDC TO SR OR A\r\n"
                                   "RETURN: ONLY STORES WORKED OUT FOR CERTAIN RECORDED). TRAPS THAT CAME INSIDE THE DEBUGGER'S OWN\r\n"
                                   "ENTRY %u (THEIR STORE RECORDED FROM ITS REGISTERS WHERE IT COULD BE WORKED OUT, ELSE COUNTED ABOVE)\r\n",
                                x[0], x[3], x[1]);
                p += jo_sprintf(p, "THE BIOS INTERRUPT DISPATCHER'S LAST IMS WRITE, ITS TRAP HELD TO THE PC THE INTERRUPT CAME AT: %u\r\n"
                                   "SKIPPED (TOLD BY ITS FRAME BELOW THE STACK POINTER; NOT IN THE TRAP COUNTS ABOVE); ITS CODE THE BIOS'S: %s\r\n",
                                x[6], x[7] ? "YES" : "NO (SUCH TRAPS TAKEN AS THE STORES THERE, OR COUNTED WITH NO STORE NEAR)");
                if (q[75 + 13] & 32)                /* 0.98: the copy-loop skip (snap_t.loop, after cap_x) */
                    p += jo_sprintf(p, "COPY LOOPS SKIPPED %u (CHANNEL B OFF FROM THE FIRST WORD'S TRAP TO THE LOOP'S EXIT, WHERE THE\r\n"
                                       "WORDS ARE READ FROM ITS SOURCE): WORDS PUT IN THE SHADOW AT THE EXITS %u, NOT WORKED OUT THERE %u,\r\n"
                                       "CUT SHORT %u (A VBLANK OR A STOP CAME FIRST; THESE TWO COUNTED AS PAUSES). NOT SEEN: ANOTHER\r\n"
                                       "INTERRUPT'S VDP2 WRITE WHILE A LOOP IS SKIPPED\r\n",
                                    x[9], x[10], x[11], x[8]);
                p += jo_sprintf(p, "SHADOW EXACT: %s (NO STORE NOT WORKED OUT, NONE WITH NO STORE NEAR, NO HELD TRAP, NO PAUSE;\r\n"
                                   "NOT SEEN: A JUMP WORKED OUT AT RUN TIME INTO THE CODE JUST BEFORE A TRAP, A GAME INTERRUPT\r\n"
                                   "HANDLER'S STORE JUST BEFORE ITS RTE, OR HELD UNTIL IT, WHOSE TRAP LANDS AT THE INTERRUPTED PC;\r\n"
                                   "WITH THE DISPATCHER'S CODE NOT THE BIOS'S, ITS HANDLER'S WRITE TO A REGISTER A STORE JUST BEFORE\r\n"
                                   "THAT PC WROTE)\r\n",
                                (n[3] || x[0] || x[3] || n[6]) ? "NO" : "YES");
            }
            else
                p += jo_sprintf(p, "WRITES RECORDED BY THE FAST PATH %u, ITS WRITES TO THE OTHER BLOCKS (SCU, VDP1) %u, PLACES LEARNT %u,\r\n"
                                   "TRAPS SENT TO THE FULL ENTRY %u, WRITES MISSED %u (STORE BREAKPOINTS PLANTED), RECORDED AT STORE\r\n"
                                   "BREAKPOINTS %u, PAUSES %u\r\n", n[0], n[1], n[2], n[5], n[3], n[4], n[6]);
            p += jo_sprintf(p, "WRITTEN (A BIT EACH, REGISTER 000 = BIT 0 OF THE FIRST): %08X %08X %08X %08X %08X\r\n",
                            w[0], w[1], w[2], w[3], w[4]);
            if (!df[0])
                p += jo_sprintf(p, "THE OLD WAYS (THE GAME'S COPY, ITS RAM, A GUESS, THE RESET BUTTON'S FRAMES: WITH THE CAPTURE ON\r\n"
                                   "ONLY THEIR STORE BREAKPOINTS) GAVE THE SAME VALUES\r\n");
            else
            {
                p += jo_sprintf(p, "DIFFERENT FROM THE OLD WAYS (THE GAME'S COPY, ITS RAM, A GUESS, THE RESET BUTTON'S FRAMES: WITH THE\r\n"
                                   "CAPTURE ON ONLY THEIR STORE BREAKPOINTS) (REGISTER: OLD -> SHADOW):\r\n");
                for (k = 0; k < ((q[75 + 13] & 128) ? 60u : 64u) && df[k]; k++)    /* (1.00: 60, snap_t.fast after) */
                {
                    unsigned int off = (df[k] >> 16) & 0x1FF;

                    p += jo_sprintf(p, (k % 6 == 5) ? " %03X: %04X->%04X\r\n" : " %03X: %04X->%04X,",
                                    off, df[k] & 0xFFFF, v[off / 2]);
                }
                if (k % 6)
                    p += jo_sprintf(p, "\r\n");
            }
        }
    }
    p += jo_sprintf(p, "VDP2 REGISTERS AS PUT BACK (READ, RECORDED, FROM RAM OR THE COPY)\r\n");
    {
        const volatile unsigned short *v = (const volatile unsigned short *)(SNAP_BASE + (2 + 24 + 16) * 4);
        int r, k;

        for (r = 0; r < 0x90 / 8; r++)
        {
            p += jo_sprintf(p, "%03X ", r * 16);
            for (k = 0; k < 8; k++)
                p += jo_sprintf(p, " %04X", v[r * 8 + k]);
            p += jo_sprintf(p, "\r\n");
        }
    }
    *p = 0;
    return (int)(p - buf);
}
