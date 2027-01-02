/*
 * HIDL android.hardware.radio@1.4::IRadio/slot1 +
 *      android.hardware.radio.config@1.1::IRadioConfig/default
 *   -> Samsung SM-L705F AIDL Radio V2 Bridge
 *
 * Target: China OPPO Watch X3 (OWW261_11_A.318, Android 11 ARM32) on
 *         Samsung Galaxy Watch Ultra (SM-L705F, Exynos W1000, Android 16 vendor).
 *
 * Wire protocol & 8/8 frozen package hashes verified directly against SM-L705F
 * /vendor/lib/android.hardware.radio.*-V2-ndk.so and AOSP AIDL V2 specs.
 */

#define LOG_TAG "oww261-radio-bridge"

#include <android/binder_ibinder.h>
#include <android/binder_manager.h>
#include <android/binder_parcel.h>
#include <android/binder_process.h>
#include <android/binder_stability.h>
#include <android/binder_status.h>

/* Compat for Clang 18+ (NDK r27) with AOSP VNDK30 HidlSupport.h:951 unqualified toString(size_t) */
#include <cstddef>
#include <string>
namespace android::hardware::details {
inline std::string toString(size_t v) { return std::to_string(v); }
}  // namespace android::hardware::details

#include <android/hardware/radio/1.4/IRadio.h>
#include <android/hardware/radio/1.4/IRadioIndication.h>
#include <android/hardware/radio/1.4/IRadioResponse.h>
#include <android/hardware/radio/config/1.1/IRadioConfig.h>
#include <android/hardware/radio/config/1.2/IRadioConfigIndication.h>
#include <android/hardware/radio/config/1.2/IRadioConfigResponse.h>
#include <hidl/HidlTransportSupport.h>
#include <log/log.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "radio_wire.h"

namespace {

using android::sp;
using android::hardware::hidl_bitfield;
using android::hardware::hidl_string;
using android::hardware::hidl_vec;
using android::hardware::Return;
using android::hardware::Void;

namespace R10 = android::hardware::radio::V1_0;
namespace R11 = android::hardware::radio::V1_1;
namespace R12 = android::hardware::radio::V1_2;
namespace R13 = android::hardware::radio::V1_3;
namespace R14 = android::hardware::radio::V1_4;
namespace C10 = android::hardware::radio::config::V1_0;
namespace C11 = android::hardware::radio::config::V1_1;
namespace C12 = android::hardware::radio::config::V1_2;

using namespace gw::radio;
namespace V2 = gw::radio::v2;

static constexpr int64_t kDefaultTimeoutMs = 30000;
static constexpr int64_t kApduTimeoutMs = 20000;

static int64_t steadyNowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

static R10::RadioResponseInfo toHidlRespInfo(const WireResponseInfo& in, int32_t fwSerial) {
    R10::RadioResponseInfo out{};
    out.type = static_cast<R10::RadioResponseType>(normalizeResponseTypeForHidl(in.type));
    out.serial = fwSerial;
    out.error = static_cast<R10::RadioError>(normalizeRadioErrorForHidl14(in.error));
    return out;
}

static R10::RadioResponseInfo makeErrorInfo(int32_t fwSerial, R10::RadioError err) {
    R10::RadioResponseInfo out{};
    out.type = R10::RadioResponseType::SOLICITED;
    out.serial = fwSerial;
    out.error = err;
    return out;
}

static R10::RadioIndicationType toHidlIndType(int32_t t) {
    return static_cast<R10::RadioIndicationType>(normalizeIndicationTypeForHidl(t));
}

static R14::CardStatus toHidlCardStatus14(const WireCardStatus& src) {
    R14::CardStatus dst{};
    auto& c10 = dst.base.base;
    c10.cardState = static_cast<R10::CardState>(src.cardState);
    c10.universalPinState = static_cast<R10::PinState>(src.universalPinState);
    const size_t appCount = std::min<size_t>(src.applications.size(), static_cast<size_t>(kHidlCardMaxApps));
    auto clampIdx = [appCount](int32_t idx) -> int32_t {
        return (idx >= 0 && static_cast<size_t>(idx) < appCount) ? idx : -1;
    };
    c10.gsmUmtsSubscriptionAppIndex = clampIdx(src.gsmUmtsSubscriptionAppIndex);
    c10.cdmaSubscriptionAppIndex = clampIdx(src.cdmaSubscriptionAppIndex);
    c10.imsSubscriptionAppIndex = clampIdx(src.imsSubscriptionAppIndex);
    c10.applications.resize(appCount);
    for (size_t i = 0; i < appCount; ++i) {
        const auto& a = src.applications[i];
        auto& da = c10.applications[i];
        da.appType = static_cast<R10::AppType>(a.appType);
        da.appState = static_cast<R10::AppState>(a.appState);
        /* Android 11 HIDL 1.0 PersoSubstate max enum is 24; clamp newer AIDL perso codes safely. */
        int32_t perso = (a.persoSubstate >= 0 && a.persoSubstate <= 24) ? a.persoSubstate : 0;
        da.persoSubstate = static_cast<R10::PersoSubstate>(perso);
        da.aidPtr = a.aidPtr;
        da.appLabelPtr = a.appLabelPtr;
        da.pin1Replaced = a.pin1Replaced ? 1 : 0;
        da.pin1 = static_cast<R10::PinState>(a.pin1);
        da.pin2 = static_cast<R10::PinState>(a.pin2);
    }
    dst.base.physicalSlotId = static_cast<uint32_t>(
        src.slotMap.physicalSlotId >= 0 ? src.slotMap.physicalSlotId : 0);
    dst.base.atr = src.atr;
    dst.base.iccid = src.iccid;
    dst.eid = src.eid;
    return dst;
}

static R10::IccIoResult toHidlIccIoResult(const WireIccIoResult& src) {
    R10::IccIoResult dst{};
    dst.sw1 = src.sw1;
    dst.sw2 = src.sw2;
    dst.simResponse = src.simResponse;
    return dst;
}

static R10::RadioCapability toHidlRadioCap(const WireRadioCapability& src) {
    R10::RadioCapability dst{};
    dst.session = src.session;
    dst.phase = static_cast<R10::RadioCapabilityPhase>(src.phase);
    dst.raf = static_cast<hidl_bitfield<R10::RadioAccessFamily>>(src.raf);
    dst.logicalModemUuid = src.logicalModemUuid;
    dst.status = static_cast<R10::RadioCapabilityStatus>(src.status);
    return dst;
}

static R12::CellIdentity toHidlCellIdentity12(const WireCellIdentity& src) {
    R12::CellIdentity dst{};
    dst.cellInfoType = R10::CellInfoType::NONE;
    if (src.tag == 1) {
        dst.cellInfoType = R10::CellInfoType::GSM;
        dst.cellIdentityGsm.resize(1);
        auto& g = dst.cellIdentityGsm[0];
        g.base.mcc = src.mcc;
        g.base.mnc = src.mnc;
        g.base.lac = src.lac;
        g.base.cid = src.cid;
        g.base.arfcn = src.arfcn;
        g.base.bsic = static_cast<uint8_t>(src.bsic);
        g.operatorNames.alphaLong = src.opNames.alphaLong;
        g.operatorNames.alphaShort = src.opNames.alphaShort;
    } else if (src.tag == 2) {
        dst.cellInfoType = R10::CellInfoType::WCDMA;
        dst.cellIdentityWcdma.resize(1);
        auto& w = dst.cellIdentityWcdma[0];
        w.base.mcc = src.mcc;
        w.base.mnc = src.mnc;
        w.base.lac = src.lac;
        w.base.cid = src.cid;
        w.base.psc = src.psc;
        w.base.uarfcn = src.arfcn;
        w.operatorNames.alphaLong = src.opNames.alphaLong;
        w.operatorNames.alphaShort = src.opNames.alphaShort;
    } else if (src.tag == 5) {
        dst.cellInfoType = R10::CellInfoType::LTE;
        dst.cellIdentityLte.resize(1);
        auto& l = dst.cellIdentityLte[0];
        l.base.mcc = src.mcc;
        l.base.mnc = src.mnc;
        l.base.ci = src.ci;
        l.base.pci = src.pci;
        l.base.tac = src.tac;
        l.base.earfcn = src.earfcn;
        l.bandwidth = src.bandwidth;
        l.operatorNames.alphaLong = src.opNames.alphaLong;
        l.operatorNames.alphaShort = src.opNames.alphaShort;
    }
    return dst;
}

static R12::VoiceRegStateResult toHidlVoiceReg12(const WireRegStateResult& src) {
    R12::VoiceRegStateResult dst{};
    dst.regState = static_cast<R10::RegState>(src.regState);
    dst.rat = src.rat;
    dst.cssSupported = false;
    dst.roamingIndicator = 0;
    dst.systemIsInPrl = 0;
    dst.defaultRoamingIndicator = 0;
    dst.reasonForDenial = src.reasonForDenial;
    dst.cellIdentity = toHidlCellIdentity12(src.cellIdentity);
    return dst;
}

static R14::DataRegStateResult toHidlDataReg14(const WireRegStateResult& src, int32_t maxActiveData) {
    R14::DataRegStateResult dst{};
    dst.base.regState = static_cast<R10::RegState>(src.regState);
    dst.base.rat = src.rat;
    dst.base.reasonDataDenied = src.reasonForDenial;
    /* Report cached PhoneCapability.maxActiveData (fallback 1) when registered, 0 when unregistered. */
    dst.base.maxDataCalls = (src.regState == 1 || src.regState == 5)
                                ? ((maxActiveData > 0) ? maxActiveData : 1)
                                : 0;
    dst.base.cellIdentity = toHidlCellIdentity12(src.cellIdentity);
    if (src.hasEutranInfo) {
        R14::LteVopsInfo vops{};
        vops.isVopsSupported = src.isVopsSupported;
        vops.isEmcBearerSupported = src.isEmcBearerSupported;
        dst.vopsInfo.lteVopsInfo(vops);
        dst.nrIndicators.isEndcAvailable = src.isEndcAvailable;
        dst.nrIndicators.isDcNrRestricted = src.isDcNrRestricted;
        dst.nrIndicators.isNrAvailable = src.isNrAvailable;
    } else if (src.rat == 14 || src.rat == 19) {
        /* HIDL 1.4 requires vopsInfo to be present when camped on LTE; default conservatively to false. */
        R14::LteVopsInfo vops{};
        vops.isVopsSupported = false;
        vops.isEmcBearerSupported = false;
        dst.vopsInfo.lteVopsInfo(vops);
    }
    return dst;
}

static R14::SignalStrength toHidlSignalStrength14(const WireSignalStrength& src) {
    R14::SignalStrength dst{};
    dst.gsm.signalStrength = static_cast<uint32_t>(src.gsmSignalStrength);
    dst.gsm.bitErrorRate = static_cast<uint32_t>(src.gsmBitErrorRate);
    dst.gsm.timingAdvance = src.gsmTimingAdvance;
    dst.wcdma.base.signalStrength = src.wcdmaSignalStrength;
    dst.wcdma.base.bitErrorRate = src.wcdmaBitErrorRate;
    dst.wcdma.rscp = static_cast<uint32_t>(src.wcdmaRscp);
    dst.wcdma.ecno = static_cast<uint32_t>(src.wcdmaEcno);
    dst.lte.signalStrength = static_cast<uint32_t>(src.lteSignalStrength);
    dst.lte.rsrp = static_cast<uint32_t>(src.lteRsrp);
    dst.lte.rsrq = static_cast<uint32_t>(src.lteRsrq);
    dst.lte.rssnr = src.lteRssnr;
    dst.lte.cqi = static_cast<uint32_t>(src.lteCqi);
    dst.lte.timingAdvance = static_cast<uint32_t>(src.lteTimingAdvance);
    dst.cdma.dbm = INT32_MAX;
    dst.cdma.ecio = INT32_MAX;
    dst.evdo.dbm = INT32_MAX;
    dst.evdo.ecio = INT32_MAX;
    dst.evdo.signalNoiseRatio = INT32_MAX;
    dst.tdscdma.rscp = INT32_MAX;
    dst.nr.ssRsrp = INT32_MAX;
    dst.nr.ssRsrq = INT32_MAX;
    dst.nr.ssSinr = INT32_MAX;
    dst.nr.csiRsrp = INT32_MAX;
    dst.nr.csiRsrq = INT32_MAX;
    dst.nr.csiSinr = INT32_MAX;
    return dst;
}

static R14::SetupDataCallResult toHidlDataCall14(const WireSetupDataCallResult& src) {
    R14::SetupDataCallResult dst{};
    dst.cause = static_cast<R14::DataCallFailCause>(src.cause);
    dst.suggestedRetryTime = static_cast<int32_t>(
        src.suggestedRetryTime > INT32_MAX ? INT32_MAX :
        (src.suggestedRetryTime < INT32_MIN ? -1 : src.suggestedRetryTime));
    dst.cid = src.cid;
    dst.active = static_cast<R14::DataConnActiveStatus>(src.active);
    dst.type = static_cast<R14::PdpProtocolType>(src.type);
    dst.ifname = src.ifname;
    dst.addresses.resize(src.addresses.size());
    for (size_t i = 0; i < src.addresses.size(); ++i) dst.addresses[i] = src.addresses[i];
    dst.dnses.resize(src.dnses.size());
    for (size_t i = 0; i < src.dnses.size(); ++i) dst.dnses[i] = src.dnses[i];
    dst.gateways.resize(src.gateways.size());
    for (size_t i = 0; i < src.gateways.size(); ++i) dst.gateways[i] = src.gateways[i];
    dst.pcscf.resize(src.pcscf.size());
    for (size_t i = 0; i < src.pcscf.size(); ++i) dst.pcscf[i] = src.pcscf[i];
    dst.mtu = (src.mtuV4 > 0) ? src.mtuV4 : src.mtuV6;
    return dst;
}

static std::string joinSpace(const std::vector<std::string>& items) {
    std::string out;
    for (size_t i = 0; i < items.size(); ++i) {
        if (i > 0) out.push_back(' ');
        out.append(items[i]);
    }
    return out;
}

static const char* pdpProtocolTypeToLegacyString(int32_t type) {
    switch (type) {
        case 0: return "IP";
        case 1: return "IPV6";
        case 2: return "IPV4V6";
        case 3: return "PPP";
        case 4: return "NON-IP";
        case 5: return "UNSTRUCTURED";
        default: return "IP";
    }
}

static R10::SetupDataCallResult toHidlDataCall10(const WireSetupDataCallResult& src) {
    R10::SetupDataCallResult dst{};
    dst.status = static_cast<R10::DataCallFailCause>(src.cause);
    dst.suggestedRetryTime = static_cast<int32_t>(
        src.suggestedRetryTime > INT32_MAX ? INT32_MAX :
        (src.suggestedRetryTime < INT32_MIN ? -1 : src.suggestedRetryTime));
    dst.cid = src.cid;
    dst.active = src.active;
    dst.type = pdpProtocolTypeToLegacyString(src.type);
    dst.ifname = src.ifname;
    dst.addresses = joinSpace(src.addresses);
    dst.dnses = joinSpace(src.dnses);
    dst.gateways = joinSpace(src.gateways);
    dst.pcscf = joinSpace(src.pcscf);
    dst.mtu = (src.mtuV4 > 0) ? src.mtuV4 : src.mtuV6;
    return dst;
}

static R12::Call toHidlCall12(const WireCall& src) {
    R12::Call dst{};
    dst.base.state = static_cast<R10::CallState>(src.state);
    dst.base.index = src.index;
    dst.base.toa = src.toa;
    dst.base.isMpty = src.isMpty;
    dst.base.isMT = src.isMT;
    dst.base.als = static_cast<uint8_t>(src.als);
    dst.base.isVoice = src.isVoice;
    dst.base.isVoicePrivacy = src.isVoicePrivacy;
    dst.base.number = src.number;
    dst.base.numberPresentation = static_cast<R10::CallPresentation>(src.numberPresentation);
    dst.base.name = src.name;
    dst.base.namePresentation = static_cast<R10::CallPresentation>(src.namePresentation);
    dst.base.uusInfo.resize(src.uusInfo.size());
    for (size_t i = 0; i < src.uusInfo.size(); ++i) {
        dst.base.uusInfo[i].uusType = static_cast<R10::UusType>(src.uusInfo[i].uusType);
        dst.base.uusInfo[i].uusDcs = static_cast<R10::UusDcs>(src.uusInfo[i].uusDcs);
        dst.base.uusInfo[i].uusData = src.uusInfo[i].uusData;
    }
    dst.audioQuality = static_cast<R12::AudioQuality>(src.audioQuality);
    return dst;
}

static WireDataProfileInfo fromHidlDataProfile14(const R14::DataProfileInfo& dp) {
    WireDataProfileInfo out{};
    out.profileId = static_cast<int32_t>(dp.profileId);
    out.apn = dp.apn.c_str();
    out.protocol = static_cast<int32_t>(dp.protocol);
    out.roamingProtocol = static_cast<int32_t>(dp.roamingProtocol);
    out.authType = static_cast<int32_t>(dp.authType);
    out.user = dp.user.c_str();
    out.password = dp.password.c_str();
    out.type = static_cast<int32_t>(dp.type);
    out.maxConnsTime = dp.maxConnsTime;
    out.maxConns = dp.maxConns;
    out.waitTime = dp.waitTime;
    out.enabled = dp.enabled;
    out.supportedApnTypesBitmap = static_cast<int32_t>(dp.supportedApnTypesBitmap);
    out.bearerBitmap = static_cast<int32_t>(dp.bearerBitmap);
    out.mtuV4 = dp.mtu;
    out.mtuV6 = dp.mtu;
    out.preferred = dp.preferred;
    out.persistent = dp.persistent;
    out.alwaysOn = false;
    return out;
}

static int32_t protocolStringToEnum(const std::string& p) {
    if (p == "IPV6") return 1;
    if (p == "IPV4V6") return 2;
    if (p == "PPP") return 3;
    return 0; /* IP */
}

static WireDataProfileInfo fromHidlDataProfile10(const R10::DataProfileInfo& dp) {
    WireDataProfileInfo out{};
    out.profileId = static_cast<int32_t>(dp.profileId);
    out.apn = dp.apn.c_str();
    out.protocol = protocolStringToEnum(dp.protocol.c_str());
    out.roamingProtocol = protocolStringToEnum(dp.roamingProtocol.c_str());
    out.authType = static_cast<int32_t>(dp.authType);
    out.user = dp.user.c_str();
    out.password = dp.password.c_str();
    out.type = static_cast<int32_t>(dp.type);
    out.maxConnsTime = dp.maxConnsTime;
    out.maxConns = dp.maxConns;
    out.waitTime = dp.waitTime;
    out.enabled = dp.enabled;
    out.supportedApnTypesBitmap = static_cast<int32_t>(dp.supportedApnTypesBitmap);
    out.bearerBitmap = static_cast<int32_t>(dp.bearerBitmap);
    out.mtuV4 = dp.mtu;
    out.mtuV6 = dp.mtu;
    out.preferred = false;
    out.persistent = false;
    out.alwaysOn = false;
    return out;
}

/* ---------- Framework Callback Holders ---------- */

struct RadioFrameworkCallbacks {
    uint64_t generation = 0;
    sp<R10::IRadioResponse> resp10;
    sp<R11::IRadioResponse> resp11;
    sp<R12::IRadioResponse> resp12;
    sp<R13::IRadioResponse> resp13;
    sp<R14::IRadioResponse> resp14;
    sp<R10::IRadioIndication> ind10;
    sp<R11::IRadioIndication> ind11;
    sp<R12::IRadioIndication> ind12;
    sp<R13::IRadioIndication> ind13;
    sp<R14::IRadioIndication> ind14;
};

struct ConfigFrameworkCallbacks {
    uint64_t generation = 0;
    sp<C10::IRadioConfigResponse> resp10;
    sp<C11::IRadioConfigResponse> resp11;
    sp<C12::IRadioConfigResponse> resp12;
    sp<C10::IRadioConfigIndication> ind10;
    sp<C11::IRadioConfigIndication> ind11;
    sp<C12::IRadioConfigIndication> ind12;
};

/* ---------- Core Bridge State (AIDL V2 <-> HIDL 1.4/Config 1.1) ---------- */

class RadioBridgeCore;

enum class EndpointState : uint8_t {
    Disconnected = 0,
    Connecting = 1,
    Ready = 2,
};

struct CoreLifetime {
    std::mutex lock;
    std::condition_variable cv;
    bool alive = true;
    uint32_t inFlight = 0;

    bool tryEnter() {
        std::lock_guard<std::mutex> g(lock);
        if (!alive) return false;
        ++inFlight;
        return true;
    }

    void leave() {
        std::lock_guard<std::mutex> g(lock);
        if (inFlight > 0) --inFlight;
        if (!alive && inFlight == 0) cv.notify_all();
    }

    void shutdownAndDrain() {
        std::unique_lock<std::mutex> g(lock);
        alive = false;
        cv.wait(g, [this]() { return inFlight == 0; });
    }
};

struct CoreScopeGuard {
    std::shared_ptr<CoreLifetime> life;
    bool entered = false;

    explicit CoreScopeGuard(const std::shared_ptr<CoreLifetime>& l) : life(l) {
        if (life) entered = life->tryEnter();
    }
    ~CoreScopeGuard() {
        if (entered && life) life->leave();
    }
};

struct EndpointCookie {
    std::shared_ptr<CoreLifetime> coreLife;
    RadioBridgeCore* core = nullptr;
    RadioDomain domain = RadioDomain::Sim;
    uint64_t vendorGen = 0;
};

struct DomainEndpoint {
    RadioBridgeCore* core = nullptr;
    RadioDomain domain = RadioDomain::Sim;
    const char* instanceName = "";
    const char* reqDesc = "";
    const char* respDesc = "";
    const char* indDesc = "";
    const char* pkgHash = "";
    uint32_t setRespTx = 0;
    uint32_t ackTx = 0;
    uint32_t cbAckTx = 0;

    AIBinder_Class* reqClass = nullptr;
    AIBinder_Class* respClass = nullptr;
    AIBinder_Class* indClass = nullptr;
    AIBinder_DeathRecipient* deathRecipient = nullptr;

