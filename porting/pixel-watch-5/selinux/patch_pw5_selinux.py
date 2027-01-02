#!/usr/bin/env python3
"""
Patch Pixel Watch 5 (goteria, Wear OS 7.1 / Android 17 / SDK 37.2, 202604) SELinux
files for Samsung Galaxy Watch Ultra (SM-L705F, board_api_level=202504) DSU compatibility.

Fixes two proven P0 boot killers when pairing Pixel Watch Android 17 system/system_ext/product
with SM-L705F Android 16 (202504) vendor/odm:
  1. SM-L705F /vendor/etc/selinux/plat_pub_versioned.cil defines Samsung platform types (e.g.
     tzdaemon_prop, tztsdaemon_prop, hal_tee_service, efs_file, omr_file, ...) with versioned
     *_202504 typeattributes that have no `(typeattributeset X_202504 (X))` binding in PW5's
     /system/etc/selinux/mapping/202504.cil. Without them:
       - vendor_service_contexts (`hal_tee_service`) fails `checkfc -s` (servicemanager failure)
       - tzdaemon cannot set `vendor.tzdaemon=Ready`, stalling `teegris.rc` `wait_for_prop`
         until hardware watchdog reboot.
     Appends the missing `(typeattributeset X_202504 (X))` bindings to `202504.cil` and
     recomputes `plat_sepolicy_and_mapping.sha256` (= SHA-256 of `plat_sepolicy.cil` + `202504.cil`)
     so `init` never falls back to SM-L705F's stale `/odm/etc/selinux/precompiled_sepolicy`.
  2. Deduplicates BOTH `system_ext_file_contexts` (e.g. `/data/nfc(/.*)?` duplicating SM-L705F
     `vendor_file_contexts`) AND `product_file_contexts` against plat/vendor/odm file_contexts so
     libselinux never aborts `selinux_setup` before `second_stage_init`.

Verifies the patched outputs with live ARM32 PW5 `/system/bin/secilc` (`-c 30` and `-c 33`)
including Android 17's `202504.compat.cil` and `plat_sepolicy_genfs_202504.cil`, plus built-in
5-partition duplicate-regex & context-type validation (and optional host `checkfc`).
"""

from __future__ import annotations

import argparse
import hashlib
import re
import subprocess
import sys
from pathlib import Path
from typing import Dict, List, Set, Tuple

PATCH_MARKER = "; === SM-L705F plat_pub_versioned 202504 bindings (patch_pw5_selinux.py) ==="
BOOTLOG_MARKER = "; === PW5 isolated permissive /cache boot-log, bind-mount & NFC rules (patch_pw5_selinux.py) ==="

BOOTLOG_DOMAIN_CIL = """\
(type gw_pw5_bootlog)
(type gw_pw5_bootlog_exec)
(roletype r gw_pw5_bootlog)
(roletype object_r gw_pw5_bootlog)
(roletype object_r gw_pw5_bootlog_exec)
(typeattributeset domain (gw_pw5_bootlog))
(typeattributeset coredomain (gw_pw5_bootlog))
(typeattributeset mlstrustedsubject (gw_pw5_bootlog))
(typeattributeset file_type (gw_pw5_bootlog_exec))
(typeattributeset exec_type (gw_pw5_bootlog_exec))
(typeattributeset system_file_type (gw_pw5_bootlog_exec))
(typepermissive gw_pw5_bootlog)
(typetransition init gw_pw5_bootlog_exec process gw_pw5_bootlog)
(allow init gw_pw5_bootlog_exec (file (read getattr map execute open)))
(allow init gw_pw5_bootlog (process (transition rlimitinh siginh noatsecure)))
(allow init vendor_configs_file (file (getattr open read mounton)))
(allow init mac_perms_file (file (getattr open read mounton)))
(allow init vendor_file (file (getattr open read mounton)))
(allow init system_file (file (getattr open read mounton)))
(allow nfc vendor_nfc_vendor_data_file (dir (search)))
(allow system_app wear_global_status_bar_prop (file (read getattr map open)))
(allow gw_pw5_bootlog gw_pw5_bootlog_exec (file (read getattr map execute entrypoint open)))
(allow gw_pw5_bootlog shell_exec (file (read getattr map execute entrypoint open)))
(allow gw_pw5_bootlog toolbox_exec (file (read getattr map execute open)))
(allow gw_pw5_bootlog cache_file (dir (create read write add_name remove_name reparent rename search getattr setattr open)))
(allow gw_pw5_bootlog cache_file (file (create read write append unlink rename getattr setattr open)))
(allow gw_pw5_bootlog kmsg_device (chr_file (read getattr open)))
(allow gw_pw5_bootlog logdr_socket (sock_file (write getattr)))
(allow gw_pw5_bootlog logd (unix_stream_socket (connectto)))
(allow gw_pw5_bootlog servicemanager (binder (call transfer)))
(allow gw_pw5_bootlog hwservicemanager (binder (call transfer)))
(allow hwservicemanager gw_pw5_bootlog (binder (call transfer)))
(allow gw_pw5_bootlog system_server (binder (call transfer)))
(allow system_server gw_pw5_bootlog (binder (call transfer)))
(allow system_server gw_pw5_bootlog (fd (use)))
(allow system_server gw_pw5_bootlog (fifo_file (read write getattr)))
(allow gw_pw5_bootlog bluetooth (binder (call transfer)))
(allow bluetooth gw_pw5_bootlog (binder (call transfer)))
(allow bluetooth gw_pw5_bootlog (fd (use)))
(allow bluetooth gw_pw5_bootlog (fifo_file (read write getattr)))
(allow gw_pw5_bootlog nfc (binder (call transfer)))
(allow nfc gw_pw5_bootlog (binder (call transfer)))
(allow nfc gw_pw5_bootlog (fd (use)))
(allow nfc gw_pw5_bootlog (fifo_file (read write getattr)))
(allow gw_pw5_bootlog self (capability (dac_override dac_read_search sys_admin)))
(allow gw_pw5_bootlog self (capability2 (syslog)))
"""


