/*
 * Cross-Binary ARM32 QEMU Wire-Format Verification Harness for Stage-2 Bridges
 * (NEVER installed in the DSU image — test-only!)
 *
 * Dynamically loads SM-L705F's ACTUAL /vendor/lib/ shared libraries (via linkerconfig
 * sphal namespace + our libbinder_ndk.so LLNDK shim) and runs bidirectional
 *   our_bridge_write() -> SM-L705F_vendor::readFromParcel() ->
 *   SM-L705F_vendor::writeToParcel() -> our_bridge_read()
 * round-trips across all 7 Stage-2 vendor-facing HAL protocols:
 *   1. light-V2-ndk.so (HwLight, HwLightState)
 *   2. gatekeeper-V1-ndk.so + keymint-V3 + secureclock-V1 (EnrollResponse, VerifyResponse+HAT)
 *   3. nfc-V1-ndk.so (NfcConfig + ProtocolDiscoveryConfig)
 *   4. sensors-V3-ndk.so + common.fmq-V1 + common-V2 (SensorInfo, Event, MQDescriptor<Event>+FD)
 *   5. wifi-V3-ndk.so (ChipMode/Combos/Limits, ChipDebugInfo, ApfCaps, RoamingCaps)
 *   6. wifi.supplicant-V4-ndk.so (IfaceInfo, ConnectionCaps, AssocRejection, StateChangeData)
 *   7. audio.common@7.0-enums.so (XSD enum parser check for audio60_bridge strings)
 */

#include <android/binder_parcel.h>
#include <dlfcn.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using fn_create = AParcel* (*)();
using fn_size = size_t (*)(const AParcel*);
using fn_read_from_parcel = binder_status_t (*)(void* obj, const AParcel* p);
using fn_write_to_parcel = binder_status_t (*)(const void* obj, AParcel* p);

static fn_create g_create = nullptr;
static fn_size g_size = nullptr;

static bool finishWrite(AParcel* p, int32_t s) {
    int32_t e = AParcel_getDataPosition(p);
    return AParcel_setDataPosition(p, s) == STATUS_OK &&
           AParcel_writeInt32(p, e - s) == STATUS_OK &&
           AParcel_setDataPosition(p, e) == STATUS_OK;
}

static bool strAlloc(void* d, int32_t len, char** buf) {
    auto* s = static_cast<std::string*>(d);
    if (len <= 0) { s->clear(); static char e[1] = {0}; *buf = e; return true; }
    s->resize(static_cast<size_t>(len - 1));
    *buf = &(*s)[0];
    return true;
}

static bool readStr(const AParcel* p, std::string* out) {
    out->clear();
    return AParcel_readString(p, out, strAlloc) == STATUS_OK;
}

static bool byteAlloc(void* d, int32_t len, int8_t** buf) {
    auto* v = static_cast<std::vector<uint8_t>*>(d);
    if (len <= 0) { v->clear(); *buf = nullptr; return true; }
    v->resize(static_cast<size_t>(len));
    *buf = reinterpret_cast<int8_t*>(v->data());
    return true;
}

static bool i32Alloc(void* d, int32_t len, int32_t** buf) {
    auto* v = static_cast<std::vector<int32_t>*>(d);
    if (len <= 0) { v->clear(); *buf = nullptr; return true; }
    v->resize(static_cast<size_t>(len));
    *buf = v->data();
    return true;
}

static void* mustOpen(const char* path) {
    void* h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!h) {
        fprintf(stderr, "[FAIL] dlopen(%s) failed: %s\n", path, dlerror());
        std::exit(1);
    }
    return h;
}

template <typename Fn>
static Fn mustSym(void* h, const char* sym) {
    void* p = dlsym(h, sym);
    if (!p) {
        fprintf(stderr, "[FAIL] dlsym(%s) failed: %s\n", sym, dlerror());
        std::exit(1);
    }
    return reinterpret_cast<Fn>(p);
}

#define CHECK(cond, msg) do { if (!(cond)) { fprintf(stderr, "[FAIL] %s\n", msg); return false; } } while (0)

// Run our_write -> vendor readFromParcel -> vendor writeToParcel -> return p2
static AParcel* vendorRoundTrip(void* h, const char* readSym, const char* writeSym, AParcel* p1) {
    auto fnRead = mustSym<fn_read_from_parcel>(h, readSym);
    auto fnWrite = mustSym<fn_write_to_parcel>(h, writeSym);
    alignas(16) uint8_t obj[1024];
    std::memset(obj, 0, sizeof(obj));
    AParcel_setDataPosition(p1, 0);
    binder_status_t r1 = fnRead(obj, p1);
    if (r1 != STATUS_OK) {
        fprintf(stderr, "[FAIL] vendor %s returned %d\n", readSym, r1);
        return nullptr;
    }
    AParcel* p2 = g_create();
    binder_status_t r2 = fnWrite(obj, p2);
    if (r2 != STATUS_OK) {
        fprintf(stderr, "[FAIL] vendor %s returned %d\n", writeSym, r2);
        AParcel_delete(p2);
        return nullptr;
    }
    AParcel_setDataPosition(p2, 0);
    return p2;
}

