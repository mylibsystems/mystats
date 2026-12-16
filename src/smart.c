/* MyStats: the SMART health of the disks. The disks themselves answer only root; the system's
 * disk service (UDisks2) reads them on its own schedule and tells any user what it last read,
 * so asking it wakes no disk and needs no password. Asked only while a popup is open. */
#include "collect.h"
#include <gio/gio.h>
#include <string.h>

#define SERVICE "org.freedesktop.UDisks2"
#define TIMEOUT_MS 800

static GVariant *ask(GDBusConnection *bus, const char *path, const char *method, GVariant *args, const char *reply)
{
    return g_dbus_connection_call_sync(bus, SERVICE, path, "org.freedesktop.DBus.Properties", method, args, G_VARIANT_TYPE(reply),
                                       G_DBUS_CALL_FLAGS_NO_AUTO_START, TIMEOUT_MS, NULL, NULL);
}

void collect_smart(Model *m)
{
    static GDBusConnection *bus;
    static gboolean tried;
    if (!tried) {
        tried = TRUE;
        bus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, NULL);
    }
    for (int i = 0; bus && i < m->n_disk; i++) {
        Disk *d = &m->disk[i];
        char path[128];
        const char *drive = NULL;
        d->smart = SMART_UNKNOWN;
        g_snprintf(path, sizeof path, "/org/freedesktop/UDisks2/block_devices/%s", d->id);
        GVariant *answer = ask(bus, path, "Get", g_variant_new("(ss)", SERVICE ".Block", "Drive"), "(v)"), *value = NULL, *all;
        if (!answer)
            continue;
        g_variant_get(answer, "(v)", &value);
        if (g_variant_is_of_type(value, G_VARIANT_TYPE_OBJECT_PATH))
            drive = g_variant_get_string(value, NULL);
        all = drive && strlen(drive) > 1 ? ask(bus, drive, "GetAll", g_variant_new("(s)", SERVICE ".Drive.Ata"), "(a{sv})") : NULL;
        if (all) {
            GVariant *props = g_variant_get_child_value(all, 0);
            gboolean supported = FALSE, enabled = FALSE, failing = FALSE;
            gint32 attrs = 0;
            gint64 bad = 0;
            guint64 seconds = 0, updated = 0;
            double kelvin = 0;
            const char *test = "";
            g_variant_lookup(props, "SmartSupported", "b", &supported);
            g_variant_lookup(props, "SmartEnabled", "b", &enabled);
            g_variant_lookup(props, "SmartFailing", "b", &failing);
            g_variant_lookup(props, "SmartNumAttributesFailing", "i", &attrs);
            g_variant_lookup(props, "SmartNumBadSectors", "x", &bad);
            g_variant_lookup(props, "SmartPowerOnSeconds", "t", &seconds);
            g_variant_lookup(props, "SmartUpdated", "t", &updated);
            g_variant_lookup(props, "SmartTemperature", "d", &kelvin);
            g_variant_lookup(props, "SmartSelftestStatus", "&s", &test);
            if (!supported || !enabled)
                d->smart = SMART_NONE;
            else if (updated)
                d->smart = failing || attrs > 0 ? SMART_FAILING : bad > 0 ? SMART_WORN : SMART_GOOD;
            d->smart_bad = MAX(bad, 0);
            d->smart_attrs = attrs;
            d->smart_hours = (double)seconds / 3600;
            d->smart_temp = kelvin > 200 ? kelvin - 273.15 : -1;
            g_strlcpy(d->smart_test, test, sizeof d->smart_test);
            g_variant_unref(props);
            g_variant_unref(all);
        }
        g_variant_unref(value);
        g_variant_unref(answer);
    }
}
