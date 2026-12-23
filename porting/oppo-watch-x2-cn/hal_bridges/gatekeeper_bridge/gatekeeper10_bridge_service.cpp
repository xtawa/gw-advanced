/*
 * HIDL android.hardware.gatekeeper@1.0::IGatekeeper/default -> SM-L705F AIDL IGatekeeper (V1) Bridge
 * Target: China OPPO Watch X2 (OWW251, Android 11) on Galaxy Watch Ultra (SM-L705F, Android 16).
 *
 * Wire format verified directly from SM-L705F /vendor/lib/android.hardware.gatekeeper-V1-ndk.so,
 * android.hardware.security.keymint-V3-ndk.so, and android.hardware.security.secureclock-V1-ndk.so:
 *   Descriptor: "android.hardware.gatekeeper.IGatekeeper"
 *   Instance:   "android.hardware.gatekeeper.IGatekeeper/default"
 *   tx 1 = deleteAllUsers()
 *   tx 2 = deleteUser(int32 uid)
 *   tx 3 = enroll(int32 uid, byte[] curHandle, byte[] curPw, byte[] desiredPw)
 *            -> int32 non_null, GatekeeperEnrollResponse{size, int32 statusCode, int32 timeoutMs,
 *                                                        int64 secureUserId, byte[] data}
 *   tx 4 = verify(int32 uid, int64 challenge, byte[] enrolledHandle, byte[] providedPw)
 *            -> int32 non_null, GatekeeperVerifyResponse{size, int32 statusCode, int32 timeoutMs,
 *                                                        int32 non_null, HardwareAuthToken}
 *   HardwareAuthToken{size, int64 challenge, int64 userId, int64 authenticatorId,
 *                     int32 authenticatorType, int32 non_null, Timestamp{size, int64 ms}, byte[] mac}
 *   Repacked into canonical 69-byte hw_auth_token_t (version=0, BE authenticatorType & timestamp)
 *   for OWW251 Android 11 gatekeeperd!
 */

#define LOG_TAG "oww251-gatekeeper-bridge"

#include <android/binder_ibinder.h>
#include <android/binder_manager.h>
#include <android/binder_parcel.h>
#include <android/binder_status.h>
#include <android/hardware/gatekeeper/1.0/IGatekeeper.h>
#include <endian.h>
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
using android::hardware::gatekeeper::V1_0::GatekeeperResponse;
using android::hardware::gatekeeper::V1_0::GatekeeperStatusCode;
using android::hardware::gatekeeper::V1_0::IGatekeeper;

