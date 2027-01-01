/*
 * Genuine Samsung WPC ADT Wireless Charger Authenticator for SM-L705F (Exynos W1000).
 *
 * Implements Samsung's official AccessoryManager wireless charger authentication
 * protocol over /dev/batt_misc (cps4019_charger.c SB_WRL_MISC_CMD):
 *   1. Triggered event-driven on batt_misc_event bits [12:9]:
 *      SB_WRL_AUTH_START (0x200) or SB_WRL_AUTH_RETRY (0x1200).
 *   2. Step 1 (COMMAND_PUB_KEY): sends APDU 00 16 00 00 52, waits for
 *      SB_WRL_AUTH_RECEIVED (0x400), reads 84-byte response
 *      (chipPubKey[40] || rootSig_r[21] || rootSig_s[21] || SW[2]),
 *      and verifies ECDSA-SHA1 over SEC 2 secp160r1 against Samsung's
 *      official Root Public Key (SW 9000 -> key 1, SW 9010 -> key 3).
 *   3. Step 2 (COMMAND_VERIFICATION): generates 16-byte CSPRNG challenge
 *      (RAND_bytes), sends APDU 00 76 00 00 10 || rand[16], waits for
 *      SB_WRL_AUTH_RECEIVED (0x400), reads 44-byte response
 *      (sig_r[21] || sig_s[21] || SW[2]), and verifies ECDSA-SHA1 over
 *      secp160r1 against the authenticated chipPubKey.
 *   4. Revalidates live attachment generation, wireless attachment, shutdown state,
 *      and non-terminal auth state immediately before reporting to /dev/batt_misc:
 *      - [0x01] ONLY when BOTH Step 1 and Step 2 cryptographically pass AND session
 *        generation is still current.
 *      - [0x02] when certificate, challenge signature, or APDU SW fails AND session
 *        generation is still current.
 *      - No result byte on detach/timeout/IO abort/stale generation (stock reason 28/101).
 *
 * Security invariant: No bypass, no hardcoded pass, no spoofing. Genuine
 * ECDSA-SHA1-secp160r1 verification via BoringSSL/OpenSSL libcrypto.
 */

#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#if !defined(GW_WPC_AUTH_NO_OPENSSL)
#include <openssl/bn.h>
#include <openssl/ec.h>
#include <openssl/ecdsa.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#endif

#if defined(__linux__) || defined(__ANDROID__)
#include <cerrno>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>
#endif

