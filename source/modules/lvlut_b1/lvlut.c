/* lvlut - clean, safe on-camera .cube -> Canon Lucky 3D cube converter for R8 1.5.0.
 *
 * v6 (2026-12-27): physical backing RAM write + PL310 L2 invalidate, no patches_global churn:
 *  - Root-cause fix for 2nd-apply Err70 and stacking:
 *    Once the 64KB shadow pages are mapped via apply_patches (first apply only),
 *    subsequent LUT switches NEVER call unpatch_memory/apply_patches again.
 *    Switching only memcpy's into the already-mapped shadow RAM and cleans caches
 *    (same effect as patch_memory_rom fast path, zero MMU table churn, zero risk
 *    of E_UNPATCH_OVERWRITTEN leaving stale entries in patches_global).
 *  - Compose base is a persistent copy of Canon's factory stock tables captured
 *    on first clean apply, so repeated switches can NEVER stack onto an old LUT.
 *  - All output words masked to 30-bit Lucky node format (& 0x3FFFFFFF).
 *  - A lightweight 600ms guard task re-writes the expected LUT if Canon resets
 *    the Lucky table during CLog3 toggles / style switches (no manual CLog3
 *    toggle needed in most cases).
 */
#include <dryos.h>
#include <module.h>
#include <ml-cbr.h>
#include <menu.h>
#include <patch.h>
#include <string.h>
#include <propvalues.h>
#include <property.h>
#include <fio-ml.h>
#include <stdint.h>
#include <config.h>

#include "cube_conv.h"

extern int mmu_reserve_pages_for_patches(const struct patch *patches, uint32_t count);
extern int mmu_remap_rom_page(uint32_t addr);
struct lv_L2_info { uint8_t *phys_mem[16]; uint8_t *L2_table; uint32_t virt_page_mapped; uint32_t in_use; };
extern struct lv_mmu_conf { uint8_t *L1_table; uint32_t max_L2_tables; struct lv_L2_info *L2_tables; uint32_t m1; uint8_t *m2; uint8_t **m3; uint32_t m4; } global_mmu_conf;
extern uint32_t task_create_own_stack(const char *name, uint32_t prio, uint32_t stack_size,
                                      void *entry, void *arg, void **stack_mem);
extern void dcache_clean(uint32_t addr, uint32_t size, uint32_t keep1, uint32_t keep2);
extern void dcache_clean_multicore(uint32_t addr, uint32_t size, uint32_t keep1, uint32_t keep2);
extern void icache_invalidate(uint32_t addr, uint32_t size);
extern void gui_stop_menu(void);
extern int get_ms_clock(void);

#define lvlog(...) ((void)0) /* no periodic SD logging */

#define LUT_BASE_PTR    0x00018428u
#define LUT_AREA_OFS    0xE214u
#define LUT_CUBE_BYTES  62500u
#define LUT_WORDS       (LUT_CUBE_BYTES / 4u)
#define LUT_CUBES       3u
#define LUT_PAYLOAD     (LUT_CUBE_BYTES * LUT_CUBES)
#define LUT_STOCK_BLACK 0x00000000u
#define LUT_STOCK_WHITE 0x3FF00000u
#define LUT_CHUNK_MAX   0x10000u
#define LUT_MAX_CHUNKS  5

#define MAX_LUT_FILES   32
#define LUT_DIR         "ML/LUT_LOG/"

static char lut_path[MAX_LUT_FILES][144];
static char lut_label[MAX_LUT_FILES][96];
static const char *lut_choices[MAX_LUT_FILES + 1];
static const char *lut_empty_choice[1] = { "No .cube in ML/LUT_LOG" };
static int lut_count = 0;
static int lut_scanned = 0;
static int lut_slot_idx = 0;
static CONFIG_INT("lvlut_b1.enable", lvlut_enable, 0);
static int lvlut_last_en = -1;
static int lvlut_last_sel = -1;
static int lut_applied;

/* Persistent mapping state: pages stay mapped once established */
static uint32_t *g_stock_lut = 0;
static uint32_t *g_last_lnew = 0;
static volatile int lvlut_task_exit = 0;
static void *lvlut_stack_mem = 0;

