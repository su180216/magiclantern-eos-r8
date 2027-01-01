/** gyroprb: gyro and accelerometer log for Gyroflow, EOS R8 1.5.0.
 *
 * Zero-ROM-patch design (this revision):
 *
 *  - The IMU sampler is an HPTimer ISR that reads the shared-memory block
 *    0xD9005000 every `gyro_probe.sync_us` (default 1000 us = 1 kHz).  It
 *    never patches ROM and does not reserve any MMU backup page.
 *  - Auto mode (default ON) arms the ring buffers in Movie LiveView, records
 *    the REC-start instant (PROP_MVR_REC_START 0 -> nonzero) as t=0, and
 *    writes a standard Gyroflow GCSV after REC stops.  Any container/codec,
 *    resolution or frame rate works: H.264, HEVC, 1080p, 4K, Open Gate,
 *    24/25/30/50/60 fps, MLV/RAW sidecars.
 *  - Buffers are allocated on arm and freed right after the GCSV is written;
 *    idle residency is ~0.  Large temporary blocks go through tmp_malloc
 *    (ML temporary / shoot_malloc preferred pool), not the tiny ML heap.
 *  - The old EIS/MP4TC ROM patch installers are kept in gyro_hooks.c but are
 *    NOT called from init unless the advanced "ROM timing hooks" option is
 *    explicitly enabled (off by default).
 *
 * Alignment: t=0 is the REC-start instant read on the same seqlock-protected
 * IMU clock as the samples.  Frame-accurate readout alignment is not
 * available without the ROM hooks, so in Gyroflow leave "Video offset" at 0
 * and fine-tune manually if needed.
 */

#include <module.h>
#include <dryos.h>
#include <menu.h>
#include <config.h>
#include <stdio.h>
#include <string.h>
#include <timer.h>
#include <stdarg.h>
#include <fio-ml.h>
#include <propvalues.h>
#include <property.h>
#include <tasks.h>
#include <patch.h>
#include <fileprefix.h>
#include "gyro_sync_math.h"

/* Data memory barrier for ARMv5 module builds (no dmb mnemonic). */
#define GP_DMB() __asm__ __volatile__ ("mcr p15, 0, %0, c7, c10, 5" :: "r" (0) : "memory")

/* R8: CBR_VSYNC only ticks if ml_lv_tick_start() was called (raw_lv_enable or us). */
extern void ml_lv_tick_start(void);
extern int mmu_reserve_pages_for_patches(const struct patch *patches, uint32_t count);

#include "../r8_common/r8_mem.h"
#include "../r8_common/r8_strbuf.h"
#include "../r8_common/r8_fio.h"

#define PROBE_LOG       "ML/LOGS/GYRO_PROBE.LOG"

CONFIG_INT("gyro_probe.sync_us", gp_sync_us, 1000); /* HPTimer IMU sample period (us) */
CONFIG_INT("gyro_probe.sync_sensor", gp_sync_sensor, 0); /* 1 = SensorDriverState spy (RAM pointer swap, no ROM patch) */
CONFIG_INT("gyro_probe.sync_eis", gp_sync_eis, 0);       /* 1 = allocate EIS timer/caller rings (only used with ROM hooks) */
static CONFIG_INT("gyro_probe.auto_rec", gp_auto_rec, 1);  /* 1 = arm in Movie LV, auto-save .GCSV after REC */
static CONFIG_INT("gyro_probe.save_sync", gp_save_sync, 0);/* 0 = write .SYNC only on request; 1 = always */
static CONFIG_INT("gyro_probe.rom_hooks", gp_rom_hooks, 0); /* 1 = install dormant EIS/MP4TC ROM patches (advanced, restart) */
static CONFIG_INT("gyro_probe.exposure_us", gp_exposure_us, 0); /* 0 = MP4 EXIF; >0 = explicit exposure for tests */
static CONFIG_INT("gyro_probe.anchor_shift", gp_anchor_shift, -1); /* kept for old .cfg compatibility; unused in generic path */
static CONFIG_INT("gyro_probe.bias_x", gyro_bias_x, 0);
static CONFIG_INT("gyro_probe.bias_y", gyro_bias_y, 0);
static CONFIG_INT("gyro_probe.bias_z", gyro_bias_z, 0);

static int logf_append(const char *path, const char *text)
{
    FILE *f = FIO_CreateFileOrAppend(path);
    if (!f) return -1;
    FIO_WriteFile(f, text, strlen(text));
    FIO_CloseFile(f);
    return 0;
}

static void gp_logf(const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf) - 1, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n >= (int)sizeof(buf) - 1) n = (int)sizeof(buf) - 1;
    buf[n] = '\0';
    logf_append(PROBE_LOG, buf);
}


