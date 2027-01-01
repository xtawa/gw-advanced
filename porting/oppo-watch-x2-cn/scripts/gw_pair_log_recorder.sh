#!/system/bin/sh
# ==============================================================================
# OPPO Watch X3 (OWW261_11_A.318) / X2 (OWW251) on SM-L705F
# Built-in Automatic Full-Chain Pairing Log Recorder
#
# Automatically captures the entire Bluetooth / BLE / RFCOMM / OAF / OOBE /
# HeyAccessory / HeyDeviceCompanion / DCC / SELinux pairing pipeline from boot
# with generous multi-boot rotating storage so Android & iPhone pairing failures
# are never truncated.
#
# Usage:
#   sh /system/bin/gw_pair_log_recorder.sh --auto     # Boot auto-start daemon
#   sh /system/bin/gw_pair_log_recorder.sh start      # Start/ensure recording
#   sh /system/bin/gw_pair_log_recorder.sh pack       # Snapshot + pack .tar.gz
#   sh /system/bin/gw_pair_log_recorder.sh status     # Print active status
#   sh /system/bin/gw_pair_log_recorder.sh stop       # Stop recorder + pack
#   sh /system/bin/gw_pair_log_recorder.sh disable    # Disable future auto-start
#   sh /system/bin/gw_pair_log_recorder.sh enable     # Re-enable + start now
#   sh /sdcard/gw_pair_log_recorder.sh                # 1-tap: pack if running, else start
#
# Storage:
#   Active sessions : /data/local/tmp/gw_pair_logs/session_<ts>_<pid>/ (up to 512 MiB)
#                     (fallback: /cache/gw_pair_logs)
#   Auto OOBE mirror: /cache/gw_pair_logs/ + /cache/gw_pair_logs_latest.tar.gz
#                     (survives reboot back to TWRP or stock One UI Watch with ZERO taps!)
#   Packed archives : /sdcard/Download/gw_pair_logs_<ts>.tar.gz
#                     + /sdcard/Download/gw_pair_logs_latest.tar.gz
# ==============================================================================

set +e
export PATH=/system/bin:/vendor/bin:/data/adb/ksu/bin:/data/adb/ap/bin:/data/adb/magisk

# Auto-elevate interactive commands via su when launched from non-root shell / MT Manager
if [ "${1:-}" != "--auto" ] && [ "${1:-}" != "--daemon" ] && [ "$(id -u 2>/dev/null || echo 0)" -ne 0 ]; then
    if command -v su >/dev/null 2>&1; then
        SELF_ABS="$(CDPATH= cd -- "$(dirname -- "$0")" 2>/dev/null && pwd)/$(basename -- "$0")"
        if [ -f "$SELF_ABS" ]; then
            exec su -c "/system/bin/sh '$SELF_ABS' ${1:-}"
        fi
    fi
fi

DISABLE_FLAG="/data/local/tmp/.gw_pair_log_disable"
CACHE_DISABLE_FLAG="/cache/.gw_pair_log_disable"
STATE_DIR="/dev/.gw_pair_log_state"
PID_FILE="${STATE_DIR}/daemon.pid"
FULL_LOG_PID_FILE="${STATE_DIR}/full_logcat.pid"
PAIR_LOG_PID_FILE="${STATE_DIR}/pair_logcat.pid"
SESSION_PTR_FILE="${STATE_DIR}/current_session"
LOCK_DIR="/dev/.gw_pair_log_lock"

# Generous multi-boot retention defaults (bounded safely by free space)
MAX_SESSIONS=6
MAX_TOTAL_KB=524288          # 512 MiB cap across retained boot sessions on /data
CACHE_MIRROR_MAX_KB=98304    # 96 MiB cap for /cache auto-mirror (survives DSU->Stock/TWRP reboot)
FULL_SEG_KB=16384            # 16 MiB per raw logcat segment
FULL_SEG_CNT=12              # up to 12 rotated + 1 active = 208 MiB raw logcat/boot
PAIR_SEG_KB=8192             # 8 MiB per pairing-chain filtered segment
PAIR_SEG_CNT=8               # up to 8 rotated + 1 active = 72 MiB focused pairing log/boot
DMESG_MAX_KB=16384           # 16 MiB cap on kernel BT/SELinux log per boot

PAIR_TAG_REGEX='gw_bt_shim|dccservice_stub|oww_dcc|HeyAccessory|HeyOobe|HeySetup|HeyDeviceCompanion|HeyHealth|HeyAccount|OplusAccount|OLink|OAF|oaf|0000bb15|0000aa15|a49ebb15|a49eaa15|DM_WORK_MODE|Capex|SessionManager|ProtocolManager|TransportManager|GWDM|GWOR|GWEV|GWDP|DeamonService|Bluetooth|bt_hci|bt_btm|bt_smp|bt_l2cap|bt_rfcomm|bt_sdp|bt_gatt|bt_btif|bt_stack|bta_|AdapterService|BondStateMachine|GattService|BtGatt|BluetoothSocket|android\.hardware\.bluetooth|FastPair|avc:|SELinux|AndroidRuntime|FATAL|tombstoned|DEBUG'

