/* lowbr4k - Canon EOS R8 (1.5.0) low-bitrate video via qbr() return override.
 *
 * Target site: 0xE05AC280 inside the movie encoder bitrate setup (0xE05AC21E).
 * Original 8 bytes:
 *   0xE05AC280: mov r1, sp          (16-bit, halfword 0x4669)
 *   0xE05AC282: add r0, sp, #4      (16-bit, halfword 0xA801 -> w0 = 0xA8014669)
 *   0xE05AC284: bl #0xE05F36A8      (Thumb BL, word 0xFA10F047 -> w1)
 * After 0xE05AC288: cbnz r0, #0xE05AC2E0 -> return r0 MUST stay the status code
 * (0 = ok, 1 = fail) returned by qbr() at 0xE05F36A8; the struct pointer lives
 * in [orig_sp] (the out_slot passed by the caller on its stack).
 *
 * Safety: ROM bytes are verified before patching; module unload removes the hook
 * through unpatch_memory().
 * Persistence (v2): target/scale/enable settings are saved to ML/SETTINGS/LOWBR4K.CFG.
 * If left ON, the hook is automatically re-installed 8 s after boot and stays on
 * until the user manually switches it off in the menu.
 */
#include <dryos.h>
#include <module.h>
#include <menu.h>
#include <patch.h>
#include <string.h>
#include <propvalues.h>
#include <fio-ml.h>
#include <stdint.h>
#include <stdio.h>

extern int mmu_reserve_pages_for_patches(const struct patch *patches, uint32_t count);
extern uint32_t task_create_own_stack(const char *name, uint32_t prio, uint32_t stack_size,
                                      void *entry, void *arg, void **stack_mem);

#define CFG_PATH   "ML/SETTINGS/LOWBR4K.CFG"
#define LOG_PATH   "ML/LOGS/LOWBR4K.LOG"
#define CFG_MAGIC  0x4C425233u   /* 'LBR3' */
struct lowbr_cfg { uint32_t magic; int32_t target; int32_t scale; int32_t en; };

#define HOOK_ADDR      0xE05ADBE4u
#define ORIG_W0        0xA8014669u
#define ORIG_W1        0xFD56F038u
#define QBR_ADDR_THUMB 0xE05E6699u   /* 0xE05E6698 | 1 */
#define RETURN_THUMB   0xE05ADBEDu   /* 0xE05ADBEC | 1 */

static int enable_sw;               /* 0 = off (default), 1 = hook installed */
static int target_idx;              /* 0..7 fixed kbps table index */
static int scale_idx;               /* 0..4 scale percent table index */
static int hook_installed;
static int cfg_seen_target = -1;
static int cfg_seen_scale = -1;

static volatile uint32_t stat_last_orig_kbps;
static volatile uint32_t stat_last_new_kbps;
static volatile uint32_t stat_hits;

/* 7 u32 words (28 B) consumed by caller from returned p[]; we override p[5] (target kbps). */
static uint32_t lowbr_ret7[7];

static const uint32_t target_kbps_tbl[8] = {
    0, 15000, 20000, 25000, 30000, 40000, 50000, 60000
};
static const uint32_t scale_pct_tbl[5] = { 0, 70, 50, 35, 25 };

typedef int (*qbr_func_t)(uint32_t param, uint32_t out_slot);

int lowbr_hook_c(uint32_t param, uint32_t out_slot)
{
    qbr_func_t orig_qbr = (qbr_func_t)(uintptr_t)QBR_ADDR_THUMB;
    int rc = orig_qbr(param, out_slot);
    uint32_t orig_kbps, new_kbps = 0;

    if (rc != 0 || !enable_sw) return rc;

    uint32_t *slot = (uint32_t *)(uintptr_t)out_slot;
    const uint32_t *orig_p = (const uint32_t *)(uintptr_t)(*slot);
    if (!orig_p) return rc;

    orig_kbps = orig_p[5];
    stat_last_orig_kbps = orig_kbps;
    stat_hits++;

    if (target_idx >= 1 && target_idx <= 7)
    {
        uint32_t tk = target_kbps_tbl[target_idx];
        /* Only step 4K/high-bitrate tiers down (>= 50 Mbps), never raise or touch FHD low tiers. */
        if (orig_kbps >= 50000u && orig_kbps > tk) new_kbps = tk;
    }
    else if (scale_idx >= 1 && scale_idx <= 4)
    {
        uint32_t sp = scale_pct_tbl[scale_idx];
        if (orig_kbps >= 50000u) new_kbps = (orig_kbps * sp) / 100u;
    }

    stat_last_new_kbps = new_kbps;
    if (new_kbps)
    {
        int i;
        for (i = 0; i < 7; i++) lowbr_ret7[i] = orig_p[i];
        lowbr_ret7[5] = new_kbps;
        *slot = (uint32_t)(uintptr_t)lowbr_ret7;
    }
    return rc;
}

