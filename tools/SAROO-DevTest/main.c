/*******************************************************************
* SAROO-DevTest 1.7: tests saroo_dev.h 3 (SAROO phase 5.1) on hardware.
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
* 13. emulated hard disk: open /SAROO/DEVDISK.IMG (created, 1 MB, if missing)
* 14. write 64 sectors at a different place each run, read back, check
* 15. 32 single-sector writes (timed), read back in one call, check
* 16. writes and reads past the end of the image are refused
* 17. /SAROO/DISK.IMG if there is one (read only): its size in MB, and 8
*     sectors read at its start and at its end, timed (the end costs more:
*     the SAROO follows the file's cluster chain on every call)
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
#define NTESTS      17
#define DISK_FILE   "/SAROO/DEVDISK.IMG"
#define DISK_SECT   2048u                                  /* 1 MB */

enum { R_WAIT, R_PASS, R_FAIL, R_SKIP };

static int          res[NTESTS];
static int          val[NTESTS];
static unsigned int write_ms, read_ms, runs, total_w_kbs, total_r_kbs, us_per_sec;
static unsigned int disk_open_us, disk64_w_us, disk64_r_us, disk1_us, big_open_us, big_first_us, big_last_us;
static saroo_disk   hd;
static char         line[96];

static const char *const names[NTESTS] =
{
    "SAROO + TABLE", "API LEVEL", "LOG APPEND", "LOGF", "WRITE 512KB", "READ + CHECK", "WRITE AT 1000",
    "MISSING FILE", "TIMER 60 FRAMES", "FRT LEFT ALONE", "CART RAM (MB)", "LOG RESULTS",
    "DISK OPEN", "DISK 64 SECTORS", "DISK 32 x 1 SECT", "DISK BOUNDS", "DISK.IMG (MB)"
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
    jo_sprintf(line, "SAROO-DevTest 1.7 run %u: start\n", runs);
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

    /* 13: the emulated hard disk (an image file; created here, zeroed) */
    {
        unsigned int t0 = saroo_time_us();

        n = saroo_disk_open(&hd, DISK_FILE);
        if (n != (int)DISK_SECT)
        {
            for (i = 0; i < BUF_BYTES / 4; i++)
                BUF[i] = 0;
            n = saroo_disk_create(&hd, DISK_FILE, DISK_SECT, BUF, BUF_BYTES);
        }
        disk_open_us = saroo_time_us() - t0;
        set(12, n == (int)DISK_SECT, n);
    }

    /* 14: 64 sectors (32 KB) somewhere new each run */
    if (res[12] == R_PASS)
    {
        unsigned int lba = (runs * 397u) % (DISK_SECT - 64u), t0, w = 64u * 128u;

        for (i = 0; i < w; i++)
            BUF[i] = pattern(i + lba, seed ^ 0x55AA55AAu);
        t0 = saroo_time_us();
        n = saroo_disk_write(&hd, lba, 64, BUF);
        disk64_w_us = saroo_time_us() - t0;
        if (n == 64)
        {
            for (i = 0; i < w; i++)
                BUF[i] = 0;
            t0 = saroo_time_us();
            n = saroo_disk_read(&hd, lba, 64, BUF);
            disk64_r_us = saroo_time_us() - t0;
            bad = 0;
            for (i = 0; i < w; i++)
                if (BUF[i] != pattern(i + lba, seed ^ 0x55AA55AAu))
                    ++bad;
            set(13, n == 64 && bad == 0, bad ? (int)bad : (int)lba);
        }
        else
            set(13, 0, n);
    }

    /* 15: one sector per call, as an OS's small writes would be */
    if (res[12] == R_PASS)
    {
        unsigned int lba = DISK_SECT - 32u - (runs % 64u) * 8u, t0, s, ok = 1;

        t0 = saroo_time_us();
        for (s = 0; s < 32u && ok; s++)
        {
            for (i = 0; i < 128u; i++)
                BUF[i] = pattern(s * 128u + i, seed + 7u);
            ok = saroo_disk_write(&hd, lba + s, 1, BUF) == 1;
        }
        disk1_us = saroo_time_us() - t0;
        bad = 0;
        if (ok && saroo_disk_read(&hd, lba, 32, BUF) == 32)
        {
            for (i = 0; i < 32u * 128u; i++)
                if (BUF[i] != pattern(i, seed + 7u))
                    ++bad;
        }
        else
            ok = 0;
        set(14, ok && bad == 0, (ok && bad == 0) ? (int)(disk1_us / 1000u) : (int)bad);
    }

    /* 16: outside the image must fail (and not grow the file) */
    if (res[12] == R_PASS)
    {
        int a = saroo_disk_write(&hd, DISK_SECT - 1u, 2, BUF);
        int b = saroo_disk_read(&hd, DISK_SECT, 1, BUF);
        int c = saroo_disk_open(&hd, DISK_FILE);

        set(15, a < 0 && b < 0 && c == (int)DISK_SECT, c);
    }

    /* 17: the user's own image, read only */
    {
        saroo_disk  big;
        unsigned int t0 = saroo_time_us();

        n = saroo_disk_open(&big, "/SAROO/DISK.IMG");
        big_open_us = saroo_time_us() - t0;
        if (n <= 0)
        {
            res[16] = R_SKIP;
            big_first_us = big_last_us = 0;
        }
        else
        {
            int a, b;

            t0 = saroo_time_us();
            a = saroo_disk_read(&big, 0, 8, BUF);
            big_first_us = saroo_time_us() - t0;
            t0 = saroo_time_us();
            b = (big.sectors >= 8u) ? saroo_disk_read(&big, big.sectors - 8u, 8, BUF) : 8;
            big_last_us = saroo_time_us() - t0;
            set(16, a == 8 && b == 8, (int)(big.sectors / 2048u));
            saroo_logf("  DISK.IMG: %u sectors (%u MB), open %u us, 8 sectors at the start %u us, at the end %u us\n",
                       big.sectors, big.sectors / 2048u, big_open_us, big_first_us, big_last_us);
        }
    }
    /* 12 */
    n = saroo_logf("  write %u ms, read %u ms (512 KB), check %s, timer %u us/60 frames (%s), cart %d MB\n", write_ms, read_ms,
                   res[5] == R_PASS ? "ok" : "BAD", us_per_sec, (VDP2_TVSTAT & 1u) ? "50 Hz" : "60 Hz", val[10]);
    set(11, n > 0, n);
    saroo_logf("  disk: open %u us, 64 sectors write %u us read %u us, 32 x 1 sector writes %u us, %s\n",
               disk_open_us, disk64_w_us, disk64_r_us, disk1_us,
               (res[12] == R_PASS && res[13] == R_PASS && res[14] == R_PASS && res[15] == R_PASS) ? "ok" : "BAD");
}

