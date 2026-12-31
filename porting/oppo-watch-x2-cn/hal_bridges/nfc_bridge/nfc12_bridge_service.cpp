/*
 * HIDL android.hardware.nfc@1.2::INfc/default -> SM-L705F AIDL INfc (V1) Bridge
 * Target: China OPPO Watch X2 (OWW251, Android 11) on Galaxy Watch Ultra (SM-L705F, Android 16).
 *
 * Wire format verified directly from SM-L705F /vendor/lib/android.hardware.nfc-V1-ndk.so:
 *   Descriptor: "android.hardware.nfc.INfc"
 *   Instance:   "android.hardware.nfc.INfc/default"
 *   Callback:   "android.hardware.nfc.INfcClientCallback"
 *   BpNfc tx:   1=open(StrongBinder cb), 2=close(int32 NfcCloseType), 3=coreInitialized(),
 *               4=factoryReset(), 5=getConfig()->(non_null+NfcConfig), 6=powerCycle(),
 *               7=preDiscover(), 8=write(byte[])->int32
 *   Cb tx:      1=sendData(byte[]), 2=sendEvent(int32 NfcEvent, int32 NfcStatus)
 *   NfcConfig:  [size, bool nfaPollBailOutMode, int8 presenceCheckAlgorithm,
 *                int32 non_null(1), ProtocolDiscoveryConfig{size, 9x int8},
 *                7x int8 (defaultOffHostRoute..offHostSIMPipeId),
 *                int32 maxIsoDepTransceiveLength,
 *                byte[] hostWhitelist, byte[] offHostRouteUicc, byte[] offHostRouteEse,
 *                int8 defaultIsoDepRoute]
 *
 * Automatically starts SM-L705F's lazy `vendor.nfc_hal_service` (oneshot/disabled in
 * /vendor/etc/init/nfc-service-nxp.rc) via ctl.start before connecting.
 */

#define LOG_TAG "oww251-nfc-bridge"

#include <android/binder_ibinder.h>
#include <android/binder_manager.h>
#include <android/binder_parcel.h>
#include <android/binder_process.h>
#include <android/binder_stability.h>
#include <android/binder_status.h>
#include <android/hardware/nfc/1.2/INfc.h>
#include <cutils/properties.h>
#include <hidl/HidlTransportSupport.h>
#include <log/log.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <mutex>
#include <unistd.h>
#include <vector>

using android::sp;
using android::hardware::hidl_vec;
using android::hardware::Return;
using android::hardware::Void;
using android::hardware::nfc::V1_0::NfcData;
using android::hardware::nfc::V1_0::NfcStatus;
using android::hardware::nfc::V1_1::NfcEvent;
using android::hardware::nfc::V1_1::PresenceCheckAlgorithm;
using android::hardware::nfc::V1_2::INfc;
using android::hardware::nfc::V1_2::NfcConfig;
using Cb10 = android::hardware::nfc::V1_0::INfcClientCallback;
using Cb11 = android::hardware::nfc::V1_1::INfcClientCallback;

