/*
 * Portable C++17 Wire Codec, Data Models, Slot-Port Mapper, and Async RequestTracker
 * for HIDL android.hardware.radio@1.4 + radio.config@1.1 -> SM-L705F AIDL Radio V2.
 *
 * Compiles both on Android ARM32 (with libbinder_ndk AParcel*) and on Linux/Windows
 * host tests (-DGW_RADIO_HOST_TEST with an in-memory mock AParcel).
 */
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "generated/radio_v2_transactions.h"

#ifndef GW_RADIO_HOST_TEST
#include <android/binder_parcel.h>
#include <android/binder_status.h>
#endif

namespace gw::radio {

enum class RadioDomain : uint8_t {
    Config = 0,
    Sim = 1,
    Modem = 2,
    Network = 3,
    Data = 4,
    Voice = 5,
    Messaging = 6,
    Count = 7,
};

enum class RequestKind : uint16_t {
    GenericVoid = 0,
    /* Config */
    CfgGetSimSlotsStatus,
    CfgSetSimSlotsMapping,
    CfgGetPhoneCapability,
    CfgGetModemsConfig,
    CfgSetModemsConfig,
    CfgSetPreferredDataModem,
    /* SIM */
    SimGetIccCardStatus,
    SimGetImsiForApp,
    SimIccOpenLogicalChannel,
    SimIccCloseLogicalChannel,
    SimIccTransmitApduLogicalChannel,
    SimIccTransmitApduBasicChannel,
    SimIccIoForApp,
    SimRequestIccSimAuth,
    SimSupplyIccPinForApp,
    SimSupplyIccPukForApp,
    SimSupplyIccPin2ForApp,
    SimSupplyIccPuk2ForApp,
    SimChangeIccPinForApp,
    SimChangeIccPin2ForApp,
    SimGetFacilityLockForApp,
    SimSetFacilityLockForApp,
    SimSetSimCardPower,
    SimSetSimCardPower11,
    SimSetUiccSubscription,
    SimReportStkServiceIsRunning,
    SimSendTerminalResponse,
    SimSendEnvelope,
    SimSendEnvelopeWithStatus,
    /* Modem */
    ModemSetRadioPower,
    ModemGetBasebandVersion,
    ModemGetDeviceIdentity,
    ModemGetRadioCapability,
    ModemSetRadioCapability,
    ModemEnableModem,
    ModemGetModemStackStatus,
    ModemNvResetConfig,
    ModemRequestShutdown,
    ModemSendDeviceState,
    /* Network */
    NetGetVoiceRegState,
    NetGetDataRegState,
    NetGetOperator,
    NetGetSignalStrength,
    NetGetSignalStrength14,
    NetGetVoiceRadioTech,
    NetGetNetworkSelectionMode,
    NetSetNetworkSelectionAuto,
    NetSetNetworkSelectionManual,
    NetGetPreferredNetworkType,
    NetSetPreferredNetworkType,
    NetGetPreferredNetworkTypeBitmap,
    NetSetPreferredNetworkTypeBitmap,
    NetGetImsRegState,
    NetSetLocationUpdates,
    NetSetIndicationFilter,
    NetSetIndicationFilter12,
    NetSetCellInfoListRate,
    NetStopNetworkScan,
    /* Data */
    DataSetupDataCall10,
    DataSetupDataCall12,
    DataSetupDataCall14,
    DataDeactivateDataCall,
    DataGetDataCallList,
    DataSetInitialAttachApn,
    DataSetDataProfile,
    DataSetDataAllowed,
    /* Voice */
    VoiceGetCurrentCalls,
    VoiceDial,
    VoiceAcceptCall,
    VoiceRejectCall,
    VoiceHangup,
    VoiceHangupWaiting,
    VoiceHangupForeground,
    VoiceSwitchCalls,
    VoiceConference,
    VoiceGetLastCallFailCause,
    VoiceGetMute,
    VoiceSetMute,
    VoiceSendDtmf,
    VoiceStartDtmf,
    VoiceStopDtmf,
    /* Messaging */
    MsgSendSms,
    MsgSendSmsExpectMore,
    MsgAckLastGsmSms,
    MsgGetSmscAddress,
    MsgSetSmscAddress,
    MsgReportSmsMemoryStatus,
    MsgDeleteSmsOnSim,
};

/* RadioResponseType / RadioIndicationType wire values (identical across HIDL 1.0..1.4 & AIDL V2) */
static constexpr int32_t kRespSolicited = 0;
static constexpr int32_t kRespSolicitedAck = 1;
static constexpr int32_t kRespSolicitedAckExp = 2;

static constexpr int32_t kIndUnsolicited = 0;
static constexpr int32_t kIndUnsolicitedAckExp = 1;

/* RadioError wire values */
static constexpr int32_t kErrNone = 0;
static constexpr int32_t kErrRadioNotAvailable = 1;
static constexpr int32_t kErrGenericFailure = 2;
static constexpr int32_t kErrRequestNotSupported = 6;
static constexpr int32_t kErrOpNotAllowedDuringVoiceCall = 8;
static constexpr int32_t kErrNoSuchElement = 17;
static constexpr int32_t kErrModemErr = 40;
static constexpr int32_t kErrInvalidState = 41;
static constexpr int32_t kErrNoResources = 42;
static constexpr int32_t kErrInvalidArguments = 44;
static constexpr int32_t kErrOperationNotAllowed = 54;
static constexpr int32_t kErrInvalidResponse = 66;
static constexpr int32_t kHidlCardMaxApps = 8;

/* Explicit AIDL V2 RadioError -> Android 11 HIDL 1.4 RadioError compatibility mapping.
 * Values 0..66 and OEM 501..525 are identical; AIDL-only 67..71 are mapped explicitly. */
inline int32_t normalizeRadioErrorForHidl14(int32_t err) {
    if ((err >= 0 && err <= 66) || (err >= 501 && err <= 525)) {
        return err;
    }
    switch (err) {
        case 67: /* SIMULTANEOUS_SMS_AND_CALL_NOT_ALLOWED */
        case 69: /* BLOCKED_DUE_TO_CALL */
            return kErrOpNotAllowedDuringVoiceCall;
        case 68: /* ACCESS_BARRED */
            return kErrOperationNotAllowed;
        case 70: /* RF_HARDWARE_ISSUE */
        case 71: /* NO_RF_CALIBRATION_INFO */
            return kErrModemErr;
        default:
            return kErrGenericFailure;
    }
}

/* Expected AIDL V2 response transaction code for every tracked RequestKind. */
inline uint32_t expectedResponseTx(RequestKind kind) {
    namespace V2 = gw::radio::v2;
    switch (kind) {
        case RequestKind::CfgGetSimSlotsStatus: return V2::ConfigResp::k_getSimSlotsStatusResponse;
        case RequestKind::CfgSetSimSlotsMapping: return V2::ConfigResp::k_setSimSlotsMappingResponse;
        case RequestKind::CfgGetPhoneCapability: return V2::ConfigResp::k_getPhoneCapabilityResponse;
        case RequestKind::CfgGetModemsConfig: return V2::ConfigResp::k_getNumOfLiveModemsResponse;
        case RequestKind::CfgSetModemsConfig: return V2::ConfigResp::k_setNumOfLiveModemsResponse;
        case RequestKind::CfgSetPreferredDataModem: return V2::ConfigResp::k_setPreferredDataModemResponse;
        case RequestKind::SimGetIccCardStatus: return V2::SimResp::k_getIccCardStatusResponse;
        case RequestKind::SimGetImsiForApp: return V2::SimResp::k_getImsiForAppResponse;
        case RequestKind::SimIccOpenLogicalChannel: return V2::SimResp::k_iccOpenLogicalChannelResponse;
        case RequestKind::SimIccCloseLogicalChannel: return V2::SimResp::k_iccCloseLogicalChannelResponse;
        case RequestKind::SimIccTransmitApduLogicalChannel: return V2::SimResp::k_iccTransmitApduLogicalChannelResponse;
        case RequestKind::SimIccTransmitApduBasicChannel: return V2::SimResp::k_iccTransmitApduBasicChannelResponse;
        case RequestKind::SimIccIoForApp: return V2::SimResp::k_iccIoForAppResponse;
        case RequestKind::SimRequestIccSimAuth: return V2::SimResp::k_requestIccSimAuthenticationResponse;
        case RequestKind::SimSupplyIccPinForApp: return V2::SimResp::k_supplyIccPinForAppResponse;
        case RequestKind::SimSupplyIccPukForApp: return V2::SimResp::k_supplyIccPukForAppResponse;
        case RequestKind::SimSupplyIccPin2ForApp: return V2::SimResp::k_supplyIccPin2ForAppResponse;
        case RequestKind::SimSupplyIccPuk2ForApp: return V2::SimResp::k_supplyIccPuk2ForAppResponse;
        case RequestKind::SimChangeIccPinForApp: return V2::SimResp::k_changeIccPinForAppResponse;
        case RequestKind::SimChangeIccPin2ForApp: return V2::SimResp::k_changeIccPin2ForAppResponse;
        case RequestKind::SimGetFacilityLockForApp: return V2::SimResp::k_getFacilityLockForAppResponse;
        case RequestKind::SimSetFacilityLockForApp: return V2::SimResp::k_setFacilityLockForAppResponse;
        case RequestKind::SimSetSimCardPower:
        case RequestKind::SimSetSimCardPower11: return V2::SimResp::k_setSimCardPowerResponse;
        case RequestKind::SimSetUiccSubscription: return V2::SimResp::k_setUiccSubscriptionResponse;
        case RequestKind::SimReportStkServiceIsRunning: return V2::SimResp::k_reportStkServiceIsRunningResponse;
        case RequestKind::SimSendTerminalResponse: return V2::SimResp::k_sendTerminalResponseToSimResponse;
        case RequestKind::SimSendEnvelope: return V2::SimResp::k_sendEnvelopeResponse;
        case RequestKind::SimSendEnvelopeWithStatus: return V2::SimResp::k_sendEnvelopeWithStatusResponse;
        case RequestKind::ModemSetRadioPower: return V2::ModemResp::k_setRadioPowerResponse;
        case RequestKind::ModemGetBasebandVersion: return V2::ModemResp::k_getBasebandVersionResponse;
        case RequestKind::ModemGetDeviceIdentity: return V2::ModemResp::k_getDeviceIdentityResponse;
        case RequestKind::ModemGetRadioCapability: return V2::ModemResp::k_getRadioCapabilityResponse;
        case RequestKind::ModemSetRadioCapability: return V2::ModemResp::k_setRadioCapabilityResponse;
        case RequestKind::ModemEnableModem: return V2::ModemResp::k_enableModemResponse;
        case RequestKind::ModemGetModemStackStatus: return V2::ModemResp::k_getModemStackStatusResponse;
        case RequestKind::ModemNvResetConfig: return V2::ModemResp::k_nvResetConfigResponse;
        case RequestKind::ModemRequestShutdown: return V2::ModemResp::k_requestShutdownResponse;
        case RequestKind::ModemSendDeviceState: return V2::ModemResp::k_sendDeviceStateResponse;
        case RequestKind::NetGetVoiceRegState: return V2::NetResp::k_getVoiceRegistrationStateResponse;
        case RequestKind::NetGetDataRegState: return V2::NetResp::k_getDataRegistrationStateResponse;
        case RequestKind::NetGetOperator: return V2::NetResp::k_getOperatorResponse;
        case RequestKind::NetGetSignalStrength:
        case RequestKind::NetGetSignalStrength14: return V2::NetResp::k_getSignalStrengthResponse;
        case RequestKind::NetGetVoiceRadioTech: return V2::NetResp::k_getVoiceRadioTechnologyResponse;
        case RequestKind::NetGetNetworkSelectionMode: return V2::NetResp::k_getNetworkSelectionModeResponse;
        case RequestKind::NetSetNetworkSelectionAuto: return V2::NetResp::k_setNetworkSelectionModeAutomaticResponse;
        case RequestKind::NetSetNetworkSelectionManual: return V2::NetResp::k_setNetworkSelectionModeManualResponse;
        case RequestKind::NetGetPreferredNetworkType:
        case RequestKind::NetGetPreferredNetworkTypeBitmap: return V2::NetResp::k_getAllowedNetworkTypesBitmapResponse;
        case RequestKind::NetSetPreferredNetworkType:
        case RequestKind::NetSetPreferredNetworkTypeBitmap: return V2::NetResp::k_setAllowedNetworkTypesBitmapResponse;
        case RequestKind::NetGetImsRegState: return V2::NetResp::k_getImsRegistrationStateResponse;
        case RequestKind::NetSetLocationUpdates: return V2::NetResp::k_setLocationUpdatesResponse;
        case RequestKind::NetSetIndicationFilter:
        case RequestKind::NetSetIndicationFilter12: return V2::NetResp::k_setIndicationFilterResponse;
        case RequestKind::NetSetCellInfoListRate: return V2::NetResp::k_setCellInfoListRateResponse;
        case RequestKind::NetStopNetworkScan: return V2::NetResp::k_stopNetworkScanResponse;
        case RequestKind::DataSetupDataCall10:
        case RequestKind::DataSetupDataCall12:
        case RequestKind::DataSetupDataCall14: return V2::DataResp::k_setupDataCallResponse;
        case RequestKind::DataDeactivateDataCall: return V2::DataResp::k_deactivateDataCallResponse;
        case RequestKind::DataGetDataCallList: return V2::DataResp::k_getDataCallListResponse;
        case RequestKind::DataSetInitialAttachApn: return V2::DataResp::k_setInitialAttachApnResponse;
        case RequestKind::DataSetDataProfile: return V2::DataResp::k_setDataProfileResponse;
        case RequestKind::DataSetDataAllowed: return V2::DataResp::k_setDataAllowedResponse;
        case RequestKind::VoiceGetCurrentCalls: return V2::VoiceResp::k_getCurrentCallsResponse;
        case RequestKind::VoiceDial: return V2::VoiceResp::k_dialResponse;
        case RequestKind::VoiceAcceptCall: return V2::VoiceResp::k_acceptCallResponse;
        case RequestKind::VoiceRejectCall: return V2::VoiceResp::k_rejectCallResponse;
        case RequestKind::VoiceHangup: return V2::VoiceResp::k_hangupConnectionResponse;
        case RequestKind::VoiceHangupWaiting: return V2::VoiceResp::k_hangupWaitingOrBackgroundResponse;
        case RequestKind::VoiceHangupForeground: return V2::VoiceResp::k_hangupForegroundResumeBackgroundResponse;
        case RequestKind::VoiceSwitchCalls: return V2::VoiceResp::k_switchWaitingOrHoldingAndActiveResponse;
        case RequestKind::VoiceConference: return V2::VoiceResp::k_conferenceResponse;
        case RequestKind::VoiceGetLastCallFailCause: return V2::VoiceResp::k_getLastCallFailCauseResponse;
        case RequestKind::VoiceGetMute: return V2::VoiceResp::k_getMuteResponse;
        case RequestKind::VoiceSetMute: return V2::VoiceResp::k_setMuteResponse;
        case RequestKind::VoiceSendDtmf: return V2::VoiceResp::k_sendDtmfResponse;
        case RequestKind::VoiceStartDtmf: return V2::VoiceResp::k_startDtmfResponse;
        case RequestKind::VoiceStopDtmf: return V2::VoiceResp::k_stopDtmfResponse;
        case RequestKind::MsgSendSms: return V2::MsgResp::k_sendSmsResponse;
        case RequestKind::MsgSendSmsExpectMore: return V2::MsgResp::k_sendSmsExpectMoreResponse;
        case RequestKind::MsgAckLastGsmSms: return V2::MsgResp::k_acknowledgeLastIncomingGsmSmsResponse;
        case RequestKind::MsgGetSmscAddress: return V2::MsgResp::k_getSmscAddressResponse;
        case RequestKind::MsgSetSmscAddress: return V2::MsgResp::k_setSmscAddressResponse;
        case RequestKind::MsgReportSmsMemoryStatus: return V2::MsgResp::k_reportSmsMemoryStatusResponse;
        case RequestKind::MsgDeleteSmsOnSim: return V2::MsgResp::k_deleteSmsOnSimResponse;
        case RequestKind::GenericVoid:
        default:
            return 0u;
    }
}

/* Safety bounds against malformed parcels */
static constexpr int32_t kMaxParcelApps = 64;
static constexpr int32_t kMaxParcelSlots = 8;
static constexpr int32_t kMaxParcelPorts = 8;
static constexpr int32_t kMaxParcelCalls = 32;
static constexpr int32_t kMaxParcelDataCalls = 16;
static constexpr int32_t kMaxParcelStrings = 64;
static constexpr int32_t kMaxParcelBytes = 65536;
static constexpr int32_t kMaxParcelSize = 1024 * 1024;

inline bool responseNeedsAidlAck(int32_t respType) {
    return respType == kRespSolicitedAckExp;
}

inline int32_t normalizeResponseTypeForHidl(int32_t respType) {
    if (respType == kRespSolicitedAckExp) return kRespSolicited;
    return respType;
}

inline bool indicationNeedsAidlAck(int32_t indType) {
    return indType == kIndUnsolicitedAckExp;
}

inline int32_t normalizeIndicationTypeForHidl(int32_t indType) {
    if (indType == kIndUnsolicitedAckExp) return kIndUnsolicited;
    return indType;
}

/* ---------- Pure C++ Domain Models ---------- */

struct WireResponseInfo {
    int32_t type = kRespSolicited;
    int32_t serial = 0;
    int32_t error = kErrNone;
};

struct WireAppStatus {
    int32_t appType = 0;
    int32_t appState = 0;
    int32_t persoSubstate = 0;
    std::string aidPtr;
    std::string appLabelPtr;
    bool pin1Replaced = false;
    int32_t pin1 = 0;
    int32_t pin2 = 0;
};

struct WireSlotPortMapping {
    int32_t physicalSlotId = 0;
    int32_t portId = 0;
};

struct WireCardStatus {
    int32_t cardState = 0;
    int32_t universalPinState = 0;
    int32_t gsmUmtsSubscriptionAppIndex = -1;
    int32_t cdmaSubscriptionAppIndex = -1;
    int32_t imsSubscriptionAppIndex = -1;
    std::vector<WireAppStatus> applications;
    std::string atr;
    std::string iccid;
    std::string eid;
    WireSlotPortMapping slotMap{};
    int32_t supportedMepMode = 0;
};

struct WireSimPortInfo {
    std::string iccId;
    int32_t logicalSlotId = -1;
    bool portActive = false;
};

struct WireSimSlotStatus {
    int32_t cardState = 0;
    std::string atr;
    std::string eid;
    std::vector<WireSimPortInfo> portInfo;
    int32_t supportedMepMode = 0;
};

struct WirePhoneCapability {
    int8_t maxActiveData = 1;
    int8_t maxActiveInternetData = 1;
    bool isInternetLingeringSupported = false;
    std::vector<uint8_t> logicalModemIds;
};

struct WireIccIo {
    int32_t command = 0;
    int32_t fileId = 0;
    std::string path;
    int32_t p1 = 0;
    int32_t p2 = 0;
    int32_t p3 = 0;
    std::string data;
    std::string pin2;
    std::string aid;
};

struct WireIccIoResult {
    int32_t sw1 = 0;
    int32_t sw2 = 0;
    std::string simResponse;
};

struct WireSimApdu {
    int32_t sessionId = 0;
    int32_t cla = 0;
    int32_t instruction = 0;
    int32_t p1 = 0;
    int32_t p2 = 0;
    int32_t p3 = 0;
    std::string data;
    bool isEs10 = false;
};

struct WireSimRefreshResult {
    int32_t type = 0;
    int32_t efId = 0;
    std::string aid;
};

struct WireSelectUiccSub {
    int32_t slot = 0;
    int32_t appIndex = 0;
    int32_t subType = 0;
    int32_t actStatus = 0;
};

struct WireRadioCapability {
    int32_t session = 0;
    int32_t phase = 0;
    int32_t raf = 0;
    std::string logicalModemUuid;
    int32_t status = 0;
};

struct WireOperatorInfo {
    std::string alphaLong;
    std::string alphaShort;
    std::string operatorNumeric;
    int32_t status = 0;
};

struct WireCellIdentity {
    int32_t tag = 0; /* 0=noinit, 1=gsm, 2=wcdma, 3=tdscdma, 4=cdma, 5=lte, 6=nr */
    std::string mcc;
    std::string mnc;
    int32_t ci = INT32_MAX;
    int32_t pci = INT32_MAX;
    int32_t tac = INT32_MAX;
    int32_t earfcn = INT32_MAX;
    int32_t bandwidth = INT32_MAX;
    int32_t lac = INT32_MAX;
    int32_t cid = INT32_MAX;
    int32_t psc = INT32_MAX;
    int32_t arfcn = INT32_MAX;
    int8_t bsic = 0;
    WireOperatorInfo opNames;
};

struct WireRegStateResult {
    int32_t regState = 0;
    int32_t rat = 0;
    int32_t reasonForDenial = 0;
    WireCellIdentity cellIdentity;
    std::string registeredPlmn;
    bool hasEutranInfo = false;
    bool isVopsSupported = false;
    bool isEmcBearerSupported = false;
    bool isEndcAvailable = false;
    bool isDcNrRestricted = false;
    bool isNrAvailable = false;
};

struct WireSignalStrength {
    /* GSM */
    int32_t gsmSignalStrength = 99;
    int32_t gsmBitErrorRate = 99;
    int32_t gsmTimingAdvance = INT32_MAX;
    /* WCDMA */
    int32_t wcdmaSignalStrength = 99;
    int32_t wcdmaBitErrorRate = 99;
    int32_t wcdmaRscp = 255;
    int32_t wcdmaEcno = 255;
    /* LTE */
    int32_t lteSignalStrength = 99;
    int32_t lteRsrp = INT32_MAX;
    int32_t lteRsrq = INT32_MAX;
    int32_t lteRssnr = INT32_MAX;
    int32_t lteCqi = INT32_MAX;
    int32_t lteTimingAdvance = INT32_MAX;
};

struct WireDataProfileInfo {
    int32_t profileId = -1;
    std::string apn;
    int32_t protocol = 0;
    int32_t roamingProtocol = 0;
    int32_t authType = 0;
    std::string user;
    std::string password;
    int32_t type = 0;
    int32_t maxConnsTime = 0;
    int32_t maxConns = 0;
    int32_t waitTime = 0;
    bool enabled = true;
    int32_t supportedApnTypesBitmap = 0;
    int32_t bearerBitmap = 0;
    int32_t mtuV4 = 0;
    int32_t mtuV6 = 0;
    bool preferred = false;
    bool persistent = false;
    bool alwaysOn = false;
};

struct WireSetupDataCallResult {
    int32_t cause = 0;
    int64_t suggestedRetryTime = -1;
    int32_t cid = -1;
    int32_t active = 0;
    int32_t type = 0;
    std::string ifname;
    std::vector<std::string> addresses;
    std::vector<std::string> dnses;
    std::vector<std::string> gateways;
    std::vector<std::string> pcscf;
    int32_t mtuV4 = 0;
    int32_t mtuV6 = 0;
};

struct WireUusInfo {
    int32_t uusType = 0;
    int32_t uusDcs = 0;
    std::string uusData;
};

struct WireCdmaSignalInfoRecord {
    bool isPresent = false;
    int8_t signalType = 0;
    int8_t alertPitch = 0;
    int8_t signal = 0;
};

struct WireCall {
    int32_t state = 0;
    int32_t index = 0;
    int32_t toa = 0;
    bool isMpty = false;
    bool isMT = false;
    int8_t als = 0;
    bool isVoice = true;
    bool isVoicePrivacy = false;
    std::string number;
    int32_t numberPresentation = 0;
    std::string name;
    int32_t namePresentation = 0;
    std::vector<WireUusInfo> uusInfo;
    int32_t audioQuality = 0;
};

struct WireSendSmsResult {
    int32_t messageRef = 0;
    std::string ackPDU;
    int32_t errorCode = -1;
};

/* ---------- Slot-Port Mapping Helper ---------- */

struct ResolvedSlotView {
    int32_t cardState = 0;
    int32_t slotState = 0; /* 0=INACTIVE, 1=ACTIVE */
    std::string atr;
    uint32_t logicalSlotId = 0;
    std::string iccid;
    std::string eid;
    int32_t activePortId = 0;
};

/* Convert SimSlotStatus.portInfo array index -> AIDL HAL portId per AOSP PortUtils:
 * For MEP_A1 (1) / MEP_A2 (2), HAL port 0 is ISD-R so profile ports are 1-based (portIndex + 1).
 * For NONE (0) / MEP_B (3), HAL portId == portIndex. */
inline int32_t portIndexToHalPortId(int32_t supportedMepMode, int32_t portIndex) {
    if (supportedMepMode == 1 || supportedMepMode == 2) {
        return portIndex + 1;
    }
    return portIndex;
}

inline ResolvedSlotView flattenSimSlotStatus(const WireSimSlotStatus& s) {
    ResolvedSlotView out{};
    out.cardState = s.cardState;
    out.atr = s.atr;
    out.eid = s.eid;
    out.slotState = 0;
    out.logicalSlotId = 0;
    out.activePortId = portIndexToHalPortId(s.supportedMepMode, 0);
    for (size_t i = 0; i < s.portInfo.size(); ++i) {
        const auto& pi = s.portInfo[i];
        if (pi.portActive) {
            out.slotState = 1;
            out.logicalSlotId = (pi.logicalSlotId >= 0) ? static_cast<uint32_t>(pi.logicalSlotId) : 0u;
            out.iccid = pi.iccId;
            out.activePortId = portIndexToHalPortId(s.supportedMepMode, static_cast<int32_t>(i));
            return out;
        }
    }
    if (!s.portInfo.empty()) {
        out.iccid = s.portInfo[0].iccId;
        if (s.portInfo[0].logicalSlotId >= 0) {
            out.logicalSlotId = static_cast<uint32_t>(s.portInfo[0].logicalSlotId);
        }
    }
    return out;
}

/* Maps HIDL logical-slot->physical-slot vector to AIDL SlotPortMapping[].
 * Requires validated current cached SimSlotStatus, rejects duplicate physical slots,
 * rejects out-of-range physical slots, applies MEP-mode-dependent portId mapping,
 * and rejects ambiguous MEP / unresolved multi-port targets rather than silently guessing. */
inline bool buildSlotPortMappings(const std::vector<uint32_t>& hidlPhysicalSlots,
                                  const std::vector<WireSimSlotStatus>& cachedSlots,
                                  std::vector<WireSlotPortMapping>* outMappings) {
    if (!outMappings || hidlPhysicalSlots.empty() ||
        hidlPhysicalSlots.size() > static_cast<size_t>(kMaxParcelSlots) ||
        cachedSlots.empty()) {
        return false;
    }
    outMappings->clear();
    std::vector<uint32_t> seenPhys;
    seenPhys.reserve(hidlPhysicalSlots.size());
    for (uint32_t phys : hidlPhysicalSlots) {
        if (phys >= static_cast<uint32_t>(kMaxParcelSlots) || phys >= cachedSlots.size()) {
            outMappings->clear();
            return false;
        }
        if (std::find(seenPhys.begin(), seenPhys.end(), phys) != seenPhys.end()) {
            outMappings->clear();
            return false; /* Duplicate physical slot mapping */
        }
        seenPhys.push_back(phys);
        const auto& slot = cachedSlots[phys];
        int32_t chosenPort = -1;
        int activeCount = 0;
        for (size_t p = 0; p < slot.portInfo.size(); ++p) {
            if (slot.portInfo[p].portActive) {
                chosenPort = portIndexToHalPortId(slot.supportedMepMode, static_cast<int32_t>(p));
                activeCount++;
            }
        }
        if (activeCount > 1) {
            outMappings->clear();
            return false; /* Ambiguous MEP slot mapping not representable in Android 11 HIDL */
        }
        if (activeCount == 0) {
            /* Only allow unambiguous single-port non-MEP slot when port is currently inactive */
            if (slot.supportedMepMode != 0 || slot.portInfo.size() > 1) {
                outMappings->clear();
                return false;
            }
            chosenPort = 0;
        }
        outMappings->push_back(WireSlotPortMapping{static_cast<int32_t>(phys), chosenPort});
    }
    return true;
}

/* ---------- Async Request Tracker ---------- */

struct PendingRequest {
    int32_t frameworkSerial = 0;
    int32_t vendorSerial = 0;
    RadioDomain domain = RadioDomain::Sim;
    RequestKind kind = RequestKind::GenericVoid;
    uint64_t clientGeneration = 0;
    uint64_t vendorGeneration = 0;
    int64_t deadlineMs = 0;
};

/* Bounded tracker for timed-out / abandoned iccOpenLogicalChannel requests so a late
 * successful open can be closed once on the same SIM generation without leaking UICC channels. */
class OrphanOpenTracker {
public:
    static constexpr size_t kMaxOrphans = 64;

