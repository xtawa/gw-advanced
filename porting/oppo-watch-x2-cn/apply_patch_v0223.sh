#!/system/bin/sh
# =============================================================================
# One-Tap Zero-Argument Incremental Patcher: OWW251 Stage-2 v0.2.4 / v0.2.22 -> v0.2.23
#
# Supports v0.2.4 (unpatched base .7z) AND v0.2.22 in a single fast 1-step delta!
# Includes ALL cumulative fixes:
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
#   - v0.2.11: Fixes com.android.bluetooth SIGKILL (MCU ping prop 20/21),
#              normalizes 0000afaf 0x2902 CCCD permissions 0x0100 -> 0x0140,
#              and removes persistent system/app/NfcNci crash storm.
#   - v0.2.12: Patches BLE advertising to Public BD_ADDR (QR scan works!),
#              implements shadow 0000bb15 <-> 0000aa15 GATT service bridge,
#              and enables LoggingVModule GATT/BLE multi-adv diagnostics.
#   - v0.2.13: Fixes 16-byte (4-word) btgatt_callbacks_t hook in shim_gatt_init
#              so shadow 0000bb15 mounts (hooked=1) and triggers SMP pairing.
#   - v0.2.14: Fixes SMP LE SC DHKey Check failure (status=11) by redirecting
#              btm_ble_refresh_local_resolvable_private_addr (0x1D3C6C: 90b1 -> 20b1)
#              to use BLE_ADDR_PUBLIC + public BD_ADDR when local_rpa is empty,
#              and bumps TRC_BTM=5 in bt_stack.conf.
#   - v0.2.15: Extends dccservice_stub ("deamonserver") into a minimal MCU-response
#              emulator (389->390 SaveResponse, 391->392 RemoveResponse, {08,01})
#              so HeyAccessory KSC storage succeeds.
#   - v0.2.16: 64 MiB rotated /cache/oww251_logcat.log + HeyTap assert/oaflog
#              diagnostic switches (kept active until pairing passes).
#   - v0.2.17: Emulates BES2700 MCU DM_WORK_MODE(35) reply (work_mode=1 Smart/AP)
#              over 0000bb15 OAF BLE bridge + ANCS 7215->7216 auto-response.
#   - v0.2.18: Seamless 0000bb15 -> 0000aa15 OAF handoff so HeyAccessory enters
#              AP OAF immediately and connects wear:oobe.
#   - v0.2.19: Adds memfd_create/ftruncate/ftruncate64 to mediaextractor.policy
#              so media.extractor runs cleanly on Linux 6.1 GKI without SIGABRT.
#   - v0.2.20: Adds mediaswcodec to STAGE2_PERMISSIVE_DOMAINS + ships drop-in
#              ARM32 libion.so DMA-BUF heap shim (/dev/dma_heap/system) for
#              Android 11 C2AllocatorIon on Linux 6.1 GKI.
#   - v0.2.21: Patches BOTH Itanium C++ ABI constructor copies (C1 0xa73cc +
#              C2 0xa7b10) of MediaCodecList::MediaCodecList in libstagefright.so
#              so mediaswcodec c2.android.* codecs load cleanly past absent OMX.
#   - v0.2.22: Fixes HIDL 7.0 AUDIO_STREAM_DEFAULT -> "" (+ ENFORCED_AUDIBLE)
#              eliminating createAudioPatch -22 failures, and hardens
#              mediaswcodec.policy with 18 ARM32 vendor SP-HAL syscalls.
#   - v0.2.23 (BB15->AA15 OAF SESSION TEARDOWN + CAPEX ISOLATION + DISPLAY ID):
#       1. Fixes 30-second ResultPairActivity pairing timeout ("配对失败") caused
#          by iOS HeyTap Health sending wear:devicemanager commandId=7
#          (SystemInfoMessageHandler: phone_number_account + ConnectDeviceInfo
#          request) onto stale post-handoff 0000bb15 (sessionId=453) instead of
#          opening wear:devicemanager on 0000aa15:
#            a) Filters pre-handoff 0000bb15 Capex Query down to ONLY
#               wear:devicemanager; so iOS never routes other AP services
#               (wear:health.ftsport_record2, wear:watchappservice, wear:breeno)
#               to 0000bb15 and HeyAccessory emits a single-packet Capex response.
#            b) During 0000bb15 -> 0000aa15 handoff, sends outward OAF session-1
#               ServiceTerminationRequest (0x03) for all open 0000bb15 sessions
#               plus OAF session-2 Capex Incremental Update UNINSTALL (0x03,
#               updateType=0) on 0000bb15 BEFORE forwarding 0000aa15 subscribe
#               so iOS cleanly closes 0000bb15 wear:devicemanager and opens it on
#               0000aa15.
#            c) Explicitly rejects any residual post-handoff 0000bb15 SC req
#               with ServiceConnectionResponse status=0x04 so iOS falls back to
#               0000aa15 immediately instead of stalling.
#       2. Sets sys.build.display.id=OWW251_11_A.125 (in prop.default +
#          gw_oww251_port.rc) so HeyDeviceCompanion DeviceBaseInfo.getSoftVersion()
#          reports the real firmware version instead of "unknown".
#
# Usage on watch (no arguments needed):
#   sh /sdcard/oww251_patch_v0223/apply_patch.sh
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

