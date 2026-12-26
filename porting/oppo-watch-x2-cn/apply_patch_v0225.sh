#!/system/bin/sh
# =============================================================================
# One-Tap Zero-Argument Incremental Patcher: OWW251 Stage-2 v0.2.4 / v0.2.24 -> v0.2.25
#
# Supports v0.2.4 (unpatched base .7z) AND v0.2.24 in a single fast 1-step delta!
# Includes ALL cumulative fixes through v0.2.24 plus v0.2.25:
#   - Physical Button Remap (preserving screen right-edge virtual bezel detent_bezel):
#       * Top-right PMIC key 116 -> F1 WAKE (OPPO crown press: exits OOBE "设置完成",
#         opens app list / returns to watchface, double-click recents, long-press shortcut)
#       * Bottom-right GPIO key 580 -> F2 WAKE (OPPO function key: shortcut/workout,
#         double-click pay, long-press 1.5s opens ShutdownActivity power menu)
#   - Exit Retail Demo / SellMode + Restore Wireless Charging Animation:
#       * Sets ro.oppo.salemode.state=3 (SALEMODE_STATE_EXIT), removing dynamic
#         oppo.specialversion.exp.sellmode so HeyLauncher stops prompting to
#         activate a demo watch and HeySystemUI ChargeManager displays charging animation.
#   - Restore All 53 Stock Reserve Apps (22 Built-in WatchFaces + 24 Hey* Apps incl.
#     HeyThemeStore + 7 3rd-party Apps):
#       * Space-safe post-fs-data seeder (/system/bin/gw_seed_reserve.sh) copies
#         /system/reserve/* -> /data/app/ before PackageManagerService scans /data/app.
#   - Dynamic iOS ANCS State Sync + Health/Sports MCU->OAF Bridge:
#       * libbluetooth_shim pushes live 0000aa15 OAF link state over @gw_oww251_dcc_events
#         to dccservice_stub, broadcasting MCU 7216 {0x08, 0x01/0x00} on transitions so
#         HeyLauncher / HeySystemUI / HeyThemeStore / Telecom see connectState=1 on iOS.
#       * Extends @gw_oww251_oaf_dm_bridge with wear:health (9907->cmd 135) and
#         wear:sports (10007->12, 10011->14, 10000->44) replies.
#   - BakaSU Root Inside OWW251 DSU:
#       * Stages official BakaSU v1.0.0 Wear ARM32 APK + libksud.so into /system/etc/bakasu/,
#         seeds /data/adb/ksud in post-fs-data, and installs com.resukisu.resukisu once
#         sys.boot_completed=1 so the host SM-L705F kernel's built-in BakaSU registers it.
#
# Usage on watch (no arguments needed):
#   sh /sdcard/oww251_patch_v0225/apply_patch.sh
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

PATCH_24_225="${SELF_DIR}/system_v024_to_v0225.bdp"
PATCH_224_225="${SELF_DIR}/system_v0224_to_v0225.bdp"
APPLIER_SRC="${SELF_DIR}/blkdelta_apply"
APPLIER_TMP="/data/local/tmp/oww_blkdelta_apply"

V024_SYS_SHA="f6581d7e3f213c683ae3cb31f528090be7210a0f612c4dd696956d9fa4523a30"
V0224_SYS_SHA="f512c04c567efda2484489e4f9ce138d128dbc0f838c6bfb727e5d737a7f69e4"
V0225_SYS_SHA="71d604afba6e2ea99d49cef35af13ec01175d20fe82ebc008db676ea5581925f"
V024_SEXT_SHA="6c23c7ca662cfb11329b27ed71ccbf4e580928e8fb1650f3fb5754a0f6b2f0ca"
V0211_SEXT_SHA="a14d82b2ab4f88d663701e90e8afd2cf625d9ff3a01515a891f43c5b89ea2849"
V0224_SEXT_SHA="e5dd2b8b90bbaf934f651a8595c2092717607ea753e4d4ba95cd3d682d34f8b3"
V024_PROD_SHA="e9027d92aea9f11d92889b873c064e2f3989c8c86fd74c00af1fdc300cd719d4"
V0211_PROD_SHA="08ed9fa2abfc9c80174af051b17e7968adde8f1c810dc5442aee25e59092f48d"
V0224_PROD_SHA="bdc2f0e1b8b28261fd3901a663d184837bbbe142b82334263573f3b5da2182ba"

if [ ! -f "$PATCH_24_225" ] || [ ! -f "$PATCH_224_225" ] || [ ! -f "$APPLIER_SRC" ]; then
    echo "[ERROR] Missing patch .bdp files or blkdelta_apply in ${SELF_DIR}" >&2
    exit 1
fi

# 1. Auto-discover existing v0.2.4 / v0.2.24 / v0.2.25 directory on watch
TARGET_DIR=""
for cand in \
    /sdcard/oww251_stage2_v0.2.4 \
    /sdcard/Download/oww251_stage2_v0.2.4 \
    /storage/emulated/0/oww251_stage2_v0.2.4 \
    /storage/emulated/0/Download/oww251_stage2_v0.2.4 \
    /sdcard/oww251_stage2_v0.2.24 \
    /sdcard/Download/oww251_stage2_v0.2.24 \
    /storage/emulated/0/oww251_stage2_v0.2.24 \
    /storage/emulated/0/Download/oww251_stage2_v0.2.24 \
    /sdcard/oww251_stage2_v0.2.25 \
    /sdcard/Download/oww251_stage2_v0.2.25; do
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
           grep -qE 'oww251-stage2-v0\.2\.(4|5|6|7|8|9|10|11|12|13|14|15|16|17|18|19|20|21|22|23|24|25)' "${cand}/MANIFEST.env" 2>/dev/null; then
            TARGET_DIR="$cand"
            break
        fi
    done
