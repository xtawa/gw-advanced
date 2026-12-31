/*
 * HIDL android.hardware.sensors@2.1::ISensors/default (+ @2.0)
 *   -> SM-L705F AIDL android.hardware.sensors.ISensors/default (V3) Bridge
 *
 * Target: China OPPO Watch X2 (OWW251, Android 11) on Galaxy Watch Ultra (SM-L705F, Android 16).
 *
 * Wire format & FMQ memory layout verified directly from SM-L705F:
 *   /vendor/lib/android.hardware.sensors-V3-ndk.so
 *   /vendor/lib/android.hardware.common.fmq-V1-ndk.so
 *   /vendor/bin/hw/android.hardware.sensors-service.multihal
 *
 * Verified details:
 *   Descriptor:  "android.hardware.sensors.ISensors"
 *   Instance:    "android.hardware.sensors.ISensors/default"
 *   Callback:    "android.hardware.sensors.ISensorsCallback"
 *   BpSensors tx:
 *     1=activate(int32 handle, bool enabled)
 *     2=batch(int32 handle, int64 samplingPeriodNs, int64 maxReportLatencyNs)
 *     3=configDirectReport(int32, int32, int32)->int32
 *     4=flush(int32 handle)
 *     5=getSensorsList()->SensorInfo[]
 *     6=initialize(non_null+MQDescriptor<Event>, non_null+MQDescriptor<int32>, StrongBinder cb)
 *     7=injectSensorData(non_null+Event)
 *     8=registerDirectChannel(non_null+SharedMemInfo)->int32
 *     9=setOperationMode(int32 mode)
 *    10=unregisterDirectChannel(int32 channelHandle)
 *   Callback tx:
 *     1=onDynamicSensorsConnected(SensorInfo[])
 *     2=onDynamicSensorsDisconnected(int32[])
 *   sizeof(aidl::android::hardware::sensors::Event) == 96 bytes (0x60), verified from
 *   multihal FMQ write loop @ 0x9d44 (count*3<<5 = count*96) and available @ 0x9dbc (bytes/96).
 */

#define LOG_TAG "oww251-sensors-bridge"

#include <android/binder_ibinder.h>
#include <android/binder_manager.h>
#include <android/binder_parcel.h>
#include <android/binder_process.h>
#include <android/binder_stability.h>
#include <android/binder_status.h>
#include <android/hardware/sensors/2.1/ISensors.h>
#include <android/hardware/sensors/2.1/ISensorsCallback.h>
#include <fmq/EventFlag.h>
#include <fmq/MessageQueue.h>
#include <hidl/HidlTransportSupport.h>
#include <log/log.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/inotify.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace android::hardware::details {
void errorWriteLog(int tag, const char* subTag) {
    android_errorWriteLog(tag, subTag);
}
}  // namespace android::hardware::details

using android::sp;
using android::hardware::EventFlag;
using android::hardware::hidl_handle;
using android::hardware::hidl_string;
using android::hardware::hidl_vec;
using android::hardware::kSynchronizedReadWrite;
using android::hardware::MessageQueue;
using android::hardware::MQDescriptorSync;
using android::hardware::Return;
using android::hardware::Void;

namespace V1_0 = android::hardware::sensors::V1_0;
namespace V2_0 = android::hardware::sensors::V2_0;
namespace V2_1 = android::hardware::sensors::V2_1;

namespace {

constexpr const char* kSensorsService = "android.hardware.sensors.ISensors/default";
constexpr const char* kSensorsDesc = "android.hardware.sensors.ISensors";
constexpr const char* kSensorsCallbackDesc = "android.hardware.sensors.ISensorsCallback";

struct ScopedAIBinder {
    AIBinder* ptr = nullptr;
    ScopedAIBinder() = default;
    explicit ScopedAIBinder(AIBinder* b) : ptr(b) {}
    ~ScopedAIBinder() { if (ptr) AIBinder_decStrong(ptr); }
    ScopedAIBinder(const ScopedAIBinder&) = delete;
    ScopedAIBinder& operator=(const ScopedAIBinder&) = delete;
    ScopedAIBinder(ScopedAIBinder&& o) noexcept : ptr(o.ptr) { o.ptr = nullptr; }
    ScopedAIBinder& operator=(ScopedAIBinder&& o) noexcept {
        if (this != &o) { if (ptr) AIBinder_decStrong(ptr); ptr = o.ptr; o.ptr = nullptr; }
        return *this;
    }
    AIBinder* get() const { return ptr; }
    explicit operator bool() const { return ptr != nullptr; }
};

constexpr uint32_t TX_ACTIVATE = 1;
constexpr uint32_t TX_BATCH = 2;
constexpr uint32_t TX_FLUSH = 4;
constexpr uint32_t TX_GET_SENSORS_LIST = 5;
constexpr uint32_t TX_INITIALIZE = 6;
constexpr uint32_t TX_INJECT_SENSOR_DATA = 7;
constexpr uint32_t TX_SET_OPERATION_MODE = 9;

constexpr uint32_t CB_TX_ON_DYNAMIC_CONNECTED = 1;
constexpr uint32_t CB_TX_ON_DYNAMIC_DISCONNECTED = 2;

constexpr uint32_t kEventQueueReadAndProcess = 1u << 0;  // V2_0::EventQueueFlagBits::READ_AND_PROCESS
constexpr uint32_t kEventQueueEventsRead = 1u << 1;      // V2_0::EventQueueFlagBits::EVENTS_READ
constexpr uint32_t kWakeLockDataWritten = 1u << 0;       // V2_0::WakeLockQueueFlagBits::DATA_WRITTEN

// ============================================================================
// Exact ARM32 in-memory FMQ layout of aidl::android::hardware::sensors::Event
// Verified byte-for-byte against SM-L705F android.hardware.sensors-V3-ndk.so
// and android.hardware.sensors-service.multihal (sizeof == 96, alignof == 8).
// ============================================================================

enum AidlPayloadTag : uint8_t {
    TAG_VEC3 = 0,
    TAG_VEC4 = 1,
    TAG_UNCAL = 2,
    TAG_META = 3,
    TAG_SCALAR = 4,
    TAG_STEP_COUNT = 5,
    TAG_HEART_RATE = 6,
    TAG_POSE_6DOF = 7,
    TAG_DYNAMIC = 8,
    TAG_ADDITIONAL = 9,
    TAG_DATA = 10,
    TAG_HEAD_TRACKER = 11,
    TAG_LIMITED_AXES_IMU = 12,
    TAG_LIMITED_AXES_IMU_UNCAL = 13,
    TAG_HEADING = 14,
};

struct AidlVec3 {
    float x, y, z;
    int8_t status;
    uint8_t pad[3];
};
static_assert(sizeof(AidlVec3) == 16, "AidlVec3 size");

struct AidlVec4 {
    float x, y, z, w;
};
static_assert(sizeof(AidlVec4) == 16, "AidlVec4 size");

struct AidlUncal {
    float x, y, z, xBias, yBias, zBias;
};
static_assert(sizeof(AidlUncal) == 24, "AidlUncal size");

struct AidlMetaData {
    int32_t what;
};
static_assert(sizeof(AidlMetaData) == 4, "AidlMetaData size");

struct AidlHeartRate {
    float bpm;
    int8_t status;
    uint8_t pad[3];
};
static_assert(sizeof(AidlHeartRate) == 8, "AidlHeartRate size");

struct AidlPose6Dof {
    float values[15];
};
static_assert(sizeof(AidlPose6Dof) == 60, "AidlPose6Dof size");

struct AidlDynamicSensorInfo {
    uint8_t connected;
    uint8_t pad[3];
    int32_t sensorHandle;
    uint8_t uuid[16];
};
static_assert(sizeof(AidlDynamicSensorInfo) == 24, "AidlDynamicSensorInfo size");

struct AidlAdditionalInfoPayload {
    uint8_t tag;  // 0 = dataInt32, 1 = dataFloat
    uint8_t pad[3];
    union {
        int32_t dataInt32[14];
        float dataFloat[14];
    };
};
static_assert(sizeof(AidlAdditionalInfoPayload) == 60, "AidlAdditionalInfoPayload size");

struct AidlAdditionalInfo {
    int32_t type;
    int32_t serial;
    AidlAdditionalInfoPayload payload;
};
static_assert(sizeof(AidlAdditionalInfo) == 68, "AidlAdditionalInfo size");

struct AidlData {
    float values[16];
};
static_assert(sizeof(AidlData) == 64, "AidlData size");

struct AidlHeadTracker {
    float rx, ry, rz;
    float vx, vy, vz;
    int32_t discontinuityCount;
};
static_assert(sizeof(AidlHeadTracker) == 28, "AidlHeadTracker size");

struct AidlLimitedAxesImu {
    float x, y, z;
    float xSupported, ySupported, zSupported;
};
static_assert(sizeof(AidlLimitedAxesImu) == 24, "AidlLimitedAxesImu size");

struct AidlLimitedAxesImuUncal {
    float x, y, z;
    float xBias, yBias, zBias;
    float xSupported, ySupported, zSupported;
};
static_assert(sizeof(AidlLimitedAxesImuUncal) == 36, "AidlLimitedAxesImuUncal size");

struct AidlHeading {
    float heading;
    float accuracy;
};
static_assert(sizeof(AidlHeading) == 8, "AidlHeading size");

struct alignas(8) AidlEventPayload {
    uint8_t tag;
    uint8_t pad[7];
    union {
        AidlVec3 vec3;
        AidlVec4 vec4;
        AidlUncal uncal;
        AidlMetaData meta;
        float scalar;
        int64_t stepCount;
        AidlHeartRate heartRate;
        AidlPose6Dof pose6Dof;
        AidlDynamicSensorInfo dynamic;
        AidlAdditionalInfo additional;
        AidlData data;
        AidlHeadTracker headTracker;
        AidlLimitedAxesImu limitedAxesImu;
        AidlLimitedAxesImuUncal limitedAxesImuUncal;
        AidlHeading heading;
    } u;
};
static_assert(offsetof(AidlEventPayload, u) == 8, "AidlEventPayload union offset");
static_assert(sizeof(AidlEventPayload) == 80, "AidlEventPayload size");

struct alignas(8) AidlSensorEvent {
    int64_t timestamp;
    int32_t sensorHandle;
    int32_t sensorType;
    AidlEventPayload payload;
};
static_assert(offsetof(AidlSensorEvent, timestamp) == 0, "Event timestamp offset");
static_assert(offsetof(AidlSensorEvent, sensorHandle) == 8, "Event handle offset");
static_assert(offsetof(AidlSensorEvent, sensorType) == 12, "Event type offset");
static_assert(offsetof(AidlSensorEvent, payload) == 16, "Event payload offset");
static_assert(sizeof(AidlSensorEvent) == 96, "AidlSensorEvent MUST be 96 bytes to match SM-L705F multihal");

// ============================================================================
// Parcel helpers (100% matching SM-L705F sensors-V3-ndk.so & common.fmq-V1-ndk.so)
// ============================================================================

static bool stringAllocator(void* stringData, int32_t length, char** buffer) {
    auto* str = static_cast<std::string*>(stringData);
    if (length <= 0) {
        str->clear();
        static char empty[1] = {0};
        *buffer = empty;
        return true;
    }
    str->resize(static_cast<size_t>(length - 1));
    *buffer = &(*str)[0];
    return true;
}

static binder_status_t readStdString(const AParcel* p, std::string* out) {
    out->clear();
    return AParcel_readString(p, out, stringAllocator);
}

static bool finishParcelableWrite(AParcel* p, int32_t startPos) {
    int32_t endPos = AParcel_getDataPosition(p);
    if (AParcel_setDataPosition(p, startPos) != STATUS_OK) return false;
    if (AParcel_writeInt32(p, endPos - startPos) != STATUS_OK) return false;
    return AParcel_setDataPosition(p, endPos) == STATUS_OK;
}

static std::string normalizeSensorPermission(const std::string& perm,
                                             int32_t sensorType,
                                             const std::string& name,
                                             const std::string& typeAsString) {
    /* Android 16 (API 36) Health Connect renamed BODY_SENSORS to
     * android.permission.health.READ_HEART_RATE / READ_SKIN_TEMPERATURE / etc.
     * Android 11 (API 30) PackageManager only defines android.permission.BODY_SENSORS. */
    if (perm.rfind("android.permission.health.", 0) == 0) {
        return "android.permission.BODY_SENSORS";
    }
    if (perm != "com.samsung.permission.SSENSOR") {
        return perm;
    }
    /* SM-L705F sensors.default.so tags 16 vendor/bio sensors with Samsung-only
     * com.samsung.permission.SSENSOR, which OWW251 PackageManager does not define
     * (causing 16x NameNotFoundException in SensorService). Map biometric sensors
     * to standard BODY_SENSORS and motion/context sensors to unrestricted "". */
    if (sensorType == 21 /* HEART_RATE */ || sensorType == 31 /* HEART_BEAT */) {
        return "android.permission.BODY_SENSORS";
    }
    auto containsIcase = [](const std::string& hay, const char* needle) -> bool {
        size_t nlen = std::strlen(needle);
        if (nlen == 0 || hay.size() < nlen) return false;
        for (size_t i = 0; i + nlen <= hay.size(); ++i) {
            bool match = true;
            for (size_t j = 0; j < nlen; ++j) {
                char a = hay[i + j];
                char b = needle[j];
                if (a >= 'A' && a <= 'Z') a = static_cast<char>(a - 'A' + 'a');
                if (b >= 'A' && b <= 'Z') b = static_cast<char>(b - 'A' + 'a');
                if (a != b) { match = false; break; }
            }
            if (match) return true;
        }
        return false;
    };
    const char* bioKeys[] = {"hrm", "ecg", "bia", "ppg", "spo2", "eda", "heart", "skin_temp", "temperature", "bio"};
    for (const char* k : bioKeys) {
        if (containsIcase(name, k) || containsIcase(typeAsString, k)) {
            return "android.permission.BODY_SENSORS";
        }
    }
    return "";
}

// Read AIDL SensorInfo (verified against SensorInfo::writeToParcel @ 0xdb2c)
static bool readAidlSensorInfo(const AParcel* p, V2_1::SensorInfo* out) {
    int32_t startPos = AParcel_getDataPosition(p);
    int32_t size = 0;
    if (AParcel_readInt32(p, &size) != STATUS_OK || size < 4) return false;
    int32_t endPos = startPos + size;

    int32_t sensorHandle = 0, version = 0, type = 0;
    std::string name, vendor, typeAsString, requiredPermission;
    float maxRange = 0.0f, resolution = 0.0f, power = 0.0f;
    int32_t minDelayUs = 0, fifoReserved = 0, fifoMax = 0, maxDelayUs = 0, flags = 0;

    if (AParcel_readInt32(p, &sensorHandle) != STATUS_OK) return false;
    if (readStdString(p, &name) != STATUS_OK) return false;
    if (readStdString(p, &vendor) != STATUS_OK) return false;
    if (AParcel_readInt32(p, &version) != STATUS_OK) return false;
    if (AParcel_readInt32(p, &type) != STATUS_OK) return false;
    if (readStdString(p, &typeAsString) != STATUS_OK) return false;
    if (AParcel_readFloat(p, &maxRange) != STATUS_OK) return false;
    if (AParcel_readFloat(p, &resolution) != STATUS_OK) return false;
    if (AParcel_readFloat(p, &power) != STATUS_OK) return false;
    if (AParcel_readInt32(p, &minDelayUs) != STATUS_OK) return false;
    if (AParcel_readInt32(p, &fifoReserved) != STATUS_OK) return false;
    if (AParcel_readInt32(p, &fifoMax) != STATUS_OK) return false;
    if (readStdString(p, &requiredPermission) != STATUS_OK) return false;
    if (AParcel_readInt32(p, &maxDelayUs) != STATUS_OK) return false;
    if (AParcel_readInt32(p, &flags) != STATUS_OK) return false;

    AParcel_setDataPosition(p, endPos);

    out->sensorHandle = sensorHandle;
    out->name = name;
    out->vendor = vendor;
    out->version = version;
    out->type = static_cast<V2_1::SensorType>(type);
    out->typeAsString = typeAsString;
    out->maxRange = maxRange;
    out->resolution = resolution;
    out->power = power;
    out->minDelay = minDelayUs;
    out->fifoReservedEventCount = static_cast<uint32_t>(fifoReserved >= 0 ? fifoReserved : 0);
    out->fifoMaxEventCount = static_cast<uint32_t>(fifoMax >= 0 ? fifoMax : 0);
    out->requiredPermission = normalizeSensorPermission(requiredPermission, type, name, typeAsString);
    out->maxDelay = maxDelayUs;
    out->flags = static_cast<uint32_t>(flags);
    return true;
}

static bool readAidlSensorInfoVector(const AParcel* p, std::vector<V2_1::SensorInfo>* out) {
    out->clear();
    int32_t count = 0;
    if (AParcel_readInt32(p, &count) != STATUS_OK) return false;
    if (count < 0) return true;  // null/empty array
    if (count > 512) return false;
    out->reserve(static_cast<size_t>(count));
    for (int32_t i = 0; i < count; ++i) {
        int32_t nonNull = 0;
        if (AParcel_readInt32(p, &nonNull) != STATUS_OK) return false;
        V2_1::SensorInfo info{};
        if (nonNull != 0) {
            if (!readAidlSensorInfo(p, &info)) return false;
        }
        out->push_back(std::move(info));
    }
    return true;
}

// Write AIDL GrantorDescriptor (verified against common.fmq-V1-ndk.so @ 0x16b8)
static bool writeAidlGrantor(AParcel* p, int32_t fdIndex, int32_t offset, int64_t extent) {
    int32_t startPos = AParcel_getDataPosition(p);
    if (AParcel_writeInt32(p, 0) != STATUS_OK) return false;
    if (AParcel_writeInt32(p, fdIndex) != STATUS_OK) return false;
    if (AParcel_writeInt32(p, offset) != STATUS_OK) return false;
    if (AParcel_writeInt64(p, extent) != STATUS_OK) return false;
    return finishParcelableWrite(p, startPos);
}

// Write AIDL NativeHandle (verified against common-V2-ndk.so @ 0x2038: NO per-FD non_null!)
static bool writeAidlNativeHandle(AParcel* p, const native_handle_t* nh) {
    int32_t startPos = AParcel_getDataPosition(p);
    if (AParcel_writeInt32(p, 0) != STATUS_OK) return false;

    int32_t numFds = nh ? nh->numFds : 0;
    int32_t numInts = nh ? nh->numInts : 0;
    if (AParcel_writeInt32(p, numFds) != STATUS_OK) return false;
    for (int32_t i = 0; i < numFds; ++i) {
        if (AParcel_writeParcelFileDescriptor(p, nh->data[i]) != STATUS_OK) return false;
    }
    const int32_t* ints = (nh && numInts > 0) ? reinterpret_cast<const int32_t*>(&nh->data[numFds]) : nullptr;
    if (AParcel_writeInt32Array(p, ints, numInts) != STATUS_OK) return false;
    return finishParcelableWrite(p, startPos);
}

// Write AIDL MQDescriptor (verified against sensors-V3-ndk.so @ 0xc648)
template <typename T>
static bool writeAidlMQDescriptor(AParcel* p, const MQDescriptorSync<T>& desc) {
    if (AParcel_writeInt32(p, 1) != STATUS_OK) return false;  // outer non_null for MQDescriptor
    int32_t startPos = AParcel_getDataPosition(p);
    if (AParcel_writeInt32(p, 0) != STATUS_OK) return false;

    const auto& grantors = desc.grantors();
    int32_t nGrantors = static_cast<int32_t>(grantors.size());
    if (AParcel_writeInt32(p, nGrantors) != STATUS_OK) return false;
    for (int32_t i = 0; i < nGrantors; ++i) {
        if (AParcel_writeInt32(p, 1) != STATUS_OK) return false;  // element non_null
        if (!writeAidlGrantor(p,
                              static_cast<int32_t>(grantors[i].fdIndex),
                              static_cast<int32_t>(grantors[i].offset),
                              static_cast<int64_t>(grantors[i].extent))) {
            return false;
        }
    }

    if (AParcel_writeInt32(p, 1) != STATUS_OK) return false;  // NativeHandle non_null
    if (!writeAidlNativeHandle(p, desc.handle())) return false;

    if (AParcel_writeInt32(p, static_cast<int32_t>(desc.getQuantum())) != STATUS_OK) return false;
    if (AParcel_writeInt32(p, static_cast<int32_t>(desc.getFlags())) != STATUS_OK) return false;
    return finishParcelableWrite(p, startPos);
}

// Write AIDL Event (for injectSensorData tx 7, verified against Event::writeToParcel @ 0x882c)
static bool writeAidlEvent(AParcel* p, const AidlSensorEvent& ev) {
    if (AParcel_writeInt32(p, 1) != STATUS_OK) return false;  // outer non_null
    int32_t startPos = AParcel_getDataPosition(p);
    if (AParcel_writeInt32(p, 0) != STATUS_OK) return false;
    if (AParcel_writeInt64(p, ev.timestamp) != STATUS_OK) return false;
    if (AParcel_writeInt32(p, ev.sensorHandle) != STATUS_OK) return false;
    if (AParcel_writeInt32(p, ev.sensorType) != STATUS_OK) return false;

    // EventPayload union (preceded by non_null=1 per Event::writeToParcel @ 0x88a4)
    if (AParcel_writeInt32(p, 1) != STATUS_OK) return false;
    if (AParcel_writeInt32(p, static_cast<int32_t>(ev.payload.tag)) != STATUS_OK) return false;
    switch (ev.payload.tag) {
        case TAG_VEC3: {
            if (AParcel_writeInt32(p, 1) != STATUS_OK) return false;
            int32_t s = AParcel_getDataPosition(p);
            if (AParcel_writeInt32(p, 0) != STATUS_OK) return false;
            if (AParcel_writeFloat(p, ev.payload.u.vec3.x) != STATUS_OK) return false;
            if (AParcel_writeFloat(p, ev.payload.u.vec3.y) != STATUS_OK) return false;
            if (AParcel_writeFloat(p, ev.payload.u.vec3.z) != STATUS_OK) return false;
            if (AParcel_writeByte(p, ev.payload.u.vec3.status) != STATUS_OK) return false;
            if (!finishParcelableWrite(p, s)) return false;
            break;
        }
        case TAG_VEC4: {
            if (AParcel_writeInt32(p, 1) != STATUS_OK) return false;
            int32_t s = AParcel_getDataPosition(p);
            if (AParcel_writeInt32(p, 0) != STATUS_OK) return false;
            if (AParcel_writeFloat(p, ev.payload.u.vec4.x) != STATUS_OK) return false;
            if (AParcel_writeFloat(p, ev.payload.u.vec4.y) != STATUS_OK) return false;
            if (AParcel_writeFloat(p, ev.payload.u.vec4.z) != STATUS_OK) return false;
            if (AParcel_writeFloat(p, ev.payload.u.vec4.w) != STATUS_OK) return false;
            if (!finishParcelableWrite(p, s)) return false;
            break;
        }
        case TAG_UNCAL: {
            if (AParcel_writeInt32(p, 1) != STATUS_OK) return false;
            int32_t s = AParcel_getDataPosition(p);
            if (AParcel_writeInt32(p, 0) != STATUS_OK) return false;
            if (AParcel_writeFloat(p, ev.payload.u.uncal.x) != STATUS_OK) return false;
            if (AParcel_writeFloat(p, ev.payload.u.uncal.y) != STATUS_OK) return false;
            if (AParcel_writeFloat(p, ev.payload.u.uncal.z) != STATUS_OK) return false;
            if (AParcel_writeFloat(p, ev.payload.u.uncal.xBias) != STATUS_OK) return false;
            if (AParcel_writeFloat(p, ev.payload.u.uncal.yBias) != STATUS_OK) return false;
            if (AParcel_writeFloat(p, ev.payload.u.uncal.zBias) != STATUS_OK) return false;
            if (!finishParcelableWrite(p, s)) return false;
            break;
        }
        case TAG_META: {
            if (AParcel_writeInt32(p, 1) != STATUS_OK) return false;
            int32_t s = AParcel_getDataPosition(p);
            if (AParcel_writeInt32(p, 0) != STATUS_OK) return false;
            if (AParcel_writeInt32(p, ev.payload.u.meta.what) != STATUS_OK) return false;
            if (!finishParcelableWrite(p, s)) return false;
            break;
        }
        case TAG_SCALAR:
            if (AParcel_writeFloat(p, ev.payload.u.scalar) != STATUS_OK) return false;
            break;
        case TAG_STEP_COUNT:
            if (AParcel_writeInt64(p, ev.payload.u.stepCount) != STATUS_OK) return false;
            break;
        case TAG_HEART_RATE: {
            if (AParcel_writeInt32(p, 1) != STATUS_OK) return false;
            int32_t s = AParcel_getDataPosition(p);
            if (AParcel_writeInt32(p, 0) != STATUS_OK) return false;
            if (AParcel_writeFloat(p, ev.payload.u.heartRate.bpm) != STATUS_OK) return false;
            if (AParcel_writeByte(p, ev.payload.u.heartRate.status) != STATUS_OK) return false;
            if (!finishParcelableWrite(p, s)) return false;
            break;
        }
        case TAG_DATA:
        default: {
            if (AParcel_writeInt32(p, 1) != STATUS_OK) return false;
            int32_t s = AParcel_getDataPosition(p);
            if (AParcel_writeInt32(p, 0) != STATUS_OK) return false;
            if (AParcel_writeFloatArray(p, ev.payload.u.data.values, 16) != STATUS_OK) return false;
            if (!finishParcelableWrite(p, s)) return false;
            break;
        }
    }
    return finishParcelableWrite(p, startPos);
}

// ============================================================================
// Event conversion: AIDL Event (96 B) <-> HIDL V2_1::Event (104 B)
// ============================================================================

static void convertAidlEventToHidl(const AidlSensorEvent& src, V2_1::Event* dst) {
    std::memset(dst, 0, sizeof(*dst));
    dst->timestamp = src.timestamp;
    dst->sensorHandle = src.sensorHandle;
    dst->sensorType = static_cast<V2_1::SensorType>(src.sensorType);

    switch (src.payload.tag) {
        case TAG_VEC3:
            dst->u.vec3.x = src.payload.u.vec3.x;
            dst->u.vec3.y = src.payload.u.vec3.y;
            dst->u.vec3.z = src.payload.u.vec3.z;
            dst->u.vec3.status = static_cast<V1_0::SensorStatus>(src.payload.u.vec3.status);
            break;
        case TAG_VEC4:
            dst->u.vec4.x = src.payload.u.vec4.x;
            dst->u.vec4.y = src.payload.u.vec4.y;
            dst->u.vec4.z = src.payload.u.vec4.z;
            dst->u.vec4.w = src.payload.u.vec4.w;
            break;
        case TAG_UNCAL:
            dst->u.uncal.x = src.payload.u.uncal.x;
            dst->u.uncal.y = src.payload.u.uncal.y;
            dst->u.uncal.z = src.payload.u.uncal.z;
            dst->u.uncal.x_bias = src.payload.u.uncal.xBias;
            dst->u.uncal.y_bias = src.payload.u.uncal.yBias;
            dst->u.uncal.z_bias = src.payload.u.uncal.zBias;
            break;
        case TAG_META:
            dst->u.meta.what = static_cast<V1_0::MetaDataEventType>(src.payload.u.meta.what);
            break;
        case TAG_SCALAR:
            dst->u.scalar = src.payload.u.scalar;
            break;
        case TAG_STEP_COUNT:
            dst->u.stepCount = static_cast<uint64_t>(src.payload.u.stepCount);
            break;
        case TAG_HEART_RATE:
            dst->u.heartRate.bpm = src.payload.u.heartRate.bpm;
            dst->u.heartRate.status = static_cast<V1_0::SensorStatus>(src.payload.u.heartRate.status);
            break;
        case TAG_POSE_6DOF:
            std::memcpy(dst->u.pose6DOF.data(), src.payload.u.pose6Dof.values, 15 * sizeof(float));
            break;
        case TAG_DYNAMIC:
            dst->u.dynamic.connected = (src.payload.u.dynamic.connected != 0);
            dst->u.dynamic.sensorHandle = src.payload.u.dynamic.sensorHandle;
            std::memcpy(dst->u.dynamic.uuid.data(), src.payload.u.dynamic.uuid, 16);
            break;
        case TAG_ADDITIONAL:
            dst->u.additional.type = static_cast<V1_0::AdditionalInfoType>(src.payload.u.additional.type);
            dst->u.additional.serial = src.payload.u.additional.serial;
            if (src.payload.u.additional.payload.tag == 0) {
                std::memcpy(dst->u.additional.u.data_int32.data(),
                            src.payload.u.additional.payload.dataInt32, 14 * sizeof(int32_t));
            } else {
                std::memcpy(dst->u.additional.u.data_float.data(),
                            src.payload.u.additional.payload.dataFloat, 14 * sizeof(float));
            }
            break;
        case TAG_DATA:
            std::memcpy(dst->u.data.data(), src.payload.u.data.values, 16 * sizeof(float));
            break;
        case TAG_HEAD_TRACKER:
            dst->u.data[0] = src.payload.u.headTracker.rx;
            dst->u.data[1] = src.payload.u.headTracker.ry;
            dst->u.data[2] = src.payload.u.headTracker.rz;
            dst->u.data[3] = src.payload.u.headTracker.vx;
            dst->u.data[4] = src.payload.u.headTracker.vy;
            dst->u.data[5] = src.payload.u.headTracker.vz;
            break;
        case TAG_LIMITED_AXES_IMU:
            dst->u.data[0] = src.payload.u.limitedAxesImu.x;
            dst->u.data[1] = src.payload.u.limitedAxesImu.y;
            dst->u.data[2] = src.payload.u.limitedAxesImu.z;
            dst->u.data[3] = src.payload.u.limitedAxesImu.xSupported;
            dst->u.data[4] = src.payload.u.limitedAxesImu.ySupported;
            dst->u.data[5] = src.payload.u.limitedAxesImu.zSupported;
            break;
        case TAG_LIMITED_AXES_IMU_UNCAL:
            dst->u.data[0] = src.payload.u.limitedAxesImuUncal.x;
            dst->u.data[1] = src.payload.u.limitedAxesImuUncal.y;
            dst->u.data[2] = src.payload.u.limitedAxesImuUncal.z;
            dst->u.data[3] = src.payload.u.limitedAxesImuUncal.xBias;
            dst->u.data[4] = src.payload.u.limitedAxesImuUncal.yBias;
            dst->u.data[5] = src.payload.u.limitedAxesImuUncal.zBias;
            dst->u.data[6] = src.payload.u.limitedAxesImuUncal.xSupported;
            dst->u.data[7] = src.payload.u.limitedAxesImuUncal.ySupported;
            dst->u.data[8] = src.payload.u.limitedAxesImuUncal.zSupported;
            break;
        case TAG_HEADING:
            dst->u.data[0] = src.payload.u.heading.heading;
            dst->u.data[1] = src.payload.u.heading.accuracy;
            break;
        default:
            std::memcpy(dst->u.data.data(), src.payload.u.data.values, 16 * sizeof(float));
            break;
    }

    /* OWW251 A.319 AutomaticBrightnessController$6.onSensorChanged drops the first 3
     * SENSOR_TYPE_LIGHT events whenever values[9] > 0.0f || values[5] >= 0.0f (OPPO's
     * under-display FusionLight sets values[5] < 0.0f when valid). On SM-L705F, STK31E15
     * Light is an ON_CHANGE sensor providing standard lux in u.data[0] with u.data[5]==0,
     * causing auto-brightness to discard the initial lux reading and stall at ambientLux=-1.
     * OWW251 libsensorservice::convertToSensorEvent copies all 16 floats for TYPE_LIGHT, so
     * setting u.data[5] = -1.0f and u.data[9] = 0.0f feeds real calibrated lux straight through. */
    if (src.sensorType == static_cast<int32_t>(V2_1::SensorType::LIGHT)) {
        const float rawLux = dst->u.scalar;
        const float lux = (std::isfinite(rawLux) && rawLux >= 0.0f) ? rawLux : 0.0f;
        dst->u.data[0] = lux;
        dst->u.data[5] = -1.0f;
        dst->u.data[9] = 0.0f;
    }
}

// ============================================================================
// SM-L705F AFE4510S ECG (69669 / 0x11025) -> OPPO HeyEcg (69812 / 0x110b4)
// Verified against OWW251 A.319 HeyEcg EcgMeasureManager.onSensorChanged (y=5):
//   values[0] = state (1=measuring/lead-on, 2=lead-off error)
//   values[1] = leadOn (1.0f=on, 0.0f=off)
//   values[2] = sampleCount (1..4)
//   values[3..6] = up to 4 ECG waveform samples (rounded to int by HeyEcg)
//   values[7] = monotonic frame counter
// Verified against SM-L705F sensors.default.so ECGSensor::parse & EcgDiagnosis:
//   - Each 128-byte sensorhub packet is delivered as 2 consecutive 64-byte
//     sensors_event_t payloads with identical timestamp totaling 128 bytes.
//   - Verified byte-for-byte from SM-L705F semsensorservice.jar ECGHandler.parseECGEventVersion1
//     (accounting for SemSensor's 2-byte [mode, version] prefix -> raw128 offset = buf_offset - 2):
//       pkt[0..3]:    uint32 CHUB timestamp (us, +20000 us per 20 ms packet)
//       pkt[16..55]:  10 x int32_t LE raw ECG ADC samples
//       pkt[58]:      uint8_t lead_off (0 = electrode lead-ON / finger contact; !=0 = lead-OFF)
//       pkt[60]:      uint8_t pattern
//       pkt[61]:      uint8_t count_flag (0 -> 5 ECG / 1 PPG; 1 -> 10 ECG / 2 PPG)
//       pkt[64..87]:  6 x int32_t LE embedded optical words (verified ECGHandler.parseECGEventVersion1):
//                       w[0] pkt[64..67] = ppg_infrared[0], w[1] pkt[68..71] = aux/red[0], w[2] pkt[72..75] = ppg_green[0]
//                       w[3] pkt[76..79] = ppg_infrared[1], w[4] pkt[80..83] = aux/red[1], w[5] pkt[84..87] = ppg_green[1]
//                       (second sample w[3..5] is valid only when count_flag == 1)
//       pkt[108]:     uint8_t accuracy
//       pkt[116..119]:int32_t LE adc_offset
//       Physical mV:  ecg_mV[i] = (rawSample[i] - adc_offset) * 0.000266142
//   - IMPORTANT: Never poll /sys/class/sensors/ecg_sensor/leadoff during live ECG streaming,
//     because reading that sysfs node triggers ssp_send_read_factory_cmd on CHUB and resets AFE4510S.
// ============================================================================

constexpr int32_t kSamsungEcgSensorType = 69669;    // 0x11025 com.samsung.sensor.ecg
constexpr int32_t kOppoEcgSensorType = 69812;       // 0x110b4 com.oplus.sensor.ecg
constexpr int32_t kOppoPpgRawG0SensorType = 69801;  // 0x110a9 com.oplus.sensor.ppg_raw_g0 (HeyResearch PwvSensorReader)
constexpr int32_t kOppoPpgRawIr0SensorType = 69803; // 0x110ab com.oplus.sensor.ppg_raw_ir0 (HeyResearch PwvSensorReader)
constexpr int32_t kOppoPpgRawR0SensorType = 69806;  // 0x110ae com.oplus.sensor.ppg_raw_r0 (HeyResearch PwvSensorReader)
constexpr int32_t kVirtualOppoEcgHandle = 0x4f570001;
constexpr int32_t kVirtualOppoPpgG0Handle = 0x4f570002;
constexpr int32_t kVirtualOppoPpgIr0Handle = 0x4f570003;
constexpr int32_t kVirtualOppoPpgR0Handle = 0x4f570004;
constexpr int32_t kVirtualOppoOrientationHandle = 0x4f570005;

// Samsung AFE4510S -> mV scale (semsensorservice.jar ECGHandler @ 0x083058: 2.66142e-4 mV/LSB = 0.266142 uV/LSB).
// OPPO OWW251 (devicesHwVersion=5 -> WatchVersion=65 model ID, NOT counts/uV!) exact native scale verified
// directly from HeyEcg lib/armeabi-v7a/libecgprocess.so online_ecg_process (0x53be..0x5414 + literal pool 0x5648/0x5650):
//   uV = (double)(input[i] - ecg_first_data) * 0.21457672119 * 1.05  (= 0.2253055572495 uV/LSB)
//   -> kOppoEcgCountsPerMv = 1000.0 / 0.2253055572495 = 4438.417017 counts/mV (ratio 1.181249x Samsung LSB).
// Previously 65000.0 was 14.64x too high, clipping normal +-150..300 mV skin DC offset onto +-8,388,607 -> flat line!
constexpr double kSamsungEcgMvPerLsb = 0.000266142;
constexpr double kOppoEcgUvPerLsb = 0.21457672119 * 1.05;
constexpr double kOppoEcgCountsPerMv = 1000.0 / kOppoEcgUvPerLsb;
// Startup AFE4510S enable rail-saturation / optical warmup guard: skips initial +-1,012,074 raw ADC
// settling transient or zero-PPG warmup (up to 25 packets / 500 ms) before emitting size=0 handshake
// so libecgprocess.so latches settled baseline and libpwvLib.so starts with live Green PPG lockstep.
constexpr int64_t kEcgStartupRailRawThreshold = 950000LL;
constexpr uint32_t kEcgMaxStartupGuardPackets = 25u;

// BEGIN GW_V047_HOST_TESTABLE_AFE_HANDSHAKE
static constexpr const char* kDccEventsSocketName = "gw_oww251_dcc_events";
static constexpr uint8_t kDccEventMagic[4] = {'G', 'W', 'E', 'V'};
static constexpr uint8_t kDccEventAckMagic[4] = {'G', 'W', 'A', 'K'};
static constexpr uint8_t kDccEventTypeEcgLead = 2u;
static constexpr uint8_t kDccEventTypeAfeEcgActive = 3u;
static constexpr uint8_t kDccAfeAckOk = 0u;
static constexpr uint8_t kDccAfeAckBusy = 1u;
static constexpr uint8_t kDccAfeAckError = 2u;

enum class AfeHandshakeStatus : uint8_t {
    AckOk = 0,
    AckBusy = 1,
    SendError = 2,
    Timeout = 3,
};

struct AfeHandshakeResult {
    AfeHandshakeStatus status = AfeHandshakeStatus::SendError;
    int lastErrno = 0;
    uint32_t attempts = 0u;
    uint32_t seq = 0u;
};

class DccAfeHandshakeClient {
public:
    static AfeHandshakeResult requestAfeState(const char* sockName,
                                              bool active,
                                              uint32_t timeoutMs = 400u,
                                              uint32_t maxSendAttempts = 2u) {
        AfeHandshakeResult res{};
        if (!sockName || sockName[0] == '\0' || maxSendAttempts == 0u) {
            res.status = AfeHandshakeStatus::SendError;
            res.lastErrno = EINVAL;
            return res;
        }
        const size_t nameLen = std::strlen(sockName);
        if (nameLen >= sizeof(sockaddr_un::sun_path) - 1u) {
            res.status = AfeHandshakeStatus::SendError;
            res.lastErrno = ENAMETOOLONG;
            return res;
        }

        const int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        if (fd < 0) {
            res.status = AfeHandshakeStatus::SendError;
            res.lastErrno = errno;
            return res;
        }

        static std::atomic<uint32_t> sSeqGen{1u};
        const uint32_t seq = sSeqGen.fetch_add(1u, std::memory_order_relaxed);
        res.seq = seq;

        // Bind a unique abstract client address so dccservice_stub can recvfrom() + sendto() GWAK.
        char clientName[64];
        const int cn = std::snprintf(clientName, sizeof(clientName),
                                     "gw_oww251_afe_ack_%d_%u",
                                     static_cast<int>(getpid()), seq);
        if (cn <= 0 || static_cast<size_t>(cn) >= sizeof(sockaddr_un::sun_path) - 1u) {
            close(fd);
            res.status = AfeHandshakeStatus::SendError;
            res.lastErrno = EINVAL;
            return res;
        }
        sockaddr_un localAddr{};
        localAddr.sun_family = AF_UNIX;
        localAddr.sun_path[0] = '\0';
        std::memcpy(localAddr.sun_path + 1, clientName, static_cast<size_t>(cn));
        const socklen_t localLen =
            static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1u + static_cast<size_t>(cn));
        if (bind(fd, reinterpret_cast<const sockaddr*>(&localAddr), localLen) != 0) {
            res.status = AfeHandshakeStatus::SendError;
            res.lastErrno = errno;
            close(fd);
            return res;
        }

