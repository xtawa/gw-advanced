#!/system/bin/sh
# =============================================================================
# One-Tap Zero-Argument MB-Level ZERO-WIPE Dual-Partition Delta Patcher:
#   Xiaomi Watch 6 CN (lingxi, HyperOS 4.0) v0.1.7 -> v0.1.8
#   (320dpi UI/QS/Icons/About Fix + Background Blur + Top/Bottom Hardware Key Fix +
#    SmartBrief + Asia/Shanghai Timezone + Auto-Brightness + 1Hz CpcRemote Fix +
#    SPP Worker + SET_SYSTEM_TIME + Real Battery + Phase 1 HealthSensorBridge)
#
# Summary of v0.1.8 changes:
#   1. [P0] Display DPI & Blur (`system.img` + SELinux):
#      - Sets `ro.surface_flinger.supports_background_blur=1` + `background_blur_enable=1`
#        so SurfaceFlinger enables SkiaGL background blur (Control Center / widgets).
#      - Sets `qemu.sf.lcd_density=320` + `ro.config.density_override=320` (labeled
#        `exported_config_prop` in `plat_property_contexts`) overriding SM-L705F vendor
#        340 dpi -> restores native 3-column Control Center, unclipped 96px launcher
#        icons, and properly fitted About Watch screen.
#   2. [P0] Hardware Key Layout Fix (`system.img`):
#      - Swaps SM-L705F `s2mpw05-power-keys.kl` (top-right 116 -> `STEM_PRIMARY`) and
#        `gpio_keys.kl` (bottom-right 580 -> `POWER`) to match lingxi Watch 6 layout.
#   3. [P0] SmartBrief / Timezone / Brightness / Audio UX (`system.img`):
#      - One-time zero-wipe migration enables SmartBrief (`key_smart_assistant_*`),
#        defaults `persist.sys.timezone=Asia/Shanghai`, enables STK31E15 auto-brightness
#        (lowering blinding 240/255 initial brightness to 100), fixes missing `ACH_*.ogg`
#        ringtone/alarm defaults (`Sunrise.mp3` / `MiRemix.ogg`), and captures compact
#        `display_sensor_input.txt` (`wm density`, `dumpsys sensorservice`, `getevent -p`).
#   4. [P0] SPP Reliability, Time Sync & Real Battery (`system_ext.img`):
#      - Spawns dedicated `MiwearSppWorker` thread per accepted SPP client socket (fixes
#        fast reconnect race after HFP/bonding drop).
#      - Parses and applies `SET_SYSTEM_TIME (id=3)` via `AlarmManager`, encrypts
#        post-auth `COMPANION_CAPABILITY (id=31)`, serves live `BatteryManager` status
#        in `DeviceStatus (id=1)`, and allows `persist.sys.miwear.psn` override.
#   5. [P1] Power, MCU Features & Phase 1 HealthSensorBridge (`system_ext.img` + SELinux):
#      - Bypasses `MediaOffloadService` `CpcRemote.addRemoteCallback` + `nativeStart()`
#        to eliminate the infinite 1 Hz `/sys/class/rpmsg_ping_class/rpmsg-ping-ap` poll.
#      - Adds event-driven `HealthSensorBridge` (60s batched step counter, off-body
#        interrupt, strictly on-demand HR with instant off-body/screen-off auto-stop ->
#        0 mW idle PPG, one-shot LPS28DFW barometer + calibration store on
#        `/miwear/smallapps/barometer`, persistent `/miwear/fitness/*` config sync,
#        and ContentObserver sync for Power Saver / DND / Raise-to-Wake).
#      - Relabels remaining 4 `vendor_qcom_boot_prop` keys to `exported_system_prop`
#        and permits `hal_power_default` search on `sysfs_batteryinfo`.
#   6. `userdata_gsi` & `product_gsi` are 100% preserved (ZERO-WIPE!).
#
# Usage on watch (from stock Samsung One UI Watch, e.g. tap in MT Manager):
#   sh /sdcard/lingxi_patch_v018/apply_patch.sh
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
    echo "[ERROR] 未检测到已安装的 DSU！请先刷入 v0.1 -> v0.1.7 后再打 v0.1.8 增量补丁。" >&2
    exit 1
