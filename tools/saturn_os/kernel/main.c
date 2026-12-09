/*******************************************************************
* Saturn OS kernel 0.10 (phase 5): desktop, windows, CD player, settings, file manager,
* WAV and MIDI player, picture viewer.
*
* Loaded by the boot loader from KERNEL.BIN on /SAROO/DISK.VHD (the SAROO
* starts it at power-on and reset, phase 3). Desktop icons:
*
*   Hard disk   the files on DISK.VHD (FAT16, FatFs): [OPEN] shows text files,
*               [DELETE] (click twice), [NEW DIR]; DISK menu COPY / CUT / PASTE (1.12); the PC remote over USB (1.13, sarview.py; the screen mirror 1.14; games list, log, SYSTEM switch 1.15); WAV and MID files open the player, BMP and TGA the
*               picture viewer ([BACKDROP] makes the picture the desktop backdrop)
*   Games       a drawer window: a cover icon for every CD image on the SD
*               card; open one to boot the game; reset during the game (or
*               the debugger's START twice) comes back to the desktop as it
*               was: the same windows, places, folders, files (DESKTOP.CFG,
*               written as the game boots, deleted when read); a power-on
*               opens the drawer on the last game (STATE.CFG)
*   CD drive    the CD player: the disc in the SAROO's drive (a game image
*               mounted from the Games drawer with [MOUNT]) or in the
*               console's own drive; track list, play, pause, stop;
*               [FILES] shows a data disc's folders and files (ISO9660)
*   Settings    desktop colour, pointer speed, backdrop and its style (fit,
*               fill, stretch, centre, tile), TV edge (SAFE: a row and a
*               column in from the edges, for TVs that crop), screen (320 or 352 x 224 or
*               240), game start (reset or fast); [SAVE] writes SETTINGS.CFG
*               (a new screen mode restarts the OS in place, in about a
*               second: the pixel clock change resets the video chips)
*   SAROO       resets into the SAROO's own menu
*
* The pad's d-pad (or a Shuttle Mouse in port 1) moves the pointer.
*   A / left button: click to select, click again to open or boot; hold it
*   on a window's title bar to drag the window; a click on a window brings
*   it to the front; the box at the left of a title bar closes the window.
*   B, C / right button: close the front window (or back to the parent
*   folder). L/R: turn pages (or change category).
*
* Gadgets (buttons, cycle gadgets, checkboxes, sliders, scroll bars) are drawn
* in 3D in the window layer; sliders and scroll bars follow the pointer while
* A is held. Menus on the title line (PROJECT, WINDOW, DISK; START opens
* them too) and requesters (delete, screen switch, SAROO menu, About).
* Cart RAM: the OS's fixed areas in its first 4 MB, the rest (12 MB, or 28 MB
* with AA24) handed out to the viewers and players by cmem.c.
*
* Windows are drawn in VDP2's NBG1 bitmap, text on NBG0 above it, icons and
* the pointer are VDP1 sprites. Window positions snap to the 8-pixel text
* grid. Cover icons are cached in ICONS.DAT.
* Public domain. FatFs R0.15 (C) ChaN, BSD-style licence (ff.c).
*******************************************************************/
#include <jo/jo.h>
#include "saroo_dev.h"
#include "ff.h"
#include "cd.h"
#include "wav.h"
#include "pic.h"
#include "midi.h"
#include "mod.h"
#include "cmem.h"
#include "snd.h"
#include "dbg.h"

/* the OS's log lines (1.15): to saroo.log as before, and the last 1 KB kept
   for the PC remote's log panel. (saroo_dev.h's own lines go straight to
   saroo.log: its macro is replaced only from here on.) */
static char         rm_log[1024];
static int          rm_logn;

static int os_logf(const char *fmt, ...)
{
    char    buf[512];
    va_list ap;
    int     n, i;

    va_start(ap, fmt);
    jo_vsprintf(buf, fmt, ap);
    va_end(ap);
    n = (int)jo_strlen(buf);
    if (n > (int)sizeof(rm_log))
        n = (int)sizeof(rm_log);
    if (rm_logn + n > (int)sizeof(rm_log))          /* full: the oldest lines go */
    {
        int drop = rm_logn + n - (int)sizeof(rm_log);

        for (i = drop; i < rm_logn; i++)
            rm_log[i - drop] = rm_log[i];
        rm_logn -= drop;
    }
    for (i = 0; i < n; i++)
        rm_log[rm_logn++] = buf[i];
    return saroo_api_level() >= 1 ? ((saroo_logf_fn)SAROO_TABLE[0x14 / 4])("%s", buf) : -1;
}
#undef saroo_logf
#define saroo_logf  os_logf

#define VERSION     "1.15"

/* screen: 320 or 352 x 224 or 240 (Settings), text cells of 8 x 8: up to 44 x 30 */
#define COLS_MAX    44
#define ROWS_MAX    30
#define SCR_W       scr_w
#define SCR_H       scr_h
#define COLS        txt_cols
#define ROWS        txt_rows
/* top-left -> jo sprite centre (jo 2026.8: the VDP1 origin is the centre of the screen mode in use) */
#define CX(x, w)    ((x) + (w) / 2 - SCR_W / 2)
#define CY(y, h)    ((y) + (h) / 2 - SCR_H / 2)
static int          scr_w = 352, scr_h = 224, txt_cols = 44, txt_rows = 28;
static const short  screen_modes[4][2] = { { 320, 224 }, { 352, 224 }, { 320, 240 }, { 352, 240 } };
static const char  *const screen_names[4] = { "320X224", "352X224", "320X240", "352X240" };

/* restart in place (a new screen mode): the program's initial data is kept in cart RAM */
#define PRISTINE      ((unsigned char *)0x223C0000u)  /* CS0, past THUMBS (400 icons end at 0x22358000) */
#define PRISTINE_MAX  0x3FF00u
#define RESTART_FLAG  (*(volatile unsigned int *)0x223BFFF0u)
#define RESTART_MAGIC 0x52535452u                     /* 'RSTR' */
extern char         _etext[], _edata[];                 /* the linker's __etext, __edata */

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
#define CD_ROWS     11
/* TV EDGE = SAFE (set_edge 1): everything a row and a column in from the edges, for TVs that crop the picture */
#define EDGE        set_edge
#define TOP_ROW     EDGE                            /* the menu bar */
#define STATUS_ROW  (ROWS - 1 - EDGE)
#define ICON_X      (16 + EDGE * 8)
#define ICON_Y(i)   (8 + EDGE * 8 + (i) * (EDGE ? 38 : 40))     /* desktop icon tops */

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

enum { I_DISK, I_GAMES, I_CD, I_SET, I_SAROO, N_ICONS };
enum { W_DISK, W_GAMES, W_CD, W_SET, W_TEXT, W_PLAY, W_PIC, W_REQ, W_MENU, N_WIN };   /* W_REQ: a requester, W_MENU: a menu */

/* what a click is on (hit()); gadgets carry these too */
enum { HIT_NONE = -1, HIT_DESK = 100, HIT_TITLE = 200, HIT_CLOSE = 300, HIT_PREV = 400, HIT_NEXT = 500,
       HIT_BODY = 600, HIT_MOUNT = 700, HIT_CDBTN = 800, HIT_SET = 900, HIT_DBTN = 950, HIT_PBTN = 970,
       HIT_BACKDROP = 990, HIT_GAME = 1000, HIT_FILE = 2000, HIT_TRACK = 3000, HIT_ISO = 4000, HIT_GAD = 6000,
       HIT_REQ = 7000, HIT_MENU = 7100, HIT_MTITLE = 7500 };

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
static int          mounted, boots, level, cart_mb;         /* cart_mb: cart RAM for programs, 16 or 32 */
static char         label[24], status[44];

/* windows: order[0..nopen-1], the last is the front one */
static window       win[N_WIN] =
{
    { 0, 9, 3, 34, 22, "HARD DISK" },
    { 0, 7, 1, 37, 25, "GAMES" },
    { 0, 8, 4, 35, 22, "CD DRIVE" },
    { 0, 8, 4, 36, 17, "SETTINGS" },
    { 0, 3, 2, 40, 25, "TEXT" },
    { 0, 8, 9, 32, 9, "PLAYER" },
    { 0, 2, 1, 40, 26, "PICTURE" },
    { 0, 8, 9, 28, 8, "REQUEST" },                  /* sized and centred when it opens */
    { 0, 0, 1, 16, 6, "" },                         /* the open menu: placed under its title */
};
static int          order[N_WIN], nopen, dirty = 1;
static signed char  cover[ROWS_MAX][COLS_MAX];      /* front-most window of each cell, -1 desktop */

/* text: built every frame, rows written only when they change */
static char         txt[ROWS_MAX][COLS_MAX + 1], txt_old[ROWS_MAX][COLS_MAX + 1];
static unsigned char tcol[ROWS_MAX][COLS_MAX], tcol_old[ROWS_MAX][COLS_MAX];

/* desktop */
static jo_color     icon_px[N_ICONS][ICON * ICON];
static int          icon_id[N_ICONS], desk_sel;
static const char  *const icon_name[N_ICONS] = { "HARD DISK", "GAMES", "CD DRIVE", "SETTINGS", "SAROO" };

/* hard disk window */
static entry        files[MAX_FILES];
static int          nfiles, fcur, ftop;
static char         path[64];
static int          del_target = -1;                /* the file a DELETE requester asks about */
static char         clip_path[128], clip_name[NAME_LEN];   /* COPY / CUT: the item's full path and name */
static int          clip_cut, clip_dir, cp_on;      /* cp_on: a copy running, a piece per frame */

/* text viewer */
static char         *text_buf;                      /* the whole file (cart RAM, cmem) while the viewer is open */
static int          text_len;
static char         text_title[40], play_title[40], pic_title[40], pic_info[40];

/* picture viewer: the scaled picture, drawn into the window layer */
#define PIC_W       304
#define PIC_H       176
static jo_color     pic_px[PIC_W * PIC_H];
static int          pic_w, pic_h;
static unsigned int *text_line;                     /* where each screen line starts (cart RAM, cmem) */
static int          text_nlines, text_top;
static unsigned int free_mb;

/* games window */
static jo_color     frame_px[FR_W * FR_H], slot_px[TH_W * TH_H];
static int          frame_id, slot_id[PAGE], slot_shown[PAGE], dframe_id;
static jo_color     dframe_px[48 * 44];
static char         gname[MAX_GAMES][NAME_LEN];
static int          categories, category, ngames, gcur, gpage = -1;

/* CD drive window */
static unsigned int cd_toc_buf[CD_TOC_WORDS];
static int          cd_real, cd_have_toc, cd_first, cd_last, cd_sel, cd_top;
static int          cd_st = -1, cd_track, cd_fad, cd_poll;
static char         cd_name[NAME_LEN];

/* data disc files (ISO9660 on track 1): the folder shown, its parents */
typedef struct
{
    char            name[32];
    unsigned int    lba, size;
    int             dir;
} isoent;

#define ISO_MAX     200
#define ISO_DEPTH   8
#define ISO_BUF     ((unsigned char *)0x00200000u)  /* low work RAM (as the cover buffer) */
static isoent       iso[ISO_MAX];
static int          niso, iso_files, iso_sel, iso_top, iso_depth;
static unsigned int iso_dir_lba[ISO_DEPTH], iso_dir_size[ISO_DEPTH];
static char         iso_path[64];

/* settings (SETTINGS.CFG: COLOUR=n, POINTER=n, FASTSTART=n, SCREEN=n, STYLE=n, EDGE=n, SOUNDS=n, DEBUGGER=n, DEBUGSTART=n, BACKDROP=path) */
static int          set_colour, set_ptr = 1, set_fast, set_screen = 1, cur_screen = 1, restarted, set_style = PIC_FIT, set_edge, set_tab, set_sounds = 1;   /* set_tab: the Settings tab shown */
static int          set_debug, set_dbgstart;                /* the game debugger; stop at the game's first instruction */
static int          set_remote = 1;                         /* the PC remote listens (1.15: SYSTEM > PC REMOTE) */
static char         set_backdrop[96], pic_file[96];
static char         text_file[96], play_file[96];   /* full paths of the files shown, for DESKTOP.CFG */
static int          play_auto = 1;                  /* 0: a player reopened after a game stays stopped */
static const char  *const style_names[PIC_STYLES] = { "FIT", "FILL", "STRETCH", "CENTRE", "TILE" };

/* the desktop backdrop: built in low work RAM in rows of 512 pixels, as the
   window layer (NBG1, VDP2 bank A0), and copied there by DMA at each redraw */
#define BACKDROP    ((jo_color *)0x00250000u)       /* 512 x 240 x 2 = 240 KB, up to 0x0028C000 */
#define NBG1_VRAM   ((void *)__jo_vdp2_nbg1_bitmap) /* jo's window layer (bank A0 unless double-buffered) */

/* jo's NBG1 bitmap drawing (vdp2.c; no longer in its header in 2026.8) */
void __jo_vdp2_nbg1_bitmap_fill(const int x, const int y, int width, int height, const jo_color color);
void __jo_vdp2_nbg1_bitmap_blit(const jo_img * const img, const int src_x, const int src_y, int width, int height, const int x, const int y);
static const jo_color desk_cols[5] =
{
    JO_COLOR_RGB(0, 84, 170), JO_COLOR_RGB(0, 110, 110), JO_COLOR_RGB(88, 88, 100),
    JO_COLOR_RGB(0, 0, 0), JO_COLOR_RGB(80, 40, 120)
};
static const char  *const col_names[5] = { "BLUE", "TEAL", "GREY", "BLACK", "PURPLE" };
static const char  *const ptr_names[3] = { "SLOW", "NORMAL", "FAST" };
static const unsigned char ptr_speed[3][3] = { { 1, 2, 3 }, { 1, 3, 6 }, { 2, 5, 9 } };

/* pointer */
static jo_color     ptr_px[16 * 16];
static int          ptr_id, ptr_x = 176, ptr_y = 112, held, mouse, last_mx, last_my;
static int          click_item = -1, click_age = 99, drag = -1, drag_dx, drag_dy;

/* the PC remote (1.13): the viewer's buttons (JO_KEY_ bits) held now and last
   frame, ORed into the pad's, and its pointer (rm_pt: given this frame) */
static unsigned int rm_btn, rm_old;
static int          rm_on, rm_pt, rm_x, rm_y;
static void         rm_state(int s);

/* the screen mirror (1.14): the sprites drawn this frame, as id, x, y, z
   (7 bytes each, big-endian: what the viewer needs to draw them again), and
   how many rows of each sprite image the viewer has (255: all) */
#define RM_DRAWS    32
#define RM_IDS      64
static unsigned char rm_dl[RM_DRAWS * 7], rm_db[RM_DRAWS * 7];
static int          rm_ndl, rm_ndb;
static unsigned char rm_irow[RM_IDS];

static void rm_draw_add(int id, int x, int y, int z)
{
    unsigned char *p = &rm_db[rm_ndb * 7];

    if (rm_ndb >= RM_DRAWS || id < 0 || id >= RM_IDS)
        return;
    p[0] = (unsigned char)id;
    p[1] = (unsigned char)(x >> 8);
    p[2] = (unsigned char)x;
    p[3] = (unsigned char)(y >> 8);
    p[4] = (unsigned char)y;
    p[5] = (unsigned char)(z >> 8);
    p[6] = (unsigned char)z;
    ++rm_ndb;
}

static void rm_forget(int id)                       /* a sprite image changed: send it again */
{
    if (id >= 0 && id < RM_IDS)
        rm_irow[id] = 0;
}

static int key_held(int k)                          /* held (pad, mouse or the viewer) */
{
    return jo_is_input_key_pressed(0, (jo_gamepad_keys)k) || (rm_btn & (unsigned int)k);
}

static int key_hit(int k)                           /* pressed this frame */
{
    return jo_is_input_key_down(0, (jo_gamepad_keys)k) || ((rm_btn & (unsigned int)k) && !(rm_old & (unsigned int)k));
}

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

static int          backdrop_ok;

static void set_status(const char *s)
{
    int k;

    for (k = 0; s[k] && s[k] == status[k]; k++)
        ;
    if (s[k] == status[k])
        return;
    if (backdrop_ok)                                /* its backing strip on the backdrop */
        dirty = 1;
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
            char run[COLS_MAX + 1];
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
    if (x < 0)                                      /* clipped to the screen (the layer wraps around) */
    {
        w += x;
        x = 0;
    }
    if (y < 0)
    {
        h += y;
        y = 0;
    }
    if (x + w > SCR_W)
        w = SCR_W - x;
    if (y + h > SCR_H)
        h = SCR_H - y;
    if (w > 0 && h > 0)
        __jo_vdp2_nbg1_bitmap_fill(x, y, w, h, c);
}

/* ------------------------------------------------------------------ */
/* gadgets: buttons, cycle gadgets, checkboxes, sliders and scroll bars in
   the Workbench look. A window's draw function declares its gadgets every
   frame (gad_*), each with the HIT code its click gives, so the actions stay
   in step(). Their 3D frames are drawn in the window layer just after their
   window's frame, so windows in front cover them; the layer is redrawn
   whenever a gadget moves or changes (pressed, checked, value). hit() finds
   them under the pointer; sliders and scroll bars follow it while A is held. */

#define C_PRESSED   JO_COLOR_RGB(150, 150, 166)
#define C_TRACK     JO_COLOR_RGB(160, 160, 170)
#define MAX_GADS    48
#define KNOB_W      16                              /* slider knob */

enum { G_BUTTON, G_CYCLE, G_CHECK, G_SLIDER, G_SCROLL, G_ITEM, G_MTITLE };     /* G_ITEM: a menu item, G_MTITLE: a menu title */

typedef struct
{
    int     win, kind, hit, state;                  /* state: pressed / selected / checked; scroll bar: the part held */
    int     x, y, w, h, hw;                         /* frame in pixels; hw: width that takes clicks */
    int     *val, cur, max, total, vis;             /* slider: *val in 0..max; scroll bar: *val = top line of total, vis shown */
} gadget;

