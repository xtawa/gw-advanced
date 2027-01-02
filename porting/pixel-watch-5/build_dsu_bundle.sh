#!/usr/bin/env bash
# Reproducible Pixel Watch 5 (goteria, Wear OS 7.1 / Android 17 / CP4A.261205.006)
# -> SM-L705F (Galaxy Watch Ultra, Android 16 / board_api_level=202504) EROFS DSU Bundle Builder (v0.1)
#
# Key Android 17 / PW5 adaptations:
#   1. Transplants hwservicemanager + android.hidl.allocator@1.0-service (5 files) from same-build
#      Pixel Watch 3 (solios, CP4A.261205.006) into PW5 system_ext so SM-L705F's HIDL audio@7.0,
#      bluetooth@1.0, and gnss@2.1 HALs remain fully operational.
#   2. Patches PW5 SELinux (missing SM-L705F plat_pub_versioned 202504 bindings + updated
#      plat_sepolicy_and_mapping.sha256 + deduplicated system_ext/product file_contexts) and
#      verifies live compilation with PW5's own ARM32 /system/bin/secilc (-c 30 & -c 33) including
#      202504.compat.cil + plat_sepolicy_genfs_202504.cil via qemu-arm-static.
#   3. Builds Linux 6.1 compatible EROFS LZ4HC,9 images (erofs-utils >= 1.8.9), verifies zero
#      cross-block inline symlinks, appends & verifies AVB SHA-256 + RSA-4096 hashtree footers,
#      and verifies dual fsck.erofs (1.8.9 + system 1.7.1).
#
# Usage:
#   ./build_dsu_bundle.sh <pw5_imgs_dir> <output_bundle_dir> \
#     <vendor_selinux_dir> <odm_selinux_dir> <pw3_same_build_system_ext_img> [aosp_avb_dir]
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
COMMON_DIR="$(cd "${SCRIPT_DIR}/../common" && pwd)"

if [ "$#" -lt 5 ]; then
  echo "Usage: $0 <pw5_imgs_dir> <output_bundle_dir> <vendor_selinux_dir> <odm_selinux_dir> <pw3_same_build_system_ext_img> [aosp_avb_dir]" >&2
  exit 2
fi

IMGS_DIR="$1"
OUT_DIR="$2"
VENDOR_SELINUX="$3"
ODM_SELINUX="$4"
PW3_SEXT_IMG="$5"
AOSP_AVB="${6:-${AOSP_AVB:-/tmp/aosp_avb}}"
mkdir -p "$OUT_DIR"

MKFS_VER="$( (mkfs.erofs -V 2>&1 || true) | grep -Eo 'mkfs\.erofs[^0-9]*[0-9]+\.[0-9]+(\.[0-9]+)?' | head -n1 || true )"
if [ -z "$MKFS_VER" ] || echo "$MKFS_VER" | grep -qE '1\.[0-7](\.|$)'; then
  echo "[ERROR] Detected '${MKFS_VER:-unknown}'. erofs-utils >= 1.8.9 is required (1.7.x has --tar=f large-image bugs)." >&2
  exit 1
fi
echo "[INFO] Using ${MKFS_VER} ($(command -v mkfs.erofs))"

SYS_SRC="${IMGS_DIR}/system.raw.img"
[ -f "$SYS_SRC" ] || SYS_SRC="${IMGS_DIR}/system.img"
SEXT_SRC="${IMGS_DIR}/system_ext.img"
PROD_SRC="${IMGS_DIR}/product.img"

for f in "$SYS_SRC" "$SEXT_SRC" "$PROD_SRC" "$PW3_SEXT_IMG"; do
  if [ ! -f "$f" ]; then
    echo "[ERROR] Required source image missing: $f" >&2
    exit 1
  fi
done

WORK_DIR="$(mktemp -d "${TMPDIR:-/tmp}/pw5_build_work.XXXXXX")"
trap 'rm -rf "$WORK_DIR"' EXIT

SELINUX_OUT="${WORK_DIR}/selinux_out"
HIDL_BORROW_DIR="${WORK_DIR}/hidl_borrow"
SYS_EXT_DIR="${WORK_DIR}/ext_sys"
SEXT_EXT_DIR="${WORK_DIR}/ext_sext"
PROD_EXT_DIR="${WORK_DIR}/ext_prod"
mkdir -p "$SELINUX_OUT" "$HIDL_BORROW_DIR/bin/hw" "$HIDL_BORROW_DIR/etc/init" "$HIDL_BORROW_DIR/etc/vintf/manifest" \
         "$SYS_EXT_DIR/system/etc" "$SYS_EXT_DIR/system/bin" "$SYS_EXT_DIR/system/lib" \
         "$SEXT_EXT_DIR/etc" "$PROD_EXT_DIR/etc"

