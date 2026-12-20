/* SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Samsung's sensor hub (drivers/sensorhub/slsi of the kernel) from user space.
 *
 * Two kinds of sensors:
 *  - "bypass" sensors have an IIO device of their own, a bit in
 *    /sys/class/sensors/ssp_sensor/enable and a rate set through /dev/batch_io;
 *  - "libraries" run in the hub. They are added and removed by messages written
 *    to /dev/ssp_sensorhub and report through the IIO device "scontext_iio".
 *
 * SSP_ROOT in the environment is a prefix of every path (tests).
 */
#ifndef SSPHUB_H
#define SSPHUB_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* enum in ssp.h; the bit in the enable mask */
enum {
    SSP_ACCEL = 0,
    SSP_GYRO = 1,
    SSP_PRESSURE = 5,
    SSP_LIGHT = 9,
    SSP_HRM_RAW = 18,
    SSP_HRM_LIB = 20,
    SSP_SCONTEXT = 32,
};

/* ssp_type_define.h */
enum {
    SSP_LIB_PEDOMETER = 3,
    SSP_LIB_WRIST_UP = 19,
    SSP_LIB_LLOB = 68,        /* low latency off-body */
    SSP_LIB_HR_BATCH = 69,    /* a wake-up sensor */
    SSP_LIB_HR_BATCH_NW = 70, /* not a wake-up sensor */
};

#define SSP_MAX_DATUM 512
#define SSP_CTX_HEADER 8
#define SSP_CTX_CHUNK 120
#define SSP_CTX_MAX 4096

/* Accelerometer: 8 g over s16; gyroscope: 70 mdps; pressure: 1/4096 hPa */
#define SSP_ACCEL_G (1.0 / 4096)
#define SSP_GYRO_DPS 0.07
#define SSP_PRESSURE_HPA (1.0 / 4096)

struct ssp_iio {
    int fd;
    int index;       /* N of iio:deviceN */
    size_t payload;  /* bytes the driver pushes: data and timestamp */
    size_t datum;    /* bytes a read returns per sample, >= payload */
};

/* A sample of a bypass sensor */
struct ssp_sample {
    uint64_t timestamp; /* ns, CLOCK_BOOTTIME; 0 in a flush event */
    int32_t v[3];       /* accel, gyro: x y z; pressure: raw, temperature, 0;
                           light: lux; hrm_lib: bpm, rri, snr */
};

enum ssp_event_kind {
    SSP_EV_RESET,     /* the hub was reset, libraries must be added again; v[0]: reason */
    SSP_EV_HEARTRATE, /* v[0]: bpm, v[1]: accuracy (-1 no contact, 0..3) */
    SSP_EV_STEPS,     /* v[0]: steps since the last event */
    SSP_EV_WRIST_UP,
    SSP_EV_WORN,      /* v[0]: 1 on the wrist */
    SSP_EV_OTHER,     /* unknown message; v[0]: library */
};

struct ssp_event {
    enum ssp_event_kind kind;
    int lib;
    uint64_t timestamp; /* ns, CLOCK_BOOTTIME */
    int32_t v[2];
    const uint8_t *raw;
    size_t raw_len;
};

typedef void (*ssp_event_fn)(const struct ssp_event *ev, void *arg);

/* Puts the chunks of scontext_iio together */
struct ssp_ctx {
    uint8_t buf[SSP_CTX_MAX];
    size_t have;
};

/* Who the pedometer counts for */
struct ssp_profile {
    uint8_t height_cm, weight_kg, gender; /* gender: 1 male, 2 female */
};

const char *ssp_path(char *buf, size_t size, const char *path);

int ssp_iio_find(const char *name);
int ssp_iio_open(struct ssp_iio *iio, const char *name, int type, int length);
void ssp_iio_close(struct ssp_iio *iio);
/* "le:s112/112>>0" -> 14, "le:s136/136X8>>0" -> 136; 0: not understood */
size_t ssp_payload(const char *type);
/* What iio_compute_scan_bytes() makes of a payload that is no power of two */
size_t ssp_datum(size_t payload);

int ssp_enabled(uint64_t *mask);
int ssp_present(uint64_t *mask);
int ssp_enable(int type, bool on);
int ssp_rate(int type, int period_ms, int latency_ms);

int ssp_write(const uint8_t *msg, size_t len);
int ssp_lib_add(int lib, const struct ssp_profile *profile);
int ssp_lib_remove(int lib);
int ssp_lib_flush(int lib);
int ssp_lcd(bool on);
/* Stops what a killed process left running */
int ssp_cleanup(void);

bool ssp_parse(int type, const uint8_t *datum, size_t len, struct ssp_sample *s);
/* 0: more chunks needed, > 0: length of the message in ctx->buf, < 0: dropped */
int ssp_ctx_feed(struct ssp_ctx *ctx, const uint8_t *datum, size_t len, uint64_t *timestamp);
void ssp_ctx_parse(const uint8_t *msg, size_t len, uint64_t timestamp, ssp_event_fn fn, void *arg);

#ifdef __cplusplus
}
#endif
#endif
