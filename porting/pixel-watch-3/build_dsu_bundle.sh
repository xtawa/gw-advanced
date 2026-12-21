#!/usr/bin/env bash
# Reproducible Pixel Watch 3 (solios) -> SM-L705F EROFS DSU Bundle Builder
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

SYS_SRC="${IMGS_DIR}/system.raw.img"
[ -f "$SYS_SRC" ] || SYS_SRC="${IMGS_DIR}/system.img"

echo "=== [1/3] Building Pixel Watch 3 system.img (EROFS lz4hc,9) ==="
python3 "${COMMON_DIR}/ext4_to_erofs_preadapt.py" \
  --config "${SCRIPT_DIR}/preadapt_config.json" \
  --partition system \
  --src "$SYS_SRC" \
  --out "${OUT_DIR}/system.img"

echo "=== [2/3] Building Pixel Watch 3 system_ext.img (EROFS lz4hc,9) ==="
python3 "${COMMON_DIR}/ext4_to_erofs_preadapt.py" \
  --config "${SCRIPT_DIR}/preadapt_config.json" \
  --partition system_ext \
  --src "${IMGS_DIR}/system_ext.img" \
  --out "${OUT_DIR}/system_ext.img"

echo "=== [3/3] Building Pixel Watch 3 product.img (EROFS lz4hc,9) ==="
python3 "${COMMON_DIR}/ext4_to_erofs_preadapt.py" \
  --config "${SCRIPT_DIR}/preadapt_config.json" \
  --partition product \
  --src "${IMGS_DIR}/product.img" \
  --out "${OUT_DIR}/product.img"

cp -f "${COMMON_DIR}/dsu_install_on_watch.sh" "${OUT_DIR}/"
cp -f "${COMMON_DIR}/dsu_stage2_loopback.sh" "${OUT_DIR}/"
chmod +x "${OUT_DIR}/dsu_install_on_watch.sh" "${OUT_DIR}/dsu_stage2_loopback.sh"

(
  cd "$OUT_DIR"
  sha256sum system.img system_ext.img product.img > SHA256SUMS.txt
  cat > MANIFEST.env <<EOF
DONOR=pixel-watch-3-solios-cp1a.260305.014.w2
TARGET=sm-l705f-l705fxxs3bzf4
STATUS=OFFLINE_PRE_ADAPTED_UNVERIFIED_ON_HARDWARE
FORMAT=erofs-lz4hc-9
SYSTEM_BYTES=$(stat -c%s system.img)
SYSTEM_EXT_BYTES=$(stat -c%s system_ext.img)
PRODUCT_BYTES=$(stat -c%s product.img)
EOF
)

echo "=== Pixel Watch 3 EROFS DSU Bundle Ready: ${OUT_DIR} ==="
ls -lh "$OUT_DIR"
cat "${OUT_DIR}/SHA256SUMS.txt"
