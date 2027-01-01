#!/system/bin/sh
# GW-Advanced SM-L705F Wi-Fi + Authenticated ADB Recovery Supervisor
#
# Preserves stock Samsung Wireless Download (wirelessd / NetOdin) and stock
# Samsung Recovery. Supports both STA mode (/cache/gw-recovery/wpa.conf) and
# persistent WPA2-PSK fallback AP (GWULTRA-REC-XXXX).
#
# Verified against SM-L705F stock recovery toybox toolset (NO awk dependency).

GW_TMP="${GW_TMP:-/tmp/gw-recovery}"
GW_LOG="${GW_LOG:-/tmp/gw_wifiadb.log}"
GW_NET_STATE="${GW_NET_STATE:-/tmp/gw_net.state}"
GW_BOOT_DELAY="${GW_BOOT_DELAY:-8}"
GW_CACHE_DEV="${GW_CACHE_DEV:-/dev/block/by-name/cache}"
GW_MISC_DEV="${GW_MISC_DEV:-/dev/block/by-name/misc}"
GW_PROC_CMDLINE="${GW_PROC_CMDLINE:-/proc/cmdline}"
GW_PROC_TCP="${GW_PROC_TCP:-/proc/net/tcp}"
GW_PROC_TCP6="${GW_PROC_TCP6:-${GW_PROC_TCP}6}"
ADB_LISTEN=""
GW_SYS_NET="${GW_SYS_NET:-/sys/class/net}"
GW_AP_CONF_BASE="${GW_AP_CONF_BASE:-/vendor/etc/wifi/gw_ap.conf}"
GW_DHCPD_CONF_BASE="${GW_DHCPD_CONF_BASE:-/vendor/etc/wifi/gw_dhcpd.conf}"
GW_ADB_KEYS_PROD="${GW_ADB_KEYS_PROD:-/product/etc/security/adb_keys}"
GW_ADB_KEYS_DATA="${GW_ADB_KEYS_DATA:-/data/misc/adb/adb_keys}"
GW_ADB_PORT="${GW_ADB_PORT:-5555}"
GW_ONCE="${GW_ONCE:-0}"

export TMPDIR="${TMPDIR:-/tmp}"
mkdir -p "$GW_TMP" /tmp/wpa /tmp/hostapd /tmp/gw-cache 2>/dev/null
umask 077
exec >>"$GW_LOG" 2>&1
echo "gw_wifiadb: start $(date 2>/dev/null || echo boot)"

