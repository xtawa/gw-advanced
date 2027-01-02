#!/usr/bin/env python3
"""
Generate Android 11 (OWW251 / API 30) -> Android 16 (SM-L705F / 202504) SELinux CIL bridge.

Produces:
  1. Patched plat_sepolicy.cil adding Linux 5.10+/Android 12+ `anon_inode` class
     (inherited from `file` common perms) so SM-L705F vendor_sepolicy.cil resolves cleanly.
  2. /system/etc/selinux/mapping/202504.cil mapping all *_202504 platform attributes
     from SM-L705F plat_pub_versioned.cil, declaring missing vendor context/genfs types,
     binding roletype object_r, declaring the `gw_oww251_bridge` domain for HAL bridges,
     and enabling Stage-1 bringup permissive/allow bridge rules (honored via stock kernel
     `policydb.permissive_map` + explicit allow rules for defense-in-depth).

Optionally verifies the output with host `secilc`, target ARM32 `secilc` (via qemu-arm-static),
and `checkfc` against combined file_contexts.
"""

from __future__ import annotations

import argparse
import hashlib
import os
import re
import subprocess
import sys
from pathlib import Path
from typing import Dict, List, Set, Tuple

RADIO_CIL_BEGIN = "; BEGIN GW_RADIO_BRIDGE_V1"
RADIO_CIL_END = "; END GW_RADIO_BRIDGE_V1"

RADIO_FILE_CONTEXT_ENTRY = (
    "/system/bin/hw/android\\.hardware\\.radio@1\\.4-service\\.bridge"
    "                u:object_r:gw_radio_bridge_exec:s0"
)

RADIO_SERVICE_CONTEXT_ENTRIES: Tuple[Tuple[str, str], ...] = (
    ("android.hardware.radio.config.IRadioConfig/default", "u:object_r:hal_radio_service:s0"),
    ("android.hardware.radio.data.IRadioData/slot1", "u:object_r:hal_radio_service:s0"),
    ("android.hardware.radio.messaging.IRadioMessaging/slot1", "u:object_r:hal_radio_service:s0"),
    ("android.hardware.radio.modem.IRadioModem/slot1", "u:object_r:hal_radio_service:s0"),
    ("android.hardware.radio.network.IRadioNetwork/slot1", "u:object_r:hal_radio_service:s0"),
    ("android.hardware.radio.sim.IRadioSim/slot1", "u:object_r:hal_radio_service:s0"),
    ("android.hardware.radio.voice.IRadioVoice/slot1", "u:object_r:hal_radio_service:s0"),
    ("android.hardware.radio.sap.ISap/slot1", "u:object_r:hal_radio_service:s0"),
    ("android.system.suspend.ISystemSuspend/default", "u:object_r:system_suspend_control_service:s0"),
)

REQUIRED_PLAT_RADIO_CIL_TYPES = (
    "domain",
    "coredomain",
    "mlstrustedsubject",
    "binder_in_vendor_violators",
    "file_type",
    "exec_type",
    "system_file_type",
    "init",
    "radio",
    "hal_telephony_hwservice",
    "hidl_base_hwservice",
    "servicemanager",
    "hwservicemanager",
)

REQUIRED_VENDOR_RADIO_CIL_TYPES = (
    "rild",
    "hal_radio_service",
)

REQUIRED_RADIO_CIL_TYPES = REQUIRED_PLAT_RADIO_CIL_TYPES + REQUIRED_VENDOR_RADIO_CIL_TYPES


def compute_plat_sepolicy_sha256(plat_cil_bytes: bytes, mapping_cil_bytes: bytes) -> str:
    """Compute Android 11 plat_sepolicy_and_mapping.sha256 over final packed bytes."""
    return hashlib.sha256(plat_cil_bytes + mapping_cil_bytes).hexdigest() + "\n"


def _parse_context_map(text: str, source_name: str = "service_contexts") -> Dict[str, str]:
    mapping: Dict[str, str] = {}
    for raw in text.splitlines():
        s = raw.strip()
        if not s or s.startswith("#"):
            continue
        parts = s.split()
        if len(parts) >= 2:
            key, val = parts[0], parts[1]
            if key in mapping and mapping[key] != val:
                raise ValueError(
                    f"Duplicate conflicting entry in {source_name} for {key}: {mapping[key]} != {val}"
                )
            mapping[key] = val
    return mapping


def _strip_cil_comments(cil_text: str) -> str:
    return "\n".join(line.split(";", 1)[0] for line in cil_text.splitlines())


def extract_cil_declared_types(cil_text: str) -> Set[str]:
    """Parse real CIL type/typealias/typeattribute declarations after stripping ';' comments.

    Never treats typeattributeset or allow references as declarations.
    """
    clean = _strip_cil_comments(cil_text)
    found: Set[str] = set()
    found |= set(re.findall(r"\(type\s+([A-Za-z0-9_.\-]+)\)", clean))
    found |= set(re.findall(r"\(typealias\s+([A-Za-z0-9_.\-]+)\)", clean))
    found |= set(re.findall(r"\(typeattribute\s+([A-Za-z0-9_.\-]+)\)", clean))
    return found


def patch_radio_service_contexts(
    plat_sc_text: str,
    vendor_sc_text: str = "",
    include_radio: bool = True,
    include_suspend_service: bool = True,
) -> str:
    """Idempotently add linearmotor and (optionally) exact-name AIDL Radio service_contexts labels.

    Always validates BOTH plat_service_contexts and vendor_service_contexts independently
    so a valid vendor entry can never hide a conflicting platform entry.
    Only emits android.system.suspend.ISystemSuspend/default when include_suspend_service=True
    (i.e. when system_suspend_control_service is declared in the target policy).
    """
    lines = plat_sc_text.splitlines()
    existing_plat = _parse_context_map(plat_sc_text, "plat_service_contexts")
    existing_vendor = _parse_context_map(vendor_sc_text, "vendor_service_contexts")

    desired: List[Tuple[str, str]] = [
        ("linearmotor", "u:object_r:linearmotor_service:s0"),
    ]
    if include_radio:
        for svc_name, ctx in RADIO_SERVICE_CONTEXT_ENTRIES:
            if not include_suspend_service and svc_name == "android.system.suspend.ISystemSuspend/default":
                continue
            desired.append((svc_name, ctx))

    to_append: List[str] = []
    for svc_name, ctx in desired:
        if svc_name in existing_plat and existing_plat[svc_name] != ctx:
            raise ValueError(
                f"Conflicting plat_service_contexts entry for {svc_name}: "
                f"{existing_plat[svc_name]} != {ctx}"
            )
        if svc_name in existing_vendor and existing_vendor[svc_name] != ctx:
            raise ValueError(
                f"Conflicting vendor_service_contexts entry for {svc_name}: "
                f"{existing_vendor[svc_name]} != {ctx}"
            )
        if svc_name in existing_plat or svc_name in existing_vendor:
            continue
        to_append.append(f"{svc_name:<64} {ctx}")
        existing_plat[svc_name] = ctx

    if to_append:
        if lines and lines[-1].strip():
            lines.append("")
        lines.extend(to_append)
    return "\n".join(lines) + "\n"


def patch_radio_file_contexts(plat_fc_text: str) -> str:
    """Idempotently ensure gw_radio_bridge_exec label is present in plat_file_contexts."""
    target_rx = RADIO_FILE_CONTEXT_ENTRY.split()[0]
    target_ctx = RADIO_FILE_CONTEXT_ENTRY.split()[1]
    existing = _parse_context_map(plat_fc_text)
    if target_rx in existing:
        if existing[target_rx] != target_ctx:
            raise ValueError(
                f"Conflicting plat_file_contexts entry for {target_rx}: "
                f"{existing[target_rx]} != {target_ctx}"
            )
        return plat_fc_text if plat_fc_text.endswith("\n") else plat_fc_text + "\n"
    lines = plat_fc_text.splitlines()
    lines.append(RADIO_FILE_CONTEXT_ENTRY)
    return "\n".join(lines) + "\n"


