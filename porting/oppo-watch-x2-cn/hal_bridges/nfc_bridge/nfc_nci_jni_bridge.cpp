/*
 * Clean ARM32 libnfc_nci_jni.so Bridge for China OPPO Watch X2 (OWW251_11_A.319)
 * running on Samsung Galaxy Watch Ultra (SM-L705F / SM-L705U, NXP SNxxx NFC).
 *
 * Why this JNI bridge is required:
 *   Stock OWW251 /system/lib/libnfc_nci_jni.so statically embeds an eRPC client
 *   (erpc::DccTransport + oplus_erpc_nfc_manager_*) that bypasses local NFA and
 *   sends all NFC commands over /dev/dcc_data to OPPO's BES2700 coprocessor MCU.
 *   On SM-L705F (no BES2700 MCU), donor libnfc-nci.so (/system/lib/libnfc-nci.so)
 *   has zero eRPC dependencies and speaks standard HIDL android.hardware.nfc@1.2
 *   directly to our oww_nfc_bridge -> Samsung AIDL android.hardware.nfc.INfc/default
 *   (/dev/sec-nfc).
 *
 *   This library implements all 11 JNI class tables (139 methods) expected by
 *   OWW251 A.319's NfcNci.apk directly on top of donor libnfc-nci.so (NfcAdaptation
 *   + NFA_*), enabling NFC toggle, HCE card emulation, and tag reading/transceive
 *   out of the box with zero eRPC calls.
 */

#define LOG_TAG "oww251-nfc-jni"

#include <jni.h>

#ifdef GW_NFC_JNI_HOST_TEST
#include <cstdio>
#define ALOGI(fmt, ...) std::fprintf(stderr, "[INFO] " LOG_TAG ": " fmt "\n", ##__VA_ARGS__)
#define ALOGW(fmt, ...) std::fprintf(stderr, "[WARN] " LOG_TAG ": " fmt "\n", ##__VA_ARGS__)
#define ALOGE(fmt, ...) std::fprintf(stderr, "[ERR ] " LOG_TAG ": " fmt "\n", ##__VA_ARGS__)
#else
#include <android/log.h>
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define ALOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)
#endif

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <vector>

/* ============================================================================
 * Donor /system/lib/libnfc-nci.so C++ ABI declarations
 * (Verified via arm-linux-gnueabihf-nm -D on OWW251 A.319 libnfc-nci.so &
 *  binary offset disassembly of libnfc_nci_jni.so RoutingManager / NfcTag)
 * ============================================================================ */

struct tHAL_NFC_ENTRY;
struct tNFA_DM_CBACK_DATA;
struct tNFA_CONN_EVT_DATA;
struct tNFA_EE_CBACK_DATA;
struct tNFA_EE_INFO;

class NfcAdaptation {
public:
    static NfcAdaptation& GetInstance();
    void Initialize();
    void Finalize();
    tHAL_NFC_ENTRY* GetHalEntryFuncs();
    void FactoryReset();
    void DeviceShutdown();
    void Dump(int fd);
};

void NFA_Init(tHAL_NFC_ENTRY* p_hal_entry_tbl);
uint8_t NFA_Enable(void (*p_dm_cback)(uint8_t, tNFA_DM_CBACK_DATA*),
                   void (*p_conn_cback)(uint8_t, tNFA_CONN_EVT_DATA*));
uint8_t NFA_Disable(bool graceful);
uint8_t NFA_EeRegister(void (*p_cback)(uint8_t, tNFA_EE_CBACK_DATA*));
uint8_t NFA_EeDeregister(void (*p_cback)(uint8_t, tNFA_EE_CBACK_DATA*));
uint8_t NFA_EeGetInfo(uint8_t* p_num_nfcee, tNFA_EE_INFO* p_info);
uint8_t NFA_EeModeSet(uint16_t ee_handle, uint8_t mode);
uint8_t NFA_EeAddAidRouting(uint16_t ee_handle, uint8_t aid_len, uint8_t* p_aid,
                            uint8_t power_state, uint8_t aid_info);
uint8_t NFA_EeRemoveAidRouting(uint8_t aid_len, uint8_t* p_aid);
uint8_t NFA_EeSetDefaultTechRouting(uint16_t ee_handle,
                                    uint16_t technologies_switch_on,
                                    uint16_t technologies_switch_off,
                                    uint16_t technologies_battery_off,
                                    uint16_t technologies_screen_lock,
                                    uint16_t technologies_screen_off,
                                    uint16_t technologies_screen_off_lock);
uint8_t NFA_EeClearDefaultTechRouting(uint16_t ee_handle, uint16_t clear_technology);
uint8_t NFA_EeSetDefaultProtoRouting(uint16_t ee_handle,
                                     uint8_t protocols_switch_on,
                                     uint8_t protocols_switch_off,
                                     uint8_t protocols_battery_off,
                                     uint8_t protocols_screen_lock,
                                     uint8_t protocols_screen_off,
                                     uint8_t protocols_screen_off_lock);
uint8_t NFA_EeClearDefaultProtoRouting(uint16_t ee_handle, uint8_t clear_protocol);
uint8_t NFA_EeUpdateNow();
uint8_t NFA_EnablePolling(uint16_t poll_mask);
uint8_t NFA_DisablePolling();
uint8_t NFA_EnableListening();
uint8_t NFA_DisableListening();
uint8_t NFA_StartRfDiscovery();
uint8_t NFA_StopRfDiscovery();
uint8_t NFA_Select(uint8_t rf_disc_id, uint8_t protocol, uint8_t rf_interface);
uint8_t NFA_Deactivate(bool sleep_mode);
uint8_t NFA_SendRawFrame(uint8_t* p_raw_data, uint16_t data_len, uint16_t presence_check_start_delay);
uint8_t NFA_GetNCIVersion();
uint16_t NFA_GetAidTableSize();
uint16_t NFA_GetRemainingAidTableSize();
uint8_t NFA_SetPowerSubStateForScreenState(uint8_t screen_state);
uint8_t NFA_RwDetectNDef();
uint8_t NFA_RwReadNDef();
uint8_t NFA_RwWriteNDef(uint8_t* p_data, uint32_t len);
uint8_t NFA_RwPresenceCheck(uint8_t method);
uint8_t NFA_RwFormatTag();
uint8_t NFA_RwSetTagReadOnly(bool b_hard_lock);

namespace {

/* NFA status & constants */
constexpr uint8_t kNfaStatusOk = 0x00;

/* NFA DM callback events (verified at 0x392ac in donor libnfc_nci_jni.so) */
constexpr uint8_t kNfaDmEnableEvt = 0;
constexpr uint8_t kNfaDmDisableEvt = 1;
constexpr uint8_t kNfaDmRfFieldEvt = 7;
constexpr uint8_t kNfaDmNfccTimeoutEvt = 12;
constexpr uint8_t kNfaDmNfccTransportErrEvt = 13;

/* NFA CONN callback events (verified at 0x4ebb0 & 0x5907e in donor libnfc_nci_jni.so) */
constexpr uint8_t kNfaPollEnabledEvt = 0;
constexpr uint8_t kNfaPollDisabledEvt = 1;
constexpr uint8_t kNfaDiscResultEvt = 2;
constexpr uint8_t kNfaSelectResultEvt = 3;
constexpr uint8_t kNfaActivatedEvt = 5;
constexpr uint8_t kNfaDeactivatedEvt = 6;
constexpr uint8_t kNfaNdefDetectEvt = 11;
constexpr uint8_t kNfaDataEvt = 23;
constexpr uint8_t kNfaCeActivatedEvt = 24;
constexpr uint8_t kNfaCeDeactivatedEvt = 25;
constexpr uint8_t kNfaRfDiscoveryStartedEvt = 30;
constexpr uint8_t kNfaRfDiscoveryStoppedEvt = 31;
constexpr uint8_t kNfaPresenceCheckEvt = 33;

/* NFA EE callback events (verified at 0x58cd2 in donor libnfc_nci_jni.so) */
constexpr uint8_t kNfaEeRegisterEvt = 2;
constexpr uint8_t kNfaEeDeregisterEvt = 3;
constexpr uint8_t kNfaEeAddAidEvt = 7;
constexpr uint8_t kNfaEeRemoveAidEvt = 8;
constexpr uint8_t kNfaEeUpdatedEvt = 16;

/* NFA EE / protocol / technology constants */
constexpr uint16_t kNfaEeHandleGroup = 0x0400;
constexpr uint16_t kNfaEeHandleDh = 0x0400;
constexpr uint8_t kNfaTechMaskA = 0x01;
constexpr uint8_t kNfaTechMaskB = 0x02;
constexpr uint8_t kNfaTechMaskF = 0x04;
constexpr uint8_t kNfaTechMaskV = 0x08;
constexpr uint8_t kNfaProtocolT1t = 0x01;
constexpr uint8_t kNfaProtocolT2t = 0x02;
constexpr uint8_t kNfaProtocolT3t = 0x03;
constexpr uint8_t kNfaProtocolIsoDep = 0x04;
constexpr uint8_t kNfaProtocolT5t = 0x06;
constexpr uint8_t kNfaProtocolMaskIsoDep = 0x08;
constexpr uint8_t kNfaInterfaceFrame = 0x01;
constexpr uint8_t kNfaInterfaceIsoDep = 0x02;

/* Android android.nfc.tech.TagTechnology IDs */
constexpr jint kTargetTechNfcA = 1;
constexpr jint kTargetTechNfcB = 2;
constexpr jint kTargetTechIsoDep = 3;
constexpr jint kTargetTechNfcF = 4;
constexpr jint kTargetTechNfcV = 5;
constexpr jint kTargetTechNdef = 6;

/* OPPO MCU NFC state mirror constants (NfcAdapter.STATE_*) */
constexpr jint kNfcStateOff = 1;
constexpr jint kNfcStateOn = 3;

struct NfcRuntimeState {
    JavaVM* vm = nullptr;
    jobject managerObj = nullptr;
    jclass tagCls = nullptr;
    jmethodID tagCtor = nullptr;

    jmethodID midNotifyNdefListeners = nullptr;
    jmethodID midNotifyHostEmuActivated = nullptr;
    jmethodID midNotifyHostEmuData = nullptr;
    jmethodID midNotifyHostEmuDeactivated = nullptr;
    jmethodID midNotifyRfFieldActivated = nullptr;
    jmethodID midNotifyRfFieldDeactivated = nullptr;
    jmethodID midNotifyEeUpdated = nullptr;
    jmethodID midNotifyHwErrorReported = nullptr;

    std::mutex discoveryMtx;
    std::mutex mtx;
    std::condition_variable cv;

    bool nfcEnabled = false;
    bool dmEnableDone = false;
    uint8_t dmEnableStatus = 0xff;
    bool dmDisableDone = false;

    bool eeRegDone = false;
    bool eeUpdateDone = false;
    bool routingDirty = false;

    bool rfDiscoveryStarted = false;
    bool discoveryRequested = false;
    bool rfDiscoveryPausedForScreenOff = false;
    bool pollingPausedForScreenOff = false;
    bool pollingEnabled = false;
    bool listeningEnabled = false;
    bool hostRoutingEnabled = false;
    bool readerModeActive = false;
    uint16_t savedPollMask = 0u;
    bool hostEmuActive = false;
    uint8_t hostEmuTech = kNfaTechMaskA;

    bool tagActivated = false;
    uint8_t activeDiscId = 0;
    uint8_t activeProtocol = 0;
    uint8_t activeTechMode = 0;
    std::vector<uint8_t> activeUid;

    bool transceivePending = false;
    bool transceiveDone = false;
    uint8_t transceiveStatus = 0xff;
    std::vector<uint8_t> transceiveRsp;

    bool presencePending = false;
    bool presenceDone = false;
    bool presenceOk = false;

