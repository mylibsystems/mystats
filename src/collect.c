/* MyStats: reads the computer. Everything comes from /proc and /sys with plain read() calls:
 * no process is started, no file is kept open. Devices are found again on every pass, so a disk
 * or a network that appears or goes is in the model one tick later. What can keep its asker
 * waiting (a disk, another program) is not read here: it is posted to the slow lane (slow.c)
 * and merged when the answer is in. */
#define _GNU_SOURCE
#include "collect.h"
#include "sound.h"
#include <arpa/inet.h>
#include <dirent.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <linux/videodev2.h>
#include <linux/wireless.h>
#include <linux/inet_diag.h>
#include <linux/netlink.h>
#include <linux/rtnetlink.h>
#include <linux/sock_diag.h>
#include <linux/tcp.h>
#include <stddef.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#define SECTOR 512
#define USEC 1000000
#define SENSOR_MAX_MILLI 125000 /* a thermal zone with nothing behind it reads 127 °C */

static char root[256];
static char buf[65536];
static double fixed_dt;

static SlowJob ask;                 /* what the next job of the slow lane is to answer */
static int n_listed;                /* the mounted file systems now, listed in ask.space */
static gboolean want_space;         /* ask how full they are */
static SlowSpace space[SLOW_PATHS]; /* the last answer to that */
static int n_space;
static int n_shares_listed;         /* the disks mounted over the network now, listed in ask.share */
static gboolean want_shares;
static SlowSpace share_space[MAX_SHARES];
static int n_share_space;

void collect_set_root(const char *r)
{
    slow_set_root(r);
    g_strlcpy(root, r ? r : "", sizeof root);
}

void collect_set_dt(double seconds)
{
    fixed_dt = seconds;
}

/* A path under the root, in one of a few rotating buffers. */
static const char *P(const char *fmt, ...)
{
    static char paths[6][512];
    static int at;
    char *p = paths[at = (at + 1) % 6];
    int n = g_snprintf(p, 512, "%s", root);
    va_list ap;
    va_start(ap, fmt);
    g_vsnprintf(p + n, 512 - n, fmt, ap);
    va_end(ap);
    return p;
}

/* The file into `buf`, without its trailing newline; its length, or -1. */
static int slurp(const char *path)
{
    buf[0] = '\0';
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    size_t len = 0;
    ssize_t r = 0;
    while (len < sizeof buf - 1 && (r = read(fd, buf + len, sizeof buf - 1 - len)) > 0)
        len += (size_t)r;
    close(fd);
    if (r < 0 && len == 0)
        return -1;
    buf[len] = '\0';
    while (len && (buf[len - 1] == '\n' || buf[len - 1] == ' '))
        buf[--len] = '\0';
    return (int)len;
}

static gboolean rd_u64(const char *path, guint64 *v)
{
    char *end;
    if (slurp(path) <= 0)
        return FALSE;
    guint64 x = g_ascii_strtoull(buf, &end, 10);
    if (end == buf)
        return FALSE;
    *v = x;
    return TRUE;
}

static double rd_num(const char *path, double fallback)
{
    char *end;
    if (slurp(path) <= 0)
        return fallback;
    double x = g_ascii_strtod(buf, &end);
    return end == buf ? fallback : x;
}

static gboolean rd_str(const char *path, char *out, gsize n)
{
    if (slurp(path) < 0)
        return FALSE;
    g_strlcpy(out, buf, n);
    g_strstrip(out);
    return TRUE;
}

static gboolean exists(const char *path)
{
    return access(path, F_OK) == 0;
}

/* The last part of what a link points to ("../../sda3" -> "sda3"); the whole target in `full`. */
static gboolean link_name(const char *path, char *name, gsize n, char *full, gsize full_n)
{
    char target[512];
    ssize_t len = readlink(path, target, sizeof target - 1);
    if (len <= 0)
        return FALSE;
    target[len] = '\0';
    const char *slash = strrchr(target, '/');
    if (name)
        g_strlcpy(name, slash ? slash + 1 : target, n);
    if (full)
        g_strlcpy(full, target, full_n);
    return TRUE;
}

/* One fact from the device database udev keeps in /run/udev/data/<name>: a small file, nobody is asked. */
static gboolean udev_fact(const char *name, const char *key, char *out, gsize n)
{
    gsize len = strlen(key);
    out[0] = '\0';
    if (slurp(P("/run/udev/data/%s", name)) <= 0)
        return FALSE;
    for (char *l = buf; l; l = strchr(l, '\n'), l = l ? l + 1 : NULL)
        if (l[0] == 'E' && l[1] == ':' && !strncmp(l + 2, key, len) && l[2 + len] == '=') {
            gsize i = 0;
            for (const char *p = l + 3 + len; *p && *p != '\n' && i + 1 < n; p++)
                out[i++] = *p;
            out[i] = '\0';
            g_strstrip(out);
            return out[0] != '\0';
        }
    return FALSE;
}

/* What a device is, in the words of the hardware list: "Intel Centrino Advanced-N 6235 (AGN)". The maker is cut
 * to its first word, and the words that only name the slot or the kind of part are left out. */
static void udev_model(const char *name, char *out, gsize n)
{
    char maker[64], model[96];
    out[0] = '\0';
    if (!udev_fact(name, "ID_MODEL_FROM_DATABASE", model, sizeof model)) {
        if (!udev_fact(name, "ID_MODEL", model, sizeof model) || strspn(model, "0123456789abcdefABCDEF") == strlen(model))
            return; /* nothing, or only the number of the part */
        g_strdelimit(model, "_", ' ');
    }
    udev_fact(name, "ID_VENDOR_FROM_DATABASE", maker, sizeof maker);
    maker[strcspn(maker, " ,")] = '\0';
    char *cut = strstr(model, " PCI Express");
    if (cut)
        memmove(cut, cut + 12, strlen(cut + 12) + 1);
    /* the card says what kind of part it is: these last words only repeat it */
    static const char *const tail[] = {" Controller", " Adapter", " Wireless Transceiver", " Network Connection", " Ethernet"};
    for (gsize t = 0; t < G_N_ELEMENTS(tail); t++)
        if (g_str_has_suffix(model, tail[t]) && strlen(model) > strlen(tail[t]))
            model[strlen(model) - strlen(tail[t])] = '\0';
    if (maker[0] && g_ascii_strncasecmp(model, maker, strlen(maker)))
        g_snprintf(out, n, "%s %s", maker, model);
    else
        g_strlcpy(out, model, n);
}

/* Takes out the entries that were not seen on this pass; TRUE when any went. */
static gboolean drop_unseen(void *array, int *n, size_t size, size_t seen_at)
{
    char *a = array;
    int kept = 0;
    for (int i = 0; i < *n; i++)
        if (*(gboolean *)(a + (size_t)i * size + seen_at)) {
            if (kept != i)
                memcpy(a + (size_t)kept * size, a + (size_t)i * size, size);
            kept++;
        }
    gboolean dropped = kept != *n;
    *n = kept;
    return dropped;
}
#define DROP_UNSEEN(array, n) drop_unseen(array, &(n), sizeof *(array), G_STRUCT_OFFSET(__typeof__(*(array)), seen))

static gboolean due(gint64 *last, int seconds, gint64 now)
{
    if (*last && now - *last < (gint64)seconds * USEC - USEC / 4)
        return FALSE;
    *last = now;
    return TRUE;
}

/* ------------------------------------------------------------------ CPU */

static void collect_cpu(Model *m, gboolean rates, gboolean detail)
{
    Cpu *c = &m->cpu;
    if (rates && slurp(P("/proc/stat")) > 0) {
        char *line = buf;
        int cores = 0;
        while (line && !strncmp(line, "cpu", 3)) {
            char *next = strchr(line, '\n');
            unsigned long long u, n, s, i, w = 0, q = 0, sq = 0, st = 0;
            const char *p = line + 3;
            int index = *p == ' ' ? -1 : atoi(p);
            while (*p && *p != ' ')
                p++;
            if (index < MAX_CORES && sscanf(p, "%llu %llu %llu %llu %llu %llu %llu %llu", &u, &n, &s, &i, &w, &q, &sq, &st) >= 4) {
                guint64 idle = i + w, tot = u + n + s + i + w + q + sq + st;
                int k = index + 1; /* 0 is the sum of all */
                guint64 dt = tot - c->p_tot[k], di = idle - c->p_idle[k];
                double pct = c->p_tot[k] && dt ? 100.0 * (double)(dt - MIN(di, dt)) / (double)dt : 0;
                if (k == 0) {
                    c->total = pct;
                    if (c->p_tot[0] && dt) {
                        c->user = 100.0 * (double)(u + n - c->p_user) / (double)dt;
                        c->sys = 100.0 * (double)(s + q + sq - c->p_sys) / (double)dt;
                        c->iowait = 100.0 * (double)(w - c->p_iow) / (double)dt;
                    }
                    c->p_user = u + n;
                    c->p_sys = s + q + sq;
                    c->p_iow = w;
                } else {
                    c->core[index] = pct;
                    cores = MAX(cores, index + 1);
                }
                c->p_tot[k] = tot;
                c->p_idle[k] = idle;
            }
            line = next ? next + 1 : NULL;
        }
        c->cores = cores;
        hist_push(&c->h_total, c->total);
        hist_push(&c->h_sys, c->sys);
        if (slurp(P("/proc/loadavg")) > 0)
            sscanf(buf, "%lf %lf %lf", &c->load[0], &c->load[1], &c->load[2]);
    }
    if (!c->model[0]) {
        g_strlcpy(c->model, "CPU", sizeof c->model);
        if (slurp(P("/proc/cpuinfo")) > 0) {
            char *p = strstr(buf, "model name");
            if (p && (p = strchr(p, ':'))) {
                char *end = strchr(p, '\n');
                if (end)
                    *end = '\0';
                /* "Intel(R) Core(TM) i7-3840QM CPU @ 2.80GHz" -> "Intel Core i7-3840QM" */
                GString *name = g_string_new(p + 1);
                const char *noise[] = {"(R)", "(TM)", "(tm)", " CPU", " Processor"};
                for (guint i = 0; i < G_N_ELEMENTS(noise); i++)
                    g_string_replace(name, noise[i], "", 0);
                char *at = strstr(name->str, " @");
                if (at)
                    g_string_truncate(name, (gsize)(at - name->str));
                g_strlcpy(c->model, g_strstrip(name->str), sizeof c->model);
                g_string_free(name, TRUE);
            }
        }
        c->mhz_max = rd_num(P("/sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_max_freq"), 0) / 1000;
    }
    if (detail) {
        double sum = 0;
        int n = 0;
        for (int i = 0; i < c->cores; i++) {
            double khz = rd_num(P("/sys/devices/system/cpu/cpu%d/cpufreq/scaling_cur_freq", i), 0);
            if (khz > 0) {
                sum += khz / 1000;
                n++;
            }
        }
        c->mhz = n ? sum / n : 0;
        c->uptime = rd_num(P("/proc/uptime"), 0);
    }
}

/* ------------------------------------------------------------------ memory */

static guint64 meminfo(const char *key)
{
    gsize n = strlen(key);
    const char *p = buf;
    while (p) {
        if (!strncmp(p, key, n) && p[n] == ':')
            return g_ascii_strtoull(p + n + 1, NULL, 10) * 1024;
        p = strchr(p, '\n');
        if (p)
            p++;
    }
    return 0;
}

static void collect_mem(Model *m)
{
    Mem *e = &m->mem;
    if (slurp(P("/proc/meminfo")) <= 0)
        return;
    guint64 avail = meminfo("MemAvailable"), buffers = meminfo("Buffers"), cached = meminfo("Cached"),
            reclaim = meminfo("SReclaimable"), shmem = meminfo("Shmem"), swap_free = meminfo("SwapFree");
    e->total = meminfo("MemTotal");
    e->free = meminfo("MemFree");
    e->swap_total = meminfo("SwapTotal");
    e->swap_used = e->swap_total - MIN(swap_free, e->swap_total);
    guint64 file = buffers + cached + reclaim;
    if (!avail)
        avail = e->free + file;
    e->used = e->total - MIN(avail, e->total);
    e->cache = file - MIN(shmem, file);
    e->app = e->total - MIN(e->total, e->free + e->cache);
    e->pct = e->total ? 100.0 * (double)e->used / (double)e->total : 0;
    hist_push(&e->h_used, e->pct);
    e->zram_orig = e->zram_used = 0;
    if (slurp(P("/sys/block/zram0/mm_stat")) > 0) {
        unsigned long long orig = 0, compr = 0, used = 0;
        if (sscanf(buf, "%llu %llu %llu", &orig, &compr, &used) == 3) {
            e->zram_orig = orig;
            e->zram_used = used;
        }
    }
}

/* ------------------------------------------------------------------ sensors */

static void sensor_add(Model *m, const char *chip, const char *dir, const char *file, char unit, const char *name,
                       const char *dev, const char *pm)
{
    if (m->n_sens >= MAX_SENSORS)
        return;
    Sensor *s = &m->sens[m->n_sens++];
    memset(s, 0, sizeof *s);
    g_snprintf(s->path, sizeof s->path, "%s/%s", dir, file);
    g_strlcpy(s->chip, chip, sizeof s->chip);
    g_strlcpy(s->name, name, sizeof s->name);
    g_strlcpy(s->dev, dev, sizeof s->dev);
    g_strlcpy(s->pm, pm, sizeof s->pm);
    s->unit = unit;
    s->slow = !strcmp(chip, "drivetemp");
    s->value = -1;
}

/* Finds every temperature and fan the kernel offers. The old values are kept by path. */
static void scan_sensors(Model *m)
{
    Sensor *old = g_memdup2(m->sens, sizeof(Sensor) * (gsize)m->n_sens);
    int n_old = m->n_sens, zone = 0;
    m->n_sens = 0;
    for (int h = 0; h < 64; h++) {
        char dir[128], chip[24], dev[32] = "", pm[160] = "", label[40], name[56], file[32];
        g_snprintf(dir, sizeof dir, "/sys/class/hwmon/hwmon%d", h);
        if (!rd_str(P("%s/name", dir), chip, sizeof chip))
            continue;
        /* a chip that belongs to a disk or a graphics card: which one */
        const char *owners[] = {"block", "drm"};
        for (int o = 0; o < 2 && !dev[0]; o++) {
            DIR *d = opendir(P("%s/device/%s", dir, owners[o]));
            struct dirent *e;
            while (d && (e = readdir(d)))
                if (e->d_name[0] != '.' && !strchr(e->d_name, '-') && (o == 0 || !strncmp(e->d_name, "card", 4)))
                    g_strlcpy(dev, e->d_name, sizeof dev);
            if (d)
                closedir(d);
        }
        if (!dev[0] && !strcmp(chip, "nvme") && link_name(P("%s/device", dir), label, sizeof label, NULL, 0))
            g_snprintf(dev, sizeof dev, "%sn1", label);
        if (exists(P("%s/device/power/runtime_status", dir)))
            g_snprintf(pm, sizeof pm, "%s/device/power/runtime_status", dir);
        for (int i = 1; i <= 16; i++) {
            g_snprintf(file, sizeof file, "temp%d_input", i);
            if (!exists(P("%s/%s", dir, file)))
                continue;
            if (!rd_str(P("%s/temp%d_label", dir, i), label, sizeof label))
                label[0] = '\0';
            if (!strcmp(chip, "coretemp") && !strncmp(label, "Package", 7))
                g_strlcpy(name, "CPU", sizeof name);
            else if (!strcmp(chip, "coretemp"))
                g_snprintf(name, sizeof name, "CPU %s", label);
            else if (!strcmp(chip, "k10temp") || !strcmp(chip, "zenpower") || !strcmp(chip, "cpu_thermal"))
                g_snprintf(name, sizeof name, i == 1 ? "CPU" : "CPU %s", label);
            else if (!strcmp(chip, "acpitz"))
                g_snprintf(name, sizeof name, "Thermal zone %d", ++zone);
            else if (!strcmp(chip, "drivetemp") || !strcmp(chip, "nvme"))
                g_snprintf(name, sizeof name, i == 1 ? "Disk %s" : "Disk %s %d", dev[0] ? dev : chip, i);
            else if (!strncmp(dev, "card", 4))
                g_snprintf(name, sizeof name, i == 1 ? "Graphics %s" : "Graphics %s %d", chip, i);
            else if (!strncmp(chip, "iwlwifi", 7) || !strncmp(chip, "ath", 3) || !strncmp(chip, "mt7", 3))
                g_strlcpy(name, "Wi-Fi", sizeof name);
            else if (!strncmp(chip, "pch_", 4))
                g_strlcpy(name, "Chipset", sizeof name);
            else if (label[0])
                g_snprintf(name, sizeof name, "%s %s", chip, label);
            else
                g_snprintf(name, sizeof name, "%s %d", chip, i);
            sensor_add(m, chip, dir, file, 'C', name, dev, pm);
        }
        for (int i = 1; i <= 8; i++) {
            g_snprintf(file, sizeof file, "fan%d_input", i);
            if (!exists(P("%s/%s", dir, file)))
                continue;
            if (rd_str(P("%s/fan%d_label", dir, i), label, sizeof label) && label[0])
                g_snprintf(name, sizeof name, "%s", label);
            else
                g_snprintf(name, sizeof name, "Fan %d (%s)", i, chip);
            sensor_add(m, chip, dir, file, 'R', name, dev, pm);
        }
    }
    for (int i = 0; i < m->n_sens; i++)
        for (int j = 0; j < n_old; j++)
            if (!strcmp(m->sens[i].path, old[j].path))
                m->sens[i].value = old[j].value;
    g_free(old);
}

static double temp_of(const Model *m, const char *dev)
{
    for (int i = 0; i < m->n_sens; i++)
        if (m->sens[i].unit == 'C' && !strcmp(m->sens[i].dev, dev) && m->sens[i].value > 0)
            return m->sens[i].value;
    return -1;
}

static void sensor_set(Sensor *s, double raw)
{
    if (s->unit == 'C')
        s->value = raw > 0 && raw < SENSOR_MAX_MILLI ? raw / 1000 : -1;
    else
        s->value = raw;
}

static void sensors_summary(Model *m, const Config *c);

static void collect_sensors(Model *m, const Config *c, gint64 now, gboolean rates)
{
    if (due(&m->t_scan, c->sensors_rescan_s, now))
        scan_sensors(m);
    gboolean slow = due(&m->t_dtemp, c->disk_temp_every_s, now);
    if (slow)
        ask.n_temps = 0;
    if (due(&m->t_sens, c->sensors_every_s, now) || slow) {
        for (int i = 0; i < m->n_sens; i++) {
            Sensor *s = &m->sens[i];
            if (s->slow && !slow)
                continue;
            /* never wake a device that sleeps (a switched-off graphics card) to ask how warm it is */
            if (s->pm[0] && slurp(P("%s", s->pm)) > 0 && !strcmp(buf, "suspended")) {
                s->value = -1;
                continue;
            }
            if (s->slow) { /* a drive answers through its own electronics: asked in the slow lane */
                if (ask.n_temps < SLOW_TEMPS)
                    g_strlcpy(ask.temp_path[ask.n_temps++], P("%s", s->path), sizeof ask.temp_path[0]);
                continue;
            }
            sensor_set(s, rd_num(P("%s", s->path), -1));
        }
    }
    sensors_summary(m, c);
    if (rates)
        hist_push(&m->h_temp, MAX(m->main_temp, 0));
}

/* The CPU's own temperature, then the one the panel shows. */
static void sensors_summary(Model *m, const Config *c)
{
    double cpu = -1, hottest = -1, sum = 0, named = -1;
    int n = 0;
    for (int i = 0; i < m->n_sens; i++) {
        const Sensor *s = &m->sens[i];
        if (s->unit != 'C' || s->value <= 0)
            continue;
        if (cpu < 0 && !strcmp(s->name, "CPU"))
            cpu = s->value;
        hottest = MAX(hottest, s->value);
        sum += s->value;
        n++;
        if (named < 0 && !g_ascii_strcasecmp(s->name, c->sensor))
            named = s->value;
    }
    if (cpu < 0) {
        for (int z = 0; z < 16 && cpu < 0; z++) {
            char type[32];
            if (rd_str(P("/sys/class/thermal/thermal_zone%d/type", z), type, sizeof type) &&
                (!strcmp(type, "x86_pkg_temp") || strstr(type, "cpu") || strstr(type, "CPU")))
                cpu = rd_num(P("/sys/class/thermal/thermal_zone%d/temp", z), -1000) / 1000;
        }
    }
    m->cpu.temp = cpu > 0 ? cpu : n ? hottest : -1;
    if (!strcmp(c->sensor, "hottest"))
        m->main_temp = hottest;
    else if (!strcmp(c->sensor, "average"))
        m->main_temp = n ? sum / n : -1;
    else if (named > 0)
        m->main_temp = named;
    else
        m->main_temp = m->cpu.temp;
}

/* ------------------------------------------------------------------ graphics */

/* The name of a part in the list of its bus (pci.ids, usb.ids), by the four hex digits of its maker and its own. */
static void ids_name(const char *list, const char *vendor, const char *device, char *out, gsize n, char *maker, gsize maker_n)
{
    char *data = NULL;
    out[0] = '\0';
    if (maker)
        maker[0] = '\0';
    if (!g_file_get_contents(P("/usr/share/misc/%s", list), &data, NULL, NULL) &&
        !g_file_get_contents(P("/usr/share/hwdata/%s", list), &data, NULL, NULL))
        return;
    gboolean in = FALSE;
    for (char *p = data; p && *p;) {
        char *next = strchr(p, '\n');
        if (!in) {
            in = !g_ascii_strncasecmp(p, vendor, 4) && p[4] == ' ';
            if (in && maker)
                g_strlcpy(maker, p + 6, MIN(maker_n, strcspn(p + 6, " ,\n") + 1));
        } else if (p[0] == '\t' && p[1] != '\t') {
            if (!g_ascii_strncasecmp(p + 1, device, 4)) {
                if (next)
                    *next = '\0';
                g_strlcpy(out, g_strstrip(p + 5), n);
                break;
            }
        } else if (p[0] != '\t' && p[0] != '#' && p[0] != '\n') {
            break;
        }
        p = next ? next + 1 : NULL;
    }
    g_free(data);
}

static void pci_name(const char *vendor, const char *device, char *out, gsize n)
{
    char name[128];
    out[0] = '\0';
    if (strlen(vendor) < 6 || strlen(device) < 6)
        return;
    ids_name("pci.ids", vendor + 2, device + 2, name, sizeof name, NULL, 0);
    /* "Thames [Radeon HD 7550M/7570M/7650M]" -> "Radeon HD 7550M/7570M/7650M" */
    char *part = name, *open = strrchr(name, '['), *close = strrchr(name, ']');
    if (open && close && close > open) {
        *close = '\0';
        part = open + 1;
    }
    g_strlcpy(out, g_strstrip(part), n);
}

