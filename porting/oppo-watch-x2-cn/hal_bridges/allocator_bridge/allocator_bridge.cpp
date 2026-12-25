/*
 * HIDL android.hardware.graphics.allocator@4.0 -> AIDL android.hardware.graphics.allocator (V1) Bridge
 * Target: OPPO Watch X2 (OWW251, Android 11) on Samsung Galaxy Watch Ultra (SM-L705F, Android 16).
 *
 * OWW251's SurfaceFlinger/libui requests HIDL allocator@4.0::IAllocator/default, while
 * SM-L705F ships Exynos Gralloc4 via AIDL android.hardware.graphics.allocator.IAllocator/default
 * (plus passthrough HIDL mapper@4.0-impl.so). Because both use the exact same binary
 * Gralloc4 BufferDescriptor byte encoding, this bridge forwards allocate() directly to
 * SM-L705F's native Exynos Gralloc4 AIDL allocator via libbinder_ndk so every allocated
 * graphic buffer is a 100% native samsung_dma_heap / Mali-G68 / Exynos DPU dma-buf!
 */

#define LOG_TAG "oww251-allocator-bridge"

#include <android/binder_ibinder.h>
#include <android/binder_manager.h>
#include <android/binder_parcel.h>
#include <android/binder_status.h>
#include <android/hardware/graphics/allocator/4.0/IAllocator.h>
#include <android/hardware/graphics/mapper/4.0/types.h>
#include <cutils/native_handle.h>
#include <hidl/HidlTransportSupport.h>
#include <log/log.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <mutex>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

using android::hardware::hidl_handle;
using android::hardware::hidl_vec;
using android::hardware::Return;
using android::hardware::Void;
using android::hardware::graphics::allocator::V4_0::IAllocator;
using android::hardware::graphics::mapper::V4_0::Error;

namespace {

static constexpr const char* kAidlAllocatorInstance =
    "android.hardware.graphics.allocator.IAllocator/default";
static constexpr const char* kAidlAllocatorDesc =
    "android.hardware.graphics.allocator.IAllocator";
static constexpr transaction_code_t kTxAllocate = FIRST_CALL_TRANSACTION + 0;

struct AidlNativeHandle {
    std::vector<int> fds;
    std::vector<int32_t> ints;

