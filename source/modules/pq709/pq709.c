/*
 * pq709 — HDR PQ -> BT.709 direct out via Lucky 3D LUT interception (R8 1.5.0)
 *
 * Mechanism (no FIFO pushes, no CLog3 writes, no View Assist changes, no LV restarts):
 *  - One 8-byte MMU patch (1 MMU page total) at 0xE0840C48, the common low-level Lucky
 *    3D LUT DMA entry (r0=unit, r1=cube_ptr, r2=count).
 *  - Hook context is pure register/int C (no locks, no prop_read, no malloc, no sleep, no I/O):
 *    swaps r1 with our PQ->709 cube pointer only when armed and count==15625 (25^3).
 *    Canon's own thread then finishes the upload at exact native timing and context.
 *  - Off/On toggle just changes a volatile flag in RAM -> instant (no menu delay, no black screen).
 *  - MP4 post-processing (only takes recorded with mode active, newly created after baseline):
 *    replaces 7-byte colr nclx payload transfer/primary fields with BT.709 (1/1/1) on a
 *    separate own-stack worker thread after recording stops. Never calls FIO_Flush, never
 *    touches LogInfo. No SD logs are written by this module.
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
#include <string.h>
#include <fio-ml.h>

extern int mmu_reserve_pages_for_patches(const struct patch *patches, uint32_t count);
extern int apply_patches(struct patch *patches, uint32_t count);
extern int convert_f_patch_to_patch(struct function_hook_patch *f_patch, struct patch *patch_out, uint8_t *hook_mem_out);
extern const char *ml_tr(const char *en);
extern uint32_t task_create_own_stack(const char *name, uint32_t prio, uint32_t stack_size, void *entry, void *arg, void **stack_mem);

#define PQ_LUT_FILE     "ML/LUT/pq709.lut"
#define PQ_LUT_BYTES    (62500u * 3u)
#define PQ_WORDS        15625u
#define PQ_UNIT_LUT     0xE0840C48u

#define PROP_MOV_HDR    0x80020075u
#define PROP_CANON_LOG  0x8004004Du

static uint8_t *pq_cube_mem;             /* 64B-aligned 3*62500 buffer */
static uint32_t pq_cube_ptr[3];          /* aligned pointers to variant A/B/C */

static volatile int pq_mode = 0;         /* 0=OFF, 1=Auto(HDR PQ), 2=Force (test) */
static volatile int pq_variant = 0;      /* 0=A, 1=B, 2=C */
static volatile int pq_tag_en = 1;       /* auto rewrite colr to BT.709 */
static volatile int pq_armed = 0;        /* read by IRQ/real-time hook: atomic 32-bit flag */
static volatile int pq_lut_ok = 0;
static volatile int pq_hook_st = 0;      /* 0=not installed, 1=OK, <0=error */

/* Hook diagnostics (written from hook, read by task/menu) */
static volatile uint32_t s_tot_calls = 0;
static volatile uint32_t s_25_calls = 0;
static volatile uint32_t s_swaps = 0;
static volatile uint32_t s_last_unit = 0;
static volatile uint32_t s_last_cube = 0;
static volatile uint32_t s_last_used = 0;

/* Camera state (updated in task only) */
static volatile int s_movhdr = 0;
static volatile int s_clog = 0;
static volatile int s_tag_queued = 0;
static volatile int s_tag_done = 0;
static volatile int s_tag_skip = 0;

/* 64B aligned buffers for DMA-safe FIO */
static uint8_t pq_io_buf[4096 + 32] __attribute__((aligned(64)));
static uint8_t pq_wr7[64] __attribute__((aligned(64)));
static uint8_t pq_rd7[64] __attribute__((aligned(64)));

static struct function_hook_patch pq_fp;
static struct patch pq_p;
static uint8_t pq_hook_mem[8] __attribute__((aligned(8)));

