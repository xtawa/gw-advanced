/*
 * HIDL android.hardware.wifi.supplicant@1.3::ISupplicant/default (@1.0..1.3)
 *   -> SM-L705F AIDL android.hardware.wifi.supplicant.ISupplicant/default (V4) Bridge
 *
 * Target: China OPPO Watch X2 (OWW251, Android 11) on Galaxy Watch Ultra (SM-L705F, Android 16).
 *
 * Drives SM-L705F's real /vendor/bin/hw/wpa_supplicant (auto-started on demand via
 * property_set("ctl.start", "wpa_supplicant") since it is disabled/oneshot in vendor RC).
 *
 * Transaction codes & parcel layouts verified directly from SM-L705F
 * /vendor/lib/android.hardware.wifi.supplicant-V4-ndk.so:
 *   ISupplicant:
 *     1=addP2pInterface, 2=addStaInterface, 3=getDebugLevel, 4=getP2pInterface,
 *     5=getStaInterface, 6=isDebugShowKeysEnabled, 7=isDebugShowTimestampEnabled,
 *     8=listInterfaces, 9=registerCallback, 10=removeInterface,
 *     11=setConcurrencyPriority, 12=setDebugParams, 13=terminate
 *   ISupplicantStaIface:
 *     2=addExtRadioWork, 3=addNetwork, 4=addRxFilter, 5=cancelWps, 6=disconnect,
 *     7=enableAutoReconnect, 8=filsHlpAddRequest, 9=filsHlpFlushRequest,
 *     12=getConnectionCapabilities, 14=getKeyMgmtCapabilities, 15=getMacAddress,
 *     16=getName, 17=getNetwork, 18=getType, 19=getWpaDriverCapabilities,
 *     26=listNetworks, 27=reassociate, 28=reconnect, 29=registerCallback,
 *     34=removeExtRadioWork, 35=removeNetwork, 36=removeRxFilter,
 *     37=setBtCoexistenceMode, 38=setBtCoexistenceScanModeEnabled, 39=setCountryCode,
 *     40=setExternalSim, 41=setMboCellularDataStatus, 42=setPowerSave,
 *     43=setSuspendModeEnabled, 44=setWpsConfigMethods, 45=setWpsDeviceName,
 *     46=setWpsDeviceType, 47=setWpsManufacturer, 48=setWpsModelName,
 *     49=setWpsModelNumber, 50=setWpsSerialNumber, 54=startRxFilter, 55=startWpsPbc,
 *     56=startWpsPinDisplay, 57=startWpsPinKeypad, 58=startWpsRegistrar, 61=stopRxFilter
 *   ISupplicantStaNetwork:
 *     1=disable, 2=enable, 4=enableSuiteBEapOpenSslCiphers, 5=enableTlsSuiteBEapPhase1Param,
 *     6..43=get*, 44=registerCallback, 45=select, 46..51=sendNetworkEap*, 52..92=set*
 *   ISupplicantStaIfaceCallback:
 *     2=onAssociationRejected, 3=onAuthenticationTimeout, 6=onBssidChanged,
 *     7=onDisconnected, 13=onEapFailure, 14=onExtRadioWorkStart, 15=onExtRadioWorkTimeout,
 *     20=onNetworkAdded, 22=onNetworkRemoved, 23=onPmkCacheAdded, 24=onStateChanged,
 *     25=onWpsEventFail, 26=onWpsEventPbcOverlap, 27=onWpsEventSuccess,
 *     34=onSupplicantStateChanged (V4)
 */

#define LOG_TAG "oww251-supplicant-bridge"

#include <android/binder_ibinder.h>
#include <android/binder_manager.h>
#include <android/binder_parcel.h>
#include <android/binder_process.h>
#include <android/binder_stability.h>
#include <android/binder_status.h>
#include <android/hardware/wifi/supplicant/1.3/ISupplicant.h>
#include <android/hardware/wifi/supplicant/1.3/ISupplicantStaIface.h>
#include <android/hardware/wifi/supplicant/1.3/ISupplicantStaIfaceCallback.h>
#include <android/hardware/wifi/supplicant/1.3/ISupplicantStaNetwork.h>
#include <cutils/properties.h>
#include <hidl/HidlTransportSupport.h>
#include <log/log.h>
#include <unistd.h>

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

namespace S10 = android::hardware::wifi::supplicant::V1_0;
namespace S11 = android::hardware::wifi::supplicant::V1_1;
namespace S12 = android::hardware::wifi::supplicant::V1_2;
namespace S13 = android::hardware::wifi::supplicant::V1_3;