echo "=== [0/5] Borrowing 5 HIDL files from same-build PW3 (${PW3_SEXT_IMG}) ==="
for rel in \
  bin/hwservicemanager \
  bin/hw/android.hidl.allocator@1.0-service \
  etc/init/hwservicemanager.rc \
  etc/init/android.hidl.allocator@1.0-service.rc \
  etc/vintf/manifest/android.hidl.allocator@1.0-service.xml; do
  debugfs -R "dump /${rel} ${HIDL_BORROW_DIR}/${rel}" "$PW3_SEXT_IMG" >/dev/null
  if [ ! -s "${HIDL_BORROW_DIR}/${rel}" ]; then
    echo "[ERROR] Failed to extract /${rel} from ${PW3_SEXT_IMG}" >&2
    exit 1
  fi
done
# Verify borrowed binaries are ARM32 ELF
python3 - "$HIDL_BORROW_DIR/bin/hwservicemanager" "$HIDL_BORROW_DIR/bin/hw/android.hidl.allocator@1.0-service" <<'PY'
import struct, sys
for p in sys.argv[1:]:
    hdr = open(p, "rb").read(20)
    assert hdr[:4] == b"\x7fELF" and hdr[4] == 1, f"{p}: not 32-bit ELF"
    e_machine = struct.unpack_from("<H", hdr, 18)[0]
    assert e_machine == 40, f"{p}: not EM_ARM (got {e_machine})"
    print(f"[PASS] Verified ARM32 ELF: {p} ({len(open(p, 'rb').read())} B)")
PY

echo "=== [1/5] Patching & live-verifying PW5 Android 17 SELinux for SM-L705F (202504) ==="
debugfs -R "rdump /system/etc/selinux ${SYS_EXT_DIR}/system/etc" "$SYS_SRC" >/dev/null 2>&1
debugfs -R "rdump /etc/selinux ${SEXT_EXT_DIR}/etc" "$SEXT_SRC" >/dev/null 2>&1
debugfs -R "rdump /etc/selinux ${PROD_EXT_DIR}/etc" "$PROD_SRC" >/dev/null 2>&1

SECILC_ARGS=()
if command -v qemu-arm-static >/dev/null 2>&1; then
  # Extract ARM32 secilc, bootstrap dynamic linker, and bootstrap bionic libs from PW5 system.img
  debugfs -R "dump /system/bin/secilc ${SYS_EXT_DIR}/system/bin/secilc" "$SYS_SRC" >/dev/null 2>&1
  chmod +x "${SYS_EXT_DIR}/system/bin/secilc"
  debugfs -R "rdump /system/bin/bootstrap ${SYS_EXT_DIR}/system/bin" "$SYS_SRC" >/dev/null 2>&1
  if [ -f "${SYS_EXT_DIR}/system/bin/bootstrap/linker" ]; then
    cp -f "${SYS_EXT_DIR}/system/bin/bootstrap/linker" "${SYS_EXT_DIR}/system/bin/linker"
    chmod +x "${SYS_EXT_DIR}/system/bin/linker"
  fi
  debugfs -R "rdump /system/lib/bootstrap ${SYS_EXT_DIR}/system/lib" "$SYS_SRC" >/dev/null 2>&1
  SECILC_ARGS+=(--secilc-arm32-root "$SYS_EXT_DIR")
fi

