/*
 * HIDL android.hardware.wifi@1.4::IWifi/default (@1.0..1.4)
 *   -> SM-L705F AIDL android.hardware.wifi.IWifi/default (V3) Bridge
 *
 * Target: China OPPO Watch X2 (OWW251, Android 11) on Galaxy Watch Ultra (SM-L705F, Android 16).
 *
 * Drives SM-L705F's real Samsung SLSI SCSC Wi-Fi HAL (scsc_wlan.ko + wlbtd +
 * /mnt/vendor/efs/wifi/.mac.info via /vendor/bin/hw/android.hardware.wifi-service).
 *
 * Transaction codes & parcel layouts verified directly from SM-L705F
 * /vendor/lib/android.hardware.wifi-V3-ndk.so:
 *   IWifi:      1=getChip, 2=getChipIds, 3=isStarted, 4=registerEventCallback, 5=start, 6=stop
 *   IWifiChip:  1=configureChip, 7=createStaIface, 8=enableDebugErrorAlerts,
 *               9=flushRingBufferToFile, 10=forceDumpToDebugRingBuffer, 13=getAvailableModes,
 *               14=getFeatureSet, 17=getId, 18=getMode, 23=getStaIface, 24=getStaIfaceNames,
 *               29=registerEventCallback, 34=removeStaIface, 35=requestChipDebugInfo,
 *               36=requestDriverDebugDump, 37=requestFirmwareDebugDump, 38=resetTxPowerScenario,
 *               39=selectTxPowerScenario, 41=setCountryCode, 42=setLatencyMode
 *   IWifiStaIface:
 *               1=getName, 2=configureRoaming, 3=disableLinkLayerStatsCollection,
 *               4=enableLinkLayerStatsCollection, 5=enableNdOffload,
 *               6=getApfPacketFilterCapabilities, 7=getBackgroundScanCapabilities,
 *               8=getFeatureSet, 11=getFactoryMacAddress, 13=getRoamingCapabilities,
 *               14=installApfPacketFilter, 15=readApfPacketFilterData,
 *               16=registerEventCallback, 17=setMacAddress, 18=setRoamingState,
 *               21=startDebugPacketFateMonitoring, 22=startRssiMonitoring,
 *               23=startSendingKeepAlivePackets, 24=stopBackgroundScan,
 *               25=stopRssiMonitoring, 26=stopSendingKeepAlivePackets
 */

#define LOG_TAG "oww251-wifi-bridge"

#include <android/binder_ibinder.h>
#include <android/binder_manager.h>
#include <android/binder_parcel.h>
#include <android/binder_process.h>
#include <android/binder_stability.h>
#include <android/binder_status.h>
#include <android/hardware/wifi/1.3/IWifiStaIface.h>
#include <android/hardware/wifi/1.4/IWifi.h>
#include <android/hardware/wifi/1.4/IWifiChip.h>
#include <hidl/HidlTransportSupport.h>
#include <log/log.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

using android::sp;
using android::hardware::hidl_array;
using android::hardware::hidl_bitfield;
using android::hardware::hidl_string;
using android::hardware::hidl_vec;
using android::hardware::Return;
using android::hardware::Void;

namespace W10 = android::hardware::wifi::V1_0;
namespace W11 = android::hardware::wifi::V1_1;
namespace W12 = android::hardware::wifi::V1_2;
namespace W13 = android::hardware::wifi::V1_3;
namespace W14 = android::hardware::wifi::V1_4;

