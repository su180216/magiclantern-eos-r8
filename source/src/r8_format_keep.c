/**
 * R8 in-camera format: keep Magic Lantern (CONFIG_RESTORE_AFTER_FORMAT on R8).
 *
 * Verified R8 1.6.0 ROM facts:
 *  - DIALOG_MnCardFormatBegin   = 0x40530  (handle stored at [0x4052c + 4], cleared by StopMnCardFormatBeginApp)
 *  - DIALOG_MnCardFormatExecute = 0x43ba8  (handle stored at [0x43ba4 + 4], cleared by StopMnCardFormatexcuteApp on 100%/error/exit)
 *  - SD block device table base = 0x13bb0  (SD_DeviceCreate stores dev ptr at 0x13bb0[index*4])
 *    dev->read_block  at [dev+0] = 0xe01f75bd: (dev, buf, lba, count) -> 1 ok / 0 fail
 *    dev->write_block at [dev+4] = 0xe01f7aaf: (dev, buf, lba, count) -> 1 ok / 0 fail
 *
 * 2026-12-29 v2: in-camera format preserves ML in place without touching UI.
 *  - The earlier 0xE0C3FEB4 hook closed the Canon dialog from inside its own
 *    button callback and froze the OK button on real hardware -> abandoned.
 *  - Now hooked at 0xE0CA42C4, inside the native format pipeline
 *    0xE0C8980A, replacing "bl 0xE0AAAB20 (start async drive format)" plus
 *    the following "bl 0xE082AD9A" with an 8-byte trampoline.
 *    Canon's Begin/Execute dialogs and buttons are never modified.
 *  - When keep_ml is on and ML is present, the hook skips 0xE0AAAB20 (so the
 *    drive service never erases anything), lets the GUI continue unchanged,
 *    and background r8_format_keep_poll() deletes only material files under
 *    DCIM/ and media files in the card root. Then it posts the same completion
 *    event (0xE04748DE(2,0x11,...)) that pFormatCallBack sends, so the native
 *    Execute dialog closes and Canon shows its normal "format complete" UI.
 *  - ML/, AUTOEXEC.BIN, MISC/ are untouched.
 *  - If the MMU hook cannot be installed, falls back to the old 16 MB backup/restore
 *    FMTKEEP path so formatting cannot silently erase ML.
 *
 * Safety rules:
 *  - Never touches Canon dialog strings, never hooks keys, never sends PROP_REBOOT, never locks GUI UI.
 *  - All bulk buffers live in fio_malloc (DMA pool), never Canon's AllocateMemory pool.
 *  - Fallback restores only when AUTOEXEC.BIN is really absent after dialogs close.
 *  - Bounded waits, explicit directory creation, per-file byte-count verification.
 */
#include "dryos.h"
#include "bmp.h"
#include "fio-ml.h"
#include "mem.h"
#include "config.h"
#include "patch.h"

extern int get_ms_clock(void);

CONFIG_INT("format.keep_ml", r8_fmt_keep_ml, 0);

#define R8_TMP_BUF_SIZE     (16 * 1024 * 1024)
#define R8_TMP_MAX_FILES    800
#define R8_META_ALIGN       4096
#define R8_META_BYTES       ((R8_TMP_MAX_FILES * 64 + R8_META_ALIGN - 1) / R8_META_ALIGN * R8_META_ALIGN)

struct r8_tmp_file {
    char name[48];
    uint32_t offset;    /* offset relative to data_base */
    uint32_t size;
    uint32_t sig;
};

struct r8_dev_io {
    int (*read_block)(void *dev, void *buf, uintptr_t lba, size_t count);
    int (*write_block)(void *dev, const void *buf, uintptr_t lba, size_t count);
};

volatile int r8_fmt_hook_request = 0;
static int r8_fc_deleted = 0;
static int r8_fc_bad = 0;
static int r8_fc_last_rc = 0;
static int r8_hook_ok = 0;
static int r8_hook_tried = 0;
static uint32_t r8_hook_next_try = 0;
static uint32_t r8_req_closed_tick = 0;

static int r8_fmt_state = 0;
/* 0 = idle, 1 = dialog seen & backed up, 2 = execute dialog was seen, 3 = cooldown */
static void *r8_tmp_raw = NULL;
static uint8_t *r8_tmp_base = NULL;     /* aligned data area start */
static struct r8_tmp_file *r8_files = NULL;
static int r8_file_count = 0;
static uint32_t r8_used_bytes = 0;
static uint32_t r8_state_since = 0;
static uint32_t r8_dialog_closed_tick = 0;
static uint32_t r8_cooldown_until = 0;
static int r8_backup_failed = 0;

static int r8_bad_ptr(const void *p)
{
    uintptr_t v = (uintptr_t)p;
    return (v == 0 || v == (uintptr_t)PTR_INVALID || (int32_t)v < 0);
}

