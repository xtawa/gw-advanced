#!/system/bin/sh
# GW-Advanced SM-L705F Wi-Fi + Authenticated ADB Recovery Supervisor
#
# Preserves stock Samsung Wireless Download (wirelessd / NetOdin) and stock
# Samsung Recovery. Supports both STA mode (/cache/gw-recovery/wpa.conf) and
# persistent WPA2-PSK fallback AP (GWULTRA-REC-XXXX).
#
# Testability: Paths and commands can be overridden via GW_* environment
# variables for offline host/mock testing without modifying script logic.

GW_TMP="${GW_TMP:-/tmp/gw-recovery}"
GW_LOG="${GW_LOG:-/tmp/gw_wifiadb.log}"
GW_NET_STATE="${GW_NET_STATE:-/tmp/gw_net.state}"
GW_BOOT_DELAY="${GW_BOOT_DELAY:-6}"
GW_CACHE_DEV="${GW_CACHE_DEV:-/dev/block/by-name/cache}"
GW_MISC_DEV="${GW_MISC_DEV:-/dev/block/by-name/misc}"
GW_PROC_CMDLINE="${GW_PROC_CMDLINE:-/proc/cmdline}"
GW_SYS_NET="${GW_SYS_NET:-/sys/class/net}"
GW_ADB_PORT="${GW_ADB_PORT:-5555}"
GW_ONCE="${GW_ONCE:-0}"

mkdir -p "$GW_TMP" /tmp/wpa /tmp/hostapd /tmp/gw-cache 2>/dev/null
exec >>"$GW_LOG" 2>&1
echo "gw_wifiadb: start $(date 2>/dev/null || echo boot)"

# Atomic key=value state file read by gw_ui
write_net_state() {
    cat <<EOF > "${GW_NET_STATE}.new"
STATE=$NET_STATE
MODE=$NET_MODE
IFACE=$NET_IFACE
SSID=$NET_SSID
IP=$NET_IP
RSSI=$NET_RSSI
AP_PASS=$NET_AP_PASS
ADB_STATE=$ADB_STATE
ADB_PORT=$GW_ADB_PORT
ADB_AUTH=$ADB_AUTH
ADB_CLIENTS=$ADB_CLIENTS
NOTE=$NET_NOTE
EOF
    mv "${GW_NET_STATE}.new" "$GW_NET_STATE"
    echo "gw_wifiadb: state=$NET_STATE mode=$NET_MODE iface=$NET_IFACE ip=$NET_IP adb=$ADB_STATE($ADB_AUTH) note=$NET_NOTE"
}

NET_STATE="INIT"
NET_MODE="NONE"
NET_IFACE="wlan0"
NET_SSID=""
NET_IP=""
NET_RSSI=""
NET_AP_PASS=""
ADB_STATE="STOPPED"
ADB_AUTH="KEY_REQUIRED"
ADB_CLIENTS="0"
NET_NOTE="Initializing..."

# ---------- Guard 1: Preserve Stock Wireless Download (NetOdin / Brokkr) ----------
check_wireless_download() {
    wd_prop="$(getprop ro.boot.wirelessd 2>/dev/null)"
    if [ -n "$wd_prop" ] && [ "$wd_prop" != "0" ]; then
        echo "gw_wifiadb: ro.boot.wirelessd=$wd_prop detected; yielding to Wireless Download"
        return 0
    fi
    if pidof wirelessd >/dev/null 2>&1; then
        echo "gw_wifiadb: wirelessd process running; yielding to Wireless Download"
        return 0
    fi
    if [ -r "$GW_MISC_DEV" ]; then
        if head -c 128 "$GW_MISC_DEV" 2>/dev/null | grep -qiE 'wireless|download'; then
            echo "gw_wifiadb: misc BCB requests wireless/download; yielding"
            return 0
        fi
    fi
    if [ -r "$GW_PROC_CMDLINE" ]; then
        if grep -qiE 'androidboot\.wirelessd=[12]|bootmode=download' "$GW_PROC_CMDLINE" 2>/dev/null; then
            echo "gw_wifiadb: cmdline requests wireless download; yielding"
            return 0
        fi
    fi
    return 1
}

