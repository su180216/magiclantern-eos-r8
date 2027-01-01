/* v8: Pure read-only snapshot of MP4 develop parameter blocks P and P2.
 * Chain verified from BlockAffineLayer method 0xE017ED0A:
 *   sub = *(u32 *)0x238A0; P = *(u32 *)(sub + 0x88); P2 = *(u32 *)(sub + 0x8C).
 * Dumps raw inline data (0x6800 B each) + up to 400 pointed sub-tables (1KB each)
 * on CanonLog / recording transitions. No hooks, no MMU writes, no table writes.
 */
#include <module.h>
#include <dryos.h>
#include <menu.h>
#include <string.h>
#include <stdio.h>
#include <stdint.h>
#include <propvalues.h>
#include <fio-ml.h>

#define RD32(a)          (*(volatile uint32_t *)(uintptr_t)(a))
#define RAM_LO           0x00010000u
#define PTR_MAX          0x0FF00000u
#define RAM_MAX_U32      0x10000000u
#define INLINE_SZ        0x6800u
#define MAX_TARGETS      400
#define PROP_CANON_LOG_R8 0x8004004Du

extern uint32_t task_create_own_stack(const char *name, uint32_t prio, uint32_t stack_size,
                                      void *entry, void *arg, void **stack_mem);
extern int prop_read_int(uint32_t prop, int *value);

static volatile int run_worker = 1;
static void *ct_stack_mem = 0;
static char st_msg[64] = "init";
static volatile uint32_t s_snaps = 0;

static int read_cl(void)
{
    int v = -1;
    prop_read_int(PROP_CANON_LOG_R8, &v);
    return v;
}

static int good_ram(uint32_t a)
{
    return (a >= RAM_LO && a < PTR_MAX && (a & 3u) == 0);
}

static uint32_t write_targets(FILE *f, uint32_t base, int src_id, uint32_t start_off, uint32_t end_off, uint32_t count)
{
    uint32_t buf[256]; /* 1024B chunk */
    for (uint32_t off = start_off; off + 4u <= end_off && count < MAX_TARGETS; off += 4u)
    {
        uint32_t t = RD32(base + off);
        if (!good_ram(t) || t + 1024u >= RAM_MAX_U32) continue;
        uint32_t d[3];
        d[0] = (uint32_t)src_id;
        d[1] = off;
        d[2] = t;
        FIO_WriteFile(f, d, 12);
        const volatile uint32_t *p = (const volatile uint32_t *)(uintptr_t)t;
        for (int k = 0; k < 256; k++) buf[k] = p[k];
        FIO_WriteFile(f, buf, 1024);
        count++;
    }
    return count;
}

