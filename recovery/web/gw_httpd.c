/*
 * GW-Advanced Recovery Web Portal & All-Partition Flash Server (gw_httpd v1.0-rc1)
 * Target: Samsung Galaxy Watch Ultra (SM-L705F / 32-bit ARMv7 static binary)
 *
 * Security & Reliability Hardening (Pro-Audit Round 2):
 *   - Constant-time 6-digit watch PIN on ALL mutating, backup, scan, and log endpoints
 *   - Hardware ARMED + TTL + power safety gate + physical on-watch confirmation handshake
 *   - Parent SIGCHLD reaper (capped at MAX_WORKERS=16) with child SIG_DFL restore so
 *     waitpid() always succeeds for /cache mount/umount & mf_cli (zero ECHILD!)
 *   - Shared /tmp/gw_cache.lock flock serialization across gw_ui, gw_httpd, and gw_wifiadb
 *   - Strict KV sanitization & 64-hex SHA-256 validation (zero watch-confirm spoofing)
 *   - statvfs() headroom check + verified pre-flash auto-backup abort-on-failure
 *   - Single-use direct-stream grant binds TOKEN, PART, SIZE, UNSP_SZ, FORMAT, TIER, SHA256
 *   - fsync() + posix_fadvise(POSIX_FADV_DONTNEED) + reopen read-back verification for RAW
 *   - Strict unsigned integer parsing, chunked-TE rejection, and post-auth 100-Continue
 */

#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifdef __linux__
#include <linux/fs.h>
#endif

#include "sha256.h"
#include "sparse_stream.h"
#include "web_ui.h"

#ifndef GW_VERSION
#define GW_VERSION "v1.0-rc1"
#endif

#define STAGED_MAX_BYTES   (160ULL * 1024ULL * 1024ULL)
#define BACKUP_AUTO_MAX    (128ULL * 1024ULL * 1024ULL)
#define TMP_HEADROOM_MIN   (16ULL  * 1024ULL * 1024ULL)
#define CONFIRM_TIMEOUT_S  90
#define HEADER_MAX_BYTES   16384
#define MAX_WORKERS        16

static const char *g_bind_addr      = "0.0.0.0";
static int         g_port           = 8080;
static const char *g_net_path       = "/tmp/gw_net.state";
static const char *g_pwr_path       = "/tmp/gw_power.state";
static const char *g_web_path       = "/tmp/gw_web.state";
static const char *g_flash_req_path = "/tmp/gw_flash_req.state";
static const char *g_flash_ack_path = "/tmp/gw_flash_ack.state";
static const char *g_grant_path     = "/tmp/gw_stream_grant.state";
static const char *g_lock_path      = "/tmp/gw_flash.lock";
static const char *g_cache_lock     = "/tmp/gw_cache.lock";
static const char *g_cancel_path    = "/tmp/gw_flash_cancel.flag";
static const char *g_stage_path     = "/tmp/gw_flash_stage.img";
static const char *g_prev_bak_path  = "/tmp/gw_prev_partition.img";
static const char *g_tmp_dir        = "/tmp/gw-recovery";
static const char *g_by_name_dir    = "/dev/block/by-name";
static const char *g_adb_keys_prod  = "/product/etc/security/adb_keys";
static const char *g_adb_keys_data  = "/data/misc/adb/adb_keys";
static const char *g_cache_dev      = "/dev/block/by-name/cache";
static const char *g_cache_override = NULL;
static const char *g_log_path       = "/tmp/gw_httpd.log";
static const char *g_wifi_log_path  = "/tmp/gw_wifiadb.log";
static const char *g_ui_log_path    = "/tmp/gw_ui.log";

static volatile sig_atomic_t g_active_workers = 0;

static void sigchld_reaper(int sig)
{
    (void)sig;
    int saved = errno;
    while (waitpid(-1, NULL, WNOHANG) > 0) {
        if (g_active_workers > 0)
            g_active_workers--;
    }
    errno = saved;
}

static void init_env(void)
{
    const char *v;
    if ((v = getenv("GW_HTTP_BIND")) && *v) g_bind_addr = v;
    if ((v = getenv("GW_HTTP_PORT")) && *v) g_port = atoi(v);
    if ((v = getenv("GW_NET_STATE")) && *v) g_net_path = v;
    if ((v = getenv("GW_POWER_STATE")) && *v) g_pwr_path = v;
    if ((v = getenv("GW_WEB_STATE")) && *v) g_web_path = v;
    if ((v = getenv("GW_FLASH_REQ")) && *v) g_flash_req_path = v;
    if ((v = getenv("GW_FLASH_ACK")) && *v) g_flash_ack_path = v;
    if ((v = getenv("GW_STREAM_GRANT")) && *v) g_grant_path = v;
    if ((v = getenv("GW_FLASH_LOCK")) && *v) g_lock_path = v;
    if ((v = getenv("GW_CACHE_LOCK")) && *v) g_cache_lock = v;
    if ((v = getenv("GW_FLASH_CANCEL")) && *v) g_cancel_path = v;
    if ((v = getenv("GW_FLASH_STAGE")) && *v) g_stage_path = v;
    if ((v = getenv("GW_PREV_BAK_PATH")) && *v) g_prev_bak_path = v;
    if ((v = getenv("GW_TMP")) && *v) g_tmp_dir = v;
    if ((v = getenv("GW_BY_NAME_DIR")) && *v) g_by_name_dir = v;
    if ((v = getenv("GW_ADB_KEYS_PROD")) && *v) g_adb_keys_prod = v;
    if ((v = getenv("GW_ADB_KEYS_DATA")) && *v) g_adb_keys_data = v;
    if ((v = getenv("GW_CACHE_DEV")) && *v) g_cache_dev = v;
    if ((v = getenv("GW_CACHE_DIR_OVERRIDE")) && *v) g_cache_override = v;
    if ((v = getenv("GW_HTTPD_LOG")) && *v) g_log_path = v;
    if ((v = getenv("GW_LOG")) && *v) g_wifi_log_path = v;
    if ((v = getenv("GW_UI_LOG")) && *v) g_ui_log_path = v;
}

static void hlog(const char *fmt, ...)
{
    FILE *f = fopen(g_log_path, "a");
    if (!f) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

static int64_t mono_sec(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec;
}

/* Safe snprintf append helper that never lets pos exceed cap */
static void buf_append(char *buf, size_t cap, size_t *pos, const char *fmt, ...)
{
    if (*pos >= cap) return;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf + *pos, cap - *pos, fmt, ap);
    va_end(ap);
    if (n > 0) {
        if ((size_t)n >= cap - *pos)
            *pos = cap - 1;
        else
            *pos += (size_t)n;
    }
}

/* ---------- String / Validation / JSON / URL Helpers ---------- */

static int hex_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int parse_u64_strict(const char *s, uint64_t *out)
{
    if (!s || !*s) return 0;
    while (*s == ' ' || *s == '\t') s++;
    if (!isdigit((unsigned char)*s)) return 0; /* Reject '-' / '+' / garbage */
    const char *p = s;
    while (*p && isdigit((unsigned char)*p)) p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != '\0') return 0;
    errno = 0;
    char *end = NULL;
    unsigned long long v = strtoull(s, &end, 10);
    if (errno == ERANGE || end == s) return 0;
    *out = (uint64_t)v;
    return 1;
}

static int valid_sha256_hex(const char *s)
{
    if (!s || strlen(s) != 64) return 0;
    for (int i = 0; i < 64; i++) {
        if (hex_val(s[i]) < 0) return 0;
    }
    return 1;
}

static void sanitize_kv_val(const char *in, char *out, size_t cap)
{
    if (!out || cap == 0) return;
    size_t o = 0;
    for (; in && *in && o + 1 < cap; in++) {
        unsigned char c = (unsigned char)*in;
        if (c < 0x20 || c == 0x7f) out[o++] = ' ';
        else out[o++] = (char)c;
    }
    out[o] = '\0';
}

static void url_decode(const char *src, char *dst, size_t cap)
{
    size_t o = 0;
    while (*src && o + 1 < cap) {
        if (*src == '%' && src[1] && src[2]) {
            int hi = hex_val(src[1]), lo = hex_val(src[2]);
            if (hi >= 0 && lo >= 0) {
                dst[o++] = (char)((hi << 4) | lo);
                src += 3;
                continue;
            }
        } else if (*src == '+') {
            dst[o++] = ' ';
            src++;
            continue;
        }
        dst[o++] = *src++;
    }
    dst[o] = '\0';
}

static int query_param(const char *query, const char *key, char *out, size_t cap)
{
    if (!query || !key || !out || cap == 0) return 0;
    out[0] = '\0';
    size_t klen = strlen(key);
    const char *p = query;
    while (*p) {
        const char *amp = strchr(p, '&');
        size_t seg = amp ? (size_t)(amp - p) : strlen(p);
        if (seg > klen && strncmp(p, key, klen) == 0 && p[klen] == '=') {
            char raw[256];
            size_t vlen = seg - klen - 1;
            if (vlen >= sizeof(raw)) vlen = sizeof(raw) - 1;
            memcpy(raw, p + klen + 1, vlen);
            raw[vlen] = '\0';
            url_decode(raw, out, cap);
            return 1;
        }
        if (!amp) break;
        p = amp + 1;
    }
    return 0;
}

static void json_escape(const char *src, char *dst, size_t cap)
{
    size_t o = 0;
    for (; src && *src && o + 7 < cap; src++) {
        unsigned char c = (unsigned char)*src;
        if (c == '"' || c == '\\') {
            dst[o++] = '\\';
            dst[o++] = (char)c;
        } else if (c == '\n') {
            dst[o++] = '\\'; dst[o++] = 'n';
        } else if (c == '\r') {
            dst[o++] = '\\'; dst[o++] = 'r';
        } else if (c == '\t') {
            dst[o++] = '\\'; dst[o++] = 't';
        } else if (c < 0x20 || c == '<' || c == '>' || c == '&') {
            o += (size_t)snprintf(dst + o, cap - o, "\\u%04x", c);
        } else {
            dst[o++] = (char)c;
        }
    }
    dst[o] = '\0';
}

static int ct_pin_equal(const char *a, const char *b)
{
    if (!a || !b) return 0;
    if (strlen(a) != 6 || strlen(b) != 6) return 0;
    unsigned char diff = 0;
    for (int i = 0; i < 6; i++) {
        if (!isdigit((unsigned char)a[i]) || !isdigit((unsigned char)b[i]))
            return 0;
        diff |= (unsigned char)(a[i] ^ b[i]);
    }
    return diff == 0;
}

static int valid_part_name(const char *name)
{
    if (!name || !*name || strlen(name) > 63) return 0;
    if (name[0] == '.') return 0;
    if (strstr(name, "..") != NULL) return 0;
    for (const char *p = name; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (!(isalnum(c) || c == '_' || c == '-' || c == '.'))
            return 0;
    }
    return 1;
}

