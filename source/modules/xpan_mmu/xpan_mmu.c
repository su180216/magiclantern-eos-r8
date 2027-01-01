/** Native Multi-Aspect LiveView + JPEG for Canon EOS R8 1.6.0
 *
 * TWO independent things, both opt-in, neither touching an interrupt:
 *
 * 1. STILL PIPELINE (18 ROM words, 2 pages, dynamic multi-page MMU)
 *      Page 0xE1F80000: Resizer/Cropper (3 mirrors: y0, H)
 *                       Engine::StlJpegEncMain1 (L / M1 / S1 / S2 heights)
 *      Page 0xE22D0000: Engine::H2SO Develop -> JPEG handoff (8 records: H)
 *    Verified on hardware: IMG_7315..7318 came out 6000x2512 / 2560 / 2208 and
 *    stock 6000x3368 after OFF, straight from Canon's own encoder.
 *
 * 2. LIVEVIEW WINDOW (18 RAM words in Canon's .data frame-row table)
 *    Canon reaches the frame-row table through the function at 0xE0946C50, which
 *    returns  base + index*48  with base = 0x00022AC4 (RAM .data; the ROM twin at
 *    0xE233735C is only the initialiser). Each row is 12 u32:
 *        (panel w,h)(VRAM w,h)(area w,h)(window w,h)(x,y in area)(x,y in VRAM)
 *    The stock 16:9 rows keep AREA full and shrink WINDOW, so letterboxing any
 *    aspect means rewriting exactly window height (w7) and the two y values
 *    (w9, w11) - the same three words canon-r5-mod rewrites in frame_row.c.
 *    Addresses were dumped from the camera image and are byte-identical across
 *    boots (3 runs, same hash). Six rows cover LCD and both EVF windows:
 *        LCD  900x600  normal row 1  @0x00022AF4   reduced row 6  @0x00022BE4
 *        EVF1 1024x682 normal row 11 @0x00022CD4   reduced row 16 @0x00022DC4
 *        EVF2 900x600  normal row 21 @0x00022EB4   reduced row 26 @0x00022FA4
 *    A second set (rows 4 / 14 / 24) keeps AREA == WINDOW and is offered as an
 *    alternative because it is not yet known which set stills LiveView uses.
 *
 * Every write verifies the stock value first and refuses on any mismatch, so a
 * different firmware simply does nothing instead of corrupting a structure.
 * Nothing here registers a CBR: an earlier CBR_VSYNC overlay crashed the camera
 * in interrupt context (AutoExposure::AEWBState.c:765), so that path is gone.
 */

#include <module.h>
#include <dryos.h>
#include <menu.h>
#include <config.h>
#include <patch.h>
#include <stdio.h>
#include <string.h>
#include <propvalues.h>
#include <fio-ml.h>

/* Prerequisites that must be stock before touching the still pipeline.  The
 * ogate module's Open Gate patches change the sensor window (3368 -> 4000) and
 * OutImageSize (3496 -> 4120); applying an XPan crop on top of those yields a
 * wrong, off-centre band - previously it failed silently. */
#define XPAN_SENWIN_ADDR   0xE1035C48u   /* 1.5: 0xE10349D0 */
#define XPAN_SENWIN_STOCK  0x0D2816C8u   /* {5832, 3368} */
#define XPAN_IMGH_ADDR     0xE1F65D18u   /* 1.5: 0xE1F64788, OutImageSize col6 H */
#define XPAN_IMGH_STOCK    3496u
#define XPAN_OG_PBIDX_ADDR 0xE0B219CCu   /* 1.5: 0xE0B195DC, same as 1.6 OG_PB_SIZEIDX */
#define XPAN_OG_PBIDX_STK  0xD1076F07u   /* patched whenever ogate is active */

struct aspect_preset {
    const char *name;
    uint32_t y0, h_l, h_m1, h_s1, h_s2;   /* still pipeline */
};

/* h_l is a multiple of 16 (JPEG MCU); y0 = 316 + (3368 - h_l) / 2;
 * M1/S1/S2 = round16(stock * h_l / 3368). Asserted by scripts/test_xpan_presets.py. */
static const struct aspect_preset presets[] = {
    { "关闭（16:9 原厂）",  316, 3368, 2240, 1680, 1344 },
    { "65:24 XPan",    896, 2208, 1472, 1104,  880 },
    { "2.39:1 宽银幕",      744, 2512, 1664, 1248, 1008 },
    { "2.35:1 电影宽银幕",  720, 2560, 1696, 1280, 1024 },
    { "2.00:1 宽屏",    496, 3008, 2000, 1504, 1200 },
    { "1.85:1 电影画幅",    376, 3248, 2160, 1616, 1296 },
    { "3:1 全景",      1000, 2000, 1328,  992,  800 },
};

