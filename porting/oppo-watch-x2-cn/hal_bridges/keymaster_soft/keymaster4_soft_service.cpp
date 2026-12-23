/*
 * Self-contained Software HIDL android.hardware.keymaster@4.0::IKeymasterDevice/default
 * backed by OWW251's BoringSSL (libcrypto.so) AES-256-GCM & HMAC-SHA256.
 *
 * Purpose:
 *   SM-L705F ships AIDL KeyMint V3 only (no HIDL keymaster@3.0/4.0/4.1).
 *   OWW251 (Android 11) `wait_for_keymaster` and `vold` require HIDL keymaster@4.0
 *   to mount DSU `userdata_gsi` (isolated under /metadata/vold/metadata_encryption/dsu/).
 *   This service provides standard software KM4 AES-256-GCM key generation, sealing,
 *   unsealing, and HMAC-SHA256 operations using OWW251's native BoringSSL libcrypto.so,
 *   so stock `wait_for_keymaster` and `vold` succeed without touching stock /data or
 *   requiring an init_boot patch.
 */

#define LOG_TAG "oww251-keymaster4-soft"

#include <android/hardware/keymaster/4.0/IKeymasterDevice.h>
#include <hidl/HidlTransportSupport.h>
#include <log/log.h>

#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/mem.h>
#include <openssl/rand.h>
#include <openssl/sha.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

using android::sp;
using android::hardware::hidl_string;
using android::hardware::hidl_vec;
using android::hardware::Return;
using android::hardware::Void;
using namespace android::hardware::keymaster::V4_0;

namespace {

static constexpr uint32_t kBlobMagic = 0x344D4B57; /* "WKM4" */

struct SoftKeyBlobHeader {
    uint32_t magic;
    uint32_t algo;      /* Algorithm::AES or HMAC */
    uint32_t key_len;   /* 16 / 32 bytes */
    uint32_t app_id_len;
};

struct ActiveOperation {
    KeyPurpose purpose;
    uint32_t algo;
    std::vector<uint8_t> key;
    std::vector<uint8_t> nonce;
    std::vector<uint8_t> aad;
    std::vector<uint8_t> buffer;
    uint32_t mac_len_bytes;
};

static bool findBlobTag(const hidl_vec<KeyParameter>& params, Tag tag, std::vector<uint8_t>* out) {
    for (const auto& p : params) {
        if (p.tag == tag) {
            out->assign(p.blob.begin(), p.blob.end());
            return true;
        }
    }
    return false;
}

static bool findIntTag(const hidl_vec<KeyParameter>& params, Tag tag, uint32_t* out) {
    for (const auto& p : params) {
        if (p.tag == tag) {
            *out = p.f.integer;
            return true;
        }
    }
    return false;
}

static bool findAlgoTag(const hidl_vec<KeyParameter>& params, Algorithm* out) {
    for (const auto& p : params) {
        if (p.tag == Tag::ALGORITHM) {
            *out = p.f.algorithm;
            return true;
        }
    }
    return false;
}

static bool parseKeyBlob(const hidl_vec<uint8_t>& blob,
                         uint32_t* algo,
                         std::vector<uint8_t>* key,
                         std::vector<uint8_t>* app_id) {
    if (blob.size() < sizeof(SoftKeyBlobHeader)) return false;
    SoftKeyBlobHeader hdr{};
    std::memcpy(&hdr, blob.data(), sizeof(hdr));
    if (hdr.magic != kBlobMagic) return false;
    if (hdr.key_len == 0 || hdr.key_len > 64 || hdr.app_id_len > 4096) return false;
    if (blob.size() != sizeof(hdr) + hdr.key_len + hdr.app_id_len) return false;
    *algo = hdr.algo;
    const uint8_t* p = blob.data() + sizeof(hdr);
    key->assign(p, p + hdr.key_len);
    p += hdr.key_len;
    app_id->assign(p, p + hdr.app_id_len);
    return true;
}

static hidl_vec<uint8_t> makeKeyBlob(uint32_t algo,
                                     const std::vector<uint8_t>& key,
                                     const std::vector<uint8_t>& app_id) {
    SoftKeyBlobHeader hdr{};
    hdr.magic = kBlobMagic;
    hdr.algo = algo;
    hdr.key_len = static_cast<uint32_t>(key.size());
    hdr.app_id_len = static_cast<uint32_t>(app_id.size());
    hidl_vec<uint8_t> out;
    out.resize(sizeof(hdr) + key.size() + app_id.size());
    std::memcpy(out.data(), &hdr, sizeof(hdr));
    std::memcpy(out.data() + sizeof(hdr), key.data(), key.size());
    if (!app_id.empty()) {
        std::memcpy(out.data() + sizeof(hdr) + key.size(), app_id.data(), app_id.size());
    }
    return out;
}

class SoftKeymaster4Device : public IKeymasterDevice {
public:
    SoftKeymaster4Device() {
        RAND_bytes(mHmacNonce, sizeof(mHmacNonce));
    }

