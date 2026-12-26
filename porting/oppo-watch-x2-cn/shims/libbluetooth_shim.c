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
#define AOSP_GATT_IFACE_WORDS       7u
#define AOSP_GATT_SERVER_WORDS      11u

#define BT_IFACE_SLOT_INIT                  1u
#define BT_IFACE_SLOT_GET_ADAPTER_PROPERTY  6u
#define BT_IFACE_SLOT_SET_ADAPTER_PROPERTY  7u
#define BT_IFACE_SLOT_GET_PROFILE_IFACE     22u
#define BT_IFACE_SLOT_UART_LOOPBACK_TEST    36u
#define BT_IFACE_SLOT_I2S_LOOPBACK_TEST     37u

#define BT_GATT_IFACE_SLOT_SERVER           4u
#define BT_GATTS_SLOT_ADD_SERVICE           4u

#define BT_CB_SLOT_ADAPTER_STATE_CHANGED    1u
#define BT_CB_SLOT_ADAPTER_PROPERTIES       2u

#define BT_STATE_OFF                        0
#define BT_STATE_ON                         1
/* OPPO AdapterService.stateChangeCallback custom stack-state replies */
#define BT_STATE_OPPO_STACK_ON              5
#define BT_STATE_OPPO_STACK_OFF             6

#define BT_PROPERTY_BDNAME                  1
#define BT_PROPERTY_BDADDR                  2
/* OPPO AdapterService.pingMcuBTStack() & triggerNaiveAssert() custom props */
#define OPPO_BT_PROP_MCU_STACK_STATE        20
#define OPPO_BT_PROP_TRIGGER_ASSERT         21

#define BTGATT_DB_DESCRIPTOR                4u
#define GATT_PERM_WRITE                     0x0010u
#define GATT_PERM_WRITE_ENCRYPTED           0x0020u
#define GATT_PERM_WRITE_ENC_MITM            0x0040u
#define GATT_PERM_WRITE_SIGNED_MITM         0x0100u

typedef struct {
    int type;
    int len;
    void* val;
} gw_bt_property_t;

/* Exact AOSP 11 ARM32 btgatt_db_element_t (36 B, verified against libbluetooth_jni.so). */
typedef struct {
    uint16_t id;
    uint8_t  uuid[16];
    uint8_t  _pad0[2];
    uint32_t type;
    uint16_t attribute_handle;
    uint16_t start_handle;
    uint16_t end_handle;
    uint8_t  properties;
    uint8_t  _pad1;
    uint16_t permissions;
    uint8_t  _pad2[2];
} gw_btgatt_db_element_t;

_Static_assert(sizeof(gw_btgatt_db_element_t) == 36, "btgatt_db_element_t size must be 36");
_Static_assert(__builtin_offsetof(gw_btgatt_db_element_t, type) == 0x14, "type offset");
_Static_assert(__builtin_offsetof(gw_btgatt_db_element_t, properties) == 0x1e, "properties offset");
_Static_assert(__builtin_offsetof(gw_btgatt_db_element_t, permissions) == 0x20, "permissions offset");

/* libc++ std::vector<btgatt_db_element_t> layout passed by hidden pointer in r1 (ARM32 AAPCS). */
typedef struct {
    gw_btgatt_db_element_t* begin;
    gw_btgatt_db_element_t* end;
    gw_btgatt_db_element_t* end_cap;
} gw_btgatt_db_vec_t;

typedef int (*bt_init_fn)(void* callbacks, uintptr_t a1, uintptr_t a2,
                          uintptr_t a3, uintptr_t a4, uintptr_t a5);
typedef int (*bt_get_adapter_property_fn)(int type);
typedef int (*bt_set_adapter_property_fn)(const gw_bt_property_t* property);
typedef const void* (*bt_get_profile_iface_fn)(const char* profile_id);
typedef int (*bt_gatts_add_service_fn)(int server_if, gw_btgatt_db_vec_t* service);
typedef void (*bt_adapter_state_changed_cb_fn)(int state);
typedef void (*bt_adapter_properties_cb_fn)(int status, int num_properties,
                                            gw_bt_property_t* properties);

static pthread_once_t g_load_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t g_shim_lock = PTHREAD_MUTEX_INITIALIZER;
static void* g_aosp_handle = NULL;
static const uint32_t* g_aosp_iface = NULL;
static bt_init_fn g_orig_init = NULL;
static bt_get_adapter_property_fn g_orig_get_adapter_property = NULL;
static bt_set_adapter_property_fn g_orig_set_adapter_property = NULL;
static bt_get_profile_iface_fn g_orig_get_profile_iface = NULL;

