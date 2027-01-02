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

static GDBusConnection *session_bus(void)
{
    static GDBusConnection *bus;
    if (bus && g_dbus_connection_is_closed(bus))
        g_clear_object(&bus);
    if (!bus && (bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL)))
        g_dbus_connection_set_exit_on_close(bus, FALSE);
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

static char fake_root[256]; /* tests: the made-up machine, whose services are files */

/* How worn a disk is, from the attributes the service last read: the life a solid-state disk has left, what was
 * written to it in its whole life, how many times it was switched on. A maker numbers the life as it likes:
 * 231 and 233 count it down from 100 in their value; 232 is the life only where the service names it so. */
#define SMART_PERCENT_SMALL 5
#define SMART_PERCENT 6
#define SMART_MB 7
static void ask_wear(GDBusConnection *bus, const char *drive, SmartInfo *s)
{
    GVariant *answer = call(bus, UDISKS, drive, UDISKS ".Drive.Ata", "SmartGetAttributes", g_variant_new("(a{sv})", NULL), "(a(ysqiiixia{sv}))");
    if (!answer)
        return;
    GVariantIter *it;
    guchar id;
    const char *name;
    guint16 flags;
    gint32 value, worst, threshold, unit;
    gint64 pretty;
    int rank = 0;
    g_variant_get(answer, "(a(ysqiiixia{sv}))", &it);
    while (g_variant_iter_next(it, "(y&sqiiixi@a{sv})", &id, &name, &flags, &value, &worst, &threshold, &pretty, &unit, NULL)) {
        gboolean percent = (unit == SMART_PERCENT || unit == SMART_PERCENT_SMALL) && pretty >= 0 && pretty <= 100;
        int now = id == 231 ? 3 : id == 233 ? 2 : id == 232 && !strcmp(name, "endurance-remaining") ? 1 : 0;
        if (now > rank && (percent || (now > 1 && value > 0 && value <= 100))) {
            rank = now;
            s->life = percent ? (int)pretty : value;
        }
        if (id == 241 && unit == SMART_MB && pretty > 0)
            s->written = (double)pretty * 1e6;
        if (id == 12 && pretty > 0)
            s->cycles = (int)MIN(pretty, G_MAXINT);
    }
    g_variant_iter_free(it);
    g_variant_unref(answer);
}

