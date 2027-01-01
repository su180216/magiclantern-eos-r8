/*
 * d10_709 v9.8 - C-Log3 10bit 422 direct BT.709 output (R8 1.5.0); View Assist settle + clean C-Log3 restore on OFF
 *
 * Strategy: replace cube pointer in register r1 at hardware 25^3 upload entry
 * (0xE0840F9C -> 0xE0840F98(unit, cube_ptr, count) -> memcpy(ctx+0x68, r1, count*4)).
 *
 * Key properties:
 * - Never writes shared LUT RAM (no MMU remap of color table pool, only 1 MMU page
 *   for the single 8-byte code patch, identical to real-HW-tested pq709 hook).
 * - One-shot C-Log3 / View Assist request ONLY on switch press (never polled):
 *   ON saves prior C-Log/VA state, switches to C-Log3 and turns View Assist off early;
 *   OFF restores prior C-Log mode (709 stays 709, C-Log3 stays C-Log3) and VA.
 *   Unit 0 LUT upload pointer is swapped only while armed.
 * - Toggle is instant in RAM (no "..."), synchronous and loaded at module_init.
 * - Tag worker shares the single own-stack task; never calls FIO_Flush, never
 *   writes SD logs, never tags non-eligible or pre-existing MP4 files.
 */

#include <module.h>
#include <dryos.h>
#include <menu.h>
#include <shoot.h>
#include <property.h>
#include <config.h>
#include <patch.h>
#include <mem.h>
#include <stdio.h>
#include <stdint.h>

extern int gui_menu_shown(void);
#include <string.h>
#include <fio-ml.h>

extern int mmu_reserve_pages_for_patches(const struct patch *patches, uint32_t count);
extern int apply_patches(struct patch *patches, uint32_t count);
extern int convert_f_patch_to_patch(struct function_hook_patch *f_patch, struct patch *patch_out, uint8_t *hook_mem_out);
extern uint32_t task_create_own_stack(const char *name, uint32_t prio, uint32_t stack_size, void *entry, void *arg, void **stack_mem);

#define D10_LUT_FILE    "ML/LUT/clog3_709.lut"
#define D10_LUT_BYTES   (62500u * 3u)
#define D10_WORDS       15625u
#define D10_HOOK_ADDR   0xE0840F9Cu
#define D10_DISP_HOOK_ADDR 0xE0246260u
#define D10_POOL_BASE_PTR 0x00018428u
#define D10_POOL_OFS    0xE214u
#define PROP_CANON_LOG  0x8004004Du

/* ---- 709 film look: compose a Rec.709 look LUT on top of the C-Log3->709 cube ----
 * The looks are the real Fujifilm film-simulation .cube files on the card in
 * ML/LUT_PHOTO/ (the same files the photo Film Live LUT module uses, e.g.
 * "Fuji Classic Chrome (CC).cube", 32^3 from abpy/FujifilmCameraProfiles).
 * Each selected .cube is parsed into its 3D table and composed on top of the
 * 15,625 Lucky grid nodes of clog3_709.lut via cc_compose(); the composed 25^3
 * cube is then fed through the SAME upload hook as the plain 709 cube: unit 0
 * (preview) and unit 2 (record) both get the composed cube while a Fuji film
 * is selected; baking the film look into recorded video is always ON (there is
 * no separate menu option; the old d10.lookrec config is ignored). */
#define D10_LUT_DIR     "ML/LUT_PHOTO/"
#define D10_FILM_MAX    16
#define D10_LOOK_BYTES  (62500u * 3u)

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include "cube_conv.h"
#pragma GCC diagnostic pop

static uint8_t *d10_look_mem;
static uint32_t d10_look_ptr[3];
static volatile int d10_look_ok = 0;
static volatile int d10_look_sel = 0;     /* active composed preset 1..N */
static int d10_look_loaded = 0;           /* last preset loaded into d10_look_mem */
static CONFIG_INT("d10.look", d10_look_cfg, 0);

static char d10_lut_path[D10_FILM_MAX][144];
static char d10_lut_label[D10_FILM_MAX][96];
static int d10_lut_count = 0;
static volatile int d10_lut_scanned = 0;
static const char *d10_look_choices[1 + D10_FILM_MAX + 1] = { "OFF", NULL };

static uint8_t *d10_cube_mem;
static uint32_t d10_cube_ptr[3];
static uint32_t d10_pool_area;
static int d10_lut_ok = 0;
volatile int d10_hook_st = 0;
volatile int d10_want = 0;
static volatile int d10_tag_en = 1;
static volatile int d10_armed = 0;

static volatile uint32_t s_25_calls = 0;
static volatile uint32_t s_u0_25 = 0;
static volatile uint32_t s_u2_25 = 0;
static volatile uint32_t s_other_25 = 0;
static volatile uint32_t s_swaps = 0;
static volatile uint32_t d10_u0_slot = 0;
static volatile uint32_t d10_u2_slot = 0;

static volatile int s_clog = 0;
static volatile int s_tag_done = 0;
static volatile int s_tag_skip = 0;

static struct function_hook_patch d10_fp;
static struct patch d10_p;
static uint8_t d10_hook_mem[8] __attribute__((aligned(8)));
static struct function_hook_patch d10_disp_fp;
static struct patch d10_disp_p;
static uint8_t d10_disp_hook_mem[8] __attribute__((aligned(8)));

static const uint32_t d10_disp_in_709_r0[3] = { 0u, 0u, 0u };
static const uint32_t d10_disp_in_709_r3[3] = { 0u, 3u, 0u };
static const uint32_t d10_disp_in_709_r5[3] = { 0u, 5u, 0u };
const uint32_t d10_disp_out_709[3] = { 1u, 0u, 0u };

#include <ml-cbr.h>
/* Cross-module state via core ml-cbr (safe under CONFIG_TCC_UNLOAD; TCC is freed after link).
 * ml_notify_cbr uses a semaphore -> ONLY called from tasks/menus, NEVER from inside LUT hook. */
typedef struct {
    uint32_t active;      /* in: 1 = apply lvlut pointer feed, 0 = passthrough */
    uint32_t bake;        /* in: 1 = unit 2 also custom, 0 = unit 2 stock C-Log3 (record grey) */
    uint32_t cust_base;   /* in: lvlut custom 187500B buffer (3 slots x 62500B) */
    uint32_t stock_base;  /* in: virgin stock C-Log3 187500B buffer */
    uint32_t ack;         /* out: 0xD10A09 when handled synchronously by this build */
} d10_lv_feed_t;