# Atomic key=value state file read by gw_ui & TWRP (use printf, never heredoc: Android mksh heredocs require /data/local/tmp)
write_net_state() {
    printf 'STATE=%s\nMODE=%s\nIFACE=%s\nSSID=%s\nIP=%s\nRSSI=%s\nAP_PASS=%s\nADB_STATE=%s\nADB_PORT=%s\nADB_LISTEN=%s\nADB_AUTH=%s\nADB_CLIENTS=%s\nNOTE=%s\n' \
        "$NET_STATE" "$NET_MODE" "$NET_IFACE" "$NET_SSID" "$NET_IP" "$NET_RSSI" \
        "$NET_AP_PASS" "$ADB_STATE" "$GW_ADB_PORT" "$ADB_LISTEN" "$ADB_AUTH" "$ADB_CLIENTS" "$NET_NOTE" \
        > "${GW_NET_STATE}.new"
    mv "${GW_NET_STATE}.new" "$GW_NET_STATE"
    # Persist only bounded, non-secret state changes on an already mounted cache.
    # Do not mount or touch storage in NetOdin mode.
    stamp="$NET_STATE $NET_MODE $NET_NOTE"
    if [ "$NET_STATE" != WIRELESS_DOWNLOAD ] && [ "$stamp" != "$previous_stamp" ]; then
        previous_stamp="$stamp"
        if grep -q '[[:space:]]/cache[[:space:]]' /proc/mounts && [ ! -L /cache/gw-recovery ]; then
            (
                mkdir -p /cache/gw-recovery && cd /cache/gw-recovery || exit 1
                [ ! -L wifi.status ] && [ ! -L wifi.new ] || exit 1
                { tail -n 15 wifi.status 2>/dev/null; echo "$stamp"; } > wifi.new && mv wifi.new wifi.status
            )
        fi
    fi
    echo "gw_wifiadb: state=$NET_STATE mode=$NET_MODE iface=$NET_IFACE ip=$NET_IP adb=$ADB_STATE($ADB_AUTH) clients=$ADB_CLIENTS note=$NET_NOTE"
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
    # Read 1024 bytes of misc BCB and strip NUL bytes so binary data never fools grep
    if [ -r "$GW_MISC_DEV" ]; then
        if head -c 1024 "$GW_MISC_DEV" 2>/dev/null | tr -d '\0' | grep -qiE 'wireless|download'; then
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

# Give stock recovery time (8s) to evaluate BCB / ro.boot.wirelessd and spawn wirelessd.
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
if [ "${GW_TWRP_MODE:-0}" = "1" ] || [ -x /system/bin/recovery_twrp ]; then
    # TWRP owns the DRM display (/system/bin/recovery_twrp); NEVER stop recovery or start gw_ui!
    NET_STATE="STARTING"
    NET_NOTE="Starting Wi-Fi & Web Portal (TWRP)"
    write_net_state
    setprop ctl.start gw_httpd || echo "gw_wifiadb: WARN failed starting gw_httpd"
else
    NET_STATE="STARTING"
    NET_NOTE="Stopping stock UI, starting services"
    write_net_state

    if ! setprop ctl.stop recovery; then
        echo "gw_wifiadb: WARN setprop ctl.stop recovery returned $?"
    fi
    # Wait up to 3s for stock recovery to release DRM master cleanly
    w=0
    while pidof recovery >/dev/null 2>&1 && [ $w -lt 6 ]; do
        usleep 500000 2>/dev/null || sleep 1
        w=$((w + 1))
    done
    setprop ctl.start gw_ui || echo "gw_wifiadb: WARN failed starting gw_ui"
    setprop ctl.start gw_httpd || echo "gw_wifiadb: WARN failed starting gw_httpd"
fi

GW_CACHE_LOCK="${GW_CACHE_LOCK:-/tmp/gw_cache.lock}"
# ---------- Stage Optional Configs & Authorized ADB Keys ----------
HAS_WPA_CONF=0
HAS_HOSTAPD_OVERRIDE=0
HAS_ADB_KEYS=0

(
    exec 9>"$GW_CACHE_LOCK"
    if command -v flock >/dev/null 2>&1; then flock -xn 9 || exit 1; fi
    CACHE_SRC=""
    DID_MOUNT=0
    if grep -q '[[:space:]]/cache[[:space:]]' /proc/mounts 2>/dev/null && [ -d /cache ]; then
        CACHE_SRC="/cache"
    elif mount -t ext4 -o ro "$GW_CACHE_DEV" /tmp/gw-cache 2>/dev/null; then
        CACHE_SRC="/tmp/gw-cache"
        DID_MOUNT=1
    fi
    if [ -n "$CACHE_SRC" ]; then
        for f in wpa.conf hostapd.conf adb_keys; do
            if [ -f "$CACHE_SRC/gw-recovery/$f" ]; then
                cp "$CACHE_SRC/gw-recovery/$f" "$GW_TMP/$f" 2>/dev/null
            fi
        done
        # Backward compatibility with GW4 path /cache/wifi-adb/
        if [ ! -f "$GW_TMP/wpa.conf" ] && [ -f "$CACHE_SRC/wifi-adb/wpa.conf" ]; then
            cp "$CACHE_SRC/wifi-adb/wpa.conf" "$GW_TMP/wpa.conf" 2>/dev/null
        fi
        [ "$DID_MOUNT" = "1" ] && umount /tmp/gw-cache 2>/dev/null
    fi
)

# 1. Check build-time provisioned key already at /product/etc/security/adb_keys
if [ -s "$GW_ADB_KEYS_PROD" ]; then
    HAS_ADB_KEYS=1
    echo "gw_wifiadb: build-time ADB keys present at $GW_ADB_KEYS_PROD"
fi

# 2. If runtime /cache/gw-recovery/adb_keys was provided, stage to both adbd key paths
if [ -s "$GW_TMP/adb_keys" ]; then
    staged=0
    mkdir -p "$(dirname "$GW_ADB_KEYS_PROD")" 2>/dev/null
    if cp "$GW_TMP/adb_keys" "$GW_ADB_KEYS_PROD" && chmod 0644 "$GW_ADB_KEYS_PROD"; then
        staged=1
    else
        echo "gw_wifiadb: ERROR failed staging adb_keys to $GW_ADB_KEYS_PROD"
    fi
    mkdir -p "$(dirname "$GW_ADB_KEYS_DATA")" 2>/dev/null
    if cp "$GW_TMP/adb_keys" "$GW_ADB_KEYS_DATA" && chmod 0640 "$GW_ADB_KEYS_DATA"; then
        staged=1
    else
        echo "gw_wifiadb: WARN failed staging adb_keys to $GW_ADB_KEYS_DATA"
    fi
    if [ "$staged" = "1" ]; then
        HAS_ADB_KEYS=1
        echo "gw_wifiadb: staged runtime ADB keys from /cache"
    fi
fi

[ -f "$GW_TMP/wpa.conf" ] && HAS_WPA_CONF=1
[ -f "$GW_TMP/hostapd.conf" ] && HAS_HOSTAPD_OVERRIDE=1

# Stock init normally loads WLBT. Retry only missing dependencies after a race.
load_wifi_module() {
    [ -d "/sys/module/$1" ] && return 0
    for dir in /system/lib/modules /lib/modules; do
        if [ -f "$dir/$1.ko" ]; then
            insmod "$dir/$1.ko" 2>&1 || echo "gw_wifiadb: module failed: $1"
            return
        fi
    done
}

wait_for_wifi() {
    attempt=0
    while [ ! -d "$GW_SYS_NET/wlan0" ]; do
        if check_wireless_download; then
            NET_STATE=WIRELESS_DOWNLOAD
            NET_NOTE="NetOdin active"
            write_net_state
            exit 0
        fi
        NET_MODE=NONE
        NET_IP=""
        NET_STATE=DRIVER
        NET_NOTE="Loading WLAN"
        write_net_state
        load_wifi_module rfkill
        # Use the kernel's dependency graph when available. Some ramdisks
        # provide only insmod, so also honor their stock module load order.
        if [ -f /lib/modules/modules.dep ] && command -v modprobe >/dev/null 2>&1; then
            modprobe -d /lib/modules scsc_wlan 2>&1 || true
        fi
        for order in /lib/modules/modules.load.recovery /lib/modules/modules.load; do
            [ -r "$order" ] || continue
            while read -r entry rest; do
                name="${entry##*/}"
                case "$name" in
                    cfg80211|cfg80211.ko|scsc_*) load_wifi_module "${name%.ko}" ;;
                esac
            done < "$order"
            break
        done
        for name in cfg80211 scsc_platform_mif scsc_logring scsc_log_collection scsc_mx scsc_mmap scsc_wlan; do
            load_wifi_module "$name"
        done
        i=0
        while [ ! -d "$GW_SYS_NET/wlan0" ] && [ "$i" -lt 10 ]; do
            sleep 1
            i=$((i + 1))
        done
        [ -d "$GW_SYS_NET/wlan0" ] && break
        NET_STATE=ERROR
        NET_NOTE="No wlan0"
        write_net_state
        [ "$GW_ONCE" = 1 ] && return 1
        attempt=$((attempt + 1))
        delay=5
        [ "$attempt" -lt 3 ] || delay=60
        while [ "$delay" -gt 0 ] && [ ! -d "$GW_SYS_NET/wlan0" ]; do
            [ ! -f "$GW_TMP/wifi_reload.flag" ] && [ ! -f "$GW_TMP/force_ap.flag" ] || break
            sleep 1
            delay=$((delay - 1))
        done
        # Consume manual requests once, including while hardware is absent.
        if [ -f "$GW_TMP/force_ap.flag" ]; then
            HAS_WPA_CONF=0
            rm -f "$GW_TMP/force_ap.flag"
        elif [ -f "$GW_TMP/wifi_reload.flag" ]; then
            [ ! -f "$GW_TMP/wpa.conf" ] || HAS_WPA_CONF=1
            rm -f "$GW_TMP/wifi_reload.flag"
        fi
    done
    return 0
}

