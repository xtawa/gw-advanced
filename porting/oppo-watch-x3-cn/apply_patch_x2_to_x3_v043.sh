#!/system/bin/sh
# =============================================================================
# One-Tap Zero-Argument Cross-Device Incremental Patcher:
#   OPPO Watch X2 (OWW251 A.319 v0.4.2) -> OPPO Watch X3 (OWW261 A.318 v0.4.3)
#
# Replaces all 3 DSU partitions (system via blkdelta + system_ext & product)
# while preserving userdata_gsi by default when an existing DSU is detected.
# Because X2 (OWW251, 340dpi) -> X3 (OWW261, 320dpi) changes device model/SKU,
# pass `--wipe` if you prefer a clean userdata_gsi or see HeyTap pairing mismatch.
#
# Usage on watch (no arguments needed; run from stock Samsung One UI Watch):
#   sh /sdcard/oww261_a318_patch_v043/apply_patch.sh
# Optional clean wipe:
#   sh /sdcard/oww261_a318_patch_v043/apply_patch.sh --wipe
# =============================================================================
set -eu

export PATH=/system/bin:/vendor/bin:/data/adb/ksu/bin:/data/adb/ap/bin:/data/adb/magisk:/sbin:/usr/bin:/bin
unset LD_LIBRARY_PATH

FORCE_WIPE=0
for arg in "$@"; do
    case "$arg" in
        --wipe) FORCE_WIPE=1 ;;
        -h|--help)
            echo "Usage: sh $0 [--wipe]"
            echo "  Default: preserves existing DSU userdata_gsi (updates system/system_ext/product)."
            echo "  --wipe : wipes existing DSU + userdata_gsi and runs fresh X3 install.sh."
            exit 0
            ;;
        *)
            echo "[ERROR] Unknown argument: $arg (use --wipe for a clean wipe)" >&2
            exit 2
            ;;
    esac
done

SELF_DIR="$(cd "$(dirname "$0")" && pwd)"
SELF_ABS="${SELF_DIR}/$(basename "$0")"

if [ "$(id -u)" -ne 0 ]; then
    echo "[INFO] Requesting root via su..."
    if [ "$FORCE_WIPE" -eq 1 ]; then
        exec su -c "/system/bin/sh '${SELF_ABS}' --wipe"
    else
        exec su -c "/system/bin/sh '${SELF_ABS}'"
    fi
fi

# Never run inside an active DSU; user must run from stock SM-L705F One UI Watch.
GSI_STAT="$(gsi_tool status 2>&1 || true)"
echo "[INFO] Current gsi_tool status: ${GSI_STAT}"
if echo "$GSI_STAT" | grep -qi "running"; then
    echo "[ERROR] Currently booted inside DSU! Please reboot back to stock Samsung One UI Watch first." >&2
    exit 1
fi

PATCH_X2_TO_X3="${SELF_DIR}/system_x2_v042_to_x3_v043.bdp"
NEW_SEXT_IMG="${SELF_DIR}/system_ext.img"
NEW_PROD_IMG="${SELF_DIR}/product.img"
APPLIER_SRC="${SELF_DIR}/blkdelta_apply"
APPLIER_TMP="/data/local/tmp/oww_blkdelta_apply"

X2_V042_SYS_SHA="2ca8cfa1ef3cdc98c4a301ec7174abb0dc127993f3a06224790c133b322e4350"
X3_V043_SYS_SHA="4c20d09003ea57b7dd7f825e777cf3fb95fc259a2a5bd165da298f4a03f10c1c"
X3_V043_SEXT_SHA="bf693e97400011d63d6acf79769f67d0c2f4797d317e74920dd5b6a4e4d134bb"
X3_V043_PROD_SHA="cb21efa657777d3d174488bfec51f821f844cc78180c67d7cbcbc22e424b3178"

X3_V043_SYS_BYTES="1772347392"
X3_V043_SEXT_BYTES="63696896"
X3_V043_PROD_BYTES="70180864"

if [ ! -f "$PATCH_X2_TO_X3" ] || [ ! -f "$NEW_SEXT_IMG" ] || [ ! -f "$NEW_PROD_IMG" ] || [ ! -f "$APPLIER_SRC" ]; then
    echo "[ERROR] Missing patch payload files or blkdelta_apply in ${SELF_DIR}" >&2
    exit 1
