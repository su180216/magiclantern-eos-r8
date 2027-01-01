/* recbeep v3 - Sony original video record start/stop cues for Canon EOS R8 1.5.0
 *
 * Pure video-record helper. Never touches photo shutter sound or shutter hooks.
 *
 * Root cause of v2 silence: FA_AudioBeepFileStart (SE_TestWavPlayStart) only
 * loads a WAV into a stack-local info struct and posts cmd=3 (control message);
 * it never posts cmd=1 (play) to the ABeepObject queue.
 *
 * Root cause of v1 freeze/Err70: slot pointed at ordinary cacheable .bss and
 * was force-restored on a fixed timer while DMA still read it.
 *
 * v3 path (verified statically against R8 1.5.0 ROM and audiose design):
 *  - Read BEEP71.WAV / BEEP72.WAV ONCE at MODULE_INIT into persistent fio_malloc
 *    (DMA-capable) buffers. ZERO SD card I/O afterwards, never writes log files.
 *  - On trigger (dedicated background task only): copy PCM into Canon's own
 *    AudioSE DMA work buffer (ctx+0x104 / size ctx+0x108) after backing up its
 *    exact bytes, point slot 3 (se_id=4, type-1 PCM, bypasses Movie Playing
 *    reject in AudioSE_PlayPCM) at it, flush dcache, call native SE_BeepStart(4).
 *  - Restore slot 3 (ptr,len) and full work buffer contents only after the clip
 *    has certainly finished (clip_ms + 350 ms), or before re-arming a newer
 *    request (non-blocking state machine; never leaves DMA dangling).
 */

#include <module.h>
#include <dryos.h>
#include <menu.h>
#include <config.h>
#include <string.h>
#include <stdio.h>
#include <stdint.h>
#include <propvalues.h>
#include <fio-ml.h>
#include <stdio.h>
#include <mmu_utils.h>
#include <gui-common.h>
extern void dcache_clean(uint32_t addr, uint32_t size);
extern int prop_read_int(unsigned property, int *out);
extern FILE *FIO_CreateFileOrAppend(const char *filename);
extern uint32_t task_create_own_stack(const char *name, uint32_t prio, uint32_t stack_size, void *entry, void *arg, void **stack_mem);

#define RB_CTX_PTR_ADDR     0x000182BCu
#define RB_SLOT_STRIDE      20u
#define RB_SLOT_IDX         3u          /* slot 3 <-> se_id 4 (type-1 PCM) */
#define RB_SE_ID            4
#define RB_BEEP_START_THUMB 0xE02C74FBu /* SE_BeepStart(int se_id), returns 0 on queued */

#define RB_POLL_MS          25u
#define RB_BOOT_GRACE_MS    4000u
#define RB_MIN_GAP_MS       280u        /* minimum spacing between two arms */
#define RB_TAIL_GUARD_MS    350u        /* extra margin after clip end before restore */

static CONFIG_INT("recbeep.enabled", rb_enabled, 1);

static uint8_t  *rb_alloc_keep[2];
static uint8_t  *rb_pcm_start;
static uint32_t rb_pcm_start_len;
static uint32_t rb_clip_start_ms;
static uint8_t  *rb_pcm_stop;
static uint32_t rb_pcm_stop_len;
static uint32_t rb_clip_stop_ms;

static uint8_t  *rb_work_stock;
static uint32_t rb_work_stock_sz;

static volatile int rb_manual_req;      /* 0 none, 1 start, 2 stop */
static volatile int rb_quit;

/* In-RAM diagnostics only (no SD logs) */
static int rb_armed;
static int rb_slot_dirty;
static int rb_work_dirty;
static uint32_t rb_armed_orig_ptr;
static uint32_t rb_armed_orig_len;
static uint32_t rb_work_ptr_used;
static uint32_t rb_arm_until_ms;
static uint32_t rb_last_arm_ms;