namespace {

static constexpr const char* kAidlNfcInstance = "android.hardware.nfc.INfc/default";
static constexpr const char* kAidlNfcDesc = "android.hardware.nfc.INfc";
static constexpr const char* kAidlNfcCbDesc = "android.hardware.nfc.INfcClientCallback";

static constexpr transaction_code_t kTxOpen = FIRST_CALL_TRANSACTION + 0;            /* 1 */
static constexpr transaction_code_t kTxClose = FIRST_CALL_TRANSACTION + 1;           /* 2 */
static constexpr transaction_code_t kTxCoreInitialized = FIRST_CALL_TRANSACTION + 2; /* 3 */
static constexpr transaction_code_t kTxFactoryReset = FIRST_CALL_TRANSACTION + 3;    /* 4 */
static constexpr transaction_code_t kTxGetConfig = FIRST_CALL_TRANSACTION + 4;       /* 5 */
static constexpr transaction_code_t kTxPowerCycle = FIRST_CALL_TRANSACTION + 5;      /* 6 */
static constexpr transaction_code_t kTxPreDiscover = FIRST_CALL_TRANSACTION + 6;     /* 7 */
static constexpr transaction_code_t kTxWrite = FIRST_CALL_TRANSACTION + 7;           /* 8 */

static constexpr transaction_code_t kCbTxSendData = FIRST_CALL_TRANSACTION + 0;  /* 1 */
static constexpr transaction_code_t kCbTxSendEvent = FIRST_CALL_TRANSACTION + 1; /* 2 */

static bool byteVecAllocator(void* arrayData, int32_t length, int8_t** outBuffer) {
    auto* vec = static_cast<std::vector<uint8_t>*>(arrayData);
    if (length < 0) {
        vec->clear();
        *outBuffer = nullptr;
        return true;
    }
    if (length > 1024 * 1024) return false;
    vec->resize(static_cast<size_t>(length));
    *outBuffer = reinterpret_cast<int8_t*>(vec->data());
    return true;
}

static binder_status_t readByteVec(const AParcel* p, std::vector<uint8_t>* out) {
    out->clear();
    return AParcel_readByteArray(p, out, byteVecAllocator);
}

static binder_status_t readNfcConfig(const AParcel* p, NfcConfig* out) {
    int32_t non_null = 0;
    binder_status_t rc = AParcel_readInt32(p, &non_null);
    if (rc != STATUS_OK || non_null == 0) return STATUS_BAD_VALUE;

    int32_t start = AParcel_getDataPosition(p);
    int32_t sz = 0;
    rc = AParcel_readInt32(p, &sz);
    if (rc != STATUS_OK || sz < 4) return STATUS_BAD_VALUE;

    auto& v11 = out->v1_1;
    auto& cfg = v11.nfaProprietaryCfg;
    auto readB = [&](uint8_t* dst) -> binder_status_t {
        if (AParcel_getDataPosition(p) - start >= sz) return STATUS_OK;
        int8_t b = 0;
        binder_status_t r = AParcel_readByte(p, &b);
        if (r == STATUS_OK) *dst = static_cast<uint8_t>(b);
        return r;
    };

    if (AParcel_getDataPosition(p) - start < sz) {
        bool bail = false;
        if ((rc = AParcel_readBool(p, &bail)) != STATUS_OK) return rc;
        v11.nfaPollBailOutMode = bail;
    }
    if (AParcel_getDataPosition(p) - start < sz) {
        int8_t alg = 0;
        if ((rc = AParcel_readByte(p, &alg)) != STATUS_OK) return rc;
        v11.presenceCheckAlgorithm = static_cast<PresenceCheckAlgorithm>(alg);
    }
    if (AParcel_getDataPosition(p) - start < sz) {
        int32_t pdc_nn = 0;
        if ((rc = AParcel_readInt32(p, &pdc_nn)) != STATUS_OK) return rc;
        if (pdc_nn != 0) {
            int32_t ps = AParcel_getDataPosition(p);
            int32_t psz = 0;
            if ((rc = AParcel_readInt32(p, &psz)) != STATUS_OK || psz < 4) return STATUS_BAD_VALUE;
            uint8_t* fields[9] = {
                &cfg.protocol18092Active, &cfg.protocolBPrime, &cfg.protocolDual,
                &cfg.protocol15693, &cfg.protocolKovio, &cfg.protocolMifare,
                &cfg.discoveryPollKovio, &cfg.discoveryPollBPrime, &cfg.discoveryListenBPrime,
            };
            for (int i = 0; i < 9; i++) {
                if (AParcel_getDataPosition(p) - ps < psz) {
                    int8_t b = 0;
                    if ((rc = AParcel_readByte(p, &b)) != STATUS_OK) return rc;
                    *fields[i] = static_cast<uint8_t>(b);
                }
            }
            AParcel_setDataPosition(p, ps + psz);
        }
    }

    if ((rc = readB(&v11.defaultOffHostRoute)) != STATUS_OK) return rc;
    if ((rc = readB(&v11.defaultOffHostRouteFelica)) != STATUS_OK) return rc;
    if ((rc = readB(&v11.defaultSystemCodeRoute)) != STATUS_OK) return rc;
    if ((rc = readB(&v11.defaultSystemCodePowerState)) != STATUS_OK) return rc;
    if ((rc = readB(&v11.defaultRoute)) != STATUS_OK) return rc;
    if ((rc = readB(&v11.offHostESEPipeId)) != STATUS_OK) return rc;
    if ((rc = readB(&v11.offHostSIMPipeId)) != STATUS_OK) return rc;

    if (AParcel_getDataPosition(p) - start < sz) {
        int32_t max_len = 0;
        if ((rc = AParcel_readInt32(p, &max_len)) != STATUS_OK) return rc;
        v11.maxIsoDepTransceiveLength = static_cast<uint32_t>(max_len);
    }

    std::vector<uint8_t> wl, uicc, ese;
    if (AParcel_getDataPosition(p) - start < sz) {
        if ((rc = readByteVec(p, &wl)) != STATUS_OK) return rc;
        v11.hostWhitelist = wl;
    }
    if (AParcel_getDataPosition(p) - start < sz) {
        if ((rc = readByteVec(p, &uicc)) != STATUS_OK) return rc;
        out->offHostRouteUicc = uicc;
    }
    if (AParcel_getDataPosition(p) - start < sz) {
        if ((rc = readByteVec(p, &ese)) != STATUS_OK) return rc;
        out->offHostRouteEse = ese;
    }
    if ((rc = readB(&out->defaultIsoDepRoute)) != STATUS_OK) return rc;

    AParcel_setDataPosition(p, start + sz);
    return STATUS_OK;
}

/* Force Device-Host (0x00) routing for OWW251/OWW261 Android 11 libnfc-nci.so.
 * SM-L705F's vendor HAL advertises Samsung's locked eSE (0xC0) in offHostRouteEse
 * and defaultOffHostRoute; exposing those to OWW261's Android 11 NXP HCI stack
 * stalls nfa_hci_check_set_apdu_pipe_ready_for_next_host(0xC0) indefinitely. */
static void sanitizeHostOnlyNfcConfig(NfcConfig* cfg) {
    if (!cfg) return;
    cfg->v1_1.defaultOffHostRoute = 0x00;
    cfg->v1_1.defaultOffHostRouteFelica = 0x00;
    cfg->v1_1.defaultSystemCodeRoute = 0x00;
    cfg->v1_1.defaultRoute = 0x00;
    cfg->v1_1.offHostESEPipeId = 0x00;
    cfg->v1_1.offHostSIMPipeId = 0x00;
    cfg->v1_1.hostWhitelist.resize(0);
    cfg->offHostRouteUicc.resize(0);
    cfg->offHostRouteEse.resize(0);
    cfg->defaultIsoDepRoute = 0x00;
}

struct CallbackBridgeCtx {
    std::mutex lock;
    sp<Cb10> cb10;
    sp<Cb11> cb11;
};

static binder_status_t onAidlNfcCallbackTransact(AIBinder* binder,
                                                 transaction_code_t code,
                                                 const AParcel* in,
                                                 AParcel* out) {
    auto* ctx = static_cast<CallbackBridgeCtx*>(AIBinder_getUserData(binder));
    if (!ctx) return STATUS_UNEXPECTED_NULL;

    if (code == kCbTxSendData) {
        std::vector<uint8_t> data;
        binder_status_t rc = readByteVec(in, &data);
        if (rc != STATUS_OK) return rc;
        sp<Cb10> cb10;
        {
            std::lock_guard<std::mutex> g(ctx->lock);
            cb10 = ctx->cb10;
        }
        if (cb10) {
            NfcData nd;
            nd.setToExternal(data.data(), data.size());
            auto r = cb10->sendData(nd);
            (void)r.isOk();
        }
        AStatus* ok = AStatus_newOk();
        AParcel_writeStatusHeader(out, ok);
        AStatus_delete(ok);
        return STATUS_OK;
    }
    if (code == kCbTxSendEvent) {
        int32_t evt = 0, st = 0;
        binder_status_t rc = AParcel_readInt32(in, &evt);
        if (rc == STATUS_OK) rc = AParcel_readInt32(in, &st);
        if (rc != STATUS_OK) return rc;
        sp<Cb10> cb10;
        sp<Cb11> cb11;
        {
            std::lock_guard<std::mutex> g(ctx->lock);
            cb10 = ctx->cb10;
            cb11 = ctx->cb11;
        }
        if (cb11) {
            auto r = cb11->sendEvent_1_1(static_cast<NfcEvent>(evt), static_cast<NfcStatus>(st));
            (void)r.isOk();
        } else if (cb10) {
            auto r = cb10->sendEvent(static_cast<android::hardware::nfc::V1_0::NfcEvent>(evt),
                                     static_cast<NfcStatus>(st));
            (void)r.isOk();
        }
        AStatus* ok = AStatus_newOk();
        AParcel_writeStatusHeader(out, ok);
        AStatus_delete(ok);
        return STATUS_OK;
    }
    return STATUS_UNKNOWN_TRANSACTION;
}

class Nfc12Bridge : public INfc {
public:
    Nfc12Bridge() : mCbCtx(new CallbackBridgeCtx()) {}
    ~Nfc12Bridge() override {
        {
            std::lock_guard<std::mutex> lock(mLock);
            if (mAidlCbBinder) {
                AIBinder_decStrong(mAidlCbBinder);
                mAidlCbBinder = nullptr;
            }
            if (mAidlBinder) {
                AIBinder_decStrong(mAidlBinder);
                mAidlBinder = nullptr;
            }
        }
        delete mCbCtx;
    }

