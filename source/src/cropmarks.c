// included in zebra.c
// always use cropmarkS in plural

static void bvram_mirror_clear();
static void clrscr_mirror();

static void cropmark_cache_update_signature();
static int cropmark_cache_is_valid();
static void default_movie_cropmarks();
static void black_bars();

void cropmark_clear_cache();

static struct bmp_file_t * cropmarks = 0;

/* Extended palette index used by the semi-transparent black border in the
 * cropmark BMPs.  Must be >= RGB_LUT_SIZE (80) for bmp_set_palette_rgba()
 * and < 0x80 because bvram_mirror uses bit 7 as its own marker. 127 is free. */
#define CROPMARK_SHADE_INDEX 127
#define CROPMARK_SHADE_ARGB  0xFF000000u  /* solid black fallback for non-ratio bitmap cropmarks */

static CONFIG_INT( "crop.enable", crop_enabled, 0);  // index of crop file
static CONFIG_INT( "crop.index", crop_index, 0); // index of crop file
static CONFIG_INT("crop.playback", cropmarks_play, 0);

/* Any Canon/Menu UI (or ML menu) sits above/alongside the overlay layer.
 * While it is visible, stop drawing cropmarks and clear what was already drawn
 * so the framing lines/shading never cover the UI. */
static int cropmark_ui_active(void)
{
    if (gui_menu_shown()) return 1;
    if (CURRENT_GUI_MODE) return 1;
#ifdef CURRENT_GUI_MODE_2
    if (CURRENT_GUI_MODE_2) return 1;
#endif
    return 0;
}

static int cropmark_cache_dirty = 1;
static int crop_dirty = 0; // redraw cropmarks after some time (unit: 0.1s)

/** Active cropmark index, or -1 when cropmarks are disabled.
 *  Exported so modules (fsgui) can show which framing overlay is in use. */
int cropmark_active_index(void)
{
    return crop_enabled ? crop_index : -1;
}

static int cropmarks_x = -1;
static int cropmarks_y = -1;

void crop_set_dirty(int value)
{
    crop_dirty = MAX(crop_dirty, value);
}

static int is_valid_cropmark_filename(char* filename)
{
    int n = strlen(filename);
    if ((n > 4) && (streq(filename + n - 4, ".BMP") || streq(filename + n - 4, ".bmp")) && (filename[0] != '.') && (filename[0] != '_'))
        return 1;
    return 0;
}

#define MAX_CROP_NAME_LEN 15
#define MAX_CROPMARKS 9
static int num_cropmarks = 0;
static int cropmarks_initialized = 0;
static char cropmark_names[MAX_CROPMARKS][MAX_CROP_NAME_LEN];

// Cropmark sorting code contributed by Nathan Rosenquist
static void sort_cropmarks()
{
    int i = 0;
    int j = 0;
    
    char aux[MAX_CROP_NAME_LEN];
    
    for (i=0; i<num_cropmarks; i++)
    {
        for (j=i+1; j<num_cropmarks; j++)
        {
            if (strcmp(cropmark_names[i], cropmark_names[j]) > 0)
            {
                strcpy(aux, cropmark_names[i]);
                strcpy(cropmark_names[i], cropmark_names[j]);
                strcpy(cropmark_names[j], aux);
            }
        }
    }
}

static void find_cropmarks()
{
    struct fio_file file;
    struct fio_dirent * dirent = FIO_FindFirstEx( "ML/CROPMKS/", &file );
    if( IS_ERROR(dirent) )
    {
        NotifyBox(2000, "ML/CROPMKS dir missing\n"
                        "Please copy all ML files!" );
        return;
    }
    int k = 0;
    do {
        if (file.mode & ATTR_DIRECTORY) continue; // is a directory
        if (is_valid_cropmark_filename(file.name))
        {
            if (k >= MAX_CROPMARKS)
            {
                NotifyBox(2000, "TOO MANY CROPMARKS (max=%d)", MAX_CROPMARKS);
                break;
            }
            snprintf(cropmark_names[k], MAX_CROP_NAME_LEN, "%s", file.name);
            k++;
        }
    } while( FIO_FindNextEx( dirent, &file ) == 0);
    FIO_FindClose(dirent);
    num_cropmarks = k;
    sort_cropmarks();
    cropmarks_initialized = 1;
}

