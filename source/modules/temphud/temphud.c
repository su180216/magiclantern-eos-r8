/* temphud - R8 1.5.0 persistent temperature HUD (menu toggleable).
 * v3: default bottom-left moved lower (y=432); pixel fine-tune Y offset menu item;
 *     tighter line pitch so minimum y=442 stays inside 480px screen; fixed layout choice order.
 * 0 ROM patches, 0 MMU pages. Erases ONLY its own rect with COLOR_EMPTY.
 */
#include <module.h>
#include <dryos.h>
#include <menu.h>
#include <config.h>
#include <bmp.h>
#include <property.h>
#include <propvalues.h>
#include <stdio.h>
#include <string.h>

static const int th_lim16[6] = { 1552, 1552, 1552, 1352, 1092, 1268 };

static CONFIG_INT("temphud.enabled", th_enabled, 1);
static CONFIG_INT("temphud.mode", th_mode, 1);       /* 0 CMOS+limit, 1 CMOS+6ch(default), 2 6ch inline */
static CONFIG_INT("temphud.pos", th_pos, 4);         /* 0 TL, 1 TR, 2 BL, 3 BR, 4 Above Q magnifier(default) */
static CONFIG_INT("temphud.y_off", th_y_off, 0);     /* -100..+30 px live fine-tune */
static CONFIG_INT("temphud.rec_only", th_rec_only, 0);

static uint32_t th_prop_tick = 0;
static int th_rec_v33 = -1, th_rec_v02 = -1;
static int th_drawn = 0;
static int th_ox = 0, th_oy = 0, th_ow = 0, th_oh = 0;

#define TH_DISP_ON()      (*(volatile int *)0x1034C)
#define TH_FONT_SMALL(c)  FONT_DYN(0, (c), COLOR_EMPTY)
#define TH_FONT_MED(c)    FONT_DYN(2, (c), COLOR_EMPTY)

static void th_erase(void)
{
    if (!th_drawn) return;
    BMP_LOCK(
        bmp_fill(COLOR_EMPTY, th_ox, th_oy, th_ow, th_oh);
    );
    ml_refresh_display_needed = 1;
    th_drawn = 0;
}

static int th_is_rec(void)
{
    if (th_rec_v33 >= 0) return (th_rec_v33 != 0);
    if (th_rec_v02 >= 0) return (th_rec_v02 != 0);
    return (__recording_custom > 0);
}

static void th_draw_once(void)
{
    int16_t r16[6];
    int tc[6];
    for (int i = 0; i < 6; i++)
    {
        r16[i] = *(volatile int16_t *)(0xEC474u + 2u * (uint32_t)i);
        tc[i] = (int)(r16[i] >> 4);
    }

    int valid = 1;
    for (int i = 0; i < 6; i++)
        if (tc[i] < -30 || tc[i] > 150) valid = 0;
    if (!valid) return;

    int min_margin16 = 99999;
    for (int i = 0; i < 6; i++)
    {
        int m = th_lim16[i] - (int)r16[i];
        if (m < min_margin16) min_margin16 = m;
    }
    int min_mc = min_margin16 >> 4;

    int cmos_c = tc[3];
    int cmos_col = COLOR_WHITE;
    if (cmos_c >= 79) cmos_col = COLOR_RED;
    else if (cmos_c >= 72) cmos_col = COLOR_YELLOW;

    int mode = th_mode;
    if (mode < 0 || mode > 2) mode = 1;
    int pos = th_pos;
    if (pos < 0 || pos > 4) pos = 4;

    /* pos=4: directly above 28mm focal length text (measured on live screen: 28mm at BMP x=574..626, y=350..369;
     * icon above at y<=280, magnifier box right at x=626..705 y=366..420). Safe clear band is y=292..347. */
    int ox, base_oy;
    if (pos == 4) { ox = 520; base_oy = 296; }
    else
    {
        ox = (pos == 1 || pos == 3) ? 548 : 8;
        base_oy = (pos == 2 || pos == 3) ? 432 : 24;
    }
    int oy = base_oy + th_y_off;
    if (oy < 6) oy = 6;
    if (oy > 442) oy = 442; /* 442 + 37 = 479 <= 480 screen bottom */

    int ow = (pos == 4) ? 170 : 168, oh = (pos == 4) ? 38 : 37;
    if (th_drawn && (ox != th_ox || oy != th_oy || ow != th_ow || oh != th_oh))
    {
        BMP_LOCK(bmp_fill(COLOR_EMPTY, th_ox, th_oy, th_ow, th_oh));
    }

    BMP_LOCK(
        bmp_fill(COLOR_EMPTY, ox, oy, ow, oh);
        if (mode == 0)
        {
            bmp_printf(TH_FONT_MED(cmos_col), ox, oy, "CMOS:%dC", cmos_c);
            bmp_printf(TH_FONT_SMALL(COLOR_WHITE), ox, oy + (pos == 4 ? 20 : 21), "Lim:+%dC", min_mc);
        }
        else if (mode == 1)
        {
            bmp_printf(TH_FONT_MED(cmos_col), ox, oy, "CMOS:%dC", cmos_c);
            bmp_printf(TH_FONT_SMALL(COLOR_WHITE), ox, oy + (pos == 4 ? 20 : 21), "T:%d %d %d %d %d %d",
                       tc[0], tc[1], tc[2], tc[3], tc[4], tc[5]);
        }
        else
        {
            bmp_printf(TH_FONT_SMALL(cmos_col), ox, oy, "T:%d %d %d %d %d %d",
                       tc[0], tc[1], tc[2], tc[3], tc[4], tc[5]);
        }
    );
    ml_refresh_display_needed = 1;

    th_ox = ox; th_oy = oy; th_ow = ow; th_oh = oh;
    th_drawn = 1;
}