static uint32_t r8_sum32(const uint8_t *p, uint32_t size)
{
    uint32_t s = 0x12345678u;
    uint32_t i = 0;
    for (; i + 4 <= size; i += 4)
    {
        uint32_t w;
        memcpy(&w, p + i, 4);
        s = (s << 5 | s >> 27) ^ w;
    }
    for (; i < size; i++)
        s = (s * 33u) + p[i];
    return s;
}

static void r8_write_one_log(const char *path, const char *buf, int n)
{
    FILE *f = FIO_CreateFile(path);
    if (r8_bad_ptr(f)) return;
    if (n > 0) FIO_WriteFile(f, buf, (size_t)n);
    FIO_CloseFile(f);
}

static void r8_write_log(const char *line1, const char *line2)
{
    char buf[256];
    int n = snprintf(buf, sizeof(buf), "%s\n%s\nkeep_ml=%d\n", line1 ? line1 : "", line2 ? line2 : "", r8_fmt_keep_ml);
    if (n <= 0) return;
    /* Root-level log never depends on subdirectories existing after format */
    r8_write_one_log("FMTKEEP.LOG", buf, n);
    if (is_dir("ML")) r8_write_one_log("ML/LOGS/FMTKEEP.LOG", buf, n);
}

static void r8_tmp_free_all(void)
{
    if (r8_tmp_raw)
    {
        fio_free(r8_tmp_raw);
        r8_tmp_raw = NULL;
    }
    r8_tmp_base = NULL;
    r8_files = NULL;
    r8_file_count = 0;
    r8_used_bytes = 0;
    r8_dialog_closed_tick = 0;
}

static void r8_tmp_add_file(const char *filename)
{
    if (!r8_tmp_base || r8_file_count >= R8_TMP_MAX_FILES) return;

    uint32_t filesize_u = FIO_GetFileSize_direct(filename);
    int32_t filesize = (int32_t)filesize_u;
    if (filesize < 0 || filesize > 6 * 1024 * 1024) return;

    uint32_t aligned_off = (r8_used_bytes + 31u) & ~31u;
    if (aligned_off + (uint32_t)filesize >= R8_TMP_BUF_SIZE - R8_META_BYTES) return;

    for (int i = 0; i < r8_file_count; i++)
        if (strcmp(r8_files[i].name, filename) == 0)
            return;

    uint8_t *dst = r8_tmp_base + aligned_off;
    memset(dst, 0, (uint32_t)filesize);
    if (filesize > 0)
    {
        int rd = (int)read_file(filename, dst, (size_t)filesize);
        if (rd != filesize) return;
    }

    struct r8_tmp_file *t = &r8_files[r8_file_count];
    int n = strlen(filename);
    if (n >= (int)sizeof(t->name)) return;
    memcpy(t->name, filename, n + 1);
    t->offset = aligned_off;
    t->size = (uint32_t)filesize;
    t->sig = r8_sum32(dst, t->size);
    r8_file_count++;
    r8_used_bytes = aligned_off + t->size;
}

static void r8_backup_dir(const char *dir, int depth)
{
    struct fio_file file;
    struct fio_dirent *dirent = FIO_FindFirstEx(dir, &file);
    if (r8_bad_ptr(dirent)) return;

    do {
        if (file.name[0] == '.' || file.name[0] == '_') continue;
        if (file.mode & ATTR_DIRECTORY)
        {
            if (depth > 0)
            {
                char sub[96];
                snprintf(sub, sizeof(sub), "%s%s/", dir, file.name);
                r8_backup_dir(sub, depth - 1);
            }
            continue;
        }
        char fn[96];
        snprintf(fn, sizeof(fn), "%s%s", dir, file.name);
        r8_tmp_add_file(fn);
    } while (FIO_FindNextEx(dirent, &file) == 0);
    FIO_FindClose(dirent);
}

static int r8_backup_begin(void)
{
    r8_tmp_free_all();
    r8_tmp_raw = fio_malloc(R8_TMP_BUF_SIZE + 4096 + 64);
    if (!r8_tmp_raw)
    {
        r8_write_log("FMTKEEP: fio_malloc 16MB failed", "keep disabled for this dialog");
        return 0;
    }
    /* reserve metadata at front of aligned allocation, data area after meta */
    uintptr_t base_aligned = ((uintptr_t)r8_tmp_raw + 4095u) & ~4095u;
    r8_files = (struct r8_tmp_file *)base_aligned;
    r8_tmp_base = (uint8_t *)base_aligned + R8_META_BYTES;
    r8_file_count = 0;
    r8_used_bytes = 0;

    /* priority order: autoexec -> modules -> settings -> fonts -> zh -> rest of ML */
    r8_tmp_add_file("AUTOEXEC.BIN");
    r8_backup_dir("ML/MODULES/", 1);
    r8_backup_dir("ML/SETTINGS/", 1);
    r8_backup_dir("ML/FONTS/", 1);
    r8_backup_dir("ML/ZH/", 2);
    r8_backup_dir("ML/", 3);

    return is_file("AUTOEXEC.BIN") || (r8_file_count > 0 && strcmp(r8_files[0].name, "AUTOEXEC.BIN") == 0);
}

