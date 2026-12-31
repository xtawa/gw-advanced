#!/system/bin/sh
# =============================================================================
# One-Tap Zero-Argument STRICT ZERO-WIPE Incremental Patcher:
#   OPPO Watch X3 (OWW261 A.318 v0.4.6) -> v0.4.7
#
# Executes strictly on stock Samsung One UI Watch (never inside DSU).
# Default mode is STRICT ZERO-WIPE:
#   - Uses exact line-by-line `gsi_tool status` parsing (explicitly rejecting
#     "not installed", "not enabled", "normal", "none", errors, and unknown
#     strings) AND checks `/data/gsi/dsu`; aborts immediately without touching
#     userdata or invoking `install.sh` if unrecognized/uninstalled.
#   - Scans ALL candidate DSU directories and selects by exact `system.img`
#     SHA-256 match (never stopping blindly at the first stale directory).
#   - Replaces ONLY `system_gsi` via
#     `gsi_tool create-partition --install-dir /data/gsi/dsu/ --partition-name system`.
#   - Strictly verifies `gsi_tool enable --single-boot` exit code AND exact final
#     `gsi_tool status` positive `enabled` confirmation (rejecting "not enabled"
#     and all negated forms) before reporting `[SUCCESS]`.
#   - Pass `--wipe` ONLY if you intentionally want a clean userdata wipe.
#
# New in OWW261 A.318 v0.4.7:
#   - Bidirectional cross-process AFE4510S ACK handshake (`GWEV` -> `GWAK`
#     `OK`/`BUSY`) between `sensors21_bridge_service` and `dccservice_stub`
#     with checked `sendto()`, retries, timeout protection, and lost AFE OFF
#     release resync (`mAfeReleasePending`) so ECG can NEVER overlap SpO2/HRV
#   - Per-channel exponential backoff (`500ms -> 1s -> 2s -> 4s -> 8s`) and
#     single-sensor fault isolation (`60s` low-frequency recovery preserving
#     fault history), eliminating the 50ms (20 Hz) retry & log storm
#   - Complete CPU partial-write rollback including write-succeeded/readback-
#     failed nodes + mandatory full post-rollback disk re-verification
#   - Priority-aware MCU async dispatch queue coalescing telemetry and protecting
#     critical control/lifecycle responses from overflow eviction
#   - Exact `gsi_tool status` parsing and SHA-256-matched directory selection
#
# Usage on watch (no arguments needed; run from stock Samsung One UI Watch):
#   sh /sdcard/oww261_a318_patch_v047/apply_patch_a318_v047.sh
# Optional clean wipe:
#   sh /sdcard/oww261_a318_patch_v047/apply_patch_a318_v047.sh --wipe
# =============================================================================
set -eu

export PATH="${OWW_TEST_PATH_PREFIX:+${OWW_TEST_PATH_PREFIX}:}/system/bin:/vendor/bin:/data/adb/ksu/bin:/data/adb/ap/bin:/data/adb/magisk:/sbin:/usr/bin:/bin"
unset LD_LIBRARY_PATH

DSU_INSTALL_DIR="${OWW_DSU_INSTALL_DIR:-/data/gsi/dsu}"
SDCARD_ROOT="${OWW_SDCARD_ROOT:-/sdcard}"
TMP_ROOT="${OWW_TMP_ROOT:-/data/local/tmp}"

FORCE_WIPE=0
for arg in "$@"; do
    case "$arg" in
        --wipe) FORCE_WIPE=1 ;;
        -h|--help)
            echo "Usage: sh $0 [--wipe]"
            echo "  Default: strict ZERO-WIPE mode (requires confirmed existing DSU; never wipes userdata_gsi)."
            echo "  --wipe : explicitly wipes existing DSU + userdata_gsi and runs clean install.sh."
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