    Return<void> getHardwareInfo(getHardwareInfo_cb _hidl_cb) override {
        _hidl_cb(SecurityLevel::SOFTWARE, "oww251-soft-keymaster4", "GW-Advanced");
        return Void();
    }

    Return<void> getHmacSharingParameters(getHmacSharingParameters_cb _hidl_cb) override {
        HmacSharingParameters params{};
        params.seed.resize(0);
        for (size_t i = 0; i < 32; i++) params.nonce[i] = mHmacNonce[i];
        _hidl_cb(ErrorCode::OK, params);
        return Void();
    }

    Return<void> computeSharedHmac(const hidl_vec<HmacSharingParameters>& params,
                                   computeSharedHmac_cb _hidl_cb) override {
        SHA256_CTX ctx;
        SHA256_Init(&ctx);
        for (const auto& p : params) {
            if (p.seed.size() > 0) SHA256_Update(&ctx, p.seed.data(), p.seed.size());
            SHA256_Update(&ctx, p.nonce.data(), p.nonce.size());
        }
        uint8_t key[32];
        SHA256_Final(key, &ctx);

        const char* check_str = "Keymaster HMAC Verification";
        unsigned int out_len = 0;
        uint8_t mac[32];
        HMAC(EVP_sha256(), key, sizeof(key),
             reinterpret_cast<const uint8_t*>(check_str), std::strlen(check_str),
             mac, &out_len);
        hidl_vec<uint8_t> check;
        check.setToExternal(mac, out_len);
        _hidl_cb(ErrorCode::OK, check);
        return Void();
    }

    Return<void> verifyAuthorization(uint64_t operationHandle,
                                     const hidl_vec<KeyParameter>& parametersToVerify,
                                     const HardwareAuthToken& authToken,
                                     verifyAuthorization_cb _hidl_cb) override {
        (void)operationHandle;
        (void)parametersToVerify;
        (void)authToken;
        VerificationToken tok{};
        tok.challenge = operationHandle;
        tok.securityLevel = SecurityLevel::SOFTWARE;
        _hidl_cb(ErrorCode::OK, tok);
        return Void();
    }

    Return<ErrorCode> addRngEntropy(const hidl_vec<uint8_t>& data) override {
        if (data.size() > 0) {
            RAND_seed(data.data(), static_cast<int>(data.size()));
        }
        return ErrorCode::OK;
    }

    Return<void> generateKey(const hidl_vec<KeyParameter>& keyParams,
                             generateKey_cb _hidl_cb) override {
        Algorithm algo = Algorithm::AES;
        findAlgoTag(keyParams, &algo);
        uint32_t key_bits = 256;
        findIntTag(keyParams, Tag::KEY_SIZE, &key_bits);
        if (key_bits != 128 && key_bits != 192 && key_bits != 256) key_bits = 256;

        std::vector<uint8_t> key(key_bits / 8);
        if (RAND_bytes(key.data(), static_cast<int>(key.size())) != 1) {
            _hidl_cb(ErrorCode::UNKNOWN_ERROR, {}, {});
            return Void();
        }
        std::vector<uint8_t> app_id;
        findBlobTag(keyParams, Tag::APPLICATION_ID, &app_id);

        hidl_vec<uint8_t> blob = makeKeyBlob(static_cast<uint32_t>(algo), key, app_id);
        KeyCharacteristics kc{};
        kc.softwareEnforced = keyParams;
        _hidl_cb(ErrorCode::OK, blob, kc);
        return Void();
    }

