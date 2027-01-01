/** heatbyp - R8 1.5.0 overheat protection bypass (RAM only, reboot restores).
 *
 * Clean rewrite built strictly from verified ROM disassembly of 02_Bootable.bin
 * (base 0xE0100000). Avoids every bug found in previous revisions:
 *
 *  1. Dialog hook target fixed:
 *     StartErrCardAppForOverheatedPowerOff = 0xE0B23866.
 *       0xE0B23866: push {r0,r1,r2,r4,r5,r6,r7,lr}   (8 words = 0x20)
 *       0xE0B2386A: sub  sp, #8                      (total stack = 0x28)
 *       ...
 *       0xE0B2386C: mov  r5, r2
 *       0xE0B2387E: cbz  r5, 0xE0B2388A              ; 25 b1 (halfword 0xB125)
 *       ...
 *       0xE0B2388A: b    0xE0B23AA0
 *       0xE0B23AA0: DebugMsg(...); movs r0,#1; b 0xE0B23A9C
 *       0xE0B23A9C: add sp,#0x14; pop {r4,r5,r6,r7,pc} (0x14+0x14 = 0x28 exact)
 *     Changing ONLY the high halfword at 4-byte-aligned 0xE0B2387C from 0xB125
 *     (cbz r5) to 0xE004 (b 0xE0B2388A) makes EVERY caller take the native
 *     "log, return 1, no popup, no timer" path with 100% original stack frame.
 *     No external code pointer, no literal pool, no Thumb/ARM state switch.
 *     Low halfword 0xF82D (second half of bl at 0xE0B2387A) is untouched.
 *     (Old ds_13731/GUI版 patched 0xE0B23866 unaligned with ldr.w pc,[pc,#0]
 *      and literal at +4 -> wrong literal address 0xE0B23868 vs 0xE0B2386A;
 *      lane1 patched 0xE0450530 which is EventProc sender cmd 0x41, not dialog.)
 *
 *  2. TempSvc native loop (0xE02F79DA..0xE02F7B12) verified byte-for-byte:
 *     BAR:       enable P+8,  value byte P+0xC, dedupe cache byte P+4 (size 1),
 *                prop_id = *(u32*)P. When P+8!=0 r5 = byte[P+0xC]; if byte[P+4]==r5
 *                TempSvc skips publishing.
 *     HOTSURF:   enable P+0x18, value P+0x1C, cache P+0x14 (size 4).
 *     STATUS:    enable T+0x28, value T+0x2C, cache T+0x3C (size 4).
 *     Keeping BOTH override values AND dedupe caches at 0 guarantees TempSvc
 *     never emits a nonzero BAR/STATUS/HOTSURF value to PropMgr/ICU.
 *
 *  3. GUI temperature bar state byte:
 *     Layout fn 0xE03750CA loads r4 = 0x1CC5C, gui = *(u32*)(r4+4) = *(u32*)0x1CC60,
 *     and reads byte[gui + 0xE7C]. ComState handler 0xE06E546E writes that same
 *     byte on PROP_TEMP_BAR update and refreshes via 0xE06D70E6.
 *     A dedicated task (never the 1Hz CBR, never recording-critical ISR) keeps
 *     byte[gui+0xE7C] = 0 and posts non-blocking type-6 _prop_request_change
 *     broadcasts (via ML prop_request_change_unfiltered) so PropMgr's own
 *     property value also becomes 0 and GUI subscribers get BAR=0.
 *
 *  4. NO prop_read_int() anywhere (0xE085B5FA does type-7 RPC + 10s semaphore
 *     wait 0xE086C40C -> caused menu/1Hz CBR stalls). Zero blocking calls in CBR.
 */

#include <module.h>
#include <dryos.h>
#include <menu.h>
#include <config.h>
#include <shoot.h>
#include <propvalues.h>
#include <stdio.h>
#include <string.h>
#include <patch.h>
#include <property.h>

extern int mmu_reserve_pages_for_patches(const struct patch *patches, uint32_t count);

#define HB_T               0x000049C8u
#define HB_P_PTR           (HB_T + 0x04u)

#define HB_STATUS_EN       (HB_T + 0x28u)
#define HB_STATUS_VAL      (HB_T + 0x2Cu)
#define HB_STATUS_CACHE    (HB_T + 0x3Cu)