__attribute__((naked, target("arm"), used))
static void lowbr_hook_arm(void)
{
    __asm__ volatile (
        "push {r4-r12, lr}\n\t"
        "sub sp, sp, #16\n\t"
        "str r1, [sp, #12]\n\t"
        "mov r4, sp\n\t"
        "add r0, r4, #60\n\t"   /* param = orig_sp + 4 */
        "add r1, r4, #56\n\t"   /* out_slot = orig_sp */
        "bl lowbr_hook_c\n\t"
        "ldr r1, [sp, #12]\n\t"
        "add sp, sp, #16\n\t"
        "pop {r4-r12, lr}\n\t"   /* restores original lr & regs; r0 keeps status code */
        "mov r12, #0xE0000000\n\t"
        "orr r12, r12, #0x005A0000\n\t"
        "orr r12, r12, #0x0000DB00\n\t"
        "orr r12, r12, #0x000000ED\n\t"
        "bx r12\n\t"
    );
}

static int hook_apply(void)
{
    volatile uint32_t *p = (volatile uint32_t *)(uintptr_t)HOOK_ADDR;
    struct patch ps[2];

    if (hook_installed) return 1;
    if (p[0] != ORIG_W0 || p[1] != ORIG_W1)
    {
        NotifyBox(4000, "4K Low Bitrate: ROM mismatch, refused");
        return -1;
    }

    memset(ps, 0, sizeof(ps));
    ps[0].addr = (uint8_t *)(uintptr_t)HOOK_ADDR;
    ps[0].old_value = ORIG_W0;
    ps[0].new_value = 0xF000F8DFu; /* ldr.w pc, [pc, #0] */
    ps[0].size = 4;
    ps[0].description = "lowbr4k jump stub";
    ps[0].is_instruction = 1;
    ps[0].keep_rom_memtype = 1;

    ps[1].addr = (uint8_t *)(uintptr_t)(HOOK_ADDR + 4);
    ps[1].old_value = ORIG_W1;
    ps[1].new_value = (uint32_t)(uintptr_t)&lowbr_hook_arm;
    ps[1].size = 4;
    ps[1].description = "lowbr4k wrapper ptr";
    ps[1].is_instruction = 0;
    ps[1].keep_rom_memtype = 1;

    mmu_reserve_pages_for_patches(ps, 2);
    int rc = apply_patches(ps, 2);
    if (rc != E_PATCH_OK)
    {
        unpatch_memory(HOOK_ADDR);
        unpatch_memory(HOOK_ADDR + 4);
        NotifyBox(4000, "4K Low Bitrate: patch failed (%d)", rc);
        return -2;
    }
    hook_installed = 1;
    return 0;
}

static void hook_remove(void)
{
    unpatch_memory(HOOK_ADDR);
    unpatch_memory(HOOK_ADDR + 4);
    hook_installed = 0;
}

static volatile int boot_cancel = 0;
static void *boot_stack_mem = 0;

static void save_cfg(void)
{
    struct lowbr_cfg c;
    c.magic = CFG_MAGIC;
    c.target = target_idx;
    c.scale = scale_idx;
    c.en = enable_sw ? 1 : 0;
    cfg_seen_target = target_idx;
    cfg_seen_scale = scale_idx;
    FILE *f = FIO_CreateFile(CFG_PATH);
    if (f)
    {
        FIO_WriteFile(f, &c, sizeof(c));
        FIO_CloseFile(f);
    }
}

static void lowb_log(const char *msg, unsigned a)
{
    char b[96];
    int n = snprintf(b, sizeof(b), "%s %u\n", msg, a);
    FILE *f = FIO_CreateFileOrAppend(LOG_PATH);
    if (f && n > 0)
    {
        FIO_WriteFile(f, b, n);
        FIO_CloseFile(f);
    }
}

static void load_cfg(void)
{
    struct lowbr_cfg c;
    memset(&c, 0, sizeof(c));
    FILE *f = FIO_OpenFile(CFG_PATH, O_RDONLY);
    if (f)
    {
        int nr = FIO_ReadFile(f, &c, sizeof(c));
        FIO_CloseFile(f);
        if (nr == (int)sizeof(c) && c.magic == CFG_MAGIC &&
            c.target >= 0 && c.target <= 7 && c.scale >= 0 && c.scale <= 4 &&
            (c.en == 0 || c.en == 1))
        {
            target_idx = c.target;
            scale_idx = c.scale;
            enable_sw = c.en;
        }
    }
    cfg_seen_target = target_idx;
    cfg_seen_scale = scale_idx;
}

static void lowbr_boot_restore_task(void *arg)
{
    (void)arg;
    msleep(8000);   /* wait for camera boot / encoder init to settle */
    for (;;)
    {
        if (!boot_cancel && enable_sw && !hook_installed && !RECORDING)
        {
            if (hook_apply() == 0)
                lowb_log("auto-restore ok, en=", (unsigned)enable_sw);
        }
        msleep(30000);   /* light 30 s watchdog, never returns -> safe stack lifetime */
    }
}

