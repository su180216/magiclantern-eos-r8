/* gyrolite - R8 1.5.0 lightweight hook-free IMU logger for Gyroflow (GCSV).
 * v3: streaming recording to a temporary .BIN on SD card (no big RAM pre-buffer, no duration cap):
 *  - Removed the broken GetFreeMemForMalloc() gate (it checks the small _malloc pool,
 *    while fio_malloc uses the shoot/temporary pool -> false "low memory" popup).
 *  - ISR writes samples into a small 256KB ring buffer (16 slots x 16KB).
 *  - Low-priority task appends finished 16KB slots to B:/ML/LOGS/glcap_tmp.BIN during REC.
 *  - On REC stop: closes .BIN, reuses the ring buffer for conversion (0 extra malloc),
 *    writes <video>.gcsv via .gtmp + atomic rename, deletes .BIN, reports in Chinese.
 * v4: lowercase .gcsv so Gyroflow auto-loads the sidecar; writes lens_info and
 *     lensprofile,Canon/r8_focal_<mm>mm from the live lens focal length.
 * Safety: 0 ROM patches, 0 MMU pages, 0 NVRAM writes. No SD writes in first 12s after boot.
 */
#include <module.h>
#include <dryos.h>
#include <menu.h>
#include <config.h>
#include <timer.h>
#include <property.h>
#include <propvalues.h>
#include <lens.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <fio-ml.h>
#include "../r8_common/r8_fio.h"
#include "mp4_meta.h"

#define GL_IS_BASE        0xD9005000u
#define GL_RING_SLOTS     16u
#define GL_SLOT_SAMPLES   1024u
#define GL_SAMPLE_BYTES   16u
#define GL_SLOT_BYTES     (GL_SLOT_SAMPLES * GL_SAMPLE_BYTES) /* 16384 B */
#define GL_RING_BYTES     (GL_RING_SLOTS * GL_SLOT_BYTES)     /* 262144 B = 256KB */
#define GL_STARTUP_DELAY  12000u

struct gl_sample
{
    uint32_t t_us;
    int16_t ax, ay, az;
    int16_t gx, gy, gz;
};

static CONFIG_INT("gyrolite.enabled", gl_enabled, 1);
static CONFIG_INT("gyrolite.rate_idx", gl_rate_idx, 0);
static CONFIG_INT("gyrolite.bias_x", gl_bias_x, 0);
static CONFIG_INT("gyrolite.bias_y", gl_bias_y, 0);
static CONFIG_INT("gyrolite.bias_z", gl_bias_z, 0);
static CONFIG_INT("gyrolite.toast", gl_toast, 1);

static const int gl_period_tbl[3] = { 1000, 500, 125 };

static volatile int gl_sampling = 0;
static volatile uint32_t gl_wr_samples = 0;      /* total samples written by ISR */
static volatile uint32_t gl_slots_ready = 0;     /* fully filled slots count */
static volatile uint32_t gl_ring_overrun = 0;    /* ISR lapped background flag */
static volatile uint32_t gl_us_acc = 0;
static uint32_t gl_last_tv = 0;
static uint8_t * volatile gl_ring = NULL;        /* GL_RING_BYTES buffer */
static volatile uint32_t gl_bg_slots_done_vol = 0;
static inline uint32_t gl_bg_flushed_slots(void) { return gl_bg_slots_done_vol; }
static inline void gl_bg_flushed_reset(uint32_t v) { gl_bg_slots_done_vol = v; }
static inline void gl_bg_flushed_set(uint32_t v) { gl_bg_slots_done_vol = v; }

static uint32_t gl_boot_ms = 0;
static uint32_t gl_last_samples = 0;
static uint32_t gl_total_saved = 0;
static uint32_t gl_alloc_fail_cnt = 0;
static uint32_t gl_io_error = 0;
static uint32_t gl_bg_written_bytes = 0;
static int gl_last_code = -1;
/* -1 none yet; 0 ok; 2 fallback dir; 3 create tmp fail; 4 write tmp fail;
 * 5 too short; 6 ring overrun; 7 convert open fail; 8 alloc fail; 9 too early */
