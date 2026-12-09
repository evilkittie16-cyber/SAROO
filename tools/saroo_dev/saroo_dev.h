/*
 * saroo_dev.h 14 - SD card files, an emulated hard disk, the game list and
 * game boot, a log file, crash dumps, a microsecond timer and the cart RAM
 * size for Saturn homebrew running on a SAROO (saturn-owned-sdram phase 5
 * firmware or newer; the disk needs no newer firmware than the file calls,
 * the games need API level 2).
 *
 * One header, no library: it calls the SAROO's resident code through the
 * function table at 0x02000F04 (the SAROO fills it when a game or a BIN
 * starts) and reads the FPGA's registers at 0x25807000 / 0x25897000.
 * Every call checks for a SAROO first: on a Saturn without one, or in an
 * emulator, they do nothing and return < 0 (or 0), so the same build runs
 * everywhere.
 *
 *   saroo_logf("level %d loaded in %u us\n", lvl, saroo_time_us() - t0);
 *   int n = saroo_read_file("/SAROO/DATA/MAP01.BIN", 0, 0, (void *)0x22400000);
 *   saroo_write_file("/SAROO/DATA/SAVE.BIN", buf, 2048);
 *   saroo_disk_read(&hd, lba, 8, buf);       (see Emulated hard disk below)
 *
 * Crash dumps (API level 1): if the program crashes with an illegal
 * instruction or an address error, colour 0 turns red and the registers,
 * the stack and the code at PC are appended to /SAROO/saroo.log. Your own
 * exception handlers, if you install any, replace the SAROO's.
 *
 * Rules
 *  - Call from normal code, not from an interrupt handler, with no CD read of
 *    your own in progress: file transfers share the CD data FIFO with CD
 *    reads. If a CD transfer is open the SAROO refuses (the call returns < 0)
 *    rather than mix the two.
 *  - Paths are FAT paths on the SD card, e.g. "/SAROO/DATA/X.BIN" (max ~110
 *    characters). The SAROO creates files but not directories.
 *  - Measured on one board: about 2.5 MB/s reading, 0.8 MB/s writing.
 *  - Don't overwrite 0x22000000-0x22000FFF (CS0): the table and the cart
 *    header copy live there (phase 4 layout). CS1 0x24000000-0x24FEFFFF is
 *    the SAROO's own: never write it.
 *  - API level 1 firmware leaves the SH-2's free-running timer (FRT) to you;
 *    level 0 firmware reprogrammed it during every file call.
 *
 * Based on tpunix/SAROO (GPL-3.0). This header: public domain.
 */
#ifndef SAROO_DEV_H
#define SAROO_DEV_H

#include <stdarg.h>

#define SAROO_REG16(a)      (*(volatile unsigned short *)(a))
#define SAROO_ID            SAROO_REG16(0x25807000u)    /* "SR" = 0x5253 on a SAROO */
#define SAROO_MON           SAROO_REG16(0x25807020u)    /* timing monitor: write sel, read 32 bits */
#define SAROO_MON_LO        SAROO_REG16(0x25807022u)
#define SAROO_MAP           SAROO_REG16(0x25807024u)    /* memory map: 2 = phase 4 layout */
#define SAROO_TIMER_HI      SAROO_REG16(0x2580700Cu)    /* free-running 1 us counter (0x258070xx: */
#define SAROO_TIMER_LO      SAROO_REG16(0x2580700Eu)    /* via 0x258970xx +E reads +C) */
#define SAROO_CMD           SAROO_REG16(0x25897010u)
#define SAROO_ARG           SAROO_REG16(0x25897014u)

#define SAROO_TABLE         ((volatile unsigned int *)0x02000F00u)
#define SAROO_TABLE_MAGIC   0x53523035u                 /* 'SR05' at 0x02000F40 */

typedef int (*saroo_read_fn)(char *name, int offset, int size, void *buf);
typedef int (*saroo_write_fn)(char *name, int offset, int size, void *buf);
typedef int (*saroo_log_fn)(const char *text);
typedef int (*saroo_logf_fn)(const char *fmt, ...);
typedef int (*saroo_printk_fn)(const char *fmt, ...);

/* 1: running on a SAROO whose firmware filled the function table */
static inline int saroo_present(void)
{
    return SAROO_ID == 0x5253u && SAROO_TABLE[0x40 / 4] == SAROO_TABLE_MAGIC;
}

/* What the firmware offers: -1 no SAROO table, 0 phase 5 (files, log),
   1 + saroo_logf, crash dumps, FRT left alone, 2 + games (list, cover,
   boot) and CD drive select, 3 + mount a game without booting it, 4 + fast
   start, 5 + the OS debugger hook, 6 + the CD drive's state saved/loaded. */
static inline int saroo_api_level(void)
{
    if (!saroo_present())
        return -1;
    return (int)SAROO_TABLE[0x18 / 4];
}

/* Read size bytes from offset of a file to buf (size 0: to the end of the
   file). Returns the bytes read, or < 0 (no file, busy or no SAROO). */
static inline int saroo_read_file(const char *name, int offset, int size, void *buf)
{
    if (!saroo_present())
        return -1;
    return ((saroo_read_fn)SAROO_TABLE[0x08 / 4])((char *)name, offset, size, buf);
}

/* Create (or truncate) a file and write size bytes. Returns the bytes
   written, or < 0. */
static inline int saroo_write_file(const char *name, const void *buf, int size)
{
    if (!saroo_present())
        return -1;
    return ((saroo_write_fn)SAROO_TABLE[0x0C / 4])((char *)name, -1, size, (void *)buf);
}

/* Write size bytes at offset of an existing file (created if missing). */
static inline int saroo_write_at(const char *name, int offset, const void *buf, int size)
{
    if (!saroo_present())
        return -1;
    return ((saroo_write_fn)SAROO_TABLE[0x0C / 4])((char *)name, offset, size, (void *)buf);
}

