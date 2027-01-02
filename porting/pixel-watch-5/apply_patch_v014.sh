#!/system/bin/sh
# =============================================================================
# One-Tap Zero-Argument MB-Level ZERO-WIPE Delta Patcher:
#   Pixel Watch 5 (Wear OS 7.1 / Android 17) v0.1.3 -> v0.1.4 (Full Pairing Diagnostics)
#
# Upgrades verified from SM-L705F v0.1.3 live `/cache/pw5_boot_logs/`:
#   1. Fixes stale `/cache/pw5_boot_logs/.collector.pid` PID reuse across reboots by
#      moving the lockfile to boot-volatile `/dev/.gw_pw5_bootlog.pid` + cmdline check
#      (guarantees EVERY reboot is recorded and rotated cleanly!).
#   2. Replaces broken `logcat -e` with full tag+message `pair_logcat.txt` extracted
#      from 30 MiB rolling `logcat_all.txt*` + bumps `persist.logd.size=4M`.
#   3. Enables full Bluetooth HCI packet capture (`persist.bluetooth.btsnooplogmode=full`
#      -> `/cache/pw5_boot_logs/latest/btsnoop/btsnoop_hci.log`) and VERBOSE logging for
#      SetupWizard / FastPair / WearBluetooth / BluetoothServer / WearableService / Checkin.
#   4. Grants SELinux pipe/fd/binder IPC for `system_server`/`bluetooth`/`nfc` <->
#      `gw_pw5_bootlog` so post-boot `dumpsys_pairing.txt` (`settings`, `activity top`,
#      `bluetooth_manager`, `companiondevice`, `connectivity`, `nfc`) succeeds cleanly.
#   5. Sets `ro.boot.product.hardware.sku=swp5100` to natively enable PW5's stock
#      `SetupWizardOverlayFastPairGoteriaBtWifi.apk` alongside `ro.oem.fastpair_id=66F8A5`.
#
# Usage on watch (from stock Samsung One UI Watch, e.g. tap in MT Manager):
#   sh /sdcard/pw5_patch_v014/apply_patch.sh
# =============================================================================
set -eu

export PATH=/system/bin:/vendor/bin:/data/adb/ksu/bin:/data/adb/ap/bin:/data/adb/magisk:/sbin:/usr/bin:/bin
unset LD_LIBRARY_PATH

SELF_DIR="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
SELF_ABS="${SELF_DIR}/$(basename -- "$0")"

if [ "$(id -u)" -ne 0 ]; then
    echo "[INFO] Requesting root via su..."
    exec su -c "/system/bin/sh '${SELF_ABS}'"
fi

GSI_STAT="$(gsi_tool status 2>&1 || true)"
echo "[INFO] Current gsi_tool status: ${GSI_STAT}"
if echo "$GSI_STAT" | grep -qi "running"; then
    echo "[ERROR] 当前正运行在 DSU 中！请先重启回三星原系统再运行增量补丁脚本。" >&2
    exit 1
fi
if ! echo "$GSI_STAT" | grep -qiE "installed|enabled|disabled"; then
    echo "[ERROR] 未检测到已安装的 DSU！请先刷入 v0.1 全量包后再打增量补丁。" >&2
    exit 1
fi

PATCH_FILE="${SELF_DIR}/system_v013_to_v014.bdp"
APPLIER_SRC="${SELF_DIR}/blkdelta_apply"
APPLIER_TMP="/data/local/tmp/pw5_blkdelta_apply"
TMP_OUT_IMG=""

V013_SYS_SHA="553ce394361287bf916689d850872b9d116b5ba5d904fb4e69160839f0260350"
V014_SYS_SHA="1a1fbdbc0fa9963ee5bb72a29be08faa480b71da5cee04994af71567b2d64da4"
V014_SYS_BYTES="1556414464"

if [ ! -f "$PATCH_FILE" ] || [ ! -f "$APPLIER_SRC" ]; then
    echo "[ERROR] 缺少 system_v013_to_v014.bdp 或 blkdelta_apply（请确认已完整解压补丁包）！" >&2
    exit 1
fi

ORIG_ENFORCE="$(getenforce 2>/dev/null || echo Unknown)"
cleanup() {
    rm -f "$APPLIER_TMP" 2>/dev/null || true
    if [ -n "$TMP_OUT_IMG" ] && [ -f "$TMP_OUT_IMG" ]; then
        rm -f "$TMP_OUT_IMG" 2>/dev/null || true
    fi
    if [ "$ORIG_ENFORCE" = "Enforcing" ]; then
        setenforce 1 2>/dev/null || true
    fi
}
trap cleanup EXIT INT TERM

