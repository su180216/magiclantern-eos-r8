/* Auto Canon movie-mode switching for the Open Gate auto presets.
 *
 * Saves the current Canon movie record (0x800000C7, 16 bytes), movie crop
 * (0x80020054), C-Log3 (0x8004004D) and video system (0x02040003, 0=NTSC,
 * 1=PAL), then writes the selected 4K/1080p, 24/25/30/50/60p, C-Log3 on/off
 * and high/low IPB mode.  On OFF / failure every saved Canon value is written
 * back after the Open Gate patches are fully reverted.
 *
 * Property evidence (R8 1.5.0 ROM):
 *  - 0xE085B94E prop_get_value(prop, &ptr, &len) returns the live length
 *    (C7 = 16, C-Log3 = 4, crop = 4, video system = 4).
 *  - 0xE09940FE convertMovieKindToParam table 0xE2226924 fills C7:
 *    dword0 = entry+0x28 (fps rounded, 2400 for 23.98), dword1 = entry+0x24
 *    (fps exact, 2398), byte8 = MovieSize (5=4K UHD, 0=1080p), byte9 = Gop 3,
 *    byte10 = container 1, byte11 = Quality (0=high, 1=low).
 *  - 0xE1D914F4 property table maps 0x02040003 to its descriptor; DLT/R6/R8
 *    property.h all define PROP_VIDEO_SYSTEM 0x02040003, 0=NTSC, 1=PAL.
 *  - d10_709 already proves 0x8004004D accepts 0/3 and is writable with
 *    prop_request_change_unfiltered.
 */
#include "ogate_internal.h"

#define OG_CM_PROP_MODE_DX   0x800000C7u
#define OG_CM_PROP_MOVIE_CROP 0x80020054u
#define OG_CM_PROP_CANON_LOG 0x8004004Du
#define OG_CM_PROP_VIDEO_SYSTEM 0x02040003u

#define OG_CM_SIZE_4K        5u   /* 4K UHD */
#define OG_CM_SIZE_FHD       0u   /* 1920x1080 */
#define OG_CM_GOP            3u   /* IPB */
#define OG_CM_CONTAINER      1u

/* Canon MovieKind table (R8 1.5.0 ROM 0xE2226924, 299 x 52 bytes).
 * The C7 validator 0xE0993908 not only compares fps/size/GOP/container/
 * quality, it also expects two live GUI parameters (0x14A and 0x120) to
 * equal entry+0x20 / entry+0x2c.  Building C7 blindly therefore fails on
 * modes whose GUI flags do not match the one hard-coded surrogate (this is
 * why 4K50/PAL worked while 4K60/NTSC and 4K30/NTSC got C7 write FAILED).
 * Pick the exact table entry matching the live GUI flags instead. */
#define OG_CM_MK_BASE        0xE2227EC4u
#define OG_CM_MK_COUNT       194
#define OG_CM_MK_STRIDE      52

static int og_cm_get_bytes(uint32_t prop, void *out, uint32_t want,
                           uint32_t *actual_len);

static int og_cm_gui_get(int id) {
  typedef int (*gui_get_t)(int);
  return ((gui_get_t)(0xE0838742u | 1u))(id);
}

/* Canon's GUI value setter for a single parameter.  This is the path Canon's
 * own menu uses: it updates the GUI value cache AND dispatches the property
 * request (via the E0385E48 GUI->property map).  Writing the video-system
 * property directly only updates 0x02040003; Canon's movie-mode selection
 * still consults the GUI value 0x22E (video system), which is why 4K30/60p
 * stayed clamped to PAL 25p after a direct property write. */
static void og_cm_gui_set(int id, int value) {
  typedef void (*gui_set_t)(int, int);
  ((gui_set_t)(0xE0838550u | 1u))(id, value);
}

/* Canon's official MovieKind apply path (menu "movie recording size"):
 *   1. 0xE0993AC2(kind): fill the movie-size GUI display fields (0xF3..0xFB)
 *   2. 0xE0993ED0(kind): validate against the live GUI flags and return the
 *      canonical MovieKind from the 52-byte table (0 on invalid)
 *   3. 0xE0993B70(kind): commit the movie-mode GUI fields / property
 * Step 3 is the actual apply; 0xE0993AC2 alone only updates UI fields, which
 * is why C7 never changed on the NTSC->PAL switch. */
