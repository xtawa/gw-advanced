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
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cstdlib>
#include <linux/netlink.h>
#include <poll.h>
#include <sys/inotify.h>
#include <sys/socket.h>
#include <sys/system_properties.h>
#include <time.h>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <fcntl.h>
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

// BEGIN GW_A319_HOST_TESTABLE_TELEMETRY
// The running driver build notes, not magnitude or the donor's spoofed system
// properties, identify the exported current_now ABI. These IDs come from the
// unmodified L705FXXS3BZF4 sec-battery and s2mpw05-fuelgauge modules.
static const char kSecBatteryNote[] =
    "\x04\x00\x00\x00\x14\x00\x00\x00\x03\x00\x00\x00GNU\x00"
    "\x58\x44\xeb\xce\x10\x93\xac\xc0\x0e\x8a\x6b\x96\x52\x73\x26\x0e\x84\x52\x7a\x53";
static const char kFuelGaugeNote[] =
    "\x04\x00\x00\x00\x14\x00\x00\x00\x03\x00\x00\x00GNU\x00"
    "\xac\xd8\x19\x4b\x08\x25\x0f\xf4\x45\x5e\xe6\xae\x82\x39\x67\xeb\x16\x78\x7e\xae";

static bool isBzf4CurrentProfile(const std::string& model, const std::string& build,
                                 const std::string& secNote, const std::string& fgNote) {
    return (model == "SM-L705F" || model == "SM-L705U") &&
           build == "L705FXXS3BZF4" &&
           secNote == std::string(kSecBatteryNote, sizeof(kSecBatteryNote) - 1) &&
           fgNote == std::string(kFuelGaugeNote, sizeof(kFuelGaugeNote) - 1);
}

static bool currentMilliToMicro(const std::string& raw, bool identified, int32_t* out) {
    if (!identified || raw.empty()) return false;
    errno = 0;
    char* end = nullptr;
    long long v = std::strtoll(raw.c_str(), &end, 10);
    if (errno == ERANGE || end == raw.c_str() || *end != '\0' ||
        v < INT32_MIN / 1000 || v > INT32_MAX / 1000) return false;
    *out = static_cast<int32_t>(v * 1000);
    return true;
}

struct DriverNote {
    std::string bytes;
    int error = 0;
};
enum class CurrentProfileStatus {
    Identified, IdentityUnavailable, IdentityMismatch, NotesDenied, NotesUnavailable, NotesMismatch
};

static CurrentProfileStatus classifyCurrentProfile(const std::string& model,
        const std::string& build, const DriverNote& sec, const DriverNote& fg) {
    if (model.empty() || build.empty()) return CurrentProfileStatus::IdentityUnavailable;
    if ((model != "SM-L705F" && model != "SM-L705U") ||
        build != "L705FXXS3BZF4") return CurrentProfileStatus::IdentityMismatch;
    if (sec.error == EACCES || sec.error == EPERM || fg.error == EACCES || fg.error == EPERM)
        return CurrentProfileStatus::NotesDenied;
    if (sec.error || fg.error) return CurrentProfileStatus::NotesUnavailable;
    return isBzf4CurrentProfile(model, build, sec.bytes, fg.bytes) ?
           CurrentProfileStatus::Identified : CurrentProfileStatus::NotesMismatch;
}

static const char* currentProfileName(CurrentProfileStatus s) {
    switch (s) {
        case CurrentProfileStatus::Identified: return "identified-bzf4";
        case CurrentProfileStatus::IdentityUnavailable: return "vendor-identity-unavailable";
        case CurrentProfileStatus::IdentityMismatch: return "vendor-identity-mismatch";
        case CurrentProfileStatus::NotesDenied: return "module-notes-access-denied";
        case CurrentProfileStatus::NotesUnavailable: return "module-notes-unavailable";
        case CurrentProfileStatus::NotesMismatch: return "module-notes-mismatch";
    }
    return "unknown";
}

