/*******************************************************************
* SAROO-DevTest 1.4: tests saroo_dev.h 2 (SAROO phase 5) on hardware.
*
*  1. SAROO and its function table ('SR05' at 0x02000F40)
*  2. API level (1: saroo_logf, crash dumps, FRT left alone)
*  3. append a line to /SAROO/saroo.log
*  4. saroo_logf: a formatted line
*  5. write a 512 KB pattern from low work RAM to /SAROO/DEVTEST.BIN, timed
*  6. read it back, timed, and check every word
*  7. write 64 bytes at offset 1000 and read them back
*  8. read a missing file (must fail, not hang)
*  9. saroo_time_us: 60 vblanks in microseconds: 1001000 at 60 Hz, 1200000 at
*     50 Hz (VDP2 TVSTAT), within 3%
* 10. the SH-2 FRT: TCR set to a marker, a file read, TCR unchanged
* 11. cart RAM size (32 MB with AA24, else 16)
* 12. the results appended to the log
* START runs it again. C crashes the program on purpose (a misaligned read):
* the screen should turn red and /SAROO/saroo.log get a crash dump; then
* reset the console.
*
* Public domain. Uses tools/saroo_dev/saroo_dev.h.
*******************************************************************/
#include <jo/jo.h>
#include "saroo_dev.h"

#define BUF         ((unsigned int *)0x00200000u)  /* low work RAM, 1 MB, not used by this program */
#define BUF_BYTES   (512u * 1024u)
#define TEST_FILE   "/SAROO/DEVTEST.BIN"
#define SH2_TCR     (*(volatile unsigned char *)0xFFFFFE16u)  /* FRT timer control */
#define VDP2_TVSTAT (*(volatile unsigned short *)0x25F80004u) /* bit 0: 1 = PAL (50 Hz) */
#define NTESTS      12

enum { R_WAIT, R_PASS, R_FAIL };

static int          res[NTESTS];
static int          val[NTESTS];
static unsigned int write_ms, read_ms, runs, total_w_kbs, total_r_kbs, us_per_sec;
static char         line[96];

static const char *const names[NTESTS] =
{
    "SAROO + TABLE", "API LEVEL", "LOG APPEND", "LOGF", "WRITE 512KB", "READ + CHECK", "WRITE AT 1000",
    "MISSING FILE", "TIMER 60 FRAMES", "FRT LEFT ALONE", "CART RAM (MB)", "LOG RESULTS"
};

static int text_len(const char *s)
{
    int n = 0;

    while (s[n])
        ++n;
    return n;
}

static unsigned int pattern(unsigned int i, unsigned int seed)
{
    unsigned int v = i * 2654435761u + seed;
    return v ^ (v >> 13);
}

static unsigned int ms_since(unsigned int vbl)
{
    return (jo_core_get_vblank_count() - vbl) * 1000u / 60u;
}

static void set(int t, int pass, int v)
{
    res[t] = pass ? R_PASS : R_FAIL;
    val[t] = v;
}

static void run_tests(void)
{
    unsigned int    i, seed, vbl, bad;
    int             n;
    unsigned char   small[64];

    for (i = 0; i < NTESTS; i++)
    {
        res[i] = R_WAIT;
        val[i] = 0;
    }
    ++runs;
    seed = runs * 0x9E3779B9u;

    /* 1, 2 */
    if (!saroo_present())
    {
        set(0, 0, SAROO_ID == 0x5253u);
        return;
    }
    set(0, 1, (int)(SAROO_MAP & 7u));
    set(1, saroo_api_level() >= 1, saroo_api_level());

    /* 3, 4 */
    jo_sprintf(line, "SAROO-DevTest 1.4 run %u: start\n", runs);
    n = saroo_log(line);
    set(2, n == text_len(line), n);
    n = saroo_logf("  logf: %d %u %x %s %c %08x\n", -12, 34u, 0xBEEFu, "ok", 'Z', 0x1234u);
    set(3, n > 0, n);                       /* "  logf: -12 34 beef ok Z 00001234\n" = 35 */

    /* 5 */
    for (i = 0; i < BUF_BYTES / 4; i++)
        BUF[i] = pattern(i, seed);
    vbl = jo_core_get_vblank_count();
    n = saroo_write_file(TEST_FILE, BUF, BUF_BYTES);
    write_ms = ms_since(vbl);
    set(4, n == (int)BUF_BYTES, n);

    /* 6 */
    for (i = 0; i < BUF_BYTES / 4; i++)
        BUF[i] = 0;
    vbl = jo_core_get_vblank_count();
    n = saroo_read_file(TEST_FILE, 0, 0, BUF);
    read_ms = ms_since(vbl);
    bad = 0;
    for (i = 0; i < BUF_BYTES / 4; i++)
        if (BUF[i] != pattern(i, seed))
            ++bad;
    set(5, n == (int)BUF_BYTES && bad == 0, bad ? (int)bad : n);
    if (write_ms)
        total_w_kbs += (BUF_BYTES / 1024u) * 1000u / write_ms;
    if (read_ms)
        total_r_kbs += (BUF_BYTES / 1024u) * 1000u / read_ms;

    /* 7 */
    for (i = 0; i < 64; i++)
        small[i] = (unsigned char)(i ^ seed);
    n = saroo_write_at(TEST_FILE, 1000, small, 64);
    if (n == 64)
    {
        unsigned char back[64];

        n = saroo_read_file(TEST_FILE, 1000, 64, back);
        bad = 0;
        for (i = 0; i < 64; i++)
            if (back[i] != small[i])
                ++bad;
        set(6, n == 64 && bad == 0, bad ? (int)bad : n);
    }
    else
        set(6, 0, n);

    /* 8 */
    n = saroo_read_file("/SAROO/NO_SUCH_FILE.BIN", 0, 0, BUF);
    set(7, n < 0, n);

    /* 9: one second by the vblank count (NTSC 60 Hz) against the FPGA timer */
    {
        unsigned int t0, v0 = jo_core_get_vblank_count();

        while (jo_core_get_vblank_count() == v0)
            ;
        v0 = jo_core_get_vblank_count();
        t0 = saroo_time_us();
        while (jo_core_get_vblank_count() - v0 < 60u)
            ;
        us_per_sec = saroo_time_us() - t0;
        {
            const unsigned int expect = (VDP2_TVSTAT & 1u) ? 1200000u : 1001000u;

            set(8, us_per_sec > expect - expect / 33u && us_per_sec < expect + expect / 33u, (int)us_per_sec);
        }
    }

    /* 10: the SAROO must not reprogram the SH-2 FRT during a file call */
    {
        unsigned char old = SH2_TCR, after;

        SH2_TCR = (unsigned char)((old & 0xFCu) | 0x01u);   /* clock select bits: a marker */
        n = saroo_read_file(TEST_FILE, 0, 64, small);
        after = SH2_TCR;
        SH2_TCR = old;
        set(9, n == 64 && (after & 3u) == 1u, after & 3u);
    }

    /* 11 */
    n = saroo_cart_ram_mb();
    set(10, n == 16 || n == 32, n);

    /* 12 */
    n = saroo_logf("  write %u ms, read %u ms (512 KB), check %s, timer %u us/60 frames (%s), cart %d MB\n", write_ms, read_ms,
                   res[5] == R_PASS ? "ok" : "BAD", us_per_sec, (VDP2_TVSTAT & 1u) ? "50 Hz" : "60 Hz", val[10]);
    set(11, n > 0, n);
}

