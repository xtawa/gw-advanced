/*
 * Self-contained Software HIDL android.hardware.keymaster@4.0::IKeymasterDevice/default
 * backed by OWW251's BoringSSL (libcrypto.so):
 *   - Streaming AES-{128,192,256}-{GCM,CBC,CTR,ECB} (strictly matching AOSP vold
 *     KeyStorage.cpp streaming update()/finish() GCM tag contract!)
 *   - HMAC-{SHA1,SHA224,SHA256,SHA384,SHA512}
 *   - Asymmetric RSA ({1024,2048,3072,4096}) & EC ({P-224,P-256,P-384,P-521})
 *     with generateKey, importKey (RAW/PKCS8), exportKey (X.509 SPKI),
 *     getKeyCharacteristics, SIGN/VERIFY, and RSA ENCRYPT/DECRYPT.
 *
 * Purpose:
 *   SM-L705F ships AIDL KeyMint V3 only (no HIDL keymaster@3.0/4.0/4.1).
 *   OWW251 (Android 11) `wait_for_keymaster`, `vold` (FBE + metadata_encryption on
 *   isolated /metadata/vold/metadata_encryption/gsi/), and `keystore` (e.g.
 *   com.heytap.wearable.lpa RSA KeyStore init) require HIDL keymaster@4.0.
 */

#define LOG_TAG "oww251-keymaster4-soft"

#include <android/hardware/keymaster/4.0/IKeymasterDevice.h>
#include <hidl/HidlTransportSupport.h>
#include <log/log.h>

#include <openssl/bn.h>
#include <openssl/ec.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/mem.h>
#include <openssl/nid.h>
#include <openssl/rand.h>
#include <openssl/rsa.h>
#include <openssl/sha.h>
#include <openssl/x509.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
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

static constexpr uint32_t kBlobMagicV1 = 0x344D4B57; /* "WKM4" legacy symmetric */
static constexpr uint32_t kBlobMagicV2 = 0x324B4D57; /* "WMK2" symmetric + asymmetric + params */
static constexpr uint32_t kMaxKeyLen = 8192;
static constexpr uint32_t kMaxMetaLen = 8192;

struct SoftKeyBlobHeaderV1 {
    uint32_t magic;
    uint32_t algo;
    uint32_t key_len;
    uint32_t app_id_len;
};

struct SoftKeyBlobHeaderV2 {
    uint32_t magic;
    uint32_t algo;
    uint32_t key_bits;
    uint32_t key_len;
    uint32_t app_id_len;
    uint32_t app_data_len;
    uint32_t params_len;
};

struct ParsedKeyBlob {
    Algorithm algo = Algorithm::AES;
    uint32_t key_bits = 256;
    std::vector<uint8_t> key_bytes; /* Raw bytes for AES/HMAC, PKCS8 DER for RSA/EC */
    std::vector<uint8_t> app_id;
    std::vector<uint8_t> app_data;
    std::vector<KeyParameter> params;
};

struct ActiveOperation {
    KeyPurpose purpose = KeyPurpose::ENCRYPT;
    Algorithm algo = Algorithm::AES;
    BlockMode block_mode = BlockMode::GCM;
    PaddingMode padding = PaddingMode::NONE;
    Digest digest = Digest::SHA_2_256;
    Digest mgf_digest = Digest::SHA1;
    std::vector<uint8_t> key_bytes;
    std::vector<uint8_t> nonce;
    std::vector<uint8_t> buffer; /* Streaming tail (GCM decrypt) or full msg (HMAC/RSA/EC) */
    uint32_t mac_len_bytes = 16;
    EVP_CIPHER_CTX* cipher_ctx = nullptr;
    bool cipher_started = false;

    ActiveOperation() = default;
    ~ActiveOperation() {
        if (cipher_ctx) {
            EVP_CIPHER_CTX_free(cipher_ctx);
            cipher_ctx = nullptr;
        }
    }
    ActiveOperation(const ActiveOperation&) = delete;
    ActiveOperation& operator=(const ActiveOperation&) = delete;
    ActiveOperation(ActiveOperation&& o) noexcept { *this = std::move(o); }
    ActiveOperation& operator=(ActiveOperation&& o) noexcept {
        if (this != &o) {
            if (cipher_ctx) EVP_CIPHER_CTX_free(cipher_ctx);
            purpose = o.purpose;
            algo = o.algo;
            block_mode = o.block_mode;
            padding = o.padding;
            digest = o.digest;
            mgf_digest = o.mgf_digest;
            key_bytes = std::move(o.key_bytes);
            nonce = std::move(o.nonce);
            buffer = std::move(o.buffer);
            mac_len_bytes = o.mac_len_bytes;
            cipher_ctx = o.cipher_ctx;
            cipher_started = o.cipher_started;
            o.cipher_ctx = nullptr;
        }
        return *this;
    }
};

/* =========================================================================
 * Tag Helpers & KeyParameter Blob Serialization
 * ========================================================================= */
static TagType tagType(Tag tag) {
    return static_cast<TagType>(static_cast<uint32_t>(tag) & 0xF0000000u);
}

static bool findBlobTag(const hidl_vec<KeyParameter>& params, Tag tag, std::vector<uint8_t>* out) {
    for (const auto& p : params) {
        if (p.tag == tag) {
            out->assign(p.blob.begin(), p.blob.end());
            return true;
        }
    }
    return false;
}

template <typename Vec>
static bool findIntTagVec(const Vec& params, Tag tag, uint32_t* out) {
    for (const auto& p : params) {
        if (p.tag == tag) {
            *out = p.f.integer;
            return true;
        }
    }
    return false;
}

template <typename Vec>
static bool findLongTagVec(const Vec& params, Tag tag, uint64_t* out) {
    for (const auto& p : params) {
        if (p.tag == tag) {
            *out = p.f.longInteger;
            return true;
        }
    }
    return false;
}

template <typename Vec>
static bool findAlgoTagVec(const Vec& params, Algorithm* out) {
    for (const auto& p : params) {
        if (p.tag == Tag::ALGORITHM) {
            *out = p.f.algorithm;
            return true;
        }
    }
    return false;
}

template <typename Vec>
static bool findBlockModeVec(const Vec& params, BlockMode* out) {
    for (const auto& p : params) {
        if (p.tag == Tag::BLOCK_MODE) {
            *out = p.f.blockMode;
            return true;
        }
    }
    return false;
}

template <typename Vec>
static bool findPaddingVec(const Vec& params, PaddingMode* out) {
    for (const auto& p : params) {
        if (p.tag == Tag::PADDING) {
            *out = p.f.paddingMode;
            return true;
        }
    }
    return false;
}

template <typename Vec>
static bool findDigestVec(const Vec& params, Digest* out) {
    for (const auto& p : params) {
        if (p.tag == Tag::DIGEST) {
            *out = p.f.digest;
            return true;
        }
    }
    return false;
}

template <typename Vec>
static bool findEcCurveVec(const Vec& params, EcCurve* out) {
    for (const auto& p : params) {
        if (p.tag == Tag::EC_CURVE) {
            *out = p.f.ecCurve;
            return true;
        }
    }
    return false;
}

static void appendU32(std::vector<uint8_t>* buf, uint32_t v) {
    const uint8_t* p = reinterpret_cast<const uint8_t*>(&v);
    buf->insert(buf->end(), p, p + 4);
}

static void appendU64(std::vector<uint8_t>* buf, uint64_t v) {
    const uint8_t* p = reinterpret_cast<const uint8_t*>(&v);
    buf->insert(buf->end(), p, p + 8);
}

static bool readU32(const uint8_t* data, size_t len, size_t* off, uint32_t* out) {
    if (*off + 4 > len) return false;
    std::memcpy(out, data + *off, 4);
    *off += 4;
    return true;
}

static bool readU64(const uint8_t* data, size_t len, size_t* off, uint64_t* out) {
    if (*off + 8 > len) return false;
    std::memcpy(out, data + *off, 8);
    *off += 8;
    return true;
}

static std::vector<uint8_t> serializeParams(const std::vector<KeyParameter>& params) {
    std::vector<uint8_t> out;
    appendU32(&out, static_cast<uint32_t>(params.size()));
    for (const auto& p : params) {
        appendU32(&out, static_cast<uint32_t>(p.tag));
        TagType tt = tagType(p.tag);
        switch (tt) {
            case TagType::ENUM:
            case TagType::ENUM_REP:
            case TagType::UINT:
            case TagType::UINT_REP:
                appendU32(&out, p.f.integer);
                break;
            case TagType::ULONG:
            case TagType::ULONG_REP:
            case TagType::DATE:
                appendU64(&out, p.f.longInteger);
                break;
            case TagType::BOOL:
                out.push_back(p.f.boolValue ? 1 : 0);
                break;
            case TagType::BIGNUM:
            case TagType::BYTES:
                appendU32(&out, static_cast<uint32_t>(p.blob.size()));
                out.insert(out.end(), p.blob.begin(), p.blob.end());
                break;
            default:
                break;
        }
    }
    return out;
}

