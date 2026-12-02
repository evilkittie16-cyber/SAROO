/*******************************************************************
* Saturn OS kernel 0.3 (phase 4): the desktop, with a pointer.
*
* Loaded by the boot loader from KERNEL.BIN on /SAROO/DISK.VHD (the SAROO
* starts it at power-on and reset, phase 3). The desktop holds three icons:
*
*   Hard disk   the files on DISK.VHD (FAT16, FatFs)
*   Games       a drawer with a cover icon for every CD image on the SD card;
*               A boots the game; reset during the game comes back here,
*               with the drawer open on the same game (STATE.CFG)
*   SAROO       resets into the SAROO's own menu
*
*   The pad's d-pad (or a Shuttle Mouse in port 1) moves the pointer.
*   A / left button: click to select, click again to open or boot.
*   B, C / right button: close the window (or back to the parent folder).
*   [X] in a window's title line closes it, <PREV NEXT> turn pages, L/R too.
*
* Cover icons are made once from the SAROO's covers and cached in ICONS.DAT.
* Public domain. FatFs R0.15 (C) ChaN, BSD-style licence (ff.c).
*******************************************************************/
#include <jo/jo.h>
#include "saroo_dev.h"
#include "ff.h"

#define VERSION     "0.3"

/* screen: 352 x 224, text 44 x 28 */
#define SCR_W       352
#define SCR_H       224
#define CX(x, w)    ((x) + (w) / 2 - SCR_W / 2)     /* top-left -> jo sprite centre */
#define CY(y, h)    ((y) + (h) / 2 - SCR_H / 2)

#define ICON        32                              /* desktop icons */
#define TH_W        48                              /* game icons */
#define TH_H        64
#define TH_BYTES    (TH_W * TH_H * 2)
#define FR_W        56                              /* selection frame */
#define FR_H        72
#define PAGE        10                              /* 5 x 2 game icons */
#define MAX_GAMES   400
#define NAME_LEN    40

#define THUMBS      ((jo_color *)0x22100000u)       /* cart RAM (CS0), past the reset copy */
#define COVER_BUF   ((unsigned char *)0x00200000u)  /* low work RAM */
#define COVER_SIZE  (0x400u + 512u * 256u)

#define BG          JO_COLOR_RGB(0, 84, 170)

enum { DESK, DISK, GAMES };
enum { I_DISK, I_GAMES, I_SAROO, N_ICONS };

typedef struct
{
    char            name[NAME_LEN];
    unsigned int    size;
    int             dir;
} entry;

static FATFS        fs;
static int          mounted, boots, mode, desk_sel;
static char         label[24];
static unsigned int free_mb, total_mb;

/* desktop */
static jo_color     icon_px[N_ICONS][ICON * ICON];
static int          icon_id[N_ICONS];
static const char  *const icon_name[N_ICONS] = { "HARD DISK", "GAMES", "SAROO" };

/* hard disk window */
static entry        files[200];
static int          nfiles, fcur, ftop;
static char         path[64];

/* games drawer */
static jo_color     frame_px[FR_W * FR_H];
static jo_color     slot_px[TH_W * TH_H];
static int          frame_id, slot_id[PAGE], slot_shown[PAGE];
static char         gname[MAX_GAMES][NAME_LEN];
static int          level, categories, category, ngames, gcur, gpage = -1;
static char         status[44];

/* pointer */
static jo_color     ptr_px[16 * 16];
static int          ptr_id, ptr_x = 176, ptr_y = 112, held, mouse, last_mx, last_my;
static int          click_item = -1, click_age = 99;

/* ------------------------------------------------------------------ */

static void copy_str(char *d, const char *s, int max)
{
    int i;

    for (i = 0; i < max - 1 && s[i]; i++)
        d[i] = s[i];
    d[i] = 0;
}

static int same_str(const char *a, const char *b)
{
    while (*a && *a == *b)
        ++a, ++b;
    return *a == *b;
}