typedef struct {
    uint32_t hook_st;     /* out: d10_hook_st */
    uint32_t d10_want;    /* out: d10_want */
    uint32_t d10_active;  /* out: 1 while d10 709 armed */
    uint32_t u0_slot;     /* out: last pool 3D cube slot seen on unit 0 (0..2) */
    uint32_t u2_slot;     /* out: last pool 3D cube slot seen on unit 2 (0..2) */
} d10_hook_reply_t;

static volatile uint32_t d10_lv_feed_active = 0;
static volatile uint32_t d10_lv_bake_feed = 0;
static volatile uint32_t d10_lv_cust_base = 0;
static volatile uint32_t d10_lv_stock_base = 0;

static int d10_lv_lut_is_active(void)
{
    return d10_lv_feed_active ? 1 : 0;
}

ml_cbr_action d10_lv_feed_cbr(const char *event, void *data)
{
    (void)event;
    if (!data) return ML_CBR_CONTINUE;
    d10_lv_feed_t *r = (d10_lv_feed_t *)data;
    d10_lv_feed_active = 0;
    if (r->active && r->cust_base)
    {
        d10_lv_cust_base = r->cust_base;
        d10_lv_stock_base = r->stock_base;
        d10_lv_bake_feed = r->bake ? 1u : 0u;
        d10_lv_feed_active = 1u;
    }
    r->ack = 0xD10A09u;
    return ML_CBR_CONTINUE;
}

ml_cbr_action d10_hook_cbr(const char *event, void *data)
{
    (void)event;
    if (!data) return ML_CBR_CONTINUE;
    d10_hook_reply_t *r = (d10_hook_reply_t *)data;
    r->hook_st = (uint32_t)d10_hook_st;
    r->d10_want = (uint32_t)(d10_want ? 1 : 0);
    r->d10_active = (uint32_t)((d10_armed && d10_lut_ok && d10_hook_st == 1) ? 1 : 0);
    r->u0_slot = (uint32_t)(d10_u0_slot % 3u);
    r->u2_slot = (uint32_t)(d10_u2_slot % 3u);
    return ML_CBR_CONTINUE;
}

typedef struct {
    uint32_t active;
    uint32_t busy;
} d10_ogate_qry_t;

static int d10_ogate_in_use(void)
{
    d10_ogate_qry_t r = { 0u, 0u };
    ml_notify_cbr("ogate_qry", &r);
    return (r.active || r.busy) ? 1 : 0;
}

/* Pure decision helper (host-testable, no globals touched):
 * - d10_on (直出 709 ON): unit 0 & unit 2 get 709 cube (exact verified v9.4 behavior, untouched).
 * - else if lv_active (实时 LUT applied): unit 0 (preview path) gets custom LUT cube;
 *   unit 2 (recording path) gets stock C-Log 3 cube when bake OFF (records grey), or custom when bake ON.
 * - all other units / non-25^3 tables always passthrough. */
uint32_t d10_pick_cube_ptr(uint32_t unit, uint32_t cube, uint32_t count,
                           uint32_t pool_area, int d10_on,
                           uint32_t c0, uint32_t c1, uint32_t c2,
                           uint32_t lv_active, uint32_t lv_bake,
                           uint32_t lv_cust_base, uint32_t lv_stock_base,
                           uint32_t look_active, uint32_t look_bake,
                           uint32_t lk0, uint32_t lk1, uint32_t lk2)
{
    if (count != D10_WORDS) return cube;
    if (unit != 0u && unit != 2u) return cube;

    uint32_t slot = 0;
    if (pool_area != 0u && cube >= pool_area)
    {
        uint32_t off = cube - pool_area;
        if (off < D10_LUT_BYTES && (off % 62500u) == 0u)
            slot = off / 62500u;
    }

    if (d10_on)
    {
        uint32_t ptr = (slot == 0u) ? c0 : (slot == 1u ? c1 : c2);
        if (!ptr) ptr = c0;
        if (!ptr) return cube;
        /* 709 film look: preview (unit 0) and recording (unit 2) both always get
         * the composed cube while a film is selected (bake permanently ON). */
        if (look_active && (unit == 0u || look_bake))
        {
            uint32_t lp = (slot == 0u) ? lk0 : (slot == 1u ? lk1 : lk2);
            if (!lp) lp = lk0;
            if (lp) ptr = lp;
        }
        return ptr;
    }
    (void)lv_bake;
    (void)lv_stock_base;
    if (lv_active && lv_cust_base)
        return lv_cust_base + slot * 62500u;
    return cube;
}

uint32_t d10_choose_cube(uint32_t unit, uint32_t cube, uint32_t count)
{
    if (count != D10_WORDS) return cube;
    s_25_calls++;
    if (unit == 0u) s_u0_25++;
    else if (unit == 2u) s_u2_25++;
    else s_other_25++;

    if (d10_pool_area != 0u && cube >= d10_pool_area)
    {
        uint32_t off = cube - d10_pool_area;
        if (off < D10_LUT_BYTES && (off % 62500u) == 0u)
        {
            uint32_t sl = off / 62500u;
            if (unit == 0u) d10_u0_slot = sl;
            else if (unit == 2u) d10_u2_slot = sl;
        }
    }

    int on = (d10_armed && d10_lut_ok) ? 1 : 0;
    uint32_t look_on = (d10_look_ok && d10_look_sel > 0) ? 1u : 0u;
    uint32_t ptr = d10_pick_cube_ptr(unit, cube, count, d10_pool_area, on,
                                     d10_cube_ptr[0], d10_cube_ptr[1], d10_cube_ptr[2],
                                     on ? 0u : d10_lv_feed_active, d10_lv_bake_feed,
                                     d10_lv_cust_base, d10_lv_stock_base,
                                     look_on, 1u,
                                     d10_look_ptr[0], d10_look_ptr[1], d10_look_ptr[2]);
    if (ptr != cube) s_swaps++;
    return ptr;
}

uint32_t *d10_disp_pick_in(const uint32_t *in, const uint32_t *assist)
{
    if (!in) return (uint32_t *)in;
    if (assist && assist[0] != 0u) return (uint32_t *)in;
    int active = (d10_armed && d10_lut_ok && d10_hook_st == 1) || d10_lv_feed_active;
    if (!active) return (uint32_t *)in;
    if (in[2] != 5u) return (uint32_t *)in; /* C-Log3 gamma code */
    switch (in[1])
    {
        case 3u: return (uint32_t *)d10_disp_in_709_r3;
        case 5u: return (uint32_t *)d10_disp_in_709_r5;
        case 0u:
        default: return (uint32_t *)d10_disp_in_709_r0;
    }
}