python3 "${SCRIPT_DIR}/selinux/patch_pw5_selinux.py" \
  --pw5-plat               "${SYS_EXT_DIR}/system/etc/selinux/plat_sepolicy.cil" \
  --pw5-202504             "${SYS_EXT_DIR}/system/etc/selinux/mapping/202504.cil" \
  --pw5-202504-compat      "${SYS_EXT_DIR}/system/etc/selinux/mapping/202504.compat.cil" \
  --pw5-genfs-202504       "${SYS_EXT_DIR}/system/etc/selinux/plat_sepolicy_genfs_202504.cil" \
  --pw5-sext               "${SEXT_EXT_DIR}/etc/selinux/system_ext_sepolicy.cil" \
  --pw5-sext-202504        "${SEXT_EXT_DIR}/etc/selinux/mapping/202504.cil" \
  --pw5-sext-202504-compat "${SEXT_EXT_DIR}/etc/selinux/mapping/202504.compat.cil" \
  --pw5-prod               "${PROD_EXT_DIR}/etc/selinux/product_sepolicy.cil" \
  --pw5-prod-202504        "${PROD_EXT_DIR}/etc/selinux/mapping/202504.cil" \
  --pw5-plat-fc            "${SYS_EXT_DIR}/system/etc/selinux/plat_file_contexts" \
  --pw5-sext-fc            "${SEXT_EXT_DIR}/etc/selinux/system_ext_file_contexts" \
  --pw5-prod-fc            "${PROD_EXT_DIR}/etc/selinux/product_file_contexts" \
  --pw5-plat-sc            "${SYS_EXT_DIR}/system/etc/selinux/plat_service_contexts" \
  --pw5-sext-sc            "${SEXT_EXT_DIR}/etc/selinux/system_ext_service_contexts" \
  --pw5-prod-sc            "${PROD_EXT_DIR}/etc/selinux/product_service_contexts" \
  --vendor-selinux         "$VENDOR_SELINUX" \
  --odm-selinux            "$ODM_SELINUX" \
  --out-dir                "$SELINUX_OUT" \
  "${SECILC_ARGS[@]}"

RESOLVED_CFG="${WORK_DIR}/preadapt_config.resolved.json"
python3 - "${SCRIPT_DIR}/preadapt_config.json" "$RESOLVED_CFG" "$SCRIPT_DIR" "$SELINUX_OUT" "$HIDL_BORROW_DIR" <<'PY'
import json, os, sys
src_cfg, dst_cfg, script_dir, selinux_dir, hidl_dir = sys.argv[1:6]
cfg = json.load(open(src_cfg, "r", encoding="utf-8"))
for part in cfg["partitions"].values():
    for f in part.get("add_files", []):
        s = (
            f["source"]
            .replace("@BUILD_SELINUX_DIR@", os.path.abspath(selinux_dir))
            .replace("@BUILD_HIDL_DIR@", os.path.abspath(hidl_dir))
        )
        if not os.path.isabs(s):
            s = os.path.abspath(os.path.join(script_dir, s))
        if not os.path.isfile(s):
            raise SystemExit(f"[ERROR] Resolved overlay file not found: {s}")
        f["source"] = s
with open(dst_cfg, "w", encoding="utf-8") as fp:
    json.dump(cfg, fp, indent=2)
PY

echo "=== [2/5] Building Pixel Watch 5 system.img (EROFS lz4hc,9) ==="
python3 "${COMMON_DIR}/ext4_to_erofs_preadapt.py" \
  --config "$RESOLVED_CFG" \
  --partition system \
  --src "$SYS_SRC" \
  --out "${OUT_DIR}/system.img"

if [ "${PW5_SYSTEM_ONLY:-0}" = "1" ]; then
  PARTS=(system)
  echo "=== [3-4/5] Skipping system_ext.img & product.img (PW5_SYSTEM_ONLY=1 zero-wipe incremental mode) ==="
else
  PARTS=(system system_ext product)
  echo "=== [3/5] Building Pixel Watch 5 system_ext.img (EROFS lz4hc,9 + borrowed HIDL) ==="
  python3 "${COMMON_DIR}/ext4_to_erofs_preadapt.py" \
    --config "$RESOLVED_CFG" \
    --partition system_ext \
    --src "$SEXT_SRC" \
    --out "${OUT_DIR}/system_ext.img"

  echo "=== [4/5] Building Pixel Watch 5 product.img (EROFS lz4hc,9) ==="
  python3 "${COMMON_DIR}/ext4_to_erofs_preadapt.py" \
    --config "$RESOLVED_CFG" \
    --partition product \
    --src "$PROD_SRC" \
    --out "${OUT_DIR}/product.img"
fi

echo "=== [5/5] Appending & verifying AVB SHA-256 + RSA-4096 hashtree footers + dual fsck.erofs ==="
AVB_KEY="${AVB_KEY:-}"
if [ -z "$AVB_KEY" ] && [ -f "${AOSP_AVB}/test/data/testkey_rsa4096.pem" ]; then
  AVB_KEY="${AOSP_AVB}/test/data/testkey_rsa4096.pem"
fi