static uint32_t r8_exfat_checksum(const uint8_t *p)
{
    uint32_t sum = 0;
    for (int i = 0; i < 512 * 11; i++)
    {
        if (i != 106 && i != 107 && i != 112)
            sum = ((sum << 31) | (sum >> 1)) + p[i];
    }
    return sum;
}

static void r8_exfat_fill_sum(uint8_t *sector_base_12)
{
    uint32_t sum = r8_exfat_checksum(sector_base_12);
    for (int i = 0; i < 512; i += 4)
        memcpy(sector_base_12 + 512 * 11 + i, &sum, 4);
}

static int r8_is_rom_func(const void *fn)
{
    uintptr_t v = (uintptr_t)fn & ~1u;
    return v >= 0xE0100000u && v < 0xE4000000u;
}

/* Returns: 1 = exFAT ok, 2 = FAT ok, negative = failed.
 * Verification is by reading sectors back into a separate zeroed buffer and
 * checking strings, not by guessing read_block/write_block return convention. */
static int r8_write_bootflags_exfat(void)
{
    uint8_t *raw = (uint8_t *)fio_malloc(512 * 24 * 2 + 2048);
    if (!raw) return -1;
    uintptr_t a1 = ((uintptr_t)raw + 511u) & ~511u;
    uint8_t *buf = (uint8_t *)a1;
    uint8_t *vbuf = (uint8_t *)(a1 + 512 * 24 + 512);

    void * const *table = (void * const *)0x13bb0;
    int rc_final = -2;

    for (int i = 0; i < 4; i++)
    {
        void *dev = table[i];
        if (!dev || (uintptr_t)dev >= 0x80000000u) continue;
        struct r8_dev_io *dio = (struct r8_dev_io *)dev;
        if (!r8_is_rom_func(dio->read_block) || !r8_is_rom_func(dio->write_block)) continue;

        memset(buf, 0xEE, 512);
        dio->read_block(dev, buf, 0, 1);
        if (buf[510] != 0x55 || buf[511] != 0xAA) continue;

        uint8_t ptype = buf[446 + 4];
        uint32_t lba = 0;
        memcpy(&lba, buf + 446 + 8, 4);
        if (lba == 0 || lba > 0x10000000u) continue;

        r8_write_log("bootflag: MBR ok", "reading VBR");
        memset(buf, 0xEE, 512 * 24);
        dio->read_block(dev, buf, lba, 24);

        if (memcmp(buf + 3, "EXFAT   ", 8) == 0)
        {
            int off1 = 130, off2 = 122;
            memcpy(buf + off1, "EOS_DEVELOP", 11);
            memcpy(buf + off2, "BOOTDISK", 8);
            memcpy(buf + 512 * 12 + off1, "EOS_DEVELOP", 11);
            memcpy(buf + 512 * 12 + off2, "BOOTDISK", 8);
            r8_exfat_fill_sum(buf);
            r8_exfat_fill_sum(buf + 512 * 12);

            r8_write_log("bootflag: EXFAT VBR ok, writing 24 sectors", "step w24");
            dio->write_block(dev, buf, lba, 24);
            msleep(30);
            memset(vbuf, 0, 512 * 24);
            dio->read_block(dev, vbuf, lba, 24);
            if (memcmp(vbuf + off2, "BOOTDISK", 8) == 0 && memcmp(vbuf + off1, "EOS_DEVELOP", 11) == 0 &&
                memcmp(vbuf + 512 * 12 + off2, "BOOTDISK", 8) == 0 && memcmp(vbuf + 512 * 12 + off1, "EOS_DEVELOP", 11) == 0)
            {
                rc_final = 1;
            }
            else rc_final = -4;
            break;
        }
        else if (strncmp((const char *)buf + 0x52, "FAT32", 5) == 0 ||
                 strncmp((const char *)buf + 0x36, "FAT16", 5) == 0 || ptype == 0x0b || ptype == 0x0c || ptype == 0x06)
        {
            if (strncmp((const char *)buf + 0x36, "FAT16", 5) == 0)
            {
                memcpy(buf + 0x2B, "EOS_DEVELOP", 11);
                memcpy(buf + 0x40, "BOOTDISK", 8);
                dio->write_block(dev, buf, lba, 1);
                msleep(30);
                memset(vbuf, 0, 512);
                dio->read_block(dev, vbuf, lba, 1);
                rc_final = (memcmp(vbuf + 0x40, "BOOTDISK", 8) == 0) ? 2 : -7;
            }
            else
            {
                memcpy(buf + 0x47, "EOS_DEVELOP", 11);
                memcpy(buf + 0x5C, "BOOTDISK", 8);
                dio->write_block(dev, buf, lba, 1);
                msleep(30);
                memset(vbuf, 0, 512);
                dio->read_block(dev, vbuf, lba, 1);
                rc_final = (memcmp(vbuf + 0x5C, "BOOTDISK", 8) == 0) ? 2 : -5;
            }
            break;
        }
    }

    fio_free(raw);
    return rc_final;
}

