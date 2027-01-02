#!/system/bin/sh
# =============================================================================
# One-Tap Zero-Argument MB-Level ZERO-WIPE Delta Patcher:
#   Pixel Watch 5 (Wear OS 7.1 / Android 17) v0.1 -> v0.1.1 (/cache boot-log)
#
# Patches existing PW5 v0.1 system.img using a compact BDP1 block-delta patch
# (MB-level instead of 1.1 GiB!), verifies exact bit-for-bit SHA-256, and
# replaces ONLY `system_gsi` via `gsi_tool create-partition` while strictly
# preserving `userdata_gsi`, `system_ext_gsi`, and `product_gsi`!
#
# Auto-discovers v0.1 base either in `/sdcard/pw5_dsu_v0.1/system.img` OR
# directly from installed `/data/gsi/dsu/system_gsi.0000` if you deleted /sdcard copy.
#
# Usage on watch (from stock Samsung One UI Watch, e.g. tap in MT Manager):
#   sh /sdcard/pw5_patch_v011/apply_patch.sh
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

PATCH_FILE="${SELF_DIR}/system_v010_to_v011.bdp"
APPLIER_SRC="${SELF_DIR}/blkdelta_apply"
APPLIER_TMP="/data/local/tmp/pw5_blkdelta_apply"
TMP_OUT_IMG=""

V010_SYS_SHA="9da7408a61e8afc40b3db9203d48ad4628d69a59bcdfe14e20945b0f42f30b4c"
V011_SYS_SHA="e44c3714af0dfdef8cb8b7eba3c45eec455a4dda40a877b0936da8746fe279f8"
V011_SYS_BYTES="1556242432"

if [ ! -f "$PATCH_FILE" ] || [ ! -f "$APPLIER_SRC" ]; then
    echo "[ERROR] 缺少 system_v010_to_v011.bdp 或 blkdelta_apply（请确认已完整解压补丁包）！" >&2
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

# 1. Locate existing PW5 v0.1 (or already-patched v0.1.1) system.img on /sdcard,
#    or fall back to installed /data/gsi/dsu/system_gsi.0000
TARGET_DIR=""
SRC_IMG=""
DST_IMG=""
UPDATE_DIR_META=0

for cand in \
    /sdcard/pw5_dsu_v0.1 \
    /sdcard/Download/pw5_dsu_v0.1 \
    /storage/emulated/0/pw5_dsu_v0.1 \
    /storage/emulated/0/Download/pw5_dsu_v0.1 \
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
    echo "[INFO] /sdcard 未找到 v0.1 解压目录，直接从已安装的 /data/gsi/dsu/system_gsi.0000 提取基底..."
    SRC_IMG="/data/gsi/dsu/system_gsi.0000"
    TMP_OUT_IMG="/data/local/tmp/pw5_system_v011.img"
    DST_IMG="$TMP_OUT_IMG"
fi

if [ -z "$SRC_IMG" ]; then
    echo "[ERROR] 找不到 PW5 v0.1 的 system.img（已检查 /sdcard 与 /data/gsi/dsu/system_gsi.0000）！" >&2
    exit 1
fi

echo "========================================================================"
echo " Pixel Watch 5 (Wear OS 7.1) MB-Level ZERO-WIPE Delta Patcher"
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

# 4. Verify base & apply BDP1 delta (idempotent if already at v0.1.1!)
echo "[INFO] Checking & patching system.img (v0.1 -> v0.1.1)..."
"$APPLIER_TMP" "$SRC_IMG" "$PATCH_FILE" "$DST_IMG"
rm -f "$APPLIER_TMP" 2>/dev/null || true

# Verify final size (64-bit safe via awk)
OUT_BYTES="$(stat -c%s "$DST_IMG" | tr -d '[:space:]')"
if [ "$OUT_BYTES" != "$V011_SYS_BYTES" ]; then
    echo "[ERROR] Patched system.img size mismatch: got ${OUT_BYTES}, expected ${V011_SYS_BYTES}" >&2
    exit 1
fi

# Update /sdcard/pw5_dsu_v0.1 metadata if patched in-place
if [ "$UPDATE_DIR_META" -eq 1 ] && [ -n "$TARGET_DIR" ]; then
    if [ -f "${TARGET_DIR}/SHA256SUMS.txt" ]; then
        sed -i "s/^[0-9a-f]\{64\}  system\.img$/${V011_SYS_SHA}  system.img/" "${TARGET_DIR}/SHA256SUMS.txt" 2>/dev/null || true
    fi
    if [ -f "${TARGET_DIR}/MANIFEST.env" ]; then
        sed -i "s/^VERSION=.*/VERSION=pw5-dsu-v0.1.1-bootlog/" "${TARGET_DIR}/MANIFEST.env" 2>/dev/null || true
        sed -i "s/^SYSTEM_BYTES=.*/SYSTEM_BYTES=${V011_SYS_BYTES}/" "${TARGET_DIR}/MANIFEST.env" 2>/dev/null || true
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
echo "[SUCCESS] PW5 v0.1 -> v0.1.1 增量补丁刷入完成（零清数据）！"
echo "Final gsi_tool status:"
echo "$FINAL_STAT"
echo ""
echo "下一步："
echo "  1. 确认电量 >= 50% 后重启进入 PW5 DSU（日志自动写入 /cache/pw5_boot_logs/）。"
echo "  2. 重启回三星原系统后执行：su -c \"sh /sdcard/grab_pw5_boot_logs.sh\""
echo "     即可一键导出 /sdcard/Download/pw5_boot_logs.tar.gz！"
echo "========================================================================"
