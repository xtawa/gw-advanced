#!/system/bin/sh
# GW-Advanced udhcpc hook script for SM-L705F recovery.
# Leaves stock /system/bin/udhcp_script.mf untouched (preserving wirelessd).
# Configures IPv4 address, default gateway, and DNS (/tmp/resolv.conf).

[ -z "$1" ] && echo "gw_udhcp: missing action" >&2 && exit 1

LOG="/tmp/gw_udhcpc.log"
RESOLV="/tmp/resolv.conf"

BRD_ADDR="+"
NET_ADDR="$ip/24"
[ -n "$subnet" ] && NET_ADDR="$ip/$subnet"
[ -n "$broadcast" ] && BRD_ADDR="$broadcast"

case "$1" in
    deconfig)
        /system/bin/ip addr flush dev "$interface" 2>/dev/null
        ;;
    renew|bound)
        /system/bin/ip addr flush dev "$interface" 2>/dev/null
        /system/bin/ip addr add "$NET_ADDR" brd "$BRD_ADDR" dev "$interface"
        if [ -n "$router" ]; then
            /system/bin/ip route del default dev "$interface" 2>/dev/null
            for r in $router; do
                /system/bin/ip route add default via "$r" dev "$interface" 2>/dev/null && break
            done
        fi
        if [ -n "$dns" ]; then
            : > "${RESOLV}.new"
            for d in $dns; do
                echo "nameserver $d" >> "${RESOLV}.new"
            done
            mv "${RESOLV}.new" "$RESOLV"
        fi
        echo "gw_udhcp: $1 iface=$interface ip=$NET_ADDR gw=${router:-none} dns=${dns:-none}" >> "$LOG"
        ;;
esac

exit 0
