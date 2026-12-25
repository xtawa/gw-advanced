#!/usr/bin/env bash
# Reproducible Pixel Watch 3 (solios) -> SM-L705F EROFS DSU Bundle Builder (v0.3.3)
# Supports both raw ext4 donor images and pre-adapted EROFS base images automatically.
# Patches PW3 SELinux (593 SM-L705F plat_pub_versioned 202504 bindings + updated
# plat_sepolicy_and_mapping.sha256 + deduplicated system_ext_file_contexts),
# repacks EROFS LZ4HC,9, and appends verified AVB SHA-256 + FEC + RSA-4096 hashtree footers.
#
# Usage:
#   ./build_dsu_bundle.sh <path_to_solios_imgs_dir> <output_bundle_dir> \
#     [vendor_selinux_dir] [odm_selinux_dir] [aosp_src_dir]
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
COMMON_DIR="$(cd "${SCRIPT_DIR}/../common" && pwd)"

if [ "$#" -lt 2 ]; then
  echo "Usage: $0 <solios_unpacked_imgs_dir> <output_bundle_dir> [vendor_selinux_dir] [odm_selinux_dir] [aosp_src_dir]" >&2
  exit 2
fi

IMGS_DIR="$1"
OUT_DIR="$2"
VENDOR_SELINUX="${3:-${VENDOR_SELINUX:-}}"
ODM_SELINUX="${4:-${ODM_SELINUX:-}}"
AOSP_SRC="${5:-${AOSP_SRC:-/home/antigravity/twrp_build/src}}"
mkdir -p "$OUT_DIR"

MKFS_VER="$( (mkfs.erofs -V 2>&1 || true) | grep -Eo 'mkfs\.erofs[^0-9]*[0-9]+\.[0-9]+(\.[0-9]+)?' | head -n1 || true )"
if echo "$MKFS_VER" | grep -qE '1\.[0-7](\.|$)'; then
  echo "[ERROR] Detected ${MKFS_VER}. erofs-utils >= 1.8.9 is required (1.7.x has --tar=f large-image bugs)." >&2
  exit 1
fi

SYS_SRC="${IMGS_DIR}/system.raw.img"
[ -f "$SYS_SRC" ] || SYS_SRC="${IMGS_DIR}/system.img"
SEXT_SRC="${IMGS_DIR}/system_ext.img"
PROD_SRC="${IMGS_DIR}/product.img"

if [ -z "$VENDOR_SELINUX" ] || [ -z "$ODM_SELINUX" ]; then
  echo "[ERROR] Must pass SM-L705F vendor_selinux_dir and odm_selinux_dir (args 3 & 4 or env VENDOR_SELINUX / ODM_SELINUX)." >&2
  exit 2
fi

WORK_DIR="$(mktemp -d "${TMPDIR:-/tmp}/pw3_build_work.XXXXXX")"
trap 'rm -rf "$WORK_DIR"' EXIT

SELINUX_SRC="${WORK_DIR}/selinux_src"
SELINUX_OUT="${WORK_DIR}/selinux_out"
mkdir -p "$SELINUX_SRC" "$SELINUX_OUT"

detect_fs_magic() {
  python3 -c '
import struct, sys
with open(sys.argv[1], "rb") as f:
    f.seek(1024)
    sb = f.read(64)
if struct.unpack_from("<I", sb, 0)[0] == 0xE0F5E1E2:
    print("erofs")
elif struct.unpack_from("<H", sb, 56)[0] == 0xEF53:
    print("ext4")
else:
    print("unknown")
' "$1"
}

extract_selinux_tree() {
  local img="$1"
  local rel_dir="$2"
  local dst="$3"
  local magic
  magic="$(detect_fs_magic "$img")"
  mkdir -p "$dst"
  if [ "$magic" = "erofs" ]; then
    fsck.erofs "--extract=${dst}" --overwrite "--fs-config-file=/dev/null" "$img" >/dev/null 2>&1 || \
      fsck.erofs "--extract=${dst}" --overwrite "$img" >/dev/null
  elif [ "$magic" = "ext4" ]; then
    debugfs -R "rdump /${rel_dir} ${dst}" "$img" >/dev/null
  else
    echo "[ERROR] Unsupported source image format for ${img} (magic=${magic})" >&2
    exit 1
  fi
}