#include "gyro_hooks.h"
#include "mp4_meta.h"

struct sync_rec {
    uint32_t t_us;
    uint8_t  ok33, ok05, ok02;
    int32_t  v33, v05, v02, st;
};

/* Clip pairing state (all SD writes happen after REC stops). */
static char gcs_mp4_before[32];
static char gcs_clip_base[32];
static char gcs_clip_ext[8];
static int gyro_accel_pose_n;
static struct sync_rec *sync_rec;
static volatile uint32_t sync_rec_n;
static volatile int sync_stop, sync_done, sync_manual, cal_busy;
static void *sync_task_id;

/* Anchor state for the current arm session. */
static volatile int gp_anchor_valid;

static void gyro_dcim_dir(char *out, size_t cap, int with_drive)
{
    struct card_info *card = get_shooting_card();
    const char *suffix = get_dcim_dir_suffix();
    /* Guard suffix[0]: get_dcim_dir_suffix() returns static "" before prop fires. */
    if (card && card->drive_letter[0] && card->folder_number > 0 && suffix && suffix[0])
    {
        if (with_drive)
            snprintf(out, cap, "%s:/DCIM/%03d%s", card->drive_letter, card->folder_number, suffix);
        else
            snprintf(out, cap, "DCIM/%03d%s", card->folder_number, suffix);
    }
    else
    {
        char full[64];
        r8_dcim_latest_dir(full, (int)sizeof(full));
        if (with_drive)
            snprintf(out, cap, "%s", full);
        else if (full[1] == ':' && full[2] == '/')
            snprintf(out, cap, "%s", full + 3);
        else
            snprintf(out, cap, "%s", full);
    }
}

/* Video container extensions we pair a GCSV sidecar with. */
static const char *const G_PAIR_EXTS[] = {
    ".MP4", ".MLV", ".MOV", ".RAW", ".M2TS", ".MPG", 0
};

static int gcs_find_latest_clip(char *out, size_t cap, char *ext_out, size_t ext_cap)
{
    char dir[64];
    gyro_dcim_dir(dir, sizeof(dir), 1);
    char best[64];
    uint32_t best_ts = 0;
    int found = 0;
    for (const char *const *e = G_PAIR_EXTS; *e; e++)
    {
        char name[64];
        uint32_t ts = 0;
        if (!r8_find_latest_dcim_file(dir, *e, NULL, name, sizeof(name), &ts)) continue;
        if (strcmp(name, gcs_mp4_before) == 0) continue;
        if (!found || ts > best_ts)
        {
            found = 1;
            best_ts = ts;
            snprintf(best, sizeof(best), "%s", name);
            if (ext_out && ext_cap > 4) snprintf(ext_out, ext_cap, "%s", *e);
        }
    }
    if (!found) return 0;
    snprintf(out, cap, "%s", best);
    return 1;
}

/* REC state: 0 = idle, 1 = starting, 2 = recording, -1 = unreadable. */
static int gp_rec_state(int *v33_out)
{
    int v = 0;
    if (prop_read_int(PROP_MVR_REC_START, &v))
    {
        if (v33_out) *v33_out = v;
        return v != 0 ? (v >= 2 ? 2 : 1) : 0;
    }
    int v02 = 0;
    if (prop_read_int(PROP_MVR_REC, &v02))
    {
        if (v33_out) *v33_out = v02;
        return v02 != 0 ? 2 : 0;
    }
    if (v33_out) *v33_out = 0;
    return -1;
}

/* ==================== buffer allocation / release ==================== */

extern void *__priv_malloc(size_t size);
extern void  __priv_free(void *ptr);
extern int   GetFreeMemForMalloc(void);

static void sync_free_all(void)
{
    /* gp_sync_imu / sync_rec / gp_sync_vsync come from __priv_malloc (_malloc pool),
     * never from _AllocateMemory (OG MMU backing) or shoot_malloc (Canon video). */
    if (gp_sync_imu)      { __priv_free((void *)gp_sync_imu);      gp_sync_imu = NULL; }
    if (sync_rec)         { __priv_free((void *)sync_rec);         sync_rec = NULL; }
    if (gp_sync_vsync)    { __priv_free((void *)gp_sync_vsync);    gp_sync_vsync = NULL; }
    if (gp_sync_sens)     { free((void *)gp_sync_sens);     gp_sync_sens = NULL; }
    if (gp_sync_eis_buf)  { free((void *)gp_sync_eis_buf);  gp_sync_eis_buf = NULL; }
    if (gp_sync_caller)  { free((void *)gp_sync_caller);   gp_sync_caller = NULL; }
    if (gp_sync_mp4tc)     { free((void *)gp_sync_mp4tc);    gp_sync_mp4tc = NULL; }
    if (gp_sync_mvrtc)    { free((void *)gp_sync_mvrtc);    gp_sync_mvrtc = NULL; }
}

