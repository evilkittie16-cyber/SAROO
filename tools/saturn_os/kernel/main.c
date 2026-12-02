/*******************************************************************
* Saturn OS kernel 0.1 (phase 2): boots from the SAROO hard disk.
*
* Loaded by the boot loader (BOOT@200000.BIN) from KERNEL.BIN on
* /SAROO/DISK.VHD. Mounts the disk's FAT16 partition with FatFs, counts
* its boots in BOOTS.TXT (a write test) and lists the files:
*
*   UP/DOWN  move     A  open a folder     B  back to the parent folder
*
* Public domain. FatFs R0.15 (C) ChaN, BSD-style licence (ff.c).
*******************************************************************/
#include <jo/jo.h>
#include "saroo_dev.h"
#include "ff.h"

#define VERSION     "0.1"
#define MAX_ENTRIES 200
#define ROWS        16

typedef struct
{
    char            name[40];
    unsigned int    size;
    int             dir;
} entry;

static FATFS        fs;
static entry        list[MAX_ENTRIES];
static int          count, cursor, top, mounted, boots;
static char         label[24], path[64];
static unsigned int free_mb, total_mb;
static FRESULT      mount_res;

static void copy_str(char *d, const char *s, int max)
{
    int i;

    for (i = 0; i < max - 1 && s[i]; i++)
        d[i] = s[i];
    d[i] = 0;
}

static void read_dir(void)
{
    DIR     dir;
    FILINFO fi;

    count = cursor = top = 0;
    if (f_opendir(&dir, "") != FR_OK)
        return;
    while (count < MAX_ENTRIES && f_readdir(&dir, &fi) == FR_OK && fi.fname[0])
    {
        copy_str(list[count].name, fi.fname, sizeof(list[count].name));
        list[count].size = fi.fsize;
        list[count].dir = (fi.fattrib & AM_DIR) != 0;
        ++count;
    }
    f_closedir(&dir);
    f_getcwd(path, sizeof(path));
    jo_clear_screen();
}

/* BOOTS.TXT holds the number of boots: read, add one, write back */
static void count_boot(void)
{
    FIL  f;
    char buf[16];
    UINT n = 0;
    int  i;

    boots = 0;
    if (f_open(&f, "/BOOTS.TXT", FA_READ) == FR_OK)
    {
        f_read(&f, buf, sizeof(buf) - 1, &n);
        f_close(&f);
        for (i = 0; i < (int)n && buf[i] >= '0' && buf[i] <= '9'; i++)
            boots = boots * 10 + (buf[i] - '0');
    }
    ++boots;
    jo_sprintf(buf, "%d\r\n", boots);
    if (f_open(&f, "/BOOTS.TXT", FA_WRITE | FA_CREATE_ALWAYS) == FR_OK)
    {
        f_write(&f, buf, jo_strlen(buf), &n);
        f_close(&f);
    }
}

static void draw(void)
{
    int i;

    jo_printf(1, 1, "SATURN OS %s   BOOT %d        ", VERSION, boots);
    if (!mounted)
    {
        jo_printf(1, 3, "DISK.VHD NOT MOUNTED (FATFS ERROR %d)", (int)mount_res);
        jo_printf(1, 4, "MAKE IT WITH TOOLS/SATURN_OS/MKDISK.PY");
        return;
    }
    jo_printf(1, 2, "%-11s %4u OF %4u MB FREE    ", label, free_mb, total_mb);
    jo_printf(1, 3, "%-38s", path);
    for (i = 0; i < ROWS; i++)
    {
        int e = top + i;

        if (e < count)
        {
            if (list[e].dir)
                jo_printf_with_color(1, 5 + i, e == cursor ? JO_COLOR_INDEX_Yellow : JO_COLOR_INDEX_White,
                                     "%s %-24s  <DIR>   ", e == cursor ? ">" : " ", list[e].name);
            else
                jo_printf_with_color(1, 5 + i, e == cursor ? JO_COLOR_INDEX_Yellow : JO_COLOR_INDEX_White,
                                     "%s %-24s %9u", e == cursor ? ">" : " ", list[e].name, list[e].size);
        }
        else
            jo_printf(1, 5 + i, "                                       ");
    }
    jo_printf(1, 22, "%d ITEMS                    ", count);
    jo_printf(1, 24, "A:OPEN FOLDER  B:PARENT FOLDER");
}

static void step(void)
{
    if (!mounted)
        return;
    if (jo_is_pad1_key_down(JO_KEY_DOWN) && cursor + 1 < count)
    {
        if (++cursor >= top + ROWS)
            ++top;
    }
    if (jo_is_pad1_key_down(JO_KEY_UP) && cursor > 0)
    {
        if (--cursor < top)
            --top;
    }
    if (jo_is_pad1_key_down(JO_KEY_A) && count > 0 && list[cursor].dir)
    {
        if (f_chdir(list[cursor].name) == FR_OK)
            read_dir();
    }
    if (jo_is_pad1_key_down(JO_KEY_B))
    {
        if (f_chdir("..") == FR_OK)
            read_dir();
    }
}

void jo_main(void)
{
    DWORD   nclst;
    FATFS   *pfs;

    jo_core_init(JO_COLOR_Black);
    saroo_logf("Saturn OS %s: kernel started (API level %d)\n", VERSION, saroo_api_level());
    mount_res = f_mount(&fs, "", 1);
    mounted = (mount_res == FR_OK);
    if (mounted)
    {
        label[0] = 0;
        f_getlabel("", label, 0);
        if (f_getfree("", &nclst, &pfs) == FR_OK)
        {
            free_mb = (unsigned int)(nclst * pfs->csize / 2048u);
            total_mb = (unsigned int)((pfs->n_fatent - 2) * pfs->csize / 2048u);
        }
        count_boot();
        read_dir();
        saroo_logf("Saturn OS %s: disk %s mounted, %u of %u MB free, boot %d, %d items in /\n",
                   VERSION, label, free_mb, total_mb, boots, count);
    }
    else
        saroo_logf("Saturn OS %s: mounting DISK.VHD failed (FatFs %d)\n", VERSION, (int)mount_res);
    jo_core_add_callback(step);
    jo_core_add_callback(draw);
    jo_core_run();
}
