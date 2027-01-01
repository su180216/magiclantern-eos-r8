/**\file
 * Draws an on-screen vectorscope (Canon Cinema EOS style graticule).
 */

#include "config.h"
#include "dryos.h"
#include "math.h"
#include "bmp.h"
extern uint32_t ml_refresh_display_needed;
#include "vram.h"
#include "menu.h"
#include "propvalues.h"

#ifdef FEATURE_VECTORSCOPE

/* runtime-configurable size */
#define vectorscope_width 256
#define vectorscope_height 256
/* 128 is also a good choice, but 256 is max. U and V are using that resolution */
#define VECTORSCOPE_WIDTH_MAX 256
#define VECTORSCOPE_HEIGHT_MAX 256

static CONFIG_INT( "vectorscope.draw", vectorscope_draw, 0);
static CONFIG_INT( "vectorscope.gain", vectorscope_gain, 0);
static CONFIG_INT( "vectorscope.size", vectorscope_size_preset, 1); /* 0=Small,1=Medium,2=Large */
static CONFIG_INT( "vectorscope.pos", vectorscope_pos_preset, 0);   /* 0=TL,1=TR,2=BL,3=BR */

/* extra palette entries (120 = shared overlay bg, 127 = cropmarks).
 * Colour/alpha pairs are registered before every draw. */
#define VS_IDX_GRID   CUI_COL_AMBER       /* outer ring / target boxes accent */
#define VS_IDX_TR0    CUI_COL_TRACE_DIM
#define VS_IDX_TR1    CUI_COL_TRACE_DIM
#define VS_IDX_TR2    CUI_COL_TRACE_MID
#define VS_IDX_TR3    CUI_COL_TRACE_MID
#define VS_IDX_TR4    CUI_COL_TRACE_HOT

static void vectorscope_apply_palette(void)
{
#ifdef FEATURE_VRAM_RGBA
    bmp_set_overlay_bg();   /* shared Canon palette: amber graticule + gray/white trace */
#endif
}

static void vectorscope_preset_place(int pos, int w, int h, int *x, int *y)
{
    const int margin = 4;
    const int top_margin = 44;      /* keep clear of Canon's top info bar / header */
    int bottom_reserve = 44;
    if (!lv) bottom_reserve = 4;
    int bottom_y = os.y_max - bottom_reserve - h;
    if (bottom_y < top_margin) bottom_y = os.y_max - h;
    if (bottom_y < 0) bottom_y = 0;
    pos = COERCE(pos, 0, 3);
    *x = (pos & 1) ? (os.x_max - w - margin) : (os.x0 + margin);
    *y = (pos & 2) ? bottom_y : (os.y0 + top_margin);
    if (*x < 0) *x = 0;
    if (*y < 0) *y = 0;
    if (*x + w > os.x_max) *x = os.x_max - w;
    if (*x < 0) *x = 0;
}

static int vectorscope_draw_size(int *w, int *h)
{
    static const int sizes[3] = {160, 256, 360};
    int s = sizes[COERCE(vectorscope_size_preset, 0, 2)];
    *w = s; *h = s;
    return s;
}

static uint8_t *vectorscope = NULL;

/* helper to draw <count> pixels at given position. no wrap checks when <count> is greater 1 */
static void 
vectorscope_putpixels(uint8_t *bmp_buf, int x_pos, int y_pos, uint8_t color, uint8_t count)
{
    int pos = x_pos + y_pos * vectorscope_width;

    while(count--)
    {
        bmp_buf[pos++] = 255 - color;
    }
}

/* another helper that draws a color dot at given position.
   <xc> and <yc> specify the center of our scope graphic.
   <frac_x> and <frac_y> are in 1/2048th units and specify the relative dot position.
 */