/*
 * Pure integer C hook — MUST remain lock-free, malloc-free, prop-free, float-free.
 * Inputs: unit, cube, count. Returns cube pointer to pass in r1.
 */
uint32_t pq_choose_cube(uint32_t unit, uint32_t cube, uint32_t count)
{
    s_tot_calls++;
    if (count != PQ_WORDS) return cube;

    s_25_calls++;
    s_last_unit = unit;
    s_last_cube = cube;

    if (pq_armed)
    {
        int v = pq_variant;
        if (v < 0 || v > 2) v = 0;
        uint32_t ptr = pq_cube_ptr[v];
        if (ptr)
        {
            s_swaps++;
            s_last_used = ptr;
            return ptr;
        }
    }
    return cube;
}

/*
 * Trampoline entered at 0xE0840C48 after original 0xE0840C44 push {r4,r5}
 * and 0xE0840C46 movs r3,#0 have already run.
 * Overwritten window 0xE0840C48..0xE0840C4F:
 *   ldr r5, [pc, #0x354]     ; r5 = 0xE22A5600 (loaded from literal 0xE0840FA0)
 *   ldr.w r4, [r5, r0, lsl#2]; r4 = unit MMIO base
 *   str r3, [r4, #0x64]      ; write 0 to [base+0x64]
 * We replay these exact 3 ops and branch to 0xE0840C50 (Thumb |1).
 * Stack on entry to our hook has [caller_r4, caller_r5] pushed by 0xE0840C44,
 * untouched by our symmetric push/pop, so original pop {r4,r5} at 0xE0840C54 matches.
 */
__asm__(
    ".syntax unified\n"
    ".text\n"
    ".align 2\n"
    ".arm\n"
    ".global pq3d_tramp\n"
    "pq3d_tramp:\n"
    "    push {r4, r5, r6, r7, r8, lr}\n"
    "    mov r4, r0\n"
    "    mov r5, r1\n"
    "    mov r6, r2\n"
    "    mov r7, sp\n"
    "    bic sp, sp, #7\n"
    "    mov r1, r5\n"
    "    mov r2, r6\n"
    "    bl pq_choose_cube\n"
    "    mov sp, r7\n"
    "    mov r2, r6\n"
    "    mov r1, r0\n"
    "    mov r0, r4\n"
    "    pop {r4, r5, r6, r7, r8, lr}\n"
    "    ldr r5, =0xE22A5600\n"
    "    ldr r4, [r5, r0, lsl #2]\n"
    "    movs r3, #0\n"
    "    str r3, [r4, #0x64]\n"
    "    ldr r12, =0xE0840C51\n"
    "    bx r12\n"
    "    .ltorg\n"
);
extern void pq3d_tramp(void);

static int pq_install_hook(void)
{
    volatile uint32_t *p = (volatile uint32_t *)(uintptr_t)PQ_UNIT_LUT;
    if (p[0] != 0xf8554dd5u || p[1] != 0x66634020u) return -10;

    memset(&pq_fp, 0, sizeof(pq_fp));
    memset(&pq_p, 0, sizeof(pq_p));
    memset(pq_hook_mem, 0, sizeof(pq_hook_mem));

    pq_fp.patch_addr = PQ_UNIT_LUT;
    memcpy(pq_fp.orig_content, (const void *)(uintptr_t)PQ_UNIT_LUT, 8);
    pq_fp.target_function_addr = ((uint32_t)(uintptr_t)&pq3d_tramp) & ~1u;
    pq_fp.description = "pq709 3d";

    if (convert_f_patch_to_patch(&pq_fp, &pq_p, pq_hook_mem) != 0) return -2;
    pq_p.keep_rom_memtype = 1;

    int rres = mmu_reserve_pages_for_patches(&pq_p, 1);
    if (rres != 0) return -30 - rres; /* distinguish reserve failure */

    int rap = apply_patches(&pq_p, 1);
    if (rap != 0) return -50 + rap;

    uint32_t got0 = p[0], got1 = p[1];
    uint32_t exp0 = (uint32_t)pq_hook_mem[0] | ((uint32_t)pq_hook_mem[1] << 8) |
                    ((uint32_t)pq_hook_mem[2] << 16) | ((uint32_t)pq_hook_mem[3] << 24);
    uint32_t exp1 = (uint32_t)pq_hook_mem[4] | ((uint32_t)pq_hook_mem[5] << 8) |
                    ((uint32_t)pq_hook_mem[6] << 16) | ((uint32_t)pq_hook_mem[7] << 24);
    if (got0 != exp0 || got1 != exp1) return -60;
    return 1;
}

