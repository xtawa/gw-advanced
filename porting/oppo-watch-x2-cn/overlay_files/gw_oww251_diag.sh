#!/system/bin/sh
# OWW251 on SM-L705F Stage-1 Early Boot Diagnostics & Wi-Fi ADB (:5555) Watchdog
# Writes persistent snapshots to /cache/oww251_boot.log and /cache/oww251_logcat.log
# so boot failures can be diagnosed immediately after rebooting to stock / TWRP.

LOG="/cache/oww251_boot.log"
LOGCAT="/cache/oww251_logcat.log"

# Retain the last boot's active log and its most recent rotated segment.
# Keep bounded one-boot retention; never silently delete recent pieces if a rename fails.
# BEGIN GW_A319_TESTABLE_LOG_ROTATION
rotate_previous_logs() {
    rotation_ok=1
    [ -f "$LOG" ] && { mv "$LOG" "${LOG}.prev" 2>/dev/null || rotation_ok=0; }
    if [ -f "$LOGCAT" ]; then
        if mv "$LOGCAT" "${LOGCAT}.prev" 2>/dev/null; then
            if [ -f "${LOGCAT}.1" ]; then
                mv "${LOGCAT}.1" "${LOGCAT}.prev.1" 2>/dev/null || rotation_ok=0
            else
                # Old .prev.1 no longer belongs to the new .prev.
                rm -f "${LOGCAT}.prev.1" 2>/dev/null || rotation_ok=0
            fi
        else
            rotation_ok=0
        fi
    elif [ -f "${LOGCAT}.1" ]; then
        # Interrupted boot with a rotated segment but no active file.
        # Keep it, rather than erase recent failure evidence.
        rotation_ok=0
    fi
    if [ "$rotation_ok" = 1 ]; then
        # As before, drop older rotations only after preserving newest segment.
        rm -f "${LOGCAT}".[0-9] "${LOGCAT}".[0-9][0-9] 2>/dev/null || rotation_ok=0
    fi
    if [ "$rotation_ok" != 1 ]; then
        echo "WARN: log rotation incomplete; retained recent files (boot boundaries may overlap)" >> "$LOG"
    fi
}
# END GW_A319_TESTABLE_LOG_ROTATION
rotate_previous_logs

log_hdr() {
    {
        echo ""
        echo "============================================================"
        echo "[$(cat /proc/uptime 2>/dev/null || echo 0)] $1"
        echo "============================================================"
    } >> "$LOG"
}

# Only enable heavy continuous /cache logcat + HeyTap verbose assert/OAF logging when
# explicitly requested via `touch /cache/.gw_want_boot_logcat` (saves major standby power
# & flash wear on daily boots; WatchLogRecorder provides on-demand session capture).
if [ -f /cache/.gw_want_boot_logcat ]; then
    setprop persist.sys.assert.panic true 2>/dev/null || true
    setprop persist.sys.assert.enable true 2>/dev/null || true
    setprop persist.sys.oaflog.enable true 2>/dev/null || true
else
    setprop persist.sys.assert.panic false 2>/dev/null || true
    setprop persist.sys.assert.enable false 2>/dev/null || true
    setprop persist.sys.oaflog.enable false 2>/dev/null || true
fi

# Size continuous background logcat recorder to <= ~60% of /cache free space
# Target: logcat -G 16M, -r 8192 -n 8 (~64 MiB rotated, 72 MiB max incl. active file)
CACHE_FREE_KB="$(df -Pk /cache 2>/dev/null | awk 'NR==2 {print $4}' || true)"
case "${CACHE_FREE_KB:-}" in
    ''|*[!0-9]*)
        CACHE_FREE_KB="$(stat -f -c '%a %S' /cache 2>/dev/null | awk 'NF==2 && $1 ~ /^[0-9]+$/ && $2 ~ /^[0-9]+$/ {print int(($1 * $2) / 1024)}' || true)"
        ;;
esac
CACHE_FREE_KNOWN=1
case "${CACHE_FREE_KB:-}" in
    ''|*[!0-9]*) CACHE_FREE_KNOWN=0; CACHE_FREE_KB=0 ;;
esac

# BEGIN GW_A319_TESTABLE_LOG_BUDGET
choose_logcat_budget() {
    known="$1"
    free_kb="$2"
    CACHE_BUDGET_KB=0
    LOGCAT_R=1024
    LOGCAT_N=1
    LOGCAT_PERSIST_OK=1
    if [ "$known" = "1" ]; then
        # Compute 60% without overflowing an intermediate free*60.
        CACHE_BUDGET_KB=$((free_kb / 100 * 60 + free_kb % 100 * 60 / 100))
        if [ "$CACHE_BUDGET_KB" -lt 2 ]; then
            # No room even for two minimum 1 KiB file segments.
            # The Android logd buffers/audit remain enabled.
            LOGCAT_PERSIST_OK=0
            LOGCAT_R=0
        elif [ "$CACHE_BUDGET_KB" -lt 12288 ]; then
            LOGCAT_N=1
            LOGCAT_R=$((CACHE_BUDGET_KB / 2))
            [ "$LOGCAT_R" -le 4096 ] || LOGCAT_R=4096
        else
            FIT_N8=$((CACHE_BUDGET_KB / 8192 - 1))
            if [ "$FIT_N8" -ge 2 ]; then
                LOGCAT_R=8192
                LOGCAT_N="$FIT_N8"
            else
                LOGCAT_R=4096
                LOGCAT_N=$((CACHE_BUDGET_KB / 4096 - 1))
            fi
            [ "$LOGCAT_N" -le 8 ] || LOGCAT_N=8
        fi
    fi
}
# END GW_A319_TESTABLE_LOG_BUDGET
choose_logcat_budget "$CACHE_FREE_KNOWN" "$CACHE_FREE_KB"

log_hdr "LOGCAT RECORDER CONFIG"
echo "cache_free_known=${CACHE_FREE_KNOWN} cache_free_kb=${CACHE_FREE_KB} budget_60pct_kb=${CACHE_BUDGET_KB} chosen_r=${LOGCAT_R} chosen_n=${LOGCAT_N} max_total_kb=$(((LOGCAT_N + 1) * LOGCAT_R)) persist_ok=${LOGCAT_PERSIST_OK} opt_in=$( [ -f /cache/.gw_want_boot_logcat ] && echo 1 || echo 0 )" >> "$LOG"

# Keep platform logd lean (2M) on daily boots; expand to 16M + /cache recorder only when opted in.
if [ -x /system/bin/logcat ]; then
    if [ -f /cache/.gw_want_boot_logcat ]; then
        /system/bin/logcat -G 16M >/dev/null 2>&1 || true
        if [ "$LOGCAT_PERSIST_OK" = "1" ]; then
            /system/bin/logcat -b all -v threadtime -f "$LOGCAT" -r "$LOGCAT_R" -n "$LOGCAT_N" >/dev/null 2>&1 &
        else
            echo "WARN: extra cache log copy unavailable: insufficient space; platform logging retained" >> "$LOG"
        fi
    else
        /system/bin/logcat -G 2M >/dev/null 2>&1 || true
    fi
fi

# Auto-start built-in pairing full-chain log recorder (high-retention multi-boot rotating
# /data/local/tmp/gw_pair_logs; opt out anytime via `gw_pair_log_recorder.sh disable`).
if [ -x /system/bin/gw_pair_log_recorder.sh ]; then
    /system/bin/sh /system/bin/gw_pair_log_recorder.sh --auto >/dev/null 2>&1 || true
fi

ensure_adb_5555() {
    setprop persist.adb.tcp.port 5555 2>/dev/null || true
    setprop service.adb.tcp.port 5555 2>/dev/null || true
    setprop persist.sys.usb.config adb 2>/dev/null || true
    setprop sys.usb.config adb 2>/dev/null || true
    # Port 5555 in hex = 15B3
    if ! grep -qi ":15B3 " /proc/net/tcp /proc/net/tcp6 2>/dev/null; then
        start adbd 2>/dev/null || true
    fi
}

