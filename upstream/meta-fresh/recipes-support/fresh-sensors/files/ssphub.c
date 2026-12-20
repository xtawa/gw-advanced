// SPDX-License-Identifier: GPL-2.0-or-later
#define _GNU_SOURCE
#include "ssphub.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define SYS_IIO "/sys/bus/iio/devices"
#define SYS_SSP "/sys/class/sensors/ssp_sensor"
#define LOCK "/run/fresh-sensors.lock" /* its contents: the libraries in use */

/* Instructions of ssp_protocol.h */
#define INST_GETVALUE 0x35
#define INST_PUTVALUE 0x36
#define INST_LIB_ADD 0x37
#define INST_LIB_REMOVE 0x38
#define INST_LIB_NOTI 0xb4
#define STATUS_LCD_ON 0x1e
#define STATUS_LCD_OFF 0x20
#define STATUS_RESET 0xd5
#define SUBCMD_LIB 0x17

struct ssp_batch {
    int64_t timeout, delay;
    int32_t flag;
} __attribute__((aligned(8)));

const char *ssp_path(char *buf, size_t size, const char *path)
{
    const char *root = getenv("SSP_ROOT");

    snprintf(buf, size, "%s%s", root ? root : "", path);
    return buf;
}

static int open_path(const char *path, int flags)
{
    char p[256];

    return open(ssp_path(p, sizeof p, path), flags | O_CLOEXEC, 0600);
}

static int read_str(const char *path, char *buf, size_t size)
{
    int fd = open_path(path, O_RDONLY), e;
    ssize_t n;

    if (fd < 0)
        return -errno;
    n = read(fd, buf, size - 1);
    e = errno;
    close(fd);
    if (n < 0)
        return -e;
    buf[n] = 0;
    buf[strcspn(buf, "\n")] = 0;
    return 0;
}

static int write_str(const char *path, const char *s)
{
    int fd = open_path(path, O_WRONLY | O_TRUNC), ret = 0;

    if (fd < 0)
        return -errno;
    if (write(fd, s, strlen(s)) < 0)
        ret = -errno;
    close(fd);
    return ret;
}

/* Serialises what several processes read, modify and write. */
static int lock(void)
{
    int fd = open_path(LOCK, O_RDWR | O_CREAT);

    if (fd >= 0)
        flock(fd, LOCK_EX);
    return fd;
}

static void unlock(int fd)
{
    if (fd >= 0)
        close(fd);
}

int ssp_iio_find(const char *name)
{
    char p[256], n[64];
    struct dirent *de;
    int found = -ENOENT;
    DIR *d = opendir(ssp_path(p, sizeof p, SYS_IIO));

    if (!d)
        return -errno;
    while (found < 0 && (de = readdir(d))) {
        int i;

        if (sscanf(de->d_name, "iio:device%d", &i) != 1)
            continue;
        snprintf(p, sizeof p, SYS_IIO "/iio:device%d/name", i);
        if (!read_str(p, n, sizeof n) && !strcmp(n, name))
            found = i;
    }
    closedir(d);
    return found;
}

size_t ssp_payload(const char *type)
{
    unsigned real, storage, repeat = 1, shift;
    char sign;

    if (sscanf(type, "le:%c%u/%uX%u>>%u", &sign, &real, &storage, &repeat, &shift) != 5) {
        repeat = 1;
        if (sscanf(type, "le:%c%u/%u>>%u", &sign, &real, &storage, &shift) != 4)
            return 0;
    }
    return (size_t)storage / 8 * repeat;
}

/* The kernel aligns the scan to its largest element with a macro for powers of
 * two. The one element is the whole sample, mostly of another size. */
size_t ssp_datum(size_t payload)
{
    return (payload + payload - 1) & ~(payload - 1);
}

