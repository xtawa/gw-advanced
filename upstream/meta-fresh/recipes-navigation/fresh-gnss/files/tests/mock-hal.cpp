// A GNSS HAL that answers without a receiver, on hidl-gen's headers and the
// vendor's own stub libraries. Runs in the Android container in place of the
// real one. Built by build-android.sh.
//
//   mock-hal [normal|nofix|silent|refuse|die] ; writes what it gets to $MOCK_LOG
//
// SPDX-License-Identifier: GPL-2.0-or-later
#include <android/hardware/gnss/2.1/IGnss.h>
#include <hidl/HidlTransportSupport.h>

#include <atomic>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <thread>
#include <unistd.h>

using namespace android;
using namespace android::hardware;
namespace V1_0 = android::hardware::gnss::V1_0;
namespace V1_1 = android::hardware::gnss::V1_1;
namespace V2_0 = android::hardware::gnss::V2_0;
namespace V2_1 = android::hardware::gnss::V2_1;
namespace corrections = android::hardware::gnss::measurement_corrections;
namespace visibility = android::hardware::gnss::visibility_control;

static const char *mode = "normal";
static FILE *log_file;

#define LOG(...) (fprintf(log_file, __VA_ARGS__), fputc('\n', log_file), fflush(log_file))
#define CALL(x) do { auto r = x; if (!r.isOk()) LOG("%s: %s", #x, r.description().c_str()); } while (0)
#define NONE(type, name) Return<sp<type>> name() override { return sp<type>(nullptr); }

struct Gnss : V2_1::IGnss {
    sp<V2_1::IGnssCallback> cb;
    std::atomic<bool> run{false};
    std::thread thread;

    Return<bool> setCallback(const sp<V1_0::IGnssCallback> &) override { return false; }
    Return<bool> setCallback_1_1(const sp<V1_1::IGnssCallback> &) override { return false; }
    Return<bool> setCallback_2_0(const sp<V2_0::IGnssCallback> &) override { return false; }
    Return<bool> setCallback_2_1(const sp<V2_1::IGnssCallback> &c) override
    {
        LOG("setCallback_2_1 %d", c != nullptr);
        cb = c;
        if (cb == nullptr || !strcmp(mode, "refuse"))
            return false;
        CALL(cb->interfaceChain([](const hidl_vec<hidl_string> &v) { for (auto &s : v) LOG(" %s", s.c_str()); }));
        CALL(cb->gnssSetCapabilitiesCb_2_1(0x3c6));
        CALL(cb->gnssNameCb("mock"));
        CALL(cb->gnssSetSystemInfoCb({2016}));
        return true;
    }
    Return<bool> start() override
    {
        LOG("start");
        if (strcmp(mode, "silent") && !run.exchange(true)) {
            if (thread.joinable())
                thread.join();
            thread = std::thread([this] { loop(); });
        }
        return true;
    }
    Return<bool> stop() override
    {
        LOG("stop");
        run = false;
        if (thread.joinable())
            thread.join();
        return true;
    }
    Return<void> cleanup() override { LOG("cleanup"); return Void(); }
    Return<bool> injectTime(int64_t t, int64_t ref, int32_t u) override
    {
        LOG("injectTime %lld %lld %d", (long long)t, (long long)ref, u);
        return true;
    }
    Return<bool> injectLocation(double lat, double lon, float acc) override
    {
        LOG("injectLocation %.7f %.7f %.2f", lat, lon, acc);
        return true;
    }
    Return<void> deleteAidingData(V1_0::IGnss::GnssAidingData f) override
    {
        LOG("deleteAidingData %x", (unsigned)f);
        return Void();
    }
    Return<bool> setPositionMode(V1_0::IGnss::GnssPositionMode, V1_0::IGnss::GnssPositionRecurrence, uint32_t,
                                 uint32_t, uint32_t) override { return false; }
    Return<bool> setPositionMode_1_1(V1_0::IGnss::GnssPositionMode m, V1_0::IGnss::GnssPositionRecurrence r, uint32_t i,
                                     uint32_t a, uint32_t t, bool low) override
    {
        LOG("setPositionMode_1_1 %d %d %u %u %u %d", (int)m, (int)r, i, a, t, low);
        return true;
    }
    Return<bool> injectBestLocation(const V1_0::GnssLocation &) override { return true; }
    Return<bool> injectBestLocation_2_0(const V2_0::GnssLocation &) override { return true; }
    NONE(V1_0::IAGnssRil, getExtensionAGnssRil)
    NONE(V1_0::IGnssGeofencing, getExtensionGnssGeofencing)
    NONE(V1_0::IAGnss, getExtensionAGnss)
    NONE(V1_0::IGnssNi, getExtensionGnssNi)
    NONE(V1_0::IGnssMeasurement, getExtensionGnssMeasurement)
    NONE(V1_0::IGnssNavigationMessage, getExtensionGnssNavigationMessage)
    NONE(V1_0::IGnssXtra, getExtensionXtra)
    NONE(V1_0::IGnssConfiguration, getExtensionGnssConfiguration)
    NONE(V1_0::IGnssDebug, getExtensionGnssDebug)
    NONE(V1_0::IGnssBatching, getExtensionGnssBatching)
    NONE(V1_1::IGnssConfiguration, getExtensionGnssConfiguration_1_1)
    NONE(V1_1::IGnssMeasurement, getExtensionGnssMeasurement_1_1)
    NONE(V2_0::IGnssConfiguration, getExtensionGnssConfiguration_2_0)
    NONE(V2_0::IGnssDebug, getExtensionGnssDebug_2_0)
    NONE(V2_0::IAGnss, getExtensionAGnss_2_0)
    NONE(V2_0::IAGnssRil, getExtensionAGnssRil_2_0)
    NONE(V2_0::IGnssMeasurement, getExtensionGnssMeasurement_2_0)
    NONE(corrections::V1_0::IMeasurementCorrections, getExtensionMeasurementCorrections)
    NONE(visibility::V1_0::IGnssVisibilityControl, getExtensionVisibilityControl)
    NONE(V2_0::IGnssBatching, getExtensionGnssBatching_2_0)
    NONE(V2_1::IGnssMeasurement, getExtensionGnssMeasurement_2_1)
    NONE(V2_1::IGnssConfiguration, getExtensionGnssConfiguration_2_1)
    NONE(corrections::V1_1::IMeasurementCorrections, getExtensionMeasurementCorrections_1_1)
    NONE(V2_1::IGnssAntennaInfo, getExtensionGnssAntennaInfo)