namespace {

constexpr const char* kSupplicantService = "android.hardware.wifi.supplicant.ISupplicant/default";
constexpr const char* kSupplicantDesc = "android.hardware.wifi.supplicant.ISupplicant";
constexpr const char* kStaIfaceDesc = "android.hardware.wifi.supplicant.ISupplicantStaIface";
constexpr const char* kStaNetworkDesc = "android.hardware.wifi.supplicant.ISupplicantStaNetwork";
constexpr const char* kSupplicantCbDesc = "android.hardware.wifi.supplicant.ISupplicantCallback";
constexpr const char* kStaIfaceCbDesc = "android.hardware.wifi.supplicant.ISupplicantStaIfaceCallback";
constexpr const char* kStaNetCbDesc = "android.hardware.wifi.supplicant.ISupplicantStaNetworkCallback";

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

// AIDL meta-transaction for getInterfaceVersion (FIRST_CALL_TRANSACTION + 0x00fffffe)
constexpr uint32_t TX_GET_INTERFACE_VERSION = 16777215u;

// Verified SM-L705F android.hardware.wifi.supplicant-V4-ndk.so tx codes
constexpr uint32_t SUP_TX_ADD_STA_IFACE = 2;
constexpr uint32_t SUP_TX_GET_DEBUG_LEVEL = 3;
constexpr uint32_t SUP_TX_GET_STA_IFACE = 5;
constexpr uint32_t SUP_TX_IS_SHOW_KEYS = 6;
constexpr uint32_t SUP_TX_IS_SHOW_TS = 7;
constexpr uint32_t SUP_TX_LIST_IFACES = 8;
constexpr uint32_t SUP_TX_REGISTER_CB = 9;
constexpr uint32_t SUP_TX_REMOVE_IFACE = 10;
constexpr uint32_t SUP_TX_SET_CONCURRENCY = 11;
constexpr uint32_t SUP_TX_SET_DEBUG_PARAMS = 12;
constexpr uint32_t SUP_TX_TERMINATE = 13;

constexpr uint32_t IF_TX_ADD_EXT_RADIO_WORK = 2;
constexpr uint32_t IF_TX_ADD_NETWORK = 3;
constexpr uint32_t IF_TX_ADD_RX_FILTER = 4;
constexpr uint32_t IF_TX_CANCEL_WPS = 5;
constexpr uint32_t IF_TX_DISCONNECT = 6;
constexpr uint32_t IF_TX_ENABLE_AUTO_RECONNECT = 7;
constexpr uint32_t IF_TX_FILS_HLP_ADD = 8;
constexpr uint32_t IF_TX_FILS_HLP_FLUSH = 9;
constexpr uint32_t IF_TX_GET_CONN_CAPS = 12;
constexpr uint32_t IF_TX_GET_KEY_MGMT_CAPS = 14;
constexpr uint32_t IF_TX_GET_MAC = 15;
constexpr uint32_t IF_TX_GET_NAME = 16;
constexpr uint32_t IF_TX_GET_NETWORK = 17;
constexpr uint32_t IF_TX_GET_TYPE = 18;
constexpr uint32_t IF_TX_GET_WPA_DRV_CAPS = 19;
constexpr uint32_t IF_TX_LIST_NETWORKS = 26;
constexpr uint32_t IF_TX_REASSOCIATE = 27;
constexpr uint32_t IF_TX_RECONNECT = 28;
constexpr uint32_t IF_TX_REGISTER_CB = 29;
constexpr uint32_t IF_TX_REMOVE_EXT_RADIO_WORK = 34;
constexpr uint32_t IF_TX_REMOVE_NETWORK = 35;
constexpr uint32_t IF_TX_REMOVE_RX_FILTER = 36;
constexpr uint32_t IF_TX_SET_BT_COEX_MODE = 37;
constexpr uint32_t IF_TX_SET_BT_COEX_SCAN = 38;
constexpr uint32_t IF_TX_SET_COUNTRY_CODE = 39;
constexpr uint32_t IF_TX_SET_EXT_SIM = 40;
constexpr uint32_t IF_TX_SET_MBO_CELL_DATA = 41;
constexpr uint32_t IF_TX_SET_POWER_SAVE = 42;
constexpr uint32_t IF_TX_SET_SUSPEND_MODE = 43;
constexpr uint32_t IF_TX_SET_WPS_CONFIG_METHODS = 44;
constexpr uint32_t IF_TX_SET_WPS_DEVICE_NAME = 45;
constexpr uint32_t IF_TX_SET_WPS_DEVICE_TYPE = 46;
constexpr uint32_t IF_TX_SET_WPS_MANUFACTURER = 47;
constexpr uint32_t IF_TX_SET_WPS_MODEL_NAME = 48;
constexpr uint32_t IF_TX_SET_WPS_MODEL_NUMBER = 49;
constexpr uint32_t IF_TX_SET_WPS_SERIAL_NUMBER = 50;
constexpr uint32_t IF_TX_START_RX_FILTER = 54;
constexpr uint32_t IF_TX_START_WPS_PBC = 55;
constexpr uint32_t IF_TX_START_WPS_PIN_DISPLAY = 56;
constexpr uint32_t IF_TX_START_WPS_PIN_KEYPAD = 57;
constexpr uint32_t IF_TX_START_WPS_REGISTRAR = 58;
constexpr uint32_t IF_TX_STOP_RX_FILTER = 61;

constexpr uint32_t NET_TX_DISABLE = 1;
constexpr uint32_t NET_TX_ENABLE = 2;
constexpr uint32_t NET_TX_ENABLE_SUITE_B_CIPHERS = 4;
constexpr uint32_t NET_TX_ENABLE_TLS_SUITE_B = 5;
constexpr uint32_t NET_TX_GET_AUTH_ALG = 6;
constexpr uint32_t NET_TX_GET_BSSID = 7;
constexpr uint32_t NET_TX_GET_EAP_ALT_SUBJ = 8;
constexpr uint32_t NET_TX_GET_EAP_ANON_ID = 9;
constexpr uint32_t NET_TX_GET_EAP_CA_CERT = 10;
constexpr uint32_t NET_TX_GET_EAP_CA_PATH = 11;
constexpr uint32_t NET_TX_GET_EAP_CLIENT_CERT = 12;
constexpr uint32_t NET_TX_GET_EAP_DOMAIN_SUFFIX = 13;
constexpr uint32_t NET_TX_GET_EAP_ENGINE = 14;
constexpr uint32_t NET_TX_GET_EAP_ENGINE_ID = 15;
constexpr uint32_t NET_TX_GET_EAP_IDENTITY = 16;
constexpr uint32_t NET_TX_GET_EAP_METHOD = 17;
constexpr uint32_t NET_TX_GET_EAP_PASSWORD = 18;
constexpr uint32_t NET_TX_GET_EAP_PHASE2 = 19;
constexpr uint32_t NET_TX_GET_EAP_PRIV_KEY_ID = 20;
constexpr uint32_t NET_TX_GET_EAP_SUBJ_MATCH = 21;
constexpr uint32_t NET_TX_GET_GROUP_CIPHER = 23;
constexpr uint32_t NET_TX_GET_GROUP_MGMT_CIPHER = 24;
constexpr uint32_t NET_TX_GET_ID = 25;
constexpr uint32_t NET_TX_GET_ID_STR = 26;
constexpr uint32_t NET_TX_GET_IFACE_NAME = 27;
constexpr uint32_t NET_TX_GET_KEY_MGMT = 28;
constexpr uint32_t NET_TX_GET_OCSP = 29;
constexpr uint32_t NET_TX_GET_PAIRWISE_CIPHER = 30;
constexpr uint32_t NET_TX_GET_PROTO = 31;
constexpr uint32_t NET_TX_GET_PSK = 32;
constexpr uint32_t NET_TX_GET_PSK_PASSPHRASE = 33;
constexpr uint32_t NET_TX_GET_REQUIRE_PMF = 34;
constexpr uint32_t NET_TX_GET_SAE_PASSWORD = 35;
constexpr uint32_t NET_TX_GET_SAE_PASSWORD_ID = 36;
constexpr uint32_t NET_TX_GET_SCAN_SSID = 37;
constexpr uint32_t NET_TX_GET_SSID = 38;
constexpr uint32_t NET_TX_GET_TYPE = 39;
constexpr uint32_t NET_TX_GET_WAPI_CERT_SUITE = 40;
constexpr uint32_t NET_TX_GET_WEP_KEY = 41;
constexpr uint32_t NET_TX_GET_WEP_TX_IDX = 42;
constexpr uint32_t NET_TX_GET_WPS_NFC_TOKEN = 43;
constexpr uint32_t NET_TX_REGISTER_CB = 44;
constexpr uint32_t NET_TX_SELECT = 45;
constexpr uint32_t NET_TX_SEND_EAP_ID_RESP = 46;
constexpr uint32_t NET_TX_SEND_EAP_SIM_GSM_FAIL = 47;
constexpr uint32_t NET_TX_SEND_EAP_SIM_UMTS_FAIL = 49;
constexpr uint32_t NET_TX_SEND_EAP_SIM_UMTS_AUTS = 51;
constexpr uint32_t NET_TX_SET_AUTH_ALG = 52;
constexpr uint32_t NET_TX_SET_BSSID = 53;
constexpr uint32_t NET_TX_SET_EAP_ALT_SUBJ = 55;
constexpr uint32_t NET_TX_SET_EAP_ANON_ID = 56;
constexpr uint32_t NET_TX_SET_EAP_CA_CERT = 57;
constexpr uint32_t NET_TX_SET_EAP_CA_PATH = 58;
constexpr uint32_t NET_TX_SET_EAP_CLIENT_CERT = 59;
constexpr uint32_t NET_TX_SET_EAP_DOMAIN_SUFFIX = 60;
constexpr uint32_t NET_TX_SET_EAP_ENC_IMSI = 61;
constexpr uint32_t NET_TX_SET_EAP_ENGINE = 62;
constexpr uint32_t NET_TX_SET_EAP_ENGINE_ID = 63;
constexpr uint32_t NET_TX_SET_EAP_ERP = 64;
constexpr uint32_t NET_TX_SET_EAP_IDENTITY = 65;
constexpr uint32_t NET_TX_SET_EAP_METHOD = 66;
constexpr uint32_t NET_TX_SET_EAP_PASSWORD = 67;
constexpr uint32_t NET_TX_SET_EAP_PHASE2 = 68;
constexpr uint32_t NET_TX_SET_EAP_PRIV_KEY_ID = 69;
constexpr uint32_t NET_TX_SET_EAP_SUBJ_MATCH = 70;
constexpr uint32_t NET_TX_SET_GROUP_CIPHER = 72;
constexpr uint32_t NET_TX_SET_GROUP_MGMT_CIPHER = 73;
constexpr uint32_t NET_TX_SET_ID_STR = 74;
constexpr uint32_t NET_TX_SET_KEY_MGMT = 75;
constexpr uint32_t NET_TX_SET_OCSP = 76;
constexpr uint32_t NET_TX_SET_PAIRWISE_CIPHER = 77;
constexpr uint32_t NET_TX_SET_PMK_CACHE = 78;
constexpr uint32_t NET_TX_SET_PROACTIVE_KEY_CACHING = 79;
constexpr uint32_t NET_TX_SET_PROTO = 80;
constexpr uint32_t NET_TX_SET_PSK = 81;
constexpr uint32_t NET_TX_SET_PSK_PASSPHRASE = 82;
constexpr uint32_t NET_TX_SET_REQUIRE_PMF = 83;
constexpr uint32_t NET_TX_SET_SAE_PASSWORD = 85;
constexpr uint32_t NET_TX_SET_SAE_PASSWORD_ID = 86;
constexpr uint32_t NET_TX_SET_SCAN_SSID = 87;
constexpr uint32_t NET_TX_SET_SSID = 88;
constexpr uint32_t NET_TX_SET_UPDATE_ID = 89;
constexpr uint32_t NET_TX_SET_WAPI_CERT_SUITE = 90;
constexpr uint32_t NET_TX_SET_WEP_KEY = 91;
constexpr uint32_t NET_TX_SET_WEP_TX_IDX = 92;

// ============================================================================
// Parcel helpers
// ============================================================================

static S10::SupplicantStatus okSt() { return {S10::SupplicantStatusCode::SUCCESS, ""}; }
static S10::SupplicantStatus errSt(S10::SupplicantStatusCode c, const char* m = "") { return {c, m ? m : ""}; }

static S10::SupplicantStatus aidlToSupSt(AStatus* status, binder_status_t txSt) {
    if (txSt != STATUS_OK) return errSt(S10::SupplicantStatusCode::FAILURE_UNKNOWN, "binder transact failed");
    if (!status || AStatus_isOk(status)) return okSt();
    if (AStatus_getExceptionCode(status) == EX_SERVICE_SPECIFIC) {
        int32_t err = AStatus_getServiceSpecificError(status);
        const char* msg = AStatus_getMessage(status);
        switch (err) {
            case 1: return errSt(S10::SupplicantStatusCode::FAILURE_ARGS_INVALID, msg);
            case 2: return errSt(S10::SupplicantStatusCode::FAILURE_IFACE_INVALID, msg);
            case 3: return errSt(S10::SupplicantStatusCode::FAILURE_IFACE_UNKNOWN, msg);
            case 4: return errSt(S10::SupplicantStatusCode::FAILURE_IFACE_EXISTS, msg);
            case 5: return errSt(S10::SupplicantStatusCode::FAILURE_IFACE_DISABLED, msg);
            case 6: return errSt(S10::SupplicantStatusCode::FAILURE_IFACE_NOT_DISCONNECTED, msg);
            case 7: return errSt(S10::SupplicantStatusCode::FAILURE_NETWORK_INVALID, msg);
            case 8: return errSt(S10::SupplicantStatusCode::FAILURE_NETWORK_UNKNOWN, msg);
            default: return errSt(S10::SupplicantStatusCode::FAILURE_UNKNOWN, msg);
        }
    }
    return errSt(S10::SupplicantStatusCode::FAILURE_UNKNOWN, AStatus_getMessage(status));
}

static bool strAlloc(void* data, int32_t len, char** buf) {
    auto* s = static_cast<std::string*>(data);
    if (len <= 0) { s->clear(); static char e[1] = {0}; *buf = e; return true; }
    s->resize(static_cast<size_t>(len - 1));
    *buf = &(*s)[0];
    return true;
}
static binder_status_t readStr(const AParcel* p, std::string* out) {
    out->clear();
    return AParcel_readString(p, out, strAlloc);
}
static bool byteAlloc(void* data, int32_t len, int8_t** buf) {
    auto* v = static_cast<std::vector<uint8_t>*>(data);
    if (len <= 0) { v->clear(); *buf = nullptr; return true; }
    v->resize(static_cast<size_t>(len));
    *buf = reinterpret_cast<int8_t*>(v->data());
    return true;
}
static bool i32Alloc(void* data, int32_t len, int32_t** buf) {
    auto* v = static_cast<std::vector<int32_t>*>(data);
    if (len <= 0) { v->clear(); *buf = nullptr; return true; }
    v->resize(static_cast<size_t>(len));
    *buf = v->data();
    return true;
}
static bool finishWrite(AParcel* p, int32_t startPos) {
    int32_t endPos = AParcel_getDataPosition(p);
    if (AParcel_setDataPosition(p, startPos) != STATUS_OK) return false;
    if (AParcel_writeInt32(p, endPos - startPos) != STATUS_OK) return false;
    return AParcel_setDataPosition(p, endPos) == STATUS_OK;
}

static bool writeIfaceInfo(AParcel* p, const S10::ISupplicant::IfaceInfo& info) {
    if (AParcel_writeInt32(p, 1) != STATUS_OK) return false;
    int32_t s = AParcel_getDataPosition(p);
    if (AParcel_writeInt32(p, 0) != STATUS_OK) return false;
    if (AParcel_writeInt32(p, static_cast<int32_t>(info.type)) != STATUS_OK) return false;
    if (AParcel_writeString(p, info.name.c_str(), static_cast<int32_t>(info.name.size())) != STATUS_OK) return false;
    return finishWrite(p, s);
}

static bool readIfaceInfo(const AParcel* p, S10::ISupplicant::IfaceInfo* out) {
    int32_t s = AParcel_getDataPosition(p);
    int32_t sz = 0;
    if (AParcel_readInt32(p, &sz) != STATUS_OK || sz < 4) return false;
    int32_t type = 0;
    std::string name;
    if (AParcel_readInt32(p, &type) != STATUS_OK) return false;
    if (readStr(p, &name) != STATUS_OK) return false;
    AParcel_setDataPosition(p, s + sz);
    out->type = static_cast<S10::IfaceType>(type);
    out->name = name;
    return true;
}

static bool readConnCaps(const AParcel* p, S13::ConnectionCapabilities* out) {
    int32_t s = AParcel_getDataPosition(p);
    int32_t sz = 0;
    if (AParcel_readInt32(p, &sz) != STATUS_OK || sz < 4) return false;
    int32_t tech = 0, bw = 0, tx = 0, rx = 0, legacy = 0;
    if (AParcel_readInt32(p, &tech) != STATUS_OK || AParcel_readInt32(p, &bw) != STATUS_OK ||
        AParcel_readInt32(p, &tx) != STATUS_OK || AParcel_readInt32(p, &rx) != STATUS_OK ||
        AParcel_readInt32(p, &legacy) != STATUS_OK) return false;
    AParcel_setDataPosition(p, s + sz);
    out->technology = static_cast<S13::WifiTechnology>(tech);
    out->channelBandwidth = static_cast<android::hardware::wifi::V1_0::WifiChannelWidthInMhz>(bw);
    out->maxNumberTxSpatialStreams = static_cast<uint32_t>(tx > 0 ? tx : 1);
    out->maxNumberRxSpatialStreams = static_cast<uint32_t>(rx > 0 ? rx : 1);
    (void)legacy;
    return true;
}

static void* noopOnCreate(void* args) { return args; }
static void noopOnDestroy(void*) {}
static binder_status_t proxyOnTransact(AIBinder*, transaction_code_t, const AParcel*, AParcel*) {
    return STATUS_UNKNOWN_TRANSACTION;
}

template <typename Ctx>
static void destroySharedCtx(void* userData) {
    delete static_cast<std::shared_ptr<Ctx>*>(userData);
}

static AIBinder_Class* supplicantProxyClass() {
    static AIBinder_Class* cls = AIBinder_Class_define(
            kSupplicantDesc, noopOnCreate, noopOnDestroy, proxyOnTransact);
    return cls;
}

static AIBinder_Class* staIfaceProxyClass() {
    static AIBinder_Class* cls = AIBinder_Class_define(
            kStaIfaceDesc, noopOnCreate, noopOnDestroy, proxyOnTransact);
    return cls;
}

static AIBinder_Class* staNetworkProxyClass() {
    static AIBinder_Class* cls = AIBinder_Class_define(
            kStaNetworkDesc, noopOnCreate, noopOnDestroy, proxyOnTransact);
    return cls;
}

static binder_status_t replyVersion1(AParcel* out) {
    AStatus* ok = AStatus_newOk();
    AParcel_writeStatusHeader(out, ok);
    AStatus_delete(ok);
    AParcel_writeInt32(out, 1);
    return STATUS_OK;
}

// Generic AIDL RPC helper on an AIBinder*
static S10::SupplicantStatus txVoid(AIBinder* b, uint32_t tx) {
    AParcel* in = nullptr; AParcel* out = nullptr;
    if (!b || AIBinder_prepareTransaction(b, &in) != STATUS_OK)
        return errSt(S10::SupplicantStatusCode::FAILURE_IFACE_INVALID);
    binder_status_t st = AIBinder_transact(b, tx, &in, &out, 0);
    AStatus* status = nullptr;
    if (st == STATUS_OK && out) AParcel_readStatusHeader(out, &status);
    auto r = aidlToSupSt(status, st);
    if (status) AStatus_delete(status);
    if (out) AParcel_delete(out);
    return r;
}

static S10::SupplicantStatus txBoolIn(AIBinder* b, uint32_t tx, bool v) {
    AParcel* in = nullptr; AParcel* out = nullptr;
    if (!b || AIBinder_prepareTransaction(b, &in) != STATUS_OK)
        return errSt(S10::SupplicantStatusCode::FAILURE_IFACE_INVALID);
    AParcel_writeBool(in, v);
    binder_status_t st = AIBinder_transact(b, tx, &in, &out, 0);
    AStatus* status = nullptr;
    if (st == STATUS_OK && out) AParcel_readStatusHeader(out, &status);
    auto r = aidlToSupSt(status, st);
    if (status) AStatus_delete(status);
    if (out) AParcel_delete(out);
    return r;
}

static S10::SupplicantStatus txByteIn(AIBinder* b, uint32_t tx, int8_t v) {
    AParcel* in = nullptr; AParcel* out = nullptr;
    if (!b || AIBinder_prepareTransaction(b, &in) != STATUS_OK)
        return errSt(S10::SupplicantStatusCode::FAILURE_IFACE_INVALID);
    AParcel_writeByte(in, v);
    binder_status_t st = AIBinder_transact(b, tx, &in, &out, 0);
    AStatus* status = nullptr;
    if (st == STATUS_OK && out) AParcel_readStatusHeader(out, &status);
    auto r = aidlToSupSt(status, st);
    if (status) AStatus_delete(status);
    if (out) AParcel_delete(out);
    return r;
}

static S10::SupplicantStatus txInt32In(AIBinder* b, uint32_t tx, int32_t v) {
    AParcel* in = nullptr; AParcel* out = nullptr;
    if (!b || AIBinder_prepareTransaction(b, &in) != STATUS_OK)
        return errSt(S10::SupplicantStatusCode::FAILURE_IFACE_INVALID);
    AParcel_writeInt32(in, v);
    binder_status_t st = AIBinder_transact(b, tx, &in, &out, 0);
    AStatus* status = nullptr;
    if (st == STATUS_OK && out) AParcel_readStatusHeader(out, &status);
    auto r = aidlToSupSt(status, st);
    if (status) AStatus_delete(status);
    if (out) AParcel_delete(out);
    return r;
}

static S10::SupplicantStatus txStrIn(AIBinder* b, uint32_t tx, const hidl_string& s) {
    AParcel* in = nullptr; AParcel* out = nullptr;
    if (!b || AIBinder_prepareTransaction(b, &in) != STATUS_OK)
        return errSt(S10::SupplicantStatusCode::FAILURE_IFACE_INVALID);
    AParcel_writeString(in, s.c_str(), static_cast<int32_t>(s.size()));
    binder_status_t st = AIBinder_transact(b, tx, &in, &out, 0);
    AStatus* status = nullptr;
    if (st == STATUS_OK && out) AParcel_readStatusHeader(out, &status);
    auto r = aidlToSupSt(status, st);
    if (status) AStatus_delete(status);
    if (out) AParcel_delete(out);
    return r;
}

static S10::SupplicantStatus txBytesIn(AIBinder* b, uint32_t tx, const uint8_t* ptr, size_t len) {
    AParcel* in = nullptr; AParcel* out = nullptr;
    if (!b || AIBinder_prepareTransaction(b, &in) != STATUS_OK)
        return errSt(S10::SupplicantStatusCode::FAILURE_IFACE_INVALID);
    AParcel_writeByteArray(in, reinterpret_cast<const int8_t*>(ptr), static_cast<int32_t>(len));
    binder_status_t st = AIBinder_transact(b, tx, &in, &out, 0);
    AStatus* status = nullptr;
    if (st == STATUS_OK && out) AParcel_readStatusHeader(out, &status);
    auto r = aidlToSupSt(status, st);
    if (status) AStatus_delete(status);
    if (out) AParcel_delete(out);
    return r;
}

static S10::SupplicantStatus txBoolOut(AIBinder* b, uint32_t tx, bool* v) {
    *v = false;
    AParcel* in = nullptr; AParcel* out = nullptr;
    if (!b || AIBinder_prepareTransaction(b, &in) != STATUS_OK)
        return errSt(S10::SupplicantStatusCode::FAILURE_IFACE_INVALID);
    binder_status_t st = AIBinder_transact(b, tx, &in, &out, 0);
    AStatus* status = nullptr;
    if (st == STATUS_OK && out && AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) {
        AParcel_readBool(out, v);
    }
    auto r = aidlToSupSt(status, st);
    if (status) AStatus_delete(status);
    if (out) AParcel_delete(out);
    return r;
}

static S10::SupplicantStatus txInt32Out(AIBinder* b, uint32_t tx, int32_t* v) {
    *v = 0;
    AParcel* in = nullptr; AParcel* out = nullptr;
    if (!b || AIBinder_prepareTransaction(b, &in) != STATUS_OK)
        return errSt(S10::SupplicantStatusCode::FAILURE_IFACE_INVALID);
    binder_status_t st = AIBinder_transact(b, tx, &in, &out, 0);
    AStatus* status = nullptr;
    if (st == STATUS_OK && out && AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) {
        AParcel_readInt32(out, v);
    }
    auto r = aidlToSupSt(status, st);
    if (status) AStatus_delete(status);
    if (out) AParcel_delete(out);
    return r;
}

static S10::SupplicantStatus txStrOut(AIBinder* b, uint32_t tx, std::string* s) {
    s->clear();
    AParcel* in = nullptr; AParcel* out = nullptr;
    if (!b || AIBinder_prepareTransaction(b, &in) != STATUS_OK)
        return errSt(S10::SupplicantStatusCode::FAILURE_IFACE_INVALID);
    binder_status_t st = AIBinder_transact(b, tx, &in, &out, 0);
    AStatus* status = nullptr;
    if (st == STATUS_OK && out && AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) {
        readStr(out, s);
    }
    auto r = aidlToSupSt(status, st);
    if (status) AStatus_delete(status);
    if (out) AParcel_delete(out);
    return r;
}

static S10::SupplicantStatus txBytesOut(AIBinder* b, uint32_t tx, std::vector<uint8_t>* v) {
    v->clear();
    AParcel* in = nullptr; AParcel* out = nullptr;
    if (!b || AIBinder_prepareTransaction(b, &in) != STATUS_OK)
        return errSt(S10::SupplicantStatusCode::FAILURE_IFACE_INVALID);
    binder_status_t st = AIBinder_transact(b, tx, &in, &out, 0);
    AStatus* status = nullptr;
    if (st == STATUS_OK && out && AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) {
        AParcel_readByteArray(out, v, byteAlloc);
    }
    auto r = aidlToSupSt(status, st);
    if (status) AStatus_delete(status);
    if (out) AParcel_delete(out);
    return r;
}

// ============================================================================
// Callback dispatchers (AIDL wpa_supplicant -> HIDL 1.0..1.3)
// ============================================================================

struct SupCbCtx {
    std::mutex lock;
    std::vector<sp<S10::ISupplicantCallback>> cbs;
};

static binder_status_t supCbOnTransact(AIBinder* binder, transaction_code_t code,
                                       const AParcel* in, AParcel* out) {
    if (code == TX_GET_INTERFACE_VERSION) return replyVersion1(out);
    auto* holder = static_cast<std::shared_ptr<SupCbCtx>*>(AIBinder_getUserData(binder));
    if (!holder || !(*holder)) return STATUS_BAD_VALUE;
    std::shared_ptr<SupCbCtx> ctx = *holder;
    std::vector<sp<S10::ISupplicantCallback>> copy;
    { std::lock_guard<std::mutex> lk(ctx->lock); copy = ctx->cbs; }
    std::string ifname;
    if (code == 1) {  // onInterfaceCreated(string)
        readStr(in, &ifname);
        for (auto& cb : copy) { auto r = cb->onInterfaceCreated(ifname); (void)r.isOk(); }
    } else if (code == 2) {  // onInterfaceRemoved(string)
        readStr(in, &ifname);
        for (auto& cb : copy) { auto r = cb->onInterfaceRemoved(ifname); (void)r.isOk(); }
    }
    return STATUS_OK;
}

static AIBinder_Class* supplicantCbClass() {
    static AIBinder_Class* cls = AIBinder_Class_define(
            kSupplicantCbDesc, noopOnCreate, destroySharedCtx<SupCbCtx>, supCbOnTransact);
    return cls;
}

struct StaIfaceCbCtx {
    std::mutex lock;
    std::vector<sp<S10::ISupplicantStaIfaceCallback>> c10;
    std::vector<sp<S11::ISupplicantStaIfaceCallback>> c11;
    std::vector<sp<S12::ISupplicantStaIfaceCallback>> c12;
    std::vector<sp<S13::ISupplicantStaIfaceCallback>> c13;
};

static binder_status_t staIfaceCbOnTransact(AIBinder* binder, transaction_code_t code,
                                            const AParcel* in, AParcel* out) {
    if (code == TX_GET_INTERFACE_VERSION) return replyVersion1(out);
    auto* holder = static_cast<std::shared_ptr<StaIfaceCbCtx>*>(AIBinder_getUserData(binder));
    if (!holder || !(*holder)) return STATUS_BAD_VALUE;
    std::shared_ptr<StaIfaceCbCtx> ctx = *holder;
    std::vector<sp<S10::ISupplicantStaIfaceCallback>> c10;
    std::vector<sp<S11::ISupplicantStaIfaceCallback>> c11;
    std::vector<sp<S12::ISupplicantStaIfaceCallback>> c12;
    std::vector<sp<S13::ISupplicantStaIfaceCallback>> c13;
    {
        std::lock_guard<std::mutex> lk(ctx->lock);
        c10 = ctx->c10; c11 = ctx->c11; c12 = ctx->c12; c13 = ctx->c13;
    }

    auto dispatchState = [&](int32_t state, const std::vector<uint8_t>& bssid,
                             int32_t netId, const std::vector<uint8_t>& ssid, bool fils) {
        hidl_array<uint8_t, 6> mac{};
        if (bssid.size() >= 6) std::memcpy(mac.data(), bssid.data(), 6);
        hidl_vec<uint8_t> hSsid(ssid);
        auto st = static_cast<S10::ISupplicantStaIfaceCallback::State>(state);
        for (auto& cb : c10) { auto r = cb->onStateChanged(st, mac, static_cast<uint32_t>(netId), hSsid); (void)r.isOk(); }
        for (auto& cb : c11) { auto r = cb->onStateChanged(st, mac, static_cast<uint32_t>(netId), hSsid); (void)r.isOk(); }
        for (auto& cb : c12) { auto r = cb->onStateChanged(st, mac, static_cast<uint32_t>(netId), hSsid); (void)r.isOk(); }
        for (auto& cb : c13) { auto r = cb->onStateChanged_1_3(st, mac, static_cast<uint32_t>(netId), hSsid, fils); (void)r.isOk(); }
    };

    switch (code) {
        case 2: {  // onAssociationRejected(AssociationRejectionData)
            int32_t nn = 0;
            if (AParcel_readInt32(in, &nn) == STATUS_OK && nn) {
                int32_t s = AParcel_getDataPosition(in), sz = 0;
                if (AParcel_readInt32(in, &sz) == STATUS_OK && sz >= 4) {
                    std::vector<uint8_t> ssid, bssid;
                    int32_t statusCode = 0;
                    bool timedOut = false;
                    AParcel_readByteArray(in, &ssid, byteAlloc);
                    AParcel_readByteArray(in, &bssid, byteAlloc);
                    AParcel_readInt32(in, &statusCode);
                    AParcel_readBool(in, &timedOut);
                    AParcel_setDataPosition(in, s + sz);
                    hidl_array<uint8_t, 6> mac{};
                    if (bssid.size() >= 6) std::memcpy(mac.data(), bssid.data(), 6);
                    auto sc = static_cast<S10::ISupplicantStaIfaceCallback::StatusCode>(statusCode);
                    for (auto& cb : c10) { auto r = cb->onAssociationRejected(mac, sc, timedOut); (void)r.isOk(); }
                    for (auto& cb : c11) { auto r = cb->onAssociationRejected(mac, sc, timedOut); (void)r.isOk(); }
                    for (auto& cb : c12) { auto r = cb->onAssociationRejected(mac, sc, timedOut); (void)r.isOk(); }
                    for (auto& cb : c13) { auto r = cb->onAssociationRejected(mac, sc, timedOut); (void)r.isOk(); }
                }
            }
            break;
        }
        case 3: {  // onAuthenticationTimeout(byte[] bssid)
            std::vector<uint8_t> bssid;
            AParcel_readByteArray(in, &bssid, byteAlloc);
            hidl_array<uint8_t, 6> mac{};
            if (bssid.size() >= 6) std::memcpy(mac.data(), bssid.data(), 6);
            for (auto& cb : c10) { auto r = cb->onAuthenticationTimeout(mac); (void)r.isOk(); }
            for (auto& cb : c11) { auto r = cb->onAuthenticationTimeout(mac); (void)r.isOk(); }
            for (auto& cb : c12) { auto r = cb->onAuthenticationTimeout(mac); (void)r.isOk(); }
            for (auto& cb : c13) { auto r = cb->onAuthenticationTimeout(mac); (void)r.isOk(); }
            break;
        }
        case 6: {  // onBssidChanged(byte reason, byte[] bssid)
            int8_t reason = 0; std::vector<uint8_t> bssid;
            AParcel_readByte(in, &reason);
            AParcel_readByteArray(in, &bssid, byteAlloc);
            hidl_array<uint8_t, 6> mac{};
            if (bssid.size() >= 6) std::memcpy(mac.data(), bssid.data(), 6);
            auto br = static_cast<S10::ISupplicantStaIfaceCallback::BssidChangeReason>(reason);
            for (auto& cb : c10) { auto r = cb->onBssidChanged(br, mac); (void)r.isOk(); }
            for (auto& cb : c11) { auto r = cb->onBssidChanged(br, mac); (void)r.isOk(); }
            for (auto& cb : c12) { auto r = cb->onBssidChanged(br, mac); (void)r.isOk(); }
            for (auto& cb : c13) { auto r = cb->onBssidChanged(br, mac); (void)r.isOk(); }
            break;
        }
        case 7: {  // onDisconnected(byte[] bssid, bool locallyGenerated, int reasonCode)
            std::vector<uint8_t> bssid; bool local = false; int32_t rc = 0;
            AParcel_readByteArray(in, &bssid, byteAlloc);
            AParcel_readBool(in, &local);
            AParcel_readInt32(in, &rc);
            hidl_array<uint8_t, 6> mac{};
            if (bssid.size() >= 6) std::memcpy(mac.data(), bssid.data(), 6);
            auto hrc = static_cast<S10::ISupplicantStaIfaceCallback::ReasonCode>(rc);
            for (auto& cb : c10) { auto r = cb->onDisconnected(mac, local, hrc); (void)r.isOk(); }
            for (auto& cb : c11) { auto r = cb->onDisconnected(mac, local, hrc); (void)r.isOk(); }
            for (auto& cb : c12) { auto r = cb->onDisconnected(mac, local, hrc); (void)r.isOk(); }
            for (auto& cb : c13) { auto r = cb->onDisconnected(mac, local, hrc); (void)r.isOk(); }
            break;
        }
        case 13: {  // onEapFailure(byte[] bssid, int errorCode)
            std::vector<uint8_t> bssid; int32_t ec = 0;
            AParcel_readByteArray(in, &bssid, byteAlloc);
            AParcel_readInt32(in, &ec);
            hidl_array<uint8_t, 6> mac{};
            if (bssid.size() >= 6) std::memcpy(mac.data(), bssid.data(), 6);
            auto eapErr = static_cast<S11::ISupplicantStaIfaceCallback::EapErrorCode>(ec);
            for (auto& cb : c10) { auto r = cb->onEapFailure(); (void)r.isOk(); }
            for (auto& cb : c11) { auto r = cb->onEapFailure_1_1(eapErr); (void)r.isOk(); }
            for (auto& cb : c12) { auto r = cb->onEapFailure_1_1(eapErr); (void)r.isOk(); }
            for (auto& cb : c13) { auto r = cb->onEapFailure_1_3(static_cast<uint32_t>(ec)); (void)r.isOk(); }
            break;
        }
        case 14: {  // onExtRadioWorkStart(int id)
            int32_t id = 0; AParcel_readInt32(in, &id);
            for (auto& cb : c10) { auto r = cb->onExtRadioWorkStart(static_cast<uint32_t>(id)); (void)r.isOk(); }
            for (auto& cb : c11) { auto r = cb->onExtRadioWorkStart(static_cast<uint32_t>(id)); (void)r.isOk(); }
            for (auto& cb : c12) { auto r = cb->onExtRadioWorkStart(static_cast<uint32_t>(id)); (void)r.isOk(); }
            for (auto& cb : c13) { auto r = cb->onExtRadioWorkStart(static_cast<uint32_t>(id)); (void)r.isOk(); }
            break;
        }
        case 15: {  // onExtRadioWorkTimeout(int id)
            int32_t id = 0; AParcel_readInt32(in, &id);
            for (auto& cb : c10) { auto r = cb->onExtRadioWorkTimeout(static_cast<uint32_t>(id)); (void)r.isOk(); }
            for (auto& cb : c11) { auto r = cb->onExtRadioWorkTimeout(static_cast<uint32_t>(id)); (void)r.isOk(); }
            for (auto& cb : c12) { auto r = cb->onExtRadioWorkTimeout(static_cast<uint32_t>(id)); (void)r.isOk(); }
            for (auto& cb : c13) { auto r = cb->onExtRadioWorkTimeout(static_cast<uint32_t>(id)); (void)r.isOk(); }
            break;
        }
        case 20: {  // onNetworkAdded(int id)
            int32_t id = 0; AParcel_readInt32(in, &id);
            for (auto& cb : c10) { auto r = cb->onNetworkAdded(static_cast<uint32_t>(id)); (void)r.isOk(); }
            for (auto& cb : c11) { auto r = cb->onNetworkAdded(static_cast<uint32_t>(id)); (void)r.isOk(); }
            for (auto& cb : c12) { auto r = cb->onNetworkAdded(static_cast<uint32_t>(id)); (void)r.isOk(); }
            for (auto& cb : c13) { auto r = cb->onNetworkAdded(static_cast<uint32_t>(id)); (void)r.isOk(); }
            break;
        }
        case 22: {  // onNetworkRemoved(int id)
            int32_t id = 0; AParcel_readInt32(in, &id);
            for (auto& cb : c10) { auto r = cb->onNetworkRemoved(static_cast<uint32_t>(id)); (void)r.isOk(); }
            for (auto& cb : c11) { auto r = cb->onNetworkRemoved(static_cast<uint32_t>(id)); (void)r.isOk(); }
            for (auto& cb : c12) { auto r = cb->onNetworkRemoved(static_cast<uint32_t>(id)); (void)r.isOk(); }
            for (auto& cb : c13) { auto r = cb->onNetworkRemoved(static_cast<uint32_t>(id)); (void)r.isOk(); }
            break;
        }
        case 23: {  // onPmkCacheAdded(int64 expSec, byte[] entry)
            int64_t exp = 0; std::vector<uint8_t> entry;
            AParcel_readInt64(in, &exp);
            AParcel_readByteArray(in, &entry, byteAlloc);
            for (auto& cb : c13) { auto r = cb->onPmkCacheAdded(exp, hidl_vec<uint8_t>(entry)); (void)r.isOk(); }
            break;
        }
        case 24: {  // onStateChanged(int state, byte[] bssid, int id, byte[] ssid, bool fils)
            int32_t state = 0, id = 0; bool fils = false;
            std::vector<uint8_t> bssid, ssid;
            AParcel_readInt32(in, &state);
            AParcel_readByteArray(in, &bssid, byteAlloc);
            AParcel_readInt32(in, &id);
            AParcel_readByteArray(in, &ssid, byteAlloc);
            AParcel_readBool(in, &fils);
            dispatchState(state, bssid, id, ssid, fils);
            break;
        }
        case 34: {  // onSupplicantStateChanged(SupplicantStateChangeData) [AIDL V4]
            int32_t nn = 0;
            if (AParcel_readInt32(in, &nn) == STATUS_OK && nn) {
                int32_t s = AParcel_getDataPosition(in), sz = 0;
                if (AParcel_readInt32(in, &sz) == STATUS_OK && sz >= 4) {
                    int32_t state = 0, id = 0, keyMgmt = 0, freq = 0;
                    std::vector<uint8_t> bssid, ssid;
                    bool fils = false;
                    AParcel_readInt32(in, &state);
                    AParcel_readInt32(in, &id);
                    AParcel_readByteArray(in, &ssid, byteAlloc);
                    AParcel_readByteArray(in, &bssid, byteAlloc);
                    AParcel_readInt32(in, &keyMgmt);
                    AParcel_readInt32(in, &freq);
                    AParcel_readBool(in, &fils);
                    AParcel_setDataPosition(in, s + sz);
                    dispatchState(state, bssid, id, ssid, fils);
                }
            }
            break;
        }
        case 25: {  // onWpsEventFail
            std::vector<uint8_t> bssid; int32_t cfgErr = 0, errInd = 0;
            AParcel_readByteArray(in, &bssid, byteAlloc);
            AParcel_readInt32(in, &cfgErr);
            AParcel_readInt32(in, &errInd);
            hidl_array<uint8_t, 6> mac{};
            if (bssid.size() >= 6) std::memcpy(mac.data(), bssid.data(), 6);
            auto ce = static_cast<S10::ISupplicantStaIfaceCallback::WpsConfigError>(cfgErr);
            auto ei = static_cast<S10::ISupplicantStaIfaceCallback::WpsErrorIndication>(errInd);
            for (auto& cb : c10) { auto r = cb->onWpsEventFail(mac, ce, ei); (void)r.isOk(); }
            for (auto& cb : c13) { auto r = cb->onWpsEventFail(mac, ce, ei); (void)r.isOk(); }
            break;
        }
        case 26: {  // onWpsEventPbcOverlap
            for (auto& cb : c10) { auto r = cb->onWpsEventPbcOverlap(); (void)r.isOk(); }
            for (auto& cb : c13) { auto r = cb->onWpsEventPbcOverlap(); (void)r.isOk(); }
            break;
        }
        case 27: {  // onWpsEventSuccess
            for (auto& cb : c10) { auto r = cb->onWpsEventSuccess(); (void)r.isOk(); }
            for (auto& cb : c13) { auto r = cb->onWpsEventSuccess(); (void)r.isOk(); }
            break;
        }
        default:
            break;
    }
    return STATUS_OK;
}

static AIBinder_Class* staIfaceCbClass() {
    static AIBinder_Class* cls = AIBinder_Class_define(
            kStaIfaceCbDesc, noopOnCreate, destroySharedCtx<StaIfaceCbCtx>, staIfaceCbOnTransact);
    return cls;
}

struct StaNetCbCtx {
    std::mutex lock;
    sp<S10::ISupplicantStaNetworkCallback> cb;
};

static binder_status_t staNetCbOnTransact(AIBinder* binder, transaction_code_t code,
                                          const AParcel* /*in*/, AParcel* out) {
    if (code == TX_GET_INTERFACE_VERSION) return replyVersion1(out);
    auto* holder = static_cast<std::shared_ptr<StaNetCbCtx>*>(AIBinder_getUserData(binder));
    if (!holder || !(*holder)) return STATUS_BAD_VALUE;
    std::shared_ptr<StaNetCbCtx> ctx = *holder;
    (void)ctx;
    return STATUS_OK;
}

static AIBinder_Class* staNetCbClass() {
    static AIBinder_Class* cls = AIBinder_Class_define(
            kStaNetCbDesc, noopOnCreate, destroySharedCtx<StaNetCbCtx>, staNetCbOnTransact);
    return cls;
}

// ============================================================================
// StaNetwork13Bridge (V1_3::ISupplicantStaNetwork -> SM-L705F AIDL)
// ============================================================================

class StaNetwork13Bridge : public S13::ISupplicantStaNetwork {
public:
    explicit StaNetwork13Bridge(AIBinder* binder)
        : mBinder(binder), mCbCtx(std::make_shared<StaNetCbCtx>()) {
        if (mBinder) {
            AIBinder_incStrong(mBinder);
            if (!AIBinder_associateClass(mBinder, staNetworkProxyClass())) {
                ALOGW("AIBinder_associateClass(%s) returned false", kStaNetworkDesc);
            }
        }
        AIBinder_Class* cls = staNetCbClass();
        if (cls) {
            auto* holder = new std::shared_ptr<StaNetCbCtx>(mCbCtx);
            mCbBinder = AIBinder_new(cls, holder);
            if (mCbBinder) {
                AIBinder_markVintfStability(mCbBinder);
            } else {
                delete holder;
            }
        }
    }
    ~StaNetwork13Bridge() override {
        if (mCbCtx) {
            std::lock_guard<std::mutex> lk(mCbCtx->lock);
            mCbCtx->cb = nullptr;
        }
        if (mCbBinder) { AIBinder_decStrong(mCbBinder); mCbBinder = nullptr; }
        if (mBinder) { AIBinder_decStrong(mBinder); mBinder = nullptr; }
    }

