/*
 * /system/bin/init of the DSU slot: Android's first-stage init starts it (with
 * "selinux_setup"). Undoes what that left behind that systemd cannot start
 * from, then executes systemd. Every step goes to the kernel log and to
 * /cache/asteroid/stage1.log; on failure the watch restarts, and as a DSU boot
 * is a one-shot that means One UI.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <errno.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#define CACHE_DEV "/dev/mmcblk0p33"
#define WIFI_MODULE "/data/overlay.d/sbin/kmod-ifxdhd.ko"

static int kmsg = -1, logfile = -1;

static void say(const char *fmt, ...)
{
    char line[256];
    int n = snprintf(line, sizeof(line), "fresh-stage1: ");
    va_list ap;
    va_start(ap, fmt);
    n += vsnprintf(line + n, sizeof(line) - n - 1, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof(line) - 2)
        n = sizeof(line) - 2;
    line[n++] = '\n';
    if (kmsg >= 0)
        (void)!write(kmsg, line, n);
    if (logfile >= 0) {
        (void)!write(logfile, line, n);
        fsync(logfile);
    }
}

#define STEP(what, expr) \
    ({ int r_ = (expr); say("%s: %s", what, r_ < 0 ? strerror(errno) : "ok"); r_; })

static int put(const char *file, const char *value)
{
    int fd = open(file, O_WRONLY), r = -1;
    if (fd >= 0) {
        r = write(fd, value, strlen(value)) < 0 ? -1 : 0;
        close(fd);
    }
    return r;
}

static int copy(const char *from, const char *to)
{
    static char buf[65536];
    int in = open(from, O_RDONLY), out, r = 0;
    ssize_t n;
    if (in < 0)
        return -1;
    out = open(to, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (out < 0) {
        close(in);
        return -1;
    }
    while ((n = read(in, buf, sizeof(buf))) > 0)
        if (write(out, buf, n) != n) {
            r = -1;
            break;
        }
    close(in);
    close(out);
    return n < 0 ? -1 : r;
}

/* first-stage init set the root device read-only (BLKROSET) */
static int root_writable(void)
{
    struct stat st;
    int fd, zero = 0, r;
    if (stat("/", &st) || mknod("/dev/.root", S_IFBLK | 0600, st.st_dev))
        return -1;
    fd = open("/dev/.root", O_RDONLY);
    if (fd < 0)
        return -1;
    r = ioctl(fd, BLKROSET, &zero);
    close(fd);
    unlink("/dev/.root");
    return r ? r : mount("none", "/", "", MS_REMOUNT | MS_NOATIME, NULL);
}

int main(void)
{
    static const char *const detach[] = {
        "/metadata", /* Android's keys: not for this system */
        "/data", "/mnt", "/debug_ramdisk", "/second_stage_resources", "/sys/fs/selinux",
    };
    int dev, cache = -1, fd;

    /* devtmpfs instead of first-stage init's tmpfs: udev needs it */
    umount2("/dev", MNT_DETACH);
    dev = mount("devtmpfs", "/dev", "devtmpfs", MS_NOSUID, "mode=0755");
    kmsg = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    say("devtmpfs: %s", dev ? strerror(errno) : "ok");

    /* decon_release() turns the panel off at every close of the framebuffer, and
     * Qt and mce open /dev/fb0: only the HWC2 module gets it, under Android's name */
    mkdir("/dev/graphics", 0755);
    STEP("hide fb0", rename("/dev/fb0", "/dev/graphics/fb0"));
    chmod("/dev/graphics/fb0", 0666);
    /* dsme arms every watchdog it finds, and this kernel panics when softdog's
     * runs out (softdog.soft_panic=1); systemd feeds the hardware one */
    STEP("hide softdog", unlink("/dev/watchdog1"));

    for (int i = 0; i < 10 && cache; i++) {
        cache = mount(CACHE_DEV, "/cache", "ext4", MS_NOSUID | MS_NODEV | MS_NOATIME, NULL);
        if (cache)
            sleep(1);
    }
    say("/cache: %s", cache ? strerror(errno) : "ok");
    if (!cache) {
        mkdir("/cache/asteroid", 0700);
        logfile = open("/cache/asteroid/stage1.log", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    }

    /* the Wi-Fi module of this very kernel, from the ramdisk's overlay.d, which
     * magiskinit keeps in a tmpfs on /data */
    STEP("mount /run", mount("tmpfs", "/run", "tmpfs", MS_NOSUID | MS_NODEV | MS_STRICTATIME, "mode=0755"));
    mkdir("/run/fresh", 0755);
    STEP("Wi-Fi module", copy(WIFI_MODULE, "/run/fresh/ifxdhd.ko"));

    for (unsigned i = 0; i < sizeof(detach) / sizeof(*detach); i++)
        if (umount2(detach[i], MNT_DETACH))
            say("umount %s: %s", detach[i], strerror(errno));
    STEP("remount /proc", mount("proc", "/proc", "proc", MS_REMOUNT | MS_NOSUID | MS_NODEV | MS_NOEXEC, "hidepid=0"));
    /* no ueventd to answer sysfs firmware requests */
    STEP("firmware fallback", put("/proc/sys/kernel/firmware_config/force_sysfs_fallback", "0") |
                                  put("/proc/sys/kernel/firmware_config/ignore_sysfs_fallback", "1"));
    STEP("root read-write", root_writable());

    /* the hardware watchdog (80 s) runs since power-on; systemd takes it over */
    fd = open("/dev/watchdog0", O_WRONLY | O_CLOEXEC);
    if (fd >= 0) {
        (void)!write(fd, "k", 1);
        close(fd);
    } else {
        say("watchdog: %s", strerror(errno));
    }

    fd = open("/dev/null", O_RDWR);
    for (int i = 0; i < 3 && fd >= 0; i++)
        dup2(fd, i);
    if (fd > 2)
        close(fd);

    say("starting systemd");
    execle("/usr/lib/systemd/systemd", "/sbin/init", (char *)NULL,
           (const char *const[]){ "PATH=/usr/sbin:/usr/bin:/sbin:/bin", "HOME=/", "TERM=linux", NULL });
    say("systemd: %s", strerror(errno));
    sync();
    sleep(2);
    reboot(RB_AUTOBOOT);
    for (;;)
        pause();
}