static const char *cut(const char *s, int n)
{
    static char buf[48];

    copy_str(buf, s, n + 1);
    return buf;
}

static void set_status(const char *s)
{
    copy_str(status, s, sizeof(status));
}

/* ------------------------------------------------------------------ */
/* desktop icons, drawn in code */

static void rect(jo_color *px, int w, int x0, int y0, int x1, int y1, jo_color c)
{
    int x, y;

    for (y = y0; y < y1; y++)
        for (x = x0; x < x1; x++)
            px[y * w + x] = c;
}

static void make_icons(void)
{
    const jo_color clear = 0x0000;                  /* transparent */
    jo_color *p;
    int i;

    for (i = 0; i < N_ICONS; i++)
        rect(icon_px[i], ICON, 0, 0, ICON, ICON, clear);

    p = icon_px[I_DISK];                            /* a grey drive with a slot and a light */
    rect(p, ICON, 2, 8, 30, 26, JO_COLOR_RGB(190, 190, 190));
    rect(p, ICON, 2, 24, 30, 26, JO_COLOR_RGB(90, 90, 90));
    rect(p, ICON, 6, 14, 22, 16, JO_COLOR_RGB(40, 40, 40));
    rect(p, ICON, 24, 19, 27, 21, JO_COLOR_RGB(255, 60, 60));

    p = icon_px[I_GAMES];                           /* an orange drawer with a handle */
    rect(p, ICON, 3, 7, 29, 27, JO_COLOR_RGB(230, 150, 40));
    rect(p, ICON, 3, 7, 29, 9, JO_COLOR_RGB(255, 200, 90));
    rect(p, ICON, 3, 16, 29, 17, JO_COLOR_RGB(150, 90, 20));
    rect(p, ICON, 12, 11, 20, 13, JO_COLOR_RGB(80, 40, 10));
    rect(p, ICON, 12, 20, 20, 22, JO_COLOR_RGB(80, 40, 10));

    p = icon_px[I_SAROO];                           /* a dark cartridge with a white label */
    rect(p, ICON, 5, 4, 27, 28, JO_COLOR_RGB(50, 50, 60));
    rect(p, ICON, 9, 8, 23, 18, JO_COLOR_RGB(240, 240, 240));
    rect(p, ICON, 9, 24, 23, 28, JO_COLOR_RGB(200, 170, 60));

    for (i = 0; i < N_ICONS; i++)
    {
        jo_img img = { ICON, ICON, icon_px[i] };

        icon_id[i] = jo_sprite_add(&img);
    }

    rect(frame_px, FR_W, 0, 0, FR_W, FR_H, clear);  /* selection frame: 2-pixel yellow border */
    rect(frame_px, FR_W, 0, 0, FR_W, 2, JO_COLOR_RGB(255, 220, 0));
    rect(frame_px, FR_W, 0, FR_H - 2, FR_W, FR_H, JO_COLOR_RGB(255, 220, 0));
    rect(frame_px, FR_W, 0, 0, 2, FR_H, JO_COLOR_RGB(255, 220, 0));
    rect(frame_px, FR_W, FR_W - 2, 0, FR_W, FR_H, JO_COLOR_RGB(255, 220, 0));
    {
        jo_img img = { FR_W, FR_H, frame_px };

        frame_id = jo_sprite_add(&img);
    }

    {                                               /* the pointer: white arrow, black edge */
        static const char *const arrow[16] =
        {
            "X...............", "XX..............", "XWX.............", "XWWX............",
            "XWWWX...........", "XWWWWX..........", "XWWWWWX.........", "XWWWWWWX........",
            "XWWWWWWWX.......", "XWWWWWXXXX......", "XWWXWWX.........", "XWX.XWWX........",
            "XX..XWWX........", "X....XWWX.......", ".....XWWX.......", "......XX........"
        };
        int x, y;
        jo_img img = { 16, 16, ptr_px };

        for (y = 0; y < 16; y++)
            for (x = 0; x < 16; x++)
                ptr_px[y * 16 + x] = arrow[y][x] == 'X' ? JO_COLOR_RGB(8, 8, 8) :
                                     arrow[y][x] == 'W' ? JO_COLOR_RGB(255, 255, 255) : clear;
        ptr_id = jo_sprite_add(&img);
    }

    rect(slot_px, TH_W, 0, 0, TH_W, TH_H, JO_COLOR_RGB(60, 60, 70));
    for (i = 0; i < PAGE; i++)
    {
        jo_img img = { TH_W, TH_H, slot_px };

        slot_id[i] = jo_sprite_add(&img);
        slot_shown[i] = -1;
    }
}