    Return<NfcStatus> open(const sp<Cb10>& cb) override {
        return openCommon(cb, Cb11::castFrom(cb));
    }

    Return<NfcStatus> open_1_1(const sp<Cb11>& cb) override {
        return openCommon(cb, cb);
    }

    Return<uint32_t> write(const NfcData& data) override {
        AIBinder* binder = getAidlNfc();
        if (!binder) return 0;
        AParcel* in = nullptr;
        AParcel* out = nullptr;
        uint32_t written = 0;
        if (AIBinder_prepareTransaction(binder, &in) == STATUS_OK && in &&
            AParcel_writeByteArray(in, reinterpret_cast<const int8_t*>(data.data()),
                                   static_cast<int32_t>(data.size())) == STATUS_OK &&
            AIBinder_transact(binder, kTxWrite, &in, &out, 0) == STATUS_OK && out) {
            AStatus* status = nullptr;
            if (AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) {
                int32_t w = 0;
                if (AParcel_readInt32(out, &w) == STATUS_OK && w > 0) {
                    written = static_cast<uint32_t>(w);
                }
            }
            if (status) AStatus_delete(status);
        } else if (in) {
            AParcel_delete(in);
        }
        if (out) AParcel_delete(out);
        AIBinder_decStrong(binder);
        return written;
    }

