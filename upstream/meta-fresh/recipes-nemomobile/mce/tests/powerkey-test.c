/*
 * Presses the power key in mce's powerkey module, with its default actions and
 * the configuration of the watch.
 *
 * The compositor, the display and the rest of mce are replaced here.
 */
#include <dbus/dbus.h>

static void fake_cancel(DBusPendingCall *pc);
static void fake_unref(DBusPendingCall *pc);
static DBusMessage *fake_steal(DBusPendingCall *pc);
#define dbus_pending_call_cancel fake_cancel
#define dbus_pending_call_unref fake_unref
#define dbus_pending_call_steal_reply fake_steal
#include "powerkey.c"
#undef dbus_pending_call_cancel
#undef dbus_pending_call_unref
#undef dbus_pending_call_steal_reply

#include <stdarg.h>
#include <stdio.h>

/* ------------------------------------------------------------------------- *
 * D-Bus
 * ------------------------------------------------------------------------- */

static int pending_storage;
#define PENDING ((DBusPendingCall *)&pending_storage)

static DBusPendingCallNotifyFunction pending_cb; /* a question is open */
static int questions, refs, asked_timeout;
static bool send_fails;
static DBusMessage *answer;

static GString *log_;

static void note(const char *what)
{
    if( log_->len )
        g_string_append_c(log_, ' ');
    g_string_append(log_, what);
}

static void fake_cancel(DBusPendingCall *pc) { g_assert(pc == PENDING); pending_cb = 0; }
static void fake_unref(DBusPendingCall *pc) { g_assert(pc == PENDING); refs--; }
static DBusMessage *fake_steal(DBusPendingCall *pc)
{
    g_assert(pc == PENDING);
    return answer ? dbus_message_ref(answer) : 0;
}

gboolean dbus_send_ex2(const char *service, const char *path, const char *interface,
                       const char *name, DBusPendingCallNotifyFunction callback,
                       int timeout, void *user_data, DBusFreeFunction user_free,
                       DBusPendingCall **ppc, int first_arg_type, ...)
{
    (void)user_data; (void)user_free;
    g_assert_cmpstr(service, ==, "org.nemomobile.compositor");
    g_assert_cmpstr(path, ==, "/");
    g_assert_cmpstr(interface, ==, "org.nemomobile.compositor");
    g_assert_cmpstr(name, ==, "goHome");
    g_assert(!pending_cb && first_arg_type == DBUS_TYPE_INVALID);
    if( send_fails )
        return FALSE;
    note("ask");
    questions++, refs++;
    asked_timeout = timeout;
    pending_cb = callback;
    *ppc = PENDING;
    return TRUE;
}

static void reply(DBusMessage *msg)
{
    DBusPendingCallNotifyFunction cb = pending_cb;
    g_assert(cb);
    answer = msg;
    pending_cb = 0;
    cb(PENDING, 0);
    answer = 0;
    dbus_message_unref(msg);
}

static DBusMessage *question(void)
{
    DBusMessage *msg = dbus_message_new_method_call("a.b", "/", "a.b", "goHome");
    dbus_message_set_serial(msg, 1);
    return msg;
}

static void reply_bool(dbus_bool_t value)
{
    DBusMessage *req = question(), *rsp = dbus_message_new_method_return(req);
    dbus_message_append_args(rsp, DBUS_TYPE_BOOLEAN, &value, DBUS_TYPE_INVALID);
    dbus_message_unref(req);
    reply(rsp);
}

static void reply_error(const char *name)
{
    DBusMessage *req = question(), *rsp = dbus_message_new_error(req, name, "test");
    dbus_message_unref(req);
    reply(rsp);
}

static void reply_garbage(void)
{
    DBusMessage *req = question(), *rsp = dbus_message_new_method_return(req);
    const char *text = "yes";
    dbus_message_append_args(rsp, DBUS_TYPE_STRING, &text, DBUS_TYPE_INVALID);
    dbus_message_unref(req);
    reply(rsp);
}

