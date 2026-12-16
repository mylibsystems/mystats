/* MyStats: the Bluetooth devices. Whether the radio is on and how many links it holds is read
 * from /sys by collect.c; who is on the other end (names, connected or not, their batteries) is
 * asked from the Bluetooth service (BlueZ) over D-Bus, only while a popup is open. */
#include "collect.h"
#include <gio/gio.h>
#include <string.h>

#define TIMEOUT_MS 800

static int by_connection(const void *a, const void *b)
{
    const BtDev *x = a, *y = b;
    return x->connected != y->connected ? y->connected - x->connected : g_ascii_strcasecmp(x->name, y->name);
}

void collect_bluez(Model *m)
{
    static GDBusConnection *bus;
    static gboolean tried;
    if (!tried) {
        tried = TRUE;
        bus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, NULL);
    }
    for (int i = 0; i < m->n_bt; i++)
        m->bt[i].n_dev = 0;
    if (!bus || !m->n_bt)
        return;
    GVariant *answer = g_dbus_connection_call_sync(bus, "org.bluez", "/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects",
                                                   NULL, G_VARIANT_TYPE("(a{oa{sa{sv}}})"), G_DBUS_CALL_FLAGS_NO_AUTO_START,
                                                   TIMEOUT_MS, NULL, NULL);
    if (!answer)
        return;
    GVariantIter *objects, *interfaces;
    const char *path;
    g_variant_get(answer, "(a{oa{sa{sv}}})", &objects);
    while (g_variant_iter_next(objects, "{&oa{sa{sv}}}", &path, &interfaces)) {
        const char *interface;
        GVariant *props;
        BtDev dev = {.battery = -1};
        Bt *owner = NULL;
        gboolean is_device = FALSE, paired = FALSE;
        while (g_variant_iter_next(interfaces, "{&s@a{sv}}", &interface, &props)) {
            const char *text = NULL;
            if (!strcmp(interface, "org.bluez.Adapter1")) {
                const char *slash = strrchr(path, '/');
                int at = model_find(m, K_BT, slash ? slash + 1 : path);
                if (at >= 0) {
                    if (g_variant_lookup(props, "Alias", "&s", &text))
                        g_strlcpy(m->bt[at].name, text, sizeof m->bt[at].name);
                    if (g_variant_lookup(props, "Address", "&s", &text))
                        g_strlcpy(m->bt[at].address, text, sizeof m->bt[at].address);
                    g_variant_lookup(props, "Discovering", "b", &m->bt[at].discovering);
                }
            } else if (!strcmp(interface, "org.bluez.Device1")) {
                is_device = TRUE;
                if (g_variant_lookup(props, "Alias", "&s", &text) || g_variant_lookup(props, "Address", "&s", &text))
                    g_strlcpy(dev.name, text, sizeof dev.name);
                g_variant_lookup(props, "Connected", "b", &dev.connected);
                g_variant_lookup(props, "Paired", "b", &paired);
                if (g_variant_lookup(props, "Adapter", "&o", &text)) {
                    const char *slash = strrchr(text, '/');
                    int at = model_find(m, K_BT, slash ? slash + 1 : text);
                    owner = at >= 0 ? &m->bt[at] : NULL;
                }
            } else if (!strcmp(interface, "org.bluez.Battery1")) {
                guchar percent = 0;
                if (g_variant_lookup(props, "Percentage", "y", &percent))
                    dev.battery = percent;
            }
            g_variant_unref(props);
        }
        g_variant_iter_free(interfaces);
        /* the devices this computer knows: paired ones, and whatever is connected now */
        if (is_device && owner && (paired || dev.connected) && owner->n_dev < MAX_BTDEV)
            owner->dev[owner->n_dev++] = dev;
    }
    g_variant_iter_free(objects);
    g_variant_unref(answer);
    for (int i = 0; i < m->n_bt; i++)
        qsort(m->bt[i].dev, (size_t)m->bt[i].n_dev, sizeof(BtDev), by_connection);
}
