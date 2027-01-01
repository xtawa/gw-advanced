#!/system/bin/sh
# =============================================================================
# One-Tap Zero-Argument STRICT ZERO-WIPE Incremental Updater for
# OPPO Watch X3 (OWW261_11_A.318) DSU on Galaxy Watch Ultra (SM-L705F)
#
# Replaces ONLY `system_gsi` in-place while strictly preserving `userdata_gsi`
# (pairing, apps, watchfaces, settings), `system_ext_gsi`, and `product_gsi`.
# Works on ANY already-installed X3 A.318 DSU version (v0.5.0 / 58774f1 /
# 496720f / c5bb08a / b51894c) with zero base-version delta matching required!
#
# Usage on watch (run from stock Samsung One UI Watch, e.g. tap in MT Manager):
#   sh /sdcard/<unzipped_dir>/upgrade_keep_data.sh
# =============================================================================
set -eu

export PATH="${OWW_TEST_PATH_PREFIX:+${OWW_TEST_PATH_PREFIX}:}/system/bin:/vendor/bin:/data/adb/ksu/bin:/data/adb/ap/bin:/data/adb/magisk:/sbin:/usr/bin:/bin"
unset LD_LIBRARY_PATH

DSU_INSTALL_DIR="${OWW_DSU_INSTALL_DIR:-/data/gsi/dsu}"
SDCARD_ROOT="${OWW_SDCARD_ROOT:-/sdcard}"

if [ "$(id -u)" -ne 0 ]; then
    echo "[INFO] Requesting root via su..."
    SELF_ABS="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)/$(basename -- "$0")"
    exec su -c "/system/bin/sh '${SELF_ABS}'"
fi

parse_gsi_status() {
    _rc="$1"
    _raw="$2"
    GSI_IS_RUNNING=0
    GSI_HAS_EXISTING=0
    GSI_IS_ENABLED=0
    GSI_HAS_ERROR=0

    if [ "$_rc" -ne 0 ]; then
        GSI_HAS_ERROR=1
        return 0
    fi

    _saw_positive_installed=0
    _saw_positive_enabled=0
    _saw_disabled=0
    _saw_not_installed=0
    _saw_not_enabled=0
    _saw_unknown_or_err=0
    _saw_any_line=0

    _norm="$(printf '%s\n' "$_raw" | tr '[:upper:]' '[:lower:]' | tr '\r' '\n')"
    while IFS= read -r _line; do
        _line="$(printf '%s' "$_line" | sed -e 's/^[[:space:]]*//' -e 's/[[:space:]]*$//' -e 's/[[:space:]][[:space:]]*/ /g')"
        [ -n "$_line" ] || continue
        _saw_any_line=1

        case "$_line" in
            "running") GSI_IS_RUNNING=1 ;;
            "installed") _saw_positive_installed=1 ;;
            "enabled"|"installed (enabled=true)")
                _saw_positive_enabled=1
                _saw_positive_installed=1 ;;
            "disabled"|"installed (enabled=false)")
                _saw_disabled=1
                _saw_positive_installed=1 ;;
            "not enabled") _saw_not_enabled=1 ;;
            "not installed"|"normal"|"none") _saw_not_installed=1 ;;
            "not running"|"single-boot"|"one-shot"|"boot once"|"boot_once") ;;
            *)
                if ! printf '%s\n' "$_line" | grep -Eq '^(\[[0-9]+\] [a-z0-9_.-]+|installed: [a-z0-9_.-]+|(avb )?public key \(sha1\): (\[none\]|[0-9a-f]{40}))$'; then
                    _saw_unknown_or_err=1
                fi ;;
        esac
    done <<EOF_GSI_PARSE
${_norm}
EOF_GSI_PARSE

    if [ "$_saw_positive_enabled" -eq 1 ] && { [ "$_saw_disabled" -eq 1 ] || [ "$_saw_not_enabled" -eq 1 ]; }; then
        GSI_HAS_ERROR=1
    fi
    if [ "$_saw_any_line" -eq 0 ] || [ "$_saw_unknown_or_err" -eq 1 ]; then
        GSI_HAS_ERROR=1
    fi
    if [ "$GSI_HAS_ERROR" -eq 0 ] && [ "$_saw_not_installed" -eq 0 ] && [ "$_saw_positive_installed" -eq 1 ]; then
        GSI_HAS_EXISTING=1
    fi
    if [ "$GSI_HAS_ERROR" -eq 0 ] && [ "$_saw_not_installed" -eq 0 ] && \
       [ "$_saw_not_enabled" -eq 0 ] && [ "$_saw_disabled" -eq 0 ] && [ "$_saw_positive_enabled" -eq 1 ]; then
        GSI_IS_ENABLED=1
    fi
}

# 1. Verify we are on stock Samsung One UI Watch and an existing DSU is installed.
GSI_RC=0
GSI_STAT="$(gsi_tool status 2>&1)" || GSI_RC=$?
echo "[INFO] Current gsi_tool status (rc=${GSI_RC}): ${GSI_STAT}"
parse_gsi_status "$GSI_RC" "$GSI_STAT"

if [ "$GSI_IS_RUNNING" -eq 1 ]; then
    echo "[ERROR] Currently booted inside DSU! Please reboot back to stock Samsung One UI Watch first." >&2
    exit 1
fi
if [ "$GSI_HAS_EXISTING" -ne 1 ] || [ "$GSI_HAS_ERROR" -ne 0 ] || [ ! -d "$DSU_INSTALL_DIR" ]; then
    echo "[ERROR] Cannot positively confirm an existing DSU installation (rc=${GSI_RC}, dir=${DSU_INSTALL_DIR})." >&2
    echo "[SAFE]  Refusing to wipe or create a fresh DSU from zero-wipe updater! Use the full package install.sh for first-time installs." >&2
    exit 1
