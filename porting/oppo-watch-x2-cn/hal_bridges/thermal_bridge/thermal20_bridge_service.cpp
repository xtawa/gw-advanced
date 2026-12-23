/*
 * HIDL android.hardware.thermal@2.0::IThermal/default Linux Sysfs Bridge
 * Target: China OPPO Watch X2 (OWW251, Android 11) on Galaxy Watch Ultra (SM-L705F, Exynos W1000).
 *
 * Reads live Exynos W1000 /sys/class/thermal/thermal_zone*, /sys/class/power_supply/battery/temp,
 * and /sys/class/thermal/cooling_device* nodes directly (zero Android 16 thermal APEX dependency).
 * Implements IThermal@2.0 (which inherits @1.0), serving both libandroid_servers.so (@1.0) and
 * ThermalManagerService (@2.0).
 */

#define LOG_TAG "oww251-thermal-bridge"

#include <android/hardware/thermal/2.0/IThermal.h>
#include <dirent.h>
#include <hidl/HidlTransportSupport.h>
#include <log/log.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

using android::sp;
using android::hardware::hidl_vec;
using android::hardware::Return;
using android::hardware::Void;
using android::hardware::thermal::V1_0::CpuUsage;
using android::hardware::thermal::V1_0::ThermalStatus;
using android::hardware::thermal::V1_0::ThermalStatusCode;
using android::hardware::thermal::V2_0::CoolingDevice;
using android::hardware::thermal::V2_0::CoolingType;
using android::hardware::thermal::V2_0::IThermal;
using android::hardware::thermal::V2_0::IThermalChangedCallback;
using android::hardware::thermal::V2_0::Temperature;
using android::hardware::thermal::V2_0::TemperatureThreshold;
using android::hardware::thermal::V2_0::TemperatureType;
using android::hardware::thermal::V2_0::ThrottlingSeverity;