def sanitize_vendor_mac_permissions(xml_txt: str) -> Tuple[str, List[str]]:
    """Strip obsolete <package> stanzas that crash Android 17 SELinuxMMAC.

    Android 17 enables read-only AConfig flag `ignore_mac_permissions_package=true`,
    causing `SELinuxMMAC` to ignore `<package>` tags and throw `IllegalStateException:
    Only seinfo tag XOR package tags are allowed within a signer stanza` on legacy
    vendor `<signer>` blocks that only declare `<package>` (e.g. SM-L705F's AT&T
    `com.att.iqi` stanza in `/vendor/etc/selinux/vendor_mac_permissions.xml`).
    """
    import xml.etree.ElementTree as ET

    root = ET.fromstring(xml_txt)
    removed_pkgs: List[str] = []
    for signer in list(root.findall("signer")):
        pkgs = list(signer.findall("package"))
        if not pkgs:
            continue
        for pkg in pkgs:
            removed_pkgs.append(pkg.attrib.get("name", "<unknown>"))
            signer.remove(pkg)
        if signer.find("seinfo") is None:
            root.remove(signer)
    cleaned = '<?xml version="1.0" encoding="utf-8"?>\n' + ET.tostring(root, encoding="unicode") + "\n"
    return cleaned, removed_pkgs


def patch_202504_mapping(
    pw5_202504_txt: str,
    pub_versioned_txt: str,
    extra_mapping_txts: List[str] | None = None,
) -> Tuple[str, List[str]]:
    """Idempotently append missing `(typeattributeset X_202504 (X))` bindings and gw_pw5_bootlog domain."""
    pub_types = set(re.findall(r"\(type\s+([^\s\)]+)\)", pub_versioned_txt))
    pub_attrs = sorted(set(re.findall(r"\(typeattribute\s+([^\s\)]+_202504)\)", pub_versioned_txt)))

    combined_existing = pw5_202504_txt + "\n" + pub_versioned_txt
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

    out = pw5_202504_txt
    if add_lines:
        if out and not out.endswith("\n"):
            out += "\n"
        out += "\n" + PATCH_MARKER + "\n" + "\n".join(add_lines) + "\n"

    if "(type gw_pw5_bootlog)" not in out:
        if out and not out.endswith("\n"):
            out += "\n"
        out += "\n" + BOOTLOG_MARKER + "\n" + BOOTLOG_DOMAIN_CIL

    return out, added_attrs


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
    """Compute Android 17 plat_sepolicy_and_mapping.sha256 (= SHA-256 of plat_sepolicy.cil + 202504.cil)."""
    h = hashlib.sha256()
    h.update(plat_cil_bytes)
    h.update(mapping_202504_bytes)
    return h.hexdigest() + "\n"


def collect_defined_cil_types(cil_paths: List[Path]) -> Set[str]:
    """Collect all `(type X)` and `(typealias X)` names declared across CIL inputs."""
    types: Set[str] = set()
    pat = re.compile(r"\((?:type|typealias)\s+([^\s\)]+)\)")
    for p in cil_paths:
        if p.exists() and p.stat().st_size > 0:
            types.update(pat.findall(p.read_text(encoding="utf-8", errors="replace")))
    return types


