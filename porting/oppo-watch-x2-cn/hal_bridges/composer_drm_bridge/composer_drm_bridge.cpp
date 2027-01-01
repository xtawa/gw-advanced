/*
 * HIDL android.hardware.graphics.composer@2.1::IComposer/default DRM/KMS Bridge
 * Target: OPPO Watch X2 (OWW251, Android 11) on Samsung Galaxy Watch Ultra (SM-L705F, Exynos W1000).
 *
 * Architecture:
 *   - OWW251 SurfaceFlinger (libsurfaceflinger.so) requires HIDL composer@2.1::IComposer/default
 *     (composer@2.2..2.4 & IQtiComposerClient are optional downcasts).
 *   - SM-L705F ships AIDL composer3@4 only (vendor.hwcomposer-3), backed by exynos-drm.ko
 *     (/dev/dri/card0, 480x480 circular Super AMOLED lx83805/lx83806, 340 dpi, RGBX/XBGR_8888).
 *   - During Stage-1 bringup, gw_oww251_port.rc stops vendor.hwcomposer-3 so this service cleanly
 *     acquires DRM master on /dev/dri/card0 and serves HIDL composer@2.1 to SurfaceFlinger.
 *   - Forces Composition::CLIENT on validateDisplay() so SurfaceFlinger's Mali-G68 RenderEngine
 *     (via SM-L705F libGLES_mali.so + allocator@4.0 bridge + mapper@4.0-impl.so) composites all
 *     layers into a single 480x480 RGBA_8888 clientTarget buffer.
 *   - On presentDisplay():
 *       1. Waits on clientTarget acquireFence via sync_wait().
 *       2. Primary path: imports clientTarget dma-buf FD via drmPrimeFDToHandle() + drmModeAddFB2().
 *       3. Automatic fallback: locks clientTarget via HIDL IMapper@4.0 passthrough and copies
 *          linear RGBA/XBGR pixels into a double-buffered DRM dumb buffer (exact same proven
 *          Exynos DRM KMS atomic/CRTC path verified in SM-L705F TWRP).
 *       4. Commits frame via DRM atomic commit (with drmModeSetCrtc fallback) and maintains
 *          /sys/class/backlight/panel/brightness + 60 Hz CLOCK_MONOTONIC VSync callbacks.
 *
 * Standalone diagnostics:
 *   --self-test    : Instantiates HIDL service & verifies linkage (runs under qemu-arm-static).
 *   --drm-pattern  : Renders a 480x480 circular color-bar diagnostic frame directly to /dev/dri/card0.
 */

#define LOG_TAG "oww251-composer-drm"

#include <android/binder_ibinder.h>
#include <android/binder_manager.h>
#include <android/binder_parcel.h>
#include <android/binder_status.h>
#include <android/hardware/graphics/common/1.0/types.h>
#include <android/hardware/graphics/common/1.1/types.h>
#include <android/hardware/graphics/common/1.2/types.h>
#include <android/hardware/graphics/composer/2.1/IComposer.h>
#include <android/hardware/graphics/composer/2.1/IComposerCallback.h>
#include <android/hardware/graphics/composer/2.1/IComposerClient.h>
#include <android/hardware/graphics/composer/2.2/IComposer.h>
#include <android/hardware/graphics/composer/2.2/IComposerClient.h>
#include <android/hardware/graphics/composer/2.3/IComposer.h>
#include <android/hardware/graphics/composer/2.3/IComposerClient.h>
#include <android/hardware/graphics/mapper/4.0/IMapper.h>
#include <cutils/native_handle.h>
#include <drm/drm.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_mode.h>
#include <fcntl.h>
#include <fmq/MessageQueue.h>
#include <hidl/HidlTransportSupport.h>
#include <linux/memfd.h>
#include <log/log.h>
#include <sync/sync.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <utility>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using android::sp;
using android::hardware::hidl_array;
using android::hardware::hidl_bitfield;
using android::hardware::hidl_handle;
using android::hardware::hidl_string;
using android::hardware::hidl_vec;
using android::hardware::kSynchronizedReadWrite;
using android::hardware::MessageQueue;
using android::hardware::MQDescriptorSync;
using android::hardware::Return;
using android::hardware::Void;
using android::hardware::graphics::common::V1_0::ColorMode;
using android::hardware::graphics::common::V1_0::Dataspace;
using android::hardware::graphics::common::V1_0::Hdr;
using android::hardware::graphics::common::V1_0::PixelFormat;
using ColorMode11 = android::hardware::graphics::common::V1_1::ColorMode;
using Dataspace11 = android::hardware::graphics::common::V1_1::Dataspace;
using PixelFormat11 = android::hardware::graphics::common::V1_1::PixelFormat;
using RenderIntent11 = android::hardware::graphics::common::V1_1::RenderIntent;
using ColorMode12 = android::hardware::graphics::common::V1_2::ColorMode;
using Dataspace12 = android::hardware::graphics::common::V1_2::Dataspace;
using Hdr12 = android::hardware::graphics::common::V1_2::Hdr;
using PixelFormat12 = android::hardware::graphics::common::V1_2::PixelFormat;
using android::hardware::graphics::composer::V2_1::Config;
using android::hardware::graphics::composer::V2_1::Display;
using android::hardware::graphics::composer::V2_1::Error;
using android::hardware::graphics::composer::V2_1::IComposer;
using android::hardware::graphics::composer::V2_1::IComposerCallback;
using android::hardware::graphics::composer::V2_1::IComposerClient;
using android::hardware::graphics::composer::V2_1::Layer;
using IComposer22 = android::hardware::graphics::composer::V2_2::IComposer;
using IComposerClient22 = android::hardware::graphics::composer::V2_2::IComposerClient;
using IComposer23 = android::hardware::graphics::composer::V2_3::IComposer;
using IComposerClient23 = android::hardware::graphics::composer::V2_3::IComposerClient;
using Mapper4 = android::hardware::graphics::mapper::V4_0::IMapper;
using Mapper4Error = android::hardware::graphics::mapper::V4_0::Error;

/* AOSP 12 MessageQueueBase.h inline template calls details::errorWriteLog, which
 * is absent from Android 11 libfmq.so; provide a clean logging implementation. */
namespace android {
namespace hardware {
namespace details {
void errorWriteLog(int tag, const char* msg) {
    ALOGE("FMQ error tag=%d: %s", tag, msg ? msg : "");
}
}  // namespace details
}  // namespace hardware
}  // namespace android

namespace {

// BEGIN GW_A319_HOST_TESTABLE_BACKLIGHT
struct DisplayBacklightTargets {
    int normal = 180;
    int doze = 40;
    int active = 180;
    bool dozing = false;

    void brightnessRequest(int level, bool offRequested) {
        if (offRequested) {
            // Brightness changes while off are deferred; off/blank signals
            // must not destroy the previous normal wake level.
            if (level > 0 && !dozing) normal = level;
            return;
        }
        active = level; // zero is an explicit request, not a missing value
        if (dozing) {
            doze = level;
        } else if (level > 0) {
            normal = level;
        }
    }

    int enterOn(bool newDozing, bool wasOff) {
        if (wasOff || newDozing != dozing) active = newDozing ? doze : normal;
        dozing = newDozing;
        return active;
    }

    int restoreTarget(bool offRequested) const {
        return offRequested ? 0 : active;
    }
};
// END GW_A319_HOST_TESTABLE_BACKLIGHT

// BEGIN GW_A319_HOST_TESTABLE_VSYNC
enum class DisplayPowerRequest { Off, On, Unsupported };
template <typename Mode>
static DisplayPowerRequest classifyPowerMode(Mode mode) {
    if (mode == Mode::OFF || mode == Mode::DOZE || mode == Mode::DOZE_SUSPEND) {
        // Watchface / HeyAodService can request DOZE or DOZE_SUSPEND even when
        // getDozeSupport=false; returning UNSUPPORTED leaves SurfaceFlinger in
        // PowerMode::ON forever (keeping CRTC + VSync + drmdsim awake). Map
        // DOZE/DOZE_SUSPEND to a clean CRTC power-off so Watchface sleeps too.
        return DisplayPowerRequest::Off;
    }
    if (mode == Mode::ON) return DisplayPowerRequest::On;
    // ON_SUSPEND (composer@2.2) is not supported.
    return DisplayPowerRequest::Unsupported;
}

// A software-vsync worker for this bridge, not hardware vsync. Disable/OFF
// waits on a condition variable; no periodic sleep/poll while inactive.
class VsyncPump {
public:
    VsyncPump(std::chrono::nanoseconds period, std::function<void()> tick)
        : mPeriod(std::max(period, std::chrono::nanoseconds(1))), mTick(std::move(tick)) {}
    ~VsyncPump() { stop(); }

    void setEnabled(bool enabled) {
        std::lock_guard<std::mutex> lock(mMutex);
        if (mStopping || enabled == mEnabled) return;
        mEnabled = enabled;
        ++mGeneration;
        if (enabled && !mWorker.joinable()) mWorker = std::thread([this]() { run(); });
        mCv.notify_all();
    }
    void setDisplayActive(bool active) {
        std::lock_guard<std::mutex> lock(mMutex);
        if (mStopping || active == mDisplayActive) return;
        mDisplayActive = active;
        ++mGeneration;
        mCv.notify_all();
    }
    void stop() {
        std::thread worker;
        {
            std::lock_guard<std::mutex> lock(mMutex);
            if (mStopping) return;
            mStopping = true;
            worker = std::move(mWorker);
            mCv.notify_all();
        }
        // No pump/power/callback mutex is held while joining.
        if (worker.joinable()) worker.join();
    }

private:
    void run() {
        std::unique_lock<std::mutex> lock(mMutex);
        while (!mStopping) {
            mCv.wait(lock, [this]() { return mStopping || (mEnabled && mDisplayActive); });
            if (mStopping) break;
            const uint64_t generation = mGeneration;
            const auto deadline = std::chrono::steady_clock::now() + mPeriod;
            lock.unlock();
            // A callback already dispatched can finish after a disable/OFF;
            // no lock is held across Binder or client callback code.
            mTick();
            lock.lock();
            mCv.wait_until(lock, deadline, [this, generation]() {
                return mStopping || mGeneration != generation;
            });
        }
    }
    const std::chrono::nanoseconds mPeriod;
    const std::function<void()> mTick;
    std::mutex mMutex;
    std::condition_variable mCv;
    bool mEnabled = false;
    bool mDisplayActive = true;
    bool mStopping = false;
    uint64_t mGeneration = 0;
    std::thread mWorker;
};
// END GW_A319_HOST_TESTABLE_VSYNC

// BEGIN GW_V045_HOST_TESTABLE_CPU_PROFILE
struct CpuProfilePaths {
    std::string policy4ScalingMax = "/sys/devices/system/cpu/cpufreq/policy4/scaling_max_freq";
    std::string policy4CpuinfoMax = "/sys/devices/system/cpu/cpufreq/policy4/cpuinfo_max_freq";
    std::string policy4CpuinfoMin = "/sys/devices/system/cpu/cpufreq/policy4/cpuinfo_min_freq";
    std::string policy0ScalingMax = "/sys/devices/system/cpu/cpufreq/policy0/scaling_max_freq";
    std::string policy0CpuinfoMax = "/sys/devices/system/cpu/cpufreq/policy0/cpuinfo_max_freq";
    std::string policy0CpuinfoMin = "/sys/devices/system/cpu/cpufreq/policy0/cpuinfo_min_freq";
    std::string policy0RelatedCpus = "/sys/devices/system/cpu/cpufreq/policy0/related_cpus";
    std::string cpuPresent = "/sys/devices/system/cpu/present";
    std::string topAppCpus = "/dev/cpuset/top-app/cpus";
    std::string foregroundCpus = "/dev/cpuset/foreground/cpus";
    std::string baselineCache = "/dev/.oww251_cpu_baseline";
};

struct CpuProfileBaseline {
    std::string policy4ActiveMax;
    std::string policy4IdleMin;
    std::string policy0ActiveMax;
    std::string policy0ScreenOffCap;
    std::string topAppCpus;
    std::string foregroundCpus;
    std::string screenOffCpus;
    bool valid() const {
        return !policy4ActiveMax.empty() && !policy4IdleMin.empty() &&
               !topAppCpus.empty() && !foregroundCpus.empty() && !screenOffCpus.empty();
    }
    bool policy0Managed() const {
        return !policy0ActiveMax.empty() && !policy0ScreenOffCap.empty();
    }
};

struct CpuNodeState {
    std::string requested;
    std::string actual;
    bool known = false;

    bool pending() const { return !known || requested != actual; }
};

struct CpuProfileApplyResult {
    bool ok = false;
    bool skippedNoOp = false;
    bool rolledBack = false;
    bool rollbackOk = true;
    std::string failedPath;
    std::string wantedVal;
    std::string readbackVal;
    int errNo = 0;
};

class CpuPowerProfileController {
public:
    // Full Exynos W1000 Cortex-A78 interactive ceiling (1600 MHz); kernel TMU thermal_zone
    // handles active thermal throttling on demand while screen-off still clamps to cpuinfo_min.
    static constexpr long long kDefaultInteractivePolicy4CapKhz = 1600000LL;
    // Verified SM-L705F Exynos W1000 policy0 OPP (208..1500 MHz, scaling_min 676 MHz): capping
    // LITTLE cluster to 1014 MHz while screen is OFF eliminates high-voltage 1105-1500 MHz wake
    // spikes and cuts SoC/PCB charging heat while preserving ample headroom for BT/OAF/audio.
    static constexpr long long kDefaultScreenOffPolicy0CapKhz = 1014000LL;

    explicit CpuPowerProfileController(CpuProfilePaths paths = CpuProfilePaths{})
        : mPaths(std::move(paths)) {}

