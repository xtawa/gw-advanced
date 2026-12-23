/*
 * HIDL android.hardware.light@2.0::ILight/default -> SM-L705F AIDL ILights (V2) Bridge
 * Target: China OPPO Watch X2 (OWW251, Android 11) on Galaxy Watch Ultra (SM-L705F, Android 16).
 *
 * Wire format verified directly from SM-L705F /vendor/lib/android.hardware.light-V2-ndk.so:
 *   Descriptor: "android.hardware.light.ILights"
 *   Instance:   "android.hardware.light.ILights/default"
 *   tx 1 = setLightState(int32 id, int32 non_null(1), HwLightState{size, int32 color,
 *                        int8 flashMode, int32 flashOnMs, int32 flashOffMs, int8 brightnessMode})
 *   tx 2 = getLights() -> int32 count, [int32 non_null, HwLight{size, int32 id,
 *                        int32 ordinal, int8 type}]...
 *
 * Also includes direct /sys/class/backlight/panel/brightness fallback for Type::BACKLIGHT
 * so display brightness & AOD dimming always work even if vendor lights service restarts.
 */

#define LOG_TAG "oww251-light-bridge"

#include <android/binder_ibinder.h>
#include <android/binder_manager.h>
#include <android/binder_parcel.h>
#include <android/binder_status.h>
#include <android/hardware/light/2.0/ILight.h>
#include <hidl/HidlTransportSupport.h>
#include <log/log.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fstream>
#include <map>
#include <mutex>
#include <unistd.h>
#include <vector>

using android::sp;
using android::hardware::hidl_vec;
using android::hardware::Return;
using android::hardware::Void;
using android::hardware::light::V2_0::Brightness;
using android::hardware::light::V2_0::Flash;
using android::hardware::light::V2_0::ILight;
using android::hardware::light::V2_0::LightState;
using android::hardware::light::V2_0::Status;
using android::hardware::light::V2_0::Type;

namespace {

static constexpr const char* kAidlLightsInstance = "android.hardware.light.ILights/default";
static constexpr const char* kAidlLightsDesc = "android.hardware.light.ILights";
static constexpr transaction_code_t kTxSetLightState = FIRST_CALL_TRANSACTION + 0; /* 1 */
static constexpr transaction_code_t kTxGetLights = FIRST_CALL_TRANSACTION + 1;     /* 2 */

struct AidlHwLight {
    int32_t id = 0;
    int32_t ordinal = 0;
    int8_t type = 0;
};

struct AidlHwLightState {
    int32_t color = 0;
    int8_t flashMode = 0;
    int32_t flashOnMs = 0;
    int32_t flashOffMs = 0;
    int8_t brightnessMode = 0;
};

static binder_status_t writeHwLightState(AParcel* p, const AidlHwLightState& st) {
    binder_status_t rc = AParcel_writeInt32(p, 1); /* non_null */
    if (rc != STATUS_OK) return rc;
    int32_t start = AParcel_getDataPosition(p);
    rc = AParcel_writeInt32(p, 0);
    if (rc != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, st.color)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeByte(p, st.flashMode)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, st.flashOnMs)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeInt32(p, st.flashOffMs)) != STATUS_OK) return rc;
    if ((rc = AParcel_writeByte(p, st.brightnessMode)) != STATUS_OK) return rc;
    int32_t end = AParcel_getDataPosition(p);
    AParcel_setDataPosition(p, start);
    AParcel_writeInt32(p, end - start);
    AParcel_setDataPosition(p, end);
    return STATUS_OK;
}

static binder_status_t readHwLight(const AParcel* p, AidlHwLight* out) {
    int32_t start = AParcel_getDataPosition(p);
    int32_t sz = 0;
    binder_status_t rc = AParcel_readInt32(p, &sz);
    if (rc != STATUS_OK || sz < 4) return STATUS_BAD_VALUE;
    if (AParcel_getDataPosition(p) - start < sz) {
        if ((rc = AParcel_readInt32(p, &out->id)) != STATUS_OK) return rc;
    }
    if (AParcel_getDataPosition(p) - start < sz) {
        if ((rc = AParcel_readInt32(p, &out->ordinal)) != STATUS_OK) return rc;
    }
    if (AParcel_getDataPosition(p) - start < sz) {
        if ((rc = AParcel_readByte(p, &out->type)) != STATUS_OK) return rc;
    }
    AParcel_setDataPosition(p, start + sz);
    return STATUS_OK;
}