static int og_cm_apply_kind(uint32_t kind) {
  typedef int (*apply_kind_t)(uint32_t);
  int attempt, canon_kind = 0;
  /* Exact Canon menu flow: 0xE0C63F4A calls 3F82(kind), 4390(kind) and
   * tail-calls 4030(normalized_kind).  4030 commits the kind it is given.
   * After a real PAL/NTSC switch Canon rebuilds its movie-mode list and GUI
   * 0xFD is transiently 0 (1080p); 4390 then normalizes 4K50 (121) to
   * 1080p50 (179).  Never commit that wrong normalized value: wait for the
   * GUI to settle and only commit when 4390 returns the requested kind. */
  for (attempt = 0; attempt < 8; attempt++) {
    if (((apply_kind_t)(0xE0993AC2u | 1u))(kind) != 1)
      return 0;
    canon_kind = ((apply_kind_t)(0xE0993ED0u | 1u))(kind);
    if (canon_kind > 0 && canon_kind == (int)kind) {
      if (attempt)
        ogate_log("canon kind: GUI settled, committing target\n");
      return ((apply_kind_t)(0xE0993B70u | 1u))(kind) == 1;
    }
    {
      char b[96];
      snprintf(b, sizeof(b), "canon kind check %d -> %d (wait GUI)\n",
               (int)kind, canon_kind);
      ogate_log(b);
    }
    msleep(120);
  }
  ogate_log("canon kind: GUI did not settle to target, not committing\n");
  return 0;
}

static int og_cm_find_kind(const uint8_t base[16], int g14a, int g120,
                           uint8_t out[16], uint32_t *out_kind) {
  const volatile uint32_t *tab = (const volatile uint32_t *)(uintptr_t)OG_CM_MK_BASE;
  uint32_t dw0, dw1;
  int i;
  memcpy(&dw0, base, 4);
  memcpy(&dw1, base + 4, 4);
  for (i = 0; i < OG_CM_MK_COUNT; i++) {
    const volatile uint32_t *e = tab + (i * (OG_CM_MK_STRIDE / 4));
    if (e[3] != 0)
      continue;
    if ((uint8_t)e[2] != base[10])
      continue;
    if (e[4] != (uint32_t)base[8])
      continue;
    if (e[9] != dw1 || e[10] != dw0)
      continue;
    if ((uint8_t)e[6] != base[9])
      continue;
    if ((uint8_t)e[7] != base[11])
      continue;
    if ((int)e[8] != g14a || (int)e[11] != g120)
      continue;
    memcpy(out, base, 16);
    out[8] = (uint8_t)e[4];
    out[9] = (uint8_t)e[6];
    out[10] = (uint8_t)e[2];
    out[11] = (uint8_t)e[7];
    if (out_kind)
      *out_kind = (uint32_t)e[0];
    return 1;
  }
  return 0;
}

static int og_cm_saved_valid;
static int og_cm_owned;
static int og_cm_busy;
static uint8_t og_cm_saved_c7[16];
static int og_cm_saved_crop;
static int og_cm_saved_clog;
static int og_cm_saved_vsys;
static int og_cm_saved_kind = -1;
static int og_cm_last_err;

/* Canon C7 fps pair per menu frame rate, decoded from MovieKind entries:
 * dword0 is rounded (2400/3000/6000), dword1 is exact (2398/2997/5994). */
static int og_cm_fps_pair(int fps, uint32_t *dw0, uint32_t *dw1) {
  switch (fps) {
  case 24: *dw0 = 2400; *dw1 = 2398; return 1;
  case 25: *dw0 = 2500; *dw1 = 2500; return 1;
  case 30: *dw0 = 3000; *dw1 = 2997; return 1;
  case 50: *dw0 = 5000; *dw1 = 5000; return 1;
  case 60: *dw0 = 6000; *dw1 = 5994; return 1;
  default: return 0;
  }
}

static int og_cm_vsys_for_fps(int fps) {
  return (fps == 25 || fps == 50) ? 1 : 0; /* 25/50 PAL; 24/30/60 NTSC */
}