snapshot() {
    tag="$1"
    log_hdr "SNAPSHOT: $tag"
    {
        echo "--- uname / selinux / props ---"
        uname -a 2>&1 || true
        echo "getenforce=$(getenforce 2>&1 || true)"
        for p in \
            ro.gw_port.donor ro.gw_port.version ro.gw_port.patch ro.hardware ro.boot.hardware \
            ro.oppo.salemode.state ro.vndk.version ro.apex.updatable \
            ro.adb.secure ro.debuggable service.adb.tcp.port persist.adb.tcp.port \
            sys.usb.config sys.usb.state sys.use_memfd \
            persist.sys.oaf.support persist.sys.oaflog.enable \
            persist.sys.assert.panic persist.sys.assert.enable \
            persist.bluetooth.a2dp_offload.disabled persist.bluetooth.bluetooth_audio_hal.disabled \
            ro.crypto.state ro.crypto.type \
            ro.crypto.dm_default_key.options_format.version ro.crypto.set_dun \
            apexd.status vold.post_fs_data_done sys.boot_completed \
            vendor.system_dlkm.modules.ready vendor.vendor_dlkm.modules.ready hwservicemanager.ready \
            init.svc.hwservicemanager init.svc.servicemanager init.svc.vold \
            init.svc.adbd init.svc.surfaceflinger init.svc.bootanim init.svc.zygote \
            init.svc.audioserver init.svc.wificond init.svc.wlbtd \
            init.svc.vendor.gralloc-v1 init.svc.vendor.hwcomposer-3 \
            init.svc.vendor.sensors-hal-multihal init.svc.vendor.audio-hal \
            init.svc.vendor.wifi_hal_legacy init.svc.wpa_supplicant \
            init.svc.vendor.bluetooth-1-0 init.svc.vendor.gnss-2-1 \
            init.svc.sec-vibrator-aidl init.svc.vendor.light-samsung \
            init.svc.vendor.gatekeeper-default init.svc.vendor.nfc_hal_service \
            init.svc.vendor.samsung.power-default \
            init.svc.oww_keymaster_soft init.svc.oww_allocator_bridge \
            init.svc.oww_composer_bridge init.svc.oww_health_bridge init.svc.oww_dcc_stub \
            init.svc.oww_sensors_bridge init.svc.oww_audio_bridge \
            init.svc.oww_wifi_bridge init.svc.oww_supplicant_bridge \
            init.svc.oww_light_bridge init.svc.oww_gatekeeper_bridge \
            init.svc.oww_nfc_bridge init.svc.oww_thermal_bridge; do
            printf "  %s=%s\n" "$p" "$(getprop "$p" 2>/dev/null)"
        done

        echo "--- Reserve Apps / BakaSU / ANCS ---"
        echo "data_app_dirs=$(ls -1 /data/app 2>/dev/null | wc -l || echo 0) sentinel=$(cat /data/system/.gw_reserve_seeded 2>/dev/null || echo none)"
        ls -la /data/adb/ksud /system/etc/bakasu 2>&1 || true
        echo "bakasu_pkg=$(/system/bin/cmd package path com.resukisu.resukisu 2>/dev/null | tr -d '\r\n' || true)"
        echo "ancs_connect=$(/system/bin/cmd settings get global ancs_connect 2>/dev/null | tr -d '\r\n' || true)"
        [ -f /cache/oww251_reserve_seed.log ] && tail -n 10 /cache/oww251_reserve_seed.log 2>&1 || true

        echo "--- DRM / Backlight / Power / NFC / APEX / Input / WiFi & BT ---"
        ls -la /dev/dri /sys/class/drm /sys/class/backlight/panel /apex /system/lib/modules 2>&1 || true
        echo "backlight_brightness=$(cat /sys/class/backlight/panel/brightness 2>&1 || true) battery_lcd=$(cat /sys/class/power_supply/battery/lcd 2>&1 || true) siop_level=$(cat /sys/class/power_supply/battery/siop_level 2>&1 || true) policy4_max=$(cat /sys/devices/system/cpu/cpufreq/policy4/scaling_max_freq 2>&1 || true) nfc_pvdd=$(cat /sys/class/nfc_sec/pvdd 2>&1 || true)"
        echo "sim_state=$(getprop gsm.sim.state 2>/dev/null) op_alpha=$(getprop gsm.operator.alpha 2>/dev/null) rild=$(getprop init.svc.ril-daemon 2>/dev/null) cbd=$(getprop init.svc.cpboot-daemon 2>/dev/null) baseband_ws=$(grep -iE 'cpif|mif|umts|ril|modem' /sys/kernel/debug/wakeup_sources /d/wakeup_sources 2>/dev/null | head -n 5 | tr '\n' ';' || true)"
        lsmod 2>&1 | grep -iE "rfkill|cfg80211|scsc" || true
        grep -E "^(Name|Address) = " /data/misc/bluedroid/bt_config.conf 2>/dev/null || true

        echo "--- TCP 5555 (0x15B3) listening sockets & net ---"
        grep -i "15B3" /proc/net/tcp /proc/net/tcp6 2>&1 || echo "(port 5555 not listening yet)"
        ip addr 2>&1 || true

        echo "--- Key processes ---"
        ps -A 2>&1 | grep -E "PID|init|vold|apexd|servicemanager|adbd|surfaceflinger|bootanim|zygote|system_server|gralloc|allocator|composer|keymaster|health|dcc|sensor|audio|wifi|wpa|wlbtd|light|gatekeeper|nfc|thermal|bluetooth|gnss|vibrator|Hey" || true

        echo "--- Binder services ---"
        service list 2>&1 | grep -iE "SurfaceFlinger|allocator|dcc|deamonserver|power|vibrator|light|battery|sensor|audio|wifi|supplicant|gatekeeper|nfc|window|activity" | head -n 60 || true

        echo "--- SurfaceFlinger summary ---"
        dumpsys SurfaceFlinger --list 2>&1 | head -n 40 || true

        echo "--- Tombstones ---"
        ls -lt /data/tombstones 2>&1 | head -n 10 || true
        newest="$(ls -t /data/tombstones/tombstone_* 2>/dev/null | head -n 1)"
        if [ -n "$newest" ] && [ -f "$newest" ]; then
            echo "--- Newest tombstone: $newest (head 60) ---"
            head -n 60 "$newest" 2>&1 || true
        fi

        echo "--- dmesg tail (120 lines) ---"
        dmesg 2>&1 | tail -n 120 || true
    } >> "$LOG"
    sync 2>/dev/null || true
}

OOBE_LOCK_DIR="/dev/.oww251_oobe_lock"
OOBE_DONE_FLAG="/dev/.oww251_oobe_done"
VIB_DONE_FLAG="/dev/.oww251_vib_synced"
LAST_VIB_LEVEL=""
NFC_DONE_FLAG="/dev/.oww251_nfc_disabled"
WIFI_MODS_FLAG="/dev/.oww251_wifi_mods_checked"
BAKASU_DONE_FLAG="/dev/.oww251_bakasu_checked"
BAKASU_LOCK_DIR="/dev/.oww251_bakasu_lock"
MT_DONE_FLAG="/dev/.oww251_mt_checked"
MT_LOCK_DIR="/dev/.oww251_mt_lock"
BACK_DONE_FLAG="/dev/.oww251_watchback_checked"
BACK_LOCK_DIR="/dev/.oww251_watchback_lock"
BEZEL_APP_DONE_FLAG="/dev/.oww251_watchbezel_checked"
BEZEL_APP_LOCK_DIR="/dev/.oww251_watchbezel_lock"
LOGREC_APP_DONE_FLAG="/dev/.oww251_watchlogrec_checked"
LOGREC_APP_LOCK_DIR="/dev/.oww251_watchlogrec_lock"
ENGMENU_APP_DONE_FLAG="/dev/.oww251_watchengmenu_checked"
ENGMENU_APP_LOCK_DIR="/dev/.oww251_watchengmenu_lock"
PHOTOPICKER_APP_DONE_FLAG="/dev/.oww251_watchphotopicker_checked"
PHOTOPICKER_APP_LOCK_DIR="/dev/.oww251_watchphotopicker_lock"
KEYREMAP_APP_DONE_FLAG="/dev/.oww251_watchkeyremap_checked"
KEYREMAP_APP_LOCK_DIR="/dev/.oww251_watchkeyremap_lock"
MINIMALMODE_APP_DONE_FLAG="/dev/.oww251_watchminimalmode_checked"
MINIMALMODE_APP_LOCK_DIR="/dev/.oww251_watchminimalmode_lock"
RTOS_PS_DONE_FLAG="/dev/.oww251_rtos_ps_disabled"
BT_KEEPALIVE_DONE_FLAG="/dev/.oww251_bt_keepalive_done"
BEZEL_DONE_FLAG="/dev/.oww251_bezel_enabled"
HWLOG_STARTED_FLAG="/dev/.oww251_hwlog_started"
HWLOG_PID=""

ensure_virtual_bezel() {
    [ -f "$BEZEL_DONE_FLAG" ] && return 0
    if [ -w /sys/class/sec/tsp/cmd ]; then
        echo "bezel_enable,1" > /sys/class/sec/tsp/cmd 2>/dev/null || true
        res="$(cat /sys/class/sec/tsp/cmd_result 2>/dev/null | tr -d '\r\n' || true)"
        if echo "$res" | grep -qi "OK"; then
            echo "--- [Bezel] Enabled Zinitix virtual bezel: ${res} ---" >> "$LOG"
            touch "$BEZEL_DONE_FLAG" 2>/dev/null || true
            return 0
        fi
    fi
    return 1
}

SCSC_POWER_DONE_FLAG="/dev/.gw_scsc_power_done"

tune_scsc_wlan_power() {
    # Disable scsc_wlan Link Layer Statistics (LLS) firmware polling and LLS logring traffic
    # once scsc_wlan.ko is loaded (kernel dev.c: lls_disabled=1, llslogs_disabled=1).
    # Verify actual readback and track completion independently of WIFI_MODS_FLAG.
    [ -f "$SCSC_POWER_DONE_FLAG" ] && return 0
    [ -d /sys/module/scsc_wlan/parameters ] || return 1
    local ok=1
    local p val
    for p in /sys/module/scsc_wlan/parameters/lls_disabled /sys/module/scsc_wlan/parameters/llslogs_disabled; do
        if [ -w "$p" ]; then
            echo 1 > "$p" 2>/dev/null || ok=0
        fi
        if [ -r "$p" ]; then
            val="$(cat "$p" 2>/dev/null | tr -d '\r\n ')"
            [ "$val" = "1" ] || [ "$val" = "Y" ] || ok=0
        else
            ok=0
        fi
    done
    if [ "$ok" = "1" ]; then
        touch "$SCSC_POWER_DONE_FLAG" 2>/dev/null || true
        return 0
    fi
    return 1
}

