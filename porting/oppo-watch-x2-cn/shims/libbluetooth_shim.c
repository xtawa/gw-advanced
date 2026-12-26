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
#include <errno.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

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
#define AOSP_GATT_CB_MIN_WORDS      3u
#define GW_MAX_GATT_CB_WORDS        8u
#define AOSP_GATT_SERVER_CB_WORDS   16u

#define BT_IFACE_SLOT_INIT                  1u
#define BT_IFACE_SLOT_GET_ADAPTER_PROPERTY  6u
#define BT_IFACE_SLOT_SET_ADAPTER_PROPERTY  7u
#define BT_IFACE_SLOT_GET_PROFILE_IFACE     22u
#define BT_IFACE_SLOT_UART_LOOPBACK_TEST    36u
#define BT_IFACE_SLOT_I2S_LOOPBACK_TEST     37u

#define BT_GATT_IFACE_SLOT_INIT             1u
#define BT_GATT_IFACE_SLOT_CLEANUP          2u
#define BT_GATT_IFACE_SLOT_SERVER           4u

#define BT_GATTS_SLOT_UNREGISTER_SERVER     1u
#define BT_GATTS_SLOT_DISCONNECT            3u
#define BT_GATTS_SLOT_ADD_SERVICE           4u
#define BT_GATTS_SLOT_STOP_SERVICE          5u
#define BT_GATTS_SLOT_DELETE_SERVICE        6u
#define BT_GATTS_SLOT_SEND_INDICATION       7u
#define BT_GATTS_SLOT_SEND_RESPONSE         8u

#define BT_GATTS_CB_SLOT_CONNECTION         1u
#define BT_GATTS_CB_SLOT_SERVICE_ADDED      2u
#define BT_GATTS_CB_SLOT_SERVICE_STOPPED    3u
#define BT_GATTS_CB_SLOT_SERVICE_DELETED    4u
#define BT_GATTS_CB_SLOT_REQ_READ_CHAR      5u
#define BT_GATTS_CB_SLOT_REQ_READ_DESC      6u
#define BT_GATTS_CB_SLOT_REQ_WRITE_CHAR     7u
#define BT_GATTS_CB_SLOT_REQ_WRITE_DESC     8u
#define BT_GATTS_CB_SLOT_RSP_CONFIRM        10u
#define BT_GATTS_CB_SLOT_INDICATION_SENT    11u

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

#define BTGATT_DB_PRIMARY_SERVICE           0u
#define BTGATT_DB_CHARACTERISTIC            3u
#define BTGATT_DB_DESCRIPTOR                4u
#define GATT_PERM_WRITE                     0x0010u
#define GATT_PERM_WRITE_ENCRYPTED           0x0020u
#define GATT_PERM_WRITE_ENC_MITM            0x0040u
#define GATT_PERM_WRITE_SIGNED_MITM         0x0100u

#define GW_BB15_ELEM_COUNT                  5u
#define GW_MAX_BB15_CONNS                   16u
#define GW_MAX_BB15_TRANS                   32u
#define GW_MAX_GATTS_IND_QUEUE              32u
#define GW_MAX_DM_WM_WORKERS                8
#define GW_OAF_DM_CMD_WORK_MODE             0x23u
#define GW_OAF_DM_WORK_MODE_SMART           1u
#define GW_MAX_BB15_SESSIONS                8u
#define GW_MAX_BB15_PROFILE_LEN             64u
#define GW_MAX_BB15_CAPEX_BODY              384u
#define GW_OAF_SC_REJECT_STATUS             0x04u
#define GW_OAF_DM_BRIDGE_SOCK_NAME          "gw_oww251_oaf_dm_bridge"
#define GW_DCC_EVENTS_SOCK_NAME             "gw_oww251_dcc_events"
#define GW_OAF_DM_BRIDGE_MAX_PAYLOAD        460u
#define GW_OAF_BRIDGE_CHAN_DM               0u
#define GW_OAF_BRIDGE_CHAN_HEALTH           1u
#define GW_OAF_BRIDGE_CHAN_SPORTS           2u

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
_Static_assert(__builtin_offsetof(gw_btgatt_db_element_t, attribute_handle) == 0x18, "attr_handle offset");
_Static_assert(__builtin_offsetof(gw_btgatt_db_element_t, properties) == 0x1e, "properties offset");
_Static_assert(__builtin_offsetof(gw_btgatt_db_element_t, permissions) == 0x20, "permissions offset");

/* Exact AOSP 11 ARM32 btgatt_response_t (608 B, verified against btif_to_bta_response). */
typedef struct {
    uint8_t  value[600];
    uint16_t handle;
    uint16_t offset;
    uint16_t len;
    uint8_t  auth_req;
    uint8_t  _pad;
} gw_btgatt_response_t;

_Static_assert(sizeof(gw_btgatt_response_t) == 608, "btgatt_response_t size must be 608");
_Static_assert(__builtin_offsetof(gw_btgatt_response_t, handle) == 600, "response handle offset");

/* libc++ std::vector<btgatt_db_element_t> layout passed by hidden pointer in r1 (ARM32 AAPCS). */
typedef struct {
    gw_btgatt_db_element_t* begin;
    gw_btgatt_db_element_t* end;
    gw_btgatt_db_element_t* end_cap;
} gw_btgatt_db_vec_t;

/* libc++ std::vector<uint8_t> layout (moved by btif_gatts_send_indication & req_write_cb). */
typedef struct {
    uint8_t* begin;
    uint8_t* end;
    uint8_t* end_cap;
} gw_byte_vec_t;

typedef int (*bt_init_fn)(void* callbacks, uintptr_t a1, uintptr_t a2,
                          uintptr_t a3, uintptr_t a4, uintptr_t a5);
typedef int (*bt_get_adapter_property_fn)(int type);
typedef int (*bt_set_adapter_property_fn)(const gw_bt_property_t* property);
typedef const void* (*bt_get_profile_iface_fn)(const char* profile_id);
typedef int (*bt_gatt_init_fn)(const void* callbacks);
typedef void (*bt_gatt_cleanup_fn)(void);
typedef int (*bt_gatts_unregister_server_fn)(int server_if);
typedef int (*bt_gatts_disconnect_fn)(int server_if, const void* bda, int conn_id);
typedef int (*bt_gatts_add_service_fn)(int server_if, gw_btgatt_db_vec_t* service);
typedef int (*bt_gatts_stop_service_fn)(int server_if, int service_handle);
typedef int (*bt_gatts_delete_service_fn)(int server_if, int service_handle);
typedef int (*bt_gatts_send_indication_fn)(int server_if, int attribute_handle,
                                           int conn_id, int confirm, void* value_vec);
typedef int (*bt_gatts_send_response_fn)(int conn_id, int trans_id, int status,
                                         const gw_btgatt_response_t* response);

typedef void (*bt_gatts_connection_cb_fn)(int conn_id, int server_if, int connected,
                                          const void* bda);
typedef void (*bt_gatts_service_added_cb_fn)(int status, int server_if,
                                             gw_btgatt_db_vec_t* service);
typedef void (*bt_gatts_service_hdl_cb_fn)(int status, int server_if, int srvc_handle);
typedef void (*bt_gatts_req_read_cb_fn)(int conn_id, int trans_id, const void* bda,
                                        int attr_handle, int offset, int is_long);
typedef void (*bt_gatts_req_write_cb_fn)(int conn_id, int trans_id, const void* bda,
                                         int attr_handle, int offset, int need_rsp,
                                         int is_prep, void* value_vec);
typedef void (*bt_gatts_rsp_confirm_cb_fn)(int status, int handle);
typedef void (*bt_gatts_indication_sent_cb_fn)(int conn_id, int status);

typedef void (*bt_adapter_state_changed_cb_fn)(int state);
typedef void (*bt_adapter_properties_cb_fn)(int status, int num_properties,
                                            gw_bt_property_t* properties);
typedef void* (*cpp_operator_new_fn)(size_t sz);

static pthread_once_t g_load_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t g_shim_lock = PTHREAD_MUTEX_INITIALIZER;
/* Serializes orig send_indication submission with FIFO queue tracking (lock order: ind_call -> shim). */
static pthread_mutex_t g_gatts_ind_call_lock = PTHREAD_MUTEX_INITIALIZER;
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
static uint64_t g_mcu_ping_seq = 0;

static uint32_t g_hf_client_iface[OPPO_HF_CLI_WORDS];
static int g_hf_client_ready = 0;

static uint32_t g_gatt_iface[AOSP_GATT_IFACE_WORDS];
static uint32_t g_gatt_server_iface[AOSP_GATT_SERVER_WORDS];
static bt_gatt_init_fn g_orig_gatt_init = NULL;
static bt_gatt_cleanup_fn g_orig_gatt_cleanup = NULL;
static bt_gatts_unregister_server_fn g_orig_gatts_unregister_server = NULL;
static bt_gatts_disconnect_fn g_orig_gatts_disconnect = NULL;
static bt_gatts_add_service_fn g_orig_gatts_add_service = NULL;
static bt_gatts_stop_service_fn g_orig_gatts_stop_service = NULL;
static bt_gatts_delete_service_fn g_orig_gatts_delete_service = NULL;
static bt_gatts_send_indication_fn g_orig_gatts_send_indication = NULL;
static bt_gatts_send_response_fn g_orig_gatts_send_response = NULL;
static int g_gatt_ready = 0;

static uint32_t g_shim_gatt_cb[GW_MAX_GATT_CB_WORDS];
static uint32_t g_shim_gatts_cb[AOSP_GATT_SERVER_CB_WORDS];
static uint32_t g_orig_gatts_cb[AOSP_GATT_SERVER_CB_WORDS];
static int g_orig_gatts_cb_valid = 0;

/*
 * Shadow 0000bb15 GATT service bridge (replaces BES2700 MCU oppo_ble_app_dtp.cpp):
 *   Canonical slot indices: [0]=svc, [1]=notify_char(16), [2]=cccd(2902),
 *                           [3]=extra_desc(18), [4]=write_char(17).
 */
static int g_aa15_server_if = -1;
static uint16_t g_aa15_handles[GW_BB15_ELEM_COUNT];
static uint16_t g_bb15_handles[GW_BB15_ELEM_COUNT];
static uint16_t g_bb15_shadow_deleting_hdl = 0;
static int g_bb15_shadow_pending = 0;
static int g_bb15_shadow_cancel_on_add = 0;
static int g_bb15_shadow_ready = 0;
static struct {
    int in_use;
    int conn_id;
} g_bb15_conns[GW_MAX_BB15_CONNS];
static unsigned g_bb15_conn_cursor = 0;
static struct {
    int in_use;
    int conn_id;
} g_bb15_handed_off_conns[GW_MAX_BB15_CONNS];
static unsigned g_bb15_handed_off_cursor = 0;
static struct {
    int in_use;
    uint8_t bda[6];
} g_bb15_bdas[GW_MAX_BB15_CONNS];
static unsigned g_bb15_bda_cursor = 0;
static struct {
    int in_use;
    int conn_id;
    int trans_id;
    uint16_t orig_bb_handle;
} g_bb15_trans[GW_MAX_BB15_TRANS];
static unsigned g_bb15_trans_cursor = 0;

/*
 * Seamless 0000bb15 -> 0000aa15 handoff state (v0.2.18):
 *   After receiving DM_WORK_MODE(35) = 1 (Smart/AP mode) on 0000bb15, iOS
 *   immediately subscribes to real 0000aa15 CCCD (handle 54) without closing
 *   0000bb15 first. Injecting a synthetic 0000 unsubscribe into HeyAccessory
 *   and swallowing its serverDisconnect() resets HeyAccessory back to
 *   Discovery in ~67 ms so real 0000aa15 OAF (including wear:oobe) starts cleanly.
 */
static int g_aa15_handoff_in_progress = 0;
static int g_aa15_handoff_disc_seen = 0;
static int g_aa15_handoff_conn_id = -1;
static int g_aa15_handoff_synth_tid = 0;

/*
 * BES2700 MCU wear:devicemanager commandId=35 (DM_WORK_MODE) OAF reply state.
 * Stock AP HeyDeviceCompanion rejects cmd=35 (handled on BES2700 m55c0.bin
 * 0x1040d19e); iOS HeyTap Health waits 15 s for work_mode=1 before dropping BLE.
 */
static uint16_t g_dm_session_id = 0;
static int g_dm_session_conn_id = -1;
static uint32_t g_dm_wm_resp_seq = 0;
static uint32_t g_bb15_conn_gen = 0;
static int g_dm_wm_active_workers = 0;

/*
 * Active 0000bb15 OAF sessions & single-record Capex response cache (v0.2.23):
 *   When iOS transitions from 0000bb15 (MCU OAF) to 0000aa15 (AP OAF), leaving
 *   0000bb15's wear:devicemanager session open causes iOS to send commandId=7
 *   (SystemInfoMessageHandler) over 0000bb15 instead of opening wear:devicemanager
 *   on 0000aa15, stalling OOBE ResultPairActivity until its 30 s timeout.
 *   We filter 0000bb15 Capex queries to wear:devicemanager only, terminate all
 *   open 0000bb15 sessions + send Capex UNINSTALL on 0000bb15 at handoff, and
 *   explicitly reject any residual post-handoff 0000bb15 SC requests.
 */
typedef struct {
    int in_use;
    int conn_id;
    uint16_t remote_agent_id; /* peer (phone) agentId */
    uint16_t local_agent_id;  /* local (watch) agentId */
    char profile[GW_MAX_BB15_PROFILE_LEN];
} gw_bb15_oaf_session_t;

static gw_bb15_oaf_session_t g_bb15_sessions[GW_MAX_BB15_SESSIONS];
static int g_bb15_capex_rsp_conn_id = -1;
static size_t g_bb15_capex_rsp_len = 0;
static uint8_t g_bb15_capex_rsp_body[GW_MAX_BB15_CAPEX_BODY];

/*
 * Active 0000aa15 OAF sessions & MCU->OAF multi-channel bridge (v0.2.24 / v0.2.25):
 *   - Channel 0 (wear:devicemanager): 1034/1038/1040/1054 -> cmd 5/7/8/73/15
 *   - Channel 1 (wear:health):        9907 -> cmd 135 (HeyHealthService Lk4/e;.b)
 *   - Channel 2 (wear:sports):        10007/10011/10000 -> cmd 12/14/44
 *   Plus dynamic ANCS link state (g_aa15_ancs_conn_id) pushed over abstract
 *   SOCK_DGRAM @gw_oww251_dcc_events -> dccservice_stub (7216 {0x08, 0x01/0x00})
 *   so HeyLauncher/HeySystemUI/HeyThemeStore see connectState=1 on iOS.
 */
static uint16_t g_aa15_dm_session_id = 0;
static int g_aa15_dm_conn_id = -1;
static uint16_t g_aa15_health_session_id = 0;
static int g_aa15_health_conn_id = -1;
static uint16_t g_aa15_sports_session_id = 0;
static int g_aa15_sports_conn_id = -1;
static int g_aa15_ancs_conn_id = -1;
static int g_dm_bridge_started = 0;

static struct {
    int conn_id;
    int is_synth;
} g_gatts_ind_q[GW_MAX_GATTS_IND_QUEUE];
static unsigned g_gatts_ind_q_head = 0;
static unsigned g_gatts_ind_q_count = 0;

static void load_aosp_backend_once(void);
static void reset_bb15_shadow_locked(void);
static void notify_dcc_ancs_state(int connected);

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
    int notify_ancs_off = 0;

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
        if (g_aa15_ancs_conn_id >= 0) {
            notify_ancs_off = 1;
        }
        reset_bb15_shadow_locked();
    }
    pthread_mutex_unlock(&g_shim_lock);

    if (notify_ancs_off) {
        notify_dcc_ancs_state(0);
    }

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
    int has_bdaddr_prop = 0;
    int has_mac = 0;
    int newly_got_mac = 0;
    uint8_t mac_copy[6];

    pthread_mutex_lock(&g_shim_lock);
    orig_cb = g_orig_adapter_properties_cb;
    if (properties && num_properties > 0) {
        for (int i = 0; i < num_properties; ++i) {
            if (properties[i].type == BT_PROPERTY_BDADDR) {
                has_bdaddr_prop = 1;
                if (properties[i].len == 6 && properties[i].val != NULL) {
                    if (!g_has_bdaddr || memcmp(g_bdaddr, properties[i].val, 6) != 0) {
                        memcpy(g_bdaddr, properties[i].val, 6);
                        g_has_bdaddr = 1;
                        newly_got_mac = 1;
                    }
                }
            }
        }
    }
    if (has_bdaddr_prop && g_pending_mcu_ping_reply > 0 && g_orig_adapter_state_cb != NULL) {
        g_pending_mcu_ping_reply = 0;
        ping_state_cb = g_orig_adapter_state_cb;
        ping_reply_state = g_bt_state_on ? BT_STATE_OPPO_STACK_ON : BT_STATE_OPPO_STACK_OFF;
        send_ping_reply = 1;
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
        if (!g_bt_state_on) {
            pthread_mutex_unlock(&g_shim_lock);
            ALOGI("MCU stack-state ping skipped while BT_STATE_OFF");
            return 2; /* BT_STATUS_NOT_READY */
        }
        if (g_pending_mcu_ping_reply > 0) {
            pthread_mutex_unlock(&g_shim_lock);
            return 0; /* Coalesce with in-flight BDADDR bounce */
        }
        uint64_t my_seq = ++g_mcu_ping_seq;
        g_pending_mcu_ping_reply = 1;
        pthread_mutex_unlock(&g_shim_lock);

        int rc = g_orig_get_adapter_property(BT_PROPERTY_BDADDR);
        if (rc != 0) {
            pthread_mutex_lock(&g_shim_lock);
            if (g_mcu_ping_seq == my_seq) {
                g_pending_mcu_ping_reply = 0;
            }
            pthread_mutex_unlock(&g_shim_lock);
            ALOGI("MCU stack-state ping bounce deferred (rc=%d)", rc);
        }
        return rc;
    }
    return g_orig_get_adapter_property(type);
}