/* Tests: what the disks tell of their health, as a file with a group per disk. */
static void fake_smart(SlowJob *j)
{
    char file[300];
    memset(j->smart_of, 0, sizeof j->smart_of);
    g_snprintf(file, sizeof file, "%s/smart.ini", fake_root);
    GKeyFile *kf = g_key_file_new();
    if (g_key_file_load_from_file(kf, file, G_KEY_FILE_NONE, NULL))
        for (int i = 0; i < j->n_disks; i++) {
            SmartInfo *s = &j->smart_of[i];
            const char *g = j->disk[i];
            if (!g_key_file_has_group(kf, g))
                continue;
            s->bad = g_key_file_get_int64(kf, g, "bad", NULL);
            s->state = g_key_file_get_boolean(kf, g, "failing", NULL) ? SMART_FAILING : s->bad ? SMART_WORN : SMART_GOOD;
            s->hours = g_key_file_get_double(kf, g, "hours", NULL);
            s->written = g_key_file_get_double(kf, g, "written_mb", NULL) * 1e6;
            s->life = g_key_file_has_key(kf, g, "life", NULL) ? g_key_file_get_integer(kf, g, "life", NULL) : -1;
            s->cycles = g_key_file_get_integer(kf, g, "cycles", NULL);
            s->temp = -1;
            char *test = g_key_file_get_string(kf, g, "test", NULL);
            g_strlcpy(s->test, test ? test : "", sizeof s->test);
            g_free(test);
        }
    g_key_file_free(kf);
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
            s->life = -1;
            if (s->state > SMART_NONE)
                ask_wear(bus, drive, s);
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

/* ------------------------------------------------------------------ what a Bluetooth device is */

/* What the service tells of a device, before it is put in words. */
typedef struct {
    BtInfo *owner;
    char name[56], address[20], icon[32], uuids[600], state[12], track[60];
    guint32 class;
    int appearance, battery, signal, codec, volume; /* < 0 = not told (signal: see has_signal) */
    guint8 conf[16];
    int n_conf;
    gboolean connected, paired, trusted, blocked, low_energy, has_signal;
} BtRaw;

/* The short form of a standard service number: " 110b" of 0000110b-0000-1000-8000-00805f9b34fb. */
static void add_uuid(BtRaw *r, const char *uuid)
{
    gsize at = strlen(r->uuids);
    if (strlen(uuid) < 36 || g_ascii_strcasecmp(uuid + 8, "-0000-1000-8000-00805f9b34fb") || strncmp(uuid, "0000", 4) ||
        at + 6 >= sizeof r->uuids)
        return;
    r->uuids[at] = ' ';
    for (int i = 0; i < 4; i++)
        r->uuids[at + 1 + i] = g_ascii_tolower(uuid[4 + i]);
    r->uuids[at + 5] = '\0';
}

static gboolean serves(const BtRaw *r, const char *shorts)
{
    char one[8] = " ";
    for (const char *p = shorts; *p; p += p[4] ? 5 : 4) {
        memcpy(one + 1, p, 4);
        one[5] = '\0';
        if (strstr(r->uuids, one))
            return TRUE;
    }
    return FALSE;
}

/* What kind of thing it is. The class a classic device announces says it most exactly; then the picture the
 * service chose for it; then what a low-energy device says it looks like; then what it serves. */
static const char *bt_type(const BtRaw *r)
{
    static const char *const AV[] = {NULL, "Headset", "Hands-free", NULL, "Microphone", "Speaker", "Headphones", "Portable audio",
                                     "Car audio", "Set-top box", "Hi-fi audio", "Video recorder", "Video camera", "Camcorder",
                                     "Monitor", "Display with speaker", "Video conferencing", NULL, "Game or toy"};
    static const char *const POINT[] = {NULL, "Joystick", "Gamepad", "Remote control", "Sensor", "Drawing tablet", "Card reader",
                                        "Pen", "Scanner", "Wand"};
    static const char *const WEAR[] = {NULL, "Watch", "Pager", "Jacket", "Helmet", "Glasses"};
    static const char *const TOY[] = {NULL, "Toy robot", "Toy vehicle", "Doll", "Game controller", "Game"};
    static const char *const HEALTH[] = {NULL, "Blood pressure monitor", "Thermometer", "Scale", "Glucose meter", "Pulse oximeter",
                                         "Heart rate monitor", "Health display", "Step counter"};
    static const struct { const char *icon, *type; } ICONS[] = {
        {"audio-headset", "Headset"}, {"audio-headphones", "Headphones"}, {"audio-card", "Audio device"},
        {"audio-speakers", "Speaker"}, {"input-keyboard", "Keyboard"}, {"input-mouse", "Mouse"}, {"input-gaming", "Gamepad"},
        {"input-tablet", "Drawing tablet"}, {"phone", "Phone"}, {"computer", "Computer"}, {"camera-photo", "Camera"},
        {"camera-video", "Video camera"}, {"printer", "Printer"}, {"scanner", "Scanner"}, {"modem", "Modem"},
        {"network-wireless", "Network device"}, {"video-display", "Display"}, {"multimedia-player", "Media player"}};
    static const struct { int category; const char *type; } LOOKS[] = {
        {1, "Phone"}, {2, "Computer"}, {3, "Watch"}, {4, "Clock"}, {5, "Display"}, {6, "Remote control"}, {7, "Glasses"},
        {8, "Tag"}, {9, "Keyring"}, {10, "Media player"}, {11, "Barcode scanner"}, {12, "Thermometer"},
        {13, "Heart rate monitor"}, {14, "Blood pressure monitor"}, {16, "Glucose meter"}, {17, "Running sensor"},
        {18, "Cycling sensor"}, {19, "Control device"}, {20, "Network device"}, {21, "Sensor"}, {22, "Light"}, {23, "Fan"},
        {24, "Heating or cooling"}, {27, "Access control"}, {28, "Motorized device"}, {29, "Power device"}, {30, "Light source"},
        {33, "Speaker"}, {34, "Audio source"}, {35, "Motor vehicle"}, {36, "Home appliance"}, {37, "Earbuds"}, {38, "Hearing aid"},
        {39, "Game controller"}, {49, "Pulse oximeter"}, {50, "Scale"}, {51, "Mobility device"}, {52, "Glucose monitor"},
        {53, "Insulin pump"}, {81, "Sports sensor"}};
    static const char *const HID_LOOKS[] = {NULL, "Keyboard", "Mouse", "Joystick", "Gamepad", "Drawing tablet", "Card reader", "Pen",
                                            "Barcode scanner", "Touchpad", "Presentation remote"};
#define AT(table, i) ((i) < (int)G_N_ELEMENTS(table) ? table[i] : NULL)
    int major = (r->class >> 8) & 0x1f, minor = (r->class >> 2) & 0x3f;
    const char *t = NULL;
    switch (major) {
    case 4: t = AT(AV, minor); break;
    case 5:
        t = (minor >> 4) == 3 ? "Keyboard with pointer" : (minor >> 4) == 1 ? "Keyboard" : AT(POINT, minor & 0xf);
        if (!t && (minor >> 4) == 2)
            t = "Mouse";
        break;
    case 6: t = minor & 8 ? "Printer" : minor & 4 ? "Scanner" : minor & 2 ? "Camera" : minor & 1 ? "Display" : NULL; break;
    case 7: t = AT(WEAR, minor); break;
    case 8: t = AT(TOY, minor); break;
    case 9: t = AT(HEALTH, minor); break;
    default: break;
    }
    for (guint i = 0; !t && r->icon[0] && i < G_N_ELEMENTS(ICONS); i++)
        if (!strcmp(r->icon, ICONS[i].icon))
            t = ICONS[i].type;
    if (!t && r->appearance > 0 && (r->appearance >> 6) == 15)
        t = AT(HID_LOOKS, r->appearance & 0x3f);
    for (guint i = 0; !t && r->appearance > 0 && i < G_N_ELEMENTS(LOOKS); i++)
        if ((r->appearance >> 6) == LOOKS[i].category)
            t = LOOKS[i].type;
#undef AT
    if (!t)
        t = major == 1 ? "Computer" : major == 2 ? "Phone" : major == 3 ? "Network device" : major == 4 ? "Audio device"
          : major == 5 ? "Input device" : major == 6 ? "Imaging device" : major == 7 ? "Wearable" : major == 8 ? "Toy"
          : major == 9 ? "Health device" : NULL;
    if (!t)
        t = serves(r, "1124 1812") ? "Input device" : serves(r, "110b 110a 111e 1108 184e") ? "Audio device"
          : serves(r, "180d") ? "Heart rate monitor" : serves(r, "1816") ? "Cycling sensor" : serves(r, "1814") ? "Running sensor"
          : serves(r, "1809") ? "Thermometer" : serves(r, "181d") ? "Scale" : serves(r, "1810") ? "Blood pressure monitor" : "";
    return t;
}

/* What it can do over Bluetooth, by the usual short names, as many as fit. */
static void bt_profiles(const BtRaw *r, char *out, gsize n)
{
    static const struct { const char *uuids, *name; } P[] = {
        {"110b 110a", "A2DP"}, {"110e 110c", "AVRCP"}, {"111e 111f", "HFP"}, {"1108 1112", "HSP"}, {"1124 1812", "HID"},
        {"184e 1850 1844", "LE Audio"}, {"1105", "File push"}, {"1106", "Files"}, {"112f 1130", "Phone book"},
        {"1132 1134", "Messages"}, {"1115 1116", "Network"}, {"1103", "Dial-up"}, {"1101", "Serial"}, {"180d", "Heart rate"},
        {"1816", "Cycling"}, {"1814", "Running"}, {"1809", "Temperature"}, {"181d", "Weight"}, {"1810", "Blood pressure"},
        {"180f", "Battery"}};
    out[0] = '\0';
    for (guint i = 0; i < G_N_ELEMENTS(P); i++) {
        if (!serves(r, P[i].uuids) || strlen(out) + strlen(P[i].name) + 3 > n)
            continue;
        if (out[0])
            g_strlcat(out, ", ", n);
        g_strlcat(out, P[i].name, n);
    }
}

/* The name of the audio codec of its link: the standard ones by number, a maker's own by the maker and its number. */
static const char *bt_codec(const BtRaw *r)
{
    static const struct { int vendor, codec; const char *name; } OWN[] = {
        {0x004f, 0x0001, "aptX"}, {0x000a, 0x0002, "aptX"}, {0x00d7, 0x0024, "aptX HD"}, {0x000a, 0x0001, "FastStream"},
        {0x00d7, 0x0002, "aptX Low Latency"}, {0x000a, 0x0104, "aptX TWS+"}, {0x00d7, 0x00ad, "aptX Adaptive"},
        {0x012d, 0x00aa, "LDAC"}, {0x053a, 0x484c, "LHDC"}, {0x053a, 0x4c4c, "LHDC LL"}, {0x053a, 0x4c35, "LHDC 5"},
        {0x0075, 0x0102, "Samsung HD"}, {0x0075, 0x0103, "Samsung Scalable"}, {0x05f1, 0x1005, "Opus"},
        {0x00e0, 0x0001, "Opus"}, {0x08a9, 0x0001, "LC3plus"}};
    switch (r->codec) {
    case 0x00: return "SBC";
    case 0x01: return "MP3";
    case 0x02: return "AAC";
    case 0x03: return "USAC";
    case 0x04: return "ATRAC";
    case 0x06: return "LC3";
    case 0xff:
        if (r->n_conf >= 6) {
            int vendor = r->conf[0] | r->conf[1] << 8, codec = r->conf[4] | r->conf[5] << 8;
            for (guint i = 0; i < G_N_ELEMENTS(OWN); i++)
                if (OWN[i].vendor == vendor && OWN[i].codec == codec)
                    return OWN[i].name;
        }
        return "a maker's own codec";
    default: return "";
    }
}

/* SBC says its sampling rate in the first byte of what was agreed. */
static const char *sbc_rate(const BtRaw *r)
{
    if (r->codec != 0 || r->n_conf < 1)
        return "";
    return r->conf[0] & 0x10 ? " 48 kHz" : r->conf[0] & 0x20 ? " 44.1 kHz" : r->conf[0] & 0x40 ? " 32 kHz" : r->conf[0] & 0x80 ? " 16 kHz" : "";
}

static void bt_finish(const BtRaw *r)
{
    BtInfo *own = r->owner;
    if (!own || !(r->paired || r->connected) || own->n_dev >= MAX_BTDEV)
        return;
    BtDev *d = &own->dev[own->n_dev++];
    memset(d, 0, sizeof *d);
    g_strlcpy(d->name, r->name[0] ? r->name : r->address, sizeof d->name);
    g_strlcpy(d->address, r->address, sizeof d->address);
    g_strlcpy(d->type, bt_type(r), sizeof d->type);
    bt_profiles(r, d->profiles, sizeof d->profiles);
    d->connected = r->connected;
    d->paired = r->paired;
    d->trusted = r->trusted;
    d->blocked = r->blocked;
    d->low_energy = r->low_energy;
    d->battery = r->battery;
    d->has_signal = r->has_signal;
    d->signal = r->signal;
    if (r->connected && r->codec >= 0 && bt_codec(r)[0]) {
        g_snprintf(d->audio, sizeof d->audio, "%s%s%s", bt_codec(r), sbc_rate(r), !strcmp(r->state, "active") ? ", playing" : "");
        if (r->volume >= 0) {
            char vol[20];
            g_snprintf(vol, sizeof vol, ", volume %d %%", (int)(r->volume * 100.0 / 127 + 0.5));
            g_strlcat(d->audio, vol, sizeof d->audio);
        }
    }
    if (r->connected)
        g_strlcpy(d->track, r->track, sizeof d->track);
}

/* dev_40_ED_98_1B_33_5B at the end of a path is the device 40:ED:98:1B:33:5B. */
static void address_of(const char *path, char *out, gsize n)
{
    const char *dev = strstr(path, "/dev_");
    out[0] = '\0';
    if (!dev)
        return;
    g_strlcpy(out, dev + 5, n);
    out[strcspn(out, "/")] = '\0';
    for (char *p = out; *p; p++)
        if (*p == '_')
            *p = ':';
}

#define BT_RAWS (MAX_BT * MAX_BTDEV * 2)
static BtRaw *raw_of(BtRaw *raws, int n, const char *address)
{
    for (int i = 0; i < n; i++)
        if (address[0] && !strcmp(raws[i].address, address))
            return &raws[i];
    return NULL;
}

static void bt_sort(SlowJob *j)
{
    for (int i = 0; i < j->n_bt; i++)
        qsort(j->bt_of[i].dev, (size_t)j->bt_of[i].n_dev, sizeof(BtDev), by_connection);
}

void slow_set_root(const char *r)
{
    g_strlcpy(fake_root, r ? r : "", sizeof fake_root);
}

/* Tests: the service's answers as a file. A group named as a radio tells of the radio; any other group is a
 * device, of the radio its `adapter` names. */
static void fake_bluez(SlowJob *j)
{
    char file[300];
    static BtRaw raws[BT_RAWS];
    memset(j->bt_of, 0, sizeof j->bt_of);
    g_snprintf(file, sizeof file, "%s/bluez.ini", fake_root);
    GKeyFile *kf = g_key_file_new();
    if (g_key_file_load_from_file(kf, file, G_KEY_FILE_NONE, NULL)) {
        gsize n = 0;
        char **groups = g_key_file_get_groups(kf, &n);
#define TEXT(key, out) G_STMT_START { char *v = g_key_file_get_string(kf, groups[g], key, NULL); if (v) g_strlcpy(out, v, sizeof out); g_free(v); } G_STMT_END
#define NUM(key, fallback) (g_key_file_has_key(kf, groups[g], key, NULL) ? (int)g_ascii_strtoll(g_key_file_get_value(kf, groups[g], key, NULL), NULL, 0) : (fallback))
#define FLAG(key) g_key_file_get_boolean(kf, groups[g], key, NULL)
        for (gsize g = 0; g < n && g < BT_RAWS; g++) {
            char adapter[32] = "", uuids[900] = "", conf[64] = "";
            BtRaw *r = &raws[g];
            memset(r, 0, sizeof *r);
            TEXT("adapter", adapter);
            if (!adapter[0]) {
                BtInfo *own = radio(j, groups[g]);
                if (own) {
                    TEXT("name", own->name);
                    TEXT("address", own->address);
                    own->version = NUM("version", 0);
                    own->pairable = FLAG("pairable");
                    own->discoverable = FLAG("discoverable");
                    own->discovering = FLAG("discovering");
                }
                continue;
            }
            r->owner = radio(j, adapter);
            TEXT("name", r->name);
            TEXT("address", r->address);
            TEXT("icon", r->icon);
            TEXT("state", r->state);
            TEXT("track", r->track);
            TEXT("uuids", uuids);
            TEXT("configuration", conf);
            r->class = (guint32)NUM("class", 0);
            r->appearance = NUM("appearance", -1);
            r->battery = NUM("battery", -1);
            r->codec = NUM("codec", -1);
            r->volume = NUM("volume", -1);
            r->has_signal = g_key_file_has_key(kf, groups[g], "signal", NULL);
            r->signal = NUM("signal", 0);
            r->connected = FLAG("connected");
            r->paired = FLAG("paired");
            r->trusted = FLAG("trusted");
            r->blocked = FLAG("blocked");
            r->low_energy = FLAG("low_energy");
            for (char *u = strtok(uuids, "; "); u; u = strtok(NULL, "; "))
                add_uuid(r, u);
            for (gsize i = 0; i + 1 < strlen(conf) && r->n_conf < (int)sizeof r->conf; i += 2)
                r->conf[r->n_conf++] = (guint8)(g_ascii_xdigit_value(conf[i]) << 4 | g_ascii_xdigit_value(conf[i + 1]));
            bt_finish(r);
        }
#undef TEXT
#undef NUM
#undef FLAG
        g_strfreev(groups);
    }
    g_key_file_free(kf);
    bt_sort(j);
}

/* The name and address of each radio and the devices it knows: the paired ones and whatever is connected now, the
 * connected first; of each what it is, what it can do, and of its audio link the codec and whether it plays. */
static void ask_bluez(GDBusConnection *bus, SlowJob *j)
{
    static BtRaw raws[BT_RAWS];
    int n_raw = 0;
    /* an audio link and a player are things of their own, each naming its device */
    struct { char address[20], state[12], track[60]; int codec, volume, n_conf; guint8 conf[16]; gboolean link; } side[BT_RAWS];
    int n_side = 0;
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
        BtRaw dev = {.battery = -1, .codec = -1, .volume = -1, .appearance = -1};
        gboolean is_device = FALSE, classic = FALSE, le = FALSE;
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
                gint16 rssi = 0;
                guint16 looks = 0;
                GVariantIter *uuids = NULL;
                is_device = TRUE;
                if (g_variant_lookup(props, "Alias", "&s", &text) || g_variant_lookup(props, "Name", "&s", &text))
                    g_strlcpy(dev.name, text, sizeof dev.name);
                if (g_variant_lookup(props, "Address", "&s", &text))
                    g_strlcpy(dev.address, text, sizeof dev.address);
                if (g_variant_lookup(props, "Icon", "&s", &text))
                    g_strlcpy(dev.icon, text, sizeof dev.icon);
                if (g_variant_lookup(props, "AddressType", "&s", &text))
                    le |= !strcmp(text, "random");
                g_variant_lookup(props, "Class", "u", &dev.class);
                if (g_variant_lookup(props, "Appearance", "q", &looks))
                    dev.appearance = looks;
                g_variant_lookup(props, "Connected", "b", &dev.connected);
                g_variant_lookup(props, "Paired", "b", &dev.paired);
                g_variant_lookup(props, "Trusted", "b", &dev.trusted);
                g_variant_lookup(props, "Blocked", "b", &dev.blocked);
                if (g_variant_lookup(props, "RSSI", "n", &rssi)) {
                    dev.has_signal = TRUE;
                    dev.signal = rssi;
                }
                if (g_variant_lookup(props, "UUIDs", "as", &uuids)) {
                    while (g_variant_iter_next(uuids, "&s", &text))
                        add_uuid(&dev, text);
                    g_variant_iter_free(uuids);
                }
                if (g_variant_lookup(props, "Adapter", "&o", &text))
                    dev.owner = radio(j, text);
            } else if (!strcmp(interface, "org.bluez.Battery1")) {
                guchar percent = 0;
                if (g_variant_lookup(props, "Percentage", "y", &percent))
                    dev.battery = percent;
            } else if (!strcmp(interface, "org.bluez.BREDR1")) {
                classic = TRUE;
            } else if (!strcmp(interface, "org.bluez.LE1")) {
                le = TRUE;
            } else if (!strcmp(interface, "org.bluez.MediaTransport1") && n_side < BT_RAWS) {
                guchar codec = 0;
                guint16 volume = 0;
                GVariant *conf = g_variant_lookup_value(props, "Configuration", G_VARIANT_TYPE_BYTESTRING);
                memset(&side[n_side], 0, sizeof side[0]);
                side[n_side].link = TRUE;
                side[n_side].codec = g_variant_lookup(props, "Codec", "y", &codec) ? codec : -1;
                side[n_side].volume = g_variant_lookup(props, "Volume", "q", &volume) ? volume : -1;
                if (g_variant_lookup(props, "State", "&s", &text))
                    g_strlcpy(side[n_side].state, text, sizeof side[0].state);
                if (conf) {
                    gsize len = 0;
                    const guint8 *bytes = g_variant_get_fixed_array(conf, &len, 1);
                    side[n_side].n_conf = (int)MIN(len, sizeof side[0].conf);
                    memcpy(side[n_side].conf, bytes, (size_t)side[n_side].n_conf);
                    g_variant_unref(conf);
                }
                address_of(path, side[n_side].address, sizeof side[0].address);
                n_side++;
            } else if (!strcmp(interface, "org.bluez.MediaPlayer1") && n_side < BT_RAWS) {
                GVariant *track = g_variant_lookup_value(props, "Track", G_VARIANT_TYPE("a{sv}"));
                const char *title = NULL, *artist = NULL, *status = "";
                memset(&side[n_side], 0, sizeof side[0]);
                g_variant_lookup(props, "Status", "&s", &status);
                if (track) {
                    g_variant_lookup(track, "Title", "&s", &title);
                    g_variant_lookup(track, "Artist", "&s", &artist);
                    if (title && title[0] && !strcmp(status, "playing"))
                        g_snprintf(side[n_side].track, sizeof side[0].track, "%s%s%s", title, artist && artist[0] ? " · " : "",
                                   artist ? artist : "");
                    g_variant_unref(track);
                }
                address_of(path, side[n_side].address, sizeof side[0].address);
                n_side++;
            }
            g_variant_unref(props);
        }
        g_variant_iter_free(interfaces);
        if (is_device && n_raw < BT_RAWS) {
            dev.low_energy = le && !classic;
            raws[n_raw++] = dev;
        }
    }
    g_variant_iter_free(objects);
    g_variant_unref(answer);
    for (int i = 0; i < n_side; i++) {
        BtRaw *r = raw_of(raws, n_raw, side[i].address);
        if (!r)
            continue;
        if (side[i].link && (r->codec < 0 || !strcmp(side[i].state, "active"))) { /* of two links the one that plays */
            r->codec = side[i].codec;
            r->volume = side[i].volume;
            r->n_conf = side[i].n_conf;
            memcpy(r->conf, side[i].conf, sizeof r->conf);
            g_strlcpy(r->state, side[i].state, sizeof r->state);
        } else if (!side[i].link && side[i].track[0]) {
            g_strlcpy(r->track, side[i].track, sizeof r->track);
        }
    }
    for (int i = 0; i < n_raw; i++)
        bt_finish(&raws[i]);
    bt_sort(j);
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

