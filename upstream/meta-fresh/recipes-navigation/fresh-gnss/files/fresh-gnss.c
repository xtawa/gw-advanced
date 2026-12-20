/*
 * org.fresh.Gnss on the system bus: positions from the vendor's GNSS HAL, which
 * runs in the Android container only while somebody asks for them.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <fcntl.h>
#include <gio/gio.h>
#include <glib-unix.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/timex.h>
#include <time.h>
#include <unistd.h>

#include "gnss-aid.h"
#include "gnss-fsm.h"
#include "gnss-hal.h"
#include "nmea.h"

#define BUS_NAME "org.fresh.Gnss"
#define BUS_PATH "/org/fresh/Gnss"
#define WAKELOCK "fresh-gnss"
#define IDLE_EXIT_S 10
#define SEED_INTERVAL_MS 60000

static const char interface_xml[] =
    "<node><interface name='" BUS_NAME "'>"
    /* options: nmea (b) sends the Nmea signal, cold (b) forgets all aiding data.
     * Positions go to the caller until Stop or until it leaves the bus. */
    "<method name='Start'><arg type='a{sv}' direction='in'/></method>"
    "<method name='Stop'/>"
    "<method name='GetState'><arg type='a{sv}' direction='out'/></method>"
    "<signal name='StateChanged'><arg type='s'/><arg type='s'/></signal>"
    "<signal name='Position'><arg type='a{sv}'/></signal>"
    /* constellation, id, C/N0 dBHz, elevation, azimuth, frequency Hz, used */
    "<signal name='Satellites'><arg type='a(yndddd" "b)'/></signal>"
    "<signal name='Nmea'><arg type='x'/><arg type='s'/></signal>"
    "</interface></node>";

struct client {
    char *name;
    guint watch;
    gboolean nmea;
};

static struct {
    GMainLoop *loop;
    GDBusConnection *bus;
    GHashTable *clients; /* name -> struct client */
    struct gnss_fsm fsm;
    GnssHal *hal;
    guint timer, poll, idle_exit;
    char *android, *hal_dev, *seed_file; /* command line */
    gboolean cold;         /* the next session starts cold */
    gboolean cold_session; /* and gets no aiding when the HAL asks for it either */
    gboolean quitting, suspend;
    char error[128];
    struct gnss_seed seed;
    gboolean have_seed, seed_dirty;
    gint64 seed_saved;
    gint64 started;       /* monotonic, us */
    double ttff;          /* s, -1 before the first fix */
    double geoid;         /* m, NAN if unknown */
    guint sats, used;
    gboolean android_busy;
    char *android_next;
} g = { .ttff = -1, .geoid = NAN };

static void event(enum gnss_event ev);

/* ---- clients ---------------------------------------------------------- */

/* Positions are private: to each client that asked, not to the whole bus */
static void emit(const char *signal, GVariant *args, gboolean nmea_only)
{
    GHashTableIter it;
    struct client *c;

    g_variant_ref_sink(args);
    g_hash_table_iter_init(&it, g.clients);
    while (g_hash_table_iter_next(&it, NULL, (gpointer *)&c))
        if (!nmea_only || c->nmea)
            g_dbus_connection_emit_signal(g.bus, c->name, BUS_PATH, BUS_NAME, signal, args, NULL);
    g_variant_unref(args);
}

static void client_free(gpointer p)
{
    struct client *c = p;
    g_bus_unwatch_name(c->watch);
    g_free(c->name);
    g_free(c);
}

static void client_remove(const char *name)
{
    if (g_hash_table_remove(g.clients, name) && !g_hash_table_size(g.clients))
        event(GNSS_EV_NO_CLIENT);
}

static void client_gone(GDBusConnection *bus, const char *name, gpointer user)
{
    (void)bus, (void)user;
    g_message("%s left", name);
    client_remove(name);
}

static void client_add(const char *name, GVariant *options)
{
    struct client *c = g_hash_table_lookup(g.clients, name);
    gboolean cold = FALSE;

    if (!c) {
        c = g_new0(struct client, 1);
        c->name = g_strdup(name);
        c->watch = g_bus_watch_name_on_connection(g.bus, name, 0, NULL, client_gone, NULL, NULL);
        g_hash_table_insert(g.clients, c->name, c);
    }
    g_variant_lookup(options, "nmea", "b", &c->nmea);
    g_variant_lookup(options, "cold", "b", &cold);
    g.cold |= cold;
    event(GNSS_EV_CLIENT);
}