static int gl_dbg_v33 = -1, gl_dbg_v02 = -1, gl_dbg_rec_flag = 0;
static char gl_last_file[32] = "";
static uint32_t gl_focal_mm = 0;
static char gl_lens_name[32] = "";
static unsigned gl_dbg_fl = 0, gl_dbg_fi = 0, gl_dbg_dec = 0, gl_dbg_len = 0;

typedef int (*gl_prop_get_t)(uint32_t prop, void **ptr, uint32_t *len);
static unsigned gl_rd16_le(const uint8_t *p)
{
    return (unsigned)p[0] | ((unsigned)p[1] << 8);
}

/* R8 PROP_LENS_DYNAMIC_DATA (0x80020037): decimal_focal_length @0x82 is 0.1mm,
 * FL @0x44 and focal_len_image @0x46 are mm. Read the raw Canon property so a
 * length mismatch in the core PROP_HANDLER can't leave lens_info.focal_len at 0. */
static unsigned gl_read_dynamic_focal(void)
{
    void *ptr = NULL;
    uint32_t len = 0;
    gl_prop_get_t fn = (gl_prop_get_t)(uintptr_t)(0xE085B94Eu | 1u);
    if (fn(0x80020037u, &ptr, &len) != 0 || !ptr || len == 0)
        return 0;
    gl_dbg_len = len;
    const volatile uint8_t *vp = (const volatile uint8_t *)((uint32_t)ptr & ~0x40000000u);
    uint8_t b[0xA8];
    memset(b, 0, sizeof(b));
    uint32_t n = len;
    if (n > sizeof(b)) n = sizeof(b);
    for (uint32_t i = 0; i < n; i++) b[i] = vp[i];
    unsigned fl = 0, fi = 0, dec = 0;
    if (n >= 0x46) fl = gl_rd16_le(b + 0x44);
    if (n >= 0x48) fi = gl_rd16_le(b + 0x46);
    if (n >= 0x84) dec = gl_rd16_le(b + 0x82);
    gl_dbg_fl = fl; gl_dbg_fi = fi; gl_dbg_dec = dec;
    if (dec >= 80 && dec <= 3000) return (dec + 5) / 10;
    if (fl >= 8 && fl <= 300) return fl;
    if (fi >= 8 && fi <= 300) return fi;
    return 0;
}

static void gl_capture_lens(void)
{
    unsigned f = gl_read_dynamic_focal();
    if (f > 0) gl_focal_mm = f;
    else if (lens_info.focal_len > 0) gl_focal_mm = lens_info.focal_len;
    if (!gl_lens_name[0])
    {
        const char *s = lens_info.name;
        int j = 0;
        for (int i = 0; s && s[i] && j < (int)sizeof(gl_lens_name) - 1; i++)
        {
            char c = s[i];
            if (c == ',' || c == '\n' || c == '\r') c = ' ';
            if (c >= 32 && c < 127) gl_lens_name[j++] = c;
        }
        gl_lens_name[j] = 0;
    }
}

static inline int gl_period_us(void)
{
    int i = gl_rate_idx;
    if (i < 0 || i > 2) i = 0;
    return gl_period_tbl[i];
}

static inline int16_t gl_clamp16(int32_t v)
{
    if (v > 32767) return 32767;
    if (v < -32768) return -32768;
    return (int16_t)v;
}

static void gl_imu_overrun(int last_expiry, void *priv);