    ~AidlNativeHandle() {
        for (int fd : fds) {
            if (fd >= 0) close(fd);
        }
    }
    AidlNativeHandle() = default;
    AidlNativeHandle(const AidlNativeHandle&) = delete;
    AidlNativeHandle& operator=(const AidlNativeHandle&) = delete;
    AidlNativeHandle(AidlNativeHandle&& o) noexcept : fds(std::move(o.fds)), ints(std::move(o.ints)) {
        o.fds.clear();
    }
};

/* Parse aidl::android::hardware::common::NativeHandle parcelable */
static binder_status_t readNativeHandleParcelable(const AParcel* parcel, AidlNativeHandle* out) {
    int32_t start_pos = AParcel_getDataPosition(parcel);
    int32_t parcelable_size = 0;
    binder_status_t st = AParcel_readInt32(parcel, &parcelable_size);
    if (st != STATUS_OK || parcelable_size < 4) return STATUS_BAD_VALUE;

    /* 1. ParcelFileDescriptor[] fds */
    if (AParcel_getDataPosition(parcel) - start_pos < parcelable_size) {
        int32_t num_fds = 0;
        st = AParcel_readInt32(parcel, &num_fds);
        if (st != STATUS_OK) return st;
        if (num_fds > 0) {
            if (num_fds > 1024) return STATUS_BAD_VALUE;
            out->fds.reserve(static_cast<size_t>(num_fds));
            for (int32_t i = 0; i < num_fds; i++) {
                /*
                 * SM-L705F android.hardware.common-V2-ndk.so (NativeHandle::writeToParcel @ 0x2038)
                 * writes std::vector<ndk::ScopedFileDescriptor> via AParcel_writeParcelFileDescriptor()
                 * directly without an outer non_null header; AParcel_readParcelFileDescriptor() already
                 * consumes the int32 present flag itself.
                 */
                int fd = -1;
                st = AParcel_readParcelFileDescriptor(parcel, &fd);
                if (st != STATUS_OK) return st;
                out->fds.push_back(fd);
            }
        }
    }

    /* 2. int32[] ints */
    if (AParcel_getDataPosition(parcel) - start_pos < parcelable_size) {
        int32_t num_ints = 0;
        st = AParcel_readInt32(parcel, &num_ints);
        if (st != STATUS_OK) return st;
        if (num_ints > 0) {
            if (num_ints > 4096) return STATUS_BAD_VALUE;
            out->ints.resize(static_cast<size_t>(num_ints));
            for (int32_t i = 0; i < num_ints; i++) {
                st = AParcel_readInt32(parcel, &out->ints[static_cast<size_t>(i)]);
                if (st != STATUS_OK) return st;
            }
        }
    }

    AParcel_setDataPosition(parcel, start_pos + parcelable_size);
    return STATUS_OK;
}

/* Parse aidl::android::hardware::graphics::allocator::AllocationResult parcelable */
static binder_status_t readAllocationResult(const AParcel* parcel,
                                            uint32_t* out_stride,
                                            std::vector<AidlNativeHandle>* out_handles) {
    int32_t non_null = 0;
    binder_status_t st = AParcel_readInt32(parcel, &non_null);
    if (st != STATUS_OK || non_null == 0) return STATUS_BAD_VALUE;

    int32_t start_pos = AParcel_getDataPosition(parcel);
    int32_t parcelable_size = 0;
    st = AParcel_readInt32(parcel, &parcelable_size);
    if (st != STATUS_OK || parcelable_size < 4) return STATUS_BAD_VALUE;

    /* Field 0: int32 stride */
    if (AParcel_getDataPosition(parcel) - start_pos < parcelable_size) {
        int32_t stride = 0;
        st = AParcel_readInt32(parcel, &stride);
        if (st != STATUS_OK) return st;
        *out_stride = static_cast<uint32_t>(stride);
    }

    /* Field 1: NativeHandle[] buffers */
    if (AParcel_getDataPosition(parcel) - start_pos < parcelable_size) {
        int32_t count = 0;
        st = AParcel_readInt32(parcel, &count);
        if (st != STATUS_OK) return st;
        if (count > 0) {
            if (count > 64) return STATUS_BAD_VALUE;
            out_handles->reserve(static_cast<size_t>(count));
            for (int32_t i = 0; i < count; i++) {
                int32_t elem_non_null = 0;
                st = AParcel_readInt32(parcel, &elem_non_null);
                if (st != STATUS_OK || elem_non_null == 0) return STATUS_BAD_VALUE;
                AidlNativeHandle nh;
                st = readNativeHandleParcelable(parcel, &nh);
                if (st != STATUS_OK) return st;
                out_handles->push_back(std::move(nh));
            }
        }
    }

    AParcel_setDataPosition(parcel, start_pos + parcelable_size);
    return STATUS_OK;
}

/*
 * SM-L705F android.hardware.graphics.allocator-V1-aidl-impl.so (verified @ 0x6bb6..0x6c0a
 * and mali_gralloc_select_format @ 0xb166) BufferDescriptor binary layout:
 *   offset  0 (u32): version/magic == 40
 *   offset  4 (u32): width
 *   offset  8 (u32): height
 *   offset 12 (u32): layerCount
 *   offset 16 (u32): hal_format (PixelFormat)
 *   offset 20 (u64): usage (little-endian uint64_t)
 *   offset 28 (u64): reservedSize
 *   offset 36 (str): null-terminated name
 *
 * Mali-G68 enables AFBC compression by default on GPU_RENDER_TARGET | COMPOSER_CLIENT_TARGET
 * buffers, which BOTH causes drmModeAddFB2(..., flags=0) to scan out garbled/black frames
 * AND makes SM-L705F mapper@4.0-impl.so reject IMapper::lock() ("Lock is not supported for
 * AFBC enabled buffers"). Setting MALI_GRALLOC_USAGE_NO_AFBC (1ULL << 29, verified at
 * mali_gralloc_select_format @ 0xb166 `lsls.w r0, r11, #2`) forces linear uncompressed RGBA
 * scanout buffers for display targets while leaving YUV/video/protected buffers untouched.
 */
static constexpr uint32_t kArmGralloc4DescVersion = 40;
static constexpr uint64_t kUsageComposerOverlay = 1ULL << 11;       /* 0x0800 */
static constexpr uint64_t kUsageComposerClientTarget = 1ULL << 12;  /* 0x1000 */
static constexpr uint64_t kUsageProtected = 1ULL << 14;             /* 0x4000 */
static constexpr uint64_t kMaliGrallocUsageNoAfbc = 1ULL << 29;     /* 0x20000000 */

static bool isLinearRgbDisplayFormat(uint32_t hal_format) {
    switch (hal_format) {
        case 1:  /* RGBA_8888 */
        case 2:  /* RGBX_8888 */
        case 3:  /* RGB_888 */
        case 4:  /* RGB_565 */
        case 5:  /* BGRA_8888 */
        case 22: /* RGBA_FP16 */
        case 43: /* RGBA_1010102 */
            return true;
        default:
            return false;
    }
}

static bool patchDescriptorDisableAfbcIfNeeded(const uint8_t* src, size_t len, std::vector<uint8_t>* out) {
    if (!src || !out || len < 36) return false;
    uint32_t magic = 0, hal_format = 0;
    uint64_t usage = 0;
    std::memcpy(&magic, src + 0, sizeof(magic));
    if (magic != kArmGralloc4DescVersion) return false;
    std::memcpy(&hal_format, src + 16, sizeof(hal_format));
    std::memcpy(&usage, src + 20, sizeof(usage));

    if (!isLinearRgbDisplayFormat(hal_format)) return false;
    if ((usage & kUsageProtected) != 0) return false;
    if ((usage & (kUsageComposerClientTarget | kUsageComposerOverlay)) == 0) return false;
    if ((usage & kMaliGrallocUsageNoAfbc) != 0) return false;

    out->assign(src, src + len);
    uint64_t patched_usage = usage | kMaliGrallocUsageNoAfbc;
    std::memcpy(out->data() + 20, &patched_usage, sizeof(patched_usage));
    return true;
}

class AllocatorBridge : public IAllocator {
public:
    AllocatorBridge() = default;
    ~AllocatorBridge() override {
        std::lock_guard<std::mutex> lock(mLock);
        if (mAidlBinder) {
            AIBinder_decStrong(mAidlBinder);
            mAidlBinder = nullptr;
        }
    }