static void collect_gpu(Model *m, const Config *c, gint64 now, double dt, gboolean rates)
{
    if (due(&m->t_gpu, c->sensors_rescan_s, now)) {
        for (int i = 0; i < m->n_gpu; i++)
            m->gpu[i].seen = FALSE;
        for (int card = 0; card < 8; card++) {
            char id[16], vendor[16] = "", device[16] = "";
            g_snprintf(id, sizeof id, "card%d", card);
            if (!rd_str(P("/sys/class/drm/%s/device/vendor", id), vendor, sizeof vendor))
                continue;
            int at = model_find(m, K_GPU, id);
            if (at >= 0) {
                m->gpu[at].seen = TRUE;
                continue;
            }
            if (m->n_gpu >= MAX_GPUS)
                break;
            Gpu *g = &m->gpu[m->n_gpu++];
            memset(g, 0, sizeof *g);
            g->seen = TRUE;
            g->busy = g->temp = g->mhz = g->mhz_max = -1;
            g_strlcpy(g->id, id, sizeof g->id);
            rd_str(P("/sys/class/drm/%s/device/device", id), device, sizeof device);
            link_name(P("/sys/class/drm/%s/device/driver", id), g->driver, sizeof g->driver, NULL, 0);
            g_strlcpy(g->vendor, !g_ascii_strcasecmp(vendor, "0x8086") ? "Intel" : !g_ascii_strcasecmp(vendor, "0x1002") ? "AMD"
                                 : !g_ascii_strcasecmp(vendor, "0x10de") ? "NVIDIA" : "GPU", sizeof g->vendor);
            pci_name(vendor, device, g->name, sizeof g->name);
            if (!g->name[0])
                g_snprintf(g->name, sizeof g->name, "%s graphics", g->vendor);
        }
        DROP_UNSEEN(m->gpu, m->n_gpu);
    }
    for (int i = 0; i < m->n_gpu; i++) {
        Gpu *g = &m->gpu[i];
        char status[16] = "";
        guint64 v;
        rd_str(P("/sys/class/drm/%s/device/power/runtime_status", g->id), status, sizeof status);
        g->asleep = !strcmp(status, "suspended");
        g->temp = temp_of(m, g->id);
        if (g->asleep) {
            g->busy = g->mhz = -1;
            g->primed = FALSE;
        } else if (rates) {
            /* amdgpu says how busy it is; i915 says how long it slept, the rest of the time it worked */
            double busy = rd_num(P("/sys/class/drm/%s/device/gpu_busy_percent", g->id), -1);
            if (busy < 0 && (rd_u64(P("/sys/class/drm/%s/gt/gt0/rc6_residency_ms", g->id), &v) ||
                             rd_u64(P("/sys/class/drm/%s/power/rc6_residency_ms", g->id), &v))) {
                if (g->primed && dt > 0 && v >= g->p_rc6)
                    busy = CLAMP(100.0 - (double)(v - g->p_rc6) / (dt * 10), 0, 100);
                g->p_rc6 = v;
                g->primed = TRUE;
            }
            g->busy = busy;
            g->mhz = rd_num(P("/sys/class/drm/%s/gt_act_freq_mhz", g->id), -1);
            if (g->mhz_max < 0)
                g->mhz_max = rd_num(P("/sys/class/drm/%s/gt_max_freq_mhz", g->id), -1);
            if (rd_u64(P("/sys/class/drm/%s/device/mem_info_vram_total", g->id), &v)) {
                g->vram_total = v;
                if (rd_u64(P("/sys/class/drm/%s/device/mem_info_vram_used", g->id), &v))
                    g->vram_used = v;
            }
        }
        if (rates)
            hist_push(&g->h_busy, MAX(g->busy, 0));
    }
}

/* ------------------------------------------------------------------ disks */

static int by_id(const void *a, const void *b)
{
    return strcmp((const char *)a, (const char *)b); /* the id is the first member of Disk and Net */
}

/* The disk a partition or mapping belongs to ("sda3", "nvme0n1p2", "dm-0"), or NULL. */
/* `owner`: the disk the kernel's own link names as holding the part ("" = none does), NULL = not known: look. */
static Disk *disk_of(Model *m, const char *part, const char *owner)
{
    char slave[64] = "";
    if (!strncmp(part, "dm-", 3)) {
        DIR *d = opendir(P("/sys/block/%s/slaves", part));
        struct dirent *e;
        while (d && (e = readdir(d)))
            if (e->d_name[0] != '.')
                g_strlcpy(slave, e->d_name, sizeof slave);
        if (d)
            closedir(d);
        if (!slave[0])
            return NULL;
        part = slave;
        owner = NULL;
    }
    for (int i = 0; i < m->n_disk; i++)
        if (!strcmp(part, m->disk[i].id) || (owner ? !strcmp(owner, m->disk[i].id) : exists(P("/sys/block/%s/%s", m->disk[i].id, part))))
            return &m->disk[i];
    return NULL;
}

/* "\040" in /proc/self/mountinfo is a space. */
static void unescape(char *s)
{
    char *o = s;
    for (; *s; s++) {
        if (s[0] == '\\' && g_ascii_isdigit(s[1]) && g_ascii_isdigit(s[2]) && g_ascii_isdigit(s[3])) {
            *o++ = (char)((s[1] - '0') * 64 + (s[2] - '0') * 8 + (s[3] - '0'));
            s += 3;
        } else {
            *o++ = *s;
        }
    }
    *o = '\0';
}

static const SlowSpace *space_of(const SlowSpace *list, int n, const char *path)
{
    for (int i = 0; i < n; i++)
        if (!strcmp(list[i].path, path))
            return &list[i];
    return NULL;
}

/* A file system that lives on another computer, and the short name of how it is reached. */
static const char *network_fs(const char *fs)
{
    static const char *const known[][2] = {{"nfs", "NFS"}, {"nfs4", "NFS"}, {"cifs", "SMB"}, {"smb3", "SMB"}, {"smbfs", "SMB"},
                                           {"fuse.sshfs", "SSH"}, {"davfs", "DAV"}, {"ceph", "CEPH"}, {"fuse.glusterfs", "GLUSTER"}};
    for (guint i = 0; i < G_N_ELEMENTS(known); i++)
        if (!strcmp(fs, known[i][0]))
            return known[i][1];
    return NULL;
}

/* One disk mounted over the network: "//server/share" or "[user@]server:/folder" mounted at `path`. */
static void share_add(Model *m, const char *proto, char *src, char *path, gboolean refresh)
{
    if (m->n_share >= MAX_SHARES)
        return;
    unescape(src);
    unescape(path);
    const char *full = P("%s", path), *host = src + strspn(src, "/"), *at = strchr(host, '@'), *slash = strrchr(path, '/');
    for (int i = 0; i < m->n_share; i++)
        if (!strcmp(m->share[i].path, path))
            return;
    Share *s = &m->share[m->n_share++];
    memset(s, 0, sizeof *s);
    if (at && at < host + strcspn(host, ":/"))
        host = at + 1;
    g_strlcpy(s->path, path, sizeof s->path);
    g_strlcpy(s->name, slash && slash[1] ? slash + 1 : path, sizeof s->name);
    g_strlcpy(s->server, host, MIN(sizeof s->server, strcspn(host, ":/") + 1));
    g_strlcpy(s->proto, proto, sizeof s->proto);
    g_strlcpy(ask.share[n_shares_listed++].path, full, sizeof ask.share[0].path);
    const SlowSpace *known = space_of(share_space, n_share_space, full);
    want_shares |= refresh && (!known || !known->ok); /* just mounted, or silent the last time: ask again now */
    s->known = known != NULL;
    s->ok = known && known->ok;
    s->total = s->ok ? known->total : 0;
    s->used = s->ok ? known->used : 0;
}

/* Which file systems of each disk are mounted, how full they are, and the disks' labels; and the
 * disks mounted over the network. How full comes from the slow lane: `refresh` asks it again,
 * and so does a mount it has not told of. */
static void collect_mounts(Model *m, const Config *c, gboolean refresh)
{
    gboolean missing = FALSE;
    n_listed = 0;
    m->n_share = n_shares_listed = 0;
    for (int i = 0; i < m->n_disk; i++) {
        m->disk[i].n_mounts = 0;
        m->disk[i].label[0] = '\0';
    }
    char *text = NULL;
    if (g_file_get_contents(P("/proc/self/mountinfo"), &text, NULL, NULL)) {
        for (char *line = text, *end; line && *line; line = end ? end + 1 : NULL) {
            if ((end = strchr(line, '\n')))
                *end = '\0';
            char *sep = strstr(line, " - ");
            char devno[32], mroot[256], path[256], fs[32], src[256], part[64] = "", target[256] = "";
            const char *owner = NULL;
            if (!sep || sscanf(line, "%*d %*d %31s %255s %255s", devno, mroot, path) != 3 ||
                sscanf(sep + 3, "%31s %255s", fs, src) != 2)
                continue;
            if (network_fs(fs)) {
                if (c->net_shares)
                    share_add(m, network_fs(fs), src, path, refresh);
                continue;
            }
            if (strcmp(mroot, "/"))
                continue;
            if (strncmp(devno, "0:", 2) && link_name(P("/sys/dev/block/%s", devno), part, sizeof part, target, sizeof target)) {
                /* ".../block/sda/sda3": the folder above a partition is its disk; above a whole disk it is "block" */
                char *last = strrchr(target, '/');
                *last = '\0';
                owner = strrchr(target, '/');
                owner = owner && strcmp(owner + 1, "block") ? owner + 1 : "";
            }
            if (!part[0] && !strncmp(src, "/dev/", 5))
                g_strlcpy(part, strrchr(src, '/') + 1, sizeof part);
            Disk *d = part[0] ? disk_of(m, part, owner) : NULL;
            if (!d || d->n_mounts >= MAX_MOUNTS)
                continue;
            gboolean twice = FALSE;
            for (int k = 0; k < d->n_mounts; k++)
                twice |= !strcmp(d->mounts[k].src, part);
            if (twice)
                continue;
            unescape(path);
            const char *full = P("%s", path);
            const SlowSpace *known = space_of(space, n_space, full);
            if (n_listed < SLOW_PATHS)
                g_strlcpy(ask.space[n_listed++].path, full, sizeof ask.space[0].path);
            missing |= !known;
            if (!known || !known->ok)
                continue;
            Mount *mt = &d->mounts[d->n_mounts++];
            g_strlcpy(mt->path, path, sizeof mt->path);
            g_strlcpy(mt->fs, fs, sizeof mt->fs);
            g_strlcpy(mt->src, part, sizeof mt->src);
            mt->total = known->total;
            mt->used = known->used;
        }
        g_free(text);
    }
    want_space |= refresh || missing;
    DIR *labels = opendir(P("/dev/disk/by-label"));
    struct dirent *e;
    while (labels && (e = readdir(labels))) {
        char part[64];
        if (e->d_name[0] == '.' || !link_name(P("/dev/disk/by-label/%s", e->d_name), part, sizeof part, NULL, 0))
            continue;
        Disk *d = disk_of(m, part, NULL);
        gboolean mounted = FALSE;
        for (int k = 0; d && k < d->n_mounts; k++)
            mounted |= !strcmp(d->mounts[k].src, part);
        if (mounted && !d->label[0]) {
            GString *name = g_string_new(e->d_name);
            g_string_replace(name, "\\x20", " ", 0);
            g_strlcpy(d->label, name->str, sizeof d->label);
            g_string_free(name, TRUE);
        }
    }
    if (labels)
        closedir(labels);
    for (int i = 0; i < m->n_disk; i++) {
        Disk *d = &m->disk[i];
        d->fs_total = d->fs_used = 0;
        for (int k = 0; k < d->n_mounts; k++) {
            d->fs_total += d->mounts[k].total;
            d->fs_used += d->mounts[k].used;
        }
        d->pct = d->fs_total ? 100.0 * (double)d->fs_used / (double)d->fs_total : -1;
        /* the few letters the panel names it by */
        if (d->removable || !strcmp(d->bus, "USB"))
            g_strlcpy(d->tag, d->label[0] ? d->label : d->bus[0] ? d->bus : "DISK", sizeof d->tag);
        else
            g_strlcpy(d->tag, !strcmp(d->bus, "NVMe") ? "NVMe" : !strcmp(d->bus, "SD") ? "SD" : d->rotational ? "HDD" : "SSD",
                      sizeof d->tag);
    }
}

static void disk_temps(Model *m)
{
    for (int i = 0; i < m->n_disk; i++) {
        Disk *d = &m->disk[i];
        d->temp = temp_of(m, d->id);
        if (d->temp < 0 && d->smart.state > SMART_NONE && d->smart.temp > 0) /* a USB disk has no sensor file of its own */
            d->temp = d->smart.temp;
    }
}

static void collect_disks(Model *m, const Config *c, gint64 now, double dt, gboolean rates, gboolean detail)
{
    gboolean changed = FALSE;
    if (rates) {
        for (int i = 0; i < m->n_disk; i++)
            m->disk[i].seen = FALSE;
        DIR *dir = opendir(P("/sys/block"));
        struct dirent *e;
        while (dir && (e = readdir(dir))) {
            const char *id = e->d_name;
            guint64 sectors = 0;
            if (id[0] == '.' || config_listed(c->disk_ignore, id) || !rd_u64(P("/sys/block/%s/size", id), &sectors) || !sectors)
                continue;
            int at = model_find(m, K_DISK, id);
            Disk *d;
            if (at < 0) {
                if (m->n_disk >= MAX_DISKS)
                    continue;
                char target[512] = "";
                d = &m->disk[m->n_disk++];
                memset(d, 0, sizeof *d);
                changed = TRUE;
                g_strlcpy(d->id, id, sizeof d->id);
                d->temp = d->pct = -1;
                /* the drive itself as udev read it, not the USB box it sits in; the kernel's word when udev has none */
                char devno[24] = "", name[32];
                rd_str(P("/sys/block/%s/dev", id), devno, sizeof devno);
                g_snprintf(name, sizeof name, "b%s", devno);
                if (devno[0] && udev_fact(name, "ID_MODEL", d->model, sizeof d->model))
                    g_strdelimit(d->model, "_", ' ');
                else
                    rd_str(P("/sys/block/%s/device/model", id), d->model, sizeof d->model);
                d->removable = rd_num(P("/sys/block/%s/removable", id), 0) > 0;
                d->rotational = rd_num(P("/sys/block/%s/queue/rotational", id), 0) > 0;
                char *real = realpath(P("/sys/block/%s", id), NULL);
                g_strlcpy(target, real ? real : "", sizeof target);
                free(real);
                g_strlcpy(d->bus, strstr(target, "/usb") ? "USB" : !strncmp(id, "nvme", 4) ? "NVMe" : !strncmp(id, "mmc", 3) ? "SD"
                                  : strstr(target, "/ata") ? "SATA" : "", sizeof d->bus);
            } else {
                d = &m->disk[at];
            }
            d->seen = TRUE;
            d->size = sectors * SECTOR;
            unsigned long long rd = 0, wr = 0, ticks = 0;
            if (slurp(P("/sys/block/%s/stat", id)) > 0 &&
                sscanf(buf, "%*u %*u %llu %*u %*u %*u %llu %*u %*u %llu", &rd, &wr, &ticks) == 3) {
                /* a counter that stepped back (the disk came back under the same name) is no speed */
                gboolean forward = d->primed && dt > 0 && rd >= d->p_rd && wr >= d->p_wr && ticks >= d->p_ticks;
                d->read_bps = forward ? (double)(rd - d->p_rd) * SECTOR / dt : 0;
                d->write_bps = forward ? (double)(wr - d->p_wr) * SECTOR / dt : 0;
                d->util = forward ? CLAMP((double)(ticks - d->p_ticks) / (dt * 10), 0, 100) : 0;
                d->p_rd = rd;
                d->p_wr = wr;
                d->p_ticks = ticks;
                d->rd_total = rd * SECTOR;
                d->wr_total = wr * SECTOR;
                d->primed = TRUE;
            }
            hist_push(&d->h_read, d->read_bps);
            hist_push(&d->h_write, d->write_bps);
        }
        if (dir)
            closedir(dir);
        changed |= DROP_UNSEEN(m->disk, m->n_disk);
        if (changed)
            qsort(m->disk, (size_t)m->n_disk, sizeof(Disk), by_id);
    }
    if (changed || detail || due(&m->t_mounts, c->mounts_every_s, now)) {
        m->t_mounts = now;
        collect_mounts(m, c, TRUE);
    }
    /* health: once when a disk appears, so its card is whole the first time it opens, then while it is open */
    if (!c->disk_smart)
        for (int i = 0; i < m->n_disk; i++)
            memset(&m->disk[i].smart, 0, sizeof m->disk[i].smart);
    else if (changed || (detail && due(&m->t_smart, c->smart_every_s, now)))
        ask.smart = TRUE;
    disk_temps(m);
}

/* ------------------------------------------------------------------ networks */

static void wifi_details(Net *n)
{
    n->ssid[0] = '\0';
    n->signal_dbm = n->quality = 0;
    n->freq_ghz = n->bitrate_mbps = 0;
    if (slurp(P("/proc/net/wireless")) > 0) {
        char key[32];
        g_snprintf(key, sizeof key, "%s:", n->id);
        char *p = strstr(buf, key);
        double link = 0, level = 0;
        /* "0000   70.  -38.": the dot after a number belongs to the number, so none is asked for apart */
        if (p && sscanf(p + strlen(key), "%*s %lf %lf", &link, &level) >= 1) {
            n->quality = (int)CLAMP(link * 100 / 70, 0, 100);
            n->signal_dbm = (int)level;
        }
    }
    if (root[0])
        return;
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0)
        return;
    struct iwreq w;
    char essid[IW_ESSID_MAX_SIZE + 1] = "";
    memset(&w, 0, sizeof w);
    g_strlcpy(w.ifr_name, n->id, IFNAMSIZ);
    w.u.essid.pointer = essid;
    w.u.essid.length = IW_ESSID_MAX_SIZE;
    if (!ioctl(s, SIOCGIWESSID, &w)) {
        essid[MIN(w.u.essid.length, IW_ESSID_MAX_SIZE)] = '\0';
        char *valid = g_utf8_make_valid(essid, -1);
        g_strlcpy(n->ssid, valid, sizeof n->ssid);
        g_free(valid);
    }
    memset(&w.u, 0, sizeof w.u);
    if (!ioctl(s, SIOCGIWFREQ, &w)) {
        double f = w.u.freq.m;
        for (int e = w.u.freq.e; e > 0; e--)
            f *= 10;
        n->freq_ghz = f > 1e8 ? f / 1e9 : 0;
    }
    memset(&w.u, 0, sizeof w.u);
    if (!ioctl(s, SIOCGIWRATE, &w))
        n->bitrate_mbps = w.u.bitrate.value / 1e6;
    close(s);
}

static void net_addresses(Model *m)
{
    struct ifaddrs *all = NULL;
    for (int i = 0; i < m->n_net; i++)
        m->net[i].ip4[0] = m->net[i].ip6[0] = '\0';
    if (root[0] || getifaddrs(&all))
        return;
    for (struct ifaddrs *a = all; a; a = a->ifa_next) {
        int at = a->ifa_addr ? model_find(m, K_NET, a->ifa_name) : -1;
        if (at < 0)
            continue;
        Net *n = &m->net[at];
        if (a->ifa_addr->sa_family == AF_INET && !n->ip4[0]) {
            inet_ntop(AF_INET, &((struct sockaddr_in *)a->ifa_addr)->sin_addr, n->ip4, sizeof n->ip4);
        } else if (a->ifa_addr->sa_family == AF_INET6) {
            struct in6_addr *six = &((struct sockaddr_in6 *)a->ifa_addr)->sin6_addr;
            /* a routable address is worth more than the link's own fe80:: one */
            if (!n->ip6[0] || (!IN6_IS_ADDR_LINKLOCAL(six) && !strncmp(n->ip6, "fe80", 4)))
                inet_ntop(AF_INET6, six, n->ip6, sizeof n->ip6);
        }
    }
    freeifaddrs(all);
}

static void collect_nets(Model *m, const Config *c, double dt, gboolean rates, gboolean detail)
{
    if (rates) {
        gboolean changed = FALSE;
        for (int i = 0; i < m->n_net; i++)
            m->net[i].seen = FALSE;
        static char table[16384]; /* its own copy: getting to know a new network reads other files into `buf` */
        if (slurp(P("/proc/net/dev")) > 0) {
            g_strlcpy(table, buf, sizeof table);
            for (char *line = table, *next; line; line = next) {
                if ((next = strchr(line, '\n')))
                    *next++ = '\0';
                char *colon = strchr(line, ':');
                unsigned long long rx = 0, tx = 0;
                if (!colon || sscanf(colon + 1, "%llu %*u %*u %*u %*u %*u %*u %*u %llu", &rx, &tx) != 2)
                    continue;
                *colon = '\0';
                const char *id = g_strstrip(line);
                if (config_listed(c->net_ignore, id))
                    continue;
                int at = model_find(m, K_NET, id);
                Net *n;
                if (at < 0) {
                    if (m->n_net >= MAX_NETS)
                        continue;
                    char target[512] = "";
                    n = &m->net[m->n_net++];
                    memset(n, 0, sizeof *n);
                    changed = TRUE;
                    g_strlcpy(n->id, id, sizeof n->id);
                    char *real = realpath(P("/sys/class/net/%s/device", id), NULL);
                    g_strlcpy(target, real ? real : "", sizeof target);
                    free(real);
                    int type = (int)rd_num(P("/sys/class/net/%s/type", id), 0);
                    g_strlcpy(n->type, exists(P("/sys/class/net/%s/wireless", id)) || exists(P("/sys/class/net/%s/phy80211", id)) ? "wifi"
                                       : exists(P("/sys/class/net/%s/tun_flags", id)) || type == 65534 || !strncmp(id, "wg", 2) ? "vpn"
                                       : strstr(target, "/usb") ? "usb" : type == 1 ? "ethernet" : "other", sizeof n->type);
                    n->software = !target[0];
                    if (!n->software) {
                        char name[24];
                        g_snprintf(name, sizeof name, "n%d", (int)rd_num(P("/sys/class/net/%s/ifindex", id), 0));
                        udev_model(name, n->model, sizeof n->model);
                    }
                } else {
                    n = &m->net[at];
                }
                n->seen = TRUE;
                gboolean forward = n->primed && dt > 0 && rx >= n->p_rx && tx >= n->p_tx;
                n->rx_bps = forward ? (double)(rx - n->p_rx) / dt : 0;
                n->tx_bps = forward ? (double)(tx - n->p_tx) / dt : 0;
                n->p_rx = n->rx_total = rx;
                n->p_tx = n->tx_total = tx;
                n->primed = TRUE;
                n->up = rd_num(P("/sys/class/net/%s/carrier", id), 0) > 0;
                hist_push(&n->h_rx, n->rx_bps);
                hist_push(&n->h_tx, n->tx_bps);
            }
        }
        changed |= DROP_UNSEEN(m->net, m->n_net);
        if (changed)
            qsort(m->net, (size_t)m->n_net, sizeof(Net), by_id);
    }
    if (!detail)
        return;
    net_addresses(m);
    for (int i = 0; i < m->n_net; i++) {
        Net *n = &m->net[i];
        n->speed = (int)rd_num(P("/sys/class/net/%s/speed", n->id), 0);
        n->mtu = (int)rd_num(P("/sys/class/net/%s/mtu", n->id), 0);
        if (!rd_str(P("/sys/class/net/%s/duplex", n->id), n->duplex, sizeof n->duplex))
            n->duplex[0] = '\0';
        rd_str(P("/sys/class/net/%s/address", n->id), n->mac, sizeof n->mac);
        rd_str(P("/sys/class/net/%s/operstate", n->id), n->state, sizeof n->state);
        if (!strcmp(n->type, "wifi"))
            wifi_details(n);
    }
}

/* ------------------------------------------------------------------ batteries */

/* A value of the uevent text in `buf` ("POWER_SUPPLY_<key>=value"), or NULL. */
static const char *uevent(const char *key)
{
    static char out[64];
    char want[64];
    g_snprintf(want, sizeof want, "POWER_SUPPLY_%s=", key);
    const char *p = buf;
    while (p) {
        if (!strncmp(p, want, strlen(want))) {
            const char *v = p + strlen(want), *end = strchr(v, '\n');
            g_strlcpy(out, v, MIN(sizeof out, end ? (gsize)(end - v) + 1 : sizeof out));
            return out;
        }
        p = strchr(p, '\n');
        if (p)
            p++;
    }
    return NULL;
}

static double uevent_num(const char *key)
{
    const char *v = uevent(key);
    return v ? g_ascii_strtod(v, NULL) : -1;
}