/* ---- wake lock -------------------------------------------------------- */

/* Without it a suspend could catch the core with power and nobody to take it.
 * With --suspend the watch may sleep between two reports: the kernel wakes it
 * for each and keeps it up for half a second. */
static void wakelock_update(void)
{
    static gboolean held;
    enum gnss_state s = g.fsm.state;
    gboolean want = s != GNSS_OFF && s != GNSS_FAILED && !(g.suspend && (s == GNSS_SEARCHING || s == GNSS_FIX));
    const char *file = want ? "/sys/power/wake_lock" : "/sys/power/wake_unlock";
    int fd;

    if (want == held)
        return;
    held = want;
    fd = open(file, O_WRONLY | O_CLOEXEC);
    if (fd < 0 || write(fd, WAKELOCK, strlen(WAKELOCK)) < 0)
        g_warning("%s: %s", file, g_strerror(errno));
    if (fd >= 0)
        close(fd);
}

/* ---- Android's side --------------------------------------------------- */

static void android_run(const char *verb);

static void android_done(GObject *o, GAsyncResult *res, gpointer verb)
{
    GError *e = NULL;
    gboolean ok = g_subprocess_wait_check_finish(G_SUBPROCESS(o), res, &e);
    char *queued = g.android_next;

    g.android_busy = FALSE;
    g.android_next = NULL;
    if (!ok)
        g_warning("%s %s: %s", g.android, (const char *)verb, e->message);
    g_clear_error(&e);
    g_object_unref(o);
    if (queued) { /* the state has moved on */
        android_run(queued);
        return;
    }
    if (!strcmp(verb, "stop")) {
        if (ok)
            event(GNSS_EV_OFF_DONE);
        else
            g_strlcpy(g.error, "the GNSS core did not go off", sizeof(g.error));
    } else if (!ok) {
        g_strlcpy(g.error, "gpsd or the HAL did not start", sizeof(g.error));
        event(GNSS_EV_ERROR);
    }
}

static void android_run(const char *verb)
{
    GError *e = NULL;
    GSubprocess *p;

    if (g.android_busy) {
        g.android_next = (char *)verb;
        return;
    }
    p = g_subprocess_new(G_SUBPROCESS_FLAGS_NONE, &e, g.android, verb, NULL);
    if (!p) {
        g_warning("%s: %s", g.android, e->message);
        g_clear_error(&e);
        return; /* the state's timeout deals with it */
    }
    g.android_busy = TRUE;
    g_subprocess_wait_check_async(p, NULL, android_done, (gpointer)verb);
}

/* ---- HAL -------------------------------------------------------------- */

static gint64 utc_ms(void)
{
    return g_get_real_time() / 1000;
}

static void need_time(void *user)
{
    struct timex tx = { 0 };
    struct timespec boot;
    int r = adjtimex(&tx), unc;
    gint64 now = utc_ms();

    (void)user;
    unc = gnss_time_uncertainty(now, r >= 0 && r != TIME_ERROR && !(tx.status & STA_UNSYNC), tx.maxerror);
    if (!g.hal || g.cold_session || unc < 0)
        return;
    clock_gettime(CLOCK_BOOTTIME, &boot);
    g_message("time for the receiver: +-%d ms", unc);
    gnss_hal_inject_time(g.hal, now, boot.tv_sec * 1000LL + boot.tv_nsec / 1000000, unc);
}

static void need_location(void *user)
{
    float acc = g.have_seed ? gnss_seed_accuracy(&g.seed, utc_ms()) : -1;

    (void)user;
    if (!g.hal || g.cold_session || acc < 0)
        return;
    g_message("last position for the receiver: +-%.0f m", acc);
    gnss_hal_inject_location(g.hal, g.seed.lat, g.seed.lon, acc);
}

static void seed_save(void)
{
    if (!g.seed_dirty)
        return;
    if (gnss_seed_save(g.seed_file, &g.seed))
        g_warning("%s: %s", g.seed_file, g_strerror(errno));
    g.seed_dirty = FALSE;
    g.seed_saved = utc_ms();
}

static void hal_ready(void *user)
{
    (void)user;
    event(GNSS_EV_SETUP_DONE);
}

static void hal_stopped(void *user)
{
    (void)user;
    event(GNSS_EV_STOPPED);
}

static gboolean error_idle(gpointer p)
{
    (void)p;
    event(GNSS_EV_ERROR);
    return G_SOURCE_REMOVE;
}

