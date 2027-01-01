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
#include <csignal>
#include <cstdlib>
#include <linux/netlink.h>
#include <poll.h>
#include <sys/inotify.h>
#include <sys/socket.h>
#include <sys/system_properties.h>
#include <sys/timerfd.h>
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

#include "wpc_adt_auth.h"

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

static bool readSysfsIntOk(const char* path, int* out) {
    std::string s;
    if (!readSysfsString(path, &s)) return false;
    char* end = nullptr;
    errno = 0;
    long v = std::strtol(s.c_str(), &end, 10);
    if (errno == ERANGE || !end || end == s.c_str() || *end != '\0' ||
        v < INT_MIN || v > INT_MAX) {
        return false;
    }
    if (out) *out = static_cast<int>(v);
    return true;
}

static int readSysfsInt(const char* path, int fallback) {
    int v = fallback;
    return readSysfsIntOk(path, &v) ? v : fallback;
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
    void noteUeventAlive() {
        missedUeventChanges = 0u;
        ueventSilentDegraded = false;
    }
    void event(int64_t now) {
        // Real kernel uevent arrived: clear any silent-stall degradation immediately.
        noteUeventAlive();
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
    int32_t maxChargingCurrent = 0;
    int32_t maxChargingVoltage = 0;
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
        prev.batteryLevel != cur.batteryLevel ||
        prev.maxChargingCurrent != cur.maxChargingCurrent ||
        prev.maxChargingVoltage != cur.maxChargingVoltage) {
        return true;
    }
    if (std::abs(cur.batteryTemperature - prev.batteryTemperature) >= 5) return true;       // >= 0.5 C
    if (std::abs(cur.batteryVoltage - prev.batteryVoltage) >= 30) return true;              // >= 30 mV
    if (std::abs(cur.batteryChargeCounter - prev.batteryChargeCounter) >= 2000) return true;// >= 2 mAh
    const int64_t heartbeatMs = screenOff ? 600000LL : 120000LL;  // 10 min screen-off, 2 min screen-on
    return elapsedMs >= heartbeatMs;
}

static int32_t normalizeChargingCurrentLimitUa(int rawVal, bool wirelessOnline) {
    if (rawVal <= 0) return wirelessOnline ? 680000 : 500000;
    if (rawVal <= 10000) return static_cast<int32_t>(rawVal) * 1000;  // mA -> uA
    return static_cast<int32_t>(rawVal);
}

static int32_t normalizeChargingVoltageLimitUv(int rawVal) {
    if (rawVal <= 0) return 5000000;
    if (rawVal <= 20000) return static_cast<int32_t>(rawVal) * 1000;  // mV -> uV
    return static_cast<int32_t>(rawVal);
}

struct UeventObserveResult {
    bool plugChanged = false;
    bool isBatteryTick = false;
    bool batteryStateChanged = false;
    bool incompleteSupplyEvent = false;
};

/* Tracks actual charger plug online state transitions and battery status/capacity/temp/voltage
 * across power_supply uevents so routine unchanged discharging ticks deduplicate cleanly
 * without suppressing meaningful temperature/voltage shifts or incomplete supply events. */
struct UeventPlugTracker {
    uint32_t knownMask = 0u;
    uint32_t onlineMask = 0u;
    bool batteryKnown = false;
    int lastBatteryCapacity = -1;
    bool lastTempKnown = false;
    int lastBatteryTempDeciC = 0;
    bool lastVoltageKnown = false;
    int64_t lastBatteryVoltageUv = 0;
    std::string lastBatteryStatus;

    static int supplySlot(const char* name) {
        if (!name) return -1;
        if (std::strcmp(name, "ac") == 0) return 0;
        if (std::strcmp(name, "usb") == 0) return 1;
        if (std::strcmp(name, "wireless") == 0) return 2;
        if (std::strcmp(name, "wpc") == 0) return 3;
        return -1;
    }