static int pq_load_luts(void)
{
    FILE *f = FIO_OpenFile(PQ_LUT_FILE, O_RDONLY);
    if (!f) return -1;
    int64_t sz = FIO_SeekSkipFile(f, 0, SEEK_END);
    if (sz != (int64_t)PQ_LUT_BYTES)
    {
        FIO_CloseFile(f);
        return -2;
    }
    if (FIO_SeekSkipFile(f, 0, SEEK_SET) != 0)
    {
        FIO_CloseFile(f);
        return -3;
    }
    if (!pq_cube_mem)
    {
        uint8_t *raw = (uint8_t *)fio_malloc(PQ_LUT_BYTES + 64u);
        if (!raw)
        {
            FIO_CloseFile(f);
            return -4;
        }
        pq_cube_mem = (uint8_t *)(((uint32_t)(uintptr_t)raw + 63u) & ~63u);
    }
    uint8_t *dst = pq_cube_mem;
    uint32_t total = 0;
    while (total < PQ_LUT_BYTES)
    {
        uint32_t chunk = PQ_LUT_BYTES - total;
        if (chunk > 32768u) chunk = 32768u;
        int n = FIO_ReadFile(f, dst + total, chunk);
        if (n <= 0) break;
        total += (uint32_t)n;
    }
    FIO_CloseFile(f);
    if (total != PQ_LUT_BYTES) return -5;

    pq_cube_ptr[0] = (uint32_t)(uintptr_t)(dst + 0u * 62500u);
    pq_cube_ptr[1] = (uint32_t)(uintptr_t)(dst + 1u * 62500u);
    pq_cube_ptr[2] = (uint32_t)(uintptr_t)(dst + 2u * 62500u);
    pq_lut_ok = 1;
    return 1;
}

/* ---------------- MP4 colr tagging (proven d10_709 v8 pattern, no LogInfo) ---------------- */

static const uint8_t pq_colr_hdr[12] = {
    0x00, 0x00, 0x00, 0x13, 'c', 'o', 'l', 'r', 'n', 'c', 'l', 'x'
};

#define PQ_KNOWN_MAX 2048
static uint32_t pq_known_hash[PQ_KNOWN_MAX];
static int pq_known_count;
static uint32_t pq_hash_str(const char *s)
{
    uint32_t h = 0x811C9DC5u;
    while (*s) { h ^= (uint8_t)*s++; h *= 16777619u; }
    return h;
}
static int pq_known_has(uint32_t h)
{
    for (int i = 0; i < pq_known_count; i++)
        if (pq_known_hash[i] == h) return 1;
    return 0;
}
static void pq_known_add(uint32_t h)
{
    for (int i = 0; i < pq_known_count; i++)
        if (pq_known_hash[i] == h) return;
    if (pq_known_count < PQ_KNOWN_MAX) pq_known_hash[pq_known_count++] = h;
}

#define PQ_TQ_MAX 12
static char pq_tq[PQ_TQ_MAX][64];
static int pq_tq_n;
static uint32_t pq_tq_due[PQ_TQ_MAX];
static uint8_t pq_tq_tries[PQ_TQ_MAX];

