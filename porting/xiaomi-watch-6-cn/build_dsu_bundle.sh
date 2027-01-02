#!/usr/bin/env bash
# Reproducible Xiaomi Watch 6 CN (lingxi, HyperOS 4.0 / OS4.0.53.5.VQFACNXM / Android 15)
# -> Samsung Galaxy Watch Ultra (SM-L705F, Android 16 / board_api_level=202504)
# Pure 3-Partition EROFS One-Shot DSU Bundle Builder (v0.1)
#
# Usage:
#   ./build_dsu_bundle.sh <lingxi_imgs_dir> <lingxi_ext7z_dir> <l705f_extracted_dir> \
#     <output_bundle_dir> <aosp_avb_dir> <smali_dir> [avb_rsa4096_pem] [qemu_root]
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
COMMON_DIR="$(cd "${SCRIPT_DIR}/../common" && pwd)"

if [ "$#" -lt 6 ]; then
  echo "Usage: $0 <lingxi_imgs_dir> <lingxi_ext7z_dir> <l705f_extracted_dir> <out_dir> <aosp_avb_dir> <smali_dir> [avb_key] [qemu_root]" >&2
  exit 2
fi

IMGS_DIR="$1"
LX_EXT="$2"
L7_EXT="$3"
OUT_DIR="$4"
AOSP_AVB="$5"
SMALI_DIR="$6"
AVB_KEY="${7:-${AVB_KEY:-}}"
QEMU_ROOT="${8:-}"
AOSP_BTSERVICES_APEX="${9:-${AOSP_BTSERVICES_APEX:-}}"

mkdir -p "$OUT_DIR"

MKFS_VER="$( (mkfs.erofs -V 2>&1 || true) | grep -Eo 'mkfs\.erofs[^0-9]*[0-9]+\.[0-9]+(\.[0-9]+)?' | head -n1 || true )"
if [ -z "$MKFS_VER" ] || echo "$MKFS_VER" | grep -qE '1\.[0-7](\.|$)'; then
  echo "[ERROR] Detected '${MKFS_VER:-unknown}'. Patched erofs-utils >= 1.8.9 is required." >&2
  exit 1
fi
echo "[INFO] Using ${MKFS_VER} ($(command -v mkfs.erofs))"

SYS_SRC="${IMGS_DIR}/system.img"
SEXT_SRC="${IMGS_DIR}/system_ext.img"
PROD_SRC="${IMGS_DIR}/product.img"
MIEXT_SRC="${IMGS_DIR}/mi_ext.img"
for f in "$SYS_SRC" "$SEXT_SRC" "$PROD_SRC" "$MIEXT_SRC"; do
  if [ ! -f "$f" ]; then
    echo "[ERROR] Required lingxi source image missing: $f" >&2
    exit 1
  fi
done
if [ -z "$AOSP_BTSERVICES_APEX" ] || [ ! -f "$AOSP_BTSERVICES_APEX" ]; then
  echo "[ERROR] Pure AOSP Fluoride ARM32 com.android.btservices.apex required (pass as arg 9 or AOSP_BTSERVICES_APEX env)." >&2
  exit 1
fi

WORK_DIR="$(mktemp -d "${TMPDIR:-/tmp}/lingxi_dsu_work.XXXXXX")"
trap 'rm -rf "$WORK_DIR"' EXIT

SHIMS_OUT="${WORK_DIR}/shims"
CPC_OUT="${WORK_DIR}/cpc"
FRAMEWORK_OUT="${WORK_DIR}/framework"
UPDATER_OUT="${WORK_DIR}/updater"
SELINUX_OUT="${WORK_DIR}/selinux"
mkdir -p "$SHIMS_OUT" "$CPC_OUT" "$FRAMEWORK_OUT" "$UPDATER_OUT" "$SELINUX_OUT"

echo "=== [1/7] Building ARM32 LLNDK (LIBBINDER_NDK36 + sched_setattr) & VINTF (libvintfxml.so) shims ==="
bash "${SCRIPT_DIR}/shims/build_shims.sh" "${LX_EXT}/system/system/lib" "$SHIMS_OUT"

echo "=== [2/7] Patching system/framework/services.jar (skip SDK-36 vendor/odm APEXes in scanApexPackages) ==="
python3 "${SCRIPT_DIR}/framework/patch_services_jar.py" \
  --in-jar "${LX_EXT}/system/system/framework/services.jar" \
  --out-jar "${FRAMEWORK_OUT}/services.jar" \
  --baksmali-jar "${SMALI_DIR}/baksmali.jar" \
  --smali-jar "${SMALI_DIR}/smali.jar"

