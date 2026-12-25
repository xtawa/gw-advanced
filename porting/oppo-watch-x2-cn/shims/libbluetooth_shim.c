/*
 * ARM32 ABI adapter shim for /system/lib/libbluetooth.so on China OPPO Watch X2
 * (OWW251_11_A.125) running on Samsung Galaxy Watch Ultra (SM-L705F / SCSC WLBT).
 *
 * Why this shim exists:
 *   Stock OWW251 /system/lib/libbluetooth.so routes the entire Bluetooth host
 *   stack to OPPO's BES2700 MCU via proprietary eRPC-over-HCI ACL handle 0x01f5
 *   (142 oppo_erpc_* hooks). On SM-L705F's standard HCI Samsung SCSC Bluetooth
 *   5.3 controller (vendor.bluetooth-1-0), fake ACL handle 0x01f5 is rejected
 *   ("No active connection (hci_connection_handle=0x1f5)"), causing
 *   BLE_START_TIMEOUT after 13 s and permanently disabling Bluetooth.
 *
 *   Replacing the backend with standard AOSP Android 11 ARM32 Fluoride
 *   (/system/lib/libbluetoot0.so, 0/564 unresolved symbols against OWW251
 *   /system/lib) restores standard HCI bring-up on Samsung SCSC hardware while
 *   keeping OWW251's Bluetooth-oppo.apk + libbluetooth_jni_oppo.so untouched.
 *
 * Verified C ABI deltas between OPPO libbluetooth_jni_oppo.so and AOSP 11
 * libbluetoot0.so (disassembled and cross-checked on ARM32):
 *   1. bt_interface_t: AOSP11 = 144 B (36 words), OPPO = 152 B (38 words).
 *      Slots 0..35 match 1-to-1; OPPO appends two test slots at the end:
 *        [36] +0x90: bt_uart_loopback_test(int, int, int, int)
 *        [37] +0x94: bt_i2s_loopback_test(bool) -> int (0 = BT_STATUS_SUCCESS)
 *   2. bt_callbacks_t: AOSP11 = 56 B (14 words), OPPO = 68 B (17 words).
 *      Slots 0..13 match 1-to-1; OPPO appends 3 trailing callbacks at [14..16].
 *      shim_init() copies words [0..13] into a static 56-byte bt_callbacks_t
 *      with size=56 before invoking AOSP11 init().
 *   3. bthf_client_interface_t ("handsfree_client"): AOSP11 = 76 B (19 words),
 *      OPPO = 80 B (20 words). OPPO appends slot [19] (+0x4c, setFilter).
 *   4. btgatt_interface_t ("gatt"): identical in both (28 B, 34 client fns,
 *      11 server fns). OPPO's extra trailing bool in register_client/server is
 *      passed in r1 and ignored by AOSP11 under ARM32 AAPCS.
 */

#include <android/log.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>

#define LOG_TAG "gw_bt_shim"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

#define AOSP_BT_IFACE_WORDS 36u
#define OPPO_BT_IFACE_WORDS 38u
#define AOSP_BT_CB_WORDS    14u
#define AOSP_HF_CLI_WORDS   19u
#define OPPO_HF_CLI_WORDS   20u

#define BT_IFACE_SLOT_INIT                1u
#define BT_IFACE_SLOT_GET_PROFILE_IFACE   22u
#define BT_IFACE_SLOT_UART_LOOPBACK_TEST  36u
#define BT_IFACE_SLOT_I2S_LOOPBACK_TEST   37u

typedef int (*bt_init_fn)(void* callbacks, uintptr_t a1, uintptr_t a2,
                          uintptr_t a3, uintptr_t a4, uintptr_t a5);
typedef const void* (*bt_get_profile_iface_fn)(const char* profile_id);

static pthread_once_t g_load_once = PTHREAD_ONCE_INIT;
static void* g_aosp_handle = NULL;
static const uint32_t* g_aosp_iface = NULL;
static bt_init_fn g_orig_init = NULL;
static bt_get_profile_iface_fn g_orig_get_profile_iface = NULL;

static uint32_t g_aosp_callbacks[AOSP_BT_CB_WORDS];
static uint32_t g_hf_client_iface[OPPO_HF_CLI_WORDS];
static int g_hf_client_ready = 0;

/* Exported symbol matching libbluetooth.so ABI: 152-byte bt_interface_t. */
__attribute__((visibility("default")))
uint32_t bluetoothInterface[OPPO_BT_IFACE_WORDS] = {
    OPPO_BT_IFACE_WORDS * sizeof(uint32_t),
};

static int shim_bt_uart_loopback_test(int a0, int a1, int a2, int a3) {
    ALOGI("bt_uart_loopback_test(%d,%d,%d,%d) ignored (no BES MCU)", a0, a1, a2, a3);
    return 0;
}

static int shim_bt_i2s_loopback_test(int enable) {
    ALOGI("bt_i2s_loopback_test(%d) ignored (no BES MCU)", enable);
    return 0;
}

static int shim_hf_client_set_filter(const void* data) {
    (void)data;
    return 0;
}

