/* MyStats: paints the model. Everything on the panel and in the popup is drawn here with cairo
 * and pango, so the same code serves the panel plugin and `mystats --render-*` (PNG files, which
 * is how the look is tested without a desktop). */
#include "draw.h"
#include <math.h>
#include <pango/pangocairo.h>
#include <string.h>

#define USB_ROOMY 8 /* up to this many USB devices get a second row each in their card */
#define GAP 4.0     /* between the widgets of one device on the panel */
#define CARD_PAD 14.0
#define CARD_GAP 8.0
#define CARD_RADIUS 12.0
#define ROW 19.0
#define TEXT 11.5
#define SMALL 10.0

typedef struct {
    Rgba bg, fg, dim, faint, border;
} Pal;

static char family[64] = "Sans";
static gboolean font_epoch_ok;

void draw_set_font(const char *f)
{
    if (strcmp(family, f && *f ? f : "Sans"))
        font_epoch_ok = FALSE;
    g_strlcpy(family, f && *f ? f : "Sans", sizeof family);
}

cairo_t *draw_scratch(void)
{
    static cairo_t *cr;
    if (!cr) {
        cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 8, 8);
        cr = cairo_create(s);
        cairo_surface_destroy(s);
    }
    return cr;
}

static Rgba alpha(Rgba c, double a)
{
    c.a *= a;
    return c;
}

static void src(cairo_t *cr, Rgba c)
{
    cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a);
}

/* ------------------------------------------------------------------ text */

static PangoLayout *layout(cairo_t *cr, const char *s, double px, gboolean bold)
{
    /* a layout for each drawing context and a font description for each size, made once and kept */
    static PangoLayout *kept[2];
    static cairo_t *kept_for[2];
    static GHashTable *fonts;
    int slot = cr == draw_scratch() ? 0 : 1;
    if (kept_for[slot] != cr || !kept[slot]) {
        g_clear_object(&kept[slot]);
        kept[slot] = pango_cairo_create_layout(cr);
        kept_for[slot] = cr;
    }
    PangoLayout *l = g_object_ref(kept[slot]);
    pango_cairo_update_layout(cr, l);
    if (!fonts)
        fonts = g_hash_table_new(NULL, NULL);
    gpointer key = GINT_TO_POINTER((int)(px * 8) * 2 + (bold ? 1 : 0) + 1);
    PangoFontDescription *d = font_epoch_ok ? g_hash_table_lookup(fonts, key) : NULL;
    if (!font_epoch_ok) {
        g_hash_table_remove_all(fonts); /* the family changed: the few old descriptions are let go */
        font_epoch_ok = TRUE;
    }
    if (!d) {
        d = pango_font_description_new();
        pango_font_description_set_family(d, family);
        pango_font_description_set_absolute_size(d, px * PANGO_SCALE);
        pango_font_description_set_weight(d, bold ? PANGO_WEIGHT_SEMIBOLD : PANGO_WEIGHT_NORMAL);
        g_hash_table_insert(fonts, key, d);
    }
    pango_layout_set_font_description(l, d);
    pango_layout_set_width(l, -1);
    pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_NONE);
    pango_layout_set_text(l, s, -1);
    return l;
}

static double text_w(cairo_t *cr, const char *s, double px, gboolean bold)
{
    PangoLayout *l = layout(cr, s, px, bold);
    int w;
    pango_layout_get_pixel_size(l, &w, NULL);
    g_object_unref(l);
    return w;
}

/* Text with its baseline at y. align: 0 from x, 1 centred on x, 2 ending at x. A max_w above 0
 * shortens a longer text with an ellipsis. Returns the width drawn. */
static double text(cairo_t *cr, double x, double y, const char *s, double px, gboolean bold, Rgba c, int align, double max_w)
{
    PangoLayout *l = layout(cr, s, px, bold);
    int w;
    if (max_w > 0) {
        pango_layout_set_width(l, (int)(max_w * PANGO_SCALE));
        pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
    }
    pango_layout_get_pixel_size(l, &w, NULL);
    src(cr, c);
    cairo_move_to(cr, x - align * w / 2.0, y - pango_layout_get_baseline(l) / (double)PANGO_SCALE);
    pango_cairo_show_layout(cr, l);
    cairo_new_path(cr);
    g_object_unref(l);
    return w;
}

static void fmt_bytes(char *o, gsize n, double v, int base)
{
    const char *unit[] = {"B", "KB", "MB", "GB", "TB", "PB"};
    int i = 0;
    while (v >= base && i < 5) {
        v /= base;
        i++;
    }
    g_snprintf(o, n, i == 0 || v >= 100 ? "%.0f %s" : "%.1f %s", v, unit[i]);
}

/* A transfer rate, never below K so the panel does not flicker between B and KB. */
static void fmt_rate(char *o, gsize n, double bps, const Config *c, gboolean network)
{
    gboolean bits = network && !strcmp(c->net_unit, "bits");
    const char *unit[] = {bits ? "Kb/s" : "KB/s", bits ? "Mb/s" : "MB/s", bits ? "Gb/s" : "GB/s"};
    int base = bits ? 1000 : c->byte_base, i = 0;
    double v = (bits ? bps * 8 : bps) / base;
    while (v >= 999.5 && i < 2) {
        v /= base;
        i++;
    }
    g_snprintf(o, n, v < 9.95 && (v >= 0.05 || i) ? "%.1f %s" : "%.0f %s", v, unit[i]);
}

static void fmt_time(char *o, gsize n, double hours)
{
    int minutes = (int)(hours * 60 + 0.5);
    if (minutes >= 24 * 60)
        g_snprintf(o, n, "%dd %dh", minutes / 1440, minutes % 1440 / 60);
    else if (minutes >= 60)
        g_snprintf(o, n, "%dh %02dm", minutes / 60, minutes % 60);
    else
        g_snprintf(o, n, "%d min", minutes);
}

/* ------------------------------------------------------------------ shapes */

static void rounded(cairo_t *cr, double x, double y, double w, double h, double r)
{
    r = MIN(r, MIN(w, h) / 2);
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -G_PI / 2, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, G_PI / 2);
    cairo_arc(cr, x + r, y + h - r, r, G_PI / 2, G_PI);
    cairo_arc(cr, x + r, y + r, r, G_PI, 3 * G_PI / 2);
    cairo_close_path(cr);
}

/* Calm below the warning mark, then the warning and the critical colours. */
static Rgba level(const Config *c, double pct, Rgba calm)
{
    return pct >= c->load_crit ? c->crit : pct >= c->load_warn ? c->warn : calm;
}

static Rgba heat(const Config *c, double temp, Rgba calm)
{
    return temp >= c->temp_crit ? c->crit : temp >= c->temp_warn ? c->warn : calm;
}

/* One or two histories as filled areas, newest at the right. max <= 0 scales to the tallest. */
static void chart(cairo_t *cr, double x, double y, double w, double h, const Hist *a, Rgba ca, const Hist *b, Rgba cb,
                  double max, int n, double radius)
{
    const Hist *series[2] = {a, b};
    Rgba colors[2] = {ca, cb};
    if (max <= 0) {
        for (int s = 0; s < 2; s++)
            for (int k = 0; series[s] && k < MIN(n, series[s]->n); k++)
                max = MAX(max, hist_at(series[s], k));
        max = MAX(max * 1.15, 1024);
    }
    cairo_save(cr);
    rounded(cr, x, y, w, h, radius);
    cairo_clip(cr);
    double step = w / MAX(n - 1, 1);
    for (int s = 0; s < 2; s++) {
        const Hist *hist = series[s];
        int count = hist ? MIN(n, hist->n) : 0;
        if (count < 2)
            continue;
        cairo_new_path(cr);
        for (int k = 0; k < count; k++)
            cairo_line_to(cr, x + w - k * step, y + h - CLAMP(hist_at(hist, k) / max, 0, 1) * (h - 2) - 0.5);
        cairo_path_t *line = cairo_copy_path(cr);
        cairo_line_to(cr, x + w - (count - 1) * step, y + h);
        cairo_line_to(cr, x + w, y + h);
        cairo_close_path(cr);
        src(cr, alpha(colors[s], 0.30));
        cairo_fill(cr);
        cairo_append_path(cr, line);
        cairo_path_destroy(line);
        src(cr, colors[s]);
        cairo_set_line_width(cr, 1.2);
        cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
        cairo_stroke(cr);
    }
    cairo_restore(cr);
}