/* Append size bytes to the end of a file (created if missing). */
static inline int saroo_append_file(const char *name, const void *buf, int size)
{
    if (!saroo_present())
        return -1;
    return ((saroo_write_fn)SAROO_TABLE[0x0C / 4])((char *)name, -2, size, (void *)buf);
}

/* Append a text to /SAROO/saroo.log (a debug console without a serial
   adapter). Returns the bytes written, or < 0. */
static inline int saroo_log(const char *text)
{
    if (!saroo_present())
        return -1;
    return ((saroo_log_fn)SAROO_TABLE[0x10 / 4])(text);
}

/* printf-style saroo_log (API level 1; up to 255 characters per call):
   %d %u %x %s %c, widths like %08x. Returns the bytes written, or < 0. */
#define saroo_logf(...)     (saroo_api_level() >= 1 ? \
                             ((saroo_logf_fn)SAROO_TABLE[0x14 / 4])(__VA_ARGS__) : -1)

/* printf-style output to the SAROO's serial port (only seen with a serial
   adapter on the STM32's debug UART). */
#define saroo_printk(...)   (saroo_present() ? ((saroo_printk_fn)SAROO_TABLE[0x3C / 4])(__VA_ARGS__) : -1)

/* Free-running microsecond counter in the FPGA (wraps after about 71
   minutes; use differences: t1 - t0). Derived from the board's oscillator,
   accurate to the oscillator's tolerance (50 MHz, a few ppm). 0 without a
   SAROO. */
static inline unsigned int saroo_time_us(void)
{
    unsigned int h1, h2, l, l2, k;

    /* header 10: one bad read of the ID made this return 0 (HDTest 1.4's
       false disk timeouts), so the ID must fail three times */
    if (SAROO_ID != 0x5253u && SAROO_ID != 0x5253u && SAROO_ID != 0x5253u)
        return 0;
    /* Header 11: the FPGA (before ssh1) can change the counter on the bus
       while the Saturn samples it, so a read can mix old and new bits (0x00FF
       -> 0x0100 read as 0x0000): HDTest 1.5 ignored 653 such steps in 10
       runs. The low half is read twice; a mixed read lands far from the
       other one, so they must be within 8 us. HI-LO-HI-LO also catches a
       carry into the high half. */
    for (k = 0; k < 16u; k++)
    {
        h1 = SAROO_TIMER_HI;
        l = SAROO_TIMER_LO;
        h2 = SAROO_TIMER_HI;
        l2 = SAROO_TIMER_LO;
        if (h1 == h2 && l2 - l < 8u)
            break;
    }
    return (h2 << 16) | l2;
}

/* FPGA timing monitor counter sel (0 reads, 1 longest read in clocks, 2
   closest margin, 5 late reads, 30 Saturn resets ...), see abusmon.v.
   clear = 1 also clears the counters. */
static inline unsigned int saroo_monitor(int sel, int clear)
{
    if (SAROO_ID != 0x5253u)
        return 0;
    SAROO_MON = (unsigned short)((clear ? 0x8000u : 0u) | (sel & 31));
    return ((unsigned int)SAROO_MON << 16) | SAROO_MON_LO;
}

/* Sends ROMCTL to the SAROO's STM32 (cart address line AA24 on/off).
   Returns its answer, or -1 if it didn't answer. */
static inline int saroo_romctl(int on)
{
    unsigned int n;

    SAROO_ARG = (unsigned short)(on ? 1 : 0);
    SAROO_CMD = 0x0041u;
    for (n = 0; n < 400000u; n++)
        if (SAROO_CMD == 0)
            return SAROO_ARG & 0xFFu;
    SAROO_CMD = 0;
    return -1;
}

/* Cart RAM in CS0 for the program, in MB: switches the upper 16 MB
   (0x23000000-0x23FFFFFF) on if the board routes cart address line AA24 and
   returns 32; otherwise leaves it off and returns 16 (0 without a SAROO).
   Briefly changes and restores one word at 0x22800000 and at 0x23800000.
   On boards where that FPGA pin is the CD audio clock instead, AA24 is
   switched off again, so CD audio is not affected. */
static inline int saroo_cart_ram_mb(void)
{
    volatile unsigned int *lo = (volatile unsigned int *)0x22800000u;
    volatile unsigned int *hi = (volatile unsigned int *)0x23800000u;
    unsigned int save_lo, save_hi;
    int separate;

    if (SAROO_ID != 0x5253u)
        return 0;
    if (saroo_romctl(1) < 0)
        return 16;                          /* STM32 firmware without ROMCTL */
    save_lo = *lo;
    save_hi = *hi;
    *lo = 0x5A5A1234u;
    *hi = 0xA5A5ED7Bu;
    separate = (*lo == 0x5A5A1234u && *hi == 0xA5A5ED7Bu);
    *hi = save_hi;
    *lo = save_lo;
    if (!separate)
    {
        saroo_romctl(0);
        return 16;
    }
    return 32;
}

/* ---------------------------------------------------------------------------
 * Games (API level 2): list the CD images on the SD card, show their covers,
 * boot one. The list and the category names are read from the SAROO's own
 * memory (CS1), which programs may read but never write.
 *
 *   int n = saroo_list_games(0);              category 0
 *   for (i = 0; i < n; i++) show(saroo_game_name(i));
 *   saroo_boot_game(0, chosen);               never returns
 *
 * saroo_boot_game resets the console: the SAROO starts as after the reset
 * button and boots the game exactly as its menu would (save, patches, CD
 * timing). Save anything you need to keep (to a file or the disk) first.
 * ------------------------------------------------------------------------- */
#define SAROO_IMGINFO       ((const volatile unsigned char *)0x24080000u)
#define SAROO_SYSINFO       ((const volatile unsigned char *)0x240A3000u)

