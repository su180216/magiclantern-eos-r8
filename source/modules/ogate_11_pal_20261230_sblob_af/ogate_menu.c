/* Open Gate menu callbacks & top-level menu table (1.1 core + auto Canon mode).
 * Selecting 25p/50p and bitrate and turning the switch ON automatically sets
 * Canon to 4K 25p/50p (PAL), C-Log3 ON and the selected IPB bitrate through
 * Canon's own MovieKind path at the Canon-menu safe point, then applies the
 * 1.1 whitelist Open Gate layout.  OFF reverts OG and restores the saved
 * Canon mode.  NTSC is refused for both enabling and recording. */
#include "ogate_internal.h"

static const int og_auto_fps_table[2] = {25, 50};
static int og_auto_fps_idx = 0;   /* 0 = 25p, 1 = 50p */
static int og_auto_quality = 1;   /* 0 = high IPB, 1 = low IPB Light */
int og_cm_pending;                /* Canon mode prepared at safe point */
static int og_cm_pend_fps, og_cm_pend_quality;

static int og_auto_is_on(void) {
  return og_wl_profile != 0 &&
         (og_slot_applied || og_sblob_applied || og_encpool_applied ||
          og_apply_pending || og_slot_pending);
}

static MENU_UPDATE_FUNC(ogate_status_upd) {
  int n = (og_pbidx_applied ? 1 : 0) + (og_enccls_applied ? 1 : 0) +
          (og_imgh_applied ? 1 : 0) + (og_tbl_applied ? 1 : 0) +
          (og_scaler_applied ? 1 : 0) + (og_encsz_applied ? 1 : 0);
  if (ogate_canon_mode_busy() || og_cm_pending)
    MENU_SET_VALUE("设置中...");
  else if (og_auto_is_on())
    MENU_SET_VALUE("已开启 4K %dp %s", og_auto_fps_table[og_auto_fps_idx],
                   og_auto_quality ? "低码率" : "高码率");
  else if (ogate_canon_mode_owned())
    MENU_SET_VALUE("原厂参数已设");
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

/* Apply an output height: revert whatever the previous height applied, then
 * run the full enable. ogate_revert() clears og_allow_hfr on purpose, so the
 * HFR guard the caller set is saved and restored around the revert. */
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
  ogate_enable_all(0, 0);
}

static void ogate_apply_preset(int idx) {
  if (ogate_refuse_recording("preset"))
    return;
  if (idx < 0 || idx > 4)
    idx = 0;
  og_video_ar = idx;
  ogate_apply_height(2560);
}

static void og_wl_revert_menu(void *priv, int delta) {
  og_wl_profile = 0;
  ogate_revert(priv, delta);
  /* ogate_revert_impl() restores the saved Canon mode after the patches are
   * gone (or immediately when nothing is applied). */
}

static MENU_UPDATE_FUNC(ogate_auto_upd) {
  if (ogate_canon_mode_busy() || og_cm_pending)
    MENU_SET_VALUE("设置中...");
  else if (og_auto_is_on())
    MENU_SET_VALUE("已开启");
  else
    MENU_SET_VALUE("关闭");
}

static int og_auto_blocked(void) {
  if (ogate_canon_mode_busy() || og_cm_pending) {
    NotifyBox(2000, "自动设置中，请稍候");
    return 1;
  }
  if (og_auto_is_on() || ogate_canon_mode_owned()) {
    NotifyBox(3000, "请先把开关设为关闭\n再来修改帧率或码率");
    return 1;
  }
  return 0;
}

static void og_auto_sel_fps(void *priv, int delta) {
  (void)priv;
  (void)delta;
  if (og_auto_blocked())
    return;
  og_auto_fps_idx = (og_auto_fps_idx + 1) % 2;
}

static void og_auto_sel_quality(void *priv, int delta) {
  (void)priv;
  (void)delta;
  if (og_auto_blocked())
    return;
  og_auto_quality = (og_auto_quality + 1) % 2;
}