// Accept only well-formed kernel power_supply messages for the existing nodes.
// Polling remains the fallback when messages are absent or unavailable.
static bool isPowerSupplyUevent(const char* data, size_t len) {
    bool change = false, subsystem = false, name = false;
    if (!len || data[len - 1] != '\0') return false;
    for (size_t off = 0; off < len;) {
        const size_t n = std::strlen(data + off);
        const std::string field(data + off, n);
        if (field == "ACTION=change" || field == "ACTION=add" || field == "ACTION=remove")
            change = true;
        if (field == "SUBSYSTEM=power_supply") subsystem = true;
        if (field == "POWER_SUPPLY_NAME=battery" ||
            field == "POWER_SUPPLY_NAME=ac" || field == "POWER_SUPPLY_NAME=usb" ||
            field == "POWER_SUPPLY_NAME=wireless" || field == "POWER_SUPPLY_NAME=wpc")
            name = true;
        off += n + 1;
    }
    return change && subsystem && name;
}

struct HealthUpdateSchedule {
    static constexpr int kPollOnlyFallbackMs = 15000;
    static constexpr int kFallbackMs = 60000;
    static constexpr int kScreenOffFallbackMs = 300000;
    static constexpr int kMinimumMs = 250;
    static constexpr uint32_t kSilentStallThreshold = 2u;
    int64_t last;
    int64_t pending = -1;
    bool ueventLive = true;
    bool ueventSilentDegraded = false;
    bool charging = false;
    uint32_t missedUeventChanges = 0u;
    explicit HealthUpdateSchedule(int64_t now) : last(now) {}
    void setMode(bool hasUevent, bool isCharging) {
        if (!hasUevent) {
            ueventLive = false;
        } else if (!ueventLive) {
            ueventLive = true;
        }
        charging = isCharging;
    }
    int activeFallbackMs(bool screenOff = false) const {
        if (!ueventLive || ueventSilentDegraded) return kPollOnlyFallbackMs;
        if (charging) return kFallbackMs;
        return screenOff ? kScreenOffFallbackMs : kFallbackMs;
    }
    void event(int64_t now) {
        // Real kernel uevent arrived: clear any silent-stall degradation immediately.
        missedUeventChanges = 0u;
        ueventSilentDegraded = false;
        // Never postpone an already-scheduled update during a burst.
        if (pending < 0) pending = std::max(now, last + kMinimumMs);
    }
    // Immediate 0ms refresh (e.g. display wake 1->0 or charger plug/unplug transition).
    void forceImmediate(int64_t now) {
        pending = now;
    }
    // Returns true when fallback polling observes repeated charging/level changes with zero uevents
    // (indicating a silent netlink drop/driver stall -> attempt reopen & switch to 15s fallback).
    bool noteFallbackObservedChange(bool chargingOrLevelChanged, bool sawUeventSinceLast) {
        if (sawUeventSinceLast) {
            missedUeventChanges = 0u;
            ueventSilentDegraded = false;
            return false;
        }
        if (ueventLive && chargingOrLevelChanged) {
            ++missedUeventChanges;
            if (missedUeventChanges >= kSilentStallThreshold && !ueventSilentDegraded) {
                ueventSilentDegraded = true;
                return true;
            }
        }
        return false;
    }
    int timeoutMs(int64_t now, bool screenOff = false) const {
        int64_t next = last + activeFallbackMs(screenOff);
        if (pending >= 0) next = std::min(next, pending);
        return static_cast<int>(std::max<int64_t>(0, next - now));
    }
    void updated(int64_t now) { last = now; pending = -1; }
};

struct HealthSnapshotSummary {
    bool valid = false;
    bool chargerAcOnline = false;
    bool chargerUsbOnline = false;
    bool chargerWirelessOnline = false;
    int32_t batteryStatus = 0;
    int32_t batteryHealth = 0;
    bool batteryPresent = true;
    int32_t batteryLevel = -1;
    int32_t batteryVoltage = 0;
    int32_t batteryTemperature = 0;
    int32_t batteryChargeCounter = 0;
};

static bool healthTelemetryMateriallyChanged(const HealthSnapshotSummary& prev,
                                             const HealthSnapshotSummary& cur,
                                             int64_t elapsedMs,
                                             bool screenOff) {
    if (!prev.valid) return true;
    if (prev.chargerAcOnline != cur.chargerAcOnline ||
        prev.chargerUsbOnline != cur.chargerUsbOnline ||
        prev.chargerWirelessOnline != cur.chargerWirelessOnline ||
        prev.batteryStatus != cur.batteryStatus ||
        prev.batteryHealth != cur.batteryHealth ||
        prev.batteryPresent != cur.batteryPresent ||
        prev.batteryLevel != cur.batteryLevel) {
        return true;
    }
    if (std::abs(cur.batteryTemperature - prev.batteryTemperature) >= 5) return true;       // >= 0.5 C
    if (std::abs(cur.batteryVoltage - prev.batteryVoltage) >= 30) return true;              // >= 30 mV
    if (std::abs(cur.batteryChargeCounter - prev.batteryChargeCounter) >= 2000) return true;// >= 2 mAh
    const int64_t heartbeatMs = screenOff ? 600000LL : 120000LL;  // 10 min screen-off, 2 min screen-on
    return elapsedMs >= heartbeatMs;
}
// END GW_A319_HOST_TESTABLE_TELEMETRY