static void enable_select(void *priv, int delta)
{
    (void)priv;
    if (delta == 0) return;
    int next = enable_sw ? 0 : 1;

    if (next == 1)
    {
        if (RECORDING)
        {
            NotifyBox(3000, "Stop recording before enabling");
            return;
        }
        if (hook_apply() == 0)
        {
            enable_sw = 1;
            boot_cancel = 1;   /* already applied manually, cancel any pending boot timer */
            save_cfg();
        }
    }
    else
    {
        if (RECORDING)
        {
            NotifyBox(3000, "Stop recording first, or leave hook idle until stop");
            return;
        }
        hook_remove();
        enable_sw = 0;
        boot_cancel = 1;       /* manual OFF: never auto-enable on future boots */
        save_cfg();
    }
}

static MENU_UPDATE_FUNC(lowbr_save_update)
{
    (void)entry; (void)info;
    if (target_idx != cfg_seen_target || scale_idx != cfg_seen_scale)
        save_cfg();
}

static void status_btn(void *priv, int delta)
{
    (void)priv; (void)delta;
    NotifyBox(6000, "LowBR: hook=%s, last %u kbps -> %u kbps, hits %u",
              hook_installed ? "ON" : "OFF",
              (unsigned)stat_last_orig_kbps, (unsigned)stat_last_new_kbps,
              (unsigned)stat_hits);
}

static void restore_btn(void *priv, int delta)
{
    (void)priv; (void)delta;
    if (RECORDING)
    {
        NotifyBox(3000, "Stop recording first");
        return;
    }
    hook_remove();
    enable_sw = 0;
    boot_cancel = 1;
    save_cfg();
    NotifyBox(2000, "4K Low Bitrate: hook removed");
}

static const char *target_choices[] = {
    "Off", "15 Mbps", "20 Mbps", "25 Mbps", "30 Mbps",
    "40 Mbps", "50 Mbps", "60 Mbps"
};
static const char *scale_choices[] = {
    "Off", "70%", "50%", "35%", "25%"
};

static struct menu_entry lowbr_sub[] = {
    {
        .name = "Target bitrate",
        .priv = &target_idx,
        .choices = target_choices,
        .min = 0,
        .max = 7,
        .update = lowbr_save_update,
        .help = "Fixed target bitrate for 4K tiers. Only lowers streams that are originally >=50 Mbps and higher than your choice; never raises bitrate. Takes effect on next recording start while 'Enable low bitrate' is ON.",
    },
    {
        .name = "Scale ratio",
        .priv = &scale_idx,
        .choices = scale_choices,
        .min = 0,
        .max = 4,
        .update = lowbr_save_update,
        .help = "Scale original bitrate by percentage (used only when Target bitrate is Off). Applies to streams >=50 Mbps. E.g. 50% turns a 120 Mbps tier into 60 Mbps.",
    },
    {
        .name = "Enable low bitrate",
        .priv = &enable_sw,
        .min = 0,
        .max = 1,
        .select = enable_select,
        .help = "Turn 4K low bitrate ON/OFF. Your choice is saved and kept across power cycles until you manually turn it off here. Stop recording before toggling.",
    },
    {
        .name = "Last bitrate report",
        .select = status_btn,
        .help = "Tap to show the last bitrate query result captured by the hook (original kbps -> applied kbps). Use it to verify your chosen setting before shooting.",
    },
    {
        .name = "Restore stock now",
        .select = restore_btn,
        .help = "Immediately remove the bitrate hook and restore original ROM instructions (when not recording).",
    },
    MENU_EOL
};

static struct menu_entry lowbr_outer[] = {
    {
        .name = "4K Low Bitrate",
        .help = "Lower 4K video bitrate to save card space and heat. Settings and ON/OFF state persist across reboots until you manually turn 'Enable low bitrate' OFF.",
        .children = lowbr_sub,
        .select = menu_open_submenu,
    }
};

static unsigned int lowbr_init(void)
{
    menu_add("Movie", lowbr_outer, 1);
    load_cfg();
    if (enable_sw)
    {
        uint32_t tid = task_create_own_stack("lowbr_boot", 0x1c, 0x4000,
                                            (void *)lowbr_boot_restore_task, NULL, &boot_stack_mem);
        if (!tid) enable_sw = 0;
    }
    return 0;
}

static unsigned int lowbr_exit(void)
{
    boot_cancel = 1;
    if (hook_installed) hook_remove();
    enable_sw = 0;
    return 0;
}

MODULE_INFO_START()
    MODULE_INIT(lowbr_init)
    MODULE_DEINIT(lowbr_exit)
MODULE_INFO_END()