/* Parse "2.35x1.bmp", "16x9.bmp", "1x1.bmp" into fixed-point (x1000). */
static int cropmark_parse_ratio_side(const char *s, int *used, uint32_t *out)
{
    uint32_t ip = 0, fp = 0, scale = 1;
    int i = 0, seen = 0;
    while (s[i] && s[i] != 'x' && s[i] != 'X' && s[i] != '.')
    {
        if (s[i] < '0' || s[i] > '9') return 0;
        ip = ip * 10u + (uint32_t)(s[i] - '0');
        i++; seen = 1;
    }
    if (s[i] == '.' && s[i + 1] >= '0' && s[i + 1] <= '9')
    {
        i++;
        while (s[i] >= '0' && s[i] <= '9')
        {
            if (scale < 10000u) { fp = fp * 10u + (uint32_t)(s[i] - '0'); scale *= 10u; }
            i++; seen = 1;
        }
    }
    if (!seen) return 0;
    *out = ip * 1000u + (scale > 1u ? (fp * 1000u + scale / 2u) / scale : 0u);
    *used = i;
    return *out > 0;
}

/* If the selected cropmark has a parseable ratio, return 1.  The display
 * resizer can then letterbox LiveView itself (under Canon UI, opaque black)
 * instead of painting an XCM overlay above the UI. */
int cropmark_lv_ratio(uint32_t *num, uint32_t *den)
{
    if (!cropmarks_initialized || !crop_enabled || num_cropmarks <= 0) return 0;
    if (!lv) return 0;
    if (PLAY_OR_QR_MODE) return 0;
    int idx = COERCE(crop_index, 0, num_cropmarks - 1);
    const char *n = cropmark_names[idx];
    int used = 0;
    uint32_t a = 0, b = 0;
    if (!cropmark_parse_ratio_side(n, &used, &a)) return 0;
    if (n[used] != 'x' && n[used] != 'X') return 0;
    int used2 = 0;
    if (!cropmark_parse_ratio_side(n + used + 1, &used2, &b)) return 0;
    if (a < 1 || b < 1) return 0;
    *num = a; *den = b;
    return 1;
}

/* ---- XPan-style native LiveView window cropmarks ------------------------
 * 直接照搬 XPan 模块 lv_rows_alt[] / lv_write_row() 的写法：
 *   AREA 保持全幅，只改 AREA 高度/window 高度/window 在 VRAM 的 y：
 *   w5(0x14)=win_h, w7(0x1C)=win_h, w11(0x2C)=y_pad+y_area。
 * 只写这 3 个字，w6/w8/w9/w10 一律不碰，避免像 v14 那样因运行时
 * 原厂改写 w6/w10 导致预检失败、连原本正常的横画幅也一起失效。
 * 3 行是 v9 真机确认能改变录像 LV 显示的行（LCD4/EVF1-14/EVF2-24）；
 * XPan 主行组留给 XPan 静态照片，不碰。 */
struct crop_lv_row {
    uint32_t addr;
    uint32_t win_w;        /* 库存窗口宽度，保持不变 */
    uint32_t area_h;       /* 该显示器的有效高度（600 / 682） */
    uint32_t y_pad;        /* VRAM 中的固定纵向边距 */
    uint32_t stock5, stock7, stock11;
};

static const struct crop_lv_row crop_lv_rows[] = {
    { 0x00022B5Cu,  900, 600,  0, 506, 506,  47 }, /* LCD 4    */
    { 0x00022D3Cu, 1024, 682,  0, 576, 576,  53 }, /* EVF1 14  */
    { 0x00022F1Cu,  900, 600, 84, 506, 506, 131 }, /* EVF2 24  */
};
#define CROP_LV_ROW_COUNT ((int)(sizeof(crop_lv_rows) / sizeof(crop_lv_rows[0])))
#define CROP_LV_FLUSH_ADDR 0x00022A98u
#define CROP_LV_FLUSH_SIZE 0x00000560u
#define CROP_LV_W5  0x14u
#define CROP_LV_W7  0x1Cu
#define CROP_LV_W11 0x2Cu

static void crop_lv_flush(void)
{
    extern void dcache_clean(uint32_t addr, uint32_t size);
    dcache_clean(CROP_LV_FLUSH_ADDR, CROP_LV_FLUSH_SIZE);
}

int cropmark_native_wanted(uint32_t *num, uint32_t *den)
{
#ifdef CONFIG_R8
    (void)num; (void)den;
    return 0; /* R8: drawn directly in ML own indexed overlay */
#else
    if (!cropmarks_initialized || !crop_enabled || num_cropmarks <= 0) return 0;
    if (PLAY_OR_QR_MODE) return 0;
    int idx = COERCE(crop_index, 0, num_cropmarks - 1);
    const char *n = cropmark_names[idx];
    int used = 0;
    uint32_t a = 0, b = 0;
    if (!cropmark_parse_ratio_side(n, &used, &a)) return 0;
    if (n[used] != 'x' && n[used] != 'X') return 0;
    int used2 = 0;
    if (!cropmark_parse_ratio_side(n + used + 1, &used2, &b)) return 0;
    if (a < 1 || b < 1) return 0;
    *num = a; *den = b;
    return 1;
#endif
}