static void collect_batteries(Model *m, gboolean rates)
{
    for (int i = 0; i < m->n_bat; i++)
        m->bat[i].seen = FALSE;
    m->n_periph = 0;
    m->has_ac = m->ac_online = FALSE;
    DIR *dir = opendir(P("/sys/class/power_supply"));
    struct dirent *e;
    while (dir && (e = readdir(dir))) {
        if (e->d_name[0] == '.' || slurp(P("/sys/class/power_supply/%s/uevent", e->d_name)) <= 0)
            continue;
        const char *v = uevent("TYPE");
        char type[16], scope[16];
        g_strlcpy(type, v ? v : "", sizeof type);
        v = uevent("SCOPE");
        g_strlcpy(scope, v ? v : "", sizeof scope);
        if (strcmp(type, "Battery")) {
            if (strcmp(scope, "Device") && (v = uevent("ONLINE"))) {
                m->has_ac = TRUE;
                m->ac_online |= atoi(v) > 0;
            }
            continue;
        }
        double pct = uevent_num("CAPACITY");
        if (!strcmp(scope, "Device")) { /* a mouse, a keyboard, a phone */
            if (pct >= 0 && m->n_periph < MAX_PERIPH) {
                Periph *p = &m->periph[m->n_periph++];
                char maker[32];
                v = uevent("MANUFACTURER");
                g_strlcpy(maker, v ? v : "", sizeof maker);
                v = uevent("MODEL_NAME");
                g_snprintf(p->name, sizeof p->name, "%s%s%s", maker, maker[0] && v ? " " : "", v ? v : maker[0] ? "" : e->d_name);
                v = uevent("STATUS");
                g_strlcpy(p->status, v ? v : "", sizeof p->status);
                p->pct = pct;
            }
            continue;
        }
        if (uevent_num("PRESENT") == 0)
            continue;
        int at = model_find(m, K_BAT, e->d_name);
        if (at < 0) {
            if (m->n_bat >= MAX_BATS)
                continue;
            at = m->n_bat++;
            memset(&m->bat[at], 0, sizeof(Bat));
            g_strlcpy(m->bat[at].id, e->d_name, sizeof m->bat[at].id);
        }
        Bat *b = &m->bat[at];
        b->seen = TRUE;
        v = uevent("STATUS");
        g_strlcpy(b->status, v ? v : "Unknown", sizeof b->status);
        char maker[24];
        v = uevent("MANUFACTURER");
        g_strlcpy(maker, v ? v : "", sizeof maker);
        v = uevent("MODEL_NAME");
        g_snprintf(b->model, sizeof b->model, "%s%s%s", maker, maker[0] && v ? " " : "", v ? v : "");
        double volt = uevent_num("VOLTAGE_NOW") / 1e6, nominal = uevent_num("VOLTAGE_MIN_DESIGN") / 1e6;
        if (nominal <= 0)
            nominal = volt;
        /* some batteries count energy (µWh), some charge (µAh) */
        double now = uevent_num("ENERGY_NOW") / 1e6, full = uevent_num("ENERGY_FULL") / 1e6,
               design = uevent_num("ENERGY_FULL_DESIGN") / 1e6, watts = uevent_num("POWER_NOW") / 1e6;
        if (now < 0 && uevent_num("CHARGE_NOW") >= 0) {
            now = uevent_num("CHARGE_NOW") / 1e6 * nominal;
            full = uevent_num("CHARGE_FULL") / 1e6 * nominal;
            design = uevent_num("CHARGE_FULL_DESIGN") / 1e6 * nominal;
        }
        if (watts < 0 && uevent_num("CURRENT_NOW") >= 0)
            watts = uevent_num("CURRENT_NOW") / 1e6 * volt;
        b->volts = MAX(volt, 0);
        b->watts = MAX(watts, 0);
        b->wh_now = MAX(now, 0);
        b->wh_full = MAX(full, 0);
        b->wh_design = MAX(design, 0);
        b->pct = pct >= 0 ? pct : full > 0 ? 100 * now / full : 0;
        b->health = design > 0 && full > 0 ? MIN(100 * full / design, 100) : -1;
        b->cycles = (int)uevent_num("CYCLE_COUNT");
        /* the same in ampere-hours, as the label on the battery has it: told, or worked out from the energy */
        double told = uevent_num("CHARGE_FULL") >= 0 ? 1e-3 : 0, per_wh = nominal > 0 ? 1000 / nominal : 0;
        b->mah_now = told ? uevent_num("CHARGE_NOW") * told : b->wh_now * per_wh;
        b->mah_full = told ? uevent_num("CHARGE_FULL") * told : b->wh_full * per_wh;
        b->mah_design = told ? uevent_num("CHARGE_FULL_DESIGN") * told : b->wh_design * per_wh;
        b->mah_now = MAX(b->mah_now, 0), b->mah_full = MAX(b->mah_full, 0), b->mah_design = MAX(b->mah_design, 0);
        b->volts_design = MAX(uevent_num("VOLTAGE_MIN_DESIGN") / 1e6, 0);
        b->amps = uevent_num("CURRENT_NOW") >= 0 ? uevent_num("CURRENT_NOW") / 1e6 : volt > 0 ? b->watts / volt : 0;
        v = uevent("TECHNOLOGY");
        g_strlcpy(b->tech, v && strcmp(v, "Unknown") ? v : "", sizeof b->tech);
        v = uevent("CAPACITY_LEVEL");
        g_strlcpy(b->level, v && strcmp(v, "Unknown") ? v : "", sizeof b->level);
        v = uevent("SERIAL_NUMBER");
        g_strlcpy(b->serial, v ? v : "", sizeof b->serial);
        g_strstrip(b->serial);
        b->hours = -1;
        if (b->watts > 0.05 && !strcmp(b->status, "Discharging"))
            b->hours = b->wh_now / b->watts;
        else if (b->watts > 0.05 && !strcmp(b->status, "Charging") && full > now)
            b->hours = (full - now) / b->watts;
        if (rates)
            hist_push(&b->h_pct, b->pct);
    }
    if (dir)
        closedir(dir);
    DROP_UNSEEN(m->bat, m->n_bat);
}

/* ------------------------------------------------------------------ bluetooth */

/* The bytes a radio has received and sent since it came up. The kernel tells them to anyone
 * through its HCI socket (what hciconfig prints); the structure is the kernel's hci_dev_info.
 * Under a made-up root (the tests) they are the two numbers of the radio's "bytes" file. */
static gboolean bt_bytes(const char *id, guint64 *rx, guint64 *tx)
{
    if (root[0]) {
        char *text = NULL;
        gboolean ok = g_file_get_contents(P("/sys/class/bluetooth/%s/bytes", id), &text, NULL, NULL) &&
                      sscanf(text, "%" G_GUINT64_FORMAT " %" G_GUINT64_FORMAT, rx, tx) == 2;
        g_free(text);
        return ok;
    }
    struct {
        guint16 dev_id;
        char name[8];
        guint8 bdaddr[6];
        guint32 flags;
        guint8 type, features[8];
        guint32 pkt_type, link_policy, link_mode;
        guint16 acl_mtu, acl_pkts, sco_mtu, sco_pkts;
        guint32 err_rx, err_tx, cmd_tx, evt_rx, acl_tx, acl_rx, sco_tx, sco_rx, byte_rx, byte_tx;
    } info = {0};
    static int fd = -2;
    if (fd == -2)
        fd = socket(31 /* AF_BLUETOOTH */, SOCK_RAW | SOCK_CLOEXEC, 1 /* BTPROTO_HCI */);
    if (fd < 0 || strncmp(id, "hci", 3))
        return FALSE;
    info.dev_id = (guint16)atoi(id + 3);
    if (ioctl(fd, _IOR('H', 211, int) /* HCIGETDEVINFO */, &info) < 0)
        return FALSE;
    *rx = info.byte_rx;
    *tx = info.byte_tx;
    return TRUE;
}

/* Each radio, whether it is switched on (its rfkill switch), how many links it holds and how
 * fast it is moving data. */
static void collect_bt(Model *m, double dt, gboolean rates, gboolean detail)
{
    gboolean fresh = FALSE; /* a radio that appeared or was switched on: get to know it at once */
    for (int i = 0; i < m->n_bt; i++) {
        m->bt[i].seen = FALSE;
        m->bt[i].links = 0;
    }
    DIR *dir = opendir(P("/sys/class/bluetooth"));
    struct dirent *e;
    char names[32][24];
    int n_names = 0;
    while (dir && (e = readdir(dir)))
        if (e->d_name[0] != '.' && n_names < 32)
            g_strlcpy(names[n_names++], e->d_name, sizeof names[0]);
    if (dir)
        closedir(dir);
    for (int j = 0; j < n_names; j++) {
        if (strchr(names[j], ':'))
            continue;
        int at = model_find(m, K_BT, names[j]);
        if (at < 0) {
            if (m->n_bt >= MAX_BT)
                continue;
            at = m->n_bt++;
            memset(&m->bt[at], 0, sizeof(Bt));
            g_strlcpy(m->bt[at].id, names[j], sizeof m->bt[at].id);
            /* the radio is a USB device as a rule: its model is under the device that holds the radio */
            char devno[24] = "", name[32];
            if (rd_str(P("/sys/class/bluetooth/%s/device/../dev", names[j]), devno, sizeof devno) ||
                rd_str(P("/sys/class/bluetooth/%s/device/dev", names[j]), devno, sizeof devno)) {
                g_snprintf(name, sizeof name, "c%s", devno);
                udev_model(name, m->bt[at].model, sizeof m->bt[at].model);
            }
        }
        Bt *b = &m->bt[at];
        gboolean was_on = b->on;
        b->seen = b->on = TRUE;
        DIR *own = opendir(P("/sys/class/bluetooth/%s", b->id));
        while (own && (e = readdir(own)))
            if (!strncmp(e->d_name, "rfkill", 6) &&
                (rd_num(P("/sys/class/bluetooth/%s/%s/soft", b->id, e->d_name), 0) > 0 ||
                 rd_num(P("/sys/class/bluetooth/%s/%s/hard", b->id, e->d_name), 0) > 0))
                b->on = FALSE;
        if (own)
            closedir(own);
        fresh |= b->on && !was_on;
        if (rates) {
            guint64 rx = 0, tx = 0;
            b->counted = b->on && bt_bytes(b->id, &rx, &tx);
            b->rx_bps = b->tx_bps = 0;
            /* the counters are 32 bits wide and start again when the radio does: a step back is no speed */
            if (b->counted && b->primed && dt > 0 && rx >= b->p_rx && tx >= b->p_tx) {
                b->rx_bps = (double)(rx - b->p_rx) / dt;
                b->tx_bps = (double)(tx - b->p_tx) / dt;
            }
            b->p_rx = b->rx_total = rx;
            b->p_tx = b->tx_total = tx;
            b->primed = b->counted;
            hist_push(&b->h_rx, b->rx_bps);
            hist_push(&b->h_tx, b->tx_bps);
        }
    }
    for (int j = 0; j < n_names; j++) { /* "hci0:256" is a link of hci0 */
        char *colon = strchr(names[j], ':');
        if (!colon)
            continue;
        *colon = '\0';
        int at = model_find(m, K_BT, names[j]);
        if (at >= 0)
            m->bt[at].links++;
    }
    DROP_UNSEEN(m->bt, m->n_bt);
    if (m->n_bt && (detail || fresh)) /* a test's machine answers from a file: slow_set_root */
        ask.bluez = TRUE;
}

/* ------------------------------------------------------------------ processes */

static void top_insert(Proc *top, int n, const Proc *p, gboolean by_cpu)
{
    for (int i = 0; i < n; i++) {
        if (by_cpu ? p->cpu > top[i].cpu : p->rss > top[i].rss) {
            memmove(&top[i + 1], &top[i], sizeof(Proc) * (size_t)(n - 1 - i));
            top[i] = *p;
            return;
        }
    }
}

static void program_name(const char *pid, char *name, gsize n);

/* The busiest and the largest processes. Only while a popup is open. */
static void collect_top(Model *m, const Config *c, gint64 now)
{
    int n = c->top_n;
    double dt = fixed_dt > 0 ? fixed_dt : m->t_top ? (double)(now - m->t_top) / USEC : 0;
    if (!n || (m->t_top && dt < 0.5 && fixed_dt <= 0))
        return;
    m->t_top = now;
    GHashTable *seen = g_hash_table_new(NULL, NULL);
    Proc cpu[MAX_TOP], mem[MAX_TOP];
    memset(cpu, 0, sizeof cpu);
    memset(mem, 0, sizeof mem);
    long hz = sysconf(_SC_CLK_TCK), page = sysconf(_SC_PAGESIZE);
    DIR *dir = opendir(P("/proc"));
    struct dirent *e;
    while (dir && (e = readdir(dir))) {
        if (!g_ascii_isdigit(e->d_name[0]) || slurp(P("/proc/%s/stat", e->d_name)) <= 0)
            continue;
        char *open = strchr(buf, '('), *close = strrchr(buf, ')');
        unsigned long long utime = 0, stime = 0;
        long long rss = 0;
        if (!open || !close || close < open ||
            sscanf(close + 1, " %*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu %*d %*d %*d %*d %*d %*d %*u %*u %lld",
                   &utime, &stime, &rss) != 3)
            continue;
        Proc p = {.pid = atoi(e->d_name)};
        *close = '\0';
        g_strlcpy(p.name, open + 1, sizeof p.name);
        guint64 ticks = utime + stime;
        gpointer before;
        if (m->proc_prev && dt > 0 && g_hash_table_lookup_extended(m->proc_prev, GINT_TO_POINTER(p.pid), NULL, &before))
            p.cpu = 100.0 * (double)(ticks - MIN(ticks, (guint64)GPOINTER_TO_SIZE(before))) / (double)hz / dt;
        p.rss = (guint64)MAX(rss, 0) * (guint64)page;
        g_hash_table_insert(seen, GINT_TO_POINTER(p.pid), GSIZE_TO_POINTER((gsize)ticks));
        top_insert(cpu, n, &p, TRUE);
        top_insert(mem, n, &p, FALSE);
    }
    if (dir)
        closedir(dir);
    if (m->proc_prev)
        g_hash_table_destroy(m->proc_prev);
    m->proc_prev = seen;
    for (int i = 0; i < n; i++) { /* told as on the devices' cards: a python is what it runs */
        char pid[16];
        for (Proc *p = &cpu[i]; p; p = p == &cpu[i] ? &mem[i] : NULL)
            if (p->pid) {
                g_snprintf(pid, sizeof pid, "%d", p->pid);
                program_name(pid, p->name, sizeof p->name);
            }
    }
    memcpy(m->top_cpu, cpu, sizeof cpu);
    memcpy(m->top_mem, mem, sizeof mem);
    m->n_top = n;
}

/* ------------------------------------------------------------------ who uses a device */

/* The processes that use a device most now, for the card of the graphics, a disk, a network and the battery as the
 * busiest are for the processor's. All of it is what the kernel tells of a process in /proc, read only while such
 * a card is open; of another user's process (root's) it tells none of this, so those are not listed.
 * A helper process goes by its program and the processes of one program are one line (a browser is many).
 *   graphics  the time the driver counts for each program on the card (amdgpu, newer i915, xe: /proc/<pid>/fdinfo);
 *             a driver that counts none (older Intel, radeon): who holds the card open, a process that decodes
 *             video on it first (the card's video driver is loaded in it and it is at work), then by its memory there
 *   disk      the bytes the process read and wrote (/proc/<pid>/io), on the disk its open files are on
 *   network   the bytes of its TCP connections, over the network their address is on; the kernel counts no bytes
 *             for UDP, so what a program sends that way (QUIC, some calls and games) is not in its figure
 *   battery   the draw above the idle computer's, shared among the processes by the processor time they take;
 *             on mains, where nothing is drawn from it, each program's share of that time */
typedef struct {
    int pid;
    char name[32];
    double cpu, rd, wr; /* percent of a core; bytes a second read and written */
    guint64 ticks, rd_b, wr_b;
    gboolean io;        /* it told its disk bytes */
    guint disks;        /* bit i: it has a file open on disk i */
    gboolean on_gpu[MAX_GPUS], timed[MAX_GPUS];
    guint64 gpu_ns[MAX_GPUS], gpu_mem[MAX_GPUS];
    double gpu_pct[MAX_GPUS];
    double rx[MAX_NETS], tx[MAX_NETS];
    double open_rx[MAX_NETS], open_tx[MAX_NETS]; /* the bytes its open connections have carried in all */
    gboolean video[MAX_GPUS]; /* it decodes video on the card now */
    gboolean gone;            /* counted into the first process of its program */
} Cand;

typedef struct {
    guint64 ticks, rd_b, wr_b, gpu_ns[MAX_GPUS];
    gboolean io, timed[MAX_GPUS];
} Before;

typedef struct {
    guint64 inode, rx, tx;
    int net; /* the network it goes over; < 0 = none that is shown */
} Sock;

#define USE_SOCKS 2048
#define USE_FDS 1024   /* of one process, at most this many are looked at */
#define USE_IO_CANDS 8 /* the busiest readers and writers: only their open files are looked at */

static GHashTable *use_prev;    /* pid -> Before */
static GHashTable *sock_prev;   /* a connection's number -> its two byte counts */
static GHashTable *video_known; /* pid -> 1: no video driver in it, 2: one is loaded */

/* What a program has sent and received over a network for as long as the card is open: a list by what is going
 * now would change with every reading. */
typedef struct {
    int pid, net;
    char name[32];
    double rx, tx, rate;
    guint64 pass; /* the reading its rate is of */
} NetTotal;
static GHashTable *net_totals; /* "<network>/<program>" -> NetTotal */
static GHashTable *disk_totals; /* "<disk>/<program>" -> NetTotal: net is the disk, rx what it read, tx what it wrote */
static guint64 use_pass, disk_pass;
static gint64 t_video;

static void uses_forget(Model *m)
{
    for (int i = 0; i < m->n_gpu; i++)
        m->gpu[i].n_top = 0;
    for (int i = 0; i < m->n_disk; i++)
        m->disk[i].n_top = 0;
    for (int i = 0; i < m->n_net; i++)
        m->net[i].n_top = 0;
    m->n_top_bat = 0;
    m->t_use = 0;
    g_clear_pointer(&use_prev, g_hash_table_destroy);
    g_clear_pointer(&sock_prev, g_hash_table_destroy);
    g_clear_pointer(&video_known, g_hash_table_destroy);
    g_clear_pointer(&net_totals, g_hash_table_destroy);
    g_clear_pointer(&disk_totals, g_hash_table_destroy);
}

/* The largest first; a list holds `n` at most. */
static void use_put(Use *top, double *score, int n, const Cand *p, double a, double b, gboolean mark, double s)
{
    for (int i = 0; i < n; i++)
        if (!top[i].pid || s > score[i]) {
            memmove(&top[i + 1], &top[i], sizeof(Use) * (size_t)(n - 1 - i));
            memmove(&score[i + 1], &score[i], sizeof(double) * (size_t)(n - 1 - i));
            memset(&top[i], 0, sizeof top[i]);
            top[i].pid = p->pid;
            g_strlcpy(top[i].name, p->name, sizeof top[i].name);
            top[i].a = a;
            top[i].b = b;
            top[i].mark = mark;
            score[i] = s;
            return;
        }
}

static int use_count(const Use *top, int n)
{
    int count = 0;
    while (count < n && top[count].pid)
        count++;
    return count;
}

/* A driver that decodes or encodes video on a card (VA-API, VDPAU, NVIDIA's) is loaded in the process. */
static gboolean decodes_video(int pid)
{
    gpointer known;
    if (!video_known)
        video_known = g_hash_table_new(NULL, NULL);
    if (g_hash_table_lookup_extended(video_known, GINT_TO_POINTER(pid), NULL, &known))
        return GPOINTER_TO_INT(known) == 2;
    char *maps = NULL;
    gboolean yes = FALSE;
    if (g_file_get_contents(P("/proc/%d/maps", pid), &maps, NULL, NULL))
        yes = strstr(maps, "_drv_video.so") || strstr(maps, "libvdpau_") || strstr(maps, "libnvcuvid") ||
              strstr(maps, "libnvidia-encode");
    g_free(maps);
    g_hash_table_insert(video_known, GINT_TO_POINTER(pid), GINT_TO_POINTER(yes ? 2 : 1));
    return yes;
}

/* What the graphics driver tells of one open door to a card: whose card, which program of the card's, its time
 * on the card and its memory there. A program that holds the door twice is counted once. */
static void use_drm(Cand *p, const Model *m, char slot[][24], const char *pid, const char *fd, guint *ids, int *n_ids)
{
    if (slurp(P("/proc/%s/fdinfo/%s", pid, fd)) <= 0)
        return;
    char of[24] = "";
    guint id = 0;
    guint64 ns = 0, total = 0, memory = 0;
    gboolean timed = FALSE, has_total = FALSE;
    for (char *line = buf, *next; line; line = next) {
        if ((next = strchr(line, '\n')))
            *next++ = '\0';
        char *colon = strchr(line, ':');
        if (!colon || strncmp(line, "drm-", 4))
            continue;
        *colon = '\0';
        char *v = colon + 1, *end;
        while (*v == ' ' || *v == '\t')
            v++;
        if (!strcmp(line, "drm-pdev")) {
            g_strlcpy(of, v, sizeof of);
        } else if (!strcmp(line, "drm-client-id")) {
            id = (guint)g_ascii_strtoull(v, NULL, 10);
        } else if (g_str_has_prefix(line, "drm-engine-") && !g_str_has_prefix(line, "drm-engine-capacity-")) {
            ns += g_ascii_strtoull(v, NULL, 10);
            timed = TRUE;
        } else if (g_str_has_prefix(line, "drm-total-") || g_str_has_prefix(line, "drm-memory-")) {
            guint64 x = g_ascii_strtoull(v, &end, 10);
            while (*end == ' ')
                end++;
            x <<= !strncmp(end, "KiB", 3) ? 10 : !strncmp(end, "MiB", 3) ? 20 : !strncmp(end, "GiB", 3) ? 30 : 0;
            if (line[4] == 't') {
                total += x;
                has_total = TRUE;
            } else {
                memory += x;
            }
        }
    }
    int g = -1;
    for (int i = 0; i < m->n_gpu; i++)
        if (of[0] && !strcmp(of, slot[i]))
            g = i;
    if (g < 0 && !of[0] && m->n_gpu == 1) /* a card that is on no PCI bus */
        g = 0;
    if (g < 0)
        return;
    guint key = id * MAX_GPUS + (guint)g;
    for (int i = 0; i < *n_ids; i++)
        if (ids[i] == key)
            return;
    if (*n_ids < 32)
        ids[(*n_ids)++] = key;
    p->on_gpu[g] = TRUE;
    p->timed[g] |= timed;
    p->gpu_ns[g] += ns;
    p->gpu_mem[g] += has_total ? total : memory;
}

/* The disk a mount is on, by the mount's number in the process's own list of mounts; -1 = none that is shown. */
static int mount_disk(Model *m, const char *mounts, int id)
{
    for (const char *line = mounts; line && *line;) {
        const char *next = strchr(line, '\n');
        if (atoi(line) == id) {
            char devno[32] = "", fs[32] = "", src[256] = "", part[64] = "", target[256] = "";
            const char *owner = NULL, *sep = strstr(line, " - ");
            if (!sep || (next && sep > next) || sscanf(line, "%*d %*d %31s", devno) != 1 || sscanf(sep + 3, "%31s %255s", fs, src) != 2)
                return -1;
            if (strncmp(devno, "0:", 2) && link_name(P("/sys/dev/block/%s", devno), part, sizeof part, target, sizeof target)) {
                char *last = strrchr(target, '/');
                if (last) {
                    *last = '\0';
                    owner = strrchr(target, '/');
                    owner = owner && strcmp(owner + 1, "block") ? owner + 1 : "";
                }
            }
            if (!part[0] && !strncmp(src, "/dev/", 5))
                g_strlcpy(part, strrchr(src, '/') + 1, sizeof part);
            Disk *d = part[0] ? disk_of(m, part, owner) : NULL;
            return d ? (int)(d - m->disk) : -1;
        }
        line = next ? next + 1 : NULL;
    }
    return -1;
}

