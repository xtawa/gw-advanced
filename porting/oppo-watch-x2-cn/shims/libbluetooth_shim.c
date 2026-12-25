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
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LOG_TAG "gw_bt_shim"
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

#define AOSP_BT_IFACE_WORDS 36u
#define OPPO_BT_IFACE_WORDS 38u
#define AOSP_BT_CB_WORDS    14u
#define AOSP_HF_CLI_WORDS   19u
#define OPPO_HF_CLI_WORDS   20u

#define BT_IFACE_SLOT_INIT                  1u
#define BT_IFACE_SLOT_SET_ADAPTER_PROPERTY  7u
#define BT_IFACE_SLOT_GET_PROFILE_IFACE     22u
#define BT_IFACE_SLOT_UART_LOOPBACK_TEST    36u
#define BT_IFACE_SLOT_I2S_LOOPBACK_TEST     37u

#define BT_CB_SLOT_ADAPTER_PROPERTIES       2u

#define BT_PROPERTY_BDNAME                  1
#define BT_PROPERTY_BDADDR                  2

typedef struct {
    int type;
    int len;
    void* val;
} gw_bt_property_t;

typedef int (*bt_init_fn)(void* callbacks, uintptr_t a1, uintptr_t a2,
                          uintptr_t a3, uintptr_t a4, uintptr_t a5);
typedef int (*bt_set_adapter_property_fn)(const gw_bt_property_t* property);
typedef const void* (*bt_get_profile_iface_fn)(const char* profile_id);
typedef void (*bt_adapter_properties_cb_fn)(int status, int num_properties,
                                            gw_bt_property_t* properties);

static pthread_once_t g_load_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t g_shim_lock = PTHREAD_MUTEX_INITIALIZER;
static void* g_aosp_handle = NULL;
static const uint32_t* g_aosp_iface = NULL;
static bt_init_fn g_orig_init = NULL;
static bt_set_adapter_property_fn g_orig_set_adapter_property = NULL;
static bt_get_profile_iface_fn g_orig_get_profile_iface = NULL;

static uint32_t g_aosp_callbacks[AOSP_BT_CB_WORDS];
static bt_adapter_properties_cb_fn g_orig_adapter_properties_cb = NULL;
static uint8_t g_bdaddr[6];
static int g_has_bdaddr = 0;
static int g_bdname_pushed = 0;
static int g_bdname_pushed_with_mac = 0;

static uint32_t g_hf_client_iface[OPPO_HF_CLI_WORDS];
static int g_hf_client_ready = 0;

/* Exported symbol matching libbluetooth.so ABI: 152-byte bt_interface_t. */
__attribute__((visibility("default")))
uint32_t bluetoothInterface[OPPO_BT_IFACE_WORDS] = {
    OPPO_BT_IFACE_WORDS * sizeof(uint32_t),
};

static int prop_str_equals(const char* val, int len, const char* target) {
    size_t tlen = strlen(target);
    if (len < 0 || !val) {
        return 0;
    }
    /* Strip any trailing NULs Fluoride may include in len. */
    while (len > 0 && val[len - 1] == '\0') {
        --len;
    }
    return ((size_t)len == tlen) && (memcmp(val, target, tlen) == 0);
}

static int is_placeholder_bt_name(const char* val, int len) {
    if (!val || len <= 0) {
        return 1;
    }
    while (len > 0 && val[len - 1] == '\0') {
        --len;
    }
    if (len == 0) {
        return 1;
    }
    return prop_str_equals(val, len, "hello") ||
           prop_str_equals(val, len, "Android") ||
           prop_str_equals(val, len, "Monaco for arm") ||
           prop_str_equals(val, len, "SM-L705F");
}