#define PQ_JQ_CAP 16
static char pq_jq[PQ_JQ_CAP][64];
static uint32_t pq_jq_due[PQ_JQ_CAP];
static volatile unsigned int pq_jq_w = 0;
static volatile unsigned int pq_jq_r = 0;

static void pq_jq_push(const char *path)
{
    unsigned int w = pq_jq_w;
    unsigned int next = (w + 1u) & (PQ_JQ_CAP - 1u);
    if (next == pq_jq_r) return;
    strncpy(pq_jq[w & (PQ_JQ_CAP - 1u)], path, 63);
    pq_jq[w & (PQ_JQ_CAP - 1u)][63] = 0;
    pq_jq_due[w & (PQ_JQ_CAP - 1u)] = (uint32_t)get_ms_clock() + 1200u;
    __asm__ volatile ("" ::: "memory");
    pq_jq_w = next;
}
static void pq_tq_push_back(const char *path, uint32_t due)
{
    if (pq_tq_n >= PQ_TQ_MAX) return;
    strncpy(pq_tq[pq_tq_n], path, 63);
    pq_tq[pq_tq_n][63] = 0;
    pq_tq_due[pq_tq_n] = due;
    pq_tq_tries[pq_tq_n] = 0;
    pq_tq_n++;
}
static void pq_tq_pop_idx(int idx)
{
    if (pq_tq_n <= 0 || idx < 0 || idx >= pq_tq_n) return;
    for (int i = idx; i + 1 < pq_tq_n; i++)
    {
        strncpy(pq_tq[i], pq_tq[i + 1], 63);
        pq_tq[i][63] = 0;
        pq_tq_due[i] = pq_tq_due[i + 1];
        pq_tq_tries[i] = pq_tq_tries[i + 1];
    }
    pq_tq_n--;
}

static int pq_is_mp4(const char *n)
{
    size_t L = strlen(n);
    if (L < 5 || L > 40) return 0;
    const char *e = n + L - 4;
    return e[0] == '.' && (e[1] == 'M' || e[1] == 'm') &&
           (e[2] == 'P' || e[2] == 'p') && e[3] == '4';
}

static void pq_scan_dir(const char *dir, int mode)
{
    /* mode 0: baseline record only; mode 2: enqueue new unseen files */
    struct fio_file *file = alloc_fio_file();
    if (!file) return;
    struct fio_dirent *dirent = FIO_FindFirstEx(dir, file);
    if (dirent && !IS_ERROR(dirent))
    {
        do
        {
            struct file_info fi = convert_fio_file_info(file);
            if (fi.mode & ATTR_DIRECTORY) continue;
            if (!pq_is_mp4(fi.name)) continue;
            char full[64];
            int len = snprintf(full, sizeof(full), "%s/%s", dir, fi.name);
            if (len <= 0 || len >= (int)sizeof(full)) continue;
            uint32_t h = pq_hash_str(full);
            if (mode == 0)
            {
                pq_known_add(h);
            }
            else if (!pq_known_has(h))
            {
                pq_known_add(h);
                pq_jq_push(full);
            }
        }
        while (FIO_FindNextEx(dirent, file) == 0);
        FIO_FindClose(dirent);
    }
    free(file);
}

static void pq_for_each_mp4_dir(int mode)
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
                if (len > 0 && len < (int)sizeof(sub)) pq_scan_dir(sub, mode);
            }
            while (FIO_FindNextEx(dirent, file) == 0);
            FIO_FindClose(dirent);
        }
        free(file);
    }
}

