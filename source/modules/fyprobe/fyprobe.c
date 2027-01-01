/* fyprobe v2 - read-only FaceYuv probe for R8 1.6 (base is 0x16B54, not a pointer) */
#include <module.h>
#include <dryos.h>
#include <fio-ml.h>
#include <stdio.h>
#include <string.h>

static int safe_ptr(uint32_t p) { return p >= 0x1000u && p < 0x80000000u; }

static void fyprobe_task(void *unused)
{
    (void)unused;
    msleep(8000);
    static char b[8192];
    int n = 0;
    n += snprintf(b + n, sizeof(b) - n, "FYPROBE v2 R8 1.6\n");
    uint32_t base = 0x16B54u;
    n += snprintf(b + n, sizeof(b) - n, "BASE 0x16B54 dump:\n");
    for (int o = 0; o < 0xE0; o += 4) {
        uint32_t v = *(volatile uint32_t *)(base + o);
        n += snprintf(b + n, sizeof(b) - n, "%03x:%08x%s", o, v, ((o & 0x1C) == 0x1C) ? "\n" : " ");
    }
    uint32_t ctx = *(volatile uint32_t *)(base + 0x0C);
    n += snprintf(b + n, sizeof(b) - n, "ctx=%08x\n", ctx);
    if (safe_ptr(ctx)) {
        n += snprintf(b + n, sizeof(b) - n, "CTX dump:\n");
        for (int o = 0; o < 0x80; o += 4) {
            uint32_t v = *(volatile uint32_t *)(ctx + o);
            n += snprintf(b + n, sizeof(b) - n, "%03x:%08x%s", o, v, ((o & 0x1C) == 0x1C) ? "\n" : " ");
        }
        n += snprintf(b + n, sizeof(b) - n, "CTX30 descriptors:\n");
        for (int k = 0; k < 4; k++) {
            uint32_t a = *(volatile uint32_t *)(ctx + 0x30 + 8 * k);
            uint32_t c = *(volatile uint32_t *)(ctx + 0x34 + 8 * k);
            n += snprintf(b + n, sizeof(b) - n, "ctx30[%d]=%08x %08x\n", k, a, c);
        }
        n += snprintf(b + n, sizeof(b) - n, "BASE+4C descriptors:\n");
        for (int k = 0; k < 4; k++) {
            uint32_t a = *(volatile uint32_t *)(base + 0x4C + 8 * k);
            uint32_t c = *(volatile uint32_t *)(base + 0x50 + 8 * k);
            n += snprintf(b + n, sizeof(b) - n, "base4c[%d]=%08x %08x\n", k, a, c);
        }
        n += snprintf(b + n, sizeof(b) - n, "RECORDS:\n");
        for (int k = 0; k < 4; k++) {
            uint32_t r = ctx + 0x50 + 0x118 * k;
            n += snprintf(b + n, sizeof(b) - n, "rec%d+00:", k);
            for (int o = 0; o < 0x30; o += 4)
                n += snprintf(b + n, sizeof(b) - n, " %08x", *(volatile uint32_t *)(r + o));
            n += snprintf(b + n, sizeof(b) - n, "\n");
        }
        n += snprintf(b + n, sizeof(b) - n, "CTX tail B000:\n");
        for (int o = 0; o < 0x300; o += 4) {
            uint32_t v = *(volatile uint32_t *)(ctx + 0xB000u + o);
            n += snprintf(b + n, sizeof(b) - n, "%03x:%08x%s", o, v, ((o & 0x1C) == 0x1C) ? "\n" : " ");
            if (n > (int)sizeof(b) - 200) break;
        }
    }
    FILE *f = FIO_CreateFile("ML/FYPROBE.LOG");
    if (f) { FIO_WriteFile(f, b, n); FIO_CloseFile(f); }
}

static unsigned int fyprobe_init(void)
{
    task_create("fyprobe_task", 0x1c, 0x4000, fyprobe_task, 0);
    return 0;
}
static unsigned int fyprobe_deinit(void) { return 0; }
MODULE_INFO_START()
    MODULE_INIT(fyprobe_init)
    MODULE_DEINIT(fyprobe_deinit)
MODULE_INFO_END()
