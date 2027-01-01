/* Open Gate 10-bit QP range, merged from ogqpmax.
 *
 * The old ogqpmax module guessed whether Open Gate was active by reading
 * 0xE1393CD0/0xE1393CB4 (the slot-row words patched by ogate) from another
 * module context.  In the 1.0 card logs it never entered its write path
 * (OGQPMAX.LOG only had "REC start: range=0").  Here the state comes from
 * ogate's own applied flags, so there is no cross-module visibility guess.
 *
 * RAM only: QcInitParam in Canon's Sitter image is patched after the copy
 * wrapper 0xE0536E28 loads it.  ROM and flash are never written.
 */

#include "ogate_internal.h"

#define ROM_IMG_LEN_ADDR  0xE1D11EC8u
#define ROM_IMG           0xE1D11ECCu
#define IMG_LEN           0x5A5F8u
#define RAM_IMG_PTR       0x00012404u
#define ENC_USE_COUNT     0x00004F20u
#define ENC_EVENT_OBJ     0x0001C888u

#define OFF_CODE          0x406B8u
#define OFF_CODE_END      0x40980u
#define OFF_A             0x407D4u
#define OFF_B             0x407F8u
#define BLK_WORDS         3

static const uint32_t img_head[3] = { 0x00000106, 0x60013FB0, 0xA0FFFF01 };
static const uint32_t stock_a[BLK_WORDS] = { 0xC220D660, 0x41E19FA6, 0x5627B24A };
static const uint32_t stock_b[BLK_WORDS] = { 0xB14A38A1, 0x2F254A42, 0xC84168E7 };

struct og_qp_range { int8_t min, max; };
static const struct og_qp_range og_qp_ranges[] = {
    { -7, 51 },
    { 12, 20 },
    { 10, 24 },
    {  8, 28 },
};
#define OG_QP_NUM_RANGES ((int)(sizeof(og_qp_ranges) / sizeof(og_qp_ranges[0])))

enum {
    OGQ_ST_CHECKING = -100,
    OGQ_ST_BAD_ROM,
    OGQ_ST_NO_IMAGE,
    OGQ_ST_BAD_RAM,
    OGQ_ST_UNKNOWN,
};

static volatile int ogq_live = OGQ_ST_CHECKING;
static volatile int ogq_waiting = 0;
static int ogq_idle_ticks = 0;
static int ogq_write_failed = 0;
static int ogq_uninstall_pending = 0;
static int ogq_legacy_checked = 0;
static int ogq_legacy_present = 0;
static int ogq_conflict_refused = 0;
static int og_qp_auto_active = 0;
static int og_qp_auto_on = 0;
static int og_qp_clog_on = 0;

/* Auto mode binds anti-stripe QP to C-Log: C-Log ON uses QP 12..20, C-Log
 * OFF disables QP (and removes the Sitter hook).  This also stops 8-bit
 * H.264 4K50 from getting a 10-bit QP patch by mistake. */
void ogate_qp_set_auto(int active, int on)
{
    og_qp_auto_active = active ? 1 : 0;
    og_qp_auto_on = on ? 1 : 0;
}

static char ogq_logbuf[2048];
static int ogq_loglen = 0;
static int ogq_log_hold = 0;

static uint32_t ogq_rd32(uint32_t a) { return *(volatile uint32_t *)(uintptr_t)a; }
static void ogq_wr32(uint32_t a, uint32_t v) { *(volatile uint32_t *)(uintptr_t)a = v; }

#define ogq_log(fmt, ...) do { \
    int room_ = (int)sizeof(ogq_logbuf) - ogq_loglen; \
    if (room_ > 200) \
        ogq_loglen += snprintf(ogq_logbuf + ogq_loglen, 200, \
                               "%d ms: " fmt "\n", (int)get_ms_clock(), ## __VA_ARGS__); \
} while (0)

static void ogq_flush_log(void)
{
    FILE *f;
    if (!ogq_loglen || RECORDING) return;
    if (ogq_log_hold > 0) { ogq_log_hold--; return; }
    f = FIO_CreateFileOrAppend("ML/LOGS/OGQPMAX.LOG");
    if (f) {
        FIO_WriteFile(f, ogq_logbuf, ogq_loglen);
        FIO_CloseFile(f);
    }
    ogq_loglen = 0;
}

static int enc_stopped(void)
{
    return ogq_rd32(ENC_USE_COUNT) == 0 && ogq_rd32(ENC_EVENT_OBJ) == 0;
}