# Exact line-by-line parser for `gsi_tool status` rejecting ALL negated/unknown/error forms
# (e.g. "not installed", "not enabled", "normal", "none", "error", "unavailable", empty).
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
            *"not installed"*|*"uninstalled"*|*"no gsi"*|*"no dsu"*|"normal"|"normal "*|"normal("*|"none"|"none "*|"none("*)
                _saw_not_installed=1
                ;;
            *"error"*|*"fail"*|*"denied"*|*"unavailable"*|*"cannot"*|*"unknown"*|*"invalid"*)
                _saw_unknown_or_err=1
                ;;
            "not running"|"not running "*|"not running("*)
                ;;
            "not enabled"|"not enabled "*|"not enabled("*)
                _saw_not_enabled=1
                ;;
            "running"|"running "*|"running("*)
                GSI_IS_RUNNING=1
                _saw_positive_installed=1
                ;;
            "enabled"|"enabled "*|"enabled("*)
                case "$_line" in
                    *"not enabled"*|*"disabled"*|*"false"*)
                        _saw_not_enabled=1
                        ;;
                    *)
                        _saw_positive_enabled=1
                        _saw_positive_installed=1
                        ;;
                esac
                ;;
            "disabled"|"disabled "*|"disabled("*)
                _saw_disabled=1
                _saw_positive_installed=1
                ;;
            "installed"|"installed "*|"installed("*)
                _saw_positive_installed=1
                case "$_line" in
                    *"not enabled"*|*"disabled"*)
                        _saw_not_enabled=1
                        ;;
                    *"enabled"*)
                        _saw_positive_enabled=1
                        ;;
                esac
                ;;
            "single-boot"|"single-boot "*|"one-shot"|"one-shot "*|"boot_once"|"boot_once "*)
                ;;
            "dsu"|"dsu "*|"active"*|"install"*|"/*"|"userdata"*|"system"*|"product"*|"scratch"*|"avb"*|"public"*|"slot"*|"version"*|*":"*|*"="*)
                case "$_line" in
                    *"not enabled"*|*"disabled"*)
                        _saw_not_enabled=1
                        ;;
                esac
                ;;
            *)
                case "$_line" in
                    *"not enabled"*)
                        _saw_not_enabled=1
                        ;;
                    *)
                        # Android 14+ gsi_tool status prints DSU slot / AVB key hex digests (e.g. 64-char hex).
                        if ! printf '%s' "$_line" | grep -qE '^[0-9a-f]{16,}$'; then
                            _saw_unknown_or_err=1
                        fi
                        ;;
                esac
                ;;
        esac
    done <<EOF_GSI_PARSE
${_norm}
EOF_GSI_PARSE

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

# Never run inside an active DSU; user must run from stock SM-L705F One UI Watch.
GSI_RC=0
GSI_STAT="$(gsi_tool status 2>&1)" || GSI_RC=$?
echo "[INFO] Current gsi_tool status (rc=${GSI_RC}): ${GSI_STAT}"
parse_gsi_status "$GSI_RC" "$GSI_STAT"
if [ "$GSI_IS_RUNNING" -eq 1 ]; then
    echo "[ERROR] Currently booted inside DSU! Please reboot back to stock Samsung One UI Watch first." >&2
    exit 1
fi

# STRICT ZERO-WIPE GUARD: default mode MUST positively confirm an existing DSU before proceeding.
# Never fall back to install.sh (--wipe-existing) when gsi_tool status fails, returns "not installed",
# "not enabled", "normal", or is unrecognized!
HAS_EXISTING_DSU=0
if [ "$GSI_HAS_EXISTING" -eq 1 ] && [ "$GSI_HAS_ERROR" -eq 0 ] && [ -d "$DSU_INSTALL_DIR" ]; then
    HAS_EXISTING_DSU=1
fi
if [ "$FORCE_WIPE" -eq 0 ] && [ "$HAS_EXISTING_DSU" -ne 1 ]; then
    echo "[ERROR] Cannot positively confirm an existing DSU installation (gsi_tool rc=${GSI_RC}, dir=${DSU_INSTALL_DIR})." >&2
    echo "[SAFE]  Refusing implicit wipe / install.sh fallback without explicit --wipe!" >&2
    echo "[HINT]  If gsid returned a transient error, retry on stock One UI Watch." >&2
    echo "[HINT]  Only if you intentionally want a clean wipe install, run: sh ${SELF_ABS} --wipe" >&2
    exit 1
fi

PATCH_43_47="${SELF_DIR}/system_a318_v043_to_v047.bdp"
PATCH_44_47="${SELF_DIR}/system_a318_v044_to_v047.bdp"
PATCH_46_47="${SELF_DIR}/system_a318_v046_to_v047.bdp"
APPLIER_SRC="${SELF_DIR}/blkdelta_apply"
APPLIER_TMP="${TMP_ROOT}/oww_blkdelta_apply"