    Return<NfcStatus> coreInitialized(const NfcData&) override {
        return simpleVoidCall(kTxCoreInitialized);
    }

    Return<NfcStatus> prediscover() override {
        return simpleVoidCall(kTxPreDiscover);
    }

    Return<NfcStatus> close() override {
        return closeCommon(0 /* NfcCloseType::DISABLE */);
    }

    Return<NfcStatus> closeForPowerOffCase() override {
        return closeCommon(1 /* NfcCloseType::HOST_SWITCHED_OFF */);
    }

    Return<NfcStatus> controlGranted() override {
        return NfcStatus::OK;
    }

    Return<NfcStatus> powerCycle() override {
        return simpleVoidCall(kTxPowerCycle);
    }

    Return<void> factoryReset() override {
        (void)simpleVoidCall(kTxFactoryReset);
        return Void();
    }

    Return<void> getConfig(getConfig_cb _hidl_cb) override {
        NfcConfig cfg{};
        fetchConfig(&cfg);
        _hidl_cb(cfg.v1_1);
        return Void();
    }

    Return<void> getConfig_1_2(getConfig_1_2_cb _hidl_cb) override {
        NfcConfig cfg{};
        fetchConfig(&cfg);
        _hidl_cb(cfg);
        return Void();
    }

private:
    NfcStatus openCommon(const sp<Cb10>& cb10, const sp<Cb11>& cb11) {
        {
            std::lock_guard<std::mutex> g(mCbCtx->lock);
            mCbCtx->cb10 = cb10;
            mCbCtx->cb11 = cb11;
        }
        for (int attempt = 0; attempt < 2; ++attempt) {
            AIBinder* binder = getAidlNfc();
            if (!binder) return NfcStatus::FAILED;

            AIBinder* cb_binder = getOrCreateCallbackBinder();
            if (!cb_binder) {
                AIBinder_decStrong(binder);
                return NfcStatus::FAILED;
            }

            AParcel* in = nullptr;
            AParcel* out = nullptr;
            NfcStatus res = NfcStatus::FAILED;
            if (AIBinder_prepareTransaction(binder, &in) == STATUS_OK && in &&
                AParcel_writeStrongBinder(in, cb_binder) == STATUS_OK &&
                AIBinder_transact(binder, kTxOpen, &in, &out, 0) == STATUS_OK && out) {
                AStatus* status = nullptr;
                if (AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) {
                    res = NfcStatus::OK;
                }
                if (status) AStatus_delete(status);
            } else if (in) {
                AParcel_delete(in);
            }
            if (out) AParcel_delete(out);
            AIBinder_decStrong(cb_binder);
            AIBinder_decStrong(binder);
            if (res == NfcStatus::OK) {
                return NfcStatus::OK;
            }
            /* oneshot vendor.nfc_hal_service may have exited after prior close(); drop & restart. */
            {
                std::lock_guard<std::mutex> lock(mLock);
                if (mAidlBinder) {
                    AIBinder_decStrong(mAidlBinder);
                    mAidlBinder = nullptr;
                }
            }
            usleep(150000);
        }
        return NfcStatus::FAILED;
    }

