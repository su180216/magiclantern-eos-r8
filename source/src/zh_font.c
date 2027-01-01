/* R8.150 CJK font - external ML/ZH/FONT.BIN loader.
 *
 * FONT.BIN format (little endian, same header as InkLantern's CJK.RBF):
 *   u32 magic = 'CJK1' (0x314B4A43)
 *   u16 height (24)
 *   u16 wbytes (3)
 *   u32 count
 *   u32 index_off (20)
 *   u32 glyphs_off (20 + count*2)
 *   u16 codepoints[count] (ascending)
 *   u8  glyphs[count * height * wbytes]  row-major, LSB first
 *
 * Loaded once from _load_fonts() into plain malloc() memory; fio_malloc is
 * only a small transient read bounce buffer.  No persistent DMA memory.
 * Missing/corrupt asset -> returns 0; renderer keeps the stock RBF path.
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

#include "zh_font.h"

#define ZH_FONT_HDR_SIZE 20u
#define ZH_FONT_MAX_SIZE (512u * 1024u)
#define ZH_FONT_MAX_HEIGHT 64u
#define ZH_FONT_MAX_WBYTES 8u

static unsigned char *zh_font_blob;
static uint32_t zh_font_size;

static uint32_t zhf_rd32(const unsigned char *p)
{
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

static uint32_t zhf_rd16(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8);
}

static int zh_font_validate(const unsigned char *b, uint32_t size)
{
    if (!b || size < ZH_FONT_HDR_SIZE) return 0;
    if (zhf_rd32(b + 0) != ZH_FONT_MAGIC) return 0;
    uint32_t height = zhf_rd16(b + 4);
    uint32_t wbytes = zhf_rd16(b + 6);
    uint32_t count = zhf_rd32(b + 8);
    uint32_t index_off = zhf_rd32(b + 12);
    uint32_t glyphs_off = zhf_rd32(b + 16);
    if (height == 0 || height > ZH_FONT_MAX_HEIGHT) return 0;
    if (wbytes == 0 || wbytes > ZH_FONT_MAX_WBYTES) return 0;
    if (count == 0 || count > 65535u) return 0;
    if (index_off < ZH_FONT_HDR_SIZE || index_off > size) return 0;
    if (count > (size - index_off) / 2u) return 0;
    if (glyphs_off < index_off + count * 2u || glyphs_off > size) return 0;
    if ((uint64_t)glyphs_off + (uint64_t)count * height * wbytes > (uint64_t)size) return 0;
    uint32_t prev = 0;
    for (uint32_t i = 0; i < count; i++)
    {
        uint32_t cp = zhf_rd16(b + index_off + i * 2u);
        if (cp < 0xA0u) return 0;                    /* ASCII/ML symbols stay in RBF */
        if (i && cp <= prev) return 0;               /* ascending, no duplicates */
        prev = cp;
    }
    return 1;
}

static unsigned char *zh_font_read(const char *path, uint32_t *out_size)
{
#ifdef ZH_HOST_TEST
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return 0; }
    long sz = ftell(f);
    if (sz <= 0 || (unsigned long)sz > ZH_FONT_MAX_SIZE) { fclose(f); return 0; }
    if (fseek(f, 0, SEEK_SET) != 0) { fclose(f); return 0; }
    unsigned char *buf = (unsigned char *)malloc((size_t)sz);
    if (!buf) { fclose(f); return 0; }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) { free(buf); fclose(f); return 0; }
    fclose(f);
    *out_size = (uint32_t)sz;
    return buf;
#else
    uint32_t size = 0;
    if (FIO_GetFileSize(path, &size) != 0 || size == 0 || size > ZH_FONT_MAX_SIZE)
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

int zh_font_load(void)
{
    if (zh_font_blob) return 1;
#ifdef ZH_HOST_TEST
    const char *path = getenv("ZH_FONT_BIN");
    if (!path || !*path) path = ZH_FONT_PATH;
#else
    const char *path = ZH_FONT_PATH;
#endif
    uint32_t size = 0;
    unsigned char *buf = zh_font_read(path, &size);
    if (!buf) return 0;
    if (!zh_font_validate(buf, size))
    {
        free(buf);
        return 0;
    }
    zh_font_blob = buf;
    zh_font_size = size;
    return 1;
}

const unsigned char* zh_font_data(void)
{
    return zh_font_blob;
}

int zh_font_data_size(void)
{
    return (int)zh_font_size;
}