# Clean any legacy persistent PID lockfile on /cache
rm -f /cache/pw5_boot_logs/.collector.pid 2>/dev/null || true

# 1. Auto-discover existing PW5 v0.1.3 (or already-patched v0.1.4) system.img on /sdcard,
#    or fall back directly to installed /data/gsi/dsu/system_gsi.0000
TARGET_DIR=""
SRC_IMG=""
DST_IMG=""
UPDATE_DIR_META=0

for cand in \
    /sdcard/pw5_dsu_v0.1 \
    /sdcard/Download/pw5_dsu_v0.1 \
    /storage/emulated/0/pw5_dsu_v0.1 \
    /storage/emulated/0/Download/pw5_dsu_v0.1 \
    /sdcard/pw5_zerowipe_v0.1.3 \
    /sdcard/Download/pw5_zerowipe_v0.1.3 \
    /sdcard/* /sdcard/Download/* /sdcard/*/*; do
    if [ -f "${cand}/system.img" ] && [ -f "${cand}/MANIFEST.env" ] && \
       grep -q "pixel-watch-5-goteria" "${cand}/MANIFEST.env" 2>/dev/null; then
        TARGET_DIR="$cand"
        SRC_IMG="${cand}/system.img"
        DST_IMG="${cand}/system.img"
        UPDATE_DIR_META=1
        break
    fi
done

if [ -z "$SRC_IMG" ] && [ -f /data/gsi/dsu/system_gsi.0000 ]; then
    echo "[INFO] /sdcard 未找到 PW5 解压目录，直接从已安装的 /data/gsi/dsu/system_gsi.0000 提取基底..."
    SRC_IMG="/data/gsi/dsu/system_gsi.0000"
    TMP_OUT_IMG="/data/local/tmp/pw5_system_v014.img"
    DST_IMG="$TMP_OUT_IMG"
fi

if [ -z "$SRC_IMG" ]; then
    echo "[ERROR] 找不到 PW5 v0.1.3 的 system.img（已检查 /sdcard 与 /data/gsi/dsu/system_gsi.0000）！" >&2
    exit 1
fi

echo "========================================================================"
echo " Pixel Watch 5 (Wear OS 7.1) MB-Level ZERO-WIPE Delta Patcher"
echo " Upgrade     : v0.1.3 -> v0.1.4 (Full Pairing Diagnostics + HCI btsnoop)"
echo " Source base : ${SRC_IMG}"
echo " Output image: ${DST_IMG}"
echo " Mode        : ZERO-WIPE（仅更新 system_gsi，保留 userdata/system_ext/product）"
echo "========================================================================"

# 2. Check free space (~1.6 GiB needed for atomic patched system.img temp file)
DST_PARENT="$(dirname "$DST_IMG")"
AVAIL_KB="$(df -Pk "$DST_PARENT" 2>/dev/null | awk 'NR==2 {print $4}' || echo 0)"
case "${AVAIL_KB:-}" in
    ''|*[!0-9]*) AVAIL_KB=0 ;;
esac
if [ "$AVAIL_KB" -gt 0 ] && [ "$AVAIL_KB" -lt 1650000 ]; then
    echo "[ERROR] ${DST_PARENT} 可用空间不足：$((AVAIL_KB / 1024)) MiB，至少需要 1650 MiB 临时空间。" >&2
    exit 1
fi

# 3. Stage static ARM32 blkdelta_apply to /data/local/tmp (bypasses /sdcard noexec)
cp -f "$APPLIER_SRC" "$APPLIER_TMP"
chmod 0755 "$APPLIER_TMP"

# 4. Verify base & apply BDP1 delta (idempotent if already at v0.1.4!)
echo "[INFO] Checking & patching system.img (v0.1.3 -> v0.1.4)..."
"$APPLIER_TMP" "$SRC_IMG" "$PATCH_FILE" "$DST_IMG"
rm -f "$APPLIER_TMP" 2>/dev/null || true

# Verify final size
OUT_BYTES="$(stat -c%s "$DST_IMG" | tr -d '[:space:]')"
if [ "$OUT_BYTES" != "$V014_SYS_BYTES" ]; then
    echo "[ERROR] Patched system.img size mismatch: got ${OUT_BYTES}, expected ${V014_SYS_BYTES}" >&2
    exit 1
fi

