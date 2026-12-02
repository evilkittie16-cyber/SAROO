/*
 * Saturn OS: FatFs disk driver for the SAROO hard disk (public domain).
 * Drive 0 = /SAROO/DISK.VHD through saroo_dev.h (512-byte sectors; the
 * VHD footer in the last sector is outside the FAT partition). Buffers that
 * are not 4-byte aligned go through a bounce buffer, as the SAROO's calls
 * need aligned ones.
 */
#include "ff.h"
#include "diskio.h"
#include "saroo_dev.h"

#define DISK_PATH   "/SAROO/DISK.VHD"
#define BOUNCE      16                              /* sectors */

static saroo_disk   hd;
static int          ready;
static unsigned int bounce[BOUNCE * 128];

DSTATUS disk_status(BYTE pdrv)
{
    return (pdrv == 0 && ready) ? 0 : STA_NOINIT;
}

DSTATUS disk_initialize(BYTE pdrv)
{
    if (pdrv != 0)
        return STA_NOINIT;
    if (!ready)
        ready = saroo_disk_open(&hd, DISK_PATH) > 0;
    return ready ? 0 : STA_NOINIT;
}

static void copy(void *d, const void *s, unsigned int n)
{
    unsigned char *dp = (unsigned char *)d;
    const unsigned char *sp = (const unsigned char *)s;

    while (n--)
        *dp++ = *sp++;
}

DRESULT disk_read(BYTE pdrv, BYTE *buff, LBA_t sector, UINT count)
{
    if (pdrv != 0 || !ready)
        return RES_NOTRDY;
    if (((unsigned int)buff & 3) == 0)
        return saroo_disk_read(&hd, sector, count, buff) == (int)count ? RES_OK : RES_ERROR;
    while (count)
    {
        UINT n = count > BOUNCE ? BOUNCE : count;

        if (saroo_disk_read(&hd, sector, n, bounce) != (int)n)
            return RES_ERROR;
        copy(buff, bounce, n * 512);
        buff += n * 512;
        sector += n;
        count -= n;
    }
    return RES_OK;
}

DRESULT disk_write(BYTE pdrv, const BYTE *buff, LBA_t sector, UINT count)
{
    if (pdrv != 0 || !ready)
        return RES_NOTRDY;
    if (((unsigned int)buff & 3) == 0)
        return saroo_disk_write(&hd, sector, count, buff) == (int)count ? RES_OK : RES_ERROR;
    while (count)
    {
        UINT n = count > BOUNCE ? BOUNCE : count;

        copy(bounce, buff, n * 512);
        if (saroo_disk_write(&hd, sector, n, bounce) != (int)n)
            return RES_ERROR;
        buff += n * 512;
        sector += n;
        count -= n;
    }
    return RES_OK;
}

DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void *buff)
{
    if (pdrv != 0 || !ready)
        return RES_NOTRDY;
    switch (cmd)
    {
    case CTRL_SYNC:                                 /* every write is on the card already */
        return RES_OK;
    case GET_SECTOR_COUNT:
        *(LBA_t *)buff = hd.sectors;
        return RES_OK;
    case GET_SECTOR_SIZE:
        *(WORD *)buff = 512;
        return RES_OK;
    case GET_BLOCK_SIZE:
        *(DWORD *)buff = 1;
        return RES_OK;
    }
    return RES_PARERR;
}
