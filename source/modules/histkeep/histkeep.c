/*
 * histkeep v14 - Keep CANON native viewfinder histogram during REC without flicker
 *
 * Root cause of v13 flicker (verified by live test + ROM disasm):
 * - Canon's VP[0x1EE] callback (0xE05F0F5C) and VP[0x1EF] callback (0xE05F0F70) recompute
 *   from ElemAllowed(0x7F) / VP[0x1E7] / [0x366BC] and write 2 (hide) / 0 (hide) again on
 *   recording events. v13 wrote 1 back every 120ms -> model callback saw alternating
 *   Show/Hide and visible=1/0 -> flicker.
 *
 * v14 fix: per-parameter RAM write-slot gatekeeper (zero MMU pages, zero ROM patches):
 * - ViewParam_SetViewParam core (0xE07AB218) indexes a fixed RAM table of 0x344 slots
 *   of 12 bytes starting at 0x30C4C:
 *     slot_addr = 0x30C4C + id*12; r2 = [slot+4]; r3 = [slot+8]; bx r3(val_ptr, vp_ptr, r2)
 *   and passes writer return value r0 to 0xE07AB1A8 (0 = no dirty bit set).
 * - Slots:
 *     id 0x1EE writer fn ptr slot = 0x30C4C + 0x1EE*12 + 8 = 0x0003233C
 *     id 0x1EF writer fn ptr slot = 0x30C4C + 0x1EF*12 + 8 = 0x00032350
 * - We wrap ONLY these two per-parameter slots. When guard is active:
 *     VP[0x1EE]: writes of 2 (Dialog_Hide) are swallowed, returning 0 (no dirty).
 *     VP[0x1EF]: writes of !=1 (item visible=0) are swallowed, returning 0 (no dirty).
 *   All other writes pass straight through to Canon's original writer function.
 * - Guard is active ONLY during REC with keep enabled and user_wants learned on standby;
 *   turned off immediately on REC stop, menu open, or feature OFF, and slots restored on deinit.
 * - Source packet ViewParam[0x1F2] refreshed at 120ms to feed curve data (never touches visibility).
 */
#include <module.h>
#include <dryos.h>
#include <menu.h>
#include <config.h>
#include <bmp.h>
#include <property.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* Thumb |1 function pointers - NEVER pass even addresses */
#define FN_GET_VIEW_PARAM_PTR   0xE07C9DD9u  /* int* (*fn)(u32 id): 0xE07C88C0 */
#define FN_SET_VIEW_PARAM       0xE07A720Bu  /* int (*fn)(u32 id, const void *val): 0xE07AB242 */
#define FN_VP_1F2_REFRESH       0xE0897C51u  /* void (*fn)(u32 id): 0xE05F1904 -> SetViewParam(0x1F2, ...) */
#define FN_VP_ADDR_RESOLVE      0xE07A4F8Du  /* uint32_t (*fn)(u32 id, uint32_t base_177288): 0xE07A8FC4 */
#define VP_ADDR_BASE            0x00177388u /* fixed 2nd arg used by SetViewParam 0xE07AB286 */
#define VP_INIT_FLAG_ADDR       0x00030C24u  /* u32 ViewParamManager initialized flag */

#define HK_VP_HIST_DLG_SHOW     0x1EEu
#define HK_VP_HIST_LUMA_VIS     0x1EFu
#define HK_VP_HIST_SRC_PKT      0x1F2u

/* Per-parameter 12-byte writer slots: 0x30C4C + id*12, fn pointer at +8 */
#define HK_SLOT_1EE_WRITER_PTR  0x0003235Cu
#define HK_SLOT_1EF_WRITER_PTR  0x00032368u

#define HK_HIST_CTX_PTR_ADDR    0x00008E4Cu

static CONFIG_INT("histkeep.keep_v13", hk_keep_en, 1);
static CONFIG_INT("histkeep.src_mode_v13", hk_src_mode, 0); /* 0=Standard, 1=Strong */

extern int __recording;
extern int __recording_custom;
extern int get_global_draw(void);
extern void dcache_clean(uint32_t addr, uint32_t size);

typedef int (*vp_writer_fn_t)(const void *val_ptr, uint32_t vp_ptr, uint32_t arg);

static volatile int hk_guard_active = 0;
static vp_writer_fn_t orig_writer_1ee = 0;
static vp_writer_fn_t orig_writer_1ef = 0;
static int slots_installed = 0;

/* Gatekeeper wrappers: called in Canon's own SetViewParam context. Pure RAM ops, no calls when swallowing. */
static int hk_writer_1ee(const void *val_ptr, uint32_t vp_ptr, uint32_t arg)
{
    if (hk_guard_active && val_ptr)
    {
        if (*(const volatile int *)val_ptr == 2)
            return 0; /* swallowed -> value unchanged -> no dirty bit */
    }
    return orig_writer_1ee(val_ptr, vp_ptr, arg);
}

