"""Unit tests for the China OPPO Watch X2 (OWW251) -> SM-L705F Stage-1 + Stage-2 port."""

from __future__ import annotations

import json
import re
import xml.etree.ElementTree as ET
from pathlib import Path

import pytest

REPO_ROOT = Path(__file__).resolve().parent.parent
PORT_DIR = REPO_ROOT / "porting" / "oppo-watch-x2-cn"
OVERLAY_DIR = PORT_DIR / "overlay_files"
BRIDGES_DIR = PORT_DIR / "hal_bridges"
SELINUX_SCRIPT = PORT_DIR / "selinux" / "generate_202504_bridge.py"

EXPECTED_STAGE1_BINS = [
    "system/bin/hw/android.hardware.graphics.allocator@4.0-service.bridge",
    "system/bin/hw/android.hardware.graphics.composer@2.1-service.bridge",
    "system/bin/hw/android.hardware.keymaster@4.0-service.soft",
    "system/bin/hw/android.hardware.health@2.1-service.bridge",
    "system/bin/dccservice_stub",
]

EXPECTED_STAGE2_BINS = [
    "system/bin/hw/android.hardware.sensors@2.1-service.bridge",
    "system/bin/hw/android.hardware.audio@6.0-service.bridge",
    "system/bin/hw/android.hardware.wifi@1.4-service.bridge",
    "system/bin/hw/android.hardware.wifi.supplicant@1.3-service.bridge",
    "system/bin/hw/android.hardware.light@2.0-service.bridge",
    "system/bin/hw/android.hardware.gatekeeper@1.0-service.bridge",
    "system/bin/hw/android.hardware.nfc@1.2-service.bridge",
    "system/bin/hw/android.hardware.thermal@2.0-service.bridge",
]

EXPECTED_MANIFEST_HALS = {
    ("android.hardware.graphics.allocator", "4.0", "IAllocator"),
    ("android.hardware.graphics.composer", "2.1", "IComposer"),
    ("android.hardware.keymaster", "4.0", "IKeymasterDevice"),
    ("android.hardware.health", "2.1", "IHealth"),
    ("android.hardware.sensors", "2.1", "ISensors"),
    ("android.hardware.audio", "6.0", "IDevicesFactory"),
    ("android.hardware.audio.effect", "6.0", "IEffectsFactory"),
    ("android.hardware.wifi", "1.4", "IWifi"),
    ("android.hardware.wifi.supplicant", "1.3", "ISupplicant"),
    ("android.hardware.light", "2.0", "ILight"),
    ("android.hardware.gatekeeper", "1.0", "IGatekeeper"),
    ("android.hardware.nfc", "1.2", "INfc"),
    ("android.hardware.thermal", "2.0", "IThermal"),
}


def test_no_binary_blobs_in_port_directory() -> None:
    """Repository must contain zero compiled ELF binaries or disk images."""
    forbidden_exts = {".so", ".img", ".o", ".a", ".bin", ".apk", ".jar", ".zip"}
    for p in PORT_DIR.rglob("*"):
        if not p.is_file():
            continue
        assert p.suffix.lower() not in forbidden_exts, f"Forbidden binary artifact in git tree: {p}"
        header = p.read_bytes()[:4]
        assert header != b"\x7fELF", f"ELF binary found in git tree: {p}"


def test_preadapt_config_stage1_and_stage2_invariants() -> None:
    cfg = json.loads((PORT_DIR / "preadapt_config.json").read_text(encoding="utf-8"))
    sys_part = cfg["partitions"]["system"]
    prod_part = cfg["partitions"]["product"]

    added_paths = {entry["path"] for entry in sys_part["add_files"]}
    for b in EXPECTED_STAGE1_BINS + EXPECTED_STAGE2_BINS:
        assert b in added_paths, f"Missing bridge executable in preadapt_config.json: {b}"

    for shim in [
        "system/lib/libbinder_ndk.so",
        "system/lib/libbinder_nd0.so",
        "system/lib/libnativewindow.so",
        "system/lib/libnativewindo0.so",
        "system/lib/libapexsupport.so",
        "system/lib/libvintf_compat.so",
    ]:
        assert shim in added_paths, f"Missing shim in preadapt_config.json: {shim}"

    for overlay in [
        "system/apex/com.android.vndk.current/etc/llndk.libraries.30.txt",
        "system/etc/audio_policy_configuration_a2dp_offload_disabled.xml",
        "system/etc/audio_policy_configuration_bluetooth_legacy_hal.xml",
        "system/usr/idc/sec_touchscreen.idc",
        "system/usr/idc/detent_bezel.idc",
        "system/usr/keylayout/gpio_keys.kl",
        "system/usr/keylayout/s2mpw05-power-keys.kl",
        "system/etc/vintf/manifest/oww251_bridges.xml",
        "system/etc/init/gw_oww251_port.rc",
        "system/etc/init/bpfloader.rc",
        "ueventd.s5e5535.rc",
        "system/etc/libnfc-nci.conf",
    ]:
        assert overlay in added_paths, f"Missing overlay file in preadapt_config.json: {overlay}"

    ueventd_rc = (OVERLAY_DIR / "ueventd.s5e5535.rc").read_text(encoding="utf-8")
    for req_node in (
        "subsystem dma_heap",
        "dirname /dev/dma_heap",
        "/dev/mali0",
        "/dev/dma_heap/system",
        "/dev/dma_heap/system-uncached",
        "/dev/dma_heap/system-secure",
        "/dev/dri/card*",
        "/dev/input/event*",
        "/dev/scsc_h4_0",
        "/dev/block/by-name/persistent",
    ):
        assert req_node in ueventd_rc, f"ueventd.s5e5535.rc must define {req_node} for Android 11 ueventd"
    ueventd_code = "\n".join(ln for ln in ueventd_rc.splitlines() if not ln.lstrip().startswith("#"))
    assert "system_ext_bridge_rw" not in ueventd_code, "Android 14+ OEM group system_ext_bridge_rw is not in API 30 android_ids"

    nfc_conf = (OVERLAY_DIR / "libnfc-nci.conf").read_text(encoding="utf-8")
    assert "NFA_STORAGE=" in nfc_conf

    llndk_txt = (OVERLAY_DIR / "llndk.libraries.30.txt").read_text(encoding="utf-8").splitlines()
    assert "libapexsupport.so" in llndk_txt, "llndk.libraries.30.txt must expose libapexsupport.so to SM-L705F /vendor/lib/libbinder.so"
    assert "libbinder_ndk.so" in llndk_txt
    assert "libselinux.so" in llndk_txt

    bndk_map = (PORT_DIR / "shims" / "libbinder_ndk_shim.map").read_text(encoding="utf-8")
    bndk_c = (PORT_DIR / "shims" / "libbinder_ndk_shim.c").read_text(encoding="utf-8")
    for sym in (
        "ABinderProcess_setupPolling",
        "ABinderProcess_handlePolledCommands",
        "sched_setattr",
        "sched_getattr",
    ):
        assert sym in bndk_map, f"{sym} must be exported in libbinder_ndk_shim.map"
        assert sym in bndk_c, f"{sym} must be implemented in libbinder_ndk_shim.c"

    dcc_cpp = (BRIDGES_DIR / "dcc_stub" / "dccservice_stub.cpp").read_text(encoding="utf-8")
    assert '"deamonserver"' in dcc_cpp, "dccservice_stub.cpp MUST register 'deamonserver' for McuManagerService/SensorHubManager"
    assert "com.oppo.sensorhub.service.IDeamonService" in dcc_cpp
    assert "com.oppo.sensorhub.service.IDataEventConnection" in dcc_cpp

    # Verify mandatory Android 16 SwitchRoot() & SM-L705F root mountpoints exist
    added_dirs = {entry["path"] for entry in sys_part["add_dirs"]}
    for req_dir in ("second_stage_resources", "postinstall", "bootstrap-apex", "odm_dlkm", "system_dlkm", "vendor_dlkm", "efs", "prism", "optics", "omr"):
        assert req_dir in added_dirs, f"Missing required root mountpoint in preadapt_config.json: /{req_dir}"

    # Verify bpfloader.rc removes reboot_on_failure (Linux 6.1 compatibility)
    bpf_rc = (OVERLAY_DIR / "bpfloader.rc").read_text(encoding="utf-8")
    bpf_rc_code = "\n".join(ln for ln in bpf_rc.splitlines() if not ln.lstrip().startswith("#"))
    assert "reboot_on_failure" not in bpf_rc_code, "bpfloader.rc MUST NOT reboot_on_failure on Linux 6.1"
    assert "setprop bpf.progs_loaded 1" in bpf_rc_code

    # Verify Qualcomm bt_vendor.conf is stripped
    assert "system/etc/bluetooth/bt_vendor.conf" in sys_part["delete_paths"]

    # Verify Stage-1 safety & ADB :5555 invariants
    prop_def = sys_part["prop_patches"]["system/etc/prop.default"]["set_keys"]
    build_prop = sys_part["prop_patches"]["system/build.prop"]["set_keys"]
    prod_prop = prod_part["prop_patches"]["build.prop"]["set_keys"]

    assert prop_def["ro.debuggable"] == "0", "ro.debuggable MUST remain 0 to avoid kgdboc on ttyFIQ1"
    assert prop_def["ro.adb.secure"] == "0"
    assert prop_def["service.adb.tcp.port"] == "5555"
    assert prop_def["persist.adb.tcp.port"] == "5555"
    assert prop_def["sys.use_memfd"] == "true"
    assert build_prop["media.settings.xml"] == "/vendor/etc/media_profiles_V1_0.xml", (
        "media.settings.xml MUST override Qualcomm /vendor/etc/media_profiles_vendor.xml to prevent zygote MediaProfiles SIGABRT"
    )

    # Verify Stage-2 audio policy & WFD disable overrides win over vendor/build.prop via product/build.prop too
    for pset in (prop_def, build_prop, prod_prop):
        assert pset["persist.bluetooth.a2dp_offload.disabled"] == "true"
        assert pset["persist.bluetooth.bluetooth_audio_hal.disabled"] == "true"
        assert pset["sys.use_memfd"] == "true"
        assert pset["persist.debug.wfd.enable"] == "0"

    # Verify QTI audio & WFD props are stripped from system/build.prop
    rm_keys = set(sys_part["prop_patches"]["system/build.prop"]["remove_keys"])
    rm_pref = set(sys_part["prop_patches"]["system/build.prop"]["remove_prefixes"])
    assert {"tunnel.audio.encode", "audio.offload.buffer.size.kb", "audio.offload.gapless.enabled", "persist.debug.wfd.enable"} <= rm_keys
    assert {"ro.qc.sdk.audio.", "persist.audio.fluence."} <= rm_pref


def test_vintf_bridges_manifest_declares_all_13_hidl_hals() -> None:
    root = ET.parse(OVERLAY_DIR / "oww251_bridges.xml").getroot()
    assert root.tag == "manifest"
    assert root.attrib.get("type") == "framework"

    found = set()
    for hal in root.findall("hal"):
        assert hal.attrib.get("format") == "hidl"
        name = hal.findtext("name")
        transport = hal.findtext("transport")
        version = hal.findtext("version")
        iface = hal.find("interface")
        assert transport == "hwbinder"
        assert iface is not None
        assert iface.findtext("instance") == "default"
        found.add((name, version, iface.findtext("name")))

    assert found == EXPECTED_MANIFEST_HALS


def test_audio_policy_v10_xml_self_contained_and_valid() -> None:
    xml_path = OVERLAY_DIR / "audio_policy_configuration_a2dp_offload_disabled.xml"
    raw = xml_path.read_text(encoding="utf-8")
    assert "<xi:include" not in raw, "Audio policy XML must be 100% self-contained with zero xi:include"

    root = ET.parse(xml_path).getroot()
    assert root.tag == "audioPolicyConfiguration"
    assert root.attrib.get("version") == "1.0"

    modules = {m.attrib["name"]: m for m in root.findall("./modules/module")}
    assert {"primary", "bluetooth", "r_submix"} <= set(modules.keys())

    # Validate v1.0 syntax on every profile and mixPort (comma-separated rates/masks, |-separated flags)
    for prof in root.findall(".//profile"):
        rates = prof.attrib.get("samplingRates", "")
        masks = prof.attrib.get("channelMasks", "")
        if rates:
            assert " " not in rates, f"v1.0 samplingRates must be comma-separated, got: {rates!r}"
        if masks:
            assert " " not in masks, f"v1.0 channelMasks must be comma-separated, got: {masks!r}"

    for mp in root.findall(".//mixPort"):
        flags = mp.attrib.get("flags", "")
        if flags:
            assert " " not in flags, f"v1.0 flags must be '|'-separated, got: {flags!r}"

    # Verify primary module declares Speaker and Built-In Mic
    pri_devices = {dp.attrib["type"] for dp in modules["primary"].findall("./devicePorts/devicePort")}
    assert "AUDIO_DEVICE_OUT_SPEAKER" in pri_devices
    assert "AUDIO_DEVICE_IN_BUILTIN_MIC" in pri_devices

    # Verify every <volume ref="..."> resolves to a defined <reference name="...">
    refs_defined = {r.attrib["name"] for r in root.findall("./volumes/reference")}
    refs_used = {v.attrib["ref"] for v in root.findall("./volumes/volume") if "ref" in v.attrib}
    missing_refs = refs_used - refs_defined
    assert not missing_refs, f"Undefined volume curve references: {missing_refs}"


