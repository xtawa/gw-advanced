/*
 * Runs mce's battery-udev module against a power_supply tree in a directory,
 * with the supplies of the watch and 60-fresh.ini.
 *
 * libudev and the rest of mce are replaced here. As on the watch, only the
 * battery sends events.
 */
#include "modules/battery-udev.c"

#include <glib/gstdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* ------------------------------------------------------------------------- *
 * libudev
 * ------------------------------------------------------------------------- */

static const char *tree;
static int event_pipe[2];

struct udev_list_entry { char *name, *value; struct udev_list_entry *next; };
struct udev_device { char *path, *name; const char *action; struct udev_list_entry *props; };
struct udev { int unused; };
struct udev_monitor { int unused; };
struct udev_enumerate { struct udev_list_entry *list; };

static struct udev udev_object;
static struct udev_monitor monitor_object;

static struct udev_list_entry *list_add(struct udev_list_entry *list, const char *name, const char *value)
{
    struct udev_list_entry *entry = g_new0(struct udev_list_entry, 1);
    entry->name = g_strdup(name);
    entry->value = g_strdup(value);
    entry->next = list;
    return entry;
}

static void list_free(struct udev_list_entry *list)
{
    while( list ) {
        struct udev_list_entry *next = list->next;
        g_free(list->name);
        g_free(list->value);
        g_free(list);
        list = next;
    }
}

struct udev *udev_new(void) { return &udev_object; }
struct udev *udev_unref(struct udev *udev) { (void)udev; return 0; }

struct udev_list_entry *udev_list_entry_get_next(struct udev_list_entry *entry) { return entry->next; }
const char *udev_list_entry_get_name(struct udev_list_entry *entry) { return entry->name; }
const char *udev_list_entry_get_value(struct udev_list_entry *entry) { return entry->value; }

struct udev_enumerate *udev_enumerate_new(struct udev *udev)
{
    (void)udev;
    return g_new0(struct udev_enumerate, 1);
}

int udev_enumerate_add_match_subsystem(struct udev_enumerate *self, const char *subsystem)
{
    (void)self;
    g_assert_cmpstr(subsystem, ==, "power_supply");
    return 0;
}

int udev_enumerate_scan_devices(struct udev_enumerate *self)
{
    GDir *dir = g_dir_open(tree, 0, 0);
    g_assert_nonnull(dir);
    for( const char *name; (name = g_dir_read_name(dir)); ) {
        gchar *path = g_build_filename(tree, name, NULL);
        self->list = list_add(self->list, path, 0);
        g_free(path);
    }
    g_dir_close(dir);
    return 0;
}

struct udev_list_entry *udev_enumerate_get_list_entry(struct udev_enumerate *self) { return self->list; }

struct udev_enumerate *udev_enumerate_unref(struct udev_enumerate *self)
{
    list_free(self->list);
    g_free(self);
    return 0;
}

struct udev_device *udev_device_new_from_syspath(struct udev *udev, const char *path)
{
    (void)udev;
    gchar *file = g_build_filename(path, "uevent", NULL);
    gchar *text = 0;
    g_assert_true(g_file_get_contents(file, &text, 0, 0));
    g_free(file);

    struct udev_device *dev = g_new0(struct udev_device, 1);
    dev->path = g_strdup(path);
    dev->name = g_path_get_basename(path);
    dev->props = list_add(0, "SUBSYSTEM", "power_supply");
    gchar **lines = g_strsplit(text, "\n", -1);
    for( gchar **line = lines; *line; ++line ) {
        char *value = strchr(*line, '=');
        if( value ) {
            *value++ = 0;
            dev->props = list_add(dev->props, *line, value);
        }
    }
    g_strfreev(lines);
    g_free(text);
    return dev;
}

const char *udev_device_get_sysname(struct udev_device *dev) { return dev->name; }
const char *udev_device_get_syspath(struct udev_device *dev) { return dev->path; }
const char *udev_device_get_action(struct udev_device *dev) { return dev->action; }
struct udev_list_entry *udev_device_get_properties_list_entry(struct udev_device *dev) { return dev->props; }

struct udev_device *udev_device_unref(struct udev_device *dev)
{
    list_free(dev->props);
    g_free(dev->path);
    g_free(dev->name);
    g_free(dev);
    return 0;
}

