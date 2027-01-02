#!/usr/bin/env python3
"""Incremental CI staging helper for X3 A.318 Radio Bridge + SELinux/VINTF/RC overlays.

Reads the mounted base X3 A.318 system image, applies idempotent SELinux mapping,
service_contexts, file_contexts, and plat_sepolicy_and_mapping.sha256 updates via
the shared helpers in porting/oppo-watch-x2-cn/selinux/generate_202504_bridge.py,
stages the compiled radio bridge binary + libbluetooth.so + diag/recorder scripts +
RC + VINTF manifest, and emits overlays.json for repack_x3_from_base.py.
"""

from __future__ import annotations

import argparse
import importlib.util
import json
import shutil
from pathlib import Path
from typing import Dict, List


def _load_selinux_helper(repo_root: Path):
    helper_path = repo_root / "porting" / "oppo-watch-x2-cn" / "selinux" / "generate_202504_bridge.py"
    spec = importlib.util.spec_from_file_location("gw_gen_202504_bridge", helper_path)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"Unable to load SELinux helper from {helper_path}")
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def _copy_lf(src: Path, dst: Path) -> None:
    data = src.read_bytes().replace(b"\r\n", b"\n")
    dst.write_bytes(data)


def stage_overlays(
    repo_root: Path,
    mnt_sys: Path,
    stage_dir: Path,
    libbluetooth_so: Path,
    radio_bridge_bin: Path,
    vendor_sc_path: Path | None = None,
    vendor_cil_path: Path | None = None,
) -> List[Dict[str, object]]:
    sel = _load_selinux_helper(repo_root)
    stage_dir.mkdir(parents=True, exist_ok=True)

    base_plat_cil = mnt_sys / "system" / "etc" / "selinux" / "plat_sepolicy.cil"
    base_map_cil = mnt_sys / "system" / "etc" / "selinux" / "mapping" / "202504.cil"
    base_plat_sc = mnt_sys / "system" / "etc" / "selinux" / "plat_service_contexts"
    base_plat_fc = mnt_sys / "system" / "etc" / "selinux" / "plat_file_contexts"

    for p in (base_plat_cil, base_map_cil, base_plat_sc, base_plat_fc):
        if not p.is_file():
            raise FileNotFoundError(f"Required base system SELinux file missing: {p}")

    plat_cil_bytes = base_plat_cil.read_bytes()
    plat_cil_text = plat_cil_bytes.decode("utf-8")
    map_cil_text = base_map_cil.read_text(encoding="utf-8")
    vendor_cil_text = (
        vendor_cil_path.read_text(encoding="utf-8")
        if (vendor_cil_path and vendor_cil_path.is_file())
        else ""
    )
    # On SM-L705F, `(type rild)` lives in /vendor/etc/selinux/vendor_sepolicy.cil and
    # `(type hal_radio_service)` lives in /vendor/etc/selinux/plat_pub_versioned.cil.
    # In system-only incremental CI (no vendor CIL mounted), verify existing 202504.cil
    # already bridges hal_radio_service & rild before assuming those two vendor types,
    # while strictly requiring ALL 13 platform types as real declarations in plat_sepolicy.cil.
    assume_vendor = None
    if not vendor_cil_text:
        clean_map = sel._strip_cil_comments(map_cil_text)
        has_hal_radio_bridge = (
            "(roletype object_r hal_radio_service)" in clean_map
            or "(typeattributeset hal_radio_service_202504 (hal_radio_service))" in clean_map
            or "(type hal_radio_service)" in clean_map
        )
        if not has_hal_radio_bridge:
            raise ValueError(
                "Base mapping/202504.cil does not bridge hal_radio_service; "
                "pass --vendor-cil or use a valid SM-L705F 202504.cil base image"
            )
        assume_vendor = {"rild", "hal_radio_service"}
    patched_map_text = sel.patch_existing_radio_mapping(
        existing_cil=map_cil_text,
        plat_cil=plat_cil_text,
        vendor_cil=vendor_cil_text,
        require_all=True,
        assume_vendor_types=assume_vendor,
    )
    # Enforce idempotence at staging time
    patched_map_text_2 = sel.patch_existing_radio_mapping(
        existing_cil=patched_map_text,
        plat_cil=plat_cil_text,
        vendor_cil=vendor_cil_text,
        require_all=True,
        assume_vendor_types=assume_vendor,
    )
    if patched_map_text != patched_map_text_2:
        raise RuntimeError("patch_existing_radio_mapping is not idempotent")

    staged_map = stage_dir / "202504.cil"
    staged_map.write_bytes(patched_map_text.encode("utf-8"))

    staged_sha = stage_dir / "plat_sepolicy_and_mapping.sha256"
    staged_sha.write_bytes(
        sel.compute_plat_sepolicy_sha256(plat_cil_bytes, staged_map.read_bytes()).encode("ascii")
    )

    vendor_sc_text = vendor_sc_path.read_text(encoding="utf-8") if (vendor_sc_path and vendor_sc_path.is_file()) else ""
    known_types = sel.extract_cil_declared_types(plat_cil_text + "\n" + patched_map_text)
    patched_sc_text = sel.patch_radio_service_contexts(
        base_plat_sc.read_text(encoding="utf-8"),
        vendor_sc_text=vendor_sc_text,
        include_suspend_service=("system_suspend_control_service" in known_types),
    )
    staged_sc = stage_dir / "plat_service_contexts"
    staged_sc.write_bytes(patched_sc_text.encode("utf-8"))

    patched_fc_text = sel.patch_radio_file_contexts(base_plat_fc.read_text(encoding="utf-8"))
    staged_fc = stage_dir / "plat_file_contexts"
    staged_fc.write_bytes(patched_fc_text.encode("utf-8"))

    staged_bt = stage_dir / "libbluetooth.so"
    shutil.copy2(libbluetooth_so, staged_bt)

    staged_radio = stage_dir / "android.hardware.radio@1.4-service.bridge"
    shutil.copy2(radio_bridge_bin, staged_radio)

    staged_diag = stage_dir / "gw_oww251_diag.sh"
    _copy_lf(repo_root / "porting" / "oppo-watch-x2-cn" / "overlay_files" / "gw_oww251_diag.sh", staged_diag)

    staged_rec = stage_dir / "gw_pair_log_recorder.sh"
    _copy_lf(repo_root / "porting" / "oppo-watch-x2-cn" / "scripts" / "gw_pair_log_recorder.sh", staged_rec)

    staged_rc = stage_dir / "gw_oww251_port.rc"
    _copy_lf(repo_root / "porting" / "oppo-watch-x3-cn" / "overlay_files" / "gw_oww261_port_a318.rc", staged_rc)

    staged_xml = stage_dir / "oww261_radio_bridge.xml"
    _copy_lf(repo_root / "porting" / "oppo-watch-x3-cn" / "overlay_files" / "oww261_radio_bridge.xml", staged_xml)

    overlays: List[Dict[str, object]] = [
        {
            "path": "system/lib/libbluetooth.so",
            "source": str(staged_bt),
            "mode": "0644",
            "uid": 0,
            "gid": 0,
            "selinux": "u:object_r:system_lib_file:s0",
        },
        {
            "path": "system/bin/gw_oww251_diag.sh",
            "source": str(staged_diag),
            "mode": "0755",
            "uid": 0,
            "gid": 2000,
            "selinux": "u:object_r:gw_oww251_bridge_exec:s0",
        },
        {
            "path": "system/bin/gw_pair_log_recorder.sh",
            "source": str(staged_rec),
            "mode": "0755",
            "uid": 0,
            "gid": 2000,
            "selinux": "u:object_r:gw_oww251_bridge_exec:s0",
        },
        {
            "path": "system/bin/hw/android.hardware.radio@1.4-service.bridge",
            "source": str(staged_radio),
            "mode": "0755",
            "uid": 0,
            "gid": 0,
            "selinux": "u:object_r:gw_radio_bridge_exec:s0",
        },
        {
            "path": "system/etc/selinux/mapping/202504.cil",
            "source": str(staged_map),
            "mode": "0644",
            "uid": 0,
            "gid": 0,
            "selinux": "u:object_r:sepolicy_file:s0",
        },
        {
            "path": "system/etc/selinux/plat_service_contexts",
            "source": str(staged_sc),
            "mode": "0644",
            "uid": 0,
            "gid": 0,
            "selinux": "u:object_r:service_contexts_file:s0",
        },
        {
            "path": "system/etc/selinux/plat_file_contexts",
            "source": str(staged_fc),
            "mode": "0644",
            "uid": 0,
            "gid": 0,
            "selinux": "u:object_r:file_contexts_file:s0",
        },
        {
            "path": "system/etc/selinux/plat_sepolicy_and_mapping.sha256",
            "source": str(staged_sha),
            "mode": "0644",
            "uid": 0,
            "gid": 0,
            "selinux": "u:object_r:sepolicy_file:s0",
        },
        {
            "path": "system/etc/vintf/manifest/oww261_radio_bridge.xml",
            "source": str(staged_xml),
            "mode": "0644",
            "uid": 0,
            "gid": 0,
            "selinux": "u:object_r:system_file:s0",
        },
        {
            "path": "system/etc/init/gw_oww251_port.rc",
            "source": str(staged_rc),
            "mode": "0644",
            "uid": 0,
            "gid": 0,
            "selinux": "u:object_r:system_file:s0",
        },
    ]
    return overlays