    UeventObserveResult observeUeventDetailed(const char* data, size_t len) {
        UeventObserveResult res{};
        if (!data || !len || data[len - 1] != '\0') return res;
        bool addOrRemove = false;
        int slot = -1;
        bool isBattery = false;
        int onlineVal = -1;
        int capVal = -1;
        bool hasTemp = false;
        int tempVal = 0;
        bool hasVolt = false;
        int64_t voltUv = 0;
        std::string statusVal;
        for (size_t off = 0; off < len;) {
            const char* f = data + off;
            const size_t flen = std::strlen(f);
            if (std::strcmp(f, "ACTION=add") == 0 || std::strcmp(f, "ACTION=remove") == 0) {
                addOrRemove = true;
            } else if (std::strncmp(f, "POWER_SUPPLY_NAME=", 18) == 0) {
                const char* nm = f + 18;
                if (std::strcmp(nm, "battery") == 0) {
                    isBattery = true;
                } else {
                    slot = supplySlot(nm);
                }
            } else if (std::strncmp(f, "POWER_SUPPLY_ONLINE=", 20) == 0) {
                char* endp = nullptr;
                long v = std::strtol(f + 20, &endp, 10);
                if (endp && endp != (f + 20)) onlineVal = (v != 0) ? 1 : 0;
            } else if (std::strncmp(f, "POWER_SUPPLY_CAPACITY=", 22) == 0) {
                char* endp = nullptr;
                long v = std::strtol(f + 22, &endp, 10);
                if (endp && endp != (f + 22) && *endp == '\0' && v >= 0 && v <= 100) {
                    capVal = static_cast<int>(v);
                }
            } else if (std::strncmp(f, "POWER_SUPPLY_TEMP=", 18) == 0) {
                char* endp = nullptr;
                long v = std::strtol(f + 18, &endp, 10);
                if (endp && endp != (f + 18) && *endp == '\0' && v >= -400 && v <= 1200) {
                    hasTemp = true;
                    tempVal = static_cast<int>(v);
                }
            } else if (std::strncmp(f, "POWER_SUPPLY_VOLTAGE_NOW=", 25) == 0) {
                char* endp = nullptr;
                long long v = std::strtoll(f + 25, &endp, 10);
                if (endp && endp != (f + 25) && *endp == '\0' && v > 0) {
                    hasVolt = true;
                    voltUv = (v > 100000LL) ? static_cast<int64_t>(v) : static_cast<int64_t>(v) * 1000LL;
                }
            } else if (std::strncmp(f, "POWER_SUPPLY_STATUS=", 20) == 0) {
                statusVal.assign(f + 20, flen - 20);
            }
            off += flen + 1;
        }
        if (isBattery) {
            res.isBatteryTick = true;
            if (addOrRemove || capVal < 0 || statusVal.empty() || statusVal != "Discharging") {
                res.batteryStateChanged = true;
                if (capVal >= 0) lastBatteryCapacity = capVal;
                if (!statusVal.empty()) lastBatteryStatus = statusVal;
                if (hasTemp) { lastBatteryTempDeciC = tempVal; lastTempKnown = true; }
                if (hasVolt) { lastBatteryVoltageUv = voltUv; lastVoltageKnown = true; }
                batteryKnown = (capVal >= 0 && !statusVal.empty());
                return res;
            }
            if (!batteryKnown || capVal != lastBatteryCapacity || statusVal != lastBatteryStatus) {
                res.batteryStateChanged = true;
            }
            if (hasTemp && (!lastTempKnown || std::abs(tempVal - lastBatteryTempDeciC) >= 10)) {
                res.batteryStateChanged = true;
                lastBatteryTempDeciC = tempVal;
                lastTempKnown = true;
            }
            if (hasVolt && (!lastVoltageKnown || std::llabs(voltUv - lastBatteryVoltageUv) >= 100000LL)) {
                res.batteryStateChanged = true;
                lastBatteryVoltageUv = voltUv;
                lastVoltageKnown = true;
            }
            lastBatteryCapacity = capVal;
            lastBatteryStatus = statusVal;
            batteryKnown = true;
            return res;
        }
        if (slot < 0) {
            res.incompleteSupplyEvent = true;
            return res;
        }
        const uint32_t bit = 1u << static_cast<unsigned>(slot);
        if (addOrRemove) {
            knownMask &= ~bit;
            onlineMask &= ~bit;
            res.plugChanged = true;
            return res;
        }
        if (onlineVal < 0) {
            res.incompleteSupplyEvent = true;
            return res;
        }
        const bool wasKnown = (knownMask & bit) != 0u;
        const bool prevOn = (onlineMask & bit) != 0u;
        const bool nowOn = (onlineVal != 0);
        knownMask |= bit;
        if (nowOn) onlineMask |= bit;
        else onlineMask &= ~bit;
        res.plugChanged = !wasKnown ? nowOn : (prevOn != nowOn);
        return res;
    }

    bool observeUevent(const char* data, size_t len) {
        return observeUeventDetailed(data, len).plugChanged;
    }
};

struct ChargingThermalSample {
    bool activelyCharging = false;
    bool battTempValid = false;
    int battTempDeciC = 0;
    bool blkTempValid = false;
    int blkTempDeciC = 0;
    int voltageMv = 0;
    // True unless confirmed physically unplugged ("Discharging"), so transient
    // "Not charging"/"Full"/"Unknown" or read errors never wipe thermal latches.
    bool chargerStillAttached = false;
};

static bool isNonChargingLatchPreserved(bool hasStatus, const std::string& statusStr) {
    return !(hasStatus && statusStr == "Discharging");
}

/* Closed-loop, fail-closed charging thermal relaxation controller for SM-L705F sec-battery.ko.
 *
 * Disassembly of stock L705FXXS3BZF4 sec-battery.ko (sec_bat_thermal_check @ .text+0xbe4)
 * proves that writing "1" to /sys/class/power_supply/battery/batt_swelling_control clears
 * ONLY VOTER_SWELLING (19) (which otherwise trips at 42.0 C to drop float voltage from
 * 4430 mV -> 4270 mV and assert WPC-PHM), while leaving VOTER_VBAT_OVP (27), VOTER_SYSOVLO (20),
 * VOTER_FULL_CHARGE (22), sb-step (step-watch7), sb-temp forced-ept (49 C), cps4019
 * tx-off-high-temp (48 C), and s2mpw05 PMIC hardware protection intact.
 *
 * Safety invariants:
 * - Only engages while actively CHARGING in [39.0 C, 48.0 C) (never touches cold JEITA <= 18 C).
 * - Disengages immediately (writes "0") at batt_temp >= 48.0 C (2.0 C below kernel 50.0 C
 *   wireless_warm_overheat_thresh), blk_temp >= 48.5 C (0.5 C below forced-ept 49.0 C),
 *   voltage >= 4480 mV, unplug/FULL, or any missing/corrupt temperature reading.
 * - Tightens batt ceiling to 47.0 C when blk_temp cannot be read.
 * - Applies 1.0 C cooldown hysteresis (47.0 C batt / 46.0 C no-blk / 47.5 C blk) after high-temp trip.
 * - Caps poller watchdog to 10 s ONLY while actively engaged or pre-armed (zero extra wakeups when idle). */
