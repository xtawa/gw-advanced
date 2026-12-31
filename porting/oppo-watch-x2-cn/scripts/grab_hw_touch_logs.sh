#!/system/bin/sh
# ==============================================================================
# OPPO Watch X2 (OWW251) on SM-L705F — Comprehensive Hardware, Touch, Virtual
# Bezel & Software Update Diagnostic Log Collector
#
# Run directly on the watch shell (e.g. `sh /sdcard/grab_hw_touch_logs.sh` or
# `su -c "sh /sdcard/grab_hw_touch_logs.sh"`). Works with or without root;
# running as root (uid 0) enables kernel tsp/bezel toggle & /cache log access.
#
# Output archive:
#   /sdcard/Download/oww251_hw_touch_logs_<timestamp>.tar.gz
#   (also mirrored to /cache/oww251_hw_touch_logs_latest.tar.gz if writable)
# ==============================================================================

set +e

AUTO_MODE=0
CAPTURE_SECS=20
if [ "${1:-}" = "--auto" ]; then
    AUTO_MODE=1
    CAPTURE_SECS=45
fi

TS="$(date +%Y%m%d_%H%M%S 2>/dev/null || echo 00000000_000000)"
WORK="/data/local/tmp/oww251_hwlog_${TS}"
mkdir -p "$WORK" 2>/dev/null || {
    WORK="/sdcard/Download/oww251_hwlog_${TS}"
    mkdir -p "$WORK" 2>/dev/null
}
mkdir -p "$WORK/live" "$WORK/hw" "$WORK/sys" "$WORK/cache_logs" "$WORK/crashes" 2>/dev/null

UID_CUR="$(id -u 2>/dev/null || echo '?')"
if [ "$AUTO_MODE" -eq 0 ]; then
    echo "============================================================"
    echo " OWW251 硬件 / 触控 / 虚拟表圈 / OTA 综合日志采集工具"
    echo " 工作目录: $WORK (uid=$UID_CUR)"
    echo "============================================================"
fi

# Helper: run command with bounded wait (Android toybox timeout compatible)
run_to() {
    sec="$1"
    shift
    if command -v timeout >/dev/null 2>&1; then
        timeout "$sec" "$@"
    else
        "$@"
    fi
}

# ------------------------------------------------------------------------------
# 1. Virtual Bezel Live Enable Test (Zinitix ZTM730 sec_cmd: bezel_enable,1)
# ------------------------------------------------------------------------------
[ "$AUTO_MODE" -eq 0 ] && { echo ""; echo "[1/6] 检查并尝试开启虚拟表圈 (bezel_enable,1) ..."; }
{
    echo "=== BEFORE bezel_enable ==="
    echo "uid=$UID_CUR selinux=$(getenforce 2>&1) auto_mode=$AUTO_MODE"
    ls -la /sys/class/sec/tsp/ 2>&1
    for f in enabled cmd_status cmd_result cmd_list; do
        if [ -r "/sys/class/sec/tsp/$f" ]; then
            echo "--- /sys/class/sec/tsp/$f ---"
            cat "/sys/class/sec/tsp/$f" 2>&1
            echo ""
        fi
    done

    if [ -w /sys/class/sec/tsp/cmd ]; then
        echo "=== Sending bezel_enable,1 -> /sys/class/sec/tsp/cmd ==="
        echo "bezel_enable,1" > /sys/class/sec/tsp/cmd 2>&1
        sleep 1
        echo "cmd_status: $(cat /sys/class/sec/tsp/cmd_status 2>&1)"
        echo "cmd_result: $(cat /sys/class/sec/tsp/cmd_result 2>&1)"
    else
        echo "WARN: /sys/class/sec/tsp/cmd not writable (uid=$UID_CUR)"
    fi

    echo "=== dmesg sec_input / bezel / ztm730 (tail 60) ==="
    dmesg 2>&1 | grep -iE "sec_input|ztm730|bezel|detent|palm" | tail -n 60
} > "$WORK/hw/01_tsp_bezel_test.txt" 2>&1

