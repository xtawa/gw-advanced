#!/system/bin/sh
# =============================================================================
# One-Tap Zero-Argument KB-Level ZERO-WIPE Single-Partition Delta Patcher:
#   Xiaomi Watch 6 CN (lingxi, HyperOS 4.0) v0.1.5 -> v0.1.6
#   (Real Watch 6 eSIM Identity PID=34487/q61lte + Native SetupWizard BT SSP
#    Pairing Bridge + Vela-v5 SPP Framing + Complete Mi Fitness Bind & Auth)
#
# Summary of v0.1.6 changes (`system_ext.img` ONLY, ~0.87 MiB delta):
#   1. [P0] Real Xiaomi Watch 6 eSIM Identity (verified from physical Watch 6 QR):
#      - Default PID `34487` (`0x86B7`, aligned across MiBeacon `0xFE95` and QR
#        `https://hlth.io.mi.com/download?redir=34487&name=Xiaomi%20Watch%206%20eSIM&mac=<MAC>`),
#        model `miwear.watch.q61lte`, and BT name `Xiaomi Watch 6 eSIM`.
#      - Runtime overrides preserved: `persist.sys.miwear.pid`, `persist.sys.miwear.model`,
#        `persist.sys.miwear.bt_name`, and `persist.miwear.qr_mode` (`hlth`/`v3`/`legacy`).
#   2. [P0] Native HyperOS SetupWizard Bluetooth SSP Pairing (`ACTION_PAIRING_REQUEST`):
#      - Bridges `ACTION_PAIRING_REQUEST` (priority 900) to `MiWearSetupWizard`'s
#        native `PairRequestFragment` via `BTPairInfo.DISPLAY` (showing phone name +
#        6-digit SSP numeric comparison code).
#      - Handles user checkmark/cancel (`BTPairInfo.CONFIRM`) by submitting
#        `BluetoothDevice.setPairingConfirmation(true/false)` (+ `cancelBondProcess`
#        on reject) and reports `ACTION_BOND_STATE_CHANGED` (`BOND_BONDED`/failure)
#        via `BTPairInfo.RESULT`, fixing the 30s `WAIT_NUM_CONFIRM` timeout.
#      - Sends `MiwearBindInfo.START` on SPP/BLE connect and `GET_BIND_INFO` so
#        `PairConfirmPhoneFragment` transitions cleanly to binding without 4s timeout.
#   3. [P0] Vela-v5 SPP `A5 A5` Framing + Full Local Bind & Encrypted Auth:
#      - Fixes SPP L1/L2 Data framing (`flags=0x03`, `[channel=1][opcode=1|2]` + CRC16).
#      - Aligns Local Bind (`id=17, 18, 19, 25`) Account protobuf tags, 64B ECDH
#        public key, HKDF `miwear-bind` slices (`bindKey=okm[16:32]`, `appToken=okm[40:56]`),
#        and Mi-CCM nonce (`0x10..0x1b`), plus Re-Auth (`id=26, 27`) and
#        `AES-128-CTR (IV = key16)` session crypto.
#      - Accepts BLE GATT CCCD indication writes (`{2, 0}`) alongside notify (`{1, 0}`).
#   4. `system_gsi`, `product_gsi`, and `userdata_gsi` are 100% preserved (ZERO-WIPE!).
#
# Usage on watch (from stock Samsung One UI Watch, e.g. tap in MT Manager):
#   sh /sdcard/lingxi_patch_v016/apply_patch.sh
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
    echo "[ERROR] 未检测到已安装的 DSU！请先刷入 v0.1 -> v0.1.5 后再打 v0.1.6 增量补丁。" >&2
    exit 1
fi

SEXT_PATCH="${SELF_DIR}/system_ext_v015_to_v016.bdp"
APPLIER_SRC="${SELF_DIR}/blkdelta_apply"
APPLIER_TMP="/data/local/tmp/lingxi_blkdelta_apply"
TMP_SEXT_IMG=""

V015_SEXT_SHA="338bc599ff0c6b35783186abb671ad672881844a17f0bda20de8723e4262906e"
V016_SEXT_SHA="c2fdf3cdc9c40ea6fab56a193dffeeee45d609994d062c7006b22b361833ff77"
V016_SEXT_BYTES="63082496"

if [ ! -f "$SEXT_PATCH" ] || [ ! -f "$APPLIER_SRC" ]; then
    echo "[ERROR] 缺少 system_ext_v015_to_v016.bdp 或 blkdelta_apply（请确认已完整解压补丁包）！" >&2
    exit 1
fi

ORIG_ENFORCE="$(getenforce 2>/dev/null || echo Unknown)"
cleanup() {
    rm -f "$APPLIER_TMP" 2>/dev/null || true
    [ -n "$TMP_SEXT_IMG" ] && rm -f "$TMP_SEXT_IMG" 2>/dev/null || true
    if [ "$ORIG_ENFORCE" = "Enforcing" ]; then
        setenforce 1 2>/dev/null || true
    fi
}
trap cleanup EXIT INT TERM

