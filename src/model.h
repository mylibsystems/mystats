/* MyStats: what is measured. One Model holds every device of the computer and its history;
 * collect.c fills it from /proc and /sys, draw.c paints it. Nothing here knows GTK. */
#ifndef MYSTATS_MODEL_H
#define MYSTATS_MODEL_H
#include <glib.h>

#define HIST_MAX 240
#define MAX_CORES 128
#define MAX_GPUS 4
#define MAX_DISKS 16
#define MAX_MOUNTS 4
#define MAX_NETS 16
#define MAX_BATS 2
#define MAX_PERIPH 8
#define MAX_SENSORS 64
#define MAX_TOP 10
#define MAX_SHARES 8
#define MAX_BT 2
#define MAX_BTDEV 12
#define MAX_SND_DEV 6
#define MAX_SND_STREAM 8
#define MAX_CAMS 4
#define MAX_INPUTS 16
#define MAX_USB 16
#define MAX_PLAYERS 6

typedef enum { K_CPU, K_GPU, K_MEM, K_DISK, K_NET, K_BAT, K_SENS, K_BT, K_SOUND, K_CAM, K_KBD, K_PTR, K_USB, K_COUNT } Kind;
extern const char *const KIND_NAMES[K_COUNT]; /* cpu gpu memory disk network battery sensors bluetooth sound camera keyboard pointer usb */

/* A ring of the newest HIST_MAX samples. */
typedef struct {
    float v[HIST_MAX];
    int n, head;
} Hist;

static inline void hist_push(Hist *h, double v)
{
    h->v[h->head] = (float)v;
    h->head = (h->head + 1) % HIST_MAX;
    if (h->n < HIST_MAX)
        h->n++;
}

/* k = 0 is the newest sample. */
static inline double hist_at(const Hist *h, int k)
{
    return k < h->n ? h->v[(h->head - 1 - k + 2 * HIST_MAX) % HIST_MAX] : 0;
}

/* The technical details of a device: what the system knows of the part, in rows under section titles. */
#define MAX_FACTS 40
typedef struct {
    char section[20], label[28], value[60];
    signed char tone; /* 0 plain, 1 good, -1 bad, 2 dim */
} Fact;

typedef struct {
    Fact f[MAX_FACTS];
    int n;
} Facts;

/* A process that uses a device now, and how much: what `a` and `b` count is the device's (collect_uses). */
typedef struct {
    int pid;
    char name[32];
    double a, b;
    gboolean mark;
    char note[72]; /* what it plays, when it tells: the title */
} Use;

typedef struct {
    char model[96];
    int cores;
    double total, user, sys, iowait; /* percent of all cores */
    double core[MAX_CORES];          /* percent of each core */
    double mhz, mhz_max;             /* average now, the highest the CPU reaches; 0 = unknown */
    double temp;                     /* °C, < 0 = unknown */
    double load[3], uptime;
    Hist h_total, h_sys;
    guint64 p_tot[MAX_CORES + 1], p_idle[MAX_CORES + 1], p_user, p_sys, p_iow;
    Facts tech;
} Cpu;

typedef struct {
    guint64 total, used, app, cache, free, swap_total, swap_used, zram_orig, zram_used;
    double pct;
    Hist h_used;
    Facts tech;
} Mem;

typedef struct {
    char id[16], name[96], driver[24], vendor[12];
    gboolean asleep, seen, primed;
    double busy, temp, mhz, mhz_max; /* < 0 = unknown */
    guint64 vram_used, vram_total, p_rc6;
    Hist h_busy;
    Facts tech;
    Use top[MAX_TOP]; /* a: percent of the card's time, b: bytes of its memory, mark: it decodes video on it */
    int n_top;
    gboolean top_timed; /* the driver tells each process's time on the card; without it `a` says nothing */
} Gpu;

typedef struct {
    char path[200], fs[16], src[40];
    guint64 total, used;
} Mount;

typedef enum { SMART_UNKNOWN, SMART_NONE, SMART_GOOD, SMART_WORN, SMART_FAILING } Smart;

/* What a disk says of its own health; WORN = healthy by its own word, with bad sectors. */
typedef struct {
    Smart state;
    gint64 bad;
    int attrs;
    double hours, temp;
    double written; /* bytes written in its whole life; 0 = not told */
    int life;       /* percent of its life left, a solid-state disk's wear; < 0 = not told */
    int cycles;     /* times it was switched on; 0 = not told */
    char test[24];
} SmartInfo;