/* What the media players play: each program that plays music or video (a browser too) puts itself on the session's
 * bus under org.mpris.MediaPlayer2.<name> and tells its state and the title there. */
#define MPRIS "org.mpris.MediaPlayer2"
static void ask_players(GDBusConnection *bus, SlowJob *j)
{
    j->n_players = 0;
    memset(j->player, 0, sizeof j->player);
    GVariant *names = bus ? call(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "ListNames", NULL, "(as)") : NULL;
    if (!names)
        return;
    GVariantIter *it = NULL;
    const char *name;
    g_variant_get(names, "(as)", &it);
    while (g_variant_iter_next(it, "&s", &name) && j->n_players < MAX_PLAYERS) {
        if (!g_str_has_prefix(name, MPRIS "."))
            continue;
        Player *p = &j->player[j->n_players];
        guint32 pid = 0;
        GVariant *v = call(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "GetConnectionUnixProcessID",
                           g_variant_new("(s)", name), "(u)");
        if (!v)
            continue;
        g_variant_get(v, "(u)", &pid);
        g_variant_unref(v);
        for (int what = 0; what < 2; what++) {
            GVariant *inner = NULL;
            v = call(bus, name, "/org/mpris/MediaPlayer2", "org.freedesktop.DBus.Properties", "Get",
                     g_variant_new("(ss)", MPRIS ".Player", what ? "Metadata" : "PlaybackStatus"), "(v)");
            if (!v)
                continue;
            g_variant_get(v, "(v)", &inner);
            const char *text = NULL;
            if (!what && g_variant_is_of_type(inner, G_VARIANT_TYPE_STRING))
                p->playing = !strcmp(g_variant_get_string(inner, NULL), "Playing");
            else if (what && g_variant_is_of_type(inner, G_VARIANT_TYPE("a{sv}")) && g_variant_lookup(inner, "xesam:title", "&s", &text))
                g_strlcpy(p->title, text, sizeof p->title);
            g_variant_unref(inner);
            g_variant_unref(v);
        }
        p->pid = (int)pid;
        if (p->title[0])
            j->n_players++;
        else
            memset(p, 0, sizeof *p);
    }
    g_variant_iter_free(it);
    g_variant_unref(names);
}