static int sync_alloc(void)
{
    /* Big temporary blocks: MEM_TEMPORARY -> shoot_malloc preferred pool,
     * freed as soon as the clip is saved.  Never held in the ML small heap. */
    /* Keep >=1.5 MiB free in the ML _malloc pool too; all three core buffers come
     * from _malloc only so OG's AllocateMemory and Canon's shoot pool see 0 bytes used. */
    if (GetFreeMemForMalloc() < (int)(SYNC_IMU_MAX * sizeof(struct sync_imu) + 1536u * 1024u))
        return 0;
    if (!gp_sync_imu)     gp_sync_imu = __priv_malloc(SYNC_IMU_MAX * sizeof(struct sync_imu));
    if (!sync_rec)         sync_rec = __priv_malloc(SYNC_REC_MAX * sizeof(struct sync_rec));
    if (!gp_sync_vsync)    gp_sync_vsync = __priv_malloc(SYNC_VSYNC_MAX * sizeof(uint32_t));
    if (gp_sync_sensor && !gp_sync_sens)
        gp_sync_sens = tmp_malloc(SYNC_SENS_MAX * sizeof(struct sync_sens));
    if (gp_sync_eis && !gp_sync_eis_buf)
        gp_sync_eis_buf = tmp_malloc(SYNC_EIS_MAX * sizeof(struct sync_eis));
    if (gp_sync_eis && !gp_sync_caller)
        gp_sync_caller = tmp_malloc(SYNC_CALLER_MAX * sizeof(struct sync_caller));
    if (gp_rom_hooks && !gp_sync_mp4tc)
        gp_sync_mp4tc = tmp_malloc(SYNC_MP4TC_MAX * sizeof(struct sync_mp4tc));
    if (gp_rom_hooks && !gp_sync_mvrtc)
        gp_sync_mvrtc = tmp_malloc(SYNC_MVRTC_MAX * sizeof(struct sync_mvrtc));
    return gp_sync_imu && sync_rec && gp_sync_vsync &&
           (!gp_sync_sensor || gp_sync_sens) &&
           (!gp_sync_eis || (gp_sync_eis_buf && gp_sync_caller)) &&
           (!gp_rom_hooks || (gp_sync_mp4tc && gp_sync_mvrtc));
}

/* Arm RAM ring buffers and HPTimer sampler. ZERO FIO, ZERO ROM patch. */
static int gyro_arm(int is_auto)
{
    if (gp_sync_active) return 0;
    if (!sync_alloc())
    {
        if (!is_auto) NotifyBox(3000, "gyroprb: sync alloc failed");
        sync_free_all();
        return 0;
    }

    gp_sync_imu_n = gp_sync_vsync_n = sync_rec_n = gp_sync_imu_wrapped = gp_sync_overruns = 0;
    gp_sync_imu_head = 0;
    gp_sync_imu_lost = 0;
    gp_sync_sens_head = gp_sync_sens_total = 0;
    gp_sync_eis_head = gp_sync_eis_total = 0;
    gp_sync_eis_lost = 0;
    gp_sync_caller_head = gp_sync_caller_total = 0;
    gp_sync_mp4tc_n = 0;
    gp_sync_mp4tc_lost = 0;
    gp_sync_mvrtc_n = 0;
    gp_sync_have_prev = 0;
    gp_anchor_valid = 0;
    gp_anchor_us = 0;
    sync_stop = 0;
    sync_done = 0;
    gp_sync_t0 = get_us_clock();
    gp_sync_imu_last_timer = GET_DIGIC_TIMER();
    gp_sync_imu_us_acc = 0;
    gp_sync_clock_seq = 0;
    gp_sync_imu_t0 = (uint32_t)(get_us_clock() - gp_sync_t0);
    GP_DMB();
    gp_sync_active = 1;

    int spi = gp_sensor_install();     /* RAM state-object spy only if enabled */
    if (!spi && !is_auto)
        ml_lv_tick_start();             /* fallback: R8 software CBR_VSYNC tick */
    int tid = SetHPTimerAfterNow(gp_sync_period_us(), gp_sync_imu_cbr, gp_sync_imu_overrun, 0);
    if (tid & 1)
    {
        gp_sync_active = 0;
        gp_sensor_restore();
        sync_free_all();
        if (!is_auto) NotifyBox(3000, "gyroprb: HPTimer failed");
        return 0;
    }
    return 1;
}