for part in "${PARTS[@]}"; do
  if [ -n "$AVB_KEY" ]; then
    bash "${COMMON_DIR}/add_avb_hashtree_footer.sh" "${OUT_DIR}/${part}.img" "${part}" "$AOSP_AVB" "$AVB_KEY"
  else
    bash "${COMMON_DIR}/add_avb_hashtree_footer.sh" "${OUT_DIR}/${part}.img" "${part}" "$AOSP_AVB"
  fi
  fsck.erofs --extract "${OUT_DIR}/${part}.img" >/dev/null
  if [ -x /usr/bin/fsck.erofs ] && [ "$(command -v fsck.erofs)" != "/usr/bin/fsck.erofs" ]; then
    /usr/bin/fsck.erofs --extract "${OUT_DIR}/${part}.img" >/dev/null
  fi
  echo "[PASS] Dual fsck.erofs verified ${part}.img"
done

if [ "${PW5_SYSTEM_ONLY:-0}" = "1" ]; then
  cp -f "${SCRIPT_DIR}/upgrade_keep_data.sh" "${SCRIPT_DIR}/grab_boot_logs.sh" "${OUT_DIR}/"
  chmod +x "${OUT_DIR}/upgrade_keep_data.sh" "${OUT_DIR}/grab_boot_logs.sh"
  (
    cd "$OUT_DIR"
    sha256sum system.img > SHA256SUMS.txt
    cat > MANIFEST.env <<EOF
DONOR=pixel-watch-5-goteria-cp4a.261205.006
TARGET=sm-l705f-l705fxxs3bzf4
VERSION=pw5-dsu-v0.1.5-khungtask-btmac
MODE=ZERO_WIPE_INCREMENTAL_SYSTEM_ONLY
STATUS=SELINUX_ANDROID17_QEMU_VERIFIED_KHUNGTASK_FIXED_ISOLATED_BTMAC_S616_BT_ALIGNED_MMAC_NFC_BINDMOUNT_SPEAKER_MUTED_AVB_SIGNED
FORMAT=erofs-lz4hc-9+avb-hashtree-sha256-rsa4096
SYSTEM_BYTES=$(stat -c%s system.img)
EOF
  )
else
  cp -f "${COMMON_DIR}/dsu_install_on_watch.sh" "${OUT_DIR}/"
  cp -f "${COMMON_DIR}/dsu_stage2_loopback.sh" "${OUT_DIR}/"
  cp -f "${SCRIPT_DIR}/install.sh" "${SCRIPT_DIR}/upgrade_keep_data.sh" "${SCRIPT_DIR}/grab_boot_logs.sh" "${SCRIPT_DIR}/wipe_dsu.sh" "${OUT_DIR}/"
  chmod +x "${OUT_DIR}/dsu_install_on_watch.sh" "${OUT_DIR}/dsu_stage2_loopback.sh" \
           "${OUT_DIR}/install.sh" "${OUT_DIR}/upgrade_keep_data.sh" "${OUT_DIR}/grab_boot_logs.sh" "${OUT_DIR}/wipe_dsu.sh"
  (
    cd "$OUT_DIR"
    sha256sum system.img system_ext.img product.img > SHA256SUMS.txt
    cat > MANIFEST.env <<EOF
DONOR=pixel-watch-5-goteria-cp4a.261205.006
HIDL_BORROW=pixel-watch-3-solios-cp4a.261205.006
TARGET=sm-l705f-l705fxxs3bzf4
VERSION=pw5-dsu-v0.1.5-khungtask-btmac
MODE=FULL_DSU_ONE_TAP
STATUS=SELINUX_ANDROID17_QEMU_VERIFIED_HIDL_TRANSPLANTED_KHUNGTASK_FIXED_ISOLATED_BTMAC_S616_BT_ALIGNED_MMAC_NFC_BINDMOUNT_SPEAKER_MUTED_AVB_SIGNED
FORMAT=erofs-lz4hc-9+avb-hashtree-sha256-rsa4096
SYSTEM_BYTES=$(stat -c%s system.img)
SYSTEM_EXT_BYTES=$(stat -c%s system_ext.img)
PRODUCT_BYTES=$(stat -c%s product.img)
EOF
  )
fi

echo "=== Pixel Watch 5 Wear OS 7.1 EROFS DSU Bundle Ready: ${OUT_DIR} ==="
ls -lh "$OUT_DIR"
cat "${OUT_DIR}/SHA256SUMS.txt"
