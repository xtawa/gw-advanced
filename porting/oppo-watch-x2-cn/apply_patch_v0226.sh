#!/system/bin/sh
# =============================================================================
# One-Tap Zero-Argument Incremental Patcher: OWW251 Stage-2 v0.2.4 / v0.2.25 -> v0.2.26
#
# Supports v0.2.4 (unpatched base .7z) AND v0.2.25 in a single fast 1-step delta!
# Includes ALL cumulative fixes through v0.2.25 plus v0.2.26:
#   - Enable Virtual Touch Bezel (detent_bezel) on Boot:
#       * Writes bezel_enable,1 -> /sys/class/sec/tsp/cmd once display/TSP wakes
#         (retrying until cmd_result reports OK), fixing Zinitix ZTM730 bezel:0 boot default.
#   - Fix OWW251 OTA / Software Update Identity Props (from donor build_24908.prop):
#       * ro.build.version.ota=OWW251_11.A.125_1250_202504302330
#       * ro.build.version.opporom=V7.0, ro.product.name=OWW251,
#         ro.build.display.id=OWW251_11_A.125, ro.vendor.build.policy=24908,3,7.0;24912,3,7.0
#   - Pre-install Official MT Manager (bin.mt.plus v2.26.13) + Diagnostic Script:
#       * Stages official signed MTManager.apk into /system/etc/tools/MTManager.apk and
#         auto-installs bin.mt.plus on boot_completed alongside BakaSU-Wear.apk.
#       * Installs /system/bin/grab_hw_touch_logs.sh and mirrors it to /sdcard/grab_hw_touch_logs.sh.
#   - Zero-Touch Automatic Hardware & Live Touch/Bezel Log Collector -> /cache:
#       * Automatically runs grab_hw_touch_logs.sh --auto 10s after boot_completed:
#         records 45s of live getevent -lt + logcat + dmesg while interacting with the watch,
#         dumps all hardware subsystems (input, display, power/wireless-charging/thermal,
#         sensors, audio/vibrator, Wi-Fi/BT/GNSS/NFC, OTA, props, crashes, SELinux AVCs),
#         and packs /cache/oww251_hw_touch_logs.tar.gz (accessible directly from Samsung OS / TWRP!).
#
# Usage on watch (no arguments needed):
#   sh /sdcard/oww251_patch_v0226/apply_patch.sh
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

PATCH_24_226="${SELF_DIR}/system_v024_to_v0226.bdp"
PATCH_225_226="${SELF_DIR}/system_v0225_to_v0226.bdp"
APPLIER_SRC="${SELF_DIR}/blkdelta_apply"
APPLIER_TMP="/data/local/tmp/oww_blkdelta_apply"

V024_SYS_SHA="f6581d7e3f213c683ae3cb31f528090be7210a0f612c4dd696956d9fa4523a30"
V0225_SYS_SHA="71d604afba6e2ea99d49cef35af13ec01175d20fe82ebc008db676ea5581925f"
V0226_SYS_SHA="73c98899043b389c866675769a98dbfeeae29780562db37c91bdb644b57b33c1"
V024_SEXT_SHA="6c23c7ca662cfb11329b27ed71ccbf4e580928e8fb1650f3fb5754a0f6b2f0ca"
V0211_SEXT_SHA="a14d82b2ab4f88d663701e90e8afd2cf625d9ff3a01515a891f43c5b89ea2849"
V0224_SEXT_SHA="e5dd2b8b90bbaf934f651a8595c2092717607ea753e4d4ba95cd3d682d34f8b3"
V024_PROD_SHA="e9027d92aea9f11d92889b873c064e2f3989c8c86fd74c00af1fdc300cd719d4"
V0211_PROD_SHA="08ed9fa2abfc9c80174af051b17e7968adde8f1c810dc5442aee25e59092f48d"
V0224_PROD_SHA="bdc2f0e1b8b28261fd3901a663d184837bbbe142b82334263573f3b5da2182ba"

if [ ! -f "$PATCH_24_226" ] || [ ! -f "$PATCH_225_226" ] || [ ! -f "$APPLIER_SRC" ]; then
    echo "[ERROR] Missing patch .bdp files or blkdelta_apply in ${SELF_DIR}" >&2
    exit 1
fi