/* A small picture of each kind of device, in a box of `s` pixels at x, y. */
static void glyph(cairo_t *cr, Kind kind, const char *variant, double x, double y, double s, Rgba c)
{
    double u = s / 16.0;
    cairo_save(cr);
    cairo_translate(cr, x, y);
    cairo_scale(cr, u, u);
    cairo_set_line_width(cr, 1.3);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_new_path(cr);
    src(cr, c);
    switch (kind) {
    case K_CPU:
        rounded(cr, 3.5, 3.5, 9, 9, 1.5);
        cairo_stroke(cr);
        cairo_rectangle(cr, 6.3, 6.3, 3.4, 3.4);
        cairo_fill(cr);
        for (int i = 0; i < 3; i++) {
            double p = 5.5 + i * 2.5;
            cairo_move_to(cr, p, 1.2), cairo_line_to(cr, p, 3.2);
            cairo_move_to(cr, p, 12.8), cairo_line_to(cr, p, 14.8);
            cairo_move_to(cr, 1.2, p), cairo_line_to(cr, 3.2, p);
            cairo_move_to(cr, 12.8, p), cairo_line_to(cr, 14.8, p);
        }
        cairo_stroke(cr);
        break;
    case K_GPU:
        cairo_move_to(cr, 1.5, 2.5), cairo_line_to(cr, 1.5, 14);
        cairo_stroke(cr);
        rounded(cr, 3.2, 4, 11.3, 7.5, 1.2);
        cairo_stroke(cr);
        cairo_arc(cr, 9.6, 7.75, 2.2, 0, 2 * G_PI);
        cairo_stroke(cr);
        cairo_move_to(cr, 5, 11.5), cairo_line_to(cr, 5, 13.3);
        cairo_move_to(cr, 7.2, 11.5), cairo_line_to(cr, 7.2, 13.3);
        cairo_stroke(cr);
        break;
    case K_MEM:
        rounded(cr, 1.2, 4, 13.6, 6.8, 1);
        cairo_stroke(cr);
        for (int i = 0; i < 4; i++) {
            cairo_rectangle(cr, 3 + i * 2.9, 6.2, 1.4, 2.4);
            cairo_move_to(cr, 3.2 + i * 3.2, 10.8), cairo_line_to(cr, 3.2 + i * 3.2, 12.8);
        }
        cairo_fill_preserve(cr);
        cairo_stroke(cr);
        break;
    case K_DISK:
        rounded(cr, 2.8, 1.5, 10.4, 13, 1.6);
        cairo_stroke(cr);
        cairo_arc(cr, 8, 6.4, 3, 0, 2 * G_PI);
        cairo_stroke(cr);
        cairo_arc(cr, 8, 6.4, 0.8, 0, 2 * G_PI);
        cairo_fill(cr);
        cairo_move_to(cr, 5.2, 12), cairo_line_to(cr, 7.4, 12);
        cairo_stroke(cr);
        break;
    case K_NET:
        if (variant && !strcmp(variant, "wifi")) {
            for (int i = 0; i < 3; i++) {
                cairo_arc(cr, 8, 13, 3.4 + i * 3.4, -G_PI * 0.75, -G_PI * 0.25);
                cairo_stroke(cr);
            }
            cairo_arc(cr, 8, 13, 1.1, 0, 2 * G_PI);
            cairo_fill(cr);
        } else if (variant && !strcmp(variant, "vpn")) {
            rounded(cr, 3.5, 7.2, 9, 7, 1.4);
            cairo_stroke(cr);
            cairo_arc(cr, 8, 7.2, 2.8, G_PI, 2 * G_PI);
            cairo_stroke(cr);
            cairo_arc(cr, 8, 10.6, 0.9, 0, 2 * G_PI);
            cairo_fill(cr);
        } else {
            /* a network socket */
            cairo_move_to(cr, 2.5, 3.5), cairo_line_to(cr, 13.5, 3.5), cairo_line_to(cr, 13.5, 10.5);
            cairo_line_to(cr, 11, 10.5), cairo_line_to(cr, 11, 13), cairo_line_to(cr, 5, 13);
            cairo_line_to(cr, 5, 10.5), cairo_line_to(cr, 2.5, 10.5);
            cairo_close_path(cr);
            cairo_stroke(cr);
            for (int i = 0; i < 3; i++)
                cairo_move_to(cr, 5.5 + i * 2.5, 5.6), cairo_line_to(cr, 5.5 + i * 2.5, 7.6);
            cairo_stroke(cr);
        }
        break;
    case K_BT: /* the rune */
        cairo_move_to(cr, 4.6, 5.2), cairo_line_to(cr, 11.2, 10.8), cairo_line_to(cr, 8, 14), cairo_line_to(cr, 8, 2);
        cairo_line_to(cr, 11.2, 5.2), cairo_line_to(cr, 4.6, 10.8);
        cairo_stroke(cr);
        break;
    case K_SOUND: /* a loudspeaker and its waves; a cross in their place while it is muted */
        cairo_move_to(cr, 1.8, 6), cairo_line_to(cr, 4.4, 6), cairo_line_to(cr, 8, 2.8), cairo_line_to(cr, 8, 13.2);
        cairo_line_to(cr, 4.4, 10), cairo_line_to(cr, 1.8, 10);
        cairo_close_path(cr);
        cairo_stroke(cr);
        if (variant && !strcmp(variant, "muted")) {
            cairo_move_to(cr, 10.6, 6), cairo_line_to(cr, 14.4, 10);
            cairo_move_to(cr, 14.4, 6), cairo_line_to(cr, 10.6, 10);
            cairo_stroke(cr);
        } else {
            cairo_arc(cr, 8, 8, 3.2, -G_PI * 0.3, G_PI * 0.3);
            cairo_stroke(cr);
            cairo_arc(cr, 8, 8, 6, -G_PI * 0.3, G_PI * 0.3);
            cairo_stroke(cr);
        }
        break;
    case K_CAM: /* a camera; its lens is filled while it films */
        rounded(cr, 1.5, 4.6, 13, 8.8, 1.6);
        cairo_stroke(cr);
        cairo_move_to(cr, 5.4, 4.6), cairo_line_to(cr, 6.4, 2.9), cairo_line_to(cr, 9.6, 2.9), cairo_line_to(cr, 10.6, 4.6);
        cairo_stroke(cr);
        cairo_arc(cr, 8, 9, 2.5, 0, 2 * G_PI);
        if (variant && !strcmp(variant, "on"))
            cairo_fill(cr);
        else
            cairo_stroke(cr);
        break;
    case K_KBD: /* a keyboard: two rows of keys and the long one */
        rounded(cr, 1.2, 4, 13.6, 8.4, 1.5);
        cairo_stroke(cr);
        for (int i = 0; i < 4; i++) {
            cairo_rectangle(cr, 3.4 + i * 2.7, 6, 1.2, 1.2);
            cairo_rectangle(cr, 3.4 + i * 2.7, 8.2, 1.2, 1.2);
        }
        cairo_fill(cr);
        cairo_move_to(cr, 5.2, 10.6), cairo_line_to(cr, 10.8, 10.6);
        cairo_stroke(cr);
        break;
    case K_PTR: /* a mouse */
        rounded(cr, 4.2, 1.8, 7.6, 12.4, 3.8);
        cairo_stroke(cr);
        cairo_move_to(cr, 4.2, 6.6), cairo_line_to(cr, 11.8, 6.6);
        cairo_move_to(cr, 8, 1.8), cairo_line_to(cr, 8, 6.6);
        cairo_stroke(cr);
        break;
    case K_USB: /* the trident of the USB plug */
        cairo_move_to(cr, 8, 13), cairo_line_to(cr, 8, 3.6);
        cairo_move_to(cr, 8, 11), cairo_line_to(cr, 4.4, 8.6), cairo_line_to(cr, 4.4, 7.2);
        cairo_move_to(cr, 8, 9.4), cairo_line_to(cr, 11.6, 7.4), cairo_line_to(cr, 11.6, 6.4);
        cairo_stroke(cr);
        cairo_move_to(cr, 6.5, 4.4), cairo_line_to(cr, 8, 1.6), cairo_line_to(cr, 9.5, 4.4);
        cairo_close_path(cr);
        cairo_fill(cr);
        cairo_arc(cr, 8, 13.4, 1.4, 0, 2 * G_PI);
        cairo_fill(cr);
        cairo_arc(cr, 4.4, 6.4, 1.1, 0, 2 * G_PI);
        cairo_fill(cr);
        cairo_rectangle(cr, 10.6, 4.4, 2, 2);
        cairo_fill(cr);
        break;
    case K_BAT:
        rounded(cr, 1.2, 4.5, 11.8, 7, 1.6);
        cairo_stroke(cr);
        cairo_rectangle(cr, 3, 6.3, 6, 3.4);
        cairo_fill(cr);
        cairo_move_to(cr, 14.6, 6.8), cairo_line_to(cr, 14.6, 9.2);
        cairo_stroke(cr);
        break;
    default: /* a thermometer */
        cairo_arc(cr, 8, 4, 1.9, G_PI, 2 * G_PI);
        cairo_line_to(cr, 9.9, 9);
        cairo_arc(cr, 8, 11.3, 3, -G_PI * 0.28, G_PI * 1.28);
        cairo_close_path(cr);
        cairo_stroke(cr);
        cairo_arc(cr, 8, 11.3, 1.4, 0, 2 * G_PI);
        cairo_fill(cr);
        cairo_move_to(cr, 8, 6), cairo_line_to(cr, 8, 10.5);
        cairo_stroke(cr);
        break;
    }
    cairo_restore(cr);
}

static void gear(cairo_t *cr, double x, double y, double s, Rgba c)
{
    double r = s / 2;
    cairo_save(cr);
    cairo_translate(cr, x + r, y + r);
    src(cr, c);
    cairo_set_line_width(cr, s * 0.17);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    for (int i = 0; i < 8; i++) {
        double a = i * G_PI / 4;
        cairo_move_to(cr, cos(a) * r * 0.62, sin(a) * r * 0.62);
        cairo_line_to(cr, cos(a) * r * 0.95, sin(a) * r * 0.95);
    }
    cairo_stroke(cr);
    cairo_set_line_width(cr, s * 0.15);
    cairo_arc(cr, 0, 0, r * 0.5, 0, 2 * G_PI);
    cairo_stroke(cr);
    cairo_restore(cr);
}

/* ------------------------------------------------------------------ what a device shows */

typedef struct {
    char label[12], value[16];
    const char *templ;     /* the widest value there can be: the widget keeps that width */
    const char *variant;   /* which picture of its kind */
    double pct;            /* 0..100, < 0 = nothing to show */
    double bars[MAX_CORES];
    int n_bars;
    const Hist *h1, *h2;
    double h_max;          /* the top of the chart; 0 = the tallest sample */
    double up, down;       /* the two rates of the speed widget */
    gboolean network, dimmed;
    Rgba color;
} Feed;

static void upper(char *s)
{
    for (; *s; s++)
        *s = g_ascii_toupper(*s);
}

static void feed(const Model *m, const Config *c, Kind kind, int i, Feed *f)
{
    memset(f, 0, sizeof *f);
    f->templ = "100%";
    f->pct = -1;
    f->h_max = 100;
    f->color = c->accent;
    g_strlcpy(f->value, "–", sizeof f->value);
    switch (kind) {
    case K_CPU:
        g_strlcpy(f->label, "CPU", sizeof f->label);
        f->pct = m->cpu.total;
        f->h1 = &m->cpu.h_total;
        f->n_bars = MIN(m->cpu.cores, MAX_CORES);
        memcpy(f->bars, m->cpu.core, sizeof(double) * (size_t)f->n_bars);
        break;
    case K_GPU: {
        const Gpu *g = &m->gpu[i];
        g_strlcpy(f->label, m->n_gpu > 1 ? g->vendor : "GPU", sizeof f->label);
        upper(f->label);
        f->h1 = &g->h_busy;
        f->dimmed = g->asleep;
        if (g->asleep)
            g_strlcpy(f->value, "off", sizeof f->value);
        else if (g->busy >= 0)
            f->pct = g->busy;
        else if (g->temp > 0)
            g_snprintf(f->value, sizeof f->value, "%.0f°", g->temp);
        f->n_bars = 1;
        f->bars[0] = MAX(g->busy, 0);
        break;
    }
    case K_MEM:
        g_strlcpy(f->label, "RAM", sizeof f->label);
        f->pct = m->mem.pct;
        f->h1 = &m->mem.h_used;
        f->n_bars = 1;
        f->bars[0] = m->mem.pct;
        break;
    case K_DISK: {
        const Disk *d = &m->disk[i];
        g_strlcpy(f->label, d->tag, sizeof f->label);
        upper(f->label);
        f->pct = d->pct;
        f->h1 = &d->h_read;
        f->h2 = &d->h_write;
        f->h_max = 0;
        f->n_bars = 1;
        f->bars[0] = MAX(d->pct, 0);
        f->down = d->read_bps;
        f->up = d->write_bps;
        break;
    }
    case K_NET: {
        const Net *n = &m->net[i];
        g_strlcpy(f->label, !strcmp(n->type, "wifi") ? "WIFI" : !strcmp(n->type, "ethernet") ? "ETH" : !strcmp(n->type, "vpn") ? "VPN"
                            : !strcmp(n->type, "usb") ? "USB" : "NET", sizeof f->label);
        f->variant = n->type;
        f->h1 = &n->h_rx;
        f->h2 = &n->h_tx;
        f->h_max = 0;
        f->down = n->rx_bps;
        f->up = n->tx_bps;
        f->network = TRUE;
        f->dimmed = !n->up;
        fmt_rate(f->value, sizeof f->value, n->rx_bps, c, TRUE);
        f->templ = "999 MB/s";
        break;
    }
    case K_BT:
        g_strlcpy(f->label, "BT", sizeof f->label);
        f->templ = "0";
        f->dimmed = !m->bt[i].on;
        f->h1 = NULL;
        g_snprintf(f->value, sizeof f->value, m->bt[i].on ? "%d" : "off", m->bt[i].links);
        return;
    case K_SOUND: {
        const Sound *s = &m->sound;
        g_strlcpy(f->label, "VOL", sizeof f->label);
        f->templ = "100%";
        f->h1 = NULL;
        f->dimmed = s->muted || !s->n_out;
        f->variant = s->muted ? "muted" : NULL;
        if (s->n_out && s->muted)
            g_strlcpy(f->value, "mute", sizeof f->value);
        else if (s->n_out)
            g_snprintf(f->value, sizeof f->value, "%d%%", s->volume);
        f->pct = s->n_out && !s->muted ? MIN(s->volume, 100) : 0;
        f->n_bars = 1;
        f->bars[0] = f->pct;
        return;
    }
    case K_CAM:
    case K_KBD:
    case K_PTR:
    case K_USB: { /* no load to chart: a word or a count */
        gboolean filming = m->filming;
        g_strlcpy(f->label, kind == K_CAM ? "CAM" : kind == K_KBD ? "KBD" : kind == K_PTR ? "PTR" : "USB", sizeof f->label);
        f->h1 = NULL;
        f->templ = kind == K_CAM ? "off" : kind == K_KBD ? "CAPS" : "00";
        if (kind == K_CAM) {
            g_strlcpy(f->value, filming ? "on" : "off", sizeof f->value);
            f->variant = filming ? "on" : NULL;
            f->dimmed = !filming;
            f->color = c->warn;
        } else if (kind == K_KBD && m->caps) {
            g_strlcpy(f->value, "CAPS", sizeof f->value);
        } else {
            g_snprintf(f->value, sizeof f->value, "%d", kind == K_KBD ? m->n_kbd : kind == K_PTR ? m->n_ptr : m->n_usb_dev);
        }
        return;
    }
    case K_BAT:
        g_strlcpy(f->label, "BAT", sizeof f->label);
        f->pct = m->bat[i].pct;
        f->h1 = &m->bat[i].h_pct;
        f->n_bars = 1;
        f->bars[0] = m->bat[i].pct;
        break;
    default:
        g_strlcpy(f->label, "TEMP", sizeof f->label);
        f->templ = "100°";
        f->h1 = &m->h_temp;
        f->h_max = c->temp_crit;
        if (m->main_temp > 0) {
            g_snprintf(f->value, sizeof f->value, "%.0f°", m->main_temp);
            f->n_bars = 1;
            f->bars[0] = CLAMP(100 * m->main_temp / c->temp_crit, 0, 100);
            f->color = heat(c, m->main_temp, c->accent);
        }
        return;
    }
    if (f->pct >= 0) {
        g_snprintf(f->value, sizeof f->value, "%.0f%%", f->pct);
        if (kind != K_BAT)
            f->color = level(c, f->pct, c->accent);
    }
}