def test_init_rc_services_and_invariants() -> None:
    rc_txt = (OVERLAY_DIR / "gw_oww251_port.rc").read_text(encoding="utf-8")

    # Stock composer3 & displayoffload2 preemption
    assert "service vendor.hwcomposer-3 /system/bin/true" in rc_txt
    assert "service exynosdisplayoffload2 /system/bin/true" in rc_txt

    # All 13 bridge executables registered
    for b in EXPECTED_STAGE1_BINS + EXPECTED_STAGE2_BINS:
        assert f"/{b}" in rc_txt, f"Bridge executable missing from gw_oww251_port.rc: /{b}"

    # ADB :5555 default-on & safety invariants
    assert "setprop service.adb.tcp.port 5555" in rc_txt
    assert "setprop persist.adb.tcp.port 5555" in rc_txt
    assert "start adbd" in rc_txt
    assert "ro.debuggable 1" not in rc_txt

    # Stage-2 audio, WFD disable, & memfd overrides
    assert "setprop sys.use_memfd true" in rc_txt
    assert "setprop persist.bluetooth.a2dp_offload.disabled true" in rc_txt
    assert "setprop persist.bluetooth.bluetooth_audio_hal.disabled true" in rc_txt
    assert "setprop persist.debug.wfd.enable 0" in rc_txt


def test_input_overlays_match_sm_l705f_hardware() -> None:
    bezel = (OVERLAY_DIR / "detent_bezel.idc").read_text(encoding="utf-8")
    assert "device.internal = 1" in bezel
    assert "device.type = rotaryEncoder" in bezel
    assert "device.res = 3.82" in bezel
    assert "device.scalingFactor = -1.0" in bezel

    pwr = (OVERLAY_DIR / "s2mpw05-power-keys.kl").read_text(encoding="utf-8")
    assert re.search(r"key\s+116\s+F1\s+WAKE", pwr)

    gpio = (OVERLAY_DIR / "gpio_keys.kl").read_text(encoding="utf-8")
    assert re.search(r"key\s+580\s+F2\s+WAKE", gpio)

    ts = (OVERLAY_DIR / "sec_touchscreen.idc").read_text(encoding="utf-8")
    assert "touch.deviceType = touchScreen" in ts


def test_selinux_bridge_generator_covers_all_bridges_and_anon_inode() -> None:
    src = SELINUX_SCRIPT.read_text(encoding="utf-8")
    for b in EXPECTED_STAGE1_BINS + EXPECTED_STAGE2_BINS:
        exe_name = Path(b).name.replace(".", "\\\\.")
        assert exe_name in src, f"Missing file_contexts entry in generate_202504_bridge.py for {b}"

    for hw in [
        "hal_sensors_hwservice",
        "hal_audio_hwservice",
        "hal_wifi_hwservice",
        "hal_wifi_supplicant_hwservice",
        "hal_light_hwservice",
        "hal_gatekeeper_hwservice",
        "hal_nfc_hwservice",
        "hal_thermal_hwservice",
    ]:
        assert hw in src, f"Missing Stage-2 hwservice allow rule: {hw}"

    assert "ctl_start_prop" in src
    assert "or base in vend_types" in src, "generate_202504_bridge.py must map SM-L705F plat_pub_versioned vend_types to *_202504"
    assert '"tzdaemon"' in src and '"init-insmod-sh"' in src

    # Import and test patch_plat_sepolicy directly
    import importlib.util

    spec = importlib.util.spec_from_file_location("gen_202504", SELINUX_SCRIPT)
    assert spec and spec.loader
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    sample = "(classorder (file dir))\n"
    patched = mod.patch_plat_sepolicy(sample)
    assert "(classorder (file dir anon_inode))" in patched
    assert "(class anon_inode ())" in patched
    assert "(classcommon anon_inode file)" in patched
    # Idempotence
    assert mod.patch_plat_sepolicy(patched) == patched


def test_critical_wire_format_regression_guards() -> None:
    """Guard against wire-format regressions proven against SM-L705F vendor .so binaries."""
    # 1. Sensors AIDL Event must be 96 bytes (0x60) and use memfd_create
    sensors_src = (BRIDGES_DIR / "sensors_bridge" / "sensors21_bridge_service.cpp").read_text(encoding="utf-8")
    assert "static_assert(sizeof(AidlSensorEvent) == 96" in sensors_src
    assert "SYS_memfd_create" in sensors_src or "memfd_create" in sensors_src

    # 2. SupplicantStateChangeData reads ssid BEFORE 6-byte fixed bssid
    sup_src = (BRIDGES_DIR / "supplicant_bridge" / "supplicant13_bridge_service.cpp").read_text(encoding="utf-8")
    case34 = sup_src.split("case 34:", 1)[1].split("break;", 1)[0]
    ssid_pos = case34.find("AParcel_readByteArray(in, &ssid")
    bssid_pos = case34.find("AParcel_readByteArray(in, &bssid")
    assert 0 < ssid_pos < bssid_pos, "SupplicantStateChangeData must read ssid before bssid (verified vs supplicant-V4-ndk.so)"

    # 3. Allocator bridge NativeHandle must NOT read stray outer non_null before AParcel_readParcelFileDescriptor
    alloc_src = (BRIDGES_DIR / "allocator_bridge" / "allocator_bridge.cpp").read_text(encoding="utf-8")
    assert "AParcel_readParcelFileDescriptor" in alloc_src
    assert "AParcel_readInt32(parcel, &non_null)" not in alloc_src.split("for (int32_t i = 0; i < num_fds", 1)[1].split("}", 1)[0]


def test_aidl_binder_class_lifecycle_and_safety_invariants() -> None:
    """Enforce P0-1, P0-2, P1-1, P1-2, P1-3, P2-1 invariants across all AIDL bridges."""
    sensors_src = (BRIDGES_DIR / "sensors_bridge" / "sensors21_bridge_service.cpp").read_text(encoding="utf-8")
    wifi_src = (BRIDGES_DIR / "wifi_bridge" / "wifi14_bridge_service.cpp").read_text(encoding="utf-8")
    sup_src = (BRIDGES_DIR / "supplicant_bridge" / "supplicant13_bridge_service.cpp").read_text(encoding="utf-8")

    # P0-1: All 7 remote AIDL proxy interfaces must define their descriptor and call AIBinder_associateClass
    assert '"android.hardware.sensors.ISensors"' in sensors_src
    assert "AIBinder_associateClass(b, sensorsProxyClass())" in sensors_src

    for desc, fn in [
        ('"android.hardware.wifi.IWifi"', "wifiProxyClass()"),
        ('"android.hardware.wifi.IWifiChip"', "wifiChipProxyClass()"),
        ('"android.hardware.wifi.IWifiStaIface"', "wifiStaIfaceProxyClass()"),
    ]:
        assert desc in wifi_src
        assert f"AIBinder_associateClass(" in wifi_src and fn in wifi_src

    for desc, fn in [
        ('"android.hardware.wifi.supplicant.ISupplicant"', "supplicantProxyClass()"),
        ('"android.hardware.wifi.supplicant.ISupplicantStaIface"', "staIfaceProxyClass()"),
        ('"android.hardware.wifi.supplicant.ISupplicantStaNetwork"', "staNetworkProxyClass()"),
    ]:
        assert desc in sup_src
        assert f"AIBinder_associateClass(" in sup_src and fn in sup_src

    # P0-2 & P1-2: Across ALL bridge .cpp files, every AIBinder_Class_define must be function-local static,
    # and AIBinder_new must NEVER pass raw &mCbCtx or `this`
    for cpp in sorted(BRIDGES_DIR.rglob("*.cpp")):
        if cpp.name == "stage2_vendor_wire_test.cpp":
            continue
        txt = cpp.read_text(encoding="utf-8")
        for m in re.finditer(r"^(.*)AIBinder_Class_define\(", txt, re.MULTILINE):
            prefix = m.group(1)
            assert "static AIBinder_Class*" in prefix, (
                f"Non-static AIBinder_Class_define in {cpp.name}: {m.group(0)!r}"
            )
        assert not re.search(r"AIBinder_new\([^,]+,\s*(?:&mCbCtx|this)\s*\)", txt), (
            f"Raw pointer (&mCbCtx / this) passed to AIBinder_new in {cpp.name} (heap UAF risk!)"
        )

    # P1-1: WifiChip14Bridge remaps AIDL FeatureSetMask bits 0..5 -> HIDL ChipCapabilityMask bits 8..13
    assert "(static_cast<uint32_t>(aidlFeatureSet) & 0x3fu) << 8" in wifi_src
    assert wifi_src.count("aidlChipFeatureSetToHidlCapabilities(caps)") >= 2

    # P1-3: getBackend() returns refcounted ScopedAIBinder in sensors21, wifi14, supplicant13
    assert "ScopedAIBinder getBackend()" in sensors_src
    assert "ScopedAIBinder getBackend()" in wifi_src
    assert "ScopedAIBinder getBackend(bool startIfMissing)" in sup_src

    # P2-1: sensors21 maps -12 (ENOMEM) to Result::NO_MEMORY
    assert "case -12: return V1_0::Result::NO_MEMORY;" in sensors_src
    assert "case -2: return V1_0::Result::NO_MEMORY;" not in sensors_src


def test_build_script_avb_hashtree_and_onetap_installer() -> None:
    """Verify OWW251 builder enforces AVB hashtree footers (fixes dm-verity -E2BIG) and ships install.sh."""
    build_sh = (PORT_DIR / "build_dsu_bundle.sh").read_text(encoding="utf-8")
    assert "add_avb_hashtree_footer.sh" in build_sh
    assert "install.sh" in build_sh
    assert "wipe_dsu.sh" in build_sh

    avb_helper = (REPO_ROOT / "porting" / "common" / "add_avb_hashtree_footer.sh").read_text(encoding="utf-8")
    assert "add_hashtree_footer" in avb_helper
    assert "--hash_algorithm sha256" in avb_helper
    assert "--algorithm SHA256_RSA4096" in avb_helper
    assert "verify_image" in avb_helper