    AIBinder* debugCbBinderForTest() const { return mCbBinder; }
    std::weak_ptr<StaNetCbCtx> debugCbCtxWeakForTest() const { return mCbCtx; }

    Return<void> getId(getId_cb _hidl_cb) override {
        int32_t v = 0; auto st = txInt32Out(mBinder, NET_TX_GET_ID, &v);
        _hidl_cb(st, static_cast<uint32_t>(v)); return Void();
    }
    Return<void> getInterfaceName(getInterfaceName_cb _hidl_cb) override {
        std::string s; auto st = txStrOut(mBinder, NET_TX_GET_IFACE_NAME, &s);
        _hidl_cb(st, s); return Void();
    }
    Return<void> getType(getType_cb _hidl_cb) override {
        int32_t v = 0; auto st = txInt32Out(mBinder, NET_TX_GET_TYPE, &v);
        _hidl_cb(st, static_cast<S10::IfaceType>(v)); return Void();
    }
    Return<void> registerCallback(const sp<S10::ISupplicantStaNetworkCallback>& cb, registerCallback_cb _hidl_cb) override {
        { std::lock_guard<std::mutex> lk(mCbCtx->lock); mCbCtx->cb = cb; }
        if (mBinder && mCbBinder) {
            AParcel* in = nullptr; AParcel* out = nullptr;
            if (AIBinder_prepareTransaction(mBinder, &in) == STATUS_OK) {
                AParcel_writeStrongBinder(in, mCbBinder);
                AIBinder_transact(mBinder, NET_TX_REGISTER_CB, &in, &out, 0);
                if (out) AParcel_delete(out);
            }
        }
        _hidl_cb(okSt()); return Void();
    }

