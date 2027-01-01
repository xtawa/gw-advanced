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
#include <cerrno>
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
    errno = 0;
    char* end = nullptr;
    long v = std::strtol(s.c_str(), &end, 10);
    if (errno == ERANGE || !end || end == s.c_str() || *end != '\0') return false;
    *out = v;
    return true;
}

// BEGIN GW_V050_HOST_TESTABLE_THERMAL
struct ThermalThresholds {
    float light;
    float moderate;
    float severe;
    float critical;
    float emergency;
    float shutdown;
};

static std::string toUpper(std::string s) {
    for (char& c : s) {
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    }
    return s;
}

static bool hasToken(const std::string& upper, const char* tok) {
    const size_t tlen = std::strlen(tok);
    size_t pos = 0;
    while ((pos = upper.find(tok, pos)) != std::string::npos) {
        const bool leftOk = (pos == 0) || !(upper[pos - 1] >= 'A' && upper[pos - 1] <= 'Z');
        const size_t end = pos + tlen;
        const bool rightOk = (end == upper.size()) || !(upper[end] >= 'A' && upper[end] <= 'Z');
        if (leftOk && rightOk) return true;
        pos += 1;
    }
    return false;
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
    if (u.find("USB") != std::string::npos || u.find("WPC") != std::string::npos ||
        u.find("BLK") != std::string::npos || u.find("COIL") != std::string::npos ||
        u.find("CHG") != std::string::npos) {
        return TemperatureType::USB_PORT;
    }
    if (u.find("MODEM") != std::string::npos || hasToken(u, "PA") || hasToken(u, "CP")) {
        return TemperatureType::POWER_AMPLIFIER;
    }
    return TemperatureType::SKIN;
}

/* Normalize Linux /sys/class/thermal/thermal_zone/temp values safely:
 * - Non-BATTERY zones (Exynos TMU BIG/LITTLE/G3D/CP and standard Linux thermal ABI):
 *   always millidegrees C (e.g. 42500 -> 42.5 C, 120 -> 0.12 C, never false SHUTDOWN).
 * - BATTERY thermal zones: |raw| >= 1500 is millidegrees C (power_supply_read_temp),
 *   while |raw| < 1500 is deci-degrees C (e.g. 80 -> 8.0 C, 120 -> 12.0 C, 380 -> 38.0 C,
 *   1000 -> 100.0 C). Uses double magnitude to avoid std::labs(LONG_MIN) UB. */
static float normalizeThermalZoneTempC(TemperatureType type, long raw_temp) {
    if (type == TemperatureType::BATTERY) {
        const double mag = (raw_temp < 0) ? -static_cast<double>(raw_temp) : static_cast<double>(raw_temp);
        if (mag >= 1500.0) return static_cast<float>(static_cast<double>(raw_temp) / 1000.0);
        return static_cast<float>(static_cast<double>(raw_temp) / 10.0);
    }
    return static_cast<float>(static_cast<double>(raw_temp) / 1000.0);
}

/* Broadly relaxed charging/skin thermal thresholds for SM-L705F wireless charging
 * while preserving hard Li-ion and silicon emergency/shutdown safety ceilings.
 * Hardware PMIC (s2mpw05), wireless receiver (cps4019 48 C / forced-ept 49 C),
 * sec-battery (50 C overheat), and Android BatteryService (68 C) remain intact. */
static ThermalThresholds getThermalThresholds(TemperatureType type) {
    switch (type) {
        case TemperatureType::CPU:
        case TemperatureType::GPU:
            return ThermalThresholds{78.0f, 83.0f, 88.0f, 92.0f, 96.0f, 100.0f};
        case TemperatureType::BATTERY:
            return ThermalThresholds{48.5f, 52.0f, 55.0f, 58.0f, 62.0f, 66.0f};
        case TemperatureType::USB_PORT:
            return ThermalThresholds{50.0f, 54.0f, 57.0f, 60.0f, 64.0f, 68.0f};
        case TemperatureType::SKIN:
        case TemperatureType::POWER_AMPLIFIER:
        default:
            return ThermalThresholds{49.0f, 53.0f, 56.0f, 59.0f, 63.0f, 67.0f};
    }
}

static ThrottlingSeverity computeSeverity(TemperatureType type, float temp_c) {
    const ThermalThresholds th = getThermalThresholds(type);
    if (temp_c >= th.shutdown) return ThrottlingSeverity::SHUTDOWN;
    if (temp_c >= th.emergency) return ThrottlingSeverity::EMERGENCY;
    if (temp_c >= th.critical) return ThrottlingSeverity::CRITICAL;
    if (temp_c >= th.severe) return ThrottlingSeverity::SEVERE;
    if (temp_c >= th.moderate) return ThrottlingSeverity::MODERATE;
    if (temp_c >= th.light) return ThrottlingSeverity::LIGHT;
    return ThrottlingSeverity::NONE;
}
// END GW_V050_HOST_TESTABLE_THERMAL