def test_v024_real_watch_boot_and_hardware_fixes() -> None:
    """Guard every P0/P1 real-watch boot, display, sensor, and hardware fix introduced in v0.2.4."""
    cfg = json.loads((PORT_DIR / "preadapt_config.json").read_text(encoding="utf-8"))
    sys_part = cfg["partitions"]["system"]
    sext_part = cfg["partitions"]["system_ext"]
    prod_part = cfg["partitions"]["product"]

    # P0-1: keymaster4_soft streaming AES-GCM (vold update() ciphertext + finish() 16B MAC) + RSA/EC
    km_src = (BRIDGES_DIR / "keymaster_soft" / "keymaster4_soft_service.cpp").read_text(encoding="utf-8")
    assert "EVP_CIPHER_CTX* cipher_ctx" in km_src
    assert "Algorithm::RSA" in km_src and "Algorithm::EC" in km_src
    assert "i2d_PUBKEY" in km_src and "KeyFormat::X509" in km_src

    # P0-2: /system/bin/modprobe wrapper delegating --all= to SM-L705F /vendor/bin/modprobe
    assert "system/bin/modprobe" in sys_part["delete_paths"]
    added_paths = {e["path"] for e in sys_part["add_files"]}
    assert "system/bin/modprobe" in added_paths
    modprobe_sh = (OVERLAY_DIR / "modprobe").read_text(encoding="utf-8")
    assert "exec /vendor/bin/modprobe" in modprobe_sh

    # P0-3: Exynos DRM mmap64 + skip WRITEBACK + prefer DSI + plane format probe + Mali NO_AFBC
    comp_src = (BRIDGES_DIR / "composer_drm_bridge" / "composer_drm_bridge.cpp").read_text(encoding="utf-8")
    assert "mmap64(" in comp_src
    assert "DRM_MODE_CONNECTOR_WRITEBACK" in comp_src
    assert "DRM_MODE_CONNECTOR_DSI" in comp_src
    assert "selectPlaneFormat(" in comp_src

    alloc_src = (BRIDGES_DIR / "allocator_bridge" / "allocator_bridge.cpp").read_text(encoding="utf-8")
    assert "kMaliGrallocUsageNoAfbc = 1ULL << 29" in alloc_src
    assert "patchDescriptorDisableAfbcIfNeeded(" in alloc_src

    # P0-4: tztsd SELinux domain (not misspelled tzts_daemon) + /dev/dma_heap/* file_contexts
    se_src = SELINUX_SCRIPT.read_text(encoding="utf-8")
    assert '"tztsd"' in se_src
    assert '"tzts_daemon"' not in se_src
    assert "dmabuf_system_heap_device" in se_src
    assert "/dev/dma_heap/system-uncached" in se_src

    # P0-5: Wi-Fi ADB :5555 survives sys.usb.config=none on USB-less watch
    rc_txt = (OVERLAY_DIR / "gw_oww251_port.rc").read_text(encoding="utf-8")
    assert "on property:sys.usb.config=none" in rc_txt

    # P1-1: ro.product.*.device=projectx2ul so sensors.default.so reports get_product_device_number() == 9
    assert sys_part["prop_patches"]["system/build.prop"]["set_keys"]["ro.product.system.device"] == "projectx2ul"
    assert sext_part["prop_patches"]["build.prop"]["set_keys"]["ro.product.system_ext.device"] == "projectx2ul"
    assert prod_part["prop_patches"]["build.prop"]["set_keys"]["ro.product.product.device"] == "projectx2ul"

    # P1-2: com.samsung.permission.SSENSOR + Android 16 android.permission.health.* remapped
    sens_src = (BRIDGES_DIR / "sensors_bridge" / "sensors21_bridge_service.cpp").read_text(encoding="utf-8")
    assert "normalizeSensorPermission(" in sens_src
    assert "com.samsung.permission.SSENSOR" in sens_src
    assert "android.permission.health." in sens_src

    # P1-3: Exynos CHUB/SSP & IIO sensorhub device nodes in ueventd.s5e5535.rc
    uev_txt = (OVERLAY_DIR / "ueventd.s5e5535.rc").read_text(encoding="utf-8")
    for dev in ("/dev/ssp_sensorhub", "/dev/batch_io", "/dev/iio:device*", "/dev/ssp_mmap_dev", "/dev/chub_dev"):
        assert dev in uev_txt

    # P1-4: libnfc-nci.conf must NOT duplicate ANY key injected by libnfc-nci.so
    # NfcAdaptation::GetVendorConfigs() or SM-L705F /vendor/etc/libnfc-nxp.conf
    nfc_active = "\n".join(
        ln for ln in (OVERLAY_DIR / "libnfc-nci.conf").read_text(encoding="utf-8").splitlines()
        if ln.strip() and not ln.lstrip().startswith("#")
    )
    for dup_key in (
        "NFC_DEBUG_ENABLED",
        "DEFAULT_ISODEP_ROUTE",
        "DEFAULT_NFCF_ROUTE",
        "DEFAULT_OFFHOST_ROUTE",
        "DEFAULT_ROUTE",
        "DEFAULT_SYS_CODE_PWR_STATE",
        "DEFAULT_SYS_CODE_ROUTE",
        "DEVICE_HOST_ALLOW_LIST",
        "DEVICE_HOST_WHITE_LIST",
        "ISO_DEP_MAX_TRANSCEIVE",
        "NFA_POLL_BAIL_OUT_MODE",
        "NFA_PROPRIETARY_CFG",
        "OFFHOST_ROUTE_ESE",
        "OFFHOST_ROUTE_UICC",
        "OFF_HOST_ESE_PIPE_ID",
        "OFF_HOST_SIM_PIPE_ID",
        "PRESENCE_CHECK_ALGORITHM",
    ):
        assert f"{dup_key}=" not in nfc_active, f"Duplicate NFC key {dup_key} causes com.android.nfc config.cc:136 abort"

    # Keystore consistency: keymaster4_soft reports TRUSTED_ENVIRONMENT so Android 11 keystore
    # routes both generateKey and begin to the same keymaster instance (zero Invalid key blob)
    assert "SecurityLevel::TRUSTED_ENVIRONMENT" in km_src

    # P1-6: WPC wireless charger detection uses online directly without status gating
    health_src = (BRIDGES_DIR / "health_bridge" / "health21_bridge_service.cpp").read_text(encoding="utf-8")
    assert "legacy.chargerWirelessOnline = (wireless_online != 0) || (wpc_online != 0);" in health_src

    # P1-7: dccservice_stub mutex guards BitTube peer ring
    dcc_src = (BRIDGES_DIR / "dcc_stub" / "dccservice_stub.cpp").read_text(encoding="utf-8")
    assert "std::mutex mRingLock;" in dcc_src


def test_v025_erofs_symlink_and_bootconfig_fixes() -> None:
    """Guard real-watch v0.2.5 P0 fixes: Linux 6.1 EROFS symlink gate + /proc/bootconfig init shim."""
    preadapt_py = (REPO_ROOT / "porting" / "common" / "ext4_to_erofs_preadapt.py").read_text(encoding="utf-8")
    assert "def verify_erofs_linux61_symlinks(" in preadapt_py
    assert "bad_symlinks = verify_erofs_linux61_symlinks(out_erofs)" in preadapt_py

    shim_cpp = (PORT_DIR / "shims" / "libbacktrace_bootconfig_shim.cpp").read_text(encoding="utf-8")
    assert 'path == "/proc/cmdline"' in shim_cpp
    assert '"/proc/bootconfig"' in shim_cpp
    assert '"androidboot."' in shim_cpp
    assert "_ZN7android4base16ReadFileToStringERKNSt3__112basic_stringIcNS1_11char_traitsIcEENS1_9allocatorIcEEEEPS7_b" in shim_cpp

    cfg = json.loads((PORT_DIR / "preadapt_config.json").read_text(encoding="utf-8"))
    added_sys = {e["path"] for e in cfg["partitions"]["system"]["add_files"]}
    assert "system/bin/init" in added_sys
    assert "system/lib/libbacktrac0.so" in added_sys
    assert "system/lib/libbacktrace.so" not in added_sys, "Stock libbacktrace.so must stay untouched for com.android.art APEX!"
    assert cfg["partitions"]["system"]["prop_patches"]["system/etc/prop.default"]["set_keys"]["ro.gw_port.patch"].startswith("v0.2.")
    assert cfg["partitions"]["system"]["prop_patches"]["system/build.prop"]["set_keys"]["ro.gw_port.patch"].startswith("v0.2.")

    se_src = SELINUX_SCRIPT.read_text(encoding="utf-8")
    assert '(genfscon proc "/bootconfig"' in se_src
    assert "/system/bin/modprobe" in se_src

    # Incremental BDP1 patch tooling (avoids multi-GB re-downloads)
    patch_py = (REPO_ROOT / "porting" / "common" / "blkdelta_patch.py").read_text(encoding="utf-8")
    apply_c = (REPO_ROOT / "porting" / "common" / "blkdelta_apply.c").read_text(encoding="utf-8")
    apply_sh = (PORT_DIR / "apply_patch_v025.sh").read_text(encoding="utf-8")
    assert 'MAGIC = b"BDP1"' in patch_py
    assert 'uint8_t hdr[96];' in apply_c
    assert 'pread64(' in apply_c
    assert '/data/local/tmp/oww_blkdelta_apply' in apply_sh
    assert 'gsi_tool wipe' in apply_sh


def test_v026_composer_fmq_display_fixes() -> None:
    """Guard real-watch v0.2.6 P0 display fixes: composer@2.1 outQueueChanged + PRESENT_OR_VALIDATE_DISPLAY."""
    comp_cpp = (PORT_DIR / "hal_bridges" / "composer_drm_bridge" / "composer_drm_bridge.cpp").read_text(
        encoding="utf-8"
    )
    assert "bool mOutQueueSent = false;" in comp_cpp
    assert "outQueueChanged = true;" in comp_cpp
    assert "mOutQueue->availableToRead()" in comp_cpp
    assert "case Command::PRESENT_OR_VALIDATE_DISPLAY:" in comp_cpp
    assert "Command::SET_PRESENT_OR_VALIDATE_DISPLAY_RESULT" in comp_cpp
    assert "HandleIndex::CACHED" in comp_cpp
    assert "HandleIndex::EMPTY" in comp_cpp
    assert "runFmqProtocolSelfTest(" in comp_cpp
    assert "createCommandQueue(" in comp_cpp
    assert "__NR_memfd_create" in comp_cpp

    apply_v26 = (PORT_DIR / "apply_patch_v026.sh").read_text(encoding="utf-8")
    assert "system_v024_to_v025.bdp" in apply_v26
    assert "system_v025_to_v026.bdp" in apply_v26
    assert "gsi_tool wipe" in apply_v26
    assert "oww251-stage2-v0.2.6" in apply_v26


def test_v027_oobe_mcu_bypass() -> None:
    """Guard v0.2.7 BES-MCU update bypass via official oobe_skip_update_mcu=1 while keeping phone pairing and ro.debuggable=0."""
    diag_sh = (PORT_DIR / "overlay_files" / "gw_oww251_diag.sh").read_text(encoding="utf-8")
    assert "enable_oobe_skip_mcu()" in diag_sh
    assert "oobe_skip_update_mcu 1" in diag_sh
    assert "com.heytap.wearable.oobe/com.heytap.wearable.oobe.activity.SplashActivity" in diag_sh
    assert "disable com.heytap.wearable.oobe" not in diag_sh, "Must keep HeySetupWizard enabled for phone pairing!"

    apply_v27 = (PORT_DIR / "apply_patch_v027.sh").read_text(encoding="utf-8")
    assert "system_v024_to_v027.bdp" in apply_v27
    assert "system_v026_to_v027.bdp" in apply_v27
    assert "gsi_tool wipe" in apply_v27
    assert "oww251-stage2-v0.2.7" in apply_v27


def test_v028_oaf_bt_and_nfc_fixes() -> None:
    """Guard v0.2.8 fixes: persist.sys.oaf.support=true (stops 10s OOBE crash loop), AOSP 11 libbluetooth ABI shim, and NFC crash silencing."""
    cfg = json.loads((PORT_DIR / "preadapt_config.json").read_text(encoding="utf-8"))
    sys_part = cfg["partitions"]["system"]
    added_sys = {e["path"] for e in sys_part["add_files"]}
    assert "system/lib/libbluetooth.so" in added_sys
    assert "system/lib/libbluetoot0.so" in added_sys

    for prop_file in ("system/etc/prop.default", "system/build.prop"):
        sk = sys_part["prop_patches"][prop_file]["set_keys"]
        assert sk["persist.sys.oaf.support"] == "true"
        assert sk["persist.sys.oaflog.enable"] in ("false", "true")
        assert sk["ro.gw_port.patch"].startswith("v0.2.")
    assert sys_part["prop_patches"]["system/etc/prop.default"]["set_keys"]["ro.debuggable"] == "0"

    rc_txt = (OVERLAY_DIR / "gw_oww251_port.rc").read_text(encoding="utf-8")
    assert rc_txt.count("setprop persist.sys.oaf.support true") >= 3

    bt_shim = (PORT_DIR / "shims" / "libbluetooth_shim.c").read_text(encoding="utf-8")
    assert 'dlopen("libbluetoot0.so"' in bt_shim
    assert "OPPO_BT_IFACE_WORDS 38u" in bt_shim
    assert "AOSP_BT_CB_WORDS    14u" in bt_shim
    assert "handsfree_client" in bt_shim

    diag_sh = (OVERLAY_DIR / "gw_oww251_diag.sh").read_text(encoding="utf-8")
    assert "OOBE_LOCK_DIR=" in diag_sh
    assert "silence_nfc_erpc_crash()" in diag_sh
    assert "disable-user --user 0 com.android.nfc" in diag_sh

    apply_v28 = (PORT_DIR / "apply_patch_v028.sh").read_text(encoding="utf-8")
    assert "system_v024_to_v028.bdp" in apply_v28
    assert "system_v027_to_v028.bdp" in apply_v28
    assert "gsi_tool wipe" in apply_v28
    assert "oww251-stage2-v0.2.8" in apply_v28