    static bool readToken(const std::string& path, std::string* out) {
        std::ifstream ifs(path);
        if (!ifs) return false;
        std::string line;
        if (!std::getline(ifs, line)) return false;
        while (!line.empty() && (line.back() == '\n' || line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) {
            line.pop_back();
        }
        size_t first = 0;
        while (first < line.size() && (line[first] == ' ' || line[first] == '\t')) ++first;
        if (first >= line.size()) return false;
        *out = line.substr(first);
        return true;
    }

    static bool parsePositiveLL(const std::string& s, long long* out) {
        if (s.empty()) return false;
        errno = 0;
        char* end = nullptr;
        const long long v = std::strtoll(s.c_str(), &end, 10);
        if (errno != 0 || end == s.c_str() || *end != '\0' || v <= 0) return false;
        *out = v;
        return true;
    }

    // Converts space-separated cpufreq related_cpus (e.g. "0 1 2 3") to cpuset mask ("0-3").
    static std::string formatCpuListToMask(const std::string& raw) {
        std::vector<int> cpus;
        const char* p = raw.c_str();
        while (*p) {
            while (*p == ' ' || *p == '\t' || *p == ',' || *p == '\n' || *p == '\r') ++p;
            if (!*p) break;
            char* end = nullptr;
            long v = std::strtol(p, &end, 10);
            if (end == p) break;
            if (*end == '-') {
                char* end2 = nullptr;
                long v2 = std::strtol(end + 1, &end2, 10);
                if (end2 > end + 1 && v2 >= v && v >= 0 && v2 < 128) {
                    for (long c = v; c <= v2; ++c) cpus.push_back(static_cast<int>(c));
                }
                p = end2;
            } else {
                if (v >= 0 && v < 128) cpus.push_back(static_cast<int>(v));
                p = end;
            }
        }
        if (cpus.empty()) return std::string();
        std::sort(cpus.begin(), cpus.end());
        cpus.erase(std::unique(cpus.begin(), cpus.end()), cpus.end());
        std::string out;
        size_t i = 0;
        while (i < cpus.size()) {
            size_t j = i;
            while (j + 1 < cpus.size() && cpus[j + 1] == cpus[j] + 1) ++j;
            if (!out.empty()) out.push_back(',');
            out += std::to_string(cpus[i]);
            if (j > i) {
                out.push_back('-');
                out += std::to_string(cpus[j]);
            }
            i = j + 1;
        }
        return out;
    }

    static bool isKernelVirtualPath(const std::string& path) {
        return path.rfind("/sys/", 0) == 0 || path.rfind("/dev/cpuset/", 0) == 0 || path.rfind("/proc/", 0) == 0;
    }

    static bool valuesEquivalent(const std::string& want, const std::string& got) {
        long long wantNum = 0, gotNum = 0;
        if (parsePositiveLL(want, &wantNum) && parsePositiveLL(got, &gotNum)) {
            return wantNum == gotNum;
        }
        const std::string wantMask = formatCpuListToMask(want);
        const std::string gotMask = formatCpuListToMask(got);
        if (!wantMask.empty() && !gotMask.empty()) {
            return wantMask == gotMask;
        }
        return got == want;
    }

    static bool writeAndVerify(const std::string& path, const std::string& val,
                               std::string* readbackOut, int* errOut) {
        if (readbackOut) readbackOut->clear();
        if (errOut) *errOut = 0;
        int flags = O_WRONLY | O_CLOEXEC;
        if (!isKernelVirtualPath(path)) {
            flags |= O_TRUNC;
        }
        const int fd = open(path.c_str(), flags);
        if (fd < 0) {
            if (errOut) *errOut = errno;
            return false;
        }
        const std::string payload = val + "\n";
        size_t off = 0;
        while (off < payload.size()) {
            const ssize_t n = write(fd, payload.data() + off, payload.size() - off);
            if (n < 0) {
                if (errno == EINTR) continue;
                const int savedErr = errno;
                close(fd);
                if (errOut) *errOut = savedErr;
                return false;
            }
            off += static_cast<size_t>(n);
        }
        if (close(fd) != 0) {
            if (errOut) *errOut = errno;
            return false;
        }
        std::string rb;
        if (!readToken(path, &rb)) {
            if (errOut) *errOut = EIO;
            return false;
        }
        if (readbackOut) *readbackOut = rb;
        // Compare normalized frequency or CPU mask so formatting differences never false-fail,
        // while real kernel clamping or permission rejection is caught deterministically.
        if (!valuesEquivalent(val, rb)) {
            if (errOut) *errOut = ERANGE;
            return false;
        }
        return true;
    }

    using WriteVerifyHook = bool (*)(const std::string& path, const std::string& val,
                                     std::string* readbackOut, int* errOut, void* ctx);

    void setWriteVerifyHookForTest(WriteVerifyHook hook, void* ctx = nullptr) {
        mWriteVerifyHook = hook;
        mWriteVerifyHookCtx = ctx;
    }

    bool isPolicy0PathEnabled() const {
        if (mPaths.policy0ScalingMax.empty()) return false;
        static constexpr const char* kDefaultP4 = "/sys/devices/system/cpu/cpufreq/policy4/scaling_max_freq";
        static constexpr const char* kDefaultP0 = "/sys/devices/system/cpu/cpufreq/policy0/scaling_max_freq";
        // If caller redirected policy4 to a mock temp dir but left policy0 at the default
        // host sysfs path, do not touch the host kernel's real policy0 node.
        if (mPaths.policy4ScalingMax != kDefaultP4 && mPaths.policy0ScalingMax == kDefaultP0) {
            return false;
        }
        std::string probe;
        return readToken(mPaths.policy0ScalingMax, &probe);
    }

    bool loadPersistedBaseline() {
        std::ifstream ifs(mPaths.baselineCache);
        if (!ifs) return false;
        CpuProfileBaseline b{};
        std::string line;
        while (std::getline(ifs, line)) {
            while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
            const size_t eq = line.find('=');
            if (eq == std::string::npos || eq == 0) continue;
            const std::string k = line.substr(0, eq);
            const std::string v = line.substr(eq + 1);
            if (k == "policy4_active_max") b.policy4ActiveMax = v;
            else if (k == "policy4_idle_min") b.policy4IdleMin = v;
            else if (k == "policy0_active_max") b.policy0ActiveMax = v;
            else if (k == "policy0_screen_off_cap") b.policy0ScreenOffCap = v;
            else if (k == "top_app_cpus") b.topAppCpus = v;
            else if (k == "foreground_cpus") b.foregroundCpus = v;
            else if (k == "screen_off_cpus") b.screenOffCpus = v;
        }
        long long actKhz = 0, minKhz = 0;
        if (!b.valid() || !parsePositiveLL(b.policy4ActiveMax, &actKhz) ||
            !parsePositiveLL(b.policy4IdleMin, &minKhz) || actKhz <= minKhz) {
            return false;
        }
        if (b.policy0Managed()) {
            long long p0Act = 0, p0Cap = 0;
            long long p0HwMin = 0, p0HwMax = 0;
            std::string tok;
            if (readToken(mPaths.policy0CpuinfoMin, &tok)) (void)parsePositiveLL(tok, &p0HwMin);
            if (readToken(mPaths.policy0CpuinfoMax, &tok)) (void)parsePositiveLL(tok, &p0HwMax);
            if (!parsePositiveLL(b.policy0ActiveMax, &p0Act) ||
                !parsePositiveLL(b.policy0ScreenOffCap, &p0Cap) || p0Act <= p0Cap) {
                b.policy0ActiveMax.clear();
                b.policy0ScreenOffCap.clear();
            } else {
                if (p0HwMax > 0 && p0Act > p0HwMax) p0Act = p0HwMax;
                if (p0HwMin > 0 && p0Cap < p0HwMin) p0Cap = p0HwMin;
                if (p0Act <= p0Cap) {
                    b.policy0ActiveMax.clear();
                    b.policy0ScreenOffCap.clear();
                } else {
                    b.policy0ActiveMax = std::to_string(p0Act);
                    b.policy0ScreenOffCap = std::to_string(p0Cap);
                }
            }
        }
        mBaseline = std::move(b);
        return true;
    }

    void persistBaseline() const {
        if (mPaths.baselineCache.empty() || !mBaseline.valid()) return;
        const std::string tmpPath = mPaths.baselineCache + ".tmp";
        {
            std::ofstream ofs(tmpPath, std::ios::out | std::ios::trunc);
            if (!ofs) return;
            ofs << "policy4_active_max=" << mBaseline.policy4ActiveMax << "\n"
                << "policy4_idle_min=" << mBaseline.policy4IdleMin << "\n"
                << "top_app_cpus=" << mBaseline.topAppCpus << "\n"
                << "foreground_cpus=" << mBaseline.foregroundCpus << "\n"
                << "screen_off_cpus=" << mBaseline.screenOffCpus << "\n";
            if (mBaseline.policy0Managed()) {
                ofs << "policy0_active_max=" << mBaseline.policy0ActiveMax << "\n"
                    << "policy0_screen_off_cap=" << mBaseline.policy0ScreenOffCap << "\n";
            }
            ofs.flush();
            if (!ofs.good()) return;
        }
        (void)rename(tmpPath.c_str(), mPaths.baselineCache.c_str());
    }

    void initPolicy0BaselineIfAvailable() {
        if (mBaseline.policy0Managed() || !isPolicy0PathEnabled()) return;
        long long p0MinKhz = 0;
        std::string p0MinStr;
        if (readToken(mPaths.policy0CpuinfoMin, &p0MinStr)) {
            (void)parsePositiveLL(p0MinStr, &p0MinKhz);
        }
        long long p0HwMaxKhz = 0;
        std::string p0HwMaxStr;
        if (readToken(mPaths.policy0CpuinfoMax, &p0HwMaxStr)) {
            (void)parsePositiveLL(p0HwMaxStr, &p0HwMaxKhz);
        }
        long long p0CurMaxKhz = 0;
        std::string p0CurMaxStr;
        const bool hasCur = readToken(mPaths.policy0ScalingMax, &p0CurMaxStr) &&
                            parsePositiveLL(p0CurMaxStr, &p0CurMaxKhz);
        // Never latch our own screen-off cap (== kDefaultScreenOffPolicy0CapKhz) as active baseline
        // if Composer restarted while screen was OFF without cache, while preserving any lower
        // externally-imposed limit (< kDefaultScreenOffPolicy0CapKhz) untouched.
        long long p0ActiveKhz = 0;
        if (hasCur && p0CurMaxKhz > kDefaultScreenOffPolicy0CapKhz) {
            p0ActiveKhz = p0CurMaxKhz;
        } else if (hasCur && p0CurMaxKhz == kDefaultScreenOffPolicy0CapKhz &&
                   p0HwMaxKhz > kDefaultScreenOffPolicy0CapKhz) {
            p0ActiveKhz = p0HwMaxKhz;
        } else if (!hasCur && p0HwMaxKhz > kDefaultScreenOffPolicy0CapKhz) {
            p0ActiveKhz = p0HwMaxKhz;
        } else {
            return;  // Externally capped below screen-off cap or cluster max <= cap; leave untouched.
        }
        long long p0CapKhz = kDefaultScreenOffPolicy0CapKhz;
        if (p0MinKhz > 0 && p0CapKhz < p0MinKhz) p0CapKhz = p0MinKhz;
        if (p0ActiveKhz <= p0CapKhz) return;
        mBaseline.policy0ActiveMax = std::to_string(p0ActiveKhz);
        mBaseline.policy0ScreenOffCap = std::to_string(p0CapKhz);
    }

    void ensureBaselineInitialized() {
        if (mBaseline.valid()) {
            if (!mBaseline.policy0Managed() && isPolicy0PathEnabled()) {
                initPolicy0BaselineIfAvailable();
                if (mBaseline.policy0Managed()) persistBaseline();
            }
            return;
        }
        if (loadPersistedBaseline()) {
            if (!mBaseline.policy0Managed() && isPolicy0PathEnabled()) {
                initPolicy0BaselineIfAvailable();
                if (mBaseline.policy0Managed()) persistBaseline();
            }
            return;
        }

        std::string idleMinStr;
        if (!readToken(mPaths.policy4CpuinfoMin, &idleMinStr)) {
            idleMinStr = "400000";
        }
        long long idleMinKhz = 400000LL;
        (void)parsePositiveLL(idleMinStr, &idleMinKhz);

        std::string hwMaxStr;
        long long hwMaxKhz = kDefaultInteractivePolicy4CapKhz;
        if (readToken(mPaths.policy4CpuinfoMax, &hwMaxStr)) {
            (void)parsePositiveLL(hwMaxStr, &hwMaxKhz);
        }

        // Never latch an already-clamped scaling_max_freq (<= cpuinfo_min_freq) as the active baseline
        // if Composer restarted while screen was OFF before the baseline cache file existed.
        std::string curMaxStr;
        long long curMaxKhz = 0;
        std::string chosenActiveMax;
        if (readToken(mPaths.policy4ScalingMax, &curMaxStr) &&
            parsePositiveLL(curMaxStr, &curMaxKhz) && curMaxKhz > idleMinKhz) {
            chosenActiveMax = std::to_string(curMaxKhz);
        } else {
            const long long safeCap = (hwMaxKhz > idleMinKhz)
                ? std::min<long long>(hwMaxKhz, kDefaultInteractivePolicy4CapKhz)
                : kDefaultInteractivePolicy4CapKhz;
            chosenActiveMax = std::to_string(safeCap);
        }

        std::string relatedRaw;
        std::string screenOffMask;
        if (readToken(mPaths.policy0RelatedCpus, &relatedRaw)) {
            screenOffMask = formatCpuListToMask(relatedRaw);
        }
        if (screenOffMask.empty()) {
            screenOffMask = "0-3";
        }

        std::string presentMask;
        std::string presentRaw;
        if (readToken(mPaths.cpuPresent, &presentRaw)) {
            presentMask = formatCpuListToMask(presentRaw);
        }

        auto readOrigCpuset = [&](const std::string& path) -> std::string {
            std::string tok;
            if (readToken(path, &tok)) {
                const std::string norm = formatCpuListToMask(tok);
                const std::string chosen = norm.empty() ? tok : norm;
                // If Composer restarted while clamped to LITTLE cores before baseline persisted,
                // recover the full present CPU range instead of latching the clamped mask.
                if (chosen == screenOffMask && !presentMask.empty() && presentMask != screenOffMask) {
                    return presentMask;
                }
                return chosen;
            }
            return !presentMask.empty() ? presentMask : screenOffMask;
        };

        mBaseline.policy4ActiveMax = chosenActiveMax;
        mBaseline.policy4IdleMin = std::to_string(idleMinKhz);
        mBaseline.screenOffCpus = screenOffMask;
        mBaseline.topAppCpus = readOrigCpuset(mPaths.topAppCpus);
        mBaseline.foregroundCpus = readOrigCpuset(mPaths.foregroundCpus);
        initPolicy0BaselineIfAvailable();
        persistBaseline();
    }

    bool anyNodePending() const {
        if (mBaseline.policy0Managed() && mPolicy0MaxState.pending()) return true;
        return mPolicy4MaxState.pending() || mTopAppState.pending() || mForegroundState.pending();
    }

    CpuProfileApplyResult apply(bool displayOn) {
        CpuProfileApplyResult res{};
        const int want = displayOn ? 1 : 0;
        if (mLastAppliedDisplayOn == want && !anyNodePending()) {
            res.ok = true;
            res.skippedNoOp = true;
            return res;
        }
        ensureBaselineInitialized();

        // Update requested targets upfront (clearly separated from `actual`).
        mPolicy4MaxState.requested = displayOn ? mBaseline.policy4ActiveMax : mBaseline.policy4IdleMin;
        if (mBaseline.policy0Managed()) {
            mPolicy0MaxState.requested = displayOn ? mBaseline.policy0ActiveMax : mBaseline.policy0ScreenOffCap;
        }
        mTopAppState.requested = displayOn ? mBaseline.topAppCpus : mBaseline.screenOffCpus;
        mForegroundState.requested = displayOn ? mBaseline.foregroundCpus : mBaseline.screenOffCpus;

        struct AppliedStep {
            std::string path;
            std::string prevVal;
            CpuNodeState* state;
        };
        std::vector<AppliedStep> doneSteps;
        doneSteps.reserve(4);

        auto doWriteVerify = [&](const std::string& path, const std::string& val,
                                 std::string* readbackOut, int* errOut) -> bool {
            if (mWriteVerifyHook) {
                return mWriteVerifyHook(path, val, readbackOut, errOut, mWriteVerifyHookCtx);
            }
            return writeAndVerify(path, val, readbackOut, errOut);
        };

        auto rollbackOnFailure = [&](const AppliedStep& failedStep) {
            // Invalidate cached state immediately so the next screen-on / retry NEVER skips!
            mLastAppliedDisplayOn = -1;

            // Include the currently failing node in rollback too: if write() mutated disk
            // before readback failed (e.g., EIO/ERANGE/clamp), we MUST restore it instead of
            // leaving it stuck at the mutated value while reporting rollbackOk=true!
            std::vector<AppliedStep> allTouched = doneSteps;
            allTouched.push_back(failedStep);

            res.rolledBack = true;
            res.rollbackOk = true;
            for (auto it = allTouched.rbegin(); it != allTouched.rend(); ++it) {
                if (it->prevVal.empty()) {
                    res.rollbackOk = false;
                    it->state->known = false;
                    continue;
                }
                std::string curVal;
                if (readToken(it->path, &curVal) && valuesEquivalent(it->prevVal, curVal)) {
                    it->state->actual = curVal;
                    it->state->known = true;
                    continue;
                }
                std::string rbBack;
                int rbErr = 0;
                if (doWriteVerify(it->path, it->prevVal, &rbBack, &rbErr)) {
                    it->state->actual = rbBack;
                    it->state->known = true;
                } else {
                    res.rollbackOk = false;
                    it->state->actual = rbBack;
                    it->state->known = !rbBack.empty();
                }
            }

            // Mandatory final full-pass re-verification: rollbackOk may be true ONLY when EVERY
            // touched node is positively read back on disk and matches its pre-call value.
            for (const auto& step : allTouched) {
                std::string verifyVal;
                const bool readOk = readToken(step.path, &verifyVal);
                if (!readOk || step.prevVal.empty() || !valuesEquivalent(step.prevVal, verifyVal)) {
                    res.rollbackOk = false;
                    step.state->actual = readOk ? verifyVal : std::string();
                    step.state->known = readOk;
                } else {
                    step.state->actual = verifyVal;
                    step.state->known = true;
                }
            }
        };

        auto fallbackActiveBaselineFor = [&](const CpuNodeState* st) -> std::string {
            if (st == &mPolicy4MaxState) return mBaseline.policy4ActiveMax;
            if (st == &mPolicy0MaxState) return mBaseline.policy0ActiveMax;
            if (st == &mTopAppState) return mBaseline.topAppCpus;
            if (st == &mForegroundState) return mBaseline.foregroundCpus;
            return std::string();
        };

        auto applyStep = [&](const std::string& path, const std::string& val, CpuNodeState* st) -> bool {
            std::string prevVal;
            if (!readToken(path, &prevVal)) {
                if (st->known && !st->actual.empty()) {
                    prevVal = st->actual;
                } else if (!displayOn) {
                    prevVal = fallbackActiveBaselineFor(st);
                }
            }
            std::string rb;
            int err = 0;
            if (!doWriteVerify(path, val, &rb, &err)) {
                res.ok = false;
                res.failedPath = path;
                res.wantedVal = val;
                res.readbackVal = rb;
                res.errNo = err;
                st->actual = rb;
                st->known = !rb.empty();
                rollbackOnFailure({path, prevVal, st});
                return false;
            }
            st->actual = rb;
            st->known = true;
            doneSteps.push_back({path, prevVal, st});
            return true;
        };

        if (displayOn) {
            // Restore critical interactive headroom & original cpusets FIRST BEFORE first frame.
            // Never allow an optional policy0 failure to abort or roll back policy4/cpusets!
            if (!applyStep(mPaths.policy4ScalingMax, mBaseline.policy4ActiveMax, &mPolicy4MaxState)) return res;
            if (!applyStep(mPaths.topAppCpus, mBaseline.topAppCpus, &mTopAppState)) return res;
            if (!applyStep(mPaths.foregroundCpus, mBaseline.foregroundCpus, &mForegroundState)) return res;
            if (mBaseline.policy0Managed()) {
                const std::string restoreTarget =
                    !mPolicy0PreCapVal.empty() ? mPolicy0PreCapVal : mBaseline.policy0ActiveMax;
                std::string curP0;
                long long curP0Khz = 0, capP0Khz = 0;
                const bool haveCur = readToken(mPaths.policy0ScalingMax, &curP0) &&
                                     parsePositiveLL(curP0, &curP0Khz);
                const bool haveCap = parsePositiveLL(mBaseline.policy0ScreenOffCap, &capP0Khz);
                // Restore policy0 ONLY when the live frequency still equals our managed cap
                // (never override a newer external thermal limit lowered or changed during sleep,
                // nor overwrite an unreadable node).
                const bool shouldRestoreP0 = haveCur && haveCap && (curP0Khz == capP0Khz);
                if (shouldRestoreP0) {
                    mPolicy0MaxState.requested = restoreTarget;
                    std::string rb;
                    int err = 0;
                    if (doWriteVerify(mPaths.policy0ScalingMax, restoreTarget, &rb, &err)) {
                        mPolicy0MaxState.actual = rb;
                        mPolicy0MaxState.known = true;
                        mPolicy0CappedByUs = false;
                        mPolicy0PreCapVal.clear();
                    } else {
                        // Preserve restored policy4/top-app/foreground; mark only policy0 pending for retry.
                        mPolicy0MaxState.actual = rb;
                        mPolicy0MaxState.known = !rb.empty();
                        mLastAppliedDisplayOn = -1;
                        res.ok = false;
                        res.failedPath = mPaths.policy0ScalingMax;
                        res.wantedVal = restoreTarget;
                        res.readbackVal = rb;
                        res.errNo = err;
                        return res;
                    }
                } else {
                    mPolicy0MaxState.requested = haveCur ? curP0 : restoreTarget;
                    mPolicy0MaxState.actual = curP0;
                    mPolicy0MaxState.known = haveCur;
                    mPolicy0CappedByUs = false;
                    mPolicy0PreCapVal.clear();
                }
            }
        } else {
            // Screen OFF: confine top-app/foreground to LITTLE cores, clamp big core to cpuinfo_min_freq,
            // and cap LITTLE cluster to 1014 MHz (only when currently above cap) to cut wake spikes.
            if (!applyStep(mPaths.topAppCpus, mBaseline.screenOffCpus, &mTopAppState)) return res;
            if (!applyStep(mPaths.foregroundCpus, mBaseline.screenOffCpus, &mForegroundState)) return res;
            if (!applyStep(mPaths.policy4ScalingMax, mBaseline.policy4IdleMin, &mPolicy4MaxState)) return res;
            if (mBaseline.policy0Managed()) {
                std::string curP0;
                long long curP0Khz = 0, capP0Khz = 0;
                const bool haveCur = readToken(mPaths.policy0ScalingMax, &curP0) &&
                                     parsePositiveLL(curP0, &curP0Khz);
                const bool haveCap = parsePositiveLL(mBaseline.policy0ScreenOffCap, &capP0Khz);
                if (haveCur && haveCap && curP0Khz < capP0Khz) {
                    // Preserve externally-imposed lower limit (e.g. thermal cap 676000) untouched.
                    mPolicy0CappedByUs = false;
                    mPolicy0PreCapVal.clear();
                    mPolicy0MaxState.requested = curP0;
                    mPolicy0MaxState.actual = curP0;
                    mPolicy0MaxState.known = true;
                } else {
                    const std::string prevBeforeCap =
                        (haveCur && (!haveCap || curP0Khz > capP0Khz)) ? curP0 : mBaseline.policy0ActiveMax;
                    if (!applyStep(mPaths.policy0ScalingMax, mBaseline.policy0ScreenOffCap, &mPolicy0MaxState)) return res;
                    mPolicy0CappedByUs = true;
                    mPolicy0PreCapVal = prevBeforeCap;
                }
            }
        }

        // ONLY update cached state after ALL sysfs writes + readbacks succeed!
        mLastAppliedDisplayOn = want;
        res.ok = true;
        return res;
    }

private:
    bool mPolicy0CappedByUs = false;
    std::string mPolicy0PreCapVal;
public:

    int lastAppliedDisplayOn() const { return mLastAppliedDisplayOn; }
    const CpuProfileBaseline& baseline() const { return mBaseline; }
    const CpuNodeState& policy4MaxState() const { return mPolicy4MaxState; }
    const CpuNodeState& policy0MaxState() const { return mPolicy0MaxState; }
    const CpuNodeState& topAppState() const { return mTopAppState; }
    const CpuNodeState& foregroundState() const { return mForegroundState; }

private:
    CpuProfilePaths mPaths;
    CpuProfileBaseline mBaseline;
    CpuNodeState mPolicy4MaxState;
    CpuNodeState mPolicy0MaxState;
    CpuNodeState mTopAppState;
    CpuNodeState mForegroundState;
    int mLastAppliedDisplayOn = -1;
    WriteVerifyHook mWriteVerifyHook = nullptr;
    void* mWriteVerifyHookCtx = nullptr;
};
// END GW_V045_HOST_TESTABLE_CPU_PROFILE

static constexpr Display kPrimaryDisplay = 1;
static constexpr Config kPrimaryConfig = 1;
static constexpr uint32_t kDefaultWidth = 480;
static constexpr uint32_t kDefaultHeight = 480;
static constexpr int32_t kDefaultDpiX1000 = 320000; /* 320 dpi (2.0x exact scale, 240dp on 480x480, matches X3 stock) */
static constexpr int32_t kVsyncPeriodNs = 16666667; /* 60 Hz */

/* Gralloc4 StandardMetadataType::PLANE_LAYOUTS (value 15) binary decoder.
 * Matches AOSP frameworks/native/libs/gralloc/types/Gralloc4.cpp wire format:
 *   MetadataType { string name; int64 value; }
 *   int64 numPlanes
 *   PlaneLayout[0] {
 *     int64 numComponents;
 *     PlaneLayoutComponent[numComponents] {
 *       ExtendableType { string name; int64 value; }
 *       int64 offsetInBits;
 *       int64 sizeInBits;
 *     }
 *     int64 offsetInBytes;
 *     int64 sampleIncrementInBits;
 *     int64 strideInBytes;
 *     int64 widthInSamples;
 *     int64 heightInSamples;
 *     int64 totalSizeInBytes;
 *     int64 horizontalSubsampling;
 *     int64 verticalSubsampling;
 *   }
 */
static constexpr const char* kGralloc4StandardMetadataType =
    "android.hardware.graphics.common.StandardMetadataType";
static constexpr int64_t kStandardMetadataPlaneLayouts = 15;

static bool gralloc4ReadI64(const uint8_t* data, size_t size, size_t* off, int64_t* out) {
    if (*off + sizeof(int64_t) > size) return false;
    std::memcpy(out, data + *off, sizeof(int64_t));
    *off += sizeof(int64_t);
    return true;
}

static bool gralloc4SkipString(const uint8_t* data, size_t size, size_t* off, std::string* out_opt) {
    int64_t len = 0;
    if (!gralloc4ReadI64(data, size, off, &len) || len < 0 || static_cast<uint64_t>(len) > size - *off) {
        return false;
    }
    if (out_opt) {
        out_opt->assign(reinterpret_cast<const char*>(data + *off), static_cast<size_t>(len));
    }
    *off += static_cast<size_t>(len);
    return true;
}

static bool decodePlaneLayoutsFirstStrideBytes(const hidl_vec<uint8_t>& encoded,
                                               uint32_t* out_stride_bytes) {
    if (!out_stride_bytes || encoded.size() == 0) return false;
    const uint8_t* data = encoded.data();
    const size_t size = encoded.size();
    size_t off = 0;

    std::string meta_name;
    int64_t meta_val = 0;
    if (!gralloc4SkipString(data, size, &off, &meta_name) ||
        !gralloc4ReadI64(data, size, &off, &meta_val)) {
        return false;
    }
    if (meta_name != kGralloc4StandardMetadataType || meta_val != kStandardMetadataPlaneLayouts) {
        return false;
    }

    int64_t num_planes = 0;
    if (!gralloc4ReadI64(data, size, &off, &num_planes) || num_planes < 1 || num_planes > 16) {
        return false;
    }

    int64_t num_comps = 0;
    if (!gralloc4ReadI64(data, size, &off, &num_comps) || num_comps < 0 || num_comps > 64) {
        return false;
    }
    for (int64_t c = 0; c < num_comps; c++) {
        int64_t comp_val = 0, off_bits = 0, sz_bits = 0;
        if (!gralloc4SkipString(data, size, &off, nullptr) ||
            !gralloc4ReadI64(data, size, &off, &comp_val) ||
            !gralloc4ReadI64(data, size, &off, &off_bits) ||
            !gralloc4ReadI64(data, size, &off, &sz_bits)) {
            return false;
        }
    }

    int64_t offset_bytes = 0, sample_inc_bits = 0, stride_bytes = 0;
    if (!gralloc4ReadI64(data, size, &off, &offset_bytes) ||
        !gralloc4ReadI64(data, size, &off, &sample_inc_bits) ||
        !gralloc4ReadI64(data, size, &off, &stride_bytes)) {
        return false;
    }
    if (stride_bytes <= 0 || stride_bytes > 65536) {
        return false;
    }
    *out_stride_bytes = static_cast<uint32_t>(stride_bytes);
    return true;
}

/* =========================================================================
 * Exynos DRM / KMS Display Backend (/dev/dri/card0)
 * ========================================================================= */
struct DumbBuffer {
    uint32_t handle = 0;
    uint32_t fb_id = 0;
    uint32_t pitch = 0;
    uint64_t size = 0;
    uint8_t* map = nullptr;
};

struct PrimeFbCache {
    uint32_t gem_handle = 0;
    uint32_t fb_id = 0;
};

class DrmDisplay {
public:
    // Only the explicit --self-test process selects this no-I/O backend.
    explicit DrmDisplay(bool selfTestMock = false) : mSelfTestMock(selfTestMock) {}
    ~DrmDisplay() { shutdown(); }

