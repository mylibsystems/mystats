/* MyStats: the sound system. PipeWire (through its PulseAudio door) or PulseAudio itself tells what plays where:
 * the outputs and inputs with their volume, the programs playing and recording. Nothing is polled: the sound
 * server is asked once, and tells by itself when anything changes (a volume key, a new stream, headphones plugged
 * in); its answers arrive on a thread of their own and the painting thread only copies the newest. A server that
 * is not there, or goes away, costs nothing: the widget leaves the panel until it is back. */
#include "sound.h"
#include <pulse/pulseaudio.h>
#include <string.h>

/* ------------------------------------------------------------------ in words */

void sound_form(char *out, gsize n, int rate, int bits, int channels, gboolean is_float)
{
    char many[24];
    g_snprintf(many, sizeof many, "%d channels", channels);
    if (rate <= 0) {
        out[0] = '\0';
        return;
    }
    g_snprintf(out, n, "%g kHz, %d-bit%s, %s", rate / 1000.0, bits, is_float ? " float" : "",
               channels == 1 ? "mono" : channels == 2 ? "stereo" : many);
}

/* The Bluetooth audio codec as the sound server names it, as people write it. */
const char *sound_codec(const char *id)
{
    static const struct { const char *id, *name; } C[] = {
        {"sbc", "SBC"}, {"sbc_xq", "SBC XQ"}, {"aac", "AAC"}, {"aac_eld", "AAC-ELD"}, {"aptx", "aptX"}, {"aptx_hd", "aptX HD"},
        {"aptx_ll", "aptX Low Latency"}, {"aptx_ll_duplex", "aptX Low Latency"}, {"faststream", "FastStream"},
        {"faststream_duplex", "FastStream"}, {"ldac", "LDAC"}, {"lc3", "LC3"}, {"lc3plus_hr", "LC3plus"}, {"opus_05", "Opus"},
        {"opus_g", "Opus"}, {"msbc", "mSBC"}, {"cvsd", "CVSD"}, {"lc3_swb", "LC3-SWB"}, {"lc3_a127", "LC3"}};
    if (!id || !id[0])
        return "";
    for (guint i = 0; i < G_N_ELEMENTS(C); i++)
        if (!g_ascii_strcasecmp(id, C[i].id))
            return C[i].name;
    return id;
}

/* The one in use first, then as the server listed them. */
static void default_first(SndDev *d, int n)
{
    for (int i = 1; i < n; i++)
        if (d[i].is_default && !d[0].is_default) {
            SndDev mine = d[i];
            memmove(d + 1, d, sizeof *d * (size_t)i);
            d[0] = mine;
        }
}

static void sum_up(Sound *s)
{
    default_first(s->out, s->n_out);
    default_first(s->in, s->n_in);
    s->present = TRUE;
    s->volume = s->n_out ? s->out[0].volume : 0;
    s->muted = s->n_out ? s->out[0].muted : FALSE;
}

/* ------------------------------------------------------------------ tests: the server's answers as a file */