static uint32_t pq_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}
static int pq_pread(FILE *f, uint64_t off, uint8_t *dst, uint32_t n)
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
static int pq_find_moov(FILE *f, int64_t fsize, uint64_t *ms, uint64_t *me)
{
    uint64_t pos = 0;
    for (int i = 0; i < 32 && pos + 16u < (uint64_t)fsize; i++)
    {
        if (FIO_SeekSkipFile(f, (int64_t)pos, SEEK_SET) != (int64_t)pos) return 0;
        if (FIO_ReadFile(f, pq_io_buf, 16) != 16) return 0;
        uint64_t sz = pq_be32(pq_io_buf);
        uint32_t hdr = 8;
        if (sz == 1u)
        {
            hdr = 16;
            sz = ((uint64_t)pq_be32(pq_io_buf + 8) << 32) | pq_be32(pq_io_buf + 12);
        }
        else if (sz == 0u) sz = (uint64_t)fsize - pos;
        if (sz < hdr || pos + sz > (uint64_t)fsize) return 0;
        if (memcmp(pq_io_buf + 4, "moov", 4) == 0)
        {
            *ms = pos + hdr;
            *me = pos + sz;
            return 1;
        }
        pos += sz;
    }
    return 0;
}

/* Returns 1 found PQ needing 709, 2 already 709, 0 other colr */
static int pq_locate_colr(FILE *f, uint64_t ms, uint64_t me, uint64_t *out_off)
{
    uint64_t pos = ms;
    while (pos < me)
    {
        uint32_t want = 4096u;
        if (pos + want > me) want = (uint32_t)(me - pos);
        if (!pq_pread(f, pos, pq_io_buf, want)) return 0;
        for (uint32_t k = 0; k + 19u <= want; k++)
        {
            if (memcmp(pq_io_buf + k, pq_colr_hdr, 12) != 0) continue;
            const uint8_t *v = pq_io_buf + k + 12;
            /* PQ transfer characteristic = 16 (0x0010). Never touch SDR (1) or C-Log3 (2). */
            if (v[2] != 0x00 || v[3] != 0x10) return 0;
            pq_rd7[0] = 0x00; pq_rd7[1] = 0x01;
            pq_rd7[2] = 0x00; pq_rd7[3] = 0x01;
            pq_rd7[4] = 0x00; pq_rd7[5] = 0x01;
            pq_rd7[6] = v[6]; /* preserve full-range flag byte */
            *out_off = pos + k + 12u;
            return 1;
        }
        if (want <= 32u) break;
        pos += want - 32u;
    }
    return 0;
}

static int pq_tag_one_mp4(const char *path)
{
    FILE *rf = FIO_OpenFile(path, O_RDONLY);
    if (!rf) return 0;
    int64_t fsz = FIO_SeekSkipFile(rf, 0, SEEK_END);
    uint64_t ms = 0, me = 0, colr_pos = 0;
    int st = 0;
    if (fsz > 0 && pq_find_moov(rf, fsz, &ms, &me))
        st = pq_locate_colr(rf, ms, me, &colr_pos);
    FIO_CloseFile(rf);
    if (RECORDING) return -1;
    if (st != 1) return -2;

    memcpy(pq_wr7, pq_rd7, 7);
    FILE *wf = FIO_OpenFile(path, O_RDWR | O_SYNC);
    if (!wf) return 0;
    int ok = 1;
    if (FIO_SeekSkipFile(wf, (int64_t)colr_pos, SEEK_SET) != (int64_t)colr_pos) ok = 0;
    if (ok && FIO_WriteFile(wf, pq_wr7, 7) != 7) ok = 0;
    FIO_CloseFile(wf);
    return ok ? 1 : 0;
}