typedef struct {
    char id[32], model[64], label[40], tag[10], bus[8];
    Facts tech;
    gboolean removable, rotational, seen, primed;
    guint64 size, p_rd, p_wr, p_ticks, rd_total, wr_total, fs_total, fs_used;
    double read_bps, write_bps, util, temp, pct; /* temp, pct < 0 = unknown */
    Mount mounts[MAX_MOUNTS];
    int n_mounts;
    SmartInfo smart;
    Hist h_read, h_write;
    Use top[MAX_TOP]; /* a: bytes a second now, read and written; b: bytes in all since the card opened */
    int n_top;
} Disk;

typedef struct {
    char id[24], type[10]; /* ethernet wifi vpn usb other */
    char model[72];        /* the adapter, as the hardware list names it; empty = not known */
    Facts tech;
    gboolean up, seen, primed;
    gboolean software; /* a VPN or a tunnel: no hardware, so no item of its own; shown on the card of the network in use */
    guint64 p_rx, p_tx, rx_total, tx_total;
    double rx_bps, tx_bps, freq_ghz, bitrate_mbps;
    int speed, mtu, signal_dbm, quality; /* speed in Mb/s, quality in percent; <= 0 = unknown */
    char duplex[8], mac[20], ip4[48], ip6[64], ssid[36], state[12];
    Hist h_rx, h_tx;
    Use top[MAX_TOP]; /* a: bytes a second now, both ways; b: bytes in all, of its open connections and since the card opened */
    int n_top;
} Net;

typedef struct {
    char id[24], status[20], model[48];
    gboolean seen;
    double pct, watts, volts, health, hours, wh_now, wh_full, wh_design; /* hours < 0 = unknown */
    double volts_design, amps, mah_now, mah_full, mah_design;            /* 0 = not told */
    int cycles;                                                          /* 0 = the battery does not count them */
    char tech[16], level[16], serial[40];
    Hist h_pct;
} Bat;

typedef struct {
    char name[56], status[16];
    double pct;
} Periph;

typedef struct {
    char path[160], pm[160], name[56], chip[24], dev[32];
    char unit; /* 'C' temperature, 'R' fan */
    gboolean slow;
    double value; /* < 0 = not read */
} Sensor;

typedef struct {
    char name[56];
    gboolean connected;
    int battery;       /* percent, < 0 = not told */
    char type[24];     /* what it is: Headphones, Keyboard, Phone ...; "" = it does not tell */
    char address[20];
    char profiles[60]; /* what it can do over Bluetooth: A2DP, HFP, HID ... */
    char audio[56];    /* its audio link now: the codec, whether it plays, its volume; "" = none */
    char track[60];    /* what it plays, as it tells */
    gboolean paired, trusted, blocked, low_energy, has_signal;
    int signal;        /* dBm, when has_signal */
} BtDev;

/* What the Bluetooth service tells of a radio. */
typedef struct {
    char name[64], address[20];
    gboolean discovering, pairable, discoverable;
    int version; /* of the radio's protocol, as the service numbers it; 0 = not told */
    BtDev dev[MAX_BTDEV];
    int n_dev;
} BtInfo;

typedef struct {
    char id[16], model[72]; /* model: the radio, as the hardware list names it */
    Facts tech;
    gboolean on, seen;
    int links; /* connections the radio holds now */
    gboolean primed, counted; /* counted: the radio told its byte counters */
    guint64 p_rx, p_tx, rx_total, tx_total;
    double rx_bps, tx_bps;
    Hist h_rx, h_tx;
    BtInfo info;
} Bt;

/* A disk of another computer, mounted over the network (NFS, Samba, sshfs). */
typedef struct {
    char path[200], name[48], server[64], proto[8];
    guint64 total, used;
    gboolean known, ok; /* known: its server was asked; ok: and answered */
} Share;

/* An output (speakers, headphones) or an input (a microphone) of the sound system. */
typedef struct {
    char name[72], port[40], form[40], codec[24]; /* form: 48 kHz, 16-bit, stereo; codec: of a Bluetooth one */
    int volume; /* percent */
    gboolean muted, is_default, running, bluetooth;
    guint index; /* the server's number of it */
} SndDev;