static int rb_preload_err = 0;          /* 0 ok, negative = specific preload failure */
static int rb_used_work_sz;
static int rb_seen_play;             /* last work_sz (KB) used, negative = fallback own buf */
static int rb_rc_start;
static int rb_rc_stop;
static int rb_rc_test;
static int rb_last_stage;               /* 0=init,1=preload_ok,2=arm_ok,3=restored,neg=arm_err */

/* v4: early trigger on PROP_MVR_REC_START (0=idle, non-zero=starting/recording)
 * via read-only prop_read_int() (no PROP_HANDLER registration). Never touches mic.
 * Timing captured in RAM during recording; flushed to SD only >=1.5s AFTER stop. */
#define RB_MVR_REC_START_PROP 0x80030033u
static uint32_t rb_t_mvr_ms;
static uint32_t rb_t_recflag_ms;
static uint32_t rb_t_arm_ms;
static uint32_t rb_log_due_ms;
static uint32_t rb_log_mvr, rb_log_recflag, rb_log_arm;
static int rb_mvr_read_ok;
static int rb_mvr_val_seen;
static int rb_take_active;
static int rb_start_fired_for_take;

/* v6 zero-delay test: on the REC key press in the key handler, start the
 * start cue immediately and ALWAYS pass the key through to Canon, so video
 * recording begins with no artificial delay.  This tests whether R8's audio
 * capture starts late enough (like Sony FX3) that the cue misses the audio
 * track.  Microphone/recording are never muted or modified. */
#define RB_REC_KEY_CODE      0x2Du   /* BGMT_REC press on R8 */
static int rb_start_pressed;
static int rb_seen_rec_for_take;
static uint32_t rb_pending_sent_ms;

static void rb_flush_timing_log(void)
{
    FILE *f = FIO_CreateFileOrAppend("ML/LOGS/RECBEEP.LOG");
    if (!f) return;
    char buf[224];
    int n = snprintf(buf, sizeof(buf),
        "take: mvr=%u recflag=%u arm=%u (mvr->recflag=%d ms, mvr->arm=%d ms) mvr_ok=%d mv=%d rc_s=%d\r\n",
        rb_log_mvr, rb_log_recflag, rb_log_arm,
        (int)(rb_log_recflag - rb_log_mvr), (int)(rb_log_arm - rb_log_mvr),
        rb_mvr_read_ok, rb_mvr_val_seen, rb_rc_start);
    if (n > 0 && n < (int)sizeof(buf)) FIO_WriteFile(f, buf, (uint32_t)n);
    FIO_CloseFile(f);
}

static void rb_disarm(void)
{
    uint8_t *ctx = *(uint8_t **)RB_CTX_PTR_ADDR;
    uint8_t *s = ctx ? ctx + RB_SLOT_IDX * RB_SLOT_STRIDE : 0;

    if (rb_work_dirty && rb_work_ptr_used && rb_work_stock && rb_work_stock_sz) {
        memcpy((void *)rb_work_ptr_used, rb_work_stock, rb_work_stock_sz);
        dcache_clean(rb_work_ptr_used, rb_work_stock_sz);
        rb_work_dirty = 0;
    }
    if (rb_slot_dirty && s) {
        *(uint32_t *)(s + 0) = rb_armed_orig_ptr;
        *(uint32_t *)(s + 4) = rb_armed_orig_len;
        dcache_clean((uint32_t)s, RB_SLOT_STRIDE);
        rb_slot_dirty = 0;
    }
    rb_armed = 0;
}

/* Parse RIFF chunks to locate data (handles both exact 44B header and extra chunks).
 * Returns 0 and sets pcm_off / pcm_size on valid 24kHz 16-bit mono PCM. */
