#!/usr/bin/env bash
# GW-Advanced SM-L705F Wi-Fi Recovery Automated Build Pipeline (V0.8 / V0.9)
#
# Builds deterministic, offline-verified SM-L705F Wi-Fi Recovery candidate images
# from stock L705FXXS3BZF4 recovery.img without modifying kernel, DTB, or DTBO.
#
# Usage:
#   scripts/build_recovery.sh \
#     --stock <path/to/stock_recovery.img> \
#     --out <output_dir> \
#     [--version v0.9-rc1] \
#     [--avb-key <rsa4096.pem>] \
#     [--adb-key <adbkey.pub>] \
#     [--kernel <custom_Image>] \
#     [--sepolicy-mode enforcing|diag-permissive] \
#     [--insecure-adb-lab-only]

set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
STOCK_IMG=""
OUT_DIR=""
VERSION="v1.0-rc1"
AVB_KEY=""
ADB_KEY=""
KERNEL_OVERRIDE=""
SEPOLICY_MODE="enforcing"
INSECURE_ADB="0"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --stock) STOCK_IMG="$2"; shift 2 ;;
        --out) OUT_DIR="$2"; shift 2 ;;
        --version) VERSION="$2"; shift 2 ;;
        --avb-key) AVB_KEY="$2"; shift 2 ;;
        --adb-key) ADB_KEY="$2"; shift 2 ;;
        --kernel) KERNEL_OVERRIDE="$2"; shift 2 ;;
        --sepolicy-mode) SEPOLICY_MODE="$2"; shift 2 ;;
        --insecure-adb-lab-only) INSECURE_ADB="1"; shift ;;
        *) echo "Unknown arg: $1" >&2; exit 2 ;;
    esac
done

[[ -n "$STOCK_IMG" && -f "$STOCK_IMG" ]] || { echo "ERROR: --stock <recovery.img> is required" >&2; exit 2; }
[[ -n "$OUT_DIR" ]] || { echo "ERROR: --out <dir> is required" >&2; exit 2; }
mkdir -p "$OUT_DIR"
OUT_DIR="$(realpath "$OUT_DIR")"
STOCK_IMG="$(realpath "$STOCK_IMG")"

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

echo "=== GW-Advanced SM-L705F Recovery Build ($VERSION) ==="
echo "  Stock image   : $STOCK_IMG"
echo "  Output dir    : $OUT_DIR"
echo "  SELinux mode  : $SEPOLICY_MODE"
echo "  ADB secure    : $( [[ "$INSECURE_ADB" == "1" ]] && echo "0 (LAB-ONLY INSECURE)" || echo "1 (INTERACTIVE RSA + KEY_AUTH)" )"

# 1. Build native offline SELinux patcher (libsepol.a)
echo "[1/7] Building offline libsepol SELinux patcher..."
SEPOL_BIN="$WORK/sepolicy_patch"
gcc -O2 -Wall -Wextra -o "$SEPOL_BIN" "$ROOT/tools/sepolicy_patch.c" /usr/lib/x86_64-linux-gnu/libsepol.a

# 2. Cross-compile 32-bit ARMv7 static gw_ui and gw_httpd with matching version string
echo "[2/7] Cross-compiling static ARMv7 gw_ui & gw_httpd ($VERSION)..."
make -C "$ROOT/recovery/ui" clean target GW_VERSION="$VERSION" >/dev/null
GW_UI_BIN="$ROOT/recovery/ui/build/gw_ui"
file "$GW_UI_BIN" | grep -q "ELF 32-bit LSB executable, ARM" || { echo "ERROR: gw_ui wrong ELF ABI" >&2; exit 1; }

make -C "$ROOT/recovery/web" clean target GW_VERSION="$VERSION" >/dev/null
GW_HTTPD_BIN="$ROOT/recovery/web/build/gw_httpd"
file "$GW_HTTPD_BIN" | grep -q "ELF 32-bit LSB executable, ARM" || { echo "ERROR: gw_httpd wrong ELF ABI" >&2; exit 1; }

# 3. Unpack stock recovery.img
echo "[3/7] Unpacking stock SM-L705F recovery.img..."
UNP="$WORK/unpacked"
python3 "$ROOT/tools/bootimg_v2.py" unpack "$STOCK_IMG" "$UNP" > "$WORK/stock_header.json"