net_error() {
    NET_IP=""
    NET_STATE=ERROR
    NET_NOTE="$1"
    write_net_state
    return 1
}

pid_alive() {
    check_pid="$(cat "$1" 2>/dev/null)"
    case "$check_pid" in ''|0*|1|*[!0-9]*) return 1 ;; esac
    kill -0 "$check_pid" 2>/dev/null
}

kill_pidfile() {
    pf="$1"
    if [ -f "$pf" ]; then
        pid="$(cat "$pf" 2>/dev/null)"
        if pid_alive "$pf"; then
            kill "$pid" 2>/dev/null
            t=0
            while kill -0 "$pid" 2>/dev/null && [ $t -lt 4 ]; do
                usleep 500000 2>/dev/null || sleep 1
                t=$((t + 1))
            done
            kill -9 "$pid" 2>/dev/null
        fi
        rm -f "$pf"
    fi
}

stop_sta() {
    kill_pidfile /tmp/wpa/pid
    rm -f /tmp/wpa/wlan0
    ip addr flush dev wlan0 2>/dev/null
}

stop_ap() {
    kill_pidfile /tmp/hostapd/pid
    kill_pidfile /tmp/gw_dhcpd.pid
    rm -f "/tmp/hostapd/$NET_IFACE"
    ip addr flush dev "$NET_IFACE" 2>/dev/null
}