static volatile int pq_tag_run = 1;
static void pq_tag_worker(void *arg)
{
    (void)arg;
    while (pq_tag_run)
    {
        msleep(200);
        while (pq_jq_r != pq_jq_w)
        {
            char path[64];
            unsigned int r = pq_jq_r & (PQ_JQ_CAP - 1u);
            strncpy(path, (const char *)pq_jq[r], 63);
            path[63] = 0;
            uint32_t due = pq_jq_due[r];
            unsigned int next_r = (pq_jq_r + 1u) & (PQ_JQ_CAP - 1u);
            pq_jq_r = next_r;
            if (pq_tq_n < PQ_TQ_MAX)
            {
                pq_tq_push_back(path, due);
                s_tag_queued++;
            }
        }

        uint32_t now = (uint32_t)get_ms_clock();
        for (int i = 0; i < pq_tq_n; )
        {
            if ((int32_t)(now - pq_tq_due[i]) < 0) { i++; continue; }
            if (RECORDING)
            {
                pq_tq_due[i] = now + 2000u;
                i++;
                continue;
            }
            char path[64];
            strncpy(path, pq_tq[i], 63);
            path[63] = 0;
            uint8_t tries = (uint8_t)(pq_tq_tries[i] + 1u);
            int r = pq_tag_one_mp4(path);
            if (r == 1)
            {
                s_tag_done++;
                pq_tq_pop_idx(i);
            }
            else if (r == -2)
            {
                s_tag_skip++;
                pq_tq_pop_idx(i);
            }
            else if (r != -1 && tries >= 4u)
            {
                s_tag_skip++;
                pq_tq_pop_idx(i);
            }
            else
            {
                pq_tq_tries[i] = tries;
                pq_tq_due[i] = (uint32_t)get_ms_clock() + 2000u;
                i++;
            }
        }
    }
}

/* ---------------- Main worker ---------------- */

static volatile int pq_task_run = 1;
static void *pq_stack_mem;
static void *pq_tag_stack_mem;

static void pq_task_main(void *arg)
{
    (void)arg;
    if (!RECORDING) pq_for_each_mp4_dir(0);

    int prev_rec = RECORDING ? 1 : 0;
    int take_good = 0;
    uint32_t last_base = (uint32_t)get_ms_clock();

    while (pq_task_run)
    {
        msleep(150);
        int mv = 0, cl = 0;
        prop_read_int(PROP_MOV_HDR, &mv);
        prop_read_int(PROP_CANON_LOG, &cl);
        s_movhdr = mv;
        s_clog = cl;

        int active = 0;
        if (pq_lut_ok && pq_hook_st == 1)
        {
            if (pq_mode == 2) active = 1;                 /* Force (manual test) */
            else if (pq_mode == 1 && mv != 0 && cl != 3) active = 1; /* Auto: HDR PQ, not C-Log3 */
        }
        pq_armed = active;

        int rec = RECORDING ? 1 : 0;
        if (rec && !prev_rec)
        {
            /* Record start edge */
            take_good = active ? 1 : 0;
        }
        else if (rec && prev_rec)
        {
            if (!active) take_good = 0; /* toggled off mid-clip: pixels inconsistent -> don't retag */
        }
        else if (!rec && prev_rec)
        {
            /* Record stop edge */
            if (take_good && pq_tag_en) pq_for_each_mp4_dir(2);
            take_good = 0;
        }
        prev_rec = rec;

        uint32_t now = (uint32_t)get_ms_clock();
        if (!rec && (uint32_t)(now - last_base) >= 4000u)
        {
            last_base = now;
            pq_for_each_mp4_dir(0);
        }
    }
}

/* ---------------- Menu (short strings, never overflow screen border) ---------------- */

static MENU_SELECT_FUNC(pq_sel_mode)
{
    (void)priv;
    pq_mode = (pq_mode + ((delta > 0) ? 1 : 2)) % 3;
}

static MENU_SELECT_FUNC(pq_sel_var)
{
    (void)priv;
    pq_variant = (pq_variant + ((delta > 0) ? 1 : 2)) % 3;
}

static MENU_SELECT_FUNC(pq_sel_tag)
{
    (void)priv;
    pq_tag_en = !pq_tag_en;
}

static MENU_UPDATE_FUNC(pq_upd_mode)
{
    (void)entry;
    MENU_SET_VALUE(pq_mode == 0 ? "OFF" : (pq_mode == 1 ? "Auto(HDR PQ)" : "Force test"));
}

