#!/system/bin/sh
# =============================================================================
# One-Tap Zero-Argument Incremental Patcher: OWW251 Stage-2 v0.2.4 / v0.2.6 -> v0.2.7
#
# Supports BOTH existing v0.2.4 (unpatched base .7z) AND v0.2.6 (currently on
# watch) in a single fast 1-step delta! Includes ALL cumulative fixes:
#   - v0.2.5: Linux 6.1 EROFS symlink gate + /proc/bootconfig init shim
#   - v0.2.6: composer@2.1 FMQ outQueueChanged + PRESENT_OR_VALIDATE_DISPLAY + memfd
#   - v0.2.7: Official oobe_skip_update_mcu=1 (bypasses 7-min BES MCU update while
#             keeping full ColorOS Watch language & HeyTap Health phone pairing!)
#
# Usage on watch (no arguments needed):
#   sh /sdcard/oww251_patch_v027/apply_patch.sh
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

PATCH_24_27="${SELF_DIR}/system_v024_to_v027.bdp"
PATCH_26_27="${SELF_DIR}/system_v026_to_v027.bdp"
APPLIER_SRC="${SELF_DIR}/blkdelta_apply"
APPLIER_TMP="/data/local/tmp/oww_blkdelta_apply"

V024_SYS_SHA="f6581d7e3f213c683ae3cb31f528090be7210a0f612c4dd696956d9fa4523a30"
V026_SYS_SHA="9e1b717480fd06a3f1cf46081f85e17f901995f5cd9f28e127ec0acd875cb702"
V027_SYS_SHA="e5b55ee6afebaf0417e46bf45255b690d87afa1faf83e43f0e1d846353439aee"
V024_SEXT_SHA="6c23c7ca662cfb11329b27ed71ccbf4e580928e8fb1650f3fb5754a0f6b2f0ca"
V024_PROD_SHA="e9027d92aea9f11d92889b873c064e2f3989c8c86fd74c00af1fdc300cd719d4"

if [ ! -f "$PATCH_24_27" ] || [ ! -f "$PATCH_26_27" ] || [ ! -f "$APPLIER_SRC" ]; then
    echo "[ERROR] Missing patch .bdp files or blkdelta_apply in ${SELF_DIR}" >&2
    exit 1
fi

# 1. Auto-discover existing v0.2.4 / v0.2.6 / v0.2.7 directory on watch
TARGET_DIR=""
for cand in \
    /sdcard/oww251_stage2_v0.2.4 \
    /sdcard/Download/oww251_stage2_v0.2.4 \
    /storage/emulated/0/oww251_stage2_v0.2.4 \
    /storage/emulated/0/Download/oww251_stage2_v0.2.4 \
    /sdcard/oww251_stage2_v0.2.6 \
    /sdcard/Download/oww251_stage2_v0.2.6 \
    /sdcard/oww251_stage2_v0.2.7 \
    /sdcard/Download/oww251_stage2_v0.2.7; do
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
           grep -qE 'oww251-stage2-v0\.2\.[4567]' "${cand}/MANIFEST.env" 2>/dev/null; then
            TARGET_DIR="$cand"
            break
        fi
    done
fi

if [ -z "$TARGET_DIR" ]; then
    echo "[ERROR] Cannot find existing oww251_stage2_v0.2.4 folder on /sdcard!" >&2
    echo "        Please keep your extracted v0.2.4 folder at /sdcard/oww251_stage2_v0.2.4" >&2
    exit 1
fi

echo "============================================================"
echo " OWW251 Stage-2 Incremental Patcher: v0.2.4 / v0.2.6 -> v0.2.7"
echo " Target folder: ${TARGET_DIR}"
echo "============================================================"

# Free old /data/gsi/dsu images first (shares /data with /sdcard, recovers ~2-6 GiB)
echo "[INFO] Clearing prior DSU installation in /data/gsi/dsu to free space..."
gsi_tool cancel 2>/dev/null || true
gsi_tool wipe 2>/dev/null || true

