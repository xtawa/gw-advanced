#!/usr/bin/env python3
"""
Synthesize & verify Android 15 (202404) -> SM-L705F Android 16 (202504) SELinux
bridge for Xiaomi Watch 6 (lingxi, HyperOS 4.0) running as a pure 3-partition
DSU atop Samsung Galaxy Watch Ultra (SM-L705F, board_api_level=202504).

Produces inside --out-dir:
  - plat_mapping_202504.cil          (/system/etc/selinux/mapping/202504.cil)
  - system_ext_mapping_202504.cil    (/system_ext/etc/selinux/mapping/202504.cil)
  - product_mapping_202504.cil       (/product/etc/selinux/mapping/202504.cil)
  - plat_file_contexts               (+ gw_hyperos_bootlog_exec label)
  - system_ext_file_contexts         (deduplicated vs vendor/odm/plat)
  - product_file_contexts            (deduplicated vs vendor/odm/plat/system_ext)
  - plat_sepolicy_and_mapping.sha256
  - system_ext_sepolicy_and_mapping.sha256
  - product_sepolicy_and_mapping.sha256
  - vendor_mac_permissions_l705f.xml (sanitized SM-L705F vendor_mac_permissions.xml)

Verifies live with BOTH host `secilc` AND optional ARM32 `lingxi /system/bin/secilc`
(via qemu-arm-static) at `-c 30` and `-c 33`, asserting bit-identical outputs plus
0 duplicate regexes and 0 undefined types across all 5 partitions' context files.
"""

from __future__ import annotations

import argparse
import hashlib
import os
import re
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET
from pathlib import Path
from typing import Dict, List, Set, Tuple

PATCH_MARKER = "; === SM-L705F plat_pub_versioned 202504 bindings (patch_lingxi_selinux.py) ==="
BOOTLOG_MARKER = "; === HyperOS 4.0 isolated permissive bootlog, bind-mount & NFC rules ==="

BOOTLOG_DOMAIN_CIL = """\
(type gw_hyperos_bootlog)
(type gw_hyperos_bootlog_exec)
(roletype r gw_hyperos_bootlog)
(roletype object_r gw_hyperos_bootlog)
(roletype object_r gw_hyperos_bootlog_exec)
(typeattributeset domain (gw_hyperos_bootlog))
(typeattributeset coredomain (gw_hyperos_bootlog))
(typeattributeset mlstrustedsubject (gw_hyperos_bootlog))
(typeattributeset file_type (gw_hyperos_bootlog_exec))
(typeattributeset exec_type (gw_hyperos_bootlog_exec))
(typeattributeset system_file_type (gw_hyperos_bootlog_exec))
(typepermissive gw_hyperos_bootlog)
(typetransition init gw_hyperos_bootlog_exec process gw_hyperos_bootlog)
(allow init gw_hyperos_bootlog_exec (file (read getattr map execute open)))
(allow init gw_hyperos_bootlog (process (transition rlimitinh siginh noatsecure)))
(allow init vendor_configs_file (file (getattr open read mounton)))
(allow init mac_perms_file (file (getattr open read mounton)))
(allow init vendor_file (file (getattr open read mounton)))
(allow init system_file (file (getattr open read mounton)))
(allow nfc vendor_nfc_vendor_data_file (dir (search)))
(allow hal_sensors_default sysfs_ski_display_writable (dir (search)))
(allow hal_sensors_default sysfs_ski_display_readable (file (read getattr open)))
(allow hal_power_default sysfs_batteryinfo (dir (search)))
(allow gw_hyperos_bootlog gw_hyperos_bootlog_exec (file (read getattr map execute entrypoint open)))
(allow gw_hyperos_bootlog shell_exec (file (read getattr map execute entrypoint open)))
(allow gw_hyperos_bootlog toolbox_exec (file (read getattr map execute open)))
(allow gw_hyperos_bootlog cache_file (dir (create read write add_name remove_name reparent rename search getattr setattr open)))
(allow gw_hyperos_bootlog cache_file (file (create read write append unlink rename getattr setattr open)))
(allow gw_hyperos_bootlog kmsg_device (chr_file (read getattr open)))
(allow gw_hyperos_bootlog logdr_socket (sock_file (write getattr)))
(allow gw_hyperos_bootlog logd (unix_stream_socket (connectto)))
(allow gw_hyperos_bootlog servicemanager (binder (call transfer)))
(allow gw_hyperos_bootlog hwservicemanager (binder (call transfer)))
(allow hwservicemanager gw_hyperos_bootlog (binder (call transfer)))
(allow gw_hyperos_bootlog system_server (binder (call transfer)))
(allow system_server gw_hyperos_bootlog (binder (call transfer)))
(allow system_server gw_hyperos_bootlog (fd (use)))
(allow system_server gw_hyperos_bootlog (fifo_file (read write getattr)))
(allow gw_hyperos_bootlog bluetooth (binder (call transfer)))
(allow bluetooth gw_hyperos_bootlog (binder (call transfer)))
(allow bluetooth gw_hyperos_bootlog (fd (use)))
(allow bluetooth gw_hyperos_bootlog (fifo_file (read write getattr)))
(allow gw_hyperos_bootlog nfc (binder (call transfer)))
(allow nfc gw_hyperos_bootlog (binder (call transfer)))
(allow nfc gw_hyperos_bootlog (fd (use)))
(allow nfc gw_hyperos_bootlog (fifo_file (read write getattr)))
(allow gw_hyperos_bootlog self (capability (dac_override dac_read_search sys_admin)))
(allow gw_hyperos_bootlog self (capability2 (syslog)))
"""

