/* Open Gate menu callbacks, aspect/HFR presets & top-level menu table. */
#include "ogate_internal.h"

static MENU_UPDATE_FUNC(ogate_status_upd) {
  int n = (og_pbidx_applied ? 1 : 0) + (og_enccls_applied ? 1 : 0) +
          (og_imgh_applied ? 1 : 0) + (og_tbl_applied ? 1 : 0) +
          (og_scaler_applied ? 1 : 0) + (og_encsz_applied ? 1 : 0);
  if (og_apply_pending)
    MENU_SET_VALUE("PENDING -> press MENU");
  else if (og_defer_revert)
    MENU_SET_VALUE("REVERT -> press MENU");
  else if (og_encsz_applied && (og_scaler_applied || og_postdev_applied))
    MENU_SET_VALUE("ON (%dx%d%s)", 3840, og_th, og_lvl_applied ? " L6.1" : "");
  else if (n > 0)
    MENU_SET_VALUE("PARTIAL (%d/6)", n);
  else
    MENU_SET_VALUE("OFF");
}

static const int og_video_ar_heights[5] = {2560, 2024, 1920, 1608, 1424};

/* Apply an output height: revert whatever the previous height applied, then
 * run the full enable. ogate_revert() clears og_allow_hfr on purpose (a
 * plain revert must return to 24-30p), so the HFR guard the caller set is
 * saved and restored around the revert - otherwise enable_all() silently
 * takes the slot0 branch and records at
 * <= 30 fps while the log claims sblob/row6 (review HIGH #1). */
static void ogate_apply_height(uint32_t th) {
  int keep_hfr = og_allow_hfr;
  int keep_hfr10 = og_hfr_10bit;
  int keep_sblob = og_force_sblob;

  og_th = th;
  if (og_encsz_applied || og_orcactrl_applied || og_scaler_applied ||
      og_tbl_applied || og_orcap_applied || og_devpath_applied ||
      og_postdev_applied || og_encpool_applied) {
    if (og_applied_th != (int)th ||
        og_applied_layout != ogate_layout_id()) {
      ogate_revert(0, 0);
      if (og_defer_revert)
        return;
    }
  }
  og_allow_hfr = keep_hfr;
  og_hfr_10bit = keep_hfr10;
  og_force_sblob = keep_sblob;
  /* sets og_applied_th itself, once something is really applied */
  ogate_enable_all(0, 0);
}

static void ogate_apply_preset(int idx) {
  if (ogate_refuse_recording("preset"))
    return;
  if (idx < 0 || idx > 4)
    idx = 0;
  og_video_ar = idx;
  ogate_apply_height(og_video_ar_heights[idx]);
}

static __attribute__((unused)) void ogate_apply_xpan_video(void *priv, int delta) {
  (void)priv;
  (void)delta;
  ogate_apply_preset(4);
}

static __attribute__((unused)) void ogate_apply_scope_video(void *priv, int delta) {
  (void)priv;
  (void)delta;
  ogate_apply_preset(3);
}

static __attribute__((unused)) void ogate_apply_univis_video(void *priv, int delta) {
  (void)priv;
  (void)delta;
  ogate_apply_preset(2);
}

static __attribute__((unused)) void ogate_apply_dci_video(void *priv, int delta) {
  (void)priv;
  (void)delta;
  ogate_apply_preset(1);
}

static void ogate_apply_og32_video(void *priv, int delta) {
  (void)priv;
  (void)delta;
  if (ogate_refuse_recording("preset"))
    return;
  if (og_sblob_applied) {
    NotifyBox(3000, "OG: Disable / Revert first");
    return;
  }
  og_allow_hfr = 0;
  og_hfr_10bit = 0;
  og_force_sblob = 0;
  og_lvl = 0;
  og_wl_profile = 1;
  ogate_log("preset: Open Gate 24-30p whitelist (8/10-bit)\n");
  ogate_apply_preset(0);
  og_wl_profile = 1;
}

static void ogate_apply_og32_30p(void *priv, int delta) {
  (void)priv;
  (void)delta;
  if (ogate_refuse_recording("preset"))
    return;
  if (og_slot_applied || og_sblob_applied) {
    NotifyBox(3000, "OG: Disable / Revert first");
    return;
  }
  og_allow_hfr = 0;
  og_hfr_10bit = 0;
  og_force_sblob = 1;
  og_lvl = 0;
  og_wl_profile = 1;
  ogate_log("preset: Open Gate sblob slot6 stock-AF (senwin 3368->4000)\n");
  ogate_apply_preset(0);
  og_wl_profile = 1;
}