/* Comes out of the HAL's own call, so the event waits until that is left */
static void hal_error(const char *what, void *user)
{
    (void)user;
    g_warning("%s", what);
    g_strlcpy(g.error, what, sizeof(g.error));
    g_idle_add(error_idle, NULL);
}

static void hal_position(const struct gnss_location *l, void *user)
{
    GVariantBuilder b;

    (void)user;
    if (!(l->flags & GNSS_HAS_LAT_LONG) || !isfinite(l->lat) || !isfinite(l->lon))
        return;
    if (g.fsm.state != GNSS_SEARCHING && g.fsm.state != GNSS_FIX)
        return;
    if (g.ttff < 0)
        g.ttff = (g_get_monotonic_time() - g.started) / 1e6;
    g.seed = (struct gnss_seed){ l->lat, l->lon, l->flags & GNSS_HAS_H_ACC ? l->h_acc : 100, utc_ms() };
    g.have_seed = g.seed_dirty = TRUE;
    if (g.seed.time - g.seed_saved >= SEED_INTERVAL_MS)
        seed_save();

    g_variant_builder_init(&b, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&b, "{sv}", "time", g_variant_new_int64(l->time));
    g_variant_builder_add(&b, "{sv}", "latitude", g_variant_new_double(l->lat));
    g_variant_builder_add(&b, "{sv}", "longitude", g_variant_new_double(l->lon));
    if (l->flags & GNSS_HAS_ALTITUDE) {
        g_variant_builder_add(&b, "{sv}", "altitude-ellipsoid", g_variant_new_double(l->alt));
        if (!isnan(g.geoid))
            g_variant_builder_add(&b, "{sv}", "altitude", g_variant_new_double(l->alt - g.geoid));
    }
    if (l->flags & GNSS_HAS_SPEED)
        g_variant_builder_add(&b, "{sv}", "speed", g_variant_new_double(l->speed));
    if (l->flags & GNSS_HAS_BEARING)
        g_variant_builder_add(&b, "{sv}", "bearing", g_variant_new_double(l->bearing));
    if (l->flags & GNSS_HAS_H_ACC)
        g_variant_builder_add(&b, "{sv}", "horizontal-accuracy", g_variant_new_double(l->h_acc));
    if (l->flags & GNSS_HAS_V_ACC)
        g_variant_builder_add(&b, "{sv}", "vertical-accuracy", g_variant_new_double(l->v_acc));
    if (l->flags & GNSS_HAS_S_ACC)
        g_variant_builder_add(&b, "{sv}", "speed-accuracy", g_variant_new_double(l->s_acc));
    if (l->flags & GNSS_HAS_B_ACC)
        g_variant_builder_add(&b, "{sv}", "bearing-accuracy", g_variant_new_double(l->b_acc));
    emit("Position", g_variant_new("(a{sv})", &b), FALSE);
    event(GNSS_EV_POSITION);
}

static void hal_satellites(const struct gnss_sv_2_1 *sv, unsigned n, void *user)
{
    GVariantBuilder b;
    unsigned i;

    (void)user;
    g.sats = n;
    g.used = 0;
    g_variant_builder_init(&b, G_VARIANT_TYPE("a(yndddd" "b)"));
    for (i = 0; i < n; i++) {
        const struct gnss_sv *s = &sv[i].v2_0.v1_0;
        gboolean used = !!(s->flags & GNSS_SV_USED_IN_FIX);
        g.used += used;
        g_variant_builder_add(&b, "(yndddd" "b)", sv[i].v2_0.constellation, s->svid, s->cn0, s->elevation,
                              s->azimuth, s->flags & GNSS_SV_HAS_FREQUENCY ? s->frequency : 0.0, used);
    }
    emit("Satellites", g_variant_new("(a(yndddd" "b))", &b), FALSE);
    event(GNSS_EV_ALIVE);
}

static void hal_nmea(gint64 time, const char *s, void *user)
{
    struct nmea_gga gga;

    (void)user;
    if (!nmea_gga(s, &gga))
        g.geoid = gga.geoid;
    if (g_utf8_validate(s, -1, NULL))
        emit("Nmea", g_variant_new("(xs)", time, s), TRUE);
    event(GNSS_EV_ALIVE);
}

static void hal_engine(int status, void *user)
{
    (void)user;
    g_debug("engine status %d", status);
}