fi

# 1. Auto-discover existing OWW251 (X2) or OWW261 (X3) DSU directory on watch
TARGET_DIR=""
for cand in \
    /sdcard/oww261_a318_stage2_v0.4.3 \
    /sdcard/Download/oww261_a318_stage2_v0.4.3 \
    /storage/emulated/0/oww261_a318_stage2_v0.4.3 \
    /sdcard/oww251_a319_stage2_v0.4.2 \
    /sdcard/Download/oww251_a319_stage2_v0.4.2 \
    /storage/emulated/0/oww251_a319_stage2_v0.4.2 \
    /sdcard/oww251_a319_stage2_v0.4.1 \
    /sdcard/Download/oww251_a319_stage2_v0.4.1 \
    /storage/emulated/0/oww251_a319_stage2_v0.4.1 \
    /sdcard/oww251_a319_stage2_v0.4.0 \
    /sdcard/Download/oww251_a319_stage2_v0.4.0 \
    /storage/emulated/0/oww251_a319_stage2_v0.4.0 \
    /sdcard/oww251_a319_stage2_v0.3.9 \
    /sdcard/Download/oww251_a319_stage2_v0.3.9 \
    /storage/emulated/0/oww251_a319_stage2_v0.3.9 \
    /sdcard/oww251_a319_stage2_v0.3.8 \
    /sdcard/oww251_a319_stage2_v0.3.7 \
    /sdcard/oww251_a319_stage2_v0.3.6 \
    /sdcard/oww251_a319_stage2_v0.3.5 \
    /sdcard/oww251_a319_stage2_v0.3.4 \
    /sdcard/oww251_a319_stage2_v0.3.1 \
    /storage/emulated/0/oww251_a319_stage2_v0.3.1; do
    if [ -f "${cand}/system.img" ] && [ -f "${cand}/dsu_install_on_watch.sh" ]; then
        TARGET_DIR="$cand"
        break
    fi
done

if [ -z "$TARGET_DIR" ]; then
    for cand in /sdcard/* /sdcard/Download/* /sdcard/*/*; do
        if [ -f "${cand}/system.img" ] && [ -f "${cand}/dsu_install_on_watch.sh" ] && \
           [ -f "${cand}/MANIFEST.env" ] && \
           grep -qE 'oww(251-a319|261-a318)-stage2-v0\.' "${cand}/MANIFEST.env" 2>/dev/null; then
            TARGET_DIR="$cand"
            break
        fi
    done
fi

if [ -z "$TARGET_DIR" ]; then
    echo "[ERROR] Cannot find existing oww251_a319 / oww261_a318 DSU folder on /sdcard!" >&2
    echo "        Please keep your extracted X2 v0.4.2 folder on /sdcard." >&2
    exit 1
fi

HAS_EXISTING_DSU=0
if echo "$GSI_STAT" | grep -qiE "installed|enabled|disabled"; then
    HAS_EXISTING_DSU=1
fi
KEEP_USERDATA=0
if [ "$HAS_EXISTING_DSU" -eq 1 ] && [ "$FORCE_WIPE" -eq 0 ]; then
    KEEP_USERDATA=1
fi

echo "========================================================================"
echo " X2 (OWW251 A.319 v0.4.2) -> X3 (OWW261 A.318 v0.4.3) Incremental Patcher"
echo " Target folder: ${TARGET_DIR}"
if [ "$KEEP_USERDATA" -eq 1 ]; then
    echo " Install mode : ZERO-WIPE (replaces system/system_ext/product, keeps userdata_gsi)"
    echo "                (Tip: if HeyTap pairing or 320dpi layout acts odd, re-run with --wipe)"
elif [ "$FORCE_WIPE" -eq 1 ]; then
    echo " Install mode : CLEAN WIPE (--wipe requested; recreating userdata_gsi)"
else
    echo " Install mode : FRESH INSTALL (no existing DSU detected)"
fi
echo "========================================================================"