PATCH_24_223="${SELF_DIR}/system_v024_to_v0223.bdp"
PATCH_222_223="${SELF_DIR}/system_v0222_to_v0223.bdp"
APPLIER_SRC="${SELF_DIR}/blkdelta_apply"
APPLIER_TMP="/data/local/tmp/oww_blkdelta_apply"

V024_SYS_SHA="f6581d7e3f213c683ae3cb31f528090be7210a0f612c4dd696956d9fa4523a30"
V0222_SYS_SHA="f795c5435c811051af63e6382eebd676be7d36dc57d58ce8d1929afd66ce6a32"
V0223_SYS_SHA="a9d53eee0163dd60a2917772cc8637657cfe0e58f888aca1d061daa6379fce48"
V024_SEXT_SHA="6c23c7ca662cfb11329b27ed71ccbf4e580928e8fb1650f3fb5754a0f6b2f0ca"
V0211_SEXT_SHA="a14d82b2ab4f88d663701e90e8afd2cf625d9ff3a01515a891f43c5b89ea2849"
V024_PROD_SHA="e9027d92aea9f11d92889b873c064e2f3989c8c86fd74c00af1fdc300cd719d4"
V0211_PROD_SHA="08ed9fa2abfc9c80174af051b17e7968adde8f1c810dc5442aee25e59092f48d"

if [ ! -f "$PATCH_24_223" ] || [ ! -f "$PATCH_222_223" ] || [ ! -f "$APPLIER_SRC" ]; then
    echo "[ERROR] Missing patch .bdp files or blkdelta_apply in ${SELF_DIR}" >&2
    exit 1
fi

# 1. Auto-discover existing v0.2.4 / v0.2.22 / v0.2.23 directory on watch
TARGET_DIR=""
for cand in \
    /sdcard/oww251_stage2_v0.2.4 \
    /sdcard/Download/oww251_stage2_v0.2.4 \
    /storage/emulated/0/oww251_stage2_v0.2.4 \
    /storage/emulated/0/Download/oww251_stage2_v0.2.4 \
    /sdcard/oww251_stage2_v0.2.22 \
    /sdcard/Download/oww251_stage2_v0.2.22 \
    /sdcard/oww251_stage2_v0.2.23 \
    /sdcard/Download/oww251_stage2_v0.2.23; do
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
           grep -qE 'oww251-stage2-v0\.2\.(4|5|6|7|8|9|10|11|12|13|14|15|16|17|18|19|20|21|22|23)' "${cand}/MANIFEST.env" 2>/dev/null; then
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

echo "========================================================================"
echo " OWW251 Stage-2 Incremental Patcher: v0.2.4 / v0.2.22 -> v0.2.23"
echo " Target folder: ${TARGET_DIR}"
echo "========================================================================"

# 2. Detect & validate current system/system_ext/product images BEFORE wiping active DSU
echo "[INFO] Detecting current system.img version (SHA-256)..."
CUR_SHA="$(sha256sum "${TARGET_DIR}/system.img" | awk '{print $1}')"
echo "[INFO] Current system.img SHA-256: ${CUR_SHA}"

