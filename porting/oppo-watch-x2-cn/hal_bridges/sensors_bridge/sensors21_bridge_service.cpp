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
#include <sys/syscall.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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
        case V2_1::SensorType::GAME_ROTATION_VECTOR:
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

    Return<V1_0::Result> activate(int32_t sensorHandle, bool enabled) override {
        ScopedAIBinder b = getBackend();
        if (!b) return V1_0::Result::INVALID_OPERATION;
        AParcel* in = nullptr;
        AParcel* out = nullptr;
        if (AIBinder_prepareTransaction(b.get(), &in) != STATUS_OK) return V1_0::Result::INVALID_OPERATION;
        AParcel_writeInt32(in, sensorHandle);
        AParcel_writeBool(in, enabled);
        binder_status_t st = AIBinder_transact(b.get(), TX_ACTIVATE, &in, &out, 0);
        AStatus* status = nullptr;
        if (st == STATUS_OK && out) AParcel_readStatusHeader(out, &status);
        V1_0::Result res = statusToHidlResult(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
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
        AParcel* in = nullptr;
        AParcel* out = nullptr;
        if (AIBinder_prepareTransaction(b.get(), &in) != STATUS_OK) return V1_0::Result::INVALID_OPERATION;
        AParcel_writeInt32(in, sensorHandle);
        AParcel_writeInt64(in, samplingPeriodNs);
        AParcel_writeInt64(in, maxReportLatencyNs);
        binder_status_t st = AIBinder_transact(b.get(), TX_BATCH, &in, &out, 0);
        AStatus* status = nullptr;
        if (st == STATUS_OK && out) AParcel_readStatusHeader(out, &status);
        V1_0::Result res = statusToHidlResult(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        return res;
    }

    Return<V1_0::Result> flush(int32_t sensorHandle) override {
        ScopedAIBinder b = getBackend();
        if (!b) return V1_0::Result::INVALID_OPERATION;
        AParcel* in = nullptr;
        AParcel* out = nullptr;
        if (AIBinder_prepareTransaction(b.get(), &in) != STATUS_OK) return V1_0::Result::INVALID_OPERATION;
        AParcel_writeInt32(in, sensorHandle);
        binder_status_t st = AIBinder_transact(b.get(), TX_FLUSH, &in, &out, 0);
        AStatus* status = nullptr;
        if (st == STATUS_OK && out) AParcel_readStatusHeader(out, &status);
        V1_0::Result res = statusToHidlResult(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        return res;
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
    ScopedAIBinder getBackend() {
        std::lock_guard<std::mutex> lk(mBackendLock);
        if (mAidlBinder && AIBinder_isAlive(mAidlBinder)) {
            AIBinder_incStrong(mAidlBinder);
            return ScopedAIBinder(mAidlBinder);
        }
        if (mAidlBinder) {
            AIBinder_decStrong(mAidlBinder);
            mAidlBinder = nullptr;
        }
        AIBinder* b = AServiceManager_getService(kSensorsService);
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
                readAidlSensorInfoVector(outParcel, out);
                ALOGI("getSensorsList: bridged %zu sensors from SM-L705F multihal", out->size());
            } else {
                ALOGW("getSensorsList AIDL error: %s", status ? AStatus_getDescription(status) : "null");
            }
            if (status) AStatus_delete(status);
        }
        if (outParcel) AParcel_delete(outParcel);
    }

    void stopPumpsLocked() {
        mStopPumps.store(true);
        if (mAidlEventFlag) mAidlEventFlag->wake(kEventQueueReadAndProcess);
        if (mHidlWakeLockFlag) mHidlWakeLockFlag->wake(kWakeLockDataWritten);
        if (mEventPumpThread.joinable()) mEventPumpThread.join();
        if (mWakeLockPumpThread.joinable()) mWakeLockPumpThread.join();

        if (mAidlEventFlag) { EventFlag::deleteEventFlag(&mAidlEventFlag); mAidlEventFlag = nullptr; }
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
        if (EventFlag::createEventFlag(mAidlEventQueue->getEventFlagWord(), &mAidlEventFlag) != android::OK ||
            EventFlag::createEventFlag(mAidlWakeLockQueue->getEventFlagWord(), &mAidlWakeLockFlag) != android::OK) {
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

        // Launch FMQ event & wake-lock pump threads
        mStopPumps.store(false);
        mEventPumpThread = std::thread(&Sensors21Bridge::eventPumpLoop, this);
        mWakeLockPumpThread = std::thread(&Sensors21Bridge::wakeLockPumpLoop, this);
        ALOGI("Sensors 2.1 -> AIDL V3 FMQ bridge initialized (quantum=%zu, depth=1024)",
              sizeof(AidlSensorEvent));
        return V1_0::Result::OK;
    }

    void eventPumpLoop() {
        constexpr size_t kBatch = 64;
        AidlSensorEvent aidlBuf[kBatch];
        V2_1::Event hidl21Buf[kBatch];
        V1_0::Event hidl20Buf[kBatch];

        while (!mStopPumps.load()) {
            uint32_t efState = 0;
            mAidlEventFlag->wait(kEventQueueReadAndProcess, &efState, 100000000LL /*100ms*/, true);
            if (mStopPumps.load()) break;

            size_t avail = mAidlEventQueue->availableToRead();
            while (avail > 0 && !mStopPumps.load()) {
                size_t toRead = avail < kBatch ? avail : kBatch;
                if (!mAidlEventQueue->read(aidlBuf, toRead)) break;
                mAidlEventFlag->wake(kEventQueueEventsRead);

                if (mHidlEventQueue21) {
                    for (size_t i = 0; i < toRead; ++i) {
                        convertAidlEventToHidl(aidlBuf[i], &hidl21Buf[i]);
                    }
                    size_t space = mHidlEventQueue21->availableToWrite();
                    size_t toWrite = toRead < space ? toRead : space;
                    if (toWrite > 0 && mHidlEventQueue21->write(hidl21Buf, toWrite)) {
                        mHidlEventFlag->wake(kEventQueueReadAndProcess);
                    }
                } else if (mHidlEventQueue20) {
                    for (size_t i = 0; i < toRead; ++i) {
                        V2_1::Event tmp{};
                        convertAidlEventToHidl(aidlBuf[i], &tmp);
                        std::memcpy(&hidl20Buf[i], &tmp, sizeof(V1_0::Event));
                    }
                    size_t space = mHidlEventQueue20->availableToWrite();
                    size_t toWrite = toRead < space ? toRead : space;
                    if (toWrite > 0 && mHidlEventQueue20->write(hidl20Buf, toWrite)) {
                        mHidlEventFlag->wake(kEventQueueReadAndProcess);
                    }
                }
                avail = mAidlEventQueue->availableToRead();
            }
        }
    }

    void wakeLockPumpLoop() {
        while (!mStopPumps.load()) {
            uint32_t efState = 0;
            mHidlWakeLockFlag->wait(kWakeLockDataWritten, &efState, 100000000LL /*100ms*/, true);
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
    std::thread mEventPumpThread;
    std::thread mWakeLockPumpThread;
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

    sp<Sensors21Bridge> svc = new Sensors21Bridge();
    sp<Sensors21Bridge> svc2 = new Sensors21Bridge();
    svc2.clear();
    printf("[PASS] oww251 sensors@2.1 -> AIDL ISensors V3 bridge instantiated (%p) + sizeof(Event)=96B + memfd FMQ + class/status(-12) + SSENSOR remap OK\n",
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
