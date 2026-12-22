/*
 * GW-Advanced TWRP-Style Circular Recovery UI (v1.0-rc1)
 * Target: Samsung Galaxy Watch Ultra (SM-L705F / 480x480 Round AMOLED)
 *
 * Features:
 *   - TWRP Watch / TicWatch-inspired circular 480x480 dark UI:
 *       * 360-degree bezel battery / armed-flash ring
 *       * Curved top status bar + live Wi-Fi/AP/PIN strip
 *       * 2x2 rounded icon action tiles (Home + More pages)
 *       * Bottom TWRP navigation bar (< BACK | O HOME | = LOG)
 *   - True 2D (x, y) touchscreen hit-testing (ABS_MT_POSITION_X/Y) + 3-button fallback
 *   - Native-style interactive /dev/socket/adbd RSA authorization prompt
 *     (exact SM-L705F libadbd_auth.so protocol: "PK<b64> <host>" -> "OK" / "NO",
 *     RFC 1321 MD5 fingerprint, ALLOW ONCE / ALWAYS ALLOW / DENY + /cache persistence)
 *   - Hardware-armed Web Flash Mode (6-digit /dev/urandom PIN, 15m auto-disarm,
 *     physical on-watch confirmation modal for all partitions with tier warnings,
 *     real-time flash & SHA-256 verification progress screen)
 *   - DRM dumb-buffer backend (/dev/dri/card0) with fbdev (/dev/graphics/fb0) fallback
 *   - Compile with -DGW_UI_HOST_TEST for headless PNG rendering & live adbd socket tests
 */

#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#ifndef GW_UI_HOST_TEST
#include <linux/fb.h>
#include <linux/fs.h>
#include <linux/input.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <drm/drm.h>
#include <drm/drm_mode.h>
#endif

#include "font.h"
#include "md5_b64.h"

#ifndef GW_VERSION
#define GW_VERSION "v1.0-rc1"
#endif
#define GW_MODEL   "SM-L705F"

#define DEFAULT_W 480
#define DEFAULT_H 480
#define IDLE_BLANK_MS 120000LL
#define LONG_PRESS_MS 1100LL
#define ADB_PROMPT_TIMEOUT_MS 45000LL
#define WEB_ARM_TTL_SEC 900L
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

/* TWRP Watch AMOLED Circular Color Palette (RGB888) */
#define COL_BG            0x0B0F14
#define COL_CARD          0x151D28
#define COL_TILE          0x182230
#define COL_TILE_SEL      0x1E324A
#define COL_BORDER        0x2B3B50
#define COL_TWRP_CYAN     0x00B4D8
#define COL_TWRP_CYAN_DK  0x0077B6
#define COL_TWRP_ORANGE   0xF59E0B
#define COL_ACCENT        0xF59E0B
#define COL_BLUE          0x38BDF8
#define COL_SEL_BG        0x0077B6
#define COL_TEXT          0xF8FAFC
#define COL_MUTED         0x94A3B8
#define COL_DIM           0x64748B
#define COL_GREEN         0x22C55E
#define COL_GREEN_DK      0x15803D
#define COL_YELLOW        0xFACC15
#define COL_RED           0xEF4444
#define COL_RED_DK        0xB91C1C
#define COL_CYAN          0x00B4D8
#define COL_NAV_BG        0x111822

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

typedef struct {
    int armed;
    char pin[16];
    int port;
    int64_t armed_at;
} web_state_t;

typedef struct {
    char id[48];
    char status[24]; /* IDLE, WAIT_CONFIRM, BACKING_UP, FLASHING, VERIFYING, DONE, ERROR, DENIED */
    char part[48];
    char tier[24];   /* standard, critical_bl, efs_danger */
    char mode[16];   /* STAGED, STREAM */
    char format[16]; /* RAW, SPARSE */
    uint64_t size_bytes;
    uint64_t part_bytes;
    char sha256[80];
    int progress;
    char msg[96];
} flash_req_t;

typedef struct {
    int active;
    char raw_pk[2048];
    char host[64];
    char fp_full[64];
    char fp_line1[32];
    char fp_line2[32];
    int64_t deadline_ms;
    int remaining_s;
} adb_prompt_t;

typedef enum {
    PAGE_HOME = 0,
    PAGE_MORE,
    PAGE_WEB_FLASH,
    PAGE_ADB_PROMPT,
    PAGE_FLASH_CONFIRM,
    PAGE_FLASH_PROGRESS,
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
    ACT_WEB_FLASH = 0,
    ACT_WIFI_INFO,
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
    {"Web Flash Mode",     0},
    {"Wi-Fi / AP Status",  0},
    {"ADB Auth Status",    0},
    {"Device Information", 0},
    {"Battery Telemetry",  0},
    {"Partition Info",     0},
    {"Console Logs",       0},
    {"Stock Recovery",     0},
    {"Reboot System",      1},
    {"Reboot Recovery",    1},
    {"Wireless Download",  1},
    {"Power Off",          1},
};

typedef struct {
    ui_page_t page;
    ui_page_t return_page;
    int home_sel;      /* 0..3 tile focus on PAGE_HOME */
    int more_sel;      /* 0..3 tile focus on PAGE_MORE */
    int web_sel;       /* 0 = Arm/Disarm, 1 = New PIN */
    int adb_sel;       /* 0 = DENY (safe default), 1 = ALLOW ONCE, 2 = ALWAYS ALLOW */
    int flash_sel;     /* 0 = NO - CANCEL (safe default), 1 = YES - FLASH NOW */
    int prog_sel;      /* 0 = DONE, 1 = REBOOT RECOVERY */
    int menu_sel;
    int menu_scroll;
    int confirm_sel;   /* 0 = Cancel (safe default), 1 = Confirm */
    menu_action_t pending_action;
    int log_scroll;
    int blank;
    int adbd_connected;
    char last_flash_id[48];
    char flash_notice[64];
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

static const char *g_net_path       = "/tmp/gw_net.state";
static const char *g_pwr_path       = "/tmp/gw_power.state";
static const char *g_web_path       = "/tmp/gw_web.state";
static const char *g_flash_req_path = "/tmp/gw_flash_req.state";
static const char *g_flash_ack_path = "/tmp/gw_flash_ack.state";
static const char *g_log_path       = "/tmp/gw_wifiadb.log";
static const char *g_ui_log         = "/tmp/gw_ui.log";
static const char *g_adbd_sock      = "/dev/socket/adbd";
static const char *g_adb_keys_prod  = "/product/etc/security/adb_keys";
static const char *g_adb_keys_data  = "/data/misc/adb/adb_keys";
static const char *g_cache_dev      = "/dev/block/by-name/cache";
static const char *g_cache_keys_override = NULL;

static void init_env_paths(void)
{
    const char *v;
    if ((v = getenv("GW_NET_STATE")) && *v) g_net_path = v;
    if ((v = getenv("GW_POWER_STATE")) && *v) g_pwr_path = v;
    if ((v = getenv("GW_WEB_STATE")) && *v) g_web_path = v;
    if ((v = getenv("GW_FLASH_REQ")) && *v) g_flash_req_path = v;
    if ((v = getenv("GW_FLASH_ACK")) && *v) g_flash_ack_path = v;
    if ((v = getenv("GW_LOG")) && *v) g_log_path = v;
    if ((v = getenv("GW_UI_LOG")) && *v) g_ui_log = v;
    if ((v = getenv("GW_ADBD_SOCK")) && *v) g_adbd_sock = v;
    if ((v = getenv("GW_ADB_KEYS_PROD")) && *v) g_adb_keys_prod = v;
    if ((v = getenv("GW_ADB_KEYS_DATA")) && *v) g_adb_keys_data = v;
    if ((v = getenv("GW_CACHE_DEV")) && *v) g_cache_dev = v;
    if ((v = getenv("GW_CACHE_KEYS_FILE")) && *v) g_cache_keys_override = v;
}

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

static int64_t now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000LL + (int64_t)(t.tv_nsec / 1000000L);
}

/* ---------- Drawing Primitives ---------- */