ensure_wifi_modules() {
    if [ -f "$WIFI_MODS_FLAG" ]; then
        [ -f "$SCSC_POWER_DONE_FLAG" ] || tune_scsc_wlan_power || true
        return 0
    fi
    if [ -d /sys/class/net/wlan0 ]; then
        tune_scsc_wlan_power || true
        touch "$WIFI_MODS_FLAG" 2>/dev/null || true
        return 0
    fi
    if [ -x /vendor/bin/modprobe ]; then
        # Load in strict dependency order (rfkill -> cfg80211 -> scsc_wlan) in case
        # init.s5e5535.rc parallel insmod_sh_system / insmod_sh_common raced.
        for d in /system_dlkm/lib/modules /system/lib/modules /system_dlkm/lib/modules/*; do
            if [ -f "$d/modules.dep" ]; then
                /vendor/bin/modprobe -s -a -d "$d" rfkill.ko 2>/dev/null || true
                break
            fi
        done
        if [ -f /vendor_dlkm/lib/modules/modules.dep ]; then
            /vendor/bin/modprobe -s -a -d /vendor_dlkm/lib/modules cfg80211.ko scsc_wlan.ko 2>/dev/null || true
        fi
        if [ "$(getprop vendor.system_dlkm.modules.ready 2>/dev/null)" != "true" ]; then
            setprop vendor.system_dlkm.modules.ready true 2>/dev/null || true
        fi
        if [ -d /sys/class/net/wlan0 ]; then
            tune_scsc_wlan_power || true
            echo "--- [Wi-Fi] Loaded rfkill/cfg80211/scsc_wlan; wlan0 is up, restarting wificond ---" >> "$LOG"
            restart wificond 2>/dev/null || true
            touch "$WIFI_MODS_FLAG" 2>/dev/null || true
        fi
    fi
}

silence_nfc_erpc_crash() {
    [ -f "$NFC_DONE_FLAG" ] && return 0
    if [ -f /system/etc/.gw_nfc_clean_jni ]; then
        # Clean ARM32 libnfc_nci_jni.so staged: ensure com.android.nfc is enabled and running
        # even on zero-wipe upgrades from earlier images that had disabled com.android.nfc.
        if /system/bin/cmd package enable --user 0 com.android.nfc >/dev/null 2>&1; then
            if /system/bin/service check nfc 2>/dev/null | grep -qi "not found"; then
                /system/bin/am broadcast -p com.android.nfc -a android.intent.action.LOCKED_BOOT_COMPLETED >/dev/null 2>&1 || true
            fi
            # Only force-enable NFC once on initial clean-JNI migration; respect user NFC OFF across reboots.
            NFC_INIT_SENTINEL="/data/system/.gw_nfc_initial_enabled"
            if [ ! -f "$NFC_INIT_SENTINEL" ]; then
                /system/bin/svc nfc enable >/dev/null 2>&1 || true
                touch "$NFC_INIT_SENTINEL" 2>/dev/null || true
                echo "--- [NFC] Enabled com.android.nfc + first-boot svc nfc enable (clean ARM32 JNI -> SM-L705F NXP SNxxx AIDL bridge) ---" >> "$LOG"
            else
                echo "--- [NFC] Enabled com.android.nfc (preserving user NFC toggle state across reboot) ---" >> "$LOG"
            fi
            touch "$NFC_DONE_FLAG" 2>/dev/null || true
            return 0
        fi
        return 1
    fi
    # Fallback when clean JNI is absent: disable com.android.nfc to stop BES-eRPC SIGSEGV storm.
    if /system/bin/cmd package disable-user --user 0 com.android.nfc >/dev/null 2>&1; then
        touch "$NFC_DONE_FLAG" 2>/dev/null || true
        echo "--- [NFC] Disabled com.android.nfc (stops BES-eRPC SIGSEGV storm) ---" >> "$LOG"
        return 0
    fi
    return 1
}

ensure_bakasu_manager() {
    [ -f "$BAKASU_DONE_FLAG" ] && return 0
    # Ensure /data/adb/ksud is always present for the host SM-L705F kernel's built-in BakaSU
    if [ -f /system/etc/bakasu/ksud ] && [ ! -x /data/adb/ksud ]; then
        mkdir -p /data/adb /data/adb/modules 2>/dev/null || true
        chmod 0700 /data/adb 2>/dev/null || true
        cp /system/etc/bakasu/ksud /data/adb/ksud.tmp 2>/dev/null && \
            chmod 0755 /data/adb/ksud.tmp 2>/dev/null && \
            chown 0:0 /data/adb/ksud.tmp 2>/dev/null && \
            mv /data/adb/ksud.tmp /data/adb/ksud 2>/dev/null || rm -f /data/adb/ksud.tmp 2>/dev/null || true
    fi
    BAKASU_APK="/system/etc/bakasu/BakaSU-Wear.apk"
    [ -f "$BAKASU_APK" ] || { touch "$BAKASU_DONE_FLAG" 2>/dev/null || true; return 0; }
    # Wait until PackageManager + boot_completed are ready so install triggers KernelSU pkg_observer cleanly
    [ "$(getprop sys.boot_completed 2>/dev/null)" = "1" ] || return 1
    mkdir "$BAKASU_LOCK_DIR" 2>/dev/null || return 0
    rc=1
    if /system/bin/cmd package path com.resukisu.resukisu 2>/dev/null | grep -q "^package:"; then
        touch "$BAKASU_DONE_FLAG" 2>/dev/null || true
        rc=0
    else
        apk_sz="$(wc -c < "$BAKASU_APK" 2>/dev/null | tr -d ' ' || echo 0)"
        inst_out=""
        if [ "${apk_sz:-0}" -gt 0 ]; then
            inst_out="$(/system/bin/cmd package install -r -S "$apk_sz" < "$BAKASU_APK" 2>&1 || true)"
        fi
        if ! echo "$inst_out" | grep -qi "Success"; then
            inst_out="$(/system/bin/pm install -r "$BAKASU_APK" 2>&1 || true)"
        fi
        if /system/bin/cmd package path com.resukisu.resukisu 2>/dev/null | grep -q "^package:"; then
            echo "--- [BakaSU] Installed com.resukisu.resukisu (${apk_sz} B): ${inst_out} ---" >> "$LOG"
            touch "$BAKASU_DONE_FLAG" 2>/dev/null || true
            rc=0
        else
            echo "--- [BakaSU] Install retry pending: ${inst_out} ---" >> "$LOG"
        fi
    fi
    rmdir "$BAKASU_LOCK_DIR" 2>/dev/null || true
    return "$rc"
}

ensure_mt_manager_and_script() {
    [ -f "$MT_DONE_FLAG" ] && return 0
    [ "$(getprop sys.boot_completed 2>/dev/null)" = "1" ] || return 1
    # Always mirror diagnostic & pairing log scripts to /sdcard for 1-tap execution in MT Manager
    if [ -f /system/bin/grab_hw_touch_logs.sh ] && [ -d /sdcard ]; then
        cp -f /system/bin/grab_hw_touch_logs.sh /sdcard/grab_hw_touch_logs.sh 2>/dev/null || true
        chmod 0644 /sdcard/grab_hw_touch_logs.sh 2>/dev/null || true
    fi
    if [ -f /system/bin/gw_pair_log_recorder.sh ] && [ -d /sdcard ]; then
        cp -f /system/bin/gw_pair_log_recorder.sh /sdcard/gw_pair_log_recorder.sh 2>/dev/null || true
        chmod 0644 /sdcard/gw_pair_log_recorder.sh 2>/dev/null || true
    fi
    MT_APK="/system/etc/tools/MTManager.apk"
    [ -f "$MT_APK" ] || { touch "$MT_DONE_FLAG" 2>/dev/null || true; return 0; }
    mkdir "$MT_LOCK_DIR" 2>/dev/null || return 0
    rc=1
    if /system/bin/cmd package path bin.mt.plus 2>/dev/null | grep -q "^package:"; then
        touch "$MT_DONE_FLAG" 2>/dev/null || true
        rc=0
    else
        apk_sz="$(wc -c < "$MT_APK" 2>/dev/null | tr -d ' ' || echo 0)"
        inst_out=""
        if [ "${apk_sz:-0}" -gt 0 ]; then
            inst_out="$(/system/bin/cmd package install -r -S "$apk_sz" < "$MT_APK" 2>&1 || true)"
        fi
        if ! echo "$inst_out" | grep -qi "Success"; then
            inst_out="$(/system/bin/pm install -r "$MT_APK" 2>&1 || true)"
        fi
        if /system/bin/cmd package path bin.mt.plus 2>/dev/null | grep -q "^package:"; then
            echo "--- [Tools] Installed MT Manager bin.mt.plus (${apk_sz} B): ${inst_out} ---" >> "$LOG"
            touch "$MT_DONE_FLAG" 2>/dev/null || true
            rc=0
        else
            echo "--- [Tools] MT Manager install retry pending: ${inst_out} ---" >> "$LOG"
        fi
    fi
    rmdir "$MT_LOCK_DIR" 2>/dev/null || true
    return "$rc"
}

ensure_watch_back_app() {
    [ -f "$BACK_DONE_FLAG" ] && return 0
    [ "$(getprop sys.boot_completed 2>/dev/null)" = "1" ] || return 1
    BACK_APK="/system/etc/tools/WatchBackKey.apk"
    [ -f "$BACK_APK" ] || { touch "$BACK_DONE_FLAG" 2>/dev/null || true; return 0; }
    mkdir "$BACK_LOCK_DIR" 2>/dev/null || return 0
    rc=1
    want_ver="3"
    cur_ver="$(/system/bin/dumpsys package com.gwadvanced.watchback 2>/dev/null | grep -m1 'versionCode=' | sed 's/.*versionCode=\([0-9]*\).*/\1/' || true)"
    if ! watch_bezel_version_ok "$cur_ver" "$want_ver"; then
        apk_sz="$(wc -c < "$BACK_APK" 2>/dev/null | tr -d ' ' || echo 0)"
        inst_out=""
        if [ "${apk_sz:-0}" -gt 0 ]; then
            inst_out="$(/system/bin/cmd package install -r -S "$apk_sz" < "$BACK_APK" 2>&1 || true)"
        fi
        if ! echo "$inst_out" | grep -qi "Success"; then
            inst_out="$(/system/bin/pm install -r "$BACK_APK" 2>&1 || true)"
        fi
        echo "--- [Tools] WatchBackKey install v${want_ver} (${apk_sz} B, prev=${cur_ver:-none}): ${inst_out} ---" >> "$LOG"
    fi
    cur_ver="$(/system/bin/dumpsys package com.gwadvanced.watchback 2>/dev/null | grep -m1 'versionCode=' | sed 's/.*versionCode=\([0-9]*\).*/\1/' || true)"
    if watch_bezel_version_ok "$cur_ver" "$want_ver" &&
       /system/bin/cmd package path com.gwadvanced.watchback 2>/dev/null | grep -q "^package:"; then
        SVC="com.gwadvanced.watchback/com.gwadvanced.watchback.BackAccessibilityService"
        CUR_A11Y="$(/system/bin/cmd settings get secure enabled_accessibility_services 2>/dev/null | tr -d '\r\n' || true)"
        case "$CUR_A11Y" in
            *"$SVC"*)
                ;;
            ""|"null")
                /system/bin/cmd settings put secure enabled_accessibility_services "$SVC" >/dev/null 2>&1 || true
                ;;
            *)
                /system/bin/cmd settings put secure enabled_accessibility_services "${CUR_A11Y}:${SVC}" >/dev/null 2>&1 || true
                ;;
        esac
        /system/bin/cmd settings put secure accessibility_enabled 1 >/dev/null 2>&1 || true
        echo "--- [Tools] WatchBackKey ready v${cur_ver} + BackAccessibilityService enabled ---" >> "$LOG"
        touch "$BACK_DONE_FLAG" 2>/dev/null || true
        rc=0
    fi
    rmdir "$BACK_LOCK_DIR" 2>/dev/null || true
    return "$rc"
}