    bool init() {
        std::lock_guard<std::mutex> lock(mLock);
        if (mSelfTestMock) return false;
        if (mFd >= 0) return true;

        int fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
        if (fd < 0) {
            ALOGE("Failed to open /dev/dri/card0: %s", strerror(errno));
            return false;
        }
        if (drmSetMaster(fd) != 0) {
            ALOGW("drmSetMaster(/dev/dri/card0) warning: %s", strerror(errno));
        }
        drmSetClientCap(fd, DRM_CLIENT_CAP_UNIVERSAL_PLANES, 1);
        mAtomicSupported = (drmSetClientCap(fd, DRM_CLIENT_CAP_ATOMIC, 1) == 0);

        drmModeRes* res = drmModeGetResources(fd);
        if (!res) {
            ALOGE("drmModeGetResources failed");
            close(fd);
            return false;
        }

        drmModeConnector* conn = nullptr;
        for (int i = 0; i < res->count_connectors; i++) {
            drmModeConnector* c = drmModeGetConnector(fd, res->connectors[i]);
            if (!c) continue;
            /* Skip writeback connectors (SM-L705F enables CONFIG_DRM_SAMSUNG_WB=y, type 18). */
            if (c->connector_type == DRM_MODE_CONNECTOR_WRITEBACK) {
                drmModeFreeConnector(c);
                continue;
            }
            if (c->connection == DRM_MODE_CONNECTED && c->count_modes > 0) {
                if (c->connector_type == DRM_MODE_CONNECTOR_DSI) {
                    if (conn) drmModeFreeConnector(conn);
                    conn = c;
                    break;
                }
                if (!conn) {
                    conn = c;
                    continue;
                }
            }
            drmModeFreeConnector(c);
        }
        if (!conn) {
            ALOGE("No connected non-writeback DRM connector found on /dev/dri/card0");
            drmModeFreeResources(res);
            close(fd);
            return false;
        }
        mFd = fd;

        mConnectorId = conn->connector_id;
        uint32_t conn_type = conn->connector_type;
        /* Pick preferred mode or first mode (480x480 on SM-L705F) */
        mMode = conn->modes[0];
        for (int i = 0; i < conn->count_modes; i++) {
            if (conn->modes[i].type & DRM_MODE_TYPE_PREFERRED) {
                mMode = conn->modes[i];
                break;
            }
        }
        mWidth = mMode.hdisplay ? mMode.hdisplay : kDefaultWidth;
        mHeight = mMode.vdisplay ? mMode.vdisplay : kDefaultHeight;
        if (mMode.vrefresh > 0) {
            mVsyncPeriodNs = static_cast<int32_t>(1000000000LL / mMode.vrefresh);
        }

        /* Find CRTC */
        if (conn->encoder_id) {
            drmModeEncoder* enc = drmModeGetEncoder(mFd, conn->encoder_id);
            if (enc) {
                mCrtcId = enc->crtc_id;
                drmModeFreeEncoder(enc);
            }
        }
        if (!mCrtcId && res->count_crtcs > 0) {
            mCrtcId = res->crtcs[0];
        }
        for (int i = 0; i < res->count_crtcs; i++) {
            if (res->crtcs[i] == mCrtcId) {
                mCrtcIndex = static_cast<uint32_t>(i);
                break;
            }
        }

        drmModeFreeConnector(conn);
        drmModeFreeResources(res);

        /* Find primary plane + supported DRM fourcc + atomic property IDs */
        if (mAtomicSupported) {
            discoverAtomicProperties();
        }

        /* Allocate 2 linear dumb buffers for guaranteed fallback & diagnostic scanout */
        for (int i = 0; i < 2; i++) {
            if (!createDumbBuffer(&mDumb[i], mWidth, mHeight)) {
                ALOGW("Dumb buffer %d allocation failed", i);
            }
        }

        setBacklight(180);
        ALOGI("Exynos DRM initialized: %ux%u @ %d ns (conn=%u type=%u crtc=%u plane=%u fmt=0x%08x swapRB=%d atomic=%d)",
              mWidth, mHeight, mVsyncPeriodNs, mConnectorId, conn_type, mCrtcId, mPrimaryPlaneId,
              mPlaneFormat, mSwapRB ? 1 : 0, mAtomicSupported ? 1 : 0);
        return true;
    }

    void shutdown() {
        std::lock_guard<std::mutex> lock(mLock);
        if (mPowerHalBinder) {
            AIBinder_decStrong(mPowerHalBinder);
            mPowerHalBinder = nullptr;
            mPowerHalLastInteractive = -1;
        }
        if (mFd < 0) return;
        if (mPrevPrime.fb_id) {
            drmModeRmFB(mFd, mPrevPrime.fb_id);
            mPrevPrime.fb_id = 0;
        }
        if (mPrevPrime.gem_handle) {
            struct drm_gem_close gc{};
            gc.handle = mPrevPrime.gem_handle;
            drmIoctl(mFd, DRM_IOCTL_GEM_CLOSE, &gc);
            mPrevPrime.gem_handle = 0;
        }
        for (int i = 0; i < 2; i++) {
            destroyDumbBuffer(&mDumb[i]);
        }
        if (mModeBlobId) {
            drmModeDestroyPropertyBlob(mFd, mModeBlobId);
            mModeBlobId = 0;
        }
        close(mFd);
        mFd = -1;
        mPowerOffConfirmed = false;
    }

    int fd() const {
        std::lock_guard<std::mutex> lock(mLock);
        return mFd;
    }
    uint32_t width() const { return mWidth; }
    uint32_t height() const { return mHeight; }
    int32_t vsyncPeriodNs() const { return mVsyncPeriodNs; }
    // Logical OFF request: actual DRM transition acknowledgement is separate.
    bool isDisplayOff() const { return mDisplayOff.load(std::memory_order_acquire); }

    int readBacklight() const {
        if (mSelfTestMock) return mMockBacklight;
        static const char* kPaths[] = {
            "/sys/class/backlight/panel/brightness",
            "/sys/class/backlight/panel0-backlight/brightness",
        };
        for (const char* p : kPaths) {
            std::ifstream ifs(p);
            if (ifs) {
                int val = -1;
                if (ifs >> val) return val;
            }
        }
        return -1;
    }

    void setBacklight(int level) {
        if (mSelfTestMock) { mMockBacklight = level; return; }
        static const char* kPaths[] = {
            "/sys/class/backlight/panel/brightness",
            "/sys/class/backlight/panel0-backlight/brightness",
        };
        for (const char* p : kPaths) {
            std::ofstream ofs(p);
            if (ofs) {
                ofs << level;
                return;
            }
        }
    }

    int readMaxBacklight() const {
        if (mSelfTestMock) return 599;
        if (mCachedMaxBacklight > 0) return mCachedMaxBacklight;
        static const char* kMaxPaths[] = {
            "/sys/class/backlight/panel/max_brightness",
            "/sys/class/backlight/panel0-backlight/max_brightness",
        };
        for (const char* p : kMaxPaths) {
            std::ifstream ifs(p);
            if (ifs) {
                int val = 0;
                if (ifs >> val && val > 0) {
                    mCachedMaxBacklight = val;
                    return val;
                }
            }
        }
        return 599; /* SM-L705F SDC_408034 default max_brightness */
    }

    int lastBrightnessLevel() const {
        std::lock_guard<std::mutex> lock(mLock);
        return mBacklightTargets.normal;
    }

    /* Map SurfaceFlinger / LightsService float brightness ([-1.0f] = off, [0.0f..1.0f] = level)
     * to SM-L705F /sys/class/backlight/panel/brightness (0..599). Uses a smooth perceptual
     * gamma curve (pow(b, 1.35)) so indoor low/mid levels remain finely adjustable while
     * 1.0 reaches full outdoor HBM brightness. */
    int setDisplayBrightnessFloat(float brightness) {
        std::lock_guard<std::mutex> lock(mLock);
        if (std::isnan(brightness)) {
            return -1;
        }
        int level = 0;
        if (brightness < 0.0f || brightness == 0.0f) {
            level = 0;
        } else {
            const float clamped = std::min(1.0f, std::max(0.0f, brightness));
            const int maxBl = readMaxBacklight();
            const double scaled = std::pow(static_cast<double>(clamped), 1.35) * static_cast<double>(maxBl);
            level = std::max(1, std::min(maxBl, static_cast<int>(std::lround(scaled))));
        }
        const bool offRequested = mDisplayOff.load(std::memory_order_acquire);
        mBacklightTargets.brightnessRequest(level, offRequested);
        if (!offRequested) setBacklight(level);
        return level;
    }

    void setBlPower(int blank) {
        if (mSelfTestMock) return;
        static const char* kPaths[] = {
            "/sys/class/backlight/panel/bl_power",
            "/sys/class/backlight/panel0-backlight/bl_power",
        };
        for (const char* p : kPaths) {
            std::ofstream ofs(p);
            if (ofs) {
                ofs << blank;
                return;
            }
        }
    }

    bool sendSamsungPowerModeLocked(AIBinder* binder, int32_t mode, bool enabled) {
        if (!binder) return false;
        AParcel* in = nullptr;
        AParcel* out = nullptr;
        if (AIBinder_prepareTransaction(binder, &in) != STATUS_OK || !in) return false;
        if (AParcel_writeInt32(in, mode) != STATUS_OK ||
            AParcel_writeBool(in, enabled) != STATUS_OK) {
            AParcel_delete(in);
            return false;
        }
        static constexpr transaction_code_t kTxPowerSetMode = FIRST_CALL_TRANSACTION + 0;
        static constexpr binder_flags_t kPowerFlagOneway = 0x01;
        const binder_status_t st = AIBinder_transact(binder, kTxPowerSetMode, &in, &out, kPowerFlagOneway);
        if (out) AParcel_delete(out);
        if (st != STATUS_OK) {
            ALOGW("Power HAL setMode(mode=%d, enabled=%d) failed: status=%d",
                  mode, enabled ? 1 : 0, static_cast<int>(st));
            return false;
        }
        return true;
    }

    void notifySamsungPowerHalInteractiveLocked(bool interactive) {
        if (mSelfTestMock) return;
        const int want = interactive ? 1 : 0;
        if (mPowerHalLastInteractive == want) return;
        if (!mPowerHalBinder || !AIBinder_isAlive(mPowerHalBinder)) {
            if (mPowerHalBinder) {
                AIBinder_decStrong(mPowerHalBinder);
                mPowerHalBinder = nullptr;
            }
            AIBinder* b = AServiceManager_checkService("android.hardware.power.IPower/default");
            if (!b) return;
            static AIBinder_Class* powerCls = AIBinder_Class_define(
                "android.hardware.power.IPower",
                [](void* a) -> void* { return a; },
                [](void*) {},
                [](AIBinder*, transaction_code_t, const AParcel*, AParcel*) -> binder_status_t {
                    return STATUS_UNKNOWN_TRANSACTION;
                });
            if (powerCls) AIBinder_associateClass(b, powerCls);
            mPowerHalBinder = b;
        }
        /* android.hardware.power.Mode enum (AIDL V1..V5):
         *   LOW_POWER = 1, INTERACTIVE = 7, DISPLAY_INACTIVE = 9. */
        static constexpr int32_t kPowerModeLowPower = 1;
        static constexpr int32_t kPowerModeInteractive = 7;
        static constexpr int32_t kPowerModeDisplayInactive = 9;
        const bool ok1 = sendSamsungPowerModeLocked(mPowerHalBinder, kPowerModeInteractive, interactive);
        const bool ok2 = sendSamsungPowerModeLocked(mPowerHalBinder, kPowerModeDisplayInactive, !interactive);
        const bool ok3 = sendSamsungPowerModeLocked(mPowerHalBinder, kPowerModeLowPower, !interactive);
        if (ok1 && ok2 && ok3) {
            mPowerHalLastInteractive = want;
        } else {
            // Do not cache partial/failed Power HAL state; drop stale binder so next transition reconnects.
            mPowerHalLastInteractive = -1;
            if (mPowerHalBinder) {
                AIBinder_decStrong(mPowerHalBinder);
                mPowerHalBinder = nullptr;
            }
        }
    }

    void applyScreenOffCpuProfileLocked(bool displayOn) {
        if (mSelfTestMock) return;
        const CpuProfileApplyResult res = mCpuProfile.apply(displayOn);
        if (!res.ok) {
            ALOGW("CPU power profile (displayOn=%d) write failed: path=%s want=%s readback=%s errno=%d (%s) rolledBack=%d rollbackOk=%d",
                  displayOn ? 1 : 0, res.failedPath.c_str(), res.wantedVal.c_str(),
                  res.readbackVal.c_str(), res.errNo, strerror(res.errNo),
                  res.rolledBack ? 1 : 0, res.rollbackOk ? 1 : 0);
        }
    }

    // Kept separate from power side effects: reasserting OFF may need only the marker.
    void ensureDisplayGuardLocked(bool displayOn) {
        if (mSelfTestMock) return;
        const int want = displayOn ? 1 : 0;
        if (mLastWrittenDisplayState != want) {
            bool guardOk = false;
            {
                /* Open without O_TRUNC so inotify watchers never observe an empty intermediate
                 * file between truncation and write; overwrite fixed 2-byte state at offset 0. */
                int gfd = -1;
                do {
                    gfd = open("/dev/.oww251_display_off",
                               O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0644);
                } while (gfd < 0 && errno == EINTR);
                if (gfd >= 0) {
                    bool modeOk = true;
                    struct stat st{};
                    if (fstat(gfd, &st) != 0 || (st.st_mode & 0777) != 0644) {
                        int crc = -1;
                        do {
                            crc = fchmod(gfd, 0644);
                        } while (crc < 0 && errno == EINTR);
                        if (crc != 0) {
                            modeOk = false;
                            ALOGW("fchmod(/dev/.oww251_display_off, 0644) failed errno=%d (%s)",
                                  errno, strerror(errno));
                        }
                    }
                    const char val[2] = {displayOn ? '0' : '1', '\n'};
                    size_t written = 0;
                    bool writeOk = true;
                    while (written < sizeof(val)) {
                        const ssize_t wn = pwrite(gfd, val + written, sizeof(val) - written,
                                                  static_cast<off_t>(written));
                        if (wn > 0) {
                            written += static_cast<size_t>(wn);
                        } else if (wn < 0 && errno == EINTR) {
                            continue;
                        } else {
                            writeOk = false;
                            ALOGW("pwrite(/dev/.oww251_display_off) failed errno=%d (%s)",
                                  errno, strerror(errno));
                            break;
                        }
                    }
                    guardOk = modeOk && writeOk;
                    close(gfd);
                } else {
                    ALOGW("open(/dev/.oww251_display_off) failed errno=%d (%s)",
                          errno, strerror(errno));
                }
            }

            if (guardOk) {
                mLastWrittenDisplayState = want;
            } else {
                /* Invalidate cached state on any partial/permission failure so the next
                 * power transition (even back to the previous state) always rewrites and heals. */
                mLastWrittenDisplayState = -1;
            }
        }
    }

