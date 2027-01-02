#!/system/bin/sh
# Xiaomi Watch 6 (lingxi, HyperOS 4.0 / Android 15) Hardware Bring-Up & Boot Log Helper
# Runs from `on post-fs` in isolated permissive domain `u:r:gw_hyperos_bootlog:s0`
# while the rest of HyperOS 4.0 runs in SELinux Enforcing.
#
# Functions:
#   - Enables SM-L705F native 360-degree Zinitix virtual bezel (`bezel_enable,1`).
#   - Disables Samsung `scsc_wlan` Link Layer Statistics polling (`lls_disabled=1`,
#     `llslogs_disabled=1`) to eliminate Wi-Fi idle battery drain.
#   - Configures China-reachable NTP (`ntp.aliyun.com`) once SettingsProvider is ready.
#   - Captures early-boot dmesg, logcat, MiwearCPCBridge / PairingBeaconHandler logs,
#     tombstones, and pstore into `/cache/hyperos_boot_logs/latest/`.
#   - AUTO-EXITS cleanly once `sys.boot_completed=1` AND `device_provisioned=1`
#     (unless `/cache/hyperos_boot_logs/.enable_continuous` exists).
export PATH=/system/bin:/system/xbin:/vendor/bin:/sbin
umask 000

BASE="/cache/hyperos_boot_logs"
CUR="${BASE}/latest"
PREV="${BASE}/prev"
CONT_FLAG="${BASE}/.enable_continuous"

_w=0
while [ ! -d /cache ] && [ "$_w" -lt 20 ]; do
    sleep 0.5 2>/dev/null || sleep 1
    _w=$((_w + 1))
done

mkdir -p "$BASE" 2>/dev/null || true
chmod 0777 "$BASE" 2>/dev/null || true

# Boot-volatile tmpfs PID lock (NEVER put lockfile on /cache — /cache persists across reboots!)
LOCK="/dev/.gw_hyperos_bootlog.pid"
if [ -f "$LOCK" ]; then
    OLD_PID="$(cat "$LOCK" 2>/dev/null || true)"
    if [ -n "$OLD_PID" ] && [ "$OLD_PID" != "$$" ] && [ -r "/proc/${OLD_PID}/cmdline" ]; then
        if tr '\0' ' ' < "/proc/${OLD_PID}/cmdline" 2>/dev/null | grep -q "gw_hyperos_bootlog"; then
            exit 0
        fi
    fi
fi
echo "$$" > "$LOCK" 2>/dev/null || true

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

BEZEL_DONE_FLAG="/dev/.hyperos_bezel_enabled"
SCSC_POWER_DONE_FLAG="/dev/.hyperos_scsc_lls_disabled"
SETTINGS_DONE_FLAG="/dev/.hyperos_postboot_settings_done"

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

seed_setting_if_unset() {
    _ns="$1"
    _key="$2"
    _val="$3"
    _force="${4:-0}"
    _cur="$(/system/bin/settings get "$_ns" "$_key" 2>/dev/null | tr -d '\r\n' || true)"
    if [ "$_force" = "1" ] || [ -z "$_cur" ] || [ "$_cur" = "null" ]; then
        /system/bin/settings put "$_ns" "$_key" "$_val" 2>/dev/null || true
        return 0
    fi
    return 1
}

