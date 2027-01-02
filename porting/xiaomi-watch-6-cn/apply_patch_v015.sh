#!/system/bin/sh
# =============================================================================
# One-Tap Zero-Argument MB-Level ZERO-WIPE Dual-Partition Delta Patcher:
#   Xiaomi Watch 6 CN (lingxi, HyperOS 4.0) v0.1.4 -> v0.1.5
#   (MAC/BoardID/PSN AboutFragment Fix + BT Discovery/MiBeacon Unbound/FE95 UUID +
#    Bluetooth SELinux Fix + AOSP NfcNciApex Takeover + OOBE Bootlog Polish)
#
# Summary of v0.1.5 changes:
#   1. [P0] Pairing Discovery & MiBeacon (`system_ext.img`):
#      - Fixes MiBeacon unbound bit (`0x58` unbound / `0x59` bonded), adds
#        explicit `0xFE95` Service UUID in primary legacy advertisement, unifies
#        BT adapter name (`Xiaomi Watch 6 XXXX`), and enables bounded 120s
#        Classic BT discoverability while QR page is open.
#      - Refreshes live adapter identity + replays `sendSystemCpcBluetoothStatus(1)`
#        when Samsung `scsc_bt` publishes `persist.service.bdroid.bdaddr`.
#   2. [P0] AboutFragment Identity (`system.img` + `system_ext.img`):
#      - Mirrors BT MAC to `mcu.ro.factory.mac_bt` (`gw_l705f_port.rc` +
#        `McuSettingsStore`) AND `Settings.Secure["mcu.ro.factory.mac_bt"]`
#        (populates `Mac地址` without touching bootclasspath `cpc-extension.jar`).
#      - Sets `ro.boot.boardid=11` (`MP`) and `persist.device.psn` (`序列号`).
#   3. [P1] Bluetooth SELinux Cleanup (`system.img` + `system_ext.img`):
#      - Labels `vendor.bluetooth_fw_ver` (`vendor_bluetooth_prop`) and relabels
#        the 3 Qualcomm A2DP priority keys in `system_ext_property_contexts` to
#        `bluetooth_config_prop`.
#   4. [P1] NFC AOSP Takeover (`system_ext.img` + `system.img`):
#      - Removes Qualcomm `system_ext/app/NQNfcNci` so `lingxi`'s AOSP
#        `/apex/com.android.nfcservices/priv-app/NfcNciApex` binds cleanly to
#        SM-L705F `sn220u` AIDL NFC HAL (fixes `tombstone_22` 90s watchdog abort),
#        and labels `ro.csc.` -> `exported_system_prop`.
#   5. [P2] OOBE Diagnostics (`system.img`):
#      - Fixes `oobe.txt` focus capture (`dumpsys -t 3 window displays`),
#        latches `cpc_delivery=observed` per `system_server` PID, and redacts
#        `persist.device.psn` / `persist.service.bdroid.bdaddr`.
#   6. `userdata_gsi` & `product_gsi` are 100% preserved (ZERO-WIPE!).
#
# Usage on watch (from stock Samsung One UI Watch, e.g. tap in MT Manager):
#   sh /sdcard/lingxi_patch_v015/apply_patch.sh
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
    echo "[ERROR] 未检测到已安装的 DSU！请先刷入 v0.1 -> v0.1.4 后再打 v0.1.5 增量补丁。" >&2
    exit 1
fi

SYS_PATCH="${SELF_DIR}/system_v014_to_v015.bdp"
SEXT_PATCH="${SELF_DIR}/system_ext_v014_to_v015.bdp"
APPLIER_SRC="${SELF_DIR}/blkdelta_apply"
APPLIER_TMP="/data/local/tmp/lingxi_blkdelta_apply"
TMP_SYS_IMG=""
TMP_SEXT_IMG=""

V014_SYS_SHA="ba717c788ee477f55362d9866295fb2d21816abb65845ed5be846690b592081a"
V015_SYS_SHA="2f4af32a9b867af3336b2a9b97eb2fc59d597747334e9e9cfbeaaec43274543b"
V015_SYS_BYTES="1029402624"

V014_SEXT_SHA="0e817a0e9d73257ef60b12c17fbfd9a807de95add69548f0c189e8f6791f9812"
V015_SEXT_SHA="338bc599ff0c6b35783186abb671ad672881844a17f0bda20de8723e4262906e"
V015_SEXT_BYTES="63074304"