if [ "${LINGXI_CPC_MAC_FALLBACK:-0}" = 1 ]; then
  python3 "${SCRIPT_DIR}/framework/patch_cpc_mac.py" \
    "${LX_EXT}/system/system/framework/cpc-extension.jar" \
    "${FRAMEWORK_OUT}/cpc-extension.jar" "$SMALI_DIR"
else
  rm -f "${FRAMEWORK_OUT}/cpc-extension.jar"
fi

echo "=== [3/7] Building open-source MiwearCPCBridge DEX & patching miwear-services.jar ==="
bash "${SCRIPT_DIR}/cpc_bridge/build_cpc_bridge.sh" "$CPC_OUT"
python3 "${SCRIPT_DIR}/cpc_bridge/patch_miwear_services.py" \
  --in-jar "${LX_EXT}/system_ext/framework/miwear-services.jar" \
  --cpc-dex "${CPC_OUT}/cpc_bridge.dex" \
  --out-jar "${CPC_OUT}/miwear-services.jar" \
  --baksmali-jar "${SMALI_DIR}/baksmali.jar" \
  --smali-jar "${SMALI_DIR}/smali.jar"

echo "=== [4/7] Building safe read-only MiWearUpdater.apk stub ==="
bash "${SCRIPT_DIR}/updater_stub/build_updater_stub.sh" \
  "${UPDATER_OUT}/MiWearUpdater.apk" \
  "${UPDATER_OUT}/work"

echo "=== [5/7] Synthesizing & live-verifying SELinux 202404 -> 202504 bridge ==="
SELINUX_ARGS=(
  --lingxi-root "$LX_EXT"
  --l705f-root "$L7_EXT"
  --out-dir "$SELINUX_OUT"
)
if [ -n "$QEMU_ROOT" ] && [ -d "$QEMU_ROOT" ]; then
  SELINUX_ARGS+=(--qemu-root "$QEMU_ROOT")
fi
python3 "${SCRIPT_DIR}/selinux/patch_lingxi_selinux.py" "${SELINUX_ARGS[@]}"

MIEXT_PROP="${LX_EXT}/mi_ext/etc/build.prop"
RESOLVED_CFG="${WORK_DIR}/preadapt_config.resolved.json"
python3 - "${SCRIPT_DIR}/preadapt_config.json" "$RESOLVED_CFG" "$SCRIPT_DIR" \
  "$SHIMS_OUT" "$CPC_OUT" "$FRAMEWORK_OUT" "$UPDATER_OUT" "$SELINUX_OUT" \
  "$MIEXT_SRC" "$PROD_SRC" "$MIEXT_PROP" "$AOSP_BTSERVICES_APEX" <<'PY'
import json, os, sys
(
    src_cfg, dst_cfg, script_dir,
    shims_dir, cpc_dir, fw_dir, upd_dir, sel_dir,
    miext_img, prod_img, miext_prop, aosp_bt_apex,
) = sys.argv[1:13]
cfg = json.load(open(src_cfg, "r", encoding="utf-8"))
repls = {
    "@BUILD_SHIMS_DIR@": os.path.abspath(shims_dir),
    "@BUILD_CPC_DIR@": os.path.abspath(cpc_dir),
    "@BUILD_FRAMEWORK_DIR@": os.path.abspath(fw_dir),
    "@BUILD_UPDATER_DIR@": os.path.abspath(upd_dir),
    "@BUILD_SELINUX_DIR@": os.path.abspath(sel_dir),
    "@MI_EXT_IMG@": os.path.abspath(miext_img),
    "@PRODUCT_IMG@": os.path.abspath(prod_img),
    "@MI_EXT_BUILD_PROP@": os.path.abspath(miext_prop),
    "@AOSP_BTSERVICES_APEX@": os.path.abspath(aosp_bt_apex),
}

def resolve_path(p: str) -> str:
    for k, v in repls.items():
        p = p.replace(k, v)
    if not os.path.isabs(p):
        p = os.path.abspath(os.path.join(script_dir, p))
    if not os.path.isfile(p):
        raise SystemExit(f"[ERROR] Resolved path not found: {p}")
    return p

if os.path.isfile(os.path.join(fw_dir, "cpc-extension.jar")):
    system = cfg["partitions"]["system"]
    system["add_files"].append(dict(path="system/framework/cpc-extension.jar",
        source="@BUILD_FRAMEWORK_DIR@/cpc-extension.jar", mode="0644", uid=0, gid=0,
        selinux="u:object_r:system_file:s0"))
    system["delete_paths"].extend("system/framework/oat/arm/cpc-extension." + ext
                                  for ext in ("odex", "vdex", "art"))

