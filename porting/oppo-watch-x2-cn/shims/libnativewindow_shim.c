/*
 * Open-source LLNDK Compatibility Shim: /system/lib/libnativewindow.so
 * Forwards all 61 native Android 11 LIBNATIVEWINDOW & LIBNATIVEWINDOW_PLATFORM
 * symbols to OWW251's original library (`libnativewindo0.so`) via zero-overhead
 * ARM32 tail-call stubs, and adds AHardwareBuffer_getId() (API 31) required by
 * SM-L705F /vendor/lib/egl/libGLES_mali.so.
 */

#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stddef.h>

typedef struct AHardwareBuffer AHardwareBuffer;

#define FOR_EACH_NW_SYM(X)                                                      \
    X(0, AHardwareBuffer_acquire)                                               \
    X(1, AHardwareBuffer_allocate)                                              \
    X(2, AHardwareBuffer_createFromHandle)                                      \
    X(3, AHardwareBuffer_describe)                                              \
    X(4, AHardwareBuffer_getNativeHandle)                                       \
    X(5, AHardwareBuffer_isSupported)                                           \
    X(6, AHardwareBuffer_lock)                                                  \
    X(7, AHardwareBuffer_lockAndGetInfo)                                        \
    X(8, AHardwareBuffer_lockPlanes)                                            \
    X(9, AHardwareBuffer_recvHandleFromUnixSocket)                              \
    X(10, AHardwareBuffer_release)                                              \
    X(11, AHardwareBuffer_sendHandleToUnixSocket)                               \
    X(12, AHardwareBuffer_unlock)                                               \
    X(13, ANativeWindow_acquire)                                                \
    X(14, ANativeWindowBuffer_getHardwareBuffer)                                \
    X(15, ANativeWindow_cancelBuffer)                                           \
    X(16, ANativeWindow_dequeueBuffer)                                          \
    X(17, ANativeWindow_getBuffersDataSpace)                                    \
    X(18, ANativeWindow_getFormat)                                              \
    X(19, ANativeWindow_getHeight)                                              \
    X(20, ANativeWindow_getLastDequeueDuration)                                 \
    X(21, ANativeWindow_getLastDequeueStartTime)                                \
    X(22, ANativeWindow_getLastQueueDuration)                                   \
    X(23, ANativeWindow_getWidth)                                               \
    X(24, ANativeWindow_lock)                                                   \
    X(25, ANativeWindow_OemStorageGet)                                          \
    X(26, ANativeWindow_OemStorageSet)                                          \
    X(27, ANativeWindow_query)                                                  \
    X(28, ANativeWindow_queryf)                                                 \
    X(29, ANativeWindow_queueBuffer)                                            \
    X(30, ANativeWindow_release)                                                \
    X(31, ANativeWindow_setAutoPrerotation)                                     \
    X(32, ANativeWindow_setAutoRefresh)                                         \
    X(33, ANativeWindow_setBufferCount)                                         \
    X(34, ANativeWindow_setBuffersDataSpace)                                    \
    X(35, ANativeWindow_setBuffersDimensions)                                   \
    X(36, ANativeWindow_setBuffersFormat)                                       \
    X(37, ANativeWindow_setBuffersGeometry)                                     \
    X(38, ANativeWindow_setBuffersTimestamp)                                    \
    X(39, ANativeWindow_setBuffersTransform)                                    \
    X(40, ANativeWindow_setCancelBufferInterceptor)                             \
    X(41, ANativeWindow_setDequeueBufferInterceptor)                            \
    X(42, ANativeWindow_setDequeueTimeout)                                      \
    X(43, ANativeWindow_setFrameRate)                                           \
    X(44, ANativeWindow_setPerformInterceptor)                                  \
    X(45, ANativeWindow_setQueueBufferInterceptor)                              \
    X(46, ANativeWindow_setSharedBufferMode)                                    \
    X(47, ANativeWindow_setSwapInterval)                                        \
    X(48, ANativeWindow_setUsage)                                               \
    X(49, ANativeWindow_tryAllocateBuffers)                                     \
    X(50, ANativeWindow_unlockAndPost)                                          \
    X(51, _ZN7android32AHardwareBuffer_to_GraphicBufferEP15AHardwareBuffer)     \
    X(52, _ZN7android32AHardwareBuffer_to_GraphicBufferEPK15AHardwareBuffer)    \
    X(53, _ZN7android34AHardwareBuffer_from_GraphicBufferEPNS_13GraphicBufferE) \
    X(54, _ZN7android34AHardwareBuffer_isValidPixelFormatEj)                    \
    X(55, _ZN7android36AHardwareBuffer_convertToPixelFormatEj)                  \
    X(56, _ZN7android38AHardwareBuffer_convertFromPixelFormatEj)                \
    X(57, _ZN7android38AHardwareBuffer_to_ANativeWindowBufferEP15AHardwareBuffer)  \
    X(58, _ZN7android38AHardwareBuffer_to_ANativeWindowBufferEPK15AHardwareBuffer) \
    X(59, _ZN7android41AHardwareBuffer_convertToGrallocUsageBitsEy)             \
    X(60, _ZN7android43AHardwareBuffer_convertFromGrallocUsageBitsEy)

