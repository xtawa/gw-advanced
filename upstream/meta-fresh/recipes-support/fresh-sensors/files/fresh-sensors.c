// SPDX-License-Identifier: GPL-2.0-or-later
// Lists the sensors of the hub and streams one, without sensorfwd.
#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "ssphub.h"

static const struct sensor {
    const char *name, *iio, *what;
    int type; /* bypass sensor, or SSP_SCONTEXT */
    int lib;
    int period;
} sensors[] = {
    { "hr", "scontext_iio", "heart rate, the hub's library (not wake-up)", SSP_SCONTEXT, SSP_LIB_HR_BATCH_NW, 0 },
    { "hr-wake", "scontext_iio", "heart rate, batched (wake-up)", SSP_SCONTEXT, SSP_LIB_HR_BATCH, 0 },
    { "hr-iio", "hrm_lib_sensor", "heart rate, the IIO device", SSP_HRM_LIB, 0, 1000 },
    { "hr-raw", "hrm_raw_sensor", "raw light of the heart rate sensor", SSP_HRM_RAW, 0, 40 },
    { "accel", "accelerometer_sensor", "accelerometer", SSP_ACCEL, 0, 100 },
    { "gyro", "gyro_sensor", "gyroscope", SSP_GYRO, 0, 100 },
    { "pressure", "pressure_sensor", "barometer", SSP_PRESSURE, 0, 1000 },
    { "light", "light_sensor", "ambient light", SSP_LIGHT, 0, 200 },
    { "steps", "scontext_iio", "step counter", SSP_SCONTEXT, SSP_LIB_PEDOMETER, 0 },
    { "wrist", "scontext_iio", "wrist tilt (wake-up)", SSP_SCONTEXT, SSP_LIB_WRIST_UP, 0 },
    { "worn", "scontext_iio", "on or off the wrist (wake-up)", SSP_SCONTEXT, SSP_LIB_LLOB, 0 },
    { "messages", "scontext_iio", "every message of the hub, nothing is turned on", SSP_SCONTEXT, 0, 0 },
};

static volatile sig_atomic_t stop;

static void on_signal(int sig)
{
    stop = sig;
}