static void 
vectorscope_putblock(uint8_t *bmp_buf, int xc, int yc, uint8_t color, int32_t frac_x, int32_t frac_y)
{
    int x_pos = xc + (((int32_t)vectorscope_width * frac_x) >> 12);
    int y_pos = yc + ((-(int32_t)vectorscope_height * frac_y) >> 12);

    vectorscope_putpixels(bmp_buf, x_pos + 0, y_pos - 4, color, 1);
    vectorscope_putpixels(bmp_buf, x_pos + 0, y_pos + 4, color, 1);

    vectorscope_putpixels(bmp_buf, x_pos - 3, y_pos - 3, color, 7);
    vectorscope_putpixels(bmp_buf, x_pos - 3, y_pos - 2, color, 7);
    vectorscope_putpixels(bmp_buf, x_pos - 3, y_pos - 1, color, 7);
    vectorscope_putpixels(bmp_buf, x_pos - 4, y_pos + 0, color, 9);
    vectorscope_putpixels(bmp_buf, x_pos - 3, y_pos + 1, color, 7);
    vectorscope_putpixels(bmp_buf, x_pos - 3, y_pos + 2, color, 7);
    vectorscope_putpixels(bmp_buf, x_pos - 3, y_pos + 3, color, 7);
}

static void
vectorscope_clear()
{
    if(vectorscope != NULL)
    {
        bzero32(vectorscope, vectorscope_width * vectorscope_height * sizeof(uint8_t));
    }
}

static void
vectorscope_init()
{
    if(vectorscope == NULL)
    {
        vectorscope = malloc(VECTORSCOPE_WIDTH_MAX * VECTORSCOPE_HEIGHT_MAX * sizeof(uint8_t));
        vectorscope_clear();
    }
}

static int vectorscope_coord_uv_to_pos(int U, int V)
{
    /* convert YUV to vectorscope position */
    V *= vectorscope_height;
    V >>= 8;
    V += vectorscope_height >> 1;

    U *= vectorscope_width;
    U >>= 8;
    U += vectorscope_width >> 1;

    int pos = U + V * vectorscope_width;
    
    return pos;
}

void vectorscope_addpixel(uint8_t y, int8_t u, int8_t v)
{
    if(vectorscope == NULL)
    {
        return;
    }
    
    int V = -v << vectorscope_gain;
    int U = u << vectorscope_gain;
    
    int r = U*U + V*V;
    const int r_sqrt = (int)sqrtf(r);
    if (r > 124*124)
    {
        /* almost out of circle, mark it with red */
        for (int R = 124; R < 128; R++)
        {
            int c = U * R / r_sqrt;
            int s = V * R / r_sqrt;
            int pos = vectorscope_coord_uv_to_pos(c, s);
            vectorscope[pos] = 255 - COLOR_RED;
        }
    }
    else
    {
        if (vectorscope_gain)
        {
            /* simulate better resolution */
            U += rand()%2;
            V += rand()%2;
        }
        
        int pos = vectorscope_coord_uv_to_pos(U, V);
        
        /* increase luminance at this position. when reaching 4*0x2A, we are at maximum. */
        if(vectorscope[pos] < (0x2A << 2))
        {
            vectorscope[pos]++;
        }
    }
}

/* ---- Canon Cinema EOS style vectorscope drawing helpers ---- */

/* 5x7 bold-ish OSD glyphs (only the letters needed for the colour targets) */
struct vs_glyph { char c; uint8_t rows[7]; };
static const struct vs_glyph vs_glyphs[] =
{
    { 'R', { 0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11 } },
    { 'G', { 0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0E } },
    { 'B', { 0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E } },
    { 'C', { 0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E } },
    { 'Y', { 0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04 } },
    { 'M', { 0x11, 0x1B, 0x15, 0x11, 0x11, 0x11, 0x11 } },
    { 'L', { 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F } },
};

static void vs_putpx(uint8_t *bvram, int x0, int y0, int w, int h, int x, int y, uint8_t c)
{
    if (x < x0 || y < y0 || x >= x0 + w || y >= y0 + h) return;
    bvram[x + y * BMPPITCH] = c;
}