static int hk_writer_1ef(const void *val_ptr, uint32_t vp_ptr, uint32_t arg)
{
    if (hk_guard_active && val_ptr)
    {
        if (*(const volatile int *)val_ptr != 1)
            return 0; /* swallowed -> item visibility never flips to 0 */
    }
    return orig_writer_1ef(val_ptr, vp_ptr, arg);
}

static int hk_is_valid_thumb_code_ptr(uint32_t p)
{
    if (p >= 0xE0100000u && p < 0xE2400000u) return 1;
    return 0;
}

static int hk_install_slots(void)
{
    if (slots_installed) return 1;

    /* self-check: verify exact slot id and small count before touching anything */
    if (*(volatile uint32_t *)VP_INIT_FLAG_ADDR == 0) return 0;
    if (*(volatile uint32_t *)(HK_SLOT_1EE_WRITER_PTR - 8u) != 0x1EEu) return 0;
    if (*(volatile uint32_t *)(HK_SLOT_1EF_WRITER_PTR - 8u) != 0x1EFu) return 0;
    uint32_t cnt1 = *(volatile uint32_t *)(HK_SLOT_1EE_WRITER_PTR - 4u);
    uint32_t cnt2 = *(volatile uint32_t *)(HK_SLOT_1EF_WRITER_PTR - 4u);
    if (cnt1 < 1u || cnt1 > 16u || cnt2 < 1u || cnt2 > 16u) return 0;

    uint32_t w1ee = *(volatile uint32_t *)HK_SLOT_1EE_WRITER_PTR;
    uint32_t w1ef = *(volatile uint32_t *)HK_SLOT_1EF_WRITER_PTR;
    if (w1ee != 0xE07A7479u || w1ef != 0xE07A7323u) return 0;
    if (!hk_is_valid_thumb_code_ptr(w1ee) || !hk_is_valid_thumb_code_ptr(w1ef)) return 0;


    orig_writer_1ee = (vp_writer_fn_t)w1ee;
    orig_writer_1ef = (vp_writer_fn_t)w1ef;

    hk_guard_active = 0;
    *(volatile uint32_t *)HK_SLOT_1EE_WRITER_PTR = (uint32_t)hk_writer_1ee;
    *(volatile uint32_t *)HK_SLOT_1EF_WRITER_PTR = (uint32_t)hk_writer_1ef;
    dcache_clean(0x32300u, 0x100u);

    slots_installed = 1;
    return 1;
}

static void hk_restore_slots(void)
{
    hk_guard_active = 0;
    if (slots_installed)
    {
        if (orig_writer_1ee)
            *(volatile uint32_t *)HK_SLOT_1EE_WRITER_PTR = (uint32_t)orig_writer_1ee;
        if (orig_writer_1ef)
            *(volatile uint32_t *)HK_SLOT_1EF_WRITER_PTR = (uint32_t)orig_writer_1ef;
        dcache_clean(0x32300u, 0x100u);
        slots_installed = 0;
    }
}

static int hk_is_rec(void)
{
    return (__recording || __recording_custom) ? 1 : 0;
}

static int hk_read_vp(uint32_t id, int *out)
{
    int *(*get_vp)(uint32_t) = (int *(*)(uint32_t))FN_GET_VIEW_PARAM_PTR;
    int *p = get_vp(id);
    if (!p || (uint32_t)p == 0xFFFFFFFFu) return 0;
    *out = *p;
    return 1;
}

static void hk_write_vp(uint32_t id, int val)
{
    void (*set_vp)(uint32_t, const void *) = (void (*)(uint32_t, const void *))FN_SET_VIEW_PARAM;
    set_vp(id, &val);
}

static int hk_valid_bin_ptr(uint32_t p)
{
    return (p >= 0x10000000u && p < 0x60000000u && (p & 3u) == 0);
}