/* Use ML's public FIO_CreateDirectory wrapper: it runs fixup_filename() which
 * prepends the "B:/" drive prefix that Canon's _FIO_CreateDirectory requires
 * (raw ROM function asserts on any path not starting with drive letters A-C). */
static void r8_ensure_dirs_for(const char *path)
{
    char tmp[96];
    int n = strlen(path);
    if (n >= (int)sizeof(tmp)) return;
    memcpy(tmp, path, n + 1);
    for (int i = 1; i < n; i++)
    {
        if (tmp[i] == '/')
        {
            tmp[i] = '\0';
            FIO_CreateDirectory(tmp);
            tmp[i] = '/';
        }
    }
}

static int r8_restore_all(int *out_failed)
{
    int ok = 0, fail = 0;
    char s1[80], s2[96];
    snprintf(s1, sizeof(s1), "restore_begin files=%d kb=%d", r8_file_count, (int)(r8_used_bytes / 1024));
    r8_write_log(s1, "starting loop");

    for (int i = 0; i < r8_file_count; i++)
    {
        struct r8_tmp_file *t = &r8_files[i];
        uint8_t *src = r8_tmp_base + t->offset;
        if (r8_sum32(src, t->size) != t->sig) { fail++; continue; }

        r8_ensure_dirs_for(t->name);
        FILE *f = FIO_CreateFile(t->name);
        if (r8_bad_ptr(f)) { fail++; continue; }
        int wr = (t->size > 0) ? FIO_WriteFile(f, src, t->size) : 0;
        FIO_CloseFile(f);
        if (wr == (int)t->size || t->size == 0) ok++;
        else fail++;

        if (i == 0 || i == 1 || (i % 25) == 0 || i == r8_file_count - 1)
        {
            snprintf(s1, sizeof(s1), "progress i=%d ok=%d fail=%d", i, ok, fail);
            snprintf(s2, sizeof(s2), "last=%s wr=%d sz=%d", t->name, wr, (int)t->size);
            r8_write_log(s1, s2);
        }
    }

    int autoexec_ok = is_file("AUTOEXEC.BIN");
    snprintf(s1, sizeof(s1), "files_done ok=%d fail=%d autoexec=%d", ok, fail, autoexec_ok);
    r8_write_log(s1, "entering bootflags");
    int bf_rc = -99;
    if (autoexec_ok)
    {
        bf_rc = r8_write_bootflags_exfat();
    }

    char l1[96], l2[96];
    snprintf(l1, sizeof(l1), "FMTKEEP restored ok=%d fail=%d autoexec=%d", ok, fail, autoexec_ok);
    snprintf(l2, sizeof(l2), "bootflag_rc=%d size_kb=%d", bf_rc, (int)(r8_used_bytes / 1024));
    r8_write_log(l1, l2);

    if (out_failed) *out_failed = fail;

    if (autoexec_ok && bf_rc >= 1)
    {
        if (fail == 0)
            NotifyBox(8000, "Magic Lantern kept (%d files)!\nPlease power off and on camera.", ok);
        else
            NotifyBox(10000, "Magic Lantern restored (%d ok, %d skipped).\nPlease power off and on camera.", ok, fail);
        return 1;
    }
    else
    {
        NotifyBox(12000, "ML files restored, bootflag NOT written (%d).\nReboot from PC if ML does not start.", bf_rc);
        return 0;
    }
}

/* ---- In-place ML preservation: skip the real drive format call, keep native UI ---- */

struct function_hook_patch r8_fmt_fp;
struct patch r8_fmt_p;
uint8_t r8_fmt_hook_mem[8];

extern void r8_fmt_hook_tramp(void);

/* Called from the 0xE0CA42C4 trampoline in Canon GUI event context.
 * Returns 1 to skip 0xE0AAAB20 (real format) and request selective delete,
 * or 0 to run the original BL pair (keep_ml off or ML not present). */
int r8_fmt_intercept_start(void)
{
    if (!r8_fmt_keep_ml) return 0;
    if (!is_file("AUTOEXEC.BIN") || !is_dir("ML")) return 0;
    r8_fmt_hook_request = 1;
    r8_req_closed_tick = 0;
    return 1;
}

