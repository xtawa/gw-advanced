/*
 * GW-Advanced Recovery UI for Samsung Galaxy Watch Ultra (SM-L705F / 480x480 Round AMOLED)
 *
 * Features:
 *   - DRM dumb-buffer backend (/dev/dri/card0) with fbdev (/dev/graphics/fb0) fallback
 *   - Circular 480x480 layout with outer battery arc, status badges, and chord-safe text
 *   - Reads /tmp/gw_net.state (from gw_wifiadb.sh) and /tmp/gw_power.state (from gw_powerd.sh)
 *   - Honest telemetry: displays N/A / Unknown for missing metrics (no fabricated numbers)
 *   - Full menu with explicit confirmation dialogs for high-risk actions
 *   - 3-button support: Upper KEY_POWER (0x74), Lower KEY_APPSELECT (0x244),
 *     Quick Button candidates (KEY_WINK/KEY_HOMEPAGE/KEY_STEM_PRIMARY/KEY_VOLUMEUP),
 *     long-press support, touchscreen zones, and idle backlight blanking (keeps Wi-Fi ADB alive)
 *   - Compile with -DGW_UI_HOST_TEST for headless host simulation & PPM framebuffer dumps
 */

#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#ifndef GW_UI_HOST_TEST
#include <linux/fb.h>
#include <linux/input.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <drm/drm.h>
#include <drm/drm_mode.h>
#endif

#include "font.h"

#ifndef GW_VERSION
#define GW_VERSION "v0.9-rc3"
#endif
#define GW_MODEL   "SM-L705F"

#define DEFAULT_W 480
#define DEFAULT_H 480
#define IDLE_BLANK_MS 120000L
#define LONG_PRESS_MS 1100L
#define MAX_INPUTS 16

/* Key codes (verified from SM-L705F DTBO + Quick Button candidates) */
#ifndef KEY_POWER
#define KEY_POWER 116
#endif
#ifndef KEY_APPSELECT
#define KEY_APPSELECT 580
#endif
#ifndef KEY_BACK
#define KEY_BACK 158
#endif
#ifndef KEY_HOMEPAGE
#define KEY_HOMEPAGE 172
#endif
#ifndef KEY_VOLUMEUP
#define KEY_VOLUMEUP 115
#endif
#ifndef KEY_VOLUMEDOWN
#define KEY_VOLUMEDOWN 114
#endif
#ifndef KEY_WINK
#define KEY_WINK 622
#endif
#ifndef KEY_STEM_PRIMARY
#define KEY_STEM_PRIMARY 572
#endif
#ifndef BTN_TOUCH
#define BTN_TOUCH 330
#endif

/* Color palette (RGB888, OLED-friendly deep blacks + high contrast) */
#define COL_BG         0x000000
#define COL_CARD       0x121821
#define COL_BORDER     0x283648
#define COL_ACCENT     0xFF9F1C
#define COL_BLUE       0x3A86FF
#define COL_SEL_BG     0x1D4ED8
#define COL_TEXT       0xF1F5F9
#define COL_MUTED      0x94A3B8
#define COL_GREEN      0x22C55E
#define COL_YELLOW     0xFACC15
#define COL_RED        0xEF4444
#define COL_CYAN       0x38BDF8

typedef struct {
    char state[32];
    char mode[16];
    char iface[16];
    char ssid[64];
    char ip[32];
    char rssi[16];
    char ap_pass[32];
    char adb_state[24];
    char adb_port[12];
    char adb_auth[24];
    char adb_clients[12];
    char note[64];
} net_state_t;

typedef struct {
    char capacity[16];
    char status[32];
    char health[32];
    char charge_type[32];
    char charger_online[16];
    char charger_source[24];
    char wireless_online[16];
    char wpc_online_raw[16];
    char temp_c[16];
    char temp_alert[16];
    char unit_profile[24];
    char volt_unit[12];
    char volt_mv[16];
    char curr_unit[12];
    char curr_ma[16];
    char batt_est_mw[16];
    char charge_counter[24];
    char charge_full[24];
    char charge_full_design[24];
    char batt_alert[16];
    char flash_safe[24];
} power_state_t;

typedef enum {
    PAGE_HOME = 0,
    PAGE_MENU,
    PAGE_CONFIRM,
    PAGE_WIFI_INFO,
    PAGE_ADB_INFO,
    PAGE_DEVICE_INFO,
    PAGE_BATTERY_INFO,
    PAGE_PARTITION_INFO,
    PAGE_LOGS
} ui_page_t;

typedef enum {
    ACT_WIFI_INFO = 0,
    ACT_ADB_INFO,
    ACT_DEVICE_INFO,
    ACT_BATTERY_INFO,
    ACT_PARTITION_INFO,
    ACT_VIEW_LOGS,
    ACT_STOCK_RECOVERY,
    ACT_REBOOT_SYSTEM,
    ACT_REBOOT_RECOVERY,
    ACT_WIRELESS_DOWNLOAD,
    ACT_POWER_OFF,
    ACT_COUNT
} menu_action_t;

typedef struct {
    const char *label;
    int high_risk;
} menu_item_t;

/* Safe non-destructive items first; high-risk items never default-selected. */
static const menu_item_t MENU_ITEMS[ACT_COUNT] = {
    {"Wi-Fi Settings",     0},
    {"ADB Settings",       0},
    {"Device Information", 0},
    {"Battery Info",       0},
    {"Partition Info",     0},
    {"View Logs",          0},
    {"Stock Recovery",     0},
    {"Reboot System",      1},
    {"Reboot Recovery",    1},
    {"Wireless Download",  1},
    {"Power Off",          1},
};

typedef struct {
    ui_page_t page;
    int menu_sel;
    int menu_scroll;
    int confirm_sel; /* 0 = Cancel (safe default), 1 = Confirm */
    menu_action_t pending_action;
    int log_scroll;
    int blank;
} ui_state_t;

/* ---------- Framebuffer / Display ---------- */

#ifndef GW_UI_HOST_TEST
struct drm_buf {
    uint32_t handle, pitch, fb_id;
    uint64_t size;
    uint8_t *map;
};
#endif

static struct {
#ifndef GW_UI_HOST_TEST
    int drm_fd;
    uint32_t crtc_id, conn_id;
    struct drm_mode_modeinfo mode;
    struct drm_buf buf[2];
    int front;

    int fb_fd;
    struct fb_var_screeninfo var;
    struct fb_fix_screeninfo fix;
    uint8_t *fb_map;
#endif
    uint32_t w, h, pitch;
    uint8_t *draw;
    int bgr;
} d;

static const char *g_net_path = "/tmp/gw_net.state";
static const char *g_pwr_path = "/tmp/gw_power.state";
static const char *g_log_path = "/tmp/gw_wifiadb.log";
static const char *g_ui_log   = "/tmp/gw_ui.log";