namespace {

constexpr const char* kWifiService = "android.hardware.wifi.IWifi/default";
constexpr const char* kWifiDesc = "android.hardware.wifi.IWifi";
constexpr const char* kWifiChipDesc = "android.hardware.wifi.IWifiChip";
constexpr const char* kWifiStaIfaceDesc = "android.hardware.wifi.IWifiStaIface";
constexpr const char* kWifiEventCbDesc = "android.hardware.wifi.IWifiEventCallback";
constexpr const char* kWifiChipEventCbDesc = "android.hardware.wifi.IWifiChipEventCallback";
constexpr const char* kWifiStaEventCbDesc = "android.hardware.wifi.IWifiStaIfaceEventCallback";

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

// SM-L705F android.hardware.wifi-service returns AIDL FeatureSetMask bits 0..5
// (SET_TX_POWER_LIMIT..P2P_RAND_MAC). Android 11 HIDL IWifiChip@1.3::ChipCapabilityMask
// maps those 6 flags at bits 8..13 (bits 0..7 are debug ring/dump capabilities).
static uint32_t aidlChipFeatureSetToHidlCapabilities(int32_t aidlFeatureSet) {
    return (static_cast<uint32_t>(aidlFeatureSet) & 0x3fu) << 8;
}

// Verified SM-L705F android.hardware.wifi-V3-ndk.so tx codes
constexpr uint32_t WIFI_TX_GET_CHIP = 1;
constexpr uint32_t WIFI_TX_GET_CHIP_IDS = 2;
constexpr uint32_t WIFI_TX_IS_STARTED = 3;
constexpr uint32_t WIFI_TX_REGISTER_EVENT_CALLBACK = 4;
constexpr uint32_t WIFI_TX_START = 5;
constexpr uint32_t WIFI_TX_STOP = 6;

constexpr uint32_t CHIP_TX_CONFIGURE_CHIP = 1;
constexpr uint32_t CHIP_TX_CREATE_STA_IFACE = 7;
constexpr uint32_t CHIP_TX_ENABLE_DEBUG_ERROR_ALERTS = 8;
constexpr uint32_t CHIP_TX_FLUSH_RING_BUFFER_TO_FILE = 9;
constexpr uint32_t CHIP_TX_FORCE_DUMP_DEBUG_RING = 10;
constexpr uint32_t CHIP_TX_GET_AVAILABLE_MODES = 13;
constexpr uint32_t CHIP_TX_GET_FEATURE_SET = 14;
constexpr uint32_t CHIP_TX_GET_ID = 17;
constexpr uint32_t CHIP_TX_GET_MODE = 18;
constexpr uint32_t CHIP_TX_GET_STA_IFACE = 23;
constexpr uint32_t CHIP_TX_GET_STA_IFACE_NAMES = 24;
constexpr uint32_t CHIP_TX_REGISTER_EVENT_CALLBACK = 29;
constexpr uint32_t CHIP_TX_REMOVE_STA_IFACE = 34;
constexpr uint32_t CHIP_TX_REQUEST_CHIP_DEBUG_INFO = 35;
constexpr uint32_t CHIP_TX_REQUEST_DRIVER_DEBUG_DUMP = 36;
constexpr uint32_t CHIP_TX_REQUEST_FW_DEBUG_DUMP = 37;
constexpr uint32_t CHIP_TX_RESET_TX_POWER_SCENARIO = 38;
constexpr uint32_t CHIP_TX_SELECT_TX_POWER_SCENARIO = 39;
constexpr uint32_t CHIP_TX_SET_LATENCY_MODE = 42;
constexpr uint32_t CHIP_TX_STOP_LOGGING_DEBUG_RING = 46;

constexpr uint32_t STA_TX_GET_NAME = 1;
constexpr uint32_t STA_TX_DISABLE_LL_STATS = 3;
constexpr uint32_t STA_TX_ENABLE_LL_STATS = 4;
constexpr uint32_t STA_TX_ENABLE_ND_OFFLOAD = 5;
constexpr uint32_t STA_TX_GET_APF_CAPS = 6;
constexpr uint32_t STA_TX_GET_BGSCAN_CAPS = 7;
constexpr uint32_t STA_TX_GET_FEATURE_SET = 8;
constexpr uint32_t STA_TX_GET_FACTORY_MAC = 11;
constexpr uint32_t STA_TX_GET_ROAMING_CAPS = 13;
constexpr uint32_t STA_TX_INSTALL_APF = 14;
constexpr uint32_t STA_TX_READ_APF = 15;
constexpr uint32_t STA_TX_REGISTER_EVENT_CALLBACK = 16;
constexpr uint32_t STA_TX_SET_MAC_ADDRESS = 17;
constexpr uint32_t STA_TX_SET_ROAMING_STATE = 18;
constexpr uint32_t STA_TX_START_DEBUG_FATE = 21;
constexpr uint32_t STA_TX_START_RSSI_MONITOR = 22;
constexpr uint32_t STA_TX_START_KEEPALIVE = 23;
constexpr uint32_t STA_TX_STOP_BGSCAN = 24;
constexpr uint32_t STA_TX_STOP_RSSI_MONITOR = 25;
constexpr uint32_t STA_TX_STOP_KEEPALIVE = 26;

// ============================================================================
// Parcel helpers
// ============================================================================

static W10::WifiStatus okStatus() {
    return {W10::WifiStatusCode::SUCCESS, ""};
}

static W10::WifiStatus errStatus(W10::WifiStatusCode code, const char* msg = "") {
    return {code, msg ? msg : ""};
}

static W10::WifiStatus aidlStatusToWifiStatus(AStatus* status, binder_status_t txSt) {
    if (txSt != STATUS_OK) return errStatus(W10::WifiStatusCode::ERROR_UNKNOWN, "binder transact failed");
    if (!status || AStatus_isOk(status)) return okStatus();
    if (AStatus_getExceptionCode(status) == EX_SERVICE_SPECIFIC) {
        int32_t err = AStatus_getServiceSpecificError(status);
        const char* msg = AStatus_getMessage(status);
        switch (err) {
            case 1: return errStatus(W10::WifiStatusCode::ERROR_WIFI_CHIP_INVALID, msg);
            case 2: return errStatus(W10::WifiStatusCode::ERROR_WIFI_IFACE_INVALID, msg);
            case 3: return errStatus(W10::WifiStatusCode::ERROR_WIFI_RTT_CONTROLLER_INVALID, msg);
            case 4: return errStatus(W10::WifiStatusCode::ERROR_NOT_SUPPORTED, msg);
            case 5: return errStatus(W10::WifiStatusCode::ERROR_NOT_AVAILABLE, msg);
            case 6: return errStatus(W10::WifiStatusCode::ERROR_NOT_STARTED, msg);
            case 7: return errStatus(W10::WifiStatusCode::ERROR_INVALID_ARGS, msg);
            case 8: return errStatus(W10::WifiStatusCode::ERROR_BUSY, msg);
            default: return errStatus(W10::WifiStatusCode::ERROR_UNKNOWN, msg);
        }
    }
    return errStatus(W10::WifiStatusCode::ERROR_UNKNOWN, AStatus_getMessage(status));
}

static bool stringAlloc(void* data, int32_t len, char** buf) {
    auto* s = static_cast<std::string*>(data);
    if (len <= 0) { s->clear(); static char e[1] = {0}; *buf = e; return true; }
    s->resize(static_cast<size_t>(len - 1));
    *buf = &(*s)[0];
    return true;
}

static binder_status_t readStdString(const AParcel* p, std::string* out) {
    out->clear();
    return AParcel_readString(p, out, stringAlloc);
}

static bool byteAlloc(void* data, int32_t len, int8_t** buf) {
    auto* v = static_cast<std::vector<uint8_t>*>(data);
    if (len <= 0) { v->clear(); *buf = nullptr; return true; }
    v->resize(static_cast<size_t>(len));
    *buf = reinterpret_cast<int8_t*>(v->data());
    return true;
}

static bool int32Alloc(void* data, int32_t len, int32_t** buf) {
    auto* v = static_cast<std::vector<int32_t>*>(data);
    if (len <= 0) { v->clear(); *buf = nullptr; return true; }
    v->resize(static_cast<size_t>(len));
    *buf = v->data();
    return true;
}

static bool readStringVector(const AParcel* p, std::vector<std::string>* out) {
    out->clear();
    int32_t count = 0;
    if (AParcel_readInt32(p, &count) != STATUS_OK) return false;
    if (count < 0) return true;
    if (count > 128) return false;
    out->reserve(static_cast<size_t>(count));
    for (int32_t i = 0; i < count; ++i) {
        std::string s;
        if (readStdString(p, &s) != STATUS_OK) return false;
        out->push_back(std::move(s));
    }
    return true;
}

static bool finishParcelableWrite(AParcel* p, int32_t startPos) {
    int32_t endPos = AParcel_getDataPosition(p);
    if (AParcel_setDataPosition(p, startPos) != STATUS_OK) return false;
    if (AParcel_writeInt32(p, endPos - startPos) != STATUS_OK) return false;
    return AParcel_setDataPosition(p, endPos) == STATUS_OK;
}

// AIDL IfaceConcurrencyType (STA=0, AP=1, AP_BRIDGED=2, P2P=3, NAN_IFACE=4)
// -> HIDL IfaceType (STA=0, AP=1, P2P=2, NAN=3)
static W10::IfaceType aidlConcurrencyToHidlIfaceType(int32_t t) {
    switch (t) {
        case 0: return W10::IfaceType::STA;
        case 1:
        case 2: return W10::IfaceType::AP;
        case 3: return W10::IfaceType::P2P;
        case 4: return W10::IfaceType::NAN;
        default: return W10::IfaceType::STA;
    }
}

// Read AIDL IWifiChip::ChipMode (verified against wifi-V3-ndk.so ChipMode::writeToParcel)
static bool readAidlChipMode(const AParcel* p, W10::IWifiChip::ChipMode* out) {
    int32_t startPos = AParcel_getDataPosition(p);
    int32_t size = 0;
    if (AParcel_readInt32(p, &size) != STATUS_OK || size < 4) return false;
    int32_t endPos = startPos + size;

    int32_t id = 0;
    if (AParcel_readInt32(p, &id) != STATUS_OK) return false;
    out->id = static_cast<uint32_t>(id);

    int32_t numCombos = 0;
    if (AParcel_readInt32(p, &numCombos) != STATUS_OK) return false;
    std::vector<W10::IWifiChip::ChipIfaceCombination> combos;
    if (numCombos > 0 && numCombos <= 64) {
        combos.resize(static_cast<size_t>(numCombos));
        for (int32_t c = 0; c < numCombos; ++c) {
            int32_t nn = 0;
            if (AParcel_readInt32(p, &nn) != STATUS_OK) return false;
            if (!nn) continue;
            int32_t cStart = AParcel_getDataPosition(p);
            int32_t cSize = 0;
            if (AParcel_readInt32(p, &cSize) != STATUS_OK || cSize < 4) return false;

            int32_t numLimits = 0;
            if (AParcel_readInt32(p, &numLimits) != STATUS_OK) return false;
            std::vector<W10::IWifiChip::ChipIfaceCombinationLimit> limits;
            if (numLimits > 0 && numLimits <= 32) {
                limits.resize(static_cast<size_t>(numLimits));
                for (int32_t l = 0; l < numLimits; ++l) {
                    int32_t lnn = 0;
                    if (AParcel_readInt32(p, &lnn) != STATUS_OK) return false;
                    if (!lnn) continue;
                    int32_t lStart = AParcel_getDataPosition(p);
                    int32_t lSize = 0;
                    if (AParcel_readInt32(p, &lSize) != STATUS_OK || lSize < 4) return false;
                    std::vector<int32_t> rawTypes;
                    int32_t maxIfaces = 0;
                    if (AParcel_readInt32Array(p, &rawTypes, int32Alloc) != STATUS_OK) return false;
                    if (AParcel_readInt32(p, &maxIfaces) != STATUS_OK) return false;
                    AParcel_setDataPosition(p, lStart + lSize);

                    limits[static_cast<size_t>(l)].types.resize(rawTypes.size());
                    for (size_t k = 0; k < rawTypes.size(); ++k) {
                        limits[static_cast<size_t>(l)].types[k] = aidlConcurrencyToHidlIfaceType(rawTypes[k]);
                    }
                    limits[static_cast<size_t>(l)].maxIfaces = static_cast<uint32_t>(maxIfaces > 0 ? maxIfaces : 0);
                }
            }
            AParcel_setDataPosition(p, cStart + cSize);
            combos[static_cast<size_t>(c)].limits = limits;
        }
    }
    AParcel_setDataPosition(p, endPos);
    out->availableCombinations = combos;
    return true;
}

static bool readAidlChipDebugInfo(const AParcel* p, W10::IWifiChip::ChipDebugInfo* out) {
    int32_t startPos = AParcel_getDataPosition(p);
    int32_t size = 0;
    if (AParcel_readInt32(p, &size) != STATUS_OK || size < 4) return false;
    std::string drv, fw;
    if (readStdString(p, &drv) != STATUS_OK) return false;
    if (readStdString(p, &fw) != STATUS_OK) return false;
    AParcel_setDataPosition(p, startPos + size);
    out->driverDescription = drv;
    out->firmwareDescription = fw;
    return true;
}

static bool readAidlApfCaps(const AParcel* p, W10::StaApfPacketFilterCapabilities* out) {
    int32_t startPos = AParcel_getDataPosition(p);
    int32_t size = 0;
    if (AParcel_readInt32(p, &size) != STATUS_OK || size < 4) return false;
    int32_t ver = 0, maxLen = 0;
    if (AParcel_readInt32(p, &ver) != STATUS_OK) return false;
    if (AParcel_readInt32(p, &maxLen) != STATUS_OK) return false;
    AParcel_setDataPosition(p, startPos + size);
    out->version = static_cast<uint32_t>(ver);
    out->maxLength = static_cast<uint32_t>(maxLen);
    return true;
}

static bool readAidlRoamingCaps(const AParcel* p, W10::StaRoamingCapabilities* out) {
    int32_t startPos = AParcel_getDataPosition(p);
    int32_t size = 0;
    if (AParcel_readInt32(p, &size) != STATUS_OK || size < 4) return false;
    int32_t maxBl = 0, maxWl = 0;
    if (AParcel_readInt32(p, &maxBl) != STATUS_OK) return false;
    if (AParcel_readInt32(p, &maxWl) != STATUS_OK) return false;
    AParcel_setDataPosition(p, startPos + size);
    out->maxBlacklistSize = static_cast<uint32_t>(maxBl);
    out->maxWhitelistSize = static_cast<uint32_t>(maxWl);
    return true;
}

static bool readAidlBgScanCaps(const AParcel* p, W10::StaBackgroundScanCapabilities* out) {
    int32_t startPos = AParcel_getDataPosition(p);
    int32_t size = 0;
    if (AParcel_readInt32(p, &size) != STATUS_OK || size < 4) return false;
    int32_t a = 0, b = 0, c = 0, d = 0;
    if (AParcel_readInt32(p, &a) != STATUS_OK || AParcel_readInt32(p, &b) != STATUS_OK ||
        AParcel_readInt32(p, &c) != STATUS_OK || AParcel_readInt32(p, &d) != STATUS_OK) return false;
    AParcel_setDataPosition(p, startPos + size);
    out->maxCacheSize = static_cast<uint32_t>(a);
    out->maxBuckets = static_cast<uint32_t>(b);
    out->maxApCachePerScan = static_cast<uint32_t>(c);
    out->maxReportingThreshold = d;
    return true;
}

// ============================================================================
// Callback handlers & single process-lifetime AIBinder_Class* singletons
// ============================================================================

static void* noopOnCreate(void* args) { return args; }
static void noopOnDestroy(void*) {}
static binder_status_t proxyOnTransact(AIBinder*, transaction_code_t, const AParcel*, AParcel*) {
    return STATUS_UNKNOWN_TRANSACTION;
}

template <typename Ctx>
static void destroySharedCtx(void* userData) {
    delete static_cast<std::shared_ptr<Ctx>*>(userData);
}

static AIBinder_Class* wifiProxyClass() {
    static AIBinder_Class* cls = AIBinder_Class_define(
            kWifiDesc, noopOnCreate, noopOnDestroy, proxyOnTransact);
    return cls;
}

static AIBinder_Class* wifiChipProxyClass() {
    static AIBinder_Class* cls = AIBinder_Class_define(
            kWifiChipDesc, noopOnCreate, noopOnDestroy, proxyOnTransact);
    return cls;
}

static AIBinder_Class* wifiStaIfaceProxyClass() {
    static AIBinder_Class* cls = AIBinder_Class_define(
            kWifiStaIfaceDesc, noopOnCreate, noopOnDestroy, proxyOnTransact);
    return cls;
}

struct WifiEventCbCtx {
    std::mutex lock;
    std::vector<sp<W10::IWifiEventCallback>> cbs;
};

static binder_status_t wifiEventCbOnTransact(AIBinder* binder, transaction_code_t code,
                                             const AParcel* in, AParcel* /*out*/) {
    auto* holder = static_cast<std::shared_ptr<WifiEventCbCtx>*>(AIBinder_getUserData(binder));
    if (!holder || !(*holder)) return STATUS_BAD_VALUE;
    std::shared_ptr<WifiEventCbCtx> ctx = *holder;
    std::vector<sp<W10::IWifiEventCallback>> copy;
    {
        std::lock_guard<std::mutex> lk(ctx->lock);
        copy = ctx->cbs;
    }
    if (code == 1) {  // onFailure(WifiStatusCode)
        int32_t err = 0;
        AParcel_readInt32(in, &err);
        for (auto& cb : copy) { auto r = cb->onFailure(errStatus(W10::WifiStatusCode::ERROR_UNKNOWN)); (void)r.isOk(); }
        return STATUS_OK;
    } else if (code == 2) {  // onStart()
        for (auto& cb : copy) { auto r = cb->onStart(); (void)r.isOk(); }
        return STATUS_OK;
    } else if (code == 3) {  // onStop()
        for (auto& cb : copy) { auto r = cb->onStop(); (void)r.isOk(); }
        return STATUS_OK;
    } else if (code == 4) {  // onSubsystemRestart
        int32_t err = 0;
        AParcel_readInt32(in, &err);
        for (auto& cb : copy) { auto r = cb->onFailure(errStatus(W10::WifiStatusCode::ERROR_UNKNOWN, "subsystem restart")); (void)r.isOk(); }
        return STATUS_OK;
    }
    return STATUS_UNKNOWN_TRANSACTION;
}

static AIBinder_Class* wifiEventCbClass() {
    static AIBinder_Class* cls = AIBinder_Class_define(
            kWifiEventCbDesc, noopOnCreate, destroySharedCtx<WifiEventCbCtx>, wifiEventCbOnTransact);
    return cls;
}

struct ChipEventCbCtx {
    std::mutex lock;
    std::vector<sp<W10::IWifiChipEventCallback>> cbs10;
    std::vector<sp<W12::IWifiChipEventCallback>> cbs12;
    std::vector<sp<W14::IWifiChipEventCallback>> cbs14;
};

static binder_status_t chipEventCbOnTransact(AIBinder* binder, transaction_code_t code,
                                             const AParcel* in, AParcel* /*out*/) {
    auto* holder = static_cast<std::shared_ptr<ChipEventCbCtx>*>(AIBinder_getUserData(binder));
    if (!holder || !(*holder)) return STATUS_BAD_VALUE;
    std::shared_ptr<ChipEventCbCtx> ctx = *holder;
    std::vector<sp<W10::IWifiChipEventCallback>> c10;
    std::vector<sp<W12::IWifiChipEventCallback>> c12;
    std::vector<sp<W14::IWifiChipEventCallback>> c14;
    {
        std::lock_guard<std::mutex> lk(ctx->lock);
        c10 = ctx->cbs10; c12 = ctx->cbs12; c14 = ctx->cbs14;
    }
    if (code == 1) {  // onChipReconfigureFailure
        int32_t err = 0; AParcel_readInt32(in, &err);
        W10::WifiStatus st = errStatus(W10::WifiStatusCode::ERROR_UNKNOWN);
        for (auto& cb : c10) { auto r = cb->onChipReconfigureFailure(st); (void)r.isOk(); }
        for (auto& cb : c12) { auto r = cb->onChipReconfigureFailure(st); (void)r.isOk(); }
        for (auto& cb : c14) { auto r = cb->onChipReconfigureFailure(st); (void)r.isOk(); }
        return STATUS_OK;
    } else if (code == 2) {  // onChipReconfigured(int modeId)
        int32_t modeId = 0; AParcel_readInt32(in, &modeId);
        for (auto& cb : c10) { auto r = cb->onChipReconfigured(static_cast<uint32_t>(modeId)); (void)r.isOk(); }
        for (auto& cb : c12) { auto r = cb->onChipReconfigured(static_cast<uint32_t>(modeId)); (void)r.isOk(); }
        for (auto& cb : c14) { auto r = cb->onChipReconfigured(static_cast<uint32_t>(modeId)); (void)r.isOk(); }
        return STATUS_OK;
    } else if (code == 5) {  // onIfaceAdded(IfaceType, string name)
        int32_t type = 0; std::string name;
        AParcel_readInt32(in, &type); readStdString(in, &name);
        W10::IfaceType ht = static_cast<W10::IfaceType>(type);
        for (auto& cb : c10) { auto r = cb->onIfaceAdded(ht, name); (void)r.isOk(); }
        for (auto& cb : c12) { auto r = cb->onIfaceAdded(ht, name); (void)r.isOk(); }
        for (auto& cb : c14) { auto r = cb->onIfaceAdded(ht, name); (void)r.isOk(); }
        return STATUS_OK;
    } else if (code == 6) {  // onIfaceRemoved(IfaceType, string name)
        int32_t type = 0; std::string name;
        AParcel_readInt32(in, &type); readStdString(in, &name);
        W10::IfaceType ht = static_cast<W10::IfaceType>(type);
        for (auto& cb : c10) { auto r = cb->onIfaceRemoved(ht, name); (void)r.isOk(); }
        for (auto& cb : c12) { auto r = cb->onIfaceRemoved(ht, name); (void)r.isOk(); }
        for (auto& cb : c14) { auto r = cb->onIfaceRemoved(ht, name); (void)r.isOk(); }
        return STATUS_OK;
    }
    return STATUS_OK;
}

static AIBinder_Class* wifiChipEventCbClass() {
    static AIBinder_Class* cls = AIBinder_Class_define(
            kWifiChipEventCbDesc, noopOnCreate, destroySharedCtx<ChipEventCbCtx>, chipEventCbOnTransact);
    return cls;
}

struct StaEventCbCtx {
    std::mutex lock;
    std::vector<sp<W10::IWifiStaIfaceEventCallback>> cbs;
};

static binder_status_t staEventCbOnTransact(AIBinder* binder, transaction_code_t code,
                                            const AParcel* in, AParcel* /*out*/) {
    auto* holder = static_cast<std::shared_ptr<StaEventCbCtx>*>(AIBinder_getUserData(binder));
    if (!holder || !(*holder)) return STATUS_BAD_VALUE;
    std::shared_ptr<StaEventCbCtx> ctx = *holder;
    std::vector<sp<W10::IWifiStaIfaceEventCallback>> copy;
    {
        std::lock_guard<std::mutex> lk(ctx->lock);
        copy = ctx->cbs;
    }
    if (code == 2) {  // onBackgroundScanFailure(int cmdId)
        int32_t cmdId = 0; AParcel_readInt32(in, &cmdId);
        for (auto& cb : copy) { auto r = cb->onBackgroundScanFailure(static_cast<uint32_t>(cmdId)); (void)r.isOk(); }
    } else if (code == 4) {  // onRssiThresholdBreached(int cmdId, byte[6] bssid, int rssi)
        int32_t cmdId = 0, rssi = 0;
        std::vector<uint8_t> bssid;
        AParcel_readInt32(in, &cmdId);
        AParcel_readByteArray(in, &bssid, byteAlloc);
        AParcel_readInt32(in, &rssi);
        hidl_array<uint8_t, 6> mac{};
        if (bssid.size() >= 6) std::memcpy(mac.data(), bssid.data(), 6);
        for (auto& cb : copy) { auto r = cb->onRssiThresholdBreached(static_cast<uint32_t>(cmdId), mac, rssi); (void)r.isOk(); }
    }
    return STATUS_OK;
}

static AIBinder_Class* wifiStaEventCbClass() {
    static AIBinder_Class* cls = AIBinder_Class_define(
            kWifiStaEventCbDesc, noopOnCreate, destroySharedCtx<StaEventCbCtx>, staEventCbOnTransact);
    return cls;
}

// ============================================================================
// WifiStaIface13Bridge (V1_3::IWifiStaIface -> SM-L705F AIDL IWifiStaIface)
// ============================================================================

class WifiStaIface13Bridge : public W13::IWifiStaIface {
public:
    explicit WifiStaIface13Bridge(AIBinder* binder)
        : mBinder(binder), mCbCtx(std::make_shared<StaEventCbCtx>()) {
        if (mBinder) {
            AIBinder_incStrong(mBinder);
            if (!AIBinder_associateClass(mBinder, wifiStaIfaceProxyClass())) {
                ALOGW("AIBinder_associateClass(%s) returned false", kWifiStaIfaceDesc);
            }
        }
        AIBinder_Class* cls = wifiStaEventCbClass();
        if (cls) {
            auto* holder = new std::shared_ptr<StaEventCbCtx>(mCbCtx);
            mCbBinder = AIBinder_new(cls, holder);
            if (mCbBinder) {
                AIBinder_markVintfStability(mCbBinder);
            } else {
                delete holder;
            }
        }
    }
    ~WifiStaIface13Bridge() override {
        if (mCbCtx) {
            std::lock_guard<std::mutex> lk(mCbCtx->lock);
            mCbCtx->cbs.clear();
        }
        if (mCbBinder) { AIBinder_decStrong(mCbBinder); mCbBinder = nullptr; }
        if (mBinder) { AIBinder_decStrong(mBinder); mBinder = nullptr; }
    }