int ogate_canon_mode_busy(void) { return og_cm_busy; }
int ogate_canon_mode_owned(void) { return og_cm_owned; }
int ogate_canon_mode_last_error(void) { return og_cm_last_err; }
int ogate_canon_mode_vsys_prop_get(void) {
  int v = -1;
  if (!prop_read_int(OG_CM_PROP_VIDEO_SYSTEM, &v))
    return -1;
  return (v == 0 || v == 1) ? v : -1;
}

int ogate_canon_mode_vsys_gui_get(void) {
  int v = og_cm_gui_get(0x22E);
  return (v == 0 || v == 1) ? v : -1;
}

/* After a manual Canon menu NTSC/PAL change, GUI 0x22E and property
 * 0x02040003 can both stay on the old value until Canon reinitialises.
 * The live movie mode is what Canon is really running: 24/30/60p are
 * NTSC-only, 25/50p are PAL-only.  Use it as the authoritative source when
 * available, falling back to GUI/property only when no live fps is known. */
int ogate_canon_mode_vsys_live_get(void) {
  return ogate_vsys_live();
}

int ogate_canon_mode_vsys_get(void) {
  int live = ogate_canon_mode_vsys_live_get();
  if (live >= 0)
    return live;
  int g = ogate_canon_mode_vsys_gui_get();
  if (g >= 0)
    return g;
  return ogate_canon_mode_vsys_prop_get();
}

int ogate_canon_mode_vsys_ok(int want_vsys) {
  int live = ogate_canon_mode_vsys_live_get();
  int g = ogate_canon_mode_vsys_gui_get();
  int p = ogate_canon_mode_vsys_prop_get();
  if (live >= 0)
    return live == want_vsys;
  if (g < 0 && p < 0)
    return 1;
  return g == want_vsys || p == want_vsys;
}

static int og_cm_get_bytes(uint32_t prop, void *out, uint32_t want,
                           uint32_t *actual_len) {
  typedef int (*prop_get_value_t)(uint32_t, void **, uint32_t *);
  void *data = 0;
  uint32_t len = 0;
  int rc;
  if (actual_len)
    *actual_len = 0;
  if (!out || want == 0)
    return 0;
  rc = ((prop_get_value_t)(0xE085B94Eu | 1u))(prop, &data, &len);
  if (rc != 0 || !data || len == 0)
    return 0;
  if (actual_len)
    *actual_len = len;
  uint32_t n = len < want ? len : want;
  memcpy(out, (const void *)((uint32_t)data & ~0x40000000u), n);
  return n == want;
}

static void og_cm_log_c7(const char *tag, const uint8_t *c7) {
  char b[192];
  uint32_t d0 = 0, d1 = 0;
  if (!c7)
    return;
  memcpy(&d0, c7, 4);
  memcpy(&d1, c7 + 4, 4);
  /* ML's snprintf has no %u: log signed ints so values are really shown. */
  snprintf(b, sizeof(b),
           "canon: %s C7 fps=%d/%d size=%d gop=%d cont=%d q=%d tail=%d,%d,%d,%d\n",
           tag, (int)d0, (int)d1, (int)c7[8], (int)c7[9],
           (int)c7[10], (int)c7[11], (int)c7[12],
           (int)c7[13], (int)c7[14], (int)c7[15]);
  ogate_log(b);
}

/* Single-int property write with readback wait (same proven pattern as
 * d10_709): always send at least one real request, then wait for readback. */
static int og_cm_set_u32_wait(uint32_t prop, int target, int timeout_ms,
                              int req_interval_ms) {
  int t0 = get_ms_clock();
  int last_req = -100000;
  int sent_once = 0;
  if (prop == OG_CM_PROP_CANON_LOG && target != 0 && target != 3)
    return 0;
  if (prop == OG_CM_PROP_MOVIE_CROP && target != 0 && target != 1)
    return 0;
  if (prop == OG_CM_PROP_VIDEO_SYSTEM && target != 0 && target != 1)
    return 0;
  for (;;) {
    int now = get_ms_clock();
    int el = now - t0;
    int cur = -1;
    int ok = prop_read_int(prop, &cur);
    if (ok && cur == target && sent_once)
      return 1;
    if (!RECORDING && el - last_req >= req_interval_ms) {
      int v = target;
      prop_request_change_unfiltered(prop, &v, 4);
      last_req = el;
      sent_once = 1;
    }
    if (el > timeout_ms)
      break;
    msleep(40);
  }
  {
    int cur = -1;
    return prop_read_int(prop, &cur) && cur == target;
  }
}

