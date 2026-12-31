/*
 * GW-Advanced Virtual Bezel, Touch Stabilizer & Physical Key Remapper Daemon (gw_bezel_daemon) v3
 * Target: OPPO Watch X3 (OWW261_11_A.318) / X2 (OWW251, Android 11) on Samsung Galaxy Watch Ultra (SM-L705F).
 *
 * Root-cause architecture (verified against SM-L705F stock detent_bezel.idc + zinitix_ts_ztm730.ko +
 * 2026-12-30 live session logs + OPPO Watch X3 A.318 framework/services/HeyLauncher):
 *   1. SM-L705F stock "detent_bezel" emits EV_REL REL_WHEEL (+1 CW / -1 CCW) + EV_ABS ABS_MISC
 *      (0..59, ~30 detents/rev = 12 deg/detent). OPPO sets config_verticalScrollFactor = 0.125 dp
 *      (0.265625 px/count — 512x smaller) for its physical optical crown.
 *   2. Zinitix ZTM730 touch mirror ("sec_touchscreen", BUS_VIRTUAL) stabilizes stationary tap micro-jitter
 *      (<=8px), enforces strict MT Protocol B per-slot tracking (fixing BTN_TOUCH slot-0 corruption and
 *      suppressed-jitter Protocol B coordinate drift), and cleanly lifts all active touch slots on
 *      SYN_DROPPED, KEY_SLEEP, and /dev/.oww251_display_off transitions (via zero-CPU inotify) so touch
 *      NEVER locks up or dies after sleep.
 *   3. Virtual Bezel UX v3:
 *      - Behavior A: Right-arc activate -> full 360-degree continuous spin (mBezelSessionActive latches on
 *        right-arc start and permits crossing 12/6 o'clock until 450ms idle, physical touch, or screen off).
 *      - Behavior B: Control Panel (GlobalWindowView / SystemUI quick settings) horizontal page flipping
 *        (smooth 360<->120 @ y=240 swipe on bezel turn).
 *      - Behavior C: WatchFace / Tiles (HeyLauncher Launcher / HealthCenter) horizontal tile switching.
 *      - Passive zero-overhead focus updates via UDP `FOCUS <pkg>/<cls>` from WatchBackKey AccessibilityService.
 *   4. Global Back & Non-Conflicting Edge Back:
 *      - Native kernel EV_KEY KEY_BACK (158) injection via virtual "gw_key_remap" uinput (UDP `BACK`,
 *        hardware Back binding, and strict horizontal-dominant left-edge swipe `dx > |dy| * 1.8`).
 *   5. Physical Key Remapper:
 *      - Zero-idle-CPU evdev monitor for SM-L705F gpio_keys (580 Function/Back + auto-detected Action/Quick),
 *        s2mpw05-power-keys (116 Top/Crown), and ssp_hotkey.
 *      - Short/double/long press remapping persisted in /data/system/gw_keys.conf (UDP KEYGET/KEYSET/KEYRESET).
 *      - Default: Long-press Action/Function button (1.6s) -> NONE;
 *        Short-press Function button -> instant native global BACK; Short-press Action button -> FLASHLIGHT;
 *        Top button untouched (DEFAULT, ungrabbed) unless customized.
 */

#define LOG_TAG "gw-bezel-daemon"

#include <arpa/inet.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <log/log.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <climits>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifndef KEY_APPSELECT
#define KEY_APPSELECT 0x244
#endif

namespace {

static constexpr uint16_t kControlPort = 47321;
static constexpr const char* kConfigPath = "/data/system/gw_bezel.conf";
static constexpr const char* kConfigTmpPath = "/data/system/gw_bezel.conf.tmp";
static constexpr const char* kKeysConfigPath = "/data/system/gw_keys.conf";
static constexpr const char* kKeysConfigTmpPath = "/data/system/gw_keys.conf.tmp";
static constexpr const char* kDisplayOffPath = "/dev/.oww251_display_off";
static constexpr const char* kBezelDevName = "detent_bezel";
static constexpr int kConfigVersion = 2;
static constexpr int kKeysConfigVersion = 1;

static constexpr int kScreenW = 480;
static constexpr int kScreenH = 480;
static constexpr int kTouchCenterX = 240;
static constexpr int kTouchStartDownY = 390;
static constexpr int kTouchStartUpY = 90;
static constexpr int kTouchMinY = 56;
static constexpr int kTouchMaxY = 424;
static constexpr int kTouchSlopPx = 9;         // Matches OPPO 4dp (~8.5px @ 340dpi)
static constexpr int64_t kTouchIdleReleaseMs = 150;
static constexpr int64_t kPacerIntervalMs = 8; // 125 Hz smooth optical-crown frame pacing
static constexpr int64_t kAngleTrackMaxGapMs = 180;
static constexpr int64_t kStreakMaxGapMs = 190;
static constexpr int64_t kBezelHapticMinGapMs = 34; // Samsung Watch Ultra detent tick min gap
static constexpr int64_t kBezelSessionTimeoutMs = 450; // Behavior A full-ring session timeout
static constexpr int kHorizSwipeY = 240;
static constexpr int kHorizRightX = 360;
static constexpr int kHorizLeftX = 120;
static constexpr int kHorizSwipeSteps = 7;
static constexpr int64_t kHorizFlipCooldownMs = 260;
static constexpr int64_t kDoubleTapWindowMs = 280;

static constexpr uint16_t kKeyCodeTopPower = 116;      // s2mpw05-power-keys (2 o'clock)
static constexpr uint16_t kKeyCodeFuncBack = 580;      // gpio_keys KEY_APPSELECT 0x244 (4 o'clock)
static constexpr uint16_t kKeyCodeBezelCancel = 0x02be;

static std::atomic<bool> gRunning{true};

static void handleSignal(int) {
    gRunning.store(false, std::memory_order_release);
}

static int64_t monotonicMs() {
    struct timespec ts {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000LL + ts.tv_nsec / 1000000LL;
}

static bool readDisplayOffFile(const char* path = kDisplayOffPath) {
    std::ifstream ifs(path);
    if (!ifs) return false;
    char ch = '0';
    ifs >> ch;
    return ch == '1';
}

enum class BezelMode : int {
    TOUCH = 0,   // Global virtual touchscreen drag fallback
    ROTARY = 1,  // Native SOURCE_ROTARY_ENCODER optical-crown scaled (default, Samsung feel)
};

enum class FocusWindowKind : int {
    NORMAL = 0,
    CONTROL_PANEL = 1,
    WATCHFACE_TILES = 2,
    APP_GRID = 3,
};

static const char* focusKindStr(FocusWindowKind kind) {
    switch (kind) {
        case FocusWindowKind::CONTROL_PANEL: return "ctrl_panel";
        case FocusWindowKind::WATCHFACE_TILES: return "watchface";
        case FocusWindowKind::APP_GRID: return "grid";
        default: return "normal";
    }
}

static FocusWindowKind classifyFocusWindow(const std::string& focusTag) {
    if (focusTag.empty()) return FocusWindowKind::NORMAL;
    const bool launcher = focusTag.rfind("com.heytap.wearable.launcher/", 0) == 0;
    if (launcher || focusTag.rfind("com.android.systemui/", 0) == 0) {
        for (const char* name : {"GlobalWindowView", "GlobalWindowContainerView", "StatusBarWindowView",
                                 "QuickSettings", "QuickCenter", "ControlPanel", "ControlCenter"}) {
            if (focusTag.find(name) != std::string::npos) return FocusWindowKind::CONTROL_PANEL;
        }
    }
    if (launcher) {
        for (const char* name : {"android.widget.GridView", "Honeycomb", "HoneyComb", "Beehive", "BeeHive", "AppGrid", "AppsGrid",
                                 "Hexagon", "BubbleGrid", "GridMenu"}) {
            if (focusTag.find(name) != std::string::npos) return FocusWindowKind::APP_GRID;
        }
    }
    // A Launcher prefix also matches LauncherAppListActivity. Leave ordinary
    // lists on the normal rotary path and match the dial activity exactly.
    if (focusTag == "com.heytap.wearable.launcher/com.heytap.wearable.launcher.Launcher" ||
        focusTag == "com.heytap.wearable.launcher/.Launcher" ||
        (launcher && (focusTag.find("WatchFace") != std::string::npos ||
                      focusTag.find("Watchface") != std::string::npos ||
                      focusTag.find("TilePager") != std::string::npos)) ||
        focusTag.find("com.heytap.wearable.healthcenter") != std::string::npos ||
        focusTag.find("HealthCenter") != std::string::npos ||
        focusTag.find("\xe5\x81\xa5\xe5\xba\xb7\xe4\xb8\xad\xe5\xbf\x83") != std::string::npos) {
        return FocusWindowKind::WATCHFACE_TILES;
    }
    return FocusWindowKind::NORMAL;
}

static bool isSmartEdgeBackAllowed(const std::string& focusTag, FocusWindowKind kind, int edgeBackMode) {
    if (edgeBackMode <= 0) return false;
    // Never steal left-to-right swipes on WatchFace/Tiles or Control Panel pages
    if (kind != FocusWindowKind::NORMAL) {
        return false;
    }
    if (edgeBackMode >= 2) return true;
    // Smart mode (1): avoid double-back on native ColorOS SwipeDismissLayout activities,
    // while enabling reliable global edge-back on 3rd-party / Compose apps (e.g. Bilibili) & dialogs.
    if (focusTag.rfind("com.heytap.", 0) == 0 ||
        focusTag.rfind("com.oplus.", 0) == 0 ||
        focusTag.rfind("com.android.settings/", 0) == 0) {
        return false;
    }
    return true;
}

struct BezelConfig {
    int version = kConfigVersion;
    bool enabled = true;
    BezelMode mode = BezelMode::ROTARY;
    int sensitivity = 55;     // 1..100 (55 => ~353 counts => ~94px/detent; 85 => ~130px Samsung stock)
    bool rightOnly = true;    // Restrict initiation to angular arc [arcMin..arcMax]
    int arcMin = 0;           // 0..59 (0 = 12 o'clock)
    int arcMax = 30;          // 0..59 (30 = 6 o'clock; right semicircle = 0..30)
    bool invert = false;      // False: CW (slide down right edge) scrolls list down / flips next
    bool accel = true;        // Samsung-style speed acceleration on rapid flicks
    bool haptic = true;       // Samsung One UI Watch CS40L26 detent haptic feedback
    int hapticStrength = 55;  // 1..100 (55 => crisp Watch Ultra detent tick)
    bool rightActivateFullRing = true; // Behavior A: start in right arc, spin freely across full 360 deg
    bool ctrlPanelHoriz = true;        // Behavior B: Control Panel horizontal page switch
    bool watchfaceHoriz = true;        // Behavior C: WatchFace / Tiles horizontal tile switch
    int edgeBack = 1;                  // 0=off, 1=smart (3rd-party/Compose), 2=global (non-WF/CP)

    void clamp() {
        sensitivity = std::max(1, std::min(100, sensitivity));
        arcMin = ((arcMin % 60) + 60) % 60;
        arcMax = ((arcMax % 60) + 60) % 60;
        hapticStrength = std::max(1, std::min(100, hapticStrength));
        edgeBack = std::max(0, std::min(2, edgeBack));
    }

    const char* modeStr() const {
        return (mode == BezelMode::ROTARY) ? "rotary" : "touch";
    }
};

// Pure helper functions (also verified in --self-test)
struct EvdevProbeBackoff {
    static constexpr int kMinIntervalMs = 1000;
    static constexpr int kMaxIntervalMs = 30000;
    int64_t lastProbeMs = 0;
    int intervalMs = kMinIntervalMs;

    bool shouldProbe(bool missingAny, bool displayOff, int64_t nowMs) const {
        if (!missingAny || displayOff) return false;
        if (lastProbeMs == 0) return true;
        return (nowMs - lastProbeMs) >= intervalMs;
    }

    void noteProbeDone(int64_t nowMs, bool stillMissing) {
        lastProbeMs = nowMs;
        if (!stillMissing) {
            intervalMs = kMinIntervalMs;
        } else {
            intervalMs = std::min(kMaxIntervalMs, intervalMs * 2);
        }
    }

    void resetOnWake() {
        lastProbeMs = 0;
        intervalMs = kMinIntervalMs;
    }

    int nextPollTimeoutMs(bool missingAny, bool displayOff, bool hasDisplayWatch, int64_t nowMs) const {
        if (!missingAny) return -1;
        if (displayOff && hasDisplayWatch) return -1;
        if (lastProbeMs == 0) return kMinIntervalMs;
        const int64_t rem = (lastProbeMs + intervalMs) - nowMs;
        if (rem <= 100) return 100;
        return static_cast<int>(std::min<int64_t>(rem, kMaxIntervalMs));
    }
};

static bool isAngleInArc(int angle, bool rightOnly, int arcMin, int arcMax) {
    if (!rightOnly) return true;
    if (angle < 0 || angle > 59) return false;
    if (arcMin <= arcMax) {
        return angle >= arcMin && angle <= arcMax;
    }
    return angle >= arcMin || angle <= arcMax;
}

// Signed shortest delta on the 0..59 clock ring -> [-30, +29]
static int wrapAngleDelta60(int prevAngle, int curAngle) {
    if (prevAngle < 0 || prevAngle > 59 || curAngle < 0 || curAngle > 59) {
        return 0;
    }
    int d = curAngle - prevAngle;
    if (d > 29) d -= 60;
    if (d < -30) d += 60;
    return d;
}

// Uniform 1:1 hardware detent mapping (v0.4.2):
// Do NOT amplify a single REL_WHEEL detent using noisy ZTM730 ABS_MISC jumps (previously 1..6x),
// which stacked with velocity scaling and tripped OPPO CrownAnim -12000px fling jumps.
static int computeEffectiveDetents(int wheelDelta, int /*prevAngle*/, int /*curAngle*/,
                                   int64_t /*dtMs*/, bool /*sameDir*/) {
    return static_cast<int>(std::max<int64_t>(1, std::min<int64_t>(2, std::abs(static_cast<int64_t>(wheelDelta)))));
}

// Gentle, continuous speed curve (returns percentage 100..135).
// Slow precision clicks stay 1.00x; brisk continuous spins ramp linearly without cliff jumps.
static int computeVelocityScaleX100(bool accelEnabled, int64_t dtMs, int streak, int /*detents*/) {
    if (!accelEnabled || streak <= 1 || dtMs < 0 || dtMs > kStreakMaxGapMs) {
        return 100;
    }
    const int64_t clampedDt = std::max<int64_t>(30, std::min<int64_t>(160, dtMs));
    int scale = 100 + static_cast<int>(((160 - clampedDt) * 30) / 130);  // 100..130 linear
    if (streak >= 4) scale += 5;
    return std::min(135, scale);
}

// Samsung Watch Ultra CS40L26 speed-aware bezel detent intensity (ISehVibrator 1..10000).
// Slow precision clicks get full crisp tactile click; fast spins tighten slightly so ticks stay distinct.
static int computeBezelHapticIntensity(int hapticStrength, int64_t dtMs) {
    const int s = std::max(1, std::min(100, hapticStrength));
    const int base = 2200 + (s * 6800) / 100;  // 2268..9000 (default 55 => 5940)
    int pct = 100;
    if (dtMs >= 0 && dtMs < 60) {
        pct = 74;
    } else if (dtMs >= 60 && dtMs < 95) {
        pct = 88;
    }
    return std::max(1500, std::min(10000, (base * pct) / 100));
}

// OPPO Watch X2/X3 config_verticalScrollFactor = 0.125 dp = 0.265625 px/count.
// Map sens 1..100 -> 104..560 micro-counts/detent (~28px..149px/detent; sens=55 => ~94px,
// sens=85 => ~130px matching Samsung SM-L705F stock 64dp = 136px).
static int computeRotaryCounts(int sensitivity) {
    int s = std::max(1, std::min(100, sensitivity));
    return 100 + (s * 460) / 100;
}

static int computeTouchStepPx(int sensitivity) {
    int s = std::max(1, std::min(100, sensitivity));
    // 22 px at sens=1, 82 px at sens=55, 132 px at sens=100
    return 21 + (s * 111) / 100;
}

static std::string serializeConfig(const BezelConfig& cfg) {
    char buf[448];
    std::snprintf(buf, sizeof(buf),
                  "ver=%d enabled=%d mode=%s sens=%d right_only=%d arc_min=%d arc_max=%d invert=%d accel=%d "
                  "haptic=%d haptic_strength=%d full_ring=%d ctrl_horiz=%d wf_horiz=%d edge_back=%d",
                  kConfigVersion,
                  cfg.enabled ? 1 : 0, cfg.modeStr(), cfg.sensitivity,
                  cfg.rightOnly ? 1 : 0, cfg.arcMin, cfg.arcMax,
                  cfg.invert ? 1 : 0, cfg.accel ? 1 : 0,
                  cfg.haptic ? 1 : 0, cfg.hapticStrength,
                  cfg.rightActivateFullRing ? 1 : 0,
                  cfg.ctrlPanelHoriz ? 1 : 0,
                  cfg.watchfaceHoriz ? 1 : 0,
                  cfg.edgeBack);
    return std::string(buf);
}

static bool applyKeyValues(const std::string& line, BezelConfig* cfg, int* parsedVersionOut = nullptr) {
    if (!cfg) return false;
    std::istringstream iss(line);
    std::string tok;
    bool any = false;
    int parsedVer = 1;
    while (iss >> tok) {
        size_t eq = tok.find('=');
        if (eq == std::string::npos || eq == 0) continue;
        std::string k = tok.substr(0, eq);
        std::string v = tok.substr(eq + 1);
        if (k == "ver") {
            parsedVer = std::atoi(v.c_str());
            cfg->version = parsedVer;
            any = true;
        } else if (k == "enabled") {
            cfg->enabled = (std::atoi(v.c_str()) != 0);
            any = true;
        } else if (k == "mode") {
            if (v == "rotary") {
                cfg->mode = BezelMode::ROTARY;
                any = true;
            } else if (v == "touch") {
                cfg->mode = BezelMode::TOUCH;
                any = true;
            }
        } else if (k == "sens" || k == "sensitivity") {
            cfg->sensitivity = std::atoi(v.c_str());
            any = true;
        } else if (k == "right_only") {
            cfg->rightOnly = (std::atoi(v.c_str()) != 0);
            any = true;
        } else if (k == "arc_min") {
            cfg->arcMin = std::atoi(v.c_str());
            any = true;
        } else if (k == "arc_max") {
            cfg->arcMax = std::atoi(v.c_str());
            any = true;
        } else if (k == "invert") {
            cfg->invert = (std::atoi(v.c_str()) != 0);
            any = true;
        } else if (k == "accel") {
            cfg->accel = (std::atoi(v.c_str()) != 0);
            any = true;
        } else if (k == "haptic") {
            cfg->haptic = (std::atoi(v.c_str()) != 0);
            any = true;
        } else if (k == "haptic_strength") {
            cfg->hapticStrength = std::atoi(v.c_str());
            any = true;
        } else if (k == "full_ring") {
            cfg->rightActivateFullRing = (std::atoi(v.c_str()) != 0);
            any = true;
        } else if (k == "ctrl_horiz") {
            cfg->ctrlPanelHoriz = (std::atoi(v.c_str()) != 0);
            any = true;
        } else if (k == "wf_horiz") {
            cfg->watchfaceHoriz = (std::atoi(v.c_str()) != 0);
            any = true;
        } else if (k == "edge_back") {
            cfg->edgeBack = std::atoi(v.c_str());
            any = true;
        }
    }
    if (parsedVersionOut) *parsedVersionOut = parsedVer;
    cfg->clamp();
    return any;
}

// Live UI commands must not turn a malformed value into a default. Keep the
// separate legacy-file parser/migration unchanged.
static bool parseControlSet(const std::string& line, const BezelConfig& base,
                            BezelConfig* out) {
    if (!out) return false;
    BezelConfig next = base;
    std::istringstream iss(line);
    std::set<std::string> seen;
    std::string tok;
    bool any = false;
    while (iss >> tok) {
        const size_t eq = tok.find('=');
        if (eq == std::string::npos || eq == 0 || eq + 1 >= tok.size()) return false;
        std::string k = tok.substr(0, eq);
        const std::string v = tok.substr(eq + 1);
        if (k == "sensitivity") k = "sens";
        if (!seen.insert(k).second) return false;
        if (k == "mode") {
            if (v == "rotary") next.mode = BezelMode::ROTARY;
            else if (v == "touch") next.mode = BezelMode::TOUCH;
            else return false;
        } else {
            int n = 0;
            for (const char c : v) {
                if (c < '0' || c > '9' || n > 100) return false;
                n = n * 10 + (c - '0');
            }
            if (k == "ver") {
                if (n != kConfigVersion) return false;
            } else if (k == "sens") {
                if (n < 1 || n > 100) return false;
                next.sensitivity = n;
            } else if (k == "haptic_strength") {
                if (n < 1 || n > 100) return false;
                next.hapticStrength = n;
            } else if (k == "arc_min" || k == "arc_max") {
                if (n > 59) return false;
                if (k == "arc_min") next.arcMin = n;
                else next.arcMax = n;
            } else if (k == "edge_back") {
                if (n > 2) return false;
                next.edgeBack = n;
            } else {
                if (n > 1) return false;
                if (k == "enabled") next.enabled = (n == 1);
                else if (k == "right_only") next.rightOnly = (n == 1);
                else if (k == "invert") next.invert = (n == 1);
                else if (k == "accel") next.accel = (n == 1);
                else if (k == "haptic") next.haptic = (n == 1);
                else if (k == "full_ring") next.rightActivateFullRing = (n == 1);
                else if (k == "ctrl_horiz") next.ctrlPanelHoriz = (n == 1);
                else if (k == "wf_horiz") next.watchfaceHoriz = (n == 1);
                else return false;
            }
        }
        any = true;
    }
    if (!any) return false;
    next.version = kConfigVersion;
    *out = next;
    return true;
}

static bool saveTextFileAtomic(const char* path, const char* tmpPath, const std::string& content) {
    if (!path || !tmpPath) return false;
    std::ofstream ofs(tmpPath, std::ios::trunc);
    if (!ofs) return false;
    ofs << content;
    ofs.flush();
    if (!ofs.good()) return false;
    ofs.close();
    if (ofs.fail()) return false;
    chmod(tmpPath, 0644);
    return (rename(tmpPath, path) == 0);
}

static bool saveConfigFile(const char* path, const char* tmpPath, const BezelConfig& cfg) {
    return saveTextFileAtomic(path, tmpPath, serializeConfig(cfg) + "\n");
}

static bool loadConfigFile(const char* path, const char* tmpPath, BezelConfig* cfg) {
    std::ifstream ifs(path);
    if (!ifs) return false;
    std::string content((std::istreambuf_iterator<char>(ifs)),
                        std::istreambuf_iterator<char>());
    int parsedVer = 1;
    if (!applyKeyValues(content, cfg, &parsedVer)) {
        return false;
    }
    // Seamless v0.3.6 -> v0.3.7 migration: upgrade legacy v1 (default touch) config to v2 native rotary
    // while preserving the user's right_only/arc/invert preferences.
    if (parsedVer < kConfigVersion) {
        cfg->version = kConfigVersion;
        cfg->mode = BezelMode::ROTARY;
        cfg->accel = true;
        if (tmpPath) {
            (void)saveConfigFile(path, tmpPath, *cfg);
        }
    }
    return true;
}

/*
 * Non-blocking Samsung CS40L26 bezel detent & key haptic client.
 * Lazily dlopens libbinder_ndk.so on a background worker thread so haptic Binder IPC
 * never blocks the 125 Hz input loop and never adds a hard DT_NEEDED link dependency.
 */
class BezelHapticClient {
public:
    BezelHapticClient() = default;
    ~BezelHapticClient() { stop(); }

    void start() {
        std::lock_guard<std::mutex> lock(mMutex);
        if (mWorker.joinable()) return;
        mStopping = false;
        mWorker = std::thread([this]() { workerLoop(); });
    }

    void stop() {
        std::thread w;
        {
            std::lock_guard<std::mutex> lock(mMutex);
            mStopping = true;
            w = std::move(mWorker);
            mCv.notify_all();
        }
        if (w.joinable()) w.join();
    }

    void triggerDetent(int intensity) {
        std::lock_guard<std::mutex> lock(mMutex);
        if (mStopping || !mWorker.joinable()) return;
        mPendingIntensity = intensity;
        mHasPending = true;
        mCv.notify_one();
    }

private:
    struct BinderApi {
        void* dl = nullptr;
        void* (*checkService)(const char*) = nullptr;
        void* (*defineClass)(const char*, void* (*)(void*), void (*)(void*),
                             int32_t (*)(void*, uint32_t, const void*, void*)) = nullptr;
        bool (*associateClass)(void*, const void*) = nullptr;
        int32_t (*getExtension)(void*, void**) = nullptr;
        bool (*isAlive)(const void*) = nullptr;
        void (*decStrong)(void*) = nullptr;
        int32_t (*prepareTx)(void*, void**) = nullptr;
        int32_t (*transact)(void*, uint32_t, void**, void**, uint32_t) = nullptr;
        int32_t (*writeI32)(void*, int32_t) = nullptr;
        int32_t (*writeByte)(void*, int8_t) = nullptr;
        int32_t (*writeBinder)(void*, void*) = nullptr;
        int32_t (*readStatus)(const void*, void**) = nullptr;
        void (*delParcel)(void*) = nullptr;
        bool (*statusIsOk)(const void*) = nullptr;
        void (*delStatus)(void*) = nullptr;
        bool loaded = false;
        bool ok = false;

        bool ensureLoaded() {
            if (loaded) return ok;
            loaded = true;
            dl = dlopen("libbinder_ndk.so", RTLD_NOW | RTLD_LOCAL);
            if (!dl) return false;
            auto sym = [this](const char* name) { return dlsym(dl, name); };
            checkService = reinterpret_cast<decltype(checkService)>(sym("AServiceManager_checkService"));
            defineClass = reinterpret_cast<decltype(defineClass)>(sym("AIBinder_Class_define"));
            associateClass = reinterpret_cast<decltype(associateClass)>(sym("AIBinder_associateClass"));
            getExtension = reinterpret_cast<decltype(getExtension)>(sym("AIBinder_getExtension"));
            isAlive = reinterpret_cast<decltype(isAlive)>(sym("AIBinder_isAlive"));
            decStrong = reinterpret_cast<decltype(decStrong)>(sym("AIBinder_decStrong"));
            prepareTx = reinterpret_cast<decltype(prepareTx)>(sym("AIBinder_prepareTransaction"));
            transact = reinterpret_cast<decltype(transact)>(sym("AIBinder_transact"));
            writeI32 = reinterpret_cast<decltype(writeI32)>(sym("AParcel_writeInt32"));
            writeByte = reinterpret_cast<decltype(writeByte)>(sym("AParcel_writeByte"));
            writeBinder = reinterpret_cast<decltype(writeBinder)>(sym("AParcel_writeStrongBinder"));
            readStatus = reinterpret_cast<decltype(readStatus)>(sym("AParcel_readStatusHeader"));
            delParcel = reinterpret_cast<decltype(delParcel)>(sym("AParcel_delete"));
            statusIsOk = reinterpret_cast<decltype(statusIsOk)>(sym("AStatus_isOk"));
            delStatus = reinterpret_cast<decltype(delStatus)>(sym("AStatus_delete"));
            ok = (checkService && defineClass && associateClass && isAlive && decStrong &&
                  prepareTx && transact && writeI32 && writeByte && writeBinder &&
                  readStatus && delParcel && statusIsOk && delStatus);
            return ok;
        }
    };

    static void* nopCreate(void* a) { return a; }
    static void nopDestroy(void*) {}
    static int32_t nopTransact(void*, uint32_t, const void*, void*) { return -19; }

    void releaseBinders() {
        if (mSehBinder && mApi.decStrong) mApi.decStrong(mSehBinder);
        if (mVibBinder && mApi.decStrong) mApi.decStrong(mVibBinder);
        mSehBinder = nullptr;
        mVibBinder = nullptr;
    }

    bool ensureBinders() {
        if (!mApi.ensureLoaded()) return false;
        if (mVibBinder && mApi.isAlive(mVibBinder)) return true;
        releaseBinders();
        void* b = mApi.checkService("android.hardware.vibrator.IVibrator/default");
        if (!b) return false;
        if (!mVibCls) {
            mVibCls = mApi.defineClass("android.hardware.vibrator.IVibrator",
                                       &nopCreate, &nopDestroy, &nopTransact);
        }
        if (mVibCls) mApi.associateClass(b, mVibCls);
        mVibBinder = b;
        if (mApi.getExtension) {
            void* ext = nullptr;
            if (mApi.getExtension(b, &ext) == 0 && ext) {
                if (!mSehCls) {
                    mSehCls = mApi.defineClass("vendor.samsung.hardware.vibrator.ISehVibrator",
                                               &nopCreate, &nopDestroy, &nopTransact);
                }
                if (mSehCls) mApi.associateClass(ext, mSehCls);
                mSehBinder = ext;
            }
        }
        return true;
    }

    bool setSehAmplitude(int intensity) {
        if (!mSehBinder) return false;
        void* in = nullptr;
        void* out = nullptr;
        bool ok = false;
        if (mApi.prepareTx(mSehBinder, &in) == 0 && in) {
            if (mApi.writeI32(in, intensity) == 0 &&
                mApi.transact(mSehBinder, 8 /*setAmplitude*/, &in, &out, 0) == 0 && out) {
                void* st = nullptr;
                ok = (mApi.readStatus(out, &st) == 0 && st && mApi.statusIsOk(st));
                if (st) mApi.delStatus(st);
            }
            if (out) mApi.delParcel(out);
        }
        return ok;
    }

    void fireTick(int intensity) {
        if (!ensureBinders()) return;
        bool ok = false;
        if (mSehBinder) {
            void* in = nullptr;
            void* out = nullptr;
            if (mApi.prepareTx(mSehBinder, &in) == 0 && in) {
                if (mApi.writeI32(in, 2 /*TICK*/) == 0 &&
                    mApi.writeI32(in, intensity) == 0 &&
                    mApi.writeBinder(in, nullptr) == 0 &&
                    mApi.transact(mSehBinder, 16 /*perform*/, &in, &out, 0) == 0 && out) {
                    void* st = nullptr;
                    ok = (mApi.readStatus(out, &st) == 0 && st && mApi.statusIsOk(st));
                    if (st) mApi.delStatus(st);
                }
                if (out) mApi.delParcel(out);
            }
        }
        if (!ok && mVibBinder) {
            if (mSehBinder) (void)setSehAmplitude(intensity);
            void* in = nullptr;
            void* out = nullptr;
            const int8_t tier = (intensity < 4500) ? 0 : ((intensity < 7500) ? 1 : 2);
            if (mApi.prepareTx(mVibBinder, &in) == 0 && in) {
                if (mApi.writeI32(in, 2 /*TICK*/) == 0 &&
                    mApi.writeByte(in, tier) == 0 &&
                    mApi.writeBinder(in, nullptr) == 0 &&
                    mApi.transact(mVibBinder, 4 /*perform*/, &in, &out, 0) == 0 && out) {
                    void* st = nullptr;
                    ok = (mApi.readStatus(out, &st) == 0 && st && mApi.statusIsOk(st));
                    if (st) mApi.delStatus(st);
                }
                if (out) mApi.delParcel(out);
            }
        }
        if (!ok && mVibBinder) {
            if (mSehBinder) (void)setSehAmplitude(intensity);
            void* in = nullptr;
            void* out = nullptr;
            if (mApi.prepareTx(mVibBinder, &in) == 0 && in) {
                if (mApi.writeI32(in, 8 /*ms*/) == 0 &&
                    mApi.writeBinder(in, nullptr) == 0 &&
                    mApi.transact(mVibBinder, 3 /*on*/, &in, &out, 0) == 0 && out) {
                    void* st = nullptr;
                    (void)(mApi.readStatus(out, &st) == 0 && st);
                    if (st) mApi.delStatus(st);
                }
                if (out) mApi.delParcel(out);
            }
        }
    }

    void workerLoop() {
        std::unique_lock<std::mutex> lock(mMutex);
        while (!mStopping) {
            mCv.wait(lock, [this]() { return mStopping || mHasPending; });
            if (mStopping) break;
            const int intensity = mPendingIntensity;
            mHasPending = false;
            lock.unlock();
            fireTick(intensity);
            lock.lock();
        }
        lock.unlock();
        releaseBinders();
    }

    std::mutex mMutex;
    std::condition_variable mCv;
    std::thread mWorker;
    bool mStopping = false;
    bool mHasPending = false;
    int mPendingIntensity = 5940;
    BinderApi mApi;
    void* mVibCls = nullptr;
    void* mSehCls = nullptr;
    void* mVibBinder = nullptr;
    void* mSehBinder = nullptr;
};

static void emitEvent(int fd, uint16_t type, uint16_t code, int32_t value) {
    if (fd < 0) return;
    struct input_event ev {};
    ev.type = type;
    ev.code = code;
    ev.value = value;
    ssize_t nw = write(fd, &ev, sizeof(ev));
    (void)nw;
}

static void emitKeyPulse(int fd, uint16_t code) {
    if (fd < 0 || code == 0) return;
    emitEvent(fd, EV_KEY, code, 1);
    emitEvent(fd, EV_SYN, SYN_REPORT, 0);
    emitEvent(fd, EV_KEY, code, 0);
    emitEvent(fd, EV_SYN, SYN_REPORT, 0);
}

static int createUinputTouchDevice() {
    int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        ALOGE("open(/dev/uinput) for gw_bezel_touch failed: %s", strerror(errno));
        return -1;
    }

    auto setAbs = [fd](uint16_t code, int32_t minv, int32_t maxv) {
        ioctl(fd, UI_SET_ABSBIT, code);
        struct uinput_abs_setup abs {};
        abs.code = code;
        abs.absinfo.minimum = minv;
        abs.absinfo.maximum = maxv;
        abs.absinfo.resolution = 13;  // ~340 dpi (~13.4 px/mm)
        if (ioctl(fd, UI_ABS_SETUP, &abs) < 0) {
            ALOGW("UI_ABS_SETUP code=%u failed: %s", code, strerror(errno));
        }
    };

    ioctl(fd, UI_SET_EVBIT, EV_KEY);
    ioctl(fd, UI_SET_KEYBIT, BTN_TOUCH);
    ioctl(fd, UI_SET_EVBIT, EV_ABS);
    ioctl(fd, UI_SET_PROPBIT, INPUT_PROP_DIRECT);

    setAbs(ABS_MT_SLOT, 0, 1);
    setAbs(ABS_MT_TRACKING_ID, 0, 65535);
    setAbs(ABS_MT_POSITION_X, 0, kScreenW - 1);
    setAbs(ABS_MT_POSITION_Y, 0, kScreenH - 1);
    setAbs(ABS_MT_TOUCH_MAJOR, 0, 64);
    setAbs(ABS_X, 0, kScreenW - 1);
    setAbs(ABS_Y, 0, kScreenH - 1);

    struct uinput_setup setup {};
    std::snprintf(setup.name, UINPUT_MAX_NAME_SIZE, "gw_bezel_touch");
    setup.id.bustype = BUS_VIRTUAL;
    setup.id.vendor = 0x18d1;
    setup.id.product = 0x4757;
    setup.id.version = 2;

    if (ioctl(fd, UI_DEV_SETUP, &setup) < 0 || ioctl(fd, UI_DEV_CREATE) < 0) {
        ALOGE("UI_DEV_CREATE gw_bezel_touch failed: %s", strerror(errno));
        close(fd);
        return -1;
    }
    ALOGI("Created /dev/uinput virtual touchscreen 'gw_bezel_touch' (%dx%d)", kScreenW, kScreenH);
    return fd;
}

static void destroyUinputDevice(int* fd, const char* name) {
    (void)name;
    if (!fd || *fd < 0) return;
    ioctl(*fd, UI_DEV_DESTROY);
    close(*fd);
    *fd = -1;
    ALOGI("Destroyed /dev/uinput virtual device '%s'", name);
}

static int createUinputRotaryDevice() {
    int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        ALOGE("open(/dev/uinput) for gw_bezel_rotary failed: %s", strerror(errno));
        return -1;
    }