/* The disks the process has files open on. */
static void use_files(Model *m, Cand *p)
{
    struct {
        int id, disk;
    } known[32];
    int n_known = 0, looked = 0;
    char pid[16], *mounts = NULL;
    g_snprintf(pid, sizeof pid, "%d", p->pid);
    DIR *dir = opendir(P("/proc/%s/fd", pid));
    struct dirent *e;
    while (dir && looked < USE_FDS && (e = readdir(dir))) {
        char target[64];
        if (e->d_name[0] == '.')
            continue;
        ssize_t len = readlink(P("/proc/%s/fd/%s", pid, e->d_name), target, sizeof target - 1);
        if (len <= 0)
            continue;
        target[len] = '\0';
        looked++;
        if (target[0] != '/' || g_str_has_prefix(target, "/dev/") || g_str_has_prefix(target, "/proc/") ||
            g_str_has_prefix(target, "/sys/") || g_str_has_prefix(target, "/memfd:"))
            continue;
        if (slurp(P("/proc/%s/fdinfo/%s", pid, e->d_name)) <= 0)
            continue;
        const char *at = strstr(buf, "mnt_id:");
        if (!at)
            continue;
        int id = atoi(at + 7), disk = -2;
        for (int i = 0; i < n_known; i++)
            if (known[i].id == id)
                disk = known[i].disk;
        if (disk == -2) {
            if (!mounts && !g_file_get_contents(P("/proc/%s/mountinfo", pid), &mounts, NULL, NULL))
                break;
            disk = mount_disk(m, mounts, id);
            if (n_known < 32) {
                known[n_known].id = id;
                known[n_known++].disk = disk;
            }
        }
        if (disk >= 0)
            p->disks |= 1u << disk;
    }
    if (dir)
        closedir(dir);
    g_free(mounts);
}

/* Every TCP connection of the computer with the bytes it has carried, as the kernel lists them (sock_diag). */
static int tcp_socks(const Model *m, Sock *out, int max)
{
    int n = 0;
    if (root[0]) { /* a test's machine: "number network received sent" a line */
        if (slurp(P("/sockets")) <= 0)
            return 0;
        for (char *line = buf, *next; line && n < max; line = next) {
            unsigned long long inode, rx, tx;
            char name[24];
            if ((next = strchr(line, '\n')))
                *next++ = '\0';
            if (sscanf(line, "%llu %23s %llu %llu", &inode, name, &rx, &tx) == 4) {
                out[n].inode = inode;
                out[n].rx = rx;
                out[n].tx = tx;
                out[n++].net = model_find(m, K_NET, name);
            }
        }
        return n;
    }
    /* the addresses of the networks: a connection goes over the one its own address is on */
    struct {
        int family, net;
        guchar addr[16];
    } ifs[64];
    int n_if = 0;
    struct ifaddrs *all = NULL;
    if (getifaddrs(&all))
        return 0;
    for (struct ifaddrs *a = all; a && n_if < 64; a = a->ifa_next) {
        int family = a->ifa_addr ? a->ifa_addr->sa_family : 0, at = family ? model_find(m, K_NET, a->ifa_name) : -1;
        if (at < 0 || (family != AF_INET && family != AF_INET6))
            continue;
        memset(&ifs[n_if], 0, sizeof ifs[n_if]);
        ifs[n_if].family = family;
        ifs[n_if].net = at;
        if (family == AF_INET)
            memcpy(ifs[n_if].addr, &((struct sockaddr_in *)a->ifa_addr)->sin_addr, 4);
        else
            memcpy(ifs[n_if].addr, &((struct sockaddr_in6 *)a->ifa_addr)->sin6_addr, 16);
        n_if++;
    }
    freeifaddrs(all);
    int fd = socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC, NETLINK_SOCK_DIAG);
    if (fd < 0)
        return 0;
    struct timeval patience = {0, 200000};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &patience, sizeof patience);
    static guint64 reply_words[8192];
    char *reply = (char *)reply_words;
    static const guchar mapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
    for (int six = 0; six < 2; six++) {
        struct {
            struct nlmsghdr h;
            struct inet_diag_req_v2 r;
        } ask_it;
        memset(&ask_it, 0, sizeof ask_it);
        ask_it.h.nlmsg_len = sizeof ask_it;
        ask_it.h.nlmsg_type = SOCK_DIAG_BY_FAMILY;
        ask_it.h.nlmsg_flags = NLM_F_REQUEST | NLM_F_DUMP;
        ask_it.r.sdiag_family = six ? AF_INET6 : AF_INET;
        ask_it.r.sdiag_protocol = IPPROTO_TCP;
        ask_it.r.idiag_states = ~0u;
        ask_it.r.idiag_ext = 1 << (INET_DIAG_INFO - 1);
        if (send(fd, &ask_it, sizeof ask_it, 0) < 0)
            break;
        for (gboolean more = TRUE; more;) {
            ssize_t len = recv(fd, reply, sizeof reply_words, 0);
            if (len <= 0)
                break;
            for (char *at = reply, *stop = reply + len; at + sizeof(struct nlmsghdr) <= stop;) {
                struct nlmsghdr *h = (struct nlmsghdr *)at;
                if (h->nlmsg_len < sizeof *h || at + h->nlmsg_len > stop)
                    break;
                if (h->nlmsg_type == NLMSG_DONE || h->nlmsg_type == NLMSG_ERROR) {
                    more = FALSE;
                    break;
                }
                char *end = at + h->nlmsg_len;
                struct inet_diag_msg *d = (struct inet_diag_msg *)(at + NLMSG_HDRLEN);
                at += NLMSG_ALIGN(h->nlmsg_len);
                if (h->nlmsg_type != SOCK_DIAG_BY_FAMILY || (char *)(d + 1) > end || n >= max)
                    continue;
                guint64 rx = 0, tx = 0;
                for (char *a = (char *)d + NLMSG_ALIGN(sizeof *d); a + sizeof(struct rtattr) <= end;) {
                    struct rtattr *r = (struct rtattr *)a;
                    size_t whole = r->rta_len, head = RTA_LENGTH(0);
                    if (whole < sizeof *r || a + whole > end)
                        break;
                    if (r->rta_type == INET_DIAG_INFO && whole - head >= offsetof(struct tcp_info, tcpi_bytes_received) + sizeof(guint64)) {
                        struct tcp_info info;
                        memset(&info, 0, sizeof info);
                        memcpy(&info, a + head, MIN(whole - head, sizeof info));
                        rx = info.tcpi_bytes_received;
                        tx = info.tcpi_bytes_acked;
                    }
                    a += RTA_ALIGN(whole);
                }
                const guchar *src = (const guchar *)d->id.idiag_src;
                int family = d->idiag_family, net = -1;
                if (family == AF_INET6 && !memcmp(src, mapped, sizeof mapped)) {
                    src += sizeof mapped;
                    family = AF_INET;
                }
                for (int i = 0; i < n_if && net < 0; i++)
                    if (ifs[i].family == family && !memcmp(ifs[i].addr, src, family == AF_INET ? 4 : 16))
                        net = ifs[i].net;
                if (net < 0)
                    continue;
                out[n].inode = d->idiag_inode;
                out[n].rx = rx;
                out[n].tx = tx;
                out[n++].net = net;
            }
        }
    }
    close(fd);
    return n;
}

/* The program a process is of. A helper that named itself (a browser's "RDD Process", "Web Content", "Socket
 * Process") goes by the program it was started as: its name is neither that command nor the script it runs.
 * A name the kernel cut at 15 letters is told in full. */
/* What an interpreter runs: "python -m mystocks.dashboard" is mystocks.dashboard, "python3 scan.py" is scan.py.
 * 0: the process is no interpreter; 1: one that tells nothing (-c, a bare shell); 2: told in `out`. */
static int runs_what(const char *pid, char *out, gsize n)
{
    static const char *const known[] = {"bash", "sh", "dash", "zsh", "node", "perl", "ruby", "java", NULL};
    static const char *const valued[] = {"-rcfile", "--rcfile", "--init-file", "-cp", "-classpath", "--class-path",
                                         "-W", "-X", "-O", "-r", "--require", NULL}; /* options followed by their value */
    int len = slurp(P("/proc/%s/cmdline", pid));
    if (len <= 0)
        return 0;
    const char *end = buf + len, *arg = buf, *base = strrchr(buf, '/');
    base = base ? base + 1 : buf;
    base += *base == '-';
    gboolean is = !strncmp(base, "python", 6);
    for (int i = 0; known[i]; i++)
        is |= !strcmp(base, known[i]);
    if (!is)
        return 0;
    for (arg += strlen(arg) + 1; arg < end; arg += strlen(arg) + 1) {
        gboolean value = FALSE;
        if (!strcmp(arg, "-m") || !strcmp(arg, "-jar")) { /* the module, the archive */
            arg += strlen(arg) + 1;
            break;
        }
        if (!strcmp(arg, "-c") || !strcmp(arg, "-e") || !strcmp(arg, "-"))
            return 1;
        for (int i = 0; valued[i]; i++)
            value |= !strcmp(arg, valued[i]);
        if (value)
            arg += strlen(arg) + 1;
        else if (*arg != '-')
            break; /* the script */
    }
    if (arg >= end)
        return 1;
    base = strrchr(arg, '/');
    g_strlcpy(out, base ? base + 1 : arg, n);
    return out[0] ? 2 : 1;
}

/* "python" and "bash" are many things: such a process goes by what it runs; one that tells nothing (a worker started
 * with -c) by what the process that started it runs; else its folder is told beside its name. */
static void runs_name(const char *pid, char *name, gsize n)
{
    char what[64] = "", at[16];
    int kind = runs_what(pid, what, sizeof what);
    if (!kind)
        return;
    g_strlcpy(at, pid, sizeof at);
    for (int up = 0; kind == 1 && up < 4; up++) {
        int parent = 0;
        if (slurp(P("/proc/%s/stat", at)) <= 0)
            break;
        const char *close = strrchr(buf, ')');
        if (!close || sscanf(close + 1, " %*c %d", &parent) != 1 || parent <= 1)
            break;
        g_snprintf(at, sizeof at, "%d", parent);
        kind = runs_what(at, what, sizeof what);
    }
    if (kind == 2) {
        g_strlcpy(name, what, n);
    } else {
        char *folder = g_file_read_link(P("/proc/%s/cwd", pid), NULL), both[96];
        const char *last = folder ? strrchr(folder, '/') : NULL;
        if (last && last[1] && strcmp(folder, g_get_home_dir())) {
            g_snprintf(both, sizeof both, "%s · %s", name, last + 1);
            g_strlcpy(name, both, n);
        }
        g_free(folder);
    }
    const char *bad;
    if (!g_utf8_validate(name, -1, &bad)) /* cut inside a letter */
        *(char *)bad = '\0';
}

static void program_name0(const char *pid, char *name, gsize n);

static void program_name(const char *pid, char *name, gsize n)
{
    program_name0(pid, name, n);
    if (name[0])
        runs_name(pid, name, n);
}

static void program_name0(const char *pid, char *name, gsize n)
{
    int len = slurp(P("/proc/%s/cmdline", pid));
    gsize have = strlen(name);
    if (len <= 0 || !have)
        return;
    char words[2][64] = {"", ""};
    const char *arg = buf;
    for (int i = 0; i < 2 && arg < buf + len; i++, arg += strlen(arg) + 1) {
        char text[256];
        g_strlcpy(text, arg, sizeof text);
        text[strcspn(text, " :")] = '\0'; /* "sshd: roman@pts/1" is sshd */
        const char *base = strrchr(text, '/');
        base = base ? base + 1 : text;
        g_strlcpy(words[i], base + (i == 0 && *base == '-'), sizeof words[i]); /* "-bash" is a login's bash */
    }
    if (!words[0][0])
        return;
    for (int i = 0; i < 2; i++)
        if (words[i][0] && !strncmp(words[i], name, have)) {
            if (have >= 15)
                g_strlcpy(name, words[i], n);
            return;
        }
    g_strlcpy(name, words[0], n);
}

/* What a program plays now: as its media player tells it, else the name of its audio stream unless that is a
 * name every stream of its kind has. "" = nobody tells. */
static void what_plays(const Model *m, char playing[][32], const char *program, char *out, gsize n)
{
    static const char *const nameless[] = {"audio stream", "Playback Stream", "AudioStream", "Playback", "Audio", NULL};
    out[0] = '\0';
    for (int j = 0; j < m->n_player; j++)
        if (playing[j][0] && !strcmp(playing[j], program)) {
            g_strlcpy(out, m->player[j].title, n);
            return;
        }
    for (int i = 0; i < m->sound.n_play; i++) {
        const SndStream *t = &m->sound.play[i];
        gboolean plain = FALSE;
        if (t->paused || !t->media[0] || strcmp(t->proc, program))
            continue;
        for (int k = 0; nameless[k]; k++)
            plain |= !g_ascii_strcasecmp(t->media, nameless[k]);
        if (!plain) {
            g_strlcpy(out, t->media, n);
            return;
        }
    }
}

static void collect_uses(Model *m, const Config *c, gint64 now, unsigned focus)
{
    gboolean gpu = (focus & FOCUS(K_GPU)) && m->n_gpu, disk = (focus & FOCUS(K_DISK)) && m->n_disk;
    gboolean net = (focus & FOCUS(K_NET)) && m->n_net, bat = (focus & FOCUS(K_BAT)) && m->n_bat;
    int n = c->dev_top_n;
    if (!n || !(gpu || disk || net || bat)) { /* their cards closed: forget the processes */
        if (m->t_use || use_prev)
            uses_forget(m);
        return;
    }
    double dt = fixed_dt > 0 ? fixed_dt : m->t_use ? (double)(now - m->t_use) / USEC : 0;
    if (m->t_use && dt < 0.5 && fixed_dt <= 0)
        return;
    m->t_use = now;
    if (gpu) /* what the media players play: the title goes under the process that decodes it */
        ask.players = TRUE;
    if (due(&t_video, c->details_every_s, now)) /* a process may have begun to decode since */
        g_clear_pointer(&video_known, g_hash_table_destroy);

    char slot[MAX_GPUS][24]; /* where each card sits: the driver names the card of an open door by it */
    for (int g = 0; g < m->n_gpu; g++) {
        slot[g][0] = '\0';
        const char *at = gpu && slurp(P("/sys/class/drm/%s/device/uevent", m->gpu[g].id)) > 0 ? strstr(buf, "PCI_SLOT_NAME=") : NULL;
        if (at) {
            g_strlcpy(slot[g], at + strlen("PCI_SLOT_NAME="), sizeof slot[g]);
            g_strdelimit(slot[g], "\n", '\0');
        }
    }

    GArray *all = g_array_new(FALSE, TRUE, sizeof(Cand));
    GHashTable *seen = g_hash_table_new_full(NULL, NULL, NULL, g_free);
    GHashTable *owner = g_hash_table_new(NULL, NULL); /* a connection's number -> whose it is (place in `all`, from 1) */
    long hz = sysconf(_SC_CLK_TCK);
    DIR *dir = opendir(P("/proc"));
    struct dirent *e;
    while (dir && (e = readdir(dir))) {
        if (!g_ascii_isdigit(e->d_name[0]) || slurp(P("/proc/%s/stat", e->d_name)) <= 0)
            continue;
        char *open = strchr(buf, '('), *close = strrchr(buf, ')');
        unsigned long long utime = 0, stime = 0;
        if (!open || !close || close < open ||
            sscanf(close + 1, " %*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu", &utime, &stime) != 2)
            continue;
        Cand p;
        memset(&p, 0, sizeof p);
        p.pid = atoi(e->d_name);
        *close = '\0';
        g_strlcpy(p.name, open + 1, sizeof p.name);
        p.ticks = utime + stime;
        program_name(e->d_name, p.name, sizeof p.name);
        const Before *b = use_prev && dt > 0 ? g_hash_table_lookup(use_prev, GINT_TO_POINTER(p.pid)) : NULL;
        if (b)
            p.cpu = 100.0 * (double)(p.ticks - MIN(p.ticks, b->ticks)) / (double)hz / dt;
        if (disk && slurp(P("/proc/%s/io", e->d_name)) > 0) {
            const char *r = strstr(buf, "\nread_bytes:"), *w = strstr(buf, "\nwrite_bytes:");
            if (r && w) {
                p.io = TRUE;
                p.rd_b = g_ascii_strtoull(r + strlen("\nread_bytes:"), NULL, 10);
                p.wr_b = g_ascii_strtoull(w + strlen("\nwrite_bytes:"), NULL, 10);
                if (b && b->io) {
                    p.rd = (double)(p.rd_b - MIN(p.rd_b, b->rd_b)) / dt;
                    p.wr = (double)(p.wr_b - MIN(p.wr_b, b->wr_b)) / dt;
                }
            }
        }
        if (gpu || net) {
            guint ids[32];
            int n_ids = 0, looked = 0;
            DIR *fds = opendir(P("/proc/%s/fd", e->d_name));
            struct dirent *f;
            while (fds && looked < USE_FDS && (f = readdir(fds))) {
                char target[64];
                if (f->d_name[0] == '.')
                    continue;
                ssize_t len = readlink(P("/proc/%s/fd/%s", e->d_name, f->d_name), target, sizeof target - 1);
                if (len <= 0)
                    continue;
                target[len] = '\0';
                looked++;
                if (gpu && g_str_has_prefix(target, "/dev/dri/")) {
                    use_drm(&p, m, slot, e->d_name, f->d_name, ids, &n_ids);
                } else if (net && g_str_has_prefix(target, "socket:[")) {
                    gpointer key = GSIZE_TO_POINTER((gsize)g_ascii_strtoull(target + strlen("socket:["), NULL, 10));
                    if (!g_hash_table_contains(owner, key))
                        g_hash_table_insert(owner, key, GINT_TO_POINTER((int)all->len + 1));
                }
            }
            if (fds)
                closedir(fds);
        }
        Before *keep = g_new0(Before, 1);
        keep->ticks = p.ticks;
        keep->io = p.io;
        keep->rd_b = p.rd_b;
        keep->wr_b = p.wr_b;
        for (int g = 0; g < m->n_gpu; g++) {
            if (p.timed[g] && b && b->timed[g])
                p.gpu_pct[g] = 100.0 * (double)(p.gpu_ns[g] - MIN(p.gpu_ns[g], b->gpu_ns[g])) / (dt * 1e9);
            keep->timed[g] = p.timed[g];
            keep->gpu_ns[g] = p.gpu_ns[g];
        }
        g_hash_table_insert(seen, GINT_TO_POINTER(p.pid), keep);
        g_array_append_val(all, p);
    }
    if (dir)
        closedir(dir);
    if (use_prev)
        g_hash_table_destroy(use_prev);
    use_prev = seen;
    Cand *list = (Cand *)(void *)all->data;
    int count = (int)all->len;
    double score[MAX_TOP];

    /* graphics: who decodes video on each card, found for each process before those of one program are put together */
    gboolean card_timed[MAX_GPUS];
    for (int g = 0; g < m->n_gpu; g++) {
        card_timed[g] = FALSE;
        for (int i = 0; i < count; i++)
            card_timed[g] |= list[i].on_gpu[g] && list[i].timed[g];
        for (int i = 0; i < count && gpu && !m->gpu[g].asleep; i++)
            if (list[i].on_gpu[g] && (card_timed[g] ? list[i].gpu_pct[g] >= 0.05 : list[i].cpu > 0))
                list[i].video[g] = decodes_video(list[i].pid);
    }

    /* disks: the busiest readers and writers, each on the disks its open files are on */
    int busy[USE_IO_CANDS], n_busy = 0, system_disk = -1;
    char *mounted = NULL;
    if (disk && g_file_get_contents(P("/proc/self/mountinfo"), &mounted, NULL, NULL))
        for (const char *line = mounted; line && *line && system_disk < 0;) {
            char at[8] = "";
            if (sscanf(line, "%*d %*d %*s %*s %7s", at) == 1 && !strcmp(at, "/"))
                system_disk = mount_disk(m, mounted, atoi(line));
            line = strchr(line, '\n');
            if (line)
                line++;
        }
    g_free(mounted);
    for (int i = 0; i < count && disk; i++) {
        double io = list[i].rd + list[i].wr;
        if (io <= 0)
            continue;
        int at = n_busy;
        while (at > 0 && list[busy[at - 1]].rd + list[busy[at - 1]].wr < io)
            at--;
        if (at >= USE_IO_CANDS)
            continue;
        if (n_busy < USE_IO_CANDS)
            n_busy++;
        memmove(&busy[at + 1], &busy[at], sizeof(int) * (size_t)(n_busy - 1 - at));
        busy[at] = i;
    }
    for (int j = 0; j < n_busy; j++) {
        use_files(m, &list[busy[j]]);
        if (!list[busy[j]].disks && system_disk >= 0) /* no file is open any more: what it wrote went to the system's disk */
            list[busy[j]].disks = 1u << system_disk;
    }
    /* networks */
    if (net) {
        static Sock socks[USE_SOCKS];
        int n_socks = tcp_socks(m, socks, USE_SOCKS), in_use = -1;
        for (int j = m->n_net - 1; j >= 0; j--)
            if (m->net[j].up && !m->net[j].software)
                in_use = j;
        GHashTable *counts = g_hash_table_new_full(NULL, NULL, NULL, g_free);
        for (int i = 0; i < n_socks; i++) {
            gpointer key = GSIZE_TO_POINTER((gsize)socks[i].inode);
            const guint64 *was = sock_prev ? g_hash_table_lookup(sock_prev, key) : NULL;
            int whose = GPOINTER_TO_INT(g_hash_table_lookup(owner, key)), over = socks[i].net;
            guint64 *keep = g_new(guint64, 2);
            keep[0] = socks[i].rx;
            keep[1] = socks[i].tx;
            g_hash_table_insert(counts, key, keep);
            if (over >= 0 && m->net[over].software) /* a VPN is no hardware: its bytes go over the network in use */
                over = in_use;
            if (whose && over >= 0) {
                list[whose - 1].open_rx[over] += (double)socks[i].rx;
                list[whose - 1].open_tx[over] += (double)socks[i].tx;
            }
            if (!sock_prev || !whose || over < 0 || dt <= 0)
                continue;
            /* a connection that was not there before was opened since: all its bytes are new */
            list[whose - 1].rx[over] += (double)(socks[i].rx - MIN(socks[i].rx, was ? was[0] : 0)) / dt;
            list[whose - 1].tx[over] += (double)(socks[i].tx - MIN(socks[i].tx, was ? was[1] : 0)) / dt;
        }
        if (sock_prev)
            g_hash_table_destroy(sock_prev);
        sock_prev = counts;
    }
    char playing[MAX_PLAYERS][32]; /* the program of each media player that plays now and tells a title */
    for (int j = 0; j < MAX_PLAYERS; j++) {
        playing[j][0] = '\0';
        for (int i = 0; i < count && j < m->n_player && m->player[j].playing && m->player[j].title[0]; i++)
            if (list[i].pid == m->player[j].pid)
                g_strlcpy(playing[j], list[i].name, sizeof playing[j]);
    }

    /* the processes of one program are one line: a browser's helpers count for the browser */
    GHashTable *first = g_hash_table_new(g_str_hash, g_str_equal);
    for (int i = 0; i < count; i++) {
        Cand *p = &list[i];
        gpointer where;
        if (!g_hash_table_lookup_extended(first, p->name, NULL, &where)) {
            g_hash_table_insert(first, p->name, GINT_TO_POINTER(i));
            continue;
        }
        Cand *to = &list[GPOINTER_TO_INT(where)];
        to->cpu += p->cpu;
        to->rd += p->rd;
        to->wr += p->wr;
        to->disks |= p->disks;
        for (int g = 0; g < m->n_gpu; g++) {
            to->on_gpu[g] |= p->on_gpu[g];
            to->video[g] |= p->video[g];
            to->gpu_pct[g] += p->gpu_pct[g];
            to->gpu_mem[g] += p->gpu_mem[g];
        }
        for (int j = 0; j < m->n_net; j++) {
            to->rx[j] += p->rx[j];
            to->tx[j] += p->tx[j];
            to->open_rx[j] += p->open_rx[j];
            to->open_tx[j] += p->open_tx[j];
        }
        p->gone = TRUE;
    }
    g_hash_table_destroy(first);

    for (int g = 0; g < m->n_gpu; g++) {
        Gpu *card = &m->gpu[g];
        memset(card->top, 0, sizeof card->top);
        memset(score, 0, sizeof score);
        for (int i = 0; i < count && gpu && !card->asleep; i++) {
            const Cand *p = &list[i];
            if (p->gone || !p->on_gpu[g])
                continue;
            if (card_timed[g]) {
                if (p->gpu_pct[g] >= 0.05)
                    use_put(card->top, score, n, p, p->gpu_pct[g], (double)p->gpu_mem[g], p->video[g], p->gpu_pct[g]);
            } else if (p->video[g] || p->gpu_mem[g]) {
                use_put(card->top, score, n, p, -1, (double)p->gpu_mem[g], p->video[g],
                        (p->video[g] ? 1e15 + p->cpu * 1e12 : 0) + (double)p->gpu_mem[g]);
            }
        }
        card->top_timed = card_timed[g];
        card->n_top = use_count(card->top, n);
        for (int i = 0; i < card->n_top; i++)
            if (card->top[i].mark)
                what_plays(m, playing, card->top[i].name, card->top[i].note, sizeof card->top[i].note);
    }
    /* disks: as the networks, by what each program has read and written while the card is open, so the list holds still */
    if (!disk)
        g_clear_pointer(&disk_totals, g_hash_table_destroy);
    if (disk) {
        disk_pass++;
        if (!disk_totals)
            disk_totals = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
        for (int i = 0; i < count; i++)
            for (int d = 0; d < m->n_disk; d++) {
                const Cand *p = &list[i];
                char key[48];
                if (p->gone || !(p->disks & (1u << d)) || p->rd + p->wr <= 0)
                    continue;
                g_snprintf(key, sizeof key, "%d/%s", d, p->name);
                NetTotal *t = g_hash_table_lookup(disk_totals, key);
                if (!t) {
                    t = g_new0(NetTotal, 1);
                    t->net = d;
                    g_strlcpy(t->name, p->name, sizeof t->name);
                    g_hash_table_insert(disk_totals, g_strdup(key), t);
                }
                t->pid = p->pid;
                t->rx += p->rd * dt;
                t->tx += p->wr * dt;
                t->rate = p->rd + p->wr;
                t->pass = disk_pass;
            }
    }
    for (int d = 0; d < m->n_disk; d++) {
        memset(m->disk[d].top, 0, sizeof m->disk[d].top);
        memset(score, 0, sizeof score);
        GHashTableIter it;
        gpointer value;
        if (disk && disk_totals)
            g_hash_table_iter_init(&it, disk_totals);
        while (disk && disk_totals && g_hash_table_iter_next(&it, NULL, &value)) {
            const NetTotal *t = value;
            static Cand who;
            if (t->net != d || t->rx + t->tx <= 0)
                continue;
            who.pid = t->pid;
            g_strlcpy(who.name, t->name, sizeof who.name);
            use_put(m->disk[d].top, score, n, &who, t->pass == disk_pass ? t->rate : 0, t->rx + t->tx, FALSE, t->rx + t->tx);
        }
        m->disk[d].n_top = use_count(m->disk[d].top, n);
    }
    /* networks: each program's total grows with what it sends and receives, so the list holds still */
    if (net) {
        use_pass++;
        if (!net_totals)
            net_totals = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
        for (int i = 0; i < count; i++)
            for (int j = 0; j < m->n_net; j++) {
                const Cand *p = &list[i];
                char key[48];
                if (p->gone || p->open_rx[j] + p->open_tx[j] + p->rx[j] + p->tx[j] <= 0)
                    continue;
                g_snprintf(key, sizeof key, "%d/%s", j, p->name);
                NetTotal *t = g_hash_table_lookup(net_totals, key);
                if (!t) {
                    t = g_new0(NetTotal, 1);
                    t->net = j;
                    g_strlcpy(t->name, p->name, sizeof t->name);
                    g_hash_table_insert(net_totals, g_strdup(key), t);
                } else {
                    t->rx += p->rx[j] * dt;
                    t->tx += p->tx[j] * dt;
                }
                t->pid = p->pid;
                t->rx = MAX(t->rx, p->open_rx[j]);
                t->tx = MAX(t->tx, p->open_tx[j]);
                t->rate = p->rx[j] + p->tx[j];
                t->pass = use_pass;
            }
    }
    for (int j = 0; j < m->n_net; j++) {
        memset(m->net[j].top, 0, sizeof m->net[j].top);
        memset(score, 0, sizeof score);
        GHashTableIter it;
        gpointer value;
        if (net && net_totals)
            g_hash_table_iter_init(&it, net_totals);
        while (net && net_totals && g_hash_table_iter_next(&it, NULL, &value)) {
            const NetTotal *t = value;
            static Cand who;
            if (t->net != j || t->rx + t->tx <= 0)
                continue;
            who.pid = t->pid;
            g_strlcpy(who.name, t->name, sizeof who.name);
            use_put(m->net[j].top, score, n, &who, t->pass == use_pass ? t->rate : 0, t->rx + t->tx, FALSE, t->rx + t->tx);
        }
        m->net[j].n_top = use_count(m->net[j].top, n);
    }

    /* the battery, while it is what the computer runs on */
    double watts = 0, work = 0;
    memset(m->top_bat, 0, sizeof m->top_bat);
    memset(score, 0, sizeof score);
    for (int i = 0; i < m->n_bat && bat; i++)
        if (!strcmp(m->bat[i].status, "Discharging"))
            watts += m->bat[i].watts;
    for (int i = 0; i < count; i++)
        if (!list[i].gone)
            work += list[i].cpu;
    for (int i = 0; i < count && bat && work > 0; i++) /* on mains nothing is drawn from it: the shares alone */
        if (!list[i].gone && list[i].cpu > 0)
            use_put(m->top_bat, score, n, &list[i], watts > 0 ? MAX(watts - c->bat_idle_watts, 0) * list[i].cpu / work : -1,
                    100 * list[i].cpu / work, FALSE, list[i].cpu);
    m->n_top_bat = use_count(m->top_bat, n);

    g_hash_table_destroy(owner);
    g_array_free(all, TRUE);
}