static int vs_draw_glyph(uint8_t *bvram, int x0, int y0, int w, int h, int x, int y, char c, int scale, uint8_t color)
{
    for (unsigned g = 0; g < COUNT(vs_glyphs); g++)
    {
        if (vs_glyphs[g].c != c) continue;
        for (int row = 0; row < 7; row++)
        {
            uint8_t bits = vs_glyphs[g].rows[row];
            for (int col = 0; col < 5; col++)
            {
                if (!(bits & (0x10 >> col))) continue;
                for (int sy = 0; sy < scale; sy++)
                    for (int sx = 0; sx < scale; sx++)
                    {
                        /* 1px black keyline for readability over bright scenes */
                        vs_putpx(bvram, x0, y0, w, h, x + col*scale + sx + 1, y + row*scale + sy + 1, COLOR_BLACK);
                        vs_putpx(bvram, x0, y0, w, h, x + col*scale + sx, y + row*scale + sy, color);
                    }
            }
        }
        return 5 * scale;
    }
    return 0;
}

static int vs_draw_label(uint8_t *bvram, int x0, int y0, int w, int h, int x, int y, const char *s, int scale, uint8_t color)
{
    int start = x;
    while (*s)
    {
        x += vs_draw_glyph(bvram, x0, y0, w, h, x, y, *s++, scale, color) + scale;
    }
    return x - start;
}

static void vs_draw_box(uint8_t *bvram, int x0, int y0, int w, int h, int bx, int by, int bs, int thick, uint8_t color)
{
    for (int t = 0; t < thick; t++)
    {
        int l = bx - bs + t, r = bx + bs - t;
        int tp = by - bs + t, bt = by + bs - t;
        for (int x = l; x <= r; x++)
        {
            vs_putpx(bvram, x0, y0, w, h, x, tp, color);
            vs_putpx(bvram, x0, y0, w, h, x, bt, color);
        }
        for (int y = tp; y <= bt; y++)
        {
            vs_putpx(bvram, x0, y0, w, h, l, y, color);
            vs_putpx(bvram, x0, y0, w, h, r, y, color);
        }
    }
}

static uint8_t vs_trace_index(uint8_t b)
{
    if (b == 0) return 0;
    if (b == (uint8_t)(255 - COLOR_RED)) return COLOR_RED;  /* out-of-gamut marker */
    if (b < 6)  return VS_IDX_TR0;
    if (b < 18) return VS_IDX_TR1;
    if (b < 40) return VS_IDX_TR2;
    if (b < 80) return VS_IDX_TR3;
    return VS_IDX_TR4;
}

/* Draw the vectorscope buffer into the framebuffer.  The buffer stays at its
 * native 256x256 resolution; the user-configurable size only controls the
 * on-screen destination size.  The graticule follows Canon's cinema scopes:
 * translucent dark panel, amber circle + crosshair + skin-tone line, six
 * colour-coded target boxes with short labels, bright trace. */
