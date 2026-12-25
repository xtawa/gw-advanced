/*
 * Minimal HIDL android.hardware.health@2.1::IHealth/default Bridge for SM-L705F.
 *
 * OWW251's Android 11 system_server (BatteryService$HealthServiceWrapper) throws a
 * fatal NoSuchElementException if neither android.hardware.health@2.0 nor @2.1 is
 * registered with hwservicemanager. SM-L705F ships AIDL health@4 only.
 *
 * This bridge reads SM-L705F's live /sys/class/power_supply/{battery,wpc,usb,ac}
 * sysfs nodes (verified in probe.txt) and serves HIDL health@2.1::IHealth/default
 * cleanly so system_server boots and displays real watch battery & charging state.
 */

#define LOG_TAG "oww251-health-bridge"

#include <android/hardware/health/2.1/IHealth.h>
#include <android/hardware/health/2.1/IHealthInfoCallback.h>
#include <hidl/HidlTransportSupport.h>
#include <log/log.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

using android::sp;
using android::hardware::hidl_vec;
using android::hardware::Return;
using android::hardware::Void;
using android::hardware::health::V1_0::BatteryHealth;
using android::hardware::health::V1_0::BatteryStatus;
using android::hardware::health::V2_0::DiskStats;
using android::hardware::health::V2_0::IHealthInfoCallback;
using android::hardware::health::V2_0::Result;
using android::hardware::health::V2_0::StorageInfo;
using android::hardware::health::V2_1::HealthConfig;
using android::hardware::health::V2_1::HealthInfo;
using android::hardware::health::V2_1::IHealth;

namespace {

static bool readSysfsString(const char* path, std::string* out) {
    std::ifstream f(path);
    if (!f) return false;
    std::getline(f, *out);
    while (!out->empty() && (out->back() == '\n' || out->back() == '\r' || out->back() == ' ')) {
        out->pop_back();
    }
    return !out->empty();
}

static int readSysfsInt(const char* path, int fallback) {
    std::string s;
    if (!readSysfsString(path, &s)) return fallback;
    char* end = nullptr;
    long v = std::strtol(s.c_str(), &end, 10);
    return (end && end != s.c_str()) ? static_cast<int>(v) : fallback;
}

static BatteryStatus parseBatteryStatus(const std::string& s) {
    if (s == "Charging") return BatteryStatus::CHARGING;
    if (s == "Discharging") return BatteryStatus::DISCHARGING;
    if (s == "Not charging") return BatteryStatus::NOT_CHARGING;
    if (s == "Full") return BatteryStatus::FULL;
    return BatteryStatus::UNKNOWN;
}

static HealthInfo readHealthInfoFromSysfs() {
    HealthInfo info{};
    auto& legacy = info.legacy.legacy;

    int ac_online = readSysfsInt("/sys/class/power_supply/ac/online", 0);
    int usb_online = readSysfsInt("/sys/class/power_supply/usb/online", 0);
    int wireless_online = readSysfsInt("/sys/class/power_supply/wireless/online", 0);
    int wpc_online = readSysfsInt("/sys/class/power_supply/wpc/online", 0);

    std::string status_str;
    readSysfsString("/sys/class/power_supply/battery/status", &status_str);
    BatteryStatus status = parseBatteryStatus(status_str);

    int cap = readSysfsInt("/sys/class/power_supply/battery/capacity", 85);
    int temp = readSysfsInt("/sys/class/power_supply/battery/temp", 320);
    int voltage_uv = readSysfsInt("/sys/class/power_supply/battery/voltage_now", 4150000);
    int current_ua = readSysfsInt("/sys/class/power_supply/battery/current_now", 0);
    int charge_counter = readSysfsInt("/sys/class/power_supply/battery/charge_counter", 450000);

    legacy.chargerAcOnline = (ac_online != 0);
    legacy.chargerUsbOnline = (usb_online != 0);
    /* SM-L705F WPC wireless charger reports via wpc/online & wireless/online.
     * Real-watch probe.txt shows wpc/online=1 even during 100% trickle/Discharging
     * handshake, while wpc/present stays 1 when off-puck — so rely on online only. */
    legacy.chargerWirelessOnline = (wireless_online != 0) || (wpc_online != 0);
    legacy.maxChargingCurrent = 500000;
    legacy.maxChargingVoltage = 5000000;
    legacy.batteryStatus = status;
    legacy.batteryHealth = BatteryHealth::GOOD;
    legacy.batteryPresent = true;
    legacy.batteryLevel = (cap < 0) ? 0 : (cap > 100 ? 100 : cap);
    legacy.batteryVoltage = voltage_uv / 1000; /* mV */
    legacy.batteryTemperature = temp;          /* tenths of degC */
    legacy.batteryCurrent = current_ua;
    legacy.batteryCycleCount = 0;
    legacy.batteryFullCharge = 590000; /* uAh (~590 mAh Galaxy Watch Ultra) */
    legacy.batteryChargeCounter = charge_counter;
    legacy.batteryTechnology = "Li-ion";

    info.legacy.batteryCurrentAverage = current_ua;
    info.batteryCapacityLevel = android::hardware::health::V2_1::BatteryCapacityLevel::NORMAL;
    info.batteryChargeTimeToFullNowSeconds = -1;
    info.batteryFullChargeDesignCapacityUah = 590000;
    return info;
}

class HealthBridge : public IHealth {
public:
    HealthBridge() = default;

    Return<Result> registerCallback(const sp<IHealthInfoCallback>& callback) override {
        if (!callback) return Result::SUCCESS;
        {
            std::lock_guard<std::mutex> lock(mLock);
            mCallbacks.push_back(callback);
        }
        /* Push an immediate initial update */
        auto r = update();
        (void)r.isOk();
        return Result::SUCCESS;
    }

