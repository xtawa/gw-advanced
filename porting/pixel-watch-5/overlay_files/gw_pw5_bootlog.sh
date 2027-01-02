#!/system/bin/sh
# Pixel Watch 5 (Wear OS 7.1 / Android 17) Early Boot & Pairing Log Collector -> /cache/pw5_boot_logs/
# Runs from `on post-fs` (right after /cache is mounted) in isolated permissive domain
# `u:r:gw_pw5_bootlog:s0` while keeping the rest of Android 17 in SELinux Enforcing.
# Logs written to /cache survive DSU single-boot rollback to stock Samsung One UI Watch.
export PATH=/system/bin:/system/xbin:/vendor/bin:/sbin
umask 000

BASE="/cache/pw5_boot_logs"
CUR="${BASE}/latest"
PREV="${BASE}/prev"

# Wait briefly if /cache is still mounting (up to 10s)
_w=0
while [ ! -d /cache ] && [ "$_w" -lt 20 ]; do
    sleep 0.5 2>/dev/null || sleep 1
    _w=$((_w + 1))
done

mkdir -p "$BASE" 2>/dev/null || true
chmod 0777 "$BASE" 2>/dev/null || true

# Prevent duplicate concurrent instances if triggered by both post-fs and post-fs-data
LOCK="${BASE}/.collector.pid"
if [ -f "$LOCK" ]; then
    OLD_PID="$(cat "$LOCK" 2>/dev/null || true)"
    if [ -n "$OLD_PID" ] && [ -d "/proc/${OLD_PID}" ] && [ "$OLD_PID" != "$$" ]; then
        exit 0
    fi
fi
echo "$$" > "$LOCK" 2>/dev/null || true

# Rotate previous boot logs once per boot (keep latest + prev to stay small on /cache)
if [ -d "$CUR" ]; then
    rm -rf "$PREV" 2>/dev/null || true
    mv "$CUR" "$PREV" 2>/dev/null || true
fi
mkdir -p "${CUR}/tombstones" "${CUR}/pstore" 2>/dev/null || true
chmod -R 0777 "$CUR" 2>/dev/null || true

TL="${CUR}/timeline.txt"
log_tl() {
    _up="$(cat /proc/uptime 2>/dev/null | awk '{print $1}' || echo '?')"
    echo "[up=${_up}s] $*" >> "$TL" 2>/dev/null || true
}

log_tl "=== gw_pw5_bootlog started pid=$$ uid=$(id -u) ctx=$(cat /proc/self/attr/current 2>/dev/null | tr -d '\0') ==="
log_tl "ro.gw_port.version=$(getprop ro.gw_port.version) enforce=$(getenforce 2>/dev/null)"
_mmac_pkg="$(grep -c '<package' /vendor/etc/selinux/vendor_mac_permissions.xml 2>/dev/null || echo '?')"
_mmac_mnt="$(grep 'vendor_mac_permissions' /proc/mounts 2>/dev/null || echo 'not_mounted')"
log_tl "vendor_mac_permissions pkg_tags=${_mmac_pkg} mount=${_mmac_mnt}"
_nfc_dup="$(grep -cE '^(DEFAULT_ROUTE|DEFAULT_ISODEP_ROUTE|DEFAULT_OFFHOST_ROUTE)=' /product/etc/libnfc-nci.conf 2>/dev/null || echo '?')"
_nfc_mnt="$(grep 'libnfc-nci.conf' /proc/mounts 2>/dev/null || echo 'not_mounted')"
log_tl "libnfc-nci dup_keys=${_nfc_dup} mount=${_nfc_mnt}"
log_tl "bt_cod=$(getprop bluetooth.device.class_of_device) bt_pid=$(getprop bluetooth.device_id.product_id) fastpair=$(getprop ro.oem.fastpair_id) comp_pkg=$(getprop ro.oem.companion_package) comp_dig=$(getprop ro.oem.companion_digest)"