static void og_auto_toggle(void *priv, int delta) {
  int fps = og_auto_fps_table[og_auto_fps_idx];
  char msg[96];

  if (ogate_canon_mode_busy() || og_cm_pending)
    return;
  if (og_auto_is_on()) {
    og_wl_revert_menu(priv, delta);
    return;
  }
  if (ogate_refuse_recording("preset"))
    return;
  if (!is_movie_mode()) {
    NotifyBox(3500, "请先把相机切到录像模式");
    return;
  }
  if (ogate_vsys_live() == 0) {
    ogate_log("auto: NTSC detected, refuse to enable\n");
    NotifyBox(5000, "当前为NTSC制式\nOpen Gate仅支持PAL\n请先在机身菜单切到PAL");
    return;
  }
  if (fps == 50 && og_boot_enc_used) {
    NotifyBox(5500, "50p需要冷启动\n本次开机已经录过像\n请关机重开后再开启");
    return;
  }

  /* Canon GUI setters / MovieKind apply only work while the Canon menu task
   * is running.  Defer the whole Canon-mode switch to the Canon-menu safe
   * point, exactly like enable-all already does. */
  og_cm_pend_fps = fps;
  og_cm_pend_quality = og_auto_quality;
  og_cm_pending = 1;
  og_apply_pending = 1;
  og_auto_return_lv = 1;
  og_safe_ticks = 0;
  snprintf(msg, sizeof(msg), "正在进入机身菜单\n设置4K %dp C-Log3", fps);
  NotifyBox(1800, msg);
  ogate_log("auto: defer Canon mode to Canon menu safe point\n");
  ogate_auto_cycle_lv();
}

/* Called from the periodic CBR once Canon MENU is open (ogate_safe_point()).
 * Runs the Canon-mode switch where the GUI dispatcher is actually serviced,
 * then applies the matching Open Gate layout. */
void ogate_auto_apply_deferred(void) {
  int fps = og_cm_pend_fps;
  int quality = og_cm_pend_quality;
  int profile, rc;

  if (!og_cm_pending)
    return;
  og_cm_pending = 0;
  rc = ogate_canon_mode_prepare(1, fps, 1, quality);
  if (!rc) {
    int err = ogate_canon_mode_last_error();
    if (err == OG_CM_ERR_NEED_PAL)
      NotifyBox(5000, "制式不对，无法录制\n当前为NTSC，请先切到PAL");
    else
      NotifyBox(5000, "设置原厂参数失败\n已恢复原厂参数\n详见 OGATE.LOG");
    return;
  }
  if (fps >= 50) {
    og_force_sblob = 0;
    og_allow_hfr = 1;
    og_hfr_10bit = 1;
    if (og_lvl < 61)
      og_lvl = 61;
    profile = 2;
    ogate_log("preset: auto Canon 4K 50p C-Log3 10bit -> OG 50p\n");
  } else {
    og_force_sblob = 0;
    og_allow_hfr = 0;
    og_hfr_10bit = 0;
    og_lvl = 0;
    profile = 1;
    ogate_log("preset: auto Canon 4K 25p C-Log3 -> OG 25p\n");
  }
  og_wl_profile = profile;
  ogate_apply_preset(0);
  og_wl_profile = profile;
  if (!(og_encsz_applied || og_slot_applied || og_sblob_applied ||
        og_apply_pending || og_defer_revert)) {
    ogate_log("preset: auto OG not started, restoring Canon settings\n");
    if (ogate_canon_mode_owned())
      ogate_canon_mode_restore(0);
    NotifyBox(5000, "Open Gate自动启用失败\n已恢复原厂参数");
  }
}

static struct menu_entry ogate_auto_children[] = {
    {
        .name = "开关",
        .max = 1,
        .choices = CHOICES("关闭", "开启"),
        .select = og_auto_toggle,
        .update = ogate_auto_upd,
        .help = "选好帧率、码率后点“开启”\n自动把机身设为4K 25/50p\n并打开C-Log3；关闭时恢复原参数",
        .help2 = "仅支持PAL制：25p / 50p\nNTSC制式下拒绝开启与拍摄\n50p需冷启动，录过像则不准开启",
    },
    {
        .name = "帧率",
        .priv = &og_auto_fps_idx,
        .min = 0,
        .max = 1,
        .choices = (const char *[]){"25p", "50p"},
        .select = og_auto_sel_fps,
        .help = "4K 25p / 4K 50p（PAL）\n选好后用“开关”开启\n会自动切换机身录像尺寸与帧率",
    },
    {
        .name = "码率",
        .priv = &og_auto_quality,
        .min = 0,
        .max = 1,
        .choices = CHOICES("高码率(IPB)", "低码率(IPB Light)"),
        .select = og_auto_sel_quality,
        .help = "开启时自动把机身码率切到所选项\n高=IPB标准；低=IPB Light轻量\n关闭Open Gate后恢复原码率",
    },
    MENU_EOL,
};

static struct menu_entry ogate_top_menu[] = {
    {
        .name = "Open Gate",
        .select = menu_open_submenu,
        .update = ogate_status_upd,
        .help = "4K Open Gate 3:2（3840×2560）\n仅PAL制：25p / 50p\n选好帧率/码率后用“开关”一键设置并开启\n自动设4K尺寸/C-Log3/码率；NTSC拒绝",
        .children = ogate_auto_children,
    },
};


void ogate_menu_register(void) {
  menu_add("Movie", ogate_top_menu, COUNT(ogate_top_menu));
}
