/* filmlut - Panasonic-style Real-Time LUT + built-in film simulations for EOS R8 1.5.0.
 *
 * v2 (2026-12-27):
 *  - FIX "Film LUT build failed (-2)": template header is built from the camera's own
 *    live PROP_PC_FLAVOR1_PARAM (0x04010001) blob (which carries Canon's valid 252B
 *    tone curve at 0x4C, verified in ROM at 0xE0A14A64 / 0xE0A14A40: tone_ptr = blob +
 *    u16[0x48], lut_ptr = blob + u16[0x48] + u16[0x4A]). Only the DPP magic 0x38..0x3F
 *    (DEADBEEF x2, required by r8_blob.c's stricter header check but NOT read by Canon
 *    ROM ISP upload 0xE0BB55DA) and tone offset/len defaults are normalised.
 *  - Build + install runs on ONE persistent worker task with its own 32 KB heap stack
 *    (task_create_own_stack, never freed / never re-created -> zero kernel stack pool
 *    usage and zero heap leak), after closing ML menu via gui_stop_menu() so Canon's
 *    picture-style engine switches cleanly back in LiveView.
 *  - Scans ML/LUT dot-cube files dynamically (sorted, case-insensitive) and appends user's real
 *    .cube filenames after the 16 built-in film presets. Lazy scan in .update callback
 *    (no SD scan in MODULE_INIT) + manual Refresh button. choices never NULL.
 *  - Logs every build/install step and rc to ML/LOGS/FILMLUT.LOG for field diagnosis.
 *  - Auto-backs up original User Def 1 once and restores it on Off / deinit.
 */
#include <dryos.h>
#include <module.h>
#include <menu.h>
#include <tasks.h>
#include <string.h>
#include <propvalues.h>
#include <lens.h>
#include <fio-ml.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <config.h>

extern void prop_request_change_unfiltered(unsigned property, const void* addr, size_t len);
extern void prop_request_change(unsigned property, const void* addr, size_t len);
extern void gui_stop_menu(void);
extern uint32_t task_create_own_stack(const char *name, uint32_t prio, uint32_t stack_size,
                                      void *entry, void *arg, void **stack_mem);

#include "r8_blob.h"
#include "cube_conv.h"

#define STYLE_PROP      0x80000028u
#define USERDEF1_PROP   0x04010001u
#define STYLE_UD1       0x21
#define STYLE_STD       0x81
#define UD1_BASE_PROP   0x80000071u
#define FLAVOR_BASE_TYPE 0x41
#define BK2_PATH        "ML/SETTINGS/FLMLUT_B2.CFG"

extern void dcache_clean(uint32_t addr, uint32_t size, uint32_t keep1, uint32_t keep2);
extern void dcache_clean_multicore(uint32_t addr, uint32_t size, uint32_t keep1, uint32_t keep2);
static int32_t orig_base71 = -1;
static void get_isp_dst(void **d1, void **d2);

#define FILMS_PACK_PATH "ML/LUT/films_pack.bin"
#define CUBE17_BYTES    (17u * 17u * 17u * 3u)   /* 14,739 B */
#define FILMS_MAX       16u
#define PACK_HDR_BYTES  16u

#define MAX_LUT_FILES   32
#define LUT_DIR         "ML/LUT_PHOTO/"

static int sel_idx;          /* 0..lut_count-1 = selected .cube in ML/LUT_PHOTO/ */
static CONFIG_INT("filmlut.enable", film_enable, 0);
static int film_active;      /* 1 if we currently own User Def 1 */
static int orig_style = STYLE_STD;
static uint8_t *backup_blob; /* original 83,036 B User Def 1 backup (held while active) */

static char lut_path[MAX_LUT_FILES][144];
static char lut_label[MAX_LUT_FILES][96];
static int lut_count = 0;
static int lut_scanned = 0;

static const char *film_choices[MAX_LUT_FILES + 2];
static const char *film_empty_choice[2] = { "No .cube in ML/LUT_PHOTO", NULL };

static volatile int worker_started = 0;
static volatile int work_pending = 0;   /* 0 = idle, 1 = run pending_job */
static volatile int work_busy = 0;
static int pending_job = -1;            /* 0 = off, 1..16 built-in, 17+ custom cube */
static void *worker_stack_mem = 0;
static int film_last_en = -1;
static int film_last_sel = -1;

/* --- small field log on SD (append) --------------------------------------- */
static void flog_line(const char *fmt, ...)
{
    char line[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof(line) - 2, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n > (int)sizeof(line) - 2) n = sizeof(line) - 2;
    line[n++] = '\n';
    FILE *f = FIO_CreateFileOrAppend("ML/LOGS/FILMLUT.LOG");
    if (f)
    {
        FIO_WriteFile(f, line, n);
        FIO_CloseFile(f);
    }
}

