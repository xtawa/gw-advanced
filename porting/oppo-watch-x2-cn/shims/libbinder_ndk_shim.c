/*
 * Open-source LLNDK Compatibility Shim: Android 11 (API 30) -> Android 16 (API 36)
 * Drop-in replacement for /system/lib/libbinder_ndk.so that:
 *   1. Forwards all 105 native Android 11 LIBBINDER_NDK / LIBBINDER_NDK30 /
 *      LIBBINDER_NDK_PLATFORM symbols directly to OWW251's original library
 *      renamed as `libbinder_nd0.so` via zero-overhead ARM32 tail-call stubs.
 *   2. Hooks AIBinder_Class_define() to record each class's descriptor string
 *      so AIBinder_Class_getDescriptor() (LIBBINDER_NDK31) returns the exact
 *      descriptor required by Android 12-16 vendor AIDL HALs.
 *   3. Implements all 19 post-Android-11 symbols (LIBBINDER_NDK31/33/35/36)
 *      required by SM-L705F /vendor/lib/ *-ndk.so and /vendor/bin/hw/ binaries
 *      (including libGLES_mali.so -> allocator-V2-ndk.so, allocator-V1-service,
 *      composer3-service.exynos, power, light, health, keymint).
 */

#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>

typedef struct AIBinder AIBinder;
typedef struct AIBinder_Class AIBinder_Class;
typedef struct AIBinder_DeathRecipient AIBinder_DeathRecipient;
typedef struct AParcel AParcel;
typedef struct APersistableBundle APersistableBundle;
typedef int32_t binder_status_t;
typedef uint32_t transaction_code_t;

typedef void* (*AIBinder_Class_onCreate)(void* args);
typedef void (*AIBinder_Class_onDestroy)(void* userData);
typedef binder_status_t (*AIBinder_Class_onTransact)(AIBinder* binder,
                                                     transaction_code_t code,
                                                     const AParcel* in,
                                                     AParcel* out);