static void th_task_main(void *unused)
{
    (void)unused;
    msleep(4000);

    for (;;)
    {
        uint32_t now = get_ms_clock();
        if ((int32_t)(now - th_prop_tick) >= 500)
        {
            int v = -1;
            th_rec_v33 = prop_read_int(PROP_MVR_REC_START, &v) ? v : -1;
            v = -1;
            th_rec_v02 = prop_read_int(PROP_MVR_REC, &v) ? v : -1;
            th_prop_tick = now;
        }

        int want = th_enabled && TH_DISP_ON() && !gui_menu_shown();
        if (want && th_rec_only && !th_is_rec()) want = 0;

        if (want)
        {
            th_draw_once();
            msleep(300);
        }
        else
        {
            th_erase();
            msleep(150);
        }
    }
}

static struct menu_entry temphud_sub_menu[] =
{
    {
        .name = "Temp HUD enable",
        .priv = &th_enabled,
        .max = 1,
        .choices = CHOICES("OFF", "ON"),
        .help = "Keep temperature on screen during recording. CMOS is the sensor temperature.",
        .help2 = "Default bottom-left position moved lower to avoid Canon UI elements.",
    },
    {
        .name = "Temp layout",
        .priv = &th_mode,
        .max = 2,
        .choices = CHOICES("CMOS + limit", "CMOS + 6ch", "6ch inline"),
        .help = "CMOS+limit shows sensor temp and margin to trip limit. 6ch shows all 6 sensors.",
        .help2 = "T order: 1SH 2RLS 3GRIP 4CMOS 5LCD 6DRAM. CMOS yellow >=72C, red >=79C.",
    },
    {
        .name = "Temp position",
        .priv = &th_pos,
        .max = 4,
        .choices = CHOICES("Top-left", "Top-right", "Bottom-left", "Bottom-right", "Above focal"),
        .help = "Screen position for temperature. Above focal puts it directly above the bottom-right 28mm focal length text.",
        .help2 = "Above focal sits in the clear band right above 28mm and below the upper icon, not covering either.",
    },
    {
        .name = "Temp Y fine tune",
        .priv = &th_y_off,
        .min = -100,
        .max = 30,
        .unit = UNIT_DEC,
        .help = "Move temperature up (negative) or down (positive) in pixels. Close menu to see effect.",
        .help2 = "Bottom-left is already lowered by default; adjust this value until nothing overlaps.",
    },
    {
        .name = "Temp only while REC",
        .priv = &th_rec_only,
        .max = 1,
        .choices = CHOICES("Always show", "REC only"),
        .help = "Show temperature all the time or only while the red REC light is on.",
    },
    MENU_EOL,
};

static struct menu_entry temphud_menu[] =
{

    {
        .name = "Temp HUD",
        .select = menu_open_submenu,
        .children = temphud_sub_menu,
        .help = "On-screen temperature display settings. Press SET to open sub-menu.",
        .help2 = "Shows Canon sensor temperature without cluttering the viewfinder.",
    },
};

static unsigned int temphud_init(void)
{
    menu_add("Movie", temphud_menu, COUNT(temphud_menu));
    task_create("temphud_task", 0x1c, 0x4000, th_task_main, 0);
    return 0;
}

static unsigned int temphud_deinit(void)
{
    th_enabled = 0;
    th_erase();
    return 0;
}

MODULE_INFO_START()
    MODULE_INIT(temphud_init)
    MODULE_DEINIT(temphud_deinit)
MODULE_INFO_END()

MODULE_CONFIGS_START()
    MODULE_CONFIG(th_enabled)
    MODULE_CONFIG(th_mode)
    MODULE_CONFIG(th_pos)
    MODULE_CONFIG(th_y_off)
    MODULE_CONFIG(th_rec_only)
MODULE_CONFIGS_END()