static void FAST gl_imu_cbr(int last_expiry, void *priv)
{
    (void)priv;
    if (!gl_sampling) return;
    SetHPTimerNextTick(last_expiry, gl_period_us(), gl_imu_cbr, gl_imu_overrun, 0);

    uint32_t tv = GET_DIGIC_TIMER();
    uint32_t delta = (tv - gl_last_tv) & (DIGIC_TIMER_MAX - 1);
    gl_last_tv = tv;
    gl_us_acc += delta;

    uint8_t *ring = (uint8_t *)gl_ring;
    uint32_t wr = gl_wr_samples;
    if (!ring) return;

    /* Check ring overrun: never overwrite a slot the background task has not flushed yet */
    uint32_t done_slots = gl_bg_flushed_slots();
    uint32_t cur_slot = wr / GL_SLOT_SAMPLES;
    if (cur_slot >= done_slots + GL_RING_SLOTS)
    {
        gl_ring_overrun++;
        return; /* drop sample instead of corrupting pending data */
    }

    uint8_t *slot = ring + (cur_slot % GL_RING_SLOTS) * GL_SLOT_BYTES;
    uint32_t sub = wr % GL_SLOT_SAMPLES;

    uint32_t b = GL_IS_BASE;
    int32_t gx = *(volatile int32_t *)(b + 0x44u);
    int32_t gy = *(volatile int32_t *)(b + 0x48u);
    int32_t gr = *(volatile int32_t *)(b + 0x4Cu);
    uint16_t rawx = *(volatile uint16_t *)(b + 0xAEu);
    uint16_t rawy = *(volatile uint16_t *)(b + 0xB0u);
    uint16_t rawz = *(volatile uint16_t *)(b + 0xB2u);

    struct gl_sample s;
    s.t_us = gl_us_acc;
    s.ax = -(int16_t)(rawx ^ 0x8000u);
    s.ay =  (int16_t)(rawy ^ 0x8000u);
    s.az = -(int16_t)(rawz ^ 0x8000u);
    s.gx = gl_clamp16(gx);
    s.gy = gl_clamp16(gy);
    s.gz = gl_clamp16(gr);

    ((struct gl_sample *)slot)[sub] = s;
    __asm__ __volatile__("" ::: "memory");
    gl_wr_samples = wr + 1;
    if (((wr + 1u) % GL_SLOT_SAMPLES) == 0u)
    {
        gl_slots_ready = (wr + 1u) / GL_SLOT_SAMPLES;
    }
}

static void FAST gl_imu_overrun(int last_expiry, void *priv)
{
    (void)last_expiry;
    (void)priv;
    if (gl_sampling)
        SetHPTimerAfterNow(gl_period_us(), gl_imu_cbr, gl_imu_overrun, 0);
}

/* DCIM helpers (same proven logic as v2) */
static void gl_dcim_dir_abs(char *out, size_t cap)
{
    struct card_info *card = get_shooting_card();
    const char *suffix = get_dcim_dir_suffix();
    const char *drv = (card && card->drive_letter[0]) ? card->drive_letter : "B";
    if (card && card->folder_number >= 100 && card->folder_number <= 999 && suffix && suffix[0])
        snprintf(out, cap, "%s:/DCIM/%03d%s", drv, card->folder_number, suffix);
    else
        r8_dcim_latest_dir(out, (int)cap);
}

static const char *const gl_exts[] = { ".MP4", ".M2TS", ".MOV", ".CRM", 0 };

static void gl_update_latest_name(char *before_mp4, size_t cap)
{
    char latest[32] = "";
    char d[64];
    gl_dcim_dir_abs(d, sizeof(d));
    uint32_t best_ts = 0;
    for (const char *const *e = gl_exts; *e; e++)
    {
        char nm[32]; uint32_t ts = 0;
        if (r8_find_latest_dcim_file(d, *e, NULL, nm, sizeof(nm), &ts) && ts >= best_ts)
        {
            best_ts = ts;
            snprintf(latest, sizeof(latest), "%s", nm);
        }
    }
    if (latest[0]) snprintf(before_mp4, cap, "%s", latest);
}

static int gl_find_new_clip(const char *before_name, char *name_out, size_t cap)
{
    char dir[64];
    uint32_t best_ts = 0;
    int found = 0;
    char best[32] = "";

    gl_dcim_dir_abs(dir, sizeof(dir));
    for (const char *const *e = gl_exts; *e; e++)
    {
        char name[32];
        uint32_t ts = 0;
        if (!r8_find_latest_dcim_file(dir, *e, NULL, name, sizeof(name), &ts)) continue;
        if (before_name && before_name[0] && strcmp(name, before_name) == 0) continue;
        if (!found || ts >= best_ts)
        {
            found = 1;
            best_ts = ts;
            snprintf(best, sizeof(best), "%s", name);
        }
    }
    if (found) snprintf(name_out, cap, "%s", best);
    return found;
}