static uint32_t g_aosp_callbacks[AOSP_BT_CB_WORDS];
static bt_adapter_state_changed_cb_fn g_orig_adapter_state_cb = NULL;
static bt_adapter_properties_cb_fn g_orig_adapter_properties_cb = NULL;
static uint8_t g_bdaddr[6];
static int g_has_bdaddr = 0;
static int g_bt_state_on = 0;
static int g_bdname_committed_on = 0;
static int g_bdname_committed_with_mac = 0;
static int g_user_custom_name = 0;
static int g_commit_in_progress = 0;
static int g_pending_mcu_ping_reply = 0;

static uint32_t g_hf_client_iface[OPPO_HF_CLI_WORDS];
static int g_hf_client_ready = 0;

static uint32_t g_gatt_iface[AOSP_GATT_IFACE_WORDS];
static uint32_t g_gatt_server_iface[AOSP_GATT_SERVER_WORDS];
static bt_gatts_add_service_fn g_orig_gatts_add_service = NULL;
static int g_gatt_ready = 0;

static void load_aosp_backend_once(void);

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

static void format_watch_bt_name(char* out, size_t out_sz, int has_mac, const uint8_t mac[6]) {
    memset(out, 0, out_sz);
    if (has_mac) {
        snprintf(out, out_sz, "OPPO Watch X2 %02X%02X",
                 (unsigned)mac[4], (unsigned)mac[5]);
    } else {
        snprintf(out, out_sz, "OPPO Watch X2");
    }
}

/*
 * Commit "OPPO Watch X2 [XXXX]" to Fluoride (HCI_Write_Local_Name + BLE GAP
 * Device Name + bt_config.conf). Only marks committed when set_adapter_property
 * returns 0 (BT_STATUS_SUCCESS) AFTER BT_STATE_ON, so early BLE_ON calls that
 * return BT_STATUS_NOT_READY (2) automatically retry on BT_STATE_ON and on the
 * first post-enable set_adapter_property (e.g. SCAN_MODE).
 */
static void try_commit_watch_bdname(const char* reason) {
    bt_set_adapter_property_fn set_prop_fn = NULL;
    int has_mac = 0;
    int state_on = 0;
    uint8_t mac_copy[6];

    pthread_mutex_lock(&g_shim_lock);
    set_prop_fn = g_orig_set_adapter_property;
    if (!set_prop_fn || g_user_custom_name || g_commit_in_progress) {
        pthread_mutex_unlock(&g_shim_lock);
        return;
    }
    has_mac = g_has_bdaddr;
    state_on = g_bt_state_on;
    if (g_bdname_committed_on && (!has_mac || g_bdname_committed_with_mac)) {
        pthread_mutex_unlock(&g_shim_lock);
        return;
    }
    if (has_mac) {
        memcpy(mac_copy, g_bdaddr, 6);
    }
    g_commit_in_progress = 1;
    pthread_mutex_unlock(&g_shim_lock);

    /* Zero-initialized 256B buffer satisfies Fluoride bt_bdname_t (249B) safely. */
    char name_buf[256];
    format_watch_bt_name(name_buf, sizeof(name_buf), has_mac, mac_copy);
    gw_bt_property_t persist_prop;
    persist_prop.type = BT_PROPERTY_BDNAME;
    persist_prop.len = (int)strlen(name_buf);
    persist_prop.val = name_buf;

    int rc = set_prop_fn(&persist_prop);
    if (rc == 0) {
        ALOGI("Committed watch BT name '%s' (%s, mac=%d, state_on=%d)",
              name_buf, reason, has_mac, state_on);
    } else {
        ALOGI("Deferring watch BT name '%s' (%s, rc=%d, mac=%d, state_on=%d)",
              name_buf, reason, rc, has_mac, state_on);
    }

    pthread_mutex_lock(&g_shim_lock);
    g_commit_in_progress = 0;
    if (rc == 0 && state_on) {
        g_bdname_committed_on = 1;
        if (has_mac) {
            g_bdname_committed_with_mac = 1;
        }
    }
    pthread_mutex_unlock(&g_shim_lock);
}

