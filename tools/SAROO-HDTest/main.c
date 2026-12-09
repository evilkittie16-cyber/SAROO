/*******************************************************************
* SAROO-HDTest 2.4: tests the FPGA hard disk controller (saroo_dev.h 13,
* FPGA/HARD-DISK-PLAN.md) against the file calls, on /SAROO/DISK.VHD.
*
*  1. controller: HD_ID "HD" and the size the STM32 mapped (HD_SECT)
*  2. saroo_disk_open takes the fast path; the size matches the file's
*  3. 48 places across the whole disk, 16 sectors each: fast read = file read
*  4. the last sector is the VHD footer ("conectix")
*  5. times: 1, 16 and 64 sectors fast; 16 sectors by file call
*  6. writes, only in the unused gap before the partition (sectors 1024-1087,
*     checked against the partition table first), contents put back after:
*     fast write -> file read, file write -> fast read, 1-sector fast writes
*  7. the controller refuses sectors past the end and tagged counts over 15
*  8. with the console's own CD drive switched on: fast read still right
*  9. 3000 one-sector reads back to back with header 5's protocol (a FAIL is
*     the os128 fault: a stale "done" and the previous command's data)
* 10. the same with header 7's protocol (tag, read-back, trailer and sum):
*     must be 0 bad
* 11. write guard: a one-sector write in the gap whose trailer sum is wrong
*     must be refused (result 4) and leave the sector as it was
* Results on screen and appended to /SAROO/saroo.log. START runs it again.
*
* Public domain. Uses tools/saroo_dev/saroo_dev.h (9).
* 1.4: the STM32's FPGA register fixes shown (os132); the log says 1.4.
* 1.5: bad timer reads can't fake a timeout (header 10); counted as TIME.
* 1.6: 1M raw clock reads, bad steps counted (row 2); header 11's clock.
* 1.7: registers that never change read 1M times each, Saturn side (row 2:
*      ID, VER, HD_ID, CD HIRQ mask) and STM32 side (row 26, os135 module:
*      ID, VER, HD_ID, ST_CTRL, 200k each); 1ST BAD now only in the log.
* 1.8: a 15-sector read timed in pieces (row 25, os136 module command 4);
*      the CARD counts now only in the log.
* 1.9: overlapped reads (header 12, os137 command 5) timed against the old
*      path and compared (row 22); the buffer copy-out by CPU 32-bit, CPU
*      16-bit and DMA (row 25); OLD and RD15 now only in the log.
* 2.0: (os138) overlapped reads with a DMA copy-out: correct but slower.
* 2.1: 1.9 again, for header 12 without the DMA opt-in.
* 2.2: a 15-sector and a 1-sector write timed in pieces (rows 25-26, the
*      os140 module's command 4); COPY15 and the STM32 raw counts now only
*      in the log.
* 2.3: overlapped writes (header 13, os141 command 6): test 6's 64-sector
*      write goes overlapped, also timed the old way (row 20), both checked
*      by file reads.
* 2.4: a 1-sector read timed in pieces (rows 25-26, the os143 module's
*      command 4); the write breakdowns now only in the log.
* 1.3: every bad back-to-back read is logged (rc, words differing, whether it
* is the other sector); the STM32's card-side counts are shown (os131).
*******************************************************************/
#include <jo/jo.h>
#include "saroo_dev.h"

#define BUF         ((unsigned int *)0x00200000u)  /* low work RAM: 4 x 64 KB */
#define BUF2        ((unsigned int *)0x00210000u)
#define SAVE        ((unsigned int *)0x00220000u)
#define NTESTS      11
#define GAP_LBA     1024u
#define GAP_N       64u
#define B2B_N       3000u

enum { R_WAIT, R_PASS, R_FAIL, R_SKIP };

static int          res[NTESTS];
static int          val[NTESTS];
static unsigned int runs, t_f1, t_f16, t_f64, t_s16, t_w64, t_w1, cmp_bad, cmp_places;
static unsigned int old_bad, old_instant, new_bad, last_nd, last_other, raw_bad;
#define RAW_N 1000000u
static unsigned int t_w64old;
static unsigned int r1_all, r1_cmd, r1_stm, r1_pre, r1_lock, r1_sd, r1_chk, r1_fm, r1_post;
static unsigned int ws_fill[2], ws_cmd[2], ws_all[2], ws_chk[2], ws_cp[2], ws_wr[2], ws_rb[2], ws_cmp[2];
static unsigned int tv_old, tv_new, tv_on, tv_diff, tc_32, tc_16, tc_dma, tc_bad;
static unsigned int tb_cmd, tb_copy, tb_nop, tb_all, tb_sd, tb_chk, tb_fmc;
static unsigned int ss_bad[4], ss_first[4], ss_want[4], st_bad[4], st_first[4], st_n, st_us;
static int          st_rc;
static int          last_rc;
static saroo_disk   hd, slow;