# ---------- Random Safe Passphrase Helper (no look-alike 0/o/1/l/i) ----------
rand_chars() {
    od -An -tu1 -N"$1" /dev/urandom | tr -s ' ' '\n' | sed '/^$/d' | while read -r b; do
        printf '%s' "$(echo abcdefghjkmnpqrstuvwxyz23456789 | cut -c$((b % 31 + 1)))"
    done
}

ap_identity() {
    AP_ID=""
    AP_PASS=""
    (
        exec 9>"$GW_CACHE_LOCK"
        if command -v flock >/dev/null 2>&1; then flock -xn 9 || exit 1; fi
        CACHE_DST=""
        DID_MOUNT=0
        if grep -E '[[:space:]]/cache[[:space:]].*([[:space:]]|,)rw(,|[[:space:]])' /proc/mounts >/dev/null 2>&1 && [ -d /cache ]; then
            CACHE_DST="/cache"
        elif mount -t ext4 "$GW_CACHE_DEV" /tmp/gw-cache 2>/dev/null; then
            CACHE_DST="/tmp/gw-cache"
            DID_MOUNT=1
        fi
        if [ -n "$CACHE_DST" ]; then
            mkdir -p "$CACHE_DST/gw-recovery" && chmod 700 "$CACHE_DST/gw-recovery"
            if [ ! -s "$CACHE_DST/gw-recovery/ap-id" ] || [ ! -s "$CACHE_DST/gw-recovery/ap-pass" ]; then
                (
                    umask 077
                    od -An -tx1 -N2 /dev/urandom | tr -d ' \n' | tr a-f A-F > "$CACHE_DST/gw-recovery/ap-id"
                    echo "$(rand_chars 5)-$(rand_chars 5)" > "$CACHE_DST/gw-recovery/ap-pass"
                )
                echo "gw_wifiadb: persisted new AP identity to $CACHE_DST/gw-recovery"
            fi
            cp "$CACHE_DST/gw-recovery/ap-id" "$GW_TMP/ap-id" 2>/dev/null
            cp "$CACHE_DST/gw-recovery/ap-pass" "$GW_TMP/ap-pass" 2>/dev/null
            sync
            [ "$DID_MOUNT" = "1" ] && umount /tmp/gw-cache 2>/dev/null
        fi
    )
    AP_ID="$(cat "$GW_TMP/ap-id" 2>/dev/null)"
    AP_PASS="$(cat "$GW_TMP/ap-pass" 2>/dev/null)"
    if [ -z "$AP_ID" ] || [ "${#AP_PASS}" -lt 8 ]; then
        AP_ID="$(od -An -tx1 -N2 /dev/urandom | tr -d ' \n' | tr a-f A-F)"
        AP_PASS="$(rand_chars 5)-$(rand_chars 5)"
        # Some recovery toolboxes lack od. Never pass a short PSK to hostapd.
        if [ "${#AP_PASS}" -lt 8 ] || [ -z "$AP_ID" ]; then
            AP_ID="$(cut -c1-4 /proc/sys/kernel/random/uuid)"
            AP_PASS="$(cut -c1-18 /proc/sys/kernel/random/uuid)"
        fi
        echo "gw_wifiadb: ephemeral AP identity"
    fi
}

