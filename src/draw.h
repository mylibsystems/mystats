#ifndef MYSTATS_DRAW_H
#define MYSTATS_DRAW_H
#include "collect.h"
#include <cairo.h>

#define MAX_ITEMS 64

/* One device on the panel: where it is, so a click finds it. */
typedef struct {
    Kind kind;
    char id[32];
    double x, w;
} Item;

typedef struct {
    double x, y, w, h;
} Rect;

void draw_set_font(const char *family);
cairo_t *draw_scratch(void); /* somewhere to draw to when only the size is wanted */

/* Paints every visible device side by side; returns the width used. `active_id` is the device
 * whose popup is open (NULL = none). On draw_scratch() it is measured: when the strip would be
 * wider than `max_w` (0 = any width) it gets tighter, step by step: less space, no pictures,
 * shorter names, one widget each. On any other context it is painted as last measured. */
double draw_panel(cairo_t *cr, const Model *m, const Config *c, int height, Rgba fg, double max_w, Item *items, int *n_items,
                  int active_kind, const char *active_id);

/* A number that changes whenever the strip may need another width: a device came or went, a
 * name changed. While it stays, the strip is painted as last measured and not measured again. */
guint draw_panel_signature(const Model *m, const Config *c);

/* Paints the popup: the card of the clicked device ([general] popup = device), the cards of its
 * kind with the clicked one first (kind), or of every kind (combined). Cards flow into as many columns as `max_h` asks for. With cr = NULL
 * only the size is worked out. `gear` is where the settings button was drawn. */
void draw_popup(cairo_t *cr, const Model *m, const Config *c, gboolean dark, int kind, const char *id, double max_h,
                double *out_w, double *out_h, Rect *gear);

#endif
