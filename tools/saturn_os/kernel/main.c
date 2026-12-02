/*******************************************************************
* Saturn OS kernel 0.4 (phase 4): the desktop with windows.
*
* Loaded by the boot loader from KERNEL.BIN on /SAROO/DISK.VHD (the SAROO
* starts it at power-on and reset, phase 3). Desktop icons:
*
*   Hard disk   a window with the files on DISK.VHD (FAT16, FatFs)
*   Games       a drawer window: a cover icon for every CD image on the SD
*               card; open one to boot the game; reset during the game comes
*               back here with the drawer open on that game (STATE.CFG)
*   SAROO       resets into the SAROO's own menu
*
* The pad's d-pad (or a Shuttle Mouse in port 1) moves the pointer.
*   A / left button: click to select, click again to open or boot; hold it
*   on a window's title bar to drag the window; a click on a window brings
*   it to the front; the box at the left of a title bar closes the window.
*   B, C / right button: close the front window (or back to the parent
*   folder). L/R: turn pages (or change category).
*
* Windows are drawn in VDP2's NBG1 bitmap, text on NBG0 above it, icons and
* the pointer are VDP1 sprites. Window positions snap to the 8-pixel text
* grid. Cover icons are cached in ICONS.DAT.
* Public domain. FatFs R0.15 (C) ChaN, BSD-style licence (ff.c).
*******************************************************************/
#include <jo/jo.h>
#include "saroo_dev.h"
#include "ff.h"

#define VERSION     "0.4"

/* screen: 352 x 224 = 44 x 28 text cells of 8 x 8 */
#define SCR_W       352
#define SCR_H       224
#define COLS        44
#define ROWS        28
#define CX(x, w)    ((x) + (w) / 2 - SCR_W / 2)     /* top-left -> jo sprite centre */
#define CY(y, h)    ((y) + (h) / 2 - SCR_H / 2)

#define ICON        32
#define TH_W        48
#define TH_H        64
#define TH_BYTES    (TH_W * TH_H * 2)
#define FR_W        56
#define FR_H        72
#define PAGE        10
#define MAX_GAMES   400
#define NAME_LEN    40
#define MAX_FILES   200
#define DISK_ROWS   15

#define THUMBS      ((jo_color *)0x22100000u)       /* cart RAM (CS0), past the reset copy */
#define COVER_BUF   ((unsigned char *)0x00200000u)  /* low work RAM */
#define COVER_SIZE  (0x400u + 512u * 256u)

/* colours */
#define C_DESK      JO_COLOR_RGB(0, 84, 170)
#define C_BODY      JO_COLOR_RGB(200, 200, 200)
#define C_EDGE      JO_COLOR_RGB(16, 16, 16)
#define C_LIGHT     JO_COLOR_RGB(255, 255, 255)
#define C_TITLE     JO_COLOR_RGB(0, 40, 120)        /* front window */
#define C_TITLE_BG  JO_COLOR_RGB(128, 128, 136)     /* windows behind */
#define C_SEL       JO_COLOR_RGB(255, 200, 40)

#define T_WHITE     JO_COLOR_INDEX_White
#define T_BLACK     JO_COLOR_INDEX_Black
#define T_BLUE      JO_COLOR_INDEX_Blue
#define T_YELLOW    JO_COLOR_INDEX_Yellow

enum { I_DISK, I_GAMES, I_SAROO, N_ICONS };
enum { W_DISK, W_GAMES, N_WIN };

typedef struct
{
    int         open;
    int         c, r, cw, ch;                       /* in text cells */
    const char  *title;
} window;

typedef struct
{
    char            name[NAME_LEN];
    unsigned int    size;
    int             dir;
} entry;

static FATFS        fs;
static int          mounted, boots, level;
static char         label[24], status[44];

/* windows: order[0..nopen-1], the last is the front one */
static window       win[N_WIN] =
{
    { 0, 9, 3, 34, 22, "HARD DISK" },
    { 0, 7, 2, 37, 25, "GAMES" },
};
static int          order[N_WIN], nopen, dirty = 1;
static signed char  cover[ROWS][COLS];              /* front-most window of each cell, -1 desktop */

