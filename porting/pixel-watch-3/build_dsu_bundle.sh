#!/usr/bin/env bash
# Reproducible Pixel Watch 3 (solios) -> SM-L705F EROFS DSU Bundle Builder
# Supports both raw ext4 donor images and pre-adapted EROFS base images automatically.
# Usage:
#   ./build_dsu_bundle.sh <path_to_solios_imgs_dir> <output_bundle_dir>
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
COMMON_DIR="$(cd "${SCRIPT_DIR}/../common" && pwd)"

if [ "$#" -lt 2 ]; then
  echo "Usage: $0 <solios_unpacked_imgs_dir> <output_bundle_dir>" >&2
  exit 2
fi

IMGS_DIR="$1"
OUT_DIR="$2"
mkdir -p "$OUT_DIR"

MKFS_VER="$( (mkfs.erofs -V 2>&1 || true) | grep -Eo 'mkfs\.erofs[^0-9]*[0-9]+\.[0-9]+(\.[0-9]+)?' | head -n1 || true )"
if echo "$MKFS_VER" | grep -qE '1\.[0-7](\.|$)'; then
  echo "[WARN] Detected ${MKFS_VER}. erofs-utils >= 1.8.9 is recommended for reproducible builds." >&2
fi

build_one() {
  local part="$1"
  local src="$2"
  local out="$3"
  local magic
  magic="$(python3 -c '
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
' "$src")"
  if [ "$magic" = "erofs" ]; then
    python3 "${SCRIPT_DIR}/repack_erofs_preadapt.py" \
      --config "${SCRIPT_DIR}/preadapt_config.json" \
      --partition "$part" \
      --src "$src" \
      --out "$out"
  elif [ "$magic" = "ext4" ]; then
    python3 "${COMMON_DIR}/ext4_to_erofs_preadapt.py" \
      --config "${SCRIPT_DIR}/preadapt_config.json" \
      --partition "$part" \
      --src "$src" \
      --out "$out"
  else
    echo "[ERR] Unsupported source image format for ${src} (magic=${magic})" >&2
    exit 1
  fi
}

SYS_SRC="${IMGS_DIR}/system.raw.img"
[ -f "$SYS_SRC" ] || SYS_SRC="${IMGS_DIR}/system.img"

echo "=== [1/3] Building Pixel Watch 3 system.img (EROFS lz4hc,9) ==="
build_one system "$SYS_SRC" "${OUT_DIR}/system.img"

echo "=== [2/3] Building Pixel Watch 3 system_ext.img (EROFS lz4hc,9) ==="
build_one system_ext "${IMGS_DIR}/system_ext.img" "${OUT_DIR}/system_ext.img"

echo "=== [3/3] Building Pixel Watch 3 product.img (EROFS lz4hc,9) ==="
build_one product "${IMGS_DIR}/product.img" "${OUT_DIR}/product.img"

echo "=== [4/4] Appending & verifying AVB SHA-256 + FEC + RSA-4096 hashtree footers ==="
for part in system system_ext product; do
  bash "${COMMON_DIR}/add_avb_hashtree_footer.sh" "${OUT_DIR}/${part}.img" "${part}"
  fsck.erofs "${OUT_DIR}/${part}.img" >/dev/null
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
VERSION=pw3-dsu-v0.3.1
STATUS=AVB_FIXED_OFFLINE_PRE_ADAPTED_AND_VERIFIED_PENDING_FIRST_WATCH_BOOT
FORMAT=erofs-lz4hc-9+avb-hashtree-sha256-fec2-rsa4096
SYSTEM_BYTES=$(stat -c%s system.img)
SYSTEM_EXT_BYTES=$(stat -c%s system_ext.img)
PRODUCT_BYTES=$(stat -c%s product.img)
EOF
)

echo "=== Pixel Watch 3 EROFS DSU Bundle Ready: ${OUT_DIR} ==="
ls -lh "$OUT_DIR"
cat "${OUT_DIR}/SHA256SUMS.txt"
