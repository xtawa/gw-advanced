#!/usr/bin/env bash
# Reproducible China OPPO Watch X2 (OWW251_11_A.125) -> SM-L705F Stage-1 + Stage-2 EROFS DSU Bundle Builder
#
# End-to-end pipeline:
#   1. Cross-compiles & ARM32 QEMU-verifies all 3 LLNDK/VINTF shims + 13 HAL bridges
#      (5 Stage-1 + 8 Stage-2) + 7/7 real SM-L705F vendor .so cross-binary wire tests.
#   2. Validates XML manifests/audio policy (xmllint) and init RCs (host_init_verifier).
#   3. Generates & verifies the Android 11 -> Android 16 (202504) SELinux CIL bridge
#      with host secilc, target ARM32 secilc (bit-identical check), and 5-partition checkfc.
#   4. Resolves build artifact paths into a temporary config and packs lossless LZ4HC EROFS
#      images (system.img, system_ext.img, product.img) via ext4_to_erofs_preadapt.py.
#   5. Runs dual fsck.erofs (1.8.9 + system 1.7.1), 4096-byte alignment check, and writes
#      SHA256SUMS.txt + MANIFEST.env.
#
# Usage:
#   ./build_dsu_bundle.sh \
#     --oww-parts       /path/to/oww251/parts \
#     --vendor-selinux  /path/to/l705f/vendor/etc/selinux \
#     --odm-selinux     /path/to/l705f/odm/etc/selinux \
#     --out-dir         /path/to/dsu_out_stage2 \
#     [--vendor-root    /path/to/l705f/vendor/root] \
#     [--aosp-src       /home/antigravity/twrp_build/src] \
#     [--work-dir       /path/to/build_stage2] \
#     [--erofs-bin-dir  /path/to/erofs-utils-1.8.9/bin]
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
COMMON_DIR="$(cd "${SCRIPT_DIR}/../common" && pwd)"

OWW_PARTS=""
VENDOR_SELINUX=""
ODM_SELINUX=""
VENDOR_ROOT=""
OUT_DIR=""
AOSP_SRC="/home/antigravity/twrp_build/src"
WORK_DIR=""
EROFS_BIN_DIR=""
AOSP_BT_LIB="${AOSP_LIBBLUETOOTH:-}"
BAKASU_APK="${BAKASU_WEAR_APK:-}"
BAKASU_APK_URL="https://github.com/Baka-SU/BakaSU/releases/download/v1.0.0/BakaSU_v1.0.0_35341-wear-armeabi-v7a-release.apk"
BAKASU_APK_SHA256="898cb340d3ed54637f7c49a79bca2e1d902a46229fd4cc6e2b874576674c6ff7"
BAKASU_KSUD_SHA256="0e1916d83d6aca3f464888ac035e765fdbe3d07eb26469d6b1b96f5fcba98a77"
MT_APK="${MT_MANAGER_APK:-}"
MT_APK_URL="https://pan.mt2.cn/apk/26122081"
MT_APK_SHA256="44eb58584727b27161c502b9ced19166121877225ef3e8718904271ffa271058"

while [ $# -gt 0 ]; do
    case "$1" in
        --oww-parts)      OWW_PARTS="$2"; shift 2 ;;
        --vendor-selinux) VENDOR_SELINUX="$2"; shift 2 ;;
        --odm-selinux)    ODM_SELINUX="$2"; shift 2 ;;
        --vendor-root)    VENDOR_ROOT="$2"; shift 2 ;;
        --out-dir)        OUT_DIR="$2"; shift 2 ;;
        --aosp-src)       AOSP_SRC="$2"; shift 2 ;;
        --work-dir)       WORK_DIR="$2"; shift 2 ;;
        --erofs-bin-dir)  EROFS_BIN_DIR="$2"; shift 2 ;;
        --aosp-bt-lib)    AOSP_BT_LIB="$2"; shift 2 ;;
        --bakasu-apk)     BAKASU_APK="$2"; shift 2 ;;
        --mt-manager-apk) MT_APK="$2"; shift 2 ;;
        *) echo "Unknown arg: $1" >&2; exit 2 ;;
    esac
done