typedef int  (*saroo_list_fn)(int category);
typedef void (*saroo_boot_fn)(int category, int index);
typedef int  (*saroo_cover_fn)(int index, void *buf, int size);
typedef int  (*saroo_cdsel_fn)(int real);

static inline unsigned int saroo_le32_(const volatile unsigned char *p)
{
    return p[0] | (p[1] << 8) | (p[2] << 16) | ((unsigned int)p[3] << 24);
}

/* Number of game categories (set up in saroocfg.txt); 0 = none: all games
   are in category 0. */
static inline int saroo_category_count(void)
{
    if (saroo_api_level() < 2)
        return -1;
    return SAROO_SYSINFO[0x0C];
}

/* Name of category i (up to 31 characters). */
static inline const char *saroo_category_name(int i)
{
    return (const char *)(SAROO_SYSINFO + 0x0E80 + i * 32);
}

/* Lists the games of a category. Returns how many, or < 0. The names stay
   valid until the next list call. */
static inline int saroo_list_games(int category)
{
    if (saroo_api_level() < 2)
        return -1;
    return ((saroo_list_fn)SAROO_TABLE[0x1C / 4])(category);
}

/* Name of game i of the last list (its folder or image name). */
static inline const char *saroo_game_name(int i)
{
    return (const char *)(SAROO_IMGINFO + saroo_le32_(SAROO_IMGINFO + 4 + 4 * i));
}

/* Cover of game i of the last list into buf (4-byte aligned, size bytes):
   1 KB palette (256 entries of B,G,R,0) then width*height 8-bit pixels, up
   to 512 x 256 (129 KB). Returns width << 16 | height, 0 for no cover, < 0
   on an error or a buffer too small. */
static inline int saroo_game_cover(int i, void *buf, int size)
{
    if (saroo_api_level() < 2)
        return -1;
    return ((saroo_cover_fn)SAROO_TABLE[0x28 / 4])(i, buf, size);
}

/* Boots game i of category (numbered as saroo_list_games(category) lists
   them). Resets the console; returns only without a level-2 SAROO. */
static inline int saroo_boot_game(int category, int i)
{
    if (saroo_api_level() < 2)
        return -1;
    ((saroo_boot_fn)SAROO_TABLE[0x20 / 4])(category, i);
    return -2;
}

typedef int  (*saroo_mount_fn)(int category, int index);

/* Mounts game i of category in the SAROO's CD drive without booting it (API
   level 3): the CD block then has that disc, so a program can read its TOC,
   play its CD audio tracks with CD block commands, or read its sectors.
   Returns 0, or < 0. */
static inline int saroo_mount_game(int category, int i)
{
    if (saroo_api_level() < 3)
        return -1;
    return ((saroo_mount_fn)SAROO_TABLE[0x24 / 4])(category, i);
}
/* Boots game i of category like saroo_boot_game, but without a console
   reset (API level 4): faster, but a game that relies on a detail of the
   state after a reset may not start (then the SAROO menu comes up). Use it
   as an option, with saroo_boot_game as the safe default. Never returns. */
static inline int saroo_boot_game_fast(int category, int i)
{
    if (saroo_api_level() < 4)
        return -1;
    ((saroo_boot_fn)SAROO_TABLE[0x34 / 4])(category, i);
    return -2;
}
typedef int  (*saroo_cdsave_fn)(char *name, int offset);
typedef int  (*saroo_cdload_fn)(char *name, int offset, int size);

/* The emulated CD drive's whole state, for save states (API level 6; also
   needs the STM32 firmware with SSCMD_CDSAVE): its buffer (every sector
   held, with its FAD and subheader), filters, partitions, sector lengths,
   play range and position, the CD block file system, HIRQ. The STM32 writes
   it into the file itself; no data goes through the Saturn. Call with the
   program's CD use stopped and no CD transfer open (refused then).
   saroo_cd_state_save: at offset of the file (-1: its end); returns the
   bytes written (about 2.4 KB per buffered sector, 480 KB at most), or < 0.
   saroo_cd_state_load: the record at offset, size bytes (0: any); the drive
   is as it was, playing again if it was. Returns 0, or < 0 (-2: another
   disc or firmware, nothing changed). */
static inline int saroo_cd_state_save(const char *name, int offset)
{
    if (saroo_api_level() < 6)
        return -1;
    return ((saroo_cdsave_fn)SAROO_TABLE[0x30 / 4])((char *)name, offset);
}

static inline int saroo_cd_state_load(const char *name, int offset, int size)
{
    if (saroo_api_level() < 6)
        return -1;
    return ((saroo_cdload_fn)SAROO_TABLE[0x38 / 4])((char *)name, offset, size);
}

/* Resets the console into the SAROO's own menu (auto-boot skipped once).
   Needs the firmware with auto-boot (phase 3 or newer). */
static inline int saroo_reboot_to_menu(void)
{
    return saroo_boot_game(-1, 0);
}

/* 1: switch to the console's own CD drive (the SAROO steps aside: no file
   or disk calls and no game list until switched back), 0: back to the
   SAROO's drive. */
static inline int saroo_cd_select(int real)
{
    if (saroo_api_level() < 2)
        return -1;
    return ((saroo_cdsel_fn)SAROO_TABLE[0x2C / 4])(real);
}

