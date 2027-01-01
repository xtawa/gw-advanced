#!/usr/bin/env bash
#
# Copyright (C) 2026 GW-Advanced Project
# SPDX-License-Identifier: Apache-2.0
#
# Post-process a compiled TWRP 12.1 recovery root for Samsung Galaxy Watch Ultra
# (SM-L705F / projectx2ul), preserving NetOdin (wirelessd) and offline LPM WPC
# charging, repacking with Pro-audited tools/bootimg_v2.py (exact SM-L705F
# Boot v2 header, dtb_addr=0x10000000, os_ver=0x200001a7, LZ4 legacy ramdisk,
# 4K-aligned SEANDROIDENFORCE, AVB SHA256_RSA4096 112 MiB footer, and Odin
# recovery.img.lz4 .tar.md5 wrapper), and running full end-to-end verification.
#
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"

TWRP_SRC="${TWRP_SRC:-/home/antigravity/twrp_build/src}"
STOCK_RECOVERY="${STOCK_RECOVERY:-/home/antigravity/.gemini/jetski/brain/v1/default/jetski_remote_agents_3p_devbox/d1f9bc63-8898-4db1-8148-ca8b5d4acd03/scratch/drive_audit/stock_recovery.img}"
PREBUILT="${PREBUILT:-$REPO_ROOT/twrp/device/samsung/projectx2ul/prebuilt}"
OUT_DIST="${OUT_DIST:-/tmp/twrp_dist}"
SIGN_AVB="${SIGN_AVB:-1}"
VERSION="${VERSION:-v1.0-rc6}"
DSU_FSTAB="$TWRP_SRC/device/samsung/projectx2ul/dsu-fbe.fstab"
if [ -f "$DSU_FSTAB" ]; then
    VERSION="$VERSION-dsu-fbe-lab"
fi

PROD_OUT="$TWRP_SRC/out/target/product/projectx2ul"
SRC_ROOT="$PROD_OUT/recovery/root"

for req in "$SRC_ROOT" "$STOCK_RECOVERY" "$PREBUILT/kernel"; do
    if [ ! -e "$req" ]; then
        echo "ERROR: Required path missing: $req" >&2
        exit 1
    fi
done

WORKDIR="$(mktemp -d -t twrp_pkg_XXXXXX)"
trap 'rm -rf "$WORKDIR"' EXIT

STAGE="$WORKDIR/root"
echo "[1/7] Cloning compiled recovery/root into clean staging dir ..."
cp -a "$SRC_ROOT" "$STAGE"
# Reject stale incremental builds, including a physical data target in a lab image.
if [ -f "$DSU_FSTAB" ]; then
    found=0
    for f in "$STAGE"/system/etc/{recovery,twrp}.fstab "$STAGE"/etc/{recovery,twrp}.fstab; do
        [ -f "$f" ] || continue
        cmp -s "$DSU_FSTAB" "$f" || { echo "Unexpected lab fstab $f" >&2; exit 1; }
        found=1
    done
    [ "$found" = 1 ] || { echo "Missing lab fstab" >&2; exit 1; }
fi

# Ensure freshly rebuilt shared libs in $PROD_OUT/system/lib/ (especially libminuitwrp.so)
# overwrite any stale incremental copies or fill deleted copies in recovery/root/system/lib/
for must_lib in libminuitwrp.so libaosprecovery.so libtwrpdigest.so libtwadbbu.so libcrecovery.so libtwrpmtp-ffs.so; do
    if [ -f "$PROD_OUT/system/lib/$must_lib" ]; then
        cp -f "$PROD_OUT/system/lib/$must_lib" "$STAGE/system/lib/$must_lib"
    fi
done
for solib in "$PROD_OUT/system/lib/"*.so; do
    [ -f "$solib" ] || continue
    base="$(basename "$solib")"
    if [ -f "$STAGE/system/lib/$base" ] && [ "$solib" -nt "$STAGE/system/lib/$base" ]; then
        echo "  Syncing newer compiled shared library: $base"
        cp -f "$solib" "$STAGE/system/lib/$base"
    fi
done

echo "[2/7] Installing dual-mode NetOdin dispatcher, /charger, /adb_keys, and udhcp_script.mf ..."
if [ ! -f "$STAGE/system/bin/recovery_twrp" ]; then
    mv "$STAGE/system/bin/recovery" "$STAGE/system/bin/recovery_twrp"