/* ============================================================================
 * Shadow 0000bb15 GATT Service Bridge (replaces BES2700 MCU oppo_ble_app_dtp)
 *
 * On stock OPPO Watch X2, HeyAccessory advertises Service UUID 0000bb15 in BLE
 * advertising while Android only registers 0000afaf (serverIf=4) and 0000aa15
 * (serverIf=5); the 0000bb15 GATT service is served by the BES2700 MCU
 * (m55c1.bin oppo_ble_dtp_server_add_services). Without 0000bb15 in the GATT
 * database, HeyTap Health connects, runs discoverServices(), does not find
 * 0000bb15, and disconnects 240 ms later (reason=0x13) before any write or SMP
 * pairing.
 *
 * When HeyAccessory registers 0000aa15, this bridge captures its 5 ATT handles
 * by UUID and transparently spawns a shadow 0000bb15 service on the same
 * server_if with exact BES2700 MCU UUIDs/properties/permissions, swallowing
 * shadow lifecycle callbacks and bidirectionally remapping ATT handles across
 * read/write/response/indication/confirmation paths.
 * ============================================================================ */

typedef void (*cpp_operator_delete_fn)(void* p);

static const uint8_t kBtBaseUuidTail[12] = {
    0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, 0x80, 0x5f, 0x9b, 0x34, 0xfb
};

static uint16_t uuid16_from_bt_base(const uint8_t uuid[16]) {
    if (uuid[0] != 0x00u || uuid[1] != 0x00u) {
        return 0u;
    }
    if (memcmp(uuid + 4, kBtBaseUuidTail, sizeof(kBtBaseUuidTail)) != 0) {
        return 0u;
    }
    return (uint16_t)(((uint16_t)uuid[2] << 8) | uuid[3]);
}

static void fill_bt_base_uuid16(uint8_t out[16], uint16_t uuid16) {
    out[0] = 0x00u;
    out[1] = 0x00u;
    out[2] = (uint8_t)(uuid16 >> 8);
    out[3] = (uint8_t)(uuid16 & 0xffu);
    memcpy(out + 4, kBtBaseUuidTail, sizeof(kBtBaseUuidTail));
}

static void gatts_ind_q_clear_locked(void) {
    g_gatts_ind_q_head = 0u;
    g_gatts_ind_q_count = 0u;
}

static void gatts_ind_q_push_locked(int conn_id, int is_synth) {
    if (g_gatts_ind_q_count >= GW_MAX_GATTS_IND_QUEUE) {
        g_gatts_ind_q_head = (g_gatts_ind_q_head + 1u) % GW_MAX_GATTS_IND_QUEUE;
        g_gatts_ind_q_count--;
    }
    unsigned idx = (g_gatts_ind_q_head + g_gatts_ind_q_count) % GW_MAX_GATTS_IND_QUEUE;
    g_gatts_ind_q[idx].conn_id = conn_id;
    g_gatts_ind_q[idx].is_synth = is_synth;
    g_gatts_ind_q_count++;
}

static int gatts_ind_q_pop_conn_locked(int conn_id, int* out_is_synth) {
    for (unsigned i = 0; i < g_gatts_ind_q_count; ++i) {
        unsigned idx = (g_gatts_ind_q_head + i) % GW_MAX_GATTS_IND_QUEUE;
        if (g_gatts_ind_q[idx].conn_id == conn_id) {
            if (out_is_synth) {
                *out_is_synth = g_gatts_ind_q[idx].is_synth;
            }
            for (unsigned j = i; j + 1u < g_gatts_ind_q_count; ++j) {
                unsigned dst = (g_gatts_ind_q_head + j) % GW_MAX_GATTS_IND_QUEUE;
                unsigned src = (g_gatts_ind_q_head + j + 1u) % GW_MAX_GATTS_IND_QUEUE;
                g_gatts_ind_q[dst] = g_gatts_ind_q[src];
            }
            g_gatts_ind_q_count--;
            return 1;
        }
    }
    return 0;
}

static void gatts_ind_q_remove_last_locked(int conn_id, int is_synth) {
    for (unsigned i = g_gatts_ind_q_count; i > 0u; --i) {
        unsigned pos = i - 1u;
        unsigned idx = (g_gatts_ind_q_head + pos) % GW_MAX_GATTS_IND_QUEUE;
        if (g_gatts_ind_q[idx].conn_id == conn_id && g_gatts_ind_q[idx].is_synth == is_synth) {
            for (unsigned j = pos; j + 1u < g_gatts_ind_q_count; ++j) {
                unsigned dst = (g_gatts_ind_q_head + j) % GW_MAX_GATTS_IND_QUEUE;
                unsigned src = (g_gatts_ind_q_head + j + 1u) % GW_MAX_GATTS_IND_QUEUE;
                g_gatts_ind_q[dst] = g_gatts_ind_q[src];
            }
            g_gatts_ind_q_count--;
            return;
        }
    }
}

static void gatts_ind_q_purge_conn_locked(int conn_id) {
    unsigned dst_off = 0u;
    for (unsigned i = 0; i < g_gatts_ind_q_count; ++i) {
        unsigned src = (g_gatts_ind_q_head + i) % GW_MAX_GATTS_IND_QUEUE;
        if (g_gatts_ind_q[src].conn_id != conn_id) {
            unsigned dst = (g_gatts_ind_q_head + dst_off) % GW_MAX_GATTS_IND_QUEUE;
            g_gatts_ind_q[dst] = g_gatts_ind_q[src];
            dst_off++;
        }
    }
    g_gatts_ind_q_count = dst_off;
}

static int gatts_ind_q_has_conn_locked(int conn_id) {
    for (unsigned i = 0; i < g_gatts_ind_q_count; ++i) {
        unsigned idx = (g_gatts_ind_q_head + i) % GW_MAX_GATTS_IND_QUEUE;
        if (g_gatts_ind_q[idx].conn_id == conn_id) {
            return 1;
        }
    }
    return 0;
}

static uint16_t oaf_crc16_arc(const uint8_t* data, size_t len) {
    uint16_t crc = 0u;
    for (size_t i = 0; i < len; ++i) {
        crc ^= (uint16_t)data[i];
        for (int b = 0; b < 8; ++b) {
            if (crc & 1u) {
                crc = (uint16_t)((crc >> 1) ^ 0xA001u);
            } else {
                crc = (uint16_t)(crc >> 1);
            }
        }
    }
    return crc;
}

static uint16_t read_be16(const uint8_t* p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static void write_be16(uint8_t* p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xffu);
}

static int parse_pb_varint64(const uint8_t* buf, size_t len, size_t* pos, uint64_t* out) {
    uint64_t val = 0u;
    unsigned shift = 0u;
    while (*pos < len && shift < 64u) {
        uint8_t b = buf[(*pos)++];
        val |= (uint64_t)(b & 0x7fu) << shift;
        if ((b & 0x80u) == 0u) {
            *out = val;
            return 1;
        }
        shift += 7u;
    }
    return 0;
}

static int parse_pb_uint32_field2(const uint8_t* buf, size_t len, uint32_t* out_f2) {
    *out_f2 = 0u;
    size_t pos = 0u;
    while (pos < len) {
        uint64_t tag = 0u;
        if (!parse_pb_varint64(buf, len, &pos, &tag)) {
            return 0;
        }
        uint32_t fnum = (uint32_t)(tag >> 3);
        uint32_t wtype = (uint32_t)(tag & 7u);
        if (fnum == 0u) {
            return 0;
        }
        if (wtype == 0u) {
            uint64_t val = 0u;
            if (!parse_pb_varint64(buf, len, &pos, &val)) {
                return 0;
            }
            if (fnum == 2u) {
                *out_f2 = (uint32_t)val;
            }
        } else if (wtype == 1u) {
            if (len - pos < 8u) {
                return 0;
            }
            pos += 8u;
        } else if (wtype == 2u) {
            uint64_t slen = 0u;
            if (!parse_pb_varint64(buf, len, &pos, &slen) || slen > (uint64_t)(len - pos)) {
                return 0;
            }
            pos += (size_t)slen;
        } else if (wtype == 5u) {
            if (len - pos < 4u) {
                return 0;
            }
            pos += 4u;
        } else {
            return 0;
        }
    }
    return 1;
}

static size_t encode_pb_varint32(uint8_t* out, uint32_t v) {
    size_t n = 0u;
    while (v >= 0x80u) {
        out[n++] = (uint8_t)((v & 0x7fu) | 0x80u);
        v >>= 7;
    }
    out[n++] = (uint8_t)v;
    return n;
}

static size_t oaf_wrap_frame(uint8_t* out, const uint8_t* body, size_t body_len) {
    write_be16(out + 0, (uint16_t)body_len);
    write_be16(out + 2, oaf_crc16_arc(out, 2u));
    memcpy(out + 4, body, body_len);
    write_be16(out + 4 + body_len, oaf_crc16_arc(body, body_len));
    return body_len + 6u;
}

static size_t build_dm_work_mode_reply(uint8_t out[32], uint16_t session_id,
                                       uint32_t req_f2, uint32_t resp_seq) {
    uint8_t body[24];
    size_t pos = 0u;
    write_be16(body + pos, (uint16_t)(session_id << 2));
    pos += 2u;
    body[pos++] = 0x00u; /* OAF app-layer data sub-header */
    body[pos++] = (uint8_t)GW_OAF_DM_CMD_WORK_MODE;
    /* nanopb 0.4 DM_WORK_MODE reply (OWW251_m55c0.bin 0x1040d19e / 0x1077d698): */
    body[pos++] = 0x08u; /* field 1 (work_mode): 1 = Smart/AP mode */
    body[pos++] = (uint8_t)GW_OAF_DM_WORK_MODE_SMART;
    body[pos++] = 0x10u; /* field 2 (req_seq): echoed from incoming request */
    pos += encode_pb_varint32(body + pos, req_f2);
    body[pos++] = 0x18u; /* field 3 (resp_seq): incrementing reply counter */
    pos += encode_pb_varint32(body + pos, resp_seq);
    return oaf_wrap_frame(out, body, pos);
}

static void clear_bb15_oaf_state_locked(int conn_id) {
    for (unsigned i = 0; i < GW_MAX_BB15_SESSIONS; ++i) {
        if (g_bb15_sessions[i].in_use && (conn_id < 0 || g_bb15_sessions[i].conn_id == conn_id)) {
            memset(&g_bb15_sessions[i], 0, sizeof(g_bb15_sessions[i]));
        }
    }
    if (conn_id < 0 || g_bb15_capex_rsp_conn_id == conn_id) {
        g_bb15_capex_rsp_conn_id = -1;
        g_bb15_capex_rsp_len = 0;
    }
}

static void record_bb15_oaf_session_locked(int conn_id, uint16_t remote_id, uint16_t local_id,
                                           const char* prof, size_t plen) {
    if (!prof || plen == 0u || plen >= GW_MAX_BB15_PROFILE_LEN) {
        return;
    }
    int free_slot = -1;
    for (unsigned i = 0; i < GW_MAX_BB15_SESSIONS; ++i) {
        if (g_bb15_sessions[i].in_use &&
            g_bb15_sessions[i].conn_id == conn_id &&
            strlen(g_bb15_sessions[i].profile) == plen &&
            memcmp(g_bb15_sessions[i].profile, prof, plen) == 0) {
            g_bb15_sessions[i].remote_agent_id = remote_id;
            g_bb15_sessions[i].local_agent_id = local_id;
            return;
        }
        if (!g_bb15_sessions[i].in_use && free_slot < 0) {
            free_slot = (int)i;
        }
    }
    if (free_slot < 0) {
        free_slot = (int)(GW_MAX_BB15_SESSIONS - 1u);
    }
    gw_bb15_oaf_session_t* s = &g_bb15_sessions[free_slot];
    memset(s, 0, sizeof(*s));
    s->in_use = 1;
    s->conn_id = conn_id;
    s->remote_agent_id = remote_id;
    s->local_agent_id = local_id;
    memcpy(s->profile, prof, plen);
    s->profile[plen] = '\0';
}

/*
 * Build OAF session-1 ServiceTerminationRequest (HeyAccessory Lg2/f.e):
 *   [0x00, 0x04] (sessionId=1) | 0x03 (ST req) | be16(remoteAgentId) |
 *   be16(localAgentId) | "<profileId>;"
 */
static size_t build_oaf_service_termination_req(uint8_t out[128], uint16_t remote_id,
                                                uint16_t local_id, const char* prof) {
    if (!prof) {
        return 0u;
    }
    size_t plen = strlen(prof);
    if (plen == 0u || plen >= GW_MAX_BB15_PROFILE_LEN) {
        return 0u;
    }
    uint8_t body[96];
    size_t pos = 0u;
    body[pos++] = 0x00u;
    body[pos++] = 0x04u;
    body[pos++] = 0x03u; /* messageType = 3 (ServiceTerminationRequest) */
    write_be16(body + pos, remote_id);
    pos += 2u;
    write_be16(body + pos, local_id);
    pos += 2u;
    memcpy(body + pos, prof, plen);
    pos += plen;
    body[pos++] = (uint8_t)';';
    return oaf_wrap_frame(out, body, pos);
}

/*
 * Build OAF session-1 ServiceConnectionResponse rejection (HeyAccessory Lg2/f.d):
 *   [0x00, 0x04] (sessionId=1) | 0x02 (SC rsp) | be16(remoteAgentId) |
 *   be16(localAgentId) | "<profileId>;" | statusCode (non-zero) | nSessions(0)
 */
static size_t build_oaf_sc_reject_rsp(uint8_t out[128], uint16_t remote_id,
                                      uint16_t local_id, const char* prof) {
    if (!prof) {
        return 0u;
    }
    size_t plen = strlen(prof);
    if (plen == 0u || plen >= GW_MAX_BB15_PROFILE_LEN) {
        return 0u;
    }
    uint8_t body[96];
    size_t pos = 0u;
    body[pos++] = 0x00u;
    body[pos++] = 0x04u;
    body[pos++] = 0x02u; /* messageType = 2 (ServiceConnectionResponse) */
    write_be16(body + pos, remote_id);
    pos += 2u;
    write_be16(body + pos, local_id);
    pos += 2u;
    memcpy(body + pos, prof, plen);
    pos += plen;
    body[pos++] = (uint8_t)';';
    body[pos++] = (uint8_t)GW_OAF_SC_REJECT_STATUS;
    body[pos++] = 0x00u;
    body[pos++] = 0x00u; /* nSessions = 0 */
    return oaf_wrap_frame(out, body, pos);
}

/*
 * Build OAF session-2 Capex Incremental Update UNINSTALL (HeyAccessory Lb2/e.d + La2/h.M):
 * Transforms a captured 1-record Capex Response (0x0008, msgType=2) into an
 * Incremental Update (0x0008, msgType=3, checksum=0, nRecords=1, updateType=0x00 UNINSTALL)
 * preserving the exact AleInfo bytes so iOS removes wear:devicemanager from 0000bb15.
 */
static size_t build_oaf_capex_uninstall_from_rsp(uint8_t out[GW_MAX_BB15_CAPEX_BODY + 16u],
                                                 const uint8_t* rsp_body, size_t rsp_len) {
    if (!rsp_body || rsp_len < 12u || rsp_len > GW_MAX_BB15_CAPEX_BODY) {
        return 0u;
    }
    if (rsp_body[0] != 0x00u || rsp_body[1] != 0x08u || rsp_body[2] != 0x02u) {
        return 0u;
    }
    uint8_t qtype = rsp_body[3];
    size_t nrec_off = (qtype == 2u || qtype == 3u) ? 8u : 4u;
    if (rsp_len <= nrec_off + 2u || read_be16(rsp_body + nrec_off) != 1u) {
        return 0u;
    }
    uint8_t body[GW_MAX_BB15_CAPEX_BODY + 8u];
    body[0] = 0x00u;
    body[1] = 0x08u; /* sessionId = 2 (Capex), unfragmented */
    body[2] = 0x03u; /* mMessageType = 3 (incremental_update) */
    body[3] = qtype;
    if (nrec_off == 8u) {
        memset(body + 4, 0, 4u); /* mChecksum = 0 (no services remain on 0000bb15) */
    }
    write_be16(body + nrec_off, 1u);
    body[nrec_off + 2u] = 0x00u; /* updateType = 0 (UNINSTALL in La2/h.M) */
    size_t ale_len = rsp_len - (nrec_off + 2u);
    memcpy(body + nrec_off + 3u, rsp_body + nrec_off + 2u, ale_len);
    return oaf_wrap_frame(out, body, nrec_off + 3u + ale_len);
}