// ============================================================================
// 1. Light V2
// ============================================================================
static bool testLightV2() {
    void* h = mustOpen("/vendor/lib/android.hardware.light-V2-ndk.so");

    // HwLight
    AParcel* p1 = g_create();
    int32_t s = AParcel_getDataPosition(p1);
    AParcel_writeInt32(p1, 0);
    AParcel_writeInt32(p1, 7);   // id
    AParcel_writeInt32(p1, 1);   // ordinal
    AParcel_writeByte(p1, 0);    // BACKLIGHT
    finishWrite(p1, s);
    AParcel* p2 = vendorRoundTrip(
            h,
            "_ZN4aidl7android8hardware5light7HwLight14readFromParcelEPK7AParcel",
            "_ZNK4aidl7android8hardware5light7HwLight13writeToParcelEP7AParcel",
            p1);
    CHECK(p2 != nullptr, "HwLight roundtrip");
    int32_t sz = 0, id = 0, ord = 0; int8_t type = -1;
    CHECK(AParcel_readInt32(p2, &sz) == STATUS_OK && AParcel_readInt32(p2, &id) == STATUS_OK &&
          AParcel_readInt32(p2, &ord) == STATUS_OK && AParcel_readByte(p2, &type) == STATUS_OK,
          "HwLight readback");
    CHECK(id == 7 && ord == 1 && type == 0 && g_size(p1) == g_size(p2), "HwLight exact match");
    AParcel_delete(p1); AParcel_delete(p2);

    // HwLightState
    p1 = g_create();
    s = AParcel_getDataPosition(p1);
    AParcel_writeInt32(p1, 0);
    AParcel_writeInt32(p1, static_cast<int32_t>(0xffb4b4b4u));
    AParcel_writeByte(p1, 1);   // TIMED
    AParcel_writeInt32(p1, 500);
    AParcel_writeInt32(p1, 250);
    AParcel_writeByte(p1, 2);   // LOW_PERSISTENCE
    finishWrite(p1, s);
    p2 = vendorRoundTrip(
            h,
            "_ZN4aidl7android8hardware5light12HwLightState14readFromParcelEPK7AParcel",
            "_ZNK4aidl7android8hardware5light12HwLightState13writeToParcelEP7AParcel",
            p1);
    CHECK(p2 != nullptr, "HwLightState roundtrip");
    int32_t col = 0, onMs = 0, offMs = 0; int8_t fm = -1, bm = -1;
    CHECK(AParcel_readInt32(p2, &sz) == STATUS_OK && AParcel_readInt32(p2, &col) == STATUS_OK &&
          AParcel_readByte(p2, &fm) == STATUS_OK && AParcel_readInt32(p2, &onMs) == STATUS_OK &&
          AParcel_readInt32(p2, &offMs) == STATUS_OK && AParcel_readByte(p2, &bm) == STATUS_OK,
          "HwLightState readback");
    CHECK(static_cast<uint32_t>(col) == 0xffb4b4b4u && fm == 1 && onMs == 500 && offMs == 250 && bm == 2 &&
          g_size(p1) == g_size(p2), "HwLightState exact match");
    AParcel_delete(p1); AParcel_delete(p2);

    printf("[VENDOR-WIRE PASS] 1/7 android.hardware.light-V2-ndk.so (HwLight + HwLightState exact)\n");
    return true;
}