    void record(uint64_t vendorGen, int32_t vendorSerial, int64_t nowMs) {
        std::lock_guard<std::mutex> g(lock_);
        if (orphans_.size() >= kMaxOrphans) {
            auto oldest = orphans_.begin();
            for (auto it = orphans_.begin(); it != orphans_.end(); ++it) {
                if (it->second < oldest->second) oldest = it;
            }
            if (oldest != orphans_.end()) orphans_.erase(oldest);
        }
        orphans_[Key{vendorGen, vendorSerial}] = nowMs;
    }

    bool consume(uint64_t vendorGen, int32_t vendorSerial) {
        std::lock_guard<std::mutex> g(lock_);
        auto it = orphans_.find(Key{vendorGen, vendorSerial});
        if (it == orphans_.end()) return false;
        orphans_.erase(it);
        return true;
    }

    void clearGeneration(uint64_t vendorGen) {
        std::lock_guard<std::mutex> g(lock_);
        for (auto it = orphans_.begin(); it != orphans_.end();) {
            if (it->first.first == vendorGen) {
                it = orphans_.erase(it);
            } else {
                ++it;
            }
        }
    }

    size_t size() const {
        std::lock_guard<std::mutex> g(lock_);
        return orphans_.size();
    }

private:
    using Key = std::pair<uint64_t, int32_t>;
    mutable std::mutex lock_;
    std::map<Key, int64_t> orphans_;
};

class RequestTracker {
public:
    static constexpr size_t kMaxPending = 256;