/* ------------------------------------------------------------------ all of it */

/* The new answers in place of the old; TRUE when they say something else. */
static gboolean spaces_take(SlowSpace *old, int *n_old, const SlowSpace *new, int n_new)
{
    gboolean differs = n_new != *n_old;
    for (int i = 0; i < n_new && !differs; i++)
        differs = strcmp(new[i].path, old[i].path) || new[i].total != old[i].total || new[i].used != old[i].used ||
                  new[i].ok != old[i].ok;
    memcpy(old, new, sizeof(SlowSpace) * (size_t)n_new);
    *n_old = n_new;
    return differs;
}

gboolean collect_merge(Model *m, const Config *c)
{
    static SlowJob got;
    gboolean changed = FALSE;
    if (!slow_take(&got))
        return FALSE;
    if (got.n_mounts)
        changed |= spaces_take(space, &n_space, got.space, got.n_mounts);
    if (got.n_shares)
        changed |= spaces_take(share_space, &n_share_space, got.share, got.n_shares);
    if (got.n_mounts || got.n_shares)
        collect_mounts(m, c, FALSE);
    for (int i = 0; i < got.n_temps; i++)
        for (int k = 0; k < m->n_sens; k++) {
            Sensor *s = &m->sens[k];
            if (!s->slow || strcmp(P("%s", s->path), got.temp_path[i]))
                continue;
            double before = s->value;
            sensor_set(s, got.temp[i]);
            changed |= before != s->value;
        }
    for (int i = 0; got.smart && c->disk_smart && i < got.n_disks; i++) {
        int at = model_find(m, K_DISK, got.disk[i]);
        if (at >= 0 && memcmp(&m->disk[at].smart, &got.smart_of[i], sizeof(SmartInfo))) {
            m->disk[at].smart = got.smart_of[i];
            changed = TRUE;
        }
    }
    for (int i = 0; got.bluez && i < got.n_bt; i++) {
        int at = model_find(m, K_BT, got.bt[i]);
        if (at >= 0 && memcmp(&m->bt[at].info, &got.bt_of[i], sizeof(BtInfo))) {
            m->bt[at].info = got.bt_of[i];
            m->t_tech_bt = 0; /* its hardware rows hold what the service told: read again at once */
            changed = TRUE;
        }
    }
    if (got.players && (got.n_players != m->n_player || memcmp(m->player, got.player, sizeof got.player))) {
        memcpy(m->player, got.player, sizeof got.player);
        m->n_player = got.n_players;
        changed = TRUE;
    }
    if (got.n_temps)
        sensors_summary(m, c);
    disk_temps(m);
    if (changed)
        m->rev++;
    return changed;
}

/* Hands the slow lane what this pass found to ask; kept for the next pass while it is busy. */
static void post(const Model *m)
{
    ask.n_mounts = want_space ? n_listed : 0;
    ask.n_shares = want_shares ? n_shares_listed : 0;
    if (!ask.n_mounts && !ask.n_shares && !ask.n_temps && !ask.smart && !ask.bluez && !ask.players)
        return;
    ask.n_disks = m->n_disk;
    for (int i = 0; i < m->n_disk; i++)
        g_strlcpy(ask.disk[i], m->disk[i].id, sizeof ask.disk[i]);
    ask.n_bt = m->n_bt;
    for (int i = 0; i < m->n_bt; i++)
        g_strlcpy(ask.bt[i], m->bt[i].id, sizeof ask.bt[i]);
    if (slow_post(&ask)) {
        want_space = want_shares = ask.smart = ask.bluez = ask.players = FALSE;
        ask.n_temps = 0;
    }
}

/* ------------------------------------------------------------------ technical details */

static void fact(Facts *t, const char *section, const char *label, int tone, const char *fmt, ...) G_GNUC_PRINTF(5, 6);

static void fact(Facts *t, const char *section, const char *label, int tone, const char *fmt, ...)
{
    if (t->n >= MAX_FACTS)
        return;
    Fact *f = &t->f[t->n++];
    va_list ap;
    g_strlcpy(f->section, section, sizeof f->section);
    g_strlcpy(f->label, label, sizeof f->label);
    va_start(ap, fmt);
    g_vsnprintf(f->value, sizeof f->value, fmt, ap);
    va_end(ap);
    f->tone = (signed char)tone;
}

static void size_text(char *out, gsize n, double v, int base)
{
    static const char *const unit[] = {"B", "KB", "MB", "GB", "TB"};
    int i = 0;
    while (v >= base && i < 4) {
        v /= base;
        i++;
    }
    g_snprintf(out, n, v >= 100 || v == floor(v) ? "%.0f %s" : "%.1f %s", v, unit[i]);
}

/* The value of "key<tab>: value" in the first block of /proc/cpuinfo. */
static gboolean info_line(const char *text, const char *key, char *out, gsize n)
{
    gsize len = strlen(key);
    out[0] = '\0';
    for (const char *l = text; l && *l && *l != '\n'; l = strchr(l, '\n'), l = l ? l + 1 : NULL) {
        if (strncmp(l, key, len) || (l[len] != '\t' && l[len] != ':'))
            continue;
        const char *v = strchr(l, ':'), *end = strchr(l, '\n');
        if (!v || (end && v > end))
            return FALSE;
        for (v++; *v == ' '; v++)
            ;
        gsize k = end ? (gsize)(end - v) : strlen(v);
        g_strlcpy(out, v, MIN(n, k + 1));
        return out[0] != '\0';
    }
    return FALSE;
}

static gboolean has_flag(const char *flags, const char *name)
{
    gsize len = strlen(name);
    for (const char *p = flags; (p = strstr(p, name)); p += len)
        if ((p == flags || p[-1] == ' ') && (p[len] == ' ' || !p[len]))
            return TRUE;
    return FALSE;
}

static int by_name(const void *a, const void *b)
{
    return strcmp(a, b);
}

/* The weaknesses of processors the kernel knows, as people call them. */
static const char *weakness(const char *file, char *out, gsize n)
{
    static const char *const known[][2] = {
        {"spectre_v1", "Spectre v1"}, {"spectre_v2", "Spectre v2"}, {"meltdown", "Meltdown"}, {"mds", "MDS"}, {"l1tf", "L1TF"},
        {"spec_store_bypass", "Spec. store bypass"}, {"srbds", "SRBDS"}, {"itlb_multihit", "iTLB multihit"},
        {"retbleed", "Retbleed"}, {"tsx_async_abort", "TSX async abort"}, {"mmio_stale_data", "MMIO stale data"},
        {"vmscape", "VMScape"}, {"gather_data_sampling", "Downfall (GDS)"}, {"spec_rstack_overflow", "Inception (SRSO)"},
        {"reg_file_data_sampling", "RFDS"}, {"indirect_target_selection", "ITS"}, {"tsa", "TSA"}};
    for (gsize i = 0; i < G_N_ELEMENTS(known); i++)
        if (!strcmp(file, known[i][0]))
            return known[i][1];
    g_strlcpy(out, file, n);
    g_strdelimit(out, "_", ' ');
    return out;
}

static void tech_cpu(Model *m)
{
    static char text[16384], flags[4200];
    Facts *t = &m->cpu.tech;
    const char *S = "PROCESSOR";
    char a[96] = "";
    t->n = 0;
    text[0] = '\0';
    if (slurp(P("/proc/cpuinfo")) > 0)
        g_strlcpy(text, buf, sizeof text);
    info_line(text, "flags", flags, sizeof flags);
    int cores = info_line(text, "cpu cores", a, sizeof a) ? atoi(a) : 0;
    if (cores > 0) {
        fact(t, S, "Cores", 0, "%d", cores);
        fact(t, S, "Threads", 0, "%d", m->cpu.cores);
    }
    double lo = rd_num(P("/sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_min_freq"), 0) / 1e6,
           hi = rd_num(P("/sys/devices/system/cpu/cpu0/cpufreq/cpuinfo_max_freq"), 0) / 1e6;
    if (hi > 0) {
        fact(t, S, "Slowest", 0, "%.2f GHz", lo);
        fact(t, S, "Fastest", 0, "%.2f GHz", hi);
    }
    double no_turbo = rd_num(P("/sys/devices/system/cpu/intel_pstate/no_turbo"), -1),
           boost = rd_num(P("/sys/devices/system/cpu/cpufreq/boost"), -1);
    if (no_turbo >= 0 || boost >= 0)
        fact(t, S, "Turbo", 0, "%s", (no_turbo >= 0 ? no_turbo == 0 : boost > 0) ? "On" : "Off");
    a[0] = '\0';
    if (rd_str(P("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor"), a, sizeof a) && a[0])
        fact(t, S, "Governor", 0, "%s", a);
    /* two threads a core: told only when switched off, the count of threads says it otherwise */
    a[0] = '\0';
    if (rd_str(P("/sys/devices/system/cpu/smt/control"), a, sizeof a) && strncmp(a, "not", 3) &&
        rd_num(P("/sys/devices/system/cpu/smt/active"), 1) <= 0)
        fact(t, S, "Two threads a core", 0, "Off");
    for (int i = 0; i < 6; i++) {
        char type[24] = "", size[16] = "", name[16];
        if (!rd_str(P("/sys/devices/system/cpu/cpu0/cache/index%d/size", i), size, sizeof size) || !size[0])
            continue;
        rd_str(P("/sys/devices/system/cpu/cpu0/cache/index%d/type", i), type, sizeof type);
        if (!strcmp(type, "Instruction"))
            continue;
        int kb = atoi(size), lvl = (int)rd_num(P("/sys/devices/system/cpu/cpu0/cache/index%d/level", i), 0);
        if (g_str_has_suffix(size, "K") && kb >= 1024 && kb % 1024 == 0)
            g_snprintf(size, sizeof size, "%dM", kb / 1024);
        g_snprintf(name, sizeof name, "L%d cache", lvl);
        fact(t, S, name, 0, "%s", size);
    }
    if (has_flag(flags, "vmx") || has_flag(flags, "svm"))
        fact(t, S, "Virtualization", 0, "%s", has_flag(flags, "vmx") ? "VT-x" : "AMD-V");
    char family[16], model[16], step[16];
    if (info_line(text, "cpu family", family, sizeof family) && info_line(text, "model", model, sizeof model)) {
        info_line(text, "stepping", step, sizeof step);
        fact(t, S, "Family", 0, "%s-%s-%s", family, model, step[0] ? step : "?");
    }
    if (info_line(text, "microcode", a, sizeof a))
        fact(t, S, "Microcode", 0, "%s", a);
    GString *line = g_string_new(NULL);
    static const char *const sets[][2] = {{"avx512f", "AVX-512"}, {"avx2", "AVX2"}, {"avx", "AVX"}, {"fma", "FMA"},
                                          {"sse4_2", "SSE4.2"}, {"aes", "AES"}, {"sha_ni", "SHA"}};
    for (gsize i = 0; i < G_N_ELEMENTS(sets); i++)
        if (has_flag(flags, sets[i][0]))
            g_string_append_printf(line, "%s%s", line->len ? ", " : "", sets[i][1]);
    if (line->len)
        fact(t, S, "Instructions", 0, "%s", line->str);
    g_string_free(line, TRUE);

    /* the weaknesses of the processor: what is patched is counted, a weakness left open has a row of its own */
    S = "SECURITY PATCHES";
    static char names[40][40];
    int n = 0, patched = 0;
    DIR *dir = opendir(P("/sys/devices/system/cpu/vulnerabilities"));
    struct dirent *e;
    while (dir && (e = readdir(dir)))
        if (e->d_name[0] != '.' && n < 40)
            g_strlcpy(names[n++], e->d_name, sizeof names[0]);
    if (dir)
        closedir(dir);
    if (!n)
        return;
    qsort(names, (size_t)n, sizeof names[0], by_name);
    gboolean off = slurp(P("/proc/cmdline")) > 0 && strstr(buf, "mitigations=off");
    int head = t->n;
    fact(t, S, "Patching", off ? -1 : 1, "%s", off ? "Off" : "On");
    fact(t, S, "Patched", 0, " ");
    for (int i = 0; i < n; i++) {
        char v[160] = "", nice[40];
        if (!rd_str(P("/sys/devices/system/cpu/vulnerabilities/%s", names[i]), v, sizeof v) || !v[0])
            continue;
        if (!strncmp(v, "Vulnerable", 10)) {
            const char *why = v + 10;
            while (*why == ':' || *why == ';' || *why == ' ' || *why == ',')
                why++;
            fact(t, S, weakness(names[i], nice, sizeof nice), -1, "%s%s", *why ? "Open: " : "Open", why);
        } else if (strstr(v, "Mitigation")) {
            patched++;
        }
    }
    if (head + 1 < MAX_FACTS)
        g_snprintf(t->f[head + 1].value, sizeof t->f[0].value, "%d", patched);
}

static guint64 meminfo_kb(const char *text, const char *key)
{
    gsize len = strlen(key);
    for (const char *l = text; l && *l; l = strchr(l, '\n'), l = l ? l + 1 : NULL)
        if (!strncmp(l, key, len) && l[len] == ':')
            return g_ascii_strtoull(l + len + 1, NULL, 10);
    return 0;
}

static void tech_mem(Model *m, const Config *c)
{
    Facts *t = &m->mem.tech;
    const char *S = "MODULES", *db = "+dmi:id";
    char a[96], b[96], key[48];
    t->n = 0;
    /* the modules as the board describes them; udev keeps the description readable without a password */
    int slots = udev_fact(db, "MEMORY_ARRAY_NUM_DEVICES", a, sizeof a) ? MIN(atoi(a), 16) : 0, used = 0;
    guint64 most = udev_fact(db, "MEMORY_ARRAY_MAX_CAPACITY", a, sizeof a) ? g_ascii_strtoull(a, NULL, 10) : 0;
    int head = t->n;
    if (slots > 0)
        fact(t, S, "Slots", 0, " ");
    for (int i = 0; i < slots; i++) {
        char type[24] = "", speed[16] = "", form[24] = "", where[28] = "", maker[32] = "", part[40] = "", size[24];
        g_snprintf(key, sizeof key, "MEMORY_DEVICE_%d_SIZE", i);
        guint64 bytes = udev_fact(db, key, a, sizeof a) ? g_ascii_strtoull(a, NULL, 10) : 0;
        if (!bytes)
            continue;
        used++;
#define PART(name, out) (g_snprintf(key, sizeof key, "MEMORY_DEVICE_%d_" name, i), udev_fact(db, key, out, sizeof out))
        PART("TYPE", type);
        PART("SPEED_MTS", speed);
        PART("FORM_FACTOR", form);
        PART("LOCATOR", where);
        PART("MANUFACTURER", maker);
        PART("PART_NUMBER", part);
#undef PART
        if (!where[0])
            g_snprintf(where, sizeof where, "Slot %d", i + 1);
        size_text(size, sizeof size, (double)bytes, 1024);
        fact(t, S, where, 0, "%s %s%s%s%s%s", size, type, speed[0] ? "-" : "", speed, form[0] ? " " : "", form);
        if (maker[0] || part[0])
            fact(t, S, "   made by", 2, "%s%s%s", maker, maker[0] && part[0] ? " " : "", part);
    }
    if (slots > 0) {
        size_text(a, sizeof a, (double)most, 1024);
        g_snprintf(t->f[head].value, sizeof t->f[0].value, most ? "%d of %d used, up to %s" : "%d of %d used", used, slots, a);
    }

    S = "SYSTEM";
    static char text[8192];
    text[0] = '\0';
    if (slurp(P("/proc/swaps")) > 0)
        g_strlcpy(text, buf, sizeof text);
    for (const char *l = strchr(text, '\n'); l && l[1]; l = strchr(l + 1, '\n')) {
        char path[256];
        unsigned long long size = 0, busy = 0;
        if (sscanf(l + 1, "%255s %*s %llu %llu", path, &size, &busy) != 3)
            continue;
        const char *name = strrchr(path, '/');
        size_text(a, sizeof a, (double)busy * 1024, c->byte_base);
        size_text(b, sizeof b, (double)size * 1024, c->byte_base);
        g_snprintf(key, sizeof key, "Swap %s", name ? name + 1 : path);
        fact(t, S, key, 0, "%s / %s", a, b);
    }
    double swappiness = rd_num(P("/proc/sys/vm/swappiness"), -1);
    if (swappiness >= 0)
        fact(t, S, "Swappiness", 0, "%.0f", swappiness);
    a[0] = '\0';
    if (rd_str(P("/sys/kernel/mm/transparent_hugepage/enabled"), a, sizeof a)) {
        char *from = strchr(a, '['), *to = from ? strchr(from, ']') : NULL;
        if (to) {
            *to = '\0';
            fact(t, S, "Huge pages", 0, "%s", from + 1);
        }
    }
    if (slurp(P("/proc/meminfo")) > 0) {
        guint64 asked = meminfo_kb(buf, "Committed_AS"), limit = meminfo_kb(buf, "CommitLimit"),
                kernel = meminfo_kb(buf, "Slab") + meminfo_kb(buf, "KernelStack") + meminfo_kb(buf, "PageTables"),
                dirty = meminfo_kb(buf, "Dirty");
        if (limit) {
            size_text(a, sizeof a, (double)asked * 1024, c->byte_base);
            size_text(b, sizeof b, (double)limit * 1024, c->byte_base);
            fact(t, S, "Promised to programs", 0, "%s of %s", a, b);
        }
        if (kernel) {
            size_text(a, sizeof a, (double)kernel * 1024, c->byte_base);
            fact(t, S, "Kernel", 0, "%s", a);
        }
        size_text(a, sizeof a, (double)dirty * 1024, c->byte_base);
        fact(t, S, "Unwritten", 0, "%s", a);
    }
}