# ---------- ADB Start with Interactive On-Watch RSA Authorization (v1.0) ----------
# ro.adb.secure=1 remains strictly enforced by stock adbd.
# gw_ui connects to /dev/socket/adbd and displays the native-style RSA MD5 prompt
# (DENY / ALLOW ONCE / ALWAYS ALLOW) for any host not yet in adb_keys, on both STA & AP.
start_adb() {
    mode="$1"
    ADB_LISTEN=""
    if ! setprop service.adb.tcp.port "$GW_ADB_PORT"; then
        echo "gw_wifiadb: ERROR setprop service.adb.tcp.port=$GW_ADB_PORT failed (check SELinux adbd_config_prop)"
        ADB_STATE="PORT_ERR"
        return 1
    fi
    if ! setprop ctl.restart adbd; then
        echo "gw_wifiadb: ERROR setprop ctl.restart adbd failed"
        ADB_STATE="START_ERR"
        return 1
    fi

    if [ -s "$GW_ADB_KEYS_PROD" ] || [ -s "$GW_ADB_KEYS_DATA" ]; then
        HAS_ADB_KEYS=1
    fi

    if [ "$HAS_ADB_KEYS" = "1" ]; then
        ADB_AUTH="KEY+PROMPT"
        ADB_STATE="READY"
    else
        ADB_AUTH="INTERACTIVE"
        ADB_STATE="PROMPT_READY"
    fi
    refresh_adb_endpoint
    echo "gw_wifiadb: adbd TCP $GW_ADB_PORT started on $mode (auth=$ADB_AUTH state=$ADB_STATE)"
    return 0
}

get_ipv4() {
    ip -4 addr show "$1" 2>/dev/null | sed -n 's/.*inet \([0-9.]*\)\/.*/\1/p' | head -n 1
}

# This recovery requests a classic TCP endpoint. A phone's mDNS discovery
# result can instead refer to the phone's own wireless debugging daemon.
refresh_adb_endpoint() {
    ADB_LISTEN=""
    ADB_CLIENTS=0
    case "$ADB_STATE" in STOPPED|PORT_ERR|START_ERR) return ;; esac
    case "$GW_ADB_PORT" in ''|0*|*[!0-9]*) return ;; esac
    [ "$GW_ADB_PORT" -le 65535 ] || return
    pidof adbd >/dev/null 2>&1 || return
    port_hex="$(printf '%04X' "$GW_ADB_PORT")"
    for table in "$GW_PROC_TCP" "$GW_PROC_TCP6"; do
        [ -r "$table" ] || continue
        while read -r idx local_addr remote_addr tcp_state rest; do
            [ "${local_addr##*:}" = "$port_hex" ] || continue
            case "$tcp_state" in
                0A)
                    case "${local_addr%:*}" in
                        00000000|00000000000000000000000000000000) ADB_LISTEN="$GW_ADB_PORT" ;;
                    esac ;;
                01) ADB_CLIENTS=$((ADB_CLIENTS + 1)) ;;
            esac
        done < "$table"
    done
}

start_sta() {
    stop_ap
    stop_sta
    NET_IP=""
    NET_MODE="STA"
    NET_IFACE="wlan0"
    NET_SSID="$(sed -n 's/^[[:space:]]*ssid="\(.*\)"/\1/p' "$GW_TMP/wpa.conf" | head -n 1)"
    NET_AP_PASS=""
    NET_STATE="CONNECTING"
    NET_NOTE="Joining Wi-Fi..."
    write_net_state

    ip link set wlan0 up || { net_error "STA link failed"; return 1; }
    # Ensure ctrl_interface=/tmp/wpa and ap_scan=1 exist in runtime copy
    {
        echo "ctrl_interface=/tmp/wpa"
        grep -q '^ap_scan=' "$GW_TMP/wpa.conf" 2>/dev/null || echo "ap_scan=1"
        grep -q '^eapol_version=' "$GW_TMP/wpa.conf" 2>/dev/null || echo "eapol_version=1"
        sed '/^[[:space:]]*ctrl_interface=/d' "$GW_TMP/wpa.conf"
    } > "$GW_TMP/wpa.run.conf"
    chmod 600 "$GW_TMP/wpa.run.conf"

    mf_supplicant -B -i wlan0 -D nl80211 -c "$GW_TMP/wpa.run.conf" -P /tmp/wpa/pid -f /tmp/wpa/mf_supplicant.log 2>&1 || { net_error "STA launch failed"; return 1; }
    NET_NOTE="Waiting Wi-Fi auth..."
    write_net_state

    # If live supplicant control socket appears, wait briefly for WPA association before DHCP
    w=0
    while [ $w -lt 10 ]; do
        if [ -S /tmp/wpa/wlan0 ]; then
            if mf_cli -p /tmp/wpa -i wlan0 status 2>/dev/null | grep -q '^wpa_state=COMPLETED'; then
                break
            fi
        fi
        sleep 1
        w=$((w + 1))
    done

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
    stop_sta
    return 1
}