/* Convert temporary binary log to Gyroflow .GCSV using ring buffer memory (no extra malloc). */
static int gl_convert_bin_to_gcsv(const char *bin_path, const char *before_name, uint32_t n)
{
    if (n < 5)
    {
        gl_last_code = 5;
        return 0;
    }

    char name[32] = "";
    int found = 0;
    for (int i = 0; i < 40; i++) /* up to 12s for Canon to finalize the clip */
    {
        if (gl_find_new_clip(before_name, name, sizeof(name)))
        {
            found = 1;
            break;
        }
        msleep(300);
    }

    char dir[64], tmp[128], dst[128], base[32];
    int fb = 0;
    gl_dcim_dir_abs(dir, sizeof(dir));
    char drive2[4] = { (dir[0] ? dir[0] : 'B'), ':', 0, 0 };

    if (found)
    {
        size_t blen = strlen(name);
        char *dot = strrchr(name, '.');
        if (dot && dot > name) blen = (size_t)(dot - name);
        if (blen >= sizeof(base)) blen = sizeof(base) - 1;
        memcpy(base, name, blen);
        base[blen] = 0;

        snprintf(dst, sizeof(dst), "%s/%s.gcsv", dir, base);
        snprintf(tmp, sizeof(tmp), "%s/%s.gtmp", dir, base);
    }
    else
    {
        fb = 1;
        char logs_dir[32];
        snprintf(logs_dir, sizeof(logs_dir), "%s/ML/LOGS", drive2);
        snprintf(dir, sizeof(dir), "%s", logs_dir);
        snprintf(base, sizeof(base), "GLITE_%03d", (int)(gl_total_saved + 1));
        snprintf(dst, sizeof(dst), "%s/%s.gcsv", dir, base);
        snprintf(tmp, sizeof(tmp), "%s/%s.gtmp", dir, base);
        snprintf(name, sizeof(name), "unmatched.mp4");
    }

    struct gp_mp4_info mi;
    if (!fb)
    {
        char clip_path[128];
        snprintf(clip_path, sizeof(clip_path), "%s/%s", dir, name);
        gp_mp4_probe_path(clip_path, &mi);
    }
    else
    {
        memset(&mi, 0, sizeof(mi));
    }

    int fps = (int)mi.fps;
    if (fps < 1 || fps > 240) fps = 25;
    int width = (mi.width >= 320 && mi.width <= 8192) ? (int)mi.width : 3840;
    int height = (mi.height >= 240 && mi.height <= 8192) ? (int)mi.height : 2160;
    int exp_us = (int)mi.exif_exposure_us;
    int codec = (int)mi.codec;

    FILE *fin = FIO_OpenFile(bin_path, O_RDONLY);
    if (!fin)
    {
        gl_last_code = 7;
        return 0;
    }

    FILE *fout = FIO_CreateFile(tmp);
    if (!fout)
    {
        FIO_CloseFile(fin);
        gl_last_code = 3;
        return 0;
    }

    char lp_line[64] = "";
    if (gl_focal_mm >= 8 && gl_focal_mm <= 300)
        snprintf(lp_line, sizeof(lp_line), "lensprofile,Canon/r8_focal_%dmm\n", (int)gl_focal_mm);
    char li_line[128] = "";
    if (gl_lens_name[0])
        snprintf(li_line, sizeof(li_line), "lens_info,%s %dmm FL%d FI%d DEC%d L%d\n",
                 gl_lens_name, (int)gl_focal_mm, (int)gl_dbg_fl, (int)gl_dbg_fi, (int)gl_dbg_dec, (int)gl_dbg_len);

    char hdr[768];
    int hlen = snprintf(hdr, sizeof(hdr),
        "GYROFLOW IMU LOG\n"
        "version,1.3\n"
        "id,canon_eos_r8_gyrolite\n"
        "orientation,yxz\n"
        "vendor,Canon\n"
        "%s%s"
        "videofilename,%s\n"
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
        lp_line, li_line, name, exp_us, fps, width, height, (unsigned)codec);
    int ok = (hlen > 0 && hlen < (int)sizeof(hdr) && FIO_WriteFile(fout, hdr, hlen) == hlen);

    /* Reuse slot 0 for binary input (256 samples = 4KB chunks) and slot 1..2 for text out */
    uint8_t *ring = (uint8_t *)gl_ring;
    struct gl_sample *in_buf = (struct gl_sample *)(ring);
    char *out_buf = (char *)(ring + GL_SLOT_BYTES);

    uint32_t anchor = 0;
    uint32_t written = 0;
    size_t used = 0;
    const uint32_t CHUNK = 256u; /* samples per read */

    for (uint32_t base_idx = 0; ok && base_idx < n; base_idx += CHUNK)
    {
        uint32_t want = (n - base_idx) < CHUNK ? (n - base_idx) : CHUNK;
        int rd = FIO_ReadFile(fin, in_buf, want * GL_SAMPLE_BYTES);
        uint32_t got = (rd > 0) ? (uint32_t)rd / GL_SAMPLE_BYTES : 0;
        if (got == 0) break;

        for (uint32_t k = 0; k < got; k++)
        {
            if (base_idx == 0 && k == 0) anchor = in_buf[k].t_us;
            int32_t rel = (int32_t)(in_buf[k].t_us - anchor);
            if (rel < 0) continue;
            if (used > 30000u)
            {
                if (FIO_WriteFile(fout, out_buf, (int)used) != (int)used) { ok = 0; break; }
                used = 0;
            }
            int m = snprintf(out_buf + used, 32000u - used, "%d,%d,%d,%d,%d,%d,%d\n",
                             (int)rel,
                             (int)in_buf[k].gx - gl_bias_x,
                             (int)in_buf[k].gy - gl_bias_y,
                             (int)in_buf[k].gz - gl_bias_z,
                             (int)in_buf[k].ax, (int)in_buf[k].ay, (int)in_buf[k].az);
            if (m <= 0 || m >= (int)(32000u - used)) continue;
            used += (size_t)m;
            written++;
        }
    }

    if (ok && used) ok = (FIO_WriteFile(fout, out_buf, (int)used) == (int)used);
    FIO_CloseFile(fin);
    FIO_CloseFile(fout);

    if (!ok || !written)
    {
        FIO_RemoveFile(tmp);
        gl_last_code = 4;
        return 0;
    }

    FIO_RemoveFile(dst);
    if (FIO_RenameFile(tmp, dst) != 0)
    {
        FIO_RemoveFile(tmp);
        gl_last_code = 4;
        return 0;
    }

    snprintf(gl_last_file, sizeof(gl_last_file), "%s", base);
    gl_last_samples = written;
    gl_total_saved++;
    if (fb) gl_last_code = 2;
    else if (gl_ring_overrun > 0) gl_last_code = 6;
    else gl_last_code = 0;
    return 1;
}