/* A program that plays or records now. */
typedef struct {
    char app[40], media[64];
    int volume; /* percent, < 0 = not told */
    gboolean muted, paused;
    char proc[32];      /* the process behind it, as it names itself; "" = not told */
    gboolean bluetooth; /* it plays through, or records from, a Bluetooth device */
} SndStream;

/* The sound system, as its server (PipeWire, PulseAudio) tells it. The device in use is the first of its list. */
typedef struct {
    gboolean present; /* a sound server answers */
    char server[48];
    int volume; /* of the output in use */
    gboolean muted;
    SndDev out[MAX_SND_DEV], in[MAX_SND_DEV];
    int n_out, n_in;
    SndStream play[MAX_SND_STREAM], rec[MAX_SND_STREAM];
    int n_play, n_rec;
} Sound;

/* A camera, built in or plugged in. */
typedef struct {
    char name[64], node[16], where[12], number[12], driver[20], link[28]; /* node: video0; number: maker:part */
    char best[20], formats[32];                                          /* its largest picture and its formats, once asked */
    gboolean in_use, use_known, asked;
} Cam;

/* A keyboard, a pointing device (mouse, touchpad, trackball, tablet, game controller) or a set of buttons. */
typedef enum { IN_KEYBOARD, IN_POINTER, IN_BUTTON } InKind;
typedef struct {
    char name[56], type[20], link[16], number[12], state[8]; /* state: of a lid, Open or Closed */
    InKind kind;
    int input;                      /* N of /sys/class/input/inputN, < 0 = not told */
    int buttons, fingers, battery;  /* battery: percent, < 0 = none */
    gboolean wheel, clickpad, has_leds, caps, num;
} InDev;

/* A device on a USB bus. */
typedef struct {
    char port[16], name[64], type[24], link[28], number[12], driver[20];
    int ma; /* the current it may draw */
    gboolean asleep, builtin, hub;
} UsbDev;

typedef struct {
    int pid;
    char name[32];
    double cpu;
    guint64 rss;
} Proc;

/* A media player (a browser is one while it plays), as it tells the desktop of itself. */
typedef struct {
    int pid;
    char title[72];
    gboolean playing;
} Player;

typedef struct {
    Cpu cpu;
    Mem mem;
    Gpu gpu[MAX_GPUS];
    int n_gpu;
    Disk disk[MAX_DISKS];
    int n_disk;
    Net net[MAX_NETS];
    int n_net;
    Bat bat[MAX_BATS];
    int n_bat;
    Periph periph[MAX_PERIPH];
    int n_periph;
    gboolean has_ac, ac_online;
    Bt bt[MAX_BT];
    int n_bt;
    Sound sound;
    Cam cam[MAX_CAMS];
    int n_cam;
    gboolean filming; /* a camera is in use */
    InDev in[MAX_INPUTS];
    int n_in, n_kbd, n_ptr, first_kbd, first_ptr; /* first_*: where the first of its kind is in `in` */
    gboolean caps;   /* Caps Lock is on, on any keyboard */
    char layout[24]; /* the keyboard layouts: us,ua */
    UsbDev usb[MAX_USB];
    int n_usb, n_usb_dev, n_usb_hub, n_usb_ctrl; /* listed; devices, hubs and controllers in all */
    char usb_fastest[28];
    Share share[MAX_SHARES];
    int n_share;
    Sensor sens[MAX_SENSORS];
    int n_sens;
    double main_temp; /* the sensor the panel shows, < 0 = none */
    Hist h_temp;
    Proc top_cpu[MAX_TOP], top_mem[MAX_TOP];
    int n_top;
    Use top_bat[MAX_TOP]; /* a: watts of the battery's draw put down to it (an estimate; < 0 on mains), b: its share of the processes' work, percent */
    int n_top_bat;
    gint64 t_use;
    Player player[MAX_PLAYERS];
    int n_player;
    GHashTable *proc_prev;
    gint64 t_prev, t_sens, t_scan, t_mounts, t_bat, t_dtemp, t_gpu, t_top, t_smart, t_shares, t_tech_cpu, t_tech_mem, t_tech_gpu, t_tech_disk, t_tech_net, t_tech_bt, t_periph;
    guint64 tick;
    guint64 rev; /* goes up whenever the model changes: what was laid out for one rev holds for it */
} Model;

#endif