try_ap_interface() {
    for link in up down; do
        ip link set "$NET_IFACE" "$link" 2>&1
        rm -f /tmp/hostapd/pid "/tmp/hostapd/$NET_IFACE"
        if hostapd -B -P /tmp/hostapd/pid "$AP_RUN" >/tmp/gw_hostapd.log 2>&1; then
            sleep 2
            if pid_alive /tmp/hostapd/pid && ip link set "$NET_IFACE" up; then
                return 0
            fi
        fi
        echo "gw_wifiadb: hostapd failed on $NET_IFACE ($link)"
        kill_pidfile /tmp/hostapd/pid
    done
    return 1
}

start_ap() {
    stop_sta
    stop_ap
    NET_IP=""
    NET_MODE="AP"
    NET_STATE="STARTING_AP"
    NET_NOTE="Starting AP"
    write_net_state

    AP_RUN="$GW_TMP/ap.run.conf"
    if [ "$HAS_HOSTAPD_OVERRIDE" = "1" ]; then
        cp "$GW_TMP/hostapd.conf" "$AP_RUN"
        chmod 600 "$AP_RUN"
        NET_IFACE="$(sed -n 's/^interface=//p' "$AP_RUN" | head -n 1)"
        [ -z "$NET_IFACE" ] && NET_IFACE="wlan0"
    else
        if [ -z "$AP_ID" ] || [ "${#AP_PASS}" -lt 8 ]; then
            ap_identity
        fi
        if [ -z "$AP_ID" ] || [ "${#AP_PASS}" -lt 8 ]; then
            net_error "AP identity failed"
            return 1
        fi
        NET_IFACE="wlan0"
        (
            umask 077
            cat "$GW_AP_CONF_BASE"
            echo "ssid=GWULTRA-REC-$AP_ID"
            echo "wpa_passphrase=$AP_PASS"
        ) > "$AP_RUN"
    fi

    NET_SSID="$(sed -n 's/^ssid=//p' "$AP_RUN" | head -n 1)"
    NET_AP_PASS="$(sed -n 's/^wpa_passphrase=//p' "$AP_RUN" | head -n 1)"

    if ! try_ap_interface; then
        if [ "$NET_IFACE" = wlan0 ] && [ -d "$GW_SYS_NET/wlan1" ]; then
            NET_IFACE=wlan1
            sed 's/^interface=wlan0/interface=wlan1/' "$AP_RUN" > "${AP_RUN}.tmp" && mv "${AP_RUN}.tmp" "$AP_RUN"
            try_ap_interface || { net_error "AP start failed"; return 1; }
        else
            net_error "AP start failed"
            return 1
        fi
    fi
    ip addr flush dev "$NET_IFACE" 2>/dev/null
    if ! ip addr add 192.168.49.1/24 brd 192.168.49.255 dev "$NET_IFACE" ||
       [ "$(get_ipv4 "$NET_IFACE")" != 192.168.49.1 ]; then
        stop_ap
        net_error "AP address failed"
        return 1
    fi

    DHCPD_RUN="$GW_TMP/dhcpd.run.conf"
    if [ -r "$GW_DHCPD_CONF_BASE" ]; then
        sed "s/^interface[[:space:]].*/interface $NET_IFACE/" "$GW_DHCPD_CONF_BASE" > "$DHCPD_RUN"
    else
        sed "s/^interface[[:space:]].*/interface $NET_IFACE/" /vendor/etc/wifi/dhcpd.conf > "$DHCPD_RUN"
    fi
    : > /tmp/gw_udhcpd.leases
    dhcpd -f -S "$DHCPD_RUN" >/tmp/gw_dhcpd.log 2>&1 &
    echo "$!" > /tmp/gw_dhcpd.pid

    sleep 1
    if ! pid_alive /tmp/gw_dhcpd.pid || ! pid_alive /tmp/hostapd/pid; then
        stop_ap
        net_error "AP daemon exited"
        return 1
    fi
    NET_IP="192.168.49.1"
    start_adb "AP"
    NET_STATE="AP_ACTIVE"
    NET_NOTE="WPA2 AP ready"
    write_net_state
    return 0
}