def test_v029_pairing_identity_and_reboot_script() -> None:
    """Guard v0.2.9 HeyTap Health pairing fixes (OWW251 model/color/marketname props + BT BDNAME 'hello'->'OPPO Watch X2 XXXX' shim) and non-destructive reboot_to_dsu.sh."""
    cfg = json.loads((PORT_DIR / "preadapt_config.json").read_text(encoding="utf-8"))
    sys_part = cfg["partitions"]["system"]
    for prop_file in ("system/etc/prop.default", "system/build.prop"):
        sk = sys_part["prop_patches"][prop_file]["set_keys"]
        assert sk["ro.product.model"] == "OWW251"
        assert sk["ro.product.system.model"] == "OWW251"
        assert sk["ro.hw.phone.color"] == "00000011"
        assert sk["ro.oppo.market.name"] == "OPPO Watch X2"
        assert sk["ro.separate.soft"] == "24908"
        assert sk["ro.boot.prjname"] == "24908"
        assert sk["net.bt.name"] == "OPPO Watch X2"
        assert sk["ro.gw_port.patch"].startswith("v0.2.")
    assert sys_part["prop_patches"]["system/etc/prop.default"]["set_keys"]["ro.debuggable"] == "0"

    bt_shim = (PORT_DIR / "shims" / "libbluetooth_shim.c").read_text(encoding="utf-8")
    assert "pthread_mutex_t g_shim_lock" in bt_shim
    assert "shim_adapter_properties_cb" in bt_shim
    assert 'OPPO Watch X2 %02X%02X' in bt_shim
    assert 'prop_str_equals(val, len, "hello")' in bt_shim
    assert "BT_IFACE_SLOT_SET_ADAPTER_PROPERTY  7u" in bt_shim

    reboot_sh = (PORT_DIR / "reboot_to_dsu.sh").read_text(encoding="utf-8")
    assert "gsi_tool enable --single-boot" in reboot_sh
    assert "gsi_tool wipe" not in reboot_sh, "reboot_to_dsu.sh must NEVER wipe DSU data!"
    assert "wipe-data" not in reboot_sh, "reboot_to_dsu.sh must NEVER wipe DSU userdata!"
    assert "\nreboot\n" in reboot_sh

    apply_v29 = (PORT_DIR / "apply_patch_v029.sh").read_text(encoding="utf-8")
    assert "system_v024_to_v029.bdp" in apply_v29
    assert "system_v028_to_v029.bdp" in apply_v29
    assert "reboot_to_dsu.sh" in apply_v29
    assert "oww251-stage2-v0.2.9" in apply_v29


def test_v0210_bt_state_on_name_retry() -> None:
    """Guard v0.2.10 fixes: BDNAME retry on BT_STATE_ON, OPPO/ColorOS Watch identity props, Wi-Fi /system/lib/modules symlink + loader, and pre-wipe SHA check in apply_patch_v0210.sh."""
    cfg = json.loads((PORT_DIR / "preadapt_config.json").read_text(encoding="utf-8"))
    sys_part = cfg["partitions"]["system"]
    for prop_file in ("system/etc/prop.default", "system/build.prop"):
        sk = sys_part["prop_patches"][prop_file]["set_keys"]
        assert sk["ro.gw_port.patch"].startswith("v0.2.")
        assert sk["ro.product.brand"] == "OPPO"
        assert sk["ro.product.system.brand"] == "OPPO"
        assert sk["ro.product.manufacturer"] == "OPPO"
        assert sk["ro.product.system.manufacturer"] == "OPPO"
        assert sk["ro.build.version.opporom"] in ("V7.0", "V14.0")
        assert sk["ro.build.version.ota"].startswith("OWW251_11.A.125")
        assert sk["ro.build.display.full_id"].startswith("OWW251_11_A.125")
    assert sys_part["prop_patches"]["system/build.prop"]["set_keys"]["ro.product.system.device"] == "projectx2ul"
    assert sys_part["prop_patches"]["system/etc/prop.default"]["set_keys"]["ro.debuggable"] == "0"

    symlinks = {s["path"]: s["target"] for s in sys_part.get("add_symlinks", [])}
    assert symlinks.get("system/lib/modules") == "/system_dlkm/lib/modules"
    erofs_py = (REPO_ROOT / "porting" / "common" / "ext4_to_erofs_preadapt.py").read_text(encoding="utf-8")
    assert '"add_symlinks"' in erofs_py
    assert 'stats["added_symlinks"]' in erofs_py

    bt_shim = (PORT_DIR / "shims" / "libbluetooth_shim.c").read_text(encoding="utf-8")
    assert "BT_CB_SLOT_ADAPTER_STATE_CHANGED    1u" in bt_shim
    assert "shim_adapter_state_changed_cb" in bt_shim
    assert "shim_set_adapter_property" in bt_shim
    assert 'try_commit_watch_bdname("BT_STATE_ON")' in bt_shim
    assert "if (rc == 0 && state_on)" in bt_shim

    diag_sh = (OVERLAY_DIR / "gw_oww251_diag.sh").read_text(encoding="utf-8")
    assert "ensure_wifi_modules()" in diag_sh
    assert "rfkill.ko" in diag_sh
    assert "cfg80211.ko scsc_wlan.ko" in diag_sh

    apply_v210 = (PORT_DIR / "apply_patch_v0210.sh").read_text(encoding="utf-8")
    assert "system_v024_to_v0210.bdp" in apply_v210
    assert "system_v029_to_v0210.bdp" in apply_v210
    assert "reboot_to_dsu.sh" in apply_v210
    assert "oww251-stage2-v0.2.10" in apply_v210
    assert apply_v210.index("\nCUR_SHA=") < apply_v210.index("\ngsi_tool wipe"), (
        "apply_patch_v0210.sh must validate CUR_SHA before calling gsi_tool wipe!"
    )


def test_v0211_mcu_ping_gatt_perm_and_nfc_removal() -> None:
    """Guard v0.2.11 fixes: OPPO MCU ping (type 20/21) via bt_jni_thread, GATT 0000afaf CCCD 0x0100->0x0140 normalization, persistent NfcNci removal, and bt_stack.conf diagnostics."""
    cfg = json.loads((PORT_DIR / "preadapt_config.json").read_text(encoding="utf-8"))
    sys_part = cfg["partitions"]["system"]
    assert "system/app/NfcNci" in sys_part["delete_paths"], (
        "Persistent system/app/NfcNci must be removed to stop 0.8s BES-eRPC SIGSEGV storm"
    )
    added_sys = {e["path"] for e in sys_part["add_files"]}
    assert "system/etc/bluetooth/bt_stack.conf" in added_sys

    for prop_file in ("system/etc/prop.default", "system/build.prop"):
        sk = sys_part["prop_patches"][prop_file]["set_keys"]
        assert sk["ro.gw_port.patch"].startswith("v0.2.")
    assert sys_part["prop_patches"]["system/etc/prop.default"]["set_keys"]["ro.debuggable"] == "0"
    assert sys_part["prop_patches"]["system/build.prop"]["set_keys"]["ro.product.system.device"] == "projectx2ul"

    bt_conf = (OVERLAY_DIR / "bt_stack.conf").read_text(encoding="utf-8")
    assert "TraceConf=true" in bt_conf
    assert "LoggingVModule=" in bt_conf
    assert "TRC_SMP=5" in bt_conf

    bt_shim = (PORT_DIR / "shims" / "libbluetooth_shim.c").read_text(encoding="utf-8")
    assert "BT_IFACE_SLOT_GET_ADAPTER_PROPERTY  6u" in bt_shim
    assert "OPPO_BT_PROP_MCU_STACK_STATE        20" in bt_shim
    assert "OPPO_BT_PROP_TRIGGER_ASSERT         21" in bt_shim
    assert "BT_STATE_OPPO_STACK_ON              5" in bt_shim
    assert "shim_get_adapter_property" in bt_shim
    assert "shim_gatts_add_service" in bt_shim
    assert "sizeof(gw_btgatt_db_element_t) == 36" in bt_shim
    assert "GATT_PERM_WRITE_ENC_MITM" in bt_shim

    apply_v211 = (PORT_DIR / "apply_patch_v0211.sh").read_text(encoding="utf-8")
    assert "system_v024_to_v0211.bdp" in apply_v211
    assert "system_v0210_to_v0211.bdp" in apply_v211
    assert "reboot_to_dsu.sh" in apply_v211
    assert "oww251-stage2-v0.2.11" in apply_v211
    assert apply_v211.index("\nCUR_SHA=") < apply_v211.index("\ngsi_tool wipe"), (
        "apply_patch_v0211.sh must validate CUR_SHA before calling gsi_tool wipe!"
    )


def test_v0212_ble_public_adv_and_bb15_shadow_bridge() -> None:
    """Guard v0.2.12 fixes: BLE Public BD_ADDR advertising patch for QR scan, BES2700 0000bb15 shadow GATT service bridge, LoggingVModule diagnostics, and dual-base apply_patch_v0212.sh."""
    cfg = json.loads((PORT_DIR / "preadapt_config.json").read_text(encoding="utf-8"))
    sys_part = cfg["partitions"]["system"]
    assert "system/app/NfcNci" in sys_part["delete_paths"]
    for prop_file in ("system/etc/prop.default", "system/build.prop"):
        sk = sys_part["prop_patches"][prop_file]["set_keys"]
        assert sk["ro.gw_port.patch"].startswith("v0.2.")
    assert sys_part["prop_patches"]["system/etc/prop.default"]["set_keys"]["ro.debuggable"] == "0"
    assert sys_part["prop_patches"]["system/build.prop"]["set_keys"]["ro.product.system.device"] == "projectx2ul"

    bt_conf = (OVERLAY_DIR / "bt_stack.conf").read_text(encoding="utf-8")
    assert "LoggingVModule=--vmodule=*/gatt/*=2,*/btm/btm_ble_multi_adv*=2" in bt_conf
    assert "TRC_GATT=" not in bt_conf

    adv_patcher = (PORT_DIR / "shims" / "patch_ble_public_adv.py").read_text(encoding="utf-8")
    assert "0x1DB754" in adv_patcher
    assert "0x1DC950" in adv_patcher
    assert "fcf7faff" in adv_patcher
    assert "fbf7fcfe" in adv_patcher
    assert "002000bf" in adv_patcher

    build_sh = (PORT_DIR / "build_bridges.sh").read_text(encoding="utf-8")
    assert "patch_ble_public_adv.py" in build_sh
    assert "mock_get_bb15_added_ok" in build_sh

    bt_shim = (PORT_DIR / "shims" / "libbluetooth_shim.c").read_text(encoding="utf-8")
    assert "sizeof(gw_btgatt_response_t) == 608" in bt_shim
    assert "shim_gatt_init" in bt_shim
    assert "shim_gatts_service_added_cb" in bt_shim
    assert "spawn_bb15_shadow_service" in bt_shim
    assert "shim_gatts_send_indication" in bt_shim
    assert "shim_gatts_send_response" in bt_shim
    assert "0xbb15u" in bt_shim
    assert "0x03f7u" in bt_shim
    assert "g_mcu_ping_seq" in bt_shim

    apply_v212 = (PORT_DIR / "apply_patch_v0212.sh").read_text(encoding="utf-8")
    assert "system_v024_to_v0212.bdp" in apply_v212
    assert "system_v0211_to_v0212.bdp" in apply_v212
    assert "reboot_to_dsu.sh" in apply_v212
    assert "oww251-stage2-v0.2.12" in apply_v212
    assert apply_v212.index("\nCUR_SHA=") < apply_v212.index("\ngsi_tool wipe"), (
        "apply_patch_v0212.sh must validate CUR_SHA before calling gsi_tool wipe!"
    )


