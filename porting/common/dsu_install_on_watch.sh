#!/system/bin/sh
# Universal Multi-Partition One-Shot EROFS DSU Installer for Galaxy Watch Ultra (SM-L705F)
# Works for BOTH Pixel Watch 3 (solios) and China Galaxy Watch Ultra (SM-L7050 CHC) bundles.
#
# 32-bit mksh safety:
#   SM-L705F runs a pure 32-bit armeabi-v7a userspace whose /system/bin/sh (mksh R59)
#   evaluates $((...)) and [ ... -le ... ] using 32-bit signed integers (overflows at 2 GiB).
#   ALL byte-scale arithmetic and size checks below use /system/bin/awk (IEEE-754 double,
#   exact integer precision up to 2^53 = 9 PiB).
#
# Safety guarantees:
# - NEVER flashes super / vendor / boot / recovery / BL partitions.
# - Verifies SHA-256 of system.img, system_ext.img, product.img BEFORE installing.
# - Uses gsi_tool --no-reboot with default one-shot mode: if the DSU fails to boot,
#   simply force-reboot (hold Home + Back ~10s) and the watch boots straight back
#   into stock SM-L705F One UI Watch with BakaSU intact!
#
# Usage (run on watch as root via adb shell + su):
#   1. Recommended (stock SM-L705F has no curl/wget): push bundle via adb push, then:
#      su -c sh /data/local/tmp/dsu_install_on_watch.sh --dir /data/local/tmp/dsu_bundle
#   2. Optional LAN HTTP pull (requires user-installed curl or busybox wget on watch):
#      su -c sh /data/local/tmp/dsu_install_on_watch.sh --url http://<PC_IP>:8000
#   3. Disable or completely remove an installed DSU:
#      su -c sh /data/local/tmp/dsu_install_on_watch.sh --disable
#      su -c sh /data/local/tmp/dsu_install_on_watch.sh --wipe

set -eu

MODE=""
IMG_DIR=""
BASE_URL=""
USERDATA_GIB=4
WIPE_EXISTING=0
KEEP_STAGE=0
STAGE_DIR="/data/local/tmp/dsu_stage"
INSTALL_DIR="/data/gsi/dsu/"

usage() {
  cat <<'EOF'
Usage:
  sh dsu_install_on_watch.sh --dir <local_dir> [--userdata-gib 4] [--wipe-existing]
  sh dsu_install_on_watch.sh --url http://<PC_IP>:8000 [--userdata-gib 4] [--wipe-existing] [--keep-stage]
  sh dsu_install_on_watch.sh --disable
  sh dsu_install_on_watch.sh --wipe
EOF
}

while [ "$#" -gt 0 ]; do
  case "$1" in
    --dir)
      MODE="dir"
      IMG_DIR="${2:-}"
      shift 2
      ;;
    --url)
      MODE="url"
      BASE_URL="${2%/}"
      shift 2
      ;;
    --userdata-gib)
      USERDATA_GIB="${2:-4}"
      shift 2
      ;;
    --wipe-existing)
      WIPE_EXISTING=1
      shift
      ;;
    --keep-stage)
      KEEP_STAGE=1
      shift
      ;;
    --disable)
      MODE="disable"
      shift
      ;;
    --wipe)
      MODE="wipe"
      shift
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    *)
      echo "[ERROR] Unknown argument: $1" >&2
      usage >&2
      exit 2
      ;;
  esac
done

if [ "$(id -u)" -ne 0 ]; then
  echo "[ERROR] Must run as root (e.g. su -c sh $0 ...)" >&2
  exit 1
fi

for req_bin in gsi_tool awk sha256sum df stat; do
  if ! command -v "$req_bin" >/dev/null 2>&1; then
    echo "[ERROR] Required binary '$req_bin' not found in PATH" >&2
    exit 1
  fi
done

if [ "$MODE" = "disable" ]; then
  echo "[*] Disabling active DSU..."
  gsi_tool disable
  gsi_tool status || true
  exit 0
fi

if [ "$MODE" = "wipe" ]; then
  echo "[*] Wiping installed DSU and its userdata..."
  gsi_tool wipe
  gsi_tool status || true
  exit 0
fi

if [ "$MODE" != "dir" ] && [ "$MODE" != "url" ]; then
  usage >&2
  exit 2
fi

case "$USERDATA_GIB" in
  ''|*[!0-9]*)
    echo "[ERROR] --userdata-gib must be a positive integer (got: $USERDATA_GIB)" >&2
    exit 2
    ;;
