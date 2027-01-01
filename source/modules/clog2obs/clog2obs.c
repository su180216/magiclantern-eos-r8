/* clog2obs v2 - R8 1.5.0 pure read-only CLog curve chain observer.
 * Zero writes to Canon RAM/MMIO/properties/NVRAM. No MMIO reads.
 * Exports ONLY on explicit menu click and never while recording.
 */

#include <module.h>
#include <dryos.h>
#include <menu.h>
#include <config.h>
#include <shoot.h>
#include <propvalues.h>
#include <stdio.h>
#include <string.h>
#include <fio-ml.h>
#include <console.h>

#define OBS_MAGIC       0x424F3243u
#define OBS_VERSION     3u
#define POOL_PTR_ARRAY  0x00144CF8u
#define POOL_SLOTS      8
#define JOB_FLAGS_OFF   0x414u
#define POOL_SUB_BASE   0x19Cu
#define POOL_SUB_STRIDE 0x64u
#define NUM_SUBS        5
#define SUB_WORDS       25
#define MAX_SNAPS       8
#define MAX_ACTIVE_DUMP 4
#define OBS_LOG_PATH    "ML/LOGS/CLOG2OBS.BIN"
#define GAMMA_WORD_IDX  10u

typedef struct {
    uint32_t magic;
    uint32_t seq;
    uint32_t poll_count;
    uint32_t rec_state;
    uint32_t obj_238A0;
    uint32_t ctx_A0;
    uint32_t P_88;
    uint32_t tone_AC;
    uint32_t tone_P15D0;
    uint32_t valid_flags;
    uint32_t slot_ptr[POOL_SLOTS];
    uint32_t slot_flags[POOL_SLOTS];
    uint32_t slot_gamma[POOL_SLOTS][NUM_SUBS];
    uint32_t active_cnt;
    uint32_t active_idx[POOL_SLOTS];
    uint32_t dumped_jobs;
    uint32_t job_hdr[MAX_ACTIVE_DUMP][16];
    uint32_t sub_blocks[MAX_ACTIVE_DUMP][NUM_SUBS][SUB_WORDS];
    uint32_t tone_AC_dump[256];
    uint32_t tone_P15D0_dump[256];
    uint32_t lowram_78EC[16];
    uint32_t lowram_7924[64];
    uint32_t lowram_7A34[64];
    /* v2 extensions: direct Lucky 512-entry table fed to MP4 develop chain */
    uint32_t lut_mgr_base;          /* rd32(0x1846C) */
    uint32_t lut512_ptr;            /* lut_mgr_base + 0x3E129C */
    uint32_t lut512_valid;          /* 1 if full 512 words captured */
    uint32_t lut512_sum;            /* sum of all 512 entries */
    uint32_t lut512_first8[8];
    uint32_t lut512_last8[8];
    uint32_t lut512_table[512];
    uint32_t clog3_reg_ptr;         /* rd32(0x8EB8) */
    uint32_t clog3_reg[8];          /* first 8 words of CLog3 reg struct */
    uint32_t dev_job_ptr;           /* rd32(rd32(0x2385C+0x44)+0xA0) guarded */
    uint32_t dev_job_1C;            /* [dev_job + 0x1C] */
    uint32_t dev_job_198;           /* [dev_job + 0x180 + 0x18] */
    uint32_t dev_job_1C_lut[512];
    uint32_t dev_job_198_lut[512];
    /* v3 additions: full 2048B candidate curve tables from high-RAM (0x4xxxxxxx) */
    uint32_t sub0_p14_ptr;
    uint32_t sub0_p1C_ptr;
    uint32_t full_tone_AC_2048[512];
    uint32_t full_tone_P15D0_2048[512];
    uint32_t full_dev_1C_2048[512];
    uint32_t sub0_p14_2048[512];
    uint32_t sub0_p1C_2048[512];
} snap_t;

typedef struct {
    char tag[4];
    uint32_t version;
    uint32_t count;
    uint32_t snap_bytes;
} bin_hdr_t;

static CONFIG_INT("clog2obs.enabled", obs_enabled, 0);
static snap_t obs_storage[MAX_SNAPS];