        sockaddr_un dstAddr{};
        dstAddr.sun_family = AF_UNIX;
        dstAddr.sun_path[0] = '\0';
        std::memcpy(dstAddr.sun_path + 1, sockName, nameLen);
        const socklen_t dstLen =
            static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1u + nameLen);

        const uint8_t pkt[10] = {
            kDccEventMagic[0], kDccEventMagic[1], kDccEventMagic[2], kDccEventMagic[3],
            kDccEventTypeAfeEcgActive,
            static_cast<uint8_t>(active ? 1u : 0u),
            static_cast<uint8_t>(seq & 0xffu),
            static_cast<uint8_t>((seq >> 8u) & 0xffu),
            static_cast<uint8_t>((seq >> 16u) & 0xffu),
            static_cast<uint8_t>((seq >> 24u) & 0xffu),
        };

        auto monoMs = []() -> int64_t {
            struct timespec ts {};
            if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
                return static_cast<int64_t>(ts.tv_sec) * 1000LL + (ts.tv_nsec / 1000000LL);
            }
            return std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
        };

        bool anySendSucceeded = false;
        for (uint32_t attempt = 0; attempt < maxSendAttempts; ++attempt) {
            res.attempts = attempt + 1u;
            ssize_t snt = -1;
            do {
                snt = sendto(fd, pkt, sizeof(pkt), MSG_NOSIGNAL | MSG_DONTWAIT,
                             reinterpret_cast<const sockaddr*>(&dstAddr), dstLen);
            } while (snt < 0 && errno == EINTR);

            if (snt != static_cast<ssize_t>(sizeof(pkt))) {
                res.lastErrno = (snt < 0) ? errno : EIO;
                if (attempt + 1u < maxSendAttempts &&
                    (res.lastErrno == EAGAIN || res.lastErrno == EWOULDBLOCK ||
                     res.lastErrno == ECONNREFUSED || res.lastErrno == ENOENT)) {
                    usleep(15000);
                    continue;
                }
                res.status = AfeHandshakeStatus::SendError;
                close(fd);
                return res;
            }
            anySendSucceeded = true;

            const int64_t deadlineMs = monoMs() + static_cast<int64_t>(timeoutMs);
            for (;;) {
                const int64_t nowMs = monoMs();
                const int64_t remMs = deadlineMs - nowMs;
                if (remMs <= 0) {
                    break;
                }
                struct pollfd pfd{fd, POLLIN, 0};
                const int prc = poll(&pfd, 1, static_cast<int>(remMs));
                if (prc < 0) {
                    if (errno == EINTR) continue;
                    res.lastErrno = errno;
                    res.status = AfeHandshakeStatus::SendError;
                    close(fd);
                    return res;
                }
                if (prc == 0) {
                    break;
                }
                if (pfd.revents & POLLIN) {
                    uint8_t ack[32];
                    const ssize_t rn = recv(fd, ack, sizeof(ack), MSG_DONTWAIT);
                    if (rn == 10 &&
                        std::memcmp(ack, kDccEventAckMagic, 4u) == 0 &&
                        ack[4] == kDccEventTypeAfeEcgActive) {
                        const uint32_t ackSeq = static_cast<uint32_t>(ack[6]) |
                                                (static_cast<uint32_t>(ack[7]) << 8u) |
                                                (static_cast<uint32_t>(ack[8]) << 16u) |
                                                (static_cast<uint32_t>(ack[9]) << 24u);
                        if (ackSeq != seq) {
                            continue;  // Ignore stale/mismatched sequence reply
                        }
                        if (ack[5] == kDccAfeAckOk) {
                            res.status = AfeHandshakeStatus::AckOk;
                            res.lastErrno = 0;
                        } else if (ack[5] == kDccAfeAckBusy) {
                            res.status = AfeHandshakeStatus::AckBusy;
                            res.lastErrno = EBUSY;
                        } else {
                            res.status = AfeHandshakeStatus::SendError;
                            res.lastErrno = EPROTO;
                        }
                        close(fd);
                        return res;
                    }
                }
            }
        }

        close(fd);
        res.status = anySendSucceeded ? AfeHandshakeStatus::Timeout : AfeHandshakeStatus::SendError;
        if (anySendSucceeded) res.lastErrno = ETIMEDOUT;
        return res;
    }
};
// END GW_V047_HOST_TESTABLE_AFE_HANDSHAKE

static inline bool isVirtualOppoPpgHandle(int32_t handle) {
    return handle == kVirtualOppoPpgG0Handle ||
           handle == kVirtualOppoPpgIr0Handle ||
           handle == kVirtualOppoPpgR0Handle;
}

static inline void writeRawU32AsFloat(float* dst, uint32_t val) {
    std::memcpy(dst, &val, sizeof(uint32_t));
}

static inline int32_t readLeInt32(const uint8_t* p) {
    uint32_t u = static_cast<uint32_t>(p[0]) |
                 (static_cast<uint32_t>(p[1]) << 8) |
                 (static_cast<uint32_t>(p[2]) << 16) |
                 (static_cast<uint32_t>(p[3]) << 24);
    return static_cast<int32_t>(u);
}

static bool notifyDccEvent(uint8_t evType, uint8_t evVal) {
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    addr.sun_path[0] = '\0';
    const size_t nameLen = std::strlen(kDccEventsSocketName);
    std::memcpy(addr.sun_path + 1, kDccEventsSocketName, nameLen);
    const socklen_t addrLen = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + nameLen);
    const uint8_t pkt[6] = {
        kDccEventMagic[0], kDccEventMagic[1], kDccEventMagic[2], kDccEventMagic[3],
        evType, evVal,
    };
    ssize_t snt = sendto(fd, pkt, sizeof(pkt), MSG_DONTWAIT | MSG_NOSIGNAL,
                         reinterpret_cast<const sockaddr*>(&addr), addrLen);
    const int err = (snt < 0) ? errno : 0;
    close(fd);
    if (snt != static_cast<ssize_t>(sizeof(pkt))) {
        ALOGW("notifyDccEvent(type=%u val=%u) sendto failed snt=%zd errno=%d",
              static_cast<unsigned>(evType), static_cast<unsigned>(evVal), snt, err);
        return false;
    }
    return true;
}

static void notifyDccEcgLeadState(bool leadOn) {
    (void)notifyDccEvent(kDccEventTypeEcgLead, static_cast<uint8_t>(leadOn ? 1u : 0u));
}

static bool notifyDccAfeEcgActive(bool active, AfeHandshakeResult* outRes = nullptr) {
    const AfeHandshakeResult res = DccAfeHandshakeClient::requestAfeState(
        kDccEventsSocketName, active, active ? 400u : 200u, 2u);
    if (outRes) *outRes = res;
    if (res.status != AfeHandshakeStatus::AckOk) {
        ALOGW("AFE4510S handshake(active=%d seq=%u) failed: status=%u errno=%d attempts=%u",
              active ? 1 : 0, res.seq, static_cast<unsigned>(res.status),
              res.lastErrno, res.attempts);
        return false;
    }
    return true;
}

// BEGIN GW_V044_HOST_TESTABLE_SENSOR_FILTER
static constexpr const char* kSensorsDisplayOffGuardPath = "/dev/.oww251_display_off";
// 120s bio safety cap gives full headroom for 60s Health Checkup (finger-placement wait + 60s ECG/PWV)
// while still auto-reclaiming leaked listeners if an app dies without unregistering.
static constexpr int64_t kVirtualBioSensorMaxDurationNs = 120LL * 1000000000LL;
// 0 = no screen-on hard timeout for Compass (legitimate continuous use stays alive while screen is ON;
// screen-off immediately suspends hardware and screen-on auto-resumes while SensorService stays subscribed).
static constexpr int64_t kVirtualCompassMaxDurationNs = 0LL;

