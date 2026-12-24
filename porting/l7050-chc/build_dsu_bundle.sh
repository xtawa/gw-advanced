#!/usr/bin/env bash
# Reproducible China Galaxy Watch Ultra (SM-L7050 CHC) -> SM-L705F EROFS DSU Bundle Builder
# Usage:
#   ./build_dsu_bundle.sh <path_to_l7050_super_parts_dir> <output_bundle_dir>
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
COMMON_DIR="$(cd "${SCRIPT_DIR}/../common" && pwd)"

if [ "$#" -lt 2 ]; then
  echo "Usage: $0 <l7050_super_parts_dir> <output_bundle_dir>" >&2
  exit 2
fi

IMGS_DIR="$1"
OUT_DIR="$2"
mkdir -p "$OUT_DIR"

MKFS_VER="$( (mkfs.erofs -V 2>&1 || true) | grep -Eo 'mkfs\.erofs[^0-9]*[0-9]+\.[0-9]+(\.[0-9]+)?' | head -n1 || true )"
if echo "$MKFS_VER" | grep -qE '1\.[0-7](\.|$)'; then
  if [ "${ALLOW_OLD_EROFS:-0}" != "1" ]; then
    echo "[ERROR] Detected ${MKFS_VER}. erofs-utils < 1.8 corrupts >2 GiB images in --tar=f mode; put erofs-utils >= 1.8.9 first in PATH (or set ALLOW_OLD_EROFS=1 to override)." >&2
    exit 1
  fi
fi

echo "=== [1/3] Building SM-L7050 CHC system.img (EROFS lz4hc,9) ==="
python3 "${COMMON_DIR}/erofs_to_erofs_preadapt.py" \
  --config "${SCRIPT_DIR}/preadapt_config.json" \
  --partition system \
  --src "${IMGS_DIR}/system.img" \
  --out "${OUT_DIR}/system.img"

echo "=== [2/3] Building SM-L7050 CHC system_ext.img (EROFS lz4hc,9) ==="
python3 "${COMMON_DIR}/erofs_to_erofs_preadapt.py" \
  --config "${SCRIPT_DIR}/preadapt_config.json" \
  --partition system_ext \
  --src "${IMGS_DIR}/system_ext.img" \
  --out "${OUT_DIR}/system_ext.img"

echo "=== [3/3] Building SM-L7050 CHC product.img (EROFS lz4hc,9) ==="
python3 "${COMMON_DIR}/erofs_to_erofs_preadapt.py" \
  --config "${SCRIPT_DIR}/preadapt_config.json" \
  --partition product \
  --src "${IMGS_DIR}/product.img" \
  --out "${OUT_DIR}/product.img"

echo "=== [4/4] Appending & verifying AVB SHA-256 + FEC + RSA-4096 hashtree footers ==="
for part in system system_ext product; do
  bash "${COMMON_DIR}/add_avb_hashtree_footer.sh" "${OUT_DIR}/${part}.img" "${part}"
  fsck.erofs "${OUT_DIR}/${part}.img" >/dev/null
done

cp -f "${COMMON_DIR}/dsu_install_on_watch.sh" "${OUT_DIR}/"
cp -f "${COMMON_DIR}/dsu_stage2_loopback.sh" "${OUT_DIR}/"
chmod +x "${OUT_DIR}/dsu_install_on_watch.sh" "${OUT_DIR}/dsu_stage2_loopback.sh"

(
  cd "$OUT_DIR"
  sha256sum system.img system_ext.img product.img > SHA256SUMS.txt
  cat > MANIFEST.env <<EOF
DONOR=sm-l7050-chc-l7050zcs3bzf4
TARGET=sm-l705f-l705fxxs3bzf4
STATUS=OFFLINE_PRE_ADAPTED_UNVERIFIED_ON_HARDWARE
FORMAT=erofs-lz4hc-9+avb-hashtree-sha256-fec2-rsa4096
SYSTEM_BYTES=$(stat -c%s system.img)
SYSTEM_EXT_BYTES=$(stat -c%s system_ext.img)
PRODUCT_BYTES=$(stat -c%s product.img)
EOF
)

echo "=== SM-L7050 CHC EROFS DSU Bundle Ready: ${OUT_DIR} ==="
ls -lh "$OUT_DIR"
cat "${OUT_DIR}/SHA256SUMS.txt"