    Return<void> importKey(const hidl_vec<KeyParameter>& keyParams,
                           KeyFormat keyFormat,
                           const hidl_vec<uint8_t>& keyData,
                           importKey_cb _hidl_cb) override {
        (void)keyFormat;
        Algorithm algo = Algorithm::AES;
        findAlgoTag(keyParams, &algo);
        std::vector<uint8_t> key(keyData.begin(), keyData.end());
        if (key.empty() || key.size() > 64) {
            _hidl_cb(ErrorCode::INVALID_ARGUMENT, {}, {});
            return Void();
        }
        std::vector<uint8_t> app_id;
        findBlobTag(keyParams, Tag::APPLICATION_ID, &app_id);
        hidl_vec<uint8_t> blob = makeKeyBlob(static_cast<uint32_t>(algo), key, app_id);
        KeyCharacteristics kc{};
        kc.softwareEnforced = keyParams;
        _hidl_cb(ErrorCode::OK, blob, kc);
        return Void();
    }

    Return<void> importWrappedKey(const hidl_vec<uint8_t>&,
                                  const hidl_vec<uint8_t>&,
                                  const hidl_vec<uint8_t>&,
                                  const hidl_vec<KeyParameter>&,
                                  uint64_t,
                                  uint64_t,
                                  importWrappedKey_cb _hidl_cb) override {
        _hidl_cb(ErrorCode::UNIMPLEMENTED, {}, {});
        return Void();
    }

    Return<void> getKeyCharacteristics(const hidl_vec<uint8_t>& keyBlob,
                                       const hidl_vec<uint8_t>& clientId,
                                       const hidl_vec<uint8_t>& appData,
                                       getKeyCharacteristics_cb _hidl_cb) override {
        (void)appData;
        uint32_t algo = 0;
        std::vector<uint8_t> key, app_id;
        if (!parseKeyBlob(keyBlob, &algo, &key, &app_id)) {
            _hidl_cb(ErrorCode::INVALID_KEY_BLOB, {});
            return Void();
        }
        if (!app_id.empty() &&
            (clientId.size() != app_id.size() || std::memcmp(clientId.data(), app_id.data(), app_id.size()) != 0)) {
            _hidl_cb(ErrorCode::INVALID_KEY_BLOB, {});
            return Void();
        }
        KeyCharacteristics kc{};
        _hidl_cb(ErrorCode::OK, kc);
        return Void();
    }

    Return<void> exportKey(KeyFormat,
                           const hidl_vec<uint8_t>&,
                           const hidl_vec<uint8_t>&,
                           const hidl_vec<uint8_t>&,
                           exportKey_cb _hidl_cb) override {
        _hidl_cb(ErrorCode::UNSUPPORTED_KEY_FORMAT, {});
        return Void();
    }

    Return<void> attestKey(const hidl_vec<uint8_t>&,
                           const hidl_vec<KeyParameter>&,
                           attestKey_cb _hidl_cb) override {
        _hidl_cb(ErrorCode::UNIMPLEMENTED, {});
        return Void();
    }

    Return<void> upgradeKey(const hidl_vec<uint8_t>& keyBlobToUpgrade,
                            const hidl_vec<KeyParameter>& upgradeParams,
                            upgradeKey_cb _hidl_cb) override {
        (void)upgradeParams;
        _hidl_cb(ErrorCode::OK, keyBlobToUpgrade);
        return Void();
    }

    Return<ErrorCode> deleteKey(const hidl_vec<uint8_t>&) override { return ErrorCode::OK; }
    Return<ErrorCode> deleteAllKeys() override { return ErrorCode::OK; }
    Return<ErrorCode> destroyAttestationIds() override { return ErrorCode::OK; }