static void logmsg(const char *fmt, ...)
{
    FILE *f = fopen(g_ui_log, "a");
    if (!f)
        return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

/* ---------- Drawing Primitives ---------- */

static inline void px(int x, int y, uint32_t rgb)
{
    if (x < 0 || y < 0 || (uint32_t)x >= d.w || (uint32_t)y >= d.h)
        return;
    /* Mask outside circular screen radius */
    int cx = (int)d.w / 2;
    int cy = (int)d.h / 2;
    int r = (cx < cy ? cx : cy);
    int dx = x - cx, dy = y - cy;
    if (dx * dx + dy * dy > r * r)
        return;
    uint32_t v = rgb;
    if (d.bgr)
        v = (rgb & 0x00ff00u) | ((rgb >> 16) & 0xffu) | ((rgb & 0xffu) << 16);
    *(uint32_t *)(d.draw + (size_t)y * d.pitch + (size_t)x * 4) = v;
}

static void clear_screen(void)
{
    for (uint32_t y = 0; y < d.h; y++)
        memset(d.draw + (size_t)y * d.pitch, 0, (size_t)d.w * 4);
}

static void rect_fill(int x, int y, int w, int h, uint32_t rgb)
{
    for (int j = y; j < y + h; j++)
        for (int i = x; i < x + w; i++)
            px(i, j, rgb);
}

static void rect_outline(int x, int y, int w, int h, uint32_t rgb)
{
    for (int i = x; i < x + w; i++) {
        px(i, y, rgb);
        px(i, y + h - 1, rgb);
    }
    for (int j = y; j < y + h; j++) {
        px(x, j, rgb);
        px(x + w - 1, j, rgb);
    }
}

/* Draw circular battery gauge arc along outer watch bezel */
static void draw_battery_ring(int pct, uint32_t col, int charging)
{
    int cx = (int)d.w / 2;
    int cy = (int)d.h / 2;
    int r_outer = cx - 4;
    int r_inner = cx - 12;
    double sweep_deg = (pct >= 0 && pct <= 100) ? (360.0 * pct / 100.0) : 0.0;

    for (int y = 0; y < (int)d.h; y++) {
        for (int x = 0; x < (int)d.w; x++) {
            int dx = x - cx, dy = y - cy;
            int r2 = dx * dx + dy * dy;
            if (r2 < r_inner * r_inner || r2 > r_outer * r_outer)
                continue;
            double ang = atan2((double)dx, (double)(-dy)) * 180.0 / 3.141592653589793;
            if (ang < 0.0)
                ang += 360.0;
            if (pct >= 0 && ang <= sweep_deg)
                px(x, y, col);
            else
                px(x, y, charging ? 0x1E293B : 0x161D26);
        }
    }
}

static void draw_battery_icon(int x, int y, int pct, int charging, uint32_t col)
{
    rect_outline(x, y + 2, 26, 14, COL_TEXT);
    rect_fill(x + 26, y + 5, 3, 8, COL_TEXT);
    if (pct > 0) {
        int fw = (pct > 100 ? 100 : pct) * 22 / 100;
        if (fw < 2) fw = 2;
        rect_fill(x + 2, y + 4, fw, 10, col);
    }
    if (charging) {
        /* Small lightning bolt indicator beside icon */
        rect_fill(x + 32, y + 3, 4, 5, COL_YELLOW);
        rect_fill(x + 30, y + 7, 6, 3, COL_YELLOW);
        rect_fill(x + 31, y + 10, 4, 5, COL_YELLOW);
    }
}

static void text_at(int x, int y, const char *s, uint32_t rgb)
{
    for (; *s; s++, x += FONT_W) {
        unsigned char c = (unsigned char)*s;
        if (c < 32 || c > 126)
            c = '?';
        const unsigned char *g = font_glyphs[c - 32];
        for (int r = 0; r < FONT_H; r++)
            for (int col = 0; col < FONT_W; col++)
                if (g[r * FONT_ROW + col / 8] & (0x80 >> (col % 8)))
                    px(x + col, y + r, rgb);
    }
}

static int chord_max_chars(int y)
{
    int r = (int)d.w / 2 - 18;
    int dy = y + FONT_H / 2 - (int)d.h / 2;
    if (dy * dy >= r * r)
        return 0;
    int half = (int)sqrt((double)(r * r - dy * dy));
    int mc = (2 * half - 8) / FONT_W;
    return mc > 0 ? mc : 0;
}

static void text_center(int y, const char *s, uint32_t rgb)
{
    int maxc = chord_max_chars(y);
    if (maxc <= 0)
        return;
    char buf[96];
    snprintf(buf, sizeof(buf), "%s", s);
    if ((int)strlen(buf) > maxc) {
        if (maxc >= 3) {
            buf[maxc - 2] = '.';
            buf[maxc - 1] = '.';
        }
        buf[maxc] = '\0';
    }
    int x = ((int)d.w - (int)strlen(buf) * FONT_W) / 2;
    text_at(x, y, buf, rgb);
}

/* ---------- State File Parsing ---------- */

static void load_kv_init_net(net_state_t *n)
{
    memset(n, 0, sizeof(*n));
    snprintf(n->state, sizeof(n->state), "STARTING");
    snprintf(n->mode, sizeof(n->mode), "NONE");
    snprintf(n->iface, sizeof(n->iface), "wlan0");
    snprintf(n->ip, sizeof(n->ip), "N/A");
    snprintf(n->adb_state, sizeof(n->adb_state), "STOPPED");
    snprintf(n->adb_port, sizeof(n->adb_port), "5555");
    snprintf(n->adb_auth, sizeof(n->adb_auth), "KEY_REQUIRED");
    snprintf(n->adb_clients, sizeof(n->adb_clients), "0");
    snprintf(n->note, sizeof(n->note), "Starting Wi-Fi...");
}

static void load_net_state(net_state_t *n)
{
    load_kv_init_net(n);
    FILE *f = fopen(g_net_path, "r");
    if (!f)
        return;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        const char *k = line, *v = eq + 1;
        if (!strcmp(k, "STATE")) snprintf(n->state, sizeof(n->state), "%s", v);
        else if (!strcmp(k, "MODE")) snprintf(n->mode, sizeof(n->mode), "%s", v);
        else if (!strcmp(k, "IFACE")) snprintf(n->iface, sizeof(n->iface), "%s", v);
        else if (!strcmp(k, "SSID")) snprintf(n->ssid, sizeof(n->ssid), "%s", v);
        else if (!strcmp(k, "IP")) snprintf(n->ip, sizeof(n->ip), "%s", *v ? v : "N/A");
        else if (!strcmp(k, "RSSI")) snprintf(n->rssi, sizeof(n->rssi), "%s", v);
        else if (!strcmp(k, "AP_PASS")) snprintf(n->ap_pass, sizeof(n->ap_pass), "%s", v);
        else if (!strcmp(k, "ADB_STATE")) snprintf(n->adb_state, sizeof(n->adb_state), "%s", v);
        else if (!strcmp(k, "ADB_PORT")) snprintf(n->adb_port, sizeof(n->adb_port), "%s", v);
        else if (!strcmp(k, "ADB_AUTH")) snprintf(n->adb_auth, sizeof(n->adb_auth), "%s", v);
        else if (!strcmp(k, "ADB_CLIENTS")) snprintf(n->adb_clients, sizeof(n->adb_clients), "%s", v);
        else if (!strcmp(k, "NOTE")) snprintf(n->note, sizeof(n->note), "%s", v);
    }
    fclose(f);
}