static std::string readStockProperty(const char* key) {
    char value[PROP_VALUE_MAX] = {};
    int len = __system_property_get(key, value);
    return len > 0 ? std::string(value, static_cast<size_t>(len)) : std::string();
}

static DriverNote readBuildNote(const char* path) {
    // Normal read-only access; permission denials are not bypassed.
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return {{}, errno};
    char bytes[37] = {};
    size_t total = 0;
    int error = 0;
    while (total < sizeof(bytes)) {
        const ssize_t n = read(fd, bytes + total, sizeof(bytes) - total);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) { error = errno; break; }
        if (n == 0) break;
        total += static_cast<size_t>(n);
    }
    close(fd);
    if (error) return {{}, error};
    if (total != 36) return {{}, EINVAL};
    return {std::string(bytes, 36), 0};
}

static CurrentProfileStatus readCurrentProfileUncached() {
    const std::string model = readStockProperty("ro.product.vendor.model");
    const std::string build = readStockProperty("ro.vendor.build.version.incremental");
    if (model.empty() || build.empty() ||
        (model != "SM-L705F" && model != "SM-L705U") || build != "L705FXXS3BZF4")
        return classifyCurrentProfile(model, build, {}, {});
    return classifyCurrentProfile(model, build,
        readBuildNote("/sys/module/sec_battery/notes/.note.gnu.build-id"),
        readBuildNote("/sys/module/s2mpw05_fuelgauge/notes/.note.gnu.build-id"));
}

static CurrentProfileStatus readCurrentProfile() {
    static std::atomic<int> sCached{-1};
    const int cached = sCached.load(std::memory_order_acquire);
    if (cached >= 0) {
        return static_cast<CurrentProfileStatus>(cached);
    }
    const CurrentProfileStatus st = readCurrentProfileUncached();
    if (st != CurrentProfileStatus::IdentityUnavailable &&
        st != CurrentProfileStatus::NotesUnavailable) {
        sCached.store(static_cast<int>(st), std::memory_order_release);
    }
    return st;
}

static bool readIdentifiedCurrent(CurrentProfileStatus profile, bool average, int32_t* current) {
    // Both current_now and current_avg are exported as mA by the proven
    // BZF4 sec-battery driver. Do not substitute instantaneous for average.
    std::string raw;
    const bool identified = profile == CurrentProfileStatus::Identified;
    const char* path = average ? "/sys/class/power_supply/battery/current_avg" :
                                 "/sys/class/power_supply/battery/current_now";
    const bool valid = identified && readSysfsString(path, &raw) &&
                       currentMilliToMicro(raw, true, current);
    // No raw values, build notes, or identifiers in capability diagnostics.
    static std::atomic<int> priorNow{-1}, priorAvg{-1};
    std::atomic<int>& prior = average ? priorAvg : priorNow;
    const int state = valid ? 0 : 1 + static_cast<int>(profile);
    if (prior.exchange(state) != state) {
        ALOGI("battery current telemetry %s metric=%s reason=%s",
              valid ? "identified-bzf4" : "unavailable", average ? "avg" : "now",
              identified && !valid ? "metric-unreadable-or-invalid" : currentProfileName(profile));
    }
    return valid;
}

static int64_t steadyMs() {
    struct timespec ts {};
    if (clock_gettime(CLOCK_BOOTTIME, &ts) == 0) {
        return static_cast<int64_t>(ts.tv_sec) * 1000LL + static_cast<int64_t>(ts.tv_nsec) / 1000000LL;
    }
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

static int openPowerSupplyUevents() {
    int fd = socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK,
                    NETLINK_KOBJECT_UEVENT);
    if (fd < 0) return -1;
    sockaddr_nl addr{};
    addr.nl_family = AF_NETLINK;
    addr.nl_groups = 1;
    if (bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        const int savedErrno = errno;
        close(fd);
        errno = savedErrno;
        return -1;
    }
    return fd;
}