static const char *const names[NTESTS] =
{
    "CONTROLLER", "OPEN FAST", "48 x 16 COMPARE", "VHD FOOTER", "TIMES",
    "GAP WRITES", "BOUNDS", "REAL CD ON", "B2B OLD PROTO", "B2B NEW PROTO", "WRITE GUARD"
};

static unsigned int diff(const unsigned int *a, const unsigned int *b, unsigned int words);

/* header 5's command, unchanged (no read-back, no tag): one sector into p.
   Counts a "done" seen on the first status read (the STM32 needs >100 us). */
static int old_read1(unsigned int lba, unsigned int *p)
{
    volatile unsigned int *f = SAROO_HD_BUF;
    unsigned int last, el = 0, st, i, first = 1;

    SAROO_HD_LBA_H = (unsigned short)(lba >> 16);
    SAROO_HD_LBA_L = (unsigned short)lba;
    SAROO_HD_COUNT = 1;
    SAROO_HD_CMD = 1;
    last = saroo_time_us();
    while ((st = SAROO_HD_STAT) & 0x8000u)
    {
        first = 0;
        if (saroo_hd_tick_(&last, &el) > 3000000u)  /* 1.5: a bad timer read can't fake it */
            return -4;
    }
    if (first)
        ++old_instant;
    for (i = 0; i < 128u; i++)
        p[i] = f[i];
    return (st & 15u) ? -5 : 0;
}

/* B2B_N one-sector reads, alternating sectors a and b, each checked against
   the file-call copies ra / rb; old: header 5's protocol. Returns the bad count. */
static unsigned int b2b(int old, unsigned int a, unsigned int b, const unsigned int *ra, const unsigned int *rb)
{
    unsigned int k, bad = 0, buf[128];

    for (k = 0; k < B2B_N; k++)
    {
        const unsigned int *r = (k & 1u) ? rb : ra;
        const unsigned int *o = (k & 1u) ? ra : rb;
        unsigned int s = (k & 1u) ? b : a, nd;
        int n = old ? old_read1(s, buf) : saroo_disk_read(&hd, s, 1, buf);

        if (!old && n == 1)
            n = 0;
        nd = (n < 0) ? 0u : diff(buf, r, 128u);
        if (n < 0 || nd)
        {
            ++bad;
            /* 1.3: what the bad read was: an error code, or which data */
            saroo_logf("  b2b %s read %u of sector %u: rc %d, %u words differ, %s\n", old ? "old" : "new", k, s, n, nd,
                       n < 0 ? "no data" : !diff(buf, o, 128u) ? "= THE OTHER SECTOR (stale)" : "other data");
            if (bad == 1u)
            {
                last_rc = n;
                last_nd = nd;
                last_other = (n >= 0 && !diff(buf, o, 128u));
            }
        }
    }
    return bad;
}

static unsigned int pattern(unsigned int i, unsigned int seed)
{
    unsigned int v = i * 2654435761u + seed;
    return v ^ (v >> 13);
}

static void set(int t, int pass, int v)
{
    res[t] = pass ? R_PASS : R_FAIL;
    val[t] = v;
}

static unsigned int diff(const unsigned int *a, const unsigned int *b, unsigned int words)
{
    unsigned int i, n = 0;

    for (i = 0; i < words; i++)
        if (a[i] != b[i])
            ++n;
    return n;
}

static void fill(unsigned int *p, unsigned int words, unsigned int v)
{
    while (words--)
        *p++ = v;
}