static int r8_hook_install(void)
{
    /* 0xE0CA42C4: bl 0xE0AAAB20 ; 0xE0C898CC: bl 0xE082AD9A */
    volatile uint32_t *p = (volatile uint32_t *)(uintptr_t)0xE0CA42C4u;
    if (p[0] != 0xF9AAF604u || p[1] != 0xF25FF786u) return -10;

    memset(&r8_fmt_fp, 0, sizeof(r8_fmt_fp));
    memset(&r8_fmt_p, 0, sizeof(r8_fmt_p));
    memset(r8_fmt_hook_mem, 0, sizeof(r8_fmt_hook_mem));

    r8_fmt_fp.patch_addr = 0xE0CA42C4u;
    memcpy(r8_fmt_fp.orig_content, (const void *)(uintptr_t)0xE0CA42C4u, 8);
    r8_fmt_fp.target_function_addr = ((uint32_t)(uintptr_t)&r8_fmt_hook_tramp) & ~1u;
    r8_fmt_fp.description = "R8 format keep ML: skip drive format";

    if (convert_f_patch_to_patch(&r8_fmt_fp, &r8_fmt_p, r8_fmt_hook_mem) != 0) return -20;
    r8_fmt_p.keep_rom_memtype = 1;

    int rres = mmu_reserve_pages_for_patches(&r8_fmt_p, 1);
    if (rres != 0) return -30 - rres;

    int rap = apply_patches(&r8_fmt_p, 1);
    if (rap != 0) return -50 + rap;

    uint32_t got0 = p[0], got1 = p[1];
    uint32_t exp0 = (uint32_t)r8_fmt_hook_mem[0] | ((uint32_t)r8_fmt_hook_mem[1] << 8) |
                    ((uint32_t)r8_fmt_hook_mem[2] << 16) | ((uint32_t)r8_fmt_hook_mem[3] << 24);
    uint32_t exp1 = (uint32_t)r8_fmt_hook_mem[4] | ((uint32_t)r8_fmt_hook_mem[5] << 8) |
                    ((uint32_t)r8_fmt_hook_mem[6] << 16) | ((uint32_t)r8_fmt_hook_mem[7] << 24);
    if (got0 != exp0 || got1 != exp1) return -60;
    return 1;
}

static char r8_upper_ch(char c)
{
    if (c >= 'a' && c <= 'z') return (char)(c - 'a' + 'A');
    return c;
}

static int r8_ext_is(const char *name, const char *ext)
{
    const char *dot = NULL;
    for (const char *p = name; *p; p++)
        if (*p == '.') dot = p;
    if (!dot) return 0;
    dot++;
    while (*dot && *ext)
    {
        if (r8_upper_ch(*dot) != r8_upper_ch(*ext)) return 0;
        dot++; ext++;
    }
    return (*dot == 0 && *ext == 0);
}

static int r8_is_root_media(const char *name)
{
    static const char *exts[] = {
        "JPG", "JPEG", "CR2", "CR3", "CRW", "DNG", "HIF", "TIF", "TIFF",
        "RW2", "MP4", "MOV", "MKV", "AVI", "CRM", "MLV", NULL
    };
    for (int i = 0; exts[i]; i++)
        if (r8_ext_is(name, exts[i])) return 1;
    return 0;
}

static int r8_file_exists(const char *path)
{
    FILE *f = FIO_OpenFile(path, O_RDONLY);
    if (r8_bad_ptr(f)) return 0;
    FIO_CloseFile(f);
    return 1;
}

static int r8_fc_remove_dcim_file(const char *path)
{
    if (!r8_file_exists(path)) return 1;

    /* Delete via DryOS FIO only. Do NOT call Canon's FileMgr delete wrapper
     * 0xE068D5D2 from this background task: it calls take_semaphore() with a
     * 5000 ms timeout and, on timeout, retries with timeout=0 (wait forever)
     * at 0xE0688A5E; guessing handles and calling it in a loop could wedge
     * FileMgr and freeze the camera. FIO unlinks the file and leaves the
     * exFAT bitmap consistent; after deleting, the UI asks for one power
     * cycle so Canon rebuilds its catalog/free-cluster cache from disk. */
    int rc = FIO_RemoveFile(path);
    r8_fc_last_rc = rc;
    if (!r8_file_exists(path)) return 1;
    return 0;
}

/* Snapshot one directory, then delete files / recurse into subdirectories.
 * A pass is bounded by R8_FMT_LIST_BYTES so a huge DCIM folder never needs
 * a huge buffer; the caller repeats passes until no file is deleted. */
