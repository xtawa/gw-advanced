#!/system/bin/sh
# =============================================================================
# One-Tap Zero-Argument MB-Level ZERO-WIPE Dual-Partition Delta Patcher:
#   Pixel Watch 5 (Wear OS 7.1 / Android 17) v0.1.5 -> v0.1.6
#   (Gemini DCI Fix + Fitbit Restore + Native 360° Bezel + Auto-Brightness +
#    60Hz VSYNC Smoothness + Battery Optimization + Default Always-On Wi-Fi)
#
# Upgrades verified from live v0.1.5 SM-L705F + S24 dual-device diagnosis:
#   1. Gemini "未能下载设备信息" Fix (`product.img`): sets `ro.product.product.device=wisteria_btwifi`
#      and `ro.product.product.name=wisteria_btwifi` matching stock PW5 `build_wisteria_btwifi.prop`,
#      resolving `wisteria_btwifi/Google` -> HTTP 200 OK (336 KiB DCI protobuf) vs `goteria/Google` 404.
#   2. Google Health / Fitbit Binding Fix (`product.img`): restores `priv-app/FitbitClockwork`,
#      `privapp-permissions_fitbit_app.xml`, and `fitbit_app_feature.xml` so watch advertises
#      Wearable `auth:1.1`/`auth:1.2` capabilities (keeping retail demo, Pixel ECG, and PDMS stripped).
#   3. Native Samsung 360° Virtual Bezel (`system.img`): writes `bezel_enable,1` to
#      `/sys/class/sec/tsp/cmd` (verified `OK`) and aligns `detent_bezel.idc` to stock `device.res=4.774`.
#   4. Auto-Brightness Unlock (`product.img`): adds Android 17 DisplayDeviceConfig XML at
#      `/product/etc/displayconfig/display_id_4633128672291735937.xml` (+ `display_port_129.xml`)
#      binding SM-L705F's hardware `STK31E15 Light` sensor, fixing the 80% brightness lock.
#   5. Smoothness & Battery Optimization (`system.img`):
#      - Auto-exits `gw_pw5_bootlog.sh` cleanly once booted & provisioned (kills 12s wake/sync storm);
#      - Disables continuous `btsnoop=full` and 10 `VERBOSE` log tags;
#      - Tunes 60Hz SurfaceFlinger VSYNC phase offsets (`app=2ms`, `sf=6ms`) + `latch_unsignaled=1`;
#      - Disables `scsc_wlan` LLS polling (`lls_disabled=1`, `llslogs_disabled=1`) & sets `ntp_server=ntp.aliyun.com`.
#   6. Dual-Layer Always-On Wi-Fi + Bluetooth Proxy Coexistence (`system.img`):
#      - Layer 1: defaults `cw_disable_wifimediator=1` & `captive_portal_mode=1`;
#      - Layer 2: runs zero-polling `gw_wifi_keepalive` (holds a single non-INTERNET TRANSPORT_WIFI
#        NetworkRequest) so direct mainland Wi-Fi never receives `CMD_UNWANTED_NETWORK` disconnects
#        after leaving Wi-Fi settings, while Bluetooth `COMPANION_PROXY` stays Active Default Network
#        for Google/Gemini/Fitbit/Play Store (opt out via `setprop persist.gw_port.wifi_keepalive 0`).
#   7. Speaker stays muted (`ro.gw_port.speaker_disabled=1`); `userdata_gsi` & `system_ext_gsi` 100% preserved!
#
# Usage on watch (from stock Samsung One UI Watch, e.g. tap in MT Manager):
#   sh /sdcard/pw5_patch_v016/apply_patch.sh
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

SYS_PATCH="${SELF_DIR}/system_v015_to_v016.bdp"
PROD_PATCH="${SELF_DIR}/product_v01_to_v016.bdp"
APPLIER_SRC="${SELF_DIR}/blkdelta_apply"
APPLIER_TMP="/data/local/tmp/pw5_blkdelta_apply"
TMP_SYS_IMG=""
TMP_PROD_IMG=""

V015_SYS_SHA="da058f5af6fea2df643594fd4f73f7cdab6d10fee84a797116404d9f41c22b6b"
V016_SYS_SHA="e37f4785f7fb1b5f5156715a2f97b2626ba849ddb051497d8f1647d60198c3ef"
V016_SYS_BYTES="1556426752"

V010_PROD_SHA="675da0f184207bd0762bade28403e8c6be8d1e83e24f78ff9f012b937fb31077"
V016_PROD_SHA="9f70714b978aeff03c4e8d801ee515ba3179fbeaf357836e00471af969e2bfd4"
V016_PROD_BYTES="1185599488"