# BEGIN GW_PAIR_LOG_TESTABLE_BUDGET
# Compute safe segment sizes from free_kb without 32-bit mksh overflow (all math in KiB).
# Outputs: BUDGET_OK, FULL_R_KB, FULL_N, PAIR_R_KB, PAIR_N, TOTAL_CAP_KB
choose_pair_log_budget() {
    free_known="$1"
    free_kb="$2"

    BUDGET_OK=1
    FULL_R_KB="$FULL_SEG_KB"
    FULL_N="$FULL_SEG_CNT"
    PAIR_R_KB="$PAIR_SEG_KB"
    PAIR_N="$PAIR_SEG_CNT"
    TOTAL_CAP_KB="$MAX_TOTAL_KB"

    if [ "$free_known" != "1" ]; then
        # Unknown free space: stay generous yet safe (~48 MiB raw + ~24 MiB focused)
        FULL_R_KB=8192
        FULL_N=5
        PAIR_R_KB=4096
        PAIR_N=5
        TOTAL_CAP_KB=131072
        return 0
    fi

    # Cap current boot's active budget to <= 45% of currently free KiB (safe for 32-bit int)
    avail_45=$((free_kb / 100 * 45 + free_kb % 100 * 45 / 100))
    if [ "$avail_45" -lt 4096 ]; then
        BUDGET_OK=0
        FULL_R_KB=0
        FULL_N=0
        PAIR_R_KB=0
        PAIR_N=0
        TOTAL_CAP_KB=0
        return 0
    fi

    # Cap multi-session total to min(MAX_TOTAL_KB, 55% of free space)
    avail_55=$((free_kb / 100 * 55 + free_kb % 100 * 55 / 100))
    if [ "$avail_55" -lt "$TOTAL_CAP_KB" ]; then
        TOTAL_CAP_KB="$avail_55"
    fi

    if [ "$avail_45" -ge 286720 ]; then
        # >= 280 MiB budget: full 208 MiB raw + 72 MiB pairing-chain
        FULL_R_KB=16384
        FULL_N=12
        PAIR_R_KB=8192
        PAIR_N=8
    elif [ "$avail_45" -ge 131072 ]; then
        # 128..280 MiB budget: 80 MiB raw + 40 MiB pairing-chain
        FULL_R_KB=8192
        FULL_N=9
        PAIR_R_KB=4096
        PAIR_N=9
    elif [ "$avail_45" -ge 49152 ]; then
        # 48..128 MiB budget: 32 MiB raw + 16 MiB pairing-chain
        FULL_R_KB=4096
        FULL_N=7
        PAIR_R_KB=2048
        PAIR_N=7
    elif [ "$avail_45" -ge 16384 ]; then
        # 16..48 MiB budget: 10 MiB raw + 6 MiB pairing-chain
        FULL_R_KB=2048
        FULL_N=4
        PAIR_R_KB=1024
        PAIR_N=5
    else
        # 4..16 MiB tight budget: 2 MiB raw + 2 MiB pairing-chain
        FULL_R_KB=1024
        FULL_N=1
        PAIR_R_KB=1024
        PAIR_N=1
    fi
}
# END GW_PAIR_LOG_TESTABLE_BUDGET

is_disabled() {
    [ -f "$DISABLE_FLAG" ] || [ -f "$CACHE_DISABLE_FLAG" ]
}

is_pid_alive() {
    p="$1"
    [ -n "$p" ] && [ -d "/proc/$p" ]
}

get_free_kb() {
    target="$1"
    fk="$(df -Pk "$target" 2>/dev/null | awk 'NR==2 {print $4}' || true)"
    case "${fk:-}" in
        ''|*[!0-9]*)
            fk="$(stat -f -c '%a %S' "$target" 2>/dev/null | awk 'NF==2 && $1 ~ /^[0-9]+$/ && $2 ~ /^[0-9]+$/ {print int(($1 * $2) / 1024)}' || true)"
            ;;
    esac
    case "${fk:-}" in
        ''|*[!0-9]*) echo "0 0" ;;
        *) echo "1 $fk" ;;
    esac
}

choose_base_dir() {
    # Prefer /data/local/tmp (4 GiB+ on DSU, writable in early boot before /sdcard decrypts)
    if mkdir -p /data/local/tmp/gw_pair_logs 2>/dev/null && [ -w /data/local/tmp/gw_pair_logs ]; then
        echo "/data/local/tmp/gw_pair_logs"
        return 0
    fi
    if mkdir -p /cache/gw_pair_logs 2>/dev/null && [ -w /cache/gw_pair_logs ]; then
        echo "/cache/gw_pair_logs"
        return 0
    fi
    mkdir -p /dev/gw_pair_logs 2>/dev/null || true
    echo "/dev/gw_pair_logs"
}