static __attribute__((unused)) void ogate_apply_og32_hfr(void *priv, int delta) {
  (void)priv;
  (void)delta;
  if (ogate_refuse_recording("preset"))
    return;
  if (og_sblob_applied || (og_slot_applied && !og_allow_hfr)) {
    NotifyBox(3000, "OG: Disable / Revert first");
    return;
  }
  og_force_sblob = 0;
  og_allow_hfr = 1;
  og_hfr_10bit = 0;
  if (og_lvl < 61)
    og_lvl = 61;
  ogate_log("preset: Open Gate 50/60p (slot0 row6->0, fps guard <= 60)\n");
  ogate_apply_preset(0);
}

/* Separate 10-bit 4K50 preset: same geometry as the 50/60p preset but M1 106.25 MiB, so the
 * proven 8-bit layout (M1 105.50) is never changed by 10-bit experiments. */
static void ogate_apply_og32_hfr10(void *priv, int delta) {
  (void)priv;
  (void)delta;
  if (ogate_refuse_recording("preset"))
    return;
  if (og_sblob_applied || (og_slot_applied && !og_allow_hfr)) {
    NotifyBox(3000, "OG: Disable / Revert first");
    return;
  }
  og_force_sblob = 0;
  og_allow_hfr = 1;
  og_hfr_10bit = 1;
  if (og_lvl < 61)
    og_lvl = 61;
  og_wl_profile = 2;
  ogate_log("preset: Open Gate 50p 10-bit whitelist (ring7/cme10, SuiteA 0x80 heap5=166M, M2..M4 heap5)\n");
  ogate_apply_preset(0);
  og_wl_profile = 2;
}

/* 4K50 "Tall" preset (experiment): see CLAUDE_REVIEW_4K50_PLAN.md */
static __attribute__((unused)) void ogate_apply_og50_tall(void *priv, int delta) {
  (void)priv;
  (void)delta;
  if (ogate_refuse_recording("preset"))
    return;
  if (og_sblob_applied || (og_slot_applied && !og_allow_hfr)) {
    NotifyBox(3000, "OG: Disable / Revert first");
    return;
  }
  og_force_sblob = 0;
  og_allow_hfr = 1;
  og_hfr_10bit = 0;
  if (og_lvl < 61)
    og_lvl = 61;
  ogate_log("preset: 4K50 Tall 3840x2384 (slot0 row6->0)\n");
  ogate_apply_height(2384u);
}

/* Pre-reserve all 64 kB ROM pages ogate_enable_all() will touch in ONE
 * mmu_reserve_pages_for_patches() call so patch_mmu allocates them in
 * 4-page blocks (~2.2 MB total) instead of ~20 separate 1-page calls
 * (~3.4 MB due to 64 kB alignment padding per call, which caused
 * System::Memory.c:278 [MEM] NG AllocateMemory on 4K 50p). */
static void og_wl_revert_menu(void *priv, int delta) {
  og_wl_profile = 0;
  ogate_revert(priv, delta);
}

static struct menu_entry ogate_top_menu[] = {
    {
        .name = "Open Gate",
        .select = menu_open_submenu,
        .update = ogate_status_upd,
        .help = "4K 3:2 Open Gate (3840x2560): verified presets only.",
        .children =
            (struct menu_entry[]){
                {
                    .name = "Enable Open Gate (24-30p)",
                    .select = ogate_apply_og32_video,
                    .update = ogate_status_upd,
                    .help = "Works at the Canon 4K 24/25/30p selected when enabled (8-bit H.264 / 10-bit HEVC). Changing fps auto-reverts.",
                },
                {
                    .name = "Enable OG 50p 10-bit",
                    .select = ogate_apply_og32_hfr10,
                    .help = "4K 50p 10-bit only; set Canon 4K 50p first. Needs a clean boot (no prior recording since power-on).",
                },
                {
                    .name = "OG 10-bit QP range",
                    .priv = &og_qp_range,
                    .update = ogate_qp_update,
                    .max = 3,
                    .choices = CHOICES("OFF", "QP 12-20", "QP 10-24", "QP 8-28"),
                    .help = "Fewer stripes in Open Gate 10-bit HEVC. Driven by ogate's own state.",
                },
                {
                    .name = "启用OG sblob兼容",
                    .select = ogate_apply_og32_30p,
                    .help = "旧sblob通路，保留原厂对焦；已补传感器窗口。4K 24-30P重启后试。",
                },
                {
                    .name = "Disable / Revert all",
                    .select = og_wl_revert_menu,
                    .help = "Undo all Open Gate patches cleanly without rebooting.",
                },
                {
                    .name = "AF averaging",
                    .priv = &og_af_frames,
                    .min = 1,
                    .max = 3,
                    .choices = CHOICES("OFF (1 frame)", "2 frames",
                                       "3 frames"),
                    .help = "Less focus hunting (PR #25). Stock 4K uses 3; try 2 if AF lags. Set before enabling OG.",
                },
                MENU_EOL,
            },
    },
};


void ogate_menu_register(void) {
  menu_add("Movie", ogate_top_menu, COUNT(ogate_top_menu));
}
