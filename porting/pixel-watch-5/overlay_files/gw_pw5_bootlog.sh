#!/system/bin/sh
# Pixel Watch 5 (Wear OS 7.1 / Android 17) Hardware Bring-Up & Boot Log Helper (v0.1.6)
# Runs from `on post-fs` (right after /cache is mounted) in isolated permissive domain
# `u:r:gw_pw5_bootlog:s0` while keeping the rest of Android 17 in SELinux Enforcing.
#
# v0.1.6 upgrades (Battery, Smoothness, Virtual Bezel, Always-On Wi-Fi):
#   - Enables SM-L705F native 360-degree Zinitix virtual bezel (`bezel_enable,1` -> `/sys/class/sec/tsp/cmd`)
#     and verifies `cmd_result` contains `OK`.
#   - Disables Samsung `scsc_wlan` Link Layer Statistics firmware polling (`lls_disabled=1`,
#     `llslogs_disabled=1`) with verified readback to cut Wi-Fi idle power drain.
#   - Applies default post-boot Wear OS settings once when unset:
#       * `cw_disable_wifimediator=1` (disables WearWifiMediator 53s idle radio teardown)
#       * `captive_portal_mode=1` (ensures unvalidated Wi-Fi isn't AVOIDed while paired with
#         `gw_wifi_keepalive` so `COMPANION_PROXY` remains Active Default Network for Google)
#       * `ntp_server=ntp.aliyun.com` (prevents NetworkTimeUpdateService timeout wakelocks)
#   - AUTO-EXITS cleanly once `sys.boot_completed=1` AND `device_provisioned=1` (after capturing 1 final
#     snapshot and stopping background logcat), eliminating the v0.1.5 12s wakelock/eMMC-sync storm that
#     kept the watch awake 54% of screen-off time!
#   - To re-enable continuous logging for crash/pairing debugging, run:
#       touch /cache/pw5_boot_logs/.enable_continuous
export PATH=/system/bin:/system/xbin:/vendor/bin:/sbin
umask 000

BASE="/cache/pw5_boot_logs"
CUR="${BASE}/latest"
PREV="${BASE}/prev"
CONT_FLAG="${BASE}/.enable_continuous"

# Wait briefly if /cache is still mounting (up to 10s)
_w=0
while [ ! -d /cache ] && [ "$_w" -lt 20 ]; do
    sleep 0.5 2>/dev/null || sleep 1
    _w=$((_w + 1))
done

mkdir -p "$BASE" 2>/dev/null || true
chmod 0777 "$BASE" 2>/dev/null || true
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

BEZEL_DONE_FLAG="/dev/.pw5_bezel_enabled"
SCSC_POWER_DONE_FLAG="/dev/.pw5_scsc_lls_disabled"
SETTINGS_DONE_FLAG="/dev/.pw5_postboot_settings_done"

ensure_virtual_bezel() {
    [ -f "$BEZEL_DONE_FLAG" ] && return 0
    if [ -e /sys/class/sec/tsp/cmd ]; then
        echo "bezel_enable,1" > /sys/class/sec/tsp/cmd 2>/dev/null || true
        _res="$(cat /sys/class/sec/tsp/cmd_result 2>/dev/null | tr -d '\r\n' || true)"
        if echo "$_res" | grep -qi "OK"; then
            log_tl "bezel: enabled Zinitix 360 virtual bezel (${_res})"
            touch "$BEZEL_DONE_FLAG" 2>/dev/null || true
            return 0
        fi
    fi
    return 1
}