V043_SYS_SHA="4c20d09003ea57b7dd7f825e777cf3fb95fc259a2a5bd165da298f4a03f10c1c"
V044_SYS_SHA="6ff47e7668a59c7db10fceb43b4bea849464c5edeff90344da48715d7abb1729"
V043_SEXT_SHA="bf693e97400011d63d6acf79769f67d0c2f4797d317e74920dd5b6a4e4d134bb"
V044_SEXT_SHA="78c37474b0eabd08384b06f9d6f45899b89472011e59ff5b9bc6f882307d3c74"
V043_PROD_SHA="cb21efa657777d3d174488bfec51f821f844cc78180c67d7cbcbc22e424b3178"
V044_PROD_SHA="531b0211b1d42ddb2bcb387f5eab7391c0494a7124907e8a45c845aff7eaa3be"

# Release-stamped v0.4.3 / v0.4.4 / v0.4.6 -> v0.4.7 metadata (populated automatically by
# v047_release.env shipped alongside the .bdp delta(s), or stamped inline at release time).
V046_SYS_SHA=""
V046_SEXT_SHA=""
V046_PROD_SHA=""
V047_SYS_SHA=""
V047_SEXT_SHA=""
V047_PROD_SHA=""
V047_SYS_BYTES=""
V047_SEXT_BYTES=""
V047_PROD_BYTES=""

if [ -f "${SELF_DIR}/v047_release.env" ]; then
    # shellcheck source=/dev/null
    . "${SELF_DIR}/v047_release.env"
fi

is_sha256() {
    echo "$1" | grep -qE '^[0-9a-f]{64}$'
}

HAS_ANY_BASE=0
if is_sha256 "$V046_SYS_SHA" && [ -f "$PATCH_46_47" ]; then
    HAS_ANY_BASE=1
fi
if is_sha256 "$V044_SYS_SHA" && [ -f "$PATCH_44_47" ]; then
    HAS_ANY_BASE=1
fi
if is_sha256 "$V043_SYS_SHA" && [ -f "$PATCH_43_47" ]; then
    HAS_ANY_BASE=1
fi

if ! is_sha256 "$V047_SYS_SHA" || [ "$HAS_ANY_BASE" -ne 1 ]; then
    echo "[ERROR] Missing valid V047_SYS_SHA or matching base SHA + .bdp delta in ${SELF_DIR}!" >&2
    echo "        Build the v0.4.7 DSU image first and package v047_release.env + .bdp delta(s)." >&2
    exit 1
fi

if [ ! -f "$APPLIER_SRC" ]; then
    echo "[ERROR] Missing blkdelta_apply in ${SELF_DIR}" >&2
    exit 1
fi

# 1. Auto-discover matching X3 A.318 DSU directory by verifying system.img SHA-256 across ALL
#    candidate folders (never blindly stopping at the first stale directory!).
EXACT_SRC_DIR=""
EXACT_SRC_SHA=""
EXACT_SRC_PATCH=""
EXACT_SRC_LABEL=""
ALREADY_DST_DIR=""
SEEN_DIRS=""
MISMATCH_REPORT=""

check_candidate_dir() {
    _cand="$1"
    [ -d "$_cand" ] || return 0
    [ -f "${_cand}/system.img" ] && [ -f "${_cand}/system_ext.img" ] && \
        [ -f "${_cand}/product.img" ] && [ -f "${_cand}/dsu_install_on_watch.sh" ] || return 0
    _canon="$(cd -P "$_cand" 2>/dev/null && pwd -P)" || _canon="$_cand"
    case "
${SEEN_DIRS}
" in
        *"
${_canon}
"*) return 0 ;;
    esac
    SEEN_DIRS="${SEEN_DIRS}
${_canon}"
    _sha="$(sha256sum "${_canon}/system.img" | awk '{print $1}')"
    if [ "$_sha" = "$V047_SYS_SHA" ]; then
        [ -n "$ALREADY_DST_DIR" ] || ALREADY_DST_DIR="$_canon"
    elif is_sha256 "$V046_SYS_SHA" && [ -f "$PATCH_46_47" ] && [ "$_sha" = "$V046_SYS_SHA" ]; then
        if [ -z "$EXACT_SRC_DIR" ]; then
            EXACT_SRC_DIR="$_canon"
            EXACT_SRC_SHA="$V046_SYS_SHA"
            EXACT_SRC_PATCH="$PATCH_46_47"
            EXACT_SRC_LABEL="v0.4.6"
        fi
    elif is_sha256 "$V044_SYS_SHA" && [ -f "$PATCH_44_47" ] && [ "$_sha" = "$V044_SYS_SHA" ]; then
        if [ -z "$EXACT_SRC_DIR" ]; then
            EXACT_SRC_DIR="$_canon"
            EXACT_SRC_SHA="$V044_SYS_SHA"
            EXACT_SRC_PATCH="$PATCH_44_47"
            EXACT_SRC_LABEL="v0.4.4"
        fi
    elif is_sha256 "$V043_SYS_SHA" && [ -f "$PATCH_43_47" ] && [ "$_sha" = "$V043_SYS_SHA" ]; then
        if [ -z "$EXACT_SRC_DIR" ]; then
            EXACT_SRC_DIR="$_canon"
            EXACT_SRC_SHA="$V043_SYS_SHA"
            EXACT_SRC_PATCH="$PATCH_43_47"
            EXACT_SRC_LABEL="v0.4.3"
        fi
    else
        MISMATCH_REPORT="${MISMATCH_REPORT}
  - ${_canon} (system.img sha256=${_sha})"
    fi
}