static std::vector<Temperature> readAllTemperatures() {
    std::vector<Temperature> out;
    bool has_battery = false;
    long ps_bat_deci = 0;
    const bool has_ps_bat = readLong("/sys/class/power_supply/battery/temp", &ps_bat_deci);

    DIR* d = opendir("/sys/class/thermal");
    if (d) {
        while (struct dirent* de = readdir(d)) {
            if (std::strncmp(de->d_name, "thermal_zone", 12) != 0) continue;
            std::string base = std::string("/sys/class/thermal/") + de->d_name;
            std::string ztype;
            long raw_temp = 0;
            if (!readLine(base + "/type", &ztype) || !readLong(base + "/temp", &raw_temp)) continue;
            Temperature t{};
            t.type = classifyThermalZone(ztype);
            t.name = ztype;
            // For BATTERY, prefer the authoritative power_supply deci-C node when readable
            // so even 0.1..1.4 C winter readings have zero unit ambiguity.
            const float temp_c = (t.type == TemperatureType::BATTERY && has_ps_bat)
                                     ? static_cast<float>(ps_bat_deci) / 10.0f
                                     : normalizeThermalZoneTempC(t.type, raw_temp);
            t.value = temp_c;
            t.throttlingStatus = computeSeverity(t.type, temp_c);
            if (t.type == TemperatureType::BATTERY) has_battery = true;
            out.push_back(t);
        }
        closedir(d);
    }

    if (!has_battery && has_ps_bat) {
        Temperature t{};
        t.type = TemperatureType::BATTERY;
        t.name = "battery";
        t.value = static_cast<float>(ps_bat_deci) / 10.0f;
        t.throttlingStatus = computeSeverity(TemperatureType::BATTERY, t.value);
        out.push_back(t);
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
            const ThermalThresholds th = getThermalThresholds(t.type);
            android::hardware::thermal::V1_0::Temperature o{};
            o.type = static_cast<android::hardware::thermal::V1_0::TemperatureType>(t.type);
            o.name = t.name;
            o.currentValue = t.value;
            o.throttlingThreshold = th.severe;
            o.shutdownThreshold = th.shutdown;
            o.vrThrottlingThreshold = th.severe;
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
            const ThermalThresholds lim = getThermalThresholds(t.type);
            for (size_t i = 0; i < th.coldThrottlingThresholds.size(); i++) {
                th.coldThrottlingThresholds[i] = NAN;
            }
            th.hotThrottlingThresholds[static_cast<size_t>(ThrottlingSeverity::NONE)] = NAN;
            th.hotThrottlingThresholds[static_cast<size_t>(ThrottlingSeverity::LIGHT)] = lim.light;
            th.hotThrottlingThresholds[static_cast<size_t>(ThrottlingSeverity::MODERATE)] = lim.moderate;
            th.hotThrottlingThresholds[static_cast<size_t>(ThrottlingSeverity::SEVERE)] = lim.severe;
            th.hotThrottlingThresholds[static_cast<size_t>(ThrottlingSeverity::CRITICAL)] = lim.critical;
            th.hotThrottlingThresholds[static_cast<size_t>(ThrottlingSeverity::EMERGENCY)] = lim.emergency;
            th.hotThrottlingThresholds[static_cast<size_t>(ThrottlingSeverity::SHUTDOWN)] = lim.shutdown;
            th.vrThrottlingThreshold = lim.severe;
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
            classifyThermalZone("blk_temp") != TemperatureType::USB_PORT ||
            classifyThermalZone("TZ_CP") != TemperatureType::POWER_AMPLIFIER ||
            std::fabs(normalizeThermalZoneTempC(TemperatureType::CPU, 42500) - 42.5f) > 0.01f ||
            std::fabs(normalizeThermalZoneTempC(TemperatureType::CPU, 120) - 0.12f) > 0.01f ||
            std::fabs(normalizeThermalZoneTempC(TemperatureType::BATTERY, 42500) - 42.5f) > 0.01f ||
            std::fabs(normalizeThermalZoneTempC(TemperatureType::BATTERY, 8000) - 8.0f) > 0.01f ||
            std::fabs(normalizeThermalZoneTempC(TemperatureType::BATTERY, 380) - 38.0f) > 0.01f ||
            std::fabs(normalizeThermalZoneTempC(TemperatureType::BATTERY, 120) - 12.0f) > 0.01f ||
            std::fabs(normalizeThermalZoneTempC(TemperatureType::BATTERY, 80) - 8.0f) > 0.01f ||
            std::fabs(normalizeThermalZoneTempC(TemperatureType::BATTERY, 1000) - 100.0f) > 0.01f ||
            computeSeverity(TemperatureType::CPU, 77.5f) != ThrottlingSeverity::NONE ||
            computeSeverity(TemperatureType::CPU, 88.5f) != ThrottlingSeverity::SEVERE ||
            computeSeverity(TemperatureType::CPU, 92.0f) != ThrottlingSeverity::CRITICAL ||
            computeSeverity(TemperatureType::BATTERY, 48.0f) != ThrottlingSeverity::NONE ||
            computeSeverity(TemperatureType::BATTERY, 48.5f) != ThrottlingSeverity::LIGHT ||
            computeSeverity(TemperatureType::BATTERY, 58.0f) != ThrottlingSeverity::CRITICAL ||
            computeSeverity(TemperatureType::BATTERY, 66.0f) != ThrottlingSeverity::SHUTDOWN) {
            std::fprintf(stderr, "[FAIL] thermal classification/severity self-test failed\n");
            return 1;
        }
        sp<IThermal> svc = new Thermal20Bridge();
        std::printf("[PASS] oww251 thermal@2.0 sysfs bridge instantiated (%p) + relaxed-charging/unit-safe zone/severity logic OK\n",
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