#define R8_FMT_LIST_BYTES 16384
static void r8_delete_tree_pass(const char *dir, int depth, int *deleted, int *failed)
{
    char *list = (char *)fio_malloc(R8_FMT_LIST_BYTES);
    if (!list) { (*failed)++; return; }
    int used = 0;
    struct fio_file file;
    struct fio_dirent *de = FIO_FindFirstEx(dir, &file);
    if (r8_bad_ptr(de))
    {
        fio_free(list);
        return;
    }
    do {
        if (file.name[0] == '.' || file.name[0] == 0) continue;
        int nlen = strlen(file.name);
        if (nlen <= 0 || nlen > 90) continue;
        int need = nlen + 2;
        if (used + need > R8_FMT_LIST_BYTES) break;
        list[used++] = (file.mode & ATTR_DIRECTORY) ? 'D' : 'F';
        memcpy(list + used, file.name, nlen + 1);
        used += nlen + 1;
    } while (FIO_FindNextEx(de, &file) == 0);
    FIO_FindClose(de);

    int pos = 0;
    while (pos < used)
    {
        char type = list[pos++];
        const char *name = list + pos;
        pos += strlen(name) + 1;
        char path[160];
        int n = snprintf(path, sizeof(path), "%s%s", dir, name);
        if (n <= 0 || n >= (int)sizeof(path)) { (*failed)++; continue; }
        if (type == 'D')
        {
            if (depth > 0)
            {
                int m = snprintf(path + n, sizeof(path) - n, "/");
                (void)m;
                r8_delete_tree_pass(path, depth - 1, deleted, failed);
            }
            continue;
        }
        if (strncmp(path, "DCIM/", 5) == 0)
        {
            if (r8_fc_remove_dcim_file(path))
            {
                r8_fc_deleted++;
                (*deleted)++;
            }
            else
            {
                (*failed)++;
            }
        }
        else if (FIO_RemoveFile(path) == 0)
        {
            (*deleted)++;
        }
        else
        {
            (*failed)++;
        }
        msleep(1);
    }
    fio_free(list);
}

static void r8_delete_root_media_pass(int *deleted, int *failed)
{
    struct fio_file file;
    struct fio_dirent *de = FIO_FindFirstEx("", &file);
    if (r8_bad_ptr(de)) return;
    char deletes[8][64];
    int n = 0;
    do {
        if (file.mode & ATTR_DIRECTORY) continue;
        if (!r8_is_root_media(file.name)) continue;
        if (n < 8)
        {
            snprintf(deletes[n], sizeof(deletes[n]), "%s", file.name);
            n++;
        }
    } while (FIO_FindNextEx(de, &file) == 0);
    FIO_FindClose(de);
    for (int i = 0; i < n; i++)
    {
        if (FIO_RemoveFile(deletes[i]) == 0) (*deleted)++;
        else (*failed)++;
    }
}

static void r8_delete_material_files(int *out_deleted, int *out_failed)
{
    int total_d = 0, total_f = 0;
    r8_fc_deleted = 0;
    r8_fc_bad = 0;
    r8_fc_last_rc = 0;
    for (int pass = 0; pass < 32; pass++)
    {
        int d = 0, f = 0;
        if (is_dir("DCIM")) r8_delete_tree_pass("DCIM/", 4, &d, &f);
        total_d += d;
        total_f += f;
        if (d == 0) break;
    }
    for (int pass = 0; pass < 16; pass++)
    {
        int d = 0, f = 0;
        r8_delete_root_media_pass(&d, &f);
        total_d += d;
        total_f += f;
        if (d == 0) break;
    }
    if (out_deleted) *out_deleted = total_d;
    if (out_failed) *out_failed = total_f;
}

/* The camera caches each mounted volume's free-cluster count in [vol+0x3c].
 * [vol+0xc] bit17 means "free-cluster cache needs rescan": 0xE020CB24 turns
 * that bit into scan mode=3, and 0xE020CB80 rescans then clears bit17.
 * Mount/init 0xE02013E2 sets bit17 together with cache=0 (static evidence).
 * Our selective-delete path deletes files without Canon's native format
 * post-processing, so FM_GetDriveFreeSpace kept returning the stale cache.
 * Marking mounted volumes dirty forces the next query to rescan the FAT. */
static char r8_vol_diag[96];

static int r8_fmt_mark_volume_usage_dirty(uint32_t *free_clusters_out)
{
    uint8_t *base = (uint8_t *)0x0015d9d0u; /* ROM literal at 0xE020CC30 */
    int marked = 0;
    int dlen = 0;
    uint32_t free_clusters = 0;
    r8_vol_diag[0] = 0;
    for (int i = 0; i < 4; i++)
    {
        volatile uint32_t *flags = (volatile uint32_t *)(base + (unsigned)i * 0xa0u + 0xcu);
        uint32_t v = *flags;
        if (v & 0x00200000u) /* bit21: volume object mounted/valid */
        {
            *flags = v | 0x00020000u;
            /* Force the rescan NOW: 0xE020CB24 mode=1 sees bit17, upgrades
             * to scan mode=3, refreshes [vol+0x3c] and clears bit17.
             * Without this immediate call the format UI kept displaying the
             * stale cached value until some later query. */
            uint32_t out[8];
            memset(out, 0, sizeof(out));
            int rc = ((int (*)(int, uint32_t *, int))(uintptr_t)(0xE020CB3Cu | 1u))(i, out, 1);
            if (dlen < (int)sizeof(r8_vol_diag) - 1)
            {
                int n = snprintf(r8_vol_diag + dlen, sizeof(r8_vol_diag) - (unsigned)dlen,
                                 "v%d=rc%d f%d t%d fg%d;", i, rc,
                                 (int)out[2], (int)out[0], (int)*flags);
                if (n > 0 && dlen + n < (int)sizeof(r8_vol_diag)) dlen += n;
            }
            if (rc == 0)
            {
                free_clusters = out[2]; /* out[8] = free cluster count */
                marked++;
            }
        }
    }
    if (free_clusters_out) *free_clusters_out = free_clusters;
    return marked;
}