def test_v0213_gatt_cb_16b_hook_and_skip_oobe_helper() -> None:
    """Guard v0.2.13 fix: 16-byte (4-word {size=16, client, server, scanner}) btgatt_callbacks_t hook in shim_gatt_init (fixes hooked=0 so 0000bb15 mounts), optional skip_oobe.sh helper, and dual-base apply_patch_v0213.sh."""
    cfg = json.loads((PORT_DIR / "preadapt_config.json").read_text(encoding="utf-8"))
    sys_part = cfg["partitions"]["system"]
    for prop_file in ("system/etc/prop.default", "system/build.prop"):
        sk = sys_part["prop_patches"][prop_file]["set_keys"]
        assert sk["ro.gw_port.patch"].startswith("v0.2.")
    assert sys_part["prop_patches"]["system/etc/prop.default"]["set_keys"]["ro.debuggable"] == "0"
    assert sys_part["prop_patches"]["system/build.prop"]["set_keys"]["ro.product.system.device"] == "projectx2ul"

    bt_shim = (PORT_DIR / "shims" / "libbluetooth_shim.c").read_text(encoding="utf-8")
    assert "AOSP_GATT_CB_MIN_WORDS" in bt_shim
    assert "GW_MAX_GATT_CB_WORDS" in bt_shim
    assert "memcpy(g_shim_gatt_cb, cb_words, caller_cb_sz);" in bt_shim
    assert "(caller=%uB, hooked=%d)" in bt_shim

    build_sh = (PORT_DIR / "build_bridges.sh").read_text(encoding="utf-8")
    assert "w[0] != 16u" in build_sh
    assert "mock_get_scanner_cb" in build_sh

    skip_sh = (PORT_DIR / "skip_oobe.sh").read_text(encoding="utf-8")
    assert "device_provisioned 1" in skip_sh
    assert "user_setup_complete 1" in skip_sh
    assert "setup_wizard_state 2" in skip_sh
    assert "com.heytap.wearable.launcher/.Launcher" in skip_sh

    apply_v213 = (PORT_DIR / "apply_patch_v0213.sh").read_text(encoding="utf-8")
    assert "system_v024_to_v0213.bdp" in apply_v213
    assert "system_v0212_to_v0213.bdp" in apply_v213
    assert "reboot_to_dsu.sh" in apply_v213
    assert "skip_oobe.sh" in apply_v213
    assert "oww251-stage2-v0.2.13" in apply_v213
    assert apply_v213.index("\nCUR_SHA=") < apply_v213.index("\ngsi_tool wipe"), (
        "apply_patch_v0213.sh must validate CUR_SHA before calling gsi_tool wipe!"
    )


def test_v0214_smp_public_conn_addr_fix() -> None:
    """Guard v0.2.14 fix: btm_ble_refresh_local_resolvable_private_addr (0x1D3C6C: 90b1 -> 20b1) sets BLE_ADDR_PUBLIC + public BD_ADDR when local_rpa is all-zeros, fixing SMP LE SC DHKey Check failure (status=11), and dual-base apply_patch_v0214.sh."""
    cfg = json.loads((PORT_DIR / "preadapt_config.json").read_text(encoding="utf-8"))
    sys_part = cfg["partitions"]["system"]
    for prop_file in ("system/etc/prop.default", "system/build.prop"):
        sk = sys_part["prop_patches"][prop_file]["set_keys"]
        assert sk["ro.gw_port.patch"].startswith("v0.2.")
    assert sys_part["prop_patches"]["system/etc/prop.default"]["set_keys"]["ro.debuggable"] == "0"
    assert sys_part["prop_patches"]["system/build.prop"]["set_keys"]["ro.product.system.device"] == "projectx2ul"

    adv_patcher = (PORT_DIR / "shims" / "patch_ble_public_adv.py").read_text(encoding="utf-8")
    assert "0x1D3C6C" in adv_patcher
    assert "90b1" in adv_patcher
    assert "20b1" in adv_patcher

    bt_conf = (OVERLAY_DIR / "bt_stack.conf").read_text(encoding="utf-8")
    assert "TRC_BTM=5" in bt_conf

    apply_v214 = (PORT_DIR / "apply_patch_v0214.sh").read_text(encoding="utf-8")
    assert "system_v024_to_v0214.bdp" in apply_v214
    assert "system_v0213_to_v0214.bdp" in apply_v214
    assert "reboot_to_dsu.sh" in apply_v214
    assert "skip_oobe.sh" in apply_v214
    assert "oww251-stage2-v0.2.14" in apply_v214
    assert apply_v214.index("\nCUR_SHA=") < apply_v214.index("\ngsi_tool wipe"), (
        "apply_patch_v0214.sh must validate CUR_SHA before calling gsi_tool wipe!"
    )


def test_v0215_dcc_stub_ksc_response() -> None:
    """Guard v0.2.15 fix: dccservice_stub emulates async FLAG_ONEWAY MCU responses (389->390, 391->392, {0x08,0x01}) on ISensorDataChangedListener so HeyAccessory KSC storage succeeds, and dual-base apply_patch_v0215.sh."""
    cfg = json.loads((PORT_DIR / "preadapt_config.json").read_text(encoding="utf-8"))
    sys_part = cfg["partitions"]["system"]
    for prop_file in ("system/etc/prop.default", "system/build.prop"):
        sk = sys_part["prop_patches"][prop_file]["set_keys"]
        assert sk["ro.gw_port.patch"].startswith("v0.2.")
    assert sys_part["prop_patches"]["system/etc/prop.default"]["set_keys"]["ro.debuggable"] == "0"
    assert sys_part["prop_patches"]["system/build.prop"]["set_keys"]["ro.product.system.device"] == "projectx2ul"

    bundle_sh = (PORT_DIR / "build_dsu_bundle.sh").read_text(encoding="utf-8")
    assert "VERSION=oww251-stage2-v0.2." in bundle_sh

    dcc_cpp = (BRIDGES_DIR / "dcc_stub" / "dccservice_stub.cpp").read_text(encoding="utf-8")
    assert "com.oppo.sensorhub.service.ISensorDataChangedListener" in dcc_cpp
    assert "{389, 390, kKscSuccessProto" in dcc_cpp
    assert "{391, 392, kKscSuccessProto" in dcc_cpp
    assert "{0x08, 0x01}" in dcc_cpp
    assert "FLAG_ONEWAY" in dcc_cpp
    assert "scheduleResponseAsync" in dcc_cpp
    assert "std::thread(" in dcc_cpp

    apply_v215 = (PORT_DIR / "apply_patch_v0215.sh").read_text(encoding="utf-8")
    assert "system_v024_to_v0215.bdp" in apply_v215
    assert "system_v0214_to_v0215.bdp" in apply_v215
    assert "reboot_to_dsu.sh" in apply_v215
    assert "skip_oobe.sh" in apply_v215
    assert "oww251-stage2-v0.2.15" in apply_v215
    assert "091cc2375e72248c50eee6db933c10099b1847939095b2bb57fed42f950d738e" in apply_v215
    assert "adb shell" not in apply_v215
    assert apply_v215.index("\nCUR_SHA=") < apply_v215.index("\ngsi_tool wipe"), (
        "apply_patch_v0215.sh must validate CUR_SHA before calling gsi_tool wipe!"
    )


def test_v0216_diag_logging_and_logcat_capacity() -> None:
    """Guard v0.2.16 diagnostic build: 64MB logcat recorder scaled to <=60% /cache free space, HeyTap debug log switches enabled, and dual-base apply_patch_v0216.sh."""
    cfg = json.loads((PORT_DIR / "preadapt_config.json").read_text(encoding="utf-8"))
    sys_part = cfg["partitions"]["system"]
    for prop_file in ("system/etc/prop.default", "system/build.prop"):
        sk = sys_part["prop_patches"][prop_file]["set_keys"]
        assert sk["ro.gw_port.patch"].startswith("v0.2.")
        assert sk["persist.sys.assert.panic"] == "true"
        assert sk["persist.sys.assert.enable"] == "true"
        assert sk["persist.sys.oaflog.enable"] == "true"
    assert sys_part["prop_patches"]["system/etc/prop.default"]["set_keys"]["ro.debuggable"] == "0"
    assert sys_part["prop_patches"]["system/build.prop"]["set_keys"]["ro.product.system.device"] == "projectx2ul"

    bundle_sh = (PORT_DIR / "build_dsu_bundle.sh").read_text(encoding="utf-8")
    assert "VERSION=oww251-stage2-v0.2." in bundle_sh

    rc_txt = (OVERLAY_DIR / "gw_oww251_port.rc").read_text(encoding="utf-8")
    assert "setprop persist.sys.oaflog.enable false" not in rc_txt
    assert rc_txt.count("setprop persist.sys.oaflog.enable true") >= 3
    assert rc_txt.count("setprop persist.sys.assert.panic true") >= 3
    assert rc_txt.count("setprop persist.sys.assert.enable true") >= 3

    diag_sh = (OVERLAY_DIR / "gw_oww251_diag.sh").read_text(encoding="utf-8")
    assert "logcat -G 16M" in diag_sh
    assert "LOGCAT_R=8192" in diag_sh
    assert "LOGCAT_N=8" in diag_sh
    assert "LOGCAT_R=4096" in diag_sh
    assert "CACHE_FREE_KB * 60 / 100" in diag_sh
    assert 'rm -f "${LOGCAT}".[0-9]' in diag_sh
    assert "setprop persist.sys.assert.panic true" in diag_sh
    assert "setprop persist.sys.assert.enable true" in diag_sh
    assert "setprop persist.sys.oaflog.enable true" in diag_sh
    assert "chosen_r=${LOGCAT_R} chosen_n=${LOGCAT_N}" in diag_sh

    apply_v216 = (PORT_DIR / "apply_patch_v0216.sh").read_text(encoding="utf-8")
    assert "system_v024_to_v0216.bdp" in apply_v216
    assert "system_v0215_to_v0216.bdp" in apply_v216
    assert "reboot_to_dsu.sh" in apply_v216
    assert "skip_oobe.sh" in apply_v216
    assert "oww251-stage2-v0.2.16" in apply_v216
    assert "41e90eb4c03dafbed74dc197108cad6a7f3b402e61fb68321d2347db848d8cae" in apply_v216
    assert "adb shell" not in apply_v216
    assert apply_v216.index("\nCUR_SHA=") < apply_v216.index("\ngsi_tool wipe"), (
        "apply_patch_v0216.sh must validate CUR_SHA before calling gsi_tool wipe!"
    )


def test_v0217_ios_dm_work_mode_and_ancs_fix() -> None:
    """Guard v0.2.17 iOS HeyTap Health pairing fix: DM_WORK_MODE(35) OAF reply + ANCS 7215->7216 + dual-base apply_patch_v0217.sh."""
    cfg = json.loads((PORT_DIR / "preadapt_config.json").read_text(encoding="utf-8"))
    sys_part = cfg["partitions"]["system"]
    for prop_file in ("system/etc/prop.default", "system/build.prop"):
        sk = sys_part["prop_patches"][prop_file]["set_keys"]
        assert sk["ro.gw_port.patch"].startswith("v0.2.")
    assert sys_part["prop_patches"]["system/etc/prop.default"]["set_keys"]["ro.debuggable"] == "0"
    assert sys_part["prop_patches"]["system/build.prop"]["set_keys"]["ro.product.system.device"] == "projectx2ul"

    bundle_sh = (PORT_DIR / "build_dsu_bundle.sh").read_text(encoding="utf-8")
    assert "VERSION=oww251-stage2-v0.2." in bundle_sh

    bt_shim = (PORT_DIR / "shims" / "libbluetooth_shim.c").read_text(encoding="utf-8")
    assert "BT_GATTS_CB_SLOT_INDICATION_SENT" in bt_shim
    assert "oaf_crc16_arc" in bt_shim
    assert "snoop_bb15_outgoing_oaf_locked" in bt_shim
    assert "wear:devicemanager;" in bt_shim
    assert "build_dm_work_mode_reply" in bt_shim
    assert "dm_work_mode_reply_thread" in bt_shim
    assert "shim_gatts_indication_sent_cb" in bt_shim

    dcc_cpp = (PORT_DIR / "hal_bridges" / "dcc_stub" / "dccservice_stub.cpp").read_text(encoding="utf-8")
    assert "7215, 7216" in dcc_cpp
    assert "kAncsDisconnectedProto" in dcc_cpp

    apply_v217 = (PORT_DIR / "apply_patch_v0217.sh").read_text(encoding="utf-8")
    assert "system_v024_to_v0217.bdp" in apply_v217
    assert "system_v0216_to_v0217.bdp" in apply_v217
    assert "reboot_to_dsu.sh" in apply_v217
    assert "skip_oobe.sh" in apply_v217
    assert "oww251-stage2-v0.2.17" in apply_v217
    assert "7d1e4d8ac443d2ea2e6329435225e0a90316f06ddc240115d8413337ad3076e5" in apply_v217
    assert "adb shell" not in apply_v217
    assert apply_v217.index("\nCUR_SHA=") < apply_v217.index("\ngsi_tool wipe"), (
        "apply_patch_v0217.sh must validate CUR_SHA before calling gsi_tool wipe!"
    )