static int find_subbytes(const uint8_t* hay, size_t hlen, const uint8_t* needle, size_t nlen) {
    if (!hay || !needle || nlen == 0u || hlen < nlen) {
        return 0;
    }
    for (size_t i = 0; i + nlen <= hlen; ++i) {
        if (hay[i] == needle[0] && memcmp(hay + i, needle, nlen) == 0) {
            return 1;
        }
    }
    return 0;
}

/*
 * Filter incoming pre-handoff 0000bb15 Capex Query (sessionId=2, msgType=1) to
 * query ONLY "wear:devicemanager;" so HeyAccessory returns a compact single-packet
 * 1-service Capex Response on 0000bb15 and never advertises the other 17 AP services
 * (wear:oobe, wear:health.ftsport_record2, wear:watchappservice, wear:breeno, etc.)
 * on 0000bb15.
 */
static int maybe_filter_bb15_capex_query(const gw_byte_vec_t* vec, uint8_t out_buf[64],
                                         size_t* out_len, uint8_t* out_orig_nrec) {
    if (!vec || !vec->begin || vec->end <= vec->begin) {
        return 0;
    }
    size_t total = (size_t)(vec->end - vec->begin);
    if (total < 12u || total > 600u) {
        return 0;
    }
    const uint8_t* buf = vec->begin;
    uint16_t frame_len = read_be16(buf);
    if (frame_len < 6u || total != (size_t)frame_len + 6u) {
        return 0;
    }
    if (oaf_crc16_arc(buf, 2u) != read_be16(buf + 2)) {
        return 0;
    }
    const uint8_t* body = buf + 4;
    if (body[0] != 0x00u || body[1] != 0x08u || body[2] != 0x01u) {
        return 0;
    }
    if (oaf_crc16_arc(body, frame_len) != read_be16(buf + 4 + frame_len)) {
        return 0;
    }
    uint8_t qtype = body[3];
    size_t nrec_off = (qtype == 2u || qtype == 3u) ? 8u : 4u;
    if (frame_len <= nrec_off + 1u || body[nrec_off] <= 1u) {
        return 0;
    }
    static const char kDmProfile[] = "wear:devicemanager;";
    const size_t kDmLen = sizeof(kDmProfile) - 1u;
    if (!find_subbytes(body + nrec_off + 1u, (size_t)frame_len - (nrec_off + 1u),
                       (const uint8_t*)kDmProfile, kDmLen)) {
        return 0;
    }
    uint8_t new_body[48];
    new_body[0] = 0x00u;
    new_body[1] = 0x08u;
    new_body[2] = 0x01u;
    new_body[3] = qtype;
    if (nrec_off == 8u) {
        memcpy(new_body + 4, body + 4, 4u);
    }
    new_body[nrec_off] = 0x01u; /* mNoOfRecords = 1 (byte, verified in Lb2/e.m) */
    memcpy(new_body + nrec_off + 1u, kDmProfile, kDmLen);
    *out_orig_nrec = body[nrec_off];
    *out_len = oaf_wrap_frame(out_buf, new_body, nrec_off + 1u + kDmLen);
    return 1;
}

static void snoop_bb15_outgoing_oaf_locked(int conn_id, const gw_byte_vec_t* vec) {
    if (!vec || !vec->begin || vec->end <= vec->begin) {
        return;
    }
    size_t total = (size_t)(vec->end - vec->begin);
    if (total < 10u || total > 600u) {
        return;
    }
    const uint8_t* buf = vec->begin;
    uint16_t frame_len = read_be16(buf);
    if (frame_len < 4u || total != (size_t)frame_len + 6u) {
        return;
    }
    if (oaf_crc16_arc(buf, 2u) != read_be16(buf + 2)) {
        return;
    }
    const uint8_t* body = buf + 4;
    if (oaf_crc16_arc(body, frame_len) != read_be16(buf + 4 + frame_len)) {
        return;
    }

    /* 1. Session-1 ServiceConnectionRequest (0x01) or ServiceConnectionResponse (0x02) */
    if (body[0] == 0x00u && body[1] == 0x04u && (body[2] == 0x01u || body[2] == 0x02u) &&
        frame_len >= 10u) {
        uint16_t remote_id = read_be16(body + 3);
        uint16_t local_id = read_be16(body + 5);
        size_t semi = 0u;
        for (size_t i = 7u; i < (size_t)frame_len; ++i) {
            if (body[i] == (uint8_t)';') {
                semi = i;
                break;
            }
        }
        if (semi > 7u) {
            size_t plen = semi - 7u;
            const char* prof = (const char*)(body + 7u);
            if (body[2] == 0x01u) {
                /* Watch-initiated SC req (e.g. wear:sports / wear:health on 0000bb15) */
                record_bb15_oaf_session_locked(conn_id, remote_id, local_id, prof, plen);
            } else if ((size_t)frame_len >= semi + 4u && body[semi + 1u] == 0x00u) {
                /* Accepted SC rsp */
                record_bb15_oaf_session_locked(conn_id, remote_id, local_id, prof, plen);
                static const char kDmProfile[] = "wear:devicemanager;";
                if (plen == sizeof(kDmProfile) - 2u &&
                    memcmp(prof, kDmProfile, plen) == 0) {
                    uint16_t n_sessions = read_be16(body + semi + 2u);
                    if (n_sessions >= 1u &&
                        (size_t)frame_len >= semi + 4u + 2u * (size_t)n_sessions) {
                        uint16_t sess = read_be16(body + semi + 4u);
                        if (sess != 0u && sess <= 0x3fffu) {
                            g_dm_session_id = sess;
                            g_dm_session_conn_id = conn_id;
                            g_dm_wm_resp_seq = 0u;
                            ALOGI("Captured wear:devicemanager OAF sessionId=%u (conn_id=%d, hdr=0x%04x, rem=%u, loc=%u)",
                                  (unsigned)sess, conn_id, (unsigned)(sess << 2),
                                  (unsigned)remote_id, (unsigned)local_id);
                        }
                    }
                }
            }
        }
        return;
    }

    /* 2. Session-2 unfragmented 1-record Capex Response (0x0008, msgType=2) for handoff UNINSTALL */
    if (body[0] == 0x00u && body[1] == 0x08u && body[2] == 0x02u &&
        frame_len <= GW_MAX_BB15_CAPEX_BODY) {
        uint8_t qtype = body[3];
        size_t nrec_off = (qtype == 2u || qtype == 3u) ? 8u : 4u;
        if (frame_len > nrec_off + 2u && read_be16(body + nrec_off) == 1u) {
            g_bb15_capex_rsp_conn_id = conn_id;
            g_bb15_capex_rsp_len = (size_t)frame_len;
            memcpy(g_bb15_capex_rsp_body, body, (size_t)frame_len);
            ALOGI("Captured 0000bb15 single-record Capex rsp (conn_id=%d, body_len=%u) for handoff uninstall",
                  conn_id, (unsigned)frame_len);
        }
    }
}

static size_t build_oaf_dm_data_frame(uint8_t* out, size_t out_cap, uint16_t session_id,
                                      uint8_t cmd_id, const uint8_t* payload, size_t payload_len) {
    if (!out || session_id == 0u || session_id > 0x3fffu ||
        payload_len > GW_OAF_DM_BRIDGE_MAX_PAYLOAD ||
        out_cap < payload_len + 10u) {
        return 0u;
    }
    if (payload_len > 0u && !payload) {
        return 0u;
    }
    uint8_t body[GW_OAF_DM_BRIDGE_MAX_PAYLOAD + 4u];
    write_be16(body, (uint16_t)(session_id << 2));
    body[2] = 0x00u; /* OAF app-layer data sub-header */
    body[3] = cmd_id;
    if (payload_len > 0u) {
        memcpy(body + 4u, payload, payload_len);
    }
    return oaf_wrap_frame(out, body, 4u + payload_len);
}

static void notify_dcc_ancs_state(int connected) {
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        ALOGE("ANCS event socket() failed errno=%d", errno);
        return;
    }
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    const size_t name_len = strlen(GW_DCC_EVENTS_SOCK_NAME);
    addr.sun_path[0] = '\0';
    memcpy(addr.sun_path + 1, GW_DCC_EVENTS_SOCK_NAME, name_len);
    const socklen_t addr_len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1u + name_len);

    const uint8_t pkt[6] = {
        (uint8_t)'G', (uint8_t)'W', (uint8_t)'E', (uint8_t)'V',
        1u, (uint8_t)(connected ? 1u : 0u),
    };
    ssize_t rc = sendto(fd, pkt, sizeof(pkt), MSG_DONTWAIT,
                        (const struct sockaddr*)&addr, addr_len);
    int saved_err = errno;
    close(fd);
    if (rc < 0) {
        ALOGI("ANCS event sendto(@%s, state=%d) deferred errno=%d",
              GW_DCC_EVENTS_SOCK_NAME, connected ? 1 : 0, saved_err);
    } else {
        ALOGI("Notified dccservice_stub ANCS=%d over @%s",
              connected ? 1 : 0, GW_DCC_EVENTS_SOCK_NAME);
    }
}

static int oaf_profile_matches(const uint8_t* prof, size_t plen, const char* base) {
    size_t blen = strlen(base);
    if (plen == blen && memcmp(prof, base, blen) == 0) {
        return 1;
    }
    /* Accept optional version suffix (e.g. "wear:health:1.0"), never ".game" etc. */
    if (plen > blen && memcmp(prof, base, blen) == 0 && prof[blen] == (uint8_t)':') {
        return 1;
    }
    return 0;
}

static const char* oaf_bridge_channel_name(uint8_t channel) {
    switch (channel) {
        case GW_OAF_BRIDGE_CHAN_DM:     return "wear:devicemanager";
        case GW_OAF_BRIDGE_CHAN_HEALTH: return "wear:health";
        case GW_OAF_BRIDGE_CHAN_SPORTS: return "wear:sports";
        default:                        return "unknown";
    }
}

static void snoop_aa15_oaf_locked(int conn_id, const gw_byte_vec_t* vec, const char* dir,
                                  int* out_ancs_notify) {
    if (!vec || !vec->begin || vec->end <= vec->begin) {
        return;
    }
    size_t total = (size_t)(vec->end - vec->begin);
    if (total < 16u || total > 600u) {
        return;
    }
    const uint8_t* buf = vec->begin;
    uint16_t frame_len = read_be16(buf);
    if (frame_len < 10u || total != (size_t)frame_len + 6u) {
        return;
    }
    if (oaf_crc16_arc(buf, 2u) != read_be16(buf + 2)) {
        return;
    }
    const uint8_t* body = buf + 4;
    if (body[0] != 0x00u || body[1] != 0x04u) {
        return;
    }
    uint8_t msg_type = body[2];
    if (msg_type != 0x02u && msg_type != 0x03u && msg_type != 0x04u) {
        return;
    }
    if (oaf_crc16_arc(body, frame_len) != read_be16(buf + 4 + frame_len)) {
        return;
    }
    size_t semi = 0u;
    for (size_t i = 7u; i < (size_t)frame_len; ++i) {
        if (body[i] == (uint8_t)';') {
            semi = i;
            break;
        }
    }
    if (semi <= 7u) {
        return;
    }

    /* Any accepted 0000aa15 SC rsp means AP OAF + KSC is LIVE -> push ANCS=1 once per conn_id. */
    if (msg_type == 0x02u && (size_t)frame_len >= semi + 4u && body[semi + 1u] == 0x00u) {
        if (g_aa15_ancs_conn_id != conn_id) {
            g_aa15_ancs_conn_id = conn_id;
            if (out_ancs_notify) {
                *out_ancs_notify = 1;
            }
        }
    }

    const uint8_t* prof = body + 7u;
    size_t plen = semi - 7u;
    uint16_t* slot_sess = NULL;
    int* slot_conn = NULL;
    const char* chan_name = NULL;

    if (oaf_profile_matches(prof, plen, "wear:devicemanager")) {
        slot_sess = &g_aa15_dm_session_id;
        slot_conn = &g_aa15_dm_conn_id;
        chan_name = "wear:devicemanager";
    } else if (oaf_profile_matches(prof, plen, "wear:health")) {
        slot_sess = &g_aa15_health_session_id;
        slot_conn = &g_aa15_health_conn_id;
        chan_name = "wear:health";
    } else if (oaf_profile_matches(prof, plen, "wear:sports")) {
        slot_sess = &g_aa15_sports_session_id;
        slot_conn = &g_aa15_sports_conn_id;
        chan_name = "wear:sports";
    } else {
        return;
    }

    if (msg_type == 0x03u || msg_type == 0x04u) {
        if (*slot_conn == conn_id && *slot_sess != 0u) {
            ALOGI("Cleared 0000aa15 %s sessionId=%u on %s ST(%u) (conn_id=%d)",
                  chan_name, (unsigned)*slot_sess, dir ? dir : "?", (unsigned)msg_type, conn_id);
            *slot_sess = 0u;
            *slot_conn = -1;
        }
        return;
    }
    if ((size_t)frame_len >= semi + 4u && body[semi + 1u] == 0x00u) {
        uint16_t n_sessions = read_be16(body + semi + 2u);
        if (n_sessions >= 1u && (size_t)frame_len >= semi + 4u + 2u * (size_t)n_sessions) {
            uint16_t sess = read_be16(body + semi + 4u);
            if (sess != 0u && sess <= 0x3fffu) {
                *slot_sess = sess;
                *slot_conn = conn_id;
                ALOGI("Captured 0000aa15 %s OAF sessionId=%u (%s, conn_id=%d, hdr=0x%04x)",
                      chan_name, (unsigned)sess, dir ? dir : "?", conn_id, (unsigned)(sess << 2));
            }
        }
    }
}

static void reset_bb15_shadow_locked(void) {
    g_aa15_server_if = -1;
    memset(g_aa15_handles, 0, sizeof(g_aa15_handles));
    memset(g_bb15_handles, 0, sizeof(g_bb15_handles));
    g_bb15_shadow_deleting_hdl = 0;
    g_bb15_shadow_pending = 0;
    g_bb15_shadow_cancel_on_add = 0;
    g_bb15_shadow_ready = 0;
    memset(g_bb15_conns, 0, sizeof(g_bb15_conns));
    g_bb15_conn_cursor = 0;
    memset(g_bb15_handed_off_conns, 0, sizeof(g_bb15_handed_off_conns));
    g_bb15_handed_off_cursor = 0;
    memset(g_bb15_bdas, 0, sizeof(g_bb15_bdas));
    g_bb15_bda_cursor = 0;
    memset(g_bb15_trans, 0, sizeof(g_bb15_trans));
    g_bb15_trans_cursor = 0;
    g_aa15_handoff_in_progress = 0;
    g_aa15_handoff_disc_seen = 0;
    g_aa15_handoff_conn_id = -1;
    g_aa15_handoff_synth_tid = 0;
    g_dm_session_id = 0;
    g_dm_session_conn_id = -1;
    g_dm_wm_resp_seq = 0;
    g_aa15_dm_session_id = 0;
    g_aa15_dm_conn_id = -1;
    g_aa15_health_session_id = 0;
    g_aa15_health_conn_id = -1;
    g_aa15_sports_session_id = 0;
    g_aa15_sports_conn_id = -1;
    g_aa15_ancs_conn_id = -1;
    clear_bb15_oaf_state_locked(-1);
    g_bb15_conn_gen++;
    gatts_ind_q_clear_locked();
}

static void conn_set_handed_off_locked(int conn_id, int handed_off) {
    if (handed_off) {
        int free_slot = -1;
        for (unsigned i = 0; i < GW_MAX_BB15_CONNS; ++i) {
            if (g_bb15_handed_off_conns[i].in_use && g_bb15_handed_off_conns[i].conn_id == conn_id) {
                return;
            }
            if (!g_bb15_handed_off_conns[i].in_use && free_slot < 0) {
                free_slot = (int)i;
            }
        }
        unsigned slot = (free_slot >= 0) ? (unsigned)free_slot
                                         : (g_bb15_handed_off_cursor++ % GW_MAX_BB15_CONNS);
        g_bb15_handed_off_conns[slot].in_use = 1;
        g_bb15_handed_off_conns[slot].conn_id = conn_id;
    } else {
        for (unsigned i = 0; i < GW_MAX_BB15_CONNS; ++i) {
            if (g_bb15_handed_off_conns[i].in_use && g_bb15_handed_off_conns[i].conn_id == conn_id) {
                g_bb15_handed_off_conns[i].in_use = 0;
                g_bb15_handed_off_conns[i].conn_id = 0;
            }
        }
    }
}