static void make_patch(int idx, uint32_t a[BLK_WORDS], uint32_t b[BLK_WORDS])
{
    uint32_t mx, mn;
    int i;
    for (i = 0; i < BLK_WORDS; i++) { a[i] = stock_a[i]; b[i] = stock_b[i]; }
    if (idx <= 0 || idx >= OG_QP_NUM_RANGES) return;

    mx = (uint32_t)(og_qp_ranges[idx].max + 12);
    mn = (uint32_t)(og_qp_ranges[idx].min + 12);

    a[0] = 0x0000A0E2u | (mx << 16) | ((0x0Cu | (mn & 0x70u)) << 24);
    a[1] = (((mn & 0x0Fu) << 4) | 0x0Cu) | (0x13D8u << 8) | (0x3Du << 24);
    a[2] = (stock_a[2] & 0xFFFFFF00u) | 0xF0u;

    b[0] = 0x8C054D66u;
    b[1] = 0xC912E92Bu;
    b[2] = (stock_b[2] & 0xFFFFFF00u) | 0x22u;
}

static int words_equal(uint32_t addr, const uint32_t *w)
{
    int i;
    for (i = 0; i < BLK_WORDS; i++)
        if (ogq_rd32(addr + 4 * i) != w[i]) return 0;
    return 1;
}

static uint32_t ram_image(void)
{
    uint32_t p = ogq_rd32(RAM_IMG_PTR);
    if (p < 0x40000000u || p > 0x80000000u - IMG_LEN || (p & 0x1Fu)) return 0;
    return p;
}

static int read_state(void)
{
    uint32_t ram, o;
    uint32_t a[BLK_WORDS], b[BLK_WORDS];
    int i;

    if (ogq_rd32(ROM_IMG_LEN_ADDR) != IMG_LEN ||
        !words_equal(ROM_IMG, img_head) ||
        !words_equal(ROM_IMG + OFF_A, stock_a) ||
        !words_equal(ROM_IMG + OFF_B, stock_b))
        return OGQ_ST_BAD_ROM;

    ram = ram_image();
    if (!ram) return OGQ_ST_NO_IMAGE;

    for (o = 0; o < 64; o += 4)
        if (ogq_rd32(ram + o) != ogq_rd32(ROM_IMG + o)) return OGQ_ST_BAD_RAM;
    for (o = OFF_CODE; o < OFF_CODE_END; o += 4) {
        if (o >= OFF_A && o < OFF_A + 4 * BLK_WORDS) continue;
        if (o >= OFF_B && o < OFF_B + 4 * BLK_WORDS) continue;
        if (ogq_rd32(ram + o) != ogq_rd32(ROM_IMG + o)) return OGQ_ST_BAD_RAM;
    }

    for (i = 0; i < OG_QP_NUM_RANGES; i++) {
        make_patch(i, a, b);
        if (words_equal(ram + OFF_A, a) && words_equal(ram + OFF_B, b)) return i;
    }
    return OGQ_ST_UNKNOWN;
}

static void log_bytes(const char *when, uint32_t ram)
{
    ogq_log("  %s [%08x]=%08x %08x %08x [%08x]=%08x %08x %08x", when,
            ram + OFF_A, ogq_rd32(ram + OFF_A), ogq_rd32(ram + OFF_A + 4),
            ogq_rd32(ram + OFF_A + 8),
            ram + OFF_B, ogq_rd32(ram + OFF_B), ogq_rd32(ram + OFF_B + 4),
            ogq_rd32(ram + OFF_B + 8));
}

static int write_range(int idx, int force)
{
    uint32_t ram = ram_image();
    uint32_t a[BLK_WORDS], b[BLK_WORDS];
    uint32_t old;
    int i, ok = 0;

    if (!ram || idx < 0 || idx >= OG_QP_NUM_RANGES) return 0;
    make_patch(idx, a, b);
    log_bytes("before", ram);

    old = cli();
    if ((force && !RECORDING) || (enc_stopped() && !RECORDING)) {
        for (i = 0; i < BLK_WORDS; i++) {
            ogq_wr32(ram + OFF_A + 4 * i, a[i]);
            ogq_wr32(ram + OFF_B + 4 * i, b[i]);
        }
        (void)ogq_rd32(ram + OFF_B + 4 * (BLK_WORDS - 1));
        ok = 1;
    }
    sei(old);

    if (ok) {
        uint32_t cl = (ram + OFF_A) & ~31u;
        uint32_t sz = (ram + OFF_B + 4 * BLK_WORDS) - cl;
        dcache_clean_multicore(cl, sz);
        ogq_log("cache clean %08x size %d (alias %08x phys-mask %08x)",
                cl, (int)sz, ram, ram & ~0x40000000u);
    }
    log_bytes("after ", ram);
    return ok;
}