static void load_power_state(power_state_t *p)
{
    memset(p, 0, sizeof(*p));
    snprintf(p->capacity, sizeof(p->capacity), "N/A");
    snprintf(p->status, sizeof(p->status), "Unknown");
    snprintf(p->health, sizeof(p->health), "Unknown");
    snprintf(p->charge_type, sizeof(p->charge_type), "N/A");
    snprintf(p->charger_online, sizeof(p->charger_online), "Unknown");
    snprintf(p->charger_source, sizeof(p->charger_source), "Unknown");
    snprintf(p->wireless_online, sizeof(p->wireless_online), "N/A");
    snprintf(p->wpc_online_raw, sizeof(p->wpc_online_raw), "N/A");
    snprintf(p->temp_c, sizeof(p->temp_c), "N/A");
    snprintf(p->temp_alert, sizeof(p->temp_alert), "NONE");
    snprintf(p->unit_profile, sizeof(p->unit_profile), "unverified");
    snprintf(p->volt_unit, sizeof(p->volt_unit), "?");
    snprintf(p->volt_mv, sizeof(p->volt_mv), "N/A");
    snprintf(p->curr_unit, sizeof(p->curr_unit), "?");
    snprintf(p->curr_ma, sizeof(p->curr_ma), "N/A");
    snprintf(p->batt_est_mw, sizeof(p->batt_est_mw), "N/A");
    snprintf(p->charge_counter, sizeof(p->charge_counter), "N/A");
    snprintf(p->charge_full, sizeof(p->charge_full), "N/A");
    snprintf(p->charge_full_design, sizeof(p->charge_full_design), "N/A");
    snprintf(p->batt_alert, sizeof(p->batt_alert), "NONE");
    snprintf(p->flash_safe, sizeof(p->flash_safe), "UNKNOWN");

    FILE *f = fopen(g_pwr_path, "r");
    if (!f)
        return;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        const char *k = line, *v = eq + 1;
        if (!strcmp(k, "CAPACITY")) snprintf(p->capacity, sizeof(p->capacity), "%s", v);
        else if (!strcmp(k, "STATUS")) snprintf(p->status, sizeof(p->status), "%s", v);
        else if (!strcmp(k, "HEALTH")) snprintf(p->health, sizeof(p->health), "%s", v);
        else if (!strcmp(k, "CHARGE_TYPE")) snprintf(p->charge_type, sizeof(p->charge_type), "%s", v);
        else if (!strcmp(k, "CHARGER_ONLINE")) snprintf(p->charger_online, sizeof(p->charger_online), "%s", v);
        else if (!strcmp(k, "CHARGER_SOURCE")) snprintf(p->charger_source, sizeof(p->charger_source), "%s", v);
        else if (!strcmp(k, "WIRELESS_ONLINE")) snprintf(p->wireless_online, sizeof(p->wireless_online), "%s", v);
        else if (!strcmp(k, "WPC_ONLINE_RAW")) snprintf(p->wpc_online_raw, sizeof(p->wpc_online_raw), "%s", v);
        else if (!strcmp(k, "TEMP_C")) snprintf(p->temp_c, sizeof(p->temp_c), "%s", v);
        else if (!strcmp(k, "TEMP_ALERT")) snprintf(p->temp_alert, sizeof(p->temp_alert), "%s", v);
        else if (!strcmp(k, "UNIT_PROFILE")) snprintf(p->unit_profile, sizeof(p->unit_profile), "%s", v);
        else if (!strcmp(k, "VOLT_UNIT")) snprintf(p->volt_unit, sizeof(p->volt_unit), "%s", v);
        else if (!strcmp(k, "VOLT_MV")) snprintf(p->volt_mv, sizeof(p->volt_mv), "%s", v);
        else if (!strcmp(k, "CURR_UNIT")) snprintf(p->curr_unit, sizeof(p->curr_unit), "%s", v);
        else if (!strcmp(k, "CURR_MA")) snprintf(p->curr_ma, sizeof(p->curr_ma), "%s", v);
        else if (!strcmp(k, "BATT_EST_MW")) snprintf(p->batt_est_mw, sizeof(p->batt_est_mw), "%s", v);
        else if (!strcmp(k, "CHARGE_COUNTER")) snprintf(p->charge_counter, sizeof(p->charge_counter), "%s", v);
        else if (!strcmp(k, "CHARGE_FULL")) snprintf(p->charge_full, sizeof(p->charge_full), "%s", v);
        else if (!strcmp(k, "CHARGE_FULL_DESIGN")) snprintf(p->charge_full_design, sizeof(p->charge_full_design), "%s", v);
        else if (!strcmp(k, "BATT_ALERT")) snprintf(p->batt_alert, sizeof(p->batt_alert), "%s", v);
        else if (!strcmp(k, "FLASH_SAFE")) snprintf(p->flash_safe, sizeof(p->flash_safe), "%s", v);
    }
    fclose(f);
}

static int parse_capacity(const power_state_t *p)
{
    if (!isdigit((unsigned char)p->capacity[0]))
        return -1;
    int v = atoi(p->capacity);
    return (v >= 0 && v <= 100) ? v : -1;
}

static uint32_t batt_color(const power_state_t *p, int cap)
{
    if (!strcmp(p->temp_alert, "HIGH") || !strcmp(p->batt_alert, "CRITICAL"))
        return COL_RED;
    if (!strcmp(p->temp_alert, "WARN") || !strcmp(p->batt_alert, "LOW"))
        return COL_YELLOW;
    if (!strcmp(p->status, "Full"))
        return COL_CYAN;
    if (!strcmp(p->charger_online, "1") || !strcmp(p->status, "Charging"))
        return COL_GREEN;
    if (cap >= 0 && cap <= 15)
        return COL_RED;
    return COL_BLUE;
}

/* ---------- Page Renderers ---------- */

static void draw_header(const char *title, const power_state_t *p)
{
    int cap = parse_capacity(p);
    int chg = (!strcmp(p->charger_online, "1") || !strcmp(p->status, "Charging"));
    uint32_t bcol = batt_color(p, cap);
    draw_battery_ring(cap, bcol, chg);

    text_center(28, "GW-ADV RECOVERY", COL_ACCENT);
    char sub[64];
    snprintf(sub, sizeof(sub), "%s | %s", GW_MODEL, GW_VERSION);
    text_center(50, sub, COL_MUTED);
    if (title && *title)
        text_center(74, title, COL_CYAN);
}

static void draw_page_home(const net_state_t *n, const power_state_t *p)
{
    draw_header(NULL, p);
    int cap = parse_capacity(p);
    int chg = (!strcmp(p->charger_online, "1") || !strcmp(p->status, "Charging"));
    uint32_t bcol = batt_color(p, cap);

    /* Power card */
    rect_fill(72, 78, 336, 86, COL_CARD);
    rect_outline(72, 78, 336, 86, bcol);
    draw_battery_icon(92, 88, cap, chg, bcol);

    char line[96];
    if (cap >= 0)
        snprintf(line, sizeof(line), "Batt: %d%% (%s)", cap, p->status);
    else
        snprintf(line, sizeof(line), "Batt: N/A (%s)", p->status);
    text_at(134, 88, line, COL_TEXT);

    snprintf(line, sizeof(line), "Chg: %s | Temp: %s C",
             p->charger_source, p->temp_c);
    text_center(112, line, (!strcmp(p->temp_alert, "HIGH")) ? COL_RED :
                           (!strcmp(p->temp_alert, "WARN")) ? COL_YELLOW : COL_MUTED);

    if (!strcmp(p->temp_alert, "HIGH"))
        text_center(136, "! HIGH BATTERY TEMP !", COL_RED);
    else if (!strcmp(p->batt_alert, "CRITICAL") || !strcmp(p->batt_alert, "LOW"))
        text_center(136, "! LOW BATTERY - CHARGE !", COL_YELLOW);
    else {
        snprintf(line, sizeof(line), "V:%smV I:%smA H:%s", p->volt_mv, p->curr_ma, p->health);
        text_center(136, line, COL_MUTED);
    }

    /* Network + ADB card */
    uint32_t ncol = (!strcmp(n->state, "CONNECTED") || !strcmp(n->state, "AP_ACTIVE"))
                    ? COL_GREEN : (!strcmp(n->state, "ERROR") ? COL_RED : COL_YELLOW);
    rect_fill(52, 176, 376, 152, COL_CARD);
    rect_outline(52, 176, 376, 152, ncol);

    if (!strcmp(n->mode, "AP")) {
        snprintf(line, sizeof(line), "AP: %s", *n->ssid ? n->ssid : "GWULTRA-REC");
        text_center(186, line, COL_TEXT);
        snprintf(line, sizeof(line), "Pass: %s", *n->ap_pass ? n->ap_pass : "N/A");
        text_center(210, line, COL_YELLOW);
    } else if (!strcmp(n->mode, "STA")) {
        if (*n->rssi)
            snprintf(line, sizeof(line), "Wi-Fi: %s (%s dBm)", n->ssid, n->rssi);
        else
            snprintf(line, sizeof(line), "Wi-Fi: %s (%s)", n->ssid, n->state);
        text_center(186, line, COL_TEXT);
        text_center(210, n->note, COL_MUTED);
    } else {
        snprintf(line, sizeof(line), "Wi-Fi: %s", n->state);
        text_center(186, line, ncol);
        text_center(210, n->note, COL_MUTED);
    }

    snprintf(line, sizeof(line), "IP: %s:%s", n->ip, n->adb_port);
    text_center(236, line, COL_CYAN);

    uint32_t acol = !strcmp(n->adb_state, "READY") ? COL_GREEN :
                    (!strcmp(n->adb_state, "AUTH_WAIT") ? COL_YELLOW : COL_MUTED);
    snprintf(line, sizeof(line), "ADB: %s [%s]", n->adb_state, n->adb_auth);
    text_center(262, line, acol);

    snprintf(line, sizeof(line), "Clients: %s | Flash: %s", n->adb_clients, p->flash_safe);
    text_center(288, line, COL_MUTED);

    /* Action hint button */
    rect_fill(120, 344, 240, 36, COL_SEL_BG);
    text_center(353, "OPEN MENU (PWR)", COL_TEXT);
    text_center(394, "LOWER:MENU  QUICK:INFO", COL_MUTED);
    text_center(416, "UNVERIFIED CANDIDATE", COL_ACCENT);
}