/* 取景框遮幅固定默认开启（1=默认行，失败回退 2=备用行） */
static const char *xpan_choices[8];

static void xpan_build_choices(void)
{
    int n = (int)(sizeof(presets) / sizeof(presets[0]));
    for (int i = 0; i < n; i++) xpan_choices[i] = presets[i].name;
    xpan_choices[n] = NULL;
}

static int xpan_lv_mode = 1;
static CONFIG_INT("xpan.enable", xpan_enable, 0);
static CONFIG_INT("xpan.ratio", xpan_sel, 1);

static int xpan_mode = 0;      /* applied preset index (0 = stock) */
static int xpan_applied = 0;   /* still pipeline currently patched */
static char xpan_logbuf[2048];

extern int mmu_reserve_pages_for_patches(const struct patch *patches, uint32_t count);

/* R8_150.sym exports the ROM routine, not ML's sync_caches() wrapper (linking
 * sync_caches left the module unloadable: "MISSING: sync_caches"). dcache_clean
 * writes the changed lines back to memory, which is what Canon's reads need. */
extern void dcache_clean(uint32_t addr, uint32_t size);

/* covers every liveview row we touch: 0x00022ACC .. 0x00022FA8
 * (1.6 frame-row table base 0x00022A9C = 1.5 base 0x00022AC4 - 0x28) */
#define LV_FLUSH_ADDR 0x00022A98u
#define LV_FLUSH_SIZE 0x00000560u
static void lv_flush(void) { dcache_clean(LV_FLUSH_ADDR, LV_FLUSH_SIZE); }

static uint32_t rd32(uint32_t a) { return *(volatile uint32_t *)a; }

static int xpan_selftest_active = 0;
static int xpan_log_to_sd = 0;

static void xpan_log(const char *s)
{
    size_t used, len;
    FILE *f;

    /* Never do synchronous SD card I/O during live menu clicks on the camera:
     * FAT32 FIO_CreateFile/Write/Close stalls for tens of ms while LiveView
     * interrupts (INT-10h/INT-84h) are active. Only write to SD in CI selftest. */
    if (!xpan_selftest_active && !xpan_log_to_sd) return;

    used = strlen(xpan_logbuf);
    len = strlen(s);
    if (used + len + 1 >= sizeof(xpan_logbuf)) { xpan_logbuf[0] = 0; used = 0; }
    memcpy(xpan_logbuf + used, s, len + 1);
    f = FIO_CreateFile("ML/LOGS/XPAN_MMU.LOG");
    if (!f) return;
    FIO_WriteFile(f, xpan_logbuf, (int)(used + len));
    FIO_CloseFile(f);
}

/* ------------------------------------------------------------------ still */

#define P32(addr_u, old_u, new_u, desc_s) \
    { .addr = (uint8_t *)(addr_u), .old_value = (old_u), .new_value = (new_u), \
      .size = 4, .keep_rom_memtype = 1, .description = (desc_s) }

static struct patch xpan_patches[] = {
    /* 0..5 - Page 0xE1F80000, Resizer/Cropper, 3 mirrors of (y0, H) */
    P32(0xE1F8F6ACu,  316u,  896u, "resizer1 y0"),
    P32(0xE1F8F6B4u, 3368u, 2208u, "resizer1 H"),
    P32(0xE1F8F9ACu,  316u,  896u, "resizer2 y0"),
    P32(0xE1F8F9B4u, 3368u, 2208u, "resizer2 H"),
    P32(0xE1F8FA6Cu,  316u,  896u, "resizer3 y0"),
    P32(0xE1F8FA74u, 3368u, 2208u, "resizer3 H"),
    /* 6..9 - Page 0xE1F90000, StlJpegEncMain1 L / M1 / S1 / S2 */
    P32(0xE1F90A90u, 3368u, 2208u, "StlJpegEnc L H"),
    P32(0xE1F90BD0u, 2240u, 1472u, "StlJpegEnc M1 H"),
    P32(0xE1F90D10u, 1680u, 1104u, "StlJpegEnc S1 H"),
    P32(0xE1F90E50u, 1344u,  880u, "StlJpegEnc S2 H"),
    /* 10..17 - Page 0xE22D0000, H2SO Develop -> JPEG handoff */
    P32(0xE22DD02Cu, 3368u, 2208u, "H2SO[0] H"),
    P32(0xE22DD03Cu, 3368u, 2208u, "H2SO[1] H"),
    P32(0xE22DD18Cu, 3368u, 2208u, "H2SO[2] H"),
    P32(0xE22DD19Cu, 3368u, 2208u, "H2SO[3] H"),
    P32(0xE22DD2ECu, 3368u, 2208u, "H2SO[4] H"),
    P32(0xE22DD2FCu, 3368u, 2208u, "H2SO[5] H"),
    P32(0xE22DD44Cu, 3368u, 2208u, "H2SO[6] H"),
    P32(0xE22DD45Cu, 3368u, 2208u, "H2SO[7] H"),
};