static const char *classify_partition_tier(const char *name)
{
    static const char *const EFS_LIST[] = {
        "efs", "sec_efs", "cpefs", "nvdata", "nvram", "persist", "steady",
        "misc", "frp", "modemst1", "modemst2", "fsg", "efs_backup", NULL
    };
    static const char *const BL_LIST[] = {
        "sboot", "sboot_a", "sboot_b", "tzsw", "harx", "ldfw", "keystorage",
        "uh", "up_param", "param", "cm", "bota", "bota0", "bota1", "bota2",
        "pit", "modem", "cp_debug", "radio", "nad_refer", "nad_fw", "bl1",
        "bl2", "el3_mon", "epbl", "ect", "tzar", "vaultkeeper", "spu",
        "efuse", "dqmdbg", "dtb", NULL
    };
    for (int i = 0; EFS_LIST[i]; i++)
        if (strcmp(name, EFS_LIST[i]) == 0) return "efs_danger";
    if (strncmp(name, "efs", 3) == 0) return "efs_danger";
    for (int i = 0; BL_LIST[i]; i++)
        if (strcmp(name, BL_LIST[i]) == 0) return "critical_bl";
    if (strncmp(name, "cp_", 3) == 0 || strncmp(name, "sboot", 5) == 0)
        return "critical_bl";
    return "standard";
}

/* ---------- State File & Disk Space Helpers ---------- */

static int read_kv_value(const char *path, const char *key, char *out, size_t cap)
{
    out[0] = '\0';
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    char line[256];
    size_t klen = strlen(key);
    while (fgets(line, sizeof(line), f)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (strncmp(line, key, klen) == 0 && line[klen] == '=') {
            snprintf(out, cap, "%s", line + klen + 1);
            fclose(f);
            return 1;
        }
    }
    fclose(f);
    return 0;
}

static int check_tmp_free_bytes(const char *filepath, uint64_t need_bytes, char *err, size_t errsz)
{
    char dir[256];
    snprintf(dir, sizeof(dir), "%s", filepath);
    char *sl = strrchr(dir, '/');
    if (sl && sl != dir) *sl = '\0';
    else snprintf(dir, sizeof(dir), "/tmp");
    struct statvfs sv;
    if (statvfs(dir, &sv) < 0)
        return 1; /* Don't block if statvfs unavailable */
    uint64_t avail = (uint64_t)sv.f_bavail * (uint64_t)sv.f_frsize;
    uint64_t req = need_bytes + TMP_HEADROOM_MIN;
    if (req < need_bytes) req = need_bytes;
    if (avail < req) {
        snprintf(err, errsz, "Insufficient /tmp RAM space: need %llu MiB, available %llu MiB",
                 (unsigned long long)(req / 1048576ULL), (unsigned long long)(avail / 1048576ULL));
        return 0;
    }
    return 1;
}

static int check_pin_and_web(const char *pin, int require_armed, char *err, size_t errsz)
{
    char cur_pin[32], armed_s[16], armed_at_s[32], ttl_s[32];
    if (!read_kv_value(g_web_path, "PIN", cur_pin, sizeof(cur_pin))) {
        snprintf(err, errsz, "Watch PIN not initialized yet");
        return 0;
    }
    if (!ct_pin_equal(pin, cur_pin)) {
        snprintf(err, errsz, "Invalid 6-digit watch PIN");
        return 0;
    }
    if (require_armed) {
        read_kv_value(g_web_path, "ARMED", armed_s, sizeof(armed_s));
        if (atoi(armed_s) != 1) {
            snprintf(err, errsz, "Web Flash is DISARMED on watch (tap ARM WEB FLASH first)");
            return 0;
        }
        if (read_kv_value(g_web_path, "ARMED_AT", armed_at_s, sizeof(armed_at_s)) &&
            read_kv_value(g_web_path, "ARM_TTL", ttl_s, sizeof(ttl_s))) {
            int64_t armed_at = strtoll(armed_at_s, NULL, 10);
            int64_t ttl = strtoll(ttl_s, NULL, 10);
            if (armed_at > 0 && ttl > 0 && (mono_sec() - armed_at) > ttl) {
                snprintf(err, errsz, "Web Flash arm window expired (re-arm on watch)");
                return 0;
            }
        }
        char fsafe[32];
        if (read_kv_value(g_pwr_path, "FLASH_SAFE", fsafe, sizeof(fsafe))) {
            if (!strcmp(fsafe, "BLOCK_TEMP") || !strcmp(fsafe, "LOW_BATT")) {
                snprintf(err, errsz, "Blocked by watch power safety gate: %s", fsafe);
                return 0;
            }
        }
    }
    return 1;
}

static void write_flash_req_state(const char *id, const char *status,
                                  const char *part, const char *tier,
                                  const char *mode, const char *fmt,
                                  uint64_t size_bytes, uint64_t part_bytes,
                                  const char *sha256, int progress, const char *msg)
{
    char sid[64], sst[32], sp[64], stier[32], smode[24], sfmt[24], ssha[96], smsg[160];
    sanitize_kv_val(id ? id : "", sid, sizeof(sid));
    sanitize_kv_val(status ? status : "IDLE", sst, sizeof(sst));
    sanitize_kv_val(part ? part : "", sp, sizeof(sp));
    sanitize_kv_val(tier ? tier : "standard", stier, sizeof(stier));
    sanitize_kv_val(mode ? mode : "STAGED", smode, sizeof(smode));
    sanitize_kv_val(fmt ? fmt : "RAW", sfmt, sizeof(sfmt));
    sanitize_kv_val(sha256 ? sha256 : "", ssha, sizeof(ssha));
    sanitize_kv_val(msg ? msg : "", smsg, sizeof(smsg));

    char tmp[256];
    snprintf(tmp, sizeof(tmp), "%s.new", g_flash_req_path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return;
    FILE *f = fdopen(fd, "w");
    if (!f) { close(fd); return; }
    fprintf(f, "ID=%s\nSTATUS=%s\nPART=%s\nTIER=%s\nMODE=%s\nFORMAT=%s\n"
               "SIZE_BYTES=%llu\nPART_BYTES=%llu\nSHA256=%s\nPROGRESS=%d\nMSG=%s\n",
            sid, sst, sp, stier, smode, sfmt,
            (unsigned long long)size_bytes, (unsigned long long)part_bytes,
            ssha, progress, smsg);
    fclose(f);
    rename(tmp, g_flash_req_path);
}

static void gen_job_id(char out[33])
{
    uint8_t b[12];
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        if (read(fd, b, sizeof(b)) != (ssize_t)sizeof(b))
            memset(b, (int)(mono_sec() & 0xff), sizeof(b));
        close(fd);
    } else {
        memset(b, (int)(getpid() & 0xff), sizeof(b));
    }
    static const char H[] = "0123456789abcdef";
    for (int i = 0; i < 12; i++) {
        out[i * 2]     = H[(b[i] >> 4) & 0xf];
        out[i * 2 + 1] = H[b[i] & 0xf];
    }
    out[24] = '\0';
}

static int resolve_partition(const char *name, char *dev_path, size_t dcap, uint64_t *size_out)
{
    if (!valid_part_name(name)) return -1;
    snprintf(dev_path, dcap, "%s/%s", g_by_name_dir, name);
    int fd = open(dev_path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) < 0) {
        close(fd);
        return -1;
    }
    uint64_t sz = 0;
    if (S_ISBLK(st.st_mode)) {
#ifdef BLKGETSIZE64
        if (ioctl(fd, BLKGETSIZE64, &sz) < 0) {
            close(fd);
            return -1;
        }
#else
        close(fd);
        return -1;
#endif
    } else if (S_ISREG(st.st_mode)) {
#ifdef GW_HTTPD_HOST_TEST
        sz = (uint64_t)st.st_size;
#else
        close(fd);
        return -1;
#endif
    } else {
        close(fd);
        return -1;
    }
    close(fd);
    if (size_out) *size_out = sz;
    return 0;
}

/* ---------- HTTP I/O Helpers ---------- */

static int send_all(int fd, const void *buf, size_t len)
{
    const uint8_t *p = (const uint8_t *)buf;
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, p + sent, len - sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        sent += (size_t)n;
    }
    return 0;
}

static void send_100_continue(int fd, int expect_continue)
{
    if (!expect_continue) return;
    const char *cont = "HTTP/1.1 100 Continue\r\n\r\n";
    send_all(fd, cont, strlen(cont));
}

static void send_response(int fd, int code, const char *status,
                          const char *ctype, const void *body, size_t blen)
{
    char hdr[512];
    int hlen = snprintf(hdr, sizeof(hdr),
                        "HTTP/1.1 %d %s\r\n"
                        "Content-Type: %s\r\n"
                        "Content-Length: %zu\r\n"
                        "Cache-Control: no-store\r\n"
                        "Connection: close\r\n\r\n",
                        code, status, ctype, blen);
    send_all(fd, hdr, (size_t)hlen);
    if (body && blen > 0)
        send_all(fd, body, blen);
}

static void send_json(int fd, int code, const char *status, const char *json)
{
    send_response(fd, code, status, "application/json; charset=utf-8", json, strlen(json));
}

static void send_json_error(int fd, int code, const char *status, const char *errmsg)
{
    char esc[512], body[640];
    json_escape(errmsg, esc, sizeof(esc));
    snprintf(body, sizeof(body), "{\"ok\":false,\"error\":\"%s\"}", esc);
    send_json(fd, code, status, body);
}

typedef struct {
    int fd;
    uint8_t *prebuf;
    size_t prelen;
    size_t preoff;
    uint64_t remaining;
    gw_sha256_ctx_t *sha;
} http_body_reader_t;

static ssize_t http_body_read(void *ctx, uint8_t *buf, size_t len)
{
    http_body_reader_t *r = (http_body_reader_t *)ctx;
    if (r->remaining == 0) return 0;
    if ((uint64_t)len > r->remaining) len = (size_t)r->remaining;
    size_t got = 0;
    if (r->preoff < r->prelen) {
        size_t avail = r->prelen - r->preoff;
        size_t take = avail < len ? avail : len;
        memcpy(buf, r->prebuf + r->preoff, take);
        r->preoff += take;
        got = take;
    } else {
        ssize_t n;
        do {
            n = recv(r->fd, buf, len, 0);
        } while (n < 0 && errno == EINTR);
        if (n <= 0) return n;
        got = (size_t)n;
    }
    r->remaining -= got;
    if (r->sha && got > 0)
        gw_sha256_update(r->sha, buf, got);
    return (ssize_t)got;
}

typedef struct {
    int fd;
} fd_reader_t;

static ssize_t fd_read_cb(void *ctx, uint8_t *buf, size_t len)
{
    fd_reader_t *r = (fd_reader_t *)ctx;
    ssize_t n;
    do {
        n = read(r->fd, buf, len);
    } while (n < 0 && errno == EINTR);
    return n;
}

/* ---------- Persistence Helpers (Shared /tmp/gw_cache.lock) ---------- */

static void mkdir_p_dir(const char *dir)
{
    char buf[256];
    snprintf(buf, sizeof(buf), "%s", dir);
    for (char *p = buf + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(buf, 0755);
            *p = '/';
        }
    }
    mkdir(buf, 0755);
}

static int write_file_atomic(const char *path, const char *content, mode_t mode)
{
    char dir[256];
    snprintf(dir, sizeof(dir), "%s", path);
    char *sl = strrchr(dir, '/');
    if (sl && sl != dir) { *sl = '\0'; mkdir_p_dir(dir); }
    char tmp[300];
    snprintf(tmp, sizeof(tmp), "%s.new", path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, mode);
    if (fd < 0) return -1;
    size_t len = strlen(content);
    if (len > 0 && gw_write_all_fd(fd, (const uint8_t *)content, len) < 0) {
        close(fd);
        unlink(tmp);
        return -1;
    }
    fsync(fd);
    close(fd);
    chmod(tmp, mode);
    return rename(tmp, path);
}