/* ------------------------------------------------------------------ */
/* hard disk window */

static void read_dir(void)
{
    DIR     dir;
    FILINFO fi;

    nfiles = fcur = ftop = 0;
    if (f_opendir(&dir, "") != FR_OK)
        return;
    while (nfiles < 200 && f_readdir(&dir, &fi) == FR_OK && fi.fname[0])
    {
        copy_str(files[nfiles].name, fi.fname, NAME_LEN);
        files[nfiles].size = fi.fsize;
        files[nfiles].dir = (fi.fattrib & AM_DIR) != 0;
        ++nfiles;
    }
    f_closedir(&dir);
    f_getcwd(path, sizeof(path));
}

/* ------------------------------------------------------------------ */
/* desktop state across a game: STATE.CFG = "G category game" or "D" */

static void save_state(int games_open)
{
    FIL  f;
    char buf[32];
    UINT n;

    if (!mounted)
        return;
    if (games_open)
        jo_sprintf(buf, "G %d %d\r\n", category, gcur);
    else
        jo_sprintf(buf, "D\r\n");
    if (f_open(&f, "/STATE.CFG", FA_WRITE | FA_CREATE_ALWAYS) == FR_OK)
    {
        f_write(&f, buf, jo_strlen(buf), &n);
        f_close(&f);
    }
}

static int parse_int(const char **s)
{
    int v = 0;

    while (**s == ' ')
        ++*s;
    while (**s >= '0' && **s <= '9')
        v = v * 10 + (*(*s)++ - '0');
    return v;
}

/* 1: the drawer was open, *cat and *game set */
static int load_state(int *cat, int *game)
{
    FIL  f;
    char buf[32];
    UINT n = 0;
    const char *s = buf;

    if (!mounted || f_open(&f, "/STATE.CFG", FA_READ) != FR_OK)
        return 0;
    f_read(&f, buf, sizeof(buf) - 1, &n);
    f_close(&f);
    buf[n] = 0;
    if (buf[0] != 'G')
        return 0;
    ++s;
    *cat = parse_int(&s);
    *game = parse_int(&s);
    return 1;
}

/* ------------------------------------------------------------------ */
/* games drawer: names, cover icons and their cache */

static jo_color *thumb(int i)
{
    return THUMBS + i * (TH_W * TH_H);
}

static void make_thumb(int i)
{
    int r = saroo_game_cover(i, COVER_BUF, COVER_SIZE), w, h, x, y;
    jo_color *t = thumb(i);

    if (r <= 0)
    {
        rect(t, TH_W, 0, 0, TH_W, TH_H, JO_COLOR_RGB(60, 60, 70));
        rect(t, TH_W, 4, 4, TH_W - 4, TH_H - 4, JO_COLOR_RGB(110, 110, 120));
        return;
    }
    w = r >> 16;
    h = r & 0xFFFF;
    for (y = 0; y < TH_H; y++)
        for (x = 0; x < TH_W; x++)
        {
            const unsigned char *c = COVER_BUF + 4 * COVER_BUF[0x400 + (y * h / TH_H) * w + x * w / TH_W];

            t[y * TH_W + x] = JO_COLOR_RGB(c[2], c[1], c[0]);
        }
}