/* Stop sampling and restore SensorDriverState pointer. ZERO FIO. */
static void gyro_disarm(void)
{
    if (!gp_sync_active) return;
    gp_sync_active = 0;
    GP_DMB();
    gp_sensor_restore();
    msleep(10);                     /* let any in-flight HPTimer tick finish */
}

/* REC-state polling task: records REC rows and captures the t=0 anchor.
 * Runs in task context; prop reads are allowed here. */
static void rec_task(void *arg)
{
    (void)arg;
    while (!sync_stop)
    {
        int v33 = 0;
        int st = gp_rec_state(&v33);
        uint32_t t = (uint32_t)(get_us_clock() - gp_sync_t0);
        if (gp_sync_active && sync_rec_n < SYNC_REC_MAX)
        {
            struct sync_rec r;
            r.t_us = t;
            r.ok33 = (uint8_t)(st >= 0);
            r.ok05 = 0; r.ok02 = 0;
            r.v33 = v33; r.v05 = 0; r.v02 = 0; r.st = st;
            sync_rec[sync_rec_n++] = r;
        }
        if (gp_sync_active && st > 0 && !gp_anchor_valid)
        {
            gp_anchor_us = gp_sync_now_us(GET_DIGIC_TIMER());
            gp_anchor_valid = 1;
        }
        msleep(40);
    }
    sync_done = 1;
}

/* ==================== GCSV writer (generic, any format/fps) ==================== */

static uint32_t gcs_write_generic(const char *base, const char *ext,
                                  const struct gp_mp4_info *mi, char *buf)
{
    if (!base[0] || !gp_sync_imu || !buf) return 0;
    uint32_t valid = gp_sync_imu_wrapped ? SYNC_IMU_MAX : gp_sync_imu_n;
    if (!valid) return 0;

    char dir[48], dst[96];
    gyro_dcim_dir(dir, sizeof(dir), 0);
    if (gcs_clip_base[0] && gcs_clip_ext[0])
        snprintf(dst, sizeof(dst), "%s/%s.GCSV", dir, base);
    else
        snprintf(dst, sizeof(dst), "ML/LOGS/%s.GCSV", base);

    static const char tmp[] = "ML/LOGS/GYRO_SYN.TMP";
    FILE *f = FIO_CreateFile(tmp);
    if (!f) return 0;

    /* Standard Gyroflow GCSV header.  Gyroflow ignores unknown extra keys. */
    char line[512];
    const char *fname = gcs_clip_ext[0] ? base : "UNKNOWN";
    int hlen = snprintf(line, sizeof(line),
             "GYROFLOW IMU LOG\n"
             "version,1.3\n"
             "id,canon_eos_r8_gyro_probe\n"
             "orientation,yxz\n"
             "vendor,Canon\n"
             "videofilename,%s%s\n"
             "frame_readout_time,0.000000\n"
             "frame_readout_direction,0\n"
             "tscale,0.000001\n"
             "gscale,0.000174532925\n"
             "ascale,0.00006103515625\n"
             "exposure_us,%d\n"
             "fps,%d\n"
             "size,%dx%d\n"
             "codec,%08X\n"
             "t,gx,gy,gz,ax,ay,az\n",
             fname, gcs_clip_ext,
             (int)(mi->exif_exposure_us ? mi->exif_exposure_us : (uint32_t)gp_exposure_us),
             (int)mi->fps, (int)mi->width, (int)mi->height,
             (unsigned)mi->codec);
    if (hlen <= 0 || hlen >= (int)sizeof(line)) { FIO_CloseFile(f); return 0; }
    int ok = FIO_WriteFile(f, line, hlen) == hlen;

    size_t used = 0;
    uint32_t written = 0;
    uint32_t anchor = gp_anchor_valid ? gp_anchor_us : 0u;
    uint32_t idx = gp_sync_imu_wrapped ? gp_sync_imu_head : 0u;
    for (uint32_t k = 0; ok && k < valid; k++)
    {
        const struct sync_imu *p = &gp_sync_imu[idx];
        int32_t t = (int32_t)(p->t_us - anchor);
        if (t >= 0)
        {
            int n = snprintf(line, sizeof(line), "%d,%d,%d,%d,%d,%d,%d\n",
                             (int)t,
                             p->gp - gyro_bias_x, p->gy - gyro_bias_y, p->gr - gyro_bias_z,
                             p->ax, p->ay, p->az);
            if (n > 0 && n < (int)sizeof(line))
            {
                if (used + (size_t)n > 65536u)
                {
                    ok = FIO_WriteFile(f, buf, used) == (int)used;
                    used = 0;
                }
                memcpy(buf + used, line, (size_t)n);
                used += (size_t)n;
                written++;
            }
        }
        if (++idx >= SYNC_IMU_MAX) idx = 0u;
    }
    if (ok && used) ok = FIO_WriteFile(f, buf, used) == (int)used;
    FIO_CloseFile(f);
    if (ok && written)
    {
        FIO_RemoveFile(dst);
        ok = FIO_RenameFile(tmp, dst) == 0;
    }
    if (!ok || !written)
    {
        FIO_RemoveFile(tmp);
        return 0;
    }
    gp_logf("GCSV saved: %s (samples=%d anchor=%d fps=%d exposure=%d)\n",
            dst, (int)written, (int)anchor, (int)mi->fps,
            (int)(mi->exif_exposure_us ? mi->exif_exposure_us : (uint32_t)gp_exposure_us));
    return written;
}