namespace {

static constexpr const char* kAidlGkInstance = "android.hardware.gatekeeper.IGatekeeper/default";
static constexpr const char* kAidlGkDesc = "android.hardware.gatekeeper.IGatekeeper";
static constexpr transaction_code_t kTxDeleteAllUsers = FIRST_CALL_TRANSACTION + 0; /* 1 */
static constexpr transaction_code_t kTxDeleteUser = FIRST_CALL_TRANSACTION + 1;     /* 2 */
static constexpr transaction_code_t kTxEnroll = FIRST_CALL_TRANSACTION + 2;         /* 3 */
static constexpr transaction_code_t kTxVerify = FIRST_CALL_TRANSACTION + 3;         /* 4 */

/* Standard Android hw_auth_token_t (69 bytes packed) */
struct __attribute__((__packed__)) LegacyHwAuthToken {
    uint8_t version;
    uint64_t challenge;
    uint64_t user_id;
    uint64_t authenticator_id;
    uint32_t authenticator_type; /* network byte order (big-endian) */
    uint64_t timestamp;          /* network byte order (big-endian) */
    uint8_t hmac[32];
};
static_assert(sizeof(LegacyHwAuthToken) == 69, "LegacyHwAuthToken must be 69 bytes");

static bool byteArrayAllocator(void* arrayData, int32_t length, int8_t** outBuffer) {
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
    return AParcel_readByteArray(p, out, byteArrayAllocator);
}

struct AidlEnrollResponse {
    int32_t statusCode = -1;
    int32_t timeoutMs = 0;
    int64_t secureUserId = 0;
    std::vector<uint8_t> data;
};

struct AidlVerifyResponse {
    int32_t statusCode = -1;
    int32_t timeoutMs = 0;
    int64_t challenge = 0;
    int64_t userId = 0;
    int64_t authenticatorId = 0;
    int32_t authenticatorType = 0;
    int64_t timestampMs = 0;
    std::vector<uint8_t> mac;
};

static binder_status_t readEnrollResponse(const AParcel* p, AidlEnrollResponse* out) {
    int32_t non_null = 0;
    binder_status_t rc = AParcel_readInt32(p, &non_null);
    if (rc != STATUS_OK || non_null == 0) return STATUS_BAD_VALUE;
    int32_t start = AParcel_getDataPosition(p);
    int32_t sz = 0;
    rc = AParcel_readInt32(p, &sz);
    if (rc != STATUS_OK || sz < 4) return STATUS_BAD_VALUE;

    if (AParcel_getDataPosition(p) - start < sz) {
        if ((rc = AParcel_readInt32(p, &out->statusCode)) != STATUS_OK) return rc;
    }
    if (AParcel_getDataPosition(p) - start < sz) {
        if ((rc = AParcel_readInt32(p, &out->timeoutMs)) != STATUS_OK) return rc;
    }
    if (AParcel_getDataPosition(p) - start < sz) {
        if ((rc = AParcel_readInt64(p, &out->secureUserId)) != STATUS_OK) return rc;
    }
    if (AParcel_getDataPosition(p) - start < sz) {
        if ((rc = readByteVec(p, &out->data)) != STATUS_OK) return rc;
    }
    AParcel_setDataPosition(p, start + sz);
    return STATUS_OK;
}

static binder_status_t readHardwareAuthToken(const AParcel* p, AidlVerifyResponse* out) {
    int32_t non_null = 0;
    binder_status_t rc = AParcel_readInt32(p, &non_null);
    if (rc != STATUS_OK) return rc;
    if (non_null == 0) return STATUS_OK;

    int32_t start = AParcel_getDataPosition(p);
    int32_t sz = 0;
    rc = AParcel_readInt32(p, &sz);
    if (rc != STATUS_OK || sz < 4) return STATUS_BAD_VALUE;

    if (AParcel_getDataPosition(p) - start < sz) {
        if ((rc = AParcel_readInt64(p, &out->challenge)) != STATUS_OK) return rc;
    }
    if (AParcel_getDataPosition(p) - start < sz) {
        if ((rc = AParcel_readInt64(p, &out->userId)) != STATUS_OK) return rc;
    }
    if (AParcel_getDataPosition(p) - start < sz) {
        if ((rc = AParcel_readInt64(p, &out->authenticatorId)) != STATUS_OK) return rc;
    }
    if (AParcel_getDataPosition(p) - start < sz) {
        if ((rc = AParcel_readInt32(p, &out->authenticatorType)) != STATUS_OK) return rc;
    }
    if (AParcel_getDataPosition(p) - start < sz) {
        int32_t ts_non_null = 0;
        if ((rc = AParcel_readInt32(p, &ts_non_null)) != STATUS_OK) return rc;
        if (ts_non_null != 0) {
            int32_t ts_start = AParcel_getDataPosition(p);
            int32_t ts_sz = 0;
            if ((rc = AParcel_readInt32(p, &ts_sz)) != STATUS_OK || ts_sz < 4) return STATUS_BAD_VALUE;
            if (AParcel_getDataPosition(p) - ts_start < ts_sz) {
                if ((rc = AParcel_readInt64(p, &out->timestampMs)) != STATUS_OK) return rc;
            }
            AParcel_setDataPosition(p, ts_start + ts_sz);
        }
    }
    if (AParcel_getDataPosition(p) - start < sz) {
        if ((rc = readByteVec(p, &out->mac)) != STATUS_OK) return rc;
    }
    AParcel_setDataPosition(p, start + sz);
    return STATUS_OK;
}

static binder_status_t readVerifyResponse(const AParcel* p, AidlVerifyResponse* out) {
    int32_t non_null = 0;
    binder_status_t rc = AParcel_readInt32(p, &non_null);
    if (rc != STATUS_OK || non_null == 0) return STATUS_BAD_VALUE;
    int32_t start = AParcel_getDataPosition(p);
    int32_t sz = 0;
    rc = AParcel_readInt32(p, &sz);
    if (rc != STATUS_OK || sz < 4) return STATUS_BAD_VALUE;

    if (AParcel_getDataPosition(p) - start < sz) {
        if ((rc = AParcel_readInt32(p, &out->statusCode)) != STATUS_OK) return rc;
    }
    if (AParcel_getDataPosition(p) - start < sz) {
        if ((rc = AParcel_readInt32(p, &out->timeoutMs)) != STATUS_OK) return rc;
    }
    if (AParcel_getDataPosition(p) - start < sz) {
        if ((rc = readHardwareAuthToken(p, out)) != STATUS_OK) return rc;
    }
    AParcel_setDataPosition(p, start + sz);
    return STATUS_OK;
}

static GatekeeperStatusCode mapStatus(int32_t code) {
    if (code == 0) return GatekeeperStatusCode::STATUS_OK;
    if (code == 1) return GatekeeperStatusCode::STATUS_REENROLL;
    if (code == -2) return GatekeeperStatusCode::ERROR_RETRY_TIMEOUT;
    return GatekeeperStatusCode::ERROR_GENERAL_FAILURE;
}

static void packLegacyAuthToken(const AidlVerifyResponse& vr, hidl_vec<uint8_t>* out) {
    if (vr.mac.size() < 32) {
        out->resize(0);
        return;
    }
    LegacyHwAuthToken tok{};
    tok.version = 0;
    tok.challenge = static_cast<uint64_t>(vr.challenge);
    tok.user_id = static_cast<uint64_t>(vr.userId);
    tok.authenticator_id = static_cast<uint64_t>(vr.authenticatorId);
    tok.authenticator_type = htobe32(static_cast<uint32_t>(vr.authenticatorType));
    tok.timestamp = htobe64(static_cast<uint64_t>(vr.timestampMs));
    std::memcpy(tok.hmac, vr.mac.data(), 32);
    out->resize(sizeof(tok));
    std::memcpy(out->data(), &tok, sizeof(tok));
}

class Gatekeeper10Bridge : public IGatekeeper {
public:
    Gatekeeper10Bridge() = default;
    ~Gatekeeper10Bridge() override {
        std::lock_guard<std::mutex> lock(mLock);
        if (mAidlBinder) {
            AIBinder_decStrong(mAidlBinder);
            mAidlBinder = nullptr;
        }
    }