namespace gw_wpc_auth {

// Samsung sec_battery / cps4019 batt_misc_event auth state bitfield [12:9]
static constexpr uint32_t kMiscEventWirelessAuthMask = 0x1e00u;
static constexpr unsigned kMiscEventWirelessAuthShift = 9u;

enum class WpcAuthMiscState : int {
    None = 0,      // 0x000 (also cleared transiently before ADT SENT in cps4019_wpc_send_adt_data)
    Start = 1,     // 0x200 (SB_WRL_AUTH_START)
    Received = 2,  // 0x400 (SB_WRL_AUTH_RECEIVED)
    Sent = 3,      // 0x600 (SB_WRL_AUTH_SENT)
    Fail = 4,      // 0x800 (SB_WRL_AUTH_FAIL)
    Error = 5,     // 0xa00 (SB_WRL_AUTH_ERROR)
    Timeout = 6,   // 0xc00 (SB_WRL_AUTH_TIMEOUT)
    Pass = 8,      // 0x1000 (SB_WRL_AUTH_PASS)
    Retry = 9,     // 0x1200 (SB_WRL_AUTH_RETRY)
};

inline WpcAuthMiscState extractAuthMiscState(int miscEvent) {
    if (miscEvent < 0) return WpcAuthMiscState::None;
    const uint32_t raw = (static_cast<uint32_t>(miscEvent) & kMiscEventWirelessAuthMask) >>
                         kMiscEventWirelessAuthShift;
    return static_cast<WpcAuthMiscState>(raw);
}

inline bool isAuthTriggerState(WpcAuthMiscState st) {
    return st == WpcAuthMiscState::Start || st == WpcAuthMiscState::Retry;
}

// Note: WpcAuthMiscState::None (0) is NOT terminal during an active APDU write because
// cps4019 clears BATT_MISC_EVENT_WIRELESS_AUTH_MASK to 0 right before asserting SENT (0x600).
// Confirmed detach is signaled via wirelessOnline==false / attachment generation bump.
inline bool isAuthTerminalAbortState(WpcAuthMiscState st) {
    return st == WpcAuthMiscState::Fail || st == WpcAuthMiscState::Error ||
           st == WpcAuthMiscState::Timeout;
}

// Samsung WPC ADT APDU constants (productId=0x55: keySize=40, sigSize=42)
static constexpr size_t kChipPubKeySize = 40;
static constexpr size_t kUncompressedPubKeySize = 41;  // 0x04 || X(20) || Y(20)
static constexpr size_t kSigCompSize = 21;
static constexpr size_t kSigTotalSize = 42;
static constexpr size_t kChallengeSize = 16;
static constexpr size_t kStatusWordSize = 2;
static constexpr size_t kPubKeyRespSize = kChipPubKeySize + kSigTotalSize + kStatusWordSize;  // 84
static constexpr size_t kVerifyRespSize = kSigTotalSize + kStatusWordSize;                     // 44
static constexpr size_t kMaxAdtReadSize = 236;                                                 // 0xec

static constexpr uint8_t kCmdReqPubKey[5] = {0x00, 0x16, 0x00, 0x00, 0x52};
static constexpr uint8_t kCmdVerifyPrefix[5] = {0x00, 0x76, 0x00, 0x00, 0x10};
static constexpr uint8_t kAuthResultPassByte = 0x01;
static constexpr uint8_t kAuthResultFailByte = 0x02;

// Official Samsung Root Public Keys (SEC 1 uncompressed secp160r1 points, verified from
// stock L705FXXS3BZF4 /system/lib/libaccauthentication_jni.so).
static constexpr uint8_t kSamsungRootPubKey1[kUncompressedPubKeySize] = {
    0x04, 0x51, 0xAD, 0x62, 0x6D, 0x15, 0x66, 0x2C, 0x30, 0xA9, 0x03, 0xA8, 0x19, 0x31,
    0xE9, 0xF0, 0xC1, 0x08, 0x83, 0xED, 0x3B, 0x5E, 0x1B, 0x20, 0x93, 0x30, 0xD0, 0xC9,
    0xA1, 0xDC, 0xC5, 0x8D, 0xCE, 0x36, 0xD6, 0xE7, 0x24, 0x1A, 0x0D, 0xF6, 0xFB,
};

static constexpr uint8_t kSamsungRootPubKey3[kUncompressedPubKeySize] = {
    0x04, 0x2C, 0xDC, 0x55, 0xA5, 0xE6, 0xC9, 0xD0, 0xF6, 0x87, 0xB8, 0xAC, 0x02, 0x1C,
    0x90, 0x27, 0xDC, 0x3F, 0x15, 0xCF, 0x20, 0x16, 0x9B, 0x92, 0x86, 0xCA, 0x0E, 0x94,
    0x9A, 0xA9, 0xED, 0x7D, 0x3A, 0xE6, 0xA9, 0x2B, 0x03, 0xA6, 0xD5, 0xD0, 0x77,
};

// Standard SEC 2 secp160r1 domain parameters (verified byte-for-byte from libaccauthentication_jni.so).
static constexpr uint8_t kSecp160r1P[20] = {
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x7F, 0xFF, 0xFF, 0xFF,
};
static constexpr uint8_t kSecp160r1A[20] = {
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,
    0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x7F, 0xFF, 0xFF, 0xFC,
};
static constexpr uint8_t kSecp160r1B[20] = {
    0x1C, 0x97, 0xBE, 0xFC, 0x54, 0xBD, 0x7A, 0x8B, 0x65, 0xAC,
    0xF8, 0x9F, 0x81, 0xD4, 0xD4, 0xAD, 0xC5, 0x65, 0xFA, 0x45,
};
static constexpr uint8_t kSecp160r1Gx[20] = {
    0x4A, 0x96, 0xB5, 0x68, 0x8E, 0xF5, 0x73, 0x28, 0x46, 0x64,
    0x69, 0x89, 0x68, 0xC3, 0x8B, 0xB9, 0x13, 0xCB, 0xFC, 0x82,
};
static constexpr uint8_t kSecp160r1Gy[20] = {
    0x23, 0xA6, 0x28, 0x55, 0x31, 0x68, 0x94, 0x7D, 0x59, 0xDC,
    0xC9, 0x12, 0x04, 0x23, 0x51, 0x37, 0x7A, 0xC5, 0xFB, 0x32,
};
static constexpr uint8_t kSecp160r1N[21] = {
    0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
    0xF4, 0xC8, 0xF9, 0x27, 0xAE, 0xD3, 0xCA, 0x75, 0x22, 0x57,
};

struct ParsedCertResponse {
    uint8_t chipPubKey[kChipPubKeySize] = {};
    uint8_t sigR[kSigCompSize] = {};
    uint8_t sigS[kSigCompSize] = {};
    uint8_t sw1 = 0;
    uint8_t sw2 = 0;
    int rootKeyIndex = 0;  // 1 (90 00) or 3 (90 10)
};

struct ParsedChallengeResponse {
    uint8_t sigR[kSigCompSize] = {};
    uint8_t sigS[kSigCompSize] = {};
    uint8_t sw1 = 0;
    uint8_t sw2 = 0;
};

inline bool isSuccessStatusWord(uint8_t sw1, uint8_t sw2, int* rootKeyIndexOut = nullptr) {
    if (sw1 == 0x90 && sw2 == 0x00) {
        if (rootKeyIndexOut) *rootKeyIndexOut = 1;
        return true;
    }
    if (sw1 == 0x90 && sw2 == 0x10) {
        if (rootKeyIndexOut) *rootKeyIndexOut = 3;
        return true;
    }
    return false;
}

inline bool parsePubKeyResponse(const uint8_t* raw, size_t len, ParsedCertResponse* out) {
    if (!raw || !out || len < kStatusWordSize) return false;
    out->sw1 = raw[len - 2];
    out->sw2 = raw[len - 1];
    out->rootKeyIndex = 0;
    if (len != kPubKeyRespSize) return false;
    if (!isSuccessStatusWord(out->sw1, out->sw2, &out->rootKeyIndex)) return false;
    std::memcpy(out->chipPubKey, raw, kChipPubKeySize);
    std::memcpy(out->sigR, raw + kChipPubKeySize, kSigCompSize);
    std::memcpy(out->sigS, raw + kChipPubKeySize + kSigCompSize, kSigCompSize);
    return true;
}

inline bool parseChallengeResponse(const uint8_t* raw, size_t len, ParsedChallengeResponse* out) {
    if (!raw || !out || len < kStatusWordSize) return false;
    out->sw1 = raw[len - 2];
    out->sw2 = raw[len - 1];
    if (len != kVerifyRespSize) return false;
    if (!isSuccessStatusWord(out->sw1, out->sw2, nullptr)) return false;
    std::memcpy(out->sigR, raw, kSigCompSize);
    std::memcpy(out->sigS, raw + kSigCompSize, kSigCompSize);
    return true;
}

inline void buildVerificationApdu(const uint8_t rand16[kChallengeSize], uint8_t out21[21]) {
    std::memcpy(out21, kCmdVerifyPrefix, sizeof(kCmdVerifyPrefix));
    std::memcpy(out21 + sizeof(kCmdVerifyPrefix), rand16, kChallengeSize);
}

inline const uint8_t* selectRootPublicKey(int rootKeyIndex) {
    if (rootKeyIndex == 1) return kSamsungRootPubKey1;
    if (rootKeyIndex == 3) return kSamsungRootPubKey3;
    return nullptr;
}

class IWpcCryptoVerifier {
public:
    virtual ~IWpcCryptoVerifier() = default;
    virtual bool fillRandom(uint8_t* out, size_t len) const = 0;
    virtual bool verifyEcdsaSha1Secp160r1(const uint8_t pubKey41[kUncompressedPubKeySize],
                                          const uint8_t* msg, size_t msgLen,
                                          const uint8_t sigR[kSigCompSize],
                                          const uint8_t sigS[kSigCompSize]) const = 0;
    virtual bool isValidPublicKeyPoint(const uint8_t pubKey41[kUncompressedPubKeySize]) const = 0;
};

#if !defined(GW_WPC_AUTH_NO_OPENSSL)
class BoringSslWpcCrypto final : public IWpcCryptoVerifier {
public:
    struct BnDeleter { void operator()(BIGNUM* p) const { BN_free(p); } };
    struct BnCtxDeleter { void operator()(BN_CTX* p) const { BN_CTX_free(p); } };
    struct EcGroupDeleter { void operator()(EC_GROUP* p) const { EC_GROUP_free(p); } };
    struct EcPointDeleter { void operator()(EC_POINT* p) const { EC_POINT_free(p); } };
    struct EcKeyDeleter { void operator()(EC_KEY* p) const { EC_KEY_free(p); } };
    struct EcdsaSigDeleter { void operator()(ECDSA_SIG* p) const { ECDSA_SIG_free(p); } };
    struct EvpMdCtxDeleter { void operator()(EVP_MD_CTX* p) const { EVP_MD_CTX_free(p); } };

