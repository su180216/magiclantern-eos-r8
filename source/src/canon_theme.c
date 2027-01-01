/* Graphite / Amber Magic Lantern menu skin for Canon EOS R8 (v2).
 *
 * Palette and geometry are documented in canon_theme.h.  The R8 uses an
 * 8-bit indexed framebuffer with a fixed RGBA LUT for indices 0..79
 * (bmp.c); this skin reserves indices 230..250 and registers them once
 * through bmp_set_palette_rgba() (FEATURE_VRAM_RGBA).
 */
#include "dryos.h"
#include "bmp.h"
#include "config.h"
#include "lens.h"
#include "canon_theme.h"
#include "canon_theme_icons.h"
#include "canon_theme_icons_v14.h"

/* Runtime switch: set "menu.canon_theme = 0" in ML/SETTINGS/MAGIC.CFG to get
 * the untouched classic Magic Lantern look.  Default: on. */
static CONFIG_INT("menu.canon_theme", canon_theme_cfg, 1);

/* Camera state used by the top status bar.  video_mode_* and is_movie_mode()
 * are already declared through lens.h -> property.h -> propvalues.h. */
extern int get_current_shutter_reciprocal_x1000(void);

int canon_theme_is_enabled(void)
{
    return canon_theme_cfg != 0;
}

/* Extended palette.  bmp_set_palette_rgba() takes 0xAARRGGBB. */
static const struct
{
    uint8_t  idx;
    uint32_t argb;
} ct_palette[] =
{
    { CT_BLACK,        0xFF0C0C0C },
    { CT_WHITE,        0xFFF2F0EA },
    { CT_TEXT_DIM,     0xFF787878 },
    { CT_ROW,          0xFF151515 },
    { CT_ROW_LINE,     0xFF232323 },
    { CT_FOOTER,       0xFF0A0A0A },
    { CT_FOOTER_LINE,  0xFF2A2A2A },
    { CT_TAB_OFF,      0xFF7E7E7E },
    { CT_HELP,         0xFFD9D7D1 },
    { CT_HELP2,        0xFF8F8F8F },
    { CT_BRAND,        0xFF7A7A7A },
    { CT_AMBER,        0xFFC9C3B7 },
    { CT_AMBER_BRIGHT, 0xFFF1ECE2 },
    { CT_AMBER_DIM,    0xFF6B665D },
    { CT_SOFT,         0xFF24221E },
    { CT_RAIL,         0xFF090909 },
    { CT_PANEL,        0xFF101010 },
    { CT_PANEL_LINE,   0xFF2C2C2C },
    { CT_GREY,         0xFFB8B8B8 },
    { CT_AMBER_SOFT,   0xFF3A362F },
    { CT_DIVIDER,      0xFF222222 },
    { CT_SCROLL_TRACK, 0xFF1F1F1F },
    { CT_SCROLL_THUMB, 0xFF6A655C },
    { CT_SCROLL_HI,    0xFFD8D2C6 },
    { 254,             0xFF9C978E },  /* silver AA tone */
    { 255,             0xFFB9B3A9 },  /* silver AA tone */
};

/* ---- tone mapping for anti-aliased icons and text ----------------------- */
static int ct_lum_of(uint8_t idx)
{
    switch (idx)
    {
        case 0: case COLOR_TRANSPARENT_BLACK: return 6;
        case COLOR_BLACK:     return 0;
        case CT_BLACK:        return 12;
        case CT_RAIL:         return 9;
        case CT_FOOTER:       return 10;
        case CT_PANEL:        return 16;
        case CT_ROW:          return 21;
        case CT_ROW_LINE:     return 35;
        case CT_SOFT:         return 34;
        case CT_DIVIDER:      return 34;
        case CT_PANEL_LINE:   return 44;
        case CT_AMBER_SOFT:   return 50;
        case CT_TEXT_DIM:     return 120;
        case CT_TAB_OFF:      return 126;
        case CT_BRAND:        return 122;
        case CT_HELP2:        return 143;
        case CT_SCROLL_THUMB: return 128;
        case CT_GREY:         return 184;
        case CT_HELP:         return 215;
        case CT_WHITE:        return 240;
        case CT_AMBER_DIM:    return 102;
        case CT_AMBER:        return 196;
        case CT_AMBER_BRIGHT: return 236;
        case CT_SCROLL_HI:    return 216;
        case 254:             return 155;
        case 255:             return 188;
        default:              return -1;
    }
}

