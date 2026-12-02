/*******************************************************************
* SAROO-BootTest 1.1: the OS phase 1 spike. Tests saroo_dev.h 4 (API
* level 2): the game list, covers, booting a game from a program, and
* switching between the SAROO's CD drive and the console's own.
*
*   UP/DOWN      pick a game         L/R   change category
*   A            boot the game (the console resets, the SAROO boots it)
*   B            switch to the console's own CD drive and back; after
*                switching back the list and a file read are checked
*
* Every action is logged to /SAROO/saroo.log.
*
* Public domain. Uses tools/saroo_dev/saroo_dev.h.
*******************************************************************/
#include <jo/jo.h>
#include "saroo_dev.h"

#if defined(JO_320)
# define BT_MODE "320"
#elif defined(JO_CLOCK_FIX)
# define BT_MODE "352 FIX2"
#else
# define BT_MODE "352"
#endif

#define COVER_BUF   ((unsigned char *)0x00200000u)  /* low work RAM, unused by this program */
#define COVER_SIZE  (0x400u + 512u * 256u)
#define ICON_W      96                              /* the cover drawn at this size (multiple of 8) */
#define ICON_H      128
#define ROWS        18
#define REST_FRAMES 15                              /* fetch the cover once the cursor rests */
#define CR1         (*(volatile unsigned short *)0x25890018u)

static jo_color     icon[ICON_W * ICON_H];
static jo_img       icon_img = { ICON_W, ICON_H, icon };
static int          icon_id = -1;
static int          level, categories, category, games, cursor, top;
static int          rest = -1, cover_wh, real_drive;
static char         status[48];

static void set_status(const char *s)
{
    int i;

    for (i = 0; i < 47 && s[i]; i++)
        status[i] = s[i];
    for (; i < 47; i++)
        status[i] = ' ';
    status[47] = 0;
}

/* a name cut to n characters (jo_printf has no %.Ns) */
static const char *cut(const char *s, int n)
{
    static char buf[40];
    int i;

    for (i = 0; i < n && s[i]; i++)
        buf[i] = s[i];
    buf[i] = 0;
    return buf;
}

static void blank_icon(void)
{
    int i;

    for (i = 0; i < ICON_W * ICON_H; i++)
        icon[i] = JO_COLOR_RGB(40, 40, 48);
    jo_sprite_replace(&icon_img, icon_id);
}

/* the cover (palette B,G,R,0 + 8-bit pixels), stretched to ICON_W x ICON_H */
static void show_cover(void)
{
    int w, h, x, y;
    const unsigned char *pal = COVER_BUF, *pix = COVER_BUF + 0x400;

    cover_wh = saroo_game_cover(cursor, COVER_BUF, COVER_SIZE);
    if (cover_wh <= 0)
    {
        blank_icon();
        return;
    }
    w = cover_wh >> 16;
    h = cover_wh & 0xFFFF;
    for (y = 0; y < ICON_H; y++)
        for (x = 0; x < ICON_W; x++)
        {
            const unsigned char *c = pal + 4 * pix[(y * h / ICON_H) * w + x * w / ICON_W];

            icon[y * ICON_W + x] = JO_COLOR_RGB(c[2], c[1], c[0]);
        }
    jo_sprite_replace(&icon_img, icon_id);
}

static void list(void)
{
    games = saroo_list_games(category);
    cursor = top = 0;
    rest = 0;
    saroo_logf("BootTest: category %d: %d games\n", category, games);
    jo_clear_screen();
}