    void satellites(int n)
    {
        V1_0::IGnssCallback::GnssSvInfo a{};
        a.svid = 17;
        a.constellation = V1_0::GnssConstellationType::GPS;
        a.cN0Dbhz = 41.5f;
        a.elevationDegrees = 60;
        a.azimuthDegrees = 123.25f;
        a.carrierFrequencyHz = 1575420000.f;
        a.svFlag = 0x4 | 0x8;
        if (n % 3 == 0) {
            V1_0::IGnssCallback::GnssSvStatus s{};
            s.numSvs = 2;
            s.gnssSvList[0] = s.gnssSvList[1] = a;
            s.gnssSvList[1].svid = -5;
            s.gnssSvList[1].svFlag = 0;
            CALL(cb->gnssSvStatusCb(s));
        } else if (n % 3 == 1) {
            hidl_vec<V2_0::IGnssCallback::GnssSvInfo> v;
            v.resize(3);
            for (int i = 0; i < 3; i++) {
                v[i].v1_0 = a;
                v[i].v1_0.svid = 100 + i;
                v[i].constellation = V2_0::GnssConstellationType::GALILEO;
            }
            CALL(cb->gnssSvStatusCb_2_0(v));
        } else {
            hidl_vec<V2_1::IGnssCallback::GnssSvInfo> v;
            v.resize(4);
            for (int i = 0; i < 4; i++) {
                v[i].v2_0.v1_0 = a;
                v[i].v2_0.v1_0.svid = 200 + i;
                v[i].v2_0.v1_0.svFlag = i ? 0 : 0x4;
                v[i].v2_0.constellation = V2_0::GnssConstellationType::BEIDOU;
                v[i].basebandCN0DbHz = 37;
            }
            CALL(cb->gnssSvStatusCb_2_1(v));
        }
    }

    void position(int n)
    {
        V2_0::GnssLocation l{};
        l.v1_0.gnssLocationFlags = 0xff;
        l.v1_0.latitudeDegrees = 52.2296756 + n * 1e-5;
        l.v1_0.longitudeDegrees = -21.0122287;
        l.v1_0.altitudeMeters = 592.3;
        l.v1_0.speedMetersPerSec = 7.5f;
        l.v1_0.bearingDegrees = 271.5f;
        l.v1_0.horizontalAccuracyMeters = 3.25f;
        l.v1_0.verticalAccuracyMeters = 6.5f;
        l.v1_0.speedAccuracyMetersPerSecond = 0.5f;
        l.v1_0.bearingAccuracyDegrees = 10;
        l.v1_0.timestamp = 1795000000000LL + n * 1000;
        l.elapsedRealtime.flags = 3;
        l.elapsedRealtime.timestampNs = 12345;
        if (n & 1)
            CALL(cb->gnssLocationCb_2_0(l));
        else
            CALL(cb->gnssLocationCb(l.v1_0));
    }

    void loop()
    {
        CALL(cb->gnssStatusCb(V1_0::IGnssCallback::GnssStatusValue::ENGINE_ON));
        CALL(cb->gnssRequestTimeCb());
        CALL(cb->gnssRequestLocationCb_2_0(true, false));
        CALL(cb->gnssAcquireWakelockCb());
        for (int n = 1; run; n++, sleep(1)) {
            satellites(n);
            CALL(cb->gnssNmeaCb(1795000000000LL + n,
                                "$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*47\r\n"));
            CALL(cb->gnssNmeaCb(1795000000000LL + n, "$GPGGA,broken*00\r\n"));
            if (n > 3 && strcmp(mode, "nofix"))
                position(n);
            if (n == 6 && !strcmp(mode, "die")) {
                LOG("dying");
                _exit(1);
            }
        }
        CALL(cb->gnssReleaseWakelockCb());
        CALL(cb->gnssStatusCb(V1_0::IGnssCallback::GnssStatusValue::ENGINE_OFF));
    }
};

int main(int argc, char **argv)
{
    const char *f = getenv("MOCK_LOG");
    if (argc > 1)
        mode = argv[1];
    log_file = fopen(f ? f : "/data/mock.log", "ae");
    if (!log_file)
        return 1;
    configureRpcThreadpool(4, true);
    sp<Gnss> gnss = new Gnss;
    LOG("%s: registered %d", mode, (int)gnss->registerAsService());
    joinRpcThreadpool();
}
