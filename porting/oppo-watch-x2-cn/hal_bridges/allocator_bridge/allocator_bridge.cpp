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

        st = AParcel_writeByteArray(in,
                                    reinterpret_cast<const int8_t*>(descriptor.data()),
                                    static_cast<int32_t>(descriptor.size()));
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

}  // namespace

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--self-test") == 0) {
        android::sp<IAllocator> svc = new AllocatorBridge();
        if (runAllocationResultRoundTripSelfTest() != 0) {
            return 1;
        }
        std::printf("[PASS] oww251 allocator@4.0 -> AIDL V1 bridge instantiated (%p) + AllocationResult AParcel wire roundtrip verified (stride=512, 2 FDs fstat+pread OK, ints OK)\n",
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
