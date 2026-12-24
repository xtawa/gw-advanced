#!/usr/bin/env python3
"""
Patch Pixel Watch 3 (solios, Wear OS 6 / Android 16) SELinux files for SM-L705F DSU compatibility.

Fixes two proven P0 boot killers when pairing PW3 system/system_ext/product with SM-L705F vendor/odm:
  1. SM-L705F /vendor/etc/selinux/plat_pub_versioned.cil defines Samsung platform types (e.g.
     tzdaemon_prop, tztsdaemon_prop, hal_tee_service, efs_file, omr_file, ...) with versioned
     *_202504 typeattributes that have no `(typeattributeset X_202504 (X))` binding in PW3's
     /system/etc/selinux/mapping/202504.cil. Without them:
       - vendor_service_contexts (`hal_tee_service`) fails `checkfc -s` (servicemanager failure)
       - tzdaemon cannot set `vendor.tzdaemon=Ready`, stalling `teegris.rc:7` `wait_for_prop`
         until hardware watchdog reboot.
     Appends the missing `(typeattributeset X_202504 (X))` bindings to `202504.cil` and
     recomputes `plat_sepolicy_and_mapping.sha256` (= SHA-256 of `plat_sepolicy.cil` + `202504.cil`)
     so `init` never falls back to SM-L705F's stale `/odm/etc/selinux/precompiled_sepolicy`.
  2. PW3 /system_ext/etc/selinux/system_ext_file_contexts declares `/data/nfc(/.*)?`, duplicating
     SM-L705F /vendor/etc/selinux/vendor_file_contexts:462. libselinux rejects duplicate regex specs
     and aborts `selinux_setup` before `second_stage_init` starts. Deduplicates `system_ext_file_contexts`
     against plat/vendor/odm file_contexts.

Optionally verifies the patched outputs with `secilc` (`-c 30` and `-c 33`) and `checkfc`
(file_contexts, service_contexts, vendor_property_contexts, odm_property_contexts).
"""

from __future__ import annotations

import argparse
import hashlib
import re
import subprocess
import sys
from pathlib import Path
from typing import List, Set, Tuple

PATCH_MARKER = "; === SM-L705F plat_pub_versioned 202504 bindings (patch_pw3_selinux.py) ==="


def patch_202504_mapping(
    pw3_202504_txt: str,
    pub_versioned_txt: str,
    extra_mapping_txts: List[str] | None = None,
) -> Tuple[str, List[str]]:
    """Idempotently append missing `(typeattributeset X_202504 (X))` bindings to PW3 202504.cil."""
    pub_types = set(re.findall(r"\(type\s+([^\s\)]+)\)", pub_versioned_txt))
    pub_attrs = sorted(set(re.findall(r"\(typeattribute\s+([^\s\)]+_202504)\)", pub_versioned_txt)))

    combined_existing = pw3_202504_txt + "\n" + pub_versioned_txt
    if extra_mapping_txts:
        combined_existing += "\n" + "\n".join(extra_mapping_txts)
    already_mapped = set(re.findall(r"\(typeattributeset\s+([^\s\)]+_202504)\b", combined_existing))

    added_attrs: List[str] = []
    add_lines: List[str] = []
    for attr in pub_attrs:
        if attr in already_mapped or attr.startswith("base_typeattr_"):
            continue
        base = attr[: -len("_202504")]
        if base in pub_types:
            add_lines.append(f"(typeattributeset {attr} ({base}))")
            added_attrs.append(attr)

    if not add_lines:
        return pw3_202504_txt, []

    base_txt = pw3_202504_txt
    if base_txt and not base_txt.endswith("\n"):
        base_txt += "\n"
    patched = base_txt + "\n" + PATCH_MARKER + "\n" + "\n".join(add_lines) + "\n"
    return patched, added_attrs


def deduplicate_file_contexts(
    target_fc_txt: str,
    reference_fc_txts: List[str],
) -> Tuple[str, List[str]]:
    """Remove non-comment lines from target_fc_txt whose path regex already exists in reference_fc_txts."""
    seen: Set[str] = set()
    for ref in reference_fc_txts:
        for line in ref.splitlines():
            s = line.strip()
            if s and not s.startswith("#"):
                seen.add(s.split()[0])

    out_lines: List[str] = []
    removed: List[str] = []
    for line in target_fc_txt.splitlines():
        s = line.strip()
        if s and not s.startswith("#"):
            rx = s.split()[0]
            if rx in seen:
                removed.append(rx)
                continue
            seen.add(rx)
        out_lines.append(line)
    return "\n".join(out_lines) + "\n", removed


def compute_plat_sepolicy_and_mapping_sha256(plat_cil_bytes: bytes, mapping_202504_bytes: bytes) -> str:
    """Compute Android 16 plat_sepolicy_and_mapping.sha256 (= SHA-256 of plat_sepolicy.cil + 202504.cil)."""
    h = hashlib.sha256()
    h.update(plat_cil_bytes)
    h.update(mapping_202504_bytes)
    return h.hexdigest() + "\n"