static int ct_is_warm(uint8_t idx)
{
    return idx == CT_AMBER || idx == CT_AMBER_BRIGHT;
}

static int ct_is_neutral(uint8_t idx)
{
    int l = ct_lum_of(idx);
    if (l < 0) return 0;
    return !ct_is_warm(idx) && idx != CT_AMBER_DIM &&
           idx != CT_AMBER_SOFT && idx != CT_SCROLL_THUMB &&
           idx != CT_SCROLL_HI && idx != COLOR_RED && idx != COLOR_YELLOW &&
           idx != COLOR_ORANGE && idx != COLOR_GREEN1 && idx != COLOR_CYAN;
}

/* Map a blend amount (0..255) of `fg` over dark `bg` to a palette index.
 * Neutral foregrounds use the built-in 42-step gray ramp; warm silver uses
 * a 6-step warm ramp made of the skin palette entries.  Returns 0 (do not
 * draw) when the blend is too faint or the colour is not supported. */
static uint8_t ct_blend_index(uint8_t fg, uint8_t bg, int cov)
{
    if (cov <= 0) return 0;
    if (cov > 255) cov = 255;
    if (ct_is_warm(fg))
    {
        if (cov < 28) return 0;
        if (cov < 64)  return CT_AMBER_SOFT;
        if (cov < 112) return CT_AMBER_DIM;
        if (cov < 158) return CT_SCROLL_THUMB;
        if (cov < 198) return 254;
        if (cov < 236) return 255;
        return fg;
    }
    if (ct_is_neutral(fg))
    {
        int lf = ct_lum_of(fg);
        int lb = ct_lum_of(bg);
        if (lb < 0) lb = 12;
        if (cov < 20) return 0;
        int l = lb + ((lf - lb) * cov) / 255;
        int idx = 38 + ((l - 9) * 41) / 221;
        if (idx < 38) idx = 38;
        if (idx > 79) idx = 79;
        return (uint8_t)idx;
    }
    return 0;
}

int canon_theme_color_is_warm(uint8_t idx) { return ct_is_warm(idx); }

/* Halo colour used by the font rasteriser for one-pixel soft edges.
 * strength is 1..8; returns 0 when no softer tone is available. */
uint8_t canon_theme_text_halo_color(uint8_t fg, uint8_t bg, int strength)
{
    if (strength <= 0) return 0;
    if (strength > 8) strength = 8;
    if (ct_is_warm(fg))
    {
        if (strength <= 3) return CT_AMBER_SOFT;
        if (strength <= 5) return CT_AMBER_DIM;
        if (strength <= 7) return CT_SCROLL_THUMB;
        return 254;
    }
    if (ct_is_neutral(fg))
    {
        int lf = ct_lum_of(fg);
        int lb = ct_lum_of(bg);
        if (lb < 0) lb = 12;
        int cov = strength * 20;          /* up to ~62% at strength 8 */
        if (cov > 110) cov = 110;
        int l = lb + ((lf - lb) * cov) / 255;
        int idx = 38 + ((l - 9) * 41) / 221;
        if (idx < 38) idx = 38;
        if (idx > 79) idx = 79;
        return (uint8_t)idx;
    }
    return 0;
}

void canon_theme_apply_palette(void)
{
#ifdef FEATURE_VRAM_RGBA
    /* Registering 21 LUT entries on every redraw was causing the display
     * refresh path to fight the menu redraw flood (keys became unresponsive).
     * These indices are reserved for the skin, so register them once. */
    static int palette_ready = 0;
    if (palette_ready)
        return;
    palette_ready = 1;
    for (unsigned i = 0; i < COUNT(ct_palette); i++)
    {
        bmp_set_palette_rgba(ct_palette[i].idx, ct_palette[i].argb);
    }
#endif
}

int canon_theme_is_gold(int icon, const char *name)
{
    (void)icon;
    (void)name;
    return 0;
}