static void draw(void)
{
    int i;

    jo_printf(1, 1, "BOOTTEST 1.1 %s  API LEVEL %d   ", BT_MODE, level);
    if (level < 2)
    {
        jo_printf(1, 3, "NEEDS A SAROO WITH API LEVEL 2");
        return;
    }
    if (real_drive)
    {
        jo_printf(1, 3, "CONSOLE'S OWN CD DRIVE SELECTED      ");
        jo_printf(1, 4, "CD STATUS %02X (B: BACK TO THE SAROO)  ", (CR1 >> 8) & 0x0F);
        jo_printf(1, 26, "%s", status);
        return;
    }
    if (categories > 0)
        jo_printf(1, 2, "CATEGORY %d/%d %-20s", category + 1, categories, cut(saroo_category_name(category), 20));
    else
        jo_printf(1, 2, "ALL GAMES                       ");
    for (i = 0; i < ROWS; i++)
    {
        int g = top + i;

        if (g < games)
            jo_printf_with_color(1, 4 + i, g == cursor ? JO_COLOR_INDEX_Yellow : JO_COLOR_INDEX_White,
                                 "%s %-24s", g == cursor ? ">" : " ", cut(saroo_game_name(g), 24));
        else
            jo_printf(1, 4 + i, "                          ");
    }
    jo_printf(1, 23, "%d GAMES  COVER %dX%d          ", games, cover_wh > 0 ? cover_wh >> 16 : 0, cover_wh > 0 ? cover_wh & 0xFFFF : 0);
    jo_printf(1, 24, "A:BOOT  B:REAL CD DRIVE  L/R:CATEGORY");
    jo_printf(1, 26, "%s", status);
    if (cover_wh > 0)
        jo_sprite_draw3D(icon_id, 100, -10, 500);
}

static void step(void)
{
    if (level < 2)
        return;
    if (jo_is_pad1_key_down(JO_KEY_B))
    {
        if (!real_drive)
        {
            saroo_logf("BootTest: switching to the console's CD drive\n");
            saroo_cd_select(1);
            real_drive = 1;
            set_status("REAL DRIVE ON: NO DISK CALLS");
        }
        else
        {
            int n, f;
            unsigned int w;

            saroo_cd_select(0);
            real_drive = 0;
            n = saroo_list_games(category);
            f = saroo_read_file("/SAROO/saroocfg.txt", 0, 4, &w);
            saroo_logf("BootTest: back to the SAROO drive: list %d games, file read %d\n", n, f);
            set_status(n == games && f == 4 ? "BACK ON THE SAROO: LIST + FILE OK" : "BACK ON THE SAROO: CHECK FAILED");
            rest = 0;
        }
        jo_clear_screen();
        return;
    }
    if (real_drive)
        return;
    if (jo_is_pad1_key_down(JO_KEY_DOWN) && cursor + 1 < games)
    {
        if (++cursor >= top + ROWS)
            ++top;
        rest = 0;
    }
    if (jo_is_pad1_key_down(JO_KEY_UP) && cursor > 0)
    {
        if (--cursor < top)
            --top;
        rest = 0;
    }
    if (categories > 1 && jo_is_pad1_key_down(JO_KEY_R))
    {
        category = (category + 1) % categories;
        list();
    }
    if (categories > 1 && jo_is_pad1_key_down(JO_KEY_L))
    {
        category = (category + categories - 1) % categories;
        list();
    }
    if (rest >= 0 && ++rest >= REST_FRAMES)
    {
        rest = -1;
        show_cover();
    }
    if (jo_is_pad1_key_down(JO_KEY_A) && games > 0)
    {
        saroo_logf("BootTest: booting category %d game %d: %s\n", category, cursor, saroo_game_name(cursor));
        jo_printf(1, 26, "BOOTING...                              ");
        saroo_boot_game(category, cursor);
        set_status("BOOT FAILED: NO LEVEL 2");
    }
}

void jo_main(void)
{
    jo_core_init(JO_COLOR_Black);
    icon_id = jo_sprite_add(&icon_img);
    blank_icon();
    level = saroo_api_level();
    set_status("");
    if (level >= 2)
    {
        categories = saroo_category_count();
        saroo_logf("BootTest 1.1 (%s): API level %d, %d categories\n", BT_MODE, level, categories);
        list();
    }
    jo_core_add_callback(step);
    jo_core_add_callback(draw);
    jo_core_run();
}