# Give stock recovery time to evaluate BCB / ro.boot.wirelessd and spawn wirelessd.
if [ "$GW_BOOT_DELAY" -gt 0 ] 2>/dev/null; then
    sleep "$GW_BOOT_DELAY"
fi

if check_wireless_download; then
    NET_STATE="WIRELESS_DOWNLOAD"
    NET_NOTE="Yielded to stock wirelessd"
    write_net_state
    exit 0
fi

# ---------- Switch from Stock Recovery UI to GW-Advanced Services ----------
NET_STATE="STARTING"
NET_NOTE="Starting power monitor & UI"
write_net_state

setprop ctl.stop recovery 2>/dev/null
sleep 1
setprop ctl.start gw_powerd 2>/dev/null
setprop ctl.start gw_ui 2>/dev/null

# ---------- Stage Optional Configs & Authorized ADB Keys from /cache ----------
HAS_WPA_CONF=0
HAS_HOSTAPD_OVERRIDE=0
HAS_ADB_KEYS=0
ALLOW_AP_UNAUTH=0

if mount -t ext4 -o ro "$GW_CACHE_DEV" /tmp/gw-cache 2>/dev/null; then
    for f in wpa.conf hostapd.conf adb_keys allow_ap_only_unauth; do
        if [ -f "/tmp/gw-cache/gw-recovery/$f" ]; then
            cp "/tmp/gw-cache/gw-recovery/$f" "$GW_TMP/$f" 2>/dev/null
        fi
    done
    # Backward compatibility with GW4 path /cache/wifi-adb/
    if [ ! -f "$GW_TMP/wpa.conf" ] && [ -f /tmp/gw-cache/wifi-adb/wpa.conf ]; then
        cp /tmp/gw-cache/wifi-adb/wpa.conf "$GW_TMP/wpa.conf" 2>/dev/null
    fi
    umount /tmp/gw-cache 2>/dev/null
fi

# Also honor build-time provisioned ADB keys in /vendor/etc/gw-recovery/adb_keys
if [ ! -s "$GW_TMP/adb_keys" ] && [ -s /vendor/etc/gw-recovery/adb_keys ]; then
    cp /vendor/etc/gw-recovery/adb_keys "$GW_TMP/adb_keys" 2>/dev/null
fi

if [ -s "$GW_TMP/adb_keys" ]; then
    HAS_ADB_KEYS=1
    mkdir -p /data/misc/adb 2>/dev/null
    cp "$GW_TMP/adb_keys" /data/misc/adb/adb_keys 2>/dev/null
    chmod 0640 /data/misc/adb/adb_keys 2>/dev/null
    # Ensure /adb_keys symlink target or direct file resolves
    mkdir -p /product/etc/security 2>/dev/null
    cp "$GW_TMP/adb_keys" /product/etc/security/adb_keys 2>/dev/null
    chmod 0644 /product/etc/security/adb_keys 2>/dev/null
fi
[ -f "$GW_TMP/wpa.conf" ] && HAS_WPA_CONF=1
[ -f "$GW_TMP/hostapd.conf" ] && HAS_HOSTAPD_OVERRIDE=1
[ -f "$GW_TMP/allow_ap_only_unauth" ] && ALLOW_AP_UNAUTH=1

