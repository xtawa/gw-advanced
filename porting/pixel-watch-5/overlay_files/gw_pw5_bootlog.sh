#!/system/bin/sh
# Pixel Watch 5 (Wear OS 7.1 / Android 17) Comprehensive Boot & Pairing Log Collector -> /cache/pw5_boot_logs/
# Runs from `on post-fs` (right after /cache is mounted) in isolated permissive domain
# `u:r:gw_pw5_bootlog:s0` while keeping the rest of Android 17 in SELinux Enforcing.
# Logs written to /cache survive DSU single-boot rollback to stock Samsung One UI Watch.
#
# v0.1.4 upgrades:
#   - Boot-volatile lockfile `/dev/.gw_pw5_bootlog.pid` + cmdline check (fixes stale `/cache/.collector.pid`
#     PID reuse across reboots that could silently skip recording a subsequent boot!).
#   - Extracts tag+message `pair_logcat.txt` reliably from rolling 30 MiB `logcat_all.txt*` (fixes 0-byte
#     `logcat -e` issue where tags were unmatched or stdio-buffered).
#   - Copies raw Bluetooth HCI packet capture (`/data/misc/bluetooth/logs/btsnoop_hci.log*`) into `btsnoop/`.
#   - Writes full post-boot `dumpsys_pairing.txt` (global/secure settings, bluetooth_manager, companiondevice,
#     activity top/activities, connectivity, nfc) using SELinux-permitted pipe FDs.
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
# Clean up legacy persistent lockfile on /cache so it never causes confusion
rm -f "${BASE}/.collector.pid" 2>/dev/null || true

# Prevent duplicate concurrent instances within the SAME boot ONLY (tmpfs /dev resets every reboot)
LOCK="/dev/.gw_pw5_bootlog.pid"
if [ -f "$LOCK" ]; then
    OLD_PID="$(cat "$LOCK" 2>/dev/null || true)"
    if [ -n "$OLD_PID" ] && [ "$OLD_PID" != "$$" ] && [ -r "/proc/${OLD_PID}/cmdline" ]; then
        if tr '\0' ' ' < "/proc/${OLD_PID}/cmdline" 2>/dev/null | grep -q "gw_pw5_bootlog"; then
            exit 0
        fi
    fi
fi
echo "$$" > "$LOCK" 2>/dev/null || true

# Rotate previous boot logs once per boot (keep latest + prev to stay safely inside /cache)
if [ -d "$CUR" ]; then
    rm -rf "$PREV" 2>/dev/null || true
    mv "$CUR" "$PREV" 2>/dev/null || true
fi
mkdir -p "${CUR}/tombstones" "${CUR}/pstore" "${CUR}/btsnoop" 2>/dev/null || true
chmod -R 0777 "$CUR" 2>/dev/null || true

TL="${CUR}/timeline.txt"
log_tl() {
    _up="$(cat /proc/uptime 2>/dev/null | awk '{print $1}' || echo '?')"
    echo "[up=${_up}s] $*" >> "$TL" 2>/dev/null || true
}

