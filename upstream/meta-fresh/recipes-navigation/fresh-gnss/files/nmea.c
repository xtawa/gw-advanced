/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "nmea.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

int nmea_valid(const char *s)
{
    unsigned char sum = 0;
    if (*s++ != '$')
        return 0;
    for (; *s && *s != '*' && *s != '\r' && *s != '\n'; s++) {
        if (!isprint((unsigned char)*s))
            return 0;
        sum ^= *s;
    }
    if (*s != '*')
        return 1;
    if (!isxdigit((unsigned char)s[1]) || !isxdigit((unsigned char)s[2]))
        return 0;
    if (strtoul((char[]){ s[1], s[2], 0 }, NULL, 16) != sum)
        return 0;
    return s[3] == 0 || s[3] == '\r' || s[3] == '\n';
}

static int field(const char *s, int n, double *v)
{
    char buf[32], *end;
    size_t len;
    while (n--) {
        s = strchr(s, ',');
        if (!s++)
            return -1;
    }
    len = strcspn(s, ",*\r\n");
    if (!len || len >= sizeof(buf))
        return -1;
    memcpy(buf, s, len);
    buf[len] = 0;
    *v = strtod(buf, &end);
    return *end || !isfinite(*v) ? -1 : 0;
}

int nmea_gga(const char *s, struct nmea_gga *g)
{
    double quality, sats, hdop = 0, geoid;
    if (!nmea_valid(s) || strlen(s) < 6 || strncmp(s + 3, "GGA", 3))
        return -1;
    if (field(s, 6, &quality) || quality < 1 || quality > 8 || field(s, 9, &g->altitude) ||
        field(s, 11, &geoid))
        return -1;
    if (field(s, 7, &sats) || sats < 0 || sats > 200)
        sats = 0;
    field(s, 8, &hdop);
    g->quality = (int)quality;
    g->satellites = (int)sats;
    g->hdop = hdop;
    g->geoid = geoid;
    return 0;
}