# 2. Validate current system.img BEFORE modifying anything
echo "[INFO] Detecting current system.img version (SHA-256)..."
CUR_SHA="$(sha256sum "${TARGET_DIR}/system.img" | awk '{print $1}')"
echo "[INFO] Current system.img SHA-256: ${CUR_SHA}"

NEED_SYS_PATCH=0
if [ "$CUR_SHA" = "$X3_V043_SYS_SHA" ]; then
    echo "[PASS] system.img is already at X3 OWW261 A.318 v0.4.3; skipping delta apply."
elif [ "$CUR_SHA" = "$X2_V042_SYS_SHA" ]; then
    NEED_SYS_PATCH=1
else
    echo "[ERROR] Unsupported system.img SHA-256: ${CUR_SHA}" >&2
    echo "        This X2->X3 patch requires X2 A.319 v0.4.2 (${X2_V042_SYS_SHA})." >&2
    echo "        If you are on v0.3.9/v0.4.1, apply the X2 v0.4.2 patch first, or use the full X3 v0.4.3 .7z." >&2
    echo "[INFO] Existing DSU installation & userdata were NOT modified." >&2
    exit 1
fi

# Stage helper scripts
for helper in reboot_to_dsu.sh skip_oobe.sh grab_hw_touch_logs.sh; do
    if [ -f "${SELF_DIR}/${helper}" ]; then
        cp "${SELF_DIR}/${helper}" "${TARGET_DIR}/${helper}" 2>/dev/null || true
        cp "${SELF_DIR}/${helper}" "/sdcard/${helper}" 2>/dev/null || true
    fi
done

gsi_tool cancel 2>/dev/null || true
if [ "$FORCE_WIPE" -eq 1 ]; then
    echo "[INFO] --wipe specified: clearing prior DSU + userdata_gsi..."
    gsi_tool wipe 2>/dev/null || true
fi

ORIG_ENFORCE="$(getenforce 2>/dev/null || echo Unknown)"
cleanup() {
    rm -f "$APPLIER_TMP" 2>/dev/null || true
    if [ "$ORIG_ENFORCE" = "Enforcing" ]; then
        setenforce 1 2>/dev/null || true
    fi
}
trap cleanup EXIT INT TERM

if [ "$NEED_SYS_PATCH" -eq 1 ]; then
    AVAIL_KB="$(df -Pk "$TARGET_DIR" 2>/dev/null | awk 'NR==2 {print $4}' || echo 0)"
    case "${AVAIL_KB:-}" in
        ''|*[!0-9]*) AVAIL_KB=0 ;;
    esac
    if [ "$AVAIL_KB" -gt 0 ] && [ "$AVAIL_KB" -lt 1950000 ]; then
        echo "[ERROR] Not enough free space in ${TARGET_DIR}: $((AVAIL_KB / 1024)) MiB free, need >= 1905 MiB." >&2
        echo "        Your existing DSU & userdata_gsi were NOT touched." >&2
        exit 1
    fi

    cp "$APPLIER_SRC" "$APPLIER_TMP"
    chmod 0755 "$APPLIER_TMP"

    echo "[INFO] Applying fast delta (X2 A.319 v0.4.2 -> X3 A.318 v0.4.3)..."
    "$APPLIER_TMP" "${TARGET_DIR}/system.img" "$PATCH_X2_TO_X3" "${TARGET_DIR}/system.img"
    rm -f "$APPLIER_TMP" 2>/dev/null || true

    NEW_SHA="$(sha256sum "${TARGET_DIR}/system.img" | awk '{print $1}')"
    if [ "$NEW_SHA" != "$X3_V043_SYS_SHA" ]; then
        echo "[ERROR] Patched system.img SHA-256 mismatch: ${NEW_SHA} != ${X3_V043_SYS_SHA}" >&2
        exit 1
    fi
fi

# Replace system_ext.img and product.img with X3 v0.4.3 images
echo "[INFO] Updating system_ext.img and product.img to X3 A.318 v0.4.3..."
cp -f "$NEW_SEXT_IMG" "${TARGET_DIR}/system_ext.img"
cp -f "$NEW_PROD_IMG" "${TARGET_DIR}/product.img"