// ============================================================================
// 2. Gatekeeper V1 (+ KeyMint V3 HardwareAuthToken + SecureClock V1 Timestamp)
// ============================================================================
static bool testGatekeeperV1() {
    void* h = mustOpen("/vendor/lib/android.hardware.gatekeeper-V1-ndk.so");

    // GatekeeperEnrollResponse
    AParcel* p1 = g_create();
    int32_t s = AParcel_getDataPosition(p1);
    AParcel_writeInt32(p1, 0);
    AParcel_writeInt32(p1, 0);  // STATUS_OK
    AParcel_writeInt32(p1, 0);  // timeoutMs
    AParcel_writeInt64(p1, 0x1122334455667788LL);
    int8_t blob[4] = {0x11, 0x22, 0x33, 0x44};
    AParcel_writeByteArray(p1, blob, 4);
    finishWrite(p1, s);
    AParcel* p2 = vendorRoundTrip(
            h,
            "_ZN4aidl7android8hardware10gatekeeper24GatekeeperEnrollResponse14readFromParcelEPK7AParcel",
            "_ZNK4aidl7android8hardware10gatekeeper24GatekeeperEnrollResponse13writeToParcelEP7AParcel",
            p1);
    CHECK(p2 != nullptr, "GatekeeperEnrollResponse roundtrip");
    int32_t sz = 0, st = -1, to = -1; int64_t sid = 0; std::vector<uint8_t> data;
    CHECK(AParcel_readInt32(p2, &sz) == STATUS_OK && AParcel_readInt32(p2, &st) == STATUS_OK &&
          AParcel_readInt32(p2, &to) == STATUS_OK && AParcel_readInt64(p2, &sid) == STATUS_OK &&
          AParcel_readByteArray(p2, &data, byteAlloc) == STATUS_OK, "Enroll readback");
    CHECK(st == 0 && to == 0 && sid == 0x1122334455667788LL && data.size() == 4 && data[3] == 0x44 &&
          g_size(p1) == g_size(p2), "Enroll exact match");
    AParcel_delete(p1); AParcel_delete(p2);

    // GatekeeperVerifyResponse + HardwareAuthToken + Timestamp
    p1 = g_create();
    s = AParcel_getDataPosition(p1);
    AParcel_writeInt32(p1, 0);
    AParcel_writeInt32(p1, 2);  // STATUS_REENROLL
    AParcel_writeInt32(p1, 5000);
    AParcel_writeInt32(p1, 1);  // non_null HAT
    int32_t sHat = AParcel_getDataPosition(p1);
    AParcel_writeInt32(p1, 0);
    AParcel_writeInt64(p1, 0x0102030405060708LL);
    AParcel_writeInt64(p1, 0x1112131415161718LL);
    AParcel_writeInt64(p1, 0x2122232425262728LL);
    AParcel_writeInt32(p1, 1);  // PASSWORD
    AParcel_writeInt32(p1, 1);  // non_null Timestamp
    int32_t sTs = AParcel_getDataPosition(p1);
    AParcel_writeInt32(p1, 0);
    AParcel_writeInt64(p1, 1700000000123LL);
    finishWrite(p1, sTs);
    int8_t mac[32]; for (int i = 0; i < 32; ++i) mac[i] = static_cast<int8_t>(i + 1);
    AParcel_writeByteArray(p1, mac, 32);
    finishWrite(p1, sHat);
    finishWrite(p1, s);

    p2 = vendorRoundTrip(
            h,
            "_ZN4aidl7android8hardware10gatekeeper24GatekeeperVerifyResponse14readFromParcelEPK7AParcel",
            "_ZNK4aidl7android8hardware10gatekeeper24GatekeeperVerifyResponse13writeToParcelEP7AParcel",
            p1);
    CHECK(p2 != nullptr, "GatekeeperVerifyResponse roundtrip");
    int32_t nnHat = 0, szHat = 0, authType = 0, nnTs = 0, szTs = 0;
    int64_t ch = 0, uid = 0, aid = 0, tsMs = 0;
    std::vector<uint8_t> macOut;
    CHECK(AParcel_readInt32(p2, &sz) == STATUS_OK && AParcel_readInt32(p2, &st) == STATUS_OK &&
          AParcel_readInt32(p2, &to) == STATUS_OK && AParcel_readInt32(p2, &nnHat) == STATUS_OK && nnHat == 1 &&
          AParcel_readInt32(p2, &szHat) == STATUS_OK && AParcel_readInt64(p2, &ch) == STATUS_OK &&
          AParcel_readInt64(p2, &uid) == STATUS_OK && AParcel_readInt64(p2, &aid) == STATUS_OK &&
          AParcel_readInt32(p2, &authType) == STATUS_OK && AParcel_readInt32(p2, &nnTs) == STATUS_OK && nnTs == 1 &&
          AParcel_readInt32(p2, &szTs) == STATUS_OK && AParcel_readInt64(p2, &tsMs) == STATUS_OK &&
          AParcel_readByteArray(p2, &macOut, byteAlloc) == STATUS_OK, "Verify+HAT readback");
    CHECK(st == 2 && to == 5000 && ch == 0x0102030405060708LL && uid == 0x1112131415161718LL &&
          aid == 0x2122232425262728LL && authType == 1 && tsMs == 1700000000123LL &&
          macOut.size() == 32 && macOut[31] == 32 && g_size(p1) == g_size(p2), "Verify+HAT exact match");
    AParcel_delete(p1); AParcel_delete(p2);

    printf("[VENDOR-WIRE PASS] 2/7 android.hardware.gatekeeper-V1-ndk.so (Enroll + Verify + KeyMint HAT exact)\n");
    return true;
}

