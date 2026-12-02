/*
 * saroo_dev.h - SD card files, a log file and the timing monitor for Saturn
 * homebrew running on a SAROO (saturn-owned-sdram phase 5 firmware or newer).
 *
 * One header, no library: it calls the SAROO's resident code through the
 * function table at 0x02000F04 (the SAROO fills it when a game or a BIN
 * starts) and reads the FPGA's registers at 0x25807000.
 *
 *   if (saroo_present()) {
 *       saroo_log("level 1 loaded\n");                 // appends to /SAROO/saroo.log
 *       int n = saroo_read_file("/SAROO/DATA/MAP01.BIN", 0, 0, (void *)0x00200000);
 *       saroo_write_file("/SAROO/DATA/SAVE.BIN", buf, 2048);
 *   }
 *
 * Rules
 *  - Call from normal code, not from an interrupt handler, with no CD read of
 *    your own in progress: file transfers share the CD data FIFO with CD
 *    reads. If a CD transfer is open the SAROO refuses (the call returns < 0)
 *    rather than mix the two.
 *  - Paths are FAT paths on the SD card, e.g. "/SAROO/DATA/X.BIN" (max ~110
 *    characters). The SAROO creates files but not directories.
 *  - A transfer of N KB takes roughly N/400 s (measure with SAROO-DevTest).
 *  - Don't overwrite 0x22000000-0x22000FFF (CS0): the table and the cart
 *    header copy live there (phase 4 layout). CS1 0x24000000-0x24FEFFFF is
 *    the SAROO's own: never write it.
 *
 * Based on tpunix/SAROO (GPL-3.0). This header: public domain.
 */
#ifndef SAROO_DEV_H
#define SAROO_DEV_H

#define SAROO_REG16(a)      (*(volatile unsigned short *)(a))
#define SAROO_ID            SAROO_REG16(0x25807000u)    /* "SR" = 0x5253 on a SAROO */
#define SAROO_MON           SAROO_REG16(0x25807020u)    /* timing monitor: write sel, read 32 bits */
#define SAROO_MON_LO        SAROO_REG16(0x25807022u)
#define SAROO_MAP           SAROO_REG16(0x25807024u)    /* memory map: 2 = phase 4 layout */

#define SAROO_TABLE         ((volatile unsigned int *)0x02000F00u)
#define SAROO_TABLE_MAGIC   0x53523035u                 /* 'SR05' at 0x02000F40 */

typedef int (*saroo_read_fn)(char *name, int offset, int size, void *buf);
typedef int (*saroo_write_fn)(char *name, int offset, int size, void *buf);
typedef int (*saroo_log_fn)(const char *text);
typedef int (*saroo_printk_fn)(const char *fmt, ...);

/* 1: running on a SAROO whose firmware filled the phase 5 table */
static inline int saroo_present(void)
{
    return SAROO_ID == 0x5253u && SAROO_TABLE[0x40 / 4] == SAROO_TABLE_MAGIC;
}

/* Read size bytes from offset of a file to buf (size 0: to the end of the
   file). Returns the bytes read, or < 0 (no file, or busy). */
static inline int saroo_read_file(const char *name, int offset, int size, void *buf)
{
    return ((saroo_read_fn)SAROO_TABLE[0x08 / 4])((char *)name, offset, size, buf);
}

/* Create (or truncate) a file and write size bytes. Returns the bytes
   written, or < 0. */
static inline int saroo_write_file(const char *name, const void *buf, int size)
{
    return ((saroo_write_fn)SAROO_TABLE[0x0C / 4])((char *)name, -1, size, (void *)buf);
}

/* Write size bytes at offset of an existing file (created if missing). */
static inline int saroo_write_at(const char *name, int offset, const void *buf, int size)
{
    return ((saroo_write_fn)SAROO_TABLE[0x0C / 4])((char *)name, offset, size, (void *)buf);
}

/* Append size bytes to the end of a file (created if missing). */
static inline int saroo_append_file(const char *name, const void *buf, int size)
{
    return ((saroo_write_fn)SAROO_TABLE[0x0C / 4])((char *)name, -2, size, (void *)buf);
}

/* Append a text to /SAROO/saroo.log (a debug console without a serial
   adapter). Returns the bytes written, or < 0. */
static inline int saroo_log(const char *text)
{
    return ((saroo_log_fn)SAROO_TABLE[0x10 / 4])(text);
}

/* printf-style output to the SAROO's serial port (only seen with a serial
   adapter on the STM32's debug UART). */
#define saroo_printk(...)   (((saroo_printk_fn)SAROO_TABLE[0x3C / 4])(__VA_ARGS__))

/* FPGA timing monitor counter sel (0 reads, 1 longest read in clocks, 2
   closest margin, 5 late reads, 30 Saturn resets ...), see abusmon.v.
   clear = 1 also clears the counters. */
static inline unsigned int saroo_monitor(int sel, int clear)
{
    SAROO_MON = (unsigned short)((clear ? 0x8000u : 0u) | (sel & 31));
    return ((unsigned int)SAROO_MON << 16) | SAROO_MON_LO;
}

#endif