/* Cross-module state pushed synchronously to d10's LUT upload hook via core ml-cbr. */
volatile uint32_t lvlut_feed_lut_base = 0;
volatile uint32_t lvlut_applied_flag = 0;
static volatile int lv_cmd = 0;             /* worker commands: 1=apply, 2=revert */
static int lv_hook_st = 0;                  /* -2=sharing d10 hook, 1=own fallback hook installed */
static int lv_own_hook_installed = 0;
static volatile uint32_t lv_local_feed_active = 0;
static uint32_t lv_u0_slot = 0, lv_u2_slot = 0;
static uint32_t lv_pool_area = 0;
static int lv_va_before = 1;
static int lv_va_saved = 0;
static int lv_cl_before = 3;
static int lv_stock_saved = 0;

typedef struct {
    uint32_t active;
    uint32_t bake;
    uint32_t cust_base;
    uint32_t stock_base;
    uint32_t ack;
} lv_feed_set_t;

typedef struct {
    uint32_t hook_st;
    uint32_t d10_want;
    uint32_t d10_active;
    uint32_t u0_slot;
    uint32_t u2_slot;
} d10_hook_reply_t;

static void lv_query_d10(d10_hook_reply_t *r)
{
    r->hook_st = 0u;
    r->d10_want = 0u;
    r->d10_active = 0u;
    r->u0_slot = 0u;
    r->u2_slot = 0u;
    ml_notify_cbr("d10_hook_qry", r); /* if d10 absent, stays all-zero */
}

static int lv_d10_want(void)
{
    d10_hook_reply_t r;
    lv_query_d10(&r);
    return (int)r.d10_want;
}

typedef struct {
    uint32_t active;
    uint32_t busy;
} lvlut_og_qry_t;

static int lv_ogate_in_use(void)
{
    lvlut_og_qry_t r = { 0u, 0u };
    ml_notify_cbr("ogate_qry", &r);
    return (r.active || r.busy) ? 1 : 0;
}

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

static void scan_lut_files(void)
{
    char prev_label[96];
    snprintf(prev_label, sizeof(prev_label), "%s",
             (lut_slot_idx >= 0 && lut_slot_idx < lut_count) ? lut_label[lut_slot_idx] : "");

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
    for (int i = 0; i < lut_count; i++) lut_choices[i] = lut_label[i];
    lut_scanned = 1;

    if (prev_label[0])
    {
        for (int i = 0; i < lut_count; i++)
        {
            if (strcmp(lut_label[i], prev_label) == 0)
            {
                lut_slot_idx = i;
                return;
            }
        }
    }
    if (lut_slot_idx >= lut_count) lut_slot_idx = lut_count > 0 ? lut_count - 1 : 0;
    if (lut_slot_idx < 0) lut_slot_idx = 0;
}

static MENU_UPDATE_FUNC(lut_pick_update)
{
    if (!lut_scanned) scan_lut_files();

    if (lut_count > 0)
    {
        entry->choices = lut_choices;
        entry->min = 0;
        entry->max = lut_count - 1;
    }
    else
    {
        entry->choices = lut_empty_choice;
        entry->min = 0;
        entry->max = 0;
    }
    if (lut_slot_idx > entry->max) lut_slot_idx = entry->max;
    if (lut_slot_idx < entry->min) lut_slot_idx = entry->min;
}

static uint32_t lut_area_runtime(void)
{
    uint32_t base = *(volatile uint32_t *)(uintptr_t)LUT_BASE_PTR;
    if (base < 0xE1400000u || base > 0xE1500000u) return 0;
    return base + LUT_AREA_OFS;
}

static int lut_stock_ok(uint32_t addr)
{
    const uint32_t *w = (const uint32_t *)(uintptr_t)addr;
    return w[0] == LUT_STOCK_BLACK && w[LUT_WORDS - 1u] == LUT_STOCK_WHITE;
}

/* Find physical backing RAM address for a remapped ROM virtual address
 * (exact mirror of kernel find_phys_mem in patch_mmu.c). */
static uint32_t lv_small_page_target(uint32_t addr, uint32_t l2tableaddr)
{
    uint32_t entry = *(volatile uint32_t *)(uintptr_t)(l2tableaddr + (((addr >> 12) & 0xffu) << 2));
    if (!(entry & 2u) || ((entry ^ addr) & 0xfffff000u) == 0) return 0;
    return entry & 0xfffff000u;
}