    bool insert(RadioDomain domain,
                int32_t frameworkSerial,
                RequestKind kind,
                uint64_t clientGen,
                uint64_t vendorGen,
                int64_t nowMs,
                int64_t timeoutMs,
                int32_t* outVendorSerial) {
        if (!outVendorSerial) return false;
        std::lock_guard<std::mutex> g(lock_);
        if (pending_.size() >= kMaxPending) return false;
        int32_t vser = 0;
        Key key{domain, 0};
        bool allocated = false;
        for (size_t attempt = 0; attempt <= kMaxPending; ++attempt) {
            int32_t cand = nextVendorSerial_++;
            if (nextVendorSerial_ <= 0 || nextVendorSerial_ > 1000000000) {
                nextVendorSerial_ = 1;
            }
            Key candKey{domain, cand};
            if (pending_.find(candKey) == pending_.end()) {
                vser = cand;
                key = candKey;
                allocated = true;
                break;
            }
        }
        if (!allocated) return false;
        PendingRequest req{};
        req.frameworkSerial = frameworkSerial;
        req.vendorSerial = vser;
        req.domain = domain;
        req.kind = kind;
        req.clientGeneration = clientGen;
        req.vendorGeneration = vendorGen;
        req.deadlineMs = nowMs + timeoutMs;
        auto ins = pending_.emplace(key, req);
        if (!ins.second) return false;
        *outVendorSerial = vser;
        return true;
    }

