/* zzmenusort - reorder existing Magic Lantern menu entries only.
 *
 * This module never adds/removes entries, changes names, values, choices,
 * callbacks, visibility flags or menu paths.  It re-links the existing
 * prev/next entry chains so frequently used entries appear first and rarely
 * used ones last, using the card's MENUS.CFG usage counters as a guide.
 *
 * Loaded last (name starts with zz) so every other module's entries exist.
 * No SD writes, no patches, no hooks, no background task.
 */
#include <dryos.h>
#include <module.h>
#include <menu.h>
#include <bmp.h>
#include <string.h>
#include <stdint.h>

extern struct menu * menu_get_root(void);

#define MAX_ENTRIES 160
#define PATH_SEP '\x1f'
#define S "\037"

static struct menu_entry * arr[MAX_ENTRIES];
static struct menu_entry * out[MAX_ENTRIES];
static unsigned char used[MAX_ENTRIES];

/* ---------- Movie: user-pinned top five, then remaining module entries
 *            by MENUS.CFG usage, then common core entries; remaining core
 *            entries follow in their original order. ---------- */
static const char *ord_movie[] =
{
    /* user-requested fixed top: RAW toggle 4th, RAW settings right after it */
    "10bit 709 direct",
    "709 Film LUT",
    "4K Low Bitrate",
    "Open Gate",
    "RAW",
    "RAW settings",
    "RAW 设置",
    "Log Live LUT",
    "Cropmarks",
    /* remaining module entries, highest MENUS.CFG usage first */
    "Overheat bypass",
    "Gyro Lite (GCSV)",
    "Canon histogram keep",
    "Temp HUD",
    "Anamorphic",
    "HDMI Dual Recording",
    /* common core movie controls */
    "FPS override",
    "Movie crop mode",
    "Movie Record",
    "Bit Rate",
};

static const char *ord_raw_settings[] =
{
    "CRM settings",
    "RAW setting",
    "H.264 proxy",
    "Memory",
    "RAW debug",
};

static const char *ord_raw_setting[] =
{
    "Preview",
    "Rec trigger",
    "Pre-record",
    "Card Spanning",
    "Digital dolly",
};

static const char *ord_mlv_settings[] =
{
    "CRX size",       /* most used raw format value */
    "Resolution",
    "Max area",
    "Aspect ratio",
    "Sound in MLV",
};

static const char *ord_crm_settings[] =
{
    "CRM size",
    "Sound in CRM",
};

static const char *ord_raw_debug[] =
{
    "Standby low res",  /* shooting setting first */
    "Playback",
    "Show graph",
    "Sync beep",
    "Show EDMAC",
    "Sensor readout",
    "CRX status on LCD",
};

static const char *ord_memory[] =
{
    "Use DRAM3 memory",
    "Card warm-up",
    "Use SRM memory",
    "Small hacks",
};

static const char *ord_lowbr[] =
{
    "Enable low bitrate",
    "Target bitrate",
    "Scale ratio",
    "Last bitrate report",
    "Restore stock now",
};

static const char *ord_opengate[] =
{
    "开关",
    "帧率",
    "码率",
};

static const char *ord_lvlut[] =
{
    "Enable",
    "LUT file",
    "Refresh .cube List",
};

static const char *ord_gyrolite[] =
{
    "Gyro Lite enable",
    "Gyro sample rate",
    "Gyro bias X",
    "Gyro bias Y",
    "Gyro bias Z",
    "Gyro save toast",
    "Gyrolite status",
};

static const char *ord_heatbyp[] =
{
    "Overheat bypass switch",
    "Poweroff dialog hook",
    "Temperature 0..5",
    "GUI bar refresh (0)",
};

static const char *ord_histkeep[] =
{
    "Hist keep enable",
    "Histo keep mode",
};

static const char *ord_temphud[] =
{
    "Temp HUD enable",
    "Temp layout",
    "Temp position",
    "Temp Y fine tune",
    "Temp only while REC",
};

static const char *ord_recbeep[] =
{
    "Enabled",
    "Test start sound",
    "Test stop sound",
    "Beep status",
};

static const char *ord_hdmidual[] =
{
    "Enable dual-screen recording",
};

/* ---------- Shoot / Film / Audio / Expo / Overlay / Focus / Prefs ---------- */