static binder_status_t readHwLightArray(const AParcel* p, std::vector<AidlHwLight>* out) {
    int32_t count = 0;
    binder_status_t rc = AParcel_readInt32(p, &count);
    if (rc != STATUS_OK) return rc;
    if (count < 0 || count > 256) return STATUS_BAD_VALUE;
    out->clear();
    out->reserve(static_cast<size_t>(count));
    for (int32_t i = 0; i < count; i++) {
        int32_t non_null = 0;
        rc = AParcel_readInt32(p, &non_null);
        if (rc != STATUS_OK) return rc;
        if (non_null != 0) {
            AidlHwLight item{};
            rc = readHwLight(p, &item);
            if (rc != STATUS_OK) return rc;
            out->push_back(item);
        }
    }
    return STATUS_OK;
}

static uint32_t rgbToLuminance(uint32_t color) {
    uint32_t r = (color >> 16) & 0xffu;
    uint32_t g = (color >> 8) & 0xffu;
    uint32_t b = color & 0xffu;
    return (77u * r + 150u * g + 29u * b) >> 8;
}

static bool writeBacklightSysfs(uint32_t color) {
    static const char* kCurPaths[] = {
        "/sys/class/backlight/panel/brightness",
        "/sys/class/backlight/panel0-backlight/brightness",
    };
    static const char* kMaxPaths[] = {
        "/sys/class/backlight/panel/max_brightness",
        "/sys/class/backlight/panel0-backlight/max_brightness",
    };
    uint32_t lum = rgbToLuminance(color);
    for (size_t i = 0; i < 2; i++) {
        uint32_t max_b = 255;
        {
            std::ifstream mf(kMaxPaths[i]);
            if (mf) {
                uint32_t v = 0;
                if (mf >> v && v > 0) max_b = v;
            }
        }
        std::ofstream bf(kCurPaths[i]);
        if (bf) {
            uint32_t scaled = (lum * max_b + 127u) / 255u;
            bf << scaled;
            return true;
        }
    }
    return false;
}

class Light20Bridge : public ILight {
public:
    Light20Bridge() = default;
    ~Light20Bridge() override {
        std::lock_guard<std::mutex> lock(mLock);
        if (mAidlBinder) {
            AIBinder_decStrong(mAidlBinder);
            mAidlBinder = nullptr;
        }
    }

    Return<Status> setLight(Type type, const LightState& state) override {
        AidlHwLightState aidl_state{};
        aidl_state.color = static_cast<int32_t>(state.color);
        aidl_state.flashMode = static_cast<int8_t>(state.flashMode);
        aidl_state.flashOnMs = state.flashOnMs;
        aidl_state.flashOffMs = state.flashOffMs;
        aidl_state.brightnessMode = static_cast<int8_t>(state.brightnessMode);

        int32_t target_id = -1;
        if (lookupLightId(static_cast<int8_t>(type), &target_id)) {
            if (callSetLightState(target_id, aidl_state)) {
                return Status::SUCCESS;
            }
        }
        /* Direct sysfs fallback for primary AMOLED backlight */
        if (type == Type::BACKLIGHT) {
            if (writeBacklightSysfs(state.color)) {
                return Status::SUCCESS;
            }
        }
        return Status::LIGHT_NOT_SUPPORTED;
    }

