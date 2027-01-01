/* R8.150 Simplified Chinese display layer - external I18N.BIN loader/lookup.
 *
 * The 3512-entry EN->ZH table used to be linked into autoexec.bin (~244 KB of
 * rodata) which pushed _bss_end far past the boot-time reserved-memory budget
 * (boot-d678.c).  It now lives on the card as ML/ZH/I18N.BIN and is loaded
 * once into the heap by zh_i18n_load() from _load_fonts().
 *
 * I18N.BIN format (little endian):
 *   u32 magic = 'ZHI1' (0x3149485A)
 *   u32 version = 1
 *   u32 count
 *   u32 index_off = 24
 *   u32 data_off  = 24 + count*4
 *   u32 total_size
 *   u32 index[count]              offsets of entries, sorted by EN byte order
 *   entry: en[NUL] zh[NUL]
 *
 * Failure (missing/short/bad magic/bad offsets/unsorted) leaves the table
 * unloaded and ml_tr() simply returns the original English pointer.
 * The blob is loaded with plain malloc(); fio_malloc is only used as a small
 * transient read bounce buffer.  No DMA-pool memory is held after loading.
 */
#include <string.h>
#include <stdint.h>

#ifdef ZH_HOST_TEST
#include <stdio.h>
#include <stdlib.h>
#else
#include "dryos.h"
#include "fio-ml.h"
#endif

#include "i18n_zh.h"

#define ZH_I18N_MAGIC    0x3149485AUL   /* 'ZHI1' */
#define ZH_I18N_VERSION  1u
#define ZH_I18N_HDR_SIZE 24u
#define ZH_I18N_MAX_SIZE (2u * 1024u * 1024u)

static unsigned char *zh_i18n_blob;
static uint32_t zh_i18n_count;
static uint32_t zh_i18n_index_off;

static uint32_t zh_rd32(const unsigned char *p)
{
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

/* Validate the whole file before trusting any offset.  O(count). */
static int zh_i18n_validate(const unsigned char *b, uint32_t size)
{
    if (!b || size < ZH_I18N_HDR_SIZE) return 0;
    if (zh_rd32(b + 0) != ZH_I18N_MAGIC) return 0;
    if (zh_rd32(b + 4) != ZH_I18N_VERSION) return 0;
    uint32_t count = zh_rd32(b + 8);
    uint32_t index_off = zh_rd32(b + 12);
    uint32_t data_off = zh_rd32(b + 16);
    uint32_t total = zh_rd32(b + 20);
    if (count == 0 || count > 100000u) return 0;
    if (total != size) return 0;
    if (index_off < ZH_I18N_HDR_SIZE || index_off > size) return 0;
    if (count > (size - index_off) / 4u) return 0;
    if (data_off < index_off + count * 4u || data_off > size) return 0;
    uint32_t prev_off = 0;
    const char *prev = 0;
    for (uint32_t i = 0; i < count; i++)
    {
        uint32_t off = zh_rd32(b + index_off + i * 4u);
        if (off < data_off || off >= size) return 0;
        if (i && off <= prev_off) return 0;
        /* EN string must be NUL-terminated inside the file */
        uint32_t j = 0;
        while (off + j < size && b[off + j]) j++;
        if (off + j >= size) return 0;
        /* ZH string must start after EN's NUL and be NUL-terminated too */
        uint32_t zoff = off + j + 1u;
        if (zoff >= size) return 0;
        uint32_t k = 0;
        while (zoff + k < size && b[zoff + k]) k++;
        if (zoff + k >= size) return 0;
        const char *en = (const char *)(b + off);
        if (prev && strcmp(prev, en) >= 0) return 0;   /* must be strictly sorted */
        prev = en;
        prev_off = off;
    }
    return 1;
}

static unsigned char *zh_i18n_read(const char *path, uint32_t *out_size, uint32_t max_size)
{
#ifdef ZH_HOST_TEST
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return 0; }
    long sz = ftell(f);
    if (sz <= 0 || (unsigned long)sz > max_size) { fclose(f); return 0; }
    if (fseek(f, 0, SEEK_SET) != 0) { fclose(f); return 0; }
    unsigned char *buf = (unsigned char *)malloc((size_t)sz);
    if (!buf) { fclose(f); return 0; }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) { free(buf); fclose(f); return 0; }
    fclose(f);
    *out_size = (uint32_t)sz;
    return buf;
