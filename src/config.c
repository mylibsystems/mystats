#include "config.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *const KIND_NAMES[K_COUNT] = {"cpu", "gpu", "memory", "disk", "network", "battery", "sensors", "bluetooth", "sound", "camera", "keyboard", "pointer", "usb"};

/* The one list of settings and their defaults. `mystats --defaults` prints it and the settings
 * window's test holds that it has a row for each. */
const ConfigDefault CONFIG_DEFAULTS[] = {
    {"general", "autostart", "true"},
    {"general", "interval_s", "2"},
    {"general", "history", "60"},
    {"general", "theme", "auto"},
    {"general", "popup", "device"},
    {"general", "order", "cpu;gpu;memory;disk;network;bluetooth;sound;usb;keyboard;pointer;camera;sensors;battery"},
    {"general", "font", ""},
    {"general", "byte_base", "1024"},
    {"general", "details", "true"},
    {"general", "details_every_s", "10"},
    {"general", "peripherals_every_s", "3"},
    {"general", "acceleration", "true"},
    {"panel", "max_width_percent", "35"},
    {"panel", "spacing_px", "10"},
    {"panel", "chart_width_px", "34"},
    {"panel", "bar_width_px", "4"},
    {"panel", "label_size_percent", "30"},
    {"panel", "value_size_percent", "46"},
    {"popup", "card_width_px", "300"},
    {"popup", "chart_height_px", "60"},
    {"popup", "top_processes", "5"},
    {"popup", "device_processes", "3"},
    {"popup", "opacity_percent", "100"},
    {"cpu", "enabled", "true"},
    {"cpu", "widgets", "line_chart;mini"},
    {"gpu", "enabled", "true"},
    {"gpu", "widgets", "bar_chart;mini"},
    {"gpu", "show_asleep", "false"},
    {"memory", "enabled", "true"},
    {"memory", "widgets", "bar_chart;mini"},
    {"disk", "enabled", "true"},
    {"disk", "widgets", "bar_chart;mini"},
    {"disk", "ignore", "loop;ram;zram;sr;dm-;md;nbd;fd"},
    {"disk", "mounts_every_s", "10"},
    {"disk", "temperature_every_s", "30"},
    {"disk", "smart", "true"},
    {"disk", "smart_every_s", "60"},
    {"disk", "life_warn_percent", "20"},
    {"disk", "life_crit_percent", "5"},
    {"network", "enabled", "true"},
    {"network", "widgets", "speed"},
    {"network", "show_inactive", "false"},
    {"network", "show_software", "false"},
    {"network", "shares", "true"},
    {"network", "shares_every_s", "60"},
    {"network", "ignore", "lo;docker;veth;virbr;br-"},
    {"network", "unit", "bytes"},
    {"battery", "enabled", "true"},
    {"battery", "widgets", "battery"},
    {"battery", "show_percent", "true"},
    {"battery", "every_s", "10"},
    {"battery", "idle_watts", "10"},
    {"sensors", "enabled", "true"},
    {"sensors", "widgets", "icon;mini"},
    {"sensors", "sensor", "hottest"},
    {"sensors", "every_s", "4"},
    {"sensors", "rescan_s", "30"},
    {"bluetooth", "enabled", "true"},
    {"bluetooth", "widgets", "icon;mini"},
    {"bluetooth", "show_off", "false"},
    {"sound", "enabled", "true"},
    {"sound", "widgets", "icon;mini"},
    {"sound", "programs", "true"},
    {"camera", "enabled", "true"},
    {"camera", "widgets", "icon;mini"},
    {"keyboard", "enabled", "true"},
    {"keyboard", "widgets", "icon;mini"},
    {"keyboard", "buttons", "true"},
    {"pointer", "enabled", "true"},
    {"pointer", "widgets", "icon;mini"},
    {"usb", "enabled", "true"},
    {"usb", "widgets", "icon;mini"},
    {"usb", "hubs", "false"},
    {"devices", "hidden", ""},
    {"thresholds", "load_warn", "60"},
    {"thresholds", "load_critical", "85"},
    {"thresholds", "temp_warn", "75"},
    {"thresholds", "temp_critical", "92"},
    {"thresholds", "battery_low", "20"},
    {"colors", "accent", "#0A84FF"},
    {"colors", "second", "#FF453A"},
    {"colors", "ok", "#30D158"},
    {"colors", "warn", "#FF9F0A"},
    {"colors", "critical", "#FF453A"},
};
const int CONFIG_DEFAULTS_N = G_N_ELEMENTS(CONFIG_DEFAULTS);