static void
vectorscope_draw_image(uint32_t x_origin, uint32_t y_origin)
{
    cui_bg_update();
    if(vectorscope == NULL)
    {
        return;
    }

    uint8_t * const bvram = bmp_vram();
    if (!bvram)
    {
        return;
    }

    vectorscope_apply_palette();

    int out_w = vectorscope_width, out_h = vectorscope_height;
    vectorscope_draw_size(&out_w, &out_h);
    if ((int)x_origin < 0) x_origin = 0;
    if ((int)y_origin < 0) y_origin = 0;
    if ((int)x_origin + out_w > 720) out_w = 720 - (int)x_origin;
    if ((int)y_origin + out_h > 480) out_h = 480 - (int)y_origin;
    if (out_w < 32 || out_h < 32) return;
    x_origin &= ~3;

    const int cx = out_w / 2;
    const int cy = out_h / 2;
    const int R = (MIN(out_w, out_h) * 46) / 100;   /* circle radius (pixels) */
    /* graticule coordinates below are normalised to radius 128 */
    const int R2 = 128 * 128;
    const int Ri2 = 126 * 126;                      /* 2px circle stroke */

    /* precompute source X and destination dx^2 tables (avoids divides per pixel) */
    int16_t sx_map[480];
    int32_t dx2_map[480];
    for (int ox = 0; ox < out_w; ox++)
    {
        sx_map[ox] = (int16_t)((ox * vectorscope_width) / out_w);
        int dx = ox - cx;
        /* scale dx to circle radius so graticule is independent of size */
        int sdx = dx * 128 / (R > 0 ? R : 1);
        dx2_map[ox] = sdx * sdx;
    }

    for (int oy = 0; oy < out_h; oy++)
    {
        int sy = (oy * vectorscope_height) / out_h;
        uint8_t * row = &bvram[x_origin + ((int)y_origin + oy) * BMPPITCH];
        const uint8_t * trow = &vectorscope[sy * vectorscope_width];
        int dy = oy - cy;
        int sdy = dy * 128 / (R > 0 ? R : 1);
        int32_t dy2 = sdy * sdy;

        for (int ox = 0; ox < out_w; ox++)
        {
            uint8_t px = cui_bg_at((int)x_origin + ox, (int)y_origin + oy);
            int32_t d2 = dx2_map[ox] + dy2;

            if (d2 <= R2)
            {
                int dx = ox - cx;
                /* 2px outer circle in Canon amber */
                if (d2 > Ri2)
                {
                    px = VS_IDX_GRID;
                }
                else
                {
                    /* 1px crosshair, dimmed amber */
                    if (ABS(dx) == 0 || ABS(dy) == 0)
                    {
                        px = CUI_COL_AMBER_DIM;
                    }
                    /* skin tone line: 123 deg in U/V plane, from centre outwards,
                     * 2px wide using fixed-point perpendicular distance */
                    else
                    {
                        int along = -545 * dx - 839 * dy;
                        if (along > 0)
                        {
                            int dist = 839 * dx - 545 * dy;
                            if (ABS(dist) <= 950) px = CUI_COL_AMBER_DIM;
                        }
                    }
                }
            }

            uint8_t b = trow[sx_map[ox]];
            if (b)
            {
                uint8_t ti = vs_trace_index(b);
                if (ti) px = ti;
            }
            row[ox] = px;
        }
    }

    /* six colour target boxes + labels, Canon cinema scope style */
    static const struct { int16_t fx, fy; uint8_t color; const char *name; } targets[6] =
    {
        { -302,  1259, COLOR_RED,      "R"  },   /* red     */
        { -893,   204, COLOR_YELLOW,   "YL" },   /* yellow  */
        { -593, -1055, COLOR_GREEN1,   "G"  },   /* green   */
        {  301, -1259, COLOR_CYAN,     "CY" },   /* cyan    */
        {  895,  -204, COLOR_BLUE,     "B"  },   /* blue    */
        {  592,  1055, COLOR_MAGENTA,  "MG" },   /* magenta */
    };
    int bs = R / 13;
    if (bs < 3) bs = 3;
    int thick = (bs >= 6) ? 2 : 1;
    int scale = (out_w >= 260) ? 2 : 1;

    for (int i = 0; i < 6; i++)
    {
        int bx = cx + ((int)targets[i].fx * out_w) / 4096;
        int by = cy - ((int)targets[i].fy * out_h) / 4096;
        vs_draw_box(bvram, x_origin, y_origin, out_w, out_h, bx, by, bs, thick, targets[i].color);

        int len = strlen(targets[i].name) * (5 * scale + scale) - scale;
        int lx = bx, ly = by;
        if (i == 0) { lx = bx - bs - len - 2; ly = by - 7 * scale / 2; }        /* R  : left */
        else if (i == 1) { lx = bx + bs + 2; ly = by - 7 * scale / 2; }        /* YL : right */
        else if (i == 2) { lx = bx - bs - len - 2; ly = by - 7 * scale / 2; }  /* G  : left */
        else if (i == 3) { lx = bx + bs + 2; ly = by - 7 * scale / 2; }        /* CY : right */
        else if (i == 4) { lx = bx + bs + 2; ly = by - 7 * scale / 2; }        /* B  : right */
        else { lx = bx - bs - len - 2; ly = by - 7 * scale / 2; }              /* MG : left */
        vs_draw_label(bvram, x_origin, y_origin, out_w, out_h, lx, ly, targets[i].name, scale, CUI_COL_SOFT_WHITE);
    }

    /* subtle 1px frame border (soft white) */
    for (int x = 0; x < out_w; x++)
    {
        vs_putpx(bvram, x_origin, y_origin, out_w, out_h, x_origin + x, y_origin, CUI_COL_GRID_STRONG);
        vs_putpx(bvram, x_origin, y_origin, out_w, out_h, x_origin + x, y_origin + out_h - 1, CUI_COL_GRID_STRONG);
    }
    for (int y = 0; y < out_h; y++)
    {
        vs_putpx(bvram, x_origin, y_origin, out_w, out_h, x_origin, y_origin + y, CUI_COL_GRID_STRONG);
        vs_putpx(bvram, x_origin, y_origin, out_w, out_h, x_origin + out_w - 1, y_origin + y, CUI_COL_GRID_STRONG);
    }
    ml_refresh_display_needed = 1;
}