#define NUM_NW_SYMS 61

__attribute__((used, visibility("hidden")))
void* g_nw_orig_ptrs[NUM_NW_SYMS];

static void* g_nw_handle = NULL;
static pthread_once_t g_nw_once = PTHREAD_ONCE_INIT;

static void nw_init_locked(void) {
    g_nw_handle = dlopen("libnativewindo0.so", RTLD_NOW | RTLD_LOCAL);
    if (!g_nw_handle) {
        g_nw_handle = dlopen("/system/lib/libnativewindo0.so", RTLD_NOW | RTLD_LOCAL);
    }
    if (!g_nw_handle) return;
#define LOAD_NW(idx, name) g_nw_orig_ptrs[idx] = dlsym(g_nw_handle, #name);
    FOR_EACH_NW_SYM(LOAD_NW)
#undef LOAD_NW
}

static inline void nw_ensure_init(void) {
    pthread_once(&g_nw_once, nw_init_locked);
}

__attribute__((constructor))
static void nw_ctor(void) {
    nw_ensure_init();
}

#define DEFINE_NW_STUB(idx, name)                                \
    __attribute__((target("arm"), naked, visibility("default"))) \
    void name(void) {                                            \
        __asm__ volatile(                                        \
            "ldr ip, 1f\n"                                       \
            "2: add ip, pc, ip\n"                                \
            "ldr pc, [ip, #%c0]\n"                               \
            ".align 2\n"                                         \
            "1: .word g_nw_orig_ptrs - (2b + 8)\n"               \
            :                                                    \
            : "i"((idx) * 4));                                   \
    }

FOR_EACH_NW_SYM(DEFINE_NW_STUB)
#undef DEFINE_NW_STUB

/*
 * API 31 addition: AHardwareBuffer_getId().
 * Mali-G68 EGL uses this as a unique uint64_t buffer identity key.
 * In Android 11, AHardwareBuffer* IS android::GraphicBuffer* whose pointer
 * (combined with native_handle_t* if present) uniquely identifies live buffers.
 */
__attribute__((visibility("default")))
int AHardwareBuffer_getId(const AHardwareBuffer* buffer, uint64_t* outId) {
    if (!buffer || !outId) return -EINVAL;
    nw_ensure_init();
    typedef const void* (*fn_get_handle)(const AHardwareBuffer*);
    fn_get_handle get_h = (fn_get_handle)g_nw_orig_ptrs[4];
    uintptr_t h = get_h ? (uintptr_t)get_h(buffer) : 0;
    *outId = (((uint64_t)(uintptr_t)buffer) << 32) | (uint64_t)h;
    return 0;
}