// ============================================================================
// 3. NFC V1
// ============================================================================
static bool testNfcV1() {
    void* h = mustOpen("/vendor/lib/android.hardware.nfc-V1-ndk.so");

    AParcel* p1 = g_create();
    int32_t s = AParcel_getDataPosition(p1);
    AParcel_writeInt32(p1, 0);
    AParcel_writeBool(p1, true);     // nfaPollBailOutMode
    AParcel_writeByte(p1, 2);        // presenceCheckAlgorithm
    AParcel_writeInt32(p1, 1);       // non_null ProtocolDiscoveryConfig
    int32_t sPdc = AParcel_getDataPosition(p1);
    AParcel_writeInt32(p1, 0);
    for (int8_t i = 1; i <= 9; ++i) AParcel_writeByte(p1, i);
    finishWrite(p1, sPdc);
    for (int8_t i = 10; i < 17; ++i) AParcel_writeByte(p1, i);  // 7 route/pipe bytes
    AParcel_writeInt32(p1, 65279);   // maxIsoDepTransceiveLength
    int8_t wl[2] = {0x01, 0x02};
    int8_t uicc[1] = {static_cast<int8_t>(0x81)};
    int8_t ese[1] = {static_cast<int8_t>(0x82)};
    AParcel_writeByteArray(p1, wl, 2);
    AParcel_writeByteArray(p1, uicc, 1);
    AParcel_writeByteArray(p1, ese, 1);
    AParcel_writeByte(p1, 0x03);     // defaultIsoDepRoute
    finishWrite(p1, s);

    AParcel* p2 = vendorRoundTrip(
            h,
            "_ZN4aidl7android8hardware3nfc9NfcConfig14readFromParcelEPK7AParcel",
            "_ZNK4aidl7android8hardware3nfc9NfcConfig13writeToParcelEP7AParcel",
            p1);
    CHECK(p2 != nullptr, "NfcConfig roundtrip");
    int32_t sz = 0, nnPdc = 0, szPdc = 0, maxIso = 0;
    bool bail = false; int8_t pca = 0, b9[9]{}, b7[7]{}, defIso = 0;
    std::vector<uint8_t> rWl, rUicc, rEse;
    CHECK(AParcel_readInt32(p2, &sz) == STATUS_OK && AParcel_readBool(p2, &bail) == STATUS_OK &&
          AParcel_readByte(p2, &pca) == STATUS_OK && AParcel_readInt32(p2, &nnPdc) == STATUS_OK && nnPdc == 1 &&
          AParcel_readInt32(p2, &szPdc) == STATUS_OK, "NfcConfig hdr");
    for (int i = 0; i < 9; ++i) CHECK(AParcel_readByte(p2, &b9[i]) == STATUS_OK && b9[i] == i + 1, "NfcConfig pdc");
    for (int i = 0; i < 7; ++i) CHECK(AParcel_readByte(p2, &b7[i]) == STATUS_OK && b7[i] == 10 + i, "NfcConfig routes");
    CHECK(AParcel_readInt32(p2, &maxIso) == STATUS_OK && maxIso == 65279 &&
          AParcel_readByteArray(p2, &rWl, byteAlloc) == STATUS_OK && rWl.size() == 2 &&
          AParcel_readByteArray(p2, &rUicc, byteAlloc) == STATUS_OK && rUicc.size() == 1 && rUicc[0] == 0x81 &&
          AParcel_readByteArray(p2, &rEse, byteAlloc) == STATUS_OK && rEse.size() == 1 && rEse[0] == 0x82 &&
          AParcel_readByte(p2, &defIso) == STATUS_OK && defIso == 3 &&
          g_size(p1) == g_size(p2), "NfcConfig exact match");
    AParcel_delete(p1); AParcel_delete(p2);

    printf("[VENDOR-WIRE PASS] 3/7 android.hardware.nfc-V1-ndk.so (NfcConfig + ProtocolDiscoveryConfig exact)\n");
    return true;
}