/* text: built every frame, rows written only when they change */
static char         txt[ROWS][COLS + 1], txt_old[ROWS][COLS + 1];
static unsigned char tcol[ROWS][COLS], tcol_old[ROWS][COLS];

/* desktop */
static jo_color     icon_px[N_ICONS][ICON * ICON];
static int          icon_id[N_ICONS], desk_sel;
static const char  *const icon_name[N_ICONS] = { "HARD DISK", "GAMES", "SAROO" };

/* hard disk window */
static entry        files[MAX_FILES];
static int          nfiles, fcur, ftop;
static char         path[64];
static unsigned int free_mb;

/* games window */
static jo_color     frame_px[FR_W * FR_H], slot_px[TH_W * TH_H];
static int          frame_id, slot_id[PAGE], slot_shown[PAGE];
static char         gname[MAX_GAMES][NAME_LEN];
static int          categories, category, ngames, gcur, gpage = -1;

/* pointer */
static jo_color     ptr_px[16 * 16];
static int          ptr_id, ptr_x = 176, ptr_y = 112, held, mouse, last_mx, last_my;
static int          click_item = -1, click_age = 99, drag = -1, drag_dx, drag_dy;

/* ------------------------------------------------------------------ */
/* small helpers */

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

/* s cut to n characters (one at a time: a static buffer) */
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

static void rect(jo_color *px, int w, int x0, int y0, int x1, int y1, jo_color c)
{
    int x, y;

    for (y = y0; y < y1; y++)
        for (x = x0; x < x1; x++)
            px[y * w + x] = c;
}

/* ------------------------------------------------------------------ */
/* window order and the cell cover map */

static int front(void)
{
    return nopen ? order[nopen - 1] : -1;
}

static void raise_win(int w)
{
    int i, k = 0;

    for (i = 0; i < nopen; i++)
        if (order[i] != w)
            order[k++] = order[i];
    order[k++] = w;
    nopen = k;
    win[w].open = 1;
    dirty = 1;
}

static void drop_win(int w)
{
    int i, k = 0;

    for (i = 0; i < nopen; i++)
        if (order[i] != w)
            order[k++] = order[i];
    nopen = k;
    win[w].open = 0;
    dirty = 1;
}

static void build_cover(void)
{
    int i, r, c;

    for (r = 0; r < ROWS; r++)
        for (c = 0; c < COLS; c++)
            cover[r][c] = -1;
    for (i = 0; i < nopen; i++)
    {
        window *w = &win[order[i]];

        for (r = w->r; r < w->r + w->ch && r < ROWS; r++)
            for (c = w->c; c < w->c + w->cw && c < COLS; c++)
                cover[r][c] = (signed char)order[i];
    }
}

static int owner_at(int x, int y)
{
    if (x < 0 || y < 0 || x >= SCR_W || y >= SCR_H)
        return -1;
    return cover[y / 8][x / 8];
}

/* ------------------------------------------------------------------ */
/* text: put() writes a string for owner (-1 desktop) where it isn't covered */

static void put(int owner, int col, int row, const char *s, int color)
{
    for (; *s && col < COLS; ++s, ++col)
        if (col >= 0 && row >= 0 && row < ROWS && cover[row][col] == owner)
        {
            txt[row][col] = *s;
            tcol[row][col] = (unsigned char)color;
        }
}

static void putf(int owner, int col, int row, int color, const char *fmt, ...)
{
    char    buf[96];
    va_list ap;

    va_start(ap, fmt);
    jo_vsprintf(buf, fmt, ap);
    va_end(ap);
    put(owner, col, row, buf, color);
}

static void text_begin(void)
{
    int r, c;

    for (r = 0; r < ROWS; r++)
    {
        for (c = 0; c < COLS; c++)
        {
            txt[r][c] = ' ';
            tcol[r][c] = T_WHITE;
        }
        txt[r][COLS] = 0;
    }
}