/* 与 XPan lv_write_row() 备用行公式逐行等价：
 * raw_h = win_w * den / num；win_h 偶数向上取整；
 * y_area = (area_h - win_h) / 2；pos_y = y_pad + y_area。
 * 只写 w5（area_h）、w7（win_h）、w11（pos_y）三个字。 */
static int crop_lv_target(const struct crop_lv_row *r, uint32_t num, uint32_t den,
                          uint32_t out[3])
{
    uint32_t raw_h = (uint32_t)(((uint64_t)r->win_w * den + num / 2u) / num);
    uint32_t win_h = (raw_h + 1u) & ~1u;
    if (win_h > r->area_h) return 0; /* 比 16:9 更窄的竖向画幅不支持，保持原样 */
    uint32_t y_area = (r->area_h - win_h) / 2u;
    out[0] = win_h;                 /* w5 area_h */
    out[1] = win_h;                 /* w7 win_h  */
    out[2] = r->y_pad + y_area;     /* w11 pos_y */
    return 1;
}

static uint32_t crop_lv_rd(uint32_t a) { return *(volatile uint32_t *)a; }

int cropmark_native_is_applied(uint32_t num, uint32_t den)
{
    if (!num || !den) return 0;
    for (int i = 0; i < CROP_LV_ROW_COUNT; i++)
    {
        const struct crop_lv_row *r = &crop_lv_rows[i];
        uint32_t t[3];
        if (!crop_lv_target(r, num, den, t)) return 0;
        if (crop_lv_rd(r->addr + CROP_LV_W5) != t[0]) return 0;
        if (crop_lv_rd(r->addr + CROP_LV_W7) != t[1]) return 0;
        if (crop_lv_rd(r->addr + CROP_LV_W11) != t[2]) return 0;
    }
    return 1;
}

#define CROP_LV_WORD_COUNT 3
static const uint32_t crop_lv_offs[CROP_LV_WORD_COUNT] = {
    CROP_LV_W5, CROP_LV_W7, CROP_LV_W11
};
/* 运行时原厂/模式切换会改写行的基准值（例如照片 3:2 下变成 600/600/0），
 * 不能假定库存值是唯一合法基准。每次写入前把“当前值”缓存为基准，恢复时
 * 还原这份基准；若当前值还是我们上次写的值，则沿用旧基准，避免把旧目标
 * 当成基准。 */
static uint32_t crop_lv_base[CROP_LV_ROW_COUNT][CROP_LV_WORD_COUNT];
static uint32_t crop_lv_last[CROP_LV_ROW_COUNT][CROP_LV_WORD_COUNT];
static int crop_lv_base_valid = 0;

int cropmark_native_can_apply(uint32_t num, uint32_t den)
{
    if (!num || !den) return 0;
    for (int i = 0; i < CROP_LV_ROW_COUNT; i++)
    {
        uint32_t t[3];
        if (!crop_lv_target(&crop_lv_rows[i], num, den, t)) return 0;
    }
    return 1;
}

int cropmark_native_apply(uint32_t num, uint32_t den)
{
    uint32_t t[CROP_LV_ROW_COUNT][3];
    if (!num || !den) return 0;
    for (int i = 0; i < CROP_LV_ROW_COUNT; i++)
        if (!crop_lv_target(&crop_lv_rows[i], num, den, t[i])) return 0;

    for (int i = 0; i < CROP_LV_ROW_COUNT; i++)
    {
        const struct crop_lv_row *r = &crop_lv_rows[i];
        for (int k = 0; k < CROP_LV_WORD_COUNT; k++)
        {
            uint32_t addr = r->addr + crop_lv_offs[k];
            uint32_t cur = crop_lv_rd(addr);
            if (!(crop_lv_base_valid && cur == crop_lv_last[i][k]))
                crop_lv_base[i][k] = cur;
        }
    }
    crop_lv_base_valid = 1;
    for (int i = 0; i < CROP_LV_ROW_COUNT; i++)
    {
        const struct crop_lv_row *r = &crop_lv_rows[i];
        for (int k = 0; k < CROP_LV_WORD_COUNT; k++)
        {
            *(volatile uint32_t *)(r->addr + crop_lv_offs[k]) = t[i][k];
            crop_lv_last[i][k] = t[i][k];
        }
    }
    crop_lv_flush();
    return 1;
}

void cropmark_native_restore(uint32_t num, uint32_t den)
{
    if (!crop_lv_base_valid) return;
    for (int i = 0; i < CROP_LV_ROW_COUNT; i++)
    {
        const struct crop_lv_row *r = &crop_lv_rows[i];
        for (int k = 0; k < CROP_LV_WORD_COUNT; k++)
        {
            uint32_t addr = r->addr + crop_lv_offs[k];
            uint32_t cur = crop_lv_rd(addr);
            if (cur == crop_lv_last[i][k])
                *(volatile uint32_t *)addr = crop_lv_base[i][k];
        }
    }
    crop_lv_base_valid = 0;
    crop_lv_flush();
}