    Return<void> getSupportedTypes(getSupportedTypes_cb _hidl_cb) override {
        refreshLightMap();
        std::vector<Type> types;
        {
            std::lock_guard<std::mutex> lock(mLock);
            for (const auto& kv : mTypeToId) {
                if (kv.first >= 0 && kv.first < static_cast<int8_t>(Type::COUNT)) {
                    types.push_back(static_cast<Type>(kv.first));
                }
            }
        }
        if (types.empty()) {
            types.push_back(Type::BACKLIGHT);
        }
        hidl_vec<Type> out;
        out.setToExternal(types.data(), types.size());
        _hidl_cb(out);
        return Void();
    }

private:
    AIBinder* getAidlLightsLocked() {
        if (mAidlBinder && AIBinder_isAlive(mAidlBinder)) {
            AIBinder_incStrong(mAidlBinder);
            return mAidlBinder;
        }
        if (mAidlBinder) {
            AIBinder_decStrong(mAidlBinder);
            mAidlBinder = nullptr;
        }
        AIBinder* b = AServiceManager_checkService(kAidlLightsInstance);
        if (!b) return nullptr;
        static AIBinder_Class* cls = AIBinder_Class_define(
            kAidlLightsDesc,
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

    void refreshLightMap() {
        AIBinder* binder = nullptr;
        {
            std::lock_guard<std::mutex> lock(mLock);
            binder = getAidlLightsLocked();
        }
        if (!binder) return;

        AParcel* in = nullptr;
        AParcel* out = nullptr;
        if (AIBinder_prepareTransaction(binder, &in) != STATUS_OK || !in) {
            AIBinder_decStrong(binder);
            return;
        }
        binder_status_t st = AIBinder_transact(binder, kTxGetLights, &in, &out, 0);
        AIBinder_decStrong(binder);
        if (st != STATUS_OK || !out) {
            if (out) AParcel_delete(out);
            return;
        }
        AStatus* status = nullptr;
        if (AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status)) {
            std::vector<AidlHwLight> lights;
            if (readHwLightArray(out, &lights) == STATUS_OK) {
                std::lock_guard<std::mutex> lock(mLock);
                mTypeToId.clear();
                for (const auto& l : lights) {
                    if (mTypeToId.find(l.type) == mTypeToId.end()) {
                        mTypeToId[l.type] = l.id;
                    }
                }
                mMapLoaded = true;
            }
        }
        if (status) AStatus_delete(status);
        AParcel_delete(out);
    }

    bool lookupLightId(int8_t type, int32_t* out_id) {
        {
            std::lock_guard<std::mutex> lock(mLock);
            auto it = mTypeToId.find(type);
            if (it != mTypeToId.end()) {
                *out_id = it->second;
                return true;
            }
        }
        refreshLightMap();
        std::lock_guard<std::mutex> lock(mLock);
        auto it = mTypeToId.find(type);
        if (it != mTypeToId.end()) {
            *out_id = it->second;
            return true;
        }
        return false;
    }

    bool callSetLightState(int32_t id, const AidlHwLightState& state) {
        AIBinder* binder = nullptr;
        {
            std::lock_guard<std::mutex> lock(mLock);
            binder = getAidlLightsLocked();
        }
        if (!binder) return false;

        AParcel* in = nullptr;
        AParcel* out = nullptr;
        if (AIBinder_prepareTransaction(binder, &in) != STATUS_OK || !in) {
            AIBinder_decStrong(binder);
            return false;
        }
        binder_status_t st = AParcel_writeInt32(in, id);
        if (st == STATUS_OK) st = writeHwLightState(in, state);
        if (st != STATUS_OK) {
            AParcel_delete(in);
            AIBinder_decStrong(binder);
            return false;
        }
        st = AIBinder_transact(binder, kTxSetLightState, &in, &out, 0);
        AIBinder_decStrong(binder);
        if (st != STATUS_OK || !out) {
            if (out) AParcel_delete(out);
            return false;
        }
        AStatus* status = nullptr;
        bool ok = (AParcel_readStatusHeader(out, &status) == STATUS_OK && status && AStatus_isOk(status));
        if (status) AStatus_delete(status);
        AParcel_delete(out);
        return ok;
    }

    std::mutex mLock;
    AIBinder* mAidlBinder = nullptr;
    std::map<int8_t, int32_t> mTypeToId;
    bool mMapLoaded = false;
};

static int runLightWireSelfTest() {
    using fn_create = AParcel* (*)(void);
    auto create_fn = reinterpret_cast<fn_create>(dlsym(RTLD_DEFAULT, "AParcel_create"));
    AParcel* p = create_fn ? create_fn() : nullptr;
    if (!p) {
        std::fprintf(stderr, "[FAIL] AParcel_create unavailable\n");
        return 1;
    }

    /* 1. Test HwLight[] read matching SM-L705F light-V2-ndk.so format */
    int32_t pos = AParcel_getDataPosition(p);
    AParcel_writeInt32(p, 2); /* count=2 */
    const AidlHwLight src[2] = {{0, 0, 0 /*BACKLIGHT*/}, {4, 0, 4 /*NOTIFICATIONS*/}};
    for (int i = 0; i < 2; i++) {
        AParcel_writeInt32(p, 1); /* non_null */
        int32_t s = AParcel_getDataPosition(p);
        AParcel_writeInt32(p, 0);
        AParcel_writeInt32(p, src[i].id);
        AParcel_writeInt32(p, src[i].ordinal);
        AParcel_writeByte(p, src[i].type);
        int32_t e = AParcel_getDataPosition(p);
        AParcel_setDataPosition(p, s);
        AParcel_writeInt32(p, e - s);
        AParcel_setDataPosition(p, e);
    }
    AParcel_setDataPosition(p, pos);
    std::vector<AidlHwLight> got;
    if (readHwLightArray(p, &got) != STATUS_OK || got.size() != 2 ||
        got[0].id != 0 || got[0].type != 0 || got[1].id != 4 || got[1].type != 4) {
        std::fprintf(stderr, "[FAIL] readHwLightArray mismatch\n");
        AParcel_delete(p);
        return 1;
    }

    /* 2. Test HwLightState write */
    AParcel_setDataPosition(p, pos);
    AidlHwLightState ws{static_cast<int32_t>(0xFFB4B4B4u), 0, 0, 0, 0};
    if (writeHwLightState(p, ws) != STATUS_OK) {
        std::fprintf(stderr, "[FAIL] writeHwLightState failed\n");
        AParcel_delete(p);
        return 1;
    }
    AParcel_setDataPosition(p, pos);
    int32_t nn = 0, sz = 0, col = 0, on_ms = -1, off_ms = -1;
    int8_t fm = -1, bm = -1;
    AParcel_readInt32(p, &nn);
    AParcel_readInt32(p, &sz);
    AParcel_readInt32(p, &col);
    AParcel_readByte(p, &fm);
    AParcel_readInt32(p, &on_ms);
    AParcel_readInt32(p, &off_ms);
    AParcel_readByte(p, &bm);
    AParcel_delete(p);

    if (nn != 1 || sz < 20 || col != ws.color || fm != 0 || on_ms != 0 || off_ms != 0 || bm != 0) {
        std::fprintf(stderr, "[FAIL] HwLightState decode mismatch (nn=%d sz=%d col=0x%x)\n", nn, sz, col);
        return 1;
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--self-test") == 0) {
        if (runLightWireSelfTest() != 0) return 1;
        sp<ILight> svc = new Light20Bridge();
        std::printf("[PASS] oww251 light@2.0 -> AIDL ILights V2 bridge instantiated (%p) + HwLight/HwLightState wire roundtrip OK\n",
                    svc.get());
        return 0;
    }

    ALOGI("Starting OWW251 HIDL light@2.0 -> SM-L705F AIDL ILights V2 bridge");
    android::hardware::configureRpcThreadpool(2, true);
    sp<ILight> service = new Light20Bridge();
    if (service->registerAsService("default") != android::OK) {
        ALOGE("Failed to register android.hardware.light@2.0::ILight/default");
        return 1;
    }
    ALOGI("Registered android.hardware.light@2.0::ILight/default");
    android::hardware::joinRpcThreadpool();
    return 0;
}