#define XPAN_WANT_PATCHES 18

static void xpan_fill_preset(int idx)
{
    const struct aspect_preset *p = &presets[idx];
    xpan_patches[0].new_value = p->y0;  xpan_patches[1].new_value = p->h_l;
    xpan_patches[2].new_value = p->y0;  xpan_patches[3].new_value = p->h_l;
    xpan_patches[4].new_value = p->y0;  xpan_patches[5].new_value = p->h_l;
    xpan_patches[6].new_value = p->h_l;
    xpan_patches[7].new_value = p->h_m1;
    xpan_patches[8].new_value = p->h_s1;
    xpan_patches[9].new_value = p->h_s2;
    for (int i = 10; i <= 17; i++) xpan_patches[i].new_value = p->h_l;
}

/* --------------------------------------------------------------- liveview */

/* word offsets inside a 12-word frame row */
#define LV_W5   0x14u   /* area height    (alt rows only) */
#define LV_W7   0x1Cu   /* window height  */
#define LV_W9   0x24u   /* y inside area  */
#define LV_W11  0x2Cu   /* y inside VRAM  */

/* small flag bits - NOT 1<<offset, that overflowed the uint8_t mask */
#define LV_F5   0x01u
#define LV_F7   0x02u
#define LV_F9   0x04u
#define LV_F11  0x08u

struct lv_row {
    uint32_t addr;                 /* base of the 12-word row */
    uint16_t win_w;                /* window width kept as stock */
    uint16_t area_h;               /* full area height used for centring */
    uint16_t x_pad, y_pad;         /* VRAM offset of this window */
    uint8_t  mask;                 /* LV_BIT(5|7|9|11) - words we overwrite */
    uint32_t stock5, stock7, stock9, stock11;
};

/* main set: area stays full, window shrinks (stock 16:9 does the same) */
static const struct lv_row lv_rows_main[] = {
    { 0x00022ACCu,  900, 600,  0,  0, LV_F7|LV_F9|LV_F11, 600u, 504u, 48u,  48u }, /* LCD 1  */
    { 0x00022BBCu,  848, 600,  0,  0, LV_F7|LV_F9|LV_F11, 600u, 476u, 62u,  62u }, /* LCD 6  */
    { 0x00022CACu, 1024, 682,  0,  0, LV_F7|LV_F9|LV_F11, 682u, 574u, 54u,  54u }, /* EVF1 11*/
    { 0x00022D9Cu,  964, 682,  0,  0, LV_F7|LV_F9|LV_F11, 682u, 542u, 70u,  70u }, /* EVF1 16*/
    { 0x00022E8Cu,  900, 600, 62, 84, LV_F7|LV_F9|LV_F11, 600u, 504u, 48u, 132u }, /* EVF2 21*/
    { 0x00022F7Cu,  848, 600, 62, 84, LV_F7|LV_F9|LV_F11, 600u, 476u, 62u, 146u }, /* EVF2 26*/
};

/* alt set: stock keeps AREA == WINDOW, so the area height must change too */
static const struct lv_row lv_rows_alt[] = {
    { 0x00022B5Cu,  900, 600,  0,  0, LV_F5|LV_F7|LV_F11, 506u, 506u,  0u,  47u }, /* LCD 4   */
    { 0x00022D3Cu, 1024, 682,  0,  0, LV_F5|LV_F7|LV_F11, 576u, 576u,  0u,  53u }, /* EVF1 14 */
    { 0x00022F1Cu,  900, 600, 62, 84, LV_F5|LV_F7|LV_F11, 506u, 506u,  0u, 131u }, /* EVF2 24 */
};

#define LV_MAIN_ROWS ((int)(sizeof(lv_rows_main) / sizeof(lv_rows_main[0])))
#define LV_ALT_ROWS  ((int)(sizeof(lv_rows_alt) / sizeof(lv_rows_alt[0])))
#define LV_RESTORE_MAX 32

static uint32_t lv_backup_addr[LV_RESTORE_MAX];
static uint32_t lv_backup_val[LV_RESTORE_MAX];
static int lv_backup_n;

static uint32_t lv_even_up(uint32_t v) { return (v + 1u) & ~1u; }

static void xpan_lv_restore(void)
{
    int i;
    if (!lv_backup_n) return;
    for (i = 0; i < lv_backup_n; i++)
        *(volatile uint32_t *)lv_backup_addr[i] = lv_backup_val[i];
    lv_backup_n = 0;
    lv_flush();
}