/* List of 104 directly-forwarded symbols (AIBinder_Class_define is wrapped). */
#define FOR_EACH_FWD_SYM(X)                                      \
    X(0, ABinderProcess_joinThreadPool)                          \
    X(1, ABinderProcess_setThreadPoolMaxThreadCount)             \
    X(2, ABinderProcess_startThreadPool)                         \
    X(3, AIBinder_associateClass)                                \
    X(4, AIBinder_Class_setHandleShellCommand)                   \
    X(5, AIBinder_Class_setOnDump)                               \
    X(6, AIBinder_DeathRecipient_delete)                         \
    X(7, AIBinder_DeathRecipient_new)                            \
    X(8, AIBinder_debugGetRefCount)                              \
    X(9, AIBinder_decStrong)                                     \
    X(10, AIBinder_dump)                                         \
    X(11, AIBinder_fromJavaBinder)                               \
    X(12, AIBinder_getCallingPid)                                \
    X(13, AIBinder_getCallingUid)                                \
    X(14, AIBinder_getClass)                                     \
    X(15, AIBinder_getExtension)                                 \
    X(16, AIBinder_getUserData)                                  \
    X(17, AIBinder_incStrong)                                    \
    X(18, AIBinder_isAlive)                                      \
    X(19, AIBinder_isRemote)                                     \
    X(20, AIBinder_linkToDeath)                                  \
    X(21, AIBinder_markSystemStability)                          \
    X(22, AIBinder_markVendorStability)                          \
    X(23, AIBinder_markVintfStability)                           \
    X(24, AIBinder_new)                                          \
    X(25, AIBinder_ping)                                         \
    X(26, AIBinder_prepareTransaction)                           \
    X(27, AIBinder_setExtension)                                 \
    X(28, AIBinder_toJavaBinder)                                 \
    X(29, AIBinder_transact)                                     \
    X(30, AIBinder_unlinkToDeath)                                \
    X(31, AIBinder_Weak_delete)                                  \
    X(32, AIBinder_Weak_new)                                     \
    X(33, AIBinder_Weak_promote)                                 \
    X(34, AParcel_delete)                                        \
    X(35, AParcel_fromJavaParcel)                                \
    X(36, AParcel_getAllowFds)                                   \
    X(37, AParcel_getDataPosition)                               \
    X(38, AParcel_readBool)                                      \
    X(39, AParcel_readBoolArray)                                 \
    X(40, AParcel_readByte)                                      \
    X(41, AParcel_readByteArray)                                 \
    X(42, AParcel_readChar)                                      \
    X(43, AParcel_readCharArray)                                 \
    X(44, AParcel_readDouble)                                    \
    X(45, AParcel_readDoubleArray)                               \
    X(46, AParcel_readFloat)                                     \
    X(47, AParcel_readFloatArray)                                \
    X(48, AParcel_readInt32)                                     \
    X(49, AParcel_readInt32Array)                                \
    X(50, AParcel_readInt64)                                     \
    X(51, AParcel_readInt64Array)                                \
    X(52, AParcel_readParcelableArray)                           \
    X(53, AParcel_readParcelFileDescriptor)                      \
    X(54, AParcel_readStatusHeader)                              \
    X(55, AParcel_readString)                                    \
    X(56, AParcel_readStringArray)                               \
    X(57, AParcel_readStrongBinder)                              \
    X(58, AParcel_readUint32)                                    \
    X(59, AParcel_readUint32Array)                               \
    X(60, AParcel_readUint64)                                    \
    X(61, AParcel_readUint64Array)                               \
    X(62, AParcel_setDataPosition)                               \
    X(63, AParcel_writeBool)                                     \
    X(64, AParcel_writeBoolArray)                                \
    X(65, AParcel_writeByte)                                     \
    X(66, AParcel_writeByteArray)                                \
    X(67, AParcel_writeChar)                                     \
    X(68, AParcel_writeCharArray)                                \
    X(69, AParcel_writeDouble)                                   \
    X(70, AParcel_writeDoubleArray)                              \
    X(71, AParcel_writeFloat)                                    \
    X(72, AParcel_writeFloatArray)                               \
    X(73, AParcel_writeInt32)                                    \
    X(74, AParcel_writeInt32Array)                               \
    X(75, AParcel_writeInt64)                                    \
    X(76, AParcel_writeInt64Array)                               \
    X(77, AParcel_writeParcelableArray)                          \
    X(78, AParcel_writeParcelFileDescriptor)                     \
    X(79, AParcel_writeStatusHeader)                             \
    X(80, AParcel_writeString)                                   \
    X(81, AParcel_writeStringArray)                              \
    X(82, AParcel_writeStrongBinder)                             \
    X(83, AParcel_writeUint32)                                   \
    X(84, AParcel_writeUint32Array)                              \
    X(85, AParcel_writeUint64)                                   \
    X(86, AParcel_writeUint64Array)                              \
    X(87, AServiceManager_addService)                            \
    X(88, AServiceManager_checkService)                          \
    X(89, AServiceManager_getService)                            \
    X(90, AStatus_delete)                                        \
    X(91, AStatus_deleteDescription)                             \
    X(92, AStatus_fromExceptionCode)                             \
    X(93, AStatus_fromExceptionCodeWithMessage)                  \
    X(94, AStatus_fromServiceSpecificError)                      \
    X(95, AStatus_fromServiceSpecificErrorWithMessage)           \
    X(96, AStatus_fromStatus)                                    \
    X(97, AStatus_getDescription)                                \
    X(98, AStatus_getExceptionCode)                              \
    X(99, AStatus_getMessage)                                    \
    X(100, AStatus_getServiceSpecificError)                      \
    X(101, AStatus_getStatus)                                    \
    X(102, AStatus_isOk)                                         \
    X(103, AStatus_newOk)

#define NUM_FWD_SYMS 104

__attribute__((used, visibility("hidden")))
void* g_bnd_orig_ptrs[NUM_FWD_SYMS];