/* ------------------------------------------------------------------ the panel */

/* How tightly the strip is drawn. Level 0 is what the settings say; each next level gives up
 * something to fit the width the panel has. */
#define FIT_LEVELS 5
static struct {
    double spacing;
    int chart_w, label_len;
    gboolean icons, percent, single;
} fit;

static void fit_level(const Config *c, int level)
{
    fit.spacing = level >= 3 ? MIN(c->spacing, 4) : level >= 1 ? MIN(c->spacing, 6) : c->spacing;
    fit.chart_w = level >= 1 ? MIN(c->chart_w, 22) : c->chart_w;
    fit.icons = fit.percent = level < 2;
    fit.label_len = level >= 3 ? 3 : 6;
    fit.single = level >= 4;
}

/* The name of the device on the panel, as long as the fit allows. */
static const char *short_label(const Feed *f)
{
    static char out[12];
    g_strlcpy(out, f->label, MIN(sizeof out, (gsize)fit.label_len + 1));
    return out;
}

static double w_mini(cairo_t *cr, const Config *c, const Feed *f, double x, int h, Rgba fg)
{
    double small = MAX(6, h * c->label_pct / 100.0), big = MAX(7, h * c->value_pct / 100.0);
    const char *label = short_label(f);
    double w = ceil(MAX(text_w(cr, f->templ, big, TRUE), text_w(cr, label, small, TRUE)));
    text(cr, x + w / 2, h * 0.37, label, small, TRUE, alpha(fg, 0.62), 1, 0);
    text(cr, x + w / 2, h * 0.88, f->value, big, TRUE, alpha(fg, f->dimmed ? 0.5 : 1), 1, 0);
    return w;
}

static double w_label(cairo_t *cr, const Config *c, const Feed *f, double x, int h, Rgba fg)
{
    double px = MAX(6, h * c->label_pct / 100.0 + 1);
    return ceil(text(cr, x, h / 2.0 + px * 0.36, short_label(f), px, TRUE, alpha(fg, 0.75), 0, 0));
}

static double w_line(cairo_t *cr, const Config *c, const Feed *f, double x, int h, Rgba fg)
{
    double y = 2.5, hh = h - 5.0, w = fit.chart_w;
    rounded(cr, x + 0.5, y, w - 1, hh, 2.5);
    src(cr, alpha(fg, 0.10));
    cairo_fill_preserve(cr);
    src(cr, alpha(fg, 0.38));
    cairo_set_line_width(cr, 1);
    cairo_stroke(cr);
    chart(cr, x + 1.5, y + 1, w - 3, hh - 2, f->h1, f->h2 ? c->accent : f->color, f->h2, c->second, f->h_max,
          MIN(c->history, (int)w - 3), 1.5);
    return w;
}

static double w_bars(cairo_t *cr, const Config *c, const Feed *f, double x, int h, Rgba fg)
{
    int n = MAX(f->n_bars, 1);
    double bw = n == 1 ? c->bar_w * 2 : c->bar_w, y = 2.5, hh = h - 5.0;
    for (int i = 0; i < n; i++) {
        double bx = x + i * (bw + 1), v = CLAMP(f->bars[i] / 100, 0, 1);
        rounded(cr, bx, y, bw, hh, 1.5);
        src(cr, alpha(fg, 0.16));
        cairo_fill(cr);
        if (v > 0) {
            double fill = MAX(v * hh, 1.5);
            rounded(cr, bx, y + hh - fill, bw, fill, 1.5);
            src(cr, n == 1 ? f->color : level(c, f->bars[i], c->accent));
            cairo_fill(cr);
        }
    }
    return n * (bw + 1) - 1;
}

static double w_pie(cairo_t *cr, const Config *c, const Feed *f, double x, int h, Rgba fg)
{
    double r = h / 2.0 - 3, cx = x + r + 0.5, cy = h / 2.0;
    cairo_arc(cr, cx, cy, r, 0, 2 * G_PI);
    src(cr, alpha(fg, 0.16));
    cairo_fill(cr);
    if (f->pct > 0) {
        cairo_move_to(cr, cx, cy);
        cairo_arc(cr, cx, cy, r, -G_PI / 2, -G_PI / 2 + 2 * G_PI * CLAMP(f->pct / 100, 0, 1));
        cairo_close_path(cr);
        src(cr, f->color);
        cairo_fill(cr);
    }
    return 2 * r + 1;
}

static double w_speed(cairo_t *cr, const Config *c, const Feed *f, double x, int h, Rgba fg)
{
    double px = MAX(6.5, h * 0.37), arrow = px * 0.62;
    double w = ceil(text_w(cr, "999 MB/s", px, TRUE)) + arrow + 3;
    double values[2] = {f->up, f->down};
    Rgba colors[2] = {c->second, c->accent};
    for (int row = 0; row < 2; row++) {
        double base = row == 0 ? h * 0.43 : h * 0.90, cy = base - px * 0.36;
        gboolean busy = values[row] >= 1;
        char value[24];
        fmt_rate(value, sizeof value, values[row], c, f->network);
        /* the arrow: up for sent or written, down for received or read */
        double tip = row == 0 ? -1 : 1;
        cairo_move_to(cr, x + arrow / 2, cy + tip * arrow * 0.5);
        cairo_line_to(cr, x, cy - tip * arrow * 0.4);
        cairo_line_to(cr, x + arrow, cy - tip * arrow * 0.4);
        cairo_close_path(cr);
        src(cr, busy ? colors[row] : alpha(fg, 0.35));
        cairo_fill(cr);
        text(cr, x + w, base, value, px, TRUE, alpha(fg, busy ? 1 : 0.55), 2, 0);
    }
    return w;
}

static double w_battery(cairo_t *cr, const Config *c, const Model *m, int i, double x, int h, Rgba fg)
{
    /* upright, so it takes a third of the room a lying one does; the percentage stands beside it */
    const Bat *b = &m->bat[i];
    gboolean charging = !strcmp(b->status, "Charging"), low = b->pct <= c->bat_low && !charging;
    double bw = round(h * 0.42), nub = 2, bh = h - 5.0 - nub, y = 2.5 + nub, px = MAX(7, h * c->value_pct / 100.0);
    rounded(cr, x + bw * 0.3, 2.5, bw * 0.4, nub + 1, 1);
    src(cr, alpha(fg, 0.75));
    cairo_fill(cr);
    rounded(cr, x + 0.5, y, bw - 1, bh, 2.5);
    cairo_set_line_width(cr, 1);
    cairo_stroke(cr);
    double inner = (bh - 4) * CLAMP(b->pct / 100, 0, 1);
    if (inner > 0.5) {
        inner = MAX(inner, 2);
        rounded(cr, x + 2.5, y + bh - 2 - inner, bw - 5, inner, 1.2);
        src(cr, low ? c->crit : charging || (m->ac_online && b->pct >= 99) ? c->ok : fg);
        cairo_fill(cr);
    }
    if (charging || (m->has_ac && m->ac_online)) { /* a bolt: on mains power */
        double cx = x + bw / 2, cy = y + bh / 2, s = bw * 0.62;
        cairo_move_to(cr, cx + s * 0.25, cy - s);
        cairo_line_to(cr, cx - s * 0.6, cy + s * 0.12);
        cairo_line_to(cr, cx - s * 0.05, cy + s * 0.12);
        cairo_line_to(cr, cx - s * 0.25, cy + s);
        cairo_line_to(cr, cx + s * 0.6, cy - s * 0.12);
        cairo_line_to(cr, cx + s * 0.05, cy - s * 0.12);
        cairo_close_path(cr);
        cairo_set_source_rgba(cr, 0, 0, 0, 0.6);
        cairo_set_line_width(cr, 1.6);
        cairo_stroke_preserve(cr);
        cairo_set_source_rgb(cr, 1, 1, 1);
        cairo_fill(cr);
    }
    double w = bw;
    if (c->bat_percent && fit.percent) {
        char value[8];
        g_snprintf(value, sizeof value, "%.0f%%", b->pct);
        w += 3 + ceil(text(cr, x + w + 3, h / 2.0 + px * 0.36, value, px, TRUE, low ? c->crit : fg, 0, 0));
    }
    return w;
}

static double item_draw(cairo_t *cr, const Model *m, const Config *c, Kind kind, int i, double x, int h, Rgba fg)
{
    Feed f;
    double x0 = x;
    feed(m, c, kind, i, &f);
    char widgets[8][16];
    int n_widgets = 0;
    for (const char *p = c->widgets[kind]; *p && n_widgets < 8;) { /* "line_chart;mini" */
        gsize len = strcspn(p, ";, ");
        if (len)
            g_strlcpy(widgets[n_widgets++], p, MIN(len + 1, sizeof widgets[0]));
        p += len + strspn(p + len, ";, ");
    }
    const char *only = NULL;
    if (fit.single) { /* the one widget that says most in the least room */
        const char *best[] = {"mini", "speed", "battery", "bar_chart", "pie_chart", "line_chart", "label", "icon"};
        for (guint b = 0; b < G_N_ELEMENTS(best) && !only; b++)
            for (int j = 0; j < n_widgets && !only; j++)
                if (!strcmp(widgets[j], best[b]))
                    only = best[b];
    }
    for (int j = 0; j < n_widgets; j++) {
        const char *w = widgets[j];
        double used = 0;
        if ((only && strcmp(w, only)) || (!fit.icons && !only && !strcmp(w, "icon") && n_widgets > 1))
            continue;
        if (!strcmp(w, "mini"))
            used = w_mini(cr, c, &f, x, h, fg);
        else if (!strcmp(w, "label"))
            used = w_label(cr, c, &f, x, h, fg);
        else if (!strcmp(w, "line_chart") && f.h1)
            used = w_line(cr, c, &f, x, h, fg);
        else if (!strcmp(w, "bar_chart"))
            used = w_bars(cr, c, &f, x, h, fg);
        else if (!strcmp(w, "pie_chart"))
            used = w_pie(cr, c, &f, x, h, fg);
        else if (!strcmp(w, "speed") && (kind == K_NET || kind == K_DISK))
            used = w_speed(cr, c, &f, x, h, fg);
        else if (!strcmp(w, "battery") && kind == K_BAT)
            used = w_battery(cr, c, m, i, x, h, fg);
        else if (!strcmp(w, "icon")) {
            double s = MIN(h - 8.0, 16);
            glyph(cr, kind, f.variant, x, (h - s) / 2, s, alpha(fg, f.dimmed ? 0.5 : 0.9));
            used = s;
        }
        if (used > 0)
            x += used + GAP;
    }
    return x > x0 ? x - x0 - GAP : 0;
}