static double now(clockid_t c)
{
    struct timespec t;

    clock_gettime(c, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static void hex(const uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; i++)
        printf("%s%02x", i ? " " : "", p[i]);
    printf("\n");
}

static bool raw;
static long count, total_steps;

static void on_event(const struct ssp_event *ev, void *arg)
{
    const struct sensor *s = arg;
    double age = now(CLOCK_BOOTTIME) - ev->timestamp / 1e9;

    count++;
    switch (ev->kind) {
    case SSP_EV_RESET:
        printf("the hub was reset (reason %d)\n", ev->v[0]);
        if (s->lib)
            ssp_lib_add(s->lib, NULL);
        break;
    case SSP_EV_HEARTRATE:
        printf("heart rate %d bpm, accuracy %d%s, %.1f s ago\n", ev->v[0], ev->v[1],
               ev->v[1] < 0 ? " (no contact)" : "", age);
        break;
    case SSP_EV_STEPS:
        printf("steps +%d = %ld\n", ev->v[0], total_steps += ev->v[0]);
        break;
    case SSP_EV_WRIST_UP:
        printf("wrist up, %.3f s ago\n", age);
        break;
    case SSP_EV_WORN:
        printf("%s the wrist\n", ev->v[0] ? "on" : "off");
        break;
    case SSP_EV_OTHER:
        printf("message of library %d, %zu bytes: ", ev->lib, ev->raw_len);
        hex(ev->raw, ev->raw_len);
        break;
    }
}

static void on_sample(const struct sensor *s, const struct ssp_sample *v)
{
    double age = now(CLOCK_BOOTTIME) - v->timestamp / 1e9;

    if (!v->timestamp) {
        printf("flushed\n");
        return;
    }
    count++;
    switch (s->type) {
    case SSP_ACCEL:
        printf("%+.3f %+.3f %+.3f g, %.3f s ago\n", v->v[0] * SSP_ACCEL_G, v->v[1] * SSP_ACCEL_G,
               v->v[2] * SSP_ACCEL_G, age);
        break;
    case SSP_GYRO:
        printf("%+.1f %+.1f %+.1f deg/s, %.3f s ago\n", v->v[0] * SSP_GYRO_DPS, v->v[1] * SSP_GYRO_DPS,
               v->v[2] * SSP_GYRO_DPS, age);
        break;
    case SSP_PRESSURE:
        printf("%.2f hPa (temperature %d), %.3f s ago\n", v->v[0] * SSP_PRESSURE_HPA, v->v[1], age);
        break;
    case SSP_LIGHT:
        printf("%d lux, %.3f s ago\n", v->v[0], age);
        break;
    case SSP_HRM_LIB:
        printf("heart rate %d bpm, RR %d ms, SNR %d, %.1f s ago\n", v->v[0], v->v[1], v->v[2], age);
        break;
    default:
        printf("%d %d %d, %.3f s ago\n", v->v[0], v->v[1], v->v[2], age);
    }
}

static int list(void)
{
    uint64_t on = 0, present = 0;
    int ret = ssp_enabled(&on);

    if (ret || (ret = ssp_present(&present))) {
        fprintf(stderr, "no sensor hub: %s\n", strerror(-ret));
        return 1;
    }
    printf("hub: sensors 0x%llx, enabled 0x%llx\n", (unsigned long long)present, (unsigned long long)on);
    for (size_t i = 0; i < sizeof sensors / sizeof *sensors; i++) {
        const struct sensor *s = &sensors[i];
        int dev = ssp_iio_find(s->iio);
        const char *state = dev < 0 ? "no device" : s->type == SSP_SCONTEXT ? "library" :
                            !(present & 1ULL << s->type) ? "not found by the hub" :
                            on & 1ULL << s->type ? "on" : "off";

        printf("%-10s iio:device%-3d %-21s %-8s %s\n", s->name, dev, s->iio, state, s->what);
    }
    return 0;
}

static int show(const char *path)
{
    char p[256], s[256];
    FILE *f = fopen(ssp_path(p, sizeof p, path), "re");

    printf("%s: ", path);
    if (!f || !fgets(s, sizeof s, f)) {
        printf("%s\n", strerror(errno));
        if (f)
            fclose(f);
        return 1;
    }
    fclose(f);
    printf("%s%s", s, strchr(s, '\n') ? "" : "\n");
    return 0;
}

/* Each is a question to the hub. */
static int chips(void)
{
    int ret = show("/sys/class/sensors/ssp_sensor/debug_info");

    ret |= show("/sys/class/sensors/hrm_sensor/name");
    ret |= show("/sys/class/sensors/hrm_sensor/vendor");
    ret |= show("/sys/class/sensors/hrm_sensor/module");
    ret |= show("/sys/class/sensors/barometer_sensor/name");
    ret |= show("/sys/class/sensors/light_sensor/name");
    return ret;
}

static int stream(const struct sensor *s, int period, int latency, double seconds, long samples, double flush)
{
    static struct ssp_ctx ctx;
    struct ssp_iio iio;
    double end, next_flush;
    int ret = ssp_iio_open(&iio, s->iio, s->type, 128);

    if (ret) {
        fprintf(stderr, "%s: %s%s\n", s->iio, strerror(-ret),
                ret == -EBUSY ? " (systemctl stop sensorfwd)" : "");
        return 1;
    }
    printf("%s: iio:device%d, %zu bytes a sample (%zu used)\n", s->iio, iio.index, iio.datum, iio.payload);

    if (s->type != SSP_SCONTEXT) {
        ret = ssp_rate(s->type, period, latency);
        if (!ret)
            ret = ssp_enable(s->type, true);
    } else if (s->lib) {
        ret = ssp_lib_add(s->lib, NULL);
    }
    if (ret)
        fprintf(stderr, "cannot start %s: %s\n", s->name, strerror(-ret));

    end = now(CLOCK_BOOTTIME) + seconds;
    next_flush = now(CLOCK_BOOTTIME) + flush;
    while (!ret && !stop && (!samples || count < samples)) {
        struct pollfd pfd = { .fd = iio.fd, .events = POLLIN };
        uint8_t buf[8 * SSP_MAX_DATUM];
        double t = now(CLOCK_BOOTTIME);
        ssize_t n;

        if (seconds > 0 && t >= end)
            break;
        if (flush > 0 && t >= next_flush) {
            if (s->lib)
                ssp_lib_flush(s->lib);
            next_flush = t + flush;
        }
        if (poll(&pfd, 1, 500) <= 0)
            continue;
        n = read(iio.fd, buf, sizeof buf / iio.datum * iio.datum);
        if (n < 0 && (errno == EAGAIN || errno == EINTR))
            continue;
        if (n < (ssize_t)iio.datum) {
            ret = n < 0 ? -errno : -EPIPE;
            fprintf(stderr, "read: %s\n", strerror(-ret));
            break;
        }
        for (const uint8_t *d = buf; d + iio.datum <= buf + n; d += iio.datum) {
            struct ssp_sample v;
            uint64_t ts;

            if (raw)
                hex(d, iio.payload);
            if (s->type == SSP_SCONTEXT) {
                int len = ssp_ctx_feed(&ctx, d, iio.payload, &ts);

                if (len > 0 && s->lib)
                    ssp_ctx_parse(ctx.buf, len, ts, on_event, (void *)s);
                else if (len > 0) {
                    printf("%d bytes: ", len);
                    hex(ctx.buf, len);
                }
            } else if (ssp_parse(s->type, d, iio.payload, &v)) {
                on_sample(s, &v);
            }
        }
        fflush(stdout);
    }

    if (s->type != SSP_SCONTEXT)
        ssp_enable(s->type, false);
    else if (s->lib)
        ssp_lib_remove(s->lib);
    ssp_iio_close(&iio);
    printf("%ld events\n", count);
    return ret || !count;
}

static void usage(void)
{
    fprintf(stderr,
            "fresh-sensors list                what there is\n"
            "fresh-sensors chips               names of the chips\n"
            "fresh-sensors off                 stop everything\n"
            "fresh-sensors lcd on|off          tell the hub about the display\n"
            "fresh-sensors stream NAME [-r period ms] [-l latency ms] [-t seconds, 0: forever]\n"
            "                          [-n samples] [-f seconds between flushes] [-x]\n");
}

int main(int argc, char **argv)
{
    struct sigaction sa = { .sa_handler = on_signal };
    const struct sensor *s = NULL;
    int c, period = 0, latency = 0;
    double seconds = 30, flush = 0;
    long samples = 0;
    int ret;

    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    sigaction(SIGPIPE, &sa, NULL);
    setlinebuf(stdout);

    if (argc == 2 && !strcmp(argv[1], "list"))
        return list();
    if (argc == 2 && !strcmp(argv[1], "chips"))
        return chips();
    if (argc == 2 && !strcmp(argv[1], "off"))
        ret = ssp_cleanup();
    else if (argc == 3 && !strcmp(argv[1], "lcd"))
        ret = ssp_lcd(!strcmp(argv[2], "on"));
    else if (argc >= 3 && !strcmp(argv[1], "stream")) {
        for (size_t i = 0; i < sizeof sensors / sizeof *sensors; i++)
            if (!strcmp(argv[2], sensors[i].name))
                s = &sensors[i];
        optind = 3;
        while ((c = getopt(argc, argv, "r:l:t:n:f:x")) != -1) {
            switch (c) {
            case 'r': period = atoi(optarg); break;
            case 'l': latency = atoi(optarg); break;
            case 't': seconds = atof(optarg); break;
            case 'n': samples = atol(optarg); break;
            case 'f': flush = atof(optarg); break;
            case 'x': raw = true; break;
            default: s = NULL; argc = 0;
            }
        }
        if (!s || period < 0 || latency < 0) {
            usage();
            return 2;
        }
        return stream(s, period ? period : s->period, latency, seconds, samples, flush);
    } else {
        usage();
        return 2;
    }
    if (ret)
        fprintf(stderr, "%s\n", strerror(-ret));
    return ret != 0;
}
