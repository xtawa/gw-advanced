#!/system/bin/sh
# =============================================================================
# One-Tap Zero-Argument Reboot to Existing ColorOS DSU (NO DATA WIPE!)
#
# Re-enables the already-installed DSU in /data/gsi/dsu/dsu using --single-boot
# (one-shot rollback safety preserved; userdata_gsi is NEVER wiped) and reboots
# straight back into ColorOS Watch X2 DSU.
#
# Usage on watch (no arguments needed):
#   sh /sdcard/reboot_to_dsu.sh
# =============================================================================
set -eu

export PATH=/system/bin:/vendor/bin:/data/adb/ksu/bin:/data/adb/ap/bin:/data/adb/magisk:/sbin:/usr/bin:/bin
unset LD_LIBRARY_PATH

SELF_DIR="$(cd "$(dirname "$0")" && pwd)"
SELF_ABS="${SELF_DIR}/$(basename "$0")"

if [ "$(id -u)" -ne 0 ]; then
    echo "[INFO] Requesting root via su..."
    exec su -c "/system/bin/sh '${SELF_ABS}'"
fi

if ! command -v gsi_tool >/dev/null 2>&1; then
    echo "[ERROR] gsi_tool not found in PATH." >&2
    exit 1
fi

GSI_STAT="$(gsi_tool status 2>&1 || true)"
echo "[INFO] Current gsi_tool status: ${GSI_STAT}"

if echo "$GSI_STAT" | grep -qiE "^normal$|not installed|no gsi"; then
    echo "[ERROR] No installed DSU found in /data/gsi/dsu! Please install DSU first." >&2
    exit 1
fi

echo "[INFO] Re-enabling installed DSU (one-shot, preserving ALL userdata)..."
if ! gsi_tool enable --single-boot 2>/dev/null; then
    if ! gsi_tool enable -s 2>/dev/null; then
        # If DSU is already marked enabled, status will reflect enabled/running.
        NEW_STAT="$(gsi_tool status 2>&1 || true)"
        if ! echo "$NEW_STAT" | grep -qiE "enabled|running"; then
            echo "[ERROR] Failed to enable existing DSU (status: ${NEW_STAT})." >&2
            exit 1
        fi
    fi
fi

echo "[PASS] DSU enabled (userdata preserved, one-shot rollback safe)."
gsi_tool status || true
echo "[INFO] Syncing filesystems and rebooting into ColorOS DSU in 2s..."
sync
sleep 2
reboot