disable_rtos_powersaver() {
    [ -f "$RTOS_PS_DONE_FLAG" ] && return 0
    # OPPO Long-Battery ("长续航模式") invokes EnterPowerSaverModeService ->
    # PowerManager.shutdown("ENTER_WRIST_BAND_MODE") expecting BES2700 RTOS handoff,
    # which hangs/freezes SM-L705F. Disabling this service component prevents accidental
    # freezes when tapping Long-Battery in QuickCenter or Settings without affecting SystemUI.
    if /system/bin/cmd package disable --user 0 \
        com.heytap.wearable.systemui/com.heytap.wearable.systemui.powersaver.EnterPowerSaverModeService >/dev/null 2>&1; then
        touch "$RTOS_PS_DONE_FLAG" 2>/dev/null || true
        echo "--- [Power] Disabled BES2700 RTOS EnterPowerSaverModeService (prevents Long-Battery freeze) ---" >> "$LOG"
        return 0
    fi
    return 1
}

ensure_bt_doze_keepalive() {
    [ -f "$BT_KEEPALIVE_DONE_FLAG" ] && return 0
    [ "$(getprop sys.boot_completed 2>/dev/null)" = "1" ] || return 1
    # Keep ONLY core BT/OAF/notification transport packages whitelisted so HeartBeat and
    # notifications stay timely without blocking Deep Doze overnight.
    for pkg in com.heytap.accessory com.heytap.wearable.devicemanager com.android.bluetooth; do
        /system/bin/cmd deviceidle whitelist "+${pkg}" >/dev/null 2>&1 || true
        /system/bin/cmd appops set "$pkg" RUN_IN_BACKGROUND allow >/dev/null 2>&1 || true
        /system/bin/cmd appops set "$pkg" RUN_ANY_IN_BACKGROUND allow >/dev/null 2>&1 || true
    done
    for opt_pkg in com.heytap.wearable.notification com.oplus.wearable.notification com.heytap.wearable.ancs; do
        if /system/bin/cmd package path "$opt_pkg" 2>/dev/null | grep -q "^package:"; then
            /system/bin/cmd deviceidle whitelist "+${opt_pkg}" >/dev/null 2>&1 || true
            /system/bin/cmd appops set "$opt_pkg" RUN_IN_BACKGROUND allow >/dev/null 2>&1 || true
            /system/bin/cmd appops set "$opt_pkg" RUN_ANY_IN_BACKGROUND allow >/dev/null 2>&1 || true
        fi
    done
    # Remove over-broad legacy whitelists (zero-wipe upgrade cleanup) so Health/Launcher/SystemUI/
    # companion tools enter Deep Doze cleanly overnight instead of holding idle wakeup alarms.
    for pkg in com.heytap.wearable.health com.heytap.wearable.launcher com.heytap.wearable.systemui \
               com.gwadvanced.logrecorder com.gwadvanced.keyremap; do
        /system/bin/cmd deviceidle whitelist "-${pkg}" >/dev/null 2>&1 || true
        /system/bin/cmd appops set "$pkg" RUN_IN_BACKGROUND default >/dev/null 2>&1 || true
        /system/bin/cmd appops set "$pkg" RUN_ANY_IN_BACKGROUND default >/dev/null 2>&1 || true
    done
    # Watch-tuned motion-immune Deep Doze & standby power settings:
    # - Disable passive always-on Wi-Fi / BLE background scanning & Wi-Fi auto-wakeup
    # - Enable App Standby, Adaptive Battery, and Cached Apps Freezer
    # - Enter Light Doze in 45s and Deep Doze in 3m with sensing_to=0,locating_to=0,motion_inactive_to=0
    #   so DeviceIdleController never opens CHUB motion/GNSS sensors and turning over in bed never aborts Deep Doze
    /system/bin/cmd settings put global wifi_scan_always_enabled 0 >/dev/null 2>&1 || true
    /system/bin/cmd settings put global wifi_scan_throttle_enabled 1 >/dev/null 2>&1 || true
    /system/bin/cmd settings put global wifi_idle_ms 300000 >/dev/null 2>&1 || true
    /system/bin/cmd settings put global ble_scan_always_enabled 0 >/dev/null 2>&1 || true
    /system/bin/cmd settings put global wifi_wakeup_enabled 0 >/dev/null 2>&1 || true
    /system/bin/cmd settings put global wifi_networks_available_notification_on 0 >/dev/null 2>&1 || true
    /system/bin/cmd settings put global app_standby_enabled 1 >/dev/null 2>&1 || true
    /system/bin/cmd settings put global adaptive_battery_management_enabled 1 >/dev/null 2>&1 || true
    /system/bin/cmd settings put global cached_apps_freezer enabled >/dev/null 2>&1 || true
    /system/bin/cmd settings put system accelerometer_rotation 0 >/dev/null 2>&1 || true
    /system/bin/cmd settings put global device_idle_constants \
        "light_after_inactive_to=45000,light_pre_idle_to=15000,light_idle_to=300000,light_idle_factor=2.0,light_max_idle_to=900000,inactive_to=180000,sensing_to=0,locating_to=0,location_accuracy=20.0,motion_inactive_to=0,idle_after_inactive_to=0,idle_pending_to=60000,max_idle_pending_to=120000,idle_pending_factor=2.0,idle_to=1800000,max_idle_to=7200000,idle_factor=2.0" >/dev/null 2>&1 || true
    # X3 donor framework-res ships with config_enableAutoPowerModes=false (expecting BES2700 MCU
    # sleep), leaving DeviceIdleController permanently disabled (0ms Light/Deep Doze across 34h).
    # Explicitly enable Light + Deep Doze on every boot once DeviceIdleController is up, and
    # verify both modes report enabled.
    deviceidle_ok=1
    /system/bin/cmd deviceidle enable all >/dev/null 2>&1 || deviceidle_ok=0
    if [ "$deviceidle_ok" = "1" ]; then
        di_deep="$(/system/bin/cmd deviceidle enabled deep 2>/dev/null | tr -d '\r\n ')"
        di_light="$(/system/bin/cmd deviceidle enabled light 2>/dev/null | tr -d '\r\n ')"
        if [ "$di_deep" != "1" ] || [ "$di_light" != "1" ]; then
            deviceidle_ok=0
        fi
    fi
    # Keep BMManager in SMART mode (0), never dormant BALANCE mode (1).
    /system/bin/cmd settings put system smart_mode_switch 0 >/dev/null 2>&1 || true
    # Disable BES2700 nighttime DeepinSleepManager (23:00-05:30 default) which acquires
    # *DeepinSleepManager* wakelock and attempts nonexistent /proc/switch/lcd MCU handoff.
    /system/bin/cmd settings put system device_deep_sleep 0 >/dev/null 2>&1 || true
    # Disable X3 WatchTempController (reads nonexistent sdm-skin-therm-usr -> falls back to
    # wrong/denied thermal_zone10 -> triggers false 41-47 C brightness clamp, turnOffModem(),
    # 3s shutdown, and 60s SkinLowTempStrategy exact-idle wake alarms) and BES2700 McuRecoveryMonitor
    # (acquires 20-min wakelock + 5s setExact alarms probing missing oplus,sensor-hub/reset).
    # Real hardware protection remains in kernel sec-battery/sb-temp/cps4019 + thermal@2.0 + BatteryService.
    thermal_ok=1
    /system/bin/cmd settings put system enable_temp 0 >/dev/null 2>&1 || thermal_ok=0
    /system/bin/cmd settings put system mcu_monitor_enable 0 >/dev/null 2>&1 || thermal_ok=0
    # Disable dock Dream/screensaver & charger stay-on so screen always sleeps cleanly day & night.
    /system/bin/cmd settings put secure screensaver_enabled 0 >/dev/null 2>&1 || true
    /system/bin/cmd settings put secure screensaver_activate_on_dock 0 >/dev/null 2>&1 || true
    /system/bin/cmd settings put secure screensaver_activate_on_sleep 0 >/dev/null 2>&1 || true
    /system/bin/cmd settings put global stay_on_while_plugged_in 0 >/dev/null 2>&1 || true
    # When user has WatchFace AOD OFF, prevent AppAodController's default app list from
    # silently forcing doze_enabled=1 (which routes timeouts into AodDreamService instead of Asleep).
    wf_aod="$(/system/bin/cmd settings get system aod_switch_watchface 2>/dev/null | tr -d '\r\n' || true)"
    legacy_aod="$(/system/bin/cmd settings get system always_on_screen 2>/dev/null | tr -d '\r\n' || true)"
    if [ "$wf_aod" != "1" ] && [ "$legacy_aod" != "1" ]; then
        /system/bin/cmd settings put global aod_switch_apps "" >/dev/null 2>&1 || true
        /system/bin/cmd settings put global aod_switch_all_apps 0 >/dev/null 2>&1 || true
        /system/bin/cmd settings put system aod_switch_watchface_time 0 >/dev/null 2>&1 || true
        /system/bin/cmd settings put secure doze_enabled 0 >/dev/null 2>&1 || true
    fi
    # Unblock IJKPlayer / third-party watch media JNI reflection (MediaDrm$ProvisionRequest/KeyRequest)
    # and prevent CN captive-portal probe failures (gstatic.com blocked in CN) from triggering
    # WifiSwitchManager's close_wifi_switch alarm mid-playback (fixes Bilibili video load failures).
    /system/bin/cmd settings put global hidden_api_policy 1 >/dev/null 2>&1 || true
    /system/bin/cmd settings put global captive_portal_mode 0 >/dev/null 2>&1 || true
    /system/bin/cmd settings put global captive_portal_detection_enabled 0 >/dev/null 2>&1 || true
    /system/bin/cmd settings put global captive_portal_http_url "http://connect.rom.miui.com/generate_204" >/dev/null 2>&1 || true
    /system/bin/cmd settings put global captive_portal_https_url "https://connect.rom.miui.com/generate_204" >/dev/null 2>&1 || true
    # Keep HeyCameraAssistant PreviewActivity natively on AP (instead of BES2700 MCU handoff)
    /system/bin/cmd settings put global camera_assistant_ability 1 >/dev/null 2>&1 || true
    # Pre-grant BODY_SENSORS / phone / location permissions for 60s Checkup (HeyHealthAssessment/HeyResearch/HeyEcg),
    # HeyTemperature, HeyOsa & HeySafety
    /system/bin/pm grant com.heytap.wearable.healthassessment android.permission.BODY_SENSORS >/dev/null 2>&1 || true
    /system/bin/pm grant com.heytap.wearable.research android.permission.BODY_SENSORS >/dev/null 2>&1 || true
    /system/bin/pm grant com.heytap.wearable.ecg android.permission.BODY_SENSORS >/dev/null 2>&1 || true
    /system/bin/pm grant com.heytap.wearable.temperature android.permission.BODY_SENSORS >/dev/null 2>&1 || true
    /system/bin/pm grant com.heytap.wearable.osa android.permission.BODY_SENSORS >/dev/null 2>&1 || true
    /system/bin/pm grant com.oplus.wearable.safety android.permission.CALL_PHONE >/dev/null 2>&1 || true
    /system/bin/pm grant com.oplus.wearable.safety android.permission.BODY_SENSORS >/dev/null 2>&1 || true
    /system/bin/pm grant com.oplus.wearable.safety android.permission.ACCESS_COARSE_LOCATION >/dev/null 2>&1 || true
    /system/bin/pm grant com.oplus.wearable.safety android.permission.ACCESS_FINE_LOCATION >/dev/null 2>&1 || true
    # Apply Samsung SCSC Wi-Fi low-power module parameters (LLS off) with readback verification.
    if [ -d /sys/class/net/wlan0 ]; then
        tune_scsc_wlan_power || echo "--- [Wi-Fi] scsc_wlan LLS low-power readback pending ---" >> "$LOG"
        if command -v iw >/dev/null 2>&1; then
            iw dev wlan0 set power_save on >/dev/null 2>&1 || true
        fi
    fi
    [ "$thermal_ok" = "1" ] && [ "$deviceidle_ok" = "1" ] || return 1
    echo "--- [BT/Power/WiFi] Enabled Light+Deep Doze (cmd deviceidle enable all), trimmed whitelist (OAF/BT only), motion-immune Wear Doze + wifi_idle_ms=300s + scan-off/throttle, smart_mode=0, deep_sleep=0, AOD-guard, hidden_api=1, CN captive_portal=0, camera_ability=1, 60s-checkup/health/safety grants ---" >> "$LOG"
    touch "$BT_KEEPALIVE_DONE_FLAG" 2>/dev/null || true
    return 0
}