static double panel_pass(cairo_t *cr, const Model *m, const Config *c, int h, Rgba fg, Item *items, int *n_items, int active_kind,
                         const char *active_id)
{
    double x = 0, pad = fit.spacing / 2.0;
    int n = 0;
    for (int o = 0; o < c->n_order; o++) {
        Kind kind = c->order[o];
        for (int i = 0, count = model_count(m, kind); i < count; i++) {
            if (!model_visible(m, c, kind, i))
                continue;
            const char *id = model_id(m, kind, i);
            double w = item_draw(cr, m, c, kind, i, x + pad, h, fg);
            if (w <= 0)
                continue;
            if (active_id && (int)kind == active_kind && !strcmp(id, active_id)) {
                rounded(cr, x + 1, 1, w + 2 * pad - 2, h - 2, 4);
                src(cr, alpha(fg, 0.16));
                cairo_fill(cr);
            }
            if (items && n < MAX_ITEMS) {
                items[n].kind = kind;
                g_strlcpy(items[n].id, id, sizeof items[n].id);
                items[n].x = x;
                items[n].w = w + 2 * pad;
                n++;
            }
            x += w + 2 * pad;
        }
    }
    if (n_items)
        *n_items = n;
    return ceil(x);
}

/* ------------------------------------------------------------------ the popup's cards */

typedef struct {
    cairo_t *cr;
    const Config *c;
    Pal p;
    double x, y, w;
    gboolean with_gear;
    Rect *gear;
    int top_rows; /* of the processes that use the device: as many as leave the card under the panel */
} Card;

/* The picture, the name and a line under it; at the right a ring with a percentage, or a word. */
static void c_header(Card *k, Kind kind, const char *variant, const char *title, const char *sub, double pct, Rgba ring,
                     const char *word)
{
    double right = k->x + k->w;
    if (k->with_gear) {
        gear(k->cr, right - 13, k->y - 3, 13, k->p.dim);
        if (k->gear)
            *k->gear = (Rect){right - 19, k->y - 9, 25, 25};
        right -= 20;
    }
    double room = k->w - 26 - (k->x + k->w - right);
    if (pct >= 0) {
        double cx = right - 18, cy = k->y + 17, r = 15;
        char value[8];
        cairo_set_line_width(k->cr, 4);
        cairo_set_line_cap(k->cr, CAIRO_LINE_CAP_ROUND);
        cairo_arc(k->cr, cx, cy, r, 0, 2 * G_PI);
        src(k->cr, k->p.faint);
        cairo_stroke(k->cr);
        if (pct >= 0.5) {
            cairo_arc(k->cr, cx, cy, r, -G_PI / 2, -G_PI / 2 + 2 * G_PI * CLAMP(pct / 100, 0, 1));
            src(k->cr, ring);
            cairo_stroke(k->cr);
        }
        g_snprintf(value, sizeof value, "%.0f", pct);
        text(k->cr, cx, cy + 4, value, 11, TRUE, k->p.fg, 1, 0);
        room -= 42;
    } else if (word && *word) {
        room -= text(k->cr, right, k->y + 21, word, 17, TRUE, k->p.fg, 2, 0) + 8;
    }
    glyph(k->cr, kind, variant, k->x, k->y + 7, 19, ring);
    text(k->cr, k->x + 27, k->y + 14, title, 13.5, TRUE, k->p.fg, 0, room);
    text(k->cr, k->x + 27, k->y + 29, sub, SMALL, FALSE, k->p.dim, 0, room);
    k->y += 44;
}

static void c_section(Card *k, const char *title)
{
    k->y += 5;
    double w = text(k->cr, k->x, k->y + 10, title, 9, TRUE, k->p.dim, 0, 0);
    cairo_rectangle(k->cr, k->x + w + 7, k->y + 6.5, k->w - w - 7, 1);
    src(k->cr, k->p.faint);
    cairo_fill(k->cr);
    k->y += 17;
}

static void c_row(Card *k, const char *label, const char *value, const Rgba *dot, const Rgba *value_color)
{
    double x = k->x;
    if (dot) {
        cairo_arc(k->cr, x + 4, k->y + 9, 3.5, 0, 2 * G_PI);
        src(k->cr, *dot);
        cairo_fill(k->cr);
        x += 14;
    }
    double used = text(k->cr, x, k->y + 13, label, TEXT, FALSE, k->p.dim, 0, k->w * 0.55);
    text(k->cr, k->x + k->w, k->y + 13, value, TEXT, FALSE, value_color ? *value_color : k->p.fg, 2,
         k->w - (x - k->x) - used - 10);
    k->y += ROW;
}

static void c_chart(Card *k, const Hist *a, Rgba ca, const Hist *b, Rgba cb, double max)
{
    double h = k->c->chart_h;
    rounded(k->cr, k->x, k->y, k->w, h, 6);
    src(k->cr, k->p.faint);
    cairo_fill(k->cr);
    for (int i = 1; i < 4; i++) {
        cairo_rectangle(k->cr, k->x, k->y + round(h * i / 4), k->w, 1);
        src(k->cr, alpha(k->p.faint, 0.6));
        cairo_fill(k->cr);
    }
    chart(k->cr, k->x, k->y, k->w, h, a, ca, b, cb, max, k->c->history, 6);
    k->y += h + 9;
}

static void c_bar(Card *k, const char *label, const char *value, double frac, Rgba color)
{
    double used = text(k->cr, k->x + k->w, k->y + 12, value, SMALL, FALSE, k->p.dim, 2, 0);
    text(k->cr, k->x, k->y + 12, label, TEXT, FALSE, k->p.fg, 0, k->w - used - 10);
    rounded(k->cr, k->x, k->y + 18, k->w, 5, 2.5);
    src(k->cr, k->p.faint);
    cairo_fill(k->cr);
    if (frac > 0) {
        rounded(k->cr, k->x, k->y + 18, MAX(k->w * CLAMP(frac, 0, 1), 5), 5, 2.5);
        src(k->cr, color);
        cairo_fill(k->cr);
    }
    k->y += 31;
}

/* One bar made of parts (applications, cache, free). */
static void c_parts(Card *k, const double *frac, const Rgba *colors, int n)
{
    double x = k->x;
    cairo_save(k->cr);
    rounded(k->cr, k->x, k->y, k->w, 7, 3.5);
    cairo_clip(k->cr);
    cairo_rectangle(k->cr, k->x, k->y, k->w, 7);
    src(k->cr, k->p.faint);
    cairo_fill(k->cr);
    for (int i = 0; i < n; i++) {
        double w = k->w * CLAMP(frac[i], 0, 1);
        cairo_rectangle(k->cr, x, k->y, w, 7);
        src(k->cr, colors[i]);
        cairo_fill(k->cr);
        x += w;
    }
    cairo_restore(k->cr);
    k->y += 15;
}

static void c_cores(Card *k, const double *v, int n)
{
    if (n < 1)
        return;
    int per_row = MIN(n, 16), rows = (n + per_row - 1) / per_row;
    double gap = 3, bw = (k->w - (per_row - 1) * gap) / per_row, h = 30;
    for (int i = 0; i < n; i++) {
        double x = k->x + (i % per_row) * (bw + gap), y = k->y + (i / per_row) * (h + 5), fill = CLAMP(v[i] / 100, 0, 1) * h;
        rounded(k->cr, x, y, bw, h, 3);
        src(k->cr, k->p.faint);
        cairo_fill(k->cr);
        if (fill > 0.5) {
            rounded(k->cr, x, y + h - MAX(fill, 3), bw, MAX(fill, 3), 3);
            src(k->cr, level(k->c, v[i], k->c->accent));
            cairo_fill(k->cr);
        }
    }
    k->y += rows * (h + 5) + 4;
}

static void c_temp_row(Card *k, const char *label, double temp)
{
    char value[16];
    if (temp <= 0)
        return;
    Rgba color = heat(k->c, temp, k->p.fg);
    g_snprintf(value, sizeof value, "%.0f °C", temp);
    c_row(k, label, value, NULL, &color);
}

static void card_cpu(Card *k, const Model *m)
{
    const Cpu *u = &m->cpu;
    const Config *c = k->c;
    char v[64];
    g_snprintf(v, sizeof v, "%s · %d threads", u->model, u->cores);
    c_header(k, K_CPU, NULL, "CPU", v, u->total, level(c, u->total, c->accent), NULL);
    c_chart(k, &u->h_total, c->accent, &u->h_sys, c->second, 100);
    g_snprintf(v, sizeof v, "%.1f %%", u->sys);
    c_row(k, "System", v, &c->second, NULL);
    g_snprintf(v, sizeof v, "%.1f %%", u->user);
    c_row(k, "User", v, &c->accent, NULL);
    g_snprintf(v, sizeof v, "%.1f %%", u->iowait);
    c_row(k, "Waiting for disk", v, &c->warn, NULL);
    g_snprintf(v, sizeof v, "%.1f %%", MAX(100 - u->total - u->iowait, 0));
    c_row(k, "Idle", v, &k->p.faint, NULL);
    c_section(k, "DETAILS");
    c_temp_row(k, "Temperature", u->temp);
    if (u->mhz > 0) {
        if (u->mhz_max > 0)
            g_snprintf(v, sizeof v, "%.2f / %.2f GHz", u->mhz / 1000, u->mhz_max / 1000);
        else
            g_snprintf(v, sizeof v, "%.2f GHz", u->mhz / 1000);
        c_row(k, "Frequency", v, NULL, NULL);
    }
    g_snprintf(v, sizeof v, "%.2f  %.2f  %.2f", u->load[0], u->load[1], u->load[2]);
    c_row(k, "Load average", v, NULL, NULL);
    if (u->uptime > 0) {
        fmt_time(v, sizeof v, u->uptime / 3600);
        c_row(k, "Uptime", v, NULL, NULL);
    }
    c_section(k, "THREADS");
    c_cores(k, u->core, u->cores);
    if (m->n_top) {
        c_section(k, "TOP PROCESSES");
        for (int i = 0; i < m->n_top; i++) {
            if (!m->top_cpu[i].pid)
                continue;
            g_snprintf(v, sizeof v, "%.1f %%", m->top_cpu[i].cpu);
            c_row(k, m->top_cpu[i].name, v, NULL, NULL);
        }
    }
}

