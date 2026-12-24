#!/system/bin/sh
# One-Tap Zero-Argument DSU Wipe (frees /data/gsi/dsu)
set -eu
export PATH=/system/bin:/vendor/bin
unset LD_LIBRARY_PATH

if [ "$(id -u)" -ne 0 ]; then
  exec su -c "/system/bin/sh '$0'"
fi

echo "[*] Wiping installed DSU..."
gsi_tool wipe
gsi_tool status || true
echo "[DONE] DSU 已清理完毕。"