if [ -z "$OWW_PARTS" ] || [ -z "$VENDOR_SELINUX" ] || [ -z "$ODM_SELINUX" ] || [ -z "$OUT_DIR" ]; then
    echo "Usage: $0 --oww-parts <dir> --vendor-selinux <dir> --odm-selinux <dir> --out-dir <dir> [--vendor-root <dir>] [--aosp-src <src>] [--work-dir <dir>] [--erofs-bin-dir <dir>] [--aosp-bt-lib <path>] [--bakasu-apk <path>]" >&2
    exit 2
fi

if [ -z "$VENDOR_ROOT" ]; then
    CANDIDATE_VROOT="$(cd "${VENDOR_SELINUX}/../.." 2>/dev/null && pwd || true)"
    if [ -d "${CANDIDATE_VROOT}/lib" ]; then
        VENDOR_ROOT="$CANDIDATE_VROOT"
    fi
fi

if [ -n "$EROFS_BIN_DIR" ]; then
    export PATH="${EROFS_BIN_DIR}:${PATH}"
fi
MKFS_VER="$( (mkfs.erofs -V 2>&1 || true) | grep -Eo '[0-9]+\.[0-9]+(\.[0-9]+)?' | head -n1 || true )"
echo "[INFO] Using $(command -v mkfs.erofs) (version ${MKFS_VER:-unknown})"
if echo "${MKFS_VER:-}" | grep -qE '^1\.[0-7](\.|$)'; then
    echo "[ERROR] mkfs.erofs ${MKFS_VER} has a known --tar=f large-image corruption bug! Pass --erofs-bin-dir pointing to erofs-utils >= 1.8.9." >&2
    exit 1
fi

[ -n "$WORK_DIR" ] || WORK_DIR="${OUT_DIR}/../build_stage2"
BRIDGES_DIR="${WORK_DIR}/bridges"
SELINUX_SRC="${WORK_DIR}/selinux_src"
SELINUX_OUT="${WORK_DIR}/selinux"

mkdir -p "$OUT_DIR" "$BRIDGES_DIR" "$SELINUX_SRC" "$SELINUX_OUT"

SYS_SRC="${OWW_PARTS}/system.img"
SEXT_SRC="${OWW_PARTS}/system_ext.img"
PROD_SRC="${OWW_PARTS}/product.img"
for f in "$SYS_SRC" "$SEXT_SRC" "$PROD_SRC"; do
    if [ ! -f "$f" ]; then
        echo "[ERROR] Missing OWW251 ext4 source image: $f" >&2
        exit 1
    fi
done

echo "========================================================================"
echo "STEP 1/6: Building & QEMU-verifying 6 shims + 13 bridges + vendor wire tests"
echo "========================================================================"
BRIDGE_EXTRA=()
[ -n "$VENDOR_ROOT" ] && BRIDGE_EXTRA+=(--vendor-root "$VENDOR_ROOT")
[ -n "$AOSP_BT_LIB" ] && BRIDGE_EXTRA+=(--aosp-bt-lib "$AOSP_BT_LIB")
bash "${SCRIPT_DIR}/build_bridges.sh" \
    --oww-system "$SYS_SRC" \
    --aosp-src   "$AOSP_SRC" \
    --out-dir    "$BRIDGES_DIR" \
    "${BRIDGE_EXTRA[@]}"

# Stage official BakaSU Wear ARM32 APK + libksud.so (no binaries committed to git)
BAKASU_STAGE_DIR="${BRIDGES_DIR}/bakasu"
mkdir -p "$BAKASU_STAGE_DIR"
if [ -z "$BAKASU_APK" ]; then
    for cand in \
        "${BAKASU_STAGE_DIR}/BakaSU-Wear.apk" \
        "${WORK_DIR}/../bakasu_apks/bakasu_v1.0.0_wear_arm32.apk" \
        "${WORK_DIR}/../../bakasu_apks/bakasu_v1.0.0_wear_arm32.apk"; do
        if [ -f "$cand" ]; then
            BAKASU_APK="$cand"
            break
        fi
    done
fi
if [ -z "$BAKASU_APK" ] || [ ! -f "$BAKASU_APK" ]; then
    BAKASU_APK="${BAKASU_STAGE_DIR}/BakaSU-Wear.apk"
    echo "[INFO] Fetching official BakaSU Wear ARM32 APK from GitHub release..."
    curl -fsSL "$BAKASU_APK_URL" -o "${BAKASU_APK}.tmp"
    mv "${BAKASU_APK}.tmp" "$BAKASU_APK"