def generate_radio_bridge_cil(all_known_types: Set[str], require_all: bool = True) -> List[str]:
    """Generate enforcing CIL rules for Samsung rild AIDL registration and gw_radio_bridge.

    Never emits typepermissive for rild or gw_radio_bridge.
    """
    missing = [t for t in REQUIRED_RADIO_CIL_TYPES if t not in all_known_types]
    if missing:
        if require_all:
            raise ValueError(f"Missing required radio SELinux types: {', '.join(missing)}")
        return []

    out: List[str] = [
        RADIO_CIL_BEGIN,
        "; Dedicated enforcing domain for android.hardware.radio@1.4-service.bridge (HIDL -> AIDL V2)",
        "(type gw_radio_bridge)",
        "(type gw_radio_bridge_exec)",
        "(roletype r gw_radio_bridge)",
        "(roletype object_r gw_radio_bridge)",
        "(roletype object_r gw_radio_bridge_exec)",
        "(typeattributeset domain (gw_radio_bridge))",
        "(typeattributeset coredomain (gw_radio_bridge))",
        "(typeattributeset mlstrustedsubject (gw_radio_bridge))",
        "(typeattributeset binder_in_vendor_violators (gw_radio_bridge))",
        "(typeattributeset file_type (gw_radio_bridge_exec))",
        "(typeattributeset exec_type (gw_radio_bridge_exec))",
        "(typeattributeset system_file_type (gw_radio_bridge_exec))",
        "(typetransition init gw_radio_bridge_exec process gw_radio_bridge)",
        "(allow init gw_radio_bridge_exec (file (read getattr map execute open)))",
        "(allow init gw_radio_bridge (process (transition rlimitinh siginh noatsecure)))",
        "(allow gw_radio_bridge gw_radio_bridge_exec (file (read getattr map execute entrypoint open)))",
        "; Samsung rild publishes AIDL Radio V2 / SehRadio services under hal_radio_service",
        "(allow rild hal_radio_service (service_manager (add find)))",
        "(allow rild servicemanager (binder (call transfer)))",
        "(allow servicemanager rild (binder (call transfer)))",
        "(allow servicemanager rild (dir (search)))",
        "(allow servicemanager rild (file (read open getattr)))",
        "(allow servicemanager rild (process (getattr)))",
        "; Framework radio bridge discovers Samsung AIDL services and publishes HIDL IRadio/IRadioConfig",
        "(allow gw_radio_bridge hal_radio_service (service_manager (find)))",
        "(allow gw_radio_bridge servicemanager (binder (call transfer)))",
        "(allow servicemanager gw_radio_bridge (binder (call transfer)))",
        "(allow servicemanager gw_radio_bridge (dir (search)))",
        "(allow servicemanager gw_radio_bridge (file (read open getattr)))",
        "(allow servicemanager gw_radio_bridge (process (getattr)))",
        "(allow gw_radio_bridge hwservicemanager (binder (call transfer)))",
        "(allow hwservicemanager gw_radio_bridge (binder (call transfer)))",
        "(allow hwservicemanager gw_radio_bridge (dir (search)))",
        "(allow hwservicemanager gw_radio_bridge (file (read open getattr)))",
        "(allow hwservicemanager gw_radio_bridge (process (getattr)))",
        "(allow gw_radio_bridge hal_telephony_hwservice (hwservice_manager (add find)))",
        "(allow gw_radio_bridge hidl_base_hwservice (hwservice_manager (add)))",
        "(allow radio hal_telephony_hwservice (hwservice_manager (find)))",
        "; Bidirectional Binder IPC between radio (com.android.phone) <-> gw_radio_bridge <-> rild",
        "(allow gw_radio_bridge rild (binder (call transfer)))",
        "(allow rild gw_radio_bridge (binder (call transfer)))",
        "(allow gw_radio_bridge rild (fd (use)))",
        "(allow rild gw_radio_bridge (fd (use)))",
        "(allow radio gw_radio_bridge (binder (call transfer)))",
        "(allow gw_radio_bridge radio (binder (call transfer)))",
        "(allow radio gw_radio_bridge (fd (use)))",
        "(allow gw_radio_bridge radio (fd (use)))",
    ]
    if "system_suspend_control_service" in all_known_types:
        out.append("(allow rild system_suspend_control_service (service_manager (find)))")
    if "system_suspend" in all_known_types:
        out.append("(allow rild system_suspend (binder (call transfer)))")
        out.append("(allow system_suspend rild (binder (call transfer)))")
    if "binder_device" in all_known_types:
        out.append("(allow gw_radio_bridge binder_device (chr_file (ioctl read write map open)))")
    if "hwbinder_device" in all_known_types:
        out.append("(allow gw_radio_bridge hwbinder_device (chr_file (ioctl read write map open)))")
    for prop_t in ("hwservicemanager_prop", "default_prop", "vendor_default_prop", "system_prop", "radio_prop"):
        if prop_t in all_known_types:
            out.append(f"(allow gw_radio_bridge {prop_t} (file (read open getattr map)))")
    out.append(RADIO_CIL_END)
    return out


def patch_existing_radio_mapping(
    existing_cil: str,
    plat_cil: str = "",
    vendor_cil: str = "",
    require_all: bool = True,
    assume_vendor_types: Set[str] | None = None,
) -> str:
    """Idempotently replace or append the marked GW_RADIO_BRIDGE_V1 CIL block in 202504.cil.

    Note: On SM-L705F, `(type rild)` lives in `/vendor/etc/selinux/vendor_sepolicy.cil` and
    `(type hal_radio_service)` lives in `/vendor/etc/selinux/plat_pub_versioned.cil`, NOT in
    `/system/etc/selinux/plat_sepolicy.cil`. When patching an existing 202504.cil without a
    vendor CIL file (e.g. system-only incremental CI), callers may pass
    `assume_vendor_types={"rild", "hal_radio_service"}` (restricted to REQUIRED_VENDOR_RADIO_CIL_TYPES)
    while ALL platform types in REQUIRED_PLAT_RADIO_CIL_TYPES are strictly verified against real
    `(type ...)` / `(typeattribute ...)` declarations in `plat_sepolicy.cil`.
    """
    known: Set[str] = set()
    for txt in (existing_cil, plat_cil, vendor_cil):
        if txt:
            known |= extract_cil_declared_types(txt)
    if not vendor_cil and assume_vendor_types:
        allowed_vendor = set(REQUIRED_VENDOR_RADIO_CIL_TYPES)
        unknown_assumed = set(assume_vendor_types) - allowed_vendor
        if unknown_assumed:
            raise ValueError(
                f"assume_vendor_types may only contain vendor radio types {sorted(allowed_vendor)}, "
                f"got {sorted(unknown_assumed)}"
            )
        known |= set(assume_vendor_types)

    block_lines = generate_radio_bridge_cil(known, require_all=require_all)
    block = "\n".join(block_lines)

    pattern = re.compile(
        rf"{re.escape(RADIO_CIL_BEGIN)}.*?{re.escape(RADIO_CIL_END)}",
        re.DOTALL,
    )
    if pattern.search(existing_cil):
        updated = pattern.sub(block, existing_cil, count=1)
        return updated if updated.endswith("\n") else updated + "\n"

    base = existing_cil.rstrip("\n")
    if not block:
        return base + "\n"
    return f"{base}\n\n{block}\n"


# Core domains participating in Stage-1 + Stage-2 bringup across the API 30 <-> 202504 boundary.
STAGE1_PERMISSIVE_DOMAINS = [
    "init",
    "vendor_init",
    "vendor_insmod",
    "vendor_modprobe",
    "ueventd",
    "watchdogd",
    "vold",
    "vold_prepare_subdirs",
    "apexd",
    "hwservicemanager",
    "servicemanager",
    "vndservicemanager",
    "netd",
    "wificond",
    "wlbtd",
    "hal_wifi_default",
    "hal_wifi_supplicant_default",
    "surfaceflinger",
    "bootanim",
    "gpuservice",
    "zygote",
    "system_server",
    "keystore",
    "gatekeeperd",
    "adbd",
    "shell",
    "hal_graphics_composer_default",
    "hal_graphics_allocator_default",
    "hal_keymaster_default",
    "hal_health_default",
    "hal_health_storage_default",
    "hal_power_default",
    "hal_power_stats_default",
    "hal_light_default",
    "hal_vibrator_default",
    "hal_keymint_default",
    "hal_memtrack_default",
    "tzdaemon",
    "tztsd",
    "init-insmod-sh",
    "vendor_misc_writer",
    "lmkd",
    "storaged",
    "installd",
    "iorapd",
    "platform_app",
    "priv_app",
    "system_app",
    "untrusted_app",
    "untrusted_app_29",
    "untrusted_app_27",
    "untrusted_app_25",
    "gw_oww251_bridge",
]