/* Hardware L1->L2 walk: works on 4KB small-page cores and 64KB builds,
 * independent of L2_tables struct stride (no phys_mem[] array assumption). */
static uint8_t *lv_find_phys(uint32_t va)
{
    if (va < 0xE0000000u) return (uint8_t *)(uintptr_t)va;
    uint8_t *l1 = global_mmu_conf.L1_table;
    if (!l1) return 0;
    uint32_t l1_entry = *(volatile uint32_t *)(uintptr_t)(l1 + ((va >> 20) << 2));
    if ((l1_entry & 3u) != 1u) return 0;
    uint32_t l2_base = l1_entry & 0xFFFFFC00u;
    uint32_t sp = lv_small_page_target(va, l2_base);
    if (sp) return (uint8_t *)(uintptr_t)(sp + (va & 0xFFFu));
    uint32_t e = *(volatile uint32_t *)(uintptr_t)(l2_base + (((va >> 16) & 0xfu) << 2));
    if ((e & 3u) == 1u && ((e ^ va) & 0xFFFF0000u) != 0)
        return (uint8_t *)(uintptr_t)((e & 0xFFFF0000u) + (va & 0xFFFFu));
    return 0;
}

static inline uint32_t lv_cli(void)
{
    uint32_t cpsr, tmp;
    asm volatile("mrs %0, cpsr\n\torr %1, %0, #0x80\n\tmsr cpsr_c, %1" : "=r"(cpsr), "=r"(tmp) : : "memory");
    return cpsr;
}
static inline void lv_sei(uint32_t cpsr)
{
    asm volatile("msr cpsr_c, %0" :: "r"(cpsr) : "memory");
}

static volatile int g_lv_busy = 0;

/* Write data directly into physical backing RAM and do the exact cache sync
 * sequence from patch_memory_rom fast path (physical addresses to cache regs,
 * PL310 L2 invalidate by PA, VA clean+invalidate). Never touches MMU tables or
 * patches_global. */
static inline void lv_dcache_ci_va(uint32_t addr, uint32_t span)
{
    for (uint32_t v = addr & ~31u; v < addr + span; v += 32u)
        asm volatile("mcr p15, 0, %0, c7, c14, 1" :: "r"(v) : "memory");
    asm volatile("mcr p15, 0, %0, c7, c10, 4" :: "r"(0) : "memory");
}

static inline void lv_l2_invalidate_pa(uint32_t phys_addr, uint32_t size)
{
    uint32_t cur = phys_addr & ~31u;
    uint32_t end = phys_addr + size;
    while (cur < end)
    {
        *(volatile uint32_t *)(uintptr_t)0xC1100770u = cur;
        cur += 32u;
    }
    *(volatile uint32_t *)(uintptr_t)0xC1100730u = 0;
    asm volatile("mcr p15, 0, %0, c7, c10, 4" :: "r"(0) : "memory");
}

/* R8 1.5.0 Canon C-Log3 property: ONLY 0 or 3 are EVER requested (1/4 trigger Err70 assert). */
#define LV_PROP_CANON_LOG 0x8004004Du

static int lv_c3_read(void)
{
    int v = -1;
    prop_read_int(LV_PROP_CANON_LOG, &v);
    return v;
}

static int lv_c3_request_verified(int target_val, int timeout_ms, int req_interval_ms)
{
    if (target_val != 0 && target_val != 3) return 0; /* hard whitelist */
    int t0 = get_ms_clock();
    int last_req = -100000;
    for (;;)
    {
        int now = get_ms_clock();
        int el = now - t0;
        if (el > timeout_ms) break;
        int c3 = lv_c3_read();
        if (c3 == target_val) return 1;
        if (!RECORDING && el - last_req >= req_interval_ms)
        {
            int v = target_val;
            prop_request_change_unfiltered(LV_PROP_CANON_LOG, &v, 4);
            last_req = el;
        }
        msleep(40);
    }
    return (lv_c3_read() == target_val) ? 1 : 0;
}