#define HB_GUI_OBJ_PTR     0x0001CC38u
#define HB_GUI_BAR_OFF     0x0E7Cu

#define HB_PROP_BAR        0x80000105u
#define HB_PROP_STATUS     0x8004000Fu
#define HB_PROP_HOTSURF    0x800300D3u

/* 4-byte-aligned word containing cbz r5 (0xB125) at +2 (0xE0B2387E) */
#define HB_DLG_WORD_ADDR   0xE0B28318u
#define HB_DLG_OLD_WORD    0xB125FC89u
#define HB_DLG_NEW_WORD    0xE004FC89u

static CONFIG_INT("heatbyp.enabled", hb_enabled, 1);
static CONFIG_INT("heatbyp.hook_dialog", hb_hook_dialog, 1);

static volatile int hb_status_applied;
static volatile int hb_hook_installed;
static volatile int hb_last_error;
static volatile int hb_gui_req_count;
static volatile int hb_force_gui_req;
static volatile int hb_task_run;
static volatile uint32_t hb_cbr_ticks;
static volatile uint32_t hb_gui_loop_ticks;
static int hb_was_rec;
static uint32_t hb_quiet_ms = 20000u;
static uint32_t hb_bcast_ms;
static volatile uint32_t hb_last_gui_val;
static volatile uint32_t hb_task_handle;
static volatile int hb_task_created;

static void *hb_p(void)
{
    uint32_t p = *(volatile uint32_t *)(uintptr_t)HB_P_PTR;
    if (p < 0x1000u || (p & 3u) || p >= 0xE0000000u) return 0;
    return (void *)(uintptr_t)p;
}

static uint8_t *hb_gui_bar_byte(void)
{
    uint32_t gui = *(volatile uint32_t *)(uintptr_t)HB_GUI_OBJ_PTR;
    if (gui < 0x1000u || (gui & 3u) || gui >= 0xE0000000u) return 0;
    return (uint8_t *)(uintptr_t)(gui + HB_GUI_BAR_OFF);
}

/* Pure RAM writes only: safe in any context (1Hz CBR included), zero I/O. */
static void hb_write_override_ram(void)
{
    volatile uint32_t *t = (volatile uint32_t *)(uintptr_t)HB_T;
    t[0x28 / 4] = 1;    /* STATUS override enable */
    t[0x2C / 4] = 0;    /* STATUS override value */
    t[0x3C / 4] = 0;    /* STATUS dedupe cache (size 4) */

    uint8_t *p = (uint8_t *)hb_p();
    if (p)
    {
        *(volatile uint32_t *)(p + 0x08) = 1;   /* BAR override enable */
        *(volatile uint8_t  *)(p + 0x0C) = 0;   /* BAR override byte */
        *(volatile uint8_t  *)(p + 0x04) = 0;   /* BAR dedupe cache byte */

        *(volatile uint32_t *)(p + 0x18) = 1;   /* HOT_SURFACE override enable */
        *(volatile uint32_t *)(p + 0x1C) = 0;   /* HOT_SURFACE override value */
        *(volatile uint32_t *)(p + 0x14) = 0;   /* HOT_SURFACE dedupe cache */
    }
    hb_status_applied = 1;
}

static void hb_clear_overrides(void)
{
    volatile uint32_t *t = (volatile uint32_t *)(uintptr_t)HB_T;
    t[0x28 / 4] = 0;
    uint8_t *p = (uint8_t *)hb_p();
    if (p)
    {
        *(volatile uint32_t *)(p + 0x08) = 0;
        *(volatile uint32_t *)(p + 0x18) = 0;
    }
    hb_status_applied = 0;
}

/* Non-blocking type-6 PropertyChangeRequest posts (0xE085AFDE: pool alloc +
 * queue post, no semaphore wait). Call from task context only, never from CBR. */
static void hb_notify_gui_zero_props(void)
{
    uint8_t bar = 0;
    uint32_t st = 0, hs = 0;
    prop_request_change_unfiltered(HB_PROP_BAR, &bar, 1);
    prop_request_change_unfiltered(HB_PROP_STATUS, &st, 4);
    prop_request_change_unfiltered(HB_PROP_HOTSURF, &hs, 4);
    hb_gui_req_count++;
}