static void gl_show_result_toast(int ok)
{
    if (!gl_toast) return;
    if (ok)
    {
        if (gl_last_code == 2)
            NotifyBox(4500, "陀螺仪存到ML/LOGS目录\n%s.gcsv (%d个样本)", gl_last_file, (int)gl_last_samples);
        else if (gl_last_code == 6)
            NotifyBox(3500, "陀螺仪已保存(部分溢出)\n%s.gcsv (%d个样本)", gl_last_file, (int)gl_last_samples);
        else
            NotifyBox(3000, "陀螺仪文件已生成\n%s.gcsv (%d个样本)", gl_last_file, (int)gl_last_samples);
    }
    else
    {
        if (gl_last_code == 5)
            NotifyBox(3000, "陀螺仪未生成:采样时间太短");
        else
            NotifyBox(4000, "陀螺仪写入失败(代码%d)\n请查看菜单里的陀螺仪状态", gl_last_code);
    }
}

static void gl_task_main(void *unused)
{
    (void)unused;
    char before_mp4[32] = "";
    char bin_path[48] = "";
    int in_rec_prev = 0;
    FILE *fbin = NULL;
    uint32_t bg_flushed = 0; /* local shadow of slots flushed */

    for (;;)
    {
        if (!gl_enabled)
        {
            if (gl_sampling) { gl_sampling = 0; msleep(40); }
            if (fbin) { FIO_CloseFile(fbin); fbin = NULL; }
            if (gl_ring) { FIO_RemoveFile(bin_path); fio_free(gl_ring); gl_ring = NULL; }
            in_rec_prev = 0;
            msleep(300);
            continue;
        }

        int v33 = -1, v02 = -1;
        int ok33 = prop_read_int(PROP_MVR_REC_START, &v33);
        int ok02 = prop_read_int(PROP_MVR_REC, &v02);
        gl_dbg_v33 = ok33 ? v33 : -1;
        gl_dbg_v02 = ok02 ? v02 : -1;

        int in_rec = 0;
        if (gl_dbg_v33 >= 0) in_rec = (gl_dbg_v33 != 0);
        else if (gl_dbg_v02 >= 0) in_rec = (gl_dbg_v02 != 0);
        gl_dbg_rec_flag = in_rec;

        if (in_rec && !in_rec_prev)
        {
            in_rec_prev = 1;
            gl_sampling = 0;
            gl_focal_mm = 0;
            gl_lens_name[0] = 0;
            gl_dbg_fl = gl_dbg_fi = gl_dbg_dec = gl_dbg_len = 0;
            gl_capture_lens();
            if (fbin) { FIO_CloseFile(fbin); fbin = NULL; }

            /* Honour boot 12s no-SD-write window without failing the whole clip */
            uint32_t el = get_ms_clock() - gl_boot_ms;
            if (el < GL_STARTUP_DELAY)
                msleep((int)(GL_STARTUP_DELAY - el));

            gl_update_latest_name(before_mp4, sizeof(before_mp4));

            char drive2[4] = "B:";
            char dtmp[64];
            gl_dcim_dir_abs(dtmp, sizeof(dtmp));
            drive2[0] = dtmp[0] ? dtmp[0] : 'B';
            char logs_dir[32];
            snprintf(logs_dir, sizeof(logs_dir), "%s/ML/LOGS", drive2);
            FIO_CreateDirectory(logs_dir);
            snprintf(bin_path, sizeof(bin_path), "%s/glcap_tmp.BIN", logs_dir);

            if (!gl_ring)
            {
                gl_ring = (uint8_t *)fio_malloc(GL_RING_BYTES);
            }
            if (!gl_ring)
            {
                gl_alloc_fail_cnt++;
                gl_last_code = 8;
                if (gl_toast) NotifyBox(3000, "陀螺仪:临时缓冲申请失败");
            }
            else
            {
                FIO_RemoveFile(bin_path);
                fbin = FIO_CreateFile(bin_path);
                if (!fbin)
                {
                    gl_last_code = 3;
                    if (gl_toast) NotifyBox(3000, "陀螺仪:无法创建临时文件");
                }
                else
                {
                    bg_flushed = 0;
                    gl_bg_flushed_reset(bg_flushed);
                    gl_wr_samples = 0;
                    gl_slots_ready = 0;
                    gl_ring_overrun = 0;
                    gl_io_error = 0;
                    gl_bg_written_bytes = 0;
                    gl_us_acc = 0;
                    gl_last_tv = GET_DIGIC_TIMER();
                    __asm__ __volatile__("" ::: "memory");
                    gl_sampling = 1;
                    SetHPTimerAfterNow(gl_period_us(), gl_imu_cbr, gl_imu_overrun, 0);
                }
            }
        }
        else if (in_rec && gl_sampling && fbin && gl_ring)
        {
            if (!gl_focal_mm || !gl_lens_name[0]) gl_capture_lens();
            /* Stream full slots to SD card while recording */
            uint32_t ready = gl_slots_ready;
            while (bg_flushed < ready)
            {
                const void *slot_ptr = (const void *)(gl_ring + (bg_flushed % GL_RING_SLOTS) * GL_SLOT_BYTES);
                int w = FIO_WriteFile(fbin, slot_ptr, GL_SLOT_BYTES);
                if (w != (int)GL_SLOT_BYTES)
                {
                    gl_io_error = 1;
                    gl_sampling = 0;
                    break;
                }
                bg_flushed++;
                gl_bg_flushed_set(bg_flushed);
                gl_bg_written_bytes = bg_flushed * GL_SLOT_BYTES;
            }
        }
        else if (!in_rec && in_rec_prev)
        {
            in_rec_prev = 0;
            if (gl_sampling) { gl_sampling = 0; msleep(50); }

            if (fbin && gl_ring)
            {
                uint32_t ready = gl_slots_ready;
                int io_ok = !gl_io_error;
                /* Flush remaining full slots */
                while (bg_flushed < ready)
                {
                    const void *slot_ptr = (const void *)(gl_ring + (bg_flushed % GL_RING_SLOTS) * GL_SLOT_BYTES);
                    if (FIO_WriteFile(fbin, slot_ptr, GL_SLOT_BYTES) != (int)GL_SLOT_BYTES)
                    {
                        io_ok = 0;
                        break;
                    }
                    bg_flushed++;
                    gl_bg_flushed_set(bg_flushed);
                }

                /* Convert only up to slots actually flushed to SD, then append exact tail of current slot */
                uint32_t total_n = gl_wr_samples;
                if (io_ok && bg_flushed == ready)
                {
                    uint32_t tail_cnt = total_n % GL_SLOT_SAMPLES;
                    if (tail_cnt > 0)
                    {
                        const void *tail_ptr = (const void *)(gl_ring + (bg_flushed % GL_RING_SLOTS) * GL_SLOT_BYTES);
                        if (FIO_WriteFile(fbin, tail_ptr, tail_cnt * GL_SAMPLE_BYTES) != (int)(tail_cnt * GL_SAMPLE_BYTES))
                            io_ok = 0;
                    }
                }
                else
                {
                    total_n = bg_flushed * GL_SLOT_SAMPLES;
                }
                FIO_CloseFile(fbin);
                fbin = NULL;

                if (io_ok && total_n >= 5)
                {
                    if (!gl_focal_mm || !gl_lens_name[0]) gl_capture_lens();
                    int ok = gl_convert_bin_to_gcsv(bin_path, before_mp4, total_n);
                    FIO_RemoveFile(bin_path);
                    fio_free(gl_ring);
                    gl_ring = NULL;
                    gl_show_result_toast(ok);
                }
                else
                {
                    FIO_RemoveFile(bin_path);
                    fio_free(gl_ring);
                    gl_ring = NULL;
                    gl_last_code = 4;
                    gl_last_samples = 0;
                    gl_show_result_toast(0);
                }
            }
            else
            {
                if (fbin) { FIO_CloseFile(fbin); fbin = NULL; }
                if (gl_ring) { FIO_RemoveFile(bin_path); fio_free(gl_ring); gl_ring = NULL; }
            }

            msleep(300);
            gl_update_latest_name(before_mp4, sizeof(before_mp4));
        }

        msleep(in_rec ? 40 : 120);
    }
}

