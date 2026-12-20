#!/bin/sh
# Per-boot setup from /cache/wifi-adb, the directory the other systems on this
# watch use too: SSH keys, the Wi-Fi driver, the known networks.
C=/cache/wifi-adb

# SSH: the allowed keys and the settings (fresh-ssh), and one host key for every
# image if there is one. A file ssh-on switches SSH on, for a watch whose settings
# cannot be reached.
[ -e $C/ssh-on ] && rescue=1
if ! /usr/libexec/fresh-ssh apply; then
    # The way in must not depend on it
    mkdir -p /run/fresh/ssh
    chmod 755 /run/fresh /run/fresh/ssh
    (umask 077; [ ! -s $C/authorized_keys ] || cat $C/authorized_keys >> /run/fresh/ssh/root)
    [ -z "$rescue" ] || touch /run/fresh/ssh-rescue
fi
[ -n "$rescue" ] && systemctl --no-block start sshd.socket
[ -s $C/ssh_host_ed25519_key ] && install -m 600 $C/ssh_host_ed25519_key /etc/ssh/ssh_host_ed25519_key &&
    ssh-keygen -y -f /etc/ssh/ssh_host_ed25519_key > /etc/ssh/ssh_host_ed25519_key.pub

# Wi-Fi: the module of the running kernel (from stage 1), a fixed address
# derived from the machine id instead of the driver's random one
if [ ! -d /sys/module/ifxdhd ]; then
    insmod /run/fresh/ifxdhd.ko
    i=0
    while [ ! -d /sys/class/net/wlan0 ] && [ $i -lt 20 ]; do sleep 1; i=$((i + 1)); done
fi
mac=02:$(sha256sum /etc/machine-id | sed 's/\(..\)\(..\)\(..\)\(..\)\(..\).*/\1:\2:\3:\4:\5/')
[ -e /sys/wifi/mac_addr ] && echo "$mac" > /sys/wifi/mac_addr

# connman: the networks of wpa.conf
if [ -s $C/wpa.conf ]; then
    mkdir -p /var/lib/connman
    umask 077
    awk '
        function value(s) { sub(/^[^=]*=/, "", s); sub(/^"/, "", s); sub(/"[ \t\r]*$/, "", s); return s }
        /^[ \t]*network=/ { ssid = ""; psk = ""; next }
        /^[ \t]*ssid=/ { ssid = value($0) }
        /^[ \t]*psk=/ { psk = value($0) }
        /^[ \t]*}/ && ssid != "" && !(ssid in seen) {
            seen[ssid] = 1
            printf "[service_wifi%d]\nType=wifi\nName=%s\nPassphrase=%s\nIPv6=off\n\n", n++, ssid, psk
        }' $C/wpa.conf > /var/lib/connman/fresh.config
fi
# Wi-Fi is off until somebody turns it on; from then on connman remembers
S=/var/lib/connman/settings
mkdir -p /var/lib/connman
grep -qs '^\[WiFi\]' $S || printf '\n[WiFi]\nEnable=true\nTethering=false\n' >> $S
exit 0