for cand in \
    "${SDCARD_ROOT}/oww261_a318_stage2_v0.4.7" \
    "${SDCARD_ROOT}/Download/oww261_a318_stage2_v0.4.7" \
    /storage/emulated/0/oww261_a318_stage2_v0.4.7 \
    "${SDCARD_ROOT}/oww261_a318_stage2_v0.4.6" \
    "${SDCARD_ROOT}/Download/oww261_a318_stage2_v0.4.6" \
    /storage/emulated/0/oww261_a318_stage2_v0.4.6 \
    "${SDCARD_ROOT}/oww261_a318_stage2_v0.4.5" \
    "${SDCARD_ROOT}/Download/oww261_a318_stage2_v0.4.5" \
    /storage/emulated/0/oww261_a318_stage2_v0.4.5 \
    "${SDCARD_ROOT}/oww261_a318_stage2_v0.4.4" \
    "${SDCARD_ROOT}/Download/oww261_a318_stage2_v0.4.4" \
    /storage/emulated/0/oww261_a318_stage2_v0.4.4 \
    "${SDCARD_ROOT}/oww261_a318_stage2_v0.4.3" \
    "${SDCARD_ROOT}/Download/oww261_a318_stage2_v0.4.3" \
    /storage/emulated/0/oww261_a318_stage2_v0.4.3 \
    "${SDCARD_ROOT}/oww251_a319_stage2_v0.4.2" \
    "${SDCARD_ROOT}/Download/oww251_a319_stage2_v0.4.2" \
    "${SDCARD_ROOT}/oww251_a319_stage2_v0.3.1" \
    "${SDCARD_ROOT}/Download/oww251_a319_stage2_v0.3.1" \
    /storage/emulated/0/oww251_a319_stage2_v0.3.1 \
    "${SDCARD_ROOT}"/* "${SDCARD_ROOT}"/Download/* "${SDCARD_ROOT}"/*/*; do
    check_candidate_dir "$cand"
done

TARGET_DIR=""
CUR_SHA=""
NEED_SYS_PATCH=0
if [ -n "$ALREADY_DST_DIR" ]; then
    TARGET_DIR="$ALREADY_DST_DIR"
    CUR_SHA="$V047_SYS_SHA"
    EXACT_SRC_LABEL="v0.4.7"
    NEED_SYS_PATCH=0
elif [ -n "$EXACT_SRC_DIR" ]; then
    TARGET_DIR="$EXACT_SRC_DIR"
    CUR_SHA="$EXACT_SRC_SHA"
    NEED_SYS_PATCH=1
fi

if [ -z "$TARGET_DIR" ]; then
    echo "[ERROR] Cannot find any folder with matching X3 A.318 base or v0.4.7 (${V047_SYS_SHA}) system.img on ${SDCARD_ROOT}!" >&2
    if [ -n "$MISMATCH_REPORT" ]; then
        echo "[INFO] Scanned non-matching DSU directories:${MISMATCH_REPORT}" >&2
    fi
    echo "[INFO] Existing DSU installation & userdata were NOT modified." >&2
    exit 1
fi

KEEP_USERDATA=0
if [ "$FORCE_WIPE" -eq 0 ]; then
    KEEP_USERDATA=1
fi

echo "========================================================================"
echo " OPPO Watch X3 (OWW261 A.318) Patcher: ${EXACT_SRC_LABEL} -> v0.4.7"
echo " Target folder: ${TARGET_DIR}"
if [ "$KEEP_USERDATA" -eq 1 ]; then
    echo " Install mode : ZERO-WIPE (keeps userdata_gsi: pairing/apps/settings intact!)"
