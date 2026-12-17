/* MyStats: what cannot be read in an instant. How full a file system is, how warm a drive is,
 * how full a disk mounted over the network is, what a disk says of its health (asked from UDisks2) and who the Bluetooth radio knows (asked
 * from BlueZ) each wait for a device or for another program, and a disk that is failing or a
 * service that hangs can take seconds to answer. So none of it is asked on the thread that
 * paints: collect.c posts a job here, a single worker thread runs it, and the answers are merged
 * into the model when they are in. A job that never ends costs only its own answers. */
#include "collect.h"
#include <fcntl.h>
#include <gio/gio.h>
#include <string.h>
#include <sys/statvfs.h>
#include <unistd.h>

#define UDISKS "org.freedesktop.UDisks2"
#define TIMEOUT_MS 800

/* ------------------------------------------------------------------ the other programs */

static GDBusConnection *system_bus(void)
{
    static GDBusConnection *bus;
    if (bus && g_dbus_connection_is_closed(bus))
        g_clear_object(&bus);
    if (!bus && (bus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, NULL)))
        g_dbus_connection_set_exit_on_close(bus, FALSE); /* a restart of the bus is not the end of the panel item */
    return bus;
}

static GVariant *call(GDBusConnection *bus, const char *service, const char *path, const char *interface, const char *method,
                      GVariant *args, const char *reply)
{
    return g_dbus_connection_call_sync(bus, service, path, interface, method, args, G_VARIANT_TYPE(reply),
                                       G_DBUS_CALL_FLAGS_NO_AUTO_START, TIMEOUT_MS, NULL, NULL);
}

static const char *last_part(const char *path)
{
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

/* The SMART health of each disk. The disks themselves answer only root; UDisks2 reads them on
 * its own schedule and tells any user what it last read, so asking wakes no disk. */
static void ask_smart(GDBusConnection *bus, SlowJob *j)
{
    for (int i = 0; i < j->n_disks; i++) {
        SmartInfo *s = &j->smart_of[i];
        char path[128];
        const char *drive = NULL;
        memset(s, 0, sizeof *s);
        g_snprintf(path, sizeof path, "/org/freedesktop/UDisks2/block_devices/%s", j->disk[i]);
        GVariant *answer = call(bus, UDISKS, path, "org.freedesktop.DBus.Properties", "Get",
                                g_variant_new("(ss)", UDISKS ".Block", "Drive"), "(v)"),
                 *value = NULL, *all;
        if (!answer)
            continue;
        g_variant_get(answer, "(v)", &value);
        if (g_variant_is_of_type(value, G_VARIANT_TYPE_OBJECT_PATH))
            drive = g_variant_get_string(value, NULL);
        all = drive && strlen(drive) > 1 ? call(bus, UDISKS, drive, "org.freedesktop.DBus.Properties", "GetAll",
                                                g_variant_new("(s)", UDISKS ".Drive.Ata"), "(a{sv})")
                                         : NULL;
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
                s->state = SMART_NONE;
            else if (updated)
                s->state = failing || attrs > 0 ? SMART_FAILING : bad > 0 ? SMART_WORN : SMART_GOOD;
            s->bad = MAX(bad, 0);
            s->attrs = attrs;
            s->hours = (double)seconds / 3600;
            s->temp = kelvin > 200 ? kelvin - 273.15 : -1;
            g_strlcpy(s->test, test, sizeof s->test);
            g_variant_unref(props);
            g_variant_unref(all);
        }
        g_variant_unref(value);
        g_variant_unref(answer);
    }
}

static int by_connection(const void *a, const void *b)
{
    const BtDev *x = a, *y = b;
    return x->connected != y->connected ? y->connected - x->connected : g_ascii_strcasecmp(x->name, y->name);
}

static BtInfo *radio(SlowJob *j, const char *path)
{
    for (int i = 0; i < j->n_bt; i++)
        if (!strcmp(j->bt[i], last_part(path)))
            return &j->bt_of[i];
    return NULL;
}

/* The name and address of each radio and the devices it knows: the paired ones and whatever is
 * connected now, the connected first. */
