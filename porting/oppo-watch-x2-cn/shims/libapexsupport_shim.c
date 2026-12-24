/*
 * Open-source LLNDK Compatibility Shim: /system/lib/libapexsupport.so
 *
 * SM-L705F (Android 16 / board_api_level 202504) /vendor/lib/libbinder.so has
 * DT_NEEDED: libapexsupport.so (introduced as an LL-NDK library in Android 15).
 * Android 11 (OWW251 / API 30) does not ship libapexsupport.so, which caused
 * /vendor/bin/vndservicemanager and every SM-L705F vendor binary linking
 * /vendor/lib/libbinder.so to fail at dynamic link time with exit status 1
 * (triggering vndservicemanager's onrestart class_restart main/hal/early_hal
 * bootloop).
 *
 * Provides the full Android 15/16 libapexsupport C ABI with zero dependencies
 * beyond Android 11 Bionic libc.so and libdl.so.
 */

#include <dlfcn.h>
#include <stddef.h>
#include <stdint.h>

typedef struct AApexInfo {
    int _unused;
} AApexInfo;

enum {
    AAPEXINFO_OK = 0,
    AAPEXINFO_NO_APEX = 1,
    AAPEXINFO_INVALID_ARGUMENT = 2,
};

__attribute__((visibility("default")))
int32_t AApexInfo_create(AApexInfo **out_info) {
    if (out_info) {
        *out_info = NULL;
    }
    return AAPEXINFO_NO_APEX;
}

__attribute__((visibility("default")))
int32_t AApexInfo_createWithName(const char *name, AApexInfo **out_info) {
    (void)name;
    if (out_info) {
        *out_info = NULL;
    }
    return AAPEXINFO_NO_APEX;
}

__attribute__((visibility("default")))
void AApexInfo_destroy(AApexInfo *info) {
    (void)info;
}

__attribute__((visibility("default")))
const char *AApexInfo_getName(const AApexInfo *info) {
    (void)info;
    return "";
}

__attribute__((visibility("default")))
int64_t AApexInfo_getVersion(const AApexInfo *info) {
    (void)info;
    return 0;
}

__attribute__((visibility("default")))
void *AApexSupport_loadLibrary(const char *name, const char *apex_name, int flags) {
    (void)apex_name;
    if (!name) {
        return NULL;
    }
    return dlopen(name, flags);
}