static volatile int obs_task_run;
static volatile int obs_task_created;
static volatile int obs_manual_req;
static volatile int obs_clear_req;
static volatile uint32_t obs_count;
static volatile uint32_t obs_write_idx;
static volatile uint32_t obs_done_req_id;

static uint32_t obs_poll_ticks;
static uint32_t obs_prev_sig;

static uint32_t rd32(uint32_t addr)
{
    return *(volatile uint32_t *)(uintptr_t)addr;
}

static int ram_range_ok(uint32_t a, uint32_t bytes)
{
    uint64_t end = (uint64_t)a + (uint64_t)bytes;
    if (a & 3u) return 0;
    if (a >= 0x00010000u && end <= 0x20000000ULL) return 1;
    if (a >= 0x40000000u && end <= 0x60000000ULL) return 1;
    if (a >= 0xE0000000u && end <= 0xE3000000ULL) return 1;
    return 0;
}

static int ram_ptr_ok(uint32_t a)
{
    return ram_range_ok(a, 4u);
}

static void copy_words(uint32_t *dst, uint32_t src, uint32_t n)
{
    uint32_t i;
    if (!ram_range_ok(src, n * 4u)) return;
    for (i = 0; i < n; i++)
        dst[i] = rd32(src + i * 4u);
}

static uint32_t pool_sig(uint32_t *out_cnt)
{
    uint32_t i, k, cnt = 0;
    uint32_t sig = 2166136261u;
    for (i = 0; i < POOL_SLOTS; i++)
    {
        uint32_t slot = rd32(POOL_PTR_ARRAY + i * 4u);
        uint32_t flags = 0;
        if (ram_ptr_ok(slot)) flags = rd32(slot + JOB_FLAGS_OFF);
        if (flags & 1u)
        {
            cnt++;
            for (k = 0; k < NUM_SUBS; k++)
            {
                uint32_t v = rd32(slot + POOL_SUB_BASE + k * POOL_SUB_STRIDE + GAMMA_WORD_IDX * 4u);
                sig ^= v + 0x100u;
                sig *= 16777619u;
            }
        }
    }
    /* Fold in LUT base pointer and Log3 reg block so CLog switching also triggers capture */
    {
        uint32_t lb = rd32(0x1846Cu);
        uint32_t cr = rd32(0x8EB8u);
        sig ^= lb; sig *= 16777619u;
        sig ^= cr; sig *= 16777619u;
        if (ram_ptr_ok(cr))
        {
            for (k = 0; k < 4; k++) { sig ^= rd32(cr + k*4u); sig *= 16777619u; }
        }
    }
    sig ^= cnt * 0x12345u;
    *out_cnt = cnt;
    return sig;
}