def validate_contexts_python(
    defined_types: Set[str],
    named_file_contexts: List[Tuple[str, str]],
    named_other_contexts: List[Tuple[str, str]],
) -> Tuple[List[str], List[str]]:
    """Verify 0 duplicate file_contexts regexes and 0 undefined types across all context files."""
    dup_errors: List[str] = []
    type_errors: List[str] = []
    seen_rx: Dict[str, str] = {}

    for label, txt in named_file_contexts:
        for lineno, line in enumerate(txt.splitlines(), 1):
            s = line.strip()
            if not s or s.startswith("#"):
                continue
            parts = s.split()
            rx = parts[0]
            if rx in seen_rx:
                dup_errors.append(f"{label}:{lineno} duplicates {seen_rx[rx]}: {rx}")
            else:
                seen_rx[rx] = f"{label}:{lineno}"
            ctx = parts[-1]
            if ctx != "<<none>>":
                m = re.match(r"^[^:]+:[^:]+:([^:]+):", ctx)
                if not m:
                    type_errors.append(f"{label}:{lineno} malformed context: {ctx}")
                elif m.group(1) not in defined_types:
                    type_errors.append(f"{label}:{lineno} undefined type '{m.group(1)}' ({rx})")

    for label, txt in named_other_contexts:
        for lineno, line in enumerate(txt.splitlines(), 1):
            s = line.strip()
            if not s or s.startswith("#"):
                continue
            parts = s.split()
            if len(parts) < 2:
                continue
            ctx = parts[1]
            m = re.match(r"^[^:]+:[^:]+:([^:]+):", ctx)
            if not m:
                type_errors.append(f"{label}:{lineno} malformed context: {ctx}")
            elif m.group(1) not in defined_types:
                type_errors.append(f"{label}:{lineno} undefined type '{m.group(1)}' ({parts[0]})")

    return dup_errors, type_errors


def _run_checked(cmd: List[str], label: str) -> None:
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        sys.stderr.write(f"[FAIL] {label} (rc={r.returncode}):\n{r.stderr}\n{r.stdout}\n")
        sys.exit(r.returncode)


