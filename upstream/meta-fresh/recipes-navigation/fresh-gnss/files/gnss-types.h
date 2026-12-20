/*
 * Data of android.hardware.gnss@1.0 to @2.1 as it travels over hwbinder, and
 * the transaction codes. From AOSP's hardware/interfaces/gnss/(version)/(name).hal;
 * tests/ compares them with what hidl-gen generates from the same files.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef GNSS_TYPES_H
#define GNSS_TYPES_H

#include <assert.h>
#include <stddef.h>
#include <stdint.h>

#define GNSS_PKG(v) "android.hardware.gnss@" v "::"

/* IGnss */
enum {
    GNSS_START = 2,
    GNSS_STOP = 3,
    GNSS_CLEANUP = 4,
    GNSS_INJECT_TIME = 5,
    GNSS_INJECT_LOCATION = 6,
    GNSS_DELETE_AIDING_DATA = 7,
    GNSS_LAST_1_0 = 18,
    GNSS_SET_POSITION_MODE_1_1 = 20,
    GNSS_LAST_1_1 = 23,
    GNSS_LAST_2_0 = 33,
    GNSS_SET_CALLBACK_2_1 = 34,
    GNSS_LAST_2_1 = 38,
};

/* IGnssCallback */
enum {
    GNSS_CB_LOCATION = 1,
    GNSS_CB_STATUS = 2,
    GNSS_CB_SV_STATUS = 3,
    GNSS_CB_NMEA = 4,
    GNSS_CB_CAPABILITIES = 5,
    GNSS_CB_ACQUIRE_WAKELOCK = 6,
    GNSS_CB_RELEASE_WAKELOCK = 7,
    GNSS_CB_REQUEST_TIME = 8,
    GNSS_CB_SYSTEM_INFO = 9,
    GNSS_CB_NAME = 10,
    GNSS_CB_REQUEST_LOCATION = 11,
    GNSS_CB_CAPABILITIES_2_0 = 12,
    GNSS_CB_LOCATION_2_0 = 13,
    GNSS_CB_REQUEST_LOCATION_2_0 = 14,
    GNSS_CB_SV_STATUS_2_0 = 15,
    GNSS_CB_CAPABILITIES_2_1 = 16,
    GNSS_CB_SV_STATUS_2_1 = 17,
};

enum { GNSS_POSITION_MODE_STANDALONE = 0, GNSS_RECURRENCE_PERIODIC = 0 };

/* IGnssCallback.GnssStatusValue */
enum {
    GNSS_STATUS_NONE,
    GNSS_STATUS_SESSION_BEGIN,
    GNSS_STATUS_SESSION_END,
    GNSS_STATUS_ENGINE_ON,
    GNSS_STATUS_ENGINE_OFF,
};

/* GnssLocationFlags */
enum {
    GNSS_HAS_LAT_LONG = 0x01,
    GNSS_HAS_ALTITUDE = 0x02,
    GNSS_HAS_SPEED = 0x04,
    GNSS_HAS_BEARING = 0x08,
    GNSS_HAS_H_ACC = 0x10,
    GNSS_HAS_V_ACC = 0x20,
    GNSS_HAS_S_ACC = 0x40,
    GNSS_HAS_B_ACC = 0x80,
};

enum { GNSS_SV_USED_IN_FIX = 4, GNSS_SV_HAS_FREQUENCY = 8 };

struct gnss_location {
    uint16_t flags;
    _Alignas(8) double lat;
    double lon;
    double alt;        /* m above the WGS84 ellipsoid */
    float speed;       /* m/s */
    float bearing;     /* degrees */
    float h_acc, v_acc, s_acc, b_acc;
    _Alignas(8) int64_t time; /* UTC, ms */
};

struct gnss_location_2_0 {
    struct gnss_location v1_0;
    uint16_t elapsed_flags;
    _Alignas(8) uint64_t elapsed_ns;
    uint64_t elapsed_uncertainty_ns;
};

struct gnss_sv {
    int16_t svid;
    uint8_t constellation;
    float cn0, elevation, azimuth, frequency;
    uint8_t flags;
};

struct gnss_sv_status {
    uint32_t count;
    struct gnss_sv sv[64];
};

struct gnss_sv_2_0 {
    struct gnss_sv v1_0;
    uint8_t constellation; /* replaces the one in v1_0 */
};

struct gnss_sv_2_1 {
    struct gnss_sv_2_0 v2_0;
    _Alignas(8) double baseband_cn0;
};

static_assert(sizeof(struct gnss_location) == 64, "GnssLocation 1.0");
static_assert(offsetof(struct gnss_location, speed) == 32, "GnssLocation.speed");
static_assert(offsetof(struct gnss_location, time) == 56, "GnssLocation.timestamp");
static_assert(sizeof(struct gnss_location_2_0) == 88, "GnssLocation 2.0");
static_assert(offsetof(struct gnss_location_2_0, elapsed_ns) == 72, "ElapsedRealtime");
static_assert(sizeof(struct gnss_sv) == 24, "GnssSvInfo 1.0");
static_assert(sizeof(struct gnss_sv_status) == 1540, "GnssSvStatus 1.0");
static_assert(sizeof(struct gnss_sv_2_0) == 28, "GnssSvInfo 2.0");
static_assert(sizeof(struct gnss_sv_2_1) == 40, "GnssSvInfo 2.1");
static_assert(offsetof(struct gnss_sv_2_1, baseband_cn0) == 32, "basebandCN0DbHz");

#endif