    static std::unique_ptr<EC_GROUP, EcGroupDeleter> createSecp160r1Group() {
        std::unique_ptr<BN_CTX, BnCtxDeleter> ctx(BN_CTX_new());
        if (!ctx) return nullptr;
        std::unique_ptr<BIGNUM, BnDeleter> p(BN_bin2bn(kSecp160r1P, sizeof(kSecp160r1P), nullptr));
        std::unique_ptr<BIGNUM, BnDeleter> a(BN_bin2bn(kSecp160r1A, sizeof(kSecp160r1A), nullptr));
        std::unique_ptr<BIGNUM, BnDeleter> b(BN_bin2bn(kSecp160r1B, sizeof(kSecp160r1B), nullptr));
        std::unique_ptr<BIGNUM, BnDeleter> gx(BN_bin2bn(kSecp160r1Gx, sizeof(kSecp160r1Gx), nullptr));
        std::unique_ptr<BIGNUM, BnDeleter> gy(BN_bin2bn(kSecp160r1Gy, sizeof(kSecp160r1Gy), nullptr));
        std::unique_ptr<BIGNUM, BnDeleter> n(BN_bin2bn(kSecp160r1N, sizeof(kSecp160r1N), nullptr));
        if (!p || !a || !b || !gx || !gy || !n) return nullptr;

        std::unique_ptr<EC_GROUP, EcGroupDeleter> group(
            EC_GROUP_new_curve_GFp(p.get(), a.get(), b.get(), ctx.get()));
        if (!group) return nullptr;

        std::unique_ptr<EC_POINT, EcPointDeleter> gen(EC_POINT_new(group.get()));
        if (!gen) return nullptr;
        if (EC_POINT_set_affine_coordinates_GFp(group.get(), gen.get(),
                                                gx.get(), gy.get(), ctx.get()) != 1) {
            return nullptr;
        }
        if (EC_GROUP_set_generator(group.get(), gen.get(), n.get(), BN_value_one()) != 1) {
            return nullptr;
        }
        return group;
    }

    static std::unique_ptr<EC_KEY, EcKeyDeleter> loadPublicKey(
        const EC_GROUP* group, const uint8_t pubKey41[kUncompressedPubKeySize], BN_CTX* ctx) {
        if (!group || !pubKey41 || pubKey41[0] != 0x04) return nullptr;
        std::unique_ptr<EC_KEY, EcKeyDeleter> key(EC_KEY_new());
        if (!key || EC_KEY_set_group(key.get(), group) != 1) return nullptr;
        std::unique_ptr<EC_POINT, EcPointDeleter> pt(EC_POINT_new(group));
        if (!pt) return nullptr;
        if (EC_POINT_oct2point(group, pt.get(), pubKey41, kUncompressedPubKeySize, ctx) != 1) {
            return nullptr;
        }
        if (EC_KEY_set_public_key(key.get(), pt.get()) != 1) return nullptr;
        if (EC_KEY_check_key(key.get()) != 1) return nullptr;
        return key;
    }

    static bool computeSha1(const uint8_t* msg, size_t msgLen, uint8_t digestOut[20]) {
        if (!msg || msgLen == 0 || !digestOut) return false;
        std::unique_ptr<EVP_MD_CTX, EvpMdCtxDeleter> md(EVP_MD_CTX_new());
        if (!md) return false;
        unsigned int outLen = 0;
        if (EVP_DigestInit_ex(md.get(), EVP_sha1(), nullptr) != 1) return false;
        if (EVP_DigestUpdate(md.get(), msg, msgLen) != 1) return false;
        if (EVP_DigestFinal_ex(md.get(), digestOut, &outLen) != 1) return false;
        return outLen == 20;
    }

    bool fillRandom(uint8_t* out, size_t len) const override {
        if (!out || len == 0) return false;
        return RAND_bytes(out, static_cast<int>(len)) == 1;
    }

    bool isValidPublicKeyPoint(const uint8_t pubKey41[kUncompressedPubKeySize]) const override {
        auto group = createSecp160r1Group();
        std::unique_ptr<BN_CTX, BnCtxDeleter> ctx(BN_CTX_new());
        if (!group || !ctx) return false;
        return loadPublicKey(group.get(), pubKey41, ctx.get()) != nullptr;
    }

