/*
 * What can be given to the receiver without a server: the time and the last
 * position.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef GNSS_AID_H
#define GNSS_AID_H

#include <stdint.h>

struct gnss_seed {
    double lat, lon;
    float acc;
    int64_t time; /* UTC, ms */
};

/* Uncertainty of the system clock in ms, -1 if it cannot be right.
 * synced and maxerror_us as in adjtimex(2). */
int gnss_time_uncertainty(int64_t utc_ms, int synced, long maxerror_us);

/* Accuracy in m to claim for a seed now, -1 if it is of no use */
float gnss_seed_accuracy(const struct gnss_seed *s, int64_t now_ms);

int gnss_seed_load(const char *file, struct gnss_seed *s);
int gnss_seed_save(const char *file, const struct gnss_seed *s);

#endif