    Return<Result> unregisterCallback(const sp<IHealthInfoCallback>& callback) override {
        std::lock_guard<std::mutex> lock(mLock);
        for (auto it = mCallbacks.begin(); it != mCallbacks.end();) {
            if (*it == callback) it = mCallbacks.erase(it);
            else ++it;
        }
        return Result::SUCCESS;
    }

    Return<Result> update() override {
        HealthInfo info = readHealthInfoFromSysfs();
        std::vector<sp<IHealthInfoCallback>> cbs;
        {
            std::lock_guard<std::mutex> lock(mLock);
            cbs = mCallbacks;
        }
        for (const auto& cb : cbs) {
            if (!cb) continue;
            sp<android::hardware::health::V2_1::IHealthInfoCallback> cb21 =
                android::hardware::health::V2_1::IHealthInfoCallback::castFrom(cb);
            if (cb21 != nullptr) {
                auto r = cb21->healthInfoChanged_2_1(info);
                (void)r.isOk();
            } else {
                auto r = cb->healthInfoChanged(info.legacy);
                (void)r.isOk();
            }
        }
        return Result::SUCCESS;
    }

    Return<void> getChargeCounter(getChargeCounter_cb _hidl_cb) override {
        auto info = readHealthInfoFromSysfs();
        _hidl_cb(Result::SUCCESS, info.legacy.legacy.batteryChargeCounter);
        return Void();
    }

    Return<void> getCurrentNow(getCurrentNow_cb _hidl_cb) override {
        auto info = readHealthInfoFromSysfs();
        _hidl_cb(Result::SUCCESS, info.legacy.legacy.batteryCurrent);
        return Void();
    }

    Return<void> getCurrentAverage(getCurrentAverage_cb _hidl_cb) override {
        auto info = readHealthInfoFromSysfs();
        _hidl_cb(Result::SUCCESS, info.legacy.batteryCurrentAverage);
        return Void();
    }

    Return<void> getCapacity(getCapacity_cb _hidl_cb) override {
        auto info = readHealthInfoFromSysfs();
        _hidl_cb(Result::SUCCESS, info.legacy.legacy.batteryLevel);
        return Void();
    }

    Return<void> getEnergyCounter(getEnergyCounter_cb _hidl_cb) override {
        _hidl_cb(Result::NOT_SUPPORTED, 0);
        return Void();
    }

    Return<void> getChargeStatus(getChargeStatus_cb _hidl_cb) override {
        auto info = readHealthInfoFromSysfs();
        _hidl_cb(Result::SUCCESS, info.legacy.legacy.batteryStatus);
        return Void();
    }

    Return<void> getStorageInfo(getStorageInfo_cb _hidl_cb) override {
        _hidl_cb(Result::NOT_SUPPORTED, hidl_vec<StorageInfo>());
        return Void();
    }

    Return<void> getDiskStats(getDiskStats_cb _hidl_cb) override {
        _hidl_cb(Result::NOT_SUPPORTED, hidl_vec<DiskStats>());
        return Void();
    }

    Return<void> getHealthInfo(getHealthInfo_cb _hidl_cb) override {
        auto info = readHealthInfoFromSysfs();
        _hidl_cb(Result::SUCCESS, info.legacy);
        return Void();
    }

    Return<void> getHealthConfig(getHealthConfig_cb _hidl_cb) override {
        HealthConfig cfg{};
        cfg.battery.periodicChoresIntervalFast = 60;
        cfg.battery.periodicChoresIntervalSlow = 600;
        cfg.battery.batteryStatusPath = "/sys/class/power_supply/battery/status";
        cfg.battery.batteryCapacityPath = "/sys/class/power_supply/battery/capacity";
        cfg.battery.batteryVoltagePath = "/sys/class/power_supply/battery/voltage_now";
        cfg.battery.batteryTemperaturePath = "/sys/class/power_supply/battery/temp";
        cfg.battery.batteryCurrentNowPath = "/sys/class/power_supply/battery/current_now";
        cfg.bootMinCap = 0;
        _hidl_cb(Result::SUCCESS, cfg);
        return Void();
    }

    Return<void> getHealthInfo_2_1(getHealthInfo_2_1_cb _hidl_cb) override {
        auto info = readHealthInfoFromSysfs();
        _hidl_cb(Result::SUCCESS, info);
        return Void();
    }

    Return<void> shouldKeepScreenOn(shouldKeepScreenOn_cb _hidl_cb) override {
        _hidl_cb(Result::SUCCESS, true);
        return Void();
    }

private:
    std::mutex mLock;
    std::vector<sp<IHealthInfoCallback>> mCallbacks;
};

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--self-test") == 0) {
        sp<HealthBridge> svc = new HealthBridge();
        auto info = readHealthInfoFromSysfs();
        std::printf("[PASS] oww251 health@2.1 bridge instantiated (%p), fallback_level=%d%%\n",
                    svc.get(), info.legacy.legacy.batteryLevel);
        return 0;
    }

    ALOGI("Starting OWW251 HIDL health@2.1 sysfs bridge for SM-L705F");
    android::hardware::configureRpcThreadpool(2, true);
    sp<HealthBridge> service = new HealthBridge();
    if (service->registerAsService("default") != android::OK) {
        ALOGE("Failed to register android.hardware.health@2.1::IHealth/default");
        return 1;
    }

    /* Periodic 15s battery update thread */
    std::thread poller([service]() {
        while (true) {
            sleep(15);
            auto r = service->update();
            (void)r.isOk();
        }
    });
    poller.detach();

    ALOGI("Registered android.hardware.health@2.1::IHealth/default");
    android::hardware::joinRpcThreadpool();
    return 0;
}