struct udev_monitor *udev_monitor_new_from_netlink(struct udev *udev, const char *name)
{
    (void)udev; (void)name;
    return &monitor_object;
}

int udev_monitor_filter_add_match_subsystem_devtype(struct udev_monitor *self, const char *subsystem, const char *type)
{
    (void)self; (void)subsystem; (void)type;
    return 0;
}

int udev_monitor_enable_receiving(struct udev_monitor *self) { (void)self; return 0; }
int udev_monitor_get_fd(struct udev_monitor *self) { (void)self; return event_pipe[0]; }
struct udev_monitor *udev_monitor_unref(struct udev_monitor *self) { (void)self; return 0; }

struct udev_device *udev_monitor_receive_device(struct udev_monitor *self)
{
    (void)self;
    char byte;
    g_assert_cmpint(read(event_pipe[0], &byte, 1), ==, 1);
    gchar *path = g_build_filename(tree, "battery", NULL);
    struct udev_device *dev = udev_device_new_from_syspath(0, path);
    dev->action = "change";
    g_free(path);
    return dev;
}

/* ------------------------------------------------------------------------- *
 * mce
 * ------------------------------------------------------------------------- */

guint mce_io_add_watch(int fd, bool close_on_unref, GIOCondition cnd, GIOFunc cb, gpointer aptr)
{
    GIOChannel *channel = g_io_channel_unix_new(fd);
    g_io_channel_set_close_on_unref(channel, close_on_unref);
    guint id = g_io_add_watch(channel, cnd, cb, aptr);
    g_io_channel_unref(channel);
    return id;
}

const char *mce_io_condition_repr(GIOCondition cnd) { (void)cnd; return "?"; }

void mce_wakelock_obtain(const char *name, int duration) { (void)name; (void)duration; }
void mce_wakelock_release(const char *name) { (void)name; }

void mce_dbus_handler_register_array(mce_dbus_handler_t *array) { (void)array; }
void mce_dbus_handler_unregister_array(mce_dbus_handler_t *array) { (void)array; }

void mce_abort(void) { abort(); }

const char *evdev_get_event_code_name(int type, int code) { (void)type; (void)code; return "?"; }
const char *evdev_get_event_type_name(int type) { (void)type; return "?"; }

static int charger_changes;
static int full_reports;

static void charger_state_cb(gconstpointer data)
{
    (void)data;
    charger_changes++;
}

static void battery_status_cb(gconstpointer data)
{
    if( GPOINTER_TO_INT(data) == BATTERY_STATUS_FULL )
        full_reports++;
}

static datapipe_handler_t handlers[] =
{
    { .datapipe = &charger_state_pipe, .output_cb = charger_state_cb },
    { .datapipe = &battery_status_pipe, .output_cb = battery_status_cb },
    { .datapipe = 0 }
};

static datapipe_bindings_t bindings = { .module = "test", .handlers = handlers };

/* ------------------------------------------------------------------------- *
 * The tree: what the kernel shows on the watch
 * ------------------------------------------------------------------------- */

/* ONLINE of wpc and battery is the type of the charger. */
enum { NO_CHARGER = 1, PAD = 10, SAMSUNG_PAD = 11, INCOMPATIBLE_PAD = 14 };

static void __attribute__((format(printf, 2, 3))) supply(const char *name, const char *format, ...)
{
    gchar *dir = g_build_filename(tree, name, NULL);
    gchar *file = g_build_filename(dir, "uevent", NULL);
    va_list args;
    va_start(args, format);
    gchar *props = g_strdup_vprintf(format, args);
    va_end(args);
    gchar *text = g_strdup_printf("POWER_SUPPLY_NAME=%s\n%s", name, props);
    g_mkdir_with_parents(dir, 0755);
    g_assert_true(g_file_set_contents(file, text, -1, 0));
    g_free(text);
    g_free(props);
    g_free(file);
    g_free(dir);
}

static void kernel(int cable, const char *status, int capacity)
{
    supply("ac", "POWER_SUPPLY_ONLINE=0\n");
    supply("usb", "POWER_SUPPLY_ONLINE=0\n");
    supply("s2mpw03-charger", "%s", "");
    supply("s2mpw03-fuelgauge", "%s", "");
    supply("wireless", "POWER_SUPPLY_ONLINE=%d\nPOWER_SUPPLY_PRESENT=1\n", cable >= PAD);
    supply("wpc", "POWER_SUPPLY_ONLINE=%d\n", cable);
    supply("battery", "POWER_SUPPLY_STATUS=%s\nPOWER_SUPPLY_HEALTH=Good\nPOWER_SUPPLY_PRESENT=1\n"
           "POWER_SUPPLY_ONLINE=%d\nPOWER_SUPPLY_CAPACITY=%d\n", status, cable, capacity);
}