GOT_SEXT_SHA="$(sha256sum "${TARGET_DIR}/system_ext.img" | awk '{print $1}')"
GOT_PROD_SHA="$(sha256sum "${TARGET_DIR}/product.img" | awk '{print $1}')"
if [ "$GOT_SEXT_SHA" != "$X3_V043_SEXT_SHA" ] || [ "$GOT_PROD_SHA" != "$X3_V043_PROD_SHA" ]; then
    echo "[ERROR] system_ext.img or product.img SHA-256 mismatch after copy!" >&2
    exit 1
fi

# 3. Update SHA256SUMS.txt, MANIFEST.env, and install.sh
cat > "${TARGET_DIR}/SHA256SUMS.txt" <<EOF
${X3_V043_SYS_SHA}  system.img
${X3_V043_SEXT_SHA}  system_ext.img
${X3_V043_PROD_SHA}  product.img
EOF

cat > "${TARGET_DIR}/MANIFEST.env" <<EOF
DONOR=oppo-watch-x3-cn-oww261-11-a.318
TARGET=sm-l705f-l705fxxs3bzf4
VERSION=oww261-a318-stage2-v0.4.3
MILESTONE=STAGE2_COLOROS17_OWW261_A318_V043_SLEEP_POWER_HEALTH_TOUCH_BEZEL_NFC_SIREN_MINIMAL
STATUS=STAGE2_OWW261_A318_V043_X2_INCREMENTAL_PATCHED
FORMAT=erofs-lz4hc-9+avb-hashtree-sha256-fec2-rsa4096
SYSTEM_BYTES=${X3_V043_SYS_BYTES}
SYSTEM_EXT_BYTES=${X3_V043_SEXT_BYTES}
PRODUCT_BYTES=${X3_V043_PROD_BYTES}
EOF

if [ -f "${SELF_DIR}/install.sh" ]; then
    cp -f "${SELF_DIR}/install.sh" "${TARGET_DIR}/install.sh"
fi

echo ""
echo "[PASS] All 3 partitions verified at OPPO Watch X3 (OWW261 A.318 v0.4.3)!"

# 4. Install into DSU: ZERO-WIPE in-place 3-partition replacement when existing DSU is present
if [ "$KEEP_USERDATA" -eq 1 ]; then
    echo "[INFO] Performing ZERO-WIPE in-place update of system/system_ext/product..."
    echo "[INFO] userdata_gsi will NOT be erased!"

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

    for part in system system_ext product; do
        P_BYTES="$(stat -c%s "${TARGET_DIR}/${part}.img" | tr -d '[:space:]')"
        echo "[INFO] Updating ${part}_gsi (${P_BYTES} bytes)..."
        if ! gsi_tool create-partition \
                --install-dir /data/gsi/dsu/ \
                --partition-name "$part" \
                --size "$P_BYTES" < "${TARGET_DIR}/${part}.img"; then
            echo "" >&2
            echo "[ERROR] Zero-wipe ${part}_gsi replacement failed (likely insufficient free /data space)!" >&2
            echo "[SAFE]  Your userdata_gsi was NOT wiped! Images on /sdcard are already updated to X3 v0.4.3." >&2
            echo "[HINT]  Free ~2.0 GiB on /sdcard and re-run, OR run 'sh ${SELF_ABS} --wipe'." >&2
            exit 1
        fi
    done

    echo "[INFO] Confirming single-boot (one-shot) safety mode..."
    gsi_tool enable --single-boot 2>/dev/null || true
    echo ""
    echo "========================================================================"
    echo "[SUCCESS] ZERO-WIPE upgrade to OPPO Watch X3 (OWW261 A.318 v0.4.3) complete!"
    echo "          userdata_gsi PRESERVED (run with --wipe if HeyTap pairing needs reset)."
    echo "Final gsi_tool status:"
    gsi_tool status || true
    echo ""
    echo "NEXT STEPS:"
    echo "  1. Keep watch on charger (>= 50% battery) and run: reboot"
    echo "  2. If anything goes wrong, hold Home+Back (~10s) to return to stock."
    echo "========================================================================"
    exit 0
fi

echo "[INFO] Running full X3 DSU install via ${TARGET_DIR}/install.sh ..."
/system/bin/sh "${TARGET_DIR}/install.sh"