sync_vibrator_intensity() {
    # Map ColorOS Settings.System.vibrator_level (0=weak, 1=medium, 2=strong) onto Android
    # VibratorService intensity tiers (1=LOW, 2=MEDIUM, 3=HIGH) and ensure haptic feedback
    # is enabled so SM-L705F CS40L26 vibrations feel crisp across UI, notifications & calls.
    [ "$(getprop sys.boot_completed 2>/dev/null | tr -d '\r\n')" = "1" ] || return 1
    lvl="$(/system/bin/cmd settings get system vibrator_level 2>/dev/null | tr -d '\r\n')" || return 1
    [ -n "$LAST_VIB_LEVEL" ] && [ "${lvl:-_unset}" = "$LAST_VIB_LEVEL" ] && return 0
    case "$lvl" in
        0) hi=1; ni=2; ri=2 ;;
        1) hi=2; ni=2; ri=3 ;;
        2) hi=2; ni=3; ri=3 ;;
        *) hi=2; ni=2; ri=3 ;;
    esac
    cur_hi="$(/system/bin/cmd settings get system haptic_feedback_intensity 2>/dev/null | tr -d '\r\n' || true)"
    cur_ni="$(/system/bin/cmd settings get system notification_vibration_intensity 2>/dev/null | tr -d '\r\n' || true)"
    cur_ri="$(/system/bin/cmd settings get system ring_vibration_intensity 2>/dev/null | tr -d '\r\n' || true)"
    cur_he="$(/system/bin/cmd settings get system haptic_feedback_enabled 2>/dev/null | tr -d '\r\n' || true)"
    cur_vr="$(/system/bin/cmd settings get system vibrate_when_ringing 2>/dev/null | tr -d '\r\n' || true)"
    vib_ok=1
    [ "$cur_hi" = "$hi" ] || /system/bin/cmd settings put system haptic_feedback_intensity "$hi" >/dev/null 2>&1 || vib_ok=0
    [ "$cur_ni" = "$ni" ] || /system/bin/cmd settings put system notification_vibration_intensity "$ni" >/dev/null 2>&1 || vib_ok=0
    [ "$cur_ri" = "$ri" ] || /system/bin/cmd settings put system ring_vibration_intensity "$ri" >/dev/null 2>&1 || vib_ok=0
    [ "$cur_he" = "1" ] || /system/bin/cmd settings put system haptic_feedback_enabled 1 >/dev/null 2>&1 || vib_ok=0
    [ "$cur_vr" = "1" ] || /system/bin/cmd settings put system vibrate_when_ringing 1 >/dev/null 2>&1 || vib_ok=0
    [ "$vib_ok" = "1" ] || return 1
    LAST_VIB_LEVEL="${lvl:-_unset}"
    touch "$VIB_DONE_FLAG" 2>/dev/null || true
    return 0
}