gboolean sound_from_file(const char *file, Sound *s)
{
    GKeyFile *kf = g_key_file_new();
    memset(s, 0, sizeof *s);
    if (!g_key_file_load_from_file(kf, file, G_KEY_FILE_NONE, NULL)) {
        g_key_file_free(kf);
        return FALSE;
    }
    gsize n = 0;
    char **groups = g_key_file_get_groups(kf, &n);
#define TEXT(key, out) G_STMT_START { char *v = g_key_file_get_string(kf, groups[g], key, NULL); if (v) g_strlcpy(out, v, sizeof out); g_free(v); } G_STMT_END
#define NUM(key) g_key_file_get_integer(kf, groups[g], key, NULL)
#define FLAG(key) g_key_file_get_boolean(kf, groups[g], key, NULL)
    for (gsize g = 0; g < n; g++) {
        gboolean out = g_str_has_prefix(groups[g], "output"), in = g_str_has_prefix(groups[g], "input");
        gboolean play = g_str_has_prefix(groups[g], "playing"), rec = g_str_has_prefix(groups[g], "recording");
        if (!strcmp(groups[g], "server")) {
            TEXT("name", s->server);
        } else if ((out && s->n_out < MAX_SND_DEV) || (in && s->n_in < MAX_SND_DEV)) {
            SndDev *d = out ? &s->out[s->n_out++] : &s->in[s->n_in++];
            char codec[32] = "";
            TEXT("name", d->name);
            TEXT("port", d->port);
            TEXT("codec", codec);
            g_strlcpy(d->codec, sound_codec(codec), sizeof d->codec);
            d->volume = NUM("volume");
            d->muted = FLAG("muted");
            d->is_default = FLAG("default");
            d->running = FLAG("running");
            d->bluetooth = FLAG("bluetooth");
            sound_form(d->form, sizeof d->form, NUM("rate"), NUM("bits"), NUM("channels"), FLAG("float"));
        } else if ((play && s->n_play < MAX_SND_STREAM) || (rec && s->n_rec < MAX_SND_STREAM)) {
            SndStream *t = play ? &s->play[s->n_play++] : &s->rec[s->n_rec++];
            TEXT("app", t->app);
            TEXT("media", t->media);
            t->volume = g_key_file_has_key(kf, groups[g], "volume", NULL) ? NUM("volume") : -1;
            t->muted = FLAG("muted");
            t->paused = FLAG("paused");
            TEXT("process", t->proc);
            t->bluetooth = FLAG("bluetooth");
        }
    }
#undef TEXT
#undef NUM
#undef FLAG
    g_strfreev(groups);
    g_key_file_free(kf);
    sum_up(s);
    return TRUE;
}

/* ------------------------------------------------------------------ the sound server */

static pa_threaded_mainloop *loop;
static pa_context *ctx;
static GMutex lock;
static GCond told;
static Sound pub;       /* the newest whole answer, under the lock */
static gboolean have;   /* the server has answered at least once (or is known to be gone) */
static gint64 failed_at; /* the connection broke then; 0 = it holds */
/* the server's thread only */
static Sound build;
static char def_sink[200], def_source[200];
static int pending;
static gboolean refreshing, again;

static void (*notify_fn)(gpointer);
static gpointer notify_data;
static gint notify_queued;

static void refresh(void);

/* On the painting thread: the sound changed, once for however many changes came together. */
static gboolean notify_idle(gpointer unused)
{
    g_atomic_int_set(&notify_queued, 0);
    if (notify_fn)
        notify_fn(notify_data);
    return G_SOURCE_REMOVE;
}

void sound_notify(void (*fn)(gpointer), gpointer data)
{
    notify_data = data;
    notify_fn = fn;
}

static int percent(const pa_cvolume *v)
{
    return (int)((double)pa_cvolume_avg(v) * 100 / PA_VOLUME_NORM + 0.5);
}

static void publish(gboolean present)
{
    if (present)
        sum_up(&build);
    else
        memset(&build, 0, sizeof build);
    g_mutex_lock(&lock);
    pub = build;
    have = TRUE;
    g_cond_broadcast(&told);
    g_mutex_unlock(&lock);
    if (notify_fn && g_atomic_int_compare_and_exchange(&notify_queued, 0, 1))
        g_idle_add(notify_idle, NULL);
}

static void one_done(void)
{
    if (--pending > 0)
        return;
    publish(TRUE);
    refreshing = FALSE;
    if (again) {
        again = FALSE;
        refresh();
    }
}

static void device(SndDev *d, const char *description, const pa_cvolume *volume, int mute, gboolean running, gboolean is_default,
                   const char *port, const pa_sample_spec *spec, pa_proplist *props)
{
    const char *api = pa_proplist_gets(props, "device.api");
    memset(d, 0, sizeof *d);
    g_strlcpy(d->name, description ? description : "", sizeof d->name);
    g_strlcpy(d->port, port ? port : "", sizeof d->port);
    g_strlcpy(d->codec, sound_codec(pa_proplist_gets(props, "api.bluez5.codec")), sizeof d->codec);
    d->volume = percent(volume);
    d->muted = mute != 0;
    d->running = running;
    d->is_default = is_default;
    d->bluetooth = api && !strcmp(api, "bluez5");
    sound_form(d->form, sizeof d->form, (int)spec->rate, (int)pa_sample_size_of_format(spec->format) * 8, spec->channels,
               spec->format == PA_SAMPLE_FLOAT32LE || spec->format == PA_SAMPLE_FLOAT32BE);
}