fi

if [ -z "$TARGET_DIR" ]; then
    echo "[ERROR] Cannot find existing oww251_stage2_v0.2.4 or v0.2.24 folder on /sdcard!" >&2
    echo "        Please keep your extracted v0.2.4 or v0.2.24 folder on /sdcard." >&2
    exit 1
fi

echo "========================================================================"
echo " OWW251 Stage-2 Incremental Patcher: v0.2.4 / v0.2.24 -> v0.2.25"
echo " Target folder: ${TARGET_DIR}"
echo "========================================================================"

# 2. Detect & validate current system/system_ext/product images BEFORE wiping active DSU
echo "[INFO] Detecting current system.img version (SHA-256)..."
CUR_SHA="$(sha256sum "${TARGET_DIR}/system.img" | awk '{print $1}')"
echo "[INFO] Current system.img SHA-256: ${CUR_SHA}"

PATCH_TO_APPLY=""
PATCH_DESC=""
if [ "$CUR_SHA" = "$V0225_SYS_SHA" ]; then
    echo "[PASS] system.img is already at v0.2.25; skipping delta apply."
elif [ "$CUR_SHA" = "$V0224_SYS_SHA" ]; then
    PATCH_TO_APPLY="$PATCH_224_225"
    PATCH_DESC="v0.2.24 -> v0.2.25"
elif [ "$CUR_SHA" = "$V024_SYS_SHA" ]; then
    PATCH_TO_APPLY="$PATCH_24_225"
    PATCH_DESC="v0.2.4 -> v0.2.25"
else
    echo "[ERROR] Unsupported system.img SHA-256: ${CUR_SHA}" >&2
    echo "        Expected v0.2.24: ${V0224_SYS_SHA}" >&2
    echo "        Or       v0.2.4 : ${V024_SYS_SHA}" >&2
    echo "        Or       v0.2.25: ${V0225_SYS_SHA}" >&2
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

# Stage one-tap no-wipe reboot_to_dsu.sh and optional skip_oobe.sh helpers to /sdcard and TARGET_DIR
if [ -f "${SELF_DIR}/reboot_to_dsu.sh" ]; then
    cp "${SELF_DIR}/reboot_to_dsu.sh" "${TARGET_DIR}/reboot_to_dsu.sh" 2>/dev/null || true
    cp "${SELF_DIR}/reboot_to_dsu.sh" "/sdcard/reboot_to_dsu.sh" 2>/dev/null || true
    echo "[INFO] Installed no-wipe DSU reboot helper: /sdcard/reboot_to_dsu.sh"
fi
if [ -f "${SELF_DIR}/skip_oobe.sh" ]; then
    cp "${SELF_DIR}/skip_oobe.sh" "${TARGET_DIR}/skip_oobe.sh" 2>/dev/null || true
    cp "${SELF_DIR}/skip_oobe.sh" "/sdcard/skip_oobe.sh" 2>/dev/null || true
    echo "[INFO] Installed optional OOBE skip helper: /sdcard/skip_oobe.sh"
fi

# Free old /data/gsi/dsu images (shares /data with /sdcard, recovers ~2-6 GiB)
echo "[INFO] Clearing prior DSU installation in /data/gsi/dsu to free space..."
gsi_tool cancel 2>/dev/null || true
gsi_tool wipe 2>/dev/null || true

if [ -n "$PATCH_TO_APPLY" ]; then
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

    echo "[INFO] Applying fast 1-step delta (${PATCH_DESC})..."
    "$APPLIER_TMP" "${TARGET_DIR}/system.img" "$PATCH_TO_APPLY" "${TARGET_DIR}/system.img"
    rm -f "$APPLIER_TMP" 2>/dev/null || true
fi

# 4. Update SHA256SUMS.txt, MANIFEST.env, and install.sh in target folder
cat > "${TARGET_DIR}/SHA256SUMS.txt" <<EOF
${V0225_SYS_SHA}  system.img
${SEXT_SHA}  system_ext.img
${PROD_SHA}  product.img
EOF

cat > "${TARGET_DIR}/MANIFEST.env" <<EOF
DONOR=oppo-watch-x2-cn-oww251-11-a.125
TARGET=sm-l705f-l705fxxs3bzf4
VERSION=oww251-stage2-v0.2.25
MILESTONE=STAGE2_FULL_HARDWARE_F1F2KEYS_SALEMODE3_CHARGING_53RESERVEAPPS_DYNAMICANCS_HEALTHSPORTSOAF_BAKASU
STATUS=STAGE2_V0225_INCREMENTAL_PATCHED
FORMAT=erofs-lz4hc-9+avb-hashtree-sha256-fec2-rsa4096
SYSTEM_BYTES=1736544256
SYSTEM_EXT_BYTES=${SEXT_BYTES}
PRODUCT_BYTES=${PROD_BYTES}
EOF

if [ -f "${SELF_DIR}/install.sh" ]; then
    cp "${SELF_DIR}/install.sh" "${TARGET_DIR}/install.sh"
fi

echo ""
echo "[PASS] system.img patched to v0.2.25 (F1/F2 keys, SaleMode=3/Charging, 53 Reserve WatchFaces+Apps, Dynamic ANCS+Health/Sports OAF, BakaSU)!"
echo "[INFO] One-tap no-wipe DSU reboot helper installed at: /sdcard/reboot_to_dsu.sh"
echo "[INFO] Optional OOBE skip fallback helper installed at: /sdcard/skip_oobe.sh"
echo "[INFO] Now installing patched v0.2.25 DSU via ${TARGET_DIR}/install.sh ..."
echo ""

/system/bin/sh "${TARGET_DIR}/install.sh"