# ---------- Ensure SCSC Wi-Fi Modules Loaded (rfkill -> cfg80211 -> scsc_wlan) ----------
ensure_wifi_modules() {
    if [ ! -d "$GW_SYS_NET/wlan0" ]; then
        if ! lsmod 2>/dev/null | grep -q '^scsc_wlan'; then
            echo "gw_wifiadb: scsc_wlan not present in lsmod; attempting stock module load order"
            [ -f /system/lib/modules/rfkill.ko ] && insmod /system/lib/modules/rfkill.ko 2>/dev/null
            [ -f /lib/modules/cfg80211.ko ] && insmod /lib/modules/cfg80211.ko 2>/dev/null
            [ -f /lib/modules/scsc_wlan.ko ] && insmod /lib/modules/scsc_wlan.ko 2>/dev/null
        fi
    fi
}

ensure_wifi_modules

i=0
while [ ! -d "$GW_SYS_NET/wlan0" ] && [ $i -lt 30 ]; do
    sleep 1
    i=$((i + 1))
done

if [ ! -d "$GW_SYS_NET/wlan0" ]; then
    NET_STATE="ERROR"
    NET_NOTE="No wlan0 (scsc_wlan failed)"
    write_net_state
    [ "$GW_ONCE" = "1" ] && exit 1
    while :; do sleep 10; done
fi

ip link set wlan0 up 2>/dev/null

# ---------- Random Safe Passphrase Helper (no look-alike 0/o/1/l/i) ----------
rand_chars() {
    od -An -tu1 -N"$1" /dev/urandom | tr -s ' ' '\n' | sed '/^$/d' | while read -r b; do
        printf '%s' "$(echo abcdefghjkmnpqrstuvwxyz23456789 | cut -c$((b % 31 + 1)))"
    done
}

ap_identity() {
    AP_ID=""
    AP_PASS=""
    if mount -t ext4 "$GW_CACHE_DEV" /tmp/gw-cache 2>/dev/null; then
        mkdir -p /tmp/gw-cache/gw-recovery && chmod 700 /tmp/gw-cache/gw-recovery
        if [ ! -s /tmp/gw-cache/gw-recovery/ap-id ] || [ ! -s /tmp/gw-cache/gw-recovery/ap-pass ]; then
            (
                umask 077
                od -An -tx1 -N2 /dev/urandom | tr -d ' \n' | tr a-f A-F > /tmp/gw-cache/gw-recovery/ap-id
                echo "$(rand_chars 5)-$(rand_chars 5)" > /tmp/gw-cache/gw-recovery/ap-pass
            )
            echo "gw_wifiadb: persisted new AP identity to /cache/gw-recovery"
        fi
        AP_ID="$(cat /tmp/gw-cache/gw-recovery/ap-id 2>/dev/null)"
        AP_PASS="$(cat /tmp/gw-cache/gw-recovery/ap-pass 2>/dev/null)"
        sync
        umount /tmp/gw-cache 2>/dev/null
    fi
    if [ -z "$AP_ID" ] || [ -z "$AP_PASS" ]; then
        AP_ID="$(od -An -tx1 -N2 /dev/urandom | tr -d ' \n' | tr a-f A-F)"
        AP_PASS="$(rand_chars 5)-$(rand_chars 5)"
        echo "gw_wifiadb: ephemeral AP identity (cache unavailable)"
    fi
}

# ---------- ADB Start with Security Posture Enforcement ----------
start_adb() {
    mode="$1"
    # Never expose unauthenticated ADB on a joined LAN (STA mode).
    if [ "$HAS_ADB_KEYS" = "1" ]; then
        ADB_AUTH="KEY_AUTH"
        setprop service.adb.tcp.port "$GW_ADB_PORT" 2>/dev/null
        setprop ctl.restart adbd 2>/dev/null
        ADB_STATE="READY"
    elif [ "$mode" = "AP" ] && [ "$ALLOW_AP_UNAUTH" = "1" ]; then
        ADB_AUTH="AP_WPA2_OPTIN"
        setprop service.adb.tcp.port "$GW_ADB_PORT" 2>/dev/null
        setprop ctl.restart adbd 2>/dev/null
        ADB_STATE="READY"
    else
        # Keep adbd requiring RSA key verification; inform user to provision adb_keys
        ADB_AUTH="KEY_REQUIRED"
        setprop service.adb.tcp.port "$GW_ADB_PORT" 2>/dev/null
        setprop ctl.restart adbd 2>/dev/null
        ADB_STATE="AUTH_WAIT"
    fi
}

