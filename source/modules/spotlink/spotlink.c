/* spotlink - test whether the R8 hidden CFN property 0x80040079 enables
 * AF-point-linked spot metering.
 *
 * The hidden ATest command ATest_CFNAFFSpotMeter takes a pointer to an int
 * and requests the 2-byte CFN property 0x80040079.  This tiny module only
 * exposes an OFF/ON switch and reads the property back to confirm.
 */
#include <dryos.h>
#include <module.h>
#include <menu.h>
#include <config.h>
#include <notify_box.h>
#include <property.h>
#include <fio-ml.h>
#include <stdio.h>
#include <stdint.h>

#define SPOTLINK_PROP 0x80040079u

/* Direct Thumb entry of ROM ATest_CFNAFFSpotMeter (R8 firmware 1.5.0).
 * call("ATest_CFNAFFSpotMeter", ...) returns -1 because the name is not in
 * ML's callable-name table, so call the firmware handler directly. */
typedef int (*spot_af_test_fn)(int *want);
#define ATEST_CFNAFFSPOTMETER ((spot_af_test_fn)(0xE0701580u | 1u))

static int spot_on = 0;
_CONFIG_VAR("spotlink.on", 0, spot_on, 0, NULL);

static const char *spot_choices[] = { "OFF", "ON" };

static void spot_log(const char *tag, int want, int rv, int rd0, int v0, int rd1, int v1)
{
    char b[160];
    int n = snprintf(b, sizeof(b), "%s want=%d rv=%d rd0=%d v0=%d rd1=%d v1=%d\n",
                     tag, want, rv, rd0, v0, rd1, v1);
    if (n <= 0) return;
    FILE *f = FIO_CreateFile("ML/LOGS/SPOTLINK.LOG");
    if (f)
    {
        FIO_WriteFile(f, b, n);
        FIO_CloseFile(f);
    }
}

static int spot_apply(int want, int show_box)
{
    int arg = want;
    int rv = ATEST_CFNAFFSPOTMETER(&arg);
    msleep(120);

    int v0 = -1, v1 = -1;
    int rd0 = prop_read_int(SPOTLINK_PROP, &v0);
    msleep(250);
    int rd1 = prop_read_int(SPOTLINK_PROP, &v1);

    /*
     * prop_read_int() returns 1 on success and 0 on failure (see
     * src/property.c).  The first version of this module tested rd == 0 and
     * therefore reported failure even when the property had been applied.
     * Also wait a little longer: the CFN change goes through PropMgr.
     */
    int ok = (rd1 != 0 && v1 == want);

    if (show_box)
    {
        if (ok)
            NotifyBox(2500, want ? "Spot link ON\nCFN=%d" : "Spot link OFF\nCFN=%d", v1);
        else
            NotifyBox(3200, "Spot link failed\nwant=%d got=%d", want, v1);
    }

    spot_log(show_box ? "toggle" : "apply", want, rv, rd0, v0, rd1, v1);
    return ok ? 0 : -1;
}

static void spot_toggle(void *priv, int delta)
{
    (void)priv;
    if (delta == 0)
        return;

    int want = spot_on ? 0 : 1;
    if (spot_apply(want, 1) == 0)
        spot_on = want;
}

static struct menu_entry spot_sub[] =
{
    {
        .name = "Link spot to AF point",
        .priv = &spot_on,
        .choices = spot_choices,
        .min = 0,
        .max = 1,
        .select = spot_toggle,
        .help = "ON: spot metering follows the selected AF point. OFF: stock center spot. Saved automatically.",
    },
    MENU_EOL
};

static struct menu_entry spot_outer[] =
{
    {
        .name = "Spot link AF",
        .help = "Test hidden CFN 0x80040079: make spot metering follow the selected AF point instead of staying at center.",
        .children = spot_sub,
        .select = menu_open_submenu,
        .submenu_width = 420,
    }
};

static unsigned int spot_init(void)
{
    menu_add("Expo", spot_outer, 1);

    int want = spot_on ? 1 : 0;
    int arg = want;
    int rv = ATEST_CFNAFFSPOTMETER(&arg);
    msleep(120);

    int v0 = -1, v1 = -1;
    int rd0 = prop_read_int(SPOTLINK_PROP, &v0);
    msleep(250);
    int rd1 = prop_read_int(SPOTLINK_PROP, &v1);
    spot_on = (rd1 != 0) ? (v1 ? 1 : 0) : 0;
    spot_log("init", want, rv, rd0, v0, rd1, v1);
    return 0;
}

static unsigned int spot_deinit(void)
{
    int zero = 0;
    ATEST_CFNAFFSPOTMETER(&zero);
    return 0;
}

MODULE_INFO_START()
    MODULE_INIT(spot_init)
    MODULE_DEINIT(spot_deinit)
MODULE_INFO_END()

MODULE_CONFIGS_START()
    MODULE_CONFIG(spot_on)
MODULE_CONFIGS_END()
