/* MyStats: the Xfce panel plugin. It owns one strip on the panel (every device side by side,
 * drawn by draw.c), one timer, and a popup that opens under the device that was clicked.
 * It runs in the panel's own wrapper process and starts with the panel. */
#include "draw.h"
#include "sound.h"
#include "version.h"
#include <gtk/gtk.h>
#include <libxfce4panel/libxfce4panel.h>
#include <math.h>
#include <string.h>

#ifndef SETTINGS_CMD
#define SETTINGS_CMD "mystats-settings"
#endif
#define HOMEPAGE "https://github.com/mylibsystems/mystats"
#define POPUP_MARGIN 6
#define REOPEN_GUARD_US 300000 /* a click that just closed the popup does not open it again */

typedef struct {
    XfcePanelPlugin *plugin;
    GtkWidget *area, *popup, *popup_area;
    Model m;
    Config cfg;
    char *settings;
    GFileMonitor *watch, *start_watch;
    guint timer;
    gboolean started, asleep; /* asleep: Launch at login is off and nobody started it in this session */
    int size, width, painted, limit, open_kind, popup_w, popup_h;
    guint signature;
    char open_id[32];
    Item items[MAX_ITEMS];
    int n_items;
    Rect gear;
    gint64 closed_at;
    int closed_kind;
    char closed_id[32];
} App;

static gboolean popup_open(App *a)
{
    return a->popup && gtk_widget_get_visible(a->popup);
}

static Rgba panel_fg(App *a)
{
    GdkRGBA c;
    GtkStyleContext *style = gtk_widget_get_style_context(a->area);
    gtk_style_context_get_color(style, gtk_style_context_get_state(style), &c);
    return (Rgba){c.red, c.green, c.blue, c.alpha};
}

/* A light text on the panel means a dark desktop: the popup follows it unless told otherwise. */
static gboolean dark(App *a)
{
    if (!strcmp(a->cfg.theme, "dark") || !strcmp(a->cfg.theme, "light"))
        return a->cfg.theme[0] == 'd';
    Rgba fg = panel_fg(a);
    return 0.299 * fg.r + 0.587 * fg.g + 0.114 * fg.b > 0.5;
}

/* The widest the strip may be: a share of the monitor the panel is on. */
static double max_width(App *a)
{
    GdkWindow *win = gtk_widget_get_window(a->area);
    GdkDisplay *display = gtk_widget_get_display(a->area);
    GdkMonitor *monitor = win ? gdk_display_get_monitor_at_window(display, win) : gdk_display_get_primary_monitor(display);
    GdkRectangle whole;
    if (!monitor) /* no screen at this moment (the session is going): any width */
        return 0;
    gdk_monitor_get_geometry(monitor, &whole);
    return whole.width * a->cfg.max_width_pct / 100.0;
}

static void popup_hide(App *a)
{
    if (!popup_open(a))
        return;
    gtk_widget_hide(a->popup);
    xfce_panel_plugin_block_autohide(a->plugin, FALSE);
    a->closed_at = g_get_monotonic_time();
    a->closed_kind = a->open_kind;
    g_strlcpy(a->closed_id, a->open_id, sizeof a->closed_id);
    gtk_widget_queue_draw(a->area);
}

static gboolean work_area(GdkWindow *win, GdkRectangle *area)
{
    GdkMonitor *monitor = win ? gdk_display_get_monitor_at_window(gdk_window_get_display(win), win) : NULL;
    if (monitor)
        gdk_monitor_get_workarea(monitor, area);
    return monitor != NULL;
}

/* Sizes the popup to its cards and puts it under (or over) the device it belongs to. */
static void popup_place(App *a)
{
    GdkWindow *win = gtk_widget_get_window(a->area);
    if (!win)
        return;
    GdkRectangle area;
    if (!work_area(win, &area))
        return;
    double w = 0, h = 0;
    draw_popup(NULL, &a->m, &a->cfg, dark(a), a->open_kind, a->open_id, area.height - 2 * POPUP_MARGIN, &w, &h, NULL);
    if (w < 1 || h < 1) { /* the device is gone and none of its kind is left */
        popup_hide(a);
        return;
    }
    if ((int)w != a->popup_w || (int)h != a->popup_h) {
        a->popup_w = (int)w;
        a->popup_h = (int)h;
        gtk_widget_set_size_request(a->popup_area, a->popup_w, a->popup_h);
        gtk_window_resize(GTK_WINDOW(a->popup), a->popup_w, a->popup_h);
    }
    int ox = 0, oy = 0, at = a->width / 2;
    gdk_window_get_origin(win, &ox, &oy);
    for (int i = 0; i < a->n_items; i++)
        if ((int)a->items[i].kind == a->open_kind && !strcmp(a->items[i].id, a->open_id))
            at = (int)(a->items[i].x + a->items[i].w / 2);
    int x = ox + at - a->popup_w / 2, y;
    x = CLAMP(x, area.x + POPUP_MARGIN, MAX(area.x + POPUP_MARGIN, area.x + area.width - a->popup_w - POPUP_MARGIN));
    if (oy < area.y + area.height / 2)
        y = MAX(oy + gtk_widget_get_allocated_height(a->area), area.y) + 2;
    else
        y = oy - a->popup_h - 2;
    gtk_window_move(GTK_WINDOW(a->popup), x, y);
    gtk_widget_queue_draw(a->popup_area);
}