__asm__(
    ".syntax unified\n"
    ".text\n"
    ".align 2\n"
    ".arm\n"
    ".global d10disp_tramp\n"
    "d10disp_tramp:\n"
    "    push {r0-r3, r4-r8, sb, sl, fp, ip, lr}\n"
    "    mov r6, r0\n"
    "    ldr r7, =0x26000\n"
    "    mov r8, r1\n"
    "    mov r4, r3\n"
    "    mov r5, r2\n"
    "    mov r9, sp\n"
    "    bic sp, sp, #7\n"
    "    mov r0, r6\n"
    "    mov r1, r5\n"
    "    bl d10_disp_pick_in\n"
    "    mov sp, r9\n"
    "    cmp r0, r6\n"
    "    beq 1f\n"
    "    mov r6, r0\n"
    "    ldr r0, =d10_disp_out_709\n"
    "    mov r8, r0\n"
    "1:\n"
    "    movs r1, #0\n"
    "    ldr ip, =0xE0246271\n"
    "    bx ip\n"
    "    .ltorg\n"
);
extern void d10disp_tramp(void);

__asm__(
    ".syntax unified\n"
    ".text\n"
    ".align 2\n"
    ".arm\n"
    ".global d10v9_tramp\n"
    "d10v9_tramp:\n"
    "    push {r4, r5, r6, r7, r8, lr}\n"
    "    mov r4, r0\n"
    "    mov r5, r1\n"
    "    mov r6, r2\n"
    "    mov r7, sp\n"
    "    bic sp, sp, #7\n"
    "    mov r1, r5\n"
    "    mov r2, r6\n"
    "    bl d10_choose_cube\n"
    "    mov sp, r7\n"
    "    mov r2, r6\n"
    "    mov r1, r0\n"
    "    mov r0, r4\n"
    "    pop {r4, r5, r6, r7, r8, lr}\n"
    "    ldr r5, =0xE22A6BB8\n"
    "    ldr r4, [r5, r0, lsl #2]\n"
    "    movs r3, #0\n"
    "    str r3, [r4, #0x64]\n"
    "    ldr r12, =0xE0840FA5\n"
    "    bx r12\n"
    "    .ltorg\n"
);
extern void d10v9_tramp(void);

static int d10_install_hook(void)
{
    volatile uint32_t *p = (volatile uint32_t *)(uintptr_t)D10_HOOK_ADDR;
    if (p[0] != 0xf8554dd5u || p[1] != 0x66634020u) return -10;
    volatile uint32_t *dp = (volatile uint32_t *)(uintptr_t)D10_DISP_HOOK_ADDR;
    if (dp[0] != 0x5fffe92du || dp[1] != 0x4fa54606u) return -11;

    memset(&d10_fp, 0, sizeof(d10_fp));
    memset(&d10_p, 0, sizeof(d10_p));
    memset(d10_hook_mem, 0, sizeof(d10_hook_mem));
    memset(&d10_disp_fp, 0, sizeof(d10_disp_fp));
    memset(&d10_disp_p, 0, sizeof(d10_disp_p));
    memset(d10_disp_hook_mem, 0, sizeof(d10_disp_hook_mem));

    d10_fp.patch_addr = D10_HOOK_ADDR;
    memcpy(d10_fp.orig_content, (const void *)(uintptr_t)D10_HOOK_ADDR, 8);
    d10_fp.target_function_addr = ((uint32_t)(uintptr_t)&d10v9_tramp) & ~1u;
    d10_fp.description = "d10 v9 3d";
    if (convert_f_patch_to_patch(&d10_fp, &d10_p, d10_hook_mem) != 0) return -2;
    d10_p.keep_rom_memtype = 1;

    d10_disp_fp.patch_addr = D10_DISP_HOOK_ADDR;
    memcpy(d10_disp_fp.orig_content, (const void *)(uintptr_t)D10_DISP_HOOK_ADDR, 8);
    d10_disp_fp.target_function_addr = ((uint32_t)(uintptr_t)&d10disp_tramp) & ~1u;
    d10_disp_fp.description = "d10 disp709";
    if (convert_f_patch_to_patch(&d10_disp_fp, &d10_disp_p, d10_disp_hook_mem) != 0) return -3;
    d10_disp_p.keep_rom_memtype = 1;

    struct patch pats[2];
    pats[0] = d10_p;
    pats[1] = d10_disp_p;

    int rres = mmu_reserve_pages_for_patches(pats, 2);
    if (rres != 0) return -30 - rres;

    int rap = apply_patches(pats, 2);
    if (rap != 0) return -50 + rap;

    uint32_t got0 = p[0], got1 = p[1];
    uint32_t exp0 = (uint32_t)d10_hook_mem[0] | ((uint32_t)d10_hook_mem[1] << 8) |
                    ((uint32_t)d10_hook_mem[2] << 16) | ((uint32_t)d10_hook_mem[3] << 24);
    uint32_t exp1 = (uint32_t)d10_hook_mem[4] | ((uint32_t)d10_hook_mem[5] << 8) |
                    ((uint32_t)d10_hook_mem[6] << 16) | ((uint32_t)d10_hook_mem[7] << 24);
    if (got0 != exp0 || got1 != exp1) return -60;

    uint32_t dgot0 = dp[0], dgot1 = dp[1];
    uint32_t dexp0 = (uint32_t)d10_disp_hook_mem[0] | ((uint32_t)d10_disp_hook_mem[1] << 8) |
                     ((uint32_t)d10_disp_hook_mem[2] << 16) | ((uint32_t)d10_disp_hook_mem[3] << 24);
    uint32_t dexp1 = (uint32_t)d10_disp_hook_mem[4] | ((uint32_t)d10_disp_hook_mem[5] << 8) |
                     ((uint32_t)d10_disp_hook_mem[6] << 16) | ((uint32_t)d10_disp_hook_mem[7] << 24);
    if (dgot0 != dexp0 || dgot1 != dexp1) return -61;
    return 1;
}

static int d10_load_lut(void)
{
    FILE *f = FIO_OpenFile(D10_LUT_FILE, O_RDONLY);
    if (!f) return -1;
    int64_t sz = FIO_SeekSkipFile(f, 0, SEEK_END);
    if (sz != (int64_t)D10_LUT_BYTES) { FIO_CloseFile(f); return -2; }
    if (FIO_SeekSkipFile(f, 0, SEEK_SET) != 0) { FIO_CloseFile(f); return -3; }

    if (!d10_cube_mem)
    {
        uint8_t *raw = (uint8_t *)fio_malloc(D10_LUT_BYTES + 64u);
        if (!raw) { FIO_CloseFile(f); return -4; }
        d10_cube_mem = (uint8_t *)(((uint32_t)(uintptr_t)raw + 63u) & ~63u);
    }
    uint8_t *dst = d10_cube_mem;
    uint32_t total = 0;
    while (total < D10_LUT_BYTES)
    {
        uint32_t chunk = D10_LUT_BYTES - total;
        if (chunk > 32768u) chunk = 32768u;
        int n = FIO_ReadFile(f, dst + total, chunk);
        if (n <= 0) break;
        total += (uint32_t)n;
    }
    FIO_CloseFile(f);
    if (total != D10_LUT_BYTES) return -5;

    d10_cube_ptr[0] = (uint32_t)(uintptr_t)(dst + 0u * 62500u);
    d10_cube_ptr[1] = (uint32_t)(uintptr_t)(dst + 1u * 62500u);
    d10_cube_ptr[2] = (uint32_t)(uintptr_t)(dst + 2u * 62500u);
    d10_lut_ok = 1;
    return 1;
}