fi

# 2. Locate directory containing system.img + SHA256SUMS.txt
match_dir() {
    [ -f "$1/system.img" ] && [ -f "$1/SHA256SUMS.txt" ]
}

DIR="$(CDPATH= cd -- "$(dirname -- "$0")" 2>/dev/null && pwd || true)"
if ! match_dir "$DIR"; then
    if match_dir "$(pwd)"; then
        DIR="$(pwd)"
    else
        FOUND=""
        for cand in \
            "${SDCARD_ROOT}"/oww261_a318_zerowipe* \
            "${SDCARD_ROOT}"/Download/oww261_a318_zerowipe* \
            "${SDCARD_ROOT}"/* "${SDCARD_ROOT}"/Download/* /data/local/tmp/*; do
            if match_dir "$cand"; then
                FOUND="$cand"
                break
            fi
        done
        if [ -z "$FOUND" ]; then
            echo "[ERROR] Cannot find system.img + SHA256SUMS.txt! Please unzip the full archive first." >&2
            exit 1
        fi
        DIR="$FOUND"
    fi
fi

echo "========================================================================"
echo " OPPO Watch X3 (OWW261 A.318) ZERO-WIPE Incremental Updater"
echo " Source folder: ${DIR}"
echo " Mode         : ZERO-WIPE (system_gsi only; userdata_gsi PRESERVED!)"
echo "========================================================================"

# 3. Verify system.img SHA-256 and 4096-byte alignment (64-bit safe via awk)
echo "[INFO] Verifying system.img SHA-256..."
(cd "$DIR" && grep ' system\.img$' SHA256SUMS.txt | sha256sum -c -)

SYS_BYTES="$(stat -c%s "${DIR}/system.img" | tr -d '[:space:]')"
if ! awk -v s="$SYS_BYTES" 'BEGIN { exit !((s + 0) > 0 && ((s + 0) % 4096) == 0) }'; then
    echo "[ERROR] system.img size (${SYS_BYTES}) is not a positive multiple of 4096 bytes!" >&2
    exit 1
fi
echo "[PASS] Verified system.img (${SYS_BYTES} bytes)"

# Stage helper scripts to /sdcard for convenience
for helper in reboot_to_dsu.sh skip_oobe.sh gw_pair_log_recorder.sh grab_hw_touch_logs.sh; do
    if [ -f "${DIR}/${helper}" ]; then
        cp -f "${DIR}/${helper}" "${SDCARD_ROOT}/${helper}" 2>/dev/null || true
    fi
done

# 4. Handle Samsung RKP / BakaSU SELinux policy for gsid Binder FD transfer
ORIG_ENFORCE="$(getenforce 2>/dev/null || echo Unknown)"
CUR_CTX="$(cat /proc/self/attr/current 2>/dev/null | tr -d '\0' || id -Z 2>/dev/null || echo unknown)"
CUR_DOM="$(echo "$CUR_CTX" | sed -n 's/^[^:]*:[^:]*:\([^:]*\):.*/\1/p')"
[ -n "$CUR_DOM" ] || CUR_DOM="su"

restore_selinux() {
    if [ "$ORIG_ENFORCE" = "Enforcing" ]; then
        setenforce 1 2>/dev/null || true
    fi
}
trap restore_selinux EXIT INT TERM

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

# 5. Replace ONLY system_gsi in-place (NEVER wipe userdata_gsi / system_ext_gsi / product_gsi!)
echo "[INFO] Replacing system_gsi in-place (${SYS_BYTES} bytes)..."
gsi_tool cancel 2>/dev/null || true
if ! gsi_tool create-partition \
        --install-dir "${DSU_INSTALL_DIR}/" \
        --partition-name system \
        --size "$SYS_BYTES" < "${DIR}/system.img"; then
    echo "[ERROR] gsi_tool create-partition failed! userdata_gsi was NOT wiped." >&2
    exit 1
fi

echo "[INFO] Enabling single-boot (one-shot) safety mode..."
ENABLE_OUT=""
if ! ENABLE_OUT="$(gsi_tool enable --single-boot 2>&1)"; then
    echo "[ERROR] gsi_tool enable --single-boot failed: ${ENABLE_OUT}" >&2
    echo "[SAFE]  userdata_gsi was NOT wiped, but DSU is NOT enabled yet." >&2
    exit 1
fi

FINAL_RC=0
FINAL_STAT="$(gsi_tool status 2>&1)" || FINAL_RC=$?
parse_gsi_status "$FINAL_RC" "$FINAL_STAT"
if [ "$GSI_IS_ENABLED" -ne 1 ] || [ "$GSI_IS_RUNNING" -eq 1 ] || [ "$GSI_HAS_ERROR" -ne 0 ]; then
    echo "[ERROR] Final gsi_tool status failed to confirm enabled (rc=${FINAL_RC}): ${FINAL_STAT}" >&2
    exit 1
fi

echo ""
echo "========================================================================"
echo "[SUCCESS] ZERO-WIPE update complete!"
echo "          userdata_gsi, system_ext_gsi, product_gsi PRESERVED!"
echo "Final gsi_tool status:"
echo "$FINAL_STAT"
echo ""
echo "NEXT STEPS:"
echo "  1. Keep watch on charger (>= 50% battery) and run: reboot"
echo "  2. If anything goes wrong, hold Home+Back (~10s) to return to stock."
echo "========================================================================"