def main() -> None:
    ap = argparse.ArgumentParser(description="Stage X3 A.318 radio bridge + SELinux/VINTF/RC overlays")
    ap.add_argument("--repo-root", required=True, type=Path)
    ap.add_argument("--mnt-sys", required=True, type=Path)
    ap.add_argument("--stage-dir", required=True, type=Path)
    ap.add_argument("--libbluetooth", required=True, type=Path)
    ap.add_argument("--radio-bridge", required=True, type=Path)
    ap.add_argument("--vendor-sc", type=Path, default=None)
    ap.add_argument("--vendor-cil", type=Path, default=None)
    ap.add_argument("--out-overlays-json", required=True, type=Path)
    args = ap.parse_args()

    overlays = stage_overlays(
        repo_root=args.repo_root,
        mnt_sys=args.mnt_sys,
        stage_dir=args.stage_dir,
        libbluetooth_so=args.libbluetooth,
        radio_bridge_bin=args.radio_bridge,
        vendor_sc_path=args.vendor_sc,
        vendor_cil_path=args.vendor_cil,
    )
    args.out_overlays_json.parent.mkdir(parents=True, exist_ok=True)
    args.out_overlays_json.write_text(json.dumps(overlays, indent=2) + "\n", encoding="utf-8")
    print(f"[PASS] Staged {len(overlays)} overlays into {args.out_overlays_json}")


if __name__ == "__main__":
    main()