/* After a pass of the collector or a change of the settings: repaint. The strip is measured
 * again (which lays it out up to five times to find how tight it must be) only when that could
 * give another answer: `relayout`, another set of devices, another screen, or a paint that
 * came out at another width than the one it was given. */
static void refresh(App *a, gboolean relayout)
{
    if (a->asleep)
        return;
    guint signature = draw_panel_signature(&a->m, &a->cfg);
    int limit = (int)max_width(a);
    if (relayout || signature != a->signature || limit != a->limit || a->painted != a->width) {
        int width = (int)draw_panel(draw_scratch(), &a->m, &a->cfg, a->size, panel_fg(a), limit, a->items, &a->n_items, -1, NULL);
        a->signature = signature;
        a->limit = limit;
        a->painted = width = MAX(width, 1);
        if (width != a->width) {
            a->width = width;
            gtk_widget_set_size_request(a->area, a->width, a->size);
        }
    }
    gtk_widget_queue_draw(a->area);
    if (popup_open(a))
        popup_place(a);
}

/* Whose extras the collector reads: the kind whose popup is open, every kind when it shows all. */
static unsigned focus(App *a)
{
    return !strcmp(a->cfg.popup, "combined") || a->open_kind < 0 ? FOCUS_ALL : FOCUS(a->open_kind);
}

static gboolean tick(gpointer data)
{
    App *a = data;
    collect(&a->m, &a->cfg, popup_open(a) ? COLLECT_ALL : COLLECT_PANEL, focus(a));
    refresh(a, FALSE);
    return G_SOURCE_CONTINUE;
}

/* The slow lane has answered (how full a disk is, its health, who is on Bluetooth). */
static void slow_done(gpointer data)
{
    App *a = data;
    if (!a->asleep && collect_merge(&a->m, &a->cfg))
        refresh(a, FALSE);
}

/* The sound server told of a change: a volume key, a program that started to play, headphones plugged in. */
static void sound_done(gpointer data)
{
    App *a = data;
    if (!a->asleep && collect_sound(&a->m, &a->cfg))
        refresh(a, FALSE);
}

static void open_settings(App *a)
{
    popup_hide(a);
    if (!g_spawn_command_line_async(SETTINGS_CMD, NULL))
        g_warning("mystats: could not start %s", SETTINGS_CMD);
}

static gboolean popup_draw(GtkWidget *w, cairo_t *cr, App *a)
{
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    GdkRectangle area;
    if (!work_area(gtk_widget_get_window(w), &area))
        return TRUE;
    draw_popup(cr, &a->m, &a->cfg, dark(a), a->open_kind, a->open_id, area.height - 2 * POPUP_MARGIN, NULL, NULL, &a->gear);
    return TRUE;
}

static gboolean popup_click(GtkWidget *w, GdkEventButton *e, App *a)
{
    if (e->button == 1 && e->x >= a->gear.x && e->x < a->gear.x + a->gear.w && e->y >= a->gear.y && e->y < a->gear.y + a->gear.h)
        open_settings(a);
    return TRUE;
}

static gboolean popup_key(GtkWidget *w, GdkEventKey *e, App *a)
{
    if (e->keyval == GDK_KEY_Escape)
        popup_hide(a);
    return FALSE;
}

static gboolean popup_focus_out(GtkWidget *w, GdkEvent *e, App *a)
{
    popup_hide(a);
    return FALSE;
}