def test_v0218_bb15_to_aa15_handoff() -> None:
    """Guard v0.2.18 seamless 0000bb15->0000aa15 OAF handoff, btgatt_server disconnect hook, and dual-base apply_patch_v0218.sh."""
    cfg = json.loads((PORT_DIR / "preadapt_config.json").read_text(encoding="utf-8"))
    sys_part = cfg["partitions"]["system"]
    for prop_file in ("system/etc/prop.default", "system/build.prop"):
        sk = sys_part["prop_patches"][prop_file]["set_keys"]
        assert sk["ro.gw_port.patch"].startswith("v0.2.")
    assert sys_part["prop_patches"]["system/etc/prop.default"]["set_keys"]["ro.debuggable"] == "0"
    assert sys_part["prop_patches"]["system/build.prop"]["set_keys"]["ro.product.system.device"] == "projectx2ul"

    bundle_sh = (PORT_DIR / "build_dsu_bundle.sh").read_text(encoding="utf-8")
    assert "VERSION=oww251-stage2-v0.2." in bundle_sh

    bt_shim = (PORT_DIR / "shims" / "libbluetooth_shim.c").read_text(encoding="utf-8")
    assert "BT_GATTS_SLOT_DISCONNECT" in bt_shim
    assert "shim_gatts_disconnect" in bt_shim
    assert "conn_handed_off_locked" in bt_shim
    assert "Seamless 0000bb15->0000aa15 handoff started" in bt_shim
    assert "Swallowed HeyAccessory serverDisconnect during 0000bb15->0000aa15 handoff" in bt_shim
    assert "Isolated post-handoff 0000bb15 write" in bt_shim

    build_sh = (PORT_DIR / "build_bridges.sh").read_text(encoding="utf-8")
    assert "mock_gatts_disconnect" in build_sh
    assert "bb15->aa15 handoff" in build_sh

    apply_v218 = (PORT_DIR / "apply_patch_v0218.sh").read_text(encoding="utf-8")
    assert "system_v024_to_v0218.bdp" in apply_v218
    assert "system_v0217_to_v0218.bdp" in apply_v218
    assert "reboot_to_dsu.sh" in apply_v218
    assert "skip_oobe.sh" in apply_v218
    assert "oww251-stage2-v0.2.18" in apply_v218
    assert "347a2bce45790c4bf7b0d8a7e36613e8b22b90232aa292388d7fc0567d8e74e3" in apply_v218
    assert "SYSTEM_BYTES=1723387904" in apply_v218
    assert "adb shell" not in apply_v218
    assert apply_v218.index("\nCUR_SHA=") < apply_v218.index("\ngsi_tool wipe"), (
        "apply_patch_v0218.sh must validate CUR_SHA before calling gsi_tool wipe!"
    )


def test_v0219_mediaextractor_memfd_seccomp() -> None:
    """Guard v0.2.19 mediaextractor seccomp memfd_create/ftruncate fix (prevents PairMediaPlayer 2^N loop and Oobe ANR) and dual-base apply_patch_v0219.sh."""
    cfg = json.loads((PORT_DIR / "preadapt_config.json").read_text(encoding="utf-8"))
    sys_part = cfg["partitions"]["system"]
    added_sys = {e["path"]: e for e in sys_part["add_files"]}
    assert "system/apex/com.android.media/etc/seccomp_policy/mediaextractor.policy" in added_sys
    assert "system/etc/seccomp_policy/mediaextractor.policy" in added_sys
    assert added_sys["system/apex/com.android.media/etc/seccomp_policy/mediaextractor.policy"]["selinux"] == "u:object_r:system_file:s0"
    assert added_sys["system/etc/seccomp_policy/mediaextractor.policy"]["selinux"] == "u:object_r:system_seccomp_policy_file:s0"

    for prop_file in ("system/etc/prop.default", "system/build.prop"):
        sk = sys_part["prop_patches"][prop_file]["set_keys"]
        assert sk["ro.gw_port.patch"].startswith("v0.2.")
    assert sys_part["prop_patches"]["system/etc/prop.default"]["set_keys"]["ro.debuggable"] == "0"
    assert sys_part["prop_patches"]["system/build.prop"]["set_keys"]["ro.product.system.device"] == "projectx2ul"

    bundle_sh = (PORT_DIR / "build_dsu_bundle.sh").read_text(encoding="utf-8")
    assert "VERSION=oww251-stage2-v0.2." in bundle_sh

    policy = (OVERLAY_DIR / "mediaextractor.policy").read_text(encoding="utf-8")
    assert "memfd_create: 1" in policy
    assert "ftruncate: 1" in policy
    assert "ftruncate64: 1" in policy

    apply_v219 = (PORT_DIR / "apply_patch_v0219.sh").read_text(encoding="utf-8")
    assert "system_v024_to_v0219.bdp" in apply_v219
    assert "system_v0218_to_v0219.bdp" in apply_v219
    assert "reboot_to_dsu.sh" in apply_v219
    assert "skip_oobe.sh" in apply_v219
    assert "oww251-stage2-v0.2.19" in apply_v219
    assert "931c2684d45872778f4b2e812d23ef77f4a63097942a6ea2e7227a69267019f4" in apply_v219
    assert "SYSTEM_BYTES=1723392000" in apply_v219
    assert "adb shell" not in apply_v219
    assert apply_v219.index("\nCUR_SHA=") < apply_v219.index("\ngsi_tool wipe"), (
        "apply_patch_v0219.sh must validate CUR_SHA before calling gsi_tool wipe!"
    )


def test_v0220_stagefright_codec2_and_libion_dmabuf(tmp_path):
    """v0.2.20 must unlock Codec2 past absent Android 16 OMX, mark mediaswcodec permissive, and bridge libion to /dev/dma_heap/system."""
    cfg = json.loads((PORT_DIR / "preadapt_config.json").read_text(encoding="utf-8"))
    sys_part = cfg["partitions"]["system"]
    add_files = {f["path"]: f for f in sys_part["add_files"]}

    assert add_files["system/lib/libstagefright.so"]["source"] == "@BUILD_BRIDGES_DIR@/lib/libstagefright.so"
    assert add_files["system/lib/libstagefright.so"]["selinux"] == "u:object_r:system_lib_file:s0"
    for ion_path in (
        "system/lib/libion.so",
        "system/apex/com.android.media.swcodec/lib/libion.so",
        "system/apex/com.android.vndk.current/lib/libion.so",
    ):
        assert add_files[ion_path]["source"] == "@BUILD_BRIDGES_DIR@/lib/libion.so"
        assert add_files[ion_path]["selinux"] == "u:object_r:system_lib_file:s0"

    for prop_file in ("system/etc/prop.default", "system/build.prop"):
        sk = sys_part["prop_patches"][prop_file]["set_keys"]
        assert sk["ro.gw_port.patch"].startswith("v0.2.")

    bundle_sh = (PORT_DIR / "build_dsu_bundle.sh").read_text(encoding="utf-8")
    assert "VERSION=oww251-stage2-v0.2." in bundle_sh

    bridges_sh = (PORT_DIR / "build_bridges.sh").read_text(encoding="utf-8")
    assert "patch_stagefright_codec2.py" in bridges_sh
    assert "libion_dmabuf.c" in bridges_sh

    se_py = (PORT_DIR / "selinux" / "generate_202504_bridge.py").read_text(encoding="utf-8")
    assert '"mediaswcodec"' in se_py

    # Exercise patch_stagefright_codec2.py on a synthetic ELF buffer (both C1 & C2 + idempotency)
    import sys

    sys.path.insert(0, str(PORT_DIR / "shims"))
    try:
        import patch_stagefright_codec2 as psc

        max_end = max(off for _, off in psc.PATCH_SITES) + len(psc.ORIG_SEQ)
        buf = bytearray(max_end + 32)
        buf[:4] = b"\x7fELF"
        for _, off in psc.PATCH_SITES:
            buf[off : off + len(psc.ORIG_SEQ)] = psc.ORIG_SEQ
        src = tmp_path / "libstagefright_orig.so"
        dst = tmp_path / "libstagefright_patched.so"
        src.write_bytes(buf)
        psc.patch_libstagefright(src, dst)
        out = dst.read_bytes()
        for _, off in psc.PATCH_SITES:
            assert out[off : off + len(psc.PATCH_SEQ)] == psc.PATCH_SEQ
        assert psc.ORIG_SEQ not in out
        # Idempotent re-run
        psc.patch_libstagefright(dst, dst)
    finally:
        sys.path.pop(0)

    ion_c = (PORT_DIR / "shims" / "libion_dmabuf.c").read_text(encoding="utf-8")
    assert "/dev/dma_heap/system" in ion_c
    assert "DMA_HEAP_IOCTL_ALLOC" in ion_c
    for sym in (
        "ion_open", "ion_close", "ion_is_legacy", "ion_is_using_modular_heaps",
        "ion_alloc", "ion_alloc_fd", "ion_free", "ion_map", "ion_share",
        "ion_import", "ion_sync_fd", "ion_query_heap_cnt", "ion_query_get_heaps",
    ):
        assert sym in ion_c

    apply_v220 = (PORT_DIR / "apply_patch_v0220.sh").read_text(encoding="utf-8")
    assert "system_v024_to_v0220.bdp" in apply_v220
    assert "system_v0219_to_v0220.bdp" in apply_v220
    assert "reboot_to_dsu.sh" in apply_v220
    assert "skip_oobe.sh" in apply_v220
    assert "oww251-stage2-v0.2.20" in apply_v220
    assert "4540106dd80c3f43f2031030fb6c14b7f5eae836a0bd41d546f9ccd9eec571a8" in apply_v220
    assert "SYSTEM_BYTES=1723392000" in apply_v220
    assert "adb shell" not in apply_v220
    assert apply_v220.index("\nCUR_SHA=") < apply_v220.index("\ngsi_tool wipe"), (
        "apply_patch_v0220.sh must validate CUR_SHA before calling gsi_tool wipe!"
    )


def test_v0221_mediacodeclist_c1_and_c2():
    """v0.2.21 must patch BOTH MediaCodecList C1 (0xa73cc) and C2 (0xa7b10) constructors and ship dual-base patcher."""
    cfg = json.loads((PORT_DIR / "preadapt_config.json").read_text(encoding="utf-8"))
    sys_part = cfg["partitions"]["system"]
    for prop_file in ("system/etc/prop.default", "system/build.prop"):
        sk = sys_part["prop_patches"][prop_file]["set_keys"]
        assert sk["ro.gw_port.patch"].startswith("v0.2.")

    bundle_sh = (PORT_DIR / "build_dsu_bundle.sh").read_text(encoding="utf-8")
    assert "VERSION=oww251-stage2-v0.2." in bundle_sh

    patch_py = (PORT_DIR / "shims" / "patch_stagefright_codec2.py").read_text(encoding="utf-8")
    assert "0xA73C4" in patch_py
    assert "0xA7B08" in patch_py
    assert "leftover = data.find(ORIG_SEQ)" in patch_py

    apply_v221 = (PORT_DIR / "apply_patch_v0221.sh").read_text(encoding="utf-8")
    assert "system_v024_to_v0221.bdp" in apply_v221
    assert "system_v0220_to_v0221.bdp" in apply_v221
    assert "reboot_to_dsu.sh" in apply_v221
    assert "skip_oobe.sh" in apply_v221
    assert "oww251-stage2-v0.2.21" in apply_v221
    assert "854eb70aa42561e34eb14bd6deb09a49e02d80eff02388e7dac9ea12ffd67832" in apply_v221
    assert "SYSTEM_BYTES=1723392000" in apply_v221
    assert "adb shell" not in apply_v221
    assert apply_v221.index("\nCUR_SHA=") < apply_v221.index("\ngsi_tool wipe"), (
        "apply_patch_v0221.sh must validate CUR_SHA before calling gsi_tool wipe!"
    )