int canon_theme_icon_for_menu(int icon, const char *name)
{
    /* Virtual rail tabs pass positive CT_ICON_* ids (e.g. 18 = System,
     * 16 = Recent).  They must not fall through to the Shoot default. */
    if (icon == CT_ICON_SYSTEM)   return CT_ICON_SYSTEM;
    if (icon == CT_ICON_RECENT)   return CT_ICON_RECENT;
    if (icon == CT_ICON_MYMENU)   return CT_ICON_MYMENU;
    if (icon == CT_ICON_MODIFIED) return CT_ICON_MODIFIED;
    if (name)
    {
        if (streq(name, "Open Gate")) return CT_ICON_OPEN_GATE;
        if (streq(name, "Movie"))     return CT_ICON_MOVIE;
        if (streq(name, "Audio"))     return CT_ICON_AUDIO;
        if (streq(name, "Overlay"))   return CT_ICON_OVERLAY;
        if (streq(name, "Film"))      return CT_ICON_FILM;
        if (streq(name, "Shoot"))     return CT_ICON_SHOOT;
        if (streq(name, "Display"))   return CT_ICON_DISPLAY;
        if (streq(name, "Prefs"))     return CT_ICON_PREFS;
        if (streq(name, "Scripts"))   return CT_ICON_SCRIPT;
        if (streq(name, "Games"))     return CT_ICON_GAMES;
        if (streq(name, "Modules"))   return CT_ICON_MODULES;
        if (streq(name, "Debug"))     return CT_ICON_DEBUG;
        if (streq(name, "Help"))      return CT_ICON_HELP;
        if (streq(name, "Modified"))  return CT_ICON_MODIFIED;
    }
    switch (icon)
    {
        case ICON_ML_AUDIO:    return CT_ICON_AUDIO;
        case ICON_ML_EXPO:     return CT_ICON_EXPO;
        case ICON_ML_OVERLAY:  return CT_ICON_OVERLAY;
        case ICON_ML_FILM:     return CT_ICON_FILM;
        case ICON_ML_MOVIE:    return CT_ICON_MOVIE;
        case ICON_ML_SHOOT:    return CT_ICON_SHOOT;
        case ICON_ML_FOCUS:    return CT_ICON_FOCUS;
        case ICON_ML_DISPLAY:  return CT_ICON_DISPLAY;
        case ICON_ML_PREFS:    return CT_ICON_PREFS;
        case ICON_ML_SCRIPT:   return CT_ICON_SCRIPT;
        case ICON_ML_GAMES:    return CT_ICON_GAMES;
        case ICON_ML_MODULES:  return CT_ICON_MODULES;
        case ICON_ML_DEBUG:    return CT_ICON_DEBUG;
        case ICON_ML_INFO:     return CT_ICON_HELP;
        case ICON_ML_MYMENU:   return CT_ICON_MYMENU;
        case ICON_ML_MODIFIED: return CT_ICON_MODIFIED;
        default:               return CT_ICON_SHOOT;
    }
}

static int ct_aa_icon_for(int icon_id)
{
    switch (icon_id)
    {
        case CT_ICON_AUDIO:    return CT_AA_AUDIO;
        case CT_ICON_OVERLAY:  return CT_AA_OVERLAY;
        case CT_ICON_FILM:     return CT_AA_FILM;
        case CT_ICON_MOVIE:    return CT_AA_MOVIE;
        case CT_ICON_SHOOT:    return CT_AA_SHOOT;
        case CT_ICON_DISPLAY:  return CT_AA_DISPLAY;
        case CT_ICON_PREFS:    return CT_AA_PREFS;
        case CT_ICON_SCRIPT:   return CT_AA_SCRIPT;
        case CT_ICON_GAMES:    return CT_AA_GAMES;
        case CT_ICON_MODULES:  return CT_AA_MODULES;
        case CT_ICON_SYSTEM:   return CT_AA_SYSTEM;
        case CT_ICON_DEBUG:    return CT_AA_DEBUG;
        case CT_ICON_HELP:     return CT_AA_HELP;
        case CT_ICON_RECENT:   return CT_AA_RECENT;
        case CT_ICON_MODIFIED: return CT_AA_MODIFIED;
        default:               return -1;
    }
}