static gadget       gads[MAX_GADS], gads_drawn[MAX_GADS];
static int          ngads, ngads_drawn, held_hit = -1;
static int          act_kind = -1, act_part, act_grab, act_age;     /* the slider or scroll bar being held */
static int          *act_val;

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static gadget *gad_add(int owner, int kind, int hit, int x, int y, int w, int h)
{
    gadget *g;

    if (ngads >= MAX_GADS)
        return 0;
    g = &gads[ngads++];
    jo_memset(g, 0, sizeof(*g));
    g->win = owner;
    g->kind = kind;
    g->hit = hit;
    g->x = x;
    g->y = y;
    g->w = g->hw = w;
    g->h = h;
    return g;
}

/* a button over cells c .. c+len+1 of row r; selected: drawn pressed in (a choice that is on) */
static void gad_button(int owner, int c, int r, const char *text, int hit, int selected)
{
    int n = jo_strlen(text);
    gadget *g = gad_add(owner, G_BUTTON, hit, c * 8 + 1, r * 8 - 2, (n + 2) * 8 - 2, 12);

    if (g)
        g->state = selected || held_hit == hit;
    put(owner, c + 1, r, text, T_BLACK);
}

/* a cycle gadget, w cells: < value >; the left half gives hit (back), the right half hit + 1 (on) */
static void gad_cycle(int owner, int c, int r, int w, const char *value, int hit)
{
    int n = jo_strlen(value);
    gadget *g = gad_add(owner, G_CYCLE, hit, c * 8 + 1, r * 8 - 2, w * 8 - 2, 12);

    if (g)
        g->state = held_hit == hit || held_hit == hit + 1;
    put(owner, c + 1, r, "<", T_BLACK);
    put(owner, c + w - 2, r, ">", T_BLACK);
    put(owner, c + 2 + (w - 4 - n) / 2, r, cut(value, w - 4), T_BLACK);
}

/* a checkbox with its label to the right (the label takes clicks too) */
static void gad_check(int owner, int c, int r, const char *text, int checked, int hit)
{
    gadget *g = gad_add(owner, G_CHECK, hit, c * 8 + 1, r * 8 - 2, 14, 12);

    if (g)
    {
        g->state = checked;
        g->hw = (3 + jo_strlen(text)) * 8;
    }
    put(owner, c + 3, r, text, T_BLACK);
}

/* a slider, w cells, for *val in 0..max */
static void gad_slider(int owner, int c, int r, int w, int *val, int max)
{
    gadget *g = gad_add(owner, G_SLIDER, -1, c * 8 + 1, r * 8 - 2, w * 8 - 2, 12);

    if (g)
    {
        g->val = val;
        g->cur = *val;
        g->max = max;
        g->state = act_val == val;
    }
}

/* a vertical scroll bar in column c, rows r .. r+h-1, for a list of total
   lines showing vis from *top (clamped here) */
static void gad_scroll(int owner, int c, int r, int h, int *top, int total, int vis)
{
    gadget *g;

    *top = clampi(*top, 0, total > vis ? total - vis : 0);
    g = gad_add(owner, G_SCROLL, -1, c * 8, r * 8, 8, h * 8);
    if (g)
    {
        g->val = top;
        g->cur = *top;
        g->total = total;
        g->vis = vis;
        g->state = act_val == top ? act_part : 0;
    }
}

/* a menu item, w cells wide: highlighted while the pointer is on it */
static void gad_item(int owner, int c, int r, int w, const char *text, int hit)
{
    gadget *g = gad_add(owner, G_ITEM, hit, c * 8, r * 8, w * 8, 8);
    int on = ptr_x >= c * 8 && ptr_x < (c + w) * 8 && ptr_y >= r * 8 && ptr_y < r * 8 + 8;

    if (g)
        g->state = on;
    put(owner, c + 1, r, text, on ? T_WHITE : T_BLACK);
}

/* a menu title on the screen's title line: shown pressed while its menu is open */
static void gad_mtitle(int c, int r, const char *text, int hit, int open)
{
    gadget *g = gad_add(-1, G_MTITLE, hit, c * 8, r * 8, (jo_strlen(text) + 2) * 8, 8);

    if (g)
        g->state = open;
    put(-1, c + 1, r, text, open ? T_BLACK : T_WHITE);
}

static int gad_same(const gadget *a, const gadget *b)
{
    return a->win == b->win && a->kind == b->kind && a->hit == b->hit && a->state == b->state && a->x == b->x &&
           a->y == b->y && a->w == b->w && a->h == b->h && a->cur == b->cur && a->max == b->max &&
           a->total == b->total && a->vis == b->vis;
}

/* raised (in = 0) or pressed-in (in = 1) 3D frame */
static void bevel(int x, int y, int w, int h, int in, jo_color face)
{
    fill(x, y, w, h, face);
    fill(x, y, w, 1, in ? C_EDGE : C_LIGHT);
    fill(x, y, 1, h, in ? C_EDGE : C_LIGHT);
    fill(x, y + h - 1, w, 1, in ? C_LIGHT : C_EDGE);
    fill(x + w - 1, y, 1, h, in ? C_LIGHT : C_EDGE);
}

/* the scroll bar's knob: from the top line shown */
static void scroll_knob(const gadget *g, int top, int *ky, int *kh)
{
    int ty = g->y + 9, th = g->h - 18;

    if (g->total <= g->vis || th <= 0)
    {
        *ky = ty;
        *kh = th;
        return;
    }
    *kh = clampi(th * g->vis / g->total, 6, th);
    *ky = ty + (th - *kh) * top / (g->total - g->vis);
}

static void gad_draw(const gadget *g)
{
    int k, ky, kh;

    switch (g->kind)
    {
    case G_BUTTON:
        bevel(g->x, g->y, g->w, g->h, g->state, g->state ? C_PRESSED : C_BODY);
        break;
    case G_CYCLE:
        bevel(g->x, g->y, g->w, g->h, g->state, g->state ? C_PRESSED : C_BODY);
        fill(g->x + 15, g->y + 2, 1, g->h - 4, C_EDGE);             /* lines beside the arrows */
        fill(g->x + 16, g->y + 2, 1, g->h - 4, C_LIGHT);
        fill(g->x + g->w - 17, g->y + 2, 1, g->h - 4, C_EDGE);
        fill(g->x + g->w - 16, g->y + 2, 1, g->h - 4, C_LIGHT);
        break;
    case G_CHECK:
        bevel(g->x, g->y, g->w, g->h, 0, C_BODY);
        if (g->state)                                               /* the tick */
        {
            fill(g->x + 3, g->y + 5, 2, 2, C_EDGE);
            fill(g->x + 5, g->y + 7, 2, 2, C_EDGE);
            fill(g->x + 7, g->y + 5, 2, 2, C_EDGE);
            fill(g->x + 9, g->y + 3, 2, 2, C_EDGE);
        }
        break;
    case G_SLIDER:
        bevel(g->x, g->y, g->w, g->h, 1, C_TRACK);
        k = g->max > 0 ? g->x + 1 + g->cur * (g->w - 2 - KNOB_W) / g->max : g->x + 1;
        bevel(k, g->y + 1, KNOB_W, g->h - 2, 0, g->state ? C_PRESSED : C_BODY);
        break;
    case G_SCROLL:
        bevel(g->x, g->y, 8, 8, g->state == 1, g->state == 1 ? C_PRESSED : C_BODY);                     /* up */
        fill(g->x + 3, g->y + 2, 2, 1, C_EDGE);
        fill(g->x + 2, g->y + 3, 4, 1, C_EDGE);
        fill(g->x + 1, g->y + 4, 6, 1, C_EDGE);
        bevel(g->x, g->y + g->h - 8, 8, 8, g->state == 2, g->state == 2 ? C_PRESSED : C_BODY);          /* down */
        fill(g->x + 1, g->y + g->h - 6, 6, 1, C_EDGE);
        fill(g->x + 2, g->y + g->h - 5, 4, 1, C_EDGE);
        fill(g->x + 3, g->y + g->h - 4, 2, 1, C_EDGE);
        bevel(g->x, g->y + 8, 8, g->h - 16, 1, C_TRACK);                                                 /* track */
        scroll_knob(g, g->cur, &ky, &kh);
        if (kh > 0)
            bevel(g->x + 1, ky, 6, kh, 0, g->state == 3 ? C_PRESSED : C_BODY);
        break;
    case G_ITEM:
        if (g->state)
            fill(g->x, g->y, g->w, g->h, C_TITLE);
        break;
    case G_MTITLE:
        if (g->state)
            fill(g->x, g->y, g->w, g->h, C_LIGHT);
        break;
    }
}

/* a slider or scroll bar held with A: its value from the pointer (start: the press itself) */
static void gad_track(const gadget *g, int start)
{
    if (g->kind == G_SLIDER)
    {
        int span = g->w - 2 - KNOB_W;

        if (g->max > 0 && span > 0)
            *g->val = clampi(((ptr_x - g->x - 1 - KNOB_W / 2) * g->max + span / 2) / span, 0, g->max);
        return;
    }
    {
        int ky, kh, th = g->h - 18, maxtop = g->total > g->vis ? g->total - g->vis : 0;

        scroll_knob(g, *g->val, &ky, &kh);
        if (start)
        {
            act_age = 0;
            if (ptr_y < g->y + 8)
                act_part = 1;                       /* up arrow */
            else if (ptr_y >= g->y + g->h - 8)
                act_part = 2;                       /* down arrow */
            else if (ptr_y >= ky && ptr_y < ky + kh)
            {
                act_part = 3;                       /* the knob: dragged */
                act_grab = ptr_y - ky;
            }
            else
                act_part = ptr_y < ky ? 4 : 5;      /* the track above / below it: a page */
        }
        if (act_part == 3)
        {
            if (maxtop > 0 && th > kh)
                *g->val = clampi(((ptr_y - act_grab - g->y - 9) * maxtop + (th - kh) / 2) / (th - kh), 0, maxtop);
        }
        else if (start || (act_age > 15 && act_age % 3 == 0))     /* held: repeats */
        {
            int d = act_part == 1 ? -1 : act_part == 2 ? 1 : act_part == 4 ? -g->vis : g->vis;

            *g->val = clampi(*g->val + d, 0, maxtop);
        }
    }
}