mirror_crashes_to_cache() {
    CRASH_DIR="/cache/oww251_crashes"
    mkdir -p "$CRASH_DIR" 2>/dev/null || return 0
    for f in /data/system/dropbox/*crash* /data/system/dropbox/*tombstone* /data/tombstones/tombstone_*; do
        [ -f "$f" ] || continue
        bn="$(basename "$f")"
        [ -f "${CRASH_DIR}/${bn}" ] && continue
        sz="$(wc -c < "$f" 2>/dev/null | tr -d ' ' || echo 0)"
        [ "${sz:-0}" -le 524288 ] || continue
        cp "$f" "${CRASH_DIR}/${bn}" 2>/dev/null || true
    done
    # Keep at most 16 newest crash artifacts so /cache stays bounded
    ls -t "$CRASH_DIR" 2>/dev/null | tail -n +17 | while read -r old; do
        [ -n "$old" ] && rm -f "${CRASH_DIR}/${old}" 2>/dev/null || true
    done
}

# BEGIN GW_A319_TESTABLE_VERSION
watch_bezel_version_ok() {
    case "${1:-}" in ''|*[!0-9]*) return 1 ;; esac
    case "${2:-}" in ''|*[!0-9]*) return 1 ;; esac
    [ "$1" -ge "$2" ] 2>/dev/null
}
# END GW_A319_TESTABLE_VERSION

ensure_watch_bezel_app() {
    [ -f "$BEZEL_APP_DONE_FLAG" ] && return 0
    [ "$(getprop sys.boot_completed 2>/dev/null)" = "1" ] || return 1
    BEZEL_APK="/system/etc/tools/WatchBezelTune.apk"
    [ -f "$BEZEL_APK" ] || {
        echo "--- [Tools] WatchBezelTune APK absent; optional update skipped (not verified installed) ---" >> "$LOG"
        touch "$BEZEL_APP_DONE_FLAG" 2>/dev/null || true
        return 0
    }
    mkdir "$BEZEL_APP_LOCK_DIR" 2>/dev/null || return 0
    rc=1
    want_ver="5"
    cur_ver="$(/system/bin/dumpsys package com.gwadvanced.bezeltune 2>/dev/null | grep -m1 'versionCode=' | sed 's/.*versionCode=\([0-9]*\).*/\1/' || true)"
    if ! watch_bezel_version_ok "$cur_ver" "$want_ver"; then
        apk_sz="$(wc -c < "$BEZEL_APK" 2>/dev/null | tr -d ' ' || echo 0)"
        inst_out=""
        if [ "${apk_sz:-0}" -gt 0 ]; then
            inst_out="$(/system/bin/cmd package install -r -S "$apk_sz" < "$BEZEL_APK" 2>&1 || true)"
        fi
        if ! echo "$inst_out" | grep -qi "Success"; then
            inst_out="$(/system/bin/pm install -r "$BEZEL_APK" 2>&1 || true)"
        fi
        echo "--- [Tools] WatchBezelTune install v${want_ver} (${apk_sz} B, prev=${cur_ver:-none}): ${inst_out} ---" >> "$LOG"
    fi
    cur_ver="$(/system/bin/dumpsys package com.gwadvanced.bezeltune 2>/dev/null | grep -m1 'versionCode=' | sed 's/.*versionCode=\([0-9]*\).*/\1/' || true)"
    if watch_bezel_version_ok "$cur_ver" "$want_ver" &&
       /system/bin/cmd package path com.gwadvanced.bezeltune 2>/dev/null | grep -q "^package:"; then
        echo "--- [Tools] WatchBezelTune ready v${cur_ver} (com.gwadvanced.bezeltune) ---" >> "$LOG"
        touch "$BEZEL_APP_DONE_FLAG" 2>/dev/null || true
        rc=0
    fi
    rmdir "$BEZEL_APP_LOCK_DIR" 2>/dev/null || true
    return "$rc"
}

ensure_watch_log_recorder_app() {
    [ -f "$LOGREC_APP_DONE_FLAG" ] && return 0
    [ "$(getprop sys.boot_completed 2>/dev/null)" = "1" ] || return 1
    LOGREC_APK="/system/etc/tools/WatchLogRecorder.apk"
    [ -f "$LOGREC_APK" ] || {
        echo "--- [Tools] WatchLogRecorder APK absent; optional update skipped ---" >> "$LOG"
        touch "$LOGREC_APP_DONE_FLAG" 2>/dev/null || true
        return 0
    }
    mkdir "$LOGREC_APP_LOCK_DIR" 2>/dev/null || return 0
    rc=1
    want_ver="1"
    cur_ver="$(/system/bin/dumpsys package com.gwadvanced.logrecorder 2>/dev/null | grep -m1 'versionCode=' | sed 's/.*versionCode=\([0-9]*\).*/\1/' || true)"
    if ! watch_bezel_version_ok "$cur_ver" "$want_ver"; then
        apk_sz="$(wc -c < "$LOGREC_APK" 2>/dev/null | tr -d ' ' || echo 0)"
        inst_out=""
        if [ "${apk_sz:-0}" -gt 0 ]; then
            inst_out="$(/system/bin/cmd package install -r -S "$apk_sz" < "$LOGREC_APK" 2>&1 || true)"
        fi
        if ! echo "$inst_out" | grep -qi "Success"; then
            inst_out="$(/system/bin/pm install -r "$LOGREC_APK" 2>&1 || true)"
        fi
        echo "--- [Tools] WatchLogRecorder install v${want_ver} (${apk_sz} B, prev=${cur_ver:-none}): ${inst_out} ---" >> "$LOG"
    fi
    cur_ver="$(/system/bin/dumpsys package com.gwadvanced.logrecorder 2>/dev/null | grep -m1 'versionCode=' | sed 's/.*versionCode=\([0-9]*\).*/\1/' || true)"
    if watch_bezel_version_ok "$cur_ver" "$want_ver" &&
       /system/bin/cmd package path com.gwadvanced.logrecorder 2>/dev/null | grep -q "^package:"; then
        /system/bin/pm grant com.gwadvanced.logrecorder android.permission.WRITE_EXTERNAL_STORAGE >/dev/null 2>&1 || true
        /system/bin/pm grant com.gwadvanced.logrecorder android.permission.READ_EXTERNAL_STORAGE >/dev/null 2>&1 || true
        echo "--- [Tools] WatchLogRecorder ready v${cur_ver} (com.gwadvanced.logrecorder) ---" >> "$LOG"
        touch "$LOGREC_APP_DONE_FLAG" 2>/dev/null || true
        rc=0
    fi
    rmdir "$LOGREC_APP_LOCK_DIR" 2>/dev/null || true
    return "$rc"
}

ensure_watch_eng_menu_app() {
    [ -f "$ENGMENU_APP_DONE_FLAG" ] && return 0
    [ "$(getprop sys.boot_completed 2>/dev/null)" = "1" ] || return 1
    ENGMENU_APK="/system/etc/tools/WatchEngMenu.apk"
    [ -f "$ENGMENU_APK" ] || {
        echo "--- [Tools] WatchEngMenu APK absent; optional update skipped ---" >> "$LOG"
        touch "$ENGMENU_APP_DONE_FLAG" 2>/dev/null || true
        return 0
    }
    mkdir "$ENGMENU_APP_LOCK_DIR" 2>/dev/null || return 0
    rc=1
    want_ver="1"
    cur_ver="$(/system/bin/dumpsys package com.gwadvanced.engmenu 2>/dev/null | grep -m1 'versionCode=' | sed 's/.*versionCode=\([0-9]*\).*/\1/' || true)"
    if ! watch_bezel_version_ok "$cur_ver" "$want_ver"; then
        apk_sz="$(wc -c < "$ENGMENU_APK" 2>/dev/null | tr -d ' ' || echo 0)"
        inst_out=""
        if [ "${apk_sz:-0}" -gt 0 ]; then
            inst_out="$(/system/bin/cmd package install -r -S "$apk_sz" < "$ENGMENU_APK" 2>&1 || true)"
        fi
        if ! echo "$inst_out" | grep -qi "Success"; then
            inst_out="$(/system/bin/pm install -r "$ENGMENU_APK" 2>&1 || true)"
        fi
        echo "--- [Tools] WatchEngMenu install v${want_ver} (${apk_sz} B, prev=${cur_ver:-none}): ${inst_out} ---" >> "$LOG"
    fi
    cur_ver="$(/system/bin/dumpsys package com.gwadvanced.engmenu 2>/dev/null | grep -m1 'versionCode=' | sed 's/.*versionCode=\([0-9]*\).*/\1/' || true)"
    if watch_bezel_version_ok "$cur_ver" "$want_ver" &&
       /system/bin/cmd package path com.gwadvanced.engmenu 2>/dev/null | grep -q "^package:"; then
        echo "--- [Tools] WatchEngMenu ready v${cur_ver} (com.gwadvanced.engmenu) ---" >> "$LOG"
        touch "$ENGMENU_APP_DONE_FLAG" 2>/dev/null || true
        rc=0
    fi
    rmdir "$ENGMENU_APP_LOCK_DIR" 2>/dev/null || true
    return "$rc"
}

ensure_watch_photo_picker_app() {
    [ -f "$PHOTOPICKER_APP_DONE_FLAG" ] && return 0
    [ "$(getprop sys.boot_completed 2>/dev/null)" = "1" ] || return 1
    PHOTO_APK="/system/etc/tools/WatchPhotoPicker.apk"
    [ -f "$PHOTO_APK" ] || {
        echo "--- [Tools] WatchPhotoPicker APK absent; optional update skipped ---" >> "$LOG"
        touch "$PHOTOPICKER_APP_DONE_FLAG" 2>/dev/null || true
        return 0
    }
    mkdir "$PHOTOPICKER_APP_LOCK_DIR" 2>/dev/null || return 0
    rc=1
    want_ver="1"
    cur_ver="$(/system/bin/dumpsys package com.gwadvanced.photopicker 2>/dev/null | grep -m1 'versionCode=' | sed 's/.*versionCode=\([0-9]*\).*/\1/' || true)"
    if ! watch_bezel_version_ok "$cur_ver" "$want_ver"; then
        apk_sz="$(wc -c < "$PHOTO_APK" 2>/dev/null | tr -d ' ' || echo 0)"
        inst_out=""
        if [ "${apk_sz:-0}" -gt 0 ]; then
            inst_out="$(/system/bin/cmd package install -r -S "$apk_sz" < "$PHOTO_APK" 2>&1 || true)"
        fi
        if ! echo "$inst_out" | grep -qi "Success"; then
            inst_out="$(/system/bin/pm install -r "$PHOTO_APK" 2>&1 || true)"
        fi
        echo "--- [Tools] WatchPhotoPicker install v${want_ver} (${apk_sz} B, prev=${cur_ver:-none}): ${inst_out} ---" >> "$LOG"
    fi
    cur_ver="$(/system/bin/dumpsys package com.gwadvanced.photopicker 2>/dev/null | grep -m1 'versionCode=' | sed 's/.*versionCode=\([0-9]*\).*/\1/' || true)"
    if watch_bezel_version_ok "$cur_ver" "$want_ver" &&
       /system/bin/cmd package path com.gwadvanced.photopicker 2>/dev/null | grep -q "^package:"; then
        /system/bin/pm grant com.gwadvanced.photopicker android.permission.READ_EXTERNAL_STORAGE >/dev/null 2>&1 || true
        /system/bin/pm grant com.gwadvanced.photopicker android.permission.WRITE_EXTERNAL_STORAGE >/dev/null 2>&1 || true
        echo "--- [Tools] WatchPhotoPicker ready v${cur_ver} (com.gwadvanced.photopicker) ---" >> "$LOG"
        touch "$PHOTOPICKER_APP_DONE_FLAG" 2>/dev/null || true
        rc=0
    fi
    rmdir "$PHOTOPICKER_APP_LOCK_DIR" 2>/dev/null || true
    return "$rc"
}