    NfcStatus closeCommon(int32_t close_type) {
        AIBinder* binder = getExistingAidlNfc();
        if (!binder) {
            std::lock_guard<std::mutex> g(mCbCtx->lock);
            mCbCtx->cb10 = nullptr;
            mCbCtx->cb11 = nullptr;
            return NfcStatus::OK;
        }
        AParcel* in = nullptr;
        AParcel* out = nullptr;
        NfcStatus res = NfcStatus::FAILED;
        if (AIBinder_prepareTransaction(binder, &in) == STATUS_OK && in &&
            AParcel_writeInt32(in, close_type) == STATUS_OK &&
            AIBinder_transact(binder, kTxClose, &in, &out, 0) == STATUS_OK && out) {
            AStatus* status = nullptr;
            if (AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) {
                res = NfcStatus::OK;
            }
            if (status) AStatus_delete(status);
        } else if (in) {
            AParcel_delete(in);
        }
        if (out) AParcel_delete(out);
        AIBinder_decStrong(binder);
        {
            std::lock_guard<std::mutex> g(mCbCtx->lock);
            mCbCtx->cb10 = nullptr;
            mCbCtx->cb11 = nullptr;
        }
        return res;
    }

    NfcStatus simpleVoidCall(transaction_code_t tx) {
        AIBinder* binder = getAidlNfc();
        if (!binder) return NfcStatus::FAILED;
        AParcel* in = nullptr;
        AParcel* out = nullptr;
        NfcStatus res = NfcStatus::FAILED;
        if (AIBinder_prepareTransaction(binder, &in) == STATUS_OK && in &&
            AIBinder_transact(binder, tx, &in, &out, 0) == STATUS_OK && out) {
            AStatus* status = nullptr;
            if (AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) {
                res = NfcStatus::OK;
            }
            if (status) AStatus_delete(status);
        } else if (in) {
            AParcel_delete(in);
        }
        if (out) AParcel_delete(out);
        AIBinder_decStrong(binder);
        return res;
    }

    void fetchConfig(NfcConfig* cfg) {
        AIBinder* binder = getAidlNfc();
        if (!binder) {
            sanitizeHostOnlyNfcConfig(cfg);
            return;
        }
        AParcel* in = nullptr;
        AParcel* out = nullptr;
        if (AIBinder_prepareTransaction(binder, &in) == STATUS_OK && in &&
            AIBinder_transact(binder, kTxGetConfig, &in, &out, 0) == STATUS_OK && out) {
            AStatus* status = nullptr;
            if (AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) {
                (void)readNfcConfig(out, cfg);
            }
            if (status) AStatus_delete(status);
        } else if (in) {
            AParcel_delete(in);
        }
        if (out) AParcel_delete(out);
        AIBinder_decStrong(binder);
        sanitizeHostOnlyNfcConfig(cfg);
    }

    AIBinder* getOrCreateCallbackBinder() {
        std::lock_guard<std::mutex> lock(mLock);
        if (!mAidlCbBinder) {
            static AIBinder_Class* cb_cls = AIBinder_Class_define(
                kAidlNfcCbDesc,
                [](void* a) -> void* { return a; },
                [](void*) {},
                onAidlNfcCallbackTransact);
            if (!cb_cls) return nullptr;
            mAidlCbBinder = AIBinder_new(cb_cls, mCbCtx);
            if (mAidlCbBinder) AIBinder_markVintfStability(mAidlCbBinder);
        }
        if (mAidlCbBinder) AIBinder_incStrong(mAidlCbBinder);
        return mAidlCbBinder;
    }

