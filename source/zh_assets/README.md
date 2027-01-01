# R8.150 Chinese runtime assets (`ML/ZH/`)

These two files replace the ~315 KB that used to be linked into `autoexec.bin`.
Copy this directory's `ML/` content onto the SD card root:

```
SD:\ML\ZH\I18N.BIN    248987 bytes  sha256 0a383a5961f1952c1e954523949f4cf07927d2e4a4e2cb39a390488a13c9a33e
SD:\ML\ZH\FONT.BIN     70690 bytes  sha256 bda631604c26d7e77198396abe26930263c78c80b636190dbacf79a05048c4d5
```

The files are loaded once by `_load_fonts()` (after the RBF fonts, during ML
init): `cjk_font_load()` → `zh_font_load()` reads `ML/ZH/FONT.BIN`, then
`zh_i18n_load()` reads `ML/ZH/I18N.BIN`. Both are allocated with plain
`malloc()`; `fio_malloc()` is only a transient 8 KB read bounce buffer, so no
DMA-pool memory is held. Approx. 309 KiB heap when loaded.

**Missing/corrupt/wrong-version assets are fail-safe:** the loader validates
magic, version, sizes, offsets, NUL termination, entry ordering and glyph
index ordering before using them. On any failure it frees the buffer, leaves
`zh_ui_ready = 0`, and the UI stays in stock English/RBF. `ml_tr()` returns the
original English pointer. If `FONT.BIN` fails, `I18N.BIN` is not loaded; if
`I18N.BIN` fails, the font may stay loaded but no translation is requested.
No crash path: corrupt files only make Chinese disappear.

## I18N.BIN format (little endian)

```
u32 magic       = 'ZHI1' = 0x3149485A
u32 version     = 1
u32 count       = 3714
u32 index_off   = 24
u32 data_off    = 24 + count*4
u32 total_size  = 231156
u32 index[count]             offsets (from file start) of each entry
entry:  en bytes, NUL, zh bytes, NUL
```

Entries are sorted by exact EN byte order (`strcmp`), so `ml_tr()` is the same
binary search as before. The validator checks the whole file at load.

## FONT.BIN format (little endian; same header as InkLantern CJK.RBF)

```
u32 magic       = 'CJK1' = 0x314B4A43
u16 height      = 24
u16 wbytes      = 3        (24 px wide, 1bpp, LSB-first, row-major)
u32 count       = 955
u32 index_off   = 20
u32 glyphs_off  = 20 + count*2
u16 codepoints[count]        ascending, all >= 0xA0
u8  glyphs[count * 24 * 3]   68760 bytes
```

Noto Sans SC Medium rasterised to 24×24 1bpp; the renderer scales each glyph
to the active RBF font height (12/20/23/28/32; 40 for the BFNT fallback).

## Regenerate

Source snapshots live in `source/`:
`zh_pairs.json` (3714 pairs), `zh_font_embedded.c` (the old generated C arrays),
`zh_charset.txt` (955 codepoints).

```powershell
python ui_work\tools\make_zh_assets.py
python ui_work\tools\verify_zh_memory.py
python ui_work\tools\check_build_footprint.py
```

`make_zh_assets.py` writes `ML/ZH/I18N.BIN` + `ML/ZH/FONT.BIN` here; the same
hashes are printed. Do not edit the `.BIN` files by hand.