static void draw_page_menu(const ui_state_t *st, const power_state_t *p)
{
    draw_header("MAIN MENU", p);
    const int visible = 7;
    int start = st->menu_scroll;
    if (st->menu_sel < start) start = st->menu_sel;
    if (st->menu_sel >= start + visible) start = st->menu_sel - visible + 1;

    int y = 108;
    for (int i = 0; i < visible && (start + i) < ACT_COUNT; i++) {
        int idx = start + i;
        int selected = (idx == st->menu_sel);
        if (selected)
            rect_fill(74, y - 4, 332, FONT_H + 8,
                      MENU_ITEMS[idx].high_risk ? 0x991B1B : COL_SEL_BG);
        uint32_t col = selected ? COL_TEXT :
                       (MENU_ITEMS[idx].high_risk ? COL_ACCENT : COL_BLUE);
        text_center(y, MENU_ITEMS[idx].label, col);
        y += FONT_H + 18;
    }
    text_center(394, "PWR:SELECT  LOWER:NEXT", COL_MUTED);
    text_center(416, "LONG-PWR:HOME", COL_MUTED);
}

static void draw_page_confirm(const ui_state_t *st, const power_state_t *p)
{
    draw_header("CONFIRM ACTION", p);
    rect_fill(60, 120, 360, 130, COL_CARD);
    rect_outline(60, 120, 360, 130, COL_RED);

    text_center(138, MENU_ITEMS[st->pending_action].label, COL_ACCENT);
    text_center(168, "Are you sure?", COL_TEXT);
    if (!strcmp(p->batt_alert, "LOW") || !strcmp(p->batt_alert, "CRITICAL"))
        text_center(198, "WARN: LOW BATTERY!", COL_RED);
    else if (!strcmp(p->temp_alert, "HIGH"))
        text_center(198, "WARN: HIGH TEMP!", COL_RED);
    else
        text_center(198, "Default is Cancel", COL_MUTED);

    /* Cancel (0) / Confirm (1) */
    rect_fill(110, 276, 260, 36, st->confirm_sel == 0 ? COL_SEL_BG : COL_CARD);
    text_center(285, "NO - CANCEL", st->confirm_sel == 0 ? COL_TEXT : COL_MUTED);

    rect_fill(110, 324, 260, 36, st->confirm_sel == 1 ? 0xB91C1C : COL_CARD);
    text_center(333, "YES - EXECUTE", st->confirm_sel == 1 ? COL_TEXT : COL_ACCENT);
    text_center(388, "LOWER:TOGGLE  PWR:OK", COL_MUTED);
}

static void draw_info_lines(const char *title, const power_state_t *p,
                            const char **lines, int count)
{
    draw_header(title, p);
    rect_fill(46, 104, 388, 274, COL_CARD);
    rect_outline(46, 104, 388, 274, COL_BORDER);
    int y = 116;
    for (int i = 0; i < count && y + FONT_H < 372; i++) {
        text_center(y, lines[i], i == 0 ? COL_ACCENT : COL_TEXT);
        y += FONT_H + 8;
    }
    text_center(394, "PWR / LOWER: BACK", COL_MUTED);
}

static void draw_page_battery(const power_state_t *p)
{
    char b0[64], b1[64], b2[64], b3[64], b4[64], b5[64], b6[64], b7[64], b8[64];
    snprintf(b0, sizeof(b0), "Capacity: %s%% (%s)", p->capacity, p->status);
    snprintf(b1, sizeof(b1), "Chg:%s wir=%s wpc=%s", p->charger_source, p->wireless_online, p->wpc_online_raw);
    snprintf(b2, sizeof(b2), "Type: %s | Health: %s", p->charge_type, p->health);
    snprintf(b3, sizeof(b3), "Temp: %s C (alert=%s)", p->temp_c, p->temp_alert);
    snprintf(b4, sizeof(b4), "Volt: %s mV (%s)", p->volt_mv, p->volt_unit);
    snprintf(b5, sizeof(b5), "Curr: %s mA (%s raw sign)", p->curr_ma, p->curr_unit);
    snprintf(b6, sizeof(b6), "Batt Est: %s mW (not WPC in)", p->batt_est_mw);
    snprintf(b7, sizeof(b7), "Profile: %s", p->unit_profile);
    snprintf(b8, sizeof(b8), "Flash Gate: %s", p->flash_safe);
    const char *lines[] = {b0, b1, b2, b3, b4, b5, b6, b7, b8};
    draw_info_lines("BATTERY TELEMETRY", p, lines, 9);
}

static void draw_page_wifi(const net_state_t *n, const power_state_t *p)
{
    char l0[64], l1[64], l2[64], l3[64], l4[64], l5[64], l6[64];
    snprintf(l0, sizeof(l0), "Mode: %s | State: %s", n->mode, n->state);
    snprintf(l1, sizeof(l1), "Iface: %s (scsc_wlan)", n->iface);
    snprintf(l2, sizeof(l2), "SSID: %s", *n->ssid ? n->ssid : "N/A");
    snprintf(l3, sizeof(l3), "IPv4: %s", n->ip);
    snprintf(l4, sizeof(l4), "RSSI: %s dBm", *n->rssi ? n->rssi : "N/A");
    snprintf(l5, sizeof(l5), "AP Pass: %s", *n->ap_pass ? n->ap_pass : "(STA mode)");
    snprintf(l6, sizeof(l6), "Note: %s", n->note);
    const char *lines[] = {l0, l1, l2, l3, l4, l5, l6};
    draw_info_lines("WI-FI STATUS", p, lines, 7);
}

static void draw_page_adb(const net_state_t *n, const power_state_t *p)
{
    char l0[64], l1[64], l2[64], l3[64], l4[64], l5[64];
    snprintf(l0, sizeof(l0), "ADB State: %s", n->adb_state);
    snprintf(l1, sizeof(l1), "Endpoint: %s:%s", n->ip, n->adb_port);
    snprintf(l2, sizeof(l2), "Auth Mode: %s", n->adb_auth);
    snprintf(l3, sizeof(l3), "Active Clients: %s", n->adb_clients);
    snprintf(l4, sizeof(l4), "Keys: /cache/gw-recovery/adb_keys");
    snprintf(l5, sizeof(l5), "Use chunked push/pull, not exec-in");
    const char *lines[] = {l0, l1, l2, l3, l4, l5};
    draw_info_lines("ADB OVER WI-FI", p, lines, 6);
}

