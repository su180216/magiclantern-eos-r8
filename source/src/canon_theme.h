/* Graphite / Amber Magic Lantern menu skin for Canon EOS R8 (v5).
 *
 * Layout (720x480 indexed framebuffer):
 *   - 30 px top status bar: MAGIC LANTERN + live video/exposure readout
 *   - 96 px single-column left category rail (large icon only, no text)
 *   - main content: title header + 7-row scrolling viewport (48 px rows) with a
 *     slim amber scrollbar in the right gutter
 *   - 56 px bottom help footer with amber tick
 *
 * Navigation is two-pane: UP/DOWN selects a category in the left rail,
 * RIGHT moves focus into the right list, UP/DOWN selects entries there,
 * LEFT returns to the category rail.
 *
 * The R8 renders through an 8-bit indexed buffer whose first 80 RGBA LUT
 * entries are fixed (bmp.c).  We reserve palette slots 230..253 for this
 * skin and register them with bmp_set_palette_rgba().  Every pixel of the
 * themed menu therefore stays an ordinary bmp_fill()/font color index.
 */
#ifndef CANON_THEME_H
#define CANON_THEME_H

#include <stdint.h>

/* ---- extended RGBA palette indices (reserved range 230..253) -------------- */
enum canon_theme_color
{
    CT_BLACK        = 230,  /* #070707 top bar / selected row interior       */
    CT_WHITE        = 231,  /* #F2F2EE primary text                           */
    CT_TEXT_DIM     = 232,  /* #7C7C7C disabled label/value                   */
    CT_ROW          = 233,  /* #181818 unselected row fill                    */
    CT_ROW_LINE     = 234,  /* #272727 row separator / hairlines              */
    CT_FOOTER       = 235,  /* #0B0B0B help footer well                       */
    CT_FOOTER_LINE  = 236,  /* #2C2C2C footer hairline                        */
    CT_TAB_OFF      = 237,  /* #8C8C8C inactive rail icon                     */
    CT_HELP         = 238,  /* #D9D9D5 help line 1                           */
    CT_HELP2        = 239,  /* #8F8F8F help line 2 / page counter             */
    CT_BRAND        = 240,  /* #7A7A7A MAGIC LANTERN wordmark                 */
    CT_AMBER        = 241,  /* #F2A33A amber accent                           */
    CT_AMBER_BRIGHT = 242,  /* #FFB347 bright amber highlight                 */
    CT_AMBER_DIM    = 243,  /* #8C5B20 dim amber border / edit value block    */
    CT_SOFT         = 244,  /* #241B0E selected rail cell / pickbox highlight */
    CT_RAIL         = 245,  /* #0A0A0A tab rail / top bar                     */
    CT_PANEL        = 246,  /* #141414 content background                     */
    CT_PANEL_LINE   = 247,  /* #303030 content divider                        */
    CT_GREY         = 248,  /* #B8B8B8 secondary text                         */
    CT_AMBER_SOFT   = 249,  /* #433015 soft amber edge                        */
    CT_DIVIDER      = 250,  /* #242424 subtle divider                         */
    CT_SCROLL_TRACK = 251,  /* #232323 scrollbar track                        */
    CT_SCROLL_THUMB = 252,  /* #6B4A22 scrollbar thumb (rail focused)         */
    CT_SCROLL_HI    = 253   /* #F2A33A scrollbar thumb (list focused)         */
};

/* ---- layout on ML's 720x480 canvas (integer coordinates) ------------------ */
#define CT_SCREEN_W        720
#define CT_SCREEN_H        480

#define CT_TOPBAR_H        30
#define CT_TOPBAR_LINE_Y   29

#define CT_RAIL_W          112
#define CT_RAIL_X          0

#define CT_CONTENT_X       112
#define CT_HEADER_Y        30
#define CT_HEADER_H        56
#define CT_HEADER_LINE_Y   84

#define CT_LIST_X0         120
#define CT_LIST_X1         694

#define CT_ROWS_Y          88
#define CT_ROW_H           48
#define CT_ROWS_MAIN       7
#define CT_ROWS_SUB        7
#define CT_ROWS_BOTTOM     (CT_ROWS_Y + CT_ROWS_MAIN * CT_ROW_H)  /* 424 */