static inline void px(int x, int y, uint32_t rgb)
{
    if (x < 0 || y < 0 || (uint32_t)x >= d.w || (uint32_t)y >= d.h)
        return;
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
    /* Fill inner circular AMOLED canvas with TWRP dark charcoal */
    int cx = (int)d.w / 2;
    int cy = (int)d.h / 2;
    int r = (cx < cy ? cx : cy) - 2;
    int r2 = r * r;
    for (int y = 0; y < (int)d.h; y++) {
        int dy = y - cy;
        for (int x = 0; x < (int)d.w; x++) {
            int dx = x - cx;
            if (dx * dx + dy * dy <= r2)
                px(x, y, COL_BG);
        }
    }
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

#include "twrp_gfx.h"

static void draw_bezel_ring(int pct, uint32_t col, int armed, int charging)
{
    int cx = (int)d.w / 2;
    int cy = (int)d.h / 2;
    int r_outer = cx - 3;
    int r_inner = cx - 11;
    double sweep_deg = (pct >= 0 && pct <= 100) ? (360.0 * pct / 100.0) : 0.0;
    uint32_t active_col = armed ? COL_TWRP_ORANGE : col;
    uint32_t track_col  = armed ? 0x451A03 : (charging ? 0x1E293B : 0x18202B);

    for (int y = 0; y < (int)d.h; y++) {
        for (int x = 0; x < (int)d.w; x++) {
            int dx = x - cx, dy = y - cy;
            int r2 = dx * dx + dy * dy;
            if (r2 < r_inner * r_inner || r2 > r_outer * r_outer)
                continue;
            if (armed) {
                /* Full amber safety ring when Web Flash is ARMED */
                px(x, y, COL_TWRP_ORANGE);
                continue;
            }
            double ang = atan2((double)dx, (double)(-dy)) * 180.0 / 3.141592653589793;
            if (ang < 0.0) ang += 360.0;
            if (pct >= 0 && ang <= sweep_deg)
                px(x, y, active_col);
            else
                px(x, y, track_col);
        }
    }
}

static void draw_mini_battery(int x, int y, int pct, int charging, uint32_t col)
{
    rect_outline(x, y + 2, 24, 13, COL_TEXT);
    rect_fill(x + 24, y + 5, 3, 7, COL_TEXT);
    if (pct > 0) {
        int fw = (pct > 100 ? 100 : pct) * 20 / 100;
        if (fw < 2) fw = 2;
        rect_fill(x + 2, y + 4, fw, 9, col);
    }
    if (charging) {
        rect_fill(x + 29, y + 2, 3, 5, COL_YELLOW);
        rect_fill(x + 28, y + 6, 5, 3, COL_YELLOW);
        rect_fill(x + 29, y + 9, 3, 5, COL_YELLOW);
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

static void text_center_box(int bx, int bw, int y, const char *s, uint32_t rgb)
{
    int maxc = (bw - 8) / FONT_W;
    if (maxc <= 0) return;
    char buf[96];
    snprintf(buf, sizeof(buf), "%s", s);
    if ((int)strlen(buf) > maxc) {
        if (maxc >= 3) {
            buf[maxc - 2] = '.';
            buf[maxc - 1] = '.';
        }
        buf[maxc] = '\0';
    }
    int x = bx + (bw - (int)strlen(buf) * FONT_W) / 2;
    text_at(x, y, buf, rgb);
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

/* ---------- State File & IPC Parsing ---------- */

static void load_kv_init_net(net_state_t *n)
{
    memset(n, 0, sizeof(*n));
    snprintf(n->state, sizeof(n->state), "STARTING");
    snprintf(n->mode, sizeof(n->mode), "NONE");
    snprintf(n->iface, sizeof(n->iface), "wlan0");
    snprintf(n->ip, sizeof(n->ip), "N/A");
    snprintf(n->adb_state, sizeof(n->adb_state), "STOPPED");
    snprintf(n->adb_port, sizeof(n->adb_port), "5555");
    snprintf(n->adb_auth, sizeof(n->adb_auth), "INTERACTIVE");
    snprintf(n->adb_clients, sizeof(n->adb_clients), "0");
    snprintf(n->note, sizeof(n->note), "Starting Wi-Fi...");
}

static void load_net_state(net_state_t *n)
{
    load_kv_init_net(n);
    FILE *f = fopen(g_net_path, "r");
    if (!f) return;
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
    if (!f) return;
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

#ifndef GW_UI_HOST_TEST
static void generate_random_pin(char *out, size_t sz)
{
    uint32_t rnd = 0;
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        if (read(fd, &rnd, sizeof(rnd)) != (ssize_t)sizeof(rnd))
            rnd = (uint32_t)now_ms() ^ (uint32_t)getpid();
        close(fd);
    } else {
        rnd = (uint32_t)now_ms() ^ (uint32_t)getpid();
    }
    snprintf(out, sz, "%06u", rnd % 1000000u);
}

static void save_web_state(const web_state_t *w)
{
    char tmp[256];
    snprintf(tmp, sizeof(tmp), "%s.new", g_web_path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return;
    FILE *f = fdopen(fd, "w");
    if (!f) { close(fd); return; }
    fprintf(f, "ARMED=%d\nPIN=%s\nPORT=%d\nARMED_AT=%lld\nARM_TTL=%ld\n",
            w->armed ? 1 : 0, w->pin, w->port > 0 ? w->port : 8080,
            (long long)w->armed_at, WEB_ARM_TTL_SEC);
    fclose(f);
    rename(tmp, g_web_path);
}
#endif

#ifdef GW_UI_HOST_TEST
static void load_web_state(web_state_t *w)
{
    memset(w, 0, sizeof(*w));
    snprintf(w->pin, sizeof(w->pin), "000000");
    w->port = 8080;
    FILE *f = fopen(g_web_path, "r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        const char *k = line, *v = eq + 1;
        if (!strcmp(k, "ARMED")) w->armed = atoi(v) ? 1 : 0;
        else if (!strcmp(k, "PIN")) snprintf(w->pin, sizeof(w->pin), "%s", v);
        else if (!strcmp(k, "PORT")) w->port = atoi(v) > 0 ? atoi(v) : 8080;
        else if (!strcmp(k, "ARMED_AT")) w->armed_at = strtoll(v, NULL, 10);
    }
    fclose(f);
}
#endif

static void load_flash_req(flash_req_t *r)
{
    memset(r, 0, sizeof(*r));
    snprintf(r->status, sizeof(r->status), "IDLE");
    snprintf(r->tier, sizeof(r->tier), "standard");
    snprintf(r->mode, sizeof(r->mode), "STAGED");
    snprintf(r->format, sizeof(r->format), "RAW");
    FILE *f = fopen(g_flash_req_path, "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        const char *k = line, *v = eq + 1;
        if (!strcmp(k, "ID")) snprintf(r->id, sizeof(r->id), "%s", v);
        else if (!strcmp(k, "STATUS")) snprintf(r->status, sizeof(r->status), "%s", v);
        else if (!strcmp(k, "PART")) snprintf(r->part, sizeof(r->part), "%s", v);
        else if (!strcmp(k, "TIER")) snprintf(r->tier, sizeof(r->tier), "%s", v);
        else if (!strcmp(k, "MODE")) snprintf(r->mode, sizeof(r->mode), "%s", v);
        else if (!strcmp(k, "FORMAT")) snprintf(r->format, sizeof(r->format), "%s", v);
        else if (!strcmp(k, "SIZE_BYTES")) r->size_bytes = strtoull(v, NULL, 10);
        else if (!strcmp(k, "PART_BYTES")) r->part_bytes = strtoull(v, NULL, 10);
        else if (!strcmp(k, "SHA256")) snprintf(r->sha256, sizeof(r->sha256), "%s", v);
        else if (!strcmp(k, "PROGRESS")) r->progress = atoi(v);
        else if (!strcmp(k, "MSG")) snprintf(r->msg, sizeof(r->msg), "%s", v);
    }
    fclose(f);
}

#ifndef GW_UI_HOST_TEST
static void write_flash_ack(const char *id, const char *decision)
{
    char tmp[256];
    snprintf(tmp, sizeof(tmp), "%s.new", g_flash_ack_path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return;
    FILE *f = fdopen(fd, "w");
    if (!f) { close(fd); return; }
    fprintf(f, "ID=%s\nDECISION=%s\n", id, decision);
    fclose(f);
    rename(tmp, g_flash_ack_path);
    logmsg("flash_ack: id=%s decision=%s", id, decision);
}
#endif

static void format_size_human(uint64_t bytes, char *out, size_t sz)
{
    if (bytes >= 1073741824ULL) {
        snprintf(out, sz, "%.2f GiB", (double)bytes / 1073741824.0);
    } else if (bytes >= 1048576ULL) {
        snprintf(out, sz, "%.1f MiB", (double)bytes / 1048576.0);
    } else if (bytes >= 1024ULL) {
        snprintf(out, sz, "%.1f KiB", (double)bytes / 1024.0);
    } else {
        snprintf(out, sz, "%llu B", (unsigned long long)bytes);
    }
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
        return COL_TWRP_CYAN;
    if (!strcmp(p->charger_online, "1") || !strcmp(p->status, "Charging"))
        return COL_GREEN;
    if (cap >= 0 && cap <= 15)
        return COL_RED;
    return COL_TWRP_CYAN;
}

/* ---------- ADB Key Persistence & /dev/socket/adbd Protocol ---------- */

static void mkdir_p_parent(const char *filepath)
{
    char buf[256];
    snprintf(buf, sizeof(buf), "%s", filepath);
    char *slash = strrchr(buf, '/');
    if (!slash || slash == buf) return;
    *slash = '\0';
    for (char *p = buf + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(buf, 0755);
            *p = '/';
        }
    }
    mkdir(buf, 0755);
}

static int append_unique_key(const char *path, const char *key_line, mode_t mode)
{
    mkdir_p_parent(path);
    /* Check if key already exists */
    FILE *rf = fopen(path, "r");
    if (rf) {
        char line[2048];
        while (fgets(line, sizeof(line), rf)) {
            line[strcspn(line, "\r\n")] = '\0';
            if (strcmp(line, key_line) == 0) {
                fclose(rf);
                return 0;
            }
        }
        fclose(rf);
    }
    int fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, mode);
    if (fd < 0) return -1;
    size_t len = strlen(key_line);
    ssize_t w1 = write(fd, key_line, len);
    ssize_t w2 = write(fd, "\n", 1);
    fsync(fd);
    close(fd);
    chmod(path, mode);
    return (w1 == (ssize_t)len && w2 == 1) ? 0 : -1;
}

static int persist_adb_key(const char *key_line)
{
    if (!key_line || !*key_line) return -1;
    int rc = 0;
    if (append_unique_key(g_adb_keys_prod, key_line, 0644) == 0)
        logmsg("adbd_auth: saved key to %s", g_adb_keys_prod);
    else {
        logmsg("adbd_auth: ERROR failed saving key to %s", g_adb_keys_prod);
        rc = -1;
    }
    if (append_unique_key(g_adb_keys_data, key_line, 0640) == 0)
        logmsg("adbd_auth: saved key to %s", g_adb_keys_data);
    else
        logmsg("adbd_auth: WARN failed saving key to %s", g_adb_keys_data);

    if (g_cache_keys_override && *g_cache_keys_override) {
        if (append_unique_key(g_cache_keys_override, key_line, 0600) == 0)
            logmsg("adbd_auth: persisted key to %s", g_cache_keys_override);
        else
            rc = -1;
        return rc;
    }
#ifndef GW_UI_HOST_TEST
    /* Serialize /cache mount across gw_ui, gw_httpd, and gw_wifiadb via shared flock */
    int lfd = open("/tmp/gw_cache.lock", O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (lfd >= 0) flock(lfd, LOCK_EX);

    mkdir("/tmp/gw-cache-ui", 0700);
    pid_t p = fork();
    if (p == 0) {
        execl("/system/bin/mount", "mount", "-t", "ext4", g_cache_dev, "/tmp/gw-cache-ui", (char *)NULL);
        _exit(127);
    }
    int st = 1;
    if (p > 0 && waitpid(p, &st, 0) == p && WIFEXITED(st) && WEXITSTATUS(st) == 0) {
        mkdir("/tmp/gw-cache-ui/gw-recovery", 0700);
        if (append_unique_key("/tmp/gw-cache-ui/gw-recovery/adb_keys", key_line, 0600) == 0)
            logmsg("adbd_auth: persisted key to /cache/gw-recovery/adb_keys");
        else
            logmsg("adbd_auth: WARN failed writing /cache/gw-recovery/adb_keys");
        sync();
        pid_t u = fork();
        if (u == 0) {
            execl("/system/bin/umount", "umount", "/tmp/gw-cache-ui", (char *)NULL);
            _exit(127);
        }
        int ust = 1;
        if (u > 0 && waitpid(u, &ust, 0) == u) {
            if (!WIFEXITED(ust) || WEXITSTATUS(ust) != 0)
                logmsg("adbd_auth: WARN umount /tmp/gw-cache-ui failed");
        }
    } else {
        logmsg("adbd_auth: WARN could not mount %s to persist key", g_cache_dev);
    }
    if (lfd >= 0) {
        flock(lfd, LOCK_UN);
        close(lfd);
    }
#endif
    return rc;
}

static int adbd_connect_socket(void)
{
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return -1;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (strlen(g_adbd_sock) >= sizeof(addr.sun_path)) {
        close(fd);
        return -1;
    }
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", g_adbd_sock);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        if (errno != EINPROGRESS) {
            close(fd);
            return -1;
        }
    }
    logmsg("adbd_auth: connected to %s (fd=%d)", g_adbd_sock, fd);
    return fd;
}

static int adbd_send_reply(int fd, const char *code2)
{
    if (fd < 0 || !code2) return -1;
    ssize_t n = send(fd, code2, 2, MSG_NOSIGNAL);
    logmsg("adbd_auth: sent '%c%c' -> rc=%zd", code2[0], code2[1], n);
    return (n == 2) ? 0 : -1;
}

/*
 * Strictly validate & parse incoming ADB PK payload.
 * Rejects oversized payloads or ANY embedded control chars (\r, \n, NUL tricks, <0x20, 0x7f)
 * to prevent multi-line key smuggling into adb_keys on ALWAYS ALLOW.
 * Returns 1 if valid, 0 if malformed/rejected.
 */
static int populate_adb_prompt(adb_prompt_t *ap, const char *pk_payload)
{
    memset(ap, 0, sizeof(*ap));
    if (!pk_payload) return 0;
    size_t l = strlen(pk_payload);
    while (l > 0 && (pk_payload[l - 1] == '\r' || pk_payload[l - 1] == '\n'))
        l--;
    if (l < 16 || l >= sizeof(ap->raw_pk))
        return 0;
    for (size_t i = 0; i < l; i++) {
        unsigned char c = (unsigned char)pk_payload[i];
        if (c < 0x20 || c == 0x7f)
            return 0; /* Reject embedded newline / control characters */
    }
    memcpy(ap->raw_pk, pk_payload, l);
    ap->raw_pk[l] = '\0';
    ap->active = 1;
    gw_adb_key_fingerprint(ap->raw_pk,
                           ap->fp_full, sizeof(ap->fp_full),
                           ap->fp_line1, sizeof(ap->fp_line1),
                           ap->fp_line2, sizeof(ap->fp_line2),
                           ap->host, sizeof(ap->host));
    ap->deadline_ms = now_ms() + ADB_PROMPT_TIMEOUT_MS;
    ap->remaining_s = (int)(ADB_PROMPT_TIMEOUT_MS / 1000LL);
    return 1;
}

/* ---------- TWRP Circular UI Renderers ---------- */

/* Top curved-chord TWRP Watch header + bezel ring */
static void draw_twrp_header(const char *sub_title,
                             const net_state_t *n,
                             const power_state_t *p,
                             const web_state_t *w)
{
    int cap = parse_capacity(p);
    int chg = (!strcmp(p->charger_online, "1") || !strcmp(p->status, "Charging"));
    uint32_t bcol = batt_color(p, cap);
    draw_bezel_ring(cap, bcol, w->armed, chg);

    /* Row 1 (y=22): concise <=13-char brand header so chord never truncates */
    if (w->armed) {
        text_center(22, "TWRP * ARMED", COL_TWRP_ORANGE);
    } else {
        char brand[48];
        snprintf(brand, sizeof(brand), "TWRP %s", GW_VERSION);
        text_center(22, brand, COL_TWRP_CYAN);
    }

    /* Row 2 (y=46): Battery icon + pct + temp + charger/alert */
    char pstr[96];
    int has_temp = (strcmp(p->temp_c, "N/A") != 0 && *p->temp_c != '\0');
    if (!strcmp(p->temp_alert, "HIGH"))
        snprintf(pstr, sizeof(pstr), "%s%% !HOT %sC!", p->capacity, p->temp_c);
    else if (!strcmp(p->batt_alert, "LOW") || !strcmp(p->batt_alert, "CRITICAL"))
        snprintf(pstr, sizeof(pstr), "%s%% !LOW! %s%s", p->capacity, p->temp_c, has_temp ? "C" : "");
    else if (cap >= 0)
        snprintf(pstr, sizeof(pstr), "%d%%  %s%s  %s", cap, p->temp_c, has_temp ? "C" : "",
                 !strcmp(p->charger_source, "Wireless") ? "WPC" :
                 (chg ? "CHG" : "BAT"));
    else if (has_temp)
        snprintf(pstr, sizeof(pstr), "Batt:N/A  %sC", p->temp_c);
    else
        snprintf(pstr, sizeof(pstr), "Batt:N/A  Temp:N/A");

    int total_w = 36 + (int)strlen(pstr) * FONT_W;
    int bx = ((int)d.w - total_w) / 2;
    draw_mini_battery(bx, 46, cap, chg, bcol);
    uint32_t pcol = (!strcmp(p->temp_alert, "HIGH") || !strcmp(p->batt_alert, "CRITICAL"))
                    ? COL_RED : (!strcmp(p->batt_alert, "LOW") ? COL_YELLOW : COL_TEXT);
    text_at(bx + 36, 46, pstr, pcol);

    /* Row 3 (y=72): Sub-title or Live IP / AP Password strip (fits <=28 chars) */
    if (sub_title && *sub_title) {
        text_center(72, sub_title, w->armed ? COL_TWRP_ORANGE : COL_TWRP_CYAN);
    } else {
        char nline[128];
        uint32_t ncol = (!strcmp(n->state, "CONNECTED") || !strcmp(n->state, "AP_ACTIVE"))
                        ? COL_GREEN : (!strcmp(n->state, "ERROR") ? COL_RED : COL_YELLOW);
        if (!strcmp(n->mode, "AP")) {
            snprintf(nline, sizeof(nline), "AP PW: %.20s", *n->ap_pass ? n->ap_pass : "N/A");
            text_center(72, nline, COL_YELLOW);
        } else if (!strcmp(n->mode, "STA") && !strcmp(n->state, "CONNECTED")) {
            if (w->armed) {
                snprintf(nline, sizeof(nline), "WEB ARMED  PIN:%s", w->pin);
                text_center(72, nline, COL_TWRP_ORANGE);
            } else {
                const char *adb_short = !strcmp(n->adb_state, "PROMPT_READY") ? "PROMPT" : n->adb_state;
                snprintf(nline, sizeof(nline), "STA %.15s | ADB:%s", n->ip, adb_short);
                text_center(72, nline, ncol);
            }
        } else {
            snprintf(nline, sizeof(nline), "Wi-Fi: %.20s", n->state);
            text_center(72, nline, ncol);
        }
    }

    /* Row 4 (y=98): TWRP signature horizontal accent rule */
    hline_thick(94, 98, 292, 2, w->armed ? COL_TWRP_ORANGE : COL_TWRP_CYAN_DK);
}

/* Signature TWRP Watch Bottom Navigation Bar: < BACK | O HOME | = LOG */
static void draw_twrp_navbar(ui_page_t page, const net_state_t *n, const web_state_t *w)
{
    /* Back button (left) */
    rrect_fill(106, 362, 76, 44, 14, COL_NAV_BG);
    rrect_outline(106, 362, 76, 44, 14, 2, COL_BORDER);
    draw_twrp_icon(144, 384, ICON_NAV_BACK, COL_MUTED, COL_NAV_BG);

    /* Home button (center) */
    int is_home = (page == PAGE_HOME);
    rrect_fill(194, 358, 92, 50, 16, is_home ? COL_TILE_SEL : COL_NAV_BG);
    rrect_outline(194, 358, 92, 50, 16, 2, is_home ? COL_TWRP_CYAN : COL_BORDER);
    draw_twrp_icon(240, 383, ICON_NAV_HOME, is_home ? COL_TWRP_CYAN : COL_TEXT, COL_NAV_BG);

    /* Console / Logs button (right) */
    int is_log = (page == PAGE_LOGS);
    rrect_fill(298, 362, 76, 44, 14, is_log ? COL_TILE_SEL : COL_NAV_BG);
    rrect_outline(298, 362, 76, 44, 14, 2, is_log ? COL_TWRP_CYAN : COL_BORDER);
    draw_twrp_icon(336, 384, ICON_NAV_LOG, is_log ? COL_TWRP_CYAN : COL_MUTED, COL_NAV_BG);

    /* Subtle bottom chord caption */
    char foot[64];
    if (w->armed)
        snprintf(foot, sizeof(foot), "WEB :%d PIN %s", w->port, w->pin);
    else if (strcmp(n->ip, "N/A") != 0)
        snprintf(foot, sizeof(foot), "%s:%d", n->ip, w->port);
    else
        snprintf(foot, sizeof(foot), "%s | UNVERIFIED", GW_MODEL);
    text_center(418, foot, w->armed ? COL_TWRP_ORANGE : COL_DIM);
}

/* Single TWRP rounded square action tile in 2x2 circular grid */
static void draw_twrp_tile(int idx, twrp_icon_t icon, const char *title,
                           const char *sub, uint32_t accent, int selected)
{
    static const int TX[4] = {74, 248, 74, 248};
    static const int TY[4] = {116, 116, 234, 234};
    const int tw = 158, th = 106, rad = 16;
    int x = TX[idx], y = TY[idx];

    uint32_t bg = selected ? COL_TILE_SEL : COL_TILE;
    uint32_t bd = selected ? accent : COL_BORDER;
    rrect_fill(x, y, tw, th, rad, bg);
    rrect_outline(x, y, tw, th, rad, selected ? 3 : 2, bd);

    if (selected)
        hline_thick(x + 28, y + 4, tw - 56, 3, accent);

    draw_twrp_icon(x + tw / 2, y + 32, icon, accent, bg);
    text_center_box(x, tw, y + 58, title, COL_TEXT);
    text_center_box(x, tw, y + 80, sub, selected ? accent : COL_MUTED);
}

static void draw_page_home(const ui_state_t *st, const net_state_t *n,
                           const power_state_t *p, const web_state_t *w)
{
    draw_twrp_header(NULL, n, p, w);

    char sub0[64], sub1[96], sub2[64];
    if (w->armed)
        snprintf(sub0, sizeof(sub0), "ARMED :%d", w->port);
    else
        snprintf(sub0, sizeof(sub0), "DISARMED");

    if (!strcmp(n->mode, "AP")) {
        /* Show suffix cleanly if SSID starts with GWULTRA-REC- so full ID fits inside tile */
        if (strncmp(n->ssid, "GWULTRA-", 8) == 0)
            snprintf(sub1, sizeof(sub1), "%.14s", n->ssid + 8);
        else
            snprintf(sub1, sizeof(sub1), "%.14s", *n->ssid ? n->ssid : "AP Active");
    } else if (!strcmp(n->mode, "STA") && *n->ssid) {
        snprintf(sub1, sizeof(sub1), "%.14s", n->ssid);
    } else {
        snprintf(sub1, sizeof(sub1), "%.14s", n->state);
    }

    if (!strcmp(n->adb_state, "READY"))
        snprintf(sub2, sizeof(sub2), "READY (%s)", n->adb_clients);
    else if (!strcmp(n->adb_state, "PROMPT_READY"))
        snprintf(sub2, sizeof(sub2), "PROMPT OK");
    else
        snprintf(sub2, sizeof(sub2), "%.14s", n->adb_state);

    draw_twrp_tile(0, ICON_FLASH,   "Web Flash", sub0,
                   w->armed ? COL_TWRP_ORANGE : COL_TWRP_CYAN, st->home_sel == 0);
    draw_twrp_tile(1, ICON_WIFI,    "Wi-Fi / AP", sub1,
                   (!strcmp(n->state, "CONNECTED") || !strcmp(n->state, "AP_ACTIVE"))
                   ? COL_GREEN : COL_YELLOW, st->home_sel == 1);
    draw_twrp_tile(2, ICON_ADB_KEY, "ADB Auth",  sub2,
                   COL_TWRP_CYAN, st->home_sel == 2);
    draw_twrp_tile(3, ICON_MORE,    "More Tools", "Batt/Reboot",
                   COL_BLUE, st->home_sel == 3);

    draw_twrp_navbar(PAGE_HOME, n, w);
}

static void draw_page_more(const ui_state_t *st, const net_state_t *n,
                           const power_state_t *p, const web_state_t *w)
{
    draw_twrp_header("MORE TOOLS", n, p, w);

    char sub0[64];
    snprintf(sub0, sizeof(sub0), "%s%% %sC", p->capacity, p->temp_c);

    draw_twrp_tile(0, ICON_BATTERY,    "Battery",    sub0,          COL_GREEN,       st->more_sel == 0);
    draw_twrp_tile(1, ICON_PARTITIONS, "Partitions", "42 PIT List", COL_TWRP_CYAN,   st->more_sel == 1);
    draw_twrp_tile(2, ICON_CONSOLE,    "Console",    "Live Logs",   COL_BLUE,        st->more_sel == 2);
    draw_twrp_tile(3, ICON_REBOOT,     "Power/Menu", "Reboot/Stock",COL_TWRP_ORANGE, st->more_sel == 3);

    draw_twrp_navbar(PAGE_MORE, n, w);
}

static void draw_page_web_flash(const ui_state_t *st, const net_state_t *n,
                                const power_state_t *p, const web_state_t *w)
{
    draw_twrp_header(w->armed ? "WEB FLASH: ARMED" : "WEB PORTAL", n, p, w);

    rrect_fill(58, 108, 364, 140, 16, COL_CARD);
    rrect_outline(58, 108, 364, 140, 16, 2, w->armed ? COL_TWRP_ORANGE : COL_TWRP_CYAN);

    char url[64];
    snprintf(url, sizeof(url), "http://%s:%d",
             strcmp(n->ip, "N/A") ? n->ip : "192.168.49.1", w->port);
    text_center(116, url, COL_TWRP_CYAN);
    text_center(140, "6-DIGIT WEB PIN:", COL_MUTED);
    text_center_2x(162, (int)d.w, w->pin, w->armed ? COL_TWRP_ORANGE : COL_TEXT);

    if (*st->flash_notice) {
        text_center(216, st->flash_notice, COL_RED);
    } else if (!strcmp(p->flash_safe, "BLOCK_TEMP")) {
        text_center(216, "BLOCKED: HIGH TEMP!", COL_RED);
    } else if (!strcmp(p->flash_safe, "LOW_BATT")) {
        text_center(216, "BLOCKED: LOW BATT!", COL_YELLOW);
    } else if (w->armed) {
        text_center(216, "ALL-PART FLASH ARMED (15m)", COL_TWRP_ORANGE);
    } else {
        text_center(216, "Wi-Fi/Backup OK | Flash LOCKED", COL_MUTED);
    }

    uint32_t arm_bg = w->armed ? COL_RED_DK : COL_TWRP_CYAN_DK;
    if (st->web_sel != 0) arm_bg = COL_TILE;
    rrect_fill(74, 260, 332, 42, 12, arm_bg);
    rrect_outline(74, 260, 332, 42, 12, st->web_sel == 0 ? 3 : 2,
                  w->armed ? COL_RED : COL_TWRP_ORANGE);
    text_center(272, w->armed ? "DISARM WEB FLASH" : "ARM WEB FLASH", COL_TEXT);

    rrect_fill(116, 310, 248, 38, 12, st->web_sel == 1 ? COL_TILE_SEL : COL_TILE);
    rrect_outline(116, 310, 248, 38, 12, st->web_sel == 1 ? 3 : 2, COL_TWRP_CYAN);
    text_center(320, "ROTATE PIN", st->web_sel == 1 ? COL_TEXT : COL_MUTED);

    draw_twrp_navbar(PAGE_WEB_FLASH, n, w);
}

static void draw_page_adb_prompt(const ui_state_t *st, const adb_prompt_t *ap,
                                 const net_state_t *n, const power_state_t *p,
                                 const web_state_t *w)
{
    draw_twrp_header("ALLOW WI-FI ADB?", n, p, w);

    rrect_fill(52, 110, 376, 134, 16, COL_CARD);
    rrect_outline(52, 110, 376, 134, 16, 2, COL_TWRP_CYAN);

    char hline[96];
    snprintf(hline, sizeof(hline), "Host: %s", ap->host);
    text_center(118, hline, COL_TEXT);
    text_center(142, "RSA MD5 Fingerprint:", COL_MUTED);
    text_center(166, ap->fp_line1, COL_TWRP_CYAN);
    text_center(188, ap->fp_line2, COL_TWRP_CYAN);

    char tline[48];
    snprintf(tline, sizeof(tline), "Auto-deny in %ds", ap->remaining_s > 0 ? ap->remaining_s : 0);
    text_center(216, tline, ap->remaining_s <= 10 ? COL_RED : COL_YELLOW);

    rrect_fill(86, 256, 308, 40, 12, st->adb_sel == 0 ? COL_RED_DK : COL_TILE);
    rrect_outline(86, 256, 308, 40, 12, st->adb_sel == 0 ? 3 : 2, COL_RED);
    text_center(267, "DENY (DEFAULT)", COL_TEXT);

    rrect_fill(86, 304, 308, 40, 12, st->adb_sel == 1 ? COL_TWRP_CYAN_DK : COL_TILE);
    rrect_outline(86, 304, 308, 40, 12, st->adb_sel == 1 ? 3 : 2, COL_TWRP_CYAN);
    text_center(315, "ALLOW ONCE", COL_TEXT);

    rrect_fill(86, 352, 308, 40, 12, st->adb_sel == 2 ? COL_GREEN_DK : COL_TILE);
    rrect_outline(86, 352, 308, 40, 12, st->adb_sel == 2 ? 3 : 2, COL_GREEN);
    text_center(363, "ALWAYS ALLOW", COL_TEXT);

    text_center(404, "TAP OR LOWER:SEL PWR:OK", COL_DIM);
}

static void draw_page_flash_confirm(const ui_state_t *st, const flash_req_t *fr,
                                    const net_state_t *n, const power_state_t *p,
                                    const web_state_t *w)
{
    int is_danger = (!strcmp(fr->tier, "critical_bl") || !strcmp(fr->tier, "efs_danger"));
    const char *hdr = !strcmp(fr->tier, "efs_danger") ? "! EFS / IMEI DANGER !" :
                      (!strcmp(fr->tier, "critical_bl") ? "! CRITICAL BL / TEE !" : "CONFIRM FLASH");
    draw_twrp_header(hdr, n, p, w);

    uint32_t border_col = is_danger ? COL_RED : COL_TWRP_ORANGE;
    rrect_fill(52, 110, 376, 164, 16, COL_CARD);
    rrect_outline(52, 110, 376, 164, 16, 3, border_col);

    char l0[96], l1[96], l2[96], l3[96];
    char sz_img[24], sz_part[24];
    format_size_human(fr->size_bytes, sz_img, sizeof(sz_img));
    format_size_human(fr->part_bytes, sz_part, sizeof(sz_part));

    snprintf(l0, sizeof(l0), "Partition: %s", *fr->part ? fr->part : "unknown");
    snprintf(l1, sizeof(l1), "Img:%s / Part:%s", sz_img, sz_part);
    snprintf(l2, sizeof(l2), "Mode:%s | Fmt:%s", fr->mode, fr->format);
    snprintf(l3, sizeof(l3), "SHA:%.18s..", *fr->sha256 ? fr->sha256 : "streaming");

    text_center(120, l0, is_danger ? COL_RED : COL_TWRP_ORANGE);
    text_center(146, l1, COL_TEXT);
    text_center(172, l2, COL_TWRP_CYAN);
    text_center(198, l3, COL_MUTED);

    if (!strcmp(fr->tier, "efs_danger"))
        text_center(226, "RISK: PERMANENT IMEI LOSS!", COL_RED);
    else if (!strcmp(fr->tier, "critical_bl"))
        text_center(226, "RISK: HARD BRICK / EDL!", COL_RED);
    else
        text_center(226, "Auto-backup + SHA256 verify", COL_GREEN);

    text_center(248, "Check phone SHA256 before YES", COL_DIM);

    rrect_fill(86, 286, 308, 42, 12, st->flash_sel == 0 ? COL_TWRP_CYAN_DK : COL_TILE);
    rrect_outline(86, 286, 308, 42, 12, st->flash_sel == 0 ? 3 : 2, COL_TWRP_CYAN);
    text_center(298, "NO - CANCEL", COL_TEXT);

    rrect_fill(86, 338, 308, 42, 12, st->flash_sel == 1 ? COL_RED_DK : COL_TILE);
    rrect_outline(86, 338, 308, 42, 12, st->flash_sel == 1 ? 3 : 2, COL_RED);
    text_center(350, "YES - FLASH NOW", st->flash_sel == 1 ? COL_TEXT : COL_ACCENT);

    text_center(394, "TAP OR LOWER:TOG PWR:OK", COL_DIM);
}

static void draw_page_flash_progress(const ui_state_t *st, const flash_req_t *fr,
                                     const net_state_t *n, const power_state_t *p,
                                     const web_state_t *w)
{
    int is_done = (!strcmp(fr->status, "DONE"));
    int is_err  = (!strcmp(fr->status, "ERROR") || !strcmp(fr->status, "DENIED"));
    const char *hdr = is_done ? "FLASH COMPLETE" :
                      (is_err ? "FLASH STOPPED" : "FLASHING...");
    draw_twrp_header(hdr, n, p, w);

    rrect_fill(54, 112, 372, 174, 16, COL_CARD);
    rrect_outline(54, 112, 372, 174, 16, 2,
                  is_done ? COL_GREEN : (is_err ? COL_RED : COL_TWRP_CYAN));

    if (is_done)
        draw_twrp_icon(240, 140, ICON_CHECK, COL_GREEN, COL_CARD);
    else if (is_err)
        draw_twrp_icon(240, 140, ICON_WARN, COL_RED, COL_CARD);
    else
        draw_twrp_icon(240, 140, ICON_FLASH, COL_TWRP_ORANGE, COL_CARD);

    char l0[96], l1[32];
    snprintf(l0, sizeof(l0), "%s [%s]", *fr->part ? fr->part : "partition", fr->status);
    text_center(164, l0, is_done ? COL_GREEN : (is_err ? COL_RED : COL_TEXT));

    int pct = fr->progress;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    if (is_done) pct = 100;
    rrect_fill(78, 194, 324, 26, 10, 0x0B131D);
    rrect_outline(78, 194, 324, 26, 10, 2, COL_BORDER);
    int fw = (320 * pct) / 100;
    if (fw > 4)
        rrect_fill(80, 196, fw, 22, 8, is_done ? COL_GREEN : (is_err ? COL_RED : COL_TWRP_CYAN));
    snprintf(l1, sizeof(l1), "%d%%", pct);
    text_center(198, l1, COL_TEXT);

    text_center(232, *fr->msg ? fr->msg : "Do NOT power off watch!",
                is_err ? COL_RED : COL_MUTED);
    if (*fr->sha256) {
        char sl[64];
        snprintf(sl, sizeof(sl), "SHA:%.22s", fr->sha256);
        text_center(256, sl, COL_TWRP_CYAN);
    }

    if (is_done || is_err) {
        rrect_fill(86, 298, 148, 44, 12, st->prog_sel == 0 ? COL_TWRP_CYAN_DK : COL_TILE);
        rrect_outline(86, 298, 148, 44, 12, st->prog_sel == 0 ? 3 : 2, COL_TWRP_CYAN);
        text_center_box(86, 148, 311, "DONE", COL_TEXT);

        rrect_fill(246, 298, 148, 44, 12, st->prog_sel == 1 ? 0xB45309 : COL_TILE);
        rrect_outline(246, 298, 148, 44, 12, st->prog_sel == 1 ? 3 : 2, COL_TWRP_ORANGE);
        text_center_box(246, 148, 311, "REBOOT REC", COL_TEXT);
        draw_twrp_navbar(PAGE_FLASH_PROGRESS, n, w);
    } else {
        text_center(320, "WRITING BLOCK DEVICE...", COL_TWRP_ORANGE);
        text_center(348, "Keep watch on charger", COL_MUTED);
    }
}

static void draw_page_menu(const ui_state_t *st, const net_state_t *n,
                           const power_state_t *p, const web_state_t *w)
{
    draw_twrp_header("POWER & SYSTEM MENU", n, p, w);
    const int visible = 6;
    int start = st->menu_scroll;
    if (st->menu_sel < start) start = st->menu_sel;
    if (st->menu_sel >= start + visible) start = st->menu_sel - visible + 1;

    int y = 112;
    for (int i = 0; i < visible && (start + i) < ACT_COUNT; i++) {
        int idx = start + i;
        int selected = (idx == st->menu_sel);
        rrect_fill(68, y - 4, 344, FONT_H + 14, 10,
                   selected ? (MENU_ITEMS[idx].high_risk ? COL_RED_DK : COL_TWRP_CYAN_DK) : COL_TILE);
        rrect_outline(68, y - 4, 344, FONT_H + 14, 10, selected ? 2 : 1,
                      selected ? (MENU_ITEMS[idx].high_risk ? COL_RED : COL_TWRP_CYAN) : COL_BORDER);
        uint32_t col = selected ? COL_TEXT :
                       (MENU_ITEMS[idx].high_risk ? COL_ACCENT : COL_TEXT);
        text_center(y + 2, MENU_ITEMS[idx].label, col);
        y += FONT_H + 22;
    }
    draw_twrp_navbar(PAGE_MENU, n, w);
}

static void draw_page_confirm(const ui_state_t *st, const net_state_t *n,
                              const power_state_t *p, const web_state_t *w)
{
    draw_twrp_header("CONFIRM ACTION", n, p, w);
    rrect_fill(58, 114, 364, 132, 16, COL_CARD);
    rrect_outline(58, 114, 364, 132, 16, 2, COL_RED);

    text_center(132, MENU_ITEMS[st->pending_action].label, COL_ACCENT);
    text_center(164, "Are you sure?", COL_TEXT);
    if (!strcmp(p->batt_alert, "LOW") || !strcmp(p->batt_alert, "CRITICAL"))
        text_center(196, "WARN: LOW BATTERY!", COL_RED);
    else if (!strcmp(p->temp_alert, "HIGH"))
        text_center(196, "WARN: HIGH TEMP!", COL_RED);
    else
        text_center(196, "Default is Cancel", COL_MUTED);

    rrect_fill(96, 266, 288, 40, 12, st->confirm_sel == 0 ? COL_TWRP_CYAN_DK : COL_TILE);
    rrect_outline(96, 266, 288, 40, 12, 2, COL_TWRP_CYAN);
    text_center(277, "NO - CANCEL", st->confirm_sel == 0 ? COL_TEXT : COL_MUTED);

    rrect_fill(96, 316, 288, 40, 12, st->confirm_sel == 1 ? COL_RED_DK : COL_TILE);
    rrect_outline(96, 316, 288, 40, 12, 2, COL_RED);
    text_center(327, "YES - EXECUTE", st->confirm_sel == 1 ? COL_TEXT : COL_ACCENT);

    draw_twrp_navbar(PAGE_CONFIRM, n, w);
}

static void draw_info_lines(const char *title, const net_state_t *n,
                            const power_state_t *p, const web_state_t *w,
                            ui_page_t pg, const char **lines, int count)
{
    draw_twrp_header(title, n, p, w);
    rrect_fill(52, 110, 376, 238, 16, COL_CARD);
    rrect_outline(52, 110, 376, 238, 16, 2, COL_BORDER);
    int y = 122;
    for (int i = 0; i < count && y + FONT_H < 342; i++) {
        text_center(y, lines[i], i == 0 ? COL_TWRP_CYAN : COL_TEXT);
        y += FONT_H + 7;
    }
    draw_twrp_navbar(pg, n, w);
}

static void draw_page_battery(const net_state_t *n, const power_state_t *p, const web_state_t *w)
{
    char b0[96], b1[96], b2[96], b3[96], b4[96], b5[96], b6[96], b7[96], b8[96];
    snprintf(b0, sizeof(b0), "Capacity: %s%% (%s)", p->capacity, p->status);
    snprintf(b1, sizeof(b1), "Chg:%s wir=%s wpc=%s", p->charger_source, p->wireless_online, p->wpc_online_raw);
    snprintf(b2, sizeof(b2), "Type: %s | Health: %s", p->charge_type, p->health);
    snprintf(b3, sizeof(b3), "Temp: %s C (alert=%s)", p->temp_c, p->temp_alert);
    snprintf(b4, sizeof(b4), "Volt: %s mV (%s)", p->volt_mv, p->volt_unit);
    snprintf(b5, sizeof(b5), "Curr: %s mA (%s raw sign)", p->curr_ma, p->curr_unit);
    snprintf(b6, sizeof(b6), "Batt Est: %s mW", p->batt_est_mw);
    snprintf(b7, sizeof(b7), "Profile: %s", p->unit_profile);
    snprintf(b8, sizeof(b8), "Flash Gate: %s", p->flash_safe);
    const char *lines[] = {b0, b1, b2, b3, b4, b5, b6, b7, b8};
    draw_info_lines("BATTERY TELEMETRY", n, p, w, PAGE_BATTERY_INFO, lines, 9);
}

static void draw_page_wifi(const net_state_t *n, const power_state_t *p, const web_state_t *w)
{
    char l0[96], l1[96], l2[96], l3[96], l4[96], l5[96], l6[96], l7[96];
    snprintf(l0, sizeof(l0), "Mode: %s | State: %s", n->mode, n->state);
    snprintf(l1, sizeof(l1), "Iface: %s (scsc_wlan)", n->iface);
    snprintf(l2, sizeof(l2), "SSID: %s", *n->ssid ? n->ssid : "N/A");
    snprintf(l3, sizeof(l3), "IPv4: %s", n->ip);
    snprintf(l4, sizeof(l4), "RSSI: %s dBm", *n->rssi ? n->rssi : "N/A");
    snprintf(l5, sizeof(l5), "AP Pass: %s", *n->ap_pass ? n->ap_pass : "(STA mode)");
    snprintf(l6, sizeof(l6), "Web: http://%s:%d",
             strcmp(n->ip, "N/A") ? n->ip : "192.168.49.1", w->port);
    snprintf(l7, sizeof(l7), "Web PIN: %s (configure Wi-Fi)", w->pin);
    const char *lines[] = {l0, l1, l2, l3, l4, l5, l6, l7};
    draw_info_lines("WI-FI & WEB CONFIG", n, p, w, PAGE_WIFI_INFO, lines, 8);
}

static void draw_page_adb(const ui_state_t *st, const net_state_t *n,
                          const power_state_t *p, const web_state_t *w)
{
    char l0[96], l1[96], l2[96], l3[96], l4[96], l5[96], l6[96];
    snprintf(l0, sizeof(l0), "ADB State: %s", n->adb_state);
    snprintf(l1, sizeof(l1), "Endpoint: %s:%s", n->ip, n->adb_port);
    snprintf(l2, sizeof(l2), "Auth Mode: %s", n->adb_auth);
    snprintf(l3, sizeof(l3), "Prompt Daemon: %s", st->adbd_connected ? "LINKED" : "WAIT_SOCK");
    snprintf(l4, sizeof(l4), "Active Clients: %s", n->adb_clients);
    snprintf(l5, sizeof(l5), "Run: adb connect %s:%s", n->ip, n->adb_port);
    snprintf(l6, sizeof(l6), "Watch pops RSA confirm dialog!");
    const char *lines[] = {l0, l1, l2, l3, l4, l5, l6};
    draw_info_lines("WI-FI ADB AUTH", n, p, w, PAGE_ADB_INFO, lines, 7);
}

static void draw_page_device(const net_state_t *n, const power_state_t *p, const web_state_t *w)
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
    draw_info_lines("DEVICE INFORMATION", n, p, w, PAGE_DEVICE_INFO, lines, 8);
}

static void draw_page_partitions(const net_state_t *n, const power_state_t *p, const web_state_t *w)
{
    const char *lines[] = {
        "PIT: PROJECTX2UL (42 parts)",
        "boot: 64M | init_boot: 16M",
        "vendor_boot: 64M | dtbo: 8M",
        "recovery: 112M | vbmeta: 512K",
        "super: 5840M (7 EROFS parts)",
        "cache: 200M | userdata: f2fs",
        "Web Portal flashes ALL parts",
        "with Tier-2/3 BL/EFS guard!",
    };
    draw_info_lines("PARTITION LAYOUT", n, p, w, PAGE_PARTITION_INFO, lines, 8);
}

static void draw_page_logs(const net_state_t *n, const power_state_t *p, const web_state_t *w)
{
    static char buf[8][64];
    const char *ptrs[8];
    int cnt = 0;
    FILE *f = fopen(g_log_path, "r");
    if (f) {
        char ring[8][64];
        int total = 0;
        char line[256];
        while (fgets(line, sizeof(line), f)) {
            line[strcspn(line, "\r\n")] = '\0';
            snprintf(ring[total % 8], sizeof(ring[0]), "%.60s", line);
            total++;
        }
        fclose(f);
        int start = total > 8 ? total - 8 : 0;
        for (int i = start; i < total; i++) {
            snprintf(buf[cnt], sizeof(buf[0]), "%s", ring[i % 8]);
            ptrs[cnt] = buf[cnt];
            cnt++;
        }
    }
    if (cnt == 0) {
        ptrs[0] = "No logs available yet.";
        cnt = 1;
    }
    draw_info_lines("CONSOLE LOGS", n, p, w, PAGE_LOGS, ptrs, cnt);
}

static void render_ui(const ui_state_t *st, const net_state_t *n,
                      const power_state_t *p, const web_state_t *w,
                      const adb_prompt_t *ap, const flash_req_t *fr)
{
    clear_screen();
    switch (st->page) {
    case PAGE_HOME:           draw_page_home(st, n, p, w); break;
    case PAGE_MORE:           draw_page_more(st, n, p, w); break;
    case PAGE_WEB_FLASH:      draw_page_web_flash(st, n, p, w); break;
    case PAGE_ADB_PROMPT:     draw_page_adb_prompt(st, ap, n, p, w); break;
    case PAGE_FLASH_CONFIRM:  draw_page_flash_confirm(st, fr, n, p, w); break;
    case PAGE_FLASH_PROGRESS: draw_page_flash_progress(st, fr, n, p, w); break;
    case PAGE_MENU:           draw_page_menu(st, n, p, w); break;
    case PAGE_CONFIRM:        draw_page_confirm(st, n, p, w); break;
    case PAGE_WIFI_INFO:      draw_page_wifi(n, p, w); break;
    case PAGE_ADB_INFO:       draw_page_adb(st, n, p, w); break;
    case PAGE_DEVICE_INFO:    draw_page_device(n, p, w); break;
    case PAGE_BATTERY_INFO:   draw_page_battery(n, p, w); break;
    case PAGE_PARTITION_INFO: draw_page_partitions(n, p, w); break;
    case PAGE_LOGS:           draw_page_logs(n, p, w); break;
    }
}

/* ---------- Host Simulator & Live ADB Socket Test Entry Point ---------- */

#ifdef GW_UI_HOST_TEST

static int write_ppm(const char *path)
{
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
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

static int run_adbd_socket_host_test(const char *decision)
{
    int fd = -1;
    for (int i = 0; i < 30 && fd < 0; i++) {
        fd = adbd_connect_socket();
        if (fd < 0) usleep(50000);
    }
    if (fd < 0) {
        fprintf(stderr, "Failed to connect to %s\n", g_adbd_sock);
        return 1;
    }
    struct pollfd pfd = {.fd = fd, .events = POLLIN};
    int r = poll(&pfd, 1, 5000);
    if (r <= 0) {
        fprintf(stderr, "Timeout waiting for PK packet\n");
        close(fd);
        return 1;
    }
    char buf[4096];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    if (n <= 2 || buf[0] != 'P' || buf[1] != 'K') {
        fprintf(stderr, "Unexpected packet (len=%zd)\n", n);
        close(fd);
        return 1;
    }
    buf[n] = '\0';
    adb_prompt_t ap;
    if (!populate_adb_prompt(&ap, buf + 2)) {
        printf("REJECTED=MALFORMED_PK\n");
        fflush(stdout);
        adbd_send_reply(fd, "NO");
        close(fd);
        return 0;
    }
    printf("HOST=%s\nFP=%s\nDECISION=%s\n", ap.host, ap.fp_full, decision);
    fflush(stdout);

    if (!strcmp(decision, "always")) {
        persist_adb_key(ap.raw_pk);
        adbd_send_reply(fd, "OK");
    } else if (!strcmp(decision, "allow_once")) {
        adbd_send_reply(fd, "OK");
    } else {
        adbd_send_reply(fd, "NO");
    }
    close(fd);
    return 0;
}

int main(int argc, char **argv)
{
    init_env_paths();
    const char *out_ppm = NULL;
    const char *adb_pk_arg = NULL;
    const char *adbd_test_auto = NULL;

    ui_state_t st;
    memset(&st, 0, sizeof(st));
    st.page = PAGE_HOME;
    st.adbd_connected = 1;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--net") && i + 1 < argc) g_net_path = argv[++i];
        else if (!strcmp(argv[i], "--power") && i + 1 < argc) g_pwr_path = argv[++i];
        else if (!strcmp(argv[i], "--web") && i + 1 < argc) g_web_path = argv[++i];
        else if (!strcmp(argv[i], "--flash-req") && i + 1 < argc) g_flash_req_path = argv[++i];
        else if (!strcmp(argv[i], "--log") && i + 1 < argc) g_log_path = argv[++i];
        else if (!strcmp(argv[i], "--out") && i + 1 < argc) out_ppm = argv[++i];
        else if (!strcmp(argv[i], "--adb-pk") && i + 1 < argc) adb_pk_arg = argv[++i];
        else if (!strcmp(argv[i], "--adbd-test-auto") && i + 1 < argc) adbd_test_auto = argv[++i];
        else if (!strcmp(argv[i], "--page") && i + 1 < argc) {
            const char *pg = argv[++i];
            if (!strcmp(pg, "home")) st.page = PAGE_HOME;
            else if (!strcmp(pg, "more")) st.page = PAGE_MORE;
            else if (!strcmp(pg, "web")) st.page = PAGE_WEB_FLASH;
            else if (!strcmp(pg, "adb_prompt")) st.page = PAGE_ADB_PROMPT;
            else if (!strcmp(pg, "flash_confirm")) st.page = PAGE_FLASH_CONFIRM;
            else if (!strcmp(pg, "flash_progress")) st.page = PAGE_FLASH_PROGRESS;
            else if (!strcmp(pg, "menu")) st.page = PAGE_MENU;
            else if (!strcmp(pg, "confirm")) { st.page = PAGE_CONFIRM; st.pending_action = ACT_WIRELESS_DOWNLOAD; }
            else if (!strcmp(pg, "wifi")) st.page = PAGE_WIFI_INFO;
            else if (!strcmp(pg, "adb")) st.page = PAGE_ADB_INFO;
            else if (!strcmp(pg, "device")) st.page = PAGE_DEVICE_INFO;
            else if (!strcmp(pg, "battery")) st.page = PAGE_BATTERY_INFO;
            else if (!strcmp(pg, "partitions")) st.page = PAGE_PARTITION_INFO;
            else if (!strcmp(pg, "logs")) st.page = PAGE_LOGS;
        } else if (!strcmp(argv[i], "--sel") && i + 1 < argc) {
            int s = atoi(argv[++i]);
            st.menu_sel = s;
            st.home_sel = s % 4;
            st.more_sel = s % 4;
            st.adb_sel = s % 3;
            st.flash_sel = s % 2;
            st.prog_sel = s % 2;
            st.web_sel = s % 2;
        }
    }

    if (adbd_test_auto) {
        return run_adbd_socket_host_test(adbd_test_auto);
    }

    if (!out_ppm) {
        fprintf(stderr, "Usage: %s --out <file.ppm> [--net f] [--power f] [--web f] [--flash-req f] [--adb-pk str] [--page ...]\n", argv[0]);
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
    web_state_t ws;
    flash_req_t fr;
    adb_prompt_t ap;
    memset(&ap, 0, sizeof(ap));

    load_net_state(&ns);
    load_power_state(&ps);
    load_web_state(&ws);
    if (!strcmp(ws.pin, "000000")) snprintf(ws.pin, sizeof(ws.pin), "482913");
    load_flash_req(&fr);

    if (adb_pk_arg) {
        populate_adb_prompt(&ap, adb_pk_arg);
    } else if (st.page == PAGE_ADB_PROMPT) {
        populate_adb_prompt(&ap, "QAAAAL1mockSampleAndroidAdbPublicKeyPayloadForRenderTest== dev@macbook-pro");
    }

    render_ui(&st, &ns, &ps, &ws, &ap, &fr);
    int rc = write_ppm(out_ppm);
    free(d.draw);
    return rc == 0 ? 0 : 1;
}

#else /* Target SM-L705F DRM + fbdev + 2D Touch + /dev/socket/adbd Runtime */

static void drm_destroy_buffer(struct drm_buf *b)
{
    if (b->map && b->map != MAP_FAILED && b->size > 0)
        munmap(b->map, (size_t)b->size);
    if (d.drm_fd >= 0 && b->fb_id)
        ioctl(d.drm_fd, DRM_IOCTL_MODE_RMFB, &b->fb_id);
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
    if (d.drm_fd < 0) return -1;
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
        if (!crtc) crtc = crtcs[0];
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
    if (d.fb_fd < 0) return -1;
    if (ioctl(d.fb_fd, FBIOGET_VSCREENINFO, &d.var) < 0 ||
        ioctl(d.fb_fd, FBIOGET_FSCREENINFO, &d.fix) < 0 ||
        d.var.bits_per_pixel != 32 || d.var.xres == 0 || d.var.yres == 0)
        return -1;
    d.w = d.var.xres;
    d.h = d.var.yres;
    d.pitch = d.fix.line_length;
    if (d.pitch < d.w * 4 || d.fix.smem_len < (size_t)d.pitch * d.h)
        return -1;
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
        if (ioctl(d.drm_fd, DRM_IOCTL_MODE_DIRTYFB, &dirty) < 0 && errno != ENOSYS && errno != EINVAL)
            logmsg("drm: DIRTYFB warn: %s", strerror(errno));
        d.front = back;
        d.draw = d.buf[!d.front].map;
        d.pitch = d.buf[!d.front].pitch;
        return 0;
    } else if (d.fb_fd >= 0) {
        d.var.yoffset = 0;
        ioctl(d.fb_fd, FBIOPAN_DISPLAY, &d.var);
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
                if (write(fd, buf, (size_t)len) > 0) updated++;
                close(fd);
            }
        }
        closedir(dir);
    }
    if (d.fb_fd >= 0)
        ioctl(d.fb_fd, FBIOBLANK, on ? FB_BLANK_UNBLANK : FB_BLANK_POWERDOWN);
    if (!on && updated == 0 && d.draw) {
        for (uint32_t y = 0; y < d.h; y++)
            memset(d.draw + (size_t)y * d.pitch, 0, (size_t)d.w * 4);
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
    }
}