/* 4-bit coverage (0..255) from the 64x64 AA pictogram, bilinearly sampled. */
static int ct_aa_sample(int id, int fx, int fy)
{
    int sx = fx >> 8, sy = fy >> 8;
    int wx = fx & 255, wy = fy & 255;
    if (sx < 0) { sx = 0; wx = 0; }
    if (sy < 0) { sy = 0; wy = 0; }
    if (sx >= CT_AA_ICON_W - 1) { sx = CT_AA_ICON_W - 2; wx = 255; }
    if (sy >= CT_AA_ICON_H - 1) { sy = CT_AA_ICON_H - 2; wy = 255; }

    #define CT_NIB(id, yy, xx) \
        ((xx) & 1 ? (ct_aa_icons[id][yy][(xx) >> 1] & 15) \
                  : (ct_aa_icons[id][yy][(xx) >> 1] >> 4))
    int v00 = CT_NIB(id, sy, sx);
    int v10 = CT_NIB(id, sy, sx + 1);
    int v01 = CT_NIB(id, sy + 1, sx);
    int v11 = CT_NIB(id, sy + 1, sx + 1);
    #undef CT_NIB
    int top = v00 * (256 - wx) + v10 * wx;
    int bot = v01 * (256 - wx) + v11 * wx;
    return ((top * (256 - wy) + bot * wy) >> 8) * 17;   /* 0..255 */
}

static void canon_theme_draw_icon_1bpp(int icon_id, int x, int y, uint8_t color)
{
    uint8_t *B = bmp_vram();
    if (!B) return;
    for (int yy = 0; yy < CT_ICON_H; yy++)
    {
        uint32_t row = ct_icons[icon_id][yy];
        while (row)
        {
            int xx = __builtin_ctz(row);
            row &= row - 1;
            int px = x + xx, py = y + yy;
            if (px < 0 || px >= CT_SCREEN_W || py < 0 || py >= CT_SCREEN_H)
                continue;
            bmp_putpixel_fast(B, px, py, color);
        }
    }
}

void canon_theme_draw_icon_scaled(int icon_id, int x, int y, int size,
                                  uint8_t color)
{
    if (icon_id < 0 || icon_id >= CT_ICON_COUNT || size < 1)
        return;
    uint8_t *B = bmp_vram();
    if (!B) return;

    int aa = ct_aa_icon_for(icon_id);
    if (aa < 0)
    {
        if (size == CT_ICON_W)
        {
            canon_theme_draw_icon_1bpp(icon_id, x, y, color);
            return;
        }
        int x0 = x < 0 ? 0 : x;
        int y0 = y < 0 ? 0 : y;
        int x1 = x + size; if (x1 > CT_SCREEN_W) x1 = CT_SCREEN_W;
        int y1 = y + size; if (y1 > CT_SCREEN_H) y1 = CT_SCREEN_H;
        for (int py = y0; py < y1; py++)
        {
            int sy = (py - y) * CT_ICON_H / size;
            if (sy < 0) sy = 0;
            if (sy >= CT_ICON_H) sy = CT_ICON_H - 1;
            uint32_t row = ct_icons[icon_id][sy];
            if (!row) continue;
            for (int px = x0; px < x1; px++)
            {
                int sx = (px - x) * CT_ICON_W / size;
                if (sx < 0) sx = 0;
                if (sx >= CT_ICON_W) sx = CT_ICON_W - 1;
                if ((row >> sx) & 1u)
                    bmp_putpixel_fast(B, px, py, color);
            }
        }
        return;
    }

    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + size; if (x1 > CT_SCREEN_W) x1 = CT_SCREEN_W;
    int y1 = y + size; if (y1 > CT_SCREEN_H) y1 = CT_SCREEN_H;
    int step = (CT_AA_ICON_W << 8) / size;

    for (int py = y0; py < y1; py++)
    {
        int fy = (py - y) * step + (step >> 1) - 128;
        for (int px = x0; px < x1; px++)
        {
            int fx = (px - x) * step + (step >> 1) - 128;
            int a = ct_aa_sample(aa, fx, fy);
            uint8_t tone = ct_blend_index(color, CT_RAIL, a);
            if (!tone) continue;
            bmp_putpixel_fast(B, px, py, tone);
        }
    }
}