prune_old_sessions() {
    base="$1"
    keep_cur="$2"
    cap_kb="$3"
    [ -d "$base" ] || return 0

    # 1. Enforce MAX_SESSIONS (keep newest MAX_SESSIONS directories)
    idx=0
    for d in $(ls -1dt "${base}"/session_* 2>/dev/null); do
        [ -d "$d" ] || continue
        idx=$((idx + 1))
        if [ "$d" = "$keep_cur" ]; then
            continue
        fi
        if [ "$idx" -gt "$MAX_SESSIONS" ]; then
            rm -rf "$d" 2>/dev/null || true
        fi
    done

    # 2. Enforce total KiB cap (never delete keep_cur)
    [ "${cap_kb:-0}" -gt 0 ] || return 0
    for d in $(ls -1dtr "${base}"/session_* 2>/dev/null); do
        [ -d "$d" ] || continue
        [ "$d" = "$keep_cur" ] && continue
        used_kb="$(du -sk "$base" 2>/dev/null | awk '{print $1}' || echo 0)"
        case "${used_kb:-}" in ''|*[!0-9]*) used_kb=0 ;; esac
        if [ "$used_kb" -le "$cap_kb" ]; then
            break
        fi
        rm -rf "$d" 2>/dev/null || true
    done
}

enable_pairing_debug_props() {
    # Enable verbose HeyAccessory/OAF logging and HCI BTSnoop capture so Android pairing
    # failures (BLE adv -> GATT -> Classic BT SSP/bond -> SDP -> RFCOMM a49ebb15/a49eaa15
    # -> OAF Capex/SC/Auth/DM_WORK_MODE) have packet-level and protocol-level visibility.
    setprop persist.sys.oaflog.enable true 2>/dev/null || true
    cur_snoop="$(getprop persist.bluetooth.btsnooplogmode 2>/dev/null | tr -d '\r\n' || true)"
    if [ -z "$cur_snoop" ] || [ "$cur_snoop" = "disabled" ]; then
        setprop persist.bluetooth.btsnooplogmode full 2>/dev/null || true
    fi
}

run_to() {
    sec="$1"
    shift
    if command -v timeout >/dev/null 2>&1; then
        timeout "$sec" "$@"
    else
        "$@"
    fi
}

capture_state_snapshot() {
    sdir="$1"
    tag="$2"
    snap="${sdir}/state_snapshots.log"
    {
        echo ""
        echo "========================================================================"
        echo "[$(date '+%Y-%m-%d %H:%M:%S' 2>/dev/null || echo 0)] [uptime=$(awk '{print $1}' /proc/uptime 2>/dev/null || echo 0)] SNAPSHOT: ${tag}"
        echo "========================================================================"
        echo "--- Identity / OAF / Bluetooth / OOBE Props ---"
        for p in \
            ro.gw_port.donor ro.gw_port.version ro.gw_port.patch \
            ro.product.model ro.product.marketname ro.hw.phone.color ro.build.version.opporom \
            sys.boot_completed persist.sys.oaf.support persist.sys.oaflog.enable \
            persist.bluetooth.btsnooplogmode persist.bluetooth.bluetooth_audio_hal.disabled \
            init.svc.vendor.bluetooth-1-0 init.svc.oww_dcc_stub init.svc.adbd; do
            printf "  %s=%s\n" "$p" "$(getprop "$p" 2>/dev/null)"
        done

        echo "--- OOBE / BT Settings ---"
        for kv in \
            "global device_provisioned" \
            "secure user_setup_complete" \
            "global oobe_skip_update_mcu" \
            "global ancs_connect" \
            "global bluetooth_on" \
            "secure bluetooth_name" \
            "secure bluetooth_address"; do
            ns="$(echo "$kv" | awk '{print $1}')"
            key="$(echo "$kv" | awk '{print $2}')"
            val="$(run_to 4 /system/bin/cmd settings get "$ns" "$key" 2>/dev/null | tr -d '\r\n' || echo '?')"
            printf "  %s/%s=%s\n" "$ns" "$key" "$val"
        done

        echo "--- Processes (BT / OAF / OOBE / Companion / DCC) ---"
        ps -A 2>/dev/null | grep -iE 'PID|bluetooth|heytap|oobe|accessory|devicemanager|dccservice|health' || true

        echo "--- /data/misc/bluedroid/bt_config.conf (summary + paired devices) ---"
        if [ -r /data/misc/bluedroid/bt_config.conf ]; then
            ls -la /data/misc/bluedroid/bt_config.conf 2>&1
            grep -E '^\[|^(Address|Name|DevClass|DevType|AddrType|LinkKeyType|PinLength|Service|SdpDi|LeKey|Manufacturer|LmpVer|LmpSubVer) =' \
                /data/misc/bluedroid/bt_config.conf 2>/dev/null || true
        else
            echo "(bt_config.conf not present yet)"
        fi

        echo "--- /data/misc/bluetooth/logs ---"
        ls -la /data/misc/bluetooth/logs 2>&1 || true

        echo "--- dumpsys bluetooth_manager (adapter / bond / GATT / RFCOMM) ---"
        run_to 8 dumpsys bluetooth_manager 2>&1 | head -n 260 || true

        echo "--- Top Activity / OOBE Focus ---"
        run_to 5 dumpsys activity activities 2>/dev/null | grep -iE 'mResumedActivity|topResumedActivity|mFocusedApp|oobe|heytap' | head -n 20 || true

        echo "--- Recent Tombstones & Dropbox Crashes ---"
        ls -lt /data/tombstones 2>/dev/null | head -n 8 || true
        ls -lt /data/system/dropbox 2>/dev/null | grep -iE 'crash|anr|tombstone|wtf' | head -n 10 || true

        echo "--- dmesg (BT / RFCOMM / SELinux / Binder tail 80) ---"
        dmesg 2>/dev/null | grep -iE 'bluetooth|bt_|scsc_bt|mxman|avc:|denied|binder|rfcomm|oaf|l2cap' | tail -n 80 || true
    } >> "$snap" 2>&1

    # Also mirror latest btsnoop_hci.log into session (bounded <= 32 MiB)
    for sf in /data/misc/bluetooth/logs/btsnoop_hci.log /data/misc/bluetooth/logs/btsnoop_hci.log.last; do
        if [ -r "$sf" ]; then
            ssz_kb="$(du -sk "$sf" 2>/dev/null | awk '{print $1}' || echo 0)"
            case "${ssz_kb:-}" in ''|*[!0-9]*) ssz_kb=0 ;; esac
            if [ "$ssz_kb" -le 32768 ]; then
                cp -f "$sf" "${sdir}/$(basename "$sf")" 2>/dev/null || true
            fi
        fi
    done

    # Append kernel BT/SELinux tail to kernel_bt.log (capped at DMESG_MAX_KB)
    klog="${sdir}/kernel_bt.log"
    klog_kb="$(du -sk "$klog" 2>/dev/null | awk '{print $1}' || echo 0)"
    case "${klog_kb:-}" in ''|*[!0-9]*) klog_kb=0 ;; esac
    if [ "$klog_kb" -lt "$DMESG_MAX_KB" ]; then
        {
            echo "=== [$(date '+%Y-%m-%d %H:%M:%S' 2>/dev/null || echo 0)] dmesg BT/AVC ==="
            dmesg 2>/dev/null | grep -iE 'bluetooth|scsc_bt|bt_|avc:|denied|rfcomm|hci' | tail -n 120 || true
        } >> "$klog" 2>&1
    fi
}