tune_scsc_wlan_power() {
    [ -f "$SCSC_POWER_DONE_FLAG" ] && return 0
    [ -d /sys/module/scsc_wlan/parameters ] || return 1
    _ok=1
    for _p in /sys/module/scsc_wlan/parameters/lls_disabled /sys/module/scsc_wlan/parameters/llslogs_disabled; do
        if [ -e "$_p" ]; then
            echo 1 > "$_p" 2>/dev/null || _ok=0
            _val="$(cat "$_p" 2>/dev/null | tr -d '\r\n ' || true)"
            if [ "$_val" != "1" ] && [ "$_val" != "Y" ]; then
                _ok=0
            fi
        else
            _ok=0
        fi
    done
    if [ "$_ok" = "1" ]; then
        log_tl "scsc_wlan: disabled LLS firmware polling (lls_disabled=1, llslogs_disabled=1)"
        touch "$SCSC_POWER_DONE_FLAG" 2>/dev/null || true
        return 0
    fi
    return 1
}

apply_post_boot_settings() {
    [ -f "$SETTINGS_DONE_FLAG" ] && return 0
    # Wait until SettingsProvider is responsive
    _prov="$(/system/bin/settings get global device_provisioned 2>/dev/null | tr -d '\r\n' || true)"
    case "$_prov" in
        0|1) ;;
        *) return 1 ;;
    esac

    # Keep Wi-Fi always connected by default (only set if unset, so user can manually set 0 anytime)
    _wm="$(/system/bin/settings get global cw_disable_wifimediator 2>/dev/null | tr -d '\r\n' || true)"
    if [ -z "$_wm" ] || [ "$_wm" = "null" ]; then
        /system/bin/settings put global cw_disable_wifimediator 1 2>/dev/null || true
        log_tl "wifi: defaulted global cw_disable_wifimediator=1 (always-on Wi-Fi)"
    fi

    # Keep captive_portal_mode=1 (PROMPT) rather than 2 (AVOID) so direct mainland Wi-Fi stays up
    # under gw_wifi_keepalive while COMPANION_PROXY (phone VPN) stays Active Default Network.
    _cpm="$(/system/bin/settings get global captive_portal_mode 2>/dev/null | tr -d '\r\n' || true)"
    if [ -z "$_cpm" ] || [ "$_cpm" = "null" ] || [ "$_cpm" = "2" ]; then
        /system/bin/settings put global captive_portal_mode 1 2>/dev/null || true
        log_tl "wifi: ensured global captive_portal_mode=1 (was ${_cpm:-unset})"
    fi

    # Set reachable NTP server if unset (avoids NetworkTimeUpdateService timeout wakelocks)
    _ntp="$(/system/bin/settings get global ntp_server 2>/dev/null | tr -d '\r\n' || true)"
    if [ -z "$_ntp" ] || [ "$_ntp" = "null" ]; then
        /system/bin/settings put global ntp_server ntp.aliyun.com 2>/dev/null || true
        log_tl "ntp: defaulted global ntp_server=ntp.aliyun.com"
    fi

    touch "$SETTINGS_DONE_FLAG" 2>/dev/null || true
    return 0
}

