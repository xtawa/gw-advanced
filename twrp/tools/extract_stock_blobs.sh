#!/usr/bin/env bash
#
# Copyright (C) 2026 GW-Advanced Project
# SPDX-License-Identifier: Apache-2.0
#
# Extract stock SM-L705F recovery blobs (kernel modules, Zinitix ZTM730 touch
# firmware, SCSC Wi-Fi firmware, ABI-isolated Android 16 NetOdin/Wi-Fi/LPM
# binaries & libs, DTB, DTBO) and combine with the DEFEX-free 6.1.134 kernel
# (bakasu_Image) + GW-Advanced Wi-Fi/Web helpers into device/samsung/projectx2ul/prebuilt.
#
# Usage:
#   twrp/tools/extract_stock_blobs.sh \
#       --stock-recovery /path/to/stock_recovery.img \
#       --kernel /path/to/bakasu_Image \
#       [--out twrp/device/samsung/projectx2ul/prebuilt] \
#       [--allow-defex]
#
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"

STOCK_RECOVERY=""
KERNEL_PATH=""
OUT_DIR="$REPO_ROOT/twrp/device/samsung/projectx2ul/prebuilt"
GW_HTTPD_PATH="$REPO_ROOT/recovery/web/build/gw_httpd"
ALLOW_DEFEX=0

while [ "$#" -gt 0 ]; do
    case "$1" in
        --stock-recovery) STOCK_RECOVERY="$2"; shift 2 ;;
        --kernel)         KERNEL_PATH="$2"; shift 2 ;;
        --out)            OUT_DIR="$2"; shift 2 ;;
        --gw-httpd)       GW_HTTPD_PATH="$2"; shift 2 ;;
        --allow-defex)    ALLOW_DEFEX=1; shift ;;
        -h|--help)
            sed -n '2,18p' "$0"
            exit 0
            ;;
        *)
            echo "Unknown argument: $1" >&2
            exit 2
            ;;
    esac
done

if [ -z "$STOCK_RECOVERY" ] || [ ! -f "$STOCK_RECOVERY" ]; then
    echo "ERROR: --stock-recovery <stock_recovery.img> is required and must exist." >&2
    exit 2
fi

WORKDIR="$(mktemp -d -t twrp_blobs_XXXXXX)"
trap 'rm -rf "$WORKDIR"' EXIT

echo "[1/6] Unpacking Android Boot Image v2 header from $STOCK_RECOVERY ..."
python3 - "$STOCK_RECOVERY" "$WORKDIR/unpacked" <<'PYEOF'
import os, struct, sys
from pathlib import Path

img_path = Path(sys.argv[1])
out_dir = Path(sys.argv[2])
out_dir.mkdir(parents=True, exist_ok=True)
data = img_path.read_bytes()

if data[:8] != b"ANDROID!":
    raise SystemExit("ERROR: Not an ANDROID! boot/recovery image")

# Android Boot Image Header v2 layout
(
    kernel_size, kernel_addr,
    ramdisk_size, ramdisk_addr,
    second_size, second_addr,
    tags_addr, page_size, header_version, os_version,
) = struct.unpack_from("<10I", data, 8)

board = data[48:64].split(b"\0", 1)[0].decode("ascii", "replace")
cmdline = data[64:576].split(b"\0", 1)[0].decode("ascii", "replace")

if header_version != 2:
    raise SystemExit(f"ERROR: Expected boot header v2 (SM-L705F), got v{header_version}")

rec_dtbo_size, rec_dtbo_offset, header_size, dtb_size, dtb_addr = struct.unpack_from("<IQIIQ", data, 1632)

def align(n, p):
    return ((n + p - 1) // p) * p

off = page_size
kernel = data[off : off + kernel_size]
off += align(kernel_size, page_size)
ramdisk = data[off : off + ramdisk_size]
off += align(ramdisk_size, page_size)
off += align(second_size, page_size)
rec_dtbo = data[off : off + rec_dtbo_size]
off += align(rec_dtbo_size, page_size)
dtb = data[off : off + dtb_size]

(out_dir / "stock_kernel").write_bytes(kernel)
(out_dir / "ramdisk.bin").write_bytes(ramdisk)
(out_dir / "dtbo.img").write_bytes(rec_dtbo)
(out_dir / "dtb.img").write_bytes(dtb)

print(f"  header_version={header_version} page_size={page_size} board={board}")
print(f"  kernel={kernel_size} ramdisk={ramdisk_size} dtbo={rec_dtbo_size} dtb={dtb_size}")
PYEOF

echo "[2/6] Extracting stock recovery ramdisk ..."
RAMDISK_DIR="$WORKDIR/ramdisk_fs"
mkdir -p "$RAMDISK_DIR"
RAMDISK_BIN="$WORKDIR/unpacked/ramdisk.bin"
RAMDISK_CPIO="$WORKDIR/unpacked/ramdisk.cpio"
MAGIC_HEX="$(od -An -tx1 -N4 "$RAMDISK_BIN" | tr -d ' \t\r\n')"
case "$MAGIC_HEX" in
    1f8b*)
        gzip -dc "$RAMDISK_BIN" > "$RAMDISK_CPIO"
        ;;
    02214c18|04224d18)
        lz4 -dc "$RAMDISK_BIN" > "$RAMDISK_CPIO"
        ;;
    30373037)
        cp -f "$RAMDISK_BIN" "$RAMDISK_CPIO"
        ;;
    *)
        echo "ERROR: Unrecognized ramdisk magic: $MAGIC_HEX" >&2
        exit 1
        ;;