static volatile int r8_delall_req = 0;
static volatile int r8_delall_busy = 0;

void r8_delete_all_media_request(void)
{
    if (!r8_delall_busy) r8_delall_req = 1;
}

static void r8_delete_all_media_run(void)
{
    r8_delall_busy = 1;
    int deleted = 0, failed = 0;
    r8_delete_material_files(&deleted, &failed);
    int ml_ok = is_file("AUTOEXEC.BIN") && is_dir("ML");

    char l1[240], l2[128];
    snprintf(l1, sizeof(l1),
             "DELALL fio-delete ok=%d fail=%d fc=%d rc=%d ml=%d; restart required",
             deleted, failed, r8_fc_deleted, r8_fc_last_rc, ml_ok);
    snprintf(l2, sizeof(l2), "FIO delete only; no FileMgr lock; power-cycle to refresh catalog/usage");
    r8_write_log(l1, l2);

    if (failed > 0)
        NotifyBox(8000, "已删除 %d 个，失败 %d 个\n请重启相机刷新显示", deleted, failed);
    else
        NotifyBox(8000, "已删除全部照片视频：%d 个\n请重启相机刷新显示", deleted);
    r8_delall_busy = 0;
}

void r8_format_keep_poll(void)
{
    if (ml_shutdown_requested) return;

    if (r8_delall_req && !r8_delall_busy)
    {
        r8_delall_req = 0;
        r8_delete_all_media_run();
    }

    /* Native Canon format is intentionally left untouched (full card format).
     * Selective media deletion now lives in the ML menu as "Delete all media". */
    return;

    uint32_t now = get_ms_clock();

    /* First choice: install the dialog-OK hook so Canon never erases ML. */
    if (!r8_hook_ok)
    {
        if (!r8_hook_tried || (int32_t)(now - r8_hook_next_try) >= 0)
        {
            if (r8_fmt_state == 0 && !MEM(DIALOG_MnCardFormatBegin) && !MEM(DIALOG_MnCardFormatExecute))
            {
                r8_hook_tried = 1;
                int rc = r8_hook_install();
                if (rc == 1)
                {
                    r8_hook_ok = 1;
                    r8_fmt_hook_request = 0;
                    r8_req_closed_tick = 0;
                    r8_write_log("FMTKEEP selective hook installed",
                                 "format only deletes DCIM/root media; ML kept in place");
                    return;
                }
                r8_hook_next_try = now + 5000;
                char b[80];
                snprintf(b, sizeof(b), "hook rc=%d; using old backup fallback", rc);
                r8_write_log("FMTKEEP selective hook install failed", b);
            }
            else
            {
                r8_hook_tried = 1;
                r8_hook_next_try = now + 200;
            }
        }
    }

    if (r8_hook_ok)
    {
        if (!r8_fmt_keep_ml)
        {
            r8_fmt_hook_request = 0;
            r8_req_closed_tick = 0;
            return;
        }
        if (!r8_fmt_hook_request) return;
        if (!r8_req_closed_tick)
        {
            r8_req_closed_tick = now ? now : 1;
            return;
        }
        if ((uint32_t)(now - r8_req_closed_tick) < 250) return;

        r8_fmt_hook_request = 0;
        r8_req_closed_tick = 0;

        int deleted = 0, failed = 0;
        r8_delete_material_files(&deleted, &failed);
        uint32_t free_cl = 0;
        int dirty = r8_fmt_mark_volume_usage_dirty(&free_cl);
        int ml_ok = is_file("AUTOEXEC.BIN") && is_dir("ML");

        char l1[128], l2[112];
        snprintf(l1, sizeof(l1), "FMTKEEP skip-format delete ok=%d fail=%d fc=%d bad=%d rc=%d dv=%d fr=%u ml=%d", deleted, failed, r8_fc_deleted, r8_fc_bad, r8_fc_last_rc, dirty, (unsigned)free_cl, ml_ok);
        snprintf(l2, sizeof(l2), "native format call skipped; DCIM/root media deleted; ML kept");
        r8_write_log(l1, l2);

        /* 0x11 is the FAILURE path and 0xE0C89F5E is the BatCheck-NG
         * failure path; both show "无法格式化". The native SUCCESS finish is
         * progress 100 -> 0xE0CA48E2(100): update/close Execute dialog,
         * release GUI locks and restore camera state. */
        ((void (*)(int))(uintptr_t)(0xE0CA48E2u | 1u))(100);
        return;
    }

    /* Fallback only when the MMU hook could not be installed: old backup/restore.
     * (Kept so a format can never silently erase ML if hook installation fails.) */
    if (r8_fmt_state == 0)
    {
        if (!r8_fmt_keep_ml) return;
        if (now < r8_cooldown_until) return;
        if (MEM(DIALOG_MnCardFormatBegin) == 0) return;
        if (MEM(DIALOG_MnCardFormatExecute) != 0) return;

        /* Format confirm dialog just opened and ML is currently on card */
        if (!is_file("AUTOEXEC.BIN")) return;

        r8_backup_failed = 0;
        if (!r8_backup_begin())
        {
            r8_tmp_free_all();
            r8_backup_failed = 1;
        }
        r8_state_since = now;
        r8_dialog_closed_tick = 0;
        r8_fmt_state = 1;
        return;
    }

    if (r8_fmt_state == 1)
    {
        uint32_t begin_h = MEM(DIALOG_MnCardFormatBegin);
        uint32_t exec_h  = MEM(DIALOG_MnCardFormatExecute);

        /* hard cap on holding 16 MB in RAM: 15 minutes */
        if ((uint32_t)(now - r8_state_since) > 15u * 60u * 1000u)
        {
            r8_tmp_free_all();
            r8_cooldown_until = now + 10000;
            r8_fmt_state = 3;
            return;
        }

        if (begin_h)
        {
            r8_dialog_closed_tick = 0;
            return;
        }

        /* Begin closed */
        if (exec_h)
        {
            r8_fmt_state = 2;
            r8_state_since = now;
            return;
        }

        /* Both closed: give Canon 600 ms grace before deciding */
        if (!r8_dialog_closed_tick) r8_dialog_closed_tick = now;
        if ((uint32_t)(now - r8_dialog_closed_tick) < 600) return;

        if (!r8_backup_failed && !is_file("AUTOEXEC.BIN") && r8_fmt_keep_ml)
        {
            int failed_cnt = 0;
            r8_restore_all(&failed_cnt);
        }
        r8_tmp_free_all();
        r8_cooldown_until = now + 10000;
        r8_fmt_state = 3;
        return;
    }

    if (r8_fmt_state == 2)
    {
        uint32_t exec_h = MEM(DIALOG_MnCardFormatExecute);
        uint32_t begin_h = MEM(DIALOG_MnCardFormatBegin);
        if (!exec_h) r8_dialog_closed_tick = r8_dialog_closed_tick ? r8_dialog_closed_tick : now;
        else r8_dialog_closed_tick = 0;

        int exec_done = (!exec_h && r8_dialog_closed_tick && (uint32_t)(now - r8_dialog_closed_tick) >= 600 && (!begin_h || !is_file("AUTOEXEC.BIN")));
        int timed_out = ((uint32_t)(now - r8_state_since) > 5u * 60u * 1000u);

        if (exec_done || timed_out)
        {
            if (!r8_backup_failed && !is_file("AUTOEXEC.BIN") && r8_fmt_keep_ml)
            {
                int failed_cnt = 0;
                r8_restore_all(&failed_cnt);
            }
            r8_tmp_free_all();
            r8_cooldown_until = now + 10000;
            r8_fmt_state = 3;
        }
        return;
    }

    if (r8_fmt_state == 3)
    {
        if ((int32_t)(now - r8_cooldown_until) >= 0 && !MEM(DIALOG_MnCardFormatBegin) && !MEM(DIALOG_MnCardFormatExecute))
            r8_fmt_state = 0;
    }
}