static void card_mem(Card *k, const Model *m)
{
    const Mem *e = &m->mem;
    const Config *c = k->c;
    char v[64], a[24], b[24];
    Rgba cache = c->warn;
    fmt_bytes(a, sizeof a, (double)e->total, c->byte_base);
    g_snprintf(v, sizeof v, "%s installed", a);
    c_header(k, K_MEM, NULL, "Memory", v, e->pct, level(c, e->pct, c->accent), NULL);
    c_chart(k, &e->h_used, c->accent, NULL, c->accent, 100);
    double total = MAX((double)e->total, 1);
    double parts[2] = {(double)e->app / total, (double)e->cache / total};
    Rgba colors[2] = {c->accent, cache};
    c_parts(k, parts, colors, 2);
    fmt_bytes(v, sizeof v, (double)e->app, c->byte_base);
    c_row(k, "Applications", v, &c->accent, NULL);
    fmt_bytes(v, sizeof v, (double)e->cache, c->byte_base);
    c_row(k, "Cache", v, &cache, NULL);
    fmt_bytes(v, sizeof v, (double)e->free, c->byte_base);
    c_row(k, "Free", v, &k->p.faint, NULL);
    c_section(k, "DETAILS");
    fmt_bytes(a, sizeof a, (double)e->used, c->byte_base);
    fmt_bytes(b, sizeof b, (double)e->total, c->byte_base);
    g_snprintf(v, sizeof v, "%s / %s", a, b);
    c_row(k, "In use", v, NULL, NULL);
    if (e->swap_total) {
        fmt_bytes(a, sizeof a, (double)e->swap_used, c->byte_base);
        fmt_bytes(b, sizeof b, (double)e->swap_total, c->byte_base);
        g_snprintf(v, sizeof v, "%s / %s", a, b);
        c_row(k, "Swap", v, NULL, NULL);
    }
    if (e->zram_orig) {
        fmt_bytes(a, sizeof a, (double)e->zram_orig, c->byte_base);
        fmt_bytes(b, sizeof b, (double)e->zram_used, c->byte_base);
        g_snprintf(v, sizeof v, "%s in %s", a, b);
        c_row(k, "Compressed", v, NULL, NULL);
    }
    if (m->n_top) {
        c_section(k, "TOP PROCESSES");
        for (int i = 0; i < m->n_top; i++) {
            if (!m->top_mem[i].pid)
                continue;
            fmt_bytes(v, sizeof v, (double)m->top_mem[i].rss, c->byte_base);
            c_row(k, m->top_mem[i].name, v, NULL, NULL);
        }
    }
}

static void card_gpu(Card *k, const Model *m, int i)
{
    const Gpu *g = &m->gpu[i];
    const Config *c = k->c;
    char v[64], title[32];
    g_snprintf(title, sizeof title, "%s graphics", g->vendor);
    c_header(k, K_GPU, NULL, title, g->name, g->asleep ? -1 : g->busy, level(c, MAX(g->busy, 0), c->accent),
             g->asleep ? "off" : "");
    if (!g->asleep && g->busy >= 0)
        c_chart(k, &g->h_busy, c->accent, NULL, c->accent, 100);
    c_row(k, "State", g->asleep ? "Asleep, powered down" : "Active", NULL, NULL);
    if (!g->asleep && g->busy >= 0) {
        g_snprintf(v, sizeof v, "%.0f %%", g->busy);
        c_row(k, "Usage", v, NULL, NULL);
    }
    c_temp_row(k, "Temperature", g->temp);
    if (!g->asleep && g->mhz >= 0) {
        if (g->mhz_max > 0)
            g_snprintf(v, sizeof v, "%.0f / %.0f MHz", g->mhz, g->mhz_max);
        else
            g_snprintf(v, sizeof v, "%.0f MHz", g->mhz);
        c_row(k, "Frequency", v, NULL, NULL);
    }
    if (g->vram_total) {
        char a[24], b[24];
        fmt_bytes(a, sizeof a, (double)g->vram_used, c->byte_base);
        fmt_bytes(b, sizeof b, (double)g->vram_total, c->byte_base);
        g_snprintf(v, sizeof v, "%s / %s", a, b);
        c_row(k, "Memory", v, NULL, NULL);
    }
    if (g->driver[0])
        c_row(k, "Driver", g->driver, NULL, NULL);
    if (MIN(g->n_top, k->top_rows) > 0) { /* who uses the card: by its time on it, or (a driver that counts none) who decodes video, then by memory */
        c_section(k, "TOP PROCESSES");
        for (int j = 0, room = k->top_rows; j < g->n_top && room > 0; j++, room--) {
            const Use *u = &g->top[j];
            char size[24] = "";
            if (u->b > 0)
                fmt_bytes(size, sizeof size, u->b, c->byte_base);
            if (g->top_timed)
                g_snprintf(v, sizeof v, "%s%.1f %%", u->mark ? "video · " : "", u->a);
            else
                g_snprintf(v, sizeof v, "%s%s%s", u->mark ? "video" : "", u->mark && size[0] ? " · " : "", size);
            c_row(k, u->name, u->note[0] ? u->note : v, NULL, NULL); /* what it plays, as the sound's card tells it */
        }
    }
}

static void card_disk(Card *k, const Model *m, int i)
{
    const Disk *d = &m->disk[i];
    const Config *c = k->c;
    char v[96], a[24], b[24];
    fmt_bytes(a, sizeof a, (double)d->size, c->byte_base);
    g_snprintf(v, sizeof v, "%s%s%s · %s", d->model[0] ? d->model : d->id, d->bus[0] ? " · " : "", d->bus, a);
    const char *title = d->label[0] ? d->label : !strcmp(d->bus, "USB") ? "USB disk" : d->rotational ? "Hard disk" : "Solid-state disk";
    c_header(k, K_DISK, NULL, title, v, d->pct, level(c, MAX(d->pct, 0), c->accent), d->pct < 0 ? "not mounted" : "");
    c_chart(k, &d->h_read, c->accent, &d->h_write, c->second, 0);
    fmt_rate(v, sizeof v, d->read_bps, c, FALSE);
    c_row(k, "Reading", v, &c->accent, NULL);
    fmt_rate(v, sizeof v, d->write_bps, c, FALSE);
    c_row(k, "Writing", v, &c->second, NULL);
    c_section(k, "DETAILS");
    g_snprintf(v, sizeof v, "%.0f %%", d->util);
    c_row(k, "Busy", v, NULL, NULL);
    c_temp_row(k, "Temperature", d->temp);
    fmt_bytes(a, sizeof a, (double)d->rd_total, c->byte_base);
    fmt_bytes(b, sizeof b, (double)d->wr_total, c->byte_base);
    g_snprintf(v, sizeof v, "%s / %s", a, b);
    c_row(k, "Read / written since start", v, NULL, NULL);
    if (d->smart.state != SMART_UNKNOWN) {
        c_section(k, "HEALTH (SMART)");
        const Rgba *color = d->smart.state == SMART_GOOD ? &c->ok : d->smart.state == SMART_WORN ? &c->warn : d->smart.state == SMART_FAILING ? &c->crit : NULL;
        c_row(k, "Status", d->smart.state == SMART_GOOD ? "Good" : d->smart.state == SMART_WORN ? "Passed, with bad sectors"
                           : d->smart.state == SMART_FAILING ? "FAILING" : "Not reported by this disk", NULL, color);
        if (d->smart.state > SMART_NONE) {
            g_snprintf(v, sizeof v, "%" G_GINT64_FORMAT, d->smart.bad);
            c_row(k, "Bad sectors", v, NULL, d->smart.bad ? &c->warn : NULL);
            if (d->smart.attrs) {
                g_snprintf(v, sizeof v, "%d", d->smart.attrs);
                c_row(k, "Failing attributes", v, NULL, &c->crit);
            }
            if (d->smart.life >= 0) {
                g_snprintf(v, sizeof v, "%d %%", d->smart.life);
                c_row(k, "Life left", v, NULL, d->smart.life <= c->disk_life_crit ? &c->crit : d->smart.life <= c->disk_life_warn ? &c->warn : NULL);
            }
            if (d->smart.written > 0) {
                fmt_bytes(v, sizeof v, d->smart.written, c->byte_base);
                c_row(k, "Written in its life", v, NULL, NULL);
            }
            if (d->smart.hours > 0) {
                if (d->smart.hours < 48)
                    g_snprintf(v, sizeof v, "%.0f h", d->smart.hours);
                else if (d->smart.hours < 8766 / 4.0)
                    g_snprintf(v, sizeof v, "%.0f days (%.0f h)", d->smart.hours / 24, d->smart.hours);
                else
                    g_snprintf(v, sizeof v, "%.1f years (%.0f h)", d->smart.hours / 8766, d->smart.hours);
                c_row(k, "Powered on", v, NULL, NULL);
            }
            if (d->smart.cycles > 0) {
                g_snprintf(v, sizeof v, "%d times", d->smart.cycles);
                c_row(k, "Switched on", v, NULL, NULL);
            }
            if (d->smart.test[0])
                c_row(k, "Last self-test", d->smart.test, NULL, strcmp(d->smart.test, "success") ? &c->warn : NULL);
        }
    }
    if (d->model[0])
        c_row(k, "Model", d->model, NULL, NULL);
    g_snprintf(v, sizeof v, "/dev/%s", d->id);
    c_row(k, "Device", v, NULL, NULL);
    if (d->n_mounts) {
        c_section(k, "VOLUMES");
        for (int j = 0; j < d->n_mounts; j++) {
            const Mount *mt = &d->mounts[j];
            fmt_bytes(a, sizeof a, (double)mt->used, c->byte_base);
            fmt_bytes(b, sizeof b, (double)mt->total, c->byte_base);
            g_snprintf(v, sizeof v, "%s of %s", a, b);
            double pct = mt->total ? 100.0 * (double)mt->used / (double)mt->total : 0;
            c_bar(k, mt->path, v, pct / 100, level(c, pct, c->accent));
        }
    }
    if (MIN(d->n_top, k->top_rows) > 0) { /* who has read and written it most since the card opened; its speed now beside it */
        char now[48];
        c_section(k, "TOP PROCESSES");
        for (int j = 0; j < MIN(d->n_top, k->top_rows); j++) {
            fmt_bytes(a, sizeof a, d->top[j].b, c->byte_base);
            fmt_rate(now, sizeof now, d->top[j].a, c, FALSE);
            g_snprintf(v, sizeof v, "%s · %s", now, a);
            c_row(k, d->top[j].name, d->top[j].a > 0 ? v : a, NULL, NULL);
        }
    }
}

/* The disks of other computers that are mounted over the network: under each server, a bar for
 * each mount with how full it says it is. Nothing is guessed about which mounts share a disk. */
static void c_shares(Card *k, const Model *m)
{
    const Config *c = k->c;
    for (int i = 0; i < m->n_share; i++) {
        const Share *s = &m->share[i];
        char label[96], value[64], a[24], b[24];
        gboolean first = TRUE;
        for (int j = 0; j < i && first; j++)
            first = strcmp(m->share[j].server, s->server) != 0;
        if (!first) /* told with the first mount of its server */
            continue;
        g_snprintf(label, sizeof label, "NETWORK DISKS  %s", s->server);
        for (char *p = label; *p; p++)
            *p = g_ascii_toupper(*p);
        c_section(k, label);
        for (int j = i; j < m->n_share; j++) {
            const Share *o = &m->share[j];
            if (strcmp(o->server, s->server))
                continue;
            g_snprintf(label, sizeof label, "%s · %s", o->name, o->proto);
            if (!o->ok) {
                c_row(k, label, o->known ? "not answering" : "asking", NULL, o->known ? &c->warn : &k->p.dim);
                continue;
            }
            fmt_bytes(a, sizeof a, (double)o->used, c->byte_base);
            fmt_bytes(b, sizeof b, (double)o->total, c->byte_base);
            g_snprintf(value, sizeof value, "%s / %s", a, b);
            double frac = o->total ? (double)o->used / (double)o->total : 0;
            c_bar(k, label, value, frac, level(c, frac * 100, c->accent));
        }
    }
}