static void text_end(void)
{
    int r, c, start;

    for (r = 0; r < ROWS; r++)
    {
        for (c = 0; c < COLS; c++)
            if (txt[r][c] != txt_old[r][c] || tcol[r][c] != tcol_old[r][c])
                break;
        if (c == COLS)
            continue;
        for (start = 0; start < COLS; start = c)    /* the row again, in runs of one colour */
        {
            char run[COLS + 1];
            int  n = 0;

            for (c = start; c < COLS && tcol[r][c] == tcol[r][start]; c++)
                run[n++] = txt[r][c];
            run[n] = 0;
            jo_printf_with_color(start, r, tcol[r][start], "%s", run);
        }
        for (c = 0; c < COLS; c++)
        {
            txt_old[r][c] = txt[r][c];
            tcol_old[r][c] = tcol[r][c];
        }
    }
}

static void text_forget(void)                       /* after jo_clear_screen(): write every row again */
{
    int r;

    for (r = 0; r < ROWS; r++)
        txt_old[r][0] = 0;
}

/* ------------------------------------------------------------------ */
/* the NBG1 bitmap: desktop colour and the window frames, redrawn on change */

static void fill(int x, int y, int w, int h, jo_color c)
{
    if (w > 0 && h > 0)
        __jo_vdp2_nbg1_bitmap_fill(x, y, w, h, c);
}

static void draw_frames(void)
{
    int i;

    fill(0, 0, SCR_W, SCR_H, C_DESK);
    for (i = 0; i < nopen; i++)
    {
        window *w = &win[order[i]];
        int x = w->c * 8, y = w->r * 8, pw = w->cw * 8, ph = w->ch * 8;
        int is_front = (i == nopen - 1);

        if (y + ph > SCR_H)                         /* a window dragged low is cut at the bottom */
            ph = SCR_H - y;
        fill(x, y, pw, ph, C_EDGE);                                         /* edge */
        fill(x + 1, y + 1, pw - 2, ph - 2, C_BODY);                         /* body */
        fill(x + 1, y + 1, pw - 2, 7, is_front ? C_TITLE : C_TITLE_BG);     /* title bar */
        fill(x + 1, y + 8, pw - 2, 1, C_EDGE);
        fill(x + 2, y + 1, 6, 6, C_LIGHT);                                  /* close gadget */
        fill(x + 3, y + 2, 4, 4, C_EDGE);
        fill(x + 4, y + 3, 2, 2, C_LIGHT);
    }
}

/* ------------------------------------------------------------------ */
/* sprites: desktop icons, selection frame, game slots, pointer */