static void draw_page_device(const power_state_t *p)
{
    const char *lines[] = {
        "Samsung Galaxy Watch Ultra",
        "Model: SM-L705F (projectx2ul)",
        "SoC: Exynos W1000 (s5e5535)",
        "Stock FW: L705FXXS3BZF4 (TGY)",
        "Kernel: 6.1.134-android14-11",
        "Userspace ABI: armeabi-v7a",
        "Display: 480x480 Round AMOLED",
        "Wi-Fi: SCSC mx140 | WPC: CPS4019",
    };
    draw_info_lines("DEVICE INFORMATION", p, lines, 8);
}

static void draw_page_partitions(const power_state_t *p)
{
    const char *lines[] = {
        "PIT: PROJECTX2UL_USA_OPEN (42)",
        "boot: 64 MiB (v4 kernel only)",
        "init_boot: 16 MiB | v_boot: 64 MiB",
        "recovery: 112 MiB (v2 standalone)",
        "dtbo: 8 MiB | vbmeta: 512 KiB",
        "super: 5840 MiB (7 logical EROFS)",
        "cache: 200 MiB (ext4 configs)",
        "userdata: f2fs + inlinecrypt FBE",
    };
    draw_info_lines("PARTITION LAYOUT", p, lines, 8);
}

static void draw_page_logs(const power_state_t *p)
{
    static char buf[8][64];
    const char *ptrs[8];
    int n = 0;
    FILE *f = fopen(g_log_path, "r");
    if (f) {
        char ring[8][64];
        int total = 0;
        char line[256];
        while (fgets(line, sizeof(line), f)) {
            line[strcspn(line, "\r\n")] = '\0';
            snprintf(ring[total % 8], sizeof(ring[0]), "%s", line);
            total++;
        }
        fclose(f);
        int start = total > 8 ? total - 8 : 0;
        for (int i = start; i < total; i++) {
            snprintf(buf[n], sizeof(buf[0]), "%s", ring[i % 8]);
            ptrs[n] = buf[n];
            n++;
        }
    }
    if (n == 0) {
        ptrs[0] = "No logs available yet.";
        n = 1;
    }
    draw_info_lines("RECENT LOGS", p, ptrs, n);
}

static void render_ui(const ui_state_t *st, const net_state_t *n, const power_state_t *p)
{
    clear_screen();
    switch (st->page) {
    case PAGE_HOME:           draw_page_home(n, p); break;
    case PAGE_MENU:           draw_page_menu(st, p); break;
    case PAGE_CONFIRM:        draw_page_confirm(st, p); break;
    case PAGE_WIFI_INFO:      draw_page_wifi(n, p); break;
    case PAGE_ADB_INFO:       draw_page_adb(n, p); break;
    case PAGE_DEVICE_INFO:    draw_page_device(p); break;
    case PAGE_BATTERY_INFO:   draw_page_battery(p); break;
    case PAGE_PARTITION_INFO: draw_page_partitions(p); break;
    case PAGE_LOGS:           draw_page_logs(p); break;
    }
}

/* ---------- Host Simulator Entry Point ---------- */

#ifdef GW_UI_HOST_TEST

static int write_ppm(const char *path)
{
    FILE *f = fopen(path, "wb");
    if (!f)
        return -1;
    fprintf(f, "P6\n%u %u\n255\n", d.w, d.h);
    for (uint32_t y = 0; y < d.h; y++) {
        for (uint32_t x = 0; x < d.w; x++) {
            uint32_t v = *(uint32_t *)(d.draw + (size_t)y * d.pitch + (size_t)x * 4);
            uint8_t rgb[3] = {(uint8_t)((v >> 16) & 0xff), (uint8_t)((v >> 8) & 0xff), (uint8_t)(v & 0xff)};
            fwrite(rgb, 1, 3, f);
        }
    }
    fclose(f);
    return 0;
}

int main(int argc, char **argv)
{
    const char *out_ppm = NULL;
    ui_state_t st;
    memset(&st, 0, sizeof(st));
    st.page = PAGE_HOME;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--net") && i + 1 < argc) g_net_path = argv[++i];
        else if (!strcmp(argv[i], "--power") && i + 1 < argc) g_pwr_path = argv[++i];
        else if (!strcmp(argv[i], "--log") && i + 1 < argc) g_log_path = argv[++i];
        else if (!strcmp(argv[i], "--out") && i + 1 < argc) out_ppm = argv[++i];
        else if (!strcmp(argv[i], "--page") && i + 1 < argc) {
            const char *pg = argv[++i];
            if (!strcmp(pg, "home")) st.page = PAGE_HOME;
            else if (!strcmp(pg, "menu")) st.page = PAGE_MENU;
            else if (!strcmp(pg, "confirm")) { st.page = PAGE_CONFIRM; st.pending_action = ACT_WIRELESS_DOWNLOAD; }
            else if (!strcmp(pg, "wifi")) st.page = PAGE_WIFI_INFO;
            else if (!strcmp(pg, "adb")) st.page = PAGE_ADB_INFO;
            else if (!strcmp(pg, "device")) st.page = PAGE_DEVICE_INFO;
            else if (!strcmp(pg, "battery")) st.page = PAGE_BATTERY_INFO;
            else if (!strcmp(pg, "partitions")) st.page = PAGE_PARTITION_INFO;
            else if (!strcmp(pg, "logs")) st.page = PAGE_LOGS;
        } else if (!strcmp(argv[i], "--sel") && i + 1 < argc) {
            st.menu_sel = atoi(argv[++i]);
        }
    }
    if (!out_ppm) {
        fprintf(stderr, "Usage: %s --out <file.ppm> [--net file] [--power file] [--page home|menu|confirm|wifi|adb|device|battery|partitions|logs]\n", argv[0]);
        return 2;
    }

    d.w = DEFAULT_W;
    d.h = DEFAULT_H;
    d.pitch = d.w * 4;
    d.bgr = 0;
    d.draw = (uint8_t *)calloc(d.h, d.pitch);
    if (!d.draw) return 1;

    net_state_t ns;
    power_state_t ps;
    load_net_state(&ns);
    load_power_state(&ps);
    render_ui(&st, &ns, &ps);

    int rc = write_ppm(out_ppm);
    free(d.draw);
    return rc == 0 ? 0 : 1;
}

#else /* Target SM-L705F DRM + fbdev runtime */

static void drm_destroy_buffer(struct drm_buf *b)
{
    if (b->map && b->map != MAP_FAILED && b->size > 0) {
        munmap(b->map, (size_t)b->size);
    }
    if (d.drm_fd >= 0 && b->fb_id) {
        ioctl(d.drm_fd, DRM_IOCTL_MODE_RMFB, &b->fb_id);
    }
    if (d.drm_fd >= 0 && b->handle) {
        struct drm_mode_destroy_dumb dd = {.handle = b->handle};
        ioctl(d.drm_fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dd);
    }
    memset(b, 0, sizeof(*b));
}

static int drm_create_buffer(struct drm_buf *b)
{
    memset(b, 0, sizeof(*b));
    struct drm_mode_create_dumb c = {.width = d.w, .height = d.h, .bpp = 32};
    if (ioctl(d.drm_fd, DRM_IOCTL_MODE_CREATE_DUMB, &c) < 0)
        return -1;
    b->handle = c.handle;
    b->pitch = c.pitch;
    b->size = c.size;

    if (b->pitch < d.w * 4 || b->size < (uint64_t)b->pitch * d.h) {
        drm_destroy_buffer(b);
        return -1;
    }

    struct drm_mode_fb_cmd f = {.width = d.w, .height = d.h, .pitch = c.pitch,
                                .bpp = 32, .depth = 24, .handle = c.handle};
    if (ioctl(d.drm_fd, DRM_IOCTL_MODE_ADDFB, &f) < 0) {
        drm_destroy_buffer(b);
        return -1;
    }
    b->fb_id = f.fb_id;

    struct drm_mode_map_dumb m = {.handle = c.handle};
    if (ioctl(d.drm_fd, DRM_IOCTL_MODE_MAP_DUMB, &m) < 0) {
        drm_destroy_buffer(b);
        return -1;
    }
    b->map = mmap(NULL, (size_t)b->size, PROT_READ | PROT_WRITE, MAP_SHARED, d.drm_fd, (off_t)m.offset);
    if (b->map == MAP_FAILED) {
        b->map = NULL;
        drm_destroy_buffer(b);
        return -1;
    }
    memset(b->map, 0, (size_t)b->size);
    return 0;
}