/* ------------------------------------------------------------------------- *
 * Tests
 * ------------------------------------------------------------------------- */

static gboolean stop_cb(gpointer loop)
{
    g_main_loop_quit(loop);
    return G_SOURCE_REMOVE;
}

/* Longer than the refresh that follows an event and the evaluation after it */
static void settle(void)
{
    GMainLoop *loop = g_main_loop_new(0, FALSE);
    g_timeout_add(2 * (DEVICES_REFRESH_DELAY + BATTERY_REEVALUATE_DELAY), stop_cb, loop);
    g_main_loop_run(loop);
    g_main_loop_unref(loop);
}

static void start(int cable, const char *status, int capacity)
{
    kernel(cable, status, capacity);
    g_assert_null(g_module_check_init(0));
    settle();
    charger_changes = 0;
    full_reports = 0;
}

static void event(int cable, const char *status, int capacity)
{
    kernel(cable, status, capacity);
    g_assert_cmpint(write(event_pipe[1], "", 1), ==, 1);
    settle();
}

static void stop(void)
{
    g_module_unload(0);
}

#define check(charger, type, state, status, level) G_STMT_START { \
    g_assert_cmpstr(charger_state_repr(datapipe_get_gint(charger_state_pipe)), ==, charger_state_repr(charger)); \
    g_assert_cmpstr(charger_type_repr(datapipe_get_gint(charger_type_pipe)), ==, charger_type_repr(type)); \
    g_assert_cmpstr(battery_state_repr(datapipe_get_gint(battery_state_pipe)), ==, battery_state_repr(state)); \
    g_assert_cmpstr(battery_status_repr(datapipe_get_gint(battery_status_pipe)), ==, battery_status_repr(status)); \
    g_assert_cmpint(datapipe_get_gint(battery_level_pipe), ==, level); \
} G_STMT_END

#define check_on(state, status, level) \
    check(CHARGER_STATE_ON, CHARGER_TYPE_WIRELESS, state, status, level)
#define check_off(level) \
    check(CHARGER_STATE_OFF, CHARGER_TYPE_NONE, BATTERY_STATE_DISCHARGING, BATTERY_STATUS_OK, level)

static void test_off(void)
{
    start(NO_CHARGER, "Discharging", 64);
    check_off(64);
    event(NO_CHARGER, "Discharging", 63);
    check_off(63);
    g_assert_cmpint(charger_changes, ==, 0);
    stop();
}

static void test_on(void)
{
    start(SAMSUNG_PAD, "Charging", 64);
    check_on(BATTERY_STATE_CHARGING, BATTERY_STATUS_OK, 64);
    stop();
}

static void test_on_and_off(void)
{
    static const int pads[] = { PAD, SAMSUNG_PAD };
    for( size_t i = 0; i < G_N_ELEMENTS(pads); ++i ) {
        start(NO_CHARGER, "Discharging", 64);
        event(pads[i], "Charging", 64);
        check_on(BATTERY_STATE_CHARGING, BATTERY_STATUS_OK, 64);
        event(NO_CHARGER, "Discharging", 64);
        check_off(64);
        g_assert_cmpint(charger_changes, ==, 2);
        stop();
    }
}

static void test_full(void)
{
    start(SAMSUNG_PAD, "Charging", 99);
    event(SAMSUNG_PAD, "Full", 100);
    check_on(BATTERY_STATE_FULL, BATTERY_STATUS_FULL, 100);
    g_assert_cmpint(charger_changes, ==, 0);
    event(SAMSUNG_PAD, "Charging", 99);
    check_on(BATTERY_STATE_FULL, BATTERY_STATUS_FULL, 99);
    event(SAMSUNG_PAD, "Full", 100);
    event(NO_CHARGER, "Discharging", 100);
    check_off(100);
    g_assert_cmpint(charger_changes, ==, 1);
    g_assert_cmpint(full_reports, ==, 1);
    stop();
}

