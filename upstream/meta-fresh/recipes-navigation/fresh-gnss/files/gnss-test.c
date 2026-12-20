/*
 * First test of the GNSS: satellites, time to first fix, NMEA to a file. Stops
 * the receiver at the end and on Ctrl-C.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <gio/gio.h>
#include <glib-unix.h>
#include <stdio.h>
#include <string.h>

#include "nmea.h"

#define BUS_NAME "org.fresh.Gnss"
#define BUS_PATH "/org/fresh/Gnss"

static struct {
    GMainLoop *loop;
    GDBusConnection *bus;
    FILE *nmea;
    char *nmea_file;
    gint64 start;
    double ttff;
    int duration, after_fix, positions, sentences, bad, result;
    gboolean cold, quiet, stopping;
    guint sats, used;
    char state[32];
} g = { .ttff = -1, .duration = 600, .result = 1 };

static double seconds(void)
{
    return (g_get_monotonic_time() - g.start) / 1e6;
}

static void stop(const char *why)
{
    if (g.stopping)
        return;
    g.stopping = TRUE;
    printf("%7.1f stop: %s\n", seconds(), why);
    g_dbus_connection_call(g.bus, BUS_NAME, BUS_PATH, BUS_NAME, "Stop", NULL, NULL, G_DBUS_CALL_FLAGS_NO_AUTO_START,
                           5000, NULL, NULL, NULL);
}

static gboolean stop_after(gpointer why)
{
    stop(why);
    return G_SOURCE_REMOVE;
}

static gboolean poll_off(gpointer p)
{
    static int polls;
    GVariant *r, *d;
    const char *s = "off", *err = "";

    (void)p;
    if (!g.stopping)
        return G_SOURCE_CONTINUE;
    r = g_dbus_connection_call_sync(g.bus, BUS_NAME, BUS_PATH, BUS_NAME, "GetState", NULL, G_VARIANT_TYPE("(a{sv})"),
                                    G_DBUS_CALL_FLAGS_NO_AUTO_START, 5000, NULL, NULL);
    d = r ? g_variant_get_child_value(r, 0) : NULL; /* no reply: the daemon is gone */
    if (d) {
        g_variant_lookup(d, "state", "&s", &s);
        g_variant_lookup(d, "error", "&s", &err);
    }
    if (strcmp(s, g.state))
        printf("%7.1f state: %s %s\n", seconds(), s, err);
    g_strlcpy(g.state, s, sizeof(g.state));
    if (!strcmp(s, "off") || !strcmp(s, "failed") || ++polls > 90)
        g_main_loop_quit(g.loop);
    g_clear_pointer(&d, g_variant_unref);
    g_clear_pointer(&r, g_variant_unref);
    return G_SOURCE_CONTINUE;
}

static void satellites(GVariant *args)
{
    static const char *const names[] = { "?", "GPS", "SBAS", "GLO", "QZSS", "BDS", "GAL", "IRNSS" };
    static gint64 last;
    GVariantIter *it;
    guchar c;
    gint16 id;
    double cn0, el, az, freq, best = 0;
    gboolean used, print = !g.quiet && g_get_monotonic_time() - last > 5 * G_USEC_PER_SEC;
    GString *list = g_string_new(NULL);

    g.sats = g.used = 0;
    g_variant_get(args, "(a(yndddd" "b))", &it);
    while (g_variant_iter_next(it, "(yndddd" "b)", &c, &id, &cn0, &el, &az, &freq, &used)) {
        g.sats++;
        g.used += used;
        best = MAX(best, cn0);
        g_string_append_printf(list, " %s%d:%.0f%s", names[c < G_N_ELEMENTS(names) ? c : 0], id, cn0, used ? "*" : "");
    }
    g_variant_iter_free(it);
    if (print) {
        last = g_get_monotonic_time();
        printf("%7.1f satellites: %u seen, %u used, best %.0f dBHz%s\n", seconds(), g.sats, g.used, best, list->str);
    }
    g_string_free(list, TRUE);
}

static void position(GVariant *args)
{
    GVariant *d = g_variant_get_child_value(args, 0);
    double lat = 0, lon = 0, alt = 0, speed = -1, acc = -1;
    const char *datum = "";

    g_variant_lookup(d, "latitude", "d", &lat);
    g_variant_lookup(d, "longitude", "d", &lon);
    if (g_variant_lookup(d, "altitude", "d", &alt))
        datum = " MSL";
    else if (g_variant_lookup(d, "altitude-ellipsoid", "d", &alt))
        datum = " WGS84";
    g_variant_lookup(d, "speed", "d", &speed);
    g_variant_lookup(d, "horizontal-accuracy", "d", &acc);
    g_variant_unref(d);
    g.positions++;
    if (g.ttff < 0) {
        g.ttff = seconds();
        g.result = 0;
        printf("%7.1f FIRST FIX after %.1f s\n", g.ttff, g.ttff);
        if (g.after_fix)
            g_timeout_add_seconds(g.after_fix, stop_after, "enough positions");
    }
    if (!g.quiet)
        printf("%7.1f position: %.6f %.6f +-%.1f m, altitude %.1f m%s, speed %.1f km/h, %u/%u satellites\n", seconds(),
               lat, lon, acc, alt, datum, speed < 0 ? 0 : speed * 3.6, g.used, g.sats);
}

