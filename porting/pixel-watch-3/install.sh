#!/system/bin/sh
# One-Tap Zero-Argument DSU Installer (Pixel Watch 3 v0.3)
# Tap in MT Manager (check Root) or run: sh install.sh
set -eu
export PATH=/system/bin:/vendor/bin
unset LD_LIBRARY_PATH

if [ "$(id -u)" -ne 0 ]; then
  echo "[*] Elevating to root via su..."
  exec su -c "/system/bin/sh '$0'"
fi

EXPECT_SHA="66ff1762850bb5c174cb04e99ea5a35f76ff5cd371dfd42da29ea6fc943962ec"
DIR="$(CDPATH= cd -- "$(dirname -- "$0")" 2>/dev/null && pwd || true)"

match_dir() {
  d="$1"
  [ -f "$d/system.img" ] && [ -f "$d/system_ext.img" ] && [ -f "$d/product.img" ] && [ -f "$d/SHA256SUMS.txt" ] && [ -f "$d/dsu_install_on_watch.sh" ]
}

if ! match_dir "$DIR"; then
  if match_dir "$(pwd)"; then
    DIR="$(pwd)"
  else
    FOUND=""
    # First pass: match exact bundle SHA256SUMS.txt (safe even if multiple ROMs exist on /sdcard)
    for cand in /sdcard /sdcard/Download /sdcard/* /sdcard/Download/* /data/local/tmp /data/local/tmp/*; do
      if match_dir "$cand" && grep -q "$EXPECT_SHA" "$cand/SHA256SUMS.txt" 2>/dev/null; then
        FOUND="$cand"
        break
      fi
    done
    # Second pass: any single valid DSU directory if EXPECT_SHA not matched
    if [ -z "$FOUND" ]; then
      for cand in /sdcard /sdcard/Download /sdcard/* /sdcard/Download/* /data/local/tmp /data/local/tmp/*; do
        if match_dir "$cand"; then
          FOUND="$cand"
          break
        fi
      done
    fi
    if [ -z "$FOUND" ]; then
      echo "[ERROR] Cannot find system.img + system_ext.img + product.img + SHA256SUMS.txt + dsu_install_on_watch.sh!" >&2
      echo "[HINT]  Put all 5 files + install.sh together in one folder (e.g. /sdcard/Download/ or /sdcard/dsu/)." >&2
      exit 1
    fi
    DIR="$FOUND"
  fi
fi

echo "[*] Found Pixel Watch 3 v0.3 bundle in: $DIR"
/system/bin/sh "$DIR/dsu_install_on_watch.sh" --dir "$DIR" --userdata-gib 4 --wipe-existing
echo ""
echo "[DONE] 安装完成！请现在手动重启手表（或在终端输入 reboot）。"