    void writeDisplayStateSideEffects(bool displayOn) {
        if (mSelfTestMock) return;
        if (mLastWrittenDisplayState != (displayOn ? 1 : 0)) {
            std::ofstream lcd("/sys/class/power_supply/battery/lcd");
            if (lcd) lcd << (displayOn ? "1" : "0");
        }
        ensureDisplayGuardLocked(displayOn);
        /* Do NOT write /sys/class/sec/tsp/input/enabled here: Samsung exynos-drm's
         * kernel panel notifier already suspends/resumes ZTM730 on CRTC blank/unblank,
         * and a second userspace write triggers a duplicate 100ms baseline reset right
         * as the user's finger hits the screen on wake. */
        applyScreenOffCpuProfileLocked(displayOn);
        notifySamsungPowerHalInteractiveLocked(displayOn);
    }

    /* Power off Samsung Exynos AMOLED panel via DRM atomic modeset (matches SM-L705F
     * ExynosDisplayDrmInterface::setPowerMode(OFF): backlight=0 -> disable primary plane +
     * CRTC ACTIVE=0 -> connector DPMS=OFF so exynos-drmdsim runs pm_relax and releases
     * 138d0000.drmdsim wakeup source for true AP deep sleep).
     * On SDC_408034, brightness=0 only dims to 5 nits (minimum nit floor in brightness_table)
     * and leaves the OLED scanning the last frame like AOD unless CRTC is powered down.
     * IMPORTANT: never write backlight brightness AFTER ACTIVE=0 — doing so re-invokes
     * panel_bl_set_brightness(0) ~0.6ms after decon pm_relax and pins drmdsim awake! */
    bool setPowerOff() {
        std::lock_guard<std::mutex> lock(mLock);
        const bool alreadyRequested = mDisplayOff.exchange(true, std::memory_order_acq_rel);
        if (!mSelfTestMock && mFd < 0) {
            writeDisplayStateSideEffects(false);
            mPowerOffConfirmed = false;
            ALOGW("Display OFF unavailable: no DRM fd");
            return false;
        }
        if (alreadyRequested && mPowerOffConfirmed) {
            ensureDisplayGuardLocked(false);
            return true;
        }
        writeDisplayStateSideEffects(false);
        if (!alreadyRequested && !mBacklightTargets.dozing) {
            const int curBl = readBacklight();
            if (curBl > 0 && mBacklightTargets.active > 0) mBacklightTargets.normal = curBl;
        }
        mModesetDone = false;
        // A pure-black fallback commit must never trigger a wake restore.
        mRestoreBacklightAfterModeset = false;

        // Simulated acknowledgement is explicit, process-local, and never a
        // fallback for real missing/failed DRM or a registered HIDL service.
        if (mSelfTestMock) {
            setBacklight(0);
            mPowerOffConfirmed = true;
            return true;
        }

        /* Dim backlight BEFORE DRM atomic disable so panel_bl_set_brightness(0)
         * executes while decon/dsim is still active rather than waking dsim after pm_relax. */
        setBacklight(0);

        bool atomicOff = false;
        bool crtcOff = false;
        if (mFd >= 0) {
            if (mAtomicSupported && mCrtcId && mPropCrtcActive) {
                /* Attempt 1: exact ExynosDisplayDrmInterface sequence (plane off + CRTC ACTIVE=0) */
                drmModeAtomicReq* req = drmModeAtomicAlloc();
                if (req) {
                    if (mPrimaryPlaneId && mPropPlaneFbId && mPropPlaneCrtcId) {
                        drmModeAtomicAddProperty(req, mPrimaryPlaneId, mPropPlaneFbId, 0);
                        drmModeAtomicAddProperty(req, mPrimaryPlaneId, mPropPlaneCrtcId, 0);
                    }
                    drmModeAtomicAddProperty(req, mCrtcId, mPropCrtcActive, 0);
                    int ret = drmModeAtomicCommit(mFd, req, DRM_MODE_ATOMIC_ALLOW_MODESET, nullptr);
                    drmModeAtomicFree(req);
                    atomicOff = (ret == 0);
                }
                /* Attempt 2: full atomic detach if panel driver requires clearing CRTC_ID/MODE_ID */
                if (!atomicOff) {
                    req = drmModeAtomicAlloc();
                    if (req) {
                        if (mPrimaryPlaneId && mPropPlaneFbId && mPropPlaneCrtcId) {
                            drmModeAtomicAddProperty(req, mPrimaryPlaneId, mPropPlaneFbId, 0);
                            drmModeAtomicAddProperty(req, mPrimaryPlaneId, mPropPlaneCrtcId, 0);
                        }
                        if (mConnectorId && mPropConnCrtcId) {
                            drmModeAtomicAddProperty(req, mConnectorId, mPropConnCrtcId, 0);
                        }
                        if (mPropCrtcModeId) {
                            drmModeAtomicAddProperty(req, mCrtcId, mPropCrtcModeId, 0);
                        }
                        drmModeAtomicAddProperty(req, mCrtcId, mPropCrtcActive, 0);
                        int ret = drmModeAtomicCommit(mFd, req, DRM_MODE_ATOMIC_ALLOW_MODESET, nullptr);
                        drmModeAtomicFree(req);
                        atomicOff = (ret == 0);
                    }
                }
            }
            if (!atomicOff && mCrtcId) {
                int ret = drmModeSetCrtc(mFd, mCrtcId, 0, 0, 0, nullptr, 0, nullptr);
                crtcOff = (ret == 0);
            }
            if (mConnectorId && mPropConnDpms) {
                /* Set connector DPMS=OFF (3) so exynos-drmdsim drops runtime PM & wakeup source. */
                (void)drmModeConnectorSetProperty(mFd, mConnectorId, mPropConnDpms, DRM_MODE_DPMS_OFF);
            }
            if (!atomicOff && !crtcOff) {
                ALOGW("DRM CRTC power-off failed (%s); blanking OLED via pure black FB + bl_power=4",
                      strerror(errno));
                if (mDumb[0].map && mDumb[0].fb_id) {
                    uint32_t* px = reinterpret_cast<uint32_t*>(mDumb[0].map);
                    size_t words = static_cast<size_t>(mDumb[0].size) / sizeof(uint32_t);
                    std::fill(px, px + words, 0xFF000000u);
                    (void)commitFbLocked(mDumb[0].fb_id, mWidth, mHeight);
                    mModesetDone = false;
                }
                setBlPower(4); /* FB_BLANK_POWERDOWN */
            }
        }
        mPowerOffConfirmed = atomicOff || crtcOff;
        ALOGI("Display OFF request (fd=%d atomicOff=%d crtcOff=%d dpmsProp=%u acknowledged=%d savedBl=%d)",
              mFd, atomicOff ? 1 : 0, crtcOff ? 1 : 0, mPropConnDpms, mPowerOffConfirmed ? 1 : 0,
              mBacklightTargets.normal);
        // DRM acknowledgement is not proof of physical panel power-off.
        return mPowerOffConfirmed;
    }

    bool setPowerOn(bool isDoze) {
        std::lock_guard<std::mutex> lock(mLock);
        if (!mSelfTestMock && mFd < 0) {
            ALOGW("Display ON unavailable: no DRM fd");
            return false;
        }
        const bool wasOff = mDisplayOff.exchange(false, std::memory_order_acq_rel);
        writeDisplayStateSideEffects(true);
        mPowerOffConfirmed = false;
        const int targetBl = mBacklightTargets.enterOn(isDoze, wasOff);
        mModesetDone = false;
        mRestoreBacklightAfterModeset = true;
        if (mFd >= 0 && mConnectorId && mPropConnDpms) {
            (void)drmModeConnectorSetProperty(mFd, mConnectorId, mPropConnDpms, DRM_MODE_DPMS_ON);
        }
        setBlPower(0); /* FB_BLANK_UNBLANK */
        if (mFd >= 0 && mAtomicSupported && mCrtcId && mPropCrtcActive) {
            /* Kick panel wake synchronously if DPU allows plane-less CRTC enable;
             * mModesetDone stays false so next presentDisplay commits full modeset+FB. */
            drmModeAtomicReq* req = drmModeAtomicAlloc();
            if (req) {
                if (mConnectorId && mPropConnCrtcId) {
                    drmModeAtomicAddProperty(req, mConnectorId, mPropConnCrtcId, mCrtcId);
                }
                if (mPropCrtcModeId && mModeBlobId) {
                    drmModeAtomicAddProperty(req, mCrtcId, mPropCrtcModeId, mModeBlobId);
                }
                drmModeAtomicAddProperty(req, mCrtcId, mPropCrtcActive, 1);
                (void)drmModeAtomicCommit(mFd, req, DRM_MODE_ATOMIC_ALLOW_MODESET, nullptr);
                drmModeAtomicFree(req);
            }
        }
        setBacklight(targetBl);
        ALOGI("Display ON request (wasOff=%d emulatedDoze=%d targetBl=%d)",
              wasOff ? 1 : 0, isDoze ? 1 : 0, targetBl);
        return true;
    }

    /* Try direct zero-copy scanout of clientTarget dma-buf FD */
    bool presentDmaBuf(int dmabuf_fd, uint32_t width, uint32_t height, uint32_t stride_bytes) {
        std::lock_guard<std::mutex> lock(mLock);
        if (mDisplayOff.load(std::memory_order_acquire)) return true;
        if (mFd < 0 || dmabuf_fd < 0) return false;
        /* If primary plane does not support RGBA/XBGR natively (e.g. XRGB-only vkms),
         * skip zero-copy so CPU path can convert R/B channels cleanly. */
        if (mSwapRB) return false;

        uint32_t gem_handle = 0;
        if (drmPrimeFDToHandle(mFd, dmabuf_fd, &gem_handle) != 0 || gem_handle == 0) {
            return false;
        }

        uint32_t handles[4] = {gem_handle, 0, 0, 0};
        uint32_t pitches[4] = {stride_bytes ? stride_bytes : width * 4, 0, 0, 0};
        uint32_t offsets[4] = {0, 0, 0, 0};
        uint32_t fb_id = 0;

        int ret = drmModeAddFB2(mFd, width, height, mPlaneFormat, handles, pitches, offsets, &fb_id, 0);
        if (ret != 0 && mPlaneFormat != DRM_FORMAT_XBGR8888) {
            ret = drmModeAddFB2(mFd, width, height, DRM_FORMAT_XBGR8888, handles, pitches, offsets, &fb_id, 0);
        }
        if (ret != 0 && mPlaneFormat != DRM_FORMAT_ABGR8888) {
            ret = drmModeAddFB2(mFd, width, height, DRM_FORMAT_ABGR8888, handles, pitches, offsets, &fb_id, 0);
        }
        if (ret != 0 || fb_id == 0) {
            struct drm_gem_close gc{};
            gc.handle = gem_handle;
            drmIoctl(mFd, DRM_IOCTL_GEM_CLOSE, &gc);
            return false;
        }

        bool ok = commitFbLocked(fb_id, width, height);
        if (ok) {
            /* Release previously displayed prime FB now that new FB is scanned out */
            if (mPrevPrime.fb_id) drmModeRmFB(mFd, mPrevPrime.fb_id);
            if (mPrevPrime.gem_handle) {
                struct drm_gem_close gc{};
                gc.handle = mPrevPrime.gem_handle;
                drmIoctl(mFd, DRM_IOCTL_GEM_CLOSE, &gc);
            }
            mPrevPrime.fb_id = fb_id;
            mPrevPrime.gem_handle = gem_handle;
        } else {
            drmModeRmFB(mFd, fb_id);
            struct drm_gem_close gc{};
            gc.handle = gem_handle;
            drmIoctl(mFd, DRM_IOCTL_GEM_CLOSE, &gc);
        }
        return ok;
    }

    /* Fallback: copy CPU-accessible RGBA_8888 pixels into linear dumb buffer & commit */
    bool presentCpuBuffer(const uint8_t* src, uint32_t width, uint32_t height, uint32_t src_stride_bytes) {
        std::lock_guard<std::mutex> lock(mLock);
        if (mDisplayOff.load(std::memory_order_acquire)) return true;
        if (mFd < 0 || !src) return false;
        DumbBuffer& db = mDumb[mDumbIdx];
        if (!db.map || db.fb_id == 0) return false;

        uint32_t copy_w = std::min(width, mWidth);
        uint32_t copy_h = std::min(height, mHeight);
        if (!mSwapRB) {
            uint32_t row_bytes = copy_w * 4;
            for (uint32_t y = 0; y < copy_h; y++) {
                std::memcpy(db.map + y * db.pitch, src + y * src_stride_bytes, row_bytes);
            }
        } else {
            /* Convert RGBA_8888 (R,G,B,A in memory) -> XRGB8888/ARGB8888 (B,G,R,A in memory) */
            for (uint32_t y = 0; y < copy_h; y++) {
                const uint8_t* srow = src + y * src_stride_bytes;
                uint8_t* drow = db.map + y * db.pitch;
                for (uint32_t x = 0; x < copy_w; x++) {
                    drow[x * 4 + 0] = srow[x * 4 + 2];
                    drow[x * 4 + 1] = srow[x * 4 + 1];
                    drow[x * 4 + 2] = srow[x * 4 + 0];
                    drow[x * 4 + 3] = srow[x * 4 + 3];
                }
            }
        }

        bool ok = commitFbLocked(db.fb_id, mWidth, mHeight);
        if (ok) mDumbIdx ^= 1;
        return ok;
    }

    /* Standalone bringup diagnostic pattern on /dev/dri/card0 */
    bool drawDiagnosticPattern() {
        std::lock_guard<std::mutex> lock(mLock);
        if (mFd < 0 || !mDumb[0].map || mDumb[0].fb_id == 0) return false;
        DumbBuffer& db = mDumb[0];
        float cx = mWidth * 0.5f;
        float cy = mHeight * 0.5f;
        float r_outer = std::min(cx, cy) - 6.0f;
        for (uint32_t y = 0; y < mHeight; y++) {
            uint32_t* row = reinterpret_cast<uint32_t*>(db.map + y * db.pitch);
            for (uint32_t x = 0; x < mWidth; x++) {
                float dx = x - cx;
                float dy = y - cy;
                float dist = std::sqrt(dx * dx + dy * dy);
                if (dist > r_outer) {
                    row[x] = 0xFF101010; /* Dark bezel */
                } else if (dist > r_outer - 8.0f) {
                    row[x] = 0xFF00E676; /* Bright green OPPO/ColorOS ring */
                } else {
                    int band = static_cast<int>((y * 4) / mHeight);
                    static const uint32_t kColors[4] = {
                        0xFF2020D0, /* Red-ish (XBGR) */
                        0xFF20B020, /* Green */
                        0xFFD04020, /* Blue-ish */
                        0xFFE8E8E8, /* White */
                    };
                    row[x] = kColors[band & 3];
                }
            }
        }
        return commitFbLocked(db.fb_id, mWidth, mHeight);
    }

private:
    uint32_t findPropId(uint32_t obj_id, uint32_t obj_type, const char* name) {
        drmModeObjectProperties* props = drmModeObjectGetProperties(mFd, obj_id, obj_type);
        if (!props) return 0;
        uint32_t result = 0;
        for (uint32_t i = 0; i < props->count_props; i++) {
            drmModePropertyRes* p = drmModeGetProperty(mFd, props->props[i]);
            if (p) {
                if (std::strcmp(p->name, name) == 0) {
                    result = p->prop_id;
                }
                drmModeFreeProperty(p);
            }
            if (result) break;
        }
        drmModeFreeObjectProperties(props);
        return result;
    }

    void selectPlaneFormat(const drmModePlane* pl) {
        if (!pl || pl->count_formats == 0) return;
        /* Prefer zero-swap RGBA_8888-compatible formats first (Exynos DPU supports XB24/AB24),
         * then XRGB8888/ARGB8888 (QEMU vkms & generic DRM). */
        static const uint32_t kPrefs[4] = {
            DRM_FORMAT_XBGR8888,
            DRM_FORMAT_ABGR8888,
            DRM_FORMAT_XRGB8888,
            DRM_FORMAT_ARGB8888,
        };
        for (uint32_t pref : kPrefs) {
            for (uint32_t f = 0; f < pl->count_formats; f++) {
                if (pl->formats[f] == pref) {
                    mPlaneFormat = pref;
                    mSwapRB = (pref == DRM_FORMAT_XRGB8888 || pref == DRM_FORMAT_ARGB8888);
                    return;
                }
            }
        }
    }

    void discoverAtomicProperties() {
        mPropConnCrtcId = findPropId(mConnectorId, DRM_MODE_OBJECT_CONNECTOR, "CRTC_ID");
        mPropConnDpms = findPropId(mConnectorId, DRM_MODE_OBJECT_CONNECTOR, "DPMS");
        mPropCrtcActive = findPropId(mCrtcId, DRM_MODE_OBJECT_CRTC, "ACTIVE");
        mPropCrtcModeId = findPropId(mCrtcId, DRM_MODE_OBJECT_CRTC, "MODE_ID");
        drmModeCreatePropertyBlob(mFd, &mMode, sizeof(mMode), &mModeBlobId);

        drmModePlaneRes* pres = drmModeGetPlaneResources(mFd);
        if (!pres) return;
        for (uint32_t i = 0; i < pres->count_planes; i++) {
            drmModePlane* pl = drmModeGetPlane(mFd, pres->planes[i]);
            if (!pl) continue;
            bool ok_crtc = (pl->possible_crtcs & (1u << mCrtcIndex)) != 0;
            uint32_t type_val = 0;
            drmModeObjectProperties* pprops =
                drmModeObjectGetProperties(mFd, pl->plane_id, DRM_MODE_OBJECT_PLANE);
            if (pprops) {
                for (uint32_t j = 0; j < pprops->count_props; j++) {
                    drmModePropertyRes* p = drmModeGetProperty(mFd, pprops->props[j]);
                    if (p) {
                        if (std::strcmp(p->name, "type") == 0) {
                            type_val = static_cast<uint32_t>(pprops->prop_values[j]);
                        }
                        drmModeFreeProperty(p);
                    }
                }
                drmModeFreeObjectProperties(pprops);
            }
            if (ok_crtc && (type_val == DRM_PLANE_TYPE_PRIMARY || mPrimaryPlaneId == 0)) {
                mPrimaryPlaneId = pl->plane_id;
                selectPlaneFormat(pl);
                if (type_val == DRM_PLANE_TYPE_PRIMARY) {
                    drmModeFreePlane(pl);
                    break;
                }
            }
            drmModeFreePlane(pl);
        }
        drmModeFreePlaneResources(pres);

        if (mPrimaryPlaneId) {
            mPropPlaneFbId = findPropId(mPrimaryPlaneId, DRM_MODE_OBJECT_PLANE, "FB_ID");
            mPropPlaneCrtcId = findPropId(mPrimaryPlaneId, DRM_MODE_OBJECT_PLANE, "CRTC_ID");
            mPropPlaneSrcX = findPropId(mPrimaryPlaneId, DRM_MODE_OBJECT_PLANE, "SRC_X");
            mPropPlaneSrcY = findPropId(mPrimaryPlaneId, DRM_MODE_OBJECT_PLANE, "SRC_Y");
            mPropPlaneSrcW = findPropId(mPrimaryPlaneId, DRM_MODE_OBJECT_PLANE, "SRC_W");
            mPropPlaneSrcH = findPropId(mPrimaryPlaneId, DRM_MODE_OBJECT_PLANE, "SRC_H");
            mPropPlaneCrtcX = findPropId(mPrimaryPlaneId, DRM_MODE_OBJECT_PLANE, "CRTC_X");
            mPropPlaneCrtcY = findPropId(mPrimaryPlaneId, DRM_MODE_OBJECT_PLANE, "CRTC_Y");
            mPropPlaneCrtcW = findPropId(mPrimaryPlaneId, DRM_MODE_OBJECT_PLANE, "CRTC_W");
            mPropPlaneCrtcH = findPropId(mPrimaryPlaneId, DRM_MODE_OBJECT_PLANE, "CRTC_H");
        }
    }

