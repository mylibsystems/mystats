#ifndef MYSTATS_COLLECT_H
#define MYSTATS_COLLECT_H
#include "config.h"

typedef enum {
    COLLECT_PANEL,      /* what the panel shows: loads, rates, levels */
    COLLECT_ALL,        /* that and what only an open popup shows: addresses, frequencies, processes */
    COLLECT_DETAIL_ONLY /* only the popup's extras, without touching the rates (a popup just opened) */
} CollectMode;

void collect(Model *m, const Config *c, CollectMode mode);
void collect_smart(Model *m);             /* smart.c: the disks' health, from the system's disk service */
void collect_bluez(Model *m);             /* bluez.c: who the Bluetooth radio knows and is connected to */
void collect_set_root(const char *root); /* tests: read /proc and /sys under this folder */
void collect_set_dt(double seconds);     /* tests: the time between two samples */

int model_count(const Model *m, Kind kind);
const char *model_id(const Model *m, Kind kind, int index);
int model_find(const Model *m, Kind kind, const char *id); /* -1 = gone */
gboolean model_visible(const Model *m, const Config *c, Kind kind, int index);
void model_dump(const Model *m, const Config *c, GString *out);

#endif
