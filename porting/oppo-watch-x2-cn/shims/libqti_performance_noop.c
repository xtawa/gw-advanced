/*
 * Zero-IPC JNI no-op shim for /system_ext/lib/libqti_performance.so
 * Target: China OPPO Watch X2/X3 (OWW251 / OWW261) on Samsung Galaxy Watch Ultra (SM-L705F / Exynos W1000).
 *
 * Why this shim exists:
 *   OWW251/OWW261 ships Qualcomm QPerformance.jar in system_server and app processes,
 *   which calls libqti_performance.so -> libqti-perfd-client_system.so & vendor.qti.hardware.iop@2.0.
 *   On SM-L705F (Exynos W1000, no Qualcomm Perf/IOP HAL), every Activity launch, touch boost,
 *   and window transition triggers repeated hwservicemanager Binder lookups for
 *   vendor.qti.hardware.perf@2.2::IPerf/default and vendor.qti.hardware.iop@2.0::IIop/default
 *   (~955 failed IPCs + ANDR-PERF-CLIENT-SYS error logs every ~160s), burning CPU and standby power.
 *
 *   Replacing /system_ext/lib/libqti_performance.so with this zero-dependency C JNI stub
 *   registers all 11 native methods of com/qualcomm/qti/Performance cleanly (zero UnsatisfiedLinkError,
 *   zero BOOTCLASSPATH modification) and returns immediately with zero Binder IPC.
 */

#include <jni.h>
#include <stddef.h>

static jint qti_perf_lock_acq(JNIEnv* env, jobject thiz, jint handle, jint duration, jintArray list) {
    (void)env; (void)thiz; (void)handle; (void)duration; (void)list;
    return -1;
}

static jint qti_perf_lock_rel(JNIEnv* env, jobject thiz, jint handle) {
    (void)env; (void)thiz; (void)handle;
    return 0;
}

static jint qti_perf_hint(JNIEnv* env, jobject thiz, jint hint, jstring userDataStr, jint userData1, jint userData2) {
    (void)env; (void)thiz; (void)hint; (void)userDataStr; (void)userData1; (void)userData2;
    return -1;
}

static jint qti_perf_get_feedback(JNIEnv* env, jobject thiz, jint req, jstring userDataStr) {
    (void)env; (void)thiz; (void)req; (void)userDataStr;
    return -1;
}

static jint qti_perf_io_prefetch_start(JNIEnv* env, jobject thiz, jint pid, jstring pkgName, jstring codePath) {
    (void)env; (void)thiz; (void)pid; (void)pkgName; (void)codePath;
    return -1;
}

static jint qti_perf_io_prefetch_stop(JNIEnv* env, jobject thiz) {
    (void)env; (void)thiz;
    return 0;
}

static jint qti_perf_uxEngine_events(JNIEnv* env, jobject thiz, jint opcode, jint pid, jstring pkgName, jint lat) {
    (void)env; (void)thiz; (void)opcode; (void)pid; (void)pkgName; (void)lat;
    return -1;
}

static jstring qti_perf_uxEngine_trigger(JNIEnv* env, jobject thiz, jint opcode) {
    (void)env; (void)thiz; (void)opcode;
    return NULL;
}

static jstring qti_perf_get_prop(JNIEnv* env, jobject thiz, jstring propName, jstring defVal) {
    (void)env; (void)thiz; (void)propName;
    return defVal;
}

static jint qti_perf_lock_acq_rel(JNIEnv* env, jobject thiz, jint handle, jint duration,
                                  jint numArgs, jint reserveNumArgs, jintArray list) {
    (void)env; (void)thiz; (void)handle; (void)duration;
    (void)numArgs; (void)reserveNumArgs; (void)list;
    return -1;
}

static void qti_perf_event(JNIEnv* env, jobject thiz, jint evId, jstring pkgName, jint numArgs, jintArray list) {
    (void)env; (void)thiz; (void)evId; (void)pkgName; (void)numArgs; (void)list;
}

static const JNINativeMethod kQtiPerfMethods[] = {
    {"native_perf_lock_acq",          "(II[I)I",                                                (void*)qti_perf_lock_acq},
    {"native_perf_lock_rel",          "(I)I",                                                   (void*)qti_perf_lock_rel},
    {"native_perf_hint",              "(ILjava/lang/String;II)I",                               (void*)qti_perf_hint},
    {"native_perf_get_feedback",      "(ILjava/lang/String;)I",                                 (void*)qti_perf_get_feedback},
    {"native_perf_io_prefetch_start", "(ILjava/lang/String;Ljava/lang/String;)I",               (void*)qti_perf_io_prefetch_start},
    {"native_perf_io_prefetch_stop",  "()I",                                                    (void*)qti_perf_io_prefetch_stop},
    {"native_perf_uxEngine_events",   "(IILjava/lang/String;I)I",                               (void*)qti_perf_uxEngine_events},
    {"native_perf_uxEngine_trigger",  "(I)Ljava/lang/String;",                                  (void*)qti_perf_uxEngine_trigger},
    {"native_perf_get_prop",          "(Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;", (void*)qti_perf_get_prop},
    {"native_perf_lock_acq_rel",      "(IIII[I)I",                                              (void*)qti_perf_lock_acq_rel},
    {"native_perf_event",             "(ILjava/lang/String;I[I)V",                              (void*)qti_perf_event},
};

/* Keep symbol parity with stock libqti_performance.so for any direct caller. */
int register_com_qualcomm_qti_Performance(JNIEnv* env) {
    if (!env) return -1;
    jclass cls = (*env)->FindClass(env, "com/qualcomm/qti/Performance");
    if (!cls) {
        if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
        return -1;
    }
    /* Register each method individually so minor donor signature differences never abort load. */
    const size_t n = sizeof(kQtiPerfMethods) / sizeof(kQtiPerfMethods[0]);
    for (size_t i = 0; i < n; ++i) {
        if ((*env)->RegisterNatives(env, cls, &kQtiPerfMethods[i], 1) < 0) {
            if ((*env)->ExceptionCheck(env)) (*env)->ExceptionClear(env);
        }
    }
    (*env)->DeleteLocalRef(env, cls);
    return 0;
}

JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* vm, void* reserved) {
    (void)reserved;
    JNIEnv* env = NULL;
    if (!vm || (*vm)->GetEnv(vm, (void**)&env, JNI_VERSION_1_6) != JNI_OK || !env) {
        return JNI_ERR;
    }
    (void)register_com_qualcomm_qti_Performance(env);
    return JNI_VERSION_1_6;
}