static const struct gnss_hal_events hal_events = {
    .ready = hal_ready,
    .stopped = hal_stopped,
    .error = hal_error,
    .position = hal_position,
    .satellites = hal_satellites,
    .nmea = hal_nmea,
    .engine = hal_engine,
    .need_time = need_time,
    .need_location = need_location,
};

static gboolean hal_poll(gpointer p)
{
    (void)p;
    g.hal = g.android_busy ? NULL : gnss_hal_open(g.hal_dev, &hal_events, NULL);
    if (!g.hal)
        return G_SOURCE_CONTINUE;
    g.poll = 0;
    event(GNSS_EV_HAL_UP);
    return G_SOURCE_REMOVE;
}

/* ---- states ----------------------------------------------------------- */

static gboolean timeout(gpointer p)
{
    (void)p;
    g.timer = 0;
    if (g.fsm.state != GNSS_LINGER) {
        g_snprintf(g.error, sizeof(g.error), "nothing happened in state %s", gnss_state_name(g.fsm.state));
        g_warning("%s", g.error);
    }
    event(GNSS_EV_TIMEOUT);
    return G_SOURCE_REMOVE;
}

static gboolean idle_exit(gpointer p)
{
    (void)p;
    g.idle_exit = 0;
    g_main_loop_quit(g.loop);
    return G_SOURCE_REMOVE;
}

static void event(enum gnss_event ev)
{
    enum gnss_state old = g.fsm.state;
    enum gnss_action a = gnss_fsm_event(&g.fsm, ev);

    if (g.fsm.timer_restart) {
        g_clear_handle_id(&g.timer, g_source_remove);
        if (g.fsm.timeout_s)
            g.timer = g_timeout_add_seconds(g.fsm.timeout_s, timeout, NULL);
    }
    wakelock_update();
    if (old != g.fsm.state) {
        const char *error = g.fsm.state == GNSS_FAILED ? g.error : "";
        g_message("%s -> %s", gnss_state_name(old), gnss_state_name(g.fsm.state));
        emit("StateChanged", g_variant_new("(ss)", gnss_state_name(g.fsm.state), error), FALSE);
    }
    switch (a) {
    case GNSS_DO_NOTHING:
        break;
    case GNSS_DO_POWER_UP:
        g.error[0] = 0;
        android_run("start");
        g.poll = g_timeout_add(500, hal_poll, NULL);
        break;
    case GNSS_DO_SETUP:
        g.started = g_get_monotonic_time();
        g.ttff = -1;
        g.sats = g.used = 0;
        g.cold_session = g.cold;
        g.cold = FALSE;
        gnss_hal_start(g.hal, g.cold_session);
        break;
    case GNSS_DO_STOP:
        seed_save();
        gnss_hal_stop(g.hal);
        break;
    case GNSS_DO_POWER_DOWN:
        seed_save();
        g_clear_handle_id(&g.poll, g_source_remove);
        g_clear_pointer(&g.hal, gnss_hal_close);
        android_run("stop");
        break;
    }
    if (g.fsm.state == GNSS_OFF || g.fsm.state == GNSS_FAILED) {
        if (g.quitting)
            g_main_loop_quit(g.loop);
        else if (g.fsm.state == GNSS_OFF && !g.idle_exit)
            g.idle_exit = g_timeout_add_seconds(IDLE_EXIT_S, idle_exit, NULL);
    } else
        g_clear_handle_id(&g.idle_exit, g_source_remove);
}

/* ---- D-Bus ------------------------------------------------------------ */

static GVariant *state(void)
{
    GVariantBuilder b;

    g_variant_builder_init(&b, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&b, "{sv}", "state", g_variant_new_string(gnss_state_name(g.fsm.state)));
    g_variant_builder_add(&b, "{sv}", "error", g_variant_new_string(g.error));
    g_variant_builder_add(&b, "{sv}", "clients", g_variant_new_uint32(g_hash_table_size(g.clients)));
    g_variant_builder_add(&b, "{sv}", "satellites", g_variant_new_uint32(g.sats));
    g_variant_builder_add(&b, "{sv}", "used", g_variant_new_uint32(g.used));
    if (g.ttff >= 0)
        g_variant_builder_add(&b, "{sv}", "time-to-first-fix", g_variant_new_double(g.ttff));
    return g_variant_new("(a{sv})", &b);
}