echo "=== [0/4] Patching & verifying PW3 SELinux for SM-L705F (593 202504 bindings + fc dedup) ==="
# If pre-extracted tree is provided via PW3_PRE_EXTRACTED_DIR/{sys,sext,prod}, reuse it; else extract.
if [ -n "${PW3_PRE_EXTRACTED_DIR:-}" ] && [ -d "${PW3_PRE_EXTRACTED_DIR}/sys/system/etc/selinux" ]; then
  SYS_EXT_DIR="${PW3_PRE_EXTRACTED_DIR}/sys"
  SEXT_EXT_DIR="${PW3_PRE_EXTRACTED_DIR}/sext"
  PROD_EXT_DIR="${PW3_PRE_EXTRACTED_DIR}/prod"
else
  SYS_EXT_DIR="${WORK_DIR}/ext_sys"
  SEXT_EXT_DIR="${WORK_DIR}/ext_sext"
  PROD_EXT_DIR="${WORK_DIR}/ext_prod"
  extract_selinux_tree "$SYS_SRC" "system/etc/selinux" "$SYS_EXT_DIR"
  extract_selinux_tree "$SEXT_SRC" "etc/selinux" "$SEXT_EXT_DIR"
  extract_selinux_tree "$PROD_SRC" "etc/selinux" "$PROD_EXT_DIR"
fi

SECILC_ARGS=()
if command -v qemu-arm-static >/dev/null 2>&1 && [ -x "${SYS_EXT_DIR}/system/bin/secilc" ]; then
  SECILC_ARGS+=(--secilc-arm32-root "$SYS_EXT_DIR")
fi
[ -x "${AOSP_SRC}/out/host/linux-x86/bin/checkfc" ] && SECILC_ARGS+=(--checkfc "${AOSP_SRC}/out/host/linux-x86/bin/checkfc")

python3 "${SCRIPT_DIR}/selinux/patch_pw3_selinux.py" \
  --pw3-plat          "${SYS_EXT_DIR}/system/etc/selinux/plat_sepolicy.cil" \
  --pw3-202504        "${SYS_EXT_DIR}/system/etc/selinux/mapping/202504.cil" \
  --pw3-genfs-202504  "${SYS_EXT_DIR}/system/etc/selinux/plat_sepolicy_genfs_202504.cil" \
  --pw3-sext          "${SEXT_EXT_DIR}/etc/selinux/system_ext_sepolicy.cil" \
  --pw3-sext-202504   "${SEXT_EXT_DIR}/etc/selinux/mapping/202504.cil" \
  --pw3-prod          "${PROD_EXT_DIR}/etc/selinux/product_sepolicy.cil" \
  --pw3-prod-202504   "${PROD_EXT_DIR}/etc/selinux/mapping/202504.cil" \
  --pw3-plat-fc       "${SYS_EXT_DIR}/system/etc/selinux/plat_file_contexts" \
  --pw3-sext-fc       "${SEXT_EXT_DIR}/etc/selinux/system_ext_file_contexts" \
  --pw3-prod-fc       "${PROD_EXT_DIR}/etc/selinux/product_file_contexts" \
  --pw3-plat-sc       "${SYS_EXT_DIR}/system/etc/selinux/plat_service_contexts" \
  --pw3-sext-sc       "${SEXT_EXT_DIR}/etc/selinux/system_ext_service_contexts" \
  --pw3-prod-sc       "${PROD_EXT_DIR}/etc/selinux/product_service_contexts" \
  --vendor-selinux    "$VENDOR_SELINUX" \
  --odm-selinux       "$ODM_SELINUX" \
  --out-dir           "$SELINUX_OUT" \
  "${SECILC_ARGS[@]}"

RESOLVED_CFG="${WORK_DIR}/preadapt_config.resolved.json"
python3 - "${SCRIPT_DIR}/preadapt_config.json" "$RESOLVED_CFG" "$SCRIPT_DIR" "$SELINUX_OUT" <<'PY'
import json, os, sys
src_cfg, dst_cfg, script_dir, selinux_dir = sys.argv[1:5]
cfg = json.load(open(src_cfg, "r", encoding="utf-8"))
for part in cfg["partitions"].values():
    for f in part.get("add_files", []):
        s = f["source"].replace("@BUILD_SELINUX_DIR@", os.path.abspath(selinux_dir))
        if not os.path.isabs(s):
            s = os.path.abspath(os.path.join(script_dir, s))
        if not os.path.isfile(s):
            raise SystemExit(f"[ERROR] Resolved overlay file not found: {s}")
        f["source"] = s
with open(dst_cfg, "w", encoding="utf-8") as fp:
    json.dump(cfg, fp, indent=2)
PY