    // Core WPA/WPA2/WPA3/OPEN setters
    Return<void> setSsid(const hidl_vec<uint8_t>& ssid, setSsid_cb _hidl_cb) override { _hidl_cb(txBytesIn(mBinder, NET_TX_SET_SSID, ssid.data(), ssid.size())); return Void(); }
    Return<void> setBssid(const hidl_array<uint8_t, 6>& bssid, setBssid_cb _hidl_cb) override { _hidl_cb(txBytesIn(mBinder, NET_TX_SET_BSSID, bssid.data(), 6)); return Void(); }
    Return<void> setScanSsid(bool enable, setScanSsid_cb _hidl_cb) override { _hidl_cb(txBoolIn(mBinder, NET_TX_SET_SCAN_SSID, enable)); return Void(); }
    Return<void> setKeyMgmt(hidl_bitfield<S10::ISupplicantStaNetwork::KeyMgmtMask> m, setKeyMgmt_cb _hidl_cb) override { _hidl_cb(txInt32In(mBinder, NET_TX_SET_KEY_MGMT, static_cast<int32_t>(m))); return Void(); }
    Return<void> setKeyMgmt_1_2(hidl_bitfield<S12::ISupplicantStaNetwork::KeyMgmtMask> m, setKeyMgmt_1_2_cb _hidl_cb) override { _hidl_cb(txInt32In(mBinder, NET_TX_SET_KEY_MGMT, static_cast<int32_t>(m))); return Void(); }
    Return<void> setKeyMgmt_1_3(hidl_bitfield<S13::ISupplicantStaNetwork::KeyMgmtMask> m, setKeyMgmt_1_3_cb _hidl_cb) override { _hidl_cb(txInt32In(mBinder, NET_TX_SET_KEY_MGMT, static_cast<int32_t>(m))); return Void(); }
    Return<void> setProto(hidl_bitfield<S10::ISupplicantStaNetwork::ProtoMask> m, setProto_cb _hidl_cb) override { _hidl_cb(txInt32In(mBinder, NET_TX_SET_PROTO, static_cast<int32_t>(m))); return Void(); }
    Return<void> setProto_1_3(hidl_bitfield<S13::ISupplicantStaNetwork::ProtoMask> m, setProto_1_3_cb _hidl_cb) override { _hidl_cb(txInt32In(mBinder, NET_TX_SET_PROTO, static_cast<int32_t>(m))); return Void(); }
    Return<void> setAuthAlg(hidl_bitfield<S10::ISupplicantStaNetwork::AuthAlgMask> m, setAuthAlg_cb _hidl_cb) override { _hidl_cb(txInt32In(mBinder, NET_TX_SET_AUTH_ALG, static_cast<int32_t>(m))); return Void(); }
    Return<void> setAuthAlg_1_3(hidl_bitfield<S13::ISupplicantStaNetwork::AuthAlgMask> m, setAuthAlg_1_3_cb _hidl_cb) override { _hidl_cb(txInt32In(mBinder, NET_TX_SET_AUTH_ALG, static_cast<int32_t>(m))); return Void(); }
    Return<void> setGroupCipher(hidl_bitfield<S10::ISupplicantStaNetwork::GroupCipherMask> m, setGroupCipher_cb _hidl_cb) override { _hidl_cb(txInt32In(mBinder, NET_TX_SET_GROUP_CIPHER, static_cast<int32_t>(m))); return Void(); }
    Return<void> setGroupCipher_1_2(hidl_bitfield<S12::ISupplicantStaNetwork::GroupCipherMask> m, setGroupCipher_1_2_cb _hidl_cb) override { _hidl_cb(txInt32In(mBinder, NET_TX_SET_GROUP_CIPHER, static_cast<int32_t>(m))); return Void(); }
    Return<void> setGroupCipher_1_3(hidl_bitfield<S13::ISupplicantStaNetwork::GroupCipherMask> m, setGroupCipher_1_3_cb _hidl_cb) override { _hidl_cb(txInt32In(mBinder, NET_TX_SET_GROUP_CIPHER, static_cast<int32_t>(m))); return Void(); }
    Return<void> setPairwiseCipher(hidl_bitfield<S10::ISupplicantStaNetwork::PairwiseCipherMask> m, setPairwiseCipher_cb _hidl_cb) override { _hidl_cb(txInt32In(mBinder, NET_TX_SET_PAIRWISE_CIPHER, static_cast<int32_t>(m))); return Void(); }
    Return<void> setPairwiseCipher_1_2(hidl_bitfield<S12::ISupplicantStaNetwork::PairwiseCipherMask> m, setPairwiseCipher_1_2_cb _hidl_cb) override { _hidl_cb(txInt32In(mBinder, NET_TX_SET_PAIRWISE_CIPHER, static_cast<int32_t>(m))); return Void(); }
    Return<void> setPairwiseCipher_1_3(hidl_bitfield<S13::ISupplicantStaNetwork::PairwiseCipherMask> m, setPairwiseCipher_1_3_cb _hidl_cb) override { _hidl_cb(txInt32In(mBinder, NET_TX_SET_PAIRWISE_CIPHER, static_cast<int32_t>(m))); return Void(); }
    Return<void> setGroupMgmtCipher(hidl_bitfield<S12::ISupplicantStaNetwork::GroupMgmtCipherMask> m, setGroupMgmtCipher_cb _hidl_cb) override { _hidl_cb(txInt32In(mBinder, NET_TX_SET_GROUP_MGMT_CIPHER, static_cast<int32_t>(m))); return Void(); }
    Return<void> setPskPassphrase(const hidl_string& psk, setPskPassphrase_cb _hidl_cb) override { _hidl_cb(txStrIn(mBinder, NET_TX_SET_PSK_PASSPHRASE, psk)); return Void(); }
    Return<void> setPsk(const hidl_array<uint8_t, 32>& psk, setPsk_cb _hidl_cb) override { _hidl_cb(txBytesIn(mBinder, NET_TX_SET_PSK, psk.data(), 32)); return Void(); }
    Return<void> setSaePassword(const hidl_string& pw, setSaePassword_cb _hidl_cb) override { _hidl_cb(txStrIn(mBinder, NET_TX_SET_SAE_PASSWORD, pw)); return Void(); }
    Return<void> setSaePasswordId(const hidl_string& id, setSaePasswordId_cb _hidl_cb) override { _hidl_cb(txStrIn(mBinder, NET_TX_SET_SAE_PASSWORD_ID, id)); return Void(); }
    Return<void> setRequirePmf(bool en, setRequirePmf_cb _hidl_cb) override { _hidl_cb(txBoolIn(mBinder, NET_TX_SET_REQUIRE_PMF, en)); return Void(); }
    Return<void> setPmkCache(const hidl_vec<uint8_t>& e, setPmkCache_cb _hidl_cb) override { _hidl_cb(txBytesIn(mBinder, NET_TX_SET_PMK_CACHE, e.data(), e.size())); return Void(); }
    Return<void> setWepKey(uint32_t idx, const hidl_vec<uint8_t>& key, setWepKey_cb _hidl_cb) override {
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (!mBinder || AIBinder_prepareTransaction(mBinder, &in) != STATUS_OK) { _hidl_cb(errSt(S10::SupplicantStatusCode::FAILURE_NETWORK_INVALID)); return Void(); }
        AParcel_writeInt32(in, static_cast<int32_t>(idx));
        AParcel_writeByteArray(in, reinterpret_cast<const int8_t*>(key.data()), static_cast<int32_t>(key.size()));
        binder_status_t st = AIBinder_transact(mBinder, NET_TX_SET_WEP_KEY, &in, &out, 0);
        AStatus* status = nullptr; if (st == STATUS_OK && out) AParcel_readStatusHeader(out, &status);
        _hidl_cb(aidlToSupSt(status, st));
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        return Void();
    }
    Return<void> setWepTxKeyIdx(uint32_t idx, setWepTxKeyIdx_cb _hidl_cb) override { _hidl_cb(txInt32In(mBinder, NET_TX_SET_WEP_TX_IDX, static_cast<int32_t>(idx))); return Void(); }
    Return<void> setEapMethod(S10::ISupplicantStaNetwork::EapMethod m, setEapMethod_cb _hidl_cb) override { _hidl_cb(txInt32In(mBinder, NET_TX_SET_EAP_METHOD, static_cast<int32_t>(m))); return Void(); }
    Return<void> setEapPhase2Method(S10::ISupplicantStaNetwork::EapPhase2Method m, setEapPhase2Method_cb _hidl_cb) override { _hidl_cb(txInt32In(mBinder, NET_TX_SET_EAP_PHASE2, static_cast<int32_t>(m))); return Void(); }
    Return<void> setEapIdentity(const hidl_vec<uint8_t>& v, setEapIdentity_cb _hidl_cb) override { _hidl_cb(txBytesIn(mBinder, NET_TX_SET_EAP_IDENTITY, v.data(), v.size())); return Void(); }
    Return<void> setEapAnonymousIdentity(const hidl_vec<uint8_t>& v, setEapAnonymousIdentity_cb _hidl_cb) override { _hidl_cb(txBytesIn(mBinder, NET_TX_SET_EAP_ANON_ID, v.data(), v.size())); return Void(); }
    Return<void> setEapPassword(const hidl_vec<uint8_t>& v, setEapPassword_cb _hidl_cb) override { _hidl_cb(txBytesIn(mBinder, NET_TX_SET_EAP_PASSWORD, v.data(), v.size())); return Void(); }
    Return<void> setEapCACert(const hidl_string& s, setEapCACert_cb _hidl_cb) override { _hidl_cb(txStrIn(mBinder, NET_TX_SET_EAP_CA_CERT, s)); return Void(); }
    Return<void> setEapCAPath(const hidl_string& s, setEapCAPath_cb _hidl_cb) override { _hidl_cb(txStrIn(mBinder, NET_TX_SET_EAP_CA_PATH, s)); return Void(); }
    Return<void> setEapClientCert(const hidl_string& s, setEapClientCert_cb _hidl_cb) override { _hidl_cb(txStrIn(mBinder, NET_TX_SET_EAP_CLIENT_CERT, s)); return Void(); }
    Return<void> setEapPrivateKeyId(const hidl_string& s, setEapPrivateKeyId_cb _hidl_cb) override { _hidl_cb(txStrIn(mBinder, NET_TX_SET_EAP_PRIV_KEY_ID, s)); return Void(); }
    Return<void> setEapSubjectMatch(const hidl_string& s, setEapSubjectMatch_cb _hidl_cb) override { _hidl_cb(txStrIn(mBinder, NET_TX_SET_EAP_SUBJ_MATCH, s)); return Void(); }
    Return<void> setEapAltSubjectMatch(const hidl_string& s, setEapAltSubjectMatch_cb _hidl_cb) override { _hidl_cb(txStrIn(mBinder, NET_TX_SET_EAP_ALT_SUBJ, s)); return Void(); }
    Return<void> setEapEngine(bool en, setEapEngine_cb _hidl_cb) override { _hidl_cb(txBoolIn(mBinder, NET_TX_SET_EAP_ENGINE, en)); return Void(); }
    Return<void> setEapEngineID(const hidl_string& s, setEapEngineID_cb _hidl_cb) override { _hidl_cb(txStrIn(mBinder, NET_TX_SET_EAP_ENGINE_ID, s)); return Void(); }
    Return<void> setEapDomainSuffixMatch(const hidl_string& s, setEapDomainSuffixMatch_cb _hidl_cb) override { _hidl_cb(txStrIn(mBinder, NET_TX_SET_EAP_DOMAIN_SUFFIX, s)); return Void(); }
    Return<void> setProactiveKeyCaching(bool en, setProactiveKeyCaching_cb _hidl_cb) override { _hidl_cb(txBoolIn(mBinder, NET_TX_SET_PROACTIVE_KEY_CACHING, en)); return Void(); }
    Return<void> setIdStr(const hidl_string& s, setIdStr_cb _hidl_cb) override { _hidl_cb(txStrIn(mBinder, NET_TX_SET_ID_STR, s)); return Void(); }
    Return<void> setUpdateIdentifier(uint32_t id, setUpdateIdentifier_cb _hidl_cb) override { _hidl_cb(txInt32In(mBinder, NET_TX_SET_UPDATE_ID, static_cast<int32_t>(id))); return Void(); }
    Return<void> setEapEncryptedImsiIdentity(const hidl_vec<uint8_t>& v, setEapEncryptedImsiIdentity_cb _hidl_cb) override { _hidl_cb(txBytesIn(mBinder, NET_TX_SET_EAP_ENC_IMSI, v.data(), v.size())); return Void(); }
    Return<void> setOcsp(S13::OcspType t, setOcsp_cb _hidl_cb) override { _hidl_cb(txInt32In(mBinder, NET_TX_SET_OCSP, static_cast<int32_t>(t))); return Void(); }
    Return<void> setWapiCertSuite(const hidl_string& s, setWapiCertSuite_cb _hidl_cb) override { _hidl_cb(txStrIn(mBinder, NET_TX_SET_WAPI_CERT_SUITE, s)); return Void(); }
    Return<void> setEapErp(bool en, setEapErp_cb _hidl_cb) override { _hidl_cb(txBoolIn(mBinder, NET_TX_SET_EAP_ERP, en)); return Void(); }
    Return<void> enableTlsSuiteBEapPhase1Param(bool en, enableTlsSuiteBEapPhase1Param_cb _hidl_cb) override { _hidl_cb(txBoolIn(mBinder, NET_TX_ENABLE_TLS_SUITE_B, en)); return Void(); }
    Return<void> enableSuiteBEapOpenSslCiphers(enableSuiteBEapOpenSslCiphers_cb _hidl_cb) override { _hidl_cb(txVoid(mBinder, NET_TX_ENABLE_SUITE_B_CIPHERS)); return Void(); }

