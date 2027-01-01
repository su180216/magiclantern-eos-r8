/** batt_v — LP-E17 Battery Percentage (0-100%) for Canon EOS R8
 *
 * Verified on R8 hardware: PROP_BATTERY_REPORT 96-byte blob:
 *   r8_batt_rpt[1] & 0xFF        = battery percentage (0..100)
 *   (r8_batt_rpt[1] >> 8) & 0xFF = recharge performance / health (0..3)
 *   battery_level_bars           = Canon native bar level
 *
 * v3: use the SAME live source as Magic Lantern's own UI battery icon:
 *     battery_level_bars (PROP_BATTERY_POWER).  R8 reports only coarse bars
 *     (2=full, 1=half, 0=low); the exact-percent PROP_BATTERY_REPORT does not
 *     refresh during a session on R8.  So bars drive the display (100/30/5%,
 *     identical to src/lens.c batt_update), while an unfiltered report poll is
 *     kept only to refine the number if the camera ever sends a fresh report.
 *     Draw white transparent text (no black box) preceded by white battery icon.
 */

#include <module.h>
#include <dryos.h>
#include <bmp.h>
#include <menu.h>
#include <config.h>
#include <property.h>
#include <stdio.h>
#include <fio-ml.h>

extern volatile int r8_batt_check;
extern volatile uint32_t r8_batt_rpt[8];
extern volatile uint32_t r8_batt_rpt_len;

static CONFIG_INT("batt_v.enabled", batt_v_enabled, 1);
static CONFIG_INT("batt_v.pos", batt_v_pos, 0);       /* 0=TR 1=TL 2=BR 3=BL */
static CONFIG_INT("batt_v.raw", batt_v_show_raw, 0);

#define BATT_FONT FONT_DYN(0, COLOR_WHITE, COLOR_EMPTY)

static int batt_last_drawn = 0;
static int batt_last_x = 0, batt_last_y = 0, batt_last_w = 0, batt_last_h = 0;
static void batt_poll_task(void *unused)
{
    (void)unused;
    msleep(5000);
    for (;;)
    {
        int x = 31;
        prop_request_change_unfiltered(PROP_BATTERY_REPORT, &x, 1);
        msleep(10000);
    }
}

static int batt_pct(void)
{
    int bars = (int)battery_level_bars;
    /* identical mapping to Magic Lantern's own UI battery icon (src/lens.c) */
    int approx = (bars == 0) ? 5 : (bars == 1) ? 30 : 100;
    if (r8_batt_rpt_len >= 8)
    {
        int p = (int)(r8_batt_rpt[1] & 0xFFu);
        if (p >= 0 && p <= 100)
        {
            /* reject stale boot-time 100% when the live bar says not full */
            if (bars == 0 && p > 20) return approx;
            if (bars == 1 && p > 60) return approx;
            return p;
        }
    }
    return approx;
}

static int batt_health(void)
{
    if (r8_batt_rpt_len >= 8)
        return (int)((r8_batt_rpt[1] >> 8) & 0xFFu);
    return -1;
}

static void batt_v_erase(void)
{
    if (!batt_last_drawn) return;
    BMP_LOCK(
        bmp_fill(COLOR_EMPTY, batt_last_x, batt_last_y, batt_last_w, batt_last_h);
    );
    ml_refresh_display_needed = 1;
    batt_last_drawn = 0;
}

static void batt_draw_icon(int x, int y, int pct)
{
    const int bw = 26;
    const int bh = 13;
    const int brd = 2;

    /* outer body outline + terminal nub */
    bmp_fill(COLOR_WHITE, x, y, bw, bh);
    bmp_fill(COLOR_EMPTY, x + brd, y + brd, bw - 2 * brd, bh - 2 * brd);
    bmp_fill(COLOR_WHITE, x + bw, y + (bh - 7) / 2, 3, 7);

    /* inner fill proportional to percentage (1px inner margin) */
    int p = pct;
    if (p < 0) p = 0;
    if (p > 100) p = 100;
    int iw = bw - 2 * brd - 2;
    int ih = bh - 2 * brd - 2;
    int fw = (iw * p) / 100;
    if (p > 0 && fw < 1) fw = 1;
    if (fw > 0)
        bmp_fill(COLOR_WHITE, x + brd + 1, y + brd + 1, fw, ih);
}

