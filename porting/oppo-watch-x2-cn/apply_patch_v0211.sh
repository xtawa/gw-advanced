#!/system/bin/sh
# =============================================================================
# One-Tap Zero-Argument Incremental Patcher: OWW251 Stage-2 v0.2.4 / v0.2.10 -> v0.2.11
#
# Supports BOTH existing v0.2.4 (unpatched base .7z) AND v0.2.10 (currently on
# watch) in a single fast 1-step delta! Includes ALL cumulative fixes:
#   - v0.2.5: Linux 6.1 EROFS symlink gate + /proc/bootconfig init shim
#   - v0.2.6: composer@2.1 FMQ outQueueChanged + PRESENT_OR_VALIDATE_DISPLAY + memfd
#   - v0.2.7: Official oobe_skip_update_mcu=1 (bypasses 7-min BES MCU update while
#             keeping full ColorOS Watch language & HeyTap Health phone pairing)
#   - v0.2.8: Restores persist.sys.oaf.support=true, replaces BES2700-eRPC
#             libbluetooth.so with AOSP 11 Fluoride + ABI shim.
#   - v0.2.9: Replaces hardcoded "hello" BDNAME with "OPPO Watch X2 XXXX", adds
#             OWW251 model/color/marketname/prjname pairing props, and installs
#             non-destructive /sdcard/reboot_to_dsu.sh.
#   - v0.2.10: Commits "OPPO Watch X2 XXXX" on BT_STATE_ON, adds OPPO/ColorOS
#              Watch identity props, adds /system/lib/modules symlink + Wi-Fi
#              module loader (wlan0 UP), validates SHA-256 before gsi_tool wipe.
#   - v0.2.11:
#       1. Fixes com.android.bluetooth SIGKILL (9) every ~36s: intercepts OPPO
#          AdapterService.pingMcuBTStack() get_adapter_property(20) and replies
#          BTSTACK_STATE_ON (5) safely on bt_jni_thread (and no-ops type 21).
#       2. Fixes HeyTap Health BLE pairing stalling at "确认配对码" (6x connect
#          -> MTU=517 -> disconnect after 240ms): hooks gatt->server->add_service
#          to normalize 0000afaf 0x2902 CCCD permissions 0x0100 -> 0x0140
#          (adds GATT_PERM_WRITE_ENC_MITM so ATT_REQ_WRITE triggers SMP pairing
#          instead of GATT_WRITE_NOT_PERMIT).
#       3. Permanently removes persistent system/app/NfcNci to eliminate the
#          0.8s BES-eRPC SIGSEGV crash storm and tombstone spam.
#       4. Enables TRC_GATT=5 / TRC_SMP=5 / TRC_BTM=4 / TRC_SDP=4 in
#          /system/etc/bluetooth/bt_stack.conf for pairing diagnostics.
#
# Usage on watch (no arguments needed):
#   sh /sdcard/oww251_patch_v0211/apply_patch.sh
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

PATCH_24_211="${SELF_DIR}/system_v024_to_v0211.bdp"
PATCH_210_211="${SELF_DIR}/system_v0210_to_v0211.bdp"
APPLIER_SRC="${SELF_DIR}/blkdelta_apply"
APPLIER_TMP="/data/local/tmp/oww_blkdelta_apply"

V024_SYS_SHA="f6581d7e3f213c683ae3cb31f528090be7210a0f612c4dd696956d9fa4523a30"
V0210_SYS_SHA="032c999ebd7cb7d33789296ee30add44d6c5ef35cf43ee79caf3c95ac038ff0d"
V0211_SYS_SHA="25b631d68d2d468053cb0ff0bc98b7327ac74fa31b075666b43e5b043f771b40"
V024_SEXT_SHA="6c23c7ca662cfb11329b27ed71ccbf4e580928e8fb1650f3fb5754a0f6b2f0ca"
V024_PROD_SHA="e9027d92aea9f11d92889b873c064e2f3989c8c86fd74c00af1fdc300cd719d4"

if [ ! -f "$PATCH_24_211" ] || [ ! -f "$PATCH_210_211" ] || [ ! -f "$APPLIER_SRC" ]; then
    echo "[ERROR] Missing patch .bdp files or blkdelta_apply in ${SELF_DIR}" >&2
    exit 1
fi