static int shim_init(void* callbacks, uintptr_t a1, uintptr_t a2,
                     uintptr_t a3, uintptr_t a4, uintptr_t a5);
static const void* shim_get_profile_interface(const char* profile_id);

static void load_aosp_backend_once(void) {
    g_aosp_handle = dlopen("libbluetoot0.so", RTLD_NOW | RTLD_LOCAL);
    if (!g_aosp_handle) {
        ALOGE("dlopen(libbluetoot0.so) failed: %s", dlerror());
        return;
    }

    const uint32_t* iface = (const uint32_t*)dlsym(g_aosp_handle, "bluetoothInterface");
    if (!iface) {
        ALOGE("dlsym(bluetoothInterface) in libbluetoot0.so failed: %s", dlerror());
        return;
    }

    uint32_t aosp_size = iface[0];
    if (aosp_size != AOSP_BT_IFACE_WORDS * sizeof(uint32_t)) {
        ALOGE("Unexpected AOSP bluetoothInterface size=%u (expected %u)",
              aosp_size, (unsigned)(AOSP_BT_IFACE_WORDS * sizeof(uint32_t)));
        return;
    }

    g_aosp_iface = iface;
    memcpy(bluetoothInterface, iface, AOSP_BT_IFACE_WORDS * sizeof(uint32_t));
    bluetoothInterface[0] = OPPO_BT_IFACE_WORDS * sizeof(uint32_t);

    g_orig_init = (bt_init_fn)(uintptr_t)iface[BT_IFACE_SLOT_INIT];
    g_orig_get_profile_iface =
        (bt_get_profile_iface_fn)(uintptr_t)iface[BT_IFACE_SLOT_GET_PROFILE_IFACE];

    bluetoothInterface[BT_IFACE_SLOT_INIT] = (uint32_t)(uintptr_t)&shim_init;
    bluetoothInterface[BT_IFACE_SLOT_GET_PROFILE_IFACE] =
        (uint32_t)(uintptr_t)&shim_get_profile_interface;
    bluetoothInterface[BT_IFACE_SLOT_UART_LOOPBACK_TEST] =
        (uint32_t)(uintptr_t)&shim_bt_uart_loopback_test;
    bluetoothInterface[BT_IFACE_SLOT_I2S_LOOPBACK_TEST] =
        (uint32_t)(uintptr_t)&shim_bt_i2s_loopback_test;

    ALOGI("Loaded AOSP 11 Fluoride backend libbluetoot0.so (iface=%p -> 152B OPPO ABI)",
          (const void*)iface);
}

__attribute__((constructor))
static void gw_bt_shim_ctor(void) {
    pthread_once(&g_load_once, load_aosp_backend_once);
}

static int shim_init(void* callbacks, uintptr_t a1, uintptr_t a2,
                     uintptr_t a3, uintptr_t a4, uintptr_t a5) {
    pthread_once(&g_load_once, load_aosp_backend_once);
    if (!g_orig_init) {
        ALOGE("shim_init called without loaded AOSP backend");
        return 1; /* BT_STATUS_FAIL */
    }
    if (!callbacks) {
        return 4; /* BT_STATUS_PARM_INVALID */
    }

    uint32_t caller_size = *(const uint32_t*)callbacks;
    uint32_t copy_bytes = AOSP_BT_CB_WORDS * sizeof(uint32_t);
    memset(g_aosp_callbacks, 0, sizeof(g_aosp_callbacks));
    if (caller_size < copy_bytes) {
        copy_bytes = caller_size;
    }
    memcpy(g_aosp_callbacks, callbacks, copy_bytes);
    g_aosp_callbacks[0] = AOSP_BT_CB_WORDS * sizeof(uint32_t);

    ALOGI("shim_init forwarding bt_callbacks_t (caller=%uB -> aosp=%uB)",
          caller_size, (unsigned)(AOSP_BT_CB_WORDS * sizeof(uint32_t)));
    return g_orig_init(g_aosp_callbacks, a1, a2, a3, a4, a5);
}

static const void* shim_get_profile_interface(const char* profile_id) {
    pthread_once(&g_load_once, load_aosp_backend_once);
    if (!g_orig_get_profile_iface || !profile_id) {
        return NULL;
    }
    const void* res = g_orig_get_profile_iface(profile_id);
    if (!res) {
        return NULL;
    }
    if (strcmp(profile_id, "handsfree_client") == 0) {
        uint32_t sz = *(const uint32_t*)res;
        if (sz == AOSP_HF_CLI_WORDS * sizeof(uint32_t)) {
            if (!g_hf_client_ready) {
                memcpy(g_hf_client_iface, res, AOSP_HF_CLI_WORDS * sizeof(uint32_t));
                g_hf_client_iface[0] = OPPO_HF_CLI_WORDS * sizeof(uint32_t);
                g_hf_client_iface[AOSP_HF_CLI_WORDS] =
                    (uint32_t)(uintptr_t)&shim_hf_client_set_filter;
                g_hf_client_ready = 1;
            }
            return g_hf_client_iface;
        }
    }
    return res;
}