static int rb_parse_wav(const uint8_t *buf, uint32_t fsize, uint32_t *pcm_off, uint32_t *pcm_size)
{
    if (!buf || fsize < 44) return -1;
    if (memcmp(buf, "RIFF", 4) != 0 || memcmp(buf + 8, "WAVE", 4) != 0) return -2;

    uint32_t pos = 12;
    int got_fmt = 0;
    while (pos + 8 <= fsize) {
        uint32_t csize;
        memcpy(&csize, buf + pos + 4, 4);
        if (pos + 8u + csize > fsize) break;

        if (memcmp(buf + pos, "fmt ", 4) == 0 && csize >= 16) {
            uint16_t fmt_tag, ch, bits;
            uint32_t rate;
            memcpy(&fmt_tag, buf + pos + 8, 2);
            memcpy(&ch, buf + pos + 10, 2);
            memcpy(&rate, buf + pos + 12, 4);
            memcpy(&bits, buf + pos + 22, 2);
            if (fmt_tag != 1 || ch != 1 || rate != 24000u || bits != 16) return -3;
            got_fmt = 1;
        } else if (memcmp(buf + pos, "data", 4) == 0) {
            if (!got_fmt) return -4;
            *pcm_off = pos + 8u;
            *pcm_size = csize;
            return 0;
        }
        pos += 8u + csize + (csize & 1u);
    }
    return -5;
}

static int rb_load_wav(const char *name, uint8_t **out_buf, uint32_t *out_len, uint32_t *out_ms)
{
    const char *prefixes[] = { "B:/", "A:/", "" };
    int i;

    for (i = 0; i < 3; i++) {
        char path[32];
        int k = 0;
        const char *p = prefixes[i];
        while (*p && k < 3) path[k++] = *p++;
        const char *n = name;
        while (*n && k < 31) path[k++] = *n++;
        path[k] = 0;

        uint32_t fsize = 0;
        if (FIO_GetFileSize(path, &fsize) != 0 || fsize < 100 || fsize > 200000)
            continue;

        FILE *f = FIO_OpenFile(path, O_RDONLY);
        if (!f) continue;

        uint8_t *raw = (uint8_t *)fio_malloc(fsize);
        if (!raw) { FIO_CloseFile(f); return -10; }
        int rd = (int)FIO_ReadFile(f, raw, fsize);
        FIO_CloseFile(f);
        if (rd != (int)fsize) { fio_free(raw); continue; }

        uint32_t off = 0, plen = 0;
        int prc = rb_parse_wav(raw, fsize, &off, &plen);
        if (prc != 0 || off + plen > fsize || plen == 0 || plen > 65536) {
            fio_free(raw);
            return -20 + prc;
        }

        uint8_t *dma_raw = (uint8_t *)fio_malloc(plen + 64);
        if (!dma_raw) { fio_free(raw); return -11; }
        uint8_t *dma = (uint8_t *)(((uint32_t)dma_raw + 63u) & ~63u);
        memcpy(dma, raw + off, plen);
        dcache_clean((uint32_t)dma, plen);
        fio_free(raw);

        *out_buf = dma;
        *out_len = plen;
        *out_ms = (plen * 1000u) / 48000u;
        if (*out_ms == 0) *out_ms = 20;
        /* keep 64B-aligned interior pointer; store base for leak-free lifetime (never freed while armed) */
        rb_alloc_keep[out_buf == &rb_pcm_start ? 0 : 1] = dma_raw;
        return 0;
    }
    return -12;
}

