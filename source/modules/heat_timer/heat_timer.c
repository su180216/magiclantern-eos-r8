/** \file
 * Movie heat timer for Canon EOS R8 1.5.0.
 *
 * Ported from the R6 1.9.0 Magic Lantern fork:
 *   https://github.com/simoneluconi/magiclantern-eosr
 *   src/heat_timer.c  (commit 7ae1398976, 2026-11-26)
 *   platform/R6.190/consts.h  (HEAT_TABLE_*)
 *   docs/r6/OVERHEAT.md
 * R6 original: Copyright (C) 2026 the magiclantern-eosr contributors,
 * GPL v2 (see the Magic Lantern COPYING).  R8 adaptation is likewise GPL v2.
 *
 * Canon has two separate overheat mechanisms:
 *  - temperature sensors with warning / stop / shutdown thresholds;
 *  - a time-based "heat budget" that drains at a fixed rate per movie mode,
 *    taken from a table in ROM, which stops 4K recording after 30 / 40 min
 *    even when the camera is cool.
 *
 * This option only multiplies the seconds of every row of that table, so the
 * budget drains more slowly.  Canon's decision logic, stop flags, sensor
 * thresholds and temperature status are untouched: the camera still warns,
 * stops and shuts down on real temperatures.  "Canon" restores the original
 * table.
 *
 * R8 1.5.0 STATUS: the R8 table has not been located yet (no gang100.bin in
 * the workspace, no public R8 port).  Until HEAT_TABLE_ADDR in
 * heat_timer_r8.h is filled from the R8 ROM, this module is safe but inert:
 * the menu entry is shown with a "not calibrated" warning, selecting it
 * patches nothing, and the read-only Debug probe can locate candidates for
 * the next calibration step.  Do NOT put the R6 address or R6 seconds here.
 */

#include <module.h>
#include <dryos.h>
#include <menu.h>
#include <config.h>
#include <property.h>
#include <propvalues.h>
#include <patch.h>
#include <tasks.h>
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include <fio-ml.h>

#include "heat_timer_r8.h"

/* src/patch_mmu.h is not visible to module builds (CONFIG_MMU_REMAP is not
 * defined in MODULE builds), so declare the R8 runtime-page helper here, as
 * modules/ogate does.  R8 1.5.0 has CONFIG_MMU_REMAP + CONFIG_SGI_HANDLERS
 * and exports mmu_reserve_pages_for_patches() from patch_mmu.c. */
extern int mmu_reserve_pages_for_patches(const struct patch *patches,
                                         uint32_t count);

#define HEAT_TIMER_MAX_FACTOR 4

// One patch covers the seconds of all rows, from the standby seconds of
// the first row to the recording seconds of the last one.  The bytes in
// between (keys, flags, the rest of each row) are written back unchanged.
#define HEAT_PATCH_ADDR (HEAT_TABLE_ADDR + HEAT_TABLE_STANDBY)
#define HEAT_PATCH_END  (HEAT_TABLE_ADDR + (HEAT_TABLE_ROWS - 1) * HEAT_TABLE_ROW_SIZE \
                         + HEAT_TABLE_RECORDING + 4)
#define HEAT_PATCH_SIZE (HEAT_PATCH_END - HEAT_PATCH_ADDR)

#if (HEAT_TABLE_ADDR % 4) || (HEAT_TABLE_ROW_SIZE % 4) \
    || (HEAT_TABLE_STANDBY % 4) || (HEAT_TABLE_RECORDING % 4)
#error "The heat table seconds must be 32-bit aligned"
#endif
#if (HEAT_PATCH_ADDR >> 16) != ((HEAT_PATCH_END - 1) >> 16)
#error "patch_mmu can't patch across a 64 KiB page"
#endif

static const uint32_t heat_canon_seconds[HEAT_TABLE_ROWS][2] = HEAT_TABLE_SECONDS;

// 1 = Canon's table, 2 .. HEAT_TIMER_MAX_FACTOR = seconds multiplied by it
static CONFIG_INT("movie.heat_timer", heat_timer_factor, 1);

// factor patched in ROM right now, 1 = nothing patched
static int heat_timer_applied = 1;
static int heat_timer_error = 0;
static struct semaphore *heat_timer_sem = NULL;