static void track_recording(void)
{
    static int was_rec = 0, at_start, max_count, saw_obj;
    int rec = RECORDING ? 1 : 0;

    if (rec) {
        int c = (int)ogq_rd32(ENC_USE_COUNT);
        if (!was_rec) {
            at_start = ogq_live; max_count = 0; saw_obj = 0;
            ogq_log("REC start: range=%d image=%08x phys-mask=%08x",
                    ogq_live, ram_image(), ram_image() & ~0x40000000u);
        }
        if (c > max_count) max_count = c;
        if (ogq_rd32(ENC_EVENT_OBJ)) saw_obj = 1;
    } else if (was_rec) {
        struct card_info *card = get_shooting_card();
        ogq_log("REC ended: file_number=%d range at start=%d at end=%d "
                "(0=OFF 1=12-20 2=10-24 3=8-28) enc count=%d obj=%d",
                card ? card->file_number : -1, at_start, ogq_live, max_count,
                saw_obj);
        ogq_log_hold = 3;
    }
    was_rec = rec;
}

/* Internal state, not ROM words: no cross-module visibility issue. */
static int og_qp_active(void)
{
    return og_slot_applied || og_sblob_applied ||
           (og_encpool_applied && og_th > 2160);
}

/* The old standalone ML/MODULES/ogqpmax.mo installs the same Sitter copy hook
 * (0xE0536E28) and owns its own on/off state.  When both modules are loaded
 * they fight over the hook and toggle QP 0<->1 every second (OGQPMAX.LOG
 * 2026-12-29: 'Sitter hook refused' and alternating set range lines), which
 * blacks out the 10-bit HEVC preview.  Detect the legacy module once in normal
 * task context and stay completely out of QP if it is present. */
static int ogq_probe_legacy(void)
{
    uint32_t sz = 0;
    if (ogq_legacy_checked)
        return ogq_legacy_present;
    if (RECORDING || !ogate_safe_point())
        return 1; /* not safe to read card yet: stay out of QP */
    ogq_legacy_checked = 1;
    if (FIO_GetFileSize("ML/MODULES/ogqpmax.mo", &sz) == 0 && sz > 0) {
        ogq_legacy_present = 1;
        ogq_log("legacy ML/MODULES/ogqpmax.mo found - QP disabled to avoid hook conflict");
        ogq_flush_log();
    }
    return ogq_legacy_present;
}

int ogate_qp_wanted(void)
{
    if (ogq_legacy_present || ogq_conflict_refused)
        return 0;
    if (!og_qp_active())
        return 0;
    if (og_qp_auto_active)
        return og_qp_auto_on ? 1 : 0;
    /* Manual presets: never apply the 10-bit HEVC QP patch to 8-bit H.264
     * (Canon C-Log3 = 3 is 10-bit HEVC; C-Log3 = 0 is 8-bit H.264). */
    if (!og_qp_clog_on)
        return 0;
    if (og_qp_range <= 0 || og_qp_range >= OG_QP_NUM_RANGES)
        return 0;
    return og_qp_range;
}

typedef uint32_t (*ogq_sitter_copy_cb_t)(uint32_t dst, uint32_t src, uint32_t len,
                                         uint32_t a3, uint32_t a4);
static volatile uint32_t ogq_sitter_hits;
static volatile uint32_t ogq_sitter_last_idx;
static int ogq_sitter_hook_installed;
static int ogq_sitter_hook_tries;

__attribute__((noinline))
static uint32_t ogq_sitter_copy_wrap(ogq_sitter_copy_cb_t copy_fn, uint32_t dst_ram)
{
    uint32_t ret, idx, a[BLK_WORDS], b[BLK_WORDS];
    int i;

    ogq_wr32(0x12404u, dst_ram);
    ret = copy_fn(dst_ram, ROM_IMG, ogq_rd32(ROM_IMG_LEN_ADDR), 0, 0);
    idx = (uint32_t)ogate_qp_wanted();
    make_patch((int)idx, a, b);
    for (i = 0; i < BLK_WORDS; i++) {
        ogq_wr32(dst_ram + OFF_A + 4 * i, a[i]);
        ogq_wr32(dst_ram + OFF_B + 4 * i, b[i]);
    }
    (void)ogq_rd32(dst_ram + OFF_B + 4 * (BLK_WORDS - 1));
    {
        uint32_t cl = (dst_ram + OFF_A) & ~31u;
        uint32_t sz = (dst_ram + OFF_B + 4 * BLK_WORDS) - cl;
        dcache_clean_multicore(cl, sz);
    }
    ogq_sitter_last_idx = idx;
    ogq_sitter_hits++;
    return ret;
}