    Return<void> allocate(const hidl_vec<uint8_t>& descriptor,
                          uint32_t count,
                          allocate_cb _hidl_cb) override {
        AIBinder* binder = getAidlAllocator();
        if (!binder) {
            ALOGE("AIDL allocator '%s' unavailable", kAidlAllocatorInstance);
            _hidl_cb(Error::NO_RESOURCES, 0, hidl_vec<hidl_handle>());
            return Void();
        }

        AParcel* in = nullptr;
        AParcel* out = nullptr;
        binder_status_t st = AIBinder_prepareTransaction(binder, &in);
        if (st != STATUS_OK || !in) {
            ALOGE("AIBinder_prepareTransaction failed: %d", st);
            AIBinder_decStrong(binder);
            _hidl_cb(Error::NO_RESOURCES, 0, hidl_vec<hidl_handle>());
            return Void();
        }

        std::vector<uint8_t> patched_desc;
        const uint8_t* desc_ptr = descriptor.data();
        size_t desc_len = descriptor.size();
        if (patchDescriptorDisableAfbcIfNeeded(desc_ptr, desc_len, &patched_desc)) {
            desc_ptr = patched_desc.data();
            desc_len = patched_desc.size();
        }

        st = AParcel_writeByteArray(in,
                                    reinterpret_cast<const int8_t*>(desc_ptr),
                                    static_cast<int32_t>(desc_len));
        if (st == STATUS_OK) {
            st = AParcel_writeInt32(in, static_cast<int32_t>(count));
        }
        if (st != STATUS_OK) {
            AParcel_delete(in);
            AIBinder_decStrong(binder);
            _hidl_cb(Error::BAD_DESCRIPTOR, 0, hidl_vec<hidl_handle>());
            return Void();
        }

        st = AIBinder_transact(binder, kTxAllocate, &in, &out, 0);
        AIBinder_decStrong(binder);
        if (st != STATUS_OK || !out) {
            ALOGE("AIBinder_transact(allocate) failed: %d", st);
            if (out) AParcel_delete(out);
            /* Force reconnect on next call if vendor allocator restarted */
            resetAidlAllocator();
            _hidl_cb(Error::NO_RESOURCES, 0, hidl_vec<hidl_handle>());
            return Void();
        }

        AStatus* status = nullptr;
        st = AParcel_readStatusHeader(out, &status);
        if (st != STATUS_OK || !status || !AStatus_isOk(status)) {
            int32_t sse = status ? AStatus_getServiceSpecificError(status) : -1;
            int32_t exc = status ? AStatus_getExceptionCode(status) : -1;
            ALOGE("AIDL allocate returned error exc=%d sse=%d msg=%s",
                  exc, sse, status ? AStatus_getMessage(status) : "(null)");
            if (status) AStatus_delete(status);
            AParcel_delete(out);
            Error hidl_err = Error::NO_RESOURCES;
            if (sse == 2) hidl_err = Error::BAD_DESCRIPTOR;
            else if (sse == 5) hidl_err = Error::UNSUPPORTED;
            _hidl_cb(hidl_err, 0, hidl_vec<hidl_handle>());
            return Void();
        }
        AStatus_delete(status);

        uint32_t stride = 0;
        std::vector<AidlNativeHandle> aidl_handles;
        st = readAllocationResult(out, &stride, &aidl_handles);
        AParcel_delete(out);
        if (st != STATUS_OK || aidl_handles.size() != count) {
            ALOGE("Failed to parse AllocationResult (st=%d, got=%zu, want=%u)",
                  st, aidl_handles.size(), count);
            _hidl_cb(Error::NO_RESOURCES, 0, hidl_vec<hidl_handle>());
            return Void();
        }

        std::vector<native_handle_t*> raw_handles;
        raw_handles.reserve(aidl_handles.size());
        hidl_vec<hidl_handle> hidl_handles;
        hidl_handles.resize(aidl_handles.size());

        for (size_t i = 0; i < aidl_handles.size(); i++) {
            const auto& ah = aidl_handles[i];
            native_handle_t* nh = native_handle_create(
                static_cast<int>(ah.fds.size()), static_cast<int>(ah.ints.size()));
            if (!nh) {
                for (auto* p : raw_handles) native_handle_delete(p);
                _hidl_cb(Error::NO_RESOURCES, 0, hidl_vec<hidl_handle>());
                return Void();
            }
            for (size_t f = 0; f < ah.fds.size(); f++) {
                nh->data[f] = ah.fds[f];
            }
            for (size_t k = 0; k < ah.ints.size(); k++) {
                nh->data[ah.fds.size() + k] = ah.ints[k];
            }
            raw_handles.push_back(nh);
            /* setTo(..., shouldOwn=false): FDs owned & closed by aidl_handles after callback */
            hidl_handles[i].setTo(nh, false);
        }

        _hidl_cb(Error::NONE, stride, hidl_handles);

        for (auto* p : raw_handles) {
            native_handle_delete(p);
        }
        return Void();
    }

private:
    AIBinder* getAidlAllocator() {
        std::lock_guard<std::mutex> lock(mLock);
        if (mAidlBinder && AIBinder_isAlive(mAidlBinder)) {
            AIBinder_incStrong(mAidlBinder);
            return mAidlBinder;
        }
        if (mAidlBinder) {
            AIBinder_decStrong(mAidlBinder);
            mAidlBinder = nullptr;
        }
        /* Wait up to ~5s for vendor.gralloc-v1 to come up */
        for (int attempt = 0; attempt < 50; attempt++) {
            AIBinder* b = AServiceManager_checkService(kAidlAllocatorInstance);
            if (b) {
                static AIBinder_Class* cls = AIBinder_Class_define(
                    kAidlAllocatorDesc,
                    [](void* a) -> void* { return a; },
                    [](void*) {},
                    [](AIBinder*, transaction_code_t, const AParcel*, AParcel*) -> binder_status_t {
                        return STATUS_UNKNOWN_TRANSACTION;
                    });
                if (cls) {
                    AIBinder_associateClass(b, cls);
                }
                mAidlBinder = b;
                AIBinder_incStrong(mAidlBinder);
                ALOGI("Connected to SM-L705F AIDL %s", kAidlAllocatorInstance);
                return mAidlBinder;
            }
            usleep(100000);
        }
        return nullptr;
    }

