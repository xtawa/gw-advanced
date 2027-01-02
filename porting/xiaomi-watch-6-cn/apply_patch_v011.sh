#!/system/bin/sh
# =============================================================================
# One-Tap Zero-Argument MB-Level ZERO-WIPE Delta Patcher:
#   Xiaomi Watch 6 CN (lingxi, HyperOS 4.0) v0.1 -> v0.1.1 (~9.6 MiB)
#
# Fixes verified from real SM-L705F v0.1 first-boot logs:
#   1. [P0] Sets `media.settings.xml=/vendor/etc/media_profiles_V1_0.xml` in
#      `/system/build.prop` (fixes 62/62 zygote SIGABRT in MediaProfiles.cpp:1217).
#   2. [P1] Exports ARM32 EABI `sched_setattr(380)` / `sched_getattr(381)` from
#      `/system/lib/libbinder_ndk.so` (fixes `vendor.sensors-hal-multihal` SIGSEGV
#      at pc=0x0 inside `sensors.default.so`).
#   3. [P1] Adds `vendor.google_clockwork.displayoffload2.IDisplayOffload/default`
#      and `vendor.google_clockwork.healthservices.IHealthServices/default` to
#      `plat_service_contexts`, plus Samsung vendor props to `plat_property_contexts`
#      and `hal_sensors_default` sysfs_ski_display rules in `202504.cil`.
#   4. [P2] Removes Xiaomi-only `displaylightcalibration.rc` and eliminates the
#      4-second `lshal` permissive AVC loop in `gw_hyperos_bootlog.sh`.
#
# Usage on watch (from stock Samsung One UI Watch, e.g. tap in MT Manager):
#   sh /sdcard/lingxi_patch_v011/apply_patch.sh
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

PATCH_FILE="${SELF_DIR}/system_v01_to_v011.bdp"
APPLIER_SRC="${SELF_DIR}/blkdelta_apply"
APPLIER_TMP="/data/local/tmp/lingxi_blkdelta_apply"
TMP_OUT_IMG=""

V01_SYS_SHA="911ce1e1d7989fa89d314ed2681f17a4212faeabe615a369da40cbd33739e94d"
V011_SYS_SHA="eada0af7f9baab778558d24d2b7c2d93e0fff78b026efb05436484389043c5f8"
V011_SYS_BYTES="1031430144"

if [ ! -f "$PATCH_FILE" ] || [ ! -f "$APPLIER_SRC" ]; then
    echo "[ERROR] 缺少 system_v01_to_v011.bdp 或 blkdelta_apply（请确认已完整解压补丁包）！" >&2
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

# 1. Auto-discover existing lingxi v0.1 (or already-patched v0.1.1) system.img on /sdcard,
#    or fall back directly to installed /data/gsi/dsu/system_gsi.0000
TARGET_DIR=""
SRC_IMG=""
DST_IMG=""
UPDATE_DIR_META=0

for cand in \
    /sdcard/lingxi_hyperos4_dsu_v0.1 \
    /sdcard/Download/lingxi_hyperos4_dsu_v0.1 \
    /storage/emulated/0/lingxi_hyperos4_dsu_v0.1 \
    /storage/emulated/0/Download/lingxi_hyperos4_dsu_v0.1 \
    /sdcard/* /sdcard/Download/* /sdcard/*/*; do
    if [ -f "${cand}/system.img" ] && [ -f "${cand}/MANIFEST.env" ] && \
       grep -q "xiaomi-watch-6-cn-lingxi" "${cand}/MANIFEST.env" 2>/dev/null; then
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
    TMP_OUT_IMG="/data/local/tmp/lingxi_system_v011.img"
    DST_IMG="$TMP_OUT_IMG"
fi

if [ -z "$SRC_IMG" ]; then
    echo "[ERROR] 找不到 lingxi v0.1 的 system.img（已检查 /sdcard 与 /data/gsi/dsu/system_gsi.0000）！" >&2
    exit 1
fi