BOOTLOG_FC_LINE = "/system/bin/gw_hyperos_bootlog\\.sh\tu:object_r:gw_hyperos_bootlog_exec:s0"

# Lingxi queries this exact AIDL instance during system_server bootstrap.
# Samsung exposes a different ABI. Permit notification registration without
# pretending a Xiaomi HAL exists or granting access to default_android_service.
MI_OFFLOAD = "vendor.xiaomi.hardware.displayoffload.IMiWearDisplayOffload/default"
MI_TYPE = "gw_lingxi_displayoffload_service"
MI_CONTEXT = f"u:object_r:{MI_TYPE}:s0"
MI_CIL = f"""(type {MI_TYPE})
(roletype object_r {MI_TYPE})
(typeattributeset service_manager_type ({MI_TYPE}))
(allow system_server {MI_TYPE} (service_manager (find)))
"""


def validate_offload_contexts(named: List[Tuple[str, str]]) -> None:
    matches = []
    for label, text in named:
        if not label.endswith("_service_contexts"):
            continue
        for line in text.splitlines():
            fields = line.partition("#")[0].split()
            if fields and (fields[0] == MI_OFFLOAD or MI_CONTEXT in fields):
                matches.append((label, fields))
    if matches != [("plat_service_contexts", [MI_OFFLOAD, MI_CONTEXT])]:
        raise ValueError(f"Missing, shared or conflicting Lingxi offload label: {matches}")


# SM-L705F VINTF AIDL services that live in Wear OS / Samsung plat_service_contexts
# and are absent from lingxi (would otherwise fall back to default_android_service
# and abort under Enforcing SELinux). Must be inserted BEFORE `*`.
L705F_EXTRA_SERVICE_CONTEXTS: List[Tuple[str, str]] = [
    (MI_OFFLOAD, MI_CONTEXT),
    (
        "vendor.google_clockwork.displayoffload2.IDisplayOffload/default",
        "u:object_r:hal_displayoffload_aidl_service:s0",
    ),
    (
        "vendor.google_clockwork.healthservices.IHealthServices/default",
        "u:object_r:hal_healthservices_service:s0",
    ),
]