/* ICONS.DAT: "SOI1", count, then per game its name (40 bytes) + icon */
static int load_cache(unsigned char *have)
{
    FIL f;
    unsigned int hdr[2], i, k, found = 0;
    char name[NAME_LEN];
    UINT n;

    if (f_open(&f, "/ICONS.DAT", FA_READ) != FR_OK)
        return 0;
    if (f_read(&f, hdr, 8, &n) == FR_OK && n == 8 && hdr[0] == 0x534F4931u)
    {
        for (i = 0; i < hdr[1]; i++)
        {
            if (f_read(&f, name, NAME_LEN, &n) != FR_OK || n != NAME_LEN)
                break;
            for (k = 0; k < (unsigned int)ngames; k++)
                if (!have[k] && same_str(name, gname[k]))
                    break;
            if (k < (unsigned int)ngames)
            {
                f_read(&f, thumb(k), TH_BYTES, &n);
                have[k] = 1;
                ++found;
            }
            else
                f_lseek(&f, f_tell(&f) + TH_BYTES);
        }
    }
    f_close(&f);
    return found;
}

static void save_cache(void)
{
    FIL f;
    unsigned int hdr[2] = { 0x534F4931u, (unsigned int)ngames };
    int i;
    UINT n;

    if (f_open(&f, "/ICONS.DAT", FA_WRITE | FA_CREATE_ALWAYS) != FR_OK)
        return;
    f_write(&f, hdr, 8, &n);
    for (i = 0; i < ngames; i++)
    {
        f_write(&f, gname[i], NAME_LEN, &n);
        f_write(&f, thumb(i), TH_BYTES, &n);
    }
    f_close(&f);
}

static void load_games(void)
{
    static unsigned char have[MAX_GAMES];
    int i, made = 0;

    jo_clear_screen();
    jo_printf(8, 12, "READING THE GAME LIST...");
    ngames = saroo_list_games(category);
    if (ngames < 0)
        ngames = 0;
    if (ngames > MAX_GAMES)
        ngames = MAX_GAMES;
    for (i = 0; i < ngames; i++)
    {
        copy_str(gname[i], saroo_game_name(i), NAME_LEN);
        have[i] = 0;
    }
    if (mounted)
        load_cache(have);
    for (i = 0; i < ngames; i++)
        if (!have[i])
        {
            jo_printf(8, 14, "MAKING ICONS %d/%d    ", i + 1, ngames);
            make_thumb(i);
            ++made;
        }
    if (made && mounted)
        save_cache();
    saroo_logf("Saturn OS %s: %d games, %d new icons\n", VERSION, ngames, made);
    gpage = -1;
    jo_clear_screen();
}

static void show_page(void)
{
    int page = gcur / PAGE, i;

    if (page == gpage)
        return;
    gpage = page;
    for (i = 0; i < PAGE; i++)
    {
        int g = page * PAGE + i;

        slot_shown[i] = -1;
        if (g < ngames)
        {
            jo_img img = { TH_W, TH_H, thumb(g) };

            jo_sprite_replace(&img, slot_id[i]);
            slot_shown[i] = g;
        }
    }
    jo_clear_screen();
}

/* ------------------------------------------------------------------ */
/* drawing */

static void draw_desktop(void)
{
    int i;

    for (i = 0; i < N_ICONS; i++)
    {
        int y = 24 + i * 56;

        jo_sprite_draw3D(icon_id[i], CX(16, ICON), CY(y, ICON), 500);
        if (i == desk_sel)
            jo_sprite_draw3D(frame_id, CX(4, FR_W), CY(y - 4, FR_H), 510);
        jo_printf_with_color(1, (y + 40) / 8, (mode == DESK && i == desk_sel) ? JO_COLOR_INDEX_Yellow : JO_COLOR_INDEX_White,
                             "%-9s", icon_name[i]);
    }
}