    Return<void> begin(KeyPurpose purpose,
                       const hidl_vec<uint8_t>& keyBlob,
                       const hidl_vec<KeyParameter>& inParams,
                       const HardwareAuthToken&,
                       begin_cb _hidl_cb) override {
        uint32_t algo = 0;
        std::vector<uint8_t> key, app_id;
        if (!parseKeyBlob(keyBlob, &algo, &key, &app_id)) {
            _hidl_cb(ErrorCode::INVALID_KEY_BLOB, {}, 0);
            return Void();
        }

        std::vector<uint8_t> caller_app_id;
        findBlobTag(inParams, Tag::APPLICATION_ID, &caller_app_id);
        if (!app_id.empty() && caller_app_id != app_id) {
            _hidl_cb(ErrorCode::INVALID_KEY_BLOB, {}, 0);
            return Void();
        }

        ActiveOperation op{};
        op.purpose = purpose;
        op.algo = algo;
        op.key = std::move(key);
        uint32_t mac_bits = 128;
        findIntTag(inParams, Tag::MAC_LENGTH, &mac_bits);
        op.mac_len_bytes = mac_bits / 8;
        if (op.mac_len_bytes == 0 || op.mac_len_bytes > 32) op.mac_len_bytes = 16;

        findBlobTag(inParams, Tag::ASSOCIATED_DATA, &op.aad);

        hidl_vec<KeyParameter> out_params;
        if (algo == static_cast<uint32_t>(Algorithm::AES)) {
            if (!findBlobTag(inParams, Tag::NONCE, &op.nonce)) {
                if (purpose == KeyPurpose::ENCRYPT) {
                    op.nonce.resize(12);
                    RAND_bytes(op.nonce.data(), 12);
                    out_params.resize(1);
                    out_params[0].tag = Tag::NONCE;
                    out_params[0].blob = op.nonce;
                } else {
                    _hidl_cb(ErrorCode::INVALID_NONCE, {}, 0);
                    return Void();
                }
            }
        }

        uint64_t handle = 0;
        {
            std::lock_guard<std::mutex> lock(mLock);
            handle = ++mNextHandle;
            mOps[handle] = std::move(op);
        }
        _hidl_cb(ErrorCode::OK, out_params, handle);
        return Void();
    }

    Return<void> update(uint64_t operationHandle,
                        const hidl_vec<KeyParameter>& inParams,
                        const hidl_vec<uint8_t>& input,
                        const HardwareAuthToken&,
                        const VerificationToken&,
                        update_cb _hidl_cb) override {
        std::lock_guard<std::mutex> lock(mLock);
        auto it = mOps.find(operationHandle);
        if (it == mOps.end()) {
            _hidl_cb(ErrorCode::INVALID_OPERATION_HANDLE, 0, {}, {});
            return Void();
        }
        std::vector<uint8_t> aad;
        if (findBlobTag(inParams, Tag::ASSOCIATED_DATA, &aad)) {
            it->second.aad.insert(it->second.aad.end(), aad.begin(), aad.end());
        }
        if (input.size() > 0) {
            it->second.buffer.insert(it->second.buffer.end(), input.begin(), input.end());
        }
        _hidl_cb(ErrorCode::OK, static_cast<uint32_t>(input.size()), {}, {});
        return Void();
    }