static void make_sprites(void)
{
    static const char *const arrow[16] =
    {
        "X...............", "XX..............", "XWX.............", "XWWX............",
        "XWWWX...........", "XWWWWX..........", "XWWWWWX.........", "XWWWWWWX........",
        "XWWWWWWWX.......", "XWWWWWXXXX......", "XWWXWWX.........", "XWX.XWWX........",
        "XX..XWWX........", "X....XWWX.......", ".....XWWX.......", "......XX........"
    };
    const jo_color clear = 0x0000;
    jo_color *p;
    int i, x, y;

    for (i = 0; i < N_ICONS; i++)
        rect(icon_px[i], ICON, 0, 0, ICON, ICON, clear);
    p = icon_px[I_DISK];                            /* a grey drive with a slot and a light */
    rect(p, ICON, 2, 8, 30, 26, JO_COLOR_RGB(190, 190, 190));
    rect(p, ICON, 2, 24, 30, 26, JO_COLOR_RGB(90, 90, 90));
    rect(p, ICON, 6, 14, 22, 16, JO_COLOR_RGB(40, 40, 40));
    rect(p, ICON, 24, 19, 27, 21, JO_COLOR_RGB(255, 60, 60));
    p = icon_px[I_GAMES];                           /* an orange drawer with handles */
    rect(p, ICON, 3, 7, 29, 27, JO_COLOR_RGB(230, 150, 40));
    rect(p, ICON, 3, 7, 29, 9, JO_COLOR_RGB(255, 200, 90));
    rect(p, ICON, 3, 16, 29, 17, JO_COLOR_RGB(150, 90, 20));
    rect(p, ICON, 12, 11, 20, 13, JO_COLOR_RGB(80, 40, 10));
    rect(p, ICON, 12, 20, 20, 22, JO_COLOR_RGB(80, 40, 10));
    p = icon_px[I_SAROO];                           /* a dark cartridge with a label */
    rect(p, ICON, 5, 4, 27, 28, JO_COLOR_RGB(50, 50, 60));
    rect(p, ICON, 9, 8, 23, 18, JO_COLOR_RGB(240, 240, 240));
    rect(p, ICON, 9, 24, 23, 28, JO_COLOR_RGB(200, 170, 60));
    for (i = 0; i < N_ICONS; i++)
    {
        jo_img img = { ICON, ICON, icon_px[i] };

        icon_id[i] = jo_sprite_add(&img);
    }

    rect(frame_px, FR_W, 0, 0, FR_W, FR_H, clear);  /* selection frame */
    rect(frame_px, FR_W, 0, 0, FR_W, 2, C_SEL);
    rect(frame_px, FR_W, 0, FR_H - 2, FR_W, FR_H, C_SEL);
    rect(frame_px, FR_W, 0, 0, 2, FR_H, C_SEL);
    rect(frame_px, FR_W, FR_W - 2, 0, FR_W, FR_H, C_SEL);
    {
        jo_img img = { FR_W, FR_H, frame_px };

        frame_id = jo_sprite_add(&img);
    }

    rect(slot_px, TH_W, 0, 0, TH_W, TH_H, JO_COLOR_RGB(60, 60, 70));
    for (i = 0; i < PAGE; i++)
    {
        jo_img img = { TH_W, TH_H, slot_px };

        slot_id[i] = jo_sprite_add(&img);
        slot_shown[i] = -1;
    }

    for (y = 0; y < 16; y++)                        /* the pointer: white arrow, black edge */
        for (x = 0; x < 16; x++)
            ptr_px[y * 16 + x] = arrow[y][x] == 'X' ? JO_COLOR_RGB(8, 8, 8) :
                                 arrow[y][x] == 'W' ? JO_COLOR_RGB(255, 255, 255) : clear;
    {
        jo_img img = { 16, 16, ptr_px };

        ptr_id = jo_sprite_add(&img);
    }
}

/* a sprite, only where its centre is shown for owner */
static void sprite_for(int owner, int id, int x, int y, int w, int h, int z)
{
    if (owner_at(x + w / 2, y + h / 2) == owner)
        jo_sprite_draw3D(id, CX(x, w), CY(y, h), z);
}

/* ------------------------------------------------------------------ */
/* hard disk */

static void read_dir(void)
{
    DIR     dir;
    FILINFO fi;

    nfiles = fcur = ftop = 0;
    if (f_opendir(&dir, "") != FR_OK)
        return;
    while (nfiles < MAX_FILES && f_readdir(&dir, &fi) == FR_OK && fi.fname[0])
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
/* games: names, cover icons and their cache (ICONS.DAT: "SOI1", count,
   then per game its name (40 bytes) + a 48 x 64 icon) */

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

static void load_cache(unsigned char *have)
{
    FIL f;
    unsigned int hdr[2], i, k;
    char name[NAME_LEN];
    UINT n;

    if (f_open(&f, "/ICONS.DAT", FA_READ) != FR_OK)
        return;
    if (f_read(&f, hdr, 8, &n) == FR_OK && n == 8 && hdr[0] == 0x534F4931u)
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
            }
            else
                f_lseek(&f, f_tell(&f) + TH_BYTES);
        }
    f_close(&f);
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
    jo_printf(10, 12, "READING THE GAME LIST...");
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
            jo_printf(10, 14, "MAKING ICONS %d/%d    ", i + 1, ngames);
            make_thumb(i);
            ++made;
        }
    if (made && mounted)
        save_cache();
    saroo_logf("Saturn OS %s: %d games, %d new icons\n", VERSION, ngames, made);
    gpage = -1;
    jo_clear_screen();
    text_forget();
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
}