static bool drainPowerSupplyUevents(int fd, bool* overflowOut = nullptr, bool* plugChangeOut = nullptr) {
    bool changed = false;
    if (overflowOut) *overflowOut = false;
    if (plugChangeOut) *plugChangeOut = false;
    // Bound work per wake; always recheck fallback deadline.
    for (int i = 0; i < 16; ++i) {
        char data[4096];
        sockaddr_nl src{};
        socklen_t size = sizeof(src);
        ssize_t n = recvfrom(fd, data, sizeof(data), MSG_TRUNC,
                             reinterpret_cast<sockaddr*>(&src), &size);
        if (n < 0) {
            if (errno == ENOBUFS) {
                if (overflowOut) *overflowOut = true;
                changed = true;
                continue;
            }
            break;
        }
        if (n > 0 && n <= static_cast<ssize_t>(sizeof(data)) && size == sizeof(src) &&
            src.nl_family == AF_NETLINK && src.nl_pid == 0 &&
            isPowerSupplyUevent(data, static_cast<size_t>(n))) {
            changed = true;
            if (plugChangeOut) {
                for (size_t off = 0; off < static_cast<size_t>(n);) {
                    const size_t flen = std::strlen(data + off);
                    if (std::strncmp(data + off, "POWER_SUPPLY_ONLINE=", 20) == 0 ||
                        std::strncmp(data + off, "POWER_SUPPLY_NAME=wpc", 21) == 0 ||
                        std::strncmp(data + off, "POWER_SUPPLY_NAME=wireless", 26) == 0 ||
                        std::strncmp(data + off, "POWER_SUPPLY_NAME=usb", 21) == 0 ||
                        std::strncmp(data + off, "POWER_SUPPLY_NAME=ac", 20) == 0) {
                        *plugChangeOut = true;
                        break;
                    }
                    off += flen + 1;
                }
            }
        }
    }
    return changed;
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
    int wc_status = readSysfsInt("/sys/class/power_supply/battery/wc_status", 0);

    std::string status_str;
    readSysfsString("/sys/class/power_supply/battery/status", &status_str);
    BatteryStatus status = parseBatteryStatus(status_str);

    int cap = readSysfsInt("/sys/class/power_supply/battery/capacity", 85);
    int temp = readSysfsInt("/sys/class/power_supply/battery/temp", 320);
    int voltage_uv = readSysfsInt("/sys/class/power_supply/battery/voltage_now", 4150000);
    // Legacy bulk HealthInfo has no per-field Result; 0 is its unavailable
    // current placeholder. Explicit current getter below reports NOT_SUPPORTED.
    int32_t current_ua = 0;
    int32_t average_ua = 0;
    const auto currentProfile = readCurrentProfile();
    (void)readIdentifiedCurrent(currentProfile, false, &current_ua);
    (void)readIdentifiedCurrent(currentProfile, true, &average_ua);
    int charge_counter = readSysfsInt("/sys/class/power_supply/battery/charge_counter", 450000);

    legacy.chargerAcOnline = (ac_online != 0);
    legacy.chargerUsbOnline = (usb_online != 0);
    /* SM-L705F WPC driver leaves wpc/online=1 even off-puck when cps4019 bulk-read
     * fails (-6) and battery/status=Discharging, causing false mPlugType=4 / dock Dream.
     * Require either wireless/online=1, battery/wc_status!=0, or wpc/online=1 while
     * battery status is actually CHARGING or FULL. */
    const bool chargingOrFull = (status == BatteryStatus::CHARGING || status == BatteryStatus::FULL);
    legacy.chargerWirelessOnline =
        (wireless_online != 0) || (wc_status != 0) || (wpc_online != 0 && chargingOrFull);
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

    info.legacy.batteryCurrentAverage = average_ua;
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
        dispatchHealthInfo(readHealthInfoFromSysfs(), steadyMs(), true /* force */);
        return Result::SUCCESS;
    }

    bool updateIfChanged(int64_t nowMs, bool screenOff, bool force = false,
                         bool* coreChangeOut = nullptr) {
        const HealthInfo info = readHealthInfoFromSysfs();
        const auto& leg = info.legacy.legacy;
        const bool isCharging = leg.chargerAcOnline || leg.chargerUsbOnline ||
                                leg.chargerWirelessOnline ||
                                leg.batteryStatus == BatteryStatus::CHARGING;
        dispatchHealthInfo(info, nowMs, force, screenOff, coreChangeOut);
        return isCharging;
    }

    Return<void> getChargeCounter(getChargeCounter_cb _hidl_cb) override {
        auto info = readHealthInfoFromSysfs();
        _hidl_cb(Result::SUCCESS, info.legacy.legacy.batteryChargeCounter);
        return Void();
    }

    Return<void> getCurrentNow(getCurrentNow_cb _hidl_cb) override {
        int32_t current = 0;
        const bool valid = readIdentifiedCurrent(readCurrentProfile(), false, &current);
        _hidl_cb(valid ? Result::SUCCESS : Result::NOT_SUPPORTED, current);
        return Void();
    }

    Return<void> getCurrentAverage(getCurrentAverage_cb _hidl_cb) override {
        int32_t average = 0;
        const bool valid = readIdentifiedCurrent(readCurrentProfile(), true, &average);
        _hidl_cb(valid ? Result::SUCCESS : Result::NOT_SUPPORTED, average);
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
        _hidl_cb(Result::SUCCESS, false);
        return Void();
    }