    Return<void> finish(uint64_t operationHandle,
                        const hidl_vec<KeyParameter>& inParams,
                        const hidl_vec<uint8_t>& input,
                        const hidl_vec<uint8_t>& signature,
                        const HardwareAuthToken&,
                        const VerificationToken&,
                        finish_cb _hidl_cb) override {
        ActiveOperation op{};
        {
            std::lock_guard<std::mutex> lock(mLock);
            auto it = mOps.find(operationHandle);
            if (it == mOps.end()) {
                _hidl_cb(ErrorCode::INVALID_OPERATION_HANDLE, {}, {});
                return Void();
            }
            op = std::move(it->second);
            mOps.erase(it);
        }

        std::vector<uint8_t> aad;
        if (findBlobTag(inParams, Tag::ASSOCIATED_DATA, &aad)) {
            op.aad.insert(op.aad.end(), aad.begin(), aad.end());
        }
        if (input.size() > 0) {
            op.buffer.insert(op.buffer.end(), input.begin(), input.end());
        }

        if (op.algo == static_cast<uint32_t>(Algorithm::HMAC)) {
            uint8_t mac[32];
            unsigned int mac_len = 0;
            HMAC(EVP_sha256(), op.key.data(), static_cast<int>(op.key.size()),
                 op.buffer.data(), op.buffer.size(), mac, &mac_len);
            if (op.purpose == KeyPurpose::SIGN) {
                hidl_vec<uint8_t> out;
                out.setToExternal(mac, mac_len);
                _hidl_cb(ErrorCode::OK, {}, out);
            } else {
                bool match = (signature.size() == mac_len &&
                              CRYPTO_memcmp(signature.data(), mac, mac_len) == 0);
                _hidl_cb(match ? ErrorCode::OK : ErrorCode::VERIFICATION_FAILED, {}, {});
            }
            return Void();
        }

        /* AES-GCM (128 / 192 / 256) */
        const EVP_CIPHER* cipher = EVP_aes_256_gcm();
        if (op.key.size() == 16) cipher = EVP_aes_128_gcm();
        else if (op.key.size() == 24) cipher = EVP_aes_192_gcm();

        EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
        if (!ctx) {
            _hidl_cb(ErrorCode::MEMORY_ALLOCATION_FAILED, {}, {});
            return Void();
        }

        std::vector<uint8_t> out_bytes;
        ErrorCode err = ErrorCode::OK;

        if (op.purpose == KeyPurpose::ENCRYPT) {
            out_bytes.resize(op.buffer.size() + op.mac_len_bytes);
            int len1 = 0, len2 = 0;
            bool ok = EVP_EncryptInit_ex(ctx, cipher, nullptr, nullptr, nullptr) == 1 &&
                      EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(op.nonce.size()), nullptr) == 1 &&
                      EVP_EncryptInit_ex(ctx, nullptr, nullptr, op.key.data(), op.nonce.data()) == 1;
            if (ok && !op.aad.empty()) {
                int aad_out = 0;
                ok = EVP_EncryptUpdate(ctx, nullptr, &aad_out, op.aad.data(), static_cast<int>(op.aad.size())) == 1;
            }
            if (ok && !op.buffer.empty()) {
                ok = EVP_EncryptUpdate(ctx, out_bytes.data(), &len1, op.buffer.data(), static_cast<int>(op.buffer.size())) == 1;
            }
            if (ok) {
                ok = EVP_EncryptFinal_ex(ctx, out_bytes.data() + len1, &len2) == 1;
            }
            if (ok) {
                ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_GET_TAG, static_cast<int>(op.mac_len_bytes),
                                         out_bytes.data() + len1 + len2) == 1;
            }
            if (ok) {
                out_bytes.resize(static_cast<size_t>(len1 + len2) + op.mac_len_bytes);
            } else {
                err = ErrorCode::UNKNOWN_ERROR;
            }
        } else if (op.purpose == KeyPurpose::DECRYPT) {
            if (op.buffer.size() < op.mac_len_bytes) {
                err = ErrorCode::VERIFICATION_FAILED;
            } else {
                size_t ct_len = op.buffer.size() - op.mac_len_bytes;
                out_bytes.resize(ct_len);
                int len1 = 0, len2 = 0;
                bool ok = EVP_DecryptInit_ex(ctx, cipher, nullptr, nullptr, nullptr) == 1 &&
                          EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_IVLEN, static_cast<int>(op.nonce.size()), nullptr) == 1 &&
                          EVP_DecryptInit_ex(ctx, nullptr, nullptr, op.key.data(), op.nonce.data()) == 1;
                if (ok && !op.aad.empty()) {
                    int aad_out = 0;
                    ok = EVP_DecryptUpdate(ctx, nullptr, &aad_out, op.aad.data(), static_cast<int>(op.aad.size())) == 1;
                }
                if (ok && ct_len > 0) {
                    ok = EVP_DecryptUpdate(ctx, out_bytes.data(), &len1, op.buffer.data(), static_cast<int>(ct_len)) == 1;
                }
                if (ok) {
                    ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_GCM_SET_TAG, static_cast<int>(op.mac_len_bytes),
                                             const_cast<uint8_t*>(op.buffer.data() + ct_len)) == 1;
                }
                if (ok) {
                    ok = EVP_DecryptFinal_ex(ctx, out_bytes.data() + len1, &len2) == 1;
                }
                if (ok) {
                    out_bytes.resize(static_cast<size_t>(len1 + len2));
                } else {
                    err = ErrorCode::VERIFICATION_FAILED;
                }
            }
        } else {
            err = ErrorCode::UNSUPPORTED_PURPOSE;
        }

        EVP_CIPHER_CTX_free(ctx);

        hidl_vec<uint8_t> hidl_out;
        if (err == ErrorCode::OK && !out_bytes.empty()) {
            hidl_out = out_bytes;
        }
        _hidl_cb(err, {}, hidl_out);
        return Void();
    }

    Return<ErrorCode> abort(uint64_t operationHandle) override {
        std::lock_guard<std::mutex> lock(mLock);
        mOps.erase(operationHandle);
        return ErrorCode::OK;
    }