# 1. Auto-discover existing v0.2.4 / v0.2.25 / v0.2.26 directory on watch
TARGET_DIR=""
for cand in \
    /sdcard/oww251_stage2_v0.2.4 \
    /sdcard/Download/oww251_stage2_v0.2.4 \
    /storage/emulated/0/oww251_stage2_v0.2.4 \
    /storage/emulated/0/Download/oww251_stage2_v0.2.4 \
    /sdcard/oww251_stage2_v0.2.25 \
    /sdcard/Download/oww251_stage2_v0.2.25 \
    /storage/emulated/0/oww251_stage2_v0.2.25 \
    /storage/emulated/0/Download/oww251_stage2_v0.2.25 \
    /sdcard/oww251_stage2_v0.2.26 \
    /sdcard/Download/oww251_stage2_v0.2.26; do
    if [ -f "${cand}/system.img" ] && [ -f "${cand}/system_ext.img" ] && \
       [ -f "${cand}/product.img" ] && [ -f "${cand}/dsu_install_on_watch.sh" ]; then
        TARGET_DIR="$cand"
        break
    fi
done

if [ -z "$TARGET_DIR" ]; then
    for cand in /sdcard/* /sdcard/Download/* /sdcard/*/*; do
        if [ -f "${cand}/system.img" ] && [ -f "${cand}/dsu_install_on_watch.sh" ] && \
           [ -f "${cand}/MANIFEST.env" ] && \
           grep -qE 'oww251-stage2-v0\.2\.(4|5|6|7|8|9|10|11|12|13|14|15|16|17|18|19|20|21|22|23|24|25|26)' "${cand}/MANIFEST.env" 2>/dev/null; then
            TARGET_DIR="$cand"
            break
        fi
    done
fi

if [ -z "$TARGET_DIR" ]; then
    echo "[ERROR] Cannot find existing oww251_stage2_v0.2.4 or v0.2.25 folder on /sdcard!" >&2
    echo "        Please keep your extracted v0.2.4 or v0.2.25 folder on /sdcard." >&2
    exit 1
fi

echo "========================================================================"
echo " OWW251 Stage-2 Incremental Patcher: v0.2.4 / v0.2.25 -> v0.2.26"
echo " Target folder: ${TARGET_DIR}"
echo "========================================================================"

# 2. Detect & validate current system/system_ext/product images BEFORE wiping active DSU
echo "[INFO] Detecting current system.img version (SHA-256)..."
CUR_SHA="$(sha256sum "${TARGET_DIR}/system.img" | awk '{print $1}')"
echo "[INFO] Current system.img SHA-256: ${CUR_SHA}"

PATCH_TO_APPLY=""
PATCH_DESC=""
if [ "$CUR_SHA" = "$V0226_SYS_SHA" ]; then
    echo "[PASS] system.img is already at v0.2.26; skipping delta apply."
elif [ "$CUR_SHA" = "$V0225_SYS_SHA" ]; then
    PATCH_TO_APPLY="$PATCH_225_226"
    PATCH_DESC="v0.2.25 -> v0.2.26"
elif [ "$CUR_SHA" = "$V024_SYS_SHA" ]; then
    PATCH_TO_APPLY="$PATCH_24_226"
    PATCH_DESC="v0.2.4 -> v0.2.26"
else
    echo "[ERROR] Unsupported system.img SHA-256: ${CUR_SHA}" >&2
    echo "        Expected v0.2.25: ${V0225_SYS_SHA}" >&2
    echo "        Or       v0.2.4 : ${V024_SYS_SHA}" >&2
    echo "        Or       v0.2.26: ${V0226_SYS_SHA}" >&2
    echo "[INFO] Existing DSU installation was NOT modified." >&2
    exit 1
fi

SEXT_SHA="$(sha256sum "${TARGET_DIR}/system_ext.img" | awk '{print $1}')"
if [ "$SEXT_SHA" = "$V024_SEXT_SHA" ]; then
    SEXT_BYTES=52228096
elif [ "$SEXT_SHA" = "$V0211_SEXT_SHA" ] || [ "$SEXT_SHA" = "$V0224_SEXT_SHA" ]; then
    SEXT_BYTES=52244480
else
    echo "[ERROR] Unsupported system_ext.img SHA-256: ${SEXT_SHA}" >&2
    echo "[INFO] Existing DSU installation was NOT modified." >&2
    exit 1
fi

PROD_SHA="$(sha256sum "${TARGET_DIR}/product.img" | awk '{print $1}')"
if [ "$PROD_SHA" = "$V024_PROD_SHA" ] || [ "$PROD_SHA" = "$V0211_PROD_SHA" ] || [ "$PROD_SHA" = "$V0224_PROD_SHA" ]; then
    PROD_BYTES=112721920