    ioctl(fd, UI_SET_EVBIT, EV_REL);
    ioctl(fd, UI_SET_RELBIT, REL_WHEEL);

    struct uinput_setup setup {};
    std::snprintf(setup.name, UINPUT_MAX_NAME_SIZE, "gw_bezel_rotary");
    setup.id.bustype = BUS_VIRTUAL;
    setup.id.vendor = 0x18d1;
    setup.id.product = 0x4758;
    setup.id.version = 2;

    if (ioctl(fd, UI_DEV_SETUP, &setup) < 0 || ioctl(fd, UI_DEV_CREATE) < 0) {
        ALOGE("UI_DEV_CREATE gw_bezel_rotary failed: %s", strerror(errno));
        close(fd);
        return -1;
    }
    ALOGI("Created /dev/uinput virtual rotary encoder 'gw_bezel_rotary' (v3 Samsung-tuned)");
    return fd;
}

// Virtual key injector ("gw_key_remap", uses Generic.kl: 158=BACK, 172=HOME, 580=APP_SWITCH, 59=F1, 60=F2, 143=WAKEUP)
static int createUinputKeyDevice() {
    int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        ALOGE("open(/dev/uinput) for gw_key_remap failed: %s", strerror(errno));
        return -1;
    }

    ioctl(fd, UI_SET_EVBIT, EV_KEY);
    static constexpr uint16_t kKeys[] = {
        KEY_BACK, KEY_HOME, KEY_MENU, KEY_POWER, KEY_SLEEP, KEY_WAKEUP,
        KEY_F1, KEY_F2, KEY_F3, KEY_F4, KEY_VOLUMEUP, KEY_VOLUMEDOWN,
        KEY_PLAYPAUSE, KEY_NEXTSONG, KEY_PREVIOUSSONG,
        KEY_APPSELECT,
    };
    for (uint16_t k : kKeys) {
        ioctl(fd, UI_SET_KEYBIT, k);
    }

    struct uinput_setup setup {};
    std::snprintf(setup.name, UINPUT_MAX_NAME_SIZE, "gw_key_remap");
    setup.id.bustype = BUS_VIRTUAL;
    setup.id.vendor = 0x18d1;
    setup.id.product = 0x4759;
    setup.id.version = 1;

    if (ioctl(fd, UI_DEV_SETUP, &setup) < 0 || ioctl(fd, UI_DEV_CREATE) < 0) {
        ALOGE("UI_DEV_CREATE gw_key_remap failed: %s", strerror(errno));
        close(fd);
        return -1;
    }
    ALOGI("Created /dev/uinput virtual key injector 'gw_key_remap'");
    return fd;
}

static bool shouldGrabBezel(bool enabled, BezelMode mode, int touchFd, int rotaryFd) {
    // Only require the output virtual device needed for the active mode: in default
    // ROTARY mode gw_bezel_touch is intentionally NOT created so sec_touchscreen stays
    // the sole INPUT_PROP_DIRECT touchscreen (prevents multi-touchscreen interference).
    if (!enabled) return false;
    return (mode == BezelMode::ROTARY) ? (rotaryFd >= 0) : (touchFd >= 0);
}

static int accumulateWheel(int oldDelta, int32_t delta) {
    const int64_t sum = static_cast<int64_t>(oldDelta) + delta;
    return static_cast<int>(std::max<int64_t>(INT_MIN, std::min<int64_t>(INT_MAX, sum)));
}

static int findAndOpenBezelDevice(int* initialAngleOut, bool* grabbedOut, bool allowGrab) {
    char path[64];
    char name[128];
    for (int i = 0; i < 32; ++i) {
        std::snprintf(path, sizeof(path), "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        std::memset(name, 0, sizeof(name));
        if (ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name) >= 0 &&
            std::strcmp(name, kBezelDevName) == 0) {
            bool grabbed = false;
            if (allowGrab) {
                if (ioctl(fd, EVIOCGRAB, 1) == 0) {
                    grabbed = true;
                } else {
                    ALOGW("EVIOCGRAB on %s failed (%s); original input only, no synthetic duplicate", path, strerror(errno));
                }
            } else {
                ALOGI("Bezel enhancement disabled/output unavailable; original input only");
            }
            int initAngle = -1;
            struct input_absinfo ai {};
            if (ioctl(fd, EVIOCGABS(ABS_MISC), &ai) == 0 && ai.value >= 0 && ai.value <= 59) {
                initAngle = ai.value;
            }
            if (initialAngleOut) *initialAngleOut = initAngle;
            if (grabbedOut) *grabbedOut = grabbed;
            ALOGI("Opened bezel input %s ('%s', grabbed=%d, initAngle=%d)",
                  path, name, grabbed ? 1 : 0, initAngle);
            return fd;
        }
        close(fd);
    }
    return -1;
}

static int findAndOpenNamedInputDevice(const char* targetName, bool wantGrab, bool* grabbedOut) {
    if (grabbedOut) *grabbedOut = false;
    char path[64];
    char name[128];
    for (int i = 0; i < 32; ++i) {
        std::snprintf(path, sizeof(path), "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        std::memset(name, 0, sizeof(name));
        struct input_id id {};
        if (ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name) >= 0 &&
            std::strcmp(name, targetName) == 0 &&
            ioctl(fd, EVIOCGID, &id) == 0 &&
            id.bustype != BUS_VIRTUAL) {
            bool grabbed = false;
            if (wantGrab) {
                if (ioctl(fd, EVIOCGRAB, 1) == 0) {
                    grabbed = true;
                } else {
                    ALOGW("EVIOCGRAB on %s ('%s') failed: %s", path, name, strerror(errno));
                }
            }
            if (grabbedOut) *grabbedOut = grabbed;
            ALOGI("Opened physical key device %s ('%s', grabbed=%d)", path, name, grabbed ? 1 : 0);
            return fd;
        }
        close(fd);
    }
    return -1;
}

// ============================================================================
// ZTM730 Touch Tap-Jitter Stabilizer (v3 — Multi-Touch Slot-Safe & Sleep-Proof)
// Fixes:
//   1. BTN_TOUCH never fabricates mSlotActive[0]=true on MT Protocol B devices
//      (prevents multi-touch slot-0/slot-1 corruption and 0x02be cancel mismatch).
//   2. ABS_X/ABS_Y strictly affect slot 0 only (never overwrite non-zero slots).
//   3. Per-slot Protocol B coordinate sync: if a suppressed jitter frame shifted
//      physical kernel state away from uinput state, re-injects exact X/Y on both
//      new touch DOWN (ABS_MT_TRACKING_ID>=0) and latch-break frames.
//   4. SYN_DROPPED, KEY_SLEEP, and screen OFF/ON transitions cleanly lift all
//      active slots (`ABS_MT_TRACKING_ID -1` + `BTN_TOUCH 0` + `SYN_REPORT`) instead
//      of forwarding raw SYN_DROPPED or leaving stuck slots in uinput kernel state.
// ============================================================================
class TouchTapStabilizer {
public:
    static constexpr int kTapJitterDeadzonePx = 8;
    static constexpr int kPalmMajorThreshold = 80;
    static constexpr int kMaxSlots = 10;

    TouchTapStabilizer() { reset(); }

    void reset() {
        mFrameBuf.clear();
        mCurrentSlot = 0;
        mLastEmittedSlot = 0;
        mBtnTouchDown = false;
        mSeenMtTracking = false;
        mAwaitingResync = false;
        for (int i = 0; i < kMaxSlots; ++i) {
            mSlotActive[i] = false;
            mSlotX[i] = 0;
            mSlotY[i] = 0;
            mSlotHasX[i] = false;
            mSlotHasY[i] = false;
            mLastEmittedX[i] = INT_MIN;
            mLastEmittedY[i] = INT_MIN;
        }
        mWasSingleDown = false;
        mTapLatched = false;
        mAnchorX = 0;
        mAnchorY = 0;
        clearFrameFlags();
    }

    // Call whenever an external synthetic swipe (e.g. bezel horizontal page flip)
    // writes directly to touchMirrorFd on slot 0 and lifts cleanly.
    void noteExternalMirrorTouch(int lastX, int lastY) {
        mLastEmittedSlot = 0;
        mLastEmittedX[0] = lastX;
        mLastEmittedY[0] = lastY;
        mBtnTouchDown = false;
    }

    bool tapLatched() const { return mTapLatched; }
    uint64_t suppressedFrames() const { return mSuppressedFrames; }
    int activeSlotCount() const {
        int n = 0;
        for (int i = 0; i < kMaxSlots; ++i) {
            if (mSlotActive[i]) ++n;
        }
        return n;
    }
    bool slotActive(int slot) const {
        return (slot >= 0 && slot < kMaxSlots) ? mSlotActive[slot] : false;
    }
    int primaryX() const { return mSlotHasX[0] ? mSlotX[0] : -1; }
    int primaryY() const { return mSlotHasY[0] ? mSlotY[0] : -1; }

    // Emits a guaranteed clean lift for every active slot + BTN_TOUCH=0 to uinput
    // (used on SYN_DROPPED, screen OFF/ON, or device teardown). Preserves uinput's
    // cached X/Y values because the uinput fd remains open across sleep/resync.
    bool flushAllActiveSlots(std::vector<struct input_event>* outEmit) {
        mFrameBuf.clear();
        clearFrameFlags();
        mTapLatched = false;
        mWasSingleDown = false;

        bool hadActive = mBtnTouchDown;
        for (int i = 0; i < kMaxSlots; ++i) {
            if (mSlotActive[i]) hadActive = true;
        }
        if (!hadActive || !outEmit) {
            for (int i = 0; i < kMaxSlots; ++i) mSlotActive[i] = false;
            mBtnTouchDown = false;
            mCurrentSlot = 0;
            return false;
        }

        auto push = [outEmit](uint16_t type, uint16_t code, int32_t value) {
            struct input_event e {};
            e.type = type;
            e.code = code;
            e.value = value;
            outEmit->push_back(e);
        };

        for (int i = 0; i < kMaxSlots; ++i) {
            if (mSlotActive[i]) {
                push(EV_ABS, ABS_MT_SLOT, i);
                push(EV_ABS, ABS_MT_TRACKING_ID, -1);
                mSlotActive[i] = false;
                mLastEmittedSlot = i;
            }
        }
        if (mLastEmittedSlot != 0) {
            push(EV_ABS, ABS_MT_SLOT, 0);
            mLastEmittedSlot = 0;
        }
        push(EV_KEY, BTN_TOUCH, 0);
        push(EV_SYN, SYN_REPORT, 0);
        mBtnTouchDown = false;
        return true;
    }