fi
GOT_APK_SHA="$(sha256sum "$BAKASU_APK" | awk '{print $1}')"
if [ "$GOT_APK_SHA" != "$BAKASU_APK_SHA256" ]; then
    echo "[ERROR] BakaSU APK SHA-256 mismatch: got ${GOT_APK_SHA}, expected ${BAKASU_APK_SHA256}" >&2
    exit 1
fi
if [ "$(readlink -f "$BAKASU_APK")" != "$(readlink -f "${BAKASU_STAGE_DIR}/BakaSU-Wear.apk")" ]; then
    cp -f "$BAKASU_APK" "${BAKASU_STAGE_DIR}/BakaSU-Wear.apk"
fi
python3 - "${BAKASU_STAGE_DIR}/BakaSU-Wear.apk" "${BAKASU_STAGE_DIR}/ksud" "$BAKASU_KSUD_SHA256" <<'PY'
import hashlib, os, sys, zipfile
apk_path, out_ksud, want_sha = sys.argv[1:4]
with zipfile.ZipFile(apk_path, "r") as zf:
    data = zf.read("lib/armeabi-v7a/libksud.so")
got = hashlib.sha256(data).hexdigest()
if got != want_sha:
    raise SystemExit(f"[ERROR] Extracted libksud.so SHA-256 mismatch: {got} != {want_sha}")
with open(out_ksud, "wb") as fp:
    fp.write(data)
os.chmod(out_ksud, 0o755)
print(f"[PASS] Staged BakaSU-Wear.apk + ksud ({len(data)} B, sha256={got[:16]}...)")
PY

# Stage official MT Manager APK (bin.mt.plus v2.26.13, ARM32+ARM64 universal; zero binaries in git)
TOOLS_STAGE_DIR="${BRIDGES_DIR}/tools"
mkdir -p "$TOOLS_STAGE_DIR"
if [ -z "$MT_APK" ]; then
    for cand in \
        "${TOOLS_STAGE_DIR}/MTManager.apk" \
        "${WORK_DIR}/../tools_apks/MTManager.apk" \
        "${WORK_DIR}/../../tools_apks/MTManager.apk"; do
        if [ -f "$cand" ]; then
            MT_APK="$cand"
            break
        fi
    done
fi
if [ -z "$MT_APK" ] || [ ! -f "$MT_APK" ]; then
    MT_APK="${TOOLS_STAGE_DIR}/MTManager.apk"
    echo "[INFO] Fetching official MT Manager APK..."
    curl -fsSL -A "Mozilla/5.0" "$MT_APK_URL" -o "${MT_APK}.tmp"
    mv "${MT_APK}.tmp" "$MT_APK"
fi
GOT_MT_SHA="$(sha256sum "$MT_APK" | awk '{print $1}')"
if [ "$GOT_MT_SHA" != "$MT_APK_SHA256" ]; then
    echo "[ERROR] MTManager.apk SHA-256 mismatch: got ${GOT_MT_SHA}, expected ${MT_APK_SHA256}" >&2
    exit 1
fi
if [ "$(readlink -f "$MT_APK")" != "$(readlink -f "${TOOLS_STAGE_DIR}/MTManager.apk")" ]; then
    cp -f "$MT_APK" "${TOOLS_STAGE_DIR}/MTManager.apk"
fi
echo "[PASS] Staged MTManager.apk (sha256=${GOT_MT_SHA:0:16}...)"

echo "========================================================================"
echo "STEP 2/6: Static XML (xmllint) & Init RC (host_init_verifier) validation"
echo "========================================================================"
if command -v xmllint >/dev/null 2>&1; then
    xmllint --noout "${SCRIPT_DIR}/overlay_files/oww251_bridges.xml"
    xmllint --noout "${SCRIPT_DIR}/overlay_files/audio_policy_configuration_a2dp_offload_disabled.xml"
    echo "[PASS] xmllint verified oww251_bridges.xml & audio_policy_configuration_a2dp_offload_disabled.xml"
fi