/* ---- 709 film look composer -------------------------------------------------- */

static int d10_look_ci_cmp(const char *a, const char *b)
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

static int d10_look_ends_cube(const char *n)
{
    size_t l = n ? strlen(n) : 0;
    if (l < 5) return 0;
    return (n[l - 5] == '.' &&
            (n[l - 4] == 'c' || n[l - 4] == 'C') &&
            (n[l - 3] == 'u' || n[l - 3] == 'U') &&
            (n[l - 2] == 'b' || n[l - 2] == 'B') &&
            (n[l - 1] == 'e' || n[l - 1] == 'E'));
}

/* Scan ML/LUT_PHOTO .cube files (sorted, case-insensitive). Called from menu update,
 * never from the LUT hook. */
static void d10_scan_look_cubes(void)
{
    d10_lut_count = 0;
    struct fio_file *file = alloc_fio_file();
    if (file)
    {
        int count = 0;
        struct fio_dirent *dirent = FIO_FindFirstEx(D10_LUT_DIR, file);
        if (!IS_ERROR(dirent))
        {
            do
            {
                struct file_info fi = convert_fio_file_info(file);
                if (fi.name[0] == 0 || fi.name[0] == '.') continue;
                if (fi.mode & ATTR_DIRECTORY) continue;
                if (!d10_look_ends_cube(fi.name)) continue;
                if (count >= D10_FILM_MAX) break;
                snprintf(d10_lut_path[count], sizeof(d10_lut_path[count]), "%s%s", D10_LUT_DIR, fi.name);
                size_t len = strlen(fi.name);
                if (len > 5) len -= 5;
                if (len >= sizeof(d10_lut_label[count])) len = sizeof(d10_lut_label[count]) - 1;
                memcpy(d10_lut_label[count], fi.name, len);
                d10_lut_label[count][len] = '\0';
                count++;
            }
            while (FIO_FindNextEx(dirent, file) == 0);
            FIO_FindClose(dirent);
        }
        free(file);
        for (int i = 1; i < count; i++)
        {
            char tp[144], tl[96];
            snprintf(tp, sizeof(tp), "%s", d10_lut_path[i]);
            snprintf(tl, sizeof(tl), "%s", d10_lut_label[i]);
            int j = i - 1;
            while (j >= 0 && d10_look_ci_cmp(d10_lut_label[j], tl) > 0)
            {
                memcpy(d10_lut_path[j + 1], d10_lut_path[j], sizeof(d10_lut_path[j]));
                memcpy(d10_lut_label[j + 1], d10_lut_label[j], sizeof(d10_lut_label[j]));
                j--;
            }
            memcpy(d10_lut_path[j + 1], tp, sizeof(tp));
            memcpy(d10_lut_label[j + 1], tl, sizeof(tl));
        }
        d10_lut_count = count;
    }
    d10_look_choices[0] = "OFF";
    for (int i = 0; i < d10_lut_count; i++) d10_look_choices[1 + i] = d10_lut_label[i];
    d10_look_choices[1 + d10_lut_count] = NULL;
    d10_lut_scanned = 1;
}

static int d10_look_parse_cube(const char *path, cc_t *c)
{
    FILE *f = FIO_OpenFile(path, O_RDONLY);
    if (!f) return -20;
    char *buf = (char *)malloc(2048);
    if (!buf) { FIO_CloseFile(f); return -21; }
    cc_init(c);
    int n;
    while ((n = FIO_ReadFile(f, buf, 2048)) > 0)
        if (cc_feed(c, buf, (uint32_t)n)) break;
    FIO_CloseFile(f);
    free(buf);
    return cc_finish(c) == CC_OK ? 0 : -22;
}

/* Build the 25^3 composed cube = fuji_cube(clog3_to_709(node)).
 * Runs from the worker task (never from the LUT hook). Caller must not be recording. */
static int d10_load_look(int sel)
{
    if (!d10_lut_ok || !d10_cube_mem) return -1;
    if (!d10_lut_scanned) d10_scan_look_cubes();
    if (sel < 1 || sel > d10_lut_count) return -2;

    cc_t *c = (cc_t *)malloc(sizeof(cc_t));
    if (!c) return -11;
    memset(c, 0, sizeof(*c));
    int prc = d10_look_parse_cube(d10_lut_path[sel - 1], c);
    if (prc != 0) { cc_free(c); free(c); return prc; }

    if (!d10_look_mem)
    {
        uint8_t *raw = (uint8_t *)fio_malloc(D10_LOOK_BYTES + 64u);
        if (!raw) { cc_free(c); free(c); return -10; }
        d10_look_mem = (uint8_t *)(((uint32_t)(uintptr_t)raw + 63u) & ~63u);
        memset(d10_look_mem, 0, D10_LOOK_BYTES);
    }

    cc_stats_t st;
    memset(&st, 0, sizeof(st));
    for (int i = 0; i < 3; i++)
    {
        const uint32_t *in = (const uint32_t *)(d10_cube_mem + (uint32_t)i * 62500u);
        uint32_t *out = (uint32_t *)(d10_look_mem + (uint32_t)i * 62500u);
        cc_compose(in, out, D10_WORDS, c, &st);
        for (uint32_t k = 0; k < D10_WORDS; k++) out[k] &= 0x3FFFFFFFu;
    }
    cc_free(c);
    free(c);

    d10_look_ptr[0] = (uint32_t)(uintptr_t)(d10_look_mem + 0u * 62500u);
    d10_look_ptr[1] = (uint32_t)(uintptr_t)(d10_look_mem + 1u * 62500u);
    d10_look_ptr[2] = (uint32_t)(uintptr_t)(d10_look_mem + 2u * 62500u);
    d10_look_loaded = sel;
    d10_look_ok = 1;
    return 0;
}

/* ---------------- MP4 metadata tagging (v9.1: colr nclx only, no LogInfo writes, no FIO_Flush, no SD log) ---------------- */