    static void ensureNfcPvddReady() {
        FILE* fp = std::fopen("/sys/class/nfc_sec/pvdd", "w");
        if (fp) {
            // Mirror SM-L705F /vendor/etc/init/init.nfc.samsung.rc PVDD enable stage ("3").
            (void)std::fputs("3", fp);
            std::fclose(fp);
        }
    }

    AIBinder* getExistingAidlNfc() {
        std::lock_guard<std::mutex> lock(mLock);
        if (mAidlBinder && AIBinder_isAlive(mAidlBinder)) {
            AIBinder_incStrong(mAidlBinder);
            return mAidlBinder;
        }
        if (mAidlBinder) {
            AIBinder_decStrong(mAidlBinder);
            mAidlBinder = nullptr;
        }
        // Non-starting check: attaches if vendor.nfc_hal_service is already alive
        // (e.g. across an oww_nfc_bridge restart), without setting pvdd or ctl.start.
        AIBinder* b = AServiceManager_checkService(kAidlNfcInstance);
        if (b && AIBinder_isAlive(b)) {
            static AIBinder_Class* cls = AIBinder_Class_define(
                kAidlNfcDesc,
                [](void* a) -> void* { return a; },
                [](void*) {},
                [](AIBinder*, transaction_code_t, const AParcel*, AParcel*) -> binder_status_t {
                    return STATUS_UNKNOWN_TRANSACTION;
                });
            if (cls) AIBinder_associateClass(b, cls);
            mAidlBinder = b;
            AIBinder_incStrong(mAidlBinder);
            return mAidlBinder;
        }
        if (b) AIBinder_decStrong(b);
        return nullptr;
    }

    AIBinder* getAidlNfc() {
        std::lock_guard<std::mutex> lock(mLock);
        if (mAidlBinder && AIBinder_isAlive(mAidlBinder)) {
            AIBinder_incStrong(mAidlBinder);
            return mAidlBinder;
        }
        if (mAidlBinder) {
            AIBinder_decStrong(mAidlBinder);
            mAidlBinder = nullptr;
        }
        ensureNfcPvddReady();
        /* SM-L705F vendor.nfc_hal_service is lazy/disabled; kick it on demand */
        property_set("ctl.start", "vendor.nfc_hal_service");
        for (int attempt = 0; attempt < 30; attempt++) {
            AIBinder* b = AServiceManager_checkService(kAidlNfcInstance);
            if (b) {
                static AIBinder_Class* cls = AIBinder_Class_define(
                    kAidlNfcDesc,
                    [](void* a) -> void* { return a; },
                    [](void*) {},
                    [](AIBinder*, transaction_code_t, const AParcel*, AParcel*) -> binder_status_t {
                        return STATUS_UNKNOWN_TRANSACTION;
                    });
                if (cls) AIBinder_associateClass(b, cls);
                mAidlBinder = b;
                AIBinder_incStrong(mAidlBinder);
                ALOGI("Connected to SM-L705F AIDL %s on attempt %d", kAidlNfcInstance, attempt + 1);
                return mAidlBinder;
            }
            usleep(100000);
        }
        ALOGW("Timed out waiting for SM-L705F AIDL %s", kAidlNfcInstance);
        return nullptr;
    }