static void ogq_install_sitter_hook(void)
{
    struct patch ps[2];
    uint32_t a = 0xE0536E28u;
    uint32_t lit_addr = a + 0x0Cu;
    uint32_t want0;
    int rc;

    if (ogq_sitter_hook_installed || ogq_sitter_hook_tries >= 10)
        return;
    if (!ogate_qp_wanted() || !ogate_safe_point())
        return;

    want0 = 0x4607B5F8u;
    if (ogq_rd32(a) != want0) {
        uint32_t w0 = ogq_rd32(a);
        if (w0 == 0x47184B02u &&
            ogq_rd32(lit_addr) == (uint32_t)(uintptr_t)ogq_sitter_copy_wrap) {
            ogq_sitter_hook_installed = 1;
            return;
        }
        ogq_conflict_refused = 1;
        ogq_sitter_hook_tries = 10;
        ogq_log("Sitter hook refused: word0 %08x (conflict - disable old ogqpmax.mo)", w0);
        ogq_flush_log();
        return;
    }

    memset(ps, 0, sizeof(ps));
    {
        uint16_t h0[2] = { 0x4B02u, 0x4718u };
        ps[0].addr = (uint8_t *)(uintptr_t)a;
        ps[0].old_value = want0;
        memcpy(&ps[0].new_value, h0, 4);
        ps[0].size = 4;
        ps[0].is_instruction = 0;
        ps[0].keep_rom_memtype = 1;
        ps[0].description = "ogate qp sitter hook jmp";
    }
    ps[1].addr = (uint8_t *)(uintptr_t)lit_addr;
    ps[1].old_value = ogq_rd32(lit_addr);
    ps[1].new_value = (uint32_t)(uintptr_t)ogq_sitter_copy_wrap;
    ps[1].size = 4;
    ps[1].is_instruction = 0;
    ps[1].keep_rom_memtype = 1;
    ps[1].description = "ogate qp sitter hook ptr";

    ogq_sitter_hook_tries++;
    rc = mmu_reserve_pages_for_patches(ps, 2);
    if (rc != 0) {
        ogq_log("Sitter hook reserve rc=%d (retry later)", rc);
        return;
    }
    rc = apply_patches(ps, 2);
    if (rc == E_PATCH_OK) {
        ogq_sitter_hook_installed = 1;
        ogq_log("Sitter copy hook installed (2 slots) @%08x fn=%08x", a,
                ps[1].new_value);
    } else {
        ogq_log("Sitter hook apply rc=%d", rc);
    }
}

static void ogq_uninstall_hook(void)
{
    if (!ogq_sitter_hook_installed)
        return;
    ogate_unpatch((uintptr_t)0xE0536E28u);
    ogate_unpatch((uintptr_t)0xE0536E34u);
    ogq_sitter_hook_installed = 0;
    ogq_sitter_hook_tries = 0;
    ogq_log("Sitter copy hook removed");
}

void ogate_qp_tick(void)
{
    int want, live, clog = -1;

    if (prop_read_int(0x8004004Du, &clog))
        og_qp_clog_on = (clog == 3);
    else
        og_qp_clog_on = 0;
    if (ogq_probe_legacy() || ogq_conflict_refused) {
        ogq_waiting = 0;
        ogq_idle_ticks = 0;
        return;
    }
    want = ogate_qp_wanted();
    live = read_state();

    if (live < 0 && live != ogq_live)
        ogq_log("state %d: nothing will be written (image=%08x)", live,
                ram_image());
    ogq_live = live;
    track_recording();

    if (want > 0)
        ogq_install_sitter_hook();

    if (want < 0 || want >= OG_QP_NUM_RANGES || live < 0 || live == want) {
        ogq_waiting = 0;
        ogq_idle_ticks = 0;
        if (live == want) ogq_write_failed = 0;
    } else if (RECORDING || !enc_stopped()) {
        if (!ogq_waiting)
            ogq_log("waiting: encoder in use (count=%d obj=%x)",
                    ogq_rd32(ENC_USE_COUNT), ogq_rd32(ENC_EVENT_OBJ));
        ogq_waiting = 1;
        ogq_idle_ticks = 0;
    } else if (++ogq_idle_ticks >= 1) {
        ogq_idle_ticks = 0;
        ogq_waiting = 0;
        ogq_log("set range %d -> %d (QP %d..%d), image at %08x",
                live, want, og_qp_ranges[want].min, og_qp_ranges[want].max,
                ram_image());
        write_range(want, 0);
        ogq_live = read_state();
        ogq_write_failed = (ogq_live != want);
        ogq_log("%s, encoder %s", ogq_write_failed ? "FAILED" : "verified",
                enc_stopped() ? "still stopped" : "STARTED MEANWHILE");
    }

    /* Removing the hook as soon as QP is no longer wanted also covers
     * C-Log OFF / auto off and manual QP turned off. */
    if (want <= 0 && ogq_sitter_hook_installed && enc_stopped() && !RECORDING)
        ogq_uninstall_pending = 1;

    if (ogq_uninstall_pending && enc_stopped() && !RECORDING) {
        if (read_state() > 0)
            write_range(0, 0);
        ogq_uninstall_hook();
        ogq_uninstall_pending = 0;
        ogq_live = read_state();
    }
    ogq_flush_log();
}