    std::mutex connectLock; /* Serializes monitor vs request-thread connect attempts */
    std::mutex lock;
    EndpointState state = EndpointState::Disconnected;
    AIBinder* remote = nullptr;
    AIBinder* connectingRemote = nullptr;
    AIBinder* respBinder = nullptr;
    AIBinder* indBinder = nullptr;
    uint64_t vendorGen = 0;
    uint64_t connectingGen = 0;
    int64_t nextRetryMs = 0;
    int64_t backoffMs = 500;
    std::shared_ptr<EndpointCookie> activeDeathCookie;
    std::vector<std::shared_ptr<EndpointCookie>> retiredDeathCookies;
};

class RadioBridgeCore {
public:
    RadioBridgeCore() : coreLife_(std::make_shared<CoreLifetime>()) {
        initDomainMeta<RadioDomain::Config>(V2::kInstConfig, V2::kDescConfigReq, V2::kDescConfigResp,
                       V2::kDescConfigInd, V2::kHashConfig, V2::ConfigReq::k_setResponseFunctions, 0, 0);
        initDomainMeta<RadioDomain::Sim>(V2::kInstSim, V2::kDescSimReq, V2::kDescSimResp,
                       V2::kDescSimInd, V2::kHashSim, V2::SimReq::k_setResponseFunctions,
                       V2::SimReq::k_responseAcknowledgement, V2::SimResp::k_acknowledgeRequest);
        initDomainMeta<RadioDomain::Modem>(V2::kInstModem, V2::kDescModemReq, V2::kDescModemResp,
                       V2::kDescModemInd, V2::kHashModem, V2::ModemReq::k_setResponseFunctions,
                       V2::ModemReq::k_responseAcknowledgement, V2::ModemResp::k_acknowledgeRequest);
        initDomainMeta<RadioDomain::Network>(V2::kInstNetwork, V2::kDescNetReq, V2::kDescNetResp,
                       V2::kDescNetInd, V2::kHashNetwork, V2::NetReq::k_setResponseFunctions,
                       V2::NetReq::k_responseAcknowledgement, V2::NetResp::k_acknowledgeRequest);
        initDomainMeta<RadioDomain::Data>(V2::kInstData, V2::kDescDataReq, V2::kDescDataResp,
                       V2::kDescDataInd, V2::kHashData, V2::DataReq::k_setResponseFunctions,
                       V2::DataReq::k_responseAcknowledgement, V2::DataResp::k_acknowledgeRequest);
        initDomainMeta<RadioDomain::Voice>(V2::kInstVoice, V2::kDescVoiceReq, V2::kDescVoiceResp,
                       V2::kDescVoiceInd, V2::kHashVoice, V2::VoiceReq::k_setResponseFunctions,
                       V2::VoiceReq::k_responseAcknowledgement, V2::VoiceResp::k_acknowledgeRequest);
        initDomainMeta<RadioDomain::Messaging>(V2::kInstMessaging, V2::kDescMsgReq, V2::kDescMsgResp,
                       V2::kDescMsgInd, V2::kHashMessaging, V2::MsgReq::k_setResponseFunctions,
                       V2::MsgReq::k_responseAcknowledgement, V2::MsgResp::k_acknowledgeRequest);
    }

    ~RadioBridgeCore() {
        stopMonitor();
        coreLife_->shutdownAndDrain();
        for (size_t i = 0; i < static_cast<size_t>(RadioDomain::Count); ++i) {
            auto& ep = endpoints_[i];
            std::lock_guard<std::mutex> cg(ep.connectLock);
            AIBinder* rem = nullptr;
            AIBinder* connRem = nullptr;
            AIBinder* respB = nullptr;
            AIBinder* indB = nullptr;
            std::shared_ptr<EndpointCookie> dc;
            {
                std::lock_guard<std::mutex> g(ep.lock);
                ep.state = EndpointState::Disconnected;
                ep.connectingGen = 0;
                rem = ep.remote; ep.remote = nullptr;
                connRem = ep.connectingRemote; ep.connectingRemote = nullptr;
                respB = ep.respBinder; ep.respBinder = nullptr;
                indB = ep.indBinder; ep.indBinder = nullptr;
                dc = ep.activeDeathCookie;
                ep.activeDeathCookie.reset();
            }
            if (rem && ep.deathRecipient && dc) {
                (void)AIBinder_unlinkToDeath(rem, ep.deathRecipient, dc.get());
            }
            if (connRem && ep.deathRecipient && dc) {
                (void)AIBinder_unlinkToDeath(connRem, ep.deathRecipient, dc.get());
            }
            if (respB) AIBinder_decStrong(respB);
            if (indB) AIBinder_decStrong(indB);
            if (connRem) AIBinder_decStrong(connRem);
            if (rem) AIBinder_decStrong(rem);
            if (ep.deathRecipient) {
                AIBinder_DeathRecipient_delete(ep.deathRecipient);
                ep.deathRecipient = nullptr;
            }
        }
        {
            std::lock_guard<std::mutex> g(cbLock_);
            radioCbs_ = RadioFrameworkCallbacks{};
            configCbs_ = ConfigFrameworkCallbacks{};
        }
    }

    void startMonitor() {
        running_.store(true);
        for (size_t i = 0; i < static_cast<size_t>(RadioDomain::Count); ++i) {
            tryConnectDomain(endpoints_[i], true);
        }
        monitorThread_ = std::thread([this]() { monitorLoop(); });
    }

    void stopMonitor() {
        running_.store(false);
        if (monitorThread_.joinable()) {
            monitorThread_.join();
        }
    }

    void setRadioCallbacks(const sp<R10::IRadioResponse>& resp,
                           const sp<R10::IRadioIndication>& ind) {
        /* Perform HIDL castFrom() OUTSIDE cbLock_ to avoid remote IPC under lock. */
        RadioFrameworkCallbacks next{};
        next.resp10 = resp;
        next.resp11 = resp ? R11::IRadioResponse::castFrom(resp).withDefault(nullptr) : nullptr;
        next.resp12 = resp ? R12::IRadioResponse::castFrom(resp).withDefault(nullptr) : nullptr;
        next.resp13 = resp ? R13::IRadioResponse::castFrom(resp).withDefault(nullptr) : nullptr;
        next.resp14 = resp ? R14::IRadioResponse::castFrom(resp).withDefault(nullptr) : nullptr;
        next.ind10 = ind;
        next.ind11 = ind ? R11::IRadioIndication::castFrom(ind).withDefault(nullptr) : nullptr;
        next.ind12 = ind ? R12::IRadioIndication::castFrom(ind).withDefault(nullptr) : nullptr;
        next.ind13 = ind ? R13::IRadioIndication::castFrom(ind).withDefault(nullptr) : nullptr;
        next.ind14 = ind ? R14::IRadioIndication::castFrom(ind).withDefault(nullptr) : nullptr;

        uint64_t newGen = 0;
        {
            std::lock_guard<std::mutex> g(cbLock_);
            newGen = radioCbs_.generation + 1;
            next.generation = newGen;
            radioCbs_ = next;
        }
        ALOGI("HIDL IRadio callbacks registered (gen=%llu, r14=%d, i14=%d)",
              static_cast<unsigned long long>(newGen),
              next.resp14 != nullptr ? 1 : 0,
              next.ind14 != nullptr ? 1 : 0);

        /* P0-01: Replay genuine cached modem connection & radio state to newly attached RILJ. */
        if (next.ind10) {
            bool replayConnected = false;
            bool replayRadioState = false;
            int32_t stateVal = static_cast<int32_t>(R10::RadioState::UNAVAILABLE);
            bool modemReady = false;
            uint64_t curModemGen = 0;
            {
                auto& mep = endpoints_[static_cast<size_t>(RadioDomain::Modem)];
                std::lock_guard<std::mutex> g(mep.lock);
                modemReady = (mep.state == EndpointState::Ready && mep.remote != nullptr);
                curModemGen = mep.vendorGen;
            }
            {
                std::lock_guard<std::mutex> g(stateLock_);
                if (modemReady && curModemGen != 0) {
                    replayConnected = sawRilConnected_ && (rilConnectedGen_ == curModemGen);
                    if (hasRadioState_ && radioStateGen_ == curModemGen) {
                        replayRadioState = true;
                        stateVal = cachedRadioState_;
                    }
                }
            }
            if (replayConnected) {
                (void)next.ind10->rilConnected(R10::RadioIndicationType::UNSOLICITED).isOk();
            }
            if (replayRadioState) {
                (void)next.ind10->radioStateChanged(
                    R10::RadioIndicationType::UNSOLICITED,
                    static_cast<R10::RadioState>(stateVal)).isOk();
            } else if (!modemReady) {
                (void)next.ind10->radioStateChanged(
                    R10::RadioIndicationType::UNSOLICITED,
                    R10::RadioState::UNAVAILABLE).isOk();
            }
        }
    }

    void setConfigCallbacks(const sp<C10::IRadioConfigResponse>& resp,
                            const sp<C10::IRadioConfigIndication>& ind) {
        /* Perform HIDL castFrom() OUTSIDE cbLock_. */
        ConfigFrameworkCallbacks next{};
        next.resp10 = resp;
        next.resp11 = resp ? C11::IRadioConfigResponse::castFrom(resp).withDefault(nullptr) : nullptr;
        next.resp12 = resp ? C12::IRadioConfigResponse::castFrom(resp).withDefault(nullptr) : nullptr;
        next.ind10 = ind;
        next.ind11 = ind ? C11::IRadioConfigIndication::castFrom(ind).withDefault(nullptr) : nullptr;
        next.ind12 = ind ? C12::IRadioConfigIndication::castFrom(ind).withDefault(nullptr) : nullptr;

        uint64_t newGen = 0;
        {
            std::lock_guard<std::mutex> g(cbLock_);
            newGen = configCbs_.generation + 1;
            next.generation = newGen;
            configCbs_ = next;
        }
        ALOGI("HIDL IRadioConfig callbacks registered (gen=%llu, r12=%d, i12=%d)",
              static_cast<unsigned long long>(newGen),
              next.resp12 != nullptr ? 1 : 0,
              next.ind12 != nullptr ? 1 : 0);
    }

    RadioFrameworkCallbacks getRadioCallbacks() const {
        std::lock_guard<std::mutex> g(cbLock_);
        return radioCbs_;
    }

    ConfigFrameworkCallbacks getConfigCallbacks() const {
        std::lock_guard<std::mutex> g(cbLock_);
        return configCbs_;
    }

    std::vector<WireSimSlotStatus> getCachedSlots() const {
        std::lock_guard<std::mutex> g(slotLock_);
        return cachedSlots_;
    }

    void updateCachedSlots(const std::vector<WireSimSlotStatus>& slots) {
        std::lock_guard<std::mutex> g(slotLock_);
        cachedSlots_ = slots;
    }

    void clearCachedSlots() {
        std::lock_guard<std::mutex> g(slotLock_);
        cachedSlots_.clear();
    }

    void sendAidlAck(RadioDomain domain, uint64_t expectedGen) {
        auto& ep = endpoints_[static_cast<size_t>(domain)];
        if (ep.ackTx == 0 || expectedGen == 0) return;
        AIBinder* rem = nullptr;
        {
            std::lock_guard<std::mutex> g(ep.lock);
            if (ep.state == EndpointState::Ready && ep.vendorGen == expectedGen && ep.remote) {
                rem = ep.remote;
                AIBinder_incStrong(rem);
            } else if (ep.state == EndpointState::Connecting &&
                       ep.connectingGen == expectedGen &&
                       ep.connectingRemote) {
                rem = ep.connectingRemote;
                AIBinder_incStrong(rem);
            }
        }
        if (!rem) return;
        AParcel* in = nullptr;
        AParcel* out = nullptr;
        if (AIBinder_prepareTransaction(rem, &in) == STATUS_OK) {
            (void)AIBinder_transact(rem, ep.ackTx, &in, &out, FLAG_ONEWAY);
            if (out) AParcel_delete(out);
        }
        AIBinder_decStrong(rem);
    }

    /* One-shot best-effort close for an orphan logical channel whose open arrived late. */
    void closeOrphanLogicalChannel(uint64_t expectedSimGen, int32_t channelId) {
        if (channelId <= 0) return;
        auto& ep = endpoints_[static_cast<size_t>(RadioDomain::Sim)];
        uint64_t curGen = 0;
        AIBinder* rem = acquireRemote(ep, &curGen);
        if (!rem) return;
        if (curGen != expectedSimGen) {
            AIBinder_decStrong(rem);
            return;
        }
        int32_t closeSerial = nextInternalSerial_.fetch_add(1);
        if (closeSerial <= 0) closeSerial = 0x70000001;
        AParcel* in = nullptr;
        AParcel* out = nullptr;
        binder_status_t rc = AIBinder_prepareTransaction(rem, &in);
        if (rc == STATUS_OK) rc = AParcel_writeInt32(in, closeSerial);
        if (rc == STATUS_OK) rc = AParcel_writeInt32(in, channelId);
        if (rc == STATUS_OK) {
            rc = AIBinder_transact(rem, V2::SimReq::k_iccCloseLogicalChannel, &in, &out, FLAG_ONEWAY);
            if (out) AParcel_delete(out);
        } else if (in) {
            AParcel_delete(in);
        }
        AIBinder_decStrong(rem);
        ALOGW("Closed orphan UICC logical channel=%d on sim gen=%llu (rc=%d)",
              channelId, static_cast<unsigned long long>(expectedSimGen), rc);
    }

    /* Submit an asynchronous one-way AIDL request. On failure, completes immediately
     * with RADIO_NOT_AVAILABLE to the exact calling client generation so RILJ never hangs. */
    void submitRequest(RadioDomain domain,
                       int32_t fwSerial,
                       RequestKind kind,
                       uint32_t txCode,
                       int64_t timeoutMs,
                       const std::function<binder_status_t(AParcel*, int32_t)>& writer) {
        uint64_t cGen = (domain == RadioDomain::Config)
                            ? getConfigCallbacks().generation
                            : getRadioCallbacks().generation;
        auto& ep = endpoints_[static_cast<size_t>(domain)];
        uint64_t vGen = 0;
        AIBinder* rem = acquireRemote(ep, &vGen);
        if (!rem) {
            /* Serialized fast-connect attempt in case rild just came up */
            tryConnectDomain(ep, false);
            rem = acquireRemote(ep, &vGen);
        }
        if (!rem) {
            PendingRequest failed{fwSerial, 0, domain, kind, cGen, 0, 0};
            completeWithError(failed, R10::RadioError::RADIO_NOT_AVAILABLE);
            return;
        }

        int32_t vSerial = 0;
        if (!tracker_.insert(domain, fwSerial, kind, cGen, vGen, steadyNowMs(), timeoutMs, &vSerial)) {
            AIBinder_decStrong(rem);
            PendingRequest failed{fwSerial, 0, domain, kind, cGen, vGen, 0};
            completeWithError(failed, R10::RadioError::NO_MEMORY);
            return;
        }

        AParcel* in = nullptr;
        AParcel* out = nullptr;
        binder_status_t rc = AIBinder_prepareTransaction(rem, &in);
        if (rc == STATUS_OK) {
            rc = writer(in, vSerial);
        }
        if (rc == STATUS_OK) {
            rc = AIBinder_transact(rem, txCode, &in, &out, FLAG_ONEWAY);
            if (out) AParcel_delete(out);
        } else if (in) {
            AParcel_delete(in);
        }
        AIBinder_decStrong(rem);

        if (rc != STATUS_OK) {
            PendingRequest dropped{};
            if (tracker_.take(domain, vSerial, vGen, &dropped)) {
                completeWithError(dropped, R10::RadioError::RADIO_NOT_AVAILABLE);
            }
        }
    }