static void card_net(Card *k, const Model *m, int i)
{
    const Net *n = &m->net[i];
    const Config *c = k->c;
    char v[96], a[24], b[24], word[24] = "";
    const char *title = !strcmp(n->type, "wifi") ? "Wi-Fi" : !strcmp(n->type, "ethernet") ? "Ethernet" : !strcmp(n->type, "vpn") ? "VPN"
                        : !strcmp(n->type, "usb") ? "USB network" : "Network";
    gboolean wired = !strcmp(n->type, "ethernet") || !strcmp(n->type, "usb");
    if (n->up && wired && n->speed >= 1000)
        g_snprintf(word, sizeof word, n->speed % 1000 ? "%.1f Gb/s" : "%.0f Gb/s", n->speed / 1000.0);
    else if (n->up && wired && n->speed > 0)
        g_snprintf(word, sizeof word, "%d Mb/s", n->speed);
    else if (n->up && n->quality > 0)
        g_snprintf(word, sizeof word, "%d%%", n->quality);
    else if (!n->up)
        g_strlcpy(word, "off", sizeof word);
    c_header(k, K_NET, n->type, title, n->model[0] ? n->model : n->ssid[0] ? n->ssid : n->id, -1, c->accent, word);
    c_chart(k, &n->h_rx, c->accent, &n->h_tx, c->second, 0);
    fmt_rate(v, sizeof v, n->rx_bps, c, TRUE);
    c_row(k, "Download", v, &c->accent, NULL);
    fmt_rate(v, sizeof v, n->tx_bps, c, TRUE);
    c_row(k, "Upload", v, &c->second, NULL);
    c_section(k, "DETAILS");
    c_row(k, "Status", n->up ? "Connected" : "No link", NULL, n->up ? &c->ok : NULL);
    if (n->up && wired && n->speed > 0) {
        g_snprintf(v, sizeof v, "%d Mb/s%s%s", n->speed, n->duplex[0] ? ", " : "", n->duplex[0] ? n->duplex : "");
        c_row(k, "Link", v, NULL, NULL);
    }
    if (n->ssid[0])
        c_row(k, "Network", n->ssid, NULL, NULL);
    if (n->quality > 0) {
        g_snprintf(v, sizeof v, "%d %%  (%d dBm)", n->quality, n->signal_dbm);
        c_row(k, "Signal", v, NULL, NULL);
    }
    if (n->freq_ghz > 0) {
        if (n->bitrate_mbps > 0)
            g_snprintf(v, sizeof v, "%.1f GHz, %.0f Mb/s", n->freq_ghz, n->bitrate_mbps);
        else
            g_snprintf(v, sizeof v, "%.1f GHz", n->freq_ghz);
        c_row(k, "Band", v, NULL, NULL);
    }
    if (n->ip4[0])
        c_row(k, "IPv4", n->ip4, NULL, NULL);
    if (n->ip6[0])
        c_row(k, "IPv6", n->ip6, NULL, NULL);
    if (n->mac[0] && strcmp(n->mac, "00:00:00:00:00:00"))
        c_row(k, "MAC", n->mac, NULL, NULL);
    if (n->model[0])
        c_row(k, "Model", n->model, NULL, NULL);
    c_row(k, "Interface", n->id, NULL, NULL);
    fmt_bytes(a, sizeof a, (double)n->rx_total, c->byte_base);
    fmt_bytes(b, sizeof b, (double)n->tx_total, c->byte_base);
    g_snprintf(v, sizeof v, "%s / %s", a, b);
    c_row(k, "Down / up since start", v, NULL, NULL);
    /* a VPN is no device: what runs over this network is listed under it */
    for (int j = 0; j < m->n_net && !n->software && !c->net_show_software; j++) {
        const Net *s = &m->net[j];
        if (!s->software || !s->up)
            continue;
        g_snprintf(v, sizeof v, "%s  %s", !strcmp(s->type, "vpn") ? "VPN" : "SOFTWARE NETWORK", s->id);
        for (char *p = v; *p; p++)
            *p = g_ascii_toupper(*p);
        c_section(k, v);
        c_row(k, "Status", "Connected", NULL, &c->ok);
        fmt_rate(v, sizeof v, s->rx_bps, c, TRUE);
        c_row(k, "Download", v, &c->accent, NULL);
        fmt_rate(v, sizeof v, s->tx_bps, c, TRUE);
        c_row(k, "Upload", v, &c->second, NULL);
        if (s->ip4[0])
            c_row(k, "IPv4", s->ip4, NULL, NULL);
        fmt_bytes(a, sizeof a, (double)s->rx_total, c->byte_base);
        fmt_bytes(b, sizeof b, (double)s->tx_total, c->byte_base);
        g_snprintf(v, sizeof v, "%s / %s", a, b);
        c_row(k, "Down / up since start", v, NULL, NULL);
    }
    if (!n->software) /* under the network in use, wired or wireless alike */
        c_shares(k, m);
    if (MIN(n->n_top, k->top_rows) > 0) { /* who sends and receives over it now */
        char rate[48], total[24], both[80];
        c_section(k, "TOP PROCESSES");
        for (int j = 0; j < MIN(n->n_top, k->top_rows); j++) { /* by what each has carried in all; its speed now beside it */
            fmt_bytes(total, sizeof total, n->top[j].b, k->c->byte_base);
            fmt_rate(rate, sizeof rate, n->top[j].a, k->c, TRUE);
            g_snprintf(both, sizeof both, "%s · %s", rate, total);
            c_row(k, n->top[j].name, n->top[j].a > 0 ? both : total, NULL, NULL);
        }
    }
}

static void card_bat(Card *k, const Model *m, int i)
{
    const Bat *b = &m->bat[i];
    const Config *c = k->c;
    char v[64];
    gboolean charging = !strcmp(b->status, "Charging");
    Rgba ring = b->pct <= c->bat_low && !charging ? c->crit : c->ok;
    c_header(k, K_BAT, NULL, "Battery", b->model[0] ? b->model : b->id, b->pct, ring, NULL);
    c_row(k, "State", b->status, NULL, NULL);
    if (m->has_ac)
        c_row(k, "Power source", m->ac_online ? "Mains" : "Battery", NULL, NULL);
    if (b->hours >= 0) {
        fmt_time(v, sizeof v, b->hours);
        c_row(k, charging ? "Full in" : "Time left", v, NULL, NULL);
    }
    if (b->watts > 0.05) {
        g_snprintf(v, sizeof v, "%.1f W", b->watts);
        c_row(k, charging ? "Charging with" : "Power draw", v, NULL, NULL);
    }
    if (b->wh_full > 0) {
        g_snprintf(v, sizeof v, "%.1f / %.1f Wh", b->wh_now, b->wh_full);
        c_row(k, "Charge", v, NULL, NULL);
    }
    if (b->level[0] && strcmp(b->level, "Normal"))
        c_row(k, "Level", b->level, NULL, !strcmp(b->level, "Critical") || !strcmp(b->level, "Low") ? &c->crit : NULL);
    /* what the battery holds today against what it held new */
    if (b->wh_full > 0 || b->health >= 0) {
        c_section(k, "CAPACITY");
        if (b->wh_full > 0) {
            if (b->mah_full > 0)
                g_snprintf(v, sizeof v, "%.1f Wh  (%.0f mAh)", b->wh_full, b->mah_full);
            else
                g_snprintf(v, sizeof v, "%.1f Wh", b->wh_full);
            c_row(k, "Holds now", v, NULL, NULL);
        }
        if (b->wh_design > 0) {
            if (b->mah_design > 0)
                g_snprintf(v, sizeof v, "%.1f Wh  (%.0f mAh)", b->wh_design, b->mah_design);
            else
                g_snprintf(v, sizeof v, "%.1f Wh", b->wh_design);
            c_row(k, "Held when new", v, NULL, NULL);
        }
        if (b->health >= 0) {
            g_snprintf(v, sizeof v, "%.0f %%", b->health);
            c_row(k, "Health", v, NULL, b->health < 50 ? &c->crit : NULL);
        }
        if (b->wh_design > b->wh_full && b->wh_full > 0) {
            g_snprintf(v, sizeof v, "%.1f Wh", b->wh_design - b->wh_full);
            c_row(k, "Lost to wear", v, NULL, NULL);
        }
        if (b->cycles > 0)
            g_snprintf(v, sizeof v, "%d", b->cycles);
        else
            g_strlcpy(v, "not counted by the battery", sizeof v);
        c_row(k, "Charge cycles", v, NULL, b->cycles > 0 ? NULL : &k->p.dim);
    }
    c_section(k, "DETAILS");
    if (b->volts > 0) {
        if (b->volts_design > 0)
            g_snprintf(v, sizeof v, "%.2f V  (rated %.1f V)", b->volts, b->volts_design);
        else
            g_snprintf(v, sizeof v, "%.2f V", b->volts);
        c_row(k, "Voltage", v, NULL, NULL);
    }
    if (b->amps > 0.005) {
        g_snprintf(v, sizeof v, "%.2f A", b->amps);
        c_row(k, "Current", v, NULL, NULL);
    }
    if (b->tech[0])
        c_row(k, "Chemistry", b->tech, NULL, NULL);
    if (b->model[0])
        c_row(k, "Model", b->model, NULL, NULL);
    if (b->serial[0])
        c_row(k, "Serial", b->serial, NULL, NULL);
    c_row(k, "Device", b->id, NULL, NULL);
    if (i == 0 && m->n_periph) {
        c_section(k, "DEVICES");
        for (int j = 0; j < m->n_periph; j++) {
            g_snprintf(v, sizeof v, "%.0f %%", m->periph[j].pct);
            c_bar(k, m->periph[j].name, v, m->periph[j].pct / 100, m->periph[j].pct <= c->bat_low ? c->crit : c->ok);
        }
    }
    if (i == 0 && MIN(m->n_top_bat, k->top_rows) > 0) { /* what drains it: the draw above the idle computer's, by the processor time each takes */
        char watts[24];
        c_section(k, "TOP PROCESSES");
        for (int j = 0; j < MIN(m->n_top_bat, k->top_rows); j++) {
            if (m->top_bat[j].a >= 0)
                g_snprintf(watts, sizeof watts, "≈ %.1f W", m->top_bat[j].a);
            else /* on mains: its share of what the processes take */
                g_snprintf(watts, sizeof watts, "%.0f %%", m->top_bat[j].b);
            c_row(k, m->top_bat[j].name, watts, NULL, NULL);
        }
    }
}

/* The processes behind what plays and records now: those at it first, the paused last; `bluetooth`: only what
 * goes through a Bluetooth device. */
static void c_sound_top(Card *k, const Sound *s, gboolean bluetooth)
{
    const char *listed[MAX_TOP];
    int n = 0;
    for (int pass = 0; pass < 3; pass++) /* playing, recording, paused */
        for (int side = 0; side < 2; side++)
            for (int i = 0, count = side ? s->n_rec : s->n_play; i < count && n < MIN(k->c->dev_top_n, k->top_rows); i++) {
                const SndStream *t = side ? &s->rec[i] : &s->play[i];
                const char *name = t->proc[0] ? t->proc : t->app;
                gboolean again = FALSE;
                char v[32];
                if ((bluetooth && !t->bluetooth) || !name[0] || (t->paused ? 2 : side) != pass)
                    continue;
                for (int j = 0; j < n; j++)
                    again |= !strcmp(listed[j], name);
                if (again)
                    continue;
                if (t->paused)
                    g_strlcpy(v, "Paused", sizeof v);
                else if (side)
                    g_strlcpy(v, "Recording", sizeof v);
                else if (t->volume >= 0)
                    g_snprintf(v, sizeof v, "Playing · %d %%", t->volume);
                else
                    g_strlcpy(v, "Playing", sizeof v);
                if (!n)
                    c_section(k, "TOP PROCESSES");
                c_row(k, name, v, NULL, t->paused ? &k->p.dim : NULL);
                listed[n++] = name;
            }
}