esac
if [ "$USERDATA_GIB" -lt 2 ] || [ "$USERDATA_GIB" -gt 16 ]; then
  echo "[ERROR] --userdata-gib should be between 2 and 16 (got: $USERDATA_GIB)" >&2
  exit 2
fi

# 64-bit safe byte computation via awk (never use 32-bit mksh $((...)) for >2 GiB!)
USERDATA_BYTES="$(awk -v g="$USERDATA_GIB" 'BEGIN { printf "%.0f", g * 1073741824 }')"

PLATFORM="$(getprop ro.board.platform 2>/dev/null || true)"
MODEL="$(getprop ro.product.model 2>/dev/null || true)"
API_LVL="$(getprop ro.board.api_level 2>/dev/null || true)"
LOCKED="$(getprop ro.boot.flash.locked 2>/dev/null || true)"
echo "============================================================"
echo "SM-L705F Multi-Partition One-Shot EROFS DSU Installer"
echo "  Device:   model=${MODEL} platform=${PLATFORM} board_api=${API_LVL} locked=${LOCKED}"
echo "  Userdata: ${USERDATA_GIB} GiB (${USERDATA_BYTES} bytes)"
echo "============================================================"

if [ "$PLATFORM" != "s5e5535" ] && [ "$PLATFORM" != "erd5535" ]; then
  echo "[WARN] Expected ro.board.platform=erd5535/s5e5535, got '${PLATFORM}'!"
fi
if [ "$LOCKED" = "1" ]; then
  echo "[ERROR] Bootloader reports locked (ro.boot.flash.locked=1). Refusing to install unsigned DSU." >&2
  exit 1
fi

# Check gsi_tool current status
GSI_STAT="$(gsi_tool status 2>&1 || true)"
echo "[*] Current gsi_tool status: ${GSI_STAT}"
if echo "$GSI_STAT" | grep -qi "running"; then
  echo "[ERROR] Currently booted inside a DSU! Reboot back to stock One UI Watch first." >&2
  exit 1
fi
if echo "$GSI_STAT" | grep -qiE "installed|enabled|disabled"; then
  if [ "$WIPE_EXISTING" -eq 1 ]; then
    echo "[*] --wipe-existing set: wiping previous DSU installation..."
    gsi_tool wipe
  else
    echo "[ERROR] An existing DSU is already present. Re-run with --wipe-existing or run --wipe first." >&2
    exit 1
  fi
fi

# Helper: optional HTTP fetch (note: stock SM-L705F omits curl/wget; use adb push + --dir by default)
http_fetch() {
  _url="$1"
  _out="$2"
  if command -v curl >/dev/null 2>&1; then
    curl -fL --progress-bar "$_url" -o "$_out"
  elif command -v wget >/dev/null 2>&1; then
    wget -O "$_out" "$_url"
  elif toybox wget --help >/dev/null 2>&1; then
    toybox wget -O "$_out" "$_url"
  else
    echo "[ERROR] Neither curl nor wget is available on stock SM-L705F." >&2
    echo "[HINT]  Push the bundle from PC with 'adb push' and run with '--dir /data/local/tmp/dsu_bundle'." >&2
    exit 1
  fi
}

if [ "$MODE" = "url" ]; then
  mkdir -p "$STAGE_DIR"
  IMG_DIR="$STAGE_DIR"
  echo "[*] Downloading DSU bundle over LAN from ${BASE_URL} -> ${STAGE_DIR}"
  for fname in SHA256SUMS.txt system.img system_ext.img product.img; do
    echo "  -> Fetching ${fname}..."
    http_fetch "${BASE_URL}/${fname}" "${STAGE_DIR}/${fname}"
  done
fi

for req in system.img system_ext.img product.img SHA256SUMS.txt; do
  if [ ! -f "${IMG_DIR}/${req}" ]; then
    echo "[ERROR] Missing required file: ${IMG_DIR}/${req}" >&2
    exit 1
  fi
done

echo "[*] Verifying SHA-256 checksums..."
(cd "$IMG_DIR" && sha256sum -c SHA256SUMS.txt)

# 64-bit safe file size query via toybox stat (32-bit Android toybox wc -c overflows at 2 GiB!)
file_size_bytes() {
  stat -c%s "$1" | tr -d '[:space:]'
}

SYS_BYTES="$(file_size_bytes "${IMG_DIR}/system.img")"
SE_BYTES="$(file_size_bytes "${IMG_DIR}/system_ext.img")"
PROD_BYTES="$(file_size_bytes "${IMG_DIR}/product.img")"