static int conn_handed_off_locked(int conn_id) {
    for (unsigned i = 0; i < GW_MAX_BB15_CONNS; ++i) {
        if (g_bb15_handed_off_conns[i].in_use && g_bb15_handed_off_conns[i].conn_id == conn_id) {
            return 1;
        }
    }
    return 0;
}

static void bda_set_bb15_locked(const void* bda, int uses) {
    if (!bda) {
        return;
    }
    const uint8_t* addr = (const uint8_t*)bda;
    if (uses) {
        int free_slot = -1;
        for (unsigned i = 0; i < GW_MAX_BB15_CONNS; ++i) {
            if (g_bb15_bdas[i].in_use && memcmp(g_bb15_bdas[i].bda, addr, 6) == 0) {
                return;
            }
            if (!g_bb15_bdas[i].in_use && free_slot < 0) {
                free_slot = (int)i;
            }
        }
        unsigned slot = (free_slot >= 0) ? (unsigned)free_slot
                                         : (g_bb15_bda_cursor++ % GW_MAX_BB15_CONNS);
        g_bb15_bdas[slot].in_use = 1;
        memcpy(g_bb15_bdas[slot].bda, addr, 6);
    } else {
        for (unsigned i = 0; i < GW_MAX_BB15_CONNS; ++i) {
            if (g_bb15_bdas[i].in_use && memcmp(g_bb15_bdas[i].bda, addr, 6) == 0) {
                g_bb15_bdas[i].in_use = 0;
                memset(g_bb15_bdas[i].bda, 0, 6);
            }
        }
    }
}

static int bda_uses_bb15_locked(const void* bda) {
    if (!bda) {
        return 0;
    }
    const uint8_t* addr = (const uint8_t*)bda;
    for (unsigned i = 0; i < GW_MAX_BB15_CONNS; ++i) {
        if (g_bb15_bdas[i].in_use && memcmp(g_bb15_bdas[i].bda, addr, 6) == 0) {
            return 1;
        }
    }
    return 0;
}

static uint16_t map_bb_to_aa_locked(uint16_t h) {
    if (!g_bb15_shadow_ready || h == 0u) {
        return 0u;
    }
    for (unsigned i = 0; i < GW_BB15_ELEM_COUNT; ++i) {
        if (g_bb15_handles[i] == h) {
            return g_aa15_handles[i];
        }
    }
    return 0u;
}

static uint16_t map_aa_to_bb_locked(uint16_t h) {
    if (!g_bb15_shadow_ready || h == 0u) {
        return 0u;
    }
    for (unsigned i = 0; i < GW_BB15_ELEM_COUNT; ++i) {
        if (g_aa15_handles[i] == h) {
            return g_bb15_handles[i];
        }
    }
    return 0u;
}

static void conn_set_bb15_locked(int conn_id, int uses, int purge_trans) {
    if (uses) {
        int free_slot = -1;
        for (unsigned i = 0; i < GW_MAX_BB15_CONNS; ++i) {
            if (g_bb15_conns[i].in_use && g_bb15_conns[i].conn_id == conn_id) {
                return;
            }
            if (!g_bb15_conns[i].in_use && free_slot < 0) {
                free_slot = (int)i;
            }
        }
        unsigned slot = (free_slot >= 0) ? (unsigned)free_slot
                                         : (g_bb15_conn_cursor++ % GW_MAX_BB15_CONNS);
        g_bb15_conns[slot].in_use = 1;
        g_bb15_conns[slot].conn_id = conn_id;
    } else {
        for (unsigned i = 0; i < GW_MAX_BB15_CONNS; ++i) {
            if (g_bb15_conns[i].in_use && g_bb15_conns[i].conn_id == conn_id) {
                g_bb15_conns[i].in_use = 0;
                g_bb15_conns[i].conn_id = 0;
            }
        }
        if (purge_trans) {
            for (unsigned i = 0; i < GW_MAX_BB15_TRANS; ++i) {
                if (g_bb15_trans[i].in_use && g_bb15_trans[i].conn_id == conn_id) {
                    g_bb15_trans[i].in_use = 0;
                }
            }
        }
    }
}

static int conn_uses_bb15_locked(int conn_id) {
    for (unsigned i = 0; i < GW_MAX_BB15_CONNS; ++i) {
        if (g_bb15_conns[i].in_use && g_bb15_conns[i].conn_id == conn_id) {
            return 1;
        }
    }
    return 0;
}

static void trans_record_bb15_locked(int conn_id, int trans_id, uint16_t orig_bb_h) {
    int free_slot = -1;
    for (unsigned i = 0; i < GW_MAX_BB15_TRANS; ++i) {
        if (g_bb15_trans[i].in_use &&
            g_bb15_trans[i].conn_id == conn_id &&
            g_bb15_trans[i].trans_id == trans_id) {
            g_bb15_trans[i].orig_bb_handle = orig_bb_h;
            return;
        }
        if (!g_bb15_trans[i].in_use && free_slot < 0) {
            free_slot = (int)i;
        }
    }
    unsigned slot = (free_slot >= 0) ? (unsigned)free_slot
                                     : (g_bb15_trans_cursor++ % GW_MAX_BB15_TRANS);
    g_bb15_trans[slot].in_use = 1;
    g_bb15_trans[slot].conn_id = conn_id;
    g_bb15_trans[slot].trans_id = trans_id;
    g_bb15_trans[slot].orig_bb_handle = orig_bb_h;
}

static int trans_take_bb15_locked(int conn_id, int trans_id, uint16_t* out_bb_h) {
    for (unsigned i = 0; i < GW_MAX_BB15_TRANS; ++i) {
        if (g_bb15_trans[i].in_use &&
            g_bb15_trans[i].conn_id == conn_id &&
            g_bb15_trans[i].trans_id == trans_id) {
            *out_bb_h = g_bb15_trans[i].orig_bb_handle;
            g_bb15_trans[i].in_use = 0;
            return 1;
        }
    }
    return 0;
}

static void spawn_bb15_shadow_service(int server_if) {
    bt_gatts_add_service_fn orig_add = NULL;
    void* aosp_handle = NULL;
    pthread_mutex_lock(&g_shim_lock);
    if (!g_bb15_shadow_pending || g_bb15_shadow_cancel_on_add || g_aa15_server_if != server_if) {
        if (g_aa15_server_if == server_if) {
            g_bb15_shadow_pending = 0;
            g_bb15_shadow_cancel_on_add = 0;
            if (g_aa15_handles[0] == 0u && g_bb15_shadow_deleting_hdl == 0u &&
                g_bb15_handles[0] == 0u) {
                g_aa15_server_if = -1;
            }
        }
        pthread_mutex_unlock(&g_shim_lock);
        return;
    }
    orig_add = g_orig_gatts_add_service;
    aosp_handle = g_aosp_handle;
    pthread_mutex_unlock(&g_shim_lock);

    if (!orig_add) {
        pthread_mutex_lock(&g_shim_lock);
        g_bb15_shadow_pending = 0;
        g_bb15_shadow_cancel_on_add = 0;
        pthread_mutex_unlock(&g_shim_lock);
        return;
    }

    const size_t nbytes = GW_BB15_ELEM_COUNT * sizeof(gw_btgatt_db_element_t);
    /* AOSP 11 btif_gatts_add_service moves std::vector and frees via libc++ _ZdlPv. */
    cpp_operator_new_fn op_new = (cpp_operator_new_fn)dlsym(RTLD_DEFAULT, "_Znwj");
    if (!op_new && aosp_handle) {
        op_new = (cpp_operator_new_fn)dlsym(aosp_handle, "_Znwj");
    }
    cpp_operator_delete_fn op_del = (cpp_operator_delete_fn)dlsym(RTLD_DEFAULT, "_ZdlPv");
    if (!op_del && aosp_handle) {
        op_del = (cpp_operator_delete_fn)dlsym(aosp_handle, "_ZdlPv");
    }

    int used_cpp_new = 0;
    gw_btgatt_db_element_t* elems = NULL;
    if (op_new) {
        elems = (gw_btgatt_db_element_t*)op_new(nbytes);
        used_cpp_new = 1;
    } else {
        elems = (gw_btgatt_db_element_t*)malloc(nbytes);
    }
    if (!elems) {
        ALOGE("spawn_bb15_shadow_service: OOM (%zu B)", nbytes);
        pthread_mutex_lock(&g_shim_lock);
        g_bb15_shadow_pending = 0;
        pthread_mutex_unlock(&g_shim_lock);
        return;
    }
    memset(elems, 0, nbytes);

    /* Exact BES2700 MCU oppo_ble_dtp_server_add_services (m55c1.bin) table: */
    elems[0].type = BTGATT_DB_PRIMARY_SERVICE;
    fill_bt_base_uuid16(elems[0].uuid, 0xbb15u);

    elems[1].type = BTGATT_DB_CHARACTERISTIC;
    fill_bt_base_uuid16(elems[1].uuid, 0xbb16u);
    elems[1].properties = 0x50u;
    elems[1].permissions = 0x03f7u;

    elems[2].type = BTGATT_DB_DESCRIPTOR;
    fill_bt_base_uuid16(elems[2].uuid, 0x2902u);
    elems[2].properties = 0x48u;
    elems[2].permissions = 0x03f7u;

    elems[3].type = BTGATT_DB_DESCRIPTOR;
    fill_bt_base_uuid16(elems[3].uuid, 0xbb18u);
    elems[3].properties = 0x08u;
    elems[3].permissions = 0x0010u;

    elems[4].type = BTGATT_DB_CHARACTERISTIC;
    fill_bt_base_uuid16(elems[4].uuid, 0xbb17u);
    elems[4].properties = 0x04u;
    elems[4].permissions = 0x0010u;

    gw_btgatt_db_vec_t vec;
    vec.begin = elems;
    vec.end = elems + GW_BB15_ELEM_COUNT;
    vec.end_cap = elems + GW_BB15_ELEM_COUNT;

    int rc = orig_add(server_if, &vec);
    /* If backend did not take ownership of vec.begin (error or mock), free it safely. */
    if (vec.begin != NULL) {
        if (used_cpp_new && op_del) {
            op_del(vec.begin);
        } else if (!used_cpp_new) {
            free(vec.begin);
        }
    }
    if (rc != 0) {
        ALOGE("spawn_bb15_shadow_service(server_if=%d) failed rc=%d", server_if, rc);
        pthread_mutex_lock(&g_shim_lock);
        g_bb15_shadow_pending = 0;
        pthread_mutex_unlock(&g_shim_lock);
    } else {
        ALOGI("spawn_bb15_shadow_service(server_if=%d) queued shadow 0000bb15 (5 elems)",
              server_if);
    }
}

static void shim_gatts_connection_cb(int conn_id, int server_if, int connected, const void* bda) {
    bt_gatts_connection_cb_fn orig_cb = NULL;
    int notify_ancs_off = 0;
    pthread_mutex_lock(&g_shim_lock);
    if (g_orig_gatts_cb_valid) {
        orig_cb = (bt_gatts_connection_cb_fn)(uintptr_t)g_orig_gatts_cb[BT_GATTS_CB_SLOT_CONNECTION];
    }
    if (connected) {
        if (g_bb15_shadow_ready && server_if == g_aa15_server_if && bda_uses_bb15_locked(bda)) {
            conn_set_bb15_locked(conn_id, 1, 0);
        }
    } else {
        int was_bb15 = conn_uses_bb15_locked(conn_id);
        int was_handed_off = conn_handed_off_locked(conn_id);
        conn_set_bb15_locked(conn_id, 0, 1);
        conn_set_handed_off_locked(conn_id, 0);
        gatts_ind_q_purge_conn_locked(conn_id);
        if (g_aa15_dm_conn_id == conn_id) {
            g_aa15_dm_session_id = 0;
            g_aa15_dm_conn_id = -1;
        }
        if (g_aa15_health_conn_id == conn_id) {
            g_aa15_health_session_id = 0;
            g_aa15_health_conn_id = -1;
        }
        if (g_aa15_sports_conn_id == conn_id) {
            g_aa15_sports_session_id = 0;
            g_aa15_sports_conn_id = -1;
        }
        if (g_aa15_ancs_conn_id == conn_id) {
            g_aa15_ancs_conn_id = -1;
            notify_ancs_off = 1;
        }
        if (was_bb15 || was_handed_off || g_dm_session_conn_id == conn_id) {
            if (g_dm_session_conn_id == conn_id) {
                g_dm_session_id = 0;
                g_dm_session_conn_id = -1;
                g_dm_wm_resp_seq = 0;
            }
            clear_bb15_oaf_state_locked(conn_id);
            g_bb15_conn_gen++;
        }
    }
    pthread_mutex_unlock(&g_shim_lock);

    if (notify_ancs_off) {
        notify_dcc_ancs_state(0);
    }
    if (orig_cb) {
        orig_cb(conn_id, server_if, connected, bda);
    }
}

static void shim_gatts_service_added_cb(int status, int server_if, gw_btgatt_db_vec_t* service) {
    bt_gatts_service_added_cb_fn orig_cb = NULL;
    uint16_t svc_uuid16 = 0u;
    size_t count = 0u;
    uint16_t captured[GW_BB15_ELEM_COUNT];
    memset(captured, 0, sizeof(captured));

    if (service && service->begin && service->end > service->begin) {
        uintptr_t diff_bytes = (uintptr_t)service->end - (uintptr_t)service->begin;
        if ((diff_bytes % sizeof(gw_btgatt_db_element_t)) == 0u) {
            count = diff_bytes / sizeof(gw_btgatt_db_element_t);
            if (count > 256u) {
                count = 0u;
            }
        }
    }

    if (count > 0u && service->begin[0].type == BTGATT_DB_PRIMARY_SERVICE) {
        svc_uuid16 = uuid16_from_bt_base(service->begin[0].uuid);
    }

    if (svc_uuid16 == 0xbb15u) {
        int swallow = 0;
        uint16_t cancel_del_hdl = 0u;
        bt_gatts_delete_service_fn del_fn = NULL;
        pthread_mutex_lock(&g_shim_lock);
        if (g_orig_gatts_cb_valid) {
            orig_cb = (bt_gatts_service_added_cb_fn)(uintptr_t)
                g_orig_gatts_cb[BT_GATTS_CB_SLOT_SERVICE_ADDED];
        }
        if (server_if == g_aa15_server_if && g_bb15_shadow_pending) {
            swallow = 1;
            g_bb15_shadow_pending = 0;
            int canceled = g_bb15_shadow_cancel_on_add;
            g_bb15_shadow_cancel_on_add = 0;
            if (status == 0) {
                for (size_t i = 0; i < count; ++i) {
                    const gw_btgatt_db_element_t* el = &service->begin[i];
                    uint16_t u16 = uuid16_from_bt_base(el->uuid);
                    uint16_t h = (el->type == BTGATT_DB_PRIMARY_SERVICE && el->attribute_handle == 0u)
                                     ? el->start_handle
                                     : el->attribute_handle;
                    if (el->type == BTGATT_DB_PRIMARY_SERVICE && u16 == 0xbb15u) {
                        captured[0] = h;
                    } else if (el->type == BTGATT_DB_CHARACTERISTIC && u16 == 0xbb16u) {
                        captured[1] = h;
                    } else if (el->type == BTGATT_DB_DESCRIPTOR && u16 == 0x2902u) {
                        captured[2] = h;
                    } else if (el->type == BTGATT_DB_DESCRIPTOR && u16 == 0xbb18u) {
                        captured[3] = h;
                    } else if (el->type == BTGATT_DB_CHARACTERISTIC && u16 == 0xbb17u) {
                        captured[4] = h;
                    }
                }
                if (canceled) {
                    if (captured[0] != 0u && g_orig_gatts_delete_service != NULL) {
                        cancel_del_hdl = captured[0];
                        g_bb15_shadow_deleting_hdl = cancel_del_hdl;
                        del_fn = g_orig_gatts_delete_service;
                    }
                } else if (captured[0] && captured[1] && captured[2] && captured[3] && captured[4]) {
                    memcpy(g_bb15_handles, captured, sizeof(g_bb15_handles));
                    g_bb15_shadow_ready = 1;
                    ALOGI("Shadow 0000bb15 ready (server_if=%d): "
                          "svc %u<->%u, 16:%u<->%u, 2902:%u<->%u, 18:%u<->%u, 17:%u<->%u",
                          server_if,
                          (unsigned)g_aa15_handles[0], (unsigned)g_bb15_handles[0],
                          (unsigned)g_aa15_handles[1], (unsigned)g_bb15_handles[1],
                          (unsigned)g_aa15_handles[2], (unsigned)g_bb15_handles[2],
                          (unsigned)g_aa15_handles[3], (unsigned)g_bb15_handles[3],
                          (unsigned)g_aa15_handles[4], (unsigned)g_bb15_handles[4]);
                } else {
                    ALOGE("Shadow 0000bb15 incomplete handles: [%u,%u,%u,%u,%u]",
                          (unsigned)captured[0], (unsigned)captured[1], (unsigned)captured[2],
                          (unsigned)captured[3], (unsigned)captured[4]);
                }
            } else {
                ALOGE("Shadow 0000bb15 add_service callback failed status=%d", status);
            }
        }
        pthread_mutex_unlock(&g_shim_lock);
        if (cancel_del_hdl != 0u && del_fn != NULL) {
            (void)del_fn(server_if, (int)cancel_del_hdl);
        }
        if (swallow) {
            return;
        }
        if (orig_cb) {
            orig_cb(status, server_if, service);
        }
        return;
    }

    int need_spawn_bb15 = 0;
    pthread_mutex_lock(&g_shim_lock);
    if (g_orig_gatts_cb_valid) {
        orig_cb = (bt_gatts_service_added_cb_fn)(uintptr_t)
            g_orig_gatts_cb[BT_GATTS_CB_SLOT_SERVICE_ADDED];
    }
    if (svc_uuid16 == 0xaa15u && status == 0) {
        for (size_t i = 0; i < count; ++i) {
            const gw_btgatt_db_element_t* el = &service->begin[i];
            uint16_t u16 = uuid16_from_bt_base(el->uuid);
            uint16_t h = (el->type == BTGATT_DB_PRIMARY_SERVICE && el->attribute_handle == 0u)
                             ? el->start_handle
                             : el->attribute_handle;
            if (el->type == BTGATT_DB_PRIMARY_SERVICE && u16 == 0xaa15u) {
                captured[0] = h;
            } else if (el->type == BTGATT_DB_CHARACTERISTIC && u16 == 0xaa16u) {
                captured[1] = h;
            } else if (el->type == BTGATT_DB_DESCRIPTOR && u16 == 0x2902u) {
                captured[2] = h;
            } else if (el->type == BTGATT_DB_DESCRIPTOR && u16 == 0xaa18u) {
                captured[3] = h;
            } else if (el->type == BTGATT_DB_CHARACTERISTIC && u16 == 0xaa17u) {
                captured[4] = h;
            }
        }
        if (captured[0] && captured[1] && captured[2] && captured[3] && captured[4]) {
            if (g_aa15_server_if == server_if && (g_bb15_shadow_ready || g_bb15_shadow_pending)) {
                /* Reuse existing live/pending shadow on same server_if, just refresh aa15 handles. */
                memcpy(g_aa15_handles, captured, sizeof(g_aa15_handles));
                g_bb15_shadow_cancel_on_add = 0;
            } else {
                uint16_t prev_del_hdl =
                    (g_aa15_server_if == server_if) ? g_bb15_shadow_deleting_hdl : 0u;
                reset_bb15_shadow_locked();
                g_aa15_server_if = server_if;
                g_bb15_shadow_deleting_hdl = prev_del_hdl;
                memcpy(g_aa15_handles, captured, sizeof(g_aa15_handles));
                g_bb15_shadow_pending = 1;
                need_spawn_bb15 = 1;
            }
        } else {
            ALOGE("Captured incomplete 0000aa15 handles: [%u,%u,%u,%u,%u]",
                  (unsigned)captured[0], (unsigned)captured[1], (unsigned)captured[2],
                  (unsigned)captured[3], (unsigned)captured[4]);
        }
    }
    pthread_mutex_unlock(&g_shim_lock);

    if (orig_cb) {
        orig_cb(status, server_if, service);
    }
    if (need_spawn_bb15) {
        spawn_bb15_shadow_service(server_if);
    }
}