get_ipv4() {
    ip -4 addr show "$1" 2>/dev/null | sed -n 's/.*inet \([0-9.]*\)\/.*/\1/p' | head -n 1
}

count_adb_clients() {
    # Port 5555 = 0x15B3, state 01 = ESTABLISHED
    if [ -r /proc/net/tcp ]; then
        awk 'NR>1 && $2 ~ /:15B3$/ && $4 == "01" { c++ } END { print c+0 }' /proc/net/tcp 2>/dev/null
    else
        echo 0
    fi
}

start_sta() {
    NET_MODE="STA"
    NET_IFACE="wlan0"
    NET_SSID="$(sed -n 's/^[[:space:]]*ssid="\(.*\)"/\1/p' "$GW_TMP/wpa.conf" | head -n 1)"
    NET_AP_PASS=""
    NET_STATE="CONNECTING"
    NET_NOTE="Joining Wi-Fi..."
    write_net_state

    # Ensure ctrl_interface=/tmp/wpa exists in runtime wpa config
    if grep -q '^ctrl_interface=' "$GW_TMP/wpa.conf" 2>/dev/null; then
        cp "$GW_TMP/wpa.conf" "$GW_TMP/wpa.run.conf"
    else
        { echo "ctrl_interface=/tmp/wpa"; cat "$GW_TMP/wpa.conf"; } > "$GW_TMP/wpa.run.conf"
    fi
    chmod 600 "$GW_TMP/wpa.run.conf"

    mf_supplicant -B -i wlan0 -D nl80211 -c "$GW_TMP/wpa.run.conf" -P /tmp/wpa/pid 2>&1
    NET_NOTE="Waiting DHCP..."
    write_net_state

    UDHCP_SCRIPT="/system/bin/gw_udhcp.sh"
    [ -x "$UDHCP_SCRIPT" ] || UDHCP_SCRIPT="/system/bin/udhcp_script.mf"
    if dhcp -i wlan0 -s "$UDHCP_SCRIPT" -t 10 -T 3 -n -q -H gw-ultra-rec; then
        NET_IP="$(get_ipv4 wlan0)"
        if [ -n "$NET_IP" ]; then
            start_adb "STA"
            NET_STATE="CONNECTED"
            NET_NOTE="STA online"
            write_net_state
            return 0
        fi
    fi

    echo "gw_wifiadb: STA connection failed"
    [ -f /tmp/wpa/pid ] && kill "$(cat /tmp/wpa/pid)" 2>/dev/null
    rm -f /tmp/wpa/pid
    return 1
}