namespace {

static bool readLine(const std::string& path, std::string* out) {
    std::ifstream f(path);
    if (!f) return false;
    std::getline(f, *out);
    while (!out->empty() && (out->back() == '\n' || out->back() == '\r' || out->back() == ' ')) {
        out->pop_back();
    }
    return !out->empty();
}

static bool readLong(const std::string& path, long* out) {
    std::string s;
    if (!readLine(path, &s)) return false;
    char* end = nullptr;
    long v = std::strtol(s.c_str(), &end, 10);
    if (!end || end == s.c_str()) return false;
    *out = v;
    return true;
}

static std::string toUpper(std::string s) {
    for (char& c : s) {
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    }
    return s;
}

static TemperatureType classifyThermalZone(const std::string& raw_name) {
    std::string u = toUpper(raw_name);
    if (u.find("BAT") != std::string::npos) return TemperatureType::BATTERY;
    if (u.find("GPU") != std::string::npos || u.find("G3D") != std::string::npos) return TemperatureType::GPU;
    if (u.find("BIG") != std::string::npos || u.find("LIT") != std::string::npos ||
        u.find("CPU") != std::string::npos || u.find("CL0") != std::string::npos ||
        u.find("CL1") != std::string::npos) {
        return TemperatureType::CPU;
    }
    if (u.find("USB") != std::string::npos || u.find("WPC") != std::string::npos) return TemperatureType::USB_PORT;
    if (u.find("PA") != std::string::npos || u.find("MODEM") != std::string::npos) return TemperatureType::POWER_AMPLIFIER;
    return TemperatureType::SKIN;
}

static ThrottlingSeverity computeSeverity(TemperatureType type, float temp_c) {
    float severe = (type == TemperatureType::CPU || type == TemperatureType::GPU) ? 85.0f : 48.0f;
    float light = severe - 12.0f;
    float moderate = severe - 6.0f;
    float critical = severe + 6.0f;
    float emergency = severe + 10.0f;
    float shutdown = severe + 14.0f;
    if (temp_c >= shutdown) return ThrottlingSeverity::SHUTDOWN;
    if (temp_c >= emergency) return ThrottlingSeverity::EMERGENCY;
    if (temp_c >= critical) return ThrottlingSeverity::CRITICAL;
    if (temp_c >= severe) return ThrottlingSeverity::SEVERE;
    if (temp_c >= moderate) return ThrottlingSeverity::MODERATE;
    if (temp_c >= light) return ThrottlingSeverity::LIGHT;
    return ThrottlingSeverity::NONE;
}

static std::vector<Temperature> readAllTemperatures() {
    std::vector<Temperature> out;
    bool has_battery = false;

    DIR* d = opendir("/sys/class/thermal");
    if (d) {
        while (struct dirent* de = readdir(d)) {
            if (std::strncmp(de->d_name, "thermal_zone", 12) != 0) continue;
            std::string base = std::string("/sys/class/thermal/") + de->d_name;
            std::string ztype;
            long raw_temp = 0;
            if (!readLine(base + "/type", &ztype) || !readLong(base + "/temp", &raw_temp)) continue;
            float temp_c = (std::abs(raw_temp) > 1000) ? (raw_temp / 1000.0f) : static_cast<float>(raw_temp);
            Temperature t{};
            t.type = classifyThermalZone(ztype);
            t.name = ztype;
            t.value = temp_c;
            t.throttlingStatus = computeSeverity(t.type, temp_c);
            if (t.type == TemperatureType::BATTERY) has_battery = true;
            out.push_back(t);
        }
        closedir(d);
    }

    if (!has_battery) {
        long bat_deci = 320;
        if (readLong("/sys/class/power_supply/battery/temp", &bat_deci)) {
            Temperature t{};
            t.type = TemperatureType::BATTERY;
            t.name = "battery";
            t.value = bat_deci / 10.0f;
            t.throttlingStatus = computeSeverity(TemperatureType::BATTERY, t.value);
            out.push_back(t);
        }
    }
    return out;
}

static std::vector<CoolingDevice> readAllCoolingDevices() {
    std::vector<CoolingDevice> out;
    DIR* d = opendir("/sys/class/thermal");
    if (!d) return out;
    while (struct dirent* de = readdir(d)) {
        if (std::strncmp(de->d_name, "cooling_device", 14) != 0) continue;
        std::string base = std::string("/sys/class/thermal/") + de->d_name;
        std::string ctype;
        long cur = 0;
        if (!readLine(base + "/type", &ctype)) continue;
        (void)readLong(base + "/cur_state", &cur);
        std::string u = toUpper(ctype);
        CoolingDevice cd{};
        cd.name = ctype;
        cd.value = static_cast<uint64_t>(cur > 0 ? cur : 0);
        if (u.find("CPU") != std::string::npos) cd.type = CoolingType::CPU;
        else if (u.find("GPU") != std::string::npos || u.find("G3D") != std::string::npos) cd.type = CoolingType::GPU;
        else if (u.find("BAT") != std::string::npos || u.find("CHG") != std::string::npos) cd.type = CoolingType::BATTERY;
        else cd.type = CoolingType::COMPONENT;
        out.push_back(cd);
    }
    closedir(d);
    return out;
}

class Thermal20Bridge : public IThermal {
public:
    /* @1.0 methods */
    Return<void> getTemperatures(getTemperatures_cb _hidl_cb) override {
        auto cur = readAllTemperatures();
        std::vector<android::hardware::thermal::V1_0::Temperature> v1;
        v1.reserve(cur.size());
        for (const auto& t : cur) {
            android::hardware::thermal::V1_0::Temperature o{};
            o.type = static_cast<android::hardware::thermal::V1_0::TemperatureType>(t.type);
            o.name = t.name;
            o.currentValue = t.value;
            o.throttlingThreshold = (t.type == TemperatureType::CPU || t.type == TemperatureType::GPU) ? 85.0f : 48.0f;
            o.shutdownThreshold = o.throttlingThreshold + 14.0f;
            o.vrThrottlingThreshold = o.throttlingThreshold;
            v1.push_back(o);
        }
        ThermalStatus st{ThermalStatusCode::SUCCESS, ""};
        hidl_vec<android::hardware::thermal::V1_0::Temperature> out;
        out.setToExternal(v1.data(), v1.size());
        _hidl_cb(st, out);
        return Void();
    }

    Return<void> getCpuUsages(getCpuUsages_cb _hidl_cb) override {
        ThermalStatus st{ThermalStatusCode::SUCCESS, ""};
        _hidl_cb(st, hidl_vec<CpuUsage>());
        return Void();
    }

    Return<void> getCoolingDevices(getCoolingDevices_cb _hidl_cb) override {
        ThermalStatus st{ThermalStatusCode::SUCCESS, ""};
        _hidl_cb(st, hidl_vec<android::hardware::thermal::V1_0::CoolingDevice>());
        return Void();
    }

    /* @2.0 methods */
    Return<void> getCurrentTemperatures(bool filterType,
                                        TemperatureType type,
                                        getCurrentTemperatures_cb _hidl_cb) override {
        auto all = readAllTemperatures();
        std::vector<Temperature> filtered;
        for (const auto& t : all) {
            if (!filterType || t.type == type) filtered.push_back(t);
        }
        ThermalStatus st{ThermalStatusCode::SUCCESS, ""};
        hidl_vec<Temperature> out;
        out.setToExternal(filtered.data(), filtered.size());
        _hidl_cb(st, out);
        return Void();
    }