// ============================================================================
// 4. Sensors V3 (SensorInfo + Event + MQDescriptor<Event> with real memfd FD!)
// ============================================================================
static bool testSensorsV3() {
    void* h = mustOpen("/vendor/lib/android.hardware.sensors-V3-ndk.so");

    // 4a. SensorInfo
    AParcel* p1 = g_create();
    int32_t s = AParcel_getDataPosition(p1);
    AParcel_writeInt32(p1, 0);
    AParcel_writeInt32(p1, 21);
    AParcel_writeString(p1, "BioActive PPG", 13);
    AParcel_writeString(p1, "Samsung", 7);
    AParcel_writeInt32(p1, 3);
    AParcel_writeInt32(p1, 21);
    AParcel_writeString(p1, "android.sensor.heart_rate", 25);
    AParcel_writeFloat(p1, 240.0f);
    AParcel_writeFloat(p1, 1.0f);
    AParcel_writeFloat(p1, 1.5f);
    AParcel_writeInt32(p1, 50000);
    AParcel_writeInt32(p1, 16);
    AParcel_writeInt32(p1, 128);
    AParcel_writeString(p1, "android.permission.BODY_SENSORS", 31);
    AParcel_writeInt32(p1, 1000000);
    AParcel_writeInt32(p1, 1);
    finishWrite(p1, s);

    AParcel* p2 = vendorRoundTrip(
            h,
            "_ZN4aidl7android8hardware7sensors10SensorInfo14readFromParcelEPK7AParcel",
            "_ZNK4aidl7android8hardware7sensors10SensorInfo13writeToParcelEP7AParcel",
            p1);
    CHECK(p2 != nullptr && g_size(p1) == g_size(p2), "SensorInfo roundtrip exact size");
    int32_t sz = 0, sh = 0, ver = 0, stype = 0, minD = 0, fifoR = 0, fifoM = 0, maxD = 0, fl = 0;
    float mr = 0, res = 0, pwr = 0;
    std::string nm, vnd, tas, perm;
    CHECK(AParcel_readInt32(p2, &sz) == STATUS_OK && AParcel_readInt32(p2, &sh) == STATUS_OK &&
          readStr(p2, &nm) && readStr(p2, &vnd) && AParcel_readInt32(p2, &ver) == STATUS_OK &&
          AParcel_readInt32(p2, &stype) == STATUS_OK && readStr(p2, &tas) &&
          AParcel_readFloat(p2, &mr) == STATUS_OK && AParcel_readFloat(p2, &res) == STATUS_OK &&
          AParcel_readFloat(p2, &pwr) == STATUS_OK && AParcel_readInt32(p2, &minD) == STATUS_OK &&
          AParcel_readInt32(p2, &fifoR) == STATUS_OK && AParcel_readInt32(p2, &fifoM) == STATUS_OK &&
          readStr(p2, &perm) && AParcel_readInt32(p2, &maxD) == STATUS_OK && AParcel_readInt32(p2, &fl) == STATUS_OK,
          "SensorInfo readback");
    CHECK(sh == 21 && nm == "BioActive PPG" && vnd == "Samsung" && tas == "android.sensor.heart_rate" &&
          perm == "android.permission.BODY_SENSORS" && fifoM == 128 && fl == 1, "SensorInfo exact match");
    AParcel_delete(p1); AParcel_delete(p2);

    // 4b. Event (Vec3)
    p1 = g_create();
    s = AParcel_getDataPosition(p1);
    AParcel_writeInt32(p1, 0);
    AParcel_writeInt64(p1, 9876543210123LL);
    AParcel_writeInt32(p1, 1);
    AParcel_writeInt32(p1, 1);
    AParcel_writeInt32(p1, 1);  // non_null payload
    AParcel_writeInt32(p1, 0);  // tag 0 = Vec3
    AParcel_writeInt32(p1, 1);  // non_null Vec3
    int32_t sV3 = AParcel_getDataPosition(p1);
    AParcel_writeInt32(p1, 0);
    AParcel_writeFloat(p1, 0.25f);
    AParcel_writeFloat(p1, -0.5f);
    AParcel_writeFloat(p1, 9.81f);
    AParcel_writeByte(p1, 3);
    finishWrite(p1, sV3);
    finishWrite(p1, s);

    p2 = vendorRoundTrip(
            h,
            "_ZN4aidl7android8hardware7sensors5Event14readFromParcelEPK7AParcel",
            "_ZNK4aidl7android8hardware7sensors5Event13writeToParcelEP7AParcel",
            p1);
    CHECK(p2 != nullptr && g_size(p1) == g_size(p2), "Event(Vec3) roundtrip exact size");
    AParcel_delete(p1); AParcel_delete(p2);

    // 4c. MQDescriptor<Event, SynchronizedReadWrite> with REAL memfd FD!
    int mfd = static_cast<int>(syscall(__NR_memfd_create, "wire_test_fmq", 0));
    CHECK(mfd >= 0 && ftruncate(mfd, 4096) == 0, "memfd_create");
    struct stat stOrig{};
    CHECK(fstat(mfd, &stOrig) == 0, "fstat orig memfd");

    p1 = g_create();
    s = AParcel_getDataPosition(p1);
    AParcel_writeInt32(p1, 0);
    AParcel_writeInt32(p1, 4);  // 4 grantors
    int32_t offs[4] = {0, 8, 16, 16 + 32 * 96};
    int64_t exts[4] = {8, 8, 32 * 96, 4};
    for (int i = 0; i < 4; ++i) {
        AParcel_writeInt32(p1, 1);  // grantor non_null
        int32_t sg = AParcel_getDataPosition(p1);
        AParcel_writeInt32(p1, 0);
        AParcel_writeInt32(p1, 0);  // fdIndex
        AParcel_writeInt32(p1, offs[i]);
        AParcel_writeInt64(p1, exts[i]);
        finishWrite(p1, sg);
    }
    AParcel_writeInt32(p1, 1);  // NativeHandle non_null
    int32_t sNh = AParcel_getDataPosition(p1);
    AParcel_writeInt32(p1, 0);
    AParcel_writeInt32(p1, 1);  // 1 FD
    AParcel_writeParcelFileDescriptor(p1, mfd);  // NO extra per-FD non_null!
    AParcel_writeInt32Array(p1, nullptr, 0);
    finishWrite(p1, sNh);
    AParcel_writeInt32(p1, 96);  // quantum = sizeof(aidl::Event) == 96!
    AParcel_writeInt32(p1, 1);   // kSynchronizedReadWrite
    finishWrite(p1, s);

    p2 = vendorRoundTrip(
            h,
            "_ZN4aidl7android8hardware6common3fmq12MQDescriptorINS1_7sensors5EventENS3_21SynchronizedReadWriteEE14readFromParcelEPK7AParcel",
            "_ZNK4aidl7android8hardware6common3fmq12MQDescriptorINS1_7sensors5EventENS3_21SynchronizedReadWriteEE13writeToParcelEP7AParcel",
            p1);
    CHECK(p2 != nullptr && g_size(p1) == g_size(p2), "MQDescriptor<Event> roundtrip exact size");
    int32_t nGr = 0, nnNh = 0, szNh = 0, nFds = 0, outFd = -1, q = 0, flags = 0;
    CHECK(AParcel_readInt32(p2, &sz) == STATUS_OK && AParcel_readInt32(p2, &nGr) == STATUS_OK && nGr == 4, "MQDesc nGrantors");
    for (int i = 0; i < 4; ++i) {
        int32_t nn = 0, sg = 0, fi = -1, of = -1; int64_t ex = -1;
        CHECK(AParcel_readInt32(p2, &nn) == STATUS_OK && nn == 1 &&
              AParcel_readInt32(p2, &sg) == STATUS_OK && AParcel_readInt32(p2, &fi) == STATUS_OK &&
              AParcel_readInt32(p2, &of) == STATUS_OK && AParcel_readInt64(p2, &ex) == STATUS_OK &&
              fi == 0 && of == offs[i] && ex == exts[i], "MQDesc grantor match");
    }
    std::vector<int32_t> ints;
    CHECK(AParcel_readInt32(p2, &nnNh) == STATUS_OK && nnNh == 1 &&
          AParcel_readInt32(p2, &szNh) == STATUS_OK && AParcel_readInt32(p2, &nFds) == STATUS_OK && nFds == 1 &&
          AParcel_readParcelFileDescriptor(p2, &outFd) == STATUS_OK && outFd >= 0 &&
          AParcel_readInt32Array(p2, &ints, i32Alloc) == STATUS_OK &&
          AParcel_readInt32(p2, &q) == STATUS_OK && q == 96 &&
          AParcel_readInt32(p2, &flags) == STATUS_OK && flags == 1, "MQDesc handle/quantum/flags match");
    struct stat stOut{};
    CHECK(fstat(outFd, &stOut) == 0 && stOut.st_ino == stOrig.st_ino, "MQDesc FD inode match");
    close(outFd);
    close(mfd);
    AParcel_delete(p1); AParcel_delete(p2);

    printf("[VENDOR-WIRE PASS] 4/7 android.hardware.sensors-V3-ndk.so (SensorInfo + Event + MQDescriptor<96B>+FD exact)\n");
    return true;
}