struct ChargingThermalGovernor {
    static constexpr int kPreArmBattTempDeciC = 380;        // 38.0 C: pre-arm 10s poll before 39.0 C engage / 42.0 C WPC-PHM
    static constexpr int kEngageBattTempDeciC = 390;        // 39.0 C
    static constexpr int kDisengageLowBattTempDeciC = 380;  // 38.0 C (1.0 C lower hysteresis)
    static constexpr int kMaxSafeBattTempDeciC = 480;       // 48.0 C (hard ceiling; 2.0 C below kernel 50.0 C overheat)
    static constexpr int kMaxSafeBattTempNoBlkDeciC = 470;  // 47.0 C (when blk_temp unavailable)
    static constexpr int kReengageBattTempDeciC = 470;      // 47.0 C (1.0 C cooldown hysteresis)
    static constexpr int kReengageBattTempNoBlkDeciC = 460; // 46.0 C (1.0 C cooldown hysteresis when blk_temp unavailable)
    static constexpr int kMaxSafeBlkTempDeciC = 485;        // 48.5 C (0.5 C below sb-temp forced-ept = 49.0 C)
    static constexpr int kReengageBlkTempDeciC = 475;       // 47.5 C (1.0 C cooldown hysteresis)
    static constexpr int kMinSafeVoltageMv = 2500;          // fail-closed on corrupt low/zero readings
    static constexpr int kMaxSafeVoltageMv = 4480;          // 50 mV above 4430 mV float voltage
    static constexpr int kMinPlausibleTempDeciC = -200;     // -20.0 C
    static constexpr int kMaxPlausibleTempDeciC = 900;      //  90.0 C
    static constexpr int kActiveWatchdogMs = 10000;         // 10 s check while relaxed or pre-armed

    bool relaxActive = false;
    bool preArmWatchdog = false;
    bool battTripped = false;
    bool blkTripped = false;
    bool thermalTripped = false;
    int battReengageTargetDeciC = kReengageBattTempDeciC;

    static bool isPlausibleTemp(int deciC) {
        return deciC >= kMinPlausibleTempDeciC && deciC <= kMaxPlausibleTempDeciC;
    }

    bool evaluate(const ChargingThermalSample& s) {
        if (!s.activelyCharging) {
            relaxActive = false;
            preArmWatchdog = false;
            if (!s.chargerStillAttached) {
                battTripped = false;
                blkTripped = false;
                thermalTripped = false;
                battReengageTargetDeciC = kReengageBattTempDeciC;
            }
            return false;
        }
        // Record plausible overtemperature trips before voltage validation so a simultaneous
        // voltage fault cannot bypass thermal trip latching when voltage later recovers.
        const bool battPlausible = s.battTempValid && isPlausibleTemp(s.battTempDeciC);
        const bool blkPlausible = s.blkTempValid && isPlausibleTemp(s.blkTempDeciC);
        const int battCeiling = blkPlausible ? kMaxSafeBattTempDeciC : kMaxSafeBattTempNoBlkDeciC;
        const bool battOver = battPlausible && (s.battTempDeciC >= battCeiling);
        const bool blkOver = blkPlausible && (s.blkTempDeciC >= kMaxSafeBlkTempDeciC);
        if (battOver || blkOver) {
            if (battOver) {
                const int reqReengage = blkPlausible ? kReengageBattTempDeciC : kReengageBattTempNoBlkDeciC;
                battReengageTargetDeciC = battTripped
                    ? std::min(battReengageTargetDeciC, reqReengage)
                    : reqReengage;
                battTripped = true;
            }
            if (blkOver) blkTripped = true;
            thermalTripped = true;
            relaxActive = false;
            preArmWatchdog = false;
            return false;
        }
        if (!battPlausible || (s.blkTempValid && !blkPlausible) ||
            s.voltageMv < kMinSafeVoltageMv || s.voltageMv >= kMaxSafeVoltageMv) {
            relaxActive = false;
            preArmWatchdog = false;
            return false;
        }
        // Preserve the stricter cooldown target latched at trip time even if blk_temp recovers
        // before cooling completes, and tighten further if blk_temp disappears mid-cooldown.
        const int effBattReengage = blkPlausible
            ? battReengageTargetDeciC
            : std::min(battReengageTargetDeciC, kReengageBattTempNoBlkDeciC);
        if (battTripped && s.battTempDeciC <= effBattReengage) {
            battTripped = false;
            battReengageTargetDeciC = kReengageBattTempDeciC;
        }
        // Never clear a coil thermal trip if blk_temp is missing/unreadable.
        if (blkTripped && blkPlausible && s.blkTempDeciC <= kReengageBlkTempDeciC) {
            blkTripped = false;
        }
        thermalTripped = battTripped || blkTripped;
        if (thermalTripped) {
            relaxActive = false;
            preArmWatchdog = false;
            return false;
        }
        if (relaxActive) {
            if (s.battTempDeciC < kDisengageLowBattTempDeciC) {
                relaxActive = false;
            }
        } else {
            if (s.battTempDeciC >= kEngageBattTempDeciC) {
                relaxActive = true;
            }
        }
        preArmWatchdog = !relaxActive && (s.battTempDeciC >= kPreArmBattTempDeciC);
        return relaxActive;
    }