static void shim_adapter_state_changed_cb(int state) {
    bt_adapter_state_changed_cb_fn orig_cb = NULL;

    pthread_mutex_lock(&g_shim_lock);
    orig_cb = g_orig_adapter_state_cb;
    if (state == BT_STATE_ON) {
        g_bt_state_on = 1;
        g_bdname_committed_on = 0;
        g_bdname_committed_with_mac = 0;
    } else if (state == BT_STATE_OFF) {
        g_bt_state_on = 0;
        g_bdname_committed_on = 0;
        g_bdname_committed_with_mac = 0;
        g_pending_mcu_ping_reply = 0;
    }
    pthread_mutex_unlock(&g_shim_lock);

    /* Push BT name BEFORE forwarding BT_STATE_ON so HCI_Write_Local_Name and
     * BLE ScanResponse update ahead of OOBE/HeyAccessory advertising start. */
    if (state == BT_STATE_ON) {
        try_commit_watch_bdname("BT_STATE_ON");
    }

    if (orig_cb) {
        orig_cb(state);
    }
}

static int is_default_watch_mac_name(const char* val, int len) {
    if (!val || len <= 0) {
        return 0;
    }
    while (len > 0 && val[len - 1] == '\0') {
        --len;
    }
    /* Exact pattern: "OPPO Watch X2 XXXX" (18 chars, 4 uppercase hex digits). */
    const char prefix[] = "OPPO Watch X2 ";
    const size_t plen = sizeof(prefix) - 1;
    if ((size_t)len != plen + 4 || memcmp(val, prefix, plen) != 0) {
        return 0;
    }
    for (size_t i = plen; i < plen + 4; ++i) {
        char c = val[i];
        int is_hex = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F');
        if (!is_hex) {
            return 0;
        }
    }
    return 1;
}

static void shim_adapter_properties_cb(int status, int num_properties,
                                       gw_bt_property_t* properties) {
    bt_adapter_properties_cb_fn orig_cb = NULL;
    bt_adapter_state_changed_cb_fn ping_state_cb = NULL;
    int ping_reply_state = BT_STATE_OPPO_STACK_OFF;
    int send_ping_reply = 0;
    int has_mac = 0;
    int newly_got_mac = 0;
    uint8_t mac_copy[6];

    pthread_mutex_lock(&g_shim_lock);
    orig_cb = g_orig_adapter_properties_cb;
    if (g_pending_mcu_ping_reply > 0 && g_orig_adapter_state_cb != NULL) {
        g_pending_mcu_ping_reply--;
        ping_state_cb = g_orig_adapter_state_cb;
        ping_reply_state = g_bt_state_on ? BT_STATE_OPPO_STACK_ON : BT_STATE_OPPO_STACK_OFF;
        send_ping_reply = 1;
    }
    if (properties && num_properties > 0) {
        for (int i = 0; i < num_properties; ++i) {
            if (properties[i].type == BT_PROPERTY_BDADDR &&
                properties[i].len == 6 && properties[i].val != NULL) {
                if (!g_has_bdaddr || memcmp(g_bdaddr, properties[i].val, 6) != 0) {
                    memcpy(g_bdaddr, properties[i].val, 6);
                    g_has_bdaddr = 1;
                    newly_got_mac = 1;
                }
            }
        }
    }
    has_mac = g_has_bdaddr;
    if (has_mac) {
        memcpy(mac_copy, g_bdaddr, 6);
    }
    pthread_mutex_unlock(&g_shim_lock);

    /* Complete any pending OPPO MCU stack-state ping directly on bt_jni_thread
     * (where libbluetooth_jni's CallbackEnv JNIEnv* is attached and valid). */
    if (send_ping_reply && ping_state_cb) {
        ALOGI("Answered OPPO MCU stack-state ping on bt_jni_thread (state=%d)",
              ping_reply_state);
        ping_state_cb(ping_reply_state);
    }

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
                if (!g_bdname_committed_with_mac && !g_user_custom_name) {
                    need_override = 1;
                }
                pthread_mutex_unlock(&g_shim_lock);
            } else if (is_default_watch_mac_name(cur, cur_len)) {
                /* Persisted default watch name ("OPPO Watch X2 XXXX"). */
                pthread_mutex_lock(&g_shim_lock);
                if (g_bt_state_on) {
                    g_bdname_committed_on = 1;
                    if (has_mac) {
                        g_bdname_committed_with_mac = 1;
                    }
                }
                pthread_mutex_unlock(&g_shim_lock);
            } else {
                /* Persisted user custom name (e.g. "My Watch"): preserve across
                 * BT_STATE_ON and reboots so try_commit_watch_bdname() never clobbers it. */
                pthread_mutex_lock(&g_shim_lock);
                g_user_custom_name = 1;
                g_bdname_committed_on = 1;
                g_bdname_committed_with_mac = 1;
                pthread_mutex_unlock(&g_shim_lock);
            }
            break;
        }
    }

    if (!need_override || bdname_idx < 0) {
        orig_cb(status, num_properties, properties);
        if (newly_got_mac) {
            try_commit_watch_bdname("BDADDR_arrived");
        }
        return;
    }

    char name_buf[256];
    format_watch_bt_name(name_buf, sizeof(name_buf), has_mac, mac_copy);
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

    orig_cb(status, num_properties, out_props);
    try_commit_watch_bdname("adapter_properties_cb");

    if (out_props != stack_props) {
        free(out_props);
    }
}

