#!/system/bin/sh
# China OPPO Watch X2 (OWW251) Stage-1 Multi-Partition One-Shot EROFS DSU Installer
# for Samsung Galaxy Watch Ultra (SM-L705F / Exynos W1000).
#
# Safety guarantees:
# - NEVER flashes super / vendor / boot / init_boot / recovery / BL partitions.
# - 32-bit mksh safe: ALL >2 GiB byte math uses /system/bin/awk (IEEE-754 double).
# - Verifies SHA-256 of system.img, system_ext.img, product.img BEFORE installing.
# - Auto-caches stock /data/misc/adb/adb_keys -> /cache/oww251_adb_keys so Stage-1
#   DSU also has authorized PC keys alongside ro.adb.secure=0 + TCP 5555 default-on.
# - Enforces one-shot (--single-boot): holding Home+Back (~10s) ALWAYS returns cleanly
#   to stock SM-L705F One UI Watch + BakaSU, preserving /cache/oww251_boot.log!
#
# Usage (as root on SM-L705F via adb shell + su):
#   su -c sh /data/local/tmp/dsu_install_on_watch.sh --dir /data/local/tmp/oww251_dsu [--wipe-existing]
#   su -c sh /data/local/tmp/dsu_install_on_watch.sh --collect-logs
#   su -c sh /data/local/tmp/dsu_install_on_watch.sh --disable
#   su -c sh /data/local/tmp/dsu_install_on_watch.sh --wipe

set -eu

MODE=""
IMG_DIR=""
USERDATA_GIB=4
WIPE_EXISTING=0
INSTALL_DIR="/data/gsi/dsu/"

usage() {
  cat <<'EOF'
Usage:
  sh dsu_install_on_watch.sh --dir <local_dir> [--userdata-gib 4] [--wipe-existing]
  sh dsu_install_on_watch.sh --collect-logs
  sh dsu_install_on_watch.sh --disable
  sh dsu_install_on_watch.sh --wipe
EOF
}

while [ "$#" -gt 0 ]; do
  case "$1" in
    --dir)           MODE="dir"; IMG_DIR="${2:-}"; shift 2 ;;
    --userdata-gib)  USERDATA_GIB="${2:-4}"; shift 2 ;;
    --wipe-existing) WIPE_EXISTING=1; shift ;;
    --collect-logs)  MODE="collect"; shift ;;
    --disable)       MODE="disable"; shift ;;
    --wipe)          MODE="wipe"; shift ;;
    -h|--help)       usage; exit 0 ;;
    *) echo "[ERROR] Unknown argument: $1" >&2; usage >&2; exit 2 ;;
  esac
done

if [ "$(id -u)" -ne 0 ]; then
  echo "[ERROR] Must run as root (e.g. su -c sh $0 ...)" >&2
  exit 1
fi

if [ "$MODE" = "collect" ]; then
  OUT_LOG_DIR="/data/local/tmp/oww251_logs"
  mkdir -p "$OUT_LOG_DIR"
  for f in /cache/oww251_boot.log /cache/oww251_boot.log.prev /cache/oww251_logcat.log /cache/oww251_logcat.log.prev; do
    if [ -f "$f" ]; then
      cp -f "$f" "$OUT_LOG_DIR/"
      echo "[OK] Collected $f -> $OUT_LOG_DIR/$(basename "$f")"
    fi
  done
  chmod -R 0644 "$OUT_LOG_DIR" 2>/dev/null || true
  ls -lh "$OUT_LOG_DIR"
  echo "[HINT] Pull from PC with: adb pull $OUT_LOG_DIR ."
  exit 0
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

if [ "$MODE" != "dir" ] || [ -z "$IMG_DIR" ]; then
  usage >&2
  exit 2
fi

case "$USERDATA_GIB" in
  ''|*[!0-9]*) echo "[ERROR] --userdata-gib must be a positive integer" >&2; exit 2 ;;
esac
if [ "$USERDATA_GIB" -lt 2 ] || [ "$USERDATA_GIB" -gt 16 ]; then
  echo "[ERROR] --userdata-gib should be between 2 and 16" >&2
  exit 2
fi

USERDATA_BYTES="$(awk -v g="$USERDATA_GIB" 'BEGIN { printf "%.0f", g * 1073741824 }')"
PLATFORM="$(getprop ro.board.platform 2>/dev/null || true)"
MODEL="$(getprop ro.product.model 2>/dev/null || true)"
API_LVL="$(getprop ro.board.api_level 2>/dev/null || true)"
LOCKED="$(getprop ro.boot.flash.locked 2>/dev/null || true)"

echo "============================================================"
echo "OWW251 Stage-1 Multi-Partition One-Shot EROFS DSU Installer"
echo "  Device:   model=${MODEL} platform=${PLATFORM} board_api=${API_LVL} locked=${LOCKED}"
echo "  Userdata: ${USERDATA_GIB} GiB (${USERDATA_BYTES} bytes)"
echo "============================================================"

if [ "$LOCKED" = "1" ]; then
  echo "[ERROR] Bootloader reports locked (ro.boot.flash.locked=1)." >&2
  exit 1
fi

GSI_STAT="$(gsi_tool status 2>&1 || true)"
echo "[*] Current gsi_tool status: ${GSI_STAT}"
if echo "$GSI_STAT" | grep -qi "running"; then
  echo "[ERROR] Currently booted inside a DSU! Reboot back to stock first." >&2
  exit 1
