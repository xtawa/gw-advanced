/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NMEA_H
#define NMEA_H

/* A sentence with a right checksum, or no checksum at all */
int nmea_valid(const char *s);

struct nmea_gga {
    int quality, satellites;
    double hdop;
    double altitude;  /* m above mean sea level */
    double geoid;     /* m, geoid above the ellipsoid */
};

/* 0 for a valid GGA with a fix and an altitude */
int nmea_gga(const char *s, struct nmea_gga *g);

#endif