fi

SYS_PATCH="${SELF_DIR}/system_v017_to_v018.bdp"
SEXT_PATCH="${SELF_DIR}/system_ext_v017_to_v018.bdp"
APPLIER_SRC="${SELF_DIR}/blkdelta_apply"
APPLIER_TMP="/data/local/tmp/lingxi_blkdelta_apply"
TMP_SYS_IMG=""
TMP_SEXT_IMG=""

V017_SYS_SHA="2f4af32a9b867af3336b2a9b97eb2fc59d597747334e9e9cfbeaaec43274543b"
V018_SYS_SHA="4c2b2d441798dab8fd8a08067857daa3dda992747006ceae90689505c1a84e11"
V018_SYS_BYTES="1029402624"

V017_SEXT_SHA="88f71fdaab0bc75e1dbb7426c1ae829b9d885d6d148411b50cd050bb595f8b55"
V018_SEXT_SHA="195a387ceac627ffa611fef8116ced6f75a229393580a9aea452a2f7cbb0b651"
V018_SEXT_BYTES="63094784"

if [ ! -f "$SYS_PATCH" ] || [ ! -f "$SEXT_PATCH" ] || [ ! -f "$APPLIER_SRC" ]; then
    echo "[ERROR] 缺少 system_v017_to_v018.bdp / system_ext_v017_to_v018.bdp 或 blkdelta_apply（请确认已完整解压补丁包）！" >&2
    exit 1
fi

ORIG_ENFORCE="$(getenforce 2>/dev/null || echo Unknown)"
cleanup() {
    rm -f "$APPLIER_TMP" 2>/dev/null || true
    [ -n "$TMP_SYS_IMG" ] && rm -f "$TMP_SYS_IMG" 2>/dev/null || true
    [ -n "$TMP_SEXT_IMG" ] && rm -f "$TMP_SEXT_IMG" 2>/dev/null || true
    if [ "$ORIG_ENFORCE" = "Enforcing" ]; then
        setenforce 1 2>/dev/null || true
    fi
}
trap cleanup EXIT INT TERM

# 1. Auto-discover existing lingxi bundle dir on /sdcard, or fall back to /data/gsi/dsu/*_gsi.0000
TARGET_DIR=""
SRC_SYS=""
DST_SYS=""
SRC_SEXT=""
DST_SEXT=""
UPDATE_DIR_META=0

for cand in \
    /sdcard/lingxi_hyperos4_dsu_v0.1 \
    /sdcard/Download/lingxi_hyperos4_dsu_v0.1 \
    /storage/emulated/0/lingxi_hyperos4_dsu_v0.1 \
    /storage/emulated/0/Download/lingxi_hyperos4_dsu_v0.1 \
    /sdcard/* /sdcard/Download/* /sdcard/*/*; do
    if [ -f "${cand}/system.img" ] && [ -f "${cand}/system_ext.img" ] && [ -f "${cand}/MANIFEST.env" ] && \
       grep -q "xiaomi-watch-6-cn-lingxi" "${cand}/MANIFEST.env" 2>/dev/null; then
        TARGET_DIR="$cand"
        SRC_SYS="${cand}/system.img"
        DST_SYS="${cand}/system.img"
        SRC_SEXT="${cand}/system_ext.img"
        DST_SEXT="${cand}/system_ext.img"
        UPDATE_DIR_META=1
        break
    fi
done

if [ -z "$SRC_SYS" ] && [ -f /data/gsi/dsu/system_gsi.0000 ]; then
    echo "[INFO] /sdcard 未找到完整 lingxi 解压目录，直接从已安装的 /data/gsi/dsu/system_gsi.0000 提取 system 基底..."
    SRC_SYS="/data/gsi/dsu/system_gsi.0000"
    TMP_SYS_IMG="/data/local/tmp/lingxi_system_v018.img"
    DST_SYS="$TMP_SYS_IMG"