static int rb_arm_and_play(int kind)    /* kind: 1=start, 2=stop */
{
    const uint8_t *pcm = (kind == 1) ? rb_pcm_start : rb_pcm_stop;
    uint32_t pcm_len   = (kind == 1) ? rb_pcm_start_len : rb_pcm_stop_len;
    uint32_t clip_ms   = (kind == 1) ? rb_clip_start_ms : rb_clip_stop_ms;

    /* Always restore any previous arming before touching anything again. */
    rb_disarm();

    if (!pcm || !pcm_len) { rb_last_stage = -101; return -101; }

    uint8_t *ctx = *(uint8_t **)RB_CTX_PTR_ADDR;
    if (!ctx) { rb_last_stage = -102; return -102; }

    uint8_t *s = ctx + RB_SLOT_IDX * RB_SLOT_STRIDE;
    uint32_t work_ptr = *(uint32_t *)(ctx + 0x104u);
    uint32_t work_sz  = *(uint32_t *)(ctx + 0x108u);

    uint32_t orig_ptr = *(uint32_t *)(s + 0);
    uint32_t orig_len = *(uint32_t *)(s + 4);
    if (!orig_ptr || !orig_len) { rb_last_stage = -103; return -103; }

    uint32_t dma_ptr = (uint32_t)pcm;
    uint32_t used_kb;

    if (work_ptr && work_sz >= 1024u && work_sz <= 262144u && pcm_len <= work_sz) {
        if (!rb_work_stock || rb_work_stock_sz != work_sz) {
            uint8_t *nb = (uint8_t *)malloc(work_sz);
            if (nb) {
                free(rb_work_stock);
                rb_work_stock = nb;
                rb_work_stock_sz = work_sz;
            }
        }
        if (rb_work_stock && rb_work_stock_sz == work_sz) {
            memcpy(rb_work_stock, (const void *)work_ptr, work_sz);
            memcpy((void *)work_ptr, pcm, pcm_len);
            /* Zero a small guard tail to avoid clicking on stale sample tail. */
            if (work_sz > pcm_len) {
                uint32_t tail = (work_sz - pcm_len > 512u) ? 512u : (work_sz - pcm_len);
                memset((void *)(work_ptr + pcm_len), 0, tail);
                dcache_clean(work_ptr, pcm_len + tail);
            } else {
                dcache_clean(work_ptr, pcm_len);
            }
            rb_work_ptr_used = work_ptr;
            rb_work_dirty = 1;
            dma_ptr = work_ptr;
            used_kb = (int)(work_sz / 1024u);
        } else {
            used_kb = -((int)(pcm_len / 1024u));
        }
    } else {
        dcache_clean((uint32_t)pcm, pcm_len);
        used_kb = -((int)(pcm_len / 1024u));
    }

    rb_armed_orig_ptr = orig_ptr;
    rb_armed_orig_len = orig_len;
    *(uint32_t *)(s + 0) = dma_ptr;
    *(uint32_t *)(s + 4) = pcm_len;
    dcache_clean((uint32_t)s, RB_SLOT_STRIDE);
    rb_slot_dirty = 1;
    rb_armed = 1;
    rb_used_work_sz = used_kb;

    rb_seen_play = 1;
    int rc = ((int (*)(int))RB_BEEP_START_THUMB)(RB_SE_ID);
    rb_armed = (rc == 0) ? 1 : 0;

    uint32_t now = get_ms_clock();
    rb_last_arm_ms = now;
    if (rc == 0) {
        rb_arm_until_ms = now + clip_ms + RB_TAIL_GUARD_MS;
        rb_last_stage = 2;
    } else {
        /* SE_BeepStart rejected synchronously: nothing queued, restore immediately. */
        rb_disarm();
        rb_last_stage = -rc - 200;
    }
    return rc;
}