static void run_tests(void)
{
    unsigned int i, k, sect, lba, t0, bad, seed;
    int n, a, b;

    for (i = 0; i < NTESTS; i++)
    {
        res[i] = R_WAIT;
        val[i] = 0;
    }
    ++runs;
    seed = runs * 0x9E3779B9u;
    saroo_logf("SAROO-HDTest 2.4 run %u\n", runs);

    /* 1 */
    if (!saroo_present())
    {
        set(0, 0, -1);
        return;
    }
    sect = saroo_hd_sectors_();
    set(0, SAROO_HD_ID == 0x4844u && sect != 0u, (int)sect);
    if (res[0] != R_PASS)
    {
        saroo_logf("  no controller: HD_ID %04x, HD_SECT %u (FPGA hdc1 + mcuapp/mcuusb API 4 needed)\n",
                   SAROO_HD_ID, sect);
        return;
    }

    /* 2 */
    n = saroo_disk_open(&hd, SAROO_HD_PATH);
    slow.path = SAROO_HD_PATH;
    slow.sectors = hd.sectors;
    slow.fast = 0;
    a = saroo_disk_has_(SAROO_HD_PATH, hd.sectors - 1u);
    b = saroo_disk_has_(SAROO_HD_PATH, hd.sectors);
    set(1, n > 0 && hd.fast && a && !b, n);

    /* 3 */
    cmp_bad = 0;
    cmp_places = 0;
    for (k = 0; k < 48u && res[1] == R_PASS; k++)
    {
        lba = (k == 47u) ? hd.sectors - 16u : k * ((hd.sectors - 16u) / 47u);
        fill(BUF, 16u * 128u, 0x11111111u);
        fill(BUF2, 16u * 128u, 0x22222222u);
        a = saroo_disk_read(&hd, lba, 16, BUF);
        b = saroo_disk_read(&slow, lba, 16, BUF2);
        bad = (a == 16 && b == 16) ? diff(BUF, BUF2, 16u * 128u) : 4096u;
        if (bad)
            saroo_logf("  compare at %u: fast %d file %d, %u words differ\n", lba, a, b, bad);
        cmp_bad += bad;
        ++cmp_places;
    }
    set(2, cmp_places == 48u && cmp_bad == 0u, cmp_bad ? (int)cmp_bad : (int)cmp_places);

    /* 4 */
    fill(BUF, 128u, 0);
    a = saroo_disk_read(&hd, hd.sectors - 1u, 1, BUF);
    set(3, a == 1 && BUF[0] == 0x636F6E65u && BUF[1] == 0x63746978u, a);   /* "conectix" */

    /* 5 */
    t0 = saroo_time_us();
    for (k = 0; k < 32u; k++)
        saroo_disk_read(&hd, 4096u + k * 64u, 1, BUF);
    t_f1 = (saroo_time_us() - t0) / 32u;
    t0 = saroo_time_us();
    a = saroo_disk_read(&hd, 8192u, 16, BUF);
    t_f16 = saroo_time_us() - t0;
    t0 = saroo_time_us();
    b = saroo_disk_read(&hd, 16384u, 64, BUF);
    t_f64 = saroo_time_us() - t0;
    t0 = saroo_time_us();
    n = saroo_disk_read(&slow, 8192u, 16, BUF2);
    t_s16 = saroo_time_us() - t0;
    set(4, a == 16 && b == 64 && n == 16, (int)t_f16);
    saroo_logf("  times: fast 1 sector %u us, 16 %u us, 64 %u us; file 16 sectors %u us\n", t_f1, t_f16, t_f64, t_s16);

    /* 1.8: where a 15-sector read's time goes. CMD: the command until done
       (the STM32's work + the handshake); COPY: the Saturn copying the
       buffer out with the sum; from the os136 module's command 4: SD (card
       reads), CHK (the read-landed pattern fill + check), FMC (the STM32's
       copy into the FPGA buffer), STM32 total; NOP: command 4's own round
       trip (the handshake alone). */
    {
        volatile unsigned int *f = SAROO_HD_BUF;
        unsigned int j, s = 0, c;

        saroo_hd_seq_ = (saroo_hd_seq_ % 15u) + 1u;
        t0 = saroo_time_us();
        a = saroo_hd_cmd_(1u, 8192u, 15u, saroo_hd_seq_);
        tb_cmd = saroo_time_us() - t0;
        t0 = saroo_time_us();
        for (j = 0; j < 15u * 128u; j++)
        {
            unsigned int w = f[j];

            BUF[j] = w;
            s += w;
        }
        tb_copy = saroo_time_us() - t0;
        saroo_hd_seq_ = (saroo_hd_seq_ % 15u) + 1u;
        t0 = saroo_time_us();
        b = saroo_hd_cmd_(4u, 0u, 1u, saroo_hd_seq_);
        tb_nop = saroo_time_us() - t0;
        if (a == 0 && b == 0 && f[0] == 0x54494D45u && f[6] != 0u)
        {
            c = f[6] / 1000000u;                    /* cycles per us */
            tb_all = f[2] / c;
            tb_sd = f[3] / c;
            tb_chk = f[4] / c;
            tb_fmc = f[5] / c;
            saroo_logf("  15-sector read: command %u us (STM32 %u: SD %u, check %u, FPGA copy %u), Saturn copy %u us, handshake %u us; sum %08x\n",
                       tb_cmd, tb_all, tb_sd, tb_chk, tb_fmc, tb_copy, tb_nop, s);
        }
        else
        {
            tb_all = tb_sd = tb_chk = tb_fmc = 0;
            saroo_logf("  15-sector read: command %u us (rc %d), Saturn copy %u us; STM32 breakdown not available (rc %d, needs os136 mcuusb.bin)\n",
                       tb_cmd, a, tb_copy, b);
        }
    }

    /* 2.4: where a 1-sector read's time goes. ALL: saroo_disk_read, 32 reads
       averaged; CMD: the command alone (no copy-out or trailer check), 32
       averaged; from the os143 module's command 4, for the last of them:
       STM (hd_do entry to exit), PRE (register reads and checks), LK (the
       wait for the SD lock), SD (the card read), CK (the read-landed
       pattern fill + check), FM (the copy into the FPGA buffer), PO
       (trailer and result). CMD - STM is the wake-up and handshake. */
    {
        volatile unsigned int *db = SAROO_HD_BUF;
        unsigned int j, c;

        t0 = saroo_time_us();
        for (j = 0; j < 32u; j++)
            saroo_disk_read(&hd, 4096u + j * 64u, 1, BUF);
        r1_all = (saroo_time_us() - t0) / 32u;
        a = 0;
        t0 = saroo_time_us();
        for (j = 0; j < 32u && a == 0; j++)
            a = saroo_hd_cmd_(1u, 4096u + j * 64u, 1u, saroo_hd_next_seq_());
        r1_cmd = (saroo_time_us() - t0) / 32u;
        b = saroo_hd_cmd_(4u, 0u, 1u, saroo_hd_next_seq_());
        if (a == 0 && b == 0 && db[0] == 0x54494D45u && db[6] != 0u && db[1] == 1u)
        {
            c = db[6] / 1000000u;
            r1_stm = db[17] / c;
            r1_pre = db[14] / c;
            r1_lock = db[15] / c;
            r1_sd = db[3] / c;
            r1_chk = db[4] / c;
            r1_fm = db[5] / c;
            r1_post = db[16] / c;
        }
        else
            r1_stm = r1_pre = r1_lock = r1_sd = r1_chk = r1_fm = r1_post = 0;
        saroo_logf("  1-sector read: saroo_disk_read %u us, command %u us (rc %d); STM32 %u: registers %u, SD lock %u, card read %u, check %u, FPGA copy %u, trailer + result %u (rc %d)\n",
                   r1_all, r1_cmd, a, r1_stm, r1_pre, r1_lock, r1_sd, r1_chk, r1_fm, r1_post, b);
    }

    /* 1.9: overlapped reads (header 12, os137 module command 5) against the
       old one-command-at-a-time path: the same 64 sectors both ways, timed
       and compared word by word (a difference fails test 5). Then the
       bus-speed check: the buffer copied out three ways, none of which
       changes any bus timing: CPU 32-bit reads, CPU 16-bit reads, the SH-2's
       DMA controller (jo_dma_copy), each compared with the CPU copy. */
    {
        unsigned int j, save;
        volatile unsigned int *f = SAROO_HD_BUF;
        volatile unsigned short *h16 = (volatile unsigned short *)SAROO_HD_BUF;
        unsigned short *d16 = (unsigned short *)BUF2;

        save = saroo_hd_ovl_;
        saroo_hd_ovl_ = 2u;                         /* the old path */
        t0 = saroo_time_us();
        a = saroo_disk_read(&hd, 16384u, 64, BUF2);
        tv_old = saroo_time_us() - t0;
        saroo_hd_ovl_ = save;
        t0 = saroo_time_us();
        b = saroo_disk_read(&hd, 16384u, 64, BUF);
        tv_new = saroo_time_us() - t0;
        tv_on = (saroo_hd_ovl_ == 1u);
        tv_diff = 0;
        for (j = 0; j < 64u * 128u; j++)
            if (BUF[j] != BUF2[j])
                ++tv_diff;
        saroo_logf("  64-sector read: overlapped %u us (rc %d, %s), one command at a time %u us (rc %d); %u words differ\n",
                   tv_new, b, tv_on ? "on" : "off: no command 5 in the module", tv_old, a, tv_diff);
        if (a != 64 || b != 64 || tv_diff)
            set(4, 0, -11);

        t0 = saroo_time_us();
        for (j = 0; j < 15u * 128u; j++)
            BUF[j] = f[j];
        tc_32 = saroo_time_us() - t0;
        t0 = saroo_time_us();
        for (j = 0; j < 15u * 256u; j++)
            d16[j] = h16[j];
        tc_16 = saroo_time_us() - t0;
        tc_bad = 0;
        for (j = 0; j < 15u * 128u; j++)
            if (BUF2[j] != BUF[j])
                ++tc_bad;
        t0 = saroo_time_us();
        jo_dma_copy((const void *)SAROO_HD_BUF, BUF2, 15u * 512u);
        tc_dma = saroo_time_us() - t0;
        for (j = 0; j < 15u * 128u; j++)
            if (BUF2[j] != BUF[j])
                ++tc_bad;
        saroo_logf("  15-sector buffer copy-out: CPU 32-bit %u us, CPU 16-bit %u us, DMA %u us; %u words differ\n",
                   tc_32, tc_16, tc_dma, tc_bad);
    }

    /* 6: only in the gap between the partition table and the partition */
    fill(BUF, 128u, 0);
    a = saroo_disk_read(&hd, 0, 1, BUF);
    {
        const unsigned char *m = (const unsigned char *)BUF;
        unsigned int pstart = m[0x1C6] | (m[0x1C7] << 8) | (m[0x1C8] << 16) | ((unsigned int)m[0x1C9] << 24);

        if (res[2] != R_PASS || res[3] != R_PASS || a != 1 || m[0x1FE] != 0x55 || m[0x1FF] != 0xAA
            || pstart < GAP_LBA + GAP_N)
        {
            res[5] = R_SKIP;                /* never write unless the reads were right */
            saroo_logf("  gap writes skipped: reads %s, partition starts at %u\n",
                       (res[2] == R_PASS && res[3] == R_PASS) ? "ok" : "NOT ok", pstart);
        }
        else
        {
            unsigned int w = GAP_N * 128u, ok = 1;

            ok = saroo_disk_read(&hd, GAP_LBA, GAP_N, SAVE) == (int)GAP_N;
            /* fast write, file read */
            for (i = 0; ok && i < w; i++)
                BUF[i] = pattern(i, seed);
            t0 = saroo_time_us();
            ok = ok && saroo_disk_write(&hd, GAP_LBA, GAP_N, BUF) == (int)GAP_N;
            t_w64 = saroo_time_us() - t0;
            fill(BUF2, w, 0);
            ok = ok && saroo_disk_read(&slow, GAP_LBA, GAP_N, BUF2) == (int)GAP_N;
            bad = ok ? diff(BUF, BUF2, w) : w;
            /* 2.3: the same size written the old way (one 15-sector command at a
               time) for the time, checked by a file read too */
            if (ok)
            {
                unsigned int sv = saroo_hd_ovlw_;

                for (i = 0; i < w; i++)
                    BUF[i] = pattern(i, seed ^ 0x5A5A5A5Au);
                saroo_hd_ovlw_ = 2u;
                t0 = saroo_time_us();
                ok = saroo_disk_write(&hd, GAP_LBA, GAP_N, BUF) == (int)GAP_N;
                t_w64old = saroo_time_us() - t0;
                saroo_hd_ovlw_ = sv;
                fill(BUF2, w, 0);
                ok = ok && saroo_disk_read(&slow, GAP_LBA, GAP_N, BUF2) == (int)GAP_N;
                bad += ok ? diff(BUF, BUF2, w) : w;
                saroo_logf("  64-sector write: overlapped %u us (%s), one command at a time %u us\n",
                           t_w64, sv == 1u ? "on" : "off: no command 6 in the module", t_w64old);
            }
            /* file write, fast read (the STM32's FatFS window must not hide it) */
            for (i = 0; ok && i < w; i++)
                BUF[i] = pattern(i, seed ^ 0xA5A5A5A5u);
            ok = ok && saroo_disk_write(&slow, GAP_LBA, GAP_N, BUF) == (int)GAP_N;
            fill(BUF2, w, 0);
            ok = ok && saroo_disk_read(&hd, GAP_LBA, GAP_N, BUF2) == (int)GAP_N;
            bad += ok ? diff(BUF, BUF2, w) : 0u;
            /* single sectors, fast */
            t0 = saroo_time_us();
            for (k = 0; ok && k < 16u; k++)
            {
                for (i = 0; i < 128u; i++)
                    BUF[k * 128u + i] = pattern(k * 128u + i, seed + 3u);
                ok = saroo_disk_write(&hd, GAP_LBA + k, 1, BUF + k * 128u) == 1;
            }
            t_w1 = (saroo_time_us() - t0) / 16u;
            fill(BUF2, 16u * 128u, 0);
            ok = ok && saroo_disk_read(&slow, GAP_LBA, 16, BUF2) == 16;
            bad += ok ? diff(BUF, BUF2, 16u * 128u) : 0u;
            /* 2.2: where a write's time goes, 15 sectors and 1 (the gap's own
               saved contents, so the restore below checks them too): the
               Saturn filling the buffer + trailer, the command until done,
               and from the os140 module's command 4: the trailer check,
               the copy out of the FPGA buffer, the card write, the
               read-back, the compare */
            if (ok)
            {
                volatile unsigned int *fb = SAROO_HD_BUF, *db = SAROO_HD_BUF;
                unsigned int r, nw, sm, sq, c;

                for (r = 0; r < 2u; r++)
                {
                    nw = r ? 1u : 15u;
                    sm = 0;
                    sq = saroo_hd_next_seq_();
                    t0 = saroo_time_us();
                    for (i = 0; i < nw * 128u; i++)
                    {
                        fb[i] = SAVE[i];
                        sm += SAVE[i];
                    }
                    SAROO_HD_TRL[0] = SAROO_HD_MAGIC;
                    SAROO_HD_TRL[1] = GAP_LBA;
                    SAROO_HD_TRL[2] = (sq << 16) | (2u << 8) | nw;
                    SAROO_HD_TRL[3] = sm;
                    ws_fill[r] = saroo_time_us() - t0;
                    t0 = saroo_time_us();
                    a = saroo_hd_cmd_(2u, GAP_LBA, nw, sq);
                    ws_cmd[r] = saroo_time_us() - t0;
                    b = saroo_hd_cmd_(4u, 0u, 1u, saroo_hd_next_seq_());
                    if (a == 0 && b == 0 && db[0] == 0x54494D45u && db[6] != 0u && db[7] == nw)
                    {
                        c = db[6] / 1000000u;
                        ws_all[r] = db[8] / c;
                        ws_chk[r] = db[9] / c;
                        ws_cp[r] = db[10] / c;
                        ws_wr[r] = db[11] / c;
                        ws_rb[r] = db[12] / c;
                        ws_cmp[r] = db[13] / c;
                    }
                    else
                        ws_all[r] = ws_chk[r] = ws_cp[r] = ws_wr[r] = ws_rb[r] = ws_cmp[r] = 0;
                    saroo_logf("  %u-sector write: Saturn fill %u us, command %u us (rc %d; STM32 %u: check %u, FPGA copy %u, card write %u, read-back %u, compare %u; rc %d)\n",
                               nw, ws_fill[r], ws_cmd[r], a, ws_all[r], ws_chk[r], ws_cp[r], ws_wr[r], ws_rb[r], ws_cmp[r], b);
                    if (a != 0)
                        ok = 0;
                }
            }
            /* put the gap back as it was */
            n = saroo_disk_write(&hd, GAP_LBA, GAP_N, SAVE);
            fill(BUF2, w, 0);
            a = saroo_disk_read(&slow, GAP_LBA, GAP_N, BUF2);
            k = (n == (int)GAP_N && a == (int)GAP_N) ? diff(SAVE, BUF2, w) : w;
            set(5, ok && bad == 0u && k == 0u, (ok && bad == 0u && k == 0u) ? (int)t_w64 : (int)(bad + k));
            saroo_logf("  gap writes: %s, %u words differ, restore %s; 64 sectors %u us, 1 sector %u us\n",
                       ok ? "done" : "FAILED", bad, k ? "BAD" : "ok", t_w64, t_w1);
        }
    }

    /* 7: the controller itself (not saroo_disk_read's own check) */
    a = saroo_hd_cmd_(1u, hd.sectors, 1u, 1u);
    b = saroo_hd_cmd_(1u, 0u, 16u, 2u);              /* tagged: 15 at most */
    n = saroo_hd_cmd_(1u, hd.sectors - 1u, 1u, 3u);
    set(6, a == -6 && b == -6 && n == 0, a);

    /* 8: with the console's own CD drive on the SAROO's CD channel is off;
       the disk controller must still work */
    if (saroo_api_level() < 2)
        res[7] = R_SKIP;
    else
    {
        fill(BUF, 16u * 128u, 0);
        saroo_disk_read(&hd, 0, 16, BUF2);
        a = saroo_cd_select(1);
        b = saroo_disk_read(&hd, 0, 16, BUF);
        n = saroo_cd_select(0);
        bad = (b == 16) ? diff(BUF, BUF2, 16u * 128u) : 4096u;
        set(7, a >= 0 && b == 16 && bad == 0u && n >= 0, b == 16 ? (int)bad : b);
        saroo_logf("  real CD on: select %d, read %d, %u words differ, back %d\n", a, b, bad, n);
    }

    /* 9, 10: the OS's pattern, one-sector reads back to back (a free-space
       scan, then a directory sector): sector 0 and the footer, alternating */
    if (res[1] == R_PASS)
    {
        static unsigned int ra[128], rb[128];
        unsigned int fr0 = saroo_hd_fix_regs_, fc0 = saroo_hd_fix_cmd_;

        a = saroo_disk_read(&slow, 0, 1, ra);
        b = saroo_disk_read(&slow, hd.sectors - 1u, 1, rb);
        if (a != 1 || b != 1 || !diff(ra, rb, 128u))
        {
            res[8] = res[9] = R_SKIP;
        }
        else
        {
            old_instant = 0;
            last_rc = 0; last_nd = last_other = 0;
            old_bad = b2b(1, 0, hd.sectors - 1u, ra, rb);
            res[8] = (old_bad == 0u) ? R_PASS : R_FAIL;     /* a FAIL here is the os128 fault, reproduced */
            val[8] = (int)old_bad;
            new_bad = b2b(0, 0, hd.sectors - 1u, ra, rb);
            set(9, new_bad == 0u, (int)new_bad);
            saroo_logf("  back to back x%u: old protocol %u bad (%u done at once), new %u bad (register fixes %u, command resends %u, bad timer reads %u; checks: stale %u, other sector %u, bad data %u, writes refused %u)\n",
                       B2B_N, old_bad, old_instant, new_bad, saroo_hd_fix_regs_ - fr0, saroo_hd_fix_cmd_ - fc0,
                       saroo_hd_fix_time_, saroo_hd_bad_stale_, saroo_hd_bad_lba_, saroo_hd_bad_sum_, saroo_hd_bad_write_);
        }
    }

    /* 11: a write whose trailer sum is off by one must be refused, and the
       sector (in the gap, checked by test 6) must stay as it was */
    if (res[5] != R_PASS)
        res[10] = R_SKIP;
    else
    {
        static unsigned int keep[128], back[128];
        volatile unsigned int *f = SAROO_HD_BUF;
        unsigned int sum = 0u, seq;

        a = saroo_disk_read(&slow, GAP_LBA, 1, keep);
        for (i = 0; i < 128u; i++)
        {
            f[i] = pattern(i, seed ^ 0x0BADu);
            sum += pattern(i, seed ^ 0x0BADu);
        }
        saroo_hd_seq_ = (saroo_hd_seq_ % 15u) + 1u;
        seq = saroo_hd_seq_;
        SAROO_HD_TRL[0] = SAROO_HD_MAGIC;
        SAROO_HD_TRL[1] = GAP_LBA;
        SAROO_HD_TRL[2] = (seq << 16) | (2u << 8) | 1u;
        SAROO_HD_TRL[3] = sum + 1u;                 /* wrong on purpose */
        n = saroo_hd_cmd_(2u, GAP_LBA, 1u, seq);
        b = saroo_disk_read(&slow, GAP_LBA, 1, back);
        k = (a == 1 && b == 1) ? diff(keep, back, 128u) : 999u;
        set(10, n == -9 && k == 0u, (n == -9) ? (int)k : n);
        saroo_logf("  write guard: result %d (want -9), sector %s\n", n, k ? "CHANGED" : "unchanged");
    }

    /* 1.6: raw clock reads, unfiltered: steps of the low half that go
       backwards or jump over 1 ms are reads that mixed old and new bits
       (the FPGA before ssh1); a mixed read makes about two bad steps */
    {
        unsigned int p = SAROO_TIMER_LO, q, d;

        raw_bad = 0;
        for (k = 0; k < RAW_N; k++)
        {
            q = SAROO_TIMER_LO;
            d = (q - p) & 0xffffu;
            if (d > 1000u)
                ++raw_bad;
            p = q;
        }
        saroo_logf("  raw clock: %u bad steps in %u reads\n", raw_bad, RAW_N);
    }

    /* 1.7: registers that never change, read RAW_N times each with no
       filtering: any other value is a misread of the second kind (not the
       mixed-bit race ssh1 fixed). Saturn side: SAROO ID, version, HD_ID
       (the general register path) and the CD block's HIRQ mask (the CD
       register path; read, never written, so it holds the value it had). */
    {
        static volatile unsigned short *const reg[4] = {
            (volatile unsigned short *)0x25807000u, (volatile unsigned short *)0x25807002u,
            (volatile unsigned short *)0x25807040u, (volatile unsigned short *)0x2589000Cu };
        unsigned int r, want, v;

        for (r = 0; r < 4u; r++)
        {
            want = (r == 0u) ? 0x5253u : (r == 1u) ? 0x1206u : (r == 2u) ? 0x4844u : *reg[3];
            ss_bad[r] = 0;
            ss_first[r] = 0xffffffffu;
            for (k = 0; k < RAW_N; k++)
            {
                v = *reg[r];
                if (v != want)
                {
                    if (ss_bad[r] == 0u)
                        ss_first[r] = v;
                    ++ss_bad[r];
                }
            }
            ss_want[r] = want;
        }
        saroo_logf("  raw Saturn reads x%u: ID %u bad (first %x), version %u (%x), HD_ID %u (%x), CD mask %x: %u (%x)\n",
                   RAW_N, ss_bad[0], ss_first[0], ss_bad[1], ss_first[1], ss_bad[2], ss_first[2],
                   ss_want[3], ss_bad[3], ss_first[3]);
    }

    /* 1.7: the same on the STM32's side: diagnostic command 3 (os135
       module). An older module answers "bad command" (-6). */
    {
        volatile unsigned int *db = SAROO_HD_BUF;
        unsigned int dt0 = saroo_time_us();

        saroo_hd_seq_ = (saroo_hd_seq_ % 15u) + 1u;
        st_rc = saroo_hd_cmd_(3u, 0u, 1u, saroo_hd_seq_);
        st_us = saroo_time_us() - dt0;
        if (st_rc == 0 && db[0] == 0x44494147u)
        {
            st_n = db[1];
            for (k = 0; k < 4u; k++)
            {
                st_bad[k] = db[2u + k * 3u];
                st_first[k] = db[3u + k * 3u];
            }
            saroo_logf("  raw STM32 reads x%u (%u us): ID %u bad (first %x), version %u (%x), HD_ID %u (%x), ST_CTRL %x: %u (%x)\n",
                       st_n, st_us, st_bad[0], st_first[0], st_bad[1], st_first[1], st_bad[2], st_first[2],
                       db[13], st_bad[3], st_first[3]);
        }
        else
        {
            st_n = 0;
            saroo_logf("  raw STM32 reads: not available (rc %d; needs the os135 mcuusb.bin)\n", st_rc);
        }
    }

    saroo_logf("  card side: reads not landed %u, writes not verified %u\n", saroo_hd_card_ & 0xffffu, saroo_hd_card_ >> 16);
    saroo_logf("  results:");
    for (i = 0; i < NTESTS; i++)
        saroo_logf(" %d=%s", i + 1, res[i] == R_PASS ? "ok" : res[i] == R_SKIP ? "skip" : "FAIL");
    saroo_logf("\n");
}