static void shim_gatts_service_stopped_cb(int status, int server_if, int srvc_handle) {
    bt_gatts_service_hdl_cb_fn orig_cb = NULL;
    int swallow = 0;

    pthread_mutex_lock(&g_shim_lock);
    if (g_orig_gatts_cb_valid) {
        orig_cb = (bt_gatts_service_hdl_cb_fn)(uintptr_t)
            g_orig_gatts_cb[BT_GATTS_CB_SLOT_SERVICE_STOPPED];
    }
    if (srvc_handle > 0 && server_if == g_aa15_server_if &&
        (srvc_handle == (int)g_bb15_handles[0] ||
         srvc_handle == (int)g_bb15_shadow_deleting_hdl)) {
        swallow = 1;
    }
    pthread_mutex_unlock(&g_shim_lock);

    if (!swallow && orig_cb) {
        orig_cb(status, server_if, srvc_handle);
    }
}

static void shim_gatts_service_deleted_cb(int status, int server_if, int srvc_handle) {
    bt_gatts_service_hdl_cb_fn orig_cb = NULL;
    int swallow = 0;

    pthread_mutex_lock(&g_shim_lock);
    if (g_orig_gatts_cb_valid) {
        orig_cb = (bt_gatts_service_hdl_cb_fn)(uintptr_t)
            g_orig_gatts_cb[BT_GATTS_CB_SLOT_SERVICE_DELETED];
    }
    if (srvc_handle > 0 && server_if == g_aa15_server_if &&
        srvc_handle == (int)g_bb15_shadow_deleting_hdl &&
        srvc_handle != (int)g_bb15_handles[0]) {
        /* Stale prior shadow delete completed after a rapid re-add; preserve active shadow state. */
        swallow = 1;
        g_bb15_shadow_deleting_hdl = 0;
        if (g_aa15_handles[0] == 0u && g_bb15_handles[0] == 0u && !g_bb15_shadow_pending) {
            g_aa15_server_if = -1;
        }
    } else if (srvc_handle > 0 && server_if == g_aa15_server_if &&
               (srvc_handle == (int)g_bb15_handles[0] ||
                srvc_handle == (int)g_bb15_shadow_deleting_hdl)) {
        swallow = 1;
        g_bb15_shadow_deleting_hdl = 0;
        g_bb15_shadow_ready = 0;
        g_bb15_shadow_pending = 0;
        g_bb15_shadow_cancel_on_add = 0;
        memset(g_bb15_handles, 0, sizeof(g_bb15_handles));
        if (g_aa15_handles[0] == 0u) {
            g_aa15_server_if = -1;
        }
    } else if (srvc_handle > 0 && server_if == g_aa15_server_if &&
               srvc_handle == (int)g_aa15_handles[0]) {
        memset(g_aa15_handles, 0, sizeof(g_aa15_handles));
        if (g_bb15_shadow_deleting_hdl == 0u && g_bb15_handles[0] == 0u && !g_bb15_shadow_pending) {
            g_aa15_server_if = -1;
        }
    }
    pthread_mutex_unlock(&g_shim_lock);

    if (!swallow && orig_cb) {
        orig_cb(status, server_if, srvc_handle);
    }
}

static void dispatch_gatts_req_read(unsigned slot, int conn_id, int trans_id, const void* bda,
                                    int attr_handle, int offset, int is_long) {
    bt_gatts_req_read_cb_fn orig_cb = NULL;
    bt_gatts_send_response_fn orig_send_rsp = NULL;
    int fwd_handle = attr_handle;
    int swallow_bb15 = 0;
    int is_cccd = 0;

    pthread_mutex_lock(&g_shim_lock);
    if (g_orig_gatts_cb_valid) {
        orig_cb = (bt_gatts_req_read_cb_fn)(uintptr_t)g_orig_gatts_cb[slot];
    }
    if (attr_handle > 0 && attr_handle <= 0xffff) {
        uint16_t mapped = map_bb_to_aa_locked((uint16_t)attr_handle);
        if (mapped != 0u) {
            if (conn_handed_off_locked(conn_id)) {
                swallow_bb15 = 1;
                is_cccd = (mapped == g_aa15_handles[2]);
                orig_send_rsp = g_orig_gatts_send_response;
            } else {
                conn_set_bb15_locked(conn_id, 1, 0);
                bda_set_bb15_locked(bda, 1);
                trans_record_bb15_locked(conn_id, trans_id, (uint16_t)attr_handle);
                fwd_handle = (int)mapped;
            }
        } else if (map_aa_to_bb_locked((uint16_t)attr_handle) != 0u) {
            conn_set_bb15_locked(conn_id, 0, 0);
            bda_set_bb15_locked(bda, 0);
        }
    }
    pthread_mutex_unlock(&g_shim_lock);

    if (swallow_bb15) {
        if (orig_send_rsp) {
            gw_btgatt_response_t rsp;
            memset(&rsp, 0, sizeof(rsp));
            rsp.handle = (uint16_t)attr_handle;
            rsp.offset = (uint16_t)offset;
            rsp.len = is_cccd ? 2u : 0u;
            (void)orig_send_rsp(conn_id, trans_id, 0, &rsp);
        }
        return;
    }

    if (orig_cb) {
        orig_cb(conn_id, trans_id, bda, fwd_handle, offset, is_long);
    }
}

static void shim_gatts_req_read_char_cb(int conn_id, int trans_id, const void* bda,
                                        int attr_handle, int offset, int is_long) {
    dispatch_gatts_req_read(BT_GATTS_CB_SLOT_REQ_READ_CHAR,
                            conn_id, trans_id, bda, attr_handle, offset, is_long);
}

static void shim_gatts_req_read_desc_cb(int conn_id, int trans_id, const void* bda,
                                        int attr_handle, int offset, int is_long) {
    dispatch_gatts_req_read(BT_GATTS_CB_SLOT_REQ_READ_DESC,
                            conn_id, trans_id, bda, attr_handle, offset, is_long);
}

typedef struct {
    int conn_id;
    uint32_t gen;
    int delay_ms;
    uint32_t req_f2;
    uint32_t resp_seq;
    uint16_t session_id;
    char tag[48];
    size_t frame_len;
    uint8_t frame[128];
} gw_dm_reply_task_t;

static int send_bb15_synthetic_frame_now(int conn_id, uint32_t expected_gen,
                                         const uint8_t* frame, size_t frame_len,
                                         const char* tag) {
    if (!frame || frame_len == 0u) {
        return 1;
    }
    pthread_mutex_lock(&g_gatts_ind_call_lock);
    bt_gatts_send_indication_fn orig_ind = NULL;
    void* aosp_handle = NULL;
    int server_if = -1;
    uint16_t bb_tx_hdl = 0u;
    int can_send = 0;

    pthread_mutex_lock(&g_shim_lock);
    if (g_bb15_conn_gen == expected_gen &&
        g_bb15_shadow_ready &&
        (conn_uses_bb15_locked(conn_id) || conn_handed_off_locked(conn_id)) &&
        g_aa15_server_if >= 0 &&
        g_bb15_handles[1] != 0u &&
        g_orig_gatts_send_indication != NULL) {
        orig_ind = g_orig_gatts_send_indication;
        aosp_handle = g_aosp_handle;
        server_if = g_aa15_server_if;
        bb_tx_hdl = g_bb15_handles[1];
        gatts_ind_q_push_locked(conn_id, 1);
        can_send = 1;
    }
    pthread_mutex_unlock(&g_shim_lock);

    int rc = 1;
    if (can_send) {
        /* AOSP 11 btif_gatts_send_indication moves std::vector<uint8_t> and frees via _ZdlPv. */
        cpp_operator_new_fn op_new = (cpp_operator_new_fn)dlsym(RTLD_DEFAULT, "_Znwj");
        if (!op_new && aosp_handle) {
            op_new = (cpp_operator_new_fn)dlsym(aosp_handle, "_Znwj");
        }
        cpp_operator_delete_fn op_del = (cpp_operator_delete_fn)dlsym(RTLD_DEFAULT, "_ZdlPv");
        if (!op_del && aosp_handle) {
            op_del = (cpp_operator_delete_fn)dlsym(aosp_handle, "_ZdlPv");
        }

        int used_cpp_new = 0;
        uint8_t* payload = NULL;
        if (op_new) {
            payload = (uint8_t*)op_new(frame_len);
            used_cpp_new = 1;
        } else {
            payload = (uint8_t*)malloc(frame_len);
        }

        if (!payload) {
            ALOGE("%s OOM (%zu B)", tag ? tag : "bb15_synth", frame_len);
            pthread_mutex_lock(&g_shim_lock);
            gatts_ind_q_remove_last_locked(conn_id, 1);
            pthread_mutex_unlock(&g_shim_lock);
        } else {
            memcpy(payload, frame, frame_len);
            gw_byte_vec_t vec;
            vec.begin = payload;
            vec.end = payload + frame_len;
            vec.end_cap = payload + frame_len;

            rc = orig_ind(server_if, (int)bb_tx_hdl, conn_id, 0, &vec);
            if (vec.begin != NULL) {
                if (used_cpp_new && op_del) {
                    op_del(vec.begin);
                } else if (!used_cpp_new) {
                    free(vec.begin);
                }
            }
            if (rc != 0) {
                ALOGE("%s synthetic send_indication failed rc=%d (conn_id=%d, hdl=%u)",
                      tag ? tag : "bb15_synth", rc, conn_id, (unsigned)bb_tx_hdl);
                pthread_mutex_lock(&g_shim_lock);
                gatts_ind_q_remove_last_locked(conn_id, 1);
                pthread_mutex_unlock(&g_shim_lock);
            } else {
                char hex[96];
                size_t hpos = 0u;
                size_t show = frame_len < 44u ? frame_len : 44u;
                for (size_t i = 0; i < show && hpos + 3u < sizeof(hex); ++i) {
                    hpos += (size_t)snprintf(hex + hpos, sizeof(hex) - hpos, "%02X",
                                             (unsigned)frame[i]);
                }
                hex[hpos] = '\0';
                ALOGI("Sent synthetic %s on 0000bb15 (conn_id=%d, hdl=%u, len=%zu, hex=%s)",
                      tag ? tag : "bb15_synth", conn_id, (unsigned)bb_tx_hdl, frame_len, hex);
            }
        }
    }
    pthread_mutex_unlock(&g_gatts_ind_call_lock);
    return rc;
}

static int gw_parse_dm_bridge_packet(const uint8_t* pkt, size_t n, uint8_t* out_cmd,
                                     uint8_t* out_channel,
                                     const uint8_t** out_payload, size_t* out_len) {
    if (!pkt || n < 8u || !out_cmd || !out_channel || !out_payload || !out_len) {
        return 0;
    }
    if (pkt[0] != (uint8_t)'G' || pkt[1] != (uint8_t)'W' ||
        pkt[2] != (uint8_t)'D' || pkt[3] != (uint8_t)'M') {
        return 0;
    }
    if (pkt[5] > GW_OAF_BRIDGE_CHAN_SPORTS) {
        return 0;
    }
    uint16_t plen = read_be16(pkt + 6);
    if ((size_t)plen > GW_OAF_DM_BRIDGE_MAX_PAYLOAD || n != 8u + (size_t)plen) {
        return 0;
    }
    *out_cmd = pkt[4];
    *out_channel = pkt[5];
    *out_payload = (plen > 0u) ? (pkt + 8) : NULL;
    *out_len = (size_t)plen;
    return 1;
}

static int lookup_aa15_channel_locked(uint8_t channel, int* out_conn_id,
                                      uint16_t* out_sess, int* out_is_bb15) {
    if (g_aa15_server_if < 0) {
        return 0;
    }
    if (channel == GW_OAF_BRIDGE_CHAN_DM) {
        if (g_aa15_dm_session_id != 0u && g_aa15_dm_conn_id >= 0 && g_aa15_handles[1] != 0u) {
            *out_conn_id = g_aa15_dm_conn_id;
            *out_sess = g_aa15_dm_session_id;
            *out_is_bb15 = 0;
            return 1;
        }
        if (g_bb15_shadow_ready && g_dm_session_id != 0u && g_dm_session_conn_id >= 0 &&
            conn_uses_bb15_locked(g_dm_session_conn_id) && g_bb15_handles[1] != 0u) {
            *out_conn_id = g_dm_session_conn_id;
            *out_sess = g_dm_session_id;
            *out_is_bb15 = 1;
            return 1;
        }
        return 0;
    }
    if (channel == GW_OAF_BRIDGE_CHAN_HEALTH) {
        if (g_aa15_health_session_id != 0u && g_aa15_health_conn_id >= 0 &&
            g_aa15_handles[1] != 0u) {
            *out_conn_id = g_aa15_health_conn_id;
            *out_sess = g_aa15_health_session_id;
            *out_is_bb15 = 0;
            return 1;
        }
        return 0;
    }
    if (channel == GW_OAF_BRIDGE_CHAN_SPORTS) {
        if (g_aa15_sports_session_id != 0u && g_aa15_sports_conn_id >= 0 &&
            g_aa15_handles[1] != 0u) {
            *out_conn_id = g_aa15_sports_conn_id;
            *out_sess = g_aa15_sports_session_id;
            *out_is_bb15 = 0;
            return 1;
        }
        return 0;
    }
    return 0;
}