if [ ! -f "$SYS_PATCH" ] || [ ! -f "$PROD_PATCH" ] || [ ! -f "$APPLIER_SRC" ]; then
    echo "[ERROR] 缺少 system_v015_to_v016.bdp / product_v01_to_v016.bdp 或 blkdelta_apply（请确认已完整解压补丁包）！" >&2
    exit 1
fi

ORIG_ENFORCE="$(getenforce 2>/dev/null || echo Unknown)"
cleanup() {
    rm -f "$APPLIER_TMP" 2>/dev/null || true
    [ -n "$TMP_SYS_IMG" ] && rm -f "$TMP_SYS_IMG" 2>/dev/null || true
    [ -n "$TMP_PROD_IMG" ] && rm -f "$TMP_PROD_IMG" 2>/dev/null || true
    if [ "$ORIG_ENFORCE" = "Enforcing" ]; then
        setenforce 1 2>/dev/null || true
    fi
}
trap cleanup EXIT INT TERM

# 1. Auto-discover existing PW5 bundle dir on /sdcard, or fall back to installed /data/gsi/dsu/*_gsi.0000
TARGET_DIR=""
SRC_SYS=""
DST_SYS=""
SRC_PROD=""
DST_PROD=""
UPDATE_DIR_META=0

for cand in \
    /sdcard/pw5_dsu_v0.1 \
    /sdcard/Download/pw5_dsu_v0.1 \
    /storage/emulated/0/pw5_dsu_v0.1 \
    /storage/emulated/0/Download/pw5_dsu_v0.1 \
    /sdcard/* /sdcard/Download/* /sdcard/*/*; do
    if [ -f "${cand}/system.img" ] && [ -f "${cand}/product.img" ] && [ -f "${cand}/MANIFEST.env" ] && \
       grep -q "pixel-watch-5-goteria" "${cand}/MANIFEST.env" 2>/dev/null; then
        TARGET_DIR="$cand"
        SRC_SYS="${cand}/system.img"
        DST_SYS="${cand}/system.img"
        SRC_PROD="${cand}/product.img"
        DST_PROD="${cand}/product.img"
        UPDATE_DIR_META=1
        break
    fi
done

if [ -z "$SRC_SYS" ] && [ -f /data/gsi/dsu/system_gsi.0000 ]; then
    echo "[INFO] /sdcard 未找到完整 PW5 解压目录，直接从已安装的 /data/gsi/dsu/system_gsi.0000 提取 system 基底..."
    SRC_SYS="/data/gsi/dsu/system_gsi.0000"
    TMP_SYS_IMG="/data/local/tmp/pw5_system_v016.img"
    DST_SYS="$TMP_SYS_IMG"
fi

if [ -z "$SRC_PROD" ] && [ -f /data/gsi/dsu/product_gsi.0000 ]; then
    echo "[INFO] 直接从已安装的 /data/gsi/dsu/product_gsi.0000 提取 product 基底..."
    SRC_PROD="/data/gsi/dsu/product_gsi.0000"
    TMP_PROD_IMG="/data/local/tmp/pw5_product_v016.img"
    DST_PROD="$TMP_PROD_IMG"
fi

if [ -z "$SRC_SYS" ] || [ -z "$SRC_PROD" ]; then
    echo "[ERROR] 找不到 PW5 v0.1.5 system.img 或 v0.1 product.img（已检查 /sdcard 与 /data/gsi/dsu/）！" >&2
    exit 1
fi

echo "========================================================================"
echo " Pixel Watch 5 (Wear OS 7.1) MB-Level ZERO-WIPE Dual Delta Patcher"
echo " Upgrade      : v0.1.5 -> v0.1.6 (Gemini + Fitbit + Bezel + AutoBright + Perf)"
echo " System base  : ${SRC_SYS} -> ${DST_SYS}"
echo " Product base : ${SRC_PROD} -> ${DST_PROD}"
echo " Mode         : ZERO-WIPE（仅原地更新 system_gsi + product_gsi，保留 userdata_gsi）"
echo "========================================================================"

# 2. Check free space (~1.7 GiB needed per sequential atomic patch temp file)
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
check_space "$(dirname "$DST_SYS")" 1650000

# 3. Stage static ARM32 blkdelta_apply to /data/local/tmp (bypasses /sdcard noexec)
cp -f "$APPLIER_SRC" "$APPLIER_TMP"
chmod 0755 "$APPLIER_TMP"

# 4. Handle Samsung RKP / BakaSU SELinux policy for gsid Binder FD transfer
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

# 5. Patch & install system.img (v0.1.5 -> v0.1.6) first, then free temp before product.img
echo "[INFO] [1/2] Checking & patching system.img (v0.1.5 -> v0.1.6)..."
"$APPLIER_TMP" "$SRC_SYS" "$SYS_PATCH" "$DST_SYS"
OUT_SYS_BYTES="$(stat -c%s "$DST_SYS" | tr -d '[:space:]')"
if [ "$V016_SYS_BYTES" != "TBD_BY_CLOUD_BUILD" ] && [ "$OUT_SYS_BYTES" != "$V016_SYS_BYTES" ]; then
    echo "[ERROR] Patched system.img size mismatch: got ${OUT_SYS_BYTES}, expected ${V016_SYS_BYTES}" >&2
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