int ssp_iio_open(struct ssp_iio *iio, const char *name, int type, int length)
{
    char p[128], s[512];
    int ret, i;

    memset(iio, 0, sizeof *iio);
    iio->fd = -1;
    iio->index = ssp_iio_find(name);
    if (iio->index < 0)
        return iio->index;

    snprintf(p, sizeof p, SYS_IIO "/iio:device%d/scan_elements/in_timestamp_type", iio->index);
    ret = read_str(p, s, sizeof s);
    if (ret)
        return ret;
    iio->payload = ssp_payload(s);
    iio->datum = ssp_datum(iio->payload);
    if (!iio->payload || iio->datum > SSP_MAX_DATUM)
        return -EPROTO;

    /* One reader at a time (EBUSY), so the buffer below is nobody else's. */
    snprintf(p, sizeof p, "/dev/iio:device%d", iio->index);
    iio->fd = open_path(p, O_RDONLY | O_NONBLOCK);
    if (iio->fd < 0)
        return -errno;

    snprintf(p, sizeof p, SYS_IIO "/iio:device%d/buffer/enable", iio->index);
    write_str(p, "0");
    snprintf(p, sizeof p, SYS_IIO "/iio:device%d/buffer/length", iio->index);
    snprintf(s, sizeof s, "%d", length);
    ret = write_str(p, s);
    if (!ret) {
        snprintf(p, sizeof p, SYS_IIO "/iio:device%d/buffer/enable", iio->index);
        ret = write_str(p, "1");
    }
    if (ret) {
        close(iio->fd);
        iio->fd = -1;
        return ret;
    }

    /* What the kernel made of it, known once the buffer is on */
    if (!read_str(SYS_SSP "/scan_bytes", s, sizeof s)) {
        char *t = s;
        long bytes = 0;

        for (i = 0; i <= type; i++)
            bytes = strtol(t, &t, 10);
        if (bytes >= (long)iio->payload && bytes <= SSP_MAX_DATUM)
            iio->datum = bytes;
    }
    return 0;
}

void ssp_iio_close(struct ssp_iio *iio)
{
    char p[128];

    if (iio->fd < 0)
        return;
    snprintf(p, sizeof p, SYS_IIO "/iio:device%d/buffer/enable", iio->index);
    write_str(p, "0");
    close(iio->fd);
    iio->fd = -1;
}

static int read_u64(const char *path, uint64_t *v)
{
    char s[64];
    int ret = read_str(path, s, sizeof s);

    if (!ret)
        *v = strtoull(s, NULL, 10);
    return ret;
}

int ssp_enabled(uint64_t *mask)
{
    return read_u64(SYS_SSP "/enable", mask);
}

/* The sensors the hub found, a mask too */
int ssp_present(uint64_t *mask)
{
    return read_u64(SYS_SSP "/mcu_sensorstate", mask);
}

int ssp_enable(int type, bool on)
{
    uint64_t mask, new;
    char s[32];
    int l = lock();
    int ret = ssp_enabled(&mask);

    if (!ret) {
        new = on ? mask | 1ULL << type : mask & ~(1ULL << type);
        snprintf(s, sizeof s, "%llu", (unsigned long long)new);
        if (new != mask)
            ret = write_str(SYS_SSP "/enable", s);
    }
    unlock(l);
    return ret;
}

/* A latency is accepted only while the sensor is off: for a running one the
 * driver waits for an answer, and it resets the hub after some timeouts. */
int ssp_rate(int type, int period_ms, int latency_ms)
{
    struct ssp_batch b = { .timeout = latency_ms * 1000000LL, .delay = period_ms * 1000000LL };
    uint64_t mask;
    int fd, ret = 0;

    if (latency_ms && (ret = ssp_enabled(&mask)))
        return ret;
    if (latency_ms && mask & 1ULL << type)
        return -EBUSY;
    fd = open_path("/dev/batch_io", O_WRONLY);
    if (fd < 0)
        return -errno;
    if (ioctl(fd, _IOW(0xfc, type, struct ssp_batch), &b) < 0)
        ret = -errno;
    close(fd);
    return ret;
}