# Additional hardware/subsystem domains activated in Stage-2 (emitted only if defined in policy).
STAGE2_PERMISSIVE_DOMAINS = [
    "audioserver",
    "bluetooth",
    "nfc",
    "mediadrmserver",
    "mediaserver",
    "mediaextractor",
    "mediaswcodec",
    "cameraserver",
    "hal_sensors_default",
    "hal_audio_default",
    "hal_gatekeeper_default",
    "hal_nfc_default",
    "hal_thermal_default",
    "hal_bluetooth_default",
    "hal_gnss_default",
    "hal_drm_clearkey_aidl",
    "hal_secure_element_default",
    "hal_hyper_default",
    "airoha_gnss_hal",
    "airoha_anld",
    "mtk_agpsd",
    "abox",
    "vendor_sensordebug",
    "emservice",
    "vendor_secril_config_svc",
    # Domains missing from earlier bridge that caused enforcing crashes/denials on A.319:
    # - permissioncontroller_app & radio: dmabuf_system_heap_device RenderThread SIGSEGV
    #   (broke HeyHealthDaily, HeyBreeno/XiaoBu, Bilibili, MobileNetworkSettings)
    # - system_suspend: 150+ sysfs wakeup_count denials blocking S2R deep-sleep accounting
    "permissioncontroller_app",
    "radio",
    "system_suspend",
    "isolated_app",
    "webview_zygote",
    "mediaprovider_app",
    "network_stack",
    "tombstoned",
    "statsd",
    "traced",
]


def patch_plat_sepolicy(plat_txt: str) -> str:
    """Add anon_inode class (common file) to OWW251 plat_sepolicy.cil if absent."""
    if "(class anon_inode " in plat_txt:
        return plat_txt
    m_order = re.search(r"\(classorder \(([^\)]+)\)\)", plat_txt)
    if not m_order:
        raise RuntimeError("Could not locate (classorder (...)) in plat_sepolicy.cil")
    patched = plat_txt.replace(
        m_order.group(0),
        f"(classorder ({m_order.group(1)} anon_inode))",
        1,
    )
    patched += "\n; Added for SM-L705F Android 16 (202504) vendor_sepolicy.cil compatibility\n"
    patched += "(class anon_inode ())\n"
    patched += "(classcommon anon_inode file)\n"
    return patched


def collect_context_types(vendor_selinux_dir: Path) -> Set[str]:
    ctx_types: Set[str] = set()
    for fn in [
        "vendor_file_contexts",
        "vendor_property_contexts",
        "vendor_service_contexts",
        "vendor_hwservice_contexts",
        "vendor_seapp_contexts",
    ]:
        p = vendor_selinux_dir / fn
        if p.exists():
            txt = p.read_text(encoding="utf-8", errors="ignore")
            ctx_types |= set(re.findall(r"u:(?:object_r|r):([A-Za-z0-9_\-]+):", txt))
            ctx_types |= set(re.findall(r"(?:domain|type)=([A-Za-z0-9_\-]+)", txt))
    return ctx_types