gboolean dbus_send(const gchar *const service, const gchar *const path, const gchar *const interface,
                   const gchar *const name, DBusPendingCallNotifyFunction callback, int first_arg_type, ...)
{
    (void)service; (void)path; (void)interface; (void)callback; (void)first_arg_type;
    note(name);
    return TRUE;
}
gboolean dbus_send_message(DBusMessage *const msg) { (void)msg; return TRUE; }
DBusMessage *dbus_new_method_reply(DBusMessage *const msg) { (void)msg; return 0; }
void mce_dbus_handler_register_array(mce_dbus_handler_t *array) { (void)array; }
void mce_dbus_handler_unregister_array(mce_dbus_handler_t *array) { (void)array; }
const char *mce_dbus_get_message_sender_ident(DBusMessage *msg) { (void)msg; return "test"; }
DBusConnection *dbus_connection_get(void) { return 0; }

/* ------------------------------------------------------------------------- *
 * the rest of mce
 * ------------------------------------------------------------------------- */

void common_on_proximity_schedule(const char *srce, GDestroyNotify func, gpointer aptr)
{
    (void)srce;
    func(aptr);
}
void common_on_proximity_cancel(const char *srce, GDestroyNotify func, gpointer aptr) { (void)srce; (void)func; (void)aptr; }
void mce_dsme_request_powerup(void) { note("powerup"); }
void mce_dsme_request_normal_shutdown(void) { note("shutdown"); }
submode_t mce_get_submode_int32(void) { return MCE_SUBMODE_NORMAL; }
void mce_tklock_unblank(display_state_t state) { (void)state; note("unblank"); }

void mce_setting_track_int(const gchar *key, gint *val, gint def, GConfClientNotifyFunc cb, guint *id)
{
    (void)key; (void)cb; (void)id;
    *val = def;
}
void mce_setting_track_string(const gchar *key, gchar **val, const gchar *def, GConfClientNotifyFunc cb, guint *id)
{
    (void)key; (void)cb; (void)id;
    *val = g_strdup(def);
}
gboolean mce_setting_set_string(const gchar *key, const gchar *val) { (void)key; (void)val; return TRUE; }
void mce_setting_notifier_remove(guint id) { (void)id; }
gint gconf_value_get_int(const GConfValue *v) { (void)v; return 0; }
const gchar *gconf_value_get_string(const GConfValue *v) { (void)v; return 0; }
GConfValue *gconf_entry_get_value(const GConfEntry *e) { (void)e; return 0; }

NgfClient *ngf_client_create(NgfTransport t, ...) { (void)t; return (NgfClient *)&pending_storage; }
void ngf_client_destroy(NgfClient *c) { (void)c; }
void ngf_client_set_callback(NgfClient *c, NgfCallback cb, void *d) { (void)c; (void)cb; (void)d; }
uint32_t ngf_client_play_event(NgfClient *c, const char *e, NgfProplist *p) { (void)c; (void)p; note(e); return 1; }
const gchar *gconf_entry_get_key(const GConfEntry *e) { (void)e; return 0; }
const char *evdev_get_event_code_name(int type, int code) { (void)type; (void)code; return ""; }
const char *evdev_get_event_type_name(int type) { (void)type; return ""; }
void mce_wakelock_obtain(const char *name, int ms) { (void)name; (void)ms; }
void mce_wakelock_release(const char *name) { (void)name; }
void mce_abort(void) { abort(); }

/* ------------------------------------------------------------------------- *
 * the display
 * ------------------------------------------------------------------------- */

static void display(display_state_t state)
{
    datapipe_exec_full(&display_state_next_pipe, GINT_TO_POINTER(state));
    datapipe_exec_full(&display_state_curr_pipe, GINT_TO_POINTER(state));
}

static void request_cb(gconstpointer data)
{
    display_state_t state = GPOINTER_TO_INT(data);
    note(state == MCE_DISPLAY_LPM_ON ? "blank" : state == MCE_DISPLAY_ON ? "on" : "off");
    display(state);
}
static void tklock_cb(gconstpointer data) { (void)data; note("tklock"); }
static void activity_cb(gconstpointer data) { note(GPOINTER_TO_INT(data) ? "inactivity" : "activity"); }