/* Write one row. Returns 1 on success, 0 if a stock value did not match.
 * Every stock row in lv_rows_main has EVEN y_area and EVEN y_vram (YUV 4:2:0
 * chroma alignment: (area_h - win_h) % 4 == 0). Rounding y_area to an even
 * integer guarantees both y_area and y_vram stay even for all 6 presets. */
static int lv_write_row(const struct lv_row *r, uint32_t h_l, char *err, int err_len)
{
    uint32_t raw_h = ((uint32_t)r->win_w * h_l + 3000u) / 6000u;
    int32_t  y_area;
    uint32_t win_h, y_vram;
    static const struct { uint32_t off, bit; } words[4] = {
        { LV_W5,  LV_F5  }, { LV_W7,  LV_F7 },
        { LV_W9,  LV_F9  }, { LV_W11, LV_F11 },
    };
    int i;

    if (r->mask & LV_F9)
    {
        /* Main rows: keep y_area (and y_vram) even, matching Canon's stock table. */
        y_area = (((int32_t)r->area_h - (int32_t)raw_h + 2) / 4) * 2;
        win_h  = (uint32_t)((int32_t)r->area_h - 2 * y_area);
    }
    else
    {
        /* Alt rows: stock y_vram can be odd (47 / 53 / 131), keep win_h even. */
        win_h  = lv_even_up(raw_h);
        y_area = ((int32_t)r->area_h - (int32_t)win_h) / 2;
    }
    y_vram = (uint32_t)r->y_pad + (uint32_t)y_area;

    if (y_area < 0) { snprintf(err, err_len, "row 0x%08X: window %d taller than area %d",
                               r->addr, (int)win_h, (int)r->area_h); return 0; }

    for (i = 0; i < 4; i++)
    {
        uint32_t addr, stock, val;

        if (!(r->mask & words[i].bit)) continue;
        addr  = r->addr + words[i].off;
        stock = (words[i].off == LV_W5)  ? r->stock5  :
                (words[i].off == LV_W7)  ? r->stock7 :
                (words[i].off == LV_W9)  ? r->stock9 : r->stock11;
        val   = (words[i].off == LV_W5)  ? win_h :
                (words[i].off == LV_W7)  ? win_h :
                (words[i].off == LV_W9)  ? (uint32_t)y_area : y_vram;

        if (rd32(addr) != stock)
        {
            snprintf(err, err_len, "row 0x%08X w%d: is %d, expected %d - refused",
                     r->addr, (int)words[i].off, (int)rd32(addr), (int)stock);
            return 0;
        }
        if (lv_backup_n < LV_RESTORE_MAX)
        {
            lv_backup_addr[lv_backup_n] = addr;
            lv_backup_val[lv_backup_n]  = stock;
            lv_backup_n++;
        }
        *(volatile uint32_t *)addr = val;
    }
    return 1;
}

/* Writes one row set (1 = main rows, 2 = alt rows). Returns 1 on success and
 * leaves a human-readable reason in err on refusal. */
static int xpan_lv_write_set(int set, char *err, int err_len)
{
    int i;

    if (set == 1)
    {
        for (i = 0; i < LV_MAIN_ROWS; i++)
            if (!lv_write_row(&lv_rows_main[i], presets[xpan_mode].h_l, err, err_len))
                return 0;
    }
    else
    {
        for (i = 0; i < LV_ALT_ROWS; i++)
            if (!lv_write_row(&lv_rows_alt[i], presets[xpan_mode].h_l, err, err_len))
                return 0;
    }
    return 1;
}

static void xpan_lv_apply(void)
{
    char b[220], err[160];
    int other;

    xpan_lv_restore();
    if (xpan_lv_mode <= 0 || !xpan_applied || xpan_mode <= 0) return;

    err[0] = 0;
    if (xpan_lv_write_set(xpan_lv_mode, err, sizeof(err)))
    {
        lv_flush();
        snprintf(b, sizeof(b), "lv: set %d wrote %s\n", xpan_lv_mode, presets[xpan_mode].name);
        xpan_log(b);
        return;
    }

    /* It is still not known which frame-row set stills LiveView actually uses on
     * R8 1.5.0, and picking the wrong one used to fail silently (log only). Try
     * the other set before giving up, then say what happened on screen. */
    other = (xpan_lv_mode == 1) ? 2 : 1;
    xpan_lv_restore();
    if (xpan_lv_write_set(other, err, sizeof(err)))
    {
        lv_flush();
        snprintf(b, sizeof(b), "lv: set %d not stock, auto set %d ok\n", xpan_lv_mode, other);
        xpan_log(b);
        NotifyBox(2500, "取景框遮幅：默认不可用，已切到备用");
        return;
    }

    xpan_lv_restore();          /* put back everything already written */
    snprintf(b, sizeof(b), "LV: no usable row set (%s)", err);
    xpan_log(b);
    xpan_log("\n");
    NotifyBox(3500, "取景框遮幅设置失败");
}