log_tl "=== gw_pw5_bootlog started pid=$$ uid=$(id -u) ctx=$(cat /proc/self/attr/current 2>/dev/null | tr -d '\0') ==="
log_tl "ro.gw_port.version=$(getprop ro.gw_port.version) enforce=$(getenforce 2>/dev/null) sku=$(getprop ro.boot.product.hardware.sku)"
_mmac_pkg="$(grep -c '<package' /vendor/etc/selinux/vendor_mac_permissions.xml 2>/dev/null || echo '?')"
_mmac_mnt="$(grep 'vendor_mac_permissions' /proc/mounts 2>/dev/null || echo 'not_mounted')"
log_tl "vendor_mac_permissions pkg_tags=${_mmac_pkg} mount=${_mmac_mnt}"
_nfc_dup="$(grep -cE '^(DEFAULT_ROUTE|DEFAULT_ISODEP_ROUTE|DEFAULT_OFFHOST_ROUTE)=' /product/etc/libnfc-nci.conf 2>/dev/null || echo '?')"
_nfc_mnt="$(grep 'libnfc-nci.conf' /proc/mounts 2>/dev/null || echo 'not_mounted')"
log_tl "libnfc-nci dup_keys=${_nfc_dup} mount=${_nfc_mnt}"
log_tl "bt_cod=$(getprop bluetooth.device.class_of_device) bt_pid=$(getprop bluetooth.device_id.product_id) fastpair=$(getprop ro.oem.fastpair_id) comp_pkg=$(getprop ro.oem.companion_package) btsnoop=$(getprop persist.bluetooth.btsnooplogmode) bqr=$(getprop persist.bluetooth.bqr.event_mask) hfp=$(getprop bluetooth.hfp.version.config) opp=$(getprop bluetooth.profile.opp.enabled)"
log_tl "khungtask_ro=$(getprop ro.khungtask.enable) khungtask=$(getprop khungtask.enable) hung_panic=$(cat /proc/sys/kernel/hung_task_panic 2>/dev/null || echo ?) hung_sec=$(cat /proc/sys/kernel/hung_task_timeout_secs 2>/dev/null || echo ?) bdaddr_path=$(getprop ro.bt.bdaddr_path) bdaddr_persist=$(getprop persist.service.bdroid.bdaddr)"