static int is_oaf_channel_alive_locked(uint8_t channel, int conn_id, uint16_t sess, int is_bb15) {
    if (is_bb15) {
        return (channel == GW_OAF_BRIDGE_CHAN_DM &&
                g_bb15_shadow_ready && g_dm_session_id == sess &&
                g_dm_session_conn_id == conn_id &&
                conn_uses_bb15_locked(conn_id) && g_bb15_handles[1] != 0u);
    }
    if (g_aa15_handles[1] == 0u) {
        return 0;
    }
    if (channel == GW_OAF_BRIDGE_CHAN_DM) {
        return (g_aa15_dm_session_id == sess && g_aa15_dm_conn_id == conn_id);
    }
    if (channel == GW_OAF_BRIDGE_CHAN_HEALTH) {
        return (g_aa15_health_session_id == sess && g_aa15_health_conn_id == conn_id);
    }
    if (channel == GW_OAF_BRIDGE_CHAN_SPORTS) {
        return (g_aa15_sports_session_id == sess && g_aa15_sports_conn_id == conn_id);
    }
    return 0;
}

static int send_oaf_dm_bridged_frame(uint8_t channel, uint8_t cmd_id,
                                     const uint8_t* payload, size_t payload_len) {
    if (payload_len > GW_OAF_DM_BRIDGE_MAX_PAYLOAD || (payload_len > 0u && !payload)) {
        return 1;
    }

    int target_conn_id = -1;
    uint16_t target_sess = 0u;
    int target_is_bb15 = 0;

    pthread_mutex_lock(&g_shim_lock);
    (void)lookup_aa15_channel_locked(channel, &target_conn_id, &target_sess, &target_is_bb15);
    pthread_mutex_unlock(&g_shim_lock);

    if (target_sess == 0u || target_conn_id < 0) {
        ALOGI("MCU->OAF bridge drop: no live %s session (cmd=%u, len=%zu)",
              oaf_bridge_channel_name(channel), (unsigned)cmd_id, payload_len);
        return 1;
    }

    /* Wait up to 500 ms for in-flight notifications on target_conn_id to drain. */
    for (int i = 0; i < 50; ++i) {
        pthread_mutex_lock(&g_shim_lock);
        int alive = is_oaf_channel_alive_locked(channel, target_conn_id, target_sess, target_is_bb15);
        int busy = alive ? gatts_ind_q_has_conn_locked(target_conn_id) : 0;
        pthread_mutex_unlock(&g_shim_lock);
        if (!alive) {
            ALOGI("MCU->OAF bridge aborted: %s session closed while waiting (cmd=%u, conn_id=%d)",
                  oaf_bridge_channel_name(channel), (unsigned)cmd_id, target_conn_id);
            return 1;
        }
        if (!busy) {
            break;
        }
        usleep(10000);
    }

    uint8_t frame[GW_OAF_DM_BRIDGE_MAX_PAYLOAD + 16u];
    size_t frame_len = build_oaf_dm_data_frame(frame, sizeof(frame), target_sess,
                                               cmd_id, payload, payload_len);
    if (frame_len == 0u) {
        return 1;
    }

    pthread_mutex_lock(&g_gatts_ind_call_lock);
    bt_gatts_send_indication_fn orig_ind = NULL;
    void* aosp_handle = NULL;
    int server_if = -1;
    uint16_t tx_hdl = 0u;
    int can_send = 0;

    pthread_mutex_lock(&g_shim_lock);
    int alive = is_oaf_channel_alive_locked(channel, target_conn_id, target_sess, target_is_bb15);
    if (alive && g_aa15_server_if >= 0 && g_orig_gatts_send_indication != NULL) {
        orig_ind = g_orig_gatts_send_indication;
        aosp_handle = g_aosp_handle;
        server_if = g_aa15_server_if;
        tx_hdl = target_is_bb15 ? g_bb15_handles[1] : g_aa15_handles[1];
        gatts_ind_q_push_locked(target_conn_id, 1);
        can_send = 1;
    }
    pthread_mutex_unlock(&g_shim_lock);

    int rc = 1;
    if (can_send) {
        cpp_operator_new_fn op_new = (cpp_operator_new_fn)dlsym(RTLD_DEFAULT, "_Znwj");
        if (!op_new && aosp_handle) {
            op_new = (cpp_operator_new_fn)dlsym(aosp_handle, "_Znwj");
        }
        cpp_operator_delete_fn op_del = (cpp_operator_delete_fn)dlsym(RTLD_DEFAULT, "_ZdlPv");
        if (!op_del && aosp_handle) {
            op_del = (cpp_operator_delete_fn)dlsym(aosp_handle, "_ZdlPv");
        }

        int used_cpp_new = 0;
        uint8_t* buf = NULL;
        if (op_new) {
            buf = (uint8_t*)op_new(frame_len);
            used_cpp_new = 1;
        } else {
            buf = (uint8_t*)malloc(frame_len);
        }

        if (!buf) {
            ALOGE("MCU->OAF bridge OOM (%zu B)", frame_len);
            pthread_mutex_lock(&g_shim_lock);
            gatts_ind_q_remove_last_locked(target_conn_id, 1);
            pthread_mutex_unlock(&g_shim_lock);
        } else {
            memcpy(buf, frame, frame_len);
            gw_byte_vec_t vec;
            vec.begin = buf;
            vec.end = buf + frame_len;
            vec.end_cap = buf + frame_len;

            rc = orig_ind(server_if, (int)tx_hdl, target_conn_id, 0, &vec);
            if (vec.begin != NULL) {
                if (used_cpp_new && op_del) {
                    op_del(vec.begin);
                } else if (!used_cpp_new) {
                    free(vec.begin);
                }
            }
            if (rc != 0) {
                ALOGE("MCU->OAF bridge send_indication failed rc=%d (ch=%s, conn_id=%d, hdl=%u, cmd=%u)",
                      rc, oaf_bridge_channel_name(channel), target_conn_id,
                      (unsigned)tx_hdl, (unsigned)cmd_id);
                pthread_mutex_lock(&g_shim_lock);
                gatts_ind_q_remove_last_locked(target_conn_id, 1);
                pthread_mutex_unlock(&g_shim_lock);
            } else {
                char hex[65];
                size_t hpos = 0u;
                size_t show = frame_len < 32u ? frame_len : 32u;
                for (size_t i = 0; i < show && hpos + 3u < sizeof(hex); ++i) {
                    hpos += (size_t)snprintf(hex + hpos, sizeof(hex) - hpos, "%02X",
                                             (unsigned)frame[i]);
                }
                hex[hpos] = '\0';
                ALOGI("Sent MCU->OAF %s reply on %s (conn_id=%d, sess=%u, cmd=%u, payload=%zu, frame=%zu, hdl=%u, hex=%s)",
                      oaf_bridge_channel_name(channel),
                      target_is_bb15 ? "0000bb15" : "0000aa15",
                      target_conn_id, (unsigned)target_sess, (unsigned)cmd_id,
                      payload_len, frame_len, (unsigned)tx_hdl, hex);
            }
        }
    }
    pthread_mutex_unlock(&g_gatts_ind_call_lock);
    return rc;
}

static void* dm_bridge_listener_thread(void* arg) {
    (void)arg;
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        ALOGE("MCU->OAF DM bridge socket() failed errno=%d", errno);
        pthread_mutex_lock(&g_shim_lock);
        g_dm_bridge_started = 0;
        pthread_mutex_unlock(&g_shim_lock);
        return NULL;
    }

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    const size_t name_len = strlen(GW_OAF_DM_BRIDGE_SOCK_NAME);
    addr.sun_path[0] = '\0';
    memcpy(addr.sun_path + 1, GW_OAF_DM_BRIDGE_SOCK_NAME, name_len);
    const socklen_t addr_len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1u + name_len);

    int bound = 0;
    for (int attempt = 0; attempt < 5; ++attempt) {
        if (bind(fd, (const struct sockaddr*)&addr, addr_len) == 0) {
            bound = 1;
            break;
        }
        int err = errno;
        ALOGE("MCU->OAF DM bridge bind(@%s) attempt %d failed errno=%d",
              GW_OAF_DM_BRIDGE_SOCK_NAME, attempt + 1, err);
        if (err != EADDRINUSE) {
            break;
        }
        usleep(200000);
    }
    if (!bound) {
        close(fd);
        pthread_mutex_lock(&g_shim_lock);
        g_dm_bridge_started = 0;
        pthread_mutex_unlock(&g_shim_lock);
        return NULL;
    }

    ALOGI("Started MCU->OAF DM bridge listener on @%s (fd=%d)",
          GW_OAF_DM_BRIDGE_SOCK_NAME, fd);

    uint8_t pkt[8u + GW_OAF_DM_BRIDGE_MAX_PAYLOAD];
    for (;;) {
        ssize_t n = recv(fd, pkt, sizeof(pkt), 0);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            ALOGE("MCU->OAF DM bridge recv() error errno=%d", errno);
            usleep(50000);
            continue;
        }
        uint8_t cmd_id = 0u;
        uint8_t channel = 0u;
        const uint8_t* payload = NULL;
        size_t payload_len = 0u;
        if (!gw_parse_dm_bridge_packet(pkt, (size_t)n, &cmd_id, &channel, &payload, &payload_len)) {
            ALOGE("MCU->OAF DM bridge ignored malformed datagram (n=%zd)", n);
            continue;
        }
        (void)send_oaf_dm_bridged_frame(channel, cmd_id, payload, payload_len);
    }
    return NULL;
}

static void ensure_dm_bridge_started(void) {
    int should_start = 0;
    pthread_mutex_lock(&g_shim_lock);
    if (!g_dm_bridge_started) {
        g_dm_bridge_started = 1;
        should_start = 1;
    }
    pthread_mutex_unlock(&g_shim_lock);
    if (!should_start) {
        return;
    }
    pthread_t tid;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    int prc = pthread_create(&tid, &attr, dm_bridge_listener_thread, NULL);
    pthread_attr_destroy(&attr);
    if (prc != 0) {
        ALOGE("MCU->OAF DM bridge pthread_create failed rc=%d", prc);
        pthread_mutex_lock(&g_shim_lock);
        g_dm_bridge_started = 0;
        pthread_mutex_unlock(&g_shim_lock);
    }
}

static void* dm_work_mode_reply_thread(void* arg) {
    gw_dm_reply_task_t* task = (gw_dm_reply_task_t*)arg;
    if (!task) {
        return NULL;
    }

    int slices = task->delay_ms / 10;
    if (slices < 1) {
        slices = 1;
    }
    /* Wait in 10 ms slices so active bursts finish first, aborting if connection resets. */
    for (int i = 0; i < slices; ++i) {
        usleep(10000);
        pthread_mutex_lock(&g_shim_lock);
        int alive = (g_bb15_conn_gen == task->gen &&
                     g_bb15_shadow_ready &&
                     (conn_uses_bb15_locked(task->conn_id) ||
                      conn_handed_off_locked(task->conn_id)));
        pthread_mutex_unlock(&g_shim_lock);
        if (!alive) {
            goto done;
        }
    }

    /* Wait until no app notifications are in flight on this conn_id (up to 2 s). */
    for (int i = 0; i < 200; ++i) {
        pthread_mutex_lock(&g_shim_lock);
        int alive = (g_bb15_conn_gen == task->gen &&
                     g_bb15_shadow_ready &&
                     (conn_uses_bb15_locked(task->conn_id) ||
                      conn_handed_off_locked(task->conn_id)));
        int busy = alive ? gatts_ind_q_has_conn_locked(task->conn_id) : 0;
        pthread_mutex_unlock(&g_shim_lock);
        if (!alive) {
            goto done;
        }
        if (!busy) {
            break;
        }
        usleep(10000);
    }

    (void)send_bb15_synthetic_frame_now(task->conn_id, task->gen,
                                        task->frame, task->frame_len, task->tag);

done:
    pthread_mutex_lock(&g_shim_lock);
    if (g_dm_wm_active_workers > 0) {
        g_dm_wm_active_workers--;
    }
    pthread_mutex_unlock(&g_shim_lock);
    free(task);
    return NULL;
}

static gw_dm_reply_task_t* maybe_prepare_dm_work_mode_reply_locked(int conn_id,
                                                                   const gw_byte_vec_t* vec) {
    if (g_dm_session_id == 0u || g_dm_session_conn_id != conn_id ||
        !vec || !vec->begin || vec->end <= vec->begin) {
        return NULL;
    }
    size_t total = (size_t)(vec->end - vec->begin);
    /* Minimum OAF data frame: 4 (len+lenCrc) + 4 (hdr2+0x00+0x23) + 2 (payloadCrc) = 10 B. */
    if (total < 10u || total > 256u) {
        return NULL;
    }
    const uint8_t* buf = vec->begin;
    uint16_t frame_len = read_be16(buf);
    if (frame_len < 4u || total != (size_t)frame_len + 6u) {
        return NULL;
    }
    if (oaf_crc16_arc(buf, 2u) != read_be16(buf + 2)) {
        return NULL;
    }
    const uint8_t* body = buf + 4;
    uint16_t hdr16 = read_be16(body);
    if ((hdr16 & 0x0003u) != 0u || (uint16_t)(hdr16 >> 2) != g_dm_session_id) {
        return NULL;
    }
    if (body[2] != 0x00u || body[3] != (uint8_t)GW_OAF_DM_CMD_WORK_MODE) {
        return NULL;
    }
    if (oaf_crc16_arc(body, frame_len) != read_be16(buf + 4 + frame_len)) {
        return NULL;
    }
    uint32_t req_f2 = 0u;
    if (!parse_pb_uint32_field2(body + 4, (size_t)frame_len - 4u, &req_f2)) {
        return NULL;
    }
    if (g_dm_wm_active_workers >= GW_MAX_DM_WM_WORKERS) {
        ALOGE("DM_WORK_MODE(35) worker limit reached (%d); skipping", g_dm_wm_active_workers);
        return NULL;
    }
    gw_dm_reply_task_t* task = (gw_dm_reply_task_t*)calloc(1u, sizeof(*task));
    if (!task) {
        return NULL;
    }
    g_dm_wm_resp_seq++;
    task->conn_id = conn_id;
    task->gen = g_bb15_conn_gen;
    task->delay_ms = 300;
    task->req_f2 = req_f2;
    task->resp_seq = g_dm_wm_resp_seq;
    task->session_id = g_dm_session_id;
    snprintf(task->tag, sizeof(task->tag), "DM_WORK_MODE(35) sess=%u seq=%u",
             (unsigned)task->session_id, (unsigned)task->resp_seq);
    task->frame_len = build_dm_work_mode_reply(task->frame, task->session_id,
                                               task->req_f2, task->resp_seq);
    g_dm_wm_active_workers++;
    ALOGI("Intercepted wear:devicemanager DM_WORK_MODE(35) (conn_id=%d, sess=%u, req_f2=%u -> resp_seq=%u)",
          conn_id, (unsigned)task->session_id, (unsigned)req_f2, (unsigned)task->resp_seq);
    return task;
}

static gw_dm_reply_task_t* maybe_prepare_bb15_sc_reject_locked(int conn_id,
                                                               const gw_byte_vec_t* vec) {
    if (!vec || !vec->begin || vec->end <= vec->begin) {
        return NULL;
    }
    size_t total = (size_t)(vec->end - vec->begin);
    if (total < 16u || total > 256u) {
        return NULL;
    }
    const uint8_t* buf = vec->begin;
    uint16_t frame_len = read_be16(buf);
    if (frame_len < 10u || total != (size_t)frame_len + 6u) {
        return NULL;
    }
    if (oaf_crc16_arc(buf, 2u) != read_be16(buf + 2)) {
        return NULL;
    }
    const uint8_t* body = buf + 4;
    if (body[0] != 0x00u || body[1] != 0x04u || body[2] != 0x01u) {
        return NULL; /* Not session-1 ServiceConnectionRequest */
    }
    if (oaf_crc16_arc(body, frame_len) != read_be16(buf + 4 + frame_len)) {
        return NULL;
    }
    /* Incoming SC req from phone: body[3..4]=watch localAgentId, body[5..6]=phone remoteAgentId */
    uint16_t watch_agent_id = read_be16(body + 3);
    uint16_t phone_agent_id = read_be16(body + 5);
    size_t semi = 0u;
    for (size_t i = 7u; i < (size_t)frame_len; ++i) {
        if (body[i] == (uint8_t)';') {
            semi = i;
            break;
        }
    }
    if (semi <= 7u || (semi - 7u) >= GW_MAX_BB15_PROFILE_LEN) {
        return NULL;
    }
    if (g_dm_wm_active_workers >= GW_MAX_DM_WM_WORKERS) {
        return NULL;
    }
    char prof[GW_MAX_BB15_PROFILE_LEN];
    size_t plen = semi - 7u;
    memcpy(prof, body + 7u, plen);
    prof[plen] = '\0';

    gw_dm_reply_task_t* task = (gw_dm_reply_task_t*)calloc(1u, sizeof(*task));
    if (!task) {
        return NULL;
    }
    task->conn_id = conn_id;
    task->gen = g_bb15_conn_gen;
    task->delay_ms = 30;
    snprintf(task->tag, sizeof(task->tag), "SC_REJECT(%s)", prof);
    task->frame_len = build_oaf_sc_reject_rsp(task->frame, phone_agent_id, watch_agent_id, prof);
    if (task->frame_len == 0u) {
        free(task);
        return NULL;
    }
    g_dm_wm_active_workers++;
    ALOGI("Rejecting post-handoff 0000bb15 SC req for '%s' (conn_id=%d, phone=%u, watch=%u) -> fallback to 0000aa15",
          prof, conn_id, (unsigned)phone_agent_id, (unsigned)watch_agent_id);
    return task;
}

