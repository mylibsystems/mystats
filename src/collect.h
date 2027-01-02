#ifndef MYSTATS_COLLECT_H
#define MYSTATS_COLLECT_H
#include "config.h"

typedef enum {
    COLLECT_PANEL,      /* what the panel shows: loads, rates, levels */
    COLLECT_ALL,        /* that and what only an open popup shows: addresses, frequencies, processes */
    COLLECT_DETAIL_ONLY /* only the popup's extras, without touching the rates (a popup just opened) */
} CollectMode;

#define FOCUS_ALL (~0u)
#define FOCUS(kind) (1u << (kind))

/* `focus` says whose popup is open (FOCUS(kind) bits): only their extras are read. */
void collect(Model *m, const Config *c, CollectMode mode, unsigned focus);
/* Takes in what the slow lane has answered since; TRUE when the model changed by it. */
gboolean collect_merge(Model *m, const Config *c);
/* Takes in what the sound server has told since; TRUE when the model changed by it. */
gboolean collect_sound(Model *m, const Config *c);

/* slow.c: the questions that wait for a device or another program, run off the painting thread. */
#define SLOW_PATHS 48
#define SLOW_TEMPS 16
typedef struct {
    char path[256];
    guint64 total, used;
    gboolean ok;
} SlowSpace;
typedef struct {
    int n_mounts, n_temps, n_disks, n_bt, n_shares;
    gboolean smart, bluez;                 /* ask the disks' health, the radios' devices */
    gboolean players;                      /* ask the media players what they play */
    int n_players;
    Player player[MAX_PLAYERS];
    SlowSpace space[SLOW_PATHS];           /* how full each mounted file system is */
    SlowSpace share[MAX_SHARES];           /* and each disk mounted over the network */
    char temp_path[SLOW_TEMPS][256];       /* the drives' temperature files */
    double temp[SLOW_TEMPS];
    char disk[MAX_DISKS][32], bt[MAX_BT][16];
    SmartInfo smart_of[MAX_DISKS];
    BtInfo bt_of[MAX_BT];
} SlowJob;
gboolean slow_post(const SlowJob *job); /* FALSE = the one before is not done yet */
gboolean slow_take(SlowJob *out);       /* TRUE = a finished job, with its answers */
/* Run the jobs in a worker thread and call `done` on the main loop after each (NULL = stop
 * calling). Without it a job runs inside slow_post. */
void slow_background(void (*done)(gpointer), gpointer data);
void slow_wait(void); /* until the running job is done */
void slow_test_delay(const char *path, double seconds); /* tests: a network disk that takes this long to answer */
void collect_set_root(const char *root); /* tests: read /proc and /sys under this folder */
void slow_set_root(const char *root);    /* tests: the Bluetooth service's answers come from <root>/bluez.ini */
void collect_set_dt(double seconds);     /* tests: the time between two samples */

int model_count(const Model *m, Kind kind);
const char *model_id(const Model *m, Kind kind, int index);
int model_find(const Model *m, Kind kind, const char *id); /* -1 = gone */
gboolean model_visible(const Model *m, const Config *c, Kind kind, int index);
void model_dump(const Model *m, const Config *c, GString *out);

#endif