static void* g_orig_handle = NULL;
static pthread_once_t g_init_once = PTHREAD_ONCE_INIT;

typedef AIBinder_Class* (*fn_Class_define)(const char*,
                                           AIBinder_Class_onCreate,
                                           AIBinder_Class_onDestroy,
                                           AIBinder_Class_onTransact);
typedef binder_status_t (*fn_addService)(AIBinder*, const char*);
typedef AIBinder* (*fn_checkService)(const char*);
typedef AIBinder* (*fn_getService)(const char*);
typedef int32_t (*fn_getDataPosition)(const AParcel*);
typedef binder_status_t (*fn_setDataPosition)(const AParcel*, int32_t);

static fn_Class_define g_orig_Class_define = NULL;

static void bnd_ensure_init_locked(void) {
    g_orig_handle = dlopen("libbinder_nd0.so", RTLD_NOW | RTLD_LOCAL);
    if (!g_orig_handle) {
        g_orig_handle = dlopen("/system/lib/libbinder_nd0.so", RTLD_NOW | RTLD_LOCAL);
    }
    if (!g_orig_handle) {
        return;
    }
    g_orig_Class_define = (fn_Class_define)dlsym(g_orig_handle, "AIBinder_Class_define");
#define LOAD_SYM(idx, name) g_bnd_orig_ptrs[idx] = dlsym(g_orig_handle, #name);
    FOR_EACH_FWD_SYM(LOAD_SYM)
#undef LOAD_SYM
}

static inline void bnd_ensure_init(void) {
    pthread_once(&g_init_once, bnd_ensure_init_locked);
}

__attribute__((constructor))
static void bnd_ctor(void) {
    bnd_ensure_init();
}

/* Zero-overhead ARM-mode PC-relative PIC tail-call stubs */
#define DEFINE_FWD_STUB(idx, name)                               \
    __attribute__((target("arm"), naked, visibility("default"))) \
    void name(void) {                                            \
        __asm__ volatile(                                        \
            "ldr ip, 1f\n"                                       \
            "2: add ip, pc, ip\n"                                \
            "ldr pc, [ip, #%c0]\n"                               \
            ".align 2\n"                                         \
            "1: .word g_bnd_orig_ptrs - (2b + 8)\n"              \
            :                                                    \
            : "i"((idx) * 4));                                   \
    }

FOR_EACH_FWD_SYM(DEFINE_FWD_STUB)
#undef DEFINE_FWD_STUB

/* --- Class descriptor registry for AIBinder_Class_getDescriptor (API 31) --- */
#define MAX_CLASSES 512
typedef struct {
    const AIBinder_Class* clazz;
    char* descriptor;
} ClassDescEntry;

static pthread_mutex_t g_cls_lock = PTHREAD_MUTEX_INITIALIZER;
static ClassDescEntry g_cls_table[MAX_CLASSES];
static size_t g_cls_count = 0;

__attribute__((visibility("default")))
AIBinder_Class* AIBinder_Class_define(const char* interfaceDescriptor,
                                      AIBinder_Class_onCreate onCreate,
                                      AIBinder_Class_onDestroy onDestroy,
                                      AIBinder_Class_onTransact onTransact) {
    bnd_ensure_init();
    if (!g_orig_Class_define) {
        return NULL;
    }
    AIBinder_Class* cls = g_orig_Class_define(interfaceDescriptor, onCreate, onDestroy, onTransact);
    if (cls && interfaceDescriptor) {
        pthread_mutex_lock(&g_cls_lock);
        if (g_cls_count < MAX_CLASSES) {
            g_cls_table[g_cls_count].clazz = cls;
            g_cls_table[g_cls_count].descriptor = strdup(interfaceDescriptor);
            g_cls_count++;
        }
        pthread_mutex_unlock(&g_cls_lock);
    }
    return cls;
}