    void syncPhysicalSlot(int slot) {
        if (slot >= 0 && slot < kMaxSlots) {
            mCurrentSlot = slot;
        }
    }

    // Feeds one raw evdev event from sec_touchscreen. Returns true and appends events to
    // outEmit whenever a SYN_REPORT (or SYN_DROPPED clean lift) should be written to uinput.
    bool processEvent(const struct input_event& ev, std::vector<struct input_event>* outEmit) {
        if (!outEmit) return false;

        if (ev.type == EV_SYN && ev.code == SYN_DROPPED) {
            mAwaitingResync = true;
            return flushAllActiveSlots(outEmit);
        }

        if (mAwaitingResync) {
            // Discard partial/torn events through the terminating SYN_REPORT.
            if (ev.type == EV_SYN && ev.code == SYN_REPORT) {
                mAwaitingResync = false;
            }
            return false;
        }

        if (mFrameBuf.empty()) {
            mFrameStartSlot = mCurrentSlot;
            mFrameStartsWithSlot = (ev.type == EV_ABS && ev.code == ABS_MT_SLOT);
        }
        mFrameBuf.push_back(ev);

        if (ev.type == EV_ABS) {
            if (ev.code == ABS_MT_SLOT) {
                mCurrentSlot = std::max(0, std::min(kMaxSlots - 1, static_cast<int>(ev.value)));
                if (mCurrentSlot != 0) mFrameSawNonZeroSlot = true;
            } else if (ev.code == ABS_MT_TRACKING_ID) {
                mSeenMtTracking = true;
                mFrameHasTrackingChange = true;
                mSlotActive[mCurrentSlot] = (ev.value >= 0);
                if (ev.value >= 0 && mCurrentSlot == 0) mFrameSlot0Activated = true;
                if (mCurrentSlot != 0) mFrameSawNonZeroSlot = true;
            } else if (ev.code == ABS_MT_POSITION_X) {
                mSlotX[mCurrentSlot] = ev.value;
                mSlotHasX[mCurrentSlot] = true;
                if (mCurrentSlot == 0) mFrameSawX = true;
            } else if (ev.code == ABS_MT_POSITION_Y) {
                mSlotY[mCurrentSlot] = ev.value;
                mSlotHasY[mCurrentSlot] = true;
                if (mCurrentSlot == 0) mFrameSawY = true;
            } else if (ev.code == ABS_X) {
                // Legacy single-touch axis applies to slot 0 only
                if (!mSeenMtTracking || !mSlotHasX[0]) {
                    mSlotX[0] = ev.value;
                    mSlotHasX[0] = true;
                }
            } else if (ev.code == ABS_Y) {
                if (!mSeenMtTracking || !mSlotHasY[0]) {
                    mSlotY[0] = ev.value;
                    mSlotHasY[0] = true;
                }
            } else if (ev.code == ABS_MT_WIDTH_MAJOR || ev.code == ABS_MT_TOUCH_MAJOR) {
                if (ev.value >= kPalmMajorThreshold) mFrameHasPalm = true;
            } else if (ev.code == ABS_MT_TOOL_TYPE) {
                if (ev.value == MT_TOOL_PALM) mFrameHasPalm = true;
            }
        } else if (ev.type == EV_KEY) {
            mFrameHasKeyChange = true;
            if (ev.code != BTN_TOUCH) {
                mFrameHasNonTouchKey = true;
                if (ev.code == KEY_SLEEP && ev.value != 0) {
                    mFrameHasSleepKey = true;
                }
            } else {
                if (ev.value == 0) {
                    // Safety fallback: BTN_TOUCH UP guarantees all slots are released
                    for (int i = 0; i < kMaxSlots; ++i) mSlotActive[i] = false;
                } else if (!mSeenMtTracking) {
                    // Only fabricate slot 0 active for legacy non-MT devices
                    mSlotActive[0] = true;
                }
            }
        }

        if (!(ev.type == EV_SYN && ev.code == SYN_REPORT)) {
            return false;
        }

        const int activeSlots = activeSlotCount();
        const bool isSingleSlot0 = (activeSlots == 1 && mSlotActive[0]);
        bool emitFrame = true;
        bool needSlot0CoordSync = false;

        if (mFrameHasKeyChange || mFrameHasTrackingChange || mFrameHasPalm ||
            mFrameSawNonZeroSlot || activeSlots > 1) {
            if (isSingleSlot0 && !mWasSingleDown && !mFrameHasPalm && !mFrameHasNonTouchKey) {
                mTapLatched = true;
                mAnchorX = mSlotX[0];
                mAnchorY = mSlotY[0];
            } else if (activeSlots == 0 || activeSlots > 1 || mFrameHasPalm || mFrameHasNonTouchKey) {
                mTapLatched = false;
            }
            if (mFrameSlot0Activated) {
                needSlot0CoordSync = true;
            }
            emitFrame = true;
        } else if (mTapLatched && isSingleSlot0) {
            const int dx = std::abs(mSlotX[0] - mAnchorX);
            const int dy = std::abs(mSlotY[0] - mAnchorY);
            if (dx <= kTapJitterDeadzonePx && dy <= kTapJitterDeadzonePx) {
                emitFrame = false;
                ++mSuppressedFrames;
            } else {
                // Movement exceeded 8px deadzone: break latch and inject synced X/Y before SYN_REPORT
                mTapLatched = false;
                emitFrame = true;
                needSlot0CoordSync = true;
            }
        }

        if (emitFrame) {
            if (!mFrameStartsWithSlot && mFrameStartSlot != mLastEmittedSlot && !mFrameBuf.empty()) {
                struct input_event slotEv = mFrameBuf.front();
                slotEv.type = EV_ABS;
                slotEv.code = ABS_MT_SLOT;
                slotEv.value = mFrameStartSlot;
                mFrameBuf.insert(mFrameBuf.begin(), slotEv);
            }
            if (needSlot0CoordSync && !mFrameBuf.empty()) {
                const bool needX = !mFrameSawX && mSlotHasX[0] && (mSlotX[0] != mLastEmittedX[0]);
                const bool needY = !mFrameSawY && mSlotHasY[0] && (mSlotY[0] != mLastEmittedY[0]);
                if (needX || needY) {
                    struct input_event synEv = mFrameBuf.back();
                    mFrameBuf.pop_back();
                    // Determine slot active at end of mFrameBuf before appending slot-0 sync events
                    int frameEndSlot = mLastEmittedSlot;
                    for (const auto& fe : mFrameBuf) {
                        if (fe.type == EV_ABS && fe.code == ABS_MT_SLOT) {
                            frameEndSlot = std::max(0, std::min(kMaxSlots - 1, static_cast<int>(fe.value)));
                        }
                    }
                    if (frameEndSlot != 0) {
                        struct input_event sev = synEv;
                        sev.type = EV_ABS;
                        sev.code = ABS_MT_SLOT;
                        sev.value = 0;
                        mFrameBuf.push_back(sev);
                    }
                    if (needX) {
                        struct input_event xev = synEv;
                        xev.type = EV_ABS;
                        xev.code = ABS_MT_POSITION_X;
                        xev.value = mSlotX[0];
                        mFrameBuf.push_back(xev);
                    }
                    if (needY) {
                        struct input_event yev = synEv;
                        yev.type = EV_ABS;
                        yev.code = ABS_MT_POSITION_Y;
                        yev.value = mSlotY[0];
                        mFrameBuf.push_back(yev);
                    }
                    if (frameEndSlot != 0) {
                        struct input_event restoreEv = synEv;
                        restoreEv.type = EV_ABS;
                        restoreEv.code = ABS_MT_SLOT;
                        restoreEv.value = frameEndSlot;
                        mFrameBuf.push_back(restoreEv);
                    }
                    mFrameBuf.push_back(synEv);
                }
            }

            // Track exact emitted uinput state per slot so future Protocol B deltas stay synchronized
            for (const auto& fe : mFrameBuf) {
                if (fe.type == EV_ABS) {
                    if (fe.code == ABS_MT_SLOT) {
                        mLastEmittedSlot = std::max(0, std::min(kMaxSlots - 1, static_cast<int>(fe.value)));
                    } else if (fe.code == ABS_MT_POSITION_X) {
                        mLastEmittedX[mLastEmittedSlot] = fe.value;
                    } else if (fe.code == ABS_MT_POSITION_Y) {
                        mLastEmittedY[mLastEmittedSlot] = fe.value;
                    }
                } else if (fe.type == EV_KEY && fe.code == BTN_TOUCH) {
                    mBtnTouchDown = (fe.value != 0);
                }
            }
            outEmit->insert(outEmit->end(), mFrameBuf.begin(), mFrameBuf.end());

            // If palm-to-sleep KEY_SLEEP arrived while slots were still down, lift them cleanly
            if (mFrameHasSleepKey && (activeSlots > 0 || mBtnTouchDown)) {
                (void)flushAllActiveSlots(outEmit);
            }
        }

        mWasSingleDown = (activeSlotCount() == 1 && mSlotActive[0]);
        mFrameBuf.clear();
        clearFrameFlags();
        return emitFrame;
    }

private:
    void clearFrameFlags() {
        mFrameHasKeyChange = false;
        mFrameHasNonTouchKey = false;
        mFrameHasSleepKey = false;
        mFrameHasTrackingChange = false;
        mFrameSlot0Activated = false;
        mFrameHasPalm = false;
        mFrameSawNonZeroSlot = false;
        mFrameSawX = false;
        mFrameSawY = false;
        mFrameStartSlot = mCurrentSlot;
        mFrameStartsWithSlot = false;
    }

    std::vector<struct input_event> mFrameBuf;
    int mCurrentSlot = 0;
    int mLastEmittedSlot = 0;
    int mFrameStartSlot = 0;
    bool mFrameStartsWithSlot = false;
    bool mBtnTouchDown = false;
    bool mSeenMtTracking = false;
    bool mAwaitingResync = false;
    bool mSlotActive[kMaxSlots] = {};
    int mSlotX[kMaxSlots] = {};
    int mSlotY[kMaxSlots] = {};
    bool mSlotHasX[kMaxSlots] = {};
    bool mSlotHasY[kMaxSlots] = {};
    int mLastEmittedX[kMaxSlots] = {};
    int mLastEmittedY[kMaxSlots] = {};
    bool mWasSingleDown = false;
    bool mTapLatched = false;
    int mAnchorX = 0;
    int mAnchorY = 0;
    bool mFrameHasKeyChange = false;
    bool mFrameHasNonTouchKey = false;
    bool mFrameHasSleepKey = false;
    bool mFrameHasTrackingChange = false;
    bool mFrameSlot0Activated = false;
    bool mFrameHasPalm = false;
    bool mFrameSawNonZeroSlot = false;
    bool mFrameSawX = false;
    bool mFrameSawY = false;
    uint64_t mSuppressedFrames = 0;
};

// ============================================================================
// Strict Non-Conflicting Left-Edge Back Gesture Detector
// Requires:
//   - Single-finger start within left edge (x0 <= 42, y0 in [72..408])
//   - Strict horizontal dominance: dx > |dy| * 1.8 (immediately disqualified on vertical scroll)
//   - Minimum rightward travel >= 92 px within <= 650 ms
//   - Disqualified on multi-touch, bezel cancel (0x02be), or screen off
// ============================================================================
class EdgeBackDetector {
public:
    static constexpr int kMaxStartX = 42;
    static constexpr int kMinStartY = 72;
    static constexpr int kMaxStartY = 408;
    static constexpr int kMinTravelX = 92;
    static constexpr int kEarlyDisqualifyDy = 20;
    static constexpr int64_t kMaxDurationMs = 650;

    void reset() {
        mTracking = false;
        mDisqualified = false;
        mDownMs = 0;
        mX0 = 0;
        mY0 = 0;
        mCurX = 0;
        mCurY = 0;
    }

    // Returns true on finger lift ONLY if a strict horizontal-dominant left-edge back swipe completed.
    bool onTouchFrame(int activeSlots, int x, int y, bool cancelPulse, int64_t nowMs) {
        if (cancelPulse || activeSlots > 1) {
            if (mTracking) mDisqualified = true;
            if (activeSlots == 0) reset();
            return false;
        }
        if (activeSlots == 1) {
            if (!mTracking) {
                mTracking = true;
                mDownMs = nowMs;
                mX0 = x;
                mY0 = y;
                mCurX = x;
                mCurY = y;
                mDisqualified = (x < 0 || x > kMaxStartX || y < kMinStartY || y > kMaxStartY);
            } else if (!mDisqualified) {
                if (x >= 0) mCurX = x;
                if (y >= 0) mCurY = y;
                const int dx = mCurX - mX0;
                const int ady = std::abs(mCurY - mY0);
                // Immediately disqualify vertical scrolls or leftward drifts so Back NEVER fights vertical scroll
                if (dx < -12 || (ady >= kEarlyDisqualifyDy && (dx <= 0 || dx * 10 <= ady * 18))) {
                    mDisqualified = true;
                }
            }
            return false;
        }
        // activeSlots == 0 (finger lifted)
        if (!mTracking) return false;
        const int dx = mCurX - mX0;
        const int ady = std::abs(mCurY - mY0);
        const int64_t dur = nowMs - mDownMs;
        const bool fire = !mDisqualified &&
                          dur >= 15 && dur <= kMaxDurationMs &&
                          dx >= kMinTravelX &&
                          (dx * 10 > ady * 18);
        reset();
        return fire;
    }

private:
    bool mTracking = false;
    bool mDisqualified = false;
    int64_t mDownMs = 0;
    int mX0 = 0;
    int mY0 = 0;
    int mCurX = 0;
    int mCurY = 0;
};

static inline bool testBit(const uint8_t* bits, size_t bit) {
    return (bits[bit / 8u] & (1u << (bit % 8u))) != 0u;
}

static int createUinputTouchMirror(int srcFd) {
    if (srcFd < 0) return -1;
    int ufd = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (ufd < 0) {
        ALOGW("open(/dev/uinput) for sec_touchscreen mirror failed: %s", strerror(errno));
        return -1;
    }

    uint8_t evBits[(EV_MAX + 7) / 8] = {};
    if (ioctl(srcFd, EVIOCGBIT(0, sizeof(evBits)), evBits) < 0) {
        close(ufd);
        return -1;
    }

    // Mirror supported EV_KEY bits (BTN_TOUCH, KEY_WAKEUP, 0x02be bezel cancel, palm keys, etc.)
    if (testBit(evBits, EV_KEY)) {
        ioctl(ufd, UI_SET_EVBIT, EV_KEY);
        uint8_t keyBits[(KEY_MAX + 7) / 8] = {};
        if (ioctl(srcFd, EVIOCGBIT(EV_KEY, sizeof(keyBits)), keyBits) >= 0) {
            for (int k = 0; k <= KEY_MAX; ++k) {
                if (testBit(keyBits, static_cast<size_t>(k))) {
                    ioctl(ufd, UI_SET_KEYBIT, k);
                }
            }
        }
    }

    // Mirror supported EV_ABS axes with exact ZTM730 input_absinfo ranges/resolutions
    if (testBit(evBits, EV_ABS)) {
        ioctl(ufd, UI_SET_EVBIT, EV_ABS);
        uint8_t absBits[(ABS_MAX + 7) / 8] = {};
        if (ioctl(srcFd, EVIOCGBIT(EV_ABS, sizeof(absBits)), absBits) >= 0) {
            for (int a = 0; a <= ABS_MAX; ++a) {
                if (!testBit(absBits, static_cast<size_t>(a))) continue;
                ioctl(ufd, UI_SET_ABSBIT, a);
                struct input_absinfo ai {};
                if (ioctl(srcFd, EVIOCGABS(a), &ai) == 0) {
                    struct uinput_abs_setup absSetup {};
                    absSetup.code = static_cast<uint16_t>(a);
                    absSetup.absinfo = ai;
                    if (ioctl(ufd, UI_ABS_SETUP, &absSetup) < 0) {
                        ALOGW("TouchMirror UI_ABS_SETUP axis=%d failed: %s", a, strerror(errno));
                    }
                }
            }
        }
    }

    // Mirror input properties (INPUT_PROP_DIRECT)
    uint8_t propBits[(INPUT_PROP_MAX + 7) / 8] = {};
    if (ioctl(srcFd, EVIOCGPROP(sizeof(propBits)), propBits) >= 0) {
        for (int p = 0; p <= INPUT_PROP_MAX; ++p) {
            if (testBit(propBits, static_cast<size_t>(p))) {
                ioctl(ufd, UI_SET_PROPBIT, p);
            }
        }
    } else {
        ioctl(ufd, UI_SET_PROPBIT, INPUT_PROP_DIRECT);
    }

    struct input_id realId {};
    (void)ioctl(srcFd, EVIOCGID, &realId);

    struct uinput_setup setup {};
    // Preserve exact "sec_touchscreen" name so /system/usr/idc/sec_touchscreen.idc applies automatically.
    std::snprintf(setup.name, UINPUT_MAX_NAME_SIZE, "sec_touchscreen");
    setup.id.bustype = BUS_VIRTUAL;  // Distinguishes our virtual mirror from physical I2C ZTM730
    setup.id.vendor = realId.vendor;
    setup.id.product = realId.product;
    setup.id.version = realId.version;
    (void)ioctl(ufd, UI_SET_PHYS, "gw_sec_touch_mirror");

    if (ioctl(ufd, UI_DEV_SETUP, &setup) < 0 || ioctl(ufd, UI_DEV_CREATE) < 0) {
        ALOGW("UI_DEV_CREATE sec_touchscreen mirror failed: %s", strerror(errno));
        close(ufd);
        return -1;
    }
    ALOGI("Created uinput touch tap-jitter mirror 'sec_touchscreen' (BUS_VIRTUAL, deadzone=%dpx)",
          TouchTapStabilizer::kTapJitterDeadzonePx);
    return ufd;
}

static int findAndOpenTouchscreenDevice(int* mirrorFdOut, bool* grabbedOut) {
    if (mirrorFdOut) *mirrorFdOut = -1;
    if (grabbedOut) *grabbedOut = false;
    char path[64];
    char name[128];
    for (int i = 0; i < 32; ++i) {
        std::snprintf(path, sizeof(path), "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        std::memset(name, 0, sizeof(name));
        struct input_id id {};
        if (ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name) >= 0 &&
            std::strcmp(name, "sec_touchscreen") == 0 &&
            ioctl(fd, EVIOCGID, &id) == 0 &&
            id.bustype != BUS_VIRTUAL) {
            int mirrorFd = -1;
            bool grabbed = false;
            if (mirrorFdOut) {
                mirrorFd = createUinputTouchMirror(fd);
                if (mirrorFd >= 0) {
                    if (ioctl(fd, EVIOCGRAB, 1) == 0) {
                        grabbed = true;
                        *mirrorFdOut = mirrorFd;
                    } else {
                        ALOGW("EVIOCGRAB on %s failed (%s); falling back to read-only observer",
                              path, strerror(errno));
                        destroyUinputDevice(&mirrorFd, "sec_touchscreen_mirror");
                    }
                }
            }
            if (grabbedOut) *grabbedOut = grabbed;
            ALOGI("Opened physical touchscreen %s ('%s', bustype=%u, tapMirror=%d)",
                  path, name, static_cast<unsigned>(id.bustype), grabbed ? 1 : 0);
            return fd;
        }
        close(fd);
    }
    return -1;
}

class BezelController {
public:
    BezelController(int touchFd, int rotaryFd, BezelHapticClient* haptic = nullptr)
        : mTouchFd(touchFd), mRotaryFd(rotaryFd), mHaptic(haptic) {}

    ~BezelController() {
        releaseTouchIfDown();
        abortHorizSwipeIfActive();
    }

    BezelConfig& config() { return mCfg; }
    const BezelConfig& config() const { return mCfg; }

    void setTouchFd(int fd) {
        if (fd < 0 && mTouchFd >= 0) {
            releaseTouchIfDown();
            if (mHorizSwipeFd == mTouchFd) abortHorizSwipeIfActive();
        }
        mTouchFd = fd;
    }

    void setMirrorTouchFd(int fd, TouchTapStabilizer* stabilizer = nullptr) {
        if (fd < 0 && mHorizSwipeFd >= 0 && mHorizSwipeFd == mMirrorTouchFd) {
            abortHorizSwipeIfActive();
        }
        mMirrorTouchFd = fd;
        mTapStabilizer = stabilizer;
    }

    void setFocusWindow(const std::string& focusTag) {
        const auto next = classifyFocusWindow(focusTag);
        if (next != mFocusKind) {
            resetInputState();
            mLastHorizFlipMs = 0;
        }
        mFocusTag = focusTag;
        mFocusKind = next;
    }

    const std::string& focusTag() const { return mFocusTag; }
    FocusWindowKind focusKind() const { return mFocusKind; }

    void onDisplayStateChanged(bool displayOff, int64_t /*nowMs*/) {
        mDisplayOff = displayOff;
        if (displayOff) {
            mPhysFingerDown = false;
            mPhysLeftSwipe = false;
            mPhysInwardSwipe = false;
            resetInputState();
        }
    }

    void resetInputState() {
        mPendingRotaryCounts = 0;
        mPendingTouchDy = 0;
        releaseTouchIfDown();
        abortHorizSwipeIfActive();
        mBezelSessionActive = false;
        mBezelSessionLastMs = 0;
        mLastAngle = -1;
        mLastAngleMs = 0;
        mLastDetentMs = 0;
        mLastRawDir = 0;
        mStreak = 0;
        mLastPacerEmitMs = 0;
        mSuppressedTapDir = 0;
        mSuppressedTapMs = 0;
    }

    void onPhysicalTouchFrame(bool down, int x, int y, bool cancelPulse, int64_t nowMs) {
        mTouchObserved = true;
        if (cancelPulse) {
            /* Zinitix 0x02be cancel pulse confirms firmware transitioned touch -> bezel */
            mCancelPulseMs = nowMs;
        }
        if (down) {
            if (!mPhysFingerDown) {
                // Real finger touched screen: end any active full-ring bezel session & abort synthetic swipe
                if (!cancelPulse) {
                    mBezelSessionActive = false;
                    abortHorizSwipeIfActive();
                    releaseTouchIfDown();
                }
                mPhysFingerDown = true;
                mPhysDownMs = nowMs;
                mPhysX0 = x;
                mPhysY0 = y;
                mPhysCurX = x;
                mPhysCurY = y;
                mPhysMaxDispPx = 0;
                mPhysLeftSwipe = (x >= 0 && x <= 96);
                mPhysInwardSwipe = false;
                const int dx0 = x - (kScreenW / 2);
                const int dy0 = y - (kScreenH / 2);
                mPhysR0 = static_cast<int>(std::sqrt(static_cast<double>(dx0 * dx0 + dy0 * dy0)));
            } else {
                if (x >= 0) mPhysCurX = x;
                if (y >= 0) mPhysCurY = y;
                const int dx = mPhysCurX - mPhysX0;
                const int dy = mPhysCurY - mPhysY0;
                const int disp = static_cast<int>(std::sqrt(static_cast<double>(dx * dx + dy * dy)));
                if (disp > mPhysMaxDispPx) mPhysMaxDispPx = disp;
                if (dx >= 24 && std::abs(dx) * 10 >= std::abs(dy) * 13) {
                    mPhysLeftSwipe = true;
                }
                const int rdx = mPhysCurX - (kScreenW / 2);
                const int rdy = mPhysCurY - (kScreenH / 2);
                const int rCur = static_cast<int>(std::sqrt(static_cast<double>(rdx * rdx + rdy * rdy)));
                if (mPhysR0 >= 165 && (mPhysR0 - rCur) >= 28) {
                    mPhysInwardSwipe = true;
                }
            }
        } else if (mPhysFingerDown) {
            mPhysFingerDown = false;
            mPhysUpMs = nowMs;
            mPhysLastDurMs = nowMs - mPhysDownMs;
            mPhysLastWasTap = (mPhysMaxDispPx <= 22 && mPhysLastDurMs <= 220);
            if (mPhysLeftSwipe) mLeftSwipeBlockUntilMs = nowMs + 180;
            if (mPhysInwardSwipe) mInwardBlockUntilMs = nowMs + 160;
        }
    }