static datapipe_handler_t handlers[] = {
    { .datapipe = &display_state_request_pipe, .output_cb = request_cb },
    { .datapipe = &tklock_request_pipe, .output_cb = tklock_cb },
    { .datapipe = &inactivity_event_pipe, .output_cb = activity_cb },
    { .datapipe = 0 }
};
static datapipe_bindings_t bindings = { .module = "test", .handlers = handlers };

/* ------------------------------------------------------------------------- *
 * keys
 * ------------------------------------------------------------------------- */

#define LONG_DELAY   160
#define DOUBLE_DELAY 80

static void wait_ms(int ms)
{
    gint64 end = g_get_monotonic_time() + ms * 1000;
    while( g_get_monotonic_time() < end ) {
        g_main_context_iteration(0, FALSE);
        g_usleep(1000);
    }
}

static void event(datapipe_t *pipe, int code, int value)
{
    struct input_event ev = { .type = EV_KEY, .code = code, .value = value };
    struct input_event *evp = &ev;
    datapipe_exec_full(pipe, &evp);
}

static void down(void) { wait_ms(55); event(&keypress_event_pipe, KEY_POWER, 1); }
static void up(void)   { event(&keypress_event_pipe, KEY_POWER, 0); }
static void press(void) { down(); up(); }
static void palm(void)
{
    wait_ms(55);
    event(&touchscreen_event_pipe, KEY_SLEEP, 1);
    event(&touchscreen_event_pipe, KEY_SLEEP, 0);
}
static void settle(void) { wait_ms(DOUBLE_DELAY + 20); }

static int checks, failures;

static void begin(display_state_t state)
{
    settle();
    g_assert(!pending_cb);
    g_assert_cmpint(refs, ==, 0);
    display(state);
    send_fails = false;
    ngf_event_id = 0;
    g_string_truncate(log_, 0);
}

static void expect(const char *name, const char *want)
{
    checks++;
    if( strcmp(log_->str, want) ) {
        failures++;
        printf("not ok %s: \"%s\", not \"%s\"\n", name, log_->str, want);
    }
    else
        printf("ok %s: %s\n", name, *want ? want : "nothing");
}