/* Wait for Canon to finalize the new clip (MP4/MLV/...), up to ~2 s. */
static void gcs_wait_new_clip(void)
{
    gcs_clip_base[0] = 0;
    gcs_clip_ext[0] = 0;
    char name[32] = "";
    char ext[8] = "";
    int found = 0;
    for (int i = 0; i < 10; i++)
    {
        if (gcs_find_latest_clip(name, sizeof(name), ext, sizeof(ext)) &&
            strcmp(name, gcs_mp4_before) != 0)
        {
            found = 1;
            break;
        }
        msleep(200);
    }
    if (!found)
    {
        gp_logf("GCSV: no new video clip after REC stop\n");
        return;
    }
    size_t len = strlen(name);
    size_t blen = len;
    char *dot = strrchr(name, '.');
    if (dot) blen = (size_t)(dot - name);
    if (blen >= sizeof(gcs_clip_base)) blen = sizeof(gcs_clip_base) - 1;
    memcpy(gcs_clip_base, name, blen);
    gcs_clip_base[blen] = 0;
    snprintf(gcs_clip_ext, sizeof(gcs_clip_ext), "%s", ext);
}

/* Wait for REC to finish, probe the clip metadata, write GCSV, release buffers.
 * Runs strictly AFTER REC stops; no FIO while buffers are live during REC. */
static void gyro_save_clip(int is_auto)
{
    (void)is_auto;
    gcs_wait_new_clip();

    char *buf = tmp_malloc(65536);
    if (!buf)
    {
        NotifyBox(3000, "gyroprb: dump alloc failed");
        return;
    }

    struct gp_mp4_info mi;
    memset(&mi, 0, sizeof(mi));
    if (gcs_clip_base[0])
    {
        /* Only parse MP4/MOV containers here; MLV/RAW sidecars have no moov. */
        int is_mp4 = r8_has_ext_ci(gcs_clip_ext, ".MP4") ||
                     r8_has_ext_ci(gcs_clip_ext, ".MOV") ||
                     r8_has_ext_ci(gcs_clip_ext, ".MPG");
        if (is_mp4)
        {
            char mp4_dir[48], mp4_path[96];
            gyro_dcim_dir(mp4_dir, sizeof(mp4_dir), 0);
            snprintf(mp4_path, sizeof(mp4_path), "%s/%s%s",
                     mp4_dir, gcs_clip_base, gcs_clip_ext);
            gp_mp4_probe_path(mp4_path, &mi);
        }
    }

    /* Fallback name when no clip could be matched: timestamped under ML/LOGS. */
    char base[32];
    if (!gcs_clip_base[0])
        snprintf(base, sizeof(base), "GYRO_%08X", (unsigned)get_ms_clock());
    else
        snprintf(base, sizeof(base), "%s", gcs_clip_base);

    uint32_t n = gcs_write_generic(base, gcs_clip_ext, &mi, buf);

    /* Optional diagnostic .SYNC summary (no hook rows; hooks are off by default). */
    if (gp_save_sync || !n)
    {
        char sync_path[64];
        if (gcs_clip_base[0])
            snprintf(sync_path, sizeof(sync_path), "ML/LOGS/%s.SYNC", gcs_clip_base);
        else
            snprintf(sync_path, sizeof(sync_path), "ML/LOGS/%s.SYNC", base);
        FILE *s = FIO_CreateFile(sync_path);
        if (s)
        {
            char line[256];
            int l = snprintf(line, sizeof(line),
                "# gyroprb sync log v3\n"
                "# anchor_us,%d\n"
                "# imu_samples,%d wrapped,%d overruns,%d rec_rows,%d\n"
                "# mp4,ok=%d codec=%08X size=%dx%d frames=%d fps=%d period_us=%d exposure_us=%d\n",
                (int)gp_anchor_us, (int)gp_sync_imu_n, (int)gp_sync_imu_wrapped,
                (int)gp_sync_overruns, (int)sync_rec_n,
                mi.moov_ok, (unsigned)mi.codec, (int)mi.width, (int)mi.height,
                (int)mi.frames, (int)mi.fps, (int)mi.frame_period_us,
                (int)(mi.exif_exposure_us ? mi.exif_exposure_us : (uint32_t)gp_exposure_us));
            if (l > 0) FIO_WriteFile(s, line, l);
            FIO_CloseFile(s);
        }
        gp_logf("SYNC saved: %s\n", sync_path);
    }
    free(buf);

    gp_logf("SYNC dump: clip=%s samples=%d wrapped=%d overruns=%d rec=%d sync_us=%d rom_hooks=%d\n",
            gcs_clip_base[0] ? gcs_clip_base : base,
            (int)gp_sync_imu_n, (int)gp_sync_imu_wrapped, (int)gp_sync_overruns,
            (int)sync_rec_n, (int)gp_sync_us, (int)gp_rom_hooks);

    if (n)
        NotifyBox(3500, "Gyro GCSV: %s.GCSV\n%d samples", base, (int)n);
    else if (gcs_clip_base[0])
        NotifyBox(5000, "Gyro GCSV write failed: %s", gcs_clip_base);
    else
        NotifyBox(5000, "Gyro GCSV saved (no video clip matched)");

    /* Release all acquisition buffers; idle residency returns to ~0. */
    sync_free_all();

    /* Update baseline for the next clip. */
    (void)gcs_find_latest_clip(gcs_mp4_before, sizeof(gcs_mp4_before), NULL, 0);
}