    bool createDumbBuffer(DumbBuffer* db, uint32_t w, uint32_t h) {
        struct drm_mode_create_dumb creq{};
        creq.width = w;
        creq.height = h;
        creq.bpp = 32;
        if (drmIoctl(mFd, DRM_IOCTL_MODE_CREATE_DUMB, &creq) != 0) return false;
        db->handle = creq.handle;
        db->pitch = creq.pitch;
        db->size = creq.size;

        uint32_t handles[4] = {db->handle, 0, 0, 0};
        uint32_t pitches[4] = {db->pitch, 0, 0, 0};
        uint32_t offsets[4] = {0, 0, 0, 0};
        static const uint32_t kFallbacks[4] = {
            DRM_FORMAT_XBGR8888, DRM_FORMAT_ABGR8888, DRM_FORMAT_XRGB8888, DRM_FORMAT_ARGB8888
        };
        int add_ret = drmModeAddFB2(mFd, w, h, mPlaneFormat, handles, pitches, offsets, &db->fb_id, 0);
        if (add_ret != 0) {
            for (uint32_t fmt : kFallbacks) {
                if (fmt == mPlaneFormat) continue;
                add_ret = drmModeAddFB2(mFd, w, h, fmt, handles, pitches, offsets, &db->fb_id, 0);
                if (add_ret == 0) {
                    mPlaneFormat = fmt;
                    mSwapRB = (fmt == DRM_FORMAT_XRGB8888 || fmt == DRM_FORMAT_ARGB8888);
                    break;
                }
            }
        }
        if (add_ret != 0 || db->fb_id == 0) {
            destroyDumbBuffer(db);
            return false;
        }

        struct drm_mode_map_dumb mreq{};
        mreq.handle = db->handle;
        if (drmIoctl(mFd, DRM_IOCTL_MODE_MAP_DUMB, &mreq) != 0) {
            destroyDumbBuffer(db);
            return false;
        }
        /* MUST use mmap64 on ARM32 userspace + ARM64 Exynos DRM kernel: mreq.offset
         * can exceed 4 GiB, which 32-bit mmap() truncates and causes EINVAL! */
        void* p = mmap64(nullptr, static_cast<size_t>(db->size), PROT_READ | PROT_WRITE, MAP_SHARED,
                         mFd, static_cast<off64_t>(mreq.offset));
        if (p == MAP_FAILED) {
            ALOGE("mmap64(dumb offset=0x%llx, size=%llu) failed: %s",
                  static_cast<unsigned long long>(mreq.offset),
                  static_cast<unsigned long long>(db->size),
                  strerror(errno));
            destroyDumbBuffer(db);
            return false;
        }
        db->map = static_cast<uint8_t*>(p);
        std::memset(db->map, 0, static_cast<size_t>(db->size));
        return true;
    }

    void destroyDumbBuffer(DumbBuffer* db) {
        if (db->map) {
            munmap(db->map, static_cast<size_t>(db->size));
            db->map = nullptr;
        }
        if (db->fb_id) {
            drmModeRmFB(mFd, db->fb_id);
            db->fb_id = 0;
        }
        if (db->handle) {
            struct drm_mode_destroy_dumb dreq{};
            dreq.handle = db->handle;
            drmIoctl(mFd, DRM_IOCTL_MODE_DESTROY_DUMB, &dreq);
            db->handle = 0;
        }
    }

    bool atomicCommitOnceLocked(uint32_t fb_id, uint32_t w, uint32_t h, bool allow_modeset) {
        drmModeAtomicReq* req = drmModeAtomicAlloc();
        if (!req) return false;
        if (allow_modeset) {
            if (mPropConnCrtcId) drmModeAtomicAddProperty(req, mConnectorId, mPropConnCrtcId, mCrtcId);
            if (mPropCrtcActive) drmModeAtomicAddProperty(req, mCrtcId, mPropCrtcActive, 1);
            if (mPropCrtcModeId && mModeBlobId) drmModeAtomicAddProperty(req, mCrtcId, mPropCrtcModeId, mModeBlobId);
        }
        drmModeAtomicAddProperty(req, mPrimaryPlaneId, mPropPlaneFbId, fb_id);
        drmModeAtomicAddProperty(req, mPrimaryPlaneId, mPropPlaneCrtcId, mCrtcId);
        drmModeAtomicAddProperty(req, mPrimaryPlaneId, mPropPlaneSrcX, 0);
        drmModeAtomicAddProperty(req, mPrimaryPlaneId, mPropPlaneSrcY, 0);
        drmModeAtomicAddProperty(req, mPrimaryPlaneId, mPropPlaneSrcW, static_cast<uint64_t>(w) << 16);
        drmModeAtomicAddProperty(req, mPrimaryPlaneId, mPropPlaneSrcH, static_cast<uint64_t>(h) << 16);
        drmModeAtomicAddProperty(req, mPrimaryPlaneId, mPropPlaneCrtcX, 0);
        drmModeAtomicAddProperty(req, mPrimaryPlaneId, mPropPlaneCrtcY, 0);
        drmModeAtomicAddProperty(req, mPrimaryPlaneId, mPropPlaneCrtcW, mWidth);
        drmModeAtomicAddProperty(req, mPrimaryPlaneId, mPropPlaneCrtcH, mHeight);

        uint32_t flags = allow_modeset ? DRM_MODE_ATOMIC_ALLOW_MODESET : 0;
        int ret = drmModeAtomicCommit(mFd, req, flags, nullptr);
        drmModeAtomicFree(req);
        if (ret == 0) {
            mModesetDone = true;
            return true;
        }
        return false;
    }

    bool commitFbLocked(uint32_t fb_id, uint32_t w, uint32_t h) {
        const bool wasModesetDone = mModesetDone;
        bool ok = false;
        if (mAtomicSupported && mPrimaryPlaneId && mPropPlaneFbId) {
            if (atomicCommitOnceLocked(fb_id, w, h, !mModesetDone)) {
                ok = true;
            } else if (mModesetDone) {
                /* Retry once with full modeset properties if CRTC state drifted (e.g. DPMS) */
                if (atomicCommitOnceLocked(fb_id, w, h, true)) {
                    ok = true;
                }
            }
            if (!ok) {
                ALOGW("drmModeAtomicCommit failed (%s), falling back to drmModeSetCrtc", strerror(errno));
            }
        }
        if (!ok) {
            /* Legacy CRTC commit fallback */
            int ret = drmModeSetCrtc(mFd, mCrtcId, fb_id, 0, 0, &mConnectorId, 1, &mMode);
            if (ret == 0) {
                mModesetDone = true;
                ok = true;
            } else {
                ALOGE("drmModeSetCrtc failed: %d (%s)", ret, strerror(errno));
            }
        }
        if (ok && !wasModesetDone && mRestoreBacklightAfterModeset) {
            mRestoreBacklightAfterModeset = false;
            const bool offRequested = mDisplayOff.load(std::memory_order_acquire);
            const int target = mBacklightTargets.restoreTarget(offRequested);
            // Respect an explicit zero; never re-light an OFF fallback frame.
            if (!offRequested && readBacklight() != target) setBacklight(target);
        }
        return ok;
    }

    mutable std::mutex mLock;
    const bool mSelfTestMock;
    int mMockBacklight = 180;
    int mFd = -1;
    bool mAtomicSupported = false;
    bool mModesetDone = false;
    std::atomic<bool> mDisplayOff{false};
    bool mPowerOffConfirmed = false; // protected by mLock, DRM call result only
    DisplayBacklightTargets mBacklightTargets;
    bool mRestoreBacklightAfterModeset = false;
    uint32_t mPlaneFormat = DRM_FORMAT_XBGR8888;
    bool mSwapRB = false;
    uint32_t mConnectorId = 0;
    uint32_t mCrtcId = 0;
    uint32_t mCrtcIndex = 0;
    uint32_t mPrimaryPlaneId = 0;
    uint32_t mModeBlobId = 0;
    drmModeModeInfo mMode{};
    uint32_t mWidth = kDefaultWidth;
    uint32_t mHeight = kDefaultHeight;
    int32_t mVsyncPeriodNs = kVsyncPeriodNs;

    uint32_t mPropConnCrtcId = 0;
    uint32_t mPropConnDpms = 0;
    uint32_t mPropCrtcActive = 0;
    uint32_t mPropCrtcModeId = 0;
    uint32_t mPropPlaneFbId = 0;
    uint32_t mPropPlaneCrtcId = 0;
    uint32_t mPropPlaneSrcX = 0, mPropPlaneSrcY = 0, mPropPlaneSrcW = 0, mPropPlaneSrcH = 0;
    uint32_t mPropPlaneCrtcX = 0, mPropPlaneCrtcY = 0, mPropPlaneCrtcW = 0, mPropPlaneCrtcH = 0;

    DumbBuffer mDumb[2];
    int mDumbIdx = 0;
    PrimeFbCache mPrevPrime;
    AIBinder* mPowerHalBinder = nullptr;
    int mPowerHalLastInteractive = -1;
    int mLastWrittenDisplayState = -1;
    mutable int mCachedMaxBacklight = 0;
    CpuPowerProfileController mCpuProfile;
};

/* Safe FMQ allocator: tries Android ashmem_create_region() first, then falls back
 * to memfd_create() on Linux 6.1 GKI / QEMU environments without /dev/ashmem,
 * preventing libfmq's MessageQueueBase::initMemory() from aborting on fd == -1. */
using ComposerCommandQueue = MessageQueue<uint32_t, kSynchronizedReadWrite>;

static std::unique_ptr<ComposerCommandQueue> createCommandQueue(size_t numWords) {
    const size_t queueBytes = numWords * sizeof(uint32_t);
    const size_t metaBytes = 2 * sizeof(android::hardware::details::RingBufferPosition);
    const size_t pageSize = static_cast<size_t>(sysconf(_SC_PAGESIZE));
    const size_t alignedBytes =
        (android::hardware::details::alignToWordBoundary(queueBytes) + metaBytes + pageSize - 1) &
        ~(pageSize - 1);

    int fd = ashmem_create_region("MessageQueue", alignedBytes);
    if (fd >= 0) {
        ashmem_set_prot_region(fd, PROT_READ | PROT_WRITE);
    } else {
        fd = static_cast<int>(syscall(__NR_memfd_create, "MessageQueue", MFD_CLOEXEC));
        if (fd < 0 || ftruncate(fd, static_cast<off_t>(alignedBytes)) != 0) {
            if (fd >= 0) close(fd);
            return nullptr;
        }
    }

    native_handle_t* mqHandle = native_handle_create(1, 0);
    if (!mqHandle) {
        close(fd);
        return nullptr;
    }
    mqHandle->data[0] = fd;

    /* MQDescriptor takes ownership of mqHandle; CommandQueue(desc, true) dups FDs and zeroes ptrs. */
    MQDescriptorSync<uint32_t> desc(queueBytes, mqHandle, sizeof(uint32_t), false);
    auto q = std::make_unique<ComposerCommandQueue>(desc, true);
    if (!q || !q->isValid()) {
        return nullptr;
    }
    return q;
}

/* =========================================================================
 * HIDL IComposerClient@2.3 Implementation (extends @2.2 and @2.1)
 * ========================================================================= */
class ComposerDrmClient : public IComposerClient23 {
public:
    explicit ComposerDrmClient(std::shared_ptr<DrmDisplay> drm)
        : mDrm(std::move(drm)),
          mOutQueue(createCommandQueue(65536)),
          mVsyncPump(std::chrono::nanoseconds(mDrm->vsyncPeriodNs()), [this]() { dispatchVsync(); }) {
        mMapper = Mapper4::getService();
        if (!mMapper) {
            ALOGW("IMapper@4.0 passthrough unavailable (zero-copy dma-buf path only)");
        }
    }

    ~ComposerDrmClient() override {
        mVsyncPump.stop();
        clearClientTargetSlots();
    }

    Return<void> registerCallback(const sp<IComposerCallback>& callback) override {
        {
            std::lock_guard<std::mutex> lock(mCbLock);
            mCallback = callback;
        }
        if (callback) {
            auto r = callback->onHotplug(kPrimaryDisplay, IComposerCallback::Connection::CONNECTED);
            (void)r.isOk();
        }
        return Void();
    }

    Return<uint32_t> getMaxVirtualDisplayCount() override { return 0; }

    Return<void> createVirtualDisplay(uint32_t, uint32_t, PixelFormat, uint32_t,
                                      createVirtualDisplay_cb _hidl_cb) override {
        _hidl_cb(Error::NO_RESOURCES, 0, PixelFormat::RGBA_8888);
        return Void();
    }

    Return<Error> destroyVirtualDisplay(Display) override { return Error::BAD_DISPLAY; }

    Return<void> createLayer(Display display, uint32_t, createLayer_cb _hidl_cb) override {
        if (display != kPrimaryDisplay) {
            _hidl_cb(Error::BAD_DISPLAY, 0);
            return Void();
        }
        std::lock_guard<std::mutex> lock(mStateLock);
        Layer id = mNextLayerId++;
        mLayerComp[id] = Composition::INVALID;
        _hidl_cb(Error::NONE, id);
        return Void();
    }

    Return<Error> destroyLayer(Display display, Layer layer) override {
        if (display != kPrimaryDisplay) return Error::BAD_DISPLAY;
        std::lock_guard<std::mutex> lock(mStateLock);
        mLayerComp.erase(layer);
        return Error::NONE;
    }

    Return<void> getActiveConfig(Display display, getActiveConfig_cb _hidl_cb) override {
        if (display != kPrimaryDisplay) {
            _hidl_cb(Error::BAD_DISPLAY, 0);
            return Void();
        }
        _hidl_cb(Error::NONE, kPrimaryConfig);
        return Void();
    }

    Return<Error> getClientTargetSupport(Display display, uint32_t width, uint32_t height,
                                         PixelFormat format, Dataspace) override {
        if (display != kPrimaryDisplay) return Error::BAD_DISPLAY;
        if (width != mDrm->width() || height != mDrm->height()) return Error::UNSUPPORTED;
        if (format != PixelFormat::RGBA_8888 && format != PixelFormat::RGBX_8888) {
            return Error::UNSUPPORTED;
        }
        return Error::NONE;
    }

    Return<void> getColorModes(Display display, getColorModes_cb _hidl_cb) override {
        if (display != kPrimaryDisplay) {
            _hidl_cb(Error::BAD_DISPLAY, {});
            return Void();
        }
        hidl_vec<ColorMode> modes = {ColorMode::NATIVE};
        _hidl_cb(Error::NONE, modes);
        return Void();
    }

    Return<void> getDisplayAttribute(Display display, Config config, Attribute attr,
                                     getDisplayAttribute_cb _hidl_cb) override {
        if (display != kPrimaryDisplay) {
            _hidl_cb(Error::BAD_DISPLAY, 0);
            return Void();
        }
        if (config != kPrimaryConfig) {
            _hidl_cb(Error::BAD_CONFIG, 0);
            return Void();
        }
        switch (attr) {
            case Attribute::WIDTH:
                _hidl_cb(Error::NONE, static_cast<int32_t>(mDrm->width()));
                break;
            case Attribute::HEIGHT:
                _hidl_cb(Error::NONE, static_cast<int32_t>(mDrm->height()));
                break;
            case Attribute::VSYNC_PERIOD:
                _hidl_cb(Error::NONE, mDrm->vsyncPeriodNs());
                break;
            case Attribute::DPI_X:
            case Attribute::DPI_Y:
                _hidl_cb(Error::NONE, kDefaultDpiX1000);
                break;
            default:
                _hidl_cb(Error::BAD_PARAMETER, 0);
                break;
        }
        return Void();
    }

    Return<void> getDisplayConfigs(Display display, getDisplayConfigs_cb _hidl_cb) override {
        if (display != kPrimaryDisplay) {
            _hidl_cb(Error::BAD_DISPLAY, {});
            return Void();
        }
        hidl_vec<Config> cfgs = {kPrimaryConfig};
        _hidl_cb(Error::NONE, cfgs);
        return Void();
    }

    Return<void> getDisplayName(Display display, getDisplayName_cb _hidl_cb) override {
        if (display != kPrimaryDisplay) {
            _hidl_cb(Error::BAD_DISPLAY, "");
            return Void();
        }
        _hidl_cb(Error::NONE, "SM-L705F Exynos AMOLED 480x480");
        return Void();
    }

    Return<void> getDisplayType(Display display, getDisplayType_cb _hidl_cb) override {
        if (display != kPrimaryDisplay) {
            _hidl_cb(Error::BAD_DISPLAY, DisplayType::INVALID);
            return Void();
        }
        _hidl_cb(Error::NONE, DisplayType::PHYSICAL);
        return Void();
    }

    Return<void> getDozeSupport(Display display, getDozeSupport_cb _hidl_cb) override {
        if (display != kPrimaryDisplay) {
            _hidl_cb(Error::BAD_DISPLAY, false);
            return Void();
        }
        _hidl_cb(Error::NONE, false);
        return Void();
    }

    Return<void> getHdrCapabilities(Display display, getHdrCapabilities_cb _hidl_cb) override {
        if (display != kPrimaryDisplay) {
            _hidl_cb(Error::BAD_DISPLAY, {}, 0.0f, 0.0f, 0.0f);
            return Void();
        }
        _hidl_cb(Error::NONE, hidl_vec<Hdr>(), 0.0f, 0.0f, 0.0f);
        return Void();
    }

    Return<Error> setClientTargetSlotCount(Display display, uint32_t count) override {
        if (display != kPrimaryDisplay) return Error::BAD_DISPLAY;
        std::lock_guard<std::mutex> qlock(mQueueLock);
        std::lock_guard<std::mutex> lock(mStateLock);
        clearClientTargetSlotsLocked();
        mClientTargetSlots.resize(count);
        return Error::NONE;
    }

    Return<Error> setActiveConfig(Display display, Config config) override {
        if (display != kPrimaryDisplay) return Error::BAD_DISPLAY;
        if (config != kPrimaryConfig) return Error::BAD_CONFIG;
        return Error::NONE;
    }