static void popup_show(App *a, const Item *item)
{
    if (!a->popup) {
        a->popup = gtk_window_new(GTK_WINDOW_TOPLEVEL);
        GtkWindow *win = GTK_WINDOW(a->popup);
        gtk_window_set_title(win, "MyStats");
        gtk_window_set_decorated(win, FALSE);
        gtk_window_set_resizable(win, FALSE);
        gtk_window_set_skip_taskbar_hint(win, TRUE);
        gtk_window_set_skip_pager_hint(win, TRUE);
        gtk_window_set_keep_above(win, TRUE);
        gtk_window_stick(win);
        gtk_window_set_type_hint(win, GDK_WINDOW_TYPE_HINT_UTILITY);
        gtk_window_set_screen(win, gtk_widget_get_screen(a->area));
        /* rounded cards need a see-through window; without a compositor the corners stay square */
        GdkScreen *screen = gtk_widget_get_screen(a->popup);
        GdkVisual *visual = gdk_screen_get_rgba_visual(screen);
        if (visual && gdk_screen_is_composited(screen))
            gtk_widget_set_visual(a->popup, visual);
        gtk_widget_set_app_paintable(a->popup, TRUE);
        a->popup_area = gtk_drawing_area_new();
        gtk_widget_add_events(a->popup_area, GDK_BUTTON_PRESS_MASK);
        gtk_container_add(GTK_CONTAINER(a->popup), a->popup_area);
        g_signal_connect(a->popup_area, "draw", G_CALLBACK(popup_draw), a);
        g_signal_connect(a->popup_area, "button-press-event", G_CALLBACK(popup_click), a);
        g_signal_connect(a->popup, "key-press-event", G_CALLBACK(popup_key), a);
        g_signal_connect(a->popup, "focus-out-event", G_CALLBACK(popup_focus_out), a);
        g_signal_connect(a->popup, "delete-event", G_CALLBACK(gtk_widget_hide_on_delete), NULL);
        gtk_widget_show(a->popup_area);
    }
    a->open_kind = item->kind;
    g_strlcpy(a->open_id, item->id, sizeof a->open_id);
    collect(&a->m, &a->cfg, COLLECT_DETAIL_ONLY, focus(a));
    a->popup_w = a->popup_h = 0;
    gtk_widget_realize(a->popup);
    popup_place(a);
    xfce_panel_plugin_block_autohide(a->plugin, TRUE);
    gtk_window_present(GTK_WINDOW(a->popup));
    popup_place(a);
    gtk_widget_queue_draw(a->area);
}

static gboolean area_draw(GtkWidget *w, cairo_t *cr, App *a)
{
    /* centred when the panel gives more height than was asked for */
    cairo_translate(cr, 0, MAX((gtk_widget_get_allocated_height(w) - a->size) / 2, 0));
    double width = draw_panel(cr, &a->m, &a->cfg, a->size, panel_fg(a), a->limit, a->items, &a->n_items,
                              popup_open(a) ? a->open_kind : -1, popup_open(a) ? a->open_id : NULL);
    a->painted = MAX((int)width, 1);
    return FALSE;
}

static gboolean area_click(GtkWidget *w, GdkEventButton *e, App *a)
{
    if (e->button != 1 || e->type != GDK_BUTTON_PRESS)
        return FALSE; /* the panel's own menu for the other buttons */
    for (int i = 0; i < a->n_items; i++) {
        const Item *it = &a->items[i];
        if (e->x < it->x || e->x >= it->x + it->w)
            continue;
        gboolean same_open = popup_open(a) && (int)it->kind == a->open_kind && !strcmp(it->id, a->open_id);
        gboolean just_closed = g_get_monotonic_time() - a->closed_at < REOPEN_GUARD_US && (int)it->kind == a->closed_kind &&
                               !strcmp(it->id, a->closed_id);
        if (same_open)
            popup_hide(a);
        else if (!just_closed)
            popup_show(a, it);
        break;
    }
    return TRUE;
}

static void load_settings(App *a)
{
    int before = a->cfg.interval_s;
    config_load(&a->cfg, a->settings);
    char *system_font = NULL;
    g_object_get(gtk_settings_get_default(), "gtk-font-name", &system_font, NULL);
    if (a->cfg.font[0]) {
        draw_set_font(a->cfg.font);
    } else if (system_font) { /* "Noto Sans 9" -> "Noto Sans" */
        char *space = strrchr(system_font, ' ');
        if (space && g_ascii_isdigit(space[1]))
            *space = '\0';
        draw_set_font(system_font);
    }
    g_free(system_font);
    /* Launch at login: off keeps it off the panel, and doing nothing, until it is started by hand
     * (`mystats --show`, MyStats in the applications menu). Once shown it stays for the session. */
    gboolean shown = !a->asleep && a->started;
    a->asleep = !shown && !a->cfg.autostart && !session_started();
    a->started = TRUE;
    if (!a->asleep)
        session_start();
    if (a->timer && (before != a->cfg.interval_s || a->asleep)) {
        g_source_remove(a->timer);
        a->timer = 0;
    }
    if (!a->timer && !a->asleep)
        a->timer = g_timeout_add_seconds((guint)a->cfg.interval_s, tick, a);
    if (!a->asleep && !gtk_widget_get_visible(a->area)) {
        collect(&a->m, &a->cfg, COLLECT_PANEL, 0);
        gtk_widget_show(a->area);
    }
}