compute_pair_fingerprint() {
    # Fast low-overhead fingerprint of pairing state to trigger immediate snapshot on change
    bt_cfg_stat="$(stat -c '%Y:%s' /data/misc/bluedroid/bt_config.conf 2>/dev/null || echo none)"
    snoop_stat="$(stat -c '%Y:%s' /data/misc/bluetooth/logs/btsnoop_hci.log 2>/dev/null || echo none)"
    tomb_top="$(ls -1t /data/tombstones 2>/dev/null | head -n 1 || echo none)"
    prov="$(getprop sys.boot_completed 2>/dev/null || echo 0)"
    oobe="$(/system/bin/cmd settings get secure user_setup_complete 2>/dev/null | tr -d '\r\n' || echo '?')"
    echo "${bt_cfg_stat}|${snoop_stat}|${tomb_top}|${prov}|${oobe}"
}

start_pair_logcat_stream() {
    sdir="$1"
    pair_r="$2"
    pair_n="$3"

    if /system/bin/logcat --help 2>&1 | grep -q -- " -e "; then
        /system/bin/logcat -b all -v threadtime,uid \
            -e "$PAIR_TAG_REGEX" \
            -f "${sdir}/pair_chain.log" -r "$pair_r" -n "$pair_n" >/dev/null 2>&1 &
        echo "$!" > "$PAIR_LOG_PID_FILE"
    else
        # Fallback if logcat lacks -e: streaming grep with size-bounded rotation
        (
            seg=0
            out="${sdir}/pair_chain.log"
            trap 'kill 0 2>/dev/null || true; exit 0' INT TERM
            /system/bin/logcat -b all -v threadtime,uid 2>/dev/null | grep -iE --line-buffered "$PAIR_TAG_REGEX" | while IFS= read -r line; do
                printf '%s\n' "$line" >> "$out"
                seg=$((seg + 1))
                if [ $((seg % 2000)) -eq 0 ]; then
                    cur_kb="$(du -sk "$out" 2>/dev/null | awk '{print $1}' || echo 0)"
                    case "${cur_kb:-}" in ''|*[!0-9]*) cur_kb=0 ;; esac
                    if [ "$cur_kb" -ge "$pair_r" ]; then
                        i="$pair_n"
                        while [ "$i" -gt 1 ]; do
                            prev=$((i - 1))
                            [ -f "${out}.${prev}" ] && mv -f "${out}.${prev}" "${out}.${i}" 2>/dev/null || true
                            i="$prev"
                        done
                        mv -f "$out" "${out}.1" 2>/dev/null || true
                    fi
                fi
            done
        ) >/dev/null 2>&1 &
        echo "$!" > "$PAIR_LOG_PID_FILE"
    fi
}

start_logcat_streams() {
    sdir="$1"
    full_r="$2"
    full_n="$3"
    pair_r="$4"
    pair_n="$5"

    [ -x /system/bin/logcat ] || return 1

    # Expand logd ring buffer to 16 MiB so early boot & high-burst pairing frames aren't dropped
    /system/bin/logcat -G 16M >/dev/null 2>&1 || true

    # 1. Full unfiltered logcat across ALL buffers (main, system, events, crash, radio)
    /system/bin/logcat -b all -v threadtime,uid \
        -f "${sdir}/full_logcat.log" -r "$full_r" -n "$full_n" >/dev/null 2>&1 &
    echo "$!" > "$FULL_LOG_PID_FILE"

    # 2. Dedicated pairing-chain filtered logcat (never evicted by unrelated system noise)
    start_pair_logcat_stream "$sdir" "$pair_r" "$pair_n"
    return 0
}