/* The limit keeps the watch on the pad without charging it. */
static void test_limit(void)
{
    static const int limits[] = { 80, 85, 90, 95 };
    for( size_t i = 0; i < G_N_ELEMENTS(limits); ++i ) {
        int limit = limits[i];
        start(SAMSUNG_PAD, "Charging", limit - 1);
        event(SAMSUNG_PAD, "Not charging", limit);
        check_on(BATTERY_STATE_NOT_CHARGING, BATTERY_STATUS_OK, limit);
        event(SAMSUNG_PAD, "Not charging", limit - 4);
        check_on(BATTERY_STATE_NOT_CHARGING, BATTERY_STATUS_OK, limit - 4);
        event(SAMSUNG_PAD, "Charging", limit - 5);
        check_on(BATTERY_STATE_CHARGING, BATTERY_STATUS_OK, limit - 5);
        event(SAMSUNG_PAD, "Not charging", limit);
        g_assert_cmpint(charger_changes, ==, 0);
        event(NO_CHARGER, "Discharging", limit);
        check_off(limit);
        g_assert_cmpint(charger_changes, ==, 1);
        g_assert_cmpint(full_reports, ==, 0);
        stop();
    }
}

/* On the pad above the limit: the kernel charges until it looks at the limit. */
static void test_above_limit(void)
{
    start(NO_CHARGER, "Discharging", 96);
    event(SAMSUNG_PAD, "Charging", 96);
    event(SAMSUNG_PAD, "Not charging", 96);
    check_on(BATTERY_STATE_NOT_CHARGING, BATTERY_STATUS_OK, 96);
    event(NO_CHARGER, "Discharging", 96);
    check_off(96);
    g_assert_cmpint(full_reports, ==, 0);
    stop();
}

/* A limit set on a full battery */
static void test_limit_when_full(void)
{
    start(SAMSUNG_PAD, "Full", 100);
    event(SAMSUNG_PAD, "Not charging", 100);
    check_on(BATTERY_STATE_NOT_CHARGING, BATTERY_STATUS_OK, 100);
    stop();
}

/* Off the pad at a capacity that mce would take for full */
static void test_off_when_almost_full(void)
{
    start(SAMSUNG_PAD, "Charging", 96);
    event(NO_CHARGER, "Discharging", 96);
    check_off(96);
    g_assert_cmpint(full_reports, ==, 0);
    stop();
}

/* mce starts with the limit already reached. */
static void test_limit_at_start(void)
{
    start(SAMSUNG_PAD, "Not charging", 90);
    check_on(BATTERY_STATE_NOT_CHARGING, BATTERY_STATUS_OK, 90);
    stop();
}

/* Only ONLINE of the battery changes: its status is the same on the pad. */
static void test_same_status(void)
{
    start(SAMSUNG_PAD, "Discharging", 64);
    check(CHARGER_STATE_ON, CHARGER_TYPE_WIRELESS, BATTERY_STATE_DISCHARGING, BATTERY_STATUS_OK, 64);
    event(NO_CHARGER, "Discharging", 64);
    check_off(64);
    stop();
}

static void test_incompatible_pad(void)
{
    start(NO_CHARGER, "Discharging", 64);
    event(INCOMPATIBLE_PAD, "Not charging", 64);
    check_on(BATTERY_STATE_NOT_CHARGING, BATTERY_STATUS_OK, 64);
    stop();
}

int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, NULL);
    GError *error = 0;
    g_assert_true(mce_conf_init());
    mce_datapipe_init();
    mce_datapipe_init_bindings(&bindings);
    g_assert_cmpint(pipe(event_pipe), ==, 0);
    tree = g_dir_make_tmp("power_supply-XXXXXX", &error);
    g_assert_no_error(error);

    g_test_add_func("/off", test_off);
    g_test_add_func("/on", test_on);
    g_test_add_func("/on-and-off", test_on_and_off);
    g_test_add_func("/full", test_full);
    g_test_add_func("/limit", test_limit);
    g_test_add_func("/above-limit", test_above_limit);
    g_test_add_func("/limit-when-full", test_limit_when_full);
    g_test_add_func("/off-when-almost-full", test_off_when_almost_full);
    g_test_add_func("/limit-at-start", test_limit_at_start);
    g_test_add_func("/same-status", test_same_status);
    g_test_add_func("/incompatible-pad", test_incompatible_pad);
    return g_test_run();
}