def generate_bridge(
    oww_plat_cil: Path,
    oww_sext_cil: Path,
    oww_prod_cil: Path,
    vendor_selinux_dir: Path,
    odm_selinux_dir: Path,
    out_dir: Path,
    permissive_bringup: bool = True,
    enable_radio: bool = False,
) -> tuple[Path, Path]:
    out_dir.mkdir(parents=True, exist_ok=True)

    plat_txt = oww_plat_cil.read_text(encoding="utf-8")
    sext_txt = oww_sext_cil.read_text(encoding="utf-8") if oww_sext_cil.exists() else ""
    prod_txt = oww_prod_cil.read_text(encoding="utf-8") if oww_prod_cil.exists() else ""

    pub_txt = (vendor_selinux_dir / "plat_pub_versioned.cil").read_text(encoding="utf-8")
    vend_txt = (vendor_selinux_dir / "vendor_sepolicy.cil").read_text(encoding="utf-8")
    odm_cil = odm_selinux_dir / "odm_sepolicy.cil"
    odm_txt = odm_cil.read_text(encoding="utf-8") if odm_cil.exists() else ""

    plat_patched = patch_plat_sepolicy(plat_txt)

    all_plat_txt = plat_patched + "\n" + sext_txt + "\n" + prod_txt
    all_vend_txt = pub_txt + "\n" + vend_txt + "\n" + odm_txt

    plat_types = set(re.findall(r"\(type\s+([^\s\)]+)\)", all_plat_txt))
    plat_attrs = set(re.findall(r"\(typeattribute\s+([^\s\)]+)\)", all_plat_txt))
    vend_types = set(re.findall(r"\(type\s+([^\s\)]+)\)", all_vend_txt))
    vend_attrs = set(re.findall(r"\(typeattribute\s+([^\s\)]+)\)", all_vend_txt))

    existing_types = plat_types | vend_types
    existing_attrs = plat_attrs | vend_attrs

    genfs_types = set(
        re.findall(
            r'\(genfscon\s+\S+\s+"[^"]*"\s+\(u\s+object_r\s+([^\s\)]+)',
            vend_txt + "\n" + odm_txt,
        )
    )
    ctx_types = collect_context_types(vendor_selinux_dir)

    missing_types = sorted((genfs_types | ctx_types) - existing_types - existing_attrs)

    lines: List[str] = [
        "; =============================================================================",
        "; OWW251 (Android 11 / API 30) -> SM-L705F (Android 16 / 202504) SEPolicy Bridge",
        "; Auto-generated by porting/oppo-watch-x2-cn/selinux/generate_202504_bridge.py",
        "; =============================================================================",
        "",
        "; --- 1. Missing vendor context / genfs types ---",
    ]
    for t in missing_types:
        lines.append(f"(type {t})")
        lines.append(f"(roletype object_r {t})")
        existing_types.add(t)

    v_fc_types = set()
    v_pc_types = set()
    v_sc_types = set()
    v_hwsc_types = set()
    for fn, target_set in [
        ("vendor_file_contexts", v_fc_types),
        ("vendor_property_contexts", v_pc_types),
        ("vendor_service_contexts", v_sc_types),
        ("vendor_hwservice_contexts", v_hwsc_types),
    ]:
        p = vendor_selinux_dir / fn
        if p.exists():
            txt = p.read_text(encoding="utf-8", errors="ignore")
            target_set |= set(re.findall(r"u:(?:object_r|r):([A-Za-z0-9_\-]+):", txt))

    lines.append("")
    lines.append("; --- 2. Ensure object_r role & base attribute bindings for vendor genfscon/context types ---")
    for t in sorted(genfs_types | ctx_types):
        if t in existing_types:
            lines.append(f"(roletype object_r {t})")
    for t in sorted(v_fc_types):
        if t in existing_types:
            lines.append(f"(typeattributeset file_type ({t}))")
    for t in sorted(v_pc_types):
        if t in existing_types:
            lines.append(f"(typeattributeset property_type ({t}))")
    for t in sorted(v_sc_types):
        if t in existing_types:
            lines.append(f"(typeattributeset service_manager_type ({t}))")
    for t in sorted(v_hwsc_types):
        if t in existing_types:
            lines.append(f"(typeattributeset hwservice_manager_type ({t}))")

    lines.append("")
    lines.append("; --- 3. Map SM-L705F plat_pub_versioned *_202504 typeattributes to OWW251 ---")
    pub_202504 = sorted(set(re.findall(r"\(typeattribute\s+([^\s\)]+_202504)\)", pub_txt)))
    mapped_count = 0
    for attr in pub_202504:
        base = attr[: -len("_202504")]
        if base in plat_types or base in plat_attrs or base in missing_types or base in vend_types:
            lines.append(f"(typeattributeset {attr} ({base}))")
            mapped_count += 1

    lines.append("")
    lines.append("; --- 4. Dedicated Stage-1 HAL bridge & diagnostic domain ---")
    lines.extend(
        [
            "(type gw_oww251_bridge)",
            "(type gw_oww251_bridge_exec)",
            "(roletype r gw_oww251_bridge)",
            "(roletype object_r gw_oww251_bridge)",
            "(roletype object_r gw_oww251_bridge_exec)",
            "(typeattributeset domain (gw_oww251_bridge))",
            "(typeattributeset file_type (gw_oww251_bridge_exec))",
            "(typeattributeset exec_type (gw_oww251_bridge_exec))",
            "(typeattributeset system_file_type (gw_oww251_bridge_exec))",
            "(typeattributeset mlstrustedsubject (gw_oww251_bridge))",
            "(typeattributeset binder_in_vendor_violators (gw_oww251_bridge))",
            "(typeattributeset coredomain (gw_oww251_bridge))",
            "(typetransition init gw_oww251_bridge_exec process gw_oww251_bridge)",
            "(allow init gw_oww251_bridge_exec (file (read getattr map execute open)))",
            "(allow init gw_oww251_bridge (process (transition rlimitinh siginh noatsecure)))",
            "(allow init hwservicemanager (process (noatsecure)))",
            "(allow init servicemanager (process (noatsecure)))",
            "(allow gw_oww251_bridge gw_oww251_bridge_exec (file (read getattr map execute entrypoint open)))",
            "; Explicit IPC / DRM / Gralloc / Binder / Cache allow rules for defense-in-depth",
            "(allow gw_oww251_bridge servicemanager (binder (call transfer)))",
            "(allow gw_oww251_bridge hwservicemanager (binder (call transfer)))",
            "(allow gw_oww251_bridge surfaceflinger (binder (call transfer)))",
            "(allow surfaceflinger gw_oww251_bridge (binder (call transfer)))",
            "(allow gw_oww251_bridge surfaceflinger (fd (use)))",
            "(allow surfaceflinger gw_oww251_bridge (fd (use)))",
            "(allow gw_oww251_bridge hal_graphics_allocator_default (binder (call transfer)))",
            "(allow hal_graphics_allocator_default gw_oww251_bridge (binder (call transfer)))",
            "(allow gw_oww251_bridge hal_graphics_allocator_default (fd (use)))",
            "(allow hal_graphics_allocator_default gw_oww251_bridge (fd (use)))",
            "(allow gw_oww251_bridge vold (binder (call transfer)))",
            "(allow vold gw_oww251_bridge (binder (call transfer)))",
            "(allow gw_oww251_bridge system_server (binder (call transfer)))",
            "(allow system_server gw_oww251_bridge (binder (call transfer)))",
            "(allow gw_oww251_bridge bootanim (binder (call transfer)))",
            "(allow bootanim gw_oww251_bridge (binder (call transfer)))",
            "(allow gw_oww251_bridge gpu_device (chr_file (ioctl read write getattr map open)))",
            "(allow gw_oww251_bridge graphics_device (chr_file (ioctl read write getattr map open)))",
            "(allow gw_oww251_bridge graphics_device (dir (search getattr open read)))",
            "(allow gw_oww251_bridge device (chr_file (ioctl read write getattr map open)))",
            "(allow gw_oww251_bridge sysfs (file (read write getattr open)))",
            "(allow gw_oww251_bridge sysfs (dir (search read open getattr)))",
            "(allow gw_oww251_bridge cache_file (dir (create read write add_name remove_name search getattr open)))",
            "(allow gw_oww251_bridge cache_file (file (create read write append unlink getattr setattr open)))",
            "(allow gw_oww251_bridge self (capability (sys_admin sys_nice dac_override dac_read_search net_admin)))",
            "; Allow SurfaceFlinger / bootanim / apps to call SM-L705F AIDL allocator & Mali GPU",
            "(allow surfaceflinger hal_graphics_allocator_default (binder (call transfer)))",
            "(allow hal_graphics_allocator_default surfaceflinger (binder (call transfer)))",
            "(allow surfaceflinger gpu_device (chr_file (ioctl read write getattr map open)))",
            "(allow bootanim gpu_device (chr_file (ioctl read write getattr map open)))",
            "(allow system_server gpu_device (chr_file (ioctl read write getattr map open)))",
            "(allow appdomain gpu_device (chr_file (ioctl read write getattr map open)))",
            "(allow hwservicemanager gw_oww251_bridge (binder (call transfer)))",
            "(allow hwservicemanager gw_oww251_bridge (dir (search)))",
            "(allow hwservicemanager gw_oww251_bridge (file (read open getattr)))",
            "(allow hwservicemanager gw_oww251_bridge (process (getattr)))",
            "(allow servicemanager gw_oww251_bridge (dir (search)))",
            "(allow servicemanager gw_oww251_bridge (file (read open getattr)))",
            "(allow servicemanager gw_oww251_bridge (process (getattr)))",
            "(allow gw_oww251_bridge hal_graphics_allocator_hwservice (hwservice_manager (add find)))",
            "(allow gw_oww251_bridge hal_graphics_composer_hwservice (hwservice_manager (add find)))",
            "(allow gw_oww251_bridge hal_keymaster_hwservice (hwservice_manager (add find)))",
            "(allow gw_oww251_bridge hal_health_hwservice (hwservice_manager (add find)))",
            "(allow gw_oww251_bridge hidl_base_hwservice (hwservice_manager (add)))",
            "(allow gw_oww251_bridge default_android_service (service_manager (add find)))",
            "; Explicit Stage-1 Wi-Fi ADB (:5555) defense-in-depth allow rules",
            "(allow adbd self (tcp_socket (create ioctl read write getattr setattr lock append bind connect listen accept getopt setopt shutdown)))",
            "(allow adbd port (tcp_socket (name_bind)))",
            "(allow adbd node (tcp_socket (node_bind)))",
            "(allow adbd cache_file (dir (search getattr open read)))",
            "(allow adbd cache_file (file (read getattr open)))",
            "(allow gw_oww251_bridge adb_keys_file (dir (create read write add_name remove_name search getattr setattr open)))",
            "(allow gw_oww251_bridge adb_keys_file (file (create read write unlink getattr setattr open)))",
            "(allow gw_oww251_bridge system_data_file (dir (search getattr open read)))",
            "; Explicit Stage-2 HAL bridge hwservice, ctl.start, and direct vendor HAL rules",
            "(allow gw_oww251_bridge hal_sensors_hwservice (hwservice_manager (add find)))",
            "(allow gw_oww251_bridge hal_audio_hwservice (hwservice_manager (add find)))",
            "(allow gw_oww251_bridge hal_wifi_hwservice (hwservice_manager (add find)))",
            "(allow gw_oww251_bridge hal_wifi_supplicant_hwservice (hwservice_manager (add find)))",
            "(allow gw_oww251_bridge hal_light_hwservice (hwservice_manager (add find)))",
            "(allow gw_oww251_bridge hal_gatekeeper_hwservice (hwservice_manager (add find)))",
            "(allow gw_oww251_bridge hal_nfc_hwservice (hwservice_manager (add find)))",
            "(allow gw_oww251_bridge hal_thermal_hwservice (hwservice_manager (add find)))",
            "(allow gw_oww251_bridge ctl_start_prop (property_service (set)))",
            "(allow gw_oww251_bridge ctl_default_prop (property_service (set)))",
            "(allow gw_oww251_bridge property_socket (sock_file (write)))",
            "(allow gw_oww251_bridge init (unix_stream_socket (connectto)))",
            "(allow gw_oww251_bridge self (capability (net_raw)))",
            "(allow gw_oww251_bridge self (capability2 (block_suspend wake_alarm)))",
            "(allow gw_oww251_bridge self (netlink_generic_socket (create bind getattr setopt read write)))",
        ]
    )

    all_known_types = existing_types | {"gw_oww251_bridge", "gw_oww251_health"}
    # Dedicated SELinux domain for android.hardware.health@2.1-service.bridge so ccic_device
    # (/dev/batt_misc) access is scoped ONLY to the genuine WPC ADT authenticator, never shared
    # with unrelated HAL bridges in gw_oww251_bridge.
    lines.extend(
        [
            "; --- 4b. Dedicated Health + WPC ADT Authenticator domain ---",
            "(type gw_oww251_health)",
            "(type gw_oww251_health_exec)",
            "(roletype r gw_oww251_health)",
            "(roletype object_r gw_oww251_health)",
            "(roletype object_r gw_oww251_health_exec)",
            "(typeattributeset domain (gw_oww251_health))",
            "(typeattributeset file_type (gw_oww251_health_exec))",
            "(typeattributeset exec_type (gw_oww251_health_exec))",
            "(typeattributeset system_file_type (gw_oww251_health_exec))",
            "(typeattributeset mlstrustedsubject (gw_oww251_health))",
            "(typeattributeset binder_in_vendor_violators (gw_oww251_health))",
            "(typeattributeset coredomain (gw_oww251_health))",
            "(typetransition init gw_oww251_health_exec process gw_oww251_health)",
            "(allow init gw_oww251_health_exec (file (read getattr map execute open)))",
            "(allow init gw_oww251_health (process (transition rlimitinh siginh noatsecure)))",
            "(allow gw_oww251_health gw_oww251_health_exec (file (read getattr map execute entrypoint open)))",
            "; Backward-compatibility for legacy x2 RC files still launching health under gw_oww251_bridge",
            "(allow gw_oww251_bridge gw_oww251_health_exec (file (read getattr map execute entrypoint open)))",
            "(allow gw_oww251_health hwservicemanager (binder (call transfer)))",
            "(allow hwservicemanager gw_oww251_health (binder (call transfer)))",
            "(allow hwservicemanager gw_oww251_health (dir (search)))",
            "(allow hwservicemanager gw_oww251_health (file (read open getattr)))",
            "(allow hwservicemanager gw_oww251_health (process (getattr)))",
            "(allow gw_oww251_health hal_health_hwservice (hwservice_manager (add find)))",
            "(allow gw_oww251_health hidl_base_hwservice (hwservice_manager (add)))",
            "(allow gw_oww251_health system_server (binder (call transfer)))",
            "(allow system_server gw_oww251_health (binder (call transfer)))",
            "(allow gw_oww251_health self (capability2 (wake_alarm)))",
            "(allow gw_oww251_health self (netlink_kobject_uevent_socket (create bind getattr setopt read)))",
            "(allow gw_oww251_health device (dir (search open read getattr)))",
            "(allow gw_oww251_health device (file (read open getattr)))",
            "(allow gw_oww251_health sysfs (dir (search read open getattr)))",
            "(allow gw_oww251_health sysfs (file (read write open getattr)))",
            "(allow gw_oww251_health sysfs (lnk_file (read getattr)))",
        ]
    )
    if "storaged" in all_known_types:
        lines.append("(allow gw_oww251_health storaged (binder (call transfer)))")
        lines.append("(allow storaged gw_oww251_health (binder (call transfer)))")
    for h_sysfs in ("sysfs_battery", "sysfs_batteryinfo", "sysfs_power"):
        if h_sysfs in all_known_types:
            lines.append(f"(allow gw_oww251_health {h_sysfs} (dir (search read open getattr)))")
            lines.append(f"(allow gw_oww251_health {h_sysfs} (file (read write open getattr)))")
            lines.append(f"(allow gw_oww251_health {h_sysfs} (lnk_file (read getattr)))")
    for h_prop in ("hwservicemanager_prop", "default_prop", "vendor_default_prop", "system_prop", "proc_uptime"):
        if h_prop in all_known_types:
            lines.append(f"(allow gw_oww251_health {h_prop} (file (read open getattr map)))")
    if "hwbinder_device" in all_known_types:
        lines.append("(allow gw_oww251_health hwbinder_device (chr_file (ioctl read write map open)))")
    if "ccic_device" in all_known_types:
        lines.append("(allow gw_oww251_health ccic_device (chr_file (ioctl read write open getattr)))")
        lines.append("(allowx gw_oww251_health ccic_device (ioctl chr_file (0x4200)))")
    if "sysfs_lcd_writable" in all_known_types:
        lines.append("(allow gw_oww251_bridge sysfs_lcd_writable (file (open read write getattr)))")
    if "input_device" in all_known_types:
        lines.append("(allow gw_oww251_bridge input_device (dir (search read open getattr)))")
        lines.append("(allow gw_oww251_bridge input_device (chr_file (ioctl read write open getattr)))")
    if "uhid_device" in all_known_types:
        lines.append("(allow gw_oww251_bridge uhid_device (chr_file (ioctl read write open getattr)))")
    if "system_data_file" in all_known_types:
        lines.append("(allow gw_oww251_bridge system_data_file (dir (add_name remove_name write search open read getattr)))")
        lines.append("(allow gw_oww251_bridge system_data_file (file (create read write unlink rename getattr setattr open)))")
    lines.append("(allow gw_oww251_bridge self (udp_socket (create ioctl read write getattr setattr bind connect getopt setopt shutdown)))")
    lines.append("(allow gw_oww251_bridge self (unix_dgram_socket (create ioctl read write getattr setattr bind connect getopt setopt shutdown sendto)))")
    if "node" in all_known_types:
        lines.append("(allow gw_oww251_bridge node (udp_socket (node_bind)))")
    if "port" in all_known_types:
        lines.append("(allow gw_oww251_bridge port (udp_socket (name_bind)))")
    if "deamonserver_service" in all_known_types:
        lines.append("(allow gw_oww251_bridge deamonserver_service (service_manager (add find)))")
        if "system_server" in all_known_types:
            lines.append("(allow system_server deamonserver_service (service_manager (find)))")
    if "sensorservice_service" in all_known_types:
        lines.append("(allow gw_oww251_bridge sensorservice_service (service_manager (find)))")
    if "power_service" in all_known_types:
        lines.append("(allow gw_oww251_bridge power_service (service_manager (find)))")
    for svc_t in ("window_service", "activity_service", "hal_nfc_service", "hal_power_service"):
        if svc_t in all_known_types:
            lines.append(f"(allow gw_oww251_bridge {svc_t} (service_manager (find)))")
    if "hal_nfc_hwservice" in all_known_types and "nfc" in all_known_types:
        lines.append("(allow nfc hal_nfc_hwservice (hwservice_manager (find)))")
    if "hal_semsensor_service" in all_known_types:
        lines.append("(allow gw_oww251_bridge hal_semsensor_service (service_manager (find)))")
    if "hal_vibrator_service" in all_known_types:
        lines.append("(allow gw_oww251_bridge hal_vibrator_service (service_manager (find)))")
    if "default_android_hwservice" in all_known_types:
        lines.append("(allow gw_oww251_bridge default_android_hwservice (hwservice_manager (add find)))")
        if "system_server" in all_known_types:
            lines.append("(allow system_server default_android_hwservice (hwservice_manager (find)))")
    if "linearmotor_service" in all_known_types:
        for lm_dom in ("permissioncontroller_app", "radio", "platform_app", "priv_app", "system_app",
                       "untrusted_app", "untrusted_app_29", "untrusted_app_27", "untrusted_app_25"):
            if lm_dom in all_known_types:
                lines.append(f"(allow {lm_dom} linearmotor_service (service_manager (find)))")
    if "dmabuf_system_heap_device" in all_known_types:
        # Defense-in-depth for Exynos Mali-G68 gralloc4 import_exynos_ion_handles() on Linux 6.1
        # (fixes RenderThread SIGSEGV in permissioncontroller_app, radio, engineermode_app, and all app domains).
        for heap_dom in ("permissioncontroller_app", "radio", "platform_app", "priv_app", "system_app",
                         "engineermode_app",
                         "untrusted_app", "untrusted_app_29", "untrusted_app_27", "untrusted_app_25",
                         "isolated_app", "mediaprovider_app", "network_stack", "bluetooth", "nfc",
                         "surfaceflinger", "system_server", "bootanim", "mediacodec", "gw_oww251_bridge"):
            if heap_dom in all_known_types:
                lines.append(f"(allow {heap_dom} dmabuf_system_heap_device (chr_file (ioctl read write open getattr map)))")
    if "sysfs" in all_known_types:
        lines.append("(allow gw_oww251_bridge sysfs (file (read write open getattr)))")
        lines.append("(allow gw_oww251_bridge sysfs (dir (search read open getattr)))")
        lines.append("(allow gw_oww251_bridge sysfs (lnk_file (read getattr)))")
        if "system_suspend" in all_known_types:
            lines.append("(allow system_suspend sysfs (dir (read open search getattr)))")
            lines.append("(allow system_suspend sysfs (file (read open getattr)))")
            lines.append("(allow system_suspend sysfs (lnk_file (read getattr)))")
    if "sysfs_wakeup" in all_known_types and "system_suspend" in all_known_types:
        lines.append("(allow system_suspend sysfs_wakeup (dir (read open search getattr)))")
        lines.append("(allow system_suspend sysfs_wakeup (file (read open getattr)))")
    lines.append("(allow gw_oww251_bridge self (netlink_kobject_uevent_socket (create bind getattr setopt read)))")
    for sysfs_t in ("sysfs_battery", "sysfs_batteryinfo", "sysfs_power", "sysfs_sec_tsp",
                    "sysfs_devices_system_cpu",
                    "sysfs_sensors", "sysfs_sensor_writable", "sysfs_ski_display_writable",
                    "sysfs_vibrator", "sysfs_vib", "sysfs_leds", "sysfs_nfc_writable"):
        if sysfs_t in all_known_types:
            lines.append(f"(allow gw_oww251_bridge {sysfs_t} (dir (search read open getattr)))")
            lines.append(f"(allow gw_oww251_bridge {sysfs_t} (file (read write open getattr)))")
            lines.append(f"(allow gw_oww251_bridge {sysfs_t} (lnk_file (read getattr)))")
    # Read-only access to /sys/class/thermal/thermal_zone* (sysfs_thermal) for oww_thermal_bridge
    # (never grant write so kernel thermal trips cannot be modified by userspace bridges).
    if "sysfs_thermal" in all_known_types:
        lines.append("(allow gw_oww251_bridge sysfs_thermal (dir (search read open getattr)))")
        lines.append("(allow gw_oww251_bridge sysfs_thermal (file (read open getattr)))")
        lines.append("(allow gw_oww251_bridge sysfs_thermal (lnk_file (read getattr)))")
    # Minimal Enforcing cpuset access for composer_drm_bridge screen-off LITTLE core capping & restore.
    for cg_t in ("cgroup", "cgroup_v2"):
        if cg_t in all_known_types:
            lines.append(f"(allow gw_oww251_bridge {cg_t} (dir (search read open getattr)))")
            lines.append(f"(allow gw_oww251_bridge {cg_t} (file (read write open getattr)))")
    for fd_dom in ("platform_app", "priv_app", "system_app", "untrusted_app", "untrusted_app_29",
                   "untrusted_app_27", "untrusted_app_25", "permissioncontroller_app", "radio"):
        if fd_dom in all_known_types:
            lines.append(f"(allow gw_oww251_bridge {fd_dom} (fd (use)))")
    for exec_t in ("toolbox_exec", "shell_exec", "system_file"):
        if exec_t in all_known_types:
            lines.append(f"(allow gw_oww251_bridge {exec_t} (file (read open getattr map execute execute_no_trans)))")
    if "device" in all_known_types:
        lines.append("(allow gw_oww251_bridge device (dir (create read write add_name remove_name rmdir search open getattr)))")
        lines.append("(allow gw_oww251_bridge device (file (create read write unlink rename getattr setattr open)))")
        # This volatile marker is created by Composer under /dev on each boot.
        # Name the file, not all regular files of the otherwise generic device type.
        lines.append("(type gw_oww251_display_state)")
        lines.append("(roletype object_r gw_oww251_display_state)")
        if "dev_type" in existing_attrs:
            lines.append("(typeattributeset dev_type (gw_oww251_display_state))")
        lines.append('(typetransition gw_oww251_bridge device file ".oww251_display_off" gw_oww251_display_state)')
        lines.append("(allow gw_oww251_bridge gw_oww251_display_state (file (create read write open getattr setattr)))")
        lines.append("(allow gw_oww251_health gw_oww251_display_state (file (read open getattr)))")
        # Older policy versions do not define the inotify permission.
        if re.search(r"\((?:common|class)\s+file\s+\([^)]*\bwatch\b", all_plat_txt):
            for dom in ("gw_oww251_bridge", "gw_oww251_health"):
                lines.append(f"(allow {dom} gw_oww251_display_state (file (watch)))")
    for misc_t in ("adb_data_file", "proc_uptime", "hwservicemanager_prop"):
        if misc_t in all_known_types:
            lines.append(f"(allow gw_oww251_bridge {misc_t} (dir (search read open getattr)))")
            lines.append(f"(allow gw_oww251_bridge {misc_t} (file (read open getattr map)))")
    if "bootanim" in all_known_types:
        lines.append("(allow gw_oww251_bridge bootanim (fd (use)))")
    if "keystore" in all_known_types:
        lines.append("(allow keystore gw_oww251_bridge (binder (call transfer)))")
        lines.append("(allow gw_oww251_bridge keystore (binder (call transfer)))")
    if "wear_preset" in all_known_types and "dalvikcache_data_file" in all_known_types:
        lines.append("(allow wear_preset dalvikcache_data_file (dir (search read open getattr setattr)))")
        lines.append("(allow wear_preset dalvikcache_data_file (file (read open getattr setattr)))")
    if "rild" in all_known_types:
        for prop_t in ("default_prop", "system_prop"):
            if prop_t in all_known_types:
                lines.append(f"(allow rild {prop_t} (file (read open getattr map)))")
        if "servicemanager" in all_known_types:
            lines.append("(allow rild servicemanager (binder (call transfer)))")
    if enable_radio:
        lines.extend(generate_radio_bridge_cil(all_known_types, require_all=True))
    if "nfc_data_file" in all_known_types and "nfc" in all_known_types:
        lines.append("(allow nfc nfc_data_file (dir (create read write add_name remove_name search open getattr)))")
        lines.append("(allow nfc nfc_data_file (file (create read write unlink rename getattr setattr open)))")
    if "system_server" in all_known_types:
        lines.append("(allow gw_oww251_bridge system_server (fd (use)))")
        lines.append("(allow system_server gw_oww251_bridge (fd (use)))")
        lines.append("(allow system_server gw_oww251_bridge (fifo_file (read write getattr)))")
    if "mediacodec" in all_known_types and "default_prop" in all_known_types:
        # SM-L705F Android 16 samsung.hardware.media.c2-service reads media.c2.hal.selection (default_prop)
        lines.append("(allow mediacodec default_prop (file (read open getattr map)))")
    if "init-insmod-sh" in all_known_types:
        # Allow SM-L705F /vendor/bin/init.insmod.sh to execute our /system/bin/modprobe wrapper
        # (toolbox_exec -> shell_exec -> /vendor/bin/modprobe -> vendor_modprobe transition).
        for t in ("toolbox_exec", "shell_exec", "vendor_toolbox_exec"):
            if t in all_known_types:
                lines.append(f"(allow init-insmod-sh {t} (file (ioctl read getattr lock map execute open execute_no_trans)))")
        if "vendor_modprobe" in all_known_types and "vendor_toolbox_exec" in all_known_types:
            lines.append("(allow init-insmod-sh vendor_modprobe (process (transition)))")
            lines.append("(typetransition init-insmod-sh vendor_toolbox_exec process vendor_modprobe)")

    # Android 11 -> Android 16 /proc/bootconfig read permissions for libbacktrace bootconfig shim
    if "proc_bootconfig" in all_known_types:
        lines.append('(genfscon proc "/bootconfig" (u object_r proc_bootconfig ((s0) (s0))))')
    for bc_dom in ("init", "ueventd", "vold", "servicemanager", "vendor_init", "gw_oww251_bridge"):
        if bc_dom in all_known_types:
            if "proc" in all_known_types:
                lines.append(f"(allow {bc_dom} proc (file (ioctl read getattr lock map open)))")
            if "proc_bootconfig" in all_known_types:
                lines.append(f"(allow {bc_dom} proc_bootconfig (file (ioctl read getattr lock map open)))")

    # Bidirectional Binder + FD rules between gw_oww251_bridge and Stage-2 platform/vendor peers
    stage2_bridge_peers = [
        "audioserver",
        "bluetooth",
        "nfc",
        "wificond",
        "gatekeeperd",
        "hal_sensors_default",
        "hal_audio_default",
        "hal_wifi_default",
        "hal_wifi_supplicant_default",
        "hal_light_default",
        "hal_gatekeeper_default",
        "hal_nfc_default",
        "hal_vibrator_default",
        "hal_power_default",
    ]
    for peer in stage2_bridge_peers:
        if peer in all_known_types:
            lines.append(f"(allow gw_oww251_bridge {peer} (binder (call transfer)))")
            lines.append(f"(allow {peer} gw_oww251_bridge (binder (call transfer)))")
            lines.append(f"(allow gw_oww251_bridge {peer} (fd (use)))")
            lines.append(f"(allow {peer} gw_oww251_bridge (fd (use)))")

    # Bidirectional abstract Unix SOCK_DGRAM IPC between libbluetooth_shim (bluetooth) and dccservice_stub (gw_oww251_bridge)
    # for @gw_oww251_oaf_dm_bridge (MCU->OAF replies) and @gw_oww251_dcc_events (dynamic ANCS 7216 sync).
    if "bluetooth" in all_known_types:
        lines.append("(allow bluetooth gw_oww251_bridge (unix_dgram_socket (sendto)))")
        lines.append("(allow gw_oww251_bridge bluetooth (unix_dgram_socket (sendto)))")
        if "device" in all_known_types:
            # Bluetooth needs only read access to the named state marker.
            lines.append("(allow bluetooth gw_oww251_display_state (file (read open getattr)))")

    # Direct Stage-2 HAL IPC (bluetooth@1.0, gnss@2.1, vibrator AIDL, power AIDL, audio FMQ FD sharing)
    if "system_server" in all_known_types and "hal_power_service" in all_known_types:
        lines.append("(allow system_server hal_power_service (service_manager (find)))")
    direct_ipc_pairs = [
        ("bluetooth", "hal_bluetooth_default"),
        ("system_server", "hal_gnss_default"),
        ("system_server", "hal_vibrator_default"),
        ("system_server", "hal_power_default"),
        ("audioserver", "hal_audio_default"),
    ]
    for src_dom, dst_dom in direct_ipc_pairs:
        if src_dom in all_known_types and dst_dom in all_known_types:
            lines.append(f"(allow {src_dom} {dst_dom} (binder (call transfer)))")
            lines.append(f"(allow {dst_dom} {src_dom} (binder (call transfer)))")
            lines.append(f"(allow {src_dom} {dst_dom} (fd (use)))")
            lines.append(f"(allow {dst_dom} {src_dom} (fd (use)))")

    # Silence recurring runtime auditd AVC storms observed on OWW261 A.318 / SM-L705F
    # (major standby wakeup & logd overhead reduction + clean NFC/media/RenderThread operation).
    if "storaged" in all_known_types:
        lines.append("(allow gw_oww251_bridge storaged (binder (call transfer)))")
        lines.append("(allow storaged gw_oww251_bridge (binder (call transfer)))")
    if "system_server" in all_known_types:
        lines.append("(allow gw_oww251_bridge system_server (unix_stream_socket (read write getattr getopt setopt)))")
        lines.append("(allow system_server gw_oww251_bridge (unix_stream_socket (read write getattr getopt setopt)))")
    if "settings_service" in all_known_types:
        lines.append("(allow gw_oww251_bridge settings_service (service_manager (find)))")
    for app_dom in ("system_app", "platform_app", "priv_app", "engineermode_app", "untrusted_app",
                    "untrusted_app_29", "untrusted_app_27", "untrusted_app_25"):
        if app_dom in all_known_types:
            if app_dom in ("system_app", "platform_app", "priv_app"):
                lines.append(f"(allow {app_dom} gw_oww251_bridge (binder (call transfer)))")
                lines.append(f"(allow gw_oww251_bridge {app_dom} (binder (call transfer)))")
            if "vendor_default_prop" in all_known_types:
                lines.append(f"(allow {app_dom} vendor_default_prop (file (read open getattr map)))")
            if "default_android_service" in all_known_types:
                lines.append(f"(allow {app_dom} default_android_service (service_manager (find)))")
    if "system_app" in all_known_types and "tmpfs" in all_known_types:
        lines.append("(allow system_app tmpfs (file (read write getattr map)))")
    if "hal_nfc_default" in all_known_types:
        if "servicemanager" in all_known_types:
            lines.append("(allow hal_nfc_default servicemanager (binder (call transfer)))")
        if "default_android_service" in all_known_types:
            lines.append("(allow hal_nfc_default default_android_service (service_manager (add find)))")
        if "hal_nfc_service" in all_known_types:
            lines.append("(allow hal_nfc_default hal_nfc_service (service_manager (add find)))")
        if "default_prop" in all_known_types:
            lines.append("(allow hal_nfc_default default_prop (file (read open getattr map)))")
    if "hal_sensors_default" in all_known_types:
        if "sysfs_ski_display_writable" in all_known_types:
            lines.append("(allow hal_sensors_default sysfs_ski_display_writable (dir (search read open getattr)))")
            lines.append("(allow hal_sensors_default sysfs_ski_display_writable (file (read open getattr)))")
        if "sysfs_ski_display_readable" in all_known_types:
            lines.append("(allow hal_sensors_default sysfs_ski_display_readable (dir (search read open getattr)))")
            lines.append("(allow hal_sensors_default sysfs_ski_display_readable (file (read open getattr)))")
    if "mediaserver" in all_known_types:
        if "mediaextractor_tmpfs" in all_known_types:
            lines.append("(allow mediaserver mediaextractor_tmpfs (file (read write getattr map)))")
        if "vendor_audio_prop" in all_known_types:
            lines.append("(allow mediaserver vendor_audio_prop (file (read open getattr map)))")
    if "mediaswcodec" in all_known_types:
        if "tmpfs" in all_known_types:
            lines.append("(allow mediaswcodec tmpfs (file (read write getattr map)))")
        if "appdomain_tmpfs" in all_known_types:
            lines.append("(allow mediaswcodec appdomain_tmpfs (file (read write getattr map)))")
        if "dmabuf_system_heap_device" in all_known_types:
            lines.append("(allow mediaswcodec dmabuf_system_heap_device (chr_file (ioctl read write open getattr map)))")

    if permissive_bringup:
        lines.append("")
        lines.append("; --- 5. Stage-1 + Stage-2 bringup per-domain permissive (honored by SM-L705F permissive_map) ---")
        seen_perm: Set[str] = set()
        for dom in STAGE1_PERMISSIVE_DOMAINS + STAGE2_PERMISSIVE_DOMAINS:
            if dom in all_known_types and dom not in seen_perm:
                lines.append(f"(typepermissive {dom})")
                seen_perm.add(dom)

    out_plat = out_dir / "plat_sepolicy.cil"
    out_map = out_dir / "202504.cil"
    out_sha = out_dir / "plat_sepolicy_and_mapping.sha256"
    out_plat.write_text(plat_patched, encoding="utf-8")
    out_map.write_text("\n".join(lines) + "\n", encoding="utf-8")
    out_sha.write_text(
        compute_plat_sepolicy_sha256(out_plat.read_bytes(), out_map.read_bytes()),
        encoding="ascii",
    )

    print(
        f"[SELinux Bridge] Generated {out_plat.name} ({out_plat.stat().st_size} B) "
        f"and {out_map.name} ({out_map.stat().st_size} B): "
        f"{mapped_count}/{len(pub_202504)} *_202504 attrs mapped, "
        f"{len(missing_types)} missing types declared, "
        f"permissive_bringup={permissive_bringup}"
    )
    return out_plat, out_map