static int drm_open_card(const char *path)
{
    d.drm_fd = open(path, O_RDWR | O_CLOEXEC);
    if (d.drm_fd < 0)
        return -1;
    if (ioctl(d.drm_fd, DRM_IOCTL_SET_MASTER, 0) < 0) {
        logmsg("drm: SET_MASTER failed on %s: %s", path, strerror(errno));
        return -1;
    }

    struct drm_mode_card_res res = {0};
    if (ioctl(d.drm_fd, DRM_IOCTL_MODE_GETRESOURCES, &res) < 0)
        return -1;
    uint32_t conns[16], crtcs[16], encs[16];
    if (res.count_connectors == 0 || res.count_connectors > 16 ||
        res.count_crtcs == 0 || res.count_crtcs > 16 ||
        res.count_encoders > 16)
        return -1;
    res.connector_id_ptr = (uintptr_t)conns;
    res.crtc_id_ptr = (uintptr_t)crtcs;
    res.encoder_id_ptr = (uintptr_t)encs;
    res.count_fbs = 0;
    if (ioctl(d.drm_fd, DRM_IOCTL_MODE_GETRESOURCES, &res) < 0)
        return -1;

    d.conn_id = 0;
    d.crtc_id = 0;
    for (uint32_t i = 0; i < res.count_connectors; i++) {
        struct drm_mode_get_connector c = {.connector_id = conns[i]};
        if (ioctl(d.drm_fd, DRM_IOCTL_MODE_GETCONNECTOR, &c) < 0)
            continue;
        if (c.connection != 1 || c.count_modes == 0)
            continue;
        struct drm_mode_modeinfo modes[32];
        uint32_t ce[16];
        if (c.count_modes > 32 || c.count_encoders > 16)
            continue;
        c.modes_ptr = (uintptr_t)modes;
        c.encoders_ptr = (uintptr_t)ce;
        c.count_props = 0;
        if (ioctl(d.drm_fd, DRM_IOCTL_MODE_GETCONNECTOR, &c) < 0)
            continue;
        d.conn_id = conns[i];
        d.mode = modes[0];

        uint32_t crtc = 0;
        if (c.encoder_id) {
            struct drm_mode_get_encoder e = {.encoder_id = c.encoder_id};
            if (ioctl(d.drm_fd, DRM_IOCTL_MODE_GETENCODER, &e) == 0)
                crtc = e.crtc_id;
        }
        if (!crtc && c.count_encoders) {
            for (uint32_t j = 0; j < c.count_encoders && !crtc; j++) {
                struct drm_mode_get_encoder e = {.encoder_id = ce[j]};
                if (ioctl(d.drm_fd, DRM_IOCTL_MODE_GETENCODER, &e) == 0) {
                    for (uint32_t k = 0; k < res.count_crtcs; k++) {
                        if (e.possible_crtcs & (1u << k)) {
                            crtc = crtcs[k];
                            break;
                        }
                    }
                }
            }
        }
        if (!crtc)
            crtc = crtcs[0];
        d.crtc_id = crtc;
        break;
    }
    if (!d.conn_id || !d.crtc_id || d.mode.hdisplay == 0 || d.mode.vdisplay == 0)
        return -1;

    d.w = d.mode.hdisplay;
    d.h = d.mode.vdisplay;
    if (drm_create_buffer(&d.buf[0]) < 0 || drm_create_buffer(&d.buf[1]) < 0)
        return -1;
    d.front = 0;
    d.pitch = d.buf[1].pitch;
    d.draw = d.buf[1].map;
    d.bgr = 0;
    logmsg("drm: %s %ux%u conn=%u crtc=%u", path, d.w, d.h, d.conn_id, d.crtc_id);
    return 0;
}

static void display_close(void);

static int drm_open(void)
{
    char path[32];
    for (int idx = 0; idx < 4; idx++) {
        snprintf(path, sizeof(path), "/dev/dri/card%d", idx);
        if (drm_open_card(path) == 0)
            return 0;
        display_close();
    }
    return -1;
}

static int fb_open(void)
{
    const char *paths[] = {"/dev/graphics/fb0", "/dev/fb0"};
    for (unsigned i = 0; i < 2 && d.fb_fd < 0; i++)
        d.fb_fd = open(paths[i], O_RDWR | O_CLOEXEC);
    if (d.fb_fd < 0)
        return -1;
    if (ioctl(d.fb_fd, FBIOGET_VSCREENINFO, &d.var) < 0 ||
        ioctl(d.fb_fd, FBIOGET_FSCREENINFO, &d.fix) < 0 ||
        d.var.bits_per_pixel != 32 || d.var.xres == 0 || d.var.yres == 0)
        return -1;
    d.w = d.var.xres;
    d.h = d.var.yres;
    d.pitch = d.fix.line_length;
    if (d.pitch < d.w * 4 || d.fix.smem_len < (size_t)d.pitch * d.h) {
        logmsg("fbdev: invalid smem_len=%u for %ux%u pitch=%u", d.fix.smem_len, d.w, d.h, d.pitch);
        return -1;
    }
    d.fb_map = mmap(NULL, d.fix.smem_len, PROT_READ | PROT_WRITE, MAP_SHARED, d.fb_fd, 0);
    if (d.fb_map == MAP_FAILED) {
        d.fb_map = NULL;
        return -1;
    }
    d.draw = d.fb_map;
    d.bgr = (d.var.blue.offset == 0);
    ioctl(d.fb_fd, FBIOBLANK, FB_BLANK_UNBLANK);
    logmsg("fbdev: %ux%u pitch=%u bgr=%d", d.w, d.h, d.pitch, d.bgr);
    return 0;
}

static int present(void)
{
    if (d.drm_fd >= 0) {
        int back = !d.front;
        struct drm_mode_crtc c = {.crtc_id = d.crtc_id, .fb_id = d.buf[back].fb_id,
                                  .set_connectors_ptr = (uintptr_t)&d.conn_id,
                                  .count_connectors = 1, .mode = d.mode, .mode_valid = 1};
        if (ioctl(d.drm_fd, DRM_IOCTL_MODE_SETCRTC, &c) < 0) {
            logmsg("drm: SETCRTC failed: %s", strerror(errno));
            return -1;
        }
        struct drm_mode_fb_dirty_cmd dirty = {.fb_id = d.buf[back].fb_id};
        if (ioctl(d.drm_fd, DRM_IOCTL_MODE_DIRTYFB, &dirty) < 0 && errno != ENOSYS && errno != EINVAL) {
            logmsg("drm: DIRTYFB warn: %s", strerror(errno));
        }
        d.front = back;
        d.draw = d.buf[!d.front].map;
        d.pitch = d.buf[!d.front].pitch;
        return 0;
    } else if (d.fb_fd >= 0) {
        d.var.yoffset = 0;
        if (ioctl(d.fb_fd, FBIOPAN_DISPLAY, &d.var) < 0) {
            logmsg("fbdev: FBIOPAN_DISPLAY warn: %s", strerror(errno));
        }
        return 0;
    }
    return -1;
}