#ifndef GPU_CAPS_CMD
#define GPU_CAPS_CMD "/usr/local/lib/mystats/mystats_gpu_caps.py"
#endif

#define DISPLAYS_ROOMY 2 /* up to this many screens tell everything; more tell the main rows, so the card fits the screen */

/* The maker behind the three letters a display carries. */
static const char *display_maker(const char *pnp)
{
    static const struct { const char *pnp, *name; } M[] = {
        {"ACI", "Asus"}, {"ACR", "Acer"}, {"AOC", "AOC"}, {"APP", "Apple"}, {"AUO", "AU Optronics"}, {"AUS", "Asus"}, {"BNQ", "BenQ"},
        {"BOE", "BOE"}, {"CMN", "Innolux"}, {"CMO", "Chi Mei"}, {"CSO", "CSOT"}, {"DEL", "Dell"}, {"EIZ", "Eizo"}, {"GBT", "Gigabyte"},
        {"GSM", "LG"}, {"HPN", "HP"}, {"HWP", "HP"}, {"IVM", "Iiyama"}, {"LEN", "Lenovo"}, {"LGD", "LG Display"}, {"MSI", "MSI"},
        {"NEC", "NEC"}, {"PHL", "Philips"}, {"SAM", "Samsung"}, {"SDC", "Samsung"}, {"SEC", "Samsung"}, {"SHP", "Sharp"},
        {"SNY", "Sony"}, {"VSC", "ViewSonic"}, {"XMI", "Xiaomi"}};
    for (gsize i = 0; i < G_N_ELEMENTS(M); i++)
        if (!strcmp(pnp, M[i].pnp))
            return M[i].name;
    return pnp;
}

/* One screen, as the screen itself tells it in the 128 bytes every display carries (its EDID): who made it and
 * when, its own picture and how often it is drawn, how large it is. Nobody is asked: the kernel keeps the bytes. */
static void tech_display(Facts *t, const char *out, const char *name, gboolean roomy)
{
    char S[sizeof t->f->section], mode[32] = "", on[16] = "", model[16] = "", pnp[4] = "";
    guint8 e[128] = {0};
    int w = 0, h = 0, mm_w = 0, mm_h = 0, lo = 0, hi = 0;
    double hz = 0;
    g_snprintf(S, sizeof S, "DISPLAY %s", name);
    rd_str(P("/sys/class/drm/%s/modes", out), mode, sizeof mode);
    mode[strcspn(mode, "\n")] = '\0';
    rd_str(P("/sys/class/drm/%s/enabled", out), on, sizeof on);
    int fd = open(P("/sys/class/drm/%s/edid", out), O_RDONLY | O_CLOEXEC);
    gboolean told = fd >= 0 && read(fd, e, sizeof e) == (ssize_t)sizeof e && !memcmp(e, "\0\377\377\377\377\377\377\0", 8);
    if (fd >= 0)
        close(fd);
    if (told) {
        pnp[0] = (char)('A' - 1 + (e[8] >> 2 & 0x1f));
        pnp[1] = (char)('A' - 1 + ((e[8] & 3) << 3 | e[9] >> 5));
        pnp[2] = (char)('A' - 1 + (e[9] & 0x1f));
        mm_w = e[21] * 10;
        mm_h = e[22] * 10;
        for (const guint8 *d = e + 54; d < e + 126; d += 18) {
            if (d[0] || d[1]) { /* a picture it can show; the first is its own */
                if (w)
                    continue;
                int clock = d[0] | d[1] << 8, blank_w = d[3] | (d[4] & 0x0f) << 8, blank_h = d[6] | (d[7] & 0x0f) << 8;
                w = d[2] | (d[4] & 0xf0) << 4;
                h = d[5] | (d[7] & 0xf0) << 4;
                hz = clock * 10000.0 / ((w + blank_w) * (h + blank_h));
                if (d[12] || d[13]) { /* its size to the millimetre */
                    mm_w = d[12] | (d[14] & 0xf0) << 4;
                    mm_h = d[13] | (d[14] & 0x0f) << 8;
                }
            } else if (d[3] == 0xfc) { /* its name */
                memcpy(model, d + 5, 13);
                model[strcspn(model, "\n")] = '\0';
                g_strstrip(model);
            } else if (d[3] == 0xfd) { /* how slowly and how fast it can be drawn */
                lo = d[5];
                hi = d[6];
            }
        }
    }
    int mode_w = 0, mode_h = 0;
    if (sscanf(mode, "%dx%d", &mode_w, &mode_h) != 2) {
        mode_w = w;
        mode_h = h;
    }
    const char *off = !strcmp(on, "disabled") ? ", off" : "";
    if (model[0] || pnp[0])
        fact(t, S, "Name", 0, "%s%s%s", display_maker(pnp), model[0] ? " " : " panel",
             model[0] && !g_ascii_strncasecmp(model, display_maker(pnp), strlen(display_maker(pnp))) ? model + strlen(display_maker(pnp)) + 1 : model);
    if (mode_w && mode_w == w && mode_h == h && hz > 1)
        fact(t, S, "Picture", 0, "%d × %d, %.0f Hz%s", w, h, hz, off);
    else if (mode_w)
        fact(t, S, "Picture", 0, "%d × %d%s", mode_w, mode_h, off);
    else
        fact(t, S, "Picture", 0, "connected%s", off);
    if (mm_w && mm_h)
        fact(t, S, "Size", 0, "%.1f″, %.0f × %.0f cm", sqrt((double)mm_w * mm_w + (double)mm_h * mm_h) / 25.4, mm_w / 10.0, mm_h / 10.0);
    /* a laptop's own panel: how bright its light is now */
    DIR *dir = opendir(P("/sys/class/drm/%s", out));
    struct dirent *d;
    char light[64] = "";
    while (dir && (d = readdir(dir)))
        if (g_str_has_suffix(d->d_name, "backlight"))
            g_strlcpy(light, d->d_name, sizeof light);
    if (dir)
        closedir(dir);
    double full = light[0] ? rd_num(P("/sys/class/drm/%s/%s/max_brightness", out, light), 0) : 0;
    if (full > 0)
        fact(t, S, "Brightness", 0, "%.0f %%", 100 * rd_num(P("/sys/class/drm/%s/%s/brightness", out, light), 0) / full);
    if (!told || !roomy)
        return;
    if (mm_w && mode_w)
        fact(t, S, "Density", 0, "%.0f ppi", mode_w / (mm_w / 25.4));
    if (lo && hi)
        fact(t, S, "Refresh range", 0, "%d – %d Hz", lo, hi);
    static const signed char bits[] = {0, 6, 8, 10, 12, 14, 16, 0};
    if (!(e[20] & 0x80))
        fact(t, S, "Signal", 0, "Analog");
    else if (e[19] >= 4 && bits[e[20] >> 4 & 7])
        fact(t, S, "Signal", 0, "Digital, %d-bit colour", bits[e[20] >> 4 & 7]);
    else
        fact(t, S, "Signal", 0, "Digital");
}

/* What the card accelerates: OpenGL, Vulkan, the video it decodes and encodes. The kernel does not tell; the card's
 * drivers do, and asking them takes a second or two and wakes a card that sleeps. So a helper asks once, when the
 * card's popup first opens, and keeps the answer in a file (it asks again only after the kernel or the drivers
 * change); here the file is only read, rows as they are. */
static void gpu_accel(Gpu *g, gboolean wanted)
{
    static char asked[MAX_GPUS][16];
    char vendor[16] = "", device[16] = "", file[420], line[200];
    if (!wanted)
        return;
    rd_str(P("/sys/class/drm/%s/device/vendor", g->id), vendor, sizeof vendor);
    rd_str(P("/sys/class/drm/%s/device/device", g->id), device, sizeof device);
    const char *v = !strncmp(vendor, "0x", 2) ? vendor + 2 : vendor, *d = !strncmp(device, "0x", 2) ? device + 2 : device;
    if (!v[0] || !d[0])
        return;
    if (root[0])
        g_snprintf(file, sizeof file, "%s/cache/mystats/gpu-%s-%s.caps", root, v, d);
    else
        g_snprintf(file, sizeof file, "%s/mystats/gpu-%s-%s.caps", g_get_user_cache_dir(), v, d);
    /* once for each card while this program runs; never in a test's made-up machine */
    gboolean sent = FALSE;
    int free_slot = -1;
    for (int i = 0; i < MAX_GPUS; i++) {
        sent |= !strcmp(asked[i], g->id);
        if (!asked[i][0] && free_slot < 0)
            free_slot = i;
    }
    if (!sent && !root[0] && free_slot >= 0) {
        g_strlcpy(asked[free_slot], g->id, sizeof asked[0]);
        const char *cmd = g_getenv("MYSTATS_GPU_CAPS");
        char *real = realpath(P("/sys/class/drm/%s/device", g->id), NULL);
        const char *slot = real ? strrchr(real, '/') : NULL;
        if (slot && g_file_test(cmd ? cmd : GPU_CAPS_CMD, G_FILE_TEST_EXISTS)) {
            char *argv[] = {"python3", (char *)(cmd ? cmd : GPU_CAPS_CMD), (char *)slot + 1, (char *)v, (char *)d, g->driver, file, NULL};
            g_spawn_async(NULL, argv, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                          NULL, NULL, NULL, NULL);
        }
        free(real);
    }
    FILE *f = fopen(file, "r");
    if (!f)
        return;
    while (fgets(line, sizeof line, f)) {
        char *eq = strchr(line, '=');
        line[strcspn(line, "\n")] = '\0';
        if (line[0] == '#' || !eq || eq == line || !eq[1])
            continue;
        *eq = '\0';
        fact(&g->tech, "ACCELERATION", line, strcmp(eq + 1, "not supported") ? 0 : 2, "%s", eq + 1);
    }
    fclose(f);
}

static void tech_gpu(Gpu *g, gboolean accel)
{
    Facts *t = &g->tech;
    const char *S = "HARDWARE";
    char a[96] = "", b[64] = "", d[64] = "";
    t->n = 0;
    char *real = realpath(P("/sys/class/drm/%s/device", g->id), NULL);
    const char *slot = real ? strrchr(real, '/') : NULL;
    if (slot && strchr(slot, ':'))
        fact(t, S, "Slot", 0, "%s", !strncmp(slot + 1, "0000:", 5) ? slot + 6 : slot + 1);
    free(real);
    double boot = rd_num(P("/sys/class/drm/%s/device/boot_vga", g->id), -1);
    if (boot >= 0)
        fact(t, S, "Role", 0, "%s", boot > 0 ? "Main card" : "Second card");
    rd_str(P("/sys/class/drm/%s/device/vendor", g->id), a, sizeof a);
    rd_str(P("/sys/class/drm/%s/device/device", g->id), b, sizeof b);
    rd_str(P("/sys/class/drm/%s/device/revision", g->id), d, sizeof d);
    if (a[0] && b[0])
        fact(t, S, "Hardware number", 0, "%s:%s%s%s", !strncmp(a, "0x", 2) ? a + 2 : a, !strncmp(b, "0x", 2) ? b + 2 : b,
             d[0] ? " rev " : "", !strncmp(d, "0x", 2) ? d + 2 : d);
    a[0] = '\0';
    if (rd_str(P("/sys/class/drm/%s/device/power_state", g->id), a, sizeof a) && a[0])
        fact(t, S, "Power state", 0, "%s%s", a, !strcmp(a, "D0") ? ", running" : !strncmp(a, "D3", 2) ? ", powered down" : "");
    if (g->asleep) {
        gpu_accel(g, accel);
        return; /* a card that sleeps is not asked: a question would wake it */
    }
    a[0] = '\0';
    int width = (int)rd_num(P("/sys/class/drm/%s/device/current_link_width", g->id), 0);
    if (rd_str(P("/sys/class/drm/%s/device/current_link_speed", g->id), a, sizeof a) && a[0] && !strstr(a, "Unknown") && width > 0) {
        char *cut = strstr(a, " PCIe");
        if (cut)
            *cut = '\0';
        fact(t, S, "PCIe link", 0, "%s ×%d", a, width);
    }
    double lo = rd_num(P("/sys/class/drm/%s/gt_min_freq_mhz", g->id), -1), hi = rd_num(P("/sys/class/drm/%s/gt_max_freq_mhz", g->id), -1);
    if (hi > 0)
        fact(t, S, "Speed range", 0, "%.0f – %.0f MHz", MAX(lo, 0), hi);
    a[0] = b[0] = '\0';
    rd_str(P("/sys/class/drm/%s/device/power_method", g->id), a, sizeof a);
    rd_str(P("/sys/class/drm/%s/device/power_dpm_state", g->id), b, sizeof b);
    if (a[0] || b[0])
        fact(t, S, "Power saving", 0, "%s%s%s", a, a[0] && b[0] ? ", " : "", b);
    /* its outputs with a screen on them */
    static char outs[16][40];
    int n = 0;
    gsize own = strlen(g->id);
    DIR *dir = opendir(P("/sys/class/drm"));
    struct dirent *e;
    while (dir && (e = readdir(dir)))
        if (!strncmp(e->d_name, g->id, own) && e->d_name[own] == '-' && n < 16)
            g_strlcpy(outs[n++], e->d_name, sizeof outs[0]);
    if (dir)
        closedir(dir);
    qsort(outs, (size_t)n, sizeof outs[0], by_name);
    int screens = 0;
    for (int i = 0; i < n; i++)
        screens += rd_str(P("/sys/class/drm/%s/status", outs[i]), a, sizeof a) && !strcmp(a, "connected");
    for (int i = 0; i < n; i++)
        if (rd_str(P("/sys/class/drm/%s/status", outs[i]), a, sizeof a) && !strcmp(a, "connected"))
            tech_display(t, outs[i], outs[i] + own + 1, screens <= DISPLAYS_ROOMY);
    gpu_accel(g, accel);
}

/* A PCI device's place and number, and its link: the rows every card on the bus has. */
static void tech_pci(Facts *t, const char *S, const char *dev, gboolean ask);
static void tech_pci(Facts *t, const char *S, const char *dev, gboolean ask)
{
    char a[96] = "", b[64] = "", d[64] = "", path[400];
    g_snprintf(path, sizeof path, "%s", dev);
    char *real = realpath(P("%s", path), NULL);
    const char *slot = real ? strrchr(real, '/') : NULL;
    int a1, a2, a3, a4; /* a place on the PCI bus reads 0000:05:00.0 */
    gboolean pci = slot && sscanf(slot + 1, "%x:%x:%x.%x", &a1, &a2, &a3, &a4) == 4;
    if (pci)
        fact(t, S, "Slot", 0, "%s", !strncmp(slot + 1, "0000:", 5) ? slot + 6 : slot + 1);
    free(real);
    if (!pci)
        return;
    rd_str(P("%s/vendor", path), a, sizeof a);
    rd_str(P("%s/device", path), b, sizeof b);
    rd_str(P("%s/revision", path), d, sizeof d);
    if (a[0] && b[0])
        fact(t, S, "Hardware number", 0, "%s:%s%s%s", !strncmp(a, "0x", 2) ? a + 2 : a, !strncmp(b, "0x", 2) ? b + 2 : b,
             d[0] ? " rev " : "", !strncmp(d, "0x", 2) ? d + 2 : d);
    a[0] = '\0';
    int width = ask ? (int)rd_num(P("%s/current_link_width", path), 0) : 0;
    if (width > 0 && rd_str(P("%s/current_link_speed", path), a, sizeof a) && a[0] && !strstr(a, "Unknown")) {
        char *cut = strstr(a, " PCIe");
        if (cut)
            *cut = '\0';
        fact(t, S, "PCIe link", 0, "%s ×%d", a, width);
    }
}

static void tech_disk(Disk *d)
{
    Facts *t = &d->tech;
    const char *S = "HARDWARE";
    char a[96] = "", b[64] = "", name[40], devno[24] = "";
    t->n = 0;
    rd_str(P("/sys/block/%s/dev", d->id), devno, sizeof devno);
    g_snprintf(name, sizeof name, "b%s", devno[0] ? devno : "-");
    int rpm = udev_fact(name, "ID_ATA_ROTATION_RATE_RPM", a, sizeof a) ? atoi(a) : 0;
    if (rpm > 0)
        fact(t, S, "Spins", 0, "%d rpm", rpm);
    /* the speed its cable runs at now, as the kernel settled it with the disk; a disk in a USB box has no such
     * cable to the computer, so there it is the fastest its own list names (a list that may stop short of the truth) */
    char *real = realpath(P("/sys/block/%s", d->id), NULL);
    const char *port = real ? strstr(real, "/ata") : NULL;
    double gbps = 0;
    if (port && g_ascii_isdigit(port[4]) && rd_str(P("/sys/class/ata_link/link%d/sata_spd", atoi(port + 4)), a, sizeof a))
        gbps = g_ascii_strtod(a, NULL);
    free(real);
    const char *rate = udev_fact(name, "ID_ATA_SATA_SIGNAL_RATE_GEN3", a, sizeof a) ? "6 Gb/s"
                       : udev_fact(name, "ID_ATA_SATA_SIGNAL_RATE_GEN2", a, sizeof a) ? "3 Gb/s"
                       : udev_fact(name, "ID_ATA_SATA_SIGNAL_RATE_GEN1", a, sizeof a) ? "1.5 Gb/s" : NULL;
    if (gbps > 0)
        fact(t, S, "SATA", 0, "%g Gb/s", gbps);
    else if (rate)
        fact(t, S, "SATA", 0, "%s", rate);
    if (udev_fact(name, "ID_REVISION", a, sizeof a))
        fact(t, S, "Firmware", 0, "%s", a);
    if (udev_fact(name, "ID_PART_TABLE_TYPE", a, sizeof a))
        fact(t, S, "Table", 0, "%s", !strcmp(a, "dos") ? "MBR" : !strcmp(a, "gpt") ? "GPT" : a);
    int logical = (int)rd_num(P("/sys/block/%s/queue/logical_block_size", d->id), 0),
        physical = (int)rd_num(P("/sys/block/%s/queue/physical_block_size", d->id), 0);
    if (logical > 0 && physical > 0)
        fact(t, S, "Sector", 0, "%d / %d", logical, physical);
    a[0] = '\0';
    if (rd_str(P("/sys/block/%s/queue/write_cache", d->id), a, sizeof a) && a[0])
        fact(t, S, "Write cache", 0, "%s", !strcmp(a, "write back") ? "On" : "Off");
    a[0] = '\0';
    if (rd_str(P("/sys/block/%s/queue/scheduler", d->id), a, sizeof a)) {
        char *from = strchr(a, '['), *to = from ? strchr(from, ']') : NULL;
        if (to) {
            *to = '\0';
            fact(t, S, "Scheduler", 0, "%s", from + 1);
        }
    }
    if (!d->rotational) {
        guint64 trim = 0;
        if (rd_u64(P("/sys/block/%s/queue/discard_max_bytes", d->id), &trim))
            fact(t, S, "TRIM", 0, "%s", trim ? "Yes" : "No");
    }
    if (udev_fact(name, "ID_ATA_FEATURE_SET_APM_ENABLED", a, sizeof a) && atoi(a) > 0 &&
        udev_fact(name, "ID_ATA_FEATURE_SET_APM_CURRENT_VALUE", a, sizeof a))
        fact(t, S, "Power saving", 0, "APM %s", a);
    if (udev_fact(name, "ID_SERIAL_SHORT", a, sizeof a))
        fact(t, S, "Serial", 0, "%s", a);
    /* the box a USB disk sits in, by its own name */
    if (udev_fact(name, "ID_USB_MODEL", a, sizeof a)) {
        char drv[24] = "";
        udev_fact(name, "ID_USB_VENDOR", b, sizeof b);
        udev_fact(name, "ID_USB_DRIVER", drv, sizeof drv);
        g_strdelimit(a, "_", ' ');
        g_strdelimit(b, "_", ' ');
        fact(t, S, "USB box", 0, "%s%s%s%s%s%s", b, b[0] ? " " : "", a, drv[0] ? " (" : "", drv, drv[0] ? ")" : "");
    }
}

static void tech_net(Net *n)
{
    Facts *t = &n->tech;
    const char *S = "HARDWARE";
    char a[96] = "", dev[96];
    t->n = 0;
    if (n->software)
        return;
    if (link_name(P("/sys/class/net/%s/device/driver", n->id), a, sizeof a, NULL, 0))
        fact(t, S, "Driver", 0, "%s", a);
    g_snprintf(dev, sizeof dev, "/sys/class/net/%s/device", n->id);
    tech_pci(t, S, dev, TRUE);
    if (n->mtu > 0)
        fact(t, S, "MTU", 0, "%d", n->mtu);
    double queue = rd_num(P("/sys/class/net/%s/tx_queue_len", n->id), -1), changes = rd_num(P("/sys/class/net/%s/carrier_changes", n->id), -1);
    if (queue >= 0)
        fact(t, S, "Queue", 0, "%.0f", queue);
    if (changes >= 0)
        fact(t, S, "Link changes", 0, "%.0f", changes);
}

static void tech_bt(Bt *b)
{
    static const char *const versions[] = {"1.0b", "1.1", "1.2", "2.0", "2.1", "3.0", "4.0", "4.1", "4.2", "5.0", "5.1", "5.2", "5.3", "5.4"};
    Facts *t = &b->tech;
    const char *S = "HARDWARE";
    char a[96] = "", v[24] = "", p[24] = "";
    t->n = 0;
    if (b->info.name[0] && b->info.version > 0 && b->info.version < (int)G_N_ELEMENTS(versions))
        fact(t, S, "Version", 0, "%s", versions[b->info.version]);
    if (link_name(P("/sys/class/bluetooth/%s/device/driver", b->id), a, sizeof a, NULL, 0))
        fact(t, S, "Driver", 0, "%s", a);
    char *real = realpath(P("/sys/class/bluetooth/%s/device", b->id), NULL);
    if (real && strstr(real, "/usb"))
        fact(t, S, "Bus", 0, "USB");
    free(real);
    rd_str(P("/sys/class/bluetooth/%s/device/../idVendor", b->id), v, sizeof v);
    rd_str(P("/sys/class/bluetooth/%s/device/../idProduct", b->id), p, sizeof p);
    if (v[0] && p[0])
        fact(t, S, "Number", 0, "%s:%s", v, p);
    if (b->info.name[0]) {
        fact(t, S, "Pairable", 0, "%s", b->info.pairable ? "Yes" : "No");
        fact(t, S, "Visible", 0, "%s", b->info.discoverable ? "Yes" : "No");
    }
}

/* ------------------------------------------------------------------ USB, cameras, keyboards, pointing devices */

/* A device's name without what its maker left in it: "HP HD Webcam [Fixed]", "... EP0 Product string". */
static void tidy_name(char *name)
{
    static const char *const junk[] = {" EP0 Product string", " Product string", "SynPS/2 "};
    char *open = strchr(name, '[');
    if (open && open > name)
        *open = '\0';
    for (gsize i = 0; i < G_N_ELEMENTS(junk); i++) {
        char *at = strstr(name, junk[i]);
        if (at)
            memmove(at, at + strlen(junk[i]), strlen(at + strlen(junk[i])) + 1);
    }
    g_strstrip(name);
}

/* The names in a folder of devices, as one number: the same number, the same devices. */
static guint dir_hash(const char *path)
{
    guint h = 5381;
    DIR *dir = opendir(path);
    struct dirent *e;
    while (dir && (e = readdir(dir)))
        h = h * 33 ^ g_str_hash(e->d_name);
    if (dir)
        closedir(dir);
    return h;
}

