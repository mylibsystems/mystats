/* mystats: the command beside the panel plugin. It prints what the plugin would measure and
 * paints what it would show into PNG files: for a look without the panel, and for the tests. */
#include "draw.h"
#include "sound.h"
#include "version.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define SOUND_WAIT_MS 1500

static const char *HELP =
    "mystats " MYSTATS_VERSION ": the measurements and pictures of the MyStats panel plugin\n\n"
    "  mystats --dump                     every device and its numbers, one name=value per line\n"
    "  mystats --devices                  the devices found: kind:id<TAB>name<TAB>shown or hidden\n"
    "  mystats --defaults                 every setting with its default, as a settings file\n"
    "  mystats --render-panel FILE.png    the panel strip\n"
    "  mystats --render-popup KIND FILE.png   the popup of cpu, gpu, memory, disk, network, bluetooth,\n"
    "                                     sound, camera, keyboard, pointer, usb, battery,\n"
    "                                     sensors or all\n"
    "  mystats --show                     show MyStats on the panel for this login (when Launch at login is off)\n"
    "  mystats --version\n\n"
    "options: --settings FILE (default ~/.config/mystats/settings.ini), --height PX (24), --max-width PX (0 = any),\n"
    "         --samples N (2),\n"
    "         --wait MS between samples (1000), --theme dark|light, --root DIR and --root2 DIR (read /proc and\n"
    "         /sys under DIR; the second sample under the second), --dt SECONDS (taken as the time between samples),\n"
    "         --background (ask the slow questions in a worker thread, as the panel plugin does),\n"
    "         --as-panel (read only what the panel shows while no popup is open: for measuring what that costs)\n";

static void devices(const Model *m, const Config *c)
{
    for (int k = 0; k < K_COUNT; k++)
        for (int i = 0; i < model_count(m, (Kind)k); i++) {
            const char *id = model_id(m, (Kind)k, i), *name = id;
            char text[160];
            if (k == K_DISK) {
                const Disk *d = &m->disk[i];
                g_snprintf(text, sizeof text, "%s (%s%s%s)", d->label[0] ? d->label : d->id, d->model, d->model[0] && d->bus[0] ? ", " : "", d->bus);
                name = text;
            } else if (k == K_GPU) {
                name = m->gpu[i].name;
            } else if (k == K_NET) {
                g_snprintf(text, sizeof text, "%s (%s%s%s%s)", id, m->net[i].model, m->net[i].model[0] ? ", " : "", m->net[i].type,
                           m->net[i].up ? "" : ", no link");
                name = text;
            } else if (k == K_BT) {
                g_snprintf(text, sizeof text, "%s%s%s%s", m->bt[i].model[0] ? m->bt[i].model : "Bluetooth", m->bt[i].model[0] ? " (" : " ",
                           id, m->bt[i].model[0] ? (m->bt[i].on ? ")" : ", off)") : (m->bt[i].on ? "" : " (off)"));
                name = text;
            } else if (k == K_SOUND) {
                g_snprintf(text, sizeof text, "Sound (%s)", m->sound.n_out ? m->sound.out[0].name : m->sound.n_in ? m->sound.in[0].name : "");
                name = text;
            } else if (k == K_CAM) {
                name = m->cam[0].name;
            } else if (k == K_KBD || k == K_PTR) {
                name = m->in[k == K_KBD ? m->first_kbd : m->first_ptr].name;
            } else if (k == K_USB) {
                g_snprintf(text, sizeof text, "USB (%d devices)", m->n_usb_dev);
                name = text;
            } else if (k == K_CPU) {
                name = m->cpu.model;
            }
            if (!c->enabled[k])
                continue;
            printf("%s:%s\t%s\t%s\n", KIND_NAMES[k], id, name, model_visible(m, c, (Kind)k, i) ? "shown" : "hidden");
        }
}

static void nothing(gpointer unused)
{
}