    bool verifyEcdsaSha1Secp160r1(const uint8_t pubKey41[kUncompressedPubKeySize],
                                  const uint8_t* msg, size_t msgLen,
                                  const uint8_t sigR[kSigCompSize],
                                  const uint8_t sigS[kSigCompSize]) const override {
        if (!pubKey41 || !msg || msgLen == 0 || !sigR || !sigS) return false;
        auto group = createSecp160r1Group();
        std::unique_ptr<BN_CTX, BnCtxDeleter> ctx(BN_CTX_new());
        if (!group || !ctx) return false;
        auto key = loadPublicKey(group.get(), pubKey41, ctx.get());
        if (!key) return false;

        uint8_t digest[20] = {};
        if (!computeSha1(msg, msgLen, digest)) return false;

        BIGNUM* bnR = BN_bin2bn(sigR, static_cast<int>(kSigCompSize), nullptr);
        BIGNUM* bnS = BN_bin2bn(sigS, static_cast<int>(kSigCompSize), nullptr);
        if (!bnR || !bnS) {
            BN_free(bnR);
            BN_free(bnS);
            return false;
        }
        std::unique_ptr<ECDSA_SIG, EcdsaSigDeleter> sig(ECDSA_SIG_new());
        if (!sig) {
            BN_free(bnR);
            BN_free(bnS);
            return false;
        }
        if (ECDSA_SIG_set0(sig.get(), bnR, bnS) != 1) {
            BN_free(bnR);
            BN_free(bnS);
            return false;
        }
        return ECDSA_do_verify(digest, sizeof(digest), sig.get(), key.get()) == 1;
    }
};
#endif

inline bool verifySamsungCertificate(const IWpcCryptoVerifier& crypto,
                                     const ParsedCertResponse& cert,
                                     const uint8_t* overrideRootKey41 = nullptr) {
    const uint8_t* rootKey = overrideRootKey41 ? overrideRootKey41
                                               : selectRootPublicKey(cert.rootKeyIndex);
    if (!rootKey) return false;
    uint8_t chipPub41[kUncompressedPubKeySize] = {};
    chipPub41[0] = 0x04;
    std::memcpy(chipPub41 + 1, cert.chipPubKey, kChipPubKeySize);
    if (!crypto.isValidPublicKeyPoint(chipPub41)) return false;
    return crypto.verifyEcdsaSha1Secp160r1(rootKey, cert.chipPubKey, kChipPubKeySize,
                                          cert.sigR, cert.sigS);
}

inline bool verifySamsungChallenge(const IWpcCryptoVerifier& crypto,
                                   const uint8_t chipPubKey40[kChipPubKeySize],
                                   const uint8_t rand16[kChallengeSize],
                                   const ParsedChallengeResponse& resp) {
    uint8_t chipPub41[kUncompressedPubKeySize] = {};
    chipPub41[0] = 0x04;
    std::memcpy(chipPub41 + 1, chipPubKey40, kChipPubKeySize);
    return crypto.verifyEcdsaSha1Secp160r1(chipPub41, rand16, kChallengeSize,
                                          resp.sigR, resp.sigS);
}

enum class WpcAuthOutcome {
    Verified,  // Both certificate & challenge signature cryptographically verified
    Rejected,  // Crypto verification or APDU status failed
    Aborted,   // Transport error, timeout, detach, stale generation, or shutdown -> report nothing
};

struct WpcAuthReport {
    WpcAuthOutcome outcome = WpcAuthOutcome::Aborted;
    bool resultDelivered = false;
    bool resultDiscardedStale = false;
    int rootKeyIndex = 0;
    uint8_t sw1 = 0;
    uint8_t sw2 = 0;
    const char* stage = "init";
};

class IWpcAdtTransport {
public:
    virtual ~IWpcAdtTransport() = default;
    virtual bool openSession() = 0;
    virtual void closeSession() = 0;
    // Write APDU command, wait for SB_WRL_AUTH_RECEIVED (0x400), and read response.
    // Returns response length (>0), or <=0 on abort/timeout/transport error.
    virtual int transceiveApdu(const uint8_t* cmd, size_t cmdLen,
                               uint8_t* respOut, size_t respCap) = 0;
    // Revalidate that the attachment/transaction that started this handshake is still active
    // and non-terminal immediately before submitting a 0x01/0x02 verdict.
    virtual bool isSessionStillValid() const { return true; }
    // Report final verification verdict (0x01 pass / 0x02 fail) to cps4019 via fresh open/write/close.
    virtual bool reportVerificationResult(bool verified) = 0;
};

// Execute the complete 2-step genuine Samsung WPC ADT authentication exchange.
// Guarantees:
// - reportVerificationResult(true) [0x01] is called IF AND ONLY IF both certificate
//   and challenge ECDSA-SHA1-secp160r1 signatures cryptographically verify AND
//   transport.isSessionStillValid() remains true immediately prior to submission.
// - Stale/detached/aborted sessions NEVER submit 0x01 or 0x02.
inline WpcAuthReport runWpcAdtAuthentication(IWpcAdtTransport& transport,
                                             const IWpcCryptoVerifier& crypto,
                                             const uint8_t* overrideRootKey41 = nullptr) {
    WpcAuthReport report{};
    auto submitVerdict = [&](bool verified, WpcAuthOutcome intendedOutcome, const char* stage) {
        transport.closeSession();
        if (!transport.isSessionStillValid()) {
            report.stage = "stale_before_report";
            report.outcome = WpcAuthOutcome::Aborted;
            report.resultDelivered = false;
            report.resultDiscardedStale = true;
            return;
        }
        report.stage = stage;
        report.outcome = intendedOutcome;
        report.resultDelivered = transport.reportVerificationResult(verified);
    };

    if (!transport.openSession()) {
        report.stage = "open";
        report.outcome = WpcAuthOutcome::Aborted;
        return report;
    }

    uint8_t rxBuf[kMaxAdtReadSize] = {};

    // Step 1: COMMAND_PUB_KEY (00 16 00 00 52)
    report.stage = "pub_key_io";
    const int certLen = transport.transceiveApdu(kCmdReqPubKey, sizeof(kCmdReqPubKey),
                                                 rxBuf, sizeof(rxBuf));
    if (certLen <= 0) {
        transport.closeSession();
        report.outcome = WpcAuthOutcome::Aborted;
        return report;
    }

    ParsedCertResponse cert{};
    if (!parsePubKeyResponse(rxBuf, static_cast<size_t>(certLen), &cert)) {
        report.sw1 = cert.sw1;
        report.sw2 = cert.sw2;
        submitVerdict(false, WpcAuthOutcome::Rejected, "pub_key_parse");
        return report;
    }
    report.rootKeyIndex = cert.rootKeyIndex;
    report.sw1 = cert.sw1;
    report.sw2 = cert.sw2;

    if (!verifySamsungCertificate(crypto, cert, overrideRootKey41)) {
        submitVerdict(false, WpcAuthOutcome::Rejected, "cert_verify");
        return report;
    }

    // Step 2: COMMAND_VERIFICATION (00 76 00 00 10 || CSPRNG[16])
    uint8_t randNum[kChallengeSize] = {};
    if (!crypto.fillRandom(randNum, sizeof(randNum))) {
        report.stage = "rng";
        report.outcome = WpcAuthOutcome::Aborted;
        transport.closeSession();
        return report;
    }
    uint8_t verifyCmd[21] = {};
    buildVerificationApdu(randNum, verifyCmd);

    report.stage = "challenge_io";
    const int sigLen = transport.transceiveApdu(verifyCmd, sizeof(verifyCmd),
                                                rxBuf, sizeof(rxBuf));
    if (sigLen <= 0) {
        transport.closeSession();
        report.outcome = WpcAuthOutcome::Aborted;
        return report;
    }

    ParsedChallengeResponse challengeResp{};
    if (!parseChallengeResponse(rxBuf, static_cast<size_t>(sigLen), &challengeResp)) {
        report.sw1 = challengeResp.sw1;
        report.sw2 = challengeResp.sw2;
        submitVerdict(false, WpcAuthOutcome::Rejected, "challenge_parse");
        return report;
    }
    report.sw1 = challengeResp.sw1;
    report.sw2 = challengeResp.sw2;

    if (!verifySamsungChallenge(crypto, cert.chipPubKey, randNum, challengeResp)) {
        submitVerdict(false, WpcAuthOutcome::Rejected, "challenge_verify");
        return report;
    }

    // Both cryptographic checks passed! Revalidate attachment generation & report 0x01.
    submitVerdict(true, WpcAuthOutcome::Verified, "verified");
    return report;
}

#if defined(__linux__) || defined(__ANDROID__)
// Kernel ABI for /dev/batt_misc (verified against stock ARM32 libaccauthentication_jni.so
// @ 0x27ac / 0x2828 and cps4019_charger.c SB_WRL_MISC_CMD):
//   pid=0xa020, type=0x01, dir=0x00(write)/0x01(read), size, data_ptr
// On ARM32: sizeof(SbWrlMiscData) == 12, ioctl cmd == 0xc00c4200.
struct SbWrlMiscData {
    uint16_t pid;
    uint8_t type;
    uint8_t dir;
    uint32_t size;
    uintptr_t dataPtr;
};

#if defined(__arm__)
static_assert(sizeof(SbWrlMiscData) == 12, "ARM32 SbWrlMiscData ABI must be 12 bytes");
#endif

static constexpr unsigned long kSbWrlMiscCmd = _IOWR('B', 0, SbWrlMiscData);
#if defined(__arm__)
static_assert(kSbWrlMiscCmd == 0xc00c4200UL, "ARM32 SB_WRL_MISC_CMD must be 0xc00c4200");
#endif

static constexpr uint16_t kSbWrlMiscPid = 0xa020u;
static constexpr uint8_t kSbWrlMiscType = 0x01u;
static constexpr uint8_t kSbWrlMiscDirOut = 0x00u;
static constexpr uint8_t kSbWrlMiscDirIn = 0x01u;
static constexpr const char* kBattMiscDevPath = "/dev/batt_misc";
#endif

// Low-level raw device I/O interface used by WpcAdtAuthService so the real async
// worker state machine (generation tracking, transient None clears, queued RETRY,
// detach-during-verify, shutdown ordering) is directly host-testable on any OS.
class IBattMiscDeviceIo {
public:
    virtual ~IBattMiscDeviceIo() = default;
    virtual int openDev() = 0;
    virtual void closeDev(int fd) = 0;
    virtual int ioctlWrite(int fd, const uint8_t* data, size_t len) = 0;
    virtual int ioctlRead(int fd, uint8_t* buf, size_t cap) = 0;
};

#if defined(__linux__) || defined(__ANDROID__)
class PosixBattMiscDeviceIo final : public IBattMiscDeviceIo {
public:
    int openDev() override {
        int fd = -1;
        do {
            fd = open(kBattMiscDevPath, O_RDWR | O_CLOEXEC);
        } while (fd < 0 && errno == EINTR);
        return fd;
    }
    void closeDev(int fd) override {
        if (fd >= 0) close(fd);
    }
    int ioctlWrite(int fd, const uint8_t* data, size_t len) override {
        SbWrlMiscData req{};
        req.pid = kSbWrlMiscPid;
        req.type = kSbWrlMiscType;
        req.dir = kSbWrlMiscDirOut;
        req.size = static_cast<uint32_t>(len);
        req.dataPtr = reinterpret_cast<uintptr_t>(data);
        int ret = -1;
        do {
            ret = ioctl(fd, kSbWrlMiscCmd, &req);
        } while (ret < 0 && errno == EINTR);
        return ret;
    }
    int ioctlRead(int fd, uint8_t* buf, size_t cap) override {
        SbWrlMiscData req{};
        req.pid = kSbWrlMiscPid;
        req.type = kSbWrlMiscType;
        req.dir = kSbWrlMiscDirIn;
        req.size = static_cast<uint32_t>(cap);
        req.dataPtr = reinterpret_cast<uintptr_t>(buf);
        int ret = -1;
        do {
            ret = ioctl(fd, kSbWrlMiscCmd, &req);
        } while (ret < 0 && errno == EINTR);
        return ret;
    }
};
#endif

struct WpcAuthTimings {
    int preWriteSettleMs = 15;
    int apduTimeoutMs = 5000;
    int safetyPollIntervalMs = 100;
    int coalescedAcceptMs = 1500;
    int transientRetryBackoffMs = 500;
};

// Event-driven WPC ADT authenticator worker designed for health21_bridge_service.
// - Zero CPU / zero wakeups when idle (blocks indefinitely on condition_variable).
// - Tracks attachment generation (mAttachGen) so stale results from a detached or
//   superseded session are NEVER submitted and NEVER mark a newer attachment verified.
// - Handles transient batt_misc_event=0 (None) clears before SENT (0x600), queued
//   RETRY arriving mid-session, bounded retry on transient open/IO abort, and
//   non-blocking requestStop() so thermal shutdown runs BEFORE joining the worker.
class WpcAdtAuthService {
public:
    using MiscEventReader = std::function<int()>;
    using WirelessAttachReader = std::function<bool()>;
    using LogCallback = std::function<void(const char* level, const char* msg)>;
    using Timings = WpcAuthTimings;