static MENU_UPDATE_FUNC(vectorscope_update)
{
    if (vectorscope_draw && vectorscope_gain)
        MENU_SET_VALUE("ON, 2x");
}

int vectorscope_should_draw()
{
    return vectorscope_draw;
}

void vectorscope_request_draw(int flag)
{
    vectorscope_draw = flag;
}

void vectorscope_start()
{
    vectorscope_init();
    vectorscope_clear();
}

void vectorscope_redraw()
{
    if(vectorscope_draw)
    {
        int w = 0, h = 0, x = 0, y = 0;
        vectorscope_draw_size(&w, &h);
        vectorscope_preset_place(vectorscope_pos_preset, w, h, &x, &y);
        BMP_LOCK( vectorscope_draw_image(x, y); )
    }
}

static struct menu_entry vectorscope_menus[] = {
    #ifdef FEATURE_VECTORSCOPE
    {
        .name = "Vectorscope",
        .select = menu_open_submenu,
        .icon_type = IT_SUBMENU,
        .update = vectorscope_update,
        .help = "Shows color distribution as U-V plot. For grading & WB.",
        .depends_on = DEP_GLOBAL_DRAW | DEP_EXPSIM,
        .children =  (struct menu_entry[]) {
            {
                .name = "开启",
                .priv = &vectorscope_draw,
                .max = 1,
                .help = "开启矢量示波器。",
            },
            {
                .name = "Size",
                .priv = &vectorscope_size_preset,
                .max = 2,
                .choices = CHOICES("Small", "Medium", "Large"),
                .icon_type = IT_SIZE,
                .help = "Vectorscope size preset.",
            },
            {
                .name = "Position",
                .priv = &vectorscope_pos_preset,
                .max = 3,
                .choices = CHOICES("Top left", "Top right", "Bottom left", "Bottom right"),
                .icon_type = IT_DICE,
                .help = "Vectorscope screen position.",
            },
            {
                .name = "UV scaling",
                .priv = &vectorscope_gain, 
                .max = 1,
                .choices = (const char *[]) {"OFF", "2x", "4x"},
                .help = "Scaling for input signal (useful with flat picture styles).",
            },
            MENU_EOL
        },
    },
    #endif
};

static void vectorscope_feature_init()
{
    menu_add( "Overlay", vectorscope_menus, COUNT(vectorscope_menus) );
    menu_move_entry_to_front("Overlay", "Vectorscope");
}

INIT_FUNC(__FILE__, vectorscope_feature_init);

#endif // FEATURE_VECTORSCOPE
