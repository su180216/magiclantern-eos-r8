/* Open Gate menu callbacks, aspect/HFR presets & top-level menu table. */
#include "ogate_internal.h"

/* Auto settings + one apply switch: fps, quality (C-Log is always ON).
 * The switch saves Canon's current record/crop/C-Log3 once, sets the selected
 * Canon movie mode, then enables the matching Open Gate layout. OFF restores
 * everything. NTSC/PAL is NOT switched automatically: the user switches the
 * camera video system manually and a mismatch is rejected with a prompt.
 * Settings are locked while auto mode or another OG preset is active. */
static const int og_auto_fps_table[4] = {24, 25, 30, 50};
static int og_auto_fps_idx = 3;   /* 50p */
static int og_auto_quality = 1;   /* 0=high, 1=low */
int og_cm_pending;                /* Canon mode prepared at safe point */
static int og_cm_pend_fps, og_cm_pend_quality;

static MENU_UPDATE_FUNC(ogate_status_upd) {
  int n = (og_pbidx_applied ? 1 : 0) + (og_enccls_applied ? 1 : 0) +
          (og_imgh_applied ? 1 : 0) + (og_tbl_applied ? 1 : 0) +
          (og_scaler_applied ? 1 : 0) + (og_encsz_applied ? 1 : 0);
  if (ogate_canon_mode_busy() || og_cm_pending)
    MENU_SET_VALUE("设置中...");
  else if (ogate_canon_mode_owned())
    MENU_SET_VALUE("4K %dp C-Log开 %s 已开启",
                   og_auto_fps_table[og_auto_fps_idx],
                   og_auto_quality ? "低码率" : "高码率");
  else if (og_apply_pending)
    MENU_SET_VALUE("等待按MENU");
  else if (og_defer_revert)
    MENU_SET_VALUE("等待按MENU恢复");
  else if (og_encsz_applied && (og_scaler_applied || og_postdev_applied))
    MENU_SET_VALUE("已开启 %dx%d%s", 3840, og_th, og_lvl_applied ? " L6.1" : "");
  else if (n > 0)
    MENU_SET_VALUE("部分开启(%d/6)", n);
  else
    MENU_SET_VALUE("关闭");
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

static __attribute__((unused)) void ogate_apply_og32_video(void *priv, int delta) {
  (void)priv;
  (void)delta;
  if (ogate_refuse_recording("preset"))
    return;
  if (og_sblob_applied) {
    NotifyBox(3000, "请先关闭当前Open Gate");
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

static __attribute__((unused)) void ogate_apply_og32_30p(void *priv, int delta) {
  (void)priv;
  (void)delta;
  if (ogate_refuse_recording("preset"))
    return;
  if (og_slot_applied || og_sblob_applied) {
    NotifyBox(3000, "请先关闭当前Open Gate");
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
    NotifyBox(3000, "请先关闭当前Open Gate");
    return;
  }
  og_force_sblob = 0;
  og_allow_hfr = 1;
  og_hfr_10bit = 0;
  if (og_lvl < 61)
    og_lvl = 61;
  og_wl_profile = 3;
  ogate_log("preset: Open Gate 50/60p (slot0 row6->0, fps guard <= 60)\n");
  ogate_apply_preset(0);
  og_wl_profile = 3;
}

static int ogate_other_og_busy(void);
static void og_wl_revert_menu(void *priv, int delta);

static int og_auto_blocked(void) {
  if (ogate_canon_mode_busy()) {
    NotifyBox(2000, "自动设置中，请稍候");
    return 1;
  }
  if (ogate_canon_mode_owned() || ogate_other_og_busy()) {
    NotifyBox(3000, "请先把自动开关设为关闭\n再来修改上面参数");
    return 1;
  }
  return 0;
}

static int og_auto_cycle(int cur, int count, int delta) {
  int v = cur + (delta >= 0 ? 1 : -1);
  if (v < 0)
    v = count - 1;
  if (v >= count)
    v = 0;
  return v;
}

static void og_auto_sel_fps(void *priv, int delta) {
  (void)priv;
  if (og_auto_blocked())
    return;
  og_auto_fps_idx = og_auto_cycle(og_auto_fps_idx, 4, delta);
}

static void og_auto_sel_quality(void *priv, int delta) {
  (void)priv;
  (void)delta;
  if (og_auto_blocked())
    return;
  og_auto_quality = !og_auto_quality;
}

static int ogate_other_og_busy(void) {
  return og_slot_applied || og_sblob_applied || og_encsz_applied ||
         og_orcactrl_applied || og_scaler_applied || og_tbl_applied ||
         og_pbidx_applied || og_apply_pending || og_defer_revert;
}

static MENU_UPDATE_FUNC(ogate_auto_upd) {
  if (ogate_canon_mode_busy())
    MENU_SET_VALUE("设置中...");
  else if (ogate_canon_mode_owned())
    MENU_SET_VALUE("已开启");
  else
    MENU_SET_VALUE("关闭");
}

static void ogate_auto_toggle(void *priv, int delta) {
  int res4k, fps, clog = 1, quality, profile;
  int need_vsys;
  char msg[96];

  if (ogate_canon_mode_busy() || og_cm_pending)
    return;
  if (ogate_canon_mode_owned()) {
    /* OFF: if OG patches are live, revert them first (they restore Canon at
     * the end); for the 1080p Canon-only case restore directly. */
    if (ogate_other_og_busy())
      og_wl_revert_menu(priv, delta);
    else
      ogate_canon_mode_restore(1);
    ogate_qp_set_auto(0, 0);   /* back to the manual advanced setting */
    ogate_qp_revert(0);        /* make sure hook/range is removed if safe */
    return;
  }
  if (ogate_refuse_recording("preset"))
    return;
  if (ogate_other_og_busy()) {
    NotifyBox(3000, "请先关闭当前Open Gate");
    return;
  }
  if (!is_movie_mode()) {
    NotifyBox(3500, "请先把相机切到录像模式");
    return;
  }

  res4k = 1;                    /* menu only supports 4K Open Gate */
  fps = og_auto_fps_table[og_auto_fps_idx];
  quality = og_auto_quality;

  /* NTSC/PAL is switched manually in the camera menu.  Validate the current
   * video system against the requested frame rate before touching anything. */
  need_vsys = (fps == 25 || fps == 50) ? 1 : 0;
  if (!ogate_canon_mode_vsys_ok(need_vsys)) {
    char vb[128];
    snprintf(vb, sizeof(vb),
             "auto: vsys mismatch live=%d gui=%d prop=%d need=%d, refusing\n",
             ogate_canon_mode_vsys_live_get(), ogate_canon_mode_vsys_gui_get(),
             ogate_canon_mode_vsys_prop_get(), need_vsys);
    ogate_log(vb);
    if (need_vsys)
      NotifyBox(5000, "制式不对，无法录制\n当前为NTSC，4K 50p需要PAL\n请先在机身菜单切到PAL");
    else
      NotifyBox(5000, "制式不对，无法录制\n当前为PAL，4K 30p需要NTSC\n请先在机身菜单切到NTSC");
    return;
  }

  /* Only 4K 50/60p HEVC (C-Log3 on) needs the encoder untouched since boot.
   * If this boot already recorded, refuse before touching Canon settings. */
  if (res4k && clog && fps >= 50 && og_boot_enc_used) {
    NotifyBox(5500, "50/60p HEVC 需要冷启动\n本次开机已经录过像\n请关机重开后再开启");
    return;
  }

  /* Canon's GUI setters (video system 0x22E, MovieKind apply) only work
   * while the Canon menu task is running.  The ML menu runs in LiveView, so
   * E083843C queues a request that nobody services and times out (10 s
   * semaphore); the direct property fallback then leaves Canon's GUI movie
   * list on the old video system, clamping 4K30/60p back to PAL 25p.
   * Defer the whole Canon-mode switch to the Canon-menu safe point, exactly
   * like enable-all already does. */
  og_cm_pend_fps = fps;
  og_cm_pend_quality = quality;
  og_cm_pending = 1;
  og_apply_pending = 1;
  og_auto_return_lv = 1;
  og_safe_ticks = 0;
  snprintf(msg, sizeof(msg), "正在进入机身菜单\n设置原厂参数 4K %dp C-Log开", fps);
  NotifyBox(1800, msg);
  ogate_log("auto: defer Canon mode to Canon menu safe point\n");
  ogate_auto_cycle_lv();
  (void)profile;
}

/* Called from the periodic CBR once Canon MENU is open (ogate_safe_point()).
 * Runs the Canon-mode switch where the GUI dispatcher is actually serviced,
 * then applies the matching Open Gate layout. */
void ogate_auto_apply_deferred(void) {
  int res4k = 1, fps = og_cm_pend_fps;
  int quality = og_cm_pend_quality, profile;
  int rc;

  if (!og_cm_pending)
    return;
  og_cm_pending = 0;
  rc = ogate_canon_mode_prepare(res4k, fps, 1, quality);
  if (!rc) {
    int err = ogate_canon_mode_last_error();
    ogate_qp_set_auto(0, 0);
    if (err == OG_CM_ERR_NEED_PAL)
      NotifyBox(5000, "制式不对，无法录制\n当前为NTSC，4K 50p需要PAL\n请先在机身菜单切到PAL");
    else if (err == OG_CM_ERR_NEED_NTSC)
      NotifyBox(5000, "制式不对，无法录制\n当前为PAL，4K 30p需要NTSC\n请先在机身菜单切到NTSC");
    else
      NotifyBox(5000, "设置原厂参数失败\n已恢复原厂参数\n详见 OGATE.LOG");
    return;
  }
  /* C-Log is always ON -> anti-stripe QP always follows it automatically. */
  ogate_qp_set_auto(1, 1);
  ogate_log("auto qp: ON with C-Log (QP 12..20)\n");

  og_force_sblob = 0;
  if (fps >= 50) {
    og_allow_hfr = 1;
    og_hfr_10bit = 1;
    if (og_lvl < 61)
      og_lvl = 61;
    profile = 2;
    ogate_log("preset: auto Canon 4K 50/60p C-Log3 10bit IPB -> OG HEVC\n");
  } else {
    og_allow_hfr = 0;
    og_hfr_10bit = 0;
    og_lvl = 0;
    profile = 1;
    ogate_log("preset: auto Canon 4K 24-30p IPB -> OG 24-30p\n");
  }
  og_wl_profile = profile;
  ogate_apply_preset(0);
  og_wl_profile = profile;
  if (!(og_encsz_applied || og_slot_applied || og_sblob_applied ||
        og_apply_pending || og_defer_revert)) {
    ogate_log("preset: auto OG not started, restoring Canon settings\n");
    ogate_qp_set_auto(0, 0);
    if (ogate_canon_mode_owned())
      ogate_canon_mode_restore(0);
    NotifyBox(5000, "Open Gate自动启用失败\n已恢复原厂参数");
  }
}

/* 4K50 "Tall" preset (experiment): see CLAUDE_REVIEW_4K50_PLAN.md */
static __attribute__((unused)) void ogate_apply_og50_tall(void *priv, int delta) {
  (void)priv;
  (void)delta;
  if (ogate_refuse_recording("preset"))
    return;
  if (og_sblob_applied || (og_slot_applied && !og_allow_hfr)) {
    NotifyBox(3000, "请先关闭当前Open Gate");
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
  /* If nothing was applied, ogate_revert_impl() returned before its restore
   * hook; restore Canon settings here when auto mode still owns them. */
  if (ogate_canon_mode_owned() && !ogate_other_og_busy())
    ogate_canon_mode_restore(1);
}

static struct menu_entry ogate_auto_children[] = {
    {
        .name = "开关",
        .max = 1,
        .choices = CHOICES("关闭", "开启"),
        .select = ogate_auto_toggle,
        .update = ogate_auto_upd,
        .help = "选好下面2项后，用“开启”一键设置\n关闭会撤销Open Gate并恢复开前的原厂参数",
        .help2 = "开启时自动打开C-Log\n50p 10bit HEVC 需冷启动\n开机后录过像则不准开启\n去横纹QP随C-Log自动开启",
    },
    {
        .name = "帧率",
        .priv = &og_auto_fps_idx,
        .min = 0,
        .max = 3,
        .choices = (const char *[]){"24p", "25p", "30p", "50p"},
        .select = og_auto_sel_fps,
        .help = "24/30 需要机身制式为NTSC\n25/50 需要机身制式为PAL\n制式请先在机身菜单手动切换\n制式不对会拒绝录制并提示",
    },
    {
        .name = "码率",
        .priv = &og_auto_quality,
        .min = 0,
        .max = 1,
        .choices = CHOICES("高码率(IPB经典)", "低码率(IPB Light)"),
        .select = og_auto_sel_quality,
        .help = "原厂记录码率档\n高=IPB标准；低=IPB Light轻量",
    },
    MENU_EOL,
};

static struct menu_entry ogate_top_menu[] = {
    {
        .name = "Open Gate",
        .select = menu_open_submenu,
        .update = ogate_status_upd,
        .help = "4K Open Gate 3:2 超宽视频（3840×2560）\n自动设置：用“开关”一键开启/关闭\n下面选帧率/码率；C-Log自动开启，去横纹QP自动开",
        .children = ogate_auto_children,
    },
};


void ogate_menu_register(void) {
  menu_add("Movie", ogate_top_menu, COUNT(ogate_top_menu));
}