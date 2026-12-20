#!/usr/bin/env python3
"""V0.1 Offline Test Suite: Stock SM-L705F recovery.img unpack, round-trip repack, CPIO & AVB verification."""

import json
import os
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tools"))

import avb_tool
import bootimg_v2

STOCK_RECOVERY = os.environ.get(
    "STOCK_RECOVERY_IMG", "/home/antigravity/work/stock_images/recovery.img"
)


def main():
    if not os.path.exists(STOCK_RECOVERY):
        print(f"SKIP: stock recovery image not found at {STOCK_RECOVERY}")
        return 0

    dev = json.load(open(os.path.join(ROOT, "device/samsung/sm-l705f/device.json")))
    expected_sha = dev["partitions"]["recovery"]["stock_sha256"]
    expected_size = dev["partitions"]["recovery"]["size_bytes"]

    print("[1/5] Checking stock recovery.img integrity & AVB...")
    assert os.path.getsize(STOCK_RECOVERY) == expected_size
    assert bootimg_v2.sha256_file(STOCK_RECOVERY) == expected_sha
    avb_stock = avb_tool.parse_avb_image(STOCK_RECOVERY)
    assert avb_stock["has_footer"] is True
    assert avb_stock["vbmeta"]["vbmeta_hash_verified"] is True
    assert avb_stock["vbmeta"]["public_key_sha1"] == "529fbeb55f897b53aec24761113110bf3f4ab0c5"
    assert avb_stock["vbmeta"]["descriptors"][0]["digest_verified"] is True
    print("  PASS: stock AVB VBMeta hash & recovery Hash descriptor verified")

    with tempfile.TemporaryDirectory() as td:
        unp = os.path.join(td, "unpacked")
        print("[2/5] Unpacking stock recovery.img...")
        meta = bootimg_v2.unpack_image(STOCK_RECOVERY, unp, decompress_ramdisk=True)
        assert meta["header_version"] == 2
        assert meta["page_size"] == 2048
        assert meta["dtbo_offset_verified"] is True
        assert meta["kernel_sha256"] == dev["recovery_stock_sections"]["kernel_sha256"]
        assert meta["dtb_sha256"] == dev["recovery_stock_sections"]["dtb_sha256"]
        assert meta["recovery_dtbo_sha256"] == dev["recovery_stock_sections"]["recovery_dtbo_sha256"]
        print(f"  PASS: unpacked kernel/ramdisk/dtbo/dtb (cpio={meta['ramdisk_cpio_size']} B)")

        print("[3/5] Repacking unmodified stock recovery.img (byte-exact round-trip)...")
        repacked_exact = os.path.join(td, "repacked_exact.img")
        rep = bootimg_v2.repack_image(
            unp, repacked_exact, tail_mode="preserve", avb_mode="preserve"
        )
        assert rep["output_size"] == expected_size
        assert rep["output_sha256"] == expected_sha, (
            f"Byte-exact round-trip mismatch! got {rep['output_sha256']} != {expected_sha}"
        )
        print(f"  PASS: 100% BYTE-EXACT round-trip SHA256={rep['output_sha256']}")

        print("[4/5] Testing CPIO decode -> re-encode -> LZ4-legacy repack & diff...")
        cpio_in = os.path.join(unp, "ramdisk.cpio")
        cpio_rt = os.path.join(td, "ramdisk_rt.cpio")
        entries = bootimg_v2.read_cpio_newc(open(cpio_in, "rb").read())
        open(cpio_rt, "wb").write(bootimg_v2.write_cpio_newc(entries))

        repacked_cpio1 = os.path.join(td, "repacked_cpio1.img")
        repacked_cpio2 = os.path.join(td, "repacked_cpio2.img")
        r1 = bootimg_v2.repack_image(unp, repacked_cpio1, ramdisk_cpio=cpio_rt, tail_mode="seandroid-only", avb_mode="none")
        r2 = bootimg_v2.repack_image(unp, repacked_cpio2, ramdisk_cpio=cpio_rt, tail_mode="seandroid-only", avb_mode="none")
        assert r1["output_sha256"] == r2["output_sha256"], "Non-deterministic repack!"
        diff = bootimg_v2.diff_images(STOCK_RECOVERY, repacked_cpio1)
        assert diff["size_match"] is True
        assert diff["kernel_identical"] is True
        assert diff["dtb_identical"] is True
        assert diff["recovery_dtbo_identical"] is True
        assert diff["ramdisk_added"] == []
        assert diff["ramdisk_removed"] == []
        assert diff["ramdisk_modified"] == []
        print(
            f"  PASS: deterministic CPIO round-trip ({len(entries)} entries, 0 diffs, "
            f"free headroom={r1['free_headroom_bytes']/1024/1024:.2f} MiB)"
        )

        print("[5/5] Testing ephemeral SHA256_RSA4096 AVB signing & verification...")
        test_key = os.path.join(td, "ephemeral_test.pem")
        from cryptography.hazmat.primitives.asymmetric import rsa
        from cryptography.hazmat.primitives import serialization
        k = rsa.generate_private_key(public_exponent=65537, key_size=4096)
        open(test_key, "wb").write(
            k.private_bytes(serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8, serialization.NoEncryption())
        )
        signed_img = os.path.join(td, "repacked_signed.img")
        rs = bootimg_v2.repack_image(
            unp, signed_img, ramdisk_cpio=cpio_rt, tail_mode="seandroid-only",
            avb_mode="sign", avb_key=test_key
        )
        avb_new = avb_tool.parse_avb_image(signed_img)
        assert avb_new["has_footer"] is True
        assert avb_new["vbmeta"]["vbmeta_hash_verified"] is True
        assert avb_new["vbmeta"]["descriptors"][0]["digest_verified"] is True
        assert avb_new["vbmeta"]["descriptors"][0]["partition_name"] == "recovery"
        print(f"  PASS: AVB SHA256_RSA4096 sign & verify succeeded (vbmeta={avb_new['footer']['vbmeta_size']} B)")

    print("\nALL V0.1 ROUND-TRIP TESTS PASSED.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