else
    echo " Install mode : EXPLICIT CLEAN WIPE (--wipe passed; recreating userdata_gsi)"
fi
echo "========================================================================"

# 2. Report matched system.img SHA-256 and verify system_ext.img / product.img BEFORE modifying anything
echo "[INFO] Matched system.img SHA-256: ${CUR_SHA}"
if [ "$NEED_SYS_PATCH" -eq 0 ]; then
    echo "[PASS] system.img is already at X3 A.318 v0.4.7; skipping delta apply."
fi

SEXT_SHA="$(sha256sum "${TARGET_DIR}/system_ext.img" | awk '{print $1}')"
if [ "$SEXT_SHA" != "$V043_SEXT_SHA" ] && [ "$SEXT_SHA" != "$V044_SEXT_SHA" ] && \
   { [ -z "$V046_SEXT_SHA" ] || [ "$SEXT_SHA" != "$V046_SEXT_SHA" ]; } && \
   { [ -z "$V047_SEXT_SHA" ] || [ "$SEXT_SHA" != "$V047_SEXT_SHA" ]; }; then
    echo "[ERROR] Unsupported system_ext.img SHA-256: ${SEXT_SHA}" >&2
    echo "[INFO] Existing DSU installation & userdata were NOT modified." >&2
    exit 1
fi

PROD_SHA="$(sha256sum "${TARGET_DIR}/product.img" | awk '{print $1}')"
if [ "$PROD_SHA" != "$V043_PROD_SHA" ] && [ "$PROD_SHA" != "$V044_PROD_SHA" ] && \
   { [ -z "$V046_PROD_SHA" ] || [ "$PROD_SHA" != "$V046_PROD_SHA" ]; } && \
   { [ -z "$V047_PROD_SHA" ] || [ "$PROD_SHA" != "$V047_PROD_SHA" ]; }; then
    echo "[ERROR] Unsupported product.img SHA-256: ${PROD_SHA}" >&2
    echo "[INFO] Existing DSU installation & userdata were NOT modified." >&2
    exit 1
fi

# Stage helpers
for helper in reboot_to_dsu.sh skip_oobe.sh grab_hw_touch_logs.sh; do
    if [ -f "${SELF_DIR}/${helper}" ]; then
        cp -f "${SELF_DIR}/${helper}" "${TARGET_DIR}/${helper}" 2>/dev/null || true
        cp -f "${SELF_DIR}/${helper}" "${SDCARD_ROOT}/${helper}" 2>/dev/null || true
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

    echo "[INFO] Applying fast delta (X3 A.318 ${EXACT_SRC_LABEL} -> v0.4.7)..."
    "$APPLIER_TMP" "${TARGET_DIR}/system.img" "$EXACT_SRC_PATCH" "${TARGET_DIR}/system.img"
    rm -f "$APPLIER_TMP" 2>/dev/null || true

    NEW_SHA="$(sha256sum "${TARGET_DIR}/system.img" | awk '{print $1}')"
    if [ "$NEW_SHA" != "$V047_SYS_SHA" ]; then
        echo "[ERROR] Patched system.img SHA-256 mismatch: ${NEW_SHA} != ${V047_SYS_SHA}" >&2
        exit 1
    fi
fi

SYS_BYTES="$(stat -c%s "${TARGET_DIR}/system.img" | tr -d '[:space:]')"
SEXT_BYTES="$(stat -c%s "${TARGET_DIR}/system_ext.img" | tr -d '[:space:]')"
PROD_BYTES="$(stat -c%s "${TARGET_DIR}/product.img" | tr -d '[:space:]')"
[ -n "$V047_SYS_BYTES" ] || V047_SYS_BYTES="$SYS_BYTES"
[ -n "$V047_SEXT_BYTES" ] || V047_SEXT_BYTES="$SEXT_BYTES"
[ -n "$V047_PROD_BYTES" ] || V047_PROD_BYTES="$PROD_BYTES"

# 3. Update SHA256SUMS.txt, MANIFEST.env, and install.sh in target folder
cat > "${TARGET_DIR}/SHA256SUMS.txt" <<EOF
${V047_SYS_SHA}  system.img
${SEXT_SHA}  system_ext.img
${PROD_SHA}  product.img
EOF