    /* Exact-once lookup & removal; rejects stale vendorGeneration callbacks WITHOUT
     * erasing a request belonging to a newer generation. */
    bool take(RadioDomain domain, int32_t vendorSerial, uint64_t currentVendorGen, PendingRequest* out) {
        std::lock_guard<std::mutex> g(lock_);
        Key key{domain, vendorSerial};
        auto it = pending_.find(key);
        if (it == pending_.end()) return false;
        if (it->second.vendorGeneration != currentVendorGen) {
            return false;
        }
        if (out) *out = it->second;
        pending_.erase(it);
        return true;
    }

    /* Peek without removing (used for intermediate SOLICITED_ACK / acknowledgeRequest). */
    bool peek(RadioDomain domain, int32_t vendorSerial, uint64_t currentVendorGen, PendingRequest* out) const {
        std::lock_guard<std::mutex> g(lock_);
        Key key{domain, vendorSerial};
        auto it = pending_.find(key);
        if (it == pending_.end()) return false;
        if (it->second.vendorGeneration != currentVendorGen) return false;
        if (out) *out = it->second;
        return true;
    }

    std::vector<PendingRequest> takeAllForDomainGen(RadioDomain domain, uint64_t deadVendorGen) {
        std::lock_guard<std::mutex> g(lock_);
        std::vector<PendingRequest> out;
        for (auto it = pending_.begin(); it != pending_.end();) {
            if (it->first.first == domain && it->second.vendorGeneration == deadVendorGen) {
                out.push_back(it->second);
                it = pending_.erase(it);
            } else {
                ++it;
            }
        }
        return out;
    }

    std::vector<PendingRequest> takeAllForDomain(RadioDomain domain) {
        std::lock_guard<std::mutex> g(lock_);
        std::vector<PendingRequest> out;
        for (auto it = pending_.begin(); it != pending_.end();) {
            if (it->first.first == domain) {
                out.push_back(it->second);
                it = pending_.erase(it);
            } else {
                ++it;
            }
        }
        return out;
    }

    /* Atomically removes expired requests and, when orphanOpens is provided, records any
     * expired SimIccOpenLogicalChannel BEFORE releasing lock_ so a racing late response
     * can never slip between pending removal and orphan registration. */
    std::vector<PendingRequest> takeExpired(int64_t nowMs, OrphanOpenTracker* orphanOpens = nullptr) {
        std::lock_guard<std::mutex> g(lock_);
        std::vector<PendingRequest> out;
        for (auto it = pending_.begin(); it != pending_.end();) {
            if (it->second.deadlineMs <= nowMs) {
                if (orphanOpens && it->second.kind == RequestKind::SimIccOpenLogicalChannel) {
                    orphanOpens->record(it->second.vendorGeneration, it->second.vendorSerial, nowMs);
                }
                out.push_back(it->second);
                it = pending_.erase(it);
            } else {
                ++it;
            }
        }
        return out;
    }

    size_t size() const {
        std::lock_guard<std::mutex> g(lock_);
        return pending_.size();
    }

private:
    using Key = std::pair<RadioDomain, int32_t>;
    mutable std::mutex lock_;
    int32_t nextVendorSerial_ = 1;
    std::map<Key, PendingRequest> pending_;
};

/* ---------- Bounded AParcel Codec (Android NDK & Host Mock) ---------- */

namespace parcel {

inline bool stringAllocator(void* stringData, int32_t length, char** buffer) {
    auto* s = static_cast<std::string*>(stringData);
    if (length < 0) {
        s->clear();
        *buffer = nullptr;
        return true;
    }
    if (length == 0 || length > kMaxParcelBytes) {
        return false;
    }
    /* NDK passes length INCLUDING NUL terminator; resize full length for thread-safe buffer. */
    s->resize(static_cast<size_t>(length));
    *buffer = &(*s)[0];
    return true;
}

inline binder_status_t readString(const AParcel* p, std::string* out) {
    out->clear();
    binder_status_t rc = AParcel_readString(p, out, stringAllocator);
    if (rc == STATUS_OK && !out->empty() && out->back() == '\0') {
        out->pop_back();
    }
    return rc;
}

inline binder_status_t writeString(AParcel* p, const std::string& s) {
    if (s.size() > static_cast<size_t>(kMaxParcelBytes)) return STATUS_BAD_VALUE;
    return AParcel_writeString(p, s.c_str(), static_cast<int32_t>(s.size()));
}

inline bool byteVecAllocator(void* vecData, int32_t length, int8_t** buffer) {
    auto* v = static_cast<std::vector<uint8_t>*>(vecData);
    if (length < 0) {
        v->clear();
        *buffer = nullptr;
        return true;
    }
    if (length > kMaxParcelBytes) return false;
    v->resize(static_cast<size_t>(length));
    *buffer = v->empty() ? nullptr : reinterpret_cast<int8_t*>(v->data());
    return true;
}

inline binder_status_t readByteVec(const AParcel* p, std::vector<uint8_t>* out) {
    out->clear();
    return AParcel_readByteArray(p, out, byteVecAllocator);
}

inline binder_status_t writeByteVec(AParcel* p, const std::vector<uint8_t>& v) {
    if (v.size() > static_cast<size_t>(kMaxParcelBytes)) return STATUS_BAD_VALUE;
    return AParcel_writeByteArray(
        p,
        v.empty() ? nullptr : reinterpret_cast<const int8_t*>(v.data()),
        static_cast<int32_t>(v.size()));
}

inline binder_status_t readStringVec(const AParcel* p, std::vector<std::string>* out) {
    out->clear();
    int32_t count = 0;
    binder_status_t rc = AParcel_readInt32(p, &count);
    if (rc != STATUS_OK) return rc;
    if (count < 0) return STATUS_OK; /* null array */
    if (count > kMaxParcelStrings) return STATUS_BAD_VALUE;
    out->reserve(static_cast<size_t>(count));
    for (int32_t i = 0; i < count; ++i) {
        std::string s;
        rc = readString(p, &s);
        if (rc != STATUS_OK) return rc;
        out->push_back(std::move(s));
    }
    return STATUS_OK;
}

/* Bounded parcelable scope: reads int32 presence + int32 sizeIncludingSizeField.
 * Enforces optional parentEnd bound for nested parcelables without depending on AParcel_getDataSize(). */
struct ParcelableReader {
    const AParcel* p = nullptr;
    int32_t startPos = 0;
    int32_t endPos = 0;
    bool present = false;