log_tl "=== gw_pw5_bootlog started pid=$$ uid=$(id -u) ctx=$(cat /proc/self/attr/current 2>/dev/null | tr -d '\0') ==="
log_tl "ro.gw_port.version=$(getprop ro.gw_port.version) enforce=$(getenforce 2>/dev/null) sku=$(getprop ro.boot.product.hardware.sku) dev=$(getprop ro.product.device) prod_dev=$(getprop ro.product.product.device)"
_mmac_pkg="$(grep -c '<package' /vendor/etc/selinux/vendor_mac_permissions.xml 2>/dev/null || echo '?')"
_mmac_mnt="$(grep 'vendor_mac_permissions' /proc/mounts 2>/dev/null || echo 'not_mounted')"
log_tl "vendor_mac_permissions pkg_tags=${_mmac_pkg} mount=${_mmac_mnt}"
_nfc_dup="$(grep -cE '^(DEFAULT_ROUTE|DEFAULT_ISODEP_ROUTE|DEFAULT_OFFHOST_ROUTE)=' /product/etc/libnfc-nci.conf 2>/dev/null || echo '?')"
_nfc_mnt="$(grep 'libnfc-nci.conf' /proc/mounts 2>/dev/null || echo 'not_mounted')"
log_tl "libnfc-nci dup_keys=${_nfc_dup} mount=${_nfc_mnt}"
log_tl "bt_cod=$(getprop bluetooth.device.class_of_device) bt_pid=$(getprop bluetooth.device_id.product_id) fastpair=$(getprop ro.oem.fastpair_id) comp_pkg=$(getprop ro.oem.companion_package) btsnoop=$(getprop persist.bluetooth.btsnooplogmode) bqr=$(getprop persist.bluetooth.bqr.event_mask) hfp=$(getprop bluetooth.hfp.version.config) opp=$(getprop bluetooth.profile.opp.enabled)"
log_tl "khungtask_ro=$(getprop ro.khungtask.enable) khungtask=$(getprop khungtask.enable) hung_panic=$(cat /proc/sys/kernel/hung_task_panic 2>/dev/null || echo ?) hung_sec=$(cat /proc/sys/kernel/hung_task_timeout_secs 2>/dev/null || echo ?) bdaddr_path=$(getprop ro.bt.bdaddr_path) bdaddr_persist=$(getprop persist.service.bdroid.bdaddr)"
log_tl "sf_app_off=$(getprop ro.surface_flinger.vsync_event_phase_offset_ns) sf_off=$(getprop ro.surface_flinger.vsync_sf_event_phase_offset_ns) sf_latch=$(getprop debug.sf.latch_unsignaled)"

