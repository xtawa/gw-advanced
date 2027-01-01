#!/system/bin/sh
#
# Copyright (C) 2026 GW-Advanced Project
# SPDX-License-Identifier: Apache-2.0
#
# TWRP UI control bridge for GW-Advanced Wi-Fi / Wi-Fi ADB / :8080 Web Flash Portal.
# Invoked by TWRP `gw_wifi` page buttons (<action function="cmd">) and init.recovery.gw_wifi.rc.
# Uses pure POSIX sh + toybox (ZERO awk dependency).
#

GW_TMP="${GW_TMP:-/tmp/gw-recovery}"
GW_WEB_STATE="${GW_WEB_STATE:-/tmp/gw_web.state}"
GW_FLASH_REQ="${GW_FLASH_REQ:-/tmp/gw_flash_req.state}"
GW_FLASH_ACK="${GW_FLASH_ACK:-/tmp/gw_flash_ack.state}"
GW_PORT="${GW_PORT:-8080}"
GW_ARM_TTL="${GW_ARM_TTL:-600}"

export TMPDIR="${TMPDIR:-/tmp}"
mkdir -p "$GW_TMP" 2>/dev/null || true

# Read monotonic seconds since boot to match gw_httpd.c mono_sec() (CLOCK_MONOTONIC)
mono_now() {
    if [ -r /proc/uptime ]; then
        IFS='. ' read -r up_sec _ < /proc/uptime
        case "$up_sec" in
            ''|*[!0-9]*) echo 1 ;;
            *) echo "$up_sec" ;;
        esac
    else
        echo 1
    fi
}

# Generate a uniform 6-digit decimal PIN from /dev/urandom without awk
gen_pin() {
    pin=""
    if [ -r /dev/urandom ]; then
        raw="$(od -An -N4 -tu4 /dev/urandom 2>/dev/null | tr -d ' \t\r\n')"
        case "$raw" in
            ''|*[!0-9]*) raw="" ;;
        esac
        if [ -n "$raw" ]; then
            num=$(( raw % 1000000 ))
            pin="$(printf '%06d' "$num")"
        fi
    fi
    if [ -z "$pin" ]; then
        num=$(( ($$ * 7919 + $(mono_now) * 104729) % 1000000 ))
        pin="$(printf '%06d' "$num")"
    fi
    echo "$pin"
}

read_kv() {
    file="$1"
    key="$2"
    def="$3"
    if [ ! -r "$file" ]; then
        echo "$def"
        return
    fi
    val="$(sed -n "s/^${key}=//p" "$file" 2>/dev/null | head -n 1 | tr -d '\r')"
    if [ -n "$val" ]; then
        echo "$val"
    else
        echo "$def"
    fi
}

write_web_state() {
    armed="$1"
    pin="$2"
    armed_at="$3"
    tmp="${GW_WEB_STATE}.new.$$"
    umask 077
    printf 'ARMED=%s\nPIN=%s\nPORT=%s\nARMED_AT=%s\nARM_TTL=%s\n' \
        "$armed" "$pin" "$GW_PORT" "$armed_at" "$GW_ARM_TTL" > "$tmp"
    mv "$tmp" "$GW_WEB_STATE"
}

wake_wifi() {
    # init ignores start on an already running service. A crashed oneshot
    # needs an explicit start before it can consume the button flag.
    case "$(getprop ro.boot.wirelessd 2>/dev/null)" in
        ""|0) ;;
        *) return 0 ;;
    esac
    if [ "$(getprop init.svc.gw_wifiadb 2>/dev/null)" = stopped ]; then
        setprop ctl.start gw_wifiadb
    fi
}

cmd="${1:-init_web}"

case "$cmd" in
    init_web)
        if [ ! -s "$GW_WEB_STATE" ]; then
            write_web_state 0 "$(gen_pin)" 0
        fi
        ;;
    arm_web)
        cur_pin="$(read_kv "$GW_WEB_STATE" PIN "")"
        [ -z "$cur_pin" ] && cur_pin="$(gen_pin)"
        write_web_state 1 "$cur_pin" "$(mono_now)"
        ;;
    disarm_web)
        cur_pin="$(read_kv "$GW_WEB_STATE" PIN "")"
        [ -z "$cur_pin" ] && cur_pin="$(gen_pin)"
        write_web_state 0 "$cur_pin" 0
        ;;
    rotate_pin)
        cur_armed="$(read_kv "$GW_WEB_STATE" ARMED 0)"
        cur_at="$(read_kv "$GW_WEB_STATE" ARMED_AT 0)"
        write_web_state "$cur_armed" "$(gen_pin)" "$cur_at"
        ;;
    reconnect_wifi)
        rm -f "$GW_TMP/force_ap.flag"
        : > "$GW_TMP/wifi_reload.flag"
        wake_wifi
        ;;
    toggle_ap)
        # Trigger immediate switch to WPA2-PSK AP fallback while keeping saved wpa.conf
        rm -f "$GW_TMP/wifi_reload.flag"
        : > "$GW_TMP/force_ap.flag"
        wake_wifi
        ;;
    approve_flash|deny_flash)
        req_id="$(read_kv "$GW_FLASH_REQ" ID "")"
        if [ -n "$req_id" ]; then
            dec="DENY"
            [ "$cmd" = "approve_flash" ] && dec="APPROVE"
            tmp="${GW_FLASH_ACK}.new.$$"
            umask 077
            printf 'ID=%s\nDECISION=%s\n' "$req_id" "$dec" > "$tmp"
            mv "$tmp" "$GW_FLASH_ACK"
        fi
        ;;
    *)
        echo "gw_twrp_ctl: unknown command: $cmd" >&2
        exit 2
        ;;
esac