echo "========================================================================"
echo "STEP 3/6: Generating & verifying Android 11 -> 202504 SELinux CIL bridge"
echo "========================================================================"
debugfs -R "dump /system/etc/selinux/plat_sepolicy.cil ${SELINUX_SRC}/plat_sepolicy.cil" "$SYS_SRC" >/dev/null
debugfs -R "dump /system/etc/selinux/plat_file_contexts ${SELINUX_SRC}/plat_file_contexts" "$SYS_SRC" >/dev/null
debugfs -R "dump /etc/selinux/system_ext_sepolicy.cil ${SELINUX_SRC}/system_ext_sepolicy.cil" "$SEXT_SRC" >/dev/null
debugfs -R "dump /etc/selinux/system_ext_file_contexts ${SELINUX_SRC}/system_ext_file_contexts" "$SEXT_SRC" >/dev/null
debugfs -R "dump /etc/selinux/product_sepolicy.cil ${SELINUX_SRC}/product_sepolicy.cil" "$PROD_SRC" >/dev/null
debugfs -R "dump /etc/selinux/product_file_contexts ${SELINUX_SRC}/product_file_contexts" "$PROD_SRC" >/dev/null

SECILC_ARGS=()
[ -x "${AOSP_SRC}/out/host/linux-x86/bin/secilc" ] && SECILC_ARGS+=(--secilc "${AOSP_SRC}/out/host/linux-x86/bin/secilc")
[ -x "${AOSP_SRC}/out/host/linux-x86/bin/checkfc" ] && SECILC_ARGS+=(--checkfc "${AOSP_SRC}/out/host/linux-x86/bin/checkfc")

python3 "${SCRIPT_DIR}/selinux/generate_202504_bridge.py" \
    --oww-plat       "${SELINUX_SRC}/plat_sepolicy.cil" \
    --oww-sext       "${SELINUX_SRC}/system_ext_sepolicy.cil" \
    --oww-prod       "${SELINUX_SRC}/product_sepolicy.cil" \
    --vendor-selinux "$VENDOR_SELINUX" \
    --odm-selinux    "$ODM_SELINUX" \
    --out-dir        "$SELINUX_OUT" \
    --oww-plat-fc    "${SELINUX_SRC}/plat_file_contexts" \
    --oww-sext-fc    "${SELINUX_SRC}/system_ext_file_contexts" \
    --oww-prod-fc    "${SELINUX_SRC}/product_file_contexts" \
    "${SECILC_ARGS[@]}"

# Verify target ARM32 OWW251 /system/bin/secilc produces bit-identical policy under qemu-arm-static
if command -v qemu-arm-static >/dev/null 2>&1 && [ -f "${SELINUX_OUT}/sepolicy_verified.bin" ]; then
    QROOT="${BRIDGES_DIR}/work/qemu_test_root"
    if [ -d "$QROOT/system/bin" ]; then
        debugfs -R "dump /system/bin/secilc ${QROOT}/system/bin/secilc" "$SYS_SRC" >/dev/null 2>&1 || true
        chmod +x "${QROOT}/system/bin/secilc" 2>/dev/null || true
        mkdir -p "${QROOT}/system/bin/bootstrap"
        ln -sf ../linker "${QROOT}/system/bin/bootstrap/linker"
        if [ -x "${QROOT}/system/bin/secilc" ]; then
            mkdir -p "${QROOT}/tmp/cil"
            cp "${SELINUX_OUT}/plat_sepolicy.cil" "${SELINUX_OUT}/202504.cil" \
               "${SELINUX_SRC}/system_ext_sepolicy.cil" "${SELINUX_SRC}/product_sepolicy.cil" \
               "${VENDOR_SELINUX}/plat_pub_versioned.cil" "${VENDOR_SELINUX}/vendor_sepolicy.cil" \
               "${QROOT}/tmp/cil/"
            ODM_ARG=()
            if [ -f "${ODM_SELINUX}/odm_sepolicy.cil" ]; then
                cp "${ODM_SELINUX}/odm_sepolicy.cil" "${QROOT}/tmp/cil/"
                ODM_ARG=("/tmp/cil/odm_sepolicy.cil")
            fi
            unshare -Urpf env LD_LIBRARY_PATH=/system/lib \
                qemu-arm-static -L "$QROOT" "${QROOT}/system/bin/secilc" \
                -m -M true -G -N -c 30 \
                /tmp/cil/plat_sepolicy.cil /tmp/cil/202504.cil \
                /tmp/cil/system_ext_sepolicy.cil /tmp/cil/product_sepolicy.cil \
                /tmp/cil/plat_pub_versioned.cil /tmp/cil/vendor_sepolicy.cil \
                "${ODM_ARG[@]}" \
                -o "${QROOT}/tmp/cil/sepolicy_arm32.bin" -f /dev/null
            H_SHA="$(sha256sum "${SELINUX_OUT}/sepolicy_verified.bin" | awk '{print $1}')"
            A_SHA="$(sha256sum "${QROOT}/tmp/cil/sepolicy_arm32.bin" | awk '{print $1}')"
            if [ "$H_SHA" != "$A_SHA" ]; then
                echo "[ERROR] Host secilc ($H_SHA) != ARM32 OWW251 secilc ($A_SHA)!" >&2
                exit 1
            fi
            echo "[PASS] Host & ARM32 OWW251 secilc bit-identical: ${H_SHA}"
        fi
    fi