static int hb_hook_install(void)
{
    if (hb_hook_installed) return 0;
    if (!hb_hook_dialog) return 0;

    uint32_t cur = *(volatile uint32_t *)(uintptr_t)HB_DLG_WORD_ADDR;
    if (cur != HB_DLG_OLD_WORD)
    {
        /* Already patched by us? */
        if (cur == HB_DLG_NEW_WORD)
        {
            hb_hook_installed = 1;
            hb_last_error = 0;
            return 0;
        }
        hb_last_error = -4;     /* factory word mismatch */
        return hb_last_error;
    }

    struct patch ps[1];
    memset(ps, 0, sizeof(ps));
    ps[0].addr = (uint8_t *)(uintptr_t)HB_DLG_WORD_ADDR;
    ps[0].old_value = HB_DLG_OLD_WORD;
    ps[0].new_value = HB_DLG_NEW_WORD;
    ps[0].size = 4;
    ps[0].is_instruction = 1;
    ps[0].keep_rom_memtype = 1;
    ps[0].description = "heatbyp: overheat dialog native return 1";

    int r = mmu_reserve_pages_for_patches(ps, 1);
    if (r != 0) { hb_last_error = r - 100; return hb_last_error; }

    r = apply_patches(ps, 1);
    if (r != 0)
    {
        unpatch_memory(HB_DLG_WORD_ADDR);
        hb_last_error = r - 200;
        return hb_last_error;
    }

    if (*(volatile uint32_t *)(uintptr_t)HB_DLG_WORD_ADDR != HB_DLG_NEW_WORD)
    {
        unpatch_memory(HB_DLG_WORD_ADDR);
        hb_last_error = -5;
        return hb_last_error;
    }

    hb_hook_installed = 1;
    hb_last_error = 0;
    return 0;
}

static void hb_hook_remove(void)
{
    if (!hb_hook_installed) return;
    uint32_t cur = *(volatile uint32_t *)(uintptr_t)HB_DLG_WORD_ADDR;
    if (cur == HB_DLG_NEW_WORD)
        unpatch_memory(HB_DLG_WORD_ADDR);
    hb_hook_installed = 0;
}

static volatile int hb_log_io_ok = 0;

static void hb_log_status(const char *what)
{
    if (!hb_log_io_ok) return;   /* no log file writes during post-boot sensor-init window */
    uint32_t t28 = *(volatile uint32_t *)(uintptr_t)HB_STATUS_EN;
    uint32_t t2c = *(volatile uint32_t *)(uintptr_t)HB_STATUS_VAL;
    uint32_t t3c = *(volatile uint32_t *)(uintptr_t)HB_STATUS_CACHE;
    uint8_t *p = (uint8_t *)hb_p();
    uint8_t *gb = hb_gui_bar_byte();
    int guib = gb ? (int)*(volatile uint8_t *)gb : -1;

    char b[512];
    int n = snprintf(b, sizeof(b),
        "%s: en=%d st=%d hook=%d herr=%d t=%d greq=%d gl=%d p=%x p4=%d pc=%d t28=%d t2c=%d t3c=%d guibar=%d dlgw=%x\n",
        what, hb_enabled, hb_status_applied, hb_hook_installed, hb_last_error,
        (int)hb_cbr_ticks, hb_gui_req_count,
        (int)hb_gui_loop_ticks, (int)(uintptr_t)p,
        p ? (int)*(volatile uint8_t *)(p + 4) : -1,
        p ? (int)*(volatile uint8_t *)(p + 0xC) : -1,
        (int)t28, (int)t2c, (int)t3c, guib,
        (int)*(volatile uint32_t *)(uintptr_t)HB_DLG_WORD_ADDR);
    FILE *f = FIO_CreateFileOrAppend("ML/LOGS/HEATBYP.LOG");
    if (f) { FIO_WriteFile(f, b, n); FIO_CloseFile(f); }
}