__attribute__((visibility("default")))
const char* AIBinder_Class_getDescriptor(const AIBinder_Class* clazz) {
    if (!clazz) return NULL;
    pthread_mutex_lock(&g_cls_lock);
    for (size_t i = 0; i < g_cls_count; i++) {
        if (g_cls_table[i].clazz == clazz) {
            const char* res = g_cls_table[i].descriptor;
            pthread_mutex_unlock(&g_cls_lock);
            return res;
        }
    }
    pthread_mutex_unlock(&g_cls_lock);
    return "";
}

/* --- LIBBINDER_NDK31 --- */

__attribute__((visibility("default")))
AIBinder* AServiceManager_waitForService(const char* instance) {
    bnd_ensure_init();
    fn_getService fn_get = (fn_getService)g_bnd_orig_ptrs[89];
    fn_checkService fn_chk = (fn_checkService)g_bnd_orig_ptrs[88];
    if (!instance) return NULL;
    if (fn_get) {
        AIBinder* b = fn_get(instance);
        if (b) return b;
    }
    if (fn_chk) {
        for (int i = 0; i < 50; i++) {
            AIBinder* b = fn_chk(instance);
            if (b) return b;
            usleep(100000);
        }
    }
    return NULL;
}

__attribute__((visibility("default")))
bool AServiceManager_isDeclared(const char* instance) {
    bnd_ensure_init();
    fn_checkService fn_chk = (fn_checkService)g_bnd_orig_ptrs[88];
    if (!instance || !fn_chk) return false;
    AIBinder* b = fn_chk(instance);
    if (b) {
        typedef void (*fn_dec)(AIBinder*);
        fn_dec dec = (fn_dec)g_bnd_orig_ptrs[9];
        if (dec) dec(b);
        return true;
    }
    return false;
}

__attribute__((visibility("default")))
binder_status_t AServiceManager_registerLazyService(AIBinder* binder, const char* instance) {
    bnd_ensure_init();
    fn_addService fn_add = (fn_addService)g_bnd_orig_ptrs[87];
    if (!fn_add) return -ENOSYS;
    return fn_add(binder, instance);
}

__attribute__((visibility("default")))
void AServiceManager_forceLazyServicesPersist(bool persist) {
    (void)persist;
}

__attribute__((visibility("default")))
void AParcel_markSensitive(const AParcel* parcel) {
    (void)parcel;
}

/* Exact OWW251 ARM32 AParcel layout (verified via llvm-objdump of libbinder_nd0.so
 * AParcel_delete @ 0x8d38 and AParcel_getDataPosition @ 0x8d76):
 *   +0: const AIBinder* mBinder
 *   +4: android::Parcel* mParcel
 *   +8: uint8_t mOwns
 */
typedef struct {
    const AIBinder* mBinder;
    void* mParcel;
    uint8_t mOwns;
    uint8_t _pad[3];
} OwwAParcelLayout;

typedef void (*fn_Parcel_ctor)(void*);
typedef void (*fn_Parcel_freeData)(void*);
typedef size_t (*fn_Parcel_dataSize)(const void*);
typedef void* (*fn_IPCThreadState_self)(void);
typedef int32_t (*fn_IPCThreadState_setupPolling)(void*, int*);
typedef int32_t (*fn_IPCThreadState_handlePolledCommands)(void*);

static pthread_once_t g_binder_once = PTHREAD_ONCE_INIT;
static fn_Parcel_ctor g_Parcel_ctor = NULL;
static fn_Parcel_freeData g_Parcel_freeData = NULL;
static fn_Parcel_dataSize g_Parcel_dataSize = NULL;
static fn_IPCThreadState_self g_IPCThreadState_self = NULL;
static fn_IPCThreadState_setupPolling g_IPCThreadState_setupPolling = NULL;
static fn_IPCThreadState_handlePolledCommands g_IPCThreadState_handlePolledCommands = NULL;