static volatile int auto_stop;
static volatile int auto_running;
static volatile int auto_saving;

static void *auto_task_id;

/* Always-armed Auto-REC task: arms in Movie LiveView BEFORE REC (zero FIO
 * during standby and active REC), tracks REC start/stop via
 * PROP_MVR_REC_START, disarms ~250 ms after stop to keep the readout tail,
 * saves the GCSV after Canon finalizes the clip, frees buffers, rearms. */
static void auto_rec_task(void *arg)
{
    (void)arg;
    int lv_stable = 0;
    int auto_in_rec = 0;
    int rec_idle_ticks = 0;

    auto_running = 1;
    while (!auto_stop && !sync_alloc()) msleep(100);
    while (!auto_stop)
    {
        if (sync_manual || cal_busy)
        {
            if (auto_in_rec)
            {
                if (gp_sync_active) gyro_disarm();
                auto_saving = 1;
                gyro_save_clip(1);
                auto_saving = 0;
                auto_in_rec = 0;
            }
            lv_stable = 0;
            rec_idle_ticks = 0;
            msleep(100);
            continue;
        }

        if (!auto_in_rec)
        {
            if (!gp_auto_rec || !lv || !is_movie_mode())
            {
                if (gp_sync_active) gyro_disarm();
                sync_free_all();
                lv_stable = 0;
                msleep(100);
                continue;
            }

            if (!gp_sync_active)
            {
                if (++lv_stable < 20)
                {
                    msleep(50);
                    continue;
                }
                int v33 = 0;
                if (gp_rec_state(&v33) != 0)
                {
                    msleep(50);
                    continue;
                }
                if (!gcs_mp4_before[0])
                    (void)gcs_find_latest_clip(gcs_mp4_before, sizeof(gcs_mp4_before), NULL, 0);
                (void)gyro_arm(1);
                msleep(50);
                continue;
            }

            int v33 = 0;
            int st = gp_rec_state(&v33);
            if (st > 0)
            {
                auto_in_rec = 1;
                rec_idle_ticks = 0;
            }
            msleep(50);
            continue;
        }

        if (!lv || !is_movie_mode())
        {
            if (gp_sync_active) gyro_disarm();
            auto_saving = 1;
            gyro_save_clip(1);
            auto_saving = 0;
            auto_in_rec = 0;
            rec_idle_ticks = 0;
            lv_stable = 0;
            msleep(100);
            continue;
        }

        int v33 = 0;
        int st = gp_rec_state(&v33);
        if (st > 0)
        {
            rec_idle_ticks = 0;
        }
        else if (st == 0)
        {
            rec_idle_ticks++;
            if (rec_idle_ticks == 5 && gp_sync_active)
                gyro_disarm();
            if (rec_idle_ticks >= 25)
            {
                if (gp_sync_active) gyro_disarm();
                auto_saving = 1;
                gyro_save_clip(1);
                auto_saving = 0;
                auto_in_rec = 0;
                rec_idle_ticks = 0;
                lv_stable = 20;
            }
        }
        msleep(50);
    }
    auto_running = 0;
}