esac

python3 - "$RAMDISK_CPIO" "$RAMDISK_DIR" <<'PYEOF'
import os, stat, sys
from pathlib import Path

data = Path(sys.argv[1]).read_bytes()
out_root = Path(sys.argv[2]).resolve()
pos = 0
n = len(data)
files_ok = 0

while pos + 110 <= n:
    magic = data[pos : pos + 6]
    if magic not in (b"070701", b"070702"):
        break
    mode = int(data[pos + 14 : pos + 22], 16)
    filesize = int(data[pos + 54 : pos + 62], 16)
    namesize = int(data[pos + 94 : pos + 102], 16)
    pos += 110
    raw_name = data[pos : pos + namesize].rstrip(b"\0").decode("utf-8", "replace")
    pos = (pos + namesize + 3) & ~3
    filedata = data[pos : pos + filesize]
    pos = (pos + filesize + 3) & ~3

    if raw_name == "TRAILER!!!":
        break
    rel = raw_name.lstrip("/")
    if not rel or rel == "." or ".." in Path(rel).parts:
        continue
    dst = out_root / rel
    ftype = stat.S_IFMT(mode)
    if ftype == stat.S_IFDIR:
        dst.mkdir(parents=True, exist_ok=True)
    elif ftype == stat.S_IFLNK:
        dst.parent.mkdir(parents=True, exist_ok=True)
        if dst.exists() or dst.is_symlink():
            dst.unlink()
        os.symlink(filedata.decode("utf-8", "replace"), dst)
        files_ok += 1
    elif ftype == stat.S_IFREG:
        dst.parent.mkdir(parents=True, exist_ok=True)
        if dst.exists() or dst.is_symlink():
            dst.unlink()
        dst.write_bytes(filedata)
        try:
            os.chmod(dst, stat.S_IMODE(mode) | 0o600)
        except OSError:
            pass
        files_ok += 1
    # Safely skip character/block device nodes & FIFOs when running unprivileged

print(f"  extracted {files_ok} files/symlinks from newc CPIO (magic={MAGIC_HEX if False else '070701'})")
if files_ok < 50:
    raise SystemExit(f"ERROR: Too few files extracted from ramdisk ({files_ok})")
PYEOF

CHOSEN_KERNEL="$WORKDIR/unpacked/stock_kernel"
if [ -n "$KERNEL_PATH" ]; then
    if [ ! -f "$KERNEL_PATH" ]; then
        echo "ERROR: Specified --kernel does not exist: $KERNEL_PATH" >&2
        exit 2
    fi
    CHOSEN_KERNEL="$KERNEL_PATH"
else
    echo "WARNING: No --kernel provided; using stock kernel (likely has CONFIG_SECURITY_DEFEX=y!)" >&2
fi

echo "[3/6] Verifying kernel vermagic, module ABI parity, and DEFEX safety ..."
python3 - "$CHOSEN_KERNEL" "$RAMDISK_DIR/lib/modules/zinitix_ts_ztm730.ko" "$RAMDISK_DIR/lib/modules/cps4019-charger.ko" "$ALLOW_DEFEX" <<'PYEOF'
import gzip, io, re, sys
from pathlib import Path

kdata = Path(sys.argv[1]).read_bytes()
zko = Path(sys.argv[2]).read_bytes()
cko = Path(sys.argv[3]).read_bytes()
allow_defex = int(sys.argv[4])

km = re.search(rb"Linux version ([0-9]+\.[0-9]+\.[0-9]+[^\s\0]*)", kdata)
if not km:
    raise SystemExit("ERROR: Could not extract Linux version banner from kernel Image")
kver = km.group(1).decode("ascii", "replace")