/* where game slot i sits in the games window */
static void slot_pos(int i, int *x, int *y)
{
    *x = (win[W_GAMES].c + 1) * 8 + (i % 5) * 56 + 4;
    *y = (win[W_GAMES].r + 2) * 8 + (i / 5) * 80;
}

/* ------------------------------------------------------------------ */
/* drawing */

static void draw_desktop(void)
{
    int i;

    for (i = 0; i < N_ICONS; i++)
    {
        int y = 24 + i * 56;

        sprite_for(-1, icon_id[i], 16, y, ICON, ICON, 500);
        if (i == desk_sel)
            sprite_for(-1, frame_id, 4, y - 4, FR_W, FR_H, 510);
        put(-1, 1, (y + 40) / 8, icon_name[i], i == desk_sel ? T_YELLOW : T_WHITE);
    }
    putf(-1, 0, 0, T_WHITE, "SATURN OS %s  %s  BOOT %d", VERSION, mounted ? label : "NO DISK", boots);
    if (status[0])
        put(-1, 0, 27, status, T_YELLOW);
}

static int title_color(int w)
{
    return front() == w ? T_WHITE : T_BLACK;
}

static void draw_disk(void)
{
    window *p = &win[W_DISK];
    int i, c = p->c + 1, r = p->r;

    put(W_DISK, p->c + 2, r, p->title, title_color(W_DISK));
    putf(W_DISK, p->c + p->cw - 13, r, title_color(W_DISK), "%4u MB FREE", free_mb);
    put(W_DISK, c, r + 1, cut(path, p->cw - 2), T_BLUE);
    for (i = 0; i < DISK_ROWS; i++)
    {
        int e = ftop + i;

        if (e >= nfiles)
            break;
        if (files[e].dir)
            putf(W_DISK, c, r + 3 + i, e == fcur ? T_BLUE : T_BLACK, "%s %-20s  <DIR>", e == fcur ? ">" : " ", cut(files[e].name, 20));
        else
            putf(W_DISK, c, r + 3 + i, e == fcur ? T_BLUE : T_BLACK, "%s %-20s %8u", e == fcur ? ">" : " ", cut(files[e].name, 20), files[e].size);
    }
    putf(W_DISK, c, r + p->ch - 2, T_BLACK, "%d ITEMS", nfiles);
    put(W_DISK, p->c + p->cw - 13, r + p->ch - 2, "<PREV  NEXT>", T_BLUE);
}

static void draw_games(void)
{
    window *p = &win[W_GAMES];
    int i, c = p->c + 1, r = p->r;

    show_page();
    put(W_GAMES, p->c + 2, r, p->title, title_color(W_GAMES));
    if (categories > 0)
        put(W_GAMES, p->c + 8, r, cut(saroo_category_name(category), 18), title_color(W_GAMES));
    putf(W_GAMES, p->c + p->cw - 5, r, title_color(W_GAMES), "%3d", ngames);
    for (i = 0; i < PAGE; i++)
    {
        int g = slot_shown[i], x, y;

        if (g < 0)
            continue;
        slot_pos(i, &x, &y);
        sprite_for(W_GAMES, slot_id[i], x, y, TH_W, TH_H, 500);
        if (g == gcur)
            sprite_for(W_GAMES, frame_id, x - 4, y - 4, FR_W, FR_H, 510);
        put(W_GAMES, x / 8, (y + 64) / 8 + 1, cut(gname[g], 6), g == gcur ? T_BLUE : T_BLACK);
    }
    put(W_GAMES, c, r + p->ch - 3, ngames ? cut(gname[gcur], p->cw - 2) : "NO GAMES FOUND", T_BLACK);
    putf(W_GAMES, c, r + p->ch - 2, T_BLACK, "PAGE %d/%d", gcur / PAGE + 1, (ngames + PAGE - 1) / PAGE);
    put(W_GAMES, p->c + p->cw - 13, r + p->ch - 2, "<PREV  NEXT>", T_BLUE);
}

