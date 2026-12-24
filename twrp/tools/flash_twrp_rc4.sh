#!/system/bin/sh
# One-Tap Zero-Argument TWRP v1.0-rc4 Recovery Flasher (with strict SHA-256 verification)
set -eu
export PATH=/system/bin:/vendor/bin
unset LD_LIBRARY_PATH

if [ "$(id -u)" -ne 0 ]; then
  exec su -c "/system/bin/sh '$0'"
fi

IMG_NAME="recovery-sm-l705f-twrp-v1.0-rc4-avb.img"
EXPECT_SHA="ebdc20cd83ac2c905942e14b2fda6d5c100b3c9305c7c57f8109f16b9ac39865"
EXPECT_BYTES="117440512"

IMG=""
SCRIPT_DIR="$(CDPATH= cd -- "$(dirname -- "$0")" 2>/dev/null && pwd || true)"
for cand in "$SCRIPT_DIR/$IMG_NAME" "$(pwd)/$IMG_NAME" "/sdcard/$IMG_NAME" "/sdcard/Download/$IMG_NAME" /sdcard/*/"$IMG_NAME" /sdcard/Download/*/"$IMG_NAME"; do
  if [ -f "$cand" ]; then
    IMG="$cand"
    break
  fi
done

if [ -z "$IMG" ]; then
  echo "[ERROR] Cannot find $IMG_NAME next to this script or under /sdcard/!" >&2
  exit 1
fi

ACTUAL_BYTES="$(stat -c%s "$IMG" | tr -d '[:space:]')"
if [ "$ACTUAL_BYTES" != "$EXPECT_BYTES" ]; then
  echo "[ERROR] Size mismatch: got $ACTUAL_BYTES, expected $EXPECT_BYTES!" >&2
  exit 1
fi

echo "[*] Verifying SHA-256 of $IMG ..."
ACTUAL_SHA="$(sha256sum "$IMG" | awk '{print $1}')"
if [ "$ACTUAL_SHA" != "$EXPECT_SHA" ]; then
  echo "[ERROR] SHA-256 mismatch! Got $ACTUAL_SHA, expected $EXPECT_SHA" >&2
  exit 1
fi

echo "[*] SHA-256 verified OK! Flashing /dev/block/by-name/recovery ..."
dd if="$IMG" of=/dev/block/by-name/recovery bs=4M conv=fsync
sync
echo "[DONE] TWRP v1.0-rc4 刷写完成！可手动执行 reboot recovery 或在关机/重启时进入 Recovery。"