/* --- directory scan -------------------------------------------------------- */
static int ci_cmp(const char *a, const char *b)
{
    while (*a && *b)
    {
        int ca = (*a >= 'A' && *a <= 'Z') ? *a + 32 : *a;
        int cb = (*b >= 'A' && *b <= 'Z') ? *b + 32 : *b;
        if (ca != cb) return ca - cb;
        a++; b++;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

static int ends_cube(const char *n)
{
    size_t l = n ? strlen(n) : 0;
    if (l < 5) return 0;
    return (n[l - 5] == '.' &&
            (n[l - 4] == 'c' || n[l - 4] == 'C') &&
            (n[l - 3] == 'u' || n[l - 3] == 'U') &&
            (n[l - 2] == 'b' || n[l - 2] == 'B') &&
            (n[l - 1] == 'e' || n[l - 1] == 'E'));
}

static void rebuild_choices(void)
{
    for (int i = 0; i < lut_count; i++)
        film_choices[i] = lut_label[i];
    film_choices[lut_count] = NULL;
}

static void scan_film_cubes(void)
{
    char prev_sel_name[96];
    int is_custom = (sel_idx >= 0 && sel_idx < lut_count);
    snprintf(prev_sel_name, sizeof(prev_sel_name), "%s",
             is_custom ? lut_label[sel_idx] : "");

    struct fio_file *file = alloc_fio_file();
    if (!file) return;
    int count = 0;

    struct fio_dirent *dirent = FIO_FindFirstEx(LUT_DIR, file);
    if (!IS_ERROR(dirent))
    {
        do
        {
            struct file_info fi = convert_fio_file_info(file);
            if (fi.name[0] == 0 || fi.name[0] == '.') continue;
            if (fi.mode & ATTR_DIRECTORY) continue;
            if (!ends_cube(fi.name)) continue;
            if (count >= MAX_LUT_FILES) break;

            snprintf(lut_path[count], sizeof(lut_path[count]), "%s%s", LUT_DIR, fi.name);
            size_t len = strlen(fi.name);
            if (len > 5) len -= 5;
            if (len >= sizeof(lut_label[count])) len = sizeof(lut_label[count]) - 1;
            memcpy(lut_label[count], fi.name, len);
            lut_label[count][len] = '\0';
            count++;
        }
        while (FIO_FindNextEx(dirent, file) == 0);
        FIO_FindClose(dirent);
    }
    free(file);

    for (int i = 1; i < count; i++)
    {
        char tp[144], tl[96];
        snprintf(tp, sizeof(tp), "%s", lut_path[i]);
        snprintf(tl, sizeof(tl), "%s", lut_label[i]);
        int j = i - 1;
        while (j >= 0 && ci_cmp(lut_label[j], tl) > 0)
        {
            memcpy(lut_path[j + 1], lut_path[j], sizeof(lut_path[j]));
            memcpy(lut_label[j + 1], lut_label[j], sizeof(lut_label[j]));
            j--;
        }
        memcpy(lut_path[j + 1], tp, sizeof(tp));
        memcpy(lut_label[j + 1], tl, sizeof(tl));
    }

    lut_count = count;
    rebuild_choices();
    lut_scanned = 1;

    if (is_custom && prev_sel_name[0])
    {
        for (int i = 0; i < lut_count; i++)
        {
            if (strcmp(lut_label[i], prev_sel_name) == 0)
            {
                sel_idx = i;
                return;
            }
        }
        sel_idx = 0;  /* selected .cube no longer on card -> first file */
    }
    int max_idx = lut_count > 0 ? lut_count - 1 : 0;
    if (sel_idx > max_idx) sel_idx = max_idx;
    if (sel_idx < 0) sel_idx = 0;
}

static MENU_UPDATE_FUNC(film_pick_update)
{
    if (!lut_scanned) scan_film_cubes();
    rebuild_choices();
    entry->choices = lut_count > 0 ? film_choices : film_empty_choice;
    entry->min = 0;
    entry->max = lut_count > 0 ? lut_count - 1 : 0;
    if (sel_idx > entry->max) sel_idx = entry->max;
    if (sel_idx < entry->min) sel_idx = entry->min;
}

/* --- User Def 1 installation (from fsgui, field-verified) ------------------- */
typedef int (*r8_prop_get_t)(uint32_t prop, void **ptr, uint32_t *len);
static int r8_prop_get_ptr(uint32_t prop, void **ptr, uint32_t *len)
{
    r8_prop_get_t fn = (r8_prop_get_t)(uintptr_t)(0xE085B94Eu | 1u);
    return fn(prop, ptr, len);
}

/* Verified User Def 1 install via Canon's own full updater 0xE0B942CC:
 * Canon itself (0xE0BF3124 -> 0xE0B942CC) calls prop_get_value(0x04010001) to get
 * `pp`, then passes 0x41 and that pointer to 0xE0B942CC. That function owns the
 * real mutexes, the internal bank array, memsets/uploads BOTH ISP buffers
 * (0x13444B LUT + 0x3AE4B param tables via 0xE0BB528C/0xE0BB55DA), decrypts T1/T2/
 * Tail and queues the LUT update to the image engine via 0xE05D5752 (0xE0BFBBB0
 * message post). Our previous hand-copied fsgui snippet skipped those steps and
 * skipped prop_request_change's filtered handlers. */
static void r8_canon_ud1_updater(uint32_t slot, const void *blob)
{
    void (*fn)(uint32_t, const void *) =
        (void (*)(uint32_t, const void *))(uintptr_t)(0xE0BA6830u | 1u);
    fn(slot, blob);
}

/* Flush the type table (0x00134E14...) from current MFCd/GUI style settings */
static void flush_style_type_table(void)
{
    void (*fn)(void) = (void (*)(void))(uintptr_t)(0xE0772776u | 1u);
    fn();
}

static int32_t read_ud1_base71(void)
{
    void *bp = 0; uint32_t blen = 0;
    if (r8_prop_get_ptr(UD1_BASE_PROP, &bp, &blen) == 0 && bp && blen >= 4)
        return *(int32_t *)bp;
    return -1;
}

static void save_base71_backup(int32_t v)
{
    int32_t buf[2] = { (int32_t)0x424C3635u, v };
    FILE *f = FIO_CreateFile(BK2_PATH);
    if (f) { FIO_WriteFile(f, buf, 8); FIO_CloseFile(f); }
}

static void load_base71_backup_once(void)
{
    int32_t buf[2] = {0, 0};
    FILE *f = FIO_OpenFile(BK2_PATH, O_RDONLY);
    if (f)
    {
        int n = FIO_ReadFile(f, buf, 8);
        FIO_CloseFile(f);
        if (n == 8 && buf[0] == (int32_t)0x424C3635u)
        {
            orig_base71 = buf[1];
            return;
        }
    }
    int32_t cur = read_ud1_base71();
    orig_base71 = (cur > 0) ? cur : STYLE_STD;
    save_base71_backup(orig_base71);
}

static void set_ud1_base_type(int v)
{
    int val = v;
    prop_request_change(UD1_BASE_PROP, &val, 4u);
    msleep(60);
    int32_t rb = read_ud1_base71();
    if (rb != v)
    {
        prop_request_change_unfiltered(UD1_BASE_PROP, &val, 4u);
        msleep(60);
    }
    flush_style_type_table();
    msleep(40);
}

/* Write plaintext 17^3 node table directly into all 4 table slots of isp_dst
 * (isp_dst + 0x130 holds 4 consecutive 0x4CC4-byte slots: idx 1,2 at +0x130..,
 * and idx 3,4 at +0x9AB8.. per ROM 0xE0BB55DA layout), then clean D-cache. */
static int overwrite_isp_plain_tables(const uint32_t *plain_nodes)
{
    void *d1 = 0, *d2 = 0;
    get_isp_dst(&d1, &d2);
    if (!d1) return -50;
    uint8_t *b = (uint8_t *)d1;
    for (int k = 0; k < 4; k++)
        memcpy(b + 0x130 + (uint32_t)k * 0x4CC4u, plain_nodes, 0x4CC4u);
    *(volatile uint16_t *)(b + 0x12C) = 1u;
    dcache_clean((uint32_t)(uintptr_t)b, 0x13444u, 0, 0);
    dcache_clean_multicore((uint32_t)(uintptr_t)b, 0x13444u, 0, 0);
    return 0;
}

/* Publish encrypted blob through Canon's official updater AND place verified
 * plaintext LUT tables into the live ISP LUT structure (bypasses any ambiguity
 * over which parts Canon's 0xE0BB528C/0xE0BB55DA decrypts). */
static int r8_publish_ud1_v5(const uint8_t *enc_blob, const uint32_t *plain_nodes)
{
    void *pp = 0;
    uint32_t plen = 0;
    if (r8_prop_get_ptr(USERDEF1_PROP, &pp, &plen) != 0 || !pp || plen < R8_BLOB_SIZE)
        return -21;
    memcpy(pp, enc_blob, R8_BLOB_SIZE);
    prop_request_change_unfiltered(USERDEF1_PROP, pp, plen);
    int one = 1;
    prop_request_change_unfiltered(0x04010000u, &one, 4);
    r8_canon_ud1_updater(0x41u, enc_blob);
    overwrite_isp_plain_tables(plain_nodes);
    flog_line("v5 canon upd + plain isp tables done");
    return 0;
}

static int get_ud1_flg0(void)
{
    void *fp = 0; uint32_t fl = 0;
    if (r8_prop_get_ptr(0x04010000u, &fp, &fl) == 0 && fp && fl >= 4)
        return *(int *)fp;
    return -1;
}

static void get_isp_dst(void **d1, void **d2)
{
    typedef void (*r8_isp_t)(uint32_t, uint32_t, void **, void **);
    *d1 = 0; *d2 = 0;
    ((r8_isp_t)(uintptr_t)(0xE0A47B80u | 1u))(0x21u, 0x41u, d1, d2);
}

static int get_current_style(void)
{
    void *sp = 0;
    uint32_t slen = 0;
    int s = STYLE_STD;
    if (r8_prop_get_ptr(STYLE_PROP, &sp, &slen) == 0 && sp && slen >= 4)
        s = *(int *)sp;
    return s;
}

static void switch_style_prop(int v)
{
    int val = v;
    /* filtered prop_request_change triggers Canon's picture-style handler,
     * unlike prop_request_change_unfiltered which only writes the prop value. */
    prop_request_change(STYLE_PROP, &val, 4u);
}

static void reload_picture_style(int target_style)
{
    switch_style_prop(STYLE_STD);
    msleep(100);
    switch_style_prop(target_style);
    msleep(60);
}

static int read_custom_cube17(const char *path, uint8_t *cube17)
{
    uint32_t sz = 0;
    if (FIO_GetFileSize(path, &sz) != 0 || sz == 0)
    {
        NotifyBox(3500, "Cannot find file:\n%s", path);
        return -1;
    }
    FILE *f = FIO_OpenFile(path, O_RDONLY);
    char *buf = f ? malloc(2048) : NULL;
    cc_t *c = malloc(sizeof(cc_t));
    if (!f || !buf || !c)
    {
        if (f) FIO_CloseFile(f);
        free(buf); free(c);
        NotifyBox(3000, "Out of memory reading .cube");
        return -2;
    }
    memset(c, 0, sizeof(*c));
    cc_init(c);

    int n;
    while ((n = FIO_ReadFile(f, buf, 2048)) > 0)
        if (cc_feed(c, buf, (uint32_t)n)) break;
    FIO_CloseFile(f);
    free(buf);

    int rc = cc_finish(c);
    if (rc != CC_OK)
    {
        flog_line("cube parse err path=%s rc=%d(%s)", path, rc, cc_err_str(rc));
        cc_free(c); free(c);
        NotifyBox(4500, ".cube parse error: %s", cc_err_str(rc));
        return -3;
    }

    for (int b = 0; b < 17; b++)
    {
        for (int g = 0; g < 17; g++)
        {
            for (int r = 0; r < 17; r++)
            {
                int32_t in[3] = { r * 4096, g * 4096, b * 4096 };
                int32_t out[3];
                cc_sample(c, in, out);
                size_t idx = ((size_t)b * 289u + (size_t)g * 17u + (size_t)r) * 3u;
                for (int k = 0; k < 3; k++)
                {
                    int32_t v = (int32_t)(((int64_t)out[k] * 255 + 32768) >> 16);
                    if (v < 0) v = 0;
                    if (v > 255) v = 255;
                    cube17[idx + k] = (uint8_t)v;
                }
            }
        }
    }
    cc_free(c);
    free(c);
    return 0;
}

/* FIO_ReadFile() in ML core asserts count <= 8192 for cacheable buffers.
 * Read large structs/tables in <=4096-byte chunks instead of one big call. */
static int flm_read_chunks(FILE *f, void *dst, uint32_t total)
{
    uint8_t *p = (uint8_t *)dst;
    uint32_t done = 0;
    while (done < total)
    {
        uint32_t chunk = total - done;
        if (chunk > 4096u) chunk = 4096u;
        int n = FIO_ReadFile(f, p + done, chunk);
        if (n <= 0) break;
        done += (uint32_t)n;
    }
    return (int)done;
}

static int read_pack_cube17(uint32_t preset_1_to_16, uint8_t *cube17)
{
    uint32_t sz = 0;
    if (FIO_GetFileSize(FILMS_PACK_PATH, &sz) != 0 || sz < PACK_HDR_BYTES + FILMS_MAX * CUBE17_BYTES)
    {
        NotifyBox(4000, "Missing ML/LUT/films_pack.bin");
        return -1;
    }
    FILE *f = FIO_OpenFile(FILMS_PACK_PATH, O_RDONLY);
    if (!f) { NotifyBox(3000, "Cannot open films_pack.bin"); return -2; }

    uint8_t hdr[PACK_HDR_BYTES];
    if (FIO_ReadFile(f, hdr, PACK_HDR_BYTES) != (int)PACK_HDR_BYTES ||
        hdr[0] != 'F' || hdr[1] != 'L' || hdr[2] != 'P' || hdr[3] != 'K')
    {
        FIO_CloseFile(f);
        NotifyBox(3500, "Bad films_pack.bin header");
        return -3;
    }

    uint32_t offset = PACK_HDR_BYTES + (preset_1_to_16 - 1u) * CUBE17_BYTES;
    if (FIO_SeekSkipFile(f, offset, SEEK_SET) != (int)offset)
    {
        FIO_CloseFile(f);
        NotifyBox(3500, "films_pack.bin seek failed");
        return -4;
    }
    int nr = flm_read_chunks(f, cube17, CUBE17_BYTES);
    FIO_CloseFile(f);
    if (nr != (int)CUBE17_BYTES)
    {
        NotifyBox(3500, "films_pack.bin short read");
        return -5;
    }
    return 0;
}

#define BK_PATH   "ML/SETTINGS/FLMLUT_BK.BIN"
#define BK_MAGIC  0x464C4234u   /* 'FLB4' */
struct flm_backup {
    uint32_t magic;
    int32_t orig_style;
    int32_t orig_flg0;
    uint8_t data[R8_BLOB_SIZE];
};
static int32_t cur_orig_flg0 = 0;

static struct flm_backup *load_backup_file(void)
{
    struct flm_backup *bk = malloc(sizeof(struct flm_backup));
    if (!bk) return NULL;
    memset(bk, 0, sizeof(*bk));
    FILE *f = FIO_OpenFile(BK_PATH, O_RDONLY);
    if (!f) { free(bk); return NULL; }
    int n = flm_read_chunks(f, bk, sizeof(*bk));
    FIO_CloseFile(f);
    if (n != (int)sizeof(*bk) || bk->magic != BK_MAGIC)
    {
        free(bk);
        return NULL;
    }
    return bk;
}

static void save_backup_file(const struct flm_backup *bk)
{
    FILE *f = FIO_CreateFile(BK_PATH);
    if (f)
    {
        FIO_WriteFile(f, bk, sizeof(*bk));
        FIO_CloseFile(f);
    }
}

static int film_restore_internal(void)
{
    struct flm_backup *bk = load_backup_file();
    if (!bk && backup_blob)
    {
        bk = malloc(sizeof(struct flm_backup));
        if (bk)
        {
            bk->magic = BK_MAGIC;
            bk->orig_style = orig_style;
            bk->orig_flg0 = cur_orig_flg0;
            memcpy(bk->data, backup_blob, R8_BLOB_SIZE);
        }
    }

    load_base71_backup_once();
    switch_style_prop(STYLE_STD);
    msleep(120);

    int32_t base_restore = (orig_base71 > 0) ? orig_base71 : STYLE_STD;
    set_ud1_base_type(base_restore);

    void *pp = 0; uint32_t plen = 0;
    if (bk && r8_prop_get_ptr(USERDEF1_PROP, &pp, &plen) == 0 && pp && plen >= R8_BLOB_SIZE)
    {
        memcpy(pp, bk->data, R8_BLOB_SIZE);
        prop_request_change_unfiltered(USERDEF1_PROP, pp, plen);
        r8_canon_ud1_updater(0x41u, pp);
    }
    int flg0 = bk ? bk->orig_flg0 : 0;
    if (flg0 < 0) flg0 = 0;
    prop_request_change_unfiltered(0x04010000u, &flg0, 4);

    int target_style = bk ? bk->orig_style : orig_style;
    if (target_style == STYLE_UD1 || target_style <= 0 || target_style == 0x87) target_style = STYLE_STD;
    flush_style_type_table();
    switch_style_prop(target_style);
    msleep(250);

    uint32_t *tt = (uint32_t *)0x00134F04u;
    flog_line("restore v5 style=0x%x flg0=%d base71=0x%x t0=0x%x",
              target_style, flg0, read_ud1_base71(), (unsigned)tt[0]);
    if (bk) free(bk);
    FIO_RemoveFile(BK_PATH);
    FIO_RemoveFile(BK2_PATH);
    orig_base71 = -1;
    if (backup_blob) { free(backup_blob); backup_blob = NULL; }
    film_active = 0;
    NotifyBox(2500, "Stock picture style restored");
    return 0;
}

static int film_apply_new(int idx)
{
    flog_line("apply req idx=%d (v4 plain)", idx);
    if (idx == 0) return film_restore_internal();

    /* Read cube17 FIRST so .cube parser tables are freed before heavy mallocs */
    uint8_t *cube17 = malloc(CUBE17_BYTES);
    if (!cube17) { NotifyBox(3500, "Out of memory for cube17"); return -12; }
    int crc = 0;
    if (idx >= 1 && idx <= lut_count)
        crc = read_custom_cube17(lut_path[idx - 1], cube17);
    else
        crc = -1;
    if (crc != 0) { free(cube17); return -20; }

    /* 1. Switch to Standard first: leaves User Def 1 alone and rebuilds clean ISP params */
    switch_style_prop(STYLE_STD);
    msleep(200);

    /* 2. Persistent original backup (never overwrite an existing good backup with dirty data) */
    struct flm_backup *bk = load_backup_file();
    int style_now = get_current_style();
    if (style_now == STYLE_UD1) style_now = STYLE_STD;   /* in case previous session left 0x21 */

    if (!backup_blob)
    {
        void *pp0 = 0; uint32_t pl0 = 0;
        if (r8_prop_get_ptr(USERDEF1_PROP, &pp0, &pl0) == 0 && pp0 && pl0 >= R8_BLOB_SIZE)
        {
            backup_blob = malloc(R8_BLOB_SIZE);
            if (backup_blob) memcpy(backup_blob, pp0, R8_BLOB_SIZE);
        }
    }

    if (!bk)
    {
        bk = malloc(sizeof(struct flm_backup));
        if (!bk) { free(cube17); NotifyBox(3000, "Out of memory for backup"); return -11; }
        bk->magic = BK_MAGIC;
        bk->orig_style = (style_now == STYLE_UD1) ? STYLE_STD : style_now;
        bk->orig_flg0 = get_ud1_flg0();
        if (bk->orig_flg0 < 0) bk->orig_flg0 = 0;
        memset(bk->data, 0, R8_BLOB_SIZE);
        if (backup_blob) memcpy(bk->data, backup_blob, R8_BLOB_SIZE);
        save_backup_file(bk);
        flog_line("backup file created orig_style=0x%x flg0=%d", bk->orig_style, bk->orig_flg0);
    }
    cur_orig_flg0 = bk->orig_flg0;
    if (backup_blob) free(backup_blob);
    backup_blob = malloc(R8_BLOB_SIZE);
    if (backup_blob) memcpy(backup_blob, bk->data, R8_BLOB_SIZE);
    orig_style = bk->orig_style;
    if (orig_style == STYLE_UD1) orig_style = STYLE_STD;
    free(bk);

    /* 3. Extract a valid 252-byte tone block from current ISP live buffer if non-zero,
     * else build a neutral 126-entry monotonic u16 tone curve (0..4095). */
    uint8_t *tpl = malloc(R8_BLOB_SIZE);
    uint8_t *out = malloc(R8_BLOB_SIZE);
    if (!tpl || !out)
    {
        free(tpl); free(out); free(cube17);
        NotifyBox(3500, "Out of memory for LUT build");
        return -12;
    }
    memset(tpl, 0, R8_BLOB_SIZE);
    tpl[0] = 0x5C; tpl[1] = 0x44; tpl[2] = 0x01; tpl[3] = 0x00;
    tpl[4] = 0x81; tpl[5] = 0x00;   /* base style id = Standard (never 0x86/0x87) */
    tpl[0x38] = 0xEF; tpl[0x39] = 0xBE; tpl[0x3A] = 0xAD; tpl[0x3B] = 0xDE;
    tpl[0x3C] = 0xEF; tpl[0x3D] = 0xBE; tpl[0x3E] = 0xAD; tpl[0x3F] = 0xDE;
    *(uint16_t *)(tpl + 0x48) = 0x004C;
    *(uint16_t *)(tpl + 0x4A) = 0x00FC;

    void *isp_d1 = 0, *isp_d2 = 0;
    get_isp_dst(&isp_d1, &isp_d2);
    int nz = 0;
    if (isp_d1)
    {
        uint8_t *tp = (uint8_t *)isp_d1 + 0x30;
        for (int k = 0; k < 252; k++) if (tp[k]) nz++;
    }
    flog_line("isp_d1=%x tone nz=%d", (unsigned)(uintptr_t)isp_d1, nz);
    if (nz >= 16)
    {
        memcpy(tpl + 0x4C, (const uint8_t *)isp_d1 + 0x30, 252);
    }
    else
    {
        for (int k = 0; k < 126; k++)
            *(uint16_t *)(tpl + 0x4C + k * 2) = (uint16_t)((k * 4095) / 125);
    }

    /* 4. Build encrypted blob, then convert IN PLACE to plaintext via Canon's ROM XOR.
     *    ROM 0xE0BB55DA memcpy's LUT words into ISP WITHOUT decrypting: plaintext is mandatory. */
    r8_blob_keys_from_rom();
    const char *nm = lut_label[idx - 1];
    int brc = r8_blob_build(out, tpl, nm, cube17);
    free(tpl);
    free(cube17);
    if (brc != 0)
    {
        free(out);
        flog_line("r8_blob_build fail rc=%d", brc);
        NotifyBox(4000, "Film LUT build failed (%d)", brc);
        return -30;
    }
    /* Keep both encrypted (for PropMgr + Canon bank updater) and plaintext (for ISP) */
    uint8_t *enc_copy = malloc(R8_BLOB_SIZE);
    if (!enc_copy)
    {
        free(out);
        NotifyBox(3500, "Out of memory for enc_copy");
        return -12;
    }
    memcpy(enc_copy, out, R8_BLOB_SIZE);
    r8_blob_to_plaintext(out);   /* now 'out' holds fully decrypted plaintext tables */

    uint32_t black_node = *(uint32_t *)(out + 0x14C);
    uint32_t white_node = *(uint32_t *)(out + 0x14C + 16 * 289 * 4 + 16 * 17 * 4 + 16 * 4);
    flog_line("v5 built black=%x white=%x", black_node, white_node);

    /* Set User Def 1 internal base style type to 0x41 so ISP enables 3D LUT path */
    load_base71_backup_once();
    flog_line("before set base71=0x%x orig_base71=0x%x t0=0x%x",
              read_ud1_base71(), orig_base71, *(uint32_t *)0x00134F04u);
    set_ud1_base_type(FLAVOR_BASE_TYPE);

    int irc = r8_publish_ud1_v5(enc_copy, (const uint32_t *)(out + 0x14C));
    free(enc_copy);
    if (irc != 0)
    {
        free(out);
        NotifyBox(4000, "User Def 1 install failed (%d)", irc);
        return irc;
    }

    /* Reload style so engine switches cleanly to User Def 1 with type=0x41 */
    switch_style_prop(STYLE_STD);
    msleep(120);
    switch_style_prop(STYLE_UD1);
    msleep(200);

    /* Re-apply plaintext tables in case Canon's style switch rebuilt isp_dst */
    overwrite_isp_plain_tables((const uint32_t *)(out + 0x14C));

    void *chk1 = 0, *chk2 = 0;
    get_isp_dst(&chk1, &chk2);
    int mA = -1, mB = -1, mT = -1;
    unsigned flag12c = 0;
    if (chk1)
    {
        uint8_t *cbase = (uint8_t *)chk1;
        flag12c = *(uint16_t *)(cbase + 0x12C);
        mA = (memcmp(cbase + 0x9AB8, out + 0x14C, 0x4CC4) == 0) ? 1 : 0;
        mB = (memcmp(cbase + 0x130,  out + 0x14C, 0x4CC4) == 0) ? 1 : 0;
        mT = (memcmp(cbase + 0x30,   out + 0x4C,   252) == 0) ? 1 : 0;
    }
    uint32_t t0 = ((uint32_t *)0x00134F04u)[0];
    uint32_t t1 = ((uint32_t *)0x00134F04u)[73];
    uint32_t t2 = ((uint32_t *)0x00134F04u)[146];
    free(out);

    film_active = 1;
    flog_line("VERIFY v5 style=0x%x raw_ps=0x%x flg0=%d base71=0x%x t=0x%x/0x%x/0x%x f12C=%x mA=%d mB=%d mT=%d",
              get_current_style(), (unsigned)lens_info.raw_picstyle,
              get_ud1_flg0(), read_ud1_base71(), (unsigned)t0, (unsigned)t1, (unsigned)t2,
              flag12c, mA, mB, mT);
    NotifyBox(4000, "Film LUT active: %s", nm);
    return 0;
}

/* --- persistent worker (one task, one 32KB heap stack, zero leak) ------------ */
static void start_film_job(int job);
static void film_worker_entry(void *arg)
{
    (void)arg;
    for (;;)
    {
        if (work_pending)
        {
            int job = pending_job;
            work_pending = 0;
            work_busy = 1;
            msleep(200);   /* let ML menu teardown / LiveView settle after gui_stop_menu */
            if (!RECORDING)
                film_apply_new(job);
            else
                NotifyBox(2500, "Stopped recording? Apply again when not recording.");
            work_busy = 0;
        }
        /* 统一逻辑：第一项开关变化 -> 应用/还原；开启时切换文件 -> 自动重新应用 */
        if (!work_pending && !work_busy)
        {
            if (film_last_en < 0 || film_last_sel < 0)
            {
                /* 开机默认不自动套用：历史上未生效的 ON 状态在启动时归零 */
                if (film_enable) film_enable = 0;
                film_last_en = film_enable;
                film_last_sel = sel_idx;
            }
            else if (film_last_en != film_enable ||
                     (film_enable && film_last_sel != sel_idx))
            {
                if (!lut_scanned) scan_film_cubes();
                if (!film_enable)
                {
                    film_last_en = 0;
                    film_last_sel = sel_idx;
                    if (film_active || backup_blob)
                    {
                        start_film_job(0);
                        continue;
                    }
                }
                else if (RECORDING)
                {
                    NotifyBox(2500, "Stop recording before switching filter");
                    film_enable = 0;
                    film_last_en = 0;
                    film_last_sel = sel_idx;
                }
                else if (lut_count <= 0)
                {
                    NotifyBox(2500, "No .cube in ML/LUT_PHOTO");
                    film_enable = 0;
                    film_last_en = 0;
                    film_last_sel = 0;
                }
                else
                {
                    if (sel_idx < 0 || sel_idx >= lut_count) sel_idx = 0;
                    film_last_en = 1;
                    film_last_sel = sel_idx;
                    start_film_job(sel_idx + 1);
                    continue;
                }
            }
        }
        msleep(60);
    }
}

static void start_film_job(int job)
{
    if (RECORDING)
    {
        NotifyBox(3000, "Stop recording before switching filter");
        return;
    }
    if (work_busy || work_pending)
    {
        NotifyBox(2000, "Applying, please wait...");
        return;
    }

    if (job == 0 && !film_active && !backup_blob)
    {
        NotifyBox(2000, "Already on stock settings");
        return;
    }

    pending_job = job;
    work_pending = 1;

    if (!worker_started)
    {
        uint32_t tid = task_create_own_stack("flm_work", 0x1a, 0x8000,
                                             (void *)film_worker_entry, NULL, &worker_stack_mem);
        if (!tid)
        {
            work_pending = 0;
            NotifyBox(3500, "Cannot create worker task");
            return;
        }
        worker_started = 1;
    }

    /* Close ML menu so user sees LiveView result immediately and Canon's
     * picture style switch runs in normal LiveView GUI state. */
    gui_stop_menu();
}

static void film_refresh_btn(void *priv, int delta)
{
    (void)priv; (void)delta;
    scan_film_cubes();
    menu_set_dirty();
    NotifyBox(2500, "Found %d Fuji .cube in ML/LUT_PHOTO", lut_count);
}

static const char *film_on_off[] = { "OFF", "ON", NULL };

static struct menu_entry film_sub[] = {
    {
        .name = "Enable",
        .priv = &film_enable,
        .choices = film_on_off,
        .min = 0,
        .max = 1,
        .help = "Turn Film Live LUT on or off. ON applies the selected .cube to Picture Style User Def 1; OFF restores your stock picture style.",
    },
    {
        .name = "Film / LUT",
        .priv = &sel_idx,
        .choices = film_choices,
        .min = 0,
        .max = 0,
        .update = film_pick_update,
        .help = "Fuji film looks from ML/LUT_PHOTO/ on your card (no built-in DLT presets, no Log LUTs). When Enable is ON, changing the file applies it automatically.",
    },
    {
        .name = "Refresh .cube List",
        .select = film_refresh_btn,
        .help = "Rescan ML/LUT_PHOTO/ on the SD card to pick up newly copied photo Fuji .cube files.",
    },
    MENU_EOL
};

static struct menu_entry film_outer[] = {
    {
        .name = "Film Live LUT",
        .help = "Fuji photo film simulations for non-Log photos/video via Picture Style User Def 1. Lists .cube files in ML/LUT_PHOTO/ only. Default first item - nothing is touched until you tap Apply.",
        .children = film_sub,
        .select = menu_open_submenu,
        .submenu_width = 440,
    }
};

static unsigned int filmlut_init(void)
{
    /* Safe non-NULL static strings before any menu draw */
    film_choices[0] = "";
    film_choices[1] = NULL;
    if (!worker_started)
    {
        uint32_t tid = task_create_own_stack("flm_work", 0x1a, 0x8000,
                                             (void *)film_worker_entry, NULL, &worker_stack_mem);
        if (tid) worker_started = 1;
    }
    menu_add("Shoot", film_outer, 1);
    return 0;
}

static unsigned int filmlut_deinit(void)
{
    if (film_active) film_restore_internal();
    return 0;
}

MODULE_INFO_START()
    MODULE_INIT(filmlut_init)
    MODULE_DEINIT(filmlut_deinit)
MODULE_INFO_END()

MODULE_CONFIGS_START()
    MODULE_CONFIG(film_enable)
MODULE_CONFIGS_END()