int main(int argc, char **argv)
{
    const char *action = NULL, *file = NULL, *kind_name = "all", *root = NULL, *root2 = NULL, *theme = "dark";
    char *settings = config_path();
    int height = 24, samples = 2, wait_ms = 1000, max_width = 0;
    gboolean as_panel = FALSE;
    double dt = 0;
    gboolean in_background = FALSE;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i], *next = i + 1 < argc ? argv[i + 1] : NULL;
        if (!strcmp(a, "--version")) {
            puts(MYSTATS_VERSION);
            return 0;
        } else if (!strcmp(a, "--show")) {
            session_start(); /* the plugin watches for it */
            return 0;
        } else if (!strcmp(a, "--help") || !strcmp(a, "-h")) {
            fputs(HELP, stdout);
            return 0;
        } else if (!strcmp(a, "--dump") || !strcmp(a, "--devices") || !strcmp(a, "--defaults")) {
            action = a;
        } else if (!strcmp(a, "--render-panel") && next) {
            action = a;
            file = argv[++i];
        } else if (!strcmp(a, "--render-popup") && i + 2 < argc) {
            action = a;
            kind_name = argv[++i];
            file = argv[++i];
        } else if (!strcmp(a, "--settings") && next) {
            g_free(settings);
            settings = g_strdup(argv[++i]);
        } else if (!strcmp(a, "--height") && next) {
            height = atoi(argv[++i]);
        } else if (!strcmp(a, "--max-width") && next) {
            max_width = atoi(argv[++i]);
        } else if (!strcmp(a, "--as-panel")) {
            as_panel = TRUE;
        } else if (!strcmp(a, "--samples") && next) {
            samples = atoi(argv[++i]);
        } else if (!strcmp(a, "--wait") && next) {
            wait_ms = atoi(argv[++i]);
        } else if (!strcmp(a, "--theme") && next) {
            theme = argv[++i];
        } else if (!strcmp(a, "--root") && next) {
            root = argv[++i];
        } else if (!strcmp(a, "--root2") && next) {
            root2 = argv[++i];
        } else if (!strcmp(a, "--background")) {
            in_background = TRUE;
            slow_background(nothing, NULL);
        } else if (!strcmp(a, "--slow-share") && i + 2 < argc) { /* tests: PATH takes SECONDS to answer */
            slow_test_delay(argv[i + 1], g_ascii_strtod(argv[i + 2], NULL));
            i += 2;
        } else if (!strcmp(a, "--dt") && next) {
            dt = g_ascii_strtod(argv[++i], NULL);
        } else {
            fprintf(stderr, "mystats: what is %s?\n\n%s", a, HELP);
            return 2;
        }
    }
    if (!action) {
        fputs(HELP, stdout);
        return 0;
    }
    if (!strcmp(action, "--defaults")) {
        const char *section = "";
        for (int i = 0; i < CONFIG_DEFAULTS_N; i++) {
            if (strcmp(section, CONFIG_DEFAULTS[i].section))
                printf("%s[%s]\n", i ? "\n" : "", section = CONFIG_DEFAULTS[i].section);
            printf("%s=%s\n", CONFIG_DEFAULTS[i].key, CONFIG_DEFAULTS[i].value);
        }
        return 0;
    }

    static Model m;
    Config c;
    config_load(&c, settings);
    if (c.font[0])
        draw_set_font(c.font);
    if (strcmp(c.theme, "auto"))
        theme = c.theme;
    collect_set_root(root);
    collect_set_dt(dt);
    if ((!root || !root[0]) && c.enabled[K_SOUND]) { /* the sound server answers on its own thread: give it a moment */
        sound_start();
        sound_wait(SOUND_WAIT_MS);
    }
    for (int s = 0; s < MAX(samples, 1); s++) {
        if (s) {
            if (wait_ms > 0)
                usleep((useconds_t)wait_ms * 1000);
            if (root2)
                collect_set_root(root2);
        }
        collect(&m, &c, as_panel ? COLLECT_PANEL : COLLECT_ALL, FOCUS_ALL);
        if (in_background) { /* as the panel plugin does it: the slow questions in their own thread */
            slow_wait();
            collect_merge(&m, &c);
        }
    }

    if (!strcmp(action, "--dump")) {
        GString *out = g_string_new(NULL);
        model_dump(&m, &c, out);
        fputs(out->str, stdout);
        g_string_free(out, TRUE);
        return 0;
    }
    if (!strcmp(action, "--devices")) {
        devices(&m, &c);
        return 0;
    }

    gboolean is_dark = strcmp(theme, "light") != 0;
    double w = 0, h = height;
    int kind = -1;
    Rgba fg = is_dark ? (Rgba){1, 1, 1, 1} : (Rgba){0.1, 0.1, 0.1, 1};
    if (!strcmp(action, "--render-panel")) {
        w = draw_panel(draw_scratch(), &m, &c, height, fg, max_width, NULL, NULL, -1, NULL);
    } else {
        for (int k = 0; k < K_COUNT; k++)
            if (!strcmp(kind_name, KIND_NAMES[k]))
                kind = k;
        if (kind < 0 && strcmp(kind_name, "all")) {
            fprintf(stderr, "mystats: no kind of device is called %s\n", kind_name);
            return 2;
        }
        g_strlcpy(c.popup, kind < 0 ? "combined" : "kind", sizeof c.popup);
        draw_popup(NULL, &m, &c, is_dark, kind, NULL, 740, &w, &h, NULL);
    }
    if (w < 1 || h < 1) {
        fprintf(stderr, "mystats: nothing to draw (no such device here, or it is switched off in the settings)\n");
        return 1;
    }
    double pad = !strcmp(action, "--render-panel") ? 4 : 10;
    cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, (int)(w + 2 * pad), (int)(h + 2 * pad));
    cairo_t *cr = cairo_create(surface);
    if (is_dark)
        cairo_set_source_rgb(cr, 0.22, 0.23, 0.25);
    else
        cairo_set_source_rgb(cr, 0.86, 0.86, 0.87);
    cairo_paint(cr);
    cairo_translate(cr, pad, pad);
    if (!strcmp(action, "--render-panel"))
        draw_panel(cr, &m, &c, height, fg, max_width, NULL, NULL, -1, NULL);
    else
        draw_popup(cr, &m, &c, is_dark, kind, NULL, 740, NULL, NULL, NULL);
    cairo_status_t status = cairo_surface_write_to_png(surface, file);
    cairo_destroy(cr);
    cairo_surface_destroy(surface);
    if (status != CAIRO_STATUS_SUCCESS) {
        fprintf(stderr, "mystats: could not write %s: %s\n", file, cairo_status_to_string(status));
        return 1;
    }
    g_free(settings);
    return 0;
}