# 6. Patch & install product.img (v0.1 -> v0.1.6)
check_space "$(dirname "$DST_PROD")" 1350000
echo "[INFO] [2/2] Checking & patching product.img (v0.1 -> v0.1.6)..."
"$APPLIER_TMP" "$SRC_PROD" "$PROD_PATCH" "$DST_PROD"
rm -f "$APPLIER_TMP" 2>/dev/null || true

OUT_PROD_BYTES="$(stat -c%s "$DST_PROD" | tr -d '[:space:]')"
if [ "$V016_PROD_BYTES" != "TBD_BY_CLOUD_BUILD" ] && [ "$OUT_PROD_BYTES" != "$V016_PROD_BYTES" ]; then
    echo "[ERROR] Patched product.img size mismatch: got ${OUT_PROD_BYTES}, expected ${V016_PROD_BYTES}" >&2
    exit 1
fi
echo "[INFO] [2/2] Installing patched product.img into product_gsi (${OUT_PROD_BYTES} bytes, ZERO-WIPE)..."
gsi_tool create-partition \
    --install-dir /data/gsi/dsu/ \
    --partition-name product \
    --size "$OUT_PROD_BYTES" < "$DST_PROD"
if [ -n "$TMP_PROD_IMG" ]; then
    rm -f "$TMP_PROD_IMG" 2>/dev/null || true
    TMP_PROD_IMG=""
fi

# 7. Update /sdcard metadata if patched in-place
if [ "$UPDATE_DIR_META" -eq 1 ] && [ -n "$TARGET_DIR" ]; then
    if [ -f "${TARGET_DIR}/SHA256SUMS.txt" ]; then
        if [ "$V016_SYS_SHA" != "TBD_BY_CLOUD_BUILD" ]; then
            sed -i "s/^[0-9a-f]\{64\}  system\.img$/${V016_SYS_SHA}  system.img/" "${TARGET_DIR}/SHA256SUMS.txt" 2>/dev/null || true
        fi
        if [ "$V016_PROD_SHA" != "TBD_BY_CLOUD_BUILD" ]; then
            sed -i "s/^[0-9a-f]\{64\}  product\.img$/${V016_PROD_SHA}  product.img/" "${TARGET_DIR}/SHA256SUMS.txt" 2>/dev/null || true
        fi
    fi
    if [ -f "${TARGET_DIR}/MANIFEST.env" ]; then
        sed -i "s/^VERSION=.*/VERSION=pw5-dsu-v0.1.6-fitbit-gemini-bezel-perf/" "${TARGET_DIR}/MANIFEST.env" 2>/dev/null || true
        sed -i "s/^SYSTEM_BYTES=.*/SYSTEM_BYTES=${OUT_SYS_BYTES}/" "${TARGET_DIR}/MANIFEST.env" 2>/dev/null || true
        sed -i "s/^PRODUCT_BYTES=.*/PRODUCT_BYTES=${OUT_PROD_BYTES}/" "${TARGET_DIR}/MANIFEST.env" 2>/dev/null || true
    fi
fi

# Stage 1-tap boot log exporter to /sdcard
if [ -f "${SELF_DIR}/grab_boot_logs.sh" ]; then
    cp -f "${SELF_DIR}/grab_boot_logs.sh" /sdcard/grab_pw5_boot_logs.sh 2>/dev/null || true
    chmod 0755 /sdcard/grab_pw5_boot_logs.sh 2>/dev/null || true
fi

gsi_tool enable --single-boot
FINAL_STAT="$(gsi_tool status 2>&1 || true)"

echo ""
echo "========================================================================"
echo "[SUCCESS] PW5 v0.1.5 -> v0.1.6 无损双分区增量补丁刷入完成！"
echo "  - userdata_gsi（已配对数据与 Google 账号）与 system_ext_gsi 已完整保留"
echo "  - 已修复：Gemini 设备信息 (wisteria_btwifi)、Fitbit / Google Health 组件恢复、"
echo "            原生 360° 虚拟表圈、STK31E15 自动亮度、60Hz 流畅度与功耗优化、"
echo "            双层 Wi-Fi 常连 (gw_wifi_keepalive + 蓝牙 COMPANION_PROXY 默认路由共存)"
echo "Final gsi_tool status:"
echo "$FINAL_STAT"
echo ""
echo "请确认电量 >= 50%，直接重启（reboot）进入 PW5 DSU v0.1.6！"
echo "========================================================================"