    std::mutex mLock;
    AIBinder* mAidlBinder = nullptr;
    AIBinder* mAidlCbBinder = nullptr;
    CallbackBridgeCtx* mCbCtx = nullptr;
};

static int runNfcWireSelfTest() {
    using fn_create = AParcel* (*)(void);
    auto create_fn = reinterpret_cast<fn_create>(dlsym(RTLD_DEFAULT, "AParcel_create"));
    AParcel* p = create_fn ? create_fn() : nullptr;
    if (!p) {
        std::fprintf(stderr, "[FAIL] AParcel_create unavailable\n");
        return 1;
    }

    int32_t pos = AParcel_getDataPosition(p);
    AParcel_writeInt32(p, 1); /* NfcConfig non_null */
    int32_t cs = AParcel_getDataPosition(p);
    AParcel_writeInt32(p, 0);
    AParcel_writeBool(p, true);
    AParcel_writeByte(p, 2);  /* ISO_DEP_NAK */
    AParcel_writeInt32(p, 1); /* ProtocolDiscoveryConfig non_null */
    int32_t ps = AParcel_getDataPosition(p);
    AParcel_writeInt32(p, 0);
    for (int i = 0; i < 9; i++) AParcel_writeByte(p, static_cast<int8_t>(0x80 + i));
    int32_t pe = AParcel_getDataPosition(p);
    AParcel_setDataPosition(p, ps);
    AParcel_writeInt32(p, pe - ps);
    AParcel_setDataPosition(p, pe);
    for (int i = 0; i < 7; i++) AParcel_writeByte(p, static_cast<int8_t>(0x10 + i));
    AParcel_writeInt32(p, 4096);
    const int8_t wl[2] = {0x01, 0x02};
    const int8_t uicc[1] = {0x03};
    const int8_t ese[1] = {0x04};
    AParcel_writeByteArray(p, wl, 2);
    AParcel_writeByteArray(p, uicc, 1);
    AParcel_writeByteArray(p, ese, 1);
    AParcel_writeByte(p, 0x05);
    int32_t ce = AParcel_getDataPosition(p);
    AParcel_setDataPosition(p, cs);
    AParcel_writeInt32(p, ce - cs);

    AParcel_setDataPosition(p, pos);
    NfcConfig got{};
    binder_status_t rc = readNfcConfig(p, &got);
    AParcel_delete(p);
    if (rc != STATUS_OK || !got.v1_1.nfaPollBailOutMode ||
        got.v1_1.presenceCheckAlgorithm != PresenceCheckAlgorithm::ISO_DEP_NAK ||
        got.v1_1.nfaProprietaryCfg.protocol18092Active != 0x80 ||
        got.v1_1.nfaProprietaryCfg.discoveryListenBPrime != 0x88 ||
        got.v1_1.defaultOffHostRoute != 0x10 || got.v1_1.offHostSIMPipeId != 0x16 ||
        got.v1_1.maxIsoDepTransceiveLength != 4096 ||
        got.v1_1.hostWhitelist.size() != 2 || got.offHostRouteUicc.size() != 1 ||
        got.offHostRouteEse.size() != 1 || got.defaultIsoDepRoute != 0x05) {
        std::fprintf(stderr, "[FAIL] readNfcConfig mismatch (rc=%d maxLen=%u isoDep=%u)\n",
                     rc, got.v1_1.maxIsoDepTransceiveLength, got.defaultIsoDepRoute);
        return 1;
    }
    sanitizeHostOnlyNfcConfig(&got);
    if (got.v1_1.defaultRoute != 0x00 || got.v1_1.defaultOffHostRoute != 0x00 ||
        got.v1_1.offHostESEPipeId != 0x00 || got.v1_1.offHostSIMPipeId != 0x00 ||
        got.v1_1.hostWhitelist.size() != 0 || got.offHostRouteUicc.size() != 0 ||
        got.offHostRouteEse.size() != 0 || got.defaultIsoDepRoute != 0x00 ||
        got.v1_1.maxIsoDepTransceiveLength != 4096 ||
        got.v1_1.nfaProprietaryCfg.protocol18092Active != 0x80) {
        std::fprintf(stderr, "[FAIL] sanitizeHostOnlyNfcConfig failed\n");
        return 1;
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--self-test") == 0) {
        if (runNfcWireSelfTest() != 0) return 1;
        sp<INfc> svc = new Nfc12Bridge();
        std::printf("[PASS] oww251 nfc@1.2 -> AIDL INfc V1 bridge instantiated (%p) + NfcConfig/ProtocolDiscoveryConfig wire roundtrip OK\n",
                    svc.get());
        return 0;
    }

    ALOGI("Starting OWW251 HIDL nfc@1.2 -> SM-L705F AIDL INfc V1 bridge");
    ABinderProcess_setThreadPoolMaxThreadCount(2);
    ABinderProcess_startThreadPool();
    android::hardware::configureRpcThreadpool(2, true);
    sp<INfc> service = new Nfc12Bridge();
    if (service->registerAsService("default") != android::OK) {
        ALOGE("Failed to register android.hardware.nfc@1.2::INfc/default");
        return 1;
    }
    ALOGI("Registered android.hardware.nfc@1.2::INfc/default");
    android::hardware::joinRpcThreadpool();
    return 0;
}