#else
    uint32_t size = 0;
    if (FIO_GetFileSize(path, &size) != 0 || size == 0 || size > max_size)
        return 0;
    unsigned char *buf = (unsigned char *)malloc(size);
    if (!buf) return 0;
    FILE *fd = FIO_OpenFile(path, O_RDONLY | O_SYNC);
    if (!fd) { free(buf); return 0; }
    uint32_t done = 0;
    while (done < size)
    {
        uint32_t chunk = size - done;
        if (chunk > 8192u) chunk = 8192u;
        unsigned char *tmp = (unsigned char *)fio_malloc((int)chunk);
        if (!tmp) { FIO_CloseFile(fd); free(buf); return 0; }
        uint32_t fill = 0;
        while (fill < chunk)
        {
            int got = FIO_ReadFile(fd, (char *)(tmp + fill), (int)(chunk - fill));
            if (got <= 0)
            {
                fio_free(tmp);
                FIO_CloseFile(fd);
                free(buf);
                return 0;
            }
            fill += (uint32_t)got;
        }
        memcpy(buf + done, tmp, chunk);
        fio_free(tmp);
        done += chunk;
    }
    FIO_CloseFile(fd);
    *out_size = size;
    return buf;
#endif
}

/* Load + validate ML/ZH/I18N.BIN once.  Returns 1 when usable. */
int zh_i18n_load(void)
{
    if (zh_i18n_blob) return 1;
#ifdef ZH_HOST_TEST
    const char *path = getenv("ZH_I18N_BIN");
    if (!path || !*path) path = ZH_I18N_PATH;
#else
    const char *path = ZH_I18N_PATH;
#endif
    uint32_t size = 0;
    unsigned char *buf = zh_i18n_read(path, &size, ZH_I18N_MAX_SIZE);
    if (!buf) return 0;
    if (!zh_i18n_validate(buf, size))
    {
        free(buf);
        return 0;
    }
    zh_i18n_count = zh_rd32(buf + 8);
    zh_i18n_index_off = zh_rd32(buf + 12);
    zh_i18n_blob = buf;
    return 1;
}

/* Binary search by exact English key.  Unloaded/unknown -> original pointer. */
const char* ml_tr(const char* en)
{
    if (!en || !*en || !zh_i18n_blob || !zh_i18n_count)
        return en;
    uint32_t lo = 0;
    uint32_t hi = zh_i18n_count;
    while (lo < hi)
    {
        uint32_t mid = lo + ((hi - lo) >> 1);
        uint32_t off = zh_rd32(zh_i18n_blob + zh_i18n_index_off + mid * 4u);
        const char *entry = (const char *)(zh_i18n_blob + off);
        int c = strcmp(en, entry);
        if (c == 0)
            return entry + strlen(entry) + 1;   /* ZH string follows EN's NUL */
        if (c < 0) hi = mid; else lo = mid + 1;
    }
    return en;
}

/* Remove an incomplete UTF-8 sequence from the tail of a clipped buffer. */
void zh_trim_utf8_tail(char* s)
{
    int n = (int)strlen(s);
    if (n <= 0) return;
    int i = n;
    while (i > 0 && ((unsigned char)s[i-1] & 0xC0) == 0x80) i--;
    if (i == 0) { s[0] = 0; return; }
    unsigned char lead = (unsigned char)s[i-1];
    int need = 1;
    if ((lead & 0xE0) == 0xC0) need = 2;
    else if ((lead & 0xF0) == 0xE0) need = 3;
    else if ((lead & 0xF8) == 0xF0) need = 4;
    if (n - (i-1) < need) s[i-1] = 0;
}