/* A one-word file of a USB device (its folder, as P() takes it) says this word: power/runtime_status "suspended", removable "fixed". */
static gboolean usb_says(const char *base, const char *file, const char *word)
{
    char said[16];
    return rd_str(P("%s/%s", base, file), said, sizeof said) && !strcmp(said, word);
}

/* "USB 2.0, 480 Mb/s" of a USB device's folder. */
static void usb_link(const char *base, char *out, gsize n)
{
    char version[12] = "";
    double speed = rd_num(P("%s/speed", base), 0);
    rd_str(P("%s/version", base), version, sizeof version);
    double v = g_ascii_strtod(version, NULL);
    int at = v > 0 ? g_snprintf(out, n, "USB %.1f", v) : 0;
    if (speed >= 1000)
        g_snprintf(out + at, n - (gsize)at, "%s%g Gb/s", at ? ", " : "", speed / 1000);
    else if (speed > 0)
        g_snprintf(out + at, n - (gsize)at, "%s%g Mb/s", at ? ", " : "", speed);
    else if (!at)
        out[0] = '\0';
}

/* What one interface of a USB device is for, by its class and its driver; NULL = it does not say. */
static const char *usb_class(int cls, int sub, int proto, const char *driver, gboolean net)
{
    static const struct { const char *driver, *what; } D[] = {
        {"xpad", "Game controller"}, {"usblp", "Printer"}, {"snd-usb-audio", "Audio"}, {"btusb", "Bluetooth"}, {"wacom", "Drawing tablet"},
        {"usbtouchscreen", "Touchscreen"}, {"ftdi_sio", "Serial adapter"}, {"cp210x", "Serial adapter"}, {"ch341", "Serial adapter"},
        {"pl2303", "Serial adapter"}, {"rtsx_usb", "Card reader"}, {"ums-realtek", "Card reader"}, {"uvcvideo", "Camera"},
        {"ipheth", "Phone"}, {"usbtmc", "Measuring instrument"}, {"dvb_usb", "TV receiver"}, {"rtl2832u", "TV receiver"}};
    if (net)
        return cls == 0xe0 || cls == 0xef ? "Network (phone)" : "Network adapter";
    for (gsize i = 0; i < G_N_ELEMENTS(D); i++)
        if (!strncmp(driver, D[i].driver, strlen(D[i].driver)))
            return D[i].what;
    switch (cls) {
    case 0x01: return "Audio";
    case 0x02: return sub == 0x06 || sub == 0x0d ? "Network adapter" : "Modem or serial";
    case 0x06: return "Camera or phone";
    case 0x07: return "Printer";
    case 0x08: return "Storage";
    case 0x09: return "Hub";
    case 0x0b: return "Smart card reader";
    case 0x0e: return "Camera";
    case 0x10: return "Audio and video";
    case 0xdc: return "Diagnostics";
    case 0xe0: return sub == 1 && proto == 1 ? "Bluetooth" : sub == 1 && proto == 3 ? "Network (phone)" : "Wireless";
    case 0xfe: return sub == 1 ? "Firmware update" : sub == 2 ? "Infrared" : sub == 3 ? "Measuring instrument" : NULL;
    default: return NULL;
    }
}

static gboolean has_word(const char *text, const char *const *words)
{
    for (; *words; words++) {
        const char *at = text;
        gsize len = strlen(*words);
        for (; *at; at++)
            if (!g_ascii_strncasecmp(at, *words, len))
                return TRUE;
    }
    return FALSE;
}

static int rd_hex(const char *path)
{
    return slurp(path) > 0 ? (int)g_ascii_strtoull(buf, NULL, 16) : 0;
}

/* What a USB device is and which driver serves it: asked of each of its interfaces, the first that says wins. */
static void usb_kind(const char *base, const char *port, UsbDev *u)
{
    static const char *const receiver[] = {"receiver", "dongle", NULL}, *const pad[] = {"gamepad", "controller", "joystick", NULL};
    static const char *const reader[] = {"reader", NULL}, *const phone[] = {"iphone", "ipad", "android", "pixel", "galaxy", "mtp", NULL};
    static const char *const prints[] = {"138a", "27c6", "08ff", "147e", "1c7a", "06cb", NULL}; /* makers of fingerprint readers */
    const char *what = NULL;
    gboolean keys = FALSE, mouse = FALSE, hid = FALSE;
    int config = (int)rd_num(P("%s/bConfigurationValue", base), 1), n = (int)rd_num(P("%s/bNumInterfaces", base), 1);
    for (int i = 0; i < MIN(n, 8); i++) {
        char face[400], driver[sizeof u->driver] = "";
        g_snprintf(face, sizeof face, "%s/%s:%d.%d", base, port, config, i);
        int cls = rd_hex(P("%s/bInterfaceClass", face));
        link_name(P("%s/driver", face), driver, sizeof driver, NULL, 0);
        if (driver[0] && !u->driver[0])
            g_strlcpy(u->driver, driver, sizeof u->driver);
        if (cls == 0x03) {
            int proto = rd_hex(P("%s/bInterfaceProtocol", face));
            hid = TRUE;
            keys |= proto == 1;
            mouse |= proto == 2;
        }
        if (!what)
            what = usb_class(cls, rd_hex(P("%s/bInterfaceSubClass", face)), rd_hex(P("%s/bInterfaceProtocol", face)), driver,
                             exists(P("%s/net", face)));
    }
    if (!what && hid)
        what = has_word(u->name, receiver) ? "Wireless receiver" : has_word(u->name, pad) ? "Game controller"
               : keys && mouse ? "Keyboard and mouse" : keys ? "Keyboard" : mouse ? "Mouse" : "Input device";
    if (what && !strcmp(what, "Storage") && has_word(u->name, reader))
        what = "Card reader";
    if (!what || !strcmp(what, "Camera or phone"))
        what = has_word(u->name, phone) ? "Phone" : what;
    if (!what && has_word(u->number, prints))
        what = "Fingerprint reader";
    g_strlcpy(u->type, what ? what : "Device", sizeof u->type);
}

static int by_port(const void *a, const void *b)
{
    return strcmp(((const UsbDev *)a)->port, ((const UsbDev *)b)->port);
}

/* Every device on the USB buses. While nothing is plugged in or pulled out only whether each sleeps is read; and
 * what a device that stays is (its name, its kind) is kept through a look at them all. */
static void collect_usb(Model *m, const Config *c)
{
    static UsbDev old[MAX_USB];
    static guint seen;
    int n_old = m->n_usb;
    double fastest = 0;
    guint now = dir_hash(P("/sys/bus/usb/devices")) ^ (guint)c->usb_hubs;
    if (now == seen && m->n_usb_ctrl) {
        for (int i = 0; i < m->n_usb; i++) {
            char base[64];
            g_snprintf(base, sizeof base, "/sys/bus/usb/devices/%s", m->usb[i].port);
            m->usb[i].asleep = usb_says(base, "power/runtime_status", "suspended");
        }
        return;
    }
    seen = now;
    memcpy(old, m->usb, sizeof old);
    m->n_usb = m->n_usb_dev = m->n_usb_hub = m->n_usb_ctrl = 0;
    m->usb_fastest[0] = '\0';
    DIR *dir = opendir(P("/sys/bus/usb/devices"));
    struct dirent *e;
    while (dir && (e = readdir(dir))) {
        char base[300], number[sizeof old->number], cls[8] = "", s[96];
        if (e->d_name[0] == '.' || strchr(e->d_name, ':')) /* an interface of a device */
            continue;
        g_snprintf(base, sizeof base, "/sys/bus/usb/devices/%s", e->d_name);
        if (!rd_str(P("%s/idVendor", base), s, 8))
            continue;
        int at = g_snprintf(number, sizeof number, "%s:", s);
        rd_str(P("%s/idProduct", base), number + at, sizeof number - (gsize)at);
        double speed = rd_num(P("%s/speed", base), 0);
        if (speed > fastest) {
            fastest = speed;
            usb_link(base, m->usb_fastest, sizeof m->usb_fastest);
        }
        rd_str(P("%s/bDeviceClass", base), cls, sizeof cls);
        gboolean hub = !strcmp(cls, "09"), root_hub = g_str_has_prefix(e->d_name, "usb");
        m->n_usb_ctrl += root_hub;
        m->n_usb_hub += hub && !root_hub;
        m->n_usb_dev += !hub;
        if (root_hub || (hub && !c->usb_hubs) || m->n_usb >= MAX_USB)
            continue;
        UsbDev *u = &m->usb[m->n_usb++];
        int was = 0;
        while (was < n_old && (strcmp(old[was].port, e->d_name) || strcmp(old[was].number, number)))
            was++;
        if (was < n_old) {
            *u = old[was];
        } else {
            memset(u, 0, sizeof *u);
            g_strlcpy(u->port, e->d_name, sizeof u->port);
            g_strlcpy(u->number, number, sizeof u->number);
            u->hub = hub;
            /* its own words first ("Logitech USB Receiver"), else the list of all USB parts, else its number */
            char maker[40] = "";
            rd_str(P("%s/manufacturer", base), maker, sizeof maker);
            if (rd_str(P("%s/product", base), s, sizeof s) && s[0]) {
                maker[strcspn(maker, " ,")] = '\0';
                const char *space = strchr(s, ' '); /* two words at most say too little alone: "USB Receiver" */
                if (maker[0] && g_ascii_strncasecmp(s, maker, strlen(maker)) && !(space && strchr(space + 1, ' ')))
                    g_snprintf(u->name, sizeof u->name, "%s %s", maker, s);
                else
                    g_strlcpy(u->name, s, sizeof u->name);
            } else {
                ids_name("usb.ids", number, number + at, s, sizeof s, maker, sizeof maker);
                if (s[0])
                    g_snprintf(u->name, sizeof u->name, "%s%s%s", maker, maker[0] ? " " : "", s);
            }
            tidy_name(u->name);
            usb_link(base, u->link, sizeof u->link);
            u->ma = (int)rd_num(P("%s/bMaxPower", base), 0);
            u->builtin = usb_says(base, "removable", "fixed");
            usb_kind(base, e->d_name, u);
            if (!u->name[0])
                g_snprintf(u->name, sizeof u->name, "%s %s", u->type, number);
        }
        u->asleep = usb_says(base, "power/runtime_status", "suspended");
    }
    if (dir)
        closedir(dir);
    qsort(m->usb, (size_t)m->n_usb, sizeof *m->usb, by_port);
}

/* What the camera can do, asked of the camera itself: its picture formats and its largest picture. Asked once,
 * when its card first opens: opening the device wakes the camera for a moment, it does not start it filming. */
static void cam_ask(Cam *cam)
{
    char path[40];
    guint best = 0;
    cam->asked = TRUE;
    g_snprintf(path, sizeof path, "/dev/%s", cam->node);
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return;
    for (guint i = 0; i < 16; i++) {
        struct v4l2_fmtdesc f = {.index = i, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE};
        if (ioctl(fd, VIDIOC_ENUM_FMT, &f) < 0)
            break;
        char code[8] = {(char)(f.pixelformat & 0xff), (char)(f.pixelformat >> 8 & 0xff), (char)(f.pixelformat >> 16 & 0xff),
                        (char)(f.pixelformat >> 24 & 0x7f), 0};
        const char *name = !strcmp(code, "MJPG") ? "MJPEG" : !strcmp(code, "H264") ? "H.264" : !strcmp(code, "HEVC") ? "H.265" : g_strstrip(code);
        if (!strstr(cam->formats, name) && strlen(cam->formats) + strlen(name) + 3 < sizeof cam->formats) {
            if (cam->formats[0])
                g_strlcat(cam->formats, ", ", sizeof cam->formats);
            g_strlcat(cam->formats, name, sizeof cam->formats);
        }
        for (guint j = 0; j < 64; j++) {
            struct v4l2_frmsizeenum s = {.index = j, .pixel_format = f.pixelformat};
            if (ioctl(fd, VIDIOC_ENUM_FRAMESIZES, &s) < 0)
                break;
            gboolean fixed = s.type == V4L2_FRMSIZE_TYPE_DISCRETE;
            guint w = fixed ? s.discrete.width : s.stepwise.max_width, h = fixed ? s.discrete.height : s.stepwise.max_height;
            if (w * h > best) {
                best = w * h;
                g_snprintf(cam->best, sizeof cam->best, "%u × %u", w, h);
            }
            if (!fixed)
                break;
        }
    }
    close(fd);
}

/* The cameras: built in or plugged in. A USB camera sleeps unless something films with it, so "in use" is read
 * from whether it is awake. */
static void collect_cams(Model *m, gboolean detail)
{
    static Cam old[MAX_CAMS];
    static guint seen;
    int n_old = m->n_cam;
    guint now = dir_hash(P("/sys/class/video4linux"));
    m->filming = FALSE;
    if (now == seen) { /* the same cameras: only whether each films, and what one not yet asked can do */
        for (int i = 0; i < m->n_cam; i++) {
            Cam *cam = &m->cam[i];
            char usb[64];
            g_snprintf(usb, sizeof usb, "/sys/class/video4linux/%s/device/..", cam->node);
            cam->in_use = cam->use_known && usb_says(usb, "power/runtime_status", "active");
            m->filming |= cam->in_use;
            if (detail && !cam->asked && !root[0])
                cam_ask(cam);
        }
        return;
    }
    seen = now;
    memcpy(old, m->cam, sizeof old);
    m->n_cam = 0;
    DIR *dir = opendir(P("/sys/class/video4linux"));
    struct dirent *e;
    while (dir && (e = readdir(dir))) {
        char base[300], s[96], v[8] = "", p[8] = "";
        if (strncmp(e->d_name, "video", 5) || m->n_cam >= MAX_CAMS)
            continue;
        g_snprintf(base, sizeof base, "/sys/class/video4linux/%s", e->d_name);
        if (rd_num(P("%s/index", base), 0) != 0) /* the second door of the same camera (its metadata) */
            continue;
        Cam *cam = &m->cam[m->n_cam++];
        memset(cam, 0, sizeof *cam);
        g_strlcpy(cam->node, e->d_name, sizeof cam->node);
        if (rd_str(P("%s/name", base), s, sizeof s)) { /* "HP HD Webcam [Fixed]: HP HD Web" */
            s[strcspn(s, ":")] = '\0';
            tidy_name(s);
            g_strlcpy(cam->name, s, sizeof cam->name);
        }
        link_name(P("%s/device/driver", base), cam->driver, sizeof cam->driver, NULL, 0);
        if (rd_str(P("%s/device/../idVendor", base), v, sizeof v) && rd_str(P("%s/device/../idProduct", base), p, sizeof p)) {
            char usb[320];
            g_snprintf(usb, sizeof usb, "%s/device/..", base);
            g_snprintf(cam->number, sizeof cam->number, "%s:%s", v, p);
            usb_link(usb, cam->link, sizeof cam->link);
            g_strlcpy(cam->where, usb_says(usb, "removable", "fixed") ? "Built-in" : "USB", sizeof cam->where);
            cam->use_known = usb_says(usb, "power/control", "auto");
            cam->in_use = cam->use_known && usb_says(usb, "power/runtime_status", "active");
            m->filming |= cam->in_use;
        } else {
            g_strlcpy(cam->where, "Built-in", sizeof cam->where);
        }
        for (int i = 0; i < n_old; i++)
            if (!strcmp(old[i].node, cam->node) && !strcmp(old[i].number, cam->number)) {
                cam->asked = old[i].asked;
                memcpy(cam->best, old[i].best, sizeof cam->best);
                memcpy(cam->formats, old[i].formats, sizeof cam->formats);
            }
        if (detail && !cam->asked && !root[0])
            cam_ask(cam);
    }
    if (dir)
        closedir(dir);
}

/* Bit n of a set of bits as the kernel prints it: hex words, the highest first. */
static gboolean bit(const char *words, int n)
{
    const int width = (int)sizeof(long) * 8;
    if (!words)
        return FALSE;
    const char *end = words + strcspn(words, "\n");
    for (int word = n / width;; word--) {
        const char *start = end;
        while (start > words && start[-1] != ' ')
            start--;
        if (word == 0)
            return start < end && (g_ascii_strtoull(start, NULL, 16) >> (n % width) & 1);
        if (start == words)
            return FALSE;
        end = start - 1;
    }
}

/* One device of the kernel's list of input devices, as its lines tell it. */
typedef struct {
    const char *name, *phys, *sysfs, *prop, *ev, *key, *rel, *abs, *sw;
    int bus, vendor, product;
} RawInput;

static void input_add(Model *m, const RawInput *r)
{
    static const char *const ball[] = {"trackball", "trackman", "m570", "m575", "mx ergo", "orbit", "expert mouse", "slimblade", "deft", "huge", NULL};
    enum { EV_KEY_ = 1, EV_SW_ = 5, KEY_ENTER_ = 28, KEY_A_ = 30, KEY_Z_ = 44, BTN_MOUSE_ = 0x110, BTN_JOYSTICK_ = 0x120, BTN_GAMEPAD_ = 0x130,
           BTN_PEN_ = 0x140, BTN_FINGER_ = 0x145, BTN_TOUCH_ = 0x14a };
    char name[sizeof m->in->name];
    if (!r->name || m->n_in >= MAX_INPUTS)
        return;
    g_strlcpy(name, r->name, sizeof name);
    name[strcspn(name, "\"\n")] = '\0';
    tidy_name(name);
    if (r->bus == 0x11 && !strncmp(name, "AT ", 3)) /* "AT Translated Set 2 keyboard": the laptop's own */
        g_strlcpy(name, "Built-in keyboard", sizeof name);
    gboolean software = !r->phys || r->phys[0] == '\n' || r->bus == 0x06;
    if (software || !strncmp(r->phys, "ALSA", 4) || bit(r->prop, 6)) /* made by a program; a headphone socket; a motion sensor */
        return;
    const char *type = NULL;
    InKind kind = IN_POINTER;
    if (bit(r->key, KEY_A_) && bit(r->key, KEY_Z_) && bit(r->key, KEY_ENTER_)) {
        kind = IN_KEYBOARD;
        type = "Keyboard";
    } else if (bit(r->prop, 1) || (bit(r->key, BTN_TOUCH_) && !bit(r->key, BTN_FINGER_) && !bit(r->key, BTN_PEN_) && bit(r->abs, 0))) {
        type = "Touchscreen";
    } else if (bit(r->key, BTN_PEN_)) {
        type = "Drawing tablet";
    } else if (bit(r->key, BTN_FINGER_) && bit(r->abs, 0)) {
        type = "Touchpad";
    } else if (bit(r->prop, 5)) {
        type = "Pointing stick";
    } else if (bit(r->key, BTN_GAMEPAD_)) {
        type = "Game controller";
    } else if (bit(r->key, BTN_JOYSTICK_)) {
        type = "Joystick";
    } else if (bit(r->key, BTN_MOUSE_) && bit(r->rel, 0) && bit(r->rel, 1)) {
        type = has_word(name, ball) ? "Trackball" : "Mouse";
    } else if (bit(r->ev, EV_SW_) || bit(r->ev, EV_KEY_)) {
        kind = IN_BUTTON;
        type = bit(r->ev, EV_SW_) && bit(r->sw, 0) ? "Lid" : bit(r->ev, EV_SW_) ? "Switch" : "Buttons";
    } else {
        return; /* a motion sensor, a light sensor */
    }
    for (int i = 0; i < m->n_in; i++)
        if (m->in[i].kind == kind && !strcmp(m->in[i].name, name))
            return; /* one device that the kernel lists in parts */
    InDev *d = &m->in[m->n_in++];
    memset(d, 0, sizeof *d);
    memcpy(d->name, name, sizeof d->name);
    g_strlcpy(d->type, type, sizeof d->type);
    d->kind = kind;
    d->battery = -1;
    d->input = -1;
    const char *in = r->sysfs ? strstr(r->sysfs, "/input/input") : NULL;
    if (in)
        d->input = atoi(in + 12);
    g_strlcpy(d->link, r->bus == 0x03 ? "USB" : r->bus == 0x05 ? "Bluetooth" : r->bus == 0x11 ? "Built-in, PS/2" : r->bus == 0x18 ? "Built-in, I2C"
              : r->bus == 0x1c ? "Built-in, SPI" : "Built-in", sizeof d->link);
    if (r->vendor || r->product)
        g_snprintf(d->number, sizeof d->number, "%04x:%04x", r->vendor, r->product);
    if (kind == IN_POINTER) {
        for (int b = BTN_MOUSE_; b < BTN_MOUSE_ + 16; b++)
            d->buttons += bit(r->key, b);
        if (d->buttons > 8) /* a wireless receiver claims every button there is: it does not know its mouse */
            d->buttons = 0;
        d->wheel = bit(r->rel, 8) || bit(r->rel, 11);
        d->clickpad = bit(r->prop, 2);
        d->fingers = bit(r->key, 0x148) ? 5 : bit(r->key, 0x14f) ? 4 : bit(r->key, 0x14e) ? 3 : bit(r->key, 0x14d) ? 2 : 0;
    }
}

/* The keyboards, the pointing devices and the buttons of the computer, from the kernel's one list of them. */
static void collect_inputs(Model *m, gboolean keyboard_open)
{
    static guint seen;
    gboolean listed = slurp(P("/proc/bus/input/devices")) > 0;
    guint now = listed ? g_str_hash(buf) : 0;
    m->n_kbd = m->n_ptr = 0;
    m->first_kbd = m->first_ptr = -1;
    m->caps = FALSE;
    if (now != seen || !m->n_in) { /* the list changed: a device came or went */
        RawInput r = {0};
        seen = now;
        m->n_in = 0;
        for (char *l = listed ? buf : NULL; l; l = strchr(l, '\n'), l = l ? l + 1 : NULL) {
            if (l[0] == '\n' || l[0] == '\0') { /* an empty line ends a device */
                input_add(m, &r);
                memset(&r, 0, sizeof r);
            } else if (l[0] == 'I') {
                const char *at;
                r.bus = (at = strstr(l, "Bus=")) ? (int)g_ascii_strtoull(at + 4, NULL, 16) : 0;
                r.vendor = (at = strstr(l, "Vendor=")) ? (int)g_ascii_strtoull(at + 7, NULL, 16) : 0;
                r.product = (at = strstr(l, "Product=")) ? (int)g_ascii_strtoull(at + 8, NULL, 16) : 0;
            } else if (!strncmp(l, "N: Name=\"", 9)) {
                r.name = l + 9;
            } else if (!strncmp(l, "P: Phys=", 8)) {
                r.phys = l + 8;
            } else if (!strncmp(l, "S: Sysfs=", 9)) {
                r.sysfs = l + 9;
            } else if (!strncmp(l, "B: ", 3)) {
                const char **to = !strncmp(l + 3, "PROP=", 5) ? &r.prop : !strncmp(l + 3, "EV=", 3) ? &r.ev : !strncmp(l + 3, "KEY=", 4) ? &r.key
                                  : !strncmp(l + 3, "REL=", 4) ? &r.rel : !strncmp(l + 3, "ABS=", 4) ? &r.abs : !strncmp(l + 3, "SW=", 3) ? &r.sw : NULL;
                if (to)
                    *to = strchr(l, '=') + 1;
            }
        }
        input_add(m, &r);
    }
    for (int i = 0; i < m->n_in; i++) { /* the list is read; now the files of each device */
        InDev *d = &m->in[i];
        if (d->kind == IN_KEYBOARD && !m->n_kbd++)
            m->first_kbd = i;
        if (d->kind == IN_POINTER && !m->n_ptr++)
            m->first_ptr = i;
        d->battery = -1;
        if (d->kind == IN_KEYBOARD && d->input >= 0) {
            double caps = rd_num(P("/sys/class/leds/input%d::capslock/brightness", d->input), -1);
            d->has_leds = caps >= 0;
            d->caps = caps > 0;
            d->num = rd_num(P("/sys/class/leds/input%d::numlock/brightness", d->input), 0) > 0;
            m->caps |= d->caps;
        } else if (d->kind == IN_POINTER) {
            for (int p = 0; p < m->n_periph; p++) /* a wireless one tells its battery: the same device, by its name */
                if (strstr(m->periph[p].name, d->name) || strstr(d->name, m->periph[p].name))
                    d->battery = (int)m->periph[p].pct;
        } else if (!strcmp(d->type, "Lid") && keyboard_open) {
            DIR *dir = opendir(P("/proc/acpi/button/lid"));
            struct dirent *e;
            while (dir && (e = readdir(dir)))
                if (e->d_name[0] != '.' && slurp(P("/proc/acpi/button/lid/%s/state", e->d_name)) > 0)
                    g_strlcpy(d->state, strstr(buf, "closed") ? "Closed" : "Open", sizeof d->state);
            if (dir)
                closedir(dir);
        }
    }
    if (!keyboard_open || !m->n_kbd)
        return;
    /* the layouts: the desktop's own choice, else the system's */
    const char *at = NULL;
    m->layout[0] = '\0';
    if (slurp(P("%s/.config/xfce4/xfconf/xfce-perchannel-xml/keyboard-layout.xml", g_get_home_dir())) > 0 &&
        !strstr(buf, "\"XkbDisable\" type=\"bool\" value=\"true\"") && (at = strstr(buf, "\"XkbLayout\" type=\"string\" value=\"")))
        at += 33;
    else if (slurp(P("/etc/default/keyboard")) > 0 && (at = strstr(buf, "XKBLAYOUT=\"")))
        at += 11;
    if (at)
        g_strlcpy(m->layout, at, MIN(sizeof m->layout, strcspn(at, "\"") + 1));
}

