/* hdmidual - Allow card recording while R8 "camera + external monitor" mode is active.
 *
 * Port of the R6 Magic Lantern "REC with HDMI + screen" idea to Canon EOS R8 1.5.0.
 * Canon blocks card recording whenever the dual-output flag (GUI parameter 0xC5) is 1.
 * Only the three recording admission paths are forced to the non-dual branch; all
 * display / GUI / power-save readers of that flag remain untouched, so both screens
 * stay on while the camera records normally to the card.
 *
 * Patch sites (all verified against stock 1.5.0 ROM before writing):
 *   0xE052C700  IsAvailMovieRecTime        BL param-getter -> movs r0,#0; nop
 *   0xE052DFBC  IsEnableHDMIDualProhibitREC BL param-getter -> movs r0,#0; nop
 *   0xE04535D4  BeginMovieRecSequenceReplyLvDrivingMode BL param-getter -> movs r0,#0; nop
 *
 * Default OFF. OFF restores the original ROM words. Never toggles while RECORDING.
 */
#include <dryos.h>
#include <module.h>
#include <menu.h>
#include <config.h>
#include <patch.h>
#include <notify_box.h>
#include <propvalues.h>
#include <stdint.h>
#include <string.h>

extern int mmu_reserve_pages_for_patches(const struct patch *patches, uint32_t count);

#define HD_P1_ADDR 0xE052C248u
#define HD_P1_ORIG 0xFA7BF30Cu
#define HD_P2_ADDR 0xE052DAF6u
#define HD_P2_ORIG 0xFE24F30Au
#define HD_P3_ADDR 0xE046E46Cu
#define HD_P3_ORIG 0xF969F3CAu
#define HD_PATCH_WORD 0xBF002000u   /* movs r0, #0 ; nop */

static int hd_enabled = 0;
_CONFIG_VAR("hdmidual.enabled", 0, hd_enabled, 0, NULL);
static int hd_installed = 0;

static const char *hd_choices[] = { "OFF", "ON" };

static int hd_orig_ok(void)
{
    const volatile uint32_t *p1 = (const volatile uint32_t *)(uintptr_t)HD_P1_ADDR;
    const volatile uint32_t *p2 = (const volatile uint32_t *)(uintptr_t)HD_P2_ADDR;
    const volatile uint32_t *p3 = (const volatile uint32_t *)(uintptr_t)HD_P3_ADDR;
    return (*p1 == HD_P1_ORIG) && (*p2 == HD_P2_ORIG) && (*p3 == HD_P3_ORIG);
}

static int hd_patch_apply(void)
{
    struct patch ps[3];
    int rc;

    if (hd_installed)
        return 0;
    if (!hd_orig_ok())
    {
        NotifyBox(4000, "ROM check failed; not enabled");
        return -1;
    }

    memset(ps, 0, sizeof(ps));
    ps[0].addr = (uint8_t *)(uintptr_t)HD_P1_ADDR;
    ps[0].old_value = HD_P1_ORIG;
    ps[0].new_value = HD_PATCH_WORD;
    ps[0].size = 4;
    ps[0].description = "hdmidual rec-time gate";
    ps[0].is_instruction = 1;
    ps[0].keep_rom_memtype = 1;

    ps[1].addr = (uint8_t *)(uintptr_t)HD_P2_ADDR;
    ps[1].old_value = HD_P2_ORIG;
    ps[1].new_value = HD_PATCH_WORD;
    ps[1].size = 4;
    ps[1].description = "hdmidual dual-prohibit gate";
    ps[1].is_instruction = 1;
    ps[1].keep_rom_memtype = 1;

    ps[2].addr = (uint8_t *)(uintptr_t)HD_P3_ADDR;
    ps[2].old_value = HD_P3_ORIG;
    ps[2].new_value = HD_PATCH_WORD;
    ps[2].size = 4;
    ps[2].description = "hdmidual record target gate";
    ps[2].is_instruction = 1;
    ps[2].keep_rom_memtype = 1;

    rc = mmu_reserve_pages_for_patches(ps, 3);
    if (rc != 0)
    {
        NotifyBox(4000, "No patch memory; not enabled");
        return -2;
    }

    rc = apply_patches(ps, 3);
    if (rc != E_PATCH_OK)
    {
        unpatch_memory((uintptr_t)HD_P1_ADDR);
        unpatch_memory((uintptr_t)HD_P2_ADDR);
        unpatch_memory((uintptr_t)HD_P3_ADDR);
        NotifyBox(4000, "Patch failed; restored");
        return -3;
    }

    hd_installed = 1;
    return 0;
}

static void hd_patch_remove(void)
{
    if (!hd_installed)
        return;
    unpatch_memory((uintptr_t)HD_P1_ADDR);
    unpatch_memory((uintptr_t)HD_P2_ADDR);
    unpatch_memory((uintptr_t)HD_P3_ADDR);
    hd_installed = 0;
}

static void hd_enable_select(void *priv, int delta)
{
    (void)priv;
    if (delta == 0)
        return;

    if (hd_enabled)
    {
        if (RECORDING)
        {
            NotifyBox(2500, "Stop recording before enabling");
            return;
        }
        hd_patch_remove();
        hd_enabled = 0;
    }
    else
    {
        if (RECORDING)
        {
            NotifyBox(2500, "Stop recording before enabling");
            return;
        }
        if (hd_patch_apply() == 0)
            hd_enabled = 1;
    }
}

static struct menu_entry hd_sub[] =
{
    {
        .name = "Enable dual-screen recording",
        .priv = &hd_enabled,
        .choices = hd_choices,
        .min = 0,
        .max = 1,
        .select = hd_enable_select,
        .help = "ON: card recording works in camera+external monitor mode. Stop recording before changing. Saved automatically.",
    },
    MENU_EOL
};

static struct menu_entry hd_outer[] =
{
    {
        .name = "HDMI Dual Recording",
        .help = "Allow recording to the card while the camera screen and an external HDMI monitor both stay on. Off restores stock behavior.",
        .children = hd_sub,
        .select = menu_open_submenu,
        .submenu_width = 420,
    }
};

static unsigned int hd_init(void)
{
    menu_add("Movie", hd_outer, 1);

    if (hd_enabled)
    {
        if (hd_patch_apply() != 0)
        {
            hd_enabled = 0;
            hd_installed = 0;
        }
    }
    return 0;
}

static unsigned int hd_exit(void)
{
    if (hd_installed)
        hd_patch_remove();
    return 0;
}

MODULE_INFO_START()
    MODULE_INIT(hd_init)
    MODULE_DEINIT(hd_exit)
MODULE_INFO_END()

MODULE_CONFIGS_START()
    MODULE_CONFIG(hd_enabled)
MODULE_CONFIGS_END()