static void draw_disk(void)
{
    int i;

    jo_printf(12, 2, "HARD DISK: %-11s %4u MB FREE", label, free_mb);
    jo_printf(12, 3, "%-31s", path);
    for (i = 0; i < 18; i++)
    {
        int e = ftop + i;

        if (e < nfiles)
            jo_printf_with_color(12, 5 + i, e == fcur ? JO_COLOR_INDEX_Yellow : JO_COLOR_INDEX_White,
                                 files[e].dir ? "%s %-18s  <DIR>  " : "%s %-18s %8u", e == fcur ? ">" : " ",
                                 cut(files[e].name, 18), files[e].size);
        else
            jo_printf(12, 5 + i, "%-31s", "");
    }
    jo_printf(40, 1, "[X]");
    jo_printf(30, 24, "<PREV  NEXT>");
    jo_printf(12, 26, "CLICK TWICE: OPEN FOLDER  B: BACK");
}

static void draw_games(void)
{
    int i;

    show_page();
    if (categories > 0)
        jo_printf(8, 1, "GAMES: %-20s %3d", cut(saroo_category_name(category), 20), ngames);
    else
        jo_printf(8, 1, "GAMES                       %3d", ngames);
    for (i = 0; i < PAGE; i++)
    {
        int g = slot_shown[i], col = i % 5, row = i / 5;
        int x = 64 + col * 56, y = 24 + row * 80;

        if (g < 0)
        {
            jo_printf(x / 8, (y + 64) / 8, "      ");
            continue;
        }
        jo_sprite_draw3D(slot_id[i], CX(x, TH_W), CY(y, TH_H), 500);
        if (g == gcur)
            jo_sprite_draw3D(frame_id, CX(x - 4, FR_W), CY(y - 4, FR_H), 510);
        jo_printf_with_color(x / 8, (y + 64) / 8, g == gcur ? JO_COLOR_INDEX_Yellow : JO_COLOR_INDEX_White,
                             "%-6s", cut(gname[g], 6));
    }
    jo_printf(8, 23, "%-36s", ngames ? cut(gname[gcur], 36) : "NO GAMES FOUND");
    jo_printf(40, 1, "[X]");
    jo_printf(8, 24, "PAGE %d/%d            ", gcur / PAGE + 1, (ngames + PAGE - 1) / PAGE);
    jo_printf(30, 24, "<PREV  NEXT>");
    jo_printf(8, 25, "%-36s", status);
    jo_printf(8, 26, categories > 1 ? "CLICK TWICE: BOOT  L/R: CATEGORY" : "CLICK TWICE: BOOT  B: CLOSE     ");
}

static void draw(void)
{
    jo_printf(0, 0, "SATURN OS %s  %-11s BOOT %-5d", VERSION, mounted ? label : "NO DISK", boots);
    if (mode == DESK)
        jo_printf(8, 27, "CLICK AN ICON TWICE TO OPEN IT  ");
    draw_desktop();
    if (mode == DISK)
        draw_disk();
    else if (mode == GAMES)
        draw_games();
    else if (status[0])
        jo_printf(8, 26, "%-36s", status);
    jo_sprite_draw3D(ptr_id, CX(ptr_x, 16), CY(ptr_y, 16), 400);   /* last: on top */
}

/* ------------------------------------------------------------------ */
/* input: a pointer moved by the d-pad or a Shuttle Mouse. A / left button
   clicks (a second click on the same thing within half a second opens it),
   B, C / right button go back. The mouse's left button is the pad's A bit,
   its right button the C bit, so one check serves both. */

enum { HIT_NONE = -1, HIT_CLOSE = 1000, HIT_PREV, HIT_NEXT, HIT_DESK = 2000, HIT_GAME = 3000, HIT_FILE = 6000 };