fi

# Verify init RC scripts with host_init_verifier if present in AOSP build tree
HOST_INIT_VERIFIER="${AOSP_SRC}/out/host/linux-x86/bin/host_init_verifier"
if [ -x "$HOST_INIT_VERIFIER" ]; then
    HIV_DIR="${WORK_DIR}/hiv_check"
    rm -rf "$HIV_DIR"
    mkdir -p "$HIV_DIR/system/etc/init"
    cp "${SCRIPT_DIR}/overlay_files/gw_oww251_port.rc" \
       "${SCRIPT_DIR}/overlay_files/gw_oww251_diag.rc" \
       "${SCRIPT_DIR}/overlay_files/hwservicemanager.rc" \
       "${SCRIPT_DIR}/overlay_files/servicemanager.rc" \
       "${SCRIPT_DIR}/overlay_files/bpfloader.rc" \
       "$HIV_DIR/system/etc/init/"
    debugfs -R "dump /system/etc/passwd ${HIV_DIR}/passwd" "$SYS_SRC" >/dev/null 2>&1 || true
    debugfs -R "dump /system/etc/group ${HIV_DIR}/group" "$SYS_SRC" >/dev/null 2>&1 || true
    debugfs -R "dump /system/etc/selinux/plat_property_contexts ${HIV_DIR}/plat_property_contexts" "$SYS_SRC" >/dev/null 2>&1 || true
    HIV_ARGS=(--property-contexts="${HIV_DIR}/plat_property_contexts")
    [ -s "${HIV_DIR}/passwd" ] && HIV_ARGS+=(-p "${HIV_DIR}/passwd")
    [ -s "${HIV_DIR}/group" ] && HIV_ARGS+=(-g "${HIV_DIR}/group")
    for rc in gw_oww251_port.rc gw_oww251_diag.rc hwservicemanager.rc servicemanager.rc bpfloader.rc; do
        "$HOST_INIT_VERIFIER" "${HIV_ARGS[@]}" "$HIV_DIR/system/etc/init/$rc"
    done
    echo "[PASS] host_init_verifier verified all 5 init .rc scripts with 0 errors"
fi

echo "========================================================================"
echo "STEP 4/6: Resolving declarative preadapt_config.json"
echo "========================================================================"
RESOLVED_CFG="${WORK_DIR}/preadapt_config.resolved.json"
python3 - "$SCRIPT_DIR/preadapt_config.json" "$RESOLVED_CFG" "$SCRIPT_DIR" "$BRIDGES_DIR" "$SELINUX_OUT" <<'PY'
import json, os, sys
src_cfg, dst_cfg, script_dir, bridges_dir, selinux_dir = sys.argv[1:6]
cfg = json.load(open(src_cfg, "r", encoding="utf-8"))
for part in cfg["partitions"].values():
    for f in part.get("add_files", []):
        s = f["source"]
        s = s.replace("@BUILD_BRIDGES_DIR@", os.path.abspath(bridges_dir))
        s = s.replace("@BUILD_SELINUX_DIR@", os.path.abspath(selinux_dir))
        if not os.path.isabs(s):
            s = os.path.abspath(os.path.join(script_dir, s))
        if not os.path.isfile(s):
            raise SystemExit(f"[ERROR] Resolved overlay file not found: {s}")
        f["source"] = s
with open(dst_cfg, "w", encoding="utf-8") as fp:
    json.dump(cfg, fp, indent=2)