static void take_snapshot_in_task(uint32_t *seq_io)
{
    uint32_t widx = obs_write_idx;
    uint32_t di, j, k, o, i;
    snap_t *s = &obs_storage[widx];
    uint32_t obj, ctx, p88, tone_ac, tone_p;
    uint32_t jbase, lb, lptr, sum = 0;

    memset(s, 0, sizeof(*s));
    s->magic = OBS_MAGIC;
    s->seq = (*seq_io) + 1u;
    s->poll_count = obs_poll_ticks;
    s->rec_state = RECORDING ? 1u : 0u;

    obj = rd32(0x238A0u);
    s->obj_238A0 = obj;
    ctx = ram_ptr_ok(obj) ? rd32(obj + 0xA0u) : 0;
    p88 = ram_ptr_ok(obj) ? rd32(obj + 0x88u) : 0;
    tone_ac = ram_ptr_ok(ctx) ? rd32(ctx + 0xACu) : 0;
    tone_p = ram_ptr_ok(p88) ? (p88 + 0x15D0u) : 0;

    s->ctx_A0 = ctx;
    s->P_88 = p88;
    s->tone_AC = tone_ac;
    s->tone_P15D0 = tone_p;
    if (ram_ptr_ok(ctx)) s->valid_flags |= 1u;
    if (ram_ptr_ok(p88)) s->valid_flags |= 2u;
    if (ram_ptr_ok(tone_ac)) s->valid_flags |= 4u;

    s->active_cnt = 0;
    for (i = 0; i < POOL_SLOTS; i++)
    {
        uint32_t slot = rd32(POOL_PTR_ARRAY + i * 4u);
        uint32_t flags = 0;
        s->slot_ptr[i] = slot;
        if (!ram_ptr_ok(slot)) continue;
        flags = rd32(slot + JOB_FLAGS_OFF);
        s->slot_flags[i] = flags;
        for (k = 0; k < NUM_SUBS; k++)
            s->slot_gamma[i][k] = rd32(slot + POOL_SUB_BASE + k * POOL_SUB_STRIDE + GAMMA_WORD_IDX * 4u);
        if (flags & 1u)
        {
            s->active_idx[s->active_cnt] = i;
            s->active_cnt++;
        }
    }

    di = (s->active_cnt < MAX_ACTIVE_DUMP) ? s->active_cnt : MAX_ACTIVE_DUMP;
    s->dumped_jobs = di;
    for (j = 0; j < di; j++)
    {
        uint32_t idx = s->active_idx[j];
        jbase = s->slot_ptr[idx];
        copy_words(s->job_hdr[j], jbase, 16u);
        for (k = 0; k < NUM_SUBS; k++)
            copy_words(s->sub_blocks[j][k], jbase + POOL_SUB_BASE + k * POOL_SUB_STRIDE, SUB_WORDS);
    }

    copy_words(s->tone_AC_dump, tone_ac, 256u);
    copy_words(s->tone_P15D0_dump, tone_p, 256u);

    for (o = 0; o < 16u; o++) s->lowram_78EC[o] = rd32(0x78ECu + o * 4u);
    copy_words(s->lowram_7924, 0x7924u, 64u);
    copy_words(s->lowram_7A34, 0x7A34u, 64u);

    /* v2: MP4 develop direct 512-entry Lucky LUT */
    lb = rd32(0x1846Cu);
    s->lut_mgr_base = lb;
    lptr = lb + 0x3E129Cu;
    s->lut512_ptr = lptr;
    if (ram_ptr_ok(lb) && ram_ptr_ok(lptr) && (((uint64_t)lptr + 2048ULL < 0x20000000ULL) || ((uint64_t)lptr >= 0xE0000000ULL && (uint64_t)lptr + 2048ULL < 0xE3000000ULL)))
    {
        copy_words(s->lut512_table, lptr, 512u);
        for (i = 0; i < 512u; i++) sum += s->lut512_table[i];
        s->lut512_sum = sum;
        s->lut512_valid = 1u;
        for (i = 0; i < 8u; i++)
        {
            s->lut512_first8[i] = s->lut512_table[i];
            s->lut512_last8[i] = s->lut512_table[512u - 8u + i];
        }
    }

    s->clog3_reg_ptr = rd32(0x8EB8u);
    copy_words(s->clog3_reg, s->clog3_reg_ptr, 8u);

    {
        uint32_t g44 = rd32(0x2385Cu + 0x44u);
        uint32_t dj = ram_ptr_ok(g44) ? rd32(g44 + 0xA0u) : 0;
        s->dev_job_ptr = dj;
        if (ram_ptr_ok(dj))
        {
            s->dev_job_1C = rd32(dj + 0x1Cu);
            s->dev_job_198 = rd32(dj + 0x198u);
            copy_words(s->dev_job_1C_lut, s->dev_job_1C, 512u);
            copy_words(s->dev_job_198_lut, s->dev_job_198, 512u);
        }
    }

    /* v3: full 2048B dumps from fixed ram_ptr_ok + sub[0]+0x14 / +0x1C pointers */
    copy_words(s->full_tone_AC_2048, tone_ac, 512u);
    copy_words(s->full_tone_P15D0_2048, tone_p, 512u);
    copy_words(s->full_dev_1C_2048, s->dev_job_1C, 512u);
    s->sub0_p14_ptr = 0;
    s->sub0_p1C_ptr = 0;
    if (s->active_cnt > 0)
    {
        uint32_t s0base = s->slot_ptr[s->active_idx[0]] + POOL_SUB_BASE;
        if (ram_ptr_ok(s0base))
        {
            s->sub0_p14_ptr = rd32(s0base + 0x14u);
            s->sub0_p1C_ptr = rd32(s0base + 0x1Cu);
            copy_words(s->sub0_p14_2048, s->sub0_p14_ptr, 512u);
            copy_words(s->sub0_p1C_2048, s->sub0_p1C_ptr, 512u);
        }
    }

    obs_write_idx = (widx + 1u) % MAX_SNAPS;
    if (obs_count < MAX_SNAPS) obs_count = obs_count + 1u;
    *seq_io = s->seq;
}