static int og_cm_c7_wait_exact(const uint8_t target[16], int timeout_ms) {
  int t0 = get_ms_clock();
  for (;;) {
    uint8_t cur[16];
    uint32_t clen = 0;
    if (og_cm_get_bytes(OG_CM_PROP_MODE_DX, cur, 16, &clen) && clen >= 16 &&
        memcmp(cur, target, 16) == 0)
      return 1;
    if (get_ms_clock() - t0 > timeout_ms)
      return 0;
    msleep(40);
  }
}

/* Write the 16-byte 0x800000C7 record and wait until Canon reads back the
 * same first 12 bytes (fps, movie size, GOP, container, quality). */
static int og_cm_c7_set_wait(const uint8_t target[16], int timeout_ms) {
  int t0 = get_ms_clock();
  int last_req = -100000;
  int sent_once = 0;
  for (;;) {
    int now = get_ms_clock();
    int el = now - t0;
    uint8_t cur[16];
    uint32_t clen = 0;
    int ok = og_cm_get_bytes(OG_CM_PROP_MODE_DX, cur, 16, &clen) &&
             clen >= 16;
    if (ok && sent_once && memcmp(cur, target, 12) == 0)
      return 1;
    if (!RECORDING && el - last_req >= 150) {
      prop_request_change_unfiltered(OG_CM_PROP_MODE_DX, target, 16);
      last_req = el;
      sent_once = 1;
    }
    if (el > timeout_ms)
      break;
    msleep(40);
  }
  {
    uint8_t cur[16];
    uint32_t clen = 0;
    return og_cm_get_bytes(OG_CM_PROP_MODE_DX, cur, 16, &clen) &&
           clen >= 16 && memcmp(cur, target, 12) == 0;
  }
}

static int og_cm_wait_live(int fps, int crop, int res4k) {
  int i;
  int tries = (fps >= 50) ? 100 : 30;
  for (i = 0; i < tries; i++) {
    if (is_movie_mode() && (int)video_mode_fps == fps &&
        (int)video_mode_uhd == (res4k ? 1 : 0) &&
        (int)video_mode_crop == crop)
      return 1;
    msleep(80);
  }
  return is_movie_mode() && (int)video_mode_fps == fps &&
         (int)video_mode_uhd == (res4k ? 1 : 0) &&
         (int)video_mode_crop == crop;
}

/* Restore the saved Canon movie record/crop/C-Log3.  Safe to call only when
 * Open Gate patches are not active (or after they were reverted).
 * Returns 1 when every saved value is back / verified, 0 on failure. */