    Return<Error> setColorMode(Display display, ColorMode mode) override {
        if (display != kPrimaryDisplay) return Error::BAD_DISPLAY;
        return (mode == ColorMode::NATIVE) ? Error::NONE : Error::UNSUPPORTED;
    }

    Return<Error> setPowerMode(
            Display display,
            ::android::hardware::graphics::composer::V2_1::IComposerClient::PowerMode mode) override {
        using PowerMode21 = ::android::hardware::graphics::composer::V2_1::IComposerClient::PowerMode;
        if (display != kPrimaryDisplay) return Error::BAD_DISPLAY;
        return applyPowerRequest(classifyPowerMode<PowerMode21>(mode));
    }

    Return<Error> setVsyncEnabled(Display display, Vsync enabled) override {
        if (display != kPrimaryDisplay) return Error::BAD_DISPLAY;
        if (enabled != Vsync::ENABLE && enabled != Vsync::DISABLE) return Error::BAD_PARAMETER;
        mVsyncPump.setEnabled(enabled == Vsync::ENABLE);
        return Error::NONE;
    }

    Return<Error> setInputCommandQueue(const MQDescriptorSync<uint32_t>& descriptor) override {
        std::lock_guard<std::mutex> lock(mQueueLock);
        mInQueue = std::make_unique<CommandQueue>(descriptor, false);
        return mInQueue->isValid() ? Error::NONE : Error::NO_RESOURCES;
    }

    Return<void> getOutputCommandQueue(getOutputCommandQueue_cb _hidl_cb) override {
        std::lock_guard<std::mutex> lock(mQueueLock);
        if (!mOutQueue || !mOutQueue->isValid()) {
            _hidl_cb(Error::NO_RESOURCES, MQDescriptorSync<uint32_t>());
            return Void();
        }
        _hidl_cb(Error::NONE, *mOutQueue->getDesc());
        return Void();
    }

    Return<void> executeCommands(uint32_t inLength,
                                 const hidl_vec<hidl_handle>& inHandles,
                                 executeCommands_cb _hidl_cb) override {
        std::lock_guard<std::mutex> qlock(mQueueLock);
        if (inLength == 0) {
            _hidl_cb(Error::NONE, false, 0, {});
            return Void();
        }
        if (!mInQueue || !mInQueue->isValid()) {
            ALOGE("executeCommands: input FMQ not configured or invalid");
            _hidl_cb(Error::NO_RESOURCES, false, 0, {});
            return Void();
        }

        std::vector<uint32_t> inBuf(inLength);
        if (!mInQueue->read(inBuf.data(), inLength)) {
            ALOGE("Failed to read %u command words from input FMQ (avail=%zu)",
                  inLength, mInQueue->availableToRead());
            _hidl_cb(Error::NO_RESOURCES, false, 0, {});
            return Void();
        }

        std::vector<uint32_t> outBuf;
        std::vector<hidl_handle> outHandles;
        processCommandBuffer(inBuf, inHandles, &outBuf, &outHandles);

        bool outQueueChanged = false;
        uint32_t outLength = static_cast<uint32_t>(outBuf.size());
        if (outLength > 0) {
            if (!mOutQueue || !mOutQueue->isValid() || mOutQueue->getQuantumCount() < outLength) {
                size_t newCap = std::max<size_t>(65536, static_cast<size_t>(outLength) * 2);
                mOutQueue = createCommandQueue(newCap);
                mOutQueueSent = false;
                if (!mOutQueue || !mOutQueue->isValid()) {
                    ALOGE("Failed to allocate output FMQ (%zu words)", newCap);
                    _hidl_cb(Error::NO_RESOURCES, false, 0, {});
                    return Void();
                }
            }
            /* Drain any stale unread data from output FMQ before writing (matches AOSP
             * ComposerCommandBuffer.h::writeQueue), preventing ring-buffer stalls. */
            size_t stale = mOutQueue->availableToRead();
            if (stale > 0) {
                CommandQueue::MemTransaction tx;
                if (mOutQueue->beginRead(stale, &tx)) {
                    mOutQueue->commitRead(stale);
                }
            }
            if (!mOutQueue->write(outBuf.data(), outLength)) {
                ALOGE("Failed to write %u response words to output FMQ (availWrite=%zu)",
                      outLength, mOutQueue->availableToWrite());
                _hidl_cb(Error::NO_RESOURCES, false, 0, {});
                return Void();
            }
            /* Per IComposerClient@2.1::executeCommands contract, SurfaceFlinger ONLY calls
             * getOutputCommandQueue() when outQueueChanged == true! Without signaling true on
             * the first output queue delivery, SF's CommandReaderBase::mQueue remains null
             * and every validate/present fails with Error::NO_RESOURCES (6). */
            if (!mOutQueueSent) {
                outQueueChanged = true;
                mOutQueueSent = true;
                ALOGI("Signaling outQueueChanged=true to SurfaceFlinger (first %u response words)",
                      outLength);
            }
        }

        hidl_vec<hidl_handle> hidlOutHandles;
        hidlOutHandles.resize(outHandles.size());
        for (size_t i = 0; i < outHandles.size(); i++) {
            hidlOutHandles[i] = outHandles[i];
        }
        _hidl_cb(Error::NONE, outQueueChanged, outLength, hidlOutHandles);
        return Void();
    }

    /* ----- IComposerClient@2.2 methods ----- */
    Return<void> getPerFrameMetadataKeys(Display display,
                                         getPerFrameMetadataKeys_cb _hidl_cb) override {
        if (display != kPrimaryDisplay) {
            _hidl_cb(Error::BAD_DISPLAY, {});
            return Void();
        }
        _hidl_cb(Error::UNSUPPORTED, {});
        return Void();
    }

    Return<void> getReadbackBufferAttributes(Display display,
                                             getReadbackBufferAttributes_cb _hidl_cb) override {
        if (display != kPrimaryDisplay) {
            _hidl_cb(Error::BAD_DISPLAY, PixelFormat11::RGBA_8888, Dataspace11::UNKNOWN);
            return Void();
        }
        _hidl_cb(Error::UNSUPPORTED, PixelFormat11::RGBA_8888, Dataspace11::UNKNOWN);
        return Void();
    }

    Return<void> getReadbackBufferFence(Display display,
                                        getReadbackBufferFence_cb _hidl_cb) override {
        if (display != kPrimaryDisplay) {
            _hidl_cb(Error::BAD_DISPLAY, hidl_handle());
            return Void();
        }
        _hidl_cb(Error::UNSUPPORTED, hidl_handle());
        return Void();
    }

    Return<Error> setReadbackBuffer(Display display, const hidl_handle&,
                                    const hidl_handle&) override {
        return (display != kPrimaryDisplay) ? Error::BAD_DISPLAY : Error::UNSUPPORTED;
    }

    Return<void> createVirtualDisplay_2_2(uint32_t, uint32_t, PixelFormat11, uint32_t,
                                          createVirtualDisplay_2_2_cb _hidl_cb) override {
        _hidl_cb(Error::NO_RESOURCES, 0, PixelFormat11::RGBA_8888);
        return Void();
    }

    Return<Error> getClientTargetSupport_2_2(Display display, uint32_t width, uint32_t height,
                                             PixelFormat11 format, Dataspace11) override {
        if (display != kPrimaryDisplay) return Error::BAD_DISPLAY;
        if (width != mDrm->width() || height != mDrm->height()) return Error::UNSUPPORTED;
        if (format != PixelFormat11::RGBA_8888 && format != PixelFormat11::RGBX_8888) {
            return Error::UNSUPPORTED;
        }
        return Error::NONE;
    }

    Return<Error> setPowerMode_2_2(Display display, IComposerClient22::PowerMode mode) override {
        if (display != kPrimaryDisplay) return Error::BAD_DISPLAY;
        return applyPowerRequest(classifyPowerMode<IComposerClient22::PowerMode>(mode));
    }

    Return<void> getColorModes_2_2(Display display, getColorModes_2_2_cb _hidl_cb) override {
        if (display != kPrimaryDisplay) {
            _hidl_cb(Error::BAD_DISPLAY, {});
            return Void();
        }
        hidl_vec<ColorMode11> modes = {ColorMode11::NATIVE};
        _hidl_cb(Error::NONE, modes);
        return Void();
    }

    Return<void> getRenderIntents(Display display, ColorMode11 mode,
                                  getRenderIntents_cb _hidl_cb) override {
        if (display != kPrimaryDisplay) {
            _hidl_cb(Error::BAD_DISPLAY, {});
            return Void();
        }
        if (mode != ColorMode11::NATIVE) {
            _hidl_cb(Error::UNSUPPORTED, {});
            return Void();
        }
        hidl_vec<RenderIntent11> intents = {RenderIntent11::COLORIMETRIC};
        _hidl_cb(Error::NONE, intents);
        return Void();
    }

    Return<Error> setColorMode_2_2(Display display, ColorMode11 mode,
                                   RenderIntent11 intent) override {
        if (display != kPrimaryDisplay) return Error::BAD_DISPLAY;
        if (mode != ColorMode11::NATIVE || intent != RenderIntent11::COLORIMETRIC) {
            return Error::UNSUPPORTED;
        }
        return Error::NONE;
    }

    Return<void> getDataspaceSaturationMatrix(Dataspace11 dataspace,
                                              getDataspaceSaturationMatrix_cb _hidl_cb) override {
        hidl_array<float, 4, 4> mat;
        for (size_t r = 0; r < 4; ++r) {
            for (size_t c = 0; c < 4; ++c) {
                mat[r][c] = (r == c) ? 1.0f : 0.0f;
            }
        }
        if (dataspace != Dataspace11::SRGB_LINEAR) {
            _hidl_cb(Error::BAD_PARAMETER, mat);
            return Void();
        }
        _hidl_cb(Error::NONE, mat);
        return Void();
    }

    Return<void> executeCommands_2_2(uint32_t inLength,
                                     const hidl_vec<hidl_handle>& inHandles,
                                     executeCommands_2_2_cb _hidl_cb) override {
        return executeCommands(inLength, inHandles, _hidl_cb);
    }

    /* ----- IComposerClient@2.3 methods (native setDisplayBrightness for LightsService!) ----- */
    Return<void> getDisplayIdentificationData(Display display,
                                              getDisplayIdentificationData_cb _hidl_cb) override {
        if (display != kPrimaryDisplay) {
            _hidl_cb(Error::BAD_DISPLAY, 0, {});
            return Void();
        }
        _hidl_cb(Error::UNSUPPORTED, 0, {});
        return Void();
    }

    Return<void> getReadbackBufferAttributes_2_3(
            Display display, getReadbackBufferAttributes_2_3_cb _hidl_cb) override {
        if (display != kPrimaryDisplay) {
            _hidl_cb(Error::BAD_DISPLAY, PixelFormat12::RGBA_8888, Dataspace12::UNKNOWN);
            return Void();
        }
        _hidl_cb(Error::UNSUPPORTED, PixelFormat12::RGBA_8888, Dataspace12::UNKNOWN);
        return Void();
    }

    Return<Error> getClientTargetSupport_2_3(Display display, uint32_t width, uint32_t height,
                                             PixelFormat12 format, Dataspace12) override {
        if (display != kPrimaryDisplay) return Error::BAD_DISPLAY;
        if (width != mDrm->width() || height != mDrm->height()) return Error::UNSUPPORTED;
        if (format != PixelFormat12::RGBA_8888 && format != PixelFormat12::RGBX_8888) {
            return Error::UNSUPPORTED;
        }
        return Error::NONE;
    }

    Return<void> getDisplayedContentSamplingAttributes(
            Display display, getDisplayedContentSamplingAttributes_cb _hidl_cb) override {
        if (display != kPrimaryDisplay) {
            _hidl_cb(Error::BAD_DISPLAY, PixelFormat12::RGBA_8888, Dataspace12::UNKNOWN, 0);
            return Void();
        }
        _hidl_cb(Error::UNSUPPORTED, PixelFormat12::RGBA_8888, Dataspace12::UNKNOWN, 0);
        return Void();
    }

    Return<Error> setDisplayedContentSamplingEnabled(
            Display display, DisplayedContentSampling,
            hidl_bitfield<FormatColorComponent>, uint64_t) override {
        return (display != kPrimaryDisplay) ? Error::BAD_DISPLAY : Error::UNSUPPORTED;
    }

    Return<void> getDisplayedContentSample(Display display, uint64_t, uint64_t,
                                           getDisplayedContentSample_cb _hidl_cb) override {
        if (display != kPrimaryDisplay) {
            _hidl_cb(Error::BAD_DISPLAY, 0, {}, {}, {}, {});
            return Void();
        }
        _hidl_cb(Error::UNSUPPORTED, 0, {}, {}, {}, {});
        return Void();
    }

    Return<void> executeCommands_2_3(uint32_t inLength,
                                     const hidl_vec<hidl_handle>& inHandles,
                                     executeCommands_2_3_cb _hidl_cb) override {
        return executeCommands(inLength, inHandles, _hidl_cb);
    }

    Return<void> getRenderIntents_2_3(Display display, ColorMode12 mode,
                                      getRenderIntents_2_3_cb _hidl_cb) override {
        if (display != kPrimaryDisplay) {
            _hidl_cb(Error::BAD_DISPLAY, {});
            return Void();
        }
        if (mode != ColorMode12::NATIVE) {
            _hidl_cb(Error::UNSUPPORTED, {});
            return Void();
        }
        hidl_vec<RenderIntent11> intents = {RenderIntent11::COLORIMETRIC};
        _hidl_cb(Error::NONE, intents);
        return Void();
    }

    Return<void> getColorModes_2_3(Display display, getColorModes_2_3_cb _hidl_cb) override {
        if (display != kPrimaryDisplay) {
            _hidl_cb(Error::BAD_DISPLAY, {});
            return Void();
        }
        hidl_vec<ColorMode12> modes = {ColorMode12::NATIVE};
        _hidl_cb(Error::NONE, modes);
        return Void();
    }

    Return<Error> setColorMode_2_3(Display display, ColorMode12 mode,
                                   RenderIntent11 intent) override {
        if (display != kPrimaryDisplay) return Error::BAD_DISPLAY;
        if (mode != ColorMode12::NATIVE || intent != RenderIntent11::COLORIMETRIC) {
            return Error::UNSUPPORTED;
        }
        return Error::NONE;
    }

    Return<void> getDisplayCapabilities(Display display,
                                        getDisplayCapabilities_cb _hidl_cb) override {
        if (display != kPrimaryDisplay) {
            _hidl_cb(Error::BAD_DISPLAY, {});
            return Void();
        }
        hidl_vec<DisplayCapability> caps = {DisplayCapability::BRIGHTNESS};
        _hidl_cb(Error::NONE, caps);
        return Void();
    }

    Return<void> getPerFrameMetadataKeys_2_3(
            Display display, getPerFrameMetadataKeys_2_3_cb _hidl_cb) override {
        if (display != kPrimaryDisplay) {
            _hidl_cb(Error::BAD_DISPLAY, {});
            return Void();
        }
        _hidl_cb(Error::UNSUPPORTED, {});
        return Void();
    }

    Return<void> getHdrCapabilities_2_3(Display display,
                                        getHdrCapabilities_2_3_cb _hidl_cb) override {
        if (display != kPrimaryDisplay) {
            _hidl_cb(Error::BAD_DISPLAY, {}, 0.0f, 0.0f, 0.0f);
            return Void();
        }
        _hidl_cb(Error::NONE, hidl_vec<Hdr12>(), 500.0f, 500.0f, 0.0f);
        return Void();
    }

    Return<void> getDisplayBrightnessSupport(
            Display display, getDisplayBrightnessSupport_cb _hidl_cb) override {
        if (display != kPrimaryDisplay) {
            _hidl_cb(Error::BAD_DISPLAY, false);
            return Void();
        }
        _hidl_cb(Error::NONE, true);
        return Void();
    }

    Return<Error> setDisplayBrightness(Display display, float brightness) override {
        if (display != kPrimaryDisplay) return Error::BAD_DISPLAY;
        if (std::isnan(brightness) || (brightness < 0.0f && brightness != -1.0f) || brightness > 1.0f) {
            return Error::BAD_PARAMETER;
        }
        const int level = mDrm->setDisplayBrightnessFloat(brightness);
        ALOGD("setDisplayBrightness(%.3f) -> requested level=%d (off=%d)",
              brightness, level, mDrm->isDisplayOff() ? 1 : 0);
        return (level >= 0) ? Error::NONE : Error::BAD_PARAMETER;
    }

    uint64_t presentedFrames() const { return mPresentedFrames.load(); }
    uint64_t failedFrames() const { return mFailedFrames.load(); }
    uint32_t lastStrideBytes() const { return mLastStrideBytes.load(); }
    bool usingCpuFallback() const {
        std::lock_guard<std::mutex> lk(mFallbackLock);
        return mForceCpuFallback;
    }

private:
    using CommandQueue = MessageQueue<uint32_t, kSynchronizedReadWrite>;

    struct ClientTargetSlot {
        native_handle_t* handle = nullptr;
        uint32_t stride_bytes = 0;
        bool stride_queried = false;
    };

    static void pushWord(std::vector<uint32_t>* out, uint32_t w) { out->push_back(w); }
    static void pushU64(std::vector<uint32_t>* out, uint64_t v) {
        out->push_back(static_cast<uint32_t>(v & 0xffffffffu));
        out->push_back(static_cast<uint32_t>(v >> 32));
    }
    static uint32_t makeCmdHeader(Command cmd, uint32_t payload_words) {
        return static_cast<uint32_t>(cmd) | (payload_words & static_cast<uint32_t>(Command::LENGTH_MASK));
    }

    static const native_handle_t* getHandleAt(const hidl_vec<hidl_handle>& handles, int32_t idx) {
        if (idx < 0 || static_cast<size_t>(idx) >= handles.size()) return nullptr;
        return handles[static_cast<size_t>(idx)].getNativeHandle();
    }

    void clearClientTargetSlotsLocked() {
        for (auto& s : mClientTargetSlots) {
            if (s.handle) {
                native_handle_close(s.handle);
                native_handle_delete(s.handle);
                s.handle = nullptr;
            }
            s.stride_bytes = 0;
            s.stride_queried = false;
        }
        mClientTargetSlots.clear();
        mCurrentClientTarget = nullptr;
        mCurrentClientTargetSlot = -1;
    }

    void clearClientTargetSlots() {
        std::lock_guard<std::mutex> qlock(mQueueLock);
        std::lock_guard<std::mutex> lock(mStateLock);
        clearClientTargetSlotsLocked();
    }

    uint32_t queryPlaneLayoutStrideBytes(void* imported, uint32_t fallback_stride) {
        if (!mMapper || !imported) return fallback_stride;
        Mapper4::MetadataType meta_type{kGralloc4StandardMetadataType, kStandardMetadataPlaneLayouts};
        Mapper4Error get_err = Mapper4Error::UNSUPPORTED;
        hidl_vec<uint8_t> encoded;
        auto ret = mMapper->get(imported, meta_type, [&](Mapper4Error e, const hidl_vec<uint8_t>& out) {
            get_err = e;
            encoded = out;
        });
        if (!ret.isOk() || get_err != Mapper4Error::NONE) {
            return fallback_stride;
        }
        uint32_t stride_bytes = 0;
        if (decodePlaneLayoutsFirstStrideBytes(encoded, &stride_bytes) && stride_bytes >= fallback_stride) {
            return stride_bytes;
        }
        return fallback_stride;
    }