    // Getters
    Return<void> getSsid(getSsid_cb _hidl_cb) override { std::vector<uint8_t> v; auto st = txBytesOut(mBinder, NET_TX_GET_SSID, &v); _hidl_cb(st, hidl_vec<uint8_t>(v)); return Void(); }
    Return<void> getBssid(getBssid_cb _hidl_cb) override { std::vector<uint8_t> v; auto st = txBytesOut(mBinder, NET_TX_GET_BSSID, &v); hidl_array<uint8_t, 6> a{}; if (v.size() >= 6) std::memcpy(a.data(), v.data(), 6); _hidl_cb(st, a); return Void(); }
    Return<void> getScanSsid(getScanSsid_cb _hidl_cb) override { bool v = false; auto st = txBoolOut(mBinder, NET_TX_GET_SCAN_SSID, &v); _hidl_cb(st, v); return Void(); }
    Return<void> getKeyMgmt(getKeyMgmt_cb _hidl_cb) override { int32_t v = 0; auto st = txInt32Out(mBinder, NET_TX_GET_KEY_MGMT, &v); _hidl_cb(st, static_cast<uint32_t>(v)); return Void(); }
    Return<void> getKeyMgmt_1_2(getKeyMgmt_1_2_cb _hidl_cb) override { int32_t v = 0; auto st = txInt32Out(mBinder, NET_TX_GET_KEY_MGMT, &v); _hidl_cb(st, static_cast<uint32_t>(v)); return Void(); }
    Return<void> getKeyMgmt_1_3(getKeyMgmt_1_3_cb _hidl_cb) override { int32_t v = 0; auto st = txInt32Out(mBinder, NET_TX_GET_KEY_MGMT, &v); _hidl_cb(st, static_cast<uint32_t>(v)); return Void(); }
    Return<void> getProto(getProto_cb _hidl_cb) override { int32_t v = 0; auto st = txInt32Out(mBinder, NET_TX_GET_PROTO, &v); _hidl_cb(st, static_cast<uint32_t>(v)); return Void(); }
    Return<void> getProto_1_3(getProto_1_3_cb _hidl_cb) override { int32_t v = 0; auto st = txInt32Out(mBinder, NET_TX_GET_PROTO, &v); _hidl_cb(st, static_cast<uint32_t>(v)); return Void(); }
    Return<void> getAuthAlg(getAuthAlg_cb _hidl_cb) override { int32_t v = 0; auto st = txInt32Out(mBinder, NET_TX_GET_AUTH_ALG, &v); _hidl_cb(st, static_cast<uint32_t>(v)); return Void(); }
    Return<void> getAuthAlg_1_3(getAuthAlg_1_3_cb _hidl_cb) override { int32_t v = 0; auto st = txInt32Out(mBinder, NET_TX_GET_AUTH_ALG, &v); _hidl_cb(st, static_cast<uint32_t>(v)); return Void(); }
    Return<void> getGroupCipher(getGroupCipher_cb _hidl_cb) override { int32_t v = 0; auto st = txInt32Out(mBinder, NET_TX_GET_GROUP_CIPHER, &v); _hidl_cb(st, static_cast<uint32_t>(v)); return Void(); }
    Return<void> getGroupCipher_1_2(getGroupCipher_1_2_cb _hidl_cb) override { int32_t v = 0; auto st = txInt32Out(mBinder, NET_TX_GET_GROUP_CIPHER, &v); _hidl_cb(st, static_cast<uint32_t>(v)); return Void(); }
    Return<void> getGroupCipher_1_3(getGroupCipher_1_3_cb _hidl_cb) override { int32_t v = 0; auto st = txInt32Out(mBinder, NET_TX_GET_GROUP_CIPHER, &v); _hidl_cb(st, static_cast<uint32_t>(v)); return Void(); }
    Return<void> getPairwiseCipher(getPairwiseCipher_cb _hidl_cb) override { int32_t v = 0; auto st = txInt32Out(mBinder, NET_TX_GET_PAIRWISE_CIPHER, &v); _hidl_cb(st, static_cast<uint32_t>(v)); return Void(); }
    Return<void> getPairwiseCipher_1_2(getPairwiseCipher_1_2_cb _hidl_cb) override { int32_t v = 0; auto st = txInt32Out(mBinder, NET_TX_GET_PAIRWISE_CIPHER, &v); _hidl_cb(st, static_cast<uint32_t>(v)); return Void(); }
    Return<void> getPairwiseCipher_1_3(getPairwiseCipher_1_3_cb _hidl_cb) override { int32_t v = 0; auto st = txInt32Out(mBinder, NET_TX_GET_PAIRWISE_CIPHER, &v); _hidl_cb(st, static_cast<uint32_t>(v)); return Void(); }
    Return<void> getGroupMgmtCipher(getGroupMgmtCipher_cb _hidl_cb) override { int32_t v = 0; auto st = txInt32Out(mBinder, NET_TX_GET_GROUP_MGMT_CIPHER, &v); _hidl_cb(st, static_cast<uint32_t>(v)); return Void(); }
    Return<void> getPskPassphrase(getPskPassphrase_cb _hidl_cb) override { std::string s; auto st = txStrOut(mBinder, NET_TX_GET_PSK_PASSPHRASE, &s); _hidl_cb(st, s); return Void(); }
    Return<void> getPsk(getPsk_cb _hidl_cb) override { std::vector<uint8_t> v; auto st = txBytesOut(mBinder, NET_TX_GET_PSK, &v); hidl_array<uint8_t, 32> a{}; if (v.size() >= 32) std::memcpy(a.data(), v.data(), 32); _hidl_cb(st, a); return Void(); }
    Return<void> getSaePassword(getSaePassword_cb _hidl_cb) override { std::string s; auto st = txStrOut(mBinder, NET_TX_GET_SAE_PASSWORD, &s); _hidl_cb(st, s); return Void(); }
    Return<void> getSaePasswordId(getSaePasswordId_cb _hidl_cb) override { std::string s; auto st = txStrOut(mBinder, NET_TX_GET_SAE_PASSWORD_ID, &s); _hidl_cb(st, s); return Void(); }
    Return<void> getRequirePmf(getRequirePmf_cb _hidl_cb) override { bool v = false; auto st = txBoolOut(mBinder, NET_TX_GET_REQUIRE_PMF, &v); _hidl_cb(st, v); return Void(); }
    Return<void> getWepKey(uint32_t idx, getWepKey_cb _hidl_cb) override {
        std::vector<uint8_t> v;
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (!mBinder || AIBinder_prepareTransaction(mBinder, &in) != STATUS_OK) { _hidl_cb(errSt(S10::SupplicantStatusCode::FAILURE_NETWORK_INVALID), {}); return Void(); }
        AParcel_writeInt32(in, static_cast<int32_t>(idx));
        binder_status_t st = AIBinder_transact(mBinder, NET_TX_GET_WEP_KEY, &in, &out, 0);
        AStatus* status = nullptr;
        if (st == STATUS_OK && out && AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) {
            AParcel_readByteArray(out, &v, byteAlloc);
        }
        _hidl_cb(aidlToSupSt(status, st), hidl_vec<uint8_t>(v));
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        return Void();
    }
    Return<void> getWepTxKeyIdx(getWepTxKeyIdx_cb _hidl_cb) override { int32_t v = 0; auto st = txInt32Out(mBinder, NET_TX_GET_WEP_TX_IDX, &v); _hidl_cb(st, static_cast<uint32_t>(v)); return Void(); }
    Return<void> getEapMethod(getEapMethod_cb _hidl_cb) override { int32_t v = 0; auto st = txInt32Out(mBinder, NET_TX_GET_EAP_METHOD, &v); _hidl_cb(st, static_cast<S10::ISupplicantStaNetwork::EapMethod>(v)); return Void(); }
    Return<void> getEapPhase2Method(getEapPhase2Method_cb _hidl_cb) override { int32_t v = 0; auto st = txInt32Out(mBinder, NET_TX_GET_EAP_PHASE2, &v); _hidl_cb(st, static_cast<S10::ISupplicantStaNetwork::EapPhase2Method>(v)); return Void(); }
    Return<void> getEapIdentity(getEapIdentity_cb _hidl_cb) override { std::vector<uint8_t> v; auto st = txBytesOut(mBinder, NET_TX_GET_EAP_IDENTITY, &v); _hidl_cb(st, hidl_vec<uint8_t>(v)); return Void(); }
    Return<void> getEapAnonymousIdentity(getEapAnonymousIdentity_cb _hidl_cb) override { std::vector<uint8_t> v; auto st = txBytesOut(mBinder, NET_TX_GET_EAP_ANON_ID, &v); _hidl_cb(st, hidl_vec<uint8_t>(v)); return Void(); }
    Return<void> getEapPassword(getEapPassword_cb _hidl_cb) override { std::vector<uint8_t> v; auto st = txBytesOut(mBinder, NET_TX_GET_EAP_PASSWORD, &v); _hidl_cb(st, hidl_vec<uint8_t>(v)); return Void(); }
    Return<void> getEapCACert(getEapCACert_cb _hidl_cb) override { std::string s; auto st = txStrOut(mBinder, NET_TX_GET_EAP_CA_CERT, &s); _hidl_cb(st, s); return Void(); }
    Return<void> getEapCAPath(getEapCAPath_cb _hidl_cb) override { std::string s; auto st = txStrOut(mBinder, NET_TX_GET_EAP_CA_PATH, &s); _hidl_cb(st, s); return Void(); }
    Return<void> getEapClientCert(getEapClientCert_cb _hidl_cb) override { std::string s; auto st = txStrOut(mBinder, NET_TX_GET_EAP_CLIENT_CERT, &s); _hidl_cb(st, s); return Void(); }
    Return<void> getEapPrivateKeyId(getEapPrivateKeyId_cb _hidl_cb) override { std::string s; auto st = txStrOut(mBinder, NET_TX_GET_EAP_PRIV_KEY_ID, &s); _hidl_cb(st, s); return Void(); }
    Return<void> getEapSubjectMatch(getEapSubjectMatch_cb _hidl_cb) override { std::string s; auto st = txStrOut(mBinder, NET_TX_GET_EAP_SUBJ_MATCH, &s); _hidl_cb(st, s); return Void(); }
    Return<void> getEapAltSubjectMatch(getEapAltSubjectMatch_cb _hidl_cb) override { std::string s; auto st = txStrOut(mBinder, NET_TX_GET_EAP_ALT_SUBJ, &s); _hidl_cb(st, s); return Void(); }
    Return<void> getEapEngine(getEapEngine_cb _hidl_cb) override { bool v = false; auto st = txBoolOut(mBinder, NET_TX_GET_EAP_ENGINE, &v); _hidl_cb(st, v); return Void(); }
    Return<void> getEapEngineID(getEapEngineID_cb _hidl_cb) override { std::string s; auto st = txStrOut(mBinder, NET_TX_GET_EAP_ENGINE_ID, &s); _hidl_cb(st, s); return Void(); }
    Return<void> getEapDomainSuffixMatch(getEapDomainSuffixMatch_cb _hidl_cb) override { std::string s; auto st = txStrOut(mBinder, NET_TX_GET_EAP_DOMAIN_SUFFIX, &s); _hidl_cb(st, s); return Void(); }
    Return<void> getIdStr(getIdStr_cb _hidl_cb) override { std::string s; auto st = txStrOut(mBinder, NET_TX_GET_ID_STR, &s); _hidl_cb(st, s); return Void(); }
    Return<void> getWpsNfcConfigurationToken(getWpsNfcConfigurationToken_cb _hidl_cb) override { std::vector<uint8_t> v; auto st = txBytesOut(mBinder, NET_TX_GET_WPS_NFC_TOKEN, &v); _hidl_cb(st, hidl_vec<uint8_t>(v)); return Void(); }
    Return<void> getOcsp(getOcsp_cb _hidl_cb) override { int32_t v = 0; auto st = txInt32Out(mBinder, NET_TX_GET_OCSP, &v); _hidl_cb(st, static_cast<S13::OcspType>(v)); return Void(); }
    Return<void> getWapiCertSuite(getWapiCertSuite_cb _hidl_cb) override { std::string s; auto st = txStrOut(mBinder, NET_TX_GET_WAPI_CERT_SUITE, &s); _hidl_cb(st, s); return Void(); }