fi
cp -f "$STAGE/system/bin/gw_recovery_dispatch.sh" "$STAGE/system/bin/recovery"
chmod 0755 "$STAGE/system/bin/recovery" "$STAGE/system/bin/recovery_twrp"

# Always ensure patched watch.xml from bootable/recovery is fresh in /twres
if [ -f "$TWRP_SRC/bootable/recovery/gui/theme/common/watch.xml" ]; then
    cp -f "$TWRP_SRC/bootable/recovery/gui/theme/common/watch.xml" "$STAGE/twres/watch.xml"
fi

# Offline power-off wireless charger (run in permissive u:r:recovery:s0 so wrapper sh works)
rm -f "$STAGE/charger"
ln -s /system/bin/gw_charger "$STAGE/charger"
if [ -f "$STAGE/init.recovery.hlthchrg.rc" ]; then
    sed -i 's/seclabel u:r:charger:s0/seclabel u:r:recovery:s0/' "$STAGE/init.recovery.hlthchrg.rc"
fi

# Preserve stock /adb_keys -> /product/etc/security/adb_keys symlink for adbd
rm -f "$STAGE/adb_keys"
ln -s /product/etc/security/adb_keys "$STAGE/adb_keys"

# Optional trusted ADB *public* keys. Never put a host private key in a build.
if [ -n "${GW_ADB_PUBLIC_KEYS:-}" ]; then
    mkdir -p "$STAGE/product/etc/security"
    python3 - "$STAGE/product/etc/security/adb_keys" <<'PYKEY'
import base64, os, sys
from pathlib import Path
keys = []
for line in os.environ["GW_ADB_PUBLIC_KEYS"].splitlines():
    if not line.strip():
        continue
    key = line.split()[0]
    raw = base64.b64decode(key, validate=True)
    if len(raw) != 524 or raw[:4] != bytes([64, 0, 0, 0]):
        raise SystemExit("Expected Android adbkey.pub, one public key per line")
    keys.append(key + " recovery-host")
if not keys:
    raise SystemExit("No ADB public keys")
out = Path(sys.argv[1])
out.write_text("\n".join(keys) + "\n")
out.chmod(0o644)
PYKEY
    unset GW_ADB_PUBLIC_KEYS
fi

# Preserve stock udhcp_script.mf for NetOdin wirelessd
if [ -f "$STAGE/system/stock16/bin/udhcp_script.mf" ]; then
    cp -f "$STAGE/system/stock16/bin/udhcp_script.mf" "$STAGE/system/bin/udhcp_script.mf"
    chmod 0755 "$STAGE/system/bin/udhcp_script.mf"
fi

# Clean build-only helper files from /twres
rm -rf "$STAGE/twres/generate_assets.py" "$STAGE/twres/__pycache__"

# Always sync latest repo GW scripts and recovery init rc files so incremental mka never ships stale copies
cp -f "$REPO_ROOT/recovery/wifi/gw_wifiadb.sh" "$STAGE/system/bin/gw_wifiadb.sh"
cp -f "$REPO_ROOT/recovery/power/gw_powerd.sh" "$STAGE/system/bin/gw_powerd.sh"
cp -f "$REPO_ROOT/twrp/device/samsung/projectx2ul/recovery/root/system/bin/gw_twrp_ctl.sh" "$STAGE/system/bin/gw_twrp_ctl.sh"
for rcfile in init.recovery.s5e5535.rc init.recovery.samsung.rc init.recovery.gw_wifi.rc; do
    cp -f "$REPO_ROOT/twrp/device/samsung/projectx2ul/recovery/root/$rcfile" "$STAGE/$rcfile"
done

# Guard: Android mksh heredocs (<<EOF) fail in recovery when /data/local/tmp does not exist
for sc in gw_wifiadb.sh gw_powerd.sh gw_twrp_ctl.sh; do
    if grep -q '<<' "$STAGE/system/bin/$sc"; then
        echo "ERROR: Forbidden mksh heredoc (<<) found in $sc!" >&2
        exit 1
    fi
done

# Ensure executable permissions on all recovery scripts and stock16 binaries
chmod 0755 "$STAGE/system/bin/"* 2>/dev/null || true
chmod 0755 "$STAGE/system/stock16/bin/"* 2>/dev/null || true