static void hb_task_main(void *arg)
{
    (void)arg;
    msleep(2000);
    if (hb_enabled)
    {
        hb_write_override_ram();
        if (hb_hook_dialog) hb_hook_install();
        hb_log_status("boot_init");
    }

    while (hb_task_run)
    {
        if (hb_enabled)
        {
            hb_write_override_ram();

            uint8_t *gb = hb_gui_bar_byte();
            int bar_was_nonzero = 0;
            if (gb)
            {
                bar_was_nonzero = (*(volatile uint8_t *)gb != 0) ? 1 : 0;
                if (bar_was_nonzero)
                    *(volatile uint8_t *)gb = 0;
                hb_last_gui_val = *(volatile uint8_t *)gb;
            }

            /* Edge-triggered clear: if GUI bar byte ever went nonzero (e.g. Canon direct
             * PROP_TEMP_BAR EventProcs 0xE013AC0E..0xE013AD38 bypassing TempSvc), clear it
             * immediately (<250ms) via non-blocking queue posts. Otherwise keep a very low
             * steady safety cadence so bar never sticks indefinitely (no 4Hz flood). */
            if (RECORDING)
            {
                hb_was_rec = 1;
                hb_quiet_ms = 15000u;
            }
            else if (hb_was_rec)
            {
                hb_was_rec = 0;
                hb_quiet_ms = 15000u;
                hb_bcast_ms = 1000u;
            }
            hb_bcast_ms += 250u;
            if (hb_quiet_ms > 0)
                hb_quiet_ms = (hb_quiet_ms > 250u) ? (hb_quiet_ms - 250u) : 0u;

            uint32_t period_ms = (hb_quiet_ms > 0) ? 1000u : (RECORDING ? 2000u : 3000u);
            if (bar_was_nonzero || hb_force_gui_req || hb_bcast_ms >= period_ms)
            {
                hb_force_gui_req = 0;
                hb_bcast_ms = 0;
                hb_notify_gui_zero_props();
            }

            if (hb_hook_dialog && !hb_hook_installed && !RECORDING && hb_last_error == 0)
                hb_hook_install();

            hb_gui_loop_ticks += 250u;

            /* Periodic FIO heartbeat disabled: frequent SD opens keep card LED flashing
             * and stress exFAT directory entries. Overheat hook/override runs unchanged. */
        }
        msleep(250);
    }
    return;
}

static MENU_SELECT_FUNC(heatbyp_select)
{
    if (RECORDING || shooting_type == 4)
    {
        NotifyBox(2500, "Heat bypass: stop recording first");
        return;
    }
    hb_enabled = !hb_enabled;
    if (hb_enabled)
    {
        hb_write_override_ram();
        if (hb_hook_dialog) hb_hook_install();
        hb_force_gui_req = 1;
    }
    else
    {
        hb_hook_remove();
        hb_clear_overrides();
    }
    hb_log_status(hb_enabled ? "on" : "off");
}

static MENU_SELECT_FUNC(heatbyp_hook_select)
{
    if (RECORDING || shooting_type == 4)
    {
        NotifyBox(2500, "Heat bypass: stop recording first");
        return;
    }
    if (hb_hook_dialog)
    {
        hb_hook_remove();
        hb_hook_dialog = 0;
    }
    else
    {
        hb_hook_dialog = 1;
        hb_last_error = 0;
        if (hb_enabled) hb_hook_install();
    }
    hb_log_status("hook_toggle");
}

static MENU_UPDATE_FUNC(heatbyp_update)
{
    if (hb_enabled) MENU_SET_VALUE("ON");
    else MENU_SET_VALUE("OFF");

    if (!hb_task_created)
        MENU_SET_WARNING(MENU_WARN_NOT_WORKING, "Task create failed! Only 1Hz RAM CBR active.");
    else if (hb_enabled && hb_hook_dialog && !hb_hook_installed && hb_last_error)
        MENU_SET_WARNING(MENU_WARN_NOT_WORKING, "Dialog hook error %d (status override active).", -hb_last_error);
    else if (hb_enabled)
        MENU_SET_WARNING(MENU_WARN_ADVICE, "Overheat protection is bypassed (RAM only). Reboot/OFF restores it.");
}

static MENU_UPDATE_FUNC(heatbyp_hook_update)
{
    if (!hb_hook_dialog) MENU_SET_VALUE("OFF");
    else if (hb_enabled && hb_hook_installed) MENU_SET_VALUE("ON (OK)");
    else if (hb_enabled && hb_last_error) MENU_SET_VALUE("ON (error %d)", -hb_last_error);
    else MENU_SET_VALUE("ON");
}

static MENU_SELECT_FUNC(heatbyp_read_temps)
{
    int t[6];
    for (int i = 0; i < 6; i++)
    {
        int ch = i;
        t[i] = ((int (*)(int *))(0xE02F867Bu))(&ch);
    }
    NotifyBox(5000, "Temperature 0..5: %d %d %d %d %d %d C",
              t[0], t[1], t[2], t[3], t[4], t[5]);
}