def main() -> None:
    ap = argparse.ArgumentParser(description="Generate OWW251 -> SM-L705F 202504 SELinux bridge CIL")
    ap.add_argument("--oww-plat", required=True, type=Path)
    ap.add_argument("--oww-sext", required=True, type=Path)
    ap.add_argument("--oww-prod", required=True, type=Path)
    ap.add_argument("--vendor-selinux", required=True, type=Path)
    ap.add_argument("--odm-selinux", required=True, type=Path)
    ap.add_argument("--out-dir", required=True, type=Path)
    ap.add_argument("--no-permissive", action="store_true")
    ap.add_argument("--enable-radio", action="store_true", help="Include X3 enforcing gw_radio_bridge & rild AIDL radio rules (fails if required types missing)")
    ap.add_argument("--secilc", type=Path, help="Optional host secilc path to compile-verify")
    ap.add_argument("--checkfc", type=Path, help="Optional host checkfc path to verify file_contexts")
    ap.add_argument("--oww-plat-fc", type=Path, help="Optional OWW251 plat_file_contexts for checkfc")
    ap.add_argument("--oww-plat-sc", type=Path, help="Optional OWW251 plat_service_contexts to patch with linearmotor_service")
    ap.add_argument("--oww-sext-fc", type=Path, help="Optional OWW251 system_ext_file_contexts to clean & checkfc")
    ap.add_argument("--oww-prod-fc", type=Path, help="Optional OWW251 product_file_contexts for 5-partition checkfc")
    args = ap.parse_args()

    out_plat, out_map = generate_bridge(
        oww_plat_cil=args.oww_plat,
        oww_sext_cil=args.oww_sext,
        oww_prod_cil=args.oww_prod,
        vendor_selinux_dir=args.vendor_selinux,
        odm_selinux_dir=args.odm_selinux,
        out_dir=args.out_dir,
        permissive_bringup=not args.no_permissive,
        enable_radio=args.enable_radio,
    )

    if args.oww_plat_fc:
        vfc = args.vendor_selinux / "vendor_file_contexts"
        vendor_regexes: Set[str] = set()
        vfc_txt = ""
        if vfc.exists():
            vfc_txt = vfc.read_text(encoding="utf-8")
            for line in vfc_txt.splitlines():
                s = line.strip()
                if s and not s.startswith("#"):
                    vendor_regexes.add(s.split()[0])

        plat_fc_lines: List[str] = []
        seen_regexes: Set[str] = set(vendor_regexes)
        for line in args.oww_plat_fc.read_text(encoding="utf-8").splitlines():
            s = line.strip()
            if s and not s.startswith("#"):
                rx = s.split()[0]
                if rx in seen_regexes:
                    continue
                seen_regexes.add(rx)
            plat_fc_lines.append(line)

        plat_fc_lines.extend(
            [
                "",
                "# --- SM-L705F OWW251 Stage-1 + Stage-2 HAL bridge & diagnostic executables ---",
                "/system/bin/hw/android\\.hardware\\.graphics\\.allocator@4\\.0-service\\.bridge   u:object_r:gw_oww251_bridge_exec:s0",
                "/system/bin/hw/android\\.hardware\\.graphics\\.composer@2\\.1-service\\.bridge    u:object_r:gw_oww251_bridge_exec:s0",
                "/system/bin/hw/android\\.hardware\\.keymaster@4\\.0-service\\.soft               u:object_r:gw_oww251_bridge_exec:s0",
                "/system/bin/hw/android\\.hardware\\.health@2\\.1-service\\.bridge                u:object_r:gw_oww251_health_exec:s0",
                "/system/bin/hw/android\\.hardware\\.sensors@2\\.1-service\\.bridge               u:object_r:gw_oww251_bridge_exec:s0",
                "/system/bin/hw/android\\.hardware\\.audio@6\\.0-service\\.bridge                 u:object_r:gw_oww251_bridge_exec:s0",
                "/system/bin/hw/android\\.hardware\\.wifi@1\\.4-service\\.bridge                  u:object_r:gw_oww251_bridge_exec:s0",
                "/system/bin/hw/android\\.hardware\\.wifi\\.supplicant@1\\.3-service\\.bridge     u:object_r:gw_oww251_bridge_exec:s0",
                "/system/bin/hw/android\\.hardware\\.light@2\\.0-service\\.bridge                 u:object_r:gw_oww251_bridge_exec:s0",
                "/system/bin/hw/android\\.hardware\\.gatekeeper@1\\.0-service\\.bridge            u:object_r:gw_oww251_bridge_exec:s0",
                "/system/bin/hw/android\\.hardware\\.nfc@1\\.2-service\\.bridge                   u:object_r:gw_oww251_bridge_exec:s0",
                "/system/bin/hw/android\\.hardware\\.thermal@2\\.0-service\\.bridge               u:object_r:gw_oww251_bridge_exec:s0",
                *([RADIO_FILE_CONTEXT_ENTRY] if args.enable_radio else []),
                "/system/bin/dccservice_stub                                                      u:object_r:gw_oww251_bridge_exec:s0",
                "/system/bin/gw_bezel_daemon                                                      u:object_r:gw_oww251_bridge_exec:s0",
                "/system/bin/gw_oww251_diag\\.sh                                                  u:object_r:gw_oww251_bridge_exec:s0",
                "/system/bin/gw_seed_reserve\\.sh                                                 u:object_r:gw_oww251_bridge_exec:s0",
                "# --- Linux 6.1 DMA-BUF heaps (SM-L705F mediacodec / gralloc4 / surfaceflinger) ---",
                "/dev/dma_heap/system                                                             u:object_r:dmabuf_system_heap_device:s0",
                "/dev/dma_heap/system-uncached                                                    u:object_r:dmabuf_system_heap_device:s0",
                "/dev/dma_heap/system-secure                                                      u:object_r:dmabuf_system_secure_heap_device:s0",
            ]
        )
        if "/system/bin/modprobe" not in seen_regexes:
            plat_fc_lines.append("/system/bin/modprobe                                                             u:object_r:toolbox_exec:s0")
        out_plat_fc = args.out_dir / "plat_file_contexts"
        out_plat_fc.write_text("\n".join(plat_fc_lines) + "\n", encoding="utf-8")

        sext_fc_txt = ""
        if args.oww_sext_fc and args.oww_sext_fc.exists():
            sext_fc_lines: List[str] = []
            stripped_sext = 0
            for line in args.oww_sext_fc.read_text(encoding="utf-8").splitlines():
                s = line.strip()
                if s and not s.startswith("#"):
                    rx = s.split()[0]
                    # Strip dead Qualcomm qti_qbg_main (vendor_sysfs_battery_supply) and
                    # deduplicate regexes already declared in plat/vendor (e.g. /data/nfc).
                    if "vendor_sysfs_battery_supply" in s or "/sys/module/qti_qbg_main" in rx or rx in seen_regexes:
                        stripped_sext += 1
                        continue
                    seen_regexes.add(rx)
                sext_fc_lines.append(line)
            out_sext_fc = args.out_dir / "system_ext_file_contexts"
            sext_fc_txt = "\n".join(sext_fc_lines) + "\n"
            out_sext_fc.write_text(sext_fc_txt, encoding="utf-8")
            print(f"[SELinux Bridge] Cleaned system_ext_file_contexts ({stripped_sext} QTI/duplicate lines removed)")

        prod_fc_txt = ""
        if args.oww_prod_fc and args.oww_prod_fc.exists():
            prod_fc_txt = args.oww_prod_fc.read_text(encoding="utf-8")

        odm_fc = args.odm_selinux / "odm_file_contexts"
        odm_fc_txt = odm_fc.read_text(encoding="utf-8") if odm_fc.exists() else ""

    out_plat_sc: Path | None = None
    if args.oww_plat_sc and args.oww_plat_sc.exists():
        vsc_path = args.vendor_selinux / "vendor_service_contexts"
        vsc_txt = vsc_path.read_text(encoding="utf-8") if vsc_path.exists() else ""
        known_sc_types = extract_cil_declared_types(
            out_plat.read_text(encoding="utf-8") + "\n" + out_map.read_text(encoding="utf-8")
        )
        patched_sc = patch_radio_service_contexts(
            args.oww_plat_sc.read_text(encoding="utf-8"),
            vendor_sc_text=vsc_txt,
            include_radio=args.enable_radio,
            include_suspend_service=("system_suspend_control_service" in known_sc_types),
        )
        out_plat_sc = args.out_dir / "plat_service_contexts"
        out_plat_sc.write_text(patched_sc, encoding="utf-8")

    if args.secilc:
        out_bin = args.out_dir / "sepolicy_verified.bin"
        cmd = [
            str(args.secilc),
            "-m",
            "-M",
            "true",
            "-G",
            "-N",
            "-c",
            "30",
            str(out_plat),
            str(out_map),
            str(args.oww_sext),
            str(args.oww_prod),
            str(args.vendor_selinux / "plat_pub_versioned.cil"),
            str(args.vendor_selinux / "vendor_sepolicy.cil"),
        ]
        odm_cil = args.odm_selinux / "odm_sepolicy.cil"
        if odm_cil.exists():
            cmd.append(str(odm_cil))
        cmd.extend(["-o", str(out_bin), "-f", "/dev/null"])
        r = subprocess.run(cmd, capture_output=True, text=True)
        if r.returncode != 0:
            sys.stderr.write(f"[FAIL] secilc failed (rc={r.returncode}):\n{r.stderr}\n")
            sys.exit(r.returncode)
        print(f"[PASS] secilc compiled {out_bin} ({out_bin.stat().st_size} B, policy ver 30)")

        if args.oww_plat_fc and args.checkfc:
            combined_parts = [out_plat_fc.read_text(encoding="utf-8")]
            part_names = ["plat"]
            if sext_fc_txt:
                combined_parts.append(sext_fc_txt)
                part_names.append("system_ext")
            if prod_fc_txt:
                combined_parts.append(prod_fc_txt)
                part_names.append("product")
            if vfc_txt:
                combined_parts.append(vfc_txt)
                part_names.append("vendor")
            if odm_fc.exists():
                combined_parts.append(odm_fc_txt)
                part_names.append("odm")

            combined_fc = args.out_dir / "combined_file_contexts"
            combined_fc.write_text("\n".join(combined_parts) + "\n", encoding="utf-8")
            rc = subprocess.run(
                [str(args.checkfc), str(out_bin), str(combined_fc)],
                capture_output=True,
                text=True,
            )
            if rc.returncode != 0:
                sys.stderr.write(f"[FAIL] checkfc failed (rc={rc.returncode}):\n{rc.stderr}\n{rc.stdout}\n")
                sys.exit(rc.returncode)
            print(
                f"[PASS] checkfc verified {len(part_names)}-partition file_contexts "
                f"({'+'.join(part_names)}: 0 invalid, 0 duplicate)"
            )

            if out_plat_sc and out_plat_sc.exists():
                rc_psc = subprocess.run(
                    [str(args.checkfc), "-s", str(out_bin), str(out_plat_sc)],
                    capture_output=True,
                    text=True,
                )
                if rc_psc.returncode != 0:
                    sys.stderr.write(f"[FAIL] checkfc -s plat_service_contexts (rc={rc_psc.returncode}):\n{rc_psc.stderr}\n{rc_psc.stdout}\n")
                    sys.exit(rc_psc.returncode)
                print("[PASS] checkfc -s verified patched plat_service_contexts (linearmotor + AIDL radio -> hal_radio_service, 0 errors)")

            vsc = args.vendor_selinux / "vendor_service_contexts"
            if vsc.exists() and vsc.stat().st_size > 0:
                rcs = subprocess.run(
                    [str(args.checkfc), "-s", str(out_bin), str(vsc)],
                    capture_output=True,
                    text=True,
                )
                if rcs.returncode != 0:
                    sys.stderr.write(f"[FAIL] checkfc -s vendor_service_contexts (rc={rcs.returncode}):\n{rcs.stderr}\n{rcs.stdout}\n")
                    sys.exit(rcs.returncode)
                print("[PASS] checkfc -s verified vendor_service_contexts (0 errors)")

            for pctx in (
                args.vendor_selinux / "vendor_property_contexts",
                args.odm_selinux / "odm_property_contexts",
            ):
                if pctx.exists() and pctx.stat().st_size > 0:
                    rcp = subprocess.run(
                        [str(args.checkfc), "-p", str(out_bin), str(pctx)],
                        capture_output=True,
                        text=True,
                    )
                    if rcp.returncode != 0:
                        sys.stderr.write(f"[FAIL] checkfc -p {pctx.name} (rc={rcp.returncode}):\n{rcp.stderr}\n{rcp.stdout}\n")
                        sys.exit(rcp.returncode)
                    print(f"[PASS] checkfc -p verified {pctx.name} (0 errors)")


if __name__ == "__main__":
    main()