# Capture any prior kernel panic/ramoops from /sys/fs/pstore
if [ -d /sys/fs/pstore ]; then
    cp -f /sys/fs/pstore/* "${CUR}/pstore/" 2>/dev/null || true
fi

# Apply early hardware bring-up tunings right away (will retry in loop if sysfs probes later)
ensure_virtual_bezel || true
tune_scsc_wlan_power || true

# Initial kernel dmesg dump
dmesg > "${CUR}/dmesg_early.txt" 2>&1 || true

# Start boot logcat writer in background (stopped automatically once provisioned & booted unless .enable_continuous)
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
log_tl "Spawned boot logcat pid=${LOGCAT_PID}"

PAIR_REGEX="SetupWizard|WizardManager|FastPair|Pairing|WearBluetooth|Companion|Wear_Connection|Wear_Control|Bluetooth|bt_btif|bt_bta|bt_btm|bt_sdp|bt_l2c|bt_rfcomm|bt_hci|bt_shim|bt_stack|GattServer|BtGatt|Advertise|Checkin|OemSetup|WCS|WearableService|sysproxy|KeyAttestation|KeyMint|KeyStore|libnfc_nci|NfcService|AndroidRuntime|FATAL|Exception|CDM_|GoogleAuth|Fido|GmsClient|StatusActivity|AdvertisingActivity|PostPair|WearSetup|cw_pairing|device_provisioned|AccountManager|wpa_supplicant|WifiClientMode|Fitbit|DisplayDeviceConfig"

TICK=0
POST_BOOT_TICKS=0
while true; do
    TICK=$((TICK + 1))
    UP="$(cat /proc/uptime 2>/dev/null | awk '{print $1}' || echo '?')"

    # Retry hardware/Wi-Fi/settings tunings until each succeeds once per boot
    ensure_virtual_bezel || true
    tune_scsc_wlan_power || true

    BOOT_DONE="$(getprop sys.boot_completed 2>/dev/null || true)"
    if [ "$BOOT_DONE" = "1" ]; then
        POST_BOOT_TICKS=$((POST_BOOT_TICKS + 1))
        apply_post_boot_settings || true
    fi

    # 1. Full dmesg + filtered key kernel/AVC/init errors
    dmesg > "${CUR}/dmesg_latest.txt" 2>&1 || true
    grep -E "avc:|init:|EROFS|verity|panic|watchdog|hung_task|died|killed|exited|hwservice|tzdaemon|binder|fatal|Fatal|crash|segfault|Abort|untracked|reboot|bezel" \
        "${CUR}/dmesg_latest.txt" > "${CUR}/dmesg_key.txt" 2>/dev/null || true

    # 2. Copy Bluetooth raw HCI btsnoop logs only if btsnoop logging is active (cap 12 MiB/file)
    BTSNOOP_BYTES=0
    if [ -d /data/misc/bluetooth/logs ] && [ "$(getprop persist.bluetooth.btsnooplogmode 2>/dev/null || true)" = "full" ]; then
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
        grep -E "FATAL|AndroidRuntime|Watchdog|SystemServer|Zygote|ServiceManager|hwservicemanager|VINTF|vintf|SIGABRT|SIGSEGV|TOMBSTONE|PackageManager|OverlayConfig|Privapp|avc:|Failed to|Cannot |Exception|DisplayDeviceConfig" | \
        tail -n 400 > "${CUR}/logcat_errors.txt" 2>/dev/null || true

    # 4. Bounded tag+message pair_logcat.txt extraction
    {
        [ -f "${CUR}/logcat_all.txt" ] && tail -n 25000 "${CUR}/logcat_all.txt" 2>/dev/null | grep -iE "$PAIR_REGEX" 2>/dev/null || true
    } > "${CUR}/pair_logcat.txt.tmp" 2>/dev/null || true
    mv -f "${CUR}/pair_logcat.txt.tmp" "${CUR}/pair_logcat.txt" 2>/dev/null || true

    # 5. Compact live snapshot + dedicated post-boot dumpsys_pairing.txt
    SNAP="${CUR}/snapshot_latest.txt"
    {
        echo "=== PW5 BOOT SNAPSHOT tick=${TICK} up=${UP}s enforce=$(getenforce 2>/dev/null) hung_panic=$(cat /proc/sys/kernel/hung_task_panic 2>/dev/null || echo ?) hung_sec=$(cat /proc/sys/kernel/hung_task_timeout_secs 2>/dev/null || echo ?) bezel_done=$([ -f "$BEZEL_DONE_FLAG" ] && echo 1 || echo 0) scsc_lls_done=$([ -f "$SCSC_POWER_DONE_FLAG" ] && echo 1 || echo 0) ==="
        echo "--- df ---"
        df -h /cache /data 2>&1 || true
        echo "--- key props ---"
        getprop 2>/dev/null | grep -E "^\[(init\.svc\.|sys\.boot|dev\.boot|service\.bootanim|hwservicemanager|vendor\.tzdaemon|vendor\.TEEGRIS|ro\.gw_port|ro\.boot\.|ro\.oem\.|ro\.bt\.|ro\.product\.|ro\.khungtask|khungtask\.|ro\.surface_flinger\.|debug\.sf\.|persist\.service\.bdroid|bluetooth\.|persist\.bluetooth\.|persist\.logd|vold\.|sys\.usb|persist\.adb|apexd\.|ro\.crypto)" | sort || true
        echo "--- tsp bezel & scsc_wlan ---"
        cat /sys/class/sec/tsp/cmd_result 2>&1 || true
        echo "lls_disabled=$(cat /sys/module/scsc_wlan/parameters/lls_disabled 2>/dev/null || echo ?) llslogs_disabled=$(cat /sys/module/scsc_wlan/parameters/llslogs_disabled 2>/dev/null || echo ?)"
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

    PROV=""
    if [ "$BOOT_DONE" = "1" ]; then
        PROV="$(/system/bin/settings get global device_provisioned 2>/dev/null | tr -d '\r\n' || true)"
        DP="${CUR}/dumpsys_pairing.txt"
        {
            echo "=== PW5 PAIRING DUMPSYS tick=${TICK} up=${UP}s provisioned=${PROV:-?} ==="
            echo "--- settings global (key) ---"
            /system/bin/settings list global 2>&1 | grep -iE "device_provisioned|setup|companion|wear|bluetooth|wifi|proxy|adb|oobe|pair|checkin|ble|ntp|captive" | head -n 120 || true
            echo "--- settings secure (key) ---"
            /system/bin/settings list secure 2>&1 | grep -iE "user_setup|setup|companion|wear|bluetooth|pair|android_id|location|nfc" | head -n 120 || true
            echo "--- dumpsys display (DisplayDeviceConfig) ---"
            /system/bin/dumpsys display 2>&1 | grep -E "mLoadedFrom=|mAutoBrightnessDisabledReason|mLightSensor=|mUseSoftwareAutoBrightnessConfig|mBrightnessLevelsMap=" | head -n 30 || true
            echo "--- dumpsys bluetooth_manager (head 200) ---"
            /system/bin/dumpsys bluetooth_manager 2>&1 | head -n 200 || true
            echo "--- dumpsys connectivity (head 100) ---"
            /system/bin/dumpsys connectivity 2>&1 | head -n 100 || true
            echo "--- dumpsys nfc (head 80) ---"
            /system/bin/dumpsys nfc 2>&1 | head -n 80 || true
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

    # 7. Save full getprop once at tick 2 and first post-boot tick
    if [ "$TICK" -eq 2 ] || [ "$POST_BOOT_TICKS" -eq 1 ]; then
        getprop > "${CUR}/props_full.txt" 2>&1 || true
    fi

    # 8. Timeline summary line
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
    BZ_OK="$([ -f "$BEZEL_DONE_FLAG" ] && echo 1 || echo 0)"
    LLS_OK="$([ -f "$SCSC_POWER_DONE_FLAG" ] && echo 1 || echo 0)"
    log_tl "tick=${TICK} boot=${BOOT_DONE:-0} prov=${PROV:-?} anim_exit=${ANIM_EXIT:-0} hwsvc=${HWSVC:-?} tz=${TZ:-?} sf=${SF:-?} zygote=${ZYG:-?} ss_pid=${SS_PID:-none} nfc_pid=${NFC_PID:-none} hung=${HUNG_P}/${HUNG_S} bezel=${BZ_OK} lls_off=${LLS_OK} bt_mac=${BD_MAC:-unset} lc_b=${LC_SZ} pair_l=${PL_LINES} btsnoop_b=${BTSNOOP_BYTES}"

    chmod -R 0666 "${CUR}"/*.txt "${CUR}"/btsnoop/* 2>/dev/null || true

    # Auto-exit cleanly on normal provisioned boots once tunings settle (or after 4 post-boot ticks ~20s),
    # stopping background logcat so normal usage has ZERO periodic wakeups / I/O / battery drain.
    if [ "$BOOT_DONE" = "1" ] && [ "$PROV" = "1" ] && [ ! -f "$CONT_FLAG" ]; then
        _all_tuned=0
        if [ -f "$BEZEL_DONE_FLAG" ] && [ -f "$SCSC_POWER_DONE_FLAG" ] && [ -f "$SETTINGS_DONE_FLAG" ]; then
            _all_tuned=1
        fi
        if [ "$_all_tuned" = "1" ] || [ "$POST_BOOT_TICKS" -ge 5 ]; then
            # Final bezel re-assertion right after system_server & input settle
            if [ ! -f "$BEZEL_DONE_FLAG" ]; then
                ensure_virtual_bezel || true
            fi
            log_tl "=== Provisioned boot settled (bezel=${BZ_OK} lls_off=${LLS_OK} settings=$([ -f "$SETTINGS_DONE_FLAG" ] && echo 1 || echo 0)); stopping background logcat and exiting cleanly to save battery ==="
            kill "$LOGCAT_PID" 2>/dev/null || true
            sync
            exit 0
        fi
    fi

    # Only sync during early boot / unprovisioned OOBE / opt-in continuous mode
    sync

    if [ "$BOOT_DONE" = "1" ] && [ "$TICK" -gt 10 ]; then
        sleep 12
    else
        sleep 4
    fi
done
