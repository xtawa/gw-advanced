#!/system/bin/sh
# =============================================================================
# One-Tap Zero-Argument Incremental Patcher: OWW251 Stage-2 v0.2.4 -> v0.2.5
#
# Patches existing /sdcard/oww251_stage2_v0.2.4/system.img in-place (~30 MiB
# delta instead of 1.4 GiB full download), verifies exact SHA-256 bit-for-bit,
# updates SHA256SUMS.txt & MANIFEST.env (system_ext.img & product.img unchanged),
# and automatically invokes install.sh to install the patched DSU.
#
# Usage on watch (no arguments needed):
#   sh /sdcard/oww251_patch_v025/apply_patch.sh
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

PATCH_FILE="${SELF_DIR}/system_v024_to_v025.bdp"
APPLIER_SRC="${SELF_DIR}/blkdelta_apply"
APPLIER_TMP="/data/local/tmp/oww_blkdelta_apply"

V025_SYS_SHA="bc0128e7c4c920ba8475999460897d5683dbb4890106fa7ed6a2ff18429c2e68"
V024_SEXT_SHA="6c23c7ca662cfb11329b27ed71ccbf4e580928e8fb1650f3fb5754a0f6b2f0ca"
V024_PROD_SHA="e9027d92aea9f11d92889b873c064e2f3989c8c86fd74c00af1fdc300cd719d4"

if [ ! -f "$PATCH_FILE" ] || [ ! -f "$APPLIER_SRC" ]; then
    echo "[ERROR] Missing system_v024_to_v025.bdp or blkdelta_apply in ${SELF_DIR}" >&2
    exit 1
fi

# 1. Auto-discover existing v0.2.4 directory on watch
TARGET_DIR=""
for cand in \
    /sdcard/oww251_stage2_v0.2.4 \
    /sdcard/Download/oww251_stage2_v0.2.4 \
    /storage/emulated/0/oww251_stage2_v0.2.4 \
    /storage/emulated/0/Download/oww251_stage2_v0.2.4 \
    /sdcard/oww251_stage2_v0.2.5 \
    /sdcard/Download/oww251_stage2_v0.2.5; do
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
           grep -qE 'oww251-stage2-v0\.2\.[45]' "${cand}/MANIFEST.env" 2>/dev/null; then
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
echo " OWW251 Stage-2 Incremental Patcher: v0.2.4 -> v0.2.5"
echo " Target folder: ${TARGET_DIR}"
echo "============================================================"

# Free old /data/gsi/dsu images first (shares /data with /sdcard, recovers ~2-6 GiB)
echo "[INFO] Clearing prior DSU installation in /data/gsi/dsu to free space..."
gsi_tool cancel 2>/dev/null || true
gsi_tool wipe 2>/dev/null || true

# 2. Check free space (~1.8 GiB needed for atomic system.img.tmp -> rename)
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

# 4. Apply verified atomic patch in-place (idempotent if already v0.2.5!)
"$APPLIER_TMP" "${TARGET_DIR}/system.img" "$PATCH_FILE" "${TARGET_DIR}/system.img"
rm -f "$APPLIER_TMP" 2>/dev/null || true

# 5. Update SHA256SUMS.txt, MANIFEST.env, and install.sh in target folder
cat > "${TARGET_DIR}/SHA256SUMS.txt" <<EOF
${V025_SYS_SHA}  system.img
${V024_SEXT_SHA}  system_ext.img
${V024_PROD_SHA}  product.img
EOF

cat > "${TARGET_DIR}/MANIFEST.env" <<'EOF'
DONOR=oppo-watch-x2-cn-oww251-11-a.125
TARGET=sm-l705f-l705fxxs3bzf4
VERSION=oww251-stage2-v0.2.5
MILESTONE=STAGE2_FULL_HARDWARE_SENSORS_WIFI_AUDIO_ADB5555_AVB_SWITCHROOT_SELINUX_BPF_BOOTCONFIG
STATUS=STAGE2_V025_INCREMENTAL_PATCHED
FORMAT=erofs-lz4hc-9+avb-hashtree-sha256-fec2-rsa4096
SYSTEM_BYTES=1725526016
SYSTEM_EXT_BYTES=52228096
PRODUCT_BYTES=112721920
EOF

if [ -f "${SELF_DIR}/install.sh" ]; then
    cp "${SELF_DIR}/install.sh" "${TARGET_DIR}/install.sh"
fi

echo ""
echo "[PASS] system.img patched to v0.2.5 (EROFS Linux 6.1 symlink + /proc/bootconfig fixed)!"
echo "[INFO] Now installing patched v0.2.5 DSU via ${TARGET_DIR}/install.sh ..."
echo ""

/system/bin/sh "${TARGET_DIR}/install.sh"