    /* Synthesize a typed error response for a failed/timed-out/dead-binder/malformed request,
     * strictly checking clientGeneration so a replaced client never receives another client's error. */
    void completeWithError(const PendingRequest& req, R10::RadioError err) {
        const RadioDomain domain = req.domain;
        const int32_t fwSerial = req.frameworkSerial;
        const RequestKind kind = req.kind;
        if (domain == RadioDomain::Config) {
            auto cbs = getConfigCallbacks();
            if (req.clientGeneration == 0 || cbs.generation != req.clientGeneration) return;
            auto info = makeErrorInfo(fwSerial, err);
            switch (kind) {
                case RequestKind::CfgGetSimSlotsStatus:
                    if (cbs.resp12) {
                        hidl_vec<C12::SimSlotStatus> empty;
                        (void)cbs.resp12->getSimSlotsStatusResponse_1_2(info, empty).isOk();
                    } else if (cbs.resp10) {
                        hidl_vec<C10::SimSlotStatus> empty;
                        (void)cbs.resp10->getSimSlotsStatusResponse(info, empty).isOk();
                    }
                    break;
                case RequestKind::CfgSetSimSlotsMapping:
                    if (cbs.resp10) (void)cbs.resp10->setSimSlotsMappingResponse(info).isOk();
                    break;
                case RequestKind::CfgGetPhoneCapability:
                    if (cbs.resp11) {
                        C11::PhoneCapability pc{};
                        (void)cbs.resp11->getPhoneCapabilityResponse(info, pc).isOk();
                    }
                    break;
                case RequestKind::CfgGetModemsConfig:
                    if (cbs.resp11) {
                        C11::ModemsConfig mc{};
                        (void)cbs.resp11->getModemsConfigResponse(info, mc).isOk();
                    }
                    break;
                case RequestKind::CfgSetModemsConfig:
                    if (cbs.resp11) (void)cbs.resp11->setModemsConfigResponse(info).isOk();
                    break;
                case RequestKind::CfgSetPreferredDataModem:
                    if (cbs.resp11) (void)cbs.resp11->setPreferredDataModemResponse(info).isOk();
                    break;
                default:
                    break;
            }
            return;
        }

        auto cbs = getRadioCallbacks();
        if (!cbs.resp10) return;
        if (req.clientGeneration == 0 || cbs.generation != req.clientGeneration) return;
        auto info = makeErrorInfo(fwSerial, err);
        switch (kind) {
            case RequestKind::SimGetIccCardStatus:
                if (cbs.resp14) {
                    R14::CardStatus cs{};
                    (void)cbs.resp14->getIccCardStatusResponse_1_4(info, cs).isOk();
                } else if (cbs.resp12) {
                    R12::CardStatus cs{};
                    (void)cbs.resp12->getIccCardStatusResponse_1_2(info, cs).isOk();
                } else {
                    R10::CardStatus cs{};
                    (void)cbs.resp10->getIccCardStatusResponse(info, cs).isOk();
                }
                break;
            case RequestKind::SimGetImsiForApp:
                (void)cbs.resp10->getIMSIForAppResponse(info, "").isOk();
                break;
            case RequestKind::SimIccOpenLogicalChannel: {
                hidl_vec<int8_t> empty;
                (void)cbs.resp10->iccOpenLogicalChannelResponse(info, -1, empty).isOk();
                break;
            }
            case RequestKind::SimIccCloseLogicalChannel:
                (void)cbs.resp10->iccCloseLogicalChannelResponse(info).isOk();
                break;
            case RequestKind::SimIccTransmitApduLogicalChannel: {
                R10::IccIoResult r{};
                (void)cbs.resp10->iccTransmitApduLogicalChannelResponse(info, r).isOk();
                break;
            }
            case RequestKind::SimIccTransmitApduBasicChannel: {
                R10::IccIoResult r{};
                (void)cbs.resp10->iccTransmitApduBasicChannelResponse(info, r).isOk();
                break;
            }
            case RequestKind::SimIccIoForApp: {
                R10::IccIoResult r{};
                (void)cbs.resp10->iccIOForAppResponse(info, r).isOk();
                break;
            }
            case RequestKind::SimRequestIccSimAuth: {
                R10::IccIoResult r{};
                (void)cbs.resp10->requestIccSimAuthenticationResponse(info, r).isOk();
                break;
            }
            case RequestKind::SimSupplyIccPinForApp:
                (void)cbs.resp10->supplyIccPinForAppResponse(info, -1).isOk();
                break;
            case RequestKind::SimSupplyIccPukForApp:
                (void)cbs.resp10->supplyIccPukForAppResponse(info, -1).isOk();
                break;
            case RequestKind::SimSupplyIccPin2ForApp:
                (void)cbs.resp10->supplyIccPin2ForAppResponse(info, -1).isOk();
                break;
            case RequestKind::SimSupplyIccPuk2ForApp:
                (void)cbs.resp10->supplyIccPuk2ForAppResponse(info, -1).isOk();
                break;
            case RequestKind::SimChangeIccPinForApp:
                (void)cbs.resp10->changeIccPinForAppResponse(info, -1).isOk();
                break;
            case RequestKind::SimChangeIccPin2ForApp:
                (void)cbs.resp10->changeIccPin2ForAppResponse(info, -1).isOk();
                break;
            case RequestKind::SimGetFacilityLockForApp:
                (void)cbs.resp10->getFacilityLockForAppResponse(info, 0).isOk();
                break;
            case RequestKind::SimSetFacilityLockForApp:
                (void)cbs.resp10->setFacilityLockForAppResponse(info, -1).isOk();
                break;
            case RequestKind::SimSetSimCardPower:
                (void)cbs.resp10->setSimCardPowerResponse(info).isOk();
                break;
            case RequestKind::SimSetSimCardPower11:
                if (cbs.resp11) (void)cbs.resp11->setSimCardPowerResponse_1_1(info).isOk();
                else (void)cbs.resp10->setSimCardPowerResponse(info).isOk();
                break;
            case RequestKind::SimSetUiccSubscription:
                (void)cbs.resp10->setUiccSubscriptionResponse(info).isOk();
                break;
            case RequestKind::SimReportStkServiceIsRunning:
                (void)cbs.resp10->reportStkServiceIsRunningResponse(info).isOk();
                break;
            case RequestKind::SimSendTerminalResponse:
                (void)cbs.resp10->sendTerminalResponseToSimResponse(info).isOk();
                break;
            case RequestKind::SimSendEnvelope:
                (void)cbs.resp10->sendEnvelopeResponse(info, "").isOk();
                break;
            case RequestKind::SimSendEnvelopeWithStatus: {
                R10::IccIoResult r{};
                (void)cbs.resp10->sendEnvelopeWithStatusResponse(info, r).isOk();
                break;
            }
            case RequestKind::ModemSetRadioPower:
                (void)cbs.resp10->setRadioPowerResponse(info).isOk();
                break;
            case RequestKind::ModemGetBasebandVersion:
                (void)cbs.resp10->getBasebandVersionResponse(info, "").isOk();
                break;
            case RequestKind::ModemGetDeviceIdentity:
                (void)cbs.resp10->getDeviceIdentityResponse(info, "", "", "", "").isOk();
                break;
            case RequestKind::ModemGetRadioCapability: {
                R10::RadioCapability rc{};
                (void)cbs.resp10->getRadioCapabilityResponse(info, rc).isOk();
                break;
            }
            case RequestKind::ModemSetRadioCapability: {
                R10::RadioCapability rc{};
                (void)cbs.resp10->setRadioCapabilityResponse(info, rc).isOk();
                break;
            }
            case RequestKind::ModemEnableModem:
                if (cbs.resp13) (void)cbs.resp13->enableModemResponse(info).isOk();
                break;
            case RequestKind::ModemGetModemStackStatus:
                if (cbs.resp13) (void)cbs.resp13->getModemStackStatusResponse(info, false).isOk();
                break;
            case RequestKind::ModemNvResetConfig:
                (void)cbs.resp10->nvResetConfigResponse(info).isOk();
                break;
            case RequestKind::ModemRequestShutdown:
                (void)cbs.resp10->requestShutdownResponse(info).isOk();
                break;
            case RequestKind::ModemSendDeviceState:
                (void)cbs.resp10->sendDeviceStateResponse(info).isOk();
                break;
            case RequestKind::NetGetVoiceRegState:
                if (cbs.resp12) {
                    R12::VoiceRegStateResult r{};
                    (void)cbs.resp12->getVoiceRegistrationStateResponse_1_2(info, r).isOk();
                } else {
                    R10::VoiceRegStateResult r{};
                    (void)cbs.resp10->getVoiceRegistrationStateResponse(info, r).isOk();
                }
                break;
            case RequestKind::NetGetDataRegState:
                if (cbs.resp14) {
                    R14::DataRegStateResult r{};
                    (void)cbs.resp14->getDataRegistrationStateResponse_1_4(info, r).isOk();
                } else if (cbs.resp12) {
                    R12::DataRegStateResult r{};
                    (void)cbs.resp12->getDataRegistrationStateResponse_1_2(info, r).isOk();
                } else {
                    R10::DataRegStateResult r{};
                    (void)cbs.resp10->getDataRegistrationStateResponse(info, r).isOk();
                }
                break;
            case RequestKind::NetGetOperator:
                (void)cbs.resp10->getOperatorResponse(info, "", "", "").isOk();
                break;
            case RequestKind::NetGetSignalStrength:
            case RequestKind::NetGetSignalStrength14:
                if (cbs.resp14) {
                    R14::SignalStrength ss{};
                    (void)cbs.resp14->getSignalStrengthResponse_1_4(info, ss).isOk();
                } else {
                    R10::SignalStrength ss{};
                    (void)cbs.resp10->getSignalStrengthResponse(info, ss).isOk();
                }
                break;
            case RequestKind::NetGetVoiceRadioTech:
                (void)cbs.resp10->getVoiceRadioTechnologyResponse(info, R10::RadioTechnology::UNKNOWN).isOk();
                break;
            case RequestKind::NetGetNetworkSelectionMode:
                (void)cbs.resp10->getNetworkSelectionModeResponse(info, false).isOk();
                break;
            case RequestKind::NetSetNetworkSelectionAuto:
                (void)cbs.resp10->setNetworkSelectionModeAutomaticResponse(info).isOk();
                break;
            case RequestKind::NetSetNetworkSelectionManual:
                (void)cbs.resp10->setNetworkSelectionModeManualResponse(info).isOk();
                break;
            case RequestKind::NetGetPreferredNetworkType:
                (void)cbs.resp10->getPreferredNetworkTypeResponse(info, R10::PreferredNetworkType::GSM_WCDMA).isOk();
                break;
            case RequestKind::NetSetPreferredNetworkType:
                (void)cbs.resp10->setPreferredNetworkTypeResponse(info).isOk();
                break;
            case RequestKind::NetGetPreferredNetworkTypeBitmap:
                if (cbs.resp14) (void)cbs.resp14->getPreferredNetworkTypeBitmapResponse(info, 0).isOk();
                break;
            case RequestKind::NetSetPreferredNetworkTypeBitmap:
                if (cbs.resp14) (void)cbs.resp14->setPreferredNetworkTypeBitmapResponse(info).isOk();
                break;
            case RequestKind::NetGetImsRegState:
                (void)cbs.resp10->getImsRegistrationStateResponse(info, false, R10::RadioTechnologyFamily::THREE_GPP).isOk();
                break;
            case RequestKind::NetSetLocationUpdates:
                (void)cbs.resp10->setLocationUpdatesResponse(info).isOk();
                break;
            case RequestKind::NetSetIndicationFilter:
                (void)cbs.resp10->setIndicationFilterResponse(info).isOk();
                break;
            case RequestKind::NetSetIndicationFilter12:
                if (cbs.resp12) (void)cbs.resp12->setIndicationFilterResponse(info).isOk();
                else (void)cbs.resp10->setIndicationFilterResponse(info).isOk();
                break;
            case RequestKind::NetSetCellInfoListRate:
                (void)cbs.resp10->setCellInfoListRateResponse(info).isOk();
                break;
            case RequestKind::NetStopNetworkScan:
                if (cbs.resp11) (void)cbs.resp11->stopNetworkScanResponse(info).isOk();
                break;
            case RequestKind::DataSetupDataCall10:
            case RequestKind::DataSetupDataCall12:
            case RequestKind::DataSetupDataCall14:
                if (cbs.resp14) {
                    R14::SetupDataCallResult dc{};
                    (void)cbs.resp14->setupDataCallResponse_1_4(info, dc).isOk();
                } else {
                    R10::SetupDataCallResult dc{};
                    (void)cbs.resp10->setupDataCallResponse(info, dc).isOk();
                }
                break;
            case RequestKind::DataDeactivateDataCall:
                (void)cbs.resp10->deactivateDataCallResponse(info).isOk();
                break;
            case RequestKind::DataGetDataCallList:
                if (cbs.resp14) {
                    hidl_vec<R14::SetupDataCallResult> empty;
                    (void)cbs.resp14->getDataCallListResponse_1_4(info, empty).isOk();
                } else {
                    hidl_vec<R10::SetupDataCallResult> empty;
                    (void)cbs.resp10->getDataCallListResponse(info, empty).isOk();
                }
                break;
            case RequestKind::DataSetInitialAttachApn:
                (void)cbs.resp10->setInitialAttachApnResponse(info).isOk();
                break;
            case RequestKind::DataSetDataProfile:
                (void)cbs.resp10->setDataProfileResponse(info).isOk();
                break;
            case RequestKind::DataSetDataAllowed:
                (void)cbs.resp10->setDataAllowedResponse(info).isOk();
                break;
            case RequestKind::VoiceGetCurrentCalls:
                if (cbs.resp12) {
                    hidl_vec<R12::Call> empty;
                    (void)cbs.resp12->getCurrentCallsResponse_1_2(info, empty).isOk();
                } else {
                    hidl_vec<R10::Call> empty;
                    (void)cbs.resp10->getCurrentCallsResponse(info, empty).isOk();
                }
                break;
            case RequestKind::VoiceDial:
                (void)cbs.resp10->dialResponse(info).isOk();
                break;
            case RequestKind::VoiceAcceptCall:
                (void)cbs.resp10->acceptCallResponse(info).isOk();
                break;
            case RequestKind::VoiceRejectCall:
                (void)cbs.resp10->rejectCallResponse(info).isOk();
                break;
            case RequestKind::VoiceHangup:
                (void)cbs.resp10->hangupConnectionResponse(info).isOk();
                break;
            case RequestKind::VoiceHangupWaiting:
                (void)cbs.resp10->hangupWaitingOrBackgroundResponse(info).isOk();
                break;
            case RequestKind::VoiceHangupForeground:
                (void)cbs.resp10->hangupForegroundResumeBackgroundResponse(info).isOk();
                break;
            case RequestKind::VoiceSwitchCalls:
                (void)cbs.resp10->switchWaitingOrHoldingAndActiveResponse(info).isOk();
                break;
            case RequestKind::VoiceConference:
                (void)cbs.resp10->conferenceResponse(info).isOk();
                break;
            case RequestKind::VoiceGetLastCallFailCause: {
                R10::LastCallFailCauseInfo fci{};
                (void)cbs.resp10->getLastCallFailCauseResponse(info, fci).isOk();
                break;
            }
            case RequestKind::VoiceGetMute:
                (void)cbs.resp10->getMuteResponse(info, false).isOk();
                break;
            case RequestKind::VoiceSetMute:
                (void)cbs.resp10->setMuteResponse(info).isOk();
                break;
            case RequestKind::VoiceSendDtmf:
                (void)cbs.resp10->sendDtmfResponse(info).isOk();
                break;
            case RequestKind::VoiceStartDtmf:
                (void)cbs.resp10->startDtmfResponse(info).isOk();
                break;
            case RequestKind::VoiceStopDtmf:
                (void)cbs.resp10->stopDtmfResponse(info).isOk();
                break;
            case RequestKind::MsgSendSms: {
                R10::SendSmsResult r{};
                (void)cbs.resp10->sendSmsResponse(info, r).isOk();
                break;
            }
            case RequestKind::MsgSendSmsExpectMore: {
                R10::SendSmsResult r{};
                (void)cbs.resp10->sendSMSExpectMoreResponse(info, r).isOk();
                break;
            }
            case RequestKind::MsgAckLastGsmSms:
                (void)cbs.resp10->acknowledgeLastIncomingGsmSmsResponse(info).isOk();
                break;
            case RequestKind::MsgGetSmscAddress:
                (void)cbs.resp10->getSmscAddressResponse(info, "").isOk();
                break;
            case RequestKind::MsgSetSmscAddress:
                (void)cbs.resp10->setSmscAddressResponse(info).isOk();
                break;
            case RequestKind::MsgReportSmsMemoryStatus:
                (void)cbs.resp10->reportSmsMemoryStatusResponse(info).isOk();
                break;
            case RequestKind::MsgDeleteSmsOnSim:
                (void)cbs.resp10->deleteSmsOnSimResponse(info).isOk();
                break;
            default:
                break;
        }
    }

    /* ---------- AIDL Response & Indication Dispatchers ---------- */

    static binder_status_t writeInterfaceMetadata(transaction_code_t code,
                                                  const char* hash,
                                                  AParcel* out) {
        if (code == V2::kTxGetInterfaceVersion) {
            AStatus* ok = AStatus_newOk();
            AParcel_writeStatusHeader(out, ok);
            AStatus_delete(ok);
            return AParcel_writeInt32(out, V2::kInterfaceVersion);
        }
        if (code == V2::kTxGetInterfaceHash) {
            AStatus* ok = AStatus_newOk();
            AParcel_writeStatusHeader(out, ok);
            AStatus_delete(ok);
            return parcel::writeString(out, hash);
        }
        return STATUS_UNKNOWN_TRANSACTION;
    }

    bool isGenCurrent(const DomainEndpoint& ep, uint64_t cookieGen) const {
        std::lock_guard<std::mutex> g(const_cast<std::mutex&>(ep.lock));
        if (cookieGen == 0) return false;
        return (ep.state == EndpointState::Ready && ep.vendorGen == cookieGen) ||
               (ep.state == EndpointState::Connecting && ep.connectingGen == cookieGen);
    }

    binder_status_t handleResponse(EndpointCookie* cookie, transaction_code_t code, const AParcel* in, AParcel* out) {
        auto* ep = &endpoints_[static_cast<size_t>(cookie->domain)];
        if (code == V2::kTxGetInterfaceVersion || code == V2::kTxGetInterfaceHash) {
            return writeInterfaceMetadata(code, ep->pkgHash, out);
        }

        if (!isGenCurrent(*ep, cookie->vendorGen)) {
            return STATUS_OK; /* Ignore stale callback binder from an earlier vendor generation */
        }

        /* Handle intermediate acknowledgeRequest(int32 serial) without consuming the request */
        if (ep->cbAckTx != 0 && code == ep->cbAckTx) {
            int32_t vSerial = 0;
            if (AParcel_readInt32(in, &vSerial) != STATUS_OK) return STATUS_BAD_VALUE;
            PendingRequest req{};
            if (tracker_.peek(ep->domain, vSerial, cookie->vendorGen, &req)) {
                auto cbs = getRadioCallbacks();
                if (cbs.resp10 && cbs.generation == req.clientGeneration) {
                    (void)cbs.resp10->acknowledgeRequest(req.frameworkSerial).isOk();
                }
            }
            return STATUS_OK;
        }

        WireResponseInfo winfo{};
        binder_status_t rc = parcel::readResponseInfo(in, &winfo, true);
        if (rc != STATUS_OK) {
            ALOGW("Domain %u resp tx=%u: failed to parse RadioResponseInfo (rc=%d)",
                  static_cast<unsigned>(ep->domain), static_cast<unsigned>(code), rc);
            return rc;
        }

        /* P0-03: SOLICITED_ACK is an intermediate acknowledgement; never consume the pending request. */
        if (winfo.type == kRespSolicitedAck) {
            PendingRequest req{};
            if (tracker_.peek(ep->domain, winfo.serial, cookie->vendorGen, &req)) {
                auto cbs = getRadioCallbacks();
                if (cbs.resp10 && cbs.generation == req.clientGeneration) {
                    (void)cbs.resp10->acknowledgeRequest(req.frameworkSerial).isOk();
                }
            }
            return STATUS_OK;
        }

        /* Validate expected response transaction against the pending RequestKind BEFORE consuming or ACKing. */
        PendingRequest peeked{};
        if (!tracker_.peek(ep->domain, winfo.serial, cookie->vendorGen, &peeked)) {
            if (responseNeedsAidlAck(winfo.type)) {
                sendAidlAck(ep->domain, cookie->vendorGen);
            }
            /* P1-03: Check if this is a late response for a timed-out/abandoned iccOpenLogicalChannel. */
            if (ep->domain == RadioDomain::Sim &&
                code == V2::SimResp::k_iccOpenLogicalChannelResponse &&
                orphanOpens_.consume(cookie->vendorGen, winfo.serial)) {
                int32_t chan = -1;
                if (winfo.error == kErrNone && AParcel_readInt32(in, &chan) == STATUS_OK && chan > 0) {
                    closeOrphanLogicalChannel(cookie->vendorGen, chan);
                }
            }
            return STATUS_OK;
        }

        const uint32_t expTx = expectedResponseTx(peeked.kind);
        if (expTx != 0 && expTx != code) {
            ALOGW("Domain %u serial=%d tx mismatch: got=%u expected=%u (kind=%u); preserving pending request",
                  static_cast<unsigned>(ep->domain), winfo.serial,
                  static_cast<unsigned>(code), static_cast<unsigned>(expTx),
                  static_cast<unsigned>(peeked.kind));
            return STATUS_BAD_VALUE;
        }

        PendingRequest req{};
        if (!tracker_.take(ep->domain, winfo.serial, cookie->vendorGen, &req)) {
            if (responseNeedsAidlAck(winfo.type)) {
                sendAidlAck(ep->domain, cookie->vendorGen);
            }
            /* Raced with timeout: if takeExpired moved this open to orphanOpens_, close leaked channel. */
            if (ep->domain == RadioDomain::Sim &&
                code == V2::SimResp::k_iccOpenLogicalChannelResponse &&
                orphanOpens_.consume(cookie->vendorGen, winfo.serial)) {
                int32_t chan = -1;
                if (winfo.error == kErrNone && AParcel_readInt32(in, &chan) == STATUS_OK && chan > 0) {
                    closeOrphanLogicalChannel(cookie->vendorGen, chan);
                }
            }
            return STATUS_OK;
        }

        /* P1-05: Send generation-bound ACK only after validating expected tx & claiming exact-once ownership. */
        if (responseNeedsAidlAck(winfo.type)) {
            sendAidlAck(ep->domain, cookie->vendorGen);
        }

        auto hinfo = toHidlRespInfo(winfo, req.frameworkSerial);

        if (ep->domain == RadioDomain::Config) {
            auto cbs = getConfigCallbacks();
            if (cbs.generation != req.clientGeneration) return STATUS_OK;
            binder_status_t drc = dispatchConfigResponse(code, in, hinfo, cbs);
            if (drc != STATUS_OK) {
                ALOGW("Config resp tx=%u payload decode failed (rc=%d); delivering INVALID_RESPONSE",
                      static_cast<unsigned>(code), drc);
                completeWithError(req, R10::RadioError::INVALID_RESPONSE);
            }
            return STATUS_OK;
        }

        auto cbs = getRadioCallbacks();
        if (!cbs.resp10 || cbs.generation != req.clientGeneration) {
            /* P1-03: Client callback was replaced while openLogicalChannel was in flight -> close orphan. */
            if (req.kind == RequestKind::SimIccOpenLogicalChannel && winfo.error == kErrNone) {
                int32_t chan = -1;
                if (AParcel_readInt32(in, &chan) == STATUS_OK && chan > 0) {
                    closeOrphanLogicalChannel(cookie->vendorGen, chan);
                }
            }
            return STATUS_OK;
        }

        binder_status_t drc = STATUS_OK;
        switch (ep->domain) {
            case RadioDomain::Sim:
                drc = dispatchSimResponse(code, in, hinfo, req, cbs);
                break;
            case RadioDomain::Modem:
                drc = dispatchModemResponse(code, in, hinfo, cbs);
                break;
            case RadioDomain::Network:
                drc = dispatchNetworkResponse(code, in, hinfo, req, cbs);
                break;
            case RadioDomain::Data:
                drc = dispatchDataResponse(code, in, hinfo, cbs);
                break;
            case RadioDomain::Voice:
                drc = dispatchVoiceResponse(code, in, hinfo, cbs);
                break;
            case RadioDomain::Messaging:
                drc = dispatchMessagingResponse(code, in, hinfo, cbs);
                break;
            default:
                break;
        }
        /* P0-03: Guarantee exact-once typed completion even when a terminal response payload is malformed. */
        if (drc != STATUS_OK) {
            ALOGW("Domain %u resp tx=%u payload decode failed (rc=%d); delivering INVALID_RESPONSE",
                  static_cast<unsigned>(ep->domain), static_cast<unsigned>(code), drc);
            completeWithError(req, R10::RadioError::INVALID_RESPONSE);
        }
        return STATUS_OK;
    }