    void setGrabbed(bool g) {
        if (mGrabbed != g) resetInputState();
        mGrabbed = g;
    }
    void setLastAngle(int a) { mLastAngle = a; }

    bool grabbed() const { return mGrabbed; }
    bool bezelSessionActive() const { return mBezelSessionActive; }

    bool needsFastTick() const {
        return mPendingRotaryCounts != 0 || mPendingTouchDy != 0 || mTouchDown || mHorizSwipeActive;
    }

    int64_t pendingRotaryCounts() const { return mPendingRotaryCounts; }
    int pendingTouchDy() const { return mPendingTouchDy; }
    int64_t totalRotaryCountsEmitted() const { return mTotalRotaryEmitted; }
    uint64_t horizSwipesEmitted() const { return mHorizSwipesEmitted; }
    int lastHorizStartX() const { return mLastHorizStartX; }
    int lastHorizEndX() const { return mLastHorizEndX; }
    int lastHorizY() const { return mLastHorizY; }

    void onRawDetent(int wheelDelta, int angle, int64_t nowMs) {
        const int prevAngle = mLastAngle;
        const int64_t prevAngleMs = mLastAngleMs;
        if (angle >= 0 && angle <= 59) {
            mLastAngle = angle;
            mLastAngleMs = nowMs;
        }
        if (wheelDelta == 0) return;

        mTotalEvents++;
        if (!mCfg.enabled || !mGrabbed || mDisplayOff) return;

        // Behavior A: expire latched right-arc->full-360 session if idle > 450ms
        if (mBezelSessionActive && (nowMs - mBezelSessionLastMs) > kBezelSessionTimeoutMs) {
            mBezelSessionActive = false;
        }

        const bool inArc = isAngleInArc(mLastAngle, mCfg.rightOnly, mCfg.arcMin, mCfg.arcMax);
        const bool allowedByArc = !mCfg.rightOnly || inArc ||
                                  (mCfg.rightActivateFullRing && mBezelSessionActive);
        if (!allowedByArc) {
            mFilteredEvents++;
            return;
        }

        const int rawDir = (wheelDelta > 0) ? 1 : -1;
        if (mTouchObserved) {
            // 1. Left-edge swipe-back guard & inward-swipe guard
            if ((mPhysFingerDown && (mPhysLeftSwipe || mPhysInwardSwipe)) ||
                nowMs < mLeftSwipeBlockUntilMs || nowMs < mInwardBlockUntilMs) {
                mFilteredEvents++;
                return;
            }
            // 2. Tap first-detent deadzone (suppress accidental single detent during/after icon tap
            //    unless firmware emitted 0x02be cancel pulse or a 2nd same-direction detent arrives <=140ms)
            const bool recentCancel = (mCancelPulseMs > 0 && (nowMs - mCancelPulseMs) <= 250);
            const bool inTapWindow =
                !recentCancel &&
                ((mPhysFingerDown && mPhysMaxDispPx <= 22 && (nowMs - mPhysDownMs) <= 220) ||
                 (!mPhysFingerDown && mPhysLastWasTap && (nowMs - mPhysUpMs) <= 160));
            if (inTapWindow) {
                if (mSuppressedTapDir == rawDir && (nowMs - mSuppressedTapMs) <= 140) {
                    mSuppressedTapDir = 0; // confirmed intentional rotation
                } else {
                    mSuppressedTapDir = rawDir;
                    mSuppressedTapMs = nowMs;
                    mFilteredEvents++;
                    return;
                }
            }
        }

        // Latch Behavior A session once an intentional detent starts in the right arc
        if (mCfg.rightOnly && mCfg.rightActivateFullRing) {
            mBezelSessionActive = true;
            mBezelSessionLastMs = nowMs;
        }
        mPassedEvents++;

        const int64_t dtMs = (mLastDetentMs > 0) ? (nowMs - mLastDetentMs) : -1;
        const bool sameRawDir = (rawDir == mLastRawDir) && (dtMs >= 0) && (dtMs <= kStreakMaxGapMs);
        if (sameRawDir) {
            mStreak = std::min(12, mStreak + 1);
        } else {
            mStreak = 1;
        }
        mLastRawDir = rawDir;
        mLastDetentMs = nowMs;

        // Samsung One UI Watch CS40L26 tactile detent feedback (speed-aware, rate-limited >=34ms)
        if (mCfg.haptic && mHaptic &&
            (mLastHapticMs == 0 || (nowMs - mLastHapticMs) >= kBezelHapticMinGapMs)) {
            mLastHapticMs = nowMs;
            mHaptic->triggerDetent(computeBezelHapticIntensity(mCfg.hapticStrength, dtMs));
        }

        int dir = rawDir;
        if (mCfg.invert) dir = -dir;

        // Behavior B (Control Panel horizontal page switching) & Behavior C (WatchFace horizontal tiles)
        const bool grid = mFocusKind == FocusWindowKind::APP_GRID;
        const bool useHorizRouting =
            (grid && selectHorizSwipeFd() >= 0) ||
            (mFocusKind == FocusWindowKind::CONTROL_PANEL && mCfg.ctrlPanelHoriz) ||
            (mFocusKind == FocusWindowKind::WATCHFACE_TILES && mCfg.watchfaceHoriz);
        if (useHorizRouting) {
            mPendingRotaryCounts = 0;
            mPendingTouchDy = 0;
            releaseTouchIfDown();
            if (!mHorizSwipeActive && !mPhysFingerDown &&
                (mLastHorizFlipMs == 0 || (nowMs - mLastHorizFlipMs) >= kHorizFlipCooldownMs)) {
                startHorizontalSwipe(dir, nowMs);
            }
            return;
        }

        const int64_t angleDtMs = (prevAngleMs > 0) ? (nowMs - prevAngleMs) : -1;
        const int detents = computeEffectiveDetents(wheelDelta, prevAngle, mLastAngle,
                                                    angleDtMs, sameRawDir);
        const int velScaleX100 = computeVelocityScaleX100(mCfg.accel, dtMs, mStreak, detents);

        if (mCfg.mode == BezelMode::ROTARY || (grid && mRotaryFd >= 0)) {
            releaseTouchIfDown();
            mPendingTouchDy = 0;

            const int baseCounts = computeRotaryCounts(mCfg.sensitivity);
            const int64_t addCounts =
                (static_cast<int64_t>(baseCounts) * detents * velScaleX100) / 100LL;
            const int64_t signedAdd = dir * addCounts;

            // Cancel leftover opposite-direction tail immediately on direction reversal
            if ((mPendingRotaryCounts > 0 && signedAdd < 0) ||
                (mPendingRotaryCounts < 0 && signedAdd > 0)) {
                mPendingRotaryCounts = 0;
            }
            mPendingRotaryCounts = std::max<int64_t>(-800, std::min<int64_t>(800,
                                                                              mPendingRotaryCounts + signedAdd));
            // Emit first uniform slice immediately for zero perceived latency
            emitRotarySlice(nowMs, true);
        } else {
            mPendingRotaryCounts = 0;
            // dir > 0 (CW = sliding down right edge) -> scroll list DOWN -> drag finger UP (dy < 0)
            const int basePx = computeTouchStepPx(mCfg.sensitivity);
            const int addPx = (basePx * detents * velScaleX100) / 100;
            const int dy = -dir * addPx;
            if ((mPendingTouchDy > 0 && dy < 0) || (mPendingTouchDy < 0 && dy > 0)) {
                mPendingTouchDy = 0;
            }
            mPendingTouchDy = std::max(-600, std::min(600, mPendingTouchDy + dy));
            emitTouchSlice(nowMs, true);
        }
    }

    void tick(int64_t nowMs) {
        if (mBezelSessionActive && (nowMs - mBezelSessionLastMs) > kBezelSessionTimeoutMs) {
            mBezelSessionActive = false;
        }
        if (mHorizSwipeActive && (nowMs - mLastPacerEmitMs) >= kPacerIntervalMs) {
            stepHorizontalSwipe(nowMs);
        }
        if (mPendingRotaryCounts != 0 && (nowMs - mLastPacerEmitMs) >= kPacerIntervalMs) {
            emitRotarySlice(nowMs, false);
        }
        if (mPendingTouchDy != 0 && (nowMs - mLastPacerEmitMs) >= kPacerIntervalMs) {
            emitTouchSlice(nowMs, false);
        } else if (mTouchDown && mPendingTouchDy == 0 &&
                   (nowMs - mLastTouchEventMs) >= kTouchIdleReleaseMs) {
            releaseTouchIfDown();
        }
    }

    bool isTouchDown() const { return mTouchDown; }
    bool isHorizSwipeActive() const { return mHorizSwipeActive; }
    int64_t maxRotarySliceEmitted() const { return mMaxRotarySliceEmitted; }

    std::string handleControlCommand(const std::string& rawCmd, const char* persistPath,
                                     const char* persistTmpPath) {
        std::string cmd = rawCmd;
        while (!cmd.empty() && (cmd.back() == '\n' || cmd.back() == '\r' || cmd.back() == ' ')) {
            cmd.pop_back();
        }
        if (cmd.rfind("FOCUS ", 0) == 0 || cmd.rfind("FOCUS\t", 0) == 0) {
            std::string tag = cmd.substr(6);
            while (!tag.empty() && (tag.front() == ' ' || tag.front() == '\t')) tag.erase(tag.begin());
            setFocusWindow(tag);
            char fbuf[96];
            std::snprintf(fbuf, sizeof(fbuf), "OK focus=%s\n", focusKindStr(mFocusKind));
            return std::string(fbuf);
        }
        if (cmd.rfind("SET ", 0) == 0 || cmd.rfind("SET\t", 0) == 0 || cmd == "RESET") {
            BezelConfig next = mCfg;
            if (cmd == "RESET") next = BezelConfig{};
            else if (!parseControlSet(cmd.substr(4), mCfg, &next)) return "ERR invalid-config\n";
            // Publish only after persistence succeeds. A failed write/rename
            // must not quietly change runtime preferences or claim success.
            if ((persistPath != nullptr) != (persistTmpPath != nullptr) ||
                (persistPath && !saveConfigFile(persistPath, persistTmpPath, next))) {
                ALOGW("Bezel config persistence failed; previous preferences retained");
                return "ERR persist-failed\n";
            }
            mCfg = next;
            resetInputState();
            ALOGI("Updated bezel config: %s", serializeConfig(mCfg).c_str());
        } else if (cmd != "GET") {
            return "ERR invalid-command\n";
        }
        char buf[640];
        std::snprintf(buf, sizeof(buf),
                      "OK %s angle=%d total=%llu passed=%llu filtered=%llu grabbed=%d focus=%s\n",
                      serializeConfig(mCfg).c_str(),
                      mLastAngle,
                      static_cast<unsigned long long>(mTotalEvents),
                      static_cast<unsigned long long>(mPassedEvents),
                      static_cast<unsigned long long>(mFilteredEvents),
                      mGrabbed ? 1 : 0,
                      focusKindStr(mFocusKind));
        return std::string(buf);
    }

private:
    static constexpr int64_t kMaxRotarySliceCounts = 64;

    void emitRotarySlice(int64_t nowMs, bool forceNow) {
        if (mPendingRotaryCounts == 0) return;
        if (!forceNow && (nowMs - mLastPacerEmitMs) < kPacerIntervalMs) return;

        const int64_t rem = mPendingRotaryCounts;
        const int64_t mag = std::llabs(rem);
        // Uniform constant-size pacing slices (<= 64 counts / 8ms tick = ~17px/frame) prevent
        // large burst spikes from triggering OPPO CrownAnim -12000px erratic fling jumps.
        const int64_t step = std::min<int64_t>(mag, kMaxRotarySliceCounts);
        const int32_t signedStep = static_cast<int32_t>((rem > 0) ? step : -step);

        emitEvent(mRotaryFd, EV_REL, REL_WHEEL, signedStep);
        emitEvent(mRotaryFd, EV_SYN, SYN_REPORT, 0);

        mPendingRotaryCounts -= signedStep;
        mTotalRotaryEmitted += signedStep;
        if (step > mMaxRotarySliceEmitted) mMaxRotarySliceEmitted = step;
        mLastPacerEmitMs = nowMs;
    }

    int selectHorizSwipeFd() const {
        if (mMirrorTouchFd >= 0 && (!mTapStabilizer || mTapStabilizer->activeSlotCount() == 0)) {
            return mMirrorTouchFd;
        }
        return mTouchFd;
    }

    void updateSecondFinger(int firstX, bool down) {
        if (!mPinch) return;
        emitEvent(mHorizSwipeFd, EV_ABS, ABS_MT_SLOT, 1);
        if (down) {
            emitEvent(mHorizSwipeFd, EV_ABS, ABS_MT_TRACKING_ID, mTrackingId == 32767 ? 1 : mTrackingId + 1);
            emitEvent(mHorizSwipeFd, EV_ABS, ABS_MT_POSITION_Y, kHorizSwipeY);
            emitEvent(mHorizSwipeFd, EV_ABS, ABS_MT_TOUCH_MAJOR, 18);
        }
        emitEvent(mHorizSwipeFd, EV_ABS, ABS_MT_POSITION_X, 480 - firstX);
        emitEvent(mHorizSwipeFd, EV_ABS, ABS_MT_SLOT, 0);
    }

    void startHorizontalSwipe(int dir, int64_t nowMs) {
        // dir > 0 (CW -> next page/tile): drag finger right-to-left (360 -> 120 @ y=240)
        // dir < 0 (CCW -> prev page/tile): drag finger left-to-right (120 -> 360 @ y=240)
        mHorizStartX = (dir > 0) ? kHorizRightX : kHorizLeftX;
        mHorizEndX = (dir > 0) ? kHorizLeftX : kHorizRightX;
        mPinch = mFocusKind == FocusWindowKind::APP_GRID;
        if (mPinch) {
            // Keep centroid fixed at (240,240). CW expands, CCW contracts.
            mHorizStartX = dir > 0 ? 176 : 128;
            mHorizEndX = dir > 0 ? 128 : 176;
        }
        mHorizStepIdx = 0;
        mHorizSwipeFd = selectHorizSwipeFd();
        mHorizSwipeActive = true;
        mLastHorizFlipMs = nowMs;
        mLastPacerEmitMs = nowMs;
        mLastHorizStartX = mHorizStartX;
        mLastHorizEndX = mHorizEndX;
        mLastHorizY = kHorizSwipeY;
        mHorizSwipesEmitted++;

        mTrackingId = (mTrackingId + 1) & 0x7fff;
        if (mTrackingId == 0) mTrackingId = 1;

        if (mHorizSwipeFd >= 0) {
            emitEvent(mHorizSwipeFd, EV_ABS, ABS_MT_SLOT, 0);
            emitEvent(mHorizSwipeFd, EV_ABS, ABS_MT_TRACKING_ID, mTrackingId);
            emitEvent(mHorizSwipeFd, EV_ABS, ABS_MT_POSITION_X, mHorizStartX);
            emitEvent(mHorizSwipeFd, EV_ABS, ABS_MT_POSITION_Y, kHorizSwipeY);
            emitEvent(mHorizSwipeFd, EV_ABS, ABS_MT_TOUCH_MAJOR, 18);
            emitEvent(mHorizSwipeFd, EV_ABS, ABS_X, mHorizStartX);
            emitEvent(mHorizSwipeFd, EV_ABS, ABS_Y, kHorizSwipeY);
            updateSecondFinger(mHorizStartX, true);
            emitEvent(mHorizSwipeFd, EV_KEY, BTN_TOUCH, 1);
            emitEvent(mHorizSwipeFd, EV_SYN, SYN_REPORT, 0);
        }
    }

    void stepHorizontalSwipe(int64_t nowMs) {
        if (!mHorizSwipeActive) return;
        mHorizStepIdx++;
        if (mHorizStepIdx <= kHorizSwipeSteps) {
            const int curX = mHorizStartX + ((mHorizEndX - mHorizStartX) * mHorizStepIdx) / kHorizSwipeSteps;
            if (mHorizSwipeFd >= 0) {
                emitEvent(mHorizSwipeFd, EV_ABS, ABS_MT_SLOT, 0);
                emitEvent(mHorizSwipeFd, EV_ABS, ABS_MT_POSITION_X, curX);
                emitEvent(mHorizSwipeFd, EV_ABS, ABS_MT_POSITION_Y, kHorizSwipeY);
                updateSecondFinger(curX, false);
                emitEvent(mHorizSwipeFd, EV_ABS, ABS_X, curX);
                emitEvent(mHorizSwipeFd, EV_ABS, ABS_Y, kHorizSwipeY);
                emitEvent(mHorizSwipeFd, EV_SYN, SYN_REPORT, 0);
            }
            mLastPacerEmitMs = nowMs;
        } else {
            finishHorizSwipe(mHorizEndX);
            mLastPacerEmitMs = nowMs;
        }
    }

    void finishHorizSwipe(int finalX) {
        if (!mHorizSwipeActive) return;
        if (mHorizSwipeFd >= 0) {
            emitEvent(mHorizSwipeFd, EV_ABS, ABS_MT_SLOT, 0);
            emitEvent(mHorizSwipeFd, EV_ABS, ABS_MT_TRACKING_ID, -1);
            if (mPinch) {
                emitEvent(mHorizSwipeFd, EV_ABS, ABS_MT_SLOT, 1);
                emitEvent(mHorizSwipeFd, EV_ABS, ABS_MT_TRACKING_ID, -1);
                emitEvent(mHorizSwipeFd, EV_ABS, ABS_MT_SLOT, 0);
            }
            emitEvent(mHorizSwipeFd, EV_KEY, BTN_TOUCH, 0);
            emitEvent(mHorizSwipeFd, EV_SYN, SYN_REPORT, 0);
            if (mHorizSwipeFd == mMirrorTouchFd && mTapStabilizer) {
                mTapStabilizer->noteExternalMirrorTouch(finalX, kHorizSwipeY);
            }
        }
        mHorizSwipeActive = false;
        mHorizSwipeFd = -1;
    }

    void abortHorizSwipeIfActive() {
        if (!mHorizSwipeActive) return;
        const int curX = mHorizStartX + ((mHorizEndX - mHorizStartX) *
                                         std::min(mHorizStepIdx, kHorizSwipeSteps)) / kHorizSwipeSteps;
        finishHorizSwipe(curX);
    }

    void touchDownAt(int y) {
        if (mTouchFd < 0) return;
        mTouchY = std::max(kTouchMinY, std::min(kTouchMaxY, y));
        mTrackingId = (mTrackingId + 1) & 0x7fff;
        if (mTrackingId == 0) mTrackingId = 1;

        emitEvent(mTouchFd, EV_ABS, ABS_MT_SLOT, 0);
        emitEvent(mTouchFd, EV_ABS, ABS_MT_TRACKING_ID, mTrackingId);
        emitEvent(mTouchFd, EV_ABS, ABS_MT_POSITION_X, kTouchCenterX);
        emitEvent(mTouchFd, EV_ABS, ABS_MT_POSITION_Y, mTouchY);
        emitEvent(mTouchFd, EV_ABS, ABS_MT_TOUCH_MAJOR, 16);
        emitEvent(mTouchFd, EV_ABS, ABS_X, kTouchCenterX);
        emitEvent(mTouchFd, EV_ABS, ABS_Y, mTouchY);
        emitEvent(mTouchFd, EV_KEY, BTN_TOUCH, 1);
        emitEvent(mTouchFd, EV_SYN, SYN_REPORT, 0);
        mTouchDown = true;
    }

    void touchMoveTo(int y) {
        if (mTouchFd < 0 || !mTouchDown) return;
        mTouchY = std::max(kTouchMinY, std::min(kTouchMaxY, y));
        emitEvent(mTouchFd, EV_ABS, ABS_MT_SLOT, 0);
        emitEvent(mTouchFd, EV_ABS, ABS_MT_POSITION_X, kTouchCenterX);
        emitEvent(mTouchFd, EV_ABS, ABS_MT_POSITION_Y, mTouchY);
        emitEvent(mTouchFd, EV_ABS, ABS_X, kTouchCenterX);
        emitEvent(mTouchFd, EV_ABS, ABS_Y, mTouchY);
        emitEvent(mTouchFd, EV_SYN, SYN_REPORT, 0);
    }

    void releaseTouchIfDown() {
        if (!mTouchDown || mTouchFd < 0) {
            mTouchDown = false;
            return;
        }
        emitEvent(mTouchFd, EV_ABS, ABS_MT_SLOT, 0);
        emitEvent(mTouchFd, EV_ABS, ABS_MT_TRACKING_ID, -1);
        emitEvent(mTouchFd, EV_KEY, BTN_TOUCH, 0);
        emitEvent(mTouchFd, EV_SYN, SYN_REPORT, 0);
        mTouchDown = false;
    }

    void emitTouchSlice(int64_t nowMs, bool forceNow) {
        if (mPendingTouchDy == 0) return;
        if (!forceNow && (nowMs - mLastPacerEmitMs) < kPacerIntervalMs) return;

        const int rem = mPendingTouchDy;
        const int mag = std::abs(rem);
        int step = (mag <= 12) ? mag : std::max(10, (mag + 2) / 3);
        if (step > mag) step = mag;
        const int signedStep = (rem > 0) ? step : -step;

        if (!mTouchDown) {
            const int startY = (signedStep < 0) ? kTouchStartDownY : kTouchStartUpY;
            touchDownAt(startY);
            // Cross Android's 4dp (~9px) touchSlop cleanly on first move frame
            const int slopStep = signedStep + ((signedStep < 0) ? -kTouchSlopPx : kTouchSlopPx);
            touchMoveTo(mTouchY + slopStep);
        } else if ((signedStep < 0 && (mTouchY + signedStep) < kTouchMinY) ||
                   (signedStep > 0 && (mTouchY + signedStep) > kTouchMaxY)) {
            // Replant smoothly on the next 8ms frame instead of blocking usleep
            releaseTouchIfDown();
            mLastPacerEmitMs = nowMs;
            mLastTouchEventMs = nowMs;
            return;
        } else {
            touchMoveTo(mTouchY + signedStep);
        }

        mPendingTouchDy -= signedStep;
        mLastPacerEmitMs = nowMs;
        mLastTouchEventMs = nowMs;
    }

    int mTouchFd = -1;
    int mMirrorTouchFd = -1;
    TouchTapStabilizer* mTapStabilizer = nullptr;
    int mRotaryFd = -1;
    BezelHapticClient* mHaptic = nullptr;
    BezelConfig mCfg;
    bool mGrabbed = false;
    bool mDisplayOff = false;
    bool mTouchDown = false;
    int mTouchY = kTouchStartDownY;
    int mTrackingId = 1;
    int64_t mLastTouchEventMs = 0;