/* --------------------------------------------------- Canon stills aspect */
/* XPan patches only reshape the 16:9 still pipeline (per NATIVE_XPAN.md the
 * camera itself must be set to 16:9). Drive Canon's own aspect property when
 * XPan is enabled and put the original value back when it is disabled.
 * Verified on R8 1.6.0 ROM:
 *   lv_set_multi_aspect @0xE0726628 loads prop 0x80040054 (literal @0xE0726950)
 *   and rejects values >= 16; property_get @0xE085B94E returns the blob pointer.
 * Slot values (0=3:2, 1=1:1, 2=4:3, 7=16:9) follow r5-mod/1.5 notes; we never
 * depend on them for restore: the live value is read and saved first. */
#define XPAN_ASPECT_FILE "ML/SETTINGS/xpan_aspect.sav"
#define XPAN_FN_LV_SET_MULTI_ASPECT 0xE0726628u
#define XPAN_FN_PROP_GET            0xE085B94Eu
#define XPAN_FN_CANON_SET_STORAGE   0xE0838652u
#define XPAN_PROP_IMAGE_ASPECT      0x80040054u
#define XPAN_ASPECT_16_9            7

/* Canon's 照片画幅 menu (StartMnStillAspectApp @0xE0D8CA60) does NOT rely on
 * runtime property 0x80040054 alone.  Its item-select callback 0xE0D8C6AE
 * reads the selected menu value (0=3:2, 1=1:1, 2=4:3, 3=16:9) and commits it
 * through 0xE0838652 to setting-storage IDs 0x16 and 0x17.  Those are the
 * authoritative "Cropping/aspect ratio" settings; property 0x80040054 is only
 * the derived runtime/UI copy.  Writing only the property explains why the
 * photos stayed 3:2 after we wrote 7. */
#define XPAN_STORAGE_ID_A           0x16u
#define XPAN_STORAGE_ID_B           0x17u
#define XPAN_SETTING_16_9           3u

static int xpan_prop_to_setting(int prop)
{
    switch (prop)
    {
    case 0: return 0;   /* 3:2 */
    case 1: return 1;   /* 1:1 */
    case 2: return 2;   /* 4:3 */
    case 7: return 3;   /* 16:9 */
    default: return -1;
    }
}

static int xpan_canon_storage_set(int setting)
{
    uint32_t entries[4];
    typedef int (*set_storage_t)(uint32_t *entries, int count);
    if (setting < 0) return -1;
    entries[0] = XPAN_STORAGE_ID_A;
    entries[1] = (uint32_t)setting;
    entries[2] = XPAN_STORAGE_ID_B;
    entries[3] = (uint32_t)setting;
    return ((set_storage_t)(XPAN_FN_CANON_SET_STORAGE | 1u))(entries, 2);
}

static int xpan_aspect_orig = -1;   /* value before XPan was switched ON */
static int xpan_aspect_owned = 0;   /* 1 = this session wrote 16:9 */

static int xpan_aspect_last_rc = 0;
static uint32_t xpan_aspect_last_ptr = 0;
static int xpan_aspect_last_len = -1;
static int xpan_aspect_last_b0 = -1, xpan_aspect_last_b1 = -1;

/* Canon's own setter (lv_set_multi_aspect) writes a 32-bit int through
 * property_write(0x80040054, &val, 4), so the ratio lives in byte 0 of the
 * property blob.  Do NOT read it as a full u32: the upper bytes are other
 * fields/padding and can make the value look negative.  Also rc only uses
 * bit 0 as the error flag (firmware callers test "lsls r0,r0,#31; beq ok"). */
static int xpan_aspect_read(void)
{
    void *ptr = 0;
    uint32_t len = 0;
    volatile uint8_t *b;
    typedef int (*get_t)(uint32_t, void **, uint32_t *);
    int rc = ((get_t)(XPAN_FN_PROP_GET | 1u))(XPAN_PROP_IMAGE_ASPECT, &ptr, &len);
    xpan_aspect_last_rc = rc;
    xpan_aspect_last_ptr = (uint32_t)ptr;
    xpan_aspect_last_len = (int)len;
    xpan_aspect_last_b0 = xpan_aspect_last_b1 = -1;
    if ((rc & 1) != 0 || !ptr || len == 0) return -1;
    b = (volatile uint8_t *)((uint32_t)ptr & ~0x40000000u);
    xpan_aspect_last_b0 = (int)b[0];
    xpan_aspect_last_b1 = (int)b[1];
    return (int)b[0];
}

static int xpan_aspect_write(int v)
{
    typedef int (*set_t)(int *);
    int val = v;
    if (v < 0 || v >= 16) return -1;
    return ((set_t)(XPAN_FN_LV_SET_MULTI_ASPECT | 1u))(&val);
}

