#!/system/bin/sh
# One-Tap Boot Log Exporter (run from stock Samsung One UI Watch after PW5 DSU reboot)
# Packs /cache/pw5_boot_logs/ into /sdcard/Download/pw5_boot_logs.tar.gz and prints key summary.
set -eu
export PATH=/system/bin:/vendor/bin:/data/adb/ksu/bin:/data/adb/ap/bin:/data/adb/magisk:/sbin:/bin

if [ "$(id -u)" -ne 0 ]; then
    SELF_ABS="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)/$(basename -- "$0")"
    exec su -c "/system/bin/sh '${SELF_ABS}'"
fi

SRC="/cache/pw5_boot_logs"
OUT="/sdcard/Download/pw5_boot_logs.tar.gz"

if [ ! -d "$SRC" ]; then
    echo "[ERROR] /cache/pw5_boot_logs 不存在！说明上次 DSU 启动未到达 post-fs 或尚未重启进新版 DSU。" >&2
    ls -la /cache 2>&1 || true
    exit 1
fi

mkdir -p /sdcard/Download "${SRC}/post_reboot_kernel/pstore"
{
    echo "ro.boot.bootreason=$(getprop ro.boot.bootreason 2>/dev/null || true)"
    echo "ro.boot.rststat=$(getprop ro.boot.rststat 2>/dev/null || true)"
    echo "sys.boot.reason=$(getprop sys.boot.reason 2>/dev/null || true)"
    echo "persist.sys.boot.reason=$(getprop persist.sys.boot.reason 2>/dev/null || true)"
    echo "--- /proc/reset_reason ---"
    cat /proc/reset_reason 2>&1 || true
} > "${SRC}/post_reboot_kernel/bootreason.txt" 2>&1 || true
[ -r /proc/reset_summary ] && cp -f /proc/reset_summary "${SRC}/post_reboot_kernel/reset_summary.html" 2>/dev/null || true
[ -r /proc/last_kmsg ] && tail -n 300 /proc/last_kmsg > "${SRC}/post_reboot_kernel/last_kmsg.txt" 2>/dev/null || true
if [ -d /sys/fs/pstore ]; then
    cp -f /sys/fs/pstore/* "${SRC}/post_reboot_kernel/pstore/" 2>/dev/null || true
fi
{
    ls -lt /data/vendor/log/wifi 2>&1 | head -n 30 || true
    ls -lt /data/log 2>&1 | head -n 30 || true
} > "${SRC}/post_reboot_kernel/vendor_logs.txt" 2>&1 || true

tar -czf "$OUT" -C /cache pw5_boot_logs
chmod 0644 "$OUT" 2>/dev/null || true

echo "========================================================================"
echo "[PASS] 已打包导出日志至: ${OUT} ($(stat -c%s "$OUT") B)"
echo "========================================================================"
echo "--- 0. post_reboot bootreason / reset_reason ---"
cat "${SRC}/post_reboot_kernel/bootreason.txt" 2>/dev/null || true
echo ""
echo "--- 1. timeline.txt ---"
tail -n 30 "${SRC}/latest/timeline.txt" 2>/dev/null || true
echo ""
echo "--- 2. logcat_crash.txt (tail 40) ---"
tail -n 40 "${SRC}/latest/logcat_crash.txt" 2>/dev/null || true
echo ""
echo "--- 3. logcat_errors.txt (tail 40) ---"
tail -n 40 "${SRC}/latest/logcat_errors.txt" 2>/dev/null || true
echo ""
echo "--- 4. dmesg_key.txt (tail 40) ---"
tail -n 40 "${SRC}/latest/dmesg_key.txt" 2>/dev/null || true
