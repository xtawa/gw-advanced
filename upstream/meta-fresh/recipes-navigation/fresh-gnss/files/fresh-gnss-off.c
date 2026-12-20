/*
 * Takes the power from the GNSS core when gpsd left it on: the kernel does not
 * when the last user of /dev/gnss_ipc is gone. GNSS_IOCTL_RESET puts the core
 * into reset and takes its power domain down until gpsd loads it again.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define DEVICE "/dev/gnss_ipc"
#define STATUS "/sys/bus/platform/drivers/gnss_interface/*/gnss_status"
#define GNSS_IOCTL_RESET _IO('K', 0) /* drivers/soc/samsung/gnssif/gnss_prj.h */

static int status(char *buf, size_t len)
{
    glob_t g;
    FILE *f = NULL;
    int r = -1;
    if (!glob(STATUS, 0, NULL, &g) && g.gl_pathc)
        f = fopen(g.gl_pathv[0], "re");
    if (f && fgets(buf, len, f)) {
        buf[strcspn(buf, "\n")] = 0;
        r = 0;
    }
    if (f)
        fclose(f);
    globfree(&g);
    return r;
}

static int off(const char *s)
{
    return !strcmp(s, "OFFLINE") || !strcmp(s, "HOLD_RESET");
}

int main(int argc, char **argv)
{
    char s[32] = "unknown";
    int show = argc > 1 && !strcmp(argv[1], "--status"), i, known;
    pid_t child;

    known = !status(s, sizeof(s));
    if (show) {
        puts(s);
        return !known;
    }
    if (access(DEVICE, F_OK)) {
        fprintf(stderr, "fresh-gnss-off: no %s\n", DEVICE);
        return 1;
    }
    if (known && off(s))
        return 0;
    /* in a child: the kernel never unlocks its mutex after a failed power-on,
     * and then the ioctl hangs where no signal reaches it */
    child = fork();
    if (!child) {
        int fd = open(DEVICE, O_RDWR | O_CLOEXEC);
        if (fd < 0 || ioctl(fd, GNSS_IOCTL_RESET, 0)) {
            perror("fresh-gnss-off: " DEVICE);
            _exit(1);
        }
        _exit(0);
    }
    for (i = 0; child > 0 && i < 50; i++) {
        int w;
        if (waitpid(child, &w, WNOHANG) == child) {
            if (!known)
                return !WIFEXITED(w) || WEXITSTATUS(w);
            known = !status(s, sizeof(s));
            if (known && off(s))
                return 0;
            break;
        }
        nanosleep(&(struct timespec){ .tv_nsec = 100000000 }, NULL);
    }
    fprintf(stderr, "fresh-gnss-off: the core stays %s; only a restart of the watch takes its power\n", s);
    return 1;
}