/* R8 1.5.0 Canon View Assist property (same as PROP_CANON_LOG_VIEW_ASSIST_R8). */
#define LV_PROP_VIEW_ASSIST 0x800000A9u
static int lv_prop_req_once(uint32_t prop_id, int target, int timeout_ms, int req_interval_ms);
static int lv_set_view_assist(int want_on)
{
    if (RECORDING) return -2;
    int want = want_on ? 1 : 0;
    int ok = lv_prop_req_once(LV_PROP_VIEW_ASSIST, want, 1500, 350);
    return ok ? want : -1;
}

/* ---------------- Unit 0 & Unit 2 LUT upload pointer control (shared with d10_709 or own fallback) ---------------- */
__asm__(
    ".syntax unified\n"
    ".text\n"
    ".align 2\n"
    ".arm\n"
    ".global lv_lut_tramp\n"
    "lv_lut_tramp:\n"
    "    push {r4, r5, r6, r7, r8, lr}\n"
    "    mov r4, r0\n"
    "    mov r5, r1\n"
    "    mov r6, r2\n"
    "    mov r7, sp\n"
    "    bic sp, sp, #7\n"
    "    mov r1, r5\n"
    "    mov r2, r6\n"
    "    bl lv_choose_cube\n"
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
extern void lv_lut_tramp(void);
extern int apply_patches(struct patch *patches, uint32_t count);
extern int convert_f_patch_to_patch(struct function_hook_patch *f_patch, struct patch *patch_out, uint8_t *hook_mem_out);
static struct function_hook_patch lv_fp;
static struct patch lv_p;
static uint8_t lv_hook_mem[8] __attribute__((aligned(8)));

/* Fast one-shot property request (whitelist CL 0/3 and VA 0/1 only). Same proven pattern as d10. */
static int lv_prop_req_once(uint32_t prop_id, int target, int timeout_ms, int req_interval_ms)
{
    if (prop_id == LV_PROP_CANON_LOG && target != 0 && target != 3) return 0;
    if (prop_id == LV_PROP_VIEW_ASSIST && target != 0 && target != 1) return 0;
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

/* Force a real VA property transition so Canon's display-side VA engine actually engages/releases. */
static void lv_va_force_to(int target)
{
    if (RECORDING) return;
    if (target == 1)
    {
        int v0 = 0;
        prop_request_change_unfiltered(LV_PROP_VIEW_ASSIST, &v0, 4);
        msleep(220);
        if (RECORDING) return;
        lv_prop_req_once(LV_PROP_VIEW_ASSIST, 1, 1300, 250);
    }
    else
    {
        lv_prop_req_once(LV_PROP_VIEW_ASSIST, 0, 1000, 200);
    }
}

/* NO bare FIFO pushes here (v4 22:03 freeze root cause): bare 0xE01F2451 / 0xE01F3AC7 calls
 * bypass Canon's EngRscDevMultiDirect lock and race Canon's async LUT uploader.
 * Instead we ONLY swap cube pointers in the shared hook and let Canon's OWN C-Log3
 * reload task upload our pointers cleanly under its own engine lock. */
static int lv_reload_cl3_native(void)
{
    if (RECORDING) return -1;
    int r0 = lv_prop_req_once(LV_PROP_CANON_LOG, 0, 1200, 300);
    msleep(140);
    if (RECORDING) return -1;
    int r3 = lv_prop_req_once(LV_PROP_CANON_LOG, 3, 2200, 400);
    return (r0 == 1 && r3 == 1) ? 0 : -4;
}

/* Plan A apply: custom LUT drives both preview and recording via pointer swap. */
static int lv_apply_seq_fast(void)
{
    if (RECORDING) return -1;
    lv_va_force_to(0);
    if (RECORDING) return -5;
    int rr = lv_reload_cl3_native();
    if (rr != 0) return -4;
    msleep(350);
    if (RECORDING) return -5;
    /* Ensure View Assist stays OFF on screen after C-Log3 init settles (explicit real request). */
    lv_prop_req_once(LV_PROP_VIEW_ASSIST, 0, 900, 200);
    return 0;
}

static int lv_revert_seq_fast(void)
{
    int have_va = lv_va_saved;
    int va_target = lv_va_before;
    int cl_target = (lv_cl_before == 3) ? 3 : 0;
    /* feed is already cleared by caller -> hook returns stock cube pointers now.
     * One native C-Log3 reload flushes ctx+0x68 back to Canon's stock C-Log3 cube. */
    if (!RECORDING)
    {
        if (lv_c3_read() == 3 && cl_target == 3)
        {
            lv_reload_cl3_native();
        }
        else
        {
            lv_prop_req_once(LV_PROP_CANON_LOG, cl_target, 2200, 400);
        }
        msleep(250);
    }
    lv_va_saved = 0;
    if (!have_va || RECORDING) return 0;
    lv_va_force_to(va_target);
    return 0;
}

/* Own fallback hook: when feed active, units 0 & 2 both get custom LUT. */
uint32_t lv_choose_cube(uint32_t unit, uint32_t cube, uint32_t count)
{
    if (count != LUT_WORDS) return cube;
    if (unit != 0u && unit != 2u) return cube;
    uint32_t area = lut_area_runtime();
    uint32_t slot = 0;
    int from_pool = 0;
    if (area != 0u && cube >= area)
    {
        uint32_t off = cube - area;
        if (off < LUT_PAYLOAD && (off % LUT_CUBE_BYTES) == 0u)
        {
            slot = off / LUT_CUBE_BYTES;
            from_pool = 1;
        }
    }
    if (from_pool)
    {
        if (unit == 0u) lv_u0_slot = slot;
        else lv_u2_slot = slot;
    }
    else
    {
        slot = (unit == 0u) ? lv_u0_slot : lv_u2_slot;
    }
    if (!lv_local_feed_active || !g_last_lnew || !g_stock_lut) return cube;
    return (uint32_t)(uintptr_t)(g_last_lnew + (slot % 3u) * LUT_WORDS);
}

static int lv_install_own_hook(void)
{
    volatile uint32_t *pa = (volatile uint32_t *)(uintptr_t)0xE0840F9Cu;
    if (pa[0] != 0xf8554dd5u || pa[1] != 0x66634020u) return -10;
    memset(&lv_fp, 0, sizeof(lv_fp));
    memset(&lv_p, 0, sizeof(lv_p));
    memset(lv_hook_mem, 0, sizeof(lv_hook_mem));
    lv_fp.patch_addr = 0xE0840F9Cu;
    memcpy(lv_fp.orig_content, (const void *)(uintptr_t)0xE0840F9Cu, 8);
    lv_fp.target_function_addr = ((uint32_t)(uintptr_t)&lv_lut_tramp) & ~1u;
    lv_fp.description = "lvlut v3";
    if (convert_f_patch_to_patch(&lv_fp, &lv_p, lv_hook_mem) != 0) return -2;
    lv_p.keep_rom_memtype = 1;
    int rres = mmu_reserve_pages_for_patches(&lv_p, 1);
    if (rres != 0) return -30 - rres;
    int rap = apply_patches(&lv_p, 1);
    if (rap != 0) return -50 + rap;
    uint32_t exp0 = (uint32_t)lv_hook_mem[0] | ((uint32_t)lv_hook_mem[1] << 8) |
                    ((uint32_t)lv_hook_mem[2] << 16) | ((uint32_t)lv_hook_mem[3] << 24);
    uint32_t exp1 = (uint32_t)lv_hook_mem[4] | ((uint32_t)lv_hook_mem[5] << 8) |
                    ((uint32_t)lv_hook_mem[6] << 16) | ((uint32_t)lv_hook_mem[7] << 24);
    if (pa[0] != exp0 || pa[1] != exp1) return -60;
    return 1;
}

/* Push feed state synchronously to d10 via CBR (instant, no polling wait).
 * If d10 doesn't handle it, fall back to own hook installed once. Returns 0 on success. */
static int lv_apply_feed_to_hook(uint32_t active)
{
    lv_feed_set_t r;
    r.active = active ? 1u : 0u;
    r.bake = 1u;
    r.cust_base = (uint32_t)(uintptr_t)g_last_lnew;
    r.stock_base = (uint32_t)(uintptr_t)g_stock_lut;
    r.ack = 0u;
    ml_notify_cbr("d10_lv_feed", &r);
    if (r.ack == 0xD10A09u)
    {
        lv_local_feed_active = 0; /* own hook (if ever installed) stays pure passthrough */
        lv_hook_st = -2;
        return 0;
    }
    if (!lv_own_hook_installed)
    {
        int hrc = lv_install_own_hook();
        if (hrc != 1) { lv_hook_st = hrc; lv_local_feed_active = 0; return hrc; }
        lv_own_hook_installed = 1;
        lv_hook_st = 1;
    }
    lv_local_feed_active = active ? 1u : 0u;
    return 0;
}

static void lv_do_apply_task(void);
static void lv_do_revert_task(void);

static void lvlut_guard_task(void *arg)
{
    (void)arg;
    for (;;)
    {
        msleep(50);
        if (lvlut_task_exit) return;
        if (lv_cmd)
        {
            int cmd = lv_cmd;
            lv_cmd = 0;
            if (cmd == 1) lv_do_apply_task();
            else if (cmd == 2) lv_do_revert_task();
        }
        /* 统一逻辑：菜单第一项开关变化 -> 应用/还原；开启时切换 LUT 文件 -> 自动重新应用 */
        if (!lv_cmd && !g_lv_busy)
        {
            if (lvlut_last_en < 0 || lvlut_last_sel < 0)
            {
                /* 开机默认不自动套用：历史上未生效的 ON 状态在启动时归零 */
                if (lvlut_enable) lvlut_enable = 0;
                lvlut_last_en = lvlut_enable;
                lvlut_last_sel = lut_slot_idx;
            }
            else if (lvlut_last_en != lvlut_enable ||
                     (lvlut_enable && lvlut_last_sel != lut_slot_idx))
            {
                lvlut_last_en = lvlut_enable;
                lvlut_last_sel = lut_slot_idx;
                if (lvlut_enable) lv_cmd = 1;
                else if (lut_applied || lvlut_applied_flag) lv_cmd = 2;
            }
        }
        /* No pool RAM writes, no MMU remaps, no periodic SD logs:
         * unit 0 & unit 2 pointers are swapped at upload time from persistent heap buffers. */
    }
}

static int lut_apply_internal(void)
{
    if (RECORDING) { NotifyBox(3000, "Stop recording first to change Log LUT"); return -1; }
    if (lv_ogate_in_use()) { NotifyBox(3000, "Open Gate 已开启或设置中\n请先关闭 Open Gate"); return -14; }
    if (lv_d10_want()) { NotifyBox(3000, "LVEXCL lvlut blocked"); return -13; }
    if (lut_count == 0) scan_lut_files();
    if (lut_count == 0 || lut_slot_idx >= lut_count)
    {
        NotifyBox(4000, "No .cube files found in ML/LUT_LOG/\nPut .cube files there and tap Refresh");
        return -12;
    }

    g_lv_busy = 1;
    uint32_t start = lut_area_runtime();
    if (!start || !g_stock_lut || !g_last_lnew)
    {
        g_lv_busy = 0;
        NotifyBox(3500, "LUT: memory/area not ready");
        return -2;
    }

    /* Pause feed while building buffer (hook passes stock ROM through during compose) */
    lv_local_feed_active = 0;
    ml_notify_cbr("d10_lv_feed", &(lv_feed_set_t){ 0u, 0u, 0u, 0u, 0u });

    if (!lv_stock_saved)
    {
        for (int i = 0; i < (int)LUT_CUBES; i++)
        {
            if (!lut_stock_ok(start + (uint32_t)i * LUT_CUBE_BYTES))
            {
                g_lv_busy = 0;
                NotifyBox(3500, "Stock LUT not clean (power off/on once)");
                return -3;
            }
        }
        memcpy(g_stock_lut, (const void *)(uintptr_t)start, LUT_PAYLOAD);
        lv_stock_saved = 1;
    }

    cc_t *c = (cc_t *)malloc(sizeof(cc_t));
    if (!c) { g_lv_busy = 0; NotifyBox(3000, "LUT: out of memory"); return -4; }
    memset(c, 0, sizeof(*c));
    cc_init(c);

    uint32_t sz = 0;
    const char *path = lut_path[lut_slot_idx];
    int open_ok = (FIO_GetFileSize(path, &sz) == 0);
    FILE *f = open_ok ? FIO_OpenFile(path, O_RDONLY) : NULL;
    char *buf = f ? (char *)malloc(2048) : NULL;
    if (!f || !buf)
    {
        if (f) FIO_CloseFile(f);
        free(buf);
        cc_free(c); free(c);
        g_lv_busy = 0;
        NotifyBox(4000, "Cannot read file:\n%s", path);
        return -5;
    }

    int nread;
    while ((nread = FIO_ReadFile(f, buf, 2048)) > 0)
        if (cc_feed(c, buf, (uint32_t)nread)) break;
    FIO_CloseFile(f);
    free(buf);

    int crc = cc_finish(c);
    if (crc != CC_OK)
    {
        cc_free(c); free(c);
        g_lv_busy = 0;
        NotifyBox(4500, ".cube parse error: %s", cc_err_str(crc));
        return -6;
    }

    cc_stats_t st;
    memset(&st, 0, sizeof(st));
    for (int i = 0; i < (int)LUT_CUBES; i++)
    {
        cc_compose(g_stock_lut + (size_t)i * LUT_WORDS,
                   g_last_lnew + (size_t)i * LUT_WORDS,
                   LUT_WORDS, c, &st);
    }
    cc_free(c); free(c);

    uint32_t nonzero = 0;
    for (uint32_t k = 0; k < LUT_WORDS * LUT_CUBES; k++)
    {
        g_last_lnew[k] &= 0x3FFFFFFFu;
        if (g_last_lnew[k] & 0x3FF00000u) nonzero++;
    }
    if (nonzero < (LUT_WORDS / 4u))
    {
        g_lv_busy = 0;
        NotifyBox(4000, "Converted LUT failed sanity check");
        return -8;
    }

    if (lv_ogate_in_use())
    {
        g_lv_busy = 0;
        NotifyBox(3000, "Open Gate 已开启或设置中\n请先关闭 Open Gate");
        return -14;
    }

    if (lv_d10_want())
    {
        g_lv_busy = 0;
        NotifyBox(3000, "LVEXCL lvlut blocked");
        return -13;
    }

    if (!lut_applied)
    {
        int va = 0, cl = 3;
        prop_read_int(LV_PROP_VIEW_ASSIST, &va);
        prop_read_int(LV_PROP_CANON_LOG, &cl);
        lv_va_before = va ? 1 : 0;
        lv_cl_before = (cl == 3) ? 3 : 0;
        lv_va_saved = 1;
    }

    int hrc = lv_apply_feed_to_hook(1); /* set pointers BEFORE C-Log3 ON */
    if (hrc != 0)
    {
        lut_applied = 0; lvlut_applied_flag = 0;
        g_lv_busy = 0;
        NotifyBox(3500, "LVBAKE fail");
        return hrc;
    }

    lut_applied = 1;
    lvlut_applied_flag = 1;
    lv_pool_area = start;

    int rc = lv_apply_seq_fast();
    g_lv_busy = 0;
    gui_stop_menu();
    msleep(40);
    NotifyBox(1800, (rc == 0) ? "LVBAKE done bake" : "LVBAKE fail");
    return rc;
}

static void lv_do_apply_task(void)
{
    if (RECORDING) { NotifyBox(3000, "Stop recording first to change Log LUT"); lvlut_enable = 0; return; }
    if (lv_ogate_in_use()) { NotifyBox(3000, "Open Gate 已开启或设置中\n请先关闭 Open Gate"); lvlut_enable = 0; return; }
    if (lv_d10_want()) { NotifyBox(3000, "LVEXCL lvlut blocked"); lvlut_enable = 0; return; }
    if (lut_apply_internal() != 0) lvlut_enable = 0;
}

static void lv_do_revert_task(void)
{
    if (g_lv_busy || RECORDING) return;
    g_lv_busy = 1;
    lut_applied = 0;
    lvlut_applied_flag = 0;
    lvlut_feed_lut_base = 0;
    lv_apply_feed_to_hook(0); /* 100% passthrough immediately */
    int rc = lv_revert_seq_fast();
    g_lv_busy = 0;
    gui_stop_menu();
    msleep(40);
    NotifyBox(1800, rc == 0 ? "LVBAKE done stock" : "LVBAKE fail");
}

static void apply_btn(void *priv, int delta)
{
    (void)priv; (void)delta;
    if (RECORDING) { NotifyBox(3000, "Stop recording first to change Log LUT"); return; }
    if (g_lv_busy || lv_cmd) { NotifyBox(2000, "LVBAKE busy"); return; }
    if (lv_ogate_in_use()) { NotifyBox(3000, "Open Gate 已开启或设置中\n请先关闭 Open Gate"); return; }
    if (lv_d10_want()) { NotifyBox(3000, "LVEXCL lvlut blocked"); return; }
    lv_cmd = 1;
}

static void revert_btn(void *priv, int delta)
{
    (void)priv; (void)delta;
    if (g_lv_busy || lv_cmd) { NotifyBox(2000, "LVBAKE busy"); return; }
    lv_cmd = 2;
}

static void refresh_btn(void *priv, int delta)
{
    (void)priv; (void)delta;
    scan_lut_files();
    menu_set_dirty();
    NotifyBox(2500, "Found %d .cube file(s) in ML/LUT_LOG", lut_count);
}

static const char *lut_on_off[] = { "OFF", "ON", NULL };

static struct menu_entry lut_sub[] = {
    {
        .name = "Enable",
        .priv = &lvlut_enable,
        .choices = lut_on_off,
        .min = 0,
        .max = 1,
        .help = "Turn Log Live LUT on or off. ON loads the selected .cube onto the Canon Log LUT slots; OFF restores Canon's stock Log LUT immediately.",
    },
    {
        .name = "LUT file",
        .priv = &lut_slot_idx,
        .choices = lut_choices,
        .min = 0,
        .max = 0,
        .update = lut_pick_update,
        .help = "Pick any .cube file in ML/LUT_LOG/ on the SD card. When Enable is ON, changing the file reloads it automatically.",
    },
    {
        .name = "Refresh .cube List",
        .select = refresh_btn,
        .help = "Rescan the ML/LUT_LOG/ folder on the SD card and update the dropdown with the current .cube filenames.",
    },
    MENU_EOL
};

static struct menu_entry lut_outer[] = {
    {
        .name = "Log Live LUT",
        .help = "LVBAKE help outer",
        .children = lut_sub,
        .select = menu_open_submenu,
        .submenu_width = 440,
        .help2 = "LVBAKE help outer2",
    }
};

static unsigned int lvlut_init(void)
{
    lut_choices[0] = lut_empty_choice[0];
    lv_cmd = 0;
    lv_local_feed_active = 0;
    lvlut_feed_lut_base = 0;
    lvlut_applied_flag = 0;
    lv_pool_area = lut_area_runtime();

    /* Persistent buffers allocated once: never freed/reallocated while hook can point at them. */
    if (!g_stock_lut) g_stock_lut = (uint32_t *)fio_malloc(LUT_PAYLOAD);
    if (!g_last_lnew) g_last_lnew = (uint32_t *)fio_malloc(LUT_PAYLOAD);

    menu_add("Movie", lut_outer, 1);
    lvlut_task_exit = 0;
    task_create_own_stack("lvlut_guard", 0x1e, 0x8000,
                          (void *)lvlut_guard_task, NULL, &lvlut_stack_mem);
    return 0;
}

static unsigned int lvlut_deinit(void)
{
    int was_applied = lut_applied;
    lvlut_task_exit = 1;
    lv_cmd = 0;
    lut_applied = 0;
    lvlut_applied_flag = 0;
    lvlut_feed_lut_base = 0;
    lv_apply_feed_to_hook(0); /* hook passthrough immediately */
    if (was_applied && !RECORDING) lv_set_view_assist(lv_va_saved ? lv_va_before : 0);
    return 0;
}

typedef struct {
    uint32_t active;
    uint32_t busy;
} lvlut_qry_t;

static ml_cbr_action lvlut_qry_cbr(const char *event, void *data)
{
    (void)event;
    if (!data) return ML_CBR_CONTINUE;
    lvlut_qry_t *r = (lvlut_qry_t *)data;
    r->active = (lut_applied || lvlut_applied_flag || lvlut_feed_lut_base) ? 1u : 0u;
    r->busy = (g_lv_busy || lv_cmd) ? 1u : 0u;
    return ML_CBR_CONTINUE;
}

MODULE_CBRS_START()
MODULE_NAMED_CBR("lvlut_qry", lvlut_qry_cbr)
MODULE_CBRS_END()

MODULE_INFO_START()
    MODULE_INIT(lvlut_init)
    MODULE_DEINIT(lvlut_deinit)
MODULE_INFO_END()

MODULE_CONFIGS_START()
    MODULE_CONFIG(lvlut_enable)
MODULE_CONFIGS_END()