static void draw(void)
{
    int i;

    if (dirty)
    {
        build_cover();
        draw_frames();
        dirty = 0;
    }
    text_begin();
    draw_desktop();
    for (i = 0; i < nopen; i++)
        if (order[i] == W_DISK)
            draw_disk();
        else
            draw_games();
    text_end();
    jo_sprite_draw3D(ptr_id, CX(ptr_x, 16), CY(ptr_y, 16), 400);   /* last: on top */
}

/* ------------------------------------------------------------------ */
/* actions */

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
    raise_win(W_GAMES);
}

static void close_win(int w)
{
    if (w == W_GAMES)
        save_state(0);
    drop_win(w);
}

static void open_icon(int i)
{
    if (i == I_DISK)
    {
        if (!mounted)
        {
            set_status("NO DISK.VHD");
            return;
        }
        if (!win[W_DISK].open)
            read_dir();
        raise_win(W_DISK);
    }
    else if (i == I_GAMES)
    {
        if (!win[W_GAMES].open)
            open_games(0, 0);
        else
            raise_win(W_GAMES);
    }
    else
    {
        save_state(0);
        saroo_logf("Saturn OS %s: to the SAROO menu\n", VERSION);
        saroo_reboot_to_menu();
        set_status("NEEDS THE AUTO-BOOT FIRMWARE");
    }
}

static void page(int w, int dir)
{
    if (w == W_GAMES)
    {
        gcur += dir * PAGE;
        if (gcur >= ngames)
            gcur = ngames ? ngames - 1 : 0;
        if (gcur < 0)
            gcur = 0;
    }
    else if (w == W_DISK)
    {
        ftop += dir * DISK_ROWS;
        if (ftop > nfiles - DISK_ROWS)
            ftop = nfiles > DISK_ROWS ? nfiles - DISK_ROWS : 0;
        if (ftop < 0)
            ftop = 0;
        fcur = ftop;
    }
}

static void back(void)
{
    int w = front();

    if (w == W_DISK && path[0] && !(path[0] == '/' && path[1] == 0) && f_chdir("..") == FR_OK)
        read_dir();
    else if (w >= 0)
        close_win(w);
}

static void boot_game(void)
{
    save_state(1);
    saroo_logf("Saturn OS %s: booting %s\n", VERSION, gname[gcur]);
    set_status("BOOTING...");
    saroo_boot_game(category, gcur);
    set_status("BOOT FAILED");
}

/* ------------------------------------------------------------------ */
/* input */

enum { HIT_NONE = -1, HIT_DESK = 100, HIT_TITLE = 200, HIT_CLOSE = 300, HIT_PREV = 400, HIT_NEXT = 500,
       HIT_BODY = 600, HIT_GAME = 1000, HIT_FILE = 2000 };

static int inside(int x, int y, int w, int h)
{
    return ptr_x >= x && ptr_x < x + w && ptr_y >= y && ptr_y < y + h;
}