/* Slim scrollbar in the right gutter of the row viewport. */
#define CT_SCROLL_X        701
#define CT_SCROLL_W        6
#define CT_SCROLL_Y        (CT_ROWS_Y + 4)
#define CT_SCROLL_H        (CT_ROWS_MAIN * CT_ROW_H - 8)

#define CT_ROW_BAR_W       4
#define CT_SUB_BAR_W       4

#define CT_ROW_LEFT_PAD    20
#define CT_SUB_LEFT_PAD    20
#define CT_VALUE_GAP       18
#define CT_SUB_VALUE_GAP   18

#define CT_FOOTER_Y        424
#define CT_FOOTER_H        56
#define CT_HELP_X          122
#define CT_HELP_Y1         428
#define CT_HELP_Y2         452

#define CT_TAB_ICON_PX     40   /* rail icon size */
#define CT_TAB_ICON_MAX    40   /* max drawn rail icon size */
#define CT_TAB_CELL_H      63   /* rail row height: icon + breathing room */
#define CT_TAB_VISIBLE     7    /* visible categories; rail scrolls around selection */
#define CT_TAB_TOP         32
#define CT_TAB_BOTTOM      478

/* Picker: 40 px items, at most 7 visible, clamped inside the content area. */
#define CT_PICK_MAX        7
#define CT_PICK_ITEM_H     40

/* ---- palette -------------------------------------------------------------- */
void canon_theme_apply_palette(void);

/* 1 when config "menu.canon_theme" is non-zero (default 1). */
int canon_theme_is_enabled(void);

/* Retained for compatibility; the graphite skin uses amber for every tab. */
int canon_theme_is_gold(int icon, const char *name);

/* ---- drawing helpers (all arguments are 720x480 canvas pixels) ------------ */

/* Draw full shell: top status bar, single-column left category rail, and
 * clear the content area.  icons[] holds menu->icon values in order and
 * labels[] holds already-translated Chinese labels.  rail_focus is 1 while
 * the left category rail is the active pane. */
void canon_theme_draw_shell(const int *icons, const char *const *labels,
                            int n_tabs, int active_tab, int rail_focus);

/* Draw the title header over the content area.  pos/count is the selected
 * entry ordinal out of the total visible entries (replaces the old page
 * counter now that lists scroll row by row).  is_submenu adds the
 * "左键 返回" hint above the counter. */
void canon_theme_draw_title(const char *title, int pos, int count,
                            int is_submenu);

/* One row slot: active = near-black band + 4 px amber left bar; normal row
 * = charcoal fill with a 1 px separator.  The legacy gold/bar params are
 * ignored so callers stay source-compatible. */
void canon_theme_draw_row(int x0, int x1, int y, int h, int selected,
                          int gold, int bar_w);

/* Footer well + hairline + amber tick. */
void canon_theme_draw_footer_base(int gold);

/* Slim capsule scrollbar in the right gutter.  total = visible entries,
 * visible = viewport rows, first = top visible entry index.  Hidden when
 * everything fits.  list_focus brightens the thumb to amber. */
void canon_theme_draw_scrollbar(int total, int visible, int first, int list_focus);

/* Right-pointing submenu chevron at (x, y centre). */
void canon_theme_draw_chevron(int x, int yc, int color);

/* Dark picker panel: amber border, black fill, 3 px top accent. */
void canon_theme_draw_picker_frame(int x0, int x1, int y, int h, int gold);

/* Map a menu->icon / menu name to a generated 30x30 pictogram id. */
int canon_theme_icon_for_menu(int icon, const char *name);

/* Paint one 30x30 1bpp pictogram in `color` at (x, y). */
void canon_theme_draw_icon(int icon_id, int x, int y, uint8_t color);

/* Paint the same pictogram scaled to size x size (nearest-neighbour, crisp
 * for the 1bpp source) — used by the icon-only left category rail. */
void canon_theme_draw_icon_scaled(int icon_id, int x, int y, int size, uint8_t color);

/* Anti-aliased text helper: halo palette index for one-pixel glyph fringe,
 * or 0 when no softer tone is available for this fg/bg pair. */
uint8_t canon_theme_text_halo_color(uint8_t fg, uint8_t bg, int strength);

/* Current theme accent tone (used by the font rasteriser to detect warm
 * text without duplicating the palette table). */
int canon_theme_color_is_warm(uint8_t idx);

#endif /* CANON_THEME_H */