static int shim_set_adapter_property(const gw_bt_property_t* property) {
    pthread_once(&g_load_once, load_aosp_backend_once);
    if (!g_orig_set_adapter_property) {
        return 1; /* BT_STATUS_FAIL */
    }
    if (!property) {
        return g_orig_set_adapter_property(property);
    }

    if (property->type == BT_PROPERTY_BDNAME) {
        const char* val = (const char*)property->val;
        int len = property->len;
        if (is_placeholder_bt_name(val, len)) {
            int has_mac = 0;
            uint8_t mac_copy[6];
            pthread_mutex_lock(&g_shim_lock);
            has_mac = g_has_bdaddr;
            if (has_mac) {
                memcpy(mac_copy, g_bdaddr, 6);
            }
            pthread_mutex_unlock(&g_shim_lock);

            char name_buf[256];
            format_watch_bt_name(name_buf, sizeof(name_buf), has_mac, mac_copy);
            gw_bt_property_t rewritten;
            rewritten.type = BT_PROPERTY_BDNAME;
            rewritten.len = (int)strlen(name_buf);
            rewritten.val = name_buf;
            int rc = g_orig_set_adapter_property(&rewritten);
            if (rc == 0) {
                pthread_mutex_lock(&g_shim_lock);
                if (g_bt_state_on) {
                    g_bdname_committed_on = 1;
                    if (has_mac) {
                        g_bdname_committed_with_mac = 1;
                    }
                }
                pthread_mutex_unlock(&g_shim_lock);
            }
            return rc;
        }
        int rc = g_orig_set_adapter_property(property);
        if (rc == 0) {
            pthread_mutex_lock(&g_shim_lock);
            /* External caller (framework/Settings) explicitly set a real BT name
             * (including literal "OPPO Watch X2"): respect it and stop overriding. */
            g_user_custom_name = 1;
            g_bdname_committed_on = 1;
            g_bdname_committed_with_mac = 1;
            pthread_mutex_unlock(&g_shim_lock);
        }
        return rc;
    }

    int rc = g_orig_set_adapter_property(property);
    /* Whenever framework sets SCAN_MODE etc. after enable, ensure watch BT name
     * is persisted to SCSC HCI + bt_config.conf if earlier attempts deferred. */
    if (rc == 0) {
        try_commit_watch_bdname("post_set_prop");
    }
    return rc;
}

/*
 * Intercept OPPO's BES2700 MCU health-check property queries:
 *   - type 20 (OPPO_BT_PROP_MCU_STACK_STATE): AdapterService.pingMcuBTStack()
 *     expects AdapterService.stateChangeCallback(5 = BTSTACK_STATE_ON) on
 *     bt_jni_thread; AOSP 11 libbluetoot0.so otherwise logs "Unknow prop type:20"
 *     and AdapterState kills com.android.bluetooth with SIGKILL after 30 s.
 *     Bouncing a read-only BT_PROPERTY_BDADDR query through AOSP Fluoride runs
 *     shim_adapter_properties_cb() directly on bt_jni_thread where JNI's
 *     CallbackEnv is attached and valid.
 *   - type 21 (OPPO_BT_PROP_TRIGGER_ASSERT): AdapterService.triggerNaiveAssert()
 *     is an MCU crash-dump trigger; safely return BT_STATUS_SUCCESS (0).
 */