# Capture any prior kernel panic/ramoops from /sys/fs/pstore
if [ -d /sys/fs/pstore ]; then
    cp -f /sys/fs/pstore/* "${CUR}/pstore/" 2>/dev/null || true
fi

# Initial kernel dmesg dump
dmesg > "${CUR}/dmesg_early.txt" 2>&1 || true
sync

# Start continuous full logcat writer in background (waits for logd automatically)
# Rotating 10 MiB x (1 active + 2 rotated) = up to 30 MiB per boot (fits comfortably in 116 MiB free /cache)
(
    _retry=0
    while [ "$_retry" -lt 60 ]; do
        if [ -S /dev/socket/logdr ] || [ -S /dev/socket/logd ]; then
            break
        fi
        sleep 1
        _retry=$((_retry + 1))
    done
    exec /system/bin/logcat -b all -v threadtime -f "${CUR}/logcat_all.txt" -r 10240 -n 2
) >/dev/null 2>&1 &
LOGCAT_PID=$!
log_tl "Spawned full logcat pid=${LOGCAT_PID}"

PAIR_REGEX="SetupWizard|WizardManager|FastPair|Pairing|WearBluetooth|Companion|Wear_Connection|Wear_Control|Bluetooth|bt_btif|bt_bta|bt_btm|bt_sdp|bt_l2c|bt_rfcomm|bt_hci|bt_shim|bt_stack|GattServer|BtGatt|Advertise|Checkin|OemSetup|WCS|WearableService|sysproxy|KeyAttestation|KeyMint|KeyStore|libnfc_nci|NfcService|AndroidRuntime|FATAL|Exception|CDM_|GoogleAuth|Fido|GmsClient|StatusActivity|AdvertisingActivity|PostPair|WearSetup|cw_pairing|device_provisioned|AccountManager|wpa_supplicant|WifiClientMode"

# Periodic flush loop: captures full boot & pairing progression up to reboot / rollback
TICK=0
while true; do
    TICK=$((TICK + 1))
    UP="$(cat /proc/uptime 2>/dev/null | awk '{print $1}' || echo '?')"

    # 1. Full dmesg + filtered key kernel/AVC/init errors
    dmesg > "${CUR}/dmesg_latest.txt" 2>&1 || true
    grep -E "avc:|init:|EROFS|verity|panic|watchdog|hung_task|died|killed|exited|hwservice|tzdaemon|binder|fatal|Fatal|crash|segfault|Abort|untracked|reboot" \
        "${CUR}/dmesg_latest.txt" > "${CUR}/dmesg_key.txt" 2>/dev/null || true

    # 2. Copy Bluetooth raw HCI btsnoop logs FIRST (fast, never starved by logcat grep; cap 12 MiB/file)
    BTSNOOP_BYTES=0
    if [ -d /data/misc/bluetooth/logs ]; then
        for _bf in /data/misc/bluetooth/logs/btsnoop_hci.log /data/misc/bluetooth/logs/btsnoop_hci.log.last; do
            if [ -f "$_bf" ]; then
                _bsz="$(stat -c%s "$_bf" 2>/dev/null || echo 0)"
                if [ "$_bsz" -gt 0 ] && [ "$_bsz" -le 12582912 ]; then
                    cp -f "$_bf" "${CUR}/btsnoop/$(basename "$_bf")" 2>/dev/null || true
                    BTSNOOP_BYTES=$((BTSNOOP_BYTES + _bsz))
                fi
            fi
        done
    fi

    # 3. Explicit crash + fatal logcat extract
    /system/bin/logcat -d -b crash -v threadtime > "${CUR}/logcat_crash.txt" 2>&1 || true
    /system/bin/logcat -d -b main,system,crash -v threadtime 2>/dev/null | \
        grep -E "FATAL|AndroidRuntime|Watchdog|SystemServer|Zygote|ServiceManager|hwservicemanager|VINTF|vintf|SIGABRT|SIGSEGV|TOMBSTONE|PackageManager|OverlayConfig|Privapp|avc:|Failed to|Cannot |Exception" | \
        tail -n 400 > "${CUR}/logcat_errors.txt" 2>/dev/null || true

    # 4. Bounded tag+message pair_logcat.txt extraction (tail 25k lines so each tick completes in ~1-2s)
    {
        [ -f "${CUR}/logcat_all.txt" ] && tail -n 25000 "${CUR}/logcat_all.txt" 2>/dev/null | grep -iE "$PAIR_REGEX" 2>/dev/null || true
    } > "${CUR}/pair_logcat.txt.tmp" 2>/dev/null || true
    mv -f "${CUR}/pair_logcat.txt.tmp" "${CUR}/pair_logcat.txt" 2>/dev/null || true

    # 5. Compact live snapshot + dedicated post-boot dumpsys_pairing.txt (piped via head/cat for SELinux pipe FD)
    BOOT_DONE="$(getprop sys.boot_completed 2>/dev/null || true)"
    SNAP="${CUR}/snapshot_latest.txt"
    {
        echo "=== PW5 BOOT SNAPSHOT tick=${TICK} up=${UP}s enforce=$(getenforce 2>/dev/null) hung_panic=$(cat /proc/sys/kernel/hung_task_panic 2>/dev/null || echo ?) hung_sec=$(cat /proc/sys/kernel/hung_task_timeout_secs 2>/dev/null || echo ?) ==="
        echo "--- df ---"
        df -h /cache /data 2>&1 || true
        echo "--- key props ---"
        getprop 2>/dev/null | grep -E "^\[(init\.svc\.|sys\.boot|dev\.boot|service\.bootanim|hwservicemanager|vendor\.tzdaemon|vendor\.TEEGRIS|ro\.gw_port|ro\.boot\.|ro\.oem\.|ro\.bt\.|ro\.khungtask|khungtask\.|persist\.service\.bdroid|bluetooth\.|persist\.bluetooth\.|persist\.logd|log\.tag\.|vold\.|sys\.usb|persist\.adb|apexd\.|ro\.crypto)" | sort || true
        echo "--- btsnoop dir ---"
        ls -la /data/misc/bluetooth/logs 2>&1 || true
        echo "--- ps ---"
        ps -A -o PID,PPID,USER,S,RSS,NAME 2>&1 || ps -A 2>&1 || true
        echo "--- service list ---"
        /system/bin/service list 2>&1 | head -n 120 || true
        echo "--- lshal --neat ---"
        /system/bin/lshal --neat 2>&1 | head -n 120 || true
        echo "--- tombstones ---"
        ls -lt /data/tombstones 2>&1 | head -n 20 || true
    } > "${SNAP}.tmp" 2>&1
    mv -f "${SNAP}.tmp" "$SNAP" 2>/dev/null || true

    if [ "$BOOT_DONE" = "1" ]; then
        DP="${CUR}/dumpsys_pairing.txt"
        {
            echo "=== PW5 PAIRING DUMPSYS tick=${TICK} up=${UP}s ==="
            echo "--- settings global (key) ---"
            /system/bin/settings list global 2>&1 | grep -iE "device_provisioned|setup|companion|wear|bluetooth|wifi|proxy|adb|oobe|pair|checkin|ble" | head -n 120 || true
            echo "--- settings secure (key) ---"
            /system/bin/settings list secure 2>&1 | grep -iE "user_setup|setup|companion|wear|bluetooth|pair|android_id|location|nfc" | head -n 120 || true
            echo "--- dumpsys activity top (head 120) ---"
            /system/bin/dumpsys activity top 2>&1 | head -n 120 || true
            echo "--- dumpsys bluetooth_manager (head 400) ---"
            /system/bin/dumpsys bluetooth_manager 2>&1 | head -n 400 || true
            echo "--- dumpsys companiondevice (head 150) ---"
            /system/bin/dumpsys companiondevice 2>&1 | head -n 150 || true
            echo "--- dumpsys connectivity (head 150) ---"
            /system/bin/dumpsys connectivity 2>&1 | head -n 150 || true
            echo "--- dumpsys nfc (head 100) ---"
            /system/bin/dumpsys nfc 2>&1 | head -n 100 || true
        } > "${DP}.tmp" 2>&1
        mv -f "${DP}.tmp" "$DP" 2>/dev/null || true
    fi

    # 6. Copy up to 4 NEWEST tombstones (head 250 lines each) once /data/tombstones exists
    if [ -d /data/tombstones ]; then
        _cnt=0
        for tf in $(ls -t /data/tombstones/tombstone_* 2>/dev/null || true); do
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

    # 7. Save full getprop once at tick 2 and tick 6
    if [ "$TICK" -eq 2 ] || [ "$TICK" -eq 6 ]; then
        getprop > "${CUR}/props_full.txt" 2>&1 || true
    fi

    # 8. Timeline summary line (including logcat/pair_logcat/btsnoop health counters)
    ANIM_EXIT="$(getprop service.bootanim.exit 2>/dev/null || true)"
    HWSVC="$(getprop init.svc.hwservicemanager 2>/dev/null || true)"
    ZYG="$(getprop init.svc.zygote 2>/dev/null || true)"
    SF="$(getprop init.svc.surfaceflinger 2>/dev/null || true)"
    TZ="$(getprop vendor.tzdaemon 2>/dev/null || true)"
    SS_PID="$(pidof system_server 2>/dev/null || true)"
    NFC_PID="$(pidof com.google.android.nfc 2>/dev/null || true)"
    LC_SZ="$(stat -c%s "${CUR}/logcat_all.txt" 2>/dev/null || echo 0)"
    PL_LINES="$(wc -l < "${CUR}/pair_logcat.txt" 2>/dev/null | tr -d ' ' || echo 0)"
    HUNG_P="$(cat /proc/sys/kernel/hung_task_panic 2>/dev/null || echo '?')"
    HUNG_S="$(cat /proc/sys/kernel/hung_task_timeout_secs 2>/dev/null || echo '?')"
    BD_MAC="$(getprop persist.service.bdroid.bdaddr 2>/dev/null || true)"
    log_tl "tick=${TICK} boot=${BOOT_DONE:-0} anim_exit=${ANIM_EXIT:-0} hwsvc=${HWSVC:-?} tz=${TZ:-?} sf=${SF:-?} zygote=${ZYG:-?} ss_pid=${SS_PID:-none} nfc_pid=${NFC_PID:-none} hung=${HUNG_P}/${HUNG_S} bt_mac=${BD_MAC:-unset} lc_b=${LC_SZ} pair_l=${PL_LINES} btsnoop_b=${BTSNOOP_BYTES}"

    chmod -R 0666 "${CUR}"/*.txt "${CUR}"/btsnoop/* 2>/dev/null || true
    sync

    # Fast 4s cadence during boot, then 12s cadence after boot_completed to catch every pairing step
    if [ "$BOOT_DONE" = "1" ] && [ "$TICK" -gt 10 ]; then
        sleep 12
    else
        sleep 4
    fi
done