static void reload_cropmark()
{
    int i = crop_index;
    static int old_i = -1;
    if (i == old_i) return; 
    old_i = i;
    //~ bmp_printf(FONT_LARGE, 0, 100, "reload crop: %d", i);

    if (cropmarks)
    {
        void* old_crop = cropmarks;
        cropmarks = 0;
        free(old_crop);
    }

    cropmark_clear_cache();
    
    if (!num_cropmarks) return;
    i = COERCE(i, 0, num_cropmarks-1);
    char bmpname[100];
    snprintf(bmpname, sizeof(bmpname), "ML/CROPMKS/%s", cropmark_names[i]);
#ifdef FEATURE_VRAM_RGBA
    bmp_set_palette_rgba(CROPMARK_SHADE_INDEX, CROPMARK_SHADE_ARGB);
#endif
    cropmarks = bmp_load(bmpname,1);
    if (!cropmarks) bmp_printf(FONT_LARGE, 0, 50, "LOAD ERROR %d:%s   ", i, bmpname);
}

/* One combined menu entry: OFF, then each bitmap in sorted order. */
static void
crop_combined_toggle( void* priv, int sign )
{
    int n = num_cropmarks + 1;
    int cur = crop_enabled ? COERCE(crop_index, 0, num_cropmarks - 1) + 1 : 0;
    cur = MOD(cur + sign, n);
    crop_enabled = (cur != 0);
    if (crop_enabled) crop_index = cur - 1;
    crop_set_dirty(10);
    redraw();
}

/* R8 has Q and SET on the same physical button, so Cropmarks is a real
 * submenu (same as the charts): 开启 / Bitmap / options. */
static void crop_preview_notice(void)
{
    NotifyBox(2500, "仅预览不录入视频");
}

static void
crop_enable_toggle( void* priv, int sign )
{
    if (sign < 0)
    {
        crop_enabled = 0;
    }
    else if (sign == 0)
    {
        return;
    }
    else
    {
        crop_enabled = !crop_enabled;
    }
    crop_set_dirty(10);
    redraw();
    if (crop_enabled)
        crop_preview_notice();
}

static void
crop_bitmap_toggle( void* priv, int sign )
{
    if (num_cropmarks <= 0) return;
    crop_index = MOD(crop_index + sign, num_cropmarks);
    crop_set_dirty(10);
    redraw();
}

static MENU_UPDATE_FUNC(crop_enable_display)
{
    MENU_SET_VALUE(crop_enabled ? "ON" : "OFF");
}

/* Files are named like 2.35x1.bmp (x, because exFAT forbids ':');
 * show them in the menu using the usual ratio form 2.35:1. */
static void cropmark_display_name(int index, char *out, int size)
{
    if (!out || size <= 0) return;
    out[0] = 0;
    if (index < 0 || index >= num_cropmarks) return;
    const char *n = cropmark_names[index];
    int end = (int)strlen(n);
    if (end > 4 && (streq(n + end - 4, ".bmp") || streq(n + end - 4, ".BMP")))
        end -= 4;
    int j = 0;
    for (int i = 0; i < end && j + 1 < size; i++)
    {
        char c = n[i];
        out[j++] = (c == 'x') ? ':' : c;
    }
    out[j] = 0;
}

static MENU_UPDATE_FUNC(crop_combined_display)
{
    if (crop_enabled)
    {
        int index = COERCE(crop_index, 0, num_cropmarks - 1);
        char label[32];
        if (num_cropmarks) cropmark_display_name(index, label, sizeof(label));
        MENU_SET_VALUE("%s", num_cropmarks ? label : "N/A");
    }
    else
    {
        MENU_SET_VALUE("OFF");
    }
}

static MENU_UPDATE_FUNC(crop_display_submenu)
{
    int index = COERCE(crop_index, 0, num_cropmarks-1);
    MENU_SET_NAME("Bitmap");
    char label[32];
    if (num_cropmarks) cropmark_display_name(index, label, sizeof(label));
    MENU_SET_VALUE("%s", num_cropmarks ? label : "N/A");
    MENU_SET_ICON(MNI_DICE, (num_cropmarks<<16) + index);
}

#ifdef FEATURE_CROPMARKS
/* Single top-level entry in Movie: pressing SET or left/right cycles
 * OFF -> bitmap 1 -> ... -> bitmap 9 -> OFF.  Q submenu keeps the mode
 * options, but there is no separate Bitmap entry or preview box. */