static void draw(void)
{
    int i;

    jo_set_printf_color_index(JO_COLOR_INDEX_White);
    jo_printf(1, 1, "SAROO-HDTEST 2.4   RUN %u", runs);
    jo_printf(1, 2, "RAW: CLK %u ID %u VER %u HD %u CD %u   ", raw_bad, ss_bad[0], ss_bad[1], ss_bad[2], ss_bad[3]);
    for (i = 0; i < NTESTS; i++)
    {
        jo_printf_with_color(1, 3 + i, JO_COLOR_INDEX_White, "%d %-16s", i + 1, names[i]);
        if (res[i] == R_PASS)
            jo_printf_with_color(20, 3 + i, JO_COLOR_INDEX_Green, "PASS %-10d", val[i]);
        else if (res[i] == R_FAIL)
            jo_printf_with_color(20, 3 + i, JO_COLOR_INDEX_Red, "FAIL %-10d", val[i]);
        else if (res[i] == R_SKIP)
            jo_printf_with_color(20, 3 + i, JO_COLOR_INDEX_Yellow, "SKIPPED          ");
        else
            jo_printf_with_color(20, 3 + i, JO_COLOR_INDEX_White, "-                ");
    }
    jo_set_printf_color_index(JO_COLOR_INDEX_White);
    jo_printf(1, 15, "DISK %u SECTORS (%u MB)      ", hd.sectors, hd.sectors / 2048u);
    jo_printf(1, 16, "FAST READ  1 SECT %6u US   ", t_f1);
    jo_printf(1, 17, "FAST READ 16 SECT %6u US   ", t_f16);
    jo_printf(1, 18, "FAST READ 64 SECT %6u US   ", t_f64);
    jo_printf(1, 19, "FILE READ 16 SECT %6u US   ", t_s16);
    jo_printf(1, 20, "FAST WRITE 64 %u %s %u US  ", t_w64, saroo_hd_ovlw_ == 1u ? "OLD" : "OFF", t_w64old);
    jo_printf(1, 21, "FAST WRITE 1      %6u US   ", t_w1);
    jo_printf(1, 22, "64 SECT: OVL %u OLD %u US %s%u  ", tv_new, tv_old, tv_on ? "DIFF " : "OFF ", tv_diff);
    jo_printf(1, 23, "NEW: REG FIX %u RESEND %u TIME %u   ", saroo_hd_fix_regs_, saroo_hd_fix_cmd_, saroo_hd_fix_time_);
    jo_printf(1, 24, "CHK: STALE %u LBA %u SUM %u WR %u    ", saroo_hd_bad_stale_, saroo_hd_bad_lba_, saroo_hd_bad_sum_, saroo_hd_bad_write_);
    jo_printf(1, 25, "RD1: ALL %u CMD %u STM %u     ", r1_all, r1_cmd, r1_stm);
    jo_printf(1, 26, "STM: PRE%u LK%u SD%u CK%u FM%u PO%u  ", r1_pre, r1_lock, r1_sd, r1_chk, r1_fm, r1_post);
    jo_printf(1, 13 + 1, "FPGA: REREAD %u IGNORED %u REWRITE %u  ", saroo_hd_fmc_ & 0xffffu, (saroo_hd_fmc_ >> 16) & 0xffu, saroo_hd_fmc_ >> 24);
    jo_printf(1, 27, "LOG: /SAROO/SAROO.LOG  START: AGAIN");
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