    binder_status_t handleIndication(EndpointCookie* cookie, transaction_code_t code, const AParcel* in, AParcel* out) {
        auto* ep = &endpoints_[static_cast<size_t>(cookie->domain)];
        if (code == V2::kTxGetInterfaceVersion || code == V2::kTxGetInterfaceHash) {
            return writeInterfaceMetadata(code, ep->pkgHash, out);
        }

        if (!isGenCurrent(*ep, cookie->vendorGen)) {
            return STATUS_OK; /* Ignore stale indication binder from earlier vendor generation */
        }

        int32_t rawIndType = 0;
        if (AParcel_readInt32(in, &rawIndType) != STATUS_OK) return STATUS_BAD_VALUE;
        if (indicationNeedsAidlAck(rawIndType)) {
            sendAidlAck(ep->domain, cookie->vendorGen);
        }
        auto htype = toHidlIndType(rawIndType);

        if (ep->domain == RadioDomain::Config) {
            if (code == V2::ConfigInd::k_simSlotsStatusChanged) {
                std::vector<WireSimSlotStatus> slots;
                if (parcel::readSimSlotStatusVec(in, &slots) != STATUS_OK) return STATUS_BAD_VALUE;
                updateCachedSlots(slots);
                auto cbs = getConfigCallbacks();
                if (cbs.ind12) {
                    hidl_vec<C12::SimSlotStatus> out12(slots.size());
                    for (size_t i = 0; i < slots.size(); ++i) {
                        auto v = flattenSimSlotStatus(slots[i]);
                        out12[i].base.cardState = static_cast<R10::CardState>(v.cardState);
                        out12[i].base.slotState = static_cast<C10::SlotState>(v.slotState);
                        out12[i].base.atr = v.atr;
                        out12[i].base.logicalSlotId = v.logicalSlotId;
                        out12[i].base.iccid = v.iccid;
                        out12[i].eid = v.eid;
                    }
                    (void)cbs.ind12->simSlotsStatusChanged_1_2(htype, out12).isOk();
                } else if (cbs.ind10) {
                    hidl_vec<C10::SimSlotStatus> out10(slots.size());
                    for (size_t i = 0; i < slots.size(); ++i) {
                        auto v = flattenSimSlotStatus(slots[i]);
                        out10[i].cardState = static_cast<R10::CardState>(v.cardState);
                        out10[i].slotState = static_cast<C10::SlotState>(v.slotState);
                        out10[i].atr = v.atr;
                        out10[i].logicalSlotId = v.logicalSlotId;
                        out10[i].iccid = v.iccid;
                    }
                    (void)cbs.ind10->simSlotsStatusChanged(htype, out10).isOk();
                }
            }
            return STATUS_OK;
        }

        /* P0-01: Cache Modem radioStateChanged / rilConnected BEFORE checking whether RILJ has attached! */
        if (ep->domain == RadioDomain::Modem) {
            if (code == V2::ModemInd::k_radioStateChanged) {
                int32_t st = 0;
                if (AParcel_readInt32(in, &st) == STATUS_OK) {
                    {
                        std::lock_guard<std::mutex> g(stateLock_);
                        hasRadioState_ = true;
                        cachedRadioState_ = st;
                        radioStateGen_ = cookie->vendorGen;
                    }
                    auto cbs = getRadioCallbacks();
                    if (cbs.ind10) {
                        (void)cbs.ind10->radioStateChanged(htype, static_cast<R10::RadioState>(st)).isOk();
                    }
                }
                return STATUS_OK;
            } else if (code == V2::ModemInd::k_rilConnected) {
                {
                    std::lock_guard<std::mutex> g(stateLock_);
                    sawRilConnected_ = true;
                    rilConnectedGen_ = cookie->vendorGen;
                }
                auto cbs = getRadioCallbacks();
                if (cbs.ind10) {
                    (void)cbs.ind10->rilConnected(htype).isOk();
                }
                return STATUS_OK;
            }
        }

        auto cbs = getRadioCallbacks();
        if (!cbs.ind10) return STATUS_OK;

        if (ep->domain == RadioDomain::Modem) {
            if (code == V2::ModemInd::k_radioCapabilityIndication) {
                WireRadioCapability rc{};
                if (parcel::readRadioCapability(in, &rc) == STATUS_OK) {
                    (void)cbs.ind10->radioCapabilityIndication(htype, toHidlRadioCap(rc)).isOk();
                }
            } else if (code == V2::ModemInd::k_modemReset) {
                std::string reason;
                if (parcel::readString(in, &reason) == STATUS_OK) {
                    (void)cbs.ind10->modemReset(htype, reason).isOk();
                }
            }
        } else if (ep->domain == RadioDomain::Sim) {
            if (code == V2::SimInd::k_simStatusChanged) {
                (void)cbs.ind10->simStatusChanged(htype).isOk();
            } else if (code == V2::SimInd::k_simRefresh) {
                WireSimRefreshResult sr{};
                if (parcel::readSimRefreshResult(in, &sr) == STATUS_OK) {
                    R10::SimRefreshResult hr{};
                    hr.type = static_cast<R10::SimRefreshType>(sr.type);
                    hr.efId = sr.efId;
                    hr.aid = sr.aid;
                    (void)cbs.ind10->simRefresh(htype, hr).isOk();
                }
            } else if (code == V2::SimInd::k_stkSessionEnd) {
                (void)cbs.ind10->stkSessionEnd(htype).isOk();
            } else if (code == V2::SimInd::k_stkProactiveCommand) {
                std::string cmd;
                if (parcel::readString(in, &cmd) == STATUS_OK) {
                    (void)cbs.ind10->stkProactiveCommand(htype, cmd).isOk();
                }
            } else if (code == V2::SimInd::k_stkEventNotify) {
                std::string cmd;
                if (parcel::readString(in, &cmd) == STATUS_OK) {
                    (void)cbs.ind10->stkEventNotify(htype, cmd).isOk();
                }
            } else if (code == V2::SimInd::k_subscriptionStatusChanged) {
                bool act = false;
                if (AParcel_readBool(in, &act) == STATUS_OK) {
                    (void)cbs.ind10->subscriptionStatusChanged(htype, act).isOk();
                }
            }
        } else if (ep->domain == RadioDomain::Network) {
            if (code == V2::NetInd::k_networkStateChanged) {
                (void)cbs.ind10->networkStateChanged(htype).isOk();
            } else if (code == V2::NetInd::k_imsNetworkStateChanged) {
                (void)cbs.ind10->imsNetworkStateChanged(htype).isOk();
            } else if (code == V2::NetInd::k_voiceRadioTechChanged) {
                int32_t rat = 0;
                if (AParcel_readInt32(in, &rat) == STATUS_OK) {
                    (void)cbs.ind10->voiceRadioTechChanged(htype, static_cast<R10::RadioTechnology>(rat)).isOk();
                }
            } else if (code == V2::NetInd::k_currentSignalStrength) {
                WireSignalStrength ss{};
                if (parcel::readSignalStrength(in, &ss) == STATUS_OK && cbs.ind14) {
                    (void)cbs.ind14->currentSignalStrength_1_4(htype, toHidlSignalStrength14(ss)).isOk();
                }
            } else if (code == V2::NetInd::k_nitzTimeReceived) {
                std::string nitz;
                int64_t rcvMs = 0;
                int64_t ageMs = 0;
                if (parcel::readString(in, &nitz) == STATUS_OK &&
                    AParcel_readInt64(in, &rcvMs) == STATUS_OK) {
                    if (AParcel_readInt64(in, &ageMs) == STATUS_OK && ageMs > 0) {
                        rcvMs = (rcvMs > ageMs) ? (rcvMs - ageMs) : 0;
                    }
                    uint64_t hidlTime = (rcvMs > 0) ? static_cast<uint64_t>(rcvMs) : 0u;
                    (void)cbs.ind10->nitzTimeReceived(htype, nitz, hidlTime).isOk();
                }
            }
        } else if (ep->domain == RadioDomain::Data) {
            if (code == V2::DataInd::k_dataCallListChanged) {
                int32_t cnt = 0;
                if (AParcel_readInt32(in, &cnt) == STATUS_OK && cnt >= 0 && cnt <= kMaxParcelDataCalls) {
                    std::vector<WireSetupDataCallResult> wdcs;
                    wdcs.reserve(static_cast<size_t>(cnt));
                    bool ok = true;
                    for (int32_t i = 0; i < cnt; ++i) {
                        WireSetupDataCallResult wdc{};
                        if (parcel::readSetupDataCallResult(in, &wdc) != STATUS_OK) {
                            ok = false;
                            break;
                        }
                        wdcs.push_back(std::move(wdc));
                    }
                    if (ok) {
                        if (cbs.ind14) {
                            hidl_vec<R14::SetupDataCallResult> dcs(wdcs.size());
                            for (size_t i = 0; i < wdcs.size(); ++i) dcs[i] = toHidlDataCall14(wdcs[i]);
                            (void)cbs.ind14->dataCallListChanged_1_4(htype, dcs).isOk();
                        } else if (cbs.ind10) {
                            hidl_vec<R10::SetupDataCallResult> dcs10(wdcs.size());
                            for (size_t i = 0; i < wdcs.size(); ++i) dcs10[i] = toHidlDataCall10(wdcs[i]);
                            (void)cbs.ind10->dataCallListChanged(htype, dcs10).isOk();
                        }
                    }
                }
            }
        } else if (ep->domain == RadioDomain::Voice) {
            if (code == V2::VoiceInd::k_callStateChanged) {
                (void)cbs.ind10->callStateChanged(htype).isOk();
            } else if (code == V2::VoiceInd::k_callRing) {
                bool isGsm = true;
                WireCdmaSignalInfoRecord rec{};
                if (AParcel_readBool(in, &isGsm) == STATUS_OK &&
                    parcel::readCdmaSignalInfoRecord(in, &rec) == STATUS_OK) {
                    R10::CdmaSignalInfoRecord hrec{};
                    hrec.isPresent = rec.isPresent;
                    hrec.signalType = static_cast<int8_t>(rec.signalType);
                    hrec.alertPitch = static_cast<int8_t>(rec.alertPitch);
                    hrec.signal = static_cast<int8_t>(rec.signal);
                    (void)cbs.ind10->callRing(htype, isGsm, hrec).isOk();
                }
            } else if (code == V2::VoiceInd::k_indicateRingbackTone) {
                bool start = false;
                if (AParcel_readBool(in, &start) == STATUS_OK) {
                    (void)cbs.ind10->indicateRingbackTone(htype, start).isOk();
                }
            }
        } else if (ep->domain == RadioDomain::Messaging) {
            if (code == V2::MsgInd::k_newSms) {
                std::vector<uint8_t> pdu;
                if (parcel::readByteVec(in, &pdu) == STATUS_OK) {
                    hidl_vec<uint8_t> hpdu;
                    hpdu.setToExternal(pdu.data(), pdu.size());
                    (void)cbs.ind10->newSms(htype, hpdu).isOk();
                }
            } else if (code == V2::MsgInd::k_newSmsStatusReport) {
                std::vector<uint8_t> pdu;
                if (parcel::readByteVec(in, &pdu) == STATUS_OK) {
                    hidl_vec<uint8_t> hpdu;
                    hpdu.setToExternal(pdu.data(), pdu.size());
                    (void)cbs.ind10->newSmsStatusReport(htype, hpdu).isOk();
                }
            } else if (code == V2::MsgInd::k_simSmsStorageFull) {
                (void)cbs.ind10->simSmsStorageFull(htype).isOk();
            } else if (code == V2::MsgInd::k_newSmsOnSim) {
                int32_t recordNum = 0;
                if (AParcel_readInt32(in, &recordNum) == STATUS_OK) {
                    (void)cbs.ind10->newSmsOnSim(htype, recordNum).isOk();
                }
            } else if (code == V2::MsgInd::k_newBroadcastSms) {
                std::vector<uint8_t> data;
                if (parcel::readByteVec(in, &data) == STATUS_OK) {
                    hidl_vec<uint8_t> hdata;
                    hdata.setToExternal(data.data(), data.size());
                    (void)cbs.ind10->newBroadcastSms(htype, hdata).isOk();
                }
            }
        }
        return STATUS_OK;
    }

    void onBinderDied(EndpointCookie* cookie) {
        auto* ep = &endpoints_[static_cast<size_t>(cookie->domain)];
        const uint64_t deadGen = cookie->vendorGen;
        AIBinder* oldRemote = nullptr;
        AIBinder* oldConnecting = nullptr;
        AIBinder* oldResp = nullptr;
        AIBinder* oldInd = nullptr;
        {
            std::lock_guard<std::mutex> g(ep->lock);
            /* P1-01: Ignore stale death notifications from an older generation. */
            if (ep->vendorGen != deadGen && ep->connectingGen != deadGen) {
                return;
            }
            ep->state = EndpointState::Disconnected;
            ep->connectingGen = 0;
            ep->backoffMs = 500;
            ep->nextRetryMs = steadyNowMs();
            oldRemote = ep->remote; ep->remote = nullptr;
            oldConnecting = ep->connectingRemote; ep->connectingRemote = nullptr;
            oldResp = ep->respBinder; ep->respBinder = nullptr;
            oldInd = ep->indBinder; ep->indBinder = nullptr;
            if (ep->activeDeathCookie) {
                ep->retiredDeathCookies.push_back(ep->activeDeathCookie);
                if (ep->retiredDeathCookies.size() > 32) {
                    ep->retiredDeathCookies.erase(ep->retiredDeathCookies.begin());
                }
                ep->activeDeathCookie.reset();
            }
        }
        ALOGW("AIDL endpoint died: %s (gen=%llu)", ep->instanceName, static_cast<unsigned long long>(deadGen));
        if (oldResp) AIBinder_decStrong(oldResp);
        if (oldInd) AIBinder_decStrong(oldInd);
        if (oldConnecting) AIBinder_decStrong(oldConnecting);
        if (oldRemote) AIBinder_decStrong(oldRemote);

        if (ep->domain == RadioDomain::Config) {
            clearCachedSlots();
        } else if (ep->domain == RadioDomain::Sim) {
            orphanOpens_.clearGeneration(deadGen);
        } else if (ep->domain == RadioDomain::Modem) {
            {
                std::lock_guard<std::mutex> g(stateLock_);
                if (radioStateGen_ == deadGen) hasRadioState_ = false;
                if (rilConnectedGen_ == deadGen) sawRilConnected_ = false;
            }
            auto cbs = getRadioCallbacks();
            if (cbs.ind10) {
                (void)cbs.ind10->radioStateChanged(
                    R10::RadioIndicationType::UNSOLICITED,
                    R10::RadioState::UNAVAILABLE).isOk();
            }
        }

        /* P1-01/P1-02: Drain ONLY requests belonging to deadGen and check clientGeneration on delivery. */
        auto dropped = tracker_.takeAllForDomainGen(ep->domain, deadGen);
        for (const auto& req : dropped) {
            completeWithError(req, R10::RadioError::RADIO_NOT_AVAILABLE);
        }
    }

private:
    static void* onCbCreate(void* args) { return args; }
    static void onCbDestroy(void* userData) {
        delete static_cast<EndpointCookie*>(userData);
    }

    static binder_status_t onRespTransact(AIBinder* b, transaction_code_t code, const AParcel* in, AParcel* out) {
        auto* ck = static_cast<EndpointCookie*>(AIBinder_getUserData(b));
        if (!ck || !ck->core || !ck->coreLife) return STATUS_UNEXPECTED_NULL;
        CoreScopeGuard guard(ck->coreLife);
        if (!guard.entered) return STATUS_UNEXPECTED_NULL;
        return ck->core->handleResponse(ck, code, in, out);
    }

    static binder_status_t onIndTransact(AIBinder* b, transaction_code_t code, const AParcel* in, AParcel* out) {
        auto* ck = static_cast<EndpointCookie*>(AIBinder_getUserData(b));
        if (!ck || !ck->core || !ck->coreLife) return STATUS_UNEXPECTED_NULL;
        CoreScopeGuard guard(ck->coreLife);
        if (!guard.entered) return STATUS_UNEXPECTED_NULL;
        return ck->core->handleIndication(ck, code, in, out);
    }

    static binder_status_t onReqDummyTransact(AIBinder*, transaction_code_t, const AParcel*, AParcel*) {
        return STATUS_UNKNOWN_TRANSACTION;
    }

    static void onDeathCb(void* cookie) {
        auto* ck = static_cast<EndpointCookie*>(cookie);
        if (!ck || !ck->core || !ck->coreLife) return;
        CoreScopeGuard guard(ck->coreLife);
        if (!guard.entered) return;
        ck->core->onBinderDied(ck);
    }

    template <RadioDomain D>
    static AIBinder_Class* reqBinderClass(const char* desc) {
        static AIBinder_Class* cls = AIBinder_Class_define(desc, onCbCreate, onCbDestroy, onReqDummyTransact);
        return cls;
    }

    template <RadioDomain D>
    static AIBinder_Class* respBinderClass(const char* desc) {
        static AIBinder_Class* cls = AIBinder_Class_define(desc, onCbCreate, onCbDestroy, onRespTransact);
        return cls;
    }

    template <RadioDomain D>
    static AIBinder_Class* indBinderClass(const char* desc) {
        static AIBinder_Class* cls = AIBinder_Class_define(desc, onCbCreate, onCbDestroy, onIndTransact);
        return cls;
    }

    template <RadioDomain D>
    void initDomainMeta(const char* inst, const char* reqD, const char* respD,
                        const char* indD, const char* hash, uint32_t setRespTx, uint32_t ackTx, uint32_t cbAckTx) {
        auto& ep = endpoints_[static_cast<size_t>(D)];
        ep.core = this;
        ep.domain = D;
        ep.instanceName = inst;
        ep.reqDesc = reqD;
        ep.respDesc = respD;
        ep.indDesc = indD;
        ep.pkgHash = hash;
        ep.setRespTx = setRespTx;
        ep.ackTx = ackTx;
        ep.cbAckTx = cbAckTx;
        ep.reqClass = reqBinderClass<D>(reqD);
        ep.respClass = respBinderClass<D>(respD);
        ep.indClass = indBinderClass<D>(indD);
        ep.deathRecipient = AIBinder_DeathRecipient_new(onDeathCb);
    }

    AIBinder* acquireRemote(DomainEndpoint& ep, uint64_t* outGen) {
        std::lock_guard<std::mutex> g(ep.lock);
        if (ep.state != EndpointState::Ready || !ep.remote) return nullptr;
        AIBinder_incStrong(ep.remote);
        if (outGen) *outGen = ep.vendorGen;
        return ep.remote;
    }

    /* P0-02 + P1-01: Serialized DISCONNECTED -> CONNECTING -> READY state machine.
     * Publishes ep.remote ONLY after linkToDeath and setResponseFunctions both succeed. */
    void tryConnectDomain(DomainEndpoint& ep, bool ignoreBackoff) {
        std::lock_guard<std::mutex> cg(ep.connectLock);
        const int64_t now = steadyNowMs();
        {
            std::lock_guard<std::mutex> g(ep.lock);
            if (ep.state == EndpointState::Ready && ep.remote && AIBinder_isAlive(ep.remote)) {
                return;
            }
            if (!ignoreBackoff && now < ep.nextRetryMs) {
                return;
            }
        }

        AIBinder* b = AServiceManager_checkService(ep.instanceName);
        if (!b) return;
        if (!AIBinder_associateClass(b, ep.reqClass)) {
            ALOGE("AIBinder_associateClass failed for %s (descriptor mismatch)", ep.instanceName);
            AIBinder_decStrong(b);
            return;
        }

        const uint64_t newGen = nextVendorGen_.fetch_add(1);
        auto deathCookie = std::make_shared<EndpointCookie>(
            EndpointCookie{coreLife_, this, ep.domain, newGen});
        auto* respCookie = new EndpointCookie{coreLife_, this, ep.domain, newGen};
        auto* indCookie = new EndpointCookie{coreLife_, this, ep.domain, newGen};

        AIBinder* respB = AIBinder_new(ep.respClass, respCookie);
        if (!respB) {
            delete respCookie;
            delete indCookie;
            AIBinder_decStrong(b);
            return;
        }
        AIBinder* indB = AIBinder_new(ep.indClass, indCookie);
        if (!indB) {
            delete indCookie;
            AIBinder_decStrong(respB);
            AIBinder_decStrong(b);
            return;
        }
        AIBinder_markVintfStability(respB);
        AIBinder_markVintfStability(indB);

        if (AIBinder_linkToDeath(b, ep.deathRecipient, deathCookie.get()) != STATUS_OK) {
            ALOGE("AIBinder_linkToDeath failed for %s; rolling back", ep.instanceName);
            AIBinder_decStrong(respB);
            AIBinder_decStrong(indB);
            AIBinder_decStrong(b);
            std::lock_guard<std::mutex> g(ep.lock);
            ep.nextRetryMs = steadyNowMs() + ep.backoffMs;
            ep.backoffMs = std::min<int64_t>(ep.backoffMs * 2, 5000);
            return;
        }

        /* Mark Connecting so immediate callbacks & ACKs from setResponseFunctions work for newGen,
         * while acquireRemote() keeps returning nullptr until Ready. */
        AIBinder_incStrong(b);
        {
            std::lock_guard<std::mutex> g(ep.lock);
            ep.state = EndpointState::Connecting;
            ep.connectingGen = newGen;
            ep.connectingRemote = b;
            ep.activeDeathCookie = deathCookie;
        }

        AParcel* in = nullptr;
        AParcel* out = nullptr;
        binder_status_t rc = AIBinder_prepareTransaction(b, &in);
        if (rc == STATUS_OK) rc = AParcel_writeStrongBinder(in, respB);
        if (rc == STATUS_OK) rc = AParcel_writeStrongBinder(in, indB);
        if (rc == STATUS_OK) {
            rc = AIBinder_transact(b, ep.setRespTx, &in, &out, FLAG_ONEWAY);
            if (out) AParcel_delete(out);
        } else if (in) {
            AParcel_delete(in);
        }

        if (rc != STATUS_OK) {
            ALOGE("setResponseFunctions failed on %s (rc=%d); rolling back to Disconnected", ep.instanceName, rc);
            (void)AIBinder_unlinkToDeath(b, ep.deathRecipient, deathCookie.get());
            AIBinder* oldConn = nullptr;
            {
                std::lock_guard<std::mutex> g(ep.lock);
                if (ep.connectingGen == newGen && ep.activeDeathCookie == deathCookie) {
                    ep.state = EndpointState::Disconnected;
                    ep.connectingGen = 0;
                    oldConn = ep.connectingRemote; ep.connectingRemote = nullptr;
                    ep.retiredDeathCookies.push_back(deathCookie);
                    if (ep.retiredDeathCookies.size() > 32) {
                        ep.retiredDeathCookies.erase(ep.retiredDeathCookies.begin());
                    }
                    ep.activeDeathCookie.reset();
                }
                ep.nextRetryMs = steadyNowMs() + ep.backoffMs;
                ep.backoffMs = std::min<int64_t>(ep.backoffMs * 2, 5000);
            }
            if (oldConn) AIBinder_decStrong(oldConn);
            AIBinder_decStrong(respB);
            AIBinder_decStrong(indB);
            AIBinder_decStrong(b);
            return;
        }

        /* P0: Validate Connecting ownership and binder liveness under ep.lock before publishing Ready
         * so a concurrent onBinderDied() during setResponseFunctions can never resurrect a dead endpoint. */
        bool publishOk = false;
        AIBinder* oldConn = nullptr;
        AIBinder* prevRemote = nullptr;
        AIBinder* prevResp = nullptr;
        AIBinder* prevInd = nullptr;
        {
            std::lock_guard<std::mutex> g(ep.lock);
            if (ep.state == EndpointState::Connecting &&
                ep.connectingGen == newGen &&
                ep.activeDeathCookie == deathCookie &&
                AIBinder_isAlive(b)) {
                publishOk = true;
                oldConn = ep.connectingRemote; ep.connectingRemote = nullptr;
                prevRemote = ep.remote;
                prevResp = ep.respBinder;
                prevInd = ep.indBinder;
                ep.remote = b;
                ep.respBinder = respB;
                ep.indBinder = indB;
                ep.vendorGen = newGen;
                ep.connectingGen = 0;
                ep.state = EndpointState::Ready;
                ep.backoffMs = 500;
                ep.nextRetryMs = 0;
            } else {
                if (ep.connectingGen == newGen && ep.activeDeathCookie == deathCookie) {
                    ep.state = EndpointState::Disconnected;
                    ep.connectingGen = 0;
                    oldConn = ep.connectingRemote; ep.connectingRemote = nullptr;
                    ep.retiredDeathCookies.push_back(deathCookie);
                    if (ep.retiredDeathCookies.size() > 32) {
                        ep.retiredDeathCookies.erase(ep.retiredDeathCookies.begin());
                    }
                    ep.activeDeathCookie.reset();
                }
                ep.nextRetryMs = steadyNowMs() + ep.backoffMs;
                ep.backoffMs = std::min<int64_t>(ep.backoffMs * 2, 5000);
            }
        }
        if (oldConn) AIBinder_decStrong(oldConn);
        if (!publishOk) {
            ALOGW("Endpoint %s lost ownership or died during setResponseFunctions (gen=%llu); aborting publish",
                  ep.instanceName, static_cast<unsigned long long>(newGen));
            (void)AIBinder_unlinkToDeath(b, ep.deathRecipient, deathCookie.get());
            AIBinder_decStrong(respB);
            AIBinder_decStrong(indB);
            AIBinder_decStrong(b);
            return;
        }
        if (prevResp) AIBinder_decStrong(prevResp);
        if (prevInd) AIBinder_decStrong(prevInd);
        if (prevRemote) AIBinder_decStrong(prevRemote);

        ALOGI("Connected & registered V2 callbacks on %s (gen=%llu)",
              ep.instanceName, static_cast<unsigned long long>(newGen));
    }