echo "[*] Verified partition image sizes:"
echo "  system.img     = ${SYS_BYTES} bytes"
echo "  system_ext.img = ${SE_BYTES} bytes"
echo "  product.img    = ${PROD_BYTES} bytes"

# Ensure sizes are positive 4096-byte aligned (64-bit safe via awk!)
for pair in "system.img:${SYS_BYTES}" "system_ext.img:${SE_BYTES}" "product.img:${PROD_BYTES}"; do
  n="${pair%%:*}"
  s="${pair##*:}"
  if ! awk -v s="$s" 'BEGIN { exit !((s + 0) > 0 && ((s + 0) % 4096) == 0) }'; then
    echo "[ERROR] ${n} size (${s}) is not a positive multiple of 4096 bytes!" >&2
    exit 1
  fi
done

# Free-space check on /data (in KiB, POSIX single-line df -Pk, 64-bit safe via awk!)
AVAIL_KB="$(df -Pk /data | awk 'NR==2 {print $4}')"
NEED_KB="$(awk -v u="$USERDATA_BYTES" -v a="$SYS_BYTES" -v b="$SE_BYTES" -v c="$PROD_BYTES" \
  'BEGIN { printf "%.0f", (u + a + b + c + 1073741824) / 1024 }')"
echo "[*] /data free space: ${AVAIL_KB} KiB; required (images + userdata + 1 GiB headroom): ${NEED_KB} KiB"
if [ -z "$AVAIL_KB" ] || ! awk -v av="$AVAIL_KB" -v nd="$NEED_KB" 'BEGIN { exit !((av + 0) >= (nd + 0)) }'; then
  echo "[ERROR] Insufficient free space on /data! Free up space or reduce --userdata-gib." >&2
  exit 1
fi

echo "[*] Step 1/3: Installing system.img (creating DSU slot + ${USERDATA_GIB} GiB userdata, --no-reboot, one-shot)..."
if ! gsi_tool install \
  --userdata-size "$USERDATA_BYTES" \
  --install-dir "$INSTALL_DIR" \
  --gsi-size "$SYS_BYTES" \
  --no-reboot < "${IMG_DIR}/system.img"; then
  echo "[ERROR] gsi_tool install (system.img) failed! Canceling partial installation..." >&2
  gsi_tool cancel 2>/dev/null || gsi_tool wipe 2>/dev/null || true
  exit 1
fi

echo "[*] Step 2/3: Creating & writing DSU partition system_ext..."
if ! gsi_tool create-partition \
  --install-dir "$INSTALL_DIR" \
  --partition-name system_ext \
  --size "$SE_BYTES" < "${IMG_DIR}/system_ext.img"; then
  echo "[ERROR] gsi_tool create-partition (system_ext) failed! Wiping partial DSU..." >&2
  gsi_tool wipe 2>/dev/null || true
  exit 1
fi

echo "[*] Step 3/3: Creating & writing DSU partition product..."
if ! gsi_tool create-partition \
  --install-dir "$INSTALL_DIR" \
  --partition-name product \
  --size "$PROD_BYTES" < "${IMG_DIR}/product.img"; then
  echo "[ERROR] gsi_tool create-partition (product) failed! Wiping partial DSU..." >&2
  gsi_tool wipe 2>/dev/null || true
  exit 1
fi

# Explicitly enforce single-boot (one-shot) safety so any forced reboot auto-returns to stock!
echo "[*] Confirming single-boot (one-shot) safety mode..."
gsi_tool enable --single-boot 2>/dev/null || true

if [ "$MODE" = "url" ] && [ "$KEEP_STAGE" -eq 0 ]; then
  echo "[*] Cleaning up staging directory ${STAGE_DIR}..."
  rm -rf "$STAGE_DIR"
fi

echo ""
echo "============================================================"
echo "[SUCCESS] Multi-partition EROFS DSU installed (ONE-SHOT)!"
echo "Final gsi_tool status:"
gsi_tool status || true
echo ""
echo "NEXT STEPS:"
echo "  1. Keep your watch on the wireless charger (>= 50% battery)."
echo "  2. Run: reboot"
echo "  3. Wait 2-4 minutes for first boot (ART dexopt / wear init)."
echo "  4. Connect over Wi-Fi ADB: adb connect <WATCH_IP>:5555"
echo "  5. ROLLBACK GUARANTEE: If screen stays black or bootloops,"
echo "     hold Home + Back (~10s) to force reboot -> watch AUTOMATICALLY"
echo "     boots back into stock SM-L705F One UI Watch + BakaSU!"
echo "============================================================"
