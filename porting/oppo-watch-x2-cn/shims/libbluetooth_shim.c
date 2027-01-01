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
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/system_properties.h>
#include <sys/un.h>
#include <unistd.h>
#include <time.h>

#define LOG_TAG "gw_bt_shim"
#ifndef ANDROID_LOG_WARN
#define ANDROID_LOG_WARN 5
#endif
#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define ALOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)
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
#define BT_GATT_IFACE_SLOT_ADVERTISER       6u

#define BLE_ADV_VTABLE_SLOT_UNREGISTER      7u
#define BLE_ADV_VTABLE_SLOT_START_SET       9u
#define GW_MAX_A319_ADV_WORKERS             8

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
#define GW_MAX_GATTS_IND_QUEUE              128u /* room for all pre-delimiter notifications */
#define GW_MAX_DM_WM_WORKERS                8
#define GW_OAF_DM_CMD_WORK_MODE             0x23u
#define GW_OAF_DM_WORK_MODE_SMART           1u
#define GW_MAX_BB15_SESSIONS                8u
#define GW_MAX_BB15_PROFILE_LEN             64u
#define GW_MAX_BB15_CAPEX_BODY              384u
#define GW_OAF_SC_REJECT_STATUS             0x04u
#define GW_OAF_DM_BRIDGE_SOCK_NAME          "gw_oww251_oaf_dm_bridge"
#define GW_DCC_EVENTS_SOCK_NAME             "gw_oww251_dcc_events"
#define GW_DCC_EVENT_TYPE_ANCS              1u
#define GW_DCC_EVENT_TYPE_OAF_LINK          4u
#define GW_OAF_DM_BRIDGE_MAX_PAYLOAD        16364u
#define GW_OAF_INBOUND_REQ_MAX_PAYLOAD      2040u
#define GW_OAF_BLE_MAX_UNFRAG_PAYLOAD       480u
#define GW_OAF_FRAG_NONE                    0u
#define GW_OAF_FRAG_FIRST                   1u
#define GW_OAF_FRAG_MIDDLE                  2u
#define GW_OAF_FRAG_LAST                    3u
#define GW_OAF_BRIDGE_CHAN_DM               0u
#define GW_OAF_BRIDGE_CHAN_HEALTH           1u
#define GW_OAF_BRIDGE_CHAN_SPORTS           2u
#define GW_OAF_BRIDGE_CHAN_OOBE             3u
#define GW_OAF_DM_CMD_PERM_NOTIFY_AP        100u
#define GW_OAF_DM_CMD_PERM_NOTIFY_MCU       106u
#define GW_OAF_DM_CMD_REQ_APP_PERM          142u
#define GW_OAF_PENDING_Q_CAP                16u
#define GW_OAF_PENDING_Q_TTL_MS             300000LL
#define GW_MAX_OAF_FLUSH_WORKERS            4
#define GW_MAX_SHADOW_RFCOMM_RETRIES        5u
#define GW_BTSOCK_RFCOMM                    1
#define GW_MAX_BTSOCK_IFACE_WORDS           16u
#define GW_BTSOCK_SLOT_LISTEN               1u
#define GW_BTSOCK_SLOT_CONNECT              2u
#define GW_MAX_RFCOMM_PROXIES               4u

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

/* Exact AOSP 11 ARM32 AdvertiseParameters (20 B, verified against libbluetooth_jni_oppo.so 0x20c20). */
typedef struct {
    uint16_t advertising_event_properties;
    uint16_t _pad0;
    uint32_t min_interval;
    uint32_t max_interval;
    uint8_t  channel_map;
    int8_t   tx_power;
    uint8_t  primary_advertising_phy;
    uint8_t  secondary_advertising_phy;
    uint8_t  scan_request_notification_enable;
    uint8_t  _pad1[3];
} gw_ble_adv_params_t;

_Static_assert(sizeof(gw_ble_adv_params_t) == 20, "AdvertiseParameters size must be 20");
_Static_assert(__builtin_offsetof(gw_ble_adv_params_t, min_interval) == 4, "min_interval offset");
_Static_assert(__builtin_offsetof(gw_ble_adv_params_t, max_interval) == 8, "max_interval offset");
_Static_assert(__builtin_offsetof(gw_ble_adv_params_t, channel_map) == 12, "channel_map offset");
_Static_assert(__builtin_offsetof(gw_ble_adv_params_t, tx_power) == 13, "tx_power offset");
_Static_assert(__builtin_offsetof(gw_ble_adv_params_t, primary_advertising_phy) == 14, "primary_phy offset");
_Static_assert(__builtin_offsetof(gw_ble_adv_params_t, secondary_advertising_phy) == 15, "secondary_phy offset");
_Static_assert(__builtin_offsetof(gw_ble_adv_params_t, scan_request_notification_enable) == 16, "scan_req offset");

/* Exact AOSP 11 ARM32 PeriodicAdvertisingParameters (8 B, verified against libbluetooth_jni_oppo.so). */
typedef struct {
    uint8_t  enable;
    uint8_t  _pad0;
    uint16_t min_interval;
    uint16_t max_interval;
    uint16_t periodic_advertising_properties;
} gw_ble_periodic_params_t;

_Static_assert(sizeof(gw_ble_periodic_params_t) == 8, "PeriodicAdvertisingParameters size must be 8");

/* Exact AOSP 11 libchrome base::CallbackBase / BindStateBase layout (verified in libchrome.so 0x6a518). */
typedef struct {
    void* bind_state;
} gw_base_callback_t;

typedef struct {
    uint32_t ref_count;
    void (*polymorphic_invoke)(void);
    void (*destructor)(const void*);
    int  (*query_cancellation_traits)(const void*);
    uint32_t gen;
    uint32_t retry;
    void (*free_fn)(void*);
    uint32_t is_low_power;
} gw_adv_bind_state_t;

_Static_assert(sizeof(gw_adv_bind_state_t) == 32, "gw_adv_bind_state_t size must be 32");

typedef void (*libchrome_bind_state_ctor_fn)(void* self, void (*invoke)(void), void (*dtor)(const void*));
typedef void (*libchrome_cb_dtor_fn)(gw_base_callback_t* self);
typedef void (*ble_adv_unregister_fn)(void* self, uint8_t advertiser_id);
typedef void (*ble_adv_start_set_fn)(
    void* self,
    gw_base_callback_t* start_cb,
    gw_ble_adv_params_t params,
    gw_byte_vec_t* adv_data,
    gw_byte_vec_t* scan_resp,
    gw_ble_periodic_params_t periodic_params,
    gw_byte_vec_t* periodic_data,
    uint16_t duration,
    uint8_t max_ext_adv_events,
    gw_base_callback_t* timeout_cb);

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
/* Serializes synthetic multi-piece SC_REJECT waits without stalling other GATT connections. */
static pthread_mutex_t g_synth_reject_lock = PTHREAD_MUTEX_INITIALIZER;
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

typedef int (*btsock_listen_fn)(int type, const char* service_name,
                                const uint8_t* service_uuid, int channel,
                                int* sock_fd, int flags, int calling_uid);
typedef int (*btsock_connect_fn)(const uint8_t* bd_addr, int type,
                                 const uint8_t* uuid, int channel,
                                 int* sock_fd, int flags, int calling_uid);

static uint32_t g_btsock_iface[GW_MAX_BTSOCK_IFACE_WORDS];
static btsock_listen_fn g_orig_btsock_listen = NULL;
static btsock_connect_fn g_orig_btsock_connect = NULL;
static int g_btsock_ready = 0;

/* BEGIN GW_V045_HOST_TESTABLE_BT_LINK_HEALTH */
#define GW_BT_LINK_STALE_TX_COUNT_MIN   3u
#define GW_BT_LINK_STALE_TX_TIMEOUT_MS  45000LL
#define GW_BT_LINK_MAX_CONSEC_TX_ERRS   2u

typedef struct {
    int64_t  last_rx_ms;
    int64_t  first_unanswered_tx_ms;
    uint32_t unanswered_tx_count;
    uint32_t consecutive_tx_errors;
} gw_bt_link_health_t;

static inline void gw_bt_link_health_reset(gw_bt_link_health_t* h, int64_t now_ms) {
    if (!h) return;
    h->last_rx_ms = now_ms;
    h->first_unanswered_tx_ms = 0;
    h->unanswered_tx_count = 0u;
    h->consecutive_tx_errors = 0u;
}

static inline void gw_bt_link_on_rx(gw_bt_link_health_t* h, int64_t now_ms) {
    if (!h) return;
    h->last_rx_ms = now_ms;
    h->first_unanswered_tx_ms = 0;
    h->unanswered_tx_count = 0u;
    h->consecutive_tx_errors = 0u;
}

/* Returns 1 if the link is already confirmed stale/dead and should be torn down for reconnect. */
static inline int gw_bt_link_is_stale(const gw_bt_link_health_t* h, int64_t now_ms) {
    if (!h) return 0;
    if (h->consecutive_tx_errors >= GW_BT_LINK_MAX_CONSEC_TX_ERRS) {
        return 1;
    }
    if (h->unanswered_tx_count >= GW_BT_LINK_STALE_TX_COUNT_MIN &&
        h->first_unanswered_tx_ms > 0 &&
        (now_ms - h->first_unanswered_tx_ms) >= GW_BT_LINK_STALE_TX_TIMEOUT_MS) {
        return 1;
    }
    return 0;
}

static inline int gw_bt_link_on_tx(gw_bt_link_health_t* h, int64_t now_ms, int tx_ok) {
    if (!h) return 0;
    if (!tx_ok) {
        h->consecutive_tx_errors++;
    } else {
        h->consecutive_tx_errors = 0u;
        if (h->first_unanswered_tx_ms == 0) {
            h->first_unanswered_tx_ms = now_ms;
        }
        if (h->unanswered_tx_count < 0xffffffffu) {
            h->unanswered_tx_count++;
        }
    }
    return gw_bt_link_is_stale(h, now_ms);
}

/* Returns -1 (infinite poll -> zero overnight wakeups!) when idle or < 3 unanswered TX frames;
 * returns finite remaining timeout ONLY when active outbound OAF traffic goes unanswered. */
static inline int gw_bt_link_poll_timeout_ms(const gw_bt_link_health_t* h, int64_t now_ms) {
    if (!h || h->unanswered_tx_count < GW_BT_LINK_STALE_TX_COUNT_MIN ||
        h->first_unanswered_tx_ms <= 0) {
        return -1;
    }
    int64_t elapsed = now_ms - h->first_unanswered_tx_ms;
    if (elapsed >= GW_BT_LINK_STALE_TX_TIMEOUT_MS) {
        return 1000;
    }
    int64_t rem = GW_BT_LINK_STALE_TX_TIMEOUT_MS - elapsed;
    if (rem < 1000LL) rem = 1000LL;
    if (rem > GW_BT_LINK_STALE_TX_TIMEOUT_MS) rem = GW_BT_LINK_STALE_TX_TIMEOUT_MS;
    return (int)rem;
}
/* END GW_V045_HOST_TESTABLE_BT_LINK_HEALTH */

/* BEGIN GW_V054_HOST_TESTABLE_RFCOMM_HANDOFF */
static inline int gw_rfcomm_bda_matches(int has_a, const uint8_t a[6],
                                        const uint8_t* b) {
    if (!b || !has_a) {
        return 1;
    }
    return memcmp(a, b, 6u) == 0;
}

static inline int gw_rfcomm_proxy_needs_bb15_detach(int in_use, int alive,
                                                    int is_bb15, int detached_mcu,
                                                    int app_fd, int has_bda,
                                                    const uint8_t bda[6],
                                                    const uint8_t* incoming_bda) {
    if (!in_use || !alive || !is_bb15 || detached_mcu || app_fd < 0) {
        return 0;
    }
    return gw_rfcomm_bda_matches(has_bda, bda, incoming_bda);
}

static inline int gw_rfcomm_proxy_blocks_bb15_attach(int in_use, int alive,
                                                     int is_bb15, int detached_mcu,
                                                     int app_fd, int has_bda,
                                                     const uint8_t bda[6],
                                                     const uint8_t* incoming_bda) {
    if (!in_use || !alive || is_bb15 || detached_mcu || app_fd < 0) {
        return 0;
    }
    return gw_rfcomm_bda_matches(has_bda, bda, incoming_bda);
}

static inline int gw_rfcomm_proxy_priority(int is_bb15, int detached_mcu,
                                           uint64_t gen, uint64_t preferred_gen) {
    if (preferred_gen != 0u && gen == preferred_gen) {
        return 4;
    }
    if (!detached_mcu && !is_bb15) {
        return 3; /* live AP a49eaa15 attached to HeyAccessory */
    }
    if (!detached_mcu) {
        return 2; /* pre-handoff shadow a49ebb15 attached to HeyAccessory */
    }
    return 1;     /* post-handoff detached a49ebb15 MCU responder */
}

static inline int gw_rfcomm_detached_should_reject_sc(int aa15_attached,
                                                      int64_t now_ms,
                                                      int64_t detached_since_ms) {
    if (aa15_attached) {
        return 1;
    }
    if (detached_since_ms > 0 && now_ms >= detached_since_ms &&
        (now_ms - detached_since_ms) < 5000LL) {
        return 1; /* handoff settle window while a49eaa15 finishes EPI/CapEx */
    }
    return 0;
}

static inline void gw_rfcomm_sc_rsp_agent_ids(int is_tx, uint16_t id1, uint16_t id2,
                                              uint16_t* out_phone_id,
                                              uint16_t* out_watch_id) {
    /* OAF s1 packets put destination agent first (id1) and source second (id2):
     *   TX (Watch->Phone) SC RSP: id1 = phone, id2 = watch.
     *   RX (Phone->Watch) SC RSP: id1 = watch, id2 = phone. */
    if (is_tx) {
        if (out_phone_id) *out_phone_id = id1;
        if (out_watch_id) *out_watch_id = id2;
    } else {
        if (out_phone_id) *out_phone_id = id2;
        if (out_watch_id) *out_watch_id = id1;
    }
}
/* END GW_V054_HOST_TESTABLE_RFCOMM_HANDOFF */

#define GW_MAX_RFCOMM_OPEN_SESSIONS 16u

typedef struct {
    int in_use;
    uint16_t phone_id;
    uint16_t watch_id;
    uint16_t session_id;
    char profile[64];
} gw_rfcomm_open_sess_t;

typedef struct {
    int lock_inited;
    int in_use;
    int alive;
    int sc_confirmed;  /* a socket is not yet a negotiated OAF link */
    int tx_alive;
    int detached_mcu;  /* shadow a49ebb15 detached from HeyAccessory after a49eaa15 arrived */
    int detach_requested;
    int64_t detached_since_ms;
    int ctrl_pipe[2];  /* non-blocking self-pipe owned by slot to wake poll() safely */
    uint64_t gen;
    uint64_t tx_gen;
    int is_bb15;
    int has_connect_sig;
    int bt_fd;
    int app_fd;
    int has_bt_bda;
    uint8_t bt_bda[6];
    uint16_t dm_session_id;
    uint16_t health_session_id;
    uint16_t sports_session_id;
    uint16_t oobe_session_id;
    uint32_t dm_wm_seq;
    gw_rfcomm_open_sess_t open_sessions[GW_MAX_RFCOMM_OPEN_SESSIONS];
    gw_bt_link_health_t link_health;
    pthread_mutex_t tx_lock;
} gw_rfcomm_oaf_proxy_t;

static gw_rfcomm_oaf_proxy_t g_rfcomm_proxy_pool[GW_MAX_RFCOMM_PROXIES];
static gw_rfcomm_oaf_proxy_t* g_rfcomm_proxies[GW_MAX_RFCOMM_PROXIES];
static uint64_t g_rfcomm_proxy_gen = 0u;
static uint64_t g_last_gwor_rfcomm_gen[4];
static int g_rfcomm_ancs_active = 0;
static uint8_t g_rfcomm_bt_bda[6];
static int g_rfcomm_has_bt = 0;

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
static void* g_ble_advertiser = NULL;
static int g_gatt_ready = 0;

/*
 * A.319 (ColorOS 17.0.0) synthetic connectable 0000bb15 BLE advertising state:
 *   A.319 removed both HeySetupWizard's `setup_wizard_state` writes and
 *   HeyAccessory BluetoothAdvertiser.startAdvertising()'s actual startAdvertising()
 *   call, delegating connectable 0000bb15 BLE advertising to the BES2700 MCU
 *   via McuManager(4, 85). On SM-L705F (no BES MCU), restore A.125's exact
 *   connectable 0000bb15 + MAC16 + OPPO 0x079A advertising set directly through
 *   AOSP 11 BleAdvertiserInterface::StartAdvertisingSet whenever 0000bb15 is ready
 *   and no BLE GATT client is connected.
 */
static int g_a319_adv_id = -1;
static uint32_t g_a319_adv_active_gen = 0;
static int g_a319_adv_active_low_power = 0;
static int g_a319_adv_in_flight = 0;
static uint32_t g_a319_adv_in_flight_gen = 0;
static int64_t g_a319_adv_in_flight_since_ms = 0;
static uint32_t g_a319_adv_gen = 0;
/* Separate from soft service/connection generations: a submitted start may already
 * be live even when its callback has not arrived. Only its matching completion or
 * actual BT_STATE_OFF retires this ticket. A stale id from before OFF is never used. */
enum { ADV_SUBMIT_IDLE = 0, ADV_SUBMIT_PENDING, ADV_SUBMIT_RETIRING };
static int g_a319_submit_phase;
static uint32_t g_a319_submit_gen;
/* Bitset is only diagnostic except for its nonempty scheduler gate. A void
 * controller method confirms submission, not RF termination. No absent method
 * is counted as a retirement; only a real controller OFF releases unknown IDs. */
static uint32_t g_adv_unretired_ids[8];
static int gw_adv_retirement_unknown(void) {
    for (unsigned i = 0; i < 8u; ++i) if (g_adv_unretired_ids[i]) return 1;
    return 0;
}
static int g_a319_adv_workers = 0;
static int g_a319_adv_low_power = 0;
static int g_display_off_known = 0;
static int g_display_off_cached = 0;
static uint32_t g_display_state_seq = 0u;
static uint32_t g_ble_ind_fail_streak = 0u;
static int g_ble_ind_fail_conn_id = -1;
static struct {
    int in_use;
    int conn_id;
    int has_bda;
    uint8_t bda[6];
} g_aa15_live_conns[GW_MAX_BB15_CONNS];
static unsigned g_aa15_live_conn_cursor = 0;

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
static int g_aa15_handoff_grace_conn_id = -1;
static int64_t g_aa15_handoff_grace_until_ms = 0;

static int64_t gw_monotonic_ms_now(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_BOOTTIME, &ts) != 0 &&
        clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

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

/* BEGIN GW_BB15_HOST_TESTABLE_POST_HANDOFF_BRIDGE */
/*
 * Generic post-handoff per-session 0000bb15 <-> HeyAccessory (0000aa15) OAF bridge:
 *   - Single authoritative oaf_profile_matches() pins wear:devicemanager/health/sports/oobe
 *     (including :version and 2-suffix aliases like wear:health2:1.0) to 0000aa15.
 *   - Exclusive per-connection session ownership: 1024-bit session bitmaps cover ALL 10-bit
 *     OAF session IDs (10..1023) with zero 16-session truncation; per-session ownership
 *     revisions prevent an older unlocked BB15 TX commit from overriding a newer native AA15
 *     session claim.
 *   - Bounded per-connection RX/TX/AA15-RX session-1 fragment reassembly (1024 B) buffers
 *     undecidable tiny-MTU RX fragments until ';' is observed so classification and upsert
 *     happen once on the exact profile name (zero unnamed wildcard slots).
 *   - Two-phase TX prepare/commit guarded by per-connection epoch AND per-slot generation
 *     (bumped on every allocation or reopen, and bound across TX fragments).
 *   - Explicit PENDING (30s) / ESTABLISHED / CLOSING (15s) lifecycle states with 32 profiles;
 *     never evicts ESTABLISHED profiles on capacity overflow.
 */
#define GW_BB15_BRIDGE_MAX_PROFILES         32u
#define GW_BB15_BRIDGE_SESS_WORDS           16u   /* 16 * 64 = 1024 bits (all 10-bit OAF sessions) */
#define GW_BB15_BRIDGE_PROFILE_CAP          64u
#define GW_BB15_BRIDGE_MAX_FRAG_CONNS       16u    /* matches GW_MAX_BB15_CONNS */
#define GW_BB15_BRIDGE_REASM_CAP            1024u
/* Before the name delimiter there are at most 5+63 payload bytes. Keep even
 * one-byte positive chunks without a 68*96 rectangular buffer per connection. */
#define GW_BB15_RX_HOLD_MAX_FRAMES          (5u + GW_BB15_BRIDGE_PROFILE_CAP - 1u)
#define GW_BB15_RX_HOLD_FRAME_CAP           96u
#define GW_BB15_HOLD_BYTES                  (9u * GW_BB15_RX_HOLD_MAX_FRAMES)
#define GW_BB15_BRIDGE_PENDING_TTL_MS       30000LL
#define GW_BB15_BRIDGE_CLOSING_TTL_MS       15000LL

typedef enum {
    GW_BB15_POST_SWALLOW = 0,
    GW_BB15_POST_SC_REJECT = 1,
    GW_BB15_POST_FORWARD_AA15 = 2
} gw_bb15_post_rx_action_t;

typedef enum {
    GW_BB15_PF_UNUSED = 0,
    GW_BB15_PF_PENDING = 1,
    GW_BB15_PF_ESTABLISHED = 2,
    GW_BB15_PF_CLOSING = 3
} gw_bb15_pf_state_t;

typedef struct {
    gw_bb15_pf_state_t state;
    uint32_t slot_gen;
    uint32_t closing_gen; /* non-zero only for the generation awaiting an ST response */
    int conn_id;
    uint16_t watch_agent_id;
    uint16_t phone_agent_id;
    int64_t state_ts_ms;
    char profile[GW_BB15_BRIDGE_PROFILE_CAP];
    uint16_t session_count;
    int retire_empty; /* only a witnessed final-SID revocation requests deferred release */
    int data_only; /* native re-open owns future controls; already submitted SIDs settle separately */
    unsigned tx_pins; /* ordinary expiry cannot evict a submitted, unacknowledged generation */
    uint64_t sess_mask[GW_BB15_BRIDGE_SESS_WORDS];
    /* Native reconcilers affect only plans for this live connection + profile generation. */
    uint32_t sess_claim_rev[1024];
} gw_bb15_bridged_profile_t;

/* Parse the declared, possibly duplicate, 16-bit SID list with bounded memory.
 * Do not accept a prefix as a complete native ownership transaction. */
typedef struct {
    unsigned header_pos, name_len, stage;
    uint16_t expected, received;
    uint8_t hi, half;
    uint64_t mask[GW_BB15_BRIDGE_SESS_WORDS];
} gw_sc_stream_t;

static void gw_sc_feed(gw_sc_stream_t* s, const uint8_t* data, size_t len) {
    for (size_t i = 0; i < len && s->stage < 6u; ++i) {
        uint8_t b = data[i];
        switch (s->stage) {
        case 0: /* mtype + two agent ids */
            if (s->header_pos == 0u && b != 2u) { s->stage = 7u; break; }
            if (++s->header_pos == 5u) s->stage = 1u;
            break;
        case 1:
            if (b == ';') s->stage = s->name_len ? 2u : 7u;
            else if (++s->name_len >= GW_BB15_BRIDGE_PROFILE_CAP) s->stage = 7u;
            break;
        case 2: s->stage = b == 0u ? 3u : 7u; break; /* only accepted responses claim ownership */
        case 3: s->expected = (uint16_t)b << 8; s->stage = 4u; break;
        case 4: s->expected |= b; s->stage = s->expected ? 5u : 6u; break;
        case 5:
            if (!s->half) { s->hi = b; s->half = 1u; }
            else {
                unsigned sid = ((unsigned)s->hi << 8) | b;
                if (sid >= 10u && sid <= 1023u) s->mask[sid >> 6] |= 1ULL << (sid & 63u);
                s->half = 0u;
                if (++s->received == s->expected) s->stage = 6u;
            }
            break;
        }
    }
}

typedef struct {
    gw_sc_stream_t sc;
    int in_use;
    int conn_id;
    int decided;
    int route_to_bb15;
    int overflow;
    int bound_profile_idx;
    uint32_t bound_slot_gen;
    uint32_t owner_rev_at_start;
    uint32_t rx_start_gen;
    int64_t tx_hold_since_ms;
    uint32_t tx_candidates[GW_BB15_BRIDGE_MAX_PROFILES]; /* only during undecided notification TX */
    size_t reasm_len;
    uint8_t reasm_buf[GW_BB15_BRIDGE_REASM_CAP];
    /* Tiny-MTU RX hold queue: buffers pre-';' fragments until full profile is known. */
    uint8_t held_count;
    uint16_t held_lens[GW_BB15_RX_HOLD_MAX_FRAMES];
    uint16_t held_bytes;
    uint8_t held_frames[GW_BB15_HOLD_BYTES];
} gw_bb15_s1_frag_t;

typedef struct {
    uint8_t count;
    uint16_t lens[GW_BB15_RX_HOLD_MAX_FRAMES];
    uint8_t frames[GW_BB15_HOLD_BYTES];
} gw_bb15_rx_replay_t;

typedef struct {
    int in_use;
    int conn_id;
    uint32_t epoch;
} gw_bb15_conn_epoch_t;

typedef struct {
    gw_bb15_bridged_profile_t profiles[GW_BB15_BRIDGE_MAX_PROFILES];
    gw_bb15_s1_frag_t rx_frags[GW_BB15_BRIDGE_MAX_FRAG_CONNS];
    gw_bb15_s1_frag_t tx_frags[GW_BB15_BRIDGE_MAX_FRAG_CONNS];
    gw_bb15_s1_frag_t aa15_rx_frags[GW_BB15_BRIDGE_MAX_FRAG_CONNS];
    gw_bb15_conn_epoch_t conn_epochs[GW_BB15_BRIDGE_MAX_FRAG_CONNS];
    unsigned frag_cursor;
    uint32_t next_slot_gen;
    uint32_t next_conn_epoch;
    uint32_t next_owner_rev;
} gw_bb15_bridge_state_t;

typedef enum {
    GW_BB15_TX_MUT_NONE = 0,
    GW_BB15_TX_MUT_INSTALL_SESSIONS = 1,
    GW_BB15_TX_MUT_CLEAR_PROFILE = 2,
    GW_BB15_TX_MUT_MARK_CLOSING = 3,
    GW_BB15_TX_MUT_REVOKE_AA15_SESSIONS = 4
} gw_bb15_tx_mut_kind_t;

typedef struct {
    int route_to_bb15;
    int hold_tx, replay_held, restart_tx;
    int drop_tx;  /* error instead of silently falling through to native ATT handle */
    int conn_id;
    uint32_t conn_epoch;
    uint32_t owner_rev;
    uint16_t sess_id;
    uint8_t msg_type;
    char profile[GW_BB15_BRIDGE_PROFILE_CAP];
    /* Deferred TX fragment state update */
    int update_tx_frag;
    int tx_frag_finish;
    int tx_frag_start;
    gw_sc_stream_t sc; /* candidate, committed only after successful ATT submission */
    int tx_frag_route_bb15;
    int tx_frag_decided;
    int tx_frag_overflow;
    int touch_profile_ts;
    size_t tx_frag_chunk_len;
    uint8_t tx_frag_chunk[GW_BB15_BRIDGE_REASM_CAP];
    /* Deferred profile/session mutation (committed ONLY after orig_fn == 0) */
    gw_bb15_tx_mut_kind_t mut_kind;
    int profile_idx;
    uint32_t profile_slot_gen;
    uint16_t sess_count;
    uint64_t sess_mask[GW_BB15_BRIDGE_SESS_WORDS];
    int64_t now_ms;
} gw_bb15_tx_plan_t;

static inline uint16_t gw_bb15_br_read_be16(const uint8_t* p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static inline void gw_bb15_mask_set(uint64_t mask[GW_BB15_BRIDGE_SESS_WORDS], uint16_t sid) {
    if (sid < 1024u) {
        mask[sid >> 6] |= (1ULL << (sid & 63u));
    }
}

static inline int gw_bb15_mask_test(const uint64_t mask[GW_BB15_BRIDGE_SESS_WORDS], uint16_t sid) {
    if (sid >= 1024u) {
        return 0;
    }
    return (mask[sid >> 6] & (1ULL << (sid & 63u))) != 0ULL ? 1 : 0;
}

static uint16_t gw_bb15_mask_count(const uint64_t mask[GW_BB15_BRIDGE_SESS_WORDS]) {
    uint16_t total = 0u;
    for (unsigned w = 0; w < GW_BB15_BRIDGE_SESS_WORDS; ++w) {
        uint64_t v = mask[w];
        while (v != 0ULL) {
            v &= (v - 1ULL);
            total++;
        }
    }
    return total;
}

static uint32_t gw_bb15_br_next_slot_gen(gw_bb15_bridge_state_t* st) {
    uint32_t g = ++st->next_slot_gen;
    if (g == 0u) {
        g = ++st->next_slot_gen;
    }
    return g;
}

static uint32_t gw_bb15_br_next_conn_epoch(gw_bb15_bridge_state_t* st) {
    uint32_t e = ++st->next_conn_epoch;
    if (e == 0u) {
        e = ++st->next_conn_epoch;
    }
    return e;
}

/* Allocate an incarnation only for an actual operation, never for an unrelated
 * disconnect. No slot eviction/no shared default token; zero can never commit. */
static uint32_t gw_bb15_br_get_conn_epoch(const gw_bb15_bridge_state_t* st, int conn_id) {
    if (st && conn_id >= 0) for (unsigned i = 0; i < GW_BB15_BRIDGE_MAX_FRAG_CONNS; ++i)
        if (st->conn_epochs[i].in_use && st->conn_epochs[i].conn_id == conn_id)
            return st->conn_epochs[i].epoch;
    return 0u;
}
static uint32_t gw_bb15_br_ensure_conn_epoch(gw_bb15_bridge_state_t* st, int conn_id) {
    uint32_t old = gw_bb15_br_get_conn_epoch(st, conn_id);
    if (old || !st || conn_id < 0) return old;
    for (unsigned i = 0; i < GW_BB15_BRIDGE_MAX_FRAG_CONNS; ++i) {
        gw_bb15_conn_epoch_t* e = &st->conn_epochs[i];
        if (!e->in_use) {
            e->conn_id = conn_id;
            e->epoch = gw_bb15_br_next_conn_epoch(st);
            e->in_use = 1;
            return e->epoch;
        }
    }
    return 0u;
}
static void gw_bb15_br_bump_conn_epoch(gw_bb15_bridge_state_t* st, int conn_id) {
    if (!st) return;
    for (unsigned i = 0; i < GW_BB15_BRIDGE_MAX_FRAG_CONNS; ++i)
        if (conn_id < 0 || st->conn_epochs[i].conn_id == conn_id)
            st->conn_epochs[i].in_use = 0;
}

static uint16_t gw_bb15_br_crc16_arc(const uint8_t* data, size_t len) {
    uint16_t crc = 0x0000u;
    for (size_t i = 0; i < len; ++i) {
        crc ^= (uint16_t)data[i];
        for (int b = 0; b < 8; ++b) {
            if (crc & 0x0001u) {
                crc = (uint16_t)((crc >> 1) ^ 0xA001u);
            } else {
                crc >>= 1;
            }
        }
    }
    return crc;
}

static int oaf_profile_matches(const uint8_t* prof, size_t plen, const char* base) {
    size_t blen = strlen(base);
    if (plen < blen || memcmp(prof, base, blen) != 0) {
        return 0;
    }
    if (plen == blen) {
        return 1;
    }
    /* Accept optional version suffix (e.g. "wear:health:1.0"), never ".game" etc. */
    if (prof[blen] == (uint8_t)':') {
        return 1;
    }
    /* Also accept v2 profile alias ("wear:health2", "wear:health2:1.0", "wear:devicemanager2"). */
    if (prof[blen] == (uint8_t)'2') {
        if (plen == blen + 1u || prof[blen + 1u] == (uint8_t)':') {
            return 1;
        }
    }
    return 0;
}

static int gw_bb15_br_is_aa15_pinned(const char* prof, size_t plen) {
    static const char* const kPinned[] = {
        "wear:devicemanager",
        "wear:health",
        "wear:sports",
        "wear:oobe"
    };
    for (size_t i = 0; i < sizeof(kPinned) / sizeof(kPinned[0]); ++i) {
        if (oaf_profile_matches((const uint8_t*)prof, plen, kPinned[i])) {
            return 1;
        }
    }
    return 0;
}

static void gw_bb15_bridge_reset(gw_bb15_bridge_state_t* st, int conn_id) {
    if (!st) {
        return;
    }
    for (unsigned i = 0; i < GW_BB15_BRIDGE_MAX_PROFILES; ++i) {
        if (st->profiles[i].state != GW_BB15_PF_UNUSED &&
            (conn_id < 0 || st->profiles[i].conn_id == conn_id)) {
            memset(&st->profiles[i], 0, sizeof(st->profiles[i]));
        }
    }
    for (unsigned i = 0; i < GW_BB15_BRIDGE_MAX_FRAG_CONNS; ++i) {
        if (st->rx_frags[i].in_use && (conn_id < 0 || st->rx_frags[i].conn_id == conn_id)) {
            memset(&st->rx_frags[i], 0, sizeof(st->rx_frags[i]));
        }
        if (st->tx_frags[i].in_use && (conn_id < 0 || st->tx_frags[i].conn_id == conn_id)) {
            memset(&st->tx_frags[i], 0, sizeof(st->tx_frags[i]));
        }
        if (st->aa15_rx_frags[i].in_use && (conn_id < 0 || st->aa15_rx_frags[i].conn_id == conn_id)) {
            memset(&st->aa15_rx_frags[i], 0, sizeof(st->aa15_rx_frags[i]));
        }
    }
    if (conn_id < 0) {
        st->frag_cursor = 0u;
    }
    gw_bb15_br_bump_conn_epoch(st, conn_id);
}

static int gw_bb15_br_is_entry_expired(const gw_bb15_bridged_profile_t* e, int64_t now_ms) {
    if (!e || e->state == GW_BB15_PF_UNUSED || e->tx_pins || now_ms <= 0 || e->state_ts_ms <= 0) {
        return 0;
    }
    if (e->state == GW_BB15_PF_PENDING &&
        (now_ms - e->state_ts_ms) >= GW_BB15_BRIDGE_PENDING_TTL_MS) {
        return 1;
    }
    if (e->state == GW_BB15_PF_CLOSING &&
        (now_ms - e->state_ts_ms) >= GW_BB15_BRIDGE_CLOSING_TTL_MS) {
        return 1;
    }
    return 0;
}

static void gw_bb15_br_expire_stale(gw_bb15_bridge_state_t* st, int64_t now_ms, int skip_idx) {
    if (!st || now_ms <= 0) {
        return;
    }
    for (unsigned i = 0; i < GW_BB15_BRIDGE_MAX_PROFILES; ++i) {
        if ((int)i == skip_idx) {
            continue;
        }
        if (gw_bb15_br_is_entry_expired(&st->profiles[i], now_ms)) {
            memset(&st->profiles[i], 0, sizeof(st->profiles[i]));
        }
    }
}

static int gw_bb15_br_validate_frame(const uint8_t* buf, size_t total,
                                     const uint8_t** out_body, uint16_t* out_flen,
                                     uint16_t* out_sess_id, uint8_t* out_frag,
                                     int* out_is_ctrl) {
    if (!buf || total < 8u) {
        return 0;
    }
    uint16_t flen = gw_bb15_br_read_be16(buf);
    if (flen < 2u || total != (size_t)flen + 6u) {
        return 0;
    }
    if (gw_bb15_br_crc16_arc(buf, 2u) != gw_bb15_br_read_be16(buf + 2u)) {
        return 0;
    }
    const uint8_t* body = buf + 4u;
    if (gw_bb15_br_crc16_arc(body, flen) != gw_bb15_br_read_be16(buf + 4u + flen)) {
        return 0;
    }
    *out_body = body;
    *out_flen = flen;
    *out_sess_id = (uint16_t)((((uint16_t)(body[0] & 0x0Fu)) << 6) |
                              ((uint16_t)(body[1] & 0xFCu) >> 2));
    *out_frag = (uint8_t)(body[1] & 0x03u);
    *out_is_ctrl = ((body[0] & 0x10u) != 0u) ? 1 : 0;
    return 1;
}

/* Parse session-1 payload (starting AFTER the 2-byte OAF session header). */
static int gw_bb15_br_parse_s1_payload(const uint8_t* pl, size_t plen_total,
                                       uint8_t* out_msg_type,
                                       uint16_t* out_a, uint16_t* out_b,
                                       const char** out_prof, size_t* out_plen,
                                       size_t* out_semi) {
    if (!pl || plen_total < 7u) {
        return 0;
    }
    uint8_t mtype = pl[0];
    if (mtype < 1u || mtype > 6u) {
        return 0;
    }
    size_t semi = 0u;
    for (size_t i = 5u; i < plen_total; ++i) {
        if (pl[i] == (uint8_t)';') {
            semi = i;
            break;
        }
    }
    if (semi <= 5u || (semi - 5u) >= GW_BB15_BRIDGE_PROFILE_CAP) {
        return 0;
    }
    *out_msg_type = mtype;
    *out_a = gw_bb15_br_read_be16(pl + 1u);
    *out_b = gw_bb15_br_read_be16(pl + 3u);
    *out_prof = (const char*)(pl + 5u);
    *out_plen = semi - 5u;
    *out_semi = semi;
    return 1;
}

static gw_bb15_s1_frag_t* gw_bb15_br_find_frag(gw_bb15_s1_frag_t* arr, int conn_id) {
    for (unsigned i = 0; i < GW_BB15_BRIDGE_MAX_FRAG_CONNS; ++i) {
        if (arr[i].in_use && arr[i].conn_id == conn_id) {
            return &arr[i];
        }
    }
    return NULL;
}

static gw_bb15_s1_frag_t* gw_bb15_br_alloc_frag(gw_bb15_bridge_state_t* st,
                                                gw_bb15_s1_frag_t* arr, int conn_id) {
    gw_bb15_s1_frag_t* f = gw_bb15_br_find_frag(arr, conn_id);
    if (f) {
        return f;
    }
    for (unsigned i = 0; i < GW_BB15_BRIDGE_MAX_FRAG_CONNS; ++i) {
        if (!arr[i].in_use) {
            f = &arr[i];
            break;
        }
    }
    if (!f) {
        f = &arr[st->frag_cursor++ % GW_BB15_BRIDGE_MAX_FRAG_CONNS];
    }
    memset(f, 0, sizeof(*f));
    f->in_use = 1;
    f->conn_id = conn_id;
    f->bound_profile_idx = -1;
    return f;
}

static int gw_bb15_br_find_profile(const gw_bb15_bridge_state_t* st, int conn_id,
                                   uint16_t a, uint16_t b,
                                   const char* prof, size_t plen, int64_t now_ms) {
    if (plen == 0u) {
        return -1;
    }
    for (unsigned i = 0; i < GW_BB15_BRIDGE_MAX_PROFILES; ++i) {
        const gw_bb15_bridged_profile_t* e = &st->profiles[i];
        if (e->state == GW_BB15_PF_UNUSED || e->data_only || e->conn_id != conn_id ||
            gw_bb15_br_is_entry_expired(e, now_ms)) {
            continue;
        }
        int agents_ok = ((e->watch_agent_id == a && e->phone_agent_id == b) ||
                         (e->watch_agent_id == b && e->phone_agent_id == a));
        if (agents_ok && strlen(e->profile) == plen && memcmp(e->profile, prof, plen) == 0) {
            return (int)i;
        }
    }
    return -1;
}

/* A negative candidate set proves native. A positive prefix is NEVER enough
 * to select BB15. Snapshot only this connection's plausible generations. */
static int gw_bb15_br_candidates(const gw_bb15_bridge_state_t* st, int cid,
                                 const uint8_t* pl, size_t n, int64_t now,
                                 uint32_t out[GW_BB15_BRIDGE_MAX_PROFILES]) {
    int any = 0;
    for (unsigned i = 0; i < GW_BB15_BRIDGE_MAX_PROFILES; ++i) {
        const gw_bb15_bridged_profile_t* e = &st->profiles[i];
        int ok = e->state && !e->data_only && e->conn_id == cid && !gw_bb15_br_is_entry_expired(e, now);
        if (ok && n >= 5u) {
            uint16_t a = gw_bb15_br_read_be16(pl+1), b = gw_bb15_br_read_be16(pl+3);
            size_t k = n - 5u;
            ok = ((a == e->watch_agent_id && b == e->phone_agent_id) ||
                  (b == e->watch_agent_id && a == e->phone_agent_id)) &&
                 k <= strlen(e->profile) && !memcmp(pl+5, e->profile, k);
        }
        if (out) out[i] = ok ? e->slot_gen : 0u;
        if (ok) any = 1;
    }
    return any;
}

static int gw_bb15_br_has_session(const gw_bb15_bridge_state_t* st, int conn_id,
                                  uint16_t sess_id, int64_t now_ms) {
    if (sess_id < 10u || sess_id > 1023u) {
        return 0;
    }
    for (unsigned i = 0; i < GW_BB15_BRIDGE_MAX_PROFILES; ++i) {
        const gw_bb15_bridged_profile_t* e = &st->profiles[i];
        if ((e->state != GW_BB15_PF_ESTABLISHED && e->state != GW_BB15_PF_CLOSING) ||
            e->conn_id != conn_id || gw_bb15_br_is_entry_expired(e, now_ms)) {
            continue;
        }
        if (gw_bb15_mask_test(e->sess_mask, sess_id)) {
            return 1;
        }
    }
    return 0;
}

static void gw_bb15_br_revoke_mask(gw_bb15_bridge_state_t* st, int conn_id,
                                   const uint64_t mask[GW_BB15_BRIDGE_SESS_WORDS],
                                   int skip_idx, int record_aa15_owner) {
    if (!st || !mask) {
        return;
    }
    uint32_t rev = 0u;
    if (record_aa15_owner && (rev = ++st->next_owner_rev) == 0u) rev = ++st->next_owner_rev;
    for (unsigned i = 0; i < GW_BB15_BRIDGE_MAX_PROFILES; ++i) {
        if ((int)i == skip_idx) {
            continue;
        }
        gw_bb15_bridged_profile_t* e = &st->profiles[i];
        if (e->state == GW_BB15_PF_UNUSED || e->conn_id != conn_id) continue;
        if (record_aa15_owner) {
            for (unsigned w = 0; w < GW_BB15_BRIDGE_SESS_WORDS; ++w) {
                for (uint64_t bits = mask[w]; bits; bits &= bits - 1u) {
                    unsigned sid = w * 64u + (unsigned)__builtin_ctzll(bits);
                    e->sess_claim_rev[sid] = rev;
                }
            }
        }
        if (e->session_count == 0u) continue;
        int changed = 0;
        for (unsigned w = 0; w < GW_BB15_BRIDGE_SESS_WORDS; ++w) {
            if ((e->sess_mask[w] & mask[w]) != 0ULL) {
                e->sess_mask[w] &= ~mask[w];
                changed = 1;
            }
        }
        if (changed) {
            e->session_count = gw_bb15_mask_count(e->sess_mask);
            if (e->session_count == 0u && e->state != GW_BB15_PF_PENDING) {
                if (e->tx_pins) e->retire_empty = 1;
                else memset(e, 0, sizeof(*e));
            }
        }
    }
}

/* Parse ALL 10-bit session IDs from an accepted SC rsp into a 1024-bit bitmap.
 * When allow_truncated == 1 (overflow recovery on native AA15 reconciliation),
 * extracts every complete 2-byte session entry present in the buffered prefix. */
static int gw_bb15_br_parse_sc_rsp_sessions(const uint8_t* pl, size_t plen_total, size_t semi,
                                            int allow_truncated,
                                            uint8_t* out_status,
                                            uint64_t out_mask[GW_BB15_BRIDGE_SESS_WORDS],
                                            uint16_t* out_cnt) {
    if (out_mask) memset(out_mask, 0, sizeof(uint64_t) * GW_BB15_BRIDGE_SESS_WORDS);
    if (out_cnt) *out_cnt = 0u;
    if (!pl || plen_total < semi + 4u) {
        return 0;
    }
    uint8_t status = pl[semi + 1u];
    if (out_status) *out_status = status;
    if (status != 0x00u) {
        return 1;
    }
    uint16_t ns = gw_bb15_br_read_be16(pl + semi + 2u);
    size_t avail_pairs = (plen_total - (semi + 4u)) / 2u;
    if (!allow_truncated && avail_pairs < (size_t)ns) {
        return 0;
    }
    size_t count_to_read = avail_pairs < (size_t)ns ? avail_pairs : (size_t)ns;
    for (size_t k = 0u; k < count_to_read; ++k) {
        uint16_t s = gw_bb15_br_read_be16(pl + semi + 4u + 2u * k);
        if (s >= 10u && s <= 1023u && out_mask) {
            gw_bb15_mask_set(out_mask, s);
        }
    }
    if (out_cnt && out_mask) {
        *out_cnt = gw_bb15_mask_count(out_mask);
    }
    return 1;
}

/* Returns slot index >= 0, or -1 if all GW_BB15_BRIDGE_MAX_PROFILES slots are ESTABLISHED.
 * Always advances slot_gen on both new allocation and reopen so stale in-flight TX commits
 * from an earlier negotiation on the same slot can never mutate the new negotiation. */
static int gw_bb15_br_upsert_profile(gw_bb15_bridge_state_t* st, int conn_id,
                                     uint16_t watch_id, uint16_t phone_id,
                                     const char* prof, size_t plen, int64_t now_ms) {
    if (!prof || plen == 0u || plen >= GW_BB15_BRIDGE_PROFILE_CAP) {
        return -1;
    }
    gw_bb15_br_expire_stale(st, now_ms, -1);
    int existing = gw_bb15_br_find_profile(st, conn_id, watch_id, phone_id, prof, plen, now_ms);
    if (existing >= 0) {
        /* No vendor lock is held during ATT submission. Refuse a competing
         * negotiation explicitly instead of delivering SUCCESS for a generation
         * a second SC request has already recycled. The peer can retry. */
        if (st->profiles[existing].tx_pins) return -1;
        st->profiles[existing].watch_agent_id = watch_id;
        st->profiles[existing].phone_agent_id = phone_id;
        st->profiles[existing].slot_gen = gw_bb15_br_next_slot_gen(st);
        st->profiles[existing].closing_gen = 0u;
        if (st->profiles[existing].state == GW_BB15_PF_CLOSING) {
            st->profiles[existing].state = (st->profiles[existing].session_count > 0u)
                                               ? GW_BB15_PF_ESTABLISHED
                                               : GW_BB15_PF_PENDING;
        }
        st->profiles[existing].state_ts_ms = now_ms;
        return existing;
    }
    int slot = -1;
    int reclaim_slot = -1;
    int64_t oldest_ts = 0;
    for (unsigned i = 0; i < GW_BB15_BRIDGE_MAX_PROFILES; ++i) {
        if (st->profiles[i].state == GW_BB15_PF_UNUSED) {
            slot = (int)i;
            break;
        }
        if (!st->profiles[i].tx_pins && (st->profiles[i].state == GW_BB15_PF_PENDING ||
            st->profiles[i].state == GW_BB15_PF_CLOSING)) {
            if (reclaim_slot < 0 || st->profiles[i].state_ts_ms < oldest_ts) {
                reclaim_slot = (int)i;
                oldest_ts = st->profiles[i].state_ts_ms;
            }
        }
    }
    if (slot < 0) {
        /* Never evict an ESTABLISHED profile; reject cleanly when full. */
        slot = reclaim_slot;
    }
    if (slot < 0) {
        return -1;
    }
    gw_bb15_bridged_profile_t* e = &st->profiles[slot];
    memset(e, 0, sizeof(*e));
    e->state = GW_BB15_PF_PENDING;
    e->slot_gen = gw_bb15_br_next_slot_gen(st);
    e->conn_id = conn_id;
    e->watch_agent_id = watch_id;
    e->phone_agent_id = phone_id;
    e->state_ts_ms = now_ms;
    memcpy(e->profile, prof, plen);
    e->profile[plen] = '\0';
    return slot;
}

static gw_bb15_post_rx_action_t gw_bb15_br_classify_rx_s1(
    gw_bb15_bridge_state_t* st, int conn_id,
    uint8_t mtype, uint16_t watch_id, uint16_t phone_id,
    const char* prof, size_t plen, int64_t now_ms,
    char out_prof[GW_BB15_BRIDGE_PROFILE_CAP],
    uint8_t* out_msg_type, uint16_t* out_watch_id, uint16_t* out_phone_id) {
    if (out_msg_type) *out_msg_type = mtype;
    if (out_watch_id) *out_watch_id = watch_id;
    if (out_phone_id) *out_phone_id = phone_id;
    if (out_prof) {
        memcpy(out_prof, prof, plen);
        out_prof[plen] = '\0';
    }
    if (mtype == 1u) {
        if (gw_bb15_br_is_aa15_pinned(prof, plen)) {
            return GW_BB15_POST_SC_REJECT;
        }
        int slot = gw_bb15_br_upsert_profile(st, conn_id, watch_id, phone_id, prof, plen, now_ms);
        if (slot < 0) {
            return GW_BB15_POST_SC_REJECT;
        }
        return GW_BB15_POST_FORWARD_AA15;
    }
    int idx = gw_bb15_br_find_profile(st, conn_id, watch_id, phone_id, prof, plen, now_ms);
    if (idx < 0) {
        return GW_BB15_POST_SWALLOW;
    }
    if (mtype == 4u) {
        const gw_bb15_bridged_profile_t* ce = &st->profiles[idx];
        if (ce->state != GW_BB15_PF_CLOSING || ce->closing_gen == 0u ||
            ce->slot_gen != ce->closing_gen || ce->tx_pins != 0u) {
            return GW_BB15_POST_SWALLOW;
        }
    }
    if (mtype == 3u) {
        st->profiles[idx].state = GW_BB15_PF_CLOSING;
        st->profiles[idx].closing_gen = st->profiles[idx].slot_gen;
        st->profiles[idx].state_ts_ms = now_ms;
    }
    return GW_BB15_POST_FORWARD_AA15;
}

static gw_bb15_post_rx_action_t gw_bb15_bridge_on_rx(gw_bb15_bridge_state_t* st,
                                                     int conn_id,
                                                     const uint8_t* buf, size_t total,
                                                     int64_t now_ms,
                                                     char out_prof[GW_BB15_BRIDGE_PROFILE_CAP],
                                                     uint16_t* out_sess_id,
                                                     uint8_t* out_msg_type,
                                                     uint16_t* out_watch_id,
                                                     uint16_t* out_phone_id,
                                                     gw_bb15_rx_replay_t* out_replay) {
    if (out_prof) out_prof[0] = '\0';
    if (out_sess_id) *out_sess_id = 0u;
    if (out_msg_type) *out_msg_type = 0u;
    if (out_watch_id) *out_watch_id = 0u;
    if (out_phone_id) *out_phone_id = 0u;
    if (out_replay) out_replay->count = 0u;
    if (!st) {
        return GW_BB15_POST_SWALLOW;
    }
    gw_bb15_br_expire_stale(st, now_ms, -1);
    const uint8_t* body = NULL;
    uint16_t flen = 0u;
    uint16_t sess_id = 0u;
    uint8_t frag = 0u;
    int is_ctrl = 0;
    if (!gw_bb15_br_validate_frame(buf, total, &body, &flen, &sess_id, &frag, &is_ctrl)) {
        return GW_BB15_POST_SWALLOW;
    }
    if (out_sess_id) *out_sess_id = sess_id;
    if (!gw_bb15_br_ensure_conn_epoch(st, conn_id)) return GW_BB15_POST_SWALLOW;

    if (sess_id == 1u) {
        if (is_ctrl || flen < 2u) {
            return GW_BB15_POST_SWALLOW;
        }
        const uint8_t* pl = body + 2u;
        size_t pl_len = (size_t)flen - 2u;
        if (frag == 1u) {
            gw_bb15_s1_frag_t* rf = gw_bb15_br_alloc_frag(st, st->rx_frags, conn_id);
            memset(rf, 0, sizeof(*rf));
            rf->in_use = 1;
            rf->conn_id = conn_id;
            rf->bound_profile_idx = -1;
            rf->rx_start_gen = st->next_slot_gen;
            size_t cp = pl_len <= GW_BB15_BRIDGE_REASM_CAP ? pl_len : GW_BB15_BRIDGE_REASM_CAP;
            memcpy(rf->reasm_buf, pl, cp);
            rf->reasm_len = cp;
            rf->overflow = (pl_len > GW_BB15_BRIDGE_REASM_CAP) ? 1 : 0;

            uint8_t mtype = 0u;
            uint16_t watch_id = 0u, phone_id = 0u;
            const char* prof = NULL;
            size_t plen = 0u, semi = 0u;
            if (!gw_bb15_br_parse_s1_payload(rf->reasm_buf, rf->reasm_len,
                                             &mtype, &watch_id, &phone_id, &prof, &plen, &semi)) {
                /* Tiny-MTU frag=1 split before ';': hold frame without creating any unnamed slot
                 * until the continuation fragment supplies ';' and the exact profile name. */
                if (!rf->overflow && pl_len > 0u && pl_len <= GW_BB15_RX_HOLD_MAX_FRAMES &&
                    total <= GW_BB15_RX_HOLD_FRAME_CAP) {
                    memcpy(rf->held_frames, buf, total);
                    rf->held_bytes = (uint16_t)total;
                    rf->held_lens[0] = (uint16_t)total;
                    rf->held_count = 1u;
                } else {
                    rf->decided = 1;
                    rf->route_to_bb15 = 0;
                }
                return GW_BB15_POST_SWALLOW;
            }
            gw_bb15_post_rx_action_t act = gw_bb15_br_classify_rx_s1(
                st, conn_id, mtype, watch_id, phone_id, prof, plen, now_ms,
                out_prof, out_msg_type, out_watch_id, out_phone_id);
            rf->decided = 1;
            rf->route_to_bb15 = (act == GW_BB15_POST_FORWARD_AA15) ? 1 : 0;
            if (mtype == 4u && rf->route_to_bb15) {
                int idx = gw_bb15_br_find_profile(st, conn_id, watch_id, phone_id, prof, plen, now_ms);
                if (idx >= 0 && st->profiles[idx].state == GW_BB15_PF_CLOSING &&
                    st->profiles[idx].closing_gen != 0u &&
                    st->profiles[idx].slot_gen == st->profiles[idx].closing_gen &&
                    st->profiles[idx].tx_pins == 0u) {
                    rf->bound_profile_idx = idx;
                    rf->bound_slot_gen = st->profiles[idx].closing_gen;
                } else {
                    rf->route_to_bb15 = 0;
                    act = GW_BB15_POST_SWALLOW;
                }
            }
            return act;
        }
        if (frag == 2u || frag == 3u) {
            gw_bb15_s1_frag_t* rf = gw_bb15_br_find_frag(st->rx_frags, conn_id);
            if (!rf) {
                return GW_BB15_POST_SWALLOW;
            }
            if (!rf->overflow && rf->reasm_len + pl_len <= GW_BB15_BRIDGE_REASM_CAP) {
                memcpy(rf->reasm_buf + rf->reasm_len, pl, pl_len);
                rf->reasm_len += pl_len;
            } else {
                rf->overflow = 1;
            }
            gw_bb15_post_rx_action_t act = GW_BB15_POST_SWALLOW;
            if (!rf->decided) {
                uint8_t mtype = 0u;
                uint16_t watch_id = 0u, phone_id = 0u;
                const char* prof = NULL;
                size_t plen = 0u, semi = 0u;
                if (!rf->overflow &&
                    gw_bb15_br_parse_s1_payload(rf->reasm_buf, rf->reasm_len,
                                                &mtype, &watch_id, &phone_id, &prof, &plen, &semi)) {
                    act = gw_bb15_br_classify_rx_s1(
                        st, conn_id, mtype, watch_id, phone_id, prof, plen, now_ms,
                        out_prof, out_msg_type, out_watch_id, out_phone_id);
                    rf->decided = 1;
                    rf->route_to_bb15 = (act == GW_BB15_POST_FORWARD_AA15) ? 1 : 0;
                    if (mtype == 4u && rf->route_to_bb15) {
                        int idx = gw_bb15_br_find_profile(st, conn_id, watch_id, phone_id, prof, plen, now_ms);
                        if (idx < 0 || (int32_t)(st->profiles[idx].slot_gen - rf->rx_start_gen) > 0 ||
                            st->profiles[idx].state != GW_BB15_PF_CLOSING ||
                            st->profiles[idx].closing_gen == 0u ||
                            st->profiles[idx].slot_gen != st->profiles[idx].closing_gen ||
                            st->profiles[idx].tx_pins != 0u) {
                            rf->route_to_bb15 = 0;
                            rf->held_count = 0u;
                            act = GW_BB15_POST_SWALLOW;
                        } else {
                            rf->bound_profile_idx = idx;
                            rf->bound_slot_gen = st->profiles[idx].closing_gen;
                        }
                    }
                    if (act == GW_BB15_POST_FORWARD_AA15 && out_replay && rf->held_count > 0u) {
                        out_replay->count = rf->held_count;
                        memcpy(out_replay->lens, rf->held_lens, rf->held_count * sizeof(rf->held_lens[0]));
                        memcpy(out_replay->frames, rf->held_frames, rf->held_bytes);
                    }
                    rf->held_count = 0u;
                } else if (frag == 2u && !rf->overflow &&
                           pl_len > 0u && rf->reasm_len <= GW_BB15_RX_HOLD_MAX_FRAMES &&
                           rf->held_count < GW_BB15_RX_HOLD_MAX_FRAMES &&
                           total <= GW_BB15_RX_HOLD_FRAME_CAP &&
                           (size_t)rf->held_bytes + total <= sizeof(rf->held_frames)) {
                    uint8_t hi = rf->held_count++;
                    memcpy(rf->held_frames + rf->held_bytes, buf, total);
                    rf->held_bytes += (uint16_t)total;
                    rf->held_lens[hi] = (uint16_t)total;
                    return GW_BB15_POST_SWALLOW;
                } else {
                    rf->decided = 1;
                    rf->route_to_bb15 = 0;
                    rf->held_count = 0u;
                }
            } else {
                act = rf->route_to_bb15 ? GW_BB15_POST_FORWARD_AA15 : GW_BB15_POST_SWALLOW;
            }
            if (rf->bound_profile_idx >= 0) {
                gw_bb15_bridged_profile_t* e = &st->profiles[rf->bound_profile_idx];
                if (e->state != GW_BB15_PF_CLOSING || e->conn_id != conn_id ||
                    e->closing_gen == 0u || e->slot_gen != rf->bound_slot_gen ||
                    e->closing_gen != rf->bound_slot_gen || e->tx_pins != 0u) {
                    rf->route_to_bb15 = 0;
                    act = GW_BB15_POST_SWALLOW;
                } else if (frag == 3u && act == GW_BB15_POST_FORWARD_AA15 && !rf->overflow) {
                    memset(e, 0, sizeof(*e));
                }
            }
            if (frag == 3u) {
                memset(rf, 0, sizeof(*rf));
            }
            return act;
        }
        /* frag == 0 (unfragmented session-1 frame) */
        uint8_t mtype = 0u;
        uint16_t watch_id = 0u, phone_id = 0u;
        const char* prof = NULL;
        size_t plen = 0u, semi = 0u;
        if (!gw_bb15_br_parse_s1_payload(pl, pl_len, &mtype, &watch_id, &phone_id,
                                         &prof, &plen, &semi)) {
            return GW_BB15_POST_SWALLOW;
        }
        gw_bb15_post_rx_action_t act = gw_bb15_br_classify_rx_s1(
            st, conn_id, mtype, watch_id, phone_id, prof, plen, now_ms,
            out_prof, out_msg_type, out_watch_id, out_phone_id);
        if (act == GW_BB15_POST_FORWARD_AA15 && mtype == 4u) {
            int idx = gw_bb15_br_find_profile(st, conn_id, watch_id, phone_id, prof, plen, now_ms);
            if (idx >= 0) {
                gw_bb15_bridged_profile_t* e = &st->profiles[idx];
                if (e->state == GW_BB15_PF_CLOSING && e->closing_gen != 0u &&
                    e->slot_gen == e->closing_gen && e->tx_pins == 0u) {
                    memset(e, 0, sizeof(*e));
                } else {
                    act = GW_BB15_POST_SWALLOW;
                }
            }
        }
        return act;
    }

    if (gw_bb15_br_has_session(st, conn_id, sess_id, now_ms)) {
        return GW_BB15_POST_FORWARD_AA15;
    }
    return GW_BB15_POST_SWALLOW;
}

/* Native SC controls immediately stop using the old BB control binding. A
 * response already submitted to BB may legitimately install different SIDs:
 * keep that generation private to its caller until it settles. Only a real
 * accepted native SC list revokes individual SIDs. */
static void gw_bb15_native_reopen(gw_bb15_bridged_profile_t* e) {
    if (!e->tx_pins) { memset(e,0,sizeof(*e)); return; }
    e->data_only = e->retire_empty = 1; e->session_count = 0; e->state = GW_BB15_PF_ESTABLISHED;
    memset(e->sess_mask,0,sizeof(e->sess_mask));
}

/* Reconcile incoming native 0000aa15 writes (both unfragmented and fragmented):
 *  - On native 0000aa15 SC req (mtype=1): evict stale matching BB15 profile entry.
 *  - On native 0000aa15 accepted SC rsp (mtype=2, status=0): record authoritative AA15 owner
 *    revision and revoke ALL claimed session IDs from any stale BB15 profile entry. */
static void gw_bb15_bridge_reconcile_aa15_s1(gw_bb15_bridge_state_t* st, int conn_id,
                                             const uint8_t* pl, size_t pl_len,
                                             int allow_truncated, int64_t now_ms) {
    uint8_t mtype = 0u;
    uint16_t a = 0u, b = 0u;
    const char* prof = NULL;
    size_t plen = 0u, semi = 0u;
    if (!gw_bb15_br_parse_s1_payload(pl, pl_len, &mtype, &a, &b, &prof, &plen, &semi)) {
        return;
    }
    if (mtype == 1u) {
        int idx = gw_bb15_br_find_profile(st, conn_id, a, b, prof, plen, now_ms);
        if (idx >= 0) {
            gw_bb15_native_reopen(&st->profiles[idx]);
        }
    } else if (mtype == 2u) {
        uint8_t status = 0xffu;
        uint64_t claimed[GW_BB15_BRIDGE_SESS_WORDS];
        uint16_t cnt = 0u;
        if (gw_bb15_br_parse_sc_rsp_sessions(pl, pl_len, semi, allow_truncated,
                                             &status, claimed, &cnt) &&
            status == 0x00u && cnt > 0u) {
            gw_bb15_br_revoke_mask(st, conn_id, claimed, -1, 1);
        }
    }
}

static void gw_bb15_bridge_on_aa15_rx(gw_bb15_bridge_state_t* st, int conn_id,
                                      const uint8_t* buf, size_t total, int64_t now_ms) {
    if (!st) {
        return;
    }
    const uint8_t* body = NULL;
    uint16_t flen = 0u, sess_id = 0u;
    uint8_t frag = 0u;
    int is_ctrl = 0;
    if (!gw_bb15_br_validate_frame(buf, total, &body, &flen, &sess_id, &frag, &is_ctrl)) {
        return;
    }
    if (sess_id != 1u || is_ctrl || flen < 2u) {
        return;
    }
    if (!gw_bb15_br_ensure_conn_epoch(st, conn_id)) return;
    const uint8_t* pl = body + 2u;
    size_t pl_len = (size_t)flen - 2u;
    if (frag == 0u) {
        gw_bb15_bridge_reconcile_aa15_s1(st, conn_id, pl, pl_len, 0, now_ms);
        return;
    }
    if (frag == 1u) {
        gw_bb15_s1_frag_t* af = gw_bb15_br_alloc_frag(st, st->aa15_rx_frags, conn_id);
        memset(af, 0, sizeof(*af));
        af->in_use = 1;
        af->conn_id = conn_id;
        af->bound_profile_idx = -1;
        gw_sc_feed(&af->sc, pl, pl_len);
        size_t cp = pl_len <= GW_BB15_BRIDGE_REASM_CAP ? pl_len : GW_BB15_BRIDGE_REASM_CAP;
        memcpy(af->reasm_buf, pl, cp);
        af->reasm_len = cp;
        af->overflow = (pl_len > GW_BB15_BRIDGE_REASM_CAP) ? 1 : 0;
        /* Also eagerly evict matching profile if mtype=1 header already complete in frag=1. */
        uint8_t mtype = 0u;
        uint16_t a = 0u, b = 0u;
        const char* prof = NULL;
        size_t plen = 0u, semi = 0u;
        if (gw_bb15_br_parse_s1_payload(pl, pl_len, &mtype, &a, &b, &prof, &plen, &semi) && mtype == 1u) {
            int idx = gw_bb15_br_find_profile(st, conn_id, a, b, prof, plen, now_ms);
            if (idx >= 0) {
                gw_bb15_native_reopen(&st->profiles[idx]);
            }
        }
        return;
    }
    if (frag == 2u || frag == 3u) {
        gw_bb15_s1_frag_t* af = gw_bb15_br_find_frag(st->aa15_rx_frags, conn_id);
        if (!af) {
            return;
        }
        gw_sc_feed(&af->sc, pl, pl_len);
        if (!af->overflow && af->reasm_len + pl_len <= GW_BB15_BRIDGE_REASM_CAP) {
            memcpy(af->reasm_buf + af->reasm_len, pl, pl_len);
            af->reasm_len += pl_len;
        } else {
            if (!af->overflow && af->reasm_len < GW_BB15_BRIDGE_REASM_CAP) {
                size_t room = GW_BB15_BRIDGE_REASM_CAP - af->reasm_len;
                size_t cp = pl_len < room ? pl_len : room;
                memcpy(af->reasm_buf + af->reasm_len, pl, cp);
                af->reasm_len += cp;
            }
            af->overflow = 1;
        }
        if (frag == 3u) {
            if (af->reasm_len && af->reasm_buf[0] == 2u) {
                if (af->sc.stage == 6u) gw_bb15_br_revoke_mask(st, conn_id, af->sc.mask, -1, 1);
            } else {
                gw_bb15_bridge_reconcile_aa15_s1(st, conn_id, af->reasm_buf, af->reasm_len, 0, now_ms);
            }
            memset(af, 0, sizeof(*af));
        }
    }
}

static void gw_bb15_plan_payload(gw_bb15_bridge_state_t* st, int conn_id, uint16_t sess_id,
                                 uint8_t frag, const uint8_t* pl, size_t pl_len,
                                 int64_t now_ms, gw_bb15_tx_plan_t* plan) {
    if (sess_id == 1u) {
        if (frag == 1u) {
            plan->update_tx_frag = 1;
            plan->tx_frag_start = 1;
            gw_sc_feed(&plan->sc, pl, pl_len);
            size_t cp = pl_len <= GW_BB15_BRIDGE_REASM_CAP ? pl_len : GW_BB15_BRIDGE_REASM_CAP;
            memcpy(plan->tx_frag_chunk, pl, cp);
            plan->tx_frag_chunk_len = cp;
            plan->tx_frag_overflow = (pl_len > GW_BB15_BRIDGE_REASM_CAP) ? 1 : 0;

            uint8_t mtype = 0u;
            uint16_t a = 0u, b = 0u;
            const char* prof = NULL;
            size_t plen = 0u, semi = 0u;
            if (gw_bb15_br_parse_s1_payload(pl, pl_len, &mtype, &a, &b, &prof, &plen, &semi)) {
                plan->msg_type = mtype;
                memcpy(plan->profile, prof, plen);
                plan->profile[plen] = '\0';
                plan->tx_frag_decided = 1;
                if (mtype != 1u) {
                    int idx = gw_bb15_br_find_profile(st, conn_id, a, b, prof, plen, now_ms);
                    if (idx >= 0) {
                        plan->route_to_bb15 = 1;
                        plan->tx_frag_route_bb15 = 1;
                        plan->profile_idx = idx;
                        plan->profile_slot_gen = st->profiles[idx].slot_gen;
                        plan->touch_profile_ts = 1;
                        if (mtype == 3u) {
                            plan->mut_kind = GW_BB15_TX_MUT_MARK_CLOSING;
                        }
                    }
                }
            } else {
                if (!pl_len || pl[0] < 1u || pl[0] > 6u ||
                    pl_len > GW_BB15_RX_HOLD_MAX_FRAMES ||
                    (pl_len > 5u && memchr(pl+5, ';', pl_len-5u))) {
                    plan->drop_tx = 1; plan->update_tx_frag = 0;
                } else if (pl[0] == 1u || !gw_bb15_br_candidates(st, conn_id, pl, pl_len, now_ms, NULL)) {
                    plan->tx_frag_decided = 1; /* type 1 is intrinsically native, even one byte */
                } else {
                    plan->hold_tx = 1; plan->update_tx_frag = 0;
                }
            }
            return;
        }

        if (frag == 2u || frag == 3u) {
            const gw_bb15_s1_frag_t* tf = gw_bb15_br_find_frag((gw_bb15_s1_frag_t*)st->tx_frags, conn_id);
            if (!tf) {
                plan->drop_tx = 1; /* orphaned continuation cannot default to native */
                return;
            }
            plan->owner_rev = tf->owner_rev_at_start;
            plan->sc = tf->sc;
            gw_sc_feed(&plan->sc, pl, pl_len);
            plan->update_tx_frag = 1;
            plan->tx_frag_finish = (frag == 3u) ? 1 : 0;
            int bound_valid = 0;
            if (tf->decided && tf->route_to_bb15 &&
                tf->bound_profile_idx >= 0 &&
                tf->bound_profile_idx < (int)GW_BB15_BRIDGE_MAX_PROFILES) {
                const gw_bb15_bridged_profile_t* be = &st->profiles[tf->bound_profile_idx];
                if (be->state != GW_BB15_PF_UNUSED &&
                    be->conn_id == conn_id &&
                    be->slot_gen == tf->bound_slot_gen &&
                    !gw_bb15_br_is_entry_expired(be, now_ms)) {
                    bound_valid = 1;
                    plan->profile_idx = tf->bound_profile_idx;
                    plan->touch_profile_ts = 1;
                    plan->profile_slot_gen = tf->bound_slot_gen;
                }
            }
            plan->route_to_bb15 = bound_valid;
            plan->tx_frag_route_bb15 = bound_valid;
            if (tf->route_to_bb15 && !bound_valid) plan->drop_tx = 1;
            size_t cp = pl_len <= GW_BB15_BRIDGE_REASM_CAP ? pl_len : GW_BB15_BRIDGE_REASM_CAP;
            memcpy(plan->tx_frag_chunk, pl, cp);
            plan->tx_frag_chunk_len = cp;

            if (frag == 3u) {
                uint8_t full[GW_BB15_BRIDGE_REASM_CAP];
                size_t full_len = tf->reasm_len;
                memcpy(full, tf->reasm_buf, full_len);
                int overflow = tf->overflow;
                if (!overflow && full_len + pl_len <= GW_BB15_BRIDGE_REASM_CAP) {
                    memcpy(full + full_len, pl, pl_len);
                    full_len += pl_len;
                } else {
                    if (!overflow && full_len < GW_BB15_BRIDGE_REASM_CAP) {
                        size_t room = GW_BB15_BRIDGE_REASM_CAP - full_len;
                        size_t add = pl_len < room ? pl_len : room;
                        memcpy(full + full_len, pl, add);
                        full_len += add;
                    }
                    overflow = 1;
                }
                uint8_t mtype = 0u;
                uint16_t a = 0u, b = 0u;
                const char* prof = NULL;
                size_t plen = 0u, semi = 0u;
                if (gw_bb15_br_parse_s1_payload(full, full_len, &mtype, &a, &b, &prof, &plen, &semi)) {
                    plan->msg_type = mtype;
                    memcpy(plan->profile, prof, plen);
                    plan->profile[plen] = '\0';
                    if (plan->route_to_bb15) {
                        const gw_bb15_bridged_profile_t* be = &st->profiles[plan->profile_idx];
                        if (strlen(be->profile) != plen || memcmp(be->profile, prof, plen) != 0) {
                            /* Profile mismatch vs bound slot -> fail closed */
                            plan->route_to_bb15 = 0;
                            plan->tx_frag_route_bb15 = 0;
                            plan->drop_tx = 1;
                        } else if (mtype == 2u) {
                            if (plan->sc.stage == 6u) {
                                memcpy(plan->sess_mask, plan->sc.mask, sizeof(plan->sess_mask));
                                plan->sess_count = gw_bb15_mask_count(plan->sess_mask);
                                plan->mut_kind = GW_BB15_TX_MUT_INSTALL_SESSIONS;
                            } else if (full_len > semi + 1u && full[semi + 1u] != 0u) {
                                if (be->session_count == 0u) plan->mut_kind = GW_BB15_TX_MUT_CLEAR_PROFILE;
                            } else {
                                plan->drop_tx = 1; /* missing declared SID bytes, never split routes */
                            }
                        } else if (overflow) {
                            plan->drop_tx = 1;
                        } else if (mtype == 4u) {
                            plan->mut_kind = GW_BB15_TX_MUT_CLEAR_PROFILE;
                        }
                    } else if (!tf->route_to_bb15 && mtype == 2u && plan->sc.stage == 6u) {
                        memcpy(plan->sess_mask, plan->sc.mask, sizeof(plan->sess_mask));
                        plan->sess_count = gw_bb15_mask_count(plan->sess_mask);
                        if (plan->sess_count) plan->mut_kind = GW_BB15_TX_MUT_REVOKE_AA15_SESSIONS;
                    }
                }
            }
            return;
        }

        /* frag == 0 (unfragmented session-1 TX frame) */
        uint8_t mtype = 0u;
        uint16_t a = 0u, b = 0u;
        const char* prof = NULL;
        size_t plen = 0u, semi = 0u;
        if (!gw_bb15_br_parse_s1_payload(pl, pl_len, &mtype, &a, &b, &prof, &plen, &semi)) {
            return;
        }
        plan->msg_type = mtype;
        memcpy(plan->profile, prof, plen);
        plan->profile[plen] = '\0';
        if (mtype == 1u) {
            return; /* Watch-initiated SC req stays on 0000aa15. */
        }
        int idx = gw_bb15_br_find_profile(st, conn_id, a, b, prof, plen, now_ms);
        if (idx >= 0) {
            plan->route_to_bb15 = 1;
            plan->profile_idx = idx;
            plan->profile_slot_gen = st->profiles[idx].slot_gen;
            if (mtype == 2u) {
                uint8_t status = 0xffu;
                if (gw_bb15_br_parse_sc_rsp_sessions(pl, pl_len, semi, 0,
                                                     &status, plan->sess_mask,
                                                     &plan->sess_count)) {
                    if (status == 0x00u && plan->sess_count > 0u) {
                        plan->mut_kind = GW_BB15_TX_MUT_INSTALL_SESSIONS;
                    } else if (status != 0x00u && st->profiles[idx].session_count == 0u) {
                        plan->mut_kind = GW_BB15_TX_MUT_CLEAR_PROFILE;
                    }
                }
            } else if (mtype == 3u) {
                plan->mut_kind = GW_BB15_TX_MUT_MARK_CLOSING;
            } else if (mtype == 4u) {
                plan->mut_kind = GW_BB15_TX_MUT_CLEAR_PROFILE;
            }
            return;
        }
        if (mtype == 2u) {
            uint8_t status = 0xffu;
            if (gw_bb15_br_parse_sc_rsp_sessions(pl, pl_len, semi, 0,
                                                 &status, plan->sess_mask,
                                                 &plan->sess_count) &&
                status == 0x00u && plan->sess_count > 0u) {
                plan->mut_kind = GW_BB15_TX_MUT_REVOKE_AA15_SESSIONS;
            }
        }
        return;
    }

    plan->route_to_bb15 = gw_bb15_br_has_session(st, conn_id, sess_id, now_ms);
}

/* Stage only bytes accepted by the local unconfirmed-notification transport;
 * no peer-confirmed indication is ever acknowledged here. Exact identity, the
 * original connection incarnation and candidate generations gate replay. */
static int gw_bb15_stage_prefix(gw_bb15_bridge_state_t* st, const gw_bb15_tx_plan_t* p,
                                const uint8_t* raw, size_t n) {
    if (!p->hold_tx || n < 9u || n > GW_BB15_RX_HOLD_FRAME_CAP ||
        !p->conn_epoch || p->conn_epoch != gw_bb15_br_get_conn_epoch(st, p->conn_id)) return 0;
    gw_bb15_s1_frag_t* f = gw_bb15_br_find_frag(st->tx_frags, p->conn_id);
    if (p->restart_tx) {
        f = gw_bb15_br_alloc_frag(st, st->tx_frags, p->conn_id);
        memset(f, 0, sizeof(*f)); f->in_use = 1; f->conn_id = p->conn_id;
        f->bound_profile_idx = -1; f->owner_rev_at_start = p->owner_rev;
        f->tx_hold_since_ms = p->now_ms;
        gw_bb15_br_candidates(st, p->conn_id, raw+6, n-8, p->now_ms, f->tx_candidates);
    }
    if (!f || f->decided || (size_t)f->held_bytes + n > sizeof(f->held_frames) ||
        f->held_count >= GW_BB15_RX_HOLD_MAX_FRAMES ||
        f->reasm_len + n-8u > GW_BB15_RX_HOLD_MAX_FRAMES) return 0;
    f->held_lens[f->held_count++] = (uint16_t)n;
    memcpy(f->held_frames+f->held_bytes, raw, n); f->held_bytes += (uint16_t)n;
    memcpy(f->reasm_buf+f->reasm_len, raw+6, n-8u); f->reasm_len += n-8u;
    return 1;
}

static void gw_bb15_bridge_prepare_tx(gw_bb15_bridge_state_t* st, int conn_id,
                                      const uint8_t* buf, size_t total, int64_t now_ms,
                                      gw_bb15_tx_plan_t* plan) {
    memset(plan, 0, sizeof(*plan)); plan->conn_id = conn_id;
    plan->profile_idx = -1; plan->now_ms = now_ms;
    if (!st) return;
    plan->conn_epoch = gw_bb15_br_ensure_conn_epoch(st, conn_id);
    plan->owner_rev = st->next_owner_rev;
    if (!plan->conn_epoch) { plan->drop_tx = 1; return; }
    const uint8_t* body; uint16_t flen, sid; uint8_t frag; int ctrl;
    if (!gw_bb15_br_validate_frame(buf, total, &body, &flen, &sid, &frag, &ctrl)) return;
    plan->sess_id = sid;
    if (sid == 1u && ctrl) return;
    const uint8_t* pl = body+2;
    size_t n = (size_t)flen-2u;
    plan->restart_tx = sid == 1u && (frag == 0u || frag == 1u);
    gw_bb15_s1_frag_t* f = sid == 1u && frag >= 2u ? gw_bb15_br_find_frag(st->tx_frags,conn_id) : NULL;
    if (!f || !f->held_count) {
        gw_bb15_plan_payload(st, conn_id, sid, frag, pl, n, now_ms, plan); return;
    }
    /* GATT maximum attribute length is 512. Inspect at most one actual ATT
     * value plus the bounded name prefix; never reframe the original wire bytes. */
    uint8_t joined[512u + GW_BB15_RX_HOLD_MAX_FRAMES];
    size_t first_n = (size_t)f->held_lens[0] - 8u;
    uint32_t live[GW_BB15_BRIDGE_MAX_PROFILES];
    gw_bb15_br_candidates(st, conn_id, f->reasm_buf, first_n, now_ms, live);
    if (!n || total > 512u || now_ms - f->tx_hold_since_ms > GW_BB15_BRIDGE_PENDING_TTL_MS ||
        f->reasm_len > GW_BB15_RX_HOLD_MAX_FRAMES ||
        memcmp(live, f->tx_candidates, sizeof(live)) != 0) {
        plan->drop_tx = 1; return; /* never fall through to a changed owner */
    }
    memcpy(joined,f->reasm_buf,f->reasm_len); memcpy(joined+f->reasm_len,pl,n);
    n += f->reasm_len; uint8_t mt; uint16_t a,b; const char* name; size_t nl,semi;
    if (!gw_bb15_br_parse_s1_payload(joined,n,&mt,&a,&b,&name,&nl,&semi)) {
        if (frag == 2u && n <= GW_BB15_RX_HOLD_MAX_FRAMES &&
            (n <= 5u || !memchr(joined+5,';',n-5u))) plan->hold_tx = 1;
        else plan->drop_tx = 1;
        return;
    }
    plan->replay_held = 1;
    plan->owner_rev = f->owner_rev_at_start;
    gw_bb15_plan_payload(st,conn_id,sid,frag == 3u ? 0u : 1u,joined,n,now_ms,plan);
}

/* Caller already serializes outgoing GATT calls. Reserve only the exact slot
 * generation against normal timeouts while the vendor function runs unlocked. */
typedef struct {
    int valid;
    int pinned;
    int route_to_bb15;
    int conn_id;
    uint32_t conn_epoch;
    uint32_t owner_rev;
    int touch_profile_ts;
    int had_frag_update;
    uint32_t frag_chain_id;
    gw_bb15_tx_mut_kind_t mut_kind;
    int profile_idx;
    uint32_t profile_slot_gen;
    uint16_t sess_count;
    uint64_t sess_mask[GW_BB15_BRIDGE_SESS_WORDS];
} gw_bb15_tx_settle_t;

static void gw_bb15_pin_tx_slot(gw_bb15_bridge_state_t* st, int route_to_bb15, int conn_id,
                                int profile_idx, uint32_t profile_slot_gen, int pin) {
    if (!st || !route_to_bb15 || profile_idx < 0 || profile_idx >= (int)GW_BB15_BRIDGE_MAX_PROFILES) return;
    gw_bb15_bridged_profile_t* e = &st->profiles[profile_idx];
    if (e->state == GW_BB15_PF_UNUSED || e->conn_id != conn_id || e->slot_gen != profile_slot_gen) return;
    if (pin) ++e->tx_pins;
    else if (e->tx_pins && !--e->tx_pins && e->retire_empty && !e->session_count)
        memset(e, 0, sizeof(*e)); /* settle a last-SID revocation after success/failure */
}

static void gw_bb15_pin_tx(gw_bb15_bridge_state_t* st, const gw_bb15_tx_plan_t* p, int pin) {
    if (!p) return;
    gw_bb15_pin_tx_slot(st, p->route_to_bb15, p->conn_id, p->profile_idx, p->profile_slot_gen, pin);
}

static void gw_bb15_make_tx_settle(const gw_bb15_tx_plan_t* plan, uint32_t frag_chain_id,
                                   int pinned, gw_bb15_tx_settle_t* out) {
    memset(out, 0, sizeof(*out));
    if (!plan) return;
    out->valid = 1;
    out->pinned = pinned;
    out->route_to_bb15 = plan->route_to_bb15;
    out->conn_id = plan->conn_id;
    out->conn_epoch = plan->conn_epoch;
    out->owner_rev = plan->owner_rev;
    out->touch_profile_ts = plan->touch_profile_ts;
    out->had_frag_update = plan->update_tx_frag;
    out->frag_chain_id = frag_chain_id;
    out->mut_kind = plan->mut_kind;
    out->profile_idx = plan->profile_idx;
    out->profile_slot_gen = plan->profile_slot_gen;
    out->sess_count = plan->sess_count;
    memcpy(out->sess_mask, plan->sess_mask, sizeof(out->sess_mask));
}

static void gw_bb15_bridge_commit_tx_frag(gw_bb15_bridge_state_t* st, const gw_bb15_tx_plan_t* plan) {
    if (!st || !plan || !plan->update_tx_frag) return;
    if (!plan->conn_epoch || gw_bb15_br_get_conn_epoch(st, plan->conn_id) != plan->conn_epoch) return;
    if (plan->tx_frag_start) {
        gw_bb15_s1_frag_t* tf = gw_bb15_br_alloc_frag(st, st->tx_frags, plan->conn_id);
        memset(tf, 0, sizeof(*tf));
        tf->in_use = 1;
        tf->conn_id = plan->conn_id;
        tf->decided = plan->tx_frag_decided;
        tf->route_to_bb15 = plan->tx_frag_route_bb15;
        tf->overflow = plan->tx_frag_overflow;
        tf->bound_profile_idx = plan->profile_idx;
        tf->bound_slot_gen = plan->profile_slot_gen;
        tf->owner_rev_at_start = plan->owner_rev;
        tf->sc = plan->sc;
        memcpy(tf->reasm_buf, plan->tx_frag_chunk, plan->tx_frag_chunk_len);
        tf->reasm_len = plan->tx_frag_chunk_len;
    } else {
        gw_bb15_s1_frag_t* tf = gw_bb15_br_find_frag(st->tx_frags, plan->conn_id);
        if (tf) {
            tf->sc = plan->sc;
            if (plan->tx_frag_finish) {
                memset(tf, 0, sizeof(*tf));
            } else if (!tf->overflow && tf->reasm_len + plan->tx_frag_chunk_len <= GW_BB15_BRIDGE_REASM_CAP) {
                memcpy(tf->reasm_buf + tf->reasm_len, plan->tx_frag_chunk, plan->tx_frag_chunk_len);
                tf->reasm_len += plan->tx_frag_chunk_len;
            } else {
                if (!tf->overflow && tf->reasm_len < GW_BB15_BRIDGE_REASM_CAP) {
                    size_t room = GW_BB15_BRIDGE_REASM_CAP - tf->reasm_len;
                    size_t cp = plan->tx_frag_chunk_len < room ? plan->tx_frag_chunk_len : room;
                    memcpy(tf->reasm_buf + tf->reasm_len, plan->tx_frag_chunk, cp);
                    tf->reasm_len += cp;
                }
                tf->overflow = 1;
            }
        }
    }
}

static void gw_bb15_bridge_commit_tx_settle(gw_bb15_bridge_state_t* st,
                                            const gw_bb15_tx_settle_t* s, int64_t now_ms) {
    if (!st || !s || !s->valid) return;
    if (!s->conn_epoch || gw_bb15_br_get_conn_epoch(st, s->conn_id) != s->conn_epoch) return;
    int committed_idx = -1;
    if (s->touch_profile_ts &&
        s->profile_idx >= 0 && s->profile_idx < (int)GW_BB15_BRIDGE_MAX_PROFILES) {
        gw_bb15_bridged_profile_t* e = &st->profiles[s->profile_idx];
        if (e->state != GW_BB15_PF_UNUSED && e->conn_id == s->conn_id &&
            e->slot_gen == s->profile_slot_gen) {
            e->state_ts_ms = now_ms;
            committed_idx = s->profile_idx;
        }
    }
    if (s->mut_kind == GW_BB15_TX_MUT_INSTALL_SESSIONS &&
        s->profile_idx >= 0 && s->profile_idx < (int)GW_BB15_BRIDGE_MAX_PROFILES) {
        gw_bb15_bridged_profile_t* e = &st->profiles[s->profile_idx];
        if (e->state != GW_BB15_PF_UNUSED && e->conn_id == s->conn_id &&
            e->slot_gen == s->profile_slot_gen) {
            uint64_t filtered[GW_BB15_BRIDGE_SESS_WORDS];
            memset(filtered, 0, sizeof(filtered));
            for (unsigned w = 0; w < GW_BB15_BRIDGE_SESS_WORDS; ++w) {
                uint64_t bits = s->sess_mask[w];
                while (bits != 0ULL) {
                    uint64_t lsb = bits & (0ULL - bits);
                    unsigned bit = 0u;
                    while (((1ULL << bit) & lsb) == 0ULL) {
                        bit++;
                    }
                    uint16_t sid = (uint16_t)((w << 6) | bit);
                    if (e->sess_claim_rev[sid] == 0u ||
                        (int32_t)(e->sess_claim_rev[sid] - s->owner_rev) <= 0) {
                        filtered[w] |= lsb;
                    }
                    bits ^= lsb;
                }
            }
            uint16_t surviving = gw_bb15_mask_count(filtered);
            if (surviving > 0u) {
                gw_bb15_br_revoke_mask(st, s->conn_id, filtered, s->profile_idx, 0);
                memcpy(e->sess_mask, filtered, sizeof(filtered));
                e->session_count = surviving;
                e->retire_empty = 0;
                e->closing_gen = 0u;
                e->state = GW_BB15_PF_ESTABLISHED;
                e->state_ts_ms = now_ms;
                committed_idx = s->profile_idx;
            } else {
                memset(e, 0, sizeof(*e));
            }
        }
    } else if (s->mut_kind == GW_BB15_TX_MUT_CLEAR_PROFILE &&
               s->profile_idx >= 0 && s->profile_idx < (int)GW_BB15_BRIDGE_MAX_PROFILES) {
        gw_bb15_bridged_profile_t* e = &st->profiles[s->profile_idx];
        if (e->state != GW_BB15_PF_UNUSED && e->conn_id == s->conn_id &&
            e->slot_gen == s->profile_slot_gen) {
            memset(e, 0, sizeof(*e));
        }
    } else if (s->mut_kind == GW_BB15_TX_MUT_MARK_CLOSING &&
               s->profile_idx >= 0 && s->profile_idx < (int)GW_BB15_BRIDGE_MAX_PROFILES) {
        gw_bb15_bridged_profile_t* e = &st->profiles[s->profile_idx];
        if (e->state != GW_BB15_PF_UNUSED && e->conn_id == s->conn_id &&
            e->slot_gen == s->profile_slot_gen) {
            e->state = GW_BB15_PF_CLOSING;
            e->closing_gen = e->slot_gen;
            e->state_ts_ms = now_ms;
            committed_idx = s->profile_idx;
        }
    } else if (s->mut_kind == GW_BB15_TX_MUT_REVOKE_AA15_SESSIONS && s->sess_count > 0u) {
        gw_bb15_br_revoke_mask(st, s->conn_id, s->sess_mask, -1, 1);
    }
    gw_bb15_br_expire_stale(st, now_ms, committed_idx);
}

static inline void gw_bb15_bridge_commit_tx(gw_bb15_bridge_state_t* st, const gw_bb15_tx_plan_t* plan) {
    if (!st || !plan) return;
    if (!plan->conn_epoch || gw_bb15_br_get_conn_epoch(st, plan->conn_id) != plan->conn_epoch) return;
    gw_bb15_bridge_commit_tx_frag(st, plan);
    gw_bb15_tx_settle_t settle;
    gw_bb15_make_tx_settle(plan, 0u, 0, &settle);
    gw_bb15_bridge_commit_tx_settle(st, &settle, plan->now_ms);
}
/* END GW_BB15_HOST_TESTABLE_POST_HANDOFF_BRIDGE */

static gw_bb15_bridge_state_t g_bb15_bridge;

/*
 * Active 0000aa15 / RFCOMM OAF sessions & MCU->OAF multi-channel bridge:
 *   - Channel 0 (wear:devicemanager): 1034/1038/1040/1054/1095/1105/1118 -> cmd 5/7/8/73/15/35/166
 *   - Channel 1 (wear:health):        7941 / 9907 -> cmd 135 (up to 16 KB HeyHealthService sync)
 *   - Channel 2 (wear:sports):        10007/10011/10000 -> cmd 12/14/44
 *   Plus dynamic BLE/RFCOMM link state pushed over abstract SOCK_DGRAM @gw_oww251_dcc_events ->
 *   dccservice_stub (7216) for both iOS BLE and Android Classic BT RFCOMM HeyTap Health.
 */
static uint16_t g_aa15_dm_session_id = 0;
static int g_aa15_dm_conn_id = -1;
static uint16_t g_aa15_health_session_id = 0;
static int g_aa15_health_conn_id = -1;
static uint16_t g_aa15_sports_session_id = 0;
static int g_aa15_sports_conn_id = -1;
static uint16_t g_aa15_oobe_session_id = 0;
static int g_aa15_oobe_conn_id = -1;
static int g_aa15_ancs_conn_id = -1;
static uint8_t g_aa15_ancs_ble_bda[6];
static int g_aa15_ancs_has_ble = 0;
static int g_dm_bridge_started = 0;

typedef struct {
    int conn_id;
    int is_synth;
    int uncertain; /* no subsequent same-connection credit until a lost receipt settles */
    int outbox_piece;
    uint32_t entry_seq;
    gw_bb15_tx_settle_t settle;
} gw_gatts_ind_q_entry_t;

static gw_gatts_ind_q_entry_t g_gatts_ind_q[GW_MAX_GATTS_IND_QUEUE];
static unsigned g_gatts_ind_q_head = 0;
static unsigned g_gatts_ind_q_count = 0;
static uint32_t g_gatts_ind_q_next_seq = 0u;
static uint32_t g_tx_frag_chain_seq = 0u;

#define GW_TX_OUTBOX_MAX_PIECES (GW_BB15_RX_HOLD_MAX_FRAMES + 4u)
typedef struct {
    uint16_t off;
    uint16_t len;
    int server_if;
    int handle;
    int confirm;
    int swallow_cb;
    gw_bb15_tx_settle_t settle;
} gw_tx_outbox_piece_t;

typedef struct {
    int in_use;
    int conn_id;
    int pumping;
    int in_flight;
    int sync_caller_active;
    int sync_failed;
    int last_piece_failed;
    unsigned pending_local_credits;
    uint32_t active_frag_chain_id;
    uint32_t failed_frag_chain_id;
    unsigned head;
    unsigned count;
    uint32_t byte_used;
    gw_bb15_tx_plan_t route_plan;
    int has_route_plan;
    gw_tx_outbox_piece_t pieces[GW_TX_OUTBOX_MAX_PIECES];
    uint8_t bytes[GW_BB15_HOLD_BYTES + 1024u];
} gw_tx_outbox_t;

static gw_tx_outbox_t g_tx_outboxes[GW_BB15_BRIDGE_MAX_FRAG_CONNS];
/* Backend completions carry only conn_id. FIFO cookies distinguish the
 * currently awaited rejection from app, expired or other synthetic sends. */
static int g_reject_ticket, g_reject_wait_ticket, g_reject_receipt;
static pthread_cond_t g_reject_cv;
static pthread_once_t g_piece_cv_once = PTHREAD_ONCE_INIT;
static int g_piece_cv_ready;
static void gw_piece_cv_init(void) {
    pthread_condattr_t attr;
    if (pthread_condattr_init(&attr)) return;
    if (!pthread_condattr_setclock(&attr,CLOCK_MONOTONIC) && !pthread_cond_init(&g_reject_cv,&attr))
        g_piece_cv_ready = 1;
    pthread_condattr_destroy(&attr);
}
static int gw_piece_deadline(struct timespec* until) {
    pthread_once(&g_piece_cv_once,gw_piece_cv_init);
    if (!g_piece_cv_ready || clock_gettime(CLOCK_MONOTONIC,until) != 0) return 0;
    until->tv_sec += 2;
    return 1;
}

typedef struct {
    int in_use;
    uint8_t channel;
    uint8_t cmd_id;
    int64_t enqueued_ms;
    size_t payload_len;
    uint8_t* payload;
} gw_oaf_pending_item_t;

typedef struct {
    gw_oaf_pending_item_t items[GW_OAF_PENDING_Q_CAP];
    unsigned count;
} gw_oaf_pending_queue_t;

static gw_oaf_pending_queue_t g_oaf_pending_q;
static int g_oaf_flush_workers = 0;
static uint8_t g_oaf_pending_open_mask = 0u;

static void load_aosp_backend_once(void);
static void reset_bb15_shadow_locked(void);
static void notify_dcc_ancs_state(int connected);
static void notify_dcc_oaf_link_state(int connected, int is_rfcomm);
static int send_oaf_inbound_to_dcc(uint8_t channel, uint8_t cmd_id,
                                   const uint8_t* payload, size_t payload_len);
static void spawn_oaf_channel_open_worker(uint8_t opened_mask);
static int is_coloros17_multilink_dm(void);
static void ensure_dm_bridge_started(void);
static void schedule_a319_bb15_adv_start(const char* reason, int delay_ms, uint32_t retry);
static int a319_bb15_adv_unregister_now(void* adv_iface, int adv_id, const char* reason);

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

static const char* get_watch_market_name(void) {
    static char s_cached[48] = {0};
    if (s_cached[0] != '\0') {
        return s_cached;
    }
    typedef int (*sys_prop_get_fn)(const char*, char*);
    sys_prop_get_fn prop_get = (sys_prop_get_fn)dlsym(RTLD_DEFAULT, "__system_property_get");
    const char* chosen = "OPPO Watch X2";
    char model[92] = {0};
    char market[92] = {0};
    if (prop_get) {
        if (prop_get("ro.product.model", model) > 0) {
            if (strcmp(model, "OWW261") == 0) {
                chosen = "OPPO Watch X3";
            } else if (strcmp(model, "OWW263") == 0) {
                chosen = "OPPO Watch X3 Mini";
            }
        }
        if (strcmp(chosen, "OPPO Watch X2") == 0 &&
            prop_get("ro.product.marketname", market) > 0 &&
            strncmp(market, "OPPO Watch ", 11) == 0 &&
            strlen(market) < 32) {
            chosen = market;
        }
    }
    snprintf(s_cached, sizeof(s_cached), "%s", chosen);
    return s_cached;
}

static void format_watch_bt_name(char* out, size_t out_sz, int has_mac, const uint8_t mac[6]) {
    const char* base = get_watch_market_name();
    memset(out, 0, out_sz);
    if (has_mac) {
        snprintf(out, out_sz, "%s %02X%02X",
                 base, (unsigned)mac[4], (unsigned)mac[5]);
    } else {
        snprintf(out, out_sz, "%s", base);
    }
}

/*
 * Commit "<OPPO Watch X2|X3> [XXXX]" to Fluoride (HCI_Write_Local_Name + BLE GAP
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
        int was_rfcomm_ancs = g_rfcomm_ancs_active;
        g_bt_state_on = 0;
        g_a319_submit_phase = ADV_SUBMIT_IDLE;  /* controller is actually OFF */
        memset(g_adv_unretired_ids, 0, sizeof(g_adv_unretired_ids));
        g_bdname_committed_on = 0;
        g_bdname_committed_with_mac = 0;
        g_pending_mcu_ping_reply = 0;
        g_rfcomm_ancs_active = 0;
        if (g_aa15_ancs_conn_id >= 0 || was_rfcomm_ancs) {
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
    if (state == BT_STATE_ON) {
        schedule_a319_bb15_adv_start("BT_STATE_ON", 150, 0u);
    }
}

static int is_default_watch_mac_name(const char* val, int len) {
    if (!val || len <= 0) {
        return 0;
    }
    while (len > 0 && val[len - 1] == '\0') {
        --len;
    }
    /* Exact pattern: "<market_name> XXXX" (4 uppercase hex digits). */
    const char* base = get_watch_market_name();
    const size_t blen = strlen(base);
    if ((size_t)len != blen + 5 || memcmp(val, base, blen) != 0 || val[blen] != ' ') {
        return 0;
    }
    for (size_t i = blen + 1; i < blen + 5; ++i) {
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
        if (newly_got_mac) {
            schedule_a319_bb15_adv_start("BDADDR_arrived", 150, 0u);
        }
        return;
    }
    if (!properties || num_properties <= 0) {
        orig_cb(status, num_properties, properties);
        return;
    }

    int bdname_idx = -1;
    int need_override = 0;
    const char* base_market_name = get_watch_market_name();
    for (int i = 0; i < num_properties; ++i) {
        if (properties[i].type == BT_PROPERTY_BDNAME) {
            bdname_idx = i;
            const char* cur = (const char*)properties[i].val;
            int cur_len = properties[i].len;
            if (is_placeholder_bt_name(cur, cur_len)) {
                need_override = 1;
            } else if (has_mac && prop_str_equals(cur, cur_len, base_market_name)) {
                pthread_mutex_lock(&g_shim_lock);
                if (!g_bdname_committed_with_mac && !g_user_custom_name) {
                    need_override = 1;
                }
                pthread_mutex_unlock(&g_shim_lock);
            } else if (is_default_watch_mac_name(cur, cur_len)) {
                /* Persisted default watch name ("OPPO Watch X2/X3 XXXX"). */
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
            schedule_a319_bb15_adv_start("BDADDR_arrived", 150, 0u);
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
            if (newly_got_mac) {
                schedule_a319_bb15_adv_start("BDADDR_arrived", 150, 0u);
            }
            return;
        }
    }
    memcpy(out_props, properties, (size_t)num_properties * sizeof(gw_bt_property_t));
    out_props[bdname_idx].val = name_buf;
    out_props[bdname_idx].len = new_len;

    orig_cb(status, num_properties, out_props);
    try_commit_watch_bdname("adapter_properties_cb");
    if (newly_got_mac) {
        schedule_a319_bb15_adv_start("BDADDR_arrived", 150, 0u);
    }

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

static void gw_tx_settle_unpin_locked(gw_bb15_tx_settle_t* s) {
    if (s && s->valid && s->pinned) {
        gw_bb15_pin_tx_slot(&g_bb15_bridge, s->route_to_bb15, s->conn_id,
                            s->profile_idx, s->profile_slot_gen, 0);
        s->pinned = 0;
    }
}

static gw_tx_outbox_t* gw_tx_outbox_find_locked(int conn_id) {
    if (conn_id < 0) return NULL;
    for (unsigned i = 0; i < GW_BB15_BRIDGE_MAX_FRAG_CONNS; ++i) {
        if (g_tx_outboxes[i].in_use && g_tx_outboxes[i].conn_id == conn_id) {
            return &g_tx_outboxes[i];
        }
    }
    return NULL;
}

static gw_tx_outbox_t* gw_tx_outbox_ensure_locked(int conn_id) {
    gw_tx_outbox_t* ob = gw_tx_outbox_find_locked(conn_id);
    if (ob) return ob;
    if (conn_id < 0) return NULL;
    for (unsigned i = 0; i < GW_BB15_BRIDGE_MAX_FRAG_CONNS; ++i) {
        if (!g_tx_outboxes[i].in_use) {
            memset(&g_tx_outboxes[i], 0, sizeof(g_tx_outboxes[i]));
            g_tx_outboxes[i].in_use = 1;
            g_tx_outboxes[i].conn_id = conn_id;
            return &g_tx_outboxes[i];
        }
    }
    return NULL;
}

static void gw_tx_outbox_clear_conn_locked(int cid) {
    for (unsigned i = 0; i < GW_BB15_BRIDGE_MAX_FRAG_CONNS; ++i) {
        gw_tx_outbox_t* ob = &g_tx_outboxes[i];
        if (!ob->in_use || (cid >= 0 && ob->conn_id != cid)) continue;
        for (unsigned k = 0; k < ob->count; ++k) {
            unsigned idx = (ob->head + k) % GW_TX_OUTBOX_MAX_PIECES;
            gw_tx_settle_unpin_locked(&ob->pieces[idx].settle);
        }
        ob->head = 0u;
        ob->count = 0u;
        ob->byte_used = 0u;
        ob->in_flight = 0;
        ob->pending_local_credits = 0u;
        ob->has_route_plan = 0;
        if (!ob->pumping && !ob->sync_caller_active) {
            memset(ob, 0, sizeof(*ob));
        } else {
            ob->sync_failed = 1;
        }
    }
}

static void gw_bb15_reset_runtime_locked(int cid) {
    gw_tx_outbox_clear_conn_locked(cid);
    gw_bb15_bridge_reset(&g_bb15_bridge,cid);
    if (g_reject_wait_ticket) pthread_cond_signal(&g_reject_cv);
}

static void gatts_ind_q_clear_locked(void) {
    for (unsigned i = 0; i < g_gatts_ind_q_count; ++i) {
        unsigned idx = (g_gatts_ind_q_head + i) % GW_MAX_GATTS_IND_QUEUE;
        gw_tx_settle_unpin_locked(&g_gatts_ind_q[idx].settle);
    }
    g_gatts_ind_q_head = 0u;
    g_gatts_ind_q_count = 0u;
    gw_tx_outbox_clear_conn_locked(-1);
}

static uint32_t gatts_ind_q_push_ex_locked(int conn_id, int is_synth, int outbox_piece,
                                           const gw_bb15_tx_settle_t* settle) {
    if (g_gatts_ind_q_count >= GW_MAX_GATTS_IND_QUEUE) return 0u; /* no credit eviction */
    unsigned idx = (g_gatts_ind_q_head + g_gatts_ind_q_count) % GW_MAX_GATTS_IND_QUEUE;
    for (unsigned i = 0; i < g_gatts_ind_q_count; ++i) {
        unsigned j = (g_gatts_ind_q_head+i)%GW_MAX_GATTS_IND_QUEUE;
        if (g_gatts_ind_q[j].conn_id==conn_id && g_gatts_ind_q[j].uncertain) return 0u;
    }
    uint32_t seq = ++g_gatts_ind_q_next_seq;
    if (seq == 0u) seq = ++g_gatts_ind_q_next_seq;
    memset(&g_gatts_ind_q[idx], 0, sizeof(g_gatts_ind_q[idx]));
    g_gatts_ind_q[idx].conn_id = conn_id;
    g_gatts_ind_q[idx].is_synth = is_synth;
    g_gatts_ind_q[idx].outbox_piece = outbox_piece;
    g_gatts_ind_q[idx].entry_seq = seq;
    if (settle) g_gatts_ind_q[idx].settle = *settle;
    g_gatts_ind_q_count++;
    return seq;
}

static int gatts_ind_q_push_locked(int conn_id, int is_synth) {
    return gatts_ind_q_push_ex_locked(conn_id, is_synth, 0, NULL) != 0u ? 1 : 0;
}

static int gatts_ind_q_pop_entry_conn_locked(int conn_id, gw_gatts_ind_q_entry_t* out_entry) {
    for (unsigned i = 0; i < g_gatts_ind_q_count; ++i) {
        unsigned idx = (g_gatts_ind_q_head + i) % GW_MAX_GATTS_IND_QUEUE;
        if (g_gatts_ind_q[idx].conn_id == conn_id) {
            if (out_entry) {
                *out_entry = g_gatts_ind_q[idx];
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

static int gatts_ind_q_remove_seq_locked(uint32_t seq, gw_gatts_ind_q_entry_t* out_entry) {
    if (!seq) return 0;
    for (unsigned i = 0; i < g_gatts_ind_q_count; ++i) {
        unsigned idx = (g_gatts_ind_q_head + i) % GW_MAX_GATTS_IND_QUEUE;
        if (g_gatts_ind_q[idx].entry_seq == seq) {
            if (out_entry) *out_entry = g_gatts_ind_q[idx];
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
            gw_tx_settle_unpin_locked(&g_gatts_ind_q[idx].settle);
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
        } else {
            gw_tx_settle_unpin_locked(&g_gatts_ind_q[src].settle);
        }
    }
    g_gatts_ind_q_count = dst_off;
    gw_tx_outbox_clear_conn_locked(conn_id);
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

typedef struct {
    uint32_t work_mode;
    uint32_t req_f2;
    uint32_t f3;
    uint32_t phone_type;
    uint32_t pairing_seq;
    int has_f4;
    int has_f5;
    int has_f6;
    size_t f6_len;
    uint8_t f6[6];
} gw_dm_work_mode_req_t;

/*
 * Parse MCU DM_WORK_MODE(35) protobuf for both X2 (2-3 varint fields) and X3 A.318
 * (m55c0.bin 0x1071cf84: f1=work_mode, f2=req_seq, f3=1, f4=phone_type, f5=pairing_seq,
 * f6=bytes[6] MAC), while rejecting AP HeyDeviceCompanion PeerDeviceInfo(35) (f1 is string).
 */
static int parse_dm_work_mode_req(const uint8_t* pb, size_t len, gw_dm_work_mode_req_t* out) {
    if (!pb || len < 2u || len > 40u || !out) {
        return 0;
    }
    gw_dm_work_mode_req_t tmp;
    memset(&tmp, 0, sizeof(tmp));
    size_t pos = 0u;
    int saw_field = 0;
    while (pos < len) {
        uint64_t tag = 0u;
        if (!parse_pb_varint64(pb, len, &pos, &tag)) {
            return 0;
        }
        uint32_t fnum = (uint32_t)(tag >> 3);
        uint32_t wtype = (uint32_t)(tag & 7u);
        if (fnum == 0u || fnum > 6u) {
            return 0;
        }
        if (fnum <= 5u) {
            if (wtype != 0u) {
                return 0;
            }
            uint64_t val = 0u;
            if (!parse_pb_varint64(pb, len, &pos, &val)) {
                return 0;
            }
            saw_field = 1;
            if (fnum == 1u) {
                tmp.work_mode = (uint32_t)val;
            } else if (fnum == 2u) {
                tmp.req_f2 = (uint32_t)val;
            } else if (fnum == 3u) {
                tmp.f3 = (uint32_t)val;
            } else if (fnum == 4u) {
                tmp.phone_type = (uint32_t)val;
                tmp.has_f4 = 1;
            } else if (fnum == 5u) {
                tmp.pairing_seq = (uint32_t)val;
                tmp.has_f5 = 1;
            }
        } else {
            /* fnum == 6: optional 6-byte BT MAC (bytes) */
            if (wtype != 2u) {
                return 0;
            }
            uint64_t slen = 0u;
            if (!parse_pb_varint64(pb, len, &pos, &slen) || slen > 6u || slen > (uint64_t)(len - pos)) {
                return 0;
            }
            if (slen > 0u) {
                memcpy(tmp.f6, pb + pos, (size_t)slen);
            }
            tmp.f6_len = (size_t)slen;
            tmp.has_f6 = 1;
            pos += (size_t)slen;
            saw_field = 1;
        }
    }
    if (!saw_field) {
        return 0;
    }
    *out = tmp;
    return 1;
}

static size_t build_dm_work_mode_reply_v2(uint8_t out[64], uint16_t session_id,
                                          const gw_dm_work_mode_req_t* req) {
    uint8_t body[56];
    size_t pos = 0u;
    write_be16(body + pos, (uint16_t)(session_id << 2));
    pos += 2u;
    body[pos++] = 0x00u; /* OAF app-layer data sub-header */
    body[pos++] = (uint8_t)GW_OAF_DM_CMD_WORK_MODE;
    /* X3 A.318 nanopb DM_WORK_MODE reply (m55c0.bin 0x1033c6f0..0x1033c8e6):
     * f1=1 (Smart), f2=echo req_seq, f3=1 (constant), plus echoed f4/f5/f6 if present. */
    body[pos++] = 0x08u; /* field 1 (work_mode): 1 = Smart/AP mode */
    body[pos++] = (uint8_t)GW_OAF_DM_WORK_MODE_SMART;
    body[pos++] = 0x10u; /* field 2 (req_seq): echoed from incoming request */
    pos += encode_pb_varint32(body + pos, req ? req->req_f2 : 0u);
    body[pos++] = 0x18u; /* field 3: constant 1 on X3 A.318 */
    body[pos++] = 0x01u;
    if (req && req->has_f4) {
        body[pos++] = 0x20u;
        pos += encode_pb_varint32(body + pos, req->phone_type);
    }
    if (req && req->has_f5) {
        body[pos++] = 0x28u;
        pos += encode_pb_varint32(body + pos, req->pairing_seq);
    }
    if (req && req->has_f6 && req->f6_len <= 6u) {
        body[pos++] = 0x32u;
        body[pos++] = (uint8_t)req->f6_len;
        if (req->f6_len > 0u) {
            memcpy(body + pos, req->f6, req->f6_len);
            pos += req->f6_len;
        }
    }
    return oaf_wrap_frame(out, body, pos);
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

/* X2 uses an increasing response sequence in f3. X3 uses a constant
 * even when the phone omits the optional pairing fields. */
static size_t build_watch_dm_reply(uint8_t out[64], uint16_t session_id,
                                   const gw_dm_work_mode_req_t* req, uint32_t seq) {
    char model[PROP_VALUE_MAX] = {0};
    if (!req->has_f4 && !req->has_f5 && !req->has_f6 &&
        __system_property_get("ro.product.model", model) > 0 &&
        strcmp(model, "OWW251") == 0) {
        return build_dm_work_mode_reply(out, session_id, req->req_f2, seq);
    }
    return build_dm_work_mode_reply_v2(out, session_id, req);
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
    gw_bb15_reset_runtime_locked(conn_id);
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

static size_t build_oaf_sc_accept_rsp(uint8_t out[128], uint16_t remote_id,
                                      uint16_t local_id, const char* prof,
                                      uint16_t session_id) {
    if (!prof || session_id == 0u || session_id > 0x3fffu) {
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
    body[pos++] = 0x00u; /* statusCode = 0 (SUCCESS) */
    body[pos++] = 0x00u;
    body[pos++] = 0x01u; /* nSessions = 1 */
    write_be16(body + pos, session_id);
    pos += 2u;
    return oaf_wrap_frame(out, body, pos);
}

static size_t build_oaf_st_accept_rsp(uint8_t out[128], uint16_t remote_id,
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
    body[pos++] = 0x04u; /* messageType = 4 (ServiceTerminationResponse) */
    write_be16(body + pos, remote_id);
    pos += 2u;
    write_be16(body + pos, local_id);
    pos += 2u;
    memcpy(body + pos, prof, plen);
    pos += plen;
    body[pos++] = (uint8_t)';';
    body[pos++] = 0x00u; /* statusCode = 0 (SUCCESS) */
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
    uint8_t* body = (uint8_t*)malloc(payload_len + 4u);
    if (!body) {
        return 0u;
    }
    write_be16(body, (uint16_t)(session_id << 2));
    body[2] = 0x00u; /* OAF app-layer data sub-header */
    body[3] = cmd_id;
    if (payload_len > 0u) {
        memcpy(body + 4u, payload, payload_len);
    }
    size_t flen = oaf_wrap_frame(out, body, 4u + payload_len);
    free(body);
    return flen;
}

/*
 * Build a single BLE AFFragmenter OAF fragment frame (ProtocolFrameUtils.formProtocolHeader):
 *   frag_mode: 1 = FIRST_FRAGMENT, 2 = MIDDLE_FRAGMENT, 3 = LAST_FRAGMENT.
 *   chunk points into the [0x00, cmd_id, protobuf...] stream.
 */
static size_t build_oaf_ble_fragment_frame(uint8_t* out, size_t out_cap, uint16_t session_id,
                                           uint8_t frag_mode,
                                           const uint8_t* chunk, size_t chunk_len) {
    if (!out || !chunk || chunk_len == 0u || session_id == 0u || session_id > 0x3fffu ||
        chunk_len > GW_OAF_BLE_MAX_UNFRAG_PAYLOAD + 2u ||
        out_cap < chunk_len + 8u) {
        return 0u;
    }
    uint8_t body[GW_OAF_BLE_MAX_UNFRAG_PAYLOAD + 4u];
    write_be16(body, (uint16_t)((session_id << 2) | (frag_mode & 0x03u)));
    memcpy(body + 2u, chunk, chunk_len);
    return oaf_wrap_frame(out, body, 2u + chunk_len);
}

static int aa15_live_conn_get_bda_locked(int conn_id, uint8_t out_bda[6]) {
    for (unsigned i = 0; i < GW_MAX_BB15_CONNS; ++i) {
        if (g_aa15_live_conns[i].in_use && g_aa15_live_conns[i].conn_id == conn_id &&
            g_aa15_live_conns[i].has_bda) {
            memcpy(out_bda, g_aa15_live_conns[i].bda, 6);
            return 1;
        }
    }
    return 0;
}

static void notify_dcc_event_v2(uint8_t ev_type, uint8_t ev_val, const char* label) {
    uint8_t ble_bda[6];
    uint8_t bt_bda[6];
    int has_ble = 0;
    int has_bt = 0;
    memset(ble_bda, 0, sizeof(ble_bda));
    memset(bt_bda, 0, sizeof(bt_bda));
    pthread_mutex_lock(&g_shim_lock);
    if (g_aa15_ancs_has_ble) {
        memcpy(ble_bda, g_aa15_ancs_ble_bda, 6);
        has_ble = 1;
    }
    if (g_rfcomm_has_bt) {
        memcpy(bt_bda, g_rfcomm_bt_bda, 6);
        has_bt = 1;
    }
    pthread_mutex_unlock(&g_shim_lock);

    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        ALOGE("%s event socket() failed errno=%d", label, errno);
        return;
    }
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    const size_t name_len = strlen(GW_DCC_EVENTS_SOCK_NAME);
    addr.sun_path[0] = '\0';
    memcpy(addr.sun_path + 1, GW_DCC_EVENTS_SOCK_NAME, name_len);
    const socklen_t addr_len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1u + name_len);

    /* v2 18B GWEV packet: [0..3]='GWEV', [4]=type(1=ANCS,4=OAF_LINK), [5]=val,
     * [6..11]=ble_bda (or zeros), [12..17]=bt_bda (or zeros). */
    uint8_t pkt[18];
    memset(pkt, 0, sizeof(pkt));
    pkt[0] = (uint8_t)'G';
    pkt[1] = (uint8_t)'W';
    pkt[2] = (uint8_t)'E';
    pkt[3] = (uint8_t)'V';
    pkt[4] = ev_type;
    pkt[5] = ev_val;
    if (has_ble) {
        memcpy(pkt + 6, ble_bda, 6);
    }
    if (has_bt) {
        memcpy(pkt + 12, bt_bda, 6);
    }
    ssize_t rc = sendto(fd, pkt, sizeof(pkt), MSG_DONTWAIT,
                        (const struct sockaddr*)&addr, addr_len);
    int saved_err = errno;
    close(fd);
    if (rc < 0) {
        ALOGI("%s event sendto(@%s, val=%u) deferred errno=%d",
              label, GW_DCC_EVENTS_SOCK_NAME, (unsigned)ev_val, saved_err);
    } else if (has_ble || has_bt) {
        ALOGI("Notified dccservice_stub %s=%u (ble=%02X:%02X:%02X:%02X:%02X:%02X, bt=%02X:%02X:%02X:%02X:%02X:%02X) over @%s",
              label, (unsigned)ev_val,
              (unsigned)ble_bda[0], (unsigned)ble_bda[1], (unsigned)ble_bda[2],
              (unsigned)ble_bda[3], (unsigned)ble_bda[4], (unsigned)ble_bda[5],
              (unsigned)bt_bda[0], (unsigned)bt_bda[1], (unsigned)bt_bda[2],
              (unsigned)bt_bda[3], (unsigned)bt_bda[4], (unsigned)bt_bda[5],
              GW_DCC_EVENTS_SOCK_NAME);
    } else {
        ALOGI("Notified dccservice_stub %s=%u over @%s",
              label, (unsigned)ev_val, GW_DCC_EVENTS_SOCK_NAME);
    }
}

static void notify_dcc_ancs_state(int connected) {
    notify_dcc_event_v2(GW_DCC_EVENT_TYPE_ANCS, (uint8_t)(connected ? 1u : 0u), "ANCS");
}

static void notify_dcc_oaf_link_state(int connected, int is_rfcomm) {
    /* Bit 0: connected (0/1), Bit 1: transport (0=BLE, 1=RFCOMM) */
    uint8_t val = connected ? (uint8_t)(1u | (is_rfcomm ? 2u : 0u)) : 0u;
    notify_dcc_event_v2(GW_DCC_EVENT_TYPE_OAF_LINK, val, "OAF_LINK");
}

static int send_oaf_inbound_to_dcc(uint8_t channel, uint8_t cmd_id,
                                   const uint8_t* payload, size_t payload_len) {
    if (channel > GW_OAF_BRIDGE_CHAN_OOBE || payload_len > GW_OAF_INBOUND_REQ_MAX_PAYLOAD ||
        (payload_len > 0u && !payload)) {
        return -1;
    }
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        ALOGW("GWOR inbound socket() failed errno=%d", errno);
        return -1;
    }
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    const size_t name_len = strlen(GW_DCC_EVENTS_SOCK_NAME);
    addr.sun_path[0] = '\0';
    memcpy(addr.sun_path + 1, GW_DCC_EVENTS_SOCK_NAME, name_len);
    const socklen_t addr_len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1u + name_len);

    uint8_t pkt[8u + GW_OAF_INBOUND_REQ_MAX_PAYLOAD];
    pkt[0] = (uint8_t)'G';
    pkt[1] = (uint8_t)'W';
    pkt[2] = (uint8_t)'O';
    pkt[3] = (uint8_t)'R';
    pkt[4] = cmd_id;
    pkt[5] = channel;
    pkt[6] = (uint8_t)((payload_len >> 8) & 0xffu);
    pkt[7] = (uint8_t)(payload_len & 0xffu);
    if (payload_len > 0u) {
        memcpy(pkt + 8u, payload, payload_len);
    }
    ssize_t rc = sendto(fd, pkt, 8u + payload_len, MSG_DONTWAIT,
                        (const struct sockaddr*)&addr, addr_len);
    int saved_err = errno;
    close(fd);
    if (rc < 0) {
        ALOGW("GWOR inbound sendto(@%s, ch=%u, cmd=%u, len=%zu) failed errno=%d",
              GW_DCC_EVENTS_SOCK_NAME, (unsigned)channel, (unsigned)cmd_id, payload_len, saved_err);
        return -1;
    }
    ALOGI("Forwarded phone->MCU GWOR (ch=%u, cmd=%u, len=%zu) to @%s",
          (unsigned)channel, (unsigned)cmd_id, payload_len, GW_DCC_EVENTS_SOCK_NAME);
    return 0;
}

/*
 * MCU-owned wear:health / wear:health2 sync CIDs (verified 100% disjoint from AP
 * HeyHealthService P2/c.java CIDs {3, 26, 39, 68, 106, 135, 161, 166, 225, 234}).
 */
static int is_mcu_health_sync_cid(uint8_t cid) {
    switch (cid) {
        case 10u:  /* Daily activity detail */
        case 12u:  /* HR detail */
        case 47u:  /* Sleep detail */
        case 53u:  /* HR stat detail */
        case 61u:  /* Workout/record detail */
        case 83u:  /* Sleep breathing / OSA */
        case 85u:  /* SpO2 detail (type 0) */
        case 87u:  /* SpO2 detail (type 1) */
        case 121u: /* Temperature detail */
        case 123u: /* Temperature stats */
        case 198u: /* HRV / Stress detail */
        case 199u: /* HRV / Stress stats */
        case 218u: /* Daily Four Rings stats */
        case 219u: /* Extra daily stats */
        case 229u: /* Health sync timestamp summary */
            return 1;
        default:
            return 0;
    }
}

/*
 * Extract cmd_id and protobuf payload from a validated unfragmented OAF data frame
 * matching expected_session_id.
 */
static int maybe_extract_oaf_unfrag_data_frame(const uint8_t* frame, size_t total,
                                               uint16_t expected_session_id,
                                               uint8_t* out_cmd,
                                               const uint8_t** out_payload,
                                               size_t* out_payload_len) {
    if (!frame || total < 10u || expected_session_id == 0u ||
        !out_cmd || !out_payload || !out_payload_len) {
        return 0;
    }
    uint16_t frame_len = read_be16(frame);
    if (frame_len < 4u || total != (size_t)frame_len + 6u) {
        return 0;
    }
    if (oaf_crc16_arc(frame, 2u) != read_be16(frame + 2u)) {
        return 0;
    }
    const uint8_t* body = frame + 4u;
    uint16_t hdr16 = read_be16(body);
    if ((hdr16 & 0x0003u) != 0u || (uint16_t)(hdr16 >> 2) != expected_session_id) {
        return 0;
    }
    if (body[2] != 0x00u) {
        return 0;
    }
    if (oaf_crc16_arc(body, frame_len) != read_be16(frame + 4u + frame_len)) {
        return 0;
    }
    *out_cmd = body[3];
    *out_payload = (frame_len > 4u) ? (body + 4u) : NULL;
    *out_payload_len = (size_t)frame_len - 4u;
    return 1;
}

/*
 * On X3 A.318, phone HeyTap Health pushes BES2700 MCU permissions via wear:devicemanager
 * cmd 106 (0x6a), whereas AP HeyDeviceCompanion PermissionInfoMessageHandler registers cmd 100
 * (0x64) to write Settings.Global.heytap_app_permission_device_screenshot_system_album.
 * Rewrite cmd 106 -> 100 with recomputed OAF CRC16 and expose the payload for DCC persistence.
 */
static int maybe_rewrite_dm_perm_106_to_100(const uint8_t* frame, size_t total,
                                            uint16_t dm_session_id,
                                            uint8_t* out_buf, size_t out_cap,
                                            size_t* out_len,
                                            const uint8_t** out_payload,
                                            size_t* out_payload_len) {
    if (!out_buf || !out_len || total > out_cap) {
        return 0;
    }
    uint8_t cmd = 0u;
    const uint8_t* pl = NULL;
    size_t plen = 0u;
    if (!maybe_extract_oaf_unfrag_data_frame(frame, total, dm_session_id, &cmd, &pl, &plen)) {
        return 0;
    }
    if (cmd != (uint8_t)GW_OAF_DM_CMD_PERM_NOTIFY_MCU) {
        return 0;
    }
    uint16_t frame_len = read_be16(frame);
    memcpy(out_buf, frame, total);
    out_buf[7] = (uint8_t)GW_OAF_DM_CMD_PERM_NOTIFY_AP;
    uint16_t crc = oaf_crc16_arc(out_buf + 4u, frame_len);
    write_be16(out_buf + 4u + frame_len, crc);
    *out_len = total;
    if (out_payload) {
        *out_payload = (plen > 0u) ? (out_buf + 8u) : NULL;
    }
    if (out_payload_len) {
        *out_payload_len = plen;
    }
    return 1;
}

static void gw_oaf_pending_q_init(gw_oaf_pending_queue_t* q) {
    if (!q) return;
    memset(q, 0, sizeof(*q));
}

static void gw_oaf_pending_q_clear(gw_oaf_pending_queue_t* q) {
    if (!q) return;
    for (unsigned i = 0; i < q->count && i < GW_OAF_PENDING_Q_CAP; ++i) {
        free(q->items[i].payload);
        q->items[i].payload = NULL;
    }
    memset(q, 0, sizeof(*q));
}

static void gw_oaf_pending_q_prune_expired(gw_oaf_pending_queue_t* q, int64_t now_ms) {
    if (!q || q->count == 0u) return;
    unsigned dst = 0u;
    for (unsigned i = 0; i < q->count && i < GW_OAF_PENDING_Q_CAP; ++i) {
        int expired = (now_ms > q->items[i].enqueued_ms &&
                       (now_ms - q->items[i].enqueued_ms) > GW_OAF_PENDING_Q_TTL_MS);
        if (expired) {
            free(q->items[i].payload);
            q->items[i].payload = NULL;
        } else {
            if (dst != i) {
                q->items[dst] = q->items[i];
            }
            dst++;
        }
    }
    for (unsigned i = dst; i < q->count && i < GW_OAF_PENDING_Q_CAP; ++i) {
        memset(&q->items[i], 0, sizeof(q->items[i]));
    }
    q->count = dst;
}

static int gw_oaf_pending_q_push(gw_oaf_pending_queue_t* q, uint8_t channel, uint8_t cmd_id,
                                 const uint8_t* payload, size_t payload_len, int64_t now_ms) {
    if (!q || payload_len > GW_OAF_DM_BRIDGE_MAX_PAYLOAD || (payload_len > 0u && !payload)) {
        return 0;
    }
    gw_oaf_pending_q_prune_expired(q, now_ms);
    uint8_t* copy = NULL;
    if (payload_len > 0u) {
        copy = (uint8_t*)malloc(payload_len);
        if (!copy) {
            return 0;
        }
        memcpy(copy, payload, payload_len);
    }
    if (q->count >= GW_OAF_PENDING_Q_CAP) {
        unsigned ch_counts[4] = {0u, 0u, 0u, 0u};
        unsigned ch_first[4] = {0u, 0u, 0u, 0u};
        int ch_seen[4] = {0, 0, 0, 0};
        for (unsigned i = 0u; i < q->count && i < GW_OAF_PENDING_Q_CAP; ++i) {
            uint8_t c = q->items[i].channel;
            if (q->items[i].in_use && c < 4u) {
                if (!ch_seen[c]) {
                    ch_first[c] = i;
                    ch_seen[c] = 1;
                }
                ch_counts[c]++;
            }
        }
        unsigned best_count = 0u;
        unsigned evict_idx = 0u;
        for (unsigned c = 0u; c < 4u; ++c) {
            if (!ch_seen[c]) continue;
            if (ch_counts[c] > best_count ||
                (ch_counts[c] == best_count && c == (unsigned)channel)) {
                best_count = ch_counts[c];
                evict_idx = ch_first[c];
            }
        }
        free(q->items[evict_idx].payload);
        if (evict_idx + 1u < GW_OAF_PENDING_Q_CAP) {
            memmove(&q->items[evict_idx], &q->items[evict_idx + 1u],
                    (GW_OAF_PENDING_Q_CAP - evict_idx - 1u) * sizeof(q->items[0]));
        }
        q->count = GW_OAF_PENDING_Q_CAP - 1u;
    }
    gw_oaf_pending_item_t* it = &q->items[q->count++];
    it->in_use = 1;
    it->channel = channel;
    it->cmd_id = cmd_id;
    it->enqueued_ms = now_ms;
    it->payload_len = payload_len;
    it->payload = copy;
    return 1;
}

static int gw_oaf_pending_q_pop_channel(gw_oaf_pending_queue_t* q, uint8_t channel,
                                        int64_t now_ms, uint8_t* out_cmd,
                                        uint8_t** out_payload, size_t* out_len) {
    if (!q || !out_cmd || !out_payload || !out_len) {
        return 0;
    }
    gw_oaf_pending_q_prune_expired(q, now_ms);
    for (unsigned i = 0; i < q->count && i < GW_OAF_PENDING_Q_CAP; ++i) {
        if (q->items[i].in_use && q->items[i].channel == channel) {
            *out_cmd = q->items[i].cmd_id;
            *out_payload = q->items[i].payload;
            *out_len = q->items[i].payload_len;
            if (i + 1u < q->count) {
                memmove(&q->items[i], &q->items[i + 1u],
                        (q->count - i - 1u) * sizeof(q->items[0]));
            }
            q->count--;
            memset(&q->items[q->count], 0, sizeof(q->items[0]));
            return 1;
        }
    }
    return 0;
}

/* oaf_profile_matches() is defined once in GW_BB15_HOST_TESTABLE_POST_HANDOFF_BRIDGE above. */

static const char* oaf_bridge_channel_name(uint8_t channel) {
    switch (channel) {
        case GW_OAF_BRIDGE_CHAN_DM:     return "wear:devicemanager";
        case GW_OAF_BRIDGE_CHAN_HEALTH: return "wear:health";
        case GW_OAF_BRIDGE_CHAN_SPORTS: return "wear:sports";
        case GW_OAF_BRIDGE_CHAN_OOBE:   return "wear:oobe";
        default:                        return "unknown";
    }
}

static void snoop_aa15_oaf_locked(int conn_id, const gw_byte_vec_t* vec, const char* dir,
                                  int* out_link_notify, uint8_t* out_opened_mask) {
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
    if (msg_type != 0x01u && msg_type != 0x02u && msg_type != 0x03u && msg_type != 0x04u) {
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

    /* Only an ACCEPTED ServiceConnectionResponse (msg_type=0x02, status=0x00) confirms
     * an established OAF session; never mark OAF_LINK live on unconfirmed SC REQ (0x01)
     * or rejected SC RSP (status != 0x00). */
    const int is_live_sc_rsp = (msg_type == 0x02u && (size_t)frame_len >= semi + 4u &&
                                body[semi + 1u] == 0x00u);
    if (msg_type == 0x01u || msg_type == 0x02u) {
        ALOGI("AA15 SC conn=%d type=%u accepted=%d dm=%d", conn_id,
              (unsigned)msg_type, is_live_sc_rsp,
              oaf_profile_matches(body + 7u, semi - 7u, "wear:devicemanager"));
    }
    if (is_live_sc_rsp) {
        if (g_aa15_ancs_conn_id != conn_id) {
            uint8_t peer_bda[6];
            if (aa15_live_conn_get_bda_locked(conn_id, peer_bda)) {
                memcpy(g_aa15_ancs_ble_bda, peer_bda, 6);
                g_aa15_ancs_has_ble = 1;
            }
            g_aa15_ancs_conn_id = conn_id;
            if (out_link_notify) {
                *out_link_notify = 1;
            }
        }
    }
    if (msg_type == 0x01u) {
        return;
    }

    const uint8_t* prof = body + 7u;
    size_t plen = semi - 7u;

    /* Track ALL open OAF sessions on this RFCOMM proxy (for clean ST REQ teardown on handoff). */
    if (plen > 0u && plen < sizeof(p->open_sessions[0].profile)) {
        if (msg_type == 0x03u || msg_type == 0x04u) {
            for (unsigned i = 0; i < GW_MAX_RFCOMM_OPEN_SESSIONS; ++i) {
                if (p->open_sessions[i].in_use &&
                    strlen(p->open_sessions[i].profile) == plen &&
                    memcmp(p->open_sessions[i].profile, prof, plen) == 0) {
                    memset(&p->open_sessions[i], 0, sizeof(p->open_sessions[i]));
                }
            }
        } else if (is_live_sc_rsp) {
            uint16_t n_sess = read_be16(body + semi + 2u);
            uint16_t s_id = (n_sess >= 1u && (size_t)frame_len >= semi + 4u + 2u * (size_t)n_sess)
                                ? read_be16(body + semi + 4u)
                                : 0u;
            uint16_t id1 = read_be16(body + 3u);
            uint16_t id2 = read_be16(body + 5u);
            uint16_t phone_id = 0u, watch_id = 0u;
            int is_tx = (dir != NULL && strcmp(dir, "tx") == 0);
            gw_rfcomm_sc_rsp_agent_ids(is_tx, id1, id2, &phone_id, &watch_id);
            int slot = -1;
            for (unsigned i = 0; i < GW_MAX_RFCOMM_OPEN_SESSIONS; ++i) {
                if (p->open_sessions[i].in_use &&
                    strlen(p->open_sessions[i].profile) == plen &&
                    memcmp(p->open_sessions[i].profile, prof, plen) == 0) {
                    slot = (int)i;
                    break;
                }
                if (!p->open_sessions[i].in_use && slot < 0) {
                    slot = (int)i;
                }
            }
            if (slot >= 0) {
                p->open_sessions[slot].in_use = 1;
                p->open_sessions[slot].phone_id = phone_id;
                p->open_sessions[slot].watch_id = watch_id;
                p->open_sessions[slot].session_id = s_id;
                memcpy(p->open_sessions[slot].profile, prof, plen);
                p->open_sessions[slot].profile[plen] = '\0';
            }
        }
    }

    uint16_t* slot_sess = NULL;
    int* slot_conn = NULL;
    const char* chan_name = NULL;
    uint8_t chan_idx = 0xffu;

    if (oaf_profile_matches(prof, plen, "wear:devicemanager")) {
        slot_sess = &g_aa15_dm_session_id;
        slot_conn = &g_aa15_dm_conn_id;
        chan_name = "wear:devicemanager";
        chan_idx = GW_OAF_BRIDGE_CHAN_DM;
    } else if (oaf_profile_matches(prof, plen, "wear:health")) {
        slot_sess = &g_aa15_health_session_id;
        slot_conn = &g_aa15_health_conn_id;
        chan_name = "wear:health";
        chan_idx = GW_OAF_BRIDGE_CHAN_HEALTH;
    } else if (oaf_profile_matches(prof, plen, "wear:sports")) {
        slot_sess = &g_aa15_sports_session_id;
        slot_conn = &g_aa15_sports_conn_id;
        chan_name = "wear:sports";
        chan_idx = GW_OAF_BRIDGE_CHAN_SPORTS;
    } else if (oaf_profile_matches(prof, plen, "wear:oobe")) {
        slot_sess = &g_aa15_oobe_session_id;
        slot_conn = &g_aa15_oobe_conn_id;
        chan_name = "wear:oobe";
        chan_idx = GW_OAF_BRIDGE_CHAN_OOBE;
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
    if (is_live_sc_rsp) {
        uint16_t n_sessions = read_be16(body + semi + 2u);
        if (n_sessions >= 1u && (size_t)frame_len >= semi + 4u + 2u * (size_t)n_sessions) {
            uint16_t sess = read_be16(body + semi + 4u);
            if (sess != 0u && sess <= 0x3fffu) {
                *slot_sess = sess;
                *slot_conn = conn_id;
                if (out_opened_mask && chan_idx <= GW_OAF_BRIDGE_CHAN_OOBE) {
                    *out_opened_mask |= (uint8_t)(1u << chan_idx);
                }
                ALOGI("Captured 0000aa15 %s OAF sessionId=%u (%s, conn_id=%d, hdr=0x%04x)",
                      chan_name, (unsigned)sess, dir ? dir : "?", conn_id, (unsigned)(sess << 2));
            }
        }
    }
}

/* ============================================================================
 * A.319 (ColorOS 17.0.0) Connectable 0000bb15 BLE Advertiser
 *
 * On A.125, HeySetupWizard writes Settings.Secure "setup_wizard_state" and
 * HeyAccessory's BluetoothAdvertiser.startAdvertising() advertises connectable
 * legacy BLE with:
 *   - ADV:  Mfr 0x079A {AA 00 00 00 01} + 16-bit Service UUIDs {MAC16, 0xBB15}
 *   - SCAN: Complete Local Name "OPPO Watch X2 XXXX" + TX Power Level
 *
 * A.319 deleted both HeySetupWizard's setup_wizard_state writes AND
 * BluetoothAdvertiser.startAdvertising()'s actual startAdvertising() call,
 * delegating connectable 0000bb15 BLE advertising to the BES2700 MCU via
 * McuManager(4, 85). On SM-L705F (no BES MCU), this leaves zero connectable
 * BLE advertising during OOBE and post-OOBE. We emit the exact A.125 payload
 * directly through AOSP 11 BleAdvertiserInterface::StartAdvertisingSet when
 * 0000bb15 is ready and no BLE GATT client is connected.
 * ============================================================================ */

static void aa15_live_conn_set_locked(int conn_id, int connected, const uint8_t* bda) {
    if (connected) {
        int free_slot = -1;
        for (unsigned i = 0; i < GW_MAX_BB15_CONNS; ++i) {
            if (g_aa15_live_conns[i].in_use && g_aa15_live_conns[i].conn_id == conn_id) {
                if (bda) {
                    memcpy(g_aa15_live_conns[i].bda, bda, 6);
                    g_aa15_live_conns[i].has_bda = 1;
                }
                return;
            }
            if (!g_aa15_live_conns[i].in_use && free_slot < 0) {
                free_slot = (int)i;
            }
        }
        unsigned slot = (free_slot >= 0) ? (unsigned)free_slot
                                         : (g_aa15_live_conn_cursor++ % GW_MAX_BB15_CONNS);
        g_aa15_live_conns[slot].in_use = 1;
        g_aa15_live_conns[slot].conn_id = conn_id;
        if (bda) {
            memcpy(g_aa15_live_conns[slot].bda, bda, 6);
            g_aa15_live_conns[slot].has_bda = 1;
        } else {
            memset(g_aa15_live_conns[slot].bda, 0, 6);
            g_aa15_live_conns[slot].has_bda = 0;
        }
    } else {
        for (unsigned i = 0; i < GW_MAX_BB15_CONNS; ++i) {
            if (g_aa15_live_conns[i].in_use && g_aa15_live_conns[i].conn_id == conn_id) {
                g_aa15_live_conns[i].in_use = 0;
                g_aa15_live_conns[i].conn_id = 0;
                g_aa15_live_conns[i].has_bda = 0;
                memset(g_aa15_live_conns[i].bda, 0, 6);
            }
        }
    }
}

static unsigned aa15_live_conn_count_locked(void) {
    unsigned count = 0u;
    for (unsigned i = 0; i < GW_MAX_BB15_CONNS; ++i) {
        if (g_aa15_live_conns[i].in_use) {
            count++;
        }
    }
    return count;
}

static size_t build_a319_bb15_adv_data(uint8_t out[31], const uint8_t mac[6]) {
    /* Exact A.125 BluetoothAdvertiser.buildAdvertiseData() + AdvertiseHelper:
     *   1. Manufacturer Specific Data (0xFF): companyId=0x079A (LE 9A 07), {AA 00 00 00 01}
     *   2. Complete List of 16-bit Service UUIDs (0x03): MAC16 (mac[5], mac[4]), 0xBB15 (15, BB)
     * Total = 15 bytes (+ 3 bytes Flags prepended by Fluoride = 18 bytes <= 31 bytes). */
    size_t pos = 0u;
    out[pos++] = 8u;
    out[pos++] = 0xffu;
    out[pos++] = 0x9au;
    out[pos++] = 0x07u;
    out[pos++] = 0xaau;
    out[pos++] = 0x00u;
    out[pos++] = 0x00u;
    out[pos++] = 0x00u;
    out[pos++] = 0x01u;
    out[pos++] = 5u;
    out[pos++] = 0x03u;
    out[pos++] = mac[5];
    out[pos++] = mac[4];
    out[pos++] = 0x15u;
    out[pos++] = 0xbbu;
    return pos;
}

static size_t build_a319_bb15_scan_resp(uint8_t out[31], const uint8_t mac[6]) {
    /* Exact A.125 BluetoothAdvertiser.buildScanResponseData() + AdvertiseHelper:
     *   1. Complete Local Name (0x09) [or Shortened Local Name (0x08) if > 26 B]
     *   2. TX Power Level (0x0A): 1-byte placeholder 0x00 (Fluoride fills controller TX power)
     * Total = 23 bytes for "OPPO Watch X2 XXXX" (<= 31 bytes). */
    char name_buf[64];
    format_watch_bt_name(name_buf, sizeof(name_buf), 1, mac);
    size_t nlen = strlen(name_buf);
    uint8_t name_type = 0x09u;
    if (nlen > 26u) {
        nlen = 26u;
        name_type = 0x08u;
    }
    size_t pos = 0u;
    out[pos++] = (uint8_t)(nlen + 1u);
    out[pos++] = name_type;
    memcpy(out + pos, name_buf, nlen);
    pos += nlen;
    out[pos++] = 2u;
    out[pos++] = 0x0au;
    out[pos++] = 0x00u;
    return pos;
}

static int a319_adv_query_not_cancelled(const void* bs) {
    (void)bs;
    return 0;
}

static void a319_adv_bind_state_destroy(const void* ptr) {
    if (!ptr) {
        return;
    }
    const gw_adv_bind_state_t* bs = (const gw_adv_bind_state_t*)ptr;
    void (*free_fn)(void*) = bs->free_fn;
    if (free_fn) {
        free_fn((void*)ptr);
    } else {
        free((void*)ptr);
    }
}

static void a319_adv_release_callback(gw_base_callback_t* cb, libchrome_cb_dtor_fn cb_dtor) {
    if (!cb || !cb->bind_state) {
        return;
    }
    if (cb_dtor) {
        cb_dtor(cb);
        cb->bind_state = NULL;
        return;
    }
    gw_adv_bind_state_t* bs = (gw_adv_bind_state_t*)cb->bind_state;
    cb->bind_state = NULL;
    if (__sync_sub_and_fetch(&bs->ref_count, 1u) == 0u && bs->destructor) {
        bs->destructor(bs);
    }
}

static int a319_bb15_adv_unregister_now(void* adv_iface, int adv_id, const char* reason) {
    if (adv_id < 0 || adv_id > 255) return 0;
    void* const* vtbl = adv_iface ? *(void* const* const*)adv_iface : NULL;
    if (!vtbl || !vtbl[BLE_ADV_VTABLE_SLOT_UNREGISTER]) {
        pthread_mutex_lock(&g_shim_lock);
        if (g_bt_state_on)
            g_adv_unretired_ids[(unsigned)adv_id >> 5] |= 1u << ((unsigned)adv_id & 31u);
        pthread_mutex_unlock(&g_shim_lock);
        ALOGE("BLE adv id=%d retirement unavailable; suppress replacement until controller OFF", adv_id);
        return 0;
    }
    ble_adv_unregister_fn unreg_fn =
        (ble_adv_unregister_fn)vtbl[BLE_ADV_VTABLE_SLOT_UNREGISTER];
    ALOGI("A.319 connectable 0000bb15 BLE adv Unregister(adv_id=%d, reason=%s)",
          adv_id, reason ? reason : "?");
    unreg_fn(adv_iface, (uint8_t)adv_id);
    return 1;
}

/* BEGIN GW_A319_HOST_TESTABLE_BLE_ADV_PROFILE */
typedef struct {
    uint32_t min_interval;
    uint32_t max_interval;
    int8_t tx_power;
    uint16_t duration_10ms;
    int is_low_power;
} gw_bb15_adv_profile_t;

static gw_bb15_adv_profile_t gw_choose_bb15_adv_profile(int display_off, int low_power_phase) {
    gw_bb15_adv_profile_t p;
    if (display_off || low_power_phase) {
        /* Low-power standby connectable advertising (Apple QA1931 discrete recommended
         * interval: exact 852.5 ms = 1364 * 0.625 ms at 0 dBm, continuous): avoids
         * non-recommended intermediate intervals while maintaining reliable RF link margin
         * across long screen-off (~10 uA average radio draw). */
        p.min_interval = 1364u;   /* 852.5 ms exact (Apple QA1931 recommended) */
        p.max_interval = 1364u;   /* 852.5 ms exact (discrete, no intermediate drift) */
        p.tx_power = 0;           /* 0 dBm (reliable iOS reconnect margin vs -7 dBm) */
        p.duration_10ms = 0u;     /* Continuous until connected, screen-on upshift, or BT off */
        p.is_low_power = 1;
    } else {
        /* Fast pairing/reconnect burst (100 ms, +1 dBm) bounded to 60 s, then
         * automatically transitions via timeout_cb into low-power standby mode. */
        p.min_interval = 160u;    /* 100 ms (ADVERTISE_MODE_LOW_LATENCY) */
        p.max_interval = 210u;    /* 131.25 ms */
        p.tx_power = 1;           /* +1 dBm (ADVERTISE_TX_POWER_HIGH) */
        p.duration_10ms = 6000u;  /* 60 s in 10 ms units */
        p.is_low_power = 0;
    }
    return p;
}

typedef enum {
    GW_BLE_ADV_DISPLAY_NOOP = 0,
    GW_BLE_ADV_DISPLAY_DOWNSHIFT = 1,
    GW_BLE_ADV_DISPLAY_UPSHIFT = 2,
    GW_BLE_ADV_DISPLAY_RECOVER = 3
} gw_ble_adv_display_action_t;

typedef enum {
    GW_BLE_ADV_START_OK = 0,
    GW_BLE_ADV_START_UNREG_STALE = 1,
    GW_BLE_ADV_START_RETRY = 2,
    GW_BLE_ADV_START_RECONCILE_UPSHIFT = 3,
    GW_BLE_ADV_START_RECONCILE_DOWNSHIFT = 4,
    GW_BLE_ADV_START_FAILED = 5
} gw_ble_adv_start_action_t;

typedef struct {
    int adv_id;
    uint32_t active_gen;
    int active_low_power;
    int in_flight;
    uint32_t in_flight_gen;
    int64_t in_flight_since_ms;
    int want_low_power;
    int display_off_known;
    int display_off_cached;
    uint32_t gen;
} gw_a319_adv_reducer_t;

static inline int gw_should_downshift_ble_adv_on_display_off(int display_off,
                                                             int adv_id,
                                                             int already_low_power,
                                                             int bt_on,
                                                             int shadow_ready,
                                                             size_t live_conns) {
    return (display_off != 0 && adv_id >= 0 && !already_low_power &&
            bt_on != 0 && shadow_ready != 0 && live_conns == 0u) ? 1 : 0;
}

static inline gw_ble_adv_display_action_t gw_decide_ble_adv_on_display_change(
    int display_off,
    int adv_id,
    int active_low_power,
    int in_flight,
    int64_t in_flight_elapsed_ms,
    int bt_on,
    int shadow_ready,
    int has_bdaddr,
    int rfcomm_ancs_active,
    size_t live_conns) {
    if (!bt_on || !shadow_ready || !has_bdaddr || rfcomm_ancs_active || live_conns != 0u) {
        return GW_BLE_ADV_DISPLAY_NOOP;
    }
    if (display_off != 0) {
        return (adv_id >= 0 && !active_low_power)
                   ? GW_BLE_ADV_DISPLAY_DOWNSHIFT
                   : GW_BLE_ADV_DISPLAY_NOOP;
    }
    if (adv_id >= 0) {
        return active_low_power ? GW_BLE_ADV_DISPLAY_UPSHIFT : GW_BLE_ADV_DISPLAY_NOOP;
    }
    (void)in_flight_elapsed_ms;  /* silence is not evidence that a set was stopped */
    if (!in_flight) {
        return GW_BLE_ADV_DISPLAY_RECOVER;
    }
    return GW_BLE_ADV_DISPLAY_NOOP;
}

static inline gw_ble_adv_start_action_t gw_a319_adv_reduce_start_cb(
    gw_a319_adv_reducer_t* st,
    uint32_t cb_gen,
    uint8_t cb_adv_id,
    uint8_t status,
    int started_low_power,
    uint32_t retry,
    int bt_on,
    int shadow_ready,
    int rfcomm_ancs_active,
    size_t live_conns,
    int* out_prev_adv_id) {
    if (out_prev_adv_id) *out_prev_adv_id = -1;
    int stale = (cb_gen != st->gen) || !bt_on || !shadow_ready || rfcomm_ancs_active ||
                (live_conns > 0u);
    if (cb_gen == st->gen && st->in_flight && st->in_flight_gen == cb_gen) {
        st->in_flight = 0;
        st->in_flight_gen = 0u;
        st->in_flight_since_ms = 0;
    }
    if (status == 0u) {
        if (stale) {
            return GW_BLE_ADV_START_UNREG_STALE;
        }
        if (st->adv_id >= 0 && st->adv_id != (int)cb_adv_id && out_prev_adv_id) {
            *out_prev_adv_id = st->adv_id;
        }
        st->adv_id = (int)cb_adv_id;
        st->active_gen = cb_gen;
        st->active_low_power = started_low_power ? 1 : 0;
        /* Reconcile if display state changed while StartAdvertisingSet was in flight. */
        if (st->display_off_known) {
            if (!st->display_off_cached && !st->want_low_power && st->active_low_power) {
                st->adv_id = -1;
                st->active_gen = 0u;
                st->active_low_power = 0;
                st->gen++;
                return GW_BLE_ADV_START_RECONCILE_UPSHIFT;
            }
            if (st->display_off_cached && !st->active_low_power) {
                st->adv_id = -1;
                st->active_gen = 0u;
                st->active_low_power = 0;
                st->want_low_power = 1;
                st->gen++;
                return GW_BLE_ADV_START_RECONCILE_DOWNSHIFT;
            }
        }
        return GW_BLE_ADV_START_OK;
    }
    if (!stale && retry < 6u) {
        return GW_BLE_ADV_START_RETRY;
    }
    return GW_BLE_ADV_START_FAILED;
}

static inline int gw_a319_adv_reduce_timeout_cb(
    gw_a319_adv_reducer_t* st,
    uint32_t cb_gen,
    uint8_t cb_adv_id,
    uint8_t status,
    int bt_on,
    int shadow_ready,
    int has_bdaddr,
    int rfcomm_ancs_active,
    size_t live_conns,
    int* out_can_recheck,
    int* out_entered_low_power) {
    if (out_can_recheck) *out_can_recheck = 0;
    if (out_entered_low_power) *out_entered_low_power = 0;
    /* Require BOTH matching adv_id AND active_gen so a delayed timeout from an older
     * generation can never clear or unregister a newer advertiser reusing the same adv_id. */
    if (st->adv_id != (int)cb_adv_id || st->active_gen != cb_gen) {
        return 0;
    }
    st->adv_id = -1;
    st->active_gen = 0u;
    st->active_low_power = 0;
    if (cb_gen == st->gen && bt_on && shadow_ready && has_bdaddr &&
        !rfcomm_ancs_active && live_conns == 0u) {
        if (out_can_recheck) *out_can_recheck = 1;
        if (status != 0u) {
            st->want_low_power = 1;
            if (out_entered_low_power) *out_entered_low_power = 1;
        }
    }
    return 1;
}

static inline gw_ble_adv_display_action_t gw_a319_adv_reduce_display_change(
    gw_a319_adv_reducer_t* st,
    int display_off,
    int64_t now_ms,
    int bt_on,
    int shadow_ready,
    int has_bdaddr,
    int rfcomm_ancs_active,
    size_t live_conns,
    int* out_unreg_adv_id) {
    if (out_unreg_adv_id) *out_unreg_adv_id = -1;
    st->display_off_known = 1;
    st->display_off_cached = display_off ? 1 : 0;
    if (!display_off) {
        /* Clear previous timeout-induced fallback phase whenever user wakes the watch. */
        st->want_low_power = 0;
    }
    int64_t elapsed = (st->in_flight && st->in_flight_since_ms > 0 && now_ms >= st->in_flight_since_ms)
                          ? (now_ms - st->in_flight_since_ms)
                          : 0LL;
    gw_ble_adv_display_action_t act = gw_decide_ble_adv_on_display_change(
        display_off, st->adv_id, st->active_low_power,
        st->in_flight, elapsed, bt_on, shadow_ready, has_bdaddr,
        rfcomm_ancs_active, live_conns);
    if (act == GW_BLE_ADV_DISPLAY_DOWNSHIFT) {
        if (out_unreg_adv_id) *out_unreg_adv_id = st->adv_id;
        st->adv_id = -1;
        st->active_gen = 0u;
        st->active_low_power = 0;
        st->want_low_power = 1;
        st->gen++;
    } else if (act == GW_BLE_ADV_DISPLAY_UPSHIFT) {
        if (out_unreg_adv_id) *out_unreg_adv_id = st->adv_id;
        st->adv_id = -1;
        st->active_gen = 0u;
        st->active_low_power = 0;
        st->want_low_power = 0;
        st->gen++;
    } else if (act == GW_BLE_ADV_DISPLAY_RECOVER) {
        st->in_flight = 0;
        st->in_flight_gen = 0u;
        st->in_flight_since_ms = 0;
        st->want_low_power = 0;
        st->gen++;
    }
    return act;
}
/* END GW_A319_HOST_TESTABLE_BLE_ADV_PROFILE */

static void a319_adv_state_load_locked(gw_a319_adv_reducer_t* out) {
    out->adv_id = g_a319_adv_id;
    out->active_gen = g_a319_adv_active_gen;
    out->active_low_power = g_a319_adv_active_low_power;
    out->in_flight = g_a319_adv_in_flight;
    out->in_flight_gen = g_a319_adv_in_flight_gen;
    out->in_flight_since_ms = g_a319_adv_in_flight_since_ms;
    out->want_low_power = g_a319_adv_low_power;
    out->display_off_known = g_display_off_known;
    out->display_off_cached = g_display_off_cached;
    out->gen = g_a319_adv_gen;
}

static void a319_adv_state_store_locked(const gw_a319_adv_reducer_t* in) {
    g_a319_adv_id = in->adv_id;
    g_a319_adv_active_gen = in->active_gen;
    g_a319_adv_active_low_power = in->active_low_power;
    g_a319_adv_in_flight = in->in_flight;
    g_a319_adv_in_flight_gen = in->in_flight_gen;
    g_a319_adv_in_flight_since_ms = in->in_flight_since_ms;
    g_a319_adv_low_power = in->want_low_power;
    g_display_off_known = in->display_off_known;
    g_display_off_cached = in->display_off_cached;
    g_a319_adv_gen = in->gen;
}

static int gw_read_display_off_flag(void);

/* Keep a retirement ticket until the out-of-lock unregister call returns. Another
 * lifecycle callback can request advertising meanwhile but cannot enqueue a second set. */
static void a319_adv_finish_retire(uint32_t gen, int recheck, const char* why,
                                   int delay_ms, uint32_t retry) {
    pthread_mutex_lock(&g_shim_lock);
    int own = g_a319_submit_phase == ADV_SUBMIT_RETIRING && g_a319_submit_gen == gen;
    if (own) g_a319_submit_phase = ADV_SUBMIT_IDLE;
    pthread_mutex_unlock(&g_shim_lock);
    if (own && recheck) schedule_a319_bb15_adv_start(why, delay_ms, retry);
}

static void a319_adv_start_invoke(gw_adv_bind_state_t* bs, uint8_t adv_id,
                                  int8_t tx_power, uint8_t status) {
    void* adv_iface = NULL;
    int prev_adv_id = -1;
    uint32_t retry = bs ? bs->retry : 0u;
    uint32_t gen = bs ? bs->gen : 0u;
    int started_lp = (bs && bs->is_low_power) ? 1 : 0;
    gw_ble_adv_start_action_t act = GW_BLE_ADV_START_FAILED;

    /* Sync cached display state with ground-truth /dev/.oww251_display_off before
     * reconciling so a dropped GWDP datagram can never trigger a 150ms restart loop. */
    (void)gw_read_display_off_flag();

    pthread_mutex_lock(&g_shim_lock);
    if (g_a319_submit_phase != ADV_SUBMIT_PENDING || g_a319_submit_gen != gen) {
        pthread_mutex_unlock(&g_shim_lock);
        return;  /* timed out, duplicate, reset or previous controller; id may be reused */
    }
    g_a319_submit_phase = ADV_SUBMIT_RETIRING;
    adv_iface = g_ble_advertiser;
    gw_a319_adv_reducer_t st;
    a319_adv_state_load_locked(&st);
    act = gw_a319_adv_reduce_start_cb(&st, gen, adv_id, status, started_lp, retry,
                                      g_bt_state_on, g_bb15_shadow_ready,
                                      g_rfcomm_ancs_active, aa15_live_conn_count_locked(),
                                      &prev_adv_id);
    a319_adv_state_store_locked(&st);
    /* A known active id now gates the scheduler. Release its submit ticket
     * before unlock, so a concurrent timeout owns its own retirement ticket. */
    if (act == GW_BLE_ADV_START_OK) g_a319_submit_phase = ADV_SUBMIT_IDLE;
    pthread_mutex_unlock(&g_shim_lock);

    const char* restart = NULL;
    int delay_ms = 150;
    uint32_t restart_retry = 0u;
    if (act == GW_BLE_ADV_START_UNREG_STALE) {
        a319_bb15_adv_unregister_now(adv_iface, (int)adv_id, "stale_start_cb");
        restart = "stale_retired"; /* RFCOMM may already have disconnected */
    } else if (act == GW_BLE_ADV_START_RECONCILE_UPSHIFT) {
        if (prev_adv_id >= 0) {
            a319_bb15_adv_unregister_now(adv_iface, prev_adv_id, "replaced_adv_id");
        }
        ALOGI("A.319 BLE adv started as LOW_POWER during wake (adv_id=%u) -> reconciling to FAST_60S",
              (unsigned)adv_id);
        a319_bb15_adv_unregister_now(adv_iface, (int)adv_id, "reconcile_display_on");
        restart = "reconcile_display_on";
    } else if (act == GW_BLE_ADV_START_RECONCILE_DOWNSHIFT) {
        if (prev_adv_id >= 0) {
            a319_bb15_adv_unregister_now(adv_iface, prev_adv_id, "replaced_adv_id");
        }
        ALOGI("A.319 BLE adv started as FAST_60S during sleep (adv_id=%u) -> reconciling to LOW_POWER",
              (unsigned)adv_id);
        a319_bb15_adv_unregister_now(adv_iface, (int)adv_id, "reconcile_display_off");
        restart = "low_power_fallback";
    } else if (act == GW_BLE_ADV_START_OK) {
        if (prev_adv_id >= 0) {
            a319_bb15_adv_unregister_now(adv_iface, prev_adv_id, "replaced_adv_id");
        }
        ALOGI("A.319 connectable 0000bb15 BLE adv STARTED (adv_id=%u, mode=%s, tx_power=%d dBm)",
              (unsigned)adv_id, started_lp ? "LOW_POWER" : "FAST_60S", (int)tx_power);
    } else {
        ALOGE("A.319 connectable 0000bb15 BLE adv start FAILED (status=%u, retry=%u)",
              (unsigned)status, (unsigned)retry);
        if (act == GW_BLE_ADV_START_RETRY) {
            restart = "start_retry";
            delay_ms = 1000;
            restart_retry = retry + 1u;
        } else if (gen != st.gen) {
            restart = "stale_retired";
        }
    }
    if (act == GW_BLE_ADV_START_OK) return;
    a319_adv_finish_retire(gen, restart != NULL, restart, delay_ms, restart_retry);
}

static int gw_read_display_off_flag(void) {
    uint32_t seq_before = 0u;
    pthread_mutex_lock(&g_shim_lock);
    seq_before = g_display_state_seq;
    pthread_mutex_unlock(&g_shim_lock);

    int fd = open("/dev/.oww251_display_off", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        char ch = '0';
        ssize_t n = read(fd, &ch, 1);
        close(fd);
        if (n == 1 && (ch == '0' || ch == '1')) {
            int val = (ch == '1') ? 1 : 0;
            pthread_mutex_lock(&g_shim_lock);
            if (g_display_state_seq == seq_before) {
                g_display_off_known = 1;
                g_display_off_cached = val;
                pthread_mutex_unlock(&g_shim_lock);
                return val;
            }
            /* A newer GWDP notification arrived during the file read; keep its fresher state. */
            int newer = g_display_off_known ? g_display_off_cached : val;
            pthread_mutex_unlock(&g_shim_lock);
            return newer;
        }
    }
    int fallback = 0;
    pthread_mutex_lock(&g_shim_lock);
    if (g_display_off_known) {
        fallback = g_display_off_cached;
    }
    pthread_mutex_unlock(&g_shim_lock);
    return fallback;
}

static void a319_adv_timeout_invoke(gw_adv_bind_state_t* bs, uint8_t adv_id, uint8_t status) {
    void* unreg_iface = NULL;
    int was_active = 0;
    int can_recheck = 0;
    int entered_low_power = 0;

    pthread_mutex_lock(&g_shim_lock);
    uint32_t gen = bs ? bs->gen : 0u;
    /* A finite set may terminate even without its start callback. Its real id
     * resolves the corresponding submit. Ignore delayed callbacks for a reused id. */
    int early_timeout = g_a319_submit_phase == ADV_SUBMIT_PENDING && g_a319_submit_gen == gen;
    gw_a319_adv_reducer_t st;
    a319_adv_state_load_locked(&st);
    if (early_timeout) {
        was_active = 1;
        if (st.in_flight_gen == gen) {
            st.in_flight = 0;
            st.in_flight_gen = 0u;
            st.in_flight_since_ms = 0;
        }
        can_recheck = 1;  /* scheduler checks current BT, link and shadow state */
        if (st.gen == gen && status != 0u) {
            entered_low_power = 1;
            st.want_low_power = 1;
        }
    } else {
        was_active = gw_a319_adv_reduce_timeout_cb(&st, gen, adv_id, status,
                                                   g_bt_state_on, g_bb15_shadow_ready,
                                                   g_has_bdaddr, g_rfcomm_ancs_active,
                                                   aa15_live_conn_count_locked(),
                                                   &can_recheck, &entered_low_power);
    }
    if (was_active) {
        g_a319_submit_phase = ADV_SUBMIT_RETIRING;
        g_a319_submit_gen = gen;
        unreg_iface = g_ble_advertiser;
    }
    a319_adv_state_store_locked(&st);
    pthread_mutex_unlock(&g_shim_lock);

    ALOGI("A.319 connectable 0000bb15 BLE adv terminated (adv_id=%u, gen=%u, status=%u, was_active=%d, low_power=%d)",
          (unsigned)adv_id, (unsigned)gen, (unsigned)status, was_active, entered_low_power);
    if (was_active) {
        a319_bb15_adv_unregister_now(unreg_iface, (int)adv_id, "adv_terminated");
        a319_adv_finish_retire(gen, can_recheck, entered_low_power ? "low_power_fallback" :
                               "terminated_recheck", status == 0u ? 800 : 250, 0u);
    }
}

typedef struct {
    uint32_t gen;
    uint32_t retry;
    int delay_ms;
    char reason[32];
} gw_a319_adv_task_t;

static void* a319_bb15_adv_worker_thread(void* arg) {
    gw_a319_adv_task_t* task = (gw_a319_adv_task_t*)arg;
    if (!task) {
        return NULL;
    }

    int slices = task->delay_ms / 20;
    if (slices < 0) {
        slices = 0;
    }
    for (int i = 0; i < slices; ++i) {
        usleep(20000);
        pthread_mutex_lock(&g_shim_lock);
        int ok = (g_a319_adv_gen == task->gen &&
                  g_bt_state_on &&
                  g_bb15_shadow_ready &&
                  g_has_bdaddr &&
                  g_ble_advertiser != NULL &&
                  g_a319_adv_id < 0 &&
                  g_a319_submit_phase == ADV_SUBMIT_IDLE &&
                  !g_a319_adv_in_flight &&
                  !g_rfcomm_ancs_active &&
                  aa15_live_conn_count_locked() == 0u);
        pthread_mutex_unlock(&g_shim_lock);
        if (!ok) {
            goto done;
        }
    }

    void* adv_iface = NULL;
    void* aosp_handle = NULL;
    uint8_t mac_copy[6];
    int can_start = 0;
    int low_power_phase = 0;

    pthread_mutex_lock(&g_shim_lock);
    if (g_a319_adv_gen == task->gen &&
        g_bt_state_on &&
        g_bb15_shadow_ready &&
        g_has_bdaddr &&
        g_ble_advertiser != NULL &&
        g_a319_adv_id < 0 &&
        g_a319_submit_phase == ADV_SUBMIT_IDLE &&
        !g_a319_adv_in_flight &&
        !g_rfcomm_ancs_active &&
        aa15_live_conn_count_locked() == 0u) {
        g_a319_adv_in_flight = 1;
        g_a319_adv_in_flight_gen = task->gen;
        g_a319_adv_in_flight_since_ms = gw_monotonic_ms_now();
        adv_iface = g_ble_advertiser;
        aosp_handle = g_aosp_handle;
        memcpy(mac_copy, g_bdaddr, 6);
        low_power_phase = g_a319_adv_low_power;
        can_start = 1;
    }
    pthread_mutex_unlock(&g_shim_lock);

    if (!can_start) {
        goto done;
    }

    void* const* vtbl = *(void* const* const*)adv_iface;
    ble_adv_start_set_fn start_set_fn =
        vtbl ? (ble_adv_start_set_fn)vtbl[BLE_ADV_VTABLE_SLOT_START_SET] : NULL;
    if (!start_set_fn || !vtbl[BLE_ADV_VTABLE_SLOT_UNREGISTER]) {
        ALOGE("A.319 connectable 0000bb15 BLE adv: missing start/retire vtable slot");
        pthread_mutex_lock(&g_shim_lock);
        if (g_a319_adv_gen == task->gen) {
            g_a319_adv_in_flight = 0;
            g_a319_adv_in_flight_gen = 0u;
            g_a319_adv_in_flight_since_ms = 0;
        }
        pthread_mutex_unlock(&g_shim_lock);
        goto done;
    }

    cpp_operator_new_fn op_new = (cpp_operator_new_fn)dlsym(RTLD_DEFAULT, "_Znwj");
    if (!op_new && aosp_handle) {
        op_new = (cpp_operator_new_fn)dlsym(aosp_handle, "_Znwj");
    }
    cpp_operator_delete_fn op_del = (cpp_operator_delete_fn)dlsym(RTLD_DEFAULT, "_ZdlPv");
    if (!op_del && aosp_handle) {
        op_del = (cpp_operator_delete_fn)dlsym(aosp_handle, "_ZdlPv");
    }
    libchrome_bind_state_ctor_fn bs_ctor = (libchrome_bind_state_ctor_fn)dlsym(
        RTLD_DEFAULT, "_ZN4base8internal13BindStateBaseC2EPFvvEPFvPKS1_E");
    if (!bs_ctor && aosp_handle) {
        bs_ctor = (libchrome_bind_state_ctor_fn)dlsym(
            aosp_handle, "_ZN4base8internal13BindStateBaseC2EPFvvEPFvPKS1_E");
    }
    libchrome_cb_dtor_fn cb_dtor = (libchrome_cb_dtor_fn)dlsym(
        RTLD_DEFAULT, "_ZN4base8internal12CallbackBaseD2Ev");
    if (!cb_dtor && aosp_handle) {
        cb_dtor = (libchrome_cb_dtor_fn)dlsym(
            aosp_handle, "_ZN4base8internal12CallbackBaseD2Ev");
    }

    int use_cpp_alloc = (op_new != NULL && op_del != NULL);
    void (*free_fn)(void*) = use_cpp_alloc ? op_del : free;

    uint8_t adv_bytes[31];
    uint8_t scan_bytes[31];
    size_t adv_len = build_a319_bb15_adv_data(adv_bytes, mac_copy);
    size_t scan_len = build_a319_bb15_scan_resp(scan_bytes, mac_copy);

    gw_adv_bind_state_t* start_bs = (gw_adv_bind_state_t*)(use_cpp_alloc
                                        ? op_new(sizeof(gw_adv_bind_state_t))
                                        : malloc(sizeof(gw_adv_bind_state_t)));
    gw_adv_bind_state_t* timeout_bs = (gw_adv_bind_state_t*)(use_cpp_alloc
                                          ? op_new(sizeof(gw_adv_bind_state_t))
                                          : malloc(sizeof(gw_adv_bind_state_t)));
    uint8_t* adv_buf = (uint8_t*)(use_cpp_alloc ? op_new(adv_len) : malloc(adv_len));
    uint8_t* scan_buf = (uint8_t*)(use_cpp_alloc ? op_new(scan_len) : malloc(scan_len));

    if (!start_bs || !timeout_bs || !adv_buf || !scan_buf) {
        ALOGE("A.319 connectable 0000bb15 BLE adv: OOM");
        if (start_bs) free_fn(start_bs);
        if (timeout_bs) free_fn(timeout_bs);
        if (adv_buf) free_fn(adv_buf);
        if (scan_buf) free_fn(scan_buf);
        pthread_mutex_lock(&g_shim_lock);
        if (g_a319_adv_gen == task->gen) {
            g_a319_adv_in_flight = 0;
            g_a319_adv_in_flight_gen = 0u;
            g_a319_adv_in_flight_since_ms = 0;
        }
        pthread_mutex_unlock(&g_shim_lock);
        goto done;
    }

    memset(start_bs, 0, sizeof(*start_bs));
    memset(timeout_bs, 0, sizeof(*timeout_bs));
    if (bs_ctor) {
        bs_ctor(start_bs, (void (*)(void))&a319_adv_start_invoke, &a319_adv_bind_state_destroy);
        bs_ctor(timeout_bs, (void (*)(void))&a319_adv_timeout_invoke, &a319_adv_bind_state_destroy);
    } else {
        start_bs->ref_count = 1u;
        start_bs->polymorphic_invoke = (void (*)(void))&a319_adv_start_invoke;
        start_bs->destructor = &a319_adv_bind_state_destroy;
        start_bs->query_cancellation_traits = &a319_adv_query_not_cancelled;
        timeout_bs->ref_count = 1u;
        timeout_bs->polymorphic_invoke = (void (*)(void))&a319_adv_timeout_invoke;
        timeout_bs->destructor = &a319_adv_bind_state_destroy;
        timeout_bs->query_cancellation_traits = &a319_adv_query_not_cancelled;
    }
    const int display_off = gw_read_display_off_flag();
    const gw_bb15_adv_profile_t prof = gw_choose_bb15_adv_profile(display_off, low_power_phase);

    start_bs->gen = task->gen;
    start_bs->retry = task->retry;
    start_bs->free_fn = free_fn;
    start_bs->is_low_power = (uint32_t)(prof.is_low_power ? 1u : 0u);
    timeout_bs->gen = task->gen;
    timeout_bs->retry = task->retry;
    timeout_bs->free_fn = free_fn;
    timeout_bs->is_low_power = (uint32_t)(prof.is_low_power ? 1u : 0u);

    gw_base_callback_t start_cb = { start_bs };
    gw_base_callback_t timeout_cb = { timeout_bs };

    memcpy(adv_buf, adv_bytes, adv_len);
    gw_byte_vec_t adv_vec = { adv_buf, adv_buf + adv_len, adv_buf + adv_len };

    memcpy(scan_buf, scan_bytes, scan_len);
    gw_byte_vec_t scan_vec = { scan_buf, scan_buf + scan_len, scan_buf + scan_len };

    gw_byte_vec_t periodic_vec = { NULL, NULL, NULL };

    gw_ble_adv_params_t params;
    memset(&params, 0, sizeof(params));
    params.advertising_event_properties = 0x0013u; /* Legacy (0x10) | Connectable (0x01) | Scannable (0x02) */
    params.min_interval = prof.min_interval;
    params.max_interval = prof.max_interval;
    params.channel_map = 0x07u;                    /* All 3 advertising channels */
    params.tx_power = prof.tx_power;
    params.primary_advertising_phy = 1u;           /* LE 1M */
    params.secondary_advertising_phy = 1u;         /* LE 1M */
    params.scan_request_notification_enable = 0u;

    gw_ble_periodic_params_t periodic_params;
    memset(&periodic_params, 0, sizeof(periodic_params));

    ALOGI("Starting A.319 connectable 0000bb15 BLE adv (reason=%s, mode=%s, int=%u..%u, tx=%d dBm, dur=%u*10ms, dispOff=%d, retry=%u, mac=%02X%02X, adv=%zuB, scan=%zuB)",
          task->reason, prof.is_low_power ? "LOW_POWER" : "FAST_60S",
          (unsigned)prof.min_interval, (unsigned)prof.max_interval,
          (int)prof.tx_power, (unsigned)prof.duration_10ms, display_off,
          (unsigned)task->retry,
          (unsigned)mac_copy[4], (unsigned)mac_copy[5], adv_len, scan_len);

    /* Revalidate after allocations/symbol lookup. The vendor can synchronously
     * call either completion from StartAdvertisingSet, so never hold the lock across it. */
    pthread_mutex_lock(&g_shim_lock);
    int submit = (!gw_adv_retirement_unknown() && vtbl[BLE_ADV_VTABLE_SLOT_UNREGISTER] &&
                  g_a319_submit_phase == ADV_SUBMIT_IDLE &&
                  g_a319_adv_gen == task->gen && g_a319_adv_in_flight &&
                  g_a319_adv_in_flight_gen == task->gen && g_bt_state_on &&
                  g_bb15_shadow_ready && g_has_bdaddr && g_ble_advertiser == adv_iface &&
                  g_a319_adv_id < 0 && !g_rfcomm_ancs_active && !aa15_live_conn_count_locked());
    if (submit) {
        g_a319_submit_phase = ADV_SUBMIT_PENDING;
        g_a319_submit_gen = task->gen;
    } else if (g_a319_adv_in_flight && g_a319_adv_in_flight_gen == task->gen) {
        g_a319_adv_in_flight = 0;
        g_a319_adv_in_flight_gen = 0u;
        g_a319_adv_in_flight_since_ms = 0;
    }
    pthread_mutex_unlock(&g_shim_lock);
    if (submit) {
        start_set_fn(adv_iface, &start_cb, params, &adv_vec, &scan_vec,
                     periodic_params, &periodic_vec, prof.duration_10ms, 0u, &timeout_cb);
    }

    a319_adv_release_callback(&timeout_cb, cb_dtor);
    a319_adv_release_callback(&start_cb, cb_dtor);
    if (periodic_vec.begin != NULL) {
        free_fn(periodic_vec.begin);
    }
    if (scan_vec.begin != NULL) {
        free_fn(scan_vec.begin);
    }
    if (adv_vec.begin != NULL) {
        free_fn(adv_vec.begin);
    }

    /* Silence is an unknown controller state, not a failed start. No timer can
     * safely duplicate a continuous set. A start/termination callback or actual
     * BT_STATE_OFF is required to settle the ticket; do not poll on the worker. */

done:
    pthread_mutex_lock(&g_shim_lock);
    if (g_a319_adv_workers > 0) {
        g_a319_adv_workers--;
    }
    pthread_mutex_unlock(&g_shim_lock);
    free(task);
    return NULL;
}

static void schedule_a319_bb15_adv_start(const char* reason, int delay_ms, uint32_t retry) {
    if (!is_coloros17_multilink_dm()) {
        return;
    }

    gw_a319_adv_task_t* task = NULL;
    pthread_mutex_lock(&g_shim_lock);
    if (!g_bt_state_on || !g_bb15_shadow_ready || !g_has_bdaddr ||
        g_ble_advertiser == NULL || g_a319_adv_id >= 0 || g_a319_adv_in_flight ||
        g_a319_submit_phase != ADV_SUBMIT_IDLE || gw_adv_retirement_unknown() ||
        g_rfcomm_ancs_active || aa15_live_conn_count_locked() > 0u) {
        pthread_mutex_unlock(&g_shim_lock);
        return;
    }
    if (g_a319_adv_workers >= GW_MAX_A319_ADV_WORKERS) {
        pthread_mutex_unlock(&g_shim_lock);
        ALOGE("A.319 connectable 0000bb15 BLE adv worker limit reached (%d)", GW_MAX_A319_ADV_WORKERS);
        return;
    }
    task = (gw_a319_adv_task_t*)calloc(1u, sizeof(*task));
    if (!task) {
        pthread_mutex_unlock(&g_shim_lock);
        return;
    }
    /* Fresh lifecycle triggers reset to FAST_60S when display is ON; preserve requested
     * low-power phase across fallback/downshift and explicit failure retries. */
    const int preserve_lp = (retry > 0u) ||
                            (reason && (strcmp(reason, "low_power_fallback") == 0 ||
                                        strcmp(reason, "display_off_downshift") == 0 ||
                                        strcmp(reason, "start_retry") == 0));
    if (!preserve_lp) {
        g_a319_adv_low_power = 0;
    }
    g_a319_adv_gen++;
    task->gen = g_a319_adv_gen;
    task->retry = retry;
    task->delay_ms = delay_ms;
    snprintf(task->reason, sizeof(task->reason), "%s", reason ? reason : "?");
    g_a319_adv_workers++;
    pthread_mutex_unlock(&g_shim_lock);

    pthread_t tid;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    int prc = pthread_create(&tid, &attr, a319_bb15_adv_worker_thread, task);
    pthread_attr_destroy(&attr);
    if (prc != 0) {
        ALOGE("A.319 connectable 0000bb15 BLE adv pthread_create failed rc=%d", prc);
        pthread_mutex_lock(&g_shim_lock);
        if (g_a319_adv_workers > 0) {
            g_a319_adv_workers--;
        }
        pthread_mutex_unlock(&g_shim_lock);
        free(task);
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
    g_a319_adv_id = -1;
    g_a319_adv_active_gen = 0u;
    g_a319_adv_active_low_power = 0;
    g_a319_adv_in_flight = 0;
    g_a319_adv_in_flight_gen = 0u;
    g_a319_adv_in_flight_since_ms = 0;
    g_a319_adv_low_power = 0;
    g_a319_adv_gen++;
    memset(g_aa15_live_conns, 0, sizeof(g_aa15_live_conns));
    g_aa15_live_conn_cursor = 0;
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
    g_aa15_handoff_grace_conn_id = -1;
    g_aa15_handoff_grace_until_ms = 0;
    g_dm_session_id = 0;
    g_dm_session_conn_id = -1;
    g_dm_wm_resp_seq = 0;
    g_aa15_dm_session_id = 0;
    g_aa15_dm_conn_id = -1;
    g_aa15_health_session_id = 0;
    g_aa15_health_conn_id = -1;
    g_aa15_sports_session_id = 0;
    g_aa15_sports_conn_id = -1;
    g_aa15_oobe_session_id = 0;
    g_aa15_oobe_conn_id = -1;
    g_aa15_ancs_conn_id = -1;
    g_aa15_ancs_has_ble = 0;
    memset(g_aa15_ancs_ble_bda, 0, sizeof(g_aa15_ancs_ble_bda));
    clear_bb15_oaf_state_locked(-1);
    g_bb15_conn_gen++;
    gatts_ind_q_clear_locked();
    if (!g_rfcomm_ancs_active) {
        gw_oaf_pending_q_clear(&g_oaf_pending_q);
        g_oaf_pending_open_mask = 0u;
    }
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
    elems[3].properties = 0x0au; /* READ | WRITE */
    elems[3].permissions = 0x0011u; /* GATT_PERM_READ | GATT_PERM_WRITE */

    elems[4].type = BTGATT_DB_CHARACTERISTIC;
    fill_bt_base_uuid16(elems[4].uuid, 0xbb17u);
    elems[4].properties = 0x0cu; /* WRITE_NO_RESPONSE | WRITE */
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
    int unreg_adv_id = -1;
    void* unreg_adv_iface = NULL;
    int need_restart_adv = 0;

    pthread_mutex_lock(&g_shim_lock);
    if (g_orig_gatts_cb_valid) {
        orig_cb = (bt_gatts_connection_cb_fn)(uintptr_t)g_orig_gatts_cb[BT_GATTS_CB_SLOT_CONNECTION];
    }
    if (connected) {
        if (g_ble_ind_fail_conn_id == conn_id) {
            g_ble_ind_fail_streak = 0u;
            g_ble_ind_fail_conn_id = -1;
        }
        if (server_if == g_aa15_server_if) {
            aa15_live_conn_set_locked(conn_id, 1, bda);
            g_a319_adv_gen++;
            g_a319_adv_in_flight = 0;
            g_a319_adv_in_flight_gen = 0u;
            g_a319_adv_in_flight_since_ms = 0;
            if (g_a319_adv_id >= 0) {
                unreg_adv_id = g_a319_adv_id;
                unreg_adv_iface = g_ble_advertiser;
                g_a319_adv_id = -1;
                g_a319_adv_active_gen = 0u;
                g_a319_adv_active_low_power = 0;
            }
            if (g_bb15_shadow_ready && bda_uses_bb15_locked(bda)) {
                conn_set_bb15_locked(conn_id, 1, 0);
            }
        }
    } else {
        int was_bb15 = conn_uses_bb15_locked(conn_id);
        int was_handed_off = conn_handed_off_locked(conn_id);
        if (g_ble_ind_fail_conn_id == conn_id) {
            g_ble_ind_fail_streak = 0u;
            g_ble_ind_fail_conn_id = -1;
        }
        if (server_if == g_aa15_server_if) {
            aa15_live_conn_set_locked(conn_id, 0, NULL);
            if (aa15_live_conn_count_locked() == 0u && !g_rfcomm_ancs_active &&
                g_bt_state_on && g_bb15_shadow_ready && g_has_bdaddr) {
                need_restart_adv = 1;
            }
        }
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
        if (g_aa15_oobe_conn_id == conn_id) {
            g_aa15_oobe_session_id = 0;
            g_aa15_oobe_conn_id = -1;
        }
        if (g_aa15_handoff_grace_conn_id == conn_id) {
            g_aa15_handoff_grace_conn_id = -1;
            g_aa15_handoff_grace_until_ms = 0;
        }
        if (g_aa15_ancs_conn_id == conn_id ||
            (server_if == g_aa15_server_if && aa15_live_conn_count_locked() == 0u)) {
            g_aa15_ancs_conn_id = -1;
            g_aa15_ancs_has_ble = 0;
            memset(g_aa15_ancs_ble_bda, 0, sizeof(g_aa15_ancs_ble_bda));
            if (!g_rfcomm_ancs_active) {
                notify_ancs_off = 1;
            }
        }
        if (aa15_live_conn_count_locked() == 0u && !g_rfcomm_ancs_active) {
            gw_oaf_pending_q_clear(&g_oaf_pending_q);
            g_oaf_pending_open_mask = 0u;
        }
        if (was_bb15 || was_handed_off || g_dm_session_conn_id == conn_id) {
            if (g_dm_session_conn_id == conn_id) {
                g_dm_session_id = 0;
                g_dm_session_conn_id = -1;
                g_dm_wm_resp_seq = 0;
            }
            clear_bb15_oaf_state_locked(conn_id);
            g_bb15_conn_gen++;
        } else if (server_if == g_aa15_server_if) {
            gw_bb15_reset_runtime_locked(conn_id);
        }
    }
    pthread_mutex_unlock(&g_shim_lock);

    if (unreg_adv_id >= 0) {
        a319_bb15_adv_unregister_now(unreg_adv_iface, unreg_adv_id, "gatts_connect");
    }
    if (notify_ancs_off) {
        notify_dcc_oaf_link_state(0, 0);
    }
    if (orig_cb) {
        orig_cb(conn_id, server_if, connected, bda);
    }
    if (need_restart_adv) {
        schedule_a319_bb15_adv_start("gatts_disconnect", 250, 0u);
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
        int need_start_a319_adv = 0;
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
                    need_start_a319_adv = 1;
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
        if (need_start_a319_adv) {
            schedule_a319_bb15_adv_start("bb15_shadow_ready", 150, 0u);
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
    int is_aa15;
    uint32_t gen;
    int sc_reject;
    int delay_ms;
    uint32_t req_f2;
    uint32_t resp_seq;
    uint16_t session_id;
    char tag[48];
    size_t frame_len;
    uint8_t frame[128];
} gw_dm_reply_task_t;

static int send_bb15_synthetic_chunk_locked(int conn_id, uint32_t expected_gen,
                                         const uint8_t* frame, size_t frame_len,
                                         const char* tag, uint32_t local_epoch, int cookie) {
    if (!frame || frame_len == 0u) {
        return 1;
    }
    bt_gatts_send_indication_fn orig_ind = NULL;
    void* aosp_handle = NULL;
    int server_if = -1;
    uint16_t bb_tx_hdl = 0u;
    int can_send = 0;

    pthread_mutex_lock(&g_shim_lock);
    if ((local_epoch ? gw_bb15_br_get_conn_epoch(&g_bb15_bridge, conn_id) == local_epoch :
                       g_bb15_conn_gen == expected_gen) &&
        g_bb15_shadow_ready &&
        (conn_uses_bb15_locked(conn_id) || conn_handed_off_locked(conn_id)) &&
        g_aa15_server_if >= 0 &&
        g_bb15_handles[1] != 0u &&
        g_orig_gatts_send_indication != NULL) {
        orig_ind = g_orig_gatts_send_indication;
        aosp_handle = g_aosp_handle;
        server_if = g_aa15_server_if;
        bb_tx_hdl = g_bb15_handles[1];
        can_send = gatts_ind_q_push_locked(conn_id, cookie);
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
            gatts_ind_q_remove_last_locked(conn_id, cookie);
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
                gatts_ind_q_remove_last_locked(conn_id, cookie);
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
    return rc;
}

/* One physical submitter owns this waiter. Late callbacks retain their own
 * cookie in the FIFO and cannot complete the next physical submission. */
static int gw_piece_ticket_locked(void) {
    if (g_reject_ticket < 2 || g_reject_ticket >= 0x7ffffffe) g_reject_ticket = 2;
    else ++g_reject_ticket;
    g_reject_receipt = -1;
    return g_reject_wait_ticket = g_reject_ticket;
}

static int gw_piece_settle_locked(int conn, uint32_t gen, const struct timespec* deadline) {
    while (g_reject_receipt < 0 && gw_bb15_br_get_conn_epoch(&g_bb15_bridge,conn) == gen)
        if (pthread_cond_timedwait(&g_reject_cv,&g_shim_lock,deadline) != 0) break;
    if (g_reject_receipt < 0) {
        for (unsigned i=0; i<g_gatts_ind_q_count; ++i) {
            unsigned j = (g_gatts_ind_q_head+i)%GW_MAX_GATTS_IND_QUEUE;
            if (g_gatts_ind_q[j].conn_id == conn && g_gatts_ind_q[j].is_synth == g_reject_wait_ticket)
                g_gatts_ind_q[j].uncertain = 1;
        }
    }
    return g_reject_receipt == 0 && gw_bb15_br_get_conn_epoch(&g_bb15_bridge,conn) == gen ? 0 : 1;
}

/* Serialized by g_synth_reject_lock across synthetic replies; g_gatts_ind_call_lock
 * wraps ONLY the instantaneous submission so waiting on air callbacks never blocks
 * unrelated GATT connections. */
static int gw_send_reject_piece(int conn, uint32_t gen, const uint8_t* part,
                                size_t n, const char* tag, const struct timespec* deadline) {
    for (unsigned attempt = 0; attempt < 3u; ++attempt) {
        pthread_mutex_lock(&g_gatts_ind_call_lock);
        pthread_mutex_lock(&g_shim_lock);
        if (!gen || gw_bb15_br_get_conn_epoch(&g_bb15_bridge, conn) != gen) {
            pthread_mutex_unlock(&g_shim_lock);
            pthread_mutex_unlock(&g_gatts_ind_call_lock);
            return 1;
        }
        const int ticket = gw_piece_ticket_locked();
        pthread_mutex_unlock(&g_shim_lock);
        int rc = send_bb15_synthetic_chunk_locked(conn, gen, part, n, tag, gen, ticket);
        pthread_mutex_unlock(&g_gatts_ind_call_lock);

        pthread_mutex_lock(&g_shim_lock);
        if (rc == 0) {
            int ok = gw_piece_settle_locked(conn,gen,deadline) == 0;
            g_reject_wait_ticket = 0;
            pthread_mutex_unlock(&g_shim_lock);
            return ok ? 0 : 1;
        }
        g_reject_wait_ticket = 0;
        pthread_mutex_unlock(&g_shim_lock);
        if (attempt < 2u) usleep(10000u << attempt);
    }
    return 1;
}

/* No donor/server negotiated-MTU callback is assumed. The only messages that
 * use local_epoch here are session-1 rejections. The mandatory ATT MTU=23
 * guarantees a value of 20 bytes: OAF envelope=8, up to 12 bytes per piece. */
static int send_bb15_synthetic_frame_now(int conn_id, uint32_t expected_gen,
                                          const uint8_t* frame, size_t frame_len,
                                          const char* tag, uint32_t local_epoch) {
    if (!frame || !frame_len) return 1;
    int rc = 1;
    if (!local_epoch) {
        pthread_mutex_lock(&g_gatts_ind_call_lock);
        rc = send_bb15_synthetic_chunk_locked(conn_id, expected_gen, frame, frame_len, tag, 0u, 1);
        pthread_mutex_unlock(&g_gatts_ind_call_lock);
        return rc;
    }
    pthread_mutex_lock(&g_synth_reject_lock);
    struct timespec deadline = {0,0};
    if (!gw_piece_deadline(&deadline)) goto out; /* one monotonic deadline per reply */
    if (frame_len > 20u) {
        const uint8_t* body = NULL;
        uint16_t flen = 0u, sid = 0u;
        uint8_t frag = 0u;
        int ctrl = 0;
        if (gw_bb15_br_validate_frame(frame, frame_len, &body, &flen, &sid, &frag, &ctrl) &&
            sid == 1u && !ctrl && !frag && flen > 2u) {
            size_t n = (size_t)flen - 2u, off = 0u;
            while (off < n) {
                uint8_t part[20];
                size_t take = n - off > 12u ? 12u : n - off;
                uint8_t mode = off == 0u ? 1u : (off + take == n ? 3u : 2u);
                size_t len = build_oaf_ble_fragment_frame(part, sizeof(part), sid, mode, body + 2u + off, take);
                if (!len) { rc = 1; break; }
                rc = gw_send_reject_piece(conn_id, local_epoch, part, len, tag, &deadline);
                if (rc != 0) break;
                off += take;
            }
        }
    } else {
        rc = gw_send_reject_piece(conn_id, local_epoch, frame, frame_len, tag, &deadline);
    }
out:
    pthread_mutex_unlock(&g_synth_reject_lock);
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
    if (pkt[5] > GW_OAF_BRIDGE_CHAN_OOBE) {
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

static int rfcomm_write_all(int fd, const uint8_t* buf, size_t len) {
    size_t sent = 0u;
    while (sent < len) {
        ssize_t n = send(fd, buf + sent, len - sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                struct pollfd pfd;
                pfd.fd = fd;
                pfd.events = POLLOUT;
                pfd.revents = 0;
                if (poll(&pfd, 1, 2000) <= 0) {
                    return -1;
                }
                continue;
            }
            return -1;
        }
        if (n == 0) {
            return -1;
        }
        sent += (size_t)n;
    }
    return 0;
}

static int lookup_rfcomm_channel_locked(uint8_t channel,
                                        gw_rfcomm_oaf_proxy_t** out_proxy,
                                        uint16_t* out_sess,
                                        uint64_t* out_gen) {
    uint64_t pref_gen = (channel < 4u) ? g_last_gwor_rfcomm_gen[channel] : 0u;
    gw_rfcomm_oaf_proxy_t* best = NULL;
    uint16_t best_sess = 0u;
    int best_prio = 0;

    for (unsigned i = 0; i < GW_MAX_RFCOMM_PROXIES; ++i) {
        gw_rfcomm_oaf_proxy_t* p = g_rfcomm_proxies[i];
        if (!p || !p->in_use || !p->alive) {
            continue;
        }
        uint16_t sess = 0u;
        if (channel == GW_OAF_BRIDGE_CHAN_DM) {
            sess = p->dm_session_id;
        } else if (channel == GW_OAF_BRIDGE_CHAN_HEALTH) {
            sess = p->health_session_id;
        } else if (channel == GW_OAF_BRIDGE_CHAN_SPORTS) {
            sess = p->sports_session_id;
        } else if (channel == GW_OAF_BRIDGE_CHAN_OOBE) {
            sess = p->oobe_session_id;
        }
        if (sess == 0u) {
            continue;
        }
        int prio = gw_rfcomm_proxy_priority(p->is_bb15, p->detached_mcu, p->gen, pref_gen);
        if (prio > best_prio) {
            best_prio = prio;
            best = p;
            best_sess = sess;
        }
    }
    if (best != NULL && best_sess != 0u) {
        *out_proxy = best;
        *out_sess = best_sess;
        if (out_gen) {
            *out_gen = best->gen;
        }
        return 1;
    }
    return 0;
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
    if (channel == GW_OAF_BRIDGE_CHAN_OOBE) {
        if (g_aa15_oobe_session_id != 0u && g_aa15_oobe_conn_id >= 0 &&
            g_aa15_handles[1] != 0u) {
            *out_conn_id = g_aa15_oobe_conn_id;
            *out_sess = g_aa15_oobe_session_id;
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
    if (channel == GW_OAF_BRIDGE_CHAN_OOBE) {
        return (g_aa15_oobe_session_id == sess && g_aa15_oobe_conn_id == conn_id);
    }
    return 0;
}

static int send_ble_oaf_single_frame(uint8_t channel, int target_conn_id,
                                     uint16_t target_sess, int target_is_bb15,
                                     uint8_t cmd_id, const uint8_t* frame,
                                     size_t frame_len, size_t total_payload_len,
                                     unsigned frag_idx, unsigned frag_cnt) {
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
        can_send = gatts_ind_q_push_locked(target_conn_id, 1);
    }
    pthread_mutex_unlock(&g_shim_lock);

    int rc = 1;
    int stale_ble_teardown = 0;
    int stale_notify_ancs_off = 0;
    int stale_restart_adv = 0;
    bt_gatts_disconnect_fn stale_disc_fn = NULL;
    int stale_server_if = -1;
    int stale_has_bda = 0;
    uint8_t stale_bda[6];
    memset(stale_bda, 0, sizeof(stale_bda));

    if (can_send) {
        static int s_cpp_alloc_resolved = 0;
        static cpp_operator_new_fn s_op_new = NULL;
        static cpp_operator_delete_fn s_op_del = NULL;
        cpp_operator_new_fn op_new = NULL;
        cpp_operator_delete_fn op_del = NULL;
        if (__atomic_load_n(&s_cpp_alloc_resolved, __ATOMIC_ACQUIRE)) {
            op_new = s_op_new;
            op_del = s_op_del;
        } else {
            cpp_operator_new_fn fn_new = (cpp_operator_new_fn)dlsym(RTLD_DEFAULT, "_Znwj");
            if (!fn_new && aosp_handle) {
                fn_new = (cpp_operator_new_fn)dlsym(aosp_handle, "_Znwj");
            }
            cpp_operator_delete_fn fn_del = (cpp_operator_delete_fn)dlsym(RTLD_DEFAULT, "_ZdlPv");
            if (!fn_del && aosp_handle) {
                fn_del = (cpp_operator_delete_fn)dlsym(aosp_handle, "_ZdlPv");
            }
            pthread_mutex_lock(&g_shim_lock);
            if (!__atomic_load_n(&s_cpp_alloc_resolved, __ATOMIC_RELAXED)) {
                s_op_new = fn_new;
                s_op_del = fn_del;
                if ((fn_new && fn_del) || aosp_handle != NULL) {
                    __atomic_store_n(&s_cpp_alloc_resolved, 1, __ATOMIC_RELEASE);
                }
            }
            op_new = s_op_new;
            op_del = s_op_del;
            pthread_mutex_unlock(&g_shim_lock);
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
                ALOGE("MCU->OAF bridge send_indication failed rc=%d (ch=%s, conn_id=%d, hdl=%u, cmd=%u, frag=%u/%u)",
                      rc, oaf_bridge_channel_name(channel), target_conn_id,
                      (unsigned)tx_hdl, (unsigned)cmd_id, frag_idx + 1u, frag_cnt);
                pthread_mutex_lock(&g_shim_lock);
                gatts_ind_q_remove_last_locked(target_conn_id, 1);
                if (g_ble_ind_fail_conn_id == target_conn_id) {
                    g_ble_ind_fail_streak++;
                } else {
                    g_ble_ind_fail_conn_id = target_conn_id;
                    g_ble_ind_fail_streak = 1u;
                }
                if (g_ble_ind_fail_streak >= 3u) {
                    g_ble_ind_fail_streak = 0u;
                    g_ble_ind_fail_conn_id = -1;
                    stale_ble_teardown = 1;
                    stale_server_if = g_aa15_server_if;
                    stale_disc_fn = g_orig_gatts_disconnect;
                    stale_has_bda = aa15_live_conn_get_bda_locked(target_conn_id, stale_bda);
                    aa15_live_conn_set_locked(target_conn_id, 0, NULL);
                    conn_set_bb15_locked(target_conn_id, 0, 1);
                    conn_set_handed_off_locked(target_conn_id, 0);
                    gatts_ind_q_purge_conn_locked(target_conn_id);
                    if (g_aa15_dm_conn_id == target_conn_id) {
                        g_aa15_dm_session_id = 0;
                        g_aa15_dm_conn_id = -1;
                    }
                    if (g_aa15_health_conn_id == target_conn_id) {
                        g_aa15_health_session_id = 0;
                        g_aa15_health_conn_id = -1;
                    }
                    if (g_aa15_sports_conn_id == target_conn_id) {
                        g_aa15_sports_session_id = 0;
                        g_aa15_sports_conn_id = -1;
                    }
                    if (g_aa15_oobe_conn_id == target_conn_id) {
                        g_aa15_oobe_session_id = 0;
                        g_aa15_oobe_conn_id = -1;
                    }
                    if (g_aa15_handoff_grace_conn_id == target_conn_id) {
                        g_aa15_handoff_grace_conn_id = -1;
                        g_aa15_handoff_grace_until_ms = 0;
                    }
                    if (g_aa15_ancs_conn_id == target_conn_id || aa15_live_conn_count_locked() == 0u) {
                        g_aa15_ancs_conn_id = -1;
                        g_aa15_ancs_has_ble = 0;
                        memset(g_aa15_ancs_ble_bda, 0, sizeof(g_aa15_ancs_ble_bda));
                        if (!g_rfcomm_ancs_active) {
                            stale_notify_ancs_off = 1;
                        }
                    }
                    if (g_dm_session_conn_id == target_conn_id) {
                        g_dm_session_id = 0;
                        g_dm_session_conn_id = -1;
                        g_dm_wm_resp_seq = 0;
                    }
                    clear_bb15_oaf_state_locked(target_conn_id);
                    g_bb15_conn_gen++;
                    if (aa15_live_conn_count_locked() == 0u && !g_rfcomm_ancs_active) {
                        gw_oaf_pending_q_clear(&g_oaf_pending_q);
                        g_oaf_pending_open_mask = 0u;
                        if (g_bt_state_on && g_bb15_shadow_ready && g_has_bdaddr) {
                            stale_restart_adv = 1;
                        }
                    }
                }
                pthread_mutex_unlock(&g_shim_lock);
            } else {
                pthread_mutex_lock(&g_shim_lock);
                if (g_ble_ind_fail_conn_id == target_conn_id) {
                    g_ble_ind_fail_streak = 0u;
                    g_ble_ind_fail_conn_id = -1;
                }
                pthread_mutex_unlock(&g_shim_lock);
                if (frag_idx == 0u || frag_idx + 1u == frag_cnt) {
                    ALOGI("Sent MCU->OAF %s reply on %s (conn_id=%d, sess=%u, cmd=%u, payload=%zu, frame=%zu, frag=%u/%u)",
                          oaf_bridge_channel_name(channel),
                          target_is_bb15 ? "0000bb15" : "0000aa15",
                          target_conn_id, (unsigned)target_sess, (unsigned)cmd_id,
                          total_payload_len, frame_len, frag_idx + 1u, frag_cnt);
                }
            }
        }
    }
    pthread_mutex_unlock(&g_gatts_ind_call_lock);

    if (stale_ble_teardown) {
        ALOGW("BLE OAF stale link recovery: tearing down zombie conn_id=%d (has_bda=%d, link_off=%d, restart_adv=%d)",
              target_conn_id, stale_has_bda, stale_notify_ancs_off, stale_restart_adv);
        if (stale_disc_fn && stale_server_if >= 0 && stale_has_bda) {
            stale_disc_fn(stale_server_if, stale_bda, target_conn_id);
        }
        if (stale_notify_ancs_off) {
            notify_dcc_oaf_link_state(0, 0);
        }
        if (stale_restart_adv) {
            schedule_a319_bb15_adv_start("stale_ble_tx", 250, 0u);
        }
    }
    return rc;
}

static int send_oaf_dm_bridged_frame_ex(uint8_t channel, uint8_t cmd_id,
                                        const uint8_t* payload, size_t payload_len,
                                        int allow_enqueue) {
    if (payload_len > GW_OAF_DM_BRIDGE_MAX_PAYLOAD || (payload_len > 0u && !payload)) {
        return 1;
    }

    /* 1. Prefer live Classic BT RFCOMM OAF session (Android HeyTap Health primary transport). */
    gw_rfcomm_oaf_proxy_t* rf_proxy = NULL;
    uint16_t rf_sess = 0u;
    uint64_t rf_gen = 0u;
    pthread_mutex_lock(&g_shim_lock);
    (void)lookup_rfcomm_channel_locked(channel, &rf_proxy, &rf_sess, &rf_gen);
    pthread_mutex_unlock(&g_shim_lock);

    if (rf_proxy != NULL && rf_sess != 0u) {
        size_t cap = payload_len + 16u;
        uint8_t* frame = (uint8_t*)malloc(cap);
        if (!frame) {
            return 1;
        }
        size_t frame_len = build_oaf_dm_data_frame(frame, cap, rf_sess,
                                                   cmd_id, payload, payload_len);
        if (frame_len == 0u) {
            free(frame);
            return 1;
        }
        int wrc = -1;
        int rf_stale = 0;
        int64_t tx_now_ms = gw_monotonic_ms_now();
        pthread_mutex_lock(&rf_proxy->tx_lock);
        if (rf_proxy->tx_alive && rf_proxy->tx_gen == rf_gen && rf_proxy->bt_fd >= 0) {
            wrc = rfcomm_write_all(rf_proxy->bt_fd, frame, frame_len);
            rf_stale = gw_bt_link_on_tx(&rf_proxy->link_health, tx_now_ms, wrc == 0);
            if (rf_stale && rf_proxy->bt_fd >= 0) {
                shutdown(rf_proxy->bt_fd, SHUT_RDWR);
            }
        }
        pthread_mutex_unlock(&rf_proxy->tx_lock);
        free(frame);
        if (wrc == 0) {
            ALOGI("Sent MCU->OAF %s reply over Classic BT RFCOMM (sess=%u, cmd=%u, payload=%zu, frame=%zu)",
                  oaf_bridge_channel_name(channel), (unsigned)rf_sess,
                  (unsigned)cmd_id, payload_len, frame_len);
            return 0;
        }
        ALOGE("MCU->OAF RFCOMM write failed (ch=%s, sess=%u, cmd=%u, len=%zu, stale=%d); checking BLE fallback",
              oaf_bridge_channel_name(channel), (unsigned)rf_sess,
              (unsigned)cmd_id, payload_len, rf_stale);
    }

    /* 2. Fall back to BLE GATT 0000aa15 / 0000bb15 (iOS & Android BLE OAF). */
    int target_conn_id = -1;
    uint16_t target_sess = 0u;
    int target_is_bb15 = 0;

    pthread_mutex_lock(&g_shim_lock);
    (void)lookup_aa15_channel_locked(channel, &target_conn_id, &target_sess, &target_is_bb15);
    pthread_mutex_unlock(&g_shim_lock);

    if (target_sess == 0u || target_conn_id < 0) {
        if (allow_enqueue) {
            int64_t now_ms = gw_monotonic_ms_now();
            unsigned qcnt = 0u;
            pthread_mutex_lock(&g_shim_lock);
            (void)gw_oaf_pending_q_push(&g_oaf_pending_q, channel, cmd_id, payload, payload_len, now_ms);
            qcnt = g_oaf_pending_q.count;
            pthread_mutex_unlock(&g_shim_lock);
            ALOGI("MCU->OAF bridge queued (pending=%u): no live %s session (cmd=%u, len=%zu)",
                  qcnt, oaf_bridge_channel_name(channel), (unsigned)cmd_id, payload_len);
        } else {
            ALOGI("MCU->OAF bridge drop: no live %s session (cmd=%u, len=%zu)",
                  oaf_bridge_channel_name(channel), (unsigned)cmd_id, payload_len);
        }
        return 1;
    }

    if (payload_len <= GW_OAF_BLE_MAX_UNFRAG_PAYLOAD) {
        uint8_t frame[GW_OAF_BLE_MAX_UNFRAG_PAYLOAD + 16u];
        size_t frame_len = build_oaf_dm_data_frame(frame, sizeof(frame), target_sess,
                                                   cmd_id, payload, payload_len);
        if (frame_len == 0u) {
            return 1;
        }
        return send_ble_oaf_single_frame(channel, target_conn_id, target_sess, target_is_bb15,
                                         cmd_id, frame, frame_len, payload_len, 0u, 1u);
    }

    /* Multi-KB BLE OAF packet (e.g. HeyHealthService 7941 -> cmd 135): fragment via AFFragmenter (1/2/3). */
    size_t stream_len = 2u + payload_len;
    uint8_t* stream = (uint8_t*)malloc(stream_len);
    if (!stream) {
        return 1;
    }
    stream[0] = 0x00u;
    stream[1] = cmd_id;
    memcpy(stream + 2u, payload, payload_len);

    const size_t max_chunk = GW_OAF_BLE_MAX_UNFRAG_PAYLOAD;
    const unsigned frag_cnt = (unsigned)((stream_len + max_chunk - 1u) / max_chunk);
    size_t off = 0u;
    unsigned idx = 0u;
    int rc = 0;
    while (off < stream_len) {
        size_t chunk_len = stream_len - off;
        if (chunk_len > max_chunk) {
            chunk_len = max_chunk;
        }
        uint8_t frag_mode = (idx == 0u)
            ? (uint8_t)GW_OAF_FRAG_FIRST
            : ((off + chunk_len >= stream_len) ? (uint8_t)GW_OAF_FRAG_LAST
                                               : (uint8_t)GW_OAF_FRAG_MIDDLE);
        uint8_t frag_frame[GW_OAF_BLE_MAX_UNFRAG_PAYLOAD + 16u];
        size_t frag_len = build_oaf_ble_fragment_frame(frag_frame, sizeof(frag_frame),
                                                       target_sess, frag_mode,
                                                       stream + off, chunk_len);
        if (frag_len == 0u) {
            rc = 1;
            break;
        }
        rc = send_ble_oaf_single_frame(channel, target_conn_id, target_sess, target_is_bb15,
                                       cmd_id, frag_frame, frag_len, payload_len, idx, frag_cnt);
        if (rc != 0) {
            break;
        }
        off += chunk_len;
        idx++;
    }
    free(stream);
    return rc;
}

static int send_oaf_dm_bridged_frame(uint8_t channel, uint8_t cmd_id,
                                     const uint8_t* payload, size_t payload_len) {
    return send_oaf_dm_bridged_frame_ex(channel, cmd_id, payload, payload_len, 1);
}

static void* oaf_channel_open_worker_thread(void* arg) {
    (void)arg;
    for (;;) {
        /* Brief settle delay so peer finishes SC RSP handling before draining queued TX frames. */
        usleep(250000);
        uint8_t mask = 0u;
        pthread_mutex_lock(&g_shim_lock);
        mask = g_oaf_pending_open_mask;
        g_oaf_pending_open_mask = 0u;
        if (mask == 0u) {
            if (g_oaf_flush_workers > 0) {
                g_oaf_flush_workers--;
            }
            pthread_mutex_unlock(&g_shim_lock);
            break;
        }
        pthread_mutex_unlock(&g_shim_lock);

        int64_t now_ms = gw_monotonic_ms_now();
        for (uint8_t ch = 0u; ch <= GW_OAF_BRIDGE_CHAN_OOBE; ++ch) {
            if ((mask & (uint8_t)(1u << ch)) == 0u) {
                continue;
            }
            for (unsigned k = 0u; k < GW_OAF_PENDING_Q_CAP; ++k) {
                uint8_t cmd_id = 0u;
                uint8_t* payload = NULL;
                size_t payload_len = 0u;
                int got = 0;
                pthread_mutex_lock(&g_shim_lock);
                got = gw_oaf_pending_q_pop_channel(&g_oaf_pending_q, ch, now_ms,
                                                   &cmd_id, &payload, &payload_len);
                pthread_mutex_unlock(&g_shim_lock);
                if (!got) {
                    break;
                }
                (void)send_oaf_dm_bridged_frame_ex(ch, cmd_id, payload, payload_len, 0);
                free(payload);
            }
            /* Proactively query phone app permissions (cmd 142) once wear:devicemanager opens. */
            if (ch == GW_OAF_BRIDGE_CHAN_DM) {
                (void)send_oaf_dm_bridged_frame_ex(GW_OAF_BRIDGE_CHAN_DM,
                                                   (uint8_t)GW_OAF_DM_CMD_REQ_APP_PERM,
                                                   NULL, 0u, 0);
            }
        }

        pthread_mutex_lock(&g_shim_lock);
        if (g_oaf_pending_open_mask == 0u) {
            if (g_oaf_flush_workers > 0) {
                g_oaf_flush_workers--;
            }
            pthread_mutex_unlock(&g_shim_lock);
            break;
        }
        pthread_mutex_unlock(&g_shim_lock);
    }
    return NULL;
}

static void spawn_oaf_channel_open_worker(uint8_t opened_mask) {
    if (opened_mask == 0u) {
        return;
    }
    int can_spawn = 0;
    pthread_mutex_lock(&g_shim_lock);
    g_oaf_pending_open_mask |= opened_mask;
    if (g_oaf_flush_workers == 0) {
        g_oaf_flush_workers = 1;
        can_spawn = 1;
    }
    pthread_mutex_unlock(&g_shim_lock);
    if (!can_spawn) {
        return;
    }
    pthread_t tid;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    int prc = pthread_create(&tid, &attr, oaf_channel_open_worker_thread, NULL);
    pthread_attr_destroy(&attr);
    if (prc != 0) {
        pthread_mutex_lock(&g_shim_lock);
        if (g_oaf_flush_workers > 0) {
            g_oaf_flush_workers--;
        }
        pthread_mutex_unlock(&g_shim_lock);
    }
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

    uint8_t* pkt = (uint8_t*)malloc(8u + GW_OAF_DM_BRIDGE_MAX_PAYLOAD);
    if (!pkt) {
        close(fd);
        pthread_mutex_lock(&g_shim_lock);
        g_dm_bridge_started = 0;
        pthread_mutex_unlock(&g_shim_lock);
        return NULL;
    }

    ALOGI("Started MCU->OAF DM bridge listener on @%s (fd=%d, max_payload=%u)",
          GW_OAF_DM_BRIDGE_SOCK_NAME, fd, (unsigned)GW_OAF_DM_BRIDGE_MAX_PAYLOAD);

    for (;;) {
        ssize_t n = recv(fd, pkt, 8u + GW_OAF_DM_BRIDGE_MAX_PAYLOAD, 0);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            ALOGE("MCU->OAF DM bridge recv() error errno=%d", errno);
            usleep(50000);
            continue;
        }
        if (n == 5 && pkt[0] == (uint8_t)'G' && pkt[1] == (uint8_t)'W' &&
            pkt[2] == (uint8_t)'D' && pkt[3] == (uint8_t)'P') {
            const int display_off = (pkt[4] != 0u) ? 1 : 0;
            void* unreg_iface = NULL;
            int adv_id = -1;
            gw_ble_adv_display_action_t action = GW_BLE_ADV_DISPLAY_NOOP;
            const int64_t now_ms = gw_monotonic_ms_now();
            pthread_mutex_lock(&g_shim_lock);
            g_display_state_seq++;
            if (is_coloros17_multilink_dm()) {
                gw_a319_adv_reducer_t st;
                a319_adv_state_load_locked(&st);
                action = gw_a319_adv_reduce_display_change(
                    &st, display_off, now_ms,
                    g_bt_state_on, g_bb15_shadow_ready, g_has_bdaddr,
                    g_rfcomm_ancs_active, aa15_live_conn_count_locked(),
                    &adv_id);
                if (adv_id >= 0) {
                    unreg_iface = g_ble_advertiser;
                }
                a319_adv_state_store_locked(&st);
            } else {
                g_display_off_known = 1;
                g_display_off_cached = display_off;
            }
            pthread_mutex_unlock(&g_shim_lock);
            if (action == GW_BLE_ADV_DISPLAY_DOWNSHIFT) {
                ALOGI("Display OFF mid-burst: downshifting 0000bb15 BLE adv (adv_id=%d) FAST_60S -> LOW_POWER",
                      adv_id);
                a319_bb15_adv_unregister_now(unreg_iface, adv_id, "display_off_downshift");
                schedule_a319_bb15_adv_start("low_power_fallback", 150, 0u);
            } else if (action == GW_BLE_ADV_DISPLAY_UPSHIFT) {
                ALOGI("Display ON while disconnected: upshifting 0000bb15 BLE adv (adv_id=%d) LOW_POWER -> FAST_60S",
                      adv_id);
                a319_bb15_adv_unregister_now(unreg_iface, adv_id, "display_on_upshift");
                schedule_a319_bb15_adv_start("display_on_upshift", 150, 0u);
            } else if (action == GW_BLE_ADV_DISPLAY_RECOVER) {
                ALOGI("Display ON while disconnected with no active 0000bb15 BLE adv: recovering FAST_60S");
                schedule_a319_bb15_adv_start("display_on_recover", 150, 0u);
            }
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
    free(pkt);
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
    if (task->is_aa15) {
        for (int i = 0; i < slices; ++i) {
            usleep(10000);
            pthread_mutex_lock(&g_shim_lock);
            int alive = (g_aa15_server_if >= 0 &&
                         g_aa15_dm_conn_id == task->conn_id &&
                         g_aa15_dm_session_id == task->session_id);
            pthread_mutex_unlock(&g_shim_lock);
            if (!alive) {
                goto done;
            }
        }
        (void)send_ble_oaf_single_frame(GW_OAF_BRIDGE_CHAN_DM, task->conn_id,
                                        task->session_id, 0,
                                        (uint8_t)GW_OAF_DM_CMD_WORK_MODE,
                                        task->frame, task->frame_len,
                                        task->frame_len >= 10u ? task->frame_len - 10u : 0u,
                                        0u, 1u);
        goto done;
    }

    /* Wait in 10 ms slices so active bursts finish first, aborting if connection resets. */
    for (int i = 0; i < slices; ++i) {
        usleep(10000);
        pthread_mutex_lock(&g_shim_lock);
        int alive = ((task->sc_reject ? (task->gen && gw_bb15_br_get_conn_epoch(&g_bb15_bridge, task->conn_id) == task->gen) :
                                      g_bb15_conn_gen == task->gen) &&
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
        int alive = ((task->sc_reject ? (task->gen && gw_bb15_br_get_conn_epoch(&g_bb15_bridge, task->conn_id) == task->gen) :
                                      g_bb15_conn_gen == task->gen) &&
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

    if (send_bb15_synthetic_frame_now(task->conn_id, task->gen, task->frame, task->frame_len,
                                      task->tag, task->sc_reject ? task->gen : 0u) != 0)
        ALOGW("OAF reply incomplete, no suffix or session committed (conn=%d tag=%s)", task->conn_id, task->tag);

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
    gw_dm_work_mode_req_t wm_req;
    if (!parse_dm_work_mode_req(body + 4, (size_t)frame_len - 4u, &wm_req)) {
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
    task->req_f2 = wm_req.req_f2;
    task->resp_seq = g_dm_wm_resp_seq;
    task->session_id = g_dm_session_id;
    snprintf(task->tag, sizeof(task->tag), "DM_WORK_MODE(35) sess=%u seq=%u",
             (unsigned)task->session_id, (unsigned)task->resp_seq);
    task->frame_len = build_watch_dm_reply(task->frame, task->session_id, &wm_req, task->resp_seq);
    g_dm_wm_active_workers++;
    ALOGI("Intercepted wear:devicemanager DM_WORK_MODE(35) (conn_id=%d, sess=%u, req_f2=%u, f4=%u, has_f5=%u, f6=%zuB)",
          conn_id, (unsigned)task->session_id, (unsigned)wm_req.req_f2,
          (unsigned)wm_req.phone_type, (unsigned)wm_req.has_f5, wm_req.f6_len);
    return task;
}

static gw_dm_reply_task_t* maybe_prepare_bb15_sc_reject_locked(
    int conn_id, uint16_t watch_agent_id, uint16_t phone_agent_id, const char* prof) {
    if (!prof || prof[0] == '\0' || strlen(prof) >= GW_MAX_BB15_PROFILE_LEN) {
        return NULL;
    }
    if (g_dm_wm_active_workers >= GW_MAX_DM_WM_WORKERS) {
        return NULL;
    }
    gw_dm_reply_task_t* task = (gw_dm_reply_task_t*)calloc(1u, sizeof(*task));
    if (!task) {
        return NULL;
    }
    task->conn_id = conn_id;
    task->sc_reject = 1;
    task->gen = gw_bb15_br_ensure_conn_epoch(&g_bb15_bridge, conn_id);
    if (!task->gen) { free(task); return NULL; }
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

static int is_coloros17_multilink_dm(void) {
    static int cached = -1;
    if (cached >= 0) {
        return cached;
    }
    char prop[PROP_VALUE_MAX];
    memset(prop, 0, sizeof(prop));
    int n = __system_property_get("ro.build.version.opporom", prop);
    if (n <= 0) {
        const char* env_rom = getenv("GW_TEST_OPPOROM");
        if (env_rom && env_rom[0] != '\0') {
            snprintf(prop, sizeof(prop), "%s", env_rom);
            n = (int)strlen(prop);
        }
    }
    cached = (n >= 3 && prop[0] == 'V' && prop[1] == '1' && prop[2] == '7') ? 1 : 0;
    ALOGI("Detected opporom='%s' -> A.319 ColorOS 17 mode=%d (5B mChannel DM + connectable 0000bb15 adv)",
          prop, cached);
    return cached;
}

/*
 * On A.319 (ColorOS 17.0.0), HeyDeviceCompanion's SystemInfo(7), Battery(8),
 * PeerDeviceInfo(35), and TouchTransferWF(166 = 0xA6) handlers unconditionally
 * call AbsMessageHandler.g(), which splits a 5-byte MCU Multi-Link mChannel
 * header ({0x00, 0x00, 0x00, 0x00, deviceSequence=1}) off the start of incoming
 * payloads. (Note: cmd=140 is UnpairSecondaryDeviceHandler, which does NOT use
 * the 5-byte mChannel header.)
 * When iOS delivers these commands directly over 0000aa15 OAF (no BES MCU),
 * insert the 5-byte primary-phone mChannel prefix so HeyDeviceCompanion parses
 * the protobuf intact (and never throws IllegalArgumentException on 0-byte cmd=8).
 */
static int maybe_inject_a319_dm_channel_prefix(const gw_byte_vec_t* vec,
                                               uint16_t dm_session_id,
                                               uint8_t* out_buf,
                                               size_t out_cap,
                                               size_t* out_len,
                                               uint8_t* out_cmd) {
    if (dm_session_id == 0u || !vec || !vec->begin || vec->end <= vec->begin ||
        !out_buf || !out_len || !out_cmd) {
        return 0;
    }
    size_t total = (size_t)(vec->end - vec->begin);
    /* Minimum OAF data frame: 4 (len+lenCrc) + 4 (hdr2+0x00+cmd) + 2 (payloadCrc) = 10 B. */
    if (total < 10u || total + 5u > out_cap) {
        return 0;
    }
    const uint8_t* buf = vec->begin;
    uint16_t frame_len = read_be16(buf);
    if (frame_len < 4u || total != (size_t)frame_len + 6u) {
        return 0;
    }
    if (oaf_crc16_arc(buf, 2u) != read_be16(buf + 2u)) {
        return 0;
    }
    const uint8_t* body = buf + 4u;
    uint16_t hdr16 = read_be16(body);
    uint16_t frag_bits = (uint16_t)(hdr16 & 0x0003u);
    if ((frag_bits != 0u && frag_bits != 1u) || (uint16_t)(hdr16 >> 2) != dm_session_id) {
        return 0;
    }
    if (body[2] != 0x00u) {
        return 0;
    }
    uint8_t cmd = body[3];
    if (cmd != 7u && cmd != 8u && cmd != 35u && cmd != 166u) {
        return 0;
    }
    if (oaf_crc16_arc(body, frame_len) != read_be16(buf + 4u + frame_len)) {
        return 0;
    }
    size_t proto_len = (size_t)frame_len - 4u;
    /* Guard against double-injection if payload already carries the 5-byte mChannel prefix. */
    if (proto_len >= 5u &&
        body[4] == 0x00u && body[5] == 0x00u && body[6] == 0x00u && body[7] == 0x00u &&
        (body[8] == 0x01u || body[8] == 0x02u)) {
        return 0;
    }
    uint16_t new_frame_len = (uint16_t)(frame_len + 5u);
    out_buf[0] = (uint8_t)((new_frame_len >> 8) & 0xffu);
    out_buf[1] = (uint8_t)(new_frame_len & 0xffu);
    uint16_t len_crc = oaf_crc16_arc(out_buf, 2u);
    out_buf[2] = (uint8_t)((len_crc >> 8) & 0xffu);
    out_buf[3] = (uint8_t)(len_crc & 0xffu);
    memcpy(out_buf + 4u, body, 4u);
    out_buf[8] = 0x00u;
    out_buf[9] = 0x00u;
    out_buf[10] = 0x00u;
    out_buf[11] = 0x00u;
    out_buf[12] = 0x01u; /* mDeviceSequence = 1 (primary phone) */
    if (proto_len > 0u) {
        memcpy(out_buf + 13u, body + 4u, proto_len);
    }
    uint16_t body_crc = oaf_crc16_arc(out_buf + 4u, new_frame_len);
    out_buf[4u + new_frame_len] = (uint8_t)((body_crc >> 8) & 0xffu);
    out_buf[5u + new_frame_len] = (uint8_t)(body_crc & 0xffu);
    *out_len = (size_t)new_frame_len + 6u;
    *out_cmd = cmd;
    return 1;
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
    uint8_t a319_dm_buf[544];
    gw_byte_vec_t a319_dm_vec;
    int fwd_handle = attr_handle;
    int swallow_bb15 = 0;
    int swallow_aa15 = 0;
    int handoff_to_aa15 = 0;
    int synth_tid = 0;
    int link_notify = -1;
    uint8_t opened_mask = 0u;
    uint32_t handoff_gen = 0u;
    int gwor_valid = 0;
    uint8_t gwor_chan = 0u;
    uint8_t gwor_cmd = 0u;
    size_t gwor_len = 0u;
    uint8_t gwor_buf[544];
    gw_bb15_rx_replay_t rx_replay;
    rx_replay.count = 0u;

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
                /* Once iOS switches to real 0000aa15, keep 0000bb15 CCCD/Capex/DM35 isolated
                 * so 0000bb15 never tears down HeyAccessory's live 0000aa15 AP OAF session.
                 * For non-pinned AP services (wear:schoolmode, wear:soundRecorder, wear:calendar,
                 * wear:familydevice, system:filetransfer, etc.), transparently bridge them into
                 * HeyAccessory and route their replies/data back over 0000bb15. */
                swallow_bb15 = 1;
                orig_send_rsp = g_orig_gatts_send_response;
                if (slot == BT_GATTS_CB_SLOT_REQ_WRITE_DESC &&
                    (mapped == g_aa15_handles[2] || mapped == g_aa15_handles[3]) &&
                    !is_prep && offset == 0 && value_vec != NULL) {
                    const gw_byte_vec_t* bv = (const gw_byte_vec_t*)value_vec;
                    if (bv->begin && bv->end > bv->begin) {
                        int any_nz = 0;
                        for (const uint8_t* p = bv->begin; p < bv->end; ++p) {
                            if (*p != 0u) {
                                any_nz = 1;
                                break;
                            }
                        }
                        if (!any_nz) {
                            /* Peer disabled 0000bb15 CCCD -> retire bridged 0000bb15 routes
                             * while keeping 0000aa15 untouched. */
                            gw_bb15_reset_runtime_locked(conn_id);
                        }
                    }
                } else if (!dm_task &&
                           slot == BT_GATTS_CB_SLOT_REQ_WRITE_CHAR &&
                           mapped == g_aa15_handles[4] &&
                           !is_prep && offset == 0 && value_vec != NULL) {
                    const gw_byte_vec_t* bv = (const gw_byte_vec_t*)value_vec;
                    size_t bv_len = (bv->begin && bv->end > bv->begin)
                                        ? (size_t)(bv->end - bv->begin)
                                        : 0u;
                    char br_prof[GW_BB15_BRIDGE_PROFILE_CAP];
                    uint16_t br_sess = 0u;
                    uint8_t br_mtype = 0u;
                    uint16_t br_watch_id = 0u, br_phone_id = 0u;
                    gw_bb15_post_rx_action_t act = gw_bb15_bridge_on_rx(
                        &g_bb15_bridge, conn_id, bv->begin, bv_len, gw_monotonic_ms_now(),
                        br_prof, &br_sess, &br_mtype, &br_watch_id, &br_phone_id, &rx_replay);
                    if (act == GW_BB15_POST_FORWARD_AA15) {
                        swallow_bb15 = 0;
                        if (need_rsp || is_prep) {
                            trans_record_bb15_locked(conn_id, trans_id, (uint16_t)attr_handle);
                        }
                        fwd_handle = (int)mapped;
                        if (br_sess == 1u && br_mtype != 0u) {
                            ALOGI("Bridging post-handoff 0000bb15 -> HeyAccessory (conn_id=%d, mtype=%u, prof='%s', len=%zu, replay=%u)",
                                  conn_id, (unsigned)br_mtype, br_prof, bv_len, (unsigned)rx_replay.count);
                        }
                    } else if (act == GW_BB15_POST_SC_REJECT) {
                        dm_task = maybe_prepare_bb15_sc_reject_locked(
                            conn_id, br_watch_id, br_phone_id, br_prof);
                    }
                }
            } else if (dm_task != NULL) {
                /* Swallow MCU-only DM_WORK_MODE(35) on 0000bb15 so it never leaks into
                 * A.319 HeyDeviceCompanion PeerDeviceInfoHandler (which also uses cmd=35). */
                conn_set_bb15_locked(conn_id, 1, 0);
                bda_set_bb15_locked(bda, 1);
                swallow_bb15 = 1;
                orig_send_rsp = g_orig_gatts_send_response;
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
                    attr_handle == (int)g_aa15_handles[3] ||
                    attr_handle == (int)g_aa15_handles[4])) {
            int is_sub = 0;
            int is_unsub = 0;
            if (slot == BT_GATTS_CB_SLOT_REQ_WRITE_DESC &&
                (attr_handle == (int)g_aa15_handles[2] ||
                 attr_handle == (int)g_aa15_handles[3]) &&
                !is_prep && offset == 0 && value_vec != NULL) {
                const gw_byte_vec_t* bv = (const gw_byte_vec_t*)value_vec;
                if (bv->begin && bv->end >= bv->begin + 1) {
                    int any_nz = 0;
                    for (const uint8_t* p = bv->begin; p < bv->end; ++p) {
                        if (*p != 0u) {
                            any_nz = 1;
                            break;
                        }
                    }
                    if (any_nz) {
                        is_sub = 1;
                    } else {
                        is_unsub = 1;
                    }
                }
            } else if (slot == BT_GATTS_CB_SLOT_REQ_WRITE_CHAR &&
                       attr_handle == (int)g_aa15_handles[4] &&
                       !is_prep && offset == 0 && value_vec != NULL) {
                const gw_byte_vec_t* bv = (const gw_byte_vec_t*)value_vec;
                size_t bv_len = (bv->begin && bv->end > bv->begin)
                                    ? (size_t)(bv->end - bv->begin)
                                    : 0u;
                if (bda) {
                    aa15_live_conn_set_locked(conn_id, 1, bda);
                }
                if (conn_handed_off_locked(conn_id)) {
                    gw_bb15_bridge_on_aa15_rx(&g_bb15_bridge, conn_id, bv->begin, bv_len,
                                              gw_monotonic_ms_now());
                }
                snoop_aa15_oaf_locked(conn_id, bv, "rx", &link_notify, &opened_mask);

                /* 1. Intercept MCU-owned wear:health/wear:health2 sync CIDs -> GWOR to dccservice_stub */
                if (bv_len >= 10u && g_aa15_health_session_id != 0u &&
                    g_aa15_health_conn_id == conn_id) {
                    uint8_t hcmd = 0u;
                    const uint8_t* hpl = NULL;
                    size_t hplen = 0u;
                    if (maybe_extract_oaf_unfrag_data_frame(bv->begin, bv_len,
                                                            g_aa15_health_session_id,
                                                            &hcmd, &hpl, &hplen) &&
                        is_mcu_health_sync_cid(hcmd) && hplen <= sizeof(gwor_buf)) {
                        gwor_valid = 1;
                        gwor_chan = GW_OAF_BRIDGE_CHAN_HEALTH;
                        gwor_cmd = hcmd;
                        gwor_len = hplen;
                        if (hplen > 0u && hpl) {
                            memcpy(gwor_buf, hpl, hplen);
                        }
                        swallow_aa15 = 1;
                        orig_send_rsp = g_orig_gatts_send_response;
                    }
                }

                /* 2. Intercept wear:devicemanager DM_WORK_MODE(35) and permission cmd 106->100 / 100 */
                if (!swallow_aa15 && bv_len >= 10u &&
                    g_aa15_dm_session_id != 0u && g_aa15_dm_conn_id == conn_id) {
                    uint8_t dm_cmd = 0u;
                    const uint8_t* dm_pl = NULL;
                    size_t dm_plen = 0u;
                    int has_dm = maybe_extract_oaf_unfrag_data_frame(
                        bv->begin, bv_len, g_aa15_dm_session_id, &dm_cmd, &dm_pl, &dm_plen);
                    int handled_dm = 0;
                    if (has_dm && dm_cmd == (uint8_t)GW_OAF_DM_CMD_WORK_MODE) {
                        gw_dm_work_mode_req_t wm_req;
                        if (parse_dm_work_mode_req(dm_pl, dm_plen, &wm_req)) {
                            if (g_dm_wm_active_workers < GW_MAX_DM_WM_WORKERS && dm_task == NULL) {
                                gw_dm_reply_task_t* aa_task =
                                    (gw_dm_reply_task_t*)calloc(1u, sizeof(*aa_task));
                                if (aa_task != NULL) {
                                    size_t rlen = build_watch_dm_reply(
                                        aa_task->frame, g_aa15_dm_session_id, &wm_req, g_dm_wm_resp_seq + 1u);
                                    if (rlen > 0u) {
                                        g_dm_wm_resp_seq++;
                                        aa_task->conn_id = conn_id;
                                        aa_task->is_aa15 = 1;
                                        aa_task->delay_ms = 20;
                                        aa_task->req_f2 = wm_req.req_f2;
                                        aa_task->resp_seq = g_dm_wm_resp_seq;
                                        aa_task->session_id = g_aa15_dm_session_id;
                                        aa_task->frame_len = rlen;
                                        snprintf(aa_task->tag, sizeof(aa_task->tag),
                                                 "AA15 DM_WORK_MODE(35) sess=%u seq=%u",
                                                 (unsigned)aa_task->session_id,
                                                 (unsigned)aa_task->resp_seq);
                                        g_dm_wm_active_workers++;
                                        dm_task = aa_task;
                                        swallow_aa15 = 1;
                                        orig_send_rsp = g_orig_gatts_send_response;
                                        handled_dm = 1;
                                    } else {
                                        free(aa_task);
                                    }
                                }
                            } else {
                                ALOGW("AA15 DM_WORK_MODE(35) worker busy (%d); dropping reply",
                                      g_dm_wm_active_workers);
                                swallow_aa15 = 1;
                                orig_send_rsp = g_orig_gatts_send_response;
                                handled_dm = 1;
                            }
                        }
                    }
                    if (!handled_dm) {
                        size_t perm_len = 0u;
                        const uint8_t* perm_pl = NULL;
                        size_t perm_plen = 0u;
                        if (maybe_rewrite_dm_perm_106_to_100(bv->begin, bv_len,
                                                             g_aa15_dm_session_id,
                                                             a319_dm_buf, sizeof(a319_dm_buf),
                                                             &perm_len, &perm_pl, &perm_plen)) {
                            a319_dm_vec.begin = a319_dm_buf;
                            a319_dm_vec.end = a319_dm_buf + perm_len;
                            a319_dm_vec.end_cap = a319_dm_buf + perm_len;
                            fwd_value_vec = &a319_dm_vec;
                            if (perm_plen > 0u && perm_plen <= sizeof(gwor_buf) && perm_pl) {
                                gwor_valid = 1;
                                gwor_chan = GW_OAF_BRIDGE_CHAN_DM;
                                gwor_cmd = (uint8_t)GW_OAF_DM_CMD_PERM_NOTIFY_MCU;
                                gwor_len = perm_plen;
                                memcpy(gwor_buf, perm_pl, perm_plen);
                            }
                            handled_dm = 1;
                            ALOGI("Rewrote 0000aa15 wear:devicemanager perm cmd 106 -> 100 (conn_id=%d, sess=%u, pb=%zu B)",
                                  conn_id, (unsigned)g_aa15_dm_session_id, perm_plen);
                        } else if (has_dm && dm_cmd == (uint8_t)GW_OAF_DM_CMD_PERM_NOTIFY_AP &&
                                   dm_plen > 0u && dm_plen <= sizeof(gwor_buf) && dm_pl) {
                            gwor_valid = 1;
                            gwor_chan = GW_OAF_BRIDGE_CHAN_DM;
                            gwor_cmd = (uint8_t)GW_OAF_DM_CMD_PERM_NOTIFY_AP;
                            gwor_len = dm_plen;
                            memcpy(gwor_buf, dm_pl, dm_plen);
                        }
                    }
                    if (!handled_dm && is_coloros17_multilink_dm()) {
                        size_t inj_len = 0u;
                        uint8_t inj_cmd = 0u;
                        if (maybe_inject_a319_dm_channel_prefix(bv,
                                                                g_aa15_dm_session_id,
                                                                a319_dm_buf, sizeof(a319_dm_buf),
                                                                &inj_len, &inj_cmd)) {
                            a319_dm_vec.begin = a319_dm_buf;
                            a319_dm_vec.end = a319_dm_buf + inj_len;
                            a319_dm_vec.end_cap = a319_dm_buf + inj_len;
                            fwd_value_vec = &a319_dm_vec;
                            ALOGI("Injected A.319 5B mChannel prefix on 0000aa15 wear:devicemanager cmd=%u (conn_id=%d, sess=%u, %zu B)",
                                  (unsigned)inj_cmd, conn_id, (unsigned)g_aa15_dm_session_id, inj_len);
                        }
                    }
                }
            }
            if (is_sub || is_unsub) {
                if (is_sub && bda) {
                    aa15_live_conn_set_locked(conn_id, 1, bda);
                }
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
                if (g_aa15_oobe_conn_id == conn_id) {
                    g_aa15_oobe_session_id = 0;
                    g_aa15_oobe_conn_id = -1;
                }
                if (is_unsub && g_aa15_ancs_conn_id == conn_id) {
                    g_aa15_ancs_conn_id = -1;
                    g_aa15_ancs_has_ble = 0;
                    memset(g_aa15_ancs_ble_bda, 0, sizeof(g_aa15_ancs_ble_bda));
                    if (!g_rfcomm_ancs_active) {
                        link_notify = 0;
                    }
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
                    gw_bb15_reset_runtime_locked(conn_id);
                }
            }
        }
    }
    pthread_mutex_unlock(&g_shim_lock);

    if (link_notify >= 0) {
        notify_dcc_oaf_link_state(link_notify, 0);
    }
    if (opened_mask != 0u) {
        spawn_oaf_channel_open_worker(opened_mask);
    }
    if (gwor_valid) {
        if (send_oaf_inbound_to_dcc(gwor_chan, gwor_cmd, gwor_len > 0u ? gwor_buf : NULL, gwor_len) != 0) {
            ALOGE("BLE->DCC GWOR delivery failed (conn_id=%d, ch=%u, cmd=%u, len=%zu, swallowed=%d)",
                  conn_id, (unsigned)gwor_chan, (unsigned)gwor_cmd, gwor_len, swallow_aa15);
        }
    }

    if (swallow_bb15 || swallow_aa15) {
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
        ALOGI("%s (conn_id=%d, hdl=%d, need_rsp=%d, dm35=%d, len=%zu, hex=%s)",
              swallow_bb15 ? "Isolated post-handoff 0000bb15 write"
                           : "Intercepted 0000aa15 MCU write",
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
                                                      st_frame, st_len, tag, 0u) == 0) {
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
                                                      capex_len, "CapexUninstall(dm)", 0u) == 0) {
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
            if (!disc_seen) {
                g_aa15_handoff_grace_conn_id = conn_id;
                g_aa15_handoff_grace_until_ms = gw_monotonic_ms_now() + 2500LL;
            } else {
                g_aa15_handoff_grace_conn_id = -1;
                g_aa15_handoff_grace_until_ms = 0;
            }
            pthread_mutex_unlock(&g_shim_lock);
            ALOGI("Seamless 0000bb15->0000aa15 handoff ready (conn_id=%d, disc_seen=%d, waited=%dms, bb15_cleanup=%d) -> forwarding real 0000aa15 subscribe",
                  conn_id, disc_seen, waited_ms, sent_cleanup);
        }

        if (orig_cb) {
            size_t replay_off = 0u;
            for (uint8_t ri = 0u; ri < rx_replay.count; ++ri) {
                uint8_t* frame = rx_replay.frames + replay_off;
                gw_byte_vec_t rvec = { frame, frame + rx_replay.lens[ri], frame + rx_replay.lens[ri] };
                replay_off += rx_replay.lens[ri];
                orig_cb(conn_id, 0, bda, fwd_handle, 0, 0, 0, &rvec);
            }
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

static void gw_pump_tx_outbox(int conn_id);

static void shim_gatts_indication_sent_cb(int conn_id, int status) {
    bt_gatts_indication_sent_cb_fn orig_cb = NULL;
    int swallow = 0;
    int need_pump = 0;
    int emit_async_abort_err = 0;
    int async_abort_status = status != 0 ? status : 1;
    unsigned deferred_local_credits = 0u;

    pthread_mutex_lock(&g_shim_lock);
    if (g_orig_gatts_cb_valid) {
        orig_cb = (bt_gatts_indication_sent_cb_fn)(uintptr_t)
            g_orig_gatts_cb[BT_GATTS_CB_SLOT_INDICATION_SENT];
    }
    gw_gatts_ind_q_entry_t entry;
    int popped = gatts_ind_q_pop_entry_conn_locked(conn_id, &entry);
    if (popped) {
        gw_tx_outbox_t* ob = gw_tx_outbox_find_locked(conn_id);
        if (entry.is_synth) {
            swallow = 1;
            if (entry.is_synth >= 2 && entry.is_synth == g_reject_wait_ticket) {
                g_reject_receipt = status == 0 ? 0 : 1;
                pthread_cond_signal(&g_reject_cv);
            }
        }
        if (entry.settle.valid) {
            int chain_failed = (ob && entry.settle.frag_chain_id != 0u &&
                                ob->failed_frag_chain_id == entry.settle.frag_chain_id);
            if (status == 0 && !chain_failed && conn_handed_off_locked(conn_id)) {
                gw_bb15_bridge_commit_tx_settle(&g_bb15_bridge, &entry.settle,
                                                gw_monotonic_ms_now());
            } else if (status != 0) {
                if (entry.settle.had_frag_update) {
                    gw_bb15_s1_frag_t* tf = gw_bb15_br_find_frag(g_bb15_bridge.tx_frags, conn_id);
                    if (tf) memset(tf, 0, sizeof(*tf));
                    if (entry.settle.frag_chain_id != 0u) {
                        if (!ob) ob = gw_tx_outbox_ensure_locked(conn_id);
                        if (ob) ob->failed_frag_chain_id = entry.settle.frag_chain_id;
                    }
                }
            }
            gw_tx_settle_unpin_locked(&entry.settle);
        }
        if (entry.outbox_piece && ob) {
            ob->in_flight = 0;
            if (status != 0 && swallow) {
                ob->last_piece_failed = status;
                if (ob->pumping || ob->sync_caller_active) {
                    ob->sync_failed = 1;
                } else {
                    for (unsigned k = 0; k < ob->count; ++k) {
                        unsigned idx = (ob->head + k) % GW_TX_OUTBOX_MAX_PIECES;
                        gw_tx_settle_unpin_locked(&ob->pieces[idx].settle);
                    }
                    ob->head = 0u;
                    ob->count = 0u;
                    ob->byte_used = 0u;
                    ob->has_route_plan = 0;
                    gw_bb15_s1_frag_t* tf = gw_bb15_br_find_frag(g_bb15_bridge.tx_frags, conn_id);
                    if (tf) memset(tf, 0, sizeof(*tf));
                    emit_async_abort_err = 1;
                }
            } else if (ob->count > 0u && !ob->pumping) {
                need_pump = 1;
            }
        }
        if (!need_pump && !gatts_ind_q_has_conn_locked(conn_id)) {
            gw_tx_outbox_t* ob2 = gw_tx_outbox_find_locked(conn_id);
            if (ob2 && ob2->count == 0u && !ob2->in_flight && ob2->pending_local_credits > 0u) {
                deferred_local_credits = ob2->pending_local_credits;
                ob2->pending_local_credits = 0u;
            }
        }
    }
    pthread_mutex_unlock(&g_shim_lock);

    if (need_pump) {
        gw_pump_tx_outbox(conn_id);
    }
    if (emit_async_abort_err && orig_cb) {
        orig_cb(conn_id, async_abort_status);
        return;
    }
    if (swallow) {
        if (!popped || entry.is_synth >= 1) {
            ALOGI("Synthetic OAF indication_sent_cb swallowed (conn_id=%d, status=%d)",
                  conn_id, status);
        }
    } else if (orig_cb) {
        orig_cb(conn_id, status);
    }
    if (orig_cb && deferred_local_credits > 0u) {
        for (unsigned c = 0; c < deferred_local_credits; ++c) {
            orig_cb(conn_id, 0);
        }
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
    int old_adv_id = -1;
    void* adv_iface = NULL;

    pthread_mutex_lock(&g_shim_lock);
    orig_cleanup = g_orig_gatt_cleanup;
    old_adv_id = g_a319_adv_id;
    adv_iface = g_ble_advertiser;
    g_a319_adv_id = -1;
    g_a319_adv_active_gen = 0u;
    g_a319_adv_active_low_power = 0;
    g_a319_adv_in_flight = 0;
    g_a319_adv_in_flight_gen = 0u;
    g_a319_adv_in_flight_since_ms = 0;
    g_a319_adv_gen++;
    pthread_mutex_unlock(&g_shim_lock);

    if (old_adv_id >= 0) {
        a319_bb15_adv_unregister_now(adv_iface, old_adv_id, "gatt_cleanup");
    }
    if (orig_cleanup) {
        orig_cleanup();
    }

    pthread_mutex_lock(&g_shim_lock);
    if (g_aa15_ancs_conn_id >= 0 && !g_rfcomm_ancs_active) {
        notify_ancs_off = 1;
    }
    reset_bb15_shadow_locked();
    g_orig_gatts_cb_valid = 0;
    memset(g_orig_gatts_cb, 0, sizeof(g_orig_gatts_cb));
    pthread_mutex_unlock(&g_shim_lock);

    if (notify_ancs_off) {
        notify_dcc_oaf_link_state(0, 0);
    }
}

static int shim_gatts_unregister_server(int server_if) {
    bt_gatts_unregister_server_fn orig_fn = NULL;
    int notify_ancs_off = 0;
    int old_adv_id = -1;
    void* adv_iface = NULL;

    pthread_mutex_lock(&g_shim_lock);
    orig_fn = g_orig_gatts_unregister_server;
    if (server_if == g_aa15_server_if) {
        old_adv_id = g_a319_adv_id;
        adv_iface = g_ble_advertiser;
        if (g_aa15_ancs_conn_id >= 0 && !g_rfcomm_ancs_active) {
            notify_ancs_off = 1;
        }
        reset_bb15_shadow_locked();
    }
    pthread_mutex_unlock(&g_shim_lock);

    if (old_adv_id >= 0) {
        a319_bb15_adv_unregister_now(adv_iface, old_adv_id, "unregister_server");
    }
    if (notify_ancs_off) {
        notify_dcc_oaf_link_state(0, 0);
    }
    if (!orig_fn) {
        return 1;
    }
    return orig_fn(server_if);
}

static int shim_gatts_disconnect(int server_if, const void* bda, int conn_id) {
    bt_gatts_disconnect_fn orig_fn = NULL;
    int swallow = 0;
    int swallow_grace = 0;

    pthread_mutex_lock(&g_shim_lock);
    orig_fn = g_orig_gatts_disconnect;
    if (g_aa15_handoff_in_progress &&
        server_if == g_aa15_server_if &&
        conn_id == g_aa15_handoff_conn_id) {
        g_aa15_handoff_disc_seen = 1;
        swallow = 1;
    } else if (server_if == g_aa15_server_if &&
               conn_id == g_aa15_handoff_grace_conn_id &&
               g_aa15_handoff_grace_until_ms > 0) {
        if (gw_monotonic_ms_now() <= g_aa15_handoff_grace_until_ms) {
            swallow_grace = 1;
        }
        g_aa15_handoff_grace_conn_id = -1;
        g_aa15_handoff_grace_until_ms = 0;
    }
    pthread_mutex_unlock(&g_shim_lock);

    if (swallow || swallow_grace) {
        ALOGI("Swallowed %s HeyAccessory serverDisconnect during 0000bb15->0000aa15 handoff (server_if=%d, conn_id=%d)",
              swallow_grace ? "delayed" : "in-flight", server_if, conn_id);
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
    int old_adv_id = -1;
    void* adv_iface = NULL;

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
        old_adv_id = g_a319_adv_id;
        adv_iface = g_ble_advertiser;
        g_a319_adv_id = -1;
        g_a319_adv_active_gen = 0u;
        g_a319_adv_active_low_power = 0;
        g_a319_adv_in_flight = 0;
        g_a319_adv_in_flight_gen = 0u;
        g_a319_adv_in_flight_since_ms = 0;
        g_a319_adv_gen++;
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
        g_aa15_handoff_grace_conn_id = -1;
        g_aa15_handoff_grace_until_ms = 0;
        g_dm_session_id = 0;
        g_dm_session_conn_id = -1;
        g_dm_wm_resp_seq = 0;
        g_aa15_dm_session_id = 0;
        g_aa15_dm_conn_id = -1;
        g_aa15_health_session_id = 0;
        g_aa15_health_conn_id = -1;
        g_aa15_sports_session_id = 0;
        g_aa15_sports_conn_id = -1;
        g_aa15_oobe_session_id = 0;
        g_aa15_oobe_conn_id = -1;
        if (g_aa15_ancs_conn_id >= 0) {
            g_aa15_ancs_conn_id = -1;
            g_aa15_ancs_has_ble = 0;
            memset(g_aa15_ancs_ble_bda, 0, sizeof(g_aa15_ancs_ble_bda));
            if (!g_rfcomm_ancs_active) {
                notify_ancs_off = 1;
            }
        }
        clear_bb15_oaf_state_locked(-1);
        g_bb15_conn_gen++;
        gatts_ind_q_clear_locked();
        if (!g_rfcomm_ancs_active) {
            gw_oaf_pending_q_clear(&g_oaf_pending_q);
            g_oaf_pending_open_mask = 0u;
        }
    }
    pthread_mutex_unlock(&g_shim_lock);

    if (old_adv_id >= 0) {
        a319_bb15_adv_unregister_now(adv_iface, old_adv_id, "delete_service");
    }
    if (notify_ancs_off) {
        notify_dcc_oaf_link_state(0, 0);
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

/* The caller holds the vendor submission mutex. Recheck the incarnation and
 * handle for EVERY replayed physical frame, including the deciding frame. */
static int gw_tx_route_live_locked(const gw_bb15_tx_plan_t* p, int server, int handle) {
    if (!g_bb15_shadow_ready || !conn_handed_off_locked(p->conn_id) ||
        g_aa15_server_if != server || !p->conn_epoch ||
        gw_bb15_br_get_conn_epoch(&g_bb15_bridge,p->conn_id) != p->conn_epoch ||
        handle != (p->route_to_bb15 ? g_bb15_handles[1] : g_aa15_handles[1])) return 0;
    if (p->route_to_bb15) {
        if (p->profile_idx < 0 || p->profile_idx >= (int)GW_BB15_BRIDGE_MAX_PROFILES) return 0;
        const gw_bb15_bridged_profile_t* e = &g_bb15_bridge.profiles[p->profile_idx];
        if (!e->state || e->data_only || e->slot_gen != p->profile_slot_gen || e->conn_id != p->conn_id) return 0;
    }
    return 1;
}

static int gw_tx_outbox_enqueue_locked(gw_tx_outbox_t* ob, int server_if, int handle, int confirm,
                                       const uint8_t* data, size_t len, int swallow_cb,
                                       const gw_bb15_tx_settle_t* settle) {
    if (!ob || ob->count >= GW_TX_OUTBOX_MAX_PIECES || len > 0xffffu) return 0;
    if (ob->count == 0u) {
        ob->head = 0u;
        ob->byte_used = 0u;
    }
    if ((size_t)ob->byte_used + len > sizeof(ob->bytes)) return 0;
    unsigned idx = (ob->head + ob->count) % GW_TX_OUTBOX_MAX_PIECES;
    gw_tx_outbox_piece_t* p = &ob->pieces[idx];
    memset(p, 0, sizeof(*p));
    p->off = (uint16_t)ob->byte_used;
    p->len = (uint16_t)len;
    p->server_if = server_if;
    p->handle = handle;
    p->confirm = confirm;
    p->swallow_cb = swallow_cb;
    if (settle) p->settle = *settle;
    if (len > 0u) memcpy(ob->bytes + ob->byte_used, data, len);
    ob->byte_used += (uint32_t)len;
    ob->count++;
    return 1;
}

static void gw_tx_outbox_abort_remaining_locked(gw_tx_outbox_t* ob, int* out_emit_async_err) {
    if (!ob) return;
    for (unsigned k = 0; k < ob->count; ++k) {
        unsigned idx = (ob->head + k) % GW_TX_OUTBOX_MAX_PIECES;
        gw_tx_settle_unpin_locked(&ob->pieces[idx].settle);
    }
    ob->head = 0u;
    ob->count = 0u;
    ob->byte_used = 0u;
    ob->in_flight = 0;
    ob->has_route_plan = 0;
    gw_bb15_s1_frag_t* tf = gw_bb15_br_find_frag(g_bb15_bridge.tx_frags, ob->conn_id);
    if (tf) memset(tf, 0, sizeof(*tf));
    if (ob->sync_caller_active) {
        ob->sync_failed = 1;
    } else if (out_emit_async_err) {
        *out_emit_async_err = 1;
    }
}

/* Non-blocking per-connection outbox trampoline: submits one piece at a time so
 * strict single-slot vendor transports, synchronous callbacks, same-thread post-return
 * callbacks, and multi-threaded async callbacks all advance without holding any global
 * lock across air completions. */
static void gw_pump_tx_outbox(int conn_id) {
    cpp_operator_new_fn make = (cpp_operator_new_fn)dlsym(RTLD_DEFAULT, "_Znwj");
    cpp_operator_delete_fn drop = (cpp_operator_delete_fn)dlsym(RTLD_DEFAULT, "_ZdlPv");
    int emit_async_err = 0;
    bt_gatts_indication_sent_cb_fn orig_cb = NULL;

    pthread_mutex_lock(&g_shim_lock);
    void* backend = g_aosp_handle;
    gw_tx_outbox_t* ob = gw_tx_outbox_find_locked(conn_id);
    if (!ob || ob->pumping || ob->in_flight || ob->count == 0u) {
        pthread_mutex_unlock(&g_shim_lock);
        return;
    }
    ob->pumping = 1;
    pthread_mutex_unlock(&g_shim_lock);

    if (!make && backend) make = (cpp_operator_new_fn)dlsym(backend, "_Znwj");
    if (!drop && backend) drop = (cpp_operator_delete_fn)dlsym(backend, "_ZdlPv");

    for (;;) {
        pthread_mutex_lock(&g_gatts_ind_call_lock);
        pthread_mutex_lock(&g_shim_lock);
        ob = gw_tx_outbox_find_locked(conn_id);
        if (!ob || ob->in_flight || ob->count == 0u) {
            if (ob) ob->pumping = 0;
            pthread_mutex_unlock(&g_shim_lock);
            pthread_mutex_unlock(&g_gatts_ind_call_lock);
            break;
        }
        if (g_orig_gatts_cb_valid) {
            orig_cb = (bt_gatts_indication_sent_cb_fn)(uintptr_t)
                g_orig_gatts_cb[BT_GATTS_CB_SLOT_INDICATION_SENT];
        }
        if (ob->last_piece_failed) {
            ob->last_piece_failed = 0;
            gw_tx_outbox_abort_remaining_locked(ob, &emit_async_err);
            ob->pumping = 0;
            pthread_mutex_unlock(&g_shim_lock);
            pthread_mutex_unlock(&g_gatts_ind_call_lock);
            break;
        }
        bt_gatts_send_indication_fn send = g_orig_gatts_send_indication;
        gw_tx_outbox_piece_t piece = ob->pieces[ob->head];
        int route_ok = (!ob->has_route_plan ||
                        gw_tx_route_live_locked(&ob->route_plan, piece.server_if, piece.handle));
        if (!send || !make || !drop || !route_ok) {
            gw_tx_outbox_abort_remaining_locked(ob, &emit_async_err);
            ob->pumping = 0;
            pthread_mutex_unlock(&g_shim_lock);
            pthread_mutex_unlock(&g_gatts_ind_call_lock);
            break;
        }
        uint8_t* bytes = (uint8_t*)make(piece.len ? piece.len : 1u);
        if (!bytes) {
            gw_tx_outbox_abort_remaining_locked(ob, &emit_async_err);
            ob->pumping = 0;
            pthread_mutex_unlock(&g_shim_lock);
            pthread_mutex_unlock(&g_gatts_ind_call_lock);
            break;
        }
        if (piece.len > 0u) memcpy(bytes, ob->bytes + piece.off, piece.len);
        uint32_t seq = gatts_ind_q_push_ex_locked(conn_id, piece.swallow_cb ? 1 : 0, 1,
                                                  piece.settle.valid ? &piece.settle : NULL);
        if (!seq) {
            drop(bytes);
            gw_tx_outbox_abort_remaining_locked(ob, &emit_async_err);
            ob->pumping = 0;
            pthread_mutex_unlock(&g_shim_lock);
            pthread_mutex_unlock(&g_gatts_ind_call_lock);
            break;
        }
        ob->head = (ob->head + 1u) % GW_TX_OUTBOX_MAX_PIECES;
        ob->count--;
        if (ob->count == 0u) {
            ob->head = 0u;
            ob->byte_used = 0u;
        }
        ob->in_flight = 1;
        ob->last_piece_failed = 0;
        pthread_mutex_unlock(&g_shim_lock);

        gw_byte_vec_t vec = {bytes, bytes + piece.len, bytes + piece.len};
        int rc = send(piece.server_if, piece.handle, conn_id, piece.confirm, &vec);
        if (vec.begin) drop(vec.begin);
        pthread_mutex_unlock(&g_gatts_ind_call_lock);

        pthread_mutex_lock(&g_shim_lock);
        ob = gw_tx_outbox_find_locked(conn_id);
        if (rc != 0) {
            gw_gatts_ind_q_entry_t removed;
            if (gatts_ind_q_remove_seq_locked(seq, &removed)) {
                gw_tx_settle_unpin_locked(&removed.settle);
            }
            if (ob) {
                ob->in_flight = 0;
                gw_tx_outbox_abort_remaining_locked(ob, &emit_async_err);
                ob->pumping = 0;
            }
            pthread_mutex_unlock(&g_shim_lock);
            break;
        }
        if (!ob) {
            pthread_mutex_unlock(&g_shim_lock);
            break;
        }
        if (ob->last_piece_failed) {
            ob->last_piece_failed = 0;
            gw_tx_outbox_abort_remaining_locked(ob, &emit_async_err);
            ob->pumping = 0;
            pthread_mutex_unlock(&g_shim_lock);
            break;
        }
        if (ob->in_flight || ob->count == 0u) {
            if (ob->count == 0u && !ob->in_flight) {
                ob->has_route_plan = 0;
            }
            ob->pumping = 0;
            pthread_mutex_unlock(&g_shim_lock);
            break;
        }
        pthread_mutex_unlock(&g_shim_lock);
    }

    if (emit_async_err && orig_cb) {
        orig_cb(conn_id, 1);
    }
}

static int shim_gatts_send_indication(int server_if, int attribute_handle, int conn_id,
                                      int confirm, void* value_vec) {
    bt_gatts_send_indication_fn orig_fn = NULL;
    int fwd_handle = attribute_handle;
    int tracked = 0;
    uint32_t queued_seq = 0u;
    gw_bb15_rx_replay_t replay = {0};
    int link_notify = -1;
    uint8_t opened_mask = 0u;
    int has_tx_plan = 0;
    gw_bb15_tx_plan_t tx_plan;
    gw_bb15_tx_settle_t settle;
    memset(&settle, 0, sizeof(settle));
    gw_bb15_s1_frag_t saved_tf;
    int had_saved_tf = 0;
    int did_frag_update = 0;
    int use_outbox = 0;

    pthread_mutex_lock(&g_gatts_ind_call_lock);
    pthread_mutex_lock(&g_shim_lock);
    orig_fn = g_orig_gatts_send_indication;
    const gw_byte_vec_t* bv_top = (const gw_byte_vec_t*)value_vec;
    size_t bv_top_len = (bv_top && bv_top->begin && bv_top->end > bv_top->begin)
                            ? (size_t)(bv_top->end - bv_top->begin)
                            : 0u;

    if (server_if == g_aa15_server_if &&
        attribute_handle > 0 && attribute_handle <= 0xffff) {
        if (g_bb15_shadow_ready && conn_uses_bb15_locked(conn_id)) {
            uint16_t mapped = map_aa_to_bb_locked((uint16_t)attribute_handle);
            if (mapped != 0u) {
                if (attribute_handle == (int)g_aa15_handles[1] && value_vec != NULL) {
                    snoop_bb15_outgoing_oaf_locked(conn_id, bv_top);
                }
                fwd_handle = (int)mapped;
                tracked = 1;
            }
        } else if (g_aa15_handles[1] != 0u && attribute_handle == (int)g_aa15_handles[1]) {
            int routed_bb15 = 0;
            if (g_bb15_shadow_ready && g_bb15_handles[1] != 0u &&
                conn_handed_off_locked(conn_id) && value_vec != NULL) {
                gw_bb15_bridge_prepare_tx(&g_bb15_bridge, conn_id, bv_top->begin, bv_top_len,
                                          gw_monotonic_ms_now(), &tx_plan);
                has_tx_plan = 1;
                gw_bb15_s1_frag_t* tf = gw_bb15_br_find_frag(g_bb15_bridge.tx_frags, conn_id);
                if (tx_plan.hold_tx) {
                    bt_gatts_indication_sent_cb_fn credit = g_orig_gatts_cb_valid ?
                        (bt_gatts_indication_sent_cb_fn)(uintptr_t)g_orig_gatts_cb[BT_GATTS_CB_SLOT_INDICATION_SENT] : NULL;
                    gw_tx_outbox_t* ob_cur = gw_tx_outbox_find_locked(conn_id);
                    int busy_conn = gatts_ind_q_has_conn_locked(conn_id) ||
                                    (ob_cur && (ob_cur->in_flight || ob_cur->count > 0u));
                    if (!confirm && orig_fn && credit &&
                        gw_bb15_stage_prefix(&g_bb15_bridge, &tx_plan, bv_top->begin, bv_top_len)) {
                        if (busy_conn) {
                            gw_tx_outbox_t* ob_def = gw_tx_outbox_ensure_locked(conn_id);
                            if (!ob_def) {
                                gw_bb15_s1_frag_t* f_cl = gw_bb15_br_find_frag(g_bb15_bridge.tx_frags, conn_id);
                                if (f_cl) memset(f_cl, 0, sizeof(*f_cl));
                                pthread_mutex_unlock(&g_shim_lock);
                                pthread_mutex_unlock(&g_gatts_ind_call_lock);
                                return 1;
                            }
                            ob_def->pending_local_credits++;
                            pthread_mutex_unlock(&g_shim_lock);
                            pthread_mutex_unlock(&g_gatts_ind_call_lock);
                            return 0;
                        }
                        pthread_mutex_unlock(&g_shim_lock);
                        pthread_mutex_unlock(&g_gatts_ind_call_lock);
                        credit(conn_id, 0);
                        return 0;
                    }
                    tx_plan.drop_tx = 1;
                }
                if (tx_plan.replay_held && !tx_plan.drop_tx) {
                    if (!tf || !tf->held_count || confirm) tx_plan.drop_tx = 1;
                    else {
                        replay.count = tf->held_count;
                        memcpy(replay.lens, tf->held_lens, replay.count * sizeof(replay.lens[0]));
                        memcpy(replay.frames, tf->held_frames, tf->held_bytes);
                    }
                }
                if (tf && (tx_plan.restart_tx || tx_plan.replay_held)) memset(tf, 0, sizeof(*tf));
                if (tx_plan.drop_tx) {
                    gw_bb15_s1_frag_t* f = gw_bb15_br_find_frag(g_bb15_bridge.tx_frags, conn_id);
                    if (f) memset(f, 0, sizeof(*f));
                    pthread_mutex_unlock(&g_shim_lock);
                    pthread_mutex_unlock(&g_gatts_ind_call_lock);
                    return 1;
                }
                if (tx_plan.route_to_bb15) {
                    fwd_handle = (int)g_bb15_handles[1];
                    routed_bb15 = 1;
                    if (tx_plan.sess_id == 1u && tx_plan.msg_type != 0u) {
                        ALOGI("Routing HeyAccessory -> 0000bb15 reply (conn_id=%d, mtype=%u, prof='%s', len=%zu)",
                              conn_id, (unsigned)tx_plan.msg_type, tx_plan.profile, bv_top_len);
                    }
                }
            }
            if (!routed_bb15 && value_vec != NULL) {
                snoop_aa15_oaf_locked(conn_id, bv_top, "tx", &link_notify, &opened_mask);
            }
            tracked = 1;
        } else if (g_bb15_shadow_ready && conn_handed_off_locked(conn_id)) {
            tracked = 1;
        }
    }

    if (has_tx_plan) {
        gw_tx_outbox_t* ob_chain = gw_tx_outbox_ensure_locked(conn_id);
        uint32_t chain_id = 0u;
        if (tx_plan.update_tx_frag) {
            if (tx_plan.tx_frag_start || !ob_chain || ob_chain->active_frag_chain_id == 0u) {
                chain_id = ++g_tx_frag_chain_seq;
                if (chain_id == 0u) chain_id = ++g_tx_frag_chain_seq;
                if (ob_chain) ob_chain->active_frag_chain_id = chain_id;
            } else {
                chain_id = ob_chain->active_frag_chain_id;
            }
            if (tx_plan.tx_frag_finish && ob_chain) {
                ob_chain->active_frag_chain_id = 0u;
            }
            gw_bb15_s1_frag_t* cur_tf = gw_bb15_br_find_frag(g_bb15_bridge.tx_frags, conn_id);
            if (cur_tf) {
                saved_tf = *cur_tf;
                had_saved_tf = 1;
            }
            gw_bb15_bridge_commit_tx_frag(&g_bb15_bridge, &tx_plan);
            did_frag_update = 1;
        }
        gw_bb15_pin_tx(&g_bb15_bridge, &tx_plan, 1);
        gw_bb15_make_tx_settle(&tx_plan, chain_id, 1, &settle);
    }

    gw_tx_outbox_t* ob_existing = gw_tx_outbox_find_locked(conn_id);
    if (replay.count > 0u || (!confirm && tracked && ob_existing &&
                              (ob_existing->in_flight || ob_existing->count > 0u))) {
        use_outbox = 1;
    }

    if (use_outbox) {
        gw_tx_outbox_t* ob = gw_tx_outbox_ensure_locked(conn_id);
        int enq_ok = (ob != NULL && orig_fn != NULL);
        if (enq_ok && replay.count > 0u) {
            ob->route_plan = tx_plan;
            ob->has_route_plan = 1;
            for (size_t i = 0, off = 0; enq_ok && i < replay.count; ++i) {
                enq_ok = gw_tx_outbox_enqueue_locked(ob, server_if, fwd_handle, 0,
                                                     replay.frames + off, replay.lens[i], 1, NULL);
                off += replay.lens[i];
            }
        }
        if (enq_ok) {
            enq_ok = gw_tx_outbox_enqueue_locked(ob, server_if, fwd_handle, confirm,
                                                 bv_top ? bv_top->begin : NULL, bv_top_len,
                                                 0, has_tx_plan ? &settle : NULL);
        }
        if (!enq_ok) {
            if (did_frag_update) {
                gw_bb15_s1_frag_t* cur_tf = gw_bb15_br_find_frag(g_bb15_bridge.tx_frags, conn_id);
                if (had_saved_tf && cur_tf) *cur_tf = saved_tf;
                else if (cur_tf) memset(cur_tf, 0, sizeof(*cur_tf));
            }
            if (ob) gw_tx_outbox_abort_remaining_locked(ob, NULL);
            else gw_tx_settle_unpin_locked(&settle);
            pthread_mutex_unlock(&g_shim_lock);
            pthread_mutex_unlock(&g_gatts_ind_call_lock);
            return 1;
        }
        ob->sync_caller_active = 1;
        ob->sync_failed = 0;
        pthread_mutex_unlock(&g_shim_lock);
        pthread_mutex_unlock(&g_gatts_ind_call_lock);

        gw_pump_tx_outbox(conn_id);

        pthread_mutex_lock(&g_shim_lock);
        ob = gw_tx_outbox_find_locked(conn_id);
        int failed_sync = (!ob || ob->sync_failed);
        if (ob) {
            ob->sync_caller_active = 0;
            ob->sync_failed = 0;
        }
        pthread_mutex_unlock(&g_shim_lock);

        if (!failed_sync) {
            if (link_notify >= 0) notify_dcc_oaf_link_state(link_notify, 0);
            if (opened_mask != 0u) spawn_oaf_channel_open_worker(opened_mask);
        }
        return failed_sync ? 1 : 0;
    }

    if (tracked) {
        queued_seq = gatts_ind_q_push_ex_locked(conn_id, 0, 0, has_tx_plan ? &settle : NULL);
    }
    pthread_mutex_unlock(&g_shim_lock);

    int rc = (orig_fn && (!tracked || queued_seq != 0u))
                 ? orig_fn(server_if, fwd_handle, conn_id, confirm, value_vec)
                 : 1;
    pthread_mutex_lock(&g_shim_lock);
    if (rc != 0) {
        if (did_frag_update) {
            gw_bb15_s1_frag_t* cur_tf = gw_bb15_br_find_frag(g_bb15_bridge.tx_frags, conn_id);
            if (had_saved_tf) {
                if (!cur_tf) cur_tf = gw_bb15_br_alloc_frag(&g_bb15_bridge, g_bb15_bridge.tx_frags, conn_id);
                if (cur_tf) *cur_tf = saved_tf;
            } else if (cur_tf) {
                memset(cur_tf, 0, sizeof(*cur_tf));
            }
        }
        if (queued_seq != 0u) {
            gw_gatts_ind_q_entry_t removed;
            if (gatts_ind_q_remove_seq_locked(queued_seq, &removed)) {
                gw_tx_settle_unpin_locked(&removed.settle);
            }
        } else {
            gw_tx_settle_unpin_locked(&settle);
        }
    }
    pthread_mutex_unlock(&g_shim_lock);
    pthread_mutex_unlock(&g_gatts_ind_call_lock);

    if (rc == 0) {
        if (link_notify >= 0) {
            notify_dcc_oaf_link_state(link_notify, 0);
        }
        if (opened_mask != 0u) {
            spawn_oaf_channel_open_worker(opened_mask);
        }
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

/* ============================================================================
 * Classic BT RFCOMM OAF Socket Proxy ("socket" / btsock_interface_t)
 *
 * Why Android HeyTap Health (欢太健康) could pair over BLE/BT yet fail to sync:
 *   Unlike iOS (which keeps OAF on BLE GATT 0000aa15), Android HeyTap Health
 *   switches OAF transport to Classic BT RFCOMM UUIDs:
 *     - AP HeyAccessory BtServerListener: a49eaa15-cb06-495c-9f4f-bb80a90cdf00 ("AFP")
 *     - Stock BES2700 MCU RFCOMM OAF:     a49ebb15-cb06-495c-9f4f-bb80a90cdf00
 *   Previously, RFCOMM sockets bypassed libbluetooth_shim completely, causing:
 *     1. No SDP/RFCOMM listener on a49ebb15 when HeyTap Health dialed the MCU UUID.
 *     2. No OAF sessionId capture on RFCOMM for wear:devicemanager / wear:health /
 *        wear:sports / wear:oobe -> all dccservice_stub replies (1038 SystemInfo,
 *        1040 Battery, 1095 KeepAlive->cmd 73, 1105 PeerDeviceInfo, 7941/9907
 *        HeyHealthService->cmd 135, 10007/10011/10000 Sports) dropped with
 *        "no live session"!
 *     3. Missing A.319 5-byte Multi-Link mChannel {0,0,0,0,1} prefix on incoming
 *        RFCOMM wear:devicemanager cmd 7, 8, 35, 166 frames.
 *     4. BLE disconnect during BLE->RFCOMM handoff dropping ANCS/connectState to 0.
 *
 * We interpose btsock_interface_t->listen and ->connect for OAF RFCOMM UUIDs,
 * multiplex a shadow a49ebb15 RFCOMM listener into HeyAccessory's accept fd via
 * SCM_RIGHTS, snoop session-1 SC/ST frames, inject the A.319 5B mChannel prefix,
 * answer MCU-only varint DM_WORK_MODE(35) queries, and serialize outgoing OAF
 * frames under proxy->tx_lock so bridged health/DM replies never interleave.
 * ============================================================================ */

#define GW_RFCOMM_STREAM_BUF_CAP 66048u

static const uint8_t kOafRfcommAa15UuidBe[16] = {
    0xa4u, 0x9eu, 0xaau, 0x15u, 0xcbu, 0x06u, 0x49u, 0x5cu,
    0x9fu, 0x4fu, 0xbbu, 0x80u, 0xa9u, 0x0cu, 0xdfu, 0x00u
};
static const uint8_t kOafRfcommBb15UuidBe[16] = {
    0xa4u, 0x9eu, 0xbbu, 0x15u, 0xcbu, 0x06u, 0x49u, 0x5cu,
    0x9fu, 0x4fu, 0xbbu, 0x80u, 0xa9u, 0x0cu, 0xdfu, 0x00u
};
static const uint8_t kOafRfcommAa15UuidLe[16] = {
    0x00u, 0xdfu, 0x0cu, 0xa9u, 0x80u, 0xbbu, 0x4fu, 0x9fu,
    0x5cu, 0x49u, 0x06u, 0xcbu, 0x15u, 0xaau, 0x9eu, 0xa4u
};
static const uint8_t kOafRfcommBb15UuidLe[16] = {
    0x00u, 0xdfu, 0x0cu, 0xa9u, 0x80u, 0xbbu, 0x4fu, 0x9fu,
    0x5cu, 0x49u, 0x06u, 0xcbu, 0x15u, 0xbbu, 0x9eu, 0xa4u
};

static int is_oaf_rfcomm_aa15_uuid(const uint8_t* uuid, int* out_is_le) {
    if (!uuid) {
        return 0;
    }
    if (memcmp(uuid, kOafRfcommAa15UuidBe, 16u) == 0) {
        if (out_is_le) *out_is_le = 0;
        return 1;
    }
    if (memcmp(uuid, kOafRfcommAa15UuidLe, 16u) == 0) {
        if (out_is_le) *out_is_le = 1;
        return 1;
    }
    return 0;
}

static int is_oaf_rfcomm_bb15_uuid(const uint8_t* uuid) {
    if (!uuid) {
        return 0;
    }
    return (memcmp(uuid, kOafRfcommBb15UuidBe, 16u) == 0 ||
            memcmp(uuid, kOafRfcommBb15UuidLe, 16u) == 0);
}

static int rfcomm_read_exact(int fd, uint8_t* buf, size_t len, int timeout_ms) {
    size_t got = 0u;
    while (got < len) {
        ssize_t n = recv(fd, buf + got, len - got, 0);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                struct pollfd pfd;
                pfd.fd = fd;
                pfd.events = POLLIN;
                pfd.revents = 0;
                if (poll(&pfd, 1, timeout_ms) <= 0) {
                    return -1;
                }
                continue;
            }
            return -1;
        }
        if (n == 0) {
            return -1;
        }
        got += (size_t)n;
    }
    return 0;
}

static int any_rfcomm_link_confirmed_locked(void) {
    for (unsigned i = 0; i < GW_MAX_RFCOMM_PROXIES; ++i) {
        gw_rfcomm_oaf_proxy_t* p = g_rfcomm_proxies[i];
        if (p && p->in_use && p->alive && p->sc_confirmed) {
            return 1;
        }
    }
    return 0;
}

static void snoop_rfcomm_oaf_frame_locked(gw_rfcomm_oaf_proxy_t* p,
                                          const uint8_t* buf, size_t total,
                                          const char* dir, int* out_link_notify,
                                          uint8_t* out_opened_mask,
                                          void** out_unreg_adv_iface,
                                          int* out_unreg_adv_id) {
    if (!p || !buf || total < 16u || total > 1024u) {
        return;
    }
    uint16_t frame_len = read_be16(buf);
    if (frame_len < 10u || total != (size_t)frame_len + 6u) {
        return;
    }
    if (oaf_crc16_arc(buf, 2u) != read_be16(buf + 2u)) {
        return;
    }
    const uint8_t* body = buf + 4u;
    if (body[0] != 0x00u || body[1] != 0x04u) {
        return;
    }
    uint8_t msg_type = body[2];
    if (msg_type < 0x01u || msg_type > 0x04u) {
        return;
    }
    if (oaf_crc16_arc(body, frame_len) != read_be16(buf + 4u + frame_len)) {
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

    /* Only an ACCEPTED ServiceConnectionResponse (msg_type=0x02, status=0x00) confirms
     * an established RFCOMM OAF session; never mark OAF_LINK live on unconfirmed SC REQ (0x01)
     * or rejected SC RSP (status != 0x00). */
    const int is_live_sc_rsp = (msg_type == 0x02u && (size_t)frame_len >= semi + 4u &&
                                body[semi + 1u] == 0x00u);
    if (is_live_sc_rsp) {
        p->sc_confirmed = 1;
        if (p->has_bt_bda) {
            memcpy(g_rfcomm_bt_bda, p->bt_bda, 6u);
            g_rfcomm_has_bt = 1;
        }
        if (!g_rfcomm_ancs_active) {
            g_rfcomm_ancs_active = 1;
            /* Retire any active or in-flight BLE advertiser (mirroring shim_gatts_connection_cb)
             * so a short RFCOMM connection can never strand BLE advertising on disconnect. */
            if (g_a319_adv_id >= 0) {
                if (out_unreg_adv_iface) *out_unreg_adv_iface = g_ble_advertiser;
                if (out_unreg_adv_id) *out_unreg_adv_id = g_a319_adv_id;
                g_a319_adv_id = -1;
            }
            g_a319_adv_active_low_power = 0;
            g_a319_adv_active_gen = 0u;
            g_a319_adv_gen++;
            g_a319_adv_in_flight = 0;
            g_a319_adv_in_flight_gen = 0u;
            g_a319_adv_in_flight_since_ms = 0;
            if (out_link_notify) {
                *out_link_notify = 1;
            }
        }
    }
    if (msg_type == 0x01u) {
        return;
    }

    const uint8_t* prof = body + 7u;
    size_t plen = semi - 7u;

    /* Track ALL open OAF sessions on this RFCOMM proxy (for clean ST REQ teardown on handoff). */
    if (plen > 0u && plen < sizeof(p->open_sessions[0].profile)) {
        if (msg_type == 0x03u || msg_type == 0x04u) {
            for (unsigned i = 0; i < GW_MAX_RFCOMM_OPEN_SESSIONS; ++i) {
                if (p->open_sessions[i].in_use &&
                    strlen(p->open_sessions[i].profile) == plen &&
                    memcmp(p->open_sessions[i].profile, prof, plen) == 0) {
                    memset(&p->open_sessions[i], 0, sizeof(p->open_sessions[i]));
                }
            }
        } else if (is_live_sc_rsp) {
            uint16_t n_sess = read_be16(body + semi + 2u);
            uint16_t s_id = (n_sess >= 1u && (size_t)frame_len >= semi + 4u + 2u * (size_t)n_sess)
                                ? read_be16(body + semi + 4u)
                                : 0u;
            uint16_t id1 = read_be16(body + 3u);
            uint16_t id2 = read_be16(body + 5u);
            uint16_t phone_id = 0u, watch_id = 0u;
            int is_tx = (dir != NULL && strcmp(dir, "tx") == 0);
            gw_rfcomm_sc_rsp_agent_ids(is_tx, id1, id2, &phone_id, &watch_id);
            int slot = -1;
            for (unsigned i = 0; i < GW_MAX_RFCOMM_OPEN_SESSIONS; ++i) {
                if (p->open_sessions[i].in_use &&
                    strlen(p->open_sessions[i].profile) == plen &&
                    memcmp(p->open_sessions[i].profile, prof, plen) == 0) {
                    slot = (int)i;
                    break;
                }
                if (!p->open_sessions[i].in_use && slot < 0) {
                    slot = (int)i;
                }
            }
            if (slot >= 0) {
                p->open_sessions[slot].in_use = 1;
                p->open_sessions[slot].phone_id = phone_id;
                p->open_sessions[slot].watch_id = watch_id;
                p->open_sessions[slot].session_id = s_id;
                memcpy(p->open_sessions[slot].profile, prof, plen);
                p->open_sessions[slot].profile[plen] = '\0';
            }
        }
    }

    uint16_t* slot_sess = NULL;
    const char* chan_name = NULL;
    uint8_t chan_idx = 0xffu;

    if (oaf_profile_matches(prof, plen, "wear:devicemanager")) {
        slot_sess = &p->dm_session_id;
        chan_name = "wear:devicemanager";
        chan_idx = GW_OAF_BRIDGE_CHAN_DM;
    } else if (oaf_profile_matches(prof, plen, "wear:health")) {
        slot_sess = &p->health_session_id;
        chan_name = "wear:health";
        chan_idx = GW_OAF_BRIDGE_CHAN_HEALTH;
    } else if (oaf_profile_matches(prof, plen, "wear:sports")) {
        slot_sess = &p->sports_session_id;
        chan_name = "wear:sports";
        chan_idx = GW_OAF_BRIDGE_CHAN_SPORTS;
    } else if (oaf_profile_matches(prof, plen, "wear:oobe")) {
        slot_sess = &p->oobe_session_id;
        chan_name = "wear:oobe";
        chan_idx = GW_OAF_BRIDGE_CHAN_OOBE;
    } else {
        return;
    }

    if (msg_type == 0x03u || msg_type == 0x04u) {
        if (*slot_sess != 0u) {
            ALOGI("Cleared RFCOMM %s sessionId=%u on %s ST(%u) (bb15=%d)",
                  chan_name, (unsigned)*slot_sess, dir ? dir : "?",
                  (unsigned)msg_type, p->is_bb15);
            *slot_sess = 0u;
        }
        return;
    }
    if (is_live_sc_rsp) {
        uint16_t n_sessions = read_be16(body + semi + 2u);
        if (n_sessions >= 1u && (size_t)frame_len >= semi + 4u + 2u * (size_t)n_sessions) {
            uint16_t sess = read_be16(body + semi + 4u);
            if (sess != 0u && sess <= 0x3fffu) {
                *slot_sess = sess;
                if (out_opened_mask && chan_idx <= GW_OAF_BRIDGE_CHAN_OOBE) {
                    *out_opened_mask |= (uint8_t)(1u << chan_idx);
                }
                ALOGI("Captured RFCOMM %s OAF sessionId=%u (%s, bb15=%d, hdr=0x%04x)",
                      chan_name, (unsigned)sess, dir ? dir : "?",
                      p->is_bb15, (unsigned)(sess << 2));
            }
        }
    }
}

/*
 * Distinguish MCU DM_WORK_MODE(35) (X2 2-3 varint fields or X3 6-field with optional
 * 6-byte MAC in f6) from AP HeyDeviceCompanion PeerDeviceInfo(35) (f1 is string).
 */
static int is_pure_varint_dm_work_mode_req(const uint8_t* pb, size_t len, uint32_t* out_f2) {
    if (!out_f2) {
        return 0;
    }
    *out_f2 = 0u;
    gw_dm_work_mode_req_t req;
    if (!parse_dm_work_mode_req(pb, len, &req)) {
        return 0;
    }
    *out_f2 = req.req_f2;
    return 1;
}

static int maybe_handle_rfcomm_dm_work_mode(gw_rfcomm_oaf_proxy_t* p,
                                            const uint8_t* buf, size_t total) {
    if (!p || total < 10u || total > 80u) {
        return 0;
    }
    uint16_t dm_sess = 0u;
    pthread_mutex_lock(&g_shim_lock);
    dm_sess = p->dm_session_id;
    pthread_mutex_unlock(&g_shim_lock);
    if (dm_sess == 0u) {
        return 0;
    }

    uint16_t frame_len = read_be16(buf);
    if (frame_len < 6u || total != (size_t)frame_len + 6u) {
        return 0;
    }
    const uint8_t* body = buf + 4u;
    uint16_t hdr16 = read_be16(body);
    if ((hdr16 & 0x0003u) != 0u || (uint16_t)(hdr16 >> 2) != dm_sess) {
        return 0;
    }
    if (body[2] != 0x00u || body[3] != (uint8_t)GW_OAF_DM_CMD_WORK_MODE) {
        return 0;
    }
    if (oaf_crc16_arc(body, frame_len) != read_be16(buf + 4u + frame_len)) {
        return 0;
    }
    gw_dm_work_mode_req_t wm_req;
    if (!parse_dm_work_mode_req(body + 4u, (size_t)frame_len - 4u, &wm_req)) {
        return 0;
    }

    uint32_t seq = ++p->dm_wm_seq;
    uint8_t reply[64];
    size_t rlen = build_watch_dm_reply(reply, dm_sess, &wm_req, seq);
    if (rlen == 0u) {
        return 0;
    }
    int wrc = -1;
    pthread_mutex_lock(&p->tx_lock);
    if (p->tx_alive && p->bt_fd >= 0) {
        wrc = rfcomm_write_all(p->bt_fd, reply, rlen);
    }
    pthread_mutex_unlock(&p->tx_lock);
    ALOGI("Answered RFCOMM DM_WORK_MODE(35) -> SMART(1) (bb15=%d, sess=%u, req_f2=%u, f4=%u, has_f5=%u, f6=%zuB, seq=%u, rc=%d)",
          p->is_bb15, (unsigned)dm_sess, (unsigned)wm_req.req_f2,
          (unsigned)wm_req.phone_type, (unsigned)wm_req.has_f5, wm_req.f6_len,
          (unsigned)seq, wrc);
    return 1;
}

static void rfcomm_drain_ctrl_pipe(int fd) {
    if (fd < 0) {
        return;
    }
    uint8_t tmp[32];
    while (read(fd, tmp, sizeof(tmp)) > 0) {
    }
}

static void rfcomm_wake_ctrl_pipe(int fd) {
    if (fd < 0) {
        return;
    }
    uint8_t b = 1u;
    ssize_t rc = write(fd, &b, 1u);
    (void)rc;
}

/*
 * Handle OAF session-1 SC REQ (0x01) / ST REQ (0x03) on a detached shadow a49ebb15
 * MCU-responder RFCOMM socket (no HeyAccessory app_fd attached):
 *   - ST REQ (0x03): reply ST RSP (0x04, status=0x00) cleanly.
 *   - SC REQ (0x01) for wear:devicemanager: accept with echoed sessionId so phone
 *     can keep sending DM_WORK_MODE(35) on a49ebb15 even after handoff.
 *   - SC REQ (0x01) for other profiles: reject (status=0x04) so phone routes them
 *     to AP a49eaa15 instead of stalling 30 s.
 */
static int has_attached_rfcomm_aa15_for_peer_locked(const uint8_t* peer_bda) {
    for (unsigned i = 0; i < GW_MAX_RFCOMM_PROXIES; ++i) {
        gw_rfcomm_oaf_proxy_t* p = g_rfcomm_proxies[i];
        if (!p) {
            continue;
        }
        if (gw_rfcomm_proxy_blocks_bb15_attach(p->in_use, p->alive, p->is_bb15,
                                               p->detached_mcu, p->app_fd,
                                               p->has_bt_bda, p->bt_bda, peer_bda)) {
            return 1;
        }
    }
    return 0;
}

static int maybe_handle_detached_rfcomm_s1(gw_rfcomm_oaf_proxy_t* p,
                                           const uint8_t* buf, size_t total) {
    if (!p || !buf || total < 16u || total > 1024u) {
        return 0;
    }
    uint16_t frame_len = read_be16(buf);
    if (frame_len < 10u || total != (size_t)frame_len + 6u) {
        return 0;
    }
    if (oaf_crc16_arc(buf, 2u) != read_be16(buf + 2u)) {
        return 0;
    }
    const uint8_t* body = buf + 4u;
    if (body[0] != 0x00u || body[1] != 0x04u) {
        return 0;
    }
    uint8_t msg_type = body[2];
    if (msg_type != 0x01u && msg_type != 0x03u) {
        return 0;
    }
    if (oaf_crc16_arc(body, frame_len) != read_be16(buf + 4u + frame_len)) {
        return 0;
    }
    size_t semi = 0u;
    for (size_t i = 7u; i < (size_t)frame_len; ++i) {
        if (body[i] == (uint8_t)';') {
            semi = i;
            break;
        }
    }
    if (semi <= 7u || (semi - 7u) >= GW_MAX_BB15_PROFILE_LEN) {
        return 0;
    }
    uint16_t watch_id = read_be16(body + 3u);
    uint16_t phone_id = read_be16(body + 5u);
    char prof[GW_MAX_BB15_PROFILE_LEN];
    size_t plen = semi - 7u;
    memcpy(prof, body + 7u, plen);
    prof[plen] = '\0';

    uint8_t reply[128];
    size_t rlen = 0u;
    int rejected = 0;
    if (msg_type == 0x03u) {
        rlen = build_oaf_st_accept_rsp(reply, phone_id, watch_id, prof);
    } else {
        int aa15_live = 0;
        int64_t det_since = 0;
        pthread_mutex_lock(&g_shim_lock);
        aa15_live = has_attached_rfcomm_aa15_for_peer_locked(p->has_bt_bda ? p->bt_bda : NULL);
        det_since = p->detached_since_ms;
        pthread_mutex_unlock(&g_shim_lock);

        int reject_sc = gw_rfcomm_detached_should_reject_sc(
            aa15_live, gw_monotonic_ms_now(), det_since);
        if (!reject_sc && oaf_profile_matches((const uint8_t*)prof, plen, "wear:devicemanager")) {
            uint16_t req_sess = 0u;
            if ((size_t)frame_len >= semi + 5u && read_be16(body + semi + 1u) >= 1u) {
                req_sess = read_be16(body + semi + 3u);
            }
            pthread_mutex_lock(&g_shim_lock);
            if (req_sess == 0u || req_sess > 0x3fffu) {
                req_sess = (p->dm_session_id != 0u) ? p->dm_session_id : 424u;
            }
            p->dm_session_id = req_sess;
            pthread_mutex_unlock(&g_shim_lock);
            rlen = build_oaf_sc_accept_rsp(reply, phone_id, watch_id, prof, req_sess);
        } else {
            /* While a49eaa15 is active/handing off, reject SC REQ on a49ebb15 so phone
             * opens wear:devicemanager (cmd=7 bind) and AP profiles on a49eaa15. */
            rlen = build_oaf_sc_reject_rsp(reply, phone_id, watch_id, prof);
            rejected = 1;
        }
    }
    if (rlen == 0u) {
        return 0;
    }
    int wrc = -1;
    pthread_mutex_lock(&p->tx_lock);
    if (p->tx_alive && p->bt_fd >= 0) {
        wrc = rfcomm_write_all(p->bt_fd, reply, rlen);
    }
    pthread_mutex_unlock(&p->tx_lock);
    ALOGI("Detached a49ebb15 MCU responder answered s1 mtype=%u prof='%s' (rejected=%d, rc=%d)",
          (unsigned)msg_type, prof, rejected, wrc);
    return 1;
}

static void terminate_detached_rfcomm_sessions(gw_rfcomm_oaf_proxy_t* p) {
    if (!p) {
        return;
    }
    gw_rfcomm_open_sess_t snap[GW_MAX_RFCOMM_OPEN_SESSIONS];
    unsigned cnt = 0u;
    pthread_mutex_lock(&g_shim_lock);
    for (unsigned i = 0; i < GW_MAX_RFCOMM_OPEN_SESSIONS; ++i) {
        if (p->open_sessions[i].in_use) {
            snap[cnt++] = p->open_sessions[i];
            memset(&p->open_sessions[i], 0, sizeof(p->open_sessions[i]));
        }
    }
    p->dm_session_id = 0u;
    p->health_session_id = 0u;
    p->sports_session_id = 0u;
    p->oobe_session_id = 0u;
    pthread_mutex_unlock(&g_shim_lock);

    for (unsigned i = 0; i < cnt; ++i) {
        uint8_t frame[128];
        size_t flen = build_oaf_service_termination_req(
            frame, snap[i].phone_id, snap[i].watch_id, snap[i].profile);
        if (flen == 0u) {
            continue;
        }
        int wrc = -1;
        pthread_mutex_lock(&p->tx_lock);
        if (p->tx_alive && p->bt_fd >= 0) {
            wrc = rfcomm_write_all(p->bt_fd, frame, flen);
        }
        pthread_mutex_unlock(&p->tx_lock);
        ALOGI("Sent RFCOMM ST REQ (0x03) on detached a49ebb15 for '%s' (phone=%u, watch=%u, sess=%u, rc=%d)",
              snap[i].profile, (unsigned)snap[i].phone_id, (unsigned)snap[i].watch_id,
              (unsigned)snap[i].session_id, wrc);
    }
}

static void detach_rfcomm_proxy_app_fd_on_thread(gw_rfcomm_oaf_proxy_t* p,
                                                 const char* reason) {
    if (!p || p->app_fd < 0) {
        pthread_mutex_lock(&g_shim_lock);
        p->detached_mcu = 1;
        p->detach_requested = 0;
        p->detached_since_ms = gw_monotonic_ms_now();
        pthread_mutex_unlock(&g_shim_lock);
        terminate_detached_rfcomm_sessions(p);
        return;
    }

    int afd = p->app_fd;
    int64_t t0 = gw_monotonic_ms_now();
    int peer_closed = 0;
    /* Send EOF to HeyAccessory's InputStream.read() so it releases AccessoryMap & BtServerListener. */
    (void)shutdown(afd, SHUT_WR);

    for (;;) {
        int64_t elapsed = gw_monotonic_ms_now() - t0;
        if (elapsed >= 800LL) {
            break;
        }
        struct pollfd apfd;
        apfd.fd = afd;
        apfd.events = POLLIN;
        apfd.revents = 0;
        int rem = (int)(800LL - elapsed);
        int prc = poll(&apfd, 1u, rem);
        if (prc < 0) {
            if (errno == EINTR) {
                continue;
            }
            peer_closed = 1;
            break;
        }
        if (prc == 0) {
            break;
        }
        if ((apfd.revents & POLLIN) != 0) {
            uint8_t drain[512];
            ssize_t r = recv(afd, drain, sizeof(drain), MSG_DONTWAIT);
            if (r == 0 || (r < 0 && errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)) {
                peer_closed = 1;
                break;
            }
        }
        if ((apfd.revents & (POLLHUP | POLLERR | POLLNVAL)) != 0) {
            peer_closed = 1;
            break;
        }
    }

    close(afd);
    int64_t now_ms = gw_monotonic_ms_now();
    int64_t elapsed_ms = now_ms - t0;
    pthread_mutex_lock(&g_shim_lock);
    p->app_fd = -1;
    p->detached_mcu = 1;
    p->detach_requested = 0;
    p->detached_since_ms = now_ms;
    pthread_mutex_unlock(&g_shim_lock);

    /* Close all stale OAF sessions (especially wear:devicemanager) on a49ebb15 so phone
     * immediately opens wear:devicemanager (cmd=7 bind request) on AP a49eaa15 instead! */
    terminate_detached_rfcomm_sessions(p);

    pthread_mutex_lock(&p->tx_lock);
    gw_bt_link_health_reset(&p->link_health, gw_monotonic_ms_now());
    pthread_mutex_unlock(&p->tx_lock);

    ALOGI("Shadow a49ebb15 RFCOMM proxy detached from HeyAccessory -> MCU-responder mode (reason=%s, bt_fd=%d, peer_closed=%d, wait=%lld ms)",
          reason ? reason : "?", p->bt_fd, peer_closed, (long long)elapsed_ms);
}

static void* oaf_rfcomm_stream_proxy_thread(void* arg) {
    gw_rfcomm_oaf_proxy_t* p = (gw_rfcomm_oaf_proxy_t*)arg;
    if (!p) {
        return NULL;
    }

    uint8_t* rx_buf = (uint8_t*)malloc(GW_RFCOMM_STREAM_BUF_CAP);
    uint8_t* tx_buf = (uint8_t*)malloc(GW_RFCOMM_STREAM_BUF_CAP);
    uint8_t* inj_buf = (uint8_t*)malloc(GW_RFCOMM_STREAM_BUF_CAP + 16u);
    if (!rx_buf || !tx_buf || !inj_buf) {
        ALOGE("RFCOMM OAF stream proxy OOM");
        free(rx_buf);
        free(tx_buf);
        free(inj_buf);
        goto cleanup;
    }

    /* Outbound connect() sockets start with 4B channel + sock_connect_signal_t from Fluoride. */
    if (p->has_connect_sig && p->app_fd >= 0) {
        uint8_t ch_bytes[4];
        if (rfcomm_read_exact(p->bt_fd, ch_bytes, 4u, 15000) != 0 ||
            rfcomm_write_all(p->app_fd, ch_bytes, 4u) != 0) {
            goto done_buffers;
        }
        uint8_t sig_buf[32];
        if (rfcomm_read_exact(p->bt_fd, sig_buf, 2u, 20000) != 0) {
            goto done_buffers;
        }
        int16_t sig_sz = (int16_t)((uint16_t)sig_buf[0] | ((uint16_t)sig_buf[1] << 8));
        if (sig_sz < 16 || sig_sz > (int16_t)sizeof(sig_buf)) {
            ALOGE("RFCOMM connect unexpected sock_connect_signal_t size=%d", (int)sig_sz);
            (void)rfcomm_write_all(p->app_fd, sig_buf, 2u);
            goto done_buffers;
        }
        if (rfcomm_read_exact(p->bt_fd, sig_buf + 2u, (size_t)sig_sz - 2u, 5000) != 0) {
            goto done_buffers;
        }
        pthread_mutex_lock(&g_shim_lock);
        memcpy(p->bt_bda, sig_buf + 2u, 6u);
        p->has_bt_bda = 1;
        pthread_mutex_unlock(&g_shim_lock);
        if (rfcomm_write_all(p->app_fd, sig_buf, (size_t)sig_sz) != 0) {
            goto done_buffers;
        }
    }

    ALOGI("RFCOMM OAF stream proxy active (bb15=%d, detached=%d, outbound=%d, bt_fd=%d, app_fd=%d)",
          p->is_bb15, p->detached_mcu, p->has_connect_sig, p->bt_fd, p->app_fd);

    size_t rx_len = 0u;
    size_t tx_len = 0u;
    for (;;) {
        int want_detach = 0;
        pthread_mutex_lock(&g_shim_lock);
        want_detach = (p->detach_requested && !p->detached_mcu && p->app_fd >= 0);
        pthread_mutex_unlock(&g_shim_lock);
        if (want_detach) {
            rfcomm_drain_ctrl_pipe(p->ctrl_pipe[0]);
            detach_rfcomm_proxy_app_fd_on_thread(p, "aa15_handoff");
            tx_len = 0u;
        }

        struct pollfd pfds[3];
        nfds_t nfds = 0u;
        pfds[nfds].fd = p->bt_fd;
        pfds[nfds].events = POLLIN;
        pfds[nfds].revents = 0;
        nfds++;

        int app_idx = -1;
        if (p->app_fd >= 0) {
            app_idx = (int)nfds;
            pfds[nfds].fd = p->app_fd;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            nfds++;
        }

        int ctrl_idx = -1;
        if (p->ctrl_pipe[0] >= 0) {
            ctrl_idx = (int)nfds;
            pfds[nfds].fd = p->ctrl_pipe[0];
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            nfds++;
        }

        int64_t poll_now_ms = gw_monotonic_ms_now();
        pthread_mutex_lock(&p->tx_lock);
        int poll_to = gw_bt_link_poll_timeout_ms(&p->link_health, poll_now_ms);
        int already_stale = gw_bt_link_is_stale(&p->link_health, poll_now_ms);
        uint32_t stale_tx_cnt = p->link_health.unanswered_tx_count;
        uint32_t stale_tx_errs = p->link_health.consecutive_tx_errors;
        pthread_mutex_unlock(&p->tx_lock);
        if (already_stale) {
            ALOGW("RFCOMM OAF proxy stale link detected (bb15=%d, unanswered_tx=%u, tx_errs=%u); tearing down for reconnect",
                  p->is_bb15, (unsigned)stale_tx_cnt, (unsigned)stale_tx_errs);
            break;
        }

        int prc = poll(pfds, nfds, poll_to);
        if (prc < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (prc == 0) {
            int64_t to_now_ms = gw_monotonic_ms_now();
            pthread_mutex_lock(&p->tx_lock);
            int timed_out = gw_bt_link_is_stale(&p->link_health, to_now_ms);
            uint32_t to_tx_cnt = p->link_health.unanswered_tx_count;
            int64_t to_elapsed = (p->link_health.first_unanswered_tx_ms > 0)
                ? (to_now_ms - p->link_health.first_unanswered_tx_ms) : 0;
            pthread_mutex_unlock(&p->tx_lock);
            if (timed_out) {
                ALOGW("RFCOMM OAF proxy heartbeat timeout (bb15=%d, unanswered_tx=%u, elapsed=%lld ms); tearing down zombie link",
                      p->is_bb15, (unsigned)to_tx_cnt, (long long)to_elapsed);
                break;
            }
            continue;
        }

        if (ctrl_idx >= 0 && (pfds[ctrl_idx].revents & POLLIN) != 0) {
            rfcomm_drain_ctrl_pipe(p->ctrl_pipe[0]);
            pthread_mutex_lock(&g_shim_lock);
            want_detach = (p->detach_requested && !p->detached_mcu && p->app_fd >= 0);
            pthread_mutex_unlock(&g_shim_lock);
            if (want_detach) {
                detach_rfcomm_proxy_app_fd_on_thread(p, "aa15_handoff_wake");
                tx_len = 0u;
                continue;
            }
        }

        /* 1. Peer phone -> watch app (RX) */
        if ((pfds[0].revents & POLLIN) != 0) {
            if (rx_len >= GW_RFCOMM_STREAM_BUF_CAP) {
                if (p->app_fd >= 0) {
                    if (rfcomm_write_all(p->app_fd, rx_buf, rx_len) != 0) {
                        break;
                    }
                }
                rx_len = 0u;
            }
            ssize_t n = recv(p->bt_fd, rx_buf + rx_len, GW_RFCOMM_STREAM_BUF_CAP - rx_len, 0);
            if (n <= 0) {
                if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
                    /* spurious wakeup */
                } else {
                    break;
                }
            } else {
                int64_t rx_now_ms = gw_monotonic_ms_now();
                pthread_mutex_lock(&p->tx_lock);
                gw_bt_link_on_rx(&p->link_health, rx_now_ms);
                pthread_mutex_unlock(&p->tx_lock);

                rx_len += (size_t)n;
                while (rx_len >= 4u) {
                    uint16_t flen = read_be16(rx_buf);
                    uint16_t lcrc = read_be16(rx_buf + 2u);
                    if (flen < 2u || oaf_crc16_arc(rx_buf, 2u) != lcrc) {
                        /* Non-OAF bytes: pass straight through when attached, drop when detached. */
                        if (p->app_fd >= 0) {
                            if (rfcomm_write_all(p->app_fd, rx_buf, rx_len) != 0) {
                                goto done_buffers;
                            }
                        }
                        rx_len = 0u;
                        break;
                    }
                    size_t total_frame = (size_t)flen + 6u;
                    if (rx_len < total_frame) {
                        break; /* Wait for remainder of OAF frame */
                    }

                    int link_notify = -1;
                    uint8_t opened_mask = 0u;
                    uint16_t dm_sess = 0u;
                    uint16_t health_sess = 0u;
                    void* unreg_adv_iface = NULL;
                    int unreg_adv_id = -1;
                    pthread_mutex_lock(&g_shim_lock);
                    snoop_rfcomm_oaf_frame_locked(p, rx_buf, total_frame, "rx",
                                                  &link_notify, &opened_mask,
                                                  &unreg_adv_iface, &unreg_adv_id);
                    dm_sess = p->dm_session_id;
                    health_sess = p->health_session_id;
                    pthread_mutex_unlock(&g_shim_lock);
                    if (unreg_adv_id >= 0) {
                        a319_bb15_adv_unregister_now(unreg_adv_iface, unreg_adv_id, "rfcomm_active");
                    }
                    if (link_notify >= 0) {
                        notify_dcc_oaf_link_state(link_notify, 1);
                    }
                    if (opened_mask != 0u) {
                        spawn_oaf_channel_open_worker(opened_mask);
                    }

                    int swallowed = maybe_handle_rfcomm_dm_work_mode(p, rx_buf, total_frame);
                    if (!swallowed && health_sess != 0u) {
                        uint8_t hcmd = 0u;
                        const uint8_t* hpl = NULL;
                        size_t hplen = 0u;
                        if (maybe_extract_oaf_unfrag_data_frame(rx_buf, total_frame, health_sess,
                                                                &hcmd, &hpl, &hplen) &&
                            is_mcu_health_sync_cid(hcmd) &&
                            hplen <= GW_OAF_INBOUND_REQ_MAX_PAYLOAD) {
                            pthread_mutex_lock(&g_shim_lock);
                            g_last_gwor_rfcomm_gen[GW_OAF_BRIDGE_CHAN_HEALTH] = p->gen;
                            pthread_mutex_unlock(&g_shim_lock);
                            if (send_oaf_inbound_to_dcc(GW_OAF_BRIDGE_CHAN_HEALTH, hcmd, hpl, hplen) != 0) {
                                ALOGE("RFCOMM->DCC GWOR health sync drop (sess=%u, cid=%u, len=%zu)",
                                      (unsigned)health_sess, (unsigned)hcmd, hplen);
                            }
                            swallowed = 1;
                        }
                    }

                    if (!swallowed && p->app_fd < 0) {
                        /* Detached MCU-responder mode: persist DM perms and answer s1 SC/ST locally. */
                        if (dm_sess != 0u) {
                            uint8_t dcmd = 0u;
                            const uint8_t* dpl = NULL;
                            size_t dplen = 0u;
                            if (maybe_extract_oaf_unfrag_data_frame(rx_buf, total_frame, dm_sess,
                                                                    &dcmd, &dpl, &dplen) &&
                                (dcmd == (uint8_t)GW_OAF_DM_CMD_PERM_NOTIFY_MCU ||
                                 dcmd == (uint8_t)GW_OAF_DM_CMD_PERM_NOTIFY_AP) &&
                                dplen > 0u && dplen <= GW_OAF_INBOUND_REQ_MAX_PAYLOAD && dpl) {
                                (void)send_oaf_inbound_to_dcc(GW_OAF_BRIDGE_CHAN_DM, dcmd, dpl, dplen);
                                swallowed = 1;
                            }
                        }
                        if (!swallowed) {
                            swallowed = maybe_handle_detached_rfcomm_s1(p, rx_buf, total_frame);
                        }
                        swallowed = 1; /* Never write to app_fd < 0 */
                    }

                    if (!swallowed) {
                        const uint8_t* out_ptr = rx_buf;
                        size_t out_len = total_frame;
                        int handled_dm = 0;
                        if (dm_sess != 0u) {
                            size_t perm_len = 0u;
                            const uint8_t* perm_pl = NULL;
                            size_t perm_plen = 0u;
                            if (maybe_rewrite_dm_perm_106_to_100(rx_buf, total_frame, dm_sess,
                                                                 inj_buf, GW_RFCOMM_STREAM_BUF_CAP + 16u,
                                                                 &perm_len, &perm_pl, &perm_plen)) {
                                out_ptr = inj_buf;
                                out_len = perm_len;
                                handled_dm = 1;
                                if (perm_plen > 0u && perm_plen <= GW_OAF_INBOUND_REQ_MAX_PAYLOAD && perm_pl) {
                                    if (send_oaf_inbound_to_dcc(GW_OAF_BRIDGE_CHAN_DM,
                                                                (uint8_t)GW_OAF_DM_CMD_PERM_NOTIFY_MCU,
                                                                perm_pl, perm_plen) != 0) {
                                        ALOGW("RFCOMM->DCC DM perm 106 persist notify failed (sess=%u, len=%zu)",
                                              (unsigned)dm_sess, perm_plen);
                                    }
                                }
                                ALOGI("Rewrote RFCOMM wear:devicemanager perm cmd 106 -> 100 (sess=%u, pb=%zu B)",
                                      (unsigned)dm_sess, perm_plen);
                            } else {
                                uint8_t dcmd = 0u;
                                const uint8_t* dpl = NULL;
                                size_t dplen = 0u;
                                if (maybe_extract_oaf_unfrag_data_frame(rx_buf, total_frame, dm_sess,
                                                                        &dcmd, &dpl, &dplen) &&
                                    dcmd == (uint8_t)GW_OAF_DM_CMD_PERM_NOTIFY_AP &&
                                    dplen > 0u && dplen <= GW_OAF_INBOUND_REQ_MAX_PAYLOAD && dpl) {
                                    if (send_oaf_inbound_to_dcc(GW_OAF_BRIDGE_CHAN_DM,
                                                                (uint8_t)GW_OAF_DM_CMD_PERM_NOTIFY_AP,
                                                                dpl, dplen) != 0) {
                                        ALOGW("RFCOMM->DCC DM perm 100 persist notify failed (sess=%u, len=%zu)",
                                              (unsigned)dm_sess, dplen);
                                    }
                                }
                            }
                        }
                        if (!handled_dm && is_coloros17_multilink_dm() && dm_sess != 0u) {
                            gw_byte_vec_t fvec = { rx_buf, rx_buf + total_frame, rx_buf + total_frame };
                            size_t inj_len = 0u;
                            uint8_t inj_cmd = 0u;
                            if (maybe_inject_a319_dm_channel_prefix(
                                    &fvec, dm_sess, inj_buf, GW_RFCOMM_STREAM_BUF_CAP + 16u,
                                    &inj_len, &inj_cmd)) {
                                out_ptr = inj_buf;
                                out_len = inj_len;
                                ALOGI("Injected A.319 5B mChannel prefix on RFCOMM wear:devicemanager cmd=%u (sess=%u, %zu B)",
                                      (unsigned)inj_cmd, (unsigned)dm_sess, inj_len);
                            }
                        }
                        if (rfcomm_write_all(p->app_fd, out_ptr, out_len) != 0) {
                            pthread_mutex_lock(&g_shim_lock);
                            want_detach = (p->detach_requested && !p->detached_mcu);
                            pthread_mutex_unlock(&g_shim_lock);
                            if (want_detach) {
                                detach_rfcomm_proxy_app_fd_on_thread(p, "rx_write_detach");
                                tx_len = 0u;
                            } else {
                                goto done_buffers;
                            }
                        }
                    }

                    if (rx_len > total_frame) {
                        memmove(rx_buf, rx_buf + total_frame, rx_len - total_frame);
                    }
                    rx_len -= total_frame;
                }
            }
        }

        /* 2. Watch app -> peer phone (TX), serialized per OAF frame under p->tx_lock */
        if (app_idx >= 0 && p->app_fd >= 0 && (pfds[app_idx].revents & POLLIN) != 0) {
            if (tx_len >= GW_RFCOMM_STREAM_BUF_CAP) {
                int wrc = 0;
                int64_t tx_now_ms = gw_monotonic_ms_now();
                pthread_mutex_lock(&p->tx_lock);
                wrc = (p->alive && p->bt_fd >= 0) ? rfcomm_write_all(p->bt_fd, tx_buf, tx_len) : -1;
                (void)gw_bt_link_on_tx(&p->link_health, tx_now_ms, wrc == 0);
                pthread_mutex_unlock(&p->tx_lock);
                if (wrc != 0) {
                    break;
                }
                tx_len = 0u;
            }
            ssize_t n = recv(p->app_fd, tx_buf + tx_len, GW_RFCOMM_STREAM_BUF_CAP - tx_len, 0);
            if (n <= 0) {
                if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) {
                    /* spurious wakeup */
                } else {
                    pthread_mutex_lock(&g_shim_lock);
                    want_detach = (p->detach_requested && !p->detached_mcu);
                    pthread_mutex_unlock(&g_shim_lock);
                    if (want_detach) {
                        detach_rfcomm_proxy_app_fd_on_thread(p, "app_eof_detach");
                        tx_len = 0u;
                        continue;
                    }
                    break;
                }
            } else {
                tx_len += (size_t)n;
                while (tx_len >= 4u) {
                    uint16_t flen = read_be16(tx_buf);
                    uint16_t lcrc = read_be16(tx_buf + 2u);
                    if (flen < 2u || oaf_crc16_arc(tx_buf, 2u) != lcrc) {
                        int wrc = 0;
                        int64_t tx_now_ms = gw_monotonic_ms_now();
                        pthread_mutex_lock(&p->tx_lock);
                        wrc = (p->alive && p->bt_fd >= 0) ? rfcomm_write_all(p->bt_fd, tx_buf, tx_len) : -1;
                        (void)gw_bt_link_on_tx(&p->link_health, tx_now_ms, wrc == 0);
                        pthread_mutex_unlock(&p->tx_lock);
                        if (wrc != 0) {
                            goto done_buffers;
                        }
                        tx_len = 0u;
                        break;
                    }
                    size_t total_frame = (size_t)flen + 6u;
                    if (tx_len < total_frame) {
                        break;
                    }

                    int link_notify = -1;
                    uint8_t opened_mask = 0u;
                    void* unreg_adv_iface = NULL;
                    int unreg_adv_id = -1;
                    pthread_mutex_lock(&g_shim_lock);
                    snoop_rfcomm_oaf_frame_locked(p, tx_buf, total_frame, "tx",
                                                  &link_notify, &opened_mask,
                                                  &unreg_adv_iface, &unreg_adv_id);
                    pthread_mutex_unlock(&g_shim_lock);
                    if (unreg_adv_id >= 0) {
                        a319_bb15_adv_unregister_now(unreg_adv_iface, unreg_adv_id, "rfcomm_active");
                    }
                    if (link_notify >= 0) {
                        notify_dcc_oaf_link_state(link_notify, 1);
                    }
                    if (opened_mask != 0u) {
                        spawn_oaf_channel_open_worker(opened_mask);
                    }

                    int wrc = 0;
                    int64_t tx_now_ms = gw_monotonic_ms_now();
                    pthread_mutex_lock(&p->tx_lock);
                    wrc = (p->tx_alive && p->bt_fd >= 0)
                        ? rfcomm_write_all(p->bt_fd, tx_buf, total_frame)
                        : -1;
                    (void)gw_bt_link_on_tx(&p->link_health, tx_now_ms, wrc == 0);
                    pthread_mutex_unlock(&p->tx_lock);
                    if (wrc != 0) {
                        goto done_buffers;
                    }

                    if (tx_len > total_frame) {
                        memmove(tx_buf, tx_buf + total_frame, tx_len - total_frame);
                    }
                    tx_len -= total_frame;
                }
            }
        }

        if ((pfds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
            break;
        }
        if (app_idx >= 0 && p->app_fd >= 0 &&
            (pfds[app_idx].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
            pthread_mutex_lock(&g_shim_lock);
            want_detach = (p->detach_requested && !p->detached_mcu);
            pthread_mutex_unlock(&g_shim_lock);
            if (want_detach) {
                detach_rfcomm_proxy_app_fd_on_thread(p, "app_hup_detach");
                tx_len = 0u;
                continue;
            }
            break;
        }
    }

done_buffers:
    free(rx_buf);
    free(tx_buf);
    free(inj_buf);

cleanup: {
    int notify_link_off = 0;
    int need_restart_adv = 0;
    int afd = -1;
    pthread_mutex_lock(&g_shim_lock);
    p->alive = 0;
    p->sc_confirmed = 0;
    p->detached_mcu = 0;
    p->detach_requested = 0;
    p->detached_since_ms = 0;
    afd = p->app_fd;
    p->app_fd = -1;
    p->dm_session_id = 0u;
    p->health_session_id = 0u;
    p->sports_session_id = 0u;
    p->oobe_session_id = 0u;
    memset(p->open_sessions, 0, sizeof(p->open_sessions));
    for (unsigned c = 0; c < 4u; ++c) {
        if (g_last_gwor_rfcomm_gen[c] == p->gen) {
            g_last_gwor_rfcomm_gen[c] = 0u;
        }
    }
    int any_rf_alive = any_rfcomm_link_confirmed_locked();
    if (g_rfcomm_ancs_active && !any_rf_alive) {
        g_rfcomm_ancs_active = 0;
        g_rfcomm_has_bt = 0;
        memset(g_rfcomm_bt_bda, 0, sizeof(g_rfcomm_bt_bda));
        if (g_aa15_ancs_conn_id < 0) {
            notify_link_off = 1;
        }
    }
    if (!any_rf_alive && g_aa15_ancs_conn_id < 0 && aa15_live_conn_count_locked() == 0u) {
        gw_oaf_pending_q_clear(&g_oaf_pending_q);
        g_oaf_pending_open_mask = 0u;
    }
    if (notify_link_off && g_bt_state_on && g_bb15_shadow_ready && g_has_bdaddr &&
        aa15_live_conn_count_locked() == 0u) {
        need_restart_adv = 1;
    }
    pthread_mutex_unlock(&g_shim_lock);

    int bfd = -1;
    pthread_mutex_lock(&p->tx_lock);
    p->tx_alive = 0;
    bfd = p->bt_fd;
    p->bt_fd = -1;
    pthread_mutex_unlock(&p->tx_lock);

    if (bfd >= 0) {
        close(bfd);
    }
    if (afd >= 0) {
        close(afd);
    }

    pthread_mutex_lock(&g_shim_lock);
    p->in_use = 0;
    pthread_mutex_unlock(&g_shim_lock);

    if (notify_link_off) {
        notify_dcc_oaf_link_state(0, 1);
    }
    if (need_restart_adv) {
        schedule_a319_bb15_adv_start("rfcomm_disconnect", 250, 0u);
    }
    ALOGI("RFCOMM OAF stream proxy closed (bb15=%d, link_off=%d, restart_adv=%d)",
          p->is_bb15, notify_link_off, need_restart_adv);
    return NULL;
}
}

static int spawn_oaf_rfcomm_stream_proxy(int bt_fd, int app_fd, int is_bb15,
                                         int has_connect_sig, const uint8_t* peer_bda) {
    gw_rfcomm_oaf_proxy_t* slot = NULL;
    uint64_t new_gen = 0u;
    int64_t now_ms = gw_monotonic_ms_now();
    pthread_mutex_lock(&g_shim_lock);
    for (unsigned i = 0; i < GW_MAX_RFCOMM_PROXIES; ++i) {
        gw_rfcomm_oaf_proxy_t* cand = &g_rfcomm_proxy_pool[i];
        if (!cand->lock_inited) {
            pthread_mutex_init(&cand->tx_lock, NULL);
            cand->ctrl_pipe[0] = -1;
            cand->ctrl_pipe[1] = -1;
            if (pipe(cand->ctrl_pipe) == 0) {
                for (int k = 0; k < 2; ++k) {
                    int fl = fcntl(cand->ctrl_pipe[k], F_GETFL, 0);
                    if (fl >= 0) (void)fcntl(cand->ctrl_pipe[k], F_SETFL, fl | O_NONBLOCK);
                    (void)fcntl(cand->ctrl_pipe[k], F_SETFD, FD_CLOEXEC);
                }
            }
            cand->lock_inited = 1;
            g_rfcomm_proxies[i] = cand;
        }
        if (!cand->in_use) {
            slot = cand;
            new_gen = ++g_rfcomm_proxy_gen;
            slot->in_use = 1;
            slot->alive = 0;
            slot->sc_confirmed = 0;
            slot->detached_mcu = (app_fd < 0) ? 1 : 0;
            slot->detach_requested = 0;
            slot->detached_since_ms = (app_fd < 0) ? now_ms : 0;
            slot->gen = new_gen;
            slot->is_bb15 = is_bb15;
            slot->has_connect_sig = has_connect_sig;
            slot->app_fd = app_fd;
            slot->dm_session_id = 0u;
            slot->health_session_id = 0u;
            slot->sports_session_id = 0u;
            slot->oobe_session_id = 0u;
            slot->dm_wm_seq = 0u;
            memset(slot->open_sessions, 0, sizeof(slot->open_sessions));
            rfcomm_drain_ctrl_pipe(slot->ctrl_pipe[0]);
            if (peer_bda) {
                memcpy(slot->bt_bda, peer_bda, 6u);
                slot->has_bt_bda = 1;
            } else {
                memset(slot->bt_bda, 0, 6u);
                slot->has_bt_bda = 0;
            }
            break;
        }
    }
    pthread_mutex_unlock(&g_shim_lock);

    if (!slot) {
        ALOGE("RFCOMM OAF proxy pool full (%u active)", (unsigned)GW_MAX_RFCOMM_PROXIES);
        return -1;
    }

    pthread_mutex_lock(&slot->tx_lock);
    slot->bt_fd = bt_fd;
    slot->tx_gen = new_gen;
    slot->tx_alive = 1;
    gw_bt_link_health_reset(&slot->link_health, now_ms);
    pthread_mutex_unlock(&slot->tx_lock);

    pthread_mutex_lock(&g_shim_lock);
    slot->alive = 1;
    pthread_mutex_unlock(&g_shim_lock);

    ensure_dm_bridge_started();

    pthread_t tid;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    int prc = pthread_create(&tid, &attr, oaf_rfcomm_stream_proxy_thread, slot);
    pthread_attr_destroy(&attr);
    if (prc != 0) {
        ALOGE("RFCOMM OAF stream proxy pthread_create failed rc=%d", prc);
        pthread_mutex_lock(&g_shim_lock);
        slot->alive = 0;
        pthread_mutex_unlock(&g_shim_lock);
        pthread_mutex_lock(&slot->tx_lock);
        slot->tx_alive = 0;
        slot->bt_fd = -1;
        pthread_mutex_unlock(&slot->tx_lock);
        pthread_mutex_lock(&g_shim_lock);
        slot->app_fd = -1;
        slot->in_use = 0;
        pthread_mutex_unlock(&g_shim_lock);
        return -1;
    }
    return 0;
}

typedef struct {
    int mux_fd;
    int orig_aa_fd;
    int shadow_bb_fd;
    int want_shadow_bb;
    int btsock_type;
    int btsock_flags;
    int calling_uid;
    uint8_t bb_uuid[16];
    btsock_listen_fn orig_listen_fn;
    unsigned shadow_retry_count;
    int64_t next_shadow_retry_ms;
} gw_rfcomm_accept_mux_t;

static int try_spawn_shadow_bb15_rfcomm_listener(btsock_listen_fn orig_fn, int type,
                                                 const uint8_t bb_uuid[16], int flags,
                                                 int calling_uid, unsigned attempt) {
    if (!orig_fn || !bb_uuid) {
        return -1;
    }
    int tmp_bb_fd = -1;
    int bb_rc = orig_fn(type, "OAF_MCU", bb_uuid, 0, &tmp_bb_fd, flags, calling_uid);
    if (bb_rc != 0 || tmp_bb_fd < 0) {
        ALOGW("Shadow OAF RFCOMM listener a49ebb15 listen() failed (attempt=%u, rc=%d, fd=%d)",
              attempt, bb_rc, tmp_bb_fd);
        return -1;
    }
    uint8_t bb_chan_bytes[4];
    const int read_to_ms = (attempt > 0u) ? 500 : 3000;
    if (rfcomm_read_exact(tmp_bb_fd, bb_chan_bytes, 4u, read_to_ms) != 0) {
        ALOGW("Shadow OAF RFCOMM listener a49ebb15 failed reading 4B channel (attempt=%u, fd=%d)",
              attempt, tmp_bb_fd);
        close(tmp_bb_fd);
        return -1;
    }
    int32_t bb_ch = (int32_t)((uint32_t)bb_chan_bytes[0] |
                              ((uint32_t)bb_chan_bytes[1] << 8) |
                              ((uint32_t)bb_chan_bytes[2] << 16) |
                              ((uint32_t)bb_chan_bytes[3] << 24));
    ALOGI("Spawned shadow OAF RFCOMM listener a49ebb15 (fd=%d, scn=%d, attempt=%u)",
          tmp_bb_fd, (int)bb_ch, attempt);
    return tmp_bb_fd;
}

static int send_accept_fd_with_signal(int mux_fd, const uint8_t* sig_buf,
                                      size_t sig_len, int pass_fd) {
    struct iovec iov;
    iov.iov_base = (void*)sig_buf;
    iov.iov_len = sig_len;

    union {
        struct cmsghdr cm;
        char control[CMSG_SPACE(sizeof(int))];
    } ctrl_un;
    memset(&ctrl_un, 0, sizeof(ctrl_un));

    struct msghdr msg;
    memset(&msg, 0, sizeof(msg));
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1u;
    msg.msg_control = ctrl_un.control;
    msg.msg_controllen = sizeof(ctrl_un.control);

    struct cmsghdr* cmsg = CMSG_FIRSTHDR(&msg);
    cmsg->cmsg_level = SOL_SOCKET;
    cmsg->cmsg_type = SCM_RIGHTS;
    cmsg->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(cmsg), &pass_fd, sizeof(int));

    for (;;) {
        ssize_t rc = sendmsg(mux_fd, &msg, MSG_NOSIGNAL);
        if (rc < 0 && errno == EINTR) {
            continue;
        }
        return (rc == (ssize_t)sig_len) ? 0 : -1;
    }
}

/*
 * Android HeyTap Health connects BOTH shadow a49ebb15 (MCU OAF) first to query
 * DM_WORK_MODE(35) -> SMART(1), and THEN connects a49eaa15 (AP OAF) in parallel
 * while keeping a49ebb15 open. HeyAccessory's BtServerListener/AccessoryMap can
 * only attach ONE Classic BT RFCOMM transport per phone MAC, so leaving a49ebb15
 * attached starves a49eaa15 of EPI Offer and causes 3x 30s pairing timeouts.
 *
 * Before handing a49eaa15 to HeyAccessory, detach any live shadow a49ebb15 proxy
 * for this peer from HeyAccessory (keeping its phone-side bt_fd open in detached
 * MCU-responder mode for DM_WORK_MODE(35) / health / ST/SC) and allow HeyAccessory's
 * ConnectionCore to release the old peer slot.
 */
static unsigned detach_rfcomm_bb15_for_aa15_handoff(const uint8_t* peer_bda) {
    uint64_t wait_gens[GW_MAX_RFCOMM_PROXIES];
    unsigned wait_cnt = 0u;
    int wake_fds[GW_MAX_RFCOMM_PROXIES];
    unsigned wake_cnt = 0u;

    pthread_mutex_lock(&g_shim_lock);
    for (unsigned i = 0; i < GW_MAX_RFCOMM_PROXIES; ++i) {
        gw_rfcomm_oaf_proxy_t* p = g_rfcomm_proxies[i];
        if (!p) {
            continue;
        }
        if (gw_rfcomm_proxy_needs_bb15_detach(p->in_use, p->alive, p->is_bb15,
                                              p->detached_mcu, p->app_fd,
                                              p->has_bt_bda, p->bt_bda, peer_bda)) {
            p->detach_requested = 1;
            wait_gens[wait_cnt++] = p->gen;
            if (p->ctrl_pipe[1] >= 0) {
                wake_fds[wake_cnt++] = p->ctrl_pipe[1];
            }
        }
    }
    pthread_mutex_unlock(&g_shim_lock);

    if (wait_cnt == 0u) {
        return 0u;
    }

    for (unsigned i = 0; i < wake_cnt; ++i) {
        rfcomm_wake_ctrl_pipe(wake_fds[i]);
    }

    int64_t t0 = gw_monotonic_ms_now();
    for (;;) {
        unsigned still_attached = 0u;
        pthread_mutex_lock(&g_shim_lock);
        for (unsigned k = 0; k < wait_cnt; ++k) {
            for (unsigned i = 0; i < GW_MAX_RFCOMM_PROXIES; ++i) {
                gw_rfcomm_oaf_proxy_t* p = g_rfcomm_proxies[i];
                if (p && p->in_use && p->alive && p->gen == wait_gens[k] &&
                    !p->detached_mcu && p->app_fd >= 0) {
                    still_attached++;
                }
            }
        }
        pthread_mutex_unlock(&g_shim_lock);
        if (still_attached == 0u) {
            break;
        }
        if ((gw_monotonic_ms_now() - t0) >= 1000LL) {
            ALOGW("Timed out waiting for %u shadow a49ebb15 proxy(ies) to detach for a49eaa15 handoff",
                  still_attached);
            break;
        }
        usleep(10000);
    }

    int64_t wait_ms = gw_monotonic_ms_now() - t0;
    ALOGI("Detached %u shadow a49ebb15 RFCOMM proxy(ies) for a49eaa15 handoff (wait=%lld ms; settling 250 ms)",
          wait_cnt, (long long)wait_ms);
    usleep(250000);
    return wait_cnt;
}

static int has_attached_rfcomm_aa15_for_peer(const uint8_t* peer_bda) {
    int found = 0;
    pthread_mutex_lock(&g_shim_lock);
    found = has_attached_rfcomm_aa15_for_peer_locked(peer_bda);
    pthread_mutex_unlock(&g_shim_lock);
    return found;
}

static int handle_rfcomm_listen_ready(int src_fd, int mux_fd, int is_bb15) {
    uint8_t sig_buf[64];
    struct iovec iov;
    iov.iov_base = sig_buf;
    iov.iov_len = sizeof(sig_buf);

    union {
        struct cmsghdr cm;
        char control[CMSG_SPACE(sizeof(int) * 2u)];
    } ctrl_un;
    memset(&ctrl_un, 0, sizeof(ctrl_un));

    struct msghdr msg;
    memset(&msg, 0, sizeof(msg));
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1u;
    msg.msg_control = ctrl_un.control;
    msg.msg_controllen = sizeof(ctrl_un.control);

    ssize_t n = -1;
    for (;;) {
        n = recvmsg(src_fd, &msg, 0);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        break;
    }
    if (n <= 0) {
        return -1;
    }

    int accepted_fd = -1;
    for (struct cmsghdr* cmsg = CMSG_FIRSTHDR(&msg);
         cmsg != NULL;
         cmsg = CMSG_NXTHDR(&msg, cmsg)) {
        if (cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_RIGHTS &&
            cmsg->cmsg_len >= CMSG_LEN(sizeof(int))) {
            int fds[2] = { -1, -1 };
            size_t payload_bytes = cmsg->cmsg_len - CMSG_LEN(0);
            size_t nfds = payload_bytes / sizeof(int);
            if (nfds > 2u) {
                nfds = 2u;
            }
            memcpy(fds, CMSG_DATA(cmsg), nfds * sizeof(int));
            accepted_fd = fds[0];
            for (size_t k = 1u; k < nfds; ++k) {
                if (fds[k] >= 0) {
                    close(fds[k]);
                }
            }
        }
    }

    if (accepted_fd < 0) {
        if (!is_bb15) {
            (void)rfcomm_write_all(mux_fd, sig_buf, (size_t)n);
        }
        return 0;
    }

    const uint8_t* peer_bda = (n >= 8) ? (sig_buf + 2u) : NULL;
    if (!is_bb15) {
        (void)detach_rfcomm_bb15_for_aa15_handoff(peer_bda);
    } else if (has_attached_rfcomm_aa15_for_peer(peer_bda)) {
        ALOGW("Shadow a49ebb15 RFCOMM arrived while a49eaa15 is already active; parking a49ebb15 in detached MCU-responder mode");
        if (spawn_oaf_rfcomm_stream_proxy(accepted_fd, -1, 1, 0, peer_bda) != 0) {
            close(accepted_fd);
        }
        return 0;
    }

    int sp[2] = { -1, -1 };
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sp) != 0) {
        /* Fallback: pass raw Fluoride client fd through untouched rather than dropping link. */
        (void)send_accept_fd_with_signal(mux_fd, sig_buf, (size_t)n, accepted_fd);
        close(accepted_fd);
        return 0;
    }

    if (spawn_oaf_rfcomm_stream_proxy(accepted_fd, sp[0], is_bb15, 0, peer_bda) != 0) {
        close(sp[0]);
        close(sp[1]);
        (void)send_accept_fd_with_signal(mux_fd, sig_buf, (size_t)n, accepted_fd);
        close(accepted_fd);
        return 0;
    }

    int src = send_accept_fd_with_signal(mux_fd, sig_buf, (size_t)n, sp[1]);
    close(sp[1]);
    if (src != 0) {
        ALOGE("RFCOMM accept mux sendmsg failed (bb15=%d)", is_bb15);
        return -1;
    }
    if (peer_bda) {
        ALOGI("Accepted OAF RFCOMM connection (%s, peer=%02X:%02X:%02X:%02X:%02X:%02X, sig=%zdB)",
              is_bb15 ? "shadow a49ebb15" : "a49eaa15",
              (unsigned)peer_bda[0], (unsigned)peer_bda[1], (unsigned)peer_bda[2],
              (unsigned)peer_bda[3], (unsigned)peer_bda[4], (unsigned)peer_bda[5], n);
    }
    return 0;
}

static void* oaf_rfcomm_accept_mux_thread(void* arg) {
    gw_rfcomm_accept_mux_t* mux = (gw_rfcomm_accept_mux_t*)arg;
    if (!mux) {
        return NULL;
    }
    ensure_dm_bridge_started();

    for (;;) {
        int poll_to = -1;
        if (mux->want_shadow_bb && mux->shadow_bb_fd < 0 &&
            mux->shadow_retry_count < GW_MAX_SHADOW_RFCOMM_RETRIES &&
            mux->orig_listen_fn != NULL) {
            int64_t now_ms = gw_monotonic_ms_now();
            if (mux->next_shadow_retry_ms <= now_ms) {
                mux->shadow_retry_count++;
                int new_fd = try_spawn_shadow_bb15_rfcomm_listener(
                    mux->orig_listen_fn, mux->btsock_type, mux->bb_uuid,
                    mux->btsock_flags, mux->calling_uid, mux->shadow_retry_count);
                if (new_fd >= 0) {
                    mux->shadow_bb_fd = new_fd;
                    mux->shadow_retry_count = 0u;
                    mux->next_shadow_retry_ms = 0;
                } else {
                    mux->next_shadow_retry_ms = gw_monotonic_ms_now() + 2000LL;
                }
            }
            if (mux->shadow_bb_fd < 0 &&
                mux->shadow_retry_count < GW_MAX_SHADOW_RFCOMM_RETRIES) {
                int64_t rem = mux->next_shadow_retry_ms - gw_monotonic_ms_now();
                poll_to = (rem > 50LL) ? (int)(rem > 5000LL ? 5000LL : rem) : 50;
            }
        }

        struct pollfd pfds[3];
        nfds_t nfds = 0u;

        pfds[nfds].fd = mux->mux_fd;
        pfds[nfds].events = POLLIN;
        pfds[nfds].revents = 0;
        nfds++;

        pfds[nfds].fd = mux->orig_aa_fd;
        pfds[nfds].events = POLLIN;
        pfds[nfds].revents = 0;
        nfds++;

        int bb_idx = -1;
        if (mux->shadow_bb_fd >= 0) {
            bb_idx = (int)nfds;
            pfds[nfds].fd = mux->shadow_bb_fd;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            nfds++;
        }

        int prc = poll(pfds, nfds, poll_to);
        if (prc < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (prc == 0) {
            continue;
        }

        /* Java closed BluetoothServerSocket -> close both Fluoride server fds to clean up SDP. */
        if ((pfds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
            break;
        }
        if ((pfds[0].revents & POLLIN) != 0) {
            uint8_t tmp[16];
            ssize_t r = recv(mux->mux_fd, tmp, sizeof(tmp), MSG_DONTWAIT);
            if (r == 0) {
                break;
            }
        }

        if ((pfds[1].revents & POLLIN) != 0) {
            if (handle_rfcomm_listen_ready(mux->orig_aa_fd, mux->mux_fd, 0) != 0) {
                break;
            }
        } else if ((pfds[1].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
            break;
        }

        if (bb_idx >= 0) {
            if ((pfds[bb_idx].revents & POLLIN) != 0) {
                if (handle_rfcomm_listen_ready(mux->shadow_bb_fd, mux->mux_fd, 1) != 0) {
                    ALOGW("Shadow OAF RFCOMM listener a49ebb15 accept failed; closing for retry (%u/%u)",
                          mux->shadow_retry_count, (unsigned)GW_MAX_SHADOW_RFCOMM_RETRIES);
                    close(mux->shadow_bb_fd);
                    mux->shadow_bb_fd = -1;
                    mux->next_shadow_retry_ms = gw_monotonic_ms_now() + 2000LL;
                }
            } else if ((pfds[bb_idx].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
                ALOGW("Shadow OAF RFCOMM listener a49ebb15 poll error (revents=0x%x); closing for retry (%u/%u)",
                      (unsigned)pfds[bb_idx].revents, mux->shadow_retry_count,
                      (unsigned)GW_MAX_SHADOW_RFCOMM_RETRIES);
                close(mux->shadow_bb_fd);
                mux->shadow_bb_fd = -1;
                mux->next_shadow_retry_ms = gw_monotonic_ms_now() + 2000LL;
            }
        }
    }

    if (mux->shadow_bb_fd >= 0) {
        close(mux->shadow_bb_fd);
    }
    if (mux->orig_aa_fd >= 0) {
        close(mux->orig_aa_fd);
    }
    if (mux->mux_fd >= 0) {
        close(mux->mux_fd);
    }
    ALOGI("OAF RFCOMM accept mux exited");
    free(mux);
    return NULL;
}

static int shim_btsock_listen(int type, const char* service_name,
                              const uint8_t* service_uuid, int channel,
                              int* sock_fd, int flags, int calling_uid) {
    btsock_listen_fn orig_fn = NULL;
    pthread_mutex_lock(&g_shim_lock);
    orig_fn = g_orig_btsock_listen;
    pthread_mutex_unlock(&g_shim_lock);

    if (!orig_fn) {
        return 1;
    }

    int is_le = 0;
    const int is_aa15 = (type == GW_BTSOCK_RFCOMM && sock_fd != NULL &&
                         is_oaf_rfcomm_aa15_uuid(service_uuid, &is_le));
    const int is_bb15 = (!is_aa15 && type == GW_BTSOCK_RFCOMM && sock_fd != NULL &&
                         is_oaf_rfcomm_bb15_uuid(service_uuid));
    if (!is_aa15 && !is_bb15) {
        return orig_fn(type, service_name, service_uuid, channel, sock_fd, flags, calling_uid);
    }

    int orig_fd = -1;
    int rc = orig_fn(type, service_name, service_uuid, channel, &orig_fd, flags, calling_uid);
    if (rc != 0 || orig_fd < 0) {
        return rc;
    }

    uint8_t aa_chan_bytes[4];
    if (rfcomm_read_exact(orig_fd, aa_chan_bytes, 4u, 5000) != 0) {
        ALOGE("shim_btsock_listen: failed to read initial 4B RFCOMM channel (fd=%d)", orig_fd);
        close(orig_fd);
        return 1;
    }

    int shadow_bb_fd = -1;
    uint8_t bb_uuid[16];
    memset(bb_uuid, 0, sizeof(bb_uuid));
    if (is_aa15) {
        memcpy(bb_uuid, service_uuid, 16u);
        bb_uuid[is_le ? 13u : 2u] = 0xbbu;
        shadow_bb_fd = try_spawn_shadow_bb15_rfcomm_listener(
            orig_fn, type, bb_uuid, flags, calling_uid, 0u);
    }

    int so_type = SOCK_STREAM;
    socklen_t slen = (socklen_t)sizeof(so_type);
    if (getsockopt(orig_fd, SOL_SOCKET, SO_TYPE, &so_type, &slen) != 0) {
        so_type = SOCK_STREAM;
    }

    int mux_pair[2] = { -1, -1 };
    gw_rfcomm_accept_mux_t* mux = (gw_rfcomm_accept_mux_t*)calloc(1u, sizeof(*mux));
    if (!mux || socketpair(AF_UNIX, so_type | SOCK_CLOEXEC, 0, mux_pair) != 0 ||
        rfcomm_write_all(mux_pair[0], aa_chan_bytes, 4u) != 0) {
        free(mux);
        if (mux_pair[0] >= 0) close(mux_pair[0]);
        if (mux_pair[1] >= 0) close(mux_pair[1]);
        if (shadow_bb_fd >= 0) close(shadow_bb_fd);
        close(orig_fd);
        return orig_fn(type, service_name, service_uuid, channel, sock_fd, flags, calling_uid);
    }

    mux->mux_fd = mux_pair[0];
    mux->orig_aa_fd = orig_fd;
    mux->shadow_bb_fd = shadow_bb_fd;
    mux->want_shadow_bb = is_aa15;
    mux->btsock_type = type;
    mux->btsock_flags = flags;
    mux->calling_uid = calling_uid;
    memcpy(mux->bb_uuid, bb_uuid, 16u);
    mux->orig_listen_fn = orig_fn;
    mux->shadow_retry_count = 0u;
    mux->next_shadow_retry_ms = (is_aa15 && shadow_bb_fd < 0)
                                    ? (gw_monotonic_ms_now() + 2000LL)
                                    : 0;

    pthread_t tid;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    int prc = pthread_create(&tid, &attr, oaf_rfcomm_accept_mux_thread, mux);
    pthread_attr_destroy(&attr);
    if (prc != 0) {
        ALOGE("shim_btsock_listen: mux pthread_create failed rc=%d", prc);
        free(mux);
        close(mux_pair[0]);
        close(mux_pair[1]);
        if (shadow_bb_fd >= 0) close(shadow_bb_fd);
        close(orig_fd);
        return 1;
    }

    *sock_fd = mux_pair[1];
    ALOGI("Wrapped OAF RFCOMM listener '%s' (aa_fd=%d, shadow_bb_fd=%d -> app_fd=%d)",
          service_name ? service_name : "?", orig_fd, shadow_bb_fd, *sock_fd);
    return 0;
}

static int shim_btsock_connect(const uint8_t* bd_addr, int type,
                               const uint8_t* uuid, int channel,
                               int* sock_fd, int flags, int calling_uid) {
    btsock_connect_fn orig_fn = NULL;
    pthread_mutex_lock(&g_shim_lock);
    orig_fn = g_orig_btsock_connect;
    pthread_mutex_unlock(&g_shim_lock);

    if (!orig_fn) {
        return 1;
    }

    const int is_aa15 = (type == GW_BTSOCK_RFCOMM && sock_fd != NULL &&
                         is_oaf_rfcomm_aa15_uuid(uuid, NULL));
    const int is_bb15 = (!is_aa15 && type == GW_BTSOCK_RFCOMM && sock_fd != NULL &&
                         is_oaf_rfcomm_bb15_uuid(uuid));
    if (!is_aa15 && !is_bb15) {
        return orig_fn(bd_addr, type, uuid, channel, sock_fd, flags, calling_uid);
    }

    int orig_fd = -1;
    int rc = orig_fn(bd_addr, type, uuid, channel, &orig_fd, flags, calling_uid);
    if (rc != 0 || orig_fd < 0) {
        return rc;
    }

    int sp[2] = { -1, -1 };
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sp) != 0) {
        *sock_fd = orig_fd;
        return 0;
    }

    if (spawn_oaf_rfcomm_stream_proxy(orig_fd, sp[0], is_bb15, 1, bd_addr) != 0) {
        close(sp[0]);
        close(sp[1]);
        *sock_fd = orig_fd;
        return 0;
    }

    *sock_fd = sp[1];
    ALOGI("Wrapped outbound OAF RFCOMM connect (bb15=%d, bt_fd=%d -> app_fd=%d)",
          is_bb15, orig_fd, *sock_fd);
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
    g_rfcomm_ancs_active = 0;
    memset(g_last_gwor_rfcomm_gen, 0, sizeof(g_last_gwor_rfcomm_gen));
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
    } else if (strcmp(profile_id, "socket") == 0) {
        const uint32_t* orig_sock = (const uint32_t*)res;
        uint32_t sz = orig_sock[0];
        if (sz >= 3u * sizeof(uint32_t) &&
            sz <= GW_MAX_BTSOCK_IFACE_WORDS * sizeof(uint32_t) &&
            (sz % sizeof(uint32_t)) == 0u &&
            orig_sock[GW_BTSOCK_SLOT_LISTEN] != 0u &&
            orig_sock[GW_BTSOCK_SLOT_CONNECT] != 0u) {
            pthread_mutex_lock(&g_shim_lock);
            if (!g_btsock_ready) {
                memset(g_btsock_iface, 0, sizeof(g_btsock_iface));
                memcpy(g_btsock_iface, orig_sock, sz);
                g_orig_btsock_listen =
                    (btsock_listen_fn)(uintptr_t)orig_sock[GW_BTSOCK_SLOT_LISTEN];
                g_orig_btsock_connect =
                    (btsock_connect_fn)(uintptr_t)orig_sock[GW_BTSOCK_SLOT_CONNECT];
                g_btsock_iface[GW_BTSOCK_SLOT_LISTEN] =
                    (uint32_t)(uintptr_t)&shim_btsock_listen;
                g_btsock_iface[GW_BTSOCK_SLOT_CONNECT] =
                    (uint32_t)(uintptr_t)&shim_btsock_connect;
                g_btsock_ready = 1;
            }
            pthread_mutex_unlock(&g_shim_lock);
            return g_btsock_iface;
        }
    } else if (strcmp(profile_id, "gatt") == 0) {
        const uint32_t* orig_gatt = (const uint32_t*)res;
        if (orig_gatt[0] == AOSP_GATT_IFACE_WORDS * sizeof(uint32_t)) {
            const uint32_t* orig_server =
                (const uint32_t*)(uintptr_t)orig_gatt[BT_GATT_IFACE_SLOT_SERVER];
            if (orig_server && orig_server[BT_GATTS_SLOT_ADD_SERVICE] != 0u) {
                pthread_mutex_lock(&g_shim_lock);
                if (orig_gatt[BT_GATT_IFACE_SLOT_ADVERTISER] != 0u) {
                    g_ble_advertiser =
                        (void*)(uintptr_t)orig_gatt[BT_GATT_IFACE_SLOT_ADVERTISER];
                }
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