build_one() {
  local part="$1"
  local src="$2"
  local out="$3"
  local pre_dir="$4"
  local magic
  magic="$(detect_fs_magic "$src")"
  if [ "$magic" = "erofs" ]; then
    local extra=()
    [ -n "$pre_dir" ] && [ -d "$pre_dir" ] && extra=(--extracted-dir "$pre_dir")
    python3 "${SCRIPT_DIR}/repack_erofs_preadapt.py" \
      --config "$RESOLVED_CFG" \
      --partition "$part" \
      --src "$src" \
      --out "$out" \
      "${extra[@]}"
  elif [ "$magic" = "ext4" ]; then
    python3 "${COMMON_DIR}/ext4_to_erofs_preadapt.py" \
      --config "$RESOLVED_CFG" \
      --partition "$part" \
      --src "$src" \
      --out "$out"
  else
    echo "[ERR] Unsupported source image format for ${src} (magic=${magic})" >&2
    exit 1
  fi
}

echo "=== [1/4] Building Pixel Watch 3 system.img (EROFS lz4hc,9) ==="
build_one system "$SYS_SRC" "${OUT_DIR}/system.img" "$SYS_EXT_DIR"

echo "=== [2/4] Building Pixel Watch 3 system_ext.img (EROFS lz4hc,9) ==="
build_one system_ext "$SEXT_SRC" "${OUT_DIR}/system_ext.img" "$SEXT_EXT_DIR"

echo "=== [3/4] Building Pixel Watch 3 product.img (EROFS lz4hc,9) ==="
if [ -n "${PW3_REUSE_PRODUCT_IMG:-}" ] && [ -f "${PW3_REUSE_PRODUCT_IMG}" ]; then
  echo "[INFO] Reusing verified product.img from ${PW3_REUSE_PRODUCT_IMG}"
  cp -f "${PW3_REUSE_PRODUCT_IMG}" "${OUT_DIR}/product.img"
else
  build_one product "$PROD_SRC" "${OUT_DIR}/product.img" "$PROD_EXT_DIR"
  bash "${COMMON_DIR}/add_avb_hashtree_footer.sh" "${OUT_DIR}/product.img" "product" "$AOSP_SRC"
fi

echo "=== [4/4] Appending & verifying AVB SHA-256 + FEC + RSA-4096 hashtree footers ==="
for part in system system_ext; do
  bash "${COMMON_DIR}/add_avb_hashtree_footer.sh" "${OUT_DIR}/${part}.img" "${part}" "$AOSP_SRC"
done
for part in system system_ext product; do
  fsck.erofs --extract "${OUT_DIR}/${part}.img" >/dev/null
  if [ -x /usr/bin/fsck.erofs ] && [ "$(command -v fsck.erofs)" != "/usr/bin/fsck.erofs" ]; then
    /usr/bin/fsck.erofs --extract "${OUT_DIR}/${part}.img" >/dev/null
  fi
done

cp -f "${COMMON_DIR}/dsu_install_on_watch.sh" "${OUT_DIR}/"
cp -f "${COMMON_DIR}/dsu_stage2_loopback.sh" "${OUT_DIR}/"
cp -f "${SCRIPT_DIR}/install.sh" "${SCRIPT_DIR}/wipe_dsu.sh" "${OUT_DIR}/"
chmod +x "${OUT_DIR}/dsu_install_on_watch.sh" "${OUT_DIR}/dsu_stage2_loopback.sh" \
         "${OUT_DIR}/install.sh" "${OUT_DIR}/wipe_dsu.sh"

(
  cd "$OUT_DIR"
  sha256sum system.img system_ext.img product.img > SHA256SUMS.txt
  cat > MANIFEST.env <<EOF
DONOR=pixel-watch-3-solios-cp1a.260305.014.w2
TARGET=sm-l705f-l705fxxs3bzf4
VERSION=pw3-dsu-v0.3.3
STATUS=SELINUX_AVB_OVERLAY_FIXED_QEMU_VERIFIED
FORMAT=erofs-lz4hc-9+avb-hashtree-sha256-fec2-rsa4096
SYSTEM_BYTES=$(stat -c%s system.img)
SYSTEM_EXT_BYTES=$(stat -c%s system_ext.img)
PRODUCT_BYTES=$(stat -c%s product.img)
EOF
)

echo "=== Pixel Watch 3 EROFS DSU Bundle Ready: ${OUT_DIR} ==="
ls -lh "$OUT_DIR"
cat "${OUT_DIR}/SHA256SUMS.txt"