    void resetAidlAllocator() {
        std::lock_guard<std::mutex> lock(mLock);
        if (mAidlBinder) {
            AIBinder_decStrong(mAidlBinder);
            mAidlBinder = nullptr;
        }
    }

    std::mutex mLock;
    AIBinder* mAidlBinder = nullptr;
};

static int runAllocationResultRoundTripSelfTest() {
    using fn_AParcel_create = AParcel* (*)(void);
    auto create_fn = reinterpret_cast<fn_AParcel_create>(dlsym(RTLD_DEFAULT, "AParcel_create"));
    AParcel* p = create_fn ? create_fn() : nullptr;
    if (!p) {
        std::fprintf(stderr, "[FAIL] AParcel_create() unavailable or returned null\n");
        return 1;
    }

    /* Create two real temporary FDs with distinct payloads & inodes */
    const char* payloads[2] = {"OWW251-ALLOC-FD0", "OWW251-ALLOC-FD1"};
    int src_fds[2] = {-1, -1};
    struct stat src_stats[2]{};
    for (int i = 0; i < 2; i++) {
        char tmpl[] = "/tmp/oww251_alloc_selftest_XXXXXX";
        src_fds[i] = mkstemp(tmpl);
        if (src_fds[i] < 0) {
            std::fprintf(stderr, "[FAIL] mkstemp(%d) failed\n", i);
            AParcel_delete(p);
            return 1;
        }
        unlink(tmpl);
        if (write(src_fds[i], payloads[i], std::strlen(payloads[i])) < 0 ||
            fstat(src_fds[i], &src_stats[i]) != 0) {
            std::fprintf(stderr, "[FAIL] write/fstat(%d) failed\n", i);
            close(src_fds[i]);
            AParcel_delete(p);
            return 1;
        }
    }

    const int32_t expected_stride = 512; /* 512 px = 2048 B aligned row for 480x480 RGBA_8888 */
    const std::vector<int32_t> expected_ints[2] = {
        {480, 480, 2048, 0x10203040},
        {480, 480, 2048, 0x55667788},
    };

    /* Serialize exact SM-L705F AllocationResult wire format:
     * outer non_null -> parcelable_size -> stride -> count ->
     *   [elem_non_null -> nh_size -> num_fds -> AParcel_writeParcelFileDescriptor()... ->
     *    num_ints -> int32...] */
    int32_t payload_start = AParcel_getDataPosition(p);
    AParcel_writeInt32(p, 1); /* AllocationResult non_null */
    int32_t ar_size_pos = AParcel_getDataPosition(p);
    AParcel_writeInt32(p, 0); /* placeholder */
    AParcel_writeInt32(p, expected_stride);
    AParcel_writeInt32(p, 2); /* 2 buffers */
    for (int i = 0; i < 2; i++) {
        AParcel_writeInt32(p, 1); /* NativeHandle element non_null */
        int32_t nh_size_pos = AParcel_getDataPosition(p);
        AParcel_writeInt32(p, 0); /* placeholder */
        AParcel_writeInt32(p, 1); /* num_fds = 1 */
        /* Exact android.hardware.common-V2-ndk.so wire format: NO inner non_null int32! */
        binder_status_t wst = AParcel_writeParcelFileDescriptor(p, src_fds[i]);
        if (wst != STATUS_OK) {
            std::fprintf(stderr, "[FAIL] AParcel_writeParcelFileDescriptor(%d) failed: %d\n", i, wst);
            for (int fd : src_fds) if (fd >= 0) close(fd);
            AParcel_delete(p);
            return 1;
        }
        AParcel_writeInt32(p, static_cast<int32_t>(expected_ints[i].size()));
        for (int32_t v : expected_ints[i]) {
            AParcel_writeInt32(p, v);
        }
        int32_t nh_end = AParcel_getDataPosition(p);
        AParcel_setDataPosition(p, nh_size_pos);
        AParcel_writeInt32(p, nh_end - nh_size_pos);
        AParcel_setDataPosition(p, nh_end);
    }
    int32_t ar_end = AParcel_getDataPosition(p);
    AParcel_setDataPosition(p, ar_size_pos);
    AParcel_writeInt32(p, ar_end - ar_size_pos);

    /* Rewind and deserialize via readAllocationResult() */
    AParcel_setDataPosition(p, payload_start);
    uint32_t got_stride = 0;
    std::vector<AidlNativeHandle> got_handles;
    binder_status_t st = readAllocationResult(p, &got_stride, &got_handles);

    int rc = 0;
    if (st != STATUS_OK || got_stride != static_cast<uint32_t>(expected_stride) || got_handles.size() != 2) {
        std::fprintf(stderr, "[FAIL] readAllocationResult st=%d stride=%u handles=%zu\n",
                     st, got_stride, got_handles.size());
        rc = 1;
    } else {
        for (int i = 0; i < 2; i++) {
            const auto& h = got_handles[static_cast<size_t>(i)];
            if (h.fds.size() != 1 || h.fds[0] < 0 || h.ints != expected_ints[i]) {
                std::fprintf(stderr, "[FAIL] handle[%d] mismatch (fds=%zu ints=%zu)\n",
                             i, h.fds.size(), h.ints.size());
                rc = 1;
                break;
            }
            struct stat dst_st{};
            char buf[32]{};
            ssize_t n = pread(h.fds[0], buf, sizeof(buf) - 1, 0);
            if (fstat(h.fds[0], &dst_st) != 0 ||
                dst_st.st_dev != src_stats[i].st_dev ||
                dst_st.st_ino != src_stats[i].st_ino ||
                n != static_cast<ssize_t>(std::strlen(payloads[i])) ||
                std::memcmp(buf, payloads[i], static_cast<size_t>(n)) != 0) {
                std::fprintf(stderr, "[FAIL] handle[%d] FD fstat/pread mismatch (ino=%llu vs %llu, data='%s')\n",
                             i,
                             static_cast<unsigned long long>(dst_st.st_ino),
                             static_cast<unsigned long long>(src_stats[i].st_ino),
                             buf);
                rc = 1;
                break;
            }
        }
    }

    for (int fd : src_fds) {
        if (fd >= 0) close(fd);
    }
    AParcel_delete(p);
    return rc;
}

static int runNoAfbcDescriptorSelfTest() {
    auto makeDesc = [](uint32_t magic, uint32_t fmt, uint64_t usage) {
        std::vector<uint8_t> d(44, 0);
        uint32_t w = 480, h = 480, lc = 1;
        uint64_t rsv = 0;
        std::memcpy(d.data() + 0, &magic, 4);
        std::memcpy(d.data() + 4, &w, 4);
        std::memcpy(d.data() + 8, &h, 4);
        std::memcpy(d.data() + 12, &lc, 4);
        std::memcpy(d.data() + 16, &fmt, 4);
        std::memcpy(d.data() + 20, &usage, 8);
        std::memcpy(d.data() + 28, &rsv, 8);
        std::memcpy(d.data() + 36, "FBTarget", 8);
        return d;
    };

    /* 1. RGBA_8888 + COMPOSER_CLIENT_TARGET -> MUST set MALI_GRALLOC_USAGE_NO_AFBC (1ULL<<29) */
    auto d1 = makeDesc(40, 1, 0x1000ULL | 0x200ULL);
    std::vector<uint8_t> p1;
    if (!patchDescriptorDisableAfbcIfNeeded(d1.data(), d1.size(), &p1)) {
        std::fprintf(stderr, "[FAIL] NO_AFBC patch skipped RGBA_8888 clientTarget\n");
        return 1;
    }
    uint64_t u1 = 0;
    std::memcpy(&u1, p1.data() + 20, 8);
    if (u1 != (0x1000ULL | 0x200ULL | kMaliGrallocUsageNoAfbc)) {
        std::fprintf(stderr, "[FAIL] NO_AFBC patched usage=0x%llx\n", static_cast<unsigned long long>(u1));
        return 1;
    }

    /* 2. YCbCr_420_888 (0x23) -> MUST NOT patch */
    auto d2 = makeDesc(40, 0x23, 0x1000ULL);
    std::vector<uint8_t> p2;
    if (patchDescriptorDisableAfbcIfNeeded(d2.data(), d2.size(), &p2)) {
        std::fprintf(stderr, "[FAIL] NO_AFBC erroneously patched YUV format\n");
        return 1;
    }

    /* 3. PROTECTED RGB -> MUST NOT patch */
    auto d3 = makeDesc(40, 1, 0x1000ULL | kUsageProtected);
    std::vector<uint8_t> p3;
    if (patchDescriptorDisableAfbcIfNeeded(d3.data(), d3.size(), &p3)) {
        std::fprintf(stderr, "[FAIL] NO_AFBC erroneously patched PROTECTED buffer\n");
        return 1;
    }

    /* 4. Non-magic descriptor -> MUST NOT patch */
    auto d4 = makeDesc(99, 1, 0x1000ULL);
    std::vector<uint8_t> p4;
    if (patchDescriptorDisableAfbcIfNeeded(d4.data(), d4.size(), &p4)) {
        std::fprintf(stderr, "[FAIL] NO_AFBC erroneously patched non-magic descriptor\n");
        return 1;
    }
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--self-test") == 0) {
        android::sp<IAllocator> svc = new AllocatorBridge();
        if (runAllocationResultRoundTripSelfTest() != 0 || runNoAfbcDescriptorSelfTest() != 0) {
            return 1;
        }
        std::printf("[PASS] oww251 allocator@4.0 -> AIDL V1 bridge instantiated (%p) + AllocationResult wire + NO_AFBC descriptor patch verified\n",
                    svc.get());
        return 0;
    }

    ALOGI("Starting OWW251 HIDL allocator@4.0 -> SM-L705F AIDL allocator V1 bridge");
    android::hardware::configureRpcThreadpool(4, true /* callerWillJoin */);

    android::sp<IAllocator> service = new AllocatorBridge();
    android::status_t st = service->registerAsService("default");
    if (st != android::OK) {
        ALOGE("Failed to register HIDL allocator@4.0/default: %d", st);
        return 1;
    }

    ALOGI("Registered android.hardware.graphics.allocator@4.0::IAllocator/default");
    android::hardware::joinRpcThreadpool();
    return 0;
}