    int effectivePollTimeoutMs(int baseTimeoutMs) const {
        if (!relaxActive && !preArmWatchdog) return baseTimeoutMs;
        if (baseTimeoutMs < 0) return kActiveWatchdogMs;
        return std::min(baseTimeoutMs, kActiveWatchdogMs);
    }
};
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

static constexpr const char* kSwellingControlPath =
    "/sys/class/power_supply/battery/batt_swelling_control";
static int gShutdownPipeFd[2] = {-1, -1};
static volatile sig_atomic_t gShutdownSignal = 0;

static bool resetSwellingControlAsyncSafe() {
    for (int attempt = 0; attempt < 3; ++attempt) {
        int fd = -1;
        do {
            fd = open(kSwellingControlPath, O_WRONLY | O_CLOEXEC);
        } while (fd < 0 && errno == EINTR);
        if (fd < 0) continue;
        const char zero = '0';
        ssize_t n = -1;
        do {
            n = write(fd, &zero, 1);
        } while (n < 0 && errno == EINTR);
        close(fd);
        if (n == 1) return true;
    }
    return false;
}

static void onTerminationSignal(int sig) {
    const sig_atomic_t prev = gShutdownSignal;
    gShutdownSignal = sig;
    if (prev == 0 && gShutdownPipeFd[1] >= 0) {
        const char byte = 'q';
        ssize_t n = -1;
        do {
            n = write(gShutdownPipeFd[1], &byte, 1);
        } while (n < 0 && errno == EINTR);
        (void)n;
        return;  // Sole-writer poller wakes immediately, writes '0', and terminates cleanly.
    }
    // Second signal or pipe unavailable: best-effort async-signal-safe reset before default exit.
    resetSwellingControlAsyncSafe();
    std::signal(sig, SIG_DFL);
    std::raise(sig);
}

static bool writeSwellingControl(bool relax) {
    int fd = -1;
    do {
        fd = open(kSwellingControlPath, O_WRONLY | O_CLOEXEC);
    } while (fd < 0 && errno == EINTR);
    if (fd < 0) return false;
    const char val = relax ? '1' : '0';
    ssize_t n = -1;
    do {
        n = write(fd, &val, 1);
    } while (n < 0 && errno == EINTR);
    const int savedErrno = errno;
    close(fd);
    errno = savedErrno;
    return n == 1;
}

static ChargingThermalSample readChargingThermalSampleFromSysfs() {
    ChargingThermalSample s{};
    std::string status_str;
    const bool hasStatus = readSysfsString("/sys/class/power_supply/battery/status", &status_str);
    const bool chargingStatus = hasStatus && (status_str == "Charging");
    if (!chargingStatus) {
        // Short-circuit whenever not actively Charging: zero blk_temp ADC reads and zero
        // HSI2C traffic. Preserve thermal latches until confirmed "Discharging" so transient
        // "Not charging"/"Full"/read-error pauses (even with fleeting online=0) cannot bypass
        // cooldown hysteresis.
        s.chargerStillAttached = isNonChargingLatchPreserved(hasStatus, status_str);
        return s;
    }
    int ac_online = readSysfsInt("/sys/class/power_supply/ac/online", 0);
    int usb_online = readSysfsInt("/sys/class/power_supply/usb/online", 0);
    int wireless_online = readSysfsInt("/sys/class/power_supply/wireless/online", 0);
    int wpc_online = readSysfsInt("/sys/class/power_supply/wpc/online", 0);
    int wc_status = readSysfsInt("/sys/class/power_supply/battery/wc_status", 0);
    const bool online = (ac_online != 0) || (usb_online != 0) ||
                        (wireless_online != 0) || (wc_status != 0) ||
                        (wpc_online != 0);
    s.activelyCharging = online && chargingStatus;
    // If status still reports Charging while online flags briefly race to 0, keep latches intact.
    s.chargerStillAttached = true;
    if (!s.activelyCharging) return s;
    s.battTempValid = readSysfsIntOk("/sys/class/power_supply/battery/temp", &s.battTempDeciC);
    // SM-L705F sb-adc.ko exposes blk_temp under power_supply/battery (covered by sysfs_battery).
    s.blkTempValid = readSysfsIntOk("/sys/class/power_supply/battery/blk_temp", &s.blkTempDeciC);
    int v_uv = 0;
    if (readSysfsIntOk("/sys/class/power_supply/battery/voltage_now", &v_uv) && v_uv > 0) {
        s.voltageMv = (v_uv > 100000) ? (v_uv / 1000) : v_uv;
    }
    return s;
}