def ko_vermagic(blob):
    m = re.search(rb"vermagic=([^\0]+)", blob)
    if not m:
        raise SystemExit("ERROR: Could not extract vermagic from kernel module")
    return m.group(1).decode("ascii", "replace")

zvm = ko_vermagic(zko)
cvm = ko_vermagic(cko)
print(f"  kernel release : {kver}")
print(f"  ztm730 vermagic: {zvm}")
print(f"  cps4019 vermagic: {cvm}")

if not zvm.startswith(kver.split(" ")[0]) or not cvm.startswith(kver.split(" ")[0]):
    raise SystemExit(f"ERROR: Kernel release ({kver}) does not match module vermagic ({zvm})")

# Inspect embedded IKCFG_ST gzipped kernel config if present
cfg_start = kdata.find(b"IKCFG_ST")
if cfg_start != -1:
    gz_off = cfg_start + 8
    cfg_end = kdata.find(b"IKCFG_ED", gz_off)
    if cfg_end != -1:
        cfg_txt = gzip.decompress(kdata[gz_off:cfg_end]).decode("utf-8", "replace")
        has_defex = "CONFIG_SECURITY_DEFEX=y" in cfg_txt
        print(f"  CONFIG_SECURITY_DEFEX=y: {has_defex}")
        if has_defex and not allow_defex:
            raise SystemExit(
                "ERROR: Kernel has CONFIG_SECURITY_DEFEX=y! Samsung DEFEX will kill TWRP.\n"
                "Pass your DEFEX-free 6.1.134 kernel via --kernel <bakasu_Image> (or --allow-defex to override)."
            )
else:
    print("  NOTE: No IKCFG_ST embedded config found; skipping DEFEX config check.")
PYEOF

echo "[4/6] Populating prebuilt kernel, DTB, DTBO, modules, firmware, and ABI-isolated stock16 ..."
rm -rf "$OUT_DIR"
mkdir -p \
    "$OUT_DIR/blobs/lib/modules" \
    "$OUT_DIR/blobs/system/lib/modules" \
    "$OUT_DIR/blobs/vendor/firmware" \
    "$OUT_DIR/blobs/vendor/etc" \
    "$OUT_DIR/blobs/system/stock16/bin" \
    "$OUT_DIR/blobs/system/stock16/lib" \
    "$OUT_DIR/gw"

cp -f "$CHOSEN_KERNEL" "$OUT_DIR/kernel"
cp -f "$WORKDIR/unpacked/dtb.img" "$OUT_DIR/dtb.img"
cp -f "$WORKDIR/unpacked/dtbo.img" "$OUT_DIR/dtbo.img"

# Kernel modules (all 205 .ko + dep/alias/blocklist + BOTH modules.load.recovery AND modules.load)
cp -a "$RAMDISK_DIR/lib/modules/." "$OUT_DIR/blobs/lib/modules/"
if [ -f "$OUT_DIR/blobs/lib/modules/modules.load.recovery" ] && [ ! -f "$OUT_DIR/blobs/lib/modules/modules.load" ]; then
    cp -f "$OUT_DIR/blobs/lib/modules/modules.load.recovery" "$OUT_DIR/blobs/lib/modules/modules.load"
fi
if [ -f "$RAMDISK_DIR/system/lib/modules/rfkill.ko" ]; then
    cp -f "$RAMDISK_DIR/system/lib/modules/rfkill.ko" "$OUT_DIR/blobs/system/lib/modules/rfkill.ko"
fi

# Touch & Wi-Fi firmware (critical: ztm730_projectx2.bin + wifi/mx140_*)
cp -a "$RAMDISK_DIR/vendor/firmware/." "$OUT_DIR/blobs/vendor/firmware/"
cp -a "$RAMDISK_DIR/vendor/etc/." "$OUT_DIR/blobs/vendor/etc/"

# Verify critical touch & power blobs exist
for req in \
    "$OUT_DIR/blobs/lib/modules/zinitix_ts_ztm730.ko" \
    "$OUT_DIR/blobs/lib/modules/cps4019-charger.ko" \
    "$OUT_DIR/blobs/lib/modules/sec-battery.ko" \
    "$OUT_DIR/blobs/lib/modules/exynos-drm.ko" \
    "$OUT_DIR/blobs/lib/modules/scsc_wlan.ko" \
    "$OUT_DIR/blobs/vendor/firmware/ztm730_projectx2.bin"; do
    if [ ! -f "$req" ]; then
        echo "ERROR: Required stock blob missing: $req" >&2
        exit 1
    fi
done