def main() -> None:
    ap = argparse.ArgumentParser(description="Patch Pixel Watch 5 (Android 17) SELinux files for SM-L705F DSU")
    ap.add_argument("--pw5-plat", required=True, type=Path, help="PW5 plat_sepolicy.cil")
    ap.add_argument("--pw5-202504", required=True, type=Path, help="PW5 system/etc/selinux/mapping/202504.cil")
    ap.add_argument("--pw5-202504-compat", type=Path, help="PW5 system/etc/selinux/mapping/202504.compat.cil")
    ap.add_argument("--pw5-genfs-202504", type=Path, help="PW5 plat_sepolicy_genfs_202504.cil")
    ap.add_argument("--pw5-sext", required=True, type=Path, help="PW5 system_ext_sepolicy.cil")
    ap.add_argument("--pw5-sext-202504", type=Path, help="PW5 system_ext/etc/selinux/mapping/202504.cil")
    ap.add_argument("--pw5-sext-202504-compat", type=Path, help="PW5 system_ext/etc/selinux/mapping/202504.compat.cil")
    ap.add_argument("--pw5-prod", required=True, type=Path, help="PW5 product_sepolicy.cil")
    ap.add_argument("--pw5-prod-202504", type=Path, help="PW5 product/etc/selinux/mapping/202504.cil")
    ap.add_argument("--pw5-plat-fc", required=True, type=Path, help="PW5 plat_file_contexts")
    ap.add_argument("--pw5-sext-fc", required=True, type=Path, help="PW5 system_ext_file_contexts")
    ap.add_argument("--pw5-prod-fc", required=True, type=Path, help="PW5 product_file_contexts")
    ap.add_argument("--pw5-plat-sc", type=Path, help="PW5 plat_service_contexts")
    ap.add_argument("--pw5-sext-sc", type=Path, help="PW5 system_ext_service_contexts")
    ap.add_argument("--pw5-prod-sc", type=Path, help="PW5 product_service_contexts")
    ap.add_argument("--vendor-selinux", required=True, type=Path, help="SM-L705F vendor/etc/selinux dir")
    ap.add_argument("--odm-selinux", required=True, type=Path, help="SM-L705F odm/etc/selinux dir")
    ap.add_argument("--out-dir", required=True, type=Path, help="Output directory for patched SELinux files")
    ap.add_argument("--secilc", type=Path, help="Optional host Android 17 secilc path for verification")
    ap.add_argument(
        "--secilc-arm32-root",
        type=Path,
        help="Optional extracted PW5 system root to run target ARM32 /system/bin/secilc via qemu-arm-static",
    )
    ap.add_argument("--checkfc", type=Path, help="Optional host checkfc path for verification")
    args = ap.parse_args()

    args.out_dir.mkdir(parents=True, exist_ok=True)

    pub_path = args.vendor_selinux / "plat_pub_versioned.cil"
    pub_txt = pub_path.read_text(encoding="utf-8")
    pw5_202504_txt = args.pw5_202504.read_text(encoding="utf-8")
    extra_maps: List[str] = []
    for p in (args.pw5_202504_compat, args.pw5_sext_202504, args.pw5_sext_202504_compat, args.pw5_prod_202504):
        if p and p.exists() and p.stat().st_size > 0:
            extra_maps.append(p.read_text(encoding="utf-8"))

    patched_202504_txt, added_attrs = patch_202504_mapping(pw5_202504_txt, pub_txt, extra_maps)
    out_202504 = args.out_dir / "202504.cil"
    out_202504.write_text(patched_202504_txt, encoding="utf-8")

    sha_str = compute_plat_sepolicy_and_mapping_sha256(
        args.pw5_plat.read_bytes(),
        out_202504.read_bytes(),
    )
    out_sha = args.out_dir / "plat_sepolicy_and_mapping.sha256"
    out_sha.write_text(sha_str, encoding="utf-8")

    plat_fc_txt = args.pw5_plat_fc.read_text(encoding="utf-8")
    vendor_fc_path = args.vendor_selinux / "vendor_file_contexts"
    odm_fc_path = args.odm_selinux / "odm_file_contexts"
    vendor_fc_txt = vendor_fc_path.read_text(encoding="utf-8") if vendor_fc_path.exists() else ""
    odm_fc_txt = odm_fc_path.read_text(encoding="utf-8") if odm_fc_path.exists() else ""

    ref_fcs = [plat_fc_txt, vendor_fc_txt, odm_fc_txt]
    cleaned_sext_fc, removed_sext_rxs = deduplicate_file_contexts(
        args.pw5_sext_fc.read_text(encoding="utf-8"),
        ref_fcs,
    )
    out_sext_fc = args.out_dir / "system_ext_file_contexts"
    out_sext_fc.write_text(cleaned_sext_fc, encoding="utf-8")

    cleaned_prod_fc, removed_prod_rxs = deduplicate_file_contexts(
        args.pw5_prod_fc.read_text(encoding="utf-8"),
        ref_fcs + [cleaned_sext_fc],
    )
    out_prod_fc = args.out_dir / "product_file_contexts"
    out_prod_fc.write_text(cleaned_prod_fc, encoding="utf-8")

    vendor_mac_path = args.vendor_selinux / "vendor_mac_permissions.xml"
    removed_mac_pkgs: List[str] = []
    if vendor_mac_path.exists():
        cleaned_mac_xml, removed_mac_pkgs = sanitize_vendor_mac_permissions(
            vendor_mac_path.read_text(encoding="utf-8")
        )
        out_mac = args.out_dir / "vendor_mac_permissions_l705f.xml"
        out_mac.write_text(cleaned_mac_xml, encoding="utf-8")

    print(
        f"[PW5 SELinux Patch] Patched 202504.cil (+{len(added_attrs)} SM-L705F bindings), "
        f"updated plat_sepolicy_and_mapping.sha256 ({sha_str.strip()[:16]}...), "
        f"cleaned system_ext_file_contexts (-{len(removed_sext_rxs)}: {removed_sext_rxs}), "
        f"cleaned product_file_contexts (-{len(removed_prod_rxs)}: {removed_prod_rxs}), "
        f"sanitized vendor_mac_permissions (-{len(removed_mac_pkgs)} <package> stanzas: {removed_mac_pkgs})"
    )

    # Assemble exact Android 17 LoadSplitPolicy CIL input order
    cil_inputs: List[Path] = [args.pw5_plat, out_202504]
    for opt in (
        args.pw5_202504_compat,
        args.pw5_genfs_202504,
        args.pw5_sext,
        args.pw5_sext_202504,
        args.pw5_sext_202504_compat,
        args.pw5_prod,
        args.pw5_prod_202504,
    ):
        if opt and opt.exists() and opt.stat().st_size > 0:
            cil_inputs.append(opt)
    cil_inputs.extend([pub_path, args.vendor_selinux / "vendor_sepolicy.cil"])
    odm_cil = args.odm_selinux / "odm_sepolicy.cil"
    if odm_cil.exists() and odm_cil.stat().st_size > 0:
        cil_inputs.append(odm_cil)

    # Built-in Python validation (always runs, even without host checkfc)
    defined_types = collect_defined_cil_types(cil_inputs)
    named_fcs = [
        ("plat_file_contexts", plat_fc_txt),
        ("system_ext_file_contexts", cleaned_sext_fc),
        ("product_file_contexts", cleaned_prod_fc),
        ("vendor_file_contexts", vendor_fc_txt),
        ("odm_file_contexts", odm_fc_txt),
    ]
    named_others: List[Tuple[str, str]] = []
    for label, p in (
        ("plat_service_contexts", args.pw5_plat_sc),
        ("system_ext_service_contexts", args.pw5_sext_sc),
        ("product_service_contexts", args.pw5_prod_sc),
        ("vendor_service_contexts", args.vendor_selinux / "vendor_service_contexts"),
        ("odm_service_contexts", args.odm_selinux / "odm_service_contexts"),
        ("vendor_property_contexts", args.vendor_selinux / "vendor_property_contexts"),
        ("odm_property_contexts", args.odm_selinux / "odm_property_contexts"),
    ):
        if p and p.exists() and p.stat().st_size > 0:
            named_others.append((label, p.read_text(encoding="utf-8")))

    dup_errs, type_errs = validate_contexts_python(defined_types, named_fcs, named_others)
    if dup_errs or type_errs:
        for e in dup_errs + type_errs:
            sys.stderr.write(f"[FAIL] Context validation: {e}\n")
        sys.exit(1)
    print(
        f"[PASS] Python context validator: 5-partition file_contexts (0 duplicates) + "
        f"{len(named_others)} service/property context files (0 undefined types across {len(defined_types)} CIL types)"
    )

    if args.secilc or args.secilc_arm32_root:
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
                _run_checked(cmd, f"ARM32 PW5 Android 17 secilc -c {ver}")
                print(f"[PASS] ARM32 PW5 Android 17 secilc -c {ver}: {out_bin.name} ({out_bin.stat().st_size} B)")
        else:
            for ver in ("30", "33"):
                out_bin = args.out_dir / f"sepolicy_verified_{ver}.bin"
                cmd = [str(args.secilc), "-m", "-M", "true", "-G", "-N", "-c", ver]
                cmd.extend(str(p) for p in cil_inputs)
                cmd.extend(["-o", str(out_bin), "-f", "/dev/null"])
                _run_checked(cmd, f"secilc -c {ver}")
                print(f"[PASS] secilc -c {ver}: {out_bin.name} ({out_bin.stat().st_size} B)")

        if args.checkfc:
            comb_fc = args.out_dir / "combined_file_contexts"
            comb_fc.write_text("\n".join(txt for _, txt in named_fcs if txt) + "\n", encoding="utf-8")
            _run_checked([str(args.checkfc), str(pol_checkfc), str(comb_fc)], "checkfc file_contexts")
            print("[PASS] checkfc verified 5-partition file_contexts (0 invalid, 0 duplicate)")

            sc_parts = [
                p.read_text(encoding="utf-8")
                for p in (
                    args.pw5_plat_sc,
                    args.pw5_sext_sc,
                    args.pw5_prod_sc,
                    args.vendor_selinux / "vendor_service_contexts",
                    args.odm_selinux / "odm_service_contexts",
                )
                if p and p.exists() and p.stat().st_size > 0
            ]
            if sc_parts:
                comb_sc = args.out_dir / "combined_service_contexts"
                comb_sc.write_text("\n".join(sc_parts) + "\n", encoding="utf-8")
                _run_checked([str(args.checkfc), "-s", str(pol_checkfc), str(comb_sc)], "checkfc -s service_contexts")
                print("[PASS] checkfc -s verified combined service_contexts (0 errors)")

            for p in (
                args.vendor_selinux / "vendor_property_contexts",
                args.odm_selinux / "odm_property_contexts",
            ):
                if p.exists() and p.stat().st_size > 0:
                    _run_checked([str(args.checkfc), "-p", str(pol_checkfc), str(p)], f"checkfc -p {p.name}")
                    print(f"[PASS] checkfc -p verified {p.name} (0 errors)")


if __name__ == "__main__":
    main()