    // Behavior A: right-arc activate -> full 360 deg spin session
    bool mBezelSessionActive = false;
    int64_t mBezelSessionLastMs = 0;

    // Behavior B & C: focus window & smooth horizontal swipe state
    std::string mFocusTag;
    FocusWindowKind mFocusKind = FocusWindowKind::NORMAL;
    bool mHorizSwipeActive = false;
    bool mPinch = false;
    int mHorizSwipeFd = -1;
    int mHorizStartX = kHorizRightX;
    int mHorizEndX = kHorizLeftX;
    int mHorizStepIdx = 0;
    int64_t mLastHorizFlipMs = 0;
    uint64_t mHorizSwipesEmitted = 0;
    int mLastHorizStartX = 0;
    int mLastHorizEndX = 0;
    int mLastHorizY = 0;

    int mLastAngle = -1;
    int64_t mLastAngleMs = 0;
    int mLastRawDir = 0;
    int64_t mLastDetentMs = 0;
    int64_t mLastHapticMs = 0;
    int mStreak = 0;

    int64_t mPendingRotaryCounts = 0;
    int64_t mTotalRotaryEmitted = 0;
    int64_t mMaxRotarySliceEmitted = 0;
    int mPendingTouchDy = 0;
    int64_t mLastPacerEmitMs = 0;

    uint64_t mTotalEvents = 0;
    uint64_t mPassedEvents = 0;
    uint64_t mFilteredEvents = 0;

    // Physical sec_touchscreen arbiter state
    bool mTouchObserved = false;
    bool mPhysFingerDown = false;
    int64_t mPhysDownMs = 0;
    int64_t mPhysUpMs = 0;
    int64_t mPhysLastDurMs = 0;
    bool mPhysLastWasTap = false;
    int mPhysX0 = 0;
    int mPhysY0 = 0;
    int mPhysCurX = 0;
    int mPhysCurY = 0;
    int mPhysR0 = 0;
    int mPhysMaxDispPx = 0;
    bool mPhysLeftSwipe = false;
    bool mPhysInwardSwipe = false;
    int64_t mLeftSwipeBlockUntilMs = 0;
    int64_t mInwardBlockUntilMs = 0;
    int64_t mCancelPulseMs = 0;
    int mSuppressedTapDir = 0;
    int64_t mSuppressedTapMs = 0;
};

// ============================================================================
// Physical Key Remapper
// Monitors SM-L705F gpio_keys (580 Function/Back + auto-detected Action/Quick),
// s2mpw05-power-keys (116 Top/Crown), and ssp_hotkey with ZERO idle CPU wakeups.
// ============================================================================
enum class WatchKeyId : int {
    TOP = 0,     // 2 o'clock PMIC Power/Crown button (116 KEY_POWER)
    FUNC = 1,    // 4 o'clock GPIO Function/Back button (580 KEY_APPSELECT)
    ACTION = 2,  // Middle orange Quick/Action button (auto-detected non-580/non-116 GPIO key)
    COUNT = 3,
};

struct KeyBinding {
    std::string shortAct = "DEFAULT";
    std::string doubleAct = "DEFAULT";
    std::string longAct = "DEFAULT";

    bool hasCustom() const {
        return shortAct != "DEFAULT" || doubleAct != "DEFAULT" || longAct != "DEFAULT";
    }
};

struct KeyRemapConfig {
    int version = kKeysConfigVersion;
    bool enabled = true;
    int longPressMs = 1600;       // 800..5000 ms (default 1.6s)
    int actionKeyCode = 0;        // 0 = auto-detect any non-116/non-580 EV_KEY on gpio_keys/ssp_hotkey
    KeyBinding keys[static_cast<int>(WatchKeyId::COUNT)];

    KeyRemapConfig() {
        // Top button stays 100% untouched stock Crown/Home/Power unless user customizes it
        keys[static_cast<int>(WatchKeyId::TOP)] = {"DEFAULT", "DEFAULT", "DEFAULT"};
        // Function (lower) button: instant native global Back on short press, unassigned long press
        keys[static_cast<int>(WatchKeyId::FUNC)] = {"BACK", "DEFAULT", "NONE"};
        // Action (orange middle) button: Flashlight on short press, unassigned long press
        keys[static_cast<int>(WatchKeyId::ACTION)] = {"FLASHLIGHT", "DEFAULT", "NONE"};
    }

    void clamp() {
        longPressMs = std::max(800, std::min(5000, longPressMs));
        if (actionKeyCode < 0 || actionKeyCode > KEY_MAX) actionKeyCode = 0;
    }
};

static bool isValidComponentName(const std::string& comp) {
    if (comp.size() < 3 || comp.size() > 160) return false;
    const size_t slash = comp.find('/');
    if (slash == std::string::npos || slash == 0 || slash + 1 >= comp.size()) return false;
    if (comp.find('/', slash + 1) != std::string::npos) return false;
    if (comp.find("..") != std::string::npos) return false;
    for (char c : comp) {
        const unsigned char uc = static_cast<unsigned char>(c);
        if (!(std::isalnum(uc) || c == '.' || c == '_' || c == '/' || c == '$' || c == '-')) {
            return false;
        }
    }
    return true;
}

static bool normalizeKeyAction(const std::string& raw, std::string* out) {
    if (!out || raw.empty() || raw.size() > 168) return false;
    if (raw == "SIREN") {
        *out = "NONE";
        return true;
    }
    if (raw == "DEFAULT" || raw == "BACK" || raw == "HOME" ||
        raw == "RECENTS" || raw == "FLASHLIGHT" || raw == "MINIMAL_MODE" ||
        raw == "ENG_MENU" || raw == "POWER_MENU" || raw == "NONE") {
        *out = raw;
        return true;
    }
    std::string comp = raw;
    if (comp.rfind("APP:", 0) == 0) {
        comp = comp.substr(4);
    }
    if (comp == "com.gwadvanced.keyremap/.SirenActivity" ||
        comp == "com.gwadvanced.keyremap/com.gwadvanced.keyremap.SirenActivity") {
        *out = "NONE";
        return true;
    }
    if (isValidComponentName(comp)) {
        *out = comp;
        return true;
    }
    return false;
}

static std::string serializeKeyConfig(const KeyRemapConfig& cfg) {
    std::ostringstream oss;
    oss << "key_ver=" << kKeysConfigVersion
        << " enabled=" << (cfg.enabled ? 1 : 0)
        << " long_ms=" << cfg.longPressMs
        << " action_code=" << cfg.actionKeyCode
        << " top_short=" << cfg.keys[0].shortAct
        << " top_double=" << cfg.keys[0].doubleAct
        << " top_long=" << cfg.keys[0].longAct
        << " func_short=" << cfg.keys[1].shortAct
        << " func_double=" << cfg.keys[1].doubleAct
        << " func_long=" << cfg.keys[1].longAct
        << " action_short=" << cfg.keys[2].shortAct
        << " action_double=" << cfg.keys[2].doubleAct
        << " action_long=" << cfg.keys[2].longAct;
    return oss.str();
}

static bool parseKeyConfigLine(const std::string& line, const KeyRemapConfig& base,
                               bool strict, KeyRemapConfig* out) {
    if (!out) return false;
    KeyRemapConfig next = base;
    std::istringstream iss(line);
    std::set<std::string> seen;
    std::string tok;
    bool any = false;
    while (iss >> tok) {
        const size_t eq = tok.find('=');
        if (eq == std::string::npos || eq == 0 || eq + 1 >= tok.size()) {
            if (strict) return false;
            continue;
        }
        const std::string k = tok.substr(0, eq);
        const std::string v = tok.substr(eq + 1);
        if (strict && !seen.insert(k).second) return false;

        auto parseInt = [](const std::string& s, int minV, int maxV, int* dst) -> bool {
            if (s.empty() || s.size() > 6) return false;
            int n = 0;
            for (char c : s) {
                if (c < '0' || c > '9') return false;
                n = n * 10 + (c - '0');
            }
            if (n < minV || n > maxV) return false;
            *dst = n;
            return true;
        };

        auto setAct = [&](std::string* field) -> bool {
            std::string norm;
            if (!normalizeKeyAction(v, &norm)) return false;
            *field = norm;
            return true;
        };

        bool ok = false;
        if (k == "key_ver") {
            int ver = 0;
            ok = parseInt(v, 1, 10, &ver);
            if (ok) next.version = ver;
        } else if (k == "enabled") {
            int en = 0;
            ok = parseInt(v, 0, 1, &en);
            if (ok) next.enabled = (en == 1);
        } else if (k == "long_ms") {
            ok = parseInt(v, 800, 5000, &next.longPressMs);
        } else if (k == "action_code") {
            ok = parseInt(v, 0, KEY_MAX, &next.actionKeyCode);
        } else if (k == "top_short") {
            ok = setAct(&next.keys[0].shortAct);
        } else if (k == "top_double") {
            ok = setAct(&next.keys[0].doubleAct);
        } else if (k == "top_long") {
            ok = setAct(&next.keys[0].longAct);
        } else if (k == "func_short") {
            ok = setAct(&next.keys[1].shortAct);
        } else if (k == "func_double") {
            ok = setAct(&next.keys[1].doubleAct);
        } else if (k == "func_long") {
            ok = setAct(&next.keys[1].longAct);
        } else if (k == "action_short") {
            ok = setAct(&next.keys[2].shortAct);
        } else if (k == "action_double") {
            ok = setAct(&next.keys[2].doubleAct);
        } else if (k == "action_long") {
            ok = setAct(&next.keys[2].longAct);
        }

        if (!ok) {
            if (strict) return false;
            continue;
        }
        any = true;
    }
    if (!any) return false;
    next.version = kKeysConfigVersion;
    next.clamp();
    *out = next;
    return true;
}

static bool saveKeyConfigFile(const char* path, const char* tmpPath, const KeyRemapConfig& cfg) {
    return saveTextFileAtomic(path, tmpPath, serializeKeyConfig(cfg) + "\n");
}

static bool loadKeyConfigFile(const char* path, KeyRemapConfig* cfg) {
    if (!path || !cfg) return false;
    std::ifstream ifs(path);
    if (!ifs) return false;
    std::string content((std::istreambuf_iterator<char>(ifs)),
                        std::istreambuf_iterator<char>());
    KeyRemapConfig loaded;
    if (!parseKeyConfigLine(content, KeyRemapConfig{}, /*strict=*/false, &loaded)) {
        return false;
    }
    *cfg = loaded;
    return true;
}

// Non-blocking zombie-free Activity launcher using double-fork + execv (ZERO shell invocation!)
static void launchActivityAsync(const std::string& component) {
    if (!isValidComponentName(component)) {
        ALOGW("Refusing invalid component launch: %s", component.c_str());
        return;
    }
    pid_t p1 = fork();
    if (p1 < 0) return;
    if (p1 == 0) {
        pid_t p2 = fork();
        if (p2 == 0) {
            // Detach stdio to /dev/null
            int devnull = open("/dev/null", O_RDWR);
            if (devnull >= 0) {
                dup2(devnull, STDIN_FILENO);
                dup2(devnull, STDOUT_FILENO);
                dup2(devnull, STDERR_FILENO);
                if (devnull > 2) close(devnull);
            }
            std::vector<char*> argv;
            auto arg = [](const char* s) { return const_cast<char*>(s); };
            argv.push_back(arg("/system/bin/cmd"));
            argv.push_back(arg("activity"));
            argv.push_back(arg("start-activity"));
            argv.push_back(arg("--user"));
            argv.push_back(arg("0"));
            argv.push_back(arg("-n"));
            argv.push_back(const_cast<char*>(component.c_str()));
            argv.push_back(arg("-f"));
            argv.push_back(arg("0x10000000"));
            argv.push_back(nullptr);
            execv("/system/bin/cmd", argv.data());
            _exit(127);
        }
        _exit(0);
    }
    int status = 0;
    (void)waitpid(p1, &status, 0);
}

class KeyRemapController {
public:
    KeyRemapController(int keyUinputFd, BezelHapticClient* haptic = nullptr, bool dryRun = false)
        : mKeyUinputFd(keyUinputFd), mHaptic(haptic), mDryRun(dryRun) {}

    KeyRemapConfig& config() { return mCfg; }
    const KeyRemapConfig& config() const { return mCfg; }

    void setKeyUinputFd(int fd) { mKeyUinputFd = fd; }
    void setDisplayOff(bool off) { mDisplayOff = off; }

    bool needsGrabTop() const {
        return mCfg.enabled && mKeyUinputFd >= 0 &&
               mCfg.keys[static_cast<int>(WatchKeyId::TOP)].hasCustom();
    }

    bool needsGrabGpio() const {
        return mCfg.enabled && mKeyUinputFd >= 0 &&
               (mCfg.keys[static_cast<int>(WatchKeyId::FUNC)].hasCustom() ||
                mCfg.keys[static_cast<int>(WatchKeyId::ACTION)].hasCustom());
    }

    // Classifies an incoming Linux EV_KEY code from physical key devices into TOP / FUNC / ACTION
    bool classifyPhysicalKey(const char* devName, uint16_t code, WatchKeyId* outId) const {
        if (!outId || code == 0) return false;
        if (mCfg.actionKeyCode > 0 && code == static_cast<uint16_t>(mCfg.actionKeyCode)) {
            *outId = WatchKeyId::ACTION;
            return true;
        }
        if (code == kKeyCodeTopPower) {
            *outId = WatchKeyId::TOP;
            return true;
        }
        if (code == kKeyCodeFuncBack) {
            *outId = WatchKeyId::FUNC;
            return true;
        }
        // Any other physical key on gpio_keys or ssp_hotkey is treated as the Action/Quick button
        if (devName && (std::strcmp(devName, "gpio_keys") == 0 || std::strcmp(devName, "ssp_hotkey") == 0)) {
            *outId = WatchKeyId::ACTION;
            return true;
        }
        return false;
    }

    void resetRuntimeState() {
        for (int i = 0; i < static_cast<int>(WatchKeyId::COUNT); ++i) {
            mRt[i] = KeyRuntime{};
        }
        if (mSynthHoldKey != 0) {
            emitEvent(mKeyUinputFd, EV_KEY, mSynthHoldKey, 0);
            emitEvent(mKeyUinputFd, EV_SYN, SYN_REPORT, 0);
            mSynthHoldKey = 0;
            mSynthHoldReleaseMs = 0;
        }
    }

    void recordObservedKey(const char* devName, uint16_t code, int32_t value) {
        if (value == 2 || code == 0) return;
        mLastObservedCode = code;
        mLastObservedDev = devName ? devName : "unknown";
        WatchKeyId id = WatchKeyId::FUNC;
        if (classifyPhysicalKey(devName, code, &id) &&
            id == WatchKeyId::ACTION && code != kKeyCodeTopPower && code != kKeyCodeFuncBack) {
            mDetectedActionCode = code;
        }
    }

    void onRawKeyEvent(const char* devName, uint16_t code, int32_t value, int64_t nowMs) {
        if (value == 2) return; // Ignore kernel auto-repeat
        const bool isDown = (value != 0);
        mLastObservedCode = code;
        mLastObservedDev = devName ? devName : "unknown";

        WatchKeyId id = WatchKeyId::FUNC;
        if (!classifyPhysicalKey(devName, code, &id)) {
            // Unrecognized key on a grabbed device -> pass through untouched
            emitEvent(mKeyUinputFd, EV_KEY, code, isDown ? 1 : 0);
            emitEvent(mKeyUinputFd, EV_SYN, SYN_REPORT, 0);
            return;
        }
        if (id == WatchKeyId::ACTION && code != kKeyCodeTopPower && code != kKeyCodeFuncBack) {
            mDetectedActionCode = code;
        }

        const int idx = static_cast<int>(id);
        const KeyBinding& bind = mCfg.keys[idx];
        KeyRuntime& rt = mRt[idx];

        if (!mCfg.enabled || !bind.hasCustom()) {
            // Full passthrough using canonical OPPO keycode on gw_key_remap
            const uint16_t outCode = passthroughCodeFor(id, code);
            if (isDown && mDisplayOff) emitKeyPulse(mKeyUinputFd, KEY_WAKEUP);
            emitEvent(mKeyUinputFd, EV_KEY, outCode, isDown ? 1 : 0);
            emitEvent(mKeyUinputFd, EV_SYN, SYN_REPORT, 0);
            return;
        }

        if (isDown) {
            if (rt.pressed) return;
            rt.pressed = true;
            rt.longFired = false;
            rt.downMs = nowMs;
            rt.lastRawCode = code;
            if (rt.pendingSingle && (nowMs - rt.firstUpMs) <= kDoubleTapWindowMs) {
                // Confirmed double press!
                rt.pendingSingle = false;
                rt.longFired = true; // consume subsequent UP
                dispatchAction(id, code, bind.doubleAct, /*isLong=*/false, nowMs);
            } else {
                rt.pendingSingle = false;
            }
        } else {
            if (!rt.pressed) return;
            rt.pressed = false;
            if (rt.longFired) {
                rt.longFired = false;
                return;
            }
            if (bind.doubleAct != "DEFAULT") {
                rt.pendingSingle = true;
                rt.firstUpMs = nowMs;
            } else {
                dispatchAction(id, code, bind.shortAct, /*isLong=*/false, nowMs);
            }
        }
    }

    void tick(int64_t nowMs) {
        if (mSynthHoldKey != 0 && nowMs >= mSynthHoldReleaseMs) {
            emitEvent(mKeyUinputFd, EV_KEY, mSynthHoldKey, 0);
            emitEvent(mKeyUinputFd, EV_SYN, SYN_REPORT, 0);
            mSynthHoldKey = 0;
            mSynthHoldReleaseMs = 0;
        }
        for (int i = 0; i < static_cast<int>(WatchKeyId::COUNT); ++i) {
            const WatchKeyId id = static_cast<WatchKeyId>(i);
            const KeyBinding& bind = mCfg.keys[i];
            KeyRuntime& rt = mRt[i];
            if (rt.pressed && !rt.longFired && (nowMs - rt.downMs) >= mCfg.longPressMs) {
                rt.longFired = true;
                dispatchAction(id, rt.lastRawCode, bind.longAct, /*isLong=*/true, nowMs);
            }
            if (rt.pendingSingle && !rt.pressed && (nowMs - rt.firstUpMs) >= kDoubleTapWindowMs) {
                rt.pendingSingle = false;
                dispatchAction(id, rt.lastRawCode, bind.shortAct, /*isLong=*/false, nowMs);
            }
        }
    }

    // Returns -1 when completely idle (ZERO CPU wakeups), or exact ms to next deadline.
    int nextTimeoutMs(int64_t nowMs) const {
        int best = -1;
        auto consider = [&best](int64_t rem) {
            const int r = static_cast<int>(std::max<int64_t>(1, std::min<int64_t>(60000, rem)));
            if (best < 0 || r < best) best = r;
        };
        if (mSynthHoldKey != 0) {
            consider(mSynthHoldReleaseMs - nowMs);
        }
        for (int i = 0; i < static_cast<int>(WatchKeyId::COUNT); ++i) {
            const KeyRuntime& rt = mRt[i];
            if (rt.pressed && !rt.longFired) {
                consider((rt.downMs + mCfg.longPressMs) - nowMs);
            }
            if (rt.pendingSingle && !rt.pressed) {
                consider((rt.firstUpMs + kDoubleTapWindowMs) - nowMs);
            }
        }
        return best;
    }

    void injectGlobalBack() {
        emitKeyPulse(mKeyUinputFd, KEY_BACK);
        mLastFiredAction = "BACK";
        mActionsFired++;
    }

    std::string handleControlCommand(const std::string& rawCmd, const char* persistPath,
                                     const char* persistTmpPath) {
        std::string cmd = rawCmd;
        while (!cmd.empty() && (cmd.back() == '\n' || cmd.back() == '\r' || cmd.back() == ' ')) {
            cmd.pop_back();
        }
        if (cmd == "BACK") {
            injectGlobalBack();
            return "OK back\n";
        }
        if (cmd.rfind("KEYSET ", 0) == 0 || cmd.rfind("KEYSET\t", 0) == 0 || cmd == "KEYRESET") {
            KeyRemapConfig next = mCfg;
            if (cmd == "KEYRESET") {
                next = KeyRemapConfig{};
            } else if (!parseKeyConfigLine(cmd.substr(7), mCfg, /*strict=*/true, &next)) {
                return "ERR invalid-key-config\n";
            }
            if ((persistPath != nullptr) != (persistTmpPath != nullptr) ||
                (persistPath && !saveKeyConfigFile(persistPath, persistTmpPath, next))) {
                ALOGW("Key config persistence failed; previous bindings retained");
                return "ERR persist-failed\n";
            }
            mCfg = next;
            resetRuntimeState();
            ALOGI("Updated key remap config: %s", serializeKeyConfig(mCfg).c_str());
        } else if (cmd != "KEYGET") {
            return "ERR invalid-command\n";
        }
        std::ostringstream oss;
        oss << "OK " << serializeKeyConfig(mCfg)
            << " detected_action=" << mDetectedActionCode
            << " last_code=" << mLastObservedCode
            << " last_dev=" << mLastObservedDev
            << " fired=" << mActionsFired << "\n";
        return oss.str();
    }

    const std::string& lastFiredAction() const { return mLastFiredAction; }
    uint64_t actionsFired() const { return mActionsFired; }
    uint16_t detectedActionCode() const { return mDetectedActionCode; }

private:
    struct KeyRuntime {
        bool pressed = false;
        bool longFired = false;
        int64_t downMs = 0;
        bool pendingSingle = false;
        int64_t firstUpMs = 0;
        uint16_t lastRawCode = 0;
    };

    static uint16_t passthroughCodeFor(WatchKeyId id, uint16_t rawCode) {
        if (id == WatchKeyId::TOP) return KEY_F1;
        if (id == WatchKeyId::FUNC) return KEY_F2;
        return rawCode;
    }

    void triggerHaptic(int intensity) {
        if (mHaptic) mHaptic->triggerDetent(intensity);
    }

    void startSynthHold(uint16_t keyCode, int64_t holdMs, int64_t nowMs) {
        if (mSynthHoldKey != 0) {
            emitEvent(mKeyUinputFd, EV_KEY, mSynthHoldKey, 0);
            emitEvent(mKeyUinputFd, EV_SYN, SYN_REPORT, 0);
        }
        mSynthHoldKey = keyCode;
        mSynthHoldReleaseMs = nowMs + holdMs;
        emitEvent(mKeyUinputFd, EV_KEY, keyCode, 1);
        emitEvent(mKeyUinputFd, EV_SYN, SYN_REPORT, 0);
    }