int main(void)
{
    log_ = g_string_new(0);
    mce_log_set_verbosity(LL_NONE);
    mce_datapipe_init();
    g_assert(mce_conf_init());
    mce_datapipe_init_bindings(&bindings);
    g_assert(mce_powerkey_init());
    wait_ms(20);
    g_assert(pwrkey_home_first);
    pwrkey_long_press_delay = LONG_DELAY;
    pwrkey_double_press_delay = DOUBLE_DELAY;
    pwrkey_stm_enable_mode = PWRKEY_ENABLE_ALWAYS;
    datapipe_exec_full(&system_state_pipe, GINT_TO_POINTER(MCE_SYSTEM_STATE_USER));
    datapipe_exec_full(&devicelock_service_state_pipe, GINT_TO_POINTER(SERVICE_STATE_STOPPED));
    ngf_dbus_con = (DBusConnection *)&pending_storage;
    datapipe_exec_full(&ngfd_service_state_pipe, GINT_TO_POINTER(SERVICE_STATE_RUNNING));
    ngf_client_hnd = (NgfClient *)&pending_storage;

    begin(MCE_DISPLAY_ON);
    press(); reply_bool(TRUE); settle();
    expect("page: home", "ask activity");
    g_assert_cmpint(asked_timeout, ==, PWRKEY_HOME_TIMEOUT);
    g_assert(pwrkey_home_mask == 0 || !pwrkey_double_press_timer_pending());

    begin(MCE_DISPLAY_ON);
    press(); reply_bool(FALSE); settle();
    expect("watchface: blank", "ask blank tklock");

    begin(MCE_DISPLAY_DIM);
    press(); reply_bool(TRUE); settle();
    expect("dimmed page: home and undimmed", "ask activity");

    begin(MCE_DISPLAY_ON);
    press(); reply_error(DBUS_ERROR_SERVICE_UNKNOWN); settle();
    expect("launcher restarts: blank", "ask blank tklock");

    begin(MCE_DISPLAY_ON);
    press(); reply_error(DBUS_ERROR_UNKNOWN_METHOD); settle();
    expect("older launcher: blank", "ask blank tklock");

    begin(MCE_DISPLAY_ON);
    press(); settle(); reply_error(DBUS_ERROR_NO_REPLY); settle();
    expect("launcher hangs: blank after the timeout", "ask blank tklock");

    begin(MCE_DISPLAY_ON);
    press(); reply_garbage(); settle();
    expect("wrong answer: blank", "ask blank tklock");

    begin(MCE_DISPLAY_ON);
    send_fails = true;
    press(); settle();
    expect("no bus: blank", "blank tklock");

    begin(MCE_DISPLAY_ON);
    press(); settle(); press(); settle();
    expect("launcher hangs, pressed again: blank at once", "ask blank tklock");
    g_assert(!pending_cb);

    begin(MCE_DISPLAY_ON);
    press(); press(); settle();
    expect("launcher hangs, double press", "ask blank tklock pwrkey");
    g_assert(!pending_cb);

    begin(MCE_DISPLAY_ON);
    press(); reply_bool(TRUE); press(); settle();
    expect("page, double press: blank as before", "ask activity blank tklock pwrkey");

    begin(MCE_DISPLAY_ON);
    press(); reply_bool(FALSE); press(); settle();
    expect("watchface, double press: as before", "ask blank tklock pwrkey");

    begin(MCE_DISPLAY_ON);
    press(); reply_bool(TRUE); settle();
    press(); reply_bool(FALSE); settle();
    expect("page, two presses: home, blank", "ask activity ask blank tklock");

    begin(MCE_DISPLAY_ON);
    press(); reply_bool(TRUE); settle();
    press(); reply_bool(TRUE); settle();
    press(); press(); settle();
    expect("no actions left over", "ask activity ask activity ask blank tklock pwrkey");

    begin(MCE_DISPLAY_ON);
    down(); wait_ms(LONG_DELAY + 20); up(); settle();
    expect("long press: as before", "shutdown");

    begin(MCE_DISPLAY_LPM_ON);
    press(); settle();
    expect("AOD: only on", "unblank");

    begin(MCE_DISPLAY_OFF);
    press(); settle();
    expect("off: only on", "unblank");

    begin(MCE_DISPLAY_POWER_DOWN);
    press(); settle();
    expect("going off: as before", "unblank");

    begin(MCE_DISPLAY_POWER_UP);
    press(); settle();
    expect("going on: as before", "unblank");

    begin(MCE_DISPLAY_ON);
    down(); display(MCE_DISPLAY_LPM_ON); up(); settle();
    expect("off while held down: as before", "blank tklock");

    begin(MCE_DISPLAY_ON);
    press(); display(MCE_DISPLAY_LPM_ON);
    g_assert(!pending_cb);
    press(); settle();
    expect("off while asked, pressed at once", "ask pwrkey");

    begin(MCE_DISPLAY_ON);
    press(); settle(); display(MCE_DISPLAY_LPM_ON); press(); display(MCE_DISPLAY_ON); settle();
    g_assert(!pending_cb);
    expect("off while asked: only on", "ask unblank");

    begin(MCE_DISPLAY_ON);
    press(); settle(); palm(); settle(); press(); display(MCE_DISPLAY_ON); settle();
    g_assert(!pending_cb);
    expect("palm while asked: only on", "ask blank tklock unblank");

    begin(MCE_DISPLAY_ON);
    palm(); settle();
    expect("palm: blank as before", "blank tklock");

    begin(MCE_DISPLAY_ON);
    palm(); settle(); display(MCE_DISPLAY_ON); press(); reply_bool(TRUE); settle();
    expect("key after palm", "blank tklock ask activity");

    begin(MCE_DISPLAY_ON);
    palm(); display(MCE_DISPLAY_ON); palm(); settle();
    expect("two palms: no double press", "blank tklock blank tklock");

    begin(MCE_DISPLAY_ON);
    press(); reply_bool(TRUE); palm(); settle();
    expect("key and palm: no double press", "ask activity blank tklock");

    begin(MCE_DISPLAY_ON);
    palm(); display(MCE_DISPLAY_ON); press(); reply_bool(TRUE); settle();
    expect("palm and key: no double press", "blank tklock ask activity");

    begin(MCE_DISPLAY_ON);
    palm(); display(MCE_DISPLAY_ON); press(); reply_bool(TRUE); press(); settle();
    expect("palm and two presses: double press", "blank tklock ask activity blank tklock pwrkey");

    begin(MCE_DISPLAY_ON);
    press(); palm(); settle();
    g_assert(!pending_cb);
    expect("palm while asked, at once: blank", "ask blank tklock");

    /* a double press that starts something, as asteroid-assist's configuration */
    pwrkey_actions_parse(&pwrkey_actions_from_display_on,
                         "blank,tklock", "blank,tklock,unblank,tkunlock,dbus1", "shutdown");
    pwrkey_actions_parse(&pwrkey_actions_from_display_off,
                         "unblank", "unblank,tkunlock,dbus1", "");

    begin(MCE_DISPLAY_ON);
    press(); reply_bool(TRUE); settle();
    expect("assist, page, one press: home, as before", "ask activity");

    begin(MCE_DISPLAY_ON);
    press(); reply_bool(FALSE); settle();
    expect("assist, watchface, one press: blank, as before", "ask blank tklock");

    begin(MCE_DISPLAY_LPM_ON);
    press(); settle();
    expect("assist, AOD, one press: only on", "unblank");

    begin(MCE_DISPLAY_ON);
    press(); reply_bool(TRUE); press(); settle();
    expect("assist, page, double press", "ask activity blank tklock unblank power_button_trigger");

    begin(MCE_DISPLAY_ON);
    press(); reply_bool(FALSE); press(); settle();
    expect("assist, watchface, double press", "ask blank tklock unblank power_button_trigger");

    begin(MCE_DISPLAY_ON);
    press(); press(); settle();
    expect("assist, launcher hangs, double press", "ask blank tklock unblank power_button_trigger");

    begin(MCE_DISPLAY_LPM_ON);
    press(); press(); settle();
    expect("assist, AOD, double press", "unblank power_button_trigger");

    begin(MCE_DISPLAY_OFF);
    press(); press(); settle();
    expect("assist, off, double press", "unblank power_button_trigger");

    begin(MCE_DISPLAY_ON);
    palm(); display(MCE_DISPLAY_ON); palm(); settle();
    expect("assist, two palms: not started", "blank tklock blank tklock");

    begin(MCE_DISPLAY_ON);
    press(); reply_bool(TRUE); palm(); settle();
    expect("assist, key and palm: not started", "ask activity blank tklock");

    begin(MCE_DISPLAY_ON);
    palm(); display(MCE_DISPLAY_ON); press(); reply_bool(TRUE); settle();
    expect("assist, palm and key: not started", "blank tklock ask activity");

    pwrkey_setting_sanitize_action_masks();

    datapipe_exec_full(&alarm_ui_state_pipe, GINT_TO_POINTER(MCE_ALARM_UI_RINGING_INT32));
    begin(MCE_DISPLAY_ON);
    press(); settle();
    expect("alarm: feedback only, as before", MCE_ALARM_UI_FEEDBACK_SIG);
    datapipe_exec_full(&alarm_ui_state_pipe, GINT_TO_POINTER(MCE_ALARM_UI_OFF_INT32));

    begin(MCE_DISPLAY_ON);
    pwrkey_home_first = false;
    press(); settle(); display(MCE_DISPLAY_ON); press(); press(); settle();
    expect("not configured: as upstream", "blank tklock blank tklock pwrkey");
    pwrkey_home_first = true;

    begin(MCE_DISPLAY_ON);
    press();
    ngf_dbus_con = 0;
    mce_powerkey_exit();
    g_assert(!pending_cb && refs == 0);

    printf("%d of %d passed\n", checks - failures, checks);
    return failures != 0;
}
