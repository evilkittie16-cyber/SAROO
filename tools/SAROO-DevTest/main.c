/*******************************************************************
* SAROO-DevTest 1.0: tests saroo_dev.h (SAROO phase 5) on hardware.
*
* 1. finds the SAROO and its function table ('SR05' at 0x02000F40)
* 2. appends a line to /SAROO/saroo.log
* 3. writes a 512 KB pattern from low work RAM to /SAROO/DEVTEST.BIN, timed
* 4. clears the buffer, reads the file back, timed, and checks every word
* 5. writes 64 bytes at offset 1000 of the file and reads them back
* 6. reads a file that isn't there (must fail, not hang)
* 7. appends the results to the log
* START runs it again (the speeds are averaged over the runs).
*
* Public domain. Uses tools/saroo_dev/saroo_dev.h.
*******************************************************************/
#include <jo/jo.h>
#include "saroo_dev.h"

#define BUF         ((unsigned int *)0x00200000u)  /* low work RAM, 1 MB, not used by this program */
#define BUF_BYTES   (512u * 1024u)
#define TEST_FILE   "/SAROO/DEVTEST.BIN"

enum { R_WAIT, R_PASS, R_FAIL, R_SKIP };

static int          res[7];
static int          val[7];
static unsigned int write_ms, read_ms, runs, total_w_kbs, total_r_kbs;
static char         line[96];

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

static void run_tests(void)
{
    unsigned int    i, seed, vbl, bad;
    int             n;
    unsigned char   small[64];

    for (i = 0; i < 7; i++)
    {
        res[i] = R_WAIT;
        val[i] = 0;
    }
    ++runs;
    seed = runs * 0x9E3779B9u;

    /* 1 */
    if (!saroo_present())
    {
        res[0] = R_FAIL;
        val[0] = (SAROO_ID == 0x5253u) ? 1 : 0;
        return;
    }
    res[0] = R_PASS;
    val[0] = (int)(SAROO_MAP & 7u);

    /* 2 */
    jo_sprintf(line, "SAROO-DevTest run %u: start\n", runs);
    n = saroo_log(line);
    res[1] = (n == text_len(line)) ? R_PASS : R_FAIL;
    val[1] = n;

    /* 3 */
    for (i = 0; i < BUF_BYTES / 4; i++)
        BUF[i] = pattern(i, seed);
    vbl = jo_core_get_vblank_count();
    n = saroo_write_file(TEST_FILE, BUF, BUF_BYTES);
    write_ms = ms_since(vbl);
    res[2] = (n == (int)BUF_BYTES) ? R_PASS : R_FAIL;
    val[2] = n;

    /* 4 */
    for (i = 0; i < BUF_BYTES / 4; i++)
        BUF[i] = 0;
    vbl = jo_core_get_vblank_count();
    n = saroo_read_file(TEST_FILE, 0, 0, BUF);
    read_ms = ms_since(vbl);
    bad = 0;
    for (i = 0; i < BUF_BYTES / 4; i++)
        if (BUF[i] != pattern(i, seed))
            ++bad;
    res[3] = (n == (int)BUF_BYTES && bad == 0) ? R_PASS : R_FAIL;
    val[3] = bad ? (int)bad : n;
    if (write_ms)
        total_w_kbs += (BUF_BYTES / 1024u) * 1000u / write_ms;
    if (read_ms)
        total_r_kbs += (BUF_BYTES / 1024u) * 1000u / read_ms;

    /* 5 */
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
        res[4] = (n == 64 && bad == 0) ? R_PASS : R_FAIL;
        val[4] = bad ? (int)bad : n;
    }
    else
    {
        res[4] = R_FAIL;
        val[4] = n;
    }

    /* 6 */
    n = saroo_read_file("/SAROO/NO_SUCH_FILE.BIN", 0, 0, BUF);
    res[5] = (n < 0) ? R_PASS : R_FAIL;
    val[5] = n;

    /* 7 */
    jo_sprintf(line, "  write %u ms, read %u ms (512 KB), check %s\n", write_ms, read_ms,
               res[3] == R_PASS ? "ok" : "BAD");
    n = saroo_log(line);
    res[6] = (n == text_len(line)) ? R_PASS : R_FAIL;
    val[6] = n;
}

static const char *const names[7] =
{
    "SAROO + TABLE", "LOG APPEND", "WRITE 512KB", "READ + CHECK", "WRITE AT 1000", "MISSING FILE", "LOG RESULTS"
};

static void draw(void)
{
    int i;

    jo_printf(1, 1, "SAROO-DEVTEST 1.0        RUN %u", runs);
    for (i = 0; i < 7; i++)
    {
        jo_printf(1, 3 + i, "%d %-15s", i + 1, names[i]);
        if (res[i] == R_PASS)
            jo_printf_with_color(19, 3 + i, JO_COLOR_INDEX_Green, "PASS %-10d", val[i]);
        else if (res[i] == R_FAIL)
            jo_printf_with_color(19, 3 + i, JO_COLOR_INDEX_Red, "FAIL %-10d", val[i]);
        else
            jo_printf(19, 3 + i, "-                ");
    }
    jo_printf(1, 11, "MAP %u  (2 = PHASE 4 LAYOUT)       ", val[0]);
    jo_printf(1, 13, "WRITE %5u MS  %4u KB/S       ", write_ms, write_ms ? (BUF_BYTES / 1024u) * 1000u / write_ms : 0u);
    jo_printf(1, 14, "READ  %5u MS  %4u KB/S       ", read_ms, read_ms ? (BUF_BYTES / 1024u) * 1000u / read_ms : 0u);
    if (runs)
        jo_printf(1, 15, "AVERAGE W %4u  R %4u KB/S      ", total_w_kbs / runs, total_r_kbs / runs);
    jo_printf(1, 17, "FILES: /SAROO/DEVTEST.BIN");
    jo_printf(1, 18, "       /SAROO/SAROO.LOG");
    jo_printf(1, 20, "START: RUN AGAIN");
}

static void step(void)
{
    if (jo_is_pad1_key_down(JO_KEY_START))
    {
        run_tests();
        jo_clear_screen();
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