static void draw(void)
{
    int i;

    jo_set_printf_color_index(JO_COLOR_INDEX_White);
    jo_printf(1, 1, "SAROO-DEVTEST 1.4  %s    RUN %u", (VDP2_TVSTAT & 1u) ? "50HZ" : "60HZ", runs);
    for (i = 0; i < NTESTS; i++)
    {
        jo_printf_with_color(1, 3 + i, JO_COLOR_INDEX_White, "%2d %-15s", i + 1, names[i]);
        if (res[i] == R_PASS)
            jo_printf_with_color(20, 3 + i, JO_COLOR_INDEX_Green, "PASS %-10d", val[i]);
        else if (res[i] == R_FAIL)
            jo_printf_with_color(20, 3 + i, JO_COLOR_INDEX_Red, "FAIL %-10d", val[i]);
        else
            jo_printf_with_color(20, 3 + i, JO_COLOR_INDEX_White, "-                ");
    }
    jo_set_printf_color_index(JO_COLOR_INDEX_White);
    jo_printf(1, 16, "MAP %u  (2 = PHASE 4 LAYOUT)       ", val[0]);
    jo_printf(1, 17, "WRITE %5u MS  %4u KB/S       ", write_ms, write_ms ? (BUF_BYTES / 1024u) * 1000u / write_ms : 0u);
    jo_printf(1, 18, "READ  %5u MS  %4u KB/S       ", read_ms, read_ms ? (BUF_BYTES / 1024u) * 1000u / read_ms : 0u);
    if (runs)
        jo_printf(1, 19, "AVERAGE W %4u  R %4u KB/S      ", total_w_kbs / runs, total_r_kbs / runs);
    jo_printf(1, 21, "LOG: /SAROO/SAROO.LOG");
    jo_printf(1, 23, "START: RUN AGAIN");
    jo_printf_with_color(1, 24, JO_COLOR_INDEX_Yellow, "C: CRASH ON PURPOSE (TEST DUMP)");
}

static void step(void)
{
    if (jo_is_pad1_key_down(JO_KEY_START))
    {
        run_tests();
        jo_clear_screen();
    }
    if (jo_is_pad1_key_down(JO_KEY_C))
    {
        unsigned int odd = 0x06040002u + (runs & 0u);   /* not 4-byte aligned, known only at run time */
        unsigned int v;

        {
            unsigned int vbr;
            volatile unsigned int *vec;

            __asm__ volatile ("stc vbr, %0" : "=r" (vbr));
            vec = (volatile unsigned int *)vbr;
            /* the SAROO's handlers live in its resident code at 0x04xxxxxx */
            saroo_logf("SAROO-DevTest 1.4: VBR %08x, vectors 4 %08x 6 %08x 9 %08x 10 %08x\n",
                       vbr, vec[4], vec[6], vec[9], vec[10]);
        }
        saroo_log("SAROO-DevTest 1.4: crashing on purpose (mov.l from 06040002)\n");
        /* 1.2: a real 32-bit load; 1.1's C read was split into two 16-bit
           reads by the compiler, so nothing crashed */
        __asm__ volatile ("mov.l @%1, %0" : "=r" (v) : "r" (odd) : "memory");
        val[0] = (int)v;                    /* not reached: CPU address error -> SAROO crash dump */
    }
}

void jo_main(void)
{
    jo_core_init(JO_COLOR_Black);
    run_tests();
    jo_core_add_callback(step);
    jo_core_add_callback(draw);
    jo_core_run();
}