[ "$AUTO_MODE" -eq 0 ] && grep -E "cmd_result:|WARN:|bezel:" "$WORK/hw/01_tsp_bezel_test.txt" | tail -n 8

# ------------------------------------------------------------------------------
# 2. Interactive / Auto LIVE Capture: Touch + App Launch + Virtual Bezel
# ------------------------------------------------------------------------------
if [ "$AUTO_MODE" -eq 0 ]; then
    echo ""
    echo "============================================================"
    echo "[2/6] 即将开始 ${CAPTURE_SECS} 秒实时触控 + 应用点击 + 虚拟表圈采集！"
    echo "请在倒计时开始后依次操作："
    echo "  1) 点击 2~3 个打不开的应用图标"
    echo "  2) 在屏幕右侧半圈上下滑动虚拟表圈数次"
    echo "  3) （可选）轻按一下实体按键"
    echo "============================================================"
    echo "3 秒后开始采集..."
    sleep 1; echo "2..."
    sleep 1; echo "1..."
    sleep 1; echo ">>> 开始采集（${CAPTURE_SECS} 秒）！请操作手表！ <<<"
fi

# Enable framework crown dispatch debug logging during live capture
PREV_CROWN_DBG="$(getprop debug.crown_dispatch 2>/dev/null)"
setprop debug.crown_dispatch 1 2>/dev/null

# Snapshot current logcat timestamp marker
logcat -b all -t 1 > "$WORK/live/00_logcat_marker.txt" 2>&1

# Record raw input events (getevent -lt) + live logcat in parallel
getevent -lt > "$WORK/live/01_getevent_lt.txt" 2>&1 &
PID_GE="$!"

logcat -v threadtime -T 1 > "$WORK/live/02_live_logcat_full.txt" 2>&1 &
PID_LC="$!"

# Also capture kernel sec_input/bezel events during the capture window
dmesg -T 2>/dev/null | tail -n 30 > "$WORK/live/03_dmesg_before.txt" 2>&1 || dmesg | tail -n 30 > "$WORK/live/03_dmesg_before.txt" 2>&1

sec="$CAPTURE_SECS"
while [ "$sec" -gt 0 ]; do
    if [ "$AUTO_MODE" -eq 0 ] && [ $((sec % 5)) -eq 0 ]; then
        echo "  剩余 ${sec} 秒..."
    fi
    sleep 1
    sec=$((sec - 1))
done

kill "$PID_GE" "$PID_LC" 2>/dev/null
wait "$PID_GE" "$PID_LC" 2>/dev/null

dmesg -T 2>/dev/null | tail -n 120 > "$WORK/live/04_dmesg_after.txt" 2>&1 || dmesg | tail -n 120 > "$WORK/live/04_dmesg_after.txt" 2>&1
setprop debug.crown_dispatch "${PREV_CROWN_DBG:-0}" 2>/dev/null

# Extract focused touch / launcher / crown / crash view from live logcat
grep -iE "InputReader|InputDispatcher|EventHub|ViewRootImpl|ActivityTaskManager|ActivityManager|WindowManager|HeyLauncher|AllApps|HeySecurity|PackageManager|Oplus|crown|rotary|bezel|detent|sec_input|AndroidRuntime|FATAL|Exception|SecurityException|Error|denied" \
    "$WORK/live/02_live_logcat_full.txt" > "$WORK/live/05_live_touch_app_focused.txt" 2>&1

[ "$AUTO_MODE" -eq 0 ] && echo ">>> 实时采集完成！(getevent 行数: $(wc -l < "$WORK/live/01_getevent_lt.txt" 2>/dev/null || echo 0)) <<<"