static void gl_status_print(void *priv, int delta)
{
    (void)priv; (void)delta;
    const char *st = "尚未测试录像";
    if (gl_last_code == 0) st = "正常已保存";
    else if (gl_last_code == 2) st = "已存到ML/LOGS";
    else if (gl_last_code == 3) st = "临时文件创建失败";
    else if (gl_last_code == 4) st = "临时文件写入失败";
    else if (gl_last_code == 5) st = "采样时间太短";
    else if (gl_last_code == 6) st = "已保存(偶有溢出)";
    else if (gl_last_code == 7) st = "无法读回临时文件";
    else if (gl_last_code == 8) st = "临时缓冲申请失败";

    NotifyBox(6500,
              "陀螺仪状态\n结果:%s\n上次样本:%d 溢出:%d\n已写临时:%dKB\n文件:%s",
              st, (int)gl_last_samples, (int)gl_ring_overrun,
              (int)(gl_bg_written_bytes / 1024u),
              gl_last_file[0] ? gl_last_file : "无");
}

static struct menu_entry gyrolite_sub_menu[] =
{
    {
        .name = "Gyro Lite enable",
        .priv = &gl_enabled,
        .max = 1,
        .choices = CHOICES("OFF", "ON"),
        .help = "Auto-record gyro while filming and save Gyroflow .GCSV next to the video after REC stops.",
        .help2 = "Streams to SD card while recording (256KB buffer only). Turn Canon Digital IS off.",
    },
    {
        .name = "Gyro sample rate",
        .priv = &gl_rate_idx,
        .max = 2,
        .choices = CHOICES("1kHz (standard)", "2kHz (fine)", "8kHz (high)"),
        .help = "1kHz is recommended for most clips. Higher rates write more data to SD card.",
        .help2 = "Streams samples to a temporary file on SD card, so clip length is not limited by RAM.",
    },
    {
        .name = "Gyro bias X",
        .priv = &gl_bias_x,
        .min = -2000,
        .max = 2000,
        .unit = UNIT_DEC,
        .help = "Gyro pitch zero offset (raw units). Keep 0 normally.",
    },
    {
        .name = "Gyro bias Y",
        .priv = &gl_bias_y,
        .min = -2000,
        .max = 2000,
        .unit = UNIT_DEC,
        .help = "Gyro yaw zero offset (raw units). Keep 0 normally.",
    },
    {
        .name = "Gyro bias Z",
        .priv = &gl_bias_z,
        .min = -2000,
        .max = 2000,
        .unit = UNIT_DEC,
        .help = "Gyro roll zero offset (raw units). Keep 0 normally.",
    },
    {
        .name = "Gyro save toast",
        .priv = &gl_toast,
        .max = 1,
        .choices = CHOICES("OFF", "ON"),
        .help = "Show a popup message on screen after each REC telling if GCSV was saved.",
    },
    {
        .name = "Gyrolite status",
        .select = gl_status_print,
        .help = "Press SET to view last sample count, REC status and save result details.",
    },
    MENU_EOL,
};