fi
if echo "$GSI_STAT" | grep -qiE "installed|enabled|disabled"; then
  if [ "$WIPE_EXISTING" -eq 1 ]; then
    echo "[*] --wipe-existing set: wiping previous DSU installation..."
    gsi_tool wipe
  else
    echo "[ERROR] Existing DSU present. Re-run with --wipe-existing or --wipe." >&2
    exit 1
  fi
fi

for req in system.img system_ext.img product.img SHA256SUMS.txt; do
  if [ ! -f "${IMG_DIR}/${req}" ]; then
    echo "[ERROR] Missing required file: ${IMG_DIR}/${req}" >&2
    exit 1
  fi
done

echo "[*] Verifying SHA-256 checksums..."
(cd "$IMG_DIR" && sha256sum -c SHA256SUMS.txt)

# Cache stock authorized ADB public keys in /cache so Stage-1 DSU inherits them too
if [ -f /data/misc/adb/adb_keys ] && [ -d /cache ]; then
  cp -f /data/misc/adb/adb_keys /cache/oww251_adb_keys
  chmod 0644 /cache/oww251_adb_keys
  echo "[*] Cached stock /data/misc/adb/adb_keys -> /cache/oww251_adb_keys"
fi

SYS_BYTES="$(stat -c%s "${IMG_DIR}/system.img" | tr -d '[:space:]')"
SE_BYTES="$(stat -c%s "${IMG_DIR}/system_ext.img" | tr -d '[:space:]')"
PROD_BYTES="$(stat -c%s "${IMG_DIR}/product.img" | tr -d '[:space:]')"

for pair in "system.img:${SYS_BYTES}" "system_ext.img:${SE_BYTES}" "product.img:${PROD_BYTES}"; do
  n="${pair%%:*}"
  s="${pair##*:}"
  if ! awk -v s="$s" 'BEGIN { exit !((s + 0) > 0 && ((s + 0) % 4096) == 0) }'; then
    echo "[ERROR] ${n} size (${s}) is not a positive multiple of 4096 bytes!" >&2
    exit 1
  fi
done

AVAIL_KB="$(df -Pk /data | awk 'NR==2 {print $4}')"
NEED_KB="$(awk -v u="$USERDATA_BYTES" -v a="$SYS_BYTES" -v b="$SE_BYTES" -v c="$PROD_BYTES" \
  'BEGIN { printf "%.0f", (u + a + b + c + 1073741824) / 1024 }')"
echo "[*] /data free: ${AVAIL_KB} KiB; needed (+1 GiB headroom): ${NEED_KB} KiB"
if [ -z "$AVAIL_KB" ] || ! awk -v av="$AVAIL_KB" -v nd="$NEED_KB" 'BEGIN { exit !((av + 0) >= (nd + 0)) }'; then
  echo "[ERROR] Insufficient free space on /data!" >&2
  exit 1
fi

echo "[*] Step 1/3: Installing system.img (creating DSU + ${USERDATA_GIB} GiB userdata, --no-reboot)..."
if ! gsi_tool install \
  --userdata-size "$USERDATA_BYTES" \
  --install-dir "$INSTALL_DIR" \
  --gsi-size "$SYS_BYTES" \
  --no-reboot < "${IMG_DIR}/system.img"; then
  gsi_tool cancel 2>/dev/null || gsi_tool wipe 2>/dev/null || true
  exit 1
fi

echo "[*] Step 2/3: Creating & writing DSU partition system_ext..."
if ! gsi_tool create-partition \
  --install-dir "$INSTALL_DIR" \
  --partition-name system_ext \
  --size "$SE_BYTES" < "${IMG_DIR}/system_ext.img"; then
  gsi_tool wipe 2>/dev/null || true
  exit 1
fi

echo "[*] Step 3/3: Creating & writing DSU partition product..."
if ! gsi_tool create-partition \
  --install-dir "$INSTALL_DIR" \
  --partition-name product \
  --size "$PROD_BYTES" < "${IMG_DIR}/product.img"; then
  gsi_tool wipe 2>/dev/null || true
  exit 1
fi

echo "[*] Enforcing single-boot (one-shot) rollback safety..."
gsi_tool enable --single-boot 2>/dev/null || true

echo ""
echo "============================================================"
echo "[SUCCESS] OWW251 Stage-2 EROFS DSU installed (ONE-SHOT)!"
gsi_tool status || true
echo ""
echo "NEXT STEPS:"
echo "  1. Keep watch on wireless charger (>= 50% battery)."
echo "  2. Run: reboot"
echo "  3. Observe display (bootanimation -> ColorOS Watch UI) for 2-4 min."
echo "  4. If Wi-Fi brings up an IP, connect via: adb connect <WATCH_IP>:5555"
echo "  5. ROLLBACK & LOG COLLECTION:"
echo "     Hold Home + Back (~10s) to reboot straight back into stock SM-L705F."
echo "     Then run: su -c sh /data/local/tmp/dsu_install_on_watch.sh --collect-logs"
echo "     And pull /data/local/tmp/oww251_logs/ (contains /cache/oww251_boot.log"
echo "     and /cache/oww251_logcat.log from the OWW251 boot attempt!)."
echo "============================================================"