int ssp_write(const uint8_t *msg, size_t len)
{
    int fd = open_path("/dev/ssp_sensorhub", O_WRONLY), ret = 0;

    if (fd < 0)
        return -errno;
    if (write(fd, msg, len) < 0)
        ret = -errno;
    close(fd);
    return ret;
}

/* The libraries in use, in the lock file: one byte each */
static void libs_record(int l, int lib, bool add)
{
    uint8_t in[64], out[65];
    ssize_t n = l < 0 ? -1 : pread(l, in, sizeof in, 0);
    size_t m = 0;

    if (n < 0)
        return;
    for (ssize_t i = 0; i < n; i++)
        if (in[i] != lib)
            out[m++] = in[i];
    if (add)
        out[m++] = lib;
    if (pwrite(l, out, m, 0) == (ssize_t)m && ftruncate(l, m))
        return;
}

/* Step length calibrations, 20 factors of 16 bits each: 1000 is none. */
static int pedometer_calibrate(void)
{
    static const uint8_t header[2][5] = {
        { INST_PUTVALUE, SUBCMD_LIB, SSP_LIB_PEDOMETER, 1 },
        { INST_PUTVALUE, SUBCMD_LIB, SSP_LIB_PEDOMETER, 3, 6 },
    };
    int ret = 0;

    for (int i = 0; !ret && i < 2; i++) {
        uint8_t m[45];
        size_t len = 4 + i;

        memcpy(m, header[i], len);
        for (int k = 0; k < 20; k++) {
            m[len++] = 1000 & 0xff;
            m[len++] = 1000 >> 8;
        }
        ret = ssp_write(m, len);
    }
    return ret;
}

int ssp_lib_add(int lib, const struct ssp_profile *profile)
{
    static const struct ssp_profile someone = { 170, 65, 1 };
    uint8_t m[5] = { INST_LIB_ADD, lib };
    size_t len;
    int l = lock(), ret;

    switch (lib) {
    case SSP_LIB_PEDOMETER:
        if (!profile)
            profile = &someone;
        m[2] = profile->height_cm;
        m[3] = profile->weight_kg;
        m[4] = profile->gender;
        len = 5;
        break;
    case SSP_LIB_HR_BATCH:
    case SSP_LIB_HR_BATCH_NW:
        len = 2;
        break;
    default:
        len = 4; /* two zeroes, like the driver's own ssp_charging_motion() */
    }
    ret = ssp_write(m, len);
    if (!ret && lib == SSP_LIB_PEDOMETER)
        ret = pedometer_calibrate();
    if (!ret)
        libs_record(l, lib, true);
    unlock(l);
    return ret;
}

static int remove_msg(int lib)
{
    uint8_t m[4] = { INST_LIB_REMOVE, lib };
    bool two = lib == SSP_LIB_PEDOMETER || lib == SSP_LIB_HR_BATCH || lib == SSP_LIB_HR_BATCH_NW;

    return ssp_write(m, two ? 2 : 4);
}

int ssp_lib_remove(int lib)
{
    int l = lock(), ret = remove_msg(lib);

    if (!ret)
        libs_record(l, lib, false);
    unlock(l);
    return ret;
}

int ssp_lib_flush(int lib)
{
    uint8_t m[4] = { INST_GETVALUE, lib, lib == SSP_LIB_LLOB };

    return ssp_write(m, lib == SSP_LIB_LLOB ? 4 : 3);
}

int ssp_lcd(bool on)
{
    uint8_t m[4] = { INST_LIB_NOTI, 0x0d, on ? STATUS_LCD_ON : STATUS_LCD_OFF };

    return ssp_write(m, sizeof m);
}