static const uint8_t d10_colr_hdr[12] = {
    0x00, 0x00, 0x00, 0x13, 'c', 'o', 'l', 'r', 'n', 'c', 'l', 'x'
};
static const uint8_t d10_val_log3[6] = { 0x00, 0x02, 0x00, 0x02, 0x00, 0x01 };
static const uint8_t d10_wr6[6] = { 0x00, 0x01, 0x00, 0x01, 0x00, 0x01 };
static uint8_t d10_io_buf[4096 + 64] __attribute__((aligned(64)));
#define D10_IO_SIZE 4096u
#define D10_IO_OVL 32u

#define D10_KNOWN_MAX 1024
static uint32_t d10_known_hash[D10_KNOWN_MAX];
static int d10_known_count;

static uint32_t d10_hash_str(const char *s)
{
    uint32_t h = 0x811C9DC5u;
    while (*s) { h ^= (uint8_t)*s++; h *= 16777619u; }
    return h;
}
static int d10_known_has(uint32_t h)
{
    for (int i = 0; i < d10_known_count; i++)
        if (d10_known_hash[i] == h) return 1;
    return 0;
}
static void d10_known_add(uint32_t h)
{
    for (int i = 0; i < d10_known_count; i++)
        if (d10_known_hash[i] == h) return;
    if (d10_known_count < D10_KNOWN_MAX) d10_known_hash[d10_known_count++] = h;
}

#define D10_TQ_MAX 12
static char d10_tq[D10_TQ_MAX][64];
static int d10_tq_n;
static uint32_t d10_tq_due[D10_TQ_MAX];
static uint8_t d10_tq_tries[D10_TQ_MAX];

static void d10_tq_push(const char *path, uint32_t due)
{
    if (d10_tq_n >= D10_TQ_MAX) return;
    strncpy(d10_tq[d10_tq_n], path, 63);
    d10_tq[d10_tq_n][63] = 0;
    d10_tq_due[d10_tq_n] = due;
    d10_tq_tries[d10_tq_n] = 0;
    d10_tq_n++;
}
static void d10_tq_pop_idx(int idx)
{
    if (d10_tq_n <= 0 || idx < 0 || idx >= d10_tq_n) return;
    for (int i = idx; i + 1 < d10_tq_n; i++)
    {
        strncpy(d10_tq[i], d10_tq[i + 1], 63);
        d10_tq[i][63] = 0;
        d10_tq_due[i] = d10_tq_due[i + 1];
        d10_tq_tries[i] = d10_tq_tries[i + 1];
    }
    d10_tq_n--;
}

static int d10_is_mp4(const char *n)
{
    size_t L = strlen(n);
    if (L < 5 || L > 40) return 0;
    const char *e = n + L - 4;
    return e[0] == '.' && (e[1] == 'M' || e[1] == 'm') &&
           (e[2] == 'P' || e[2] == 'p') && e[3] == '4';
}

static void d10_scan_dir(const char *dir, int mode)
{
    struct fio_file *file = alloc_fio_file();
    if (!file) return;
    struct fio_dirent *dirent = FIO_FindFirstEx(dir, file);
    if (dirent && !IS_ERROR(dirent))
    {
        do
        {
            struct file_info fi = convert_fio_file_info(file);
            if (fi.mode & ATTR_DIRECTORY) continue;
            if (!d10_is_mp4(fi.name)) continue;
            char full[64];
            int len = snprintf(full, sizeof(full), "%s/%s", dir, fi.name);
            if (len <= 0 || len >= (int)sizeof(full)) continue;
            uint32_t h = d10_hash_str(full);
            if (mode == 0) d10_known_add(h);
            else if (!d10_known_has(h))
            {
                d10_known_add(h);
                d10_tq_push(full, (uint32_t)get_ms_clock() + 1200u);
            }
        }
        while (FIO_FindNextEx(dirent, file) == 0);
        FIO_FindClose(dirent);
    }
    free(file);
}

static void d10_for_each_mp4_dir(int mode)
{
    static const char *roots[] = { "B:/DCIM", "A:/DCIM" };
    for (int r = 0; r < 2; r++)
    {
        struct fio_file *file = alloc_fio_file();
        if (!file) continue;
        struct fio_dirent *dirent = FIO_FindFirstEx(roots[r], file);
        if (dirent && !IS_ERROR(dirent))
        {
            do
            {
                struct file_info fi = convert_fio_file_info(file);
                if (!(fi.mode & ATTR_DIRECTORY)) continue;
                if (fi.name[0] == '.') continue;
                char sub[40];
                int len = snprintf(sub, sizeof(sub), "%s/%s", roots[r], fi.name);
                if (len > 0 && len < (int)sizeof(sub)) d10_scan_dir(sub, mode);
            }
            while (FIO_FindNextEx(dirent, file) == 0);
            FIO_FindClose(dirent);
        }
        free(file);
    }
}

static uint32_t d10_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static int d10_pread(FILE *f, uint64_t off, uint8_t *dst, uint32_t n)
{
    if (FIO_SeekSkipFile(f, (int64_t)off, SEEK_SET) != (int64_t)off) return 0;
    uint32_t got = 0;
    while (got < n)
    {
        int r = FIO_ReadFile(f, dst + got, n - got);
        if (r <= 0) return 0;
        got += (uint32_t)r;
    }
    return 1;
}

static int d10_find_moov(FILE *f, int64_t fsize, uint64_t *ms, uint64_t *me)
{
    uint64_t pos = 0;
    for (int i = 0; i < 32 && pos + 16u < (uint64_t)fsize; i++)
    {
        if (FIO_SeekSkipFile(f, (int64_t)pos, SEEK_SET) != (int64_t)pos) return 0;
        if (FIO_ReadFile(f, d10_io_buf, 16) != 16) return 0;
        uint64_t sz = d10_be32(d10_io_buf);
        uint32_t hdr = 8;
        if (sz == 1u)
        {
            hdr = 16;
            sz = ((uint64_t)d10_be32(d10_io_buf + 8) << 32) | d10_be32(d10_io_buf + 12);
        }
        else if (sz == 0u) sz = (uint64_t)fsize - pos;
        if (sz < hdr || pos + sz > (uint64_t)fsize) return 0;
        if (memcmp(d10_io_buf + 4, "moov", 4) == 0)
        {
            *ms = pos + hdr;
            *me = pos + sz;
            return 1;
        }
        pos += sz;
    }
    return 0;
}