# ------------------------------------------------------------------------------
# 3. Trigger Software Update (HeyOTA) check & capture OTA logs
# ------------------------------------------------------------------------------
echo ""
echo "[3/6] 触发一次软件更新 (HeyOTA) 检测并抓取日志..."
{
    echo "=== Triggering MANUAL_OTA_UPDATE_CHECK ==="
    am broadcast -a oppo.intent.ota.MANUAL_OTA_UPDATE_CHECK -p com.heytap.wearable.ota 2>&1
    sleep 4
    echo "=== HeyOTA / StdID / OpenID recent logcat ==="
    logcat -d -v threadtime | grep -iE "HeyOTA|QueryOTA|RequestBuilder|ResponseParser|OTAStrategy|StdID|OpenID|iota\.coloros|com\.heytap\.wearable\.ota" | tail -n 150
} > "$WORK/sys/01_ota_check.txt" 2>&1

# ------------------------------------------------------------------------------
# 4. Comprehensive Hardware Subsystems Dump (Input, Display, Power/Charging,
#    Thermal, Sensors, Audio, Vibrator, Wi-Fi, BT/OAF, GNSS, NFC, Telephony)
# ------------------------------------------------------------------------------
echo "[4/6] 采集全量硬件子系统状态（输入/显示/充电/电池/传感器/音频/震动/无线）..."

