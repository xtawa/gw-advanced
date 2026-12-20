// The Wi-Fi driver filters out the packets that would wake the watch (broadcast,
// multicast) only in its suspend mode, and Android turns that on with the display
// off. This does the same on mce's signal.
#include <errno.h>
#include <net/if.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <systemd/sd-bus.h>
#include <unistd.h>

struct priv_cmd { char *buf; int used_len; int total_len; };

static void suspend_mode(int on)
{
    char cmd[64];
    struct priv_cmd p = { cmd, 0, sizeof(cmd) };
    struct ifreq ifr;
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);

    if (s < 0)
        return;
    memset(cmd, 0, sizeof(cmd));
    snprintf(cmd, sizeof(cmd), "SETSUSPENDMODE %d", on);
    memset(&ifr, 0, sizeof(ifr));
    strcpy(ifr.ifr_name, "wlan0");
    ifr.ifr_data = (char *)&p;
    if (ioctl(s, SIOCDEVPRIVATE + 1, &ifr) < 0)
        perror(cmd);
    close(s);
}

static int display(sd_bus_message *m, void *data, sd_bus_error *error)
{
    const char *state;

    (void)data;
    (void)error;
    if (sd_bus_message_read(m, "s", &state) >= 0)
        suspend_mode(!strcmp(state, "off"));
    return 0;
}

int main(void)
{
    sd_bus *bus;
    int r = sd_bus_open_system(&bus);

    if (r < 0 || (r = sd_bus_match_signal(bus, NULL, NULL, "/com/nokia/mce/signal", "com.nokia.mce.signal",
                                          "display_status_ind", display, NULL)) < 0) {
        fprintf(stderr, "bus: %s\n", strerror(-r));
        return 1;
    }
    // the state the display is in already
    if (sd_bus_call_method_async(bus, NULL, "com.nokia.mce", "/com/nokia/mce/request", "com.nokia.mce.request",
                                 "get_display_status", display, NULL, NULL) < 0)
        fprintf(stderr, "no display state\n");
    while ((r = sd_bus_process(bus, NULL)) >= 0)
        if (r == 0 && (r = sd_bus_wait(bus, UINT64_MAX)) < 0 && r != -EINTR)
            break;
    fprintf(stderr, "bus: %s\n", strerror(-r));
    return 1;
}