    void dispatchAction(WatchKeyId id, uint16_t rawCode, const std::string& action,
                        bool isLong, int64_t nowMs) {
        mLastFiredAction = action;
        mActionsFired++;
        if (action == "NONE") return;

        const bool wasDisplayOff = mDisplayOff;
        if (wasDisplayOff) {
            emitKeyPulse(mKeyUinputFd, KEY_WAKEUP);
        }
        if (isLong) {
            triggerHaptic(7800);
        }

        if (action == "DEFAULT") {
            const uint16_t code = passthroughCodeFor(id, rawCode);
            if (isLong) {
                startSynthHold(code, 1650, nowMs);
            } else {
                emitKeyPulse(mKeyUinputFd, code);
            }
            return;
        }
        if (action == "BACK") {
            // If display was OFF, wake the screen cleanly without dismissing the resumed app.
            if (!wasDisplayOff) {
                emitKeyPulse(mKeyUinputFd, KEY_BACK);
            }
            return;
        }
        if (action == "HOME") {
            emitKeyPulse(mKeyUinputFd, KEY_HOME);
            return;
        }
        if (action == "POWER_MENU") {
            startSynthHold(KEY_F2, 1650, nowMs);
            return;
        }

        if (mDryRun) return;

        if (action == "RECENTS") {
            launchActivityAsync("com.heytap.wearable.launcher/com.android.quickstep.RecentsActivity");
        } else if (action == "FLASHLIGHT") {
            launchActivityAsync("com.gwadvanced.keyremap/.FlashlightActivity");
        } else if (action == "MINIMAL_MODE") {
            launchActivityAsync("com.gwadvanced.minimalmode/.MinimalClockActivity");
        } else if (action == "ENG_MENU") {
            launchActivityAsync("com.gwadvanced.engmenu/.MainActivity");
        } else if (isValidComponentName(action)) {
            launchActivityAsync(action);
        }
    }

    int mKeyUinputFd = -1;
    BezelHapticClient* mHaptic = nullptr;
    bool mDryRun = false;
    bool mDisplayOff = false;
    KeyRemapConfig mCfg;
    KeyRuntime mRt[static_cast<int>(WatchKeyId::COUNT)];
    uint16_t mSynthHoldKey = 0;
    int64_t mSynthHoldReleaseMs = 0;
    uint16_t mDetectedActionCode = 0;
    uint16_t mLastObservedCode = 0;
    std::string mLastObservedDev = "none";
    std::string mLastFiredAction;
    uint64_t mActionsFired = 0;
};

static int openControlUdpSocket(uint16_t port) {
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        ALOGE("socket(AF_INET, SOCK_DGRAM) failed: %s", strerror(errno));
        return -1;
    }
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    struct sockaddr_in addr {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);
    if (bind(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
        ALOGE("bind(127.0.0.1:%u) failed: %s", static_cast<unsigned>(port), strerror(errno));
        close(fd);
        return -1;
    }
    return fd;
}

static void syncLazyTouchDevice(BezelMode mode, int* touchFd, BezelController* ctrl) {
    if (!touchFd || !ctrl) return;
    if (mode == BezelMode::TOUCH) {
        if (*touchFd < 0) {
            *touchFd = createUinputTouchDevice();
            ctrl->setTouchFd(*touchFd);
        }
    } else if (*touchFd >= 0) {
        ctrl->setTouchFd(-1);
        destroyUinputDevice(touchFd, "gw_bezel_touch");
    }
}