static struct menu_entry cropmarks_menu[] = {
    {
        .name = "Cropmarks",
        .select = menu_open_submenu,
        .update = crop_combined_display,
        .icon_type = IT_SUBMENU,
        .help = "画幅遮幅：仅预览不录入视频",
        .help2 = "仅预览，不改变录制的视频文件。",
        .depends_on = DEP_GLOBAL_DRAW,
        .submenu_width = 710,
        .submenu_height = 250,
        .children =  (struct menu_entry[]) {
            {
                .name = "开启",
                .priv = &crop_enabled,
                .select = crop_enable_toggle,
                .update = crop_enable_display,
                .max = 1,
                .help = "开启画幅遮幅（仅预览，不录入视频）。",
            },
            {
                .name = "Bitmap",
                .priv = &crop_index,
                .select = crop_bitmap_toggle,
                .update = crop_display_submenu,
                .help = "选择画幅遮幅比例。",
            },
            {
                .name = "Show in PLAY mode",
                .priv = &cropmarks_play, 
                .max = 1,
                .help = "You may also have cropmarks in Playback mode.",
            },
            MENU_EOL
        },
    },
};
#endif

static void cropmark_draw_from_cache()
{
#ifdef FEATURE_VRAM_RGBA
    /* fsgui or another UI module may reuse index 127; refresh it before use */
    bmp_set_palette_rgba(CROPMARK_SHADE_INDEX, CROPMARK_SHADE_ARGB);
#endif
    uint8_t* B = bmp_vram();
    uint8_t* M = get_bvram_mirror();
    get_yuv422_vram();
    ASSERT(B);
    ASSERT(M);
    
    for (int i = os.y0; i < os.y_max; i++)
    {
        for (int j = os.x0; j < os.x_max; j++)
        {
            uint8_t p = B[BM(j,i)];
            uint8_t m = M[BM(j,i)];
            if (!(m & 0x80)) continue;
            if (p != 0 && p != 0x14 && p != 0x3 && p != m) continue;
            B[BM(j,i)] = m & ~0x80;
        }
    }
}

void cropmark_clear_cache()
{
#ifdef CONFIG_R8
    return; /* R8 overlay path does not use bvram_mirror */
#endif
#ifdef FEATURE_CROPMARKS
    BMP_LOCK(
        /* clear focus peaking, zebras, but leave the old cropmark */
        clrscr_mirror();
        
        /* default_movie_cropmarks needs the old cropmark info, for incremental redrawing */
        /* e.g. if the cropmark shifts a little, it won't redraw the entire thing */
        /* so don't delete it */
        //~ bvram_mirror_clear();
        
        /* fill bvram_mirror with new cropmarks */
        /* note: cropmark pixels are identified in mirror by 0x80 */
        /* this flag does not get transferred to real screen; it's only for mirror */
        default_movie_cropmarks();
    )
#endif
}

static int cropmarks_last_drawn_x = -1;
static int cropmarks_last_drawn_y = -1;

static void cropmarks_clear_last_frame()
{
    if (cropmarks_last_drawn_x != -1 && cropmarks_last_drawn_y != -1)
    {
        int x1 = (cropmarks_last_drawn_x >> 16);
        int x2 = (cropmarks_last_drawn_x & 0xFFFF);
        int y1 = (cropmarks_last_drawn_y >> 16);
        int y2 = (cropmarks_last_drawn_y & 0xFFFF);
        bmp_draw_rect(0, x1, y1, x2-x1, y2-y1);
        bmp_draw_rect(0, x1-1, y1-1, x2-x1+2, y2-y1+2);
        //~ draw_line(x1,y1,x2,y2,0);
        //~ draw_line(x1,y2,x2,y1,0);
        cropmarks_last_drawn_x = -1;
        cropmarks_last_drawn_y = -1;
    }
}

/* only for bitmap cropmarks: if there are any overriden cropmarks, show where they are */
static void cropmarks_draw_frame()
{
    if (cropmarks_x != -1 && cropmarks_y != -1)
    {
        int x1 = (cropmarks_x >> 16);
        int x2 = (cropmarks_x & 0xFFFF);
        int y1 = (cropmarks_y >> 16);
        int y2 = (cropmarks_y & 0xFFFF);
        bmp_draw_rect(COLOR_GRAY(70), x1, y1, x2-x1, y2-y1);
        bmp_draw_rect(COLOR_BLACK, x1-1, y1-1, x2-x1+2, y2-y1+2);
        //~ draw_line(x1,y1,x2,y2,COLOR_RED);
        //~ draw_line(x1,y2,x2,y1,COLOR_RED);
        cropmarks_last_drawn_x = cropmarks_x;
        cropmarks_last_drawn_y = cropmarks_y;
    }
}