// patched copy of the table; apply_patches() keeps its own copy
static uint32_t heat_patch_buf[HEAT_PATCH_SIZE / 4];

/* A heat table can only be used once its R8 address is known.  With the
 * placeholder 0 in heat_timer_r8.h the module builds, shows the menu entry
 * and the probe, but never reads or writes ROM. */
static int heat_timer_available(void)
{
    return HEAT_TABLE_ADDR != 0;
}

// Canon's model uses the recording seconds while PROP_SHOOTING_TYPE is 4
// (0xE04E8440 on R6).  On R8, propvalues.c derives __recording from the same
// property (PROP_SHOOTING_TYPE 0x80040004, value 4 == MOVIE), and RECORDING
// is (__recording || __recording_custom); check both anyway, as on R6.
static int heat_timer_recording(void)
{
    return RECORDING || shooting_type == 4;
}

static uint32_t heat_rom_word(uint32_t addr)
{
    return *(volatile uint32_t *)addr;
}

// 1 if every row still holds Canon's seconds (from heat_timer_r8.h)
static int heat_table_is_canon(void)
{
    for (int i = 0; i < HEAT_TABLE_ROWS; i++)
    {
        uint32_t row = HEAT_TABLE_ADDR + i * HEAT_TABLE_ROW_SIZE;
        if (heat_rom_word(row + HEAT_TABLE_STANDBY) != heat_canon_seconds[i][0]
            || heat_rom_word(row + HEAT_TABLE_RECORDING) != heat_canon_seconds[i][1])
        {
            return 0;
        }
    }
    return 1;
}

// Never below Canon's value, never above HEAT_TABLE_SECONDS_MAX
// (see heat_timer_r8.h for the arithmetic it protects).
static uint32_t heat_scale(uint32_t seconds, int factor)
{
    if (seconds >= HEAT_TABLE_SECONDS_MAX)
        return seconds;
    if (seconds * factor > HEAT_TABLE_SECONDS_MAX)
        return HEAT_TABLE_SECONDS_MAX;
    return seconds * factor;
}

// Patch the table for this factor (1 = Canon's table).
// Returns 0, or E_PATCH_* / E_UNPATCH_* flags.
static int heat_timer_set(int factor)
{
    int err = 0;
    take_semaphore(heat_timer_sem, 0);

    if (!heat_timer_available())
    {
        err = E_PATCH_BAD_ADDR;
        goto end;
    }

    if (factor == heat_timer_applied)
        goto end;

    if (heat_timer_applied != 1)
    {
        err = unpatch_memory(HEAT_PATCH_ADDR);
        if (err)
            goto end;
        heat_timer_applied = 1;
    }

    if (factor == 1)
        goto end;

    if (!heat_table_is_canon())
    {
        err = E_PATCH_OLD_VALUE_MISMATCH;
        goto end;
    }

    memcpy(heat_patch_buf, (void *)HEAT_PATCH_ADDR, HEAT_PATCH_SIZE);
    for (int i = 0; i < HEAT_TABLE_ROWS; i++)
    {
        uint32_t row = i * HEAT_TABLE_ROW_SIZE;
        uint32_t *standby = &heat_patch_buf[row / 4];
        uint32_t *recording = &heat_patch_buf[(row + HEAT_TABLE_RECORDING - HEAT_TABLE_STANDBY) / 4];
        *standby = heat_scale(*standby, factor);
        *recording = heat_scale(*recording, factor);
    }

    struct patch patch =
    {
        .addr = (uint8_t *)HEAT_PATCH_ADDR,
        // the current content, just checked against Canon's values;
        // apply_patches() saves a copy of it for unpatch_memory()
        .old_values = (uint8_t *)HEAT_PATCH_ADDR,
        .new_values = (uint8_t *)heat_patch_buf,
        .size = HEAT_PATCH_SIZE,
        .description = "Heat timer: seconds of Canon's movie heat table",
        .is_instruction = 0,
    };

    // The runtime page pool is shared with modules that may have used its
    // free pages first: reserve what this patch needs, then retry once if
    // another task took the pages between reserve and apply (R8 has
    // CONFIG_MMU_RUNTIME_PAGES_MAX 32 and CONFIG_MMU_RUNTIME_L2_TABLES 24).
    for (int attempt = 0; attempt < 2; attempt++)
    {
        int r = mmu_reserve_pages_for_patches(&patch, 1);
        if (r)
            printf("Heat timer: page reserve %d\n", r);
        err = apply_patches(&patch, 1);
        if (!(err & E_PATCH_BAD_MMU_PAGE))
            break;
    }
    if (!err)
        heat_timer_applied = factor;

end:
    heat_timer_error = err;
    give_semaphore(heat_timer_sem);
    return err;
}