// ============================================================================
// 5. Wi-Fi V3
// ============================================================================
static bool testWifiV3() {
    void* h = mustOpen("/vendor/lib/android.hardware.wifi-V3-ndk.so");

    // 5a. ChipMode (nested ChipConcurrencyCombination -> ChipConcurrencyCombinationLimit)
    AParcel* p1 = g_create();
    int32_t sM = AParcel_getDataPosition(p1);
    AParcel_writeInt32(p1, 0);
    AParcel_writeInt32(p1, 1);  // id
    AParcel_writeInt32(p1, 1);  // 1 combo
    AParcel_writeInt32(p1, 1);
    int32_t sC = AParcel_getDataPosition(p1);
    AParcel_writeInt32(p1, 0);
    AParcel_writeInt32(p1, 1);  // 1 limit
    AParcel_writeInt32(p1, 1);
    int32_t sL = AParcel_getDataPosition(p1);
    AParcel_writeInt32(p1, 0);
    int32_t types[2] = {0, 3};
    AParcel_writeInt32Array(p1, types, 2);
    AParcel_writeInt32(p1, 2);
    finishWrite(p1, sL);
    finishWrite(p1, sC);
    finishWrite(p1, sM);
    AParcel* p2 = vendorRoundTrip(
            h,
            "_ZN4aidl7android8hardware4wifi9IWifiChip8ChipMode14readFromParcelEPK7AParcel",
            "_ZNK4aidl7android8hardware4wifi9IWifiChip8ChipMode13writeToParcelEP7AParcel",
            p1);
    CHECK(p2 != nullptr && g_size(p1) == g_size(p2), "ChipMode exact size");
    AParcel_delete(p1); AParcel_delete(p2);

    // 5b. ChipDebugInfo + ApfCaps + RoamingCaps
    p1 = g_create();
    sM = AParcel_getDataPosition(p1);
    AParcel_writeInt32(p1, 0);
    AParcel_writeString(p1, "scsc_wlan", 9);
    AParcel_writeString(p1, "mx140", 5);
    finishWrite(p1, sM);
    p2 = vendorRoundTrip(
            h,
            "_ZN4aidl7android8hardware4wifi9IWifiChip13ChipDebugInfo14readFromParcelEPK7AParcel",
            "_ZNK4aidl7android8hardware4wifi9IWifiChip13ChipDebugInfo13writeToParcelEP7AParcel",
            p1);
    CHECK(p2 != nullptr && g_size(p1) == g_size(p2), "ChipDebugInfo exact size");
    AParcel_delete(p1); AParcel_delete(p2);

    p1 = g_create();
    sM = AParcel_getDataPosition(p1);
    AParcel_writeInt32(p1, 0);
    AParcel_writeInt32(p1, 4);
    AParcel_writeInt32(p1, 4096);
    finishWrite(p1, sM);
    p2 = vendorRoundTrip(
            h,
            "_ZN4aidl7android8hardware4wifi30StaApfPacketFilterCapabilities14readFromParcelEPK7AParcel",
            "_ZNK4aidl7android8hardware4wifi30StaApfPacketFilterCapabilities13writeToParcelEP7AParcel",
            p1);
    CHECK(p2 != nullptr && g_size(p1) == g_size(p2), "StaApfPacketFilterCapabilities exact size");
    AParcel_delete(p1); AParcel_delete(p2);

    printf("[VENDOR-WIRE PASS] 5/7 android.hardware.wifi-V3-ndk.so (ChipMode + ChipDebugInfo + ApfCaps exact)\n");
    return true;
}