cat > "${TARGET_DIR}/MANIFEST.env" <<EOF
DONOR=oppo-watch-x3-cn-oww261-11-a.318
TARGET=sm-l705f-l705fxxs3bzf4
VERSION=oww261-a318-stage2-v0.4.7
MILESTONE=STAGE2_COLOROS17_OWW261_A318_V047_CROSS_PROC_AFE_ACK_BACKOFF_ROLLBACK
STATUS=STAGE2_OWW261_A318_V047_INCREMENTAL_PATCHED
FORMAT=erofs-lz4hc-9+avb-hashtree-sha256-fec2-rsa4096
SYSTEM_BYTES=${V047_SYS_BYTES}
SYSTEM_EXT_BYTES=${V047_SEXT_BYTES}
PRODUCT_BYTES=${V047_PROD_BYTES}
EOF

if [ -f "${SELF_DIR}/install.sh" ]; then
    cp -f "${SELF_DIR}/install.sh" "${TARGET_DIR}/install.sh"
fi

echo ""
echo "[PASS] system.img verified at OPPO Watch X3 A.318 v0.4.7!"

# 4. Install into DSU: ZERO-WIPE in-place system_gsi replacement by default
if [ "$KEEP_USERDATA" -eq 1 ]; then
    echo "[INFO] Performing ZERO-WIPE in-place update of system_gsi (${SYS_BYTES} bytes)..."
    echo "[INFO] userdata_gsi, system_ext_gsi, and product_gsi will NOT be erased!"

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

    if ! gsi_tool create-partition \
            --install-dir "${DSU_INSTALL_DIR}/" \
            --partition-name system \
            --size "$SYS_BYTES" < "${TARGET_DIR}/system.img"; then
        echo "" >&2
        echo "[ERROR] Zero-wipe system_gsi replacement failed (likely insufficient free /data space)!" >&2
        echo "[SAFE]  Your userdata_gsi was NOT wiped! system.img on ${SDCARD_ROOT} is already patched to v0.4.7." >&2
        echo "[HINT]  Option A (keep all data): free ~1.9 GiB on ${SDCARD_ROOT} and re-run this script." >&2
        echo "[HINT]  Option B (clean wipe)   : run 'sh ${SELF_ABS} --wipe'." >&2
        exit 1
    fi

    echo "[INFO] Enabling single-boot (one-shot) safety mode..."
    ENABLE_OUT=""
    if ! ENABLE_OUT="$(gsi_tool enable --single-boot 2>&1)"; then
        echo "[ERROR] gsi_tool enable --single-boot failed: ${ENABLE_OUT}" >&2
        echo "[SAFE]  Your userdata_gsi was NOT wiped, but DSU is NOT enabled for next boot." >&2
        echo "[HINT]  Run 'gsi_tool enable --single-boot' manually on stock One UI Watch before rebooting." >&2
        exit 1
    fi
    FINAL_RC=0
    FINAL_STAT="$(gsi_tool status 2>&1)" || FINAL_RC=$?
    parse_gsi_status "$FINAL_RC" "$FINAL_STAT"
    if [ "$GSI_IS_ENABLED" -ne 1 ] || [ "$GSI_IS_RUNNING" -eq 1 ] || [ "$GSI_HAS_ERROR" -ne 0 ]; then
        echo "[ERROR] Final gsi_tool status failed to positively confirm enabled (rc=${FINAL_RC}): ${FINAL_STAT}" >&2
        echo "[SAFE]  Your userdata_gsi was NOT wiped, but DSU boot enablement could not be verified." >&2
        exit 1
    fi

    echo ""
    echo "========================================================================"
    echo "[SUCCESS] ZERO-WIPE update to OPPO Watch X3 A.318 v0.4.7 complete!"
    echo "          userdata_gsi (pairing, apps, watchfaces, settings) PRESERVED!"
    echo "Final gsi_tool status:"
    echo "$FINAL_STAT"
    echo ""
    echo "NEXT STEPS:"
    echo "  1. Keep watch on charger (>= 50% battery) and run: reboot"
    echo "  2. If anything goes wrong, hold Home+Back (~10s) to return to stock."
    echo "========================================================================"
    exit 0
fi

# Explicit --wipe gate: NEVER invoke install.sh (--wipe-existing) unless --wipe was explicitly passed!
if [ "$FORCE_WIPE" -ne 1 ]; then
    echo "[ERROR] Internal safety guard: refusing to run install.sh without explicit --wipe!" >&2
    exit 1
fi
echo "[INFO] Running full X3 DSU install via ${TARGET_DIR}/install.sh (--wipe explicitly requested)..."
/system/bin/sh "${TARGET_DIR}/install.sh"