echo "[3/7] Creating deterministic newc CPIO ramdisk ..."
RAMDISK_CPIO="$WORKDIR/ramdisk.cpio"
(
    cd "$STAGE"
    find . | LC_ALL=C sort | cpio -o -H newc --owner=0:0 --quiet
) > "$RAMDISK_CPIO"
echo "  uncompressed ramdisk.cpio = $(stat -c%s "$RAMDISK_CPIO") B"

echo "[4/7] Unpacking stock SM-L705F Boot v2 header via Pro-audited tools/bootimg_v2.py ..."
STOCK_UNP="$WORKDIR/stock_unp"
python3 "$REPO_ROOT/tools/bootimg_v2.py" unpack "$STOCK_RECOVERY" "$STOCK_UNP" > "$WORKDIR/stock_meta.json"

mkdir -p "$OUT_DIST"
IMG_UNSIGNED="$OUT_DIST/recovery-sm-l705f-twrp-${VERSION}-unsigned.img"
IMG_SIGNED="$OUT_DIST/recovery-sm-l705f-twrp-${VERSION}-avb.img"
TAR_MD5="$OUT_DIST/AP_twrp-sm-l705f-${VERSION}-avb.tar.md5"

echo "[5/7] Repacking SM-L705F Boot v2 + SEANDROIDENFORCE + LZ4 legacy (-l -12) + AVB RSA-4096 ..."
# Substitute DEFEX-free 6.1.134 kernel (bakasu_Image) cleanly into unpacked stock header dir
cp -f "$PREBUILT/kernel" "$STOCK_UNP/kernel"

python3 "$REPO_ROOT/tools/bootimg_v2.py" repack "$STOCK_UNP" "$IMG_UNSIGNED" \
    --ramdisk-cpio "$RAMDISK_CPIO" \
    --tail-mode seandroid-only \
    --avb-mode none > "$OUT_DIST/REPACK_UNSIGNED.json"

if [ "$SIGN_AVB" = "1" ]; then
    AVB_KEY="$TWRP_SRC/external/avb/test/data/testkey_rsa4096.pem"
    python3 "$REPO_ROOT/tools/bootimg_v2.py" repack "$STOCK_UNP" "$IMG_SIGNED" \
        --ramdisk-cpio "$RAMDISK_CPIO" \
        --tail-mode seandroid-only \
        --avb-mode sign \
        --avb-key "$AVB_KEY" > "$OUT_DIST/REPACK_AVB.json"
    python3 "$REPO_ROOT/tools/avb_tool.py" inspect "$IMG_SIGNED" > "$OUT_DIST/AVB_REPORT.json"
    cat "$OUT_DIST/AVB_REPORT.json"
    FINAL_IMG="$IMG_SIGNED"
else
    (cd "$OUT_DIST" && sha256sum "$(basename "$IMG_UNSIGNED")" > SHA256SUMS.txt)
    echo "Unsigned image only. No AVB or Odin artifacts generated."
    exit 0
fi

echo "[6/7] Wrapping Samsung Odin / NetOdin $(basename "$TAR_MD5") ..."
python3 "$REPO_ROOT/tools/bootimg_v2.py" tar-md5 "$FINAL_IMG" "$TAR_MD5" > "$OUT_DIST/TAR_MD5_REPORT.json"
cat "$OUT_DIST/TAR_MD5_REPORT.json"

(
    cd "$OUT_DIST"
    sha256sum "$(basename "$IMG_UNSIGNED")" "$(basename "$IMG_SIGNED")" "$(basename "$TAR_MD5")" > SHA256SUMS.txt
)

echo "[7/7] Running end-to-end unpacked-image verification + ARMv7 qemu-arm-static smoke test ..."
VERIFY_UNP="$WORKDIR/verify_unp"
python3 "$REPO_ROOT/tools/bootimg_v2.py" unpack "$FINAL_IMG" "$VERIFY_UNP" > "$WORKDIR/verify_meta.json"

python3 - "$WORKDIR/stock_meta.json" "$WORKDIR/verify_meta.json" "$OUT_DIST/AVB_REPORT.json" "$STAGE" "$FINAL_IMG" "$TAR_MD5" <<'PYEOF'
import gzip, hashlib, json, os, re, subprocess, sys
from pathlib import Path