    jint mcuNfcState = kNfcStateOff;
    jint defaultRoute = 0x00;
    bool hasOffHostEe = false;
    jint lastScreenState = 8;
    int techTimeouts[16] = {};
};

NfcRuntimeState gState;

class ScopedJniEnv {
public:
    ScopedJniEnv() {
        JavaVM* vm = gState.vm;
        if (!vm) return;
        jint rc = vm->GetEnv(reinterpret_cast<void**>(&mEnv), JNI_VERSION_1_6);
        if (rc == JNI_EDETACHED) {
#ifdef __ANDROID__
            jint arc = vm->AttachCurrentThread(&mEnv, nullptr);
#else
            void* rawEnv = nullptr;
            jint arc = vm->AttachCurrentThread(&rawEnv, nullptr);
            if (arc == JNI_OK) mEnv = static_cast<JNIEnv*>(rawEnv);
#endif
            if (arc == JNI_OK) {
                mAttached = true;
            } else {
                mEnv = nullptr;
            }
        } else if (rc != JNI_OK) {
            mEnv = nullptr;
        }
    }
    ~ScopedJniEnv() {
        if (mAttached && gState.vm) {
            gState.vm->DetachCurrentThread();
        }
    }
    JNIEnv* get() const { return mEnv; }

private:
    JNIEnv* mEnv = nullptr;
    bool mAttached = false;
};

uint16_t normalizeEeHandle(int route) {
    if (route <= 0) {
        return kNfaEeHandleDh;
    }
    uint16_t r = static_cast<uint16_t>(route & 0xffff);
    if ((r & kNfaEeHandleGroup) == 0u) {
        r = static_cast<uint16_t>(kNfaEeHandleGroup | (r & 0x00ffu));
    }
    return r;
}

uint16_t resolveRuntimeEeHandle(int route) {
    if (!gState.hasOffHostEe) {
        return kNfaEeHandleDh;
    }
    return normalizeEeHandle(route);
}

void resetTimeoutsLocked() {
    for (int i = 0; i < 16; ++i) {
        gState.techTimeouts[i] = 1000;
    }
    gState.techTimeouts[kTargetTechIsoDep] = 2000;
}

void invokeVoidCallback(jmethodID mid) {
    if (!mid) return;
    ScopedJniEnv env;
    if (!env.get() || !gState.managerObj) return;
    env.get()->CallVoidMethod(gState.managerObj, mid);
    if (env.get()->ExceptionCheck()) {
        env.get()->ExceptionClear();
    }
}

void invokeIntCallback(jmethodID mid, jint arg) {
    if (!mid) return;
    ScopedJniEnv env;
    if (!env.get() || !gState.managerObj) return;
    env.get()->CallVoidMethod(gState.managerObj, mid, arg);
    if (env.get()->ExceptionCheck()) {
        env.get()->ExceptionClear();
    }
}

void invokeHostEmuDataCallback(jint tech, const uint8_t* bytes, uint16_t len) {
    if (!gState.midNotifyHostEmuData || !bytes || len == 0) return;
    ScopedJniEnv env;
    JNIEnv* e = env.get();
    if (!e || !gState.managerObj) return;
    jbyteArray arr = e->NewByteArray(static_cast<jsize>(len));
    if (!arr) {
        if (e->ExceptionCheck()) e->ExceptionClear();
        return;
    }
    e->SetByteArrayRegion(arr, 0, static_cast<jsize>(len), reinterpret_cast<const jbyte*>(bytes));
    e->CallVoidMethod(gState.managerObj, gState.midNotifyHostEmuData, tech, arr);
    if (e->ExceptionCheck()) {
        e->ExceptionClear();
    }
    e->DeleteLocalRef(arr);
}

void populateAndNotifyTag(uint8_t discId, uint8_t protocol, uint8_t techMode,
                          const std::vector<uint8_t>& uid) {
    if (!gState.midNotifyNdefListeners || !gState.tagCls || !gState.tagCtor) return;
    ScopedJniEnv env;
    JNIEnv* e = env.get();
    if (!e || !gState.managerObj) return;

    jobject tag = e->NewObject(gState.tagCls, gState.tagCtor);
    if (!tag) {
        if (e->ExceptionCheck()) e->ExceptionClear();
        return;
    }

    jint techs[2] = { kTargetTechNfcA, kTargetTechIsoDep };
    jint handles[2] = { static_cast<jint>(discId), static_cast<jint>(discId) };
    jint libTypes[2] = { static_cast<jint>(protocol), static_cast<jint>(protocol) };
    jsize ntech = 1;

    if (techMode == 0x01) {
        techs[0] = kTargetTechNfcB;
    } else if (techMode == 0x02) {
        techs[0] = kTargetTechNfcF;
    } else if (techMode == 0x06) {
        techs[0] = kTargetTechNfcV;
    } else {
        techs[0] = kTargetTechNfcA;
    }
    if (protocol == kNfaProtocolIsoDep) {
        techs[1] = kTargetTechIsoDep;
        ntech = 2;
    }

    auto setIntArrayField = [&](const char* fname, const jint* vals, jsize count) {
        jfieldID fid = e->GetFieldID(gState.tagCls, fname, "[I");
        if (!fid) {
            if (e->ExceptionCheck()) e->ExceptionClear();
            return;
        }
        jintArray arr = e->NewIntArray(count);
        if (arr) {
            e->SetIntArrayRegion(arr, 0, count, vals);
            e->SetObjectField(tag, fid, arr);
            e->DeleteLocalRef(arr);
        }
        if (e->ExceptionCheck()) e->ExceptionClear();
    };

    setIntArrayField("mTechList", techs, ntech);
    setIntArrayField("mTechHandles", handles, ntech);
    setIntArrayField("mTechLibNfcTypes", libTypes, ntech);

    jclass byteArrCls = e->FindClass("[B");
    if (byteArrCls) {
        auto setEmpty2dBytes = [&](const char* fname) {
            jfieldID fid = e->GetFieldID(gState.tagCls, fname, "[[B");
            if (!fid) {
                if (e->ExceptionCheck()) e->ExceptionClear();
                return;
            }
            jobjectArray outer = e->NewObjectArray(ntech, byteArrCls, nullptr);
            if (outer) {
                for (jsize i = 0; i < ntech; ++i) {
                    jbyteArray empty = e->NewByteArray(0);
                    if (empty) {
                        e->SetObjectArrayElement(outer, i, empty);
                        e->DeleteLocalRef(empty);
                    }
                }
                e->SetObjectField(tag, fid, outer);
                e->DeleteLocalRef(outer);
            }
            if (e->ExceptionCheck()) e->ExceptionClear();
        };
        setEmpty2dBytes("mTechPollBytes");
        setEmpty2dBytes("mTechActBytes");
        e->DeleteLocalRef(byteArrCls);
    } else if (e->ExceptionCheck()) {
        e->ExceptionClear();
    }

    jfieldID uidFid = e->GetFieldID(gState.tagCls, "mUid", "[B");
    if (uidFid) {
        jbyteArray uidArr = e->NewByteArray(static_cast<jsize>(uid.size()));
        if (uidArr) {
            if (!uid.empty()) {
                e->SetByteArrayRegion(uidArr, 0, static_cast<jsize>(uid.size()),
                                      reinterpret_cast<const jbyte*>(uid.data()));
            }
            e->SetObjectField(tag, uidFid, uidArr);
            e->DeleteLocalRef(uidArr);
        }
    } else if (e->ExceptionCheck()) {
        e->ExceptionClear();
    }

    jfieldID connIdxFid = e->GetFieldID(gState.tagCls, "mConnectedTechIndex", "I");
    if (connIdxFid) {
        e->SetIntField(tag, connIdxFid, (ntech > 1) ? 1 : 0);
    } else if (e->ExceptionCheck()) {
        e->ExceptionClear();
    }

    e->CallVoidMethod(gState.managerObj, gState.midNotifyNdefListeners, tag);
    if (e->ExceptionCheck()) {
        e->ExceptionClear();
    }
    e->DeleteLocalRef(tag);
}

void nfaDmCallback(uint8_t dmEvent, tNFA_DM_CBACK_DATA* eventData) {
    const auto* bytes = reinterpret_cast<const uint8_t*>(eventData);
    uint8_t status = bytes ? bytes[0] : 0xff;
    ALOGI("nfaDmCallback(event=%u, status=0x%02x)",
          static_cast<unsigned>(dmEvent), static_cast<unsigned>(status));

    switch (dmEvent) {
        case kNfaDmEnableEvt: {
            std::lock_guard<std::mutex> lk(gState.mtx);
            gState.dmEnableStatus = status;
            gState.dmEnableDone = true;
            gState.cv.notify_all();
            break;
        }
        case kNfaDmDisableEvt: {
            std::lock_guard<std::mutex> lk(gState.mtx);
            gState.nfcEnabled = false;
            gState.dmDisableDone = true;
            gState.cv.notify_all();
            break;
        }
        case kNfaDmRfFieldEvt: {
            if (bytes && status == kNfaStatusOk) {
                uint8_t fieldOn = bytes[1];
                invokeVoidCallback(fieldOn ? gState.midNotifyRfFieldActivated
                                           : gState.midNotifyRfFieldDeactivated);
            }
            break;
        }
        case kNfaDmNfccTimeoutEvt:
        case kNfaDmNfccTransportErrEvt: {
            ALOGE("NFCC transport/timeout event=%u", static_cast<unsigned>(dmEvent));
            invokeVoidCallback(gState.midNotifyHwErrorReported);
            break;
        }
        default:
            break;
    }
}

void nfaConnCallback(uint8_t connEvent, tNFA_CONN_EVT_DATA* eventData) {
    const auto* raw = reinterpret_cast<const uint8_t*>(eventData);
    switch (connEvent) {
        case kNfaPollEnabledEvt: {
            std::lock_guard<std::mutex> lk(gState.mtx);
            gState.pollingEnabled = true;
            gState.cv.notify_all();
            break;
        }
        case kNfaPollDisabledEvt: {
            std::lock_guard<std::mutex> lk(gState.mtx);
            gState.pollingEnabled = false;
            gState.cv.notify_all();
            break;
        }
        case kNfaRfDiscoveryStartedEvt: {
            std::lock_guard<std::mutex> lk(gState.mtx);
            gState.rfDiscoveryStarted = true;
            gState.cv.notify_all();
            break;
        }
        case kNfaRfDiscoveryStoppedEvt: {
            std::lock_guard<std::mutex> lk(gState.mtx);
            gState.rfDiscoveryStarted = false;
            gState.cv.notify_all();
            break;
        }
        case kNfaDiscResultEvt: {
            /* tNFA_DISC_RESULT: [0]=status, [1]=rf_disc_id, [2]=protocol, ... */
            if (raw && raw[0] == kNfaStatusOk) {
                uint8_t discId = raw[1];
                uint8_t proto = raw[2];
                uint8_t intf = (proto == kNfaProtocolIsoDep) ? kNfaInterfaceIsoDep : kNfaInterfaceFrame;
                (void)NFA_Select(discId, proto, intf);
            }
            break;
        }
        case kNfaActivatedEvt: {
            if (!raw) break;
            /* Verified at 0x4ebe8 & 0x4e222 in donor NfcTag::fillNativeNfcTagMembers5:
             *   raw[0] = rf_disc_id, raw[1] = protocol, raw[2] = rf_tech_param.mode
             *   mode >= 0x80 (signed < 0) => Listen / Host Card Emulation (HCE)
             *   mode <  0x80              => Poll / Reader Tag activated */
            uint8_t discId = raw[0];
            uint8_t proto = raw[1];
            uint8_t mode = raw[2];
            if ((mode & 0x80u) != 0u) {
                uint8_t hceTech = (mode == 0x82u) ? kNfaTechMaskF : kNfaTechMaskA;
                {
                    std::lock_guard<std::mutex> lk(gState.mtx);
                    gState.hostEmuActive = true;
                    gState.hostEmuTech = hceTech;
                }
                ALOGI("HCE Listen activated (mode=0x%02x -> tech=%u)",
                      static_cast<unsigned>(mode), static_cast<unsigned>(hceTech));
                invokeIntCallback(gState.midNotifyHostEmuActivated, static_cast<jint>(hceTech));
            } else {
                std::vector<uint8_t> uid;
                if (mode == 0x00u) {
                    uint8_t ulen = raw[5];
                    if (ulen > 10u) ulen = 10u;
                    uid.assign(raw + 6, raw + 6 + ulen);
                } else if (mode == 0x01u) {
                    uid.assign(raw + 4, raw + 8);
                } else if (mode == 0x02u) {
                    uid.assign(raw + 4, raw + 12);
                }
                {
                    std::lock_guard<std::mutex> lk(gState.mtx);
                    gState.tagActivated = true;
                    gState.activeDiscId = discId;
                    gState.activeProtocol = proto;
                    gState.activeTechMode = mode;
                    gState.activeUid = uid;
                    gState.cv.notify_all();
                }
                ALOGI("NFC Tag activated (disc=%u, proto=0x%02x, mode=0x%02x, uid_len=%zu)",
                      static_cast<unsigned>(discId), static_cast<unsigned>(proto),
                      static_cast<unsigned>(mode), uid.size());
                populateAndNotifyTag(discId, proto, mode, uid);
            }
            break;
        }
        case kNfaCeActivatedEvt: {
            {
                std::lock_guard<std::mutex> lk(gState.mtx);
                gState.hostEmuActive = true;
                gState.hostEmuTech = kNfaTechMaskA;
            }
            invokeIntCallback(gState.midNotifyHostEmuActivated, static_cast<jint>(kNfaTechMaskA));
            break;
        }
        case kNfaDeactivatedEvt:
        case kNfaCeDeactivatedEvt: {
            bool wasHce = false;
            uint8_t hceTech = kNfaTechMaskA;
            {
                std::lock_guard<std::mutex> lk(gState.mtx);
                wasHce = gState.hostEmuActive;
                hceTech = gState.hostEmuTech;
                gState.hostEmuActive = false;
                gState.tagActivated = false;
                if (gState.transceivePending) {
                    gState.transceiveStatus = 0xff;
                    gState.transceiveDone = true;
                }
                if (gState.presencePending) {
                    gState.presenceOk = false;
                    gState.presenceDone = true;
                }
                gState.cv.notify_all();
            }
            if (wasHce) {
                ALOGI("HCE Listen deactivated (tech=%u)", static_cast<unsigned>(hceTech));
                invokeIntCallback(gState.midNotifyHostEmuDeactivated, static_cast<jint>(hceTech));
            }
            break;
        }
        case kNfaDataEvt: {
            /* Verified at 0x59106 in donor RoutingManager::stackCallback:
             *   tNFA_RX_DATA: [0]=status (uint8_t), [4]=p_data (uint8_t*), [8]=len (uint16_t) */
            if (!raw) break;
            uint8_t status = raw[0];
            const uint8_t* pData = nullptr;
            uint16_t len = 0;
            std::memcpy(&pData, raw + 4, sizeof(pData));
            std::memcpy(&len, raw + 8, sizeof(len));

            bool forwardHce = false;
            uint8_t hceTech = kNfaTechMaskA;
            {
                std::lock_guard<std::mutex> lk(gState.mtx);
                if (gState.hostEmuActive) {
                    forwardHce = true;
                    hceTech = gState.hostEmuTech;
                } else if (gState.transceivePending) {
                    gState.transceiveStatus = status;
                    if (status == kNfaStatusOk && pData && len > 0) {
                        gState.transceiveRsp.assign(pData, pData + len);
                    } else {
                        gState.transceiveRsp.clear();
                    }
                    gState.transceiveDone = true;
                    gState.cv.notify_all();
                }
            }
            if (forwardHce && status == kNfaStatusOk && pData && len > 0) {
                invokeHostEmuDataCallback(static_cast<jint>(hceTech), pData, len);
            }
            break;
        }
        case kNfaPresenceCheckEvt: {
            uint8_t status = raw ? raw[0] : 0xff;
            std::lock_guard<std::mutex> lk(gState.mtx);
            if (gState.presencePending) {
                gState.presenceOk = (status == kNfaStatusOk);
                gState.presenceDone = true;
                gState.cv.notify_all();
            }
            break;
        }
        default:
            break;
    }
}

void nfaEeCallback(uint8_t eeEvent, tNFA_EE_CBACK_DATA* eventData) {
    (void)eventData;
    switch (eeEvent) {
        case kNfaEeRegisterEvt: {
            std::lock_guard<std::mutex> lk(gState.mtx);
            gState.eeRegDone = true;
            gState.cv.notify_all();
            break;
        }
        case kNfaEeUpdatedEvt: {
            {
                std::lock_guard<std::mutex> lk(gState.mtx);
                gState.eeUpdateDone = true;
                gState.routingDirty = false;
                gState.cv.notify_all();
            }
            invokeVoidCallback(gState.midNotifyEeUpdated);
            break;
        }
        default:
            break;
    }
}

/* ============================================================================
 * 1. com/android/nfc/cardemulation/AidRoutingManager (6 methods)
 * ============================================================================ */

jint aidRouting_doGetDefaultRouteDestination(JNIEnv*, jobject) {
    return gState.defaultRoute;
}
jint aidRouting_doGetDefaultOffHostRouteDestination(JNIEnv*, jobject) {
    return 0x00; /* Device Host (HCE): SM-L705F eSE 0xC0 is locked/unsupported in Android 11 NFA */
}
jbyteArray aidRouting_doGetOffHostUiccDestination(JNIEnv* e, jobject) {
    return e->NewByteArray(0);
}
jbyteArray aidRouting_doGetOffHostEseDestination(JNIEnv* e, jobject) {
    return e->NewByteArray(0);
}
jint aidRouting_doGetAidMatchingMode(JNIEnv*, jobject) {
    return 0x01; /* AID_MATCHING_EXACT_OR_PREFIX */
}
jint aidRouting_doGetDefaultIsoDepRouteDestination(JNIEnv*, jobject) {
    return 0x00; /* Device Host (HCE) */
}

/* ============================================================================
 * 2. com/android/nfc/dhimpl/NativeNfcManager (82 methods)
 * ============================================================================ */

jboolean mgr_doDownload(JNIEnv*, jobject) {
    return JNI_TRUE;
}

jboolean mgr_initializeNativeStructure(JNIEnv* e, jobject o) {
    std::lock_guard<std::mutex> lk(gState.mtx);
    resetTimeoutsLocked();
    if (gState.managerObj) {
        e->DeleteGlobalRef(gState.managerObj);
        gState.managerObj = nullptr;
    }
    gState.managerObj = e->NewGlobalRef(o);

    jclass cls = e->GetObjectClass(o);
    if (!cls) return JNI_FALSE;

    auto findMid = [&](const char* name, const char* sig) -> jmethodID {
        jmethodID mid = e->GetMethodID(cls, name, sig);
        if (!mid && e->ExceptionCheck()) {
            e->ExceptionClear();
        }
        return mid;
    };

    jfieldID fNative = e->GetFieldID(cls, "mNative", "J");
    if (fNative) {
        e->SetLongField(o, fNative, static_cast<jlong>(reinterpret_cast<uintptr_t>(&gState)));
    } else if (e->ExceptionCheck()) {
        e->ExceptionClear();
    }

    gState.midNotifyNdefListeners =
        findMid("notifyNdefMessageListeners", "(Lcom/android/nfc/dhimpl/NativeNfcTag;)V");
    gState.midNotifyHostEmuActivated = findMid("notifyHostEmuActivated", "(I)V");
    gState.midNotifyHostEmuData = findMid("notifyHostEmuData", "(I[B)V");
    gState.midNotifyHostEmuDeactivated = findMid("notifyHostEmuDeactivated", "(I)V");
    gState.midNotifyRfFieldActivated = findMid("notifyRfFieldActivated", "()V");
    gState.midNotifyRfFieldDeactivated = findMid("notifyRfFieldDeactivated", "()V");
    gState.midNotifyEeUpdated = findMid("notifyEeUpdated", "()V");
    gState.midNotifyHwErrorReported = findMid("notifyHwErrorReported", "()V");

    e->DeleteLocalRef(cls);

    if (!gState.tagCls) {
        jclass localTag = e->FindClass("com/android/nfc/dhimpl/NativeNfcTag");
        if (localTag) {
            gState.tagCls = static_cast<jclass>(e->NewGlobalRef(localTag));
            gState.tagCtor = e->GetMethodID(gState.tagCls, "<init>", "()V");
            if (!gState.tagCtor && e->ExceptionCheck()) {
                e->ExceptionClear();
            }
            e->DeleteLocalRef(localTag);
        } else if (e->ExceptionCheck()) {
            e->ExceptionClear();
        }
    }

    ALOGI("initializeNativeStructure OK (hce=%d, tag=%d)",
          gState.midNotifyHostEmuData != nullptr, gState.tagCls != nullptr);
    return JNI_TRUE;
}

jboolean mgr_doInitialize(JNIEnv*, jobject) {
    {
        std::lock_guard<std::mutex> lk(gState.mtx);
        if (gState.nfcEnabled) {
            return JNI_TRUE;
        }
        gState.dmEnableDone = false;
        gState.dmEnableStatus = 0xff;
        gState.eeRegDone = false;
        gState.rfDiscoveryStarted = false;
        gState.discoveryRequested = false;
        gState.rfDiscoveryPausedForScreenOff = false;
        gState.pollingEnabled = false;
        gState.listeningEnabled = false;
        gState.hostEmuActive = false;
        gState.tagActivated = false;
    }

    ALOGI("doInitialize: starting NfcAdaptation + NFA_Init + NFA_Enable (HIDL nfc@1.2 -> SM-L705F)");
    NfcAdaptation& adapt = NfcAdaptation::GetInstance();
    adapt.Initialize();
    tHAL_NFC_ENTRY* halFuncs = adapt.GetHalEntryFuncs();
    if (!halFuncs) {
        ALOGE("doInitialize: GetHalEntryFuncs() returned null");
        adapt.Finalize();
        return JNI_FALSE;
    }

    NFA_Init(halFuncs);
    uint8_t st = NFA_Enable(&nfaDmCallback, &nfaConnCallback);
    if (st != kNfaStatusOk) {
        ALOGE("doInitialize: NFA_Enable failed immediately (status=0x%02x)", static_cast<unsigned>(st));
        adapt.Finalize();
        return JNI_FALSE;
    }

    bool enabledOk = false;
    {
        std::unique_lock<std::mutex> lk(gState.mtx);
        gState.cv.wait_for(lk, std::chrono::seconds(12), [] { return gState.dmEnableDone; });
        enabledOk = (gState.dmEnableDone && gState.dmEnableStatus == kNfaStatusOk);
    }
    if (!enabledOk) {
        ALOGE("doInitialize: NFA_DM_ENABLE_EVT timed out or failed");
        (void)NFA_Disable(false);
        adapt.Finalize();
        return JNI_FALSE;
    }

    if (NFA_EeRegister(&nfaEeCallback) == kNfaStatusOk) {
        std::unique_lock<std::mutex> lk(gState.mtx);
        gState.cv.wait_for(lk, std::chrono::milliseconds(1500), [] { return gState.eeRegDone; });
    }

    /* Enable any discovered off-host NFCEEs (eSE) and configure DH ISO-DEP + Type-A/B HCE routing. */
    alignas(8) uint8_t eeInfoStorage[2048] = {};
    uint8_t numEe = 4;
    bool foundOffHostEe = false;
    if (NFA_EeGetInfo(&numEe, reinterpret_cast<tNFA_EE_INFO*>(eeInfoStorage)) == kNfaStatusOk) {
        ALOGI("doInitialize: discovered %u NFCEE(s)", static_cast<unsigned>(numEe));
        foundOffHostEe = (numEe > 0);
    }
    {
        std::lock_guard<std::mutex> lk(gState.mtx);
        gState.hasOffHostEe = foundOffHostEe;
    }
    (void)NFA_EeSetDefaultProtoRouting(kNfaEeHandleDh,
                                       kNfaProtocolMaskIsoDep, 0, 0,
                                       kNfaProtocolMaskIsoDep, 0, 0);
    const uint16_t dhTech = static_cast<uint16_t>(kNfaTechMaskA | kNfaTechMaskB);
    (void)NFA_EeSetDefaultTechRouting(kNfaEeHandleDh, dhTech, 0, 0, dhTech, 0, 0);
    (void)NFA_EeUpdateNow();

    {
        std::lock_guard<std::mutex> lk(gState.mtx);
        gState.nfcEnabled = true;
        gState.mcuNfcState = kNfcStateOn;
    }
    ALOGI("doInitialize: NFC stack ENABLED on SM-L705F");
    return JNI_TRUE;
}

jboolean mgr_doDeinitialize(JNIEnv*, jobject) {
    bool wasEnabled = false;
    {
        std::lock_guard<std::mutex> lk(gState.mtx);
        wasEnabled = gState.nfcEnabled;
        gState.dmDisableDone = false;
        gState.hostEmuActive = false;
        gState.tagActivated = false;
    }
    if (!wasEnabled) {
        return JNI_TRUE;
    }

    ALOGI("doDeinitialize: stopping RF discovery & disabling NFA");
    (void)NFA_StopRfDiscovery();
    (void)NFA_EeDeregister(&nfaEeCallback);
    if (NFA_Disable(true) == kNfaStatusOk) {
        std::unique_lock<std::mutex> lk(gState.mtx);
        gState.cv.wait_for(lk, std::chrono::seconds(4), [] { return gState.dmDisableDone; });
    }
    NfcAdaptation::GetInstance().Finalize();

    {
        std::lock_guard<std::mutex> lk(gState.mtx);
        gState.nfcEnabled = false;
        gState.rfDiscoveryStarted = false;
        gState.discoveryRequested = false;
        gState.rfDiscoveryPausedForScreenOff = false;
        gState.pollingEnabled = false;
        gState.listeningEnabled = false;
        gState.mcuNfcState = kNfcStateOff;
    }
    return JNI_TRUE;
}

jboolean mgr_sendRawFrame(JNIEnv* e, jobject, jbyteArray data) {
    if (!data) return JNI_FALSE;
    jsize len = e->GetArrayLength(data);
    if (len <= 0 || len > 65535) return JNI_FALSE;
    std::vector<uint8_t> buf(static_cast<size_t>(len));
    e->GetByteArrayRegion(data, 0, len, reinterpret_cast<jbyte*>(buf.data()));
    uint8_t st = NFA_SendRawFrame(buf.data(), static_cast<uint16_t>(len), 0);
    return (st == kNfaStatusOk) ? JNI_TRUE : JNI_FALSE;
}

jboolean mgr_routeAid(JNIEnv* e, jobject, jbyteArray aid, jint route, jint aidInfo, jint power) {
    std::vector<uint8_t> buf;
    if (aid) {
        jsize len = e->GetArrayLength(aid);
        if (len > 0 && len <= 255) {
            buf.resize(static_cast<size_t>(len));
            e->GetByteArrayRegion(aid, 0, len, reinterpret_cast<jbyte*>(buf.data()));
        }
    }
    uint16_t eeHandle = resolveRuntimeEeHandle(route);
    uint8_t pwr = (power != 0) ? static_cast<uint8_t>(power & 0xff) : 0x11u;
    uint8_t info = static_cast<uint8_t>(aidInfo & 0xff);
    uint8_t st = NFA_EeAddAidRouting(eeHandle,
                                     static_cast<uint8_t>(buf.size()),
                                     buf.empty() ? nullptr : buf.data(),
                                     pwr, info);
    if (st == kNfaStatusOk) {
        std::lock_guard<std::mutex> lk(gState.mtx);
        gState.routingDirty = true;
        return JNI_TRUE;
    }
    ALOGW("routeAid(len=%zu, route=0x%x -> ee=0x%x) status=0x%02x",
          buf.size(), static_cast<unsigned>(route), static_cast<unsigned>(eeHandle),
          static_cast<unsigned>(st));
    return JNI_FALSE;
}

jboolean mgr_unrouteAid(JNIEnv* e, jobject, jbyteArray aid) {
    std::vector<uint8_t> buf;
    if (aid) {
        jsize len = e->GetArrayLength(aid);
        if (len > 0 && len <= 255) {
            buf.resize(static_cast<size_t>(len));
            e->GetByteArrayRegion(aid, 0, len, reinterpret_cast<jbyte*>(buf.data()));
        }
    }
    uint8_t st = NFA_EeRemoveAidRouting(static_cast<uint8_t>(buf.size()),
                                        buf.empty() ? nullptr : buf.data());
    if (st == kNfaStatusOk) {
        std::lock_guard<std::mutex> lk(gState.mtx);
        gState.routingDirty = true;
        return JNI_TRUE;
    }
    return JNI_FALSE;
}

jboolean mgr_doSetRoutingEntry(JNIEnv*, jobject, jint type, jint value, jint route, jint power) {
    uint16_t ee = resolveRuntimeEeHandle(route);
    uint8_t pwr = (power != 0) ? static_cast<uint8_t>(power & 0xff) : 0x11u;
    uint8_t st = kNfaStatusOk;
    if (type == 0x01) { /* Technology routing */
        uint16_t tech = static_cast<uint16_t>(value & 0xffff);
        st = NFA_EeSetDefaultTechRouting(ee,
                                         (pwr & 0x01u) ? tech : 0u,
                                         (pwr & 0x02u) ? tech : 0u,
                                         (pwr & 0x04u) ? tech : 0u,
                                         (pwr & 0x10u) ? tech : 0u,
                                         (pwr & 0x08u) ? tech : 0u,
                                         (pwr & 0x20u) ? tech : 0u);
    } else if (type == 0x02) { /* Protocol routing */
        uint8_t proto = static_cast<uint8_t>(value & 0xff);
        st = NFA_EeSetDefaultProtoRouting(ee,
                                          (pwr & 0x01u) ? proto : 0u,
                                          (pwr & 0x02u) ? proto : 0u,
                                          (pwr & 0x04u) ? proto : 0u,
                                          (pwr & 0x10u) ? proto : 0u,
                                          (pwr & 0x08u) ? proto : 0u,
                                          (pwr & 0x20u) ? proto : 0u);
    }
    if (st == kNfaStatusOk) {
        std::lock_guard<std::mutex> lk(gState.mtx);
        gState.routingDirty = true;
        return JNI_TRUE;
    }
    return JNI_FALSE;
}

jboolean mgr_doClearRoutingEntry(JNIEnv*, jobject, jint type) {
    if (type == 0x01) {
        (void)NFA_EeClearDefaultTechRouting(kNfaEeHandleDh, 0x07u);
    } else if (type == 0x02) {
        (void)NFA_EeClearDefaultProtoRouting(kNfaEeHandleDh, kNfaProtocolMaskIsoDep);
    }
    return JNI_TRUE;
}

// BEGIN GW_V051_HOST_TESTABLE_NFC_DISCOVERY_POLICY
static inline uint8_t screenStateMaskToNciSubState(int stateMask) {
    /* NCI 2.0 CORE_SET_POWER_SUB_STATE: 0=SCREEN_ON_UNLOCKED, 1=SCREEN_OFF_UNLOCKED,
     * 2=SCREEN_ON_LOCKED, 3=SCREEN_OFF_LOCKED. */
    if ((stateMask & 0x08) != 0) return 0u;
    if ((stateMask & 0x04) != 0) return 2u;
    if ((stateMask & 0x02) != 0) return 3u;
    return 1u;
}

static inline bool isScreenOffStateMask(int stateMask) {
    const uint8_t nci = screenStateMaskToNciSubState(stateMask);
    return nci == 1u || nci == 3u;
}

struct ScreenOffDiscoveryPlan {
    bool enablePolling = false;
    uint16_t effectivePollMask = 0u;
    bool enableListening = false;
    bool startRfDiscovery = false;
    bool pollingPausedForScreenOff = false;
    bool rfDiscoveryPausedForScreenOff = false;
};

static inline ScreenOffDiscoveryPlan planDiscoveryForScreenState(
    int screenStateMask, uint16_t requestedPollMask, bool enableReaderMode,
    bool enableHostRouting, bool hasOffHostEe) {
    ScreenOffDiscoveryPlan plan{};
    const bool wantListen = !(enableReaderMode && !enableHostRouting);
    plan.enableListening = wantListen;
    if (!isScreenOffStateMask(screenStateMask)) {
        plan.enablePolling = (requestedPollMask != 0u);
        plan.effectivePollMask = requestedPollMask;
        plan.startRfDiscovery = true;
        return plan;
    }
    // Screen OFF: never re-enable active 13.56 MHz polling TX (causes ~24 mA overnight drain
    // and pn547 wakeups whenever NfcService.applyRouting() calls doEnableDiscovery while asleep).
    // Preserve passive Listen-only Card Emulation / HCE when host/off-host routing is active.
    plan.enablePolling = false;
    plan.effectivePollMask = 0u;
    plan.pollingPausedForScreenOff = (requestedPollMask != 0u);
    const bool keepPassiveCardEmu =
        wantListen && !enableReaderMode && (enableHostRouting || hasOffHostEe);
    plan.startRfDiscovery = keepPassiveCardEmu;
    plan.rfDiscoveryPausedForScreenOff = !keepPassiveCardEmu;
    return plan;
}
// END GW_V051_HOST_TESTABLE_NFC_DISCOVERY_POLICY

jboolean mgr_commitRouting(JNIEnv*, jobject) {
    std::lock_guard<std::mutex> dlk(gState.discoveryMtx);
    bool wasStarted = false;
    bool allowRestart = false;
    {
        std::lock_guard<std::mutex> lk(gState.mtx);
        if (!gState.nfcEnabled) return JNI_FALSE;
        wasStarted = gState.rfDiscoveryStarted;
        gState.eeUpdateDone = false;
        const auto plan = planDiscoveryForScreenState(
            gState.lastScreenState, gState.savedPollMask, gState.readerModeActive,
            gState.hostRoutingEnabled, gState.hasOffHostEe);
        allowRestart = wasStarted && gState.discoveryRequested && plan.startRfDiscovery &&
                       (!isScreenOffStateMask(gState.lastScreenState) || !gState.pollingEnabled);
    }

    if (wasStarted) {
        if (NFA_StopRfDiscovery() == kNfaStatusOk) {
            std::unique_lock<std::mutex> lk(gState.mtx);
            gState.cv.wait_for(lk, std::chrono::milliseconds(500),
                              [] { return !gState.rfDiscoveryStarted; });
        }
    }

    uint8_t st = NFA_EeUpdateNow();
    if (st == kNfaStatusOk) {
        std::unique_lock<std::mutex> lk(gState.mtx);
        gState.cv.wait_for(lk, std::chrono::milliseconds(800), [] { return gState.eeUpdateDone; });
    }

    if (allowRestart) {
        if (NFA_StartRfDiscovery() == kNfaStatusOk) {
            std::unique_lock<std::mutex> lk(gState.mtx);
            gState.cv.wait_for(lk, std::chrono::milliseconds(500),
                              [] { return gState.rfDiscoveryStarted; });
        }
    }
    return (st == kNfaStatusOk) ? JNI_TRUE : JNI_FALSE;
}

void mgr_setEmptyAidRoute(JNIEnv*, jobject, jint route) {
    gState.defaultRoute = route;
}

jint mgr_doRegisterT3tIdentifier(JNIEnv*, jobject, jbyteArray) {
    return 1;
}

void mgr_doDeregisterT3tIdentifier(JNIEnv*, jobject, jint) {}

jint mgr_getLfT3tMax(JNIEnv*, jobject) {
    return 16;
}

bool stopRfDiscoveryIfNeeded() {
    bool started = false;
    {
        std::lock_guard<std::mutex> lk(gState.mtx);
        started = gState.rfDiscoveryStarted;
    }
    if (!started) return true;
    const uint8_t st = NFA_StopRfDiscovery();
    if (st != kNfaStatusOk) {
        ALOGW("NFA_StopRfDiscovery failed: st=0x%02x", st);
        return false;
    }
    std::unique_lock<std::mutex> lk(gState.mtx);
    const bool stopped = gState.cv.wait_for(
        lk, std::chrono::milliseconds(600), [] { return !gState.rfDiscoveryStarted; });
    if (!stopped) {
        ALOGW("NFA_StopRfDiscovery timed out waiting for RF_DISCOVERY_STOP_EVT");
    }
    return stopped;
}

bool startRfDiscoveryIfNeeded() {
    bool started = false;
    {
        std::lock_guard<std::mutex> lk(gState.mtx);
        started = gState.rfDiscoveryStarted;
    }
    if (started) return true;
    const uint8_t st = NFA_StartRfDiscovery();
    if (st != kNfaStatusOk) {
        ALOGW("NFA_StartRfDiscovery failed: st=0x%02x", st);
        return false;
    }
    std::unique_lock<std::mutex> lk(gState.mtx);
    const bool ok = gState.cv.wait_for(
        lk, std::chrono::milliseconds(600), [] { return gState.rfDiscoveryStarted; });
    if (!ok) {
        ALOGW("NFA_StartRfDiscovery timed out waiting for RF_DISCOVERY_START_EVT");
    }
    return ok;
}

void mgr_doEnableDiscovery(JNIEnv*, jobject, jint techMask, jboolean /*enableLowPower*/,
                           jboolean enableReaderMode, jboolean enableHostRouting,
                           jboolean /*enableP2p*/, jboolean /*restart*/) {
    std::lock_guard<std::mutex> dlk(gState.discoveryMtx);
    uint16_t pollMask = (techMask >= 0)
        ? static_cast<uint16_t>(techMask & 0xff)
        : static_cast<uint16_t>(kNfaTechMaskA | kNfaTechMaskB | kNfaTechMaskF | kNfaTechMaskV);
    jint curScreenState = 8;
    bool hasOffHostEe = false;
    ScreenOffDiscoveryPlan plan{};
    {
        std::lock_guard<std::mutex> lk(gState.mtx);
        if (!gState.nfcEnabled) return;
        curScreenState = gState.lastScreenState;
        hasOffHostEe = gState.hasOffHostEe;
        plan = planDiscoveryForScreenState(
            curScreenState, pollMask, enableReaderMode != 0, enableHostRouting != 0, hasOffHostEe);
        gState.readerModeActive = (enableReaderMode != 0);
        gState.hostRoutingEnabled = (enableHostRouting != 0);
        gState.savedPollMask = pollMask;
        gState.discoveryRequested = true;
    }

    if (!stopRfDiscoveryIfNeeded()) {
        ALOGW("mgr_doEnableDiscovery: stopRfDiscoveryIfNeeded failed before reconfiguring polling");
    }

    bool pollTransitionOk = false;
    if (plan.enablePolling && plan.effectivePollMask != 0u) {
        const uint8_t st = NFA_EnablePolling(plan.effectivePollMask);
        if (st == kNfaStatusOk) {
            std::unique_lock<std::mutex> lk(gState.mtx);
            pollTransitionOk = gState.cv.wait_for(
                lk, std::chrono::milliseconds(500), [] { return gState.pollingEnabled; });
        } else {
            ALOGW("mgr_doEnableDiscovery: NFA_EnablePolling(0x%04x) failed: st=0x%02x",
                  plan.effectivePollMask, st);
        }
        if (pollTransitionOk) {
            std::lock_guard<std::mutex> lk(gState.mtx);
            gState.pollingPausedForScreenOff = false;
        }
    } else {
        bool alreadyDisabled = false;
        {
            std::lock_guard<std::mutex> lk(gState.mtx);
            alreadyDisabled = !gState.pollingEnabled;
        }
        if (alreadyDisabled) {
            pollTransitionOk = true;
        } else {
            const uint8_t st = NFA_DisablePolling();
            if (st == kNfaStatusOk) {
                std::unique_lock<std::mutex> lk(gState.mtx);
                pollTransitionOk = gState.cv.wait_for(
                    lk, std::chrono::milliseconds(500), [] { return !gState.pollingEnabled; });
            } else {
                ALOGW("mgr_doEnableDiscovery: NFA_DisablePolling() failed: st=0x%02x", st);
            }
        }
        std::lock_guard<std::mutex> lk(gState.mtx);
        // Only mark pollingPausedForScreenOff after hardware confirms polling is OFF.
        gState.pollingPausedForScreenOff = pollTransitionOk && plan.pollingPausedForScreenOff;
    }

    if (!plan.enableListening) {
        const uint8_t st = NFA_DisableListening();
        if (st == kNfaStatusOk) {
            std::lock_guard<std::mutex> lk(gState.mtx);
            gState.listeningEnabled = false;
        } else {
            ALOGW("mgr_doEnableDiscovery: NFA_DisableListening() failed: st=0x%02x", st);
        }
    } else {
        const uint8_t st = NFA_EnableListening();
        if (st == kNfaStatusOk) {
            std::lock_guard<std::mutex> lk(gState.mtx);
            gState.listeningEnabled = true;
        } else {
            ALOGW("mgr_doEnableDiscovery: NFA_EnableListening() failed: st=0x%02x", st);
        }
    }

    bool dirty = false;
    {
        std::lock_guard<std::mutex> lk(gState.mtx);
        dirty = gState.routingDirty;
        if (dirty) gState.eeUpdateDone = false;
    }
    if (dirty && NFA_EeUpdateNow() == kNfaStatusOk) {
        std::unique_lock<std::mutex> lk(gState.mtx);
        gState.cv.wait_for(lk, std::chrono::milliseconds(600), [] { return gState.eeUpdateDone; });
    }

    // Never restart RF discovery while screen-off if NFA_DisablePolling failed/timed out!
    const bool safeToStartRf =
        plan.startRfDiscovery && (!isScreenOffStateMask(curScreenState) || pollTransitionOk);
    if (safeToStartRf) {
        if (startRfDiscoveryIfNeeded()) {
            std::lock_guard<std::mutex> lk(gState.mtx);
            gState.rfDiscoveryPausedForScreenOff = false;
        } else {
            ALOGW("mgr_doEnableDiscovery: startRfDiscoveryIfNeeded failed");
            if (!isScreenOffStateMask(curScreenState)) {
                std::lock_guard<std::mutex> lk(gState.mtx);
                gState.rfDiscoveryPausedForScreenOff = true;
            }
        }
    } else {
        std::lock_guard<std::mutex> lk(gState.mtx);
        gState.rfDiscoveryPausedForScreenOff =
            plan.rfDiscoveryPausedForScreenOff || (isScreenOffStateMask(curScreenState) && !pollTransitionOk);
    }
    if (isScreenOffStateMask(curScreenState)) {
        const uint8_t nciState = screenStateMaskToNciSubState(curScreenState);
        const uint8_t pwrSt = NFA_SetPowerSubStateForScreenState(nciState);
        if (pwrSt != kNfaStatusOk) {
            ALOGW("mgr_doEnableDiscovery(screenOff): NFA_SetPowerSubStateForScreenState(%u) failed: st=0x%02x",
                  nciState, pwrSt);
        }
    }
}

void mgr_doStartStopPolling(JNIEnv*, jobject, jboolean start) {
    std::lock_guard<std::mutex> dlk(gState.discoveryMtx);
    bool screenOff = false;
    bool keepPassiveCardEmu = false;
    {
        std::lock_guard<std::mutex> lk(gState.mtx);
        if (!gState.nfcEnabled) return;
        screenOff = isScreenOffStateMask(gState.lastScreenState);
        keepPassiveCardEmu = gState.listeningEnabled && !gState.readerModeActive &&
                             (gState.hostRoutingEnabled || gState.hasOffHostEe);
    }
    (void)stopRfDiscoveryIfNeeded();
    bool pollConfirmed = false;
    if (start && !screenOff) {
        const uint16_t mask = static_cast<uint16_t>(
            kNfaTechMaskA | kNfaTechMaskB | kNfaTechMaskF | kNfaTechMaskV);
        {
            std::lock_guard<std::mutex> lk(gState.mtx);
            gState.savedPollMask = mask;
        }
        const uint8_t st = NFA_EnablePolling(mask);
        if (st == kNfaStatusOk) {
            std::unique_lock<std::mutex> lk(gState.mtx);
            pollConfirmed = gState.cv.wait_for(
                lk, std::chrono::milliseconds(500), [] { return gState.pollingEnabled; });
        } else {
            ALOGW("mgr_doStartStopPolling(true): NFA_EnablePolling failed: st=0x%02x", st);
        }
        if (pollConfirmed) {
            std::lock_guard<std::mutex> lk(gState.mtx);
            gState.pollingPausedForScreenOff = false;
        }
    } else {
        bool alreadyDisabled = false;
        {
            std::lock_guard<std::mutex> lk(gState.mtx);
            gState.savedPollMask = (start && screenOff)
                ? static_cast<uint16_t>(kNfaTechMaskA | kNfaTechMaskB | kNfaTechMaskF | kNfaTechMaskV)
                : 0u;
            alreadyDisabled = !gState.pollingEnabled;
        }
        if (alreadyDisabled) {
            pollConfirmed = true;
        } else {
            const uint8_t st = NFA_DisablePolling();
            if (st == kNfaStatusOk) {
                std::unique_lock<std::mutex> lk(gState.mtx);
                pollConfirmed = gState.cv.wait_for(
                    lk, std::chrono::milliseconds(500), [] { return !gState.pollingEnabled; });
            } else {
                ALOGW("mgr_doStartStopPolling(false): NFA_DisablePolling failed: st=0x%02x", st);
            }
        }
        std::lock_guard<std::mutex> lk(gState.mtx);
        gState.pollingPausedForScreenOff = (start && screenOff && pollConfirmed);
    }
    if (!screenOff || (keepPassiveCardEmu && pollConfirmed)) {
        if (startRfDiscoveryIfNeeded()) {
            std::lock_guard<std::mutex> lk(gState.mtx);
            gState.rfDiscoveryPausedForScreenOff = false;
        } else if (!screenOff) {
            std::lock_guard<std::mutex> lk(gState.mtx);
            gState.rfDiscoveryPausedForScreenOff = true;
        }
    } else {
        std::lock_guard<std::mutex> lk(gState.mtx);
        gState.rfDiscoveryPausedForScreenOff = true;
    }
}

jboolean mgr_doCheckLlcp(JNIEnv*, jobject) { return JNI_FALSE; }
jboolean mgr_doActivateLlcp(JNIEnv*, jobject) { return JNI_FALSE; }
jobject mgr_doCreateLlcpConnectionlessSocket(JNIEnv*, jobject, jint, jstring) { return nullptr; }
jobject mgr_doCreateLlcpServiceSocket(JNIEnv*, jobject, jint, jstring, jint, jint, jint) { return nullptr; }
jobject mgr_doCreateLlcpSocket(JNIEnv*, jobject, jint, jint, jint, jint) { return nullptr; }
jint mgr_doGetLastError(JNIEnv*, jobject) { return 0; }

void mgr_disableDiscovery(JNIEnv*, jobject) {
    std::lock_guard<std::mutex> dlk(gState.discoveryMtx);
    {
        std::lock_guard<std::mutex> lk(gState.mtx);
        if (!gState.nfcEnabled) return;
        gState.discoveryRequested = false;
        gState.savedPollMask = 0u;
        gState.rfDiscoveryPausedForScreenOff = false;
        gState.pollingPausedForScreenOff = false;
    }
    (void)stopRfDiscoveryIfNeeded();
}

jboolean mgr_doSetTimeout(JNIEnv*, jobject, jint tech, jint timeout) {
    if (tech < 0 || tech >= 16 || timeout <= 0) return JNI_FALSE;
    std::lock_guard<std::mutex> lk(gState.mtx);
    gState.techTimeouts[tech] = timeout;
    return JNI_TRUE;
}

jint mgr_doGetTimeout(JNIEnv*, jobject, jint tech) {
    if (tech < 0 || tech >= 16) return 1000;
    std::lock_guard<std::mutex> lk(gState.mtx);
    return gState.techTimeouts[tech];
}

void mgr_doResetTimeouts(JNIEnv*, jobject) {
    std::lock_guard<std::mutex> lk(gState.mtx);
    resetTimeoutsLocked();
}

void mgr_doAbort(JNIEnv* e, jobject, jstring msg) {
    const char* s = msg ? e->GetStringUTFChars(msg, nullptr) : nullptr;
    ALOGE("NfcService requested doAbort(%s) - recovering without killing process", s ? s : "null");
    if (msg && s) e->ReleaseStringUTFChars(msg, s);
}

void mgr_doSetP2pInitiatorModes(JNIEnv*, jobject, jint) {}
void mgr_doSetP2pTargetModes(JNIEnv*, jobject, jint) {}
void mgr_doEnableScreenOffSuspend(JNIEnv*, jobject) {}

void mgr_doSetScreenState(JNIEnv*, jobject, jint stateMask) {
    std::lock_guard<std::mutex> dlk(gState.discoveryMtx);
    bool enabled = false;
    {
        std::lock_guard<std::mutex> lk(gState.mtx);
        gState.lastScreenState = stateMask;
        enabled = gState.nfcEnabled;
    }
    if (!enabled) return;
    /* NCI 2.0 CORE_SET_POWER_SUB_STATE: 0=SCREEN_ON_UNLOCKED, 1=SCREEN_OFF_UNLOCKED,
     * 2=SCREEN_ON_LOCKED, 3=SCREEN_OFF_LOCKED. */
    uint8_t nciState = 0;
    if ((stateMask & 0x08) != 0) {
        nciState = 0; /* SCREEN_STATE_ON_UNLOCKED */
    } else if ((stateMask & 0x04) != 0) {
        nciState = 2; /* SCREEN_STATE_ON_LOCKED */
    } else if ((stateMask & 0x02) != 0) {
        nciState = 3; /* SCREEN_STATE_OFF_LOCKED */
    } else {
        nciState = 1; /* SCREEN_STATE_OFF_UNLOCKED */
    }
    const bool screenOff = (nciState == 1u || nciState == 3u);
    if (screenOff) {
        bool needFullStop = false;
        bool needDisablePollKeepListen = false;
        {
            std::lock_guard<std::mutex> lk(gState.mtx);
            const bool keepPassiveCardEmu =
                gState.discoveryRequested && gState.listeningEnabled && !gState.readerModeActive &&
                (gState.hostRoutingEnabled || gState.hasOffHostEe);
            if (keepPassiveCardEmu) {
                if (gState.pollingEnabled && !gState.pollingPausedForScreenOff) {
                    needDisablePollKeepListen = true;
                }
            } else if (gState.rfDiscoveryStarted && !gState.rfDiscoveryPausedForScreenOff) {
                needFullStop = true;
            }
        }
        if (needDisablePollKeepListen) {
            // Card Emulation / HCE active: disable active 13.56 MHz polling (zero active RF TX drain)
            // while keeping passive Listen-only discovery active so transit/wallet tap works screen-off.
            if (stopRfDiscoveryIfNeeded()) {
                bool pollStopped = false;
                const uint8_t disSt = NFA_DisablePolling();
                if (disSt == kNfaStatusOk) {
                    std::unique_lock<std::mutex> lk(gState.mtx);
                    pollStopped = gState.cv.wait_for(
                        lk, std::chrono::milliseconds(500), [] { return !gState.pollingEnabled; });
                } else {
                    ALOGW("mgr_doSetScreenState(off): NFA_DisablePolling failed: st=0x%02x", disSt);
                }
                if (pollStopped) {
                    std::lock_guard<std::mutex> lk(gState.mtx);
                    gState.pollingPausedForScreenOff = true;
                    // Passive Listen-only RF restart ONLY after hardware confirms polling OFF.
                } else {
                    ALOGW("mgr_doSetScreenState(off): polling did not confirm OFF — keeping RF stopped and pollingPausedForScreenOff=false");
                    std::lock_guard<std::mutex> lk(gState.mtx);
                    gState.rfDiscoveryPausedForScreenOff = true;
                }
                if (pollStopped && !startRfDiscoveryIfNeeded()) {
                    ALOGW("mgr_doSetScreenState(off): passive Listen RF restart failed");
                }
            } else {
                ALOGW("mgr_doSetScreenState(off): stopRfDiscoveryIfNeeded failed before DisablePolling");
            }
        } else if (needFullStop) {
            // Reader-only / no card emulation listening: stop RF discovery completely.
            if (stopRfDiscoveryIfNeeded()) {
                std::lock_guard<std::mutex> lk(gState.mtx);
                gState.rfDiscoveryPausedForScreenOff = true;
            } else {
                ALOGW("mgr_doSetScreenState(off): full RF stop failed — keeping rfDiscoveryPausedForScreenOff=false");
            }
        }
        const uint8_t pwrSt = NFA_SetPowerSubStateForScreenState(nciState);
        if (pwrSt != kNfaStatusOk) {
            ALOGW("mgr_doSetScreenState(off): NFA_SetPowerSubStateForScreenState(%u) failed: st=0x%02x",
                  nciState, pwrSt);
        }
    } else {
        const uint8_t pwrSt = NFA_SetPowerSubStateForScreenState(nciState);
        if (pwrSt != kNfaStatusOk) {
            ALOGW("mgr_doSetScreenState(on): NFA_SetPowerSubStateForScreenState(%u) failed: st=0x%02x",
                  nciState, pwrSt);
        }
        bool needResumeFull = false;
        bool needResumePoll = false;
        uint16_t restoreMask = 0u;
        {
            std::lock_guard<std::mutex> lk(gState.mtx);
            // Reconcile requested polling/RF state against confirmed hardware state ONLY when
            // discovery is still requested (never restart after explicit mgr_disableDiscovery()).
            if (gState.discoveryRequested) {
                if (gState.pollingPausedForScreenOff || (!gState.pollingEnabled && gState.savedPollMask != 0u)) {
                    needResumePoll = true;
                    restoreMask = gState.savedPollMask;
                }
                if (gState.rfDiscoveryPausedForScreenOff || !gState.rfDiscoveryStarted) {
                    needResumeFull = true;
                }
            }
        }
        if (needResumePoll) {
            if (restoreMask == 0u) {
                std::lock_guard<std::mutex> lk(gState.mtx);
                gState.pollingPausedForScreenOff = false;
            } else if (stopRfDiscoveryIfNeeded()) {
                bool pollResumed = false;
                const uint8_t enSt = NFA_EnablePolling(restoreMask);
                if (enSt == kNfaStatusOk) {
                    std::unique_lock<std::mutex> lk(gState.mtx);
                    pollResumed = gState.cv.wait_for(
                        lk, std::chrono::milliseconds(500), [] { return gState.pollingEnabled; });
                } else {
                    ALOGW("mgr_doSetScreenState(on): NFA_EnablePolling(0x%04x) failed: st=0x%02x",
                          restoreMask, enSt);
                }
                if (pollResumed) {
                    std::lock_guard<std::mutex> lk(gState.mtx);
                    gState.pollingPausedForScreenOff = false;
                } else {
                    ALOGW("mgr_doSetScreenState(on): polling resume unconfirmed — retaining pollingPausedForScreenOff=true for retry");
                }
                if (startRfDiscoveryIfNeeded()) {
                    if (needResumeFull) {
                        std::lock_guard<std::mutex> lk(gState.mtx);
                        gState.rfDiscoveryPausedForScreenOff = false;
                    }
                } else {
                    ALOGW("mgr_doSetScreenState(on): RF discovery restart failed after polling resume — retaining rfDiscoveryPausedForScreenOff=true");
                    std::lock_guard<std::mutex> lk(gState.mtx);
                    gState.rfDiscoveryPausedForScreenOff = true;
                }
            } else {
                ALOGW("mgr_doSetScreenState(on): stopRfDiscoveryIfNeeded failed before EnablePolling — retaining paused flag");
            }
        } else if (needResumeFull) {
            if (startRfDiscoveryIfNeeded()) {
                std::lock_guard<std::mutex> lk(gState.mtx);
                gState.rfDiscoveryPausedForScreenOff = false;
            } else {
                ALOGW("mgr_doSetScreenState(on): RF discovery resume failed — retaining rfDiscoveryPausedForScreenOff=true");
            }
        }
    }
}

void mgr_doDisableScreenOffSuspend(JNIEnv*, jobject) {}
void mgr_doDump(JNIEnv*, jobject, jobject) {}

jint mgr_getNciVersion(JNIEnv*, jobject) {
    bool enabled = false;
    {
        std::lock_guard<std::mutex> lk(gState.mtx);
        enabled = gState.nfcEnabled;
    }
    return enabled ? static_cast<jint>(NFA_GetNCIVersion()) : 0x20;
}

void mgr_doEnableDtaMode(JNIEnv*, jobject) {}
void mgr_doDisableDtaMode(JNIEnv*, jobject) {}
void mgr_doFactoryReset(JNIEnv*, jobject) {
    NfcAdaptation::GetInstance().FactoryReset();
}
void mgr_doShutdown(JNIEnv*, jobject) {
    NfcAdaptation::GetInstance().DeviceShutdown();
}

jint mgr_getIsoDepMaxTransceiveLength(JNIEnv*, jobject) {
    return 4096;
}

jint mgr_getAidTableSize(JNIEnv*, jobject) {
    bool enabled = false;
    {
        std::lock_guard<std::mutex> lk(gState.mtx);
        enabled = gState.nfcEnabled;
    }
    if (enabled) {
        uint16_t sz = NFA_GetAidTableSize();
        if (sz > 0) return static_cast<jint>(sz);
    }
    return 1024;
}

jint mgr_getDefaultAidRoute(JNIEnv*, jobject) { return gState.defaultRoute; }
jint mgr_getDefaultDesfireRoute(JNIEnv*, jobject) { return 0x00; }
jint mgr_getDefaultMifareCLTRoute(JNIEnv*, jobject) { return 0x00; }
jint mgr_getDefaultAidPowerState(JNIEnv*, jobject) { return 0x19; }
jint mgr_getDefaultDesfirePowerState(JNIEnv*, jobject) { return 0x19; }
jint mgr_getDefaultMifareCLTPowerState(JNIEnv*, jobject) { return 0x19; }

/* OPPO Watch X2 BES2700 MCU NFC offload hooks -> report AP-direct mode (0) & live state */
jlong mgr_getMcuNfcFeature(JNIEnv*, jobject) { return 0; }
jboolean mgr_setMcuNfcState(JNIEnv*, jobject, jint state) {
    std::lock_guard<std::mutex> lk(gState.mtx);
    gState.mcuNfcState = state;
    return JNI_TRUE;
}
jint mgr_getMcuNfcState(JNIEnv*, jobject) {
    std::lock_guard<std::mutex> lk(gState.mtx);
    return gState.nfcEnabled ? kNfcStateOn : gState.mcuNfcState;
}
void mgr_setMcuNfcStage(JNIEnv*, jobject, jint, jboolean) {}

jint mgr_getT4TNfceePowerState(JNIEnv*, jobject) { return 0; }
jint mgr_getDefaultFelicaCLTPowerState(JNIEnv*, jobject) { return 0x19; }
jint mgr_getDefaultFelicaCLTRoute(JNIEnv*, jobject) { return 0x00; }

jintArray mgr_doGetActiveSecureElementList(JNIEnv* e, jobject) {
    return e->NewIntArray(0);
}

void mgr_doChangeDiscoveryTech(JNIEnv* e, jobject o, jint pollTech, jint listenTech) {
    mgr_doEnableDiscovery(e, o, pollTech, JNI_FALSE,
                          (listenTech == 0) ? JNI_TRUE : JNI_FALSE,
                          (listenTech != 0) ? JNI_TRUE : JNI_FALSE,
                          JNI_FALSE, JNI_TRUE);
}

jboolean mgr_doPartialInitForEseCosUpdate(JNIEnv*, jobject) { return JNI_FALSE; }
jboolean mgr_doPartialDeinitForEseCosUpdate(JNIEnv*, jobject) { return JNI_TRUE; }
void mgr_doResonantFrequency(JNIEnv*, jobject, jboolean) {}
jint mgr_doSetFieldDetectMode(JNIEnv*, jobject, jboolean) { return 0; }
jboolean mgr_isFieldDetectEnabled(JNIEnv*, jobject) { return JNI_FALSE; }
jint mgr_doStartRssiMode(JNIEnv*, jobject, jint) { return 0; }
jint mgr_doStopRssiMode(JNIEnv*, jobject) { return 0; }
jboolean mgr_isRssiEnabled(JNIEnv*, jobject) { return JNI_FALSE; }
jint mgr_getFWVersion(JNIEnv*, jobject) { return 0x120100; }
jboolean mgr_doSetEseListenTechMask(JNIEnv*, jobject, jint, jint) { return JNI_TRUE; }
jint mgr_changeRfParamsByConfig(JNIEnv*, jobject, jbyteArray) { return 0; }
jint mgr_setRfLogConfig(JNIEnv*, jobject, jint) { return 0; }
jint mgr_setReaderMode(JNIEnv*, jobject, jint) { return 0; }
jboolean mgr_isNfccBusy(JNIEnv*, jobject) { return JNI_FALSE; }
jint mgr_setTransitConfig(JNIEnv*, jobject, jstring) { return 0; }

jint mgr_getRemainingAidTableSize(JNIEnv*, jobject) {
    bool enabled = false;
    {
        std::lock_guard<std::mutex> lk(gState.mtx);
        enabled = gState.nfcEnabled;
    }
    if (enabled) {
        uint16_t rem = NFA_GetRemainingAidTableSize();
        if (rem > 0) return static_cast<jint>(rem);
    }
    return 1024;
}

jint mgr_doselectUicc(JNIEnv*, jobject, jint slot) { return slot; }
jint mgr_doGetSelectedUicc(JNIEnv*, jobject) { return 1; }
jint mgr_setPreferredSimSlot(JNIEnv*, jobject, jint slot) { return slot; }
jint mgr_doNfcSelfTest(JNIEnv*, jobject, jint) { return 0; }
jint mgr_doEnableDebugNtf(JNIEnv*, jobject, jbyte) { return 0; }

void mgr_doRestartRFDiscovery(JNIEnv*, jobject) {
    std::lock_guard<std::mutex> dlk(gState.discoveryMtx);
    jint curScreenState = 8;
    ScreenOffDiscoveryPlan plan{};
    bool needDisablePoll = false;
    bool discoveryRequested = false;
    {
        std::lock_guard<std::mutex> lk(gState.mtx);
        if (!gState.nfcEnabled) return;
        curScreenState = gState.lastScreenState;
        discoveryRequested = gState.discoveryRequested;
        plan = planDiscoveryForScreenState(
            curScreenState, gState.savedPollMask, gState.readerModeActive,
            gState.hostRoutingEnabled, gState.hasOffHostEe);
        needDisablePoll = isScreenOffStateMask(curScreenState) && gState.pollingEnabled;
    }
    if (!stopRfDiscoveryIfNeeded()) {
        ALOGW("mgr_doRestartRFDiscovery: stopRfDiscoveryIfNeeded failed");
        return;
    }
    if (needDisablePoll) {
        bool pollStopped = false;
        const uint8_t disSt = NFA_DisablePolling();
        if (disSt == kNfaStatusOk) {
            std::unique_lock<std::mutex> lk(gState.mtx);
            pollStopped = gState.cv.wait_for(
                lk, std::chrono::milliseconds(500), [] { return !gState.pollingEnabled; });
        }
        if (!pollStopped) {
            ALOGW("mgr_doRestartRFDiscovery(screenOff): NFA_DisablePolling unconfirmed — keeping RF stopped");
            std::lock_guard<std::mutex> lk(gState.mtx);
            gState.rfDiscoveryPausedForScreenOff = true;
            return;
        }
        std::lock_guard<std::mutex> lk(gState.mtx);
        gState.pollingPausedForScreenOff = true;
    }
    if (!discoveryRequested || !plan.startRfDiscovery) {
        std::lock_guard<std::mutex> lk(gState.mtx);
        gState.rfDiscoveryPausedForScreenOff = discoveryRequested && !plan.startRfDiscovery;
        return;
    }
    if (startRfDiscoveryIfNeeded()) {
        std::lock_guard<std::mutex> lk(gState.mtx);
        gState.rfDiscoveryPausedForScreenOff = false;
    } else if (!isScreenOffStateMask(curScreenState)) {
        std::lock_guard<std::mutex> lk(gState.mtx);
        gState.rfDiscoveryPausedForScreenOff = true;
    }
}

jboolean mgr_doSetULPDetMode(JNIEnv*, jobject, jboolean) { return JNI_TRUE; }
jboolean mgr_doSetNfcSecure(JNIEnv*, jobject, jboolean) { return JNI_TRUE; }

jstring mgr_getNfaStorageDir(JNIEnv* e, jobject) {
    return e->NewStringUTF("/data/nfc");
}

jbyteArray mgr_getRoutingTable(JNIEnv* e, jobject) {
    return e->NewByteArray(0);
}

jint mgr_getMaxRoutingTableSize(JNIEnv* e, jobject o) {
    return mgr_getAidTableSize(e, o);
}

/* ============================================================================
 * 3. com/android/nfc/dhimpl/NativeNfcTag (14 methods)
 * ============================================================================ */

jint tag_doConnect(JNIEnv*, jobject, jint /*targetHandle*/) {
    std::lock_guard<std::mutex> lk(gState.mtx);
    return gState.tagActivated ? 0 : -1;
}

jboolean tag_doDisconnect(JNIEnv*, jobject) {
    {
        std::lock_guard<std::mutex> lk(gState.mtx);
        if (!gState.nfcEnabled) return JNI_TRUE;
        gState.tagActivated = false;
    }
    (void)NFA_Deactivate(false);
    return JNI_TRUE;
}

jint tag_doReconnect(JNIEnv*, jobject) {
    std::lock_guard<std::mutex> lk(gState.mtx);
    return gState.tagActivated ? 0 : -1;
}

jint tag_doHandleReconnect(JNIEnv*, jobject, jint) {
    std::lock_guard<std::mutex> lk(gState.mtx);
    return gState.tagActivated ? 0 : -1;
}

jbyteArray tag_doTransceive(JNIEnv* e, jobject, jbyteArray data, jboolean /*raw*/,
                            jintArray statusTargetLost) {
    if (statusTargetLost && e->GetArrayLength(statusTargetLost) > 0) {
        jint zero = 0;
        e->SetIntArrayRegion(statusTargetLost, 0, 1, &zero);
    }
    if (!data) return nullptr;
    jsize len = e->GetArrayLength(data);
    if (len <= 0 || len > 65535) return nullptr;

    std::vector<uint8_t> tx(static_cast<size_t>(len));
    e->GetByteArrayRegion(data, 0, len, reinterpret_cast<jbyte*>(tx.data()));

    int timeoutMs = 2000;
    {
        std::lock_guard<std::mutex> lk(gState.mtx);
        if (!gState.tagActivated) {
            if (statusTargetLost && e->GetArrayLength(statusTargetLost) > 0) {
                jint lost = 1;
                e->SetIntArrayRegion(statusTargetLost, 0, 1, &lost);
            }
            return nullptr;
        }
        timeoutMs = gState.techTimeouts[kTargetTechIsoDep];
        if (timeoutMs < 500) timeoutMs = 2000;
        gState.transceivePending = true;
        gState.transceiveDone = false;
        gState.transceiveStatus = 0xff;
        gState.transceiveRsp.clear();
    }

    if (NFA_SendRawFrame(tx.data(), static_cast<uint16_t>(len), 0) != kNfaStatusOk) {
        std::lock_guard<std::mutex> lk(gState.mtx);
        gState.transceivePending = false;
        return nullptr;
    }

    std::vector<uint8_t> rsp;
    bool ok = false;
    {
        std::unique_lock<std::mutex> lk(gState.mtx);
        gState.cv.wait_for(lk, std::chrono::milliseconds(timeoutMs),
                          [] { return gState.transceiveDone; });
        gState.transceivePending = false;
        ok = (gState.transceiveDone && gState.transceiveStatus == kNfaStatusOk);
        if (ok) {
            rsp = gState.transceiveRsp;
        }
    }
    if (!ok) return nullptr;

    jbyteArray out = e->NewByteArray(static_cast<jsize>(rsp.size()));
    if (out && !rsp.empty()) {
        e->SetByteArrayRegion(out, 0, static_cast<jsize>(rsp.size()),
                              reinterpret_cast<const jbyte*>(rsp.data()));
    }
    return out;
}

jint tag_doGetNdefType(JNIEnv*, jobject, jint libnfcType, jint /*javaType*/) {
    switch (libnfcType) {
        case kNfaProtocolT1t: return 1;
        case kNfaProtocolT2t: return 2;
        case kNfaProtocolT3t: return 3;
        case kNfaProtocolIsoDep: return 4;
        case kNfaProtocolT5t: return 6;
        default: return -1;
    }
}

jint tag_doCheckNdef(JNIEnv* e, jobject, jintArray ndefInfo) {
    if (ndefInfo && e->GetArrayLength(ndefInfo) >= 2) {
        jint info[2] = { 0, 1 /* NDEF_MODE_READ_ONLY */ };
        e->SetIntArrayRegion(ndefInfo, 0, 2, info);
    }
    return -1; /* Non-NDEF / raw transceive tag unless NDEF formatted */
}

jbyteArray tag_doRead(JNIEnv*, jobject) { return nullptr; }
jboolean tag_doWrite(JNIEnv*, jobject, jbyteArray) { return JNI_FALSE; }

jboolean tag_doPresenceCheck(JNIEnv*, jobject) {
    {
        std::lock_guard<std::mutex> lk(gState.mtx);
        if (!gState.tagActivated) return JNI_FALSE;
        gState.presencePending = true;
        gState.presenceDone = false;
        gState.presenceOk = false;
    }
    if (NFA_RwPresenceCheck(0 /* NFA_RW_PRES_CHK_DEFAULT */) != kNfaStatusOk) {
        std::lock_guard<std::mutex> lk(gState.mtx);
        gState.presencePending = false;
        return JNI_FALSE;
    }
    std::unique_lock<std::mutex> lk(gState.mtx);
    gState.cv.wait_for(lk, std::chrono::milliseconds(600), [] { return gState.presenceDone; });
    gState.presencePending = false;
    return gState.presenceOk ? JNI_TRUE : JNI_FALSE;
}

jboolean tag_doIsIsoDepNdefFormatable(JNIEnv*, jobject, jbyteArray, jbyteArray) { return JNI_FALSE; }
jboolean tag_doNdefFormat(JNIEnv*, jobject, jbyteArray) {
    return (NFA_RwFormatTag() == kNfaStatusOk) ? JNI_TRUE : JNI_FALSE;
}
jboolean tag_doMakeReadonly(JNIEnv*, jobject, jbyteArray) {
    return (NFA_RwSetTagReadOnly(true) == kNfaStatusOk) ? JNI_TRUE : JNI_FALSE;
}
jint tag_doGetSrdState(JNIEnv*, jobject) { return 0; }

/* ============================================================================
 * 4..11. Auxiliary Native* JNI classes (P2P / LLCP / SE / MPOS / T4T / EFDM)
 * ============================================================================ */

jboolean stub_retFalse(JNIEnv*, jobject) { return JNI_FALSE; }
jboolean stub_retFalseInt(JNIEnv*, jobject, jint) { return JNI_FALSE; }
jboolean stub_retFalseStr(JNIEnv*, jobject, jstring) { return JNI_FALSE; }
jboolean stub_retFalseBytes(JNIEnv*, jobject, jbyteArray) { return JNI_FALSE; }
jboolean stub_retFalseIntBytes(JNIEnv*, jobject, jint, jbyteArray) { return JNI_FALSE; }
jboolean stub_retFalseBool(JNIEnv*, jobject, jboolean) { return JNI_FALSE; }
jint stub_retNeg1(JNIEnv*, jobject) { return -1; }
jint stub_ret0(JNIEnv*, jobject) { return 0; }
jint stub_ret0Int(JNIEnv*, jobject, jint) { return 0; }
jint stub_ret0Bool(JNIEnv*, jobject, jboolean) { return 0; }
jint stub_ret0BoolStr(JNIEnv*, jobject, jboolean, jstring) { return 0; }
jint stub_retNeg1Bytes(JNIEnv*, jobject, jbyteArray) { return -1; }
jint stub_retNeg1WriteT4t(JNIEnv*, jobject, jbyteArray, jbyteArray, jint) { return -1; }
void stub_void(JNIEnv*, jobject) {}
void stub_voidInt(JNIEnv*, jobject, jint) {}
jbyteArray stub_nullBytes(JNIEnv*, jobject) { return nullptr; }
jbyteArray stub_nullBytesFromBytes(JNIEnv*, jobject, jbyteArray) { return nullptr; }
jbyteArray stub_nullBytesFromInt(JNIEnv*, jobject, jint) { return nullptr; }
jbyteArray stub_nullBytesFromIntBytes(JNIEnv*, jobject, jint, jbyteArray) { return nullptr; }
jobject stub_nullAccept(JNIEnv*, jobject, jint, jint, jint) { return nullptr; }
jobject stub_nullRecvFrom(JNIEnv*, jobject, jint) { return nullptr; }

/* ============================================================================
 * Method Registration Tables (Exact 11 classes / 139 methods from OWW251 A.319)
 * ============================================================================ */

#define FN_PTR(fn) reinterpret_cast<void*>(fn)

const JNINativeMethod kAidRoutingMethods[] = {
    {"doGetDefaultRouteDestination", "()I", FN_PTR(aidRouting_doGetDefaultRouteDestination)},
    {"doGetDefaultOffHostRouteDestination", "()I", FN_PTR(aidRouting_doGetDefaultOffHostRouteDestination)},
    {"doGetOffHostUiccDestination", "()[B", FN_PTR(aidRouting_doGetOffHostUiccDestination)},
    {"doGetOffHostEseDestination", "()[B", FN_PTR(aidRouting_doGetOffHostEseDestination)},
    {"doGetAidMatchingMode", "()I", FN_PTR(aidRouting_doGetAidMatchingMode)},
    {"doGetDefaultIsoDepRouteDestination", "()I", FN_PTR(aidRouting_doGetDefaultIsoDepRouteDestination)},
};

const JNINativeMethod kNativeNfcManagerMethods[] = {
    {"doDownload", "()Z", FN_PTR(mgr_doDownload)},
    {"initializeNativeStructure", "()Z", FN_PTR(mgr_initializeNativeStructure)},
    {"doInitialize", "()Z", FN_PTR(mgr_doInitialize)},
    {"doDeinitialize", "()Z", FN_PTR(mgr_doDeinitialize)},
    {"sendRawFrame", "([B)Z", FN_PTR(mgr_sendRawFrame)},
    {"routeAid", "([BIII)Z", FN_PTR(mgr_routeAid)},
    {"unrouteAid", "([B)Z", FN_PTR(mgr_unrouteAid)},
    {"doSetRoutingEntry", "(IIII)Z", FN_PTR(mgr_doSetRoutingEntry)},
    {"doClearRoutingEntry", "(I)Z", FN_PTR(mgr_doClearRoutingEntry)},
    {"commitRouting", "()Z", FN_PTR(mgr_commitRouting)},
    {"setEmptyAidRoute", "(I)V", FN_PTR(mgr_setEmptyAidRoute)},
    {"doRegisterT3tIdentifier", "([B)I", FN_PTR(mgr_doRegisterT3tIdentifier)},
    {"doDeregisterT3tIdentifier", "(I)V", FN_PTR(mgr_doDeregisterT3tIdentifier)},
    {"getLfT3tMax", "()I", FN_PTR(mgr_getLfT3tMax)},
    {"doEnableDiscovery", "(IZZZZZ)V", FN_PTR(mgr_doEnableDiscovery)},
    {"doStartStopPolling", "(Z)V", FN_PTR(mgr_doStartStopPolling)},
    {"doCheckLlcp", "()Z", FN_PTR(mgr_doCheckLlcp)},
    {"doActivateLlcp", "()Z", FN_PTR(mgr_doActivateLlcp)},
    {"doCreateLlcpConnectionlessSocket", "(ILjava/lang/String;)Lcom/android/nfc/dhimpl/NativeLlcpConnectionlessSocket;", FN_PTR(mgr_doCreateLlcpConnectionlessSocket)},
    {"doCreateLlcpServiceSocket", "(ILjava/lang/String;III)Lcom/android/nfc/dhimpl/NativeLlcpServiceSocket;", FN_PTR(mgr_doCreateLlcpServiceSocket)},
    {"doCreateLlcpSocket", "(IIII)Lcom/android/nfc/dhimpl/NativeLlcpSocket;", FN_PTR(mgr_doCreateLlcpSocket)},
    {"doGetLastError", "()I", FN_PTR(mgr_doGetLastError)},
    {"disableDiscovery", "()V", FN_PTR(mgr_disableDiscovery)},
    {"doSetTimeout", "(II)Z", FN_PTR(mgr_doSetTimeout)},
    {"doGetTimeout", "(I)I", FN_PTR(mgr_doGetTimeout)},
    {"doResetTimeouts", "()V", FN_PTR(mgr_doResetTimeouts)},
    {"doAbort", "(Ljava/lang/String;)V", FN_PTR(mgr_doAbort)},
    {"doSetP2pInitiatorModes", "(I)V", FN_PTR(mgr_doSetP2pInitiatorModes)},
    {"doSetP2pTargetModes", "(I)V", FN_PTR(mgr_doSetP2pTargetModes)},
    {"doEnableScreenOffSuspend", "()V", FN_PTR(mgr_doEnableScreenOffSuspend)},
    {"doSetScreenState", "(I)V", FN_PTR(mgr_doSetScreenState)},
    {"doDisableScreenOffSuspend", "()V", FN_PTR(mgr_doDisableScreenOffSuspend)},
    {"doDump", "(Ljava/io/FileDescriptor;)V", FN_PTR(mgr_doDump)},
    {"getNciVersion", "()I", FN_PTR(mgr_getNciVersion)},
    {"doEnableDtaMode", "()V", FN_PTR(mgr_doEnableDtaMode)},
    {"doDisableDtaMode", "()V", FN_PTR(mgr_doDisableDtaMode)},
    {"doFactoryReset", "()V", FN_PTR(mgr_doFactoryReset)},
    {"doShutdown", "()V", FN_PTR(mgr_doShutdown)},
    {"getIsoDepMaxTransceiveLength", "()I", FN_PTR(mgr_getIsoDepMaxTransceiveLength)},
    {"getAidTableSize", "()I", FN_PTR(mgr_getAidTableSize)},
    {"getDefaultAidRoute", "()I", FN_PTR(mgr_getDefaultAidRoute)},
    {"getDefaultDesfireRoute", "()I", FN_PTR(mgr_getDefaultDesfireRoute)},
    {"getDefaultMifareCLTRoute", "()I", FN_PTR(mgr_getDefaultMifareCLTRoute)},
    {"getDefaultAidPowerState", "()I", FN_PTR(mgr_getDefaultAidPowerState)},
    {"getDefaultDesfirePowerState", "()I", FN_PTR(mgr_getDefaultDesfirePowerState)},
    {"getDefaultMifareCLTPowerState", "()I", FN_PTR(mgr_getDefaultMifareCLTPowerState)},
    {"getMcuNfcFeature", "()J", FN_PTR(mgr_getMcuNfcFeature)},
    {"setMcuNfcState", "(I)Z", FN_PTR(mgr_setMcuNfcState)},
    {"getMcuNfcState", "()I", FN_PTR(mgr_getMcuNfcState)},
    {"setMcuNfcStage", "(IZ)V", FN_PTR(mgr_setMcuNfcStage)},
    {"getT4TNfceePowerState", "()I", FN_PTR(mgr_getT4TNfceePowerState)},
    {"getDefaultFelicaCLTPowerState", "()I", FN_PTR(mgr_getDefaultFelicaCLTPowerState)},
    {"getDefaultFelicaCLTRoute", "()I", FN_PTR(mgr_getDefaultFelicaCLTRoute)},
    {"doGetActiveSecureElementList", "()[I", FN_PTR(mgr_doGetActiveSecureElementList)},
    {"doChangeDiscoveryTech", "(II)V", FN_PTR(mgr_doChangeDiscoveryTech)},
    {"doPartialInitForEseCosUpdate", "()Z", FN_PTR(mgr_doPartialInitForEseCosUpdate)},
    {"doPartialDeinitForEseCosUpdate", "()Z", FN_PTR(mgr_doPartialDeinitForEseCosUpdate)},
    {"doResonantFrequency", "(Z)V", FN_PTR(mgr_doResonantFrequency)},
    {"doSetFieldDetectMode", "(Z)I", FN_PTR(mgr_doSetFieldDetectMode)},
    {"isFieldDetectEnabled", "()Z", FN_PTR(mgr_isFieldDetectEnabled)},
    {"doStartRssiMode", "(I)I", FN_PTR(mgr_doStartRssiMode)},
    {"doStopRssiMode", "()I", FN_PTR(mgr_doStopRssiMode)},
    {"isRssiEnabled", "()Z", FN_PTR(mgr_isRssiEnabled)},
    {"getFWVersion", "()I", FN_PTR(mgr_getFWVersion)},
    {"doSetEseListenTechMask", "(II)Z", FN_PTR(mgr_doSetEseListenTechMask)},
    {"changeRfParamsByConfig", "([B)I", FN_PTR(mgr_changeRfParamsByConfig)},
    {"setRfLogConfig", "(I)I", FN_PTR(mgr_setRfLogConfig)},
    {"setReaderMode", "(I)I", FN_PTR(mgr_setReaderMode)},
    {"isNfccBusy", "()Z", FN_PTR(mgr_isNfccBusy)},
    {"setTransitConfig", "(Ljava/lang/String;)I", FN_PTR(mgr_setTransitConfig)},
    {"getRemainingAidTableSize", "()I", FN_PTR(mgr_getRemainingAidTableSize)},
    {"doselectUicc", "(I)I", FN_PTR(mgr_doselectUicc)},
    {"doGetSelectedUicc", "()I", FN_PTR(mgr_doGetSelectedUicc)},
    {"setPreferredSimSlot", "(I)I", FN_PTR(mgr_setPreferredSimSlot)},
    {"doNfcSelfTest", "(I)I", FN_PTR(mgr_doNfcSelfTest)},
    {"doEnableDebugNtf", "(B)I", FN_PTR(mgr_doEnableDebugNtf)},
    {"doRestartRFDiscovery", "()V", FN_PTR(mgr_doRestartRFDiscovery)},
    {"doSetULPDetMode", "(Z)Z", FN_PTR(mgr_doSetULPDetMode)},
    {"doSetNfcSecure", "(Z)Z", FN_PTR(mgr_doSetNfcSecure)},
    {"getNfaStorageDir", "()Ljava/lang/String;", FN_PTR(mgr_getNfaStorageDir)},
    {"getRoutingTable", "()[B", FN_PTR(mgr_getRoutingTable)},
    {"getMaxRoutingTableSize", "()I", FN_PTR(mgr_getMaxRoutingTableSize)},
};

const JNINativeMethod kNativeNfcTagMethods[] = {
    {"doConnect", "(I)I", FN_PTR(tag_doConnect)},
    {"doDisconnect", "()Z", FN_PTR(tag_doDisconnect)},
    {"doReconnect", "()I", FN_PTR(tag_doReconnect)},
    {"doHandleReconnect", "(I)I", FN_PTR(tag_doHandleReconnect)},
    {"doTransceive", "([BZ[I)[B", FN_PTR(tag_doTransceive)},
    {"doGetNdefType", "(II)I", FN_PTR(tag_doGetNdefType)},
    {"doCheckNdef", "([I)I", FN_PTR(tag_doCheckNdef)},
    {"doRead", "()[B", FN_PTR(tag_doRead)},
    {"doWrite", "([B)Z", FN_PTR(tag_doWrite)},
    {"doPresenceCheck", "()Z", FN_PTR(tag_doPresenceCheck)},
    {"doIsIsoDepNdefFormatable", "([B[B)Z", FN_PTR(tag_doIsIsoDepNdefFormatable)},
    {"doNdefFormat", "([B)Z", FN_PTR(tag_doNdefFormat)},
    {"doMakeReadonly", "([B)Z", FN_PTR(tag_doMakeReadonly)},
    {"doGetSrdState", "()I", FN_PTR(tag_doGetSrdState)},
};

const JNINativeMethod kNativeP2pDeviceMethods[] = {
    {"doConnect", "()Z", FN_PTR(stub_retFalse)},
    {"doDisconnect", "()Z", FN_PTR(stub_retFalse)},
    {"doTransceive", "([B)[B", FN_PTR(stub_nullBytesFromBytes)},
    {"doReceive", "()[B", FN_PTR(stub_nullBytes)},
    {"doSend", "([B)Z", FN_PTR(stub_retFalseBytes)},
};

const JNINativeMethod kNativeLlcpSocketMethods[] = {
    {"doConnect", "(I)Z", FN_PTR(stub_retFalseInt)},
    {"doConnectBy", "(Ljava/lang/String;)Z", FN_PTR(stub_retFalseStr)},
    {"doClose", "()Z", FN_PTR(stub_retFalse)},
    {"doSend", "([B)Z", FN_PTR(stub_retFalseBytes)},
    {"doReceive", "([B)I", FN_PTR(stub_retNeg1Bytes)},
    {"doGetRemoteSocketMiu", "()I", FN_PTR(stub_ret0)},
    {"doGetRemoteSocketRw", "()I", FN_PTR(stub_ret0)},
};

const JNINativeMethod kNativeLlcpServiceSocketMethods[] = {
    {"doAccept", "(III)Lcom/android/nfc/dhimpl/NativeLlcpSocket;", FN_PTR(stub_nullAccept)},
    {"doClose", "()Z", FN_PTR(stub_retFalse)},
};

const JNINativeMethod kNativeLlcpConnectionlessSocketMethods[] = {
    {"doSendTo", "(I[B)Z", FN_PTR(stub_retFalseIntBytes)},
    {"doReceiveFrom", "(I)Lcom/android/nfc/LlcpPacket;", FN_PTR(stub_nullRecvFrom)},
    {"doClose", "()Z", FN_PTR(stub_retFalse)},
};

const JNINativeMethod kNativeNfcSecureElementMethods[] = {
    {"doNativeOpenSecureElementConnection", "()I", FN_PTR(stub_retNeg1)},
    {"doNativeDisconnectSecureElementConnection", "(I)Z", FN_PTR(stub_retFalseInt)},
    {"doResetForEseCosUpdate", "(I)Z", FN_PTR(stub_retFalseInt)},
    {"doTransceive", "(I[B)[B", FN_PTR(stub_nullBytesFromIntBytes)},
    {"doNativeGetAtr", "(I)[B", FN_PTR(stub_nullBytesFromInt)},
    {"doactivateSeInterface", "()I", FN_PTR(stub_retNeg1)},
    {"dodeactivateSeInterface", "()I", FN_PTR(stub_ret0)},
};

const JNINativeMethod kNativeNfcMposManagerMethods[] = {
    {"doMposSetReaderMode", "(Z)I", FN_PTR(stub_ret0Bool)},
    {"doMposGetReaderMode", "()Z", FN_PTR(stub_retFalse)},
    {"doConfigureSecureReaderMode", "(ZLjava/lang/String;)I", FN_PTR(stub_ret0BoolStr)},
    {"doStopPoll", "(I)V", FN_PTR(stub_voidInt)},
    {"doStartPoll", "()V", FN_PTR(stub_void)},
    {"doNotifyEEReaderEvent", "(I)V", FN_PTR(stub_voidInt)},
};

const JNINativeMethod kNativeT4tNfceeMethods[] = {
    {"doWriteT4tData", "([B[BI)I", FN_PTR(stub_retNeg1WriteT4t)},
    {"doReadT4tData", "([B)[B", FN_PTR(stub_nullBytesFromBytes)},
    {"doLockT4tData", "(Z)Z", FN_PTR(stub_retFalseBool)},
    {"isLockedT4tData", "()Z", FN_PTR(stub_retFalse)},
    {"doClearNdefT4tData", "()Z", FN_PTR(stub_retFalse)},
};

const JNINativeMethod kNativeExtFieldDetectMethods[] = {
    {"startExtendedFieldDetectMode", "(I)I", FN_PTR(stub_ret0Int)},
    {"stopExtendedFieldDetectMode", "()I", FN_PTR(stub_ret0)},
    {"startCardEmulation", "()I", FN_PTR(stub_ret0)},
};

struct JniClassTable {
    const char* className;
    const JNINativeMethod* methods;
    size_t count;
    bool mandatory;
};

constexpr JniClassTable kAllJniTables[] = {
    {"com/android/nfc/cardemulation/AidRoutingManager",
     kAidRoutingMethods, sizeof(kAidRoutingMethods) / sizeof(JNINativeMethod), true},
    {"com/android/nfc/dhimpl/NativeNfcManager",
     kNativeNfcManagerMethods, sizeof(kNativeNfcManagerMethods) / sizeof(JNINativeMethod), true},
    {"com/android/nfc/dhimpl/NativeNfcTag",
     kNativeNfcTagMethods, sizeof(kNativeNfcTagMethods) / sizeof(JNINativeMethod), true},
    {"com/android/nfc/dhimpl/NativeP2pDevice",
     kNativeP2pDeviceMethods, sizeof(kNativeP2pDeviceMethods) / sizeof(JNINativeMethod), false},
    {"com/android/nfc/dhimpl/NativeLlcpSocket",
     kNativeLlcpSocketMethods, sizeof(kNativeLlcpSocketMethods) / sizeof(JNINativeMethod), false},
    {"com/android/nfc/dhimpl/NativeLlcpServiceSocket",
     kNativeLlcpServiceSocketMethods, sizeof(kNativeLlcpServiceSocketMethods) / sizeof(JNINativeMethod), false},
    {"com/android/nfc/dhimpl/NativeLlcpConnectionlessSocket",
     kNativeLlcpConnectionlessSocketMethods, sizeof(kNativeLlcpConnectionlessSocketMethods) / sizeof(JNINativeMethod), false},
    {"com/android/nfc/dhimpl/NativeNfcSecureElement",
     kNativeNfcSecureElementMethods, sizeof(kNativeNfcSecureElementMethods) / sizeof(JNINativeMethod), false},
    {"com/android/nfc/dhimpl/NativeNfcMposManager",
     kNativeNfcMposManagerMethods, sizeof(kNativeNfcMposManagerMethods) / sizeof(JNINativeMethod), false},
    {"com/android/nfc/dhimpl/NativeT4tNfceeManager",
     kNativeT4tNfceeMethods, sizeof(kNativeT4tNfceeMethods) / sizeof(JNINativeMethod), false},
    {"com/android/nfc/dhimpl/NativeExtFieldDetectManager",
     kNativeExtFieldDetectMethods, sizeof(kNativeExtFieldDetectMethods) / sizeof(JNINativeMethod), false},
};

}  // namespace