    binder_status_t begin(const AParcel* parcel, bool hasPresenceFlag = true, int32_t parentEnd = -1) {
        p = parcel;
        present = true;
        int32_t curPos = AParcel_getDataPosition(p);
        if (curPos < 0) return STATUS_BAD_VALUE;
        if (parentEnd >= 0 && curPos > parentEnd) return STATUS_BAD_VALUE;
        if (hasPresenceFlag) {
            if (parentEnd >= 0 && curPos > parentEnd - 4) return STATUS_BAD_VALUE;
            int32_t nonNull = 0;
            binder_status_t rc = AParcel_readInt32(p, &nonNull);
            if (rc != STATUS_OK) return rc;
            if (nonNull == 0) {
                present = false;
                return STATUS_OK;
            }
        }
        startPos = AParcel_getDataPosition(p);
        if (startPos < 0) return STATUS_BAD_VALUE;
        if (parentEnd >= 0 && startPos > parentEnd - 4) return STATUS_BAD_VALUE;
        int32_t sz = 0;
        binder_status_t rc = AParcel_readInt32(p, &sz);
        if (rc != STATUS_OK) return rc;
        if (sz < 4 || sz > kMaxParcelSize) return STATUS_BAD_VALUE;
        if (startPos > std::numeric_limits<int32_t>::max() - sz) return STATUS_BAD_VALUE;
        endPos = startPos + sz;
        if (parentEnd >= 0 && endPos > parentEnd) return STATUS_BAD_VALUE;
        return STATUS_OK;
    }

    bool hasMore() const {
        return present && AParcel_getDataPosition(p) < endPos;
    }

    binder_status_t finish() const {
        if (!present) return STATUS_OK;
        int32_t pos = AParcel_getDataPosition(p);
        if (pos < startPos + 4 || pos > endPos) return STATUS_BAD_VALUE;
        return AParcel_setDataPosition(p, endPos);
    }
};

struct ParcelableWriter {
    AParcel* p = nullptr;
    int32_t startPos = 0;

    binder_status_t begin(AParcel* parcel, bool writePresenceFlag = true) {
        p = parcel;
        if (writePresenceFlag) {
            binder_status_t rc = AParcel_writeInt32(p, 1);
            if (rc != STATUS_OK) return rc;
        }
        startPos = AParcel_getDataPosition(p);
        return AParcel_writeInt32(p, 0); /* placeholder for sizeIncludingSizeField */
    }

    binder_status_t finish() const {
        int32_t endPos = AParcel_getDataPosition(p);
        if (endPos < startPos + 4) return STATUS_BAD_VALUE;
        binder_status_t rc = AParcel_setDataPosition(p, startPos);
        if (rc != STATUS_OK) return rc;
        rc = AParcel_writeInt32(p, endPos - startPos);
        if (rc != STATUS_OK) return rc;
        return AParcel_setDataPosition(p, endPos);
    }
};

inline binder_status_t readResponseInfo(const AParcel* p, WireResponseInfo* out, bool hasPresence = true) {
    ParcelableReader r;
    binder_status_t rc = r.begin(p, hasPresence);
    if (rc != STATUS_OK || !r.present) return (rc == STATUS_OK) ? STATUS_BAD_VALUE : rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->type)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->serial)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->error)) != STATUS_OK) return rc;
    return r.finish();
}

inline binder_status_t writeResponseInfo(AParcel* p, const WireResponseInfo& in, bool writePresence = true) {
    ParcelableWriter w;
    binder_status_t rc = w.begin(p, writePresence);
    if (rc != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, in.type)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, in.serial)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, in.error)) != STATUS_OK) return rc;
    return w.finish();
}

inline binder_status_t readSlotPortMapping(const AParcel* p, WireSlotPortMapping* out, int32_t parentEnd = -1) {
    ParcelableReader r;
    binder_status_t rc = r.begin(p, true, parentEnd);
    if (rc != STATUS_OK) return rc;
    if (!r.present) return STATUS_OK;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->physicalSlotId)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->portId)) != STATUS_OK) return rc;
    return r.finish();
}

inline binder_status_t writeSlotPortMapping(AParcel* p, const WireSlotPortMapping& in) {
    ParcelableWriter w;
    binder_status_t rc = w.begin(p, true);
    if (rc != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, in.physicalSlotId)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, in.portId)) != STATUS_OK) return rc;
    return w.finish();
}

inline binder_status_t readAppStatus(const AParcel* p, WireAppStatus* out, int32_t parentEnd = -1) {
    ParcelableReader r;
    binder_status_t rc = r.begin(p, true, parentEnd);
    if (rc != STATUS_OK) return rc;
    if (!r.present) return STATUS_OK;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->appType)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->appState)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->persoSubstate)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = readString(p, &out->aidPtr)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = readString(p, &out->appLabelPtr)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readBool(p, &out->pin1Replaced)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->pin1)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->pin2)) != STATUS_OK) return rc;
    return r.finish();
}

inline binder_status_t readCardStatus(const AParcel* p, WireCardStatus* out) {
    ParcelableReader r;
    binder_status_t rc = r.begin(p, true);
    if (rc != STATUS_OK) return rc;
    if (!r.present) return STATUS_BAD_VALUE;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->cardState)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->universalPinState)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->gsmUmtsSubscriptionAppIndex)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->cdmaSubscriptionAppIndex)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->imsSubscriptionAppIndex)) != STATUS_OK) return rc;
    if (r.hasMore()) {
        int32_t count = 0;
        if ((rc = AParcel_readInt32(p, &count)) != STATUS_OK) return rc;
        if (count > kMaxParcelApps) return STATUS_BAD_VALUE;
        out->applications.clear();
        if (count > 0) {
            out->applications.reserve(static_cast<size_t>(count));
            for (int32_t i = 0; i < count; ++i) {
                WireAppStatus app{};
                if ((rc = readAppStatus(p, &app, r.endPos)) != STATUS_OK) return rc;
                out->applications.push_back(std::move(app));
            }
        }
    }
    if (r.hasMore() && (rc = readString(p, &out->atr)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = readString(p, &out->iccid)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = readString(p, &out->eid)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = readSlotPortMapping(p, &out->slotMap, r.endPos)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->supportedMepMode)) != STATUS_OK) return rc;
    return r.finish();
}

inline binder_status_t readSimPortInfo(const AParcel* p, WireSimPortInfo* out, int32_t parentEnd = -1) {
    ParcelableReader r;
    binder_status_t rc = r.begin(p, true, parentEnd);
    if (rc != STATUS_OK) return rc;
    if (!r.present) return STATUS_OK;
    if (r.hasMore() && (rc = readString(p, &out->iccId)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->logicalSlotId)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readBool(p, &out->portActive)) != STATUS_OK) return rc;
    return r.finish();
}

inline binder_status_t readSimSlotStatus(const AParcel* p, WireSimSlotStatus* out) {
    ParcelableReader r;
    binder_status_t rc = r.begin(p, true);
    if (rc != STATUS_OK) return rc;
    if (!r.present) return STATUS_OK;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->cardState)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = readString(p, &out->atr)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = readString(p, &out->eid)) != STATUS_OK) return rc;
    if (r.hasMore()) {
        int32_t count = 0;
        if ((rc = AParcel_readInt32(p, &count)) != STATUS_OK) return rc;
        if (count > kMaxParcelPorts) return STATUS_BAD_VALUE;
        out->portInfo.clear();
        if (count > 0) {
            out->portInfo.reserve(static_cast<size_t>(count));
            for (int32_t i = 0; i < count; ++i) {
                WireSimPortInfo pi{};
                if ((rc = readSimPortInfo(p, &pi, r.endPos)) != STATUS_OK) return rc;
                out->portInfo.push_back(std::move(pi));
            }
        }
    }
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->supportedMepMode)) != STATUS_OK) return rc;
    return r.finish();
}