static void display_close(void)
{
    if (d.drm_fd >= 0) {
        drm_destroy_buffer(&d.buf[0]);
        drm_destroy_buffer(&d.buf[1]);
        ioctl(d.drm_fd, DRM_IOCTL_DROP_MASTER, 0);
        close(d.drm_fd);
        d.drm_fd = -1;
        d.conn_id = 0;
        d.crtc_id = 0;
    }
    if (d.fb_map && d.fb_map != MAP_FAILED && d.fix.smem_len > 0) {
        munmap(d.fb_map, d.fix.smem_len);
        d.fb_map = NULL;
    }
    if (d.fb_fd >= 0) {
        close(d.fb_fd);
        d.fb_fd = -1;
    }
    d.draw = NULL;
}

/* Returns number of backlight sysfs nodes updated; caller handles OLED black-frame fallback */
static int set_brightness(int on)
{
    int updated = 0;
    DIR *dir = opendir("/sys/class/backlight");
    if (dir) {
        struct dirent *e;
        while ((e = readdir(dir))) {
            if (e->d_name[0] == '.') continue;
            char path[320], buf[32];
            int maxv = 255;
            snprintf(path, sizeof(path), "/sys/class/backlight/%s/max_brightness", e->d_name);
            int fd = open(path, O_RDONLY);
            if (fd >= 0) {
                ssize_t n = read(fd, buf, sizeof(buf) - 1);
                if (n > 0) { buf[n] = '\0'; int v = atoi(buf); if (v > 0) maxv = v; }
                close(fd);
            }
            snprintf(path, sizeof(path), "/sys/class/backlight/%s/brightness", e->d_name);
            fd = open(path, O_WRONLY);
            if (fd >= 0) {
                int len = snprintf(buf, sizeof(buf), "%d", on ? (maxv * 2 / 3) : 0);
                if (write(fd, buf, (size_t)len) > 0)
                    updated++;
                close(fd);
            }
        }
        closedir(dir);
    }
    if (d.fb_fd >= 0) {
        ioctl(d.fb_fd, FBIOBLANK, on ? FB_BLANK_UNBLANK : FB_BLANK_POWERDOWN);
    }
    if (!on && updated == 0 && d.draw) {
        /* OLED fallback when no backlight sysfs exists: push pure black frame */
        clear_screen();
        present();
    }
    return updated;
}

static void run_cmd(const char *const argv[])
{
    pid_t p = fork();
    if (p == 0) {
        execv(argv[0], (char *const *)argv);
        _exit(127);
    }
    if (p > 0) {
        int status = 0;
        waitpid(p, &status, 0);
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
            logmsg("cmd %s exited status=%d", argv[0], status);
    }
}

static void setprop_val(const char *k, const char *v)
{
    const char *argv[] = {"/system/bin/setprop", k, v, NULL};
    run_cmd(argv);
}

static long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long)t.tv_sec * 1000L + t.tv_nsec / 1000000L;
}

/* ---------- Input Device Management (EVIOCGABS + SYN_REPORT + Event Queue) ---------- */

typedef struct {
    int fd;
    char path[64];
    int has_abs_y;
    int abs_y_min;
    int abs_y_max;
    int cur_y_scaled;
    int touch_pressed;
    int touch_pending_syn;
} input_dev_t;

typedef struct {
    int code;
    int is_long_pwr;
    int touch_y;
} queued_ev_t;

static input_dev_t g_inputs[MAX_INPUTS];
static int g_ninputs = 0;

static void close_all_inputs(void)
{
    for (int i = 0; i < g_ninputs; i++) {
        if (g_inputs[i].fd >= 0)
            close(g_inputs[i].fd);
        g_inputs[i].fd = -1;
    }
    g_ninputs = 0;
}

static int input_already_open(const char *path)
{
    for (int i = 0; i < g_ninputs; i++) {
        if (g_inputs[i].fd >= 0 && strcmp(g_inputs[i].path, path) == 0)
            return 1;
    }
    return 0;
}

static void scan_inputs(void)
{
    DIR *dir = opendir("/dev/input");
    if (!dir)
        return;
    struct dirent *e;
    while ((e = readdir(dir)) && g_ninputs < MAX_INPUTS) {
        if (strncmp(e->d_name, "event", 5) != 0) continue;
        char path[64];
        snprintf(path, sizeof(path), "/dev/input/%.48s", e->d_name);
        if (input_already_open(path)) continue;
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;

        input_dev_t *dev = &g_inputs[g_ninputs++];
        memset(dev, 0, sizeof(*dev));
        dev->fd = fd;
        snprintf(dev->path, sizeof(dev->path), "%s", path);
        dev->cur_y_scaled = (int)d.h / 2;

        struct input_absinfo absinfo;
        if (ioctl(fd, EVIOCGABS(ABS_MT_POSITION_Y), &absinfo) == 0 && absinfo.maximum > absinfo.minimum) {
            dev->has_abs_y = 1;
            dev->abs_y_min = absinfo.minimum;
            dev->abs_y_max = absinfo.maximum;
            logmsg("input: %s MT_Y=[%d..%d]", path, dev->abs_y_min, dev->abs_y_max);
        } else if (ioctl(fd, EVIOCGABS(ABS_Y), &absinfo) == 0 && absinfo.maximum > absinfo.minimum) {
            dev->has_abs_y = 1;
            dev->abs_y_min = absinfo.minimum;
            dev->abs_y_max = absinfo.maximum;
            logmsg("input: %s ABS_Y=[%d..%d]", path, dev->abs_y_min, dev->abs_y_max);
        }
    }
    closedir(dir);
}

static int scale_touch_y(const input_dev_t *dev, int raw_y)
{
    if (!dev->has_abs_y || dev->abs_y_max <= dev->abs_y_min)
        return raw_y;
    long span = (long)dev->abs_y_max - (long)dev->abs_y_min;
    long norm = (long)raw_y - (long)dev->abs_y_min;
    if (norm < 0) norm = 0;
    if (norm > span) norm = span;
    return (int)(norm * (long)d.h / span);
}

static int execute_action(menu_action_t act, ui_state_t *st)
{
    switch (act) {
    case ACT_WIFI_INFO:      st->page = PAGE_WIFI_INFO; return 0;
    case ACT_ADB_INFO:       st->page = PAGE_ADB_INFO; return 0;
    case ACT_DEVICE_INFO:    st->page = PAGE_DEVICE_INFO; return 0;
    case ACT_BATTERY_INFO:   st->page = PAGE_BATTERY_INFO; return 0;
    case ACT_PARTITION_INFO: st->page = PAGE_PARTITION_INFO; return 0;
    case ACT_VIEW_LOGS:      st->page = PAGE_LOGS; return 0;
    case ACT_STOCK_RECOVERY:
        logmsg("action: handing off display to stock recovery");
        close_all_inputs();
        display_close();
        setprop_val("ctl.start", "recovery");
        return 1; /* exit gw_ui */
    case ACT_REBOOT_SYSTEM:
        sync();
        setprop_val("sys.powerctl", "reboot");
        return 0;
    case ACT_REBOOT_RECOVERY:
        sync();
        setprop_val("sys.powerctl", "reboot,recovery");
        return 0;
    case ACT_WIRELESS_DOWNLOAD:
        sync();
        setprop_val("sys.powerctl", "reboot,download");
        return 0;
    case ACT_POWER_OFF:
        sync();
        setprop_val("sys.powerctl", "shutdown");
        return 0;
    default:
        return 0;
    }
}