static void draw_frames(void)
{
    int i;

    fill(0, 0, backdrop_ok ? 1 : SCR_W, backdrop_ok ? 1 : SCR_H, desk_cols[set_colour]);  /* (also readies jo's layer) */
    if (backdrop_ok)
    {
        jo_dma_copy(BACKDROP, NBG1_VRAM, 1024u * (unsigned int)SCR_H);
        fill(0, TOP_ROW * 8, SCR_W, 8, desk_cols[set_colour]);             /* the title line */
        for (i = 0; i < N_ICONS; i++)                                       /* the icon names */
            fill(8 + EDGE * 8, (ICON_Y(i) + 34) / 8 * 8, (int)jo_strlen(icon_name[i]) * 8, 8, desk_cols[set_colour]);
        if (status[0])
            fill(EDGE * 8, STATUS_ROW * 8, (int)jo_strlen(status) * 8, 8, desk_cols[set_colour]);
    }
    for (i = 0; i < ngads_drawn; i++)                                       /* the menu titles */
        if (gads_drawn[i].win < 0)
            gad_draw(&gads_drawn[i]);
    for (i = 0; i < nopen; i++)
    {
        window *w = &win[order[i]];
        int x = w->c * 8, y = w->r * 8, pw = w->cw * 8, ph = w->ch * 8;
        int is_front = (i == nopen - 1);

        if (y + ph > SCR_H)                         /* a window dragged low is cut at the bottom */
            ph = SCR_H - y;
        fill(x, y, pw, ph, C_EDGE);                                         /* edge */
        fill(x + 1, y + 1, pw - 2, ph - 2, C_BODY);                         /* body */
        if (order[i] != W_MENU)                                             /* a menu has no title bar */
        {
            fill(x + 1, y + 1, pw - 2, 7, is_front ? C_TITLE : C_TITLE_BG); /* title bar */
            fill(x + 1, y + 8, pw - 2, 1, C_EDGE);
            fill(x + 2, y + 1, 6, 6, C_LIGHT);                              /* close gadget */
            fill(x + 3, y + 2, 4, 4, C_EDGE);
            fill(x + 4, y + 3, 2, 2, C_LIGHT);
        }
        if (order[i] == W_PIC && pic_w > 0)                                 /* the picture, centred */
        {
            jo_img img = { (unsigned short)pic_w, (unsigned short)pic_h, pic_px };
            int px = x + 8 + (PIC_W - pic_w) / 2, py = y + 16 + (PIC_H - pic_h) / 2;
            int ph2 = py + pic_h > SCR_H ? SCR_H - py : pic_h;          /* a window dragged low: cut */

            if (ph2 > 0)
                __jo_vdp2_nbg1_bitmap_blit(&img, 0, 0, pic_w, ph2, px, py);
        }
        {
            int k;

            for (k = 0; k < ngads_drawn; k++)                               /* its gadgets */
                if (gads_drawn[k].win == order[i])
                    gad_draw(&gads_drawn[k]);
        }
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
    p = icon_px[I_CD];                              /* a silver disc with a hole */
    for (y = 0; y < ICON; y++)
        for (x = 0; x < ICON; x++)
        {
            int dx = 2 * x - 31, dy = 2 * y - 31, d = dx * dx + dy * dy;

            if (d <= 29 * 29 && d >= 6 * 6)
                p[y * ICON + x] = (d < 12 * 12) ? JO_COLOR_RGB(150, 150, 170) :
                                  ((dx + dy) > 20 ? JO_COLOR_RGB(255, 255, 255) : JO_COLOR_RGB(200, 200, 215));
        }
    p = icon_px[I_SET];                             /* three sliders */
    for (i = 0; i < 3; i++)
    {
        rect(p, ICON, 4, 7 + i * 8, 28, 9 + i * 8, JO_COLOR_RGB(220, 220, 220));
        rect(p, ICON, 8 + i * 7, 4 + i * 8, 13 + i * 7, 12 + i * 8, JO_COLOR_RGB(255, 140, 40));
    }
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

    rect(dframe_px, 48, 0, 0, 48, 44, clear);       /* desktop selection frame */
    rect(dframe_px, 48, 0, 0, 48, 2, C_SEL);
    rect(dframe_px, 48, 0, 42, 48, 44, C_SEL);
    rect(dframe_px, 48, 0, 0, 2, 44, C_SEL);
    rect(dframe_px, 48, 46, 0, 48, 44, C_SEL);
    {
        jo_img img = { 48, 44, dframe_px };

        dframe_id = jo_sprite_add(&img);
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
    {
        jo_sprite_draw3D(id, CX(x, w), CY(y, h), z);
        rm_draw_add(id, x, y, z);
    }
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

/* the folder now + name, or "" if it doesn't fit */
static void full_path(char *d, int size, const char *name)
{
    int k;

    if (f_getcwd(d, size) != FR_OK)
        d[0] = 0;
    k = jo_strlen(d);
    if (k && d[k - 1] != '/' && k < size - 1)
        d[k++] = '/', d[k] = 0;
    if (k + jo_strlen(name) < size)
        copy_str(d + k, name, size - k);
    else
        d[0] = 0;
}

/* ------------------------------------------------------------------ */
/* desktop state across a game: STATE.CFG = "G category game" or "D" */

static void save_state(int games_open)
{
    FIL  f;
    char buf[32];
    UINT n;

    if (!mounted || cd_real)                        /* no disk while the console drive is selected */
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

/* SETTINGS.CFG: lines KEY=number */
static int setting(const char *buf, const char *key, int def, int max)
{
    const char *s = buf;
    int k;

    while (*s)
    {
        for (k = 0; key[k] && s[k] == key[k]; k++)
            ;
        if (!key[k] && s[k] == '=')
        {
            const char *v = s + k + 1;
            int n = parse_int(&v);

            return n <= max ? n : def;
        }
        while (*s && *s != '\n')
            ++s;
        if (*s)
            ++s;
    }
    return def;
}

/* a text setting: the rest of the KEY= line */
static void setting_str(const char *buf, const char *key, char *out, int size)
{
    const char *s = buf;
    int k, n;

    out[0] = 0;
    while (*s)
    {
        for (k = 0; key[k] && s[k] == key[k]; k++)
            ;
        if (!key[k] && s[k] == '=')
        {
            s += k + 1;
            for (n = 0; n < size - 1 && s[n] && s[n] != '\r' && s[n] != '\n'; n++)
                out[n] = s[n];
            out[n] = 0;
            return;
        }
        while (*s && *s != '\n')
            ++s;
        if (*s)
            ++s;
    }
}

static void load_settings(void)
{
    FIL  f;
    char buf[320];
    UINT n = 0;

    if (!mounted || f_open(&f, "/SETTINGS.CFG", FA_READ) != FR_OK)
        return;
    f_read(&f, buf, sizeof(buf) - 1, &n);
    f_close(&f);
    buf[n] = 0;
    set_colour = setting(buf, "COLOUR", 0, 4);
    set_ptr = setting(buf, "POINTER", 1, 2);
    set_fast = setting(buf, "FASTSTART", 0, 1);
    set_screen = setting(buf, "SCREEN", 1, 3);
    set_edge = setting(buf, "EDGE", 0, 1);
    set_sounds = setting(buf, "SOUNDS", 1, 1);
    set_debug = setting(buf, "DEBUGGER", 0, 1);
    set_dbgstart = setting(buf, "DEBUGSTART", 0, 1);
    set_remote = setting(buf, "REMOTE", 1, 1);
    set_style = setting(buf, "STYLE", PIC_FIT, PIC_STYLES - 1);
    setting_str(buf, "BACKDROP", set_backdrop, sizeof(set_backdrop));
}

/* the backdrop picture in the current screen mode, style and colour (none: the plain colour) */
static void load_backdrop(void)
{
    backdrop_ok = 0;
    if (set_backdrop[0] && mounted)
    {
        set_status("LOADING THE BACKDROP...");
        backdrop_ok = pic_backdrop(set_backdrop, BACKDROP, 512, SCR_W, SCR_H, set_style, desk_cols[set_colour]) == 0;
        set_status(backdrop_ok ? "" : "CAN'T LOAD THE BACKDROP");
    }
    dirty = 1;
}

static int save_settings(void)
{
    FIL  f;
    char buf[256];
    UINT n;

    if (!mounted || cd_real)
        return -1;
    jo_sprintf(buf, "COLOUR=%d\r\nPOINTER=%d\r\nFASTSTART=%d\r\nSCREEN=%d\r\nSTYLE=%d\r\nEDGE=%d\r\nSOUNDS=%d\r\nDEBUGGER=%d\r\nDEBUGSTART=%d\r\nREMOTE=%d\r\nBACKDROP=%s\r\n",
               set_colour, set_ptr, set_fast, set_screen, set_style, set_edge, set_sounds, set_debug, set_dbgstart, set_remote,
               set_backdrop);
    if (f_open(&f, "/SETTINGS.CFG", FA_WRITE | FA_CREATE_ALWAYS) != FR_OK)
        return -1;
    f_write(&f, buf, jo_strlen(buf), &n);
    f_close(&f);
    return 0;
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
            rm_forget(slot_id[i]);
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
/* menus: titles on the screen's title line; a click on one opens its menu
   (moving across the titles switches menus), a click on an item does it, a
   click anywhere else (or B, C) closes the menu. START opens the first. */

#define N_MENUS     4
#define MENU_ITEMS  8
static const char  *const menu_title[N_MENUS] = { "PROJECT", "WINDOW", "DISK", "DEBUG" };
static const unsigned char menu_col[N_MENUS] = { 0, 9, 17, 23 };
static char         dbg_item[2][24];                /* the DEBUG menu's switches, with their state */
static const char  *menu_items[N_MENUS][MENU_ITEMS] =
{
    { "ABOUT...", "SAROO MENU...", 0 },
    { "HARD DISK", "GAMES", "CD DRIVE", "SETTINGS", "CLOSE ALL", 0 },
    { "OPEN", "DELETE...", "NEW DIR", "PARENT", "COPY", "CUT", "PASTE", 0 },
    { dbg_item[0], dbg_item[1], "DEBUG SETTINGS...", "LAST STOP...", "LOAD STATE...", 0 },
};
static int          menu_open = -1;

static void close_menu(void)
{
    if (menu_open >= 0)
    {
        menu_open = -1;
        drop_win(W_MENU);
    }
}

static void open_menu(int m)
{
    window *p = &win[W_MENU];
    int n, w = 0, k;

    jo_sprintf(dbg_item[0], "DEBUGGER: %s", set_debug ? "ON" : "OFF");
    jo_sprintf(dbg_item[1], "STOP AT START: %s", set_dbgstart ? "ON" : "OFF");
    for (n = 0; n < MENU_ITEMS && menu_items[m][n]; n++)
        if ((k = jo_strlen(menu_items[m][n])) > w)
            w = k;
    menu_open = m;
    p->cw = w + 4;
    p->ch = n + 2;
    p->c = menu_col[m] + EDGE + p->cw > COLS ? COLS - p->cw : menu_col[m] + EDGE;
    p->r = TOP_ROW + 1;
    raise_win(W_MENU);
}

static void draw_menu(void)
{
    window *p = &win[W_MENU];
    int i;

    jo_sprintf(dbg_item[0], "DEBUGGER: %s", set_debug ? "ON" : "OFF");
    jo_sprintf(dbg_item[1], "STOP AT START: %s", set_dbgstart ? "ON" : "OFF");
    for (i = 0; i < MENU_ITEMS && menu_items[menu_open][i]; i++)
        gad_item(W_MENU, p->c + 1, p->r + 1 + i, p->cw - 2, menu_items[menu_open][i], HIT_MENU + menu_open * 16 + i);
}

/* ------------------------------------------------------------------ */
/* requesters: a small window in the middle of the screen with up to three
   lines and one or two buttons; while it is open nothing else takes clicks
   (B, C or its close box: the second button) */

enum { REQ_NONE, REQ_DELETE, REQ_SAROO, REQ_SCREEN, REQ_ABOUT, REQ_LOADST };
static unsigned char st_have[4];                    /* REQ_LOADST: the game's save state slots with a file */
static void load_state_req(void);
static void load_state_slot(int i);
static int          req_kind;
static char         req_title[24], req_line[3][40], req_ok[12], req_cancel[12];

static void req_open(int kind, const char *title, const char *l1, const char *l2, const char *l3,
                     const char *ok, const char *cancel)
{
    window *p = &win[W_REQ];
    const char *ls[3];
    int i, w, n = 0;

    close_menu();
    ls[0] = l1;
    ls[1] = l2;
    ls[2] = l3;
    req_kind = kind;
    copy_str(req_title, title, sizeof(req_title));
    copy_str(req_ok, ok, sizeof(req_ok));
    copy_str(req_cancel, cancel ? cancel : "", sizeof(req_cancel));
    w = jo_strlen(req_ok) + 2 + (cancel ? jo_strlen(req_cancel) + 4 : 0);
    if (jo_strlen(req_title) + 4 > w)
        w = jo_strlen(req_title) + 4;
    for (i = 0; i < 3; i++)
    {
        copy_str(req_line[i], ls[i] ? ls[i] : "", sizeof(req_line[i]));
        if (req_line[i][0])
            n = i + 1;
        if (jo_strlen(req_line[i]) > w)
            w = jo_strlen(req_line[i]);
    }
    p->cw = clampi(w + 4, 24, COLS);
    p->ch = n + 6;
    p->c = (COLS - p->cw) / 2;
    p->r = (ROWS - p->ch) / 2;
    p->title = req_title;
    raise_win(W_REQ);
    snd_chime();
}

static void req_close(void)
{
    req_kind = REQ_NONE;
    drop_win(W_REQ);
}

static void draw_req(void)
{
    window *p = &win[W_REQ];
    int i;

    put(W_REQ, p->c + 2, p->r, p->title, front() == W_REQ ? T_WHITE : T_BLACK);
    for (i = 0; i < 3; i++)
        put(W_REQ, p->c + 2, p->r + 2 + i, cut(req_line[i], p->cw - 4), T_BLACK);
    if (req_kind == REQ_LOADST)                     /* a button per slot (HIT_REQ + 2 + slot): only the saved ones answer */
    {
        static const char *const sn[4] = { "S1", "S2", "S3", "S4" };

        for (i = 0; i < 4; i++)
            gad_button(W_REQ, p->c + 1 + i * 5, p->r + p->ch - 2, sn[i], HIT_REQ + 2 + i, 0);
    }
    else
        gad_button(W_REQ, p->c + 1, p->r + p->ch - 2, req_ok, HIT_REQ, 0);
    if (req_cancel[0])
        gad_button(W_REQ, p->c + p->cw - 3 - jo_strlen(req_cancel), p->r + p->ch - 2, req_cancel, HIT_REQ + 1, 0);
}

/* ------------------------------------------------------------------ */
/* drawing */

static void draw_desktop(void)
{
    int i;

    for (i = 0; i < N_ICONS; i++)
    {
        int y = ICON_Y(i);

        sprite_for(-1, icon_id[i], ICON_X, y, ICON, ICON, 500);
        if (i == desk_sel)
            sprite_for(-1, dframe_id, ICON_X - 8, y - 2, 48, 44, 510);  /* (2 down: clear of the name above) */
        put(-1, 1 + EDGE, (y + 34) / 8, icon_name[i], i == desk_sel ? T_YELLOW : T_WHITE);
    }
    for (i = 0; i < N_MENUS; i++)                   /* the menu bar */
        gad_mtitle(menu_col[i] + EDGE, TOP_ROW, menu_title[i], HIT_MTITLE + i, menu_open == i);
    {
        unsigned int tenths = cmem_free_bytes() / 104858u;     /* free cart RAM, in 0.1 MB */
        char buf[16];
        int  menus_end = menu_col[N_MENUS - 1] + EDGE + jo_strlen(menu_title[N_MENUS - 1]) + 2;

        jo_sprintf(buf, "%u.%u MB FREE", tenths / 10u, tenths % 10u);
        if (COLS - EDGE - jo_strlen(buf) <= menus_end)
            jo_sprintf(buf, "%u.%u MB", tenths / 10u, tenths % 10u);   /* (narrow screen: next to the menus) */
        put(-1, COLS - EDGE - jo_strlen(buf), TOP_ROW, buf, T_WHITE);
    }
    if (status[0])
        put(-1, EDGE, STATUS_ROW, status, T_YELLOW);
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
    gad_scroll(W_DISK, p->c + p->cw - 2, r + 3, DISK_ROWS, &ftop, nfiles, DISK_ROWS);
    if (clip_path[0])                               /* what PASTE would put here */
        putf(W_DISK, c, r + p->ch - 4, T_BLACK, "%d ITEMS  %s %s", nfiles, clip_cut ? "CUT:" : "COPY:", cut(clip_name, p->cw - 18));
    else
        putf(W_DISK, c, r + p->ch - 4, T_BLACK, "%d ITEMS", nfiles);
    gad_button(W_DISK, c, r + p->ch - 2, "OPEN", HIT_DBTN, 0);
    gad_button(W_DISK, c + 7, r + p->ch - 2, "DELETE", HIT_DBTN + 1, 0);
    gad_button(W_DISK, c + 16, r + p->ch - 2, "NEW DIR", HIT_DBTN + 2, 0);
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
    gad_button(W_GAMES, c + 12, r + p->ch - 2, "<", HIT_PREV + W_GAMES, 0);
    gad_button(W_GAMES, c + 16, r + p->ch - 2, ">", HIT_NEXT + W_GAMES, 0);
    gad_button(W_GAMES, c + 21, r + p->ch - 2, "MOUNT", HIT_MOUNT, 0);
}

/* ---- the CD drive window ---- */

static void cd_read_toc(void)
{
    cd_have_toc = 0;
    cd_sel = cd_top = 0;
    if (cd_toc(cd_toc_buf) != 0)
        return;
    cd_first = (cd_toc_buf[CD_TOC_FIRST] >> 16) & 0xff;
    cd_last = (cd_toc_buf[CD_TOC_LAST] >> 16) & 0xff;
    if (cd_first < 1 || cd_first > 99 || cd_last < cd_first || cd_last > 99)
        return;
    cd_have_toc = 1;
    cd_sel = cd_first - 1;
}

static int cd_track_fad(int t)                      /* start of track t (1..99), lead-out after the last */
{
    if (t > cd_last)
        return CD_FAD(cd_toc_buf[CD_TOC_LEADOUT]);
    return CD_FAD(cd_toc_buf[t - 1]);
}

static void cd_refresh(void)
{
    if (cd_status(&cd_st, &cd_track, &cd_fad) != 0)
        cd_st = -1;
}

static void cd_use(int real)
{
    if (real != cd_real)
    {
        saroo_cd_select(real);
        cd_real = real;
        if (real)
            copy_str(cd_name, "CONSOLE DRIVE", NAME_LEN);
    }
    iso_files = 0;
    cd_init();
    cd_read_toc();
    cd_refresh();
}

static void cd_back_to_saroo(void)                  /* the hard disk works again (stops a real disc) */
{
    if (cd_real)
    {
        saroo_cd_select(0);
        cd_real = 0;
        cd_have_toc = 0;
        iso_files = 0;
        cd_name[0] = 0;
    }
}

static void cd_play_track(int t)
{
    if (!cd_have_toc || t < cd_first || t > cd_last)
        return;
    if (CD_IS_DATA(cd_toc_buf[t - 1]))
    {
        set_status("TRACK IS DATA, NOT AUDIO");
        return;
    }
    cd_sound_on();
    cd_play(cd_track_fad(t), cd_track_fad(t + 1));
    cd_sel = t - 1;
    set_status("");
    cd_refresh();
}

/* ---- ISO9660 ---- */

typedef int (*saroo_sector_fn)(int fad, int size, unsigned char *buf);

static unsigned int le32(const unsigned char *p)
{
    return p[0] | (p[1] << 8) | (p[2] << 16) | ((unsigned int)p[3] << 24);
}

/* n 2048-byte sectors from logical block lba (FAD = LBA + 150) */
static int iso_read(unsigned int lba, int n, unsigned char *buf)
{
    return ((saroo_sector_fn)SAROO_TABLE[0x04 / 4])((int)lba + 150, n * 2048, buf);
}

static void iso_list(unsigned int lba, unsigned int size)
{
    int nsec = (int)((size + 2047) / 2048), off = 0;

    niso = iso_sel = iso_top = 0;
    if (nsec > 16)                                  /* up to 32 KB of folder (about 700 entries) */
        nsec = 16;
    if (iso_read(lba, nsec, ISO_BUF) <= 0)
    {
        set_status("CAN'T READ THE DISC");
        return;
    }
    while (off < nsec * 2048 && niso < ISO_MAX)
    {
        const unsigned char *r = ISO_BUF + off;
        int len = r[0], nl, k;

        if (len == 0)                               /* padding to the end of the sector */
        {
            off = (off / 2048 + 1) * 2048;
            continue;
        }
        nl = r[32];
        if (!(nl == 1 && (r[33] == 0 || r[33] == 1)))   /* not "." or ".." */
        {
            isoent *e = &iso[niso++];

            for (k = 0; k < nl && k < 31 && r[33 + k] != ';'; k++)
                e->name[k] = (char)r[33 + k];
            e->name[k] = 0;
            e->lba = le32(r + 2);
            e->size = le32(r + 10);
            e->dir = (r[25] & 0x02) != 0;
        }
        off += len;
    }
}

static void iso_open_root(void)
{
    iso_depth = 0;
    if (iso_read(16, 1, ISO_BUF) <= 0 || ISO_BUF[1] != 'C' || ISO_BUF[2] != 'D' || ISO_BUF[3] != '0' ||
        ISO_BUF[4] != '0' || ISO_BUF[5] != '1')
    {
        set_status("NO ISO9660 FILES ON THIS DISC");
        return;
    }
    iso_dir_lba[0] = le32(ISO_BUF + 156 + 2);       /* the root directory record */
    iso_dir_size[0] = le32(ISO_BUF + 156 + 10);
    copy_str(iso_path, "/", sizeof(iso_path));
    iso_list(iso_dir_lba[0], iso_dir_size[0]);
    iso_files = 1;
    set_status("");
}

static void iso_enter(int i)
{
    int n;

    if (i < 0 || i >= niso || !iso[i].dir || iso_depth + 1 >= ISO_DEPTH)
        return;
    ++iso_depth;
    iso_dir_lba[iso_depth] = iso[i].lba;
    iso_dir_size[iso_depth] = iso[i].size;
    n = jo_strlen(iso_path);
    if (n + jo_strlen(iso[i].name) + 2 < (int)sizeof(iso_path))
    {
        copy_str(iso_path + n, iso[i].name, sizeof(iso_path) - n);
        n = jo_strlen(iso_path);
        iso_path[n] = '/';
        iso_path[n + 1] = 0;
    }
    iso_list(iso_dir_lba[iso_depth], iso_dir_size[iso_depth]);
}

static int iso_up(void)                             /* 0: was at the top: back to the tracks */
{
    int n;

    if (iso_depth == 0)
    {
        iso_files = 0;
        return 0;
    }
    --iso_depth;
    n = jo_strlen(iso_path) - 1;                    /* drop the last "name/" */
    while (n > 0 && iso_path[n - 1] != '/')
        --n;
    iso_path[n > 0 ? n : 1] = 0;
    iso_list(iso_dir_lba[iso_depth], iso_dir_size[iso_depth]);
    return 1;
}

static void mmss(char *buf, int frames)             /* 75 frames a second */
{
    int s = frames / 75;

    jo_sprintf(buf, "%02d:%02d", s / 60, s % 60);
}

static void draw_cd(void)
{
    window *p = &win[W_CD];
    int i, c = p->c + 1, r = p->r;
    char t1[8], t2[8];
    const char *st;

    put(W_CD, p->c + 2, r, p->title, title_color(W_CD));
    put(W_CD, c, r + 1, cd_name[0] ? cut(cd_name, p->cw - 2) : "NO DISC MOUNTED (GAMES: MOUNT)", T_BLUE);
    st = cd_st == CD_PLAY ? "PLAYING" : cd_st == CD_PAUSE ? "PAUSED" : cd_st == CD_STANDBY ? "STOPPED" :
         cd_st == CD_OPEN ? "TRAY OPEN" : cd_st == CD_NODISC ? "NO DISC" : cd_st == CD_SEEK ? "SEEKING" :
         cd_st < 0 ? "NO ANSWER" : "BUSY";
    if (cd_st == CD_PLAY || cd_st == CD_PAUSE)
    {
        int t = cd_track >= cd_first && cd_track <= cd_last ? cd_track : cd_sel + 1;

        mmss(t1, cd_fad - cd_track_fad(t) > 0 ? cd_fad - cd_track_fad(t) : 0);
        putf(W_CD, c, r + 2, T_BLACK, "%s  TRACK %02d  %s", st, t, t1);
    }
    else
        putf(W_CD, c, r + 2, T_BLACK, "%s", st);
    if (iso_files)
        gad_button(W_CD, c + 24, r + 2, "TRACKS", HIT_CDBTN + 7, 0);
    else if (cd_have_toc && CD_IS_DATA(cd_toc_buf[cd_first - 1]))
        gad_button(W_CD, c + 25, r + 2, "FILES", HIT_CDBTN + 7, 0);
    if (iso_files)
    {
        put(W_CD, c, r + 3, cut(iso_path, 23), T_BLUE);
        gad_scroll(W_CD, p->c + p->cw - 2, r + 4, CD_ROWS, &iso_top, niso, CD_ROWS);
        for (i = 0; i < CD_ROWS; i++)
        {
            int e = iso_top + i;

            if (e >= niso)
                break;
            if (iso[e].dir)
                putf(W_CD, c, r + 4 + i, e == iso_sel ? T_BLUE : T_BLACK, "%s %-20s  <DIR>", e == iso_sel ? ">" : " ", cut(iso[e].name, 20));
            else
                putf(W_CD, c, r + 4 + i, e == iso_sel ? T_BLUE : T_BLACK, "%s %-20s %9u", e == iso_sel ? ">" : " ", cut(iso[e].name, 20), iso[e].size);
        }
    }
    else if (cd_have_toc)
    {
        gad_scroll(W_CD, p->c + p->cw - 2, r + 4, CD_ROWS, &cd_top, cd_last - cd_first + 1, CD_ROWS);
        for (i = 0; i < CD_ROWS; i++)
        {
            int t = cd_first + cd_top + i;

            if (t > cd_last)
                break;
            mmss(t2, cd_track_fad(t + 1) - cd_track_fad(t));
            putf(W_CD, c, r + 4 + i, t - 1 == cd_sel ? T_BLUE : T_BLACK, "%s %02d  %s  %s",
                 t - 1 == cd_sel ? ">" : " ", t, CD_IS_DATA(cd_toc_buf[t - 1]) ? "DATA " : "AUDIO", t2);
        }
    }
    else
        put(W_CD, c, r + 4, "NO TRACK LIST", T_BLACK);
    gad_button(W_CD, c, r + p->ch - 6, "PLAY", HIT_CDBTN, cd_st == CD_PLAY);
    gad_button(W_CD, c + 7, r + p->ch - 6, "PAUSE", HIT_CDBTN + 1, cd_st == CD_PAUSE);
    gad_button(W_CD, c + 15, r + p->ch - 6, "STOP", HIT_CDBTN + 2, 0);
    gad_button(W_CD, c + 22, r + p->ch - 6, "<<", HIT_CDBTN + 3, 0);
    gad_button(W_CD, c + 27, r + p->ch - 6, ">>", HIT_CDBTN + 4, 0);
    gad_button(W_CD, c, r + p->ch - 4, "SAROO DRIVE", HIT_CDBTN + 5, !cd_real);
    gad_button(W_CD, c + 14, r + p->ch - 4, "CONSOLE DRIVE", HIT_CDBTN + 6, cd_real);
    if (cd_real)
        put(W_CD, c, r + p->ch - 2, "HARD DISK OFF WHILE CONSOLE DRIVE", T_BLACK);
}

static void draw_set(void)
{
    window *p = &win[W_SET];
    int c = p->c + 1, r = p->r;

    put(W_SET, p->c + 2, r, p->title, title_color(W_SET));
    gad_button(W_SET, c, r + 2, "DESKTOP", HIT_SET + 20, set_tab == 0);      /* the tabs: the one shown is pressed in */
    gad_button(W_SET, c + 9, r + 2, "DISPLAY", HIT_SET + 21, set_tab == 1);
    gad_button(W_SET, c + 18, r + 2, "SYSTEM", HIT_SET + 22, set_tab == 2);
    gad_button(W_SET, c + 26, r + 2, "DEBUG", HIT_SET + 23, set_tab == 3);
    if (set_tab == 0)
    {
        put(W_SET, c, r + 5, "COLOUR", T_BLACK);
        gad_cycle(W_SET, c + 15, r + 5, 16, col_names[set_colour], HIT_SET);
        put(W_SET, c, r + 7, "BACKDROP", T_BLACK);
        if (set_backdrop[0])
        {
            const char *b = set_backdrop, *s;

            for (s = b; *s; s++)                    /* the file name, without its folders */
                if (*s == '/')
                    b = s + 1;
            put(W_SET, c + 10, r + 7, cut(b, 15), T_BLACK);
            gad_button(W_SET, c + 26, r + 7, "OFF", HIT_SET + 10, 0);
        }
        else
            put(W_SET, c + 10, r + 7, "NONE", T_BLACK);
        put(W_SET, c, r + 9, "BACKDROP STYLE", T_BLACK);
        gad_cycle(W_SET, c + 15, r + 9, 16, style_names[set_style], HIT_SET + 6);
        put(W_SET, c, r + 11, "SET IT FROM THE PICTURE VIEWER", T_BLACK);
    }
    else if (set_tab == 1)
    {
        put(W_SET, c, r + 5, "SCREEN", T_BLACK);
        gad_cycle(W_SET, c + 15, r + 5, 16, screen_names[set_screen], HIT_SET + 4);
        if (set_screen != cur_screen)
            put(W_SET, c, r + 7, "SAVE SWITCHES THE SCREEN", T_BLACK);
        put(W_SET, c, r + 9, "TV EDGE", T_BLACK);
        gad_cycle(W_SET, c + 15, r + 9, 16, set_edge ? "SAFE" : "FULL", HIT_SET + 12);
        put(W_SET, c, r + 11, set_edge ? "SAFE: A ROW IN FROM EACH EDGE" : "FULL: THE WHOLE PICTURE", T_BLACK);
    }
    else if (set_tab == 3)
    {
        gad_check(W_SET, c, r + 5, "GAME DEBUGGER", set_debug, HIT_SET + 16);
        gad_check(W_SET, c, r + 7, "STOP AT THE GAME'S START", set_dbgstart, HIT_SET + 18);
        if (level < 5)
            put(W_SET, c, r + 9, "NEEDS SAROO API LEVEL 5", T_BLACK);
        else if (set_debug)
        {
            put(W_SET, c, r + 9, "IN A GAME: RESET BUTTON STOPS IT", T_BLACK);
            put(W_SET, c, r + 10, "A RUN, B STEP, START QUIT", T_BLACK);
            put(W_SET, c, r + 11, "BLACK SCREEN: PRESS Z", T_BLACK);
        }
        else
            put(W_SET, c, r + 9, "OFF: GAMES START AS ALWAYS", T_BLACK);
    }
    else
    {
        put(W_SET, c, r + 5, "POINTER SPEED", T_BLACK);
        gad_slider(W_SET, c + 15, r + 5, 10, &set_ptr, 2);
        put(W_SET, c + 26, r + 5, ptr_names[set_ptr], T_BLACK);
        gad_check(W_SET, c, r + 7, "FAST GAME START", set_fast, HIT_SET + 8);
        put(W_SET, c, r + 9, set_fast ? "NO RESET: TRY IT PER GAME" : "OFF: THE CONSOLE RESETS (SAFE)", T_BLACK);
        if (set_fast && level < 4)
            put(W_SET, c, r + 10, "FAST NEEDS SAROO API LEVEL 4", T_BLACK);
        gad_check(W_SET, c, r + 11, "INTERFACE SOUNDS", set_sounds, HIT_SET + 14);
        gad_check(W_SET, c, r + 13, "PC REMOTE (USB)", set_remote, HIT_SET + 24);
    }
    gad_button(W_SET, c, r + p->ch - 2, "SAVE", HIT_SET + 11, 0);
}

/* ---- file manager ---- */

static int is_text(const char *n)
{
    const char *d = n;
    char e[4] = { 0, 0, 0, 0 };
    int k;

    while (*n)
        if (*n++ == '.')
            d = n;
    if (d == n)
        return 0;
    for (k = 0; k < 3 && d[k]; k++)
        e[k] = (char)(d[k] >= 'a' && d[k] <= 'z' ? d[k] - 32 : d[k]);
    return (e[0] == 'T' && e[1] == 'X' && e[2] == 'T') || (e[0] == 'C' && e[1] == 'F' && e[2] == 'G') ||
           (e[0] == 'L' && e[1] == 'O' && e[2] == 'G') || (e[0] == 'I' && e[1] == 'N' && e[2] == 'I');
}

static void text_close(void)                        /* the viewer's cart RAM back to the pool */
{
    cmem_free(text_buf);
    cmem_free(text_line);
    text_buf = 0;
    text_line = 0;
    text_len = text_nlines = text_top = 0;
}

/* split the text into screen lines of w characters: counted, then the line table made */
static int text_layout(int w)
{
    int i, col, n = 0, pass;

    for (pass = 0; pass < 2; pass++)
    {
        n = 0;
        col = 0;
        if (pass)
            text_line[n] = 0;
        ++n;
        for (i = 0; i < text_len; i++)
            if (text_buf[i] == '\n' || ++col >= w)
            {
                if (pass)
                    text_line[n] = (unsigned int)(i + 1);
                ++n;
                col = 0;
            }
        if (!pass && (text_line = (unsigned int *)cmem_alloc((unsigned int)n * 4u)) == 0)
            return 0;
    }
    text_nlines = n;
    return 1;
}

static void open_text(const char *name)
{
    FIL  f;
    UINT n = 0;
    unsigned int size;
    int  i;

    text_close();
    if (f_open(&f, name, FA_READ) != FR_OK)
    {
        set_status("CAN'T OPEN THE FILE");
        return;
    }
    size = (unsigned int)f_size(&f);
    text_buf = (char *)cmem_alloc(size + 1);        /* the whole file */
    if (!text_buf)
    {
        f_close(&f);
        set_status("NOT ENOUGH FREE MEMORY");
        return;
    }
    f_read(&f, text_buf, size, &n);
    f_close(&f);
    text_buf[n] = 0;
    text_len = (int)n;
    for (i = 0; i < text_len; i++)                  /* tabs and CRs as spaces, other control codes as dots */
        if (text_buf[i] == '\t' || text_buf[i] == '\r')
            text_buf[i] = ' ';
        else if ((unsigned char)text_buf[i] < 32 && text_buf[i] != '\n')
            text_buf[i] = '.';
    if (!text_layout(win[W_TEXT].cw - 3))           /* a column for the scroll bar */
    {
        text_close();
        set_status("NOT ENOUGH FREE MEMORY");
        return;
    }
    copy_str(text_title, name, sizeof(text_title));
    full_path(text_file, sizeof(text_file), name);
    win[W_TEXT].title = text_title;
    text_top = 0;
    set_status("");
    raise_win(W_TEXT);
}

static int has_ext(const char *n, const char *ext)  /* the whole extension, ext in capitals */
{
    const char *d = 0;
    int k;

    for (; *n; ++n)
        if (*n == '.')
            d = n + 1;
    if (!d)
        return 0;
    for (k = 0; ext[k]; k++)
        if ((d[k] >= 'a' && d[k] <= 'z' ? d[k] - 32 : d[k]) != ext[k])
            return 0;
    return d[k] == 0;
}

static void open_midi(const char *name)
{
    int r;

    wav_close();
    mod_close();
    r = midi_open(name);
    if (r != 0)
    {
        set_status(r == -2 ? "SMPTE MIDI TIMING NOT SUPPORTED" : r == -4 ? "NOT ENOUGH FREE MEMORY" : "NOT A MIDI FILE");
        return;
    }
    copy_str(play_title, name, sizeof(play_title));
    win[W_PLAY].title = play_title;
    full_path(play_file, sizeof(play_file), name);
    raise_win(W_PLAY);
    if (play_auto)
        midi_play();
}

static void open_wav(const char *name)
{
    int r;

    midi_close();
    mod_close();
    r = wav_open(name);

    if (r != 0)
    {
        set_status(r == -3 ? "NOT A PCM WAV (8/16 BIT)" : "CAN'T OPEN THE FILE");
        return;
    }
    copy_str(play_title, name, sizeof(play_title));
    win[W_PLAY].title = play_title;
    full_path(play_file, sizeof(play_file), name);
    raise_win(W_PLAY);
    if (play_auto)
        wav_play();
}

static void open_mod(const char *name)
{
    int r;

    wav_close();
    midi_close();
    set_status("LOADING THE SAMPLES...");
    r = mod_open(name);
    if (r != 0)
    {
        set_status(r == -2 ? "NOT A MOD OR S3M FILE" : r == -3 ? "NOT ENOUGH FREE MEMORY" :
                   r == -4 ? "NO SAMPLES FIT IN SOUND RAM" : "CAN'T OPEN THE FILE");
        return;
    }
    set_status("");
    copy_str(play_title, name, sizeof(play_title));
    win[W_PLAY].title = play_title;
    full_path(play_file, sizeof(play_file), name);
    raise_win(W_PLAY);
    if (play_auto)
        mod_play();
}

static void open_pic(const char *name)
{
    int r;

    set_status("LOADING THE PICTURE...");
    r = pic_load(name, pic_px, PIC_W, PIC_H, &pic_w, &pic_h, pic_info);
    if (r != 0)
    {
        pic_w = 0;
        set_status(r == -2 ? "UNSUPPORTED PICTURE KIND" : r == -4 ? "NOT ENOUGH FREE MEMORY" : "CAN'T READ THE PICTURE");
        return;
    }
    full_path(pic_file, sizeof(pic_file), name);    /* the full path, for [BACKDROP] */
    copy_str(pic_title, name, sizeof(pic_title));
    win[W_PIC].title = pic_title;
    set_status("");
    raise_win(W_PIC);
    dirty = 1;
}

static void file_open(void)
{
    if (nfiles == 0)
        return;
    if (files[fcur].dir)
    {
        if (f_chdir(files[fcur].name) == FR_OK)
            read_dir();
    }
    else if (is_text(files[fcur].name))
        open_text(files[fcur].name);
    else if (has_ext(files[fcur].name, "WAV"))
        open_wav(files[fcur].name);
    else if (has_ext(files[fcur].name, "MID") || has_ext(files[fcur].name, "MIDI") || has_ext(files[fcur].name, "SMF"))
        open_midi(files[fcur].name);
    else if (has_ext(files[fcur].name, "MOD") || has_ext(files[fcur].name, "S3M"))
        open_mod(files[fcur].name);
    else if (has_ext(files[fcur].name, "BMP") || has_ext(files[fcur].name, "TGA"))
        open_pic(files[fcur].name);
    else
        set_status("NO VIEWER FOR THIS FILE YET");
}

/* the free space shown in the Hard Disk window's title, read again */
static void refresh_free(void)
{
    DWORD  nclst;
    FATFS *pfs;

    if (mounted && !cd_real && f_getfree("", &nclst, &pfs) == FR_OK)
        free_mb = (unsigned int)(nclst * pfs->csize / 2048u);
}

static void file_delete(void)
{
    if (nfiles == 0)
        return;
    if (path[0] == '/' && path[1] == 0 && same_str(files[fcur].name, "KERNEL.BIN"))
    {
        set_status("KERNEL.BIN IS PROTECTED");
        return;
    }
    del_target = fcur;                              /* asked first: a requester */
    req_open(REQ_DELETE, "DELETE", files[fcur].dir ? "DELETE THIS FOLDER?" : "DELETE THIS FILE?",
             cut(files[fcur].name, 32), "IT CAN'T BE UNDONE.", "DELETE", "CANCEL");
}

static void file_delete_now(void)
{
    if (del_target < 0 || del_target >= nfiles)
        return;
    if (f_unlink(files[del_target].name) == FR_OK)
    {
        char full[128];

        full_path(full, sizeof(full), files[del_target].name);
        if (full[0] && same_str(full, clip_path))   /* nothing left to paste */
            clip_path[0] = 0;
        set_status("DELETED");
    }
    else
        set_status(files[del_target].dir ? "FOLDER NOT EMPTY" : "NOT DELETED");
    del_target = -1;
    read_dir();
    refresh_free();
}

static void file_new_dir(void)
{
    char name[16];
    int  i;

    for (i = 0; i < 100; i++)
    {
        if (i)
            jo_sprintf(name, "NEWDIR%d", i);
        else
            jo_sprintf(name, "NEWDIR");
        if (f_mkdir(name) == FR_OK)
        {
            set_status("FOLDER MADE");
            read_dir();
            refresh_free();
            return;
        }
    }
    set_status("NO FOLDER MADE");
}

/* COPY, CUT, PASTE (1.12). COPY or CUT remembers the item's full path; PASTE
   in the folder shown puts it there. CUT + PASTE moves it (a rename: nothing
   is copied, a folder can move too, not into itself). COPY + PASTE copies a
   file, a 32 KB piece each frame with the progress in the status line (B or C
   stops it and deletes the part copied); in a folder that has a file of that
   name already the copy is called NAME_2.EXT (_3 ...): nothing is overwritten. */
#define CP_PIECE    32768u
static FIL           cp_src, cp_dst;
static unsigned char *cp_buf;
static unsigned int  cp_size, cp_done;
static char          cp_name[NAME_LEN];

static void select_file(const char *name)           /* the cursor on name, scrolled into view */
{
    int i;

    for (i = 0; i < nfiles && !same_str(files[i].name, name); i++)
        ;
    if (i == nfiles)
        return;
    fcur = i;
    if (fcur < ftop || fcur >= ftop + DISK_ROWS)
        ftop = fcur - DISK_ROWS / 2 < 0 ? 0 : fcur - DISK_ROWS / 2;
}

static void file_clip(int cut_it)
{
    if (nfiles == 0 || cp_on)
        return;
    if (files[fcur].dir && !cut_it)
    {
        set_status("FOLDERS CAN ONLY BE CUT AND MOVED");
        return;
    }
    if (cut_it && path[0] == '/' && path[1] == 0 && same_str(files[fcur].name, "KERNEL.BIN"))
    {
        set_status("KERNEL.BIN IS PROTECTED");
        return;
    }
    full_path(clip_path, sizeof(clip_path), files[fcur].name);
    if (!clip_path[0])
    {
        set_status("THE PATH IS TOO LONG");
        return;
    }
    copy_str(clip_name, files[fcur].name, sizeof(clip_name));
    clip_cut = cut_it;
    clip_dir = files[fcur].dir;
    set_status(cut_it ? "CUT: OPEN A FOLDER, THEN PASTE" : "COPY: OPEN A FOLDER, THEN PASTE");
}

/* name, or NAME_k.EXT for k = 2..99: the first not in this folder; 0 if none */
static int free_name(char *d, const char *name)
{
    FILINFO fi;
    int k, dot, n = jo_strlen(name);

    for (dot = n; dot > 0 && name[dot] != '.'; dot--)
        ;
    if (dot == 0)
        dot = n;
    for (k = 1; k < 100; k++)
    {
        if (k == 1)
            copy_str(d, name, NAME_LEN);
        else
        {
            char sfx[4];
            int  b = dot, s;

            jo_sprintf(sfx, "_%d", k);
            s = jo_strlen(sfx);
            if (b + s + (n - dot) >= NAME_LEN)
                b = NAME_LEN - 1 - s - (n - dot);
            if (b < 1)
                return 0;
            copy_str(d, name, b + 1);
            copy_str(d + b, sfx, NAME_LEN - b);
            copy_str(d + b + s, name + dot, NAME_LEN - b - s);
        }
        if (f_stat(d, &fi) == FR_NO_FILE)
            return 1;
    }
    return 0;
}

static void copy_end(const char *msg, int keep)
{
    f_close(&cp_src);
    if (f_close(&cp_dst) != FR_OK)
        keep = 0, msg = "COPY FAILED";
    if (!keep)
        f_unlink(cp_name);                          /* no half copies */
    cmem_free(cp_buf);
    cp_buf = 0;
    cp_on = 0;
    set_status(msg);
    read_dir();
    if (keep)
        select_file(cp_name);
    refresh_free();
}

static void file_paste(void)
{
    char    here[128];
    FILINFO fi;
    DWORD   nclst;
    FATFS   *pfs;

    if (cp_on || !mounted || cd_real)
        return;
    if (!clip_path[0])
    {
        set_status("NOTHING TO PASTE: COPY OR CUT FIRST");
        return;
    }
    if (f_stat(clip_path, &fi) != FR_OK)
    {
        clip_path[0] = 0;
        set_status("IT ISN'T THERE ANY MORE");
        return;
    }
    full_path(here, sizeof(here), clip_name);
    if (clip_cut)
    {
        int k = jo_strlen(clip_path);

        if (same_str(here, clip_path))
        {
            set_status("IT IS IN THIS FOLDER ALREADY");
            return;
        }
        if (clip_dir && f_getcwd(here, sizeof(here)) == FR_OK)   /* not into itself */
        {
            int i;

            for (i = 0; i < k && here[i] == clip_path[i]; i++)
                ;
            if (i == k && (here[k] == 0 || here[k] == '/'))
            {
                set_status("A FOLDER CAN'T GO INTO ITSELF");
                return;
            }
        }
        if (f_stat(clip_name, &fi) != FR_NO_FILE)
        {
            set_status("THIS FOLDER HAS ONE OF THAT NAME");
            return;
        }
        if (f_rename(clip_path, clip_name) != FR_OK)
        {
            set_status("NOT MOVED");
            return;
        }
        if (same_str(set_backdrop, clip_path))     /* the backdrop moved with it */
        {
            full_path(set_backdrop, sizeof(set_backdrop), clip_name);
            save_settings();
        }
        clip_path[0] = 0;
        set_status("MOVED");
        read_dir();
        select_file(clip_name);
        return;
    }
    if (!free_name(cp_name, clip_name))
    {
        set_status("NO FREE NAME FOR THE COPY");
        return;
    }
    if (f_open(&cp_src, clip_path, FA_READ) != FR_OK)
    {
        set_status("CAN'T READ IT");
        return;
    }
    cp_size = (unsigned int)f_size(&cp_src);
    if (f_getfree("", &nclst, &pfs) != FR_OK ||
        (unsigned long long)cp_size + 65536u > (unsigned long long)nclst * pfs->csize * 512u)
    {
        f_close(&cp_src);
        set_status("NOT ENOUGH SPACE ON THE DISK");
        return;
    }
    if ((cp_buf = (unsigned char *)cmem_alloc(CP_PIECE)) == 0)
    {
        f_close(&cp_src);
        set_status("NOT ENOUGH FREE MEMORY");
        return;
    }
    if (f_open(&cp_dst, cp_name, FA_WRITE | FA_CREATE_NEW) != FR_OK)
    {
        f_close(&cp_src);
        cmem_free(cp_buf);
        cp_buf = 0;
        set_status("CAN'T MAKE THE COPY");
        return;
    }
    cp_done = 0;
    cp_on = 1;
    set_status("COPYING   0%  (B: STOP)");
}

/* a copy running: one piece per frame; 1 while it runs (nothing else then) */
static int copy_step(void)
{
    UINT n = 0, w = 0;
    char s[44];

    if (!cp_on)
        return 0;
    if (key_hit(JO_KEY_B) || key_hit(JO_KEY_C))
    {
        copy_end("COPY STOPPED", 0);
        return 1;
    }
    if (f_read(&cp_src, cp_buf, CP_PIECE, &n) != FR_OK ||
        (n && (f_write(&cp_dst, cp_buf, n, &w) != FR_OK || w != n)))
    {
        copy_end("COPY FAILED", 0);
        return 1;
    }
    cp_done += n;
    if (n < CP_PIECE || cp_done >= cp_size)
    {
        if (cp_done != cp_size)
            copy_end("COPY FAILED", 0);
        else
        {
            jo_sprintf(s, "COPIED AS %s", cut(cp_name, 32));
            copy_end(same_str(cp_name, clip_name) ? "COPIED" : s, 1);
        }
        return 1;
    }
    jo_sprintf(s, "COPYING %3u%%  (B: STOP)", cp_done / (cp_size / 100u + 1u));
    set_status(s);
    return 1;
}

static void draw_text(void)
{
    window *p = &win[W_TEXT];
    int i, c = p->c + 1, r = p->r, rows = p->ch - 4, len = text_len;

    put(W_TEXT, p->c + 2, r, cut(p->title, p->cw - 4), title_color(W_TEXT));
    for (i = 0; i < rows && text_top + i < text_nlines; i++)
    {
        int s = (int)text_line[text_top + i], e = (text_top + i + 1 < text_nlines) ? (int)text_line[text_top + i + 1] : len;
        char line[48];
        int k = 0;

        while (s < e && k < p->cw - 3 && text_buf[s] != '\n')
            line[k++] = text_buf[s++];
        line[k] = 0;
        put(W_TEXT, c, r + 2 + i, line, T_BLACK);
    }
    gad_scroll(W_TEXT, p->c + p->cw - 2, r + 2, rows, &text_top, text_nlines, rows);
    putf(W_TEXT, c, r + p->ch - 2, T_BLACK, "LINE %d/%d", text_top + 1, text_nlines);
}

static void draw_play(void)
{
    window *p = &win[W_PLAY];
    int c = p->c + 1, r = p->r;
    unsigned int pos, len;

    put(W_PLAY, p->c + 2, r, cut(p->title, p->cw - 4), title_color(W_PLAY));
    if (mod_is_open())
    {
        pos = mod_position_s();
        put(W_PLAY, c, r + 2, mod_info(), T_BLACK);
        put(W_PLAY, c, r + 3, cut(mod_title(), p->cw - 2), T_BLACK);
        putf(W_PLAY, c, r + 4, T_BLACK, "%s  %02u:%02u", mod_is_playing() ? "PLAYING" : "STOPPED", pos / 60, pos % 60);
        putf(W_PLAY, c, r + 5, T_BLACK, "ORDER %02d/%02d  ROW %02d", mod_order() + 1, mod_orders(), mod_row());
    }
    else if (midi_is_open())
    {
        pos = midi_position_s();
        put(W_PLAY, c, r + 2, midi_info(), T_BLACK);
        putf(W_PLAY, c, r + 4, T_BLACK, "%s  %02u:%02u", midi_is_playing() ? "PLAYING" : "STOPPED", pos / 60, pos % 60);
    }
    else
    {
        pos = wav_position_s();
        len = wav_length_s();
        put(W_PLAY, c, r + 2, wav_info(), T_BLACK);
        putf(W_PLAY, c, r + 4, T_BLACK, "%s  %02u:%02u / %02u:%02u", wav_is_playing() ? "PLAYING" : "STOPPED",
             pos / 60, pos % 60, len / 60, len % 60);
    }
    {
        int playing = mod_is_open() ? mod_is_playing() : midi_is_open() ? midi_is_playing() : wav_is_playing();

        gad_button(W_PLAY, c, r + 7, "PLAY", HIT_PBTN, playing);
        gad_button(W_PLAY, c + 7, r + 7, "PAUSE", HIT_PBTN + 1, 0);
        gad_button(W_PLAY, c + 15, r + 7, "STOP", HIT_PBTN + 2, 0);
    }
}

static void draw_pic(void)
{
    window *p = &win[W_PIC];

    put(W_PIC, p->c + 2, p->r, cut(p->title, p->cw - 4), title_color(W_PIC));
    put(W_PIC, p->c + 1, p->r + p->ch - 2, pic_info, T_BLACK);
    if (pic_w > 0 && pic_file[0])
        gad_button(W_PIC, p->c + p->cw - 12, p->r + p->ch - 2, "BACKDROP", HIT_BACKDROP, 0);
}

static void draw(void)
{
    int i, same;

    if (dirty)
        build_cover();
    ngads = 0;                                      /* the windows declare their gadgets again */
    rm_ndb = 0;                                     /* (the sprite list, for the PC remote) */
    text_begin();
    draw_desktop();
    for (i = 0; i < nopen; i++)
        if (order[i] == W_DISK)
            draw_disk();
        else if (order[i] == W_GAMES)
            draw_games();
        else if (order[i] == W_SET)
            draw_set();
        else if (order[i] == W_TEXT)
            draw_text();
        else if (order[i] == W_PLAY)
            draw_play();
        else if (order[i] == W_PIC)
            draw_pic();
        else if (order[i] == W_REQ)
            draw_req();
        else if (order[i] == W_MENU)
            draw_menu();
        else
            draw_cd();
    same = ngads == ngads_drawn;
    for (i = 0; same && i < ngads; i++)
        same = gad_same(&gads[i], &gads_drawn[i]);
    if (dirty || !same)                             /* the window layer: frames, then each window's gadgets */
    {
        for (i = 0; i < ngads; i++)
            gads_drawn[i] = gads[i];
        ngads_drawn = ngads;
        draw_frames();
        dirty = 0;
    }
    text_end();
    jo_sprite_draw3D(ptr_id, CX(ptr_x, 16), CY(ptr_y, 16), 400);   /* last: on top */
    rm_draw_add(ptr_id, ptr_x, ptr_y, 400);
    for (i = 0; i < rm_ndb * 7; i++)
        rm_dl[i] = rm_db[i];
    rm_ndl = rm_ndb;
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
    if (w == W_TEXT)
        text_close();
    if (w == W_GAMES)
        save_state(0);
    if (w == W_CD)
        cd_back_to_saroo();
    if (w == W_PLAY)
    {
        wav_close();
        midi_close();
        mod_close();
    }
    drop_win(w);
}

static void open_icon(int i)
{
    if ((i == I_DISK || i == I_GAMES) && cd_real)
    {
        cd_back_to_saroo();
        set_status("BACK ON THE SAROO DRIVE");
    }
    if (i == I_SET)
    {
        raise_win(W_SET);
        return;
    }
    if (i == I_CD)
    {
        if (!win[W_CD].open)
            cd_use(cd_real);
        raise_win(W_CD);
        return;
    }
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
        req_open(REQ_SAROO, "SAROO MENU", "LEAVE THE OS FOR", "THE SAROO MENU?", 0, "LEAVE", "CANCEL");
}

static void to_saroo(void)
{
    save_state(0);
    dbg_clear();                                    /* games from the SAROO menu run without the debugger */
    saroo_logf("Saturn OS %s: to the SAROO menu\n", VERSION);
    snd_off();                                      /* the 68000 off, as at power-on */
    if (cart_mb > 16)
        saroo_romctl(0);                            /* the upper 16 MB off again, as at power-on */
    saroo_reboot_to_menu();
    if (cart_mb > 16)
        saroo_romctl(1);
    set_status("NEEDS THE AUTO-BOOT FIRMWARE");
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
    else if (w == W_TEXT)
    {
        int rows = win[W_TEXT].ch - 4;

        text_top += dir * rows;
        if (text_top > text_nlines - rows)
            text_top = text_nlines > rows ? text_nlines - rows : 0;
        if (text_top < 0)
            text_top = 0;
    }
    else if (w == W_CD && iso_files)
    {
        iso_top += dir * CD_ROWS;
        if (iso_top > niso - CD_ROWS)
            iso_top = niso > CD_ROWS ? niso - CD_ROWS : 0;
        if (iso_top < 0)
            iso_top = 0;
        iso_sel = iso_top;
    }
    else if (w == W_CD)
    {
        int n = cd_have_toc ? cd_last - cd_first + 1 : 0;

        cd_top += dir * CD_ROWS;
        if (cd_top > n - CD_ROWS)
            cd_top = n > CD_ROWS ? n - CD_ROWS : 0;
        if (cd_top < 0)
            cd_top = 0;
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

    if (w == W_CD && iso_files)
    {
        iso_up();
        return;
    }
    if (w == W_DISK && path[0] && !(path[0] == '/' && path[1] == 0) && f_chdir("..") == FR_OK)
        read_dir();
    else if (w >= 0)
        close_win(w);
}

static void about(void)
{
    char l1[40], l2[40], l3[40];

    jo_sprintf(l1, "DISK %s, %u MB FREE", mounted ? label : "MISSING", free_mb);
    jo_sprintf(l2, "BOOT %d, SAROO API LEVEL %d", boots, level);
    jo_sprintf(l3, "SCREEN %s, CART RAM %d MB", screen_names[cur_screen], cart_mb);
    req_open(REQ_ABOUT, "SATURN OS " VERSION, l1, l2, l3, "OK", 0);
}

static void restart_os(void);

/* a requester's button: ok = the first */
static void req_answer(int ok)
{
    int kind = req_kind;

    req_close();
    if (!ok)
    {
        if (kind == REQ_SCREEN)                     /* stay in this mode: the rest stays saved */
        {
            set_screen = cur_screen;
            set_status(save_settings() == 0 ? "SETTINGS SAVED" : "SETTINGS NOT SAVED");
        }
        return;
    }
    if (kind == REQ_DELETE)
        file_delete_now();
    else if (kind == REQ_SAROO)
        to_saroo();
    else if (kind == REQ_SCREEN)
        restart_os();
}

static void menu_action(int m, int i)
{
    if (m == 3)                                     /* DEBUG */
    {
        if (i == 0 || i == 1)
        {
            if (i == 0)
                set_debug ^= 1;
            else
                set_dbgstart ^= 1;
            if (level < 5)
                set_status("THE DEBUGGER NEEDS SAROO API LEVEL 5");
            else
                set_status(save_settings() == 0 ? (i == 0 ? (set_debug ? "DEBUGGER ON: BOOT A GAME" : "DEBUGGER OFF")
                                                          : (set_dbgstart ? "GAMES STOP AT THEIR START" : "GAMES RUN FROM THEIR START"))
                                                : "SETTINGS NOT SAVED");
        }
        else if (i == 2)
        {
            set_tab = 3;
            open_icon(I_SET);
        }
        else if (i == 4)
            load_state_req();
        else if (mounted && f_stat("/DEBUG.LOG", 0) == FR_OK)
            open_text("/DEBUG.LOG");
        else
            set_status("NO STOP SAVED YET");
        return;
    }
    if (m == 0)
    {
        if (i == 0)
            about();
        else
            open_icon(I_SAROO);
    }
    else if (m == 1)
    {
        if (i < 4)                                  /* the icons' windows, in the same order */
            open_icon(i);
        else
            while (nopen > 0)
                close_win(order[nopen - 1]);
    }
    else
    {
        int was_open = win[W_DISK].open;

        if (!was_open)
            open_icon(I_DISK);
        else
            raise_win(W_DISK);
        if (!win[W_DISK].open || (!was_open && i != 2 && i != 6))  /* just opened: nothing chosen in it yet */
            return;
        if (i == 0)
            file_open();
        else if (i == 1)
            file_delete();
        else if (i == 2)
            file_new_dir();
        else if (i == 4 || i == 5)
            file_clip(i == 5);
        else if (i == 6)
            file_paste();
        else if (path[0] && !(path[0] == '/' && path[1] == 0) && f_chdir("..") == FR_OK)
            read_dir();
    }
}

/* the desktop across a game: DESKTOP.CFG, written as a game boots, read and
   deleted at the next start (the reset that leaves the game). The windows open
   back to front (WINS=id column row ...), the icon selected, the Hard Disk
   folder and its cursor, the Games drawer, the CD window's track, the Settings
   tab, the text viewer's file and line, the picture, the player's file (it
   comes back stopped). */
#define DESKTOP_CFG "/DESKTOP.CFG"
static void fit_windows(void);

static void save_desktop(void)
{
    static char buf[1024];
    FIL  f;
    UINT n;
    int  i;

    if (!mounted || cd_real)
        return;
    jo_sprintf(buf, "WINS=");
    for (i = 0; i < nopen; i++)
        if (order[i] < W_REQ)                       /* not a requester or a menu */
            jo_sprintf(buf + jo_strlen(buf), "%d %d %d ", order[i], win[order[i]].c, win[order[i]].r);
    jo_sprintf(buf + jo_strlen(buf), "\r\nSEL=%d\r\nPATH=%s\r\nFCUR=%d\r\nFTOP=%d\r\nCAT=%d\r\nGAME=%d\r\n",
               desk_sel, path, fcur, ftop, category, gcur);
    jo_sprintf(buf + jo_strlen(buf), "CDSEL=%d\r\nCDTOP=%d\r\nCDNAME=%s\r\nTAB=%d\r\n", cd_sel, cd_top, cd_name, set_tab);
    jo_sprintf(buf + jo_strlen(buf), "TEXT=%s\r\nTEXTTOP=%d\r\nPIC=%s\r\nPLAY=%s\r\n",
               win[W_TEXT].open ? text_file : "", text_top, win[W_PIC].open ? pic_file : "", win[W_PLAY].open ? play_file : "");
    if (f_open(&f, DESKTOP_CFG, FA_WRITE | FA_CREATE_ALWAYS) == FR_OK)
    {
        f_write(&f, buf, jo_strlen(buf), &n);
        f_close(&f);
    }
}

/* a file opened from its own folder (the viewers keep the name as their title), then back in the Hard Disk folder */
static void reopen_file(const char *full, const char *home, int w)
{
    char dir[96];
    const char *name;
    int  i, cut = -1;

    for (i = 0; full[i]; i++)
        if (full[i] == '/')
            cut = i;
    if (cut < 0 || !full[cut + 1])
        return;
    copy_str(dir, full, cut ? cut + 1 : 2);         /* "/" for the root */
    name = full + cut + 1;
    if (f_chdir(dir) != FR_OK)
        return;
    if (w == W_TEXT)
        open_text(name);
    else if (w == W_PIC)
        open_pic(name);
    else if (has_ext(name, "WAV"))
        open_wav(name);
    else if (has_ext(name, "MID") || has_ext(name, "MIDI") || has_ext(name, "SMF"))
        open_midi(name);
    else if (has_ext(name, "MOD") || has_ext(name, "S3M"))
        open_mod(name);
    if (f_chdir(home) != FR_OK)
        f_chdir("/");
}

static int restore_desktop(void)
{
    static char buf[1024];
    static char s[160], home[64];
    FIL  f;
    UINT n = 0;
    const char *p;
    int  ids[N_WIN], nw = 0, i, w, c, r, k;

    if (!mounted || f_open(&f, DESKTOP_CFG, FA_READ) != FR_OK)
        return 0;
    f_read(&f, buf, sizeof(buf) - 1, &n);
    f_close(&f);
    buf[n] = 0;
    f_unlink(DESKTOP_CFG);                          /* once: the next power-on starts as before */
    saroo_logf("Saturn OS %s: back from a game, reopening the desktop\n", VERSION);

    /* where the windows were, first (the text viewer lays its lines out in its window) */
    setting_str(buf, "WINS", s, sizeof(s));
    p = s;
    while (nw < N_WIN)
    {
        while (*p == ' ')
            ++p;
        if (!*p)
            break;
        w = parse_int(&p);
        c = parse_int(&p);
        r = parse_int(&p);
        if (w >= W_REQ)
            break;
        for (k = 0; k < nw && ids[k] != w; k++)
            ;
        if (k < nw)
            continue;
        win[w].c = c;
        win[w].r = r;
        ids[nw++] = w;
    }
    fit_windows();
    desk_sel = setting(buf, "SEL", 0, N_ICONS - 1);
    set_tab = setting(buf, "TAB", 0, 3);
    setting_str(buf, "PATH", home, sizeof(home));
    if (!home[0] || f_chdir(home) != FR_OK)
    {
        f_chdir("/");
        copy_str(home, "/", sizeof(home));
    }

    /* opened back to front: each comes to the front as it opens */
    for (i = 0; i < nw; i++)
    {
        w = ids[i];
        if (w == W_DISK)
        {
            read_dir();
            fcur = setting(buf, "FCUR", 0, nfiles ? nfiles - 1 : 0);
            ftop = setting(buf, "FTOP", 0, fcur);
            raise_win(W_DISK);
        }
        else if (w == W_GAMES)
            open_games(setting(buf, "CAT", 0, 999), setting(buf, "GAME", 0, MAX_GAMES - 1));
        else if (w == W_CD)
        {
            setting_str(buf, "CDNAME", cd_name, NAME_LEN);
            cd_use(0);
            if (cd_have_toc)
            {
                cd_sel = setting(buf, "CDSEL", cd_sel, cd_last - 1);
                cd_top = setting(buf, "CDTOP", 0, cd_sel);
            }
            raise_win(W_CD);
        }
        else if (w == W_SET)
            raise_win(W_SET);
        else if (w == W_TEXT || w == W_PIC || w == W_PLAY)
        {
            setting_str(buf, w == W_TEXT ? "TEXT" : w == W_PIC ? "PIC" : "PLAY", s, sizeof(s));
            play_auto = 0;
            reopen_file(s, home, w);
            play_auto = 1;
            if (w == W_TEXT && win[W_TEXT].open)
            {
                int rows = win[W_TEXT].ch - 4;

                text_top = setting(buf, "TEXTTOP", 0, text_nlines > rows ? text_nlines - rows : 0);
            }
        }
    }
    if (!status[0])
        set_status("DESKTOP RESTORED");
    return 1;
}

/* the way back from a game without a reset (the debugger's RETURN TO DESKTOP):
   the kernel as it was loaded (its code, the initial data from PRISTINE), the
   BIOS's RAM, the CPU's interrupt set-up and the SAROO's CS0 mode, as the OS
   has them, kept in cart RAM (CS0, below the icon cache). The debugger puts
   them back and jumps to the kernel's start; its clock change then resets the
   VDPs, the SCU and the slave CPU, as after a reset. Layout of OSRET (words):
   0 'OSRT', 1 image, 2 its address (0x06004000), 3 its bytes, 4 the BIOS RAM
   copy (0x06000000, 16 KB), 5 SS_CTRL, 6 IPRA, 7 IPRB, 8-11 VCRA-VCRD,
   12 VCRWDT, 13 VCRDIV, 14 VCRDMA0, 15 VCRDMA1, 16 TIER, 17 TCR, 18 TOCR,
   19 CCR. Keep in step with os_return() in debug/mon.c. */
#define OSRET_IMAGE 0x22010000u
#define OSRET_BIOS  0x22080000u
#define OSRET       ((volatile unsigned int *)0x22084000u)
#define OSRET_MAGIC 0x4F535254u                     /* 'OSRT' */
#define REG8(a)     (*(volatile unsigned char *)(a))
#define REG16(a)    (*(volatile unsigned short *)(a))
#define REG32(a)    (*(volatile unsigned int *)(a))

static void save_os_return(void)
{
    unsigned int code = (unsigned int)_etext - 0x06004000u, data = (unsigned int)(_edata - _etext), i;
    volatile unsigned char *img = (volatile unsigned char *)OSRET_IMAGE;

    OSRET[0] = 0;
    if (data > PRISTINE_MAX || code + data > OSRET_BIOS - OSRET_IMAGE)
        return;
    for (i = 0; i < code; i++)
        img[i] = ((const unsigned char *)0x06004000u)[i];
    for (i = 0; i < data; i++)
        img[code + i] = PRISTINE[i];
    for (i = 0; i < 0x4000u / 4; i++)
        ((volatile unsigned int *)OSRET_BIOS)[i] = ((const volatile unsigned int *)0x06000000u)[i];
    OSRET[1] = OSRET_IMAGE;
    OSRET[2] = 0x06004000u;
    OSRET[3] = code + data;
    OSRET[4] = OSRET_BIOS;
    OSRET[5] = REG16(0x25897004u);
    OSRET[6] = REG16(0xFFFFFEE2u);
    OSRET[7] = REG16(0xFFFFFE60u);
    OSRET[8] = REG16(0xFFFFFE62u);
    OSRET[9] = REG16(0xFFFFFE64u);
    OSRET[10] = REG16(0xFFFFFE66u);
    OSRET[11] = REG16(0xFFFFFE68u);
    OSRET[12] = REG16(0xFFFFFEE4u);
    OSRET[13] = REG32(0xFFFFFF0Cu);
    OSRET[14] = REG32(0xFFFFFFA0u);
    OSRET[15] = REG32(0xFFFFFFA8u);
    OSRET[16] = REG8(0xFFFFFE10u);
    OSRET[17] = REG8(0xFFFFFE16u);
    OSRET[18] = REG8(0xFFFFFE17u);
    OSRET[19] = REG8(0xFFFFFE92u);
    OSRET[0] = OSRET_MAGIC;
}

/* load_slot 1-4: the debugger (on for this boot even if it's off) loads that
   save state once the game has set itself up (its CD drive, its screen) */
static void boot_game(int load_slot)
{
    int dbg = (set_debug || load_slot) && level >= 5;

    wav_close();
    midi_close();
    mod_close();
    save_desktop();                                 /* (the player's window is still open: it comes back stopped) */
    rm_state('G');                                  /* the PC remote: a game, the desktop is gone */
    save_state(1);
    if (load_slot)
        saroo_logf("Saturn OS %s: booting %s with the debugger, loading state S%d\n", VERSION, gname[gcur], load_slot);
    else
        saroo_logf("Saturn OS %s: booting %s%s\n", VERSION, gname[gcur], dbg ? " with the debugger" : "");
    set_status("BOOTING...");
    if (dbg)
    {
        save_os_return();                           /* RETURN TO DESKTOP comes straight back */
        dbg_install(gname[gcur], set_dbgstart, load_slot);  /* the firmware calls it as the game starts */
    }
    else
    {
        OSRET[0] = 0;
        dbg_clear();
    }
    snd_off();                                      /* the 68000 off, as at power-on */
    if (cart_mb > 16)
        saroo_romctl(0);                            /* games see the cart as at power-on (AA24 off) */
    if (set_fast && level >= 4)
        saroo_boot_game_fast(category, gcur);
    else
        saroo_boot_game(category, gcur);
    if (cart_mb > 16)
        saroo_romctl(1);
    if (mounted)
        f_unlink(DESKTOP_CFG);                      /* still here: nothing to come back to */
    set_status("BOOT FAILED");
}

/* Stage 3 of the save states: DEBUG, LOAD STATE... boots the game selected
   in the Games drawer with the debugger, which loads the slot once the game
   is set up. The files are on the SD card (/STATE/<game>.S1-S4, through the
   SAROO's file calls), named as the debugger names them (state.c). */
static void state_name(char *d, int slot)
{
    char *p = d, *s;
    int i;

    p += jo_sprintf(p, "/STATE/");
    s = p;
    for (i = 0; i < 31 && gname[gcur][i]; i++)      /* (the debugger gets the first 31) */
    {
        char c = gname[gcur][i];

        if (c < 0x20 || c > 0x7E || c == '\\' || c == '/' || c == ':' || c == '*' || c == '?' || c == '"' ||
            c == '<' || c == '>' || c == '|')
            c = '_';
        *p++ = c;
    }
    while (p > s && (p[-1] == ' ' || p[-1] == '.'))
        p--;
    if (p == s)
        p += jo_sprintf(p, "GAME");
    jo_sprintf(p, ".S%d", slot + 1);
}

static void load_state_req(void)
{
    static unsigned int head[4];
    char name[64], l2[40], l3[40];
    int i, any = 0;

    if (level < 5)
    {
        set_status("THE DEBUGGER NEEDS SAROO API LEVEL 5");
        return;
    }
    if (!win[W_GAMES].open || ngames <= 0 || gcur < 0 || gcur >= ngames)
    {
        set_status("OPEN GAMES AND SELECT A GAME FIRST");
        return;
    }
    for (i = 0; i < 4; i++)
    {
        state_name(name, i);
        st_have[i] = saroo_read_file(name, 0, 16, head) == 16 && head[0] == 0x53415453u;   /* "SATS" */
        any |= st_have[i];
    }
    if (!any)
    {
        set_status("NO SAVE STATES FOR THAT GAME");
        return;
    }
    jo_sprintf(l2, "S1 %s   S2 %s", st_have[0] ? "SAVED" : "EMPTY", st_have[1] ? "SAVED" : "EMPTY");
    jo_sprintf(l3, "S3 %s   S4 %s", st_have[2] ? "SAVED" : "EMPTY", st_have[3] ? "SAVED" : "EMPTY");
    req_open(REQ_LOADST, "LOAD STATE", cut(gname[gcur], 34), l2, l3, "S1   S2   S3   S4", "CANCEL");
}

static void load_state_slot(int i)
{
    if (!st_have[i])
    {
        set_status("THAT SLOT IS EMPTY");
        return;
    }
    req_close();
    boot_game(i + 1);
}

/* starts the OS again in place, in the screen mode just saved: the pixel clock
   change (320 <-> 352) resets the VDPs and the SCU, so everything is set up
   again from the start. The initial data saved at start-up is copied back and
   jo's entry point runs (stack, .bss, main); the code itself doesn't change. */
static void restart_os(void)
{
    unsigned int n = (unsigned int)(_edata - _etext), i;
    volatile unsigned char *dst = (volatile unsigned char *)_etext;
    const volatile unsigned char *src = PRISTINE;

    if (n > PRISTINE_MAX)
    {
        set_status("SAVED: RESET TO SWITCH THE SCREEN");
        return;
    }
    wav_close();
    midi_close();
    mod_close();
    if (cd_real)
        cd_back_to_saroo();
    saroo_logf("Saturn OS %s: restart for screen %s\n", VERSION, screen_names[set_screen]);
    /* the pad read (SMPC INTBACK, started at the end of VBLANK-IN) is over once the picture starts */
    for (i = 0; i < 400000u && !(JO_VDP2_TVSTAT & 0x0008); i++)
        ;
    for (i = 0; i < 400000u && (JO_VDP2_TVSTAT & 0x0008); i++)
        ;
    __asm__ volatile ("ldc %0, sr" : : "r" (0xF0) : "memory");     /* no more interrupts */
    *(volatile unsigned int *)0x25FE00A0u = 0x0000BFFFu;          /* SCU: all masked */
    *(volatile unsigned int *)0x06000348u = 0xFFFFFFFFu;          /* and the BIOS's copy, as after a reset */
    for (i = 0; i < 100000u && (*(volatile unsigned char *)0x20100063u & 1); i++)    /* SMPC idle */
        ;
    *(volatile unsigned char *)0x20100001u = 0x40;                /* IREG0: BREAK a pending INTBACK */
    RESTART_FLAG = RESTART_MAGIC;
    for (i = 0; i < n; i++)
        dst[i] = src[i];
    ((void (*)(void))0x06004000u)();                               /* jo's start: stack, .bss, main */
}

/* windows inside the screen (a smaller screen mode) */
static void fit_windows(void)
{
    int i;

    for (i = 0; i < N_WIN; i++)
    {
        window *w = &win[i];

        if (w->cw > COLS)
            w->cw = COLS;
        if (w->c + w->cw > COLS - EDGE)             /* inside the margins (SAFE: a column each side) */
            w->c = COLS - EDGE - w->cw;
        if (w->c < EDGE)
            w->c = w->cw <= COLS - 2 * EDGE ? EDGE : 0;
        if (w->r + w->ch > STATUS_ROW)              /* the status line stays free if it can */
            w->r = STATUS_ROW - w->ch;
        if (w->r < TOP_ROW + 1)                     /* below the menu bar (a tall one covers the status line) */
            w->r = TOP_ROW + 1;
    }
}

static void mount_game(void)
{
    cd_back_to_saroo();
    set_status("MOUNTING...");
    if (saroo_mount_game(category, gcur) != 0)
    {
        set_status("MOUNT FAILED (NEEDS SAROO API LEVEL 3)");
        return;
    }
    copy_str(cd_name, gname[gcur], NAME_LEN);
    saroo_logf("Saturn OS %s: mounted %s\n", VERSION, cd_name);
    cd_use(0);
    set_status("");
    raise_win(W_CD);
}

static void cd_button(int b)
{
    int t = cd_sel + 1, k;

    switch (b)
    {
    case 0:                                         /* play (or carry on after a pause) */
        if (cd_st == CD_PAUSE)
        {
            cd_sound_on();
            cd_resume();
        }
        else
            cd_play_track(t);
        break;
    case 1:
        cd_pause();
        break;
    case 2:
        cd_stop();
        break;
    case 3:                                         /* previous / next audio track */
    case 4:
        for (k = t + (b == 3 ? -1 : 1); cd_have_toc && k >= cd_first && k <= cd_last; k += (b == 3 ? -1 : 1))
            if (!CD_IS_DATA(cd_toc_buf[k - 1]))
            {
                cd_play_track(k);
                break;
            }
        break;
    case 5:
        cd_use(0);
        break;
    case 6:
        cd_use(1);
        break;
    case 7:                                         /* [FILES] / [TRACKS] */
        if (iso_files)
            iso_files = 0;
        else
            iso_open_root();
        break;
    }
    cd_refresh();
}

/* ------------------------------------------------------------------ */
/* input */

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
        for (i = 0; i < ngads; i++)                 /* the menu titles */
            if (gads[i].win < 0 && inside(gads[i].x, gads[i].y, gads[i].hw, gads[i].h))
                return gads[i].hit;
        for (i = 0; i < N_ICONS; i++)
            if (inside(ICON_X - 12, ICON_Y(i) - 2, 56, 40))
                return HIT_DESK + i;
        return HIT_NONE;
    }
    p = &win[w];
    x = p->c * 8;
    y = p->r * 8;
    if (w != W_MENU && inside(x, y, 10, 9))
        return HIT_CLOSE + w;
    if (w != W_MENU && inside(x, y, p->cw * 8, 9))
        return HIT_TITLE + w;
    for (i = ngads - 1; i >= 0; i--)                /* its gadgets */
    {
        gadget *g = &gads[i];

        if (g->win != w || !inside(g->x, g->y, g->hw, g->h))
            continue;
        if (g->kind == G_CYCLE)
            return g->hit + (ptr_x >= g->x + g->w / 2);
        if (g->kind == G_SLIDER || g->kind == G_SCROLL)
            return HIT_GAD + i;
        return g->hit;
    }
    if (w == W_CD)
    {
        int c = p->c + 1;

        if (iso_files)
        {
            for (i = 0; i < CD_ROWS; i++)
                if (iso_top + i < niso && inside(c * 8, (p->r + 4 + i) * 8, (p->cw - 2) * 8, 8))
                    return HIT_ISO + iso_top + i;
            return HIT_BODY + w;
        }
        for (i = 0; i < CD_ROWS; i++)
            if (cd_have_toc && cd_first + cd_top + i <= cd_last && inside(c * 8, (p->r + 4 + i) * 8, (p->cw - 2) * 8, 8))
                return HIT_TRACK + cd_first + cd_top + i;
    }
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
        if (key_held(JO_KEY_LEFT) || key_held(JO_KEY_RIGHT) ||
            key_held(JO_KEY_UP) || key_held(JO_KEY_DOWN))
            ++held;
        else
            held = 0;
        sp = ptr_speed[set_ptr][held < 6 ? 0 : held < 20 ? 1 : 2];  /* faster the longer it is held */
        if (key_held(JO_KEY_LEFT))
            ptr_x -= sp;
        if (key_held(JO_KEY_RIGHT))
            ptr_x += sp;
        if (key_held(JO_KEY_UP))
            ptr_y -= sp;
        if (key_held(JO_KEY_DOWN))
            ptr_y += sp;
    }
    if (rm_pt)                                      /* the PC remote's pointer: where it says */
    {
        ptr_x = rm_x;
        ptr_y = rm_y;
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

    if (!key_held(JO_KEY_A))
    {
        drag = -1;
        return;
    }
    if (c > COLS - p->cw)
        c = COLS - p->cw;
    if (c < 0)
        c = 0;
    if (r < TOP_ROW + 1)                            /* not over the menu bar */
        r = TOP_ROW + 1;
    if (r > STATUS_ROW - 1)                         /* its title bar stays on screen */
        r = STATUS_ROW - 1;
    if (c != p->c || r != p->r)
    {
        p->c = c;
        p->r = r;
        dirty = 1;
    }
}

/* a click on a control (not on a list line or a game: those select) gets the click sound */
static int is_control(int h)
{
    return (h >= HIT_CLOSE && h < HIT_CLOSE + N_WIN) || (h >= HIT_PREV && h < HIT_BODY) || (h >= HIT_MOUNT && h < HIT_GAME) ||
           (h >= HIT_GAD && h < HIT_GAD + MAX_GADS) || (h >= HIT_REQ && h < HIT_MENU + N_MENUS * 16) ||
           (h >= HIT_MTITLE && h < HIT_MTITLE + N_MENUS);
}

/* ------------------------------------------------------------------ */
/* the PC remote (1.13, stage R1 of Firm_MCU/REMOTE-DESKTOP-PLAN.md): the
   viewer on the PC (tools/saturn_os/sarview.py, USB) moves the pointer and
   presses the buttons; the OS tells it the screen size and where the pointer
   is. Messages to the PC: type, length (2 bytes, big-endian), data:
     'H' hello: width, height (2 bytes each), the OS version
     'P' pointer: x, y (2 bytes each)
     'S' state: 'D' desktop, 'G' a game is starting
     'T' a speed test piece: its number (2 bytes), filler
     'R' the speed test's result: pieces (2), bytes, us, waits for room (4 each)
   and for the screen mirror (1.14, stage R2), sent as one piece a frame at
   most, the viewer redrawing the screen from them:
     'K' the text colours: 8 x RGB555 (2 bytes each)
     'F' the font: first character, count, 8 bytes each (a bit a pixel, left
         pixel in bit 7), read back from jo's text cells in VDP2 VRAM
     'X' a text row: row, first column, count, the characters, their colours
     'D' the sprites drawn: count, then id, x, y (top left, signed), z (2
         bytes each; the larger z further back)
     'I' rows of a sprite image: id, width, height, first row, rows, RGB555
         pixels (0: transparent)
     'B' window-layer tiles (NBG1, 8 x 8): count, then each tile's number
         (row * 44 + column, 2 bytes) and its 64 RGB555 pixels
     'Q' mirror numbers: the scan's time last frame (us, 2 bytes), tiles
         waiting (2 bytes)
   and from 1.15 (stage R3):
     'C' window-layer tiles, compressed (sent instead of 'B'): count, then
         each tile's number (2 bytes) and its 64 pixels as runs: a byte
         0-127 is that many plus one pixels as they are, 128-255 that many
         minus 127 of the one pixel after it
     'N' the games list (after the viewer's 'L' command): games in all (2
         bytes), the first one's number (2 bytes), count, then each name as
         its length and its characters
     'L' the OS's log lines (os_logf), as text
   and the viewer's commands (LINK POLL's cmd and arg): 'T' speed test, 'L'
   send the games list, 'G' start game arg, 'M' mount game arg. Off
   altogether with SYSTEM > PC REMOTE unticked.
   Changed tiles are found by a hash of each tile, a few rows of tiles a frame
   (1.5 ms at most), so the desktop never waits for the viewer; nothing is
   committed as sent until the module takes the piece.
   Polled once a frame; nothing at all without the os147 module. */
#define RM_TEST_PIECE   3584
#define RM_PIECE        3584
#define RM_TW           44                          /* tiles: 44 x 30 at most */
#define RM_TH           30
#define RM_NT           (RM_TW * RM_TH)
#define RM_FONT_VRAM    ((const volatile unsigned int *)0x25E60000u)   /* jo's text cells (JO_VDP2_PRINTF_CELL_OFFSET) */

static unsigned char rm_msg[RM_PIECE];
static int           rm_last_x = -1, rm_last_y = -1;
static int           rm_hw, rm_hh, rm_scan, rm_tnext, rm_scan_us, rm_frames;
static unsigned int  rm_hash[RM_NT];
static unsigned char rm_tdirty[RM_NT];
static char          rm_vtxt[ROWS_MAX][COLS_MAX];   /* the text the viewer has */
static unsigned char rm_vcol[ROWS_MAX][COLS_MAX];
static unsigned char rm_vdl[RM_DRAWS * 7];          /* the sprite list it has */
static int           rm_nvdl = -1;
static int           rm_list = -1;                  /* the next game name to send (-1: none asked for) */

static int rm_tile_pack(unsigned char *o, const volatile unsigned short *p)   /* a tile as runs: bytes written */
{
    unsigned short px[64];
    int y, x, i = 0, n = 0;

    for (y = 0; y < 8; y++, p += 512)
        for (x = 0; x < 8; x++)
            px[y * 8 + x] = p[x];
    while (i < 64)
    {
        int run = 1, lit;

        while (i + run < 64 && px[i + run] == px[i])
            ++run;
        if (run >= 3)                               /* a run: 2 + 2 bytes */
        {
            o[n++] = (unsigned char)(127 + run);
            o[n++] = (unsigned char)(px[i] >> 8);
            o[n++] = (unsigned char)px[i];
            i += run;
            continue;
        }
        for (lit = 1; i + lit < 64; lit++)          /* pixels as they are, up to the next run of 3 */
            if (i + lit + 2 < 64 && px[i + lit] == px[i + lit + 1] && px[i + lit] == px[i + lit + 2])
                break;
        o[n++] = (unsigned char)(lit - 1);
        for (x = 0; x < lit; x++, i++)
        {
            o[n++] = (unsigned char)(px[i] >> 8);
            o[n++] = (unsigned char)px[i];
        }
    }
    return n;
}

static int rm_put(int k, int type, const unsigned char *d, int n)   /* a message into rm_msg at k */
{
    int i;

    if (k + 3 + n > (int)sizeof(rm_msg))
        return k;
    rm_msg[k] = (unsigned char)type;
    rm_msg[k + 1] = (unsigned char)(n >> 8);
    rm_msg[k + 2] = (unsigned char)n;
    for (i = 0; i < n; i++)
        rm_msg[k + 3 + i] = d[i];
    return k + 3 + n;
}

static void rm_state(int s)                         /* 'G' as a game starts */
{
    unsigned char c = (unsigned char)s;

    if (rm_on && rm_put(0, 'S', &c, 1) > 0)
        saroo_link_send(rm_msg, 4);
}

static void rm_speed_test(int pieces)
{
    unsigned char *b = (unsigned char *)cmem_alloc(RM_TEST_PIECE);
    unsigned int t0, t, waits = 0, sent = 0;
    unsigned char res[14];
    int i, k, r = 0;

    if (!b)
        return;
    if (pieces < 1 || pieces > 1000)
        pieces = 64;
    set_status("PC REMOTE: SPEED TEST");
    for (k = 0; k < RM_TEST_PIECE; k++)
        b[k] = (unsigned char)(k * 7);
    b[0] = 'T';
    b[1] = (unsigned char)((RM_TEST_PIECE - 3) >> 8);
    b[2] = (unsigned char)(RM_TEST_PIECE - 3);
    t0 = saroo_time_us();
    for (i = 0; i < pieces; i++)
    {
        unsigned int tw = saroo_time_us();

        b[3] = (unsigned char)(i >> 8);
        b[4] = (unsigned char)i;
        while ((r = saroo_link_send(b, RM_TEST_PIECE)) == -10 && saroo_time_us() - tw < 3000000u)
            ++waits;
        if (r < 0)
            break;
        sent += RM_TEST_PIECE;
    }
    t = saroo_time_us() - t0;
    cmem_free(b);
    res[0] = (unsigned char)(i >> 8);
    res[1] = (unsigned char)i;
    for (k = 0; k < 4; k++)
    {
        res[2 + k] = (unsigned char)(sent >> (24 - 8 * k));
        res[6 + k] = (unsigned char)(t >> (24 - 8 * k));
        res[10 + k] = (unsigned char)(waits >> (24 - 8 * k));
    }
    k = rm_put(0, 'R', res, 14);
    t0 = saroo_time_us();
    while (saroo_link_send(rm_msg, (unsigned int)k) == -10 && saroo_time_us() - t0 < 3000000u)
        ;
    saroo_logf("Saturn OS %s: PC remote speed test: %d pieces, %u bytes in %u us, %u waits (rc %d)\n",
               VERSION, i, sent, t, waits, r);
    set_status(r < 0 ? "PC REMOTE: SPEED TEST STOPPED" : "PC REMOTE: SPEED TEST DONE");
}

/* the screen mirror's pieces */
static void rm_resync(void)                         /* the viewer has nothing: everything again */
{
    int i;

    for (i = 0; i < RM_NT; i++)
    {
        rm_hash[i] = 0;
        rm_tdirty[i] = 1;
    }
    for (i = 0; i < ROWS_MAX * COLS_MAX; i++)
        rm_vtxt[i / COLS_MAX][i % COLS_MAX] = 0;    /* (no text cell holds 0) */
    for (i = 0; i < RM_IDS; i++)
        rm_irow[i] = 0;
    rm_nvdl = -1;
    rm_last_x = -1;
    rm_hw = SCR_W;
    rm_hh = SCR_H;
}

static void rm_scan_tiles(void)                     /* hash tiles of the window layer for 1.5 ms at most */
{
    const volatile unsigned int *vram = (const volatile unsigned int *)NBG1_VRAM;
    unsigned int t0 = saroo_time_us();
    int tw = SCR_W / 8, th = SCR_H / 8, n = 0;

    while (n < tw * th)                             /* (one round at most) */
    {
        int tx = rm_scan % RM_TW, ty = rm_scan / RM_TW;

        if (tx < tw && ty < th)
        {
            const volatile unsigned int *p = vram + ty * 8 * 256 + tx * 4;   /* rows of 512 pixels: 256 words */
            unsigned int h = 0x9E3779B9u ^ (unsigned int)rm_scan;
            int r;

            for (r = 0; r < 8; r++, p += 256)
            {
                h = ((h << 5) | (h >> 27)) + p[0];
                h = ((h << 5) | (h >> 27)) ^ p[1];
                h = ((h << 5) | (h >> 27)) + p[2];
                h = ((h << 5) | (h >> 27)) ^ p[3];
            }
            if (h != rm_hash[rm_scan])
            {
                rm_hash[rm_scan] = h;
                rm_tdirty[rm_scan] = 1;
            }
            ++n;
        }
        if (++rm_scan >= RM_NT)
            rm_scan = 0;
        if (rm_scan % RM_TW == 0 && saroo_time_us() - t0 > 1500u)
            break;
    }
    rm_scan_us = (int)(saroo_time_us() - t0);
}

static const jo_color *rm_image(int id, int *w, int *h)   /* a sprite id's pixels */
{
    int i;

    for (i = 0; i < N_ICONS; i++)
        if (id == icon_id[i])
        {
            *w = *h = ICON;
            return icon_px[i];
        }
    for (i = 0; i < PAGE; i++)
        if (id == slot_id[i])
        {
            *w = TH_W;
            *h = TH_H;
            return slot_shown[i] >= 0 ? thumb(slot_shown[i]) : slot_px;
        }
    *w = 16;
    *h = 16;
    if (id == ptr_id)
        return ptr_px;
    *w = FR_W;
    *h = FR_H;
    if (id == frame_id)
        return frame_px;
    *w = 48;
    *h = 44;
    return id == dframe_id ? dframe_px : 0;
}

static int rm_hello(int k)                          /* hello, state, colours, font */
{
    static const jo_color pal[8] =
    {
        JO_COLOR_White, JO_COLOR_Black, JO_COLOR_Red, JO_COLOR_Green, JO_COLOR_Yellow, JO_COLOR_Blue,
        JO_COLOR_Purple, JO_COLOR_White
    };
    unsigned char d[16], *f;
    int n = 4, i, c, y;

    d[0] = (unsigned char)(SCR_W >> 8);
    d[1] = (unsigned char)SCR_W;
    d[2] = (unsigned char)(SCR_H >> 8);
    d[3] = (unsigned char)SCR_H;
    for (i = 0; VERSION[i] && n < (int)sizeof(d); i++)
        d[n++] = (unsigned char)VERSION[i];
    k = rm_put(k, 'H', d, n);
    d[0] = 'D';
    k = rm_put(k, 'S', d, 1);
    for (i = 0; i < 8; i++)
    {
        d[2 * i] = (unsigned char)(pal[i] >> 8);
        d[2 * i + 1] = (unsigned char)pal[i];
    }
    k = rm_put(k, 'K', d, 16);
    if (k + 3 + 2 + 128 * 8 > RM_PIECE)
        return k;
    rm_msg[k] = 'F';                                /* the font, 0-127 */
    rm_msg[k + 1] = (unsigned char)((2 + 128 * 8) >> 8);
    rm_msg[k + 2] = (unsigned char)(2 + 128 * 8);
    rm_msg[k + 3] = 0;
    rm_msg[k + 4] = 128;
    f = &rm_msg[k + 5];
    for (c = 0; c < 128; c++)
        for (y = 0; y < 8; y++)
        {
            unsigned int w = RM_FONT_VRAM[c * 8 + y], b = 0;
            int x;

            for (x = 0; x < 8; x++)                 /* 4 bits a pixel, left in the high bits; 1 is the glyph */
                if (((w >> (28 - 4 * x)) & 15u) == 1u)
                    b |= 0x80u >> x;
            *f++ = (unsigned char)b;
        }
    return k + 5 + 128 * 8;
}

static void remote_step(void)
{
    saroo_link_in in;
    unsigned char d[16];
    unsigned int rows = 0;                          /* the text rows in this piece */
    int k = 0, r, c, i, ntiles = 0, dl = 0, img = -1, img_rows = 0, waiting = 0, logged = 0, listed = -2;   /* (listed -2: no list in this piece) */
    static unsigned short tlist[255];

    rm_old = rm_btn;
    rm_pt = 0;
    if (!set_remote || cd_real || saroo_link_poll(&in) != 0 || !in.on)  /* (the console drive: the disk path is off) */
    {
        if (rm_on)
            set_status("PC REMOTE: GONE");
        rm_on = 0;
        rm_btn = 0;
        return;
    }
    rm_btn = in.buttons & 0xffffu;
    if (in.pointer)
    {
        rm_pt = 1;
        rm_x = (int)in.x;
        rm_y = (int)in.y;
    }
    if (in.cmd == 'T' && rm_on)
        rm_speed_test((int)in.arg);
    else if (in.cmd == 'L' && rm_on)
        rm_list = 0;
    else if ((in.cmd == 'G' || in.cmd == 'M') && rm_on)  /* start or mount a game: as its click would */
    {
        if (in.arg >= (unsigned int)ngames)
            set_status("PC REMOTE: NO SUCH GAME");
        else if (cp_on)
            set_status("PC REMOTE: NOT WHILE COPYING");
        else
        {
            gcur = (int)in.arg;
            saroo_logf("Saturn OS %s: PC remote: %s game %d\n", VERSION, in.cmd == 'G' ? "start" : "mount", gcur);
            if (in.cmd == 'G')
                boot_game(0);
            else
                mount_game();
        }
    }
    if (!rm_on || rm_hw != SCR_W || rm_hh != SCR_H)    /* a viewer has come, or a new screen size: hello */
    {
        rm_resync();
        k = rm_hello(0);
        if (saroo_link_send(rm_msg, (unsigned int)k) != 0)
        {
            rm_hw = 0;                              /* (again next frame) */
            return;
        }
        if (!rm_on)
            set_status("PC REMOTE: CONNECTED");
        rm_on = 1;
        return;
    }

    rm_scan_tiles();
    k = 0;
    if (ptr_x != rm_last_x || ptr_y != rm_last_y)   /* (last frame's pointer: this one is set later) */
    {
        d[0] = (unsigned char)(ptr_x >> 8);
        d[1] = (unsigned char)ptr_x;
        d[2] = (unsigned char)(ptr_y >> 8);
        d[3] = (unsigned char)ptr_y;
        k = rm_put(k, 'P', d, 4);
    }
    if (rm_ndl != rm_nvdl || jo_memcmp(rm_dl, rm_vdl, (unsigned int)(rm_ndl * 7)) != 0)
    {
        d[0] = (unsigned char)rm_ndl;
        rm_msg[k] = 'D';
        rm_msg[k + 1] = (unsigned char)((1 + rm_ndl * 7) >> 8);
        rm_msg[k + 2] = (unsigned char)(1 + rm_ndl * 7);
        rm_msg[k + 3] = (unsigned char)rm_ndl;
        for (i = 0; i < rm_ndl * 7; i++)
            rm_msg[k + 4 + i] = rm_dl[i];
        k += 4 + rm_ndl * 7;
        dl = 1;
    }
    for (r = 0; r < ROWS; r++)                      /* text rows: from the first change to the last */
    {
        int c0 = -1, c1 = -1, n;

        for (c = 0; c < COLS; c++)
            if (txt[r][c] != rm_vtxt[r][c] || tcol[r][c] != rm_vcol[r][c])
            {
                if (c0 < 0)
                    c0 = c;
                c1 = c;
            }
        if (c0 < 0)
            continue;
        n = c1 - c0 + 1;
        if (k + 6 + 2 * n > RM_PIECE)
            break;
        rm_msg[k] = 'X';
        rm_msg[k + 1] = (unsigned char)((3 + 2 * n) >> 8);
        rm_msg[k + 2] = (unsigned char)(3 + 2 * n);
        rm_msg[k + 3] = (unsigned char)r;
        rm_msg[k + 4] = (unsigned char)c0;
        rm_msg[k + 5] = (unsigned char)n;
        for (c = 0; c < n; c++)
        {
            rm_msg[k + 6 + c] = (unsigned char)txt[r][c0 + c];
            rm_msg[k + 6 + n + c] = tcol[r][c0 + c];
        }
        k += 6 + 2 * n;
        rows |= 1u << r;
    }
    if (rm_logn > 0 && k + 3 + 64 <= RM_PIECE)      /* log lines: as much as fits, at most 1 KB */
    {
        logged = rm_logn;
        if (k + 3 + logged > RM_PIECE)
            logged = RM_PIECE - k - 3;
        k = rm_put(k, 'L', (const unsigned char *)rm_log, logged);
    }
    if (rm_list >= 0 && k + 8 + NAME_LEN <= RM_PIECE)   /* the games list, a piece at a time */
    {
        int k0 = k, g = rm_list;

        k += 8;
        while (g < ngames && g - rm_list < 255)
        {
            int n = (int)jo_strlen(gname[g]);

            if (n > NAME_LEN)
                n = NAME_LEN;
            if (k + 1 + n > RM_PIECE)
                break;
            rm_msg[k++] = (unsigned char)n;
            for (c = 0; c < n; c++)
                rm_msg[k++] = (unsigned char)gname[g][c];
            ++g;
        }
        rm_msg[k0] = 'N';
        rm_msg[k0 + 1] = (unsigned char)((k - k0 - 3) >> 8);
        rm_msg[k0 + 2] = (unsigned char)(k - k0 - 3);
        rm_msg[k0 + 3] = (unsigned char)(ngames >> 8);
        rm_msg[k0 + 4] = (unsigned char)ngames;
        rm_msg[k0 + 5] = (unsigned char)(rm_list >> 8);
        rm_msg[k0 + 6] = (unsigned char)rm_list;
        rm_msg[k0 + 7] = (unsigned char)(g - rm_list);
        listed = g >= ngames ? -1 : g;
    }
    for (i = 0; i < rm_ndl && img < 0; i++)         /* the first image drawn that the viewer hasn't got all of */
    {
        int id = rm_dl[i * 7], w, h, y0, n;
        const jo_color *px;

        if (rm_irow[id] == 255 || (px = rm_image(id, &w, &h)) == 0)
            continue;
        y0 = rm_irow[id];
        n = (RM_PIECE - k - 8) / (w * 2);
        if (n > h - y0)
            n = h - y0;
        if (n <= 0)
            break;
        rm_msg[k] = 'I';
        rm_msg[k + 1] = (unsigned char)((5 + n * w * 2) >> 8);
        rm_msg[k + 2] = (unsigned char)(5 + n * w * 2);
        rm_msg[k + 3] = (unsigned char)id;
        rm_msg[k + 4] = (unsigned char)w;
        rm_msg[k + 5] = (unsigned char)h;
        rm_msg[k + 6] = (unsigned char)y0;
        rm_msg[k + 7] = (unsigned char)n;
        jo_memcpy(&rm_msg[k + 8], px + y0 * w, (unsigned int)(n * w * 2));
        k += 8 + n * w * 2;
        img = id;
        img_rows = y0 + n >= h ? 255 : y0 + n;
    }
    if (k + 4 + 131 <= RM_PIECE)                    /* window-layer tiles, round from where the last piece stopped */
    {
        const volatile unsigned short *vram = (const volatile unsigned short *)NBG1_VRAM;
        unsigned int t0 = saroo_time_us();
        int k0 = k, t = rm_tnext;

        k += 4;
        for (i = 0; i < RM_NT && k + 131 <= RM_PIECE && ntiles < 255; i++, t = t + 1 >= RM_NT ? 0 : t + 1)
        {
            if (!rm_tdirty[t] || t % RM_TW >= SCR_W / 8 || t / RM_TW >= SCR_H / 8)
                continue;
            rm_msg[k] = (unsigned char)(t >> 8);
            rm_msg[k + 1] = (unsigned char)t;
            k += 2 + rm_tile_pack(&rm_msg[k + 2], vram + (t / RM_TW) * 8 * 512 + (t % RM_TW) * 8);
            tlist[ntiles++] = (unsigned short)t;
            if ((ntiles & 15) == 0 && saroo_time_us() - t0 > 2000u)
                break;                              /* (2 ms of VRAM reading a frame at most) */
        }
        if (ntiles)
        {
            rm_msg[k0] = 'C';
            rm_msg[k0 + 1] = (unsigned char)((k - k0 - 3) >> 8);
            rm_msg[k0 + 2] = (unsigned char)(k - k0 - 3);
            rm_msg[k0 + 3] = (unsigned char)ntiles;
        }
        else
            k = k0;
    }
    if (++rm_frames >= 30 && k + 7 <= RM_PIECE)     /* twice a second: the mirror's numbers */
    {
        for (i = 0; i < RM_NT; i++)
            waiting += rm_tdirty[i];
        waiting -= ntiles;
        d[0] = (unsigned char)(rm_scan_us >> 8);
        d[1] = (unsigned char)rm_scan_us;
        d[2] = (unsigned char)(waiting >> 8);
        d[3] = (unsigned char)waiting;
        k = rm_put(k, 'Q', d, 4);
        rm_frames = 0;
    }
    if (k > 0 && saroo_link_send(rm_msg, (unsigned int)k) == 0)
    {                                               /* taken: what it carried is the viewer's now */
        for (r = 0; r < ROWS; r++)
            if (rows & (1u << r))
                for (c = 0; c < COLS; c++)
                {
                    rm_vtxt[r][c] = txt[r][c];
                    rm_vcol[r][c] = tcol[r][c];
                }
        if (dl)
        {
            for (i = 0; i < rm_ndl * 7; i++)
                rm_vdl[i] = rm_dl[i];
            rm_nvdl = rm_ndl;
        }
        if (img >= 0)
            rm_irow[img] = (unsigned char)img_rows;
        if (logged)                                 /* (lines logged since stay for the next piece) */
        {
            for (i = logged; i < rm_logn; i++)
                rm_log[i - logged] = rm_log[i];
            rm_logn -= logged;
        }
        if (listed != -2)
            rm_list = listed;
        for (i = 0; i < ntiles; i++)
            rm_tdirty[tlist[i]] = 0;
        if (ntiles)
            rm_tnext = tlist[ntiles - 1] + 1 >= RM_NT ? 0 : tlist[ntiles - 1] + 1;
        rm_last_x = ptr_x;
        rm_last_y = ptr_y;
    }
}

static void step(void)
{
    int h, w, hw, twice;

    remote_step();
    move_pointer();
    if (click_age < 99)
        ++click_age;
    wav_step();
    midi_step();
    mod_step();
    if (copy_step())                                /* a copy running: only it (and the pointer) */
        return;
    if (win[W_CD].open && ++cd_poll >= 20)          /* the CD status, three times a second */
    {
        cd_poll = 0;
        cd_refresh();
    }
    if (!key_held(JO_KEY_A))
    {
        held_hit = HIT_NONE;                        /* a button is up again */
        act_kind = -1;
        act_val = 0;
    }
    if (drag >= 0)
    {
        drag_step();
        return;
    }
    if (act_kind >= 0)                              /* a slider or scroll bar held: it follows the pointer */
    {
        int i;

        for (i = 0; i < ngads && !(gads[i].kind == act_kind && gads[i].val == act_val); i++)
            ;
        if (i < ngads)
        {
            ++act_age;
            gad_track(&gads[i], 0);
        }
        else
            act_kind = -1;
        return;
    }
    if (win[W_REQ].open)                            /* a requester: nothing else takes clicks */
    {
        if (key_hit(JO_KEY_B) || key_hit(JO_KEY_C))
        {
            req_answer(0);
            return;
        }
        if (!key_hit(JO_KEY_A))
            return;
        h = hit();
        held_hit = h;
        if (is_control(h))
            snd_click();
        if (h == HIT_REQ || h == HIT_REQ + 1)
            req_answer(h == HIT_REQ);
        else if (req_kind == REQ_LOADST && h >= HIT_REQ + 2 && h < HIT_REQ + 6)
            load_state_slot(h - HIT_REQ - 2);
        else if (h == HIT_CLOSE + W_REQ)
            req_answer(0);
        else if (h == HIT_TITLE + W_REQ)
        {
            drag = W_REQ;
            drag_dx = ptr_x - win[W_REQ].c * 8;
            drag_dy = ptr_y - win[W_REQ].r * 8;
        }
        return;
    }
    if (menu_open >= 0)                             /* a menu: an item, or anywhere else closes it */
    {
        int m;

        for (m = 0; m < N_MENUS; m++)               /* moving across the titles switches menus */
            if (m != menu_open && ptr_y >= TOP_ROW * 8 && ptr_y < TOP_ROW * 8 + 8 && ptr_x >= (menu_col[m] + EDGE) * 8 &&
                ptr_x < (menu_col[m] + EDGE + jo_strlen(menu_title[m]) + 2) * 8)
                open_menu(m);
        if (key_hit(JO_KEY_B) || key_hit(JO_KEY_C) || key_hit(JO_KEY_START))
        {
            close_menu();
            return;
        }
        if (!key_hit(JO_KEY_A))
            return;
        h = hit();
        close_menu();
        if (h >= HIT_MENU && h < HIT_MENU + N_MENUS * 16)
        {
            snd_click();
            menu_action((h - HIT_MENU) / 16, (h - HIT_MENU) % 16);
        }
        return;
    }
    if (key_hit(JO_KEY_START))         /* START: the menus */
    {
        open_menu(0);
        return;
    }
    if (key_hit(JO_KEY_B) || key_hit(JO_KEY_C))
    {
        back();
        return;
    }
    w = front();
    if (w == W_GAMES && categories > 1 && (key_hit(JO_KEY_R) || key_hit(JO_KEY_L)))
    {
        open_games((category + (key_hit(JO_KEY_R) ? 1 : categories - 1)) % categories, 0);
        return;
    }
    if (key_hit(JO_KEY_R))
        page(w, 1);
    if (key_hit(JO_KEY_L))
        page(w, -1);
    if (!key_hit(JO_KEY_A))
        return;

    h = hit();
    twice = (h != HIT_NONE && h == click_item && click_age < 30);
    click_item = twice ? -1 : h;
    click_age = 0;
    held_hit = h;                                   /* drawn pressed while A is held */
    if (is_control(h))
        snd_click();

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
    else if (h >= HIT_MTITLE && h < HIT_MTITLE + N_MENUS)
        open_menu(h - HIT_MTITLE);
    else if (h >= HIT_GAD && h < HIT_GAD + MAX_GADS)
    {
        act_kind = gads[h - HIT_GAD].kind;          /* a slider or scroll bar: held from now on */
        act_val = gads[h - HIT_GAD].val;
        gad_track(&gads[h - HIT_GAD], 1);
    }
    else if (h >= HIT_PREV && h < HIT_PREV + N_WIN)
        page(h - HIT_PREV, -1);
    else if (h >= HIT_NEXT && h < HIT_NEXT + N_WIN)
        page(h - HIT_NEXT, 1);
    else if (h >= HIT_GAME && h < HIT_GAME + MAX_GAMES)
    {
        gcur = h - HIT_GAME;
        if (twice)
            boot_game(0);
    }
    else if (h >= HIT_SET && h < HIT_SET + 26)
    {
        int b = h - HIT_SET;

        if (b == 0 || b == 1)
        {
            set_colour = (set_colour + (b ? 1 : 4)) % 5;
            if (backdrop_ok)
                load_backdrop();                    /* its borders in the new colour */
            dirty = 1;
        }
        else if (b == 2 || b == 3)
            set_ptr = (set_ptr + (b == 3 ? 1 : 2)) % 3;
        else if (b == 4 || b == 5)
            set_screen = (set_screen + (b == 5 ? 1 : 3)) % 4;
        else if (b == 6 || b == 7)
        {
            set_style = (set_style + (b == 7 ? 1 : PIC_STYLES - 1)) % PIC_STYLES;
            load_backdrop();
        }
        else if (b == 8 || b == 9)
            set_fast ^= 1;
        else if (b == 24 || b == 25)                /* the PC remote on or off (off: not even polled) */
            set_remote ^= 1;
        else if (b == 14)                           /* interface sounds */
        {
            set_sounds ^= 1;
            snd_set_sounds(set_sounds);
            snd_click();
        }
        else if (b == 16 || b == 17)                /* the game debugger */
            set_debug ^= 1;
        else if (b == 18 || b == 19)
            set_dbgstart ^= 1;
        else if (b >= 20)                           /* a tab */
            set_tab = b - 20;
        else if (b == 12 || b == 13)                /* TV EDGE: the margins at once */
        {
            set_edge ^= 1;
            fit_windows();
            dirty = 1;
        }
        else if (b == 10)
        {
            set_backdrop[0] = 0;
            load_backdrop();
        }
        else if (save_settings() != 0)
            set_status("SETTINGS NOT SAVED");
        else if (set_screen != cur_screen)          /* the new screen mode: asked first */
        {
            char l1[40];

            jo_sprintf(l1, "SWITCH TO %s?", screen_names[set_screen]);
            req_open(REQ_SCREEN, "SCREEN MODE", l1, "THE OS RESTARTS IN THAT MODE.", 0, "SWITCH", "CANCEL");
        }
        else
            set_status("SETTINGS SAVED");
    }
    else if (h == HIT_MOUNT && ngames > 0)
        mount_game();
    else if (h >= HIT_ISO && h < HIT_ISO + ISO_MAX)
    {
        iso_sel = h - HIT_ISO;
        if (twice)
            iso_enter(iso_sel);
    }
    else if (h >= HIT_CDBTN && h < HIT_CDBTN + 8)
        cd_button(h - HIT_CDBTN);
    else if (h >= HIT_TRACK && h < HIT_TRACK + 100)
    {
        cd_sel = h - HIT_TRACK - 1;
        if (twice)
            cd_play_track(h - HIT_TRACK);
    }
    else if (h == HIT_BACKDROP)
    {
        copy_str(set_backdrop, pic_file, sizeof(set_backdrop));
        load_backdrop();
        if (backdrop_ok)
            set_status(save_settings() == 0 ? "BACKDROP SET" : "BACKDROP SET, NOT SAVED");
    }
    else if (h >= HIT_PBTN && h < HIT_PBTN + 3)
    {
        int m = midi_is_open(), k = mod_is_open();

        if (h == HIT_PBTN)
            k ? mod_play() : m ? midi_play() : wav_play();
        else if (h == HIT_PBTN + 1)
            k ? mod_pause() : m ? midi_pause() : wav_pause();
        else
            k ? mod_stop() : m ? midi_stop() : wav_stop();
    }
    else if (h >= HIT_DBTN && h < HIT_DBTN + 3)
    {
        if (h == HIT_DBTN)
            file_open();
        else if (h == HIT_DBTN + 1)
            file_delete();
        else
            file_new_dir();
    }
    else if (h >= HIT_FILE && h < HIT_FILE + MAX_FILES)
    {
        fcur = h - HIT_FILE;
        if (twice)
            file_open();
    }
}

/* ------------------------------------------------------------------ */

static void count_boot(int add)                    /* add 0: only read the count (a restart) */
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
    if (!add)
        return;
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
    unsigned int n = (unsigned int)(_edata - _etext), i;

    /* a restart (new screen mode) or a fresh start: keep the initial data for the next restart */
    restarted = (RESTART_FLAG == RESTART_MAGIC);
    RESTART_FLAG = 0;
    if (!restarted && n <= PRISTINE_MAX)
        for (i = 0; i < n; i++)
            PRISTINE[i] = (unsigned char)_etext[i];
    /* the disk and the settings first: the screen mode is chosen before the video starts */
    level = saroo_api_level();
    cart_mb = saroo_cart_ram_mb();                  /* 32 with AA24 (switched on here), else 16 */
    if (cart_mb < 16)
        cart_mb = 16;
    dbg_clear();                                    /* (a game started from the SAROO menu: no debugger) */
    cmem_init(cart_mb > 16 ? 0x24000000u : 0x23000000u);
    mounted = (f_mount(&fs, "", 1) == FR_OK);
    if (mounted)
        load_settings();
    cur_screen = set_screen;
    scr_w = screen_modes[cur_screen][0];
    scr_h = screen_modes[cur_screen][1];
    txt_cols = scr_w / 8;
    txt_rows = scr_h / 8;
    fit_windows();
    jo_core_set_tv_mode((unsigned short)scr_w, (unsigned short)scr_h);
    jo_core_init(C_DESK);
    snd_init(set_sounds);                           /* jo's sound driver runs: the interface sounds */
    if (!__jo_vdp2_nbg1_bitmap_reserved)            /* the window layer (256 KB of VDP2 VRAM) */
        __jo_vdp2_reserve_nbg1_bitmap();
    make_sprites();
    if (mounted)
    {
        label[0] = 0;
        f_getlabel("", label, 0);
        if (f_getfree("", &nclst, &pfs) == FR_OK)
            free_mb = (unsigned int)(nclst * pfs->csize / 2048u);
        count_boot(!restarted);
        dirty = 1;
        load_backdrop();
    }
    {
        static char log[12288];                     /* the debugger's last stop in a game: DEBUG.LOG */
        int  len = dbg_last_stop(log, sizeof(log));
        FIL  f;
        UINT wn;

        if (len > 0 && mounted && f_open(&f, "/DEBUG.LOG", FA_WRITE | FA_CREATE_ALWAYS) == FR_OK)
        {
            f_write(&f, log, (UINT)len, &wn);
            f_close(&f);
            set_status("DEBUGGER: LAST STOP IN DEBUG.LOG");
            /* and the 2 KB from 0x06000800 the debugger saved at the stop (the BIOS's interrupt code in RAM) */
            if (f_open(&f, "/BIOSINT.BIN", FA_WRITE | FA_CREATE_ALWAYS) == FR_OK)
            {
                f_write(&f, (const void *)0x223BF600, 2048, &wn);
                f_close(&f);
            }
        }
    }
    saroo_logf("Saturn OS %s: %s (API level %d), disk %s, boot %d, screen %s\n", VERSION, restarted ? "restarted" : "started",
               level, mounted ? label : "missing", boots, screen_names[cur_screen]);
    if (restarted)                                  /* back in the Settings window */
    {
        desk_sel = I_SET;
        set_tab = 1;                                /* the DISPLAY tab, where the switch was made */
        raise_win(W_SET);
        set_status("SCREEN SWITCHED");
    }
    else if (restore_desktop())                     /* back from a game: the desktop as it was */
        ;
    else if (load_state(&cat, &game))
    {
        desk_sel = I_GAMES;
        open_games(cat, game);
    }
    jo_core_add_callback(step);
    jo_core_add_callback(draw);
    jo_core_run();
}