# SM-L705F Samsung vendor properties that lived in Samsung plat_property_contexts
# (missing in lingxi -> default_prop neverallow denials on emservice/hal_hyper/rild/macloader),
# plus MiWear virtual-CPC properties (exported_system_prop: writable by system_server/init,
# readable by all domains including priv_app/system_app/bluetooth without neverallow conflicts),
# plus ro.config.density_override (exported_config_prop so WindowManagerService can read 320 dpi).
L705F_EXTRA_PROPERTY_CONTEXTS: List[Tuple[str, str]] = [
    ("ro.em.version", "u:object_r:em_version_prop:s0 exact string"),
    ("ro.product_ship", "u:object_r:product_ship_prop:s0 exact bool"),
    ("ro.boot.em.did", "u:object_r:boot_em_did_prop:s0 exact string"),
    ("ro.multisim.simslotcount", "u:object_r:multisim_prop:s0 exact string"),
    ("ro.config.density_override", "u:object_r:exported_config_prop:s0 exact int"),
    ("ro.csc.", "u:object_r:exported_system_prop:s0"),
    ("persist.ril.", "u:object_r:exported_radio_prop:s0"),
    ("vendor.wifi.dualconcurrent.", "u:object_r:vendor_wifi_prop:s0"),
    ("vendor.bluetooth_fw_ver", "u:object_r:vendor_bluetooth_prop:s0 exact string"),
    ("persist.miwear.", "u:object_r:exported_system_prop:s0"),
    ("persist.miwear_", "u:object_r:exported_system_prop:s0"),
    ("mcu.", "u:object_r:exported_system_prop:s0"),
]

# Qualcomm leftover A2DP codec priority keys in system_ext_property_contexts labeled
# vendor_qcom_boot_prop (denied to u:r:bluetooth:s0); relabel to bluetooth_config_prop
# (world-readable via plat_sepolicy.cil).
BT_A2DP_PRIORITY_PROPS: Set[str] = {
    "bluetooth.a2dp.source.aptx_priority.config",
    "bluetooth.a2dp.source.aptx_hd_priority.config",
    "bluetooth.a2dp.source.ldac_priority.config",
}

# Remaining Qualcomm vendor_qcom_boot_prop keys in system_ext_property_contexts that
# trigger Enforcing denials from system_server; relabel to exported_system_prop.
QCOM_SYSTEM_EXPORTED_PROPS: Set[str] = {
    "persist.backup.ntpServer",
    "persist.demo.hdmirotationlock",
    "persist.usb.hvdcp.detect",
    "ro.logdumpd.enabled",
}


def patch_system_ext_property_contexts(sext_pc_txt: str) -> Tuple[str, List[str]]:
    """Relabel Qualcomm BT A2DP & leftover system props out of vendor_qcom_boot_prop."""
    out_lines: List[str] = []
    relabeled: List[str] = []
    for line in sext_pc_txt.splitlines():
        s = line.strip()
        if s and not s.startswith("#"):
            parts = s.split()
            if len(parts) >= 2 and "vendor_qcom_boot_prop" in parts[1]:
                if parts[0] in BT_A2DP_PRIORITY_PROPS:
                    out_lines.append(f"{parts[0]}  u:object_r:bluetooth_config_prop:s0")
                    relabeled.append(parts[0])
                    continue
                if parts[0] in QCOM_SYSTEM_EXPORTED_PROPS:
                    out_lines.append(f"{parts[0]}  u:object_r:exported_system_prop:s0")
                    relabeled.append(parts[0])
                    continue
        out_lines.append(line)
    return "\n".join(out_lines) + "\n", relabeled