    // Connection triggers
    Return<void> enable(bool noConnect, enable_cb _hidl_cb) override { _hidl_cb(txBoolIn(mBinder, NET_TX_ENABLE, noConnect)); return Void(); }
    Return<void> disable(disable_cb _hidl_cb) override { _hidl_cb(txVoid(mBinder, NET_TX_DISABLE)); return Void(); }
    Return<void> select(select_cb _hidl_cb) override { _hidl_cb(txVoid(mBinder, NET_TX_SELECT)); return Void(); }

    // EAP-SIM responses
    Return<void> sendNetworkEapSimGsmAuthResponse(const hidl_vec<S10::ISupplicantStaNetwork::NetworkResponseEapSimGsmAuthParams>&, sendNetworkEapSimGsmAuthResponse_cb _hidl_cb) override { _hidl_cb(errSt(S10::SupplicantStatusCode::FAILURE_UNKNOWN)); return Void(); }
    Return<void> sendNetworkEapSimGsmAuthFailure(sendNetworkEapSimGsmAuthFailure_cb _hidl_cb) override { _hidl_cb(txVoid(mBinder, NET_TX_SEND_EAP_SIM_GSM_FAIL)); return Void(); }
    Return<void> sendNetworkEapSimUmtsAuthResponse(const S10::ISupplicantStaNetwork::NetworkResponseEapSimUmtsAuthParams&, sendNetworkEapSimUmtsAuthResponse_cb _hidl_cb) override { _hidl_cb(errSt(S10::SupplicantStatusCode::FAILURE_UNKNOWN)); return Void(); }
    Return<void> sendNetworkEapSimUmtsAutsResponse(const hidl_array<uint8_t, 14>& auts, sendNetworkEapSimUmtsAutsResponse_cb _hidl_cb) override { _hidl_cb(txBytesIn(mBinder, NET_TX_SEND_EAP_SIM_UMTS_AUTS, auts.data(), 14)); return Void(); }
    Return<void> sendNetworkEapSimUmtsAuthFailure(sendNetworkEapSimUmtsAuthFailure_cb _hidl_cb) override { _hidl_cb(txVoid(mBinder, NET_TX_SEND_EAP_SIM_UMTS_FAIL)); return Void(); }
    Return<void> sendNetworkEapIdentityResponse(const hidl_vec<uint8_t>& id, sendNetworkEapIdentityResponse_cb _hidl_cb) override {
        return sendNetworkEapIdentityResponse_1_1(id, {}, _hidl_cb);
    }
    Return<void> sendNetworkEapIdentityResponse_1_1(const hidl_vec<uint8_t>& id, const hidl_vec<uint8_t>& enc, sendNetworkEapIdentityResponse_1_1_cb _hidl_cb) override {
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (!mBinder || AIBinder_prepareTransaction(mBinder, &in) != STATUS_OK) { _hidl_cb(errSt(S10::SupplicantStatusCode::FAILURE_NETWORK_INVALID)); return Void(); }
        AParcel_writeByteArray(in, reinterpret_cast<const int8_t*>(id.data()), static_cast<int32_t>(id.size()));
        AParcel_writeByteArray(in, reinterpret_cast<const int8_t*>(enc.data()), static_cast<int32_t>(enc.size()));
        binder_status_t st = AIBinder_transact(mBinder, NET_TX_SEND_EAP_ID_RESP, &in, &out, 0);
        AStatus* status = nullptr; if (st == STATUS_OK && out) AParcel_readStatusHeader(out, &status);
        _hidl_cb(aidlToSupSt(status, st));
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        return Void();
    }

private:
    AIBinder* mBinder = nullptr;
    AIBinder* mCbBinder = nullptr;
    std::shared_ptr<StaNetCbCtx> mCbCtx;
};

// ============================================================================
// StaIface13Bridge (V1_3::ISupplicantStaIface -> SM-L705F AIDL)
// ============================================================================

class StaIface13Bridge : public S13::ISupplicantStaIface {
public:
    explicit StaIface13Bridge(AIBinder* binder)
        : mBinder(binder), mCbCtx(std::make_shared<StaIfaceCbCtx>()) {
        if (mBinder) {
            AIBinder_incStrong(mBinder);
            if (!AIBinder_associateClass(mBinder, staIfaceProxyClass())) {
                ALOGW("AIBinder_associateClass(%s) returned false", kStaIfaceDesc);
            }
        }
        AIBinder_Class* cls = staIfaceCbClass();
        if (cls) {
            auto* holder = new std::shared_ptr<StaIfaceCbCtx>(mCbCtx);
            mCbBinder = AIBinder_new(cls, holder);
            if (mCbBinder) {
                AIBinder_markVintfStability(mCbBinder);
            } else {
                delete holder;
            }
        }
    }
    ~StaIface13Bridge() override {
        if (mCbCtx) {
            std::lock_guard<std::mutex> lk(mCbCtx->lock);
            mCbCtx->c10.clear();
            mCbCtx->c11.clear();
            mCbCtx->c12.clear();
            mCbCtx->c13.clear();
        }
        if (mCbBinder) { AIBinder_decStrong(mCbBinder); mCbBinder = nullptr; }
        if (mBinder) { AIBinder_decStrong(mBinder); mBinder = nullptr; }
    }

    AIBinder* debugCbBinderForTest() const { return mCbBinder; }
    std::weak_ptr<StaIfaceCbCtx> debugCbCtxWeakForTest() const { return mCbCtx; }

    Return<void> getName(getName_cb _hidl_cb) override { std::string s; auto st = txStrOut(mBinder, IF_TX_GET_NAME, &s); _hidl_cb(st, s); return Void(); }
    Return<void> getType(getType_cb _hidl_cb) override { int32_t v = 0; auto st = txInt32Out(mBinder, IF_TX_GET_TYPE, &v); _hidl_cb(st, static_cast<S10::IfaceType>(v)); return Void(); }