# ---------- Initial Network Bring-up ----------
bring_up() {
    wait_for_wifi || return 1
    if [ "$HAS_WPA_CONF" = 1 ] && start_sta; then
        return 0
    fi
    start_ap
}

bring_up
result=$?
[ "$GW_ONCE" = "1" ] && exit "$result"

# ---------- Persistent Health & Auto-Reconnect Watchdog ----------
# Never exit: init kills the entire process group of a finished oneshot service.
STA_FAILS=0
while :; do
    if check_wireless_download; then
        NET_STATE=WIRELESS_DOWNLOAD
        NET_IP=""
        NET_NOTE="NetOdin active"
        write_net_state
        exit 0
    fi
    if [ ! -d "$GW_SYS_NET/wlan0" ]; then
        stop_sta
        stop_ap
        bring_up
        continue
    fi
    # Manual switch to fallback AP mode (e.g., from TWRP Wi-Fi page)
    if [ -f "$GW_TMP/force_ap.flag" ]; then
        rm -f "$GW_TMP/force_ap.flag"
        echo "gw_wifiadb: force_ap.flag detected; switching to WPA2 AP mode"
        start_ap
        STA_FAILS=0
    fi

    # Hot Wi-Fi reconfiguration triggered by gw_httpd (/api/wifi/connect)
    if [ -f "$GW_TMP/wifi_reload.flag" ]; then
        rm -f "$GW_TMP/wifi_reload.flag"
        echo "gw_wifiadb: wifi_reload.flag detected; switching to updated wpa.conf"
        if [ -f "$GW_TMP/wpa.conf" ]; then
            HAS_WPA_CONF=1
            if ! start_sta; then
                echo "gw_wifiadb: updated STA failed; falling back to AP"
                start_ap
            fi
            STA_FAILS=0
        else
            start_ap
        fi
    fi

    if [ "$NET_STATE" = ERROR ]; then
        sleep 5
        [ ! -f "$GW_TMP/wifi_reload.flag" ] && [ ! -f "$GW_TMP/force_ap.flag" ] || continue
        start_ap
        continue
    fi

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
    elif [ "$NET_MODE" = "AP" ]; then
        # Monitor hostapd & dhcpd liveness in AP mode
        if ! pid_alive /tmp/hostapd/pid; then
            echo "gw_wifiadb: hostapd died, restarting AP"
            start_ap
        elif ! pid_alive /tmp/gw_dhcpd.pid || [ "$(get_ipv4 "$NET_IFACE")" != 192.168.49.1 ]; then
            net_error "AP link lost"
        fi
    fi

    # Refresh ADB state and hot-reload adbd if user added/removed keys via Web Portal
    CUR_ADB_SIG="$(sha256sum "$GW_ADB_KEYS_PROD" "$GW_ADB_KEYS_DATA" 2>/dev/null | tr '\n' '|')"
    if [ -n "${LAST_ADB_SIG+x}" ] && [ "$CUR_ADB_SIG" != "$LAST_ADB_SIG" ] && [ "$ADB_STATE" != "STOPPED" ]; then
        echo "gw_wifiadb: adb_keys changed; restarting adbd to load updated authorized keys"
        setprop ctl.restart adbd || echo "gw_wifiadb: WARN failed restarting adbd after key update"
    fi
    LAST_ADB_SIG="$CUR_ADB_SIG"

    if [ -s "$GW_ADB_KEYS_PROD" ] || [ -s "$GW_ADB_KEYS_DATA" ]; then
        HAS_ADB_KEYS=1
        if [ "$ADB_STATE" = "PROMPT_READY" ]; then
            ADB_AUTH="KEY+PROMPT"
            ADB_STATE="READY"
        fi
    else
        HAS_ADB_KEYS=0
        if [ "$ADB_STATE" = "READY" ]; then
            ADB_AUTH="INTERACTIVE"
            ADB_STATE="PROMPT_READY"
        fi
    fi

    # Monitor adbd liveness only when ADB is supposed to be running
    if [ "$ADB_STATE" != "STOPPED" ]; then
        if ! pidof adbd >/dev/null 2>&1; then
            echo "gw_wifiadb: adbd not running, restarting"
            setprop ctl.restart adbd || echo "gw_wifiadb: WARN failed restarting adbd"
        fi
    fi
    refresh_adb_endpoint
    write_net_state
    sleep 3
done