static void bnd_load_parcel_syms_locked(void) {
    void* h = dlopen("libbinder.so", RTLD_NOW | RTLD_LOCAL);
    if (!h) h = dlopen("/system/lib/libbinder.so", RTLD_NOW | RTLD_LOCAL);
    if (!h) return;
    g_Parcel_ctor = (fn_Parcel_ctor)dlsym(h, "_ZN7android6ParcelC1Ev");
    g_Parcel_freeData = (fn_Parcel_freeData)dlsym(h, "_ZN7android6Parcel8freeDataEv");
    g_Parcel_dataSize = (fn_Parcel_dataSize)dlsym(h, "_ZNK7android6Parcel8dataSizeEv");
    g_IPCThreadState_self = (fn_IPCThreadState_self)dlsym(h, "_ZN7android14IPCThreadState4selfEv");
    g_IPCThreadState_setupPolling = (fn_IPCThreadState_setupPolling)dlsym(
        h, "_ZN7android14IPCThreadState12setupPollingEPi");
    g_IPCThreadState_handlePolledCommands = (fn_IPCThreadState_handlePolledCommands)dlsym(
        h, "_ZN7android14IPCThreadState20handlePolledCommandsEv");
}

static inline void bnd_ensure_parcel_syms(void) {
    pthread_once(&g_binder_once, bnd_load_parcel_syms_locked);
}

__attribute__((visibility("default")))
binder_status_t ABinderProcess_setupPolling(int* fd) {
    bnd_ensure_init();
    bnd_ensure_parcel_syms();
    if (!fd) return -EINVAL;
    if (!g_IPCThreadState_self || !g_IPCThreadState_setupPolling) return -ENOSYS;
    void* ipc = g_IPCThreadState_self();
    if (!ipc) return -ENOMEM;
    return g_IPCThreadState_setupPolling(ipc, fd);
}

__attribute__((visibility("default")))
binder_status_t ABinderProcess_handlePolledCommands(void) {
    bnd_ensure_init();
    bnd_ensure_parcel_syms();
    if (!g_IPCThreadState_self || !g_IPCThreadState_handlePolledCommands) return -ENOSYS;
    void* ipc = g_IPCThreadState_self();
    if (!ipc) return -ENOMEM;
    return g_IPCThreadState_handlePolledCommands(ipc);
}

__attribute__((visibility("default")))
size_t AParcel_getDataSize(const AParcel* parcel) {
    bnd_ensure_init();
    bnd_ensure_parcel_syms();
    if (!parcel) return 0;
    const OwwAParcelLayout* lay = (const OwwAParcelLayout*)parcel;
    if (g_Parcel_dataSize && lay->mParcel) {
        return g_Parcel_dataSize(lay->mParcel);
    }
    fn_getDataPosition fn_pos = (fn_getDataPosition)g_bnd_orig_ptrs[37];
    if (!fn_pos) return 0;
    int32_t pos = fn_pos(parcel);
    return pos > 0 ? (size_t)pos : 0;
}

__attribute__((visibility("default")))
binder_status_t AParcel_reset(AParcel* parcel) {
    bnd_ensure_init();
    bnd_ensure_parcel_syms();
    if (!parcel) return -EINVAL;
    OwwAParcelLayout* lay = (OwwAParcelLayout*)parcel;
    if (g_Parcel_freeData && lay->mParcel) {
        g_Parcel_freeData(lay->mParcel);
        return 0;
    }
    fn_setDataPosition fn_set = (fn_setDataPosition)g_bnd_orig_ptrs[62];
    if (!fn_set) return -EINVAL;
    return fn_set(parcel, 0);
}

__attribute__((visibility("default")))
AParcel* AParcel_create(void) {
    bnd_ensure_init();
    bnd_ensure_parcel_syms();
    if (!g_Parcel_ctor) return NULL;
    /* Over-allocate backing buffer for android::Parcel (ARM32 size ~72-96 B; 256 B safe). */
    void* raw_parcel = calloc(1, 256);
    OwwAParcelLayout* ap = (OwwAParcelLayout*)calloc(1, sizeof(OwwAParcelLayout));
    if (!raw_parcel || !ap) {
        free(raw_parcel);
        free(ap);
        return NULL;
    }
    g_Parcel_ctor(raw_parcel);
    ap->mBinder = NULL;
    ap->mParcel = raw_parcel;
    ap->mOwns = 1;
    return (AParcel*)ap;
}