/* ---------------------------------------------------------------------------
 * Emulated hard disk (header 3): an image file on the SD card used as a disk
 * of 512-byte sectors, for an OS or anything that wants a block device.
 *
 *   saroo_disk hd;
 *   if (saroo_disk_open(&hd, "/SAROO/DISK.IMG") > 0)
 *       saroo_disk_read(&hd, 0, 1, sector_buf);      sector 0
 *
 * Make the image on a PC: any size up to 2 GB (2147483648 bytes, 4194304
 * sectors), a multiple of 512 bytes. In PowerShell, for the full 2 GB:
 *     fsutil file createnew O:\SAROO\DISK.IMG 2147483648
 * (images of exactly 2 GB need the STM32 firmware from phase 5.2 or newer;
 * 2 GB - 512 bytes works with phase 5). Smaller images open and seek faster.
 * saroo_disk_create() makes one from the Saturn (slow: about 1.3 s per MB). The image can hold any
 * filesystem; formatted as FAT on the PC it can be opened there too.
 *
 * Every write reaches the SD card before the call returns (the SAROO closes
 * the file after each call): no flush needed, and a power cut loses at most
 * the call in progress. Each call costs a request to the SAROO, so move
 * sectors in runs (e.g. 8-64 at a time) rather than one by one.
 * Buffers: 4-byte aligned, in work RAM or CS0 (not CS1). The rules at the top
 * apply (normal code, no CD read of your own in progress).
 *
 * Fast path (header 5): /SAROO/DISK.VHD goes through the FPGA's own disk
 * controller when the SAROO has one (FPGA hdc1 or newer, with mcuapp +
 * mcuusb.bin API 4, which map the image when the SAROO starts). Then a call
 * costs well under a millisecond plus the transfer, doesn't use the CD data
 * FIFO (so it works during CD reads, CD audio and with the console's own CD
 * drive on), and writes still reach the card before it returns. Anything
 * else (another path, an older FPGA, no mcuusb.bin, an image in pieces on
 * the card) uses the file calls as before. saroo_disk.fast says which.
 * ------------------------------------------------------------------------- */
#define SAROO_SECTOR        512u
#define SAROO_DISK_MAX      (1u << 22)                  /* sectors: 2 GB */

typedef struct
{
    const char     *path;       /* the image file (kept as a pointer) */
    unsigned int    sectors;    /* its size in sectors */
    int             fast;       /* 1: through the FPGA disk controller */
} saroo_disk;

/* [HDC] FPGA disk controller registers and its 8 KB buffer */
#define SAROO_HD_ID         SAROO_REG16(0x25807040u)    /* "HD" = 0x4844 (older FPGAs read "SR" here) */
#define SAROO_HD_LBA_H      SAROO_REG16(0x25807044u)
#define SAROO_HD_LBA_L      SAROO_REG16(0x25807046u)
#define SAROO_HD_COUNT      SAROO_REG16(0x25807048u)
#define SAROO_HD_CMD        SAROO_REG16(0x2580704Au)    /* 1 read, 2 write */
#define SAROO_HD_STAT       SAROO_REG16(0x2580704Cu)    /* bit 15 busy, 7-4 tag, 3-0 result (0 OK) */
#define SAROO_HD_SECT_H     SAROO_REG16(0x25807050u)    /* image size in sectors, 0 = no fast path */
#define SAROO_HD_SECT_L     SAROO_REG16(0x25807052u)
#define SAROO_HD_BUF        ((volatile unsigned int *)0x25804000u)
#define SAROO_HD_MAX        15u                         /* sectors per command (the 16th: the trailer) */
#define SAROO_HD_PATH       "/SAROO/DISK.VHD"           /* the one image the SAROO maps */

/* image sectors the controller offers, or 0 */
static inline unsigned int saroo_hd_sectors_(void)
{
    if (SAROO_ID != 0x5253u || SAROO_HD_ID != 0x4844u)
        return 0;
    return ((unsigned int)SAROO_HD_SECT_H << 16) | SAROO_HD_SECT_L;
}

