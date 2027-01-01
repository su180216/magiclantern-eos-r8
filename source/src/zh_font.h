/* R8.150 CJK font - external ML/ZH/FONT.BIN loader (runtime, heap allocated).
 * The 955-glyph 24x24 1bpp table used to be linked as rodata (~70 KB).
 * Missing/corrupt file -> renderer simply has no CJK glyphs (English still
 * works; zh_ui_ready stays 0 so no Chinese strings are requested). */
#ifndef ZH_FONT_H
#define ZH_FONT_H

#define ZH_FONT_PATH "ML/ZH/FONT.BIN"
#define ZH_FONT_MAGIC 0x314B4A43UL   /* 'CJK1' */

/* Load + validate ML/ZH/FONT.BIN.  Returns 1 on success; idempotent. */
extern int zh_font_load(void);
extern const unsigned char* zh_font_data(void);
extern int zh_font_data_size(void);

#endif