static unsigned int auto_rec_cbr(unsigned int ctx)
{
    (void)ctx;
    if (gp_auto_rec && lv && is_movie_mode() && !auto_task_id && !auto_stop)
    {
        uint32_t fl = cli();
        if (!auto_task_id)
        {
            auto_running = 1;
            sei(fl);
            auto_task_id = (void *)(uintptr_t)task_create("gyroauto", 0x1e, 0x4000,
                                                           (void *)auto_rec_task, (void *)0);
            if (!auto_task_id) auto_running = 0;
            return 0;
        }
        sei(fl);
    }
    return 0;
}

/* ---------------- manual log control ---------------- */

static void gyro_sync_start(void *priv, int delta)
{
    (void)priv; (void)delta;
    if (!lv) { NotifyBox(2500, "Go to LiveView first"); return; }
    if (sync_manual && gp_sync_active) { NotifyBox(2500, "Sync already active"); return; }
    /* Wait for any in-progress auto-save to finish before resetting rings. */
    for (int w = 0; w < 100 && auto_saving; w++) msleep(50);
    if (auto_saving) { NotifyBox(2500, "Busy saving previous clip"); return; }
    /* Claim manual ownership BEFORE disarming so auto_rec_task cannot re-arm. */
    sync_manual = 1;
    if (gp_sync_active) gyro_disarm();
    sync_free_all();
    gcs_mp4_before[0] = 0;
    (void)gcs_find_latest_clip(gcs_mp4_before, sizeof(gcs_mp4_before), NULL, 0);
    if (!gyro_arm(0))
    {
        sync_manual = 0;
        return;
    }
    sync_task_id = (void *)(uintptr_t)task_create("gyrosync", 0x1e, 0x2000,
                                                   (void *)rec_task, (void *)0);
    if (!sync_task_id)
    {
        gyro_disarm();
        sync_free_all();
        sync_manual = 0;
        NotifyBox(3000, "gyroprb: task_create failed");
        return;
    }
    NotifyBox(5000, "Sync ON: close menu, press REC, record,\nthen Gyro -> Gyro log: stop");
}

static void gyro_sync_stop(void *priv, int delta)
{
    (void)priv; (void)delta;
    if (!sync_manual || !gp_sync_active) { NotifyBox(2500, "Sync not active"); return; }
    gyro_disarm();
    sync_stop = 1;
    for (int i = 0; i < 300 && !sync_done; i++) msleep(10);
    msleep(20);
    sync_task_id = 0;
    gyro_save_clip(0);
    sync_manual = 0;
}

/* ---------------- calibration helpers ---------------- */

static void gyro_cal_bias(void *priv, int delta)
{
    (void)priv; (void)delta;
    if (sync_manual && gp_sync_active) { NotifyBox(2500, "Stop Gyro log first"); return; }
    for (int w = 0; w < 100 && auto_saving; w++) msleep(50);
    if (auto_saving) { NotifyBox(2500, "Busy saving previous clip"); return; }
    cal_busy = 1;
    if (gp_sync_active) gyro_disarm();
    NotifyBox(3000, "Keep camera still 10 s...");
    int32_t sx = 0, sy = 0, sz = 0;
    const int n = 2000;
    for (int i = 0; i < n; i++)
    {
        struct imu_sample s;
        gp_read_imu(&s);
        sx += s.gp; sy += s.gy; sz += s.gr;
        msleep(5);
    }
    gyro_bias_x = sx / n;
    gyro_bias_y = sy / n;
    gyro_bias_z = sz / n;
    FILE *f = FIO_CreateFile("ML/LOGS/GYRO_CAL.CFG");
    if (f)
    {
        char b[128];
        int l = snprintf(b, sizeof(b), "bias_x=%d\nbias_y=%d\nbias_z=%d\n",
                         gyro_bias_x, gyro_bias_y, gyro_bias_z);
        FIO_WriteFile(f, b, l);
        FIO_CloseFile(f);
    }
    cal_busy = 0;
    NotifyBox(4000, "Gyro bias: %d,%d,%d counts\nsaved (persisted)",
              gyro_bias_x, gyro_bias_y, gyro_bias_z);
}

static void gyro_cal_accel_pose(void *priv, int delta)
{
    (void)priv; (void)delta;
    if (sync_manual && gp_sync_active) { NotifyBox(2500, "Stop Gyro log first"); return; }
    for (int w = 0; w < 100 && auto_saving; w++) msleep(50);
    if (auto_saving) { NotifyBox(2500, "Busy saving previous clip"); return; }
    cal_busy = 1;
    if (gp_sync_active) gyro_disarm();
    const int n = 400;          /* 2 s at 5 ms */
    int32_t sx = 0, sy = 0, sz = 0;
    for (int i = 0; i < n; i++)
    {
        struct imu_sample s;
        gp_read_imu(&s);
        sx += s.ax; sy += s.ay; sz += s.az;
        msleep(5);
    }
    int pose = gyro_accel_pose_n++;
    FILE *f = FIO_CreateFileOrAppend("ML/LOGS/GYRO_ACCEL_CAL.CSV");
    if (f)
    {
        char b[128];
        if (pose == 0)
            FIO_WriteFile(f, "pose,ax,ay,az\n", 14);
        int l = snprintf(b, sizeof(b), "%d,%d,%d,%d\n", pose, sx/n, sy/n, sz/n);
        FIO_WriteFile(f, b, l);
        FIO_CloseFile(f);
    }
    cal_busy = 0;
    NotifyBox(3500, "Accel pose %d saved: %d,%d,%d", pose, sx/n, sy/n, sz/n);
}