static void setprop_val(const char *k, const char *v)
{
    const char *argv[] = {"/system/bin/setprop", k, v, NULL};
    run_cmd(argv);
}

/* ---------- 2D Touch + 3-Button Input Management ---------- */

typedef struct {
    int fd;
    char path[64];
    int has_abs_x, abs_x_min, abs_x_max;
    int has_abs_y, abs_y_min, abs_y_max;
    int cur_x_scaled, cur_y_scaled;
    int cur_slot;
    int touch_pressed;
    int touch_pending_syn;
} input_dev_t;

typedef struct {
    int code;
    int is_long_pwr;
    int touch_x;
    int touch_y;
} queued_ev_t;

static input_dev_t g_inputs[MAX_INPUTS];
static int g_ninputs = 0;

static void close_all_inputs(void)
{
    for (int i = 0; i < g_ninputs; i++) {
        if (g_inputs[i].fd >= 0) close(g_inputs[i].fd);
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
    if (!dir) return;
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
        dev->cur_x_scaled = (int)d.w / 2;
        dev->cur_y_scaled = (int)d.h / 2;

        struct input_absinfo ai;
        if (ioctl(fd, EVIOCGABS(ABS_MT_POSITION_X), &ai) == 0 && ai.maximum > ai.minimum) {
            dev->has_abs_x = 1; dev->abs_x_min = ai.minimum; dev->abs_x_max = ai.maximum;
        } else if (ioctl(fd, EVIOCGABS(ABS_X), &ai) == 0 && ai.maximum > ai.minimum) {
            dev->has_abs_x = 1; dev->abs_x_min = ai.minimum; dev->abs_x_max = ai.maximum;
        }
        if (ioctl(fd, EVIOCGABS(ABS_MT_POSITION_Y), &ai) == 0 && ai.maximum > ai.minimum) {
            dev->has_abs_y = 1; dev->abs_y_min = ai.minimum; dev->abs_y_max = ai.maximum;
        } else if (ioctl(fd, EVIOCGABS(ABS_Y), &ai) == 0 && ai.maximum > ai.minimum) {
            dev->has_abs_y = 1; dev->abs_y_min = ai.minimum; dev->abs_y_max = ai.maximum;
        }
        if (dev->has_abs_x || dev->has_abs_y) {
            logmsg("input: %s X=[%d..%d] Y=[%d..%d]", path,
                   dev->abs_x_min, dev->abs_x_max, dev->abs_y_min, dev->abs_y_max);
        }
    }
    closedir(dir);
}