// On error the setting follows what is really patched (normally Canon's table).
static void heat_timer_change(int factor)
{
    if (!heat_timer_available())
    {
        heat_timer_factor = 1;
        NotifyBox(5000, "Heat timer: R8 heat table is not calibrated.\nNothing was patched.");
        return;
    }

    int err = heat_timer_set(factor);
    if (err)
    {
        heat_timer_factor = heat_timer_applied;
        if (heat_timer_applied == 1)
            NotifyBox(5000, "Heat timer: patch error 0x%x,\nCanon's timer is used.", err);
        else
            NotifyBox(5000, "Heat timer: error 0x%x,\nstill %dx.", err, heat_timer_applied);
    }
}

static MENU_SELECT_FUNC(heat_timer_select)
{
    if (!heat_timer_available())
    {
        NotifyBox(5000, "Heat timer: R8 heat table is not calibrated.\nNothing was patched.\nUse Debug > Heat timer probe.");
        return;
    }

    if (heat_timer_recording())
        return;

    int factor = heat_timer_applied + delta;
    if (factor > HEAT_TIMER_MAX_FACTOR)
        factor = 1;
    if (factor < 1)
        factor = HEAT_TIMER_MAX_FACTOR;

    heat_timer_factor = factor;
    heat_timer_change(factor);
}

static MENU_UPDATE_FUNC(heat_timer_update)
{
    if (!heat_timer_available())
    {
        MENU_SET_VALUE("R8 table needed");
        MENU_SET_ENABLED(0);
        MENU_SET_WARNING(MENU_WARN_ADVICE,
            "R8 1.5.0 heat table not located yet: nothing is patched. See docs/R8_HEAT_TIMER_PORT.md.");
        return;
    }

    if (heat_timer_applied == 1)
        MENU_SET_VALUE("Canon");
    else
        MENU_SET_VALUE("%dx", heat_timer_applied);

    MENU_SET_ENABLED(heat_timer_applied != 1);

    if (heat_timer_recording())
        MENU_SET_WARNING(MENU_WARN_NOT_WORKING, "Can't change the heat timer while recording.");
    else if (heat_timer_error)
        MENU_SET_WARNING(MENU_WARN_NOT_WORKING, "Patch error 0x%x, see Debug > Memory patches.", heat_timer_error);
}

static struct menu_entry heat_timer_menu[] =
{
    {
        .name       = "Heat timer",
        .priv       = &heat_timer_factor,
        .min        = 1,
        .max        = HEAT_TIMER_MAX_FACTOR,
        // indexed from .min; also used by the pick box
        .choices    = CHOICES("Canon", "2x", "3x", "4x"),
        .select     = heat_timer_select,
        .update     = heat_timer_update,
        .help       = "Slow down Canon's time-based movie overheat timer.",
        .help2      = "Temp sensors still warn, stop and shut down the camera.",
    },
};

/* =========================================================================
 * Read-only R8 heat-table probe
 * =========================================================================
 *
 * The R8 table is not known yet.  This probe scans ROM0 for runs of
 * HEAT_TABLE_ROWS rows whose standby and recording seconds look like a
 * Canon heat table, and writes every candidate (address, keys and flags
 * included) to ML/LOGS/HEAT_PROBE.LOG.  It never patches anything.
 *
 * Layouts: the R6 table is 24 rows x 0x2C, seconds at +0x08 and +0x10.  The
 * R8 is the same DIGIC X family, so that is tried first; a few nearby
 * strides are tried too in case the row grew.  This is a heuristic; any
 * candidate must be confirmed against the ROM disassembly before it is
 * used (see docs/R8_HEAT_TIMER_PORT.md).
 */

#ifndef HEAT_TIMER_ENABLE_PROBE
#define HEAT_TIMER_ENABLE_PROBE 1
#endif

#if HEAT_TIMER_ENABLE_PROBE