    static constexpr int kMaxAttemptsPerAttach = 3;

    WpcAdtAuthService(MiscEventReader readMiscEvent,
                      WirelessAttachReader readWirelessAttached,
                      LogCallback logger,
                      std::shared_ptr<IBattMiscDeviceIo> devIo = nullptr,
                      std::shared_ptr<IWpcCryptoVerifier> crypto = nullptr,
                      const uint8_t* overrideRootKey41 = nullptr,
                      WpcAuthTimings timings = WpcAuthTimings{})
        : mReadMiscEvent(std::move(readMiscEvent)),
          mReadWirelessAttached(std::move(readWirelessAttached)),
          mLog(std::move(logger)),
          mDevIo(std::move(devIo)),
          mCrypto(std::move(crypto)),
          mOverrideRootKey41(overrideRootKey41),
          mTimings(timings) {
#if defined(__linux__) || defined(__ANDROID__)
        if (!mDevIo) mDevIo = std::make_shared<PosixBattMiscDeviceIo>();
#endif
#if !defined(GW_WPC_AUTH_NO_OPENSSL)
        if (!mCrypto) mCrypto = std::make_shared<BoringSslWpcCrypto>();
#endif
    }

    ~WpcAdtAuthService() { stop(); }

    void start() {
        std::lock_guard<std::mutex> lk(mMu);
        if (mStarted) return;
        mStarted = true;
        mStop = false;
        mThread = std::thread([this]() { workerLoop(); });
    }