static int hit(void)
{
    int w = owner_at(ptr_x, ptr_y), i;
    window *p;
    int x, y;

    if (w < 0)
    {
        for (i = 0; i < N_ICONS; i++)
            if (inside(4, 20 + i * 56, 56, 56))
                return HIT_DESK + i;
        return HIT_NONE;
    }
    p = &win[w];
    x = p->c * 8;
    y = p->r * 8;
    if (inside(x, y, 10, 9))
        return HIT_CLOSE + w;
    if (inside(x, y, p->cw * 8, 9))
        return HIT_TITLE + w;
    if (inside((p->c + p->cw - 13) * 8, (p->r + p->ch - 2) * 8, 40, 8))
        return HIT_PREV + w;
    if (inside((p->c + p->cw - 6) * 8, (p->r + p->ch - 2) * 8, 40, 8))
        return HIT_NEXT + w;
    if (w == W_GAMES)
        for (i = 0; i < PAGE; i++)
        {
            int sx, sy;

            slot_pos(i, &sx, &sy);
            if (slot_shown[i] >= 0 && inside(sx - 4, sy - 4, 56, 80))
                return HIT_GAME + slot_shown[i];
        }
    if (w == W_DISK)
        for (i = 0; i < DISK_ROWS; i++)
            if (ftop + i < nfiles && inside((p->c + 1) * 8, (p->r + 3 + i) * 8, (p->cw - 2) * 8, 8))
                return HIT_FILE + ftop + i;
    return HIT_BODY + w;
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

/* while the button is held, the window follows the pointer in 8-pixel steps */
static void drag_step(void)
{
    window *p = &win[drag];
    int c = (ptr_x - drag_dx + 4) / 8, r = (ptr_y - drag_dy + 4) / 8;

    if (!jo_is_input_key_pressed(0, JO_KEY_A))
    {
        drag = -1;
        return;
    }
    if (c < 0)
        c = 0;
    if (c > COLS - p->cw)
        c = COLS - p->cw;
    if (r < 1)
        r = 1;
    if (r > ROWS - 2)
        r = ROWS - 2;
    if (c != p->c || r != p->r)
    {
        p->c = c;
        p->r = r;
        dirty = 1;
    }
}

static void step(void)
{
    int h, w, hw, twice;

    move_pointer();
    if (click_age < 99)
        ++click_age;
    if (drag >= 0)
    {
        drag_step();
        return;
    }
    if (jo_is_input_key_down(0, JO_KEY_B) || jo_is_input_key_down(0, JO_KEY_C))
    {
        back();
        return;
    }
    w = front();
    if (w == W_GAMES && categories > 1 && (jo_is_pad1_key_down(JO_KEY_R) || jo_is_pad1_key_down(JO_KEY_L)))
    {
        open_games((category + (jo_is_pad1_key_down(JO_KEY_R) ? 1 : categories - 1)) % categories, 0);
        return;
    }
    if (jo_is_pad1_key_down(JO_KEY_R))
        page(w, 1);
    if (jo_is_pad1_key_down(JO_KEY_L))
        page(w, -1);
    if (!jo_is_input_key_down(0, JO_KEY_A))
        return;

    h = hit();
    twice = (h != HIT_NONE && h == click_item && click_age < 30);
    click_item = twice ? -1 : h;
    click_age = 0;

    hw = owner_at(ptr_x, ptr_y);                    /* a click on a window behind brings it to the front */
    if (hw >= 0 && hw != front())
        raise_win(hw);

    if (h >= HIT_DESK && h < HIT_DESK + N_ICONS)
    {
        desk_sel = h - HIT_DESK;
        if (twice)
            open_icon(desk_sel);
    }
    else if (h >= HIT_CLOSE && h < HIT_CLOSE + N_WIN)
        close_win(h - HIT_CLOSE);
    else if (h >= HIT_TITLE && h < HIT_TITLE + N_WIN)
    {
        drag = h - HIT_TITLE;                       /* held: drag */
        drag_dx = ptr_x - win[drag].c * 8;
        drag_dy = ptr_y - win[drag].r * 8;
    }
    else if (h >= HIT_PREV && h < HIT_PREV + N_WIN)
        page(h - HIT_PREV, -1);
    else if (h >= HIT_NEXT && h < HIT_NEXT + N_WIN)
        page(h - HIT_NEXT, 1);
    else if (h >= HIT_GAME && h < HIT_GAME + MAX_GAMES)
    {
        gcur = h - HIT_GAME;
        if (twice)
            boot_game();
    }
    else if (h >= HIT_FILE && h < HIT_FILE + MAX_FILES)
    {
        fcur = h - HIT_FILE;
        if (twice && files[fcur].dir && f_chdir(files[fcur].name) == FR_OK)
            read_dir();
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

    jo_core_init(C_DESK);
    if (!__jo_vdp2_nbg1_bitmap_reserved)            /* the window layer (256 KB of VDP2 VRAM) */
        __jo_vdp2_reserve_nbg1_bitmap();
    make_sprites();
    level = saroo_api_level();
    mounted = (f_mount(&fs, "", 1) == FR_OK);
    if (mounted)
    {
        label[0] = 0;
        f_getlabel("", label, 0);
        if (f_getfree("", &nclst, &pfs) == FR_OK)
            free_mb = (unsigned int)(nclst * pfs->csize / 2048u);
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