#define HEAT_PROBE_ROM_BASE      0xE0000000u
#define HEAT_PROBE_ROM_SIZE      (64u * 1024u * 1024u)   // gang100.bin = 64 MB
#define HEAT_PROBE_MAX_CANDIDATES 16

struct heat_probe_layout
{
    uint32_t stride;
    uint32_t standby;
    uint32_t recording;
    const char *name;
};

static const struct heat_probe_layout heat_probe_layouts[] =
{
    { 0x2C, 0x08, 0x10, "R6-style: stride 0x2C, standby +0x08, recording +0x10" },
    { 0x30, 0x08, 0x10, "stride 0x30, standby +0x08, recording +0x10" },
    { 0x28, 0x08, 0x10, "stride 0x28, standby +0x08, recording +0x10" },
    { 0x24, 0x08, 0x10, "stride 0x24, standby +0x08, recording +0x10" },
    { 0x20, 0x08, 0x10, "stride 0x20, standby +0x08, recording +0x10" },
};

static volatile int heat_probe_running = 0;

static void heat_probe_log(FILE *f, const char *fmt, ...)
{
    if (!f)
        return;
    char buf[320];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > 0)
        FIO_WriteFile(f, buf, (uint32_t)((n < (int)sizeof(buf)) ? n : (int)sizeof(buf) - 1));
}

static int heat_probe_sec_ok(uint32_t s)
{
    // R6 seconds are 1798..33000; its model caps at 0x7FFF.  Keep a generous
    // floor and require the high 16 bits to be zero (a strong random filter).
    return s >= 60 && s <= 0xFFFF;
}

static void heat_probe_scan_layout(FILE *f, const struct heat_probe_layout *L,
                                   int *total)
{
    uint32_t span = (HEAT_TABLE_ROWS - 1) * L->stride + L->recording + 4;
    uint32_t last = HEAT_PROBE_ROM_BASE + HEAT_PROBE_ROM_SIZE - span;

    for (uint32_t a = HEAT_PROBE_ROM_BASE; a <= last; a += 4)
    {
        uint32_t s0 = *(volatile uint32_t *)(a + L->standby);
        uint32_t r0 = *(volatile uint32_t *)(a + L->recording);
        if (!heat_probe_sec_ok(s0) || !heat_probe_sec_ok(r0))
            continue;

        int ok = 1;
        for (int i = 1; i < HEAT_TABLE_ROWS; i++)
        {
            uint32_t row = a + i * L->stride;
            uint32_t s = *(volatile uint32_t *)(row + L->standby);
            uint32_t r = *(volatile uint32_t *)(row + L->recording);
            if (!heat_probe_sec_ok(s) || !heat_probe_sec_ok(r))
            {
                ok = 0;
                break;
            }
        }
        if (!ok)
            continue;

        heat_probe_log(f, "\n[%s] candidate @ 0x%08x\n", L->name, a);
        for (int i = 0; i < HEAT_TABLE_ROWS; i++)
        {
            uint32_t row = a + i * L->stride;
            const volatile uint8_t *p = (const volatile uint8_t *)row;
            heat_probe_log(f,
                "  %02d key=%02x %02x %02x %02x %02x  stdby=%u rec=%u"
                "  sflags=%02x %02x %02x %02x  rflags=%02x %02x %02x %02x\n",
                i,
                p[0], p[1], p[2], p[3], p[4],
                *(volatile uint32_t *)(row + L->standby),
                *(volatile uint32_t *)(row + L->recording),
                p[L->standby + 4], p[L->standby + 5], p[L->standby + 6], p[L->standby + 7],
                p[L->recording + 4], p[L->recording + 5], p[L->recording + 6], p[L->recording + 7]);
        }

        (*total)++;
        if (*total >= HEAT_PROBE_MAX_CANDIDATES)
            return;

        // Skip the rest of this run (inner starts would only report shifted
        // subsets of the same rows).
        a += (HEAT_TABLE_ROWS - 1) * L->stride;
    }
}