echo "========================================================================"
echo " Xiaomi Watch 6 (HyperOS 4.0) MB-Level ZERO-WIPE Delta Patcher"
echo " Upgrade     : v0.1 -> v0.1.1 (Zygote MediaProfiles + Sensors + SELinux)"
echo " Source base : ${SRC_IMG}"
echo " Output image: ${DST_IMG}"
echo " Mode        : ZERO-WIPE（仅更新 system_gsi，保留 userdata/system_ext/product）"
echo "========================================================================"

# 2. Check free space (~1.05 GiB needed for atomic patched system.img temp file)
DST_PARENT="$(dirname "$DST_IMG")"
AVAIL_KB="$(df -Pk "$DST_PARENT" 2>/dev/null | awk 'NR==2 {print $4}' || echo 0)"
case "${AVAIL_KB:-}" in
    ''|*[!0-9]*) AVAIL_KB=0 ;;
esac
if [ "$AVAIL_KB" -gt 0 ] && [ "$AVAIL_KB" -lt 1100000 ]; then
    echo "[ERROR] ${DST_PARENT} 可用空间不足：$((AVAIL_KB / 1024)) MiB，至少需要 1100 MiB 临时空间。" >&2
    exit 1
fi

# 3. Stage ARM32 PIE blkdelta_apply to /data/local/tmp (bypasses /sdcard noexec)
cp -f "$APPLIER_SRC" "$APPLIER_TMP"
chmod 0755 "$APPLIER_TMP"

# 4. Verify base & apply BDP1 delta (idempotent if already at v0.1.1!)
echo "[INFO] Checking & patching system.img (v0.1 -> v0.1.1)..."
"$APPLIER_TMP" "$SRC_IMG" "$PATCH_FILE" "$DST_IMG"
rm -f "$APPLIER_TMP" 2>/dev/null || true

# Verify final size
OUT_BYTES="$(stat -c%s "$DST_IMG" | tr -d '[:space:]')"
if [ "$OUT_BYTES" != "$V011_SYS_BYTES" ]; then
    echo "[ERROR] Patched system.img size mismatch: got ${OUT_BYTES}, expected ${V011_SYS_BYTES}" >&2
    exit 1
fi

# Update /sdcard metadata if patched in-place
if [ "$UPDATE_DIR_META" -eq 1 ] && [ -n "$TARGET_DIR" ]; then
    if [ -f "${TARGET_DIR}/SHA256SUMS.txt" ]; then
        sed -i "s/^[0-9a-f]\{64\}  system\.img$/${V011_SYS_SHA}  system.img/" "${TARGET_DIR}/SHA256SUMS.txt" 2>/dev/null || true
    fi
    if [ -f "${TARGET_DIR}/MANIFEST.env" ]; then
        sed -i "s/^VERSION=.*/VERSION=lingxi-hyperos4-dsu-v0.1.1/" "${TARGET_DIR}/MANIFEST.env" 2>/dev/null || true
        sed -i "s/^SYSTEM_BYTES=.*/SYSTEM_BYTES=${V011_SYS_BYTES}/" "${TARGET_DIR}/MANIFEST.env" 2>/dev/null || true
    fi
fi

# Stage latest 1-tap boot log grabber to /sdcard
if [ -f "${SELF_DIR}/grab_boot_logs.sh" ]; then
    cp -f "${SELF_DIR}/grab_boot_logs.sh" /sdcard/grab_hyperos_boot_logs.sh 2>/dev/null || true
    chmod 0755 /sdcard/grab_hyperos_boot_logs.sh 2>/dev/null || true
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
echo "[SUCCESS] HyperOS 4.0 (lingxi) v0.1 -> v0.1.1 零清空增量补丁刷入完成！"
echo "Final gsi_tool status:"
echo "$FINAL_STAT"
echo ""
echo "接下来直接重启手表即可进入 HyperOS 4.0 v0.1.1（本次会启动 system_server 并进入开机向导/桌面）。"
echo "若需回传日志，重启回三星原系统后运行 /sdcard/grab_hyperos_boot_logs.sh 即可。"
echo "========================================================================"