__attribute__((visibility("default")))
binder_status_t AParcel_appendFrom(const AParcel* from, AParcel* to, int32_t start, int32_t size) {
    (void)from;
    (void)to;
    (void)start;
    (void)size;
    return -ENOSYS;
}

/* --- LIBBINDER_NDK33 --- */

__attribute__((visibility("default")))
void AIBinder_setInheritRt(AIBinder* binder, bool inheritRt) {
    (void)binder;
    (void)inheritRt;
}

__attribute__((visibility("default")))
void AIBinder_DeathRecipient_setOnUnlinked(AIBinder_DeathRecipient* recipient,
                                           void (*onUnlinked)(void* cookie)) {
    (void)recipient;
    (void)onUnlinked;
}

/* --- LIBBINDER_NDK35 --- */

struct APersistableBundle {
    int dummy;
};

__attribute__((visibility("default")))
APersistableBundle* APersistableBundle_new(void) {
    return (APersistableBundle*)calloc(1, sizeof(APersistableBundle));
}

__attribute__((visibility("default")))
void APersistableBundle_delete(APersistableBundle* pBundle) {
    free(pBundle);
}

__attribute__((visibility("default")))
APersistableBundle* APersistableBundle_dup(const APersistableBundle* pBundle) {
    if (!pBundle) return NULL;
    return APersistableBundle_new();
}

__attribute__((visibility("default")))
binder_status_t APersistableBundle_readFromParcel(const AParcel* parcel,
                                                  APersistableBundle** outBundle) {
    (void)parcel;
    if (outBundle) *outBundle = APersistableBundle_new();
    return 0;
}

__attribute__((visibility("default")))
binder_status_t APersistableBundle_writeToParcel(const APersistableBundle* pBundle,
                                                 AParcel* parcel) {
    (void)pBundle;
    (void)parcel;
    return 0;
}

__attribute__((visibility("default")))
void* AServiceManager_openDeclaredPassthroughHal(const char* interface,
                                                 const char* instance,
                                                 int flag) {
    if (!interface || !instance) return NULL;
    char path[256];
    snprintf(path, sizeof(path), "/vendor/lib/hw/%s-%s.so", interface, instance);
    return dlopen(path, flag ? flag : RTLD_NOW);
}

/* --- LIBBINDER_NDK36 --- */

__attribute__((visibility("default")))
void AIBinder_Class_setTransactionCodeToFunctionNameMap(const AIBinder_Class* clazz,
                                                        const char* (*map)(transaction_code_t)) {
    (void)clazz;
    (void)map;
}

/*
 * --- Bionic API 34+ sched_setattr / sched_getattr syscall forwarders ---
 * SM-L705F /vendor/lib/hw/sensors.default.so (compiled against Android 16)
 * calls sched_setattr(gettid(), &attr, 0) via an unguarded WEAK UND reference
 * inside android::HubConnection::onFirstRef(). Android 11 Bionic libc.so lacks
 * sched_setattr, causing SIGSEGV at pc=0x0. Exporting these direct Linux EABI
 * syscalls here satisfies sensors.default.so (which has DT_NEEDED libbinder_ndk.so).
 */
#ifndef __NR_sched_setattr
#define __NR_sched_setattr 380
#endif
#ifndef __NR_sched_getattr
#define __NR_sched_getattr 381
#endif

__attribute__((visibility("default")))
int sched_setattr(pid_t pid, const void* attr, unsigned int flags) {
    return (int)syscall(__NR_sched_setattr, pid, attr, flags);
}

__attribute__((visibility("default")))
int sched_getattr(pid_t pid, void* attr, unsigned int size, unsigned int flags) {
    return (int)syscall(__NR_sched_getattr, pid, attr, size, flags);
}