# 4. Extract prop.default & sepolicy directly from CPIO
echo "[4/7] Patching prop.default and SELinux binary policy offline..."
python3 - "$UNP/ramdisk.cpio" "$WORK" "$ROOT" <<'PY'
import sys, os
sys.path.insert(0, os.path.join(sys.argv[3], "tools"))
import bootimg_v2
entries = bootimg_v2.read_cpio_newc(open(sys.argv[1], "rb").read())
for name in ("prop.default", "sepolicy"):
    assert name in entries, f"Missing {name} in stock recovery ramdisk"
    open(os.path.join(sys.argv[2], name), "wb").write(entries[name].data)
PY

# Patch prop.default (keep ro.adb.secure=1 unless explicit lab flag)
cp "$WORK/prop.default" "$WORK/prop.default.patched"
sed -i \
    -e 's/^ro\.secure=1/ro.secure=0/' \
    -e 's/^ro\.debuggable=0/ro.debuggable=1/' \
    "$WORK/prop.default.patched"
if [[ "$INSECURE_ADB" == "1" ]]; then
    echo "  WARN: stock SM-L705F adbd defaults auth_required=1 in binary; --insecure-adb-lab-only may NOT disable key auth."
    sed -i -e 's/^ro\.adb\.secure=1/ro.adb.secure=0/' "$WORK/prop.default.patched"
fi

if [[ -z "$KERNEL_OVERRIDE" ]]; then
    echo "  NOTE (P1-1 DEFEX): stock kernel has CONFIG_SECURITY_DEFEX=y and stock dpolicy is preserved."
    echo "        On first real-device boot, check 'dmesg | grep -i defex'; if custom binaries are blocked,"
    echo "        rebuild with --kernel <defex-free-6.1.134-Image>."
fi

# Patch SELinux binary policy offline
"$SEPOL_BIN" "$WORK/sepolicy" "$ROOT/recovery/sepolicy/rules.conf" "$WORK/sepolicy.patched" --strict
if [[ "$SEPOLICY_MODE" == "diag-permissive" ]]; then
    "$SEPOL_BIN" "$WORK/sepolicy.patched" "$ROOT/recovery/sepolicy/rules_diag_permissive.conf" "$WORK/sepolicy.patched2" --strict
    mv "$WORK/sepolicy.patched2" "$WORK/sepolicy.patched"
fi
seinfo "$WORK/sepolicy.patched" > "$WORK/seinfo_patched.txt"

# 5. Deterministic in-memory CPIO patch (preserves all 677 stock entries' uid/gid/mode)
echo "[5/7] Applying SM-L705F Wi-Fi Recovery overlay to ramdisk CPIO..."
python3 - "$ROOT" "$WORK" "$GW_UI_BIN" "$GW_HTTPD_BIN" "$ADB_KEY" <<'PY'
import json, os, sys
root, work, gw_ui, gw_httpd, adb_key = sys.argv[1:6]
ops = [
    {"op": "add", "dst": "system/etc/init/gw_recovery.rc", "src": f"{root}/recovery/rootdir/gw_recovery.rc", "mode": "0644"},
    {"op": "add", "dst": "system/bin/gw_wifiadb.sh", "src": f"{root}/recovery/wifi/gw_wifiadb.sh", "mode": "0755"},
    {"op": "add", "dst": "system/bin/gw_udhcp.sh", "src": f"{root}/recovery/wifi/gw_udhcp.sh", "mode": "0755"},
    {"op": "add", "dst": "system/bin/gw_powerd.sh", "src": f"{root}/recovery/power/gw_powerd.sh", "mode": "0755"},
    {"op": "add", "dst": "system/bin/gw_ui", "src": gw_ui, "mode": "0755"},
    {"op": "add", "dst": "system/bin/gw_httpd", "src": gw_httpd, "mode": "0755"},
    {"op": "add", "dst": "vendor/etc/wifi/gw_ap.conf", "src": f"{root}/recovery/wifi/gw_ap.conf", "mode": "0644"},
    {"op": "add", "dst": "vendor/etc/wifi/gw_dhcpd.conf", "src": f"{root}/recovery/wifi/gw_dhcpd.conf", "mode": "0644"},
    {"op": "add", "dst": "prop.default", "src": f"{work}/prop.default.patched", "mode": "0644"},
    {"op": "add", "dst": "sepolicy", "src": f"{work}/sepolicy.patched", "mode": "0644"},
]
if adb_key and os.path.isfile(adb_key):
    # P0-2: Place build-time key directly at /product/etc/security/adb_keys (symlink target of /adb_keys)
    ops.append({"op": "add", "dst": "product/etc/security/adb_keys", "src": adb_key, "mode": "0644"})
open(f"{work}/cpio_ops.json", "w").write(json.dumps(ops, indent=2))
PY