char *config_path(void)
{
    const char *env = g_getenv("MYSTATS_SETTINGS");
    return env && *env ? g_strdup(env) : g_build_filename(g_get_user_config_dir(), "mystats", "settings.ini", NULL);
}

static GKeyFile *file;

static const char *fallback(const char *section, const char *key)
{
    for (int i = 0; i < CONFIG_DEFAULTS_N; i++)
        if (!strcmp(CONFIG_DEFAULTS[i].section, section) && !strcmp(CONFIG_DEFAULTS[i].key, key))
            return CONFIG_DEFAULTS[i].value;
    g_error("mystats: no default for [%s] %s", section, key);
    return "";
}

/* The value in a static buffer: used before the next call. */
static const char *str(const char *section, const char *key)
{
    static char out[1024];
    char *v = file ? g_key_file_get_string(file, section, key, NULL) : NULL;
    g_strlcpy(out, v ? g_strstrip(v) : fallback(section, key), sizeof out);
    g_free(v);
    return out;
}

static int num(const char *section, const char *key, int low, int high)
{
    const char *v = str(section, key);
    char *end;
    long n = strtol(v, &end, 10);
    if (end == v)
        n = strtol(fallback(section, key), NULL, 10);
    return (int)CLAMP(n, low, high);
}

static gboolean flag(const char *section, const char *key)
{
    const char *v = str(section, key);
    return !g_ascii_strcasecmp(v, "true") || !strcmp(v, "1") || !g_ascii_strcasecmp(v, "yes") || !g_ascii_strcasecmp(v, "on");
}

static Rgba color(const char *key)
{
    const char *v = str("colors", key);
    unsigned r, g, b;
    if (v[0] != '#' || sscanf(v + 1, "%02x%02x%02x", &r, &g, &b) != 3)
        sscanf(fallback("colors", key) + 1, "%02x%02x%02x", &r, &g, &b);
    return (Rgba){r / 255.0, g / 255.0, b / 255.0, 1};
}