fi

if [ -z "$SRC_SEXT" ] && [ -f /data/gsi/dsu/system_ext_gsi.0000 ]; then
    echo "[INFO] 直接从已安装的 /data/gsi/dsu/system_ext_gsi.0000 提取 system_ext 基底..."
    SRC_SEXT="/data/gsi/dsu/system_ext_gsi.0000"
    TMP_SEXT_IMG="/data/local/tmp/lingxi_system_ext_v018.img"
    DST_SEXT="$TMP_SEXT_IMG"
fi

if [ -z "$SRC_SYS" ] || [ -z "$SRC_SEXT" ]; then
    echo "[ERROR] 找不到 lingxi v0.1.7 的 system.img 或 system_ext.img（已检查 /sdcard 与 /data/gsi/dsu/）！" >&2
    exit 1
fi

echo "========================================================================"
echo " Xiaomi Watch 6 (HyperOS 4.0) MB-Level ZERO-WIPE Dual Delta Patcher"
echo " Upgrade        : v0.1.7 -> v0.1.8 (320dpi/Blur/Keys/SmartBrief/Sensors)"
echo " System base    : ${SRC_SYS} -> ${DST_SYS}"
echo " SystemExt base : ${SRC_SEXT} -> ${DST_SEXT}"
echo " Mode           : ZERO-WIPE（仅原地更新 system_gsi + system_ext_gsi，保留 userdata/product）"
echo "========================================================================"

check_space() {
    _dir="$1"
    _need_kb="$2"
    _avail_kb="$(df -Pk "$_dir" 2>/dev/null | awk 'NR==2 {print $4}' || echo 0)"
    case "${_avail_kb:-}" in
        ''|*[!0-9]*) _avail_kb=0 ;;
    esac
    if [ "$_avail_kb" -gt 0 ] && [ "$_avail_kb" -lt "$_need_kb" ]; then
        echo "[ERROR] ${_dir} 可用空间不足：$((_avail_kb / 1024)) MiB，至少需要 $((_need_kb / 1024)) MiB 临时空间。" >&2
        exit 1
    fi
}
check_space "$(dirname "$DST_SYS")" 1100000

cp -f "$APPLIER_SRC" "$APPLIER_TMP"
chmod 0755 "$APPLIER_TMP"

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

gsi_tool cancel 2>/dev/null || true

# Patch & install system.img (v0.1.7 -> v0.1.8)
echo "[INFO] [1/2] Checking & patching system.img (v0.1.7 -> v0.1.8)..."
"$APPLIER_TMP" "$SRC_SYS" "$SYS_PATCH" "$DST_SYS"
OUT_SYS_BYTES="$(stat -c%s "$DST_SYS" | tr -d '[:space:]')"
if [ "$OUT_SYS_BYTES" != "$V018_SYS_BYTES" ]; then
    echo "[ERROR] Patched system.img size mismatch: got ${OUT_SYS_BYTES}, expected ${V018_SYS_BYTES}" >&2
    exit 1
fi
echo "[INFO] [1/2] Installing patched system.img into system_gsi (${OUT_SYS_BYTES} bytes, ZERO-WIPE)..."
gsi_tool create-partition \
    --install-dir /data/gsi/dsu/ \
    --partition-name system \
    --size "$OUT_SYS_BYTES" < "$DST_SYS"
if [ -n "$TMP_SYS_IMG" ]; then
    rm -f "$TMP_SYS_IMG" 2>/dev/null || true
    TMP_SYS_IMG=""
fi

# Patch & install system_ext.img (v0.1.7 -> v0.1.8)
check_space "$(dirname "$DST_SEXT")" 120000
echo "[INFO] [2/2] Checking & patching system_ext.img (v0.1.7 -> v0.1.8)..."
"$APPLIER_TMP" "$SRC_SEXT" "$SEXT_PATCH" "$DST_SEXT"
rm -f "$APPLIER_TMP" 2>/dev/null || true