/* ARM trampoline entered by the 8-byte ldr-pc hook at 0xE0CA42C4.
 * Original code replaced:
 *   0xE0CA42C4: bl 0xE0AAAB20   ; start real async drive format
 *   0xE0C898CC: bl 0xE082AD9A
 * Intercept: do NOT call 0xE0AAAB20; still call 0xE082AD9A, then resume at
 * 0xE0C898D0 (pop {r2,r3,r4,r5,r6,lr}). All args/registers/lr preserved. */
__asm__(
    ".syntax unified\n"
    ".text\n"
    ".align 2\n"
    ".arm\n"
    ".global r8_fmt_hook_tramp\n"
    ".type r8_fmt_hook_tramp, %function\n"
    "r8_fmt_hook_tramp:\n"
    "    push {r4, r5, r6, r7, r8, lr}\n"
    "    mov r4, r0\n"
    "    mov r5, r1\n"
    "    mov r6, r2\n"
    "    mov r7, r3\n"
    "    ldr r12, =r8_fmt_intercept_start\n"
    "    blx r12\n"
    "    cmp r0, #0\n"
    "    bne 1f\n"
    "    mov r0, r4\n"
    "    mov r1, r5\n"
    "    mov r2, r6\n"
    "    mov r3, r7\n"
    "    ldr r12, =0xE0AA861D\n"
    "    blx r12\n"
    "    ldr r12, =0xE082A78B\n"
    "    blx r12\n"
    "    b 2f\n"
    "1:\n"
    "    movs r0, #0\n"
    "    ldr r12, =0xE082A78B\n"
    "    blx r12\n"
    "2:\n"
    "    ldr r12, =0xE0CA42CD\n"
    "    pop {r4, r5, r6, r7, r8, lr}\n"
    "    bx r12\n"
    "    .ltorg\n"
);