def _run_checked(cmd: List[str], label: str) -> None:
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        sys.stderr.write(f"[FAIL] {label} (rc={r.returncode}):\n{r.stderr}\n{r.stdout}\n")
        sys.exit(r.returncode)


def main() -> None:
    ap = argparse.ArgumentParser(description="Patch Pixel Watch 3 SELinux files for SM-L705F DSU")
    ap.add_argument("--pw3-plat", required=True, type=Path, help="PW3 plat_sepolicy.cil")
    ap.add_argument("--pw3-202504", required=True, type=Path, help="PW3 system/etc/selinux/mapping/202504.cil")
    ap.add_argument("--pw3-sext", required=True, type=Path, help="PW3 system_ext_sepolicy.cil")
    ap.add_argument("--pw3-sext-202504", type=Path, help="PW3 system_ext/etc/selinux/mapping/202504.cil")
    ap.add_argument("--pw3-prod", required=True, type=Path, help="PW3 product_sepolicy.cil")
    ap.add_argument("--pw3-prod-202504", type=Path, help="PW3 product/etc/selinux/mapping/202504.cil")
    ap.add_argument("--pw3-genfs-202504", type=Path, help="PW3 plat_sepolicy_genfs_202504.cil")
    ap.add_argument("--pw3-plat-fc", required=True, type=Path, help="PW3 plat_file_contexts")
    ap.add_argument("--pw3-sext-fc", required=True, type=Path, help="PW3 system_ext_file_contexts")
    ap.add_argument("--pw3-prod-fc", type=Path, help="PW3 product_file_contexts")
    ap.add_argument("--pw3-plat-sc", type=Path, help="PW3 plat_service_contexts")
    ap.add_argument("--pw3-sext-sc", type=Path, help="PW3 system_ext_service_contexts")
    ap.add_argument("--pw3-prod-sc", type=Path, help="PW3 product_service_contexts")
    ap.add_argument("--vendor-selinux", required=True, type=Path, help="SM-L705F vendor/etc/selinux dir")
    ap.add_argument("--odm-selinux", required=True, type=Path, help="SM-L705F odm/etc/selinux dir")
    ap.add_argument("--out-dir", required=True, type=Path, help="Output directory for patched SELinux files")
    ap.add_argument("--secilc", type=Path, help="Optional host Android 16+ secilc path for verification")
    ap.add_argument("--secilc-arm32-root", type=Path, help="Optional extracted PW3 system root to run target ARM32 /system/bin/secilc via qemu-arm-static")
    ap.add_argument("--checkfc", type=Path, help="Optional host checkfc path for verification")
    args = ap.parse_args()

    args.out_dir.mkdir(parents=True, exist_ok=True)

    pub_path = args.vendor_selinux / "plat_pub_versioned.cil"
    pub_txt = pub_path.read_text(encoding="utf-8")
    pw3_202504_txt = args.pw3_202504.read_text(encoding="utf-8")
    extra_maps: List[str] = []
    for p in (args.pw3_sext_202504, args.pw3_prod_202504):
        if p and p.exists():
            extra_maps.append(p.read_text(encoding="utf-8"))

    patched_202504_txt, added_attrs = patch_202504_mapping(pw3_202504_txt, pub_txt, extra_maps)
    out_202504 = args.out_dir / "202504.cil"
    out_202504.write_text(patched_202504_txt, encoding="utf-8")

    sha_str = compute_plat_sepolicy_and_mapping_sha256(
        args.pw3_plat.read_bytes(),
        out_202504.read_bytes(),
    )
    out_sha = args.out_dir / "plat_sepolicy_and_mapping.sha256"
    out_sha.write_text(sha_str, encoding="utf-8")

    ref_fcs: List[str] = [args.pw3_plat_fc.read_text(encoding="utf-8")]
    for p in (
        args.vendor_selinux / "vendor_file_contexts",
        args.odm_selinux / "odm_file_contexts",
    ):
        if p.exists():
            ref_fcs.append(p.read_text(encoding="utf-8"))

    cleaned_sext_fc, removed_rxs = deduplicate_file_contexts(
        args.pw3_sext_fc.read_text(encoding="utf-8"),
        ref_fcs,
    )
    out_sext_fc = args.out_dir / "system_ext_file_contexts"
    out_sext_fc.write_text(cleaned_sext_fc, encoding="utf-8")

    print(
        f"[PW3 SELinux Patch] Patched 202504.cil (+{len(added_attrs)} SM-L705F bindings), "
        f"updated plat_sepolicy_and_mapping.sha256 ({sha_str.strip()[:16]}...), "
        f"cleaned system_ext_file_contexts (-{len(removed_rxs)} duplicates: {removed_rxs})"
    )

    if args.secilc or args.secilc_arm32_root:
        cil_inputs: List[Path] = [args.pw3_plat, out_202504]
        if args.pw3_genfs_202504 and args.pw3_genfs_202504.exists():
            cil_inputs.append(args.pw3_genfs_202504)
        cil_inputs.append(args.pw3_sext)
        if args.pw3_sext_202504 and args.pw3_sext_202504.exists():
            cil_inputs.append(args.pw3_sext_202504)
        cil_inputs.append(args.pw3_prod)
        if args.pw3_prod_202504 and args.pw3_prod_202504.exists():
            cil_inputs.append(args.pw3_prod_202504)
        cil_inputs.extend([pub_path, args.vendor_selinux / "vendor_sepolicy.cil"])
        odm_cil = args.odm_selinux / "odm_sepolicy.cil"
        if odm_cil.exists():
            cil_inputs.append(odm_cil)

        pol_checkfc = args.out_dir / "sepolicy_verified_30.bin"
        if args.secilc_arm32_root:
            arm_secilc = args.secilc_arm32_root / "system" / "bin" / "secilc"
            arm_lib = args.secilc_arm32_root / "system" / "lib"
            arm_boot_lib = arm_lib / "bootstrap"
            for ver in ("30", "33"):
                out_bin = args.out_dir / f"sepolicy_verified_{ver}.bin"
                cmd = [
                    "unshare", "-Urpf",
                    "qemu-arm-static",
                    "-L", str(args.secilc_arm32_root),
                    "-E", f"LD_LIBRARY_PATH={arm_lib}:{arm_boot_lib}:/system/lib:/system/lib/bootstrap",
                    str(arm_secilc),
                    "-m", "-M", "true", "-G", "-N", "-c", ver,
                ]
                cmd.extend(str(p) for p in cil_inputs)
                cmd.extend(["-o", str(out_bin), "-f", "/dev/null"])
                _run_checked(cmd, f"ARM32 PW3 secilc -c {ver}")
                print(f"[PASS] ARM32 PW3 secilc -c {ver}: {out_bin.name} ({out_bin.stat().st_size} B)")
        else:
            for ver in ("30", "33"):
                out_bin = args.out_dir / f"sepolicy_verified_{ver}.bin"
                cmd = [str(args.secilc), "-m", "-M", "true", "-G", "-N", "-c", ver]
                cmd.extend(str(p) for p in cil_inputs)
                cmd.extend(["-o", str(out_bin), "-f", "/dev/null"])
                _run_checked(cmd, f"secilc -c {ver}")
                print(f"[PASS] secilc -c {ver}: {out_bin.name} ({out_bin.stat().st_size} B)")

        if args.checkfc:
            # 1. Combined 5-partition file_contexts
            fc_parts = [args.pw3_plat_fc.read_text(encoding="utf-8"), cleaned_sext_fc]
            if args.pw3_prod_fc and args.pw3_prod_fc.exists():
                fc_parts.append(args.pw3_prod_fc.read_text(encoding="utf-8"))
            for p in (
                args.vendor_selinux / "vendor_file_contexts",
                args.odm_selinux / "odm_file_contexts",
            ):
                if p.exists():
                    fc_parts.append(p.read_text(encoding="utf-8"))
            comb_fc = args.out_dir / "combined_file_contexts"
            comb_fc.write_text("\n".join(fc_parts) + "\n", encoding="utf-8")
            _run_checked([str(args.checkfc), str(pol_checkfc), str(comb_fc)], "checkfc file_contexts")
            print("[PASS] checkfc verified 5-partition file_contexts (0 invalid, 0 duplicate)")

            # 2. Combined service_contexts (if provided)
            sc_parts: List[str] = []
            for p in (
                args.pw3_plat_sc,
                args.pw3_sext_sc,
                args.pw3_prod_sc,
                args.vendor_selinux / "vendor_service_contexts",
                args.odm_selinux / "odm_service_contexts",
            ):
                if p and p.exists():
                    sc_parts.append(p.read_text(encoding="utf-8"))
            if sc_parts:
                comb_sc = args.out_dir / "combined_service_contexts"
                comb_sc.write_text("\n".join(sc_parts) + "\n", encoding="utf-8")
                _run_checked([str(args.checkfc), "-s", str(pol_checkfc), str(comb_sc)], "checkfc -s service_contexts")
                print("[PASS] checkfc -s verified combined service_contexts (0 errors)")

            # 3. Vendor + ODM property_contexts
            for p in (
                args.vendor_selinux / "vendor_property_contexts",
                args.odm_selinux / "odm_property_contexts",
            ):
                if p.exists() and p.stat().st_size > 0:
                    _run_checked([str(args.checkfc), "-p", str(pol_checkfc), str(p)], f"checkfc -p {p.name}")
                    print(f"[PASS] checkfc -p verified {p.name} (0 errors)")


if __name__ == "__main__":
    main()