# Capture any prior kernel panic/ramoops from /sys/fs/pstore
if [ -d /sys/fs/pstore ]; then
    cp -f /sys/fs/pstore/* "${CUR}/pstore/" 2>/dev/null || true
fi

# Initial kernel dmesg dump
dmesg > "${CUR}/dmesg_early.txt" 2>&1 || true
sync

# Start continuous full logcat writer in background (waits for logd automatically)
(
    _retry=0
    while [ "$_retry" -lt 60 ]; do
        if [ -S /dev/socket/logdr ] || [ -S /dev/socket/logd ]; then
            break
        fi
        sleep 1
        _retry=$((_retry + 1))
    done
    # Rotating 8 MiB x 2 files = max 16 MiB on /cache
    exec /system/bin/logcat -b all -v threadtime -f "${CUR}/logcat_all.txt" -r 8192 -n 2
) >/dev/null 2>&1 &
LOGCAT_PID=$!

# Start dedicated non-truncated pairing/BT/Wearable/Checkin/NFC logcat watcher (4 MiB x 2 = max 8 MiB)
(
    _retry=0
    while [ "$_retry" -lt 60 ]; do
        if [ -S /dev/socket/logdr ] || [ -S /dev/socket/logd ]; then
            break
        fi
        sleep 1
        _retry=$((_retry + 1))
    done
    exec /system/bin/logcat -b main,system,events,crash -v threadtime \
        -e "SetupWizard|WizardManager|FastPair|PairingGattServer|DefaultPairingHandler|WearBluetooth|CompanionProxy|Wear_ConnectionMgr|Wear_Control|BluetoothServer|BluetoothBondStateMachine|BluetoothSocket|bt_btif_sock_rfcomm|BTA_dm_on_hw_on|bt_btif_dm|Checkin|OemSetup|WCS|WearableService|sysproxy|libnfc_nci|NfcService|AndroidRuntime|FATAL EXCEPTION|CDM_" \
        -f "${CUR}/pair_logcat.txt" -r 4096 -n 2
) >/dev/null 2>&1 &
PAIR_LOGCAT_PID=$!
log_tl "Spawned logcat pid=${LOGCAT_PID} pair_logcat pid=${PAIR_LOGCAT_PID}"

# Periodic flush loop: captures full boot & pairing progression up to reboot / rollback
TICK=0
PROPS_SAVED=0
while true; do
    TICK=$((TICK + 1))
    UP="$(cat /proc/uptime 2>/dev/null | awk '{print $1}' || echo '?')"

    # 1. Full dmesg + filtered key kernel/AVC/init errors
    dmesg > "${CUR}/dmesg_latest.txt" 2>&1 || true
    grep -E "avc:|init:|EROFS|verity|panic|watchdog|died|killed|exited|hwservice|tzdaemon|binder|fatal|Fatal|crash|segfault|Abort|untracked|reboot" \
        "${CUR}/dmesg_latest.txt" > "${CUR}/dmesg_key.txt" 2>/dev/null || true

    # 2. Explicit crash + fatal logcat extract
    /system/bin/logcat -d -b crash -v threadtime > "${CUR}/logcat_crash.txt" 2>&1 || true
    /system/bin/logcat -d -b main,system,crash -v threadtime 2>/dev/null | \
        grep -E "FATAL|AndroidRuntime|Watchdog|SystemServer|Zygote|ServiceManager|hwservicemanager|VINTF|vintf|SIGABRT|SIGSEGV|TOMBSTONE|PackageManager|OverlayConfig|Privapp|avc:|Failed to|Cannot |Exception" | \
        tail -n 300 > "${CUR}/logcat_errors.txt" 2>/dev/null || true

    # 3. Compact live snapshot (including live BT/pairing/OOBE settings once booted)
    BOOT_DONE="$(getprop sys.boot_completed 2>/dev/null || true)"
    SNAP="${CUR}/snapshot_latest.txt"
    {
        echo "=== PW5 BOOT SNAPSHOT tick=${TICK} up=${UP}s enforce=$(getenforce 2>/dev/null) ==="
        echo "--- df ---"
        df -h /cache /data 2>&1 || true
        echo "--- key props ---"
        getprop 2>/dev/null | grep -E "^\[(init\.svc\.|sys\.boot|dev\.boot|service\.bootanim|hwservicemanager|vendor\.tzdaemon|vendor\.TEEGRIS|ro\.gw_port|ro\.boot\.|ro\.oem\.|bluetooth\.device|vold\.|sys\.usb|persist\.adb|apexd\.|ro\.crypto)" | sort || true
        if [ "$BOOT_DONE" = "1" ]; then
            echo "--- oobe settings ---"
            for _k in device_provisioned oem_setup_completed_status companion_address companion_os_type; do
                echo "global.${_k}=$(/system/bin/settings get global "$_k" 2>/dev/null || echo '?')"
            done
            echo "secure.user_setup_complete=$(/system/bin/settings get secure user_setup_complete 2>/dev/null || echo '?')"
            echo "--- dumpsys bluetooth_manager (head) ---"
            /system/bin/dumpsys bluetooth_manager 2>&1 | head -n 100 || true
            echo "--- dumpsys companiondevice (head) ---"
            /system/bin/dumpsys companiondevice 2>&1 | head -n 50 || true
            echo "--- dumpsys nfc (head) ---"
            /system/bin/dumpsys nfc 2>&1 | head -n 40 || true
        fi
        echo "--- ps ---"
        ps -A -o PID,PPID,USER,S,RSS,NAME 2>&1 || ps -A 2>&1 || true
        echo "--- service list ---"
        /system/bin/service list 2>&1 | head -n 120 || true
        echo "--- lshal --neat ---"
        /system/bin/lshal --neat 2>&1 | head -n 120 || true
        echo "--- tombstones ---"
        ls -la /data/tombstones 2>&1 || true
    } > "${SNAP}.tmp" 2>&1
    mv -f "${SNAP}.tmp" "$SNAP" 2>/dev/null || true

    # 4. Copy up to 4 newest tombstones (head 250 lines each) once /data/tombstones exists
    if [ -d /data/tombstones ]; then
        _cnt=0
        for tf in /data/tombstones/tombstone_*; do
            [ -f "$tf" ] || continue
            bn="$(basename "$tf")"
            case "$bn" in
                *.pb) continue ;;
            esac
            if [ ! -f "${CUR}/tombstones/${bn}" ]; then
                head -n 250 "$tf" > "${CUR}/tombstones/${bn}" 2>/dev/null || true
            fi
            _cnt=$((_cnt + 1))
            [ "$_cnt" -ge 4 ] && break
        done
    fi

    # 5. Save full getprop once at tick 2 and tick 6
    if [ "$TICK" -eq 2 ] || [ "$TICK" -eq 6 ]; then
        getprop > "${CUR}/props_full.txt" 2>&1 || true
        PROPS_SAVED=1
    fi

    # 6. Timeline summary line
    ANIM_EXIT="$(getprop service.bootanim.exit 2>/dev/null || true)"
    HWSVC="$(getprop init.svc.hwservicemanager 2>/dev/null || true)"
    ZYG="$(getprop init.svc.zygote 2>/dev/null || true)"
    SF="$(getprop init.svc.surfaceflinger 2>/dev/null || true)"
    TZ="$(getprop vendor.tzdaemon 2>/dev/null || true)"
    SS_PID="$(pidof system_server 2>/dev/null || true)"
    NFC_PID="$(pidof com.google.android.nfc 2>/dev/null || true)"
    log_tl "tick=${TICK} boot=${BOOT_DONE:-0} anim_exit=${ANIM_EXIT:-0} hwsvc=${HWSVC:-?} tz=${TZ:-?} sf=${SF:-?} zygote=${ZYG:-?} ss_pid=${SS_PID:-none} nfc_pid=${NFC_PID:-none}"

    chmod -R 0666 "${CUR}"/*.txt 2>/dev/null || true
    sync

    # Fast 4s cadence during boot (first ~3 min), then gentle 30s cadence after boot_completed
    if [ "$BOOT_DONE" = "1" ] && [ "$TICK" -gt 10 ]; then
        sleep 30
    else
        sleep 4
    fi
done