static void dispatch_gatts_req_write(unsigned slot, int conn_id, int trans_id, const void* bda,
                                     int attr_handle, int offset, int need_rsp,
                                     int is_prep, void* value_vec) {
    bt_gatts_req_write_cb_fn orig_cb = NULL;
    bt_gatts_send_response_fn orig_send_rsp = NULL;
    gw_dm_reply_task_t* dm_task = NULL;
    void* fwd_value_vec = value_vec;
    uint8_t capex_q_buf[64];
    gw_byte_vec_t capex_q_vec;
    int fwd_handle = attr_handle;
    int swallow_bb15 = 0;
    int handoff_to_aa15 = 0;
    int synth_tid = 0;
    int ancs_notify = -1;
    uint32_t handoff_gen = 0u;

    pthread_mutex_lock(&g_shim_lock);
    if (g_orig_gatts_cb_valid) {
        orig_cb = (bt_gatts_req_write_cb_fn)(uintptr_t)g_orig_gatts_cb[slot];
    }
    if (attr_handle > 0 && attr_handle <= 0xffff) {
        uint16_t mapped = map_bb_to_aa_locked((uint16_t)attr_handle);
        if (mapped != 0u) {
            if (slot == BT_GATTS_CB_SLOT_REQ_WRITE_CHAR &&
                mapped == g_aa15_handles[4] &&
                !is_prep && offset == 0 && value_vec != NULL) {
                dm_task = maybe_prepare_dm_work_mode_reply_locked(conn_id,
                                                                  (const gw_byte_vec_t*)value_vec);
            }
            if (conn_handed_off_locked(conn_id)) {
                /* Once iOS switches to real 0000aa15, isolate 0000bb15 so unsubscribes/writes
                 * on 0000bb15 never tear down HeyAccessory's live 0000aa15 AP OAF session.
                 * If iOS sends a residual SC req on 0000bb15, explicitly reject it so iOS
                 * routes the service to 0000aa15 immediately instead of stalling. */
                swallow_bb15 = 1;
                orig_send_rsp = g_orig_gatts_send_response;
                if (!dm_task &&
                    slot == BT_GATTS_CB_SLOT_REQ_WRITE_CHAR &&
                    mapped == g_aa15_handles[4] &&
                    !is_prep && offset == 0 && value_vec != NULL) {
                    dm_task = maybe_prepare_bb15_sc_reject_locked(conn_id,
                                                                  (const gw_byte_vec_t*)value_vec);
                }
            } else {
                conn_set_bb15_locked(conn_id, 1, 0);
                bda_set_bb15_locked(bda, 1);
                if (need_rsp || is_prep) {
                    trans_record_bb15_locked(conn_id, trans_id, (uint16_t)attr_handle);
                }
                fwd_handle = (int)mapped;
                if (slot == BT_GATTS_CB_SLOT_REQ_WRITE_CHAR &&
                    mapped == g_aa15_handles[4] &&
                    !is_prep && offset == 0 && value_vec != NULL) {
                    size_t capex_q_len = 0u;
                    uint8_t orig_nrec = 0u;
                    if (maybe_filter_bb15_capex_query((const gw_byte_vec_t*)value_vec,
                                                      capex_q_buf, &capex_q_len, &orig_nrec)) {
                        capex_q_vec.begin = capex_q_buf;
                        capex_q_vec.end = capex_q_buf + capex_q_len;
                        capex_q_vec.end_cap = capex_q_buf + capex_q_len;
                        fwd_value_vec = &capex_q_vec;
                        ALOGI("Filtered 0000bb15 Capex Query (%u profiles -> wear:devicemanager only, conn_id=%d)",
                              (unsigned)orig_nrec, conn_id);
                    }
                }
            }
        } else if (g_aa15_handles[0] != 0u &&
                   (map_aa_to_bb_locked((uint16_t)attr_handle) != 0u ||
                    attr_handle == (int)g_aa15_handles[2] ||
                    attr_handle == (int)g_aa15_handles[4])) {
            int is_sub = 0;
            int is_unsub = 0;
            if (slot == BT_GATTS_CB_SLOT_REQ_WRITE_DESC &&
                attr_handle == (int)g_aa15_handles[2] &&
                !is_prep && offset == 0 && value_vec != NULL) {
                const gw_byte_vec_t* bv = (const gw_byte_vec_t*)value_vec;
                if (bv->begin && bv->end >= bv->begin + 2) {
                    if (bv->begin[0] != 0u || bv->begin[1] != 0u) {
                        is_sub = 1;
                    } else {
                        is_unsub = 1;
                    }
                }
            } else if (slot == BT_GATTS_CB_SLOT_REQ_WRITE_CHAR &&
                       attr_handle == (int)g_aa15_handles[4] &&
                       !is_prep && offset == 0 && value_vec != NULL) {
                snoop_aa15_oaf_locked(conn_id, (const gw_byte_vec_t*)value_vec, "rx", &ancs_notify);
            }
            if (is_sub || is_unsub) {
                if (g_aa15_dm_conn_id == conn_id) {
                    g_aa15_dm_session_id = 0;
                    g_aa15_dm_conn_id = -1;
                }
                if (g_aa15_health_conn_id == conn_id) {
                    g_aa15_health_session_id = 0;
                    g_aa15_health_conn_id = -1;
                }
                if (g_aa15_sports_conn_id == conn_id) {
                    g_aa15_sports_session_id = 0;
                    g_aa15_sports_conn_id = -1;
                }
                if (g_aa15_ancs_conn_id == conn_id) {
                    g_aa15_ancs_conn_id = -1;
                    ancs_notify = 0;
                }
            }
            if (is_sub && conn_uses_bb15_locked(conn_id)) {
                conn_set_bb15_locked(conn_id, 0, 0);
                bda_set_bb15_locked(bda, 0);
                conn_set_handed_off_locked(conn_id, 1);
                handoff_to_aa15 = 1;
                handoff_gen = g_bb15_conn_gen;
                synth_tid = 0x3f000000 | (trans_id & 0x00ffffff);
                g_aa15_handoff_in_progress = 1;
                g_aa15_handoff_disc_seen = 0;
                g_aa15_handoff_conn_id = conn_id;
                g_aa15_handoff_synth_tid = synth_tid;
                ALOGI("Seamless 0000bb15->0000aa15 handoff started (conn_id=%d, real_tid=%d, synth_tid=0x%x)",
                      conn_id, trans_id, synth_tid);
            } else {
                conn_set_bb15_locked(conn_id, 0, 0);
                bda_set_bb15_locked(bda, 0);
                if (is_unsub) {
                    conn_set_handed_off_locked(conn_id, 0);
                }
            }
        }
    }
    pthread_mutex_unlock(&g_shim_lock);

    if (ancs_notify >= 0) {
        notify_dcc_ancs_state(ancs_notify);
    }

    if (swallow_bb15) {
        if ((need_rsp || is_prep) && orig_send_rsp) {
            gw_btgatt_response_t rsp;
            memset(&rsp, 0, sizeof(rsp));
            rsp.handle = (uint16_t)attr_handle;
            rsp.offset = (uint16_t)offset;
            rsp.len = 0u;
            (void)orig_send_rsp(conn_id, trans_id, 0, &rsp);
        }
        char hex[49];
        size_t vlen = 0u;
        hex[0] = '\0';
        if (value_vec != NULL) {
            const gw_byte_vec_t* bv = (const gw_byte_vec_t*)value_vec;
            if (bv->begin != NULL && bv->end >= bv->begin) {
                vlen = (size_t)(bv->end - bv->begin);
                size_t show = vlen < 24u ? vlen : 24u;
                for (size_t i = 0; i < show; ++i) {
                    snprintf(hex + i * 2u, 3u, "%02X", bv->begin[i]);
                }
            }
        }
        ALOGI("Isolated post-handoff 0000bb15 write (conn_id=%d, hdl=%d, need_rsp=%d, dm35=%d, len=%zu, hex=%s)",
              conn_id, attr_handle, need_rsp, dm_task != NULL, vlen, hex);
    } else {
        if (handoff_to_aa15 && orig_cb) {
            /* 1. Synthesize iOS unsubscribe {0x00, 0x00} on bt_jni_thread so HeyAccessory
             * tears down the bridged 0000bb15 session and returns to Discovery state
             * while our shim swallows its sendResponse() and serverDisconnect(). */
            uint8_t unsub_bytes[2] = { 0x00u, 0x00u };
            gw_byte_vec_t unsub_vec = { unsub_bytes, unsub_bytes + 2, unsub_bytes + 2 };
            orig_cb(conn_id, synth_tid, bda, fwd_handle, 0, 1, 0, &unsub_vec);

            int disc_seen = 0;
            int waited_ms = 0;
            for (int i = 0; i < 80; ++i) {
                pthread_mutex_lock(&g_shim_lock);
                disc_seen = g_aa15_handoff_disc_seen;
                int alive = (g_bb15_conn_gen == handoff_gen && g_bb15_shadow_ready);
                pthread_mutex_unlock(&g_shim_lock);
                if (disc_seen || !alive) {
                    break;
                }
                usleep(5000);
                waited_ms += 5;
            }

            /* 2. Outward 0000bb15 teardown to iOS BEFORE 0000aa15 starts:
             * Send ServiceTerminationRequest for every open 0000bb15 session (especially
             * wear:devicemanager) + Capex UNINSTALL so iOS opens wear:devicemanager on
             * 0000aa15 instead of sending commandId=7 (SystemInfo) to dead 0000bb15. */
            gw_bb15_oaf_session_t term_sessions[GW_MAX_BB15_SESSIONS];
            unsigned term_count = 0u;
            uint8_t capex_rsp_copy[GW_MAX_BB15_CAPEX_BODY];
            size_t capex_rsp_copy_len = 0u;

            pthread_mutex_lock(&g_shim_lock);
            for (unsigned i = 0; i < GW_MAX_BB15_SESSIONS; ++i) {
                if (g_bb15_sessions[i].in_use && g_bb15_sessions[i].conn_id == conn_id) {
                    term_sessions[term_count++] = g_bb15_sessions[i];
                }
            }
            if (g_bb15_capex_rsp_conn_id == conn_id && g_bb15_capex_rsp_len > 0u &&
                g_bb15_capex_rsp_len <= sizeof(capex_rsp_copy)) {
                capex_rsp_copy_len = g_bb15_capex_rsp_len;
                memcpy(capex_rsp_copy, g_bb15_capex_rsp_body, capex_rsp_copy_len);
            }
            clear_bb15_oaf_state_locked(conn_id);
            if (g_dm_session_conn_id == conn_id) {
                g_dm_session_id = 0;
                g_dm_session_conn_id = -1;
                g_dm_wm_resp_seq = 0;
            }
            pthread_mutex_unlock(&g_shim_lock);

            int sent_cleanup = 0;
            for (unsigned i = 0; i < term_count; ++i) {
                uint8_t st_frame[128];
                size_t st_len = build_oaf_service_termination_req(
                    st_frame, term_sessions[i].remote_agent_id,
                    term_sessions[i].local_agent_id, term_sessions[i].profile);
                if (st_len > 0u) {
                    char tag[64];
                    snprintf(tag, sizeof(tag), "ServiceTermination(%s)", term_sessions[i].profile);
                    if (send_bb15_synthetic_frame_now(conn_id, handoff_gen,
                                                      st_frame, st_len, tag) == 0) {
                        sent_cleanup++;
                    }
                }
            }
            if (capex_rsp_copy_len > 0u) {
                uint8_t capex_frame[GW_MAX_BB15_CAPEX_BODY + 16u];
                size_t capex_len = build_oaf_capex_uninstall_from_rsp(
                    capex_frame, capex_rsp_copy, capex_rsp_copy_len);
                if (capex_len > 0u) {
                    if (send_bb15_synthetic_frame_now(conn_id, handoff_gen, capex_frame,
                                                      capex_len, "CapexUninstall(dm)") == 0) {
                        sent_cleanup++;
                    }
                }
            }

            if (disc_seen || sent_cleanup > 0) {
                usleep(sent_cleanup > 0 ? 50000 : 30000);
            }
            pthread_mutex_lock(&g_shim_lock);
            g_aa15_handoff_in_progress = 0;
            g_aa15_handoff_disc_seen = 0;
            g_aa15_handoff_conn_id = -1;
            g_aa15_handoff_synth_tid = 0;
            pthread_mutex_unlock(&g_shim_lock);
            ALOGI("Seamless 0000bb15->0000aa15 handoff ready (conn_id=%d, disc_seen=%d, waited=%dms, bb15_cleanup=%d) -> forwarding real 0000aa15 subscribe",
                  conn_id, disc_seen, waited_ms, sent_cleanup);
        }

        if (orig_cb) {
            orig_cb(conn_id, trans_id, bda, fwd_handle, offset, need_rsp, is_prep, fwd_value_vec);
        }
    }

    if (dm_task) {
        pthread_t tid;
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        int prc = pthread_create(&tid, &attr, dm_work_mode_reply_thread, dm_task);
        pthread_attr_destroy(&attr);
        if (prc != 0) {
            ALOGE("%s pthread_create failed rc=%d", dm_task->tag, prc);
            pthread_mutex_lock(&g_shim_lock);
            if (g_dm_wm_active_workers > 0) {
                g_dm_wm_active_workers--;
            }
            pthread_mutex_unlock(&g_shim_lock);
            free(dm_task);
        }
    }
}

static void shim_gatts_req_write_char_cb(int conn_id, int trans_id, const void* bda,
                                         int attr_handle, int offset, int need_rsp,
                                         int is_prep, void* value_vec) {
    dispatch_gatts_req_write(BT_GATTS_CB_SLOT_REQ_WRITE_CHAR,
                             conn_id, trans_id, bda, attr_handle, offset,
                             need_rsp, is_prep, value_vec);
}

static void shim_gatts_req_write_desc_cb(int conn_id, int trans_id, const void* bda,
                                         int attr_handle, int offset, int need_rsp,
                                         int is_prep, void* value_vec) {
    dispatch_gatts_req_write(BT_GATTS_CB_SLOT_REQ_WRITE_DESC,
                             conn_id, trans_id, bda, attr_handle, offset,
                             need_rsp, is_prep, value_vec);
}

static void shim_gatts_rsp_confirm_cb(int status, int handle) {
    bt_gatts_rsp_confirm_cb_fn orig_cb = NULL;
    int fwd_handle = handle;

    pthread_mutex_lock(&g_shim_lock);
    if (g_orig_gatts_cb_valid) {
        orig_cb = (bt_gatts_rsp_confirm_cb_fn)(uintptr_t)
            g_orig_gatts_cb[BT_GATTS_CB_SLOT_RSP_CONFIRM];
    }
    if (handle > 0 && handle <= 0xffff) {
        uint16_t mapped = map_bb_to_aa_locked((uint16_t)handle);
        if (mapped != 0u) {
            fwd_handle = (int)mapped;
        }
    }
    pthread_mutex_unlock(&g_shim_lock);

    if (orig_cb) {
        orig_cb(status, fwd_handle);
    }
}

static void shim_gatts_indication_sent_cb(int conn_id, int status) {
    bt_gatts_indication_sent_cb_fn orig_cb = NULL;
    int swallow = 0;

    pthread_mutex_lock(&g_shim_lock);
    if (g_orig_gatts_cb_valid) {
        orig_cb = (bt_gatts_indication_sent_cb_fn)(uintptr_t)
            g_orig_gatts_cb[BT_GATTS_CB_SLOT_INDICATION_SENT];
    }
    int is_synth = 0;
    if (gatts_ind_q_pop_conn_locked(conn_id, &is_synth) && is_synth) {
        swallow = 1;
    }
    pthread_mutex_unlock(&g_shim_lock);

    if (swallow) {
        ALOGI("Synthetic OAF indication_sent_cb swallowed (conn_id=%d, status=%d)",
              conn_id, status);
        return;
    }
    if (orig_cb) {
        orig_cb(conn_id, status);
    }
}