static int cropmarks_last_x = -1;
static int cropmarks_last_y = -1;

static int cropmarks_frame_changed()    /* changed since last call to cropmarks_frame_save */
{
    return (cropmarks_last_x != cropmarks_x) || (cropmarks_last_y != cropmarks_y);
}

static void cropmarks_frame_save()
{
    cropmarks_last_x = cropmarks_x;
    cropmarks_last_y = cropmarks_y;
}

static int should_use_default_cropmarks()
{
    return 
        (!crop_enabled);
}


static void 
cropmark_draw()
{
#ifdef CONFIG_R8
    return; /* R8: r8_crop_step() draws semi-transparent bars */
#endif
    uint32_t win_num = 0, win_den = 0;
    if (cropmark_lv_ratio(&win_num, &win_den)) return; /* Canon window draws the bars */
    if (cropmark_ui_active()) return;
    if (!get_global_draw() && !cropmark_lv_extra_draw()) return;

    get_yuv422_vram(); // just to refresh VRAM params
    clear_lv_afframe_if_dirty();

    #ifdef FEATURE_GHOST_IMAGE
    if (transparent_overlay && !transparent_overlay_hidden && !PLAY_MODE)
    {
        show_overlay();
        zoom_overlay_dirty = 1;
        cropmark_cache_dirty = 1;
    }
    #endif
    crop_dirty = 0;

    reload_cropmark(); // reloads only when changed

    if (cropmarks_frame_changed())
    {
        cropmarks_clear_last_frame();
    }

    // this is very fast
    if (cropmark_cache_is_valid())
    {
        clrscr_mirror();
        cropmark_draw_from_cache();
        //~ bmp_printf(FONT_MED, 50, 50, "crop cached");
        //~ info_led_blink(5, 10, 10);
        goto end;
    }

    if (should_use_default_cropmarks())
    {
        // Cropmarks disabled (or not shown in this mode)
        // Generate and draw default cropmarks
        cropmark_cache_update_signature();
        cropmark_clear_cache();
        cropmark_draw_from_cache();
        //~ info_led_blink(5,50,50);
        goto end;
    }
    
    if (cropmarks) 
    {
        // Cropmarks enabled, but cache is not valid
        if (!lv) msleep(500); // let the bitmap buffer settle, otherwise ML may see black image and not draw anything (or draw half of cropmark)
        clrscr_mirror(); // clean any remaining zebras / peaking
        cropmark_cache_update_signature();
        bvram_mirror_clear();

        if (hdmi_code >= 5 && is_pure_play_movie_mode())
        {   // exception: cropmarks will have some parts of them outside the screen
            bmp_draw_scaled_ex(cropmarks, BMP_W_MINUS+1, BMP_H_MINUS - 50, 960, 640, bvram_mirror);
        }
        else
            bmp_draw_scaled_ex(cropmarks, os.x0, os.y0, os.x_ex, os.y_ex, bvram_mirror);
        //~ info_led_blink(5,50,50);
        //~ bmp_printf(FONT_MED, 50, 50, "crop regen");
        goto end;
    }

end:

    if (!should_use_default_cropmarks())
    {
        /* bitmap cropmarks and overriden default cropmarks? show a simple rectangle */
        cropmarks_draw_frame();
    }
    cropmarks_frame_save();
    cropmark_cache_dirty = 0;
    zoom_overlay_dirty = 1;
    crop_dirty = 0;
}

static int cropmark_cache_sig = 0;

static int cropmark_cache_get_signature()
{
    get_yuv422_vram(); // update VRAM params if needed
    int sig = 
        (
            should_use_default_cropmarks() 
                ? (cropmarks_x * 1601 + cropmarks_y * 481)          /* default cropmarks: they get burned in the bvram mirror */
                : (crop_index * 13579 + crop_enabled * 14567)       /* bitmap cropmarks: only the bitmap gets burned in the bvram mirror */
        )
        + (hdmi_code + EXT_MONITOR_RCA) * 315 +                     /* force redraw when changing display type (LCD, HDMI, SD) */
        os.x0*811 + os.y0*467 + os.x_ex*571 + os.y_ex*487 +         /* force redraw when bitmap parameters changed */
        (is_movie_mode() ? 113 : 0) + video_mode_resolution * 8765; /* force redraw when video resolution changed, or when switching between video and photo mode */
    return sig;
}

static void cropmark_cache_update_signature()
{
    cropmark_cache_sig = cropmark_cache_get_signature();
}

static int cropmark_cache_is_valid()
{
    if (cropmark_cache_dirty) return 0; // some other ML task asked for redraw
    if (hdmi_code >= 5 && PLAY_MODE) return 0; // unusual geometry - better force full redraw every time
    
    int sig = cropmark_cache_get_signature(); // video mode changed => needs redraw
    if (cropmark_cache_sig != sig) return 0;
    
    return 1; // everything looks alright
}