void config_load(Config *c, const char *path)
{
    memset(c, 0, sizeof *c);
    file = g_key_file_new();
    if (!path || !g_key_file_load_from_file(file, path, G_KEY_FILE_NONE, NULL)) {
        g_key_file_free(file);
        file = NULL;
    }
    c->autostart = flag("general", "autostart");
    c->details = flag("general", "details");
    c->acceleration = flag("general", "acceleration");
    c->details_every_s = num("general", "details_every_s", 2, 3600);
    c->interval_s = num("general", "interval_s", 1, 60);
    c->history = num("general", "history", 10, HIST_MAX);
    c->byte_base = num("general", "byte_base", 1000, 1024) == 1000 ? 1000 : 1024;
    g_strlcpy(c->theme, str("general", "theme"), sizeof c->theme);
    g_strlcpy(c->popup, str("general", "popup"), sizeof c->popup);
    g_strlcpy(c->font, str("general", "font"), sizeof c->font);

    /* the order of the kinds on the panel: the listed ones first, any left out after them */
    gboolean placed[K_COUNT] = {FALSE};
    char **names = g_strsplit_set(str("general", "order"), ";, ", -1);
    for (char **n = names; *n; n++)
        for (int k = 0; k < K_COUNT; k++)
            if (!strcmp(*n, KIND_NAMES[k]) && !placed[k]) {
                c->order[c->n_order++] = (Kind)k;
                placed[k] = TRUE;
            }
    g_strfreev(names);
    for (int k = 0; k < K_COUNT; k++)
        if (!placed[k])
            c->order[c->n_order++] = (Kind)k;

    c->max_width_pct = num("panel", "max_width_percent", 5, 100);
    c->gpu_show_asleep = flag("gpu", "show_asleep");
    c->spacing = num("panel", "spacing_px", 0, 64);
    c->chart_w = num("panel", "chart_width_px", 12, 200);
    c->bar_w = num("panel", "bar_width_px", 2, 24);
    c->label_pct = num("panel", "label_size_percent", 15, 60);
    c->value_pct = num("panel", "value_size_percent", 20, 90);
    c->card_w = num("popup", "card_width_px", 240, 600);
    c->chart_h = num("popup", "chart_height_px", 24, 240);
    c->top_n = num("popup", "top_processes", 0, MAX_TOP);
    c->dev_top_n = num("popup", "device_processes", 0, MAX_TOP);
    c->popup_opacity = num("popup", "opacity_percent", 20, 100);
    for (int k = 0; k < K_COUNT; k++) {
        c->enabled[k] = flag(KIND_NAMES[k], "enabled");
        g_strlcpy(c->widgets[k], str(KIND_NAMES[k], "widgets"), sizeof c->widgets[k]);
    }
    g_strlcpy(c->disk_ignore, str("disk", "ignore"), sizeof c->disk_ignore);
    c->mounts_every_s = num("disk", "mounts_every_s", 1, 3600);
    c->disk_temp_every_s = num("disk", "temperature_every_s", 1, 3600);
    c->disk_smart = flag("disk", "smart");
    c->smart_every_s = num("disk", "smart_every_s", 5, 86400);
    c->disk_life_warn = num("disk", "life_warn_percent", 0, 100);
    c->disk_life_crit = num("disk", "life_crit_percent", 0, 100);
    g_strlcpy(c->net_ignore, str("network", "ignore"), sizeof c->net_ignore);
    g_strlcpy(c->net_unit, str("network", "unit"), sizeof c->net_unit);
    c->net_show_inactive = flag("network", "show_inactive");
    c->net_show_software = flag("network", "show_software");
    c->net_shares = flag("network", "shares");
    c->shares_every_s = num("network", "shares_every_s", 5, 86400);
    c->bat_percent = flag("battery", "show_percent");
    c->bt_show_off = flag("bluetooth", "show_off");
    c->snd_programs = flag("sound", "programs");
    c->kbd_buttons = flag("keyboard", "buttons");
    c->usb_hubs = flag("usb", "hubs");
    c->periph_every_s = num("general", "peripherals_every_s", 1, 3600);
    c->battery_every_s = num("battery", "every_s", 1, 3600);
    c->bat_idle_watts = num("battery", "idle_watts", 0, 500);
    g_strlcpy(c->sensor, str("sensors", "sensor"), sizeof c->sensor);
    c->sensors_every_s = num("sensors", "every_s", 1, 3600);
    c->sensors_rescan_s = num("sensors", "rescan_s", 1, 86400);
    g_strlcpy(c->hidden, str("devices", "hidden"), sizeof c->hidden);
    c->load_warn = num("thresholds", "load_warn", 1, 100);
    c->load_crit = num("thresholds", "load_critical", 1, 100);
    c->temp_warn = num("thresholds", "temp_warn", 1, 150);
    c->temp_crit = num("thresholds", "temp_critical", 1, 150);
    c->bat_low = num("thresholds", "battery_low", 0, 100);
    c->accent = color("accent");
    c->second = color("second");
    c->ok = color("ok");
    c->warn = color("warn");
    c->crit = color("critical");
    if (file)
        g_key_file_free(file);
    file = NULL;
}

gboolean config_listed(const char *list, const char *name)
{
    const char *p = list;
    while (*p) {
        const char *end = strchr(p, ';');
        gsize n = end ? (gsize)(end - p) : strlen(p);
        while (n && p[n - 1] == ' ')
            n--;
        if (n && !strncmp(name, p, n))
            return TRUE;
        if (!end)
            break;
        p = end + 1;
        while (*p == ' ')
            p++;
    }
    return FALSE;
}

/* "disk:sdb" in [devices] hidden hides that one device. */
gboolean config_hidden(const Config *c, Kind kind, const char *id)
{
    char want[80];
    if (!c->hidden[0])
        return FALSE;
    gsize n = (gsize)g_snprintf(want, sizeof want, "%s:%s", KIND_NAMES[kind], id);
    for (const char *p = c->hidden; p;) {
        while (*p == ' ' || *p == ';')
            p++;
        const char *end = strchr(p, ';');
        gsize len = end ? (gsize)(end - p) : strlen(p);
        while (len && p[len - 1] == ' ')
            len--;
        if (len == n && !strncmp(p, want, n))
            return TRUE;
        p = end;
    }
    return FALSE;
}

static const char *session_id(void)
{
    const char *id = g_getenv("XDG_SESSION_ID");
    return id && *id ? id : "session";
}

char *session_note_path(void)
{
    return g_build_filename(g_get_user_runtime_dir(), "mystats-started", NULL);
}

gboolean session_started(void)
{
    char *path = session_note_path(), *text = NULL;
    gboolean yes = g_file_get_contents(path, &text, NULL, NULL) && !strcmp(g_strstrip(text), session_id());
    g_free(text);
    g_free(path);
    return yes;
}

void session_start(void)
{
    char *path = session_note_path();
    g_file_set_contents(path, session_id(), -1, NULL);
    g_free(path);
}