/* A test's machine: the players are the groups of <root>/mpris.ini (pid, title, status). */
static void fake_players(SlowJob *j)
{
    char file[300];
    j->n_players = 0;
    memset(j->player, 0, sizeof j->player);
    g_snprintf(file, sizeof file, "%s/mpris.ini", fake_root);
    GKeyFile *kf = g_key_file_new();
    if (g_key_file_load_from_file(kf, file, G_KEY_FILE_NONE, NULL)) {
        gsize n = 0;
        char **groups = g_key_file_get_groups(kf, &n);
        for (gsize g = 0; g < n && j->n_players < MAX_PLAYERS; g++) {
            Player *p = &j->player[j->n_players++];
            char *title = g_key_file_get_string(kf, groups[g], "title", NULL), *status = g_key_file_get_string(kf, groups[g], "status", NULL);
            p->pid = g_key_file_get_integer(kf, groups[g], "pid", NULL);
            g_strlcpy(p->title, title ? title : "", sizeof p->title);
            p->playing = status && !strcmp(status, "Playing");
            g_free(title);
            g_free(status);
        }
        g_strfreev(groups);
    }
    g_key_file_free(kf);
}

static void run(SlowJob *j)
{
    for (int i = 0; i < j->n_mounts; i++)
        measure(&j->space[i]);
    if (j->n_shares)
        ask_shares(j);
    for (int i = 0; i < j->n_temps; i++)
        j->temp[i] = number_in(j->temp_path[i]);
    /* a test's made-up machine has no services: its radio's devices and its disks' health come from files */
    GDBusConnection *bus = (j->smart || j->bluez) && !fake_root[0] ? system_bus() : NULL;
    if (j->smart && fake_root[0])
        fake_smart(j);
    else if (bus && j->smart)
        ask_smart(bus, j);
    else if (j->smart)
        memset(j->smart_of, 0, sizeof j->smart_of);
    if (j->bluez && fake_root[0])
        fake_bluez(j);
    else if (bus && j->bluez)
        ask_bluez(bus, j);
    else if (j->bluez)
        memset(j->bt_of, 0, sizeof j->bt_of);
    if (j->players && fake_root[0])
        fake_players(j);
    else if (j->players)
        ask_players(session_bus(), j);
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
        /* On the main loop, where the model lives. Never g_main_context_invoke: while the main loop is not running yet
         * (the panel is still starting the item) it would call `tell` right here, on this thread, and two threads
         * would read the devices at once. */
        g_idle_add(tell, NULL);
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