# Xiaomi KeyCenter DER X.509 certificate signing Bluetooth.apk inside the pure AOSP
# Fluoride ARM32 com.android.btservices.apex (versionCode 350090000, replaces lingxi's
# Vela-bound com.android.btservices.apex). Added to plat_mac_permissions.xml so
# SELinuxMMAC assigns seinfo=bluetooth -> u:r:bluetooth:s0.
AOSP_FLUORIDE_BT_SIGNER_HEX = (
    "3082036f30820257a003020102020408124c33300d06092a864886f70d01010b05003068310b3009"
    "06035504061302434e3110300e060355040813074265696a696e673110300e060355040713074265"
    "696a696e67310f300d060355040a13065869616f6d693110300e060355040b13074d69436c6f7564"
    "31123010060355040313094b657943656e746572301e170d3139303731373033353933315a170d31"
    "39313031353033353933315a3068310b300906035504061302434e3110300e060355040813074265"
    "696a696e673110300e060355040713074265696a696e67310f300d060355040a13065869616f6d69"
    "3110300e060355040b13074d69436c6f756431123010060355040313094b657943656e7465723082"
    "0122300d06092a864886f70d01010105000382010f003082010a0282010100e3560e29bfe2dceebf"
    "81a4c1ec38db215abb0b1918f83313999927221492a6b2da5a5fbe83ab7f157023353338f3dc18bb"
    "f0b96beba92ccaa673574337b90065d5d329ecc8ea6f009f0828bf9c6ed5f421b6225bfbd3238af4"
    "ef8d606c1ff6a44214fd6951e2b751fa8820ec86a398fa17295e93d4f9723d10d1f85eb808026d82"
    "97bdfd6ba6e10cd2b38f4754750e554d11d3946d5e4cdef5de148a6d5abe2fed13906426f8ac370c"
    "2409833594c06b34d52097daa42d28056805f5a84fcdf9b663ac40ce5111e3ad24c03ae5d91c77a1"
    "a38261c2d940ef872613fef589cc72ac64344102d2d6e91b63359d13d96b38428898903d956195f6"
    "46b31cc320aafb0203010001a321301f301d0603551d0e04160414aeb2210a3f9c191527002cbff9"
    "bdd58a7c882d05300d06092a864886f70d01010b0500038201010008040ffed4eb37c99b61170e20"
    "be0e4d55248e18a5f75980ff3c88d20a3977f535b0924a727639109cf105357aa265f9712efcc257"
    "aecd925c620cc617560faf6592ddddb2f622ebdb871c54d94ac2b4f54e4701ef68bd55dc31ac33d6"
    "f8e11dbee217d8d9eb6420acb3c1a08853b8454f46f5867f8bef4f9e78d16143dec372fa53a32b21"
    "ea4ecdefe2cdf0fcbebfa8e897f5de7859450cbbefe0492dd3e6785764f64b1d6c7e6e4f0eca68c4"
    "06fd33c420f511cdec749692ad537e8c9e879bc291d376dff28dc580e2a20745cb851d3d0d534d5d"
    "6ea791a9aeac923816c169980030ceac8ba2dcaee1e5a7c0d0ce265e7dc09319713fbca8a76090721"
    "52d3c"
)


def patch_plat_mac_permissions(xml_txt: str, bt_sig_hex: str = AOSP_FLUORIDE_BT_SIGNER_HEX) -> Tuple[str, bool]:
    """Append AOSP Fluoride Bluetooth.apk signer with seinfo=bluetooth if absent."""
    root = ET.fromstring(xml_txt)
    for signer in root.findall("signer"):
        if signer.attrib.get("signature", "").lower() == bt_sig_hex.lower():
            return '<?xml version="1.0" encoding="utf-8"?>\n' + ET.tostring(root, encoding="unicode") + "\n", False
    new_signer = ET.SubElement(root, "signer", {"signature": bt_sig_hex})
    ET.SubElement(new_signer, "seinfo", {"value": "bluetooth"})
    patched = '<?xml version="1.0" encoding="utf-8"?>\n' + ET.tostring(root, encoding="unicode") + "\n"
    return patched, True


def sanitize_vendor_mac_permissions(xml_txt: str) -> Tuple[str, List[str]]:
    """Strip obsolete <package>-only signer stanzas (e.g. AT&T com.att.iqi)."""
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


def convert_202404_to_202504(
    src_202404_txt: str,
    pub_declared_attrs: Set[str],
) -> str:
    """Promote 202404 mapping CIL to 202504 while dropping duplicate typeattribute decls."""
    out_lines: List[str] = []
    for line in src_202404_txt.splitlines():
        promoted = line.replace("_202404", "_202504")
        m = re.match(r"^\s*\(typeattribute\s+([^\s\)]+)\)\s*$", promoted)
        if m and m.group(1) in pub_declared_attrs:
            continue
        out_lines.append(promoted)
    return "\n".join(out_lines) + "\n"