    // Non-blocking cancellation signal: call BEFORE restoring batt_swelling_control=0
    // on shutdown so thermal safety is never delayed by an in-flight /dev/batt_misc ioctl.
    void requestStop() {
        std::lock_guard<std::mutex> lk(mMu);
        mStop = true;
        ++mAttachGen;
        mCv.notify_all();
    }

    void stop() {
        {
            std::lock_guard<std::mutex> lk(mMu);
            if (!mStarted) return;
            mStop = true;
            ++mAttachGen;
            mCv.notify_all();
        }
        if (mThread.joinable()) mThread.join();
        std::lock_guard<std::mutex> lk(mMu);
        mStarted = false;
    }

    bool isRunningAuth() const {
        return mRunningAuth.load(std::memory_order_acquire);
    }

    // Non-blocking notification from health21 netlink uevent / sysfs monitor.
    void notifyMiscEvent(int miscEvent, bool wirelessOnline) {
        const WpcAuthMiscState st = extractAuthMiscState(miscEvent);
        std::lock_guard<std::mutex> lk(mMu);
        const bool prevWireless = mWirelessOnline;
        mWirelessOnline = wirelessOnline;
        mLastMiscEvent = miscEvent;
        mLastState = st;
        ++mEventSeq;

        if (!wirelessOnline) {
            if (prevWireless) ++mAttachGen;
            mAttemptsThisAttach = 0;
            mVerifiedThisAttach = false;
            mQueuedRetry = false;
            mPendingTrigger = false;
            mLastTriggeredState = WpcAuthMiscState::None;
            mStateChangedSinceTrigger = true;
            mCv.notify_all();
            return;
        }

        if (!prevWireless) {
            // Fresh attachment session: invalidate any lingering state from prior attach.
            ++mAttachGen;
            mAttemptsThisAttach = 0;
            mVerifiedThisAttach = false;
            mQueuedRetry = false;
            mLastTriggeredState = WpcAuthMiscState::None;
            mStateChangedSinceTrigger = true;
        }

        if (st == WpcAuthMiscState::Pass) {
            mAttemptsThisAttach = 0;
            mVerifiedThisAttach = true;
            mQueuedRetry = false;
            mLastTriggeredState = WpcAuthMiscState::Pass;
            mStateChangedSinceTrigger = false;
        } else {
            if (st == WpcAuthMiscState::Retry) {
                mVerifiedThisAttach = false;
            }
            if (st != mLastTriggeredState) {
                mStateChangedSinceTrigger = true;
            }
        }

        if (mWaitingForResponse) {
            if (st != WpcAuthMiscState::Received) {
                mSawClearSinceWrite = true;
            } else if (mSawClearSinceWrite) {
                mResponseReady = true;
            }
            if (st == WpcAuthMiscState::Retry) {
                mQueuedRetry = true;
            }
            mCv.notify_all();
            return;
        }

        if (mRunningAuth.load(std::memory_order_relaxed)) {
            // Preserve fresh START/RETRY triggers arriving while a previous worker run completes.
            if (st == WpcAuthMiscState::Retry) {
                mQueuedRetry = true;
                mCv.notify_all();
            } else if (isAuthTriggerState(st) && !mVerifiedThisAttach) {
                mPendingTrigger = true;
                mLastTriggeredState = st;
                mStateChangedSinceTrigger = false;
                mCv.notify_all();
            }
            return;
        }

        if (isAuthTriggerState(st) && !mVerifiedThisAttach) {
            if (mAttemptsThisAttach < kMaxAttemptsPerAttach &&
                (mStateChangedSinceTrigger || st != mLastTriggeredState)) {
                mPendingTrigger = true;
                mLastTriggeredState = st;
                mStateChangedSinceTrigger = false;
                mCv.notify_all();
            }
        }
    }

private:
    class ServiceTransport final : public IWpcAdtTransport {
    public:
        ServiceTransport(WpcAdtAuthService* owner, uint64_t attachGen)
            : mOwner(owner), mAttachGen(attachGen) {}
        ~ServiceTransport() override { closeSession(); }

        bool openSession() override {
            if (!mOwner->mDevIo) return false;
            if (mFd >= 0) return true;
            if (!mOwner->isGenerationActive(mAttachGen, /*checkLiveSysfs=*/false)) return false;
            mFd = mOwner->mDevIo->openDev();
            if (mFd < 0) {
                mOwner->log("W", "open(/dev/batt_misc) failed");
                return false;
            }
            return true;
        }

        void closeSession() override {
            if (mFd >= 0 && mOwner->mDevIo) {
                mOwner->mDevIo->closeDev(mFd);
                mFd = -1;
            }
        }