# 2. Detect current system.img version (v0.2.4, v0.2.6, or already v0.2.7)
echo "[INFO] Detecting current system.img version (SHA-256)..."
CUR_SHA="$(sha256sum "${TARGET_DIR}/system.img" | awk '{print $1}')"
echo "[INFO] Current system.img SHA-256: ${CUR_SHA}"

if [ "$CUR_SHA" = "$V027_SYS_SHA" ]; then
    echo "[PASS] system.img is already at v0.2.7; skipping delta apply."
else
    # Check free space (~1.8 GiB needed for atomic system.img.tmp -> rename)
    AVAIL_KB="$(df -Pk "$TARGET_DIR" 2>/dev/null | awk 'NR==2 {print $4}' || echo 0)"
    case "${AVAIL_KB:-}" in
        ''|*[!0-9]*) AVAIL_KB=0 ;;
    esac
    if [ "$AVAIL_KB" -gt 0 ] && [ "$AVAIL_KB" -lt 1900000 ]; then
        echo "[ERROR] Not enough free space in ${TARGET_DIR}: $((AVAIL_KB / 1024)) MiB free, need >= 1860 MiB." >&2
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

    if [ "$CUR_SHA" = "$V026_SYS_SHA" ]; then
        echo "[INFO] Detected v0.2.6 -> applying fast 1-step delta (v0.2.6 -> v0.2.7)..."
        "$APPLIER_TMP" "${TARGET_DIR}/system.img" "$PATCH_26_27" "${TARGET_DIR}/system.img"
    elif [ "$CUR_SHA" = "$V024_SYS_SHA" ]; then
        echo "[INFO] Detected base v0.2.4 -> applying direct 1-step delta (v0.2.4 -> v0.2.7)..."
        "$APPLIER_TMP" "${TARGET_DIR}/system.img" "$PATCH_24_27" "${TARGET_DIR}/system.img"
    else
        echo "[ERROR] Unsupported system.img SHA-256: ${CUR_SHA}" >&2
        echo "        Expected v0.2.6: ${V026_SYS_SHA}" >&2
        echo "        Or       v0.2.4: ${V024_SYS_SHA}" >&2
        echo "        Or       v0.2.7: ${V027_SYS_SHA}" >&2
        exit 1
    fi
    rm -f "$APPLIER_TMP" 2>/dev/null || true
fi

# 4. Update SHA256SUMS.txt, MANIFEST.env, and install.sh in target folder
cat > "${TARGET_DIR}/SHA256SUMS.txt" <<EOF
${V027_SYS_SHA}  system.img
${V024_SEXT_SHA}  system_ext.img
${V024_PROD_SHA}  product.img
EOF

cat > "${TARGET_DIR}/MANIFEST.env" <<'EOF'
DONOR=oppo-watch-x2-cn-oww251-11-a.125
TARGET=sm-l705f-l705fxxs3bzf4
VERSION=oww251-stage2-v0.2.7
MILESTONE=STAGE2_FULL_HARDWARE_SENSORS_WIFI_AUDIO_ADB5555_AVB_SWITCHROOT_SELINUX_BPF_BOOTCONFIG_DISPLAY_PAIRING
STATUS=STAGE2_V027_INCREMENTAL_PATCHED
FORMAT=erofs-lz4hc-9+avb-hashtree-sha256-fec2-rsa4096
SYSTEM_BYTES=1725530112
SYSTEM_EXT_BYTES=52228096
PRODUCT_BYTES=112721920
EOF

if [ -f "${SELF_DIR}/install.sh" ]; then
    cp "${SELF_DIR}/install.sh" "${TARGET_DIR}/install.sh"
fi

echo ""
echo "[PASS] system.img patched to v0.2.7 (v0.2.5 EROFS+bootconfig + v0.2.6 display + v0.2.7 MCU-skip keeping pairing)!"
echo "[INFO] Now installing patched v0.2.7 DSU via ${TARGET_DIR}/install.sh ..."
echo ""

/system/bin/sh "${TARGET_DIR}/install.sh"