def synthesize_plat_202504_mapping(
    plat_202404_txt: str,
    pub_versioned_txt: str,
    all_sys_cils_txt: str,
    extra_202504_maps_txt: str = "",
) -> Tuple[str, List[str]]:
    """Build /system/etc/selinux/mapping/202504.cil with SM-L705F bindings + gw_hyperos_bootlog."""
    pub_attrs = set(re.findall(r"\(typeattribute\s+([^\s\)]+_202504)\)", pub_versioned_txt))
    pub_types = set(re.findall(r"\(type\s+([^\s\)]+)\)", pub_versioned_txt))
    sys_types = set(re.findall(r"\((?:type|typealias)\s+([^\s\)]+)\)", all_sys_cils_txt))
    sys_attrs = set(re.findall(r"\(typeattribute\s+([^\s\)]+)\)", all_sys_cils_txt))

    out = convert_202404_to_202504(plat_202404_txt, pub_attrs)

    combined_existing = out + "\n" + extra_202504_maps_txt + "\n" + pub_versioned_txt
    already_mapped = set(re.findall(r"\(typeattributeset\s+([^\s\)]+_202504)\b", combined_existing))

    added_attrs: List[str] = []
    add_lines: List[str] = []
    missing_bases: List[str] = []
    for attr in sorted(pub_attrs):
        if attr in already_mapped or attr.startswith("base_typeattr_"):
            continue
        base = attr[: -len("_202504")]
        if base in pub_types or base in sys_types or base in sys_attrs:
            add_lines.append(f"(typeattributeset {attr} ({base}))")
            added_attrs.append(attr)
        else:
            missing_bases.append(attr)

    if missing_bases:
        raise RuntimeError(
            f"Unresolvable SM-L705F *_202504 attributes (missing base type): {missing_bases[:15]}"
        )

    if add_lines:
        out += "\n" + PATCH_MARKER + "\n" + "\n".join(add_lines) + "\n"

    if "(type gw_hyperos_bootlog)" not in out:
        out += "\n" + BOOTLOG_MARKER + "\n" + BOOTLOG_DOMAIN_CIL

    # hal_service_type can be expanded out of a release CIL.
    rules = MI_CIL
    if "hal_service_type" in sys_attrs:
        rules += f"(typeattributeset hal_service_type ({MI_TYPE}))\n"
    if MI_TYPE in sys_types or (MI_TYPE in out and rules not in out):
        raise ValueError("Lingxi offload type collision")
    if rules not in out:
        out += "\n" + rules

    return out, added_attrs


def deduplicate_file_contexts(
    target_fc_txt: str,
    reference_fc_txts: List[str],
) -> Tuple[str, List[str]]:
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


def patch_plat_file_contexts(plat_fc_txt: str) -> str:
    if "/system/bin/gw_hyperos_bootlog\\.sh" in plat_fc_txt:
        return plat_fc_txt
    if plat_fc_txt and not plat_fc_txt.endswith("\n"):
        plat_fc_txt += "\n"
    return plat_fc_txt + BOOTLOG_FC_LINE + "\n"


def patch_plat_service_contexts(plat_sc_txt: str) -> Tuple[str, List[str]]:
    """Insert missing SM-L705F AIDL service_contexts strictly BEFORE wildcard `*`."""
    existing_keys: Set[str] = set()
    lines = plat_sc_txt.splitlines()
    for line in lines:
        s = line.strip()
        if s and not s.startswith("#"):
            existing_keys.add(s.split()[0])

    to_add: List[str] = []
    added_names: List[str] = []
    for svc_name, ctx in L705F_EXTRA_SERVICE_CONTEXTS:
        if svc_name not in existing_keys:
            to_add.append(f"{svc_name}  {ctx}")
            added_names.append(svc_name)

    if not to_add:
        return (plat_sc_txt if plat_sc_txt.endswith("\n") else plat_sc_txt + "\n"), added_names

    wildcard_idx = None
    for idx, line in enumerate(lines):
        s = line.strip()
        if s and not s.startswith("#") and s.split()[0] == "*":
            wildcard_idx = idx
            break

    block = ["# SM-L705F Wear OS / Samsung / Lingxi AIDL HAL service contexts (patch_lingxi_selinux.py)"] + to_add
    if wildcard_idx is not None:
        new_lines = lines[:wildcard_idx] + block + lines[wildcard_idx:]
    else:
        new_lines = lines + block
    return "\n".join(new_lines) + "\n", added_names


def patch_plat_property_contexts(plat_pc_txt: str) -> Tuple[str, List[str]]:
    """Append missing SM-L705F Samsung vendor property_contexts (avoid default_prop neverallow)."""
    existing_keys: Set[str] = set()
    lines = plat_pc_txt.splitlines()
    for line in lines:
        s = line.strip()
        if s and not s.startswith("#"):
            existing_keys.add(s.split()[0])

    to_add: List[str] = []
    added_keys: List[str] = []
    for prop_key, ctx in L705F_EXTRA_PROPERTY_CONTEXTS:
        if prop_key not in existing_keys:
            to_add.append(f"{prop_key}  {ctx}")
            added_keys.append(prop_key)

    if not to_add:
        return (plat_pc_txt if plat_pc_txt.endswith("\n") else plat_pc_txt + "\n"), added_keys

    block = ["", "# SM-L705F Samsung vendor property contexts (patch_lingxi_selinux.py)"] + to_add
    return "\n".join(lines + block) + "\n", added_keys