static int runSelfTest() {
    auto mkEv = [](uint16_t type, uint16_t code, int32_t val) {
        struct input_event e {};
        e.type = type;
        e.code = code;
        e.value = val;
        return e;
    };

    // 1. Verify right-side semicircle arc filtering (0..30 = 12..6 o'clock, 31..59 = left half)
    for (int a = 0; a <= 30; ++a) {
        if (!isAngleInArc(a, true, 0, 30)) {
            std::fprintf(stderr, "[FAIL] angle %d should be inside right semicircle [0..30]\n", a);
            return 1;
        }
    }
    for (int a = 31; a <= 59; ++a) {
        if (isAngleInArc(a, true, 0, 30)) {
            std::fprintf(stderr, "[FAIL] angle %d should be filtered out of right semicircle [0..30]\n", a);
            return 1;
        }
    }
    if (!isAngleInArc(58, true, 55, 25) || !isAngleInArc(0, true, 55, 25) ||
        !isAngleInArc(20, true, 55, 25) || isAngleInArc(40, true, 55, 25) ||
        !isAngleInArc(45, false, 0, 30)) {
        std::fprintf(stderr, "[FAIL] wrap-around/full-ring arc check failed\n");
        return 1;
    }

    // 2. Verify 512x OPPO rotary count scale, uniform 1:1 detent cap, gentle 1.00x..1.35x velocity & CS40L26 haptic curve
    if (computeRotaryCounts(1) != 104 || computeRotaryCounts(55) != 353 ||
        computeRotaryCounts(85) != 491 || computeRotaryCounts(100) != 560) {
        std::fprintf(stderr, "[FAIL] OPPO 0.125dp rotary scaling mismatch\n");
        return 1;
    }
    if (wrapAngleDelta60(58, 2) != 4 || wrapAngleDelta60(2, 58) != -4 ||
        computeEffectiveDetents(1, 10, 16, 35, true) != 1 ||
        computeEffectiveDetents(-1, 20, 14, 35, true) != 1 ||
        computeEffectiveDetents(2, 10, 16, 35, true) != 2 ||
        computeEffectiveDetents(5, 10, 16, 35, true) != 2) {
        std::fprintf(stderr, "[FAIL] uniform 1:1 detent cap failed\n");
        return 1;
    }
    if (computeVelocityScaleX100(true, 200, 1, 1) != 100 ||
        computeVelocityScaleX100(true, 35, 4, 1) < 130 ||
        computeVelocityScaleX100(true, 35, 4, 1) > 135 ||
        computeVelocityScaleX100(false, 35, 4, 1) != 100) {
        std::fprintf(stderr, "[FAIL] gentle velocity curve failed\n");
        return 1;
    }
    const int slowH = computeBezelHapticIntensity(55, 140);
    const int fastH = computeBezelHapticIntensity(55, 40);
    if (slowH != 5940 || fastH >= slowH || fastH < 3000) {
        std::fprintf(stderr, "[FAIL] Samsung bezel haptic intensity curve failed (slow=%d fast=%d)\n", slowH, fastH);
        return 1;
    }
    if (!shouldGrabBezel(true, BezelMode::ROTARY, -1, 5) ||
        shouldGrabBezel(true, BezelMode::TOUCH, -1, 5) ||
        !shouldGrabBezel(true, BezelMode::TOUCH, 4, -1)) {
        std::fprintf(stderr, "[FAIL] mode-aware lazy shouldGrabBezel check failed\n");
        return 1;
    }

    // 3. Verify Behavior A: Right-Arc Activate -> Full 360-deg Continuous Spin + 450ms Timeout + Touch/ScreenOff Reset
    {
        BezelController ctrl(-1, -1);
        ctrl.setGrabbed(true);
        // 3a. Cold start on left arc (9 o'clock = 45) MUST be filtered!
        ctrl.onRawDetent(1, 45, 500);
        if (ctrl.bezelSessionActive() || ctrl.pendingRotaryCounts() != 0) {
            std::fprintf(stderr, "[FAIL] Behavior A: cold left-arc start must be ignored\n");
            return 1;
        }
        // 3b. Start in right arc (3 o'clock = 15) -> latches session -> crossing 6 o'clock to 45 MUST pass!
        ctrl.onRawDetent(1, 15, 1000);
        if (!ctrl.bezelSessionActive() || ctrl.pendingRotaryCounts() <= 0) {
            std::fprintf(stderr, "[FAIL] Behavior A: right-arc start did not latch session\n");
            return 1;
        }
        for (int t = 1008; t <= 1120; t += 8) ctrl.tick(t);
        if (ctrl.pendingRotaryCounts() != 0 || ctrl.totalRotaryCountsEmitted() != 353 ||
            ctrl.maxRotarySliceEmitted() > 64) {
            std::fprintf(stderr, "[FAIL] uniform 120Hz rotary drip mismatch: rem=%lld emitted=%lld maxSlice=%lld\n",
                         static_cast<long long>(ctrl.pendingRotaryCounts()),
                         static_cast<long long>(ctrl.totalRotaryCountsEmitted()),
                         static_cast<long long>(ctrl.maxRotarySliceEmitted()));
            return 1;
        }
        // Spin continues onto left semicircle (angle 45) within 450ms -> MUST PASS!
        const int64_t beforeLeft = ctrl.totalRotaryCountsEmitted();
        ctrl.onRawDetent(1, 45, 1250);
        for (int t = 1258; t <= 1400; t += 8) ctrl.tick(t);
        if (ctrl.totalRotaryCountsEmitted() <= beforeLeft) {
            std::fprintf(stderr, "[FAIL] Behavior A: left-arc continuation while session active was blocked\n");
            return 1;
        }
        // 3c. Idle > 450ms -> session expires -> left arc (45) filtered again!
        const int64_t afterCont = ctrl.totalRotaryCountsEmitted();
        ctrl.onRawDetent(1, 45, 1800);
        if (ctrl.bezelSessionActive() || ctrl.pendingRotaryCounts() != 0 ||
            ctrl.totalRotaryCountsEmitted() != afterCont) {
            std::fprintf(stderr, "[FAIL] Behavior A: session did not expire after >450ms idle\n");
            return 1;
        }
        // 3d. Physical screen touch starts -> ends active bezel session!
        ctrl.onRawDetent(1, 15, 2000);
        if (!ctrl.bezelSessionActive()) return 1;
        ctrl.onPhysicalTouchFrame(true, 240, 240, false, 2050);
        if (ctrl.bezelSessionActive()) {
            std::fprintf(stderr, "[FAIL] Behavior A: physical touch did not end bezel session\n");
            return 1;
        }
        ctrl.onPhysicalTouchFrame(false, 240, 240, false, 2080);
        // 3e. Screen OFF -> ends active bezel session & blocks detents!
        ctrl.onRawDetent(1, 15, 2400);
        ctrl.onDisplayStateChanged(true, 2410);
        if (ctrl.bezelSessionActive() || ctrl.pendingRotaryCounts() != 0) {
            std::fprintf(stderr, "[FAIL] Behavior A: screen OFF did not reset bezel session\n");
            return 1;
        }
        ctrl.onDisplayStateChanged(false, 2500);
        // 3f. Direction reversal cancels residual opposite momentum immediately
        ctrl.onRawDetent(1, 16, 3000);
        ctrl.onRawDetent(-1, 14, 3004);
        if (ctrl.pendingRotaryCounts() >= 0) {
            std::fprintf(stderr, "[FAIL] direction reversal did not cancel positive tail\n");
            return 1;
        }
    }

    // 4. Verify Behavior B (Control Panel Horizontal Flip) & Behavior C (WatchFace Horizontal Tile Flip)
    {
        int pfd[2] = {-1, -1};
        if (pipe(pfd) != 0) return 1;
        fcntl(pfd[0], F_SETFL, O_NONBLOCK);
        fcntl(pfd[1], F_SETFL, O_NONBLOCK);

        TouchTapStabilizer mockStab;
        BezelController ctrl(-1, -1);
        ctrl.setGrabbed(true);
        ctrl.setMirrorTouchFd(pfd[1], &mockStab);

        // 4a. Focus = GlobalWindowView (Control Panel) -> CW bezel emits x: 360 -> 120 @ y=240!
        std::string fReply = ctrl.handleControlCommand("FOCUS com.heytap.wearable.launcher/GlobalWindowView", nullptr, nullptr);
        if (fReply != "OK focus=ctrl_panel\n" || ctrl.focusKind() != FocusWindowKind::CONTROL_PANEL) {
            std::fprintf(stderr, "[FAIL] Behavior B: GlobalWindowView focus classification failed: %s", fReply.c_str());
            close(pfd[0]); close(pfd[1]);
            return 1;
        }
        ctrl.onRawDetent(1, 15, 1000);
        for (int t = 1008; t <= 1100; t += 8) ctrl.tick(t);
        if (ctrl.horizSwipesEmitted() != 1u || ctrl.lastHorizStartX() != 360 ||
            ctrl.lastHorizEndX() != 120 || ctrl.lastHorizY() != 240 ||
            ctrl.pendingRotaryCounts() != 0 || ctrl.isHorizSwipeActive()) {
            std::fprintf(stderr, "[FAIL] Behavior B: Control Panel CW horizontal swipe mismatch\n");
            close(pfd[0]); close(pfd[1]);
            return 1;
        }
        // Verify actual emitted evdev stream contains DOWN at 360, MOVE to 120, and clean UP (TID=-1, BTN_TOUCH=0)
        struct input_event evs[128];
        ssize_t nr = read(pfd[0], evs, sizeof(evs));
        bool sawStart360 = false, sawEnd120 = false, sawLiftTid = false, sawLiftBtn = false;
        if (nr > 0) {
            size_t cnt = static_cast<size_t>(nr) / sizeof(struct input_event);
            for (size_t i = 0; i < cnt; ++i) {
                if (evs[i].type == EV_ABS && evs[i].code == ABS_MT_POSITION_X && evs[i].value == 360) sawStart360 = true;
                if (evs[i].type == EV_ABS && evs[i].code == ABS_MT_POSITION_X && evs[i].value == 120) sawEnd120 = true;
                if (evs[i].type == EV_ABS && evs[i].code == ABS_MT_TRACKING_ID && evs[i].value == -1) sawLiftTid = true;
                if (evs[i].type == EV_KEY && evs[i].code == BTN_TOUCH && evs[i].value == 0) sawLiftBtn = true;
            }
        }
        if (!sawStart360 || !sawEnd120 || !sawLiftTid || !sawLiftBtn) {
            std::fprintf(stderr, "[FAIL] Behavior B: emitted horizontal swipe evdev stream incomplete\n");
            close(pfd[0]); close(pfd[1]);
            return 1;
        }

        // 4b. Focus = WatchFace / Launcher -> CCW bezel emits x: 120 -> 360 @ y=240!
        fReply = ctrl.handleControlCommand("FOCUS com.heytap.wearable.launcher/com.heytap.wearable.launcher.Launcher", nullptr, nullptr);
        if (fReply != "OK focus=watchface\n" || ctrl.focusKind() != FocusWindowKind::WATCHFACE_TILES) {
            std::fprintf(stderr, "[FAIL] Behavior C: WatchFace focus classification failed: %s", fReply.c_str());
            close(pfd[0]); close(pfd[1]);
            return 1;
        }
        ctrl.onRawDetent(-1, 15, 1400);
        for (int t = 1408; t <= 1500; t += 8) ctrl.tick(t);
        if (ctrl.horizSwipesEmitted() != 2u || ctrl.lastHorizStartX() != 120 ||
            ctrl.lastHorizEndX() != 360 || ctrl.lastHorizY() != 240 || ctrl.isHorizSwipeActive()) {
            std::fprintf(stderr, "[FAIL] Behavior C: WatchFace CCW horizontal swipe mismatch\n");
            close(pfd[0]); close(pfd[1]);
            return 1;
        }
        if (read(pfd[0], evs, sizeof(evs)) <= 0) {
            std::fprintf(stderr, "[FAIL] Behavior C: failed to drain dial swipe\n");
            close(pfd[0]); close(pfd[1]);
            return 1;
        }
        for (int direction : {1, -1}) {
            ctrl.setFocusWindow("com.heytap.wearable.launcher/LauncherHoneycombView");
            if (ctrl.focusKind() != FocusWindowKind::APP_GRID) return 1;
            const int t0 = direction == 1 ? 1800 : 2200;
            ctrl.onRawDetent(direction, 15, t0);
            for (int t = t0 + 8; t <= t0 + 96; t += 8) ctrl.tick(t);
            nr = read(pfd[0], evs, sizeof(evs));
            int slot = 0, lifts = 0, x[2] = {-1, -1}, first = 0, last = 0;
            for (int i = 0; i < static_cast<int>(nr / static_cast<ssize_t>(sizeof(evs[0]))); ++i) {
                const auto& e = evs[i];
                if (e.type == EV_ABS && e.code == ABS_MT_SLOT) slot = e.value;
                if (slot < 0 || slot > 1) return 1;
                if (e.type == EV_ABS && e.code == ABS_MT_POSITION_X) x[slot] = e.value;
                if (e.type == EV_ABS && e.code == ABS_MT_TRACKING_ID && e.value == -1) lifts |= 1 << slot;
                if (e.type == EV_SYN && e.code == SYN_REPORT) {
                    if (x[0] + x[1] != 480) return 1;
                    last = x[1] - x[0];
                    if (!first) first = last;
                }
            }
            if (lifts != 3 || (last - first) * direction <= 0 || ctrl.isHorizSwipeActive()) return 1;
        }
        ctrl.onRawDetent(1, 15, 2600);
        if (!ctrl.isHorizSwipeActive()) return 1;
        ctrl.setFocusWindow("com.heytap.wearable.launcher/LauncherAppListActivity");
        if (ctrl.focusKind() != FocusWindowKind::NORMAL || ctrl.isHorizSwipeActive()) return 1;
        // HealthCenter tiles also match WATCHFACE_TILES
        fReply = ctrl.handleControlCommand("FOCUS com.heytap.wearable.healthcenter/MainActivity", nullptr, nullptr);
        if (fReply != "OK focus=watchface\n") {
            std::fprintf(stderr, "[FAIL] Behavior C: HealthCenter focus classification failed\n");
            close(pfd[0]); close(pfd[1]);
            return 1;
        }
        close(pfd[0]);
        close(pfd[1]);
    }

    // 5. Verify UDP GET/SET/RESET + v1->v2 config migration + new v3 fields
    {
        BezelController ctrl2(-1, -1);
        ctrl2.setGrabbed(true);
        ctrl2.onRawDetent(1, 45, 1000); // cold left -> filtered
        ctrl2.onRawDetent(1, 15, 1020); // right -> passed
        std::string r1 = ctrl2.handleControlCommand("GET", nullptr, nullptr);
        if (r1.find("OK ver=2 enabled=1 mode=rotary sens=55 right_only=1 arc_min=0 arc_max=30 invert=0 accel=1 haptic=1 haptic_strength=55 full_ring=1 ctrl_horiz=1 wf_horiz=1 edge_back=1 angle=15 total=2 passed=1 filtered=1 grabbed=1 focus=normal") == std::string::npos) {
            std::fprintf(stderr, "[FAIL] GET reply mismatch: %s\n", r1.c_str());
            return 1;
        }
        const char* tmpCfg = "/tmp/gw_bezel_selftest.conf";
        const char* tmpCfg2 = "/tmp/gw_bezel_selftest.conf.tmp";
        {
            std::ofstream legacy(tmpCfg, std::ios::trunc);
            legacy << "enabled=1 mode=touch sens=55 right_only=1 arc_min=5 arc_max=25 invert=1\n";
        }
        BezelConfig migrated;
        if (!loadConfigFile(tmpCfg, tmpCfg2, &migrated) ||
            migrated.version != kConfigVersion || migrated.mode != BezelMode::ROTARY ||
            migrated.arcMin != 5 || migrated.arcMax != 25 || !migrated.invert ||
            !migrated.haptic || migrated.hapticStrength != 55 ||
            !migrated.rightActivateFullRing || !migrated.ctrlPanelHoriz || !migrated.watchfaceHoriz) {
            std::fprintf(stderr, "[FAIL] legacy v1->v2 config migration failed\n");
            unlink(tmpCfg);
            return 1;
        }
        std::string r2 = ctrl2.handleControlCommand(
            "SET enabled=1 mode=touch sens=85 right_only=1 arc_min=5 arc_max=25 invert=1 accel=0 haptic=1 haptic_strength=80 full_ring=0 ctrl_horiz=0 wf_horiz=1 edge_back=2",
            tmpCfg, tmpCfg2);
        if (r2.find("full_ring=0 ctrl_horiz=0 wf_horiz=1 edge_back=2") == std::string::npos) {
            std::fprintf(stderr, "[FAIL] SET reply mismatch: %s\n", r2.c_str());
            unlink(tmpCfg);
            return 1;
        }
        BezelConfig reloaded;
        if (!loadConfigFile(tmpCfg, tmpCfg2, &reloaded) ||
            reloaded.mode != BezelMode::TOUCH || reloaded.sensitivity != 85 ||
            reloaded.accel || !reloaded.haptic || reloaded.hapticStrength != 80 ||
            reloaded.rightActivateFullRing || reloaded.ctrlPanelHoriz || !reloaded.watchfaceHoriz ||
            reloaded.edgeBack != 2) {
            std::fprintf(stderr, "[FAIL] v2/v3 config file reload mismatch\n");
            unlink(tmpCfg);
            return 1;
        }
        unlink(tmpCfg);
    }

    // 6. Loopback UDP socket bind & packet round-trip on ephemeral port
    {
        int srv = openControlUdpSocket(0);
        if (srv < 0) {
            std::fprintf(stderr, "[FAIL] loopback UDP bind failed\n");
            return 1;
        }
        struct sockaddr_in bound {};
        socklen_t blen = sizeof(bound);
        if (getsockname(srv, reinterpret_cast<struct sockaddr*>(&bound), &blen) != 0) {
            close(srv);
            return 1;
        }
        int cli = socket(AF_INET, SOCK_DGRAM, 0);
        const char* msg = "GET\n";
        sendto(cli, msg, std::strlen(msg), 0, reinterpret_cast<struct sockaddr*>(&bound), sizeof(bound));
        char rx[128] = {};
        struct sockaddr_in from {};
        socklen_t flen = sizeof(from);
        ssize_t n = recvfrom(srv, rx, sizeof(rx) - 1, 0, reinterpret_cast<struct sockaddr*>(&from), &flen);
        close(cli);
        close(srv);
        if (n <= 0 || std::strncmp(rx, "GET", 3) != 0) {
            std::fprintf(stderr, "[FAIL] loopback UDP round-trip failed (n=%zd)\n", n);
            return 1;
        }
    }

    // 7. Verify ZTM730 TouchTapStabilizer v3: tap jitter, drag sync, palm bypass,
    //    multi-touch slot safety (BTN_TOUCH doesn't corrupt slot 0!), suppressed-jitter
    //    next-touch coordinate sync, SYN_DROPPED clean slot lift, and screen-off flush!
    {
        TouchTapStabilizer stab;
        std::vector<struct input_event> out;
        // 7a. Stationary tap at (240, 240) with 2 micro-jitter frames -> ONLY DOWN + UP emitted!
        stab.processEvent(mkEv(EV_ABS, ABS_MT_SLOT, 0), &out);
        stab.processEvent(mkEv(EV_ABS, ABS_MT_TRACKING_ID, 10), &out);
        stab.processEvent(mkEv(EV_ABS, ABS_MT_POSITION_X, 240), &out);
        stab.processEvent(mkEv(EV_ABS, ABS_MT_POSITION_Y, 240), &out);
        stab.processEvent(mkEv(EV_KEY, BTN_TOUCH, 1), &out);
        if (!stab.processEvent(mkEv(EV_SYN, SYN_REPORT, 0), &out) || !stab.tapLatched()) {
            std::fprintf(stderr, "[FAIL] TouchTapStabilizer did not emit/latch DOWN\n");
            return 1;
        }
        const size_t afterDown = out.size();
        stab.processEvent(mkEv(EV_ABS, ABS_MT_WIDTH_MAJOR, 18), &out);
        if (stab.processEvent(mkEv(EV_SYN, SYN_REPORT, 0), &out) || out.size() != afterDown) {
            std::fprintf(stderr, "[FAIL] TouchTapStabilizer failed to suppress width-only jitter\n");
            return 1;
        }
        stab.processEvent(mkEv(EV_ABS, ABS_MT_POSITION_X, 237), &out);
        stab.processEvent(mkEv(EV_ABS, ABS_MT_POSITION_Y, 245), &out);
        if (stab.processEvent(mkEv(EV_SYN, SYN_REPORT, 0), &out) || out.size() != afterDown) {
            std::fprintf(stderr, "[FAIL] TouchTapStabilizer failed to suppress 5px tap jitter\n");
            return 1;
        }
        stab.processEvent(mkEv(EV_ABS, ABS_MT_TRACKING_ID, -1), &out);
        stab.processEvent(mkEv(EV_KEY, BTN_TOUCH, 0), &out);
        if (!stab.processEvent(mkEv(EV_SYN, SYN_REPORT, 0), &out) || stab.tapLatched() ||
            stab.suppressedFrames() != 2u) {
            std::fprintf(stderr, "[FAIL] TouchTapStabilizer UP handling mismatch\n");
            return 1;
        }

        // 7b. Next touch lands at SAME X=237 as suppressed jitter -> driver omits X; mirror MUST inject X=237!
        out.clear();
        stab.processEvent(mkEv(EV_ABS, ABS_MT_TRACKING_ID, 11), &out);
        stab.processEvent(mkEv(EV_ABS, ABS_MT_POSITION_Y, 360), &out);
        stab.processEvent(mkEv(EV_KEY, BTN_TOUCH, 1), &out);
        stab.processEvent(mkEv(EV_SYN, SYN_REPORT, 0), &out);
        bool sawInjected237 = false;
        for (const auto& e : out) {
            if (e.type == EV_ABS && e.code == ABS_MT_POSITION_X && e.value == 237) sawInjected237 = true;
        }
        if (!sawInjected237) {
            std::fprintf(stderr, "[FAIL] TouchTapStabilizer failed to re-sync X=237 after suppressed jitter\n");
            return 1;
        }
        stab.processEvent(mkEv(EV_ABS, ABS_MT_TRACKING_ID, -1), &out);
        stab.processEvent(mkEv(EV_KEY, BTN_TOUCH, 0), &out);
        stab.processEvent(mkEv(EV_SYN, SYN_REPORT, 0), &out);

        // 7c. Drag >8px breaks latch immediately and injects synced Y=204
        out.clear();
        stab.processEvent(mkEv(EV_ABS, ABS_MT_TRACKING_ID, 12), &out);
        stab.processEvent(mkEv(EV_ABS, ABS_MT_POSITION_X, 100), &out);
        stab.processEvent(mkEv(EV_ABS, ABS_MT_POSITION_Y, 200), &out);
        stab.processEvent(mkEv(EV_KEY, BTN_TOUCH, 1), &out);
        stab.processEvent(mkEv(EV_SYN, SYN_REPORT, 0), &out);
        stab.processEvent(mkEv(EV_ABS, ABS_MT_POSITION_Y, 204), &out);
        stab.processEvent(mkEv(EV_SYN, SYN_REPORT, 0), &out);
        const size_t beforeDrag = out.size();
        stab.processEvent(mkEv(EV_ABS, ABS_MT_POSITION_X, 112), &out);
        if (!stab.processEvent(mkEv(EV_SYN, SYN_REPORT, 0), &out) || stab.tapLatched()) {
            std::fprintf(stderr, "[FAIL] TouchTapStabilizer failed to break latch on 12px drag\n");
            return 1;
        }
        bool sawSyncedY = false;
        for (size_t i = beforeDrag; i < out.size(); ++i) {
            if (out[i].type == EV_ABS && out[i].code == ABS_MT_POSITION_Y && out[i].value == 204) sawSyncedY = true;
        }
        if (!sawSyncedY) {
            std::fprintf(stderr, "[FAIL] TouchTapStabilizer did not sync Y=204 on latch-break frame\n");
            return 1;
        }
        stab.processEvent(mkEv(EV_ABS, ABS_MT_TRACKING_ID, -1), &out);
        stab.processEvent(mkEv(EV_KEY, BTN_TOUCH, 0), &out);
        stab.processEvent(mkEv(EV_SYN, SYN_REPORT, 0), &out);

        // 7d. Multi-touch slot safety: slot 1 active while slot 0 lifted + BTN_TOUCH=1 must NOT corrupt slot 0!
        out.clear();
        stab.processEvent(mkEv(EV_ABS, ABS_MT_SLOT, 0), &out);
        stab.processEvent(mkEv(EV_ABS, ABS_MT_TRACKING_ID, 20), &out);
        stab.processEvent(mkEv(EV_ABS, ABS_MT_POSITION_X, 120), &out);
        stab.processEvent(mkEv(EV_ABS, ABS_MT_POSITION_Y, 120), &out);
        stab.processEvent(mkEv(EV_KEY, BTN_TOUCH, 1), &out);
        stab.processEvent(mkEv(EV_SYN, SYN_REPORT, 0), &out);
        stab.processEvent(mkEv(EV_ABS, ABS_MT_SLOT, 1), &out);
        stab.processEvent(mkEv(EV_ABS, ABS_MT_TRACKING_ID, 21), &out);
        stab.processEvent(mkEv(EV_ABS, ABS_MT_POSITION_X, 340), &out);
        stab.processEvent(mkEv(EV_ABS, ABS_MT_POSITION_Y, 340), &out);
        stab.processEvent(mkEv(EV_SYN, SYN_REPORT, 0), &out);
        // Lift slot 0 while slot 1 stays down; stray BTN_TOUCH=1 must NOT reactivate slot 0!
        stab.processEvent(mkEv(EV_ABS, ABS_MT_SLOT, 0), &out);
        stab.processEvent(mkEv(EV_ABS, ABS_MT_TRACKING_ID, -1), &out);
        stab.processEvent(mkEv(EV_KEY, BTN_TOUCH, 1), &out);
        stab.processEvent(mkEv(EV_SYN, SYN_REPORT, 0), &out);
        if (stab.slotActive(0) || !stab.slotActive(1) || stab.activeSlotCount() != 1) {
            std::fprintf(stderr, "[FAIL] Multi-touch slot safety broken (s0=%d s1=%d cnt=%d)\n",
                         stab.slotActive(0) ? 1 : 0, stab.slotActive(1) ? 1 : 0, stab.activeSlotCount());
            return 1;
        }

        // 7e. SYN_DROPPED MUST cleanly lift slot 1 + BTN_TOUCH=0 (and NOT emit raw SYN_DROPPED!)
        out.clear();
        if (!stab.processEvent(mkEv(EV_SYN, SYN_DROPPED, 0), &out)) {
            std::fprintf(stderr, "[FAIL] SYN_DROPPED did not emit clean lift\n");
            return 1;
        }
        bool sawSynDroppedOut = false, sawSlot1Lift = false, sawBtnUp = false;
        for (const auto& e : out) {
            if (e.type == EV_SYN && e.code == SYN_DROPPED) sawSynDroppedOut = true;
            if (e.type == EV_ABS && e.code == ABS_MT_TRACKING_ID && e.value == -1) sawSlot1Lift = true;
            if (e.type == EV_KEY && e.code == BTN_TOUCH && e.value == 0) sawBtnUp = true;
        }
        if (sawSynDroppedOut || !sawSlot1Lift || !sawBtnUp || stab.activeSlotCount() != 0) {
            std::fprintf(stderr, "[FAIL] SYN_DROPPED clean slot lift verification failed\n");
            return 1;
        }
        // Partial post-SYN_DROPPED event discarded until terminating SYN_REPORT
        out.clear();
        stab.processEvent(mkEv(EV_ABS, ABS_MT_POSITION_X, 99), &out);
        if (stab.processEvent(mkEv(EV_SYN, SYN_REPORT, 0), &out) || !out.empty()) {
            std::fprintf(stderr, "[FAIL] SYN_DROPPED did not discard torn frame\n");
            return 1;
        }

        // 7f. Palm-cover (>=80 WIDTH_MAJOR) + screen-off flushAllActiveSlots clean lift
        stab.reset();
        out.clear();
        stab.processEvent(mkEv(EV_ABS, ABS_MT_TRACKING_ID, 30), &out);
        stab.processEvent(mkEv(EV_ABS, ABS_MT_POSITION_X, 240), &out);
        stab.processEvent(mkEv(EV_ABS, ABS_MT_POSITION_Y, 240), &out);
        stab.processEvent(mkEv(EV_KEY, BTN_TOUCH, 1), &out);
        stab.processEvent(mkEv(EV_SYN, SYN_REPORT, 0), &out);
        stab.processEvent(mkEv(EV_ABS, ABS_MT_WIDTH_MAJOR, 120), &out);
        if (!stab.processEvent(mkEv(EV_SYN, SYN_REPORT, 0), &out) || stab.tapLatched()) {
            std::fprintf(stderr, "[FAIL] TouchTapStabilizer blocked palm-cover frame\n");
            return 1;
        }
        out.clear();
        if (!stab.flushAllActiveSlots(&out) || stab.activeSlotCount() != 0 || out.empty()) {
            std::fprintf(stderr, "[FAIL] flushAllActiveSlots failed on screen-off reset\n");
            return 1;
        }
    }

    // 8. Verify EdgeBackDetector strict horizontal dominance (dx > |dy| * 1.8) & non-conflict with vertical scroll
    {
        EdgeBackDetector eb;
        // 8a. Vertical scroll near left edge (x=20, dx=+30, dy=+180) -> MUST NOT trigger Back!
        eb.onTouchFrame(1, 20, 120, false, 1000);
        eb.onTouchFrame(1, 30, 180, false, 1030);
        eb.onTouchFrame(1, 50, 300, false, 1080);
        if (eb.onTouchFrame(0, 50, 300, false, 1110)) {
            std::fprintf(stderr, "[FAIL] EdgeBackDetector misfired on vertical scroll!\n");
            return 1;
        }
        // 8b. Diagonal swipe (dx=100, dy=70 -> ratio 1.43 < 1.8) -> MUST NOT trigger Back!
        eb.onTouchFrame(1, 18, 200, false, 2000);
        eb.onTouchFrame(1, 68, 235, false, 2040);
        eb.onTouchFrame(1, 118, 270, false, 2090);
        if (eb.onTouchFrame(0, 118, 270, false, 2110)) {
            std::fprintf(stderr, "[FAIL] EdgeBackDetector misfired on 1.43 diagonal swipe!\n");
            return 1;
        }
        // 8c. Clean left-edge horizontal swipe (x0=18 -> 160, dx=142, dy=15 -> ratio 9.5 > 1.8) -> MUST trigger Back!
        eb.onTouchFrame(1, 18, 240, false, 3000);
        eb.onTouchFrame(1, 80, 246, false, 3040);
        eb.onTouchFrame(1, 160, 255, false, 3100);
        if (!eb.onTouchFrame(0, 160, 255, false, 3120)) {
            std::fprintf(stderr, "[FAIL] EdgeBackDetector missed clean left-edge horizontal swipe!\n");
            return 1;
        }
        // 8d. Center-screen horizontal swipe (x0=150 -> 350) -> MUST NOT trigger Edge Back!
        eb.onTouchFrame(1, 150, 240, false, 4000);
        eb.onTouchFrame(1, 350, 240, false, 4090);
        if (eb.onTouchFrame(0, 350, 240, false, 4110)) {
            std::fprintf(stderr, "[FAIL] EdgeBackDetector fired from center of screen!\n");
            return 1;
        }
        // 8e. Smart window gating: allowed on Bilibili, blocked on WatchFace & Control Panel & Settings
        if (!isSmartEdgeBackAllowed("com.bilibili.bilithings.watch/PlayerActivity", FocusWindowKind::NORMAL, 1) ||
            isSmartEdgeBackAllowed("com.heytap.wearable.launcher/com.heytap.wearable.launcher.Launcher", FocusWindowKind::WATCHFACE_TILES, 1) ||
            isSmartEdgeBackAllowed("com.heytap.wearable.launcher/GlobalWindowView", FocusWindowKind::CONTROL_PANEL, 1) ||
            isSmartEdgeBackAllowed("com.android.settings/SettingsMainActivity", FocusWindowKind::NORMAL, 1)) {
            std::fprintf(stderr, "[FAIL] Smart edge-back window gating mismatch!\n");
            return 1;
        }
    }

    // 9. Verify KeyRemapController: config persistence/validation, long-press state machine,
    //    double-tap vs instant short-press, auto-detected Action key, and native UDP BACK injection!
    {
        int kpfd[2] = {-1, -1};
        if (pipe(kpfd) != 0) return 1;
        fcntl(kpfd[0], F_SETFL, O_NONBLOCK);
        fcntl(kpfd[1], F_SETFL, O_NONBLOCK);

        KeyRemapController krc(kpfd[1], nullptr, /*dryRun=*/true);
        // 9a. Default grab safety: Top key ungrabbed, GPIO grabbed
        if (krc.needsGrabTop() || !krc.needsGrabGpio()) {
            std::fprintf(stderr, "[FAIL] KeyRemap default grab policy wrong\n");
            close(kpfd[0]); close(kpfd[1]);
            return 1;
        }
        // 9b. Function key (580) short press -> instant native KEY_BACK (zero double-tap delay!)
        krc.onRawKeyEvent("gpio_keys", 580, 1, 1000);
        krc.onRawKeyEvent("gpio_keys", 580, 0, 1120);
        if (krc.lastFiredAction() != "BACK" || krc.nextTimeoutMs(1120) != -1) {
            std::fprintf(stderr, "[FAIL] Func short press did not fire instant BACK\n");
            close(kpfd[0]); close(kpfd[1]);
            return 1;
        }
        // Verify KEY_BACK (158) DOWN+UP actually written to uinput fd
        struct input_event kevs[16];
        ssize_t kn = read(kpfd[0], kevs, sizeof(kevs));
        bool sawBackDown = false, sawBackUp = false;
        if (kn > 0) {
            size_t cnt = static_cast<size_t>(kn) / sizeof(struct input_event);
            for (size_t i = 0; i < cnt; ++i) {
                if (kevs[i].type == EV_KEY && kevs[i].code == KEY_BACK && kevs[i].value == 1) sawBackDown = true;
                if (kevs[i].type == EV_KEY && kevs[i].code == KEY_BACK && kevs[i].value == 0) sawBackUp = true;
            }
        }
        if (!sawBackDown || !sawBackUp) {
            std::fprintf(stderr, "[FAIL] KEY_BACK uinput pulse missing\n");
            close(kpfd[0]); close(kpfd[1]);
            return 1;
        }
        std::string legacy;
        if (!normalizeKeyAction("SIREN", &legacy) || legacy != "NONE") return 1;
        // 9c. Function key (580) long press (1.6s) -> fires NONE immediately at deadline, UP does not re-fire!
        const uint64_t firedBefore = krc.actionsFired();
        krc.onRawKeyEvent("gpio_keys", 580, 1, 2000);
        if (krc.nextTimeoutMs(2000) != 1600) {
            std::fprintf(stderr, "[FAIL] Long-press deadline mismatch: %d\n", krc.nextTimeoutMs(2000));
            close(kpfd[0]); close(kpfd[1]);
            return 1;
        }
        krc.tick(3600);
        if (krc.lastFiredAction() != "NONE" || krc.actionsFired() != firedBefore + 1u) {
            std::fprintf(stderr, "[FAIL] Func long-press did not fire NONE\n");
            close(kpfd[0]); close(kpfd[1]);
            return 1;
        }
        krc.onRawKeyEvent("gpio_keys", 580, 0, 3750);
        if (krc.actionsFired() != firedBefore + 1u) {
            std::fprintf(stderr, "[FAIL] Func release after long-press double-fired\n");
            close(kpfd[0]); close(kpfd[1]);
            return 1;
        }
        // 9d. Auto-detected orange middle Action key (e.g. code 703 on gpio_keys) long-press -> NONE!
        krc.onRawKeyEvent("gpio_keys", 703, 1, 5000);
        krc.tick(6600);
        krc.onRawKeyEvent("gpio_keys", 703, 0, 6700);
        if (krc.detectedActionCode() != 703 || krc.lastFiredAction() != "NONE") {
            std::fprintf(stderr, "[FAIL] Auto-detected Action key long-press NONE failed\n");
            close(kpfd[0]); close(kpfd[1]);
            return 1;
        }
        // 9e. KEYSET persistence + double-tap state machine + shell-injection rejection
        const char* kTmp = "/tmp/gw_keys_selftest.conf";
        const char* kTmp2 = "/tmp/gw_keys_selftest.conf.tmp";
        if (krc.handleControlCommand("KEYSET func_short=bad;rm -rf /", kTmp, kTmp2).rfind("ERR ", 0) != 0) {
            std::fprintf(stderr, "[FAIL] KeyRemap failed to reject shell injection component\n");
            close(kpfd[0]); close(kpfd[1]);
            return 1;
        }
        std::string kr = krc.handleControlCommand(
            "KEYSET long_ms=1800 func_double=ENG_MENU action_short=com.example.app/.MainActivity",
            kTmp, kTmp2);
        if (kr.find("long_ms=1800") == std::string::npos ||
            kr.find("func_double=ENG_MENU") == std::string::npos ||
            kr.find("action_short=com.example.app/.MainActivity") == std::string::npos) {
            std::fprintf(stderr, "[FAIL] KEYSET reply mismatch: %s\n", kr.c_str());
            unlink(kTmp);
            close(kpfd[0]); close(kpfd[1]);
            return 1;
        }
        KeyRemapConfig kreloaded;
        if (!loadKeyConfigFile(kTmp, &kreloaded) || kreloaded.longPressMs != 1800 ||
            kreloaded.keys[1].doubleAct != "ENG_MENU" ||
            kreloaded.keys[2].shortAct != "com.example.app/.MainActivity") {
            std::fprintf(stderr, "[FAIL] gw_keys.conf reload mismatch\n");
            unlink(kTmp);
            close(kpfd[0]); close(kpfd[1]);
            return 1;
        }
        unlink(kTmp);
        // Double-tap Func key within 280ms -> fires ENG_MENU
        krc.onRawKeyEvent("gpio_keys", 580, 1, 8000);
        krc.onRawKeyEvent("gpio_keys", 580, 0, 8080);
        krc.onRawKeyEvent("gpio_keys", 580, 1, 8200);
        krc.onRawKeyEvent("gpio_keys", 580, 0, 8280);
        if (krc.lastFiredAction() != "ENG_MENU") {
            std::fprintf(stderr, "[FAIL] Func double-tap did not fire ENG_MENU (got %s)\n",
                         krc.lastFiredAction().c_str());
            close(kpfd[0]); close(kpfd[1]);
            return 1;
        }
        // UDP BACK command injects KEY_BACK cleanly
        if (krc.handleControlCommand("BACK", nullptr, nullptr) != "OK back\n") {
            std::fprintf(stderr, "[FAIL] UDP BACK command failed\n");
            close(kpfd[0]); close(kpfd[1]);
            return 1;
        }
        close(kpfd[0]);
        close(kpfd[1]);
    }

    // Verify missing-evdev probe exponential backoff + screen-off pause (zero overnight wakeups)
    {
        EvdevProbeBackoff pb;
        if (pb.nextPollTimeoutMs(false, false, true, 1000) != -1) {
            std::fprintf(stderr, "[FAIL] EvdevProbeBackoff must return -1 when no devices missing\n");
            return 1;
        }
        if (!pb.shouldProbe(true, false, 1000)) {
            std::fprintf(stderr, "[FAIL] EvdevProbeBackoff must allow initial probe\n");
            return 1;
        }
        pb.noteProbeDone(1000, /*stillMissing=*/true);
        if (pb.intervalMs != 2000 || pb.nextPollTimeoutMs(true, false, true, 1000) != 2000) {
            std::fprintf(stderr, "[FAIL] EvdevProbeBackoff step1 expected 2000ms got %d\n", pb.intervalMs);
            return 1;
        }
        // Screen OFF with active display watch MUST pause evdev scanning completely (-1)!
        if (pb.nextPollTimeoutMs(true, /*displayOff=*/true, /*hasDisplayWatch=*/true, 5000) != -1 ||
            pb.shouldProbe(true, /*displayOff=*/true, 5000)) {
            std::fprintf(stderr, "[FAIL] EvdevProbeBackoff must pause while displayOff with watch\n");
            return 1;
        }
        pb.noteProbeDone(3000, true);  // 4s
        pb.noteProbeDone(7000, true);  // 8s
        pb.noteProbeDone(15000, true); // 16s
        pb.noteProbeDone(31000, true); // 30s cap
        pb.noteProbeDone(61000, true); // stays 30s
        if (pb.intervalMs != 30000) {
            std::fprintf(stderr, "[FAIL] EvdevProbeBackoff cap expected 30000ms got %d\n", pb.intervalMs);
            return 1;
        }
        pb.resetOnWake();
        if (pb.intervalMs != 1000 || !pb.shouldProbe(true, false, 62000)) {
            std::fprintf(stderr, "[FAIL] EvdevProbeBackoff resetOnWake failed\n");
            return 1;
        }
    }

    std::printf("[PASS] gw_bezel_daemon v2.1 self-test: OPPO-512x rotary(104..560), uniform 1:1 detent & <=64 slice pacing, "
                "gentle velocity(1.0x..1.35x), CS40L26 haptics, TouchTapStabilizer(slot-safe/SYN_DROPPED/screen-off/drag/palm), "
                "RightArc->360, CtrlPanel/WatchFace horiz swipe, EdgeBack(dx>1.8*dy), KeyRemap/GridZoom, EvdevProbeBackoff, UDP IPC OK\n");
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--self-test") == 0) {
        return runSelfTest();
    }

    signal(SIGINT, handleSignal);
    signal(SIGTERM, handleSignal);
    signal(SIGPIPE, SIG_IGN);

    ALOGI("Starting gw_bezel_daemon v3 (SM-L705F bezel v3 + slot-safe touch mirror + global Back + KeyRemap/GridZoom)");

    int touchFd = -1; // Created lazily ONLY in TOUCH mode so sec_touchscreen stays sole touchscreen!
    int rotaryFd = createUinputRotaryDevice();
    int keyUinputFd = createUinputKeyDevice();
    int udpFd = openControlUdpSocket(kControlPort);

    BezelHapticClient hapticClient;
    hapticClient.start();

    BezelController ctrl(touchFd, rotaryFd, &hapticClient);
    if (loadConfigFile(kConfigPath, kConfigTmpPath, &ctrl.config())) {
        ALOGI("Loaded saved bezel config: %s", serializeConfig(ctrl.config()).c_str());
    } else {
        ALOGI("Using v3 Samsung-tuned default bezel config: %s", serializeConfig(ctrl.config()).c_str());
    }
    syncLazyTouchDevice(ctrl.config().mode, &touchFd, &ctrl);

    KeyRemapController keyCtrl(keyUinputFd, &hapticClient);
    if (loadKeyConfigFile(kKeysConfigPath, &keyCtrl.config())) {
        ALOGI("Loaded saved key remap config: %s", serializeKeyConfig(keyCtrl.config()).c_str());
    } else {
        ALOGI("Using default key remap config (Func/Action long=NONE, Func short=BACK): %s",
              serializeKeyConfig(keyCtrl.config()).c_str());
    }

    int bezelFd = -1;
    int touchScrFd = -1;
    int touchMirrorFd = -1;
    bool touchGrabbed = false;
    int gpioKeysFd = -1;
    bool gpioKeysGrabbed = false;
    int powerKeysFd = -1;
    bool powerKeysGrabbed = false;
    int sspHotkeyFd = -1;
    bool sspHotkeyGrabbed = false;

    // Zero-CPU inotify watch for /dev/.oww251_display_off transitions.
    // Watch /dev (IN_CREATE|IN_MOVED_TO) ONLY while the file does not exist yet
    // (boot race before composer_drm_bridge creates it), then immediately remove
    // the directory watch once the direct file watch attaches so unrelated /dev
    // traffic never wakes the daemon.
    int inotifyFd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    int displayWatchWd = -1;
    int displayDirWd = -1;
    auto ensureDisplayWatch = [&]() {
        if (inotifyFd < 0 || displayWatchWd >= 0) return;
        displayWatchWd = inotify_add_watch(inotifyFd, kDisplayOffPath,
                                           IN_CLOSE_WRITE | IN_MODIFY | IN_ATTRIB |
                                           IN_DELETE_SELF | IN_MOVE_SELF);
        if (displayWatchWd >= 0) {
            if (displayDirWd >= 0) {
                (void)inotify_rm_watch(inotifyFd, displayDirWd);
                displayDirWd = -1;
            }
            return;
        }
        if (displayDirWd < 0) {
            displayDirWd = inotify_add_watch(inotifyFd, "/dev", IN_CREATE | IN_MOVED_TO);
            // Close TOCTOU window if composer created the file right before watching /dev.
            displayWatchWd = inotify_add_watch(inotifyFd, kDisplayOffPath,
                                               IN_CLOSE_WRITE | IN_MODIFY | IN_ATTRIB |
                                               IN_DELETE_SELF | IN_MOVE_SELF);
            if (displayWatchWd >= 0 && displayDirWd >= 0) {
                (void)inotify_rm_watch(inotifyFd, displayDirWd);
                displayDirWd = -1;
            }
        }
    };
    ensureDisplayWatch();
    bool lastDisplayOff = readDisplayOffFile();
    ctrl.onDisplayStateChanged(lastDisplayOff, monotonicMs());
    keyCtrl.setDisplayOff(lastDisplayOff);

    TouchTapStabilizer tapStabilizer;
    EdgeBackDetector edgeBack;
    std::vector<struct input_event> mirrorOut;
    mirrorOut.reserve(32);
    int pendingWheel = 0;
    int pendingAngle = -1;
    bool droppedFrame = false;
    bool physCancel = false;
    EvdevProbeBackoff probeBackoff;

    auto writeMirrorOut = [&]() {
        if (touchMirrorFd >= 0 && !mirrorOut.empty()) {
            for (auto& me : mirrorOut) {
                me.time.tv_sec = 0;
                me.time.tv_usec = 0;
            }
            ssize_t nw = write(touchMirrorFd, mirrorOut.data(),
                               mirrorOut.size() * sizeof(struct input_event));
            (void)nw;
        }
        mirrorOut.clear();
    };

    auto handleDisplayStateSync = [&](int64_t nowMs) {
        const bool curOff = readDisplayOffFile();
        if (curOff != lastDisplayOff) {
            lastDisplayOff = curOff;
            if (!curOff) {
                probeBackoff.resetOnWake();
            }
            ALOGI("Display state changed -> %s; flushing active touch slots & bezel session",
                  curOff ? "OFF" : "ON");
            if (touchGrabbed && touchMirrorFd >= 0) {
                mirrorOut.clear();
                if (tapStabilizer.flushAllActiveSlots(&mirrorOut)) {
                    writeMirrorOut();
                }
            }
            edgeBack.reset();
            ctrl.onDisplayStateChanged(curOff, nowMs);
            keyCtrl.setDisplayOff(curOff);
        }
    };

    auto closeTouchscreen = [&]() {
        if (touchGrabbed && touchMirrorFd >= 0) {
            mirrorOut.clear();
            if (tapStabilizer.flushAllActiveSlots(&mirrorOut)) {
                writeMirrorOut();
            }
        }
        ctrl.setMirrorTouchFd(-1, nullptr);
        if (touchScrFd >= 0) {
            if (touchGrabbed) (void)ioctl(touchScrFd, EVIOCGRAB, 0);
            close(touchScrFd);
            touchScrFd = -1;
        }
        touchGrabbed = false;
        destroyUinputDevice(&touchMirrorFd, "sec_touchscreen_mirror");
        tapStabilizer.reset();
        edgeBack.reset();
    };

    auto syncKeyGrab = [&](int* fd, bool* grabbed, bool wantGrab, const char* name) {
        (void)name;
        if (!fd || !grabbed || *fd < 0 || *grabbed == wantGrab) return;
        if (wantGrab) {
            if (ioctl(*fd, EVIOCGRAB, 1) == 0) {
                *grabbed = true;
                ALOGI("Acquired EVIOCGRAB on '%s' for key remapping", name);
            } else {
                ALOGW("EVIOCGRAB on '%s' failed: %s", name, strerror(errno));
            }
        } else {
            if (ioctl(*fd, EVIOCGRAB, 0) != 0) {
                close(*fd);
                *fd = -1;
            }
            *grabbed = false;
            ALOGI("Released EVIOCGRAB on '%s' (all bindings DEFAULT)", name);
        }
    };

    auto closeKeyFd = [](int* fd, bool* grabbed) {
        if (fd && *fd >= 0) {
            if (grabbed && *grabbed) (void)ioctl(*fd, EVIOCGRAB, 0);
            close(*fd);
            *fd = -1;
        }
        if (grabbed) *grabbed = false;
    };

    while (gRunning.load(std::memory_order_acquire)) {
        const int64_t nowMs = monotonicMs();
        const bool missingWatch = (displayWatchWd < 0 && displayDirWd < 0);
        const bool missingInput = (bezelFd < 0 || touchScrFd < 0 || gpioKeysFd < 0 || powerKeysFd < 0);
        if (missingWatch || probeBackoff.shouldProbe(missingInput, lastDisplayOff, nowMs)) {
            ensureDisplayWatch();
            if (missingInput && !lastDisplayOff) {
                if (bezelFd < 0) {
                    int initAngle = -1;
                    bool grabbed = false;
                    bezelFd = findAndOpenBezelDevice(&initAngle, &grabbed,
                                                     shouldGrabBezel(ctrl.config().enabled,
                                                                     ctrl.config().mode,
                                                                     touchFd, rotaryFd));
                    if (bezelFd >= 0) {
                        pendingWheel = 0;
                        pendingAngle = -1;
                        droppedFrame = false;
                        ctrl.resetInputState();
                        ctrl.setGrabbed(grabbed);
                        if (initAngle >= 0) ctrl.setLastAngle(initAngle);
                    }
                }
                if (touchScrFd < 0) {
                    touchScrFd = findAndOpenTouchscreenDevice(&touchMirrorFd, &touchGrabbed);
                    tapStabilizer.reset();
                    edgeBack.reset();
                    ctrl.setMirrorTouchFd(touchGrabbed ? touchMirrorFd : -1, &tapStabilizer);
                }
                if (gpioKeysFd < 0) {
                    gpioKeysFd = findAndOpenNamedInputDevice("gpio_keys", keyCtrl.needsGrabGpio(), &gpioKeysGrabbed);
                }
                if (powerKeysFd < 0) {
                    powerKeysFd = findAndOpenNamedInputDevice("s2mpw05-power-keys", keyCtrl.needsGrabTop(), &powerKeysGrabbed);
                }
                if (sspHotkeyFd < 0) {
                    sspHotkeyFd = findAndOpenNamedInputDevice("ssp_hotkey", keyCtrl.needsGrabGpio(), &sspHotkeyGrabbed);
                }
                const bool stillMissing = (bezelFd < 0 || touchScrFd < 0 || gpioKeysFd < 0 || powerKeysFd < 0);
                probeBackoff.noteProbeDone(nowMs, stillMissing);
            }
        }

        struct pollfd pfds[7];
        int nfds = 0;
        int bezelIdx = -1, touchScrIdx = -1, udpIdx = -1;
        int gpioIdx = -1, pwrIdx = -1, sspIdx = -1, inotifyIdx = -1;

        auto addPoll = [&](int fd) -> int {
            if (fd < 0) return -1;
            int idx = nfds++;
            pfds[idx].fd = fd;
            pfds[idx].events = POLLIN;
            pfds[idx].revents = 0;
            return idx;
        };

        bezelIdx = addPoll(bezelFd);
        touchScrIdx = addPoll(touchScrFd);
        udpIdx = addPoll(udpFd);
        gpioIdx = addPoll(gpioKeysFd);
        pwrIdx = addPoll(powerKeysFd);
        sspIdx = addPoll(sspHotkeyFd);
        inotifyIdx = addPoll(inotifyFd);

        // Zero idle CPU wakeups: block indefinitely (-1) when devices are open or display is OFF
        // (with active display watch), and exponentially back off missing-evdev scans (1s..30s) when screen ON.
        const bool hasDisplayWatch = (displayWatchWd >= 0 || displayDirWd >= 0);
        const bool stillMissingAny = (bezelFd < 0 || touchScrFd < 0 || gpioKeysFd < 0 || powerKeysFd < 0 || !hasDisplayWatch);
        int timeoutMs = probeBackoff.nextPollTimeoutMs(stillMissingAny, lastDisplayOff, hasDisplayWatch, nowMs);
        if (ctrl.needsFastTick()) {
            const int fastMs = static_cast<int>(kPacerIntervalMs);
            if (timeoutMs < 0 || fastMs < timeoutMs) timeoutMs = fastMs;
        }
        const int keyTimeout = keyCtrl.nextTimeoutMs(nowMs);
        if (keyTimeout >= 0 && (timeoutMs < 0 || keyTimeout < timeoutMs)) {
            timeoutMs = keyTimeout;
        }

        int prc = (nfds > 0) ? poll(pfds, static_cast<nfds_t>(nfds), timeoutMs) : 0;
        if (nfds == 0) {
            usleep(200000);
            continue;
        }
        if (prc < 0 && errno != EINTR) {
            usleep(50000);
            continue;
        }

        const int64_t evNowMs = monotonicMs();

        if (inotifyIdx >= 0 && (pfds[inotifyIdx].revents & POLLIN)) {
            alignas(struct inotify_event) char ibuf[1024];
            bool relevantDisplayEv = false;
            for (;;) {
                ssize_t ir = read(inotifyFd, ibuf, sizeof(ibuf));
                if (ir <= 0) break;
                size_t off = 0;
                while (off + sizeof(struct inotify_event) <= static_cast<size_t>(ir)) {
                    const auto* ie = reinterpret_cast<const struct inotify_event*>(ibuf + off);
                    if (ie->mask & IN_Q_OVERFLOW) {
                        relevantDisplayEv = true;
                    } else if (displayWatchWd >= 0 && ie->wd == displayWatchWd) {
                        relevantDisplayEv = true;
                        if (ie->mask & (IN_DELETE_SELF | IN_MOVE_SELF | IN_IGNORED)) {
                            displayWatchWd = -1;
                        }
                    } else if (displayDirWd >= 0 && ie->wd == displayDirWd) {
                        if (ie->mask & IN_IGNORED) {
                            displayDirWd = -1;
                        } else if (ie->len > 0 && std::strcmp(ie->name, ".oww251_display_off") == 0) {
                            relevantDisplayEv = true;
                        }
                    }
                    off += sizeof(struct inotify_event) + ie->len;
                }
            }
            if (relevantDisplayEv || displayWatchWd < 0) {
                ensureDisplayWatch();
                if (relevantDisplayEv) {
                    handleDisplayStateSync(evNowMs);
                }
            }
        }

        if (touchScrIdx >= 0) {
            if (pfds[touchScrIdx].revents & (POLLERR | POLLHUP | POLLNVAL)) {
                closeTouchscreen();
            } else if (pfds[touchScrIdx].revents & POLLIN) {
                if (displayWatchWd < 0) handleDisplayStateSync(evNowMs);
                struct input_event tevs[64];
                for (;;) {
                    ssize_t r = read(touchScrFd, tevs, sizeof(tevs));
                    if (r < 0 && errno == EINTR) continue;
                    if (r <= 0) {
                        if (r == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) {
                            closeTouchscreen();
                        }
                        break;
                    }
                    if (static_cast<size_t>(r) % sizeof(struct input_event) != 0) {
                        mirrorOut.clear();
                        if (tapStabilizer.flushAllActiveSlots(&mirrorOut)) writeMirrorOut();
                        edgeBack.reset();
                        continue;
                    }
                    const size_t cnt = static_cast<size_t>(r) / sizeof(struct input_event);
                    for (size_t i = 0; i < cnt; ++i) {
                        const auto& ev = tevs[i];
                        if (ev.type == EV_KEY && ev.code == kKeyCodeBezelCancel && ev.value != 0) {
                            physCancel = true;
                        }
                        // Ensure any synthetic horizontal swipe yields immediately before real touch DOWN
                        if (ctrl.isHorizSwipeActive() && ev.type == EV_ABS &&
                            ev.code == ABS_MT_TRACKING_ID && ev.value >= 0) {
                            ctrl.onPhysicalTouchFrame(true, tapStabilizer.primaryX(),
                                                      tapStabilizer.primaryY(), false, monotonicMs());
                        }
                        mirrorOut.clear();
                        const bool emitted = tapStabilizer.processEvent(ev, &mirrorOut);
                        if (touchGrabbed && touchMirrorFd >= 0 && emitted && !mirrorOut.empty()) {
                            writeMirrorOut();
                        }
                        if (ev.type == EV_SYN && ev.code == SYN_REPORT) {
                            const int activeSlots = tapStabilizer.activeSlotCount();
                            const int px = tapStabilizer.primaryX();
                            const int py = tapStabilizer.primaryY();
                            const int64_t tNow = monotonicMs();
                            ctrl.onPhysicalTouchFrame(activeSlots > 0, px, py, physCancel, tNow);
                            if (edgeBack.onTouchFrame(activeSlots, px, py, physCancel, tNow)) {
                                if (isSmartEdgeBackAllowed(ctrl.focusTag(), ctrl.focusKind(),
                                                           ctrl.config().edgeBack)) {
                                    ALOGI("EdgeBack: strict horizontal left-edge swipe -> native KEY_BACK");
                                    hapticClient.triggerDetent(4800);
                                    keyCtrl.injectGlobalBack();
                                }
                            }
                            physCancel = false;
                        } else if (ev.type == EV_SYN && ev.code == SYN_DROPPED) {
                            struct input_absinfo slotInfo {};
                            if (ioctl(touchScrFd, EVIOCGABS(ABS_MT_SLOT), &slotInfo) == 0) {
                                tapStabilizer.syncPhysicalSlot(slotInfo.value);
                            }
                            ctrl.onPhysicalTouchFrame(false, -1, -1, true, monotonicMs());
                            edgeBack.reset();
                            physCancel = false;
                        }
                    }
                }
            }
        }

        if (bezelIdx >= 0) {
            if (pfds[bezelIdx].revents & (POLLERR | POLLHUP | POLLNVAL)) {
                ALOGW("Bezel input device closed/error; will reopen");
                close(bezelFd);
                bezelFd = -1;
                pendingWheel = 0;
                pendingAngle = -1;
                droppedFrame = false;
                ctrl.resetInputState();
                ctrl.setGrabbed(false);
            } else if (pfds[bezelIdx].revents & POLLIN) {
                if (displayWatchWd < 0) handleDisplayStateSync(evNowMs);
                struct input_event evs[32];
                for (;;) {
                    ssize_t r = read(bezelFd, evs, sizeof(evs));
                    if (r < 0 && errno == EINTR) continue;
                    if (r <= 0) {
                        if (r == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) {
                            ALOGW("Bezel device read ended; releasing original device");
                            close(bezelFd);
                            bezelFd = -1;
                            pendingWheel = 0;
                            pendingAngle = -1;
                            droppedFrame = false;
                            ctrl.resetInputState();
                            ctrl.setGrabbed(false);
                        }
                        break;
                    }
                    if (static_cast<size_t>(r) % sizeof(struct input_event) != 0) {
                        pendingWheel = 0;
                        pendingAngle = -1;
                        droppedFrame = true;
                        ctrl.resetInputState();
                        continue;
                    }
                    size_t count = static_cast<size_t>(r) / sizeof(struct input_event);
                    for (size_t i = 0; i < count; ++i) {
                        const auto& ev = evs[i];
                        if (ev.type == EV_SYN && ev.code == SYN_DROPPED) {
                            pendingWheel = 0;
                            pendingAngle = -1;
                            droppedFrame = true;
                            ctrl.resetInputState();
                            continue;
                        }
                        if (droppedFrame) {
                            if (ev.type == EV_SYN && ev.code == SYN_REPORT) {
                                struct input_absinfo ai {};
                                if (ioctl(bezelFd, EVIOCGABS(ABS_MISC), &ai) == 0 &&
                                    ai.value >= 0 && ai.value <= 59) ctrl.setLastAngle(ai.value);
                                droppedFrame = false;
                            }
                            continue;
                        }
                        if (ev.type == EV_ABS && ev.code == ABS_MISC) {
                            pendingAngle = ev.value;
                        } else if (ev.type == EV_REL && ev.code == REL_WHEEL) {
                            pendingWheel = accumulateWheel(pendingWheel, ev.value);
                        } else if (ev.type == EV_SYN && ev.code == SYN_REPORT) {
                            if (pendingWheel != 0 || pendingAngle >= 0) {
                                ctrl.onRawDetent(pendingWheel, pendingAngle, monotonicMs());
                            }
                            pendingWheel = 0;
                            pendingAngle = -1;
                        }
                    }
                }
            }
        }

        // Handle physical key input devices (gpio_keys, s2mpw05-power-keys, ssp_hotkey)
        auto drainKeyDev = [&](int idx, int* fd, bool* grabbed, const char* devName) {
            if (idx < 0 || !fd || *fd < 0) return;
            if (pfds[idx].revents & (POLLERR | POLLHUP | POLLNVAL)) {
                closeKeyFd(fd, grabbed);
                return;
            }
            if (!(pfds[idx].revents & POLLIN)) return;
            if (displayWatchWd < 0) handleDisplayStateSync(evNowMs);
            struct input_event kevs[32];
            for (;;) {
                ssize_t r = read(*fd, kevs, sizeof(kevs));
                if (r < 0 && errno == EINTR) continue;
                if (r <= 0) {
                    if (r == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) {
                        closeKeyFd(fd, grabbed);
                    }
                    break;
                }
                const size_t cnt = static_cast<size_t>(r) / sizeof(struct input_event);
                for (size_t i = 0; i < cnt; ++i) {
                    if (kevs[i].type == EV_KEY) {
                        // Only intercept/dispatch when we hold EVIOCGRAB (prevents duplicate delivery!)
                        if (grabbed && *grabbed) {
                            keyCtrl.onRawKeyEvent(devName, kevs[i].code, kevs[i].value, monotonicMs());
                        } else {
                            keyCtrl.recordObservedKey(devName, kevs[i].code, kevs[i].value);
                        }
                    }
                }
            }
        };

        drainKeyDev(gpioIdx, &gpioKeysFd, &gpioKeysGrabbed, "gpio_keys");
        drainKeyDev(pwrIdx, &powerKeysFd, &powerKeysGrabbed, "s2mpw05-power-keys");
        drainKeyDev(sspIdx, &sspHotkeyFd, &sspHotkeyGrabbed, "ssp_hotkey");

        if (udpIdx >= 0 && (pfds[udpIdx].revents & POLLIN)) {
            char rx[768];
            struct sockaddr_in peer {};
            socklen_t peerLen = sizeof(peer);
            for (;;) {
                ssize_t n = recvfrom(udpFd, rx, sizeof(rx) - 1, 0,
                                     reinterpret_cast<struct sockaddr*>(&peer), &peerLen);
                if (n <= 0) break;
                rx[n] = '\0';
                const std::string command(rx, static_cast<size_t>(n));
                std::string reply;

                const bool isKeyCmd = (command.rfind("KEYGET", 0) == 0 ||
                                       command.rfind("KEYSET", 0) == 0 ||
                                       command.rfind("KEYRESET", 0) == 0 ||
                                       command.rfind("BACK", 0) == 0);
                if (isKeyCmd) {
                    reply = keyCtrl.handleControlCommand(command, kKeysConfigPath, kKeysConfigTmpPath);
                    if (reply.rfind("OK ", 0) == 0 && command.rfind("KEYSET", 0) == 0) {
                        syncKeyGrab(&gpioKeysFd, &gpioKeysGrabbed, keyCtrl.needsGrabGpio(), "gpio_keys");
                        syncKeyGrab(&sspHotkeyFd, &sspHotkeyGrabbed, keyCtrl.needsGrabGpio(), "ssp_hotkey");
                        syncKeyGrab(&powerKeysFd, &powerKeysGrabbed, keyCtrl.needsGrabTop(), "s2mpw05-power-keys");
                    } else if (reply.rfind("OK ", 0) == 0 && command.rfind("KEYRESET", 0) == 0) {
                        syncKeyGrab(&gpioKeysFd, &gpioKeysGrabbed, keyCtrl.needsGrabGpio(), "gpio_keys");
                        syncKeyGrab(&sspHotkeyFd, &sspHotkeyGrabbed, keyCtrl.needsGrabGpio(), "ssp_hotkey");
                        syncKeyGrab(&powerKeysFd, &powerKeysGrabbed, keyCtrl.needsGrabTop(), "s2mpw05-power-keys");
                    }
                } else {
                    reply = ctrl.handleControlCommand(command, kConfigPath, kConfigTmpPath);
                    if (reply.rfind("OK ", 0) == 0 &&
                        command.rfind("GET", 0) != 0 && command.rfind("FOCUS", 0) != 0) {
                        syncLazyTouchDevice(ctrl.config().mode, &touchFd, &ctrl);
                    }
                    const bool desiredGrab = shouldGrabBezel(ctrl.config().enabled,
                                                             ctrl.config().mode,
                                                             touchFd, rotaryFd);
                    if (reply.rfind("OK ", 0) == 0 &&
                        command.rfind("GET", 0) != 0 && command.rfind("FOCUS", 0) != 0 &&
                        bezelFd >= 0 && desiredGrab != ctrl.grabbed()) {
                        pendingWheel = 0;
                        pendingAngle = -1;
                        droppedFrame = true;
                        if (desiredGrab) {
                            if (ioctl(bezelFd, EVIOCGRAB, 1) == 0) ctrl.setGrabbed(true);
                            else ALOGW("Bezel reacquire failed; original input only");
                        } else {
                            if (ioctl(bezelFd, EVIOCGRAB, 0) != 0) {
                                close(bezelFd);
                                bezelFd = -1;
                            }
                            ctrl.setGrabbed(false);
                        }
                        reply = ctrl.handleControlCommand("GET", nullptr, nullptr);
                    }
                }
                (void)sendto(udpFd, reply.data(), reply.size(), 0,
                             reinterpret_cast<struct sockaddr*>(&peer), peerLen);
            }
        }

        const int64_t tickNowMs = monotonicMs();
        ctrl.tick(tickNowMs);
        keyCtrl.tick(tickNowMs);
    }

    hapticClient.stop();
    closeTouchscreen();
    closeKeyFd(&gpioKeysFd, &gpioKeysGrabbed);
    closeKeyFd(&powerKeysFd, &powerKeysGrabbed);
    closeKeyFd(&sspHotkeyFd, &sspHotkeyGrabbed);
    if (bezelFd >= 0) {
        ioctl(bezelFd, EVIOCGRAB, 0);
        close(bezelFd);
    }
    if (inotifyFd >= 0) close(inotifyFd);
    if (udpFd >= 0) close(udpFd);
    destroyUinputDevice(&keyUinputFd, "gw_key_remap");
    destroyUinputDevice(&touchFd, "gw_bezel_touch");
    destroyUinputDevice(&rotaryFd, "gw_bezel_rotary");
    return 0;
}
