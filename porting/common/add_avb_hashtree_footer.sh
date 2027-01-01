#!/usr/bin/env bash
# Append & verify standard Android Verified Boot (AVB) SHA-256 + FEC + RSA-4096
# hashtree footers on DSU dynamic partition images (system, system_ext, product).
#
# Why this is mandatory on Galaxy Watch Ultra (SM-L705F / Android 16):
#   Stock SM-L705F boots with androidboot.veritymode=enforcing and fstab.s5e5535
#   marks /system, /system_ext, and /product with `avb`. When booting a DSU,
#   first_stage_init runs TransformFstabForDsu() (setting avb_keys=/avb on each
#   DSU partition) and loads the standalone AVB footer at the end of each *_gsi
#   image. If the footer is absent, first_stage_init falls back to stock
#   vbmeta_system's 4.33 GiB Samsung hashtree -> dm-verity -E2BIG -> kernel panic!
#   With a self-consistent SHA-256 + FEC (2 roots) + RSA-4096 hashtree footer
#   on an unlocked device (androidboot.vbmeta.device_state=unlocked), stock
#   first_stage_init builds the exact dm-verity table for each DSU partition
#   with ZERO vbmeta/boot modification required.
#
# Usage:
#   add_avb_hashtree_footer.sh <image_path> <partition_name> [aosp_src] [rsa4096_key_pem]
set -euo pipefail

if [ "$#" -lt 2 ]; then
  echo "Usage: $0 <image_path> <partition_name> [aosp_src] [rsa4096_key_pem]" >&2
  exit 2
fi

IMG="$1"
PART="$2"
AOSP_SRC="${3:-/home/antigravity/twrp_build/src}"
KEY_PEM="${4:-}"

if [ ! -f "$IMG" ]; then
  echo "[ERROR] Image not found: $IMG" >&2
  exit 1
fi

case "$PART" in
  system|system_ext|product|odm|vendor) ;;
  *)
    echo "[ERROR] Unexpected AVB partition name: $PART" >&2
    exit 2
    ;;
esac

# Prefer AOSP host avbtool + fec binaries (avoid Soong's PATH-blocking out/.path wrapper)
HOST_BIN="${AOSP_SRC}/out/host/linux-x86/bin"
if [ -d "$HOST_BIN" ]; then
  export PATH="${HOST_BIN}:${PATH}"
fi

AVBTOOL=""
if [ -x "${HOST_BIN}/avbtool" ]; then
  AVBTOOL="${HOST_BIN}/avbtool"
elif command -v avbtool >/dev/null 2>&1; then
  AVBTOOL="$(command -v avbtool)"
elif [ -f "${AOSP_SRC}/external/avb/avbtool.py" ]; then
  AVBTOOL="python3 ${AOSP_SRC}/external/avb/avbtool.py"
else
  echo "[ERROR] avbtool not found (checked ${HOST_BIN}/avbtool and PATH)" >&2
  exit 1
fi

TMP_KEY=""
cleanup() {
  if [ -n "$TMP_KEY" ] && [ -f "$TMP_KEY" ]; then
    rm -f "$TMP_KEY"
  fi
}
trap cleanup EXIT

if [ -z "$KEY_PEM" ]; then
  if [ -f "${AOSP_SRC}/external/avb/test/data/testkey_rsa4096.pem" ]; then
    KEY_PEM="${AOSP_SRC}/external/avb/test/data/testkey_rsa4096.pem"
  else
    TMP_KEY="$(mktemp /tmp/avb_ephemeral_rsa4096.XXXXXX.pem)"
    openssl genrsa -out "$TMP_KEY" 4096 2>/dev/null
    KEY_PEM="$TMP_KEY"
  fi
fi

FEC_ARGS=(--fec_num_roots 2)
if ! command -v fec >/dev/null 2>&1; then
  echo "[WARN] 'fec' binary not found in PATH; falling back to --do_not_generate_fec" >&2
  FEC_ARGS=(--do_not_generate_fec)
fi

# Strip any stale footer if re-running idempotently, then measure raw image size
$AVBTOOL erase_footer --image "$IMG" 2>/dev/null || true

RAW_SZ="$(stat -c%s "$IMG")"
if [ "$RAW_SZ" -le 0 ] || [ $((RAW_SZ % 4096)) -ne 0 ]; then
  echo "[ERROR] ${IMG} raw size (${RAW_SZ}) is not a positive multiple of 4096 bytes!" >&2
  exit 1
fi

$AVBTOOL add_hashtree_footer \
  --image "$IMG" \
  --partition_name "$PART" \
  --hash_algorithm sha256 \
  --algorithm SHA256_RSA4096 \
  --key "$KEY_PEM" \
  "${FEC_ARGS[@]}" \
  --rollback_index 0 \
  --flags 0

NEW_SZ="$(stat -c%s "$IMG")"
if [ "$NEW_SZ" -le "$RAW_SZ" ] || [ $((NEW_SZ % 4096)) -ne 0 ]; then
  echo "[ERROR] ${IMG} AVB-padded size (${NEW_SZ}) is invalid or misaligned!" >&2
  exit 1
fi

# Verify footer magic ('AVBf') at exact offset (size - 64)
MAGIC="$(python3 -c '
import sys
with open(sys.argv[1], "rb") as f:
    f.seek(-64, 2)
    print(f.read(4).decode("latin1"))
' "$IMG")"
if [ "$MAGIC" != "AVBf" ]; then
  echo "[ERROR] Missing AVBf footer magic at end of ${IMG} (got: ${MAGIC})" >&2
  exit 1
fi

# Full cryptographic verification of RSA-4096 vbmeta + SHA-256 hashtree
# Note: avbtool verify_image resolves <dir>/<partition_name>.img, so verify in a temp symlink dir if basename differs.
IMG_BASE="$(basename "$IMG")"
if [ "$IMG_BASE" = "${PART}.img" ]; then
  $AVBTOOL verify_image --image "$IMG" --key "$KEY_PEM"
else
  VDIR="$(mktemp -d /tmp/avb_verify.XXXXXX)"
  ln -s "$(realpath "$IMG")" "${VDIR}/${PART}.img"
  $AVBTOOL verify_image --image "${VDIR}/${PART}.img" --key "$KEY_PEM"
  rm -rf "$VDIR"
fi

echo "[PASS] AVB hashtree footer verified on ${IMG} (part=${PART}, raw=${RAW_SZ} -> avb=${NEW_SZ} B)"