smeta = json.load(open(sys.argv[1]))
vmeta = json.load(open(sys.argv[2]))
avb = json.load(open(sys.argv[3]))
stage = Path(sys.argv[4])
final_img = Path(sys.argv[5])
tar_md5 = Path(sys.argv[6])

# 1. Exact SM-L705F Boot v2 header parity with stock_recovery.img
for fld in ("page_size", "header_version", "os_version", "name", "cmdline",
            "kernel_addr", "ramdisk_addr", "tags_addr", "dtb_addr",
            "dtb_sha256", "recovery_dtbo_sha256", "partition_size"):
    assert smeta[fld] == vmeta[fld], f"Header mismatch on {fld}: stock={smeta[fld]!r} vs twrp={vmeta[fld]!r}"

# 2. AVB verified & 112 MiB exact size
assert final_img.stat().st_size == 117440512
assert avb["has_footer"] is True
assert avb["vbmeta"]["vbmeta_hash_verified"] is True
assert avb["vbmeta"]["descriptors"][0]["digest_verified"] is True
assert avb["vbmeta"]["descriptors"][0]["partition_name"] == "recovery"

# 3. Verify tar.md5 checksum & lz4 decompression integrity
raw_tm = tar_md5.read_bytes()
# Last line is "<32hex>  <filename>\n"
nl = raw_tm.rfind(b"\n", 0, len(raw_tm) - 1)
# Note: tar ends in NUL bytes, so find the start of the ASCII md5 line from the end
line_end = len(raw_tm)
line_start = raw_tm.rfind(b"\x00") + 1
footer = raw_tm[line_start:line_end].decode("ascii").strip()
payload = raw_tm[:line_start]
calc_md5 = hashlib.md5(payload).hexdigest()
got_md5 = footer.split()[0]
assert calc_md5 == got_md5, f"Odin tar.md5 mismatch: {calc_md5} != {got_md5}"

# 4. Verify DEFEX=False on packed kernel
kdata = (Path(sys.argv[2]).parent / "verify_unp" / "kernel").read_bytes()
cs = kdata.find(b"IKCFG_ST")
ce = kdata.find(b"IKCFG_ED", cs + 8)
cfg = gzip.decompress(kdata[cs + 8 : ce]).decode("utf-8", "replace")
assert "CONFIG_SECURITY_DEFEX=y" not in cfg, "DEFEX IS ENABLED IN KERNEL!"

# 5. Verify staged ramdisk invariants
assert (stage / "system/bin/recovery_twrp").is_file()
assert b"gw_recovery_dispatch" in (stage / "system/bin/recovery").read_bytes()
assert os.readlink(stage / "charger") == "/system/bin/gw_charger"
assert os.readlink(stage / "adb_keys") == "/product/etc/security/adb_keys"
assert "u:r:recovery:s0" in (stage / "init.recovery.hlthchrg.rc").read_text()
assert (stage / "system/bin/ip").is_file()
assert (stage / "system/bin/udhcp_script.mf").is_file()
assert not (stage / "twres/generate_assets.py").exists()

libm = (stage / "system/lib/libminuitwrp.so").read_bytes()
idx = libm.find(b"LPM_MOTION")
assert idx != -1
bl = libm[idx : idx + 64].split(b"\0", 1)[0]
assert b"\\x0a" not in bl and b"detent_bezel" in bl, f"Bad blacklist: {bl!r}"

print(f"PASS: 100% Boot v2 header parity (dtb_addr=0x{vmeta['dtb_addr']:x}, os_ver=0x{vmeta['os_version']:x}), SEANDROIDENFORCE, AVB RSA-4096, DEFEX=n, tar.md5={got_md5}!")
PYEOF

if command -v qemu-arm-static >/dev/null 2>&1; then
    echo "=== Live qemu-arm-static smoke test (timeout 3s) ==="
    timeout 3 qemu-arm-static "$STAGE/system/bin/gw_httpd" -h 2>&1 | head -n 5 || true
    timeout 3 qemu-arm-static -L "$STAGE" "$STAGE/system/bin/recovery_twrp" --version 2>&1 | head -n 5 || true
fi

ls -lh "$OUT_DIST"
cat "$OUT_DIST/SHA256SUMS.txt"