void canon_theme_draw_icon(int icon_id, int x, int y, uint8_t color)
{
    if (icon_id < 0 || icon_id >= CT_ICON_COUNT)
        return;
    if (ct_aa_icon_for(icon_id) < 0)
        canon_theme_draw_icon_1bpp(icon_id, x, y, color);
    else
        canon_theme_draw_icon_scaled(icon_id, x, y, CT_ICON_W, color);
}

/* Compact live readout for the top bar: "4K 25P   1/50   ISO 800". */
static void ct_status_text(char *out, int out_sz)
{
    if (!out || out_sz < 2)
        return;
    out[0] = 0;

    int fps = video_mode_fps;
    const char *res = "FHD";
    if (video_mode_uhd)
        res = "4K";
    else if (video_mode_resolution == 1)
        res = "720P";
    else if (video_mode_resolution == 2)
        res = "480P";

    char sh[24];
    snprintf(sh, sizeof(sh), "--");
    if (is_movie_mode())
    {
        int sr = get_current_shutter_reciprocal_x1000();
        if (sr > 0)
            snprintf(sh, sizeof(sh), "%s", lens_format_shutter_reciprocal(sr, 2));
    }
    else if (lens_info.raw_shutter)
    {
        snprintf(sh, sizeof(sh), "%s", lens_format_shutter(lens_info.raw_shutter));
    }

    int iso = raw2iso(lens_info.iso_equiv_raw);
    if (iso <= 0)
        iso = raw2iso(lens_info.raw_iso);

    if (fps > 0 && iso > 0)
        snprintf(out, out_sz, "%s %dP   %s   ISO %d", res, fps, sh, iso);
    else if (fps > 0)
        snprintf(out, out_sz, "%s %dP   %s", res, fps, sh);
    else if (iso > 0)
        snprintf(out, out_sz, "%s   %s   ISO %d", res, sh, iso);
    else
        snprintf(out, out_sz, "%s   %s", res, sh);
}

void canon_theme_draw_shell(const int *icons, const char *const *labels,
                            int n_tabs, int active_tab, int rail_focus)
{
    canon_theme_apply_palette();

    if (n_tabs < 1) n_tabs = 1;
    if (n_tabs > 24) n_tabs = 24;
    if (active_tab < 0) active_tab = 0;
    if (active_tab >= n_tabs) active_tab = n_tabs - 1;

    /* Clear everything first, then lay down bar / rail / content panel. */
    bmp_fill(CT_BLACK, 0, 0, CT_SCREEN_W, CT_SCREEN_H);

    /* ---- top status bar (0..30) ------------------------------------- */
    bmp_fill(CT_RAIL, 0, 0, CT_SCREEN_W, CT_TOPBAR_H);
    bmp_fill(CT_ROW_LINE, 0, CT_TOPBAR_LINE_Y, CT_SCREEN_W, 1);
    bmp_fill(CT_AMBER, 14, 8, 3, 14);
    bmp_printf(FONT(FONT_SMALL, CT_BRAND, CT_RAIL), 24, 9, "MAGIC LANTERN");

    char status[64];
    ct_status_text(status, sizeof(status));
    if (status[0])
    {
        bmp_printf(FONT(FONT_SMALL, CT_HELP2, CT_RAIL) | FONT_ALIGN_RIGHT,
                   706, 9, "%s", status);
    }

    /* ---- left category rail (single column) ------------------------ */
    bmp_fill(CT_RAIL, CT_RAIL_X, CT_TOPBAR_H, CT_RAIL_W,
             CT_SCREEN_H - CT_TOPBAR_H);
    bmp_fill(CT_ROW_LINE, CT_RAIL_W - 1, CT_TOPBAR_H, 1,
             CT_SCREEN_H - CT_TOPBAR_H);

    int top = CT_TAB_TOP;
    int avail = CT_TAB_BOTTOM - CT_TAB_TOP;
    /* Fixed-size rail cells; only a window of CT_TAB_VISIBLE categories is
     * shown at once so icons stay large and never get squeezed together.
     * The window follows the selected category. */
    int cell_h = CT_TAB_CELL_H;
    int visible = n_tabs < CT_TAB_VISIBLE ? n_tabs : CT_TAB_VISIBLE;
    int first = active_tab - visible / 2;
    if (first > n_tabs - visible) first = n_tabs - visible;
    if (first < 0) first = 0;
    int rail_h = visible * cell_h;
    int start_y = top + (avail - rail_h) / 2;
    if (start_y < top) start_y = top;
    int icon_px = CT_TAB_ICON_PX;
    int icon_x = (CT_RAIL_W - icon_px) / 2;

    for (int k = 0; k < visible; k++)
    {
        int i = first + k;
        int cy = start_y + k * cell_h;
        int active = (i == active_tab);
        int id = canon_theme_icon_for_menu(
            icons ? icons[i] : ICON_ML_SHOOT,
            labels ? labels[i] : NULL);
        int iy = cy + (cell_h - icon_px) / 2;

        if (active)
        {
            bmp_fill(rail_focus ? CT_SOFT : CT_ROW, 0, cy, CT_RAIL_W, cell_h);
            bmp_fill(rail_focus ? CT_AMBER : CT_AMBER_DIM,
                     0, cy + 6, 4, cell_h - 12);
            bmp_fill(CT_AMBER_SOFT, CT_RAIL_W - 17, cy + cell_h / 2 - 2,
                     7, 4);
            canon_theme_draw_icon_scaled(id, icon_x, iy, icon_px,
                                         rail_focus ? CT_AMBER_BRIGHT : CT_AMBER);
        }
        else
        {
            canon_theme_draw_icon_scaled(id, icon_x, iy, icon_px, CT_TAB_OFF);
        }
    }

    /* slim rail scroll indicator when more categories exist off-window */
    if (n_tabs > visible)
    {
        int sx = CT_RAIL_W - 5;
        int sy = start_y + 6;
        int sh = rail_h - 12;
        bmp_fill(CT_ROW_LINE, sx, sy, 2, sh);
        int th = sh * visible / n_tabs;
        if (th < 22) th = 22;
        int ty = sy + (sh - th) * first / (n_tabs - visible);
        bmp_fill(rail_focus ? CT_SCROLL_THUMB : CT_AMBER_DIM, sx, ty, 2, th);
    }

    /* ---- content background ---------------------------------------- */
    bmp_fill(CT_PANEL, CT_CONTENT_X, CT_HEADER_Y,
             CT_SCREEN_W - CT_CONTENT_X, CT_SCREEN_H - CT_HEADER_Y);
}