# X3 only. Run once after PackageManager is ready, outside the retry loops.
# Respect an existing user install and later uninstalls. No root or runtime grants.
migrate_x3_density() {
    [ "$(/system/bin/cmd settings get global gw_x3_density_v1)" != 1 ] || return 0
    report="$(/system/bin/cmd window density 2>/dev/null)" || return 1
    physical="$(printf '%s\n' "$report" | sed -n 's/^Physical density: //p')"
    override="$(printf '%s\n' "$report" | sed -n 's/^Override density: //p')"
    [ -n "$physical" ] || return 1
    # Preserve custom scales. Only migrate the donor's 340 dpi on X3.
    if [ "${override:-$physical}" = 340 ]; then
        /system/bin/cmd window density 320 || return 1
        /system/bin/cmd window density | grep -q '^Override density: 320$' || return 1
    fi
    /system/bin/cmd settings put global gw_x3_density_v1 1
}

configure_x3_tools() {
    case "$(/system/bin/getprop ro.gw_port.donor)" in
        oppo-watch-x3-cn-oww261-*) ;;
        *) return 0 ;;
    esac
    [ "$(/system/bin/getprop sys.boot_completed)" = 1 ] || return 0
    migrate_x3_density || true
    if [ "$(/system/bin/cmd settings get global gw_x3_font_v1)" != 1 ]; then
        scale="$(/system/bin/cmd settings get system font_scale)" || return 1
        case "$scale" in
            1|1.0|1.00|null)
                /system/bin/cmd settings put system font_scale 0.94 || return 1
                [ "$(/system/bin/cmd settings get system font_scale)" = 0.94 ] || return 1 ;;
            '') return 1 ;;
        esac
        /system/bin/cmd settings put global gw_x3_font_v1 1 || return 1
    fi
    apk=/system/etc/tools/NfcCardEmulator.apk
    pkg=com.yuanwofei.cardemulator
    [ -s "$apk" ] || return 0
    [ "$(/system/bin/cmd settings get global gw_x3_nfc_card_v1)" != 1 ] || return 0
    if ! /system/bin/cmd package path "$pkg" 2>/dev/null | grep -q '^package:'; then
        size="$(wc -c < "$apk" | tr -d ' ')"
        /system/bin/cmd package install -S "$size" < "$apk" >> "$LOG" 2>&1 || return 1
        /system/bin/cmd package path "$pkg" | grep -q '^package:' || return 1
    fi
    /system/bin/cmd settings put global gw_x3_nfc_card_v1 1
}

ensure_watch_key_remap_app() {
    [ -f "$KEYREMAP_APP_DONE_FLAG" ] && return 0
    [ "$(getprop sys.boot_completed 2>/dev/null)" = "1" ] || return 1
    KEYREMAP_APK="/system/etc/tools/WatchKeyRemap.apk"
    [ -f "$KEYREMAP_APK" ] || {
        echo "--- [Tools] WatchKeyRemap APK absent; optional update skipped ---" >> "$LOG"
        touch "$KEYREMAP_APP_DONE_FLAG" 2>/dev/null || true
        return 0
    }
    mkdir "$KEYREMAP_APP_LOCK_DIR" 2>/dev/null || return 0
    rc=1
    want_ver="2"
    cur_ver="$(/system/bin/dumpsys package com.gwadvanced.keyremap 2>/dev/null | grep -m1 'versionCode=' | sed 's/.*versionCode=\([0-9]*\).*/\1/' || true)"
    if ! watch_bezel_version_ok "$cur_ver" "$want_ver"; then
        apk_sz="$(wc -c < "$KEYREMAP_APK" 2>/dev/null | tr -d ' ' || echo 0)"
        inst_out=""
        if [ "${apk_sz:-0}" -gt 0 ]; then
            inst_out="$(/system/bin/cmd package install -r -S "$apk_sz" < "$KEYREMAP_APK" 2>&1 || true)"
        fi
        if ! echo "$inst_out" | grep -qi "Success"; then
            inst_out="$(/system/bin/pm install -r "$KEYREMAP_APK" 2>&1 || true)"
        fi
        echo "--- [Tools] WatchKeyRemap install v${want_ver} (${apk_sz} B, prev=${cur_ver:-none}): ${inst_out} ---" >> "$LOG"
    fi
    cur_ver="$(/system/bin/dumpsys package com.gwadvanced.keyremap 2>/dev/null | grep -m1 'versionCode=' | sed 's/.*versionCode=\([0-9]*\).*/\1/' || true)"
    if watch_bezel_version_ok "$cur_ver" "$want_ver" &&
       /system/bin/cmd package path com.gwadvanced.keyremap 2>/dev/null | grep -q "^package:"; then
        echo "--- [Tools] WatchKeyRemap ready v${cur_ver} (com.gwadvanced.keyremap) ---" >> "$LOG"
        touch "$KEYREMAP_APP_DONE_FLAG" 2>/dev/null || true
        rc=0
    fi
    rmdir "$KEYREMAP_APP_LOCK_DIR" 2>/dev/null || true
    return "$rc"
}

ensure_watch_minimal_mode_app() {
    [ -f "$MINIMALMODE_APP_DONE_FLAG" ] && return 0
    [ "$(getprop sys.boot_completed 2>/dev/null)" = "1" ] || return 1
    MINIMAL_APK="/system/etc/tools/WatchMinimalMode.apk"
    [ -f "$MINIMAL_APK" ] || {
        echo "--- [Tools] WatchMinimalMode APK absent; optional update skipped ---" >> "$LOG"
        touch "$MINIMALMODE_APP_DONE_FLAG" 2>/dev/null || true
        return 0
    }
    mkdir "$MINIMALMODE_APP_LOCK_DIR" 2>/dev/null || return 0
    rc=1
    want_ver="1"
    cur_ver="$(/system/bin/dumpsys package com.gwadvanced.minimalmode 2>/dev/null | grep -m1 'versionCode=' | sed 's/.*versionCode=\([0-9]*\).*/\1/' || true)"
    if ! watch_bezel_version_ok "$cur_ver" "$want_ver"; then
        apk_sz="$(wc -c < "$MINIMAL_APK" 2>/dev/null | tr -d ' ' || echo 0)"
        inst_out=""
        if [ "${apk_sz:-0}" -gt 0 ]; then
            inst_out="$(/system/bin/cmd package install -r -S "$apk_sz" < "$MINIMAL_APK" 2>&1 || true)"
        fi
        if ! echo "$inst_out" | grep -qi "Success"; then
            inst_out="$(/system/bin/pm install -r "$MINIMAL_APK" 2>&1 || true)"
        fi
        echo "--- [Tools] WatchMinimalMode install v${want_ver} (${apk_sz} B, prev=${cur_ver:-none}): ${inst_out} ---" >> "$LOG"
    fi
    cur_ver="$(/system/bin/dumpsys package com.gwadvanced.minimalmode 2>/dev/null | grep -m1 'versionCode=' | sed 's/.*versionCode=\([0-9]*\).*/\1/' || true)"
    if watch_bezel_version_ok "$cur_ver" "$want_ver" &&
       /system/bin/cmd package path com.gwadvanced.minimalmode 2>/dev/null | grep -q "^package:"; then
        /system/bin/cmd appops set com.gwadvanced.minimalmode WRITE_SETTINGS allow >/dev/null 2>&1 || true
        echo "--- [Tools] WatchMinimalMode ready v${cur_ver} (com.gwadvanced.minimalmode, WRITE_SETTINGS granted) ---" >> "$LOG"
        touch "$MINIMALMODE_APP_DONE_FLAG" 2>/dev/null || true
        rc=0
    fi
    rmdir "$MINIMALMODE_APP_LOCK_DIR" 2>/dev/null || true
    return "$rc"
}

start_auto_hw_touch_collector() {
    [ -f "$HWLOG_STARTED_FLAG" ] && return 0
    [ "$(getprop sys.boot_completed 2>/dev/null)" = "1" ] || return 1
    [ -x /system/bin/grab_hw_touch_logs.sh ] || return 1
    # Only run heavy 45s auto hwlog capture on demand (touch /cache/.gw_want_hwlog),
    # avoiding 45s CPU/battery burn on every normal boot. Manual /sdcard/grab_hw_touch_logs.sh remains available.
    if [ ! -f /cache/.gw_want_hwlog ]; then
        touch "$HWLOG_STARTED_FLAG" 2>/dev/null || true
        return 0
    fi
    touch "$HWLOG_STARTED_FLAG" 2>/dev/null || true
    (
        sleep 10
        echo "--- [AutoHwLog] Starting 45s live touch/bezel + full hardware capture -> /cache/oww251_hw_touch_logs.tar.gz ---" >> "$LOG"
        /system/bin/sh /system/bin/grab_hw_touch_logs.sh --auto >> "$LOG" 2>&1 || true
        rm -f /cache/.gw_want_hwlog 2>/dev/null || true
        if [ -f /cache/oww251_hw_touch_logs.done ]; then
            echo "--- [AutoHwLog] Done: $(cat /cache/oww251_hw_touch_logs.done 2>/dev/null) ---" >> "$LOG"
        else
            echo "--- [AutoHwLog] Finished (no .done marker) ---" >> "$LOG"
        fi
        sync 2>/dev/null || true
    ) >/dev/null 2>&1 &
    HWLOG_PID="$!"
    return 0
}