apply_post_boot_settings() {
    [ -f "$SETTINGS_DONE_FLAG" ] && return 0
    _prov="$(/system/bin/settings get global device_provisioned 2>/dev/null | tr -d '\r\n' || true)"
    case "$_prov" in
        0|1) ;;
        *) return 1 ;;
    esac

    # One-time migration marker on /cache so zero-wipe v0.1.7 -> v0.1.8 upgrades
    # enable SmartBrief, blur, auto-brightness, and wrist-tilt once without ever
    # clobbering subsequent user changes on later boots.
    _mig_flag="${BASE}/.v018_ux_migrated"
    _force_mig=0
    if [ ! -f "$_mig_flag" ]; then
        _force_mig=1
    fi

    if seed_setting_if_unset global ntp_server ntp.aliyun.com 0; then
        log_tl "ntp: defaulted global ntp_server=ntp.aliyun.com"
    fi

    # Fix GMT timezone stuck on fresh/v0.1.7 userdata
    _tz="$(getprop persist.sys.timezone 2>/dev/null | tr -d '\r\n' || true)"
    if [ -z "$_tz" ] || [ "$_tz" = "GMT" ] || [ "$_tz" = "UTC" ]; then
        setprop persist.sys.timezone Asia/Shanghai 2>/dev/null || true
        log_tl "tz: defaulted persist.sys.timezone=Asia/Shanghai (was ${_tz:-empty})"
    fi

    # SmartBrief (智能简报) — MiWearHome hides the page when these default to 0 without MCU
    seed_setting_if_unset global key_smart_assistant_main_switch 1 "$_force_mig" || true
    seed_setting_if_unset global key_smart_assistant_home_reminder_sw 1 "$_force_mig" || true
    seed_setting_if_unset global key_important_tip_switch 1 "$_force_mig" || true
    seed_setting_if_unset secure mcu.persist.smart_assistant.first_launch false "$_force_mig" || true

    # Background blur toggle for MiWearHome widget picker & SystemUI
    seed_setting_if_unset secure background_blur_enable 1 "$_force_mig" || true

    # Auto-brightness (SM-L705F STK31E15 Light) & comfortable initial level (instead of 240/255)
    seed_setting_if_unset system screen_brightness_mode 1 "$_force_mig" || true
    _br="$(/system/bin/settings get system screen_brightness 2>/dev/null | tr -d '\r\n' || true)"
    if [ -z "$_br" ] || [ "$_br" = "null" ] || { [ "$_force_mig" = "1" ] && [ "${_br:-0}" -ge 220 ] 2>/dev/null; }; then
        /system/bin/settings put system screen_brightness 100 2>/dev/null || true
    fi

    # MCU-exclusive AP-seeded UX defaults (raise-to-wake, touch-to-wake, haptics, media, unread dot)
    seed_setting_if_unset secure ambient_tilt_to_wake 1 "$_force_mig" || true
    seed_setting_if_unset secure ambient_touch_to_wake 1 0 || true
    seed_setting_if_unset secure mcu.persist.screen.wrist_tilt_enable 1 "$_force_mig" || true
    seed_setting_if_unset secure mcu.persist.screen.wrist_tilt_mode 0 0 || true
    seed_setting_if_unset secure mcu.persist.screen.wrist_tilt_duration 5000 0 || true
    seed_setting_if_unset system vibrate_on 1 0 || true
    seed_setting_if_unset system time_12_24 24 0 || true
    seed_setting_if_unset secure smart_illuminate_enabled 1 0 || true
    seed_setting_if_unset secure unread_notification_dot_indicator 1 0 || true
    seed_setting_if_unset secure mcu.persist.music_output_ap 1 0 || true
    seed_setting_if_unset secure mcu.persist.show_android_media 1 0 || true
    seed_setting_if_unset secure mcu.notify_unread_mcu 0 0 || true

    if [ "$_force_mig" = "1" ]; then
        touch "$_mig_flag" 2>/dev/null || true
        log_tl "ux: applied one-time v0.1.8 defaults (SmartBrief, blur, auto-brightness, wrist-tilt, Asia/Shanghai)"
    fi

    touch "$SETTINGS_DONE_FLAG" 2>/dev/null || true
    return 0
}

log_tl "=== gw_hyperos_bootlog started pid=$$ uid=$(id -u) ctx=$(cat /proc/self/attr/current 2>/dev/null | tr -d '\0') ==="
log_tl "ro.gw_port.version=$(getprop ro.gw_port.version) enforce=$(getenforce 2>/dev/null) model=$(getprop ro.product.model) device=$(getprop ro.product.device) mi_os=$(getprop ro.mi.os.version.name)"