private:
    uint8_t mHmacNonce[32]{};
    std::mutex mLock;
    uint64_t mNextHandle = 100;
    std::map<uint64_t, ActiveOperation> mOps;
};

static int runSelfTest() {
    sp<SoftKeymaster4Device> km = new SoftKeymaster4Device();

    hidl_vec<KeyParameter> params;
    params.resize(2);
    params[0].tag = Tag::ALGORITHM;
    params[0].f.algorithm = Algorithm::AES;
    params[1].tag = Tag::KEY_SIZE;
    params[1].f.integer = 256;

    ErrorCode gen_err = ErrorCode::UNKNOWN_ERROR;
    hidl_vec<uint8_t> blob;
    km->generateKey(params, [&](ErrorCode e, const hidl_vec<uint8_t>& b, const KeyCharacteristics&) {
        gen_err = e;
        blob = b;
    });
    if (gen_err != ErrorCode::OK || blob.size() < 48) {
        std::fprintf(stderr, "[FAIL] KM4 generateKey err=%d\n", static_cast<int>(gen_err));
        return 1;
    }

    /* Encrypt */
    uint64_t h = 0;
    hidl_vec<uint8_t> nonce;
    km->begin(KeyPurpose::ENCRYPT, blob, {}, {},
              [&](ErrorCode e, const hidl_vec<KeyParameter>& outp, uint64_t handle) {
                  gen_err = e;
                  h = handle;
                  for (const auto& p : outp) {
                      if (p.tag == Tag::NONCE) nonce = p.blob;
                  }
              });
    if (gen_err != ErrorCode::OK || nonce.size() != 12) return 2;

    const char* msg = "OWW251-SM-L705F-DSU-FBE-KeyTest";
    hidl_vec<uint8_t> pt;
    pt.resize(std::strlen(msg));
    std::memcpy(pt.data(), msg, pt.size());

    hidl_vec<uint8_t> ct;
    km->finish(h, {}, pt, {}, {}, {}, [&](ErrorCode e, const hidl_vec<KeyParameter>&, const hidl_vec<uint8_t>& out) {
        gen_err = e;
        ct = out;
    });
    if (gen_err != ErrorCode::OK || ct.size() != pt.size() + 16) return 3;

    /* Decrypt */
    hidl_vec<KeyParameter> dec_params;
    dec_params.resize(1);
    dec_params[0].tag = Tag::NONCE;
    dec_params[0].blob = nonce;

    km->begin(KeyPurpose::DECRYPT, blob, dec_params, {},
              [&](ErrorCode e, const hidl_vec<KeyParameter>&, uint64_t handle) {
                  gen_err = e;
                  h = handle;
              });
    if (gen_err != ErrorCode::OK) return 4;

    hidl_vec<uint8_t> recovered;
    km->finish(h, {}, ct, {}, {}, {}, [&](ErrorCode e, const hidl_vec<KeyParameter>&, const hidl_vec<uint8_t>& out) {
        gen_err = e;
        recovered = out;
    });
    if (gen_err != ErrorCode::OK || recovered.size() != pt.size() ||
        std::memcmp(recovered.data(), pt.data(), pt.size()) != 0) {
        std::fprintf(stderr, "[FAIL] KM4 AES-256-GCM roundtrip mismatch!\n");
        return 5;
    }

    std::printf("[PASS] oww251 keymaster@4.0-soft AES-256-GCM encrypt/decrypt roundtrip verified (%zu B)\n",
                recovered.size());
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--self-test") == 0) {
        return runSelfTest();
    }

    ALOGI("Starting OWW251 software HIDL keymaster@4.0 service (BoringSSL AES-256-GCM)");
    android::hardware::configureRpcThreadpool(2, true);
    sp<IKeymasterDevice> service = new SoftKeymaster4Device();
    android::status_t st = service->registerAsService("default");
    if (st != android::OK) {
        ALOGE("Failed to register android.hardware.keymaster@4.0::IKeymasterDevice/default: %d", st);
        return 1;
    }
    ALOGI("Registered android.hardware.keymaster@4.0::IKeymasterDevice/default");
    android::hardware::joinRpcThreadpool();
    return 0;
}