# Update /sdcard metadata if patched in-place
if [ "$UPDATE_DIR_META" -eq 1 ] && [ -n "$TARGET_DIR" ]; then
    if [ -f "${TARGET_DIR}/SHA256SUMS.txt" ]; then
        sed -i "s/^[0-9a-f]\{64\}  system\.img$/${V014_SYS_SHA}  system.img/" "${TARGET_DIR}/SHA256SUMS.txt" 2>/dev/null || true
    fi
    if [ -f "${TARGET_DIR}/MANIFEST.env" ]; then
        sed -i "s/^VERSION=.*/VERSION=pw5-dsu-v0.1.4-fullpairlog/" "${TARGET_DIR}/MANIFEST.env" 2>/dev/null || true
        sed -i "s/^SYSTEM_BYTES=.*/SYSTEM_BYTES=${V014_SYS_BYTES}/" "${TARGET_DIR}/MANIFEST.env" 2>/dev/null || true
    fi
fi

# Stage 1-tap boot log exporter to /sdcard
if [ -f "${SELF_DIR}/grab_boot_logs.sh" ]; then
    cp -f "${SELF_DIR}/grab_boot_logs.sh" /sdcard/grab_pw5_boot_logs.sh 2>/dev/null || true
    chmod 0755 /sdcard/grab_pw5_boot_logs.sh 2>/dev/null || true
fi

# 5. Handle Samsung RKP / BakaSU SELinux policy for gsid Binder FD transfer
CUR_CTX="$(cat /proc/self/attr/current 2>/dev/null | tr -d '\0' || id -Z 2>/dev/null || echo unknown)"
CUR_DOM="$(echo "$CUR_CTX" | sed -n 's/^[^:]*:[^:]*:\([^:]*\):.*/\1/p')"
[ -n "$CUR_DOM" ] || CUR_DOM="su"

if [ "$ORIG_ENFORCE" = "Enforcing" ]; then
    setenforce 0 2>/dev/null || true
fi
NOW_ENFORCE="$(getenforce 2>/dev/null || echo Unknown)"
if [ "$NOW_ENFORCE" = "Enforcing" ]; then
    RULES="allow gsid $CUR_DOM fd use; allow gsid $CUR_DOM fifo_file { read getattr ioctl }; allow gsid fuse file { read getattr ioctl }; allow gsid media_rw_data_file file { read getattr ioctl }; allow gsid shell_data_file file { read getattr ioctl }; allow gsid sdcardfs file { read getattr ioctl }; allow gsid vfat file { read getattr ioctl }; allow gsid tmpfs file { read getattr ioctl }; allow $CUR_DOM gsid binder { call transfer }; allow gsid $CUR_DOM binder { call transfer }"
    for tool in /data/adb/ksud /data/adb/ksu/bin/ksud /data/adb/apd /data/adb/ap/bin/magiskpolicy /system/bin/ksud /vendor/bin/ksud; do
        if [ -x "$tool" ]; then
            case "$(basename "$tool")" in
                ksud|apd) "$tool" sepolicy patch "$RULES" && break || true ;;
                magiskpolicy) "$tool" --live "$RULES" && break || true ;;
            esac
        fi
    done
fi

# 6. Replace ONLY system_gsi in-place (NEVER wipe userdata_gsi / system_ext_gsi / product_gsi!)
echo "[INFO] Installing patched system.img into system_gsi (${OUT_BYTES} bytes, ZERO-WIPE)..."
gsi_tool cancel 2>/dev/null || true
gsi_tool create-partition \
    --install-dir /data/gsi/dsu/ \
    --partition-name system \
    --size "$OUT_BYTES" < "$DST_IMG"

gsi_tool enable --single-boot
FINAL_STAT="$(gsi_tool status 2>&1 || true)"

echo ""
echo "========================================================================"
echo "[SUCCESS] PW5 v0.1.3 -> v0.1.4 (全量配对诊断 + HCI 抓包版) 刷入完成！"
echo "Final gsi_tool status:"
echo "$FINAL_STAT"
echo ""
echo "下一步："
echo "  1. 如需清空旧配对数据从配对码重新开始，打完本补丁后可直接在原全量包目录运行 install.sh 重建空白 userdata_gsi。"
echo "  2. 手机提前开代理/VPN、删除蓝牙里旧 Pixel Watch 记录，电量 >= 50% 重启进 DSU 测试配对。"
echo "  3. 若仍失败，回三星原系统运行 su -c \"sh /sdcard/grab_pw5_boot_logs.sh\"，导出含 btsnoop_hci.log + dumpsys_pairing.txt + pair_logcat.txt 的全量日志。"
echo "========================================================================"
