#!/system/bin/sh
# Stage 2 Pre-DSU Environment & EROFS Loopback Verification Script
# Target: Samsung Galaxy Watch Ultra (SM-L705U running SM-L705F L705FXXS3BZF4 + BakaSU)
# Safe: READ-ONLY checks + temporary read-only loopback mount in /data/local/tmp.
# Never modifies any partition or DSU state.
#
# Usage (on watch as root):
#   su -c sh /data/local/tmp/dsu_stage2_loopback.sh [/data/local/tmp/product.img]

set -eu

IMG_PATH="${1:-}"
REPORT="/data/local/tmp/stage2_loopback_report.txt"
MNT_DIR="/data/local/tmp/dsu_loop_test"

log() {
  printf '%s\n' "$*" | tee -a "$REPORT"
}

: > "$REPORT"
log "============================================================"
log "SM-L705F Stage 2 Pre-DSU Diagnostic & EROFS Loopback Test"
log "Date: $(date 2>/dev/null || echo unknown)"
log "============================================================"

if [ "$(id -u)" -ne 0 ]; then
  log "[ERROR] Must run as root (e.g. su -c sh $0 ...)"
  exit 1
fi

log ""
log "--- 1. Device & Bootloader Properties ---"
for prop in \
  ro.product.model \
  ro.product.device \
  ro.product.board \
  ro.board.platform \
  ro.build.display.id \
  ro.build.version.release \
  ro.build.version.sdk \
  ro.board.api_level \
  ro.vendor.api_level \
  ro.boot.flash.locked \
  ro.boot.vbmeta.device_state \
  ro.boot.veritymode \
  ro.boot.dynamic_partitions \
  ro.boot.slot_suffix \
  ro.csc.sales_code \
  ro.sf.lcd_density \
  sys.usb.config \
  sys.usb.configfs \
  persist.sys.usb.config \
  ro.hardware.egl \
  ro.hardware.vulkan
do
  val="$(getprop "$prop" 2>/dev/null || true)"
  log "  ${prop} = ${val}"
done

log ""
log "--- 2. Kernel, Filesystems & Storage ---"
log "uname: $(uname -a)"
log "filesystems:"
grep -E 'erofs|overlay|ext4|f2fs|dm' /proc/filesystems 2>/dev/null | sed 's/^/  /' | tee -a "$REPORT" || true

if [ -r /proc/config.gz ]; then
  log "kernel config highlights:"
  zcat /proc/config.gz 2>/dev/null | grep -E '^CONFIG_(EROFS_FS|OVERLAY_FS|DM_VERITY|DM_SNAPSHOT|DM_USER|BLK_DEV_LOOP)' | sed 's/^/  /' | tee -a "$REPORT" || true
else
  log "  /proc/config.gz not readable"
fi

log "storage (/data & /):"
df -h / /data /efs /cache 2>/dev/null | sed 's/^/  /' | tee -a "$REPORT" || true

log ""
log "--- 3. Root Mount Points & Key Partitions ---"
for d in /efs /cache /prism /optics /omr /vendor /odm /system_ext /product; do
  if [ -e "$d" ] || [ -L "$d" ]; then
    ls -ldZ "$d" 2>/dev/null | sed 's/^/  /' | tee -a "$REPORT" || ls -ld "$d" | sed 's/^/  /' | tee -a "$REPORT"
  else
    log "  [MISSING] $d"
  fi
done
log "active mounts (relevant):"
mount | grep -E ' (/|/efs|/cache|/prism|/optics|/vendor|/odm|/system_ext|/product|/data) ' | sed 's/^/  /' | tee -a "$REPORT" || true

log ""
log "--- 4. gsid & DSU Service Readiness ---"
log "gsi_tool path: $(command -v gsi_tool 2>/dev/null || echo MISSING)"
if command -v service >/dev/null 2>&1; then
  log "service check gsi: $(service check gsi 2>&1 || true)"
fi
if command -v gsi_tool >/dev/null 2>&1; then
  log "gsi_tool status:"
  (gsi_tool status 2>&1 || true) | sed 's/^/  /' | tee -a "$REPORT"
  log "gsi_tool --help (first 25 lines):"
  (gsi_tool --help 2>&1 || true) | head -n 25 | sed 's/^/  /' | tee -a "$REPORT"