    void monitorLoop() {
        while (running_.load()) {
            for (size_t i = 0; i < static_cast<size_t>(RadioDomain::Count); ++i) {
                tryConnectDomain(endpoints_[i], false);
            }
            const int64_t now = steadyNowMs();
            auto expired = tracker_.takeExpired(now, &orphanOpens_);
            for (const auto& req : expired) {
                ALOGW("Request timed out (domain=%u fwSerial=%d kind=%u)",
                      static_cast<unsigned>(req.domain), req.frameworkSerial,
                      static_cast<unsigned>(req.kind));
                completeWithError(req, R10::RadioError::RADIO_NOT_AVAILABLE);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
    }

    binder_status_t dispatchConfigResponse(transaction_code_t code,
                                           const AParcel* in,
                                           const R10::RadioResponseInfo& hinfo,
                                           const ConfigFrameworkCallbacks& cbs) {
        if (code == V2::ConfigResp::k_getSimSlotsStatusResponse) {
            std::vector<WireSimSlotStatus> slots;
            if (parcel::readSimSlotStatusVec(in, &slots) != STATUS_OK) return STATUS_BAD_VALUE;
            if (hinfo.error == R10::RadioError::NONE) {
                updateCachedSlots(slots);
            }
            if (cbs.resp12) {
                hidl_vec<C12::SimSlotStatus> out12(slots.size());
                for (size_t i = 0; i < slots.size(); ++i) {
                    auto v = flattenSimSlotStatus(slots[i]);
                    out12[i].base.cardState = static_cast<R10::CardState>(v.cardState);
                    out12[i].base.slotState = static_cast<C10::SlotState>(v.slotState);
                    out12[i].base.atr = v.atr;
                    out12[i].base.logicalSlotId = v.logicalSlotId;
                    out12[i].base.iccid = v.iccid;
                    out12[i].eid = v.eid;
                }
                (void)cbs.resp12->getSimSlotsStatusResponse_1_2(hinfo, out12).isOk();
            } else if (cbs.resp10) {
                hidl_vec<C10::SimSlotStatus> out10(slots.size());
                for (size_t i = 0; i < slots.size(); ++i) {
                    auto v = flattenSimSlotStatus(slots[i]);
                    out10[i].cardState = static_cast<R10::CardState>(v.cardState);
                    out10[i].slotState = static_cast<C10::SlotState>(v.slotState);
                    out10[i].atr = v.atr;
                    out10[i].logicalSlotId = v.logicalSlotId;
                    out10[i].iccid = v.iccid;
                }
                (void)cbs.resp10->getSimSlotsStatusResponse(hinfo, out10).isOk();
            }
        } else if (code == V2::ConfigResp::k_setSimSlotsMappingResponse) {
            if (cbs.resp10) (void)cbs.resp10->setSimSlotsMappingResponse(hinfo).isOk();
        } else if (code == V2::ConfigResp::k_getPhoneCapabilityResponse) {
            WirePhoneCapability pc{};
            if (parcel::readPhoneCapability(in, &pc) != STATUS_OK) return STATUS_BAD_VALUE;
            if (hinfo.error == R10::RadioError::NONE && pc.maxActiveData > 0) {
                std::lock_guard<std::mutex> g(stateLock_);
                maxActiveData_ = static_cast<int32_t>(pc.maxActiveData);
            }
            if (cbs.resp11) {
                C11::PhoneCapability hpc{};
                hpc.maxActiveData = static_cast<uint8_t>(pc.maxActiveData);
                hpc.maxActiveInternetData = static_cast<uint8_t>(pc.maxActiveInternetData);
                hpc.isInternetLingeringSupported = pc.isInternetLingeringSupported;
                hpc.logicalModemList.resize(pc.logicalModemIds.size());
                for (size_t i = 0; i < pc.logicalModemIds.size(); ++i) {
                    hpc.logicalModemList[i].modemId = pc.logicalModemIds[i];
                }
                (void)cbs.resp11->getPhoneCapabilityResponse(hinfo, hpc).isOk();
            }
        } else if (code == V2::ConfigResp::k_getNumOfLiveModemsResponse) {
            int8_t num = 1;
            if (AParcel_readByte(in, &num) != STATUS_OK) return STATUS_BAD_VALUE;
            if (cbs.resp11) {
                C11::ModemsConfig mc{};
                mc.numOfLiveModems = static_cast<uint8_t>(num);
                (void)cbs.resp11->getModemsConfigResponse(hinfo, mc).isOk();
            }
        } else if (code == V2::ConfigResp::k_setNumOfLiveModemsResponse) {
            if (cbs.resp11) (void)cbs.resp11->setModemsConfigResponse(hinfo).isOk();
        } else if (code == V2::ConfigResp::k_setPreferredDataModemResponse) {
            if (cbs.resp11) (void)cbs.resp11->setPreferredDataModemResponse(hinfo).isOk();
        }
        return STATUS_OK;
    }

    binder_status_t dispatchSimResponse(transaction_code_t code,
                                        const AParcel* in,
                                        const R10::RadioResponseInfo& hinfo,
                                        const PendingRequest& req,
                                        const RadioFrameworkCallbacks& cbs) {
        if (code == V2::SimResp::k_getIccCardStatusResponse) {
            WireCardStatus cs{};
            if (parcel::readCardStatus(in, &cs) != STATUS_OK) return STATUS_BAD_VALUE;
            auto h14 = toHidlCardStatus14(cs);
            if (cbs.resp14) {
                (void)cbs.resp14->getIccCardStatusResponse_1_4(hinfo, h14).isOk();
            } else if (cbs.resp12) {
                (void)cbs.resp12->getIccCardStatusResponse_1_2(hinfo, h14.base).isOk();
            } else {
                (void)cbs.resp10->getIccCardStatusResponse(hinfo, h14.base.base).isOk();
            }
        } else if (code == V2::SimResp::k_getImsiForAppResponse) {
            std::string imsi;
            if (parcel::readString(in, &imsi) != STATUS_OK) return STATUS_BAD_VALUE;
            (void)cbs.resp10->getIMSIForAppResponse(hinfo, imsi).isOk();
        } else if (code == V2::SimResp::k_iccOpenLogicalChannelResponse) {
            int32_t chan = -1;
            std::vector<uint8_t> selResp;
            if (AParcel_readInt32(in, &chan) != STATUS_OK) return STATUS_BAD_VALUE;
            if (parcel::readByteVec(in, &selResp) != STATUS_OK) {
                if (hinfo.error == R10::RadioError::NONE && chan > 0) {
                    closeOrphanLogicalChannel(req.vendorGeneration, chan);
                }
                return STATUS_BAD_VALUE;
            }
            hidl_vec<int8_t> hsel(selResp.size());
            for (size_t i = 0; i < selResp.size(); ++i) {
                hsel[i] = static_cast<int8_t>(selResp[i]);
            }
            (void)cbs.resp10->iccOpenLogicalChannelResponse(hinfo, chan, hsel).isOk();
        } else if (code == V2::SimResp::k_iccCloseLogicalChannelResponse) {
            (void)cbs.resp10->iccCloseLogicalChannelResponse(hinfo).isOk();
        } else if (code == V2::SimResp::k_iccTransmitApduLogicalChannelResponse) {
            WireIccIoResult r{};
            if (parcel::readIccIoResult(in, &r) != STATUS_OK) return STATUS_BAD_VALUE;
            (void)cbs.resp10->iccTransmitApduLogicalChannelResponse(hinfo, toHidlIccIoResult(r)).isOk();
        } else if (code == V2::SimResp::k_iccTransmitApduBasicChannelResponse) {
            WireIccIoResult r{};
            if (parcel::readIccIoResult(in, &r) != STATUS_OK) return STATUS_BAD_VALUE;
            (void)cbs.resp10->iccTransmitApduBasicChannelResponse(hinfo, toHidlIccIoResult(r)).isOk();
        } else if (code == V2::SimResp::k_iccIoForAppResponse) {
            WireIccIoResult r{};
            if (parcel::readIccIoResult(in, &r) != STATUS_OK) return STATUS_BAD_VALUE;
            (void)cbs.resp10->iccIOForAppResponse(hinfo, toHidlIccIoResult(r)).isOk();
        } else if (code == V2::SimResp::k_requestIccSimAuthenticationResponse) {
            WireIccIoResult r{};
            if (parcel::readIccIoResult(in, &r) != STATUS_OK) return STATUS_BAD_VALUE;
            (void)cbs.resp10->requestIccSimAuthenticationResponse(hinfo, toHidlIccIoResult(r)).isOk();
        } else if (code == V2::SimResp::k_supplyIccPinForAppResponse ||
                   code == V2::SimResp::k_supplyIccPukForAppResponse ||
                   code == V2::SimResp::k_supplyIccPin2ForAppResponse ||
                   code == V2::SimResp::k_supplyIccPuk2ForAppResponse ||
                   code == V2::SimResp::k_changeIccPinForAppResponse ||
                   code == V2::SimResp::k_changeIccPin2ForAppResponse ||
                   code == V2::SimResp::k_getFacilityLockForAppResponse ||
                   code == V2::SimResp::k_setFacilityLockForAppResponse) {
            int32_t v = -1;
            if (AParcel_readInt32(in, &v) != STATUS_OK) return STATUS_BAD_VALUE;
            if (code == V2::SimResp::k_supplyIccPinForAppResponse)
                (void)cbs.resp10->supplyIccPinForAppResponse(hinfo, v).isOk();
            else if (code == V2::SimResp::k_supplyIccPukForAppResponse)
                (void)cbs.resp10->supplyIccPukForAppResponse(hinfo, v).isOk();
            else if (code == V2::SimResp::k_supplyIccPin2ForAppResponse)
                (void)cbs.resp10->supplyIccPin2ForAppResponse(hinfo, v).isOk();
            else if (code == V2::SimResp::k_supplyIccPuk2ForAppResponse)
                (void)cbs.resp10->supplyIccPuk2ForAppResponse(hinfo, v).isOk();
            else if (code == V2::SimResp::k_changeIccPinForAppResponse)
                (void)cbs.resp10->changeIccPinForAppResponse(hinfo, v).isOk();
            else if (code == V2::SimResp::k_changeIccPin2ForAppResponse)
                (void)cbs.resp10->changeIccPin2ForAppResponse(hinfo, v).isOk();
            else if (code == V2::SimResp::k_getFacilityLockForAppResponse)
                (void)cbs.resp10->getFacilityLockForAppResponse(hinfo, v).isOk();
            else
                (void)cbs.resp10->setFacilityLockForAppResponse(hinfo, v).isOk();
        } else if (code == V2::SimResp::k_setSimCardPowerResponse) {
            if (req.kind == RequestKind::SimSetSimCardPower11 && cbs.resp11) {
                (void)cbs.resp11->setSimCardPowerResponse_1_1(hinfo).isOk();
            } else {
                (void)cbs.resp10->setSimCardPowerResponse(hinfo).isOk();
            }
        } else if (code == V2::SimResp::k_setUiccSubscriptionResponse) {
            (void)cbs.resp10->setUiccSubscriptionResponse(hinfo).isOk();
        } else if (code == V2::SimResp::k_reportStkServiceIsRunningResponse) {
            (void)cbs.resp10->reportStkServiceIsRunningResponse(hinfo).isOk();
        } else if (code == V2::SimResp::k_sendTerminalResponseToSimResponse) {
            (void)cbs.resp10->sendTerminalResponseToSimResponse(hinfo).isOk();
        } else if (code == V2::SimResp::k_sendEnvelopeResponse) {
            std::string cmdResp;
            if (parcel::readString(in, &cmdResp) != STATUS_OK) return STATUS_BAD_VALUE;
            (void)cbs.resp10->sendEnvelopeResponse(hinfo, cmdResp).isOk();
        } else if (code == V2::SimResp::k_sendEnvelopeWithStatusResponse) {
            WireIccIoResult r{};
            if (parcel::readIccIoResult(in, &r) != STATUS_OK) return STATUS_BAD_VALUE;
            (void)cbs.resp10->sendEnvelopeWithStatusResponse(hinfo, toHidlIccIoResult(r)).isOk();
        }
        return STATUS_OK;
    }

    binder_status_t dispatchModemResponse(transaction_code_t code,
                                          const AParcel* in,
                                          const R10::RadioResponseInfo& hinfo,
                                          const RadioFrameworkCallbacks& cbs) {
        if (code == V2::ModemResp::k_setRadioPowerResponse) {
            (void)cbs.resp10->setRadioPowerResponse(hinfo).isOk();
        } else if (code == V2::ModemResp::k_getBasebandVersionResponse) {
            std::string ver;
            if (parcel::readString(in, &ver) != STATUS_OK) return STATUS_BAD_VALUE;
            (void)cbs.resp10->getBasebandVersionResponse(hinfo, ver).isOk();
        } else if (code == V2::ModemResp::k_getDeviceIdentityResponse) {
            std::string imei, imeisv, esn, meid;
            if (parcel::readString(in, &imei) != STATUS_OK) return STATUS_BAD_VALUE;
            if (parcel::readString(in, &imeisv) != STATUS_OK) return STATUS_BAD_VALUE;
            if (parcel::readString(in, &esn) != STATUS_OK) return STATUS_BAD_VALUE;
            if (parcel::readString(in, &meid) != STATUS_OK) return STATUS_BAD_VALUE;
            (void)cbs.resp10->getDeviceIdentityResponse(hinfo, imei, imeisv, esn, meid).isOk();
        } else if (code == V2::ModemResp::k_getRadioCapabilityResponse) {
            WireRadioCapability rc{};
            if (parcel::readRadioCapability(in, &rc) != STATUS_OK) return STATUS_BAD_VALUE;
            (void)cbs.resp10->getRadioCapabilityResponse(hinfo, toHidlRadioCap(rc)).isOk();
        } else if (code == V2::ModemResp::k_setRadioCapabilityResponse) {
            WireRadioCapability rc{};
            if (parcel::readRadioCapability(in, &rc) != STATUS_OK) return STATUS_BAD_VALUE;
            (void)cbs.resp10->setRadioCapabilityResponse(hinfo, toHidlRadioCap(rc)).isOk();
        } else if (code == V2::ModemResp::k_enableModemResponse) {
            if (cbs.resp13) (void)cbs.resp13->enableModemResponse(hinfo).isOk();
        } else if (code == V2::ModemResp::k_getModemStackStatusResponse) {
            bool en = false;
            if (AParcel_readBool(in, &en) != STATUS_OK) return STATUS_BAD_VALUE;
            if (cbs.resp13) (void)cbs.resp13->getModemStackStatusResponse(hinfo, en).isOk();
        } else if (code == V2::ModemResp::k_nvResetConfigResponse) {
            (void)cbs.resp10->nvResetConfigResponse(hinfo).isOk();
        } else if (code == V2::ModemResp::k_requestShutdownResponse) {
            (void)cbs.resp10->requestShutdownResponse(hinfo).isOk();
        } else if (code == V2::ModemResp::k_sendDeviceStateResponse) {
            (void)cbs.resp10->sendDeviceStateResponse(hinfo).isOk();
        }
        return STATUS_OK;
    }

    binder_status_t dispatchNetworkResponse(transaction_code_t code,
                                            const AParcel* in,
                                            const R10::RadioResponseInfo& hinfo,
                                            const PendingRequest& req,
                                            const RadioFrameworkCallbacks& cbs) {
        if (code == V2::NetResp::k_getVoiceRegistrationStateResponse) {
            WireRegStateResult r{};
            if (parcel::readRegStateResult(in, &r) != STATUS_OK) return STATUS_BAD_VALUE;
            auto v12 = toHidlVoiceReg12(r);
            if (cbs.resp12) {
                (void)cbs.resp12->getVoiceRegistrationStateResponse_1_2(hinfo, v12).isOk();
            } else {
                R10::VoiceRegStateResult v10{};
                v10.regState = v12.regState;
                v10.rat = v12.rat;
                v10.reasonForDenial = v12.reasonForDenial;
                (void)cbs.resp10->getVoiceRegistrationStateResponse(hinfo, v10).isOk();
            }
        } else if (code == V2::NetResp::k_getDataRegistrationStateResponse) {
            WireRegStateResult r{};
            if (parcel::readRegStateResult(in, &r) != STATUS_OK) return STATUS_BAD_VALUE;
            int32_t maxData = 1;
            {
                std::lock_guard<std::mutex> g(stateLock_);
                maxData = maxActiveData_;
            }
            auto d14 = toHidlDataReg14(r, maxData);
            if (cbs.resp14) {
                (void)cbs.resp14->getDataRegistrationStateResponse_1_4(hinfo, d14).isOk();
            } else if (cbs.resp12) {
                (void)cbs.resp12->getDataRegistrationStateResponse_1_2(hinfo, d14.base).isOk();
            } else {
                R10::DataRegStateResult d10{};
                d10.regState = d14.base.regState;
                d10.rat = d14.base.rat;
                d10.reasonDataDenied = d14.base.reasonDataDenied;
                d10.maxDataCalls = d14.base.maxDataCalls;
                (void)cbs.resp10->getDataRegistrationStateResponse(hinfo, d10).isOk();
            }
        } else if (code == V2::NetResp::k_getOperatorResponse) {
            std::string l, s, n;
            if (parcel::readString(in, &l) != STATUS_OK) return STATUS_BAD_VALUE;
            if (parcel::readString(in, &s) != STATUS_OK) return STATUS_BAD_VALUE;
            if (parcel::readString(in, &n) != STATUS_OK) return STATUS_BAD_VALUE;
            (void)cbs.resp10->getOperatorResponse(hinfo, l, s, n).isOk();
        } else if (code == V2::NetResp::k_getSignalStrengthResponse) {
            WireSignalStrength ss{};
            if (parcel::readSignalStrength(in, &ss) != STATUS_OK) return STATUS_BAD_VALUE;
            auto h14 = toHidlSignalStrength14(ss);
            if (cbs.resp14) {
                (void)cbs.resp14->getSignalStrengthResponse_1_4(hinfo, h14).isOk();
            } else {
                R10::SignalStrength h10{};
                h10.gw = h14.gsm;
                h10.lte = h14.lte;
                (void)cbs.resp10->getSignalStrengthResponse(hinfo, h10).isOk();
            }
        } else if (code == V2::NetResp::k_getVoiceRadioTechnologyResponse) {
            int32_t rat = 0;
            if (AParcel_readInt32(in, &rat) != STATUS_OK) return STATUS_BAD_VALUE;
            (void)cbs.resp10->getVoiceRadioTechnologyResponse(hinfo, static_cast<R10::RadioTechnology>(rat)).isOk();
        } else if (code == V2::NetResp::k_getNetworkSelectionModeResponse) {
            bool manual = false;
            if (AParcel_readBool(in, &manual) != STATUS_OK) return STATUS_BAD_VALUE;
            (void)cbs.resp10->getNetworkSelectionModeResponse(hinfo, manual).isOk();
        } else if (code == V2::NetResp::k_setNetworkSelectionModeAutomaticResponse) {
            (void)cbs.resp10->setNetworkSelectionModeAutomaticResponse(hinfo).isOk();
        } else if (code == V2::NetResp::k_setNetworkSelectionModeManualResponse) {
            (void)cbs.resp10->setNetworkSelectionModeManualResponse(hinfo).isOk();
        } else if (code == V2::NetResp::k_getAllowedNetworkTypesBitmapResponse) {
            int32_t raf = 0;
            if (AParcel_readInt32(in, &raf) != STATUS_OK) return STATUS_BAD_VALUE;
            if (req.kind == RequestKind::NetGetPreferredNetworkTypeBitmap && cbs.resp14) {
                (void)cbs.resp14->getPreferredNetworkTypeBitmapResponse(
                    hinfo, static_cast<hidl_bitfield<R14::RadioAccessFamily>>(raf)).isOk();
            } else {
                (void)cbs.resp10->getPreferredNetworkTypeResponse(
                    hinfo, static_cast<R10::PreferredNetworkType>(rafBitmapToPreferredNetworkType(raf))).isOk();
            }
        } else if (code == V2::NetResp::k_setAllowedNetworkTypesBitmapResponse) {
            if (req.kind == RequestKind::NetSetPreferredNetworkTypeBitmap && cbs.resp14) {
                (void)cbs.resp14->setPreferredNetworkTypeBitmapResponse(hinfo).isOk();
            } else {
                (void)cbs.resp10->setPreferredNetworkTypeResponse(hinfo).isOk();
            }
        } else if (code == V2::NetResp::k_getImsRegistrationStateResponse) {
            bool reg = false;
            int32_t fam = 1;
            if (AParcel_readBool(in, &reg) != STATUS_OK) return STATUS_BAD_VALUE;
            if (AParcel_readInt32(in, &fam) != STATUS_OK) return STATUS_BAD_VALUE;
            (void)cbs.resp10->getImsRegistrationStateResponse(
                hinfo, reg, static_cast<R10::RadioTechnologyFamily>(fam)).isOk();
        } else if (code == V2::NetResp::k_setLocationUpdatesResponse) {
            (void)cbs.resp10->setLocationUpdatesResponse(hinfo).isOk();
        } else if (code == V2::NetResp::k_setIndicationFilterResponse) {
            (void)cbs.resp10->setIndicationFilterResponse(hinfo).isOk();
        } else if (code == V2::NetResp::k_setCellInfoListRateResponse) {
            (void)cbs.resp10->setCellInfoListRateResponse(hinfo).isOk();
        } else if (code == V2::NetResp::k_stopNetworkScanResponse) {
            if (cbs.resp11) (void)cbs.resp11->stopNetworkScanResponse(hinfo).isOk();
        }
        return STATUS_OK;
    }

    binder_status_t dispatchDataResponse(transaction_code_t code,
                                         const AParcel* in,
                                         const R10::RadioResponseInfo& hinfo,
                                         const RadioFrameworkCallbacks& cbs) {
        if (code == V2::DataResp::k_setupDataCallResponse) {
            WireSetupDataCallResult dc{};
            if (parcel::readSetupDataCallResult(in, &dc) != STATUS_OK) return STATUS_BAD_VALUE;
            if (cbs.resp14) {
                (void)cbs.resp14->setupDataCallResponse_1_4(hinfo, toHidlDataCall14(dc)).isOk();
            } else {
                (void)cbs.resp10->setupDataCallResponse(hinfo, toHidlDataCall10(dc)).isOk();
            }
        } else if (code == V2::DataResp::k_deactivateDataCallResponse) {
            (void)cbs.resp10->deactivateDataCallResponse(hinfo).isOk();
        } else if (code == V2::DataResp::k_getDataCallListResponse) {
            int32_t cnt = 0;
            if (AParcel_readInt32(in, &cnt) != STATUS_OK || cnt < 0 || cnt > kMaxParcelDataCalls) {
                return STATUS_BAD_VALUE;
            }
            std::vector<WireSetupDataCallResult> wdcs;
            wdcs.reserve(static_cast<size_t>(cnt));
            for (int32_t i = 0; i < cnt; ++i) {
                WireSetupDataCallResult wdc{};
                if (parcel::readSetupDataCallResult(in, &wdc) != STATUS_OK) return STATUS_BAD_VALUE;
                wdcs.push_back(std::move(wdc));
            }
            if (cbs.resp14) {
                hidl_vec<R14::SetupDataCallResult> dcs(wdcs.size());
                for (size_t i = 0; i < wdcs.size(); ++i) dcs[i] = toHidlDataCall14(wdcs[i]);
                (void)cbs.resp14->getDataCallListResponse_1_4(hinfo, dcs).isOk();
            } else {
                hidl_vec<R10::SetupDataCallResult> dcs10(wdcs.size());
                for (size_t i = 0; i < wdcs.size(); ++i) dcs10[i] = toHidlDataCall10(wdcs[i]);
                (void)cbs.resp10->getDataCallListResponse(hinfo, dcs10).isOk();
            }
        } else if (code == V2::DataResp::k_setInitialAttachApnResponse) {
            (void)cbs.resp10->setInitialAttachApnResponse(hinfo).isOk();
        } else if (code == V2::DataResp::k_setDataProfileResponse) {
            (void)cbs.resp10->setDataProfileResponse(hinfo).isOk();
        } else if (code == V2::DataResp::k_setDataAllowedResponse) {
            (void)cbs.resp10->setDataAllowedResponse(hinfo).isOk();
        }
        return STATUS_OK;
    }

    binder_status_t dispatchVoiceResponse(transaction_code_t code,
                                          const AParcel* in,
                                          const R10::RadioResponseInfo& hinfo,
                                          const RadioFrameworkCallbacks& cbs) {
        if (code == V2::VoiceResp::k_getCurrentCallsResponse) {
            int32_t cnt = 0;
            if (AParcel_readInt32(in, &cnt) != STATUS_OK || cnt < 0 || cnt > kMaxParcelCalls) {
                return STATUS_BAD_VALUE;
            }
            hidl_vec<R12::Call> calls12(static_cast<size_t>(cnt));
            for (int32_t i = 0; i < cnt; ++i) {
                WireCall wc{};
                if (parcel::readCall(in, &wc) != STATUS_OK) return STATUS_BAD_VALUE;
                calls12[i] = toHidlCall12(wc);
            }
            if (cbs.resp12) {
                (void)cbs.resp12->getCurrentCallsResponse_1_2(hinfo, calls12).isOk();
            } else {
                hidl_vec<R10::Call> calls10(calls12.size());
                for (size_t i = 0; i < calls12.size(); ++i) calls10[i] = calls12[i].base;
                (void)cbs.resp10->getCurrentCallsResponse(hinfo, calls10).isOk();
            }
        } else if (code == V2::VoiceResp::k_dialResponse) {
            (void)cbs.resp10->dialResponse(hinfo).isOk();
        } else if (code == V2::VoiceResp::k_acceptCallResponse) {
            (void)cbs.resp10->acceptCallResponse(hinfo).isOk();
        } else if (code == V2::VoiceResp::k_rejectCallResponse) {
            (void)cbs.resp10->rejectCallResponse(hinfo).isOk();
        } else if (code == V2::VoiceResp::k_hangupConnectionResponse) {
            (void)cbs.resp10->hangupConnectionResponse(hinfo).isOk();
        } else if (code == V2::VoiceResp::k_hangupWaitingOrBackgroundResponse) {
            (void)cbs.resp10->hangupWaitingOrBackgroundResponse(hinfo).isOk();
        } else if (code == V2::VoiceResp::k_hangupForegroundResumeBackgroundResponse) {
            (void)cbs.resp10->hangupForegroundResumeBackgroundResponse(hinfo).isOk();
        } else if (code == V2::VoiceResp::k_switchWaitingOrHoldingAndActiveResponse) {
            (void)cbs.resp10->switchWaitingOrHoldingAndActiveResponse(hinfo).isOk();
        } else if (code == V2::VoiceResp::k_conferenceResponse) {
            (void)cbs.resp10->conferenceResponse(hinfo).isOk();
        } else if (code == V2::VoiceResp::k_getLastCallFailCauseResponse) {
            parcel::ParcelableReader r;
            R10::LastCallFailCauseInfo fci{};
            binder_status_t rc = r.begin(in, true);
            if (rc != STATUS_OK || !r.present) return STATUS_BAD_VALUE;
            int32_t cause = 0;
            std::string vc;
            if (r.hasMore() && AParcel_readInt32(in, &cause) != STATUS_OK) return STATUS_BAD_VALUE;
            if (r.hasMore() && parcel::readString(in, &vc) != STATUS_OK) return STATUS_BAD_VALUE;
            if (r.finish() != STATUS_OK) return STATUS_BAD_VALUE;
            fci.causeCode = static_cast<R10::LastCallFailCause>(cause);
            fci.vendorCause = vc;
            (void)cbs.resp10->getLastCallFailCauseResponse(hinfo, fci).isOk();
        } else if (code == V2::VoiceResp::k_getMuteResponse) {
            bool en = false;
            if (AParcel_readBool(in, &en) != STATUS_OK) return STATUS_BAD_VALUE;
            (void)cbs.resp10->getMuteResponse(hinfo, en).isOk();
        } else if (code == V2::VoiceResp::k_setMuteResponse) {
            (void)cbs.resp10->setMuteResponse(hinfo).isOk();
        } else if (code == V2::VoiceResp::k_sendDtmfResponse) {
            (void)cbs.resp10->sendDtmfResponse(hinfo).isOk();
        } else if (code == V2::VoiceResp::k_startDtmfResponse) {
            (void)cbs.resp10->startDtmfResponse(hinfo).isOk();
        } else if (code == V2::VoiceResp::k_stopDtmfResponse) {
            (void)cbs.resp10->stopDtmfResponse(hinfo).isOk();
        }
        return STATUS_OK;
    }

    binder_status_t dispatchMessagingResponse(transaction_code_t code,
                                              const AParcel* in,
                                              const R10::RadioResponseInfo& hinfo,
                                              const RadioFrameworkCallbacks& cbs) {
        if (code == V2::MsgResp::k_sendSmsResponse || code == V2::MsgResp::k_sendSmsExpectMoreResponse) {
            WireSendSmsResult sr{};
            if (parcel::readSendSmsResult(in, &sr) != STATUS_OK) return STATUS_BAD_VALUE;
            R10::SendSmsResult hr{};
            hr.messageRef = sr.messageRef;
            hr.ackPDU = sr.ackPDU;
            hr.errorCode = sr.errorCode;
            if (code == V2::MsgResp::k_sendSmsResponse)
                (void)cbs.resp10->sendSmsResponse(hinfo, hr).isOk();
            else
                (void)cbs.resp10->sendSMSExpectMoreResponse(hinfo, hr).isOk();
        } else if (code == V2::MsgResp::k_acknowledgeLastIncomingGsmSmsResponse) {
            (void)cbs.resp10->acknowledgeLastIncomingGsmSmsResponse(hinfo).isOk();
        } else if (code == V2::MsgResp::k_getSmscAddressResponse) {
            std::string smsc;
            if (parcel::readString(in, &smsc) != STATUS_OK) return STATUS_BAD_VALUE;
            (void)cbs.resp10->getSmscAddressResponse(hinfo, smsc).isOk();
        } else if (code == V2::MsgResp::k_setSmscAddressResponse) {
            (void)cbs.resp10->setSmscAddressResponse(hinfo).isOk();
        } else if (code == V2::MsgResp::k_reportSmsMemoryStatusResponse) {
            (void)cbs.resp10->reportSmsMemoryStatusResponse(hinfo).isOk();
        } else if (code == V2::MsgResp::k_deleteSmsOnSimResponse) {
            (void)cbs.resp10->deleteSmsOnSimResponse(hinfo).isOk();
        }
        return STATUS_OK;
    }

    std::shared_ptr<CoreLifetime> coreLife_;
    std::atomic<uint64_t> nextVendorGen_{1};
    std::atomic<int32_t> nextInternalSerial_{0x70000001};
    DomainEndpoint endpoints_[static_cast<size_t>(RadioDomain::Count)];
    RequestTracker tracker_;
    OrphanOpenTracker orphanOpens_;
    mutable std::mutex cbLock_;
    RadioFrameworkCallbacks radioCbs_;
    ConfigFrameworkCallbacks configCbs_;
    mutable std::mutex slotLock_;
    std::vector<WireSimSlotStatus> cachedSlots_;
    mutable std::mutex stateLock_;
    bool hasRadioState_ = false;
    int32_t cachedRadioState_ = 2; /* RADIO_UNAVAILABLE */
    uint64_t radioStateGen_ = 0;
    bool sawRilConnected_ = false;
    uint64_t rilConnectedGen_ = 0;
    int32_t maxActiveData_ = 1;
    std::atomic<bool> running_{false};
    std::thread monitorThread_;
};

/* ---------- HIDL IRadioConfig@1.1 Service ---------- */

class RadioConfig11Service : public C11::IRadioConfig {
public:
    explicit RadioConfig11Service(RadioBridgeCore* core) : core_(core) {}

    Return<void> setResponseFunctions(const sp<C10::IRadioConfigResponse>& resp,
                                      const sp<C10::IRadioConfigIndication>& ind) override {
        core_->setConfigCallbacks(resp, ind);
        return Void();
    }

    Return<void> getSimSlotsStatus(int32_t serial) override {
        core_->submitRequest(RadioDomain::Config, serial, RequestKind::CfgGetSimSlotsStatus,
                             V2::ConfigReq::k_getSimSlotsStatus, kDefaultTimeoutMs,
                             [](AParcel* p, int32_t vs) { return AParcel_writeInt32(p, vs); });
        return Void();
    }

    Return<void> setSimSlotsMapping(int32_t serial, const hidl_vec<uint32_t>& slotMap) override {
        std::vector<uint32_t> phys(slotMap.begin(), slotMap.end());
        std::vector<WireSlotPortMapping> mappings;
        if (!buildSlotPortMappings(phys, core_->getCachedSlots(), &mappings)) {
            auto cbs = core_->getConfigCallbacks();
            PendingRequest failed{serial, 0, RadioDomain::Config, RequestKind::CfgSetSimSlotsMapping, cbs.generation, 0, 0};
            core_->completeWithError(failed, R10::RadioError::INVALID_ARGUMENTS);
            return Void();
        }
        core_->submitRequest(RadioDomain::Config, serial, RequestKind::CfgSetSimSlotsMapping,
                             V2::ConfigReq::k_setSimSlotsMapping, kDefaultTimeoutMs,
                             [mappings](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = AParcel_writeInt32(p, static_cast<int32_t>(mappings.size()));
                                 for (const auto& m : mappings) {
                                     if (rc == STATUS_OK) rc = parcel::writeSlotPortMapping(p, m);
                                 }
                                 return rc;
                             });
        return Void();
    }

    Return<void> getPhoneCapability(int32_t serial) override {
        core_->submitRequest(RadioDomain::Config, serial, RequestKind::CfgGetPhoneCapability,
                             V2::ConfigReq::k_getPhoneCapability, kDefaultTimeoutMs,
                             [](AParcel* p, int32_t vs) { return AParcel_writeInt32(p, vs); });
        return Void();
    }

    Return<void> setPreferredDataModem(int32_t serial, uint8_t modemId) override {
        core_->submitRequest(RadioDomain::Config, serial, RequestKind::CfgSetPreferredDataModem,
                             V2::ConfigReq::k_setPreferredDataModem, kDefaultTimeoutMs,
                             [modemId](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = AParcel_writeByte(p, static_cast<int8_t>(modemId));
                                 return rc;
                             });
        return Void();
    }

    Return<void> setModemsConfig(int32_t serial, const C11::ModemsConfig& modemsConfig) override {
        uint8_t n = modemsConfig.numOfLiveModems;
        core_->submitRequest(RadioDomain::Config, serial, RequestKind::CfgSetModemsConfig,
                             V2::ConfigReq::k_setNumOfLiveModems, kDefaultTimeoutMs,
                             [n](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = AParcel_writeByte(p, static_cast<int8_t>(n));
                                 return rc;
                             });
        return Void();
    }

    Return<void> getModemsConfig(int32_t serial) override {
        core_->submitRequest(RadioDomain::Config, serial, RequestKind::CfgGetModemsConfig,
                             V2::ConfigReq::k_getNumOfLiveModems, kDefaultTimeoutMs,
                             [](AParcel* p, int32_t vs) { return AParcel_writeInt32(p, vs); });
        return Void();
    }

private:
    RadioBridgeCore* core_;
};

/* ---------- HIDL IRadio@1.4 Service ---------- */

class Radio14Service : public R14::IRadio {
public:
    explicit Radio14Service(RadioBridgeCore* core) : core_(core) {}

    Return<void> setResponseFunctions(const sp<R10::IRadioResponse>& resp,
                                      const sp<R10::IRadioIndication>& ind) override {
        core_->setRadioCallbacks(resp, ind);
        return Void();
    }

    Return<void> responseAcknowledgement() override {
        /* Bridge normalizes ACK_EXP -> SOLICITED/UNSOLICITED and acks the originating AIDL domain directly. */
        return Void();
    }

    /* --- SIM & eUICC APDU --- */
    Return<void> getIccCardStatus(int32_t serial) override {
        core_->submitRequest(RadioDomain::Sim, serial, RequestKind::SimGetIccCardStatus,
                             V2::SimReq::k_getIccCardStatus, kDefaultTimeoutMs,
                             [](AParcel* p, int32_t vs) { return AParcel_writeInt32(p, vs); });
        return Void();
    }

    Return<void> getImsiForApp(int32_t serial, const hidl_string& aid) override {
        std::string aidStr(aid.c_str());
        core_->submitRequest(RadioDomain::Sim, serial, RequestKind::SimGetImsiForApp,
                             V2::SimReq::k_getImsiForApp, kDefaultTimeoutMs,
                             [aidStr](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = parcel::writeString(p, aidStr);
                                 return rc;
                             });
        return Void();
    }

    Return<void> iccOpenLogicalChannel(int32_t serial, const hidl_string& aid, int32_t p2) override {
        std::string aidStr(aid.c_str());
        core_->submitRequest(RadioDomain::Sim, serial, RequestKind::SimIccOpenLogicalChannel,
                             V2::SimReq::k_iccOpenLogicalChannel, kApduTimeoutMs,
                             [aidStr, p2](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = parcel::writeString(p, aidStr);
                                 if (rc == STATUS_OK) rc = AParcel_writeInt32(p, p2);
                                 return rc;
                             });
        return Void();
    }

    Return<void> iccCloseLogicalChannel(int32_t serial, int32_t channelId) override {
        core_->submitRequest(RadioDomain::Sim, serial, RequestKind::SimIccCloseLogicalChannel,
                             V2::SimReq::k_iccCloseLogicalChannel, kApduTimeoutMs,
                             [channelId](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = AParcel_writeInt32(p, channelId);
                                 return rc;
                             });
        return Void();
    }

    Return<void> iccTransmitApduLogicalChannel(int32_t serial, const R10::SimApdu& message) override {
        WireSimApdu apdu{message.sessionId, message.cla, message.instruction,
                         message.p1, message.p2, message.p3, message.data.c_str(), false};
        core_->submitRequest(RadioDomain::Sim, serial, RequestKind::SimIccTransmitApduLogicalChannel,
                             V2::SimReq::k_iccTransmitApduLogicalChannel, kApduTimeoutMs,
                             [apdu](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = parcel::writeSimApdu(p, apdu);
                                 return rc;
                             });
        return Void();
    }

    Return<void> iccTransmitApduBasicChannel(int32_t serial, const R10::SimApdu& message) override {
        WireSimApdu apdu{message.sessionId, message.cla, message.instruction,
                         message.p1, message.p2, message.p3, message.data.c_str(), false};
        core_->submitRequest(RadioDomain::Sim, serial, RequestKind::SimIccTransmitApduBasicChannel,
                             V2::SimReq::k_iccTransmitApduBasicChannel, kApduTimeoutMs,
                             [apdu](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = parcel::writeSimApdu(p, apdu);
                                 return rc;
                             });
        return Void();
    }

    Return<void> iccIOForApp(int32_t serial, const R10::IccIo& iccIo) override {
        WireIccIo io{iccIo.command, iccIo.fileId, iccIo.path.c_str(), iccIo.p1, iccIo.p2, iccIo.p3,
                     iccIo.data.c_str(), iccIo.pin2.c_str(), iccIo.aid.c_str()};
        core_->submitRequest(RadioDomain::Sim, serial, RequestKind::SimIccIoForApp,
                             V2::SimReq::k_iccIoForApp, kApduTimeoutMs,
                             [io](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = parcel::writeIccIo(p, io);
                                 return rc;
                             });
        return Void();
    }

    Return<void> requestIccSimAuthentication(int32_t serial, int32_t authContext,
                                             const hidl_string& authData, const hidl_string& aid) override {
        std::string ad(authData.c_str()), aidS(aid.c_str());
        core_->submitRequest(RadioDomain::Sim, serial, RequestKind::SimRequestIccSimAuth,
                             V2::SimReq::k_requestIccSimAuthentication, kApduTimeoutMs,
                             [authContext, ad, aidS](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = AParcel_writeInt32(p, authContext);
                                 if (rc == STATUS_OK) rc = parcel::writeString(p, ad);
                                 if (rc == STATUS_OK) rc = parcel::writeString(p, aidS);
                                 return rc;
                             });
        return Void();
    }

    Return<void> supplyIccPinForApp(int32_t serial, const hidl_string& pin, const hidl_string& aid) override {
        std::string s1(pin.c_str()), s2(aid.c_str());
        core_->submitRequest(RadioDomain::Sim, serial, RequestKind::SimSupplyIccPinForApp,
                             V2::SimReq::k_supplyIccPinForApp, kDefaultTimeoutMs,
                             [s1, s2](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = parcel::writeString(p, s1);
                                 if (rc == STATUS_OK) rc = parcel::writeString(p, s2);
                                 return rc;
                             });
        return Void();
    }

    Return<void> supplyIccPukForApp(int32_t serial, const hidl_string& puk, const hidl_string& pin,
                                    const hidl_string& aid) override {
        std::string s1(puk.c_str()), s2(pin.c_str()), s3(aid.c_str());
        core_->submitRequest(RadioDomain::Sim, serial, RequestKind::SimSupplyIccPukForApp,
                             V2::SimReq::k_supplyIccPukForApp, kDefaultTimeoutMs,
                             [s1, s2, s3](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = parcel::writeString(p, s1);
                                 if (rc == STATUS_OK) rc = parcel::writeString(p, s2);
                                 if (rc == STATUS_OK) rc = parcel::writeString(p, s3);
                                 return rc;
                             });
        return Void();
    }

    Return<void> supplyIccPin2ForApp(int32_t serial, const hidl_string& pin2, const hidl_string& aid) override {
        std::string s1(pin2.c_str()), s2(aid.c_str());
        core_->submitRequest(RadioDomain::Sim, serial, RequestKind::SimSupplyIccPin2ForApp,
                             V2::SimReq::k_supplyIccPin2ForApp, kDefaultTimeoutMs,
                             [s1, s2](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = parcel::writeString(p, s1);
                                 if (rc == STATUS_OK) rc = parcel::writeString(p, s2);
                                 return rc;
                             });
        return Void();
    }

    Return<void> supplyIccPuk2ForApp(int32_t serial, const hidl_string& puk2, const hidl_string& pin2,
                                     const hidl_string& aid) override {
        std::string s1(puk2.c_str()), s2(pin2.c_str()), s3(aid.c_str());
        core_->submitRequest(RadioDomain::Sim, serial, RequestKind::SimSupplyIccPuk2ForApp,
                             V2::SimReq::k_supplyIccPuk2ForApp, kDefaultTimeoutMs,
                             [s1, s2, s3](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = parcel::writeString(p, s1);
                                 if (rc == STATUS_OK) rc = parcel::writeString(p, s2);
                                 if (rc == STATUS_OK) rc = parcel::writeString(p, s3);
                                 return rc;
                             });
        return Void();
    }

    Return<void> changeIccPinForApp(int32_t serial, const hidl_string& oldPin, const hidl_string& newPin,
                                    const hidl_string& aid) override {
        std::string s1(oldPin.c_str()), s2(newPin.c_str()), s3(aid.c_str());
        core_->submitRequest(RadioDomain::Sim, serial, RequestKind::SimChangeIccPinForApp,
                             V2::SimReq::k_changeIccPinForApp, kDefaultTimeoutMs,
                             [s1, s2, s3](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = parcel::writeString(p, s1);
                                 if (rc == STATUS_OK) rc = parcel::writeString(p, s2);
                                 if (rc == STATUS_OK) rc = parcel::writeString(p, s3);
                                 return rc;
                             });
        return Void();
    }

    Return<void> changeIccPin2ForApp(int32_t serial, const hidl_string& oldPin2, const hidl_string& newPin2,
                                     const hidl_string& aid) override {
        std::string s1(oldPin2.c_str()), s2(newPin2.c_str()), s3(aid.c_str());
        core_->submitRequest(RadioDomain::Sim, serial, RequestKind::SimChangeIccPin2ForApp,
                             V2::SimReq::k_changeIccPin2ForApp, kDefaultTimeoutMs,
                             [s1, s2, s3](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = parcel::writeString(p, s1);
                                 if (rc == STATUS_OK) rc = parcel::writeString(p, s2);
                                 if (rc == STATUS_OK) rc = parcel::writeString(p, s3);
                                 return rc;
                             });
        return Void();
    }

    Return<void> getFacilityLockForApp(int32_t serial, const hidl_string& facility, const hidl_string& password,
                                       int32_t serviceClass, const hidl_string& appId) override {
        std::string f(facility.c_str()), pw(password.c_str()), a(appId.c_str());
        core_->submitRequest(RadioDomain::Sim, serial, RequestKind::SimGetFacilityLockForApp,
                             V2::SimReq::k_getFacilityLockForApp, kDefaultTimeoutMs,
                             [f, pw, serviceClass, a](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = parcel::writeString(p, f);
                                 if (rc == STATUS_OK) rc = parcel::writeString(p, pw);
                                 if (rc == STATUS_OK) rc = AParcel_writeInt32(p, serviceClass);
                                 if (rc == STATUS_OK) rc = parcel::writeString(p, a);
                                 return rc;
                             });
        return Void();
    }

    Return<void> setFacilityLockForApp(int32_t serial, const hidl_string& facility, bool lockState,
                                       const hidl_string& password, int32_t serviceClass,
                                       const hidl_string& appId) override {
        std::string f(facility.c_str()), pw(password.c_str()), a(appId.c_str());
        core_->submitRequest(RadioDomain::Sim, serial, RequestKind::SimSetFacilityLockForApp,
                             V2::SimReq::k_setFacilityLockForApp, kDefaultTimeoutMs,
                             [f, lockState, pw, serviceClass, a](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = parcel::writeString(p, f);
                                 if (rc == STATUS_OK) rc = AParcel_writeBool(p, lockState);
                                 if (rc == STATUS_OK) rc = parcel::writeString(p, pw);
                                 if (rc == STATUS_OK) rc = AParcel_writeInt32(p, serviceClass);
                                 if (rc == STATUS_OK) rc = parcel::writeString(p, a);
                                 return rc;
                             });
        return Void();
    }

    Return<void> setSimCardPower(int32_t serial, bool powerUp) override {
        int32_t st = powerUp ? 1 : 0;
        core_->submitRequest(RadioDomain::Sim, serial, RequestKind::SimSetSimCardPower,
                             V2::SimReq::k_setSimCardPower, kDefaultTimeoutMs,
                             [st](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = AParcel_writeInt32(p, st);
                                 return rc;
                             });
        return Void();
    }

    Return<void> setSimCardPower_1_1(int32_t serial, R11::CardPowerState powerUp) override {
        int32_t st = static_cast<int32_t>(powerUp);
        core_->submitRequest(RadioDomain::Sim, serial, RequestKind::SimSetSimCardPower11,
                             V2::SimReq::k_setSimCardPower, kDefaultTimeoutMs,
                             [st](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = AParcel_writeInt32(p, st);
                                 return rc;
                             });
        return Void();
    }

    Return<void> setUiccSubscription(int32_t serial, const R10::SelectUiccSub& uiccSub) override {
        WireSelectUiccSub s{uiccSub.slot, uiccSub.appIndex,
                            static_cast<int32_t>(uiccSub.subType),
                            static_cast<int32_t>(uiccSub.actStatus)};
        core_->submitRequest(RadioDomain::Sim, serial, RequestKind::SimSetUiccSubscription,
                             V2::SimReq::k_setUiccSubscription, kDefaultTimeoutMs,
                             [s](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = parcel::writeSelectUiccSub(p, s);
                                 return rc;
                             });
        return Void();
    }

    Return<void> reportStkServiceIsRunning(int32_t serial) override {
        core_->submitRequest(RadioDomain::Sim, serial, RequestKind::SimReportStkServiceIsRunning,
                             V2::SimReq::k_reportStkServiceIsRunning, kDefaultTimeoutMs,
                             [](AParcel* p, int32_t vs) { return AParcel_writeInt32(p, vs); });
        return Void();
    }

    Return<void> sendTerminalResponseToSim(int32_t serial, const hidl_string& commandResponse) override {
        std::string s(commandResponse.c_str());
        core_->submitRequest(RadioDomain::Sim, serial, RequestKind::SimSendTerminalResponse,
                             V2::SimReq::k_sendTerminalResponseToSim, kDefaultTimeoutMs,
                             [s](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = parcel::writeString(p, s);
                                 return rc;
                             });
        return Void();
    }

    Return<void> sendEnvelope(int32_t serial, const hidl_string& command) override {
        std::string s(command.c_str());
        core_->submitRequest(RadioDomain::Sim, serial, RequestKind::SimSendEnvelope,
                             V2::SimReq::k_sendEnvelope, kDefaultTimeoutMs,
                             [s](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = parcel::writeString(p, s);
                                 return rc;
                             });
        return Void();
    }

    Return<void> sendEnvelopeWithStatus(int32_t serial, const hidl_string& contents) override {
        std::string s(contents.c_str());
        core_->submitRequest(RadioDomain::Sim, serial, RequestKind::SimSendEnvelopeWithStatus,
                             V2::SimReq::k_sendEnvelopeWithStatus, kDefaultTimeoutMs,
                             [s](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = parcel::writeString(p, s);
                                 return rc;
                             });
        return Void();
    }

    /* --- Modem --- */
    Return<void> setRadioPower(int32_t serial, bool on) override {
        core_->submitRequest(RadioDomain::Modem, serial, RequestKind::ModemSetRadioPower,
                             V2::ModemReq::k_setRadioPower, kDefaultTimeoutMs,
                             [on](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = AParcel_writeBool(p, on);
                                 if (rc == STATUS_OK) rc = AParcel_writeBool(p, false);
                                 if (rc == STATUS_OK) rc = AParcel_writeBool(p, false);
                                 return rc;
                             });
        return Void();
    }

    Return<void> getBasebandVersion(int32_t serial) override {
        core_->submitRequest(RadioDomain::Modem, serial, RequestKind::ModemGetBasebandVersion,
                             V2::ModemReq::k_getBasebandVersion, kDefaultTimeoutMs,
                             [](AParcel* p, int32_t vs) { return AParcel_writeInt32(p, vs); });
        return Void();
    }

    Return<void> getDeviceIdentity(int32_t serial) override {
        core_->submitRequest(RadioDomain::Modem, serial, RequestKind::ModemGetDeviceIdentity,
                             V2::ModemReq::k_getDeviceIdentity, kDefaultTimeoutMs,
                             [](AParcel* p, int32_t vs) { return AParcel_writeInt32(p, vs); });
        return Void();
    }

    Return<void> getRadioCapability(int32_t serial) override {
        core_->submitRequest(RadioDomain::Modem, serial, RequestKind::ModemGetRadioCapability,
                             V2::ModemReq::k_getRadioCapability, kDefaultTimeoutMs,
                             [](AParcel* p, int32_t vs) { return AParcel_writeInt32(p, vs); });
        return Void();
    }

    Return<void> setRadioCapability(int32_t serial, const R10::RadioCapability& rc) override {
        WireRadioCapability w{rc.session, static_cast<int32_t>(rc.phase), static_cast<int32_t>(rc.raf),
                              rc.logicalModemUuid.c_str(), static_cast<int32_t>(rc.status)};
        core_->submitRequest(RadioDomain::Modem, serial, RequestKind::ModemSetRadioCapability,
                             V2::ModemReq::k_setRadioCapability, kDefaultTimeoutMs,
                             [w](AParcel* p, int32_t vs) {
                                 binder_status_t r = AParcel_writeInt32(p, vs);
                                 if (r == STATUS_OK) r = parcel::writeRadioCapability(p, w);
                                 return r;
                             });
        return Void();
    }

    Return<void> enableModem(int32_t serial, bool on) override {
        core_->submitRequest(RadioDomain::Modem, serial, RequestKind::ModemEnableModem,
                             V2::ModemReq::k_enableModem, kDefaultTimeoutMs,
                             [on](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = AParcel_writeBool(p, on);
                                 return rc;
                             });
        return Void();
    }

    Return<void> getModemStackStatus(int32_t serial) override {
        core_->submitRequest(RadioDomain::Modem, serial, RequestKind::ModemGetModemStackStatus,
                             V2::ModemReq::k_getModemStackStatus, kDefaultTimeoutMs,
                             [](AParcel* p, int32_t vs) { return AParcel_writeInt32(p, vs); });
        return Void();
    }

    Return<void> nvResetConfig(int32_t serial, R10::ResetNvType resetType) override {
        int32_t rt = static_cast<int32_t>(resetType);
        core_->submitRequest(RadioDomain::Modem, serial, RequestKind::ModemNvResetConfig,
                             V2::ModemReq::k_nvResetConfig, kDefaultTimeoutMs,
                             [rt](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = AParcel_writeInt32(p, rt);
                                 return rc;
                             });
        return Void();
    }

    Return<void> requestShutdown(int32_t serial) override {
        core_->submitRequest(RadioDomain::Modem, serial, RequestKind::ModemRequestShutdown,
                             V2::ModemReq::k_requestShutdown, kDefaultTimeoutMs,
                             [](AParcel* p, int32_t vs) { return AParcel_writeInt32(p, vs); });
        return Void();
    }

    Return<void> sendDeviceState(int32_t serial, R10::DeviceStateType deviceStateType, bool state) override {
        int32_t t = static_cast<int32_t>(deviceStateType);
        core_->submitRequest(RadioDomain::Modem, serial, RequestKind::ModemSendDeviceState,
                             V2::ModemReq::k_sendDeviceState, kDefaultTimeoutMs,
                             [t, state](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = AParcel_writeInt32(p, t);
                                 if (rc == STATUS_OK) rc = AParcel_writeBool(p, state);
                                 return rc;
                             });
        return Void();
    }

    /* --- Network --- */
    Return<void> getVoiceRegistrationState(int32_t serial) override {
        core_->submitRequest(RadioDomain::Network, serial, RequestKind::NetGetVoiceRegState,
                             V2::NetReq::k_getVoiceRegistrationState, kDefaultTimeoutMs,
                             [](AParcel* p, int32_t vs) { return AParcel_writeInt32(p, vs); });
        return Void();
    }

    Return<void> getDataRegistrationState(int32_t serial) override {
        core_->submitRequest(RadioDomain::Network, serial, RequestKind::NetGetDataRegState,
                             V2::NetReq::k_getDataRegistrationState, kDefaultTimeoutMs,
                             [](AParcel* p, int32_t vs) { return AParcel_writeInt32(p, vs); });
        return Void();
    }

    Return<void> getOperator(int32_t serial) override {
        core_->submitRequest(RadioDomain::Network, serial, RequestKind::NetGetOperator,
                             V2::NetReq::k_getOperator, kDefaultTimeoutMs,
                             [](AParcel* p, int32_t vs) { return AParcel_writeInt32(p, vs); });
        return Void();
    }

    Return<void> getSignalStrength(int32_t serial) override {
        core_->submitRequest(RadioDomain::Network, serial, RequestKind::NetGetSignalStrength,
                             V2::NetReq::k_getSignalStrength, kDefaultTimeoutMs,
                             [](AParcel* p, int32_t vs) { return AParcel_writeInt32(p, vs); });
        return Void();
    }

    Return<void> getSignalStrength_1_4(int32_t serial) override {
        core_->submitRequest(RadioDomain::Network, serial, RequestKind::NetGetSignalStrength14,
                             V2::NetReq::k_getSignalStrength, kDefaultTimeoutMs,
                             [](AParcel* p, int32_t vs) { return AParcel_writeInt32(p, vs); });
        return Void();
    }

    Return<void> getVoiceRadioTechnology(int32_t serial) override {
        core_->submitRequest(RadioDomain::Network, serial, RequestKind::NetGetVoiceRadioTech,
                             V2::NetReq::k_getVoiceRadioTechnology, kDefaultTimeoutMs,
                             [](AParcel* p, int32_t vs) { return AParcel_writeInt32(p, vs); });
        return Void();
    }

    Return<void> getNetworkSelectionMode(int32_t serial) override {
        core_->submitRequest(RadioDomain::Network, serial, RequestKind::NetGetNetworkSelectionMode,
                             V2::NetReq::k_getNetworkSelectionMode, kDefaultTimeoutMs,
                             [](AParcel* p, int32_t vs) { return AParcel_writeInt32(p, vs); });
        return Void();
    }

    Return<void> setNetworkSelectionModeAutomatic(int32_t serial) override {
        core_->submitRequest(RadioDomain::Network, serial, RequestKind::NetSetNetworkSelectionAuto,
                             V2::NetReq::k_setNetworkSelectionModeAutomatic, kDefaultTimeoutMs,
                             [](AParcel* p, int32_t vs) { return AParcel_writeInt32(p, vs); });
        return Void();
    }

    Return<void> setNetworkSelectionModeManual(int32_t serial, const hidl_string& operatorNumeric) override {
        std::string op(operatorNumeric.c_str());
        core_->submitRequest(RadioDomain::Network, serial, RequestKind::NetSetNetworkSelectionManual,
                             V2::NetReq::k_setNetworkSelectionModeManual, kDefaultTimeoutMs,
                             [op](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = parcel::writeString(p, op);
                                 if (rc == STATUS_OK) rc = AParcel_writeInt32(p, 0); /* AccessNetwork::UNKNOWN */
                                 return rc;
                             });
        return Void();
    }

    Return<void> getPreferredNetworkType(int32_t serial) override {
        core_->submitRequest(RadioDomain::Network, serial, RequestKind::NetGetPreferredNetworkType,
                             V2::NetReq::k_getAllowedNetworkTypesBitmap, kDefaultTimeoutMs,
                             [](AParcel* p, int32_t vs) { return AParcel_writeInt32(p, vs); });
        return Void();
    }

    Return<void> setPreferredNetworkType(int32_t serial, R10::PreferredNetworkType nwType) override {
        int32_t raf = preferredNetworkTypeToRafBitmap(static_cast<int32_t>(nwType));
        core_->submitRequest(RadioDomain::Network, serial, RequestKind::NetSetPreferredNetworkType,
                             V2::NetReq::k_setAllowedNetworkTypesBitmap, kDefaultTimeoutMs,
                             [raf](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = AParcel_writeInt32(p, raf);
                                 return rc;
                             });
        return Void();
    }

    Return<void> getPreferredNetworkTypeBitmap(int32_t serial) override {
        core_->submitRequest(RadioDomain::Network, serial, RequestKind::NetGetPreferredNetworkTypeBitmap,
                             V2::NetReq::k_getAllowedNetworkTypesBitmap, kDefaultTimeoutMs,
                             [](AParcel* p, int32_t vs) { return AParcel_writeInt32(p, vs); });
        return Void();
    }

    Return<void> setPreferredNetworkTypeBitmap(int32_t serial,
                                               hidl_bitfield<R14::RadioAccessFamily> networkTypeBitmap) override {
        int32_t raf = static_cast<int32_t>(networkTypeBitmap);
        core_->submitRequest(RadioDomain::Network, serial, RequestKind::NetSetPreferredNetworkTypeBitmap,
                             V2::NetReq::k_setAllowedNetworkTypesBitmap, kDefaultTimeoutMs,
                             [raf](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = AParcel_writeInt32(p, raf);
                                 return rc;
                             });
        return Void();
    }

    Return<void> getImsRegistrationState(int32_t serial) override {
        core_->submitRequest(RadioDomain::Network, serial, RequestKind::NetGetImsRegState,
                             V2::NetReq::k_getImsRegistrationState, kDefaultTimeoutMs,
                             [](AParcel* p, int32_t vs) { return AParcel_writeInt32(p, vs); });
        return Void();
    }

    Return<void> setLocationUpdates(int32_t serial, bool enable) override {
        core_->submitRequest(RadioDomain::Network, serial, RequestKind::NetSetLocationUpdates,
                             V2::NetReq::k_setLocationUpdates, kDefaultTimeoutMs,
                             [enable](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = AParcel_writeBool(p, enable);
                                 return rc;
                             });
        return Void();
    }

    Return<void> setIndicationFilter(int32_t serial, hidl_bitfield<R10::IndicationFilter> indicationFilter) override {
        int32_t f = static_cast<int32_t>(indicationFilter);
        core_->submitRequest(RadioDomain::Network, serial, RequestKind::NetSetIndicationFilter,
                             V2::NetReq::k_setIndicationFilter, kDefaultTimeoutMs,
                             [f](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = AParcel_writeInt32(p, f);
                                 return rc;
                             });
        return Void();
    }

    Return<void> setIndicationFilter_1_2(int32_t serial,
                                         hidl_bitfield<R12::IndicationFilter> indicationFilter) override {
        int32_t f = static_cast<int32_t>(indicationFilter);
        core_->submitRequest(RadioDomain::Network, serial, RequestKind::NetSetIndicationFilter12,
                             V2::NetReq::k_setIndicationFilter, kDefaultTimeoutMs,
                             [f](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = AParcel_writeInt32(p, f);
                                 return rc;
                             });
        return Void();
    }

    Return<void> setCellInfoListRate(int32_t serial, int32_t rate) override {
        core_->submitRequest(RadioDomain::Network, serial, RequestKind::NetSetCellInfoListRate,
                             V2::NetReq::k_setCellInfoListRate, kDefaultTimeoutMs,
                             [rate](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = AParcel_writeInt32(p, rate);
                                 return rc;
                             });
        return Void();
    }

    Return<void> stopNetworkScan(int32_t serial) override {
        core_->submitRequest(RadioDomain::Network, serial, RequestKind::NetStopNetworkScan,
                             V2::NetReq::k_stopNetworkScan, kDefaultTimeoutMs,
                             [](AParcel* p, int32_t vs) { return AParcel_writeInt32(p, vs); });
        return Void();
    }

    /* --- Data --- */
    Return<void> setupDataCall(int32_t serial, R10::RadioTechnology radioTechnology,
                               const R10::DataProfileInfo& dataProfileInfo, bool modemCognitive,
                               bool allowRoaming, bool isRoaming) override {
        (void)modemCognitive;
        (void)isRoaming;
        int32_t an = (radioTechnology == R10::RadioTechnology::LTE ||
                      radioTechnology == R10::RadioTechnology::LTE_CA) ? 3 : 0;
        submitSetupDataCall(serial, RequestKind::DataSetupDataCall10, an,
                            fromHidlDataProfile10(dataProfileInfo), allowRoaming, 1, {}, {});
        return Void();
    }

    Return<void> setupDataCall_1_2(int32_t serial, R12::AccessNetwork accessNetwork,
                                   const R10::DataProfileInfo& dataProfileInfo, bool modemCognitive,
                                   bool roamingAllowed, bool isRoaming, R12::DataRequestReason reason,
                                   const hidl_vec<hidl_string>& addresses,
                                   const hidl_vec<hidl_string>& dnses) override {
        (void)modemCognitive;
        (void)isRoaming;
        std::vector<std::string> a, d;
        for (const auto& s : addresses) a.emplace_back(s.c_str());
        for (const auto& s : dnses) d.emplace_back(s.c_str());
        submitSetupDataCall(serial, RequestKind::DataSetupDataCall12, static_cast<int32_t>(accessNetwork),
                            fromHidlDataProfile10(dataProfileInfo), roamingAllowed,
                            static_cast<int32_t>(reason), a, d);
        return Void();
    }

    Return<void> setupDataCall_1_4(int32_t serial, R14::AccessNetwork accessNetwork,
                                   const R14::DataProfileInfo& dataProfileInfo, bool roamingAllowed,
                                   R12::DataRequestReason reason,
                                   const hidl_vec<hidl_string>& addresses,
                                   const hidl_vec<hidl_string>& dnses) override {
        std::vector<std::string> a, d;
        for (const auto& s : addresses) a.emplace_back(s.c_str());
        for (const auto& s : dnses) d.emplace_back(s.c_str());
        submitSetupDataCall(serial, RequestKind::DataSetupDataCall14, static_cast<int32_t>(accessNetwork),
                            fromHidlDataProfile14(dataProfileInfo), roamingAllowed,
                            static_cast<int32_t>(reason), a, d);
        return Void();
    }

    Return<void> deactivateDataCall(int32_t serial, int32_t cid, bool reasonRadioShutDown) override {
        int32_t r = reasonRadioShutDown ? 2 : 1;
        core_->submitRequest(RadioDomain::Data, serial, RequestKind::DataDeactivateDataCall,
                             V2::DataReq::k_deactivateDataCall, kDefaultTimeoutMs,
                             [cid, r](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = AParcel_writeInt32(p, cid);
                                 if (rc == STATUS_OK) rc = AParcel_writeInt32(p, r);
                                 return rc;
                             });
        return Void();
    }

    Return<void> deactivateDataCall_1_2(int32_t serial, int32_t cid, R12::DataRequestReason reason) override {
        int32_t r = static_cast<int32_t>(reason);
        core_->submitRequest(RadioDomain::Data, serial, RequestKind::DataDeactivateDataCall,
                             V2::DataReq::k_deactivateDataCall, kDefaultTimeoutMs,
                             [cid, r](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = AParcel_writeInt32(p, cid);
                                 if (rc == STATUS_OK) rc = AParcel_writeInt32(p, r);
                                 return rc;
                             });
        return Void();
    }

    Return<void> getDataCallList(int32_t serial) override {
        core_->submitRequest(RadioDomain::Data, serial, RequestKind::DataGetDataCallList,
                             V2::DataReq::k_getDataCallList, kDefaultTimeoutMs,
                             [](AParcel* p, int32_t vs) { return AParcel_writeInt32(p, vs); });
        return Void();
    }

    Return<void> setInitialAttachApn(int32_t serial, const R10::DataProfileInfo& dataProfileInfo,
                                     bool modemCognitive, bool isRoaming) override {
        (void)modemCognitive;
        (void)isRoaming;
        auto dp = fromHidlDataProfile10(dataProfileInfo);
        core_->submitRequest(RadioDomain::Data, serial, RequestKind::DataSetInitialAttachApn,
                             V2::DataReq::k_setInitialAttachApn, kDefaultTimeoutMs,
                             [dp](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = parcel::writeDataProfileInfo(p, dp);
                                 return rc;
                             });
        return Void();
    }

    Return<void> setInitialAttachApn_1_4(int32_t serial, const R14::DataProfileInfo& dataProfileInfo) override {
        auto dp = fromHidlDataProfile14(dataProfileInfo);
        core_->submitRequest(RadioDomain::Data, serial, RequestKind::DataSetInitialAttachApn,
                             V2::DataReq::k_setInitialAttachApn, kDefaultTimeoutMs,
                             [dp](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = parcel::writeDataProfileInfo(p, dp);
                                 return rc;
                             });
        return Void();
    }

    Return<void> setDataProfile(int32_t serial, const hidl_vec<R10::DataProfileInfo>& profiles,
                                bool isRoaming) override {
        (void)isRoaming;
        std::vector<WireDataProfileInfo> v;
        v.reserve(profiles.size());
        for (const auto& p : profiles) v.push_back(fromHidlDataProfile10(p));
        submitSetDataProfile(serial, v);
        return Void();
    }

    Return<void> setDataProfile_1_4(int32_t serial, const hidl_vec<R14::DataProfileInfo>& profiles) override {
        std::vector<WireDataProfileInfo> v;
        v.reserve(profiles.size());
        for (const auto& p : profiles) v.push_back(fromHidlDataProfile14(p));
        submitSetDataProfile(serial, v);
        return Void();
    }

    Return<void> setDataAllowed(int32_t serial, bool allow) override {
        core_->submitRequest(RadioDomain::Data, serial, RequestKind::DataSetDataAllowed,
                             V2::DataReq::k_setDataAllowed, kDefaultTimeoutMs,
                             [allow](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = AParcel_writeBool(p, allow);
                                 return rc;
                             });
        return Void();
    }

    /* --- Voice --- */
    Return<void> getCurrentCalls(int32_t serial) override {
        core_->submitRequest(RadioDomain::Voice, serial, RequestKind::VoiceGetCurrentCalls,
                             V2::VoiceReq::k_getCurrentCalls, kDefaultTimeoutMs,
                             [](AParcel* p, int32_t vs) { return AParcel_writeInt32(p, vs); });
        return Void();
    }

    Return<void> dial(int32_t serial, const R10::Dial& dialInfo) override {
        std::string addr(dialInfo.address.c_str());
        int32_t clir = static_cast<int32_t>(dialInfo.clir);
        std::vector<WireUusInfo> uus;
        uus.reserve(dialInfo.uusInfo.size());
        for (size_t i = 0; i < dialInfo.uusInfo.size(); ++i) {
            WireUusInfo u{};
            u.uusType = static_cast<int32_t>(dialInfo.uusInfo[i].uusType);
            u.uusDcs = static_cast<int32_t>(dialInfo.uusInfo[i].uusDcs);
            u.uusData = dialInfo.uusInfo[i].uusData.c_str();
            uus.push_back(std::move(u));
        }
        core_->submitRequest(RadioDomain::Voice, serial, RequestKind::VoiceDial,
                             V2::VoiceReq::k_dial, kDefaultTimeoutMs,
                             [addr, clir, uus](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = parcel::writeDial(p, addr, clir, uus);
                                 return rc;
                             });
        return Void();
    }

    Return<void> acceptCall(int32_t serial) override {
        core_->submitRequest(RadioDomain::Voice, serial, RequestKind::VoiceAcceptCall,
                             V2::VoiceReq::k_acceptCall, kDefaultTimeoutMs,
                             [](AParcel* p, int32_t vs) { return AParcel_writeInt32(p, vs); });
        return Void();
    }

    Return<void> rejectCall(int32_t serial) override {
        core_->submitRequest(RadioDomain::Voice, serial, RequestKind::VoiceRejectCall,
                             V2::VoiceReq::k_rejectCall, kDefaultTimeoutMs,
                             [](AParcel* p, int32_t vs) { return AParcel_writeInt32(p, vs); });
        return Void();
    }

    Return<void> hangup(int32_t serial, int32_t gsmIndex) override {
        core_->submitRequest(RadioDomain::Voice, serial, RequestKind::VoiceHangup,
                             V2::VoiceReq::k_hangup, kDefaultTimeoutMs,
                             [gsmIndex](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = AParcel_writeInt32(p, gsmIndex);
                                 return rc;
                             });
        return Void();
    }

    Return<void> hangupWaitingOrBackground(int32_t serial) override {
        core_->submitRequest(RadioDomain::Voice, serial, RequestKind::VoiceHangupWaiting,
                             V2::VoiceReq::k_hangupWaitingOrBackground, kDefaultTimeoutMs,
                             [](AParcel* p, int32_t vs) { return AParcel_writeInt32(p, vs); });
        return Void();
    }

    Return<void> hangupForegroundResumeBackground(int32_t serial) override {
        core_->submitRequest(RadioDomain::Voice, serial, RequestKind::VoiceHangupForeground,
                             V2::VoiceReq::k_hangupForegroundResumeBackground, kDefaultTimeoutMs,
                             [](AParcel* p, int32_t vs) { return AParcel_writeInt32(p, vs); });
        return Void();
    }

    Return<void> switchWaitingOrHoldingAndActive(int32_t serial) override {
        core_->submitRequest(RadioDomain::Voice, serial, RequestKind::VoiceSwitchCalls,
                             V2::VoiceReq::k_switchWaitingOrHoldingAndActive, kDefaultTimeoutMs,
                             [](AParcel* p, int32_t vs) { return AParcel_writeInt32(p, vs); });
        return Void();
    }

    Return<void> conference(int32_t serial) override {
        core_->submitRequest(RadioDomain::Voice, serial, RequestKind::VoiceConference,
                             V2::VoiceReq::k_conference, kDefaultTimeoutMs,
                             [](AParcel* p, int32_t vs) { return AParcel_writeInt32(p, vs); });
        return Void();
    }

    Return<void> getLastCallFailCause(int32_t serial) override {
        core_->submitRequest(RadioDomain::Voice, serial, RequestKind::VoiceGetLastCallFailCause,
                             V2::VoiceReq::k_getLastCallFailCause, kDefaultTimeoutMs,
                             [](AParcel* p, int32_t vs) { return AParcel_writeInt32(p, vs); });
        return Void();
    }

    Return<void> getMute(int32_t serial) override {
        core_->submitRequest(RadioDomain::Voice, serial, RequestKind::VoiceGetMute,
                             V2::VoiceReq::k_getMute, kDefaultTimeoutMs,
                             [](AParcel* p, int32_t vs) { return AParcel_writeInt32(p, vs); });
        return Void();
    }

    Return<void> setMute(int32_t serial, bool enable) override {
        core_->submitRequest(RadioDomain::Voice, serial, RequestKind::VoiceSetMute,
                             V2::VoiceReq::k_setMute, kDefaultTimeoutMs,
                             [enable](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = AParcel_writeBool(p, enable);
                                 return rc;
                             });
        return Void();
    }

    Return<void> sendDtmf(int32_t serial, const hidl_string& s) override {
        std::string ds(s.c_str());
        core_->submitRequest(RadioDomain::Voice, serial, RequestKind::VoiceSendDtmf,
                             V2::VoiceReq::k_sendDtmf, kDefaultTimeoutMs,
                             [ds](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = parcel::writeString(p, ds);
                                 return rc;
                             });
        return Void();
    }

    Return<void> startDtmf(int32_t serial, const hidl_string& s) override {
        std::string ds(s.c_str());
        core_->submitRequest(RadioDomain::Voice, serial, RequestKind::VoiceStartDtmf,
                             V2::VoiceReq::k_startDtmf, kDefaultTimeoutMs,
                             [ds](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = parcel::writeString(p, ds);
                                 return rc;
                             });
        return Void();
    }

    Return<void> stopDtmf(int32_t serial) override {
        core_->submitRequest(RadioDomain::Voice, serial, RequestKind::VoiceStopDtmf,
                             V2::VoiceReq::k_stopDtmf, kDefaultTimeoutMs,
                             [](AParcel* p, int32_t vs) { return AParcel_writeInt32(p, vs); });
        return Void();
    }

    /* --- Messaging --- */
    Return<void> sendSms(int32_t serial, const R10::GsmSmsMessage& message) override {
        std::string smsc(message.smscPdu.c_str()), pdu(message.pdu.c_str());
        core_->submitRequest(RadioDomain::Messaging, serial, RequestKind::MsgSendSms,
                             V2::MsgReq::k_sendSms, kDefaultTimeoutMs,
                             [smsc, pdu](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = parcel::writeGsmSmsMessage(p, smsc, pdu);
                                 return rc;
                             });
        return Void();
    }

    Return<void> sendSMSExpectMore(int32_t serial, const R10::GsmSmsMessage& message) override {
        std::string smsc(message.smscPdu.c_str()), pdu(message.pdu.c_str());
        core_->submitRequest(RadioDomain::Messaging, serial, RequestKind::MsgSendSmsExpectMore,
                             V2::MsgReq::k_sendSmsExpectMore, kDefaultTimeoutMs,
                             [smsc, pdu](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = parcel::writeGsmSmsMessage(p, smsc, pdu);
                                 return rc;
                             });
        return Void();
    }

    Return<void> acknowledgeLastIncomingGsmSms(int32_t serial, bool success,
                                               R10::SmsAcknowledgeFailCause cause) override {
        int32_t c = static_cast<int32_t>(cause);
        core_->submitRequest(RadioDomain::Messaging, serial, RequestKind::MsgAckLastGsmSms,
                             V2::MsgReq::k_acknowledgeLastIncomingGsmSms, kDefaultTimeoutMs,
                             [success, c](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = AParcel_writeBool(p, success);
                                 if (rc == STATUS_OK) rc = AParcel_writeInt32(p, c);
                                 return rc;
                             });
        return Void();
    }

    Return<void> getSmscAddress(int32_t serial) override {
        core_->submitRequest(RadioDomain::Messaging, serial, RequestKind::MsgGetSmscAddress,
                             V2::MsgReq::k_getSmscAddress, kDefaultTimeoutMs,
                             [](AParcel* p, int32_t vs) { return AParcel_writeInt32(p, vs); });
        return Void();
    }

    Return<void> setSmscAddress(int32_t serial, const hidl_string& smsc) override {
        std::string s(smsc.c_str());
        core_->submitRequest(RadioDomain::Messaging, serial, RequestKind::MsgSetSmscAddress,
                             V2::MsgReq::k_setSmscAddress, kDefaultTimeoutMs,
                             [s](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = parcel::writeString(p, s);
                                 return rc;
                             });
        return Void();
    }

    Return<void> reportSmsMemoryStatus(int32_t serial, bool available) override {
        core_->submitRequest(RadioDomain::Messaging, serial, RequestKind::MsgReportSmsMemoryStatus,
                             V2::MsgReq::k_reportSmsMemoryStatus, kDefaultTimeoutMs,
                             [available](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = AParcel_writeBool(p, available);
                                 return rc;
                             });
        return Void();
    }

    Return<void> deleteSmsOnSim(int32_t serial, int32_t index) override {
        core_->submitRequest(RadioDomain::Messaging, serial, RequestKind::MsgDeleteSmsOnSim,
                             V2::MsgReq::k_deleteSmsOnSim, kDefaultTimeoutMs,
                             [index](AParcel* p, int32_t vs) {
                                 binder_status_t rc = AParcel_writeInt32(p, vs);
                                 if (rc == STATUS_OK) rc = AParcel_writeInt32(p, index);
                                 return rc;
                             });
        return Void();
    }

    /* Auto-generated typed REQUEST_NOT_SUPPORTED overrides for remaining 68 IRadio@1.0..1.4 methods */
#include "generated/radio14_unsupported.inc"

private:
    RadioFrameworkCallbacks getFrameworkCallbacks() const {
        return core_->getRadioCallbacks();
    }

    static R10::RadioResponseInfo makeUnsupportedInfo(int32_t serial) {
        return makeErrorInfo(serial, R10::RadioError::REQUEST_NOT_SUPPORTED);
    }

    void submitSetupDataCall(int32_t serial, RequestKind kind, int32_t accessNetwork,
                             const WireDataProfileInfo& dp, bool roamingAllowed, int32_t reason,
                             const std::vector<std::string>& addresses,
                             const std::vector<std::string>& dnses) {
        core_->submitRequest(
            RadioDomain::Data, serial, kind, V2::DataReq::k_setupDataCall, kDefaultTimeoutMs,
            [accessNetwork, dp, roamingAllowed, reason, addresses, dnses](AParcel* p, int32_t vs) {
                binder_status_t rc = AParcel_writeInt32(p, vs);
                if (rc == STATUS_OK) rc = AParcel_writeInt32(p, accessNetwork);
                if (rc == STATUS_OK) rc = parcel::writeDataProfileInfo(p, dp);
                if (rc == STATUS_OK) rc = AParcel_writeBool(p, roamingAllowed);
                if (rc == STATUS_OK) rc = AParcel_writeInt32(p, reason);
                /* LinkAddress[] */
                if (rc == STATUS_OK) rc = AParcel_writeInt32(p, static_cast<int32_t>(addresses.size()));
                for (const auto& addr : addresses) {
                    if (rc != STATUS_OK) break;
                    parcel::ParcelableWriter lw;
                    rc = lw.begin(p, true);
                    if (rc == STATUS_OK) rc = parcel::writeString(p, addr);
                    if (rc == STATUS_OK) rc = AParcel_writeInt32(p, 0);
                    if (rc == STATUS_OK) rc = AParcel_writeInt64(p, -1);
                    if (rc == STATUS_OK) rc = AParcel_writeInt64(p, -1);
                    if (rc == STATUS_OK) rc = lw.finish();
                }
                /* String[] dnses */
                if (rc == STATUS_OK) rc = AParcel_writeInt32(p, static_cast<int32_t>(dnses.size()));
                for (const auto& d : dnses) {
                    if (rc == STATUS_OK) rc = parcel::writeString(p, d);
                }
                /* pduSessionId = 0, sliceInfo = null (0), matchAllRuleAllowed = false */
                if (rc == STATUS_OK) rc = AParcel_writeInt32(p, 0);
                if (rc == STATUS_OK) rc = AParcel_writeInt32(p, 0);
                if (rc == STATUS_OK) rc = AParcel_writeBool(p, false);
                return rc;
            });
    }

    void submitSetDataProfile(int32_t serial, const std::vector<WireDataProfileInfo>& profiles) {
        core_->submitRequest(
            RadioDomain::Data, serial, RequestKind::DataSetDataProfile, V2::DataReq::k_setDataProfile,
            kDefaultTimeoutMs, [profiles](AParcel* p, int32_t vs) {
                binder_status_t rc = AParcel_writeInt32(p, vs);
                if (rc == STATUS_OK) rc = AParcel_writeInt32(p, static_cast<int32_t>(profiles.size()));
                for (const auto& dp : profiles) {
                    if (rc == STATUS_OK) rc = parcel::writeDataProfileInfo(p, dp);
                }
                return rc;
            });
    }

    RadioBridgeCore* core_;
};

static int runSelfTest() {
    /* 1. Verify RequestTracker serial/domain/generation isolation, exact-once take, death, expiry */
    RequestTracker tr;
    int32_t vs1 = 0, vs2 = 0, vs3 = 0;
    if (!tr.insert(RadioDomain::Sim, 101, RequestKind::SimIccOpenLogicalChannel, 1, 10, 1000, 5000, &vs1)) return 1;
    if (!tr.insert(RadioDomain::Config, 101, RequestKind::CfgGetSimSlotsStatus, 2, 20, 1000, 5000, &vs2)) return 2;
    if (!tr.insert(RadioDomain::Sim, 102, RequestKind::SimGetIccCardStatus, 1, 10, 1000, 2000, &vs3)) return 3;
    if (vs1 == vs2 || vs2 == vs3) return 4;

    PendingRequest got{};
    /* Wrong vendorGen must not match */
    if (tr.take(RadioDomain::Sim, vs1, 999, &got)) return 5;
    /* Re-insert for exact-once verify */
    if (!tr.insert(RadioDomain::Sim, 103, RequestKind::SimIccOpenLogicalChannel, 1, 10, 1000, 5000, &vs1)) return 6;
    if (!tr.take(RadioDomain::Sim, vs1, 10, &got) || got.frameworkSerial != 103) return 7;
    if (tr.take(RadioDomain::Sim, vs1, 10, &got)) return 8; /* duplicate take rejected */

    auto expired = tr.takeExpired(3500);
    if (expired.size() != 1 || expired[0].frameworkSerial != 102) return 9;

    auto dead = tr.takeAllForDomain(RadioDomain::Config);
    if (dead.size() != 1 || dead[0].frameworkSerial != 101) return 10;

    /* 2. Verify ACK routing normalization */
    if (!responseNeedsAidlAck(kRespSolicitedAckExp) ||
        normalizeResponseTypeForHidl(kRespSolicitedAckExp) != kRespSolicited) return 11;
    if (!indicationNeedsAidlAck(kIndUnsolicitedAckExp) ||
        normalizeIndicationTypeForHidl(kIndUnsolicitedAckExp) != kIndUnsolicited) return 12;

    /* 3. Verify CardStatus EID + empty eUICC conversion */
    WireCardStatus wcs{};
    wcs.cardState = 1;
    wcs.eid = "89049032000001000000012345678901";
    wcs.atr = "3B9F96801FC78031E073FE211B66D00173000000F8";
    wcs.slotMap = {0, 0};
    auto hcs = toHidlCardStatus14(wcs);
    if (std::string(hcs.eid.c_str()) != wcs.eid || hcs.base.base.applications.size() != 0) return 13;

    /* 4. Verify SimSlotStatus flattening & MEP rejection */
    WireSimSlotStatus slot{};
    slot.cardState = 1;
    slot.eid = wcs.eid;
    slot.portInfo.push_back({"", -1, false});
    slot.portInfo.push_back({"8986012345", 0, true});
    auto view = flattenSimSlotStatus(slot);
    if (view.slotState != 1 || view.activePortId != 1 || view.iccid != "8986012345") return 14;

    std::vector<WireSlotPortMapping> mapped;
    if (!buildSlotPortMappings({0}, {slot}, &mapped) || mapped.size() != 1 ||
        mapped[0].physicalSlotId != 0 || mapped[0].portId != 1) return 15;
    /* Verify MEP_A1 (mode=1) shifts port index 0 -> HAL portId 1 (port 0 is ISD-R) */
    WireSimSlotStatus mepA1{};
    mepA1.cardState = 1;
    mepA1.supportedMepMode = 1;
    mepA1.portInfo.push_back({"8986099999", 0, true});
    if (flattenSimSlotStatus(mepA1).activePortId != 1) return 15;
    if (!buildSlotPortMappings({0}, {mepA1}, &mapped) || mapped.size() != 1 || mapped[0].portId != 1) return 15;
    slot.portInfo[0].portActive = true; /* two active ports = ambiguous MEP */
    if (buildSlotPortMappings({0}, {slot}, &mapped)) return 16;

    /* 5. Verify canonical PreferredNetworkType <-> RAF conversion & RadioError mapping */
    for (int32_t nw = 0; nw <= 22; ++nw) {
        if (nw == 3) continue; /* GSM_WCDMA_AUTO aliases GSM_WCDMA (0) in RAF bitmask */
        int32_t raf = preferredNetworkTypeToRafBitmap(nw);
        if (rafBitmapToPreferredNetworkType(raf) != nw) return 17;
    }
    if (normalizeRadioErrorForHidl14(68) != kErrOperationNotAllowed ||
        normalizeRadioErrorForHidl14(70) != kErrModemErr ||
        normalizeRadioErrorForHidl14(17) != kErrNoSuchElement) return 19;

    /* 6. Verify all 8 compiled-in AIDL V2 package hash strings are 40-char lowercase hex */
    const char* hashes[8] = {
        V2::kHashRadio, V2::kHashConfig, V2::kHashData, V2::kHashMessaging,
        V2::kHashModem, V2::kHashNetwork, V2::kHashSim, V2::kHashVoice,
    };
    for (const char* h : hashes) {
        if (!h || std::strlen(h) != 40) return 20;
        for (size_t i = 0; i < 40; ++i) {
            char c = h[i];
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return 20;
        }
    }

    /* 7. Verify HIDL service classes are constructible (all 155 + 7 virtuals implemented) */
    RadioBridgeCore core;
    sp<Radio14Service> r14 = new Radio14Service(&core);
    sp<RadioConfig11Service> c11 = new RadioConfig11Service(&core);
    if (!r14 || !c11) return 18;

    printf("PASS: android.hardware.radio@1.4-service.bridge --self-test "
           "(155 IRadio + 7 IRadioConfig virtuals, RequestTracker/ACK/CardStatus/SlotPort/RAF/Error checks OK)\n");
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && std::strcmp(argv[1], "--self-test") == 0) {
        return runSelfTest();
    }

    ALOGI("Starting HIDL radio@1.4/slot1 + radio.config@1.1/default -> SM-L705F AIDL V2 bridge");

    ABinderProcess_setThreadPoolMaxThreadCount(4);
    ABinderProcess_startThreadPool();
    android::hardware::configureRpcThreadpool(4, true);

    RadioBridgeCore core;
    sp<Radio14Service> radioSvc = new Radio14Service(&core);
    sp<RadioConfig11Service> configSvc = new RadioConfig11Service(&core);

    android::status_t stRadio = radioSvc->registerAsService("slot1");
    if (stRadio != android::OK) {
        ALOGE("Failed to register android.hardware.radio@1.4::IRadio/slot1 (status=%d)", stRadio);
        return 1;
    }
    android::status_t stCfg = configSvc->registerAsService("default");
    if (stCfg != android::OK) {
        ALOGE("Failed to register android.hardware.radio.config@1.1::IRadioConfig/default (status=%d)", stCfg);
        return 2;
    }

    ALOGI("Registered IRadio@1.4/slot1 and IRadioConfig@1.1/default; starting AIDL V2 monitor");
    core.startMonitor();
    android::hardware::joinRpcThreadpool();
    core.stopMonitor();
    return 0;
}