python3 "$ROOT/tools/bootimg_v2.py" cpio-patch "$UNP/ramdisk.cpio" "$WORK/ramdisk.patched.cpio" --ops-json "$WORK/cpio_ops.json" > "$WORK/cpio_patch_report.json"

# 6. Repack unsigned and AVB-signed 112 MiB candidate images
echo "[6/7] Repacking 112 MiB SM-L705F recovery candidate images..."
KERNEL_ARG=()
if [[ -n "$KERNEL_OVERRIDE" ]]; then
    KERNEL_ARG=(--kernel "$KERNEL_OVERRIDE")
fi

OUT_UNSIGN="$OUT_DIR/recovery-sm-l705f-${VERSION}-unsigned.img"
python3 "$ROOT/tools/bootimg_v2.py" repack "$UNP" "$OUT_UNSIGN" \
    --ramdisk-cpio "$WORK/ramdisk.patched.cpio" \
    --tail-mode seandroid-only \
    --avb-mode none \
    "${KERNEL_ARG[@]}" > "$WORK/repack_unsigned.json"

KEY_KIND="user_key"
if [[ -z "$AVB_KEY" ]]; then
    KEY_KIND="ephemeral_test_key"
    AVB_KEY="$WORK/ephemeral_avb_test.pem"
    python3 "$ROOT/tools/avb_tool.py" gen-test-key "$AVB_KEY" >/dev/null
    OUT_AVB="$OUT_DIR/recovery-sm-l705f-${VERSION}-avb-testkey.img"
else
    OUT_AVB="$OUT_DIR/recovery-sm-l705f-${VERSION}-avb-signed.img"
fi

python3 "$ROOT/tools/bootimg_v2.py" repack "$UNP" "$OUT_AVB" \
    --ramdisk-cpio "$WORK/ramdisk.patched.cpio" \
    --tail-mode seandroid-only \
    --avb-mode sign \
    --avb-key "$AVB_KEY" \
    "${KERNEL_ARG[@]}" > "$WORK/repack_avb.json"

OUT_TAR="$OUT_DIR/AP_recovery-sm-l705f-${VERSION}-avb.tar.md5"
python3 "$ROOT/tools/bootimg_v2.py" tar-md5 "$OUT_AVB" "$OUT_TAR" > "$WORK/tar_md5.json"

# 7. Generate diff reports, AVB audit, SHA256SUMS, and build manifest
echo "[7/7] Generating diff report, AVB audit, and SHA256SUMS..."
python3 "$ROOT/tools/bootimg_v2.py" diff "$STOCK_IMG" "$OUT_UNSIGN" > "$OUT_DIR/DIFF_REPORT.json"
python3 "$ROOT/tools/avb_tool.py" inspect "$OUT_AVB" > "$OUT_DIR/AVB_REPORT.json"

python3 - "$OUT_DIR" "$WORK" "$VERSION" "$SEPOLICY_MODE" "$KEY_KIND" "$INSECURE_ADB" "$ROOT" <<'PY'
import json, os, platform, subprocess, sys

out_dir, work, version, sepol_mode, key_kind, insec, root = sys.argv[1:8]
diff = json.load(open(f"{out_dir}/DIFF_REPORT.json"))
avb = json.load(open(f"{out_dir}/AVB_REPORT.json"))
rep_u = json.load(open(f"{work}/repack_unsigned.json"))
rep_a = json.load(open(f"{work}/repack_avb.json"))
tar_m = json.load(open(f"{work}/tar_md5.json"))

assert diff["size_match"] is True, "Partition size mismatch!"
assert diff["header_version_match"] is True, "Header version mismatch!"
assert diff["page_size_match"] is True, "Page size mismatch!"
assert diff["dtb_identical"] is True, "DTB modified!"
assert diff["recovery_dtbo_identical"] is True, "recovery_dtbo modified!"
assert diff["ramdisk_removed"] == [], f"Unexpected removed stock files: {diff['ramdisk_removed']}"
assert avb["vbmeta"]["vbmeta_hash_verified"] is True, "AVB VBMeta hash failed!"
assert avb["vbmeta"]["descriptors"][0]["digest_verified"] is True, "AVB recovery digest failed!"

avb["file"] = os.path.basename(avb["file"])
open(f"{out_dir}/AVB_REPORT.json", "w").write(json.dumps(avb, indent=2) + "\n")

try:
    git_rev = subprocess.check_output(["git", "-C", root, "rev-parse", "--short", "HEAD"], text=True, stderr=subprocess.DEVNULL).strip()
    git_dirty = subprocess.check_output(["git", "-C", root, "status", "--porcelain"], text=True, stderr=subprocess.DEVNULL).strip()
    if git_dirty:
        git_rev += "-dirty"