static unsigned int batt_v_draw_cbr(unsigned int ctx)
{
    (void)ctx;


    if (!batt_v_enabled || gui_menu_shown())
    {
        batt_v_erase();
        return 0;
    }

    int pct = batt_pct();
    int bars = (int)battery_level_bars;

    int x = 620, y = 8;
    switch (batt_v_pos)
    {
        case 1: x = 12;  y = 8;   break; /* Top-Left */
        case 2: x = 620; y = 452; break; /* Bottom-Right */
        case 3: x = 12;  y = 452; break; /* Bottom-Left */
        default: x = 620; y = 8;  break; /* Top-Right */
    }

    int w = batt_v_show_raw ? 240 : 72;
    int h = 16;
    if (batt_last_drawn && (x != batt_last_x || y != batt_last_y || w != batt_last_w || h != batt_last_h))
        batt_v_erase();

    BMP_LOCK(
        bmp_fill(COLOR_EMPTY, x, y, w, h);
        if (batt_v_show_raw)
        {
            bmp_printf(BATT_FONT, x, y, "%d%% B:%d R1:%x", pct, bars, (unsigned)r8_batt_rpt[1]);
        }
        else
        {
            batt_draw_icon(x, y + 1, pct >= 0 ? pct : bars * 25);
            int tx = x + 33;
            if (pct >= 0)
                bmp_printf(BATT_FONT, tx, y + 1, "%d%%", pct);
            else
                bmp_printf(BATT_FONT, tx, y + 1, "B%d", bars);
        }
    );
    ml_refresh_display_needed = 1;

    batt_last_x = x; batt_last_y = y; batt_last_w = w; batt_last_h = h;
    batt_last_drawn = 1;
    return 0;
}

static MENU_UPDATE_FUNC(batt_v_update)
{
    int pct = batt_pct();
    if (pct >= 0)
        MENU_SET_VALUE("%d%%", pct);
    else
        MENU_SET_VALUE("Bars %d", (int)battery_level_bars);
}

static struct menu_entry batt_v_sub_menu[] = {
    {
        .name = "Position",
        .priv = &batt_v_pos,
        .max  = 3,
        .choices = (const char *[]) {"Top-Right", "Top-Left", "Bottom-Right", "Bottom-Left"},
        .help = "Corner of LiveView where battery % is drawn.",
    },
    {
        .name = "Debug Hex",
        .priv = &batt_v_show_raw,
        .max  = 1,
        .choices = (const char *[]) {"OFF", "ON"},
        .help = "Show raw PROP_BATTERY_REPORT debug values.",
    },
    MENU_EOL
};

static struct menu_entry batt_v_menu[] = {
    {
        .name = "Battery % (LP-E17)",
        .priv = &batt_v_enabled,
        .max  = 1,
        .choices = (const char *[]) {"OFF", "ON"},
        .update = batt_v_update,
        .children = batt_v_sub_menu,
        .help = "Show exact LP-E17 battery % on LiveView. Press Q for options.",
    },
};

static unsigned int batt_v_init(void)
{
    menu_add("Overlay", batt_v_menu, COUNT(batt_v_menu));
    task_create("batt_poll", 0x1c, 0x2000, batt_poll_task, 0);
    return 0;
}

static unsigned int batt_v_deinit(void)
{
    batt_v_erase();
    return 0;
}

MODULE_INFO_START()
    MODULE_INIT(batt_v_init)
    MODULE_DEINIT(batt_v_deinit)
MODULE_INFO_END()

MODULE_CONFIGS_START()
    MODULE_CONFIG(batt_v_enabled)
    MODULE_CONFIG(batt_v_pos)
    MODULE_CONFIG(batt_v_show_raw)
MODULE_CONFIGS_END()

MODULE_CBRS_START()
    MODULE_CBR(CBR_SECONDS_CLOCK, batt_v_draw_cbr, 0)
MODULE_CBRS_END()