static void sink_cb(pa_context *c, const pa_sink_info *i, int eol, void *unused)
{
    if (eol || !i) {
        one_done();
        return;
    }
    if (build.n_out < MAX_SND_DEV) {
        device(&build.out[build.n_out++], i->description, &i->volume, i->mute, i->state == PA_SINK_RUNNING,
               i->name && !strcmp(i->name, def_sink), i->active_port ? i->active_port->description : NULL, &i->sample_spec, i->proplist);
        build.out[build.n_out - 1].index = i->index;
    }
}

static void source_cb(pa_context *c, const pa_source_info *i, int eol, void *unused)
{
    if (eol || !i) {
        one_done();
        return;
    }
    if (i->monitor_of_sink != PA_INVALID_INDEX) /* what an output plays, heard back: not a microphone */
        return;
    if (build.n_in < MAX_SND_DEV) {
        device(&build.in[build.n_in++], i->description, &i->volume, i->mute, i->state == PA_SOURCE_RUNNING,
               i->name && !strcmp(i->name, def_source), i->active_port ? i->active_port->description : NULL, &i->sample_spec, i->proplist);
        build.in[build.n_in - 1].index = i->index;
    }
}

static void stream(SndStream *t, const char *name, pa_proplist *props, const pa_cvolume *volume, gboolean has_volume, int mute, int corked)
{
    const char *app = pa_proplist_gets(props, "application.name"), *media = pa_proplist_gets(props, "media.name");
    memset(t, 0, sizeof *t);
    g_strlcpy(t->app, app ? app : name ? name : "", sizeof t->app);
    if (!media)
        media = name;
    if (media && strcmp(media, t->app))
        g_strlcpy(t->media, media, sizeof t->media);
    t->volume = has_volume ? percent(volume) : -1;
    t->muted = mute != 0;
    t->paused = corked != 0;
    const char *binary = pa_proplist_gets(props, "application.process.binary");
    g_strlcpy(t->proc, binary ? binary : "", sizeof t->proc);
}

/* The device with this number is a Bluetooth one. */
static gboolean on_bluetooth(const SndDev *list, int n, guint32 index)
{
    for (int i = 0; i < n; i++)
        if (list[i].index == index)
            return list[i].bluetooth;
    return FALSE;
}

static void playing_cb(pa_context *c, const pa_sink_input_info *i, int eol, void *unused)
{
    if (eol || !i) {
        one_done();
        return;
    }
    if (build.n_play < MAX_SND_STREAM) {
        stream(&build.play[build.n_play++], i->name, i->proplist, &i->volume, i->has_volume, i->mute, i->corked);
        build.play[build.n_play - 1].bluetooth = on_bluetooth(build.out, build.n_out, i->sink);
    }
}

static void recording_cb(pa_context *c, const pa_source_output_info *i, int eol, void *unused)
{
    if (eol || !i) {
        one_done();
        return;
    }
    const char *media = pa_proplist_gets(i->proplist, "media.name"), *id = pa_proplist_gets(i->proplist, "application.id");
    /* a volume mixer watching the level is not somebody recording */
    if ((media && !strcmp(media, "Peak detect")) || (id && strstr(id, "pavucontrol")))
        return;
    if (build.n_rec < MAX_SND_STREAM) {
        stream(&build.rec[build.n_rec++], i->name, i->proplist, &i->volume, i->has_volume, i->mute, i->corked);
        build.rec[build.n_rec - 1].bluetooth = on_bluetooth(build.in, build.n_in, i->source);
    }
}

static void unref(pa_operation *o)
{
    if (o)
        pa_operation_unref(o);
    else
        one_done(); /* a question that could not be sent has no answer to wait for */
}

static void server_cb(pa_context *c, const pa_server_info *i, void *unused)
{
    if (!i) {
        refreshing = FALSE;
        return;
    }
    /* "PulseAudio (on PipeWire 1.6.2)" is PipeWire answering in PulseAudio's place */
    const char *on = i->server_name ? strstr(i->server_name, "(on ") : NULL;
    if (on) {
        g_strlcpy(build.server, on + 4, sizeof build.server);
        build.server[strcspn(build.server, ")")] = '\0';
    } else {
        g_snprintf(build.server, sizeof build.server, "%s %s", i->server_name ? i->server_name : "", i->server_version ? i->server_version : "");
    }
    g_strlcpy(def_sink, i->default_sink_name ? i->default_sink_name : "", sizeof def_sink);
    g_strlcpy(def_source, i->default_source_name ? i->default_source_name : "", sizeof def_source);
    pending = 4;
    unref(pa_context_get_sink_info_list(c, sink_cb, NULL));
    unref(pa_context_get_source_info_list(c, source_cb, NULL));
    unref(pa_context_get_sink_input_info_list(c, playing_cb, NULL));
    unref(pa_context_get_source_output_info_list(c, recording_cb, NULL));
}