static void obs_task_main(void)
{
    uint32_t last_seq = 0;
    uint32_t last_auto_poll = 0;
    uint32_t prev_rec = 0;

    for (;;)
    {
        msleep(200);
        if (!obs_task_run) break;
        obs_poll_ticks++;

        if (obs_clear_req)
        {
            obs_count = 0;
            obs_write_idx = 0;
            obs_clear_req = 0;
            last_auto_poll = obs_poll_ticks;
        }

        if (obs_enabled || obs_manual_req)
        {
            uint32_t cnt = 0;
            uint32_t sig = pool_sig(&cnt);
            uint32_t cur_rec = RECORDING ? 1u : 0u;
            int changed = (sig != obs_prev_sig) || (cur_rec != prev_rec);

            if (obs_manual_req || (obs_enabled && changed &&
                                   ((obs_poll_ticks - last_auto_poll) >= 10u || cur_rec != prev_rec)))
            {
                take_snapshot_in_task(&last_seq);
                obs_prev_sig = sig;
                prev_rec = cur_rec;
                last_auto_poll = obs_poll_ticks;
                if (obs_manual_req)
                {
                    obs_manual_req = 0;
                    obs_done_req_id++;
                }
            }
        }
    }
}

static MENU_SELECT_FUNC(clog2obs_manual_snap)
{
    uint32_t before = obs_done_req_id;
    int i;
    obs_manual_req = 1;
    for (i = 0; i < 30; i++)
    {
        msleep(100);
        if (obs_done_req_id != before) break;
    }
    if (obs_done_req_id == before)
    {
        NotifyBox(2500, "抓取超时：后台任务未响应");
        return;
    }
    {
        uint32_t widx = (obs_write_idx + MAX_SNAPS - 1u) % MAX_SNAPS;
        snap_t *s = &obs_storage[widx];
        uint32_t first = s->active_cnt ? s->active_idx[0] : 0;
        NotifyBox(6500, "已存快照:%d个 (录像中:%d)\nGamma槽:%d/%d/%d/%d/%d\n512级表地址:%x 有效:%d\n表值[0/255/511]=%d/%d/%d",
                  (int)obs_count, (int)(s->rec_state & 1u),
                  (int)s->slot_gamma[first][0], (int)s->slot_gamma[first][1],
                  (int)s->slot_gamma[first][2], (int)s->slot_gamma[first][3],
                  (int)s->slot_gamma[first][4],
                  (int)s->lut512_ptr, (int)s->lut512_valid,
                  (int)s->lut512_table[0], (int)s->lut512_table[255], (int)s->lut512_table[511]);
    }
}

static MENU_SELECT_FUNC(clog2obs_clear_snaps)
{
    obs_clear_req = 1;
    msleep(400);
    NotifyBox(2000, "已清空内存中的观测快照");
}

static MENU_SELECT_FUNC(clog2obs_export_sd)
{
    FILE *f;
    FILE *tf;
    char path[64];
    uint32_t idx = 1, tries = 0;
    bin_hdr_t h;
    uint32_t i, written = 0;
    int start;

    if (RECORDING)
    {
        NotifyBox(2500, "请先停止录像，再导出到SD卡");
        return;
    }
    if (!obs_count)
    {
        NotifyBox(2500, "暂无快照，请先点抓取快照");
        return;
    }

    /* Never overwrite an existing file: prevents exFAT duplicate directory entries. */
    for (tries = 0; tries < 900; tries++)
    {
        snprintf(path, sizeof(path), "ML/LOGS/C2OBS_%03d.BIN", (int)idx);
        tf = FIO_OpenFile(path, O_RDONLY);
        if (!tf) break;
        FIO_CloseFile(tf);
        idx++;
    }
    f = FIO_CreateFile(path);
    if (!f)
    {
        NotifyBox(3000, "无法创建文件:\n%s", path);
        return;
    }

    h.tag[0] = 'C'; h.tag[1] = '2'; h.tag[2] = 'O'; h.tag[3] = 'B';
    h.version = OBS_VERSION;
    h.count = obs_count;
    h.snap_bytes = (uint32_t)sizeof(snap_t);
    written = (uint32_t)FIO_WriteFile(f, &h, (uint32_t)sizeof(h));

    start = (int)obs_write_idx - (int)obs_count;
    for (i = 0; i < obs_count; i++)
    {
        int pos = start + (int)i + MAX_SNAPS * 2;
        uint32_t rpos = (uint32_t)(pos % (int)MAX_SNAPS);
        uint32_t n = (uint32_t)FIO_WriteFile(f, &obs_storage[rpos], (uint32_t)sizeof(snap_t));
        if (n != (uint32_t)sizeof(snap_t)) break;
        written += n;
    }
    FIO_CloseFile(f);
    NotifyBox(6000, "已导出%d/%d个快照\n文件:%s",
              (int)(written / (uint32_t)sizeof(snap_t)), (int)obs_count, path);
}