inline binder_status_t readSimSlotStatusVec(const AParcel* p, std::vector<WireSimSlotStatus>* out) {
    out->clear();
    int32_t count = 0;
    binder_status_t rc = AParcel_readInt32(p, &count);
    if (rc != STATUS_OK) return rc;
    if (count < 0) return STATUS_OK;
    if (count > kMaxParcelSlots) return STATUS_BAD_VALUE;
    out->reserve(static_cast<size_t>(count));
    for (int32_t i = 0; i < count; ++i) {
        WireSimSlotStatus s{};
        if ((rc = readSimSlotStatus(p, &s)) != STATUS_OK) return rc;
        out->push_back(std::move(s));
    }
    return STATUS_OK;
}

inline binder_status_t readPhoneCapability(const AParcel* p, WirePhoneCapability* out) {
    ParcelableReader r;
    binder_status_t rc = r.begin(p, true);
    if (rc != STATUS_OK || !r.present) return (rc == STATUS_OK) ? STATUS_BAD_VALUE : rc;
    if (r.hasMore() && (rc = AParcel_readByte(p, &out->maxActiveData)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readByte(p, &out->maxActiveInternetData)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readBool(p, &out->isInternetLingeringSupported)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = readByteVec(p, &out->logicalModemIds)) != STATUS_OK) return rc;
    return r.finish();
}

inline binder_status_t writeSimApdu(AParcel* p, const WireSimApdu& in) {
    ParcelableWriter w;
    binder_status_t rc = w.begin(p, true);
    if (rc != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, in.sessionId)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, in.cla)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, in.instruction)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, in.p1)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, in.p2)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, in.p3)) != STATUS_OK) return rc;
    if ((rc = writeString(p, in.data)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeBool(p, in.isEs10)) != STATUS_OK) return rc;
    return w.finish();
}

inline binder_status_t writeIccIo(AParcel* p, const WireIccIo& in) {
    ParcelableWriter w;
    binder_status_t rc = w.begin(p, true);
    if (rc != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, in.command)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, in.fileId)) != STATUS_OK) return rc;
    if ((rc = writeString(p, in.path)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, in.p1)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, in.p2)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, in.p3)) != STATUS_OK) return rc;
    if ((rc = writeString(p, in.data)) != STATUS_OK) return rc;
    if ((rc = writeString(p, in.pin2)) != STATUS_OK) return rc;
    if ((rc = writeString(p, in.aid)) != STATUS_OK) return rc;
    return w.finish();
}

inline binder_status_t readIccIoResult(const AParcel* p, WireIccIoResult* out) {
    ParcelableReader r;
    binder_status_t rc = r.begin(p, true);
    if (rc != STATUS_OK || !r.present) return (rc == STATUS_OK) ? STATUS_BAD_VALUE : rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->sw1)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->sw2)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = readString(p, &out->simResponse)) != STATUS_OK) return rc;
    return r.finish();
}

inline binder_status_t readSimRefreshResult(const AParcel* p, WireSimRefreshResult* out) {
    ParcelableReader r;
    binder_status_t rc = r.begin(p, true);
    if (rc != STATUS_OK || !r.present) return (rc == STATUS_OK) ? STATUS_BAD_VALUE : rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->type)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->efId)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = readString(p, &out->aid)) != STATUS_OK) return rc;
    return r.finish();
}

inline binder_status_t writeSelectUiccSub(AParcel* p, const WireSelectUiccSub& in) {
    ParcelableWriter w;
    binder_status_t rc = w.begin(p, true);
    if (rc != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, in.slot)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, in.appIndex)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, in.subType)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, in.actStatus)) != STATUS_OK) return rc;
    return w.finish();
}

inline binder_status_t readRadioCapability(const AParcel* p, WireRadioCapability* out) {
    ParcelableReader r;
    binder_status_t rc = r.begin(p, true);
    if (rc != STATUS_OK || !r.present) return (rc == STATUS_OK) ? STATUS_BAD_VALUE : rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->session)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->phase)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->raf)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = readString(p, &out->logicalModemUuid)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->status)) != STATUS_OK) return rc;
    return r.finish();
}

inline binder_status_t writeRadioCapability(AParcel* p, const WireRadioCapability& in) {
    ParcelableWriter w;
    binder_status_t rc = w.begin(p, true);
    if (rc != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, in.session)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, in.phase)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, in.raf)) != STATUS_OK) return rc;
    if ((rc = writeString(p, in.logicalModemUuid)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, in.status)) != STATUS_OK) return rc;
    return w.finish();
}

inline binder_status_t readOperatorInfo(const AParcel* p, WireOperatorInfo* out, int32_t parentEnd = -1) {
    ParcelableReader r;
    binder_status_t rc = r.begin(p, true, parentEnd);
    if (rc != STATUS_OK || !r.present) return rc;
    if (r.hasMore() && (rc = readString(p, &out->alphaLong)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = readString(p, &out->alphaShort)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = readString(p, &out->operatorNumeric)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->status)) != STATUS_OK) return rc;
    return r.finish();
}

inline binder_status_t skipParcelable(const AParcel* p, int32_t parentEnd = -1) {
    ParcelableReader r;
    binder_status_t rc = r.begin(p, true, parentEnd);
    if (rc != STATUS_OK || !r.present) return rc;
    return r.finish();
}

/* AIDL union CellIdentity: caller writes int32 presence (1), then union writes int32 tag
 * followed by the selected arm (bool for noinit, parcelable with presence for gsm..nr). */
inline binder_status_t readCellIdentityUnion(const AParcel* p, WireCellIdentity* out, int32_t parentEnd = -1) {
    int32_t nonNull = 0;
    binder_status_t rc = AParcel_readInt32(p, &nonNull);
    if (rc != STATUS_OK) return rc;
    if (nonNull == 0) {
        out->tag = 0;
        return STATUS_OK;
    }
    int32_t tag = 0;
    if ((rc = AParcel_readInt32(p, &tag)) != STATUS_OK) return rc;
    out->tag = tag;
    if (tag == 0) {
        bool noinit = false;
        return AParcel_readBool(p, &noinit);
    }
    if (tag == 1) { /* GSM */
        ParcelableReader r;
        if ((rc = r.begin(p, true, parentEnd)) != STATUS_OK || !r.present) return rc;
        if (r.hasMore() && (rc = readString(p, &out->mcc)) != STATUS_OK) return rc;
        if (r.hasMore() && (rc = readString(p, &out->mnc)) != STATUS_OK) return rc;
        if (r.hasMore() && (rc = AParcel_readInt32(p, &out->lac)) != STATUS_OK) return rc;
        if (r.hasMore() && (rc = AParcel_readInt32(p, &out->cid)) != STATUS_OK) return rc;
        if (r.hasMore() && (rc = AParcel_readInt32(p, &out->arfcn)) != STATUS_OK) return rc;
        if (r.hasMore() && (rc = AParcel_readByte(p, &out->bsic)) != STATUS_OK) return rc;
        if (r.hasMore() && (rc = readOperatorInfo(p, &out->opNames, r.endPos)) != STATUS_OK) return rc;
        return r.finish();
    }
    if (tag == 2) { /* WCDMA */
        ParcelableReader r;
        if ((rc = r.begin(p, true, parentEnd)) != STATUS_OK || !r.present) return rc;
        if (r.hasMore() && (rc = readString(p, &out->mcc)) != STATUS_OK) return rc;
        if (r.hasMore() && (rc = readString(p, &out->mnc)) != STATUS_OK) return rc;
        if (r.hasMore() && (rc = AParcel_readInt32(p, &out->lac)) != STATUS_OK) return rc;
        if (r.hasMore() && (rc = AParcel_readInt32(p, &out->cid)) != STATUS_OK) return rc;
        if (r.hasMore() && (rc = AParcel_readInt32(p, &out->psc)) != STATUS_OK) return rc;
        if (r.hasMore() && (rc = AParcel_readInt32(p, &out->arfcn)) != STATUS_OK) return rc;
        if (r.hasMore() && (rc = readOperatorInfo(p, &out->opNames, r.endPos)) != STATUS_OK) return rc;
        return r.finish();
    }
    if (tag == 5) { /* LTE */
        ParcelableReader r;
        if ((rc = r.begin(p, true, parentEnd)) != STATUS_OK || !r.present) return rc;
        if (r.hasMore() && (rc = readString(p, &out->mcc)) != STATUS_OK) return rc;
        if (r.hasMore() && (rc = readString(p, &out->mnc)) != STATUS_OK) return rc;
        if (r.hasMore() && (rc = AParcel_readInt32(p, &out->ci)) != STATUS_OK) return rc;
        if (r.hasMore() && (rc = AParcel_readInt32(p, &out->pci)) != STATUS_OK) return rc;
        if (r.hasMore() && (rc = AParcel_readInt32(p, &out->tac)) != STATUS_OK) return rc;
        if (r.hasMore() && (rc = AParcel_readInt32(p, &out->earfcn)) != STATUS_OK) return rc;
        if (r.hasMore() && (rc = readOperatorInfo(p, &out->opNames, r.endPos)) != STATUS_OK) return rc;
        if (r.hasMore() && (rc = AParcel_readInt32(p, &out->bandwidth)) != STATUS_OK) return rc;
        return r.finish();
    }
    if (tag == 3 || tag == 4 || tag == 6) {
        return skipParcelable(p, parentEnd);
    }
    return STATUS_BAD_VALUE;
}