static void ask_bluez(GDBusConnection *bus, SlowJob *j)
{
    memset(j->bt_of, 0, sizeof j->bt_of);
    GVariant *answer = call(bus, "org.bluez", "/", "org.freedesktop.DBus.ObjectManager", "GetManagedObjects", NULL,
                            "(a{oa{sa{sv}}})");
    if (!answer)
        return;
    GVariantIter *objects, *interfaces;
    const char *path;
    g_variant_get(answer, "(a{oa{sa{sv}}})", &objects);
    while (g_variant_iter_next(objects, "{&oa{sa{sv}}}", &path, &interfaces)) {
        const char *interface;
        GVariant *props;
        BtDev dev = {.battery = -1};
        BtInfo *owner = NULL;
        gboolean is_device = FALSE, paired = FALSE;
        while (g_variant_iter_next(interfaces, "{&s@a{sv}}", &interface, &props)) {
            const char *text = NULL;
            BtInfo *own = !strcmp(interface, "org.bluez.Adapter1") ? radio(j, path) : NULL;
            if (own) {
                if (g_variant_lookup(props, "Alias", "&s", &text))
                    g_strlcpy(own->name, text, sizeof own->name);
                if (g_variant_lookup(props, "Address", "&s", &text))
                    g_strlcpy(own->address, text, sizeof own->address);
                g_variant_lookup(props, "Discovering", "b", &own->discovering);
                g_variant_lookup(props, "Pairable", "b", &own->pairable);
                g_variant_lookup(props, "Discoverable", "b", &own->discoverable);
                guchar version = 0;
                if (g_variant_lookup(props, "Version", "y", &version))
                    own->version = version;
            } else if (!strcmp(interface, "org.bluez.Device1")) {
                is_device = TRUE;
                if (g_variant_lookup(props, "Alias", "&s", &text) || g_variant_lookup(props, "Address", "&s", &text))
                    g_strlcpy(dev.name, text, sizeof dev.name);
                g_variant_lookup(props, "Connected", "b", &dev.connected);
                g_variant_lookup(props, "Paired", "b", &paired);
                if (g_variant_lookup(props, "Adapter", "&o", &text))
                    owner = radio(j, text);
            } else if (!strcmp(interface, "org.bluez.Battery1")) {
                guchar percent = 0;
                if (g_variant_lookup(props, "Percentage", "y", &percent))
                    dev.battery = percent;
            }
            g_variant_unref(props);
        }
        g_variant_iter_free(interfaces);
        if (is_device && owner && (paired || dev.connected) && owner->n_dev < MAX_BTDEV)
            owner->dev[owner->n_dev++] = dev;
    }
    g_variant_iter_free(objects);
    g_variant_unref(answer);
    for (int i = 0; i < j->n_bt; i++)
        qsort(j->bt_of[i].dev, (size_t)j->bt_of[i].n_dev, sizeof(BtDev), by_connection);
}

/* ------------------------------------------------------------------ the devices */

/* The number a small file holds, or -1. */
static double number_in(const char *path)
{
    char text[32], *end;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    ssize_t n = read(fd, text, sizeof text - 1);
    close(fd);
    if (n <= 0)
        return -1;
    text[n] = '\0';
    double v = g_ascii_strtod(text, &end);
    return end == text ? -1 : v;
}

static void measure(SlowSpace *s)
{
    struct statvfs vfs;
    s->ok = !statvfs(s->path, &vfs) && vfs.f_blocks;
    if (!s->ok)
        return;
    s->total = (guint64)vfs.f_blocks * vfs.f_frsize;
    /* what `df` calls used: the part root keeps for itself is not free to the user */
    s->used = s->total - (guint64)vfs.f_bfree * vfs.f_frsize;
    guint64 reach = s->used + (guint64)vfs.f_bavail * vfs.f_frsize;
    if (reach && reach < s->total)
        s->total = reach;
}

/* A disk of another computer answers when that computer does, and a server that is gone can
 * keep its asker waiting for minutes. So every network disk is asked by a thread of its own, and
 * this lane waits for the answers only a moment. One that does not answer in that moment reads
 * as not answering, by itself: the others, and the disks of this computer, are told as ever.
 * While its asker is still held up no second one is sent after it, so there is never more than
 * one waiting thread for each network disk. */
#define SHARES_WAIT_US 1500000
typedef struct {
    SlowSpace answer;
    gboolean asking; /* a thread is out asking, and has not come back */
    gboolean wanted; /* it is in the job at hand */
} NetDisk;
static GMutex net_lock;
static GCond net_wake;
static NetDisk net[MAX_SHARES * 2];
static char delayed[256]; /* tests: this one takes `delay_s` to answer */
static double delay_s;

void slow_test_delay(const char *path, double seconds)
{
    g_strlcpy(delayed, path, sizeof delayed);
    delay_s = seconds;
}

static gpointer net_asker(gpointer data)
{
    NetDisk *d = data;
    SlowSpace mine = d->answer; /* the path does not change while `asking` holds the slot */
    if (delay_s > 0 && !strcmp(mine.path, delayed))
        g_usleep((gulong)(delay_s * G_USEC_PER_SEC));
    measure(&mine);
    g_mutex_lock(&net_lock);
    d->answer = mine;
    d->asking = FALSE;
    g_cond_broadcast(&net_wake);
    g_mutex_unlock(&net_lock);
    return NULL;
}