if [ ! -f "$SYS_PATCH" ] || [ ! -f "$SEXT_PATCH" ] || [ ! -f "$APPLIER_SRC" ]; then
    echo "[ERROR] 缺少 system_v014_to_v015.bdp / system_ext_v014_to_v015.bdp 或 blkdelta_apply（请确认已完整解压补丁包）！" >&2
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
    TMP_SYS_IMG="/data/local/tmp/lingxi_system_v015.img"
    DST_SYS="$TMP_SYS_IMG"
fi

if [ -z "$SRC_SEXT" ] && [ -f /data/gsi/dsu/system_ext_gsi.0000 ]; then
    echo "[INFO] 直接从已安装的 /data/gsi/dsu/system_ext_gsi.0000 提取 system_ext 基底..."
    SRC_SEXT="/data/gsi/dsu/system_ext_gsi.0000"
    TMP_SEXT_IMG="/data/local/tmp/lingxi_system_ext_v015.img"
    DST_SEXT="$TMP_SEXT_IMG"
fi

if [ -z "$SRC_SYS" ] || [ -z "$SRC_SEXT" ]; then
    echo "[ERROR] 找不到 lingxi v0.1.4 的 system.img 或 system_ext.img（已检查 /sdcard 与 /data/gsi/dsu/）！" >&2
    exit 1
fi

echo "========================================================================"
echo " Xiaomi Watch 6 (HyperOS 4.0) MB-Level ZERO-WIPE Dual Delta Patcher"
echo " Upgrade        : v0.1.4 -> v0.1.5 (BT Discovery + MAC/PSN + AOSP NFC)"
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

# Patch & install system.img (v0.1.4 -> v0.1.5)
echo "[INFO] [1/2] Checking & patching system.img (v0.1.4 -> v0.1.5)..."
"$APPLIER_TMP" "$SRC_SYS" "$SYS_PATCH" "$DST_SYS"
OUT_SYS_BYTES="$(stat -c%s "$DST_SYS" | tr -d '[:space:]')"
if [ "$OUT_SYS_BYTES" != "$V015_SYS_BYTES" ]; then
    echo "[ERROR] Patched system.img size mismatch: got ${OUT_SYS_BYTES}, expected ${V015_SYS_BYTES}" >&2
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

# Patch & install system_ext.img (v0.1.4 -> v0.1.5)
check_space "$(dirname "$DST_SEXT")" 120000
echo "[INFO] [2/2] Checking & patching system_ext.img (v0.1.4 -> v0.1.5)..."
"$APPLIER_TMP" "$SRC_SEXT" "$SEXT_PATCH" "$DST_SEXT"
rm -f "$APPLIER_TMP" 2>/dev/null || true

OUT_SEXT_BYTES="$(stat -c%s "$DST_SEXT" | tr -d '[:space:]')"
if [ "$OUT_SEXT_BYTES" != "$V015_SEXT_BYTES" ]; then
    echo "[ERROR] Patched system_ext.img size mismatch: got ${OUT_SEXT_BYTES}, expected ${V015_SEXT_BYTES}" >&2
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
        sed -i "s/^[0-9a-f]\{64\}  system\.img$/${V015_SYS_SHA}  system.img/" "${TARGET_DIR}/SHA256SUMS.txt" 2>/dev/null || true
        sed -i "s/^[0-9a-f]\{64\}  system_ext\.img$/${V015_SEXT_SHA}  system_ext.img/" "${TARGET_DIR}/SHA256SUMS.txt" 2>/dev/null || true
    fi
    if [ -f "${TARGET_DIR}/MANIFEST.env" ]; then
        sed -i "s/^VERSION=.*/VERSION=lingxi-hyperos4-dsu-v0.1.5/" "${TARGET_DIR}/MANIFEST.env" 2>/dev/null || true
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
echo "[SUCCESS] HyperOS 4.0 (lingxi) v0.1.4 -> v0.1.5 无损双分区增量补丁刷入完成！"
echo "  - userdata_gsi 与 product_gsi 已完整保留"
echo "  - 已修复：蓝牙广播未绑定标志 + FE95 UUID + 120s 经典蓝牙可发现 + 蓝牙名统一、"
echo "            关于本机 MAC/序列号/硬件版本(MP) 显示、蓝牙 SELinux 属性、"
echo "            AOSP NfcNciApex 接管 (修复 NQNfcNci 看门狗崩溃)、OOBE 焦点/CPC 日志"
echo "Final gsi_tool status:"
echo "$FINAL_STAT"
echo ""
echo "接下来直接重启手表即可进入 HyperOS 4.0 v0.1.5 测试小米运动健康蓝牙发现与配对！"
echo "若需回传日志，重启回三星原系统后运行 /sdcard/grab_hyperos_boot_logs.sh 即可。"
echo "========================================================================"