OUT_SEXT_BYTES="$(stat -c%s "$DST_SEXT" | tr -d '[:space:]')"
if [ "$OUT_SEXT_BYTES" != "$V018_SEXT_BYTES" ]; then
    echo "[ERROR] Patched system_ext.img size mismatch: got ${OUT_SEXT_BYTES}, expected ${V018_SEXT_BYTES}" >&2
    exit 1
fi
echo "[INFO] [2/2] Installing patched system_ext.img into system_ext_gsi (${OUT_SEXT_BYTES} bytes, ZERO-WIPE)..."
gsi_tool create-partition \
    --install-dir /data/gsi/dsu/ \
    --partition-name system_ext \
    --size "$OUT_SEXT_BYTES" < "$DST_SEXT"
if [ -n "$TMP_SEXT_IMG" ]; then
    rm -f "$TMP_SEXT_IMG" 2>/dev/null || true
    TMP_SEXT_IMG=""
fi

if [ "$UPDATE_DIR_META" -eq 1 ] && [ -n "$TARGET_DIR" ]; then
    if [ -f "${TARGET_DIR}/SHA256SUMS.txt" ]; then
        sed -i "s/^[0-9a-f]\{64\}  system\.img$/${V018_SYS_SHA}  system.img/" "${TARGET_DIR}/SHA256SUMS.txt" 2>/dev/null || true
        sed -i "s/^[0-9a-f]\{64\}  system_ext\.img$/${V018_SEXT_SHA}  system_ext.img/" "${TARGET_DIR}/SHA256SUMS.txt" 2>/dev/null || true
    fi
    if [ -f "${TARGET_DIR}/MANIFEST.env" ]; then
        sed -i "s/^VERSION=.*/VERSION=lingxi-hyperos4-dsu-v0.1.8/" "${TARGET_DIR}/MANIFEST.env" 2>/dev/null || true
        sed -i "s/^SYSTEM_BYTES=.*/SYSTEM_BYTES=${OUT_SYS_BYTES}/" "${TARGET_DIR}/MANIFEST.env" 2>/dev/null || true
        sed -i "s/^SYSTEM_EXT_BYTES=.*/SYSTEM_EXT_BYTES=${OUT_SEXT_BYTES}/" "${TARGET_DIR}/MANIFEST.env" 2>/dev/null || true
    fi
fi

if [ -f "${SELF_DIR}/grab_boot_logs.sh" ]; then
    cp -f "${SELF_DIR}/grab_boot_logs.sh" /sdcard/grab_hyperos_boot_logs.sh 2>/dev/null || true
    chmod 0755 /sdcard/grab_hyperos_boot_logs.sh 2>/dev/null || true
fi

gsi_tool enable --single-boot
FINAL_STAT="$(gsi_tool status 2>&1 || true)"

echo ""
echo "========================================================================"
echo "[SUCCESS] HyperOS 4.0 (lingxi) v0.1.7 -> v0.1.8 无损双分区增量补丁刷入完成！"
echo "  - userdata_gsi 与 product_gsi 已完整保留"
echo "  - 已修复：320dpi 原生分辨率（3列控制中心/图标不再裁切/关于本机完整显示）、"
echo "            SurfaceFlinger 高斯模糊、上下实体按键映射、智能简报、东八区时区、"
echo "            自动亮度、默认铃声、MediaOffload 1Hz 轮询耗电、SPP 独立连接线程、"
echo "            SET_SYSTEM_TIME 时钟同步、真实电量汇报、Phase 1 低功耗健康传感器桥接。"
echo "  - gsi_tool status: ${FINAL_STAT}"
echo "  - 请重启手表进入 HyperOS 4.0 v0.1.8；如需导出完整日志（含传感器与中键扫描码），"
echo "    重启回三星后运行：sh /sdcard/grab_hyperos_boot_logs.sh"
echo "========================================================================"