void canon_theme_draw_title(const char *title, int pos, int count,
                            int is_submenu)
{
    if (!title) title = "";
    if (count < 1) count = 1;
    if (pos < 1) pos = 1;
    if (pos > count) pos = count;

    canon_theme_apply_palette();

    /* header band */
    bmp_fill(CT_PANEL, CT_CONTENT_X, CT_HEADER_Y,
             CT_SCREEN_W - CT_CONTENT_X, CT_HEADER_H);
    bmp_fill(CT_PANEL_LINE, CT_LIST_X0, CT_HEADER_LINE_Y,
             CT_SCROLL_X + CT_SCROLL_W - CT_LIST_X0, 1);

    /* amber marker + title */
    bmp_fill(CT_AMBER, CT_LIST_X0, CT_HEADER_Y + 17, 4, 20);
    bmp_printf(FONT(FONT_LARGE, CT_WHITE, CT_PANEL),
               CT_LIST_X0 + 14, CT_HEADER_Y + 9, "%s", title);

    char pbuf[16];
    snprintf(pbuf, sizeof(pbuf), "%d/%d", pos, count);

    if (is_submenu)
    {
        bmp_printf(FONT(FONT_MED, CT_AMBER, CT_PANEL) | FONT_ALIGN_RIGHT,
                   CT_SCROLL_X + CT_SCROLL_W, CT_HEADER_Y + 5, "左键 返回");
        bmp_printf(FONT(FONT_SMALL, CT_HELP2, CT_PANEL) | FONT_ALIGN_RIGHT,
                   CT_SCROLL_X + CT_SCROLL_W, CT_HEADER_Y + 36, "%s", pbuf);
    }
    else
    {
        bmp_printf(FONT(FONT_MED, CT_HELP2, CT_PANEL) | FONT_ALIGN_RIGHT,
                   CT_SCROLL_X + CT_SCROLL_W, CT_HEADER_Y + 16, "%s", pbuf);
    }
}

