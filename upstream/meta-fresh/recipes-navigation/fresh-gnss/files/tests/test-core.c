/* Tests that need no bus and no binder. SPDX-License-Identifier: GPL-2.0-or-later */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "gnss-aid.h"
#include "gnss-fsm.h"
#include "nmea.h"

static int failed, checks;
#define CHECK(x) \
    (checks++, (x) ? (void)0 : (void)(failed++, printf("%s:%d: %s\n", __FILE__, __LINE__, #x)))
#define STEP(ev, st, act) \
    do { enum gnss_action a_ = gnss_fsm_event(&f, ev); CHECK(f.state == st); CHECK(a_ == act); } while (0)

static void run_to_fix(struct gnss_fsm *p)
{
    struct gnss_fsm f = *p;
    STEP(GNSS_EV_CLIENT, GNSS_STARTING, GNSS_DO_POWER_UP);
    STEP(GNSS_EV_HAL_UP, GNSS_SETUP, GNSS_DO_SETUP);
    STEP(GNSS_EV_SETUP_DONE, GNSS_SEARCHING, GNSS_DO_NOTHING);
    STEP(GNSS_EV_ALIVE, GNSS_SEARCHING, GNSS_DO_NOTHING);
    CHECK(f.timer_restart && f.timeout_s == 60);
    STEP(GNSS_EV_POSITION, GNSS_FIX, GNSS_DO_NOTHING);
    *p = f;
}

static void fsm(void)
{
    struct gnss_fsm f;
    int i;

    /* a session, with and without linger */
    gnss_fsm_init(&f, 0);
    STEP(GNSS_EV_POSITION, GNSS_OFF, GNSS_DO_NOTHING);
    STEP(GNSS_EV_NO_CLIENT, GNSS_OFF, GNSS_DO_NOTHING);
    run_to_fix(&f);
    STEP(GNSS_EV_CLIENT, GNSS_FIX, GNSS_DO_NOTHING); /* a second one */
    STEP(GNSS_EV_NO_CLIENT, GNSS_STOPPING, GNSS_DO_STOP);
    STEP(GNSS_EV_POSITION, GNSS_STOPPING, GNSS_DO_NOTHING);
    STEP(GNSS_EV_STOPPED, GNSS_POWERDOWN, GNSS_DO_POWER_DOWN);
    STEP(GNSS_EV_OFF_DONE, GNSS_OFF, GNSS_DO_NOTHING);
    CHECK(f.timeout_s == 0);
    gnss_fsm_init(&f, 30);
    run_to_fix(&f);
    STEP(GNSS_EV_NO_CLIENT, GNSS_STOPPING, GNSS_DO_STOP);
    STEP(GNSS_EV_STOPPED, GNSS_LINGER, GNSS_DO_NOTHING);
    CHECK(f.timeout_s == 30);
    STEP(GNSS_EV_CLIENT, GNSS_SETUP, GNSS_DO_SETUP);
    STEP(GNSS_EV_SETUP_DONE, GNSS_SEARCHING, GNSS_DO_NOTHING);
    STEP(GNSS_EV_NO_CLIENT, GNSS_STOPPING, GNSS_DO_STOP);
    STEP(GNSS_EV_CLIENT, GNSS_STOPPING, GNSS_DO_NOTHING);
    STEP(GNSS_EV_STOPPED, GNSS_SETUP, GNSS_DO_SETUP);
    STEP(GNSS_EV_NO_CLIENT, GNSS_POWERDOWN, GNSS_DO_POWER_DOWN);
    STEP(GNSS_EV_CLIENT, GNSS_POWERDOWN, GNSS_DO_NOTHING);
    STEP(GNSS_EV_OFF_DONE, GNSS_STARTING, GNSS_DO_POWER_UP);
    STEP(GNSS_EV_NO_CLIENT, GNSS_POWERDOWN, GNSS_DO_POWER_DOWN);
    STEP(GNSS_EV_OFF_DONE, GNSS_OFF, GNSS_DO_NOTHING);

    /* the HAL hangs in stop, linger runs out */
    run_to_fix(&f);
    STEP(GNSS_EV_NO_CLIENT, GNSS_STOPPING, GNSS_DO_STOP);
    STEP(GNSS_EV_TIMEOUT, GNSS_POWERDOWN, GNSS_DO_POWER_DOWN);
    STEP(GNSS_EV_OFF_DONE, GNSS_OFF, GNSS_DO_NOTHING);
    run_to_fix(&f);
    STEP(GNSS_EV_NO_CLIENT, GNSS_STOPPING, GNSS_DO_STOP);
    STEP(GNSS_EV_STOPPED, GNSS_LINGER, GNSS_DO_NOTHING);
    STEP(GNSS_EV_TIMEOUT, GNSS_POWERDOWN, GNSS_DO_POWER_DOWN);
    STEP(GNSS_EV_OFF_DONE, GNSS_OFF, GNSS_DO_NOTHING);

    /* the HAL dies in a ride: power off, then again; a fix clears the count */
    run_to_fix(&f);
    for (i = 0; i < 5; i++) {
        STEP(GNSS_EV_ERROR, GNSS_POWERDOWN, GNSS_DO_POWER_DOWN);
        STEP(GNSS_EV_ERROR, GNSS_POWERDOWN, GNSS_DO_NOTHING);
        STEP(GNSS_EV_OFF_DONE, GNSS_STARTING, GNSS_DO_POWER_UP);
        STEP(GNSS_EV_HAL_UP, GNSS_SETUP, GNSS_DO_SETUP);
        STEP(GNSS_EV_SETUP_DONE, GNSS_SEARCHING, GNSS_DO_NOTHING);
        STEP(GNSS_EV_POSITION, GNSS_FIX, GNSS_DO_NOTHING);
    }

    /* the chip never answers: three times, then off until a new client */
    gnss_fsm_init(&f, 30);
    STEP(GNSS_EV_CLIENT, GNSS_STARTING, GNSS_DO_POWER_UP);
    for (i = 1; i <= GNSS_MAX_FAILURES; i++) {
        STEP(GNSS_EV_HAL_UP, GNSS_SETUP, GNSS_DO_SETUP);
        STEP(GNSS_EV_SETUP_DONE, GNSS_SEARCHING, GNSS_DO_NOTHING);
        STEP(GNSS_EV_TIMEOUT, GNSS_POWERDOWN, GNSS_DO_POWER_DOWN);
        if (i < GNSS_MAX_FAILURES)
            STEP(GNSS_EV_OFF_DONE, GNSS_STARTING, GNSS_DO_POWER_UP);
        else
            STEP(GNSS_EV_OFF_DONE, GNSS_FAILED, GNSS_DO_NOTHING);
    }
    STEP(GNSS_EV_TIMEOUT, GNSS_FAILED, GNSS_DO_NOTHING);
    STEP(GNSS_EV_CLIENT, GNSS_STARTING, GNSS_DO_POWER_UP);
    CHECK(f.failures == 0);
    STEP(GNSS_EV_TIMEOUT, GNSS_POWERDOWN, GNSS_DO_POWER_DOWN);
    STEP(GNSS_EV_TIMEOUT, GNSS_FAILED, GNSS_DO_NOTHING); /* power does not go off */
    STEP(GNSS_EV_NO_CLIENT, GNSS_OFF, GNSS_DO_NOTHING);
}

/* Any order of events: power is off only when it was taken, on only for a client */
static void fsm_random(void)
{
    struct gnss_fsm f;
    long i;
    int powered = 0;

    srand(1);
    gnss_fsm_init(&f, 30);
    for (i = 0; i < 2000000; i++) {
        enum gnss_event ev = rand() % (GNSS_EV_TIMEOUT + 1);
        enum gnss_state old = f.state;
        enum gnss_action a = gnss_fsm_event(&f, ev);
        if (a == GNSS_DO_POWER_UP) {
            if (powered || !f.wanted)
                break;
            powered = 1;
        }
        if (a == GNSS_DO_POWER_DOWN) {
            if (!powered)
                break;
            powered = 0;
        }
        if (powered != (f.state >= GNSS_STARTING && f.state <= GNSS_LINGER))
            break;
        if (f.state != old && f.state != GNSS_OFF && f.state != GNSS_FAILED && !f.timeout_s)
            break; /* no state without a way out */
        if (!f.wanted && (f.state == GNSS_STARTING || f.state == GNSS_SEARCHING || f.state == GNSS_FIX ||
                          f.state == GNSS_FAILED))
            break;
    }
    CHECK(i == 2000000);
}

static void aid(void)
{
    char file[] = "/tmp/gnss-seed-XXXXXX";
    struct gnss_seed s = { 52.2296756, -21.0122287, 4.5, 1795000000000LL }, r;
    int fd = mkstemp(file);
    FILE *f;

    close(fd);
    CHECK(gnss_time_uncertainty(0, 1, 0) == -1);
    CHECK(gnss_time_uncertainty(1500000000000LL, 1, 0) == -1);
    CHECK(gnss_time_uncertainty(1795000000000LL, 0, 0) == 10000);
    CHECK(gnss_time_uncertainty(1795000000000LL, 1, 0) == 50);
    CHECK(gnss_time_uncertainty(1795000000000LL, 1, 200000) == 200);
    CHECK(gnss_time_uncertainty(1795000000000LL, 1, 16000000) == 10000);

    CHECK(!gnss_seed_save(file, &s) && !gnss_seed_load(file, &r));
    CHECK(fabs(r.lat - s.lat) < 1e-6 && fabs(r.lon - s.lon) < 1e-6 && r.time == s.time);
    CHECK(gnss_seed_accuracy(&s, s.time) > 1000 && gnss_seed_accuracy(&s, s.time) < 1010);
    CHECK(gnss_seed_accuracy(&s, s.time + 3600000) > 90000);
    CHECK(gnss_seed_accuracy(&s, s.time + 86400000) == 100000);
    CHECK(gnss_seed_accuracy(&s, s.time + 4 * 86400000LL) == -1);
    CHECK(gnss_seed_accuracy(&s, s.time - 1) == -1);
    s.lat = 91;
    CHECK(gnss_seed_accuracy(&s, s.time) == -1);
    f = fopen(file, "w");
    fputs("nan nan 1 2", f);
    fclose(f);
    CHECK(gnss_seed_load(file, &r));
    f = fopen(file, "w");
    fclose(f);
    CHECK(gnss_seed_load(file, &r));
    unlink(file);
    CHECK(gnss_seed_load(file, &r));
    CHECK(gnss_seed_save("/nonexistent/x", &s));
}

static void nmea(void)
{
    /* the example of the NMEA 0183 descriptions */
    static const char gga[] = "$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*47\r\n";
    struct nmea_gga g;

    CHECK(nmea_valid(gga));
    CHECK(!nmea_gga(gga, &g) && g.quality == 1 && g.satellites == 8);
    CHECK(fabs(g.altitude - 545.4) < 1e-9 && fabs(g.geoid - 46.9) < 1e-9 && fabs(g.hdop - 0.9) < 1e-9);
    CHECK(nmea_valid("$GPGSV,1,1,00"));
    CHECK(!nmea_valid("$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*48"));
    CHECK(!nmea_valid("$GPGGA*4"));
    CHECK(!nmea_valid("$GPGGA*"));
    CHECK(!nmea_valid(""));
    CHECK(!nmea_valid("GPGGA"));
    CHECK(!nmea_valid("$GP\x01GA"));
    CHECK(nmea_gga("$GPGGA,,,,,,0,,,,,,,,*66", &g));
    CHECK(nmea_gga("$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,,M,46.9,M,,", &g));
    CHECK(nmea_gga("$GPRMC,123519,A", &g));
    CHECK(nmea_gga("$GNGGA", &g));
    CHECK(nmea_gga("$", &g));
    CHECK(!nmea_gga("$GNGGA,1,2,N,3,E,1,12,0.5,-12.5,M,-3.5,M,,", &g) && g.altitude == -12.5 && g.geoid == -3.5);
    CHECK(nmea_gga("$GNGGA,1,2,N,3,E,1,12,0.5,nan,M,-3.5,M,,", &g));
}

int main(void)
{
    fsm();
    fsm_random();
    aid();
    nmea();
    printf("%d checks, %d failed\n", checks, failed);
    return !!failed;
}