static struct menu_entry gyrolite_menu[] =
{

    {
        .name = "Gyro Lite (GCSV)",
        .select = menu_open_submenu,
        .children = gyrolite_sub_menu,
        .help = "Gyroflow .GCSV recorder settings. Press SET to open sub-menu.",
        .help2 = "v3 streams gyro samples to SD during recording so RAM usage stays tiny.",
    },
};

static unsigned int gyrolite_init(void)
{
    gl_boot_ms = get_ms_clock();
    menu_add("Movie", gyrolite_menu, COUNT(gyrolite_menu));
    task_create("gyrolite_task", 0x1c, 0x4000, gl_task_main, 0);
    return 0;
}

static unsigned int gyrolite_deinit(void)
{
    gl_enabled = 0;
    gl_sampling = 0;
    msleep(50);
    if (gl_ring)
    {
        fio_free(gl_ring);
        gl_ring = NULL;
    }
    return 0;
}

MODULE_INFO_START()
    MODULE_INIT(gyrolite_init)
    MODULE_DEINIT(gyrolite_deinit)
MODULE_INFO_END()

MODULE_CONFIGS_START()
    MODULE_CONFIG(gl_enabled)
    MODULE_CONFIG(gl_rate_idx)
    MODULE_CONFIG(gl_bias_x)
    MODULE_CONFIG(gl_bias_y)
    MODULE_CONFIG(gl_bias_z)
    MODULE_CONFIG(gl_toast)
MODULE_CONFIGS_END()