static MENU_UPDATE_FUNC(clog2obs_main_update)
{
    if (obs_enabled) MENU_SET_VALUE("ON (%d)", (int)obs_count);
    else MENU_SET_VALUE("OFF (%d)", (int)obs_count);
    if (!obs_task_created)
        MENU_SET_WARNING(MENU_WARN_NOT_WORKING, "Observer task failed to start");
}

static MENU_SELECT_FUNC(clog2obs_main_select)
{
    if (!obs_task_created)
    {
        NotifyBox(2500, "观测后台任务未运行");
        return;
    }
    obs_enabled = obs_enabled ? 0 : 1;
    obs_prev_sig = 0;
}

static struct menu_entry clog2obs_menu_children[] =
{
    {
        .name    = "Obs Auto Capture",
        .priv    = &obs_enabled,
        .max     = 1,
        .select  = clog2obs_main_select,
        .update  = clog2obs_main_update,
        .help    = "Read-only auto capture: saves RAM snapshot when CLog gamma or curve parameters change. Never writes Canon RAM or SD automatically.",
        .help2   = "Turn ON before switching Canon Log modes. Turn OFF after testing. Does nothing to picture or recording.",
    },
    {
        .name    = "Obs Grab Snapshot",
        .select  = clog2obs_manual_snap,
        .help    = "Grab one full read-only snapshot right now and show Gamma values and the active 512-entry curve table address.",
        .help2   = "Click once in normal movie, once in CLog1, once in CLog3 (can be done while recording; file export requires stopping first).",
    },
    {
        .name    = "Obs Export to SD",
        .select  = clog2obs_export_sd,
        .help    = "Write all captured RAM snapshots to ML/LOGS/CLOG2OBS.BIN. Refused during recording.",
        .help2   = "Exports to a single log file only. Never touches video or photo files.",
    },
    {
        .name    = "Obs Clear Snaps",
        .select  = clog2obs_clear_snaps,
        .help    = "Clear snapshots stored inside this module's own RAM buffer.",
        .help2   = "Does not affect camera settings or buffers.",
    },
    MENU_EOL
};

static struct menu_entry clog2obs_root_menu[] =
{
    {
        .name     = "CLog2 Observer",
        .select   = menu_open_submenu,
        .children = clog2obs_menu_children,
        .help     = "Read-only CLog curve chain observer (diagnostic only, does not add CLog2).",
        .help2    = "Zero Canon memory/property writes. Used to capture real CLog1/CLog3 512-entry curve tables before building native CLog2.",
    }
};

static unsigned int clog2obs_init(void)
{
    uint32_t h;
    menu_add("Movie", clog2obs_root_menu, COUNT(clog2obs_root_menu));
    obs_task_run = 1;
    h = (uint32_t)task_create("clog2obs", 0x1c, 0x4000, obs_task_main, 0);
    obs_task_created = (h != 0u) ? 1 : 0;
    return 0;
}

static unsigned int clog2obs_deinit(void)
{
    obs_task_run = 0;
    obs_enabled = 0;
    return 0;
}

MODULE_INFO_START()
    MODULE_INIT(clog2obs_init)
    MODULE_DEINIT(clog2obs_deinit)
MODULE_INFO_END()

MODULE_CONFIGS_START()
    MODULE_CONFIG(obs_enabled)
MODULE_CONFIGS_END()