    AIBinder* debugCbBinderForTest() const { return mCbBinder; }
    std::weak_ptr<StaEventCbCtx> debugCbCtxWeakForTest() const { return mCbCtx; }

    Return<void> getType(getType_cb _hidl_cb) override {
        _hidl_cb(okStatus(), W10::IfaceType::STA);
        return Void();
    }

    Return<void> getName(getName_cb _hidl_cb) override {
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (!mBinder || AIBinder_prepareTransaction(mBinder, &in) != STATUS_OK) {
            _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_WIFI_IFACE_INVALID), "");
            return Void();
        }
        binder_status_t st = AIBinder_transact(mBinder, STA_TX_GET_NAME, &in, &out, 0);
        AStatus* status = nullptr;
        std::string name;
        if (st == STATUS_OK && out && AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) {
            readStdString(out, &name);
        }
        W10::WifiStatus ws = aidlStatusToWifiStatus(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        _hidl_cb(ws, name);
        return Void();
    }

    Return<void> registerEventCallback(const sp<W10::IWifiStaIfaceEventCallback>& callback,
                                       registerEventCallback_cb _hidl_cb) override {
        if (!callback) { _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_INVALID_ARGS)); return Void(); }
        bool first = false;
        {
            std::lock_guard<std::mutex> lk(mCbCtx->lock);
            first = mCbCtx->cbs.empty();
            mCbCtx->cbs.push_back(callback);
        }
        if (first && mBinder && mCbBinder) {
            AParcel* in = nullptr; AParcel* out = nullptr;
            if (AIBinder_prepareTransaction(mBinder, &in) == STATUS_OK) {
                AParcel_writeStrongBinder(in, mCbBinder);
                AIBinder_transact(mBinder, STA_TX_REGISTER_EVENT_CALLBACK, &in, &out, 0);
                if (out) AParcel_delete(out);
            }
        }
        _hidl_cb(okStatus());
        return Void();
    }

    Return<void> getCapabilities(getCapabilities_cb _hidl_cb) override {
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (!mBinder || AIBinder_prepareTransaction(mBinder, &in) != STATUS_OK) {
            _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_WIFI_IFACE_INVALID), 0);
            return Void();
        }
        binder_status_t st = AIBinder_transact(mBinder, STA_TX_GET_FEATURE_SET, &in, &out, 0);
        AStatus* status = nullptr;
        int32_t caps = 0;
        if (st == STATUS_OK && out && AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) {
            AParcel_readInt32(out, &caps);
        }
        W10::WifiStatus ws = aidlStatusToWifiStatus(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        _hidl_cb(ws, static_cast<uint32_t>(caps));
        return Void();
    }

    Return<void> getApfPacketFilterCapabilities(getApfPacketFilterCapabilities_cb _hidl_cb) override {
        W10::StaApfPacketFilterCapabilities caps{};
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (!mBinder || AIBinder_prepareTransaction(mBinder, &in) != STATUS_OK) {
            _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_WIFI_IFACE_INVALID), caps);
            return Void();
        }
        binder_status_t st = AIBinder_transact(mBinder, STA_TX_GET_APF_CAPS, &in, &out, 0);
        AStatus* status = nullptr;
        if (st == STATUS_OK && out && AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) {
            int32_t nn = 0;
            if (AParcel_readInt32(out, &nn) == STATUS_OK && nn) readAidlApfCaps(out, &caps);
        }
        W10::WifiStatus ws = aidlStatusToWifiStatus(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        _hidl_cb(ws, caps);
        return Void();
    }

    Return<void> installApfPacketFilter(uint32_t /*cmdId*/, const hidl_vec<uint8_t>& program,
                                        installApfPacketFilter_cb _hidl_cb) override {
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (!mBinder || AIBinder_prepareTransaction(mBinder, &in) != STATUS_OK) {
            _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_WIFI_IFACE_INVALID));
            return Void();
        }
        AParcel_writeByteArray(in, reinterpret_cast<const int8_t*>(program.data()), static_cast<int32_t>(program.size()));
        binder_status_t st = AIBinder_transact(mBinder, STA_TX_INSTALL_APF, &in, &out, 0);
        AStatus* status = nullptr;
        if (st == STATUS_OK && out) AParcel_readStatusHeader(out, &status);
        W10::WifiStatus ws = aidlStatusToWifiStatus(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        _hidl_cb(ws);
        return Void();
    }

    Return<void> getBackgroundScanCapabilities(getBackgroundScanCapabilities_cb _hidl_cb) override {
        W10::StaBackgroundScanCapabilities caps{};
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (!mBinder || AIBinder_prepareTransaction(mBinder, &in) != STATUS_OK) {
            _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_NOT_SUPPORTED), caps);
            return Void();
        }
        binder_status_t st = AIBinder_transact(mBinder, STA_TX_GET_BGSCAN_CAPS, &in, &out, 0);
        AStatus* status = nullptr;
        if (st == STATUS_OK && out && AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) {
            int32_t nn = 0;
            if (AParcel_readInt32(out, &nn) == STATUS_OK && nn) readAidlBgScanCaps(out, &caps);
        }
        W10::WifiStatus ws = aidlStatusToWifiStatus(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        _hidl_cb(ws, caps);
        return Void();
    }

    Return<void> getValidFrequenciesForBand(W10::WifiBand band, getValidFrequenciesForBand_cb _hidl_cb) override {
        std::vector<uint32_t> freqs;
        if (band == W10::WifiBand::BAND_24GHZ || band == W10::WifiBand::BAND_24GHZ_5GHZ ||
            band == W10::WifiBand::BAND_24GHZ_5GHZ_WITH_DFS) {
            for (uint32_t f = 2412; f <= 2462; f += 5) freqs.push_back(f);
        }
        if (band == W10::WifiBand::BAND_5GHZ || band == W10::WifiBand::BAND_24GHZ_5GHZ ||
            band == W10::WifiBand::BAND_5GHZ_WITH_DFS || band == W10::WifiBand::BAND_24GHZ_5GHZ_WITH_DFS) {
            for (uint32_t f : {5180u, 5200u, 5220u, 5240u, 5745u, 5765u, 5785u, 5805u, 5825u}) freqs.push_back(f);
        }
        _hidl_cb(okStatus(), hidl_vec<uint32_t>(freqs));
        return Void();
    }

    Return<void> startBackgroundScan(uint32_t /*cmdId*/, const W10::StaBackgroundScanParameters& /*params*/,
                                     startBackgroundScan_cb _hidl_cb) override {
        _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_NOT_SUPPORTED));
        return Void();
    }
    Return<void> stopBackgroundScan(uint32_t cmdId, stopBackgroundScan_cb _hidl_cb) override {
        _hidl_cb(simpleInt32Tx(STA_TX_STOP_BGSCAN, static_cast<int32_t>(cmdId)));
        return Void();
    }
    Return<void> enableLinkLayerStatsCollection(bool /*debug*/, enableLinkLayerStatsCollection_cb _hidl_cb) override {
        /* getLinkLayerStats/_1_3 return ERROR_NOT_SUPPORTED; avoid enabling unused
         * scsc_wlan firmware stats polling that wastes Wi-Fi power when connected. */
        _hidl_cb(okStatus());
        return Void();
    }
    Return<void> disableLinkLayerStatsCollection(disableLinkLayerStatsCollection_cb _hidl_cb) override {
        _hidl_cb(okStatus());
        return Void();
    }
    Return<void> getLinkLayerStats(getLinkLayerStats_cb _hidl_cb) override {
        _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_NOT_SUPPORTED), {});
        return Void();
    }
    Return<void> getLinkLayerStats_1_3(getLinkLayerStats_1_3_cb _hidl_cb) override {
        _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_NOT_SUPPORTED), {});
        return Void();
    }
    Return<void> startRssiMonitoring(uint32_t cmdId, int32_t maxRssi, int32_t minRssi,
                                     startRssiMonitoring_cb _hidl_cb) override {
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (!mBinder || AIBinder_prepareTransaction(mBinder, &in) != STATUS_OK) {
            _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_WIFI_IFACE_INVALID));
            return Void();
        }
        AParcel_writeInt32(in, static_cast<int32_t>(cmdId));
        AParcel_writeInt32(in, maxRssi);
        AParcel_writeInt32(in, minRssi);
        binder_status_t st = AIBinder_transact(mBinder, STA_TX_START_RSSI_MONITOR, &in, &out, 0);
        AStatus* status = nullptr;
        if (st == STATUS_OK && out) AParcel_readStatusHeader(out, &status);
        W10::WifiStatus ws = aidlStatusToWifiStatus(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        _hidl_cb(ws);
        return Void();
    }
    Return<void> stopRssiMonitoring(uint32_t cmdId, stopRssiMonitoring_cb _hidl_cb) override {
        _hidl_cb(simpleInt32Tx(STA_TX_STOP_RSSI_MONITOR, static_cast<int32_t>(cmdId)));
        return Void();
    }
    Return<void> getRoamingCapabilities(getRoamingCapabilities_cb _hidl_cb) override {
        W10::StaRoamingCapabilities caps{};
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (!mBinder || AIBinder_prepareTransaction(mBinder, &in) != STATUS_OK) {
            _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_NOT_SUPPORTED), caps);
            return Void();
        }
        binder_status_t st = AIBinder_transact(mBinder, STA_TX_GET_ROAMING_CAPS, &in, &out, 0);
        AStatus* status = nullptr;
        if (st == STATUS_OK && out && AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) {
            int32_t nn = 0;
            if (AParcel_readInt32(out, &nn) == STATUS_OK && nn) readAidlRoamingCaps(out, &caps);
        }
        W10::WifiStatus ws = aidlStatusToWifiStatus(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        _hidl_cb(ws, caps);
        return Void();
    }
    Return<void> configureRoaming(const W10::StaRoamingConfig& /*config*/, configureRoaming_cb _hidl_cb) override {
        _hidl_cb(okStatus());
        return Void();
    }
    Return<void> setRoamingState(W10::StaRoamingState state, setRoamingState_cb _hidl_cb) override {
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (!mBinder || AIBinder_prepareTransaction(mBinder, &in) != STATUS_OK) {
            _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_WIFI_IFACE_INVALID));
            return Void();
        }
        AParcel_writeByte(in, static_cast<int8_t>(state));
        binder_status_t st = AIBinder_transact(mBinder, STA_TX_SET_ROAMING_STATE, &in, &out, 0);
        AStatus* status = nullptr;
        if (st == STATUS_OK && out) AParcel_readStatusHeader(out, &status);
        W10::WifiStatus ws = aidlStatusToWifiStatus(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        _hidl_cb(ws);
        return Void();
    }
    Return<void> enableNdOffload(bool enable, enableNdOffload_cb _hidl_cb) override {
        _hidl_cb(simpleBoolTx(STA_TX_ENABLE_ND_OFFLOAD, enable));
        return Void();
    }
    Return<void> startSendingKeepAlivePackets(uint32_t cmdId, const hidl_vec<uint8_t>& ipPacketData,
                                              uint16_t etherType, const hidl_array<uint8_t, 6>& srcAddress,
                                              const hidl_array<uint8_t, 6>& dstAddress, uint32_t periodInMs,
                                              startSendingKeepAlivePackets_cb _hidl_cb) override {
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (!mBinder || AIBinder_prepareTransaction(mBinder, &in) != STATUS_OK) {
            _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_WIFI_IFACE_INVALID));
            return Void();
        }
        AParcel_writeInt32(in, static_cast<int32_t>(cmdId));
        AParcel_writeByteArray(in, reinterpret_cast<const int8_t*>(ipPacketData.data()), static_cast<int32_t>(ipPacketData.size()));
        AParcel_writeChar(in, etherType);
        AParcel_writeByteArray(in, reinterpret_cast<const int8_t*>(srcAddress.data()), 6);
        AParcel_writeByteArray(in, reinterpret_cast<const int8_t*>(dstAddress.data()), 6);
        AParcel_writeInt32(in, static_cast<int32_t>(periodInMs));
        binder_status_t st = AIBinder_transact(mBinder, STA_TX_START_KEEPALIVE, &in, &out, 0);
        AStatus* status = nullptr;
        if (st == STATUS_OK && out) AParcel_readStatusHeader(out, &status);
        W10::WifiStatus ws = aidlStatusToWifiStatus(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        _hidl_cb(ws);
        return Void();
    }
    Return<void> stopSendingKeepAlivePackets(uint32_t cmdId, stopSendingKeepAlivePackets_cb _hidl_cb) override {
        _hidl_cb(simpleInt32Tx(STA_TX_STOP_KEEPALIVE, static_cast<int32_t>(cmdId)));
        return Void();
    }
    Return<void> setScanningMacOui(const hidl_array<uint8_t, 3>& /*oui*/, setScanningMacOui_cb _hidl_cb) override {
        _hidl_cb(okStatus());
        return Void();
    }
    Return<void> startDebugPacketFateMonitoring(startDebugPacketFateMonitoring_cb _hidl_cb) override {
        _hidl_cb(simpleVoidTx(STA_TX_START_DEBUG_FATE));
        return Void();
    }
    Return<void> getDebugTxPacketFates(getDebugTxPacketFates_cb _hidl_cb) override {
        _hidl_cb(okStatus(), {});
        return Void();
    }
    Return<void> getDebugRxPacketFates(getDebugRxPacketFates_cb _hidl_cb) override {
        _hidl_cb(okStatus(), {});
        return Void();
    }
    Return<void> readApfPacketFilterData(readApfPacketFilterData_cb _hidl_cb) override {
        std::vector<uint8_t> data;
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (!mBinder || AIBinder_prepareTransaction(mBinder, &in) != STATUS_OK) {
            _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_NOT_SUPPORTED), {});
            return Void();
        }
        binder_status_t st = AIBinder_transact(mBinder, STA_TX_READ_APF, &in, &out, 0);
        AStatus* status = nullptr;
        if (st == STATUS_OK && out && AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) {
            AParcel_readByteArray(out, &data, byteAlloc);
        }
        W10::WifiStatus ws = aidlStatusToWifiStatus(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        _hidl_cb(ws, hidl_vec<uint8_t>(data));
        return Void();
    }
    Return<void> setMacAddress(const hidl_array<uint8_t, 6>& mac, setMacAddress_cb _hidl_cb) override {
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (!mBinder || AIBinder_prepareTransaction(mBinder, &in) != STATUS_OK) {
            _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_WIFI_IFACE_INVALID));
            return Void();
        }
        AParcel_writeByteArray(in, reinterpret_cast<const int8_t*>(mac.data()), 6);
        binder_status_t st = AIBinder_transact(mBinder, STA_TX_SET_MAC_ADDRESS, &in, &out, 0);
        AStatus* status = nullptr;
        if (st == STATUS_OK && out) AParcel_readStatusHeader(out, &status);
        W10::WifiStatus ws = aidlStatusToWifiStatus(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        _hidl_cb(ws);
        return Void();
    }
    Return<void> getFactoryMacAddress(getFactoryMacAddress_cb _hidl_cb) override {
        hidl_array<uint8_t, 6> mac{};
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (!mBinder || AIBinder_prepareTransaction(mBinder, &in) != STATUS_OK) {
            _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_WIFI_IFACE_INVALID), mac);
            return Void();
        }
        binder_status_t st = AIBinder_transact(mBinder, STA_TX_GET_FACTORY_MAC, &in, &out, 0);
        AStatus* status = nullptr;
        if (st == STATUS_OK && out && AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) {
            std::vector<uint8_t> raw;
            if (AParcel_readByteArray(out, &raw, byteAlloc) == STATUS_OK && raw.size() >= 6) {
                std::memcpy(mac.data(), raw.data(), 6);
            }
        }
        W10::WifiStatus ws = aidlStatusToWifiStatus(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        _hidl_cb(ws, mac);
        return Void();
    }