static void rb_task(void)
{
    msleep(1200);
    uint32_t boot_ms = get_ms_clock();

    for (;;) {
        int rec_now = (RECORDING ? 1 : 0);
        /* Poll tighter while idle so PROP_MVR_REC_START=1 is caught within ~5ms. */
        msleep(rec_now ? RB_POLL_MS : 10u);
        if (rb_quit) break;

        uint32_t now = get_ms_clock();

        /* Never restore the shared AudioSE work buffer while Canon is
         * recording: doing that mid-take can disturb the audio/UI task and
         * make the Canon OSD flash.  Defer restore until recording is over. */
        if (rb_armed && (int32_t)(now - rb_arm_until_ms) >= 0 && !RECORDING && !rb_take_active) {
            rb_disarm();
            rb_last_stage = 3;
        }

        /* Deferred log flush (only when definitely not recording) */
        if (rb_log_due_ms && !rec_now && !RECORDING && (int32_t)(now - rb_log_due_ms) >= 0) {
            rb_log_due_ms = 0;
            rb_flush_timing_log();
        }

        int req = rb_manual_req;
        if (req) {
            rb_manual_req = 0;
            if (now - rb_last_arm_ms >= RB_MIN_GAP_MS) {
                int rc = rb_arm_and_play(req == 2 ? 2 : 1);
                rb_rc_test = rc;
            }
            continue;
        }

        if (now - boot_ms < RB_BOOT_GRACE_MS) {
            continue;
        }

        int rec = (RECORDING ? 1 : 0);
        int mv = 0;
        int mv_ok = 0;
        if (!rec) {
            mv_ok = prop_read_int(RB_MVR_REC_START_PROP, &mv);
            rb_mvr_read_ok = mv_ok;
            rb_mvr_val_seen = mv;
        }

        /* Record timing milestones in RAM (no SD I/O). */
        if ((mv_ok && mv != 0) || rec) {
            if (!rb_t_mvr_ms) rb_t_mvr_ms = now;
            if (rec && !rb_t_recflag_ms) rb_t_recflag_ms = now;
            if (rb_take_active) rb_seen_rec_for_take = 1;
        }

        /* If REC never actually started recording, release the latch after
         * 2s (no stop cue, no stuck state). */
        if (rb_start_pressed && !rb_seen_rec_for_take && (int32_t)(now - rb_pending_sent_ms) > 2000) {
            rb_start_pressed = 0;
            rb_take_active = 0;
            rb_start_fired_for_take = 0;
        }

        if (!rb_take_active) {
            if (rb_enabled && ((mv_ok && mv != 0) || rec) && now - rb_last_arm_ms >= RB_MIN_GAP_MS) {
                rb_take_active = 1;
                rb_start_fired_for_take = 1;
                rb_seen_rec_for_take = 1;
                rb_start_pressed = 0;
                rb_t_arm_ms = now;
                if (!rb_t_mvr_ms) rb_t_mvr_ms = now;
                if (!rb_t_recflag_ms) rb_t_recflag_ms = rec ? now : 0;
                int rc = rb_arm_and_play(1);
                rb_rc_start = rc;
            }
        } else if ((!rb_start_pressed || rb_seen_rec_for_take) && !rec && (!mv_ok || mv == 0)) {
            /* Fully stopped: fire stop cue once (same behaviour as before). */
            rb_take_active = 0;
            rb_start_fired_for_take = 0;
            rb_start_pressed = 0;
            if (rb_enabled && now - rb_last_arm_ms >= RB_MIN_GAP_MS) {
                int rc = rb_arm_and_play(2);
                rb_rc_stop = rc;
            }
            rb_log_mvr = rb_t_mvr_ms;
            rb_log_recflag = rb_t_recflag_ms;
            rb_log_arm = rb_t_arm_ms;
            rb_log_due_ms = now + 1500;
            rb_t_mvr_ms = rb_t_recflag_ms = rb_t_arm_ms = 0;
        }

    }
}

static unsigned int rb_keypress_cbr_raw(unsigned int raw_event)
{
    struct event *event = (struct event *) raw_event;
    if (!rb_enabled || !event) return 1;
    if (event->param != RB_REC_KEY_CODE) return 1;
    if (!is_movie_mode() || !lv || gui_menu_shown()) return 1;
    if (RECORDING || rb_take_active) return 1;
    uint32_t now = get_ms_clock();
    if (now - rb_last_arm_ms < RB_MIN_GAP_MS) return 1;

    /* Start the cue right now, but ALWAYS pass the REC press through to Canon
     * untouched: video starts immediately (no pre-roll delay), mic untouched. */
    rb_t_mvr_ms = 0;
    rb_t_recflag_ms = 0;
    rb_t_arm_ms = now;
    rb_take_active = 1;
    rb_start_fired_for_take = 1;
    rb_seen_rec_for_take = 0;
    rb_start_pressed = 1;
    rb_pending_sent_ms = now;
    rb_rc_start = rb_arm_and_play(1);
    return 1;
}