# 1. Auto-discover existing lingxi bundle dir on /sdcard, or fall back to /data/gsi/dsu/system_ext_gsi.0000
TARGET_DIR=""
SRC_SEXT=""
DST_SEXT=""
UPDATE_DIR_META=0

for cand in \
    /sdcard/lingxi_hyperos4_dsu_v0.1 \
    /sdcard/Download/lingxi_hyperos4_dsu_v0.1 \
    /storage/emulated/0/lingxi_hyperos4_dsu_v0.1 \
    /storage/emulated/0/Download/lingxi_hyperos4_dsu_v0.1 \
    /sdcard/* /sdcard/Download/* /sdcard/*/*; do
    if [ -f "${cand}/system_ext.img" ] && [ -f "${cand}/MANIFEST.env" ] && \
       grep -q "xiaomi-watch-6-cn-lingxi" "${cand}/MANIFEST.env" 2>/dev/null; then
        TARGET_DIR="$cand"
        SRC_SEXT="${cand}/system_ext.img"
        DST_SEXT="${cand}/system_ext.img"
        UPDATE_DIR_META=1
        break
    fi
done

if [ -z "$SRC_SEXT" ] && [ -f /data/gsi/dsu/system_ext_gsi.0000 ]; then
    echo "[INFO] /sdcard 未找到完整 lingxi 解压目录，直接从已安装的 /data/gsi/dsu/system_ext_gsi.0000 提取基底..."
    SRC_SEXT="/data/gsi/dsu/system_ext_gsi.0000"
    TMP_SEXT_IMG="/data/local/tmp/lingxi_system_ext_v016.img"
    DST_SEXT="$TMP_SEXT_IMG"
fi

if [ -z "$SRC_SEXT" ]; then
    echo "[ERROR] 找不到 lingxi v0.1.5 的 system_ext.img（已检查 /sdcard 与 /data/gsi/dsu/）！" >&2
    exit 1
fi

echo "========================================================================"
echo " Xiaomi Watch 6 (HyperOS 4.0) KB-Level ZERO-WIPE Delta Patcher"
echo " Upgrade        : v0.1.5 -> v0.1.6 (Watch 6 eSIM PID 34487 + SSP + Vela-v5 Bind)"
echo " SystemExt base : ${SRC_SEXT} -> ${DST_SEXT}"
echo " Mode           : ZERO-WIPE（仅原地更新 system_ext_gsi，完整保留 system/product/userdata）"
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
check_space "$(dirname "$DST_SEXT")" 120000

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

# Patch & install system_ext.img (v0.1.5 -> v0.1.6)
echo "[INFO] Checking & patching system_ext.img (v0.1.5 -> v0.1.6)..."
"$APPLIER_TMP" "$SRC_SEXT" "$SEXT_PATCH" "$DST_SEXT"
rm -f "$APPLIER_TMP" 2>/dev/null || true

OUT_SEXT_BYTES="$(stat -c%s "$DST_SEXT" | tr -d '[:space:]')"
if [ "$OUT_SEXT_BYTES" != "$V016_SEXT_BYTES" ]; then
    echo "[ERROR] Patched system_ext.img size mismatch: got ${OUT_SEXT_BYTES}, expected ${V016_SEXT_BYTES}" >&2
    exit 1
fi

echo "[INFO] Installing patched system_ext.img into system_ext_gsi (${OUT_SEXT_BYTES} bytes, ZERO-WIPE)..."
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
        sed -i "s/^[0-9a-f]\{64\}  system_ext\.img$/${V016_SEXT_SHA}  system_ext.img/" "${TARGET_DIR}/SHA256SUMS.txt" 2>/dev/null || true
    fi
    if [ -f "${TARGET_DIR}/MANIFEST.env" ]; then
        sed -i "s/^VERSION=.*/VERSION=lingxi-hyperos4-dsu-v0.1.6/" "${TARGET_DIR}/MANIFEST.env" 2>/dev/null || true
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
echo "[SUCCESS] HyperOS 4.0 (lingxi) v0.1.5 -> v0.1.6 无损单分区增量补丁刷入完成！"
echo "  - system_gsi / product_gsi / userdata_gsi 已完整保留（0 数据丢失）"
echo "  - 已修复："
echo "      1. 真机 Watch 6 eSIM 型号与二维码（PID=34487 / miwear.watch.q61lte / Xiaomi Watch 6 eSIM）"
echo "      2. 蓝牙 SSP 配对弹窗桥接至 HyperOS 原生 SetupWizard（支持 ✓ 确认 / ✗ 取消 / 6 位配对码）"
echo "      3. Vela-v5 SPP A5A5 帧封装 + 完整本地绑定（id=17/18/19/25）与加密鉴权（id=26/27）"
echo "  - system_ext.img : ${V016_SEXT_SHA} (${V016_SEXT_BYTES} B)"
echo "  - gsi_tool status: ${FINAL_STAT}"
echo "  - 提示：现在只需手动重启手表（reboot）即可进入 HyperOS 4.0 v0.1.6（单次启动）"
echo "  - 抓日志：若需反馈配对日志，重启回三星后运行 sh /sdcard/grab_hyperos_boot_logs.sh"
echo "========================================================================"