static void shim_adapter_properties_cb(int status, int num_properties,
                                       gw_bt_property_t* properties) {
    bt_adapter_properties_cb_fn orig_cb = NULL;
    bt_set_adapter_property_fn set_prop_fn = NULL;
    int has_mac = 0;
    uint8_t mac_copy[6];

    pthread_mutex_lock(&g_shim_lock);
    orig_cb = g_orig_adapter_properties_cb;
    set_prop_fn = g_orig_set_adapter_property;
    if (properties && num_properties > 0) {
        for (int i = 0; i < num_properties; ++i) {
            if (properties[i].type == BT_PROPERTY_BDADDR &&
                properties[i].len == 6 && properties[i].val != NULL) {
                memcpy(g_bdaddr, properties[i].val, 6);
                g_has_bdaddr = 1;
            }
        }
    }
    has_mac = g_has_bdaddr;
    if (has_mac) {
        memcpy(mac_copy, g_bdaddr, 6);
    }
    pthread_mutex_unlock(&g_shim_lock);

    if (!orig_cb) {
        return;
    }
    if (!properties || num_properties <= 0) {
        orig_cb(status, num_properties, properties);
        return;
    }

    int bdname_idx = -1;
    int need_override = 0;
    for (int i = 0; i < num_properties; ++i) {
        if (properties[i].type == BT_PROPERTY_BDNAME) {
            bdname_idx = i;
            const char* cur = (const char*)properties[i].val;
            int cur_len = properties[i].len;
            if (is_placeholder_bt_name(cur, cur_len)) {
                need_override = 1;
            } else if (has_mac && prop_str_equals(cur, cur_len, "OPPO Watch X2")) {
                pthread_mutex_lock(&g_shim_lock);
                if (!g_bdname_pushed_with_mac) {
                    need_override = 1;
                }
                pthread_mutex_unlock(&g_shim_lock);
            }
            break;
        }
    }

    if (!need_override || bdname_idx < 0) {
        orig_cb(status, num_properties, properties);
        return;
    }

    /* Zero-initialized 256B buffer satisfies Fluoride bt_bdname_t (249B) safely. */
    char name_buf[256];
    memset(name_buf, 0, sizeof(name_buf));
    if (has_mac) {
        snprintf(name_buf, sizeof(name_buf), "OPPO Watch X2 %02X%02X",
                 (unsigned)mac_copy[4], (unsigned)mac_copy[5]);
    } else {
        snprintf(name_buf, sizeof(name_buf), "OPPO Watch X2");
    }
    int new_len = (int)strlen(name_buf);

    gw_bt_property_t stack_props[32];
    gw_bt_property_t* out_props = stack_props;
    if (num_properties > 32) {
        out_props = (gw_bt_property_t*)malloc((size_t)num_properties * sizeof(gw_bt_property_t));
        if (!out_props) {
            orig_cb(status, num_properties, properties);
            return;
        }
    }
    memcpy(out_props, properties, (size_t)num_properties * sizeof(gw_bt_property_t));
    out_props[bdname_idx].val = name_buf;
    out_props[bdname_idx].len = new_len;

    int should_push = 0;
    pthread_mutex_lock(&g_shim_lock);
    if (!g_bdname_pushed || (has_mac && !g_bdname_pushed_with_mac)) {
        g_bdname_pushed = 1;
        if (has_mac) {
            g_bdname_pushed_with_mac = 1;
        }
        should_push = 1;
    }
    pthread_mutex_unlock(&g_shim_lock);

    orig_cb(status, num_properties, out_props);

    if (should_push && set_prop_fn) {
        gw_bt_property_t persist_prop;
        persist_prop.type = BT_PROPERTY_BDNAME;
        persist_prop.len = new_len;
        persist_prop.val = name_buf;
        ALOGI("Replacing AOSP placeholder BT name with '%s' (mac=%d)", name_buf, has_mac);
        int rc = set_prop_fn(&persist_prop);
        if (rc != 0) {
            ALOGE("set_adapter_property(BT_PROPERTY_BDNAME='%s') returned %d", name_buf, rc);
        }
    }

    if (out_props != stack_props) {
        free(out_props);
    }
}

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
    g_orig_set_adapter_property =
        (bt_set_adapter_property_fn)(uintptr_t)iface[BT_IFACE_SLOT_SET_ADAPTER_PROPERTY];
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
    if (caller_size < copy_bytes) {
        copy_bytes = caller_size;
    }

    int has_bdname_hook = 0;
    pthread_mutex_lock(&g_shim_lock);
    memset(g_aosp_callbacks, 0, sizeof(g_aosp_callbacks));
    memcpy(g_aosp_callbacks, callbacks, copy_bytes);
    g_aosp_callbacks[0] = AOSP_BT_CB_WORDS * sizeof(uint32_t);
    g_orig_adapter_properties_cb =
        (bt_adapter_properties_cb_fn)(uintptr_t)g_aosp_callbacks[BT_CB_SLOT_ADAPTER_PROPERTIES];
    if (g_orig_adapter_properties_cb != NULL) {
        g_aosp_callbacks[BT_CB_SLOT_ADAPTER_PROPERTIES] =
            (uint32_t)(uintptr_t)&shim_adapter_properties_cb;
        has_bdname_hook = 1;
    }
    g_bdname_pushed = 0;
    g_bdname_pushed_with_mac = 0;
    pthread_mutex_unlock(&g_shim_lock);

    ALOGI("shim_init forwarding bt_callbacks_t (caller=%uB -> aosp=%uB, bdname_hook=%d)",
          caller_size, (unsigned)(AOSP_BT_CB_WORDS * sizeof(uint32_t)),
          has_bdname_hook);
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
            pthread_mutex_lock(&g_shim_lock);
            if (!g_hf_client_ready) {
                memcpy(g_hf_client_iface, res, AOSP_HF_CLI_WORDS * sizeof(uint32_t));
                g_hf_client_iface[0] = OPPO_HF_CLI_WORDS * sizeof(uint32_t);
                g_hf_client_iface[AOSP_HF_CLI_WORDS] =
                    (uint32_t)(uintptr_t)&shim_hf_client_set_filter;
                g_hf_client_ready = 1;
            }
            pthread_mutex_unlock(&g_shim_lock);
            return g_hf_client_iface;
        }
    }
    return res;
}