static void on_signal(GDBusConnection *bus, const char *sender, const char *path, const char *iface, const char *name,
                      GVariant *args, gpointer user)
{
    (void)bus, (void)sender, (void)path, (void)iface, (void)user;
    if (!strcmp(name, "Satellites"))
        satellites(args);
    else if (!strcmp(name, "Position"))
        position(args);
    else if (!strcmp(name, "Nmea")) {
        const char *s;
        gint64 t;
        g_variant_get(args, "(x&s)", &t, &s);
        g.sentences++;
        g.bad += !nmea_valid(s);
        if (g.nmea)
            fprintf(g.nmea, "%s%s", s, g_str_has_suffix(s, "\n") ? "" : "\r\n");
    } else if (!strcmp(name, "StateChanged")) {
        const char *s, *err;
        g_variant_get(args, "(&s&s)", &s, &err);
        g_strlcpy(g.state, s, sizeof(g.state));
        printf("%7.1f state: %s %s\n", seconds(), s, err);
        if (!strcmp(s, "failed"))
            stop("the receiver does not work");
    }
    fflush(stdout);
}

static void daemon_left(GDBusConnection *bus, const char *name, gpointer user)
{
    (void)bus, (void)user;
    if (g.stopping)
        return;
    g.stopping = TRUE;
    printf("%7.1f %s left the bus\n", seconds(), name);
    g_main_loop_quit(g.loop);
}

static gboolean interrupted(gpointer p)
{
    (void)p;
    if (g.stopping) /* the daemon stops the receiver without us as well */
        g_main_loop_quit(g.loop);
    stop("interrupted");
    return G_SOURCE_CONTINUE;
}

int main(int argc, char **argv)
{
    gboolean session = FALSE;
    GOptionEntry options[] = {
        { "time", 't', 0, G_OPTION_ARG_INT, &g.duration, "Stop after this many seconds (600)", "S" },
        { "after-fix", 'a', 0, G_OPTION_ARG_INT, &g.after_fix, "Stop this many seconds after the first fix", "S" },
        { "nmea", 'n', 0, G_OPTION_ARG_FILENAME, &g.nmea_file, "NMEA to this file", "FILE" },
        { "cold", 'c', 0, G_OPTION_ARG_NONE, &g.cold, "Cold start: forget all aiding data", NULL },
        { "quiet", 'q', 0, G_OPTION_ARG_NONE, &g.quiet, "States and the first fix only", NULL },
        { "session", 0, 0, G_OPTION_ARG_NONE, &session, "Session bus, for tests", NULL },
        { NULL, 0, 0, 0, NULL, NULL, NULL },
    };
    GOptionContext *ctx = g_option_context_new("- test of the GNSS receiver");
    GVariantBuilder b;
    GVariant *r;
    GError *e = NULL;

    g_option_context_add_main_entries(ctx, options, NULL);
    if (!g_option_context_parse(ctx, &argc, &argv, &e)) {
        g_printerr("gnss-test: %s\n", e->message);
        return 2;
    }
    if (g.nmea_file && !(g.nmea = fopen(g.nmea_file, "we"))) {
        perror(g.nmea_file);
        return 2;
    }
    g.loop = g_main_loop_new(NULL, FALSE);
    g.start = g_get_monotonic_time();
    g.bus = g_bus_get_sync(session ? G_BUS_TYPE_SESSION : G_BUS_TYPE_SYSTEM, NULL, &e);
    if (!g.bus) {
        g_printerr("gnss-test: %s\n", e->message);
        return 2;
    }
    g_dbus_connection_signal_subscribe(g.bus, BUS_NAME, BUS_NAME, NULL, BUS_PATH, NULL, G_DBUS_SIGNAL_FLAGS_NONE,
                                       on_signal, NULL, NULL);
    g_variant_builder_init(&b, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&b, "{sv}", "nmea", g_variant_new_boolean(TRUE));
    g_variant_builder_add(&b, "{sv}", "cold", g_variant_new_boolean(g.cold));
    r = g_dbus_connection_call_sync(g.bus, BUS_NAME, BUS_PATH, BUS_NAME, "Start", g_variant_new("(a{sv})", &b), NULL,
                                    G_DBUS_CALL_FLAGS_NONE, 30000, NULL, &e);
    if (!r) {
        g_printerr("gnss-test: Start: %s\n", e->message);
        return 2;
    }
    g_variant_unref(r);
    g_bus_watch_name_on_connection(g.bus, BUS_NAME, 0, NULL, daemon_left, NULL, NULL);
    printf("%7.1f started%s\n", seconds(), g.cold ? " (cold)" : "");
    g_timeout_add_seconds(g.duration, stop_after, "time is up");
    g_timeout_add(1000, poll_off, NULL);
    g_unix_signal_add(SIGINT, interrupted, NULL);
    g_unix_signal_add(SIGTERM, interrupted, NULL);
    g_main_loop_run(g.loop);
    printf("%s, %d positions, %d NMEA sentences (%d broken), receiver %s\n",
           g.ttff < 0 ? "no fix" : "fix", g.positions, g.sentences, g.bad, g.state);
    if (g.ttff >= 0)
        printf("time to first fix: %.1f s\n", g.ttff);
    if (g.nmea && fclose(g.nmea))
        perror(g.nmea_file);
    return g.result;
}