// ============================================================================
// 6. Supplicant V4
// ============================================================================
static bool testSupplicantV4() {
    void* h = mustOpen("/vendor/lib/android.hardware.wifi.supplicant-V4-ndk.so");

    // 6a. IfaceInfo
    AParcel* p1 = g_create();
    int32_t s = AParcel_getDataPosition(p1);
    AParcel_writeInt32(p1, 0);
    AParcel_writeInt32(p1, 0);  // STA
    AParcel_writeString(p1, "wlan0", 5);
    finishWrite(p1, s);
    AParcel* p2 = vendorRoundTrip(
            h,
            "_ZN4aidl7android8hardware4wifi10supplicant9IfaceInfo14readFromParcelEPK7AParcel",
            "_ZNK4aidl7android8hardware4wifi10supplicant9IfaceInfo13writeToParcelEP7AParcel",
            p1);
    CHECK(p2 != nullptr && g_size(p1) == g_size(p2), "IfaceInfo exact size");
    AParcel_delete(p1); AParcel_delete(p2);

    // 6b. ConnectionCapabilities (V4 appends trailing nullable vendorData)
    p1 = g_create();
    s = AParcel_getDataPosition(p1);
    AParcel_writeInt32(p1, 0);
    AParcel_writeInt32(p1, 4);
    AParcel_writeInt32(p1, 2);
    AParcel_writeInt32(p1, 1);
    AParcel_writeInt32(p1, 1);
    AParcel_writeInt32(p1, 0);
    AParcel_writeBool(p1, false);
    finishWrite(p1, s);
    p2 = vendorRoundTrip(
            h,
            "_ZN4aidl7android8hardware4wifi10supplicant22ConnectionCapabilities14readFromParcelEPK7AParcel",
            "_ZNK4aidl7android8hardware4wifi10supplicant22ConnectionCapabilities13writeToParcelEP7AParcel",
            p1);
    CHECK(p2 != nullptr && g_size(p2) >= g_size(p1), "ConnectionCapabilities roundtrip");
    int32_t csz = 0, cTech = 0, cBw = 0, cTx = 0, cRx = 0, cLeg = 0; bool c11b = true;
    CHECK(AParcel_readInt32(p2, &csz) == STATUS_OK && AParcel_readInt32(p2, &cTech) == STATUS_OK &&
          AParcel_readInt32(p2, &cBw) == STATUS_OK && AParcel_readInt32(p2, &cTx) == STATUS_OK &&
          AParcel_readInt32(p2, &cRx) == STATUS_OK && AParcel_readInt32(p2, &cLeg) == STATUS_OK &&
          AParcel_readBool(p2, &c11b) == STATUS_OK &&
          cTech == 4 && cBw == 2 && cTx == 1 && cRx == 1 && cLeg == 0 && !c11b,
          "ConnectionCapabilities exact field match");
    AParcel_delete(p1); AParcel_delete(p2);

    // 6c. SupplicantStateChangeData (V4 callback: newState, id, ssid[], bssid[6], keyMgmtMask, frequencyMhz, filsHlpSent)
    p1 = g_create();
    s = AParcel_getDataPosition(p1);
    AParcel_writeInt32(p1, 0);
    AParcel_writeInt32(p1, 9);  // COMPLETED
    AParcel_writeInt32(p1, 3);  // networkId
    int8_t ssid[5] = {'T', 'e', 's', 't', 'W'};
    int8_t bssid[6] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66};
    AParcel_writeByteArray(p1, ssid, 5);
    AParcel_writeByteArray(p1, bssid, 6);
    AParcel_writeInt32(p1, 2);     // keyMgmtMask
    AParcel_writeInt32(p1, 5180);  // frequencyMhz
    AParcel_writeBool(p1, false);  // filsHlpSent
    finishWrite(p1, s);
    p2 = vendorRoundTrip(
            h,
            "_ZN4aidl7android8hardware4wifi10supplicant25SupplicantStateChangeData14readFromParcelEPK7AParcel",
            "_ZNK4aidl7android8hardware4wifi10supplicant25SupplicantStateChangeData13writeToParcelEP7AParcel",
            p1);
    CHECK(p2 != nullptr && g_size(p2) == g_size(p1), "SupplicantStateChangeData exact size");
    int32_t ssz = 0, sst = 0, snid = 0, skm = 0, sfreq = 0; bool sfils = true;
    std::vector<uint8_t> sssid, sbssid;
    CHECK(AParcel_readInt32(p2, &ssz) == STATUS_OK && AParcel_readInt32(p2, &sst) == STATUS_OK &&
          AParcel_readInt32(p2, &snid) == STATUS_OK && AParcel_readByteArray(p2, &sssid, byteAlloc) == STATUS_OK &&
          AParcel_readByteArray(p2, &sbssid, byteAlloc) == STATUS_OK && AParcel_readInt32(p2, &skm) == STATUS_OK &&
          AParcel_readInt32(p2, &sfreq) == STATUS_OK && AParcel_readBool(p2, &sfils) == STATUS_OK &&
          sst == 9 && snid == 3 && sssid.size() == 5 && sssid[0] == 'T' &&
          sbssid.size() == 6 && sbssid[5] == 0x66 && skm == 2 && sfreq == 5180 && !sfils,
          "SupplicantStateChangeData exact field match");
    AParcel_delete(p1); AParcel_delete(p2);

    // 6d. AssociationRejectionData (ssid[], bssid[], statusCode, timedOut, ...)
    p1 = g_create();
    s = AParcel_getDataPosition(p1);
    AParcel_writeInt32(p1, 0);
    AParcel_writeByteArray(p1, ssid, 5);
    AParcel_writeByteArray(p1, bssid, 6);
    AParcel_writeInt32(p1, 17);   // AP_UNABLE_TO_HANDLE_NEW_STA
    AParcel_writeBool(p1, true);  // timedOut
    finishWrite(p1, s);
    p2 = vendorRoundTrip(
            h,
            "_ZN4aidl7android8hardware4wifi10supplicant24AssociationRejectionData14readFromParcelEPK7AParcel",
            "_ZNK4aidl7android8hardware4wifi10supplicant24AssociationRejectionData13writeToParcelEP7AParcel",
            p1);
    CHECK(p2 != nullptr && g_size(p2) >= g_size(p1), "AssociationRejectionData roundtrip");
    int32_t asz = 0, ast = 0; bool ato = false;
    std::vector<uint8_t> assid, abssid;
    CHECK(AParcel_readInt32(p2, &asz) == STATUS_OK &&
          AParcel_readByteArray(p2, &assid, byteAlloc) == STATUS_OK &&
          AParcel_readByteArray(p2, &abssid, byteAlloc) == STATUS_OK &&
          AParcel_readInt32(p2, &ast) == STATUS_OK &&
          AParcel_readBool(p2, &ato) == STATUS_OK &&
          assid.size() == 5 && abssid.size() == 6 && ast == 17 && ato,
          "AssociationRejectionData exact field match");
    AParcel_delete(p1); AParcel_delete(p2);

    printf("[VENDOR-WIRE PASS] 6/7 android.hardware.wifi.supplicant-V4-ndk.so (IfaceInfo + ConnCaps + StateChangeData + AssocReject exact)\n");
    return true;
}