    Return<void> enroll(uint32_t uid,
                        const hidl_vec<uint8_t>& currentPasswordHandle,
                        const hidl_vec<uint8_t>& currentPassword,
                        const hidl_vec<uint8_t>& desiredPassword,
                        enroll_cb _hidl_cb) override {
        GatekeeperResponse rsp{};
        rsp.code = GatekeeperStatusCode::ERROR_GENERAL_FAILURE;

        AIBinder* binder = getAidlGatekeeper();
        if (!binder) {
            _hidl_cb(rsp);
            return Void();
        }
        AParcel* in = nullptr;
        AParcel* out = nullptr;
        if (AIBinder_prepareTransaction(binder, &in) != STATUS_OK || !in) {
            AIBinder_decStrong(binder);
            _hidl_cb(rsp);
            return Void();
        }
        binder_status_t st = AParcel_writeInt32(in, static_cast<int32_t>(uid));
        if (st == STATUS_OK) {
            st = AParcel_writeByteArray(in, reinterpret_cast<const int8_t*>(currentPasswordHandle.data()),
                                        static_cast<int32_t>(currentPasswordHandle.size()));
        }
        if (st == STATUS_OK) {
            st = AParcel_writeByteArray(in, reinterpret_cast<const int8_t*>(currentPassword.data()),
                                        static_cast<int32_t>(currentPassword.size()));
        }
        if (st == STATUS_OK) {
            st = AParcel_writeByteArray(in, reinterpret_cast<const int8_t*>(desiredPassword.data()),
                                        static_cast<int32_t>(desiredPassword.size()));
        }
        if (st != STATUS_OK) {
            AParcel_delete(in);
            AIBinder_decStrong(binder);
            _hidl_cb(rsp);
            return Void();
        }

        st = AIBinder_transact(binder, kTxEnroll, &in, &out, 0);
        AIBinder_decStrong(binder);
        if (st != STATUS_OK || !out) {
            if (out) AParcel_delete(out);
            resetBinder();
            _hidl_cb(rsp);
            return Void();
        }
        AStatus* status = nullptr;
        if (AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) {
            AidlEnrollResponse er{};
            if (readEnrollResponse(out, &er) == STATUS_OK) {
                rsp.code = mapStatus(er.statusCode);
                rsp.timeout = static_cast<uint32_t>(er.timeoutMs > 0 ? er.timeoutMs : 0);
                rsp.data.setToExternal(er.data.data(), er.data.size());
                if (status) AStatus_delete(status);
                AParcel_delete(out);
                _hidl_cb(rsp);
                return Void();
            }
        }
        if (status) AStatus_delete(status);
        AParcel_delete(out);
        _hidl_cb(rsp);
        return Void();
    }