static bool isSensorsDisplayOffGuardActive() {
    int fd = open(kSensorsDisplayOffGuardPath, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    char ch = '0';
    const ssize_t nr = read(fd, &ch, 1);
    close(fd);
    return (nr == 1 && ch == '1');
}

// Filters internal raw Samsung BioActive AFE4510S / electrode diagnostic channels out of public
// getSensorsList() so ColorOS apps scanning Sensor.TYPE_ALL cannot accidentally power on raw
// PPG/ECG/BIA/EDA LEDs & electrodes behind SensorHubBridge's back. Internal handles are still
// captured by oww_sensors_bridge to back virtual OPPO ECG (0x110b4) and PPG Raw (0x110a9/ab/ae).
static bool isInternalSamsungBioRawSensor(int32_t type, const std::string& typeAsString) {
    if (type == kSamsungEcgSensorType) return true;
    return typeAsString == "com.samsung.sensor.ecg" ||
           typeAsString == "com.samsung.sensor.hr_raw" ||
           typeAsString == "com.samsung.sensor.ppg" ||
           typeAsString == "com.samsung.sensor.bia" ||
           typeAsString == "com.samsung.sensor.eda" ||
           typeAsString == "com.samsung.sensor.mfm";
}

static bool shouldAutoShutoffVirtualSensor(bool displayOff, int64_t activeDurationNs, int64_t maxDurationNs) {
    if (displayOff) return true;
    return (maxDurationNs > 0 && activeDurationNs >= maxDurationNs);
}
// END GW_V044_HOST_TESTABLE_SENSOR_FILTER

// BEGIN GW_V045_HOST_TESTABLE_SENSOR_LIFECYCLE
static constexpr int64_t kVirtualBioNoDataStallNs = 15LL * 1000000000LL;         // 15s zero-event CHUB stall guard
static constexpr int64_t kVirtualBioBriefScreenOffResumeNs = 10LL * 1000000000LL;// auto-resume bio on <=10s blank
static constexpr int64_t kVirtualWatchdogMinWaitNs = 50LL * 1000000LL;           // 50ms floor
static constexpr int64_t kVirtualWatchdogMaxWaitNs = 5LL * 1000000000LL;         // 5s ceiling while bio HW active

enum class VirtualSuspendReason : uint8_t {
    None = 0,
    DisplayOff = 1,
    MaxDuration = 2,
    NoDataStall = 3,
};

struct VirtualSensorLifecycle {
    // Client subscriptions owned strictly by SensorService::activate() calls (never cleared by watchdog!).
    bool ecgSub = false;
    bool ppgG0Sub = false;
    bool ppgIr0Sub = false;
    bool ppgR0Sub = false;
    bool orientSub = false;

    // Hardware suspend state managed by display transitions and bio safety/stall watchdogs.
    VirtualSuspendReason ecgSuspend = VirtualSuspendReason::None;
    VirtualSuspendReason ppgSuspend = VirtualSuspendReason::None;
    VirtualSuspendReason orientSuspend = VirtualSuspendReason::None;

    int64_t ecgStartNs = 0;
    int64_t ecgLastEventNs = 0;
    int64_t ecgSuspendSinceNs = 0;

    int64_t ppgStartNs = 0;
    int64_t ppgLastEventNs = 0;
    int64_t ppgSuspendSinceNs = 0;

    int64_t orientStartNs = 0;
    int64_t orientSuspendSinceNs = 0;

    // One-shot termination signal emitted to HeyEcg/HeyResearch when an active ECG subscription
    // is permanently suspended (>10s screen-off, 120s MaxDuration, or 15s NoDataStall), so the
    // app receives a clean native lead-off error instead of waiting forever without events.
    bool ecgTerminationPending = false;
    bool ecgTerminationSent = false;

    bool ppgSub() const { return ppgG0Sub || ppgIr0Sub || ppgR0Sub; }
    bool ecgHwWanted() const { return ecgSub && ecgSuspend == VirtualSuspendReason::None; }
    bool ppgHwWanted() const { return ppgSub() && ppgSuspend == VirtualSuspendReason::None; }
    bool orientHwWanted() const { return orientSub && orientSuspend == VirtualSuspendReason::None; }

    bool consumePendingEcgTerminationNotice() {
        const bool pending = ecgTerminationPending;
        ecgTerminationPending = false;
        return pending;
    }

    void markEcgPermanentlySuspended(VirtualSuspendReason reason, int64_t nowNs) {
        ecgSuspend = reason;
        if (ecgSuspendSinceNs == 0) ecgSuspendSinceNs = nowNs;
        if (ecgSub && !ecgTerminationSent) {
            ecgTerminationPending = true;
            ecgTerminationSent = true;
        }
    }

    void setEcgSubscribed(bool enabled, int64_t nowNs, bool displayOff) {
        ecgSub = enabled;
        ecgTerminationPending = false;
        ecgTerminationSent = false;
        if (enabled) {
            if (displayOff) {
                ecgSuspend = VirtualSuspendReason::DisplayOff;
                ecgSuspendSinceNs = nowNs;
                ecgStartNs = 0;
                ecgLastEventNs = 0;
            } else {
                ecgSuspend = VirtualSuspendReason::None;
                ecgSuspendSinceNs = 0;
                ecgStartNs = nowNs;
                ecgLastEventNs = nowNs;
            }
        } else {
            ecgSuspend = VirtualSuspendReason::None;
            ecgStartNs = 0;
            ecgLastEventNs = 0;
            ecgSuspendSinceNs = 0;
        }
    }

    void setPpgChannelSubscribed(int32_t handle, bool enabled, int64_t nowNs, bool displayOff) {
        const bool wasSub = ppgSub();
        if (handle == kVirtualOppoPpgG0Handle) ppgG0Sub = enabled;
        else if (handle == kVirtualOppoPpgIr0Handle) ppgIr0Sub = enabled;
        else if (handle == kVirtualOppoPpgR0Handle) ppgR0Sub = enabled;
        const bool nowSub = ppgSub();
        if (nowSub) {
            if (enabled && (!wasSub || ppgSuspend != VirtualSuspendReason::None)) {
                if (displayOff) {
                    ppgSuspend = VirtualSuspendReason::DisplayOff;
                    ppgSuspendSinceNs = nowNs;
                    ppgStartNs = 0;
                    ppgLastEventNs = 0;
                } else {
                    ppgSuspend = VirtualSuspendReason::None;
                    ppgSuspendSinceNs = 0;
                    ppgStartNs = nowNs;
                    ppgLastEventNs = nowNs;
                }
            }
        } else {
            ppgSuspend = VirtualSuspendReason::None;
            ppgStartNs = 0;
            ppgLastEventNs = 0;
            ppgSuspendSinceNs = 0;
        }
    }

    void setOrientSubscribed(bool enabled, int64_t nowNs, bool displayOff) {
        orientSub = enabled;
        if (enabled) {
            if (displayOff) {
                orientSuspend = VirtualSuspendReason::DisplayOff;
                orientSuspendSinceNs = nowNs;
                orientStartNs = 0;
            } else {
                orientSuspend = VirtualSuspendReason::None;
                orientSuspendSinceNs = 0;
                orientStartNs = nowNs;
            }
        } else {
            orientSuspend = VirtualSuspendReason::None;
            orientStartNs = 0;
            orientSuspendSinceNs = 0;
        }
    }

    void noteEcgEvent(int64_t nowNs) {
        if (ecgHwWanted()) {
            ecgLastEventNs = nowNs;
        }
        // While ECG owns AFE4510S, embedded PPG rides inside 128B ECG packets.
        if (ppgHwWanted()) {
            ppgLastEventNs = nowNs;
        }
    }

    void notePpgEvent(int64_t nowNs) {
        if (ppgHwWanted()) {
            ppgLastEventNs = nowNs;
        }
    }

    void evaluate(int64_t nowNs, bool displayOff) {
        if (displayOff) {
            if (ecgSub && ecgSuspend == VirtualSuspendReason::None) {
                ecgSuspend = VirtualSuspendReason::DisplayOff;
                ecgSuspendSinceNs = nowNs;
            } else if (ecgSub && ecgSuspend == VirtualSuspendReason::DisplayOff &&
                       ecgSuspendSinceNs > 0 && (nowNs - ecgSuspendSinceNs) > kVirtualBioBriefScreenOffResumeNs) {
                markEcgPermanentlySuspended(VirtualSuspendReason::MaxDuration, nowNs);
            }
            if (ppgSub() && ppgSuspend == VirtualSuspendReason::None) {
                ppgSuspend = VirtualSuspendReason::DisplayOff;
                ppgSuspendSinceNs = nowNs;
            } else if (ppgSub() && ppgSuspend == VirtualSuspendReason::DisplayOff &&
                       ppgSuspendSinceNs > 0 && (nowNs - ppgSuspendSinceNs) > kVirtualBioBriefScreenOffResumeNs) {
                ppgSuspend = VirtualSuspendReason::MaxDuration;
            }
            if (orientSub && orientSuspend == VirtualSuspendReason::None) {
                orientSuspend = VirtualSuspendReason::DisplayOff;
                orientSuspendSinceNs = nowNs;
            }
            return;
        }

        // Display ON: auto-resume Compass whenever still subscribed by SensorService (no hard 5-min kill).
        if (orientSub && orientSuspend == VirtualSuspendReason::DisplayOff) {
            orientSuspend = VirtualSuspendReason::None;
            orientSuspendSinceNs = 0;
            orientStartNs = nowNs;
        }

        // Display ON: auto-resume ECG/PPG only after a brief screen blank (<=10s); otherwise emit
        // explicit termination notice and wait for user re-subscribe instead of leaking AFE4510S.
        if (ecgSub) {
            if (ecgSuspend == VirtualSuspendReason::DisplayOff) {
                if (ecgSuspendSinceNs > 0 && (nowNs - ecgSuspendSinceNs) <= kVirtualBioBriefScreenOffResumeNs) {
                    ecgSuspend = VirtualSuspendReason::None;
                    ecgSuspendSinceNs = 0;
                    ecgStartNs = nowNs;
                    ecgLastEventNs = nowNs;
                    ecgTerminationPending = false;
                    ecgTerminationSent = false;
                } else {
                    markEcgPermanentlySuspended(VirtualSuspendReason::MaxDuration, nowNs);
                }
            } else if (ecgSuspend == VirtualSuspendReason::None) {
                if (ecgStartNs > 0 &&
                    shouldAutoShutoffVirtualSensor(false, nowNs - ecgStartNs, kVirtualBioSensorMaxDurationNs)) {
                    ecgSuspendSinceNs = nowNs;
                    markEcgPermanentlySuspended(VirtualSuspendReason::MaxDuration, nowNs);
                } else if (ecgLastEventNs > 0 && (nowNs - ecgLastEventNs) >= kVirtualBioNoDataStallNs) {
                    ecgSuspendSinceNs = nowNs;
                    markEcgPermanentlySuspended(VirtualSuspendReason::NoDataStall, nowNs);
                }
            }
        }

        if (ppgSub()) {
            if (ppgSuspend == VirtualSuspendReason::DisplayOff) {
                if (ppgSuspendSinceNs > 0 && (nowNs - ppgSuspendSinceNs) <= kVirtualBioBriefScreenOffResumeNs) {
                    ppgSuspend = VirtualSuspendReason::None;
                    ppgSuspendSinceNs = 0;
                    ppgStartNs = nowNs;
                    ppgLastEventNs = nowNs;
                } else {
                    ppgSuspend = VirtualSuspendReason::MaxDuration;
                }
            } else if (ppgSuspend == VirtualSuspendReason::None) {
                if (ppgStartNs > 0 &&
                    shouldAutoShutoffVirtualSensor(false, nowNs - ppgStartNs, kVirtualBioSensorMaxDurationNs)) {
                    ppgSuspend = VirtualSuspendReason::MaxDuration;
                    ppgSuspendSinceNs = nowNs;
                } else if (ppgLastEventNs > 0 && (nowNs - ppgLastEventNs) >= kVirtualBioNoDataStallNs) {
                    ppgSuspend = VirtualSuspendReason::NoDataStall;
                    ppgSuspendSinceNs = nowNs;
                }
            }
        }
    }

    // Returns 0 (infinite wait -> zero idle wakeups) when no bio sensor hardware is active,
    // or exact clamped wait duration until the earliest bio deadline/no-data stall check.
    int64_t nextWatchdogTimeoutNs(int64_t nowNs, bool displayOff) const {
        if (displayOff) return 0;
        int64_t earliestRemNs = -1;
        auto consider = [&](int64_t deadlineNs) {
            if (deadlineNs <= 0) return;
            const int64_t rem = (deadlineNs > nowNs) ? (deadlineNs - nowNs) : kVirtualWatchdogMinWaitNs;
            if (earliestRemNs < 0 || rem < earliestRemNs) earliestRemNs = rem;
        };
        if (ecgHwWanted()) {
            if (ecgStartNs > 0) consider(ecgStartNs + kVirtualBioSensorMaxDurationNs);
            if (ecgLastEventNs > 0) consider(ecgLastEventNs + kVirtualBioNoDataStallNs);
        }
        if (ppgHwWanted()) {
            if (ppgStartNs > 0) consider(ppgStartNs + kVirtualBioSensorMaxDurationNs);
            if (ppgLastEventNs > 0) consider(ppgLastEventNs + kVirtualBioNoDataStallNs);
        }
        if (earliestRemNs < 0) return 0;
        if (earliestRemNs < kVirtualWatchdogMinWaitNs) return kVirtualWatchdogMinWaitNs;
        if (earliestRemNs > kVirtualWatchdogMaxWaitNs) return kVirtualWatchdogMaxWaitNs;
        return earliestRemNs;
    }
};
// END GW_V045_HOST_TESTABLE_SENSOR_LIFECYCLE

// BEGIN GW_V046_HOST_TESTABLE_HW_RECONCILER
// Strict requested / actual / pending hardware reconciler for shared & virtual vendor sensors.
// Invariants enforced under serialized mExecLock + generation preemption:
//   1. Never commit `actual = enable` before the backend activate() RPC returns 0 (OK).
//   2. Backend unavailable leaves `actual` untouched and `pending() == true` with exponential backoff.
//   3. Strict cross-process + intra-process AFE4510S mutual exclusion:
//        - Enabling ECG MUST first receive a positive ACK (`notifyAfeFn(true) == true`) confirming
//          DCC's optical sensors (SpO2 / HRV / Stress / HR) are ALL OFF, AND then disable local
//          `hr` / `hrRaw`; ANY ACK BUSY / IPC error / preempt disable failure ABORTS ECG enable
//          immediately and keeps `ecg.actual == false` with exponential backoff.
//        - Disabling ECG MUST confirm ECG OFF before enabling `hr` or `hrRaw`; if ECG disable fails,
//          ABORT immediately and keep `ecg.actual == true` (NEVER overlap ECG + HR/HR_RAW).
//        - Lost AFE OFF release notifications (`notifyAfeFn(false) == false`) are tracked via
//          `mAfeReleasePending` and retried with exponential backoff until DCC positively ACKs.
//   4. Every concurrent state/handle update bumps `generation`; after each IPC/delay, stale passes
//      re-plan from the latest `requested` snapshot so out-of-order writes cannot clobber newer state.
//   5. Per-channel exponential backoff (500ms -> 1s -> 2s -> 4s -> 8s) and single-sensor fault
//      isolation (>=6 consecutive failures -> 60s low-frequency recovery with preserved fault record)
//      eliminate 50ms retry storms and prevent one broken sensor from stalling unrelated channels.
//   6. Light re-prime is serialized on `mExecLock`, checks disable/enable return codes, retries enable
//      up to 3 times if still requested, and records backoff on persistent failure.
struct BridgeChannelState {
    int32_t handle = -1;
    bool requested = false;
    bool actual = false;
    uint32_t failStreak = 0u;
    int32_t lastError = 0;
    int64_t nextRetryNs = 0;
    bool faultIsolated = false;

    bool pending() const { return handle >= 0 && requested != actual; }
    bool pendingDisable() const { return handle >= 0 && !requested && actual; }
    bool pendingEnable() const { return handle >= 0 && requested && !actual; }
    bool readyToRetry(int64_t nowNs) const {
        return pending() && (nextRetryNs <= 0 || nowNs >= nextRetryNs);
    }
};

struct BridgeHardwareHandles {
    int32_t ecg = -1;
    int32_t hrRaw = -1;
    int32_t hr = -1;
    int32_t rotVec = -1;
    int32_t mag = -1;
    int32_t accel = -1;
    int32_t light = -1;
};

struct BridgeDesiredHardware {
    bool ecg = false;
    bool hrRaw = false;
    bool hr = false;
    bool rotVec = false;
    bool mag = false;
    bool accel = false;
    bool light = false;
};

struct BridgeHardwareSnapshot {
    BridgeChannelState ecg;
    BridgeChannelState hrRaw;
    BridgeChannelState hr;
    BridgeChannelState rotVec;
    BridgeChannelState mag;
    BridgeChannelState accel;
    BridgeChannelState light;
    bool afeNotifiedOn = false;
    bool afeRequestedOn = false;
    bool afeAckedOn = false;
    bool afeReleasePending = false;
    int64_t afeReleaseNextRetryNs = 0;
    uint64_t generation = 0;

    bool anyChannelPending() const {
        return ecg.pending() || hrRaw.pending() || hr.pending() ||
               rotVec.pending() || mag.pending() || accel.pending() || light.pending();
    }

    bool anyPending() const {
        return anyChannelPending() || afeReleasePending ||
               (afeRequestedOn && !ecg.requested && !ecg.actual);
    }
};

class HardwareStateReconciler {
public:
    static constexpr int32_t kErrBackendUnavailable = -1001;
    static constexpr int32_t kErrAfeBusy = -1002;
    static constexpr int32_t kErrAfeComm = -1003;
    static constexpr uint32_t kAfeDccSettleUs = 35000u;
    static constexpr uint32_t kAfePreemptSettleUs = 40000u;
    static constexpr uint32_t kLightReprimeRetryDelayUs = 20000u;
    static constexpr int kLightReprimeMaxEnableAttempts = 3;
    static constexpr int64_t kRetryBaseBackoffNs = 500LL * 1000000LL;        // 500ms initial retry
    static constexpr int64_t kRetryMaxBackoffNs = 8000LL * 1000000LL;        // 8s exponential cap
    static constexpr int64_t kFaultIsolatedRetryNs = 60000LL * 1000000LL;    // 60s low-freq recovery
    static constexpr uint32_t kFaultIsolationThreshold = 6u;                 // 500ms..8s (5 fails), 6th -> isolated

    static int64_t computeBackoffNs(uint32_t failStreak, bool allowIsolation = true) {
        if (failStreak == 0u) return 0;
        if (allowIsolation && failStreak >= kFaultIsolationThreshold) {
            return kFaultIsolatedRetryNs;
        }
        const uint32_t shift = (failStreak > 5u) ? 4u : (failStreak - 1u);
        const int64_t backoff = kRetryBaseBackoffNs << shift;
        return (backoff > kRetryMaxBackoffNs) ? kRetryMaxBackoffNs : backoff;
    }

    void setHandles(const BridgeHardwareHandles& h) {
        std::lock_guard<std::mutex> lk(mStateLock);
        mEcg.handle = h.ecg;
        mHrRaw.handle = h.hrRaw;
        mHr.handle = h.hr;
        mRotVec.handle = h.rotVec;
        mMag.handle = h.mag;
        mAccel.handle = h.accel;
        mLight.handle = h.light;
    }

    uint64_t updateDesired(const BridgeHardwareHandles& h, const BridgeDesiredHardware& d) {
        std::lock_guard<std::mutex> lk(mStateLock);
        bool changed = false;
        auto setCh = [&](BridgeChannelState& ch, int32_t handle, bool want) {
            const bool req = (handle >= 0) && want;
            if (ch.handle != handle || ch.requested != req) {
                ch.handle = handle;
                ch.requested = req;
                // A fresh transition must be attempted immediately without waiting on an old backoff,
                // while preserving fault record (failStreak/lastError/faultIsolated) until hardware succeeds.
                ch.nextRetryNs = 0;
                changed = true;
            }
        };
        const bool prevEcgReq = mEcg.requested;
        setCh(mEcg, h.ecg, d.ecg);
        setCh(mHrRaw, h.hrRaw, d.hrRaw);
        setCh(mHr, h.hr, d.hr);
        setCh(mRotVec, h.rotVec, d.rotVec);
        setCh(mMag, h.mag, d.mag);
        setCh(mAccel, h.accel, d.accel);
        setCh(mLight, h.light, d.light);
        if (prevEcgReq && !mEcg.requested && mAfeRequestedOn) {
            mAfeReleaseNextRetryNs = 0;
        }
        if (changed) {
            ++mGeneration;
        }
        return mGeneration;
    }

    void resetAllForReinit() {
        std::lock_guard<std::mutex> execLk(mExecLock);
        std::lock_guard<std::mutex> stLk(mStateLock);
        auto resetCh = [](BridgeChannelState& ch) {
            ch.requested = false;
            ch.actual = false;
            ch.failStreak = 0u;
            ch.lastError = 0;
            ch.nextRetryNs = 0;
            ch.faultIsolated = false;
        };
        resetCh(mEcg);
        resetCh(mHrRaw);
        resetCh(mHr);
        resetCh(mRotVec);
        resetCh(mMag);
        resetCh(mAccel);
        resetCh(mLight);
        mAfeRequestedOn = false;
        mAfeAckedOn = false;
        // A successful vendor initialize resets all channels, but the DCC process may
        // have survived even a complete HAL restart. Reassert OFF on a fresh process too.
        // Reconcile retries a lost ACK independently of backend availability.
        mAfeReleasePending = true;
        mAfeReleaseFailStreak = 0u;
        mAfeReleaseNextRetryNs = 0;
        mBackendFailStreak = 0u;
        mBackendNextRetryNs = 0;
        ++mGeneration;
    }

    BridgeHardwareSnapshot snapshot() const {
        std::lock_guard<std::mutex> lk(mStateLock);
        return snapshotLocked();
    }

    bool isEcgActualOn() const {
        std::lock_guard<std::mutex> lk(mStateLock);
        return mEcg.actual;
    }

    bool isHrRawActualOn() const {
        std::lock_guard<std::mutex> lk(mStateLock);
        return mHrRaw.actual;
    }

    bool hasPending() const {
        std::lock_guard<std::mutex> lk(mStateLock);
        return snapshotLocked().anyPending();
    }

    // Returns exact wait duration (ns) until the earliest pending retry/recovery deadline,
    // or 0 if nothing is pending. Guarantees wait >= kRetryBaseBackoffNs (500ms) when backed off,
    // eliminating the old 50ms (20 Hz) retry storm.
    int64_t nextRetryWaitNs(int64_t nowNs) const {
        std::lock_guard<std::mutex> lk(mStateLock);
        const BridgeHardwareSnapshot s = snapshotLocked();
        if (!s.anyPending()) return 0;

        int64_t earliest = -1;
        auto considerDeadline = [&](int64_t deadlineNs) {
            int64_t rem = kRetryBaseBackoffNs;
            if (deadlineNs > nowNs) {
                rem = deadlineNs - nowNs;
            }
            if (earliest < 0 || rem < earliest) {
                earliest = rem;
            }
        };

        if (mAfeReleasePending || (mAfeRequestedOn && !mEcg.requested && !mEcg.actual)) {
            considerDeadline(mAfeReleaseNextRetryNs);
        }
        auto considerCh = [&](const BridgeChannelState& ch) {
            if (!ch.pending()) return;
            // Both the channel and backend must be ready. AFE OFF above needs neither.
            considerDeadline(std::max(ch.nextRetryNs, mBackendNextRetryNs));
        };
        considerCh(mEcg);
        considerCh(mHrRaw);
        considerCh(mHr);
        considerCh(mRotVec);
        considerCh(mMag);
        considerCh(mAccel);
        considerCh(mLight);
        return (earliest > 0) ? earliest : kRetryBaseBackoffNs;
    }

    int32_t reconcile(
            int64_t nowNs,
            const std::function<bool()>& hasBackendFn,
            const std::function<int32_t(int32_t handle, bool enable)>& activateFn,
            const std::function<bool(bool active)>& notifyAfeFn,
            const std::function<void()>& notifyLeadOffFn,
            const std::function<void(uint32_t usec)>& sleepUsFn) {
        std::lock_guard<std::mutex> execLk(mExecLock);
        int32_t firstErr = 0;
        constexpr int kMaxPasses = 32;

        auto releaseAfeOff = [&]() -> bool {
            const bool relOk = notifyAfeFn ? notifyAfeFn(false) : true;
            std::lock_guard<std::mutex> stLk(mStateLock);
            if (relOk) {
                mAfeRequestedOn = false;
                mAfeAckedOn = false;
                mAfeReleasePending = false;
                mAfeReleaseFailStreak = 0u;
                mAfeReleaseNextRetryNs = 0;
            } else {
                mAfeAckedOn = false;
                mAfeReleasePending = true;
                ++mAfeReleaseFailStreak;
                // Back off 500ms -> 1s -> 2s -> 4s -> 8s -> 60s so a persistent DCC outage
                // cannot wake the AP every 8s overnight while still recovering AFE OFF.
                mAfeReleaseNextRetryNs = nowNs + computeBackoffNs(mAfeReleaseFailStreak, true);
            }
            return relOk;
        };

        for (int pass = 0; pass < kMaxPasses; ++pass) {
            BridgeHardwareSnapshot snap;
            {
                std::lock_guard<std::mutex> stLk(mStateLock);
                snap = snapshotLocked();
            }

            // Re-sync pending AFE OFF release whenever ECG is neither requested nor active.
            if (!snap.ecg.requested && !snap.ecg.actual &&
                (snap.afeRequestedOn || snap.afeReleasePending)) {
                if (!snap.afeReleasePending || snap.afeReleaseNextRetryNs <= 0 ||
                    nowNs >= snap.afeReleaseNextRetryNs) {
                    if (!releaseAfeOff() && firstErr == 0) {
                        firstErr = kErrAfeComm;
                    }
                    std::lock_guard<std::mutex> stLk(mStateLock);
                    snap = snapshotLocked();
                }
            }

            if (!snap.anyChannelPending()) {
                return firstErr;
            }

            // Skip backend probe if no pending channel is ready to run yet (all in backoff/isolated).
            const bool anyChannelReady =
                snap.ecg.readyToRetry(nowNs) || snap.hrRaw.readyToRetry(nowNs) ||
                snap.hr.readyToRetry(nowNs) || snap.rotVec.readyToRetry(nowNs) ||
                snap.mag.readyToRetry(nowNs) || snap.accel.readyToRetry(nowNs) ||
                snap.light.readyToRetry(nowNs);
            if (!anyChannelReady) {
                return firstErr;
            }

            if (!backendReady(nowNs, hasBackendFn)) {
                if (snap.afeRequestedOn && !snap.ecg.actual && !snap.afeReleasePending) {
                    (void)releaseAfeOff();
                }
                return (firstErr != 0) ? firstErr : kErrBackendUnavailable;
            }
            auto isStale = [&]() -> bool {
                std::lock_guard<std::mutex> stLk(mStateLock);
                return mGeneration != snap.generation;
            };

            auto doToggle = [&](BridgeChannelState HardwareStateReconciler::*member,
                                int32_t handle, bool enable, uint32_t postDelayUs) -> int32_t {
                if (handle < 0) return 0;
                const int32_t rc = activateFn ? activateFn(handle, enable) : kErrBackendUnavailable;
                if (rc == 0) {
                    {
                        std::lock_guard<std::mutex> stLk(mStateLock);
                        recordSuccessLocked(this->*member, enable);
                    }
                    if (postDelayUs > 0u && sleepUsFn) {
                        sleepUsFn(postDelayUs);
                    }
                } else {
                    std::lock_guard<std::mutex> stLk(mStateLock);
                    recordFailureLocked(this->*member, rc, nowNs);
                }
                return rc;
            };

            // Phase 1a: Enabling ECG — strictly require positive DCC AFE ACK OK FIRST,
            // then preempt local HR and HR_RAW; abort immediately on ANY ACK BUSY / error / preempt fail.
            if (snap.ecg.pendingEnable() && snap.ecg.readyToRetry(nowNs)) {
                bool ecgCanProceed = true;
                if (!snap.afeAckedOn) {
                    {
                        std::lock_guard<std::mutex> stLk(mStateLock);
                        mAfeRequestedOn = true;
                    }
                    const bool afeOk = notifyAfeFn ? notifyAfeFn(true) : true;
                    if (!afeOk) {
                        {
                            std::lock_guard<std::mutex> stLk(mStateLock);
                            recordFailureLocked(mEcg, kErrAfeBusy, nowNs);
                        }
                        if (firstErr == 0) firstErr = kErrAfeBusy;
                        ecgCanProceed = false;
                    } else {
                        {
                            std::lock_guard<std::mutex> stLk(mStateLock);
                            mAfeAckedOn = true;
                            mAfeReleasePending = false;
                            mAfeReleaseFailStreak = 0u;
                            mAfeReleaseNextRetryNs = 0;
                        }
                        if (sleepUsFn) sleepUsFn(kAfeDccSettleUs);
                        if (isStale()) continue;
                    }
                }
                if (ecgCanProceed) {
                    if (snap.hr.handle >= 0 && snap.hr.actual) {
                        const int32_t rc = doToggle(&HardwareStateReconciler::mHr,
                                                    snap.hr.handle, false, kAfePreemptSettleUs);
                        if (rc != 0) {
                            {
                                std::lock_guard<std::mutex> stLk(mStateLock);
                                recordFailureLocked(mEcg, rc, nowNs);
                            }
                            (void)releaseAfeOff();
                            return rc;
                        }
                        if (isStale()) continue;
                    }
                    if (snap.hrRaw.handle >= 0 && snap.hrRaw.actual) {
                        const int32_t rc = doToggle(&HardwareStateReconciler::mHrRaw,
                                                    snap.hrRaw.handle, false, kAfePreemptSettleUs);
                        if (rc != 0) {
                            {
                                std::lock_guard<std::mutex> stLk(mStateLock);
                                recordFailureLocked(mEcg, rc, nowNs);
                            }
                            (void)releaseAfeOff();
                            return rc;
                        }
                        if (isStale()) continue;
                    }
                    // Re-verify generation + AFE ACK + mutual exclusion invariant before enabling ECG.
                    {
                        std::lock_guard<std::mutex> stLk(mStateLock);
                        if (mGeneration != snap.generation) continue;
                        if (!mEcg.requested || !mAfeAckedOn || mHr.actual || mHrRaw.actual) continue;
                    }
                    const int32_t rc = doToggle(&HardwareStateReconciler::mEcg,
                                                snap.ecg.handle, true, 0u);
                    if (rc != 0) {
                        (void)releaseAfeOff();
                        if (firstErr == 0) firstErr = rc;
                        if (!snap.rotVec.readyToRetry(nowNs) && !snap.mag.readyToRetry(nowNs) &&
                            !snap.accel.readyToRetry(nowNs) && !snap.light.readyToRetry(nowNs)) {
                            return firstErr;
                        }
                    } else {
                        continue;
                    }
                }
            }

            // Phase 1b: Disabling ECG — MUST confirm ECG OFF before restoring HR / HR_RAW.
            if (snap.ecg.pendingDisable() && snap.ecg.readyToRetry(nowNs)) {
                if (notifyLeadOffFn) notifyLeadOffFn();
                const int32_t rc = doToggle(&HardwareStateReconciler::mEcg,
                                            snap.ecg.handle, false, kAfePreemptSettleUs);
                if (rc != 0) {
                    // ECG failed to turn OFF: abort immediately so HR/HR_RAW NEVER overlap AFE4510S.
                    return rc;
                }
                if (!releaseAfeOff() && firstErr == 0) {
                    firstErr = kErrAfeComm;
                }
                continue;
            }

            // Phase 2: Reconcile remaining ready channels (HR_RAW, HR, RotVec, Mag, Accel, Light).
            // Channels currently backed off or fault-isolated are skipped without IPC.
            bool madeProgress = false;
            bool preempted = false;

            auto reconcileOne = [&](BridgeChannelState HardwareStateReconciler::*member,
                                    const BridgeChannelState& ch, bool opticalAfeChannel) {
                if (preempted || !ch.readyToRetry(nowNs)) return;
                if (opticalAfeChannel && ch.requested) {
                    // Hard AFE4510S invariant: NEVER enable HR / HR_RAW while ECG or AFE lock is active.
                    std::lock_guard<std::mutex> stLk(mStateLock);
                    if (mEcg.actual || mAfeAckedOn) return;
                }
                const int32_t rc = doToggle(member, ch.handle, ch.requested, 0u);
                if (rc == 0) {
                    madeProgress = true;
                } else if (firstErr == 0) {
                    firstErr = rc;
                }
                if (isStale()) preempted = true;
            };

            reconcileOne(&HardwareStateReconciler::mHrRaw, snap.hrRaw, true);
            reconcileOne(&HardwareStateReconciler::mHr, snap.hr, true);
            reconcileOne(&HardwareStateReconciler::mRotVec, snap.rotVec, false);
            reconcileOne(&HardwareStateReconciler::mMag, snap.mag, false);
            reconcileOne(&HardwareStateReconciler::mAccel, snap.accel, false);
            reconcileOne(&HardwareStateReconciler::mLight, snap.light, false);

            if (preempted || madeProgress) {
                continue;
            }
            return firstErr;
        }
        return firstErr;
    }

    // Convenience overload using current steady_clock nanoseconds for callers without explicit clock.
    int32_t reconcile(
            const std::function<bool()>& hasBackendFn,
            const std::function<int32_t(int32_t handle, bool enable)>& activateFn,
            const std::function<bool(bool active)>& notifyAfeFn,
            const std::function<void()>& notifyLeadOffFn,
            const std::function<void(uint32_t usec)>& sleepUsFn) {
        const int64_t nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        return reconcile(nowNs, hasBackendFn, activateFn, notifyAfeFn, notifyLeadOffFn, sleepUsFn);
    }

    // Serialized screen-on Light sensor re-prime (disable -> bounded enable retry).
    // Never lies about `light.actual`: if disable fails, actual stays true; if all enable retries
    // fail, actual stays false with `light.pendingEnable() == true` and backoff recorded.
    int32_t reprimeLight(
            int64_t nowNs,
            const std::function<bool()>& hasBackendFn,
            const std::function<int32_t(int32_t handle, bool enable)>& activateFn,
            const std::function<void(uint32_t usec)>& sleepUsFn) {
        std::lock_guard<std::mutex> execLk(mExecLock);
        int32_t lightHandle = -1;
        bool requested = false;
        bool actual = false;
        {
            std::lock_guard<std::mutex> stLk(mStateLock);
            lightHandle = mLight.handle;
            requested = mLight.requested;
            actual = mLight.actual;
        }
        if (lightHandle < 0 || !requested) return 0;
        if (!backendReady(nowNs, hasBackendFn)) return kErrBackendUnavailable;

        if (actual) {
            const int32_t disRc = activateFn ? activateFn(lightHandle, false) : kErrBackendUnavailable;
            if (disRc != 0) {
                std::lock_guard<std::mutex> stLk(mStateLock);
                recordFailureLocked(mLight, disRc, nowNs);
                return disRc;
            }
            {
                std::lock_guard<std::mutex> stLk(mStateLock);
                mLight.actual = false;
            }
        }

        int32_t lastErr = 0;
        for (int attempt = 0; attempt < kLightReprimeMaxEnableAttempts; ++attempt) {
            {
                std::lock_guard<std::mutex> stLk(mStateLock);
                if (!mLight.requested) {
                    // Subscription was cancelled while re-priming: actual==false matches requested.
                    recordSuccessLocked(mLight, false);
                    return 0;
                }
            }
            const int32_t enRc = activateFn ? activateFn(lightHandle, true) : kErrBackendUnavailable;
            if (enRc == 0) {
                std::lock_guard<std::mutex> stLk(mStateLock);
                recordSuccessLocked(mLight, true);
                return 0;
            }
            lastErr = enRc;
            if (attempt + 1 < kLightReprimeMaxEnableAttempts && sleepUsFn) {
                sleepUsFn(kLightReprimeRetryDelayUs);
            }
        }
        {
            std::lock_guard<std::mutex> stLk(mStateLock);
            recordFailureLocked(mLight, lastErr, nowNs);
        }
        return lastErr;
    }

    int32_t reprimeLight(
            const std::function<bool()>& hasBackendFn,
            const std::function<int32_t(int32_t handle, bool enable)>& activateFn,
            const std::function<void(uint32_t usec)>& sleepUsFn) {
        const int64_t nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        return reprimeLight(nowNs, hasBackendFn, activateFn, sleepUsFn);
    }

private:
    static void recordSuccessLocked(BridgeChannelState& ch, bool newActual) {
        ch.actual = newActual;
        ch.failStreak = 0u;
        ch.lastError = 0;
        ch.nextRetryNs = 0;
        ch.faultIsolated = false;
    }

    static void recordFailureLocked(BridgeChannelState& ch, int32_t err, int64_t nowNs) {
        ++ch.failStreak;
        ch.lastError = err;
        if (ch.failStreak >= kFaultIsolationThreshold) {
            ch.faultIsolated = true;
        }
        ch.nextRetryNs = nowNs + computeBackoffNs(ch.failStreak, true);
    }

    BridgeHardwareSnapshot snapshotLocked() const {
        BridgeHardwareSnapshot s;
        s.ecg = mEcg;
        s.hrRaw = mHrRaw;
        s.hr = mHr;
        s.rotVec = mRotVec;
        s.mag = mMag;
        s.accel = mAccel;
        s.light = mLight;
        s.afeNotifiedOn = mAfeAckedOn;
        s.afeRequestedOn = mAfeRequestedOn;
        s.afeAckedOn = mAfeAckedOn;
        s.afeReleasePending = mAfeReleasePending;
        s.afeReleaseNextRetryNs = mAfeReleaseNextRetryNs;
        s.generation = mGeneration;
        return s;
    }

    // Caller holds mExecLock. Never hold mStateLock across a Binder lookup.
    bool backendReady(int64_t nowNs, const std::function<bool()>& probe) {
        {
            std::lock_guard<std::mutex> lk(mStateLock);
            if (mBackendNextRetryNs > nowNs) return false;
        }
        const bool ready = !probe || probe();
        std::lock_guard<std::mutex> lk(mStateLock);
        if (ready) {
            mBackendFailStreak = 0u;
            mBackendNextRetryNs = 0;
        } else {
            ++mBackendFailStreak;
            mBackendNextRetryNs = nowNs + computeBackoffNs(mBackendFailStreak);
        }
        return ready;
    }

    mutable std::mutex mExecLock;
    mutable std::mutex mStateLock;
    BridgeChannelState mEcg{};
    BridgeChannelState mHrRaw{};
    BridgeChannelState mHr{};
    BridgeChannelState mRotVec{};
    BridgeChannelState mMag{};
    BridgeChannelState mAccel{};
    BridgeChannelState mLight{};
    bool mAfeRequestedOn = false;
    bool mAfeAckedOn = false;
    bool mAfeReleasePending = false;
    uint32_t mAfeReleaseFailStreak = 0u;
    int64_t mAfeReleaseNextRetryNs = 0;
    uint32_t mBackendFailStreak = 0u;
    int64_t mBackendNextRetryNs = 0;
    uint64_t mGeneration = 0;
};
// END GW_V046_HOST_TESTABLE_HW_RECONCILER

static int64_t sensorsSteadyNs() {
    struct timespec ts {};
    if (clock_gettime(CLOCK_BOOTTIME, &ts) == 0) {
        return static_cast<int64_t>(ts.tv_sec) * 1000000000LL + static_cast<int64_t>(ts.tv_nsec);
    }
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Event-driven inotify watcher on /dev/.oww251_display_off (drops /dev dir watch once attached ->
// zero spurious wakeups from unrelated /dev nodes, instant suspend on screen-off & resume on screen-on).
class SensorsDisplayOffWatcher {
public:
    explicit SensorsDisplayOffWatcher(const char* path = kSensorsDisplayOffGuardPath)
        : mPath(path ? path : kSensorsDisplayOffGuardPath) {
        const size_t slash = mPath.rfind('/');
        if (slash != std::string::npos) {
            mDir = (slash == 0u) ? "/" : mPath.substr(0u, slash);
            mBase = mPath.substr(slash + 1u);
        } else {
            mDir = ".";
            mBase = mPath;
        }
        mInotifyFd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
        if (mInotifyFd >= 0) {
            ensureWatch();
        }
    }
    ~SensorsDisplayOffWatcher() {
        if (mInotifyFd >= 0) close(mInotifyFd);
    }
    SensorsDisplayOffWatcher(const SensorsDisplayOffWatcher&) = delete;
    SensorsDisplayOffWatcher& operator=(const SensorsDisplayOffWatcher&) = delete;

    int fd() const { return mInotifyFd; }
    bool hasWatch() const { return mInotifyFd >= 0 && (mFileWd >= 0 || mDirWd >= 0); }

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
                if (ev->mask & IN_Q_OVERFLOW) {
                    relevant = true;
                    needRewatch = true;
                } else if (ev->wd == mFileWd) {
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

static V2_1::SensorInfo makeVirtualOppoEcgSensorInfo() {
    V2_1::SensorInfo info{};
    info.sensorHandle = kVirtualOppoEcgHandle;
    info.name = "OPPO Virtual ECG (AFE4510S Bridge)";
    info.vendor = "OPPO";
    info.version = 5;
    info.type = static_cast<V2_1::SensorType>(kOppoEcgSensorType);
    info.typeAsString = "com.oplus.sensor.ecg";
    info.maxRange = 1000000.0f;
    info.resolution = 1.0f;
    info.power = 4.0f;
    info.minDelay = 4000;     // 250 Hz (matches HeyEcg ecgSamplingRate=250)
    info.maxDelay = 1000000;
    info.fifoReservedEventCount = 0;
    info.fifoMaxEventCount = 128;
    info.requiredPermission = "android.permission.BODY_SENSORS";
    info.flags = 0;           // continuous, non-wakeup
    return info;
}

static V2_1::SensorInfo makeVirtualOppoPpgSensorInfo(int32_t handle,
                                                     int32_t sensorType,
                                                     const char* name,
                                                     const char* typeStr) {
    V2_1::SensorInfo info{};
    info.sensorHandle = handle;
    info.name = name;
    info.vendor = "OPPO";
    info.version = 1;
    info.type = static_cast<V2_1::SensorType>(sensorType);
    info.typeAsString = typeStr;
    info.maxRange = 16777215.0f;
    info.resolution = 1.0f;
    info.power = 2.0f;
    info.minDelay = 4000;     // 250 Hz lockstep PPG stream (matches libpwvLib.so 250 Hz)
    info.maxDelay = 1000000;
    info.fifoReservedEventCount = 0;
    info.fifoMaxEventCount = 64;
    info.requiredPermission = "android.permission.BODY_SENSORS";
    info.flags = 0;           // continuous, non-wakeup
    return info;
}

// ============================================================================
// Virtual Android SensorType::ORIENTATION (3) for HeyCompass
// SM-L705F multihal exposes ROTATION_VECTOR (11), MAGNETIC_FIELD (2, AK09918C),
// and ACCELEROMETER (1, LSM6DSV), but omits legacy ORIENTATION (3).
// Synthesizes exact AOSP OrientationSensor degrees (azimuth [0,360), pitch [-180,180],
// roll [-90,90]) while propagating real AK09918C magnetometer calibration accuracy.
// ============================================================================

static V2_1::SensorInfo makeVirtualOppoOrientationSensorInfo() {
    V2_1::SensorInfo info{};
    info.sensorHandle = kVirtualOppoOrientationHandle;
    info.name = "OPPO Virtual Orientation (Compass Bridge)";
    info.vendor = "OPPO";
    info.version = 1;
    info.type = V2_1::SensorType::ORIENTATION;
    info.typeAsString = "android.sensor.orientation";
    info.maxRange = 360.0f;
    info.resolution = 0.01f;
    info.power = 1.5f;
    info.minDelay = 20000;    // 50 Hz
    info.maxDelay = 200000;
    info.fifoReservedEventCount = 0;
    info.fifoMaxEventCount = 0;
    info.requiredPermission = "";
    info.flags = 0;           // continuous, non-wakeup
    return info;
}

static void computeAndroidOrientationDegFromMatrix(const double R[9],
                                                   float* outAzimuthDeg,
                                                   float* outPitchDeg,
                                                   float* outRollDeg) {
    constexpr double kRadToDeg = 180.0 / 3.14159265358979323846;
    double az = std::atan2(R[1], R[4]) * kRadToDeg;
    if (!std::isfinite(az)) az = 0.0;
    if (az < 0.0) az += 360.0;
    if (az >= 360.0) az -= 360.0;

    double pitch = std::atan2(-R[7], R[8]) * kRadToDeg;
    if (!std::isfinite(pitch)) pitch = 0.0;

    double negR6 = -R[6];
    if (negR6 > 1.0) negR6 = 1.0;
    if (negR6 < -1.0) negR6 = -1.0;
    double roll = std::asin(negR6) * kRadToDeg;
    if (!std::isfinite(roll)) roll = 0.0;

    if (outAzimuthDeg) *outAzimuthDeg = static_cast<float>(az);
    if (outPitchDeg) *outPitchDeg = static_cast<float>(pitch);
    if (outRollDeg) *outRollDeg = static_cast<float>(roll);
}

static bool computeAndroidOrientationDegFromQuaternion(float qx, float qy, float qz, float qw,
                                                       bool hasQw,
                                                       float* outAzimuthDeg,
                                                       float* outPitchDeg,
                                                       float* outRollDeg) {
    double q1 = static_cast<double>(qx);
    double q2 = static_cast<double>(qy);
    double q3 = static_cast<double>(qz);
    double q0 = static_cast<double>(qw);
    if (!std::isfinite(q1) || !std::isfinite(q2) || !std::isfinite(q3)) return false;
    if (!hasQw || !std::isfinite(q0)) {
        const double rem = 1.0 - (q1 * q1 + q2 * q2 + q3 * q3);
        q0 = (rem > 0.0) ? std::sqrt(rem) : 0.0;
    }
    const double normSq = q1 * q1 + q2 * q2 + q3 * q3 + q0 * q0;
    if (normSq < 1e-8) return false;
    const double invNorm = 1.0 / std::sqrt(normSq);
    q1 *= invNorm;
    q2 *= invNorm;
    q3 *= invNorm;
    q0 *= invNorm;

    const double sq_q1 = 2.0 * q1 * q1;
    const double sq_q2 = 2.0 * q2 * q2;
    const double sq_q3 = 2.0 * q3 * q3;
    const double q1_q2 = 2.0 * q1 * q2;
    const double q3_q0 = 2.0 * q3 * q0;
    const double q1_q3 = 2.0 * q1 * q3;
    const double q2_q0 = 2.0 * q2 * q0;
    const double q2_q3 = 2.0 * q2 * q3;
    const double q1_q0 = 2.0 * q1 * q0;

    const double R[9] = {
        1.0 - sq_q2 - sq_q3, q1_q2 - q3_q0,       q1_q3 + q2_q0,
        q1_q2 + q3_q0,       1.0 - sq_q1 - sq_q3, q2_q3 - q1_q0,
        q1_q3 - q2_q0,       q2_q3 + q1_q0,       1.0 - sq_q1 - sq_q2,
    };
    computeAndroidOrientationDegFromMatrix(R, outAzimuthDeg, outPitchDeg, outRollDeg);
    return true;
}

static bool computeAndroidOrientationDegFromAccelMag(float ax, float ay, float az,
                                                     float mx, float my, float mz,
                                                     float* outAzimuthDeg,
                                                     float* outPitchDeg,
                                                     float* outRollDeg) {
    const double Ax = static_cast<double>(ax);
    const double Ay = static_cast<double>(ay);
    const double Az = static_cast<double>(az);
    const double Ex = static_cast<double>(mx);
    const double Ey = static_cast<double>(my);
    const double Ez = static_cast<double>(mz);

    const double normSqA = Ax * Ax + Ay * Ay + Az * Az;
    if (!std::isfinite(normSqA) || normSqA < 0.01) return false;

    double Hx = Ey * Az - Ez * Ay;
    double Hy = Ez * Ax - Ex * Az;
    double Hz = Ex * Ay - Ey * Ax;
    const double normH = std::sqrt(Hx * Hx + Hy * Hy + Hz * Hz);
    if (!std::isfinite(normH) || normH < 0.1) return false;
    const double invH = 1.0 / normH;
    Hx *= invH;
    Hy *= invH;
    Hz *= invH;

    const double invA = 1.0 / std::sqrt(normSqA);
    const double ux = Ax * invA;
    const double uy = Ay * invA;
    const double uz = Az * invA;

    const double Mx = uy * Hz - uz * Hy;
    const double My = uz * Hx - ux * Hz;
    const double Mz = ux * Hy - uy * Hx;

    const double R[9] = {
        Hx, Hy, Hz,
        Mx, My, Mz,
        ux, uy, uz,
    };
    computeAndroidOrientationDegFromMatrix(R, outAzimuthDeg, outPitchDeg, outRollDeg);
    return true;
}

static V1_0::SensorStatus headingAccuracyRadToSensorStatus(float headingAccRad) {
    if (!std::isfinite(headingAccRad) || headingAccRad <= 0.0f) {
        return V1_0::SensorStatus::UNRELIABLE;
    }
    if (headingAccRad <= 0.18f) return V1_0::SensorStatus::ACCURACY_HIGH;
    if (headingAccRad <= 0.40f) return V1_0::SensorStatus::ACCURACY_MEDIUM;
    if (headingAccRad <= 0.80f) return V1_0::SensorStatus::ACCURACY_LOW;
    return V1_0::SensorStatus::UNRELIABLE;
}

struct SamsungEcgStreamState {
    static constexpr uint32_t kPpgMaxStalePackets = 3u;
    bool leadOnEstablished = false;
    bool carryValid = false;
    float carrySample = 0.0f;
    int64_t carryTsNs = 0;
    uint32_t frameSeq = 0;
    uint32_t startupGuardPackets = 0;
    int lastNotifiedLeadOn = -1;
    // Lockstep 250 Hz embedded PPG state synchronized with ECG frameSeq for HeyResearch PwvDataBuilder
    uint32_t lastBatchStartFrame = 0;
    size_t lastEmittedSamples = 0;
    bool ppgCarryValid = false;
    bool ppgCarryValidG = false;
    bool ppgCarryValidIr = false;
    bool ppgCarryValidR = false;
    float ppgCarryG = 0.0f;
    float ppgCarryIr = 0.0f;
    float ppgCarryR = 0.0f;
    int64_t ppgCarryTsNs = 0;
    bool ppgHasPrev = false;
    float ppgPrevG = 0.0f;
    float ppgPrevIr = 0.0f;
    float ppgPrevR = 0.0f;
    bool ppgHasPrevG = false;
    bool ppgHasPrevIr = false;
    bool ppgHasPrevR = false;
    bool ppgHasValidWord = false;
    bool ppgHasValidG = false;
    bool ppgHasValidIr = false;
    bool ppgHasValidR = false;
    uint32_t ppgStaleG = 0u;
    uint32_t ppgStaleIr = 0u;
    uint32_t ppgStaleR = 0u;
    float ppgLastG = 0.0f;
    float ppgLastIr = 0.0f;
    float ppgLastR = 0.0f;

    void resetPpgStream() {
        lastBatchStartFrame = 0;
        lastEmittedSamples = 0;
        ppgCarryValid = false;
        ppgCarryValidG = false;
        ppgCarryValidIr = false;
        ppgCarryValidR = false;
        ppgCarryG = 0.0f;
        ppgCarryIr = 0.0f;
        ppgCarryR = 0.0f;
        ppgCarryTsNs = 0;
        ppgHasPrev = false;
        ppgPrevG = 0.0f;
        ppgPrevIr = 0.0f;
        ppgPrevR = 0.0f;
        ppgHasPrevG = false;
        ppgHasPrevIr = false;
        ppgHasPrevR = false;
        ppgHasValidWord = false;
        ppgHasValidG = false;
        ppgHasValidIr = false;
        ppgHasValidR = false;
        ppgStaleG = 0u;
        ppgStaleIr = 0u;
        ppgStaleR = 0u;
        ppgLastG = 0.0f;
        ppgLastIr = 0.0f;
        ppgLastR = 0.0f;
    }

    void reset() {
        leadOnEstablished = false;
        carryValid = false;
        carrySample = 0.0f;
        carryTsNs = 0;
        startupGuardPackets = 0;
        lastNotifiedLeadOn = -1;
        resetPpgStream();
    }
};

struct ParsedSamsungEcgPacket {
    bool leadOn = false;
    bool railSaturated = false;
    bool hasEmbeddedPpg = false;
    uint8_t rawLeadOffByte = 0xFFu;
    uint8_t countFlag = 0u;
    uint8_t accuracy = 0u;
    int32_t adcOffset = 0;
    size_t sample250Count = 0u;
    float oppoSamples250[5] = {};
    int32_t embeddedPpgWords[6] = {};
};

static inline float clampPpgAdc24(double val) {
    if (!std::isfinite(val)) return 0.0f;
    // Stay strictly inside +-2^23 (-8388608..8388607) so libpwvLib.so ppgoverflowflag never false-trips.
    if (val > 8388607.0) val = 8388607.0;
    if (val < -8388607.0) val = -8388607.0;
    return static_cast<float>(std::round(val));
}

static ParsedSamsungEcgPacket decodeSamsungEcgPacketV1(const uint8_t pkt[128]) {
    ParsedSamsungEcgPacket res{};
    if (!pkt) return res;
    res.rawLeadOffByte = pkt[58];
    res.leadOn = (res.rawLeadOffByte == 0u);
    res.countFlag = pkt[61];
    res.accuracy = pkt[108];
    res.adcOffset = readLeInt32(pkt + 116);

    for (size_t i = 0; i < 6u; ++i) {
        res.embeddedPpgWords[i] = readLeInt32(pkt + 64u + i * 4u);
    }
    // Verified SM-L705F ECGHandler.parseECGEventVersion1:
    //   pkt[72] (w[2]) = ppg_green[0], pkt[84] (w[5]) = ppg_green[1] (valid only when countFlag == 1).
    // libpwvLib.so v3.0.3 computes PWV solely from Green PPG (gpd1..4), so startup guard waits for Green PPG.
    const bool hasTwoPpg = (res.countFlag == 1u);
    res.hasEmbeddedPpg = (res.embeddedPpgWords[2] != 0) || (hasTwoPpg && res.embeddedPpgWords[5] != 0);

    double rawMv[10] = {};
    const size_t rawCount = (res.countFlag != 0u) ? 10u : 5u;
    for (size_t i = 0; i < rawCount; ++i) {
        const int32_t rawSample = readLeInt32(pkt + 16u + i * 4u);
        const int64_t centered = static_cast<int64_t>(rawSample) - static_cast<int64_t>(res.adcOffset);
        if (centered >= kEcgStartupRailRawThreshold || centered <= -kEcgStartupRailRawThreshold) {
            res.railSaturated = true;
        }
        rawMv[i] = static_cast<double>(centered) * kSamsungEcgMvPerLsb;
    }

    res.sample250Count = 5u;
    for (size_t j = 0; j < 5u; ++j) {
        const double mv250 = (res.countFlag != 0u)
            ? (0.5 * (rawMv[2u * j] + rawMv[2u * j + 1u]))
            : rawMv[j];
        double scaled = std::round(mv250 * kOppoEcgCountsPerMv);
        if (!std::isfinite(scaled)) scaled = 0.0;
        if (scaled > 8388607.0) scaled = 8388607.0;
        if (scaled < -8388608.0) scaled = -8388608.0;
        res.oppoSamples250[j] = static_cast<float>(static_cast<int32_t>(scaled));
    }
    return res;
}

static void translateSamsungEcgPacketToOppo(const uint8_t pkt[128],
                                            int64_t tsNs,
                                            SamsungEcgStreamState* state,
                                            std::vector<V2_1::Event>* out,
                                            ParsedSamsungEcgPacket* outParsed = nullptr,
                                            bool waitForEmbeddedPpg = false) {
    if (!pkt || !state || !out) return;
    const ParsedSamsungEcgPacket parsed = decodeSamsungEcgPacketV1(pkt);
    if (outParsed) *outParsed = parsed;
    state->lastEmittedSamples = 0u;

    if (!parsed.leadOn) {
        // HeyEcg EcgMeasureManager.k() & HeyResearch PwvSensorReader reset lead-on state on every
        // state=2 lead-off event, so clear both ECG and PPG stream state to emit a fresh size=0
        // handshake when the finger returns.
        state->leadOnEstablished = false;
        state->carryValid = false;
        state->startupGuardPackets = 0u;
        state->resetPpgStream();
        V2_1::Event ev{};
        ev.timestamp = tsNs;
        ev.sensorHandle = kVirtualOppoEcgHandle;
        ev.sensorType = static_cast<V2_1::SensorType>(kOppoEcgSensorType);
        ev.u.data[0] = 2.0f;  // state = 2 (lead-off)
        ev.u.data[1] = 0.0f;  // leadOn = 0
        ev.u.data[2] = 0.0f;  // size = 0
        writeRawU32AsFloat(&ev.u.data[7], state->frameSeq);
        state->frameSeq += 2u;
        out->push_back(ev);
        return;
    }

    // Hold off emitting the initial lead-on handshake & sample #0 if AFE4510S is still
    // discharging its enable saturation rail (+-1,012,074 counts) or waiting for embedded PPG
    // words during 60s Checkup warmup (strictly bounded to <= 500 ms so ECG never hangs).
    if (!state->leadOnEstablished &&
        (parsed.railSaturated || (waitForEmbeddedPpg && !parsed.hasEmbeddedPpg)) &&
        state->startupGuardPackets < kEcgMaxStartupGuardPackets) {
        ++state->startupGuardPackets;
        return;
    }

    // CRITICAL HeyEcg EcgMeasureManager.onSensorChanged (0x17ed8a..0x17f02a) & HeyResearch PwvSensorReader:
    //   Before EcgMeasureManager.r (int[] mReceiveData) is allocated, any event with size > 0 crashes
    //   with UninitializedPropertyAccessException("mReceiveData")! Allocation of new int[2] and
    //   sendEmptyMessage(2600) ("finger detected, start countdown") ONLY happen on an initial
    //   {state=1.0f, leadOn=1.0f, size=0.0f} event whenever leadOnEstablished == false.
    //   PwvSensorReader also flips c=true on this first lead==1 event WITHOUT calling PwvDataBuilder.q(),
    //   so do NOT increment frameSeq here — sample #0 of the first size=2 batch starts at frameSeq.
    if (!state->leadOnEstablished) {
        V2_1::Event hs{};
        hs.timestamp = (tsNs > 4000000LL) ? (tsNs - 4000000LL) : tsNs;
        hs.sensorHandle = kVirtualOppoEcgHandle;
        hs.sensorType = static_cast<V2_1::SensorType>(kOppoEcgSensorType);
        hs.u.data[0] = 1.0f;  // state = 1 (lead-on ready)
        hs.u.data[1] = 1.0f;  // leadOn = 1
        hs.u.data[2] = 0.0f;  // size = 0 (allocates mReceiveData[2] & sets PwvSensorReader.c=true)
        writeRawU32AsFloat(&hs.u.data[7], state->frameSeq);
        out->push_back(hs);
        state->leadOnEstablished = true;
        state->carryValid = false;
        state->resetPpgStream();
    }

    // Assemble 250 Hz stream (5 samples per 20 ms = 4 ms sample interval) into uniform 2-sample
    // batches (size == 2 -> 8 ms interval = exact 250.0 Hz) using 1-sample carry across packets.
    float streamSamples[6];
    int64_t streamTs[6];
    size_t total = 0u;
    if (state->carryValid) {
        streamSamples[total] = state->carrySample;
        streamTs[total] = state->carryTsNs;
        ++total;
        state->carryValid = false;
    }
    for (size_t j = 0; j < parsed.sample250Count; ++j) {
        streamSamples[total] = parsed.oppoSamples250[j];
        streamTs[total] = tsNs + static_cast<int64_t>(j) * 4000000LL;
        ++total;
    }

    state->lastBatchStartFrame = state->frameSeq;
    size_t pos = 0u;
    while (pos + 2u <= total) {
        V2_1::Event ev{};
        ev.timestamp = streamTs[pos];
        ev.sensorHandle = kVirtualOppoEcgHandle;
        ev.sensorType = static_cast<V2_1::SensorType>(kOppoEcgSensorType);
        ev.u.data[0] = 1.0f;  // state = 1 (measuring / lead-on)
        ev.u.data[1] = 1.0f;  // leadOn = 1
        ev.u.data[2] = 2.0f;  // uniform 2-sample batch for OWW251/OWW261 (devicesHwVersion>=5)
        ev.u.data[3] = streamSamples[pos];
        ev.u.data[4] = streamSamples[pos + 1u];
        // Verified against X3 HeyResearch PwvDataBuilder.q() & PwvSensorReader.onSensorChanged:
        // PwvDataBuilder.q() appends frame and frame+1 for a size=2 batch, and PwvSensorReader
        // tracks ECG frame continuity with step=2, so frameSeq MUST advance by +2 per size=2 event!
        writeRawU32AsFloat(&ev.u.data[7], state->frameSeq);
        state->frameSeq += 2u;
        out->push_back(ev);
        pos += 2u;
        state->lastEmittedSamples += 2u;
    }
    if (pos < total) {
        state->carryValid = true;
        state->carrySample = streamSamples[pos];
        state->carryTsNs = streamTs[pos];
    }
}

// Extracts real synchronized AFE4510S PPG channels embedded in bytes [64..87] of the 128-byte
// Samsung ECG v1 packet (6 x int32_t LE hardware ADC words), emitting 250 Hz PPG-G0 (0x110a9),
// PPG-IR0 (0x110ab), and PPG-R0 (0x110ae) in exact 1-to-1 frame lockstep with ECG for HeyResearch
// PwvDataBuilder without opening vendor com.samsung.sensor.hr_raw (which triggers AFE4510S Mode:3
// fault & Nanohub Silent Reset).
//
// Verified byte-for-byte against BOTH SM-L705F ECGHandler.parseECGEventVersion1 AND X3 libpwvLib.so v3.0.3:
//   - Samsung raw128 offsets (= ECGHandler ByteBuffer offset - 2):
//       w[0] pkt[64..67] = ppg_infrared[0], w[1] pkt[68..71] = aux/red[0], w[2] pkt[72..75] = ppg_green[0]
//       w[3] pkt[76..79] = ppg_infrared[1], w[4] pkt[80..83] = aux/red[1], w[5] pkt[84..87] = ppg_green[1]
//       countFlag == 0 -> 1 PPG sample/20ms (w[0..2] only); countFlag == 1 -> 2 PPG samples/20ms (w[0..5]).
//   - libpwvLib.so computes PWV strictly from G0 (gpd1..4 average, no cross-PD variance check) and ignores IR0
//     values, while PwvDataBuilder.n() enforces exact e[i] == j[i] == o[i] frame lockstep.
//   - Uniform 250 Hz linear resampling eliminates 50 Hz second-derivative distortion for libpwvLib.so SQI,
//     with zero cross-channel bleed and bounded stale-packet hold (<= 3 packets / 60 ms).
static void extractEmbeddedPpgFromSamsungEcgPacket(const uint8_t pkt[128],
                                                   int64_t tsNs,
                                                   bool g0On,
                                                   bool ir0On,
                                                   bool r0On,
                                                   SamsungEcgStreamState* state,
                                                   std::vector<V2_1::Event>* out) {
    if (!pkt || !state || !out) return;
    if (!g0On && !ir0On && !r0On) return;
    if (!state->leadOnEstablished || state->lastEmittedSamples == 0u) return;

    int32_t w[6] = {0, 0, 0, 0, 0, 0};
    for (size_t i = 0; i < 6u; ++i) {
        w[i] = readLeInt32(pkt + 64u + i * 4u);
    }
    const bool hasTwoPpg = (pkt[61] == 1u);
    // Exact SM-L705F ECGHandler.parseECGEventVersion1 channel mapping:
    const int32_t rawIr0 = w[0];
    const int32_t rawIr1 = hasTwoPpg ? w[3] : 0;
    const int32_t rawR0  = w[1];
    const int32_t rawR1  = hasTwoPpg ? w[4] : 0;
    const int32_t rawG0  = w[2];
    const int32_t rawG1  = hasTwoPpg ? w[5] : 0;

    auto resolveChannel = [hasTwoPpg](int32_t s0, int32_t s1,
                                      bool* hasValid, uint32_t* staleCnt, float* lastVal,
                                      float* outA, float* outB, bool* outTwo) -> bool {
        const bool present = (s0 != 0) || (hasTwoPpg && s1 != 0);
        if (present) {
            if (hasTwoPpg) {
                const int32_t a = (s0 != 0) ? s0 : s1;
                const int32_t b = (s1 != 0) ? s1 : s0;
                *outA = clampPpgAdc24(a);
                *outB = clampPpgAdc24(b);
                *outTwo = (s0 != 0 && s1 != 0);
            } else {
                *outA = clampPpgAdc24(s0);
                *outB = *outA;
                *outTwo = false;
            }
            *hasValid = true;
            *staleCnt = 0u;
            *lastVal = *outB;
            return true;
        }
        if (*hasValid && *staleCnt < SamsungEcgStreamState::kPpgMaxStalePackets) {
            ++(*staleCnt);
            *outA = *lastVal;
            *outB = *lastVal;
            *outTwo = false;
            return true;
        }
        *hasValid = false;
        *outA = 0.0f;
        *outB = 0.0f;
        *outTwo = false;
        return false;
    };

    float gA = 0.0f, gB = 0.0f;
    float irA = 0.0f, irB = 0.0f;
    float rA = 0.0f, rB = 0.0f;
    bool gTwo = false, irTwo = false, rTwo = false;
    const bool gOk = resolveChannel(rawG0, rawG1, &state->ppgHasValidG, &state->ppgStaleG,
                                    &state->ppgLastG, &gA, &gB, &gTwo);
    const bool irOk = resolveChannel(rawIr0, rawIr1, &state->ppgHasValidIr, &state->ppgStaleIr,
                                     &state->ppgLastIr, &irA, &irB, &irTwo);
    const bool rOk = resolveChannel(rawR0, rawR1, &state->ppgHasValidR, &state->ppgStaleR,
                                    &state->ppgLastR, &rA, &rB, &rTwo);
    state->ppgHasValidWord = gOk || irOk || rOk;
    if (!state->ppgHasValidWord) {
        // Strictly never fabricate PPG vitals or hold flatline/carry past kPpgMaxStalePackets.
        state->ppgHasPrev = false;
        state->ppgHasPrevG = false;
        state->ppgHasPrevIr = false;
        state->ppgHasPrevR = false;
        state->ppgCarryValid = false;
        state->ppgCarryValidG = false;
        state->ppgCarryValidIr = false;
        state->ppgCarryValidR = false;
        state->ppgCarryG = 0.0f;
        state->ppgCarryIr = 0.0f;
        state->ppgCarryR = 0.0f;
        state->ppgCarryTsNs = 0;
        return;
    }

    auto interp5Uniform = [](bool chOk, bool* hasPrev, float* prevTail,
                             float a, float b, bool twoSample, float dst[5]) {
        if (!chOk) {
            for (size_t i = 0; i < 5u; ++i) dst[i] = 0.0f;
            *hasPrev = false;
            *prevTail = 0.0f;
            return;
        }
        const float p0 = (*hasPrev) ? (*prevTail) : a;
        if (twoSample) {
            // Exact uniform 4 ms instants (+4, +8, +12, +16, +20 ms) across [0ms=p0, 10ms=a, 20ms=b].
            dst[0] = clampPpgAdc24(0.6 * p0 + 0.4 * a);
            dst[1] = clampPpgAdc24(0.2 * p0 + 0.8 * a);
            dst[2] = clampPpgAdc24(0.8 * a  + 0.2 * b);
            dst[3] = clampPpgAdc24(0.4 * a  + 0.6 * b);
            dst[4] = b;
            *prevTail = b;
        } else {
            // Exact uniform 4 ms instants (+4, +8, +12, +16, +20 ms) across [0ms=p0, 20ms=a].
            dst[0] = clampPpgAdc24(0.8 * p0 + 0.2 * a);
            dst[1] = clampPpgAdc24(0.6 * p0 + 0.4 * a);
            dst[2] = clampPpgAdc24(0.4 * p0 + 0.6 * a);
            dst[3] = clampPpgAdc24(0.2 * p0 + 0.8 * a);
            dst[4] = a;
            *prevTail = a;
        }
        *hasPrev = true;
    };

    float g5[5], ir5[5], r5[5];
    interp5Uniform(gOk, &state->ppgHasPrevG, &state->ppgPrevG, gA, gB, gTwo, g5);
    interp5Uniform(irOk, &state->ppgHasPrevIr, &state->ppgPrevIr, irA, irB, irTwo, ir5);
    interp5Uniform(rOk, &state->ppgHasPrevR, &state->ppgPrevR, rA, rB, rTwo, r5);
    state->ppgHasPrev = state->ppgHasPrevG || state->ppgHasPrevIr || state->ppgHasPrevR;

    float streamG[6], streamIr[6], streamR[6];
    bool streamGValid[6], streamIrValid[6], streamRValid[6];
    int64_t streamTs[6];
    size_t total = 0u;
    if (state->ppgCarryValid) {
        // Drop dead channel's carry immediately so partial dropout never leaks stale carry.
        streamGValid[total] = gOk && state->ppgCarryValidG;
        streamIrValid[total] = irOk && state->ppgCarryValidIr;
        streamRValid[total] = rOk && state->ppgCarryValidR;
        streamG[total] = streamGValid[total] ? state->ppgCarryG : 0.0f;
        streamIr[total] = streamIrValid[total] ? state->ppgCarryIr : 0.0f;
        streamR[total] = streamRValid[total] ? state->ppgCarryR : 0.0f;
        streamTs[total] = state->ppgCarryTsNs;
        ++total;
        state->ppgCarryValid = false;
        state->ppgCarryValidG = false;
        state->ppgCarryValidIr = false;
        state->ppgCarryValidR = false;
    }
    for (size_t j = 0; j < 5u; ++j) {
        streamGValid[total] = gOk;
        streamIrValid[total] = irOk;
        streamRValid[total] = rOk;
        streamG[total] = g5[j];
        streamIr[total] = ir5[j];
        streamR[total] = r5[j];
        streamTs[total] = tsNs + static_cast<int64_t>(j) * 4000000LL;
        ++total;
    }

    const size_t emitCount = (state->lastEmittedSamples <= total) ? state->lastEmittedSamples : total;
    auto emitSample = [&](int32_t handle, int32_t type, int64_t sampleTs, float val, uint32_t frameIdx) {
        V2_1::Event ev{};
        ev.timestamp = sampleTs;
        ev.sensorHandle = handle;
        ev.sensorType = static_cast<V2_1::SensorType>(type);
        ev.u.data[0] = 0.0f;  // skipped by PwvDataBuilder.s()/t()
        ev.u.data[1] = val;   // pd1
        ev.u.data[2] = val;   // pd2
        ev.u.data[3] = val;   // pd3
        ev.u.data[4] = val;   // pd4
        ev.u.data[5] = 4.0f;  // skipCount=4 so PwvDataBuilder.t() (PPG-IR0) reads frame at values[11]
        writeRawU32AsFloat(&ev.u.data[11], frameIdx);
        out->push_back(ev);
    };

    for (size_t k = 0; k < emitCount; ++k) {
        const uint32_t frameIdx = state->lastBatchStartFrame + static_cast<uint32_t>(k);
        if (g0On && streamGValid[k]) emitSample(kVirtualOppoPpgG0Handle, kOppoPpgRawG0SensorType, streamTs[k], streamG[k], frameIdx);
        if (ir0On && streamIrValid[k]) emitSample(kVirtualOppoPpgIr0Handle, kOppoPpgRawIr0SensorType, streamTs[k], streamIr[k], frameIdx);
        if (r0On && streamRValid[k]) emitSample(kVirtualOppoPpgR0Handle, kOppoPpgRawR0SensorType, streamTs[k], streamR[k], frameIdx);
    }

    if (emitCount < total) {
        state->ppgCarryValid = true;
        state->ppgCarryValidG = streamGValid[emitCount];
        state->ppgCarryValidIr = streamIrValid[emitCount];
        state->ppgCarryValidR = streamRValid[emitCount];
        state->ppgCarryG = streamGValid[emitCount] ? streamG[emitCount] : 0.0f;
        state->ppgCarryIr = streamIrValid[emitCount] ? streamIr[emitCount] : 0.0f;
        state->ppgCarryR = streamRValid[emitCount] ? streamR[emitCount] : 0.0f;
        state->ppgCarryTsNs = streamTs[emitCount];
    }
}

static void convertHidlEventToAidl(const V2_1::Event& src, AidlSensorEvent* dst) {
    std::memset(dst, 0, sizeof(*dst));
    dst->timestamp = src.timestamp;
    dst->sensorHandle = src.sensorHandle;
    dst->sensorType = static_cast<int32_t>(src.sensorType);

    switch (src.sensorType) {
        case V2_1::SensorType::META_DATA:
            dst->payload.tag = TAG_META;
            dst->payload.u.meta.what = static_cast<int32_t>(src.u.meta.what);
            break;
        case V2_1::SensorType::ACCELEROMETER:
        case V2_1::SensorType::MAGNETIC_FIELD:
        case V2_1::SensorType::ORIENTATION:
        case V2_1::SensorType::GYROSCOPE:
        case V2_1::SensorType::GRAVITY:
        case V2_1::SensorType::LINEAR_ACCELERATION:
            dst->payload.tag = TAG_VEC3;
            dst->payload.u.vec3.x = src.u.vec3.x;
            dst->payload.u.vec3.y = src.u.vec3.y;
            dst->payload.u.vec3.z = src.u.vec3.z;
            dst->payload.u.vec3.status = static_cast<int8_t>(src.u.vec3.status);
            break;
        case V2_1::SensorType::ROTATION_VECTOR:
        case V2_1::SensorType::GAME_ROTATION_VECTOR:
        case V2_1::SensorType::GEOMAGNETIC_ROTATION_VECTOR:
            dst->payload.tag = TAG_VEC4;
            dst->payload.u.vec4.x = src.u.vec4.x;
            dst->payload.u.vec4.y = src.u.vec4.y;
            dst->payload.u.vec4.z = src.u.vec4.z;
            dst->payload.u.vec4.w = src.u.vec4.w;
            break;
        case V2_1::SensorType::MAGNETIC_FIELD_UNCALIBRATED:
        case V2_1::SensorType::GYROSCOPE_UNCALIBRATED:
        case V2_1::SensorType::ACCELEROMETER_UNCALIBRATED:
            dst->payload.tag = TAG_UNCAL;
            dst->payload.u.uncal.x = src.u.uncal.x;
            dst->payload.u.uncal.y = src.u.uncal.y;
            dst->payload.u.uncal.z = src.u.uncal.z;
            dst->payload.u.uncal.xBias = src.u.uncal.x_bias;
            dst->payload.u.uncal.yBias = src.u.uncal.y_bias;
            dst->payload.u.uncal.zBias = src.u.uncal.z_bias;
            break;
        case V2_1::SensorType::LIGHT:
        case V2_1::SensorType::PRESSURE:
        case V2_1::SensorType::PROXIMITY:
        case V2_1::SensorType::RELATIVE_HUMIDITY:
        case V2_1::SensorType::AMBIENT_TEMPERATURE:
        case V2_1::SensorType::SIGNIFICANT_MOTION:
        case V2_1::SensorType::STEP_DETECTOR:
        case V2_1::SensorType::TILT_DETECTOR:
        case V2_1::SensorType::WAKE_GESTURE:
        case V2_1::SensorType::GLANCE_GESTURE:
        case V2_1::SensorType::PICK_UP_GESTURE:
        case V2_1::SensorType::WRIST_TILT_GESTURE:
        case V2_1::SensorType::STATIONARY_DETECT:
        case V2_1::SensorType::MOTION_DETECT:
        case V2_1::SensorType::HEART_BEAT:
        case V2_1::SensorType::LOW_LATENCY_OFFBODY_DETECT:
        case V2_1::SensorType::HINGE_ANGLE:
            dst->payload.tag = TAG_SCALAR;
            dst->payload.u.scalar = src.u.scalar;
            break;
        case V2_1::SensorType::STEP_COUNTER:
            dst->payload.tag = TAG_STEP_COUNT;
            dst->payload.u.stepCount = static_cast<int64_t>(src.u.stepCount);
            break;
        case V2_1::SensorType::HEART_RATE:
            dst->payload.tag = TAG_HEART_RATE;
            dst->payload.u.heartRate.bpm = src.u.heartRate.bpm;
            dst->payload.u.heartRate.status = static_cast<int8_t>(src.u.heartRate.status);
            break;
        default:
            dst->payload.tag = TAG_DATA;
            std::memcpy(dst->payload.u.data.values, src.u.data.data(), 16 * sizeof(float));
            break;
    }
}

static V1_0::Result statusToHidlResult(AStatus* status, binder_status_t txStatus) {
    if (txStatus != STATUS_OK) return V1_0::Result::INVALID_OPERATION;
    if (!status || AStatus_isOk(status)) return V1_0::Result::OK;
    if (AStatus_getExceptionCode(status) == EX_SERVICE_SPECIFIC) {
        int32_t err = AStatus_getServiceSpecificError(status);
        switch (err) {
            case 0: return V1_0::Result::OK;
            case -1: return V1_0::Result::PERMISSION_DENIED;
            case -12: return V1_0::Result::NO_MEMORY;
            case -3: return V1_0::Result::BAD_VALUE;
            default: return V1_0::Result::INVALID_OPERATION;
        }
    }
    return V1_0::Result::INVALID_OPERATION;
}

// ============================================================================
// AIDL proxy & ISensorsCallback class singletons + shared_ptr callback context
// ============================================================================

struct CallbackContext {
    std::mutex lock;
    sp<V2_0::ISensorsCallback> cb20;
    sp<V2_1::ISensorsCallback> cb21;
};

static void* proxyOnCreate(void* args) { return args; }
static void proxyOnDestroy(void* /*userData*/) {}
static binder_status_t proxyOnTransact(AIBinder*, transaction_code_t, const AParcel*, AParcel*) {
    return STATUS_UNKNOWN_TRANSACTION;
}

static AIBinder_Class* sensorsProxyClass() {
    static AIBinder_Class* cls = AIBinder_Class_define(
            kSensorsDesc, proxyOnCreate, proxyOnDestroy, proxyOnTransact);
    return cls;
}

static void* cbOnCreate(void* args) { return args; }
static void cbOnDestroy(void* userData) {
    delete static_cast<std::shared_ptr<CallbackContext>*>(userData);
}

static binder_status_t cbOnTransact(AIBinder* binder,
                                    transaction_code_t code,
                                    const AParcel* in,
                                    AParcel* out) {
    auto* holder = static_cast<std::shared_ptr<CallbackContext>*>(AIBinder_getUserData(binder));
    if (!holder || !(*holder)) return STATUS_BAD_VALUE;
    std::shared_ptr<CallbackContext> ctx = *holder;

    sp<V2_0::ISensorsCallback> cb20;
    sp<V2_1::ISensorsCallback> cb21;
    {
        std::lock_guard<std::mutex> lk(ctx->lock);
        cb20 = ctx->cb20;
        cb21 = ctx->cb21;
    }

    if (code == CB_TX_ON_DYNAMIC_CONNECTED) {
        std::vector<V2_1::SensorInfo> infos;
        if (!readAidlSensorInfoVector(in, &infos)) return STATUS_BAD_VALUE;
        if (cb21 != nullptr) {
            hidl_vec<V2_1::SensorInfo> hvec(infos);
            auto ret = cb21->onDynamicSensorsConnected_2_1(hvec);
            if (!ret.isOk()) ALOGW("onDynamicSensorsConnected_2_1 failed: %s", ret.description().c_str());
        } else if (cb20 != nullptr) {
            hidl_vec<V1_0::SensorInfo> hvec(infos.size());
            for (size_t i = 0; i < infos.size(); ++i) {
                hvec[i].sensorHandle = infos[i].sensorHandle;
                hvec[i].name = infos[i].name;
                hvec[i].vendor = infos[i].vendor;
                hvec[i].version = infos[i].version;
                hvec[i].type = static_cast<V1_0::SensorType>(infos[i].type);
                hvec[i].typeAsString = infos[i].typeAsString;
                hvec[i].maxRange = infos[i].maxRange;
                hvec[i].resolution = infos[i].resolution;
                hvec[i].power = infos[i].power;
                hvec[i].minDelay = infos[i].minDelay;
                hvec[i].fifoReservedEventCount = infos[i].fifoReservedEventCount;
                hvec[i].fifoMaxEventCount = infos[i].fifoMaxEventCount;
                hvec[i].requiredPermission = infos[i].requiredPermission;
                hvec[i].maxDelay = infos[i].maxDelay;
                hvec[i].flags = infos[i].flags;
            }
            auto ret = cb20->onDynamicSensorsConnected(hvec);
            if (!ret.isOk()) ALOGW("onDynamicSensorsConnected failed: %s", ret.description().c_str());
        }
        AStatus* ok = AStatus_newOk();
        AParcel_writeStatusHeader(out, ok);
        AStatus_delete(ok);
        return STATUS_OK;
    } else if (code == CB_TX_ON_DYNAMIC_DISCONNECTED) {
        std::vector<int32_t> handles;
        auto allocFn = [](void* data, int32_t len, int32_t** buf) -> bool {
            auto* v = static_cast<std::vector<int32_t>*>(data);
            if (len <= 0) { v->clear(); *buf = nullptr; return true; }
            v->resize(static_cast<size_t>(len));
            *buf = v->data();
            return true;
        };
        if (AParcel_readInt32Array(in, &handles, allocFn) != STATUS_OK) return STATUS_BAD_VALUE;
        hidl_vec<int32_t> hvec(handles);
        if (cb21 != nullptr) {
            auto ret = cb21->onDynamicSensorsDisconnected(hvec);
            if (!ret.isOk()) ALOGW("onDynamicSensorsDisconnected failed: %s", ret.description().c_str());
        } else if (cb20 != nullptr) {
            auto ret = cb20->onDynamicSensorsDisconnected(hvec);
            if (!ret.isOk()) ALOGW("onDynamicSensorsDisconnected failed: %s", ret.description().c_str());
        }
        AStatus* ok = AStatus_newOk();
        AParcel_writeStatusHeader(out, ok);
        AStatus_delete(ok);
        return STATUS_OK;
    }
    return STATUS_UNKNOWN_TRANSACTION;
}

static AIBinder_Class* sensorsCallbackClass() {
    static AIBinder_Class* cls = AIBinder_Class_define(
            kSensorsCallbackDesc, cbOnCreate, cbOnDestroy, cbOnTransact);
    return cls;
}

// ============================================================================
// HIDL V2_1::ISensors bridge implementation
// ============================================================================

class Sensors21Bridge : public V2_1::ISensors {
public:
    Sensors21Bridge() : mCbCtx(std::make_shared<CallbackContext>()) {
        AIBinder_Class* cls = sensorsCallbackClass();
        if (cls) {
            auto* holder = new std::shared_ptr<CallbackContext>(mCbCtx);
            mAidlCbBinder = AIBinder_new(cls, holder);
            if (mAidlCbBinder) {
                AIBinder_markVintfStability(mAidlCbBinder);
            } else {
                delete holder;
            }
        }
    }

    ~Sensors21Bridge() override {
        stopPumpsLocked();
        if (mCbCtx) {
            std::lock_guard<std::mutex> lk(mCbCtx->lock);
            mCbCtx->cb20 = nullptr;
            mCbCtx->cb21 = nullptr;
        }
        if (mAidlCbBinder) {
            AIBinder_decStrong(mAidlCbBinder);
            mAidlCbBinder = nullptr;
        }
        std::lock_guard<std::mutex> blk(mBackendLock);
        if (mAidlBinder) {
            AIBinder_decStrong(mAidlBinder);
            mAidlBinder = nullptr;
        }
    }

    Return<void> getSensorsList(getSensorsList_cb _hidl_cb) override {
        std::vector<V2_1::SensorInfo> list21;
        fetchSensorsList(&list21);
        hidl_vec<V1_0::SensorInfo> out(list21.size());
        for (size_t i = 0; i < list21.size(); ++i) {
            out[i].sensorHandle = list21[i].sensorHandle;
            out[i].name = list21[i].name;
            out[i].vendor = list21[i].vendor;
            out[i].version = list21[i].version;
            out[i].type = static_cast<V1_0::SensorType>(list21[i].type);
            out[i].typeAsString = list21[i].typeAsString;
            out[i].maxRange = list21[i].maxRange;
            out[i].resolution = list21[i].resolution;
            out[i].power = list21[i].power;
            out[i].minDelay = list21[i].minDelay;
            out[i].fifoReservedEventCount = list21[i].fifoReservedEventCount;
            out[i].fifoMaxEventCount = list21[i].fifoMaxEventCount;
            out[i].requiredPermission = list21[i].requiredPermission;
            out[i].maxDelay = list21[i].maxDelay;
            out[i].flags = list21[i].flags;
        }
        _hidl_cb(out);
        return Void();
    }

    Return<void> getSensorsList_2_1(getSensorsList_2_1_cb _hidl_cb) override {
        std::vector<V2_1::SensorInfo> list21;
        fetchSensorsList(&list21);
        hidl_vec<V2_1::SensorInfo> out(list21);
        _hidl_cb(out);
        return Void();
    }

    Return<V1_0::Result> setOperationMode(V1_0::OperationMode mode) override {
        ScopedAIBinder b = getBackend();
        if (!b) return V1_0::Result::INVALID_OPERATION;
        AParcel* in = nullptr;
        AParcel* out = nullptr;
        if (AIBinder_prepareTransaction(b.get(), &in) != STATUS_OK) return V1_0::Result::INVALID_OPERATION;
        AParcel_writeInt32(in, static_cast<int32_t>(mode));
        binder_status_t st = AIBinder_transact(b.get(), TX_SET_OPERATION_MODE, &in, &out, 0);
        AStatus* status = nullptr;
        if (st == STATUS_OK && out) AParcel_readStatusHeader(out, &status);
        V1_0::Result res = statusToHidlResult(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        return res;
    }

    void syncVirtualAtomicsLocked() {
        mVirtualEcgActive.store(mVirtualLifecycle.ecgHwWanted(), std::memory_order_release);
        const bool ppgAllowed = (mVirtualLifecycle.ppgSuspend == VirtualSuspendReason::None);
        mVirtualPpgG0Active.store(mVirtualLifecycle.ppgG0Sub && ppgAllowed, std::memory_order_release);
        mVirtualPpgIr0Active.store(mVirtualLifecycle.ppgIr0Sub && ppgAllowed, std::memory_order_release);
        mVirtualPpgR0Active.store(mVirtualLifecycle.ppgR0Sub && ppgAllowed, std::memory_order_release);
        mVirtualOrientationActive.store(mVirtualLifecycle.orientHwWanted(), std::memory_order_release);
    }

    BridgeHardwareHandles currentHardwareHandlesLocked() const {
        BridgeHardwareHandles h;
        h.ecg = mVendorEcgHandle;
        h.hrRaw = mVendorHrRawHandle;
        h.hr = mVendorHrHandle;
        h.rotVec = mVendorRotVecHandle;
        h.mag = mVendorMagHandle;
        h.accel = mVendorAccelHandle;
        h.light = mVendorLightHandle;
        return h;
    }

    // Updates requested hardware targets in mHwReconciler without touching `actual`.
    // Returns true if bio virtual sensors want watchdog monitoring on eventPumpLoop.
    bool updateDesiredHardwareLocked() {
        syncVirtualAtomicsLocked();

        const bool wantEcg = mVirtualLifecycle.ecgHwWanted() ||
                             mVendorEcgDirectActive.load(std::memory_order_acquire);
        const bool wantHrRaw = !wantEcg && (mVirtualLifecycle.ppgHwWanted() ||
                                            mVendorHrRawDirectActive.load(std::memory_order_acquire));
        const bool wantHr = !wantEcg && mVendorHrDirectActive.load(std::memory_order_acquire);
        const bool orientWanted = mVirtualLifecycle.orientHwWanted();
        const bool useRotVec = (mVendorRotVecHandle >= 0);
        const bool wantRotVec = useRotVec &&
                                (orientWanted || mVendorRotVecDirectActive.load(std::memory_order_acquire));
        const bool wantMag = (mVendorMagHandle >= 0) &&
                             (orientWanted || mVendorMagDirectActive.load(std::memory_order_acquire));
        const bool wantAccel = (mVendorAccelHandle >= 0) &&
                               ((!useRotVec && orientWanted) ||
                                mVendorAccelDirectActive.load(std::memory_order_acquire));
        const bool wantLight = (mVendorLightHandle >= 0) &&
                               mVendorLightDirectActive.load(std::memory_order_acquire);

        if (!mVirtualLifecycle.ppgHwWanted()) {
            mEcgStreamState.resetPpgStream();
        }
        if (!orientWanted) {
            mOrientationFlushPending = false;
            mHasLastAccel = false;
            mHasLastMag = false;
        }
        if (wantEcg != mLastDesiredEcg) {
            mLastDesiredEcg = wantEcg;
            mEcgHalfValid = false;
            mEcgStreamState.reset();
            if (!wantEcg) {
                mEcgLoggedPackets = 0;
                mEcgLoggedLeadOnPackets = 0;
            }
        }

        BridgeDesiredHardware d;
        d.ecg = wantEcg;
        d.hrRaw = wantHrRaw;
        d.hr = wantHr;
        d.rotVec = wantRotVec;
        d.mag = wantMag;
        d.accel = wantAccel;
        d.light = wantLight;
        (void)mHwReconciler.updateDesired(currentHardwareHandlesLocked(), d);
        return mVirtualLifecycle.ecgHwWanted() || mVirtualLifecycle.ppgHwWanted();
    }

    V1_0::Result reconcileHardwareState(bool wakeWatchdogIfBioWanted, bool allowPendingWake = true) {
        const int64_t nowNs = sensorsSteadyNs();
        ScopedAIBinder b;
        auto hasBackend = [&]() -> bool {
            if (!b) b = getBackend(/*waitForService=*/false);
            return static_cast<bool>(b);
        };
        auto activateHw = [&](int32_t handle, bool enable) -> int32_t {
            if (!b) return HardwareStateReconciler::kErrBackendUnavailable;
            const V1_0::Result r = transactActivate(b.get(), handle, enable);
            if (r != V1_0::Result::OK) {
                ALOGW("HardwareReconciler: activate(handle=%d enable=%d) failed res=%d",
                      handle, enable ? 1 : 0, static_cast<int>(r));
            }
            return static_cast<int32_t>(r);
        };
        auto notifyAfe = [](bool active) -> bool { return notifyDccAfeEcgActive(active); };
        auto notifyLeadOff = []() { notifyDccEcgLeadState(false); };
        auto sleepUs = [](uint32_t usec) { usleep(usec); };

        const int32_t rc = mHwReconciler.reconcile(
            nowNs, hasBackend, activateHw, notifyAfe, notifyLeadOff, sleepUs);
        if (wakeWatchdogIfBioWanted || (allowPendingWake && mHwReconciler.hasPending())) {
            wakeEventPump();
        }
        if (rc == 0) return V1_0::Result::OK;
        if (rc == HardwareStateReconciler::kErrBackendUnavailable ||
            rc == HardwareStateReconciler::kErrAfeBusy ||
            rc == HardwareStateReconciler::kErrAfeComm) {
            return V1_0::Result::INVALID_OPERATION;
        }
        return static_cast<V1_0::Result>(rc);
    }

    void reprimeLightHardware() {
        const int64_t nowNs = sensorsSteadyNs();
        ScopedAIBinder b;
        auto hasBackend = [&]() -> bool {
            if (!b) b = getBackend(/*waitForService=*/false);
            return static_cast<bool>(b);
        };
        auto activateHw = [&](int32_t handle, bool enable) -> int32_t {
            if (!b) return HardwareStateReconciler::kErrBackendUnavailable;
            const V1_0::Result r = transactActivate(b.get(), handle, enable);
            if (r != V1_0::Result::OK) {
                ALOGW("LightReprime: activate(handle=%d enable=%d) failed res=%d",
                      handle, enable ? 1 : 0, static_cast<int>(r));
            }
            return static_cast<int32_t>(r);
        };
        auto sleepUs = [](uint32_t usec) { usleep(usec); };
        const int32_t rc = mHwReconciler.reprimeLight(nowNs, hasBackend, activateHw, sleepUs);
        if (rc != 0) {
            ALOGW("LightReprime: incomplete (rc=%d pending=%d) — will retry with backoff",
                  rc, mHwReconciler.hasPending() ? 1 : 0);
        }
    }

    void wakeEventPump() {
        std::lock_guard<std::mutex> lk(mEventFlagLock);
        if (mAidlEventFlag) {
            mAidlEventFlag->wake(kEventQueueReadAndProcess);
        }
    }

    Return<V1_0::Result> activate(int32_t sensorHandle, bool enabled) override {
        bool handledVirtualOrShared = false;
        bool wakeBioWatchdog = false;
        {
            std::lock_guard<std::mutex> lk(mEcgLock);
            const int64_t nowNs = sensorsSteadyNs();
            const bool dispOff = isSensorsDisplayOffGuardActive();
            if (isVirtualOppoPpgHandle(sensorHandle)) {
                handledVirtualOrShared = true;
                mVirtualLifecycle.setPpgChannelSubscribed(sensorHandle, enabled, nowNs, dispOff);
                ALOGI("Virtual OPPO PPG raw (handle=0x%x) activate(%d) -> vendorHrRaw=%d hwWanted=%d dispOff=%d",
                      sensorHandle, enabled ? 1 : 0, mVendorHrRawHandle,
                      mVirtualLifecycle.ppgHwWanted() ? 1 : 0, dispOff ? 1 : 0);
                if (mVendorHrRawHandle < 0) {
                    syncVirtualAtomicsLocked();
                    return V1_0::Result::OK;
                }
                wakeBioWatchdog = updateDesiredHardwareLocked();
            } else if (mVendorHrRawHandle >= 0 && sensorHandle == mVendorHrRawHandle) {
                handledVirtualOrShared = true;
                mVendorHrRawDirectActive.store(enabled, std::memory_order_release);
                wakeBioWatchdog = updateDesiredHardwareLocked();
            } else if (mVendorHrHandle >= 0 && sensorHandle == mVendorHrHandle) {
                handledVirtualOrShared = true;
                mVendorHrDirectActive.store(enabled, std::memory_order_release);
                wakeBioWatchdog = updateDesiredHardwareLocked();
            } else if (sensorHandle == kVirtualOppoEcgHandle) {
                handledVirtualOrShared = true;
                if (mVendorEcgHandle < 0) return V1_0::Result::BAD_VALUE;
                mVirtualLifecycle.setEcgSubscribed(enabled, nowNs, dispOff);
                ALOGI("Virtual OPPO ECG (0x110b4) activate(%d) -> vendor AFE4510 handle=%d hwWanted=%d dispOff=%d",
                      enabled ? 1 : 0, mVendorEcgHandle,
                      mVirtualLifecycle.ecgHwWanted() ? 1 : 0, dispOff ? 1 : 0);
                wakeBioWatchdog = updateDesiredHardwareLocked();
            } else if (mVendorEcgHandle >= 0 && sensorHandle == mVendorEcgHandle) {
                handledVirtualOrShared = true;
                mVendorEcgDirectActive.store(enabled, std::memory_order_release);
                wakeBioWatchdog = updateDesiredHardwareLocked();
            } else if (sensorHandle == kVirtualOppoOrientationHandle) {
                handledVirtualOrShared = true;
                const bool useRotVec = (mVendorRotVecHandle >= 0);
                const bool useAccelMag = (!useRotVec && mVendorAccelHandle >= 0 && mVendorMagHandle >= 0);
                if (!useRotVec && !useAccelMag) {
                    return V1_0::Result::BAD_VALUE;
                }
                mVirtualLifecycle.setOrientSubscribed(enabled, nowNs, dispOff);
                ALOGI("Virtual OPPO ORIENTATION (type=3) activate(%d) -> hwWanted=%d rotVec=%d mag=%d accel=%d dispOff=%d",
                      enabled ? 1 : 0, mVirtualLifecycle.orientHwWanted() ? 1 : 0,
                      mVendorRotVecHandle, mVendorMagHandle, mVendorAccelHandle, dispOff ? 1 : 0);
                wakeBioWatchdog = updateDesiredHardwareLocked();
            } else if (mVendorRotVecHandle >= 0 && sensorHandle == mVendorRotVecHandle) {
                handledVirtualOrShared = true;
                mVendorRotVecDirectActive.store(enabled, std::memory_order_release);
                wakeBioWatchdog = updateDesiredHardwareLocked();
            } else if (mVendorMagHandle >= 0 && sensorHandle == mVendorMagHandle) {
                handledVirtualOrShared = true;
                mVendorMagDirectActive.store(enabled, std::memory_order_release);
                wakeBioWatchdog = updateDesiredHardwareLocked();
            } else if (mVendorAccelHandle >= 0 && sensorHandle == mVendorAccelHandle) {
                handledVirtualOrShared = true;
                mVendorAccelDirectActive.store(enabled, std::memory_order_release);
                wakeBioWatchdog = updateDesiredHardwareLocked();
            } else if (mVendorLightHandle >= 0 && sensorHandle == mVendorLightHandle) {
                handledVirtualOrShared = true;
                mVendorLightDirectActive.store(enabled, std::memory_order_release);
                wakeBioWatchdog = updateDesiredHardwareLocked();
            }
        }
        if (!handledVirtualOrShared) {
            ScopedAIBinder b = getBackend();
            if (!b) return V1_0::Result::INVALID_OPERATION;
            return transactActivate(b.get(), sensorHandle, enabled);
        }
        // Queue virtual ECG acquisition on the pump. SensorService can hold its own
        // lock during activate(), and DCC may need that lock to release HeartRate.
        // The subscription is accepted now; no ECG hardware starts before GWAK OK.
        if (enabled && sensorHandle == kVirtualOppoEcgHandle && wakeBioWatchdog) {
            wakeEventPump();
            return V1_0::Result::OK;
        }
        const V1_0::Result res = reconcileHardwareState(wakeBioWatchdog, /*allowPendingWake=*/true);
        return res;
    }

    Return<V1_0::Result> initialize(
            const MQDescriptorSync<V1_0::Event>& eventQueueDescriptor,
            const MQDescriptorSync<uint32_t>& wakeLockDescriptor,
            const sp<V2_0::ISensorsCallback>& sensorsCallback) override {
        return initializeCommon(&eventQueueDescriptor, nullptr, wakeLockDescriptor, sensorsCallback, nullptr);
    }

    Return<V1_0::Result> initialize_2_1(
            const MQDescriptorSync<V2_1::Event>& eventQueueDescriptor,
            const MQDescriptorSync<uint32_t>& wakeLockDescriptor,
            const sp<V2_1::ISensorsCallback>& sensorsCallback) override {
        return initializeCommon(nullptr, &eventQueueDescriptor, wakeLockDescriptor, nullptr, sensorsCallback);
    }

    Return<V1_0::Result> batch(int32_t sensorHandle,
                               int64_t samplingPeriodNs,
                               int64_t maxReportLatencyNs) override {
        ScopedAIBinder b = getBackend();
        if (!b) return V1_0::Result::INVALID_OPERATION;

        if (sensorHandle == kVirtualOppoOrientationHandle) {
            int32_t rotH = -1, magH = -1, accH = -1;
            {
                std::lock_guard<std::mutex> lk(mEcgLock);
                rotH = mVendorRotVecHandle;
                magH = mVendorMagHandle;
                accH = mVendorAccelHandle;
            }
            const int64_t periodNs = (samplingPeriodNs < 20000000LL) ? 20000000LL : samplingPeriodNs;
            if (rotH >= 0) {
                V1_0::Result r = transactBatch(b.get(), rotH, periodNs, maxReportLatencyNs);
                if (magH >= 0) {
                    V1_0::Result rMag = transactBatch(b.get(), magH, periodNs, maxReportLatencyNs);
                    if (rMag != V1_0::Result::OK) {
                        ALOGW("Virtual ORIENTATION batch(mag=%d) returned %d", magH, static_cast<int>(rMag));
                    }
                }
                return r;
            }
            if (accH >= 0 && magH >= 0) {
                V1_0::Result r1 = transactBatch(b.get(), accH, periodNs, maxReportLatencyNs);
                V1_0::Result r2 = transactBatch(b.get(), magH, periodNs, maxReportLatencyNs);
                return (r1 == V1_0::Result::OK) ? r2 : r1;
            }
            return V1_0::Result::BAD_VALUE;
        }

        int32_t targetHandle = sensorHandle;
        if (isVirtualOppoPpgHandle(sensorHandle)) {
            std::lock_guard<std::mutex> lk(mEcgLock);
            if (mVendorHrRawHandle < 0 || mHwReconciler.isEcgActualOn()) return V1_0::Result::OK;
            targetHandle = mVendorHrRawHandle;
        } else if (sensorHandle == kVirtualOppoEcgHandle) {
            std::lock_guard<std::mutex> lk(mEcgLock);
            if (mVendorEcgHandle < 0) return V1_0::Result::BAD_VALUE;
            targetHandle = mVendorEcgHandle;
        }
        return transactBatch(b.get(), targetHandle, samplingPeriodNs, maxReportLatencyNs);
    }

    Return<V1_0::Result> flush(int32_t sensorHandle) override {
        int32_t targetHandle = sensorHandle;
        if (sensorHandle == kVirtualOppoOrientationHandle) {
            std::lock_guard<std::mutex> lk(mEcgLock);
            if (mVendorRotVecHandle >= 0) {
                targetHandle = mVendorRotVecHandle;
                mOrientationFlushPending = true;
            } else if (mVendorMagHandle >= 0) {
                targetHandle = mVendorMagHandle;
                mOrientationFlushPending = true;
            } else {
                return V1_0::Result::BAD_VALUE;
            }
        } else if (isVirtualOppoPpgHandle(sensorHandle)) {
            std::lock_guard<std::mutex> lk(mEcgLock);
            if (mVendorHrRawHandle < 0) return V1_0::Result::OK;
            targetHandle = mHwReconciler.isEcgActualOn() ? mVendorEcgHandle : mVendorHrRawHandle;
            if (targetHandle < 0) return V1_0::Result::OK;
        } else if (sensorHandle == kVirtualOppoEcgHandle) {
            std::lock_guard<std::mutex> lk(mEcgLock);
            if (mVendorEcgHandle < 0) return V1_0::Result::BAD_VALUE;
            targetHandle = mVendorEcgHandle;
        }
        ScopedAIBinder b = getBackend();
        if (!b) return V1_0::Result::INVALID_OPERATION;
        return transactFlush(b.get(), targetHandle);
    }

    Return<V1_0::Result> injectSensorData(const V1_0::Event& event) override {
        V2_1::Event ev21{};
        std::memcpy(&ev21, &event, sizeof(V1_0::Event));
        return injectSensorData_2_1(ev21);
    }

    Return<V1_0::Result> injectSensorData_2_1(const V2_1::Event& event) override {
        ScopedAIBinder b = getBackend();
        if (!b) return V1_0::Result::INVALID_OPERATION;
        AidlSensorEvent aev{};
        convertHidlEventToAidl(event, &aev);
        AParcel* in = nullptr;
        AParcel* out = nullptr;
        if (AIBinder_prepareTransaction(b.get(), &in) != STATUS_OK) return V1_0::Result::INVALID_OPERATION;
        if (!writeAidlEvent(in, aev)) {
            AParcel_delete(in);
            return V1_0::Result::BAD_VALUE;
        }
        binder_status_t st = AIBinder_transact(b.get(), TX_INJECT_SENSOR_DATA, &in, &out, 0);
        AStatus* status = nullptr;
        if (st == STATUS_OK && out) AParcel_readStatusHeader(out, &status);
        V1_0::Result res = statusToHidlResult(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        return res;
    }

    Return<void> registerDirectChannel(const V1_0::SharedMemInfo& /*mem*/,
                                       registerDirectChannel_cb _hidl_cb) override {
        _hidl_cb(V1_0::Result::INVALID_OPERATION, -1);
        return Void();
    }

    Return<V1_0::Result> unregisterDirectChannel(int32_t /*channelHandle*/) override {
        return V1_0::Result::INVALID_OPERATION;
    }

    Return<void> configDirectReport(int32_t /*sensorHandle*/,
                                    int32_t /*channelHandle*/,
                                    V1_0::RateLevel /*rate*/,
                                    configDirectReport_cb _hidl_cb) override {
        _hidl_cb(V1_0::Result::INVALID_OPERATION, 0);
        return Void();
    }

private:
    static V1_0::Result transactActivate(AIBinder* binder, int32_t handle, bool enabled) {
        if (!binder) return V1_0::Result::INVALID_OPERATION;
        AParcel* in = nullptr;
        AParcel* out = nullptr;
        if (AIBinder_prepareTransaction(binder, &in) != STATUS_OK) return V1_0::Result::INVALID_OPERATION;
        AParcel_writeInt32(in, handle);
        AParcel_writeBool(in, enabled);
        binder_status_t st = AIBinder_transact(binder, TX_ACTIVATE, &in, &out, 0);
        AStatus* status = nullptr;
        if (st == STATUS_OK && out) AParcel_readStatusHeader(out, &status);
        V1_0::Result res = statusToHidlResult(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        return res;
    }

    static V1_0::Result transactBatch(AIBinder* binder,
                                      int32_t handle,
                                      int64_t samplingPeriodNs,
                                      int64_t maxReportLatencyNs) {
        if (!binder) return V1_0::Result::INVALID_OPERATION;
        AParcel* in = nullptr;
        AParcel* out = nullptr;
        if (AIBinder_prepareTransaction(binder, &in) != STATUS_OK) return V1_0::Result::INVALID_OPERATION;
        AParcel_writeInt32(in, handle);
        AParcel_writeInt64(in, samplingPeriodNs);
        AParcel_writeInt64(in, maxReportLatencyNs);
        binder_status_t st = AIBinder_transact(binder, TX_BATCH, &in, &out, 0);
        AStatus* status = nullptr;
        if (st == STATUS_OK && out) AParcel_readStatusHeader(out, &status);
        V1_0::Result res = statusToHidlResult(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        return res;
    }

    static V1_0::Result transactFlush(AIBinder* binder, int32_t handle) {
        if (!binder) return V1_0::Result::INVALID_OPERATION;
        AParcel* in = nullptr;
        AParcel* out = nullptr;
        if (AIBinder_prepareTransaction(binder, &in) != STATUS_OK) return V1_0::Result::INVALID_OPERATION;
        AParcel_writeInt32(in, handle);
        binder_status_t st = AIBinder_transact(binder, TX_FLUSH, &in, &out, 0);
        AStatus* status = nullptr;
        if (st == STATUS_OK && out) AParcel_readStatusHeader(out, &status);
        V1_0::Result res = statusToHidlResult(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        return res;
    }

    ScopedAIBinder getBackend() { return getBackend(true); }

    ScopedAIBinder getBackend(bool waitForService) {
        std::lock_guard<std::mutex> lk(mBackendLock);
        if (mAidlBinder && AIBinder_isAlive(mAidlBinder)) {
            AIBinder_incStrong(mAidlBinder);
            return ScopedAIBinder(mAidlBinder);
        }
        if (mAidlBinder) {
            AIBinder_decStrong(mAidlBinder);
            mAidlBinder = nullptr;
        }
        AIBinder* b = waitForService ? AServiceManager_getService(kSensorsService) : nullptr;
        if (!b) {
            b = AServiceManager_checkService(kSensorsService);
        }
        if (b) {
            if (!AIBinder_associateClass(b, sensorsProxyClass())) {
                ALOGW("AIBinder_associateClass(%s) returned false", kSensorsDesc);
            }
            mAidlBinder = b;
            AIBinder_incStrong(mAidlBinder);
            ALOGI("Connected to SM-L705F AIDL %s", kSensorsService);
            return ScopedAIBinder(mAidlBinder);
        }
        ALOGW("SM-L705F AIDL %s unavailable", kSensorsService);
        return ScopedAIBinder();
    }

    void fetchSensorsList(std::vector<V2_1::SensorInfo>* out) {
        out->clear();
        ScopedAIBinder b = getBackend();
        if (!b) return;
        AParcel* in = nullptr;
        AParcel* outParcel = nullptr;
        if (AIBinder_prepareTransaction(b.get(), &in) != STATUS_OK) return;
        binder_status_t st = AIBinder_transact(b.get(), TX_GET_SENSORS_LIST, &in, &outParcel, 0);
        if (st == STATUS_OK && outParcel) {
            AStatus* status = nullptr;
            if (AParcel_readStatusHeader(outParcel, &status) == STATUS_OK && status && AStatus_isOk(status)) {
                std::vector<V2_1::SensorInfo> rawList;
                readAidlSensorInfoVector(outParcel, &rawList);
                int32_t foundEcgHandle = -1;
                int32_t foundHrRawHandle = -1;
                int32_t foundHrHandle = -1;
                bool foundHrWakeup = true;
                int32_t foundLightHandle = -1;
                bool foundLightWakeup = true;
                int32_t foundRotVecHandle = -1;
                bool foundRotVecWakeup = true;
                int32_t foundMagHandle = -1;
                bool foundMagWakeup = true;
                int32_t foundAccelHandle = -1;
                bool foundAccelWakeup = true;
                bool hasOrientation = false;
                bool hasOppoEcg = false;
                bool hasOppoPpgG0 = false;
                bool hasOppoPpgIr0 = false;
                bool hasOppoPpgR0 = false;
                out->reserve(rawList.size() + 5u);
                for (const auto& info : rawList) {
                    const int32_t t = static_cast<int32_t>(info.type);
                    const bool isWakeup = ((info.flags & 1u) != 0u);
                    if (t == kSamsungEcgSensorType || info.typeAsString == "com.samsung.sensor.ecg") {
                        foundEcgHandle = info.sensorHandle;
                    } else if (info.typeAsString == "com.samsung.sensor.hr_raw" ||
                               (info.typeAsString == "com.samsung.sensor.ppg" && foundHrRawHandle < 0)) {
                        foundHrRawHandle = info.sensorHandle;
                    } else if (t == static_cast<int32_t>(V2_1::SensorType::HEART_RATE)) {
                        if (foundHrHandle < 0 || (foundHrWakeup && !isWakeup)) {
                            foundHrHandle = info.sensorHandle;
                            foundHrWakeup = isWakeup;
                        }
                    } else if (t == static_cast<int32_t>(V2_1::SensorType::LIGHT)) {
                        if (foundLightHandle < 0 || (foundLightWakeup && !isWakeup)) {
                            foundLightHandle = info.sensorHandle;
                            foundLightWakeup = isWakeup;
                        }
                    } else if (t == static_cast<int32_t>(V2_1::SensorType::ORIENTATION)) {
                        hasOrientation = true;
                    } else if (t == static_cast<int32_t>(V2_1::SensorType::ROTATION_VECTOR)) {
                        if (foundRotVecHandle < 0 || (foundRotVecWakeup && !isWakeup)) {
                            foundRotVecHandle = info.sensorHandle;
                            foundRotVecWakeup = isWakeup;
                        }
                    } else if (t == static_cast<int32_t>(V2_1::SensorType::MAGNETIC_FIELD)) {
                        if (foundMagHandle < 0 || (foundMagWakeup && !isWakeup)) {
                            foundMagHandle = info.sensorHandle;
                            foundMagWakeup = isWakeup;
                        }
                    } else if (t == static_cast<int32_t>(V2_1::SensorType::ACCELEROMETER)) {
                        if (foundAccelHandle < 0 || (foundAccelWakeup && !isWakeup)) {
                            foundAccelHandle = info.sensorHandle;
                            foundAccelWakeup = isWakeup;
                        }
                    } else if (t == kOppoEcgSensorType) {
                        hasOppoEcg = true;
                    } else if (t == kOppoPpgRawG0SensorType) {
                        hasOppoPpgG0 = true;
                    } else if (t == kOppoPpgRawIr0SensorType) {
                        hasOppoPpgIr0 = true;
                    } else if (t == kOppoPpgRawR0SensorType) {
                        hasOppoPpgR0 = true;
                    }
                    if (!isInternalSamsungBioRawSensor(t, info.typeAsString)) {
                        out->push_back(info);
                    }
                }
                {
                    std::lock_guard<std::mutex> lk(mEcgLock);
                    if (foundEcgHandle >= 0) mVendorEcgHandle = foundEcgHandle;
                    if (foundHrRawHandle >= 0) mVendorHrRawHandle = foundHrRawHandle;
                    if (foundHrHandle >= 0) mVendorHrHandle = foundHrHandle;
                    if (foundLightHandle >= 0) mVendorLightHandle = foundLightHandle;
                    if (foundRotVecHandle >= 0) mVendorRotVecHandle = foundRotVecHandle;
                    if (foundMagHandle >= 0) mVendorMagHandle = foundMagHandle;
                    if (foundAccelHandle >= 0) mVendorAccelHandle = foundAccelHandle;
                    mHwReconciler.setHandles(currentHardwareHandlesLocked());
                }
                if (foundEcgHandle >= 0 && !hasOppoEcg) {
                    out->push_back(makeVirtualOppoEcgSensorInfo());
                    ALOGI("getSensorsList: exposed virtual OPPO ECG (0x110b4 handle=0x%x) backed by SM-L705F AFE4510S (handle=%d)",
                          kVirtualOppoEcgHandle, foundEcgHandle);
                }
                if (!hasOrientation &&
                    (foundRotVecHandle >= 0 || (foundAccelHandle >= 0 && foundMagHandle >= 0))) {
                    out->push_back(makeVirtualOppoOrientationSensorInfo());
                    ALOGI("getSensorsList: exposed virtual ORIENTATION (type=3 handle=0x%x) backed by rotVec=%d mag=%d accel=%d",
                          kVirtualOppoOrientationHandle, foundRotVecHandle, foundMagHandle, foundAccelHandle);
                }
                // Expose virtual OPPO PPG raw sensors required by HeyResearch PwvSensorReader (60s checkup).
                // Never fabricates fake medical readings; forwards real com.samsung.sensor.hr_raw when present.
                if (!hasOppoPpgG0) {
                    out->push_back(makeVirtualOppoPpgSensorInfo(
                        kVirtualOppoPpgG0Handle, kOppoPpgRawG0SensorType,
                        "OPPO Virtual PPG Raw G0 (Bridge)", "com.oplus.sensor.ppg_raw_g0"));
                }
                if (!hasOppoPpgIr0) {
                    out->push_back(makeVirtualOppoPpgSensorInfo(
                        kVirtualOppoPpgIr0Handle, kOppoPpgRawIr0SensorType,
                        "OPPO Virtual PPG Raw IR0 (Bridge)", "com.oplus.sensor.ppg_raw_ir0"));
                }
                if (!hasOppoPpgR0) {
                    out->push_back(makeVirtualOppoPpgSensorInfo(
                        kVirtualOppoPpgR0Handle, kOppoPpgRawR0SensorType,
                        "OPPO Virtual PPG Raw R0 (Bridge)", "com.oplus.sensor.ppg_raw_r0"));
                }
                ALOGI("getSensorsList: bridged %zu sensors from SM-L705F multihal (vendorHrRaw=%d vendorHr=%d light=%d rotVec=%d mag=%d)",
                      out->size(), foundHrRawHandle, foundHrHandle, foundLightHandle, foundRotVecHandle, foundMagHandle);
            } else {
                ALOGW("getSensorsList AIDL error: %s", status ? AStatus_getDescription(status) : "null");
            }
            if (status) AStatus_delete(status);
        }
        if (outParcel) AParcel_delete(outParcel);
    }

    void stopPumpsLocked() {
        mStopPumps.store(true);
        if (mDisplayStopFd >= 0) {
            const uint64_t one = 1u;
            (void)write(mDisplayStopFd, &one, sizeof(one));
        }
        if (mDisplayWatchThread.joinable()) mDisplayWatchThread.join();
        if (mDisplayStopFd >= 0) {
            close(mDisplayStopFd);
            mDisplayStopFd = -1;
        }
        wakeEventPump();
        if (mHidlWakeLockFlag) mHidlWakeLockFlag->wake(kWakeLockDataWritten);
        if (mEventPumpThread.joinable()) mEventPumpThread.join();
        if (mWakeLockPumpThread.joinable()) mWakeLockPumpThread.join();

        {
            std::lock_guard<std::mutex> lk(mEventFlagLock);
            if (mAidlEventFlag) { EventFlag::deleteEventFlag(&mAidlEventFlag); mAidlEventFlag = nullptr; }
        }
        if (mAidlWakeLockFlag) { EventFlag::deleteEventFlag(&mAidlWakeLockFlag); mAidlWakeLockFlag = nullptr; }
        if (mHidlEventFlag) { EventFlag::deleteEventFlag(&mHidlEventFlag); mHidlEventFlag = nullptr; }
        if (mHidlWakeLockFlag) { EventFlag::deleteEventFlag(&mHidlWakeLockFlag); mHidlWakeLockFlag = nullptr; }

        mAidlEventQueue.reset();
        mAidlWakeLockQueue.reset();
        mHidlEventQueue20.reset();
        mHidlEventQueue21.reset();
        mHidlWakeLockQueue.reset();
    }

public:
    template <typename T>
    static std::unique_ptr<MessageQueue<T, kSynchronizedReadWrite>> createMemfdQueue(
            size_t numElements, const char* name) {
        constexpr size_t kPosSize = 8;     // sizeof(RingBufferPosition)
        constexpr size_t kEvFlagSize = 4;  // sizeof(std::atomic<uint32_t>)
        size_t dataBytes = ((numElements * sizeof(T)) + 7u) & ~7u;
        size_t totalBytes = (2 * kPosSize + dataBytes + kEvFlagSize + 4095u) & ~4095u;
        int fd = static_cast<int>(syscall(__NR_memfd_create, name, 0x0001u /* MFD_CLOEXEC */));
        if (fd < 0) {
            ALOGE("memfd_create(%s) failed: %d", name, errno);
            return nullptr;
        }
        if (ftruncate(fd, static_cast<off_t>(totalBytes)) != 0) {
            ALOGE("ftruncate(%s, %zu) failed: %d", name, totalBytes, errno);
            close(fd);
            return nullptr;
        }
        native_handle_t* nh = native_handle_create(1, 0);
        if (!nh) {
            close(fd);
            return nullptr;
        }
        nh->data[0] = fd;
        std::vector<android::hardware::GrantorDescriptor> grantors(4);
        grantors[0] = {0, 0, 0, kPosSize};
        grantors[1] = {0, 0, kPosSize, kPosSize};
        grantors[2] = {0, 0, 2 * kPosSize, numElements * sizeof(T)};
        grantors[3] = {0, 0, static_cast<uint32_t>(2 * kPosSize + dataBytes), kEvFlagSize};
        MQDescriptorSync<T> desc(grantors, nh, sizeof(T));
        // MQDescriptorSync takes ownership of nh and closes/deletes it on destruction;
        // MessageQueue clones the descriptor internally.
        return std::make_unique<MessageQueue<T, kSynchronizedReadWrite>>(desc, true);
    }

private:

    V1_0::Result initializeCommon(
            const MQDescriptorSync<V1_0::Event>* desc20,
            const MQDescriptorSync<V2_1::Event>* desc21,
            const MQDescriptorSync<uint32_t>& wakeLockDesc,
            const sp<V2_0::ISensorsCallback>& cb20,
            const sp<V2_1::ISensorsCallback>& cb21) {
        std::lock_guard<std::mutex> lk(mInitLock);
        ScopedAIBinder b = getBackend();
        if (!b || !mAidlCbBinder) return V1_0::Result::INVALID_OPERATION;

        stopPumpsLocked();

        {
            std::lock_guard<std::mutex> clk(mCbCtx->lock);
            mCbCtx->cb20 = cb20;
            mCbCtx->cb21 = cb21;
        }

        // Attach to OWW251 sensorservice FMQs
        if (desc21) {
            mHidlEventQueue21 = std::make_unique<MessageQueue<V2_1::Event, kSynchronizedReadWrite>>(*desc21, true);
            if (!mHidlEventQueue21->isValid()) {
                ALOGE("Invalid HIDL 2.1 event queue descriptor");
                return V1_0::Result::BAD_VALUE;
            }
            if (EventFlag::createEventFlag(mHidlEventQueue21->getEventFlagWord(), &mHidlEventFlag) != android::OK) {
                ALOGE("Failed to create HIDL 2.1 event flag");
                return V1_0::Result::NO_MEMORY;
            }
        } else if (desc20) {
            mHidlEventQueue20 = std::make_unique<MessageQueue<V1_0::Event, kSynchronizedReadWrite>>(*desc20, true);
            if (!mHidlEventQueue20->isValid()) {
                ALOGE("Invalid HIDL 2.0 event queue descriptor");
                return V1_0::Result::BAD_VALUE;
            }
            if (EventFlag::createEventFlag(mHidlEventQueue20->getEventFlagWord(), &mHidlEventFlag) != android::OK) {
                ALOGE("Failed to create HIDL 2.0 event flag");
                return V1_0::Result::NO_MEMORY;
            }
        } else {
            return V1_0::Result::BAD_VALUE;
        }

        mHidlWakeLockQueue = std::make_unique<MessageQueue<uint32_t, kSynchronizedReadWrite>>(wakeLockDesc, true);
        if (!mHidlWakeLockQueue->isValid()) {
            ALOGE("Invalid HIDL wakeLock queue descriptor");
            stopPumpsLocked();
            return V1_0::Result::BAD_VALUE;
        }
        if (EventFlag::createEventFlag(mHidlWakeLockQueue->getEventFlagWord(), &mHidlWakeLockFlag) != android::OK) {
            stopPumpsLocked();
            return V1_0::Result::NO_MEMORY;
        }

        // Allocate memfd-backed AIDL-side FMQs (quantum=96 for Event, quantum=4 for WakeLock)
        mAidlEventQueue = createMemfdQueue<AidlSensorEvent>(1024, "oww_sensors_evq");
        mAidlWakeLockQueue = createMemfdQueue<int32_t>(1024, "oww_sensors_wlq");
        if (!mAidlEventQueue || !mAidlWakeLockQueue ||
            !mAidlEventQueue->isValid() || !mAidlWakeLockQueue->isValid()) {
            ALOGE("Failed to allocate AIDL FMQ ring buffers");
            stopPumpsLocked();
            return V1_0::Result::NO_MEMORY;
        }
        {
            std::lock_guard<std::mutex> lk(mEventFlagLock);
            if (EventFlag::createEventFlag(mAidlEventQueue->getEventFlagWord(), &mAidlEventFlag) != android::OK) {
                stopPumpsLocked();
                return V1_0::Result::NO_MEMORY;
            }
        }
        if (EventFlag::createEventFlag(mAidlWakeLockQueue->getEventFlagWord(), &mAidlWakeLockFlag) != android::OK) {
            stopPumpsLocked();
            return V1_0::Result::NO_MEMORY;
        }

        // Call SM-L705F AIDL ISensors::initialize(eventQueueDesc, wakeLockDesc, cb)
        AParcel* in = nullptr;
        AParcel* out = nullptr;
        if (AIBinder_prepareTransaction(b.get(), &in) != STATUS_OK) {
            stopPumpsLocked();
            return V1_0::Result::INVALID_OPERATION;
        }
        if (!writeAidlMQDescriptor(in, *mAidlEventQueue->getDesc()) ||
            !writeAidlMQDescriptor(in, *mAidlWakeLockQueue->getDesc()) ||
            AParcel_writeStrongBinder(in, mAidlCbBinder) != STATUS_OK) {
            AParcel_delete(in);
            stopPumpsLocked();
            return V1_0::Result::BAD_VALUE;
        }

        binder_status_t st = AIBinder_transact(b.get(), TX_INITIALIZE, &in, &out, 0);
        AStatus* status = nullptr;
        if (st == STATUS_OK && out) AParcel_readStatusHeader(out, &status);
        V1_0::Result res = statusToHidlResult(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);

        if (res != V1_0::Result::OK) {
            ALOGE("SM-L705F AIDL ISensors::initialize failed (tx=%d res=%d)", st, static_cast<int>(res));
            stopPumpsLocked();
            return res;
        }

        // Reset cached desired/actual hardware state on SensorService re-initialization so stale
        // subscriptions or actual flags from a prior session never persist across HAL re-init.
        mHwReconciler.resetAllForReinit();
        {
            std::lock_guard<std::mutex> elk(mEcgLock);
            mVirtualLifecycle = VirtualSensorLifecycle{};
            mLastDesiredEcg = false;
            mVendorEcgDirectActive.store(false, std::memory_order_release);
            mVendorHrRawDirectActive.store(false, std::memory_order_release);
            mVendorHrDirectActive.store(false, std::memory_order_release);
            mVendorRotVecDirectActive.store(false, std::memory_order_release);
            mVendorMagDirectActive.store(false, std::memory_order_release);
            mVendorAccelDirectActive.store(false, std::memory_order_release);
            mVendorLightDirectActive.store(false, std::memory_order_release);
            mOrientationFlushPending = false;
            mEcgHalfValid = false;
            mEcgStreamState.reset();
            syncVirtualAtomicsLocked();
        }

        // Launch FMQ event, wake-lock, and event-driven display-off watcher threads
        mStopPumps.store(false);
        const bool initDispOff = isSensorsDisplayOffGuardActive();
        mLastObservedDisplayOff = initDispOff;
        mDisplayOffCached.store(initDispOff, std::memory_order_release);
        mDisplayStateDirty.store(true, std::memory_order_release);
        mDisplayWatchLive.store(false, std::memory_order_release);
        mDisplayStopFd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
        mEventPumpThread = std::thread(&Sensors21Bridge::eventPumpLoop, this);
        wakeEventPump();  // Reconcile the initial AFE OFF even with an empty FMQ.
        mWakeLockPumpThread = std::thread(&Sensors21Bridge::wakeLockPumpLoop, this);
        mDisplayWatchThread = std::thread(&Sensors21Bridge::displayWatchLoop, this);
        ALOGI("Sensors 2.1 -> AIDL V3 FMQ bridge initialized (quantum=%zu, depth=1024)",
              sizeof(AidlSensorEvent));
        return V1_0::Result::OK;
    }

    void handleVendorEcgEvent(const AidlSensorEvent& aev, std::vector<V2_1::Event>* out) {
        if (!out || aev.payload.tag != TAG_DATA) return;
        uint8_t half[64];
        std::memcpy(half, aev.payload.u.data.values, sizeof(half));

        bool ready = false;
        uint8_t fullPkt[128];
        int64_t pktTs = aev.timestamp;
        uint32_t logIdx = 0;
        uint32_t leadOnLogIdx = 0;
        bool shouldNotifyLead = false;
        bool notifyLeadVal = false;
        ParsedSamsungEcgPacket parsed{};
        {
            std::lock_guard<std::mutex> lk(mEcgLock);
            if (!mEcgHalfValid || mEcgHalfTs != aev.timestamp) {
                std::memcpy(mEcgHalfBytes, half, sizeof(half));
                mEcgHalfTs = aev.timestamp;
                mEcgHalfValid = true;
                return;
            }
            std::memcpy(fullPkt, mEcgHalfBytes, 64);
            std::memcpy(fullPkt + 64, half, 64);
            mEcgHalfValid = false;
            ready = true;
            logIdx = mEcgLoggedPackets;
            if (mEcgLoggedPackets < 6u) {
                ++mEcgLoggedPackets;
            }
            const bool g0On = mVirtualPpgG0Active.load(std::memory_order_acquire);
            const bool ir0On = mVirtualPpgIr0Active.load(std::memory_order_acquire);
            const bool r0On = mVirtualPpgR0Active.load(std::memory_order_acquire);
            const bool needEmbeddedPpg = (!mHwReconciler.isHrRawActualOn()) && (g0On || ir0On || r0On);
            translateSamsungEcgPacketToOppo(fullPkt, pktTs, &mEcgStreamState, out, &parsed, needEmbeddedPpg);
            if (needEmbeddedPpg) {
                extractEmbeddedPpgFromSamsungEcgPacket(fullPkt, pktTs, g0On, ir0On, r0On,
                                                       &mEcgStreamState, out);
            }
            if (parsed.leadOn) {
                leadOnLogIdx = mEcgLoggedLeadOnPackets;
                if (mEcgLoggedLeadOnPackets < 6u) {
                    ++mEcgLoggedLeadOnPackets;
                }
            }
            const int curLeadInt = parsed.leadOn ? 1 : 0;
            if (curLeadInt != mEcgStreamState.lastNotifiedLeadOn) {
                mEcgStreamState.lastNotifiedLeadOn = curLeadInt;
                shouldNotifyLead = true;
                notifyLeadVal = parsed.leadOn;
            }
        }
        if (!ready) return;

        if (shouldNotifyLead) {
            ALOGI("AFE4510S ECG electrode transition -> leadOn=%d (pkt[58]=0x%02x cntFlag=%u adcOff=%d railSat=%d)",
                  notifyLeadVal ? 1 : 0, parsed.rawLeadOffByte, parsed.countFlag,
                  parsed.adcOffset, parsed.railSaturated ? 1 : 0);
            notifyDccEcgLeadState(notifyLeadVal);
        }
        if (logIdx < 6u || (parsed.leadOn && leadOnLogIdx < 6u)) {
            ALOGI("AFE4510S ECG v1 pkt#%u(on#%u) ts=%lld leadOn=%d(b58=0x%02x) railSat=%d cntFlag=%u acc=%u adcOff=%d s250=[%.0f,%.0f,%.0f,%.0f,%.0f] ppg64=[%d,%d,%d,%d,%d,%d]",
                  logIdx, leadOnLogIdx, static_cast<long long>(pktTs), parsed.leadOn ? 1 : 0,
                  parsed.rawLeadOffByte, parsed.railSaturated ? 1 : 0, parsed.countFlag,
                  parsed.accuracy, parsed.adcOffset,
                  parsed.oppoSamples250[0], parsed.oppoSamples250[1], parsed.oppoSamples250[2],
                  parsed.oppoSamples250[3], parsed.oppoSamples250[4],
                  parsed.embeddedPpgWords[0], parsed.embeddedPpgWords[1], parsed.embeddedPpgWords[2],
                  parsed.embeddedPpgWords[3], parsed.embeddedPpgWords[4], parsed.embeddedPpgWords[5]);
        }
    }

    void handleVendorRotVecForOrientation(const AidlSensorEvent& aev, std::vector<V2_1::Event>* out) {
        if (!out) return;
        float qx = 0.0f, qy = 0.0f, qz = 0.0f, qw = 0.0f, headingAcc = 0.0f;
        bool hasQw = false;
        if (aev.payload.tag == TAG_VEC4) {
            qx = aev.payload.u.vec4.x;
            qy = aev.payload.u.vec4.y;
            qz = aev.payload.u.vec4.z;
            qw = aev.payload.u.vec4.w;
            hasQw = (std::fabs(qw) > 1e-6f) || ((qx * qx + qy * qy + qz * qz) < 0.999f);
        } else if (aev.payload.tag == TAG_DATA) {
            qx = aev.payload.u.data.values[0];
            qy = aev.payload.u.data.values[1];
            qz = aev.payload.u.data.values[2];
            qw = aev.payload.u.data.values[3];
            headingAcc = aev.payload.u.data.values[4];
            hasQw = (std::fabs(qw) > 1e-6f);
        } else {
            return;
        }
        float az = 0.0f, pitch = 0.0f, roll = 0.0f;
        if (!computeAndroidOrientationDegFromQuaternion(qx, qy, qz, qw, hasQw, &az, &pitch, &roll)) {
            return;
        }
        V1_0::SensorStatus status = V1_0::SensorStatus::UNRELIABLE;
        uint32_t logIdx = 0;
        {
            std::lock_guard<std::mutex> lk(mEcgLock);
            if (mHasMagStatus) {
                status = mLatestMagStatus;
            } else if (headingAcc > 0.0f) {
                status = headingAccuracyRadToSensorStatus(headingAcc);
            }
            logIdx = mOrientationLoggedEvents;
            if (mOrientationLoggedEvents < 3u) ++mOrientationLoggedEvents;
        }
        V2_1::Event ev{};
        ev.timestamp = aev.timestamp;
        ev.sensorHandle = kVirtualOppoOrientationHandle;
        ev.sensorType = V2_1::SensorType::ORIENTATION;
        ev.u.vec3.x = az;
        ev.u.vec3.y = pitch;
        ev.u.vec3.z = roll;
        ev.u.vec3.status = status;
        out->push_back(ev);
        if (logIdx < 3u) {
            ALOGI("Virtual ORIENTATION (rotVec) #%u: az=%.1f pitch=%.1f roll=%.1f status=%d",
                  logIdx, az, pitch, roll, static_cast<int>(status));
        }
    }

    void handleVendorMagForOrientation(const AidlSensorEvent& aev,
                                       bool synthesizeFromAccelMag,
                                       std::vector<V2_1::Event>* out) {
        if (aev.payload.tag != TAG_VEC3) return;
        float ax = 0.0f, ay = 0.0f, azVal = 0.0f;
        bool haveAccel = false;
        V1_0::SensorStatus magStatus = static_cast<V1_0::SensorStatus>(aev.payload.u.vec3.status);
        {
            std::lock_guard<std::mutex> lk(mEcgLock);
            mLatestMagStatus = magStatus;
            mHasMagStatus = true;
            mLastMag[0] = aev.payload.u.vec3.x;
            mLastMag[1] = aev.payload.u.vec3.y;
            mLastMag[2] = aev.payload.u.vec3.z;
            mHasLastMag = true;
            if (synthesizeFromAccelMag && mHasLastAccel) {
                ax = mLastAccel[0];
                ay = mLastAccel[1];
                azVal = mLastAccel[2];
                haveAccel = true;
            }
        }
        if (synthesizeFromAccelMag && haveAccel && out) {
            float az = 0.0f, pitch = 0.0f, roll = 0.0f;
            if (computeAndroidOrientationDegFromAccelMag(
                    ax, ay, azVal,
                    aev.payload.u.vec3.x, aev.payload.u.vec3.y, aev.payload.u.vec3.z,
                    &az, &pitch, &roll)) {
                V2_1::Event ev{};
                ev.timestamp = aev.timestamp;
                ev.sensorHandle = kVirtualOppoOrientationHandle;
                ev.sensorType = V2_1::SensorType::ORIENTATION;
                ev.u.vec3.x = az;
                ev.u.vec3.y = pitch;
                ev.u.vec3.z = roll;
                ev.u.vec3.status = magStatus;
                out->push_back(ev);
            }
        }
    }

    void handleVendorAccelForOrientation(const AidlSensorEvent& aev, std::vector<V2_1::Event>* out) {
        if (aev.payload.tag != TAG_VEC3) return;
        float mx = 0.0f, my = 0.0f, mz = 0.0f;
        bool haveMag = false;
        V1_0::SensorStatus magStatus = V1_0::SensorStatus::UNRELIABLE;
        {
            std::lock_guard<std::mutex> lk(mEcgLock);
            mLastAccel[0] = aev.payload.u.vec3.x;
            mLastAccel[1] = aev.payload.u.vec3.y;
            mLastAccel[2] = aev.payload.u.vec3.z;
            mHasLastAccel = true;
            if (mHasLastMag) {
                mx = mLastMag[0];
                my = mLastMag[1];
                mz = mLastMag[2];
                magStatus = mLatestMagStatus;
                haveMag = true;
            }
        }
        if (haveMag && out) {
            float az = 0.0f, pitch = 0.0f, roll = 0.0f;
            if (computeAndroidOrientationDegFromAccelMag(
                    aev.payload.u.vec3.x, aev.payload.u.vec3.y, aev.payload.u.vec3.z,
                    mx, my, mz, &az, &pitch, &roll)) {
                V2_1::Event ev{};
                ev.timestamp = aev.timestamp;
                ev.sensorHandle = kVirtualOppoOrientationHandle;
                ev.sensorType = V2_1::SensorType::ORIENTATION;
                ev.u.vec3.x = az;
                ev.u.vec3.y = pitch;
                ev.u.vec3.z = roll;
                ev.u.vec3.status = magStatus;
                out->push_back(ev);
            }
        }
    }

    void handleVendorHrRawEvent(const AidlSensorEvent& aev, std::vector<V2_1::Event>* out) {
        if (!out) return;
        const bool g0On = mVirtualPpgG0Active.load(std::memory_order_acquire);
        const bool ir0On = mVirtualPpgIr0Active.load(std::memory_order_acquire);
        const bool r0On = mVirtualPpgR0Active.load(std::memory_order_acquire);
        if (!g0On && !ir0On && !r0On) return;

        float srcVals[16] = {0.0f};
        if (aev.payload.tag == TAG_DATA) {
            std::memcpy(srcVals, aev.payload.u.data.values, sizeof(srcVals));
        } else if (aev.payload.tag == TAG_VEC3) {
            srcVals[0] = aev.payload.u.vec3.x;
            srcVals[1] = aev.payload.u.vec3.y;
            srcVals[2] = aev.payload.u.vec3.z;
        } else {
            return;
        }
        uint32_t seq = 0;
        {
            std::lock_guard<std::mutex> lk(mEcgLock);
            seq = mPpgFrameSeq++;
        }
        auto emitPpg = [&](int32_t handle, int32_t type, float baseVal) {
            V2_1::Event ev{};
            ev.timestamp = aev.timestamp;
            ev.sensorHandle = handle;
            ev.sensorType = static_cast<V2_1::SensorType>(type);
            ev.u.data[0] = 0.0f;
            ev.u.data[1] = baseVal;
            ev.u.data[2] = baseVal;
            ev.u.data[3] = baseVal;
            ev.u.data[4] = baseVal;
            ev.u.data[5] = 4.0f;  // skipCount=4 so PwvDataBuilder.t() reads frame at values[11]
            writeRawU32AsFloat(&ev.u.data[11], seq);
            out->push_back(ev);
        };
        if (g0On) emitPpg(kVirtualOppoPpgG0Handle, kOppoPpgRawG0SensorType, srcVals[0]);
        if (ir0On) emitPpg(kVirtualOppoPpgIr0Handle, kOppoPpgRawIr0SensorType, srcVals[1]);
        if (r0On) emitPpg(kVirtualOppoPpgR0Handle, kOppoPpgRawR0SensorType, srcVals[2]);
    }

    void emitSingleHidlEventFromPumpThread(const V2_1::Event& ev21) {
        if (mStopPumps.load()) return;
        if (mHidlEventQueue21 && mHidlEventFlag) {
            if (mHidlEventQueue21->availableToWrite() > 0 && mHidlEventQueue21->write(&ev21, 1)) {
                mHidlEventFlag->wake(kEventQueueReadAndProcess);
            }
        } else if (mHidlEventQueue20 && mHidlEventFlag) {
            V1_0::Event ev20{};
            std::memcpy(&ev20, &ev21, sizeof(V1_0::Event));
            if (mHidlEventQueue20->availableToWrite() > 0 && mHidlEventQueue20->write(&ev20, 1)) {
                mHidlEventFlag->wake(kEventQueueReadAndProcess);
            }
        }
    }

    bool currentDisplayOff() const {
        if (mDisplayWatchLive.load(std::memory_order_acquire)) {
            return mDisplayOffCached.load(std::memory_order_acquire);
        }
        return isSensorsDisplayOffGuardActive();
    }

    int64_t computeNextWatchdogWaitNs() {
        const int64_t nowNs = sensorsSteadyNs();
        const bool dispOff = currentDisplayOff();
        int64_t waitNs = 0;
        {
            std::lock_guard<std::mutex> lk(mEcgLock);
            waitNs = mVirtualLifecycle.nextWatchdogTimeoutNs(nowNs, dispOff);
        }
        // Use exact per-channel exponential backoff / fault-isolation schedule (500ms -> 8s -> 60s)
        // instead of the 50ms watchdog floor to prevent 20 Hz IPC and log storms on persistent errors.
        const int64_t retryWaitNs = mHwReconciler.nextRetryWaitNs(nowNs);
        if (retryWaitNs > 0) {
            if (waitNs <= 0 || retryWaitNs < waitNs) {
                waitNs = retryWaitNs;
            }
        }
        return waitNs;
    }

    void reconcileVirtualSensors() {
        const int64_t nowNs = sensorsSteadyNs();
        const bool dispOff = currentDisplayOff();
        const bool screenJustWoke = (mLastObservedDisplayOff && !dispOff);
        mLastObservedDisplayOff = dispOff;

        bool needLightReprime = false;
        bool emitEcgTermination = false;
        uint32_t ecgTermFrameSeq = 0u;
        {
            std::lock_guard<std::mutex> lk(mEcgLock);
            const bool prevEcgHw = mVirtualLifecycle.ecgHwWanted();
            const bool prevPpgHw = mVirtualLifecycle.ppgHwWanted();
            const bool prevOrientHw = mVirtualLifecycle.orientHwWanted();

            mVirtualLifecycle.evaluate(nowNs, dispOff);

            const bool nowEcgHw = mVirtualLifecycle.ecgHwWanted();
            const bool nowPpgHw = mVirtualLifecycle.ppgHwWanted();
            const bool nowOrientHw = mVirtualLifecycle.orientHwWanted();
            if (prevEcgHw != nowEcgHw) {
                ALOGI("VirtualLifecycle: ECG hw %d -> %d (sub=%d suspend=%u dispOff=%d)",
                      prevEcgHw ? 1 : 0, nowEcgHw ? 1 : 0, mVirtualLifecycle.ecgSub ? 1 : 0,
                      static_cast<unsigned>(mVirtualLifecycle.ecgSuspend), dispOff ? 1 : 0);
            }
            if (prevPpgHw != nowPpgHw) {
                ALOGI("VirtualLifecycle: PPG hw %d -> %d (sub=%d suspend=%u dispOff=%d)",
                      prevPpgHw ? 1 : 0, nowPpgHw ? 1 : 0, mVirtualLifecycle.ppgSub() ? 1 : 0,
                      static_cast<unsigned>(mVirtualLifecycle.ppgSuspend), dispOff ? 1 : 0);
            }
            if (prevOrientHw != nowOrientHw) {
                ALOGI("VirtualLifecycle: ORIENTATION hw %d -> %d (sub=%d suspend=%u dispOff=%d)",
                      prevOrientHw ? 1 : 0, nowOrientHw ? 1 : 0, mVirtualLifecycle.orientSub ? 1 : 0,
                      static_cast<unsigned>(mVirtualLifecycle.orientSuspend), dispOff ? 1 : 0);
            }

            if (mVirtualLifecycle.consumePendingEcgTerminationNotice()) {
                emitEcgTermination = true;
                ecgTermFrameSeq = mEcgStreamState.frameSeq;
            }

            (void)updateDesiredHardwareLocked();

            if (screenJustWoke && mVendorLightHandle >= 0 &&
                mVendorLightDirectActive.load(std::memory_order_acquire)) {
                needLightReprime = true;
            }
        }

        // Called from eventPumpLoop right before computing the next wait timeout: avoid self-wake.
        const V1_0::Result recRes = reconcileHardwareState(false, false);
        if (recRes != V1_0::Result::OK) {
            if (mLastReconcileWarnNs == 0 || (nowNs - mLastReconcileWarnNs) >= 5000000000LL) {
                mLastReconcileWarnNs = nowNs;
                ALOGW("reconcileVirtualSensors: hardware reconcile returned %d (pending=%d nextRetryMs=%lld)",
                      static_cast<int>(recRes), mHwReconciler.hasPending() ? 1 : 0,
                      static_cast<long long>(mHwReconciler.nextRetryWaitNs(nowNs) / 1000000LL));
            }
        }

        if (emitEcgTermination) {
            // Deliver native OPPO ECG lead-off error (state=2, leadOn=0, size=0) so HeyEcg /
            // HeyResearch exits the waiting state cleanly after >10s screen-off, timeout, or stall.
            // Zero medical waveform samples are fabricated.
            notifyDccEcgLeadState(false);
            V2_1::Event termEv{};
            termEv.timestamp = nowNs;
            termEv.sensorHandle = kVirtualOppoEcgHandle;
            termEv.sensorType = static_cast<V2_1::SensorType>(kOppoEcgSensorType);
            termEv.u.data[0] = 2.0f;  // lead-off / measurement interrupted
            termEv.u.data[1] = 0.0f;  // leadOn = false
            termEv.u.data[2] = 0.0f;  // sampleCount = 0
            writeRawU32AsFloat(&termEv.u.data[7], ecgTermFrameSeq);
            emitSingleHidlEventFromPumpThread(termEv);
            ALOGI("VirtualLifecycle: emitted explicit ECG lead-off termination event (seq=%u)",
                  ecgTermFrameSeq);
        }

        // On screen-on, re-prime ON_CHANGE STK31E15 Light sensor under serialized mHwReconciler
        // lock with bounded enable retry so ambientLux updates immediately on wake.
        if (needLightReprime) {
            reprimeLightHardware();
        }
    }

    void displayWatchLoop() {
        SensorsDisplayOffWatcher watcher;
        if (watcher.fd() >= 0) {
            mDisplayOffCached.store(isSensorsDisplayOffGuardActive(), std::memory_order_release);
            mDisplayWatchLive.store(watcher.hasWatch(), std::memory_order_release);
            mDisplayStateDirty.store(true, std::memory_order_release);
            wakeEventPump();
        }
        while (!mStopPumps.load()) {
            watcher.ensureWatch();
            const bool watchLive = watcher.hasWatch();
            mDisplayWatchLive.store(watchLive, std::memory_order_release);
            struct pollfd pfds[2];
            nfds_t nfds = 0;
            const int stopSlot = (mDisplayStopFd >= 0) ? static_cast<int>(nfds++) : -1;
            if (stopSlot >= 0) pfds[stopSlot] = pollfd{mDisplayStopFd, POLLIN, 0};
            const int watchSlot = (watcher.fd() >= 0) ? static_cast<int>(nfds++) : -1;
            if (watchSlot >= 0) pfds[watchSlot] = pollfd{watcher.fd(), POLLIN, 0};
            if (nfds == 0) break;

            // Use a finite retry timeout if no inotify watch is attached yet so ensureWatch() retries
            // instead of blocking indefinitely in poll(-1) with zero active watches.
            const int pollTimeoutMs = watchLive ? -1 : 5000;
            const int prc = poll(pfds, nfds, pollTimeoutMs);
            if (prc < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (mStopPumps.load()) break;
            if (stopSlot >= 0 && (pfds[stopSlot].revents & (POLLIN | POLLERR | POLLHUP))) {
                break;
            }
            if (watchSlot >= 0 && (pfds[watchSlot].revents & POLLIN)) {
                if (watcher.drainAndRefresh()) {
                    mDisplayOffCached.store(isSensorsDisplayOffGuardActive(), std::memory_order_release);
                    mDisplayStateDirty.store(true, std::memory_order_release);
                    wakeEventPump();
                }
                mDisplayWatchLive.store(watcher.hasWatch(), std::memory_order_release);
            }
        }
        mDisplayWatchLive.store(false, std::memory_order_release);
    }

    void eventPumpLoop() {
        constexpr size_t kBatch = 64;
        AidlSensorEvent aidlBuf[kBatch];
        std::vector<V2_1::Event> hidl21Out;
        std::vector<V1_0::Event> hidl20Out;
        hidl21Out.reserve(kBatch * 2);
        hidl20Out.reserve(kBatch * 2);

        while (!mStopPumps.load()) {
            uint32_t efState = 0;
            // Finite deadline wait ONLY while a bio virtual sensor (ECG/PPG) hardware channel is active;
            // infinite wait (0) when idle/overnight so zero spurious wakeups occur while displayWatchLoop
            // wakes us instantly on screen-off / screen-on transitions.
            const bool anyVirtualNow =
                mVirtualEcgActive.load(std::memory_order_acquire) ||
                mVirtualPpgG0Active.load(std::memory_order_acquire) ||
                mVirtualPpgIr0Active.load(std::memory_order_acquire) ||
                mVirtualPpgR0Active.load(std::memory_order_acquire) ||
                mVirtualOrientationActive.load(std::memory_order_acquire);
            const int64_t waitNs = (anyVirtualNow || mHwReconciler.hasPending())
                                       ? computeNextWatchdogWaitNs()
                                       : 0;
            (void)mAidlEventFlag->wait(kEventQueueReadAndProcess, &efState, waitNs, true);
            if (mStopPumps.load()) break;

            // Fast-path: skip file opens and 3-mutex virtual-sensor reconciliation on ordinary
            // pass-through sensor wakes (accel/step/rotvec) when display state did not change
            // and no virtual sensor or pending hardware retry is active.
            const bool dispDirty = mDisplayStateDirty.exchange(false, std::memory_order_acq_rel);
            const bool needReconcile =
                dispDirty || !mDisplayWatchLive.load(std::memory_order_acquire) ||
                waitNs > 0 || anyVirtualNow ||
                mVirtualEcgActive.load(std::memory_order_acquire) ||
                mVirtualPpgG0Active.load(std::memory_order_acquire) ||
                mVirtualPpgIr0Active.load(std::memory_order_acquire) ||
                mVirtualPpgR0Active.load(std::memory_order_acquire) ||
                mVirtualOrientationActive.load(std::memory_order_acquire) ||
                mHwReconciler.hasPending();
            if (needReconcile) {
                reconcileVirtualSensors();
            }

            size_t avail = mAidlEventQueue->availableToRead();
            while (avail > 0 && !mStopPumps.load()) {
                size_t toRead = avail < kBatch ? avail : kBatch;
                if (!mAidlEventQueue->read(aidlBuf, toRead)) break;
                mAidlEventFlag->wake(kEventQueueEventsRead);

                hidl21Out.clear();
                const int32_t vendorEcgH = mVendorEcgHandle;
                const int32_t vendorHrRawH = mVendorHrRawHandle;
                const int32_t vendorRotVecH = mVendorRotVecHandle;
                const int32_t vendorMagH = mVendorMagHandle;
                const int32_t vendorAccelH = mVendorAccelHandle;
                bool virtualEcgOn = mVirtualEcgActive.load(std::memory_order_acquire);
                const bool directEcgOn = mVendorEcgDirectActive.load(std::memory_order_acquire);
                bool virtualPpgOn = mVirtualPpgG0Active.load(std::memory_order_acquire) ||
                                    mVirtualPpgIr0Active.load(std::memory_order_acquire) ||
                                    mVirtualPpgR0Active.load(std::memory_order_acquire);
                const bool directHrRawOn = mVendorHrRawDirectActive.load(std::memory_order_acquire);
                bool virtualOrientOn = mVirtualOrientationActive.load(std::memory_order_acquire);

                const int64_t batchNowNs = sensorsSteadyNs();
                if ((virtualEcgOn || virtualPpgOn || virtualOrientOn) &&
                    (batchNowNs - mLastVirtualWatchdogCheckNs) >= 1000000000LL) {
                    mLastVirtualWatchdogCheckNs = batchNowNs;
                    reconcileVirtualSensors();
                    virtualEcgOn = mVirtualEcgActive.load(std::memory_order_acquire);
                    virtualPpgOn = mVirtualPpgG0Active.load(std::memory_order_acquire) ||
                                   mVirtualPpgIr0Active.load(std::memory_order_acquire) ||
                                   mVirtualPpgR0Active.load(std::memory_order_acquire);
                    virtualOrientOn = mVirtualOrientationActive.load(std::memory_order_acquire);
                }

                const bool directRotVecOn = mVendorRotVecDirectActive.load(std::memory_order_acquire);
                const bool directMagOn = mVendorMagDirectActive.load(std::memory_order_acquire);
                const bool directAccelOn = mVendorAccelDirectActive.load(std::memory_order_acquire);
                bool sawVendorEcg = false;
                bool sawVendorHrRaw = false;

                for (size_t i = 0; i < toRead; ++i) {
                    const auto& aev = aidlBuf[i];
                    if (aev.payload.tag == TAG_META) {
                        const bool isOrientFlushSource =
                            (vendorRotVecH >= 0 && aev.sensorHandle == vendorRotVecH) ||
                            (vendorRotVecH < 0 && vendorMagH >= 0 && aev.sensorHandle == vendorMagH);
                        if (isOrientFlushSource) {
                            bool emitVirtualFlush = false;
                            {
                                std::lock_guard<std::mutex> lk(mEcgLock);
                                if (mOrientationFlushPending) {
                                    mOrientationFlushPending = false;
                                    emitVirtualFlush = true;
                                }
                            }
                            if (emitVirtualFlush) {
                                V2_1::Event fev{};
                                convertAidlEventToHidl(aev, &fev);
                                fev.sensorHandle = kVirtualOppoOrientationHandle;
                                hidl21Out.push_back(fev);
                            }
                            const bool forwardDirect =
                                (vendorRotVecH >= 0 && aev.sensorHandle == vendorRotVecH) ? directRotVecOn : directMagOn;
                            if (forwardDirect) {
                                V2_1::Event ev{};
                                convertAidlEventToHidl(aev, &ev);
                                hidl21Out.push_back(ev);
                            }
                            continue;
                        }
                        V2_1::Event ev{};
                        convertAidlEventToHidl(aev, &ev);
                        hidl21Out.push_back(ev);
                        continue;
                    }

                    if (vendorEcgH >= 0 && aev.sensorHandle == vendorEcgH) {
                        sawVendorEcg = true;
                        if (virtualEcgOn) {
                            handleVendorEcgEvent(aev, &hidl21Out);
                        }
                        if (directEcgOn) {
                            V2_1::Event ev{};
                            convertAidlEventToHidl(aev, &ev);
                            hidl21Out.push_back(ev);
                        }
                    } else if (vendorHrRawH >= 0 && aev.sensorHandle == vendorHrRawH) {
                        sawVendorHrRaw = true;
                        if (virtualPpgOn) {
                            handleVendorHrRawEvent(aev, &hidl21Out);
                        }
                        if (directHrRawOn) {
                            V2_1::Event ev{};
                            convertAidlEventToHidl(aev, &ev);
                            hidl21Out.push_back(ev);
                        }
                    } else if (vendorRotVecH >= 0 && aev.sensorHandle == vendorRotVecH) {
                        if (virtualOrientOn) {
                            handleVendorRotVecForOrientation(aev, &hidl21Out);
                        }
                        if (directRotVecOn) {
                            V2_1::Event ev{};
                            convertAidlEventToHidl(aev, &ev);
                            hidl21Out.push_back(ev);
                        }
                    } else if (vendorMagH >= 0 && aev.sensorHandle == vendorMagH) {
                        if (virtualOrientOn) {
                            handleVendorMagForOrientation(aev, (vendorRotVecH < 0), &hidl21Out);
                        }
                        if (directMagOn) {
                            V2_1::Event ev{};
                            convertAidlEventToHidl(aev, &ev);
                            hidl21Out.push_back(ev);
                        }
                    } else if (vendorRotVecH < 0 && vendorAccelH >= 0 && aev.sensorHandle == vendorAccelH) {
                        if (virtualOrientOn) {
                            handleVendorAccelForOrientation(aev, &hidl21Out);
                        }
                        if (directAccelOn) {
                            V2_1::Event ev{};
                            convertAidlEventToHidl(aev, &ev);
                            hidl21Out.push_back(ev);
                        }
                    } else {
                        V2_1::Event ev{};
                        convertAidlEventToHidl(aev, &ev);
                        hidl21Out.push_back(ev);
                    }
                }

                if (sawVendorEcg || sawVendorHrRaw) {
                    std::lock_guard<std::mutex> lk(mEcgLock);
                    if (sawVendorEcg) mVirtualLifecycle.noteEcgEvent(batchNowNs);
                    if (sawVendorHrRaw) mVirtualLifecycle.notePpgEvent(batchNowNs);
                }

                if (hidl21Out.empty()) {
                    avail = mAidlEventQueue->availableToRead();
                    continue;
                }

                if (mHidlEventQueue21) {
                    size_t sent = 0;
                    while (sent < hidl21Out.size() && !mStopPumps.load()) {
                        size_t space = mHidlEventQueue21->availableToWrite();
                        if (space == 0) break;
                        size_t chunk = (hidl21Out.size() - sent) < space ? (hidl21Out.size() - sent) : space;
                        if (mHidlEventQueue21->write(hidl21Out.data() + sent, chunk)) {
                            mHidlEventFlag->wake(kEventQueueReadAndProcess);
                            sent += chunk;
                        } else {
                            break;
                        }
                    }
                } else if (mHidlEventQueue20) {
                    hidl20Out.resize(hidl21Out.size());
                    for (size_t i = 0; i < hidl21Out.size(); ++i) {
                        std::memcpy(&hidl20Out[i], &hidl21Out[i], sizeof(V1_0::Event));
                    }
                    size_t sent = 0;
                    while (sent < hidl20Out.size() && !mStopPumps.load()) {
                        size_t space = mHidlEventQueue20->availableToWrite();
                        if (space == 0) break;
                        size_t chunk = (hidl20Out.size() - sent) < space ? (hidl20Out.size() - sent) : space;
                        if (mHidlEventQueue20->write(hidl20Out.data() + sent, chunk)) {
                            mHidlEventFlag->wake(kEventQueueReadAndProcess);
                            sent += chunk;
                        } else {
                            break;
                        }
                    }
                }
                avail = mAidlEventQueue->availableToRead();
            }
        }
    }

    void wakeLockPumpLoop() {
        while (!mStopPumps.load()) {
            uint32_t efState = 0;
            mHidlWakeLockFlag->wait(kWakeLockDataWritten, &efState, 0 /*infinite; woken by stopPumpsLocked*/, true);
            if (mStopPumps.load()) break;

            uint32_t ack = 0;
            while (mHidlWakeLockQueue->availableToRead() > 0 && !mStopPumps.load()) {
                if (!mHidlWakeLockQueue->read(&ack, 1)) break;
                int32_t aidlAck = static_cast<int32_t>(ack);
                if (mAidlWakeLockQueue->availableToWrite() > 0 && mAidlWakeLockQueue->write(&aidlAck, 1)) {
                    mAidlWakeLockFlag->wake(kWakeLockDataWritten);
                }
            }
        }
    }

    std::mutex mBackendLock;
    std::mutex mInitLock;
    std::mutex mEventFlagLock;
    AIBinder* mAidlBinder = nullptr;
    AIBinder* mAidlCbBinder = nullptr;
    std::shared_ptr<CallbackContext> mCbCtx;

    std::unique_ptr<MessageQueue<AidlSensorEvent, kSynchronizedReadWrite>> mAidlEventQueue;
    std::unique_ptr<MessageQueue<int32_t, kSynchronizedReadWrite>> mAidlWakeLockQueue;
    std::unique_ptr<MessageQueue<V1_0::Event, kSynchronizedReadWrite>> mHidlEventQueue20;
    std::unique_ptr<MessageQueue<V2_1::Event, kSynchronizedReadWrite>> mHidlEventQueue21;
    std::unique_ptr<MessageQueue<uint32_t, kSynchronizedReadWrite>> mHidlWakeLockQueue;

    EventFlag* mAidlEventFlag = nullptr;
    EventFlag* mAidlWakeLockFlag = nullptr;
    EventFlag* mHidlEventFlag = nullptr;
    EventFlag* mHidlWakeLockFlag = nullptr;

    std::atomic<bool> mStopPumps{false};
    int mDisplayStopFd = -1;
    bool mLastObservedDisplayOff = false;
    std::atomic<bool> mDisplayOffCached{false};
    std::atomic<bool> mDisplayStateDirty{true};
    std::atomic<bool> mDisplayWatchLive{false};
    std::thread mEventPumpThread;
    std::thread mWakeLockPumpThread;
    std::thread mDisplayWatchThread;

    // Virtual OPPO ECG (0x110b4) <- SM-L705F AFE4510S ECG (69669), PPG Raw (0x110a9/ab/ae),
    // and Virtual ORIENTATION (type=3 for HeyCompass) <- ROTATION_VECTOR (11) + MAGNETIC_FIELD (2)
    std::mutex mEcgLock;
    VirtualSensorLifecycle mVirtualLifecycle{};
    HardwareStateReconciler mHwReconciler{};
    bool mLastDesiredEcg = false;
    int32_t mVendorEcgHandle = -1;
    std::atomic<bool> mVirtualEcgActive{false};
    std::atomic<bool> mVendorEcgDirectActive{false};
    int32_t mVendorHrRawHandle = -1;
    int32_t mVendorHrHandle = -1;
    std::atomic<bool> mVendorHrDirectActive{false};
    int32_t mVendorLightHandle = -1;
    std::atomic<bool> mVendorLightDirectActive{false};
    int64_t mLastVirtualWatchdogCheckNs = 0;
    int64_t mLastReconcileWarnNs = 0;
    std::atomic<bool> mVirtualPpgG0Active{false};
    std::atomic<bool> mVirtualPpgIr0Active{false};
    std::atomic<bool> mVirtualPpgR0Active{false};
    std::atomic<bool> mVendorHrRawDirectActive{false};
    int32_t mVendorRotVecHandle = -1;
    std::atomic<bool> mVendorRotVecDirectActive{false};
    int32_t mVendorMagHandle = -1;
    std::atomic<bool> mVendorMagDirectActive{false};
    int32_t mVendorAccelHandle = -1;
    std::atomic<bool> mVendorAccelDirectActive{false};
    std::atomic<bool> mVirtualOrientationActive{false};
    bool mOrientationFlushPending = false;
    bool mHasMagStatus = false;
    V1_0::SensorStatus mLatestMagStatus = V1_0::SensorStatus::UNRELIABLE;
    bool mHasLastMag = false;
    float mLastMag[3] = {0.0f, 0.0f, 0.0f};
    bool mHasLastAccel = false;
    float mLastAccel[3] = {0.0f, 0.0f, 0.0f};
    uint32_t mOrientationLoggedEvents = 0;
    uint32_t mPpgFrameSeq = 0;
    bool mEcgHalfValid = false;
    int64_t mEcgHalfTs = 0;
    uint8_t mEcgHalfBytes[64] = {};
    SamsungEcgStreamState mEcgStreamState{};
    uint32_t mEcgLoggedPackets = 0;
    uint32_t mEcgLoggedLeadOnPackets = 0;
};

static bool runSelfTest() {
    using fn_create = AParcel* (*)();
    using fn_size = size_t (*)(const AParcel*);
    auto createParcel = reinterpret_cast<fn_create>(dlsym(RTLD_DEFAULT, "AParcel_create"));
    auto getParcelSize = reinterpret_cast<fn_size>(dlsym(RTLD_DEFAULT, "AParcel_getDataSize"));
    if (!createParcel || !getParcelSize) {
        fprintf(stderr, "[FAIL] dlsym AParcel_create/AParcel_getDataSize failed\n");
        return false;
    }

    // 1. Verify SensorInfo wire format round-trip
    AParcel* p = createParcel();
    if (!p) {
        fprintf(stderr, "[FAIL] AParcel_create returned null\n");
        return false;
    }
    int32_t s = AParcel_getDataPosition(p);
    AParcel_writeInt32(p, 0);
    AParcel_writeInt32(p, 42);
    AParcel_writeString(p, "BioActive HeartRate PPG", 23);
    AParcel_writeString(p, "Samsung Electronics", 19);
    AParcel_writeInt32(p, 3);
    AParcel_writeInt32(p, 21);  // HEART_RATE
    AParcel_writeString(p, "android.sensor.heart_rate", 25);
    AParcel_writeFloat(p, 250.0f);
    AParcel_writeFloat(p, 1.0f);
    AParcel_writeFloat(p, 2.5f);
    AParcel_writeInt32(p, 100000);
    AParcel_writeInt32(p, 0);
    AParcel_writeInt32(p, 128);
    AParcel_writeString(p, "android.permission.BODY_SENSORS", 31);
    AParcel_writeInt32(p, 1000000);
    AParcel_writeInt32(p, 1);  // WAKE_UP
    finishParcelableWrite(p, s);

    AParcel_setDataPosition(p, 0);
    V2_1::SensorInfo info{};
    bool ok = readAidlSensorInfo(p, &info) &&
              info.sensorHandle == 42 &&
              info.name == "BioActive HeartRate PPG" &&
              info.vendor == "Samsung Electronics" &&
              info.type == V2_1::SensorType::HEART_RATE &&
              info.typeAsString == "android.sensor.heart_rate" &&
              info.requiredPermission == "android.permission.BODY_SENSORS" &&
              info.fifoMaxEventCount == 128 &&
              info.flags == 1;
    AParcel_delete(p);
    if (!ok) {
        fprintf(stderr, "[FAIL] SensorInfo wire roundtrip failed\n");
        return false;
    }

    // 2. Verify AidlSensorEvent (96 B) -> V2_1::Event (104 B) conversions
    AidlSensorEvent aev{};
    aev.timestamp = 1234567890123LL;
    aev.sensorHandle = 7;
    aev.sensorType = 21;
    aev.payload.tag = TAG_HEART_RATE;
    aev.payload.u.heartRate.bpm = 74.5f;
    aev.payload.u.heartRate.status = 3;
    V2_1::Event hev{};
    convertAidlEventToHidl(aev, &hev);
    if (hev.timestamp != 1234567890123LL || hev.sensorHandle != 7 ||
        std::fabs(hev.u.heartRate.bpm - 74.5f) > 1e-4f ||
        static_cast<int>(hev.u.heartRate.status) != 3) {
        fprintf(stderr, "[FAIL] HeartRate Event conversion failed\n");
        return false;
    }

    // Step counter (int64)
    std::memset(&aev, 0, sizeof(aev));
    aev.sensorType = 19;
    aev.payload.tag = TAG_STEP_COUNT;
    aev.payload.u.stepCount = 9876543210LL;
    convertAidlEventToHidl(aev, &hev);
    if (hev.u.stepCount != 9876543210ULL) {
        fprintf(stderr, "[FAIL] StepCounter Event conversion failed\n");
        return false;
    }

    // Vec3 Accel
    std::memset(&aev, 0, sizeof(aev));
    aev.sensorType = 1;
    aev.payload.tag = TAG_VEC3;
    aev.payload.u.vec3 = {0.1f, -0.2f, 9.81f, 3, {0, 0, 0}};
    convertAidlEventToHidl(aev, &hev);
    if (std::fabs(hev.u.vec3.z - 9.81f) > 1e-4f || static_cast<int>(hev.u.vec3.status) != 3) {
        fprintf(stderr, "[FAIL] Vec3 Event conversion failed\n");
        return false;
    }

    // 3. Verify Event::writeToParcel wire format & MQDescriptor serialization with real memfd
    AParcel* ep = createParcel();
    bool evOk = ep && writeAidlEvent(ep, aev) && getParcelSize(ep) > 32;
    if (ep) AParcel_delete(ep);
    if (!evOk) {
        fprintf(stderr, "[FAIL] writeAidlEvent failed\n");
        return false;
    }

    // 4. Verify live memfd-backed MessageQueue<AidlSensorEvent, kSynchronizedReadWrite>
    //    creation, quantum==96, write/read roundtrip, and EventFlag creation.
    auto mq = Sensors21Bridge::createMemfdQueue<AidlSensorEvent>(32, "oww_test_evq");
    if (!mq || !mq->isValid() || mq->getDesc()->getQuantum() != 96 ||
        mq->getDesc()->grantors().size() != 4) {
        fprintf(stderr, "[FAIL] memfd MessageQueue<AidlSensorEvent> invalid\n");
        return false;
    }
    AidlSensorEvent readBack{};
    if (!mq->write(&aev, 1) || mq->availableToRead() != 1 || !mq->read(&readBack, 1) ||
        readBack.sensorType != aev.sensorType || readBack.payload.tag != TAG_VEC3 ||
        std::fabs(readBack.payload.u.vec3.z - 9.81f) > 1e-4f) {
        fprintf(stderr, "[FAIL] memfd FMQ write/read roundtrip failed\n");
        return false;
    }

    // 5. Verify P2-1 status mapping (-12 -> NO_MEMORY, -1 -> PERMISSION_DENIED, -3 -> BAD_VALUE)
    {
        AStatus* sNomem = AStatus_fromServiceSpecificError(-12);
        AStatus* sPerm = AStatus_fromServiceSpecificError(-1);
        AStatus* sBad = AStatus_fromServiceSpecificError(-3);
        bool stOk = (statusToHidlResult(sNomem, STATUS_OK) == V1_0::Result::NO_MEMORY) &&
                    (statusToHidlResult(sPerm, STATUS_OK) == V1_0::Result::PERMISSION_DENIED) &&
                    (statusToHidlResult(sBad, STATUS_OK) == V1_0::Result::BAD_VALUE);
        AStatus_delete(sNomem);
        AStatus_delete(sPerm);
        AStatus_delete(sBad);
        if (!stOk) {
            fprintf(stderr, "[FAIL] statusToHidlResult(-12/-1/-3) mapping failed\n");
            return false;
        }
    }

    // 6. Verify P0-1/P1-2 static AIBinder_Class singletons & repeated bridge lifecycle
    if (!sensorsProxyClass() || sensorsProxyClass() != sensorsProxyClass() ||
        !sensorsCallbackClass() || sensorsCallbackClass() != sensorsCallbackClass()) {
        fprintf(stderr, "[FAIL] sensors static AIBinder_Class singleton check failed\n");
        return false;
    }

    // 7. Verify com.samsung.permission.SSENSOR and Android 16 android.permission.health.* remapping
    if (normalizeSensorPermission("com.samsung.permission.SSENSOR", 21, "Heart Rate", "android.sensor.heart_rate") !=
            "android.permission.BODY_SENSORS" ||
        normalizeSensorPermission("android.permission.health.READ_HEART_RATE", 21, "Heart Rate", "android.sensor.heart_rate") !=
            "android.permission.BODY_SENSORS" ||
        normalizeSensorPermission("com.samsung.permission.SSENSOR", 65600, "Samsung ECG Sensor", "com.samsung.sensor.ecg") !=
            "android.permission.BODY_SENSORS" ||
        normalizeSensorPermission("com.samsung.permission.SSENSOR", 65580, "Wrist Tilt Gesture", "com.samsung.sensor.wrist_tilt") !=
            "" ||
        normalizeSensorPermission("android.permission.ACTIVITY_RECOGNITION", 19, "Step Counter", "android.sensor.step_counter") !=
            "android.permission.ACTIVITY_RECOGNITION") {
        fprintf(stderr, "[FAIL] normalizeSensorPermission(SSENSOR/health) verification failed\n");
        return false;
    }

    // 8. Verify virtual OPPO ECG (0x110b4) + PPG raw (0x110a9/ab/ae), Samsung ECGHandler Version 1
    //    128B packet decoding (pkt[58] lead_off, pkt[61] 500->250Hz decimation, pkt[116] adc_offset,
    //    exact libecgprocess.so 4438.42 counts/mV gain, +-200mV DC non-clipping, startup rail guard),
    //    mandatory size=0 lead-on handshake, uniform 2-sample batching across 1-sample carry, and frameSeq.
    {
        const V2_1::SensorInfo ecgInfo = makeVirtualOppoEcgSensorInfo();
        const V2_1::SensorInfo ppgG0 = makeVirtualOppoPpgSensorInfo(
            kVirtualOppoPpgG0Handle, kOppoPpgRawG0SensorType, "G0", "com.oplus.sensor.ppg_raw_g0");
        const V2_1::SensorInfo ppgIr0 = makeVirtualOppoPpgSensorInfo(
            kVirtualOppoPpgIr0Handle, kOppoPpgRawIr0SensorType, "IR0", "com.oplus.sensor.ppg_raw_ir0");
        const V2_1::SensorInfo ppgR0 = makeVirtualOppoPpgSensorInfo(
            kVirtualOppoPpgR0Handle, kOppoPpgRawR0SensorType, "R0", "com.oplus.sensor.ppg_raw_r0");
        if (ecgInfo.sensorHandle != kVirtualOppoEcgHandle ||
            static_cast<int32_t>(ecgInfo.type) != kOppoEcgSensorType ||
            ecgInfo.requiredPermission != "android.permission.BODY_SENSORS" ||
            static_cast<int32_t>(ppgG0.type) != kOppoPpgRawG0SensorType ||
            static_cast<int32_t>(ppgIr0.type) != kOppoPpgRawIr0SensorType ||
            static_cast<int32_t>(ppgR0.type) != kOppoPpgRawR0SensorType) {
            fprintf(stderr, "[FAIL] virtual OPPO ECG/PPG SensorInfo mismatch\n");
            return false;
        }
        uint8_t pkt[128] = {0};
        // Startup rail-saturation transient guard: raw=1,012,074 right on AFE enable must be
        // skipped before emitting size=0 handshake so libecgprocess.so ecg_first_data isn't poisoned.
        pkt[58] = 0u;
        pkt[61] = 1u;
        const int32_t adcOff = 1000;
        std::memcpy(pkt + 116, &adcOff, 4);
        const int32_t satRaw = 1012074;
        for (size_t i = 0; i < 10u; ++i) {
            std::memcpy(pkt + 16u + i * 4u, &satRaw, 4);
        }
        SamsungEcgStreamState st{};
        std::vector<V2_1::Event> outSat;
        translateSamsungEcgPacketToOppo(pkt, 980000000LL, &st, &outSat);
        if (!outSat.empty() || st.leadOnEstablished || st.startupGuardPackets != 1u) {
            fprintf(stderr, "[FAIL] ECG startup rail-transient guard failed (out=%zu guard=%u)\n",
                    outSat.size(), st.startupGuardPackets);
            return false;
        }

        // Settled Samsung ECGHandler v1 packet: lead_off=0 (lead-on), count_flag=1 (10 samples @ 500 Hz),
        // adc_offset=1000, pair 0=(4757, 4757) -> +1.000 mV -> +4438 counts (exact libecgprocess.so gain),
        // pair 1=(-2757, -2757) -> -1.000 mV -> -4438 counts, pair 2=(752478, 752478) -> +200 mV DC
        // -> +887,683 counts (well inside +-8,388,607, NEVER rail-clipped!), pair 3=1000 -> 0,
        // pair 4=(2879, 2879) -> +0.500 mV -> +2220 counts.
        const int32_t raw10[10] = {4757, 4757, -2757, -2757, 752478, 752478, 1000, 1000, 2879, 2879};
        for (size_t i = 0; i < 10u; ++i) {
            std::memcpy(pkt + 16u + i * 4u, &raw10[i], 4);
        }

        std::vector<V2_1::Event> outPkt1;
        translateSamsungEcgPacketToOppo(pkt, 1000000000LL, &st, &outPkt1);
        // Packet 1 (settled rising lead-on): 1 handshake (size=0, seq=0) + 2 sample batches (size=2, seq=0,2)
        uint32_t seq0 = 999u, seq1 = 999u, seq2 = 999u;
        if (outPkt1.size() == 3u) {
            std::memcpy(&seq0, &outPkt1[0].u.data[7], sizeof(uint32_t));
            std::memcpy(&seq1, &outPkt1[1].u.data[7], sizeof(uint32_t));
            std::memcpy(&seq2, &outPkt1[2].u.data[7], sizeof(uint32_t));
        }
        if (outPkt1.size() != 3u || !st.leadOnEstablished || !st.carryValid ||
            outPkt1[0].u.data[0] != 1.0f || outPkt1[0].u.data[1] != 1.0f || outPkt1[0].u.data[2] != 0.0f ||
            outPkt1[1].u.data[2] != 2.0f ||
            std::fabs(outPkt1[1].u.data[3] - 4438.0f) > 5.0f ||
            std::fabs(outPkt1[1].u.data[4] - (-4438.0f)) > 5.0f ||
            outPkt1[2].u.data[2] != 2.0f ||
            std::fabs(outPkt1[2].u.data[3] - 887683.0f) > 50.0f ||
            outPkt1[2].u.data[4] != 0.0f ||
            seq0 != 0u || seq1 != 0u || seq2 != 2u || st.frameSeq != 4u) {
            fprintf(stderr, "[FAIL] translateSamsungEcgPacketToOppo pkt1 handshake/scaling/stride mismatch (n=%zu seq0=%u seq1=%u seq2=%u next=%u)\n",
                    outPkt1.size(), seq0, seq1, seq2, st.frameSeq);
            return false;
        }

        // Packet 2 (steady lead-on): carried sample (+0.5 mV -> +2220) + 5 new = 6 samples -> 3 uniform size=2 events (seq=4,6,8)
        std::vector<V2_1::Event> outPkt2;
        translateSamsungEcgPacketToOppo(pkt, 1020000000LL, &st, &outPkt2);
        uint32_t p2Seq0 = 999u, p2Seq2 = 999u;
        if (outPkt2.size() == 3u) {
            std::memcpy(&p2Seq0, &outPkt2[0].u.data[7], sizeof(uint32_t));
            std::memcpy(&p2Seq2, &outPkt2[2].u.data[7], sizeof(uint32_t));
        }
        if (outPkt2.size() != 3u || st.carryValid ||
            outPkt2[0].u.data[2] != 2.0f || outPkt2[1].u.data[2] != 2.0f || outPkt2[2].u.data[2] != 2.0f ||
            p2Seq0 != 4u || p2Seq2 != 8u || st.frameSeq != 10u ||
            std::fabs(outPkt2[0].u.data[3] - 2220.0f) > 5.0f) {
            fprintf(stderr, "[FAIL] translateSamsungEcgPacketToOppo pkt2 carry/250Hz/stride mismatch (n=%zu c=%.1f)\n",
                    outPkt2.size(), outPkt2.empty() ? -1.0f : outPkt2[0].u.data[3]);
            return false;
        }

        // Lead-off (pkt[58] = 16 = 0x10 open electrode) -> state=2, leadOn=0, size=0, resets leadOnEstablished
        pkt[58] = 16u;
        std::vector<V2_1::Event> outOff;
        translateSamsungEcgPacketToOppo(pkt, 1040000000LL, &st, &outOff);
        uint32_t offSeq = 0u;
        if (!outOff.empty()) std::memcpy(&offSeq, &outOff[0].u.data[7], sizeof(uint32_t));
        if (outOff.size() != 1u || st.leadOnEstablished || st.carryValid || st.startupGuardPackets != 0u ||
            outOff[0].u.data[0] != 2.0f || outOff[0].u.data[1] != 0.0f || outOff[0].u.data[2] != 0.0f ||
            offSeq != 10u) {
            fprintf(stderr, "[FAIL] translateSamsungEcgPacketToOppo lead-off reset mismatch (offSeq=%u)\n", offSeq);
            return false;
        }
    }

    // 9. Verify virtual ORIENTATION (SensorType::ORIENTATION = 3) for HeyCompass
    {
        const V2_1::SensorInfo orientInfo = makeVirtualOppoOrientationSensorInfo();
        if (orientInfo.sensorHandle != kVirtualOppoOrientationHandle ||
            orientInfo.type != V2_1::SensorType::ORIENTATION ||
            orientInfo.typeAsString != "android.sensor.orientation") {
            fprintf(stderr, "[FAIL] virtual ORIENTATION SensorInfo mismatch\n");
            return false;
        }
        float az = -1.0f, pitch = 0.0f, roll = 0.0f;
        // Identity quaternion -> North (0 deg), flat pitch=0, roll=0
        if (!computeAndroidOrientationDegFromQuaternion(0.0f, 0.0f, 0.0f, 1.0f, true, &az, &pitch, &roll) ||
            std::fabs(az - 0.0f) > 0.5f || std::fabs(pitch) > 0.5f || std::fabs(roll) > 0.5f) {
            fprintf(stderr, "[FAIL] ORIENTATION quat North mismatch (az=%.2f p=%.2f r=%.2f)\n", az, pitch, roll);
            return false;
        }
        // -90 deg around +Z (top of watch pointing East) -> Azimuth = 90 deg
        const float s45 = 0.70710678f;
        if (!computeAndroidOrientationDegFromQuaternion(0.0f, 0.0f, -s45, s45, true, &az, &pitch, &roll) ||
            std::fabs(az - 90.0f) > 0.5f) {
            fprintf(stderr, "[FAIL] ORIENTATION quat East mismatch (az=%.2f)\n", az);
            return false;
        }
        // 180 deg around +Z -> South (180 deg)
        if (!computeAndroidOrientationDegFromQuaternion(0.0f, 0.0f, 1.0f, 0.0f, true, &az, &pitch, &roll) ||
            std::fabs(az - 180.0f) > 0.5f) {
            fprintf(stderr, "[FAIL] ORIENTATION quat South mismatch (az=%.2f)\n", az);
            return false;
        }
        // +90 deg around +Z -> West (270 deg)
        if (!computeAndroidOrientationDegFromQuaternion(0.0f, 0.0f, s45, s45, true, &az, &pitch, &roll) ||
            std::fabs(az - 270.0f) > 0.5f) {
            fprintf(stderr, "[FAIL] ORIENTATION quat West mismatch (az=%.2f)\n", az);
            return false;
        }
        // +30 deg around +X (top tilted up) -> Pitch = -30 deg
        if (!computeAndroidOrientationDegFromQuaternion(std::sin(15.0f * 3.14159265f / 180.0f), 0.0f, 0.0f,
                                                        std::cos(15.0f * 3.14159265f / 180.0f), true,
                                                        &az, &pitch, &roll) ||
            std::fabs(pitch - (-30.0f)) > 0.5f) {
            fprintf(stderr, "[FAIL] ORIENTATION quat Pitch mismatch (p=%.2f)\n", pitch);
            return false;
        }
        // Accel+Mag fallback: flat watch (A=(0,0,9.81)), magnetic field pointing North along +Y (M=(0,30,-40)) -> az=0
        if (!computeAndroidOrientationDegFromAccelMag(0.0f, 0.0f, 9.81f, 0.0f, 30.0f, -40.0f, &az, &pitch, &roll) ||
            std::fabs(az - 0.0f) > 0.5f) {
            fprintf(stderr, "[FAIL] ORIENTATION accel+mag North mismatch (az=%.2f)\n", az);
            return false;
        }
        // Flat watch pointing East (+Y=East -> magnetic North is to the left along -X: M=(-30,0,-40)) -> az=90
        if (!computeAndroidOrientationDegFromAccelMag(0.0f, 0.0f, 9.81f, -30.0f, 0.0f, -40.0f, &az, &pitch, &roll) ||
            std::fabs(az - 90.0f) > 0.5f) {
            fprintf(stderr, "[FAIL] ORIENTATION accel+mag East mismatch (az=%.2f)\n", az);
            return false;
        }
        // Flat watch pointing West (+Y=West -> magnetic North is to the right along +X: M=(30,0,-40)) -> az=270
        if (!computeAndroidOrientationDegFromAccelMag(0.0f, 0.0f, 9.81f, 30.0f, 0.0f, -40.0f, &az, &pitch, &roll) ||
            std::fabs(az - 270.0f) > 0.5f) {
            fprintf(stderr, "[FAIL] ORIENTATION accel+mag West mismatch (az=%.2f)\n", az);
            return false;
        }
    }

    // 10. Verify 60s Checkup PWV lockstep ECG + PPG-G0/IR0 extraction from 128B Samsung ECG v1 packets:
    //     - Zero-PPG packet must emit zero PPG events (strictly no fabricated PPG readings).
    //     - Settled ECG+PPG across 2 packets (4 + 6 = 10 samples) must satisfy HeyResearch PwvDataBuilder
    //       invariants: values[5]==4.0f (IR0 skipCount), values[1..4] PD layout, and e[i]==j[i]==o[i] == i.
    {
        uint8_t pkt[128] = {0};
        pkt[58] = 0u;  // lead-on
        pkt[61] = 1u;  // 10 samples @ 500 Hz -> 5 @ 250 Hz
        const int32_t adcOff = 1000;
        std::memcpy(pkt + 116, &adcOff, 4);
        for (size_t i = 0; i < 10u; ++i) {
            const int32_t sample = 4757;
            std::memcpy(pkt + 16u + i * 4u, &sample, 4);
        }
        SamsungEcgStreamState stZero{};
        stZero.leadOnEstablished = true;
        stZero.lastEmittedSamples = 4u;
        std::vector<V2_1::Event> outEmpty;
        extractEmbeddedPpgFromSamsungEcgPacket(pkt, 2000000000LL, true, true, true, &stZero, &outEmpty);
        if (!outEmpty.empty()) {
            fprintf(stderr, "[FAIL] extractEmbeddedPpgFromSamsungEcgPacket emitted on zero payload\n");
            return false;
        }

        const int32_t ppgWords1[6] = {120000, 230000, 340000, 121000, 231000, 341000};
        for (size_t i = 0; i < 6u; ++i) {
            std::memcpy(pkt + 64u + i * 4u, &ppgWords1[i], 4);
        }
        SamsungEcgStreamState pwvSt{};
        std::vector<V2_1::Event> pwvOut;
        translateSamsungEcgPacketToOppo(pkt, 2000000000LL, &pwvSt, &pwvOut, nullptr, true);
        extractEmbeddedPpgFromSamsungEcgPacket(pkt, 2000000000LL, true, true, false, &pwvSt, &pwvOut);
        const int32_t ppgWords2[6] = {122000, 232000, 342000, 123000, 233000, 343000};
        for (size_t i = 0; i < 6u; ++i) {
            std::memcpy(pkt + 64u + i * 4u, &ppgWords2[i], 4);
        }
        translateSamsungEcgPacketToOppo(pkt, 2020000000LL, &pwvSt, &pwvOut, nullptr, true);
        extractEmbeddedPpgFromSamsungEcgPacket(pkt, 2020000000LL, true, true, false, &pwvSt, &pwvOut);

        // Simulate HeyResearch PwvSensorReader + PwvDataBuilder.q/s/t/n frame verification verbatim!
        bool readerLeadOn = false;
        std::vector<uint32_t> ecgFrames, g0Frames, ir0Frames;
        for (const auto& ev : pwvOut) {
            if (ev.sensorHandle == kVirtualOppoEcgHandle) {
                uint32_t fr = 0u;
                std::memcpy(&fr, &ev.u.data[7], sizeof(uint32_t));
                if (!readerLeadOn) {
                    if (ev.u.data[0] == 1.0f) readerLeadOn = true;
                } else {
                    const int sz = static_cast<int>(ev.u.data[2]);
                    for (int k = 0; k < sz; ++k) ecgFrames.push_back(fr + static_cast<uint32_t>(k));
                }
            } else if (ev.sensorHandle == kVirtualOppoPpgG0Handle) {
                if (!readerLeadOn || ev.u.data[5] != 4.0f || ev.u.data[1] < 300000.0f) {
                    fprintf(stderr, "[FAIL] PPG-G0 event invalid or swapped with IR0 (val=%.1f)\n", ev.u.data[1]);
                    return false;
                }
                uint32_t fr = 0u;
                std::memcpy(&fr, &ev.u.data[11], sizeof(uint32_t));
                g0Frames.push_back(fr);
            } else if (ev.sensorHandle == kVirtualOppoPpgIr0Handle) {
                if (!readerLeadOn || ev.u.data[5] != 4.0f || ev.u.data[1] <= 0.0f || ev.u.data[1] > 200000.0f) {
                    fprintf(stderr, "[FAIL] PPG-IR0 event invalid or swapped with G0 (val=%.1f)\n", ev.u.data[1]);
                    return false;
                }
                const int skip = static_cast<int>(ev.u.data[5]);
                uint32_t fr = 0u;
                std::memcpy(&fr, &ev.u.data[7 + skip], sizeof(uint32_t));
                ir0Frames.push_back(fr);
            }
        }
        if (ecgFrames.size() != 10u || g0Frames.size() != 10u || ir0Frames.size() != 10u ||
            kDccEventTypeAfeEcgActive != 3u) {
            fprintf(stderr, "[FAIL] PWV 250Hz lockstep count mismatch (ecg=%zu g0=%zu ir0=%zu)\n",
                    ecgFrames.size(), g0Frames.size(), ir0Frames.size());
            return false;
        }
        for (size_t i = 0; i < 10u; ++i) {
            if (ecgFrames[i] != i || g0Frames[i] != i || ir0Frames[i] != i) {
                fprintf(stderr, "[FAIL] PWV frame mismatch at i=%zu (ecg=%u g0=%u ir0=%u)\n",
                        i, ecgFrames[i], g0Frames[i], ir0Frames[i]);
                return false;
            }
        }
    }

    // 11. Verify raw Samsung BioActive AFE4510S diagnostic channel hiding & virtual sensor watchdog predicates
    if (!isInternalSamsungBioRawSensor(kSamsungEcgSensorType, "com.samsung.sensor.ecg") ||
        !isInternalSamsungBioRawSensor(65590, "com.samsung.sensor.hr_raw") ||
        !isInternalSamsungBioRawSensor(65591, "com.samsung.sensor.ppg") ||
        !isInternalSamsungBioRawSensor(65592, "com.samsung.sensor.bia") ||
        !isInternalSamsungBioRawSensor(65593, "com.samsung.sensor.eda") ||
        isInternalSamsungBioRawSensor(21, "android.sensor.heart_rate") ||
        isInternalSamsungBioRawSensor(34, "android.sensor.low_latency_offbody_detect") ||
        !shouldAutoShutoffVirtualSensor(true, 1000000LL, kVirtualBioSensorMaxDurationNs) ||
        shouldAutoShutoffVirtualSensor(false, 95LL * 1000000000LL, kVirtualBioSensorMaxDurationNs) ||
        !shouldAutoShutoffVirtualSensor(false, kVirtualBioSensorMaxDurationNs, kVirtualBioSensorMaxDurationNs)) {
        fprintf(stderr, "[FAIL] isInternalSamsungBioRawSensor / shouldAutoShutoffVirtualSensor check failed\n");
        return false;
    }

    // 12. Verify v0.4.6/v0.4.7 HardwareStateReconciler (requested/actual/pending, backend rollback,
    //     bidirectional AFE ACK BUSY abort, exponential backoff + fault isolation, Light re-prime)
    //     & ECG >10s termination notice.
    {
        HardwareStateReconciler rec;
        BridgeHardwareHandles h{};
        h.ecg = 101;
        h.hrRaw = 102;
        h.hr = 103;
        h.mag = 105;
        h.light = 104;
        BridgeDesiredHardware d{};
        d.hr = true;
        rec.updateDesired(h, d);

        int64_t nowNs = 10000000000LL;
        // Backend unavailable must NOT commit actual and must keep pending()==true
        int afeCalls = 0;
        if (rec.reconcile(nowNs, [] { return false; },
                          [](int32_t, bool) { return 0; },
                          [&](bool) { ++afeCalls; return true; },
                          nullptr, nullptr) != HardwareStateReconciler::kErrBackendUnavailable ||
            rec.snapshot().hr.actual || !rec.snapshot().hr.pending() || afeCalls != 0 ||
            rec.nextRetryWaitNs(nowNs) != HardwareStateReconciler::kRetryBaseBackoffNs) {
            fprintf(stderr, "[FAIL] HardwareStateReconciler backend-unavailable rollback check failed\n");
            return false;
        }
        // No early lookup, even if an unrelated event wakes the pump.
        int earlyProbes = 0;
        (void)rec.reconcile(nowNs + 10000000LL, [&] { ++earlyProbes; return true; },
                            nullptr, nullptr, nullptr, nullptr);
        if (earlyProbes != 0 || !rec.hasPending()) return false;
        nowNs += HardwareStateReconciler::kRetryBaseBackoffNs;
        // Recover when backend returns
        if (rec.reconcile(nowNs, [] { return true; },
                          [](int32_t, bool) { return 0; },
                          nullptr, nullptr, nullptr) != 0 ||
            !rec.snapshot().hr.actual || rec.hasPending()) {
            fprintf(stderr, "[FAIL] HardwareStateReconciler recovery check failed\n");
            return false;
        }
        // DCC AFE BUSY (SpO2 still ON) MUST abort immediately without enabling ECG!
        // Keep d.hr = true so Phase 2 leaves HR active for the subsequent preempt-abort check.
        bool ecgTouched = false;
        d.hr = true;
        d.ecg = true;
        rec.updateDesired(h, d);
        int32_t busyRc = rec.reconcile(
            nowNs,
            [] { return true; },
            [&](int32_t handle, bool) -> int32_t {
                if (handle == h.ecg) ecgTouched = true;
                return 0;
            },
            [](bool active) { return !active; },  // AFE ON -> BUSY (false)
            nullptr, nullptr);
        if (busyRc != HardwareStateReconciler::kErrAfeBusy || ecgTouched ||
            rec.snapshot().ecg.actual || rec.nextRetryWaitNs(nowNs) != 500000000LL) {
            fprintf(stderr, "[FAIL] HardwareStateReconciler v047 AFE BUSY abort check failed\n");
            return false;
        }
        // Advance 500ms, DCC ACKs OK, but local HR disable fails -> MUST abort and release AFE OFF!
        nowNs += 500000000LL;
        bool lastAfe = true;
        int32_t rc = rec.reconcile(
            nowNs,
            [] { return true; },
            [&](int32_t handle, bool en) -> int32_t {
                if (handle == h.hr && !en) return -5;
                if (handle == h.ecg) ecgTouched = true;
                return 0;
            },
            [&](bool active) { lastAfe = active; return true; },
            nullptr, nullptr);
        if (rc != -5 || ecgTouched || !rec.snapshot().hr.actual || rec.snapshot().ecg.actual || lastAfe) {
            fprintf(stderr, "[FAIL] HardwareStateReconciler AFE preempt-abort check failed\n");
            return false;
        }

        // VirtualSensorLifecycle >10s screen-off must trigger one-shot ECG termination notice.
        VirtualSensorLifecycle lc{};
        lc.setEcgSubscribed(true, 1000000000LL, false);
        lc.evaluate(2000000000LL, true);   // screen off
        lc.evaluate(15000000000LL, false); // screen on after 13s (>10s)
        if (lc.ecgHwWanted() || !lc.consumePendingEcgTerminationNotice() ||
            lc.consumePendingEcgTerminationNotice()) {
            fprintf(stderr, "[FAIL] VirtualSensorLifecycle ECG >10s termination notice check failed\n");
            return false;
        }
    }

    sp<Sensors21Bridge> svc = new Sensors21Bridge();
    sp<Sensors21Bridge> svc2 = new Sensors21Bridge();
    svc2.clear();
    printf("[PASS] oww251 sensors@2.1 -> AIDL ISensors V3 bridge instantiated (%p) + sizeof(Event)=96B + memfd FMQ + class/status(-12) + SSENSOR remap + Samsung ECG v1(size=0/250Hz/4438-gain/rail-guard/AFE-mutex-PWV-lockstep) + RawBioFilter + Watchdog(120s) + Reconciler(v0.4.7) + Virtual ORIENTATION(type=3) & PPG(0x110a9/ab/ae) OK\n",
           svc.get());
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--self-test") == 0) {
        return runSelfTest() ? 0 : 1;
    }

    ALOGI("Starting OWW251 HIDL sensors@2.1 -> SM-L705F AIDL ISensors V3 bridge");
    ABinderProcess_setThreadPoolMaxThreadCount(4);
    ABinderProcess_startThreadPool();
    android::hardware::configureRpcThreadpool(4, true);

    sp<Sensors21Bridge> service = new Sensors21Bridge();
    android::status_t status = service->registerAsService("default");
    if (status != android::OK) {
        ALOGE("Failed to register android.hardware.sensors@2.1::ISensors/default: %d", status);
        return 1;
    }
    ALOGI("Registered android.hardware.sensors@2.1::ISensors/default (bridging SM-L705F AIDL multihal)");
    android::hardware::joinRpcThreadpool();
    return 0;
}