for part in cfg["partitions"].values():
    for f in part.get("add_files", []):
        f["source"] = resolve_path(f["source"])
    for m in part.get("merge_ext4", []):
        m["source_image"] = resolve_path(m["source_image"])

with open(dst_cfg, "w", encoding="utf-8") as fp:
    json.dump(cfg, fp, indent=2)
PY

echo "=== [6/7] Building 3 EROFS (lz4hc,9) partitions (flattening mi_ext & pangu losslessly) ==="
python3 "${COMMON_DIR}/ext4_to_erofs_preadapt.py" --config "$RESOLVED_CFG" --partition system     --src "$SYS_SRC"  --out "${OUT_DIR}/system.img"
python3 "${COMMON_DIR}/ext4_to_erofs_preadapt.py" --config "$RESOLVED_CFG" --partition system_ext --src "$SEXT_SRC" --out "${OUT_DIR}/system_ext.img"
python3 "${COMMON_DIR}/ext4_to_erofs_preadapt.py" --config "$RESOLVED_CFG" --partition product    --src "$PROD_SRC" --out "${OUT_DIR}/product.img"

echo "=== [7/7] Appending & verifying AVB SHA-256 + RSA-4096 footers + dual fsck.erofs ==="
for part in system system_ext product; do
  if [ -n "$AVB_KEY" ]; then
    bash "${COMMON_DIR}/add_avb_hashtree_footer.sh" "${OUT_DIR}/${part}.img" "${part}" "$AOSP_AVB" "$AVB_KEY"
  else
    bash "${COMMON_DIR}/add_avb_hashtree_footer.sh" "${OUT_DIR}/${part}.img" "${part}" "$AOSP_AVB"
  fi
  fsck.erofs --extract "${OUT_DIR}/${part}.img" >/dev/null
  if [ -x /usr/bin/fsck.erofs ] && [ "$(command -v fsck.erofs)" != "/usr/bin/fsck.erofs" ]; then
    /usr/bin/fsck.erofs --extract "${OUT_DIR}/${part}.img" >/dev/null
  fi
  echo "[PASS] Dual fsck.erofs verified ${part}.img"
done

cp -f "${COMMON_DIR}/dsu_install_on_watch.sh" "${OUT_DIR}/"
cp -f "${COMMON_DIR}/dsu_stage2_loopback.sh" "${OUT_DIR}/"
cp -f "${SCRIPT_DIR}/install.sh" "${SCRIPT_DIR}/grab_boot_logs.sh" "${SCRIPT_DIR}/skip_setup_wizard.sh" "${SCRIPT_DIR}/wipe_dsu.sh" "${OUT_DIR}/"
chmod +x "${OUT_DIR}/dsu_install_on_watch.sh" "${OUT_DIR}/dsu_stage2_loopback.sh" \
         "${OUT_DIR}/install.sh" "${OUT_DIR}/grab_boot_logs.sh" "${OUT_DIR}/skip_setup_wizard.sh" "${OUT_DIR}/wipe_dsu.sh"

(
  cd "$OUT_DIR"
  sha256sum system.img system_ext.img product.img > SHA256SUMS.txt
  cat > MANIFEST.env <<EOF
DONOR=xiaomi-watch-6-cn-lingxi-os4.0.53.5.vqfacnxm
TARGET=sm-l705f-l705fxxs3bzf4
VERSION=lingxi-hyperos4-dsu-v0.1.6
MODE=PURE_3_PARTITION_EROFS_DSU_ONE_SHOT
STATUS=LINGXI_WATCH6_ESIM_PAIRING_AND_VELA_V5_BIND_READY
FORMAT=erofs-lz4hc-9+avb-hashtree-sha256-rsa4096
SYSTEM_BYTES=$(stat -c%s system.img)
SYSTEM_EXT_BYTES=$(stat -c%s system_ext.img)
PRODUCT_BYTES=$(stat -c%s product.img)
EOF
)

echo "=== DSU Bundle Build Complete ==="
ls -lh "${OUT_DIR}/system.img" "${OUT_DIR}/system_ext.img" "${OUT_DIR}/product.img" "${OUT_DIR}/SHA256SUMS.txt" "${OUT_DIR}/MANIFEST.env"
cat "${OUT_DIR}/SHA256SUMS.txt"