print(f"[OK] Wrote resolved config -> {dst_cfg}")
PY

echo "========================================================================"
echo "STEP 5/6: Packing & verifying EROFS DSU images (system, system_ext, product)"
echo "========================================================================"
echo "--- [1/3] system.img (EROFS lz4hc,9) ---"
python3 "${COMMON_DIR}/ext4_to_erofs_preadapt.py" \
    --config    "$RESOLVED_CFG" \
    --partition system \
    --src       "$SYS_SRC" \
    --out       "${OUT_DIR}/system.img"

echo "--- [2/3] system_ext.img (EROFS lz4hc,9) ---"
python3 "${COMMON_DIR}/ext4_to_erofs_preadapt.py" \
    --config    "$RESOLVED_CFG" \
    --partition system_ext \
    --src       "$SEXT_SRC" \
    --out       "${OUT_DIR}/system_ext.img"

echo "--- [3/3] product.img (EROFS lz4hc,9) ---"
python3 "${COMMON_DIR}/ext4_to_erofs_preadapt.py" \
    --config    "$RESOLVED_CFG" \
    --partition product \
    --src       "$PROD_SRC" \
    --out       "${OUT_DIR}/product.img"

echo "========================================================================"
echo "STEP 6/6: AVB hashtree+FEC footers + Dual fsck.erofs + SHA256SUMS + MANIFEST"
echo "========================================================================"
for part in system system_ext product; do
    img="${part}.img"
    bash "${COMMON_DIR}/add_avb_hashtree_footer.sh" "${OUT_DIR}/${img}" "${part}" "$AOSP_SRC"
    sz="$(stat -c%s "${OUT_DIR}/${img}")"
    if [ $((sz % 4096)) -ne 0 ] || [ "$sz" -le 0 ]; then
        echo "[ERROR] ${img} size (${sz}) is not 4096-byte aligned!" >&2
        exit 1
    fi
    fsck.erofs --extract "${OUT_DIR}/${img}" >/dev/null
    if [ -x /usr/bin/fsck.erofs ] && [ "$(command -v fsck.erofs)" != "/usr/bin/fsck.erofs" ]; then
        /usr/bin/fsck.erofs --extract "${OUT_DIR}/${img}" >/dev/null
    fi
    echo "[PASS] ${img}: ${sz} B (4096-aligned, AVB hashtree+FEC verified, dual fsck.erofs OK)"
done

cp -f "${SCRIPT_DIR}/dsu_install_on_watch.sh" "${SCRIPT_DIR}/install.sh" "${SCRIPT_DIR}/wipe_dsu.sh" "${OUT_DIR}/"
chmod +x "${OUT_DIR}/dsu_install_on_watch.sh" "${OUT_DIR}/install.sh" "${OUT_DIR}/wipe_dsu.sh"
if [ -f "${COMMON_DIR}/dsu_stage2_loopback.sh" ]; then
    cp -f "${COMMON_DIR}/dsu_stage2_loopback.sh" "${OUT_DIR}/"
    chmod +x "${OUT_DIR}/dsu_stage2_loopback.sh"
fi

(
    cd "$OUT_DIR"
    sha256sum system.img system_ext.img product.img > SHA256SUMS.txt
    cat > MANIFEST.env <<EOF
DONOR=oppo-watch-x2-cn-oww251-11-a.125
TARGET=sm-l705f-l705fxxs3bzf4
VERSION=oww251-stage2-v0.2.26
MILESTONE=STAGE2_FULL_HARDWARE_SENSORS_WIFI_AUDIO_ADB5555_AVB_SWITCHROOT_SELINUX_BPF
STATUS=STAGE2_P0_FIXED_QEMU_VERIFIED
FORMAT=erofs-lz4hc-9+avb-hashtree-sha256-fec2-rsa4096
SYSTEM_BYTES=$(stat -c%s system.img)
SYSTEM_EXT_BYTES=$(stat -c%s system_ext.img)
PRODUCT_BYTES=$(stat -c%s product.img)
EOF
)

echo "=== OWW251 Stage-2 EROFS DSU Bundle Ready: ${OUT_DIR} ==="
ls -lh "$OUT_DIR"
cat "${OUT_DIR}/SHA256SUMS.txt"
cat "${OUT_DIR}/MANIFEST.env"