private:
    static HealthSnapshotSummary summarizeHealthInfo(const HealthInfo& info) {
        HealthSnapshotSummary s{};
        s.valid = true;
        s.chargerAcOnline = info.legacy.legacy.chargerAcOnline;
        s.chargerUsbOnline = info.legacy.legacy.chargerUsbOnline;
        s.chargerWirelessOnline = info.legacy.legacy.chargerWirelessOnline;
        s.batteryStatus = static_cast<int32_t>(info.legacy.legacy.batteryStatus);
        s.batteryHealth = static_cast<int32_t>(info.legacy.legacy.batteryHealth);
        s.batteryPresent = info.legacy.legacy.batteryPresent;
        s.batteryLevel = info.legacy.legacy.batteryLevel;
        s.batteryVoltage = info.legacy.legacy.batteryVoltage;
        s.batteryTemperature = info.legacy.legacy.batteryTemperature;
        s.batteryChargeCounter = info.legacy.legacy.batteryChargeCounter;
        return s;
    }

    void dispatchHealthInfo(const HealthInfo& info, int64_t nowMs, bool force,
                            bool screenOff = false, bool* coreChangeOut = nullptr) {
        const HealthSnapshotSummary cur = summarizeHealthInfo(info);
        std::vector<sp<IHealthInfoCallback>> cbs;
        bool coreChanged = false;
        {
            std::lock_guard<std::mutex> lock(mLock);
            if (mLastPublished.valid) {
                coreChanged = (mLastPublished.chargerAcOnline != cur.chargerAcOnline) ||
                              (mLastPublished.chargerUsbOnline != cur.chargerUsbOnline) ||
                              (mLastPublished.chargerWirelessOnline != cur.chargerWirelessOnline) ||
                              (mLastPublished.batteryStatus != cur.batteryStatus) ||
                              (mLastPublished.batteryLevel != cur.batteryLevel);
            }
            const int64_t elapsedMs = (mLastPublishedMs > 0) ? (nowMs - mLastPublishedMs) : INT64_MAX;
            if (!force && !healthTelemetryMateriallyChanged(mLastPublished, cur, elapsedMs, screenOff)) {
                if (coreChangeOut) *coreChangeOut = coreChanged;
                return;
            }
            mLastPublished = cur;
            mLastPublishedMs = nowMs;
            cbs = mCallbacks;
        }
        if (coreChangeOut) *coreChangeOut = coreChanged;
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
    }

    std::mutex mLock;
    std::vector<sp<IHealthInfoCallback>> mCallbacks;
    HealthSnapshotSummary mLastPublished{};
    int64_t mLastPublishedMs = 0;
};

static constexpr const char* kHealthDisplayOffGuardPath = "/dev/.oww251_display_off";