static int persist_to_cache_file(const char *rel_name, const char *content, mode_t mode)
{
    int lfd = open(g_cache_lock, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (lfd >= 0) flock(lfd, LOCK_EX);

    int rc = -1;
    if (g_cache_override && *g_cache_override) {
        char dst[320];
        snprintf(dst, sizeof(dst), "%s/%s", g_cache_override, rel_name);
        rc = write_file_atomic(dst, content, mode);
        if (lfd >= 0) { flock(lfd, LOCK_UN); close(lfd); }
        return rc;
    }
#ifndef GW_HTTPD_HOST_TEST
    /* Under TWRP, /cache is already mounted rw; write directly to avoid ext4 EBUSY. */
    int cache_mounted_rw = 0;
    {
        FILE *mf = fopen("/proc/mounts", "r");
        if (mf) {
            char mline[512];
            while (fgets(mline, sizeof(mline), mf)) {
                char dev[128], mnt[128], fs[64], opts[192];
                if (sscanf(mline, "%127s %127s %63s %191s", dev, mnt, fs, opts) == 4 &&
                    strcmp(mnt, "/cache") == 0 &&
                    (strncmp(opts, "rw", 2) == 0 || strstr(opts, ",rw") != NULL)) {
                    cache_mounted_rw = 1;
                    break;
                }
            }
            fclose(mf);
        }
    }
    if (cache_mounted_rw) {
        mkdir("/cache/gw-recovery", 0700);
        char dst[320];
        snprintf(dst, sizeof(dst), "/cache/gw-recovery/%s", rel_name);
        rc = write_file_atomic(dst, content, mode);
        sync();
    } else {
        mkdir("/tmp/gw-cache-web", 0700);
        pid_t p = fork();
        if (p == 0) {
            execl("/system/bin/mount", "mount", "-t", "ext4", g_cache_dev, "/tmp/gw-cache-web", (char *)NULL);
            _exit(127);
        }
        int st = 1;
        if (p > 0 && waitpid(p, &st, 0) == p && WIFEXITED(st) && WEXITSTATUS(st) == 0) {
            mkdir("/tmp/gw-cache-web/gw-recovery", 0700);
            char dst[320];
            snprintf(dst, sizeof(dst), "/tmp/gw-cache-web/gw-recovery/%s", rel_name);
            rc = write_file_atomic(dst, content, mode);
            sync();
            pid_t u = fork();
            if (u == 0) {
                execl("/system/bin/umount", "umount", "/tmp/gw-cache-web", (char *)NULL);
                _exit(127);
            }
            int ust = 1;
            if (u > 0 && waitpid(u, &ust, 0) == u) {
                if (!WIFEXITED(ust) || WEXITSTATUS(ust) != 0)
                    hlog("cache_persist: WARN umount /tmp/gw-cache-web failed");
            }
        } else {
            hlog("cache_persist: WARN mount %s failed for %s", g_cache_dev, rel_name);
        }
    }
#endif
    if (lfd >= 0) { flock(lfd, LOCK_UN); close(lfd); }
    return rc;
}

/* ---------- Watch Physical Confirmation Wait Loop ---------- */

static int wait_watch_confirm(const char *job_id, char *err, size_t errsz)
{
    unlink(g_cancel_path);
    int64_t deadline = mono_sec() + CONFIRM_TIMEOUT_S;
    while (mono_sec() < deadline) {
        if (access(g_cancel_path, F_OK) == 0) {
            unlink(g_cancel_path);
            snprintf(err, errsz, "Flash cancelled by user");
            return -1;
        }
        char ack_id[64], dec[32];
        if (read_kv_value(g_flash_ack_path, "ID", ack_id, sizeof(ack_id)) &&
            strcmp(ack_id, job_id) == 0) {
            read_kv_value(g_flash_ack_path, "DECISION", dec, sizeof(dec));
            unlink(g_flash_ack_path);
            if (strcmp(dec, "APPROVE") == 0)
                return 0;
            snprintf(err, errsz, "Flash DENIED on watch screen");
            return -1;
        }
        usleep(200000);
    }
    snprintf(err, errsz, "Watch confirmation timed out (%ds)", CONFIRM_TIMEOUT_S);
    return -1;
}

typedef struct {
    const char *job_id;
    const char *part;
    const char *tier;
    const char *mode;
    const char *fmt;
    uint64_t size_bytes;
    uint64_t part_bytes;
    const char *sha;
    int last_pct;
} prog_ctx_t;

static void update_flash_progress_cb(void *ctx, uint64_t done, uint64_t total)
{
    prog_ctx_t *pc = (prog_ctx_t *)ctx;
    int pct = (total > 0) ? (int)((done * 100ULL) / total) : 0;
    if (pct > 100) pct = 100;
    if (pct != pc->last_pct && (pct == 100 || pct - pc->last_pct >= 2)) {
        pc->last_pct = pct;
        write_flash_req_state(pc->job_id, "FLASHING", pc->part, pc->tier,
                              pc->mode, pc->fmt, pc->size_bytes, pc->part_bytes,
                              pc->sha, pct, "Writing partition blocks...");
    }
}

/* ---------- API Endpoint Handlers ---------- */

static void append_kv_json_obj(char *dst, size_t cap, size_t *pos, const char *path, int redact_secrets)
{
    buf_append(dst, cap, pos, "{");
    FILE *f = fopen(path, "r");
    int first = 1;
    if (f) {
        char line[256];
        while (fgets(line, sizeof(line), f)) {
            line[strcspn(line, "\r\n")] = '\0';
            char *eq = strchr(line, '=');
            if (!eq) continue;
            *eq = '\0';
            char lk[64];
            size_t i = 0;
            for (; line[i] && i + 1 < sizeof(lk); i++)
                lk[i] = (char)tolower((unsigned char)line[i]);
            lk[i] = '\0';
            if (redact_secrets && (!strcmp(lk, "pin") || !strcmp(lk, "ap_pass")))
                continue;
            char ek[128], ev[512];
            json_escape(lk, ek, sizeof(ek));
            json_escape(eq + 1, ev, sizeof(ev));
            if (*pos + strlen(ek) + strlen(ev) + 24 < cap) {
                if (!strcmp(lk, "armed") || !strcmp(lk, "port") || !strcmp(lk, "progress"))
                    buf_append(dst, cap, pos, "%s\"%s\":%d", first ? "" : ",", ek, atoi(eq + 1));
                else
                    buf_append(dst, cap, pos, "%s\"%s\":\"%s\"", first ? "" : ",", ek, ev);
                first = 0;
            }
        }
        fclose(f);
    }
    buf_append(dst, cap, pos, "}");
}

static void handle_api_status(int cfd)
{
    char *buf = (char *)malloc(8192);
    if (!buf) { send_json_error(cfd, 500, "Internal Error", "OOM"); return; }
    size_t pos = 0;
    buf_append(buf, 8192, &pos, "{\"ok\":true,\"version\":\"%s\",\"net\":", GW_VERSION);
    append_kv_json_obj(buf, 8192, &pos, g_net_path, 1); /* Omit ap_pass unauthenticated */
    buf_append(buf, 8192, &pos, ",\"power\":");
    append_kv_json_obj(buf, 8192, &pos, g_pwr_path, 1);
    char armed_s[16], port_s[16];
    read_kv_value(g_web_path, "ARMED", armed_s, sizeof(armed_s));
    read_kv_value(g_web_path, "PORT", port_s, sizeof(port_s));
    buf_append(buf, 8192, &pos, ",\"web\":{\"armed\":%s,\"port\":%d},\"flash\":",
               atoi(armed_s) ? "true" : "false", atoi(port_s) > 0 ? atoi(port_s) : g_port);
    append_kv_json_obj(buf, 8192, &pos, g_flash_req_path, 1);
    buf_append(buf, 8192, &pos, "}");
    send_json(cfd, 200, "OK", buf);
    free(buf);
}

typedef struct {
    char name[64];
    char tier[24];
    uint64_t size;
} part_entry_t;

static int cmp_part_entry(const void *a, const void *b)
{
    const part_entry_t *pa = (const part_entry_t *)a;
    const part_entry_t *pb = (const part_entry_t *)b;
    return strcmp(pa->name, pb->name);
}

static void handle_api_partitions(int cfd)
{
    DIR *dir = opendir(g_by_name_dir);
    if (!dir) {
        send_json_error(cfd, 500, "Internal Error", "Cannot open partition by-name directory");
        return;
    }
    part_entry_t list[128];
    int count = 0;
    struct dirent *e;
    while ((e = readdir(dir)) && count < 128) {
        if (e->d_name[0] == '.') continue;
        if (!valid_part_name(e->d_name)) continue;
        char dpath[256];
        uint64_t sz = 0;
        if (resolve_partition(e->d_name, dpath, sizeof(dpath), &sz) == 0) {
            snprintf(list[count].name, sizeof(list[count].name), "%.63s", e->d_name);
            snprintf(list[count].tier, sizeof(list[count].tier), "%s", classify_partition_tier(e->d_name));
            list[count].size = sz;
            count++;
        }
    }
    closedir(dir);
    qsort(list, (size_t)count, sizeof(part_entry_t), cmp_part_entry);

    size_t cap = 32768;
    char *buf = (char *)malloc(cap);
    if (!buf) { send_json_error(cfd, 500, "Internal Error", "OOM"); return; }
    size_t pos = 0;
    buf_append(buf, cap, &pos, "{\"ok\":true,\"count\":%d,\"partitions\":[", count);
    for (int i = 0; i < count; i++) {
        buf_append(buf, cap, &pos,
                   "%s{\"name\":\"%s\",\"size\":%llu,\"tier\":\"%s\"}",
                   i ? "," : "", list[i].name,
                   (unsigned long long)list[i].size, list[i].tier);
    }
    buf_append(buf, cap, &pos, "]}");
    send_json(cfd, 200, "OK", buf);
    free(buf);
}

static int acquire_flash_lock(void)
{
    int lfd = open(g_lock_path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (lfd < 0) return -1;
    if (flock(lfd, LOCK_EX | LOCK_NB) < 0) {
        close(lfd);
        return -1;
    }
    return lfd;
}

static void handle_api_backup(int cfd, const char *query)
{
    char part[64], pin[16], err[160];
    query_param(query, "part", part, sizeof(part));
    query_param(query, "pin", pin, sizeof(pin));
    if (!check_pin_and_web(pin, 0, err, sizeof(err))) {
        send_json_error(cfd, 403, "Forbidden", err);
        return;
    }
    char dpath[256];
    uint64_t sz = 0;
    if (resolve_partition(part, dpath, sizeof(dpath), &sz) < 0) {
        send_json_error(cfd, 400, "Bad Request", "Invalid or unreadable partition");
        return;
    }
    int lfd = acquire_flash_lock();
    if (lfd < 0) {
        send_json_error(cfd, 409, "Conflict", "Cannot backup while a flash job is active");
        return;
    }
    int fd = open(dpath, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        close(lfd);
        send_json_error(cfd, 500, "Internal Error", "Failed to open partition for backup");
        return;
    }
    char hdr[512];
    int hlen = snprintf(hdr, sizeof(hdr),
                        "HTTP/1.1 200 OK\r\n"
                        "Content-Type: application/octet-stream\r\n"
                        "Content-Disposition: attachment; filename=\"%s_sm-l705f.img\"\r\n"
                        "Content-Length: %llu\r\n"
                        "Cache-Control: no-store\r\n"
                        "Connection: close\r\n\r\n",
                        part, (unsigned long long)sz);
    send_all(cfd, hdr, (size_t)hlen);

    uint8_t *io = (uint8_t *)malloc(65536);
    if (io) {
        uint64_t rem = sz;
        while (rem > 0) {
            size_t step = rem > 65536ULL ? 65536u : (size_t)rem;
            ssize_t n = read(fd, io, step);
            if (n <= 0) break;
            if (send_all(cfd, io, (size_t)n) < 0) break;
            rem -= (uint64_t)n;
        }
        free(io);
    }
    close(fd);
    close(lfd);
    hlog("backup: streamed %s (%llu B)", part, (unsigned long long)sz);
}

static void handle_api_flash_upload(int cfd, const char *query,
                                    http_body_reader_t *reader, uint64_t content_len,
                                    int expect_continue)
{
    char part[64], pin[16], force_s[8], err[192];
    query_param(query, "part", part, sizeof(part));
    query_param(query, "pin", pin, sizeof(pin));
    query_param(query, "force_tier", force_s, sizeof(force_s));

    if (!check_pin_and_web(pin, 1, err, sizeof(err))) {
        send_json_error(cfd, 403, "Forbidden", err);
        return;
    }
    if (!valid_part_name(part)) {
        send_json_error(cfd, 400, "Bad Request", "Invalid partition name");
        return;
    }
    const char *tier = classify_partition_tier(part);
    if (strcmp(tier, "standard") != 0 && atoi(force_s) != 1) {
        send_json_error(cfd, 400, "Bad Request", "High-risk partition requires explicit force_tier=1 confirmation");
        return;
    }
    char dpath[256];
    uint64_t part_sz = 0;
    if (resolve_partition(part, dpath, sizeof(dpath), &part_sz) < 0) {
        send_json_error(cfd, 404, "Not Found", "Target partition not found");
        return;
    }
    if (content_len == 0 || content_len > STAGED_MAX_BYTES) {
        send_json_error(cfd, 413, "Payload Too Large", "Use direct-stream (/api/flash/prepare + /stream) for images > 160 MiB");
        return;
    }
    if (!check_tmp_free_bytes(g_stage_path, content_len, err, sizeof(err))) {
        send_json_error(cfd, 507, "Insufficient Storage", err);
        return;
    }

    int lfd = acquire_flash_lock();
    if (lfd < 0) {
        send_json_error(cfd, 409, "Conflict", "Another flash job is already running");
        return;
    }

    /* All pre-flight auth/size/space/lock checks passed: now honor Expect: 100-continue */
    send_100_continue(cfd, expect_continue);

    char job_id[33];
    gen_job_id(job_id);
    unlink(g_flash_ack_path);
    unlink(g_cancel_path);

    int sfd = open(g_stage_path, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (sfd < 0) {
        close(lfd);
        send_json_error(cfd, 500, "Internal Error", "Failed creating staging file");
        return;
    }

    gw_sha256_ctx_t sha;
    gw_sha256_init(&sha);
    reader->sha = &sha;

    uint8_t *io = (uint8_t *)malloc(65536);
    if (!io) {
        close(sfd); unlink(g_stage_path); close(lfd);
        send_json_error(cfd, 500, "Internal Error", "OOM");
        return;
    }

    uint64_t got_total = 0;
    uint8_t hdr28[28];
    memset(hdr28, 0, sizeof(hdr28));
    while (got_total < content_len) {
        if (access(g_cancel_path, F_OK) == 0) {
            unlink(g_cancel_path);
            free(io); close(sfd); unlink(g_stage_path); close(lfd);
            send_json_error(cfd, 409, "Conflict", "Upload cancelled by user");
            return;
        }
        ssize_t n = http_body_read(reader, io, 65536);
        if (n <= 0) {
            free(io); close(sfd); unlink(g_stage_path); close(lfd);
            send_json_error(cfd, 400, "Bad Request", "Truncated upload stream");
            return;
        }
        if (got_total < 28) {
            size_t need = (size_t)(28 - got_total);
            size_t cp = (size_t)n < need ? (size_t)n : need;
            memcpy(hdr28 + got_total, io, cp);
        }
        if (gw_write_all_fd(sfd, io, (size_t)n) < 0) {
            free(io); close(sfd); unlink(g_stage_path); close(lfd);
            send_json_error(cfd, 500, "Internal Error", "Staging disk write error");
            return;
        }
        got_total += (uint64_t)n;
    }

    uint8_t digest[32];
    char sha_hex[65];
    gw_sha256_final(&sha, digest);
    gw_sha256_hex(digest, sha_hex);

    gw_sparse_hdr_t shdr;
    uint64_t unsparsed_sz = got_total;
    int is_sparse = 0;
    if (got_total >= 28) {
        int sr = gw_sparse_parse_hdr(hdr28, &shdr, &unsparsed_sz);
        if (sr < 0) {
            free(io); close(sfd); unlink(g_stage_path); close(lfd);
            send_json_error(cfd, 400, "Bad Request", "Corrupt Android sparse image header");
            return;
        }
        is_sparse = (sr == 1);
    }
    if (unsparsed_sz > part_sz) {
        free(io); close(sfd); unlink(g_stage_path); close(lfd);
        snprintf(err, sizeof(err), "Image size (%llu B) exceeds partition %s (%llu B)",
                 (unsigned long long)unsparsed_sz, part, (unsigned long long)part_sz);
        send_json_error(cfd, 400, "Bad Request", err);
        return;
    }

    const char *fmt_str = is_sparse ? "SPARSE" : "RAW";
    write_flash_req_state(job_id, "WAIT_CONFIRM", part, tier, "STAGED", fmt_str,
                          unsparsed_sz, part_sz, sha_hex, 0, "Confirm on watch screen");
    hlog("flash_staged: id=%s part=%s tier=%s fmt=%s bytes=%llu sha=%s waiting watch confirm",
         job_id, part, tier, fmt_str, (unsigned long long)unsparsed_sz, sha_hex);

    if (wait_watch_confirm(job_id, err, sizeof(err)) < 0) {
        write_flash_req_state(job_id, "DENIED", part, tier, "STAGED", fmt_str,
                              unsparsed_sz, part_sz, sha_hex, 0, err);
        free(io); close(sfd); unlink(g_stage_path); close(lfd);
        send_json_error(cfd, 403, "Forbidden", err);
        return;
    }

    /* Mandatory verified pre-flash backup for <= 128 MiB partitions (abort BEFORE writing on failure!) */
    if (part_sz <= BACKUP_AUTO_MAX) {
        unlink(g_prev_bak_path);
        if (!check_tmp_free_bytes(g_prev_bak_path, part_sz, err, sizeof(err))) {
            write_flash_req_state(job_id, "ERROR", part, tier, "STAGED", fmt_str,
                                  unsparsed_sz, part_sz, sha_hex, 0, err);
            free(io); close(sfd); unlink(g_stage_path); close(lfd);
            send_json_error(cfd, 507, "Insufficient Storage", err);
            return;
        }
        write_flash_req_state(job_id, "BACKING_UP", part, tier, "STAGED", fmt_str,
                              unsparsed_sz, part_sz, sha_hex, 5, "Backing up original partition...");
        int rfd = open(dpath, O_RDONLY | O_CLOEXEC);
        int bfd = open(g_prev_bak_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        uint64_t copied = 0;
        int bak_ok = (rfd >= 0 && bfd >= 0);
        while (bak_ok && copied < part_sz) {
            size_t step = (part_sz - copied) > 65536ULL ? 65536u : (size_t)(part_sz - copied);
            ssize_t n = read(rfd, io, step);
            if (n <= 0 || gw_write_all_fd(bfd, io, (size_t)n) < 0) {
                bak_ok = 0;
                break;
            }
            copied += (uint64_t)n;
        }
        if (bak_ok && (copied != part_sz || fsync(bfd) < 0))
            bak_ok = 0;
        if (rfd >= 0) close(rfd);
        if (bfd >= 0) close(bfd);
        if (!bak_ok) {
            unlink(g_prev_bak_path);
            snprintf(err, sizeof(err), "Pre-flash backup failed for %s; aborted before modifying partition", part);
            write_flash_req_state(job_id, "ERROR", part, tier, "STAGED", fmt_str,
                                  unsparsed_sz, part_sz, sha_hex, 0, err);
            free(io); close(sfd); unlink(g_stage_path); close(lfd);
            send_json_error(cfd, 500, "Internal Error", err);
            return;
        }
    }

    int pfd = open(dpath, O_RDWR | O_CLOEXEC);
    if (pfd < 0) {
        snprintf(err, sizeof(err), "Cannot open %s for writing: %s", part, strerror(errno));
        write_flash_req_state(job_id, "ERROR", part, tier, "STAGED", fmt_str,
                              unsparsed_sz, part_sz, sha_hex, 0, err);
        free(io); close(sfd); unlink(g_stage_path); close(lfd);
        send_json_error(cfd, 500, "Internal Error", err);
        return;
    }

    prog_ctx_t pctx = {job_id, part, tier, "STAGED", fmt_str, unsparsed_sz, part_sz, sha_hex, -1};
    write_flash_req_state(job_id, "FLASHING", part, tier, "STAGED", fmt_str,
                          unsparsed_sz, part_sz, sha_hex, 10, "Writing partition...");

    int write_ok = 0;
    if (is_sparse) {
        lseek(sfd, 28, SEEK_SET);
        fd_reader_t fr = {sfd};
        uint64_t written = 0;
        write_ok = (gw_sparse_decode_to_fd(&shdr, fd_read_cb, &fr, pfd, part_sz,
                                           update_flash_progress_cb, &pctx,
                                           &written, err, sizeof(err)) == 0);
        if (write_ok) {
            /* Ensure no unexpected trailing junk bytes after sparse chunks */
            off_t cur_pos = lseek(sfd, 0, SEEK_CUR);
            if (cur_pos >= 0 && (uint64_t)cur_pos != got_total) {
                snprintf(err, sizeof(err), "Trailing data after sparse chunks (%llu != %llu)",
                         (unsigned long long)cur_pos, (unsigned long long)got_total);
                write_ok = 0;
            }
        }
    } else {
        lseek(sfd, 0, SEEK_SET);
        lseek(pfd, 0, SEEK_SET);
        uint64_t done = 0;
        write_ok = 1;
        while (done < got_total) {
            size_t step = (got_total - done) > 65536ULL ? 65536u : (size_t)(got_total - done);
            ssize_t n = read(sfd, io, step);
            if (n <= 0 || gw_write_all_fd(pfd, io, (size_t)n) < 0) {
                snprintf(err, sizeof(err), "Block write failed at offset %llu", (unsigned long long)done);
                write_ok = 0;
                break;
            }
            done += (uint64_t)n;
            update_flash_progress_cb(&pctx, done, got_total);
        }
    }

    if (write_ok && fsync(pfd) < 0) {
        snprintf(err, sizeof(err), "fsync failed: %s", strerror(errno));
        write_ok = 0;
    }

    if (!write_ok) {
        write_flash_req_state(job_id, "ERROR", part, tier, "STAGED", fmt_str,
                              unsparsed_sz, part_sz, sha_hex, 0, err);
        close(pfd); free(io); close(sfd); unlink(g_stage_path); close(lfd);
        send_json_error(cfd, 500, "Internal Error", err);
        return;
    }

    /* Flush page cache cleanly via posix_fadvise(DONTNEED) (zero unpermitted SELinux ioctls!) & reopen */
#ifdef POSIX_FADV_DONTNEED
    posix_fadvise(pfd, 0, 0, POSIX_FADV_DONTNEED);
#endif
    close(pfd);

    if (!is_sparse) {
        write_flash_req_state(job_id, "VERIFYING", part, tier, "STAGED", fmt_str,
                              unsparsed_sz, part_sz, sha_hex, 95, "Verifying SHA-256 read-back...");
        int vfd = open(dpath, O_RDONLY | O_CLOEXEC);
        if (vfd < 0) {
            snprintf(err, sizeof(err), "Failed reopening %s for read-back verify", part);
            write_flash_req_state(job_id, "ERROR", part, tier, "STAGED", fmt_str,
                                  unsparsed_sz, part_sz, sha_hex, 0, err);
            free(io); close(sfd); unlink(g_stage_path); close(lfd);
            send_json_error(cfd, 500, "Internal Error", err);
            return;
        }
#ifdef POSIX_FADV_DONTNEED
        posix_fadvise(vfd, 0, 0, POSIX_FADV_DONTNEED);
#endif
        gw_sha256_ctx_t vsha;
        gw_sha256_init(&vsha);
        uint64_t vdone = 0;
        while (vdone < got_total) {
            size_t step = (got_total - vdone) > 65536ULL ? 65536u : (size_t)(got_total - vdone);
            ssize_t n = read(vfd, io, step);
            if (n <= 0) break;
            gw_sha256_update(&vsha, io, (size_t)n);
            vdone += (uint64_t)n;
        }
        close(vfd);
        uint8_t vdig[32];
        char vhex[65];
        gw_sha256_final(&vsha, vdig);
        gw_sha256_hex(vdig, vhex);
        if (vdone != got_total || strcmp(vhex, sha_hex) != 0) {
            snprintf(err, sizeof(err), "Read-back SHA-256 mismatch! (%s != %s)", vhex, sha_hex);
            write_flash_req_state(job_id, "ERROR", part, tier, "STAGED", fmt_str,
                                  unsparsed_sz, part_sz, sha_hex, 0, err);
            free(io); close(sfd); unlink(g_stage_path); close(lfd);
            send_json_error(cfd, 500, "Internal Error", err);
            return;
        }
    }

    free(io);
    close(sfd);
    unlink(g_stage_path);
    close(lfd);

    const char *ok_msg = is_sparse
                         ? "Sparse blocks written & flushed (no read-back)"
                         : "SHA-256 read-back VERIFIED!";
    write_flash_req_state(job_id, "DONE", part, tier, "STAGED", fmt_str,
                          unsparsed_sz, part_sz, sha_hex, 100, ok_msg);
    hlog("flash_staged: DONE id=%s part=%s fmt=%s sha=%s", job_id, part, fmt_str, sha_hex);

    char resp[512];
    snprintf(resp, sizeof(resp),
             "{\"ok\":true,\"part\":\"%s\",\"format\":\"%s\",\"bytes\":%llu,\"sha256\":\"%s\",\"msg\":\"%s\"}",
             part, fmt_str, (unsigned long long)unsparsed_sz, sha_hex, ok_msg);
    send_json(cfd, 200, "OK", resp);
}

static void handle_api_flash_prepare(int cfd, const char *query)
{
    char part[64], pin[16], size_s[32], unsp_s[32], fmt[16], force_s[8], sha_in[80], err[192];
    query_param(query, "part", part, sizeof(part));
    query_param(query, "pin", pin, sizeof(pin));
    query_param(query, "size", size_s, sizeof(size_s));
    query_param(query, "unsparsed", unsp_s, sizeof(unsp_s));
    query_param(query, "format", fmt, sizeof(fmt));
    query_param(query, "force_tier", force_s, sizeof(force_s));
    query_param(query, "sha256", sha_in, sizeof(sha_in));

    if (!check_pin_and_web(pin, 1, err, sizeof(err))) {
        send_json_error(cfd, 403, "Forbidden", err);
        return;
    }
    if (!valid_part_name(part)) {
        send_json_error(cfd, 400, "Bad Request", "Invalid partition name");
        return;
    }
    if (*sha_in && !valid_sha256_hex(sha_in)) {
        send_json_error(cfd, 400, "Bad Request", "sha256 parameter must be exactly 64 hex characters");
        return;
    }
    const char *tier = classify_partition_tier(part);
    if (strcmp(tier, "standard") != 0 && atoi(force_s) != 1) {
        send_json_error(cfd, 400, "Bad Request", "High-risk partition requires force_tier=1");
        return;
    }
    char dpath[256];
    uint64_t part_sz = 0;
    if (resolve_partition(part, dpath, sizeof(dpath), &part_sz) < 0) {
        send_json_error(cfd, 404, "Not Found", "Target partition not found");
        return;
    }
    uint64_t raw_sz = 0, unsp_sz = 0;
    if (!parse_u64_strict(size_s, &raw_sz) || raw_sz == 0) {
        send_json_error(cfd, 400, "Bad Request", "Invalid numeric size parameter");
        return;
    }
    if (*unsp_s) {
        if (!parse_u64_strict(unsp_s, &unsp_sz) || unsp_sz == 0) {
            send_json_error(cfd, 400, "Bad Request", "Invalid numeric unsparsed parameter");
            return;
        }
    } else {
        unsp_sz = raw_sz;
    }
    if (unsp_sz > part_sz) {
        send_json_error(cfd, 400, "Bad Request", "Image size exceeds target partition size");
        return;
    }
    if (strcmp(fmt, "SPARSE") != 0) snprintf(fmt, sizeof(fmt), "RAW");

    int lfd = acquire_flash_lock();
    if (lfd < 0) {
        send_json_error(cfd, 409, "Conflict", "Another flash job is already running");
        return;
    }

    char job_id[33];
    gen_job_id(job_id);
    unlink(g_flash_ack_path);
    unlink(g_grant_path);

    write_flash_req_state(job_id, "WAIT_CONFIRM", part, tier, "STREAM", fmt,
                          unsp_sz, part_sz, *sha_in ? sha_in : "direct-stream", 0,
                          "Confirm direct stream on watch");
    if (wait_watch_confirm(job_id, err, sizeof(err)) < 0) {
        write_flash_req_state(job_id, "DENIED", part, tier, "STREAM", fmt,
                              unsp_sz, part_sz, sha_in, 0, err);
        close(lfd);
        send_json_error(cfd, 403, "Forbidden", err);
        return;
    }

    /* Bind full verified metadata into single-use grant (P1-3) */
    char grant[512];
    snprintf(grant, sizeof(grant),
             "TOKEN=%s\nPART=%s\nTIER=%s\nFORMAT=%s\nSIZE=%llu\nUNSP_SZ=%llu\nSHA256=%s\nEXPIRES=%lld\n",
             job_id, part, tier, fmt,
             (unsigned long long)raw_sz, (unsigned long long)unsp_sz,
             sha_in, (long long)(mono_sec() + 60));
    write_file_atomic(g_grant_path, grant, 0600);
    write_flash_req_state(job_id, "FLASHING", part, tier, "STREAM", fmt,
                          unsp_sz, part_sz, *sha_in ? sha_in : "streaming...", 0,
                          "Waiting for browser stream...");
    close(lfd);

    char resp[256];
    snprintf(resp, sizeof(resp), "{\"ok\":true,\"token\":\"%s\",\"part\":\"%s\"}", job_id, part);
    send_json(cfd, 200, "OK", resp);
}

static void fail_stream_state_if_active(const char *token, const char *part, const char *tier,
                                        const char *fmt, uint64_t unsp_sz, uint64_t part_sz,
                                        const char *err)
{
    char cur_id[64];
    if (token && *token && read_kv_value(g_flash_req_path, "ID", cur_id, sizeof(cur_id)) &&
        strcmp(cur_id, token) == 0) {
        write_flash_req_state(token, "ERROR", part, tier, "STREAM", fmt,
                              unsp_sz, part_sz, "", 0, err);
    }
}

static void handle_api_flash_stream(int cfd, const char *query,
                                    http_body_reader_t *reader, uint64_t content_len,
                                    int expect_continue)
{
    char part[64], pin[16], token[64], err[192];
    query_param(query, "part", part, sizeof(part));
    query_param(query, "pin", pin, sizeof(pin));
    query_param(query, "token", token, sizeof(token));

    if (!check_pin_and_web(pin, 1, err, sizeof(err))) {
        send_json_error(cfd, 403, "Forbidden", err);
        return;
    }
    int lfd = acquire_flash_lock();
    if (lfd < 0) {
        send_json_error(cfd, 409, "Conflict", "Another flash job is already running");
        return;
    }

    char gtok[64], gpart[64], gtier[32], gfmt[16], gsz_s[32], gunsp_s[32], gsha[80], gexp_s[32];
    int grant_ok = read_kv_value(g_grant_path, "TOKEN", gtok, sizeof(gtok)) &&
                   read_kv_value(g_grant_path, "PART", gpart, sizeof(gpart)) &&
                   read_kv_value(g_grant_path, "TIER", gtier, sizeof(gtier)) &&
                   read_kv_value(g_grant_path, "FORMAT", gfmt, sizeof(gfmt)) &&
                   read_kv_value(g_grant_path, "SIZE", gsz_s, sizeof(gsz_s)) &&
                   read_kv_value(g_grant_path, "UNSP_SZ", gunsp_s, sizeof(gunsp_s)) &&
                   read_kv_value(g_grant_path, "EXPIRES", gexp_s, sizeof(gexp_s));
    read_kv_value(g_grant_path, "SHA256", gsha, sizeof(gsha));

    uint64_t exp_sz = 0, exp_unsp = 0;
    parse_u64_strict(gsz_s, &exp_sz);
    parse_u64_strict(gunsp_s, &exp_unsp);
    int expired = (!grant_ok || mono_sec() > strtoll(gexp_s, NULL, 10));
    int tok_match = (grant_ok && strcmp(gtok, token) == 0);
    if (tok_match || expired)
        unlink(g_grant_path); /* Single-use: consume only matching or expired grant */

    if (!tok_match || expired || strcmp(gpart, part) != 0 ||
        content_len != exp_sz || content_len == 0) {
        snprintf(err, sizeof(err), "Missing, expired, or mismatched watch stream approval token");
        fail_stream_state_if_active(token, part, "standard", "RAW", 0, 0, err);
        close(lfd);
        send_json_error(cfd, 403, "Forbidden", err);
        return;
    }

    char dpath[256];
    uint64_t part_sz = 0;
    if (resolve_partition(part, dpath, sizeof(dpath), &part_sz) < 0) {
        snprintf(err, sizeof(err), "Target partition not found");
        fail_stream_state_if_active(token, part, gtier, gfmt, exp_unsp, 0, err);
        close(lfd);
        send_json_error(cfd, 404, "Not Found", err);
        return;
    }
    if (strcmp(gtier, classify_partition_tier(part)) != 0) {
        snprintf(err, sizeof(err), "Partition tier mismatch against grant");
        fail_stream_state_if_active(token, part, gtier, gfmt, exp_unsp, part_sz, err);
        close(lfd);
        send_json_error(cfd, 403, "Forbidden", err);
        return;
    }

    /* Grant & target verified: now tell client to send body if Expect: 100-continue */
    send_100_continue(cfd, expect_continue);

    gw_sha256_ctx_t sha;
    gw_sha256_init(&sha);
    reader->sha = &sha;

    uint8_t head[28];
    size_t head_n = content_len < 28 ? (size_t)content_len : 28u;
    if (gw_read_exact(http_body_read, reader, head, head_n) < 0) {
        snprintf(err, sizeof(err), "Truncated stream header");
        fail_stream_state_if_active(token, part, gtier, gfmt, exp_unsp, part_sz, err);
        close(lfd);
        send_json_error(cfd, 400, "Bad Request", err);
        return;
    }

    gw_sparse_hdr_t shdr;
    uint64_t unsp_sz = content_len;
    int is_sparse = 0;
    if (head_n == 28) {
        int sr = gw_sparse_parse_hdr(head, &shdr, &unsp_sz);
        if (sr < 0) {
            snprintf(err, sizeof(err), "Corrupt Android sparse header on stream");
            fail_stream_state_if_active(token, part, gtier, gfmt, exp_unsp, part_sz, err);
            close(lfd);
            send_json_error(cfd, 400, "Bad Request", err);
            return;
        }
        is_sparse = (sr == 1);
    }

    /* Enforce exact match with watch-approved FORMAT and UNSP_SZ (P1-3) */
    int grant_sparse = (strcmp(gfmt, "SPARSE") == 0);
    if (is_sparse != grant_sparse || unsp_sz != exp_unsp || unsp_sz > part_sz) {
        snprintf(err, sizeof(err), "Stream format/size mismatch against watch-approved grant");
        fail_stream_state_if_active(token, part, gtier, gfmt, unsp_sz, part_sz, err);
        close(lfd);
        send_json_error(cfd, 400, "Bad Request", err);
        return;
    }

    int pfd = open(dpath, O_RDWR | O_CLOEXEC);
    if (pfd < 0) {
        snprintf(err, sizeof(err), "Cannot open partition for direct streaming: %s", strerror(errno));
        fail_stream_state_if_active(token, part, gtier, gfmt, unsp_sz, part_sz, err);
        close(lfd);
        send_json_error(cfd, 500, "Internal Error", err);
        return;
    }

    const char *fmt_str = is_sparse ? "SPARSE" : "RAW";
    prog_ctx_t pctx = {token, part, gtier, "STREAM", fmt_str, unsp_sz, part_sz, "streaming...", -1};
    int ok = 0;
    uint64_t written = 0;

    if (is_sparse) {
        ok = (gw_sparse_decode_to_fd(&shdr, http_body_read, reader, pfd, part_sz,
                                     update_flash_progress_cb, &pctx,
                                     &written, err, sizeof(err)) == 0);
        if (ok && reader->remaining != 0) {
            snprintf(err, sizeof(err), "Unexpected trailing stream bytes (%llu remaining)",
                     (unsigned long long)reader->remaining);
            ok = 0;
        }
    } else {
        lseek(pfd, 0, SEEK_SET);
        ok = (gw_write_all_fd(pfd, head, head_n) == 0);
        written = head_n;
        uint8_t *io = (uint8_t *)malloc(65536);
        if (!io) { ok = 0; snprintf(err, sizeof(err), "OOM"); }
        while (ok && written < content_len) {
            ssize_t n = http_body_read(reader, io, 65536);
            if (n <= 0) {
                snprintf(err, sizeof(err), "Stream disconnected at %llu/%llu B",
                         (unsigned long long)written, (unsigned long long)content_len);
                ok = 0;
                break;
            }
            if (gw_write_all_fd(pfd, io, (size_t)n) < 0) {
                snprintf(err, sizeof(err), "Block write error at %llu B", (unsigned long long)written);
                ok = 0;
                break;
            }
            written += (uint64_t)n;
            update_flash_progress_cb(&pctx, written, content_len);
        }
        free(io);
    }

    if (ok && fsync(pfd) < 0) {
        snprintf(err, sizeof(err), "fsync failed: %s", strerror(errno));
        ok = 0;
    }
    close(pfd);
    close(lfd);

    uint8_t dig[32];
    char hex[65];
    gw_sha256_final(&sha, dig);
    gw_sha256_hex(dig, hex);

    if (ok && *gsha && strcasecmp(gsha, hex) != 0) {
        snprintf(err, sizeof(err), "Stream SHA-256 mismatch against declared hash!");
        ok = 0;
    }

    if (!ok) {
        write_flash_req_state(token, "ERROR", part, gtier, "STREAM", fmt_str,
                              unsp_sz, part_sz, hex, 0, err);
        send_json_error(cfd, 500, "Internal Error", err);
        return;
    }

    const char *ok_msg = is_sparse
                         ? "Sparse direct-stream written & flushed (no read-back)"
                         : "Direct-stream written & flushed (no read-back)";
    write_flash_req_state(token, "DONE", part, gtier, "STREAM", fmt_str,
                          unsp_sz, part_sz, hex, 100, ok_msg);
    hlog("flash_stream: DONE part=%s fmt=%s bytes=%llu sha=%s",
         part, fmt_str, (unsigned long long)written, hex);

    char resp[512];
    snprintf(resp, sizeof(resp),
             "{\"ok\":true,\"part\":\"%s\",\"format\":\"%s\",\"bytes\":%llu,\"sha256\":\"%s\",\"msg\":\"%s\"}",
             part, fmt_str, (unsigned long long)written, hex, ok_msg);
    send_json(cfd, 200, "OK", resp);
}

static void handle_api_flash_cancel(int cfd, const char *query)
{
    char pin[16], err[128];
    query_param(query, "pin", pin, sizeof(pin));
    if (!check_pin_and_web(pin, 0, err, sizeof(err))) {
        send_json_error(cfd, 403, "Forbidden", err);
        return;
    }
    int fd = open(g_cancel_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd >= 0) close(fd);
    unlink(g_grant_path);

    /* If no flash worker currently holds the lock (e.g. pending direct-stream after prepare), reset watch UI */
    int lfd = acquire_flash_lock();
    if (lfd >= 0) {
        char cur_id[64], cur_st[32], cur_part[64];
        read_kv_value(g_flash_req_path, "ID", cur_id, sizeof(cur_id));
        read_kv_value(g_flash_req_path, "STATUS", cur_st, sizeof(cur_st));
        read_kv_value(g_flash_req_path, "PART", cur_part, sizeof(cur_part));
        if (!strcmp(cur_st, "WAIT_CONFIRM") || !strcmp(cur_st, "FLASHING")) {
            write_flash_req_state(cur_id, "DENIED", cur_part, "standard", "STREAM", "RAW",
                                  0, 0, "", 0, "Cancelled by user");
        }
        close(lfd);
    }
    send_json(cfd, 200, "OK", "{\"ok\":true,\"msg\":\"Cancel signal sent\"}");
}

/* ---------- Wi-Fi Scan & Safe wpa.conf Provisioning ---------- */

static int run_capture(const char *const argv[], char *out, size_t cap)
{
    int pfd[2];
    if (pipe(pfd) < 0) return -1;
    pid_t pid = fork();
    if (pid == 0) {
        alarm(10); /* Prevent hung external CLI */
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        dup2(pfd[1], STDERR_FILENO);
        close(pfd[1]);
        execv(argv[0], (char *const *)argv);
        _exit(127);
    }
    close(pfd[1]);
    size_t got = 0;
    if (pid > 0) {
        while (got + 1 < cap) {
            ssize_t n = read(pfd[0], out + got, cap - 1 - got);
            if (n <= 0) break;
            got += (size_t)n;
        }
        close(pfd[0]);
        int st = -1;
        pid_t wr;
        do {
            wr = waitpid(pid, &st, 0);
        } while (wr < 0 && errno == EINTR);
        out[got] = '\0';
        return (wr == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0) ? 0 : -1;
    }
    close(pfd[0]);
    out[0] = '\0';
    return -1;
}

static void handle_api_wifi_scan(int cfd, const char *query)
{
    char pin[16], err[160];
    query_param(query, "pin", pin, sizeof(pin));
    if (!check_pin_and_web(pin, 0, err, sizeof(err))) {
        send_json_error(cfd, 403, "Forbidden", err);
        return;
    }
    char mode[16];
    read_kv_value(g_net_path, "MODE", mode, sizeof(mode));
    if (strcmp(mode, "AP") == 0) {
        send_json(cfd, 200, "OK",
                  "{\"ok\":true,\"networks\":[],\"note\":\"Watch is in AP mode; enter home Wi-Fi SSID & password directly below.\"}");
        return;
    }
    char out[8192];
    const char *scan_cmd[] = {"/system/bin/mf_cli", "-p", "/tmp/wpa", "-i", "wlan0", "scan", NULL};
    const char *res_cmd[]  = {"/system/bin/mf_cli", "-p", "/tmp/wpa", "-i", "wlan0", "scan_results", NULL};
    if (run_capture(scan_cmd, out, sizeof(out)) != 0) {
        send_json(cfd, 200, "OK",
                  "{\"ok\":true,\"networks\":[],\"note\":\"Wi-Fi scan unavailable; enter SSID & password manually.\"}");
        return;
    }
    usleep(1200000);
    if (run_capture(res_cmd, out, sizeof(out)) != 0) {
        send_json(cfd, 200, "OK", "{\"ok\":true,\"networks\":[],\"note\":\"No scan results yet.\"}");
        return;
    }

    char *resp = (char *)malloc(16384);
    if (!resp) { send_json_error(cfd, 500, "Internal Error", "OOM"); return; }
    size_t pos = 0;
    buf_append(resp, 16384, &pos, "{\"ok\":true,\"networks\":[");
    int first = 1;
    char *saveptr = NULL;
    char *line = strtok_r(out, "\n", &saveptr);
    while (line) {
        char *c1 = strchr(line, '\t');
        char *c2 = c1 ? strchr(c1 + 1, '\t') : NULL;
        char *c3 = c2 ? strchr(c2 + 1, '\t') : NULL;
        char *c4 = c3 ? strchr(c3 + 1, '\t') : NULL;
        if (c4 && c4[1]) {
            *c3 = '\0';
            const char *rssi = c2 + 1;
            char *ssid = c4 + 1;
            ssid[strcspn(ssid, "\r\n")] = '\0';
            if (*ssid) {
                char essid[256];
                json_escape(ssid, essid, sizeof(essid));
                if (pos + strlen(essid) + 64 < 16300) {
                    buf_append(resp, 16384, &pos, "%s{\"ssid\":\"%s\",\"rssi\":%d}",
                               first ? "" : ",", essid, atoi(rssi));
                    first = 0;
                }
            }
        }
        line = strtok_r(NULL, "\n", &saveptr);
    }
    buf_append(resp, 16384, &pos, "]}");
    send_json(cfd, 200, "OK", resp);
    free(resp);
}

/* Minimal JSON string field extractor (skips string values cleanly so key text inside values cannot match) */
static int extract_json_str(const char *json, const char *key, char *out, size_t cap)
{
    if (!json || !key || !out || cap == 0) return 0;
    const char *p = json;
    while (*p && *p != '{') p++;
    if (*p != '{') return 0;
    p++;
    while (*p) {
        while (*p && (isspace((unsigned char)*p) || *p == ',')) p++;
        if (*p == '}' || !*p) break;
        if (*p != '"') break;
        p++;
        char kbuf[64];
        size_t ko = 0;
        while (*p && *p != '"') {
            if (*p == '\\' && p[1]) p++;
            if (ko + 1 < sizeof(kbuf)) kbuf[ko++] = *p;
            p++;
        }
        kbuf[ko] = '\0';
        if (*p != '"') break;
        p++;
        while (*p && (isspace((unsigned char)*p) || *p == ':')) p++;
        if (*p != '"') {
            while (*p && *p != ',' && *p != '}') p++;
            continue;
        }
        p++;
        int match = (strcmp(kbuf, key) == 0);
        size_t vo = 0;
        while (*p && *p != '"') {
            char ch = *p++;
            if (ch == '\\' && *p) {
                char esc = *p++;
                if (esc == 'n') ch = '\n';
                else if (esc == 'r') ch = '\r';
                else if (esc == 't') ch = '\t';
                else ch = esc;
            }
            if (match && vo + 1 < cap) out[vo++] = ch;
        }
        if (*p != '"') break;
        p++;
        if (match) {
            out[vo] = '\0';
            return 1;
        }
    }
    return 0;
}

static int sanitize_wpa_str(const char *in, char *out, size_t cap)
{
    size_t o = 0;
    for (; *in; in++) {
        unsigned char c = (unsigned char)*in;
        if (c < 0x20 || c == 0x7f) return 0;
        if (c == '"' || c == '\\') {
            if (o + 2 >= cap) return 0;
            out[o++] = '\\';
            out[o++] = (char)c;
        } else {
            if (o + 1 >= cap) return 0;
            out[o++] = (char)c;
        }
    }
    out[o] = '\0';
    return 1;
}

static void handle_api_wifi_connect(int cfd, const char *query, http_body_reader_t *reader, uint64_t content_len)
{
    char pin[16], err[160];
    query_param(query, "pin", pin, sizeof(pin));
    if (!check_pin_and_web(pin, 0, err, sizeof(err))) {
        send_json_error(cfd, 403, "Forbidden", err);
        return;
    }
    if (content_len == 0 || content_len > 2048) {
        send_json_error(cfd, 400, "Bad Request", "Invalid JSON body size");
        return;
    }
    char body[2049];
    if (gw_read_exact(http_body_read, reader, (uint8_t *)body, (size_t)content_len) < 0) {
        send_json_error(cfd, 400, "Bad Request", "Truncated body");
        return;
    }
    body[content_len] = '\0';

    char ssid[128], psk[128], esc_ssid[256], esc_psk[256];
    if (!extract_json_str(body, "ssid", ssid, sizeof(ssid)) || !*ssid) {
        send_json_error(cfd, 400, "Bad Request", "Missing SSID");
        return;
    }
    psk[0] = '\0';
    extract_json_str(body, "psk", psk, sizeof(psk));

    if (!sanitize_wpa_str(ssid, esc_ssid, sizeof(esc_ssid)) ||
        !sanitize_wpa_str(psk, esc_psk, sizeof(esc_psk))) {
        send_json_error(cfd, 400, "Bad Request", "SSID or PSK contains disallowed control characters");
        return;
    }
    if (*psk && (strlen(psk) < 8 || strlen(psk) > 63)) {
        send_json_error(cfd, 400, "Bad Request", "WPA2 passphrase must be 8..63 characters (or empty for open)");
        return;
    }

    char wpa[1024];
    if (*psk) {
        snprintf(wpa, sizeof(wpa),
                 "ctrl_interface=/tmp/wpa\n"
                 "update_config=1\n"
                 "network={\n"
                 "    ssid=\"%s\"\n"
                 "    psk=\"%s\"\n"
                 "}\n", esc_ssid, esc_psk);
    } else {
        snprintf(wpa, sizeof(wpa),
                 "ctrl_interface=/tmp/wpa\n"
                 "update_config=1\n"
                 "network={\n"
                 "    ssid=\"%s\"\n"
                 "    key_mgmt=NONE\n"
                 "}\n", esc_ssid);
    }

    mkdir_p_dir(g_tmp_dir);
    char wpa_tmp[320], flag_tmp[320];
    snprintf(wpa_tmp, sizeof(wpa_tmp), "%s/wpa.conf", g_tmp_dir);
    snprintf(flag_tmp, sizeof(flag_tmp), "%s/wifi_reload.flag", g_tmp_dir);
    if (write_file_atomic(wpa_tmp, wpa, 0600) < 0) {
        send_json_error(cfd, 500, "Internal Error", "Failed saving runtime wpa.conf");
        return;
    }
    int persisted = (persist_to_cache_file("wpa.conf", wpa, 0600) == 0);
    write_file_atomic(flag_tmp, "1\n", 0600);
    hlog("wifi_connect: saved wpa.conf for SSID='%s' cache_persisted=%d", esc_ssid, persisted);
    send_json(cfd, 200, "OK", persisted
              ? "{\"ok\":true,\"msg\":\"Saved wpa.conf & persisted to /cache; switching to STA\"}"
              : "{\"ok\":true,\"msg\":\"Saved runtime wpa.conf (/cache persist unavailable); switching to STA\"}");
}

/* ---------- ADB Keys Management ---------- */

static void handle_api_adb_keys_get(int cfd)
{
    char *resp = (char *)malloc(32768);
    if (!resp) { send_json_error(cfd, 500, "Internal Error", "OOM"); return; }
    size_t pos = 0;
    buf_append(resp, 32768, &pos, "{\"ok\":true,\"keys\":[");
    FILE *f = fopen(g_adb_keys_prod, "r");
    int first = 1;
    if (f) {
        char line[2048];
        while (fgets(line, sizeof(line), f)) {
            line[strcspn(line, "\r\n")] = '\0';
            if (!*line) continue;
            char *sp = strchr(line, ' ');
            const char *host = (sp && sp[1]) ? (sp + 1) : "Unnamed ADB Key";
            char prev[48], eh[128], ep[96];
            snprintf(prev, sizeof(prev), "%.28s...", line);
            json_escape(host, eh, sizeof(eh));
            json_escape(prev, ep, sizeof(ep));
            if (pos + strlen(eh) + strlen(ep) + 64 < 32700) {
                buf_append(resp, 32768, &pos, "%s{\"host\":\"%s\",\"preview\":\"%s\"}",
                           first ? "" : ",", eh, ep);
                first = 0;
            }
        }
        fclose(f);
    }
    buf_append(resp, 32768, &pos, "]}");
    send_json(cfd, 200, "OK", resp);
    free(resp);
}

static int sync_adb_keys_all(const char *all_content)
{
    if (write_file_atomic(g_adb_keys_prod, all_content, 0644) < 0)
        return -1;
    if (write_file_atomic(g_adb_keys_data, all_content, 0640) < 0)
        hlog("adb_keys: WARN failed writing %s", g_adb_keys_data);
    if (persist_to_cache_file("adb_keys", all_content, 0600) < 0)
        hlog("adb_keys: WARN failed persisting to /cache/gw-recovery/adb_keys");
    return 0;
}

static void handle_api_adb_keys_post(int cfd, const char *query, http_body_reader_t *reader, uint64_t content_len)
{
    char pin[16], err[160];
    query_param(query, "pin", pin, sizeof(pin));
    if (!check_pin_and_web(pin, 0, err, sizeof(err))) {
        send_json_error(cfd, 403, "Forbidden", err);
        return;
    }
    if (content_len < 16 || content_len > 2048) {
        send_json_error(cfd, 400, "Bad Request", "Invalid ADB public key length");
        return;
    }
    char key[2049];
    if (gw_read_exact(http_body_read, reader, (uint8_t *)key, (size_t)content_len) < 0) {
        send_json_error(cfd, 400, "Bad Request", "Truncated key body");
        return;
    }
    key[content_len] = '\0';
    /* Strip trailing \r/\n only, then REJECT any remaining embedded \r/\n/control chars */
    size_t kl = strlen(key);
    while (kl > 0 && (key[kl - 1] == '\r' || key[kl - 1] == '\n'))
        key[--kl] = '\0';
    if (kl < 16) {
        send_json_error(cfd, 400, "Bad Request", "Empty or malformed ADB key");
        return;
    }
    for (size_t i = 0; i < kl; i++) {
        unsigned char c = (unsigned char)key[i];
        if (c < 0x20 || c == 0x7f) {
            send_json_error(cfd, 400, "Bad Request", "Embedded newline/control characters not allowed in ADB key");
            return;
        }
    }

    char *buf = (char *)calloc(1, 65536);
    if (!buf) { send_json_error(cfd, 500, "Internal Error", "OOM"); return; }
    size_t pos = 0;
    int dup = 0;
    FILE *f = fopen(g_adb_keys_prod, "r");
    if (f) {
        char line[2048];
        while (fgets(line, sizeof(line), f)) {
            line[strcspn(line, "\r\n")] = '\0';
            if (!*line) continue;
            if (strcmp(line, key) == 0) dup = 1;
            buf_append(buf, 65536, &pos, "%s\n", line);
        }
        fclose(f);
    }
    if (!dup)
        buf_append(buf, 65536, &pos, "%s\n", key);
    if (sync_adb_keys_all(buf) < 0) {
        free(buf);
        send_json_error(cfd, 500, "Internal Error", "Failed writing adb_keys");
        return;
    }
    free(buf);
    send_json(cfd, 200, "OK", "{\"ok\":true,\"msg\":\"ADB key saved\"}");
}

static void handle_api_adb_keys_delete(int cfd, const char *query)
{
    char pin[16], idx_s[16], err[160];
    query_param(query, "pin", pin, sizeof(pin));
    query_param(query, "index", idx_s, sizeof(idx_s));
    if (!check_pin_and_web(pin, 0, err, sizeof(err))) {
        send_json_error(cfd, 403, "Forbidden", err);
        return;
    }
    uint64_t target_u = 0;
    if (!parse_u64_strict(idx_s, &target_u) || target_u > 1000) {
        send_json_error(cfd, 400, "Bad Request", "Invalid key index");
        return;
    }
    int target = (int)target_u;
    char *buf = (char *)calloc(1, 65536);
    if (!buf) { send_json_error(cfd, 500, "Internal Error", "OOM"); return; }
    size_t pos = 0;
    int cur = 0, removed = 0;
    FILE *f = fopen(g_adb_keys_prod, "r");
    if (f) {
        char line[2048];
        while (fgets(line, sizeof(line), f)) {
            line[strcspn(line, "\r\n")] = '\0';
            if (!*line) continue;
            if (cur == target) { removed = 1; cur++; continue; }
            buf_append(buf, 65536, &pos, "%s\n", line);
            cur++;
        }
        fclose(f);
    }
    if (!removed) {
        free(buf);
        send_json_error(cfd, 404, "Not Found", "Key index out of range");
        return;
    }
    if (sync_adb_keys_all(buf) < 0) {
        free(buf);
        send_json_error(cfd, 500, "Internal Error", "Failed updating adb_keys");
        return;
    }
    free(buf);
    send_json(cfd, 200, "OK", "{\"ok\":true,\"msg\":\"ADB key removed\"}");
}

/* ---------- Reboot & PIN-Gated Logs ---------- */

static void handle_api_reboot(int cfd, const char *query)
{
    char pin[16], target[32], err[160];
    query_param(query, "pin", pin, sizeof(pin));
    query_param(query, "target", target, sizeof(target));
    if (!check_pin_and_web(pin, 0, err, sizeof(err))) {
        send_json_error(cfd, 403, "Forbidden", err);
        return;
    }
    int lfd = acquire_flash_lock();
    if (lfd < 0) {
        send_json_error(cfd, 409, "Conflict", "Refusing reboot while a flash job is actively running");
        return;
    }
    const char *prop_val = NULL;
    if (!strcmp(target, "system")) prop_val = "reboot";
    else if (!strcmp(target, "recovery")) prop_val = "reboot,recovery";
    else if (!strcmp(target, "download")) prop_val = "reboot,download";
    else if (!strcmp(target, "poweroff")) prop_val = "shutdown";
    else {
        close(lfd);
        send_json_error(cfd, 400, "Bad Request", "Unknown reboot target");
        return;
    }
    send_json(cfd, 200, "OK", "{\"ok\":true,\"msg\":\"Power command queued\"}");
#ifndef GW_HTTPD_HOST_TEST
    sync();
    pid_t p = fork();
    if (p == 0) {
        execl("/system/bin/setprop", "setprop", "sys.powerctl", prop_val, (char *)NULL);
        _exit(127);
    }
#else
    (void)prop_val;
#endif
    close(lfd);
}

static void handle_api_logs(int cfd, const char *query)
{
    char pin[16], err[160];
    query_param(query, "pin", pin, sizeof(pin));
    if (!check_pin_and_web(pin, 0, err, sizeof(err))) {
        send_json_error(cfd, 403, "Forbidden", err);
        return;
    }
    char *buf = (char *)calloc(1, 16384);
    if (!buf) { send_response(cfd, 500, "Internal Error", "text/plain", "OOM", 3); return; }
    size_t pos = 0;
    const char *files[3] = {g_wifi_log_path, g_ui_log_path, g_log_path};
    const char *names[3] = {"gw_wifiadb.log", "gw_ui.log", "gw_httpd.log"};
    for (int fi = 0; fi < 3; fi++) {
        buf_append(buf, 16384, &pos, "=== %s ===\n", names[fi]);
        FILE *f = fopen(files[fi], "r");
        if (f) {
            fseek(f, 0, SEEK_END);
            long sz = ftell(f);
            if (sz > 4096) fseek(f, sz - 4096, SEEK_SET);
            else fseek(f, 0, SEEK_SET);
            if (pos + 2 < 16384) {
                size_t avail = 16382 - pos;
                if (avail > 4096) avail = 4096;
                size_t n = fread(buf + pos, 1, avail, f);
                pos += n;
                buf[pos++] = '\n';
            }
            fclose(f);
        }
    }
    send_response(cfd, 200, "OK", "text/plain; charset=utf-8", buf, pos);
    free(buf);
}

/* ---------- HTTP Connection Dispatcher ---------- */

static void handle_client(int cfd)
{
    struct timeval tv = {.tv_sec = 30, .tv_usec = 0};
    setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    uint8_t *hbuf = (uint8_t *)malloc(HEADER_MAX_BYTES + 1);
    if (!hbuf) return;

    size_t hlen = 0;
    uint8_t *hdr_end = NULL;
    while (hlen < HEADER_MAX_BYTES) {
        ssize_t n = recv(cfd, hbuf + hlen, HEADER_MAX_BYTES - hlen, 0);
        if (n <= 0) break;
        hlen += (size_t)n;
        hbuf[hlen] = '\0';
        hdr_end = (uint8_t *)strstr((char *)hbuf, "\r\n\r\n");
        if (hdr_end) break;
    }
    if (!hdr_end) {
        free(hbuf);
        return;
    }

    size_t hdr_bytes = (size_t)(hdr_end - hbuf) + 4;
    *hdr_end = '\0';

    char method[16], target[1024], version[16];
    if (sscanf((char *)hbuf, "%15s %1023s %15s", method, target, version) != 3) {
        send_json_error(cfd, 400, "Bad Request", "Malformed HTTP request line");
        free(hbuf);
        return;
    }

    uint64_t content_len = 0;
    int seen_cl = 0;
    int has_bad_cl = 0;
    int has_chunked = 0;
    int expect_continue = 0;
    char *line = strchr((char *)hbuf, '\n');
    if (line) line++;
    while (line && *line) {
        char *eol = strchr(line, '\n');
        char *next = eol ? (eol + 1) : NULL;
        if (eol) *eol = '\0';
        if (strncasecmp(line, "Content-Length:", 15) == 0) {
            if (seen_cl || !parse_u64_strict(line + 15, &content_len))
                has_bad_cl = 1;
            seen_cl = 1;
        } else if (strncasecmp(line, "Transfer-Encoding:", 18) == 0 &&
                   strcasestr(line + 18, "chunked")) {
            has_chunked = 1;
        } else if (strncasecmp(line, "Expect:", 7) == 0 && strcasestr(line + 7, "100-continue")) {
            expect_continue = 1;
        }
        line = next;
    }
    if (has_bad_cl) {
        send_json_error(cfd, 400, "Bad Request", "Invalid Content-Length header");
        free(hbuf);
        return;
    }
    if (has_chunked) {
        send_json_error(cfd, 411, "Length Required", "Chunked transfer-encoding not supported; send Content-Length");
        free(hbuf);
        return;
    }

    char path[1024], query[1024];
    query[0] = '\0';
    char *qmark = strchr(target, '?');
    if (qmark) {
        *qmark = '\0';
        snprintf(query, sizeof(query), "%s", qmark + 1);
    }
    snprintf(path, sizeof(path), "%s", target);

    if (strcmp(path, "/api/flash/upload") == 0 ||
        strcmp(path, "/api/flash/stream") == 0 ||
        strcmp(path, "/api/flash/prepare") == 0 ||
        strcmp(path, "/api/backup") == 0) {
        struct timeval ltv = {.tv_sec = 300, .tv_usec = 0};
        setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &ltv, sizeof(ltv));
        setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &ltv, sizeof(ltv));
    }

    http_body_reader_t reader = {
        .fd = cfd,
        .prebuf = hbuf + hdr_bytes,
        .prelen = hlen > hdr_bytes ? (hlen - hdr_bytes) : 0,
        .preoff = 0,
        .remaining = content_len,
        .sha = NULL
    };

    if (!strcmp(method, "GET") && (!strcmp(path, "/") || !strcmp(path, "/index.html"))) {
        send_response(cfd, 200, "OK", "text/html; charset=utf-8",
                      GW_WEB_INDEX_HTML, sizeof(GW_WEB_INDEX_HTML) - 1);
    } else if (!strcmp(method, "GET") && !strcmp(path, "/api/status")) {
        handle_api_status(cfd);
    } else if (!strcmp(method, "GET") && !strcmp(path, "/api/partitions")) {
        handle_api_partitions(cfd);
    } else if (!strcmp(method, "GET") && !strcmp(path, "/api/backup")) {
        handle_api_backup(cfd, query);
    } else if (!strcmp(method, "POST") && !strcmp(path, "/api/flash/upload")) {
        handle_api_flash_upload(cfd, query, &reader, content_len, expect_continue);
    } else if (!strcmp(method, "POST") && !strcmp(path, "/api/flash/prepare")) {
        handle_api_flash_prepare(cfd, query);
    } else if (!strcmp(method, "POST") && !strcmp(path, "/api/flash/stream")) {
        handle_api_flash_stream(cfd, query, &reader, content_len, expect_continue);
    } else if (!strcmp(method, "POST") && !strcmp(path, "/api/flash/cancel")) {
        handle_api_flash_cancel(cfd, query);
    } else if (!strcmp(method, "POST") && !strcmp(path, "/api/wifi/scan")) {
        handle_api_wifi_scan(cfd, query);
    } else if (!strcmp(method, "POST") && !strcmp(path, "/api/wifi/connect")) {
        handle_api_wifi_connect(cfd, query, &reader, content_len);
    } else if (!strcmp(method, "GET") && !strcmp(path, "/api/adb/keys")) {
        handle_api_adb_keys_get(cfd);
    } else if (!strcmp(method, "POST") && !strcmp(path, "/api/adb/keys")) {
        handle_api_adb_keys_post(cfd, query, &reader, content_len);
    } else if (!strcmp(method, "DELETE") && !strcmp(path, "/api/adb/keys")) {
        handle_api_adb_keys_delete(cfd, query);
    } else if (!strcmp(method, "POST") && !strcmp(path, "/api/reboot")) {
        handle_api_reboot(cfd, query);
    } else if (!strcmp(method, "GET") && !strcmp(path, "/api/logs")) {
        handle_api_logs(cfd, query);
    } else {
        send_json_error(cfd, 404, "Not Found", "Unknown endpoint");
    }

    free(hbuf);
}

int main(void)
{
    init_env();
    signal(SIGPIPE, SIG_IGN);

    /* Parent SIGCHLD reaper (tracks worker cap; child restores SIG_DFL so waitpid works!) */
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = sigchld_reaper;
    sa.sa_flags = SA_RESTART | SA_NOCLDSTOP;
    sigaction(SIGCHLD, &sa, NULL);

    int sfd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (sfd < 0) {
        hlog("gw_httpd: socket() failed: %s", strerror(errno));
        return 1;
    }
    int opt = 1;
    setsockopt(sfd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)g_port);
    if (inet_pton(AF_INET, g_bind_addr, &addr.sin_addr) != 1)
        addr.sin_addr.s_addr = INADDR_ANY;

    if (bind(sfd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        hlog("gw_httpd: bind(%s:%d) failed: %s", g_bind_addr, g_port, strerror(errno));
        close(sfd);
        return 1;
    }
    if (listen(sfd, 16) < 0) {
        hlog("gw_httpd: listen() failed: %s", strerror(errno));
        close(sfd);
        return 1;
    }
    hlog("gw_httpd %s listening on %s:%d", GW_VERSION, g_bind_addr, g_port);

    sigset_t chld_mask, old_mask;
    sigemptyset(&chld_mask);
    sigaddset(&chld_mask, SIGCHLD);

    for (;;) {
        int cfd = accept4(sfd, NULL, NULL, SOCK_CLOEXEC);
        if (cfd < 0) {
            if (errno == EINTR) continue;
            usleep(50000);
            continue;
        }
        /* Critical P1 fix: block SIGCHLD across reap + cap check + fork() + increment
         * so sigchld_reaper cannot race with fork() or non-atomic ARM32 RMW on g_active_workers. */
        sigprocmask(SIG_BLOCK, &chld_mask, &old_mask);
        while (waitpid(-1, NULL, WNOHANG) > 0) {
            if (g_active_workers > 0) g_active_workers--;
        }
        if (g_active_workers >= MAX_WORKERS) {
            sigprocmask(SIG_SETMASK, &old_mask, NULL);
            send_json_error(cfd, 503, "Service Unavailable", "Too many concurrent requests");
            close(cfd);
            continue;
        }
        pid_t p = fork();
        if (p == 0) {
            /* Critical P0-2 + P1 fix: restore SIGCHLD to SIG_DFL and unblock it so waitpid() works inside worker */
            signal(SIGCHLD, SIG_DFL);
            sigprocmask(SIG_SETMASK, &old_mask, NULL);
            close(sfd);
            handle_client(cfd);
            close(cfd);
            _exit(0);
        }
        if (p > 0) {
            g_active_workers++;
        }
        sigprocmask(SIG_SETMASK, &old_mask, NULL);
        if (p < 0) {
            send_json_error(cfd, 503, "Service Unavailable", "Worker fork failed");
        }
        close(cfd);
    }
}