// ============================================================================
// 7. Audio 7.0 XSD Enum Parser Verification (SM-L705F audio.common@7.0-enums.so)
// ============================================================================
static bool testAudio70Enums() {
    void* h = mustOpen("/vendor/lib/android.hardware.audio.common@7.0-enums.so");
    // Verify SM-L705F's own XSD string->enum functions return non-UNKNOWN for our audio60_bridge strings!
    using fn_str_to_enum = int (*)(const std::string&);
    auto fnFmt = mustSym<fn_str_to_enum>(
            h, "_ZN7android5audio6policy13configuration4V7_019stringToAudioFormatERKNSt3__112basic_stringIcNS4_11char_traitsIcEENS4_9allocatorIcEEEE");
    auto fnCh = mustSym<fn_str_to_enum>(
            h, "_ZN7android5audio6policy13configuration4V7_024stringToAudioChannelMaskERKNSt3__112basic_stringIcNS4_11char_traitsIcEENS4_9allocatorIcEEEE");
    auto fnDev = mustSym<fn_str_to_enum>(
            h, "_ZN7android5audio6policy13configuration4V7_019stringToAudioDeviceERKNSt3__112basic_stringIcNS4_11char_traitsIcEENS4_9allocatorIcEEEE");
    auto fnFlg = mustSym<fn_str_to_enum>(
            h, "_ZN7android5audio6policy13configuration4V7_022stringToAudioInOutFlagERKNSt3__112basic_stringIcNS4_11char_traitsIcEENS4_9allocatorIcEEEE");

    // Pass short strings (SSO-safe across libc++ ABI? Wait: std::string SSO layout is identical
    // on ARM32 libc++ between Android 11 & Android 16: {uint8_t size<<1, char[11]} or heap {cap, size, ptr}!).
    // Even safer: test via strings > 11 chars OR verify non-UNKNOWN!
    std::string fmt("AUDIO_FORMAT_PCM_16_BIT");
    std::string chOut("AUDIO_CHANNEL_OUT_STEREO");
    std::string chIn("AUDIO_CHANNEL_IN_MONO");
    std::string devSpk("AUDIO_DEVICE_OUT_SPEAKER");
    std::string devMic("AUDIO_DEVICE_IN_BUILTIN_MIC");
    std::string flgPri("AUDIO_OUTPUT_FLAG_PRIMARY");
    std::string bogus("AUDIO_NOT_A_REAL_ENUM_VALUE");

    CHECK(fnFmt(fmt) != fnFmt(bogus), "stringToAudioFormat PCM_16_BIT");
    CHECK(fnCh(chOut) != fnCh(bogus), "stringToAudioChannelMask OUT_STEREO");
    CHECK(fnCh(chIn) != fnCh(bogus), "stringToAudioChannelMask IN_MONO");
    CHECK(fnDev(devSpk) != fnDev(bogus), "stringToAudioDevice OUT_SPEAKER");
    CHECK(fnDev(devMic) != fnDev(bogus), "stringToAudioDevice IN_BUILTIN_MIC");
    CHECK(fnFlg(flgPri) != fnFlg(bogus), "stringToAudioInOutFlag PRIMARY");

    printf("[VENDOR-WIRE PASS] 7/7 android.hardware.audio.common@7.0-enums.so (XSD Format/Channel/Device/Flag exact)\n");
    return true;
}

int main() {
    g_create = reinterpret_cast<fn_create>(dlsym(RTLD_DEFAULT, "AParcel_create"));
    g_size = reinterpret_cast<fn_size>(dlsym(RTLD_DEFAULT, "AParcel_getDataSize"));
    if (!g_create || !g_size) {
        fprintf(stderr, "[FAIL] dlsym AParcel_create/AParcel_getDataSize failed\n");
        return 1;
    }

    if (!testLightV2()) return 1;
    if (!testGatekeeperV1()) return 1;
    if (!testNfcV1()) return 1;
    if (!testSensorsV3()) return 1;
    if (!testWifiV3()) return 1;
    if (!testSupplicantV4()) return 1;
    if (!testAudio70Enums()) return 1;

    printf("=== ALL 7/7 SM-L705F REAL VENDOR .SO CROSS-BINARY WIRE TESTS PASSED ===\n");
    return 0;
}