static inline int saroo_same_(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

/* Retries the protocol needed (for tests and the log): a register write that
   read back wrong, a command the controller never took (header 6); a read
   whose trailer was stale (another command's), for another sector, or whose
   data didn't add up; a write the STM32 refused (header 7). */
static unsigned int saroo_hd_fix_regs_, saroo_hd_fix_cmd_, saroo_hd_seq_;
static unsigned int saroo_hd_bad_stale_, saroo_hd_bad_lba_, saroo_hd_bad_sum_, saroo_hd_bad_write_;
/* the STM32's own card-side counts (os131), from the last read's trailer:
   bits 15-0 card reads that didn't land (read again), 31-16 writes that
   didn't verify (written again) */
static unsigned int saroo_hd_card_;
/* os132: the STM32's FPGA register fixes: bits 15-0 re-reads, 23-16
   interrupts with nothing pending, 31-24 result rewrites */
static unsigned int saroo_hd_fmc_;

#define SAROO_HD_TRL        (SAROO_HD_BUF + 0x1E00u / 4u)   /* the trailer: the buffer's last sector */
#define SAROO_HD_MAGIC      0x48445431u                     /* "HDT1" */

/* One controller command with tag seq; returns 0 or < 0. Header 6 (os129)
   trusts no single bus cycle: LBA and count are read back before the
   command, the command carries a 4-bit tag that the STM32 echoes in the
   result, and only a result with this command's tag counts as done (header
   5 took any "not busy", and once read the previous command's data: a
   directory sector came back as zeros). A command that never showed up in
   HD_CMD is sent again. */
/* Header 10: elapsed time that a bad timer read can't fake. The disk loops
   sample the clock every few microseconds, so a step of 50 ms or more (or
   backwards) between two samples is a bad read: not counted, but counted
   here. HDTest 1.4: three -4 "timeouts" with no resend at all. */
static unsigned int saroo_hd_fix_time_;

static inline unsigned int saroo_hd_tick_(unsigned int *last, unsigned int *elapsed)
{
    unsigned int now = saroo_time_us(), d = now - *last;

    *last = now;
    if (d < 50000u)
        *elapsed += d;
    else
        ++saroo_hd_fix_time_;
    return *elapsed;
}

/* Header 12: a command is sent and waited for separately, so an overlapped
   read can send the next piece and copy the last one while it runs. cmd
   bits 11-8 go to the controller too (command 5's buffer half). */
static inline int saroo_hd_send_(unsigned int cmd, unsigned int lba, unsigned int n, unsigned int seq)
{
    unsigned int k;

    for (k = 0; ; k++)
    {
        SAROO_HD_LBA_H = (unsigned short)(lba >> 16);
        SAROO_HD_LBA_L = (unsigned short)lba;
        SAROO_HD_COUNT = (unsigned short)n;
        if (SAROO_HD_LBA_H == (unsigned short)(lba >> 16) && SAROO_HD_LBA_L == (unsigned short)lba
            && SAROO_HD_COUNT == (unsigned short)n)
            break;
        ++saroo_hd_fix_regs_;
        if (k >= 8u)
            return -3;
    }
    SAROO_HD_CMD = (unsigned short)((cmd & 0xfffu) | (seq << 12));
    return 0;
}

static inline int saroo_hd_wait_(unsigned int cmd, unsigned int seq)
{
    unsigned int last, el = 0, t1 = 0, st, c = (cmd & 0xfffu) | (seq << 12);

    last = saroo_time_us();
    for (;;)
    {
        unsigned int now;

        st = SAROO_HD_STAT;
        /* done: not busy with this tag, on two reads in a row (header 9) */
        if (!(st & 0x8000u) && ((st >> 4) & 15u) == seq && SAROO_HD_STAT == st)
            break;
        now = saroo_hd_tick_(&last, &el);           /* elapsed us, header 10 */
        if (now > 5000000u)                         /* 5 s: a slow card write is ~0.3 s */
            return -4;
        /* Stalled (header 9, os132): "done" with another tag for 2 ms, or busy
           for 0.4 s: the STM32 missed the command or one register access went
           wrong (HDTest 1.3 saw such a -4). Send it again: a read again gives
           the same data, a stray write is refused by the trailer check. */
        if ((!(st & 0x8000u) && now - t1 > 2000u) || ((st & 0x8000u) && now - t1 > 400000u))
        {
            ++saroo_hd_fix_cmd_;
            SAROO_HD_CMD = (unsigned short)c;
            t1 = now;
        }
    }
    return (st & 15u) ? -5 - (int)(st & 15u) : 0;
}

static inline int saroo_hd_cmd_(unsigned int cmd, unsigned int lba, unsigned int n, unsigned int seq)
{
    int r = saroo_hd_send_(cmd, lba, n, seq);

    return r < 0 ? r : saroo_hd_wait_(cmd, seq);
}
/* Header 7 (os130): every transfer is checked end to end. Up to 15 sectors
   per command; the buffer's last sector holds a trailer: "HDT1", the LBA,
   seq<<16 | cmd<<8 | count, and the sum of the data words. A write sends
   one and the STM32 refuses the write (result 4) unless the data it reads
   adds up; a read gets one and is retried unless it matches this command
   and the data copied out adds up. Up to 3 tries; each failure is counted
   and logged (/SAROO/saroo.log), so a fault is seen instead of handed on. */
static inline int saroo_hd_part_(unsigned int cmd, unsigned int lba, unsigned int n, unsigned int *p)
{
    volatile unsigned int *f = SAROO_HD_BUF;
    unsigned int i, sum, seq, tries;
    int r = -1;

    for (tries = 0u; tries < 3u; tries++)
    {
        saroo_hd_seq_ = (saroo_hd_seq_ % 15u) + 1u; /* 1..15: 0 is what a fresh controller reads */
        seq = saroo_hd_seq_;
        sum = 0u;
        if (cmd == 2u)
        {
            for (i = 0u; i < n * 128u; i++)
            {
                f[i] = p[i];
                sum += p[i];
            }
            SAROO_HD_TRL[0] = SAROO_HD_MAGIC;
            SAROO_HD_TRL[1] = lba;
            SAROO_HD_TRL[2] = (seq << 16) | (cmd << 8) | n;
            SAROO_HD_TRL[3] = sum;
            r = saroo_hd_cmd_(cmd, lba, n, seq);
            if (r == -9)                            /* result 4: the STM32's check refused it */
            {
                ++saroo_hd_bad_write_;
                saroo_logf("saroo_dev: disk write at %u (%u sectors) refused by the check, try %u\n", lba, n, tries + 1u);
                continue;
            }
            return r;
        }
        r = saroo_hd_cmd_(cmd, lba, n, seq);
        if (r < 0)
            return r;
        for (i = 0u; i < n * 128u; i++)
        {
            unsigned int w = f[i];

            p[i] = w;
            sum += w;
        }
        {
            unsigned int t0 = SAROO_HD_TRL[0], t1 = SAROO_HD_TRL[1], t2 = SAROO_HD_TRL[2], t3 = SAROO_HD_TRL[3];
            const char *why;

            if (t0 == SAROO_HD_MAGIC && t1 == lba && t2 == ((seq << 16) | (cmd << 8) | n) && t3 == sum)
            {
                saroo_hd_card_ = SAROO_HD_TRL[4];
                saroo_hd_fmc_ = SAROO_HD_TRL[5];
                return 0;
            }
            if (t0 != SAROO_HD_MAGIC || (t2 >> 16) != seq)
            {
                ++saroo_hd_bad_stale_;
                why = "stale trailer";
            }
            else if (t1 != lba || (t2 & 0xffffu) != ((cmd << 8) | n))
            {
                ++saroo_hd_bad_lba_;
                why = "other sector";
            }
            else
            {
                ++saroo_hd_bad_sum_;
                why = "bad data";
            }
            saroo_logf("saroo_dev: disk read at %u (%u sectors): %s (trailer %08x %u %08x %08x, sum %08x), try %u\n",
                       lba, n, why, t0, t1, t2, t3, sum, tries + 1u);
            r = -10;
        }
    }
    return r;
}

/* Header 12 (os137): overlapped reads. Command 5 reads up to 7 sectors into
   one half of the buffer (trailer in the half's last sector); while the
   STM32 fills one half the Saturn copies the other out (the buffer is
   dual-port RAM). Every piece is checked as in saroo_hd_part_; a bad piece is
   read again on its own (up to 3 tries) once the piece in flight is done.
   An older module answers command 5 with "bad command": then reads go one
   15-sector command at a time, as before. (A DMA copy-out was tried in
   os138: correct but slower, 19.0 ms for 64 sectors against 13.0, so the
   CPU copies and adds up in one pass.) */
#define SAROO_HD_OVL        7u
static unsigned int saroo_hd_ovl_;                  /* 0 not known yet, 1 yes, 2 no */

static inline int saroo_hd_ovl_get_(unsigned int lba, unsigned int n, unsigned int h, unsigned int seq, unsigned int *p)
{
    volatile unsigned int *f = SAROO_HD_BUF + h * 1024u, *tr = f + 7u * 128u;
    unsigned int i, sum = 0u, t0, t1, t2, t3;

    for (i = 0u; i < n * 128u; i++)
    {
        unsigned int w = f[i];

        p[i] = w;
        sum += w;
    }
    t0 = tr[0]; t1 = tr[1]; t2 = tr[2]; t3 = tr[3];
    if (t0 == SAROO_HD_MAGIC && t1 == lba && t2 == ((seq << 16) | (5u << 8) | n) && t3 == sum)
    {
        saroo_hd_card_ = tr[4];
        saroo_hd_fmc_ = tr[5];
        return 0;
    }
    if (t0 != SAROO_HD_MAGIC || (t2 >> 16) != seq)
        ++saroo_hd_bad_stale_;
    else if (t1 != lba || (t2 & 0xffffu) != ((5u << 8) | n))
        ++saroo_hd_bad_lba_;
    else
        ++saroo_hd_bad_sum_;
    saroo_logf("saroo_dev: overlapped read at %u (%u sectors, half %u): bad (trailer %08x %u %08x %08x, sum %08x)\n",
               lba, n, h, t0, t1, t2, t3, sum);
    return -10;
}

static inline unsigned int saroo_hd_next_seq_(void)
{
    saroo_hd_seq_ = (saroo_hd_seq_ % 15u) + 1u;
    return saroo_hd_seq_;
}

/* reads count sectors (> 0) from lba; returns count, -6 if the module has no
   command 5, or another error < 0 */
static inline int saroo_hd_read_ovl_(unsigned int lba, unsigned int count, unsigned int *p)
{
    unsigned int done = 0u, n, h = 0u, seq, nn, nh = 0u, nseq = 0u, tries, waited;
    int r;

    n = count < SAROO_HD_OVL ? count : SAROO_HD_OVL;
    seq = saroo_hd_next_seq_();
    r = saroo_hd_cmd_(5u, lba, n, seq);
    if (r < 0)
        return r;
    for (;;)
    {
        /* piece (lba + done, n) is in half h: send the next one, copy this one */
        nn = count - done - n;
        if (nn > SAROO_HD_OVL)
            nn = SAROO_HD_OVL;
        waited = 0u;
        if (nn)
        {
            nh = h ^ 1u;
            nseq = saroo_hd_next_seq_();
            r = saroo_hd_send_(5u | (nh << 8), lba + done + n, nn, nseq);
            if (r < 0)
                return r;
        }
        if (saroo_hd_ovl_get_(lba + done, n, h, seq, p + done * 128u) < 0)
        {
            if (nn)
            {
                r = saroo_hd_wait_(5u | (nh << 8), nseq);
                if (r < 0)
                    return r;
                waited = 1u;
            }
            for (tries = 1u; ; tries++)
            {
                if (tries >= 3u)
                    return -10;
                seq = saroo_hd_next_seq_();
                r = saroo_hd_cmd_(5u | (h << 8), lba + done, n, seq);
                if (r < 0)
                    return r;
                if (saroo_hd_ovl_get_(lba + done, n, h, seq, p + done * 128u) == 0)
                    break;
            }
        }
        done += n;
        if (!nn)
            return (int)count;
        if (!waited)
        {
            r = saroo_hd_wait_(5u | (nh << 8), nseq);
            if (r < 0)
                return r;
        }
        n = nn;
        h = nh;
        seq = nseq;
    }
}

/* Header 13 (os141): overlapped writes. Command 6 writes up to 7 sectors
   from one half of the buffer (trailer in the half's last sector); while
   the STM32 checks and writes one half the Saturn fills the other. A piece
   the STM32 refuses (its check failed) is filled and sent again on its own,
   up to 3 tries. Probed once with an invalid trailer, so the probe itself
   can never write: the os141 module refuses it (-9), an older one answers
   "bad command" (-6) and writes go one 15-sector command at a time. */
static unsigned int saroo_hd_ovlw_;                 /* 0 not known yet, 1 yes, 2 no */

static inline void saroo_hd_wfill_(unsigned int lba, unsigned int n, unsigned int h, unsigned int seq, const unsigned int *p)
{
    volatile unsigned int *f = SAROO_HD_BUF + h * 1024u, *tr = f + 7u * 128u;
    unsigned int i, sum = 0u;

    for (i = 0u; i < n * 128u; i++)
    {
        unsigned int w = p[i];

        f[i] = w;
        sum += w;
    }
    tr[0] = SAROO_HD_MAGIC;
    tr[1] = lba;
    tr[2] = (seq << 16) | (6u << 8) | n;
    tr[3] = sum;
}

static inline int saroo_hd_write_ovl_(unsigned int lba, unsigned int count, const unsigned int *p)
{
    unsigned int done = 0u, n, h = 0u, seq, nn, nh = 0u, nseq = 0u, tries;
    int r;

    n = count < SAROO_HD_OVL ? count : SAROO_HD_OVL;
    seq = saroo_hd_next_seq_();
    saroo_hd_wfill_(lba, n, h, seq, p);
    r = saroo_hd_send_(6u, lba, n, seq);
    if (r < 0)
        return r;
    for (;;)
    {
        /* piece (lba + done, n) is being written from half h: fill the next */
        nn = count - done - n;
        if (nn > SAROO_HD_OVL)
            nn = SAROO_HD_OVL;
        if (nn)
        {
            nh = h ^ 1u;
            nseq = saroo_hd_next_seq_();
            saroo_hd_wfill_(lba + done + n, nn, nh, nseq, p + (done + n) * 128u);
        }
        r = saroo_hd_wait_(6u | (h << 8), seq);
        for (tries = 1u; r == -9 && tries < 3u; tries++)
        {
            ++saroo_hd_bad_write_;
            saroo_logf("saroo_dev: overlapped write at %u (%u sectors, half %u) refused by the check, try %u\n",
                       lba + done, n, h, tries);
            seq = saroo_hd_next_seq_();
            saroo_hd_wfill_(lba + done, n, h, seq, p + done * 128u);
            r = saroo_hd_cmd_(6u | (h << 8), lba + done, n, seq);
        }
        if (r < 0)
            return r;
        done += n;
        if (!nn)
            return (int)count;
        r = saroo_hd_send_(6u | (nh << 8), lba + done, nn, nseq);
        if (r < 0)
            return r;
        n = nn;
        h = nh;
        seq = nseq;
    }
}
static inline int saroo_hd_xfer_(unsigned int cmd, unsigned int lba, unsigned int count, void *buf)
{
    unsigned int *p = (unsigned int *)buf;
    unsigned int done, n;
    int r;

    if (cmd == 1u && count > SAROO_HD_OVL && saroo_hd_ovl_ != 2u)
    {
        if (saroo_hd_ovl_ == 0u)                    /* first use: does the module know command 5? */
        {
            r = saroo_hd_cmd_(5u, 0u, 1u, saroo_hd_next_seq_());
            saroo_hd_ovl_ = (r == 0) ? 1u : 2u;
        }
        if (saroo_hd_ovl_ == 1u)
            return saroo_hd_read_ovl_(lba, count, p);
    }
    if (cmd == 2u && count > SAROO_HD_OVL && saroo_hd_ovlw_ != 2u)
    {
        if (saroo_hd_ovlw_ == 0u)                   /* first use: does the module know command 6? */
        {
            SAROO_HD_BUF[7u * 128u] = 0u;           /* half 0's trailer: no magic, so nothing is written */
            r = saroo_hd_cmd_(6u, 0u, 1u, saroo_hd_next_seq_());
            saroo_hd_ovlw_ = (r == -9) ? 1u : 2u;
        }
        if (saroo_hd_ovlw_ == 1u)
            return saroo_hd_write_ovl_(lba, count, p);
    }
    for (done = 0u; done < count; done += n)
    {
        n = count - done;
        if (n > SAROO_HD_MAX)
            n = SAROO_HD_MAX;
        r = saroo_hd_part_(cmd, lba + done, n, p + done * 128u);
        if (r < 0)
            return r;
    }
    return (int)count;
}
/* 1 if sector n of the image exists (reads its last 4 bytes) */
static inline int saroo_disk_has_(const char *path, unsigned int n)
{
    unsigned int w;

    return saroo_read_file(path, (int)(n * SAROO_SECTOR + SAROO_SECTOR - 4u), 4, &w) == 4;
}

/* Opens an image: finds its size (about 25 small reads, once). Returns the
   number of sectors, or < 0 (no SAROO, no file, smaller than one sector). */
static inline int saroo_disk_open(saroo_disk *d, const char *path)
{
    unsigned int lo, hi;

    d->path = path;
    d->sectors = 0;
    d->fast = 0;
    if (!saroo_present())
        return -1;
    if (saroo_same_(path, SAROO_HD_PATH) && (lo = saroo_hd_sectors_()) != 0u)
    {
        d->sectors = (lo > SAROO_DISK_MAX) ? SAROO_DISK_MAX : lo;
        d->fast = 1;                        /* the STM32 measured it when it mapped it */
        return (int)d->sectors;
    }
    if (!saroo_disk_has_(path, 0))
        return -2;
    lo = 1;                                 /* sectors 0 .. lo-1 exist */
    while (lo < SAROO_DISK_MAX && saroo_disk_has_(path, lo * 2u - 1u))
        lo *= 2u;
    hi = (lo < SAROO_DISK_MAX) ? lo * 2u - 1u : SAROO_DISK_MAX;   /* sector hi-1.. may not */
    while (hi - lo > 0u)                    /* largest count with all sectors present */
    {
        unsigned int mid = lo + (hi - lo + 1u) / 2u;

        if (saroo_disk_has_(path, mid - 1u))
            lo = mid;
        else
            hi = mid - 1u;
    }
    d->sectors = lo;
    return (int)lo;
}

/* Reads count sectors from sector lba. Returns count, or < 0 (outside the
   image, busy, SD error). */
static inline int saroo_disk_read(const saroo_disk *d, unsigned int lba, unsigned int count, void *buf)
{
    int n;

    if (count == 0u || count >= SAROO_DISK_MAX || lba >= d->sectors || count > d->sectors - lba)
        return -1;
    if (d->fast)
        return saroo_hd_xfer_(1u, lba, count, buf);
    n = saroo_read_file(d->path, (int)(lba * SAROO_SECTOR), (int)(count * SAROO_SECTOR), buf);
    return (n == (int)(count * SAROO_SECTOR)) ? (int)count : (n < 0 ? n : -3);
}

/* Writes count sectors at sector lba. Returns count, or < 0. Never grows the
   image. */
static inline int saroo_disk_write(const saroo_disk *d, unsigned int lba, unsigned int count, const void *buf)
{
    int n;

    if (count == 0u || count >= SAROO_DISK_MAX || lba >= d->sectors || count > d->sectors - lba)
        return -1;
    if (d->fast)
        return saroo_hd_xfer_(2u, lba, count, (void *)buf);
    n = saroo_write_at(d->path, (int)(lba * SAROO_SECTOR), buf, (int)(count * SAROO_SECTOR));
    return (n == (int)(count * SAROO_SECTOR)) ? (int)count : (n < 0 ? n : -3);
}

/* Creates (or replaces) an image of sectors sectors from the Saturn, filled
   from buf (buf_bytes, a multiple of 512: zero it for an empty disk), then
   opens it. Takes about 1.3 s per MB. Returns the sectors, or < 0. */
static inline int saroo_disk_create(saroo_disk *d, const char *path, unsigned int sectors,
                                    const void *buf, unsigned int buf_bytes)
{
    unsigned int done = 0, per = buf_bytes / SAROO_SECTOR;
    int n;

    if (!saroo_present() || per == 0u || sectors == 0u || sectors > SAROO_DISK_MAX)
        return -1;
    while (done < sectors)
    {
        unsigned int k = (sectors - done < per) ? sectors - done : per;

        n = (done == 0u) ? saroo_write_file(path, buf, (int)(k * SAROO_SECTOR))
                         : saroo_append_file(path, buf, (int)(k * SAROO_SECTOR));
        if (n != (int)(k * SAROO_SECTOR))
            return n < 0 ? n : -3;
        done += k;
    }
    return saroo_disk_open(d, path);
}

/* Header 14 (os147): the remote desktop link, for Saturn OS and its PC
   viewer (tools/saturn_os/sarview.py) over the SAROO's USB socket. It goes
   through the disk controller's buffer, so it needs the os147 module
   (mcuusb.bin) with DISK.VHD mapped (the fast disk path working).
   saroo_link_poll() fetches the viewer's input (call it once a frame):
   0 with in->on set while a viewer is there. saroo_link_send() hands up to
   SAROO_LINK_MAX bytes to the PC: 0 sent, -10 no room on the link yet (try
   again later), -11 no viewer, -9 refused by the check. Once the module
   turns out not to know them, both return -1 for good. */
#define SAROO_LINK_MAX      3584u
#define SAROO_LINK_IN_MAGIC 0x52494E31u                     /* "RIN1" */

typedef struct
{
    unsigned int  on, pointer, x, y, buttons, cmd, arg, nkeys, sent, full;
    unsigned char keys[16];
} saroo_link_in;

static unsigned int saroo_link_no_;

static inline int saroo_link_ready_(void)
{
    return !saroo_link_no_ && saroo_present() && saroo_hd_sectors_() != 0u;
}

static inline int saroo_link_poll(saroo_link_in *in)
{
    volatile unsigned int *f = SAROO_HD_BUF;                /* half 0 */
    unsigned int seq, i;
    int r;

    in->on = in->pointer = in->buttons = in->cmd = in->nkeys = 0u;
    if (!saroo_link_ready_())
        return -1;
    seq = saroo_hd_next_seq_();
    f[0] = 0u;                                              /* no stale answer can pass */
    r = saroo_hd_cmd_(8u, 0u, 1u, seq);
    if (r == -6 || r == -8)                                 /* an older module: no link */
    {
        saroo_link_no_ = 1u;
        return -1;
    }
    if (r < 0)
        return r;
    if (f[0] != SAROO_LINK_IN_MAGIC || f[1] != ((seq << 16) | (8u << 8) | 1u))
        return -12;
    in->on = f[2] & 1u;
    in->pointer = (f[2] >> 1) & 1u;
    in->x = f[3] >> 16;
    in->y = f[3] & 0xffffu;
    in->buttons = f[4];
    in->cmd = f[5];
    in->arg = f[6];
    in->nkeys = f[7] > 16u ? 16u : f[7];
    for (i = 0u; i < in->nkeys; i++)
        in->keys[i] = (unsigned char)(f[8u + i / 4u] >> (24u - 8u * (i % 4u)));
    in->sent = f[12];
    in->full = f[13];
    return 0;
}

static inline int saroo_link_send(const void *buf, unsigned int len)
{
    volatile unsigned int *f = SAROO_HD_BUF + 1024u, *tr = f + 7u * 128u;   /* half 1 */
    const unsigned char *p = (const unsigned char *)buf;
    unsigned int i, nw = (len + 3u) / 4u, sum = 0u, w, seq;
    int r;

    if (!saroo_link_ready_() || len == 0u || len > SAROO_LINK_MAX)
        return -1;
    if (((unsigned int)p & 3u) == 0u && (len & 3u) == 0u)
        for (i = 0u; i < nw; i++)
        {
            w = ((const unsigned int *)p)[i];
            f[i] = w;
            sum += w;
        }
    else
        for (i = 0u; i < nw; i++)
        {
            unsigned int k, b = i * 4u;

            for (w = 0u, k = 0u; k < 4u; k++)
                w = (w << 8) | (b + k < len ? p[b + k] : 0u);
            f[i] = w;
            sum += w;
        }
    seq = saroo_hd_next_seq_();
    tr[0] = SAROO_HD_MAGIC;
    tr[1] = len;
    tr[2] = (seq << 16) | (7u << 8) | 1u;
    tr[3] = sum;
    r = saroo_hd_cmd_(7u | (1u << 8), len, 1u, seq);
    if (r == -6 || r == -8)
        saroo_link_no_ = 1u;
    return r;
}

#endif