static void ask_shares(SlowJob *j)
{
    NetDisk *of[MAX_SHARES] = {NULL};
    gboolean sent[MAX_SHARES] = {FALSE};
    g_mutex_lock(&net_lock);
    for (guint k = 0; k < G_N_ELEMENTS(net); k++)
        net[k].wanted = FALSE;
    for (int i = 0; i < j->n_shares; i++) {
        NetDisk *slot = NULL;
        for (guint k = 0; k < G_N_ELEMENTS(net) && !of[i]; k++)
            if (!strcmp(net[k].answer.path, j->share[i].path))
                of[i] = &net[k];
        /* a new one takes the place of one that is no longer mounted and has no asker out */
        for (guint k = 0; k < G_N_ELEMENTS(net) && !of[i] && !slot; k++)
            if (!net[k].asking && !net[k].wanted)
                slot = &net[k];
        if (!of[i] && slot) {
            memset(slot, 0, sizeof *slot);
            g_strlcpy(slot->answer.path, j->share[i].path, sizeof slot->answer.path);
            of[i] = slot;
        }
        if (!of[i])
            continue;
        of[i]->wanted = TRUE;
        if (!of[i]->asking) {
            of[i]->asking = sent[i] = TRUE;
            GThread *asker = g_thread_try_new("mystats-net", net_asker, of[i], NULL);
            if (asker)
                g_thread_unref(asker);
            else
                of[i]->asking = sent[i] = FALSE;
        }
    }
    /* wait a moment for those just asked; one that was held up before is not waited for again */
    gint64 until = g_get_monotonic_time() + SHARES_WAIT_US;
    for (gboolean out = TRUE; out;) {
        out = FALSE;
        for (int i = 0; i < j->n_shares; i++)
            out |= sent[i] && of[i]->asking;
        if (out && !g_cond_wait_until(&net_wake, &net_lock, until))
            break;
    }
    for (int i = 0; i < j->n_shares; i++) {
        if (of[i] && !of[i]->asking)
            j->share[i] = of[i]->answer;
        else
            j->share[i].ok = FALSE; /* this one, and only this one, is not answering */
    }
    g_mutex_unlock(&net_lock);
}

static void run(SlowJob *j)
{
    for (int i = 0; i < j->n_mounts; i++)
        measure(&j->space[i]);
    if (j->n_shares)
        ask_shares(j);
    for (int i = 0; i < j->n_temps; i++)
        j->temp[i] = number_in(j->temp_path[i]);
    GDBusConnection *bus = j->smart || j->bluez ? system_bus() : NULL;
    if (bus && j->smart)
        ask_smart(bus, j);
    else if (j->smart)
        memset(j->smart_of, 0, sizeof j->smart_of);
    if (bus && j->bluez)
        ask_bluez(bus, j);
    else if (j->bluez)
        memset(j->bt_of, 0, sizeof j->bt_of);
}

/* ------------------------------------------------------------------ the lane */

static GMutex lock;
static GCond wake;
static SlowJob work; /* the worker's while RUNNING, anyone's under the lock otherwise */
static enum { IDLE, RUNNING, FINISHED } state;
static void (*done)(gpointer);
static gpointer done_data;
static gboolean background;

static gboolean tell(gpointer unused)
{
    if (done)
        done(done_data);
    return G_SOURCE_REMOVE;
}

static gpointer worker(gpointer unused)
{
    g_mutex_lock(&lock);
    for (;;) {
        while (state != RUNNING)
            g_cond_wait(&wake, &lock);
        g_mutex_unlock(&lock);
        run(&work);
        g_mutex_lock(&lock);
        state = FINISHED;
        g_cond_broadcast(&wake);
        g_mutex_unlock(&lock);
        g_main_context_invoke(NULL, tell, NULL); /* on the main loop, where the model lives */
        g_mutex_lock(&lock);
    }
    return NULL;
}

void slow_background(void (*when_done)(gpointer), gpointer data)
{
    done = when_done;
    done_data = data;
    if (when_done && !background) {
        background = TRUE;
        g_thread_unref(g_thread_new("mystats-slow", worker, NULL));
    }
}

gboolean slow_post(const SlowJob *job)
{
    g_mutex_lock(&lock);
    gboolean taken = state == IDLE;
    if (taken) {
        work = *job;
        state = background ? RUNNING : FINISHED;
        if (background)
            g_cond_broadcast(&wake);
        else
            run(&work);
    }
    g_mutex_unlock(&lock);
    return taken;
}

gboolean slow_take(SlowJob *out)
{
    g_mutex_lock(&lock);
    gboolean ready = state == FINISHED;
    if (ready) {
        *out = work;
        state = IDLE;
    }
    g_mutex_unlock(&lock);
    return ready;
}

void slow_wait(void)
{
    g_mutex_lock(&lock);
    while (state == RUNNING)
        g_cond_wait(&wake, &lock);
    g_mutex_unlock(&lock);
}