static bool deserializeParams(const uint8_t* data, size_t len, std::vector<KeyParameter>* out) {
    out->clear();
    if (len == 0) return true;
    size_t off = 0;
    uint32_t count = 0;
    if (!readU32(data, len, &off, &count) || count > 256) return false;
    out->reserve(count);
    for (uint32_t i = 0; i < count; i++) {
        uint32_t raw_tag = 0;
        if (!readU32(data, len, &off, &raw_tag)) return false;
        KeyParameter kp{};
        kp.tag = static_cast<Tag>(raw_tag);
        TagType tt = tagType(kp.tag);
        switch (tt) {
            case TagType::ENUM:
            case TagType::ENUM_REP:
            case TagType::UINT:
            case TagType::UINT_REP:
                if (!readU32(data, len, &off, &kp.f.integer)) return false;
                break;
            case TagType::ULONG:
            case TagType::ULONG_REP:
            case TagType::DATE:
                if (!readU64(data, len, &off, &kp.f.longInteger)) return false;
                break;
            case TagType::BOOL:
                if (off + 1 > len) return false;
                kp.f.boolValue = (data[off++] != 0);
                break;
            case TagType::BIGNUM:
            case TagType::BYTES: {
                uint32_t blen = 0;
                if (!readU32(data, len, &off, &blen) || blen > 4096 || off + blen > len) return false;
                kp.blob.resize(blen);
                if (blen > 0) std::memcpy(kp.blob.data(), data + off, blen);
                off += blen;
                break;
            }
            default:
                break;
        }
        out->push_back(std::move(kp));
    }
    return true;
}

static bool parseKeyBlob(const hidl_vec<uint8_t>& blob, ParsedKeyBlob* out) {
    if (blob.size() < 4) return false;
    uint32_t magic = 0;
    std::memcpy(&magic, blob.data(), 4);

    if (magic == kBlobMagicV1) {
        if (blob.size() < sizeof(SoftKeyBlobHeaderV1)) return false;
        SoftKeyBlobHeaderV1 hdr{};
        std::memcpy(&hdr, blob.data(), sizeof(hdr));
        if (hdr.key_len == 0 || hdr.key_len > 64 || hdr.app_id_len > 4096) return false;
        if (blob.size() != sizeof(hdr) + hdr.key_len + hdr.app_id_len) return false;
        out->algo = static_cast<Algorithm>(hdr.algo);
        out->key_bits = hdr.key_len * 8;
        const uint8_t* p = blob.data() + sizeof(hdr);
        out->key_bytes.assign(p, p + hdr.key_len);
        p += hdr.key_len;
        out->app_id.assign(p, p + hdr.app_id_len);
        out->app_data.clear();
        out->params.clear();
        return true;
    }

    if (magic == kBlobMagicV2) {
        if (blob.size() < sizeof(SoftKeyBlobHeaderV2)) return false;
        SoftKeyBlobHeaderV2 hdr{};
        std::memcpy(&hdr, blob.data(), sizeof(hdr));
        if (hdr.key_len == 0 || hdr.key_len > kMaxKeyLen ||
            hdr.app_id_len > kMaxMetaLen || hdr.app_data_len > kMaxMetaLen ||
            hdr.params_len > kMaxMetaLen) {
            return false;
        }
        size_t total = sizeof(hdr) + hdr.key_len + hdr.app_id_len + hdr.app_data_len + hdr.params_len;
        if (blob.size() != total) return false;
        out->algo = static_cast<Algorithm>(hdr.algo);
        out->key_bits = hdr.key_bits;
        const uint8_t* p = blob.data() + sizeof(hdr);
        out->key_bytes.assign(p, p + hdr.key_len);
        p += hdr.key_len;
        out->app_id.assign(p, p + hdr.app_id_len);
        p += hdr.app_id_len;
        out->app_data.assign(p, p + hdr.app_data_len);
        p += hdr.app_data_len;
        if (!deserializeParams(p, hdr.params_len, &out->params)) return false;
        return true;
    }
    return false;
}

static hidl_vec<uint8_t> makeKeyBlobV2(Algorithm algo,
                                       uint32_t key_bits,
                                       const std::vector<uint8_t>& key_bytes,
                                       const std::vector<uint8_t>& app_id,
                                       const std::vector<uint8_t>& app_data,
                                       const std::vector<KeyParameter>& params) {
    std::vector<uint8_t> ser_params = serializeParams(params);
    SoftKeyBlobHeaderV2 hdr{};
    hdr.magic = kBlobMagicV2;
    hdr.algo = static_cast<uint32_t>(algo);
    hdr.key_bits = key_bits;
    hdr.key_len = static_cast<uint32_t>(key_bytes.size());
    hdr.app_id_len = static_cast<uint32_t>(app_id.size());
    hdr.app_data_len = static_cast<uint32_t>(app_data.size());
    hdr.params_len = static_cast<uint32_t>(ser_params.size());

    hidl_vec<uint8_t> out;
    out.resize(sizeof(hdr) + key_bytes.size() + app_id.size() + app_data.size() + ser_params.size());
    uint8_t* dst = out.data();
    std::memcpy(dst, &hdr, sizeof(hdr));
    dst += sizeof(hdr);
    if (!key_bytes.empty()) {
        std::memcpy(dst, key_bytes.data(), key_bytes.size());
        dst += key_bytes.size();
    }
    if (!app_id.empty()) {
        std::memcpy(dst, app_id.data(), app_id.size());
        dst += app_id.size();
    }
    if (!app_data.empty()) {
        std::memcpy(dst, app_data.data(), app_data.size());
        dst += app_data.size();
    }
    if (!ser_params.empty()) {
        std::memcpy(dst, ser_params.data(), ser_params.size());
    }
    return out;
}

static const EVP_MD* toEvpMd(Digest d) {
    switch (d) {
        case Digest::MD5: return EVP_md5();
        case Digest::SHA1: return EVP_sha1();
        case Digest::SHA_2_224: return EVP_sha224();
        case Digest::SHA_2_256: return EVP_sha256();
        case Digest::SHA_2_384: return EVP_sha384();
        case Digest::SHA_2_512: return EVP_sha512();
        case Digest::NONE:
        default: return nullptr;
    }
}

static const EVP_CIPHER* toAesCipher(size_t key_len, BlockMode mode) {
    switch (mode) {
        case BlockMode::CBC:
            if (key_len == 16) return EVP_aes_128_cbc();
            if (key_len == 24) return EVP_aes_192_cbc();
            return EVP_aes_256_cbc();
        case BlockMode::CTR:
            if (key_len == 16) return EVP_aes_128_ctr();
            if (key_len == 24) return EVP_aes_192_ctr();
            return EVP_aes_256_ctr();
        case BlockMode::ECB:
            if (key_len == 16) return EVP_aes_128_ecb();
            if (key_len == 24) return EVP_aes_192_ecb();
            return EVP_aes_256_ecb();
        case BlockMode::GCM:
        default:
            if (key_len == 16) return EVP_aes_128_gcm();
            if (key_len == 24) return EVP_aes_192_gcm();
            return EVP_aes_256_gcm();
    }
}

static int ecCurveToNid(EcCurve curve, uint32_t* out_bits) {
    switch (curve) {
        case EcCurve::P_224:
            if (out_bits) *out_bits = 224;
            return NID_secp224r1;
        case EcCurve::P_384:
            if (out_bits) *out_bits = 384;
            return NID_secp384r1;
        case EcCurve::P_521:
            if (out_bits) *out_bits = 521;
            return NID_secp521r1;
        case EcCurve::P_256:
        default:
            if (out_bits) *out_bits = 256;
            return NID_X9_62_prime256v1;
    }
}

static EcCurve bitsToEcCurve(uint32_t bits) {
    switch (bits) {
        case 224: return EcCurve::P_224;
        case 384: return EcCurve::P_384;
        case 521: return EcCurve::P_521;
        case 256:
        default: return EcCurve::P_256;
    }
}