    Return<void> verify(uint32_t uid,
                        uint64_t challenge,
                        const hidl_vec<uint8_t>& enrolledPasswordHandle,
                        const hidl_vec<uint8_t>& providedPassword,
                        verify_cb _hidl_cb) override {
        GatekeeperResponse rsp{};
        rsp.code = GatekeeperStatusCode::ERROR_GENERAL_FAILURE;

        AIBinder* binder = getAidlGatekeeper();
        if (!binder) {
            _hidl_cb(rsp);
            return Void();
        }
        AParcel* in = nullptr;
        AParcel* out = nullptr;
        if (AIBinder_prepareTransaction(binder, &in) != STATUS_OK || !in) {
            AIBinder_decStrong(binder);
            _hidl_cb(rsp);
            return Void();
        }
        binder_status_t st = AParcel_writeInt32(in, static_cast<int32_t>(uid));
        if (st == STATUS_OK) st = AParcel_writeInt64(in, static_cast<int64_t>(challenge));
        if (st == STATUS_OK) {
            st = AParcel_writeByteArray(in, reinterpret_cast<const int8_t*>(enrolledPasswordHandle.data()),
                                        static_cast<int32_t>(enrolledPasswordHandle.size()));
        }
        if (st == STATUS_OK) {
            st = AParcel_writeByteArray(in, reinterpret_cast<const int8_t*>(providedPassword.data()),
                                        static_cast<int32_t>(providedPassword.size()));
        }
        if (st != STATUS_OK) {
            AParcel_delete(in);
            AIBinder_decStrong(binder);
            _hidl_cb(rsp);
            return Void();
        }

        st = AIBinder_transact(binder, kTxVerify, &in, &out, 0);
        AIBinder_decStrong(binder);
        if (st != STATUS_OK || !out) {
            if (out) AParcel_delete(out);
            resetBinder();
            _hidl_cb(rsp);
            return Void();
        }
        AStatus* status = nullptr;
        if (AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) {
            AidlVerifyResponse vr{};
            if (readVerifyResponse(out, &vr) == STATUS_OK) {
                rsp.code = mapStatus(vr.statusCode);
                rsp.timeout = static_cast<uint32_t>(vr.timeoutMs > 0 ? vr.timeoutMs : 0);
                if (rsp.code == GatekeeperStatusCode::STATUS_OK ||
                    rsp.code == GatekeeperStatusCode::STATUS_REENROLL) {
                    packLegacyAuthToken(vr, &rsp.data);
                }
            }
        }
        if (status) AStatus_delete(status);
        AParcel_delete(out);
        _hidl_cb(rsp);
        return Void();
    }

    Return<void> deleteUser(uint32_t uid, deleteUser_cb _hidl_cb) override {
        GatekeeperResponse rsp{};
        rsp.code = GatekeeperStatusCode::ERROR_GENERAL_FAILURE;
        AIBinder* binder = getAidlGatekeeper();
        if (!binder) {
            _hidl_cb(rsp);
            return Void();
        }
        AParcel* in = nullptr;
        AParcel* out = nullptr;
        if (AIBinder_prepareTransaction(binder, &in) == STATUS_OK && in &&
            AParcel_writeInt32(in, static_cast<int32_t>(uid)) == STATUS_OK &&
            AIBinder_transact(binder, kTxDeleteUser, &in, &out, 0) == STATUS_OK && out) {
            AStatus* status = nullptr;
            if (AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) {
                rsp.code = GatekeeperStatusCode::STATUS_OK;
            }
            if (status) AStatus_delete(status);
        } else if (in) {
            AParcel_delete(in);
        }
        if (out) AParcel_delete(out);
        AIBinder_decStrong(binder);
        _hidl_cb(rsp);
        return Void();
    }

