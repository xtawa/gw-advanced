/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * org.asteroidos.Ssh1: SSH for the settings of the watch and of the phone. On and off, login
 * with the password of the user, that password, the keys. What is not a call here cannot be
 * asked for: no paths, no commands, no accounts but those below.
 *
 *   fresh-ssh          the service, started by the bus, ends when nobody calls
 *   fresh-ssh apply    at boot: from what is kept to what sshd reads
 */
#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <shadow.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <systemd/sd-bus.h>
#include <systemd/sd-daemon.h>
#include <time.h>
#include <unistd.h>

#include "key.h"

#define NAME "org.asteroidos.Ssh1"
#define PATH "/org/asteroidos/Ssh"
#define USER "ceres"

#define STATE "/var/lib/fresh-ssh"
#define OFF "off"                   /* in STATE: sshd.socket has conditions on it and on RESCUED */
#define LOGIN "password"            /* in STATE: password login is on, LOGIN_SET or LOGIN_EMPTY */
#define RUN "/run/fresh"            /* RUN/ssh has the AuthorizedKeysFile, RUN/sshd what 10-fresh.conf includes */
#define RESCUED "ssh-rescue"        /* in RUN: SSH is on, whatever STATE says */
#define RUN_LOGIN "password.conf"
/* Kept in /cache/asteroid/ssh, which outlives a new image. The keys of the service are in
 * /cache/wifi-adb, shared with the other systems and only read. */
#define SERVICE_KEYS "authorized_keys"
#define RESCUE "ssh-on"
#define SERVICE_MAX (256 * 1024)
#define HOST_KEY "/etc/ssh/ssh_host_ed25519_key.pub"

#define KEYS_MAX 32
#define FILE_MAX 65536
#define PASSWORD_MIN 8
#define PASSWORD_MAX 64
#define IDLE_MS 30000

static const char LOGIN_SET[] = "set\n", LOGIN_EMPTY[] = "empty\n";
/* The account of watch-bridge, for a computer; only where there is one. A key for it is worth one for root. */
#define BRIDGE "watchman"
static const char *const accounts[] = { "root", USER, BRIDGE };

static sd_bus *bus;

/* The user stays when watch-bridge goes; its shell does not */
static bool is_there(const char *account)
{
    struct passwd *pw;

    return strcmp(account, BRIDGE) || ((pw = getpwnam(BRIDGE)) && !access(pw->pw_shell, X_OK));
}

/* Files */