else
    echo "[ERROR] Unsupported product.img SHA-256: ${PROD_SHA}" >&2
    echo "[INFO] Existing DSU installation was NOT modified." >&2
    exit 1
fi

# Stage one-tap helpers to /sdcard and TARGET_DIR
for helper in reboot_to_dsu.sh skip_oobe.sh grab_hw_touch_logs.sh; do
    if [ -f "${SELF_DIR}/${helper}" ]; then
        cp "${SELF_DIR}/${helper}" "${TARGET_DIR}/${helper}" 2>/dev/null || true
        cp "${SELF_DIR}/${helper}" "/sdcard/${helper}" 2>/dev/null || true
        echo "[INFO] Installed helper: /sdcard/${helper}"
    fi
done

# Free old /data/gsi/dsu images (shares /data with /sdcard, recovers ~2-6 GiB)
echo "[INFO] Clearing prior DSU installation in /data/gsi/dsu to free space..."
gsi_tool cancel 2>/dev/null || true
gsi_tool wipe 2>/dev/null || true

if [ -n "$PATCH_TO_APPLY" ]; then
    # Check free space (~1.9 GiB needed for atomic system.img.tmp -> rename)
    AVAIL_KB="$(df -Pk "$TARGET_DIR" 2>/dev/null | awk 'NR==2 {print $4}' || echo 0)"
    case "${AVAIL_KB:-}" in
        ''|*[!0-9]*) AVAIL_KB=0 ;;
    esac
    if [ "$AVAIL_KB" -gt 0 ] && [ "$AVAIL_KB" -lt 1950000 ]; then
        echo "[ERROR] Not enough free space in ${TARGET_DIR}: $((AVAIL_KB / 1024)) MiB free, need >= 1910 MiB." >&2
        echo "        (Delete old .7z/.zip files on /sdcard to free ~2 GiB, then re-run.)" >&2
        exit 1
    fi

    # 3. Stage static ARM32 applier to /data/local/tmp (bypasses /sdcard noexec)
    cleanup() {
        rm -f "$APPLIER_TMP" 2>/dev/null || true
    }
    trap cleanup EXIT INT TERM

    cp "$APPLIER_SRC" "$APPLIER_TMP"
    chmod 0755 "$APPLIER_TMP"

    echo "[INFO] Applying fast 1-step delta (${PATCH_DESC})..."
    "$APPLIER_TMP" "${TARGET_DIR}/system.img" "$PATCH_TO_APPLY" "${TARGET_DIR}/system.img"
    rm -f "$APPLIER_TMP" 2>/dev/null || true
fi

# 4. Update SHA256SUMS.txt, MANIFEST.env, and install.sh in target folder
cat > "${TARGET_DIR}/SHA256SUMS.txt" <<EOF
${V0226_SYS_SHA}  system.img
${SEXT_SHA}  system_ext.img
${PROD_SHA}  product.img
EOF

cat > "${TARGET_DIR}/MANIFEST.env" <<EOF
DONOR=oppo-watch-x2-cn-oww251-11-a.125
TARGET=sm-l705f-l705fxxs3bzf4
VERSION=oww251-stage2-v0.2.26
MILESTONE=STAGE2_FULL_HARDWARE_BEZELENABLE_OTAPROPS_MTMANAGER_AUTOHWLOG
STATUS=STAGE2_V0226_INCREMENTAL_PATCHED
FORMAT=erofs-lz4hc-9+avb-hashtree-sha256-fec2-rsa4096
SYSTEM_BYTES=1777074176
SYSTEM_EXT_BYTES=${SEXT_BYTES}
PRODUCT_BYTES=${PROD_BYTES}
EOF

if [ -f "${SELF_DIR}/install.sh" ]; then
    cp "${SELF_DIR}/install.sh" "${TARGET_DIR}/install.sh"
fi

echo ""
echo "[PASS] system.img patched to v0.2.26 (Virtual Bezel bezel_enable,1 + Real OTA Props + MT Manager + Auto /cache Hardware/Touch Log Collector)!"
echo "[INFO] Auto hardware/touch logs will be written to: /cache/oww251_hw_touch_logs.tar.gz"
echo "[INFO] Now installing patched v0.2.26 DSU via ${TARGET_DIR}/install.sh ..."
echo ""

/system/bin/sh "${TARGET_DIR}/install.sh"