int ssp_cleanup(void)
{
    uint8_t libs[64];
    int l = lock(), ret = 0, r;
    ssize_t n = l < 0 ? 0 : pread(l, libs, sizeof libs, 0);
    uint64_t mask;

    if (!(ret = ssp_enabled(&mask)) && mask)
        ret = write_str(SYS_SSP "/enable", "0");
    for (ssize_t i = 0; i < n; i++)
        if ((r = remove_msg(libs[i])))
            ret = r;
    if (l >= 0 && ftruncate(l, 0))
        ret = -errno;
    unlock(l);
    return ret;
}

static uint16_t le16(const uint8_t *p)
{
    return p[0] | p[1] << 8;
}

static uint32_t le32(const uint8_t *p)
{
    return le16(p) | (uint32_t)le16(p + 2) << 16;
}

static uint64_t le64(const uint8_t *p)
{
    return le32(p) | (uint64_t)le32(p + 4) << 32;
}

/* report_data_len in ssp_sensorlist.h, struct sensor_value in ssp.h; the
 * timestamp follows without a gap */
bool ssp_parse(int type, const uint8_t *d, size_t len, struct ssp_sample *s)
{
    size_t data = type == SSP_ACCEL || type == SSP_GYRO ? 6 :
                  type == SSP_PRESSURE ? 12 : type == SSP_LIGHT ? 4 :
                  type == SSP_HRM_LIB ? 8 : type == SSP_HRM_RAW ? 64 : 0;

    memset(s, 0, sizeof *s);
    if (!data || len < data + 8)
        return false;
    s->timestamp = le64(d + data);
    switch (type) {
    case SSP_ACCEL:
    case SSP_GYRO:
        for (int i = 0; i < 3; i++)
            s->v[i] = (int16_t)le16(d + 2 * i);
        break;
    case SSP_PRESSURE:
        s->v[0] = (int32_t)le32(d);
        s->v[1] = (int32_t)le32(d + 4);
        break;
    case SSP_LIGHT:
        s->v[0] = (int32_t)le32(d);
        break;
    case SSP_HRM_LIB:
        s->v[0] = (int16_t)le16(d);
        s->v[1] = (int16_t)le16(d + 2);
        s->v[2] = (int32_t)le32(d + 4);
        break;
    case SSP_HRM_RAW:
        for (int i = 0; i < 3; i++)
            s->v[i] = (int32_t)le32(d + 4 * i);
        break;
    }
    return true;
}

/* report_scontext_data(): s32 length of the message, u16 first and last index
 * of the chunk, 120 bytes of it, u64 timestamp */
int ssp_ctx_feed(struct ssp_ctx *c, const uint8_t *d, size_t len, uint64_t *timestamp)
{
    size_t total, start, end;

    if (len < SSP_CTX_HEADER + SSP_CTX_CHUNK + 8)
        return -EINVAL;
    total = le32(d);
    start = le16(d + 4);
    end = le16(d + 6);
    if (!start)
        c->have = 0;
    if (!total || total > SSP_CTX_MAX || start != c->have || end < start || end >= total ||
        end - start >= SSP_CTX_CHUNK) {
        c->have = 0;
        return -EPROTO;
    }
    memcpy(c->buf + start, d + SSP_CTX_HEADER, end - start + 1);
    c->have = end + 1;
    if (c->have < total)
        return 0;
    *timestamp = le64(d + SSP_CTX_HEADER + SSP_CTX_CHUNK);
    c->have = 0;
    return total;
}

static size_t heartrate(const uint8_t *m, size_t len, struct ssp_event *ev, ssp_event_fn fn, void *arg)
{
    /* s16 count at 5, u32 ms of the last sample at 7, then pairs of accuracy
     * and bpm, one a second. The ms wrap after 49 days; the message came at
     * about the same time, and says which round it is. */
    int n = len < 11 ? -1 : (int16_t)le16(m + 5);
    size_t size = 11 + 2 * (size_t)(n < 0 ? 0 : n);
    int64_t last = ev->timestamp / 1000000;

    if (n < 0 || size > len)
        return 0;
    ev->kind = SSP_EV_HEARTRATE;
    ev->raw_len = size;
    last += (int32_t)(le32(m + 7) - (uint32_t)last);
    for (int i = 0; i < n; i++) {
        int64_t ms = last - (n - 1 - i) * 1000LL;

        ev->timestamp = ms > 0 ? (uint64_t)ms * 1000000 : 0;
        ev->v[0] = m[12 + 2 * i];
        ev->v[1] = (int8_t)m[11 + 2 * i];
        fn(ev, arg);
    }
    return size;
}

