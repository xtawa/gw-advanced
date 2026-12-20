/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "gnss-fsm.h"

static const unsigned timeouts[] = {
    [GNSS_STARTING] = 20,
    [GNSS_SETUP] = 20,
    /* without one satellite report or NMEA sentence for this long the chip
     * does not run: gpsd retries a failed firmware load forever */
    [GNSS_SEARCHING] = 60,
    [GNSS_FIX] = 60,
    [GNSS_STOPPING] = 8, /* the HAL itself waits 5 s for the chip */
    [GNSS_POWERDOWN] = 30,
};

void gnss_fsm_init(struct gnss_fsm *f, unsigned linger_s)
{
    *f = (struct gnss_fsm){ .state = GNSS_OFF, .linger_s = linger_s };
}

static enum gnss_action enter(struct gnss_fsm *f, enum gnss_state s, enum gnss_action a)
{
    f->state = s;
    f->timeout_s = s == GNSS_LINGER ? f->linger_s : s <= GNSS_POWERDOWN ? timeouts[s] : 0;
    f->timer_restart = 1;
    return a;
}

static enum gnss_action fail(struct gnss_fsm *f)
{
    f->failures++;
    return enter(f, GNSS_POWERDOWN, GNSS_DO_POWER_DOWN);
}

enum gnss_action gnss_fsm_event(struct gnss_fsm *f, enum gnss_event ev)
{
    f->timer_restart = 0;
    if (ev == GNSS_EV_CLIENT)
        f->wanted = 1;
    else if (ev == GNSS_EV_NO_CLIENT)
        f->wanted = 0;

    switch (f->state) {
    case GNSS_OFF:
    case GNSS_FAILED:
        if (ev == GNSS_EV_CLIENT) {
            f->failures = 0;
            return enter(f, GNSS_STARTING, GNSS_DO_POWER_UP);
        }
        if (ev == GNSS_EV_NO_CLIENT && f->state == GNSS_FAILED)
            return enter(f, GNSS_OFF, GNSS_DO_NOTHING);
        break;
    case GNSS_STARTING:
        if (ev == GNSS_EV_HAL_UP)
            return enter(f, GNSS_SETUP, GNSS_DO_SETUP);
        if (ev == GNSS_EV_ERROR || ev == GNSS_EV_TIMEOUT)
            return fail(f);
        if (ev == GNSS_EV_NO_CLIENT)
            return enter(f, GNSS_POWERDOWN, GNSS_DO_POWER_DOWN);
        break;
    case GNSS_SETUP:
        if (ev == GNSS_EV_SETUP_DONE)
            return enter(f, GNSS_SEARCHING, GNSS_DO_NOTHING);
        if (ev == GNSS_EV_ERROR || ev == GNSS_EV_TIMEOUT)
            return fail(f);
        if (ev == GNSS_EV_NO_CLIENT)
            return enter(f, GNSS_POWERDOWN, GNSS_DO_POWER_DOWN);
        break;
    case GNSS_SEARCHING:
    case GNSS_FIX:
        if (ev == GNSS_EV_POSITION) {
            f->failures = 0;
            return enter(f, GNSS_FIX, GNSS_DO_NOTHING);
        }
        if (ev == GNSS_EV_ALIVE)
            return enter(f, f->state, GNSS_DO_NOTHING);
        if (ev == GNSS_EV_ERROR || ev == GNSS_EV_TIMEOUT)
            return fail(f);
        if (ev == GNSS_EV_NO_CLIENT)
            return enter(f, GNSS_STOPPING, GNSS_DO_STOP);
        break;
    case GNSS_STOPPING:
        if (ev == GNSS_EV_STOPPED && f->wanted)
            return enter(f, GNSS_SETUP, GNSS_DO_SETUP);
        if (ev == GNSS_EV_STOPPED && f->linger_s)
            return enter(f, GNSS_LINGER, GNSS_DO_NOTHING);
        if (ev == GNSS_EV_STOPPED || ev == GNSS_EV_ERROR || ev == GNSS_EV_TIMEOUT)
            return enter(f, GNSS_POWERDOWN, GNSS_DO_POWER_DOWN);
        break;
    case GNSS_LINGER:
        if (ev == GNSS_EV_CLIENT)
            return enter(f, GNSS_SETUP, GNSS_DO_SETUP);
        if (ev == GNSS_EV_ERROR || ev == GNSS_EV_TIMEOUT)
            return enter(f, GNSS_POWERDOWN, GNSS_DO_POWER_DOWN);
        break;
    case GNSS_POWERDOWN:
        if (ev != GNSS_EV_OFF_DONE && ev != GNSS_EV_TIMEOUT)
            break;
        if (!f->wanted)
            return enter(f, GNSS_OFF, GNSS_DO_NOTHING);
        if (ev == GNSS_EV_TIMEOUT || f->failures >= GNSS_MAX_FAILURES)
            return enter(f, GNSS_FAILED, GNSS_DO_NOTHING);
        return enter(f, GNSS_STARTING, GNSS_DO_POWER_UP);
    }
    return GNSS_DO_NOTHING;
}

const char *gnss_state_name(enum gnss_state s)
{
    static const char *const names[] = {
        "off", "starting", "setup", "searching", "fix", "stopping", "linger", "powerdown", "failed",
    };
    return names[s];
}