def test_v0222_audio_stream_default_and_mediaswcodec_policy():
    """v0.2.22 must fix HIDL 7.0 AUDIO_STREAM_DEFAULT -> empty string (+ ENFORCED_AUDIBLE), harden mediaswcodec.policy, and ship 3-base patcher."""
    cfg = json.loads((PORT_DIR / "preadapt_config.json").read_text(encoding="utf-8"))
    sys_part = cfg["partitions"]["system"]
    add_files = {f["path"]: f for f in sys_part["add_files"]}

    pol_path = "system/apex/com.android.media.swcodec/etc/seccomp_policy/mediaswcodec.policy"
    assert pol_path in add_files
    assert add_files[pol_path]["source"] == "overlay_files/mediaswcodec.policy"
    assert add_files[pol_path]["mode"] == "0644"
    assert add_files[pol_path]["selinux"] == "u:object_r:system_file:s0"

    for prop_file in ("system/etc/prop.default", "system/build.prop"):
        sk = sys_part["prop_patches"][prop_file]["set_keys"]
        assert sk["ro.gw_port.patch"].startswith("v0.2.")

    bundle_sh = (PORT_DIR / "build_dsu_bundle.sh").read_text(encoding="utf-8")
    assert "VERSION=oww251-stage2-v0.2." in bundle_sh

    audio_cpp = (BRIDGES_DIR / "audio_bridge" / "audio60_bridge_service.cpp").read_text(encoding="utf-8")
    audio_code = "\n".join(line.split("//", 1)[0] for line in audio_cpp.splitlines())
    assert '"AUDIO_STREAM_DEFAULT"' not in audio_code
    assert 'case C6::AudioStreamType::ENFORCED_AUDIBLE: return "AUDIO_STREAM_ENFORCED_AUDIBLE";' in audio_cpp
    assert 'case C6::AudioStreamType::DEFAULT:' in audio_cpp
    assert 'default: return "";' in audio_cpp

    sw_policy = (OVERLAY_DIR / "mediaswcodec.policy").read_text(encoding="utf-8")
    for sc in (
        "getpriority: 1", "sched_get_priority_max: 1", "sched_get_priority_min: 1",
        "sched_setscheduler: 1", "statfs64: 1", "setsockopt: 1", "getsockopt: 1",
        "sendmsg: 1", "dup2: 1", "dup3: 1", "eventfd2: 1", "epoll_create1: 1",
        "epoll_ctl: 1", "epoll_pwait: 1", "sched_getaffinity: 1", "sched_setaffinity: 1",
        "getppid: 1", "sysinfo: 1",
    ):
        assert sc in sw_policy, f"Missing syscall {sc} in mediaswcodec.policy"

    apply_v222 = (PORT_DIR / "apply_patch_v0222.sh").read_text(encoding="utf-8")
    assert "system_v024_to_v0222.bdp" in apply_v222
    assert "system_v0220_to_v0222.bdp" in apply_v222
    assert "system_v0221_to_v0222.bdp" in apply_v222
    assert "reboot_to_dsu.sh" in apply_v222
    assert "skip_oobe.sh" in apply_v222
    assert "oww251-stage2-v0.2.22" in apply_v222
    assert "f795c5435c811051af63e6382eebd676be7d36dc57d58ce8d1929afd66ce6a32" in apply_v222
    assert "SYSTEM_BYTES=1723392000" in apply_v222
    assert "adb shell" not in apply_v222
    assert apply_v222.index("\nCUR_SHA=") < apply_v222.index("\ngsi_tool wipe"), (
        "apply_patch_v0222.sh must validate CUR_SHA before calling gsi_tool wipe!"
    )


def test_v0223_bb15_handoff_termination_and_display_id():
    """v0.2.23 must tear down 0000bb15 OAF sessions + Capex on handoff, filter bb15 Capex query, reject post-handoff bb15 SC reqs, and set sys.build.display.id."""
    cfg = json.loads((PORT_DIR / "preadapt_config.json").read_text(encoding="utf-8"))
    sys_part = cfg["partitions"]["system"]
    for prop_file in ("system/etc/prop.default", "system/build.prop"):
        sk = sys_part["prop_patches"][prop_file]["set_keys"]
        assert sk["ro.gw_port.patch"].startswith("v0.2.")
    assert sys_part["prop_patches"]["system/etc/prop.default"]["set_keys"]["sys.build.display.id"] == "OWW251_11_A.125"

    rc = (OVERLAY_DIR / "gw_oww251_port.rc").read_text(encoding="utf-8")
    assert "setprop sys.build.display.id OWW251_11_A.125" in rc

    bundle_sh = (PORT_DIR / "build_dsu_bundle.sh").read_text(encoding="utf-8")
    assert "VERSION=oww251-stage2-v0.2." in bundle_sh

    bt_shim = (PORT_DIR / "shims" / "libbluetooth_shim.c").read_text(encoding="utf-8")
    for sym in (
        "build_oaf_service_termination_req",
        "build_oaf_sc_reject_rsp",
        "build_oaf_capex_uninstall_from_rsp",
        "maybe_filter_bb15_capex_query",
        "maybe_prepare_bb15_sc_reject_locked",
        "send_bb15_synthetic_frame_now",
        "snoop_bb15_outgoing_oaf_locked",
        "clear_bb15_oaf_state_locked",
        "CapexUninstall(dm)",
    ):
        assert sym in bt_shim, f"Missing {sym} in libbluetooth_shim.c"

    apply_v223 = (PORT_DIR / "apply_patch_v0223.sh").read_text(encoding="utf-8")
    assert "system_v024_to_v0223.bdp" in apply_v223
    assert "system_v0222_to_v0223.bdp" in apply_v223
    assert "reboot_to_dsu.sh" in apply_v223
    assert "skip_oobe.sh" in apply_v223
    assert "oww251-stage2-v0.2.23" in apply_v223
    assert "a9d53eee0163dd60a2917772cc8637657cfe0e58f888aca1d061daa6379fce48" in apply_v223
    assert "SYSTEM_BYTES=1723396096" in apply_v223
    assert "adb shell" not in apply_v223
    assert apply_v223.index("\nCUR_SHA=") < apply_v223.index("\ngsi_tool wipe"), (
        "apply_patch_v0223.sh must validate CUR_SHA before calling gsi_tool wipe!"
    )


def test_v0224_mcu_dm_to_oaf_bridge():
    """v0.2.24 must bridge MCU-proxied HeyDeviceCompanion replies (1034/1038/1040/1054 -> cmd 5/7/8/73/15) over @gw_oww251_oaf_dm_bridge into the live 0000aa15 OAF session."""
    cfg = json.loads((PORT_DIR / "preadapt_config.json").read_text(encoding="utf-8"))
    sys_part = cfg["partitions"]["system"]
    for prop_file in ("system/etc/prop.default", "system/build.prop"):
        sk = sys_part["prop_patches"][prop_file]["set_keys"]
        assert sk["ro.gw_port.patch"].startswith("v0.2.")

    bundle_sh = (PORT_DIR / "build_dsu_bundle.sh").read_text(encoding="utf-8")
    assert "VERSION=oww251-stage2-v0.2." in bundle_sh

    dcc_cpp = (BRIDGES_DIR / "dcc_stub" / "dccservice_stub.cpp").read_text(encoding="utf-8")
    for sym in (
        "kOafDmBridgeSocketName",
        '"gw_oww251_oaf_dm_bridge"',
        "mapMcuMsgToOafDmCmd",
        "forwardDmPayloadToOafBridge",
        "case 1034:",
        "case 1038:",
        "case 1040:",
        "case 1054:",
    ):
        assert sym in dcc_cpp, f"Missing {sym} in dccservice_stub.cpp"

    bt_shim = (PORT_DIR / "shims" / "libbluetooth_shim.c").read_text(encoding="utf-8")
    for sym in (
        "GW_OAF_DM_BRIDGE_SOCK_NAME",
        '"gw_oww251_oaf_dm_bridge"',
        "g_aa15_dm_session_id",
        "g_aa15_dm_conn_id",
        "build_oaf_dm_data_frame",
        "snoop_aa15_oaf_locked",
        "gw_parse_dm_bridge_packet",
        "send_oaf_dm_bridged_frame",
        "dm_bridge_listener_thread",
        "ensure_dm_bridge_started",
    ):
        assert sym in bt_shim, f"Missing {sym} in libbluetooth_shim.c"

    apply_v224 = (PORT_DIR / "apply_patch_v0224.sh").read_text(encoding="utf-8")
    assert "system_v024_to_v0224.bdp" in apply_v224
    assert "system_v0223_to_v0224.bdp" in apply_v224
    assert "reboot_to_dsu.sh" in apply_v224
    assert "skip_oobe.sh" in apply_v224
    assert "oww251-stage2-v0.2.24" in apply_v224
    assert "f512c04c567efda2484489e4f9ce138d128dbc0f838c6bfb727e5d737a7f69e4" in apply_v224
    assert "SYSTEM_BYTES=1723400192" in apply_v224
    assert "adb shell" not in apply_v224
    assert apply_v224.index("\nCUR_SHA=") < apply_v224.index("\ngsi_tool wipe"), (
        "apply_patch_v0224.sh must validate CUR_SHA before calling gsi_tool wipe!"
    )


def test_v0225_buttons_salemode_reserve_ancs_bakasu():
    """v0.2.25 must remap F1/F2 keys, set ro.oppo.salemode.state=3 (fixes demo prompt + charging animation), seed /system/reserve + /data/adb/ksud, bridge dynamic ANCS 7216 + wear:health/sports OAF, and stage BakaSU Wear ARM32."""
    cfg = json.loads((PORT_DIR / "preadapt_config.json").read_text(encoding="utf-8"))
    sys_part = cfg["partitions"]["system"]

    # 1. SaleMode=3 (exit retail sellmode) & v0.2.x patch tag
    for prop_file in ("system/etc/prop.default", "system/build.prop"):
        sk = sys_part["prop_patches"][prop_file]["set_keys"]
        assert sk["ro.oppo.salemode.state"] == "3"
        assert sk["ro.gw_port.patch"].startswith("v0.2.")
    assert sys_part["prop_patches"]["system/etc/prop.default"]["set_keys"]["ro.debuggable"] == "0"

    # 2. Reserve seeder + BakaSU Wear ARM32 staging entries (zero binaries in git)
    added_dirs = {d["path"] for d in sys_part["add_dirs"]}
    assert "system/etc/bakasu" in added_dirs
    added_files = {f["path"]: f for f in sys_part["add_files"]}
    assert added_files["system/bin/gw_seed_reserve.sh"]["selinux"] == "u:object_r:gw_oww251_bridge_exec:s0"
    assert added_files["system/etc/bakasu/BakaSU-Wear.apk"]["source"] == "@BUILD_BRIDGES_DIR@/bakasu/BakaSU-Wear.apk"
    assert added_files["system/etc/bakasu/ksud"]["source"] == "@BUILD_BRIDGES_DIR@/bakasu/ksud"

    bundle_sh = (PORT_DIR / "build_dsu_bundle.sh").read_text(encoding="utf-8")
    assert "VERSION=oww251-stage2-v0.2." in bundle_sh
    assert "898cb340d3ed54637f7c49a79bca2e1d902a46229fd4cc6e2b874576674c6ff7" in bundle_sh
    assert "0e1916d83d6aca3f464888ac035e765fdbe3d07eb26469d6b1b96f5fcba98a77" in bundle_sh

    # 3. post-fs-data seeder + post-boot BakaSU APK installer
    rc_txt = (OVERLAY_DIR / "gw_oww251_port.rc").read_text(encoding="utf-8")
    assert "exec u:r:gw_oww251_bridge:s0 root root -- /system/bin/gw_seed_reserve.sh" in rc_txt

    seed_sh = (OVERLAY_DIR / "gw_seed_reserve.sh").read_text(encoding="utf-8")
    assert 'BAKASU_KSUD_DST="/data/adb/ksud"' in seed_sh
    assert 'SENTINEL="/data/system/.gw_reserve_seeded"' in seed_sh
    assert "HeyThemeStore" in seed_sh
    assert "restorecon -RF" in seed_sh

    diag_sh = (OVERLAY_DIR / "gw_oww251_diag.sh").read_text(encoding="utf-8")
    assert "ensure_bakasu_manager()" in diag_sh
    assert "com.resukisu.resukisu" in diag_sh
    assert "/system/etc/bakasu/BakaSU-Wear.apk" in diag_sh

    # 4. Dynamic ANCS (@gw_oww251_dcc_events -> 7216) + wear:health/sports OAF bridge
    dcc_cpp = (BRIDGES_DIR / "dcc_stub" / "dccservice_stub.cpp").read_text(encoding="utf-8")
    for sym in (
        "kDccEventsSocketName",
        '"gw_oww251_dcc_events"',
        "kAncsConnectedProto",
        "mapMcuMsgToOafBridge",
        "onAncsStateEvent",
        "startEventListener",
        "case 9907:",
        "case 10007:",
        "case 10011:",
        "case 10000:",
    ):
        assert sym in dcc_cpp, f"Missing {sym} in dccservice_stub.cpp"

    bt_shim = (PORT_DIR / "shims" / "libbluetooth_shim.c").read_text(encoding="utf-8")
    for sym in (
        "GW_DCC_EVENTS_SOCK_NAME",
        '"gw_oww251_dcc_events"',
        "notify_dcc_ancs_state",
        "oaf_profile_matches",
        "g_aa15_health_session_id",
        "g_aa15_sports_session_id",
        "g_aa15_ancs_conn_id",
        '"wear:health"',
        '"wear:sports"',
    ):
        assert sym in bt_shim, f"Missing {sym} in libbluetooth_shim.c"

    se_py = SELINUX_SCRIPT.read_text(encoding="utf-8")
    assert "(allow bluetooth gw_oww251_bridge (unix_dgram_socket (sendto)))" in se_py
    assert "(allow gw_oww251_bridge bluetooth (unix_dgram_socket (sendto)))" in se_py
    assert "/system/bin/gw_seed_reserve\\\\.sh" in se_py

    # 5. Dual-base incremental patcher (v0.2.4 & v0.2.24 -> v0.2.25)
    apply_v225 = (PORT_DIR / "apply_patch_v0225.sh").read_text(encoding="utf-8")
    assert "system_v024_to_v0225.bdp" in apply_v225
    assert "system_v0224_to_v0225.bdp" in apply_v225
    assert "reboot_to_dsu.sh" in apply_v225
    assert "skip_oobe.sh" in apply_v225
    assert "oww251-stage2-v0.2.25" in apply_v225
    assert "71d604afba6e2ea99d49cef35af13ec01175d20fe82ebc008db676ea5581925f" in apply_v225
    assert "e5dd2b8b90bbaf934f651a8595c2092717607ea753e4d4ba95cd3d682d34f8b3" in apply_v225
    assert "bdc2f0e1b8b28261fd3901a663d184837bbbe142b82334263573f3b5da2182ba" in apply_v225
    assert "SYSTEM_BYTES=1736544256" in apply_v225
    assert "adb shell" not in apply_v225
    assert apply_v225.index("\nCUR_SHA=") < apply_v225.index("\ngsi_tool wipe"), (
        "apply_patch_v0225.sh must validate CUR_SHA before calling gsi_tool wipe!"
    )