static void settings_changed(GFileMonitor *mon, GFile *f, GFile *other, GFileMonitorEvent event, App *a)
{
    if (event == G_FILE_MONITOR_EVENT_CHANGED || event == G_FILE_MONITOR_EVENT_ATTRIBUTE_CHANGED)
        return; /* wait until the writer is done */
    load_settings(a);
    a->m.t_sens = a->m.t_mounts = a->m.t_bat = 0;
    a->m.rev++;
    refresh(a, TRUE);
}

static void start_noted(GFileMonitor *mon, GFile *f, GFile *other, GFileMonitorEvent event, App *a)
{
    if (a->asleep && session_started()) {
        load_settings(a);
        refresh(a, TRUE);
    }
}

static gboolean size_changed(XfcePanelPlugin *plugin, gint size, App *a)
{
    a->size = size / (int)MAX(xfce_panel_plugin_get_nrows(plugin), 1);
    a->width = 0;
    refresh(a, TRUE);
    return TRUE;
}

static void configure(XfcePanelPlugin *plugin, App *a)
{
    open_settings(a);
}

static void about(XfcePanelPlugin *plugin, App *a)
{
    gtk_show_about_dialog(NULL, "program-name", "MyStats", "version", MYSTATS_VERSION, "logo-icon-name", "utilities-system-monitor",
                          "comments", "Every device of the computer on the panel: load, temperature, speed, space, live.",
                          "website", HOMEPAGE, "license-type", GTK_LICENSE_MIT_X11, NULL);
}

static void free_data(XfcePanelPlugin *plugin, App *a)
{
    slow_background(NULL, NULL);
    sound_notify(NULL, NULL);
    if (a->timer)
        g_source_remove(a->timer);
    if (a->watch)
        g_object_unref(a->watch);
    if (a->start_watch)
        g_object_unref(a->start_watch);
    if (a->popup)
        gtk_widget_destroy(a->popup);
    if (a->m.proc_prev)
        g_hash_table_destroy(a->m.proc_prev);
    g_free(a->settings);
    g_free(a);
}

static void construct(XfcePanelPlugin *plugin)
{
    App *a = g_new0(App, 1);
    a->plugin = plugin;
    a->size = xfce_panel_plugin_get_size(plugin) / (int)MAX(xfce_panel_plugin_get_nrows(plugin), 1);
    a->open_kind = a->closed_kind = -1;
    a->settings = config_path();
    a->area = gtk_drawing_area_new();
    gtk_widget_add_events(a->area, GDK_BUTTON_PRESS_MASK);
    gtk_widget_set_valign(a->area, GTK_ALIGN_CENTER);
    gtk_container_add(GTK_CONTAINER(plugin), a->area);
    xfce_panel_plugin_add_action_widget(plugin, a->area);
    g_signal_connect(a->area, "draw", G_CALLBACK(area_draw), a);
    g_signal_connect(a->area, "button-press-event", G_CALLBACK(area_click), a);
    g_signal_connect(plugin, "size-changed", G_CALLBACK(size_changed), a);
    g_signal_connect(plugin, "configure-plugin", G_CALLBACK(configure), a);
    g_signal_connect(plugin, "about", G_CALLBACK(about), a);
    g_signal_connect(plugin, "free-data", G_CALLBACK(free_data), a);
    xfce_panel_plugin_menu_show_configure(plugin);
    xfce_panel_plugin_menu_show_about(plugin);

    slow_background(slow_done, a);
    sound_notify(sound_done, a);
    load_settings(a); /* reads once and shows the strip, unless Launch at login is off */
    GFile *file = g_file_new_for_path(a->settings);
    a->watch = g_file_monitor_file(file, G_FILE_MONITOR_NONE, NULL, NULL);
    g_object_unref(file);
    if (a->watch)
        g_signal_connect(a->watch, "changed", G_CALLBACK(settings_changed), a);
    char *note = session_note_path();
    file = g_file_new_for_path(note);
    a->start_watch = g_file_monitor_file(file, G_FILE_MONITOR_NONE, NULL, NULL);
    g_object_unref(file);
    g_free(note);
    if (a->start_watch)
        g_signal_connect(a->start_watch, "changed", G_CALLBACK(start_noted), a);
    refresh(a, TRUE);
}

XFCE_PANEL_PLUGIN_REGISTER(construct);