except Exception:
    git_rev = "nogit"
manifest = {
    "project": "GW-Advanced SM-L705F Wi-Fi Recovery",
    "version": version,
    "git_commit": git_rev,
    "device_verified": False,
    "status": "OFFLINE_CANDIDATE_UNVERIFIED_ON_HARDWARE",
    "build_env": {
        "os": platform.platform(),
        "python": platform.python_version(),
        "gcc": subprocess.check_output(["gcc", "--version"], text=True).splitlines()[0],
        "arm_gcc": subprocess.check_output(["arm-linux-gnueabihf-gcc", "--version"], text=True).splitlines()[0],
        "lz4": subprocess.check_output(["lz4", "--version"], text=True).strip(),
    },
    "options": {
        "sepolicy_mode": sepol_mode,
        "adb_secure": (insec != "1"),
        "avb_key_kind": key_kind,
    },
    "artifacts": {
        "unsigned_img": {"file": os.path.basename(rep_u["output"]), "bytes": rep_u["output_size"], "sha256": rep_u["output_sha256"]},
        "avb_img": {"file": os.path.basename(rep_a["output"]), "bytes": rep_a["output_size"], "sha256": rep_a["output_sha256"]},
        "odin_tar_md5": {"file": os.path.basename(tar_m["tar_md5"]), "bytes": tar_m["bytes"], "sha256": tar_m["sha256"], "odin_md5": tar_m["odin_md5"]},
    },
    "invariants": {
        "kernel_identical_to_stock": diff["kernel_identical"],
        "dtb_identical_to_stock": diff["dtb_identical"],
        "recovery_dtbo_identical_to_stock": diff["recovery_dtbo_identical"],
        "free_headroom_mib": round(rep_u["free_headroom_bytes"] / 1048576, 2),
        "ramdisk_delta_bytes": diff["ramdisk_delta_bytes"],
    },
}
open(f"{out_dir}/BUILD_MANIFEST.json", "w").write(json.dumps(manifest, indent=2) + "\n")

md = [
    f"# SM-L705F Stock vs Candidate Recovery Diff Report (`{version}`)",
    "",
    "> **WARNING**: Offline-built candidate ONLY. **NOT verified on physical SM-L705F hardware.**",
    "",
    "## Binary Invariants",
    f"- Stock `recovery.img` SHA256: `{diff['stock_sha256']}`",
    f"- Candidate Unsigned SHA256: `{rep_u['output_sha256']}` ({rep_u['output_size']} B)",
    f"- Candidate AVB-Signed SHA256: `{rep_a['output_sha256']}` ({rep_a['output_size']} B, `{key_kind}`)",
    f"- Partition Size Exact Match (112 MiB): `{diff['size_match']}`",
    f"- Boot Header v2 / Page Size 2048 Match: `{diff['header_version_match']}` / `{diff['page_size_match']}`",
    f"- Kernel Byte-Identical to Stock: `{diff['kernel_identical']}`",
    f"- DTB Byte-Identical to Stock: `{diff['dtb_identical']}`",
    f"- Recovery DTBO Byte-Identical to Stock: `{diff['recovery_dtbo_identical']}`",
    f"- Ramdisk LZ4 Delta: `{diff['ramdisk_delta_bytes']:+d} B` (Free partition headroom: `{rep_u['free_headroom_bytes']/1048576:.2f} MiB`)",
    f"- Stock Files Removed: `{len(diff['ramdisk_removed'])}` (zero stock binaries/configs deleted)",
    "",
    "## Added Ramdisk Files",
    "| Path | Mode | Size (B) |",
    "|---|---|---:|",
]
for a in diff["ramdisk_added"]:
    md.append(f"| `{a['path']}` | `{a['mode']}` | {a['size']} |")
md.extend([
    "",
    "## Modified Stock Ramdisk Files",
    "| Path | Stock Size (B) | Candidate Size (B) | Mode |",
    "|---|---:|---:|---|",
])
for m in diff["ramdisk_modified"]:
    md.append(f"| `{m['path']}` | {m['stock_size']} | {m['mod_size']} | `{m['mod_mode']}` |")
open(f"{out_dir}/DIFF_REPORT.md", "w").write("\n".join(md) + "\n")
PY

(cd "$OUT_DIR" && sha256sum *.img *.tar.md5 > SHA256SUMS.txt)
echo "=== Build Complete ==="
cat "$OUT_DIR/SHA256SUMS.txt"