    void emitValidateDisplayResponse(std::vector<uint32_t>* outBuf) {
        /* Force CLIENT composition for all non-CLIENT layers so Mali-G68 composites */
        std::vector<Layer> changed;
        {
            std::lock_guard<std::mutex> lock(mStateLock);
            for (const auto& kv : mLayerComp) {
                if (kv.second != Composition::CLIENT) {
                    changed.push_back(kv.first);
                }
            }
        }
        pushWord(outBuf, makeCmdHeader(Command::SELECT_DISPLAY, 2));
        pushU64(outBuf, mSelectedDisplay);
        if (!changed.empty()) {
            pushWord(outBuf, makeCmdHeader(Command::SET_CHANGED_COMPOSITION_TYPES,
                                           static_cast<uint32_t>(changed.size() * 3)));
            for (Layer l : changed) {
                pushU64(outBuf, l);
                pushWord(outBuf, static_cast<uint32_t>(Composition::CLIENT));
            }
        }
        pushWord(outBuf, makeCmdHeader(Command::SET_DISPLAY_REQUESTS, 1));
        pushWord(outBuf, 0); /* No extra display/layer requests */
    }

    /* Called under mQueueLock from executeCommands(PRESENT_DISPLAY). */
    bool presentClientTarget(int32_t slot_idx, const native_handle_t* h, int acquire_fence_fd) {
        if (acquire_fence_fd >= 0) {
            sync_wait(acquire_fence_fd, 3000);
        }
        if (mDrm->isDisplayOff()) {
            return true;
        }
        if (mDrm->fd() < 0) {
            mDrm->init();
        }
        if (mDrm->fd() < 0 || !h || h->numFds < 1) {
            mFailedFrames.fetch_add(1);
            return false;
        }

        uint32_t w = mDrm->width();
        uint32_t ht = mDrm->height();
        uint32_t stride_bytes = w * 4;
        bool need_stride_query = false;
        {
            std::lock_guard<std::mutex> lock(mStateLock);
            if (slot_idx >= 0 && static_cast<size_t>(slot_idx) < mClientTargetSlots.size()) {
                const auto& slot = mClientTargetSlots[static_cast<size_t>(slot_idx)];
                if (slot.stride_queried && slot.stride_bytes > 0) {
                    stride_bytes = slot.stride_bytes;
                } else {
                    need_stride_query = true;
                }
            } else {
                need_stride_query = true;
            }
        }

        if (!mMapper) {
            mMapper = Mapper4::getService();
        }

        void* imported = nullptr;
        auto importIfNeeded = [&]() -> bool {
            if (imported) return true;
            if (!mMapper) return false;
            Mapper4Error imp_err = Mapper4Error::UNSUPPORTED;
            auto imp_ret = mMapper->importBuffer(hidl_handle(h), [&](Mapper4Error e, void* buf) {
                imp_err = e;
                imported = buf;
            });
            if (!imp_ret.isOk() || imp_err != Mapper4Error::NONE || !imported) {
                imported = nullptr;
                return false;
            }
            return true;
        };
        auto releaseImported = [&]() {
            if (imported && mMapper) {
                auto free_ret = mMapper->freeBuffer(imported);
                (void)free_ret.isOk();
                imported = nullptr;
            }
        };

        /* Query real aligned byte stride (e.g. 2048 B for 480x480 RGBA_8888 on SM-L705F Mali-G68)
         * once per client-target buffer slot via Gralloc4 PLANE_LAYOUTS and cache it. */
        if (need_stride_query && importIfNeeded()) {
            stride_bytes = queryPlaneLayoutStrideBytes(imported, w * 4);
            std::lock_guard<std::mutex> lock(mStateLock);
            if (slot_idx >= 0 && static_cast<size_t>(slot_idx) < mClientTargetSlots.size()) {
                auto& slot = mClientTargetSlots[static_cast<size_t>(slot_idx)];
                slot.stride_bytes = stride_bytes;
                slot.stride_queried = true;
            }
            ALOGI("ClientTarget slot %d resolved stride_bytes=%u (%ux%u)", slot_idx, stride_bytes, w, ht);
        }
        mLastStrideBytes.store(stride_bytes);

        /* 1. Try direct zero-copy Exynos DRM PRIME scanout with exact aligned pitch.
         * Never latch CPU fallback permanently on a single transient modeset-race error:
         * require 3 consecutive PRIME failures to engage CPU fallback, and re-probe PRIME
         * periodically (every 180 frames) and on every display wake. */
        bool tryPrime = false;
        {
            std::lock_guard<std::mutex> flk(mFallbackLock);
            tryPrime = !mForceCpuFallback || (mCpuFallbackFrames >= kCpuFallbackRetryFrames);
        }
        if (tryPrime) {
            if (mDrm->presentDmaBuf(h->data[0], w, ht, stride_bytes)) {
                bool wasFallback = false;
                uint32_t prevFallbackFrames = 0u;
                {
                    std::lock_guard<std::mutex> flk(mFallbackLock);
                    wasFallback = mForceCpuFallback;
                    prevFallbackFrames = mCpuFallbackFrames;
                    mForceCpuFallback = false;
                    mConsecDmaBufFails = 0u;
                    mCpuFallbackFrames = 0u;
                }
                if (wasFallback) {
                    ALOGI("Recovered PRIME zero-copy scanout after %u CPU fallback frames", prevFallbackFrames);
                }
                releaseImported();
                uint64_t n = mPresentedFrames.fetch_add(1) + 1;
                if (n <= 3 || (n % 300) == 0) {
                    ALOGI("Presented frame #%llu via PRIME zero-copy (slot=%d stride=%u)",
                          static_cast<unsigned long long>(n), slot_idx, stride_bytes);
                }
                return true;
            }
            {
                std::lock_guard<std::mutex> flk(mFallbackLock);
                if (mForceCpuFallback) {
                    mCpuFallbackFrames = 0u;
                } else {
                    ++mConsecDmaBufFails;
                }
            }
        }

        /* 2. Automatic fallback: lock via SM-L705F passthrough IMapper@4.0 -> copy to dumb FB */
        if (importIfNeeded()) {
            Mapper4::Rect region{0, 0, static_cast<int32_t>(w), static_cast<int32_t>(ht)};
            void* mapped = nullptr;
            Mapper4Error lock_err = Mapper4Error::UNSUPPORTED;
            hidl_handle empty_fence;
            auto lock_ret = mMapper->lock(
                imported,
                static_cast<uint64_t>(android::hardware::graphics::common::V1_0::BufferUsage::CPU_READ_OFTEN),
                region, empty_fence,
                [&](Mapper4Error e, void* data) {
                    lock_err = e;
                    mapped = data;
                });
            bool presented = false;
            if (lock_ret.isOk() && lock_err == Mapper4Error::NONE && mapped) {
                presented = mDrm->presentCpuBuffer(static_cast<const uint8_t*>(mapped), w, ht, stride_bytes);
                /* Per HIDL IMapper::unlock contract (AOSP Gralloc4.cpp:377-393 & SM-L705F
                 * arm::mapper::common::unlock), releaseFence lifetime is owned by the callee's
                 * temporary hidl_handle; wait on any valid fence without closing the borrowed FD. */
                auto unlock_ret = mMapper->unlock(imported, [&](Mapper4Error, const hidl_handle& releaseFence) {
                    if (const native_handle_t* fh = releaseFence.getNativeHandle()) {
                        if (fh->numFds >= 1 && fh->data[0] >= 0) {
                            sync_wait(fh->data[0], 1000);
                        }
                    }
                });
                (void)unlock_ret.isOk();
            }
            releaseImported();
            if (presented) {
                uint32_t consecFails = 0u;
                {
                    std::lock_guard<std::mutex> flk(mFallbackLock);
                    if (mConsecDmaBufFails >= kDmaBufFailThreshold) {
                        mForceCpuFallback = true;
                    }
                    if (mForceCpuFallback) {
                        ++mCpuFallbackFrames;
                    }
                    consecFails = mConsecDmaBufFails;
                }
                uint64_t n = mPresentedFrames.fetch_add(1) + 1;
                if (n <= 3 || (n % 300) == 0) {
                    ALOGI("Presented frame #%llu via CPU dumb-FB fallback (slot=%d stride=%u consecFails=%u)",
                          static_cast<unsigned long long>(n), slot_idx, stride_bytes, consecFails);
                }
                return true;
            }
        }
        releaseImported();
        uint64_t fail_n = mFailedFrames.fetch_add(1) + 1;
        if (fail_n <= 5 || (fail_n % 120) == 0) {
            ALOGE("presentClientTarget failed #%llu (slot=%d fd=%d stride=%u mapper=%p)",
                  static_cast<unsigned long long>(fail_n), slot_idx, h->data[0], stride_bytes,
                  mMapper.get());
        }
        return false;
    }

    void processCommandBuffer(const std::vector<uint32_t>& inBuf,
                              const hidl_vec<hidl_handle>& inHandles,
                              std::vector<uint32_t>* outBuf,
                              std::vector<hidl_handle>* outHandles) {
        (void)outHandles;
        size_t pos = 0;
        uint32_t cmd_idx = 0;
        while (pos < inBuf.size()) {
            uint32_t hdr = inBuf[pos++];
            uint32_t len = hdr & static_cast<uint32_t>(Command::LENGTH_MASK);
            Command op = static_cast<Command>(hdr & ~static_cast<uint32_t>(Command::LENGTH_MASK));
            if (pos + len > inBuf.size()) {
                ALOGE("Truncated composer command 0x%x (len=%u)", static_cast<uint32_t>(op), len);
                break;
            }
            const uint32_t* p = inBuf.data() + pos;

            switch (op) {
                case Command::SELECT_DISPLAY:
                    if (len >= 2) {
                        mSelectedDisplay = static_cast<uint64_t>(p[0]) | (static_cast<uint64_t>(p[1]) << 32);
                    }
                    break;
                case Command::SELECT_LAYER:
                    if (len >= 2) {
                        mSelectedLayer = static_cast<uint64_t>(p[0]) | (static_cast<uint64_t>(p[1]) << 32);
                    }
                    break;
                case Command::SET_LAYER_COMPOSITION_TYPE:
                    if (len >= 1) {
                        std::lock_guard<std::mutex> lock(mStateLock);
                        mLayerComp[mSelectedLayer] = static_cast<Composition>(p[0]);
                    }
                    break;
                case Command::SET_CLIENT_TARGET:
                    if (len >= 3) {
                        uint32_t slot = p[0];
                        int32_t h_idx = static_cast<int32_t>(p[1]);
                        int32_t fence_idx = static_cast<int32_t>(p[2]);
                        std::lock_guard<std::mutex> lock(mStateLock);
                        if (slot >= mClientTargetSlots.size()) {
                            mClientTargetSlots.resize(slot + 1);
                        }
                        if (h_idx >= 0) {
                            const native_handle_t* src = getHandleAt(inHandles, h_idx);
                            if (src) {
                                if (mClientTargetSlots[slot].handle) {
                                    native_handle_close(mClientTargetSlots[slot].handle);
                                    native_handle_delete(mClientTargetSlots[slot].handle);
                                }
                                mClientTargetSlots[slot].handle = native_handle_clone(src);
                                mClientTargetSlots[slot].stride_bytes = 0;
                                mClientTargetSlots[slot].stride_queried = false;
                            }
                            mCurrentClientTarget = mClientTargetSlots[slot].handle;
                            mCurrentClientTargetSlot = static_cast<int32_t>(slot);
                        } else if (h_idx == static_cast<int32_t>(HandleIndex::CACHED)) {
                            mCurrentClientTarget = mClientTargetSlots[slot].handle;
                            mCurrentClientTargetSlot = static_cast<int32_t>(slot);
                        } else {
                            /* HandleIndex::EMPTY (-1): clear active client target */
                            mCurrentClientTarget = nullptr;
                            mCurrentClientTargetSlot = -1;
                        }
                        if (mCurrentAcquireFence >= 0) {
                            close(mCurrentAcquireFence);
                            mCurrentAcquireFence = -1;
                        }
                        if (fence_idx >= 0) {
                            const native_handle_t* fh = getHandleAt(inHandles, fence_idx);
                            if (fh && fh->numFds > 0 && fh->data[0] >= 0) {
                                mCurrentAcquireFence = dup(fh->data[0]);
                            }
                        }
                    }
                    break;
                case Command::VALIDATE_DISPLAY: {
                    emitValidateDisplayResponse(outBuf);
                    break;
                }
                case Command::PRESENT_OR_VALIDATE_DISPLAY: {
                    /* Android 11 SurfaceFlinger sends PRESENT_OR_VALIDATE_DISPLAY instead of
                     * VALIDATE_DISPLAY. Since we composite all layers via CLIENT (Mali-G68),
                     * emit the validate response followed by SET_PRESENT_OR_VALIDATE_DISPLAY_RESULT(0)
                     * (0 = Validated, instructing SF to composite clientTarget and call PRESENT_DISPLAY). */
                    emitValidateDisplayResponse(outBuf);
                    pushWord(outBuf, makeCmdHeader(Command::SET_PRESENT_OR_VALIDATE_DISPLAY_RESULT, 1));
                    pushWord(outBuf, 0u);
                    break;
                }
                case Command::ACCEPT_DISPLAY_CHANGES: {
                    std::lock_guard<std::mutex> lock(mStateLock);
                    for (auto& kv : mLayerComp) {
                        kv.second = Composition::CLIENT;
                    }
                    break;
                }
                case Command::PRESENT_DISPLAY: {
                    const native_handle_t* target = nullptr;
                    int32_t slot_idx = -1;
                    int fence_fd = -1;
                    {
                        std::lock_guard<std::mutex> lock(mStateLock);
                        target = mCurrentClientTarget;
                        slot_idx = mCurrentClientTargetSlot;
                        fence_fd = mCurrentAcquireFence;
                        mCurrentAcquireFence = -1;
                    }
                    if (target) {
                        presentClientTarget(slot_idx, target, fence_fd);
                    }
                    if (fence_fd >= 0) close(fence_fd);

                    pushWord(outBuf, makeCmdHeader(Command::SELECT_DISPLAY, 2));
                    pushU64(outBuf, mSelectedDisplay);
                    pushWord(outBuf, makeCmdHeader(Command::SET_PRESENT_FENCE, 1));
                    pushWord(outBuf, static_cast<uint32_t>(HandleIndex::EMPTY)); /* Immediate present */
                    pushWord(outBuf, makeCmdHeader(Command::SET_RELEASE_FENCES, 0));
                    break;
                }
                default:
                    /* Safely acknowledge all other layer/display state commands */
                    break;
            }
            pos += len;
            cmd_idx++;
        }
    }

    Error applyPowerRequest(DisplayPowerRequest request) {
        std::lock_guard<std::mutex> lock(mPowerModeLock);
        if (request == DisplayPowerRequest::Unsupported) {
            // getDozeSupport=false: do not pretend DIM/ON is hardware doze.
            return Error::UNSUPPORTED;
        }
        if (request == DisplayPowerRequest::Off) {
            mVsyncPump.setDisplayActive(false);
            return mDrm->setPowerOff() ? Error::NONE : Error::NO_RESOURCES;
        }
        const bool ok = mDrm->setPowerOn(false);
        if (ok) {
            std::lock_guard<std::mutex> flk(mFallbackLock);
            mForceCpuFallback = false;
            mConsecDmaBufFails = 0u;
            mCpuFallbackFrames = 0u;
        }
        mVsyncPump.setDisplayActive(ok && !mDrm->isDisplayOff());
        return ok ? Error::NONE : Error::NO_RESOURCES;
    }

    void dispatchVsync() {
        if (mDrm->isDisplayOff()) return;
        struct timespec ts{};
        clock_gettime(CLOCK_MONOTONIC, &ts);
        const int64_t now = static_cast<int64_t>(ts.tv_sec) * 1000000000LL + ts.tv_nsec;
        sp<IComposerCallback> cb;
        {
            std::lock_guard<std::mutex> cblock(mCbLock);
            cb = mCallback;
        }
        if (cb) {
            auto r = cb->onVsync(kPrimaryDisplay, now);
            (void)r.isOk();
        }
    }

    std::shared_ptr<DrmDisplay> mDrm;
    sp<Mapper4> mMapper;
    std::mutex mCbLock;
    sp<IComposerCallback> mCallback;
    std::mutex mQueueLock;
    std::unique_ptr<CommandQueue> mInQueue;
    std::unique_ptr<CommandQueue> mOutQueue;
    bool mOutQueueSent = false;

    std::mutex mStateLock;
    Layer mNextLayerId = 1;
    std::map<Layer, Composition> mLayerComp;
    std::vector<ClientTargetSlot> mClientTargetSlots;
    native_handle_t* mCurrentClientTarget = nullptr;
    int32_t mCurrentClientTargetSlot = -1;
    int mCurrentAcquireFence = -1;
    Display mSelectedDisplay = kPrimaryDisplay;
    Layer mSelectedLayer = 0;
    static constexpr uint32_t kDmaBufFailThreshold = 3u;
    static constexpr uint32_t kCpuFallbackRetryFrames = 180u;
    mutable std::mutex mFallbackLock;
    bool mForceCpuFallback = false;
    uint32_t mConsecDmaBufFails = 0u;
    uint32_t mCpuFallbackFrames = 0u;
    std::atomic<uint64_t> mPresentedFrames{0};
    std::atomic<uint64_t> mFailedFrames{0};
    std::atomic<uint32_t> mLastStrideBytes{0};

    std::mutex mPowerModeLock;
    VsyncPump mVsyncPump;
};

/* =========================================================================
 * HIDL IComposer@2.3 Service Root (registers @2.3, @2.2, and @2.1)
 * ========================================================================= */
class ComposerDrmService : public IComposer23 {
public:
    explicit ComposerDrmService(std::shared_ptr<DrmDisplay> drm) : mDrm(std::move(drm)) {}

    Return<void> getCapabilities(getCapabilities_cb _hidl_cb) override {
        _hidl_cb(hidl_vec<Capability>());
        return Void();
    }

    Return<void> dumpDebugInfo(dumpDebugInfo_cb _hidl_cb) override {
        uint64_t ok_frames = 0, fail_frames = 0;
        uint32_t stride = 0;
        bool cpu_fb = false;
        {
            std::lock_guard<std::mutex> lock(mClientLock);
            sp<ComposerDrmClient> c = mClient.promote();
            if (c) {
                ok_frames = c->presentedFrames();
                fail_frames = c->failedFrames();
                stride = c->lastStrideBytes();
                cpu_fb = c->usingCpuFallback();
            }
        }
        char buf[384];
        std::snprintf(buf, sizeof(buf),
                      "oww251-composer-drm@2.3: %ux%u @ %d ns (Exynos W1000 /dev/dri/card0, fd=%d, "
                      "power=%s, bl=%d, frames=%llu, failed=%llu, stride=%u, path=%s)\n",
                      mDrm->width(), mDrm->height(), mDrm->vsyncPeriodNs(), mDrm->fd(),
                      mDrm->isDisplayOff() ? "off" : "on",
                      mDrm->lastBrightnessLevel(),
                      static_cast<unsigned long long>(ok_frames),
                      static_cast<unsigned long long>(fail_frames),
                      stride, cpu_fb ? "cpu-dumb" : "prime-zc");
        _hidl_cb(hidl_string(buf));
        return Void();
    }

