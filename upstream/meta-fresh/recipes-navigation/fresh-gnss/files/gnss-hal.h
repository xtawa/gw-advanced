/*
 * android.hardware.gnss@2.1 over hwbinder. Callbacks come on the GLib main loop.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef GNSS_HAL_H
#define GNSS_HAL_H

#include <glib.h>

#include "gnss-types.h"

typedef struct gnss_hal GnssHal;

struct gnss_hal_events {
    void (*ready)(void *user);   /* setup done, positioning runs */
    void (*stopped)(void *user);
    void (*error)(const char *what, void *user); /* a call failed or the HAL died */
    void (*position)(const struct gnss_location *l, void *user);
    void (*satellites)(const struct gnss_sv_2_1 *sv, unsigned n, void *user);
    void (*nmea)(gint64 time, const char *sentence, void *user);
    void (*engine)(int status, void *user);
    /* the HAL asks; answer with the inject calls */
    void (*need_time)(void *user);
    void (*need_location)(void *user);
};

/* NULL while the service is not registered */
GnssHal *gnss_hal_open(const char *dev, const struct gnss_hal_events *ev, void *user);
void gnss_hal_close(GnssHal *h);

/* setCallback, setPositionMode (standalone, 1 s), need_time(), need_location(),
 * start; cold: the receiver forgets all it knows instead of the injections.
 * Answers with ready() or error(). */
void gnss_hal_start(GnssHal *h, int cold);
void gnss_hal_stop(GnssHal *h);
void gnss_hal_inject_time(GnssHal *h, gint64 utc_ms, gint64 boottime_ms, gint32 uncertainty_ms);
void gnss_hal_inject_location(GnssHal *h, double lat, double lon, float acc);

#endif