static void
cropmark_redraw()
{
#ifdef CONFIG_R8
    return; /* R8: r8_crop_step() handles cropmark overlay */
#endif
    if (!cropmarks_initialized) return;
    if (cropmark_ui_active()) return; 
    if (!zebra_should_run() && !PLAY_OR_QR_MODE && !cropmark_lv_extra_draw()) return;
    if (digic_zoom_overlay_enabled()) return;
    BMP_LOCK(
        cropmark_draw(); 
    )
}

#if 0
void draw_cropmark_area()
{
    get_yuv422_vram();
    bmp_draw_rect(COLOR_BLUE, os.x0, os.y0, os.x_ex, os.y_ex);
    draw_line(os.x0, os.y0, os.x_max, os.y_max, COLOR_BLUE);
    draw_line(os.x0, os.y_max, os.x_max, os.y0, COLOR_BLUE);
    
    bmp_draw_rect(COLOR_RED, HD2BM_X(0), HD2BM_Y(0), HD2BM_DX(vram_hd.width), HD2BM_DY(vram_hd.height));
    draw_line(HD2BM_X(0), HD2BM_Y(0), HD2BM_X(vram_hd.width), HD2BM_Y(vram_hd.height), COLOR_RED);
    draw_line(HD2BM_X(0), HD2BM_Y(vram_hd.height), HD2BM_X(vram_hd.width), HD2BM_Y(0), COLOR_RED);
}

void show_apsc_crop_factor()
{
    int x_ex_crop = os.x_ex * 10/16;
    int y_ex_crop = os.y_ex * 10/16;
    int x_off = (os.x_ex - x_ex_crop)/2;
    int y_off = (os.y_ex - y_ex_crop)/2;
    bmp_draw_rect(COLOR_WHITE, os.x0 + x_off, os.y0 + y_off, x_ex_crop, y_ex_crop);
    bmp_draw_rect(COLOR_BLACK, os.x0 + x_off + 1, os.y0 + y_off + 1, x_ex_crop - 2, y_ex_crop - 2);
}
#endif

static void black_bars()
{
    if (!get_global_draw()) return;
    if (!is_movie_mode()) return;
    if (video_mode_resolution > 1) return; // these are only for 16:9
    int i,j;
    uint8_t * const bvram = bmp_vram();
    get_yuv422_vram();
    ASSERT(bvram);
    for (i = os.y0; i < MIN(os.y_max+1, BMP_H_PLUS); i++)
    {
        if (i < os.y0 + os.off_169 || i > os.y_max - os.off_169)
        {
            int newcolor = (i < os.y0 + os.off_169 - 2 || i > os.y_max - os.off_169 + 2) ? COLOR_BLACK : COLOR_BG;
            for (j = os.x0; j < os.x_max; j++)
            {
                if (bvram[BM(j,i)] == COLOR_BG)
                    bvram[BM(j,i)] = newcolor;
            }
        }
    }
}

static void FAST default_movie_cropmarks()
{
    if (!get_global_draw()) return;
    if (!lv) return;
    if (!is_movie_mode())
    {
        /* no default cropmarks in photo mode */
        bvram_mirror_clear();
        return;
    }
    
    int x,y;
    uint8_t * const bvram = bmp_vram();
    if (!bvram) return;
    uint8_t * const bvram_mirror = get_bvram_mirror();
    get_yuv422_vram();
    if (!bvram_mirror) return;

    int crop_x = cropmarks_x;
    int crop_y = cropmarks_y;
    
    if(crop_x == -1 || crop_y == -1)
    {
        if(video_mode_resolution > 1) // 4:3
        {
            crop_x = ((os.x0 + os.off_43) << 16) | (os.x_max - os.off_43);
            crop_y = (os.y0 << 16) | os.y_max;
        }
        else
        {
            crop_x = (os.x0 << 16) | os.x_max;
            crop_y = ((os.y0 + os.off_169) << 16) | (os.y_max - os.off_169);
        }
    }
    
    /*
        doesn't work with HDMI, please fix that, I don't have it
    */
    for (y = os.y0; y < MIN(os.y_max+1, BMP_H_PLUS); y++)
    {
        int x1 = (crop_x >> 16);
        int x2 = (crop_x & 0xFFFF);
        int y1 = (crop_y >> 16);
        int y2 = (crop_y & 0xFFFF);
        
        bool draw = (y < y1 || y > y2);
        
        for (x = os.x0; x < os.x_max; x++)
        {
            int newcolor = 0;
            int newcolor_with_flag = 0;
            if(draw || (x < x1 || x > x2))
            {
                /* default cropmarks are black */
                /* border pixels should be brighter, to be visible in dark */
                int border = (x > x1-2 && x < x2+2 && y > y1-2 && y < y2+2);
                newcolor = border ? COLOR_GRAY(70) : COLOR_BLACK;
            }
            
            if (newcolor)
            {
                /* prevent zebras from drawing here */
                newcolor_with_flag = newcolor | 0x80;
            }

            int idx = BM(x,y);
            if (newcolor_with_flag != bvram_mirror[idx])
            {
                /* anything changed? */
                
                if (newcolor != bvram[idx] && (bvram_mirror[idx] & 0x80) && ((bvram_mirror[idx] & ~0x80) == bvram[idx]))
                {
                    /* pixel from the old cropmark? clear from the main screen too */
                    /* otherwise, cropmark_draw_from_cache will ignore those */
                    /* note: we could clear the entire screen, but redrawing everything looks ugly; incremental redraws look better */
                    bvram[idx] = 0;
                }
                
                bvram_mirror[idx] = newcolor_with_flag;
            }
        }
    }
}