static bool pkeyToPkcs8Der(EVP_PKEY* pkey, std::vector<uint8_t>* out) {
    PKCS8_PRIV_KEY_INFO* p8 = EVP_PKEY2PKCS8(pkey);
    if (!p8) return false;
    int len = i2d_PKCS8_PRIV_KEY_INFO(p8, nullptr);
    if (len <= 0) {
        PKCS8_PRIV_KEY_INFO_free(p8);
        return false;
    }
    out->resize(static_cast<size_t>(len));
    uint8_t* ptr = out->data();
    i2d_PKCS8_PRIV_KEY_INFO(p8, &ptr);
    PKCS8_PRIV_KEY_INFO_free(p8);
    return true;
}

static EVP_PKEY* pkcs8DerToPkey(const std::vector<uint8_t>& der) {
    if (der.empty()) return nullptr;
    const uint8_t* ptr = der.data();
    PKCS8_PRIV_KEY_INFO* p8 = d2i_PKCS8_PRIV_KEY_INFO(nullptr, &ptr, static_cast<long>(der.size()));
    if (!p8) return nullptr;
    EVP_PKEY* pkey = EVP_PKCS82PKEY(p8);
    PKCS8_PRIV_KEY_INFO_free(p8);
    return pkey;
}

static bool checkClientBinding(const ParsedKeyBlob& parsed,
                               const hidl_vec<uint8_t>& clientId,
                               const hidl_vec<uint8_t>& appData) {
    if (!parsed.app_id.empty()) {
        if (clientId.size() != parsed.app_id.size() ||
            std::memcmp(clientId.data(), parsed.app_id.data(), parsed.app_id.size()) != 0) {
            return false;
        }
    }
    if (!parsed.app_data.empty()) {
        if (appData.size() != parsed.app_data.size() ||
            std::memcmp(appData.data(), parsed.app_data.data(), parsed.app_data.size()) != 0) {
            return false;
        }
    }
    return true;
}

static std::vector<KeyParameter> buildStoredCharacteristics(const hidl_vec<KeyParameter>& reqParams,
                                                            Algorithm algo,
                                                            uint32_t key_bits,
                                                            KeyOrigin origin,
                                                            uint64_t rsa_exp,
                                                            EcCurve ec_curve) {
    std::vector<KeyParameter> out;
    bool has_algo = false, has_size = false, has_origin = false, has_exp = false, has_curve = false;
    for (const auto& p : reqParams) {
        /* Do not echo APPLICATION_ID / APPLICATION_DATA back in KeyCharacteristics */
        if (p.tag == Tag::APPLICATION_ID || p.tag == Tag::APPLICATION_DATA ||
            p.tag == Tag::ATTESTATION_CHALLENGE) {
            continue;
        }
        if (p.tag == Tag::ALGORITHM) has_algo = true;
        if (p.tag == Tag::KEY_SIZE) has_size = true;
        if (p.tag == Tag::ORIGIN) has_origin = true;
        if (p.tag == Tag::RSA_PUBLIC_EXPONENT) has_exp = true;
        if (p.tag == Tag::EC_CURVE) has_curve = true;
        out.push_back(p);
    }
    if (!has_algo) {
        KeyParameter kp{};
        kp.tag = Tag::ALGORITHM;
        kp.f.algorithm = algo;
        out.push_back(kp);
    }
    if (!has_size) {
        KeyParameter kp{};
        kp.tag = Tag::KEY_SIZE;
        kp.f.integer = key_bits;
        out.push_back(kp);
    }
    if (!has_origin) {
        KeyParameter kp{};
        kp.tag = Tag::ORIGIN;
        kp.f.origin = origin;
        out.push_back(kp);
    }
    if (algo == Algorithm::RSA && !has_exp) {
        KeyParameter kp{};
        kp.tag = Tag::RSA_PUBLIC_EXPONENT;
        kp.f.longInteger = rsa_exp;
        out.push_back(kp);
    }
    if (algo == Algorithm::EC && !has_curve) {
        KeyParameter kp{};
        kp.tag = Tag::EC_CURVE;
        kp.f.ecCurve = ec_curve;
        out.push_back(kp);
    }
    return out;
}

/* =========================================================================
 * Software Keymaster 4.0 Service
 * ========================================================================= */
class SoftKeymaster4Device : public IKeymasterDevice {
public:
    SoftKeymaster4Device() {
        RAND_bytes(mHmacNonce, sizeof(mHmacNonce));
    }

    Return<void> getHardwareInfo(getHardwareInfo_cb _hidl_cb) override {
        /* Report TRUSTED_ENVIRONMENT so Android 11 keystore registers this service as
         * the default Keymaster4 device and routes BOTH generateKey() and begin() here
         * instead of falling back to its internal libsoftkeymasterdevice.so (which cannot
         * parse WMK2 blobs and causes KeyStoreException: Invalid key blob). */
        _hidl_cb(SecurityLevel::TRUSTED_ENVIRONMENT, "oww251-soft-keymaster4", "GW-Advanced");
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
        (void)parametersToVerify;
        (void)authToken;
        VerificationToken tok{};
        tok.challenge = operationHandle;
        tok.securityLevel = SecurityLevel::TRUSTED_ENVIRONMENT;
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
        findAlgoTagVec(keyParams, &algo);

        std::vector<uint8_t> app_id, app_data;
        findBlobTag(keyParams, Tag::APPLICATION_ID, &app_id);
        findBlobTag(keyParams, Tag::APPLICATION_DATA, &app_data);

        uint32_t key_bits = 256;
        uint64_t rsa_exp = 65537;
        EcCurve ec_curve = EcCurve::P_256;
        std::vector<uint8_t> key_bytes;

        if (algo == Algorithm::AES || algo == Algorithm::HMAC) {
            findIntTagVec(keyParams, Tag::KEY_SIZE, &key_bits);
            if (algo == Algorithm::AES) {
                if (key_bits != 128 && key_bits != 192 && key_bits != 256) key_bits = 256;
            } else {
                if (key_bits < 64 || key_bits > 512 || (key_bits % 8) != 0) key_bits = 256;
            }
            key_bytes.resize(key_bits / 8);
            if (RAND_bytes(key_bytes.data(), static_cast<int>(key_bytes.size())) != 1) {
                _hidl_cb(ErrorCode::UNKNOWN_ERROR, {}, {});
                return Void();
            }
        } else if (algo == Algorithm::RSA) {
            key_bits = 2048;
            findIntTagVec(keyParams, Tag::KEY_SIZE, &key_bits);
            if (key_bits != 1024 && key_bits != 2048 && key_bits != 3072 && key_bits != 4096) {
                _hidl_cb(ErrorCode::UNSUPPORTED_KEY_SIZE, {}, {});
                return Void();
            }
            findLongTagVec(keyParams, Tag::RSA_PUBLIC_EXPONENT, &rsa_exp);
            if (rsa_exp < 3 || (rsa_exp & 1) == 0) rsa_exp = 65537;

            RSA* rsa = RSA_new();
            BIGNUM* e = BN_new();
            if (!rsa || !e || BN_set_word(e, static_cast<BN_ULONG>(rsa_exp)) != 1 ||
                RSA_generate_key_ex(rsa, static_cast<int>(key_bits), e, nullptr) != 1) {
                BN_free(e);
                RSA_free(rsa);
                _hidl_cb(ErrorCode::UNKNOWN_ERROR, {}, {});
                return Void();
            }
            BN_free(e);
            EVP_PKEY* pkey = EVP_PKEY_new();
            if (!pkey || EVP_PKEY_assign_RSA(pkey, rsa) != 1) {
                if (pkey) EVP_PKEY_free(pkey);
                else RSA_free(rsa);
                _hidl_cb(ErrorCode::UNKNOWN_ERROR, {}, {});
                return Void();
            }
            bool ok = pkeyToPkcs8Der(pkey, &key_bytes);
            EVP_PKEY_free(pkey);
            if (!ok) {
                _hidl_cb(ErrorCode::UNKNOWN_ERROR, {}, {});
                return Void();
            }
        } else if (algo == Algorithm::EC) {
            if (findEcCurveVec(keyParams, &ec_curve)) {
                ecCurveToNid(ec_curve, &key_bits);
            } else if (findIntTagVec(keyParams, Tag::KEY_SIZE, &key_bits)) {
                ec_curve = bitsToEcCurve(key_bits);
            } else {
                ec_curve = EcCurve::P_256;
                key_bits = 256;
            }
            int nid = ecCurveToNid(ec_curve, &key_bits);
            EC_KEY* ec = EC_KEY_new_by_curve_name(nid);
            if (!ec || EC_KEY_generate_key(ec) != 1) {
                EC_KEY_free(ec);
                _hidl_cb(ErrorCode::UNKNOWN_ERROR, {}, {});
                return Void();
            }
            EVP_PKEY* pkey = EVP_PKEY_new();
            if (!pkey || EVP_PKEY_assign_EC_KEY(pkey, ec) != 1) {
                if (pkey) EVP_PKEY_free(pkey);
                else EC_KEY_free(ec);
                _hidl_cb(ErrorCode::UNKNOWN_ERROR, {}, {});
                return Void();
            }
            bool ok = pkeyToPkcs8Der(pkey, &key_bytes);
            EVP_PKEY_free(pkey);
            if (!ok) {
                _hidl_cb(ErrorCode::UNKNOWN_ERROR, {}, {});
                return Void();
            }
        } else {
            _hidl_cb(ErrorCode::UNSUPPORTED_ALGORITHM, {}, {});
            return Void();
        }

        std::vector<KeyParameter> stored_params =
            buildStoredCharacteristics(keyParams, algo, key_bits, KeyOrigin::GENERATED, rsa_exp, ec_curve);
        hidl_vec<uint8_t> blob = makeKeyBlobV2(algo, key_bits, key_bytes, app_id, app_data, stored_params);
        KeyCharacteristics kc{};
        kc.hardwareEnforced = stored_params;
        _hidl_cb(ErrorCode::OK, blob, kc);
        return Void();
    }