inline binder_status_t readRegStateResult(const AParcel* p, WireRegStateResult* out) {
    ParcelableReader r;
    binder_status_t rc = r.begin(p, true);
    if (rc != STATUS_OK || !r.present) return (rc == STATUS_OK) ? STATUS_BAD_VALUE : rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->regState)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->rat)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->reasonForDenial)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = readCellIdentityUnion(p, &out->cellIdentity, r.endPos)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = readString(p, &out->registeredPlmn)) != STATUS_OK) return rc;
    /* Decode AccessTechnologySpecificInfo AIDL union (tag 2 = eutranInfo: LteVopsInfo + NrIndicators) */
    if (r.hasMore()) {
        int32_t nonNull = 0;
        if ((rc = AParcel_readInt32(p, &nonNull)) != STATUS_OK) return rc;
        if (nonNull != 0) {
            int32_t tag = 0;
            if ((rc = AParcel_readInt32(p, &tag)) != STATUS_OK) return rc;
            if (tag == 2) { /* eutranInfo */
                ParcelableReader eu;
                if ((rc = eu.begin(p, true, r.endPos)) != STATUS_OK) return rc;
                if (eu.present) {
                    out->hasEutranInfo = true;
                    if (eu.hasMore()) {
                        ParcelableReader vp;
                        if ((rc = vp.begin(p, true, eu.endPos)) != STATUS_OK) return rc;
                        if (vp.present) {
                            if (vp.hasMore() && (rc = AParcel_readBool(p, &out->isVopsSupported)) != STATUS_OK) return rc;
                            if (vp.hasMore() && (rc = AParcel_readBool(p, &out->isEmcBearerSupported)) != STATUS_OK) return rc;
                            if ((rc = vp.finish()) != STATUS_OK) return rc;
                        }
                    }
                    if (eu.hasMore()) {
                        ParcelableReader nr;
                        if ((rc = nr.begin(p, true, eu.endPos)) != STATUS_OK) return rc;
                        if (nr.present) {
                            if (nr.hasMore() && (rc = AParcel_readBool(p, &out->isEndcAvailable)) != STATUS_OK) return rc;
                            if (nr.hasMore() && (rc = AParcel_readBool(p, &out->isDcNrRestricted)) != STATUS_OK) return rc;
                            if (nr.hasMore() && (rc = AParcel_readBool(p, &out->isNrAvailable)) != STATUS_OK) return rc;
                            if ((rc = nr.finish()) != STATUS_OK) return rc;
                        }
                    }
                    if ((rc = eu.finish()) != STATUS_OK) return rc;
                }
            }
        }
    }
    return r.finish();
}

inline binder_status_t readSignalStrength(const AParcel* p, WireSignalStrength* out) {
    ParcelableReader r;
    binder_status_t rc = r.begin(p, true);
    if (rc != STATUS_OK || !r.present) return (rc == STATUS_OK) ? STATUS_BAD_VALUE : rc;
    /* 1. gsm */
    if (r.hasMore()) {
        ParcelableReader g;
        if ((rc = g.begin(p, true, r.endPos)) != STATUS_OK) return rc;
        if (g.present) {
            if (g.hasMore() && (rc = AParcel_readInt32(p, &out->gsmSignalStrength)) != STATUS_OK) return rc;
            if (g.hasMore() && (rc = AParcel_readInt32(p, &out->gsmBitErrorRate)) != STATUS_OK) return rc;
            if (g.hasMore() && (rc = AParcel_readInt32(p, &out->gsmTimingAdvance)) != STATUS_OK) return rc;
            if ((rc = g.finish()) != STATUS_OK) return rc;
        }
    }
    /* 2. cdma (skip) */
    if (r.hasMore() && (rc = skipParcelable(p, r.endPos)) != STATUS_OK) return rc;
    /* 3. evdo (skip) */
    if (r.hasMore() && (rc = skipParcelable(p, r.endPos)) != STATUS_OK) return rc;
    /* 4. lte */
    if (r.hasMore()) {
        ParcelableReader l;
        if ((rc = l.begin(p, true, r.endPos)) != STATUS_OK) return rc;
        if (l.present) {
            if (l.hasMore() && (rc = AParcel_readInt32(p, &out->lteSignalStrength)) != STATUS_OK) return rc;
            if (l.hasMore() && (rc = AParcel_readInt32(p, &out->lteRsrp)) != STATUS_OK) return rc;
            if (l.hasMore() && (rc = AParcel_readInt32(p, &out->lteRsrq)) != STATUS_OK) return rc;
            if (l.hasMore() && (rc = AParcel_readInt32(p, &out->lteRssnr)) != STATUS_OK) return rc;
            if (l.hasMore() && (rc = AParcel_readInt32(p, &out->lteCqi)) != STATUS_OK) return rc;
            if (l.hasMore() && (rc = AParcel_readInt32(p, &out->lteTimingAdvance)) != STATUS_OK) return rc;
            if ((rc = l.finish()) != STATUS_OK) return rc;
        }
    }
    /* 5. tdscdma (skip) */
    if (r.hasMore() && (rc = skipParcelable(p, r.endPos)) != STATUS_OK) return rc;
    /* 6. wcdma */
    if (r.hasMore()) {
        ParcelableReader w;
        if ((rc = w.begin(p, true, r.endPos)) != STATUS_OK) return rc;
        if (w.present) {
            if (w.hasMore() && (rc = AParcel_readInt32(p, &out->wcdmaSignalStrength)) != STATUS_OK) return rc;
            if (w.hasMore() && (rc = AParcel_readInt32(p, &out->wcdmaBitErrorRate)) != STATUS_OK) return rc;
            if (w.hasMore() && (rc = AParcel_readInt32(p, &out->wcdmaRscp)) != STATUS_OK) return rc;
            if (w.hasMore() && (rc = AParcel_readInt32(p, &out->wcdmaEcno)) != STATUS_OK) return rc;
            if ((rc = w.finish()) != STATUS_OK) return rc;
        }
    }
    /* 7. nr (skip via r.finish()) */
    return r.finish();
}

inline binder_status_t writeDataProfileInfo(AParcel* p, const WireDataProfileInfo& in) {
    ParcelableWriter w;
    binder_status_t rc = w.begin(p, true);
    if (rc != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, in.profileId)) != STATUS_OK) return rc;
    if ((rc = writeString(p, in.apn)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, in.protocol)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, in.roamingProtocol)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, in.authType)) != STATUS_OK) return rc;
    if ((rc = writeString(p, in.user)) != STATUS_OK) return rc;
    if ((rc = writeString(p, in.password)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, in.type)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, in.maxConnsTime)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, in.maxConns)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, in.waitTime)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeBool(p, in.enabled)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, in.supportedApnTypesBitmap)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, in.bearerBitmap)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, in.mtuV4)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, in.mtuV6)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeBool(p, in.preferred)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeBool(p, in.persistent)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeBool(p, in.alwaysOn)) != STATUS_OK) return rc;
    /* trafficDescriptor is non-nullable in AIDL V2 DataProfileInfo; its fields (dnn, osAppId) are @nullable */
    {
        ParcelableWriter td;
        if ((rc = td.begin(p, true)) != STATUS_OK) return rc;
        if ((rc = AParcel_writeString(p, nullptr, -1)) != STATUS_OK) return rc; /* @nullable dnn = null */
        if ((rc = AParcel_writeInt32(p, 0)) != STATUS_OK) return rc;            /* @nullable osAppId = null */
        if ((rc = td.finish()) != STATUS_OK) return rc;
    }
    return w.finish();
}

inline binder_status_t readSetupDataCallResult(const AParcel* p, WireSetupDataCallResult* out) {
    ParcelableReader r;
    binder_status_t rc = r.begin(p, true);
    if (rc != STATUS_OK || !r.present) return (rc == STATUS_OK) ? STATUS_BAD_VALUE : rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->cause)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readInt64(p, &out->suggestedRetryTime)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->cid)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->active)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->type)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = readString(p, &out->ifname)) != STATUS_OK) return rc;
    if (r.hasMore()) {
        int32_t cnt = 0;
        if ((rc = AParcel_readInt32(p, &cnt)) != STATUS_OK) return rc;
        if (cnt > kMaxParcelStrings) return STATUS_BAD_VALUE;
        out->addresses.clear();
        for (int32_t i = 0; i < cnt; ++i) {
            ParcelableReader la;
            if ((rc = la.begin(p, true, r.endPos)) != STATUS_OK) return rc;
            if (la.present) {
                std::string addr;
                if (la.hasMore() && (rc = readString(p, &addr)) != STATUS_OK) return rc;
                out->addresses.push_back(std::move(addr));
                if ((rc = la.finish()) != STATUS_OK) return rc;
            }
        }
    }
    if (r.hasMore() && (rc = readStringVec(p, &out->dnses)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = readStringVec(p, &out->gateways)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = readStringVec(p, &out->pcscf)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->mtuV4)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->mtuV6)) != STATUS_OK) return rc;
    return r.finish();
}