static const char *ord_shoot[] =
{
    "Film Live LUT",       /* 1: 实时LUT与胶片滤镜 */
    "照片画幅（XPan）",     /* 2: XPan */
    "Film Post",           /* 3: 胶片后期 */
    "Shoot Preferences",
    "Intervalometer",
    "Bulb Timer",
    "Advanced Bracket",
    "Motion Detect",
    "LCDsensor Remote",
    "Mirror Lockup",
    "Flash Tweaks",
    "Audio RemoteShot",
    "Voice Tags",
};

static const char *ord_filmlut[] =
{
    "Enable",
    "Film / LUT",
    "Refresh .cube List",
};

static const char *ord_filmpost[] =
{
    "Auto after shot",
    "Process latest JPG",
    "Post Aspect (JPG)",
    "Post Film Grain",
    "Post Halation",
};

static const char *ord_audio[] =
{
    "Startup sound",
    "Shutter sound",
    "Half-shutter sound",
    "Recording beep",
    "Gain (%)",
    "Rescan ML/SOUNDS",
    "Analog Gain",
    "Digital Gain",
    "Input source",
    "Wind Filter",
    "Headphone Mon.",
    "Headphone Volume",
    "Mic Power",
    "Sound Recorder",
    "Speaker Volume",
    "Beep, test tones",
};

static const char *ord_expo[] =
{
    "Picture Style",
    "White Balance",
    "ISO",
    "Shutter",
    "Aperture",
    "Expo. Presets",
    "Expo. Lock",
    "ML exposure control",
};

static const char *ord_overlay[] =
{
    "Global Draw",
    "Zebras",
    "Focus Peak",
    "ML Info Bars",
    "Histogram",
    "Waveform",
    "Vectorscope",
    "False color",
    "Spotmeter",
    "Magic Zoom",
    "Ghost image",
    "Level Indicator",
    "Show Overlay FPS",
    "LV Display Presets",
    "Cropmarks",
};

static const char *ord_focus[] =
{
    "Focus Settings",
    "Rack Focus",
    "Focus Stacking",
    "Follow Focus",
    "Focus End Point",
    "Trap Focus",
    "DOF Settings",
    "AFMA",
};

static const char *ord_prefs[] =
{
    "Config options",
    "Customize Menus",
    "Lens Info Prefs",
    "Powersave in LiveView",
    "Card options",
    "FlexInfo Settings",
    "GPS Power Save",
};

struct sort_rule
{
    const char *path;
    const char *const *names;
    int count;
};

#define RULE(path, list) { path, list, (int)(sizeof(list) / sizeof((list)[0])) }

static const struct sort_rule rules[] =
{
    RULE("Movie", ord_movie),
    RULE("Movie" S "RAW settings", ord_raw_settings),
    RULE("Movie" S "RAW settings" S "RAW setting", ord_raw_setting),
    RULE("Movie" S "RAW settings" S "MLV settings", ord_mlv_settings),
    RULE("Movie" S "RAW settings" S "CRM settings", ord_crm_settings),
    RULE("Movie" S "RAW settings" S "RAW debug", ord_raw_debug),
    RULE("Movie" S "RAW settings" S "Memory", ord_memory),
    RULE("Movie" S "4K Low Bitrate", ord_lowbr),
    RULE("Movie" S "Open Gate", ord_opengate),
    RULE("Movie" S "Log Live LUT", ord_lvlut),
    RULE("Movie" S "Gyro Lite (GCSV)", ord_gyrolite),
    RULE("Movie" S "Overheat bypass", ord_heatbyp),
    RULE("Movie" S "Canon histogram keep", ord_histkeep),
    RULE("Movie" S "Temp HUD", ord_temphud),
    RULE("Audio" S "Recording beep", ord_recbeep),
    RULE("Movie" S "HDMI Dual Recording", ord_hdmidual),
    RULE("Shoot", ord_shoot),
    RULE("Shoot" S "Film Live LUT", ord_filmlut),
    RULE("Shoot" S "Film Post", ord_filmpost),
    RULE("Audio", ord_audio),
    RULE("Expo", ord_expo),
    RULE("Overlay", ord_overlay),
    RULE("Focus", ord_focus),
    RULE("Prefs", ord_prefs),
};

static struct menu * find_top_menu(const char *name)
{
    for (struct menu * m = menu_get_root(); m; m = m->next)
    {
        if (!IS_SUBMENU(m) && m->name && strcmp(m->name, name) == 0)
            return m;
    }
    return NULL;
}

static struct menu * find_child_submenu(struct menu * parent, const char * entry_name)
{
    if (!parent)
        return NULL;

    struct menu_entry * e = NULL;
    for (e = parent->children; e; e = e->next)
    {
        if (e->name && e->children && strcmp(e->name, entry_name) == 0)
            break;
    }
    if (!e)
        return NULL;