int ogate_canon_mode_restore(int show_msg) {
  int crop, clog, c7ok = 0, crop_ok = 1, clog_ok = 1, cur = -1;
  if (!og_cm_saved_valid || !og_cm_owned) {
    og_cm_busy = 0;
    return 1;
  }
  if (RECORDING) {
    ogate_log("canon restore: refused while RECORDING\n");
    return 0;
  }
  ogate_log("canon restore: begin\n");
  og_cm_busy = 1;
  crop = og_cm_saved_crop;
  clog = og_cm_saved_clog;
  /* Video system is switched manually by the user and is never changed by
   * this module, so it is deliberately not restored here. */
  if (clog == 0 || clog == 3) {
    if (prop_read_int(OG_CM_PROP_CANON_LOG, &cur) && cur == clog) {
      ogate_log("canon restore: C-Log3 already saved value\n");
    } else {
      clog_ok = og_cm_set_u32_wait(OG_CM_PROP_CANON_LOG, clog, 1600, 200);
      if (clog_ok)
        ogate_log("canon restore: C-Log3 written\n");
      else
        ogate_log("canon restore: C-LOG3 RESTORE FAILED\n");
    }
  }
  if (crop == 0 || crop == 1) {
    cur = -1;
    if (prop_read_int(OG_CM_PROP_MOVIE_CROP, &cur) && cur == crop) {
      ogate_log("canon restore: crop already saved value\n");
    } else {
      crop_ok = og_cm_set_u32_wait(OG_CM_PROP_MOVIE_CROP, crop, 1200, 200);
      if (crop_ok)
        ogate_log("canon restore: crop written\n");
      else
        ogate_log("canon restore: CROP WRITE FAILED\n");
    }
  }
  c7ok = 0;
  if (og_cm_saved_kind >= 0 &&
      og_cm_apply_kind((uint32_t)og_cm_saved_kind)) {
    char b[128];
    snprintf(b, sizeof(b),
             "canon restore: MovieKind %d applied via Canon GUI\n",
             og_cm_saved_kind);
    ogate_log(b);
    c7ok = og_cm_c7_wait_exact(og_cm_saved_c7, 1200);
  }
  if (!c7ok)
    c7ok = og_cm_c7_set_wait(og_cm_saved_c7, 2200);
  {
    uint8_t cur7[16];
    uint32_t clen = 0;
    if (og_cm_get_bytes(OG_CM_PROP_MODE_DX, cur7, 16, &clen) && clen >= 16)
      og_cm_log_c7("restored", cur7);
  }
  if (c7ok) {
    ogate_log("canon restore: C7 restored\n");
  } else {
    ogate_log("canon restore: C7 RESTORE FAILED\n");
  }
  og_cm_owned = 0;
  og_cm_saved_valid = 0;
  og_cm_saved_kind = -1;
  og_cm_busy = 0;
  if (show_msg) {
    if (c7ok && crop_ok && clog_ok)
      NotifyBox(3000, "原厂参数已恢复");
    else
      NotifyBox(4500, "原厂参数恢复失败\n请手动检查机身录像设置");
  }
  return (c7ok && crop_ok && clog_ok) ? 1 : 0;
}

/* Discard saved Canon values without writing them (used when the user
 * manually changed the Canon video mode and OG auto-reverted: their new
 * manual choice must not be overwritten with the older saved mode). */
void ogate_canon_mode_discard(void) {
  if (og_cm_owned || og_cm_saved_valid)
    ogate_log("canon discard: user changed mode, kept new Canon settings\n");
  og_cm_owned = 0;
  og_cm_saved_valid = 0;
  og_cm_saved_kind = -1;
  og_cm_busy = 0;
}

/* Save current Canon settings and switch Canon to the requested movie mode:
 * res4k 1=3840x2160 MovieSize 5, 0=1920x1080 MovieSize 0; fps 24/25/30/50/60;
 * clog_on 1=C-Log3 3, 0=C-Log3 0; quality 0=high IPB, 1=low IPB Light.
 * Video system is set first (25/50 PAL, 24/30/60 NTSC).  Returns 1 on success;
 * on failure the saved values are restored. */