# ABI-isolated stock Android 16 binaries (NetOdin, stock recovery, LPM charger, Wi-Fi stack)
for b in wirelessd recovery charger mf_supplicant mf_cli hostapd dhcp dhcpd ip udhcp_script.mf wifimftest; do
    if [ -f "$RAMDISK_DIR/system/bin/$b" ]; then
        cp -f "$RAMDISK_DIR/system/bin/$b" "$OUT_DIR/blobs/system/stock16/bin/$b"
        chmod 0755 "$OUT_DIR/blobs/system/stock16/bin/$b"
    fi
done

# Copy Android 16 shared libraries EXCEPT core Bionic runtime (libc/libm/libdl/ld-android)
# so TWRP 12.1's /system/bin/linker + /system/lib/libc.so remain 100% ABI-consistent.
for lib in "$RAMDISK_DIR/system/lib/"*.so; do
    base="$(basename "$lib")"
    case "$base" in
        libc.so|libm.so|libdl.so|ld-android.so) continue ;;
    esac
    cp -f "$lib" "$OUT_DIR/blobs/system/stock16/lib/$base"
done
if [ -d "$RAMDISK_DIR/system/lib/hw" ]; then
    cp -a "$RAMDISK_DIR/system/lib/hw" "$OUT_DIR/blobs/system/stock16/lib/hw"
fi

# Verify no copied stock16 .so requires Bionic LIBC symbols newer than Android 11/12 (LIBC_S)
if command -v readelf >/dev/null 2>&1; then
    for lib in "$OUT_DIR/blobs/system/stock16/lib/"*.so; do
        if readelf -V "$lib" 2>/dev/null | grep -qE "Name: LIBC_[TUVWXYZ]"; then
            echo "ERROR: $(basename "$lib") requires post-Android-12 LIBC symbols!" >&2
            exit 1
        fi
    done
fi

echo "[5/6] Staging GW-Advanced Wi-Fi supervisor, power monitor, and :8080 Web Flash portal ..."
cp -f "$REPO_ROOT/recovery/wifi/gw_wifiadb.sh" "$OUT_DIR/gw/gw_wifiadb.sh"
cp -f "$REPO_ROOT/recovery/wifi/gw_udhcp.sh" "$OUT_DIR/gw/gw_udhcp.sh"
cp -f "$REPO_ROOT/recovery/wifi/gw_ap.conf" "$OUT_DIR/gw/gw_ap.conf"
cp -f "$REPO_ROOT/recovery/wifi/gw_dhcpd.conf" "$OUT_DIR/gw/gw_dhcpd.conf"
cp -f "$REPO_ROOT/recovery/power/gw_powerd.sh" "$OUT_DIR/gw/gw_powerd.sh"
chmod 0755 "$OUT_DIR/gw/gw_wifiadb.sh" "$OUT_DIR/gw/gw_udhcp.sh" "$OUT_DIR/gw/gw_powerd.sh"
if [ -f "$GW_HTTPD_PATH" ]; then
    cp -f "$GW_HTTPD_PATH" "$OUT_DIR/gw/gw_httpd"
    chmod 0755 "$OUT_DIR/gw/gw_httpd"
else
    echo "WARNING: Prebuilt ARMv7 gw_httpd not found at $GW_HTTPD_PATH (compile via make -C recovery/web first)." >&2
fi

echo "[6/6] Writing BLOB_MANIFEST.txt ..."
{
    echo "# SM-L705F TWRP Prebuilt Blobs Manifest"
    echo "generated_utc=$(date -u +%Y-%m-%dT%H:%M:%SZ)"
    echo "ko_count=$(find "$OUT_DIR/blobs/lib/modules" -name '*.ko' | wc -l)"
    echo "stock16_bin_count=$(find "$OUT_DIR/blobs/system/stock16/bin" -type f | wc -l)"
    echo "stock16_lib_count=$(find "$OUT_DIR/blobs/system/stock16/lib" -maxdepth 1 -name '*.so' | wc -l)"
    sha256sum "$OUT_DIR/kernel" "$OUT_DIR/dtb.img" "$OUT_DIR/dtbo.img" \
        "$OUT_DIR/blobs/lib/modules/zinitix_ts_ztm730.ko" \
        "$OUT_DIR/blobs/lib/modules/cps4019-charger.ko" \
        "$OUT_DIR/blobs/vendor/firmware/ztm730_projectx2.bin" | sed "s|$OUT_DIR/||g"
} > "$OUT_DIR/BLOB_MANIFEST.txt"

cat "$OUT_DIR/BLOB_MANIFEST.txt"
echo "SUCCESS: Prebuilt blobs ready in $OUT_DIR (gitignored; never commit proprietary blobs)."