static void card_bt(Card *k, const Model *m, int i)
{
    const Bt *b = &m->bt[i];
    const Config *c = k->c;
    char v[64];
    int connected = 0;
    for (int j = 0; j < b->info.n_dev; j++)
        connected += b->info.dev[j].connected;
    connected = MAX(connected, b->links);
    g_snprintf(v, sizeof v, "%d", connected);
    c_header(k, K_BT, NULL, "Bluetooth", b->model[0] ? b->model : b->info.name[0] ? b->info.name : b->id, -1, c->accent, b->on ? v : "off");
    if (b->counted) {
        char total[24];
        c_chart(k, &b->h_rx, c->accent, &b->h_tx, c->second, 0);
        fmt_rate(v, sizeof v, b->rx_bps, c, FALSE);
        c_row(k, "Received", v, &c->accent, NULL);
        fmt_rate(v, sizeof v, b->tx_bps, c, FALSE);
        c_row(k, "Sent", v, &c->second, NULL);
        fmt_bytes(total, sizeof total, (double)b->rx_total, c->byte_base);
        g_snprintf(v, sizeof v, "%s", total);
        c_row(k, "Received in all", v, NULL, NULL);
        fmt_bytes(total, sizeof total, (double)b->tx_total, c->byte_base);
        c_row(k, "Sent in all", total, NULL, NULL);
        c_section(k, "DETAILS");
    }
    c_row(k, "Radio", b->on ? "On" : "Off", NULL, b->on ? &c->ok : NULL);
    g_snprintf(v, sizeof v, "%d", connected);
    c_row(k, "Connected devices", v, NULL, NULL);
    if (b->info.discovering)
        c_row(k, "Searching", "Yes", NULL, NULL);
    if (b->info.address[0])
        c_row(k, "Address", b->info.address, NULL, NULL);
    if (b->model[0])
        c_row(k, "Model", b->model, NULL, NULL);
    if (b->model[0] && b->info.name[0])
        c_row(k, "Name", b->info.name, NULL, NULL);
    c_row(k, "Adapter", b->id, NULL, NULL);
    if (b->info.n_dev) {
        c_section(k, "DEVICES");
        for (int j = 0; j < b->info.n_dev; j++) {
            const BtDev *d = &b->info.dev[j];
            if (d->connected && d->battery >= 0)
                g_snprintf(v, sizeof v, "Connected · %d %%", d->battery);
            else
                g_strlcpy(v, d->blocked ? "Blocked" : d->connected ? "Connected" : "Not connected", sizeof v);
            c_row(k, d->name, v, NULL, d->connected ? &c->ok : &k->p.dim);
            /* under its name: what it is and what it can do; of one that is connected also its audio and signal */
            if (d->type[0] || d->profiles[0]) {
                char what[40];
                g_snprintf(what, sizeof what, "   %s%s", d->type[0] ? d->type : "Can do", d->low_energy ? ", low energy" : "");
                c_row(k, what, d->profiles[0] ? d->profiles : d->paired ? "Paired" : "", NULL, &k->p.dim);
            }
            if (!d->connected)
                continue;
            if (d->audio[0])
                c_row(k, "   Audio", d->audio, NULL, NULL);
            if (d->track[0])
                c_row(k, "   Playing", d->track, NULL, NULL);
            if (d->has_signal) {
                g_snprintf(v, sizeof v, "%d dBm", d->signal);
                c_row(k, "   Signal", v, NULL, NULL);
            }
        }
    }
    if (i == 0 && b->on)
        c_sound_top(k, &m->sound, TRUE);
}

/* A program that plays or records: its name, and what it plays (or how loud) */
static void c_stream(Card *k, const SndStream *t)
{
    char v[72];
    if (t->paused)
        g_strlcpy(v, "Paused", sizeof v);
    else if (t->media[0])
        g_strlcpy(v, t->media, sizeof v);
    else if (t->volume >= 0)
        g_snprintf(v, sizeof v, "%d %%%s", t->volume, t->muted ? ", muted" : "");
    else
        v[0] = '\0';
    c_row(k, t->app[0] ? t->app : "A program", v, NULL, t->paused ? &k->p.dim : NULL);
}

static void c_snd_dev(Card *k, const SndDev *d, const char *level, const char *busy, const char *idle, Rgba color)
{
    char v[48];
    g_snprintf(v, sizeof v, "%d %%%s", d->volume, d->muted ? ", muted" : "");
    c_bar(k, level, v, d->muted ? 0 : d->volume / 100.0, color);
    c_row(k, "State", d->running ? busy : idle, NULL, d->running ? &k->c->ok : NULL);
    if (d->port[0])
        c_row(k, "Through", d->port, NULL, NULL);
    if (d->codec[0])
        c_row(k, "Bluetooth codec", d->codec, NULL, NULL);
    if (d->form[0])
        c_row(k, "Format", d->form, NULL, NULL);
}

static void card_sound(Card *k, const Model *m)
{
    const Sound *s = &m->sound;
    const Config *c = k->c;
    const SndDev *o = s->n_out ? &s->out[0] : NULL, *in = s->n_in ? &s->in[0] : NULL;
    char v[48];
    c_header(k, K_SOUND, s->muted ? "muted" : NULL, "Sound", o ? o->name : in ? in->name : "", o && !s->muted ? s->volume : -1, c->accent,
             o ? "muted" : "");
    if (o)
        c_snd_dev(k, o, "Volume", "Playing", "Silent", c->accent);
    if (in) {
        if (o) {
            c_section(k, "MICROPHONE");
            c_row(k, "Device", in->name, NULL, NULL);
        }
        c_snd_dev(k, in, "Level", "Recording", "Not in use", c->second);
    }
    if (c->snd_programs && s->n_play) {
        c_section(k, "PLAYING NOW");
        for (int i = 0; i < s->n_play; i++)
            c_stream(k, &s->play[i]);
    }
    if (c->snd_programs && s->n_rec) {
        c_section(k, "RECORDING NOW");
        for (int i = 0; i < s->n_rec; i++)
            c_stream(k, &s->rec[i]);
    }
    if (s->n_out > 1 || s->n_in > 1) {
        c_section(k, "OTHER DEVICES");
        for (int i = 1; i < s->n_out; i++) {
            g_snprintf(v, sizeof v, "Output · %d %%", s->out[i].volume);
            c_row(k, s->out[i].name, s->out[i].muted ? "Output · muted" : v, NULL, &k->p.dim);
        }
        for (int i = 1; i < s->n_in; i++) {
            g_snprintf(v, sizeof v, "Input · %d %%", s->in[i].volume);
            c_row(k, s->in[i].name, s->in[i].muted ? "Input · muted" : v, NULL, &k->p.dim);
        }
    }
    if (s->server[0]) {
        c_section(k, "DETAILS");
        c_row(k, "Sound server", s->server, NULL, NULL);
    }
    c_sound_top(k, s, FALSE);
}

static void card_cam(Card *k, const Model *m)
{
    const Config *c = k->c;
    gboolean filming = m->filming;
    char v[48];
    c_header(k, K_CAM, filming ? "on" : NULL, m->n_cam > 1 ? "Cameras" : "Camera", m->cam[0].name, -1, filming ? c->warn : c->accent,
             filming ? "in use" : "idle");
    for (int i = 0; i < m->n_cam; i++) {
        const Cam *d = &m->cam[i];
        if (m->n_cam > 1)
            c_section(k, d->name);
        if (d->use_known)
            c_row(k, "State", d->in_use ? "In use" : "Idle", NULL, d->in_use ? &c->warn : NULL);
        c_row(k, "Connection", d->where, NULL, NULL);
        if (d->link[0])
            c_row(k, "Link", d->link, NULL, NULL);
        if (d->best[0])
            c_row(k, "Largest picture", d->best, NULL, NULL);
        if (d->formats[0])
            c_row(k, "Formats", d->formats, NULL, NULL);
        if (d->driver[0])
            c_row(k, "Driver", d->driver, NULL, NULL);
        g_snprintf(v, sizeof v, "/dev/%s", d->node);
        c_row(k, "Device", v, NULL, NULL);
        if (d->number[0])
            c_row(k, "Hardware number", d->number, NULL, NULL);
    }
}

/* The keyboards (their lock lights, the layouts) or the pointing devices (what each is, its buttons, its battery). */
static void card_input(Card *k, const Model *m, Kind kind)
{
    const Config *c = k->c;
    InKind want = kind == K_KBD ? IN_KEYBOARD : IN_POINTER;
    const char *first = m->in[kind == K_KBD ? m->first_kbd : m->first_ptr].name;
    char v[64], label[40];
    g_snprintf(v, sizeof v, "%d", kind == K_KBD ? m->n_kbd : m->n_ptr);
    c_header(k, kind, NULL, kind == K_KBD ? "Keyboard" : "Pointing devices", first, -1, c->accent, kind == K_KBD && m->caps ? "CAPS" : v);
    for (int i = 0; i < m->n_in; i++) {
        const InDev *d = &m->in[i];
        if (d->kind != want)
            continue;
        c_row(k, d->name, kind == K_KBD ? d->link : d->type, NULL, NULL);
        if (kind == K_KBD) {
            if (d->has_leds) {
                c_row(k, "   Caps Lock", d->caps ? "On" : "Off", NULL, d->caps ? &c->warn : &k->p.dim);
                c_row(k, "   Num Lock", d->num ? "On" : "Off", NULL, &k->p.dim);
            }
            continue;
        }
        int at = 0;
        v[0] = '\0';
        if (d->fingers)
            at = g_snprintf(v, sizeof v, "up to %d fingers", d->fingers);
        else if (d->buttons)
            at = g_snprintf(v, sizeof v, "%d buttons", d->buttons);
        if (d->wheel || d->clickpad)
            g_snprintf(v + at, sizeof v - (gsize)at, "%s%s", at ? ", " : "", d->wheel ? "wheel" : "clickpad");
        g_snprintf(label, sizeof label, "   %s", d->link);
        c_row(k, label, v, NULL, &k->p.dim);
        if (d->battery >= 0) {
            g_snprintf(v, sizeof v, "%d %%", d->battery);
            c_row(k, "   Battery", v, NULL, d->battery <= c->bat_low ? &c->crit : NULL);
        }
    }
    if (kind != K_KBD)
        return;
    if (m->layout[0])
        c_row(k, "Layouts", m->layout, NULL, NULL);
    gboolean any = FALSE;
    for (int i = 0; i < m->n_in && c->kbd_buttons; i++) {
        const InDev *d = &m->in[i];
        if (d->kind != IN_BUTTON)
            continue;
        if (!any)
            c_section(k, "BUTTONS AND SWITCHES");
        any = TRUE;
        c_row(k, d->name, d->state[0] ? d->state : d->link, NULL, d->state[0] ? NULL : &k->p.dim);
    }
}

static void card_usb(Card *k, const Model *m)
{
    const Config *c = k->c;
    char v[64], label[48];
    g_snprintf(v, sizeof v, "%d", m->n_usb_dev);
    g_snprintf(label, sizeof label, "up to %s", m->usb_fastest);
    c_header(k, K_USB, NULL, "USB", m->usb_fastest[0] ? label : "", -1, c->accent, v);
    for (int i = 0; i < m->n_usb; i++) {
        const UsbDev *d = &m->usb[i];
        c_row(k, d->name, d->type, NULL, NULL);
        if (m->n_usb > USB_ROOMY) /* many devices: one row each, so the card stays inside the screen */
            continue;
        int at = g_snprintf(v, sizeof v, "%s", d->builtin ? "Built-in" : "Plugged in");
        if (d->ma > 0)
            at += g_snprintf(v + at, sizeof v - (gsize)at, " · %d mA", d->ma);
        g_snprintf(v + at, sizeof v - (gsize)at, " · %s", d->asleep ? "asleep" : "awake");
        g_snprintf(label, sizeof label, "   %s", d->link);
        c_row(k, label, v, NULL, &k->p.dim);
    }
    c_section(k, "DETAILS");
    g_snprintf(v, sizeof v, "%d", m->n_usb_dev);
    c_row(k, "Devices", v, NULL, NULL);
    g_snprintf(v, sizeof v, "%d", m->n_usb_hub);
    c_row(k, "Hubs", v, NULL, NULL);
    g_snprintf(v, sizeof v, "%d", m->n_usb_ctrl);
    c_row(k, "Controllers", v, NULL, NULL);
}