    Return<void> importKey(const hidl_vec<KeyParameter>& keyParams,
                           KeyFormat keyFormat,
                           const hidl_vec<uint8_t>& keyData,
                           importKey_cb _hidl_cb) override {
        Algorithm algo = Algorithm::AES;
        findAlgoTagVec(keyParams, &algo);

        std::vector<uint8_t> app_id, app_data;
        findBlobTag(keyParams, Tag::APPLICATION_ID, &app_id);
        findBlobTag(keyParams, Tag::APPLICATION_DATA, &app_data);

        uint32_t key_bits = 256;
        uint64_t rsa_exp = 65537;
        EcCurve ec_curve = EcCurve::P_256;
        std::vector<uint8_t> key_bytes(keyData.begin(), keyData.end());

        if (keyFormat == KeyFormat::RAW) {
            if (key_bytes.empty() || key_bytes.size() > 128) {
                _hidl_cb(ErrorCode::INVALID_ARGUMENT, {}, {});
                return Void();
            }
            key_bits = static_cast<uint32_t>(key_bytes.size() * 8);
        } else if (keyFormat == KeyFormat::PKCS8) {
            EVP_PKEY* pkey = pkcs8DerToPkey(key_bytes);
            if (!pkey) {
                _hidl_cb(ErrorCode::INVALID_ARGUMENT, {}, {});
                return Void();
            }
            int type = EVP_PKEY_base_id(pkey);
            key_bits = static_cast<uint32_t>(EVP_PKEY_bits(pkey));
            if (type == EVP_PKEY_RSA) {
                algo = Algorithm::RSA;
            } else if (type == EVP_PKEY_EC) {
                algo = Algorithm::EC;
                ec_curve = bitsToEcCurve(key_bits);
            } else {
                EVP_PKEY_free(pkey);
                _hidl_cb(ErrorCode::UNSUPPORTED_ALGORITHM, {}, {});
                return Void();
            }
            EVP_PKEY_free(pkey);
        } else {
            _hidl_cb(ErrorCode::UNSUPPORTED_KEY_FORMAT, {}, {});
            return Void();
        }

        std::vector<KeyParameter> stored_params =
            buildStoredCharacteristics(keyParams, algo, key_bits, KeyOrigin::IMPORTED, rsa_exp, ec_curve);
        hidl_vec<uint8_t> blob = makeKeyBlobV2(algo, key_bits, key_bytes, app_id, app_data, stored_params);
        KeyCharacteristics kc{};
        kc.hardwareEnforced = stored_params;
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
        ParsedKeyBlob parsed{};
        if (!parseKeyBlob(keyBlob, &parsed) || !checkClientBinding(parsed, clientId, appData)) {
            _hidl_cb(ErrorCode::INVALID_KEY_BLOB, {});
            return Void();
        }
        KeyCharacteristics kc{};
        kc.hardwareEnforced = parsed.params;
        _hidl_cb(ErrorCode::OK, kc);
        return Void();
    }