static MENU_UPDATE_FUNC(pq_upd_var)
{
    (void)entry;
    MENU_SET_VALUE(pq_variant == 0 ? "A" : (pq_variant == 1 ? "B" : "C"));
}

static MENU_UPDATE_FUNC(pq_upd_tag)
{
    (void)entry;
    MENU_SET_VALUE(pq_tag_en ? "ON" : "OFF");
}

static MENU_UPDATE_FUNC(pq_upd_stat)
{
    (void)entry;
    /* Keep compact so it fits value column on camera screen */
    snprintf(info->value, MENU_MAX_VALUE_LEN, "H%d U%d S%d T%d/%d",
             pq_hook_st, (int)s_25_calls, (int)s_swaps, s_tag_done, s_tag_skip);
}

static MENU_UPDATE_FUNC(pq_upd_state)
{
    (void)entry;
    snprintf(info->value, MENU_MAX_VALUE_LEN, "M%d C%d A%d",
             s_movhdr, s_clog, pq_armed);
}

static MENU_SELECT_FUNC(pq_sel_noop);

static struct menu_entry pq_menu[] = {
    {
        .name    = "PQ709 switch",
        .max     = 2,
        .choices = CHOICES("OFF", "Auto", "Force"),
        .select  = pq_sel_mode,
        .update  = pq_upd_mode,
        .help    = "PQ709 help switch",
    },
    {
        .name    = "PQ709 curve",
        .max     = 2,
        .choices = CHOICES("A", "B", "C"),
        .select  = pq_sel_var,
        .update  = pq_upd_var,
        .help    = "PQ709 help curve",
    },
    {
        .name    = "PQ709 tag709",
        .max     = 1,
        .choices = CHOICES("OFF", "ON"),
        .select  = pq_sel_tag,
        .update  = pq_upd_tag,
        .help    = "PQ709 help tag",
    },
    {
        .name    = "PQ709 counters",
        .select  = pq_sel_noop,
        .update  = pq_upd_stat,
        .help    = "PQ709 help stat",
    },
    {
        .name    = "PQ709 state",
        .update  = pq_upd_state,
        .help    = "PQ709 help state",
    },
};

static MENU_SELECT_FUNC(pq_sel_noop)
{
    (void)priv;
    (void)delta;
}

static unsigned int pq_init(void)
{
    pq_mode = 0;
    pq_variant = 0;
    pq_tag_en = 1;
    pq_armed = 0;
    pq_lut_ok = 0;
    pq_hook_st = 0;
    pq_known_count = 0;
    pq_tq_n = 0;
    pq_jq_w = 0;
    pq_jq_r = 0;
    s_tag_done = 0; s_tag_skip = 0; s_tag_queued = 0;
    s_tot_calls = 0; s_25_calls = 0; s_swaps = 0;


    int lrc = pq_load_luts();
    int hrc = pq_install_hook();
    pq_hook_st = hrc;
    (void)lrc;

    menu_add("Movie", pq_menu, 5);
    pq_task_run = 1;
    pq_tag_run = 1;
    uint32_t t1 = task_create_own_stack("pq709", 0x1c, 0x8000, pq_task_main, 0, &pq_stack_mem);
    uint32_t t2 = task_create_own_stack("pq709_tag", 0x20, 0x8000, pq_tag_worker, 0, &pq_tag_stack_mem);
    if (!t1 || !t2)
    {
        pq_armed = 0;
        pq_hook_st = (hrc == 1) ? -99 : hrc;
    }
    return 0;
}

static unsigned int pq_deinit(void)
{
    pq_armed = 0;
    pq_task_run = 0;
    pq_tag_run = 0;
    /* Note: leave MMU hook patched until reboot to avoid unmapping code pages mid-flight;
     * with pq_armed=0 the hook passes original cube pointer 100% unchanged. */
    return 0;
}

MODULE_INFO_START()
    MODULE_INIT(pq_init)
    MODULE_DEINIT(pq_deinit)
MODULE_INFO_END()