extern "C" JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* vm, void* /*reserved*/) {
    if (!vm) return JNI_ERR;
    JNIEnv* e = nullptr;
    if (vm->GetEnv(reinterpret_cast<void**>(&e), JNI_VERSION_1_6) != JNI_OK || !e) {
        return JNI_ERR;
    }

    gState.vm = vm;
    size_t totalRegistered = 0;
    for (const auto& tbl : kAllJniTables) {
        jclass cls = e->FindClass(tbl.className);
        if (!cls) {
            if (e->ExceptionCheck()) e->ExceptionClear();
            if (tbl.mandatory) {
                ALOGE("JNI_OnLoad: mandatory class not found: %s", tbl.className);
                return JNI_ERR;
            }
            ALOGW("JNI_OnLoad: optional class absent: %s", tbl.className);
            continue;
        }
        jint rc = e->RegisterNatives(cls, tbl.methods, static_cast<jint>(tbl.count));
        if (rc < 0) {
            if (e->ExceptionCheck()) e->ExceptionClear();
            if (tbl.mandatory) {
                e->DeleteLocalRef(cls);
                ALOGE("JNI_OnLoad: RegisterNatives failed for %s (rc=%d)", tbl.className, rc);
                return JNI_ERR;
            }
            // Optional class method list may differ across donor revisions (e.g., X2 139 vs X3 140
            // methods: NativeNfcMposManager.doNotifyEEReaderEvent). Register individually so every
            // method declared in the active NfcNci.apk binds cleanly.
            size_t okCount = 0;
            for (size_t i = 0; i < tbl.count; ++i) {
                if (e->RegisterNatives(cls, &tbl.methods[i], 1) == JNI_OK) {
                    ++okCount;
                } else if (e->ExceptionCheck()) {
                    e->ExceptionClear();
                }
            }
            e->DeleteLocalRef(cls);
            totalRegistered += okCount;
            ALOGI("JNI_OnLoad: optional class %s registered %zu/%zu methods via per-method fallback",
                  tbl.className, okCount, tbl.count);
            continue;
        }
        e->DeleteLocalRef(cls);
        totalRegistered += tbl.count;
    }

    ALOGI("JNI_OnLoad complete: registered %zu methods across %zu NFC JNI classes (AP->HIDL nfc@1.2, 0 eRPC)",
          totalRegistered, sizeof(kAllJniTables) / sizeof(kAllJniTables[0]));
    return JNI_VERSION_1_6;
}

#ifdef GW_NFC_JNI_HOST_TEST
extern "C" size_t gw_nfc_jni_table_count(size_t* outTotalMethods) {
    size_t total = 0;
    for (const auto& tbl : kAllJniTables) {
        total += tbl.count;
    }
    if (outTotalMethods) *outTotalMethods = total;
    return sizeof(kAllJniTables) / sizeof(kAllJniTables[0]);
}

extern "C" uint16_t gw_nfc_jni_normalize_ee_handle(int route) {
    return normalizeEeHandle(route);
}
#endif