static void draw(void)
{
    int i;

    jo_set_printf_color_index(JO_COLOR_INDEX_White);
    jo_printf(1, 1, "SAROO-DEVTEST 1.7  %s    RUN %u", (VDP2_TVSTAT & 1u) ? "50HZ" : "60HZ", runs);
    for (i = 0; i < NTESTS; i++)
    {
        jo_printf_with_color(1, 3 + i, JO_COLOR_INDEX_White, "%2d %-15s", i + 1, names[i]);
        if (res[i] == R_PASS)
            jo_printf_with_color(20, 3 + i, JO_COLOR_INDEX_Green, "PASS %-10d", val[i]);
        else if (res[i] == R_FAIL)
            jo_printf_with_color(20, 3 + i, JO_COLOR_INDEX_Red, "FAIL %-10d", val[i]);
        else if (res[i] == R_SKIP)
            jo_printf_with_color(20, 3 + i, JO_COLOR_INDEX_Yellow, "NONE (SKIPPED)   ");
        else
            jo_printf_with_color(20, 3 + i, JO_COLOR_INDEX_White, "-                ");
    }
    jo_set_printf_color_index(JO_COLOR_INDEX_White);
    jo_printf(1, 20, "IMG START %6u  END %6u US     ", big_first_us, big_last_us);
    jo_printf(1, 21, "FILE W %4u R %4u MS  %4u/%4u KB/S ", write_ms, read_ms, write_ms ? (BUF_BYTES / 1024u) * 1000u / write_ms : 0u,
              read_ms ? (BUF_BYTES / 1024u) * 1000u / read_ms : 0u);
    if (runs)
        jo_printf(1, 22, "AVERAGE W %4u  R %4u KB/S      ", total_w_kbs / runs, total_r_kbs / runs);
    jo_printf(1, 23, "DISK 32KB W %5u  R %5u US      ", disk64_w_us, disk64_r_us);
    jo_printf(1, 24, "DISK 1 SECTOR WRITE %5u US     ", disk1_us / 32u);
    jo_printf(1, 25, "LOG: /SAROO/SAROO.LOG");
    jo_printf(1, 26, "START: RUN AGAIN");
    jo_printf_with_color(1, 27, JO_COLOR_INDEX_Yellow, "C: CRASH ON PURPOSE (TEST DUMP)");}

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

        saroo_log("SAROO-DevTest 1.7: crashing on purpose (mov.l from 06040002)\n");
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