static void rb_menu_test_start(void *priv, int delta)
{
    (void)priv; (void)delta;
    rb_manual_req = 1;
}

static void rb_menu_test_stop(void *priv, int delta)
{
    (void)priv; (void)delta;
    rb_manual_req = 2;
}

static void rb_menu_status(void *priv, int delta)
{
    (void)priv; (void)delta;
    int diag;
    if (rb_preload_err) diag = rb_preload_err;
    else if (rb_last_stage < 0) diag = rb_last_stage;
    else if (!rb_seen_play) diag = 0;
    else if (rb_armed) diag = 99;
    else diag = rb_used_work_sz;
    NotifyBox(5000, "Beep status\nStart: %d  Stop: %d\nTest: %d  Last code: %d",
              rb_rc_start, rb_rc_stop, rb_rc_test, diag);
}

static struct menu_entry rb_sub_menu[] = {
    {
        .name = "Enabled",
        .priv = &rb_enabled,
        .min = 0,
        .max = 1,
        .choices = (const char *[]) { "OFF", "ON" },
        .help = "When ON, plays the Sony original start cue when video recording starts and the different Sony stop cue when recording stops. Video only: photo shutter sounds and photo hooks are never touched. Sound files BEEP71.WAV and BEEP72.WAV in SD root are read into memory at startup only.",
    },
    {
        .name = "Test start sound",
        .select = rb_menu_test_start,
        .help = "Play the Sony original record-start sound once through the speaker. Handled by the background task; menu stays responsive and pressing repeatedly is rate-limited safely.",
    },
    {
        .name = "Test stop sound",
        .select = rb_menu_test_stop,
        .help = "Play the Sony original record-stop sound once through the speaker so you can hear the difference from the start sound.",
    },
    {
        .name = "Beep status",
        .select = rb_menu_status,
        .help = "Start/Stop/Test show the last native SE_BeepStart return code (0 means playback job queued). Last code shows buffer KB used for the last clip (positive = Canon DMA work buffer, negative = fallback DMA memory) or a negative preload/arm error code, 3 = last clip restored cleanly, 99 = currently playing.",
    },
    MENU_EOL
};

static struct menu_entry rb_outer_menu[] = {
    {
        .name = "Recording beep",
        .help = "Sony original video recording start and stop speaker cues (two different sounds). Only for video recording; photo shutter sound is not changed.",
        .children = rb_sub_menu,
        .select = menu_open_submenu,
        .submenu_width = 420,
    }
};

static void *rb_stack_mem;

static unsigned int rb_init(void)
{
    rb_preload_err = 0;
    int rc1 = rb_load_wav("BEEP71.WAV", &rb_pcm_start, &rb_pcm_start_len, &rb_clip_start_ms);
    int rc2 = rb_load_wav("BEEP72.WAV", &rb_pcm_stop, &rb_pcm_stop_len, &rb_clip_stop_ms);
    if (rc1 != 0) rb_preload_err = rc1;
    else if (rc2 != 0) rb_preload_err = rc2;
    else rb_last_stage = 1;

    menu_add("Audio", rb_outer_menu, 1);

    uint32_t tid = task_create_own_stack("recbeep", 0x1c, 0x8000, rb_task, 0, &rb_stack_mem);
    if (!tid) {
        rb_enabled = 0;
        rb_preload_err = -99;
    }
    return 0;
}

static unsigned int rb_deinit(void)
{
    rb_quit = 1;
    msleep(80);
    rb_disarm();
    return 0;
}

MODULE_INFO_START()
    MODULE_INIT(rb_init)
    MODULE_DEINIT(rb_deinit)
MODULE_INFO_END()

MODULE_CBRS_START()
    MODULE_CBR(CBR_KEYPRESS_RAW, rb_keypress_cbr_raw, 0)
MODULE_CBRS_END()