int main(void)
{
    d.drm_fd = -1;
    d.fb_fd = -1;
    logmsg("gw_ui %s starting for %s", GW_VERSION, GW_MODEL);

    int ok = -1;
    for (int i = 0; i < 20 && ok < 0; i++) {
        ok = drm_open();
        if (ok < 0) {
            display_close();
            ok = fb_open();
        }
        if (ok < 0) {
            display_close();
            usleep(250000);
        }
    }
    if (ok < 0) {
        logmsg("no display device available; exiting (Wi-Fi ADB remains active)");
        return 1;
    }
    set_brightness(1);
    scan_inputs();

    ui_state_t st, prev_st;
    memset(&st, 0, sizeof(st));
    st.page = PAGE_HOME;

    long last_input = now_ms();
    long last_scan = last_input;
    long pwr_down_ms = 0;

    net_state_t ns, prev_ns;
    power_state_t ps, prev_ps;
    load_net_state(&ns);
    load_power_state(&ps);
    render_ui(&st, &ns, &ps);
    if (present() < 0 && d.drm_fd >= 0) {
        logmsg("drm initial present failed, trying fbdev fallback");
        display_close();
        if (fb_open() == 0) {
            render_ui(&st, &ns, &ps);
            present();
        }
    }
    prev_st = st;
    prev_ns = ns;
    prev_ps = ps;

    for (;;) {
        long tnow = now_ms();
        if (tnow - last_scan >= 5000L) {
            scan_inputs();
            last_scan = tnow;
        }

        struct pollfd pfds[MAX_INPUTS];
        int map_idx[MAX_INPUTS];
        int np = 0;
        for (int i = 0; i < g_ninputs; i++) {
            if (g_inputs[i].fd >= 0) {
                pfds[np].fd = g_inputs[i].fd;
                pfds[np].events = POLLIN;
                pfds[np].revents = 0;
                map_idx[np] = i;
                np++;
            }
        }

        int r = poll(pfds, (nfds_t)np, 1000);
        queued_ev_t queue[32];
        int qlen = 0;

        for (int i = 0; r > 0 && i < np; i++) {
            input_dev_t *dev = &g_inputs[map_idx[i]];
            if (pfds[i].revents & (POLLERR | POLLHUP | POLLNVAL)) {
                logmsg("input: closing %s on revents=0x%x", dev->path, pfds[i].revents);
                close(dev->fd);
                dev->fd = -1;
                continue;
            }
            if (!(pfds[i].revents & POLLIN)) continue;

            struct input_event ev;
            while (read(dev->fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
                if (ev.type == EV_ABS && (ev.code == ABS_MT_POSITION_Y || ev.code == ABS_Y)) {
                    dev->cur_y_scaled = scale_touch_y(dev, ev.value);
                } else if (ev.type == EV_ABS && ev.code == ABS_MT_TRACKING_ID) {
                    if (ev.value >= 0 && !dev->touch_pressed) {
                        dev->touch_pressed = 1;
                        dev->touch_pending_syn = 1;
                    } else if (ev.value < 0) {
                        dev->touch_pressed = 0;
                    }
                } else if (ev.type == EV_KEY) {
                    if (ev.code == BTN_TOUCH) {
                        if (ev.value == 1 && !dev->touch_pressed) {
                            dev->touch_pressed = 1;
                            dev->touch_pending_syn = 1;
                        } else if (ev.value == 0) {
                            dev->touch_pressed = 0;
                        }
                    } else if (ev.code == KEY_POWER) {
                        if (ev.value == 1) pwr_down_ms = now_ms();
                        else if (ev.value == 0 && pwr_down_ms > 0) {
                            long dur = now_ms() - pwr_down_ms;
                            pwr_down_ms = 0;
                            if (qlen < 32) {
                                queue[qlen].code = KEY_POWER;
                                queue[qlen].is_long_pwr = (dur >= LONG_PRESS_MS);
                                queue[qlen].touch_y = dev->cur_y_scaled;
                                qlen++;
                            }
                            logmsg("key KEY_POWER dur=%ldms", dur);
                        }
                    } else if (ev.value == 1 && qlen < 32) {
                        queue[qlen].code = ev.code;
                        queue[qlen].is_long_pwr = 0;
                        queue[qlen].touch_y = dev->cur_y_scaled;
                        qlen++;
                        logmsg("key code=%d (0x%x)", ev.code, ev.code);
                    }
                } else if (ev.type == EV_SYN && ev.code == SYN_REPORT) {
                    /* Commit touch event only after full coordinate frame arrives */
                    if (dev->touch_pending_syn && qlen < 32) {
                        queue[qlen].code = BTN_TOUCH;
                        queue[qlen].is_long_pwr = 0;
                        queue[qlen].touch_y = dev->cur_y_scaled;
                        qlen++;
                        logmsg("touch tap scaled_y=%d (h=%u)", dev->cur_y_scaled, d.h);
                    }
                    dev->touch_pending_syn = 0;
                }
            }
        }

        int force_redraw = 0;
        for (int qi = 0; qi < qlen; qi++) {
            int event_code = queue[qi].code;
            int is_long_pwr = queue[qi].is_long_pwr;
            int touch_y = queue[qi].touch_y;

            last_input = now_ms();
            if (st.blank) {
                st.blank = 0;
                set_brightness(1);
                force_redraw = 1;
                continue;
            }

            int act_confirm = (event_code == KEY_POWER && !is_long_pwr);
            int act_back    = (event_code == KEY_POWER && is_long_pwr);
            int act_next    = (event_code == KEY_APPSELECT || event_code == KEY_BACK || event_code == KEY_VOLUMEDOWN);
            int act_prev    = (event_code == KEY_WINK || event_code == KEY_HOMEPAGE ||
                               event_code == KEY_STEM_PRIMARY || event_code == KEY_VOLUMEUP);
            if (event_code == BTN_TOUCH) {
                if (touch_y < (int)d.h / 3) act_prev = 1;
                else if (touch_y > (int)d.h * 2 / 3) act_next = 1;
                else act_confirm = 1;
            }

            if (st.page == PAGE_HOME) {
                if (act_confirm || act_next) st.page = PAGE_MENU;
                else if (act_prev) st.page = PAGE_BATTERY_INFO;
            } else if (st.page == PAGE_MENU) {
                if (act_back) {
                    st.page = PAGE_HOME;
                } else if (act_next) {
                    st.menu_sel = (st.menu_sel + 1) % ACT_COUNT;
                } else if (act_prev) {
                    st.menu_sel = (st.menu_sel + ACT_COUNT - 1) % ACT_COUNT;
                } else if (act_confirm) {
                    if (MENU_ITEMS[st.menu_sel].high_risk) {
                        st.pending_action = (menu_action_t)st.menu_sel;
                        st.confirm_sel = 0; /* Safe default: Cancel */
                        st.page = PAGE_CONFIRM;
                    } else {
                        if (execute_action((menu_action_t)st.menu_sel, &st))
                            return 0;
                    }
                }
            } else if (st.page == PAGE_CONFIRM) {
                if (act_back) {
                    st.page = PAGE_MENU;
                } else if (act_next || act_prev) {
                    st.confirm_sel = !st.confirm_sel;
                } else if (act_confirm) {
                    if (st.confirm_sel == 1) {
                        if (execute_action(st.pending_action, &st))
                            return 0;
                    }
                    st.page = PAGE_MENU;
                }
            } else {
                if (act_confirm || act_back || act_next || act_prev)
                    st.page = PAGE_MENU;
            }
        }

        if (qlen == 0 && !st.blank && (now_ms() - last_input > IDLE_BLANK_MS)) {
            st.blank = 1;
            set_brightness(0);
            continue;
        }

        if (!st.blank) {
            load_net_state(&ns);
            load_power_state(&ps);
            int dirty = force_redraw ||
                        (memcmp(&st, &prev_st, sizeof(st)) != 0) ||
                        (memcmp(&ns, &prev_ns, sizeof(ns)) != 0) ||
                        (memcmp(&ps, &prev_ps, sizeof(ps)) != 0);
            if (dirty) {
                render_ui(&st, &ns, &ps);
                present();
                prev_st = st;
                prev_ns = ns;
                prev_ps = ps;
            }
        }
    }
}
#endif