# Zero-touch OOBE auto-mirror to /cache (shared across DSU, Stock One UI Watch & TWRP)
# Uses atomic temp+mv + sync so even a forced reboot from OOBE leaves intact logs + archive.
sync_oobe_cache_mirror() {
    sdir="$1"
    [ -d "$sdir" ] || return 0
    [ -d /cache ] && [ -w /cache ] || return 0

    cdir="/cache/gw_pair_logs"
    # If /cache IS already the primary base dir, just pack atomically without self-copying
    case "$sdir" in
        /cache/gw_pair_logs/*)
            tmp_tgz="/cache/.gw_pair_logs_latest.tar.gz.tmp"
            if tar -czf "$tmp_tgz" -C /cache gw_pair_logs 2>/dev/null; then
                mv -f "$tmp_tgz" /cache/gw_pair_logs_latest.tar.gz 2>/dev/null || true
                chmod 0644 /cache/gw_pair_logs_latest.tar.gz 2>/dev/null || true
                sync 2>/dev/null || true
            else
                rm -f "$tmp_tgz" 2>/dev/null || true
            fi
            return 0
            ;;
    esac

    # Compute safe /cache budget: <= 50% of (free + our existing mirror), capped at CACHE_MIRROR_MAX_KB
    cf_pair="$(get_free_kb /cache)"
    cf_known="$(echo "$cf_pair" | awk '{print $1}')"
    cf_kb="$(echo "$cf_pair" | awk '{print $2}')"
    cur_c_kb="$(du -sk "$cdir" /cache/gw_pair_logs_latest.tar.gz 2>/dev/null | awk '{s+=$1} END {print s+0}' || echo 0)"
    case "${cur_c_kb:-}" in ''|*[!0-9]*) cur_c_kb=0 ;; esac
    if [ "$cf_known" = "1" ]; then
        eff_kb=$((cf_kb + cur_c_kb))
        budget_kb=$((eff_kb / 2))
        [ "$budget_kb" -le "$CACHE_MIRROR_MAX_KB" ] || budget_kb="$CACHE_MIRROR_MAX_KB"
    else
        budget_kb=32768
    fi
    # Reserve half of budget for the raw files and half for the compressed tar.gz
    files_budget_kb=$((budget_kb / 2))
    [ "$files_budget_kb" -ge 2048 ] || return 0

    mkdir -p "$cdir" "${cdir}/tombstones" 2>/dev/null || return 0
    chmod 0755 "$cdir" "${cdir}/tombstones" 2>/dev/null || true
    # Clean stale mirror segments before refreshing so old huge segments never block fresh ones
    rm -f "${cdir}"/full_logcat.log* "${cdir}"/pair_chain.log* "${cdir}"/btsnoop_hci.log* 2>/dev/null || true

    # Copy high-priority artifacts first (metadata, snapshots, config, DB, kernel, tombstones)
    used_kb=0
    copy_if_fits() {
        src="$1"
        dst="$2"
        [ -r "$src" ] || return 0
        f_kb="$(du -sk "$src" 2>/dev/null | awk '{print $1}' || echo 0)"
        case "${f_kb:-}" in ''|*[!0-9]*) f_kb=0 ;; esac
        if [ $((used_kb + f_kb)) -le "$files_budget_kb" ]; then
            cp -f "$src" "$dst" 2>/dev/null && used_kb=$((used_kb + f_kb)) || true
        fi
    }

    copy_if_fits "${sdir}/00_session_meta.txt" "${cdir}/00_session_meta.txt"
    copy_if_fits "${sdir}/state_snapshots.log" "${cdir}/state_snapshots.log"
    copy_if_fits "${sdir}/kernel_bt.log" "${cdir}/kernel_bt.log"
    copy_if_fits /data/misc/bluedroid/bt_config.conf "${cdir}/bt_config.conf"
    copy_if_fits /data/user_de/0/com.heytap.accessory/databases/accessory.db "${cdir}/accessory.db"
    for tb in $(ls -1t /data/tombstones/tombstone_* 2>/dev/null | head -n 3); do
        copy_if_fits "$tb" "${cdir}/tombstones/$(basename "$tb")"
    done

    # Priority 2: Dedicated pairing-chain log stream (active + newest rotated segments)
    copy_if_fits "${sdir}/pair_chain.log" "${cdir}/pair_chain.log"
    for seg in "${sdir}"/pair_chain.log.1 "${sdir}"/pair_chain.log.2 "${sdir}"/pair_chain.log.3 "${sdir}"/pair_chain.log.4; do
        copy_if_fits "$seg" "${cdir}/$(basename "$seg")"
    done

    # Priority 3: HCI BTSnoop packet capture
    copy_if_fits /data/misc/bluetooth/logs/btsnoop_hci.log "${cdir}/btsnoop_hci.log"
    copy_if_fits /data/misc/bluetooth/logs/btsnoop_hci.log.last "${cdir}/btsnoop_hci.log.last"

    # Priority 4: Full unfiltered raw logcat (active + newest rotated segments that fit)
    copy_if_fits "${sdir}/full_logcat.log" "${cdir}/full_logcat.log"
    for seg in "${sdir}"/full_logcat.log.1 "${sdir}"/full_logcat.log.2 "${sdir}"/full_logcat.log.3; do
        copy_if_fits "$seg" "${cdir}/$(basename "$seg")"
    done

    # Atomically pack /cache/gw_pair_logs_latest.tar.gz so it survives hard reboot from OOBE
    tmp_tgz="/cache/.gw_pair_logs_latest.tar.gz.tmp"
    if tar -czf "$tmp_tgz" -C /cache gw_pair_logs 2>/dev/null; then
        mv -f "$tmp_tgz" /cache/gw_pair_logs_latest.tar.gz 2>/dev/null || true
        chmod 0644 /cache/gw_pair_logs_latest.tar.gz 2>/dev/null || true
        # Also mirror compressed archive to /sdcard/Download when storage is mounted
        if [ -d /sdcard/Download ] && [ -w /sdcard/Download ]; then
            cp -f /cache/gw_pair_logs_latest.tar.gz /sdcard/Download/.gw_pair_logs_latest.tar.gz.tmp 2>/dev/null && \
                mv -f /sdcard/Download/.gw_pair_logs_latest.tar.gz.tmp /sdcard/Download/gw_pair_logs_latest.tar.gz 2>/dev/null || true
            chmod 0644 /sdcard/Download/gw_pair_logs_latest.tar.gz 2>/dev/null || true
        fi
        sync 2>/dev/null || true
    else
        rm -f "$tmp_tgz" 2>/dev/null || true
    fi
}

pack_logs() {
    base="$(choose_base_dir)"
    cur_sdir="$(cat "$SESSION_PTR_FILE" 2>/dev/null || true)"
    if [ -n "$cur_sdir" ] && [ -d "$cur_sdir" ]; then
        capture_state_snapshot "$cur_sdir" "manual_pack"
        # Copy key BT/OAF state files into current session before archiving
        [ -r /data/misc/bluedroid/bt_config.conf ] && cp -f /data/misc/bluedroid/bt_config.conf "${cur_sdir}/bt_config.conf" 2>/dev/null || true
        if [ -r /data/user_de/0/com.heytap.accessory/databases/accessory.db ]; then
            cp -f /data/user_de/0/com.heytap.accessory/databases/accessory.db "${cur_sdir}/accessory.db" 2>/dev/null || true
        fi
        mkdir -p "${cur_sdir}/tombstones" 2>/dev/null || true
        for tb in $(ls -1t /data/tombstones/tombstone_* 2>/dev/null | head -n 5); do
            cp -f "$tb" "${cur_sdir}/tombstones/" 2>/dev/null || true
        done
    fi

    ts="$(date +%Y%m%d_%H%M%S 2>/dev/null || echo 00000000_000000)"
    out_dir="/sdcard/Download"
    mkdir -p "$out_dir" 2>/dev/null || out_dir="/data/local/tmp"
    out_tgz="${out_dir}/gw_pair_logs_${ts}.tar.gz"
    latest_tgz="${out_dir}/gw_pair_logs_latest.tar.gz"

    if tar -czf "$out_tgz" -C "$(dirname "$base")" "$(basename "$base")" 2>/dev/null; then
        cp -f "$out_tgz" "$latest_tgz" 2>/dev/null || true
        chmod 0644 "$out_tgz" "$latest_tgz" 2>/dev/null || true
        sz="$(ls -lh "$out_tgz" 2>/dev/null | awk '{print $5}' || echo '?')"
        echo "[PASS] 配对全链路日志已打包: ${out_tgz} (${sz})"
        echo "[INFO] 最新软/镜像副本: ${latest_tgz}"
        echo "[INFO] 拉取命令: adb pull ${out_tgz} ."
        return 0
    fi
    echo "[ERROR] tar 打包失败 (源目录: ${base})" >&2
    return 1
}

stop_recorder() {
    for pf in "$FULL_LOG_PID_FILE" "$PAIR_LOG_PID_FILE" "$PID_FILE"; do
        if [ -f "$pf" ]; then
            p="$(cat "$pf" 2>/dev/null || true)"
            if is_pid_alive "$p" && [ "$p" != "$$" ]; then
                kill "$p" 2>/dev/null || true
            fi
            rm -f "$pf" 2>/dev/null || true
        fi
    done
    rm -rf "$LOCK_DIR" 2>/dev/null || true
}

print_status() {
    base="$(choose_base_dir)"
    dpid="$(cat "$PID_FILE" 2>/dev/null || true)"
    fpid="$(cat "$FULL_LOG_PID_FILE" 2>/dev/null || true)"
    ppid_v="$(cat "$PAIR_LOG_PID_FILE" 2>/dev/null || true)"
    cur_sdir="$(cat "$SESSION_PTR_FILE" 2>/dev/null || true)"
    echo "=== GW Pairing Full-Chain Log Recorder Status ==="
    echo "  auto_disabled : $(is_disabled && echo YES || echo NO)"
    echo "  daemon_pid    : ${dpid:-none} ($(is_pid_alive "${dpid:-}" && echo RUNNING || echo STOPPED))"
    echo "  full_log_pid  : ${fpid:-none} ($(is_pid_alive "${fpid:-}" && echo RUNNING || echo STOPPED))"
    echo "  pair_log_pid  : ${ppid_v:-none} ($(is_pid_alive "${ppid_v:-}" && echo RUNNING || echo STOPPED))"
    echo "  base_dir      : ${base}"
    echo "  current_dir   : ${cur_sdir:-none}"
    echo "  oaflog_prop   : $(getprop persist.sys.oaflog.enable 2>/dev/null)"
    echo "  btsnoop_prop  : $(getprop persist.bluetooth.btsnooplogmode 2>/dev/null)"
    if [ -n "$cur_sdir" ] && [ -d "$cur_sdir" ]; then
        echo "  session_files :"
        ls -lh "$cur_sdir" 2>/dev/null | sed 's/^/    /'
    fi
    echo "  total_usage   : $(du -sh "$base" 2>/dev/null | awk '{print $1}' || echo '?')"
}

run_daemon() {
    mkdir -p "$STATE_DIR" 2>/dev/null || true
    if is_disabled; then
        exit 0
    fi
    # Single-instance guard with self-healing stale lock recovery
    old_pid="$(cat "$PID_FILE" 2>/dev/null || true)"
    if is_pid_alive "$old_pid"; then
        exit 0
    fi
    rm -rf "$LOCK_DIR" 2>/dev/null || true
    mkdir "$LOCK_DIR" 2>/dev/null || exit 0
    echo "$$" > "$PID_FILE"

    # Wait briefly for /data/local/tmp on very early core start
    w=0
    while [ "$w" -lt 10 ] && [ ! -w /data/local/tmp ]; do
        sleep 1
        w=$((w + 1))
    done

    base="$(choose_base_dir)"
    chmod 0755 "$base" 2>/dev/null || true
    ts="$(date +%Y%m%d_%H%M%S 2>/dev/null || echo 00000000_000000)"
    sdir="${base}/session_${ts}_$$"
    mkdir -p "$sdir" 2>/dev/null || true
    chmod 0755 "$sdir" 2>/dev/null || true
    echo "$sdir" > "$SESSION_PTR_FILE"
    ln -sfn "$sdir" "${base}/latest" 2>/dev/null || true

    # Measure free space and compute generous bounded budget
    free_pair="$(get_free_kb "$base")"
    free_known="$(echo "$free_pair" | awk '{print $1}')"
    free_kb="$(echo "$free_pair" | awk '{print $2}')"
    choose_pair_log_budget "$free_known" "$free_kb"
    prune_old_sessions "$base" "$sdir" "$TOTAL_CAP_KB"

    enable_pairing_debug_props

    {
        echo "GW Pairing Full-Chain Recorder started"
        echo "session_dir=${sdir}"
        echo "free_known=${free_known} free_kb=${free_kb} budget_ok=${BUDGET_OK}"
        echo "full_logcat=${FULL_R_KB}KB x (${FULL_N}+1) pair_chain=${PAIR_R_KB}KB x (${PAIR_N}+1) total_cap_kb=${TOTAL_CAP_KB}"
    } > "${sdir}/00_session_meta.txt"

    if [ "$BUDGET_OK" = "1" ]; then
        start_logcat_streams "$sdir" "$FULL_R_KB" "$FULL_N" "$PAIR_R_KB" "$PAIR_N" || true
    else
        echo "WARN: insufficient free space (< 4 MiB budget); snapshot-only mode" >> "${sdir}/00_session_meta.txt"
    fi

    capture_state_snapshot "$sdir" "T+0s_boot_start"
    sync_oobe_cache_mirror "$sdir"
    last_fp="$(compute_pair_fingerprint)"

    # Early-boot pairing milestones (re-assert pairing debug props against late on-boot triggers)
    for delay in 5 10 15 30; do
        sleep "$delay"
        is_disabled && break
        enable_pairing_debug_props
        capture_state_snapshot "$sdir" "T+${delay}s_boot_step"
        sync_oobe_cache_mirror "$sdir"
        last_fp="$(compute_pair_fingerprint)"
    done

    # Watchdog loop: respawn logcat streams if logd restarts, snapshot & auto-sync /cache
    # immediately on BT/OOBE/crash changes (and every 45s during OOBE with zero manual taps!),
    # and back off cleanly to 60s when screen is OFF and OOBE is completed.
    exported_boot_bundle=0
    post_boot_props_done=0
    ticks_since_cache_sync=0
    while ! is_disabled; do
        if [ "$post_boot_props_done" = "0" ] && [ "$(getprop sys.boot_completed 2>/dev/null)" = "1" ]; then
            enable_pairing_debug_props
            post_boot_props_done=1
        fi
        if [ "$BUDGET_OK" = "1" ]; then
            fpid="$(cat "$FULL_LOG_PID_FILE" 2>/dev/null || true)"
            ppid_v="$(cat "$PAIR_LOG_PID_FILE" 2>/dev/null || true)"
            if ! is_pid_alive "$fpid"; then
                /system/bin/logcat -b all -v threadtime,uid \
                    -f "${sdir}/full_logcat.log" -r "$FULL_R_KB" -n "$FULL_N" >/dev/null 2>&1 &
                echo "$!" > "$FULL_LOG_PID_FILE"
            fi
            if ! is_pid_alive "$ppid_v"; then
                start_pair_logcat_stream "$sdir" "$PAIR_R_KB" "$PAIR_N"
            fi
        fi

        oobe_done="$(/system/bin/cmd settings get secure user_setup_complete 2>/dev/null | tr -d '\r\n' || echo 0)"
        cur_fp="$(compute_pair_fingerprint)"
        if [ "$cur_fp" != "$last_fp" ]; then
            capture_state_snapshot "$sdir" "state_change"
            sync_oobe_cache_mirror "$sdir"
            last_fp="$cur_fp"
            ticks_since_cache_sync=0
        else
            ticks_since_cache_sync=$((ticks_since_cache_sync + 1))
            # During OOBE (user cannot tap anything), auto-refresh /cache archive every ~40s;
            # after OOBE, refresh every ~5 min while screen is ON.
            if [ "$oobe_done" != "1" ] && [ "$ticks_since_cache_sync" -ge 4 ]; then
                capture_state_snapshot "$sdir" "oobe_periodic"
                sync_oobe_cache_mirror "$sdir"
                ticks_since_cache_sync=0
            elif [ "$oobe_done" = "1" ] && [ "$ticks_since_cache_sync" -ge 30 ]; then
                sync_oobe_cache_mirror "$sdir"
                ticks_since_cache_sync=0
            fi
        fi

        # Mirror script to /sdcard once storage is mounted
        if [ "$exported_boot_bundle" = "0" ] && [ -d /sdcard/Download ] && [ -w /sdcard/Download ]; then
            if [ -f /system/bin/gw_pair_log_recorder.sh ]; then
                cp -f /system/bin/gw_pair_log_recorder.sh /sdcard/gw_pair_log_recorder.sh 2>/dev/null || true
                chmod 0644 /sdcard/gw_pair_log_recorder.sh 2>/dev/null || true
            fi
            sync_oobe_cache_mirror "$sdir"
            exported_boot_bundle=1
        fi

        # Adaptive sleep: fast 10s cadence while screen is ON or device is still in OOBE;
        # gentle 60s cadence during screen-off after OOBE to respect standby power.
        disp_off="$(cat /dev/.oww251_display_off 2>/dev/null | tr -d '\r\n' || echo 0)"
        if [ "$disp_off" = "1" ] && [ "$oobe_done" = "1" ]; then
            sleep 60
        else
            sleep 10
        fi
    done

    stop_recorder
}

cmd="${1:-}"
case "$cmd" in
    --auto)
        if ! is_disabled; then
            # Set OAF & BTSnoop debug props synchronously before backgrounding so early
            # Bluetooth/HeyAccessory startup in class main sees them immediately.
            enable_pairing_debug_props
            run_daemon >/dev/null 2>&1 &
        fi
        exit 0
        ;;
    --daemon)
        run_daemon
        exit 0
        ;;
    start)
        rm -f "$DISABLE_FLAG" "$CACHE_DISABLE_FLAG" 2>/dev/null || true
        run_daemon >/dev/null 2>&1 &
        sleep 1
        print_status
        ;;
    enable)
        rm -f "$DISABLE_FLAG" "$CACHE_DISABLE_FLAG" 2>/dev/null || true
        run_daemon >/dev/null 2>&1 &
        sleep 1
        print_status
        ;;
    stop)
        pack_logs || true
        stop_recorder
        echo "[OK] 配对全链路日志录制已停止。"
        ;;
    disable)
        touch "$DISABLE_FLAG" 2>/dev/null || touch "$CACHE_DISABLE_FLAG" 2>/dev/null || true
        pack_logs || true
        stop_recorder
        setprop persist.sys.oaflog.enable false 2>/dev/null || true
        setprop persist.bluetooth.btsnooplogmode disabled 2>/dev/null || true
        echo "[OK] 已关闭开机自动配对日志录制并恢复省电默认值。"
        ;;
    pack)
        pack_logs
        ;;
    status)
        print_status
        ;;
    "")
        # 1-tap MT Manager ergonomics: if already recording, pack immediately; otherwise start!
        dpid="$(cat "$PID_FILE" 2>/dev/null || true)"
        if is_pid_alive "$dpid"; then
            print_status
            echo ""
            pack_logs
        else
            rm -f "$DISABLE_FLAG" "$CACHE_DISABLE_FLAG" 2>/dev/null || true
            run_daemon >/dev/null 2>&1 &
            sleep 2
            print_status
            echo ""
            echo "[INFO] 配对全链路自动录制已启动！完成复现后再次点击本脚本即可一键打包。"
        fi
        ;;
    *)
        echo "Usage: $0 [--auto|start|pack|status|stop|disable|enable]" >&2
        exit 2
        ;;
esac