    Return<void> deleteAllUsers(deleteAllUsers_cb _hidl_cb) override {
        GatekeeperResponse rsp{};
        rsp.code = GatekeeperStatusCode::ERROR_GENERAL_FAILURE;
        AIBinder* binder = getAidlGatekeeper();
        if (!binder) {
            _hidl_cb(rsp);
            return Void();
        }
        AParcel* in = nullptr;
        AParcel* out = nullptr;
        if (AIBinder_prepareTransaction(binder, &in) == STATUS_OK && in &&
            AIBinder_transact(binder, kTxDeleteAllUsers, &in, &out, 0) == STATUS_OK && out) {
            AStatus* status = nullptr;
            if (AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) {
                rsp.code = GatekeeperStatusCode::STATUS_OK;
            }
            if (status) AStatus_delete(status);
        } else if (in) {
            AParcel_delete(in);
        }
        if (out) AParcel_delete(out);
        AIBinder_decStrong(binder);
        _hidl_cb(rsp);
        return Void();
    }

private:
    AIBinder* getAidlGatekeeper() {
        std::lock_guard<std::mutex> lock(mLock);
        if (mAidlBinder && AIBinder_isAlive(mAidlBinder)) {
            AIBinder_incStrong(mAidlBinder);
            return mAidlBinder;
        }
        if (mAidlBinder) {
            AIBinder_decStrong(mAidlBinder);
            mAidlBinder = nullptr;
        }
        for (int attempt = 0; attempt < 20; attempt++) {
            AIBinder* b = AServiceManager_checkService(kAidlGkInstance);
            if (b) {
                static AIBinder_Class* cls = AIBinder_Class_define(
                    kAidlGkDesc,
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
            usleep(100000);
        }
        return nullptr;
    }

    void resetBinder() {
        std::lock_guard<std::mutex> lock(mLock);
        if (mAidlBinder) {
            AIBinder_decStrong(mAidlBinder);
            mAidlBinder = nullptr;
        }
    }

    std::mutex mLock;
    AIBinder* mAidlBinder = nullptr;
};

static int runGatekeeperWireSelfTest() {
    using fn_create = AParcel* (*)(void);
    auto create_fn = reinterpret_cast<fn_create>(dlsym(RTLD_DEFAULT, "AParcel_create"));
    AParcel* p = create_fn ? create_fn() : nullptr;
    if (!p) {
        std::fprintf(stderr, "[FAIL] AParcel_create unavailable\n");
        return 1;
    }

    /* 1. Enroll response wire roundtrip */
    int32_t pos = AParcel_getDataPosition(p);
    const uint8_t handle_bytes[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    AParcel_writeInt32(p, 1);
    int32_t s = AParcel_getDataPosition(p);
    AParcel_writeInt32(p, 0);
    AParcel_writeInt32(p, 0); /* STATUS_OK */
    AParcel_writeInt32(p, 0); /* timeoutMs */
    AParcel_writeInt64(p, 0x1122334455667788LL);
    AParcel_writeByteArray(p, reinterpret_cast<const int8_t*>(handle_bytes), 8);
    int32_t e = AParcel_getDataPosition(p);
    AParcel_setDataPosition(p, s);
    AParcel_writeInt32(p, e - s);
    AParcel_setDataPosition(p, pos);

    AidlEnrollResponse er{};
    if (readEnrollResponse(p, &er) != STATUS_OK || er.statusCode != 0 ||
        er.secureUserId != 0x1122334455667788LL || er.data.size() != 8 || er.data[7] != 8) {
        std::fprintf(stderr, "[FAIL] readEnrollResponse mismatch\n");
        AParcel_delete(p);
        return 1;
    }

    /* 2. Verify response with nested HardwareAuthToken + Timestamp -> 69B hw_auth_token_t */
    AParcel_setDataPosition(p, pos);
    uint8_t mac[32];
    for (int i = 0; i < 32; i++) mac[i] = static_cast<uint8_t>(0xA0 + i);
    AParcel_writeInt32(p, 1); /* VerifyResponse non_null */
    int32_t vs = AParcel_getDataPosition(p);
    AParcel_writeInt32(p, 0);
    AParcel_writeInt32(p, 0); /* STATUS_OK */
    AParcel_writeInt32(p, 0); /* timeoutMs */
    AParcel_writeInt32(p, 1); /* HardwareAuthToken non_null */
    int32_t hs = AParcel_getDataPosition(p);
    AParcel_writeInt32(p, 0);
    AParcel_writeInt64(p, 0x0102030405060708LL); /* challenge */
    AParcel_writeInt64(p, 0x1112131415161718LL); /* userId */
    AParcel_writeInt64(p, 0x2122232425262728LL); /* authenticatorId */
    AParcel_writeInt32(p, 1);                    /* PASSWORD */
    AParcel_writeInt32(p, 1);                    /* Timestamp non_null */
    int32_t ts = AParcel_getDataPosition(p);
    AParcel_writeInt32(p, 0);
    AParcel_writeInt64(p, 9876543210LL);
    int32_t te = AParcel_getDataPosition(p);
    AParcel_setDataPosition(p, ts);
    AParcel_writeInt32(p, te - ts);
    AParcel_setDataPosition(p, te);
    AParcel_writeByteArray(p, reinterpret_cast<const int8_t*>(mac), 32);
    int32_t he = AParcel_getDataPosition(p);
    AParcel_setDataPosition(p, hs);
    AParcel_writeInt32(p, he - hs);
    AParcel_setDataPosition(p, he);
    int32_t ve = AParcel_getDataPosition(p);
    AParcel_setDataPosition(p, vs);
    AParcel_writeInt32(p, ve - vs);

    AParcel_setDataPosition(p, pos);
    AidlVerifyResponse vr{};
    if (readVerifyResponse(p, &vr) != STATUS_OK || vr.challenge != 0x0102030405060708LL ||
        vr.timestampMs != 9876543210LL || vr.mac.size() != 32 || vr.mac[31] != 0xBF) {
        std::fprintf(stderr, "[FAIL] readVerifyResponse mismatch\n");
        AParcel_delete(p);
        return 1;
    }
    hidl_vec<uint8_t> legacy_tok;
    packLegacyAuthToken(vr, &legacy_tok);
    AParcel_delete(p);
    if (legacy_tok.size() != 69) {
        std::fprintf(stderr, "[FAIL] packed legacy hw_auth_token size=%zu want=69\n", legacy_tok.size());
        return 1;
    }
    const auto* t = reinterpret_cast<const LegacyHwAuthToken*>(legacy_tok.data());
    if (t->version != 0 || be32toh(t->authenticator_type) != 1 || be64toh(t->timestamp) != 9876543210ULL ||
        t->hmac[0] != 0xA0 || t->hmac[31] != 0xBF) {
        std::fprintf(stderr, "[FAIL] packed LegacyHwAuthToken field mismatch\n");
        return 1;
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--self-test") == 0) {
        if (runGatekeeperWireSelfTest() != 0) return 1;
        sp<IGatekeeper> svc = new Gatekeeper10Bridge();
        std::printf("[PASS] oww251 gatekeeper@1.0 -> AIDL IGatekeeper V1 bridge instantiated (%p) + Enroll/Verify+HardwareAuthToken(69B) wire roundtrip OK\n",
                    svc.get());
        return 0;
    }

    ALOGI("Starting OWW251 HIDL gatekeeper@1.0 -> SM-L705F AIDL IGatekeeper V1 bridge");
    android::hardware::configureRpcThreadpool(2, true);
    sp<IGatekeeper> service = new Gatekeeper10Bridge();
    if (service->registerAsService("default") != android::OK) {
        ALOGE("Failed to register android.hardware.gatekeeper@1.0::IGatekeeper/default");
        return 1;
    }
    ALOGI("Registered android.hardware.gatekeeper@1.0::IGatekeeper/default");
    android::hardware::joinRpcThreadpool();
    return 0;
}