static void refresh(void)
{
    refreshing = TRUE;
    memset(&build, 0, sizeof build);
    pa_operation *o = pa_context_get_server_info(ctx, server_cb, NULL);
    if (o)
        pa_operation_unref(o);
    else
        refreshing = FALSE;
}

static void news_cb(pa_context *c, pa_subscription_event_type_t what, uint32_t index, void *unused)
{
    if (refreshing)
        again = TRUE;
    else
        refresh();
}

static void state_cb(pa_context *c, void *unused)
{
    switch (pa_context_get_state(c)) {
    case PA_CONTEXT_READY: {
        pa_context_set_subscribe_callback(c, news_cb, NULL);
        pa_operation *o = pa_context_subscribe(c, PA_SUBSCRIPTION_MASK_SINK | PA_SUBSCRIPTION_MASK_SOURCE | PA_SUBSCRIPTION_MASK_SINK_INPUT |
                                                      PA_SUBSCRIPTION_MASK_SOURCE_OUTPUT | PA_SUBSCRIPTION_MASK_SERVER, NULL, NULL);
        if (o)
            pa_operation_unref(o);
        refreshing = again = FALSE;
        refresh();
        break;
    }
    case PA_CONTEXT_FAILED:
    case PA_CONTEXT_TERMINATED:
        refreshing = again = FALSE;
        publish(FALSE);
        g_mutex_lock(&lock);
        failed_at = g_get_monotonic_time();
        g_mutex_unlock(&lock);
        break;
    default:
        break;
    }
}

/* With the server's thread held. Starts no server: one that is not up is asked for again later. */
static void connect_now(void)
{
    ctx = pa_context_new(pa_threaded_mainloop_get_api(loop), "MyStats");
    if (!ctx)
        return;
    pa_context_set_state_callback(ctx, state_cb, NULL);
    if (pa_context_connect(ctx, NULL, PA_CONTEXT_NOAUTOSPAWN, NULL) < 0) {
        g_mutex_lock(&lock);
        failed_at = g_get_monotonic_time();
        have = TRUE;
        g_mutex_unlock(&lock);
    }
}

#define RETRY_US (5 * G_USEC_PER_SEC)
void sound_start(void)
{
    if (!loop) {
        loop = pa_threaded_mainloop_new();
        if (!loop || pa_threaded_mainloop_start(loop) < 0) {
            g_mutex_lock(&lock);
            have = TRUE; /* no sound library to speak of: there is no sound widget */
            g_mutex_unlock(&lock);
            return;
        }
        pa_threaded_mainloop_lock(loop);
        connect_now();
        pa_threaded_mainloop_unlock(loop);
        return;
    }
    g_mutex_lock(&lock);
    gboolean retry = failed_at && g_get_monotonic_time() - failed_at > RETRY_US;
    if (retry)
        failed_at = 0;
    g_mutex_unlock(&lock);
    if (retry) { /* the server went away (it was restarted): ask for it again, now and then */
        pa_threaded_mainloop_lock(loop);
        if (ctx) {
            pa_context_set_state_callback(ctx, NULL, NULL);
            pa_context_disconnect(ctx);
            pa_context_unref(ctx);
        }
        connect_now();
        pa_threaded_mainloop_unlock(loop);
    }
}

gboolean sound_read(Sound *out)
{
    g_mutex_lock(&lock);
    gboolean ok = have;
    if (ok)
        *out = pub;
    g_mutex_unlock(&lock);
    return ok;
}

void sound_wait(int ms)
{
    gint64 until = g_get_monotonic_time() + (gint64)ms * 1000;
    g_mutex_lock(&lock);
    while (!have && g_cond_wait_until(&told, &lock, until))
        ;
    g_mutex_unlock(&lock);
}