# 4a. Input devices, IDC, keylayouts
{
    echo "=== /proc/bus/input/devices ==="
    cat /proc/bus/input/devices 2>&1
    echo ""
    echo "=== getevent -p ==="
    getevent -p 2>&1
    echo ""
    echo "=== /system/usr/idc ==="
    for f in /system/usr/idc/*.idc /vendor/usr/idc/*.idc; do
        [ -f "$f" ] || continue
        echo "--- $f ---"
        cat "$f" 2>&1
    done
    echo ""
    echo "=== /system/usr/keylayout (custom) ==="
    for f in /system/usr/keylayout/s2mpw05*.kl /system/usr/keylayout/gpio*.kl /vendor/usr/keylayout/*.kl; do
        [ -f "$f" ] || continue
        echo "--- $f ---"
        cat "$f" 2>&1
    done
    echo ""
    echo "=== dumpsys input ==="
    run_to 10 dumpsys input 2>&1
} > "$WORK/hw/02_input_full.txt" 2>&1

# 4b. Display / SurfaceFlinger / Backlight / Panel / DRM
{
    echo "=== Backlight / LCD / DRM sysfs ==="
    for p in /sys/class/backlight/* /sys/class/lcd/* /sys/class/drm/card0*; do
        [ -e "$p" ] || continue
        echo "--- $p ---"
        for f in "$p"/*; do
            [ -f "$f" ] && [ -r "$f" ] || continue
            bn="$(basename "$f")"
            case "$bn" in
                uevent|brightness|max_brightness|actual_brightness|bl_power|power_state|status|enabled|modes|dpms|lcd_type|window_type|alpm|hbm|acl_set|brightness_table)
                    echo "  $bn = $(head -c 256 "$f" 2>/dev/null | tr '\n' ' ')"
                    ;;
            esac
        done
    done
    echo ""
    echo "=== dumpsys display ==="
    run_to 10 dumpsys display 2>&1
    echo ""
    echo "=== dumpsys SurfaceFlinger --list ==="
    run_to 10 dumpsys SurfaceFlinger --list 2>&1
    echo ""
    echo "=== dumpsys SurfaceFlinger (head 250) ==="
    run_to 10 dumpsys SurfaceFlinger 2>&1 | head -n 250
} > "$WORK/hw/03_display_panel.txt" 2>&1

# 4c. Battery / Wireless Charging / Power / Thermal (critical for charging fixes!)
{
    echo "=== /sys/class/power_supply/* ==="
    for ps in /sys/class/power_supply/*; do
        [ -d "$ps" ] || continue
        echo "--- $ps ---"
        for f in "$ps"/*; do
            [ -f "$f" ] && [ -r "$f" ] || continue
            bn="$(basename "$f")"
            case "$bn" in
                uevent|type|status|online|present|capacity|voltage_now|voltage_avg|current_now|current_avg|charge_type|charge_now|charge_full|charge_counter|temp|health|batt_temp|chg_type|wc_status|wc_enable|wpc_en|tx_enable|input_current_limit|constant_charge_current)
                    echo "  $bn: $(head -c 512 "$f" 2>/dev/null | tr '\n' '; ')"
                    ;;
            esac
        done
    done
    echo ""
    echo "=== /sys/class/thermal/thermal_zone* ==="
    for tz in /sys/class/thermal/thermal_zone*; do
        [ -d "$tz" ] || continue
        echo "  $(basename "$tz"): type=$(cat "$tz/type" 2>/dev/null) temp=$(cat "$tz/temp" 2>/dev/null)"
    done
    echo ""
    echo "=== dumpsys battery ==="
    run_to 10 dumpsys battery 2>&1
    echo ""
    echo "=== dumpsys power ==="
    run_to 10 dumpsys power 2>&1
    echo ""
    echo "=== dumpsys thermalservice ==="
    run_to 10 dumpsys thermalservice 2>&1
    echo ""
    echo "=== dumpsys deviceidle ==="
    run_to 10 dumpsys deviceidle 2>&1
    echo ""
    echo "=== dumpsys batterystats --charged (head 220) ==="
    run_to 15 dumpsys batterystats --charged 2>&1 | head -n 220
    echo ""
    echo "=== dumpsys alarm (wakeup stats tail 160) ==="
    run_to 10 dumpsys alarm 2>&1 | tail -n 160
    echo ""
    echo "=== dumpsys sensorservice (active connections, head 120) ==="
    run_to 10 dumpsys sensorservice 2>&1 | head -n 120
    echo ""
    echo "=== Kernel wakeup sources (/sys/kernel/debug/wakeup_sources or /sys/class/wakeup) ==="
    if [ -r /sys/kernel/debug/wakeup_sources ]; then
        head -n 120 /sys/kernel/debug/wakeup_sources 2>&1
    elif [ -d /sys/class/wakeup ]; then
        for ws in /sys/class/wakeup/wakeup*; do
            [ -d "$ws" ] || continue
            echo "  $(cat "$ws/name" 2>/dev/null): active=$(cat "$ws/active_count" 2>/dev/null) total_ms=$(cat "$ws/total_time_ms" 2>/dev/null) max_ms=$(cat "$ws/max_time_ms" 2>/dev/null)"
        done | head -n 120
    fi
} > "$WORK/hw/04_power_charging_thermal.txt" 2>&1

# 4d. Sensors (SSP / Exynos multihal / PPG / ECG / Accel / Gyro / Baro / Mag)
{
    echo "=== Sensor device nodes & sysfs ==="
    ls -la /dev/*ssp* /dev/*sensor* /dev/*hrm* /dev/*ecg* /dev/*ppg* /dev/iio* 2>&1
    ls -la /sys/class/sensors/ 2>&1
    for sd in /sys/class/sensors/*; do
        [ -d "$sd" ] || continue
        echo "--- $sd ---"
        for f in name vendor raw_data enable delay poll_delay; do
            [ -r "$sd/$f" ] && echo "  $f=$(head -c 128 "$sd/$f" 2>/dev/null | tr '\n' ' ')"
        done
    done
    echo ""
    echo "=== dumpsys sensorservice ==="
    run_to 12 dumpsys sensorservice 2>&1
} > "$WORK/hw/05_sensors.txt" 2>&1

# 4e. Audio & Vibrator / Haptics
{
    echo "=== /proc/asound ==="
    cat /proc/asound/cards 2>&1
    cat /proc/asound/pcm 2>&1
    echo ""
    echo "=== Vibrator / Haptics sysfs ==="
    ls -la /sys/class/timed_output/ /sys/class/leds/ /sys/devices/virtual/timed_output/ 2>&1
    for vd in /sys/class/timed_output/* /sys/class/leds/*vib* /sys/class/leds/*haptic*; do
        [ -d "$vd" ] || continue
        echo "--- $vd ---"
        ls -la "$vd" 2>&1
    done
    echo ""
    echo "=== dumpsys vibrator ==="
    run_to 10 dumpsys vibrator 2>&1
    echo ""
    echo "=== dumpsys audio ==="
    run_to 10 dumpsys audio 2>&1
    echo ""
    echo "=== dumpsys media.audio_flinger (head 250) ==="
    run_to 10 dumpsys media.audio_flinger 2>&1 | head -n 250
    echo ""
    echo "=== dumpsys media.audio_policy (head 250) ==="
    run_to 10 dumpsys media.audio_policy 2>&1 | head -n 250
} > "$WORK/hw/06_audio_vibrator.txt" 2>&1

# 4f. Wireless: Wi-Fi, Bluetooth, OAF, GNSS/Location, NFC, Telephony, Modules
{
    echo "=== lsmod ==="
    lsmod 2>&1
    echo ""
    echo "=== ip addr / route ==="
    ip addr 2>&1
    ip route 2>&1
    echo ""
    echo "=== dumpsys wifi (head 220) ==="
    run_to 10 dumpsys wifi 2>&1 | head -n 220
    echo ""
    echo "=== dumpsys bluetooth_manager (head 250) ==="
    run_to 10 dumpsys bluetooth_manager 2>&1 | head -n 250
    echo ""
    echo "=== dumpsys location (head 180) ==="
    run_to 10 dumpsys location 2>&1 | head -n 180
    echo ""
    echo "=== dumpsys nfc ==="
    run_to 8 dumpsys nfc 2>&1
    echo ""
    echo "=== dumpsys connectivity (head 150) ==="
    run_to 10 dumpsys connectivity 2>&1 | head -n 150
} > "$WORK/hw/07_wireless_bt_wifi_gnss_nfc.txt" 2>&1

# ------------------------------------------------------------------------------
# 5. System State: Props, Features, Packages, Settings, Processes, HALs, SELinux
# ------------------------------------------------------------------------------
echo "[5/6] 采集系统属性、服务列表、安装包、进程、SELinux 与全量日志..."

getprop > "$WORK/sys/02_getprop.txt" 2>&1
pm list features | sort > "$WORK/sys/03_pm_features.txt" 2>&1
pm list packages -f | sort > "$WORK/sys/04_pm_packages.txt" 2>&1
{
    echo "=== settings global ==="
    settings list global 2>&1
    echo "=== settings secure ==="
    settings list secure 2>&1
    echo "=== settings system ==="
    settings list system 2>&1
} > "$WORK/sys/05_settings.txt" 2>&1

{
    echo "=== uname / uptime / df / mount ==="
    uname -a 2>&1
    uptime 2>&1
    df -h 2>&1
    mount 2>&1
    echo ""
    echo "=== ls /data/app /data/adb /system/reserve ==="
    ls -la /data/app 2>&1
    ls -la /data/adb /data/adb/modules 2>&1
    ls -la /system/reserve 2>&1
    echo ""
    echo "=== ps -A ==="
    ps -A -o PID,PPID,UID,USER,RSS,VSZ,S,NAME 2>&1 || ps -A 2>&1
    echo ""
    echo "=== service list ==="
    service list 2>&1
    echo ""
    echo "=== lshal (summary) ==="
    run_to 10 lshal --neat 2>&1 || true
    echo ""
    echo "=== dumpsys activity top ==="
    run_to 10 dumpsys activity top 2>&1 | head -n 180
    echo ""
    echo "=== dumpsys window windows (head 220) ==="
    run_to 10 dumpsys window windows 2>&1 | head -n 220
} > "$WORK/sys/06_system_services_procs.txt" 2>&1

# Full logcat & full dmesg & SELinux AVC summary
logcat -b all -d -v threadtime > "$WORK/sys/07_logcat_all.txt" 2>&1
dmesg > "$WORK/sys/08_dmesg_full.txt" 2>&1
grep -h "avc:.*denied" "$WORK/sys/07_logcat_all.txt" "$WORK/sys/08_dmesg_full.txt" 2>/dev/null \
    | sed 's/pid=[0-9]*//g; s/ino=[0-9]*//g' | sort -u > "$WORK/sys/09_selinux_avc_unique.txt" 2>&1

# Copy persisted boot/seed logs from /cache & recent crashes
for f in /cache/oww251_boot.log /cache/oww251_reserve_seed.log; do
    [ -r "$f" ] && cp "$f" "$WORK/cache_logs/" 2>/dev/null
done
if [ "$AUTO_MODE" -eq 0 ]; then
    for f in /cache/oww251_logcat.log /cache/oww251_logcat.log.1; do
        [ -r "$f" ] && cp "$f" "$WORK/cache_logs/" 2>/dev/null
    done
fi

ls -lt /data/tombstones 2>/dev/null | head -n 20 > "$WORK/crashes/tombstones_list.txt" 2>&1
for tb in $(ls -t /data/tombstones/tombstone_* 2>/dev/null | head -n 5); do
    [ -r "$tb" ] && head -n 180 "$tb" > "$WORK/crashes/$(basename "$tb")_head.txt" 2>/dev/null
done
ls -lt /data/anr 2>/dev/null | head -n 10 > "$WORK/crashes/anr_list.txt" 2>&1
for anr in $(ls -t /data/anr/* 2>/dev/null | head -n 2); do
    [ -r "$anr" ] && head -n 200 "$anr" > "$WORK/crashes/$(basename "$anr")_head.txt" 2>/dev/null
done

# ------------------------------------------------------------------------------
# 6. Pack compressed tar.gz archive (atomic write to /cache + /sdcard/Download)
# ------------------------------------------------------------------------------
[ "$AUTO_MODE" -eq 0 ] && echo "[6/6] 正在打包压缩日志..."
mkdir -p /sdcard/Download 2>/dev/null
if [ "$AUTO_MODE" -eq 1 ]; then
    CACHE_OUT="/cache/oww251_hw_touch_logs.tar.gz"
    CACHE_TMP="/cache/.oww251_hw_touch_logs.tar.gz.tmp"
    [ -f "$CACHE_OUT" ] && mv "$CACHE_OUT" "${CACHE_OUT}.prev" 2>/dev/null || true
    tar -czf "$CACHE_TMP" -C "$(dirname "$WORK")" "$(basename "$WORK")" 2>&1
    if [ -s "$CACHE_TMP" ]; then
        mv "$CACHE_TMP" "$CACHE_OUT" 2>/dev/null
        chmod 0644 "$CACHE_OUT" 2>/dev/null || true
        cp "$CACHE_OUT" /sdcard/Download/oww251_hw_touch_logs.tar.gz 2>/dev/null || true
        SZ="$(wc -c < "$CACHE_OUT" 2>/dev/null | tr -d ' ')"
        echo "ts=${TS} bytes=${SZ} path=${CACHE_OUT}" > /cache/oww251_hw_touch_logs.done 2>/dev/null || true
        rm -rf "$WORK" 2>/dev/null
    else
        rm -f "$CACHE_TMP" 2>/dev/null || true
    fi
else
    OUT="/sdcard/Download/oww251_hw_touch_logs_${TS}.tar.gz"
    tar -czf "$OUT" -C "$(dirname "$WORK")" "$(basename "$WORK")" 2>&1
    if [ -s "$OUT" ]; then
        cp "$OUT" /cache/oww251_hw_touch_logs_latest.tar.gz 2>/dev/null || true
        SZ="$(wc -c < "$OUT" 2>/dev/null | tr -d ' ')"
        echo "============================================================"
        echo " 采集完成！"
        echo " 压缩包路径: $OUT ($SZ bytes)"
        echo " 镜像备份:   /cache/oww251_hw_touch_logs_latest.tar.gz"
        echo " 请将该 .tar.gz 上传到 Google Drive 或发给我分析。"
        echo "============================================================"
        rm -rf "$WORK" 2>/dev/null
    else
        echo "打包失败！原始文件保留在: $WORK"
    fi
fi