static int shim_get_adapter_property(int type) {
    pthread_once(&g_load_once, load_aosp_backend_once);
    if (!g_orig_get_adapter_property) {
        return 1; /* BT_STATUS_FAIL */
    }
    if (type == OPPO_BT_PROP_TRIGGER_ASSERT) {
        ALOGI("get_adapter_property(21) ignored (no BES MCU assert)");
        return 0;
    }
    if (type == OPPO_BT_PROP_MCU_STACK_STATE) {
        pthread_mutex_lock(&g_shim_lock);
        g_pending_mcu_ping_reply++;
        pthread_mutex_unlock(&g_shim_lock);

        int rc = g_orig_get_adapter_property(BT_PROPERTY_BDADDR);
        if (rc != 0) {
            pthread_mutex_lock(&g_shim_lock);
            if (g_pending_mcu_ping_reply > 0) {
                g_pending_mcu_ping_reply--;
            }
            pthread_mutex_unlock(&g_shim_lock);
            ALOGI("MCU stack-state ping bounce deferred (rc=%d)", rc);
        }
        return rc;
    }
    return g_orig_get_adapter_property(type);
}

/*
 * Normalize OPPO HeyAccessory GATT descriptor permissions for AOSP 11 Fluoride:
 *   HeyAccessory's 0000afaf QuickPair/Discovery service registers its 0x2902
 *   CCCD with permissions=0x0100 (PERMISSION_WRITE_SIGNED_MITM only, no
 *   PERMISSION_WRITE_ENCRYPTED_MITM 0x0040), whereas its sibling 0000aa15 CCCD
 *   uses 0x0140. On AOSP 11 gatt_sr.cc, standard ATT_REQ_WRITE (0x12) to a
 *   0x0100-only descriptor returns GATT_WRITE_NOT_PERMIT (0x03) instead of
 *   GATT_INSUF_AUTHENTICATION (0x05), preventing HeyTap Health from initiating
 *   SMP pairing and causing immediate disconnect (reason=0x13) after MTU=517.
 */