/* Save the pre-XPan value on disk so a crash/power-off while XPan is ON still
 * lets the next run put the camera back instead of treating 16:9 as original. */
static int xpan_aspect_file_read(void)
{
    char buf[16];
    uint32_t sz = 0;
    int v = -1;
    FILE *f;
    if (FIO_GetFileSize(XPAN_ASPECT_FILE, &sz) != 0 || sz == 0 || sz >= sizeof(buf))
        return -1;
    f = FIO_OpenFile(XPAN_ASPECT_FILE, O_RDONLY);
    if (!f) return -1;
    memset(buf, 0, sizeof(buf));
    FIO_ReadFile(f, buf, (int)sz);
    FIO_CloseFile(f);
    v = atoi(buf);
    return (v >= 0 && v < 16) ? v : -1;
}

static void xpan_aspect_file_write(int v)
{
    char buf[16];
    int n;
    FILE *f = FIO_OpenFile(XPAN_ASPECT_FILE, O_WRONLY | O_CREAT | O_TRUNC);
    if (!f) return;
    n = snprintf(buf, sizeof(buf), "%d\n", v);
    FIO_WriteFile(f, buf, n);
    FIO_CloseFile(f);
}

static void xpan_aspect_file_delete(void)
{
    FIO_RemoveFile(XPAN_ASPECT_FILE);
}

/* Enable XPan: remember Canon's current aspect and switch it to 16:9. */
static int xpan_aspect_to_169(void)
{
    char b[160];
    int cur = xpan_aspect_read();
    int back, rc_store;
    if (cur < 0)
    {
        snprintf(b, sizeof(b),
                 "aspect: get failed rc=%d ptr=0x%x len=%d b0=%d b1=%d\n",
                 xpan_aspect_last_rc, (unsigned)xpan_aspect_last_ptr,
                 xpan_aspect_last_len, xpan_aspect_last_b0, xpan_aspect_last_b1);
        xpan_log(b);
        return -1;
    }
    if (xpan_aspect_orig < 0)
    {
        int leftover = xpan_aspect_file_read();
        xpan_aspect_orig = (leftover >= 0) ? leftover : cur;
        xpan_aspect_file_write(xpan_aspect_orig);
    }
    xpan_aspect_owned = 1;
    /* Always commit Canon's stored aspect setting, even if the runtime
     * property already reads 7 (the exact stale-property failure case). */
    rc_store = xpan_canon_storage_set((int)XPAN_SETTING_16_9);
    xpan_aspect_write(XPAN_ASPECT_16_9);
    back = xpan_aspect_read();
    snprintf(b, sizeof(b),
             "aspect: %d -> 7 readback=%d store_rc=%d (orig=%d rc=%d ptr=0x%x len=%d b1=%d)\n",
             cur, back, rc_store, xpan_aspect_orig,
             xpan_aspect_last_rc, (unsigned)xpan_aspect_last_ptr,
             xpan_aspect_last_len, xpan_aspect_last_b1);
    xpan_log(b);
    return (back == XPAN_ASPECT_16_9) ? 0 : -1;
}

/* Disable XPan: put Canon's own aspect value back exactly as it was. */
static void xpan_aspect_restore(void)
{
    char b[160];
    int back, rc_store = -1;
    if (!xpan_aspect_owned && xpan_aspect_orig < 0) return;
    if (xpan_aspect_orig >= 0)
    {
        int setting = xpan_prop_to_setting(xpan_aspect_orig);
        rc_store = xpan_canon_storage_set(setting);
        xpan_aspect_write(xpan_aspect_orig);
        back = xpan_aspect_read();
        snprintf(b, sizeof(b), "aspect: restored %d readback=%d store_rc=%d\n",
                 xpan_aspect_orig, back, rc_store);
        xpan_log(b);
    }
    xpan_aspect_owned = 0;
    xpan_aspect_orig = -1;
    xpan_aspect_file_delete();
}

/* ------------------------------------------------------------ still on/off */

static void xpan_restore(void)
{
    char b[160];
    int i;

    xpan_lv_restore();
    if (!xpan_applied) return;
    for (i = 0; i < (int)(sizeof(xpan_patches) / sizeof(xpan_patches[0])); i++)
        unpatch_memory((uintptr_t)xpan_patches[i].addr);
    xpan_applied = 0;
    xpan_mode = 0;
    snprintf(b, sizeof(b), "restore: y0=%d encH=%d h2=%d\n",
             (int)rd32(0xE1F8F6ACu), (int)rd32(0xE1F90A90u), (int)rd32(0xE22DD02Cu));
    xpan_log(b);
}

/* Stock-value gate: refuse (loudly) if another module changed the still
 * prerequisites instead of producing a wrong, off-centre band. */