    Return<void> getTemperatureThresholds(bool filterType,
                                          TemperatureType type,
                                          getTemperatureThresholds_cb _hidl_cb) override {
        auto all = readAllTemperatures();
        std::vector<TemperatureThreshold> out;
        for (const auto& t : all) {
            if (filterType && t.type != type) continue;
            TemperatureThreshold th{};
            th.type = t.type;
            th.name = t.name;
            float severe = (t.type == TemperatureType::CPU || t.type == TemperatureType::GPU) ? 85.0f : 48.0f;
            for (size_t i = 0; i < th.coldThrottlingThresholds.size(); i++) {
                th.coldThrottlingThresholds[i] = NAN;
            }
            th.hotThrottlingThresholds[static_cast<size_t>(ThrottlingSeverity::NONE)] = NAN;
            th.hotThrottlingThresholds[static_cast<size_t>(ThrottlingSeverity::LIGHT)] = severe - 12.0f;
            th.hotThrottlingThresholds[static_cast<size_t>(ThrottlingSeverity::MODERATE)] = severe - 6.0f;
            th.hotThrottlingThresholds[static_cast<size_t>(ThrottlingSeverity::SEVERE)] = severe;
            th.hotThrottlingThresholds[static_cast<size_t>(ThrottlingSeverity::CRITICAL)] = severe + 6.0f;
            th.hotThrottlingThresholds[static_cast<size_t>(ThrottlingSeverity::EMERGENCY)] = severe + 10.0f;
            th.hotThrottlingThresholds[static_cast<size_t>(ThrottlingSeverity::SHUTDOWN)] = severe + 14.0f;
            th.vrThrottlingThreshold = severe;
            out.push_back(th);
        }
        ThermalStatus st{ThermalStatusCode::SUCCESS, ""};
        hidl_vec<TemperatureThreshold> hvec;
        hvec.setToExternal(out.data(), out.size());
        _hidl_cb(st, hvec);
        return Void();
    }

    Return<void> registerThermalChangedCallback(const sp<IThermalChangedCallback>& cb,
                                                bool filterType,
                                                TemperatureType type,
                                                registerThermalChangedCallback_cb _hidl_cb) override {
        if (cb) {
            std::lock_guard<std::mutex> g(mLock);
            mCbs.push_back({cb, filterType, type});
        }
        _hidl_cb(ThermalStatus{ThermalStatusCode::SUCCESS, ""});
        return Void();
    }

    Return<void> unregisterThermalChangedCallback(const sp<IThermalChangedCallback>& cb,
                                                  unregisterThermalChangedCallback_cb _hidl_cb) override {
        std::lock_guard<std::mutex> g(mLock);
        mCbs.erase(std::remove_if(mCbs.begin(), mCbs.end(),
                                  [&](const CbEntry& e) { return e.cb == cb; }),
                   mCbs.end());
        _hidl_cb(ThermalStatus{ThermalStatusCode::SUCCESS, ""});
        return Void();
    }

    Return<void> getCurrentCoolingDevices(bool filterType,
                                          CoolingType type,
                                          getCurrentCoolingDevices_cb _hidl_cb) override {
        auto all = readAllCoolingDevices();
        std::vector<CoolingDevice> filtered;
        for (const auto& c : all) {
            if (!filterType || c.type == type) filtered.push_back(c);
        }
        ThermalStatus st{ThermalStatusCode::SUCCESS, ""};
        hidl_vec<CoolingDevice> hvec;
        hvec.setToExternal(filtered.data(), filtered.size());
        _hidl_cb(st, hvec);
        return Void();
    }

private:
    struct CbEntry {
        sp<IThermalChangedCallback> cb;
        bool filter;
        TemperatureType type;
    };
    std::mutex mLock;
    std::vector<CbEntry> mCbs;
};

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--self-test") == 0) {
        if (classifyThermalZone("BIG") != TemperatureType::CPU ||
            classifyThermalZone("G3D") != TemperatureType::GPU ||
            classifyThermalZone("battery") != TemperatureType::BATTERY ||
            computeSeverity(TemperatureType::CPU, 45.0f) != ThrottlingSeverity::NONE ||
            computeSeverity(TemperatureType::CPU, 86.0f) != ThrottlingSeverity::SEVERE) {
            std::fprintf(stderr, "[FAIL] thermal classification/severity self-test failed\n");
            return 1;
        }
        sp<IThermal> svc = new Thermal20Bridge();
        std::printf("[PASS] oww251 thermal@2.0 sysfs bridge instantiated (%p) + zone/severity logic OK\n",
                    svc.get());
        return 0;
    }

    ALOGI("Starting OWW251 HIDL thermal@2.0 Linux sysfs bridge for SM-L705F");
    android::hardware::configureRpcThreadpool(2, true);
    sp<IThermal> service = new Thermal20Bridge();
    if (service->registerAsService("default") != android::OK) {
        ALOGE("Failed to register android.hardware.thermal@2.0::IThermal/default");
        return 1;
    }
    ALOGI("Registered android.hardware.thermal@2.0::IThermal/default");
    android::hardware::joinRpcThreadpool();
    return 0;
}