static int d10_locate_colr(FILE *f, uint64_t ms, uint64_t me, uint64_t *out_off)
{
    uint64_t pos = ms;
    while (pos < me)
    {
        uint32_t want = D10_IO_SIZE;
        if (pos + want > me) want = (uint32_t)(me - pos);
        if (!d10_pread(f, pos, d10_io_buf, want)) return 0;
        for (uint32_t k = 0; k + 19u <= want; k++)
        {
            if (memcmp(d10_io_buf + k, d10_colr_hdr, 12) != 0) continue;
            const uint8_t *v = d10_io_buf + k + 12;
            if (v[0] == 0x00 && v[1] == 0x01 && v[2] == 0x00 && v[3] == 0x01 &&
                v[4] == 0x00 && v[5] == 0x01)
            {
                *out_off = pos + k + 12u;
                return 2; /* already 709 */
            }
            if (memcmp(v, d10_val_log3, 6) == 0)
            {
                *out_off = pos + k + 12u;
                return 1; /* C-Log3 -> needs 709 */
            }
            return 0;
        }
        if (want <= D10_IO_OVL) break;
        pos += want - D10_IO_OVL;
    }
    return 0;
}

static int d10_tag_one_mp4(const char *path)
{
    FILE *rf = FIO_OpenFile(path, O_RDONLY);
    if (!rf) return 0;
    int64_t fsz = FIO_SeekSkipFile(rf, 0, SEEK_END);
    uint64_t ms = 0, me = 0, colr_pos = 0;
    int colr_st = 0;
    if (fsz > 0 && d10_find_moov(rf, fsz, &ms, &me))
        colr_st = d10_locate_colr(rf, ms, me, &colr_pos);
    FIO_CloseFile(rf);
    if (RECORDING) return -1;
    if (colr_st == 2) return 1;
    if (colr_st != 1) return -2;

    FILE *wf = FIO_OpenFile(path, O_RDWR | O_SYNC);
    if (!wf) return 0;
    int ok = 1;
    if (FIO_SeekSkipFile(wf, (int64_t)colr_pos, SEEK_SET) != (int64_t)colr_pos) ok = 0;
    if (ok && FIO_WriteFile(wf, d10_wr6, 6) != 6) ok = 0;
    FIO_CloseFile(wf);
    return ok ? 1 : 0;
}

static void d10_process_tag_queue(void)
{
    uint32_t now = (uint32_t)get_ms_clock();
    for (int i = 0; i < d10_tq_n; )
    {
        if ((int32_t)(now - d10_tq_due[i]) < 0) { i++; continue; }
        if (RECORDING)
        {
            d10_tq_due[i] = now + 2000u;
            i++;
            continue;
        }
        char path[64];
        strncpy(path, d10_tq[i], 63);
        path[63] = 0;
        uint8_t tries = (uint8_t)(d10_tq_tries[i] + 1u);
        int r = d10_tag_one_mp4(path);
        if (r == 1) { s_tag_done++; d10_tq_pop_idx(i); }
        else if (r == -2) { s_tag_skip++; d10_tq_pop_idx(i); }
        else if (r != -1 && tries >= 4u) { s_tag_skip++; d10_tq_pop_idx(i); }
        else
        {
            d10_tq_tries[i] = tries;
            d10_tq_due[i] = (uint32_t)get_ms_clock() + 2000u;
            i++;
        }
    }
}

/* ---------------- One-shot auto C-Log3 + View Assist on switch press (only on OFF->ON edge, never polled) ---------------- */
#define D10_PROP_CL 0x8004004Du
#define D10_PROP_VA 0x800000A9u
static volatile int d10_seq_req = 0;    /* 0=none, 1=run ON sequence, 2=run OFF restore */
static volatile int d10_seq_busy = 0;
static int d10_cl_saved = 0;
static int d10_va_saved = 0;

static int d10_prop_req_once(uint32_t prop_id, int target, int timeout_ms, int req_interval_ms)
{
    if (prop_id == D10_PROP_CL && target != 0 && target != 3) return 0; /* whitelist 0/3 only */
    if (prop_id == D10_PROP_VA && target != 0 && target != 1) return 0; /* whitelist 0/1 only */
    int t0 = get_ms_clock();
    int last_req = -100000;
    int sent_once = 0;
    for (;;)
    {
        int now = get_ms_clock();
        int el = now - t0;
        if (el > timeout_ms) break;
        int cur = -1;
        prop_read_int(prop_id, &cur);
        /* Never skip without sending at least one real request: Canon's PropMgr only
         * dispatches value-change notifications when a real write transitions the value. */
        if (cur == target && sent_once) return 1;
        if (!RECORDING && el - last_req >= req_interval_ms)
        {
            int v = target;
            prop_request_change_unfiltered(prop_id, &v, 4);
            last_req = el;
            sent_once = 1;
        }
        msleep(40);
    }
    int cur = -1;
    prop_read_int(prop_id, &cur);
    return (cur == target) ? 1 : 0;
}

/* Force a genuine VA transition on the display pipeline (0->1 cycle when enabling). */
static void d10_va_force(int target)
{
    if (RECORDING) return;
    if (target == 1)
    {
        int v0 = 0;
        prop_request_change_unfiltered(D10_PROP_VA, &v0, 4);
        msleep(220);
        if (RECORDING) return;
        d10_prop_req_once(D10_PROP_VA, 1, 1300, 250);
    }
    else
    {
        d10_prop_req_once(D10_PROP_VA, 0, 1000, 200);
    }
}

static void d10_va_request_fast(int target)
{
    int v = target;
    prop_request_change_unfiltered(D10_PROP_VA, &v, 4);
}

/* Diagnostic log: written only on switch edges (non-recording), never per-frame. */
static void d10_dbg(const char *tag, int a, int b, int c)
{
    char buf[128];
    int n = snprintf(buf, sizeof(buf), "%d %s a=%d b=%d c=%d\n",
                     (int)get_ms_clock(), tag, a, b, c);
    if (n <= 0) return;
    if (n > (int)sizeof(buf) - 1) n = (int)sizeof(buf) - 1;
    FILE *f = FIO_CreateFileOrAppend("ML/LOGS/D10VA.LOG");
    if (f) { FIO_WriteFile(f, buf, n); FIO_CloseFile(f); }
}

/* Wait (bounded) until the ML menu overlay is closed; VA changes are not
 * visibly applied while the menu is up on R8. Returns 1 if closed. */
static int d10_wait_menu_closed(int timeout_ms)
{
    int t0 = get_ms_clock();
    while (gui_menu_shown())
    {
        if (get_ms_clock() - t0 > timeout_ms) return 0;
        if (RECORDING) return 0;
        msleep(50);
    }
    return 1;
}