static bool drainPowerSupplyUevents(int fd, UeventPlugTracker* plugTracker = nullptr,
                                    bool* overflowOut = nullptr, bool* plugChangeOut = nullptr,
                                    bool* materialChangeOut = nullptr) {
    bool changed = false;
    bool materialChanged = false;
    if (overflowOut) *overflowOut = false;
    if (plugChangeOut) *plugChangeOut = false;
    if (materialChangeOut) *materialChangeOut = false;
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
                materialChanged = true;
                continue;
            }
            break;
        }
        if (n > 0 && n <= static_cast<ssize_t>(sizeof(data)) && size == sizeof(src) &&
            src.nl_family == AF_NETLINK && src.nl_pid == 0 &&
            isPowerSupplyUevent(data, static_cast<size_t>(n))) {
            changed = true;
            if (plugTracker) {
                const UeventObserveResult obs =
                    plugTracker->observeUeventDetailed(data, static_cast<size_t>(n));
                if (obs.plugChanged) {
                    if (plugChangeOut) *plugChangeOut = true;
                    materialChanged = true;
                } else if ((obs.isBatteryTick && obs.batteryStateChanged) || obs.incompleteSupplyEvent) {
                    materialChanged = true;
                }
            } else {
                materialChanged = true;
            }
        }
    }
    if (materialChangeOut) *materialChangeOut = materialChanged;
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
    int rawCurMax = 0;
    int rawVoltMax = 0;
    if (legacy.chargerAcOnline || legacy.chargerUsbOnline || legacy.chargerWirelessOnline ||
        chargingOrFull) {
        if (!readSysfsIntOk("/sys/class/power_supply/battery/current_max", &rawCurMax) || rawCurMax <= 0) {
            (void)readSysfsIntOk("/sys/class/power_supply/battery/constant_charge_current_max", &rawCurMax);
        }
        if (rawCurMax <= 0 && legacy.chargerWirelessOnline) {
            if (!readSysfsIntOk("/sys/class/power_supply/wpc/current_max", &rawCurMax) || rawCurMax <= 0) {
                (void)readSysfsIntOk("/sys/class/power_supply/wireless/current_max", &rawCurMax);
            }
        }
        if (!readSysfsIntOk("/sys/class/power_supply/battery/voltage_max", &rawVoltMax) || rawVoltMax <= 0) {
            if (legacy.chargerWirelessOnline) {
                (void)readSysfsIntOk("/sys/class/power_supply/battery/wc_vout", &rawVoltMax);
            }
        }
    }
    legacy.maxChargingCurrent = normalizeChargingCurrentLimitUa(rawCurMax, legacy.chargerWirelessOnline);
    legacy.maxChargingVoltage = normalizeChargingVoltageLimitUv(rawVoltMax);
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
        s.maxChargingCurrent = info.legacy.legacy.maxChargingCurrent;
        s.maxChargingVoltage = info.legacy.legacy.maxChargingVoltage;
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
        ChargingThermalGovernor gov;
        ChargingThermalSample warm{true, true, 435, true, 440, 4200};
        if (!gov.evaluate(warm) || gov.effectivePollTimeoutMs(60000) != 10000) return 1;
        ChargingThermalSample hot{true, true, 480, true, 440, 4200};
        if (gov.evaluate(hot) || gov.effectivePollTimeoutMs(60000) != 60000) return 1;
        gw_wpc_auth::BoringSslWpcCrypto wpcCrypto;
        if (!wpcCrypto.isValidPublicKeyPoint(gw_wpc_auth::kSamsungRootPubKey1) ||
            !wpcCrypto.isValidPublicKeyPoint(gw_wpc_auth::kSamsungRootPubKey3)) {
            return 1;
        }
        sp<HealthBridge> svc = new HealthBridge();
        auto info = readHealthInfoFromSysfs();
        std::printf("[PASS] oww251 health@2.1 bridge instantiated (%p), fallback_level=%d%% (uevent-300s-dedup+wake-refresh+stall-guard+thermal-gov+wpc-adt-secp160r1 OK)\n",
                    svc.get(), info.legacy.legacy.batteryLevel);
        return 0;
    }

    // Fail-safe reset before serving: never inherit a stale batt_swelling_control=1 across restart.
    const bool startupSwellingResetOk = resetSwellingControlAsyncSafe();
    if (!startupSwellingResetOk) {
        ALOGW("ChargingThermalGovernor: startup batt_swelling_control reset failed; will retry in poller");
    }

    ALOGI("Starting OWW251 HIDL health@2.1 sysfs bridge for SM-L705F");
    android::hardware::configureRpcThreadpool(2, true);
    sp<HealthBridge> service = new HealthBridge();
    if (service->registerAsService("default") != android::OK) {
        ALOGE("Failed to register android.hardware.health@2.1::IHealth/default");
        return 1;
    }

    if (pipe2(gShutdownPipeFd, O_CLOEXEC | O_NONBLOCK) != 0) {
        gShutdownPipeFd[0] = -1;
        gShutdownPipeFd[1] = -1;
    }
    std::signal(SIGTERM, onTerminationSignal);
    std::signal(SIGINT, onTerminationSignal);

    // Event-triggered telemetry with burst coalescing, material-change deduplication,
    // instant screen-on / plug-transition refresh, uevent silent-stall recovery, and
    // closed-loop fail-safe charging thermal relaxation (batt_swelling_control).
    // This poller thread is the SOLE writer of batt_swelling_control during execution,
    // waking on gShutdownPipeFd[0] for race-free SIGTERM/SIGINT reset to 0.
    std::thread poller([service, startupSwellingResetOk]() {
        int fd = openPowerSupplyUevents();
        int64_t lastNetlinkRetryMs = steadyMs();
        if (fd >= 0) ALOGI("power_supply notifications: uevent+poll+display-watch");
        else ALOGI("power_supply notifications: poll-only+display-watch errno=%d", errno);
        HealthDisplayOffWatcher dispWatch;
        HealthUpdateSchedule schedule(steadyMs());
        UeventPlugTracker plugTracker;
        ChargingThermalGovernor thermalGov;
        // If startup reset to 0 failed, assume relaxation may still be latched so the poller
        // retries writing 0 immediately instead of falsely assuming appliedRelax=false.
        bool appliedRelax = !startupSwellingResetOk;
        int64_t lastThermalEvalMs = 0;

        // Suspend-safe CLOCK_BOOTTIME_ALARM timerfd for the 10s charging thermal watchdog.
        // Fail-closed: if a wake-capable alarm cannot be created or armed, NEVER enable
        // batt_swelling_control=1 (retain stock kernel thermal protection).
        const int thermalAlarmFd = timerfd_create(CLOCK_BOOTTIME_ALARM, TFD_NONBLOCK | TFD_CLOEXEC);
        bool thermalAlarmArmed = false;
        auto setThermalAlarm = [&](bool arm, int delayMs) -> bool {
            if (thermalAlarmFd < 0) return false;
            struct itimerspec its {};
            if (arm && delayMs > 0) {
                its.it_value.tv_sec = static_cast<time_t>(delayMs / 1000);
                its.it_value.tv_nsec = static_cast<long>((delayMs % 1000) * 1000000L);
            }
            if (timerfd_settime(thermalAlarmFd, 0, &its, nullptr) != 0) {
                thermalAlarmArmed = false;
                return false;
            }
            thermalAlarmArmed = arm && (delayMs > 0);
            return true;
        };

        auto readWirelessAttached = []() -> bool {
            if (readSysfsInt("/sys/class/power_supply/battery/wc_status", 0) != 0) return true;
            if (readSysfsInt("/sys/class/power_supply/wireless/online", 0) != 0) return true;
            // SM-L705F sec-battery sets battery/online to wireless cable enum (>= 10, e.g. 11=WPC)
            // when physically docked even if status is "Not charging" and batt_misc_event transiently clears to 0.
            const int battOnline = readSysfsInt("/sys/class/power_supply/battery/online", 1);
            const int wpcOnline = readSysfsInt("/sys/class/power_supply/wpc/online", 0);
            if (wpcOnline != 0) {
                if (battOnline >= 10) return true;
                std::string st;
                readSysfsString("/sys/class/power_supply/battery/status", &st);
                if (st == "Charging" || st == "Full") return true;
                int miscEv = 0;
                if (readSysfsIntOk("/sys/class/power_supply/battery/batt_misc_event", &miscEv) &&
                    gw_wpc_auth::extractAuthMiscState(miscEv) != gw_wpc_auth::WpcAuthMiscState::None) {
                    return true;
                }
            }
            return false;
        };

        gw_wpc_auth::WpcAdtAuthService wpcAuth(
            []() -> int {
                int v = -1;
                return readSysfsIntOk("/sys/class/power_supply/battery/batt_misc_event", &v) ? v : -1;
            },
            readWirelessAttached,
            [](const char* level, const char* msg) {
                if (level && level[0] == 'W') {
                    ALOGW("WpcAdtAuth: %s", msg);
                } else {
                    ALOGI("WpcAdtAuth: %s", msg);
                }
            });
        wpcAuth.start();

        bool wirelessAttached = false;
        auto pollWpcAuthMiscEvent = [&](bool forceCheck) {
            if (gShutdownSignal != 0) return;
            const bool prevAttached = wirelessAttached;
            wirelessAttached = readWirelessAttached();
            if (!wirelessAttached) {
                if (prevAttached || wpcAuth.isRunningAuth() || forceCheck) {
                    wpcAuth.notifyMiscEvent(0, false);
                }
                return;
            }
            int miscEvent = 0;
            if (readSysfsIntOk("/sys/class/power_supply/battery/batt_misc_event", &miscEvent)) {
                wpcAuth.notifyMiscEvent(miscEvent, true);
            }
        };

        auto syncChargingThermal = [&](int64_t nowMs) {
            if (gShutdownSignal != 0) return;
            lastThermalEvalMs = nowMs;
            const ChargingThermalSample sample = readChargingThermalSampleFromSysfs();
            bool wantRelax = thermalGov.evaluate(sample);
            if (gShutdownSignal != 0) return;
            if (wantRelax) {
                // Fail-closed: require a wake-capable 10s CLOCK_BOOTTIME_ALARM before enabling
                // or keeping batt_swelling_control=1 across s2idle suspend.
                if (!setThermalAlarm(true, ChargingThermalGovernor::kActiveWatchdogMs)) {
                    ALOGW("ChargingThermalGovernor: CLOCK_BOOTTIME_ALARM arm failed (fd=%d errno=%d); refusing relaxation",
                          thermalAlarmFd, errno);
                    thermalGov.relaxActive = false;
                    wantRelax = false;
                }
            }
            if (wantRelax != appliedRelax) {
                if (writeSwellingControl(wantRelax)) {
                    appliedRelax = wantRelax;
                    ALOGI("ChargingThermalGovernor: batt_swelling_control -> %d (chg=%d batt=%d/%d blk=%d/%d v=%dmV trip=%d alarm=%d)",
                          appliedRelax ? 1 : 0, sample.activelyCharging ? 1 : 0,
                          sample.battTempValid ? 1 : 0, sample.battTempDeciC,
                          sample.blkTempValid ? 1 : 0, sample.blkTempDeciC,
                          sample.voltageMv, thermalGov.thermalTripped ? 1 : 0,
                          thermalAlarmArmed ? 1 : 0);
                } else {
                    ALOGW("ChargingThermalGovernor: failed writing batt_swelling_control=%d errno=%d (%s)",
                          wantRelax ? 1 : 0, errno, strerror(errno));
                    if (wantRelax) {
                        thermalGov.relaxActive = false;
                    }
                }
            }
            const bool needAlarm = thermalGov.relaxActive || thermalGov.preArmWatchdog || appliedRelax;
            if (needAlarm) {
                if (!setThermalAlarm(true, ChargingThermalGovernor::kActiveWatchdogMs) && appliedRelax) {
                    ALOGW("ChargingThermalGovernor: alarm rearm failed while relaxed (errno=%d); disengaging batt_swelling_control",
                          errno);
                    thermalGov.relaxActive = false;
                    if (writeSwellingControl(false)) {
                        appliedRelax = false;
                    }
                }
            } else if (thermalAlarmArmed) {
                (void)setThermalAlarm(false, 0);
            }
        };

        bool lastScreenOff = readDisplayOffFlag();
        const int64_t initMs = steadyMs();
        bool isCharging = service->updateIfChanged(initMs, lastScreenOff, true /* force */);
        bool prevCharging = isCharging;
        if (isCharging || appliedRelax) syncChargingThermal(initMs);
        pollWpcAuthMiscEvent(/*forceCheck=*/true);
        schedule.setMode(fd >= 0, isCharging);
        bool sawUeventSinceLastUpdate = false;
        while (gShutdownSignal == 0) {
            dispWatch.ensureWatch();
            const int dispFd = dispWatch.fd();
            const bool screenOff = readDisplayOffFlag();
            struct pollfd pfds[4];
            nfds_t nfds = 0;
            const int shutSlot = (gShutdownPipeFd[0] >= 0) ? static_cast<int>(nfds++) : -1;
            if (shutSlot >= 0) pfds[shutSlot] = pollfd{gShutdownPipeFd[0], POLLIN, 0};
            const int ueventSlot = (fd >= 0) ? static_cast<int>(nfds++) : -1;
            if (ueventSlot >= 0) pfds[ueventSlot] = pollfd{fd, POLLIN, 0};
            const int dispSlot = (dispFd >= 0) ? static_cast<int>(nfds++) : -1;
            if (dispSlot >= 0) pfds[dispSlot] = pollfd{dispFd, POLLIN, 0};
            const int alarmSlot = (thermalAlarmFd >= 0) ? static_cast<int>(nfds++) : -1;
            if (alarmSlot >= 0) pfds[alarmSlot] = pollfd{thermalAlarmFd, POLLIN, 0};

            const int64_t prePollMs = steadyMs();
            int waitMs = schedule.timeoutMs(prePollMs, screenOff);
            const bool needThermalWatchdog =
                thermalGov.relaxActive || thermalGov.preArmWatchdog || appliedRelax;
            if (needThermalWatchdog) {
                waitMs = thermalGov.effectivePollTimeoutMs(waitMs);
                if (lastThermalEvalMs > 0) {
                    int64_t rem = (lastThermalEvalMs + ChargingThermalGovernor::kActiveWatchdogMs) - prePollMs;
                    if (rem < 0) rem = 0;
                    if (rem < waitMs) waitMs = static_cast<int>(rem);
                }
            }

            int ret = poll(nfds > 0 ? pfds : nullptr, nfds, waitMs);
            if (gShutdownSignal != 0 ||
                (shutSlot >= 0 && ret > 0 && (pfds[shutSlot].revents & (POLLIN | POLLERR | POLLHUP)))) {
                break;
            }
            const int64_t nowMs = steadyMs();
            bool forceRefresh = false;

            if (fd < 0 && (nowMs - lastNetlinkRetryMs) >= 60000LL) {
                lastNetlinkRetryMs = nowMs;
                fd = openPowerSupplyUevents();
                if (fd >= 0) {
                    ALOGI("power_supply netlink uevents re-opened cleanly");
                    schedule.setMode(true, isCharging);
                    pollWpcAuthMiscEvent(/*forceCheck=*/true);
                }
            } else if (ueventSlot >= 0 && ((ret < 0 && errno != EINTR) ||
                (ret > 0 && (pfds[ueventSlot].revents & (POLLERR | POLLHUP | POLLNVAL))))) {
                ALOGW("power_supply uevents unavailable; attempting reopen / 15s fallback");
                close(fd);
                fd = openPowerSupplyUevents();
                lastNetlinkRetryMs = nowMs;
                schedule.setMode(fd >= 0, isCharging);
                pollWpcAuthMiscEvent(/*forceCheck=*/true);
            } else if (ueventSlot >= 0 && ret > 0 && (pfds[ueventSlot].revents & POLLIN)) {
                bool overflow = false;
                bool plugEvent = false;
                bool materialChange = false;
                if (drainPowerSupplyUevents(fd, &plugTracker, &overflow, &plugEvent, &materialChange)) {
                    sawUeventSinceLastUpdate = true;
                    if (plugEvent || overflow || materialChange || isCharging || wirelessAttached || wpcAuth.isRunningAuth()) {
                        pollWpcAuthMiscEvent(/*forceCheck=*/plugEvent || overflow);
                    }
                    if (plugEvent || overflow) {
                        schedule.forceImmediate(nowMs);
                        forceRefresh = true;
                    } else if (screenOff && !isCharging && !materialChange) {
                        // Routine sec_bat_monitor_work resume tick with unchanged Discharging
                        // status & capacity while screen is OFF: mark netlink alive without
                        // firing an 18-file sysfs/ADC/HSI2C sweep every s2idle wake.
                        schedule.noteUeventAlive();
                    } else {
                        schedule.event(nowMs);
                    }
                }
            }

            if (dispSlot >= 0 && ret > 0 && (pfds[dispSlot].revents & POLLIN)) {
                (void)dispWatch.drainAndRefresh();
            }
            bool thermalAlarmFired = false;
            if (alarmSlot >= 0 && ret > 0 && (pfds[alarmSlot].revents & POLLIN)) {
                uint64_t expirations = 0;
                while (read(thermalAlarmFd, &expirations, sizeof(expirations)) > 0) {}
                thermalAlarmFired = true;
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
                if (isCharging || prevCharging || appliedRelax || thermalGov.relaxActive ||
                    thermalGov.preArmWatchdog || thermalGov.thermalTripped) {
                    syncChargingThermal(nowMs);
                }
                if (isCharging || prevCharging || wirelessAttached || wpcAuth.isRunningAuth()) {
                    pollWpcAuthMiscEvent(/*forceCheck=*/false);
                }
                prevCharging = isCharging;
                if (schedule.noteFallbackObservedChange(coreChanged, sawUeventSinceLastUpdate)) {
                    ALOGW("power_supply uevents silently stalled (2+ missed changes); reopening netlink & using 15s fallback");
                    if (fd >= 0) close(fd);
                    fd = openPowerSupplyUevents();
                    lastNetlinkRetryMs = nowMs;
                }
                sawUeventSinceLastUpdate = false;
                schedule.setMode(fd >= 0, isCharging);
                schedule.updated(nowMs);
            } else if ((thermalGov.relaxActive || thermalGov.preArmWatchdog || appliedRelax) &&
                       (thermalAlarmFired ||
                        (nowMs - lastThermalEvalMs) >= ChargingThermalGovernor::kActiveWatchdogMs)) {
                syncChargingThermal(nowMs);
            }
        }

        // Shutdown priority:
        // 1. Signal WPC auth worker to cancel immediately (non-blocking).
        // 2. Restore stock thermal protection (batt_swelling_control=0) FIRST before any join().
        // 3. Join WPC worker; if first reset failed, retry once more before exiting.
        wpcAuth.requestStop();
        bool resetOk = resetSwellingControlAsyncSafe();
        wpcAuth.stop();
        if (!resetOk) {
            resetOk = resetSwellingControlAsyncSafe();
        }
        if (thermalAlarmFd >= 0) {
            if (resetOk) (void)setThermalAlarm(false, 0);
            close(thermalAlarmFd);
        }
        if (fd >= 0) close(fd);
        const int sig = static_cast<int>(gShutdownSignal);
        if (resetOk) {
            ALOGI("ChargingThermalGovernor: graceful shutdown (sig=%d), batt_swelling_control reset to 0", sig);
        } else {
            ALOGE("ChargingThermalGovernor: shutdown (sig=%d), batt_swelling_control reset FAILED", sig);
        }
        if (sig > 0) {
            std::signal(sig, SIG_DFL);
            std::raise(sig);
            std::_Exit(128 + sig);
        }
        std::_Exit(0);
    });
    poller.detach();

    ALOGI("Registered android.hardware.health@2.1::IHealth/default");
    android::hardware::joinRpcThreadpool();
    return 0;
}