if [ -d /sys/fs/pstore ]; then
    cp -f /sys/fs/pstore/* "${CUR}/pstore/" 2>/dev/null || true
fi

ensure_virtual_bezel || true
tune_scsc_wlan_power || true
dmesg > "${CUR}/dmesg_early.txt" 2>&1 || true
dmesg 2>&1 | grep -v "ACSD service is not available yet" > "${CUR}/dmesg_init.txt" 2>/dev/null || true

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

CPC_REGEX="DisplayOffload|DOHalAdapter|SetupWizardActivity|WizardEnterActivity|RescueParty|BluetoothSystemServer|MiwearCPCBridge|PairingBeaconHandler|McuSettingsStore|HealthSensorBridge|WearNotifHandler|MiWearManagerService|MediaOffloadService|ThermalManagerServiceImpl|MountErrorAlertService|TiltSensorListener|SmartBrief|MiWearSetupWizard|MiWearHome|WearServices|MiWatchFace|Bluetooth|bt_hci|bt_stack|GattServer|DisplayDeviceConfig|libnfc_nci|VINTF|vintf|AndroidRuntime|FATAL|SIGABRT|SIGSEGV"

# Snapshot only. Never include the companion bind key or watch/account identity.
snapshot_props() {
    getprop 2>/dev/null | grep -ivE '^\[(persist\.sys\.miwear\.(bind_key|bt_mac|did)|persist\.miwear_companion_user_id|persist\.device\.(did|psn)|persist\.service\.bdroid\.bdaddr|mcu\.ro\.factory\.mac_bt|ro\.(boot\.)?serialno)\]'
}

TICK=0
POST_BOOT_TICKS=0
while true; do
    TICK=$((TICK + 1))
    UP="$(cat /proc/uptime 2>/dev/null | awk '{print $1}' || echo '?')"

    ensure_virtual_bezel || true
    tune_scsc_wlan_power || true

    BOOT_DONE="$(getprop sys.boot_completed 2>/dev/null || true)"
    if [ "$BOOT_DONE" = "1" ]; then
        POST_BOOT_TICKS=$((POST_BOOT_TICKS + 1))
        apply_post_boot_settings || true
    fi

    dmesg > "${CUR}/dmesg_latest.txt" 2>&1 || true
    if [ "$TICK" -eq 2 ]; then
        dmesg 2>&1 | grep -v "ACSD service is not available yet" > "${CUR}/dmesg_tick2.txt" 2>/dev/null || true
    fi
    grep -E "avc:|init:|EROFS|verity|panic|watchdog|hung_task|died|killed|exited|hwservice|tzdaemon|binder|fatal|Fatal|crash|segfault|Abort|bezel" \
        "${CUR}/dmesg_latest.txt" > "${CUR}/dmesg_key.txt" 2>/dev/null || true

    /system/bin/logcat -d -b crash -v threadtime > "${CUR}/logcat_crash.txt" 2>&1 || true
    /system/bin/logcat -d -b main,system,crash -v threadtime 2>/dev/null | \
        grep -E "FATAL|AndroidRuntime|Watchdog|SystemServer|Zygote|ServiceManager|hwservicemanager|VINTF|vintf|SIGABRT|SIGSEGV|TOMBSTONE|PackageManager|Privapp|avc:|Exception|MiwearCPCBridge|PairingBeaconHandler|HealthSensorBridge" | \
        tail -n 400 > "${CUR}/logcat_errors.txt" 2>/dev/null || true

    {
        [ -f "${CUR}/logcat_all.txt" ] && tail -n 20000 "${CUR}/logcat_all.txt" 2>/dev/null | grep -iE "$CPC_REGEX" 2>/dev/null || true
    } > "${CUR}/cpc_pair_logcat.txt.tmp" 2>/dev/null || true
    mv -f "${CUR}/cpc_pair_logcat.txt.tmp" "${CUR}/cpc_pair_logcat.txt" 2>/dev/null || true

    SNAP="${CUR}/snapshot_latest.txt"
    {
        echo "=== HYPEROS 4.0 BOOT SNAPSHOT tick=${TICK} up=${UP}s enforce=$(getenforce 2>/dev/null) bezel=$([ -f "$BEZEL_DONE_FLAG" ] && echo 1 || echo 0) lls_off=$([ -f "$SCSC_POWER_DONE_FLAG" ] && echo 1 || echo 0) ==="
        df -h /cache /data 2>&1 || true
        snapshot_props | grep -E "^\[(init\.svc\.|sys\.boot|dev\.boot|service\.bootanim|hwservicemanager|vendor\.tzdaemon|ro\.gw_port|ro\.product\.|ro\.mi\.|ro\.miwear\.|persist\.miwear\.|persist\.sys\.miwear\.|ro\.khungtask|khungtask\.|bluetooth\.|persist\.bluetooth\.|persist\.adb|sys\.usb|qemu\.sf\.|ro\.sf\.|ro\.config\.density|ro\.surface_flinger\.supports_background_blur|persist\.sys\.timezone)" | sort || true
        ps -A -o PID,PPID,USER,S,RSS,NAME 2>&1 || ps -A 2>&1 || true
        /system/bin/service list 2>&1 | head -n 120 || true
    } > "${SNAP}.tmp" 2>&1
    mv -f "${SNAP}.tmp" "$SNAP" 2>/dev/null || true

    # Avoid running lshal --neat every 4s (triggers thousands of permissive AVCs that wrap dmesg).
    if [ "$TICK" -eq 3 ] || [ "$POST_BOOT_TICKS" -eq 1 ]; then
        /system/bin/lshal --neat 2>&1 | head -n 160 > "${CUR}/lshal_latest.txt" 2>&1 || true
    fi

    if [ -d /data/tombstones ]; then
        _cnt=0
        for tf in $(ls -t /data/tombstones/tombstone_* 2>/dev/null || true); do
            [ -f "$tf" ] || continue
            case "$(basename "$tf")" in *.pb) continue ;; esac
            bn="$(basename "$tf")"
            if [ ! -f "${CUR}/tombstones/${bn}" ]; then
                head -n 250 "$tf" > "${CUR}/tombstones/${bn}" 2>/dev/null || true
            fi
            _cnt=$((_cnt + 1))
            [ "$_cnt" -ge 4 ] && break
        done
    fi

    if [ "$TICK" -eq 2 ] || [ "$POST_BOOT_TICKS" -eq 1 ]; then
        snapshot_props > "${CUR}/props_full.txt" 2>&1 || true
    fi

    if [ "$POST_BOOT_TICKS" -eq 1 ]; then
        {
            echo "=== wm density & size ==="
            /system/bin/wm density 2>&1 || true
            /system/bin/wm size 2>&1 || true
            echo "=== display blur & density ==="
            /system/bin/dumpsys -t 3 display 2>/dev/null | grep -iE "density|blur|mBaseDisplayInfo|DisplayDeviceInfo" | head -n 40 || true
            echo "=== input devices (getevent -p) ==="
            /system/bin/getevent -p 2>&1 | head -n 120 || true
            echo "=== sensorservice list ==="
            /system/bin/dumpsys -t 3 sensorservice 2>/dev/null | head -n 120 || true
        } > "${CUR}/display_sensor_input.txt" 2>&1 || true
    fi

    PROV=""
    if [ "$BOOT_DONE" = "1" ]; then
        PROV="$(/system/bin/settings get global device_provisioned 2>/dev/null | tr -d '\r\n' || true)"
    fi
    # Bounded samples only. A launch intent or a persistent CPC flag is not OOBE.
    if [ "$BOOT_DONE" = "1" ] && [ "$PROV" != "1" ] && [ "$POST_BOOT_TICKS" -le 6 ]; then
        {
            echo "=== uptime=${UP} tick=${TICK} ==="
            /system/bin/dumpsys -t 3 window displays 2>/dev/null | grep -E 'mCurrentFocus=|mFocusedApp=' || true
            /system/bin/service list 2>/dev/null | grep -i 'displayoffload' || true
        } >> "${CUR}/oobe.txt" 2>/dev/null || true
    fi
    ANIM_EXIT="$(getprop service.bootanim.exit 2>/dev/null || true)"
    HAL_MAC="$(getprop persist.service.bdroid.bdaddr 2>/dev/null | tr a-f A-F)"
    MCU_MAC="$(getprop mcu.ro.factory.mac_bt 2>/dev/null | tr a-f A-F)"
    MAC_SYNC=pending
    if [ -n "$HAL_MAC" ] && [ -n "$MCU_MAC" ]; then
        MAC_SYNC=different
        [ "$HAL_MAC" = "$MCU_MAC" ] && MAC_SYNC=match
    fi
    CPC_RDY="$(getprop persist.miwear.config.cpc_ready 2>/dev/null || true)"
    SS_PID="$(pidof system_server 2>/dev/null || true)"
    # Distinguish the compatibility property from a successful in-process delivery (latch per PID).
    CPC_SENT=unknown
    if [ -n "$SS_PID" ]; then
        CPC_FLAG="/dev/.hyperos_cpc_delivered_${SS_PID}"
        if [ -f "$CPC_FLAG" ] || grep -Eq "[[:space:]]${SS_PID}[[:space:]]+[0-9]+ I MiwearCPCBridge: CPC upstream callback delivered" "${CUR}/logcat_all.txt" 2>/dev/null; then
            touch "$CPC_FLAG" 2>/dev/null || true
            CPC_SENT=observed
        fi
    fi
    log_tl "tick=${TICK} boot=${BOOT_DONE:-0} prov=${PROV:-?} anim_exit=${ANIM_EXIT:-0} cpc_ready=${CPC_RDY:-0} ss_pid=${SS_PID:-none} cpc_delivery=${CPC_SENT} mac_sync=${MAC_SYNC}"

    chmod -R 0666 "${CUR}"/*.txt 2>/dev/null || true

    if [ "$BOOT_DONE" = "1" ] && [ "$PROV" = "1" ] && [ ! -f "$CONT_FLAG" ]; then
        if [ "$POST_BOOT_TICKS" -ge 4 ]; then
            ensure_virtual_bezel || true
            log_tl "=== Provisioned boot settled; stopping background logcat and exiting cleanly ==="
            kill "$LOGCAT_PID" 2>/dev/null || true
            sync
            exit 0
        fi
    fi

    sync
    if [ "$BOOT_DONE" = "1" ] && [ "$TICK" -gt 10 ]; then
        sleep 12
    else
        sleep 4
    fi
done