static void method(GDBusConnection *bus, const char *sender, const char *path, const char *iface, const char *name,
                   GVariant *args, GDBusMethodInvocation *inv, gpointer user)
{
    (void)bus, (void)path, (void)iface, (void)user;
    if (!strcmp(name, "Start")) {
        GVariant *options = g_variant_get_child_value(args, 0);
        g_dbus_method_invocation_return_value(inv, NULL);
        client_add(sender, options);
        g_variant_unref(options);
    } else if (!strcmp(name, "Stop")) {
        g_dbus_method_invocation_return_value(inv, NULL);
        client_remove(sender);
    } else
        g_dbus_method_invocation_return_value(inv, state());
}

static void name_lost(GDBusConnection *bus, const char *name, gpointer user)
{
    (void)bus, (void)user;
    g_warning("no bus name %s", name);
    g_main_loop_quit(g.loop);
}

static gboolean quit(gpointer p)
{
    (void)p;
    g.quitting = TRUE;
    g_hash_table_remove_all(g.clients);
    g.fsm.linger_s = 0;
    if (g.fsm.state == GNSS_OFF || g.fsm.state == GNSS_FAILED)
        g_main_loop_quit(g.loop);
    else
        event(g.fsm.state == GNSS_LINGER ? GNSS_EV_TIMEOUT : GNSS_EV_NO_CLIENT);
    return G_SOURCE_CONTINUE;
}

int main(int argc, char **argv)
{
    static const GDBusInterfaceVTable vtable = { .method_call = method };
    int linger = 30;
    gboolean session = FALSE, debug = FALSE;
    GOptionEntry options[] = {
        { "linger", 0, 0, G_OPTION_ARG_INT, &linger, "Keep gpsd for a quick restart (default 30)", "SECONDS" },
        { "android", 0, 0, G_OPTION_ARG_FILENAME, &g.android, "Program that starts and stops gpsd and the HAL", "FILE" },
        { "device", 0, 0, G_OPTION_ARG_FILENAME, &g.hal_dev, "hwbinder device", "FILE" },
        { "seed", 0, 0, G_OPTION_ARG_FILENAME, &g.seed_file, "Last position", "FILE" },
        { "suspend", 0, 0, G_OPTION_ARG_NONE, &g.suspend, "No wake lock while positions arrive", NULL },
        { "session", 0, 0, G_OPTION_ARG_NONE, &session, "Session bus, for tests", NULL },
        { "debug", 0, 0, G_OPTION_ARG_NONE, &debug, "More messages", NULL },
        { NULL, 0, 0, 0, NULL, NULL, NULL },
    };
    GOptionContext *ctx = g_option_context_new(NULL);
    GError *e = NULL;
    GDBusNodeInfo *node;

    g_option_context_add_main_entries(ctx, options, NULL);
    if (!g_option_context_parse(ctx, &argc, &argv, &e)) {
        g_printerr("fresh-gnss: %s\n", e->message);
        return 2;
    }
    if (debug)
        g_log_writer_default_set_debug_domains((const char *const[]){ "all", NULL });
    if (!g.android)
        g.android = "/usr/libexec/fresh-gnss/android";
    if (!g.hal_dev)
        g.hal_dev = "/dev/hwbinder";
    if (!g.seed_file)
        g.seed_file = "/var/lib/fresh-gnss/last-fix";
    g.have_seed = !gnss_seed_load(g.seed_file, &g.seed);
    g.clients = g_hash_table_new_full(g_str_hash, g_str_equal, NULL, client_free);
    g.loop = g_main_loop_new(NULL, FALSE);
    gnss_fsm_init(&g.fsm, MAX(linger, 0));

    g.bus = g_bus_get_sync(session ? G_BUS_TYPE_SESSION : G_BUS_TYPE_SYSTEM, NULL, &e);
    node = g_dbus_node_info_new_for_xml(interface_xml, NULL);
    if (!g.bus || !g_dbus_connection_register_object(g.bus, BUS_PATH, node->interfaces[0], &vtable, NULL, NULL, &e)) {
        g_printerr("fresh-gnss: %s\n", e->message);
        return 1;
    }
    g_bus_own_name_on_connection(g.bus, BUS_NAME, G_BUS_NAME_OWNER_FLAGS_DO_NOT_QUEUE, NULL, name_lost, NULL, NULL);
    g.idle_exit = g_timeout_add_seconds(IDLE_EXIT_S, idle_exit, NULL);
    g_unix_signal_add(SIGTERM, quit, NULL);
    g_unix_signal_add(SIGINT, quit, NULL);
    g_main_loop_run(g.loop);
    seed_save();
    g_dbus_connection_flush_sync(g.bus, NULL, NULL);
    return 0;
}