    for (struct menu * m = menu_get_root(); m; m = m->next)
    {
        if (IS_SUBMENU(m) && m->parent_entry == e)
            return m;
    }
    return NULL;
}

static struct menu * resolve_path(const char * path)
{
    char seg[64];
    const char * p = path;
    struct menu * cur = NULL;
    int depth = 0;

    while (p && *p)
    {
        const char * q = strchr(p, PATH_SEP);
        size_t len = q ? (size_t)(q - p) : strlen(p);
        if (len == 0 || len >= sizeof(seg))
            return NULL;
        memcpy(seg, p, len);
        seg[len] = 0;

        cur = (depth == 0) ? find_top_menu(seg) : find_child_submenu(cur, seg);
        if (!cur)
            return NULL;

        if (!q)
            break;
        p = q + 1;
        depth++;
    }
    return cur;
}

/* Re-link one menu's existing entries according to names[].
 * Unlisted entries keep their original relative order after listed ones.
 * Hidden MENU_PLACEHOLDER slots (present in Shoot/Overlay) stay at their
 * original positions; only real entries are sorted into the remaining slots.
 * Returns 1 if the list was changed, 0 if untouched, -1 if skipped. */
static int sort_one_menu(struct menu * m, const char *const * names, int n)
{
    if (!m || !m->children)
        return -1;

    int cnt = 0;
    for (struct menu_entry * e = m->children; e; e = e->next)
    {
        if (cnt >= MAX_ENTRIES)
            return -1;          /* unexpectedly huge menu: leave untouched */
        arr[cnt++] = e;
    }
    if (cnt < 2)
        return -1;

    memset(used, 0, sizeof(used));
    int outn = 0;

    /* Pick listed real entries first (never placeholders). */
    for (int k = 0; k < n; k++)
    {
        for (int i = 0; i < cnt; i++)
        {
            if (!used[i] && !arr[i]->placeholder && arr[i]->name &&
                strcmp(arr[i]->name, names[k]) == 0)
            {
                used[i] = 1;
                out[outn++] = arr[i];
                break;
            }
        }
    }
    /* Then every remaining real entry in original relative order. */
    for (int i = 0; i < cnt; i++)
    {
        if (!used[i] && !arr[i]->placeholder)
        {
            used[i] = 1;
            out[outn++] = arr[i];
        }
    }

    /* Rebuild full slot array: placeholders stay exactly where they were. */
    struct menu_entry * final[MAX_ENTRIES];
    int oi = 0;
    for (int i = 0; i < cnt; i++)
    {
        if (arr[i]->placeholder)
            final[i] = arr[i];
        else if (oi < outn)
            final[i] = out[oi++];
        else
            return -1;
    }
    if (oi != outn)
        return -1;

    int changed = 0;
    for (int i = 0; i < cnt; i++)
    {
        if (final[i] != arr[i])
        {
            changed = 1;
            break;
        }
    }
    if (!changed)
        return 0;

    for (int i = 0; i < cnt; i++)
    {
        final[i]->prev = (i > 0) ? final[i - 1] : NULL;
        final[i]->next = (i + 1 < cnt) ? final[i + 1] : NULL;
    }
    m->children = final[0];
    m->scroll_pos = 0;

    /* Start at the first actually visible entry. */
    struct menu_entry * pick = NULL;
    for (int i = 0; i < cnt; i++)
    {
        final[i]->selected = 0;
        if (!pick && !final[i]->hidden && !final[i]->shidden && !final[i]->placeholder)
            pick = final[i];
    }
    if (!pick)
        pick = final[0];
    pick->selected = 1;

    return 1;
}

static int zz_sorted_count = 0;

static unsigned int zzmenusort_init(void)
{
    zz_sorted_count = 0;

    for (unsigned i = 0; i < sizeof(rules) / sizeof(rules[0]); i++)
    {
        struct menu * m = resolve_path(rules[i].path);
        if (!m)
            continue;
        if (sort_one_menu(m, rules[i].names, rules[i].count) > 0)
            zz_sorted_count++;
    }

    if (zz_sorted_count > 0)
        menu_set_dirty();

    return 0;
}

static unsigned int zzmenusort_deinit(void)
{
    /* Ordering is harmless to keep until unload; nothing to undo. */
    return 0;
}

MODULE_INFO_START()
    MODULE_INIT(zzmenusort_init)
    MODULE_DEINIT(zzmenusort_deinit)
MODULE_INFO_END()