static void card_sensors(Card *k, const Model *m)
{
    const Config *c = k->c;
    char v[32] = "";
    int fans = 0;
    if (m->main_temp > 0)
        g_snprintf(v, sizeof v, "%.0f °C", m->main_temp);
    c_header(k, K_SENS, NULL, "Sensors", "Temperatures and fans", -1, heat(c, m->main_temp, c->accent), v);
    c_chart(k, &m->h_temp, heat(c, m->main_temp, c->accent), NULL, c->accent, c->temp_crit);
    c_section(k, "TEMPERATURES");
    for (int i = 0; i < m->n_sens; i++) {
        if (m->sens[i].unit == 'C')
            c_temp_row(k, m->sens[i].name, m->sens[i].value);
        else
            fans++;
    }
    if (fans) {
        c_section(k, "FANS");
        for (int i = 0; i < m->n_sens; i++) {
            if (m->sens[i].unit != 'R' || m->sens[i].value < 0)
                continue;
            g_snprintf(v, sizeof v, "%.0f rpm", m->sens[i].value);
            c_row(k, m->sens[i].name, v, NULL, NULL);
        }
    }
}

static const Facts *facts_of(const Model *m, Kind kind, int i)
{
    return kind == K_CPU ? &m->cpu.tech : kind == K_MEM ? &m->mem.tech : kind == K_GPU ? &m->gpu[i].tech
           : kind == K_DISK ? &m->disk[i].tech : kind == K_NET ? &m->net[i].tech : kind == K_BT ? &m->bt[i].tech : NULL;
}

/* A fact short enough to share its row with another. */
static gboolean brief(const Fact *f)
{
    return g_utf8_strlen(f->label, -1) + g_utf8_strlen(f->value, -1) <= 19;
}

static void c_half(Card *k, double x, double w, const Fact *f)
{
    const Config *c = k->c;
    const Rgba *tone = f->tone == 1 ? &c->ok : f->tone == -1 ? &c->crit : f->tone == 2 ? &k->p.dim : NULL;
    double used = text(k->cr, x, k->y + 13, f->label, TEXT, FALSE, k->p.dim, 0, w * 0.62);
    text(k->cr, x + w, k->y + 13, f->value, TEXT, FALSE, tone ? *tone : k->p.fg, 2, w - used - 6);
}

/* The technical details of a device: the last rows of its own card, in the same column. Two short facts that
 * follow each other share a row, so the card stays inside the screen. */
static void card_tech(Card *k, const Model *m, Kind kind, int i)
{
    const Facts *t = facts_of(m, kind, i);
    const Config *c = k->c;
    const char *section = "";
    double gap = 18, half = (k->w - gap) / 2;
    for (int j = 0; t && j < t->n; j++) {
        const Fact *f = &t->f[j];
        if (strcmp(section, f->section)) {
            c_section(k, f->section);
            section = f->section;
        }
        if (brief(f) && j + 1 < t->n && brief(f + 1) && !strcmp(f->section, f[1].section)) {
            c_half(k, k->x, half, f);
            c_half(k, k->x + half + gap, half, f + 1);
            k->y += ROW;
            j++;
            continue;
        }
        c_row(k, f->label, f->value, NULL, f->tone == 1 ? &c->ok : f->tone == -1 ? &c->crit : f->tone == 2 ? &k->p.dim : NULL);
    }
}

/* Draws the inside of one card at x, y; returns its height. */
static double card_at(cairo_t *cr, const Model *m, const Config *c, const Pal *p, Kind kind, int i, double x, double y, double w,
                      gboolean with_gear, Rect *gear_rect, int top_rows)
{
    Card k = {cr, c, *p, x + CARD_PAD, y + CARD_PAD, w - 2 * CARD_PAD, with_gear, gear_rect, top_rows};
    switch (kind) {
    case K_CPU: card_cpu(&k, m); break;
    case K_MEM: card_mem(&k, m); break;
    case K_GPU: card_gpu(&k, m, i); break;
    case K_DISK: card_disk(&k, m, i); break;
    case K_NET: card_net(&k, m, i); break;
    case K_BAT: card_bat(&k, m, i); break;
    case K_BT: card_bt(&k, m, i); break;
    case K_SOUND: card_sound(&k, m); break;
    case K_CAM: card_cam(&k, m); break;
    case K_KBD:
    case K_PTR: card_input(&k, m, kind); break;
    case K_USB: card_usb(&k, m); break;
    default: card_sensors(&k, m); break;
    }
    if (facts_of(m, kind, i))
        card_tech(&k, m, kind, i);
    return k.y - y + CARD_PAD - 4;
}

/* A card with the processes that use its device. The card never grows past the room under the panel (`max_h`):
 * the list gives way, a row at a time, and nothing else on the card does. How many rows fit is worked out once
 * for a state of the model and kept, the card being laid out to measure and again to paint. */
static double card(cairo_t *cr, const Model *m, const Config *c, const Pal *p, Kind kind, int i, double x, double y, double w,
                   gboolean with_gear, Rect *gear_rect, double max_h)
{
    static struct {
        const Model *m;
        guint64 rev;
        int kind, i, wanted, rows;
        double w, max_h;
    } kept[8];
    static int next;
    int rows = c->dev_top_n;
    gboolean lists = kind == K_GPU || kind == K_DISK || kind == K_NET || kind == K_BAT || kind == K_BT || kind == K_SOUND;
    if (lists && rows > 0 && max_h > 0) {
        int at = -1;
        for (int j = 0; j < 8; j++)
            if (kept[j].m == m && kept[j].rev == m->rev && kept[j].kind == (int)kind && kept[j].i == i && kept[j].wanted == rows &&
                kept[j].w == w && kept[j].max_h == max_h)
                at = j;
        if (at < 0) {
            at = next;
            next = (next + 1) % 8;
            kept[at].m = m;
            kept[at].rev = m->rev;
            kept[at].kind = (int)kind;
            kept[at].i = i;
            kept[at].wanted = rows;
            kept[at].w = w;
            kept[at].max_h = max_h;
            while (rows > 0 && card_at(draw_scratch(), m, c, p, kind, i, 0, 0, w, with_gear, NULL, rows) > max_h)
                rows--;
            kept[at].rows = rows;
        }
        rows = kept[at].rows;
    }
    return card_at(cr, m, c, p, kind, i, x, y, w, with_gear, gear_rect, rows);
}

void draw_popup(cairo_t *cr, const Model *m, const Config *c, gboolean dark, int kind, const char *id, double max_h,
                double *out_w, double *out_h, Rect *gear_rect)
{
    Pal p = dark ? (Pal){{0.105, 0.11, 0.13, 1}, {1, 1, 1, 0.93}, {1, 1, 1, 0.56}, {1, 1, 1, 0.10}, {1, 1, 1, 0.14}}
                 : (Pal){{0.965, 0.965, 0.975, 1}, {0, 0, 0, 0.88}, {0, 0, 0, 0.56}, {0, 0, 0, 0.08}, {0, 0, 0, 0.16}};
    /* solid unless the settings say otherwise: through a see-through card the lines and letters of the window
     * behind it read as borders drawn around its own rows */
    p.bg.a = c->popup_opacity / 100.0;
    /* the cards and their heights, kept for as long as the model and the question are the same:
     * the popup is measured to place its window and then painted, and lays out once for both */
    static struct {
        Kind kind;
        int i;
        double h;
    } cards[MAX_ITEMS];
    static int n;
    static const Model *of;
    static guint64 rev;
    static int of_kind;
    static char of_id[32];
    gboolean same = cr && of == m && rev == m->rev && n > 0 && of_kind == kind && !strcmp(of_id, id ? id : "");
    gboolean combined = !strcmp(c->popup, "combined"), alone = !strcmp(c->popup, "device") && id;
    /* the clicked device first, then the others of its kind, then (combined) every other kind */
    if (!same)
        n = 0;
    for (int pass = 0; pass < 2 && !same; pass++)
        for (int o = 0; o < c->n_order; o++) {
            Kind k = c->order[o];
            if (!combined && (int)k != kind)
                continue;
            for (int i = 0, count = model_count(m, k); i < count && n < MAX_ITEMS; i++) {
                gboolean clicked = (int)k == kind && id && !strcmp(model_id(m, k, i), id);
                if (model_visible(m, c, k, i) && clicked == (pass == 0) && (clicked || !alone)) {
                    cards[n].kind = k;
                    cards[n].i = i;
                    cards[n].h = card(draw_scratch(), m, c, &p, k, i, 0, 0, c->card_w, n == 0, NULL, max_h);
                    n++;
                }
            }
        }
    of = m;
    rev = m->rev;
    of_kind = kind;
    g_strlcpy(of_id, id ? id : "", sizeof of_id);
    /* flow: fill a column, start the next one when a card no longer fits under the last */
    double x = 0, y = 0, width = 0, height = 0;
    for (int j = 0; j < n; j++) {
        if (y > 0 && y + cards[j].h > max_h) {
            x += c->card_w + CARD_GAP;
            y = 0;
        }
        if (cr) {
            rounded(cr, x + 0.5, y + 0.5, c->card_w - 1, cards[j].h - 1, CARD_RADIUS);
            src(cr, p.bg);
            cairo_fill_preserve(cr);
            src(cr, p.border);
            cairo_set_line_width(cr, 1);
            cairo_stroke(cr);
            card(cr, m, c, &p, cards[j].kind, cards[j].i, x, y, c->card_w, j == 0, gear_rect, max_h);
        }
        width = x + c->card_w;
        height = MAX(height, y + cards[j].h);
        y += cards[j].h + CARD_GAP;
    }
    if (out_w)
        *out_w = ceil(width);
    if (out_h)
        *out_h = ceil(height);
}

double draw_panel(cairo_t *cr, const Model *m, const Config *c, int h, Rgba fg, double max_w, Item *items, int *n_items,
                  int active_kind, const char *active_id)
{
    static int level;
    if (cr != draw_scratch()) { /* painting: as it was last measured */
        fit_level(c, level);
        return panel_pass(cr, m, c, h, fg, items, n_items, active_kind, active_id);
    }
    double w = 0;
    /* measuring: the roomiest level that fits */
    for (level = 0; level < FIT_LEVELS; level++) {
        fit_level(c, level);
        w = panel_pass(cr, m, c, h, fg, items, n_items, active_kind, active_id);
        if (max_w <= 0 || w <= max_w || level == FIT_LEVELS - 1)
            break;
    }
    if (level > 0 && max_w <= 0)
        level = 0;
    return w;
}

guint draw_panel_signature(const Model *m, const Config *c)
{
    guint sig = 5381;
    Feed f;
#define MIX(text) \
    for (const char *p = (text); *p; p++) \
        sig = sig * 33 ^ (guchar)*p
    for (int o = 0; o < c->n_order; o++) {
        Kind kind = c->order[o];
        for (int i = 0, count = model_count(m, kind); i < count; i++) {
            if (!model_visible(m, c, kind, i))
                continue;
            feed(m, c, kind, i, &f);
            sig = (sig * 33 ^ (guint)kind) * 33 ^ (guint)f.n_bars;
            MIX(model_id(m, kind, i));
            MIX(f.label);
            MIX(f.templ);
            if (kind == K_BAT) /* the one widget as wide as its number */
                MIX(f.value);
        }
    }
#undef MIX
    return sig;
}