static void dump_snapshot(int seq, int cl, int rec)
{
    char path[64];
    uint32_t sub = RD32(0x238A0u);
    uint32_t P = 0, P2 = 0;
    if (good_ram(sub)) {
        uint32_t a = RD32(sub + 0x88u);
        uint32_t b = RD32(sub + 0x8Cu);
        if (good_ram(a)) P = a;
        if (good_ram(b)) P2 = b;
    }

    snprintf(path, sizeof(path), "ML/LOGS/PD_%d_c%d_r%d.bin", seq, cl & 0xFF, rec & 0xFF);
    FILE *f = FIO_CreateFile(path);
    if (!f) return;

    uint32_t hdr[12];
    for (int i = 0; i < 12; i++) hdr[i] = 0;
    hdr[0] = 0x50444D50u;
    hdr[1] = (uint32_t)seq;
    hdr[2] = (uint32_t)cl;
    hdr[3] = (uint32_t)rec;
    hdr[4] = sub;
    hdr[5] = P;
    hdr[6] = P2;
    hdr[7] = INLINE_SZ;
    FIO_WriteFile(f, hdr, 48);

    uint32_t wbuf[256]; /* 1024B */
    if (P) {
        for (uint32_t off = 0; off < INLINE_SZ; off += 1024u) {
            const volatile uint32_t *p = (const volatile uint32_t *)(uintptr_t)(P + off);
            for (int k = 0; k < 256; k++) wbuf[k] = p[k];
            FIO_WriteFile(f, wbuf, 1024);
        }
        msleep(3);
    }
    if (P2) {
        for (uint32_t off = 0; off < INLINE_SZ; off += 1024u) {
            const volatile uint32_t *p = (const volatile uint32_t *)(uintptr_t)(P2 + off);
            for (int k = 0; k < 256; k++) wbuf[k] = p[k];
            FIO_WriteFile(f, wbuf, 1024);
        }
        msleep(3);
    }

    uint32_t n = 0;
    if (P) {
        /* Priority 1: curve pointer region +0x1000..+0x1700 */
        n = write_targets(f, P, 0, 0x1000u, 0x1700u, n);
        /* Priority 2: remaining inline region of P */
        n = write_targets(f, P, 0, 0x0000u, 0x1000u, n);
        n = write_targets(f, P, 0, 0x1700u, INLINE_SZ, n);
    }
    if (P2) {
        n = write_targets(f, P2, 0, 0x1000u, 0x1700u, n);
        n = write_targets(f, P2, 0, 0x0000u, 0x1000u, n);
        n = write_targets(f, P2, 0, 0x1700u, INLINE_SZ, n);
    }
    FIO_CloseFile(f);

    FILE *fs = FIO_CreateFileOrAppend("ML/LOGS/PDUMP.LOG");
    if (fs)
    {
        char b[160];
        int bl = snprintf(b, sizeof(b), "SNAP seq=%d cl=%d rec=%d sub=%x P=%x P2=%x N=%d\n",
                          seq, cl, rec, (int)sub, (int)P, (int)P2, (int)n);
        FIO_WriteFile(fs, b, (uint32_t)bl);
        FIO_CloseFile(fs);
    }
}

static void obs_worker(void *arg)
{
    (void)arg;
    msleep(2500);

    FILE *f0 = FIO_CreateFile("ML/LOGS/PDUMP.LOG");
    if (f0)
    {
        const char *m = "=== v8 develop struct P/P2 raw snapshot ===\n";
        FIO_WriteFile(f0, m, (uint32_t)strlen(m));
        FIO_CloseFile(f0);
    }

    int last_cl = read_cl();
    int last_rec = (__recording != 0) ? 1 : 0;
    int seq = 0;
    dump_snapshot(++seq, last_cl, last_rec);
    s_snaps = 1;

    while (run_worker)
    {
        int cl = read_cl();
        int rec = (__recording != 0) ? 1 : 0;
        if ((cl != last_cl || rec != last_rec) && seq < 24)
        {
            msleep(rec ? 900 : 650);
            cl = read_cl();
            rec = (__recording != 0) ? 1 : 0;
            last_cl = cl;
            last_rec = rec;
            dump_snapshot(++seq, cl, rec);
            s_snaps = seq;
            snprintf(st_msg, sizeof(st_msg), "PD%d CL%d R%d", seq, cl, rec);
        }
        else
        {
            snprintf(st_msg, sizeof(st_msg), "OK%d CL%d R%d", seq, cl, rec);
            msleep(120);
        }
    }
}

static MENU_UPDATE_FUNC(ct_update)
{
    MENU_SET_WARNING(MENU_WARN_INFO, "%s", st_msg);
}

static int ct_dummy = 0;
static struct menu_entry ct_menu[] = {
    {
        .name = "CLog2 curve test",
        .priv = &ct_dummy,
        .min = 0,
        .max = 0,
        .update = ct_update,
        .help = "Read-only P/P2 develop struct snapshot (v8).",
        .help2 = "Toggle CLog3 on/off; P and P2 parameter snapshots saved automatically.",
    },
};

static unsigned int ct_init(void)
{
    menu_add("Movie", ct_menu, COUNT(ct_menu));
    uint32_t tid = task_create_own_stack("clogtest", 0x1c, 0x10000, obs_worker, 0, &ct_stack_mem);
    if (!tid) return 1;
    return 0;
}

static unsigned int ct_deinit(void)
{
    run_worker = 0;
    msleep(300);
    return 0;
}

MODULE_INFO_START()
    MODULE_INIT(ct_init)
    MODULE_DEINIT(ct_deinit)
MODULE_INFO_END()

MODULE_CONFIGS_START()
MODULE_CONFIGS_END()