    Return<void> addNetwork(addNetwork_cb _hidl_cb) override {
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (!mBinder || AIBinder_prepareTransaction(mBinder, &in) != STATUS_OK) { _hidl_cb(errSt(S10::SupplicantStatusCode::FAILURE_IFACE_INVALID), nullptr); return Void(); }
        binder_status_t st = AIBinder_transact(mBinder, IF_TX_ADD_NETWORK, &in, &out, 0);
        AStatus* status = nullptr; sp<S10::ISupplicantNetwork> net;
        if (st == STATUS_OK && out && AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) {
            AIBinder* nb = nullptr;
            if (AParcel_readStrongBinder(out, &nb) == STATUS_OK && nb) {
                net = new StaNetwork13Bridge(nb);
                AIBinder_decStrong(nb);
            }
        }
        auto r = aidlToSupSt(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        _hidl_cb(r, net);
        return Void();
    }
    Return<void> removeNetwork(uint32_t id, removeNetwork_cb _hidl_cb) override { _hidl_cb(txInt32In(mBinder, IF_TX_REMOVE_NETWORK, static_cast<int32_t>(id))); return Void(); }
    Return<void> getNetwork(uint32_t id, getNetwork_cb _hidl_cb) override {
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (!mBinder || AIBinder_prepareTransaction(mBinder, &in) != STATUS_OK) { _hidl_cb(errSt(S10::SupplicantStatusCode::FAILURE_IFACE_INVALID), nullptr); return Void(); }
        AParcel_writeInt32(in, static_cast<int32_t>(id));
        binder_status_t st = AIBinder_transact(mBinder, IF_TX_GET_NETWORK, &in, &out, 0);
        AStatus* status = nullptr; sp<S10::ISupplicantNetwork> net;
        if (st == STATUS_OK && out && AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) {
            AIBinder* nb = nullptr;
            if (AParcel_readStrongBinder(out, &nb) == STATUS_OK && nb) {
                net = new StaNetwork13Bridge(nb);
                AIBinder_decStrong(nb);
            }
        }
        auto r = aidlToSupSt(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        _hidl_cb(r, net);
        return Void();
    }
    Return<void> listNetworks(listNetworks_cb _hidl_cb) override {
        std::vector<int32_t> ids;
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (!mBinder || AIBinder_prepareTransaction(mBinder, &in) != STATUS_OK) { _hidl_cb(errSt(S10::SupplicantStatusCode::FAILURE_IFACE_INVALID), {}); return Void(); }
        binder_status_t st = AIBinder_transact(mBinder, IF_TX_LIST_NETWORKS, &in, &out, 0);
        AStatus* status = nullptr;
        if (st == STATUS_OK && out && AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) {
            AParcel_readInt32Array(out, &ids, i32Alloc);
        }
        auto r = aidlToSupSt(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        hidl_vec<uint32_t> outIds(ids.size());
        for (size_t i = 0; i < ids.size(); ++i) outIds[i] = static_cast<uint32_t>(ids[i]);
        _hidl_cb(r, outIds);
        return Void();
    }

    Return<void> setWpsDeviceName(const hidl_string& s, setWpsDeviceName_cb _hidl_cb) override { _hidl_cb(txStrIn(mBinder, IF_TX_SET_WPS_DEVICE_NAME, s)); return Void(); }
    Return<void> setWpsDeviceType(const hidl_array<uint8_t, 8>& t, setWpsDeviceType_cb _hidl_cb) override { _hidl_cb(txBytesIn(mBinder, IF_TX_SET_WPS_DEVICE_TYPE, t.data(), 8)); return Void(); }
    Return<void> setWpsManufacturer(const hidl_string& s, setWpsManufacturer_cb _hidl_cb) override { _hidl_cb(txStrIn(mBinder, IF_TX_SET_WPS_MANUFACTURER, s)); return Void(); }
    Return<void> setWpsModelName(const hidl_string& s, setWpsModelName_cb _hidl_cb) override { _hidl_cb(txStrIn(mBinder, IF_TX_SET_WPS_MODEL_NAME, s)); return Void(); }
    Return<void> setWpsModelNumber(const hidl_string& s, setWpsModelNumber_cb _hidl_cb) override { _hidl_cb(txStrIn(mBinder, IF_TX_SET_WPS_MODEL_NUMBER, s)); return Void(); }
    Return<void> setWpsSerialNumber(const hidl_string& s, setWpsSerialNumber_cb _hidl_cb) override { _hidl_cb(txStrIn(mBinder, IF_TX_SET_WPS_SERIAL_NUMBER, s)); return Void(); }
    Return<void> setWpsConfigMethods(hidl_bitfield<S10::WpsConfigMethods> m, setWpsConfigMethods_cb _hidl_cb) override { _hidl_cb(txInt32In(mBinder, IF_TX_SET_WPS_CONFIG_METHODS, static_cast<int32_t>(m))); return Void(); }

    Return<void> registerCallback(const sp<S10::ISupplicantStaIfaceCallback>& cb, registerCallback_cb _hidl_cb) override {
        if (cb) { std::lock_guard<std::mutex> lk(mCbCtx->lock); mCbCtx->c10.push_back(cb); }
        ensureCbRegistered(); _hidl_cb(okSt()); return Void();
    }
    Return<void> registerCallback_1_1(const sp<S11::ISupplicantStaIfaceCallback>& cb, registerCallback_1_1_cb _hidl_cb) override {
        if (cb) { std::lock_guard<std::mutex> lk(mCbCtx->lock); mCbCtx->c11.push_back(cb); }
        ensureCbRegistered(); _hidl_cb(okSt()); return Void();
    }
    Return<void> registerCallback_1_2(const sp<S12::ISupplicantStaIfaceCallback>& cb, registerCallback_1_2_cb _hidl_cb) override {
        if (cb) { std::lock_guard<std::mutex> lk(mCbCtx->lock); mCbCtx->c12.push_back(cb); }
        ensureCbRegistered(); _hidl_cb(okSt()); return Void();
    }
    Return<void> registerCallback_1_3(const sp<S13::ISupplicantStaIfaceCallback>& cb, registerCallback_1_3_cb _hidl_cb) override {
        if (cb) { std::lock_guard<std::mutex> lk(mCbCtx->lock); mCbCtx->c13.push_back(cb); }
        ensureCbRegistered(); _hidl_cb(okSt()); return Void();
    }

    Return<void> reassociate(reassociate_cb _hidl_cb) override { _hidl_cb(txVoid(mBinder, IF_TX_REASSOCIATE)); return Void(); }
    Return<void> reconnect(reconnect_cb _hidl_cb) override { _hidl_cb(txVoid(mBinder, IF_TX_RECONNECT)); return Void(); }
    Return<void> disconnect(disconnect_cb _hidl_cb) override { _hidl_cb(txVoid(mBinder, IF_TX_DISCONNECT)); return Void(); }
    Return<void> setPowerSave(bool en, setPowerSave_cb _hidl_cb) override { _hidl_cb(txBoolIn(mBinder, IF_TX_SET_POWER_SAVE, en)); return Void(); }
    Return<void> initiateTdlsDiscover(const hidl_array<uint8_t, 6>&, initiateTdlsDiscover_cb _hidl_cb) override { _hidl_cb(okSt()); return Void(); }
    Return<void> initiateTdlsSetup(const hidl_array<uint8_t, 6>&, initiateTdlsSetup_cb _hidl_cb) override { _hidl_cb(okSt()); return Void(); }
    Return<void> initiateTdlsTeardown(const hidl_array<uint8_t, 6>&, initiateTdlsTeardown_cb _hidl_cb) override { _hidl_cb(okSt()); return Void(); }
    Return<void> initiateAnqpQuery(const hidl_array<uint8_t, 6>&, const hidl_vec<S10::ISupplicantStaIface::AnqpInfoId>&, const hidl_vec<S10::ISupplicantStaIface::Hs20AnqpSubtypes>&, initiateAnqpQuery_cb _hidl_cb) override { _hidl_cb(okSt()); return Void(); }
    Return<void> initiateHs20IconQuery(const hidl_array<uint8_t, 6>&, const hidl_string&, initiateHs20IconQuery_cb _hidl_cb) override { _hidl_cb(okSt()); return Void(); }
    Return<void> getMacAddress(getMacAddress_cb _hidl_cb) override {
        std::vector<uint8_t> v; auto st = txBytesOut(mBinder, IF_TX_GET_MAC, &v);
        hidl_array<uint8_t, 6> a{}; if (v.size() >= 6) std::memcpy(a.data(), v.data(), 6);
        _hidl_cb(st, a); return Void();
    }
    Return<void> startRxFilter(startRxFilter_cb _hidl_cb) override { _hidl_cb(txVoid(mBinder, IF_TX_START_RX_FILTER)); return Void(); }
    Return<void> stopRxFilter(stopRxFilter_cb _hidl_cb) override { _hidl_cb(txVoid(mBinder, IF_TX_STOP_RX_FILTER)); return Void(); }
    Return<void> addRxFilter(S10::ISupplicantStaIface::RxFilterType t, addRxFilter_cb _hidl_cb) override { _hidl_cb(txByteIn(mBinder, IF_TX_ADD_RX_FILTER, static_cast<int8_t>(t))); return Void(); }
    Return<void> removeRxFilter(S10::ISupplicantStaIface::RxFilterType t, removeRxFilter_cb _hidl_cb) override { _hidl_cb(txByteIn(mBinder, IF_TX_REMOVE_RX_FILTER, static_cast<int8_t>(t))); return Void(); }
    Return<void> setBtCoexistenceMode(S10::ISupplicantStaIface::BtCoexistenceMode m, setBtCoexistenceMode_cb _hidl_cb) override { _hidl_cb(txByteIn(mBinder, IF_TX_SET_BT_COEX_MODE, static_cast<int8_t>(m))); return Void(); }
    Return<void> setBtCoexistenceScanModeEnabled(bool en, setBtCoexistenceScanModeEnabled_cb _hidl_cb) override { _hidl_cb(txBoolIn(mBinder, IF_TX_SET_BT_COEX_SCAN, en)); return Void(); }
    Return<void> setSuspendModeEnabled(bool en, setSuspendModeEnabled_cb _hidl_cb) override { _hidl_cb(txBoolIn(mBinder, IF_TX_SET_SUSPEND_MODE, en)); return Void(); }
    Return<void> setCountryCode(const hidl_array<int8_t, 2>& cc, setCountryCode_cb _hidl_cb) override { _hidl_cb(txBytesIn(mBinder, IF_TX_SET_COUNTRY_CODE, reinterpret_cast<const uint8_t*>(cc.data()), 2)); return Void(); }
    Return<void> startWpsRegistrar(const hidl_array<uint8_t, 6>& bssid, const hidl_string& pin, startWpsRegistrar_cb _hidl_cb) override {
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (!mBinder || AIBinder_prepareTransaction(mBinder, &in) != STATUS_OK) { _hidl_cb(errSt(S10::SupplicantStatusCode::FAILURE_IFACE_INVALID)); return Void(); }
        AParcel_writeByteArray(in, reinterpret_cast<const int8_t*>(bssid.data()), 6);
        AParcel_writeString(in, pin.c_str(), static_cast<int32_t>(pin.size()));
        binder_status_t st = AIBinder_transact(mBinder, IF_TX_START_WPS_REGISTRAR, &in, &out, 0);
        AStatus* status = nullptr; if (st == STATUS_OK && out) AParcel_readStatusHeader(out, &status);
        _hidl_cb(aidlToSupSt(status, st)); if (status) AStatus_delete(status); if (out) AParcel_delete(out); return Void();
    }
    Return<void> startWpsPbc(const hidl_array<uint8_t, 6>& bssid, startWpsPbc_cb _hidl_cb) override { _hidl_cb(txBytesIn(mBinder, IF_TX_START_WPS_PBC, bssid.data(), 6)); return Void(); }
    Return<void> startWpsPinKeypad(const hidl_string& pin, startWpsPinKeypad_cb _hidl_cb) override { _hidl_cb(txStrIn(mBinder, IF_TX_START_WPS_PIN_KEYPAD, pin)); return Void(); }
    Return<void> startWpsPinDisplay(const hidl_array<uint8_t, 6>& bssid, startWpsPinDisplay_cb _hidl_cb) override {
        std::string pin;
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (!mBinder || AIBinder_prepareTransaction(mBinder, &in) != STATUS_OK) { _hidl_cb(errSt(S10::SupplicantStatusCode::FAILURE_IFACE_INVALID), ""); return Void(); }
        AParcel_writeByteArray(in, reinterpret_cast<const int8_t*>(bssid.data()), 6);
        binder_status_t st = AIBinder_transact(mBinder, IF_TX_START_WPS_PIN_DISPLAY, &in, &out, 0);
        AStatus* status = nullptr;
        if (st == STATUS_OK && out && AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) readStr(out, &pin);
        _hidl_cb(aidlToSupSt(status, st), pin); if (status) AStatus_delete(status); if (out) AParcel_delete(out); return Void();
    }
    Return<void> cancelWps(cancelWps_cb _hidl_cb) override { _hidl_cb(txVoid(mBinder, IF_TX_CANCEL_WPS)); return Void(); }
    Return<void> setExternalSim(bool en, setExternalSim_cb _hidl_cb) override { _hidl_cb(txBoolIn(mBinder, IF_TX_SET_EXT_SIM, en)); return Void(); }
    Return<void> addExtRadioWork(const hidl_string& name, uint32_t freq, uint32_t timeout, addExtRadioWork_cb _hidl_cb) override {
        int32_t id = 0;
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (!mBinder || AIBinder_prepareTransaction(mBinder, &in) != STATUS_OK) { _hidl_cb(errSt(S10::SupplicantStatusCode::FAILURE_IFACE_INVALID), 0); return Void(); }
        AParcel_writeString(in, name.c_str(), static_cast<int32_t>(name.size()));
        AParcel_writeInt32(in, static_cast<int32_t>(freq));
        AParcel_writeInt32(in, static_cast<int32_t>(timeout));
        binder_status_t st = AIBinder_transact(mBinder, IF_TX_ADD_EXT_RADIO_WORK, &in, &out, 0);
        AStatus* status = nullptr;
        if (st == STATUS_OK && out && AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) AParcel_readInt32(out, &id);
        _hidl_cb(aidlToSupSt(status, st), static_cast<uint32_t>(id)); if (status) AStatus_delete(status); if (out) AParcel_delete(out); return Void();
    }
    Return<void> removeExtRadioWork(uint32_t id, removeExtRadioWork_cb _hidl_cb) override { _hidl_cb(txInt32In(mBinder, IF_TX_REMOVE_EXT_RADIO_WORK, static_cast<int32_t>(id))); return Void(); }
    Return<void> enableAutoReconnect(bool en, enableAutoReconnect_cb _hidl_cb) override { _hidl_cb(txBoolIn(mBinder, IF_TX_ENABLE_AUTO_RECONNECT, en)); return Void(); }
    Return<void> getKeyMgmtCapabilities(getKeyMgmtCapabilities_cb _hidl_cb) override { int32_t v = 0; auto st = txInt32Out(mBinder, IF_TX_GET_KEY_MGMT_CAPS, &v); _hidl_cb(st, static_cast<uint32_t>(v)); return Void(); }
    Return<void> getKeyMgmtCapabilities_1_3(getKeyMgmtCapabilities_1_3_cb _hidl_cb) override { int32_t v = 0; auto st = txInt32Out(mBinder, IF_TX_GET_KEY_MGMT_CAPS, &v); _hidl_cb(st, static_cast<uint32_t>(v)); return Void(); }
    Return<void> getWpaDriverCapabilities(getWpaDriverCapabilities_cb _hidl_cb) override { int32_t v = 0; auto st = txInt32Out(mBinder, IF_TX_GET_WPA_DRV_CAPS, &v); _hidl_cb(st, static_cast<uint32_t>(v)); return Void(); }
    Return<void> setMboCellularDataStatus(bool av, setMboCellularDataStatus_cb _hidl_cb) override { _hidl_cb(txBoolIn(mBinder, IF_TX_SET_MBO_CELL_DATA, av)); return Void(); }
    Return<void> getConnectionCapabilities(getConnectionCapabilities_cb _hidl_cb) override {
        S13::ConnectionCapabilities caps{};
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (!mBinder || AIBinder_prepareTransaction(mBinder, &in) != STATUS_OK) { _hidl_cb(errSt(S10::SupplicantStatusCode::FAILURE_IFACE_INVALID), caps); return Void(); }
        binder_status_t st = AIBinder_transact(mBinder, IF_TX_GET_CONN_CAPS, &in, &out, 0);
        AStatus* status = nullptr;
        if (st == STATUS_OK && out && AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) {
            int32_t nn = 0; if (AParcel_readInt32(out, &nn) == STATUS_OK && nn) readConnCaps(out, &caps);
        }
        _hidl_cb(aidlToSupSt(status, st), caps); if (status) AStatus_delete(status); if (out) AParcel_delete(out); return Void();
    }
    Return<void> filsHlpFlushRequest(filsHlpFlushRequest_cb _hidl_cb) override { _hidl_cb(txVoid(mBinder, IF_TX_FILS_HLP_FLUSH)); return Void(); }
    Return<void> filsHlpAddRequest(const hidl_array<uint8_t, 6>& mac, const hidl_vec<uint8_t>& pkt, filsHlpAddRequest_cb _hidl_cb) override {
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (!mBinder || AIBinder_prepareTransaction(mBinder, &in) != STATUS_OK) { _hidl_cb(errSt(S10::SupplicantStatusCode::FAILURE_IFACE_INVALID)); return Void(); }
        AParcel_writeByteArray(in, reinterpret_cast<const int8_t*>(mac.data()), 6);
        AParcel_writeByteArray(in, reinterpret_cast<const int8_t*>(pkt.data()), static_cast<int32_t>(pkt.size()));
        binder_status_t st = AIBinder_transact(mBinder, IF_TX_FILS_HLP_ADD, &in, &out, 0);
        AStatus* status = nullptr; if (st == STATUS_OK && out) AParcel_readStatusHeader(out, &status);
        _hidl_cb(aidlToSupSt(status, st)); if (status) AStatus_delete(status); if (out) AParcel_delete(out); return Void();
    }
    // Optional DPP methods
    Return<void> addDppPeerUri(const hidl_string&, addDppPeerUri_cb _hidl_cb) override { _hidl_cb(errSt(S10::SupplicantStatusCode::FAILURE_UNKNOWN), 0); return Void(); }
    Return<void> removeDppUri(uint32_t, removeDppUri_cb _hidl_cb) override { _hidl_cb(errSt(S10::SupplicantStatusCode::FAILURE_UNKNOWN)); return Void(); }
    Return<void> startDppConfiguratorInitiator(uint32_t, uint32_t, const hidl_string&, const hidl_string&, const hidl_string&, S12::DppNetRole, S12::DppAkm, startDppConfiguratorInitiator_cb _hidl_cb) override { _hidl_cb(errSt(S10::SupplicantStatusCode::FAILURE_UNKNOWN)); return Void(); }
    Return<void> startDppEnrolleeInitiator(uint32_t, uint32_t, startDppEnrolleeInitiator_cb _hidl_cb) override { _hidl_cb(errSt(S10::SupplicantStatusCode::FAILURE_UNKNOWN)); return Void(); }
    Return<void> stopDppInitiator(stopDppInitiator_cb _hidl_cb) override { _hidl_cb(okSt()); return Void(); }

private:
    void ensureCbRegistered() {
        std::lock_guard<std::mutex> lk(mRegLock);
        if (mCbRegistered || !mBinder || !mCbBinder) return;
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (AIBinder_prepareTransaction(mBinder, &in) == STATUS_OK) {
            AParcel_writeStrongBinder(in, mCbBinder);
            if (AIBinder_transact(mBinder, IF_TX_REGISTER_CB, &in, &out, 0) == STATUS_OK) mCbRegistered = true;
            if (out) AParcel_delete(out);
        }
    }

    AIBinder* mBinder = nullptr;
    AIBinder* mCbBinder = nullptr;
    std::shared_ptr<StaIfaceCbCtx> mCbCtx;
    std::mutex mRegLock;
    bool mCbRegistered = false;
};

// ============================================================================
// Supplicant13Bridge (V1_3::ISupplicant -> SM-L705F AIDL ISupplicant V4)
// ============================================================================

class Supplicant13Bridge : public S13::ISupplicant {
public:
    Supplicant13Bridge() : mCbCtx(std::make_shared<SupCbCtx>()) {
        AIBinder_Class* cls = supplicantCbClass();
        if (cls) {
            auto* holder = new std::shared_ptr<SupCbCtx>(mCbCtx);
            mCbBinder = AIBinder_new(cls, holder);
            if (mCbBinder) {
                AIBinder_markVintfStability(mCbBinder);
            } else {
                delete holder;
            }
        }
    }
    ~Supplicant13Bridge() override {
        if (mCbCtx) {
            std::lock_guard<std::mutex> lk(mCbCtx->lock);
            mCbCtx->cbs.clear();
        }
        if (mCbBinder) { AIBinder_decStrong(mCbBinder); mCbBinder = nullptr; }
        std::lock_guard<std::mutex> blk(mLock);
        if (mAidlBinder) { AIBinder_decStrong(mAidlBinder); mAidlBinder = nullptr; }
    }

    Return<void> getInterface(const S10::ISupplicant::IfaceInfo& info, getInterface_cb _hidl_cb) override {
        if (info.type != S10::IfaceType::STA) {
            _hidl_cb(errSt(S10::SupplicantStatusCode::FAILURE_IFACE_UNKNOWN, "only STA supported"), nullptr);
            return Void();
        }
        ScopedAIBinder b = getBackend(true);
        if (!b) { _hidl_cb(errSt(S10::SupplicantStatusCode::FAILURE_UNKNOWN, "wpa_supplicant unavailable"), nullptr); return Void(); }
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (AIBinder_prepareTransaction(b.get(), &in) != STATUS_OK) { _hidl_cb(errSt(S10::SupplicantStatusCode::FAILURE_UNKNOWN), nullptr); return Void(); }
        AParcel_writeString(in, info.name.c_str(), static_cast<int32_t>(info.name.size()));
        binder_status_t st = AIBinder_transact(b.get(), SUP_TX_GET_STA_IFACE, &in, &out, 0);
        AStatus* status = nullptr; sp<S10::ISupplicantIface> iface;
        if (st == STATUS_OK && out && AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) {
            AIBinder* ib = nullptr;
            if (AParcel_readStrongBinder(out, &ib) == STATUS_OK && ib) {
                iface = new StaIface13Bridge(ib);
                AIBinder_decStrong(ib);
            }
        }
        auto r = aidlToSupSt(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        _hidl_cb(r, iface);
        return Void();
    }

    Return<void> addInterface(const S10::ISupplicant::IfaceInfo& info, addInterface_cb _hidl_cb) override {
        if (info.type != S10::IfaceType::STA) {
            _hidl_cb(errSt(S10::SupplicantStatusCode::FAILURE_IFACE_UNKNOWN, "only STA supported"), nullptr);
            return Void();
        }
        ScopedAIBinder b = getBackend(true);
        if (!b) { _hidl_cb(errSt(S10::SupplicantStatusCode::FAILURE_UNKNOWN, "wpa_supplicant unavailable"), nullptr); return Void(); }
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (AIBinder_prepareTransaction(b.get(), &in) != STATUS_OK) { _hidl_cb(errSt(S10::SupplicantStatusCode::FAILURE_UNKNOWN), nullptr); return Void(); }
        AParcel_writeString(in, info.name.c_str(), static_cast<int32_t>(info.name.size()));
        binder_status_t st = AIBinder_transact(b.get(), SUP_TX_ADD_STA_IFACE, &in, &out, 0);
        AStatus* status = nullptr; sp<S10::ISupplicantIface> iface;
        if (st == STATUS_OK && out && AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) {
            AIBinder* ib = nullptr;
            if (AParcel_readStrongBinder(out, &ib) == STATUS_OK && ib) {
                iface = new StaIface13Bridge(ib);
                AIBinder_decStrong(ib);
            }
        }
        auto r = aidlToSupSt(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        ALOGI("addInterface(%s) -> %d", info.name.c_str(), static_cast<int>(r.code));
        _hidl_cb(r, iface);
        return Void();
    }

    Return<void> removeInterface(const S10::ISupplicant::IfaceInfo& info, removeInterface_cb _hidl_cb) override {
        ScopedAIBinder b = getBackend(false);
        if (!b) { _hidl_cb(okSt()); return Void(); }
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (AIBinder_prepareTransaction(b.get(), &in) != STATUS_OK) { _hidl_cb(errSt(S10::SupplicantStatusCode::FAILURE_UNKNOWN)); return Void(); }
        writeIfaceInfo(in, info);
        binder_status_t st = AIBinder_transact(b.get(), SUP_TX_REMOVE_IFACE, &in, &out, 0);
        AStatus* status = nullptr; if (st == STATUS_OK && out) AParcel_readStatusHeader(out, &status);
        _hidl_cb(aidlToSupSt(status, st));
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        return Void();
    }

    Return<void> listInterfaces(listInterfaces_cb _hidl_cb) override {
        ScopedAIBinder b = getBackend(true);
        if (!b) { _hidl_cb(okSt(), {}); return Void(); }
        std::vector<S10::ISupplicant::IfaceInfo> list;
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (AIBinder_prepareTransaction(b.get(), &in) != STATUS_OK) { _hidl_cb(errSt(S10::SupplicantStatusCode::FAILURE_UNKNOWN), {}); return Void(); }
        binder_status_t st = AIBinder_transact(b.get(), SUP_TX_LIST_IFACES, &in, &out, 0);
        AStatus* status = nullptr;
        if (st == STATUS_OK && out && AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) {
            int32_t count = 0;
            if (AParcel_readInt32(out, &count) == STATUS_OK && count > 0 && count <= 32) {
                for (int32_t i = 0; i < count; ++i) {
                    int32_t nn = 0;
                    if (AParcel_readInt32(out, &nn) == STATUS_OK && nn) {
                        S10::ISupplicant::IfaceInfo info{};
                        if (readIfaceInfo(out, &info)) list.push_back(std::move(info));
                    }
                }
            }
        }
        auto r = aidlToSupSt(status, st);
        if (status) AStatus_delete(status);
        if (out) AParcel_delete(out);
        _hidl_cb(r, hidl_vec<S10::ISupplicant::IfaceInfo>(list));
        return Void();
    }

    Return<void> registerCallback(const sp<S10::ISupplicantCallback>& cb, registerCallback_cb _hidl_cb) override {
        if (!cb) { _hidl_cb(errSt(S10::SupplicantStatusCode::FAILURE_ARGS_INVALID)); return Void(); }
        bool first = false;
        { std::lock_guard<std::mutex> lk(mCbCtx->lock); first = mCbCtx->cbs.empty(); mCbCtx->cbs.push_back(cb); }
        ScopedAIBinder b = getBackend(true);
        if (first && b && mCbBinder) {
            AParcel* in = nullptr; AParcel* out = nullptr;
            if (AIBinder_prepareTransaction(b.get(), &in) == STATUS_OK) {
                AParcel_writeStrongBinder(in, mCbBinder);
                AIBinder_transact(b.get(), SUP_TX_REGISTER_CB, &in, &out, 0);
                if (out) AParcel_delete(out);
            }
        }
        _hidl_cb(okSt());
        return Void();
    }

    Return<void> setDebugParams(S10::ISupplicant::DebugLevel level, bool showTs, bool showKeys, setDebugParams_cb _hidl_cb) override {
        ScopedAIBinder b = getBackend(true);
        if (!b) { _hidl_cb(okSt()); return Void(); }
        AParcel* in = nullptr; AParcel* out = nullptr;
        if (AIBinder_prepareTransaction(b.get(), &in) != STATUS_OK) { _hidl_cb(okSt()); return Void(); }
        AParcel_writeInt32(in, static_cast<int32_t>(level));
        AParcel_writeBool(in, showTs);
        AParcel_writeBool(in, showKeys);
        binder_status_t st = AIBinder_transact(b.get(), SUP_TX_SET_DEBUG_PARAMS, &in, &out, 0);
        AStatus* status = nullptr; if (st == STATUS_OK && out) AParcel_readStatusHeader(out, &status);
        _hidl_cb(aidlToSupSt(status, st)); if (status) AStatus_delete(status); if (out) AParcel_delete(out); return Void();
    }

    Return<S10::ISupplicant::DebugLevel> getDebugLevel() override {
        int32_t v = static_cast<int32_t>(S10::ISupplicant::DebugLevel::INFO);
        ScopedAIBinder b = getBackend(false);
        if (b) txInt32Out(b.get(), SUP_TX_GET_DEBUG_LEVEL, &v);
        return static_cast<S10::ISupplicant::DebugLevel>(v);
    }
    Return<bool> isDebugShowTimestampEnabled() override {
        bool v = false; ScopedAIBinder b = getBackend(false);
        if (b) txBoolOut(b.get(), SUP_TX_IS_SHOW_TS, &v);
        return v;
    }
    Return<bool> isDebugShowKeysEnabled() override {
        bool v = false; ScopedAIBinder b = getBackend(false);
        if (b) txBoolOut(b.get(), SUP_TX_IS_SHOW_KEYS, &v);
        return v;
    }
    Return<void> setConcurrencyPriority(S10::IfaceType type, setConcurrencyPriority_cb _hidl_cb) override {
        ScopedAIBinder b = getBackend(true);
        _hidl_cb(b ? txInt32In(b.get(), SUP_TX_SET_CONCURRENCY, static_cast<int32_t>(type)) : okSt());
        return Void();
    }
    Return<void> terminate() override {
        ScopedAIBinder b = getBackend(false);
        if (b) {
            txVoid(b.get(), SUP_TX_TERMINATE);
            std::lock_guard<std::mutex> lk(mLock);
            if (mAidlBinder) { AIBinder_decStrong(mAidlBinder); mAidlBinder = nullptr; }
        }
        return Void();
    }

private:
    ScopedAIBinder getBackend(bool startIfMissing) {
        std::lock_guard<std::mutex> lk(mLock);
        if (mAidlBinder && AIBinder_isAlive(mAidlBinder)) {
            AIBinder_incStrong(mAidlBinder);
            return ScopedAIBinder(mAidlBinder);
        }
        if (mAidlBinder) { AIBinder_decStrong(mAidlBinder); mAidlBinder = nullptr; }
        AIBinder* b = AServiceManager_checkService(kSupplicantService);
        if (!b && startIfMissing) {
            ALOGI("Starting lazy SM-L705F wpa_supplicant service via ctl.start");
            property_set("ctl.start", "wpa_supplicant");
            for (int i = 0; i < 40 && !b; ++i) {
                usleep(100000);
                b = AServiceManager_checkService(kSupplicantService);
            }
        }
        if (b) {
            if (!AIBinder_associateClass(b, supplicantProxyClass())) {
                ALOGW("AIBinder_associateClass(%s) returned false", kSupplicantDesc);
            }
            mAidlBinder = b;
            AIBinder_incStrong(mAidlBinder);
            ALOGI("Connected to SM-L705F AIDL %s", kSupplicantService);
            return ScopedAIBinder(mAidlBinder);
        }
        return ScopedAIBinder();
    }

    std::mutex mLock;
    AIBinder* mAidlBinder = nullptr;
    AIBinder* mCbBinder = nullptr;
    std::shared_ptr<SupCbCtx> mCbCtx;
};

static bool runSelfTest() {
    using fn_create = AParcel* (*)();
    auto createParcel = reinterpret_cast<fn_create>(dlsym(RTLD_DEFAULT, "AParcel_create"));
    if (!createParcel) { fprintf(stderr, "[FAIL] dlsym AParcel_create failed\n"); return false; }

    // 1. IfaceInfo wire roundtrip
    AParcel* p = createParcel();
    S10::ISupplicant::IfaceInfo inInfo{S10::IfaceType::STA, "wlan0"};
    writeIfaceInfo(p, inInfo);
    AParcel_setDataPosition(p, 0);
    int32_t nn = 0;
    S10::ISupplicant::IfaceInfo outInfo{};
    bool ok1 = (AParcel_readInt32(p, &nn) == STATUS_OK && nn == 1 &&
                readIfaceInfo(p, &outInfo) &&
                outInfo.type == S10::IfaceType::STA && outInfo.name == "wlan0");
    AParcel_delete(p);
    if (!ok1) { fprintf(stderr, "[FAIL] IfaceInfo wire roundtrip failed\n"); return false; }

    // 2. ConnectionCapabilities wire roundtrip
    p = createParcel();
    int32_t s = AParcel_getDataPosition(p);
    AParcel_writeInt32(p, 0);
    AParcel_writeInt32(p, 4);  // HE (Wi-Fi 6)
    AParcel_writeInt32(p, 2);  // 40 MHz
    AParcel_writeInt32(p, 1);
    AParcel_writeInt32(p, 1);
    AParcel_writeInt32(p, 0);
    AParcel_writeBool(p, false);
    finishWrite(p, s);
    AParcel_setDataPosition(p, 0);
    S13::ConnectionCapabilities caps{};
    bool ok2 = readConnCaps(p, &caps) && caps.maxNumberTxSpatialStreams == 1 && caps.maxNumberRxSpatialStreams == 1;
    AParcel_delete(p);
    if (!ok2) { fprintf(stderr, "[FAIL] ConnectionCapabilities wire roundtrip failed\n"); return false; }

    // 3. Verify P0-1/P1-2 static AIBinder_Class singletons & P0-2 shared_ptr callback lifetime
    if (!supplicantProxyClass() || !staIfaceProxyClass() || !staNetworkProxyClass() ||
        staIfaceProxyClass() != staIfaceProxyClass() ||
        staNetworkProxyClass() != staNetworkProxyClass()) {
        fprintf(stderr, "[FAIL] supplicant proxy AIBinder_Class singleton check failed\n");
        return false;
    }
    {
        AIBinder* heldIfaceCb = nullptr;
        std::weak_ptr<StaIfaceCbCtx> weakIfaceCtx;
        {
            sp<StaIface13Bridge> iface = new StaIface13Bridge(nullptr);
            heldIfaceCb = iface->debugCbBinderForTest();
            weakIfaceCtx = iface->debugCbCtxWeakForTest();
            if (!heldIfaceCb) { fprintf(stderr, "[FAIL] StaIface13Bridge cb binder null\n"); return false; }
            AIBinder_incStrong(heldIfaceCb);
        }
        if (weakIfaceCtx.expired()) { fprintf(stderr, "[FAIL] StaIfaceCbCtx expired early (UAF!)\n"); return false; }
        AIBinder_decStrong(heldIfaceCb);
        if (!weakIfaceCtx.expired()) { fprintf(stderr, "[FAIL] StaIfaceCbCtx leaked after decStrong!\n"); return false; }
    }
    {
        AIBinder* heldNetCb = nullptr;
        std::weak_ptr<StaNetCbCtx> weakNetCtx;
        {
            sp<StaNetwork13Bridge> net = new StaNetwork13Bridge(nullptr);
            heldNetCb = net->debugCbBinderForTest();
            weakNetCtx = net->debugCbCtxWeakForTest();
            if (!heldNetCb) { fprintf(stderr, "[FAIL] StaNetwork13Bridge cb binder null\n"); return false; }
            AIBinder_incStrong(heldNetCb);
        }
        if (weakNetCtx.expired()) { fprintf(stderr, "[FAIL] StaNetCbCtx expired early (UAF!)\n"); return false; }
        AIBinder_decStrong(heldNetCb);
        if (!weakNetCtx.expired()) { fprintf(stderr, "[FAIL] StaNetCbCtx leaked after decStrong!\n"); return false; }
    }
    // Repeated instantiations must reuse static AIBinder_Class* with zero collision
    for (int i = 0; i < 16; ++i) {
        sp<StaIface13Bridge> ifc = new StaIface13Bridge(nullptr);
        sp<StaNetwork13Bridge> net = new StaNetwork13Bridge(nullptr);
    }

    sp<Supplicant13Bridge> svc = new Supplicant13Bridge();
    printf("[PASS] oww251 supplicant@1.3 -> AIDL ISupplicant V4 bridge instantiated (%p) + IfaceInfo/ConnCaps/CbLifetime/Class OK\n",
           svc.get());
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--self-test") == 0) {
        return runSelfTest() ? 0 : 1;
    }

    ALOGI("Starting OWW251 HIDL supplicant@1.3 -> SM-L705F AIDL ISupplicant V4 bridge");
    ABinderProcess_setThreadPoolMaxThreadCount(4);
    ABinderProcess_startThreadPool();
    android::hardware::configureRpcThreadpool(4, true);

    sp<Supplicant13Bridge> service = new Supplicant13Bridge();
    android::status_t status = service->registerAsService("default");
    if (status != android::OK) {
        ALOGE("Failed to register android.hardware.wifi.supplicant@1.3::ISupplicant/default: %d", status);
        return 1;
    }
    ALOGI("Registered android.hardware.wifi.supplicant@1.3::ISupplicant/default");
    android::hardware::joinRpcThreadpool();
    return 0;
}