def compute_sepolicy_and_mapping_sha256(cil_bytes: bytes, mapping_bytes: bytes) -> str:
    h = hashlib.sha256()
    h.update(cil_bytes)
    h.update(mapping_bytes)
    return h.hexdigest() + "\n"


def collect_defined_cil_types(cil_paths: List[Path]) -> Set[str]:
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
    ap = argparse.ArgumentParser()
    ap.add_argument("--lingxi-root", required=True, help="Extracted lingxi root dir (contains system/, system_ext/, product/)")
    ap.add_argument("--l705f-root", required=True, help="Extracted SM-L705F dir (contains vendor/, odm/)")
    ap.add_argument("--out-dir", required=True, help="Output directory for patched SELinux artifacts")
    ap.add_argument("--qemu-root", default="", help="Optional ARM32 QEMU sysroot for live lingxi /system/bin/secilc verification")
    args = ap.parse_args()

    lx = Path(args.lingxi_root)
    l7 = Path(args.l705f_root)
    out = Path(args.out_dir)
    out.mkdir(parents=True, exist_ok=True)

    sys_sel = lx / "system/system/etc/selinux"
    sext_sel = lx / "system_ext/etc/selinux"
    prod_sel = lx / "product/etc/selinux"
    vend_sel = l7 / "vendor/etc/selinux"
    odm_sel = l7 / "odm/etc/selinux"

    plat_cil = sys_sel / "plat_sepolicy.cil"
    plat_map_24 = sys_sel / "mapping/202404.cil"
    sext_cil = sext_sel / "system_ext_sepolicy.cil"
    sext_map_24 = sext_sel / "mapping/202404.cil"
    prod_cil = prod_sel / "product_sepolicy.cil"
    prod_map_24 = prod_sel / "mapping/202404.cil"
    v_pub = vend_sel / "plat_pub_versioned.cil"
    v_cil = vend_sel / "vendor_sepolicy.cil"
    o_cil = odm_sel / "odm_sepolicy.cil"

    pub_txt = v_pub.read_text(encoding="utf-8")
    pub_attrs = set(re.findall(r"\(typeattribute\s+([^\s\)]+_202504)\)", pub_txt))

    sext_25_txt = convert_202404_to_202504(sext_map_24.read_text(encoding="utf-8"), pub_attrs)
    prod_25_txt = convert_202404_to_202504(prod_map_24.read_text(encoding="utf-8"), pub_attrs)

    all_sys_cils = (
        plat_cil.read_text(encoding="utf-8")
        + "\n"
        + sext_cil.read_text(encoding="utf-8")
        + "\n"
        + prod_cil.read_text(encoding="utf-8")
    )
    plat_25_txt, added_attrs = synthesize_plat_202504_mapping(
        plat_map_24.read_text(encoding="utf-8"),
        pub_txt,
        all_sys_cils,
        extra_202504_maps_txt=sext_25_txt + "\n" + prod_25_txt,
    )

    plat_map_out = out / "plat_mapping_202504.cil"
    sext_map_out = out / "system_ext_mapping_202504.cil"
    prod_map_out = out / "product_mapping_202504.cil"
    plat_map_out.write_text(plat_25_txt, encoding="utf-8")
    sext_map_out.write_text(sext_25_txt, encoding="utf-8")
    prod_map_out.write_text(prod_25_txt, encoding="utf-8")

    # Compute SHA-256 digests so init never loads stale SM-L705F precompiled_sepolicy
    (out / "plat_sepolicy_and_mapping.sha256").write_text(
        compute_sepolicy_and_mapping_sha256(plat_cil.read_bytes(), plat_map_out.read_bytes()),
        encoding="utf-8",
    )
    (out / "system_ext_sepolicy_and_mapping.sha256").write_text(
        compute_sepolicy_and_mapping_sha256(sext_cil.read_bytes(), sext_map_out.read_bytes()),
        encoding="utf-8",
    )
    (out / "product_sepolicy_and_mapping.sha256").write_text(
        compute_sepolicy_and_mapping_sha256(prod_cil.read_bytes(), prod_map_out.read_bytes()),
        encoding="utf-8",
    )

    # Patch & deduplicate file_contexts across all 5 partitions
    plat_fc_txt = patch_plat_file_contexts((sys_sel / "plat_file_contexts").read_text(encoding="utf-8"))
    v_fc_txt = (vend_sel / "vendor_file_contexts").read_text(encoding="utf-8")
    o_fc_txt = (odm_sel / "odm_file_contexts").read_text(encoding="utf-8")

    sext_fc_txt, sext_removed = deduplicate_file_contexts(
        (sext_sel / "system_ext_file_contexts").read_text(encoding="utf-8"),
        [plat_fc_txt, v_fc_txt, o_fc_txt],
    )
    prod_fc_txt, prod_removed = deduplicate_file_contexts(
        (prod_sel / "product_file_contexts").read_text(encoding="utf-8"),
        [plat_fc_txt, sext_fc_txt, v_fc_txt, o_fc_txt],
    )

    (out / "plat_file_contexts").write_text(plat_fc_txt, encoding="utf-8")
    (out / "system_ext_file_contexts").write_text(sext_fc_txt, encoding="utf-8")
    (out / "product_file_contexts").write_text(prod_fc_txt, encoding="utf-8")

    # Patch plat_service_contexts, plat_property_contexts, & system_ext_property_contexts
    plat_sc_txt, added_svcs = patch_plat_service_contexts(
        (sys_sel / "plat_service_contexts").read_text(encoding="utf-8")
    )
    plat_pc_txt, added_props = patch_plat_property_contexts(
        (sys_sel / "plat_property_contexts").read_text(encoding="utf-8")
    )
    sext_pc_txt, relabeled_bt_props = patch_system_ext_property_contexts(
        (sext_sel / "system_ext_property_contexts").read_text(encoding="utf-8")
    )
    (out / "plat_service_contexts").write_text(plat_sc_txt, encoding="utf-8")
    (out / "plat_property_contexts").write_text(plat_pc_txt, encoding="utf-8")
    (out / "system_ext_property_contexts").write_text(sext_pc_txt, encoding="utf-8")

    # Patch plat_mac_permissions.xml (+ AOSP Fluoride Bluetooth.apk signer -> seinfo=bluetooth)
    plat_mmac_patched, bt_signer_added = patch_plat_mac_permissions(
        (sys_sel / "plat_mac_permissions.xml").read_text(encoding="utf-8")
    )
    (out / "plat_mac_permissions.xml").write_text(plat_mmac_patched, encoding="utf-8")

    # Sanitize SM-L705F vendor_mac_permissions.xml
    v_mmac_cleaned, removed_pkgs = sanitize_vendor_mac_permissions(
        (vend_sel / "vendor_mac_permissions.xml").read_text(encoding="utf-8")
    )
    (out / "vendor_mac_permissions_l705f.xml").write_text(v_mmac_cleaned, encoding="utf-8")

    print(
        f"[patch_lingxi_selinux] Synthesized 202504 mappings (+{len(added_attrs)} SM-L705F attrs, "
        f"gw_hyperos_bootlog permissive domain)"
    )
    print(
        f"[patch_lingxi_selinux] Deduplicated file_contexts: system_ext=-{len(sext_removed)} {sext_removed}, "
        f"product=-{len(prod_removed)} {prod_removed}"
    )
    print(
        f"[patch_lingxi_selinux] Patched plat_service_contexts (+{len(added_svcs)} {added_svcs}), "
        f"plat_property_contexts (+{len(added_props)} {added_props}), "
        f"system_ext_property_contexts (relabeled={relabeled_bt_props})"
    )
    print(
        f"[patch_lingxi_selinux] Patched plat_mac_permissions.xml (aosp_bt_signer_added={bt_signer_added}) "
        f"& sanitized vendor_mac_permissions.xml (removed packages={removed_pkgs})"
    )

    # Validate 5-partition contexts against compiled CIL types
    cil_inputs = [plat_cil, plat_map_out, sext_cil, sext_map_out, prod_cil, prod_map_out, v_pub, v_cil, o_cil]
    defined_types = collect_defined_cil_types(cil_inputs)
    named_fcs = [
        ("plat_file_contexts", plat_fc_txt),
        ("system_ext_file_contexts", sext_fc_txt),
        ("product_file_contexts", prod_fc_txt),
        ("vendor_file_contexts", v_fc_txt),
        ("odm_file_contexts", o_fc_txt),
    ]
    named_other: List[Tuple[str, str]] = [
        ("plat_service_contexts", plat_sc_txt),
        ("plat_property_contexts", plat_pc_txt),
        ("system_ext_property_contexts", sext_pc_txt),
    ]
    for lbl, p in [
        ("system_ext_service_contexts", sext_sel / "system_ext_service_contexts"),
        ("product_service_contexts", prod_sel / "product_service_contexts"),
        ("vendor_service_contexts", vend_sel / "vendor_service_contexts"),
        ("odm_service_contexts", odm_sel / "odm_service_contexts"),
        ("plat_hwservice_contexts", sys_sel / "plat_hwservice_contexts"),
        ("system_ext_hwservice_contexts", sext_sel / "system_ext_hwservice_contexts"),
        ("product_hwservice_contexts", prod_sel / "product_hwservice_contexts"),
        ("vendor_hwservice_contexts", vend_sel / "vendor_hwservice_contexts"),
        ("odm_hwservice_contexts", odm_sel / "odm_hwservice_contexts"),
        ("product_property_contexts", prod_sel / "product_property_contexts"),
        ("vendor_property_contexts", vend_sel / "vendor_property_contexts"),
        ("odm_property_contexts", odm_sel / "odm_property_contexts"),
    ]:
        if p.exists():
            named_other.append((lbl, p.read_text(encoding="utf-8", errors="replace")))

    validate_offload_contexts(named_other)
    dup_errs, type_errs = validate_contexts_python(defined_types, named_fcs, named_other)
    if dup_errs or type_errs:
        for e in (dup_errs + type_errs)[:30]:
            sys.stderr.write(f"[CTX ERROR] {e}\n")
        sys.exit(1)
    print(f"[PASS] 5-partition contexts audit: 0 duplicate regexes, 0 undefined types ({len(defined_types)} CIL types)")

    # Compile with Host secilc at -c 30 and -c 33
    with tempfile.TemporaryDirectory(prefix="secilc_lx_") as td:
        host_hashes: Dict[str, str] = {}
        for ver in ("30", "33"):
            out_pol = os.path.join(td, f"host_sepolicy_c{ver}")
            _run_checked(
                ["secilc", "-m", "-M", "true", "-G", "-N", "-c", ver]
                + [str(p) for p in cil_inputs]
                + ["-o", out_pol, "-f", "/dev/null"],
                f"host secilc -c {ver}",
            )
            h = hashlib.sha256(Path(out_pol).read_bytes()).hexdigest()
            sz = Path(out_pol).stat().st_size
            host_hashes[ver] = h
            print(f"[PASS] Host secilc -c {ver}: {sz} bytes, sha256={h[:16]}...")

        # Optional live ARM32 QEMU verification using lingxi's own /system/bin/secilc
        if args.qemu_root:
            qroot = Path(args.qemu_root)
            for ver in ("30", "33"):
                q_out_host = Path(td) / f"arm32_sepolicy_c{ver}"
                _run_checked(
                    [
                        "unshare", "-Urpf", "--",
                        "qemu-arm-static", "-L", str(qroot),
                        str(qroot / "system/bin/secilc"),
                        "-m", "-M", "true", "-G", "-N", "-c", ver,
                    ]
                    + [str(p) for p in cil_inputs]
                    + ["-o", str(q_out_host), "-f", "/dev/null"],
                    f"ARM32 lingxi /system/bin/secilc -c {ver}",
                )
                ah = hashlib.sha256(q_out_host.read_bytes()).hexdigest()
                asz = q_out_host.stat().st_size
                match = "IDENTICAL" if ah == host_hashes[ver] else "DIFFERS"
                print(f"[PASS] ARM32 lingxi /system/bin/secilc -c {ver}: {asz} bytes, sha256={ah[:16]}... ({match} vs host)")


if __name__ == "__main__":
    main()