void set_movie_cropmarks(int x, int y, int w, int h)
{
    x = COERCE(x, os.x0+1, os.x_max-1);
    y = COERCE(y, os.y0+2, os.y_max-2);
    w = COERCE(w, 0, os.x_max-2 - x);
    h = COERCE(h, 0, os.y_max-4 - y);
    cropmarks_x = (x << 16) | (x + w);
    cropmarks_y = (y << 16) | (y + h);
}

void reset_movie_cropmarks()
{
    cropmarks_x = cropmarks_y = -1;
}

static void cropmark_step()
{
#ifdef CONFIG_R8
    return; /* R8: r8_crop_step() handles cropmark overlay */
#endif
    /* cropmark frame changed and nobody asked for update? force an update now (once per second) */
    /* food for thought: could this replace the entire crop_set_dirty thingie? */
    static int aux = 0;
    static int was_drawable = 0;
    static int win_letterbox = 0;
    uint32_t win_num = 0, win_den = 0;
    int win_active = cropmark_lv_ratio(&win_num, &win_den);
    int ui = cropmark_ui_active();
    int drawable = lv && !ui && (zebra_should_run() || cropmark_lv_extra_draw());

    /* Ratio-named bitmap cropmarks are rendered by Canon's own display
     * window (same path as XPan / anamorphic preview): opaque black bars
     * below Canon UI, no ML overlay covering status icons. */
    if (win_active)
    {
        if (!win_letterbox)
        {
            BMP_LOCK( clrscr(); bvram_mirror_clear(); )
            cropmarks_last_drawn_x = cropmarks_last_drawn_y = -1;
            cropmark_cache_dirty = 1;
        }
        win_letterbox = 1;
        drawable = 0;
    }
    else if (win_letterbox)
    {
        win_letterbox = 0;
        was_drawable = 0;
        cropmark_cache_dirty = 1;
        crop_dirty = MAX(crop_dirty, 3);
    }

    /* Canon's own menu (or playback/display off) clears the ML overlay while it
     * is shown, and cropmark_ui_active() blocks cropmark drawing meanwhile.  When
     * LiveView becomes drawable again, force a full cache rebuild + redraw so
     * cropmarks come back immediately instead of staying missing. */
    if (drawable && !was_drawable)
    {
        crop_dirty = MAX(crop_dirty, 3);
        cropmark_cache_dirty = 1;
    }
    if (ui && was_drawable)
    {
        /* Remove stale cropmarks from ML's overlay immediately when a Canon
         * dialog/menu opens; otherwise they stay above the UI and block it. */
        BMP_LOCK( clrscr(); bvram_mirror_clear(); )
        cropmarks_last_drawn_x = cropmarks_last_drawn_y = -1;
        cropmark_cache_dirty = 1;
    }
    was_drawable = drawable;

    if (!crop_dirty && should_run_polling_action(RECORDING ? 500 : 100, &aux) && cropmarks_frame_changed())
    {
        crop_dirty = 1;
    }

    if (crop_dirty && drawable)
    {
        crop_dirty--;
        
        //~ bmp_printf(FONT_MED, 50, 100, "crop: cache=%d dirty=%d ", cropmark_cache_is_valid(), crop_dirty);

        // if cropmarks are disabled, we will still draw default cropmarks (fast)
        if (should_use_default_cropmarks()) 
            crop_dirty = MIN(crop_dirty, 2);
        
        // if cropmarks are cached, we can redraw them fast
        if (cropmark_cache_is_valid() && !should_draw_zoom_overlay() && !get_halfshutter_pressed())
            crop_dirty = MIN(crop_dirty, 2);
            
        if (crop_dirty == 0)
            cropmark_redraw();
    }
}