    Return<void> createClient(createClient_cb _hidl_cb) override {
        std::lock_guard<std::mutex> lock(mClientLock);
        if (mDrm->fd() < 0) {
            mDrm->init();
        }
        sp<ComposerDrmClient> client = new ComposerDrmClient(mDrm);
        mClient = client;
        _hidl_cb(Error::NONE, client);
        return Void();
    }

    Return<void> createClient_2_3(createClient_2_3_cb _hidl_cb) override {
        std::lock_guard<std::mutex> lock(mClientLock);
        if (mDrm->fd() < 0) {
            mDrm->init();
        }
        sp<ComposerDrmClient> client = new ComposerDrmClient(mDrm);
        mClient = client;
        _hidl_cb(Error::NONE, client);
        return Void();
    }

private:
    std::shared_ptr<DrmDisplay> mDrm;
    std::mutex mClientLock;
    android::wp<ComposerDrmClient> mClient;
};

static int runPlaneLayoutsDecodeSelfTest() {
    /* Encode a canonical Gralloc4 PLANE_LAYOUTS payload representing SM-L705F Mali-G68
     * 480x480 RGBA_8888 (256-byte aligned row pitch = 2048 B / 512 px). */
    std::vector<uint8_t> raw;
    auto pushI64 = [&](int64_t v) {
        const uint8_t* p = reinterpret_cast<const uint8_t*>(&v);
        raw.insert(raw.end(), p, p + sizeof(v));
    };
    auto pushStr = [&](const char* s) {
        int64_t len = static_cast<int64_t>(std::strlen(s));
        pushI64(len);
        raw.insert(raw.end(), s, s + len);
    };

    pushStr(kGralloc4StandardMetadataType);
    pushI64(kStandardMetadataPlaneLayouts);
    pushI64(1); /* 1 plane */
    pushI64(4); /* R, G, B, A components */
    for (int i = 0; i < 4; i++) {
        pushStr("android.hardware.graphics.common.PlaneLayoutComponentType");
        pushI64(10 + i);
        pushI64(i * 8);
        pushI64(8);
    }
    pushI64(0);          /* offsetInBytes */
    pushI64(32);         /* sampleIncrementInBits */
    pushI64(2048);       /* strideInBytes (SM-L705F 256B aligned 480*4 -> 2048) */
    pushI64(480);        /* widthInSamples */
    pushI64(480);        /* heightInSamples */
    pushI64(2048 * 480); /* totalSizeInBytes */
    pushI64(1);          /* horizontalSubsampling */
    pushI64(1);          /* verticalSubsampling */

    hidl_vec<uint8_t> vec;
    vec.setToExternal(raw.data(), raw.size());
    uint32_t got_stride = 0;
    if (!decodePlaneLayoutsFirstStrideBytes(vec, &got_stride) || got_stride != 2048) {
        std::fprintf(stderr, "[FAIL] decodePlaneLayoutsFirstStrideBytes got=%u want=2048\n", got_stride);
        return 1;
    }
    return 0;
}

static int runFmqProtocolSelfTest(const std::shared_ptr<DrmDisplay>& drm) {
    using Cmd = IComposerClient::Command;
    using Comp = IComposerClient::Composition;
    using Q = MessageQueue<uint32_t, kSynchronizedReadWrite>;

    sp<ComposerDrmClient> client = new ComposerDrmClient(drm);
    auto inQ = createCommandQueue(4096);
    if (!inQ || !inQ->isValid()) {
        std::fprintf(stderr, "[FAIL] FMQ input queue creation failed\n");
        return 1;
    }
    if (client->setInputCommandQueue(*inQ->getDesc()) != Error::NONE) {
        std::fprintf(stderr, "[FAIL] setInputCommandQueue failed\n");
        return 1;
    }

    /* Create a layer and mark it DEVICE composition */
    Layer layer = 0;
    Error layer_err = Error::NO_RESOURCES;
    client->createLayer(kPrimaryDisplay, 4, [&](Error e, Layer l) {
        layer_err = e;
        layer = l;
    });
    if (layer_err != Error::NONE || layer == 0) {
        std::fprintf(stderr, "[FAIL] createLayer failed err=%d\n", static_cast<int>(layer_err));
        return 1;
    }

    auto mkHdr = [](Cmd c, uint32_t n) -> uint32_t {
        return static_cast<uint32_t>(c) | (n & static_cast<uint32_t>(Cmd::LENGTH_MASK));
    };
    auto appendU64 = [](std::vector<uint32_t>* v, uint64_t x) {
        v->push_back(static_cast<uint32_t>(x & 0xffffffffu));
        v->push_back(static_cast<uint32_t>(x >> 32));
    };

    /* Step 1: Send PRESENT_OR_VALIDATE_DISPLAY for DEVICE layer; verify outQueueChanged == true */
    std::vector<uint32_t> cmd1;
    cmd1.push_back(mkHdr(Cmd::SELECT_DISPLAY, 2));
    appendU64(&cmd1, kPrimaryDisplay);
    cmd1.push_back(mkHdr(Cmd::SELECT_LAYER, 2));
    appendU64(&cmd1, layer);
    cmd1.push_back(mkHdr(Cmd::SET_LAYER_COMPOSITION_TYPE, 1));
    cmd1.push_back(static_cast<uint32_t>(Comp::DEVICE));
    cmd1.push_back(mkHdr(Cmd::PRESENT_OR_VALIDATE_DISPLAY, 0));

    if (!inQ->write(cmd1.data(), cmd1.size())) {
        std::fprintf(stderr, "[FAIL] inQ->write(cmd1) failed\n");
        return 1;
    }

    Error exec_err = Error::NO_RESOURCES;
    bool out_changed = false;
    uint32_t out_len = 0;
    client->executeCommands(static_cast<uint32_t>(cmd1.size()), {},
                            [&](Error e, bool changed, uint32_t len, const hidl_vec<hidl_handle>&) {
                                exec_err = e;
                                out_changed = changed;
                                out_len = len;
                            });
    if (exec_err != Error::NONE || !out_changed || out_len == 0) {
        std::fprintf(stderr, "[FAIL] cmd1 executeCommands err=%d outChanged=%d outLen=%u\n",
                     static_cast<int>(exec_err), out_changed ? 1 : 0, out_len);
        return 1;
    }

    /* Emulate SurfaceFlinger: call getOutputCommandQueue() ONLY after outQueueChanged == true */
    std::unique_ptr<Q> readerQ;
    Error outq_err = Error::NO_RESOURCES;
    client->getOutputCommandQueue([&](Error e, const MQDescriptorSync<uint32_t>& desc) {
        outq_err = e;
        if (e == Error::NONE) {
            readerQ = std::make_unique<Q>(desc, false);
        }
    });
    if (outq_err != Error::NONE || !readerQ || !readerQ->isValid()) {
        std::fprintf(stderr, "[FAIL] getOutputCommandQueue failed err=%d\n", static_cast<int>(outq_err));
        return 1;
    }

    std::vector<uint32_t> resp1(out_len);
    if (!readerQ->read(resp1.data(), out_len)) {
        std::fprintf(stderr, "[FAIL] readerQ->read(resp1, %u) failed\n", out_len);
        return 1;
    }
    bool saw_changed_client = false;
    bool saw_pov_validated = false;
    for (size_t pos = 0; pos < resp1.size();) {
        uint32_t h = resp1[pos++];
        uint32_t l = h & static_cast<uint32_t>(Cmd::LENGTH_MASK);
        Cmd op = static_cast<Cmd>(h & ~static_cast<uint32_t>(Cmd::LENGTH_MASK));
        if (pos + l > resp1.size()) {
            std::fprintf(stderr, "[FAIL] malformed resp1 opcode=0x%x len=%u\n", static_cast<uint32_t>(op), l);
            return 1;
        }
        if (op == Cmd::SET_CHANGED_COMPOSITION_TYPES && l == 3) {
            uint64_t rl = static_cast<uint64_t>(resp1[pos]) | (static_cast<uint64_t>(resp1[pos + 1]) << 32);
            uint32_t rc = resp1[pos + 2];
            if (rl == layer && rc == static_cast<uint32_t>(Comp::CLIENT)) saw_changed_client = true;
        } else if (op == Cmd::SET_PRESENT_OR_VALIDATE_DISPLAY_RESULT && l == 1) {
            if (resp1[pos] == 0u) saw_pov_validated = true;
        }
        pos += l;
    }
    if (!saw_changed_client || !saw_pov_validated) {
        std::fprintf(stderr, "[FAIL] resp1 missing expected commands (changed=%d pov=%d)\n",
                     saw_changed_client ? 1 : 0, saw_pov_validated ? 1 : 0);
        return 1;
    }

    /* Step 2: ACCEPT_DISPLAY_CHANGES + PRESENT_DISPLAY -> outQueueChanged must be false */
    std::vector<uint32_t> cmd2;
    cmd2.push_back(mkHdr(Cmd::SELECT_DISPLAY, 2));
    appendU64(&cmd2, kPrimaryDisplay);
    cmd2.push_back(mkHdr(Cmd::ACCEPT_DISPLAY_CHANGES, 0));
    cmd2.push_back(mkHdr(Cmd::PRESENT_DISPLAY, 0));
    if (!inQ->write(cmd2.data(), cmd2.size())) {
        std::fprintf(stderr, "[FAIL] inQ->write(cmd2) failed\n");
        return 1;
    }
    client->executeCommands(static_cast<uint32_t>(cmd2.size()), {},
                            [&](Error e, bool changed, uint32_t len, const hidl_vec<hidl_handle>&) {
                                exec_err = e;
                                out_changed = changed;
                                out_len = len;
                            });
    if (exec_err != Error::NONE || out_changed || out_len == 0) {
        std::fprintf(stderr, "[FAIL] cmd2 executeCommands err=%d outChanged=%d outLen=%u\n",
                     static_cast<int>(exec_err), out_changed ? 1 : 0, out_len);
        return 1;
    }
    /* Deliberately leave resp2 unread, then run cmd3 to verify stale ring-buffer draining */
    std::vector<uint32_t> cmd3;
    cmd3.push_back(mkHdr(Cmd::SELECT_DISPLAY, 2));
    appendU64(&cmd3, kPrimaryDisplay);
    cmd3.push_back(mkHdr(Cmd::PRESENT_OR_VALIDATE_DISPLAY, 0));
    if (!inQ->write(cmd3.data(), cmd3.size())) {
        std::fprintf(stderr, "[FAIL] inQ->write(cmd3) failed\n");
        return 1;
    }
    client->executeCommands(static_cast<uint32_t>(cmd3.size()), {},
                            [&](Error e, bool changed, uint32_t len, const hidl_vec<hidl_handle>&) {
                                exec_err = e;
                                out_changed = changed;
                                out_len = len;
                            });
    if (exec_err != Error::NONE || out_changed || out_len == 0) {
        std::fprintf(stderr, "[FAIL] cmd3 executeCommands err=%d outChanged=%d outLen=%u\n",
                     static_cast<int>(exec_err), out_changed ? 1 : 0, out_len);
        return 1;
    }
    std::vector<uint32_t> resp3(out_len);
    if (!readerQ->read(resp3.data(), out_len) || readerQ->availableToRead() != 0) {
        std::fprintf(stderr, "[FAIL] stale-drain readerQ->read(resp3, %u) failed (rem=%zu)\n",
                     out_len, readerQ->availableToRead());
        return 1;
    }
    bool resp3_pov = false, resp3_changed = false;
    for (size_t pos = 0; pos < resp3.size();) {
        uint32_t h = resp3[pos++];
        uint32_t l = h & static_cast<uint32_t>(Cmd::LENGTH_MASK);
        Cmd op = static_cast<Cmd>(h & ~static_cast<uint32_t>(Cmd::LENGTH_MASK));
        if (pos + l > resp3.size()) return 1;
        if (op == Cmd::SET_CHANGED_COMPOSITION_TYPES) resp3_changed = true;
        if (op == Cmd::SET_PRESENT_OR_VALIDATE_DISPLAY_RESULT && l == 1 && resp3[pos] == 0u) {
            resp3_pov = true;
        }
        pos += l;
    }
    if (!resp3_pov || resp3_changed) {
        std::fprintf(stderr, "[FAIL] resp3 unexpected (pov=%d changed=%d)\n",
                     resp3_pov ? 1 : 0, resp3_changed ? 1 : 0);
        return 1;
    }

    /* Step 3: Explicit self-test DRM mock acknowledges OFF, DOZE, and DOZE_SUSPEND;
     * ON_SUSPEND stays UNSUPPORTED so Watchface DOZE always powers off CRTC cleanly. */
    if (drm->isDisplayOff()) {
        std::fprintf(stderr, "[FAIL] initial isDisplayOff() expected false\n");
        return 1;
    }
    bool dozeSupported = true;
    client->getDozeSupport(kPrimaryDisplay, [&](Error e, bool support) {
        dozeSupported = (e != Error::NONE || support);
    });
    if (dozeSupported) {
        std::fprintf(stderr, "[FAIL] getDozeSupport expected false\n");
        return 1;
    }
    if (client->setPowerMode(kPrimaryDisplay, IComposerClient::PowerMode::DOZE) != Error::NONE ||
        !drm->isDisplayOff()) {
        std::fprintf(stderr, "[FAIL] setPowerMode(DOZE) must power off display cleanly\n");
        return 1;
    }
    if (client->setPowerMode(kPrimaryDisplay, IComposerClient::PowerMode::ON) != Error::NONE ||
        drm->isDisplayOff()) {
        std::fprintf(stderr, "[FAIL] setPowerMode(ON) after DOZE failed\n");
        return 1;
    }
    if (client->setPowerMode_2_2(kPrimaryDisplay, IComposerClient22::PowerMode::DOZE_SUSPEND) != Error::NONE ||
        !drm->isDisplayOff()) {
        std::fprintf(stderr, "[FAIL] setPowerMode_2_2(DOZE_SUSPEND) must power off display cleanly\n");
        return 1;
    }
    if (client->setPowerMode_2_2(kPrimaryDisplay, IComposerClient22::PowerMode::ON_SUSPEND) != Error::UNSUPPORTED ||
        !drm->isDisplayOff()) {
        std::fprintf(stderr, "[FAIL] unsupported ON_SUSPEND must leave OFF request intact\n");
        return 1;
    }
    if (client->setPowerMode(kPrimaryDisplay, IComposerClient::PowerMode::ON) != Error::NONE ||
        drm->isDisplayOff()) {
        std::fprintf(stderr, "[FAIL] setPowerMode(ON) after ON_SUSPEND failed\n");
        return 1;
    }
    if (client->setPowerMode(kPrimaryDisplay, IComposerClient::PowerMode::OFF) != Error::NONE ||
        !drm->isDisplayOff() ||
        client->setPowerMode(kPrimaryDisplay, IComposerClient::PowerMode::ON) != Error::NONE ||
        drm->isDisplayOff()) {
        std::fprintf(stderr, "[FAIL] setPowerMode(OFF->ON) round-trip failed\n");
        return 1;
    }

    /* Step 4: Verify composer@2.3 brightness capability & calibrated setDisplayBrightness */
    bool brSupport = false;
    Error brErr = Error::UNSUPPORTED;
    client->getDisplayBrightnessSupport(kPrimaryDisplay, [&](Error e, bool sup) {
        brErr = e;
        brSupport = sup;
    });
    if (brErr != Error::NONE || !brSupport) {
        std::fprintf(stderr, "[FAIL] getDisplayBrightnessSupport err=%d sup=%d\n",
                     static_cast<int>(brErr), brSupport ? 1 : 0);
        return 1;
    }
    bool hasBrCap = false;
    client->getDisplayCapabilities(
        kPrimaryDisplay,
        [&](Error e, const hidl_vec<IComposerClient23::DisplayCapability>& caps) {
            if (e == Error::NONE) {
                for (auto c : caps) {
                    if (c == IComposerClient23::DisplayCapability::BRIGHTNESS) hasBrCap = true;
                }
            }
        });
    if (!hasBrCap) {
        std::fprintf(stderr, "[FAIL] getDisplayCapabilities missing BRIGHTNESS\n");
        return 1;
    }
    if (client->setDisplayBrightness(kPrimaryDisplay, 0.5f) != Error::NONE ||
        drm->lastBrightnessLevel() <= 100 || drm->lastBrightnessLevel() >= 500) {
        std::fprintf(stderr, "[FAIL] setDisplayBrightness(0.5) unexpected level=%d\n",
                     drm->lastBrightnessLevel());
        return 1;
    }
    if (client->setDisplayBrightness(kPrimaryDisplay, 1.0f) != Error::NONE ||
        drm->lastBrightnessLevel() != 599) {
        std::fprintf(stderr, "[FAIL] setDisplayBrightness(1.0) unexpected level=%d\n",
                     drm->lastBrightnessLevel());
        return 1;
    }
    if (client->setDisplayBrightness(kPrimaryDisplay, -1.0f) != Error::NONE ||
        client->setDisplayBrightness(kPrimaryDisplay, 2.0f) != Error::BAD_PARAMETER) {
        std::fprintf(stderr, "[FAIL] setDisplayBrightness(-1.0 / 2.0) edge case failed\n");
        return 1;
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    const bool selfTest = argc > 1 && std::strcmp(argv[1], "--self-test") == 0;
    // The mock never opens DRM/backlight and the self-test exits before registration.
    auto drm = std::make_shared<DrmDisplay>(selfTest);

    if (selfTest) {
        if (runPlaneLayoutsDecodeSelfTest() != 0) {
            return 1;
        }
        if (runFmqProtocolSelfTest(drm) != 0) {
            return 1;
        }
        sp<IComposer23> svc = new ComposerDrmService(drm);
        std::printf("[PASS] oww251 composer@2.3 DRM/KMS bridge instantiated (%p, %ux%u @ %d ns, "
                    "Gralloc4 PLANE_LAYOUTS stride=2048 + FMQ + mocked PowerMode + Brightness@2.3 OK)\n",
                    svc.get(), drm->width(), drm->height(), drm->vsyncPeriodNs());
        return 0;
    }

    if (argc > 1 && std::strcmp(argv[1], "--drm-pattern") == 0) {
        if (!drm->init()) {
            std::fprintf(stderr, "[FAIL] DrmDisplay::init() failed on /dev/dri/card0\n");
            return 1;
        }
        if (!drm->drawDiagnosticPattern()) {
            std::fprintf(stderr, "[FAIL] drawDiagnosticPattern() failed\n");
            return 2;
        }
        std::printf("[PASS] Rendered 480x480 circular test pattern to /dev/dri/card0; holding 5s\n");
        sleep(5);
        return 0;
    }

    ALOGI("Starting OWW251 HIDL composer@2.3 DRM/KMS bridge for SM-L705F");
    if (!drm->init()) {
        ALOGW("Initial /dev/dri/card0 open failed; will retry lazily on createClient/present");
    }

    android::hardware::configureRpcThreadpool(4, true);
    sp<IComposer23> service = new ComposerDrmService(drm);
    android::status_t st = service->registerAsService("default");
    if (st != android::OK) {
        ALOGE("Failed to register android.hardware.graphics.composer@2.3::IComposer/default: %d", st);
        return 1;
    }
    ALOGI("Registered android.hardware.graphics.composer@2.3::IComposer/default");
    android::hardware::joinRpcThreadpool();
    return 0;
}