static int xpan_prereq_ok(void)
{
    uint32_t sw = rd32(XPAN_SENWIN_ADDR);
    uint32_t ih = rd32(XPAN_IMGH_ADDR);
    uint32_t pb = rd32(XPAN_OG_PBIDX_ADDR);

    if (sw != XPAN_SENWIN_STOCK || ih != XPAN_IMGH_STOCK || pb != XPAN_OG_PBIDX_STK)
    {
        char b[140];
        snprintf(b, sizeof(b), "prereq refused: senwin=0x%08X imgh=%u pbidx=0x%08X\n",
                 (unsigned)sw, (unsigned)ih, (unsigned)pb);
        xpan_log(b);
        NotifyBox(4000, "请先关闭 Open Gate 并重启");
        return 0;
    }
    return 1;
}

static int xpan_require_169(void)
{
    char b[160];
    int cur = xpan_aspect_read();
    if (cur == XPAN_ASPECT_16_9) return 1;
    snprintf(b, sizeof(b),
             "refused: aspect=%d (need 7=16:9) rc=%d ptr=0x%x len=%d b0=%d b1=%d\n",
             cur, xpan_aspect_last_rc, (unsigned)xpan_aspect_last_ptr,
             xpan_aspect_last_len, xpan_aspect_last_b0, xpan_aspect_last_b1);
    xpan_log(b);
    NotifyBox(3500, "照片比例不是 16:9，请先切换到 16:9");
    return 0;
}

static int xpan_apply_mode(int idx)
{
    char b[200];
    int rc_res, rc, done = 0;

    if (idx < 0 || idx >= (int)(sizeof(presets) / sizeof(presets[0]))) idx = 0;
    /* Never touch ROM pages under an active recording (check before restoring). */
    if (RECORDING)
    {
        xpan_log("refused: recording\n");
        NotifyBox(3000, "正在录制，请先停止");
        return -1;
    }
    if (xpan_applied) xpan_restore();
    if (idx == 0) return E_PATCH_OK;
    if (!xpan_prereq_ok()) return -1;

    /* Do not auto-change Canon's aspect anymore: only allow XPan when the
     * camera is already set to 16:9, otherwise refuse and tell the user. */
    if (!xpan_selftest_active && !xpan_require_169()) return -1;
    xpan_fill_preset(idx);
    rc_res = mmu_reserve_pages_for_patches(xpan_patches, XPAN_WANT_PATCHES);
    if (rc_res != 0)
    {
        snprintf(b, sizeof(b), "apply: MMU reserve failed (%d)\n", rc_res);
        xpan_log(b);
        NotifyBox(4000, "内存不足，画幅设置失败");
        return rc_res;
    }
    /* 1.6 split across three 64 KB ROM pages (E1F8 / E1F9 / E22D). Apply one
     * page per cli() block so the initial ROM->RAM remaps never stack. */
    rc = apply_patches(xpan_patches, 6);
    if (rc == E_PATCH_OK)
    {
        done = 6;
        rc = apply_patches(&xpan_patches[6], 4);
    }
    if (rc == E_PATCH_OK)
    {
        done = 10;
        rc = apply_patches(&xpan_patches[10], 8);
    }
    if (rc == E_PATCH_OK)
    {
        xpan_applied = 1;
        xpan_mode = idx;
        NotifyBox(3000, "已应用：%s", presets[idx].name);
        xpan_lv_apply();
    }
    else
    {
        /* Roll back whatever earlier page batches already applied. */
        int i;
        for (i = 0; i < done; i++)
            unpatch_memory((uintptr_t)xpan_patches[i].addr);
        snprintf(b, sizeof(b), "apply: patch failed (0x%x)\n", (unsigned)rc);
        xpan_log(b);
        NotifyBox(4000, "补丁失败（0x%x）", (unsigned)rc);
    }
    snprintf(b, sizeof(b), "apply[%d:%s] rc_res=%d rc=0x%x -> y0=%d encH=%d h2=%d\n",
             idx, presets[idx].name, rc_res, (unsigned)rc,
             (int)rd32(0xE1F8F6ACu), (int)rd32(0xE1F90A90u), (int)rd32(0xE22DD02Cu));
    xpan_log(b);
    return rc;
}

/* ------------------------------------------------------------------- menu */

static void xpan_select(void *priv, int delta)
{
    int n = (int)(sizeof(presets) / sizeof(presets[0]));
    int next = xpan_sel + delta;

    (void)priv;
    if (next < 1) next = n - 1;
    if (next >= n) next = 1;
    if (delta == 0) next = xpan_sel;
    xpan_sel = next;
    if (xpan_enable)
    {
        xpan_log_to_sd = 1;
        if (xpan_apply_mode(xpan_sel) != E_PATCH_OK) xpan_enable = 0;
        xpan_log_to_sd = 0;
    }
}

