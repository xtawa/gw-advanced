/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "gnss-aid.h"

#include <math.h>
#include <stdio.h>
#include <unistd.h>

#define BUILD_FLOOR_MS 1767225600000LL /* 2026-01-01 */
#define CEILING_MS 4102444800000LL     /* 2100-01-01 */
#define UNSYNCED_MS 10000              /* the RTC alone */

int gnss_time_uncertainty(int64_t utc_ms, int synced, long maxerror_us)
{
    long ms = maxerror_us / 1000;
    if (utc_ms < BUILD_FLOOR_MS || utc_ms > CEILING_MS)
        return -1;
    if (!synced)
        return UNSYNCED_MS;
    return ms < 50 ? 50 : ms > UNSYNCED_MS ? UNSYNCED_MS : (int)ms;
}

/* 1 km plus 25 m for every second since the fix, 100 km at most: the wearer may
 * have travelled. After three days it may be anywhere. */
float gnss_seed_accuracy(const struct gnss_seed *s, int64_t now_ms)
{
    int64_t age_ms = now_ms - s->time;
    if (age_ms < 0 || age_ms > 3 * 86400000LL || !(fabs(s->lat) <= 90) || !(fabs(s->lon) <= 180) || !(s->acc >= 0))
        return -1;
    return fmin(1000 + s->acc + age_ms / 1000.0 * 25, 100000);
}

int gnss_seed_load(const char *file, struct gnss_seed *s)
{
    long long t;
    FILE *f = fopen(file, "re");
    int n;
    if (!f)
        return -1;
    n = fscanf(f, "%lf %lf %f %lld", &s->lat, &s->lon, &s->acc, &t);
    fclose(f);
    if (n != 4 || !isfinite(s->lat) || !isfinite(s->lon) || !isfinite(s->acc))
        return -1;
    s->time = t;
    return 0;
}

int gnss_seed_save(const char *file, const struct gnss_seed *s)
{
    char tmp[256];
    FILE *f;
    int bad;
    if (snprintf(tmp, sizeof(tmp), "%s.new", file) >= (int)sizeof(tmp) || !(f = fopen(tmp, "we")))
        return -1;
    bad = fprintf(f, "%.7f %.7f %.1f %lld\n", s->lat, s->lon, s->acc, (long long)s->time) < 0;
    if (fclose(f) || bad || rename(tmp, file)) {
        unlink(tmp);
        return -1;
    }
    return 0;
}