start_ap() {
    NET_MODE="AP"
    NET_STATE="STARTING_AP"
    NET_NOTE="Starting WPA2 AP..."
    write_net_state

    if [ "$HAS_HOSTAPD_OVERRIDE" = "1" ]; then
        AP_CONF="$GW_TMP/hostapd.conf"
        NET_IFACE="$(sed -n 's/^interface=//p' "$AP_CONF" | head -n 1)"
        [ -z "$NET_IFACE" ] && NET_IFACE="wlan0"
    else
        ap_identity
        AP_CONF="$GW_TMP/ap.conf"
        NET_IFACE="wlan0"
        (
            umask 077
            cat /vendor/etc/wifi/gw_ap.conf
            echo "ssid=GWULTRA-REC-$AP_ID"
            echo "wpa_passphrase=$AP_PASS"
        ) > "$AP_CONF"
    fi

    NET_SSID="$(sed -n 's/^ssid=//p' "$AP_CONF" | head -n 1)"
    NET_AP_PASS="$(sed -n 's/^wpa_passphrase=//p' "$AP_CONF" | head -n 1)"

    hostapd -B -P /tmp/hostapd/pid "$AP_CONF"
    rc=$?
    # Fallback for SCSC driver if CONFIG_SCSC_AP_INTERFACE_NAME="wlan1" is required
    if [ $rc -ne 0 ] && [ "$NET_IFACE" = "wlan0" ] && [ -d "$GW_SYS_NET/wlan1" ]; then
        echo "gw_wifiadb: hostapd failed on wlan0, retrying on wlan1"
        NET_IFACE="wlan1"
        sed -i 's/^interface=wlan0/interface=wlan1/' "$AP_CONF"
        ip link set wlan1 up 2>/dev/null
        hostapd -B -P /tmp/hostapd/pid "$AP_CONF"
        rc=$?
    fi

    if [ $rc -ne 0 ]; then
        NET_STATE="ERROR"
        NET_NOTE="hostapd failed (rc=$rc)"
        write_net_state
        return 1
    fi

    sleep 2
    ip addr flush dev "$NET_IFACE" 2>/dev/null
    ip addr add 192.168.49.1/24 brd 192.168.49.255 dev "$NET_IFACE"
    NET_IP="192.168.49.1"

    DHCPD_CONF="/vendor/etc/wifi/dhcpd.conf"
    if [ "$NET_IFACE" != "wlan0" ]; then
        sed "s/interface[[:space:]]*wlan0/interface\t$NET_IFACE/" "$DHCPD_CONF" > "$GW_TMP/dhcpd.conf"
        DHCPD_CONF="$GW_TMP/dhcpd.conf"
    fi
    dhcpd "$DHCPD_CONF" 2>&1

    start_adb "AP"
    NET_STATE="AP_ACTIVE"
    NET_NOTE="WPA2 AP ready"
    write_net_state
    return 0
}

# ---------- Initial Network Bring-up ----------
if [ "$HAS_WPA_CONF" = "1" ]; then
    if ! start_sta; then
        start_ap
    fi
else
    start_ap
fi

[ "$GW_ONCE" = "1" ] && exit 0

# ---------- Persistent Health & Auto-Reconnect Watchdog ----------
# Never exit: init kills the entire process group of a finished oneshot service.
STA_FAILS=0
while :; do
    if [ "$NET_MODE" = "STA" ]; then
        if [ -S "/tmp/wpa/$NET_IFACE" ]; then
            NET_RSSI="$(mf_cli -p /tmp/wpa -i "$NET_IFACE" signal_poll 2>/dev/null | sed -n 's/^RSSI=//p' | head -n 1)"
        else
            NET_RSSI=""
        fi
        CUR_IP="$(get_ipv4 "$NET_IFACE")"
        if [ -z "$CUR_IP" ]; then
            STA_FAILS=$((STA_FAILS + 1))
            NET_IP=""
            NET_STATE="RECONNECTING"
            NET_NOTE="Link lost (retry $STA_FAILS/3)"
            write_net_state
            if [ $STA_FAILS -ge 3 ]; then
                echo "gw_wifiadb: STA lost permanently; failing over to AP"
                [ -f /tmp/wpa/pid ] && kill "$(cat /tmp/wpa/pid)" 2>/dev/null
                start_ap
                STA_FAILS=0
            else
                start_sta && STA_FAILS=0
            fi
        else
            STA_FAILS=0
            NET_IP="$CUR_IP"
            NET_STATE="CONNECTED"
        fi
    fi

    # Monitor adbd liveness & active client count
    if ! pidof adbd >/dev/null 2>&1; then
        echo "gw_wifiadb: adbd not running, restarting"
        setprop ctl.restart adbd 2>/dev/null
    fi
    ADB_CLIENTS="$(count_adb_clients)"
    write_net_state
    sleep 5
done