private:
    W10::WifiStatus simpleVoidTx(uint32_t tx) {
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (!mBinder || AIBinder_prepareTransaction(mBinder, &in) != STATUS_OK)
            return errStatus(W10::WifiStatusCode::ERROR_WIFI_IFACE_INVALID);
        binder_status_t st = AIBinder_transact(mBinder, tx, &in, &out, 0);
        AStatus* status = nullptr;
        if (st == STATUS_OK && out) AParcel_readStatusHeader(out, &status);
        W10::WifiStatus ws = aidlStatusToWifiStatus(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        return ws;
    }
    W10::WifiStatus simpleBoolTx(uint32_t tx, bool val) {
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (!mBinder || AIBinder_prepareTransaction(mBinder, &in) != STATUS_OK)
            return errStatus(W10::WifiStatusCode::ERROR_WIFI_IFACE_INVALID);
        AParcel_writeBool(in, val);
        binder_status_t st = AIBinder_transact(mBinder, tx, &in, &out, 0);
        AStatus* status = nullptr;
        if (st == STATUS_OK && out) AParcel_readStatusHeader(out, &status);
        W10::WifiStatus ws = aidlStatusToWifiStatus(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        return ws;
    }
    W10::WifiStatus simpleInt32Tx(uint32_t tx, int32_t val) {
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (!mBinder || AIBinder_prepareTransaction(mBinder, &in) != STATUS_OK)
            return errStatus(W10::WifiStatusCode::ERROR_WIFI_IFACE_INVALID);
        AParcel_writeInt32(in, val);
        binder_status_t st = AIBinder_transact(mBinder, tx, &in, &out, 0);
        AStatus* status = nullptr;
        if (st == STATUS_OK && out) AParcel_readStatusHeader(out, &status);
        W10::WifiStatus ws = aidlStatusToWifiStatus(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        return ws;
    }

    AIBinder* mBinder = nullptr;
    AIBinder* mCbBinder = nullptr;
    std::shared_ptr<StaEventCbCtx> mCbCtx;
};

// ============================================================================
// WifiChip14Bridge (V1_4::IWifiChip -> SM-L705F AIDL IWifiChip)
// ============================================================================

class WifiChip14Bridge : public W14::IWifiChip {
public:
    explicit WifiChip14Bridge(AIBinder* binder)
        : mBinder(binder), mCbCtx(std::make_shared<ChipEventCbCtx>()) {
        if (mBinder) {
            AIBinder_incStrong(mBinder);
            if (!AIBinder_associateClass(mBinder, wifiChipProxyClass())) {
                ALOGW("AIBinder_associateClass(%s) returned false", kWifiChipDesc);
            }
        }
        AIBinder_Class* cls = wifiChipEventCbClass();
        if (cls) {
            auto* holder = new std::shared_ptr<ChipEventCbCtx>(mCbCtx);
            mCbBinder = AIBinder_new(cls, holder);
            if (mCbBinder) {
                AIBinder_markVintfStability(mCbBinder);
            } else {
                delete holder;
            }
        }
    }
    ~WifiChip14Bridge() override {
        if (mCbCtx) {
            std::lock_guard<std::mutex> lk(mCbCtx->lock);
            mCbCtx->cbs10.clear();
            mCbCtx->cbs12.clear();
            mCbCtx->cbs14.clear();
        }
        if (mCbBinder) { AIBinder_decStrong(mCbBinder); mCbBinder = nullptr; }
        if (mBinder) { AIBinder_decStrong(mBinder); mBinder = nullptr; }
    }

    AIBinder* debugCbBinderForTest() const { return mCbBinder; }
    std::weak_ptr<ChipEventCbCtx> debugCbCtxWeakForTest() const { return mCbCtx; }

    Return<void> getId(getId_cb _hidl_cb) override {
        int32_t id = 0;
        W10::WifiStatus ws = readInt32Tx(CHIP_TX_GET_ID, &id);
        _hidl_cb(ws, static_cast<uint32_t>(id));
        return Void();
    }

    Return<void> registerEventCallback(const sp<W10::IWifiChipEventCallback>& callback,
                                       registerEventCallback_cb _hidl_cb) override {
        if (!callback) { _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_INVALID_ARGS)); return Void(); }
        { std::lock_guard<std::mutex> lk(mCbCtx->lock); mCbCtx->cbs10.push_back(callback); }
        ensureChipCbRegistered();
        _hidl_cb(okStatus());
        return Void();
    }
    Return<void> registerEventCallback_1_2(const sp<W12::IWifiChipEventCallback>& callback,
                                           registerEventCallback_1_2_cb _hidl_cb) override {
        if (!callback) { _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_INVALID_ARGS)); return Void(); }
        { std::lock_guard<std::mutex> lk(mCbCtx->lock); mCbCtx->cbs12.push_back(callback); }
        ensureChipCbRegistered();
        _hidl_cb(okStatus());
        return Void();
    }
    Return<void> registerEventCallback_1_4(const sp<W14::IWifiChipEventCallback>& callback,
                                           registerEventCallback_1_4_cb _hidl_cb) override {
        if (!callback) { _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_INVALID_ARGS)); return Void(); }
        { std::lock_guard<std::mutex> lk(mCbCtx->lock); mCbCtx->cbs14.push_back(callback); }
        ensureChipCbRegistered();
        _hidl_cb(okStatus());
        return Void();
    }

    Return<void> getCapabilities(getCapabilities_cb _hidl_cb) override {
        int32_t caps = 0;
        W10::WifiStatus ws = readInt32Tx(CHIP_TX_GET_FEATURE_SET, &caps);
        _hidl_cb(ws, aidlChipFeatureSetToHidlCapabilities(caps));
        return Void();
    }
    Return<void> getCapabilities_1_3(getCapabilities_1_3_cb _hidl_cb) override {
        int32_t caps = 0;
        W10::WifiStatus ws = readInt32Tx(CHIP_TX_GET_FEATURE_SET, &caps);
        _hidl_cb(ws, aidlChipFeatureSetToHidlCapabilities(caps));
        return Void();
    }

    Return<void> getAvailableModes(getAvailableModes_cb _hidl_cb) override {
        std::vector<W10::IWifiChip::ChipMode> modes;
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (!mBinder || AIBinder_prepareTransaction(mBinder, &in) != STATUS_OK) {
            _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_WIFI_CHIP_INVALID), {});
            return Void();
        }
        binder_status_t st = AIBinder_transact(mBinder, CHIP_TX_GET_AVAILABLE_MODES, &in, &out, 0);
        AStatus* status = nullptr;
        if (st == STATUS_OK && out && AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) {
            int32_t count = 0;
            if (AParcel_readInt32(out, &count) == STATUS_OK && count > 0 && count <= 32) {
                modes.resize(static_cast<size_t>(count));
                for (int32_t i = 0; i < count; ++i) {
                    int32_t nn = 0;
                    if (AParcel_readInt32(out, &nn) == STATUS_OK && nn) {
                        readAidlChipMode(out, &modes[static_cast<size_t>(i)]);
                    }
                }
            }
        }
        W10::WifiStatus ws = aidlStatusToWifiStatus(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        _hidl_cb(ws, hidl_vec<W10::IWifiChip::ChipMode>(modes));
        return Void();
    }

    Return<void> configureChip(uint32_t modeId, configureChip_cb _hidl_cb) override {
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (!mBinder || AIBinder_prepareTransaction(mBinder, &in) != STATUS_OK) {
            _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_WIFI_CHIP_INVALID));
            return Void();
        }
        AParcel_writeInt32(in, static_cast<int32_t>(modeId));
        binder_status_t st = AIBinder_transact(mBinder, CHIP_TX_CONFIGURE_CHIP, &in, &out, 0);
        AStatus* status = nullptr;
        if (st == STATUS_OK && out) AParcel_readStatusHeader(out, &status);
        W10::WifiStatus ws = aidlStatusToWifiStatus(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        ALOGI("configureChip(%u) -> %d", modeId, static_cast<int>(ws.code));
        _hidl_cb(ws);
        return Void();
    }

    Return<void> getMode(getMode_cb _hidl_cb) override {
        int32_t mode = 0;
        W10::WifiStatus ws = readInt32Tx(CHIP_TX_GET_MODE, &mode);
        _hidl_cb(ws, static_cast<uint32_t>(mode));
        return Void();
    }

    Return<void> requestChipDebugInfo(requestChipDebugInfo_cb _hidl_cb) override {
        W10::IWifiChip::ChipDebugInfo info{};
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (!mBinder || AIBinder_prepareTransaction(mBinder, &in) != STATUS_OK) {
            _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_WIFI_CHIP_INVALID), info);
            return Void();
        }
        binder_status_t st = AIBinder_transact(mBinder, CHIP_TX_REQUEST_CHIP_DEBUG_INFO, &in, &out, 0);
        AStatus* status = nullptr;
        if (st == STATUS_OK && out && AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) {
            int32_t nn = 0;
            if (AParcel_readInt32(out, &nn) == STATUS_OK && nn) readAidlChipDebugInfo(out, &info);
        }
        W10::WifiStatus ws = aidlStatusToWifiStatus(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        _hidl_cb(ws, info);
        return Void();
    }

    Return<void> requestDriverDebugDump(requestDriverDebugDump_cb _hidl_cb) override {
        std::vector<uint8_t> data;
        W10::WifiStatus ws = readBytesTx(CHIP_TX_REQUEST_DRIVER_DEBUG_DUMP, &data);
        _hidl_cb(ws, hidl_vec<uint8_t>(data));
        return Void();
    }
    Return<void> requestFirmwareDebugDump(requestFirmwareDebugDump_cb _hidl_cb) override {
        std::vector<uint8_t> data;
        W10::WifiStatus ws = readBytesTx(CHIP_TX_REQUEST_FW_DEBUG_DUMP, &data);
        _hidl_cb(ws, hidl_vec<uint8_t>(data));
        return Void();
    }

    // STA interface management (core Wi-Fi connectivity!)
    Return<void> createStaIface(createStaIface_cb _hidl_cb) override {
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (!mBinder || AIBinder_prepareTransaction(mBinder, &in) != STATUS_OK) {
            _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_WIFI_CHIP_INVALID), nullptr);
            return Void();
        }
        binder_status_t st = AIBinder_transact(mBinder, CHIP_TX_CREATE_STA_IFACE, &in, &out, 0);
        AStatus* status = nullptr;
        sp<W10::IWifiStaIface> iface;
        if (st == STATUS_OK && out && AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) {
            AIBinder* ib = nullptr;
            if (AParcel_readStrongBinder(out, &ib) == STATUS_OK && ib) {
                iface = new WifiStaIface13Bridge(ib);
                AIBinder_decStrong(ib);
            }
        }
        W10::WifiStatus ws = aidlStatusToWifiStatus(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        ALOGI("createStaIface() -> %d (%p)", static_cast<int>(ws.code), iface.get());
        _hidl_cb(ws, iface);
        return Void();
    }

    Return<void> getStaIfaceNames(getStaIfaceNames_cb _hidl_cb) override {
        std::vector<std::string> names;
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (!mBinder || AIBinder_prepareTransaction(mBinder, &in) != STATUS_OK) {
            _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_WIFI_CHIP_INVALID), {});
            return Void();
        }
        binder_status_t st = AIBinder_transact(mBinder, CHIP_TX_GET_STA_IFACE_NAMES, &in, &out, 0);
        AStatus* status = nullptr;
        if (st == STATUS_OK && out && AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) {
            readStringVector(out, &names);
        }
        W10::WifiStatus ws = aidlStatusToWifiStatus(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        hidl_vec<hidl_string> outNames(names.size());
        for (size_t i = 0; i < names.size(); ++i) outNames[i] = names[i];
        _hidl_cb(ws, outNames);
        return Void();
    }

    Return<void> getStaIface(const hidl_string& ifname, getStaIface_cb _hidl_cb) override {
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (!mBinder || AIBinder_prepareTransaction(mBinder, &in) != STATUS_OK) {
            _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_WIFI_CHIP_INVALID), nullptr);
            return Void();
        }
        AParcel_writeString(in, ifname.c_str(), static_cast<int32_t>(ifname.size()));
        binder_status_t st = AIBinder_transact(mBinder, CHIP_TX_GET_STA_IFACE, &in, &out, 0);
        AStatus* status = nullptr;
        sp<W10::IWifiStaIface> iface;
        if (st == STATUS_OK && out && AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) {
            AIBinder* ib = nullptr;
            if (AParcel_readStrongBinder(out, &ib) == STATUS_OK && ib) {
                iface = new WifiStaIface13Bridge(ib);
                AIBinder_decStrong(ib);
            }
        }
        W10::WifiStatus ws = aidlStatusToWifiStatus(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        _hidl_cb(ws, iface);
        return Void();
    }

    Return<void> removeStaIface(const hidl_string& ifname, removeStaIface_cb _hidl_cb) override {
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (!mBinder || AIBinder_prepareTransaction(mBinder, &in) != STATUS_OK) {
            _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_WIFI_CHIP_INVALID));
            return Void();
        }
        AParcel_writeString(in, ifname.c_str(), static_cast<int32_t>(ifname.size()));
        binder_status_t st = AIBinder_transact(mBinder, CHIP_TX_REMOVE_STA_IFACE, &in, &out, 0);
        AStatus* status = nullptr;
        if (st == STATUS_OK && out) AParcel_readStatusHeader(out, &status);
        W10::WifiStatus ws = aidlStatusToWifiStatus(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        _hidl_cb(ws);
        return Void();
    }

    // Optional AP / P2P / NAN / RTT interfaces
    Return<void> createApIface(createApIface_cb _hidl_cb) override { _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_NOT_SUPPORTED), nullptr); return Void(); }
    Return<void> getApIfaceNames(getApIfaceNames_cb _hidl_cb) override { _hidl_cb(okStatus(), {}); return Void(); }
    Return<void> getApIface(const hidl_string&, getApIface_cb _hidl_cb) override { _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_NOT_SUPPORTED), nullptr); return Void(); }
    Return<void> removeApIface(const hidl_string&, removeApIface_cb _hidl_cb) override { _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_NOT_SUPPORTED)); return Void(); }
    Return<void> createNanIface(createNanIface_cb _hidl_cb) override { _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_NOT_SUPPORTED), nullptr); return Void(); }
    Return<void> getNanIfaceNames(getNanIfaceNames_cb _hidl_cb) override { _hidl_cb(okStatus(), {}); return Void(); }
    Return<void> getNanIface(const hidl_string&, getNanIface_cb _hidl_cb) override { _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_NOT_SUPPORTED), nullptr); return Void(); }
    Return<void> removeNanIface(const hidl_string&, removeNanIface_cb _hidl_cb) override { _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_NOT_SUPPORTED)); return Void(); }
    Return<void> createP2pIface(createP2pIface_cb _hidl_cb) override { _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_NOT_SUPPORTED), nullptr); return Void(); }
    Return<void> getP2pIfaceNames(getP2pIfaceNames_cb _hidl_cb) override { _hidl_cb(okStatus(), {}); return Void(); }
    Return<void> getP2pIface(const hidl_string&, getP2pIface_cb _hidl_cb) override { _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_NOT_SUPPORTED), nullptr); return Void(); }
    Return<void> removeP2pIface(const hidl_string&, removeP2pIface_cb _hidl_cb) override { _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_NOT_SUPPORTED)); return Void(); }
    Return<void> createRttController(const sp<W10::IWifiIface>&, createRttController_cb _hidl_cb) override { _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_NOT_SUPPORTED), nullptr); return Void(); }
    Return<void> createRttController_1_4(const sp<W10::IWifiIface>&, createRttController_1_4_cb _hidl_cb) override { _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_NOT_SUPPORTED), nullptr); return Void(); }

    Return<void> getDebugRingBuffersStatus(getDebugRingBuffersStatus_cb _hidl_cb) override { _hidl_cb(okStatus(), {}); return Void(); }
    Return<void> startLoggingToDebugRingBuffer(const hidl_string&, W10::WifiDebugRingBufferVerboseLevel, uint32_t, uint32_t, startLoggingToDebugRingBuffer_cb _hidl_cb) override { _hidl_cb(okStatus()); return Void(); }
    Return<void> forceDumpToDebugRingBuffer(const hidl_string& name, forceDumpToDebugRingBuffer_cb _hidl_cb) override {
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (mBinder && AIBinder_prepareTransaction(mBinder, &in) == STATUS_OK) {
            AParcel_writeString(in, name.c_str(), static_cast<int32_t>(name.size()));
            AIBinder_transact(mBinder, CHIP_TX_FORCE_DUMP_DEBUG_RING, &in, &out, 0);
            if (out) AParcel_delete(out);
        }
        _hidl_cb(okStatus());
        return Void();
    }
    Return<void> stopLoggingToDebugRingBuffer(stopLoggingToDebugRingBuffer_cb _hidl_cb) override {
        _hidl_cb(simpleVoidTx(CHIP_TX_STOP_LOGGING_DEBUG_RING));
        return Void();
    }
    Return<void> getDebugHostWakeReasonStats(getDebugHostWakeReasonStats_cb _hidl_cb) override { _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_NOT_SUPPORTED), {}); return Void(); }
    Return<void> enableDebugErrorAlerts(bool enable, enableDebugErrorAlerts_cb _hidl_cb) override {
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (!mBinder || AIBinder_prepareTransaction(mBinder, &in) != STATUS_OK) { _hidl_cb(okStatus()); return Void(); }
        AParcel_writeBool(in, enable);
        binder_status_t st = AIBinder_transact(mBinder, CHIP_TX_ENABLE_DEBUG_ERROR_ALERTS, &in, &out, 0);
        AStatus* status = nullptr;
        if (st == STATUS_OK && out) AParcel_readStatusHeader(out, &status);
        W10::WifiStatus ws = aidlStatusToWifiStatus(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        _hidl_cb(ws);
        return Void();
    }
    Return<void> selectTxPowerScenario(W11::IWifiChip::TxPowerScenario scenario, selectTxPowerScenario_cb _hidl_cb) override {
        _hidl_cb(simpleInt32Tx(CHIP_TX_SELECT_TX_POWER_SCENARIO, static_cast<int32_t>(scenario)));
        return Void();
    }
    Return<void> selectTxPowerScenario_1_2(W12::IWifiChip::TxPowerScenario scenario, selectTxPowerScenario_1_2_cb _hidl_cb) override {
        _hidl_cb(simpleInt32Tx(CHIP_TX_SELECT_TX_POWER_SCENARIO, static_cast<int32_t>(scenario)));
        return Void();
    }
    Return<void> resetTxPowerScenario(resetTxPowerScenario_cb _hidl_cb) override {
        _hidl_cb(simpleVoidTx(CHIP_TX_RESET_TX_POWER_SCENARIO));
        return Void();
    }
    Return<void> setLatencyMode(W13::IWifiChip::LatencyMode mode, setLatencyMode_cb _hidl_cb) override {
        _hidl_cb(simpleInt32Tx(CHIP_TX_SET_LATENCY_MODE, static_cast<int32_t>(mode)));
        return Void();
    }
    Return<void> flushRingBufferToFile(flushRingBufferToFile_cb _hidl_cb) override {
        _hidl_cb(simpleVoidTx(CHIP_TX_FLUSH_RING_BUFFER_TO_FILE));
        return Void();
    }

private:
    void ensureChipCbRegistered() {
        std::lock_guard<std::mutex> lk(mRegLock);
        if (mCbRegistered || !mBinder || !mCbBinder) return;
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (AIBinder_prepareTransaction(mBinder, &in) == STATUS_OK) {
            AParcel_writeStrongBinder(in, mCbBinder);
            if (AIBinder_transact(mBinder, CHIP_TX_REGISTER_EVENT_CALLBACK, &in, &out, 0) == STATUS_OK) {
                mCbRegistered = true;
            }
            if (out) AParcel_delete(out);
        }
    }

    W10::WifiStatus simpleVoidTx(uint32_t tx) {
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (!mBinder || AIBinder_prepareTransaction(mBinder, &in) != STATUS_OK)
            return errStatus(W10::WifiStatusCode::ERROR_WIFI_CHIP_INVALID);
        binder_status_t st = AIBinder_transact(mBinder, tx, &in, &out, 0);
        AStatus* status = nullptr;
        if (st == STATUS_OK && out) AParcel_readStatusHeader(out, &status);
        W10::WifiStatus ws = aidlStatusToWifiStatus(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        return ws;
    }
    W10::WifiStatus simpleInt32Tx(uint32_t tx, int32_t val) {
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (!mBinder || AIBinder_prepareTransaction(mBinder, &in) != STATUS_OK)
            return errStatus(W10::WifiStatusCode::ERROR_WIFI_CHIP_INVALID);
        AParcel_writeInt32(in, val);
        binder_status_t st = AIBinder_transact(mBinder, tx, &in, &out, 0);
        AStatus* status = nullptr;
        if (st == STATUS_OK && out) AParcel_readStatusHeader(out, &status);
        W10::WifiStatus ws = aidlStatusToWifiStatus(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        return ws;
    }
    W10::WifiStatus readInt32Tx(uint32_t tx, int32_t* val) {
        *val = 0;
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (!mBinder || AIBinder_prepareTransaction(mBinder, &in) != STATUS_OK)
            return errStatus(W10::WifiStatusCode::ERROR_WIFI_CHIP_INVALID);
        binder_status_t st = AIBinder_transact(mBinder, tx, &in, &out, 0);
        AStatus* status = nullptr;
        if (st == STATUS_OK && out && AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) {
            AParcel_readInt32(out, val);
        }
        W10::WifiStatus ws = aidlStatusToWifiStatus(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        return ws;
    }
    W10::WifiStatus readBytesTx(uint32_t tx, std::vector<uint8_t>* data) {
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (!mBinder || AIBinder_prepareTransaction(mBinder, &in) != STATUS_OK)
            return errStatus(W10::WifiStatusCode::ERROR_WIFI_CHIP_INVALID);
        binder_status_t st = AIBinder_transact(mBinder, tx, &in, &out, 0);
        AStatus* status = nullptr;
        if (st == STATUS_OK && out && AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) {
            AParcel_readByteArray(out, data, byteAlloc);
        }
        W10::WifiStatus ws = aidlStatusToWifiStatus(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        return ws;
    }

    AIBinder* mBinder = nullptr;
    AIBinder* mCbBinder = nullptr;
    std::shared_ptr<ChipEventCbCtx> mCbCtx;
    std::mutex mRegLock;
    bool mCbRegistered = false;
};

// ============================================================================
// Wifi14Bridge (V1_4::IWifi -> SM-L705F AIDL IWifi V3)
// ============================================================================

class Wifi14Bridge : public W14::IWifi {
public:
    Wifi14Bridge() : mCbCtx(std::make_shared<WifiEventCbCtx>()) {
        AIBinder_Class* cls = wifiEventCbClass();
        if (cls) {
            auto* holder = new std::shared_ptr<WifiEventCbCtx>(mCbCtx);
            mCbBinder = AIBinder_new(cls, holder);
            if (mCbBinder) {
                AIBinder_markVintfStability(mCbBinder);
            } else {
                delete holder;
            }
        }
    }
    ~Wifi14Bridge() override {
        if (mCbCtx) {
            std::lock_guard<std::mutex> lk(mCbCtx->lock);
            mCbCtx->cbs.clear();
        }
        if (mCbBinder) { AIBinder_decStrong(mCbBinder); mCbBinder = nullptr; }
        std::lock_guard<std::mutex> blk(mLock);
        if (mAidlBinder) { AIBinder_decStrong(mAidlBinder); mAidlBinder = nullptr; }
    }

    Return<void> registerEventCallback(const sp<W10::IWifiEventCallback>& callback,
                                       registerEventCallback_cb _hidl_cb) override {
        if (!callback) { _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_INVALID_ARGS)); return Void(); }
        bool first = false;
        {
            std::lock_guard<std::mutex> lk(mCbCtx->lock);
            first = mCbCtx->cbs.empty();
            mCbCtx->cbs.push_back(callback);
        }
        ScopedAIBinder b = getBackend();
        if (first && b && mCbBinder) {
            AParcel* in = nullptr; AParcel* out = nullptr;
            if (AIBinder_prepareTransaction(b.get(), &in) == STATUS_OK) {
                AParcel_writeStrongBinder(in, mCbBinder);
                AIBinder_transact(b.get(), WIFI_TX_REGISTER_EVENT_CALLBACK, &in, &out, 0);
                if (out) AParcel_delete(out);
            }
        }
        _hidl_cb(okStatus());
        return Void();
    }

    Return<bool> isStarted() override {
        ScopedAIBinder b = getBackend();
        if (!b) return false;
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (AIBinder_prepareTransaction(b.get(), &in) != STATUS_OK) return false;
        binder_status_t st = AIBinder_transact(b.get(), WIFI_TX_IS_STARTED, &in, &out, 0);
        bool started = false;
        AStatus* status = nullptr;
        if (st == STATUS_OK && out && AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) {
            AParcel_readBool(out, &started);
        }
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        return started;
    }

    Return<void> start(start_cb _hidl_cb) override {
        ScopedAIBinder b = getBackend();
        if (!b) { _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_NOT_AVAILABLE)); return Void(); }
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (AIBinder_prepareTransaction(b.get(), &in) != STATUS_OK) {
            _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_UNKNOWN)); return Void();
        }
        binder_status_t st = AIBinder_transact(b.get(), WIFI_TX_START, &in, &out, 0);
        AStatus* status = nullptr;
        if (st == STATUS_OK && out) AParcel_readStatusHeader(out, &status);
        W10::WifiStatus ws = aidlStatusToWifiStatus(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        ALOGI("IWifi::start() -> %d", static_cast<int>(ws.code));
        _hidl_cb(ws);
        return Void();
    }

    Return<void> stop(stop_cb _hidl_cb) override {
        ScopedAIBinder b = getBackend();
        if (!b) { _hidl_cb(okStatus()); return Void(); }
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (AIBinder_prepareTransaction(b.get(), &in) != STATUS_OK) {
            _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_UNKNOWN)); return Void();
        }
        binder_status_t st = AIBinder_transact(b.get(), WIFI_TX_STOP, &in, &out, 0);
        AStatus* status = nullptr;
        if (st == STATUS_OK && out) AParcel_readStatusHeader(out, &status);
        W10::WifiStatus ws = aidlStatusToWifiStatus(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        ALOGI("IWifi::stop() -> %d", static_cast<int>(ws.code));
        _hidl_cb(ws);
        return Void();
    }

    Return<void> getChipIds(getChipIds_cb _hidl_cb) override {
        ScopedAIBinder b = getBackend();
        if (!b) { _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_NOT_STARTED), {}); return Void(); }
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (AIBinder_prepareTransaction(b.get(), &in) != STATUS_OK) {
            _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_UNKNOWN), {}); return Void();
        }
        binder_status_t st = AIBinder_transact(b.get(), WIFI_TX_GET_CHIP_IDS, &in, &out, 0);
        AStatus* status = nullptr;
        std::vector<int32_t> ids;
        if (st == STATUS_OK && out && AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) {
            AParcel_readInt32Array(out, &ids, int32Alloc);
        }
        W10::WifiStatus ws = aidlStatusToWifiStatus(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        hidl_vec<uint32_t> outIds(ids.size());
        for (size_t i = 0; i < ids.size(); ++i) outIds[i] = static_cast<uint32_t>(ids[i]);
        _hidl_cb(ws, outIds);
        return Void();
    }

    Return<void> getChip(uint32_t chipId, getChip_cb _hidl_cb) override {
        ScopedAIBinder b = getBackend();
        if (!b) { _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_NOT_STARTED), nullptr); return Void(); }
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (AIBinder_prepareTransaction(b.get(), &in) != STATUS_OK) {
            _hidl_cb(errStatus(W10::WifiStatusCode::ERROR_UNKNOWN), nullptr); return Void();
        }
        AParcel_writeInt32(in, static_cast<int32_t>(chipId));
        binder_status_t st = AIBinder_transact(b.get(), WIFI_TX_GET_CHIP, &in, &out, 0);
        AStatus* status = nullptr;
        sp<W10::IWifiChip> chip;
        if (st == STATUS_OK && out && AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) {
            AIBinder* cb = nullptr;
            if (AParcel_readStrongBinder(out, &cb) == STATUS_OK && cb) {
                chip = new WifiChip14Bridge(cb);
                AIBinder_decStrong(cb);
            }
        }
        W10::WifiStatus ws = aidlStatusToWifiStatus(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        _hidl_cb(ws, chip);
        return Void();
    }