static void xpan_enable_select(void *priv, int delta)
{
    int want = xpan_enable ? 0 : 1;
    (void)priv;
    (void)delta;
    if (RECORDING)
    {
        xpan_log("refused: recording\n");
        NotifyBox(3000, "正在录制，请先停止");
        return;
    }
    if (want)
    {
        xpan_log_to_sd = 1;
        if (xpan_apply_mode(xpan_sel) == E_PATCH_OK) xpan_enable = 1;
        xpan_log_to_sd = 0;
    }
    else
    {
        xpan_apply_mode(0);
        xpan_enable = 0;
        NotifyBox(2000, "画幅已关闭");
    }
}

static MENU_UPDATE_FUNC(xpan_enable_update)
{
    MENU_SET_VALUE("%s", xpan_enable ? "开启" : "关闭");
    MENU_SET_HELP("仅当相机照片比例是 16:9 时可开启；否则会提示先切换到 16:9。开启后自动开取景框遮幅。");
}

static MENU_UPDATE_FUNC(xpan_update)
{
    MENU_SET_VALUE("%s", presets[xpan_sel].name);
    MENU_SET_HELP("选择照片画幅：65:24 XPan / 2.39 / 2.35 / 2.00 / 1.85 / 3:1。开启状态下切换立即生效。");
}

static struct menu_entry xpan_sub_menu[] = {
    {
        .name   = "开启",
        .select = xpan_enable_select,
        .update = xpan_enable_update,
        .help   = "画幅开关：需先在相机把照片比例设为 16:9；不是 16:9 会拒绝开启并提示。关闭恢复原厂取景框与画幅。",
    },
    {
        .name   = "选择画幅",
        .priv   = &xpan_sel,
        .select = xpan_select,
        .update = xpan_update,
        .choices = xpan_choices,
        .min    = 0,
        .max    = (int)(sizeof(presets) / sizeof(presets[0])) - 1,
        .help   = "选择照片画幅：65:24 XPan / 2.39 / 2.35 / 2.00 / 1.85 / 3:1。",
    },
    MENU_EOL,
};

static struct menu_entry xpan_menu[] = {
    {
        .name = "照片画幅（XPan）",
        .select = menu_open_submenu,
        .help = "原生照片画幅：开启/关闭 + 选择画幅。只在拍照模式用，拍完切回关闭再进回放。",
        .children = xpan_sub_menu,
    },
};

/* ------------------------------------------------------------------ module */

/* Optional QEMU CI hook: only runs if ML/SETTINGS/XPAN_TEST.RUN exists.
 * Normal cards never have this file, so zero writes happen at boot. */
static void xpan_selftest(void)
{
    char b[180];
    uint32_t present = 0;

    if (FIO_GetFileSize("ML/SETTINGS/XPAN_TEST.RUN", &present) != 0) return;

    xpan_selftest_active = 1;
    xpan_apply_mode(1);
    snprintf(b, sizeof(b), "test[1]: row1 win=%d,%d y=%d,%d\n",
             (int)rd32(lv_rows_main[0].addr + 24u),
             (int)rd32(lv_rows_main[0].addr + LV_W7),
             (int)rd32(lv_rows_main[0].addr + LV_W9),
             (int)rd32(lv_rows_main[0].addr + LV_W11));
    xpan_log(b);
    xpan_restore();
    snprintf(b, sizeof(b), "test: restored row1=%d,%d,%d\n",
             (int)rd32(lv_rows_main[0].addr + LV_W7),
             (int)rd32(lv_rows_main[0].addr + LV_W9),
             (int)rd32(lv_rows_main[0].addr + LV_W11));
    xpan_log(b);
    xpan_selftest_active = 0;
}

static unsigned int xpan_init(void)
{
    if ((int)(sizeof(xpan_patches) / sizeof(xpan_patches[0])) != XPAN_WANT_PATCHES ||
        (int)(sizeof(presets) / sizeof(presets[0])) < 2)
    {
        NotifyBox(6000, "Native Aspect: patch map mismatch");
        return 0;
    }

    xpan_build_choices();
    xpan_selftest();
    /* STILLS-only feature: belongs in the Shoot (拍照) tab, not Film. */
    menu_add("Shoot", xpan_menu, (int)(sizeof(xpan_menu) / sizeof(xpan_menu[0])));
    return 0;
}

static unsigned int xpan_deinit(void)
{
    xpan_restore();
    xpan_aspect_restore();
    return 0;
}

MODULE_INFO_START()
    MODULE_INIT(xpan_init)
    MODULE_DEINIT(xpan_deinit)
MODULE_INFO_END()

MODULE_CONFIGS_START()
    MODULE_CONFIG(xpan_enable)
    MODULE_CONFIG(xpan_sel)
MODULE_CONFIGS_END()