static int shim_gatts_add_service(int server_if, gw_btgatt_db_vec_t* service) {
    bt_gatts_add_service_fn orig_fn = NULL;
    pthread_mutex_lock(&g_shim_lock);
    orig_fn = g_orig_gatts_add_service;
    pthread_mutex_unlock(&g_shim_lock);

    if (!orig_fn) {
        return 1; /* BT_STATUS_FAIL */
    }

    if (service && service->begin && service->end > service->begin) {
        uintptr_t diff_bytes = (uintptr_t)service->end - (uintptr_t)service->begin;
        if ((diff_bytes % sizeof(gw_btgatt_db_element_t)) == 0u) {
            size_t count = diff_bytes / sizeof(gw_btgatt_db_element_t);
            if (count <= 256u) {
                uint16_t svc_uuid16 = 0;
                int patched = 0;
                for (size_t i = 0; i < count; ++i) {
                    gw_btgatt_db_element_t* el = &service->begin[i];
                    if (i == 0 && el->type == 0u) {
                        svc_uuid16 = (uint16_t)(((uint16_t)el->uuid[2] << 8) | el->uuid[3]);
                    }
                    if (el->type == BTGATT_DB_DESCRIPTOR) {
                        uint16_t p = el->permissions;
                        const uint16_t std_write_bits =
                            GATT_PERM_WRITE | GATT_PERM_WRITE_ENCRYPTED | GATT_PERM_WRITE_ENC_MITM;
                        if ((p & GATT_PERM_WRITE_SIGNED_MITM) != 0u && (p & std_write_bits) == 0u) {
                            el->permissions = (uint16_t)(p | GATT_PERM_WRITE_ENC_MITM);
                            patched++;
                            ALOGI("Normalized GATT descriptor perm 0x%04x -> 0x%04x "
                                  "(server_if=%d, svc=0x%04x, id=%u)",
                                  (unsigned)p, (unsigned)el->permissions,
                                  server_if, (unsigned)svc_uuid16, (unsigned)el->id);
                        }
                    }
                }
                if (patched > 0) {
                    ALOGI("add_service(server_if=%d, svc=0x%04x, elems=%zu): patched %d descriptor(s)",
                          server_if, (unsigned)svc_uuid16, count, patched);
                }
            }
        }
    }
    return orig_fn(server_if, service);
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
    g_orig_get_adapter_property =
        (bt_get_adapter_property_fn)(uintptr_t)iface[BT_IFACE_SLOT_GET_ADAPTER_PROPERTY];
    g_orig_set_adapter_property =
        (bt_set_adapter_property_fn)(uintptr_t)iface[BT_IFACE_SLOT_SET_ADAPTER_PROPERTY];
    g_orig_get_profile_iface =
        (bt_get_profile_iface_fn)(uintptr_t)iface[BT_IFACE_SLOT_GET_PROFILE_IFACE];

    bluetoothInterface[BT_IFACE_SLOT_INIT] = (uint32_t)(uintptr_t)&shim_init;
    bluetoothInterface[BT_IFACE_SLOT_GET_ADAPTER_PROPERTY] =
        (uint32_t)(uintptr_t)&shim_get_adapter_property;
    bluetoothInterface[BT_IFACE_SLOT_SET_ADAPTER_PROPERTY] =
        (uint32_t)(uintptr_t)&shim_set_adapter_property;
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
    int has_state_hook = 0;
    pthread_mutex_lock(&g_shim_lock);
    memset(g_aosp_callbacks, 0, sizeof(g_aosp_callbacks));
    memcpy(g_aosp_callbacks, callbacks, copy_bytes);
    g_aosp_callbacks[0] = AOSP_BT_CB_WORDS * sizeof(uint32_t);
    g_orig_adapter_state_cb =
        (bt_adapter_state_changed_cb_fn)(uintptr_t)g_aosp_callbacks[BT_CB_SLOT_ADAPTER_STATE_CHANGED];
    if (g_orig_adapter_state_cb != NULL) {
        g_aosp_callbacks[BT_CB_SLOT_ADAPTER_STATE_CHANGED] =
            (uint32_t)(uintptr_t)&shim_adapter_state_changed_cb;
        has_state_hook = 1;
    }
    g_orig_adapter_properties_cb =
        (bt_adapter_properties_cb_fn)(uintptr_t)g_aosp_callbacks[BT_CB_SLOT_ADAPTER_PROPERTIES];
    if (g_orig_adapter_properties_cb != NULL) {
        g_aosp_callbacks[BT_CB_SLOT_ADAPTER_PROPERTIES] =
            (uint32_t)(uintptr_t)&shim_adapter_properties_cb;
        has_bdname_hook = 1;
    }
    g_bt_state_on = 0;
    g_bdname_committed_on = 0;
    g_bdname_committed_with_mac = 0;
    g_user_custom_name = 0;
    g_commit_in_progress = 0;
    g_pending_mcu_ping_reply = 0;
    pthread_mutex_unlock(&g_shim_lock);

    ALOGI("shim_init forwarding bt_callbacks_t (caller=%uB -> aosp=%uB, state_hook=%d, bdname_hook=%d)",
          caller_size, (unsigned)(AOSP_BT_CB_WORDS * sizeof(uint32_t)),
          has_state_hook, has_bdname_hook);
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
    } else if (strcmp(profile_id, "gatt") == 0) {
        const uint32_t* orig_gatt = (const uint32_t*)res;
        if (orig_gatt[0] == AOSP_GATT_IFACE_WORDS * sizeof(uint32_t)) {
            const uint32_t* orig_server =
                (const uint32_t*)(uintptr_t)orig_gatt[BT_GATT_IFACE_SLOT_SERVER];
            if (orig_server && orig_server[BT_GATTS_SLOT_ADD_SERVICE] != 0u) {
                pthread_mutex_lock(&g_shim_lock);
                if (!g_gatt_ready) {
                    memcpy(g_gatt_iface, orig_gatt, AOSP_GATT_IFACE_WORDS * sizeof(uint32_t));
                    memcpy(g_gatt_server_iface, orig_server,
                           AOSP_GATT_SERVER_WORDS * sizeof(uint32_t));
                    g_orig_gatts_add_service =
                        (bt_gatts_add_service_fn)(uintptr_t)orig_server[BT_GATTS_SLOT_ADD_SERVICE];
                    g_gatt_server_iface[BT_GATTS_SLOT_ADD_SERVICE] =
                        (uint32_t)(uintptr_t)&shim_gatts_add_service;
                    g_gatt_iface[BT_GATT_IFACE_SLOT_SERVER] =
                        (uint32_t)(uintptr_t)&g_gatt_server_iface[0];
                    g_gatt_ready = 1;
                }
                pthread_mutex_unlock(&g_shim_lock);
                return g_gatt_iface;
            }
        }
    }
    return res;
}