void canon_theme_draw_row(int x0, int x1, int y, int h, int selected,
                          int gold, int bar_w)
{
    (void)gold;
    (void)bar_w;

    if (selected)
    {
        bmp_fill(CT_BLACK, x0, y, x1 - x0, h);
        /* soft warm-silver wash hugging the focus bar, then crisp hairlines */
        bmp_fill(CT_SOFT, x0 + CT_ROW_BAR_W, y + 1, 18, h - 2);
        bmp_fill(CT_ROW_LINE, x0, y, x1 - x0, 1);
        bmp_fill(CT_AMBER, x0, y + 5, CT_ROW_BAR_W, h - 10);
        bmp_fill(CT_AMBER_BRIGHT, x0, y + h / 2 - 6, CT_ROW_BAR_W, 12);
        bmp_fill(CT_ROW_LINE, x0, y + h - 1, x1 - x0, 1);
    }
    else
    {
        bmp_fill(CT_ROW, x0, y, x1 - x0, h);
        bmp_fill(CT_ROW_LINE, x0, y + h - 1, x1 - x0, 1);
    }
}

void canon_theme_draw_scrollbar(int total, int visible, int first,
                                int list_focus)
{
    int x = CT_SCROLL_X;
    int y = CT_SCROLL_Y;
    int h = CT_SCROLL_H;
    int w = CT_SCROLL_W;

    /* faint gutter hairline that frames the scrolling viewport */
    bmp_fill(CT_DIVIDER, CT_LIST_X1 + 4, CT_ROWS_Y + 2, 1,
             CT_ROWS_MAIN * CT_ROW_H - 4);

    if (visible < 1) visible = 1;
    if (total <= visible)
        return;
    if (first < 0) first = 0;
    int range = total - visible;
    if (first > range) first = range;

    /* rounded-capsule track (1 px inset ends) */
    bmp_fill(CT_SCROLL_TRACK, x, y + 2, w, h - 4);
    bmp_fill(CT_SCROLL_TRACK, x + 1, y, w - 2, h);

    int thumb_h = h * visible / total;
    if (thumb_h < 34) thumb_h = 34;
    if (thumb_h > h) thumb_h = h;
    int thumb_y = y + (range > 0 ? (h - thumb_h) * first / range : 0);

    uint8_t col = list_focus ? CT_SCROLL_HI : CT_SCROLL_THUMB;
    bmp_fill(col, x, thumb_y + 2, w, thumb_h - 4);
    bmp_fill(col, x + 1, thumb_y, w - 2, thumb_h);
    /* 2 px grip notches at the vertical centre of the thumb */
    int grip_y = thumb_y + thumb_h / 2 - 3;
    uint8_t grip = list_focus ? CT_AMBER_SOFT : CT_AMBER_DIM;
    bmp_fill(grip, x + 2, grip_y, 2, 2);
    bmp_fill(grip, x + 2, grip_y + 4, 2, 2);
}

void canon_theme_draw_footer_base(int gold)
{
    (void)gold;
    bmp_fill(CT_FOOTER, CT_CONTENT_X, CT_FOOTER_Y,
             CT_SCREEN_W - CT_CONTENT_X, CT_FOOTER_H);
    bmp_fill(CT_FOOTER_LINE, CT_CONTENT_X, CT_FOOTER_Y,
             CT_SCREEN_W - CT_CONTENT_X, 1);
    bmp_fill(CT_AMBER, CT_CONTENT_X + 14, CT_FOOTER_Y + 7, 3, 20);
}

void canon_theme_draw_chevron(int x, int yc, int color)
{
    /* 2 px thick right-pointing chevron, 10 px tall */
    draw_line(x,     yc - 5, x + 6, yc,     color);
    draw_line(x,     yc - 4, x + 6, yc + 1, color);
    draw_line(x + 6, yc,     x,     yc + 5, color);
    draw_line(x + 6, yc + 1, x,     yc + 6, color);
}

void canon_theme_draw_picker_frame(int x0, int x1, int y, int h, int gold)
{
    (void)gold;
    /* 1 px amber-dim border, black card, 3 px amber top accent */
    bmp_fill(CT_AMBER_DIM, x0 - 1, y - 1, (x1 - x0) + 2, h + 2);
    bmp_fill(CT_BLACK, x0, y, x1 - x0, h);
    bmp_fill(CT_AMBER, x0, y, x1 - x0, 3);
}
