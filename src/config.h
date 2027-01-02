/* MyStats settings: an ini file (~/.config/mystats/settings.ini) the settings window writes and
 * the panel plugin reads again whenever it changes. Every number of the app is a key here. */
#ifndef MYSTATS_CONFIG_H
#define MYSTATS_CONFIG_H
#include "model.h"

typedef struct {
    double r, g, b, a;
} Rgba;

typedef struct {
    const char *section, *key, *value;
} ConfigDefault;

typedef struct {
    gboolean autostart; /* shown from the login on; off: only once it is started by hand */
    int interval_s, history, byte_base;
    gboolean details;    /* the technical details at the end of the card of the processor, graphics and memory */
    int details_every_s; /* read again this often while their popup is open */
    gboolean acceleration; /* the graphics card's drivers are asked, once, what they accelerate */
    char theme[8], popup[10], font[64];
    Kind order[K_COUNT];
    int n_order;
    int max_width_pct, spacing, chart_w, bar_w, label_pct, value_pct;
    int card_w, top_n, dev_top_n, chart_h, popup_opacity;
    gboolean enabled[K_COUNT];
    char widgets[K_COUNT][96];
    char disk_ignore[160], net_ignore[160], net_unit[8], sensor[64], hidden[1024];
    gboolean disk_smart;
    int smart_every_s;
    int disk_life_warn, disk_life_crit; /* a solid-state disk with this much life left or less is coloured */
    int mounts_every_s, disk_temp_every_s, battery_every_s, sensors_every_s, sensors_rescan_s;
    gboolean net_shares; /* the disks mounted over the network, on the network's card */
    int shares_every_s;
    gboolean net_show_inactive, net_show_software, bat_percent, gpu_show_asleep, bt_show_off, snd_programs, kbd_buttons, usb_hubs;
    int periph_every_s; /* cameras, keyboards, pointing devices and USB: looked for this often */
    double load_warn, load_crit, temp_warn, temp_crit, bat_low;
    double bat_idle_watts; /* what the computer draws with nothing running: no process is charged for it */
    Rgba accent, second, ok, warn, crit;
} Config;

extern const ConfigDefault CONFIG_DEFAULTS[];
extern const int CONFIG_DEFAULTS_N;

char *config_path(void);                          /* newly allocated */
void config_load(Config *c, const char *path);    /* a missing file or key reads as its default */
/* With [general] autostart off the strip is shown only in a login session in which it was started
 * by hand. That is a note in the session's runtime folder, gone with the session. */
char *session_note_path(void); /* newly allocated */
gboolean session_started(void);
void session_start(void);
gboolean config_hidden(const Config *c, Kind kind, const char *id);
gboolean config_listed(const char *list, const char *name); /* name starts with an entry of "a;b;c" */

#endif