static int inside(int x, int y, int w, int h)
{
    return ptr_x >= x && ptr_x < x + w && ptr_y >= y && ptr_y < y + h;
}

static int hit(void)
{
    int i;

    for (i = 0; i < N_ICONS; i++)
        if (inside(4, 20 + i * 56, 56, 56))
            return HIT_DESK + i;
    if (mode != DESK)
    {
        if (inside(320, 8, 24, 8))                  /* [X] */
            return HIT_CLOSE;
        if (inside(240, 192, 40, 8))                /* <PREV */
            return HIT_PREV;
        if (inside(296, 192, 40, 8))                /* NEXT> */
            return HIT_NEXT;
    }
    if (mode == GAMES)
        for (i = 0; i < PAGE; i++)
        {
            int g = slot_shown[i], x = 64 + (i % 5) * 56, y = 24 + (i / 5) * 80;

            if (g >= 0 && inside(x - 4, y - 4, 56, 80))
                return HIT_GAME + g;
        }
    if (mode == DISK)
        for (i = 0; i < 18; i++)
            if (ftop + i < nfiles && inside(96, (5 + i) * 8, 248, 8))
                return HIT_FILE + ftop + i;
    return HIT_NONE;
}

static void move_pointer(void)
{
    jo_gamepad_type type = jo_get_input_type(0);
    int sp;

    if (type == JoShuttleMouse || type == JoRegularMouse)
    {
        int mx = jo_get_mouse_pos_x(0), my = jo_get_mouse_pos_y(0);

        if (!mouse)
        {
            last_mx = mx;
            last_my = my;
            mouse = 1;
        }
        ptr_x += mx - last_mx;
        ptr_y += my - last_my;
        last_mx = mx;
        last_my = my;
    }
    else
    {
        mouse = 0;
        if (jo_is_pad1_key_pressed(JO_KEY_LEFT) || jo_is_pad1_key_pressed(JO_KEY_RIGHT) ||
            jo_is_pad1_key_pressed(JO_KEY_UP) || jo_is_pad1_key_pressed(JO_KEY_DOWN))
            ++held;
        else
            held = 0;
        sp = held < 6 ? 1 : held < 20 ? 3 : 6;      /* faster the longer it is held */
        if (jo_is_pad1_key_pressed(JO_KEY_LEFT))
            ptr_x -= sp;
        if (jo_is_pad1_key_pressed(JO_KEY_RIGHT))
            ptr_x += sp;
        if (jo_is_pad1_key_pressed(JO_KEY_UP))
            ptr_y -= sp;
        if (jo_is_pad1_key_pressed(JO_KEY_DOWN))
            ptr_y += sp;
    }
    if (ptr_x < 0)
        ptr_x = 0;
    if (ptr_x > SCR_W - 2)
        ptr_x = SCR_W - 2;
    if (ptr_y < 0)
        ptr_y = 0;
    if (ptr_y > SCR_H - 2)
        ptr_y = SCR_H - 2;
}

static void open_games(int cat, int game)
{
    if (level < 2)
    {
        set_status("GAMES NEED SAROO API LEVEL 2");
        return;
    }
    categories = saroo_category_count();
    category = (cat >= 0 && cat < (categories > 0 ? categories : 1)) ? cat : 0;
    load_games();
    gcur = (game >= 0 && game < ngames) ? game : 0;
    set_status("");
    mode = GAMES;
}

static void close_window(void)
{
    if (mode == GAMES)
        save_state(0);
    mode = DESK;
    set_status("");
    jo_clear_screen();
}

static void open_icon(int i)
{
    if (mode == GAMES && i != I_GAMES)
        save_state(0);
    if (i == I_DISK)
    {
        if (!mounted)
        {
            set_status("NO DISK.VHD");
            return;
        }
        read_dir();
        mode = DISK;
        jo_clear_screen();
    }
    else if (i == I_GAMES)
    {
        if (mode != GAMES)
            open_games(0, 0);
    }
    else
    {
        save_state(0);
        saroo_logf("Saturn OS %s: to the SAROO menu\n", VERSION);
        saroo_reboot_to_menu();
        set_status("NEEDS THE AUTO-BOOT FIRMWARE");
    }
}