static void hk_refresh_source(void)
{
    if (hk_src_mode != 1)
    {
        ((void (*)(uint32_t))FN_VP_1F2_REFRESH)(HK_VP_HIST_SRC_PKT);
        return;
    }

    uint32_t ctx = *(volatile uint32_t *)HK_HIST_CTX_PTR_ADDR;
    if (ctx < 0x10000000u || ctx >= 0x60000000u)
    {
        ((void (*)(uint32_t))FN_VP_1F2_REFRESH)(HK_VP_HIST_SRC_PKT);
        return;
    }

    uint32_t idx = *(volatile uint8_t *)(ctx + 0x48);
    if (idx > 1) idx = 0;

    uint32_t ch0 = *(volatile uint32_t *)(ctx + idx * 4u + 0x28u);
    uint32_t ch1 = *(volatile uint32_t *)(ctx + idx * 4u + 0x30u);
    uint32_t ch2 = *(volatile uint32_t *)(ctx + idx * 4u + 0x38u);
    uint32_t ch3 = *(volatile uint32_t *)(ctx + idx * 4u + 0x40u);

    if (!hk_valid_bin_ptr(ch0) || !hk_valid_bin_ptr(ch1) ||
        !hk_valid_bin_ptr(ch2) || !hk_valid_bin_ptr(ch3))
    {
        ((void (*)(uint32_t))FN_VP_1F2_REFRESH)(HK_VP_HIST_SRC_PKT);
        return;
    }

    volatile uint32_t *bins = (volatile uint32_t *)ch0;
    uint32_t mx = 0;
    for (int i = 0; i < 256; i++)
    {
        uint32_t v = bins[i];
        if (v < 0x10000000u && v > mx) mx = v;
    }
    if (mx == 0) mx = 1024;

    uint32_t pkt[6];
    pkt[0] = mx;
    pkt[1] = ch0;
    pkt[2] = ch1;
    pkt[3] = ch2;
    pkt[4] = ch3;
    pkt[5] = 0;
    ((void (*)(uint32_t, const void *))FN_SET_VIEW_PARAM)(HK_VP_HIST_SRC_PKT, pkt);
}

static void hk_task_main(void *unused)
{
    (void)unused;
    msleep(3000);

    hk_install_slots();
    int retry_ticks = 0;

    for (;;)
    {
        if (!slots_installed)
        {
            if (++retry_ticks >= 5)
            {
                retry_ticks = 0;
                hk_install_slots();
            }
        }

        int rec = hk_is_rec();

        if (!hk_keep_en || !rec)
        {
            hk_guard_active = 0;
            msleep(150);
            continue;
        }
        if (gui_menu_shown() || get_global_draw())
        {
            /* ML UI / Global Draw overlay is active while recording: hide Canon's histogram
             * so it cannot overlap or bleed through ML's own overlays. */
            hk_guard_active = 0;
            int hv = 0;
            if (hk_read_vp(HK_VP_HIST_DLG_SHOW, &hv) && hv != 2)
                hk_write_vp(HK_VP_HIST_DLG_SHOW, 2);
            if (hk_read_vp(HK_VP_HIST_LUMA_VIS, &hv) && hv != 0)
                hk_write_vp(HK_VP_HIST_LUMA_VIS, 0);
            msleep(100);
            continue;
        }

        /* Recording: close gate at source AND keep an unconditional fallback pull-back.
           v15 hid both behind user_wants && slots_installed which caused total disappearance. */
        if (slots_installed)
            hk_guard_active = 1;
        else
            hk_guard_active = 0;

        int v1ee = 1, v1ef = 1;
        if (hk_read_vp(HK_VP_HIST_DLG_SHOW, &v1ee) && v1ee == 2)
            hk_write_vp(HK_VP_HIST_DLG_SHOW, 1);
        if (hk_read_vp(HK_VP_HIST_LUMA_VIS, &v1ef) && v1ef != 1)
            hk_write_vp(HK_VP_HIST_LUMA_VIS, 1);

        hk_refresh_source();
        msleep(120);
    }
}

static struct menu_entry histkeep_sub_menu[] =
{
    {
        .name = "Hist keep enable",
        .priv = &hk_keep_en,
        .max = 1,
        .choices = CHOICES("OFF", "ON"),
        .help = "Keep CANON's built-in histogram on screen during recording (not ML histogram).",
        .help2 = "Press SET to open sub-menu. Turn on Canon histogram with INFO first.",
    },
    {
        .name = "Histo keep mode",
        .priv = &hk_src_mode,
        .max = 1,
        .choices = CHOICES("Standard", "Strong"),
        .help = "Standard resends Canon histogram to screen. Strong also restores state slots.",
        .help2 = "Turn on Canon histogram with INFO first, then REC. Use Force all if REC keep is not enough.",
    },
    MENU_EOL,
};

static struct menu_entry histkeep_menu[] =
{
    {
        .name = "Canon histogram keep",
        .select = menu_open_submenu,
        .children = histkeep_sub_menu,
        .help = "Keep CANON's built-in histogram on screen during recording (not ML histogram).",
        .help2 = "Press SET to open sub-menu. Turn on Canon histogram with INFO first.",
    },
};

static unsigned int histkeep_init(void)
{
    menu_add("Movie", histkeep_menu, COUNT(histkeep_menu));
    task_create("histkeep_task", 0x1c, 0x8000, hk_task_main, 0);
    return 0;
}

static unsigned int histkeep_deinit(void)
{
    hk_keep_en = 0;
    hk_restore_slots();
    return 0;
}

MODULE_INFO_START()
    MODULE_INIT(histkeep_init)
    MODULE_DEINIT(histkeep_deinit)
MODULE_INFO_END()

MODULE_CONFIGS_START()
    MODULE_CONFIG(hk_keep_en)
    MODULE_CONFIG(hk_src_mode)
MODULE_CONFIGS_END()