        bool isSessionStillValid() const override {
            return mOwner->isGenerationActive(mAttachGen, /*checkLiveSysfs=*/true);
        }

        int transceiveApdu(const uint8_t* cmd, size_t cmdLen,
                           uint8_t* respOut, size_t respCap) override {
            if (!mOwner->mDevIo || mFd < 0 || !cmd || cmdLen == 0 ||
                !respOut || respCap < kMaxAdtReadSize) {
                return -1;
            }
            if (mOwner->mTimings.preWriteSettleMs > 0 &&
                !mOwner->sleepInterruptibleMs(mOwner->mTimings.preWriteSettleMs, mAttachGen)) {
                return -1;
            }

            {
                std::lock_guard<std::mutex> lk(mOwner->mMu);
                if (mOwner->mStop || !mOwner->mWirelessOnline || mOwner->mAttachGen != mAttachGen) {
                    return -1;
                }
                mOwner->mWaitingForResponse = true;
                mOwner->mResponseReady = false;
                mOwner->mSawClearSinceWrite = (mOwner->mLastState != WpcAuthMiscState::Received);
            }

            const int written = mOwner->mDevIo->ioctlWrite(mFd, cmd, cmdLen);
            if (written != static_cast<int>(cmdLen)) {
                {
                    std::lock_guard<std::mutex> lk(mOwner->mMu);
                    mOwner->mWaitingForResponse = false;
                }
                char buf[96];
                std::snprintf(buf, sizeof(buf), "ioctl write len=%zu failed ret=%d", cmdLen, written);
                mOwner->log("W", buf);
                return -1;
            }

            if (!mOwner->waitForAdtReceived(mAttachGen, mOwner->mTimings.apduTimeoutMs)) {
                return -1;
            }

            if (!mOwner->isGenerationActive(mAttachGen, /*checkLiveSysfs=*/false)) {
                return -1;
            }

            const int n = mOwner->mDevIo->ioctlRead(mFd, respOut, kMaxAdtReadSize);
            if (n <= 0 || static_cast<size_t>(n) > respCap) {
                char buf[96];
                std::snprintf(buf, sizeof(buf), "ioctl read failed ret=%d", n);
                mOwner->log("W", buf);
                return -1;
            }
            return n;
        }

        bool reportVerificationResult(bool verified) override {
            if (!mOwner->mDevIo) return false;
            if (!isSessionStillValid()) return false;
            const int fd = mOwner->mDevIo->openDev();
            if (fd < 0) {
                mOwner->log("W", "result open(/dev/batt_misc) failed");
                return false;
            }
            // Final check immediately before writing the 1-byte verdict to /dev/batt_misc.
            if (!isSessionStillValid()) {
                mOwner->mDevIo->closeDev(fd);
                return false;
            }
            uint8_t byte = verified ? kAuthResultPassByte : kAuthResultFailByte;
            const int ret = mOwner->mDevIo->ioctlWrite(fd, &byte, 1);
            mOwner->mDevIo->closeDev(fd);
            return ret == 1;
        }

    private:
        WpcAdtAuthService* mOwner;
        uint64_t mAttachGen;
        int mFd = -1;
    };

    void log(const char* level, const char* msg) const {
        if (mLog) mLog(level, msg);
    }

    bool isGenerationActive(uint64_t attachGen, bool checkLiveSysfs) const {
        {
            std::lock_guard<std::mutex> lk(mMu);
            if (mStop || !mWirelessOnline || mAttachGen != attachGen ||
                isAuthTerminalAbortState(mLastState)) {
                return false;
            }
        }
        if (checkLiveSysfs) {
            if (mReadWirelessAttached && !mReadWirelessAttached()) return false;
            if (mReadMiscEvent) {
                const int liveMisc = mReadMiscEvent();
                // Fail-closed: unavailable/unreadable live misc state cannot authorize submission.
                if (liveMisc < 0 || isAuthTerminalAbortState(extractAuthMiscState(liveMisc))) {
                    return false;
                }
            }
            std::lock_guard<std::mutex> lk(mMu);
            if (mStop || !mWirelessOnline || mAttachGen != attachGen ||
                isAuthTerminalAbortState(mLastState)) {
                return false;
            }
        }
        return true;
    }

    bool sleepInterruptibleMs(int ms, uint64_t attachGen) {
        std::unique_lock<std::mutex> lk(mMu);
        return !mCv.wait_for(lk, std::chrono::milliseconds(ms), [this, attachGen]() {
            return mStop || !mWirelessOnline || mAttachGen != attachGen ||
                   isAuthTerminalAbortState(mLastState);
        });
    }

    bool waitForAdtReceived(uint64_t attachGen, int timeoutMs) {
        const auto startTp = std::chrono::steady_clock::now();
        const auto deadline = startTp + std::chrono::milliseconds(timeoutMs);

        std::unique_lock<std::mutex> lk(mMu);
        for (;;) {
            // Terminal / detach / generation checks ALWAYS take precedence over mResponseReady.
            if (mStop || !mWirelessOnline || mAttachGen != attachGen ||
                isAuthTerminalAbortState(mLastState)) {
                mWaitingForResponse = false;
                return false;
            }
            if (mResponseReady) {
                mWaitingForResponse = false;
                return true;
            }
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) {
                mWaitingForResponse = false;
                return false;
            }
            const auto wakeAt =
                (std::min)(deadline, now + std::chrono::milliseconds(mTimings.safetyPollIntervalMs));
            mCv.wait_until(lk, wakeAt, [this, attachGen]() {
                return mStop || !mWirelessOnline || mAttachGen != attachGen ||
                       isAuthTerminalAbortState(mLastState) || mResponseReady;
            });
            if (mStop || !mWirelessOnline || mAttachGen != attachGen ||
                isAuthTerminalAbortState(mLastState) || mResponseReady) {
                continue;
            }
            // Safety fallback: sample live sysfs in case a netlink uevent was dropped/coalesced,
            // discarding the sample if a newer notification or generation change raced while unlocked.
            const uint64_t seqBeforeUnlock = mEventSeq;
            const uint64_t genBeforeUnlock = mAttachGen;
            lk.unlock();
            const bool liveAttached = mReadWirelessAttached ? mReadWirelessAttached() : true;
            const int sampled = mReadMiscEvent ? mReadMiscEvent() : -1;
            lk.lock();
            if (mStop || mAttachGen != genBeforeUnlock || mEventSeq != seqBeforeUnlock) {
                continue;
            }
            if (!liveAttached) {
                mWirelessOnline = false;
                ++mAttachGen;
                continue;
            }
            if (sampled >= 0) {
                const WpcAuthMiscState st = extractAuthMiscState(sampled);
                mLastMiscEvent = sampled;
                mLastState = st;
                if (st != WpcAuthMiscState::Received) {
                    mSawClearSinceWrite = true;
                } else if (mSawClearSinceWrite) {
                    mResponseReady = true;
                }
            }
        }
    }