/* ------------------------------------------------------------------- menu */

static struct menu_entry gyro_menu[] = {
    {
        .name = "Auto log on REC",
        .priv = &gp_auto_rec,
        .max = 1,
        .choices = CHOICES("OFF", "ON"),
        .help = "Arm gyro ring in Movie LV (0 FIO while REC) and auto-save .GCSV after stop. Works for any video format, resolution and frame rate.",
    },
    {
        .name = "Save .SYNC debug log",
        .priv = &gp_save_sync,
        .max = 1,
        .choices = CHOICES("On fail only", "Always"),
        .help = "Save ML/LOGS/<clip>.SYNC diagnostics. Always saved if a clip fails to write.",
    },
    {
        .name = "ROM timing hooks (advanced)",
        .priv = &gp_rom_hooks,
        .max = 1,
        .choices = CHOICES("OFF", "ON"),
        .help = "Reserve ROM patch pages and install EIS/MP4TC hooks for frame-accurate alignment. Requires a restart. Off by default: zero MMU backup pages.",
    },
    {
        .name = "Gyro log: start (GCSV)",
        .select = gyro_sync_start,
        .help = "Manual IMU log (overrides Auto log for this clip).",
    },
    {
        .name = "Gyro log: stop (save GCSV)",
        .select = gyro_sync_stop,
        .help = "Stop the manual log and save the GCSV next to the recorded clip.",
    },
    {
        .name = "Calibrate: gyro bias (still 10s)",
        .select = gyro_cal_bias,
        .help = "Keep the camera still for 10 s; saves and persists gyro bias in counts.",
    },
    {
        .name = "Calibrate: accel pose (2s)",
        .select = gyro_cal_accel_pose,
        .help = "Capture one still 2 s accel mean (6 faces) for host accel calibration.",
    },
    MENU_EOL,
};

static unsigned int gyro_init(void)
{
    menu_add("Gyro", gyro_menu, COUNT(gyro_menu) - 1);

    /* Default: zero ROM patches, zero MMU backup pages.  The dormant EIS/MP4TC
     * installers run only if the advanced ROM timing hooks option was enabled
     * in a previous session (they still require a restart to take effect). */
    if (gp_rom_hooks)
    {
        gp_eis_hook_install();
        gp_mp4tc_hook_install();
    }
    /* No FIO in MODULE_INIT: the R8 sensor-driver boot race is triggered even
     * by a file-size probe.  Log files are written only from explicit menu
     * actions or after REC stops. */
    return 0;
}


static unsigned int gyro_deinit(void)
{
    auto_stop = 1;
    sync_stop = 1;
    gyro_disarm();
    for (int i = 0; i < 60 && auto_running; i++) msleep(50);
    for (int i = 0; i < 60 && sync_task_id && !sync_done; i++) msleep(10);
    gp_hooks_uninstall();
    sync_free_all();
    return 0;
}

MODULE_INFO_START()
    MODULE_INIT(gyro_init)
    MODULE_DEINIT(gyro_deinit)
MODULE_INFO_END()

MODULE_CONFIGS_START()
    MODULE_CONFIG(gp_sync_us)
    MODULE_CONFIG(gp_sync_sensor)
    MODULE_CONFIG(gp_sync_eis)
    MODULE_CONFIG(gp_auto_rec)
    MODULE_CONFIG(gp_save_sync)
    MODULE_CONFIG(gp_rom_hooks)
    MODULE_CONFIG(gp_anchor_shift)
    MODULE_CONFIG(gp_exposure_us)
    MODULE_CONFIG(gyro_bias_x)
    MODULE_CONFIG(gyro_bias_y)
    MODULE_CONFIG(gyro_bias_z)
MODULE_CONFIGS_END()

MODULE_CBRS_START()
    MODULE_CBR(CBR_VSYNC, gp_sync_vsync_cbr, 0)
    MODULE_CBR(CBR_SECONDS_CLOCK, auto_rec_cbr, 0)
MODULE_CBRS_END()
