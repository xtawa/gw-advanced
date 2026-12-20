/*
 * When the GNSS core has power: from the first client until the last one is
 * gone. Pure logic; fresh-gnss.c carries out the actions.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef GNSS_FSM_H
#define GNSS_FSM_H

enum gnss_state {
    GNSS_OFF,        /* no Android process, no power */
    GNSS_STARTING,   /* gpsd and the HAL are starting */
    GNSS_SETUP,      /* callback, mode, aiding, start */
    GNSS_SEARCHING,  /* running, no fix */
    GNSS_FIX,        /* running, positions arrive */
    GNSS_STOPPING,   /* stop was sent to the HAL */
    GNSS_LINGER,     /* stopped; gpsd stays for a quick restart */
    GNSS_POWERDOWN,  /* stopping the processes and the core */
    GNSS_FAILED,     /* gave up; the next new client tries again */
};

enum gnss_event {
    GNSS_EV_CLIENT,     /* a client came */
    GNSS_EV_NO_CLIENT,  /* the last client is gone */
    GNSS_EV_HAL_UP,     /* the processes run and the HAL is there */
    GNSS_EV_SETUP_DONE,
    GNSS_EV_POSITION,
    GNSS_EV_ALIVE,      /* satellites or NMEA from the HAL */
    GNSS_EV_STOPPED,    /* the HAL answered stop */
    GNSS_EV_OFF_DONE,   /* the processes are gone, the core has no power */
    GNSS_EV_ERROR,      /* a call failed or the HAL died */
    GNSS_EV_TIMEOUT,
};

enum gnss_action {
    GNSS_DO_NOTHING,
    GNSS_DO_POWER_UP,
    GNSS_DO_SETUP,
    GNSS_DO_STOP,
    GNSS_DO_POWER_DOWN,
};

struct gnss_fsm {
    enum gnss_state state;
    int wanted;          /* there are clients */
    int failures;        /* in a row */
    unsigned linger_s;
    unsigned timeout_s;  /* of the state just entered, 0 for none */
    int timer_restart;   /* arm the timer with timeout_s */
};

#define GNSS_MAX_FAILURES 3

void gnss_fsm_init(struct gnss_fsm *f, unsigned linger_s);
enum gnss_action gnss_fsm_event(struct gnss_fsm *f, enum gnss_event ev);
const char *gnss_state_name(enum gnss_state s);

#endif