    Return<void> exportKey(KeyFormat exportFormat,
                           const hidl_vec<uint8_t>& keyBlob,
                           const hidl_vec<uint8_t>& clientId,
                           const hidl_vec<uint8_t>& appData,
                           exportKey_cb _hidl_cb) override {
        ParsedKeyBlob parsed{};
        if (!parseKeyBlob(keyBlob, &parsed) || !checkClientBinding(parsed, clientId, appData)) {
            _hidl_cb(ErrorCode::INVALID_KEY_BLOB, {});
            return Void();
        }
        if (exportFormat != KeyFormat::X509) {
            _hidl_cb(ErrorCode::UNSUPPORTED_KEY_FORMAT, {});
            return Void();
        }
        if (parsed.algo != Algorithm::RSA && parsed.algo != Algorithm::EC) {
            _hidl_cb(ErrorCode::UNSUPPORTED_KEY_FORMAT, {});
            return Void();
        }

        EVP_PKEY* pkey = pkcs8DerToPkey(parsed.key_bytes);
        if (!pkey) {
            _hidl_cb(ErrorCode::INVALID_KEY_BLOB, {});
            return Void();
        }
        int der_len = i2d_PUBKEY(pkey, nullptr);
        if (der_len <= 0) {
            EVP_PKEY_free(pkey);
            _hidl_cb(ErrorCode::UNKNOWN_ERROR, {});
            return Void();
        }
        hidl_vec<uint8_t> x509;
        x509.resize(static_cast<size_t>(der_len));
        uint8_t* ptr = x509.data();
        i2d_PUBKEY(pkey, &ptr);
        EVP_PKEY_free(pkey);
        _hidl_cb(ErrorCode::OK, x509);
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
        ParsedKeyBlob parsed{};
        if (!parseKeyBlob(keyBlob, &parsed)) {
            _hidl_cb(ErrorCode::INVALID_KEY_BLOB, {}, 0);
            return Void();
        }

        std::vector<uint8_t> caller_app_id, caller_app_data;
        findBlobTag(inParams, Tag::APPLICATION_ID, &caller_app_id);
        findBlobTag(inParams, Tag::APPLICATION_DATA, &caller_app_data);
        hidl_vec<uint8_t> cid_vec, cdata_vec;
        cid_vec = caller_app_id;
        cdata_vec = caller_app_data;
        if (!checkClientBinding(parsed, cid_vec, cdata_vec)) {
            _hidl_cb(ErrorCode::INVALID_KEY_BLOB, {}, 0);
            return Void();
        }

        ActiveOperation op{};
        op.purpose = purpose;
        op.algo = parsed.algo;
        op.key_bytes = std::move(parsed.key_bytes);

        /* Resolve block mode, padding, digest (inParams overrides key defaults) */
        op.block_mode = BlockMode::GCM;
        findBlockModeVec(parsed.params, &op.block_mode);
        findBlockModeVec(inParams, &op.block_mode);

        op.padding = PaddingMode::NONE;
        findPaddingVec(parsed.params, &op.padding);
        findPaddingVec(inParams, &op.padding);

        op.digest = (op.algo == Algorithm::HMAC) ? Digest::SHA_2_256 : Digest::NONE;
        findDigestVec(parsed.params, &op.digest);
        findDigestVec(inParams, &op.digest);

        uint32_t mac_bits = 128;
        findIntTagVec(parsed.params, Tag::MIN_MAC_LENGTH, &mac_bits);
        findIntTagVec(inParams, Tag::MAC_LENGTH, &mac_bits);
        op.mac_len_bytes = mac_bits / 8;
        if (op.mac_len_bytes < 12 || op.mac_len_bytes > 16) op.mac_len_bytes = 16;

        hidl_vec<KeyParameter> out_params;

        if (op.algo == Algorithm::AES) {
            if (purpose != KeyPurpose::ENCRYPT && purpose != KeyPurpose::DECRYPT) {
                _hidl_cb(ErrorCode::UNSUPPORTED_PURPOSE, {}, 0);
                return Void();
            }
            const size_t expected_iv_len =
                (op.block_mode == BlockMode::GCM) ? 12 :
                (op.block_mode == BlockMode::ECB) ? 0 : 16;

            if (expected_iv_len > 0) {
                if (!findBlobTag(inParams, Tag::NONCE, &op.nonce)) {
                    if (purpose == KeyPurpose::ENCRYPT) {
                        op.nonce.resize(expected_iv_len);
                        RAND_bytes(op.nonce.data(), static_cast<int>(expected_iv_len));
                        out_params.resize(1);
                        out_params[0].tag = Tag::NONCE;
                        out_params[0].blob = op.nonce;
                    } else {
                        _hidl_cb(ErrorCode::INVALID_NONCE, {}, 0);
                        return Void();
                    }
                } else if (op.nonce.size() != expected_iv_len) {
                    _hidl_cb(ErrorCode::INVALID_NONCE, {}, 0);
                    return Void();
                }
            }

            const EVP_CIPHER* cipher = toAesCipher(op.key_bytes.size(), op.block_mode);
            op.cipher_ctx = EVP_CIPHER_CTX_new();
            if (!op.cipher_ctx) {
                _hidl_cb(ErrorCode::MEMORY_ALLOCATION_FAILED, {}, 0);
                return Void();
            }

            bool ok = false;
            if (purpose == KeyPurpose::ENCRYPT) {
                ok = EVP_EncryptInit_ex(op.cipher_ctx, cipher, nullptr, nullptr, nullptr) == 1;
                if (ok && op.block_mode == BlockMode::GCM) {
                    ok = EVP_CIPHER_CTX_ctrl(op.cipher_ctx, EVP_CTRL_GCM_SET_IVLEN,
                                             static_cast<int>(op.nonce.size()), nullptr) == 1;
                }
                if (ok) {
                    ok = EVP_EncryptInit_ex(op.cipher_ctx, nullptr, nullptr, op.key_bytes.data(),
                                            op.nonce.empty() ? nullptr : op.nonce.data()) == 1;
                }
            } else {
                ok = EVP_DecryptInit_ex(op.cipher_ctx, cipher, nullptr, nullptr, nullptr) == 1;
                if (ok && op.block_mode == BlockMode::GCM) {
                    ok = EVP_CIPHER_CTX_ctrl(op.cipher_ctx, EVP_CTRL_GCM_SET_IVLEN,
                                             static_cast<int>(op.nonce.size()), nullptr) == 1;
                }
                if (ok) {
                    ok = EVP_DecryptInit_ex(op.cipher_ctx, nullptr, nullptr, op.key_bytes.data(),
                                            op.nonce.empty() ? nullptr : op.nonce.data()) == 1;
                }
            }
            if (ok && op.block_mode != BlockMode::GCM && op.block_mode != BlockMode::CTR) {
                EVP_CIPHER_CTX_set_padding(op.cipher_ctx,
                                           op.padding == PaddingMode::PKCS7 ? 1 : 0);
            }
            if (!ok) {
                _hidl_cb(ErrorCode::UNKNOWN_ERROR, {}, 0);
                return Void();
            }

            /* Feed any initial AAD supplied in begin() */
            std::vector<uint8_t> aad;
            if (op.block_mode == BlockMode::GCM && findBlobTag(inParams, Tag::ASSOCIATED_DATA, &aad) &&
                !aad.empty()) {
                int dummy = 0;
                int aad_ok = (purpose == KeyPurpose::ENCRYPT)
                    ? EVP_EncryptUpdate(op.cipher_ctx, nullptr, &dummy, aad.data(), static_cast<int>(aad.size()))
                    : EVP_DecryptUpdate(op.cipher_ctx, nullptr, &dummy, aad.data(), static_cast<int>(aad.size()));
                if (aad_ok != 1) {
                    _hidl_cb(ErrorCode::UNKNOWN_ERROR, {}, 0);
                    return Void();
                }
            }
            op.cipher_started = true;
        }

        uint64_t handle = 0;
        {
            std::lock_guard<std::mutex> lock(mLock);
            handle = ++mNextHandle;
            mOps.emplace(handle, std::move(op));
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
        ActiveOperation& op = it->second;

        if (op.algo == Algorithm::AES && op.cipher_ctx) {
            std::vector<uint8_t> aad;
            if (op.block_mode == BlockMode::GCM && findBlobTag(inParams, Tag::ASSOCIATED_DATA, &aad) &&
                !aad.empty()) {
                int dummy = 0;
                int aad_ok = (op.purpose == KeyPurpose::ENCRYPT)
                    ? EVP_EncryptUpdate(op.cipher_ctx, nullptr, &dummy, aad.data(), static_cast<int>(aad.size()))
                    : EVP_DecryptUpdate(op.cipher_ctx, nullptr, &dummy, aad.data(), static_cast<int>(aad.size()));
                if (aad_ok != 1) {
                    mOps.erase(it);
                    _hidl_cb(ErrorCode::UNKNOWN_ERROR, 0, {}, {});
                    return Void();
                }
            }

            std::vector<uint8_t> out_bytes;
            if (op.purpose == KeyPurpose::ENCRYPT) {
                /* Stream AES ciphertext directly out of update() so finish() emits ONLY the GCM MAC
                 * (required by AOSP vold KeyStorage.cpp::encryptWithKeymasterKey!). */
                if (input.size() > 0) {
                    out_bytes.resize(input.size() + 32);
                    int out_len = 0;
                    if (EVP_EncryptUpdate(op.cipher_ctx, out_bytes.data(), &out_len,
                                          input.data(), static_cast<int>(input.size())) != 1) {
                        mOps.erase(it);
                        _hidl_cb(ErrorCode::UNKNOWN_ERROR, 0, {}, {});
                        return Void();
                    }
                    out_bytes.resize(static_cast<size_t>(out_len));
                }
            } else {
                /* DECRYPT */
                if (op.block_mode == BlockMode::GCM) {
                    /* Hold back ONLY the trailing mac_len_bytes (potential GCM tag) and stream
                     * all preceding ciphertext out immediately (required by AOSP vold
                     * KeyStorage.cpp::decryptWithKeymasterKey calling update(bodyAndMac) + finish(nullptr)!). */
                    if (input.size() > 0) {
                        op.buffer.insert(op.buffer.end(), input.begin(), input.end());
                    }
                    if (op.buffer.size() > op.mac_len_bytes) {
                        size_t to_dec = op.buffer.size() - op.mac_len_bytes;
                        out_bytes.resize(to_dec + 16);
                        int out_len = 0;
                        if (EVP_DecryptUpdate(op.cipher_ctx, out_bytes.data(), &out_len,
                                              op.buffer.data(), static_cast<int>(to_dec)) != 1) {
                            mOps.erase(it);
                            _hidl_cb(ErrorCode::UNKNOWN_ERROR, 0, {}, {});
                            return Void();
                        }
                        out_bytes.resize(static_cast<size_t>(out_len));
                        op.buffer.erase(op.buffer.begin(), op.buffer.begin() + static_cast<ptrdiff_t>(to_dec));
                    }
                } else {
                    if (input.size() > 0) {
                        out_bytes.resize(input.size() + 32);
                        int out_len = 0;
                        if (EVP_DecryptUpdate(op.cipher_ctx, out_bytes.data(), &out_len,
                                              input.data(), static_cast<int>(input.size())) != 1) {
                            mOps.erase(it);
                            _hidl_cb(ErrorCode::UNKNOWN_ERROR, 0, {}, {});
                            return Void();
                        }
                        out_bytes.resize(static_cast<size_t>(out_len));
                    }
                }
            }

            hidl_vec<uint8_t> hidl_out;
            if (!out_bytes.empty()) hidl_out = out_bytes;
            _hidl_cb(ErrorCode::OK, static_cast<uint32_t>(input.size()), {}, hidl_out);
            return Void();
        }

        /* HMAC / RSA / EC buffer input until finish() */
        if (input.size() > 0) {
            op.buffer.insert(op.buffer.end(), input.begin(), input.end());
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

        /* ---------------- 1. HMAC ---------------- */
        if (op.algo == Algorithm::HMAC) {
            if (input.size() > 0) {
                op.buffer.insert(op.buffer.end(), input.begin(), input.end());
            }
            const EVP_MD* md = toEvpMd(op.digest);
            if (!md) md = EVP_sha256();
            uint8_t mac[EVP_MAX_MD_SIZE];
            unsigned int mac_len = 0;
            HMAC(md, op.key_bytes.data(), static_cast<int>(op.key_bytes.size()),
                 op.buffer.data(), op.buffer.size(), mac, &mac_len);
            if (op.purpose == KeyPurpose::SIGN) {
                hidl_vec<uint8_t> out;
                out.setToExternal(mac, mac_len);
                _hidl_cb(ErrorCode::OK, {}, out);
            } else if (op.purpose == KeyPurpose::VERIFY) {
                bool match = (signature.size() == mac_len &&
                              CRYPTO_memcmp(signature.data(), mac, mac_len) == 0);
                _hidl_cb(match ? ErrorCode::OK : ErrorCode::VERIFICATION_FAILED, {}, {});
            } else {
                _hidl_cb(ErrorCode::UNSUPPORTED_PURPOSE, {}, {});
            }
            return Void();
        }

        /* ---------------- 2. AES (Streaming GCM/CBC/CTR/ECB) ---------------- */
        if (op.algo == Algorithm::AES) {
            if (!op.cipher_ctx) {
                _hidl_cb(ErrorCode::UNKNOWN_ERROR, {}, {});
                return Void();
            }
            std::vector<uint8_t> aad;
            if (op.block_mode == BlockMode::GCM && findBlobTag(inParams, Tag::ASSOCIATED_DATA, &aad) &&
                !aad.empty()) {
                int dummy = 0;
                int aad_ok = (op.purpose == KeyPurpose::ENCRYPT)
                    ? EVP_EncryptUpdate(op.cipher_ctx, nullptr, &dummy, aad.data(), static_cast<int>(aad.size()))
                    : EVP_DecryptUpdate(op.cipher_ctx, nullptr, &dummy, aad.data(), static_cast<int>(aad.size()));
                if (aad_ok != 1) {
                    _hidl_cb(ErrorCode::UNKNOWN_ERROR, {}, {});
                    return Void();
                }
            }

            std::vector<uint8_t> out_bytes;
            ErrorCode err = ErrorCode::OK;

            if (op.purpose == KeyPurpose::ENCRYPT) {
                size_t extra_tag = (op.block_mode == BlockMode::GCM) ? op.mac_len_bytes : 0;
                out_bytes.resize(input.size() + 32 + extra_tag);
                int len1 = 0, len2 = 0;
                bool ok = true;
                if (input.size() > 0) {
                    ok = EVP_EncryptUpdate(op.cipher_ctx, out_bytes.data(), &len1,
                                           input.data(), static_cast<int>(input.size())) == 1;
                }
                if (ok) {
                    ok = EVP_EncryptFinal_ex(op.cipher_ctx, out_bytes.data() + len1, &len2) == 1;
                }
                if (ok && op.block_mode == BlockMode::GCM) {
                    ok = EVP_CIPHER_CTX_ctrl(op.cipher_ctx, EVP_CTRL_GCM_GET_TAG,
                                             static_cast<int>(op.mac_len_bytes),
                                             out_bytes.data() + len1 + len2) == 1;
                }
                if (ok) {
                    out_bytes.resize(static_cast<size_t>(len1 + len2) + extra_tag);
                } else {
                    err = ErrorCode::UNKNOWN_ERROR;
                }
            } else {
                /* DECRYPT */
                if (op.block_mode == BlockMode::GCM) {
                    if (input.size() > 0) {
                        op.buffer.insert(op.buffer.end(), input.begin(), input.end());
                    }
                    if (op.buffer.size() < op.mac_len_bytes) {
                        err = ErrorCode::VERIFICATION_FAILED;
                    } else {
                        size_t ct_rem = op.buffer.size() - op.mac_len_bytes;
                        out_bytes.resize(ct_rem + 32);
                        int len1 = 0, len2 = 0;
                        bool ok = true;
                        if (ct_rem > 0) {
                            ok = EVP_DecryptUpdate(op.cipher_ctx, out_bytes.data(), &len1,
                                                   op.buffer.data(), static_cast<int>(ct_rem)) == 1;
                        }
                        if (ok) {
                            ok = EVP_CIPHER_CTX_ctrl(op.cipher_ctx, EVP_CTRL_GCM_SET_TAG,
                                                     static_cast<int>(op.mac_len_bytes),
                                                     op.buffer.data() + ct_rem) == 1;
                        }
                        if (ok) {
                            ok = EVP_DecryptFinal_ex(op.cipher_ctx, out_bytes.data() + len1, &len2) == 1;
                        }
                        if (ok) {
                            out_bytes.resize(static_cast<size_t>(len1 + len2));
                        } else {
                            err = ErrorCode::VERIFICATION_FAILED;
                        }
                    }
                } else {
                    out_bytes.resize(input.size() + 32);
                    int len1 = 0, len2 = 0;
                    bool ok = true;
                    if (input.size() > 0) {
                        ok = EVP_DecryptUpdate(op.cipher_ctx, out_bytes.data(), &len1,
                                               input.data(), static_cast<int>(input.size())) == 1;
                    }
                    if (ok) {
                        ok = EVP_DecryptFinal_ex(op.cipher_ctx, out_bytes.data() + len1, &len2) == 1;
                    }
                    if (ok) {
                        out_bytes.resize(static_cast<size_t>(len1 + len2));
                    } else {
                        err = ErrorCode::INVALID_INPUT_LENGTH;
                    }
                }
            }

            hidl_vec<uint8_t> hidl_out;
            if (err == ErrorCode::OK && !out_bytes.empty()) {
                hidl_out = out_bytes;
            }
            _hidl_cb(err, {}, hidl_out);
            return Void();
        }

        /* ---------------- 3. Asymmetric RSA & EC ---------------- */
        if (input.size() > 0) {
            op.buffer.insert(op.buffer.end(), input.begin(), input.end());
        }
        EVP_PKEY* pkey = pkcs8DerToPkey(op.key_bytes);
        if (!pkey) {
            _hidl_cb(ErrorCode::INVALID_KEY_BLOB, {}, {});
            return Void();
        }

        std::vector<uint8_t> out_bytes;
        ErrorCode err = finishAsymmetric(op, pkey, signature, &out_bytes);
        EVP_PKEY_free(pkey);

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
    static int toRsaSignPadding(PaddingMode pad) {
        switch (pad) {
            case PaddingMode::RSA_PSS: return RSA_PKCS1_PSS_PADDING;
            case PaddingMode::RSA_PKCS1_1_5_SIGN: return RSA_PKCS1_PADDING;
            case PaddingMode::NONE: return RSA_NO_PADDING;
            default: return RSA_PKCS1_PADDING;
        }
    }

    static int toRsaEncPadding(PaddingMode pad) {
        switch (pad) {
            case PaddingMode::RSA_OAEP: return RSA_PKCS1_OAEP_PADDING;
            case PaddingMode::RSA_PKCS1_1_5_ENCRYPT: return RSA_PKCS1_PADDING;
            case PaddingMode::NONE: return RSA_NO_PADDING;
            default: return RSA_PKCS1_PADDING;
        }
    }

    static ErrorCode finishAsymmetric(const ActiveOperation& op,
                                      EVP_PKEY* pkey,
                                      const hidl_vec<uint8_t>& signature,
                                      std::vector<uint8_t>* out_bytes) {
        const EVP_MD* md = toEvpMd(op.digest);

        if (op.purpose == KeyPurpose::SIGN) {
            if (md != nullptr) {
                EVP_MD_CTX* mctx = EVP_MD_CTX_new();
                if (!mctx) return ErrorCode::MEMORY_ALLOCATION_FAILED;
                EVP_PKEY_CTX* pctx = nullptr;
                bool ok = EVP_DigestSignInit(mctx, &pctx, md, nullptr, pkey) == 1;
                if (ok && op.algo == Algorithm::RSA && pctx) {
                    int rpad = toRsaSignPadding(op.padding);
                    ok = EVP_PKEY_CTX_set_rsa_padding(pctx, rpad) == 1;
                    if (ok && rpad == RSA_PKCS1_PSS_PADDING) {
                        ok = EVP_PKEY_CTX_set_rsa_pss_saltlen(pctx, -1) == 1;
                    }
                }
                size_t sig_len = 0;
                if (ok && !op.buffer.empty()) {
                    ok = EVP_DigestSignUpdate(mctx, op.buffer.data(), op.buffer.size()) == 1;
                }
                if (ok) ok = EVP_DigestSignFinal(mctx, nullptr, &sig_len) == 1;
                if (ok) {
                    out_bytes->resize(sig_len);
                    ok = EVP_DigestSignFinal(mctx, out_bytes->data(), &sig_len) == 1;
                    if (ok) out_bytes->resize(sig_len);
                }
                EVP_MD_CTX_free(mctx);
                return ok ? ErrorCode::OK : ErrorCode::UNKNOWN_ERROR;
            } else {
                /* Digest::NONE — raw pre-hashed sign */
                EVP_PKEY_CTX* pctx = EVP_PKEY_CTX_new(pkey, nullptr);
                if (!pctx) return ErrorCode::MEMORY_ALLOCATION_FAILED;
                bool ok = EVP_PKEY_sign_init(pctx) == 1;
                if (ok && op.algo == Algorithm::RSA) {
                    ok = EVP_PKEY_CTX_set_rsa_padding(pctx, toRsaSignPadding(op.padding)) == 1;
                }
                size_t sig_len = 0;
                if (ok) ok = EVP_PKEY_sign(pctx, nullptr, &sig_len, op.buffer.data(), op.buffer.size()) == 1;
                if (ok) {
                    out_bytes->resize(sig_len);
                    ok = EVP_PKEY_sign(pctx, out_bytes->data(), &sig_len, op.buffer.data(), op.buffer.size()) == 1;
                    if (ok) out_bytes->resize(sig_len);
                }
                EVP_PKEY_CTX_free(pctx);
                return ok ? ErrorCode::OK : ErrorCode::UNKNOWN_ERROR;
            }
        }

        if (op.purpose == KeyPurpose::VERIFY) {
            if (md != nullptr) {
                EVP_MD_CTX* mctx = EVP_MD_CTX_new();
                if (!mctx) return ErrorCode::MEMORY_ALLOCATION_FAILED;
                EVP_PKEY_CTX* pctx = nullptr;
                bool ok = EVP_DigestVerifyInit(mctx, &pctx, md, nullptr, pkey) == 1;
                if (ok && op.algo == Algorithm::RSA && pctx) {
                    int rpad = toRsaSignPadding(op.padding);
                    ok = EVP_PKEY_CTX_set_rsa_padding(pctx, rpad) == 1;
                    if (ok && rpad == RSA_PKCS1_PSS_PADDING) {
                        ok = EVP_PKEY_CTX_set_rsa_pss_saltlen(pctx, -1) == 1;
                    }
                }
                if (ok && !op.buffer.empty()) {
                    ok = EVP_DigestVerifyUpdate(mctx, op.buffer.data(), op.buffer.size()) == 1;
                }
                if (ok) {
                    ok = EVP_DigestVerifyFinal(mctx, signature.data(), signature.size()) == 1;
                }
                EVP_MD_CTX_free(mctx);
                return ok ? ErrorCode::OK : ErrorCode::VERIFICATION_FAILED;
            } else {
                EVP_PKEY_CTX* pctx = EVP_PKEY_CTX_new(pkey, nullptr);
                if (!pctx) return ErrorCode::MEMORY_ALLOCATION_FAILED;
                bool ok = EVP_PKEY_verify_init(pctx) == 1;
                if (ok && op.algo == Algorithm::RSA) {
                    ok = EVP_PKEY_CTX_set_rsa_padding(pctx, toRsaSignPadding(op.padding)) == 1;
                }
                if (ok) {
                    ok = EVP_PKEY_verify(pctx, signature.data(), signature.size(),
                                         op.buffer.data(), op.buffer.size()) == 1;
                }
                EVP_PKEY_CTX_free(pctx);
                return ok ? ErrorCode::OK : ErrorCode::VERIFICATION_FAILED;
            }
        }

        if (op.algo == Algorithm::RSA &&
            (op.purpose == KeyPurpose::ENCRYPT || op.purpose == KeyPurpose::DECRYPT)) {
            EVP_PKEY_CTX* pctx = EVP_PKEY_CTX_new(pkey, nullptr);
            if (!pctx) return ErrorCode::MEMORY_ALLOCATION_FAILED;
            bool ok = (op.purpose == KeyPurpose::ENCRYPT)
                ? (EVP_PKEY_encrypt_init(pctx) == 1)
                : (EVP_PKEY_decrypt_init(pctx) == 1);
            int rpad = toRsaEncPadding(op.padding);
            if (ok) ok = EVP_PKEY_CTX_set_rsa_padding(pctx, rpad) == 1;
            if (ok && rpad == RSA_PKCS1_OAEP_PADDING) {
                const EVP_MD* oaep_md = md ? md : EVP_sha1();
                ok = EVP_PKEY_CTX_set_rsa_oaep_md(pctx, oaep_md) == 1 &&
                     EVP_PKEY_CTX_set_rsa_mgf1_md(pctx, EVP_sha1()) == 1;
            }
            size_t out_len = 0;
            if (ok) {
                ok = (op.purpose == KeyPurpose::ENCRYPT)
                    ? (EVP_PKEY_encrypt(pctx, nullptr, &out_len, op.buffer.data(), op.buffer.size()) == 1)
                    : (EVP_PKEY_decrypt(pctx, nullptr, &out_len, op.buffer.data(), op.buffer.size()) == 1);
            }
            if (ok) {
                out_bytes->resize(out_len);
                ok = (op.purpose == KeyPurpose::ENCRYPT)
                    ? (EVP_PKEY_encrypt(pctx, out_bytes->data(), &out_len, op.buffer.data(), op.buffer.size()) == 1)
                    : (EVP_PKEY_decrypt(pctx, out_bytes->data(), &out_len, op.buffer.data(), op.buffer.size()) == 1);
                if (ok) out_bytes->resize(out_len);
            }
            EVP_PKEY_CTX_free(pctx);
            return ok ? ErrorCode::OK : ErrorCode::UNKNOWN_ERROR;
        }

        return ErrorCode::UNSUPPORTED_PURPOSE;
    }

    uint8_t mHmacNonce[32]{};
    std::mutex mLock;
    uint64_t mNextHandle = 100;
    std::map<uint64_t, ActiveOperation> mOps;
};

/* =========================================================================
 * Comprehensive Self-Test (vold streaming AES-GCM + HMAC + RSA-2048 + EC P-256)
 * ========================================================================= */
static int runSelfTest() {
    sp<SoftKeymaster4Device> km = new SoftKeymaster4Device();

    /* 1. Exact AOSP vold KeyStorage.cpp streaming AES-256-GCM contract:
     *    - Encrypt: update(64B pt) -> 64B ct; finish(0B) -> EXACTLY 16B MAC
     *    - Decrypt: update(64B ct || 16B MAC = 80B) -> 64B pt; finish(0B) -> 0B + OK
     *    - Tampered tag: decrypt finish() MUST return VERIFICATION_FAILED! */
    {
        hidl_vec<KeyParameter> params;
        params.resize(4);
        params[0].tag = Tag::ALGORITHM; params[0].f.algorithm = Algorithm::AES;
        params[1].tag = Tag::KEY_SIZE; params[1].f.integer = 256;
        params[2].tag = Tag::BLOCK_MODE; params[2].f.blockMode = BlockMode::GCM;
        params[3].tag = Tag::MIN_MAC_LENGTH; params[3].f.integer = 128;

        ErrorCode err = ErrorCode::UNKNOWN_ERROR;
        hidl_vec<uint8_t> blob;
        km->generateKey(params, [&](ErrorCode e, const hidl_vec<uint8_t>& b, const KeyCharacteristics&) {
            err = e; blob = b;
        });
        if (err != ErrorCode::OK || blob.size() < 48) {
            std::fprintf(stderr, "[FAIL] AES generateKey err=%d\n", static_cast<int>(err));
            return 1;
        }

        uint64_t h = 0;
        hidl_vec<uint8_t> nonce;
        km->begin(KeyPurpose::ENCRYPT, blob, params, {},
                  [&](ErrorCode e, const hidl_vec<KeyParameter>& outp, uint64_t handle) {
                      err = e; h = handle;
                      for (const auto& p : outp) if (p.tag == Tag::NONCE) nonce = p.blob;
                  });
        if (err != ErrorCode::OK || nonce.size() != 12) return 2;

        hidl_vec<uint8_t> pt;
        pt.resize(64);
        for (size_t i = 0; i < 64; i++) pt[i] = static_cast<uint8_t>(0xA0 + i);

        hidl_vec<uint8_t> body, mac;
        km->update(h, {}, pt, {}, {}, [&](ErrorCode e, uint32_t consumed, const hidl_vec<KeyParameter>&, const hidl_vec<uint8_t>& out) {
            err = e;
            if (consumed != 64) err = ErrorCode::UNKNOWN_ERROR;
            body = out;
        });
        if (err != ErrorCode::OK || body.size() != 64) {
            std::fprintf(stderr, "[FAIL] vold encrypt update() returned %zu B (want 64 B), err=%d\n",
                         body.size(), static_cast<int>(err));
            return 3;
        }
        km->finish(h, {}, {}, {}, {}, {}, [&](ErrorCode e, const hidl_vec<KeyParameter>&, const hidl_vec<uint8_t>& out) {
            err = e; mac = out;
        });
        if (err != ErrorCode::OK || mac.size() != 16) {
            std::fprintf(stderr, "[FAIL] vold encrypt finish() returned %zu B MAC (want 16 B), err=%d\n",
                         mac.size(), static_cast<int>(err));
            return 4;
        }

        /* Decrypt via vold's exact update(body||mac) + finish(empty) */
        hidl_vec<uint8_t> body_and_mac;
        body_and_mac.resize(80);
        std::memcpy(body_and_mac.data(), body.data(), 64);
        std::memcpy(body_and_mac.data() + 64, mac.data(), 16);

        hidl_vec<KeyParameter> dec_params;
        dec_params.resize(2);
        dec_params[0].tag = Tag::BLOCK_MODE; dec_params[0].f.blockMode = BlockMode::GCM;
        dec_params[1].tag = Tag::NONCE; dec_params[1].blob = nonce;
        km->begin(KeyPurpose::DECRYPT, blob, dec_params, {},
                  [&](ErrorCode e, const hidl_vec<KeyParameter>&, uint64_t handle) { err = e; h = handle; });
        if (err != ErrorCode::OK) return 5;

        hidl_vec<uint8_t> dec_upd, dec_fin;
        km->update(h, {}, body_and_mac, {}, {}, [&](ErrorCode e, uint32_t, const hidl_vec<KeyParameter>&, const hidl_vec<uint8_t>& out) {
            err = e; dec_upd = out;
        });
        if (err != ErrorCode::OK || dec_upd.size() != 64) {
            std::fprintf(stderr, "[FAIL] vold decrypt update(80B) returned %zu B (want 64 B)\n", dec_upd.size());
            return 6;
        }
        km->finish(h, {}, {}, {}, {}, {}, [&](ErrorCode e, const hidl_vec<KeyParameter>&, const hidl_vec<uint8_t>& out) {
            err = e; dec_fin = out;
        });
        if (err != ErrorCode::OK || dec_fin.size() != 0 ||
            std::memcmp(dec_upd.data(), pt.data(), 64) != 0) {
            std::fprintf(stderr, "[FAIL] vold decrypt mismatch err=%d fin=%zu\n",
                         static_cast<int>(err), dec_fin.size());
            return 7;
        }

        /* Tampered tag MUST fail */
        body_and_mac[79] ^= 0xFF;
        km->begin(KeyPurpose::DECRYPT, blob, dec_params, {},
                  [&](ErrorCode e, const hidl_vec<KeyParameter>&, uint64_t handle) { err = e; h = handle; });
        km->update(h, {}, body_and_mac, {}, {}, [&](ErrorCode, uint32_t, const hidl_vec<KeyParameter>&, const hidl_vec<uint8_t>&) {});
        km->finish(h, {}, {}, {}, {}, {}, [&](ErrorCode e, const hidl_vec<KeyParameter>&, const hidl_vec<uint8_t>&) { err = e; });
        if (err != ErrorCode::VERIFICATION_FAILED) {
            std::fprintf(stderr, "[FAIL] tampered GCM tag did not fail (err=%d)\n", static_cast<int>(err));
            return 8;
        }
    }

    /* 2. RSA-2048 generateKey -> getKeyCharacteristics -> exportKey(X509) -> SIGN/VERIFY */
    {
        hidl_vec<KeyParameter> params;
        params.resize(5);
        params[0].tag = Tag::ALGORITHM; params[0].f.algorithm = Algorithm::RSA;
        params[1].tag = Tag::KEY_SIZE; params[1].f.integer = 2048;
        params[2].tag = Tag::RSA_PUBLIC_EXPONENT; params[2].f.longInteger = 65537;
        params[3].tag = Tag::DIGEST; params[3].f.digest = Digest::SHA_2_256;
        params[4].tag = Tag::PADDING; params[4].f.paddingMode = PaddingMode::RSA_PKCS1_1_5_SIGN;

        ErrorCode err = ErrorCode::UNKNOWN_ERROR;
        hidl_vec<uint8_t> blob, spki;
        km->generateKey(params, [&](ErrorCode e, const hidl_vec<uint8_t>& b, const KeyCharacteristics&) {
            err = e; blob = b;
        });
        if (err != ErrorCode::OK) return 10;

        KeyCharacteristics kc{};
        km->getKeyCharacteristics(blob, {}, {}, [&](ErrorCode e, const KeyCharacteristics& c) { err = e; kc = c; });
        if (err != ErrorCode::OK || kc.hardwareEnforced.size() < 4) return 11;

        km->exportKey(KeyFormat::X509, blob, {}, {}, [&](ErrorCode e, const hidl_vec<uint8_t>& pub) {
            err = e; spki = pub;
        });
        if (err != ErrorCode::OK || spki.size() < 200) {
            std::fprintf(stderr, "[FAIL] RSA exportKey(X509) err=%d len=%zu\n", static_cast<int>(err), spki.size());
            return 12;
        }

        uint64_t h = 0;
        hidl_vec<uint8_t> msg, sig;
        const char* s = "LPA-KeyStore-init-RSA2048-test";
        msg.resize(std::strlen(s));
        std::memcpy(msg.data(), s, msg.size());

        km->begin(KeyPurpose::SIGN, blob, params, {}, [&](ErrorCode e, const hidl_vec<KeyParameter>&, uint64_t handle) {
            err = e; h = handle;
        });
        if (err != ErrorCode::OK) return 13;
        km->finish(h, {}, msg, {}, {}, {}, [&](ErrorCode e, const hidl_vec<KeyParameter>&, const hidl_vec<uint8_t>& out) {
            err = e; sig = out;
        });
        if (err != ErrorCode::OK || sig.size() != 256) return 14;

        km->begin(KeyPurpose::VERIFY, blob, params, {}, [&](ErrorCode e, const hidl_vec<KeyParameter>&, uint64_t handle) {
            err = e; h = handle;
        });
        km->finish(h, {}, msg, sig, {}, {}, [&](ErrorCode e, const hidl_vec<KeyParameter>&, const hidl_vec<uint8_t>&) {
            err = e;
        });
        if (err != ErrorCode::OK) return 15;
    }

    /* 3. EC P-256 generateKey -> exportKey(X509) -> SIGN/VERIFY */
    {
        hidl_vec<KeyParameter> params;
        params.resize(3);
        params[0].tag = Tag::ALGORITHM; params[0].f.algorithm = Algorithm::EC;
        params[1].tag = Tag::EC_CURVE; params[1].f.ecCurve = EcCurve::P_256;
        params[2].tag = Tag::DIGEST; params[2].f.digest = Digest::SHA_2_256;

        ErrorCode err = ErrorCode::UNKNOWN_ERROR;
        hidl_vec<uint8_t> blob, spki, sig;
        km->generateKey(params, [&](ErrorCode e, const hidl_vec<uint8_t>& b, const KeyCharacteristics&) {
            err = e; blob = b;
        });
        if (err != ErrorCode::OK) return 20;
        km->exportKey(KeyFormat::X509, blob, {}, {}, [&](ErrorCode e, const hidl_vec<uint8_t>& pub) {
            err = e; spki = pub;
        });
        if (err != ErrorCode::OK || spki.size() < 80) return 21;

        uint64_t h = 0;
        hidl_vec<uint8_t> msg;
        const char* s = "EC-P256-KeyStore-test";
        msg.resize(std::strlen(s));
        std::memcpy(msg.data(), s, msg.size());

        km->begin(KeyPurpose::SIGN, blob, params, {}, [&](ErrorCode e, const hidl_vec<KeyParameter>&, uint64_t handle) {
            err = e; h = handle;
        });
        km->finish(h, {}, msg, {}, {}, {}, [&](ErrorCode e, const hidl_vec<KeyParameter>&, const hidl_vec<uint8_t>& out) {
            err = e; sig = out;
        });
        if (err != ErrorCode::OK || sig.size() < 64) return 22;

        km->begin(KeyPurpose::VERIFY, blob, params, {}, [&](ErrorCode e, const hidl_vec<KeyParameter>&, uint64_t handle) {
            err = e; h = handle;
        });
        km->finish(h, {}, msg, sig, {}, {}, [&](ErrorCode e, const hidl_vec<KeyParameter>&, const hidl_vec<uint8_t>&) {
            err = e;
        });
        if (err != ErrorCode::OK) return 23;
    }

    std::printf("[PASS] oww251 keymaster@4.0-soft vold streaming AES-256-GCM (64B update + 16B MAC) + RSA-2048 + EC-P256 verified\n");
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--self-test") == 0) {
        return runSelfTest();
    }

    ALOGI("Starting OWW251 software HIDL keymaster@4.0 service (BoringSSL streaming AES-GCM/CBC/CTR/ECB + HMAC + RSA/EC)");
    android::hardware::configureRpcThreadpool(4, true);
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
