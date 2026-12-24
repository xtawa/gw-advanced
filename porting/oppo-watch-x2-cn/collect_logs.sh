#!/system/bin/sh
# One-Tap Zero-Argument Boot Log Collector -> /sdcard/oww251_logs/
set -eu
export PATH=/system/bin:/vendor/bin
unset LD_LIBRARY_PATH

if [ "$(id -u)" -ne 0 ]; then
  exec su -c "/system/bin/sh '$0'"
fi

OUT="/sdcard/oww251_logs"
mkdir -p "$OUT"
FOUND=0
for f in /cache/oww251_boot.log /cache/oww251_boot.log.prev /cache/oww251_logcat.log /cache/oww251_logcat.log.prev; do
  if [ -f "$f" ]; then
    cp -f "$f" "$OUT/"
    echo "[OK] Copied $f -> $OUT/$(basename "$f")"
    FOUND=1
  fi
done
if [ "$FOUND" -eq 0 ]; then
  echo "[WARN] /cache 中暂未找到 oww251_boot.log / oww251_logcat.log（可能尚未启动过 OWW251 DSU）。"
else
  ls -lh "$OUT"
  echo "[DONE] 日志已复制到 /sdcard/oww251_logs/，可直接导出发回分析。"
fi