static void d10_run_auto_seq(void)
{
    if (!d10_want || RECORDING || d10_hook_st != 1 || !d10_lut_ok) return;
    int va0 = -1, cl0 = -1;
    prop_read_int(D10_PROP_VA, &va0);
    prop_read_int(D10_PROP_CL, &cl0);
    d10_dbg("on_start", va0, cl0, gui_menu_shown());

    /* 1. Turn View Assist OFF first, while still in the pre-on C-Log mode, and
     *    give the LCD a short moment to redraw before the C-Log reload begins.
     *    This makes the assist visibly turn off immediately on the press edge. */
    d10_prop_req_once(D10_PROP_VA, 0, 700, 120);
    msleep(180);
    int va1 = -1;
    prop_read_int(D10_PROP_VA, &va1);
    d10_dbg("on_pre_off_done", va1, cl0, gui_menu_shown());
    if (!d10_want || d10_seq_req != 0 || RECORDING) return;

    /* 2. Off C-Log3 once (clean state), then pre-arm LUT pointer hook BEFORE
     *    turning C-Log3 back ON so its LUT upload uses our 709 cube. */
    d10_armed = 0;
    d10_prop_req_once(D10_PROP_CL, 0, 1200, 300);
    msleep(140);
    if (!d10_want || d10_seq_req != 0 || RECORDING) return;
    d10_armed = 1;
    d10_prop_req_once(D10_PROP_CL, 3, 2200, 400);
    if (!d10_want || d10_seq_req != 0 || RECORDING) return;
    d10_dbg("on_cl3_back", va1, cl0, gui_menu_shown());

    /* 3. Wait for Canon's async C-Log3 pipeline init to settle. If the ML menu
     *    is still open, wait (bounded) for it to close before the final VA
     *    confirmation so the LCD actually refreshes without a half-shutter. */
    msleep(500);
    if (!d10_want || d10_seq_req != 0 || RECORDING) return;
    d10_wait_menu_closed(3000);
    if (!d10_want || d10_seq_req != 0 || RECORDING) return;
    d10_prop_req_once(D10_PROP_VA, 0, 700, 150);
    msleep(160);
    if (!d10_want || d10_seq_req != 0 || RECORDING) return;
    int va_chk = -1;
    prop_read_int(D10_PROP_VA, &va_chk);
    if (va_chk != 0) { d10_prop_req_once(D10_PROP_VA, 0, 500, 120); }
    int va_end = -1, cl_end = -1;
    prop_read_int(D10_PROP_VA, &va_end);
    prop_read_int(D10_PROP_CL, &cl_end);
    d10_dbg("on_end", va_end, cl_end, gui_menu_shown());
}

static void d10_run_restore_seq(void)
{
    if (d10_want || RECORDING) return;
    d10_armed = 0;
    int va0 = -1, cl0 = -1;
    prop_read_int(D10_PROP_VA, &va0);
    prop_read_int(D10_PROP_CL, &cl0);
    d10_dbg("off_start", va0, cl0, d10_va_saved);

    /* Let the user leave the ML menu before touching the Canon pipeline. */
    d10_wait_menu_closed(4000);
    if (d10_want || RECORDING || d10_seq_req != 0) return;

    int target_cl = (d10_cl_saved == 3) ? 3 : 0;
    int va_target = d10_va_saved ? 1 : 0;

    /* CRITICAL (matches working v9.9 ordering): restore View Assist BEFORE
     * reloading C-Log3. When C-Log3 turns back on, Canon builds its LCD gamma
     * chain with VA already at the saved value, so View Assist appears
     * immediately with no half-shutter refresh needed. Writing VA only after
     * the reload changes the property but does not reload the 83-point gamma. */
    if (target_cl == 3)
    {
        if (va0 != va_target)
        {
            d10_prop_req_once(D10_PROP_VA, va_target, 800, 120);
            msleep(80);
            if (d10_want || RECORDING || d10_seq_req != 0) return;
        }
        int cur_cl = 0;
        prop_read_int(D10_PROP_CL, &cur_cl);
        if (cur_cl != 3)
        {
            d10_prop_req_once(D10_PROP_CL, 3, 2200, 400);
        }
        else
        {
            /* Force C-Log3 OFF->ON reload so unit 0/2 receives Canon's stock
             * C-Log3 cube back, while VA is already at the saved target. */
            d10_prop_req_once(D10_PROP_CL, 0, 1200, 300);
            msleep(140);
            if (d10_want || RECORDING || d10_seq_req != 0) return;
            d10_prop_req_once(D10_PROP_CL, 3, 2200, 400);
        }
        if (d10_want || RECORDING || d10_seq_req != 0) return;
        msleep(400);
    }
    else
    {
        d10_prop_req_once(D10_PROP_CL, 0, 2200, 400);
        if (d10_want || RECORDING || d10_seq_req != 0) return;
        if (va0 != va_target) d10_prop_req_once(D10_PROP_VA, va_target, 800, 120);
        msleep(150);
    }

    int va2 = -1, cl2 = -1;
    prop_read_int(D10_PROP_VA, &va2);
    prop_read_int(D10_PROP_CL, &cl2);
    d10_dbg("off_end", va2, cl2, gui_menu_shown());
}

/* ---------------- Single own-stack worker (props read-only, record edge, tag queue) ---------------- */

static volatile int d10_task_run = 1;
static void *d10_stack_mem;

static void d10_task_main(void *arg)
{
    (void)arg;
    if (!RECORDING) d10_for_each_mp4_dir(0);

    int prev_rec = RECORDING ? 1 : 0;
    int take_good = 0;
    uint32_t last_base = (uint32_t)get_ms_clock();

    while (d10_task_run)
    {
        msleep(150);
        int cl = 0;
        prop_read_int(PROP_CANON_LOG, &cl); /* READ ONLY outside one-shot switch edge sequences */
        s_clog = cl;
        d10_tag_en = 1; /* auto 709 tag permanently enabled (menu item hidden) */

        if (d10_seq_req)
        {
            int cmd = d10_seq_req;
            d10_seq_req = 0;
            d10_seq_busy = 1;
            if (cmd == 1) d10_run_auto_seq();
            else if (cmd == 2) d10_run_restore_seq();
            d10_seq_busy = 0;
            prop_read_int(PROP_CANON_LOG, &cl);
            s_clog = cl;
        }

        /* 709 film look: react to menu/config changes (d10_look_cfg). */
        {
            int want = d10_look_cfg;
            if (want > 0 && !d10_lut_scanned) d10_scan_look_cubes();
            if (want < 0 || want > d10_lut_count) want = 0;
            int reload = 0;
            if (want != d10_look_loaded || (want == 0 && d10_look_sel != 0))
            {
                if (want == 0)
                {
                    d10_look_loaded = 0;
                    d10_look_sel = 0;
                    d10_look_ok = 0;
                    reload = 1;
                }
                else if (!RECORDING)
                {
                    d10_look_ok = 0;
                    d10_look_sel = 0;
                    if (d10_load_look(want) == 0)
                    {
                        d10_look_sel = want;
                        reload = 1;
                    }
                    else
                    {
                        d10_look_cfg = 0;
                        d10_look_loaded = 0;
                        NotifyBox(3000, "709 Film LUT load failed");
                    }
                }
            }
            if (reload && d10_want && !RECORDING && d10_hook_st == 1 && d10_lut_ok)
            {
                d10_seq_busy = 1;
                d10_run_auto_seq();
                d10_seq_busy = 0;
                prop_read_int(PROP_CANON_LOG, &cl);
                s_clog = cl;
            }
        }

        int active = (d10_want && d10_lut_ok && d10_hook_st == 1 && cl == 3) ? 1 : 0;
        if (!d10_seq_busy) d10_armed = active;

        int rec = RECORDING ? 1 : 0;
        if (rec && !prev_rec)
        {
            take_good = active ? 1 : 0;
        }
        else if (rec && prev_rec)
        {
            if (!active) take_good = 0;
        }
        else if (!rec && prev_rec)
        {
            if (take_good && d10_tag_en) d10_for_each_mp4_dir(2);
            take_good = 0;
        }
        prev_rec = rec;

        uint32_t now = (uint32_t)get_ms_clock();
        if (!rec && (uint32_t)(now - last_base) >= 4000u)
        {
            last_base = now;
            d10_for_each_mp4_dir(0);
            d10_process_tag_queue();
        }
        else if (!rec && d10_tq_n > 0)
        {
            d10_process_tag_queue();
        }
    }
}