PATCH_TO_APPLY=""
PATCH_DESC=""
if [ "$CUR_SHA" = "$V0223_SYS_SHA" ]; then
    echo "[PASS] system.img is already at v0.2.23; skipping delta apply."
elif [ "$CUR_SHA" = "$V0222_SYS_SHA" ]; then
    PATCH_TO_APPLY="$PATCH_222_223"
    PATCH_DESC="v0.2.22 -> v0.2.23"
elif [ "$CUR_SHA" = "$V024_SYS_SHA" ]; then
    PATCH_TO_APPLY="$PATCH_24_223"
    PATCH_DESC="v0.2.4 -> v0.2.23"
else
    echo "[ERROR] Unsupported system.img SHA-256: ${CUR_SHA}" >&2
    echo "        Expected v0.2.22: ${V0222_SYS_SHA}" >&2
    echo "        Or       v0.2.4 : ${V024_SYS_SHA}" >&2
    echo "        Or       v0.2.23: ${V0223_SYS_SHA}" >&2
    echo "[INFO] Existing DSU installation was NOT modified." >&2
    exit 1
fi

SEXT_SHA="$(sha256sum "${TARGET_DIR}/system_ext.img" | awk '{print $1}')"
if [ "$SEXT_SHA" = "$V024_SEXT_SHA" ]; then
    SEXT_BYTES=52228096
elif [ "$SEXT_SHA" = "$V0211_SEXT_SHA" ]; then
    SEXT_BYTES=52244480
else
    echo "[ERROR] Unsupported system_ext.img SHA-256: ${SEXT_SHA}" >&2
    echo "[INFO] Existing DSU installation was NOT modified." >&2
    exit 1
fi

PROD_SHA="$(sha256sum "${TARGET_DIR}/product.img" | awk '{print $1}')"
if [ "$PROD_SHA" = "$V024_PROD_SHA" ] || [ "$PROD_SHA" = "$V0211_PROD_SHA" ]; then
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
${V0223_SYS_SHA}  system.img
${SEXT_SHA}  system_ext.img
${PROD_SHA}  product.img
EOF

cat > "${TARGET_DIR}/MANIFEST.env" <<EOF
DONOR=oppo-watch-x2-cn-oww251-11-a.125
TARGET=sm-l705f-l705fxxs3bzf4
VERSION=oww251-stage2-v0.2.23
MILESTONE=STAGE2_FULL_HARDWARE_SENSORS_WIFI_AUDIO_ADB5555_AVB_SWITCHROOT_SELINUX_BPF_BOOTCONFIG_DISPLAY_OAF_BT_MCU_KSC_GATT16_PUBADV_SMPDHKEY_BB15_WIFI_DIAG64M_IOSDM35_ANCS_BB15AA15HANDOFF_MEMFDSECCOMP_CODEC2_C1C2_IONDMABUF_AUDIO7STREAM_SWCODECSECCOMP_BB15TEARDOWN_DISPLAYID
STATUS=STAGE2_V0223_INCREMENTAL_PATCHED
FORMAT=erofs-lz4hc-9+avb-hashtree-sha256-fec2-rsa4096
SYSTEM_BYTES=1723396096
SYSTEM_EXT_BYTES=${SEXT_BYTES}
PRODUCT_BYTES=${PROD_BYTES}
EOF

if [ -f "${SELF_DIR}/install.sh" ]; then
    cp "${SELF_DIR}/install.sh" "${TARGET_DIR}/install.sh"
fi

echo ""
echo "[PASS] system.img patched to v0.2.23 (bb15->aa15 OAF session teardown + Capex uninstall + SC reject + sys.build.display.id)!"
echo "[INFO] One-tap no-wipe DSU reboot helper installed at: /sdcard/reboot_to_dsu.sh"
echo "[INFO] Optional OOBE skip fallback helper installed at: /sdcard/skip_oobe.sh"
echo "[INFO] Now installing patched v0.2.23 DSU via ${TARGET_DIR}/install.sh ..."
echo ""

/system/bin/sh "${TARGET_DIR}/install.sh"