static int shim_gatt_init(const void* callbacks) {
    bt_gatt_init_fn orig_init = NULL;
    const void* pass_cb = callbacks;
    uint32_t caller_cb_sz = 0u;

    pthread_mutex_lock(&g_shim_lock);
    orig_init = g_orig_gatt_init;
    reset_bb15_shadow_locked();
    if (callbacks) {
        const uint32_t* cb_words = (const uint32_t*)callbacks;
        caller_cb_sz = cb_words[0];
        /* Android 11 / OPPO libbluetooth_jni_oppo.so passes 16 B (4 words:
         * {size=16, client, server, scanner}); copy full caller struct so
         * client & scanner pointers remain intact while wrapping server. */
        if (caller_cb_sz >= AOSP_GATT_CB_MIN_WORDS * sizeof(uint32_t) &&
            caller_cb_sz <= GW_MAX_GATT_CB_WORDS * sizeof(uint32_t) &&
            (caller_cb_sz % sizeof(uint32_t)) == 0u &&
            cb_words[2] != 0u) {
            const uint32_t* orig_srv_cb = (const uint32_t*)(uintptr_t)cb_words[2];
            memset(g_shim_gatt_cb, 0, sizeof(g_shim_gatt_cb));
            memcpy(g_shim_gatt_cb, cb_words, caller_cb_sz);
            memcpy(g_orig_gatts_cb, orig_srv_cb, AOSP_GATT_SERVER_CB_WORDS * sizeof(uint32_t));
            memcpy(g_shim_gatts_cb, orig_srv_cb, AOSP_GATT_SERVER_CB_WORDS * sizeof(uint32_t));

            g_shim_gatts_cb[BT_GATTS_CB_SLOT_CONNECTION] =
                (uint32_t)(uintptr_t)&shim_gatts_connection_cb;
            g_shim_gatts_cb[BT_GATTS_CB_SLOT_SERVICE_ADDED] =
                (uint32_t)(uintptr_t)&shim_gatts_service_added_cb;
            g_shim_gatts_cb[BT_GATTS_CB_SLOT_SERVICE_STOPPED] =
                (uint32_t)(uintptr_t)&shim_gatts_service_stopped_cb;
            g_shim_gatts_cb[BT_GATTS_CB_SLOT_SERVICE_DELETED] =
                (uint32_t)(uintptr_t)&shim_gatts_service_deleted_cb;
            g_shim_gatts_cb[BT_GATTS_CB_SLOT_REQ_READ_CHAR] =
                (uint32_t)(uintptr_t)&shim_gatts_req_read_char_cb;
            g_shim_gatts_cb[BT_GATTS_CB_SLOT_REQ_READ_DESC] =
                (uint32_t)(uintptr_t)&shim_gatts_req_read_desc_cb;
            g_shim_gatts_cb[BT_GATTS_CB_SLOT_REQ_WRITE_CHAR] =
                (uint32_t)(uintptr_t)&shim_gatts_req_write_char_cb;
            g_shim_gatts_cb[BT_GATTS_CB_SLOT_REQ_WRITE_DESC] =
                (uint32_t)(uintptr_t)&shim_gatts_req_write_desc_cb;
            g_shim_gatts_cb[BT_GATTS_CB_SLOT_RSP_CONFIRM] =
                (uint32_t)(uintptr_t)&shim_gatts_rsp_confirm_cb;
            g_shim_gatts_cb[BT_GATTS_CB_SLOT_INDICATION_SENT] =
                (uint32_t)(uintptr_t)&shim_gatts_indication_sent_cb;

            g_shim_gatt_cb[2] = (uint32_t)(uintptr_t)&g_shim_gatts_cb[0];
            g_orig_gatts_cb_valid = 1;
            pass_cb = &g_shim_gatt_cb[0];
        }
    }
    pthread_mutex_unlock(&g_shim_lock);

    if (!orig_init) {
        return 1; /* BT_STATUS_FAIL */
    }
    ALOGI("shim_gatt_init wrapping btgatt_server_callbacks_t (caller=%uB, hooked=%d)",
          (unsigned)caller_cb_sz, pass_cb == (const void*)&g_shim_gatt_cb[0]);
    int rc = orig_init(pass_cb);
    if (rc == 0) {
        ensure_dm_bridge_started();
    }
    return rc;
}

static void shim_gatt_cleanup(void) {
    bt_gatt_cleanup_fn orig_cleanup = NULL;
    int notify_ancs_off = 0;
    pthread_mutex_lock(&g_shim_lock);
    orig_cleanup = g_orig_gatt_cleanup;
    pthread_mutex_unlock(&g_shim_lock);

    if (orig_cleanup) {
        orig_cleanup();
    }

    pthread_mutex_lock(&g_shim_lock);
    if (g_aa15_ancs_conn_id >= 0) {
        notify_ancs_off = 1;
    }
    reset_bb15_shadow_locked();
    g_orig_gatts_cb_valid = 0;
    memset(g_orig_gatts_cb, 0, sizeof(g_orig_gatts_cb));
    pthread_mutex_unlock(&g_shim_lock);

    if (notify_ancs_off) {
        notify_dcc_ancs_state(0);
    }
}

static int shim_gatts_unregister_server(int server_if) {
    bt_gatts_unregister_server_fn orig_fn = NULL;
    int notify_ancs_off = 0;
    pthread_mutex_lock(&g_shim_lock);
    orig_fn = g_orig_gatts_unregister_server;
    if (server_if == g_aa15_server_if) {
        if (g_aa15_ancs_conn_id >= 0) {
            notify_ancs_off = 1;
        }
        reset_bb15_shadow_locked();
    }
    pthread_mutex_unlock(&g_shim_lock);

    if (notify_ancs_off) {
        notify_dcc_ancs_state(0);
    }
    if (!orig_fn) {
        return 1;
    }
    return orig_fn(server_if);
}

static int shim_gatts_disconnect(int server_if, const void* bda, int conn_id) {
    bt_gatts_disconnect_fn orig_fn = NULL;
    int swallow = 0;

    pthread_mutex_lock(&g_shim_lock);
    orig_fn = g_orig_gatts_disconnect;
    if (g_aa15_handoff_in_progress &&
        server_if == g_aa15_server_if &&
        conn_id == g_aa15_handoff_conn_id) {
        g_aa15_handoff_disc_seen = 1;
        swallow = 1;
    }
    pthread_mutex_unlock(&g_shim_lock);

    if (swallow) {
        ALOGI("Swallowed HeyAccessory serverDisconnect during 0000bb15->0000aa15 handoff (server_if=%d, conn_id=%d)",
              server_if, conn_id);
        return 0;
    }
    if (!orig_fn) {
        return 1;
    }
    return orig_fn(server_if, bda, conn_id);
}

static int shim_gatts_stop_service(int server_if, int service_handle) {
    bt_gatts_stop_service_fn orig_fn = NULL;
    uint16_t bb_srvc_hdl = 0u;

    pthread_mutex_lock(&g_shim_lock);
    orig_fn = g_orig_gatts_stop_service;
    if (g_bb15_shadow_ready && server_if == g_aa15_server_if &&
        service_handle == (int)g_aa15_handles[0]) {
        bb_srvc_hdl = g_bb15_handles[0];
    }
    pthread_mutex_unlock(&g_shim_lock);

    if (!orig_fn) {
        return 1;
    }
    int rc = orig_fn(server_if, service_handle);
    if (bb_srvc_hdl != 0u) {
        (void)orig_fn(server_if, (int)bb_srvc_hdl);
    }
    return rc;
}

static int shim_gatts_delete_service(int server_if, int service_handle) {
    bt_gatts_delete_service_fn orig_fn = NULL;
    uint16_t bb_srvc_hdl = 0u;
    int notify_ancs_off = 0;

    pthread_mutex_lock(&g_shim_lock);
    orig_fn = g_orig_gatts_delete_service;
    if (server_if == g_aa15_server_if && service_handle == (int)g_aa15_handles[0]) {
        if (g_bb15_shadow_ready && g_bb15_handles[0] != 0u) {
            bb_srvc_hdl = g_bb15_handles[0];
            g_bb15_shadow_deleting_hdl = bb_srvc_hdl;
        } else if (g_bb15_shadow_pending) {
            g_bb15_shadow_cancel_on_add = 1;
        }
        g_bb15_shadow_ready = 0;
        memset(g_bb15_conns, 0, sizeof(g_bb15_conns));
        g_bb15_conn_cursor = 0;
        memset(g_bb15_handed_off_conns, 0, sizeof(g_bb15_handed_off_conns));
        g_bb15_handed_off_cursor = 0;
        memset(g_bb15_trans, 0, sizeof(g_bb15_trans));
        g_bb15_trans_cursor = 0;
        g_aa15_handoff_in_progress = 0;
        g_aa15_handoff_disc_seen = 0;
        g_aa15_handoff_conn_id = -1;
        g_aa15_handoff_synth_tid = 0;
        g_dm_session_id = 0;
        g_dm_session_conn_id = -1;
        g_dm_wm_resp_seq = 0;
        g_aa15_dm_session_id = 0;
        g_aa15_dm_conn_id = -1;
        g_aa15_health_session_id = 0;
        g_aa15_health_conn_id = -1;
        g_aa15_sports_session_id = 0;
        g_aa15_sports_conn_id = -1;
        if (g_aa15_ancs_conn_id >= 0) {
            g_aa15_ancs_conn_id = -1;
            notify_ancs_off = 1;
        }
        clear_bb15_oaf_state_locked(-1);
        g_bb15_conn_gen++;
        gatts_ind_q_clear_locked();
    }
    pthread_mutex_unlock(&g_shim_lock);

    if (notify_ancs_off) {
        notify_dcc_ancs_state(0);
    }
    if (!orig_fn) {
        return 1;
    }
    int rc = orig_fn(server_if, service_handle);
    if (bb_srvc_hdl != 0u) {
        (void)orig_fn(server_if, (int)bb_srvc_hdl);
    }
    return rc;
}

static int shim_gatts_send_indication(int server_if, int attribute_handle, int conn_id,
                                      int confirm, void* value_vec) {
    bt_gatts_send_indication_fn orig_fn = NULL;
    int fwd_handle = attribute_handle;
    int tracked = 0;
    int ancs_notify = -1;

    pthread_mutex_lock(&g_gatts_ind_call_lock);
    pthread_mutex_lock(&g_shim_lock);
    orig_fn = g_orig_gatts_send_indication;
    if (server_if == g_aa15_server_if &&
        attribute_handle > 0 && attribute_handle <= 0xffff) {
        if (g_bb15_shadow_ready && conn_uses_bb15_locked(conn_id)) {
            uint16_t mapped = map_aa_to_bb_locked((uint16_t)attribute_handle);
            if (mapped != 0u) {
                if (attribute_handle == (int)g_aa15_handles[1] && value_vec != NULL) {
                    snoop_bb15_outgoing_oaf_locked(conn_id, (const gw_byte_vec_t*)value_vec);
                }
                fwd_handle = (int)mapped;
                gatts_ind_q_push_locked(conn_id, 0);
                tracked = 1;
            }
        } else if (g_aa15_handles[1] != 0u && attribute_handle == (int)g_aa15_handles[1]) {
            if (value_vec != NULL) {
                snoop_aa15_oaf_locked(conn_id, (const gw_byte_vec_t*)value_vec, "tx", &ancs_notify);
            }
            gatts_ind_q_push_locked(conn_id, 0);
            tracked = 1;
        } else if (g_bb15_shadow_ready && conn_handed_off_locked(conn_id)) {
            gatts_ind_q_push_locked(conn_id, 0);
            tracked = 1;
        }
    }
    pthread_mutex_unlock(&g_shim_lock);

    int rc = 1;
    if (orig_fn) {
        rc = orig_fn(server_if, fwd_handle, conn_id, confirm, value_vec);
    }
    if (tracked && rc != 0) {
        pthread_mutex_lock(&g_shim_lock);
        gatts_ind_q_remove_last_locked(conn_id, 0);
        pthread_mutex_unlock(&g_shim_lock);
    }
    pthread_mutex_unlock(&g_gatts_ind_call_lock);

    if (ancs_notify >= 0) {
        notify_dcc_ancs_state(ancs_notify);
    }
    return rc;
}

static int shim_gatts_send_response(int conn_id, int trans_id, int status,
                                    const gw_btgatt_response_t* response) {
    bt_gatts_send_response_fn orig_fn = NULL;
    uint16_t orig_bb_handle = 0u;
    int remap = 0;
    int swallow = 0;

    pthread_mutex_lock(&g_shim_lock);
    orig_fn = g_orig_gatts_send_response;
    if (g_aa15_handoff_in_progress &&
        conn_id == g_aa15_handoff_conn_id &&
        trans_id == g_aa15_handoff_synth_tid) {
        swallow = 1;
    } else if (trans_take_bb15_locked(conn_id, trans_id, &orig_bb_handle) && orig_bb_handle != 0u) {
        remap = 1;
    }
    pthread_mutex_unlock(&g_shim_lock);

    if (swallow) {
        ALOGI("Swallowed synthetic unsubscribe send_response (conn_id=%d, synth_tid=0x%x)",
              conn_id, trans_id);
        return 0;
    }
    if (!orig_fn) {
        return 1;
    }
    if (remap && response != NULL) {
        gw_btgatt_response_t copy;
        memcpy(&copy, response, sizeof(copy));
        copy.handle = orig_bb_handle;
        return orig_fn(conn_id, trans_id, status, &copy);
    }
    return orig_fn(conn_id, trans_id, status, response);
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
                    if (i == 0 && el->type == BTGATT_DB_PRIMARY_SERVICE) {
                        svc_uuid16 = uuid16_from_bt_base(el->uuid);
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
    g_mcu_ping_seq = 0;
    reset_bb15_shadow_locked();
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

                    if (orig_gatt[BT_GATT_IFACE_SLOT_INIT] != 0u) {
                        g_orig_gatt_init =
                            (bt_gatt_init_fn)(uintptr_t)orig_gatt[BT_GATT_IFACE_SLOT_INIT];
                        g_gatt_iface[BT_GATT_IFACE_SLOT_INIT] =
                            (uint32_t)(uintptr_t)&shim_gatt_init;
                    }
                    if (orig_gatt[BT_GATT_IFACE_SLOT_CLEANUP] != 0u) {
                        g_orig_gatt_cleanup =
                            (bt_gatt_cleanup_fn)(uintptr_t)orig_gatt[BT_GATT_IFACE_SLOT_CLEANUP];
                        g_gatt_iface[BT_GATT_IFACE_SLOT_CLEANUP] =
                            (uint32_t)(uintptr_t)&shim_gatt_cleanup;
                    }
                    if (orig_server[BT_GATTS_SLOT_UNREGISTER_SERVER] != 0u) {
                        g_orig_gatts_unregister_server = (bt_gatts_unregister_server_fn)(uintptr_t)
                            orig_server[BT_GATTS_SLOT_UNREGISTER_SERVER];
                        g_gatt_server_iface[BT_GATTS_SLOT_UNREGISTER_SERVER] =
                            (uint32_t)(uintptr_t)&shim_gatts_unregister_server;
                    }
                    if (orig_server[BT_GATTS_SLOT_DISCONNECT] != 0u) {
                        g_orig_gatts_disconnect = (bt_gatts_disconnect_fn)(uintptr_t)
                            orig_server[BT_GATTS_SLOT_DISCONNECT];
                        g_gatt_server_iface[BT_GATTS_SLOT_DISCONNECT] =
                            (uint32_t)(uintptr_t)&shim_gatts_disconnect;
                    }
                    g_orig_gatts_add_service =
                        (bt_gatts_add_service_fn)(uintptr_t)orig_server[BT_GATTS_SLOT_ADD_SERVICE];
                    g_gatt_server_iface[BT_GATTS_SLOT_ADD_SERVICE] =
                        (uint32_t)(uintptr_t)&shim_gatts_add_service;
                    if (orig_server[BT_GATTS_SLOT_STOP_SERVICE] != 0u) {
                        g_orig_gatts_stop_service = (bt_gatts_stop_service_fn)(uintptr_t)
                            orig_server[BT_GATTS_SLOT_STOP_SERVICE];
                        g_gatt_server_iface[BT_GATTS_SLOT_STOP_SERVICE] =
                            (uint32_t)(uintptr_t)&shim_gatts_stop_service;
                    }
                    if (orig_server[BT_GATTS_SLOT_DELETE_SERVICE] != 0u) {
                        g_orig_gatts_delete_service = (bt_gatts_delete_service_fn)(uintptr_t)
                            orig_server[BT_GATTS_SLOT_DELETE_SERVICE];
                        g_gatt_server_iface[BT_GATTS_SLOT_DELETE_SERVICE] =
                            (uint32_t)(uintptr_t)&shim_gatts_delete_service;
                    }
                    if (orig_server[BT_GATTS_SLOT_SEND_INDICATION] != 0u) {
                        g_orig_gatts_send_indication = (bt_gatts_send_indication_fn)(uintptr_t)
                            orig_server[BT_GATTS_SLOT_SEND_INDICATION];
                        g_gatt_server_iface[BT_GATTS_SLOT_SEND_INDICATION] =
                            (uint32_t)(uintptr_t)&shim_gatts_send_indication;
                    }
                    if (orig_server[BT_GATTS_SLOT_SEND_RESPONSE] != 0u) {
                        g_orig_gatts_send_response = (bt_gatts_send_response_fn)(uintptr_t)
                            orig_server[BT_GATTS_SLOT_SEND_RESPONSE];
                        g_gatt_server_iface[BT_GATTS_SLOT_SEND_RESPONSE] =
                            (uint32_t)(uintptr_t)&shim_gatts_send_response;
                    }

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