private:
    ScopedAIBinder getBackend() {
        std::lock_guard<std::mutex> lk(mLock);
        if (mAidlBinder && AIBinder_isAlive(mAidlBinder)) {
            AIBinder_incStrong(mAidlBinder);
            return ScopedAIBinder(mAidlBinder);
        }
        if (mAidlBinder) { AIBinder_decStrong(mAidlBinder); mAidlBinder = nullptr; }
        AIBinder* b = AServiceManager_getService(kWifiService);
        if (!b) b = AServiceManager_checkService(kWifiService);
        if (b) {
            if (!AIBinder_associateClass(b, wifiProxyClass())) {
                ALOGW("AIBinder_associateClass(%s) returned false", kWifiDesc);
            }
            mAidlBinder = b;
            AIBinder_incStrong(mAidlBinder);
            ALOGI("Connected to SM-L705F AIDL %s", kWifiService);
            return ScopedAIBinder(mAidlBinder);
        }
        return ScopedAIBinder();
    }

    std::mutex mLock;
    AIBinder* mAidlBinder = nullptr;
    AIBinder* mCbBinder = nullptr;
    std::shared_ptr<WifiEventCbCtx> mCbCtx;
};

static bool runSelfTest() {
    using fn_create = AParcel* (*)();
    auto createParcel = reinterpret_cast<fn_create>(dlsym(RTLD_DEFAULT, "AParcel_create"));
    if (!createParcel) { fprintf(stderr, "[FAIL] dlsym AParcel_create failed\n"); return false; }

    // 1. Verify ChipMode -> ChipConcurrencyCombination -> ChipConcurrencyCombinationLimit roundtrip
    AParcel* p = createParcel();
    int32_t sMode = AParcel_getDataPosition(p);
    AParcel_writeInt32(p, 0);
    AParcel_writeInt32(p, 0);  // mode id = 0
    AParcel_writeInt32(p, 1);  // 1 combination
    AParcel_writeInt32(p, 1);  // non_null
    int32_t sCombo = AParcel_getDataPosition(p);
    AParcel_writeInt32(p, 0);
    AParcel_writeInt32(p, 1);  // 1 limit
    AParcel_writeInt32(p, 1);  // non_null
    int32_t sLim = AParcel_getDataPosition(p);
    AParcel_writeInt32(p, 0);
    int32_t types[2] = {0 /*STA*/, 3 /*P2P in AIDL*/};
    AParcel_writeInt32Array(p, types, 2);
    AParcel_writeInt32(p, 1);  // maxIfaces
    finishParcelableWrite(p, sLim);
    finishParcelableWrite(p, sCombo);
    finishParcelableWrite(p, sMode);

    AParcel_setDataPosition(p, 0);
    W10::IWifiChip::ChipMode mode{};
    bool ok = readAidlChipMode(p, &mode) &&
              mode.id == 0 &&
              mode.availableCombinations.size() == 1 &&
              mode.availableCombinations[0].limits.size() == 1 &&
              mode.availableCombinations[0].limits[0].types.size() == 2 &&
              mode.availableCombinations[0].limits[0].types[0] == W10::IfaceType::STA &&
              mode.availableCombinations[0].limits[0].types[1] == W10::IfaceType::P2P &&
              mode.availableCombinations[0].limits[0].maxIfaces == 1;
    AParcel_delete(p);
    if (!ok) { fprintf(stderr, "[FAIL] ChipMode wire roundtrip failed\n"); return false; }

    // 2. Verify ChipDebugInfo
    p = createParcel();
    int32_t sDbg = AParcel_getDataPosition(p);
    AParcel_writeInt32(p, 0);
    AParcel_writeString(p, "scsc_wlan", 9);
    AParcel_writeString(p, "mx140_fw", 8);
    finishParcelableWrite(p, sDbg);
    AParcel_setDataPosition(p, 0);
    W10::IWifiChip::ChipDebugInfo dbg{};
    bool dbgOk = readAidlChipDebugInfo(p, &dbg) &&
                 dbg.driverDescription == "scsc_wlan" && dbg.firmwareDescription == "mx140_fw";
    AParcel_delete(p);
    if (!dbgOk) { fprintf(stderr, "[FAIL] ChipDebugInfo wire roundtrip failed\n"); return false; }

    // 3. Verify P1-1 AIDL FeatureSetMask (bits 0..5) -> HIDL ChipCapabilityMask (bits 8..13) shift
    if (aidlChipFeatureSetToHidlCapabilities(0x3f) != 0x3f00u ||
        aidlChipFeatureSetToHidlCapabilities(0x01) != 0x0100u ||
        aidlChipFeatureSetToHidlCapabilities(0xff) != 0x3f00u) {
        fprintf(stderr, "[FAIL] aidlChipFeatureSetToHidlCapabilities bit-shift check failed\n");
        return false;
    }

    // 4. Verify P0-1/P1-2 static AIBinder_Class singletons & P0-2 shared_ptr callback lifetime
    if (!wifiProxyClass() || !wifiChipProxyClass() || !wifiStaIfaceProxyClass() ||
        wifiChipProxyClass() != wifiChipProxyClass() ||
        wifiStaIfaceProxyClass() != wifiStaIfaceProxyClass()) {
        fprintf(stderr, "[FAIL] wifi proxy AIBinder_Class singleton check failed\n");
        return false;
    }
    {
        AIBinder* heldChipCb = nullptr;
        std::weak_ptr<ChipEventCbCtx> weakChipCtx;
        {
            sp<WifiChip14Bridge> chip = new WifiChip14Bridge(nullptr);
            heldChipCb = chip->debugCbBinderForTest();
            weakChipCtx = chip->debugCbCtxWeakForTest();
            if (!heldChipCb) { fprintf(stderr, "[FAIL] WifiChip14Bridge cb binder null\n"); return false; }
            AIBinder_incStrong(heldChipCb);
        }
        // Bridge is destroyed, but external binder ref keeps ChipEventCbCtx alive (zero UAF)
        if (weakChipCtx.expired()) { fprintf(stderr, "[FAIL] ChipEventCbCtx expired early (UAF!)\n"); return false; }
        AIBinder_decStrong(heldChipCb);
        if (!weakChipCtx.expired()) { fprintf(stderr, "[FAIL] ChipEventCbCtx leaked after decStrong!\n"); return false; }
    }
    {
        AIBinder* heldStaCb = nullptr;
        std::weak_ptr<StaEventCbCtx> weakStaCtx;
        {
            sp<WifiStaIface13Bridge> sta = new WifiStaIface13Bridge(nullptr);
            heldStaCb = sta->debugCbBinderForTest();
            weakStaCtx = sta->debugCbCtxWeakForTest();
            if (!heldStaCb) { fprintf(stderr, "[FAIL] WifiStaIface13Bridge cb binder null\n"); return false; }
            AIBinder_incStrong(heldStaCb);
        }
        if (weakStaCtx.expired()) { fprintf(stderr, "[FAIL] StaEventCbCtx expired early (UAF!)\n"); return false; }
        AIBinder_decStrong(heldStaCb);
        if (!weakStaCtx.expired()) { fprintf(stderr, "[FAIL] StaEventCbCtx leaked after decStrong!\n"); return false; }
    }
    // Repeated instantiations must reuse static AIBinder_Class* with zero collision
    for (int i = 0; i < 16; ++i) {
        sp<WifiChip14Bridge> c = new WifiChip14Bridge(nullptr);
        sp<WifiStaIface13Bridge> s = new WifiStaIface13Bridge(nullptr);
    }

    sp<Wifi14Bridge> svc = new Wifi14Bridge();
    printf("[PASS] oww251 wifi@1.4 -> AIDL IWifi V3 bridge instantiated (%p) + ChipMode/Caps(<<8)/CbLifetime/Class OK\n",
           svc.get());
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--self-test") == 0) {
        return runSelfTest() ? 0 : 1;
    }

    ALOGI("Starting OWW251 HIDL wifi@1.4 -> SM-L705F AIDL IWifi V3 bridge");
    ABinderProcess_setThreadPoolMaxThreadCount(4);
    ABinderProcess_startThreadPool();
    android::hardware::configureRpcThreadpool(4, true);

    sp<Wifi14Bridge> service = new Wifi14Bridge();
    android::status_t status = service->registerAsService("default");
    if (status != android::OK) {
        ALOGE("Failed to register android.hardware.wifi@1.4::IWifi/default: %d", status);
        return 1;
    }
    ALOGI("Registered android.hardware.wifi@1.4::IWifi/default");
    android::hardware::joinRpcThreadpool();
    return 0;
}
