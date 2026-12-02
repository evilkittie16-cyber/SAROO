/*
 * Saturn OS boot loader 0.1 (public domain).
 *
 * Started by the SAROO menu's BIN mode from /SAROO/BIN/BOOT@200000.BIN: the
 * menu loads it to low work RAM 0x00200000 and calls it. It opens the hard
 * disk (/SAROO/DISK.VHD), finds the FAT16 partition, reads KERNEL.BIN from
 * its root directory to high work RAM 0x06004000 and starts it there (a
 * jo engine program's raw binary, cd/0.bin).
 *
 * On an error: the screen turns red and /SAROO/saroo.log says why.
 * No .bss is cleared (nothing does it for a BIN): every variable is set
 * before it is read.
 */
#include "saroo_dev.h"

#define DISK_PATH   "/SAROO/DISK.VHD"
#define KERNEL_RUN  0x06004000u
#define KERNEL_DST  ((unsigned char *)0x26004000u)  /* the same RAM, cache-through */
#define KERNEL_MAX  (0x060F0000u - 0x06004000u)     /* below the jo stack */
#define REG16(a)    (*(volatile unsigned short *)(a))

static unsigned int sec[128];                       /* one sector, 4-byte aligned */
static saroo_disk   hd;
static unsigned int fat_lba, fat_cached;

static unsigned int rd16(const void *p, int o)
{
    const unsigned char *b = (const unsigned char *)p + o;
    return b[0] | (b[1] << 8);
}

static unsigned int rd32(const void *p, int o)
{
    return rd16(p, o) | (rd16(p, o + 2) << 16);
}

static void fail(const char *why)
{
    saroo_log("BOOT 0.1: ");
    saroo_log(why);
    saroo_log("\n");
    REG16(0x25f80020) = 0;                          /* no layers */
    REG16(0x25f800f0) = 0; REG16(0x25f800f2) = 0;   /* sprites hidden */
    REG16(0x25f800f4) = 0; REG16(0x25f800f6) = 0;
    REG16(0x25f800ec) = 0;                          /* no colour calculation */
    REG16(0x25f80110) = 0;                          /* no colour offset */
    REG16(0x25e7fffe) = 0x801f;                     /* back screen: red */
    REG16(0x25f800ac) = 0x0003;
    REG16(0x25f800ae) = 0xffff;
    REG16(0x25f80000) = 0x8000;                     /* 320 x 224, display on */
    for (;;)
        ;
}

static void read_sector(unsigned int lba)
{
    if (saroo_disk_read(&hd, lba, 1, sec) != 1)
        fail("disk read error");
}

/* FAT16 entry of cluster c */
static unsigned int fat_next(unsigned int c)
{
    unsigned int lba = fat_lba + (c >> 8);

    if (lba != fat_cached)
    {
        read_sector(lba);
        fat_cached = lba;
    }
    return rd16(sec, (c & 255) * 2);
}

static int name_is(const unsigned char *e, const char *n83)
{
    int i;

    for (i = 0; i < 11; i++)
        if (e[i] != (unsigned char)n83[i])
            return 0;
    return 1;
}

static void boot(void)
{
    unsigned int part, spc, root_lba, root_secs, data_lba, i, k;
    unsigned int cluster = 0, size = 0, done;
    unsigned char *dst;

    if (saroo_api_level() < 1)
        fail("needs the SAROO saturn-owned-sdram firmware (phase 5.1 or newer)");
    if (saroo_disk_open(&hd, DISK_PATH) <= 0)
        fail("no /SAROO/DISK.VHD (make it with tools/saturn_os/mkdisk.py)");

    read_sector(0);                                 /* MBR */
    if (rd16(sec, 510) != 0xAA55)
        fail("DISK.VHD has no partition table");
    part = rd32(sec, 0x1C6);
    i = ((unsigned char *)sec)[0x1C2];
    if (i != 0x04 && i != 0x06 && i != 0x0E)
        fail("partition 1 is not FAT16");

    read_sector(part);                              /* FAT16 boot sector */
    if (rd16(sec, 11) != 512)
        fail("FAT16 volume with sectors other than 512 bytes");
    spc = ((unsigned char *)sec)[13];
    fat_lba = part + rd16(sec, 14);
    root_lba = fat_lba + ((unsigned char *)sec)[16] * rd16(sec, 22);
    root_secs = (rd16(sec, 17) * 32 + 511) >> 9;
    data_lba = root_lba + root_secs;
    fat_cached = 0xFFFFFFFFu;

    for (i = 0; i < root_secs && !cluster; i++)     /* root directory */
    {
        read_sector(root_lba + i);
        for (k = 0; k < 512; k += 32)
        {
            const unsigned char *e = (const unsigned char *)sec + k;

            if (e[0] == 0)
                fail("no KERNEL.BIN in the disk's root directory");
            if (e[0] != 0xE5 && !(e[11] & 0x18) && name_is(e, "KERNEL  BIN"))
            {
                cluster = rd16(e, 26);
                size = rd32(e, 28);
                break;
            }
        }
    }
    if (!cluster || !size)
        fail("no KERNEL.BIN in the disk's root directory");
    if (size > KERNEL_MAX)
        fail("KERNEL.BIN is larger than 960 KB");

    dst = KERNEL_DST;
    for (done = 0; done < size; done += spc * 512)  /* one cluster per call */
    {
        if (cluster < 2 || cluster >= 0xFFF8)
            fail("KERNEL.BIN's cluster chain ends early");
        if (saroo_disk_read(&hd, data_lba + (cluster - 2) * spc, spc, dst) != (int)spc)
            fail("disk read error in KERNEL.BIN");
        dst += spc * 512;
        cluster = fat_next(cluster);
    }

    saroo_logf("BOOT 0.1: KERNEL.BIN %u bytes loaded, starting it\n", size);
    *(volatile unsigned char *)0xFFFFFE92 = 0x10;   /* purge the cache */
    *(volatile unsigned char *)0xFFFFFE92 = 0x01;
    ((void (*)(void))KERNEL_RUN)();
}

/* entry: the first bytes of the binary */
void start(void) __attribute__((section(".text.start")));
void start(void)
{
    boot();
    for (;;)
        ;
}