/* By name in a directory that is open: what is above it can be moved by others in /cache */
static char *read_at(int dir, const char *name, size_t max, size_t *len)
{
    int fd = openat(dir, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    struct stat st;
    char *text = NULL;
    size_t n = 0;
    ssize_t r = 1;

    if (fd < 0)
        return NULL;
    errno = EINVAL;
    if (!fstat(fd, &st) && S_ISREG(st.st_mode))
        text = malloc(max + 2);
    while (text && n <= max && (r = read(fd, text + n, max + 1 - n)) != 0)
        if (r > 0) {
            n += (size_t)r;
        } else if (errno != EINTR) {
            int e = errno;

            free(text);
            text = NULL;
            errno = e;
        }
    if (text && n > max) {
        free(text);
        text = NULL;
        errno = EFBIG;
    }
    if (text) {
        text[n] = 0;
        if (len)
            *len = n;
        close(fd);
    } else {
        int e = errno;

        close(fd);
        errno = e;
    }
    return text;
}

/* Whole or not at all, also when the power goes */
static int write_at(int dir, const char *name, const char *text, size_t len, mode_t mode)
{
    char new[64];
    int fd, r = 0;

    if (snprintf(new, sizeof(new), "%s.new", name) >= (int)sizeof(new))
        return -ENAMETOOLONG;
    unlinkat(dir, new, 0);
    fd = openat(dir, new, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, mode);
    if (fd < 0)
        return -errno;
    for (size_t n = 0; n < len && !r;) {
        ssize_t w = write(fd, text + n, len - n);

        if (w >= 0)
            n += (size_t)w;
        else if (errno != EINTR)
            r = -errno;
    }
    if (!r && (fchmod(fd, mode) || fsync(fd)))
        r = -errno;
    if (close(fd) && !r)
        r = -errno;
    if (!r && renameat(dir, new, dir, name))
        r = -errno;
    if (r)
        unlinkat(dir, new, 0);
    return r ? r : fsync(dir) ? -errno : 0;
}

static int remove_at(int dir, const char *name)
{
    if (unlinkat(dir, name, 0))
        return errno == ENOENT ? 0 : -errno;
    return fsync(dir) ? -errno : 0;
}

static bool exists_at(int dir, const char *name)
{
    struct stat st;

    return !fstatat(dir, name, &st, AT_SYMLINK_NOFOLLOW);
}

/* A directory of root's, not through a link; made when it is missing and make is not 0. Its mode
 * is set when it is ours. */
static int open_dir(int parent, const char *name, mode_t make, bool ours)
{
    struct stat st;
    int fd, r;

    if (make && mkdirat(parent, name, make) && errno != EEXIST)
        return -errno;
    fd = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        return -errno;
    r = fstat(fd, &st) ? -errno : st.st_uid ? -EPERM : 0;
    if (!r && make && ours && (st.st_mode & 07777) != make && fchmod(fd, make))
        r = -errno;
    if (r) {
        close(fd);
        return r;
    }
    return fd;
}

/* Where the keys are kept. /cache is Android's, so all below it is looked at on the way. */
static int open_keep(bool make)
{
    int cache = open("/cache", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC), above, fd;

    if (cache < 0)
        return -errno;
    above = open_dir(cache, "asteroid", make ? 0700 : 0, false);
    close(cache);
    if (above < 0)
        return above;
    fd = open_dir(above, "ssh", make ? 0700 : 0, true);
    close(above);
    return fd;
}

static int open_service(void)
{
    int cache = open("/cache", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC), fd;

    if (cache < 0)
        return -errno;
    fd = openat(cache, "wifi-adb", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
        fd = -errno;
    close(cache);
    return fd;
}

/* Open for as long as the program runs; below 0 when it cannot be used */
static int state_dir = -1, run_dir = -1, keys_dir = -1, sshd_dir = -1;

static void open_dirs(void)
{
    static const struct {
        const char *path;
        mode_t mode;
        int *fd;
    } dirs[] = { { RUN, 0755, &run_dir }, { RUN "/ssh", 0755, &keys_dir }, { RUN "/sshd", 0700, &sshd_dir }, { STATE, 0700, &state_dir } };

    for (size_t i = 0; i < sizeof(dirs) / sizeof(*dirs); i++) {
        *dirs[i].fd = open_dir(AT_FDCWD, dirs[i].path, dirs[i].mode, true);
        if (*dirs[i].fd < 0)
            fprintf(stderr, "%s: %s\n", dirs[i].path, strerror(-*dirs[i].fd));
    }
}

/* Keys */

struct entry {
    struct key key;
    bool fixed;
};

struct list {
    struct entry *entries;
    size_t count;
};

static void free_list(struct list *l)
{
    free(l->entries);
    memset(l, 0, sizeof(*l));
}

static int append(struct list *l, const struct key *k, bool fixed)
{
    struct entry *e = reallocarray(l->entries, l->count + 1, sizeof(*e));

    if (!e)
        return -ENOMEM;
    l->entries = e;
    e[l->count].key = *k;
    e[l->count++].fixed = fixed;
    return 0;
}

static int load_lines(struct list *l, const char *text, size_t size, bool fixed)
{
    struct key k;
    int r = 0;

    while (size && !r) {
        const char *end = memchr(text, '\n', size);
        size_t len = end ? (size_t)(end - text) : size;

        if (fixed ? key_find(text, len, &k) : key_parse(text, len, &k) == KEY_OK)
            r = append(l, &k, fixed);
        len += end != NULL;
        text += len;
        size -= len;
    }
    return r;
}

static void keep_name(char name[32], const char *account)
{
    snprintf(name, 32, "keys.%s", account);
}

/* A file that is not there is empty; one that cannot be read is an error. What could not be read
 * would be lost when the list is written again. */
static int read_optional(int dir, const char *name, size_t max, char **text, size_t *len)
{
    *text = NULL;
    *len = 0;
    if (dir < 0)
        return dir == -ENOENT ? 0 : dir;
    *text = read_at(dir, name, max, len);
    return *text || errno == ENOENT ? 0 : -errno;
}

static int read_service(const char *account, char **text, size_t *len)
{
    int dir, r;

    *text = NULL;
    *len = 0;
    if (strcmp(account, "root"))
        return 0;
    dir = open_service();
    r = read_optional(dir, SERVICE_KEYS, SERVICE_MAX, text, len);
    if (dir >= 0)
        close(dir);
    if (r)
        fprintf(stderr, "keys of the service: %s\n", strerror(-r));
    return r;
}

static int read_own(const char *account, char **text, size_t *len)
{
    int dir = open_keep(false), r;
    char name[32];

    keep_name(name, account);
    r = read_optional(dir, name, FILE_MAX, text, len);
    if (dir >= 0)
        close(dir);
    return r;
}

static int load(const char *account, struct list *l)
{
    char *text;
    size_t len;
    int r;

    memset(l, 0, sizeof(*l));
    r = read_service(account, &text, &len);
    if (!r)
        r = load_lines(l, text, len, true);
    free(text);
    if (!r) {
        r = read_own(account, &text, &len);
        if (!r)
            r = load_lines(l, text, len, false);
        free(text);
    }
    if (r)
        free_list(l);
    return r;
}

static struct entry *find(struct list *l, const char *id)
{
    for (size_t i = 0; i < l->count; i++)
        if (!strcmp(l->entries[i].key.id, id))
            return &l->entries[i];
    return NULL;
}

/* The lines of what is not fixed */
static char *format(const struct list *l, size_t *len)
{
    char *text = NULL;
    FILE *f = open_memstream(&text, len);

    if (!f)
        return NULL;
    for (size_t i = 0; i < l->count; i++)
        if (!l->entries[i].fixed) {
            const struct key *k = &l->entries[i].key;

            fprintf(f, "%s %s%s%s\n", k->type, k->text, *k->name ? " " : "", k->name);
        }
    if (fclose(f)) {
        free(text);
        return NULL;
    }
    return text;
}

/* To where sshd reads. Those of the service as they are, with their options. What cannot be
 * read leaves a list that is there already; with none there, the rest is better than nothing. */
static int publish(const char *account)
{
    char *own = NULL, *service = NULL, *text = NULL, *lines = NULL;
    size_t own_len, service_len, total = 0, lines_len = 0;
    struct list l = { 0 };
    int r, e;
    FILE *f;

    r = read_service(account, &service, &service_len);
    e = read_own(account, &own, &own_len);
    if (!e)
        e = load_lines(&l, own, own_len, false);
    if (!e && !(lines = format(&l, &lines_len)))
        e = -ENOMEM;
    r = r ? r : e;
    free_list(&l);
    if (r && exists_at(keys_dir, account))
        goto out;
    f = open_memstream(&text, &total);
    if (!f) {
        r = -ENOMEM;
        goto out;
    }
    if (service) {
        fwrite(service, 1, service_len, f);
        fputc('\n', f);
    }
    if (lines)
        fwrite(lines, 1, lines_len, f);
    e = fclose(f) ? -ENOMEM : write_at(keys_dir, account, text, total, strcmp(account, "root") ? 0644 : 0600);
    r = r ? r : e;
out:
    free(text);
    free(lines);
    free(own);
    free(service);
    return r;
}

static int store(const char *account, const struct list *l)
{
    char name[32];
    size_t len = 0;
    char *text = format(l, &len);
    int dir, r;

    if (!text)
        return -ENOMEM;
    dir = open_keep(true);
    keep_name(name, account);
    r = dir < 0 ? dir : write_at(dir, name, text, len, 0600);
    if (dir >= 0)
        close(dir);
    free(text);
    return r ? r : publish(account);
}

/* The password */

/* Of the user, in the shadow file: 1 empty, 0 not, or an error */
static int password_empty(void)
{
    FILE *f = fopen("/etc/shadow", "re");
    struct spwd *sp;
    int r = -ENOENT;

    if (!f)
        return -errno;
    while ((sp = fgetspent(f)))
        if (!strcmp(sp->sp_namp, USER)) {
            r = !sp->sp_pwdp || !*sp->sp_pwdp;
            if (sp->sp_pwdp)
                explicit_bzero(sp->sp_pwdp, strlen(sp->sp_pwdp));
            break;
        }
    fclose(f);
    return r;
}

/* What is kept and the password make the file of sshd. A password that is gone takes password
 * login with it, unless it was switched on without one. */
static int apply_login(void)
{
    char *state = read_at(state_dir, LOGIN, 64, NULL);
    bool on = state && (!strcmp(state, LOGIN_SET) || !strcmp(state, LOGIN_EMPTY));
    bool may_be_empty = on && !strcmp(state, LOGIN_EMPTY);
    int empty = password_empty(), r = 0, e;
    char text[160];

    free(state);
    if (on && empty < 0) {
        /* Not for good: it is looked at again */
        e = remove_at(sshd_dir, RUN_LOGIN);
        return e ? e : empty;
    }
    if (on && empty && !may_be_empty) {
        fprintf(stderr, "password login is off: there is no password\n");
        on = false;
        r = remove_at(state_dir, LOGIN);
    }
    if (!on) {
        e = remove_at(sshd_dir, RUN_LOGIN);
        return r ? r : e;
    }
    if (!empty && may_be_empty)
        r = write_at(state_dir, LOGIN, LOGIN_SET, strlen(LOGIN_SET), 0600);
    snprintf(text, sizeof(text), "Match User " USER "\n\tPasswordAuthentication yes\n%s",
             empty ? "\tPermitEmptyPasswords yes\n" : "");
    /* Also when the state could not be written: what sshd reads fits the password */
    e = write_at(sshd_dir, RUN_LOGIN, text, strlen(text), 0600);
    return r ? r : e;
}

/* Runs a program with a text on its standard input; what it prints is dropped */
static int run(char *const argv[], const char *input, size_t len)
{
    char *const env[] = { (char *)"PATH=/usr/sbin:/usr/bin:/sbin:/bin", (char *)"LC_ALL=C", NULL };
    int fds[2], status, r = 0;
    pid_t pid;

    if (pipe2(fds, O_CLOEXEC))
        return -errno;
    pid = fork();
    if (pid < 0) {
        r = -errno;
        close(fds[0]);
        close(fds[1]);
        return r;
    }
    if (!pid) {
        int null = open("/dev/null", O_WRONLY);

        signal(SIGPIPE, SIG_DFL);
        if (null < 0 || dup2(fds[0], 0) < 0 || dup2(null, 1) < 0 || dup2(null, 2) < 0)
            _exit(127);
        execve(argv[0], argv, env);
        _exit(127);
    }
    close(fds[0]);
    for (size_t n = 0; n < len && !r;) {
        ssize_t w = write(fds[1], input + n, len - n);

        if (w >= 0)
            n += (size_t)w;
        else if (errno != EINTR)
            r = -errno;
    }
    close(fds[1]);
    while (waitpid(pid, &status, 0) < 0)
        if (errno != EINTR)
            return -errno;
    if (!r && (!WIFEXITED(status) || WEXITSTATUS(status)))
        r = -EIO;
    return r;
}

/* No date of the last change: with a clock that is wrong the password would have expired */
static int no_expiry(void)
{
    char *const argv[] = { (char *)"/usr/bin/chage", (char *)"-d", (char *)"-1", (char *)USER, NULL };

    return run(argv, "", 0);
}

static bool good_password(const char *p)
{
    size_t len = strlen(p);

    if (len < PASSWORD_MIN || len > PASSWORD_MAX || p[0] == ' ' || p[len - 1] == ' ')
        return false;
    for (size_t i = 0; i < len; i++)
        if (p[i] < 0x20 || p[i] > 0x7e)
            return false;
    return true;
}

static int set_password(const char *password)
{
    char *const argv[] = { (char *)"/usr/sbin/chpasswd", NULL };
    char line[sizeof(USER) + PASSWORD_MAX + 2];
    int n = snprintf(line, sizeof(line), USER ":%s\n", password), r;

    r = run(argv, line, (size_t)n);
    explicit_bzero(line, sizeof(line));
    if (!r && password_empty())
        r = -EIO;
    return r;
}

static int remove_password(void)
{
    char *const argv[] = { (char *)"/usr/bin/passwd", (char *)"-d", (char *)USER, NULL };
    int r = run(argv, "", 0);

    return !r && password_empty() != 1 ? -EIO : r;
}

/* systemd */

#define SYSTEMD "org.freedesktop.systemd1", "/org/freedesktop/systemd1", "org.freedesktop.systemd1.Manager"

static int unit(const char *method, const char *name)
{
    sd_bus_error err = SD_BUS_ERROR_NULL;
    int r = sd_bus_call_method(bus, SYSTEMD, method, &err, NULL, "ss", name, "replace");

    if (r < 0)
        fprintf(stderr, "%s %s: %s\n", method, name, err.message ? err.message : strerror(-r));
    sd_bus_error_free(&err);
    return r < 0 ? r : 0;
}

static bool socket_is(const char *want)
{
    char *state = NULL;
    bool is;

    if (sd_bus_get_property_string(bus, "org.freedesktop.systemd1", "/org/freedesktop/systemd1/unit/sshd_2esocket",
                                   "org.freedesktop.systemd1.Unit", "ActiveState", NULL, &state) < 0)
        return false;
    is = !strcmp(state, want);
    free(state);
    return is;
}

static int wait_socket(bool open)
{
    for (int i = 0; i < 50; i++) {
        if (open ? socket_is("active") : socket_is("inactive") || socket_is("failed"))
            return 0;
        usleep(100000);
    }
    return -ETIMEDOUT;
}

/* The connections there are; stops them as well */
static int sessions(bool stop)
{
    sd_bus_message *reply = NULL;
    const char *name, *state;
    int r, n = 0;

    r = sd_bus_call_method(bus, SYSTEMD, "ListUnitsByPatterns", NULL, &reply, "asas", 0, 1, "sshd@*.service");
    if (r >= 0)
        r = sd_bus_message_enter_container(reply, 'a', "(ssssssouso)");
    while (r >= 0
           && (r = sd_bus_message_read(reply, "(ssssssouso)", &name, NULL, NULL, &state, NULL, NULL, NULL, NULL, NULL, NULL)) > 0) {
        if (!strcmp(state, "inactive") || !strcmp(state, "failed"))
            continue;
        n++;
        if (stop)
            unit("StopUnit", name);
    }
    sd_bus_message_unref(reply);
    return r < 0 ? r : n;
}

/* Calls */

static int caller(sd_bus_message *m, sd_bus_creds **c, uid_t *uid)
{
    static uid_t user = (uid_t)-1;
    int r;

    if (user == (uid_t)-1) {
        struct passwd *pw = getpwnam(USER);

        if (pw)
            user = pw->pw_uid;
    }
    r = sd_bus_query_sender_creds(m, SD_BUS_CREDS_EUID | SD_BUS_CREDS_PID | SD_BUS_CREDS_COMM | SD_BUS_CREDS_AUGMENT, c);
    if (r >= 0)
        r = sd_bus_creds_get_euid(*c, uid);
    if (r >= 0 && *uid && (user == (uid_t)-1 || *uid != user))
        r = -EPERM;
    return r;
}

/* Whether they may, and who did it. The bus has asked already; this does not depend on its file. */
static int allowed(sd_bus_message *m, const char *what, sd_bus_error *err)
{
    sd_bus_creds *c = NULL;
    const char *comm = "?";
    char name[KEY_NAME_MAX + 1];
    uid_t uid = (uid_t)-1;
    pid_t pid = 0;
    int r = caller(m, &c, &uid);

    if (r >= 0) {
        sd_bus_creds_get_pid(c, &pid);
        sd_bus_creds_get_comm(c, &comm);
        key_clean_name(comm, strlen(comm), name);
        fprintf(stderr, "%s, by %s (%d) of uid %u\n", what, name, (int)pid, (unsigned)uid);
    } else {
        fprintf(stderr, "refused: %s, uid %u\n", what, (unsigned)uid);
    }
    sd_bus_creds_unref(c);
    return r < 0 ? sd_bus_error_set(err, SD_BUS_ERROR_ACCESS_DENIED, "not for this user") : 0;
}

static int may_read(sd_bus *b, sd_bus_error *err)
{
    sd_bus_message *m = sd_bus_get_current_message(b);
    sd_bus_creds *c = NULL;
    uid_t uid;
    int r = m ? caller(m, &c, &uid) : -EPERM;

    sd_bus_creds_unref(c);
    return r < 0 ? sd_bus_error_set(err, SD_BUS_ERROR_ACCESS_DENIED, "not for this user") : 0;
}

static int failed(sd_bus_error *err, const char *what, int r)
{
    fprintf(stderr, "%s: %s\n", what, strerror(-r));
    return sd_bus_error_setf(err, NAME ".Error.Failed", "%s: %s", what, strerror(-r));
}

static void changed(const char *a, const char *b)
{
    sd_bus_emit_properties_changed(bus, PATH, NAME, a, b, NULL);
}

static int m_enabled(sd_bus_message *m, void *data, sd_bus_error *err)
{
    int on, r = sd_bus_message_read(m, "b", &on);

    (void)data;
    if (r < 0)
        return r;
    r = allowed(m, on ? "SSH on" : "SSH off", err);
    if (r < 0)
        return r;
    if (on) {
        r = remove_at(state_dir, OFF);
        /* Better until the next start than not at all */
        if (r)
            r = write_at(run_dir, RESCUED, "", 0, 0600);
        if (!r)
            r = unit("StartUnit", "sshd.socket");
        if (!r)
            r = wait_socket(true);
    } else {
        int e;

        /* Off for now also when it cannot be kept */
        r = write_at(state_dir, OFF, "", 0, 0600);
        e = remove_at(run_dir, RESCUED);
        r = r ? r : e;
        e = unit("StopUnit", "sshd.socket");
        if (!e)
            e = wait_socket(false);
        /* Nobody new comes in between */
        if (!e) {
            int n = sessions(true);

            e = n < 0 ? n : 0;
        }
        r = r ? r : e;
    }
    changed("Enabled", "Sessions");
    return r ? failed(err, "sshd.socket", r) : sd_bus_reply_method_return(m, "");
}

static int m_login(sd_bus_message *m, void *data, sd_bus_error *err)
{
    int on, empty, r = sd_bus_message_read(m, "b", &on);

    (void)data;
    if (r < 0)
        return r;
    r = allowed(m, on ? "password login on" : "password login off", err);
    if (r < 0)
        return r;
    if (on) {
        empty = password_empty();
        if (empty < 0)
            return failed(err, "password", empty);
        r = empty ? write_at(state_dir, LOGIN, LOGIN_EMPTY, strlen(LOGIN_EMPTY), 0600)
                  : write_at(state_dir, LOGIN, LOGIN_SET, strlen(LOGIN_SET), 0600);
    } else {
        r = remove_at(state_dir, LOGIN);
    }
    if (!r)
        r = apply_login();
    changed("PasswordLogin", NULL);
    return r ? failed(err, "password login", r) : sd_bus_reply_method_return(m, "");
}

static int m_set_password(sd_bus_message *m, void *data, sd_bus_error *err)
{
    const char *password;
    int r = sd_bus_message_read(m, "s", &password), e;

    (void)data;
    if (r < 0)
        return r;
    r = allowed(m, "a password to set", err);
    if (r < 0)
        return r;
    if (!good_password(password))
        return sd_bus_error_set(err, NAME ".Error.BadPassword", "8 to 64 printable ASCII characters");
    r = set_password(password);
    e = no_expiry();
    if (!r)
        r = e;
    e = apply_login();
    if (!r)
        r = e;
    changed("PasswordSet", "PasswordLogin");
    return r ? failed(err, "password", r) : sd_bus_reply_method_return(m, "");
}

static int m_remove_password(sd_bus_message *m, void *data, sd_bus_error *err)
{
    int r = sd_bus_message_read(m, ""), e;

    (void)data;
    if (r < 0)
        return r;
    r = allowed(m, "password removed", err);
    if (r < 0)
        return r;
    /* Login first: at no time is it on without a password that nobody was warned about */
    r = remove_at(state_dir, LOGIN);
    if (!r)
        r = apply_login();
    if (!r)
        r = remove_password();
    if (!r) {
        e = no_expiry();
        if (e)
            r = e;
    }
    changed("PasswordSet", "PasswordLogin");
    return r ? failed(err, "password", r) : sd_bus_reply_method_return(m, "");
}

static const char *account_of(const char *name)
{
    for (size_t i = 0; i < sizeof(accounts) / sizeof(*accounts); i++)
        if (!strcmp(name, accounts[i]) && is_there(name))
            return accounts[i];
    return NULL;
}

static int no_account(sd_bus_error *err)
{
    return sd_bus_error_set(err, NAME ".Error.NotFound", "no such account");
}

static int m_add(sd_bus_message *m, void *data, sd_bus_error *err)
{
    static const char *const errors[] = { NULL, "BadKey", "WeakKey", "PrivateKey" };
    const char *account, *line, *name;
    char what[200];
    enum key_result result;
    struct key key;
    struct list l;
    size_t own = 0;
    int r = sd_bus_message_read(m, "sss", &account, &line, &name);

    (void)data;
    if (r < 0)
        return r;
    account = account_of(account);
    if (!account)
        return no_account(err);
    result = key_parse(line, strlen(line), &key);
    if (result == KEY_OK && strlen(line) > KEY_INPUT_MAX)
        result = KEY_BAD;
    if (result != KEY_OK) {
        char code[64];

        r = allowed(m, "key refused", err);
        if (r < 0)
            return r;
        snprintf(code, sizeof(code), NAME ".Error.%s", errors[result]);
        return sd_bus_error_set(err, code, "not a public key that is taken");
    }
    if (*name)
        key_clean_name(name, strlen(name), key.name);
    snprintf(what, sizeof(what), "key %s (%s) added for %s", key.id, key.name, account);
    r = allowed(m, what, err);
    if (r < 0)
        return r;
    r = load(account, &l);
    if (r)
        return failed(err, "keys", r);
    for (size_t i = 0; i < l.count; i++)
        own += !l.entries[i].fixed;
    if (find(&l, key.id)) {
        free_list(&l);
        return sd_bus_error_set(err, NAME ".Error.Exists", "there already");
    }
    if (own >= KEYS_MAX) {
        free_list(&l);
        return sd_bus_error_set(err, NAME ".Error.Full", "too many keys");
    }
    r = append(&l, &key, false);
    if (!r)
        r = store(account, &l);
    free_list(&l);
    changed("Keys", NULL);
    return r ? failed(err, "keys", r) : sd_bus_reply_method_return(m, "s", key.id);
}

static int m_remove(sd_bus_message *m, void *data, sd_bus_error *err)
{
    const char *account, *id;
    char what[200];
    struct list l;
    struct entry *e;
    int r = sd_bus_message_read(m, "ss", &account, &id);

    (void)data;
    if (r < 0)
        return r;
    account = account_of(account);
    if (!account)
        return no_account(err);
    r = load(account, &l);
    if (r)
        return failed(err, "keys", r);
    e = find(&l, id);
    if (!e || e->fixed) {
        bool fixed = e;

        free_list(&l);
        return fixed ? sd_bus_error_set(err, NAME ".Error.Fixed", "a key of the service")
                     : sd_bus_error_set(err, NAME ".Error.NotFound", "no such key");
    }
    snprintf(what, sizeof(what), "key %s (%s) removed for %s", e->key.id, e->key.name, account);
    r = allowed(m, what, err);
    if (r < 0) {
        free_list(&l);
        return r;
    }
    *e = l.entries[--l.count];
    r = store(account, &l);
    free_list(&l);
    changed("Keys", NULL);
    return r ? failed(err, "keys", r) : sd_bus_reply_method_return(m, "");
}

static int p_bool(sd_bus *b, const char *path, const char *iface, const char *prop, sd_bus_message *reply, void *data,
                  sd_bus_error *err)
{
    int r = may_read(b, err);
    bool on;

    (void)path, (void)iface, (void)data;
    if (r < 0)
        return r;
    if (!strcmp(prop, "Enabled"))
        on = !exists_at(state_dir, OFF) || exists_at(run_dir, RESCUED);
    else if (!strcmp(prop, "PasswordLogin"))
        on = exists_at(sshd_dir, RUN_LOGIN);
    else
        on = password_empty() == 0;
    return sd_bus_message_append(reply, "b", on);
}

static int p_sessions(sd_bus *b, const char *path, const char *iface, const char *prop, sd_bus_message *reply, void *data,
                      sd_bus_error *err)
{
    int n = may_read(b, err);

    (void)path, (void)iface, (void)prop, (void)data;
    if (n >= 0)
        n = sessions(false);
    return n < 0 ? n : sd_bus_message_append(reply, "u", (unsigned)n);
}

static int p_host_key(sd_bus *b, const char *path, const char *iface, const char *prop, sd_bus_message *reply, void *data,
                      sd_bus_error *err)
{
    char *text;
    struct key k;
    bool found;
    int r = may_read(b, err);

    (void)path, (void)iface, (void)prop, (void)data;
    if (r < 0)
        return r;
    text = read_at(AT_FDCWD, HOST_KEY, FILE_MAX, NULL);
    found = text && key_find(text, strcspn(text, "\n"), &k);
    free(text);
    return sd_bus_message_append(reply, "s", found ? k.id : "");
}

static int p_accounts(sd_bus *b, const char *path, const char *iface, const char *prop, sd_bus_message *reply, void *data,
                      sd_bus_error *err)
{
    int r = may_read(b, err);

    (void)path, (void)iface, (void)prop, (void)data;
    if (r >= 0)
        r = sd_bus_message_open_container(reply, 'a', "s");
    for (size_t a = 0; a < sizeof(accounts) / sizeof(*accounts) && r >= 0; a++)
        if (is_there(accounts[a]))
            r = sd_bus_message_append(reply, "s", accounts[a]);
    return r < 0 ? r : sd_bus_message_close_container(reply);
}

/* account, id, type with the bits, name, of the service */
static int p_keys(sd_bus *b, const char *path, const char *iface, const char *prop, sd_bus_message *reply, void *data,
                  sd_bus_error *err)
{
    int r = may_read(b, err);

    (void)path, (void)iface, (void)prop, (void)data;
    if (r >= 0)
        r = sd_bus_message_open_container(reply, 'a', "(ssssb)");
    for (size_t a = 0; a < sizeof(accounts) / sizeof(*accounts) && r >= 0; a++) {
        struct list l;

        if (!is_there(accounts[a]) || load(accounts[a], &l))
            continue;
        for (size_t i = 0; i < l.count && r >= 0; i++) {
            const struct key *k = &l.entries[i].key;
            char type[80];

            snprintf(type, sizeof(type), "%s %u", k->type, k->bits);
            r = sd_bus_message_append(reply, "(ssssb)", accounts[a], k->id, type, k->name, l.entries[i].fixed);
        }
        free_list(&l);
    }
    return r < 0 ? r : sd_bus_message_close_container(reply);
}

/* Everybody on the bus gets the signal of a change, so it has no values */
static const sd_bus_vtable vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_PROPERTY("Enabled", "b", p_bool, 0, SD_BUS_VTABLE_PROPERTY_EMITS_INVALIDATION),
    SD_BUS_PROPERTY("PasswordLogin", "b", p_bool, 0, SD_BUS_VTABLE_PROPERTY_EMITS_INVALIDATION),
    SD_BUS_PROPERTY("PasswordSet", "b", p_bool, 0, SD_BUS_VTABLE_PROPERTY_EMITS_INVALIDATION),
    SD_BUS_PROPERTY("Sessions", "u", p_sessions, 0, SD_BUS_VTABLE_PROPERTY_EMITS_INVALIDATION),
    SD_BUS_PROPERTY("HostKey", "s", p_host_key, 0, 0),
    SD_BUS_PROPERTY("Accounts", "as", p_accounts, 0, 0),
    SD_BUS_PROPERTY("Keys", "a(ssssb)", p_keys, 0, SD_BUS_VTABLE_PROPERTY_EMITS_INVALIDATION),
    SD_BUS_METHOD("SetEnabled", "b", "", m_enabled, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("SetPasswordLogin", "b", "", m_login, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("SetPassword", "s", "", m_set_password, SD_BUS_VTABLE_UNPRIVILEGED | SD_BUS_VTABLE_SENSITIVE),
    SD_BUS_METHOD("RemovePassword", "", "", m_remove_password, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("AddKey", "sss", "s", m_add, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("RemoveKey", "ss", "", m_remove, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END,
};

/* Goes on after an error: one thing that does not work shall not take the others with it */
static int apply(void)
{
    int failures = 0, r;

    int service = open_service();

    if (state_dir < 0 || run_dir < 0 || keys_dir < 0 || sshd_dir < 0)
        failures++;
    if (service >= 0 && exists_at(service, RESCUE)) {
        fprintf(stderr, "SSH on: " RESCUE "\n");
        if (!remove_at(state_dir, OFF) || !write_at(run_dir, RESCUED, "", 0, 0600))
            remove_at(service, RESCUE);
        else
            failures++;
    }
    if (service >= 0)
        close(service);
    for (size_t a = 0; a < sizeof(accounts) / sizeof(*accounts); a++)
        if ((r = is_there(accounts[a]) ? publish(accounts[a]) : remove_at(keys_dir, accounts[a]))) {
            fprintf(stderr, "keys of %s: %s\n", accounts[a], strerror(-r));
            failures++;
        }
    if ((r = apply_login())) {
        fprintf(stderr, "password login: %s\n", strerror(-r));
        failures++;
    }
    if (exists_at(state_dir, OFF))
        fprintf(stderr, "SSH is switched off\n");
    return failures ? 1 : 0;
}

static uint64_t now_ms(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
}

static int serve(int lock)
{
    bool leaving = false;
    uint64_t last = now_ms();
    int r = sd_bus_open_system(&bus);

    if (r >= 0)
        r = sd_bus_add_object_vtable(bus, NULL, PATH, NAME, vtable, NULL);
    if (r >= 0)
        r = sd_bus_request_name(bus, NAME, 0);
    if (r >= 0)
        sd_notify(0, "READY=1");
    while (r >= 0) {
        flock(lock, LOCK_EX);
        r = sd_bus_process(bus, NULL);
        flock(lock, LOCK_UN);
        if (r > 0) {
            last = now_ms();
            continue;
        }
        if (r < 0 || leaving)
            break;
        if (now_ms() - last >= IDLE_MS) {
            /* What comes after the name is gone starts the next one; what came before it is still answered.
             * Type=notify: with Type=dbus the name's end would be the program's. */
            sd_notify(0, "STOPPING=1");
            r = sd_bus_release_name(bus, NAME);
            leaving = true;
            continue;
        }
        r = sd_bus_wait(bus, 1000000);
        if (r == -EINTR)
            r = 0;
    }
    if (r < 0)
        fprintf(stderr, "system bus: %s\n", strerror(-r));
    sd_bus_flush_close_unref(bus);
    return r < 0 ? 1 : 0;
}

int main(int argc, char **argv)
{
    int lock;

    prctl(PR_SET_DUMPABLE, 0);
    signal(SIGPIPE, SIG_IGN);
    umask(077);
    setvbuf(stderr, NULL, _IOLBF, 0);
    if (argc > 2 || (argc == 2 && strcmp(argv[1], "apply"))) {
        fprintf(stderr, "usage: fresh-ssh [apply]\n");
        return 2;
    }
    open_dirs();
    /* One of them at a time: apply of a package script and a call of the service */
    lock = openat(sshd_dir, "lock", O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (lock < 0 || flock(lock, LOCK_EX))
        perror("lock");
    if (argc == 2)
        return apply();
    if (apply_login())
        fprintf(stderr, "password login could not be brought up to date\n");
    return serve(lock);
}