/* The devices plugged into the computer and built into it. They change when one is plugged in or pulled out, so
 * they are looked at now and then, and at every pass while one of their cards is open. */
static void collect_peripherals(Model *m, const Config *c, gint64 now, unsigned focus)
{
    gboolean cam = c->enabled[K_CAM], keys = c->enabled[K_KBD], ptr = c->enabled[K_PTR], usb = c->enabled[K_USB];
#define OPEN(kind) ((focus & FOCUS(kind)) != 0)
    if (!cam)
        m->n_cam = m->filming = 0;
    if (!keys && !ptr)
        m->n_in = m->n_kbd = m->n_ptr = 0;
    if (!usb)
        m->n_usb = m->n_usb_dev = 0;
    gboolean all = (cam || keys || ptr || usb) && due(&m->t_periph, c->periph_every_s, now);
    if (cam && (all || OPEN(K_CAM)))
        collect_cams(m, OPEN(K_CAM) && c->details);
    if ((keys || ptr) && (all || OPEN(K_KBD) || OPEN(K_PTR)))
        collect_inputs(m, OPEN(K_KBD));
    if (usb && (all || OPEN(K_USB)))
        collect_usb(m, c);
#undef OPEN
}

static void dump_peripherals(const Model *m, GString *o)
{
    for (int i = 0; i < m->n_cam; i++) {
        const Cam *d = &m->cam[i];
        g_string_append_printf(o, "camera.%d=%s|%s|%s|%s|%s|%s|%s\n", i, d->name, d->where, d->link, d->number, d->driver, d->node,
                               !d->use_known ? "unknown" : d->in_use ? "in use" : "idle");
    }
    int n[3] = {0, 0, 0};
    static const char *const kinds[] = {"keyboard", "pointer", "keyboard.button"};
    for (int i = 0; i < m->n_in; i++) {
        const InDev *d = &m->in[i];
        g_string_append_printf(o, "%s.%d=%s|%s|%s|%s", kinds[d->kind], n[d->kind]++, d->name, d->type, d->link, d->number);
        if (d->kind == IN_KEYBOARD)
            g_string_append_printf(o, "|%s", !d->has_leds ? "no lights" : d->caps ? "caps on" : "caps off");
        else if (d->kind == IN_POINTER)
            g_string_append_printf(o, "|%d buttons|%s|%d fingers|%s|battery %d", d->buttons, d->wheel ? "wheel" : "no wheel", d->fingers,
                                   d->clickpad ? "clickpad" : "", d->battery);
        else
            g_string_append_printf(o, "|%s", d->state);
        g_string_append_c(o, '\n');
    }
    if (m->n_kbd)
        g_string_append_printf(o, "keyboard.layout=%s\n", m->layout);
    for (int i = 0; i < m->n_usb; i++) {
        const UsbDev *d = &m->usb[i];
        g_string_append_printf(o, "usb.%s=%s|%s|%s|%s|%d mA|%s|%s|%s\n", d->port, d->name, d->type, d->link, d->number, d->ma, d->driver,
                               d->builtin ? "built-in" : "plugged in", d->asleep ? "asleep" : "awake");
    }
    if (m->n_usb_ctrl)
        g_string_append_printf(o, "usb.devices=%d\nusb.hubs=%d\nusb.controllers=%d\nusb.fastest=%s\n", m->n_usb_dev, m->n_usb_hub, m->n_usb_ctrl,
                               m->usb_fastest);
}

/* The sound: nothing is read here, the sound server tells by itself (sound.c). A test's machine answers
 * from a file. */
gboolean collect_sound(Model *m, const Config *c)
{
    static Sound s;
    memset(&s, 0, sizeof s);
    if (c->enabled[K_SOUND]) {
        if (root[0]) {
            char file[300];
            g_snprintf(file, sizeof file, "%s/sound.ini", root);
            sound_from_file(file, &s);
        } else {
            sound_start();
            if (!sound_read(&s))
                return FALSE;
        }
    }
    if (!memcmp(&s, &m->sound, sizeof s))
        return FALSE;
    m->sound = s;
    m->rev++;
    return TRUE;
}

void collect(Model *m, const Config *c, CollectMode mode, unsigned focus)
{
    gint64 now = g_get_monotonic_time();
    gboolean rates = mode != COLLECT_DETAIL_ONLY;
    if (mode == COLLECT_PANEL)
        focus = 0;
#define OPEN(kind) ((focus & FOCUS(kind)) != 0)
    gboolean top = OPEN(K_CPU) || OPEN(K_MEM);
    double dt = 0;
    if (rates) {
        dt = fixed_dt > 0 ? fixed_dt : m->t_prev ? (double)(now - m->t_prev) / USEC : 0;
        m->t_prev = now;
        m->tick++;
    }
    collect_merge(m, c);
    if (!top && m->proc_prev) { /* their card closed: forget the processes */
        g_hash_table_destroy(m->proc_prev);
        m->proc_prev = NULL;
        m->t_top = 0;
        m->n_top = 0;
    }
    if (!OPEN(K_DISK))
        m->t_smart = 0; /* the next time a disk's card opens, its health is asked at once */
    collect_cpu(m, rates, OPEN(K_CPU));
    if (rates)
        collect_mem(m);
    collect_sensors(m, c, now, rates);
    collect_gpu(m, c, now, dt, rates);
    /* the technical details: only while their card is open, at once when it opens, then now and then */
    if (!c->details)
        m->cpu.tech.n = m->mem.tech.n = 0;
    if (!OPEN(K_CPU) || !c->details)
        m->t_tech_cpu = 0;
    else if (due(&m->t_tech_cpu, c->details_every_s, now))
        tech_cpu(m);
    if (!OPEN(K_MEM) || !c->details)
        m->t_tech_mem = 0;
    else if (due(&m->t_tech_mem, c->details_every_s, now))
        tech_mem(m, c);
    if (!OPEN(K_GPU) || !c->details)
        m->t_tech_gpu = 0;
    else if (due(&m->t_tech_gpu, c->details_every_s, now))
        for (int i = 0; i < m->n_gpu; i++)
            tech_gpu(&m->gpu[i], c->acceleration);
    for (int i = 0; i < m->n_gpu && !c->details; i++)
        m->gpu[i].tech.n = 0;
    collect_disks(m, c, now, dt, rates, OPEN(K_DISK));
    collect_nets(m, c, dt, rates, OPEN(K_NET));
    /* the network disks: now and then, and at once when the network's card opens */
    static gboolean net_was_open;
    if (m->n_share && (due(&m->t_shares, c->shares_every_s, now) || (OPEN(K_NET) && !net_was_open)))
        want_shares = TRUE;
    net_was_open = OPEN(K_NET);
    if (OPEN(K_BAT) || due(&m->t_bat, c->battery_every_s, now))
        collect_batteries(m, rates);
    collect_bt(m, dt, rates, OPEN(K_BT));
    collect_sound(m, c);
    collect_peripherals(m, c, now, focus);
    /* the hardware rows of the disks, the networks and the radios: as for the processor, only while their card is open */
    if (!OPEN(K_DISK) || !c->details)
        m->t_tech_disk = 0;
    else if (due(&m->t_tech_disk, c->details_every_s, now))
        for (int i = 0; i < m->n_disk; i++)
            tech_disk(&m->disk[i]);
    if (!OPEN(K_NET) || !c->details)
        m->t_tech_net = 0;
    else if (due(&m->t_tech_net, c->details_every_s, now))
        for (int i = 0; i < m->n_net; i++)
            tech_net(&m->net[i]);
    if (!OPEN(K_BT) || !c->details)
        m->t_tech_bt = 0;
    else if (due(&m->t_tech_bt, c->details_every_s, now))
        for (int i = 0; i < m->n_bt; i++)
            tech_bt(&m->bt[i]);
    if (!c->details) {
        for (int i = 0; i < m->n_disk; i++)
            m->disk[i].tech.n = 0;
        for (int i = 0; i < m->n_net; i++)
            m->net[i].tech.n = 0;
        for (int i = 0; i < m->n_bt; i++)
            m->bt[i].tech.n = 0;
    }
    if (top)
        collect_top(m, c, now);
    collect_uses(m, c, now, focus);
#undef OPEN
    post(m);
    collect_merge(m, c); /* without a worker thread the job has run by now */
    m->rev++;
}

int model_count(const Model *m, Kind kind)
{
    switch (kind) {
    case K_GPU: return m->n_gpu;
    case K_DISK: return m->n_disk;
    case K_NET: return m->n_net;
    case K_BAT: return m->n_bat;
    case K_BT: return m->n_bt;
    case K_SOUND: return m->sound.present && (m->sound.n_out || m->sound.n_in) ? 1 : 0;
    case K_CAM: return m->n_cam > 0;
    case K_KBD: return m->n_kbd > 0;
    case K_PTR: return m->n_ptr > 0;
    case K_USB: return m->n_usb > 0;
    case K_SENS: return m->n_sens > 0 || m->main_temp > 0 ? 1 : 0;
    default: return 1;
    }
}

const char *model_id(const Model *m, Kind kind, int i)
{
    switch (kind) {
    case K_GPU: return m->gpu[i].id;
    case K_DISK: return m->disk[i].id;
    case K_NET: return m->net[i].id;
    case K_BAT: return m->bat[i].id;
    case K_BT: return m->bt[i].id;
    default: return KIND_NAMES[kind];
    }
}

int model_find(const Model *m, Kind kind, const char *id)
{
    for (int i = 0, n = model_count(m, kind); i < n; i++)
        if (!strcmp(model_id(m, kind, i), id))
            return i;
    return -1;
}

/* Shown on the panel and in the popup: its kind is on, it is not hidden, a network has a link
 * and a graphics card is awake. */
gboolean model_visible(const Model *m, const Config *c, Kind kind, int i)
{
    if (!c->enabled[kind] || i >= model_count(m, kind) || config_hidden(c, kind, model_id(m, kind, i)))
        return FALSE;
    if (kind == K_GPU)
        return !m->gpu[i].asleep || c->gpu_show_asleep;
    if (kind == K_BT)
        return m->bt[i].on || c->bt_show_off;
    if (kind == K_NET && m->net[i].software && !c->net_show_software)
        return FALSE;
    return kind != K_NET || m->net[i].up || c->net_show_inactive;
}

static void dump_sound(const Sound *s, GString *o)
{
    if (!s->present)
        return;
    g_string_append_printf(o, "sound.server=%s\nsound.volume=%d\nsound.muted=%d\n", s->server, s->volume, s->muted);
    for (int side = 0; side < 2; side++)
        for (int i = 0, n = side ? s->n_in : s->n_out; i < n; i++) {
            const SndDev *d = side ? &s->in[i] : &s->out[i];
            g_string_append_printf(o, "sound.%s.%d=%s|%d|%s|%s|%s|%s|%s\n", side ? "input" : "output", i, d->name, d->volume,
                                   d->muted ? "muted" : "on", d->running ? "in use" : "idle", d->port, d->form, d->codec);
        }
    for (int side = 0; side < 2; side++)
        for (int i = 0, n = side ? s->n_rec : s->n_play; i < n; i++) {
            const SndStream *t = side ? &s->rec[i] : &s->play[i];
            g_string_append_printf(o, "sound.%s.%d=%s|%s|%d|%s\n", side ? "recording" : "playing", i, t->app, t->media, t->volume,
                                   t->paused ? "paused" : "playing");
            if (t->proc[0])
                g_string_append_printf(o, "sound.%s.%d.process=%s|%s\n", side ? "recording" : "playing", i, t->proc,
                                       t->bluetooth ? "bluetooth" : "");
        }
}

/* One `name=value` per line: what the tests read and what `mystats --dump` prints. */
void model_dump(const Model *m, const Config *c, GString *o)
{
    const Cpu *u = &m->cpu;
    g_string_append_printf(o, "cpu.model=%s\ncpu.cores=%d\ncpu.total=%.1f\ncpu.user=%.1f\ncpu.sys=%.1f\ncpu.iowait=%.1f\n",
                           u->model, u->cores, u->total, u->user, u->sys, u->iowait);
    for (int i = 0; i < u->cores; i++)
        g_string_append_printf(o, "cpu.core%d=%.1f\n", i, u->core[i]);
    g_string_append_printf(o, "cpu.temp=%.1f\ncpu.mhz=%.0f\ncpu.mhz_max=%.0f\ncpu.load=%.2f %.2f %.2f\n", u->temp, u->mhz,
                           u->mhz_max, u->load[0], u->load[1], u->load[2]);
    g_string_append_printf(o, "memory.total=%" G_GUINT64_FORMAT "\nmemory.used=%" G_GUINT64_FORMAT "\nmemory.app=%" G_GUINT64_FORMAT
                           "\nmemory.cache=%" G_GUINT64_FORMAT "\nmemory.free=%" G_GUINT64_FORMAT "\nmemory.swap_total=%" G_GUINT64_FORMAT
                           "\nmemory.swap_used=%" G_GUINT64_FORMAT "\nmemory.pct=%.1f\n",
                           m->mem.total, m->mem.used, m->mem.app, m->mem.cache, m->mem.free, m->mem.swap_total, m->mem.swap_used,
                           m->mem.pct);
    for (int i = 0; i < m->n_gpu; i++) {
        const Gpu *g = &m->gpu[i];
        g_string_append_printf(o, "gpu.%s.name=%s\ngpu.%s.vendor=%s\ngpu.%s.driver=%s\ngpu.%s.asleep=%d\ngpu.%s.busy=%.1f\ngpu.%s.temp=%.1f\n",
                               g->id, g->name, g->id, g->vendor, g->id, g->driver, g->id, g->asleep, g->id, g->busy, g->id, g->temp);
    }
    for (int i = 0; i < m->n_disk; i++) {
        const Disk *d = &m->disk[i];
        g_string_append_printf(o, "disk.%s.model=%s\ndisk.%s.tag=%s\ndisk.%s.bus=%s\ndisk.%s.size=%" G_GUINT64_FORMAT
                               "\ndisk.%s.read_bps=%.0f\ndisk.%s.write_bps=%.0f\ndisk.%s.temp=%.1f\ndisk.%s.pct=%.1f\ndisk.%s.visible=%d\n",
                               d->id, d->model, d->id, d->tag, d->id, d->bus, d->id, d->size, d->id, d->read_bps, d->id, d->write_bps,
                               d->id, d->temp, d->id, d->pct, d->id, model_visible(m, c, K_DISK, i));
        if (d->smart.state != SMART_UNKNOWN)
            g_string_append_printf(o, "disk.%s.smart=%d bad=%" G_GINT64_FORMAT " hours=%.0f life=%d written=%.0f cycles=%d\n", d->id, d->smart.state,
                                   d->smart.bad, d->smart.hours, d->smart.life, d->smart.written, d->smart.cycles);
        for (int k = 0; k < d->n_mounts; k++)
            g_string_append_printf(o, "disk.%s.mount%d=%s %s %s\n", d->id, k, d->mounts[k].src, d->mounts[k].path, d->mounts[k].fs);
    }
    for (int i = 0; i < m->n_net; i++) {
        const Net *n = &m->net[i];
        g_string_append_printf(o, "network.%s.type=%s\nnetwork.%s.up=%d\nnetwork.%s.rx_bps=%.0f\nnetwork.%s.tx_bps=%.0f\nnetwork.%s.speed=%d\n"
                               "network.%s.quality=%d\nnetwork.%s.visible=%d\nnetwork.%s.software=%d\nnetwork.%s.model=%s\nnetwork.%s.signal_dbm=%d\n",
                               n->id, n->type, n->id, n->up, n->id, n->rx_bps, n->id, n->tx_bps, n->id, n->speed, n->id, n->quality,
                               n->id, model_visible(m, c, K_NET, i), n->id, n->software, n->id, n->model, n->id, n->signal_dbm);
    }
    for (int i = 0; i < m->n_bat; i++) {
        const Bat *b = &m->bat[i];
        g_string_append_printf(o, "battery.%s.pct=%.0f\nbattery.%s.status=%s\nbattery.%s.watts=%.2f\nbattery.%s.health=%.1f\n"
                               "battery.%s.hours=%.2f\nbattery.%s.wh_full=%.2f\nbattery.%s.wh_design=%.2f\nbattery.%s.mah_full=%.0f\n"
                               "battery.%s.mah_design=%.0f\nbattery.%s.cycles=%d\nbattery.%s.tech=%s\nbattery.%s.serial=%s\n",
                               b->id, b->pct, b->id, b->status, b->id, b->watts, b->id, b->health, b->id, b->hours, b->id, b->wh_full,
                               b->id, b->wh_design, b->id, b->mah_full, b->id, b->mah_design, b->id, b->cycles, b->id, b->tech,
                               b->id, b->serial);
    }
    g_string_append_printf(o, "battery.ac=%d\n", m->has_ac ? m->ac_online : -1);
    for (int i = 0; i < m->cpu.tech.n; i++)
        g_string_append_printf(o, "cpu.tech.%s.%s=%s\n", m->cpu.tech.f[i].section, m->cpu.tech.f[i].label, m->cpu.tech.f[i].value);
    for (int i = 0; i < m->mem.tech.n; i++)
        g_string_append_printf(o, "memory.tech.%s.%s=%s\n", m->mem.tech.f[i].section, m->mem.tech.f[i].label, m->mem.tech.f[i].value);
#define TECH_OF(word, list, count)                                                                                  \
    for (int j = 0; j < (count); j++)                                                                              \
        for (int i = 0; i < (list)[j].tech.n; i++)                                                                 \
            g_string_append_printf(o, word ".%s.tech.%s.%s=%s\n", (list)[j].id, (list)[j].tech.f[i].section,       \
                                   (list)[j].tech.f[i].label, (list)[j].tech.f[i].value)
    TECH_OF("disk", m->disk, m->n_disk);
    TECH_OF("network", m->net, m->n_net);
    TECH_OF("bluetooth", m->bt, m->n_bt);
    dump_sound(&m->sound, o);
    dump_peripherals(m, o);
#undef TECH_OF
    for (int j = 0; j < m->n_gpu; j++)
        for (int i = 0; i < m->gpu[j].tech.n; i++)
            g_string_append_printf(o, "gpu.%s.tech.%s.%s=%s\n", m->gpu[j].id, m->gpu[j].tech.f[i].section, m->gpu[j].tech.f[i].label,
                                   m->gpu[j].tech.f[i].value);
    for (int i = 0; i < m->n_periph; i++)
        g_string_append_printf(o, "battery.device%d=%s %.0f\n", i, m->periph[i].name, m->periph[i].pct);
    for (int i = 0; i < m->n_bt; i++)
        g_string_append_printf(o, "bluetooth.%s.on=%d\nbluetooth.%s.links=%d\nbluetooth.%s.visible=%d\nbluetooth.%s.rx_bps=%.0f\nbluetooth.%s.tx_bps=%.0f\nbluetooth.%s.model=%s\n", m->bt[i].id,
                               m->bt[i].on, m->bt[i].id, m->bt[i].links, m->bt[i].id, model_visible(m, c, K_BT, i), m->bt[i].id,
                               m->bt[i].rx_bps, m->bt[i].id, m->bt[i].tx_bps, m->bt[i].id, m->bt[i].model);
    for (int i = 0; i < m->n_bt; i++)
        for (int j = 0; j < m->bt[i].info.n_dev; j++) {
            const BtDev *d = &m->bt[i].info.dev[j];
            g_string_append_printf(o, "bluetooth.%s.device.%s=%s|%s|%s|%s|battery %d|%s|%s\n", m->bt[i].id, d->name,
                                   d->blocked ? "blocked" : d->connected ? "connected" : "not connected", d->type, d->profiles,
                                   d->audio, d->battery, d->track, d->low_energy ? "low energy" : "classic");
            if (d->has_signal)
                g_string_append_printf(o, "bluetooth.%s.device.%s.signal=%d\n", m->bt[i].id, d->name, d->signal);
        }
    for (int i = 0; i < m->n_share; i++) {
        const Share *s = &m->share[i];
        g_string_append_printf(o, "share.%d=%s %s %s %s answered=%d sized=%d\n", i, s->path, s->name, s->proto, s->server, s->ok,
                               s->total > 0 && s->used <= s->total);
    }
    g_string_append_printf(o, "sensors.main=%.1f\n", m->main_temp);
    for (int i = 0; i < m->n_sens; i++)
        g_string_append_printf(o, "sensors.%c.%s=%.1f\n", m->sens[i].unit, m->sens[i].name, m->sens[i].value);
    for (int i = 0; i < m->n_top; i++)
        if (m->top_mem[i].pid)
            g_string_append_printf(o, "top.memory%d=%s %" G_GUINT64_FORMAT "\n", i, m->top_mem[i].name, m->top_mem[i].rss);
    /* the processes that use a device most: name|what the device counts for it */
    for (int j = 0; j < m->n_gpu; j++)
        for (int i = 0; i < m->gpu[j].n_top; i++)
        {
            g_string_append_printf(o, "gpu.%s.top%d=%s|%.1f|%.0f|%s\n", m->gpu[j].id, i, m->gpu[j].top[i].name, m->gpu[j].top[i].a,
                                   m->gpu[j].top[i].b, m->gpu[j].top[i].mark ? "video" : "");
            if (m->gpu[j].top[i].note[0])
                g_string_append_printf(o, "gpu.%s.top%d.title=%s\n", m->gpu[j].id, i, m->gpu[j].top[i].note);
        }
    for (int j = 0; j < m->n_disk; j++)
        for (int i = 0; i < m->disk[j].n_top; i++)
            g_string_append_printf(o, "disk.%s.top%d=%s|%.0f|%.0f\n", m->disk[j].id, i, m->disk[j].top[i].name, m->disk[j].top[i].a,
                                   m->disk[j].top[i].b);
    for (int j = 0; j < m->n_net; j++)
        for (int i = 0; i < m->net[j].n_top; i++)
            g_string_append_printf(o, "network.%s.top%d=%s|%.0f|%.0f\n", m->net[j].id, i, m->net[j].top[i].name, m->net[j].top[i].a,
                                   m->net[j].top[i].b);
    for (int i = 0; i < m->n_top_bat; i++)
        g_string_append_printf(o, "battery.top%d=%s|%.2f\n", i, m->top_bat[i].name, m->top_bat[i].a);
}