static size_t pedometer(const uint8_t *m, size_t len, struct ssp_event *ev, ssp_event_fn fn, void *arg)
{
    size_t size = 0;

    if (len < 5)
        return 0;
    ev->kind = SSP_EV_STEPS;
    ev->v[0] = 0;
    switch (m[3]) {
    case 0: /* steps since the last packet, 24 bits, big endian */
        size = 36;
        if (len >= size)
            ev->v[0] = m[13] << 16 | m[14] << 8 | m[15];
        break;
    case 1: /* what accumulated: records of 20 bytes, steps in the last two */
        size = 5 + 20 * (size_t)m[4];
        for (size_t i = 0; size <= len && i < m[4]; i++)
            ev->v[0] += m[5 + 20 * i + 18] << 8 | m[5 + 20 * i + 19];
        break;
    case 2: /* calibrations, coaching */
        size = 44;
        break;
    case 3:
        size = m[4] == 0 ? 45 : m[4] == 1 ? 6 : 0;
        break;
    case 4:
        size = 21;
        break;
    }
    if (m[3] > 1) {
        ev->kind = SSP_EV_OTHER;
        ev->v[0] = SSP_LIB_PEDOMETER;
    }
    if (!size || size > len)
        return 0;
    ev->raw_len = size;
    if (ev->kind != SSP_EV_STEPS || ev->v[0])
        fn(ev, arg);
    return size;
}

void ssp_ctx_parse(const uint8_t *m, size_t len, uint64_t timestamp, ssp_event_fn fn, void *arg)
{
    /* A message of the driver: report_scontext_notice_data() */
    if (len >= 3 && m[0] == 2 && m[1] == 1) {
        struct ssp_event ev = { .kind = m[2] == STATUS_RESET ? SSP_EV_RESET : SSP_EV_OTHER, .lib = -1,
                                .timestamp = timestamp, .raw = m, .raw_len = len };

        ev.v[0] = len > 3 ? m[3] : 0;
        fn(&ev, arg);
        return;
    }
    /* Messages of libraries, one after the other */
    while (len >= 4 && m[0] == 1 && m[1]) {
        struct ssp_event ev = { .kind = SSP_EV_OTHER, .lib = m[2], .timestamp = timestamp, .raw = m };
        size_t used = 0;

        ev.v[0] = m[2];
        switch (m[2]) {
        case SSP_LIB_HR_BATCH:
        case SSP_LIB_HR_BATCH_NW:
            used = heartrate(m, len, &ev, fn, arg);
            break;
        case SSP_LIB_PEDOMETER:
            used = pedometer(m, len, &ev, fn, arg);
            break;
        case SSP_LIB_WRIST_UP:
            used = len >= 10 ? 10 : 0;
            ev.kind = SSP_EV_WRIST_UP;
            break;
        case SSP_LIB_LLOB:
            used = 4;
            ev.kind = SSP_EV_WORN;
            ev.v[0] = m[3] == 1;
            break;
        }
        if (used && (ev.kind == SSP_EV_WRIST_UP || ev.kind == SSP_EV_WORN)) {
            ev.raw_len = used;
            fn(&ev, arg);
        }
        if (!used) { /* the length of an unknown one is unknown too */
            ev.kind = SSP_EV_OTHER;
            ev.v[0] = m[2];
            ev.raw_len = len;
            fn(&ev, arg);
            return;
        }
        m += used;
        len -= used;
    }
}