static void heat_probe_task(void *unused)
{
    FILE *f = FIO_CreateFile("ML/LOGS/HEAT_PROBE.LOG");
    int total = 0;

    heat_probe_log(f,
        "R8 1.5.0 heat table probe (READ-ONLY; nothing patched)\n"
        "ROM 0x%08x..0x%08x, %u rows, layouts=%u, max candidates=%u\n"
        "Rows come from heat_timer_r8.h: HEAT_TABLE_ROWS=%u\n",
        HEAT_PROBE_ROM_BASE, HEAT_PROBE_ROM_BASE + HEAT_PROBE_ROM_SIZE,
        (unsigned)(HEAT_PROBE_ROM_SIZE >> 20),
        (unsigned)COUNT(heat_probe_layouts),
        (unsigned)HEAT_PROBE_MAX_CANDIDATES,
        (unsigned)HEAT_TABLE_ROWS);

    for (uint32_t i = 0; i < COUNT(heat_probe_layouts); i++)
    {
        heat_probe_log(f, "\n=== %s ===\n", heat_probe_layouts[i].name);
        heat_probe_scan_layout(f, &heat_probe_layouts[i], &total);
        if (total >= HEAT_PROBE_MAX_CANDIDATES)
            break;
    }

    heat_probe_log(f, "\nDONE candidates=%d\n", total);
    if (f)
        FIO_CloseFile(f);

    heat_probe_running = 0;
    if (f)
        NotifyBox(6000, "Heat timer probe: %d candidate(s).\nSee ML/LOGS/HEAT_PROBE.LOG", total);
    else
        NotifyBox(6000, "Heat timer probe: %d candidate(s),\nbut the log file could not be opened.", total);
}

static MENU_SELECT_FUNC(heat_probe_select)
{
    if (heat_probe_running)
    {
        NotifyBox(2500, "Heat timer probe already running.");
        return;
    }
    heat_probe_running = 1;
    uint32_t t = task_create("heat_timer_probe", 0x1e, 0x2000, heat_probe_task, NULL);
    if (!t)
    {
        heat_probe_running = 0;
        NotifyBox(3000, "Heat timer probe: task_create failed.");
    }
}

static struct menu_entry heat_probe_menu[] =
{
    {
        .name   = "Heat timer: probe R8 ROM",
        .select = heat_probe_select,
        .help   = "Read-only scan for Canon's 24-row heat table; writes ML/LOGS/HEAT_PROBE.LOG.",
        .help2  = "Nothing is patched. Use the candidate address + seconds to calibrate heat_timer_r8.h.",
    },
};

#endif // HEAT_TIMER_ENABLE_PROBE

static unsigned int heat_timer_init(void)
{
    heat_timer_sem = create_named_semaphore("heat_timer", SEM_CREATE_UNLOCKED);
    menu_add("Movie", heat_timer_menu, COUNT(heat_timer_menu));
#if HEAT_TIMER_ENABLE_PROBE
    menu_add("Debug", heat_probe_menu, COUNT(heat_probe_menu));
#endif

    // R6 applies the saved setting once ML has started, after ml_started.
    // Module init runs in module_load_task, which already sleeps 2 s after ML
    // start (init.c sets ml_started before the module task's sleep ends), so
    // the same "saved setting" path can run here directly, in task context.
    // Avoid task_create() in MODULE_INIT: R8's kernel stack pool is tiny and
    // modules have hit INT-10h races from early module work.
    if (heat_timer_available())
    {
        int factor = heat_timer_factor;
        if (factor < 1 || factor > HEAT_TIMER_MAX_FACTOR)
            factor = 1;
        heat_timer_factor = factor;
        if (factor != 1 && !heat_timer_recording())
            heat_timer_change(factor);
    }

    return 0;
}

static unsigned int heat_timer_deinit(void)
{
    // Restore Canon's table if this module is disabled/unloaded while a
    // factor is applied.  If unpatched already this is a no-op.
    if (heat_timer_available() && heat_timer_applied != 1 && heat_timer_sem)
    {
        take_semaphore(heat_timer_sem, 0);
        int err = unpatch_memory(HEAT_PATCH_ADDR);
        if (!err)
            heat_timer_applied = 1;
        heat_timer_error = err;
        give_semaphore(heat_timer_sem);
    }
    return 0;
}

MODULE_INFO_START()
    MODULE_INIT(heat_timer_init)
    MODULE_DEINIT(heat_timer_deinit)
MODULE_INFO_END()

MODULE_CONFIGS_START()
    MODULE_CONFIG(heat_timer_factor)
MODULE_CONFIGS_END()