/* ---------------- Menu (short strings, no NotifyBox popups, no I18N overflow) ---------------- */

static MENU_SELECT_FUNC(d10_sel_mode)
{
    (void)priv;
    if (!d10_want && d10_ogate_in_use())
    {
        NotifyBox(3000, "Open Gate 已开启或设置中\n请先关闭 Open Gate");
        return;
    }
    if (!d10_want && d10_lv_lut_is_active())
    {
        NotifyBox(2500, "LVEXCL d10 blocked");
        return;
    }
    d10_want = !d10_want;
    if (d10_want)
    {
        if (!RECORDING)
        {
            int cl = 0, va = 0;
            prop_read_int(D10_PROP_CL, &cl);
            prop_read_int(D10_PROP_VA, &va);
            d10_cl_saved = (cl == 3) ? 3 : 0;   /* remember pre-on mode */
            d10_va_saved = (va == 1) ? 1 : 0;   /* remember pre-on view assist */
            d10_seq_req = 1;
        }
    }
    else
    {
        d10_armed = 0;
        d10_seq_req = (!RECORDING) ? 2 : 0;      /* restore pre-on mode once */
    }
}

static MENU_SELECT_FUNC(d10_sel_tag)
{
    (void)priv;
    d10_tag_en = !d10_tag_en;
}

static MENU_UPDATE_FUNC(d10_upd_mode)
{
    (void)entry;
    if (d10_hook_st != 1 || !d10_lut_ok)
    {
        MENU_SET_VALUE("Err");
        return;
    }
    MENU_SET_VALUE(d10_want ? "ON" : "OFF");
}

static MENU_UPDATE_FUNC(d10_upd_tag)
{
    (void)entry;
    MENU_SET_VALUE(d10_tag_en ? "ON" : "OFF");
}

static MENU_UPDATE_FUNC(d10_upd_look)
{
    (void)entry;
    if (!d10_lut_scanned) d10_scan_look_cubes();
    entry->choices = d10_look_choices;
    entry->min = 0;
    entry->max = d10_lut_count;
    if (d10_look_cfg > d10_lut_count) d10_look_cfg = 0;
    if (d10_look_cfg < 0) d10_look_cfg = 0;
}

static struct menu_entry d10_look_sub[] = {
    {
        .name    = "10bit 709 direct",
        .max     = 1,
        .choices = CHOICES("OFF", "ON"),
        .select  = d10_sel_mode,
        .update  = d10_upd_mode,
        .help    = "D10V9 help switch",
    },
    {
        .name    = "Film effect",
        .priv    = &d10_look_cfg,
        .choices = d10_look_choices,
        .min     = 0,
        .max     = 0,
        .update  = d10_upd_look,
        .help    = "Fuji film .cube from ML/LUT_PHOTO/ on card, composed on C-Log3-to-709. Baked into recorded video while 10bit 709 direct ON.",
    },
    MENU_EOL
};

static struct menu_entry d10_menu[] = {
    {
        .name        = "10bit 709 direct",
        .children    = d10_look_sub,
        .select      = menu_open_submenu,
        .submenu_width = 420,
        .help        = "10bit 709 direct and Fuji film look options.",
    },
    {
        .name    = "D10V9 tag709",
        .shidden = 1,
        .max     = 1,
        .choices = CHOICES("OFF", "ON"),
        .select  = d10_sel_tag,
        .update  = d10_upd_tag,
        .help    = "D10V9 help tag",
    },
};

static unsigned int d10_init(void)
{
    d10_want = 0;
    d10_armed = 0;
    d10_tag_en = 1;
    d10_lut_ok = 0;
    d10_look_ok = 0;
    d10_look_sel = 0;
    d10_look_loaded = 0;
    d10_hook_st = 0;
    d10_known_count = 0;
    d10_tq_n = 0;
    s_tag_done = 0; s_tag_skip = 0;
    s_25_calls = 0; s_u0_25 = 0; s_u2_25 = 0; s_other_25 = 0; s_swaps = 0;

    uint32_t base = *(volatile uint32_t *)(uintptr_t)D10_POOL_BASE_PTR;
    if (base >= 0xE1400000u && base <= 0xE1500000u) d10_pool_area = base + D10_POOL_OFS;
    else d10_pool_area = 0;

    /* Synchronous init: LUT file read + 1-page hook installed before module load returns. */
    d10_load_lut();
    d10_hook_st = d10_install_hook();

    menu_add("Movie", d10_menu, 2);
    d10_task_run = 1;
    uint32_t t1 = task_create_own_stack("d10_709", 0x1c, 0x8000, d10_task_main, 0, &d10_stack_mem);
    if (!t1)
    {
        d10_armed = 0;
        d10_hook_st = (d10_hook_st == 1) ? -99 : d10_hook_st;
    }
    return 0;
}

static unsigned int d10_deinit(void)
{
    d10_want = 0;
    d10_armed = 0;      /* hook becomes 100% passthrough immediately */
    d10_lv_feed_active = 0;
    d10_look_ok = 0;
    d10_look_sel = 0;
    d10_task_run = 0;
    /* Never unpatch MMU page at runtime to avoid mid-flight code remap hazards. */
    return 0;
}

MODULE_CBRS_START()
    MODULE_NAMED_CBR("d10_hook_qry", d10_hook_cbr)
    MODULE_NAMED_CBR("d10_lv_feed", d10_lv_feed_cbr)
MODULE_CBRS_END()

MODULE_INFO_START()
    MODULE_INIT(d10_init)
    MODULE_DEINIT(d10_deinit)
MODULE_INFO_END()