/* Called when ogate successfully applied/reverted and from deinit. */
void ogate_qp_arm(void)
{
    if (ogq_probe_legacy() || ogq_conflict_refused) {
        ogq_idle_ticks = 0;
        ogq_waiting = 0;
        return;
    }
    ogq_idle_ticks = 0;
    ogq_waiting = 0;
    ogq_uninstall_pending = 0; /* re-enabled after a deferred revert */
    ogq_install_sitter_hook();
    ogate_qp_tick();
}

void ogate_qp_revert(int force)
{
    if (!ogq_legacy_checked && ogq_probe_legacy()) {
        ogq_uninstall_pending = 0;
        return;
    }
    if (ogq_legacy_present || ogq_conflict_refused) {
        ogq_uninstall_pending = 0;
        return;
    }
    if (!ogq_sitter_hook_installed && read_state() <= 0) {
        ogq_uninstall_pending = 0;
        return;
    }
    if (force ? !RECORDING : (enc_stopped() && !RECORDING)) {
        if (read_state() > 0)
            write_range(0, force);
        ogq_uninstall_hook();
        ogq_uninstall_pending = 0;
        ogq_live = read_state();
        ogq_log("revert to stock done, live=%d", ogq_live);
        ogq_flush_log();
    } else {
        /* Keep the hook until the next safe stop so the next Sitter copy gets
         * stock code; tick will restore and remove it. */
        ogq_uninstall_pending = 1;
        ogate_log("qp revert deferred: encoder in use\n");
    }
}

MENU_UPDATE_FUNC(ogate_qp_update)
{
    int live = ogq_live;

    if (ogq_legacy_present)
        MENU_SET_WARNING(MENU_WARN_NOT_WORKING,
                         "检测到旧ogqpmax.mo冲突，QP已停用");
    else if (ogq_conflict_refused)
        MENU_SET_WARNING(MENU_WARN_NOT_WORKING,
                         "Sitter钩子被占用，QP已停用");
    else if (live == OGQ_ST_CHECKING)
        MENU_SET_WARNING(MENU_WARN_NOT_WORKING, "正在检查，请稍候");
    else if (live == OGQ_ST_NO_IMAGE)
        MENU_SET_WARNING(MENU_WARN_NOT_WORKING,
                         "编码镜像尚未进入内存，未修改");
    else if (live < 0)
        MENU_SET_WARNING(MENU_WARN_NOT_WORKING,
                         "固件校验失败(%d)，未修改", live);
    else if (ogq_write_failed)
        MENU_SET_WARNING(MENU_WARN_NOT_WORKING, "写入失败，请勿录像");
    else if (live != ogate_qp_wanted())
        MENU_SET_WARNING(MENU_WARN_NOT_WORKING,
                         ogq_waiting ? "等待：编码器正在使用"
                                     : "正在应用，请等2-3秒");
    else if (live == 0)
        MENU_SET_WARNING(MENU_WARN_INFO,
                         og_qp_auto_active
                             ? (og_qp_auto_on ? "自动：随C-Log开启"
                                              : "自动：C-Log关，已停用")
                             : (og_qp_range ? "Open Gate+10bit开启后才会生效"
                                            : "原厂限制（未启用去横纹）"));
    else
        MENU_SET_WARNING(MENU_WARN_INFO, "下段视频生效：QP %d-%d",
                         og_qp_ranges[live].min, og_qp_ranges[live].max);
}