inline binder_status_t readUusInfo(const AParcel* p, WireUusInfo* out, int32_t parentEnd = -1) {
    ParcelableReader r;
    binder_status_t rc = r.begin(p, true, parentEnd);
    if (rc != STATUS_OK || !r.present) return rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->uusType)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->uusDcs)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = readString(p, &out->uusData)) != STATUS_OK) return rc;
    return r.finish();
}

inline binder_status_t writeUusInfo(AParcel* p, const WireUusInfo& in) {
    ParcelableWriter w;
    binder_status_t rc = w.begin(p, true);
    if (rc != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, in.uusType)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, in.uusDcs)) != STATUS_OK) return rc;
    if ((rc = writeString(p, in.uusData)) != STATUS_OK) return rc;
    return w.finish();
}

inline binder_status_t readCdmaSignalInfoRecord(const AParcel* p, WireCdmaSignalInfoRecord* out) {
    ParcelableReader r;
    binder_status_t rc = r.begin(p, true);
    if (rc != STATUS_OK || !r.present) return rc;
    if (r.hasMore() && (rc = AParcel_readBool(p, &out->isPresent)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readByte(p, &out->signalType)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readByte(p, &out->alertPitch)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readByte(p, &out->signal)) != STATUS_OK) return rc;
    return r.finish();
}

inline binder_status_t readCall(const AParcel* p, WireCall* out) {
    ParcelableReader r;
    binder_status_t rc = r.begin(p, true);
    if (rc != STATUS_OK || !r.present) return rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->state)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->index)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->toa)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readBool(p, &out->isMpty)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readBool(p, &out->isMT)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readByte(p, &out->als)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readBool(p, &out->isVoice)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readBool(p, &out->isVoicePrivacy)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = readString(p, &out->number)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->numberPresentation)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = readString(p, &out->name)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->namePresentation)) != STATUS_OK) return rc;
    if (r.hasMore()) {
        int32_t uusCnt = 0;
        if ((rc = AParcel_readInt32(p, &uusCnt)) != STATUS_OK) return rc;
        if (uusCnt > kMaxParcelCalls) return STATUS_BAD_VALUE;
        out->uusInfo.clear();
        if (uusCnt > 0) {
            out->uusInfo.reserve(static_cast<size_t>(uusCnt));
            for (int32_t i = 0; i < uusCnt; ++i) {
                WireUusInfo u{};
                if ((rc = readUusInfo(p, &u, r.endPos)) != STATUS_OK) return rc;
                out->uusInfo.push_back(std::move(u));
            }
        }
    }
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->audioQuality)) != STATUS_OK) return rc;
    return r.finish();
}

inline binder_status_t writeDial(AParcel* p, const std::string& address, int32_t clir,
                                 const std::vector<WireUusInfo>& uusInfo = {}) {
    if (uusInfo.size() > static_cast<size_t>(kMaxParcelCalls)) return STATUS_BAD_VALUE;
    ParcelableWriter w;
    binder_status_t rc = w.begin(p, true);
    if (rc != STATUS_OK) return rc;
    if ((rc = writeString(p, address)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, clir)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, static_cast<int32_t>(uusInfo.size()))) != STATUS_OK) return rc;
    for (const auto& u : uusInfo) {
        if ((rc = writeUusInfo(p, u)) != STATUS_OK) return rc;
    }
    return w.finish();
}

inline binder_status_t writeGsmSmsMessage(AParcel* p, const std::string& smscPdu, const std::string& pdu) {
    ParcelableWriter w;
    binder_status_t rc = w.begin(p, true);
    if (rc != STATUS_OK) return rc;
    if ((rc = writeString(p, smscPdu)) != STATUS_OK) return rc;
    if ((rc = writeString(p, pdu)) != STATUS_OK) return rc;
    return w.finish();
}

inline binder_status_t readSendSmsResult(const AParcel* p, WireSendSmsResult* out) {
    ParcelableReader r;
    binder_status_t rc = r.begin(p, true);
    if (rc != STATUS_OK || !r.present) return (rc == STATUS_OK) ? STATUS_BAD_VALUE : rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->messageRef)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = readString(p, &out->ackPDU)) != STATUS_OK) return rc;
    if (r.hasMore() && (rc = AParcel_readInt32(p, &out->errorCode)) != STATUS_OK) return rc;
    return r.finish();
}

}  // namespace parcel

/* ---------- PreferredNetworkType <-> RadioAccessFamily Conversion ---------- */

inline int32_t preferredNetworkTypeToRafBitmap(int32_t nwType) {
    /* Standard AOSP PreferredNetworkType (HIDL 1.0) -> RadioAccessFamily bitmask */
    static constexpr int32_t kGsm = (1 << 16) | (1 << 1) | (1 << 2);      /* GSM|GPRS|EDGE */
    static constexpr int32_t kWcdma = (1 << 3) | (1 << 9) | (1 << 10) | (1 << 11) | (1 << 15); /* UMTS..HSPAP */
    static constexpr int32_t kCdma = (1 << 4) | (1 << 5) | (1 << 6);      /* IS95A|B|1xRTT */
    static constexpr int32_t kEvdo = (1 << 7) | (1 << 8) | (1 << 12) | (1 << 13);
    static constexpr int32_t kLte = (1 << 14) | (1 << 19);                /* LTE|LTE_CA */
    static constexpr int32_t kTdscdma = (1 << 17);
    switch (nwType) {
        case 0: return kGsm | kWcdma;                          /* GSM_WCDMA */
        case 1: return kGsm;                                   /* GSM_ONLY */
        case 2: return kWcdma;                                 /* WCDMA */
        case 3: return kGsm | kWcdma;                          /* GSM_WCDMA_AUTO */
        case 4: return kCdma | kEvdo;                          /* CDMA_EVDO_AUTO */
        case 5: return kCdma;                                  /* CDMA_ONLY */
        case 6: return kEvdo;                                  /* EVDO_ONLY */
        case 7: return kGsm | kWcdma | kCdma | kEvdo;          /* GSM_WCDMA_CDMA_EVDO_AUTO */
        case 8: return kLte | kCdma | kEvdo;                   /* LTE_CDMA_EVDO */
        case 9: return kLte | kGsm | kWcdma;                   /* LTE_GSM_WCDMA */
        case 10: return kLte | kGsm | kWcdma | kCdma | kEvdo;  /* LTE_CMDA_EVDO_GSM_WCDMA */
        case 11: return kLte;                                  /* LTE_ONLY */
        case 12: return kLte | kWcdma;                         /* LTE_WCDMA */
        case 13: return kTdscdma;                              /* TD_SCDMA_ONLY */
        case 14: return kTdscdma | kWcdma;
        case 15: return kTdscdma | kLte;
        case 16: return kTdscdma | kGsm;
        case 17: return kTdscdma | kGsm | kLte;
        case 18: return kTdscdma | kGsm | kWcdma;
        case 19: return kTdscdma | kWcdma | kLte;
        case 20: return kTdscdma | kGsm | kWcdma | kLte;
        case 21: return kTdscdma | kGsm | kWcdma | kCdma | kEvdo;
        case 22: return kTdscdma | kGsm | kWcdma | kCdma | kEvdo | kLte;
        default: return kLte | kGsm | kWcdma;
    }
}

inline int32_t rafBitmapToPreferredNetworkType(int32_t raf) {
    static constexpr int32_t kGsm = (1 << 16) | (1 << 1) | (1 << 2);
    static constexpr int32_t kWcdma = (1 << 3) | (1 << 9) | (1 << 10) | (1 << 11) | (1 << 15);
    static constexpr int32_t kCdma = (1 << 4) | (1 << 5) | (1 << 6);
    static constexpr int32_t kEvdo = (1 << 7) | (1 << 8) | (1 << 12) | (1 << 13);
    static constexpr int32_t kLte = (1 << 14) | (1 << 19);
    static constexpr int32_t kTdscdma = (1 << 17);

    const bool hasG = (raf & kGsm) != 0;
    const bool hasW = (raf & kWcdma) != 0;
    const bool hasC = (raf & kCdma) != 0;
    const bool hasE = (raf & kEvdo) != 0;
    const bool hasL = (raf & kLte) != 0;
    const bool hasT = (raf & kTdscdma) != 0;

    /* Canonical inverse across all 23 HIDL 1.0 PreferredNetworkType modes (0..22) */
    if (hasT) {
        if (hasL && hasG && hasW && (hasC || hasE)) return 22;
        if (hasG && hasW && (hasC || hasE)) return 21;
        if (hasL && hasG && hasW) return 20;
        if (hasL && hasW) return 19;
        if (hasG && hasW) return 18;
        if (hasL && hasG) return 17;
        if (hasG) return 16;
        if (hasL) return 15;
        if (hasW) return 14;
        return 13;
    }
    if (hasL) {
        if (hasG && hasW && (hasC || hasE)) return 10;
        if (hasG && hasW) return 9;
        if (hasC || hasE) return 8;
        if (hasW) return 12;
        return 11;
    }
    if (hasC || hasE) {
        if (hasG && hasW) return 7;
        if (hasC && hasE) return 4;
        if (hasC) return 5;
        return 6;
    }
    if (hasG && hasW) return 0;
    if (hasW) return 2;
    if (hasG) return 1;
    return 9;
}

}  // namespace gw::radio