def test_v0226_bezel_ota_mtmanager_autodiag():
    """v0.2.26 must enable Zinitix virtual bezel (bezel_enable,1), fix real build_24908.prop OTA props, stage official MT Manager + grab_hw_touch_logs.sh, auto-collect hardware/touch logs to /cache, and ship dual-base apply_patch_v0226.sh."""
    cfg = json.loads((PORT_DIR / "preadapt_config.json").read_text(encoding="utf-8"))
    sys_part = cfg["partitions"]["system"]

    # 1. Donor build_24908.prop OTA/identity props + v0.2.26 tag
    for prop_file in ("system/etc/prop.default", "system/build.prop"):
        sk = sys_part["prop_patches"][prop_file]["set_keys"]
        assert sk["ro.product.name"] == "OWW251"
        assert sk["ro.build.version.opporom"] == "V7.0"
        assert sk["ro.build.version.ota"] == "OWW251_11.A.125_1250_202504302330"
        assert sk["ro.build.display.id"] == "OWW251_11_A.125"
        assert sk["ro.build.display.full_id"] == "OWW251_11_A.125_250430"
        assert sk["ro.vendor.build.policy"] == "24908,3,7.0;24912,3,7.0"
        assert sk["ro.gw_port.patch"] == "v0.2.26"
    assert sys_part["prop_patches"]["system/etc/prop.default"]["set_keys"]["ro.debuggable"] == "0"

    # 2. MT Manager APK + grab_hw_touch_logs.sh staging (zero binaries in git)
    added_dirs = {d["path"] for d in sys_part["add_dirs"]}
    assert "system/etc/tools" in added_dirs
    added_files = {f["path"]: f for f in sys_part["add_files"]}
    assert added_files["system/etc/tools/MTManager.apk"]["source"] == "@BUILD_BRIDGES_DIR@/tools/MTManager.apk"
    assert added_files["system/bin/grab_hw_touch_logs.sh"]["source"] == "scripts/grab_hw_touch_logs.sh"
    assert added_files["system/bin/grab_hw_touch_logs.sh"]["selinux"] == "u:object_r:gw_oww251_bridge_exec:s0"

    bundle_sh = (PORT_DIR / "build_dsu_bundle.sh").read_text(encoding="utf-8")
    assert "VERSION=oww251-stage2-v0.2.26" in bundle_sh
    assert "44eb58584727b27161c502b9ced19166121877225ef3e8718904271ffa271058" in bundle_sh

    # 3. Boot diag script: bezel_enable,1 + MT Manager install + auto /cache collector
    diag_sh = (OVERLAY_DIR / "gw_oww251_diag.sh").read_text(encoding="utf-8")
    assert "ensure_virtual_bezel()" in diag_sh
    assert "bezel_enable,1" in diag_sh
    assert "ensure_mt_manager_and_script()" in diag_sh
    assert "bin.mt.plus" in diag_sh
    assert "/system/etc/tools/MTManager.apk" in diag_sh
    assert "start_auto_hw_touch_collector()" in diag_sh
    assert "grab_hw_touch_logs.sh --auto" in diag_sh

    grab_sh = (PORT_DIR / "scripts" / "grab_hw_touch_logs.sh").read_text(encoding="utf-8")
    assert "--auto" in grab_sh
    assert "/cache/oww251_hw_touch_logs.tar.gz" in grab_sh
    assert "bezel_enable,1" in grab_sh
    assert "getevent -lt" in grab_sh

    # 4. Dual-base incremental patcher (v0.2.4 & v0.2.25 -> v0.2.26)
    apply_v226 = (PORT_DIR / "apply_patch_v0226.sh").read_text(encoding="utf-8")
    assert "system_v024_to_v0226.bdp" in apply_v226
    assert "system_v0225_to_v0226.bdp" in apply_v226
    assert "oww251-stage2-v0.2.26" in apply_v226
    assert "73c98899043b389c866675769a98dbfeeae29780562db37c91bdb644b57b33c1" in apply_v226
    assert "SYSTEM_BYTES=1777074176" in apply_v226
    assert "adb shell" not in apply_v226
    assert apply_v226.index("\nCUR_SHA=") < apply_v226.index("\ngsi_tool wipe"), (
        "apply_patch_v0226.sh must validate CUR_SHA before calling gsi_tool wipe!"
    )


def test_a319_v030_config_and_bundle():
    """A.319 (ColorOS 17.0.0 Watch 8.0) v0.3.0 must use real A.319 build_24908.prop identity/OTA props, keep all v0.2.25/v0.2.26 fixes, and leave A.125 untouched."""
    cfg_path = PORT_DIR / "preadapt_config_a319.json"
    cfg_txt = cfg_path.read_text(encoding="utf-8")
    assert "A.125" not in cfg_txt and "a.125" not in cfg_txt
    cfg = json.loads(cfg_txt)
    assert "OWW251_11_A.319" in cfg["donor"]["build_id"]

    sys_part = cfg["partitions"]["system"]
    sext_part = cfg["partitions"]["system_ext"]
    prod_part = cfg["partitions"]["product"]

    # Real A.319 build_24908.prop identity/OTA props + retained safety/v0.2.26 props
    for prop_file in ("system/etc/prop.default", "system/build.prop"):
        sk = sys_part["prop_patches"][prop_file]["set_keys"]
        assert sk["ro.product.name"] == "OWW251"
        assert sk["ro.build.version.opporom"] == "V17.0.0"
        assert sk["ro.build.version.ota"] == "OWW251_11.A.319_3190_202610212308"
        assert sk["ro.build.display.id"] == "OWW251_11_A.319"
        assert sk["ro.build.display.full_id"] == "OWW251_11_A.319_261021"
        assert sk["sys.build.display.id"] == "OWW251_11_A.319"
        assert sk["ro.vendor.build.policy"] == "24908,10,17.0.0;24912,10,17.0.0"
        assert sk["ro.build.fingerprint"] == "OPPO/OWW251/OWW251:11/RKQ1.220916.001.11_A.319.261021233712/01:user/release-keys"
        assert sk["ro.oppo.salemode.state"] == "3"
        assert sk["bluetooth.gatt.over_bredr.enabled"] == "true"
        assert sk["ro.adb.secure"] == "0"
        assert sk["service.adb.tcp.port"] == "5555"
        assert sk["sys.use_memfd"] == "true"
        assert sk["persist.bluetooth.a2dp_offload.disabled"] == "true"
        assert sk["persist.debug.wfd.enable"] == "0"
        assert sk["persist.sys.oaf.support"] == "true"
        assert sk["ro.gw_port.donor"] == "oppo-watch-x2-cn-oww251-11-a.319"
        assert sk["ro.gw_port.version"] == "oww251-a319-stage2-v0.3.0"
        assert sk["ro.gw_port.patch"] == "v0.3.0"

    assert sys_part["prop_patches"]["system/etc/prop.default"]["set_keys"]["ro.debuggable"] == "0"
    assert sext_part["prop_patches"]["build.prop"]["set_keys"]["ro.gw_port.version"] == "oww251-a319-stage2-v0.3.0"
    assert prod_part["prop_patches"]["build.prop"]["set_keys"]["ro.gw_port.version"] == "oww251-a319-stage2-v0.3.0"

    # Retain all v0.2.25 + v0.2.26 files/dirs
    added_dirs = {d["path"] for d in sys_part["add_dirs"]}
    for req_dir in ("second_stage_resources", "system/etc/bakasu", "system/etc/tools"):
        assert req_dir in added_dirs
    added_files = {f["path"]: f for f in sys_part["add_files"]}
    assert added_files["system/etc/init/gw_oww251_port.rc"]["source"] == "overlay_files/gw_oww251_port_a319.rc"
    for req_file in (
        "system/usr/keylayout/s2mpw05-power-keys.kl",
        "system/usr/keylayout/gpio_keys.kl",
        "system/usr/idc/detent_bezel.idc",
        "system/bin/gw_seed_reserve.sh",
        "system/etc/bakasu/BakaSU-Wear.apk",
        "system/etc/bakasu/ksud",
        "system/etc/tools/MTManager.apk",
        "system/bin/grab_hw_touch_logs.sh",
        "system/lib/libstagefright.so",
        "system/lib/libion.so",
        "system/lib/libbluetooth.so",
        "system/lib/libbluetoot0.so",
        "system/lib/libbacktrac0.so",
        "system/bin/init",
    ):
        assert req_file in added_files, f"Missing {req_file} in preadapt_config_a319.json"

    # A.319 init RC sets sys.build.display.id OWW251_11_A.319 in both post-fs-data and boot
    rc_a319 = (OVERLAY_DIR / "gw_oww251_port_a319.rc").read_text(encoding="utf-8")
    assert "OWW251_11_A.125" not in rc_a319
    assert rc_a319.count("setprop sys.build.display.id OWW251_11_A.319") == 2
    assert "exec u:r:gw_oww251_bridge:s0 root root -- /system/bin/gw_seed_reserve.sh" in rc_a319

    # Bundle builder invariants
    bundle_a319 = (PORT_DIR / "build_dsu_bundle_a319.sh").read_text(encoding="utf-8")
    assert "preadapt_config_a319.json" in bundle_a319
    assert "gw_oww251_port_a319.rc" in bundle_a319
    assert "DONOR=oppo-watch-x2-cn-oww251-11-a.319" in bundle_a319
    assert "VERSION=oww251-a319-stage2-v0.3.0" in bundle_a319
    assert "898cb340d3ed54637f7c49a79bca2e1d902a46229fd4cc6e2b874576674c6ff7" in bundle_a319
    assert "0e1916d83d6aca3f464888ac035e765fdbe3d07eb26469d6b1b96f5fcba98a77" in bundle_a319
    assert "44eb58584727b27161c502b9ced19166121877225ef3e8718904271ffa271058" in bundle_a319
    assert (PORT_DIR / "install.sh").is_file()
    assert "/sdcard/oww251_a319_stage2_v0.3.0" in (PORT_DIR / "install.sh").read_text(encoding="utf-8")