int ogate_canon_mode_prepare(int res4k, int fps, int clog_on, int quality) {
  uint8_t c7_old[16];
  uint32_t clen = 0;
  int crop = -1, clog = -1, vsys = -1;
  uint8_t c7_cur[16], target[16];
  uint8_t c7_now[16];
  uint32_t fps0, fps1;
  uint32_t target_kind = 0;
  int have_kind = 0;
  int want_size, want_clog, want_vsys;

  og_cm_last_err = 0;
  if (og_cm_owned) {
    ogate_log("canon prepare: already owned, refusing\n");
    return 0;
  }
  if (!og_cm_fps_pair(fps, &fps0, &fps1) || (res4k != 0 && res4k != 1) ||
      (clog_on != 0 && clog_on != 1) || (quality != 0 && quality != 1)) {
    ogate_log("canon prepare: invalid selection\n");
    return 0;
  }
  memset(c7_old, 0, sizeof(c7_old));
  if (!og_cm_get_bytes(OG_CM_PROP_MODE_DX, c7_old, 16, &clen) || clen < 16) {
    ogate_log("canon prepare: read C7 failed\n");
    return 0;
  }
  if (!prop_read_int(OG_CM_PROP_MOVIE_CROP, &crop) || (crop != 0 && crop != 1)) {
    ogate_log("canon prepare: read crop failed\n");
    return 0;
  }
  if (!prop_read_int(OG_CM_PROP_CANON_LOG, &clog) ||
      (clog != 0 && clog != 3)) {
    ogate_log("canon prepare: read C-Log3 failed (only 0/3 allowed)\n");
    return 0;
  }
  if (!prop_read_int(OG_CM_PROP_VIDEO_SYSTEM, &vsys) || (vsys != 0 && vsys != 1)) {
    ogate_log("canon prepare: read video system failed\n");
    return 0;
  }
  /* Manual NTSC/PAL only: never change the video system.  Refuse before
   * saving anything when the current system cannot provide this fps. */
  want_vsys = og_cm_vsys_for_fps(fps);
  if (!ogate_canon_mode_vsys_ok(want_vsys)) {
    char b[192];
    snprintf(b, sizeof(b),
             "canon prepare: vsys mismatch live=%d gui=%d prop=%d need=%s, refusing\n",
             ogate_canon_mode_vsys_live_get(), ogate_canon_mode_vsys_gui_get(),
             ogate_canon_mode_vsys_prop_get(), want_vsys ? "PAL" : "NTSC");
    ogate_log(b);
    og_cm_last_err = want_vsys ? OG_CM_ERR_NEED_PAL : OG_CM_ERR_NEED_NTSC;
    return 0;
  }

  memcpy(og_cm_saved_c7, c7_old, 16);
  og_cm_saved_crop = crop;
  og_cm_saved_clog = clog;
  og_cm_saved_vsys = vsys;
  og_cm_saved_kind = -1;
  {
    uint8_t oldsel[16];
    uint32_t oldkind = 0;
    int g14a = og_cm_gui_get(0x14A);
    int g120 = og_cm_gui_get(0x120);
    if (og_cm_find_kind(c7_old, g14a, g120, oldsel, &oldkind)) {
      og_cm_saved_kind = (int)oldkind;
      {
        char b[128];
        snprintf(b, sizeof(b), "canon prepare: old MovieKind %d gui %d/%d\n",
                 (int)oldkind, g14a, g120);
        ogate_log(b);
      }
    }
  }
  og_cm_saved_valid = 1;
  og_cm_owned = 1;
  og_cm_log_c7("old", c7_old);
  {
    char b[160];
    snprintf(b, sizeof(b),
             "canon prepare: old crop=%d clog=%d vsys=%d -> %s %dp clog=%d q=%d\n",
             crop, clog, vsys, res4k ? "4K" : "1080p", fps,
             clog_on ? 3 : 0, quality);
    ogate_log(b);
  }

  og_cm_busy = 1;

  /* C-Log3 is set before reading the final C7 template so bytes 12..15
   * (FrameField/ChromaSample/BitDepth) match the active log mode. */
  want_clog = clog_on ? 3 : 0;
  if (clog != want_clog) {
    if (!og_cm_set_u32_wait(OG_CM_PROP_CANON_LOG, want_clog, 1800, 220)) {
      ogate_log("canon prepare: set C-Log3 FAILED\n");
      og_cm_busy = 0;
      ogate_canon_mode_restore(0);
      return 0;
    }
    ogate_log(want_clog ? "canon prepare: C-Log3=3 set\n"
                        : "canon prepare: C-Log3=0 set\n");
  }
  if (crop != 0) {
    if (!og_cm_set_u32_wait(OG_CM_PROP_MOVIE_CROP, 0, 1200, 200)) {
      ogate_log("canon prepare: set crop=0 FAILED\n");
      og_cm_busy = 0;
      ogate_canon_mode_restore(0);
      return 0;
    }
    ogate_log("canon prepare: crop=0 set\n");
  }

  memset(c7_cur, 0, sizeof(c7_cur));
  clen = 0;
  if (!og_cm_get_bytes(OG_CM_PROP_MODE_DX, c7_cur, 16, &clen) || clen < 16) {
    ogate_log("canon prepare: re-read C7 failed\n");
    og_cm_busy = 0;
    ogate_canon_mode_restore(0);
    return 0;
  }
  memcpy(target, c7_cur, 16);
  memcpy(target, &fps0, 4);
  memcpy(target + 4, &fps1, 4);
  want_size = res4k ? OG_CM_SIZE_4K : OG_CM_SIZE_FHD;
  target[8] = (uint8_t)want_size;
  target[9] = OG_CM_GOP;
  target[10] = OG_CM_CONTAINER;
  target[11] = (uint8_t)quality;
  /* Keep bytes 12..15 (FrameField/ChromaSample/BitDepth) from the live
   * record after C-Log3 was applied; never zero them. */
  {
    int g14a = og_cm_gui_get(0x14A);
    int g120 = og_cm_gui_get(0x120);
    uint8_t sel[16];
    uint32_t kind = 0;
    char b[160];
    if (og_cm_find_kind(target, g14a, g120, sel, &kind)) {
      memcpy(target, sel, 16);
      target_kind = kind;
      have_kind = 1;
      snprintf(b, sizeof(b),
               "canon target: MovieKind %d matches gui %d/%d\n",
               (int)kind, g14a, g120);
      ogate_log(b);
    } else {
      /* No automatic video-system toggle any more: the user switches
       * NTSC/PAL manually, so a missing kind here is just a warning. */
      {
        char b[160];
        snprintf(b, sizeof(b),
                 "canon target: WARNING no MovieKind for gui %d/%d\n",
                 g14a, g120);
        ogate_log(b);
      }
      if (og_cm_find_kind(target, g14a, g120, sel, &kind)) {
        memcpy(target, sel, 16);
        target_kind = kind;
        have_kind = 1;
        snprintf(b, sizeof(b),
                 "canon target: after revalidate MovieKind %d gui %d/%d\n",
                 (int)kind, g14a, g120);
        ogate_log(b);
      } else {
        snprintf(b, sizeof(b),
                 "canon target: WARNING no MovieKind for gui %d/%d\n",
                 g14a, g120);
        ogate_log(b);
      }
    }
  }
  og_cm_log_c7("target", target);

  /* Primary path: let Canon apply the exact MovieKind through its own GUI
   * entry (same path as the camera's movie-size menu).  Direct C7 property
   * writes were clamped by Canon when the video system change had not gone
   * through its GUI state (4K30/60p -> PAL 25p).  Keep the old direct write
   * as fallback so 4K50/25p behaviour is never lost. */
  {
    int applied = 0;
    if (have_kind) {
      char b[128];
      if (og_cm_apply_kind(target_kind)) {
        snprintf(b, sizeof(b),
                 "canon prepare: MovieKind %d applied via Canon GUI\n",
                 (int)target_kind);
        ogate_log(b);
        /* 50p HEVC reconfigures the encoder; give Canon time to finish before
         * falling back to a direct C7 write (that fallback during the transition
         * can wedge the movie task). */
        applied = og_cm_c7_wait_exact(target, fps >= 50 ? 5000 : 1200);
        if (!applied)
          ogate_log("canon prepare: GUI apply C7 readback timeout, trying direct C7\n");
      } else {
        ogate_log("canon prepare: Canon GUI MovieKind apply rejected\n");
      }
    }
    if (!applied) {
      if (!og_cm_c7_set_wait(target, 2200)) {
        ogate_log("canon prepare: C7 write FAILED\n");
        og_cm_busy = 0;
        ogate_canon_mode_restore(0);
        return 0;
      }
      ogate_log("canon prepare: C7 written\n");
    } else {
      ogate_log("canon prepare: C7 written via Canon GUI\n");
    }
  }

  /* Wait for Canon's live mode notification (video_mode_fps). */
  if (!og_cm_wait_live(fps, 0, res4k)) {
    char b[160];
    snprintf(b, sizeof(b),
             "canon prepare: live wait failed movie=%d uhd=%d crop=%d fps=%d\n",
             is_movie_mode(), (int)video_mode_uhd,
             (int)video_mode_crop, (int)video_mode_fps);
    ogate_log(b);
    og_cm_busy = 0;
    ogate_canon_mode_restore(0);
    return 0;
  }
  {
    char b[128];
    snprintf(b, sizeof(b), "canon prepare: live mode %s %dp crop0 confirmed\n",
             res4k ? "4K" : "1080p", fps);
    ogate_log(b);
  }

  memset(c7_now, 0, sizeof(c7_now));
  clen = 0;
  if (og_cm_get_bytes(OG_CM_PROP_MODE_DX, c7_now, 16, &clen) && clen >= 16) {
    og_cm_log_c7("now", c7_now);
    if (c7_now[8] != (uint8_t)want_size) {
      ogate_log("canon prepare: C7 MovieSize not accepted, restoring\n");
      og_cm_busy = 0;
      ogate_canon_mode_restore(0);
      return 0;
    }
  }

  og_cm_busy = 0;
  return 1;
}