static int scale_coord(int has, int mn, int mx, int raw, uint32_t dim)
{
    if (!has || mx <= mn) return raw;
    long span = (long)mx - (long)mn;
    long norm = (long)raw - (long)mn;
    if (norm < 0) norm = 0;
    if (norm > span) norm = span;
    return (int)(norm * (long)dim / span);
}

static int hit_box(int x, int y, int bx, int by, int bw, int bh)
{
    return (x >= bx && x < bx + bw && y >= by && y < by + bh);
}

static int execute_action(menu_action_t act, ui_state_t *st, web_state_t *ws)
{
    switch (act) {
    case ACT_WEB_FLASH:      st->page = PAGE_WEB_FLASH; st->flash_notice[0] = '\0'; return 0;
    case ACT_WIFI_INFO:      st->page = PAGE_WIFI_INFO; return 0;
    case ACT_ADB_INFO:       st->page = PAGE_ADB_INFO; return 0;
    case ACT_DEVICE_INFO:    st->page = PAGE_DEVICE_INFO; return 0;
    case ACT_BATTERY_INFO:   st->page = PAGE_BATTERY_INFO; return 0;
    case ACT_PARTITION_INFO: st->page = PAGE_PARTITION_INFO; return 0;
    case ACT_VIEW_LOGS:      st->page = PAGE_LOGS; return 0;
    case ACT_STOCK_RECOVERY:
        logmsg("action: disarming web flash & handing off display to stock recovery");
        ws->armed = 0;
        save_web_state(ws);
        setprop_val("ctl.stop", "gw_httpd");
        close_all_inputs();
        display_close();
        setprop_val("ctl.start", "recovery");
        return 1;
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

static void toggle_web_arm(ui_state_t *st, web_state_t *ws, const power_state_t *ps)
{
    st->flash_notice[0] = '\0';
    if (ws->armed) {
        ws->armed = 0;
        ws->armed_at = 0;
        save_web_state(ws);
        logmsg("web_flash: DISARMED by user");
        return;
    }
    if (!strcmp(ps->flash_safe, "BLOCK_TEMP")) {
        snprintf(st->flash_notice, sizeof(st->flash_notice), "BLOCKED: HIGH TEMP (%sC)", ps->temp_c);
        return;
    }
    if (!strcmp(ps->flash_safe, "LOW_BATT")) {
        snprintf(st->flash_notice, sizeof(st->flash_notice), "BLOCKED: LOW BATT (%s%%)", ps->capacity);
        return;
    }
    ws->armed = 1;
    ws->armed_at = now_ms() / 1000LL;
    save_web_state(ws);
    logmsg("web_flash: ARMED by user");
}

static void open_home_tile(int tile, ui_state_t *st)
{
    st->return_page = PAGE_HOME;
    switch (tile) {
    case 0: st->page = PAGE_WEB_FLASH; st->flash_notice[0] = '\0'; break;
    case 1: st->page = PAGE_WIFI_INFO; break;
    case 2: st->page = PAGE_ADB_INFO; break;
    case 3: st->page = PAGE_MORE; st->more_sel = 0; break;
    }
}

static void open_more_tile(int tile, ui_state_t *st)
{
    st->return_page = PAGE_MORE;
    switch (tile) {
    case 0: st->page = PAGE_BATTERY_INFO; break;
    case 1: st->page = PAGE_PARTITION_INFO; break;
    case 2: st->page = PAGE_LOGS; break;
    case 3: st->page = PAGE_MENU; st->menu_sel = 0; st->menu_scroll = 0; break;
    }
}

static void finish_adb_prompt(int decision, int adbd_fd, ui_state_t *st, adb_prompt_t *ap)
{
    if (!ap->active) return;
    if (decision == 2) {
        if (persist_adb_key(ap->raw_pk) < 0)
            logmsg("adbd_auth: WARN ALWAYS_ALLOW persistence partially failed (still authorizing session)");
        adbd_send_reply(adbd_fd, "OK");
    } else if (decision == 1) {
        adbd_send_reply(adbd_fd, "OK");
    } else {
        adbd_send_reply(adbd_fd, "NO");
    }
    ap->active = 0;
    st->page = st->return_page;
}

static void sync_menu_scroll(ui_state_t *st)
{
    const int visible = 6;
    if (st->menu_sel < st->menu_scroll)
        st->menu_scroll = st->menu_sel;
    if (st->menu_sel >= st->menu_scroll + visible)
        st->menu_scroll = st->menu_sel - visible + 1;
    if (st->menu_scroll < 0) st->menu_scroll = 0;
}

int main(void)
{
    init_env_paths();
    d.drm_fd = -1;
    d.fb_fd = -1;
    logmsg("gw_ui %s (TWRP circular UI + adbd auth + web flash) starting for %s", GW_VERSION, GW_MODEL);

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
        logmsg("no display device available; exiting (Wi-Fi ADB & Web remain active)");
        return 1;
    }
    set_brightness(1);
    scan_inputs();

    ui_state_t st, prev_st;
    memset(&st, 0, sizeof(st));
    st.page = PAGE_HOME;
    st.return_page = PAGE_HOME;

    web_state_t ws, prev_ws;
    memset(&ws, 0, sizeof(ws));
    ws.armed = 0;
    ws.port = 8080;
    generate_random_pin(ws.pin, sizeof(ws.pin));
    save_web_state(&ws);

    net_state_t ns, prev_ns;
    power_state_t ps, prev_ps;
    flash_req_t fr, prev_fr;
    adb_prompt_t ap, prev_ap;
    memset(&ap, 0, sizeof(ap));
    memset(&prev_ap, 0, sizeof(prev_ap));

    load_net_state(&ns);
    load_power_state(&ps);
    load_flash_req(&fr);

    int adbd_fd = adbd_connect_socket();
    st.adbd_connected = (adbd_fd >= 0);

    int64_t last_input = now_ms();
    int64_t last_scan = last_input;
    int64_t last_adbd_try = last_input;
    int64_t flash_last_change_ms = last_input;
    int64_t pwr_down_ms = 0;

    render_ui(&st, &ns, &ps, &ws, &ap, &fr);
    if (present() < 0 && d.drm_fd >= 0) {
        logmsg("drm initial present failed, trying fbdev fallback");
        display_close();
        if (fb_open() == 0) {
            render_ui(&st, &ns, &ps, &ws, &ap, &fr);
            present();
        }
    }
    prev_st = st; prev_ns = ns; prev_ps = ps; prev_ws = ws; prev_fr = fr; prev_ap = ap;

    for (;;) {
        int64_t tnow = now_ms();
        if (tnow - last_scan >= 5000LL) {
            scan_inputs();
            last_scan = tnow;
        }
        if (adbd_fd < 0 && (tnow - last_adbd_try >= 2000LL)) {
            adbd_fd = adbd_connect_socket();
            st.adbd_connected = (adbd_fd >= 0);
            last_adbd_try = tnow;
        }

        int flash_in_progress = (!strcmp(fr.status, "BACKING_UP") ||
                                 !strcmp(fr.status, "FLASHING") ||
                                 !strcmp(fr.status, "VERIFYING"));
        int flash_stale = (flash_in_progress && fr.progress == 0 &&
                           (tnow - flash_last_change_ms) > 90000LL);

        /* Auto-disarm Web Flash after 15 min idle (unless actively flashing & not stale) */
        if (ws.armed && ws.armed_at > 0 &&
            !(flash_in_progress && !flash_stale) &&
            strcmp(fr.status, "WAIT_CONFIRM") != 0) {
            if ((tnow / 1000LL) - ws.armed_at >= WEB_ARM_TTL_SEC) {
                ws.armed = 0;
                ws.armed_at = 0;
                save_web_state(&ws);
                logmsg("web_flash: auto-disarmed after TTL");
            }
        }

        /* Poll input devices + /dev/socket/adbd together */
        struct pollfd pfds[MAX_INPUTS + 1];
        int map_idx[MAX_INPUTS + 1];
        int np = 0;
        int adbd_pidx = -1;
        for (int i = 0; i < g_ninputs; i++) {
            if (g_inputs[i].fd >= 0) {
                pfds[np].fd = g_inputs[i].fd;
                pfds[np].events = POLLIN;
                pfds[np].revents = 0;
                map_idx[np] = i;
                np++;
            }
        }
        if (adbd_fd >= 0) {
            adbd_pidx = np;
            pfds[np].fd = adbd_fd;
            pfds[np].events = POLLIN;
            pfds[np].revents = 0;
            map_idx[np] = -1;
            np++;
        }

        int r = poll(pfds, (nfds_t)np, 400);
        int force_redraw = 0;

        /* Handle incoming /dev/socket/adbd packets */
        if (r > 0 && adbd_pidx >= 0 && pfds[adbd_pidx].revents) {
            if (pfds[adbd_pidx].revents & (POLLERR | POLLHUP | POLLNVAL)) {
                logmsg("adbd_auth: socket closed (revents=0x%x), will reconnect", pfds[adbd_pidx].revents);
                close(adbd_fd);
                adbd_fd = -1;
                st.adbd_connected = 0;
                if (ap.active && st.page == PAGE_ADB_PROMPT) {
                    ap.active = 0;
                    st.page = st.return_page;
                }
            } else if (pfds[adbd_pidx].revents & POLLIN) {
                char abuf[4096];
                ssize_t an = read(adbd_fd, abuf, sizeof(abuf) - 1);
                if (an <= 0) {
                    close(adbd_fd);
                    adbd_fd = -1;
                    st.adbd_connected = 0;
                    if (ap.active && st.page == PAGE_ADB_PROMPT) {
                        ap.active = 0;
                        st.page = st.return_page;
                    }
                } else {
                    abuf[an] = '\0';
                    if (an > 2 && abuf[0] == 'P' && abuf[1] == 'K') {
                        if (!populate_adb_prompt(&ap, abuf + 2)) {
                            logmsg("adbd_auth: REJECTED malformed PK payload (control char or oversized)");
                            adbd_send_reply(adbd_fd, "NO");
                        } else {
                            if (st.page != PAGE_ADB_PROMPT)
                                st.return_page = (st.page == PAGE_FLASH_CONFIRM || st.page == PAGE_FLASH_PROGRESS)
                                                 ? PAGE_HOME : st.page;
                            logmsg("adbd_auth: PK prompt host='%s' fp=%s", ap.host, ap.fp_full);
                            st.adb_sel = 0; /* Safe default: DENY */
                            st.page = PAGE_ADB_PROMPT;
                            last_input = now_ms();
                            if (st.blank) {
                                st.blank = 0;
                                set_brightness(1);
                            }
                            force_redraw = 1;
                        }
                    } else if (an >= 2) {
                        logmsg("adbd_auth: event '%c%c' len=%zd", abuf[0], abuf[1], an);
                    }
                }
            }
        }

        /* ADB prompt auto-deny timeout */
        if (ap.active && st.page == PAGE_ADB_PROMPT) {
            int64_t rem = ap.deadline_ms - now_ms();
            if (rem <= 0) {
                logmsg("adbd_auth: prompt timed out -> DENY");
                finish_adb_prompt(0, adbd_fd, &st, &ap);
                force_redraw = 1;
            } else {
                ap.remaining_s = (int)((rem + 999LL) / 1000LL);
            }
        }

        /* Collect hardware key & 2D touch events (Type-B multitouch slot-0 guarded) */
        queued_ev_t queue[32];
        int qlen = 0;
        for (int i = 0; r > 0 && i < np; i++) {
            if (i == adbd_pidx) continue;
            input_dev_t *dev = &g_inputs[map_idx[i]];
            if (pfds[i].revents & (POLLERR | POLLHUP | POLLNVAL)) {
                close(dev->fd);
                dev->fd = -1;
                continue;
            }
            if (!(pfds[i].revents & POLLIN)) continue;

            struct input_event ev;
            while (read(dev->fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
                if (ev.type == EV_ABS && ev.code == ABS_MT_SLOT) {
                    dev->cur_slot = ev.value;
                } else if (ev.type == EV_ABS && ev.code == ABS_MT_POSITION_X) {
                    if (dev->cur_slot == 0)
                        dev->cur_x_scaled = scale_coord(dev->has_abs_x, dev->abs_x_min, dev->abs_x_max, ev.value, d.w);
                } else if (ev.type == EV_ABS && ev.code == ABS_MT_POSITION_Y) {
                    if (dev->cur_slot == 0)
                        dev->cur_y_scaled = scale_coord(dev->has_abs_y, dev->abs_y_min, dev->abs_y_max, ev.value, d.h);
                } else if (ev.type == EV_ABS && ev.code == ABS_X) {
                    dev->cur_x_scaled = scale_coord(dev->has_abs_x, dev->abs_x_min, dev->abs_x_max, ev.value, d.w);
                } else if (ev.type == EV_ABS && ev.code == ABS_Y) {
                    dev->cur_y_scaled = scale_coord(dev->has_abs_y, dev->abs_y_min, dev->abs_y_max, ev.value, d.h);
                } else if (ev.type == EV_ABS && ev.code == ABS_MT_TRACKING_ID) {
                    if (dev->cur_slot == 0) {
                        if (ev.value >= 0 && !dev->touch_pressed) {
                            dev->touch_pressed = 1;
                            dev->touch_pending_syn = 1;
                        } else if (ev.value < 0) {
                            dev->touch_pressed = 0;
                        }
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
                            int64_t dur = now_ms() - pwr_down_ms;
                            pwr_down_ms = 0;
                            if (qlen < 32) {
                                queue[qlen].code = KEY_POWER;
                                queue[qlen].is_long_pwr = (dur >= LONG_PRESS_MS);
                                queue[qlen].touch_x = dev->cur_x_scaled;
                                queue[qlen].touch_y = dev->cur_y_scaled;
                                qlen++;
                            }
                        }
                    } else if (ev.value == 1 && qlen < 32) {
                        queue[qlen].code = ev.code;
                        queue[qlen].is_long_pwr = 0;
                        queue[qlen].touch_x = dev->cur_x_scaled;
                        queue[qlen].touch_y = dev->cur_y_scaled;
                        qlen++;
                    }
                } else if (ev.type == EV_SYN && ev.code == SYN_REPORT) {
                    if (dev->touch_pending_syn && qlen < 32) {
                        queue[qlen].code = BTN_TOUCH;
                        queue[qlen].is_long_pwr = 0;
                        queue[qlen].touch_x = dev->cur_x_scaled;
                        queue[qlen].touch_y = dev->cur_y_scaled;
                        qlen++;
                        logmsg("touch tap (%d,%d)", dev->cur_x_scaled, dev->cur_y_scaled);
                    }
                    dev->touch_pending_syn = 0;
                }
            }
        }

        /* Reload state before handling input so arm/flash checks are fresh */
        load_net_state(&ns);
        load_power_state(&ps);
        load_flash_req(&fr);
        if (memcmp(&fr, &prev_fr, sizeof(fr)) != 0)
            flash_last_change_ms = now_ms();

        flash_in_progress = (!strcmp(fr.status, "BACKING_UP") ||
                             !strcmp(fr.status, "FLASHING") ||
                             !strcmp(fr.status, "VERIFYING"));
        flash_stale = (flash_in_progress && fr.progress == 0 &&
                       (now_ms() - flash_last_change_ms) > 90000LL);

        /* Auto-escape stale waiting-for-stream progress screen after 90s */
        if (st.page == PAGE_FLASH_PROGRESS && flash_stale) {
            logmsg("flash_progress: stream wait timed out after 90s; returning to HOME");
            st.page = PAGE_HOME;
            force_redraw = 1;
        }

        /* Auto-trigger Flash Confirmation or Progress screens from gw_httpd */
        if (!strcmp(fr.status, "WAIT_CONFIRM") && *fr.id &&
            strcmp(fr.id, st.last_flash_id) != 0 &&
            st.page != PAGE_FLASH_CONFIRM) {
            if (st.page != PAGE_ADB_PROMPT)
                st.return_page = st.page;
            st.flash_sel = 0; /* Safe default: NO - CANCEL */
            st.page = PAGE_FLASH_CONFIRM;
            last_input = now_ms();
            if (st.blank) {
                st.blank = 0;
                set_brightness(1);
            }
            force_redraw = 1;
        } else if (flash_in_progress && !flash_stale &&
                   st.page != PAGE_FLASH_PROGRESS) {
            st.page = PAGE_FLASH_PROGRESS;
            last_input = now_ms();
            if (st.blank) {
                st.blank = 0;
                set_brightness(1);
            }
            force_redraw = 1;
        }

        for (int qi = 0; qi < qlen; qi++) {
            int evc = queue[qi].code;
            int is_long = queue[qi].is_long_pwr;
            int tx = queue[qi].touch_x;
            int ty = queue[qi].touch_y;

            last_input = now_ms();
            if (st.blank) {
                st.blank = 0;
                set_brightness(1);
                force_redraw = 1;
                continue;
            }

            int is_touch    = (evc == BTN_TOUCH);
            int act_confirm = (evc == KEY_POWER && !is_long);
            int act_back    = (evc == KEY_POWER && is_long);
            int act_next    = (evc == KEY_APPSELECT || evc == KEY_BACK || evc == KEY_VOLUMEDOWN);
            int act_prev    = (evc == KEY_WINK || evc == KEY_HOMEPAGE ||
                               evc == KEY_STEM_PRIMARY || evc == KEY_VOLUMEUP);

            /* Modal pages first (no navbar escape while confirmation active) */
            if (st.page == PAGE_ADB_PROMPT) {
                if (is_touch) {
                    if (hit_box(tx, ty, 80, 250, 320, 46)) finish_adb_prompt(0, adbd_fd, &st, &ap);
                    else if (hit_box(tx, ty, 80, 298, 320, 46)) finish_adb_prompt(1, adbd_fd, &st, &ap);
                    else if (hit_box(tx, ty, 80, 346, 320, 48)) finish_adb_prompt(2, adbd_fd, &st, &ap);
                } else if (act_back) {
                    finish_adb_prompt(0, adbd_fd, &st, &ap);
                } else if (act_next) {
                    st.adb_sel = (st.adb_sel + 1) % 3;
                } else if (act_prev) {
                    st.adb_sel = (st.adb_sel + 2) % 3;
                } else if (act_confirm) {
                    finish_adb_prompt(st.adb_sel, adbd_fd, &st, &ap);
                }
                continue;
            }

            if (st.page == PAGE_FLASH_CONFIRM) {
                if (is_touch) {
                    if (hit_box(tx, ty, 80, 282, 320, 48)) {
                        snprintf(st.last_flash_id, sizeof(st.last_flash_id), "%s", fr.id);
                        write_flash_ack(fr.id, "DENY");
                        st.page = PAGE_WEB_FLASH;
                    } else if (hit_box(tx, ty, 80, 334, 320, 48)) {
                        snprintf(st.last_flash_id, sizeof(st.last_flash_id), "%s", fr.id);
                        write_flash_ack(fr.id, "APPROVE");
                        st.page = PAGE_FLASH_PROGRESS;
                        st.prog_sel = 0;
                    }
                } else if (act_back) {
                    snprintf(st.last_flash_id, sizeof(st.last_flash_id), "%s", fr.id);
                    write_flash_ack(fr.id, "DENY");
                    st.page = PAGE_WEB_FLASH;
                } else if (act_next || act_prev) {
                    st.flash_sel = !st.flash_sel;
                } else if (act_confirm) {
                    snprintf(st.last_flash_id, sizeof(st.last_flash_id), "%s", fr.id);
                    if (st.flash_sel == 1) {
                        write_flash_ack(fr.id, "APPROVE");
                        st.page = PAGE_FLASH_PROGRESS;
                        st.prog_sel = 0;
                    } else {
                        write_flash_ack(fr.id, "DENY");
                        st.page = PAGE_WEB_FLASH;
                    }
                }
                continue;
            }

            if (st.page == PAGE_FLASH_PROGRESS) {
                int finished = (!strcmp(fr.status, "DONE") || !strcmp(fr.status, "ERROR") ||
                                !strcmp(fr.status, "DENIED") || !strcmp(fr.status, "IDLE"));
                /* Allow long-power escape if stream never started (>10s at 0%) */
                if (!finished) {
                    if (act_back && fr.progress == 0 && (now_ms() - flash_last_change_ms) > 10000LL) {
                        logmsg("flash_progress: manual escape from stalled 0%% stream wait");
                        st.page = PAGE_HOME;
                    }
                    continue;
                }
                if (is_touch) {
                    if (hit_box(tx, ty, 80, 294, 158, 52)) {
                        st.page = PAGE_HOME;
                    } else if (hit_box(tx, ty, 242, 294, 158, 52)) {
                        sync();
                        setprop_val("sys.powerctl", "reboot,recovery");
                    } else if (ty >= 356) {
                        st.page = (tx > 290) ? PAGE_LOGS : PAGE_HOME;
                    }
                } else if (act_next || act_prev) {
                    st.prog_sel = !st.prog_sel;
                } else if (act_back) {
                    st.page = PAGE_HOME;
                } else if (act_confirm) {
                    if (st.prog_sel == 1) {
                        sync();
                        setprop_val("sys.powerctl", "reboot,recovery");
                    } else {
                        st.page = PAGE_HOME;
                    }
                }
                continue;
            }

            /* Global TWRP Bottom Navigation Bar hit-test on non-modal pages */
            if (is_touch && ty >= 356) {
                if (tx < 190) {
                    /* Back */
                    if (st.page == PAGE_CONFIRM) st.page = PAGE_MENU;
                    else if (st.page == PAGE_BATTERY_INFO || st.page == PAGE_PARTITION_INFO ||
                             st.page == PAGE_LOGS || st.page == PAGE_MENU)
                        st.page = (st.return_page == PAGE_MORE) ? PAGE_MORE : PAGE_HOME;
                    else st.page = PAGE_HOME;
                } else if (tx <= 290) {
                    /* Home */
                    st.page = PAGE_HOME;
                } else {
                    /* Console Logs */
                    st.return_page = st.page;
                    st.page = PAGE_LOGS;
                }
                continue;
            }

            if (st.page == PAGE_HOME) {
                if (is_touch) {
                    if (hit_box(tx, ty, 70, 112, 164, 112))       { st.home_sel = 0; open_home_tile(0, &st); }
                    else if (hit_box(tx, ty, 244, 112, 164, 112)) { st.home_sel = 1; open_home_tile(1, &st); }
                    else if (hit_box(tx, ty, 70, 230, 164, 112))  { st.home_sel = 2; open_home_tile(2, &st); }
                    else if (hit_box(tx, ty, 244, 230, 164, 112)) { st.home_sel = 3; open_home_tile(3, &st); }
                } else if (act_next) {
                    st.home_sel = (st.home_sel + 1) % 4;
                } else if (act_prev) {
                    st.home_sel = (st.home_sel + 3) % 4;
                } else if (act_confirm) {
                    open_home_tile(st.home_sel, &st);
                }
            } else if (st.page == PAGE_MORE) {
                if (is_touch) {
                    if (hit_box(tx, ty, 70, 112, 164, 112))       { st.more_sel = 0; open_more_tile(0, &st); }
                    else if (hit_box(tx, ty, 244, 112, 164, 112)) { st.more_sel = 1; open_more_tile(1, &st); }
                    else if (hit_box(tx, ty, 70, 230, 164, 112))  { st.more_sel = 2; open_more_tile(2, &st); }
                    else if (hit_box(tx, ty, 244, 230, 164, 112)) { st.more_sel = 3; open_more_tile(3, &st); }
                } else if (act_back) {
                    st.page = PAGE_HOME;
                } else if (act_next) {
                    st.more_sel = (st.more_sel + 1) % 4;
                } else if (act_prev) {
                    st.more_sel = (st.more_sel + 3) % 4;
                } else if (act_confirm) {
                    open_more_tile(st.more_sel, &st);
                }
            } else if (st.page == PAGE_WEB_FLASH) {
                if (is_touch) {
                    if (hit_box(tx, ty, 70, 256, 340, 48)) {
                        st.web_sel = 0;
                        toggle_web_arm(&st, &ws, &ps);
                    } else if (hit_box(tx, ty, 110, 306, 260, 44)) {
                        st.web_sel = 1;
                        generate_random_pin(ws.pin, sizeof(ws.pin));
                        save_web_state(&ws);
                        logmsg("web_flash: rotated PIN");
                    }
                } else if (act_back) {
                    st.page = PAGE_HOME;
                } else if (act_next || act_prev) {
                    st.web_sel = !st.web_sel;
                } else if (act_confirm) {
                    if (st.web_sel == 0) {
                        toggle_web_arm(&st, &ws, &ps);
                    } else {
                        generate_random_pin(ws.pin, sizeof(ws.pin));
                        save_web_state(&ws);
                    }
                }
            } else if (st.page == PAGE_MENU) {
                sync_menu_scroll(&st);
                if (is_touch) {
                    if (ty < 108) {
                        st.menu_sel = (st.menu_sel + ACT_COUNT - 1) % ACT_COUNT;
                        sync_menu_scroll(&st);
                    } else if (ty >= 348) {
                        st.menu_sel = (st.menu_sel + 1) % ACT_COUNT;
                        sync_menu_scroll(&st);
                    } else {
                        int row = (ty - 108) / (FONT_H + 22);
                        int idx = st.menu_scroll + row;
                        if (row >= 0 && row < 6 && idx < ACT_COUNT) {
                            if (idx == st.menu_sel) {
                                act_confirm = 1; /* Second tap on focused item executes */
                            } else {
                                st.menu_sel = idx;
                                sync_menu_scroll(&st);
                            }
                        }
                    }
                }
                if (act_back) {
                    st.page = PAGE_HOME;
                } else if (act_next) {
                    st.menu_sel = (st.menu_sel + 1) % ACT_COUNT;
                    sync_menu_scroll(&st);
                } else if (act_prev) {
                    st.menu_sel = (st.menu_sel + ACT_COUNT - 1) % ACT_COUNT;
                    sync_menu_scroll(&st);
                } else if (act_confirm) {
                    if (MENU_ITEMS[st.menu_sel].high_risk) {
                        st.pending_action = (menu_action_t)st.menu_sel;
                        st.confirm_sel = 0;
                        st.page = PAGE_CONFIRM;
                    } else {
                        if (execute_action((menu_action_t)st.menu_sel, &st, &ws))
                            return 0;
                    }
                }
            } else if (st.page == PAGE_CONFIRM) {
                if (is_touch) {
                    if (hit_box(tx, ty, 90, 262, 300, 46)) st.page = PAGE_MENU;
                    else if (hit_box(tx, ty, 90, 312, 300, 46)) {
                        if (execute_action(st.pending_action, &st, &ws))
                            return 0;
                        st.page = PAGE_MENU;
                    }
                } else if (act_back) {
                    st.page = PAGE_MENU;
                } else if (act_next || act_prev) {
                    st.confirm_sel = !st.confirm_sel;
                } else if (act_confirm) {
                    if (st.confirm_sel == 1) {
                        if (execute_action(st.pending_action, &st, &ws))
                            return 0;
                    }
                    st.page = PAGE_MENU;
                }
            } else {
                if (act_confirm || act_back || act_next || act_prev || is_touch)
                    st.page = PAGE_HOME;
            }
        }

        /* Never auto-blank while ADB prompt or active non-stale Flash is running */
        int keep_awake = (st.page == PAGE_ADB_PROMPT ||
                          st.page == PAGE_FLASH_CONFIRM ||
                          (st.page == PAGE_FLASH_PROGRESS && !flash_stale));
        if (!keep_awake && qlen == 0 && !st.blank && (now_ms() - last_input > IDLE_BLANK_MS)) {
            st.blank = 1;
            set_brightness(0);
            continue;
        }

        if (!st.blank) {
            int dirty = force_redraw ||
                        (memcmp(&st, &prev_st, sizeof(st)) != 0) ||
                        (memcmp(&ns, &prev_ns, sizeof(ns)) != 0) ||
                        (memcmp(&ps, &prev_ps, sizeof(ps)) != 0) ||
                        (memcmp(&ws, &prev_ws, sizeof(ws)) != 0) ||
                        (memcmp(&fr, &prev_fr, sizeof(fr)) != 0) ||
                        (memcmp(&ap, &prev_ap, sizeof(ap)) != 0);
            if (dirty) {
                render_ui(&st, &ns, &ps, &ws, &ap, &fr);
                present();
                prev_st = st; prev_ns = ns; prev_ps = ps;
                prev_ws = ws; prev_fr = fr; prev_ap = ap;
            }
        }
    }
}
#endif
