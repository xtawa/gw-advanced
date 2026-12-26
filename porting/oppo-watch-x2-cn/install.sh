#!/system/bin/sh
# One-Tap Zero-Argument DSU Installer (SELinux gsid Binder-FD Fix for SM-L705F + BakaSU)
# Fixes: "IPCThreadState: Binder transaction failure ... error: -1 (Operation not permitted)
#         Could not commit live image data" caused by SELinux Enforcing blocking gsid from
# receiving a Binder FD (< system.img) from su/fuse.
set -eu
export PATH=/system/bin:/vendor/bin:/data/adb/ksu/bin:/data/adb/ap/bin:/data/adb/magisk
unset LD_LIBRARY_PATH

if [ "$(id -u)" -ne 0 ]; then
  echo "[*] Elevating to root via su..."
  SELF_ABS="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)/$(basename -- "$0")"
  exec su -c "/system/bin/sh '$SELF_ABS'"
fi

ORIG_ENFORCE="$(getenforce 2>/dev/null || echo Unknown)"
CUR_CTX="$(cat /proc/self/attr/current 2>/dev/null | tr -d '\0' || id -Z 2>/dev/null || echo unknown)"
CUR_DOM="$(echo "$CUR_CTX" | sed -n 's/^[^:]*:[^:]*:\([^:]*\):.*/\1/p')"
[ -n "$CUR_DOM" ] || CUR_DOM="su"
echo "[*] SELinux=$ORIG_ENFORCE ctx=$CUR_CTX domain=$CUR_DOM"

restore_selinux() {
  if [ "$ORIG_ENFORCE" = "Enforcing" ]; then
    setenforce 1 2>/dev/null || true
    echo "[*] Restored SELinux -> $(getenforce 2>/dev/null || echo Unknown)"
  fi
}
trap restore_selinux EXIT INT TERM

# Clean up any half-open partial DSU session from a prior failed run
gsi_tool cancel 2>/dev/null || true

# Step A: Temporarily switch SELinux to Permissive for gsid Binder FD transfer
if [ "$ORIG_ENFORCE" = "Enforcing" ]; then
  echo "[*] Setting SELinux Permissive temporarily for gsid Binder FD..."
  setenforce 0 2>/dev/null || true
fi

NOW_ENFORCE="$(getenforce 2>/dev/null || echo Unknown)"
echo "[*] Active SELinux mode: $NOW_ENFORCE"

# Step B: If Samsung RKP keeps SELinux Enforcing, live-patch gsid policy via BakaSU/ksud/magiskpolicy
if [ "$NOW_ENFORCE" = "Enforcing" ]; then
  echo "[*] SELinux stayed Enforcing; injecting live gsid Binder-FD SELinux policy..."
  RULES="allow gsid $CUR_DOM fd use; allow gsid $CUR_DOM fifo_file { read getattr ioctl }; allow gsid fuse file { read getattr ioctl }; allow gsid media_rw_data_file file { read getattr ioctl }; allow gsid shell_data_file file { read getattr ioctl }; allow gsid sdcardfs file { read getattr ioctl }; allow gsid vfat file { read getattr ioctl }; allow gsid tmpfs file { read getattr ioctl }; allow $CUR_DOM gsid binder { call transfer }; allow gsid $CUR_DOM binder { call transfer }"
  PATCHED=0
  for tool in /data/adb/ksud /data/adb/ksu/bin/ksud /data/adb/apd /data/adb/ap/bin/magiskpolicy /system/bin/ksud /vendor/bin/ksud; do
    if [ -x "$tool" ]; then
      echo "[*] Running live sepolicy patch via $tool ..."
      case "$(basename "$tool")" in
        ksud|apd)
          "$tool" sepolicy patch "$RULES" && PATCHED=1 && break || true
          ;;
        magiskpolicy)
          "$tool" --live "$RULES" && PATCHED=1 && break || true
          ;;
      esac
    fi
  done
  if [ "$PATCHED" -eq 0 ] && command -v ksud >/dev/null 2>&1; then
    ksud sepolicy patch "$RULES" && PATCHED=1 || true
  fi
  if [ "$PATCHED" -eq 0 ] && command -v magiskpolicy >/dev/null 2>&1; then
    magiskpolicy --live "$RULES" && PATCHED=1 || true
  fi
  echo "[*] Live sepolicy patch status: $PATCHED"
fi

# Locate DSU bundle folder automatically (prefers script dir, then cwd, then newest/matching folder)
match_dir() {
  d="$1"
  [ -f "$d/system.img" ] && [ -f "$d/system_ext.img" ] && [ -f "$d/product.img" ] && [ -f "$d/SHA256SUMS.txt" ] && [ -f "$d/dsu_install_on_watch.sh" ]
}

DIR="$(CDPATH= cd -- "$(dirname -- "$0")" 2>/dev/null && pwd || true)"
if ! match_dir "$DIR"; then
  if match_dir "$(pwd)"; then
    DIR="$(pwd)"
  else
    FOUND=""
    # Prefer OWW251 Stage-2 if present, else PW3, else any valid DSU folder
    for cand in \
      /sdcard/oww251_a319_stage2_v0.3.0 /sdcard/Download/oww251_a319_stage2_v0.3.0 \
      /sdcard/oww251_stage2_v0.2.26 /sdcard/Download/oww251_stage2_v0.2.26 \
      /sdcard/oww251_stage2_v0.2.5 /sdcard/Download/oww251_stage2_v0.2.5 \
      /sdcard/oww251_stage2_v0.2.4 /sdcard/Download/oww251_stage2_v0.2.4 \
      /sdcard/oww251_stage2_v0.2.3 /sdcard/Download/oww251_stage2_v0.2.3 \
      /sdcard/oww251_stage2_v0.2.2 /sdcard/Download/oww251_stage2_v0.2.2 \
      /sdcard/oww251_stage2_v0.2.1 /sdcard/Download/oww251_stage2_v0.2.1 \
      /sdcard/oww251_stage2_v0.2 /sdcard/Download/oww251_stage2_v0.2 \
      /sdcard/pw3_dsu_v0.3.3 /sdcard/Download/pw3_dsu_v0.3.3 \
      /sdcard/pw3_dsu_v0.3.2 /sdcard/Download/pw3_dsu_v0.3.2 \
      /sdcard/pw3_dsu_v0.3.1 /sdcard/Download/pw3_dsu_v0.3.1 \
      /sdcard/pw3_dsu_v0.3 /sdcard/Download/pw3_dsu_v0.3 \
      /sdcard /sdcard/Download /sdcard/* /sdcard/Download/* /sdcard/*/* /data/local/tmp /data/local/tmp/*; do
      if match_dir "$cand"; then
        FOUND="$cand"
        break
      fi
    done
    if [ -z "$FOUND" ]; then
      echo "[ERROR] 找不到包含 system.img + system_ext.img + product.img + SHA256SUMS.txt + dsu_install_on_watch.sh 的目录！" >&2
      echo "[HINT]  请确认已完整解压压缩包，并在解压后的目录里直接点击执行 install.sh。" >&2
      exit 1
    fi
    DIR="$FOUND"
  fi
fi

echo "[*] Installing DSU bundle from: $DIR"
/system/bin/sh "$DIR/dsu_install_on_watch.sh" --dir "$DIR" --userdata-gib 4 --wipe-existing
echo ""
echo "[DONE] 安装成功！请放无线充（电量 >= 50%）后重启手表。"
