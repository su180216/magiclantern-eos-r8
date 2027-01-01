/* Open Gate menu callbacks & top-level menu table (1.1 core + auto Canon mode).
 * Selecting 24p/25p/30p/50p and bitrate and turning the switch ON automatically
 * sets Canon to 4K 24p/25p/30p/50p, C-Log3 ON and the selected IPB bitrate
 * through Canon's own MovieKind path at the Canon-menu safe point, then
 * applies the 1.1 whitelist Open Gate layout.  OFF reverts OG and restores
 * the saved Canon mode.  Mode is gated by video system: 24p/30p need NTSC,
 * 25p/50p need PAL; a mismatched system refuses to enable/record.
 * 50p uses the 10-bit HEVC HFR layout (profile 2, L6.1, cold-boot only). */
#include "ogate_internal.h"

static const int og_auto_fps_table[4] = {24, 25, 30, 50};
static int og_auto_fps_idx = 1;   /* 0 = 24p, 1 = 25p, 2 = 30p, 3 = 50p */
int og_auto_fps_target = 25;
static int og_auto_quality = 1;   /* 0 = high IPB, 1 = low IPB Light */
int og_cm_pending;                /* Canon mode prepared at safe point */
static int og_cm_pend_fps, og_cm_pend_quality;

static int og_auto_is_on(void) {
  return og_wl_profile != 0 &&
         (og_slot_applied || og_sblob_applied || og_encpool_applied ||
          og_apply_pending || og_slot_pending);
}

/* Cross-module exclusion queries (via core ml-cbr, same pattern as d10_709). */
typedef struct {
  uint32_t hook_st, want, active, u0_slot, u2_slot;
} og_d10_qry_t;
typedef struct {
  uint32_t active, busy;
} og_simple_qry_t;

static int og_d10_in_use(void) {
  og_d10_qry_t r;
  memset(&r, 0, sizeof(r));
  ml_notify_cbr("d10_hook_qry", &r);
  return r.want || r.active;
}

static int og_lvlut_in_use(void) {
  og_simple_qry_t r;
  memset(&r, 0, sizeof(r));
  ml_notify_cbr("lvlut_qry", &r);
  return r.active || r.busy;
}

ml_cbr_action ogate_qry_cbr(const char *event, void *data) {
  (void)event;
  if (!data) return ML_CBR_CONTINUE;
  og_simple_qry_t *r = (og_simple_qry_t *)data;
  r->active = (og_auto_is_on() || ogate_canon_mode_owned()) ? 1u : 0u;
  r->busy = (ogate_canon_mode_busy() || og_cm_pending ||
             og_apply_pending || og_defer_revert) ? 1u : 0u;
  return ML_CBR_CONTINUE;
}

static MENU_UPDATE_FUNC(ogate_status_upd) {
  int n = (og_pbidx_applied ? 1 : 0) + (og_enccls_applied ? 1 : 0) +
          (og_imgh_applied ? 1 : 0) + (og_tbl_applied ? 1 : 0) +
          (og_scaler_applied ? 1 : 0) + (og_encsz_applied ? 1 : 0);
  if (ogate_canon_mode_busy() || og_cm_pending)
    MENU_SET_VALUE("设置中...");
  else if (og_auto_is_on())
    MENU_SET_VALUE("已开启 4K %dp %s", og_auto_fps_target,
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
  og_auto_fps_idx = (og_auto_fps_idx + 1) % 4;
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
  if (og_d10_in_use()) {
    NotifyBox(3500, "直出709已开启\n请先关闭直出709再开Open Gate");
    return;
  }
  if (og_lvlut_in_use()) {
    NotifyBox(3500, "Log LUT正在使用\n请先恢复原厂LUT再开Open Gate");
    return;
  }
  if (!is_movie_mode()) {
    NotifyBox(3500, "请先把相机切到录像模式");
    return;
  }
  {
    int vsys = ogate_vsys_live();
    int need = (fps == 25 || fps == 50) ? 1 : 0; /* 25p/50p=PAL, 24/30p=NTSC */
    if (vsys < 0) {
      ogate_log("auto: video system unknown, refuse to enable\n");
      NotifyBox(3500, "无法识别当前制式\n请先确认机身在录像模式");
      return;
    }
    if (vsys != need) {
      char b[128];
      snprintf(b, sizeof(b),
               "auto: fps %d needs %s, live vsys=%d, refuse to enable\n",
               fps, need ? "PAL" : "NTSC", vsys);
      ogate_log(b);
      if (need)
        NotifyBox(5000, "当前为NTSC制式\n25p/50p不生效\n请切到PAL或改选24/30p");
      else
        NotifyBox(5000, "当前为PAL制式\n24p/30p不生效\n请切到NTSC或改选25/50p");
      return;
    }
  }
  /* 4K 50p 10-bit HEVC needs the encoder untouched since boot (Suite A
   * heap5=166MB layout).  If this boot already recorded, refuse before
   * touching Canon settings so it cannot fail into a black screen. */
  if (fps >= 50 && og_boot_enc_used) {
    NotifyBox(5500, "4K 50p 10bit HEVC 需要冷启动\n本次开机已经录过像\n请关机重开后再开启");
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
      NotifyBox(5000, "制式不对，无法开启\n25p/50p需要PAL制式");
    else if (err == OG_CM_ERR_NEED_NTSC)
      NotifyBox(5000, "制式不对，无法开启\n24p/30p需要NTSC制式");
    else
      NotifyBox(5000, "设置原厂参数失败\n已恢复原厂参数\n详见 OGATE.LOG");
    return;
  }
  og_auto_fps_target = fps;
  og_force_sblob = 0;
  if (fps >= 50) {
    og_allow_hfr = 1;
    og_hfr_10bit = 1;
    if (og_lvl < 61) og_lvl = 61;
    profile = 2;
    ogate_log("preset: auto Canon 4K 50p C-Log3 10bit IPB -> OG HEVC\n");
  } else {
    og_allow_hfr = 0;
    og_hfr_10bit = 0;
    og_lvl = 0;
    profile = 1;
    {
      char b[96];
      snprintf(b, sizeof(b),
               "preset: auto Canon 4K %dp C-Log3 -> OG %dp\n", fps, fps);
      ogate_log(b);
    }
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
        .help = "选好帧率、码率后点“开启”\n自动把机身设为4K 24/25/30/50p\n并打开C-Log3；关闭时恢复原参数",
        .help2 = "帧率需匹配机身制式：\n24p/30p仅NTSC，25p/50p仅PAL\n50p 10bit HEVC 需冷启动",
    },
    {
        .name = "帧率",
        .priv = &og_auto_fps_idx,
        .min = 0,
        .max = 3,
        .choices = (const char *[]){"24p", "25p", "30p", "50p"},
        .select = og_auto_sel_fps,
        .help = "4K 24p / 25p / 30p / 50p\n24p、30p需NTSC；25p、50p需PAL\n50p 为 10bit HEVC，需冷启动\n选好后用“开关”开启\n会自动切换机身录像尺寸与帧率",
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
        .help = "4K Open Gate 3:2（3840×2560）\n支持24p / 25p / 30p / 50p\n24p/30p需NTSC，25p/50p需PAL\n50p 10bit HEVC 需冷启动\n选好帧率/码率后用“开关”一键设置并开启",
        .children = ogate_auto_children,
    },
};


void ogate_menu_register(void) {
  menu_add("Movie", ogate_top_menu, COUNT(ogate_top_menu));
}