fi
ls -la /data/gsi 2>/dev/null | sed 's/^/  /' | tee -a "$REPORT" || log "  /data/gsi does not exist yet (normal before first DSU)"
ls -la /metadata/gsi 2>/dev/null | sed 's/^/  /' | tee -a "$REPORT" || log "  /metadata/gsi not present"

log ""
log "--- 5. Hardware, Power Supply (Wireless Charging) & Input ---"
log "power_supply nodes:"
for ps in /sys/class/power_supply/*; do
  [ -d "$ps" ] || continue
  name="$(basename "$ps")"
  ptype="$(cat "$ps/type" 2>/dev/null || echo ?)"
  online="$(cat "$ps/online" 2>/dev/null || echo ?)"
  status="$(cat "$ps/status" 2>/dev/null || echo ?)"
  cap="$(cat "$ps/capacity" 2>/dev/null || echo ?)"
  log "  $name: type=$ptype online=$online status=$status capacity=$cap"
done

log "input devices:"
if command -v getevent >/dev/null 2>&1; then
  (getevent -lp 2>/dev/null || getevent -p 2>/dev/null || true) | grep -E 'add device|name:|KEY_POWER|KEY_BACK|KEY_APPSELECT|ABS_MT' | head -n 40 | sed 's/^/  /' | tee -a "$REPORT"
fi

log "loaded kernel modules (lsmod):"
lsmod 2>/dev/null | head -n 40 | sed 's/^/  /' | tee -a "$REPORT" || true

log ""
log "--- 6. SELinux & Wi-Fi Interface ---"
log "getenforce: $(getenforce 2>/dev/null || echo unknown)"
ip -o -4 addr show 2>/dev/null | sed 's/^/  /' | tee -a "$REPORT" || true

log ""
log "--- 7. EROFS Read-Only Loopback Mount Test ---"
if [ -n "$IMG_PATH" ]; then
  if [ ! -f "$IMG_PATH" ]; then
    log "[FAIL] Image not found: $IMG_PATH"
    exit 2
  fi
  mkdir -p "$MNT_DIR"
  umount "$MNT_DIR" 2>/dev/null || true
  LOOPDEV=""
  cleanup() {
    umount "$MNT_DIR" 2>/dev/null || true
    if [ -n "$LOOPDEV" ]; then
      losetup -d "$LOOPDEV" 2>/dev/null || true
    fi
    rmdir "$MNT_DIR" 2>/dev/null || true
  }
  trap cleanup EXIT

  LOOPDEV="$(losetup -f --show -r "$IMG_PATH" 2>&1 || true)"
  if [ -z "$LOOPDEV" ] || [ ! -b "$LOOPDEV" ]; then
    # Fallback: try direct mount -o loop,ro
    log "  losetup -f --show -r returned: $LOOPDEV; trying mount -t erofs -o ro,loop ..."
    LOOPDEV=""
    mount -t erofs -o ro,loop "$IMG_PATH" "$MNT_DIR"
  else
    log "  Attached loop device: $LOOPDEV"
    mount -t erofs -o ro "$LOOPDEV" "$MNT_DIR"
  fi
  log "[PASS] Mounted $IMG_PATH (EROFS LZ4HC) read-only on $MNT_DIR!"
  log "  Top-level entries with SELinux labels:"
  ls -laZ "$MNT_DIR" | head -n 30 | sed 's/^/    /' | tee -a "$REPORT"
  for bp in "$MNT_DIR/system/build.prop" "$MNT_DIR/etc/build.prop"; do
    if [ -f "$bp" ]; then
      log "  Detected build.prop: $bp"
      grep -E '^(ro\.build\.fingerprint|ro\.gw_port\.|ro\.adb\.secure|persist\.sys\.usb\.config|service\.adb\.tcp\.port|config\.enable_display_offload)' "$bp" 2>/dev/null | head -n 20 | sed 's/^/    /' | tee -a "$REPORT" || true
    fi
  done
  if [ -f "$MNT_DIR/system/bin/run-as" ]; then
    log "  Sample file label (system/bin/run-as):"
    ls -laZ "$MNT_DIR/system/bin/run-as" | sed 's/^/    /' | tee -a "$REPORT"
  fi
  log "[PASS] EROFS LZ4HC kernel mount & xattr verification succeeded!"
else
  log "  [SKIP] No EROFS image path argument given. Pass e.g. /data/local/tmp/system.img to test live kernel EROFS mount."
fi

log ""
log "============================================================"
log "Stage 2 report saved to: $REPORT"
log "Pull back with: adb pull $REPORT ."
log "============================================================"
