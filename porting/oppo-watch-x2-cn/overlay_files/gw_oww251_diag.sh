#!/system/bin/sh
# OWW251 on SM-L705F Stage-1 Early Boot Diagnostics & Wi-Fi ADB (:5555) Watchdog
# Writes persistent snapshots to /cache/oww251_boot.log and /cache/oww251_logcat.log
# so boot failures can be diagnosed immediately after rebooting to stock / TWRP.

LOG="/cache/oww251_boot.log"
LOGCAT="/cache/oww251_logcat.log"

# Rotate previous boot log once
[ -f "$LOG" ] && mv "$LOG" "${LOG}.prev" 2>/dev/null || true
[ -f "$LOGCAT" ] && mv "$LOGCAT" "${LOGCAT}.prev" 2>/dev/null || true

log_hdr() {
    {
        echo ""
        echo "============================================================"
        echo "[$(cat /proc/uptime 2>/dev/null || echo 0)] $1"
        echo "============================================================"
    } >> "$LOG"
}

# Start continuous background logcat recorder to /cache
if [ -x /system/bin/logcat ]; then
    /system/bin/logcat -b all -v threadtime -f "$LOGCAT" -r 2048 -n 2 >/dev/null 2>&1 &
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
            ro.gw_port.donor ro.gw_port.version ro.vndk.version ro.apex.updatable \
            ro.adb.secure ro.debuggable service.adb.tcp.port persist.adb.tcp.port \
            sys.usb.config sys.usb.state sys.use_memfd \
            persist.bluetooth.a2dp_offload.disabled persist.bluetooth.bluetooth_audio_hal.disabled \
            ro.crypto.state ro.crypto.type \
            ro.crypto.dm_default_key.options_format.version ro.crypto.set_dun \
            apexd.status vold.post_fs_data_done sys.boot_completed \
            vendor.vendor_dlkm.modules.ready hwservicemanager.ready \
            init.svc.hwservicemanager init.svc.servicemanager init.svc.vold \
            init.svc.adbd init.svc.surfaceflinger init.svc.bootanim init.svc.zygote \
            init.svc.audioserver init.svc.wificond init.svc.wlbtd \
            init.svc.vendor.gralloc-v1 init.svc.vendor.hwcomposer-3 \
            init.svc.vendor.sensors-hal-multihal init.svc.vendor.audio-hal \
            init.svc.vendor.wifi_hal_legacy init.svc.wpa_supplicant \
            init.svc.vendor.bluetooth-1-0 init.svc.vendor.gnss-2-1 \
            init.svc.sec-vibrator-aidl init.svc.vendor.light-samsung \
            init.svc.vendor.gatekeeper-default init.svc.vendor.nfc_hal_service \
            init.svc.oww_keymaster_soft init.svc.oww_allocator_bridge \
            init.svc.oww_composer_bridge init.svc.oww_health_bridge init.svc.oww_dcc_stub \
            init.svc.oww_sensors_bridge init.svc.oww_audio_bridge \
            init.svc.oww_wifi_bridge init.svc.oww_supplicant_bridge \
            init.svc.oww_light_bridge init.svc.oww_gatekeeper_bridge \
            init.svc.oww_nfc_bridge init.svc.oww_thermal_bridge; do
            printf "  %s=%s\n" "$p" "$(getprop "$p" 2>/dev/null)"
        done

        echo "--- DRM / Backlight / APEX / Input ---"
        ls -la /dev/dri /sys/class/drm /sys/class/backlight/panel /apex 2>&1 || true
        echo "backlight_brightness=$(cat /sys/class/backlight/panel/brightness 2>&1 || true)"

        echo "--- TCP 5555 (0x15B3) listening sockets & net ---"
        grep -i "15B3" /proc/net/tcp /proc/net/tcp6 2>&1 || echo "(port 5555 not listening yet)"
        ip addr 2>&1 || true

        echo "--- Key processes ---"
        ps -A 2>&1 | grep -E "PID|init|vold|apexd|servicemanager|adbd|surfaceflinger|bootanim|zygote|system_server|gralloc|allocator|composer|keymaster|health|dcc|sensor|audio|wifi|wpa|wlbtd|light|gatekeeper|nfc|thermal|bluetooth|gnss|vibrator|Hey" || true

        echo "--- Binder / HIDL HALs ---"
        service list 2>&1 | grep -iE "SurfaceFlinger|allocator|dcc|power|vibrator|light|battery|sensor|audio|wifi|supplicant|gatekeeper|nfc|window|activity" | head -n 60 || true
        LD_PRELOAD=/system/lib/libvintf_compat.so lshal -i 2>&1 | grep -iE "allocator|mapper|composer|keymaster|health|graphics|sensors|audio|wifi|supplicant|light|gatekeeper|nfc|thermal|bluetooth|gnss" | head -n 60 || true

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

ensure_adb_5555
snapshot "T+0s (early core)"

for delay in 5 10 15 30 60; do
    sleep "$delay"
    ensure_adb_5555
    snapshot "T+${delay}s step"
done

exit 0