static void page(int dir)
{
    if (mode == GAMES)
    {
        gcur += dir * PAGE;
        if (gcur >= ngames)
            gcur = ngames ? ngames - 1 : 0;
        if (gcur < 0)
            gcur = 0;
    }
    else if (mode == DISK)
    {
        ftop += dir * 18;
        if (ftop > nfiles - 18)
            ftop = nfiles > 18 ? nfiles - 18 : 0;
        if (ftop < 0)
            ftop = 0;
        fcur = ftop;
        jo_clear_screen();
    }
}

static void back(void)
{
    if (mode == DISK && path[0] && !(path[0] == '/' && path[1] == 0) && f_chdir("..") == FR_OK)
    {
        read_dir();
        jo_clear_screen();
    }
    else if (mode != DESK)
        close_window();
}

static void boot_game(void)
{
    save_state(1);
    saroo_logf("Saturn OS %s: booting %s\n", VERSION, gname[gcur]);
    jo_printf(8, 25, "BOOTING...                          ");
    saroo_boot_game(category, gcur);
    set_status("BOOT FAILED");
}

static void step(void)
{
    int h, twice;

    move_pointer();
    if (click_age < 99)
        ++click_age;
    if (jo_is_input_key_down(0, JO_KEY_B) || jo_is_input_key_down(0, JO_KEY_C))
    {
        back();
        return;
    }
    if (mode == GAMES && categories > 1 && (jo_is_pad1_key_down(JO_KEY_R) || jo_is_pad1_key_down(JO_KEY_L)))
    {
        open_games((category + (jo_is_pad1_key_down(JO_KEY_R) ? 1 : categories - 1)) % categories, 0);
        return;
    }
    if (jo_is_pad1_key_down(JO_KEY_R))
        page(1);
    if (jo_is_pad1_key_down(JO_KEY_L))
        page(-1);
    if (!jo_is_input_key_down(0, JO_KEY_A))
        return;

    h = hit();
    twice = (h != HIT_NONE && h == click_item && click_age < 30);
    click_item = twice ? -1 : h;                    /* a third click starts again */
    click_age = 0;
    if (h == HIT_CLOSE)
        close_window();
    else if (h == HIT_PREV)
        page(-1);
    else if (h == HIT_NEXT)
        page(1);
    else if (h >= HIT_DESK && h < HIT_DESK + N_ICONS)
    {
        desk_sel = h - HIT_DESK;
        if (twice)
            open_icon(desk_sel);
    }
    else if (h >= HIT_GAME && h < HIT_GAME + MAX_GAMES)
    {
        gcur = h - HIT_GAME;
        if (twice)
            boot_game();
    }
    else if (h >= HIT_FILE && h < HIT_FILE + 200)
    {
        fcur = h - HIT_FILE;
        if (twice && files[fcur].dir && f_chdir(files[fcur].name) == FR_OK)
        {
            read_dir();
            jo_clear_screen();
        }
    }
}
/* ------------------------------------------------------------------ */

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

void jo_main(void)
{
    DWORD   nclst;
    FATFS   *pfs;
    int     cat, game;

    jo_core_init(BG);
    make_icons();
    level = saroo_api_level();
    mounted = (f_mount(&fs, "", 1) == FR_OK);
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
    }
    saroo_logf("Saturn OS %s: started (API level %d), disk %s, boot %d\n", VERSION, level, mounted ? label : "missing", boots);
    if (load_state(&cat, &game))
    {
        desk_sel = I_GAMES;
        open_games(cat, game);
    }
    jo_core_add_callback(step);
    jo_core_add_callback(draw);
    jo_core_run();
}