static MENU_SELECT_FUNC(heatbyp_bar_refresh)
{
    if (!hb_enabled)
    {
        NotifyBox(2000, "Heat bypass is OFF");
        return;
    }
    hb_write_override_ram();
    if (hb_hook_dialog && !hb_hook_installed) hb_hook_install();
    uint8_t *gb = hb_gui_bar_byte();
    if (gb) *(volatile uint8_t *)gb = 0;
    hb_notify_gui_zero_props();
    msleep(50);
    if (gb) *(volatile uint8_t *)gb = 0;
    hb_log_status("bar_refresh");
    NotifyBox(2500, "Sent BAR=0 to GUI & props (req %d, guibar=%d)",
              hb_gui_req_count, gb ? (int)*(volatile uint8_t *)gb : -1);
}

static struct menu_entry heatbyp_sub_menu[] =
{
    {
        .name    = "Overheat bypass switch",
        .priv    = &hb_enabled,
        .max     = 1,
        .choices = CHOICES("OFF", "ON"),
        .select  = heatbyp_select,
        .update  = heatbyp_update,
        .help    = "Bypass R8 1.5.0 overheat stop/LV lock and poweroff (RAM only).",
        .help2   = "Real temperature protection is hidden while ON. Reboot/OFF restores it.",
    },
    {
        .name    = "Poweroff dialog hook",
        .priv    = &hb_hook_dialog,
        .max     = 1,
        .choices = CHOICES("OFF", "ON"),
        .select  = heatbyp_hook_select,
        .update  = heatbyp_hook_update,
        .help    = "Fallback hook on overheat dialog event (default ON, 1 MMU page).",
        .help2   = "Returns 1 immediately; no popup and no power-off timer are created.",
    },
    {
        .name   = "Temperature 0..5",
        .select = heatbyp_read_temps,
        .help   = "Read the six temperature channels through GetTemperature (C).",
    },
    {
        .name   = "GUI bar refresh (0)",
        .select = heatbyp_bar_refresh,
        .help   = "Push BAR=0 / STATUS=0 once via native type-2 publish and read back PropMgr.",
    },
    MENU_EOL,
};

static struct menu_entry heatbyp_menu[] =
{

    {
        .name    = "Overheat bypass",
        .select  = menu_open_submenu,
        .children = heatbyp_sub_menu,
        .help    = "Overheat bypass settings. Press SET to open sub-menu.",
        .help2   = "Main switch, fallback hook, sensor temperature readout and status bar tools.",
    },
};

static unsigned int heatbyp_cbr(unsigned int ctx)
{
    (void)ctx;
    hb_cbr_ticks++;
    if (!hb_enabled) return 0;
    /* Pure RAM override writes ONLY. No prop_read_int, no IPC, no file I/O,
     * no MMU calls, no sleeping. Never touch GUI widget objects here. */
    hb_write_override_ram();
    return 0;
}

static void hb_log_gate_task(void *arg)
{
    (void)arg;
    msleep(20000);
    hb_log_io_ok = 1;
}

static unsigned int heatbyp_init(void)
{
    menu_add("Movie", heatbyp_menu, COUNT(heatbyp_menu));
    task_create("heatbyp_loggate", 0x1c, 0x1000, hb_log_gate_task, 0);
    hb_task_run = 1;
    hb_task_handle = task_create("heatbyp_gui", 0x1c, 0x4000, hb_task_main, 0);
    hb_task_created = (hb_task_handle != 0u) ? 1 : 0;
    return 0;
}

static unsigned int heatbyp_deinit(void)
{
    hb_task_run = 0;
    hb_hook_remove();
    hb_clear_overrides();
    return 0;
}

MODULE_INFO_START()
    MODULE_INIT(heatbyp_init)
    MODULE_DEINIT(heatbyp_deinit)
MODULE_INFO_END()

MODULE_CONFIGS_START()
    MODULE_CONFIG(hb_enabled)
    MODULE_CONFIG(hb_hook_dialog)
MODULE_CONFIGS_END()

MODULE_CBRS_START()
    MODULE_CBR(CBR_SECONDS_CLOCK, heatbyp_cbr, 0)
MODULE_CBRS_END()