    void workerLoop() {
        for (;;) {
            uint64_t runAttachGen = 0;
            {
                std::unique_lock<std::mutex> lk(mMu);
                mCv.wait(lk, [this]() { return mStop || mPendingTrigger || mQueuedRetry; });
                if (mStop) break;
                mPendingTrigger = false;
                mQueuedRetry = false;
                if (!mWirelessOnline || mVerifiedThisAttach ||
                    mAttemptsThisAttach >= kMaxAttemptsPerAttach || !mCrypto || !mDevIo) {
                    continue;
                }
                ++mAttemptsThisAttach;
                runAttachGen = mAttachGen;
                mRunningAuth.store(true, std::memory_order_release);
            }

            ServiceTransport transport(this, runAttachGen);
            const WpcAuthReport report =
                runWpcAdtAuthentication(transport, *mCrypto, mOverrideRootKey41);

            int lastMiscForLog = 0;
            bool scheduleTransientRetry = false;
            {
                std::lock_guard<std::mutex> lk(mMu);
                lastMiscForLog = mLastMiscEvent;
                mWaitingForResponse = false;
                mRunningAuth.store(false, std::memory_order_release);
                const bool sameAttach = (mAttachGen == runAttachGen) && mWirelessOnline && !mStop;
                if (sameAttach) {
                    if (report.outcome == WpcAuthOutcome::Verified && report.resultDelivered) {
                        mAttemptsThisAttach = 0;
                        // Only mark verified if no superseding START or RETRY arrived while completing.
                        if (!mQueuedRetry && !mPendingTrigger) {
                            mVerifiedThisAttach = true;
                        }
                    } else if ((report.outcome == WpcAuthOutcome::Aborted ||
                                !report.resultDelivered) &&
                               !report.resultDiscardedStale &&
                               isAuthTriggerState(mLastState) &&
                               mAttemptsThisAttach < kMaxAttemptsPerAttach) {
                        scheduleTransientRetry = true;
                    }
                }
            }

            char msg[224];
            if (report.outcome == WpcAuthOutcome::Verified && report.resultDelivered) {
                std::snprintf(msg, sizeof(msg),
                              "VERIFIED (rootKey=%d, cert=OK, challenge=OK) -> wrote 0x01",
                              report.rootKeyIndex);
                log("I", msg);
            } else if (report.outcome == WpcAuthOutcome::Verified && !report.resultDelivered) {
                std::snprintf(msg, sizeof(msg),
                              "VERIFIED_DELIVERY_FAILED (rootKey=%d, stage=%s) -> 0x01 NOT delivered",
                              report.rootKeyIndex, report.stage);
                log("W", msg);
            } else if (report.outcome == WpcAuthOutcome::Rejected && report.resultDelivered) {
                std::snprintf(msg, sizeof(msg),
                              "REJECTED (stage=%s, rootKey=%d, sw=%02x%02x) -> wrote 0x02",
                              report.stage, report.rootKeyIndex, report.sw1, report.sw2);
                log("W", msg);
            } else if (report.outcome == WpcAuthOutcome::Rejected && !report.resultDelivered) {
                std::snprintf(msg, sizeof(msg),
                              "REJECTED_DELIVERY_FAILED (stage=%s, rootKey=%d, sw=%02x%02x) -> 0x02 NOT delivered",
                              report.stage, report.rootKeyIndex, report.sw1, report.sw2);
                log("W", msg);
            } else {
                std::snprintf(msg, sizeof(msg),
                              "ABORTED (stage=%s, stale=%d, misc=0x%x)",
                              report.stage, report.resultDiscardedStale ? 1 : 0,
                              static_cast<unsigned>(lastMiscForLog));
                log("I", msg);
            }

            if (scheduleTransientRetry &&
                sleepInterruptibleMs(mTimings.transientRetryBackoffMs, runAttachGen)) {
                std::lock_guard<std::mutex> lk(mMu);
                if (!mStop && mWirelessOnline && mAttachGen == runAttachGen &&
                    !mVerifiedThisAttach && mAttemptsThisAttach < kMaxAttemptsPerAttach &&
                    isAuthTriggerState(mLastState)) {
                    mPendingTrigger = true;
                }
            }
        }
    }

    MiscEventReader mReadMiscEvent;
    WirelessAttachReader mReadWirelessAttached;
    LogCallback mLog;
    std::shared_ptr<IBattMiscDeviceIo> mDevIo;
    std::shared_ptr<IWpcCryptoVerifier> mCrypto;
    const uint8_t* mOverrideRootKey41 = nullptr;
    Timings mTimings;

    mutable std::mutex mMu;
    std::condition_variable mCv;
    std::thread mThread;
    bool mStarted = false;
    bool mStop = false;
    bool mPendingTrigger = false;
    bool mQueuedRetry = false;
    bool mWirelessOnline = false;
    bool mWaitingForResponse = false;
    bool mSawClearSinceWrite = false;
    bool mResponseReady = false;
    bool mVerifiedThisAttach = false;
    bool mStateChangedSinceTrigger = true;
    int mLastMiscEvent = 0;
    WpcAuthMiscState mLastState = WpcAuthMiscState::None;
    WpcAuthMiscState mLastTriggeredState = WpcAuthMiscState::None;
    uint64_t mAttachGen = 0;
    uint64_t mEventSeq = 0;
    int mAttemptsThisAttach = 0;
    std::atomic<bool> mRunningAuth{false};
};

}  // namespace gw_wpc_auth