enable_oobe_skip_mcu() {
    [ -f "$OOBE_DONE_FLAG" ] && return 0
    mkdir "$OOBE_LOCK_DIR" 2>/dev/null || return 0
    rc=1
    silence_nfc_erpc_crash || true
    # Restore stock 15s screen timeout & unlock upper-key Home (guide_notify_fw_current_step=10)
    # once OOBE is complete (HeyLauncher dynamically resets step=8 on cold start).
    setup_done="$(/system/bin/cmd settings get secure user_setup_complete 2>/dev/null | tr -d '\r\n' || echo 0)"
    if [ "$setup_done" = "1" ]; then
        if [ ! -f /dev/.oww251_timeout_norm ]; then
            cur_to="$(/system/bin/cmd settings get system screen_off_timeout 2>/dev/null | tr -d '\r\n' || true)"
            if [ "$cur_to" = "120000" ] || [ "$cur_to" = "60000" ]; then
                /system/bin/cmd settings put system screen_off_timeout 15000 >/dev/null 2>&1 || true
                echo "--- [Power] Restored post-OOBE screen_off_timeout ${cur_to} -> 15000 ---" >> "$LOG"
            fi
            touch /dev/.oww251_timeout_norm 2>/dev/null || true
        fi
        cur_guide="$(/system/bin/cmd settings get global guide_notify_fw_current_step 2>/dev/null | tr -d '\r\n' || true)"
        if [ "$cur_guide" != "10" ] && [ "$cur_guide" != "9" ] && [ "$cur_guide" != "-1" ]; then
            /system/bin/cmd settings put global guide_notify_fw_current_step 10 >/dev/null 2>&1 || true
            echo "--- [HomeKey] Unlocked upper-key Home (guide_notify_fw_current_step ${cur_guide:-null} -> 10) ---" >> "$LOG"
        fi
    fi
    cur="$(/system/bin/cmd settings get global oobe_skip_update_mcu 2>/dev/null | tr -d '\r\n' || true)"
    if [ "$cur" = "1" ]; then
        [ -f "$NFC_DONE_FLAG" ] && [ "$setup_done" = "1" ] && touch "$OOBE_DONE_FLAG" 2>/dev/null || true
        rmdir "$OOBE_LOCK_DIR" 2>/dev/null || true
        return 0
    fi
    if /system/bin/cmd settings put global oobe_skip_update_mcu 1 >/dev/null 2>&1; then
        verify="$(/system/bin/cmd settings get global oobe_skip_update_mcu 2>/dev/null | tr -d '\r\n' || true)"
        if [ "$verify" = "1" ]; then
            {
                echo ""
                echo "--- [OOBE MCU Skip] Set global oobe_skip_update_mcu=1 (preserves full HeyTap phone pairing!) ---"
                if [ "$(/system/bin/cmd settings get global device_provisioned 2>/dev/null | tr -d '\r\n' || echo 0)" != "1" ]; then
                    /system/bin/cmd settings put system screen_off_timeout 120000 2>&1 || true
                    /system/bin/cmd activity force-stop com.heytap.wearable.oobe 2>&1 || true
                    /system/bin/cmd activity start-activity --activity-new-task --activity-clear-top \
                        -n com.heytap.wearable.oobe/com.heytap.wearable.oobe.activity.SplashActivity 2>&1 || true
                    /system/bin/input keyevent 224 2>&1 || true
                fi
                echo "--- [OOBE MCU Skip] Done (oobe_skip_update_mcu=$(/system/bin/cmd settings get global oobe_skip_update_mcu 2>/dev/null | tr -d '\r\n' || echo ?)) ---"
            } >> "$LOG"
            sync 2>/dev/null || true
            [ -f "$NFC_DONE_FLAG" ] && [ "$setup_done" = "1" ] && touch "$OOBE_DONE_FLAG" 2>/dev/null || true
            rc=0
        fi
    fi
    rmdir "$OOBE_LOCK_DIR" 2>/dev/null || true
    return "$rc"
}

ensure_adb_5555
ensure_wifi_modules
ensure_virtual_bezel || true
if [ -f /cache/.gw_want_boot_logcat ]; then
    snapshot "T+0s (early core)"
else
    log_hdr "Boot started (lightweight daily mode; touch /cache/.gw_want_boot_logcat for full snapshots)"
fi

# Fast watcher: set oobe_skip_update_mcu=1, enable virtual bezel (bezel_enable,1),
# whitelist HeyTap BT/OAF packages from Doze, unlock upper-key Home, enable clean NFC,
# disable BES2700 RTOS EnterPowerSaverModeService, sync vibrator intensity, install
# BakaSU-Wear.apk, MTManager.apk, WatchBackKey.apk, WatchBezelTune.apk,
# WatchLogRecorder.apk, WatchEngMenu.apk, WatchPhotoPicker.apk, WatchKeyRemap.apk & WatchMinimalMode.apk,
# and mirror grab_hw_touch_logs.sh on boot_completed.
(
    i=0
    while [ "$i" -lt 45 ]; do
        [ -f "$OOBE_DONE_FLAG" ] || enable_oobe_skip_mcu || true
        disable_rtos_powersaver || true
        ensure_bt_doze_keepalive || true
        ensure_virtual_bezel || true
        ensure_bakasu_manager || true
        ensure_mt_manager_and_script || true
        ensure_watch_back_app || true
        ensure_watch_bezel_app || true
        ensure_watch_log_recorder_app || true
        ensure_watch_eng_menu_app || true
        ensure_watch_photo_picker_app || true
        ensure_watch_key_remap_app || true
        ensure_watch_minimal_mode_app || true
        [ -f "$VIB_DONE_FLAG" ] || sync_vibrator_intensity || true
        if [ -f "$NFC_DONE_FLAG" ] && [ -f "$RTOS_PS_DONE_FLAG" ] && [ -f "$BT_KEEPALIVE_DONE_FLAG" ] && \
           [ -f "$BEZEL_DONE_FLAG" ] && [ -f "$BAKASU_DONE_FLAG" ] && [ -f "$MT_DONE_FLAG" ] && \
           [ -f "$BACK_DONE_FLAG" ] && [ -f "$BEZEL_APP_DONE_FLAG" ] && [ -f "$LOGREC_APP_DONE_FLAG" ] && \
           [ -f "$ENGMENU_APP_DONE_FLAG" ] && [ -f "$PHOTOPICKER_APP_DONE_FLAG" ] && \
           [ -f "$KEYREMAP_APP_DONE_FLAG" ] && [ -f "$MINIMALMODE_APP_DONE_FLAG" ] && \
           [ -f "$VIB_DONE_FLAG" ] && [ -f "$OOBE_DONE_FLAG" ]; then
            break
        fi
        if [ "$i" -lt 10 ]; then
            sleep 1
        else
            sleep 3
        fi
        i=$((i + 1))
    done
) >/dev/null 2>&1 &

for delay in 5 10 15 30 60; do
    sleep "$delay"
    ensure_adb_5555
    ensure_wifi_modules || true
    ensure_virtual_bezel || true
    enable_oobe_skip_mcu || true
    disable_rtos_powersaver || true
    ensure_bt_doze_keepalive || true
    ensure_bakasu_manager || true
    ensure_mt_manager_and_script || true
    ensure_watch_back_app || true
    ensure_watch_bezel_app || true
    ensure_watch_log_recorder_app || true
    ensure_watch_eng_menu_app || true
    ensure_watch_photo_picker_app || true
    ensure_watch_key_remap_app || true
    ensure_watch_minimal_mode_app || true
    sync_vibrator_intensity || true
    configure_x3_tools || true
    start_auto_hw_touch_collector || true
    mirror_crashes_to_cache || true
    if [ -f /cache/.gw_want_boot_logcat ]; then
        snapshot "T+${delay}s step"
    fi
done

# Ensure optional automatic hardware/touch log bundle finishes cleanly
if [ -n "$HWLOG_PID" ]; then
    wait "$HWLOG_PID" 2>/dev/null || true
fi

# Stay alive as a near-zero-CPU daemon (30 min screen-off / 10 min screen-on cadence)
# and skip settings/crash forks whenever the display is OFF so AP stays in Deep Doze.
while true; do
    if [ "$(cat /dev/.oww251_display_off 2>/dev/null | tr -d '\r\n' || echo 0)" = "1" ]; then
        sleep 1800
        continue
    fi
    sleep 600
    [ "$(cat /dev/.oww251_display_off 2>/dev/null | tr -d '\r\n' || echo 0)" = "1" ] && continue
    if [ -d /sys/class/net/wlan0 ] && command -v iw >/dev/null 2>&1; then
        iw dev wlan0 set power_save on >/dev/null 2>&1 || true
    fi
    sync_vibrator_intensity || true
    mirror_crashes_to_cache || true
done