static bool readDisplayOffFlag() {
    int fd = open(kHealthDisplayOffGuardPath, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    char ch = '0';
    const ssize_t n = read(fd, &ch, 1);
    close(fd);
    return n == 1 && ch == '1';
}

// Direct inotify file watch on /dev/.oww251_display_off so screen-on wakes health poller in 0ms
// (avoiding up to 5 min display-on charging/level lag) with zero spurious wakeups from /dev.
class HealthDisplayOffWatcher {
public:
    explicit HealthDisplayOffWatcher(const char* path = kHealthDisplayOffGuardPath)
        : mPath(path ? path : kHealthDisplayOffGuardPath) {
        const size_t slash = mPath.rfind('/');
        if (slash != std::string::npos) {
            mDir = (slash == 0u) ? "/" : mPath.substr(0u, slash);
            mBase = mPath.substr(slash + 1u);
        } else {
            mDir = ".";
            mBase = mPath;
        }
        mInotifyFd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
        if (mInotifyFd >= 0) ensureWatch();
    }
    ~HealthDisplayOffWatcher() {
        if (mInotifyFd >= 0) close(mInotifyFd);
    }
    int fd() const { return mInotifyFd; }
    void ensureWatch() {
        if (mInotifyFd < 0) return;
        if (mFileWd < 0) {
            mFileWd = inotify_add_watch(
                mInotifyFd, mPath.c_str(),
                IN_CLOSE_WRITE | IN_MODIFY | IN_ATTRIB | IN_DELETE_SELF | IN_MOVE_SELF);
            if (mFileWd >= 0 && mDirWd >= 0) {
                (void)inotify_rm_watch(mInotifyFd, mDirWd);
                mDirWd = -1;
            }
        }
        if (mFileWd < 0 && mDirWd < 0) {
            mDirWd = inotify_add_watch(
                mInotifyFd, mDir.c_str(), IN_CREATE | IN_MOVED_TO | IN_CLOSE_WRITE);
        }
    }
    bool drainAndRefresh() {
        if (mInotifyFd < 0) return false;
        alignas(struct inotify_event) char buf[1024];
        bool relevant = false;
        bool needRewatch = false;
        for (;;) {
            ssize_t n = read(mInotifyFd, buf, sizeof(buf));
            if (n <= 0) break;
            size_t off = 0u;
            while (off + sizeof(struct inotify_event) <= static_cast<size_t>(n)) {
                const auto* ev = reinterpret_cast<const struct inotify_event*>(buf + off);
                if (ev->wd == mFileWd) {
                    relevant = true;
                    if (ev->mask & (IN_DELETE_SELF | IN_MOVE_SELF | IN_IGNORED)) {
                        if (mFileWd >= 0 && !(ev->mask & IN_IGNORED)) {
                            (void)inotify_rm_watch(mInotifyFd, mFileWd);
                        }
                        mFileWd = -1;
                        needRewatch = true;
                    }
                } else if (ev->wd == mDirWd) {
                    if (ev->len > 0u && std::strcmp(ev->name, mBase.c_str()) == 0) {
                        relevant = true;
                        needRewatch = true;
                    } else if (ev->mask & IN_IGNORED) {
                        mDirWd = -1;
                        needRewatch = true;
                    }
                }
                off += sizeof(struct inotify_event) + ev->len;
            }
        }
        if (needRewatch || mFileWd < 0) ensureWatch();
        return relevant;
    }

private:
    std::string mPath;
    std::string mDir;
    std::string mBase;
    int mInotifyFd = -1;
    int mDirWd = -1;
    int mFileWd = -1;
};

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--self-test") == 0) {
        HealthUpdateSchedule sched(1000);
        sched.setMode(/*hasUevent=*/false, /*isCharging=*/false);
        if (sched.timeoutMs(1000, true) != 15000) return 1;
        sched.setMode(/*hasUevent=*/true, /*isCharging=*/false);
        if (sched.timeoutMs(1000, false) != 60000 || sched.timeoutMs(1000, true) != 300000) return 1;
        sched.setMode(/*hasUevent=*/true, /*isCharging=*/true);
        if (sched.timeoutMs(1000, true) != 60000) return 1;
        sched.forceImmediate(2000);
        if (sched.timeoutMs(2000, false) != 0) return 1;
        sched.updated(2000);
        sched.setMode(/*hasUevent=*/true, /*isCharging=*/false);
        if (sched.noteFallbackObservedChange(true, false)) return 1;
        if (!sched.noteFallbackObservedChange(true, false)) return 1;
        if (sched.timeoutMs(2000, true) != 15000) return 1;
        sched.event(3000);
        sched.updated(3250);
        if (sched.timeoutMs(3250, true) != 300000) return 1;
        sp<HealthBridge> svc = new HealthBridge();
        auto info = readHealthInfoFromSysfs();
        std::printf("[PASS] oww251 health@2.1 bridge instantiated (%p), fallback_level=%d%% (uevent-300s-dedup+wake-refresh+stall-guard OK)\n",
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

    // Event-triggered update of read-only telemetry with burst coalescing, material-change
    // deduplication, instant screen-on / charger plug refresh, and uevent silent-stall recovery.
    std::thread poller([service]() {
        int fd = openPowerSupplyUevents();
        if (fd >= 0) ALOGI("power_supply notifications: uevent+poll+display-watch");
        else ALOGI("power_supply notifications: poll-only+display-watch errno=%d", errno);
        HealthDisplayOffWatcher dispWatch;
        HealthUpdateSchedule schedule(steadyMs());
        bool lastScreenOff = readDisplayOffFlag();
        bool isCharging = service->updateIfChanged(steadyMs(), lastScreenOff, true /* force */);
        schedule.setMode(fd >= 0, isCharging);
        bool sawUeventSinceLastUpdate = false;
        while (true) {
            dispWatch.ensureWatch();
            const int dispFd = dispWatch.fd();
            const bool screenOff = readDisplayOffFlag();
            struct pollfd pfds[2];
            nfds_t nfds = 0;
            const int ueventSlot = (fd >= 0) ? static_cast<int>(nfds++) : -1;
            if (ueventSlot >= 0) pfds[ueventSlot] = pollfd{fd, POLLIN, 0};
            const int dispSlot = (dispFd >= 0) ? static_cast<int>(nfds++) : -1;
            if (dispSlot >= 0) pfds[dispSlot] = pollfd{dispFd, POLLIN, 0};

            int ret = poll(nfds > 0 ? pfds : nullptr, nfds,
                           schedule.timeoutMs(steadyMs(), screenOff));
            const int64_t nowMs = steadyMs();
            bool forceRefresh = false;

            if (ueventSlot >= 0 && ((ret < 0 && errno != EINTR) ||
                (ret > 0 && (pfds[ueventSlot].revents & (POLLERR | POLLHUP | POLLNVAL))))) {
                ALOGW("power_supply uevents unavailable; attempting reopen / 15s fallback");
                close(fd);
                fd = openPowerSupplyUevents();
                schedule.setMode(fd >= 0, isCharging);
            } else if (ueventSlot >= 0 && ret > 0 && (pfds[ueventSlot].revents & POLLIN)) {
                bool overflow = false;
                bool plugEvent = false;
                if (drainPowerSupplyUevents(fd, &overflow, &plugEvent)) {
                    sawUeventSinceLastUpdate = true;
                    if (plugEvent || overflow) {
                        schedule.forceImmediate(nowMs);
                        forceRefresh = true;
                    } else {
                        schedule.event(nowMs);
                    }
                }
            }

            if (dispSlot >= 0 && ret > 0 && (pfds[dispSlot].revents & POLLIN)) {
                (void)dispWatch.drainAndRefresh();
            }

            const bool curScreenOff = readDisplayOffFlag();
            if (lastScreenOff && !curScreenOff) {
                // Screen just turned ON: immediately refresh battery & charging UI with 0ms lag.
                schedule.forceImmediate(nowMs);
                forceRefresh = true;
            }
            lastScreenOff = curScreenOff;

            if (schedule.timeoutMs(nowMs, curScreenOff) == 0) {
                bool coreChanged = false;
                isCharging = service->updateIfChanged(nowMs, curScreenOff, forceRefresh, &coreChanged);
                if (schedule.noteFallbackObservedChange(coreChanged, sawUeventSinceLastUpdate)) {
                    ALOGW("power_supply uevents silently stalled (2+ missed changes); reopening netlink & using 15s fallback");
                    if (fd >= 0) close(fd);
                    fd = openPowerSupplyUevents();
                }
                sawUeventSinceLastUpdate = false;
                schedule.setMode(fd >= 0, isCharging);
                schedule.updated(nowMs);
            }
        }
    });
    poller.detach();

    ALOGI("Registered android.hardware.health@2.1::IHealth/default");
    android::hardware::joinRpcThreadpool();
    return 0;
}