# 1. Auto-discover existing v0.2.4 / v0.2.10 / v0.2.11 directory on watch
TARGET_DIR=""
for cand in \
    /sdcard/oww251_stage2_v0.2.4 \
    /sdcard/Download/oww251_stage2_v0.2.4 \
    /storage/emulated/0/oww251_stage2_v0.2.4 \
    /storage/emulated/0/Download/oww251_stage2_v0.2.4 \
    /sdcard/oww251_stage2_v0.2.10 \
    /sdcard/Download/oww251_stage2_v0.2.10 \
    /sdcard/oww251_stage2_v0.2.11 \
    /sdcard/Download/oww251_stage2_v0.2.11; do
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
           grep -qE 'oww251-stage2-v0\.2\.(4|5|6|7|8|9|10|11)' "${cand}/MANIFEST.env" 2>/dev/null; then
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

echo "=============================================================="
echo " OWW251 Stage-2 Incremental Patcher: v0.2.4 / v0.2.10 -> v0.2.11"
echo " Target folder: ${TARGET_DIR}"
echo "=============================================================="

# 2. Detect & validate current system.img version BEFORE wiping active DSU
echo "[INFO] Detecting current system.img version (SHA-256)..."
CUR_SHA="$(sha256sum "${TARGET_DIR}/system.img" | awk '{print $1}')"
echo "[INFO] Current system.img SHA-256: ${CUR_SHA}"

PATCH_TO_APPLY=""
PATCH_DESC=""
if [ "$CUR_SHA" = "$V0211_SYS_SHA" ]; then
    echo "[PASS] system.img is already at v0.2.11; skipping delta apply."
elif [ "$CUR_SHA" = "$V0210_SYS_SHA" ]; then
    PATCH_TO_APPLY="$PATCH_210_211"
    PATCH_DESC="v0.2.10 -> v0.2.11"
elif [ "$CUR_SHA" = "$V024_SYS_SHA" ]; then
    PATCH_TO_APPLY="$PATCH_24_211"
    PATCH_DESC="v0.2.4 -> v0.2.11"
else
    echo "[ERROR] Unsupported system.img SHA-256: ${CUR_SHA}" >&2
    echo "        Expected v0.2.10: ${V0210_SYS_SHA}" >&2
    echo "        Or       v0.2.4 : ${V024_SYS_SHA}" >&2
    echo "        Or       v0.2.11: ${V0211_SYS_SHA}" >&2
    echo "[INFO] Existing DSU installation was NOT modified." >&2
    exit 1
fi

# Stage one-tap no-wipe reboot_to_dsu.sh helper to /sdcard and TARGET_DIR
if [ -f "${SELF_DIR}/reboot_to_dsu.sh" ]; then
    cp "${SELF_DIR}/reboot_to_dsu.sh" "${TARGET_DIR}/reboot_to_dsu.sh" 2>/dev/null || true
    cp "${SELF_DIR}/reboot_to_dsu.sh" "/sdcard/reboot_to_dsu.sh" 2>/dev/null || true
    echo "[INFO] Installed no-wipe DSU reboot helper: /sdcard/reboot_to_dsu.sh"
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
${V0211_SYS_SHA}  system.img
${V024_SEXT_SHA}  system_ext.img
${V024_PROD_SHA}  product.img
EOF

cat > "${TARGET_DIR}/MANIFEST.env" <<'EOF'
DONOR=oppo-watch-x2-cn-oww251-11-a.125
TARGET=sm-l705f-l705fxxs3bzf4
VERSION=oww251-stage2-v0.2.11
MILESTONE=STAGE2_FULL_HARDWARE_SENSORS_WIFI_AUDIO_ADB5555_AVB_SWITCHROOT_SELINUX_BPF_BOOTCONFIG_DISPLAY_OAF_BT_MCU_GATT_WIFI
STATUS=STAGE2_V0211_INCREMENTAL_PATCHED
FORMAT=erofs-lz4hc-9+avb-hashtree-sha256-fec2-rsa4096
SYSTEM_BYTES=1723346944
SYSTEM_EXT_BYTES=52228096
PRODUCT_BYTES=112721920
EOF

if [ -f "${SELF_DIR}/install.sh" ]; then
    cp "${SELF_DIR}/install.sh" "${TARGET_DIR}/install.sh"
fi

echo ""
echo "[PASS] system.img patched to v0.2.11 (BT MCU ping fix + 0000afaf CCCD 0x0100->0x0140 SMP trigger + NfcNci crash removal + GATT/SMP trace + cumulative v0.2.5-v0.2.10)!"
echo "[INFO] One-tap no-wipe DSU reboot helper installed at: /sdcard/reboot_to_dsu.sh"
echo "[INFO] Now installing patched v0.2.11 DSU via ${TARGET_DIR}/install.sh ..."
echo ""

/system/bin/sh "${TARGET_DIR}/install.sh"
