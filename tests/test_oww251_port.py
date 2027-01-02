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
    ("android.hardware.graphics.composer", "2.3", "IComposer"),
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
    ("vendor.oppo.hardware.lmvibrator", "1.0", "ILinearMotorVibrator"),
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
    assert "device.res = 4.774" in bezel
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

    # P1-6: WPC wireless charger detection eliminates off-puck wpc/online=1 false positives
    health_src = (BRIDGES_DIR / "health_bridge" / "health21_bridge_service.cpp").read_text(encoding="utf-8")
    assert "(wireless_online != 0) || (wc_status != 0) || (wpc_online != 0 && chargingOrFull)" in health_src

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
    assert "get_watch_market_name" in bt_shim
    assert '"OPPO Watch X2"' in bt_shim
    assert '"%s %02X%02X"' in bt_shim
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
    assert "TRC_SMP=" in bt_conf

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
    """Guard v0.2.12 fixes: BLE Public BD_ADDR advertising patch for QR scan, BES2700 0000bb15 shadow GATT service bridge, and dual-base apply_patch_v0212.sh."""
    cfg = json.loads((PORT_DIR / "preadapt_config.json").read_text(encoding="utf-8"))
    sys_part = cfg["partitions"]["system"]
    assert "system/app/NfcNci" in sys_part["delete_paths"]
    for prop_file in ("system/etc/prop.default", "system/build.prop"):
        sk = sys_part["prop_patches"][prop_file]["set_keys"]
        assert sk["ro.gw_port.patch"].startswith("v0.2.")
    assert sys_part["prop_patches"]["system/etc/prop.default"]["set_keys"]["ro.debuggable"] == "0"
    assert sys_part["prop_patches"]["system/build.prop"]["set_keys"]["ro.product.system.device"] == "projectx2ul"

    bt_conf = (OVERLAY_DIR / "bt_stack.conf").read_text(encoding="utf-8")
    assert "TraceConf=true" in bt_conf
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
    assert "TRC_BTM=" in bt_conf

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
    assert "free_kb / 100 * 60 + free_kb % 100 * 60 / 100" in diag_sh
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
    assert "Swallowed %s HeyAccessory serverDisconnect during 0000bb15->0000aa15 handoff" in bt_shim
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
        "encodeAncsStatusProto",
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


def test_a319_v031_config_and_bundle():
    """A.319 (ColorOS 17.0.0 Watch 8.0) v0.3.1 must use real A.319 build_24908.prop identity/OTA props, keep all v0.2.25/v0.2.26 + v0.3.1 sensor fixes, and leave A.125 untouched."""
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
        assert sk["ro.gw_port.version"] == "oww251-a319-stage2-v0.3.1"
        assert sk["ro.gw_port.patch"] == "v0.4.2"

    assert sys_part["prop_patches"]["system/etc/prop.default"]["set_keys"]["ro.debuggable"] == "0"
    assert sext_part["prop_patches"]["build.prop"]["set_keys"]["ro.gw_port.version"] == "oww251-a319-stage2-v0.3.1"
    assert prod_part["prop_patches"]["build.prop"]["set_keys"]["ro.gw_port.version"] == "oww251-a319-stage2-v0.3.1"

    # Retain all v0.2.25..v0.4.2 files/dirs
    added_dirs = {d["path"] for d in sys_part["add_dirs"]}
    for req_dir in ("second_stage_resources", "system/etc/bakasu", "system/etc/tools"):
        assert req_dir in added_dirs
    added_files = {f["path"]: f for f in sys_part["add_files"]}
    assert added_files["system/etc/init/gw_oww251_port.rc"]["source"] == "overlay_files/gw_oww251_port_a319.rc"
    for req_file in (
        "system/usr/keylayout/s2mpw05-power-keys.kl",
        "system/usr/keylayout/gpio_keys.kl",
        "system/usr/idc/detent_bezel.idc",
        "system/usr/idc/gw_bezel_touch.idc",
        "system/usr/idc/gw_bezel_rotary.idc",
        "system/bin/gw_bezel_daemon",
        "system/etc/permissions/android.hardware.wifi.direct.xml",
        "system/etc/permissions/android.hardware.nfc.xml",
        "system/lib/libnfc_nci_jni.so",
        "system/apex/com.android.media.swcodec/lib/libcodec2_soft_avcdec.so",
        "system/bin/gw_seed_reserve.sh",
        "system/etc/bakasu/BakaSU-Wear.apk",
        "system/etc/bakasu/ksud",
        "system/etc/tools/MTManager.apk",
        "system/etc/tools/WatchBackKey.apk",
        "system/etc/tools/WatchBezelTune.apk",
        "system/etc/tools/WatchLogRecorder.apk",
        "system/etc/tools/WatchEngMenu.apk",
        "system/bin/grab_hw_touch_logs.sh",
        "system/lib/libstagefright.so",
        "system/lib/libsensorservice.so",
        "system/lib/libion.so",
        "system/lib/libbluetooth.so",
        "system/lib/libbluetoot0.so",
        "system/lib/libbacktrac0.so",
        "system/bin/init",
        "system/reserve/HeyEcg/lib/arm/libecglib.so",
        "system/reserve/HeyHealthAssessment/lib/arm/libopluslog.so",
    ):
        assert req_file in added_files, f"Missing {req_file} in preadapt_config_a319.json"

    # A.319 init RC sets sys.build.display.id OWW251_11_A.319 in both post-fs-data and boot
    rc_a319 = (OVERLAY_DIR / "gw_oww251_port_a319.rc").read_text(encoding="utf-8")
    assert "OWW251_11_A.125" not in rc_a319
    assert rc_a319.count("setprop sys.build.display.id OWW251_11_A.319") == 2
    assert "exec u:r:gw_oww251_bridge:s0 root root -- /system/bin/gw_seed_reserve.sh" in rc_a319
    assert "service gw_bezel_daemon /system/bin/gw_bezel_daemon" in rc_a319

    # Bundle builder invariants
    bundle_a319 = (PORT_DIR / "build_dsu_bundle_a319.sh").read_text(encoding="utf-8")
    assert "preadapt_config_a319.json" in bundle_a319
    assert "gw_oww251_port_a319.rc" in bundle_a319
    assert "DONOR=oppo-watch-x2-cn-oww251-11-a.319" in bundle_a319
    assert "VERSION=oww251-a319-stage2-v0.4.2" in bundle_a319
    assert "V042_VERIFIED" in bundle_a319
    assert "--watch-back-apk" in bundle_a319
    assert "--watch-bezel-apk" in bundle_a319
    assert "--watch-logrec-apk" in bundle_a319
    assert "WatchBackKey.apk" in bundle_a319
    assert "WatchBezelTune.apk" in bundle_a319
    assert "WatchLogRecorder.apk" in bundle_a319
    assert "898cb340d3ed54637f7c49a79bca2e1d902a46229fd4cc6e2b874576674c6ff7" in bundle_a319
    assert "0e1916d83d6aca3f464888ac035e765fdbe3d07eb26469d6b1b96f5fcba98a77" in bundle_a319
    assert "44eb58584727b27161c502b9ced19166121877225ef3e8718904271ffa271058" in bundle_a319
    assert (PORT_DIR / "install.sh").is_file()
    install_txt = (PORT_DIR / "install.sh").read_text(encoding="utf-8")
    assert "/sdcard/oww251_a319_stage2_v0.4.2" in install_txt
    assert install_txt.index("oww251_a319_stage2_v0.4.2") < install_txt.index("oww251_a319_stage2_v0.4.1")
    assert install_txt.index("oww251_a319_stage2_v0.4.1") < install_txt.index("oww251_a319_stage2_v0.4.0")
    assert install_txt.index("oww251_a319_stage2_v0.4.0") < install_txt.index("oww251_a319_stage2_v0.3.9")
    assert install_txt.index("oww251_a319_stage2_v0.3.9") < install_txt.index("oww251_a319_stage2_v0.3.8")
    assert install_txt.index("oww251_a319_stage2_v0.3.8") < install_txt.index("oww251_a319_stage2_v0.3.7")
    assert install_txt.index("oww251_a319_stage2_v0.3.7") < install_txt.index("oww251_a319_stage2_v0.3.6")
    assert install_txt.index("oww251_a319_stage2_v0.3.6") < install_txt.index("oww251_a319_stage2_v0.3.5")
    assert install_txt.index("oww251_a319_stage2_v0.3.5") < install_txt.index("oww251_a319_stage2_v0.3.4")
    assert install_txt.index("oww251_a319_stage2_v0.3.4") < install_txt.index("oww251_a319_stage2_v0.3.3")
    assert install_txt.index("oww251_a319_stage2_v0.3.3") < install_txt.index("oww251_a319_stage2_v0.3.2")
    assert install_txt.index("oww251_a319_stage2_v0.3.2") < install_txt.index("oww251_a319_stage2_v0.3.1")

    # v0.3.2 + v0.3.3 + v0.3.4 + v0.3.5 A.319 fixes
    wifi_p2p_xml = (OVERLAY_DIR / "android.hardware.wifi.direct.xml").read_text(encoding="utf-8")
    assert 'name="android.hardware.wifi.direct"' in wifi_p2p_xml
    bt_shim = (PORT_DIR / "shims" / "libbluetooth_shim.c").read_text(encoding="utf-8")
    assert "maybe_inject_a319_dm_channel_prefix" in bt_shim
    assert "is_coloros17_multilink_dm" in bt_shim
    assert "PeerDeviceInfoHandler" in bt_shim
    assert "cmd != 7u && cmd != 8u && cmd != 35u && cmd != 166u" in bt_shim
    assert "BLE_ADV_VTABLE_SLOT_UNREGISTER      7u" in bt_shim
    assert "BLE_ADV_VTABLE_SLOT_START_SET       9u" in bt_shim
    assert "sizeof(gw_ble_adv_params_t) == 20" in bt_shim
    assert "sizeof(gw_ble_periodic_params_t) == 8" in bt_shim
    assert "build_a319_bb15_adv_data" in bt_shim
    assert "build_a319_bb15_scan_resp" in bt_shim
    assert "schedule_a319_bb15_adv_start" in bt_shim
    assert "a319_bb15_adv_unregister_now" in bt_shim
    assert "GW_OAF_BRIDGE_CHAN_OOBE" in bt_shim
    assert "g_aa15_ancs_ble_bda" in bt_shim
    assert "aa15_live_conn_get_bda_locked" in bt_shim

    composer_cpp = (BRIDGES_DIR / "composer_drm_bridge" / "composer_drm_bridge.cpp").read_text(encoding="utf-8")
    for sym in (
        "setPowerOff()",
        "setPowerOn(",
        "isDisplayOff()",
        "setBlPower(",
        "DRM_MODE_ATOMIC_ALLOW_MODESET",
        "mPropCrtcActive",
        "mDisplayOff",
    ):
        assert sym in composer_cpp, f"Missing {sym} in composer_drm_bridge.cpp"

    dcc_cpp = (BRIDGES_DIR / "dcc_stub" / "dccservice_stub.cpp").read_text(encoding="utf-8")
    assert "stripA319DmChannelPrefix" in dcc_cpp
    assert "case 1105:" in dcc_cpp
    assert "case 1118:" in dcc_cpp
    assert "*outCmd = 166u;" in dcc_cpp
    assert "encodeAncsStatusProto" in dcc_cpp
    assert "resolvePrimaryIosAddresses" in dcc_cpp
    assert "syncPrimaryIosAddressesFromSettings" in dcc_cpp
    assert "syncConnectionStateSettings" in dcc_cpp
    assert "link_service_device_connection_state" in dcc_cpp
    assert "ensurePostOobeUxUnlocked" in dcc_cpp
    assert "guide_notify_fw_current_step" in dcc_cpp
    assert "isGuideStepBlocking" in dcc_cpp
    assert "startOobeCompletionWatchdog" in dcc_cpp
    assert "kOobeFinishCapSyncProto" in dcc_cpp
    assert "setup_wizard_skip_state" in dcc_cpp
    for req_id in (1281, 1283, 1293, 1537, 1541, 1793, 1835, 2305, 2307, 2309, 2329, 2561, 2563, 2567, 15875, 29697, 29699):
        assert f"{{{req_id}, {req_id + 1}," in dcc_cpp

    diag_sh = (OVERLAY_DIR / "gw_oww251_diag.sh").read_text(encoding="utf-8")
    assert "ensure_watch_back_app()" in diag_sh
    assert "com.gwadvanced.watchback/com.gwadvanced.watchback.BackAccessibilityService" in diag_sh
    assert "screen_off_timeout 15000" in diag_sh

    wb_dir = PORT_DIR / "apps" / "watch_back_key"
    for rel in (
        "AndroidManifest.xml",
        "build_apk.sh",
        "res/values/strings.xml",
        "res/values/styles.xml",
        "res/xml/back_accessibility_config.xml",
        "src/com/gwadvanced/watchback/BackTriggerActivity.java",
        "src/com/gwadvanced/watchback/BackDispatcher.java",
        "src/com/gwadvanced/watchback/BackAccessibilityService.java",
    ):
        assert (wb_dir / rel).is_file(), f"Missing WatchBackKey source: {rel}"

    apply_v32 = (PORT_DIR / "apply_patch_a319_v032.sh").read_text(encoding="utf-8")
    assert "system_a319_v031_to_v032.bdp" in apply_v32
    assert "355a901ed8e59072df2420e398b0b2d837328e41b7f8d1de2cb98a22b24014b6" in apply_v32
    assert "adb shell" not in apply_v32
    assert apply_v32.index("\nCUR_SHA=") < apply_v32.index("\ngsi_tool wipe")

    apply_v33 = (PORT_DIR / "apply_patch_a319_v033.sh").read_text(encoding="utf-8")
    assert "system_a319_v031_to_v033.bdp" in apply_v33
    assert "system_a319_v032_to_v033.bdp" in apply_v33
    assert "18a728afcae1bc8b145c59cd0cc8f6efa944ed947fb3e73efcf8a50d75e026c0" in apply_v33
    assert "SYSTEM_BYTES=1696124928" in apply_v33
    assert "adb shell" not in apply_v33
    assert apply_v33.index("\nCUR_SHA=") < apply_v33.index("\ngsi_tool wipe")

    apply_v34 = (PORT_DIR / "apply_patch_a319_v034.sh").read_text(encoding="utf-8")
    assert "system_a319_v031_to_v034.bdp" in apply_v34
    assert "system_a319_v032_to_v034.bdp" in apply_v34
    assert "system_a319_v033_to_v034.bdp" in apply_v34
    assert "fcfbd79c57ad3af4ba90ff1ffaf51639398aaef36a51bb2538349806003f32d4" in apply_v34
    assert "SYSTEM_BYTES=1696145408" in apply_v34
    assert "adb shell" not in apply_v34
    assert apply_v34.index("\nCUR_SHA=") < apply_v34.index("\ngsi_tool wipe")

    apply_v35 = (PORT_DIR / "apply_patch_a319_v035.sh").read_text(encoding="utf-8")
    assert "system_a319_v031_to_v035.bdp" in apply_v35
    assert "system_a319_v032_to_v035.bdp" in apply_v35
    assert "system_a319_v033_to_v035.bdp" in apply_v35
    assert "system_a319_v034_to_v035.bdp" in apply_v35
    assert "7625e4ce1a2eeeba4ca8f549c71e6d843d312d729e81a7703c51a869111f5322" in apply_v35
    assert "SYSTEM_BYTES=1696178176" in apply_v35
    assert "adb shell" not in apply_v35
    assert apply_v35.index("\nCUR_SHA=") < apply_v35.index("\ngsi_tool wipe")


def test_v031_sensorhub_bridge_and_fusionlight_patch(tmp_path):
    """v0.3.1 must patch libsensorservice.so FusionLight div-by-zero safely, bridge CHUB hardware sensors into dccservice_stub MCU Protobufs, and allow SELinux sensorservice/power access."""
    # 1. Both A.319 and A.125 configs stage patched system/lib/libsensorservice.so
    for cfg_name in ("preadapt_config_a319.json", "preadapt_config.json"):
        cfg = json.loads((PORT_DIR / cfg_name).read_text(encoding="utf-8"))
        add_files = {f["path"]: f for f in cfg["partitions"]["system"]["add_files"]}
        assert add_files["system/lib/libsensorservice.so"]["source"] == "@BUILD_BRIDGES_DIR@/lib/libsensorservice.so"
        assert add_files["system/lib/libsensorservice.so"]["selinux"] == "u:object_r:system_lib_file:s0"

    # 2. build_bridges.sh includes frameworks/native/include, links libsensor.so, and invokes patch_sensorservice_fusionlight.py
    bridges_sh = (PORT_DIR / "build_bridges.sh").read_text(encoding="utf-8")
    assert '-I"$AOSP_SRC/frameworks/native/include"' in bridges_sh
    assert "libsensor.so" in bridges_sh
    assert "-lsensor" in bridges_sh
    assert "patch_sensorservice_fusionlight.py" in bridges_sh

    # 3. Exercise patch_sensorservice_fusionlight.py (patch, idempotent re-run, missing/duplicate error)
    import subprocess
    import sys

    sys.path.insert(0, str(PORT_DIR / "shims"))
    try:
        import patch_sensorservice_fusionlight as psf

        buf = bytearray(b"\x7fELF" + b"\x00" * 64 + psf.ORIG_SEQ + b"\x00" * 64)
        expected_off = 68 + psf.BRANCH_OFFSET_IN_SEQ
        patched, off, already = psf.patch_bytes(bytes(buf))
        assert off == expected_off
        assert already is False
        assert patched[68 : 68 + len(psf.REPL_SEQ)] == psf.REPL_SEQ
        assert psf.ORIG_SEQ not in patched

        # Idempotent re-run on already-patched buffer
        patched2, off2, already2 = psf.patch_bytes(patched)
        assert off2 == expected_off
        assert already2 is True
        assert patched2 == patched

        # Error on missing pattern
        try:
            psf.patch_bytes(b"\x7fELF" + b"\x00" * 128)
            raise AssertionError("Expected RuntimeError when FusionLight pattern is missing")
        except RuntimeError:
            pass

        # Error on duplicate pattern
        try:
            psf.patch_bytes(b"\x7fELF" + psf.ORIG_SEQ + b"\x00" * 16 + psf.ORIG_SEQ)
            raise AssertionError("Expected RuntimeError when FusionLight pattern appears twice")
        except RuntimeError:
            pass

        # CLI round trip
        src = tmp_path / "libsensorservice_orig.so"
        dst = tmp_path / "libsensorservice.so"
        src.write_bytes(bytes(buf))
        r = subprocess.run(
            [sys.executable, str(PORT_DIR / "shims" / "patch_sensorservice_fusionlight.py"), str(src), str(dst)],
            check=True,
            capture_output=True,
            text=True,
        )
        assert "2cd1 -> 2ce0" in r.stdout
        assert dst.read_bytes() == patched
    finally:
        sys.path.pop(0)

    # 4. dccservice_stub.cpp implements SensorHubBridge (libsensor.so SensorManager + eventfd/poll + sendAck + MCU Protobufs)
    dcc_cpp = (BRIDGES_DIR / "dcc_stub" / "dccservice_stub.cpp").read_text(encoding="utf-8")
    for sym in (
        "SensorManager::getInstanceForPackage",
        "createEventQueue",
        "sendAck",
        "eventfd(",
        "startSensorHubBridge",
        "sensorHubWorkerLoop",
        "handleSensorHubRequest",
        "onHardwareSensorSample",
        "wakeDisplayIfSleeping",
        "encodeHeartRateRealtimeProto",
        "encodeHrStatsProto",
        "encodeDailyUiStatsProto",
        "encodeAltitudePressureProto",
        "encodeTemperatureStatsProto",
        "encodeCombinedStatsProto",
        "kMcuMsgOwStatusReq",
        "kMcuMsgLiftWristSwitchReq",
        "kMcuMsgHrSwitchReq",
        "kMcuMsgHrStatsReq",
        "kMcuMsgDailyStatsReq",
        "kMcuMsgAltitudeReq",
        "kMcuMsgTempStatsReq",
        "kMcuMsgCombinedStatsReq",
    ):
        assert sym in dcc_cpp, f"Missing {sym} in dccservice_stub.cpp"

    # 5. SELinux defense-in-depth allow rules for sensorservice_service, power_service, and system_server FD use
    se_py = SELINUX_SCRIPT.read_text(encoding="utf-8")
    assert "(allow gw_oww251_bridge sensorservice_service (service_manager (find)))" in se_py
    assert "(allow gw_oww251_bridge power_service (service_manager (find)))" in se_py
    assert "(allow gw_oww251_bridge system_server (fd (use)))" in se_py
    assert "(allow system_server gw_oww251_bridge (fd (use)))" in se_py


def test_a319_v036_brightness_bezel_sleep_powersaver() -> None:
    """Verify v0.3.6 fixes: composer@2.3 brightness, LIGHT auto-lux sentinel, Sleep/DND MCU echo, powersaver guard, and global right-arc bezel daemon + WatchBezelTune app."""
    # 1. Composer@2.3 native setDisplayBrightness + VINTF + SELinux sysfs_lcd_writable
    comp_cpp = (BRIDGES_DIR / "composer_drm_bridge" / "composer_drm_bridge.cpp").read_text(encoding="utf-8")
    for sym in (
        "getDisplayBrightnessSupport",
        "getDisplayCapabilities",
        "DisplayCapability::BRIGHTNESS",
        "setDisplayBrightness",
        "setDisplayBrightnessFloat",
    ):
        assert sym in comp_cpp, f"Missing {sym} in composer_drm_bridge.cpp"

    # 2. Sensors@2.1 LIGHT event valid-light sentinel (values[5]=-1.0f, values[9]=0.0f)
    sens_cpp = (BRIDGES_DIR / "sensors_bridge" / "sensors21_bridge_service.cpp").read_text(encoding="utf-8")
    assert "dst->u.data[5] = -1.0f" in sens_cpp
    assert "dst->u.data[9] = 0.0f" in sens_cpp

    # 3. DCC stub Sleep Mode (3329 id=5 -> 3383) & DND (3329 id=23 -> 3407)
    dcc_cpp = (BRIDGES_DIR / "dcc_stub" / "dccservice_stub.cpp").read_text(encoding="utf-8")
    for sym in ("3329", "3383", "3407", "mSleepSyncCnt"):
        assert sym in dcc_cpp, f"Missing {sym} in dccservice_stub.cpp"

    # 4. Powersaver RTOS freeze guard + WatchBezelTune auto-installer in gw_oww251_diag.sh
    diag_sh = (OVERLAY_DIR / "gw_oww251_diag.sh").read_text(encoding="utf-8")
    assert "disable_rtos_powersaver" in diag_sh
    assert "EnterPowerSaverModeService" in diag_sh
    assert "ensure_watch_bezel_app" in diag_sh
    assert "WatchBezelTune.apk" in diag_sh
    assert "com.gwadvanced.bezeltune" in diag_sh

    # 5. Virtual bezel enhancer daemon + uinput .idc + standalone WatchBezelTune source
    bezel_cpp = (BRIDGES_DIR / "bezel_daemon" / "gw_bezel_daemon.cpp").read_text(encoding="utf-8")
    for sym in ("EVIOCGRAB", "detent_bezel", "gw_bezel_touch", "gw_bezel_rotary", "isAngleInArc", "47321"):
        assert sym in bezel_cpp, f"Missing {sym} in gw_bezel_daemon.cpp"
    assert (OVERLAY_DIR / "gw_bezel_touch.idc").is_file()
    assert (OVERLAY_DIR / "gw_bezel_rotary.idc").is_file()
    assert (PORT_DIR / "apps" / "watch_bezel_tune" / "AndroidManifest.xml").is_file()
    assert (PORT_DIR / "apps" / "watch_bezel_tune" / "build_apk.sh").is_file()
    bezel_java = (PORT_DIR / "apps" / "watch_bezel_tune" / "src" / "com" / "gwadvanced" / "bezeltune" / "MainActivity.java").read_text(encoding="utf-8")
    assert "47321" in bezel_java and "right_only" in bezel_java

    # 6. SELinux allow rules for backlight sysfs_lcd_writable and bezel daemon uinput/input/UDP/conf
    se_py = SELINUX_SCRIPT.read_text(encoding="utf-8")
    assert "sysfs_lcd_writable" in se_py
    assert "uhid_device" in se_py
    assert "/system/bin/gw_bezel_daemon" in se_py


def test_a319_v037_bt_bezel_health_zerowipe() -> None:
    """Verify v0.3.7 fixes: BT stability & Doze keepalive, root dcc_stub sync/home-key unlock, Samsung stock-tuned bezel v2, real SpO2/ECG/HRV/60s checkup bridge, and zero-wipe 6-base incremental patcher."""
    # 1. BT stability: quiet bt_stack.conf, SM-L705F BLE props, Doze keepalive whitelist, handoff grace & full-disc ANCS=0
    bt_conf = (OVERLAY_DIR / "bt_stack.conf").read_text(encoding="utf-8")
    assert "TRC_BTM=2" in bt_conf
    assert "LoggingVModule" not in bt_conf

    cfg = json.loads((PORT_DIR / "preadapt_config_a319.json").read_text(encoding="utf-8"))
    for prop_path in ("system/etc/prop.default", "system/build.prop"):
        sk = cfg["partitions"]["system"]["prop_patches"][prop_path]["set_keys"]
        assert sk["bluetooth.ble.random_address_rotation_interval_min"] == "55"
        assert sk["bluetooth.ble.random_address_rotation_interval_max"] == "60"
        assert sk["bluetooth.gatt.delay_close.enabled"] == "false"
        assert sk["bluetooth.gatt.load_bonded.enabled"] == "true"

    diag_sh = (OVERLAY_DIR / "gw_oww251_diag.sh").read_text(encoding="utf-8")
    assert "ensure_bt_doze_keepalive" in diag_sh
    assert "deviceidle whitelist" in diag_sh
    assert "com.heytap.accessory" in diag_sh
    assert "smart_mode_switch 0" in diag_sh
    assert re.search(r'want_ver="([3-9]|[1-9][0-9]+)"', diag_sh)

    bt_shim = (PORT_DIR / "shims" / "libbluetooth_shim.c").read_text(encoding="utf-8")
    for sym in (
        "g_aa15_handoff_grace_until_ms",
        "gw_monotonic_ms_now",
        "a319_adv_start_invoke",
    ):
        assert sym in bt_shim, f"Missing {sym} in libbluetooth_shim.c"

    # 2. Root oww_dcc_stub + low-power post-OOBE sync/home-key monitor
    rc_a319 = (OVERLAY_DIR / "gw_oww251_port_a319.rc").read_text(encoding="utf-8")
    dcc_idx = rc_a319.index("service oww_dcc_stub")
    dcc_block = rc_a319[dcc_idx : dcc_idx + 240]
    assert "user root" in dcc_block
    assert "group root system bluetooth input" in dcc_block

    dcc_cpp = (BRIDGES_DIR / "dcc_stub" / "dccservice_stub.cpp").read_text(encoding="utf-8")
    for sym in (
        "\"/system/bin/cmd\", \"settings\"",
        "hasSeenAncsEvent",
        "SemSensorClient",
        "vendor.samsung.semsensorservices.ISemSensorServices/default",
        "kMcuMsgSpo2MeasureReq",
        "kMcuMsgSpo2MeasureResp",
        "kMcuMsgHrvMeasureReq",
        "kMcuMsgHrvMeasureStartResp",
        "kMcuMsgHrvMeasureCloseReq",
        "kMcuMsgHrvMeasureStopResp",
        "kMcuMsgHrvMeasureDataResp",
        "kMcuMsgAssessmentPwvReq",
        "kMcuMsgEcgLeadOnResp",
        "parseSamsungSpo2ManualPacket",
        "parseSamsungHrvPacket",
        "parseSamsungStressPacket",
        "onEcgLeadEvent",
    ):
        assert sym in dcc_cpp, f"Missing {sym} in dccservice_stub.cpp"

    # 3. Virtual OPPO ECG (0x110b4 <- Samsung 128-byte ECG v1 pkt[58] lead_off) & SELinux hal_semsensor_service
    sens_cpp = (BRIDGES_DIR / "sensors_bridge" / "sensors21_bridge_service.cpp").read_text(encoding="utf-8")
    for sym in (
        "kSamsungEcgSensorType = 69669",
        "kOppoEcgSensorType = 69812",
        "kVirtualOppoEcgHandle",
        "makeVirtualOppoEcgSensorInfo",
        "translateSamsungEcgPacketToOppo",
        "decodeSamsungEcgPacketV1",
    ):
        assert sym in sens_cpp, f"Missing {sym} in sensors21_bridge_service.cpp"

    se_py = SELINUX_SCRIPT.read_text(encoding="utf-8")
    assert "(allow gw_oww251_bridge hal_semsensor_service (service_manager (find)))" in se_py

    # 4. Samsung stock-tuned Virtual Bezel v2 (ROTARY default, ABS_MISC recovery, velocity curve, infinite idle poll)
    rotary_idc = (OVERLAY_DIR / "gw_bezel_rotary.idc").read_text(encoding="utf-8")
    assert "device.res = 4.774" in rotary_idc
    bezel_cpp = (BRIDGES_DIR / "bezel_daemon" / "gw_bezel_daemon.cpp").read_text(encoding="utf-8")
    for sym in (
        "computeRotaryCounts",
        "computeVelocityScaleX100",
        "computeEffectiveDetents",
        "kPacerIntervalMs",
        "ver=2",
    ):
        assert sym in bezel_cpp, f"Missing {sym} in gw_bezel_daemon.cpp"
    bezel_manifest = (PORT_DIR / "apps" / "watch_bezel_tune" / "AndroidManifest.xml").read_text(encoding="utf-8")
    assert re.search(r'android:versionCode="([3-9]|[1-9][0-9]+)"', bezel_manifest)

    # 5. 6-base Zero-Wipe incremental patcher (preserves userdata_gsi via gsi_tool create-partition --partition-name system)
    apply_v37 = (PORT_DIR / "apply_patch_a319_v037.sh").read_text(encoding="utf-8")
    for base in ("v031", "v032", "v033", "v034", "v035", "v036"):
        assert f"system_a319_{base}_to_v037.bdp" in apply_v37
    assert "gsi_tool create-partition" in apply_v37
    assert "--partition-name system" in apply_v37
    assert "KEEP_USERDATA=1" in apply_v37
    assert "--wipe" in apply_v37
    assert "adb shell" not in apply_v37
    assert apply_v37.index("\nCUR_SHA=") < apply_v37.index("gsi_tool wipe"), (
        "apply_patch_a319_v037.sh must validate CUR_SHA before any gsi_tool wipe!"
    )


def test_a319_v040_crashes_power_vibrator_bt_engmenu() -> None:
    """Verify v0.4.0 session-log fixes: SELinux RenderThread/suspend/linearmotor, ECG 2-sample/raw-seq + PPG virtual sensors,
    DCC SemSensor arg order + HR state=3 + BmSwitch 28209 ACK + display-off guard, DRM DPMS/TSP sleep + light guard,
    power-saving opt-in boot logcat, ILinearMotorVibrator->CS40L26 + Samsung bezel haptics + lazy gw_bezel_touch,
    Android BLE 0xaa18 handoff, dynamic reserve JNI extraction, NFC pvdd/AOSP JNI hook, and WatchEngMenu app."""
    # 1. SELinux: permissioncontroller_app / radio / system_suspend permissive + dmabuf/linearmotor/plat_service_contexts
    se_py = SELINUX_SCRIPT.read_text(encoding="utf-8")
    for sym in (
        '"permissioncontroller_app"',
        '"radio"',
        '"system_suspend"',
        "dmabuf_system_heap_device",
        "default_android_hwservice",
        "--oww-plat-sc",
        "u:object_r:linearmotor_service:s0",
    ):
        assert sym in se_py, f"Missing {sym} in generate_202504_bridge.py"

    # 2. Sensors bridge: 2-sample ECG batch, raw u32 values[7] seq, and OPPO PPG raw virtual sensors
    sens_cpp = (BRIDGES_DIR / "sensors_bridge" / "sensors21_bridge_service.cpp").read_text(encoding="utf-8")
    for sym in (
        "writeRawU32AsFloat",
        "pos += 2u",
        "kOppoPpgRawG0SensorType",
        "kOppoPpgRawIr0SensorType",
        "kOppoPpgRawR0SensorType",
        "kVirtualOppoPpgG0Handle",
    ):
        assert sym in sens_cpp, f"Missing {sym} in sensors21_bridge_service.cpp"

    # 3. DCC stub: fixed SemSensor (clientId, semType) order, HR state=3 measuring, BmSwitch 28209 ACK, display-off stop
    dcc_cpp = (BRIDGES_DIR / "dcc_stub" / "dccservice_stub.cpp").read_text(encoding="utf-8")
    for sym in (
        "kMcuMsgBmScreenshotTransfer",
        "encodeBmScreenshotAckProto",
        "isDisplayOffGuardActive",
    ):
        assert sym in dcc_cpp, f"Missing {sym} in dccservice_stub.cpp"
    # Verify clientId is written BEFORE semType in SemSensorClient::enable and disable
    en_idx = dcc_cpp.index("bool enable(int32_t semType")
    en_blk = dcc_cpp[en_idx : en_idx + 900]
    assert en_blk.index("writeInt32(in, clientId)") < en_blk.index("writeInt32(in, semType)")
    dis_idx = dcc_cpp.index("bool disable(int32_t semType")
    dis_blk = dcc_cpp[dis_idx : dis_idx + 700]
    assert dis_blk.index("writeInt32(in, clientId)") < dis_blk.index("writeInt32(in, semType)")

    # 4. Display OFF deep-sleep & charging optimization: backlight=0 BEFORE atomic commit, DRM DPMS OFF/ON, Samsung IPower hints, light guard
    comp_cpp = (BRIDGES_DIR / "composer_drm_bridge" / "composer_drm_bridge.cpp").read_text(encoding="utf-8")
    for sym in (
        "mPropConnDpms",
        "DRM_MODE_DPMS_OFF",
        "DRM_MODE_DPMS_ON",
        "notifySamsungPowerHalInteractiveLocked",
    ):
        assert sym in comp_cpp, f"Missing {sym} in composer_drm_bridge.cpp"
    off_idx = comp_cpp.index("bool setPowerOff()")
    on_idx = comp_cpp.index("bool setPowerOn(")
    off_blk = comp_cpp[off_idx:on_idx]
    assert off_blk.index("setBacklight(0);") < off_blk.index("drmModeAtomicCommit("), (
        "setBacklight(0) MUST happen BEFORE drmModeAtomicCommit(ACTIVE=0) to avoid waking 138d0000.drmdsim!"
    )
    assert off_blk.rindex("setBacklight(0);") < off_blk.index("drmModeAtomicCommit("), (
        "Must NOT call setBacklight(0) after drmModeAtomicCommit(ACTIVE=0)!"
    )

    light_cpp = (BRIDGES_DIR / "light_bridge" / "light20_bridge_service.cpp").read_text(encoding="utf-8")
    assert "if (type == Type::BACKLIGHT && isDisplayOffGuardActive())" in light_cpp
    assert "LinearMotorVibratorBridge" in light_cpp
    assert "kTxSehPerform" in light_cpp
    assert (BRIDGES_DIR / "light_bridge" / "hidl" / "vendor" / "oppo" / "hardware" / "lmvibrator" / "1.0" / "ILinearMotorVibrator.hal").is_file()

    # 5. Power-saving diag script + opt-in boot logcat + WatchEngMenu auto-install + WatchBezelTune v4
    diag_sh = (OVERLAY_DIR / "gw_oww251_diag.sh").read_text(encoding="utf-8")
    for sym in (
        "/cache/.gw_want_boot_logcat",
        "setprop persist.sys.oaflog.enable false",
        "sleep 600",
        "ensure_watch_eng_menu_app",
        "WatchEngMenu.apk",
        'want_ver="5"',
        "haptic_feedback_enabled 1",
    ):
        assert sym in diag_sh, f"Missing {sym} in gw_oww251_diag.sh"

    # 6. Lazy gw_bezel_touch + Samsung CS40L26 bezel haptics + WatchBezelTune v5 UI
    bezel_cpp = (BRIDGES_DIR / "bezel_daemon" / "gw_bezel_daemon.cpp").read_text(encoding="utf-8")
    for sym in (
        "BezelHapticClient",
        "computeBezelHapticIntensity",
        "syncLazyTouchDevice",
        "haptic_strength",
    ):
        assert sym in bezel_cpp, f"Missing {sym} in gw_bezel_daemon.cpp"
    bezel_java = (PORT_DIR / "apps" / "watch_bezel_tune" / "src" / "com" / "gwadvanced" / "bezeltune" / "MainActivity.java").read_text(encoding="utf-8")
    assert "haptic_strength" in bezel_java and "hapticSwitch" in bezel_java
    bezel_manifest = (PORT_DIR / "apps" / "watch_bezel_tune" / "AndroidManifest.xml").read_text(encoding="utf-8")
    assert 'android:versionCode="5"' in bezel_manifest

    # 7. Android BLE 0xaa18 descriptor handoff in libbluetooth_shim.c + NFC pvdd + dynamic reserve JNI
    bt_shim = (PORT_DIR / "shims" / "libbluetooth_shim.c").read_text(encoding="utf-8")
    assert "attr_handle == (int)g_aa15_handles[3]" in bt_shim
    nfc_cpp = (BRIDGES_DIR / "nfc_bridge" / "nfc12_bridge_service.cpp").read_text(encoding="utf-8")
    assert "ensureNfcPvddReady" in nfc_cpp and "/sys/class/nfc_sec/pvdd" in nfc_cpp
    bundle_a319 = (PORT_DIR / "build_dsu_bundle_a319.sh").read_text(encoding="utf-8")
    for sym in ("--aosp-nfc-jni", "--oww-plat-sc", "WatchEngMenu.apk", '"reserve_libs", "manifest.txt"'):
        assert sym in bundle_a319, f"Missing {sym} in build_dsu_bundle_a319.sh"

    # 8. Standalone pure-source WatchEngMenu ("工程菜单") Wear app
    eng_dir = PORT_DIR / "apps" / "watch_eng_menu"
    assert (eng_dir / "AndroidManifest.xml").is_file()
    assert (eng_dir / "build_apk.sh").is_file()
    assert (eng_dir / "src" / "com" / "gwadvanced" / "engmenu" / "MainActivity.java").is_file()
    assert (eng_dir / "src" / "com" / "gwadvanced" / "engmenu" / "HwDiagActivity.java").is_file()
    assert (eng_dir / "src" / "com" / "gwadvanced" / "engmenu" / "ActivityScannerActivity.java").is_file()
    cfg_a319 = json.loads((PORT_DIR / "preadapt_config_a319.json").read_text(encoding="utf-8"))
    a319_paths = {f["path"] for f in cfg_a319["partitions"]["system"]["add_files"]}
    assert "system/etc/tools/WatchEngMenu.apk" in a319_paths


def test_a319_v041_all_8_fixes_and_safety_invariants() -> None:
    """Verify all 8 v0.4.1 fixes: HR warm-up, SpO2 28B NormalEvent, Samsung 128B ECG v1, out-of-box NFC, ZTM730 touch fix, Watchface DOZE+idle screen-off, Classic BT RFCOMM OAF HeyTap sync, and safe power/charging optimization."""
    # 1. Heart Rate cold-start warm-up + SpO2 28B NormalEvent + event-driven ECG + Watchface idle monitor + HeyTap 1095/7941 sync
    dcc_cpp = (BRIDGES_DIR / "dcc_stub" / "dccservice_stub.cpp").read_text(encoding="utf-8")
    for sym in (
        "kHrOpticalWarmupMs",
        "kHrFreshOffbodyGraceMs",
        "mReprimeOffbodyPending",
        "kDccEventTypeEcgLead",
        "onEcgLeadEvent",
        "startWatchfaceIdleMonitor",
        "isWatchfaceHoldingScreenIdle",
        "inotify_init1",
        "kOafDmBridgeMaxPayload = 16364",
        "1095",
        "7941",
    ):
        assert sym in dcc_cpp, f"Missing {sym} in dccservice_stub.cpp"
    assert "/sys/class/sensors/ecg_sensor/leadoff" not in dcc_cpp, (
        "dccservice_stub.cpp must NOT poll /sys/class/sensors/ecg_sensor/leadoff (triggers CHUB factory reset)"
    )

    # 2. Samsung 128-byte ECG v1 decoder + rising-edge handshake + no leadoff sysfs read
    sens_cpp = (BRIDGES_DIR / "sensors_bridge" / "sensors21_bridge_service.cpp").read_text(encoding="utf-8")
    for sym in (
        "SamsungEcgStreamState",
        "decodeSamsungEcgPacketV1",
        "leadOnEstablished",
        "notifyDccEcgLeadState",
        "0.000266142",
        "0.21457672119",
        "kOppoEcgCountsPerMv",
    ):
        assert sym in sens_cpp, f"Missing {sym} in sensors21_bridge_service.cpp"
    assert 'open("/sys/class/sensors/ecg_sensor/leadoff"' not in sens_cpp
    assert 'ifstream("/sys/class/sensors/ecg_sensor/leadoff"' not in sens_cpp

    # 3. Out-of-the-box NFC (source-built libnfc_nci_jni.so + android.hardware.nfc.xml + NfcNci retained + oneshot HAL retry)
    cfg_a319 = json.loads((PORT_DIR / "preadapt_config_a319.json").read_text(encoding="utf-8"))
    sys_part = cfg_a319["partitions"]["system"]
    assert "system/app/NfcNci" not in sys_part["delete_paths"], (
        "NfcNci must be retained in v0.4.1 now that clean source-built libnfc_nci_jni.so replaces BES eRPC JNI"
    )
    added_sys = {f["path"]: f for f in sys_part["add_files"]}
    assert "system/lib/libnfc_nci_jni.so" in added_sys
    assert "system/etc/permissions/android.hardware.nfc.xml" in added_sys
    nfc_xml = (OVERLAY_DIR / "android.hardware.nfc.xml").read_text(encoding="utf-8")
    for feat in (
        "android.hardware.nfc",
        "android.hardware.nfc.any",
        "android.hardware.nfc.hce",
        "android.hardware.nfc.hcef",
        "android.hardware.nfc.ese",
    ):
        assert f'name="{feat}"' in nfc_xml
    assert (BRIDGES_DIR / "nfc_bridge" / "nfc_nci_jni_bridge.cpp").is_file()
    bridges_sh = (PORT_DIR / "build_bridges.sh").read_text(encoding="utf-8")
    assert "libnfc-nci.so" in bridges_sh
    assert "nfc_nci_jni_bridge.cpp" in bridges_sh
    assert "libnfc_nci_jni.so" in bridges_sh
    diag_sh = (OVERLAY_DIR / "gw_oww251_diag.sh").read_text(encoding="utf-8")
    assert "svc nfc enable" in diag_sh
    assert "LOCKED_BOOT_COMPLETED" in diag_sh

    # 4. ZTM730 touch fix: calibration=none in sec_touchscreen.idc + NO duplicate /sys/class/sec/tsp/input/enabled write in composer
    idc_txt = (OVERLAY_DIR / "sec_touchscreen.idc").read_text(encoding="utf-8")
    for prop in (
        "touch.size.calibration = none",
        "touch.pressure.calibration = none",
        "touch.orientation.calibration = none",
    ):
        assert prop in idc_txt, f"Missing {prop} in sec_touchscreen.idc"
    comp_cpp = (BRIDGES_DIR / "composer_drm_bridge" / "composer_drm_bridge.cpp").read_text(encoding="utf-8")
    side_idx = comp_cpp.index("void writeDisplayStateSideEffects(")
    side_end = comp_cpp.index("bool setPowerOff()", side_idx)
    side_blk = comp_cpp[side_idx:side_end]
    assert 'std::ofstream tsp("/sys/class/sec/tsp/input/enabled")' not in side_blk, (
        "composer_drm_bridge must NOT manually toggle /sys/class/sec/tsp/input/enabled (causes duplicate 100ms ZTM730 baseline reset)"
    )
    assert "notifySamsungPowerHalInteractiveLocked(displayOn);" in side_blk
    assert "android.hardware.power.IPower/default" in comp_cpp

    # 5. Classic BT RFCOMM OAF proxy + 16 KB framing in libbluetooth_shim.c
    bt_shim = (PORT_DIR / "shims" / "libbluetooth_shim.c").read_text(encoding="utf-8")
    for sym in (
        "shim_btsock_listen",
        "shim_btsock_connect",
        "oaf_rfcomm_accept_mux_thread",
        "oaf_rfcomm_stream_proxy_thread",
        "g_rfcomm_proxy_pool",
        "g_rfcomm_ancs_active",
        "is_pure_varint_dm_work_mode_req",
        "build_oaf_ble_fragment_frame",
        "a49eaa15",
        "a49ebb15",
    ):
        assert sym in bt_shim, f"Missing {sym} in libbluetooth_shim.c"

    # 6. Safe power drain & wireless charging speed optimizations (RC + props + SELinux)
    rc_a319 = (OVERLAY_DIR / "gw_oww251_port_a319.rc").read_text(encoding="utf-8")
    for line in (
        "mkdir /data/nfc 0770 nfc nfc",
        'write /sys/class/nfc_sec/pvdd "3"',
        "write /sys/class/power_supply/battery/siop_level 100",
        "write /sys/class/power_supply/battery/store_mode 0",
        "write /sys/class/power_supply/battery/batt_slate_mode 0",
        "write /dev/cpuset/background/cpus 0-1",
        "write /sys/devices/system/cpu/cpufreq/policy4/scaling_max_freq 1300000",
        "write /sys/module/workqueue/parameters/power_efficient Y",
        "write /proc/sys/vm/dirty_writeback_centisecs 1500",
    ):
        assert line in rc_a319, f"Missing {line} in gw_oww251_port_a319.rc"
    # Hardware battery/thermal/JEITA safety invariant: NEVER disable kernel/PMIC/wireless safety cutoffs
    for unsafe in ("batt_temp_control_test", "wireless_overheat", "disable_thermal", "jeita_disable"):
        assert unsafe not in rc_a319

    for prop_path in ("system/etc/prop.default", "system/build.prop"):
        pp = sys_part["prop_patches"][prop_path]
        assert "ro.vendor.extension_library" in pp["remove_keys"]
        assert pp["set_keys"]["ro.lmk.use_psi"] == "true"
        assert pp["set_keys"]["ro.lmk.use_minfree_levels"] == "false"
        assert pp["set_keys"]["ro.gw_port.patch"] == "v0.4.2"

    se_py = SELINUX_SCRIPT.read_text(encoding="utf-8")
    assert "(allow system_server hal_power_service (service_manager (find)))" in se_py
    assert '("system_server", "hal_power_default")' in se_py
    assert '"hal_power_default"' in se_py
    assert '"hal_nfc_service"' in se_py
    assert '"hal_power_service"' in se_py


def test_v041_host_ecg_spo2_watchface_composer_units(tmp_path: Path) -> None:
    """Compile and execute real C++17 code from sensors21, dccservice_stub, and composer_drm_bridge on host."""
    import shutil
    import subprocess

    gxx = shutil.which("g++")
    assert gxx is not None, "g++ is required for host unit tests"

    # Extract real Samsung ECG v1 decoder from sensors21_bridge_service.cpp
    sens_txt = (BRIDGES_DIR / "sensors_bridge" / "sensors21_bridge_service.cpp").read_text(encoding="utf-8")
    ecg_start = sens_txt.index("struct SamsungEcgStreamState {")
    ecg_end = sens_txt.index("static void translateSamsungEcgPacketToOppo(", ecg_start)
    ecg_decode_src = sens_txt[ecg_start:ecg_end]
    tr_end = sens_txt.index("\nstatic ", ecg_end + 40)
    ecg_translate_src = sens_txt[ecg_end:tr_end]

    # Extract real SpO2 decoder + isWatchfaceHoldingScreenIdle from dccservice_stub.cpp
    dcc_txt = (BRIDGES_DIR / "dcc_stub" / "dccservice_stub.cpp").read_text(encoding="utf-8")
    spo2_struct_start = dcc_txt.index("struct ParsedSamsungSpo2 {")
    spo2_end = dcc_txt.index("struct ParsedSamsungHrv {", spo2_struct_start)
    spo2_src = dcc_txt[spo2_struct_start:spo2_end]
    wf_start = dcc_txt.index("static bool isWatchfaceHoldingScreenIdle(")
    wf_end = dcc_txt.index("void startWatchfaceIdleMonitor()", wf_start)
    wf_src = dcc_txt[wf_start:wf_end]

    # Extract real classifyPowerMode from composer_drm_bridge.cpp
    comp_txt = (BRIDGES_DIR / "composer_drm_bridge" / "composer_drm_bridge.cpp").read_text(encoding="utf-8")
    vs_start = comp_txt.index("// BEGIN GW_A319_HOST_TESTABLE_VSYNC")
    vs_end = comp_txt.index("class VsyncPump {", vs_start)
    classify_src = comp_txt[vs_start:vs_end]

    harness = tmp_path / "v041_units.cpp"
    harness.write_text(
        f"""
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace V2_1 {{
enum class SensorType : int32_t {{}};
struct EventPayload {{ float data[16]; }};
struct Event {{
    int64_t timestamp = 0;
    int32_t sensorHandle = 0;
    SensorType sensorType{{}};
    EventPayload u{{}};
}};
}}

static constexpr int32_t kVirtualOppoEcgHandle = 0x5001;
static constexpr int32_t kOppoEcgSensorType = 69812;
static constexpr double kSamsungEcgMvPerLsb = 0.000266142;
static constexpr double kOppoEcgUvPerLsb = 0.21457672119 * 1.05;
static constexpr double kOppoEcgCountsPerMv = 1000.0 / kOppoEcgUvPerLsb;
static constexpr int64_t kEcgStartupRailRawThreshold = 950000LL;
static constexpr uint32_t kEcgMaxStartupGuardPackets = 10u;

static inline int32_t readLeInt32(const uint8_t* p) {{
    uint32_t v = static_cast<uint32_t>(p[0]) |
                 (static_cast<uint32_t>(p[1]) << 8) |
                 (static_cast<uint32_t>(p[2]) << 16) |
                 (static_cast<uint32_t>(p[3]) << 24);
    int32_t s = 0;
    std::memcpy(&s, &v, sizeof(s));
    return s;
}}
static inline void writeRawU32AsFloat(float* dst, uint32_t bits) {{
    std::memcpy(dst, &bits, sizeof(bits));
}}

{ecg_decode_src}
{ecg_translate_src}

{spo2_src}

struct WatchfaceHelper {{
{wf_src}
}};

{classify_src}

enum class MockPowerMode22 : int32_t {{ OFF = 0, DOZE = 1, ON = 2, DOZE_SUSPEND = 3, ON_SUSPEND = 4 }};

static void writeLe32(uint8_t* p, int32_t v) {{
    uint32_t u = 0;
    std::memcpy(&u, &v, sizeof(u));
    p[0] = static_cast<uint8_t>(u & 0xFFu);
    p[1] = static_cast<uint8_t>((u >> 8) & 0xFFu);
    p[2] = static_cast<uint8_t>((u >> 16) & 0xFFu);
    p[3] = static_cast<uint8_t>((u >> 24) & 0xFFu);
}}

int main() {{
    // 1. Samsung 128-byte ECG v1: lead-off -> rising-edge {{1,1,0}} handshake -> 500->250Hz 2-sample uniform batches
    SamsungEcgStreamState st;
    uint8_t pkt[128] = {{}};
    pkt[58] = 1; // lead_off = 1 (no finger)
    std::vector<V2_1::Event> evs;
    translateSamsungEcgPacketToOppo(pkt, 1000000000LL, &st, &evs);
    assert(evs.size() == 1u);
    assert(evs[0].u.data[0] == 2.0f && evs[0].u.data[1] == 0.0f && evs[0].u.data[2] == 0.0f);
    assert(!st.leadOnEstablished);

    // Finger touches crown: pkt[58]=0, pkt[61]=1 (500Hz -> 10 raw samples), adc_offset=1000
    evs.clear();
    std::memset(pkt, 0, sizeof(pkt));
    pkt[58] = 0;
    pkt[61] = 1;
    pkt[108] = 3;
    writeLe32(pkt + 116, 1000);
    for (int i = 0; i < 10; ++i) {{
        writeLe32(pkt + 16 + i * 4, 1000 + (i + 1) * 100);
    }}
    translateSamsungEcgPacketToOppo(pkt, 2000000000LL, &st, &evs);
    // Expect 1 rising-edge handshake {{1,1,0}} + 2 batches of 2 samples (1 sample carried)
    assert(evs.size() == 3u);
    assert(evs[0].u.data[0] == 1.0f && evs[0].u.data[1] == 1.0f && evs[0].u.data[2] == 0.0f);
    assert(evs[1].u.data[0] == 1.0f && evs[1].u.data[1] == 1.0f && evs[1].u.data[2] == 2.0f);
    assert(evs[2].u.data[0] == 1.0f && evs[2].u.data[1] == 1.0f && evs[2].u.data[2] == 2.0f);
    assert(st.carryValid);
    // Verify pair-averaged 500->250Hz amplitude at true libecgprocess.so scale (4438.417 counts/mV):
    // avg(100, 200)=150 LSB -> 150 * 0.000266142 * 4438.417 = 177.19 -> 177
    assert(std::fabs(evs[1].u.data[3] - 177.0f) <= 1.0f);

    // Second packet consumes carry + 5 samples = 6 samples -> 3 uniform size=2 batches, NO duplicate handshake
    evs.clear();
    translateSamsungEcgPacketToOppo(pkt, 2020000000LL, &st, &evs);
    assert(evs.size() == 3u);
    for (const auto& e : evs) {{
        assert(e.u.data[0] == 1.0f && e.u.data[1] == 1.0f && e.u.data[2] == 2.0f);
    }}
    assert(!st.carryValid);

    // 2. Samsung 28-byte SPO2ManualHandler NormalEvent vs MetaInfo JSON
    uint8_t meta[48] = {{}};
    meta[4] = 2; // MetaInfo JSON, must be ignored!
    meta[25] = 2;
    meta[26] = 99;
    ParsedSamsungSpo2 pm = parseSamsungSpo2ManualPacket(meta, sizeof(meta));
    assert(!pm.isComplete && !pm.isMeasuring && !pm.isTimeout);

    uint8_t waitPkt[28] = {{}};
    waitPkt[4] = 1; waitPkt[5] = 0; waitPkt[25] = 0; waitPkt[26] = 95; waitPkt[27] = 72;
    ParsedSamsungSpo2 pw = parseSamsungSpo2ManualPacket(waitPkt, sizeof(waitPkt));
    assert(pw.isMeasuring && !pw.isComplete && pw.spo2Pct == 0u && pw.hrBpm == 72u);

    uint8_t donePkt[28] = {{}};
    donePkt[4] = 1; donePkt[5] = 0; donePkt[25] = 2; donePkt[26] = 98; donePkt[27] = 74;
    ParsedSamsungSpo2 pd = parseSamsungSpo2ManualPacket(donePkt, sizeof(donePkt));
    assert(pd.isComplete && pd.spo2Pct == 98u && pd.hrBpm == 74u && pd.reliability == 2u);

    uint8_t toPkt[28] = {{}};
    toPkt[4] = 1; toPkt[5] = 0; toPkt[25] = static_cast<uint8_t>(-6);
    ParsedSamsungSpo2 pt = parseSamsungSpo2ManualPacket(toPkt, sizeof(toPkt));
    assert(pt.isTimeout && !pt.isComplete);

    // 3. Watchface idle monitor predicate
    const std::string wfWin = "  mCurrentFocus=Window{{abc u0 com.heytap.wearable.launcher/com.heytap.wearable.launcher.Launcher}}\\n";
    const std::string ecgWin = "  mCurrentFocus=Window{{def u0 com.heytap.wearable.ecg/com.heytap.wearable.ecg.MainActivity}}\\n";
    assert(WatchfaceHelper::isWatchfaceHoldingScreenIdle(wfWin, "0"));
    assert(WatchfaceHelper::isWatchfaceHoldingScreenIdle(wfWin, ""));
    assert(!WatchfaceHelper::isWatchfaceHoldingScreenIdle(wfWin, "1"));
    assert(!WatchfaceHelper::isWatchfaceHoldingScreenIdle(ecgWin, "0"));
    assert(!WatchfaceHelper::isWatchfaceHoldingScreenIdle("  mCurrentFocus=null\\n", "0"));

    // 4. Composer classifyPowerMode maps OFF, DOZE, DOZE_SUSPEND -> Off; ON -> On; ON_SUSPEND -> Unsupported
    assert(classifyPowerMode(MockPowerMode22::OFF) == DisplayPowerRequest::Off);
    assert(classifyPowerMode(MockPowerMode22::DOZE) == DisplayPowerRequest::Off);
    assert(classifyPowerMode(MockPowerMode22::DOZE_SUSPEND) == DisplayPowerRequest::Off);
    assert(classifyPowerMode(MockPowerMode22::ON) == DisplayPowerRequest::On);
    assert(classifyPowerMode(MockPowerMode22::ON_SUSPEND) == DisplayPowerRequest::Unsupported);

    std::printf("V041_HOST_UNITS_PASS\\n");
    return 0;
}}
""",
        encoding="utf-8",
    )
    exe = tmp_path / "v041_units"
    r_cc = subprocess.run(
        [gxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", str(harness), "-o", str(exe)],
        capture_output=True,
        text=True,
    )
    assert r_cc.returncode == 0, f"Host unit compile failed:\n{r_cc.stderr}"
    r_run = subprocess.run([str(exe)], capture_output=True, text=True, check=True)
    assert "V041_HOST_UNITS_PASS" in r_run.stdout


def test_v041_host_nfc_jni_bridge(tmp_path: Path) -> None:
    """Compile the full nfc_nci_jni_bridge.cpp with -DGW_NFC_JNI_HOST_TEST and verify JNI_OnLoad, 11 classes / 139 methods, EE routing, and init/deinit."""
    import shutil
    import subprocess

    gxx = shutil.which("g++")
    assert gxx is not None
    jni_headers = list(Path("/usr/lib/jvm").glob("**/include/jni.h"))
    assert jni_headers, "JDK jni.h required for host NFC JNI bridge test"
    jni_inc = jni_headers[0].parent

    nfc_src = BRIDGES_DIR / "nfc_bridge" / "nfc_nci_jni_bridge.cpp"
    driver = tmp_path / "nfc_jni_test.cpp"
    driver.write_text(
        """
#include <jni.h>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

struct tHAL_NFC_ENTRY { int dummy; };
struct tNFA_DM_CBACK_DATA { uint8_t status; };
struct tNFA_CONN_EVT_DATA { uint8_t status; };
struct tNFA_EE_CBACK_DATA { uint8_t status; };
struct tNFA_EE_INFO { uint8_t raw[64]; };

class NfcAdaptation {
public:
    static NfcAdaptation& GetInstance();
    void Initialize();
    void Finalize();
    tHAL_NFC_ENTRY* GetHalEntryFuncs();
    void FactoryReset();
    void DeviceShutdown();
    void Dump(int fd);
};

static int gAdaptInit = 0, gAdaptFin = 0, gNfaInit = 0, gNfaEnable = 0, gNfaDisable = 0;
static void (*gDmCback)(uint8_t, tNFA_DM_CBACK_DATA*) = nullptr;
static void (*gEeCback)(uint8_t, tNFA_EE_CBACK_DATA*) = nullptr;
static tHAL_NFC_ENTRY gHalTbl{42};

NfcAdaptation& NfcAdaptation::GetInstance() { static NfcAdaptation inst; return inst; }
void NfcAdaptation::Initialize() { ++gAdaptInit; }
void NfcAdaptation::Finalize() { ++gAdaptFin; }
tHAL_NFC_ENTRY* NfcAdaptation::GetHalEntryFuncs() { return &gHalTbl; }
void NfcAdaptation::FactoryReset() {}
void NfcAdaptation::DeviceShutdown() {}
void NfcAdaptation::Dump(int) {}

void NFA_Init(tHAL_NFC_ENTRY*) { ++gNfaInit; }
uint8_t NFA_Enable(void (*dm)(uint8_t, tNFA_DM_CBACK_DATA*), void (*)(uint8_t, tNFA_CONN_EVT_DATA*)) {
    ++gNfaEnable;
    gDmCback = dm;
    if (dm) {
        tNFA_DM_CBACK_DATA d{0};
        dm(0 /* NFA_DM_ENABLE_EVT */, &d);
    }
    return 0;
}
uint8_t NFA_Disable(bool) {
    ++gNfaDisable;
    if (gDmCback) {
        tNFA_DM_CBACK_DATA d{0};
        gDmCback(1 /* NFA_DM_DISABLE_EVT */, &d);
    }
    return 0;
}
uint8_t NFA_EeRegister(void (*cb)(uint8_t, tNFA_EE_CBACK_DATA*)) {
    gEeCback = cb;
    if (cb) { tNFA_EE_CBACK_DATA d{0}; cb(0, &d); }
    return 0;
}
uint8_t NFA_EeDeregister(void (*)(uint8_t, tNFA_EE_CBACK_DATA*)) { return 0; }
uint8_t NFA_EeGetInfo(uint8_t* n, tNFA_EE_INFO*) { if (n) *n = 0; return 0; }
uint8_t NFA_EeModeSet(uint16_t, uint8_t) { return 0; }
uint8_t NFA_EeAddAidRouting(uint16_t, uint8_t, uint8_t*, uint8_t, uint8_t) { return 0; }
uint8_t NFA_EeRemoveAidRouting(uint8_t, uint8_t*) { return 0; }
uint8_t NFA_EeSetDefaultTechRouting(uint16_t, uint16_t, uint16_t, uint16_t, uint16_t, uint16_t, uint16_t) { return 0; }
uint8_t NFA_EeClearDefaultTechRouting(uint16_t, uint16_t) { return 0; }
uint8_t NFA_EeSetDefaultProtoRouting(uint16_t, uint8_t, uint8_t, uint8_t, uint8_t, uint8_t, uint8_t) { return 0; }
uint8_t NFA_EeClearDefaultProtoRouting(uint16_t, uint8_t) { return 0; }
uint8_t NFA_EeUpdateNow() {
    if (gEeCback) { tNFA_EE_CBACK_DATA d{0}; gEeCback(14, &d); }
    return 0;
}
uint8_t NFA_EnablePolling(uint16_t) { return 0; }
uint8_t NFA_DisablePolling() { return 0; }
uint8_t NFA_EnableListening() { return 0; }
uint8_t NFA_DisableListening() { return 0; }
uint8_t NFA_StartRfDiscovery() { return 0; }
uint8_t NFA_StopRfDiscovery() { return 0; }
uint8_t NFA_Select(uint8_t, uint8_t, uint8_t) { return 0; }
uint8_t NFA_Deactivate(bool) { return 0; }
uint8_t NFA_SendRawFrame(uint8_t*, uint16_t, uint16_t) { return 0; }
uint8_t NFA_GetNCIVersion() { return 0x20; }
uint16_t NFA_GetAidTableSize() { return 512; }
uint16_t NFA_GetRemainingAidTableSize() { return 480; }
uint8_t NFA_SetConfig(uint8_t, uint8_t, uint8_t*) { return 0; }
uint8_t NFA_GetConfig(uint8_t, uint8_t*) { return 0; }
uint8_t NFA_SetPowerSubStateForScreenState(uint8_t) { return 0; }
uint8_t NFA_SetRfDiscoveryDuration(uint16_t) { return 0; }
uint8_t NFA_SendRawVsCommand(uint16_t, uint8_t, uint8_t*, void (*)(uint8_t, uint16_t, uint8_t*)) { return 0; }
uint8_t NFA_RwPresenceCheck(uint8_t) { return 0; }
uint8_t NFA_RwDetectNDef() { return 0; }
uint8_t NFA_RwReadNDef() { return 0; }
uint8_t NFA_RwWriteNDef(uint8_t*, uint32_t) { return 0; }
uint8_t NFA_RwFormatTag() { return 0; }
uint8_t NFA_RwSetTagReadOnly(bool) { return 0; }
uint8_t NFA_RegVSCback(bool, void (*)(uint8_t, uint16_t, uint8_t*)) { return 0; }
uint8_t NFA_CeRegisterAidOnDH(uint8_t*, uint8_t, void (*)(uint8_t, tNFA_CONN_EVT_DATA*)) { return 0; }
uint8_t NFA_CeDeregisterAidOnDH(uint16_t) { return 0; }
uint8_t NFA_EeAddSystemCodeRouting(uint16_t, uint16_t, uint8_t) { return 0; }
uint8_t NFA_EeRemoveSystemCodeRouting(uint16_t) { return 0; }
uint8_t NFA_EeAddT4tNfceeRouting(uint16_t, uint8_t, uint8_t, uint8_t, uint8_t, uint8_t, uint8_t) { return 0; }
uint8_t NFA_EeClearT4tNfceeRouting(uint16_t) { return 0; }

extern "C" size_t gw_nfc_jni_table_count(size_t* outTotalMethods);
extern "C" uint16_t gw_nfc_jni_normalize_ee_handle(int route);

static std::map<std::string, std::map<std::string, void*>> gRegistered;
static std::vector<std::string> gClassOrder;
static bool gSimulateX2MissingMposMethod = false;
static bool gPendingException = false;

static jclass mockFindClass(JNIEnv*, const char* name) {
    gClassOrder.emplace_back(name);
    return reinterpret_cast<jclass>(static_cast<uintptr_t>(gClassOrder.size()));
}
static jint mockRegisterNatives(JNIEnv*, jclass cls, const JNINativeMethod* methods, jint n) {
    size_t idx = static_cast<size_t>(reinterpret_cast<uintptr_t>(cls)) - 1u;
    const std::string& cname = gClassOrder.at(idx);
    if (gSimulateX2MissingMposMethod && cname == "com/android/nfc/dhimpl/NativeNfcMposManager") {
        for (jint i = 0; i < n; ++i) {
            if (std::string(methods[i].name) == "doNotifyEEReaderEvent") {
                gPendingException = true;
                return JNI_ERR;
            }
        }
    }
    for (jint i = 0; i < n; ++i) {
        std::string key = std::string(methods[i].name) + methods[i].signature;
        assert(gRegistered[cname].count(key) == 0);
        gRegistered[cname][key] = methods[i].fnPtr;
    }
    return JNI_OK;
}
static jboolean mockExceptionCheck(JNIEnv*) { return gPendingException ? JNI_TRUE : JNI_FALSE; }
static void mockExceptionClear(JNIEnv*) { gPendingException = false; }
static void mockDeleteLocalRef(JNIEnv*, jobject) {}
static jclass mockGetObjectClass(JNIEnv*, jobject) { return reinterpret_cast<jclass>(1); }
static jobject mockNewGlobalRef(JNIEnv*, jobject o) { return o; }
static void mockDeleteGlobalRef(JNIEnv*, jobject) {}
static jmethodID mockGetMethodID(JNIEnv*, jclass, const char*, const char*) { return reinterpret_cast<jmethodID>(1); }
static jfieldID mockGetFieldID(JNIEnv*, jclass, const char*, const char*) { return reinterpret_cast<jfieldID>(1); }
static jint mockGetIntField(JNIEnv*, jobject, jfieldID) { return 0; }
static void mockSetIntField(JNIEnv*, jobject, jfieldID, jint) {}
static void mockCallVoidMethod(JNIEnv*, jobject, jmethodID, ...) {}

static JNINativeInterface_ gEnvFns{};
static JNIEnv_ gEnv{&gEnvFns};
static jint mockGetEnv(JavaVM*, void** penv, jint) { *penv = &gEnv; return JNI_OK; }
static JNIInvokeInterface_ gVmFns{};
static JavaVM_ gVm{&gVmFns};

int main() {
    gEnvFns.FindClass = mockFindClass;
    gEnvFns.RegisterNatives = mockRegisterNatives;
    gEnvFns.ExceptionCheck = mockExceptionCheck;
    gEnvFns.ExceptionClear = mockExceptionClear;
    gEnvFns.DeleteLocalRef = mockDeleteLocalRef;
    gEnvFns.GetObjectClass = mockGetObjectClass;
    gEnvFns.NewGlobalRef = mockNewGlobalRef;
    gEnvFns.DeleteGlobalRef = mockDeleteGlobalRef;
    gEnvFns.GetMethodID = mockGetMethodID;
    gEnvFns.GetFieldID = mockGetFieldID;
    gEnvFns.GetIntField = mockGetIntField;
    gEnvFns.SetIntField = mockSetIntField;
    gEnvFns.CallVoidMethod = mockCallVoidMethod;
    gVmFns.GetEnv = mockGetEnv;

    size_t totalMethods = 0;
    size_t tableCount = gw_nfc_jni_table_count(&totalMethods);
    assert(tableCount == 11u);
    assert(totalMethods == 140u);

    assert(gw_nfc_jni_normalize_ee_handle(0) == 0x0400u);
    assert(gw_nfc_jni_normalize_ee_handle(0x402) == 0x0402u);
    assert(gw_nfc_jni_normalize_ee_handle(0x81) == 0x0481u);

    // Full X3 NfcNci.apk registration (140 methods across 11 classes)
    assert(JNI_OnLoad(&gVm, nullptr) == JNI_VERSION_1_6);
    assert(gRegistered.size() == 11u);
    assert(gRegistered.count("com/android/nfc/dhimpl/NativeT4tNfceeManager") == 1u);
    assert(gRegistered.count("com/android/nfc/dhimpl/NativeExtFieldDetectManager") == 1u);
    assert(gRegistered["com/android/nfc/dhimpl/NativeNfcMposManager"].count("doNotifyEEReaderEvent(I)V") == 1u);
    size_t regSum = 0;
    for (const auto& kv : gRegistered) regSum += kv.second.size();
    assert(regSum == 140u);

    // Invoke real doInitialize() and doDeinitialize() via registered NativeNfcManager pointers
    auto& mgr = gRegistered["com/android/nfc/dhimpl/NativeNfcManager"];
    assert(mgr.count("doInitialize()Z") == 1u);
    assert(mgr.count("doDeinitialize()Z") == 1u);
    using fn_bool0 = jboolean (*)(JNIEnv*, jobject);
    auto fnInit = reinterpret_cast<fn_bool0>(mgr["doInitialize()Z"]);
    auto fnDeinit = reinterpret_cast<fn_bool0>(mgr["doDeinitialize()Z"]);
    jobject fakeObj = reinterpret_cast<jobject>(0x1000);
    assert(fnInit(&gEnv, fakeObj) == JNI_TRUE);
    assert(gAdaptInit == 1 && gNfaInit == 1 && gNfaEnable == 1);
    assert(fnDeinit(&gEnv, fakeObj) == JNI_TRUE);
    assert(gNfaDisable == 1 && gAdaptFin == 1);

    // X2 NfcNci.apk compatibility: missing doNotifyEEReaderEvent falls back per-method cleanly (139/140)
    gRegistered.clear();
    gClassOrder.clear();
    gSimulateX2MissingMposMethod = true;
    assert(JNI_OnLoad(&gVm, nullptr) == JNI_VERSION_1_6);
    assert(!gPendingException);
    size_t fallbackSum = 0;
    for (const auto& kv : gRegistered) fallbackSum += kv.second.size();
    assert(fallbackSum == 139u);
    assert(gRegistered["com/android/nfc/dhimpl/NativeNfcMposManager"].size() == 5u);

    std::printf("NFC_JNI_HOST_TEST_PASS (classes=%zu methods=%zu fallback=%zu)\\n",
                tableCount, regSum, fallbackSum);
    return 0;
}
""",
        encoding="utf-8",
    )
    exe = tmp_path / "nfc_jni_test"
    r_cc = subprocess.run(
        [
            gxx,
            "-std=c++17",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-Wno-write-strings",
            "-DGW_NFC_JNI_HOST_TEST",
            f"-I{jni_inc}",
            f"-I{jni_inc / 'linux'}",
            str(nfc_src),
            str(driver),
            "-o",
            str(exe),
        ],
        capture_output=True,
        text=True,
    )
    assert r_cc.returncode == 0, f"NFC JNI host test compile failed:\n{r_cc.stderr}"
    r_run = subprocess.run([str(exe)], capture_output=True, text=True, check=True)
    assert "NFC_JNI_HOST_TEST_PASS (classes=11 methods=140 fallback=139)" in r_run.stdout


def test_v041_host_bt_oaf_rfcomm_and_frag(tmp_path: Path) -> None:
    """Compile libbluetooth_shim.c on host and exercise 16 KB OAF framing, BLE AFFragmenter (1/2/3), DM_WORK_MODE(35) varint filtering, and RFCOMM UUID matching."""
    import shutil
    import subprocess

    gcc = shutil.which("gcc")
    assert gcc is not None

    (tmp_path / "android").mkdir()
    (tmp_path / "sys").mkdir()
    (tmp_path / "android" / "log.h").write_text(
        "#define ANDROID_LOG_INFO 4\n#define ANDROID_LOG_ERROR 6\n"
        "static inline int __android_log_print(int p, const char* t, const char* f, ...) { (void)p;(void)t;(void)f; return 0; }\n",
        encoding="utf-8",
    )
    (tmp_path / "sys" / "system_properties.h").write_text(
        "#define PROP_VALUE_MAX 92\n"
        "static inline int __system_property_get(const char* k, char* v) { (void)k; v[0]=0; return 0; }\n",
        encoding="utf-8",
    )
    shim_path = (PORT_DIR / "shims" / "libbluetooth_shim.c").resolve()
    driver = tmp_path / "bt_oaf_test.c"
    driver.write_text(
        f"""
#define _GNU_SOURCE
#define _Static_assert(a, b)
#include "{shim_path}"
#include <assert.h>

int main(void) {{
    // 1. 16 KB single-frame RFCOMM OAF data frame + exact CRC-16/ARC
    uint8_t big_pb[4096];
    for (size_t i = 0; i < sizeof(big_pb); ++i) big_pb[i] = (uint8_t)((i * 37u + 11u) & 0xFFu);
    uint8_t frame[4200];
    size_t flen = build_oaf_dm_data_frame(frame, sizeof(frame), 5u, 135u, big_pb, sizeof(big_pb));
    assert(flen == sizeof(big_pb) + 10u);
    uint16_t body_len = read_be16(frame);
    assert(body_len == sizeof(big_pb) + 4u);
    assert(frame[4] == 0x00u && frame[5] == (uint8_t)(5u << 2));
    assert(frame[6] == 0x00u && frame[7] == 135u);
    assert(memcmp(frame + 8u, big_pb, sizeof(big_pb)) == 0);
    assert(oaf_crc16_arc(frame + 4u, body_len) == read_be16(frame + 4u + body_len));

    // 2. BLE AFFragmenter (1=FIRST, 2=MIDDLE, 3=LAST)
    uint8_t chunk[32];
    memset(chunk, 0x5Au, sizeof(chunk));
    uint8_t f1[64], f2[64], f3[64];
    size_t l1 = build_oaf_ble_fragment_frame(f1, sizeof(f1), 7u, 1u, chunk, sizeof(chunk));
    size_t l2 = build_oaf_ble_fragment_frame(f2, sizeof(f2), 7u, 2u, chunk, sizeof(chunk));
    size_t l3 = build_oaf_ble_fragment_frame(f3, sizeof(f3), 7u, 3u, chunk, sizeof(chunk));
    assert(l1 == sizeof(chunk) + 8u && l2 == l1 && l3 == l1);
    assert((read_be16(f1 + 4u) & 0x03u) == 1u && (read_be16(f1 + 4u) >> 2) == 7u);
    assert((read_be16(f2 + 4u) & 0x03u) == 2u && (read_be16(f2 + 4u) >> 2) == 7u);
    assert((read_be16(f3 + 4u) & 0x03u) == 3u && (read_be16(f3 + 4u) >> 2) == 7u);

    // 3. Distinguish pure-varint MCU DM_WORK_MODE(35) from string-bearing PeerDeviceInfo(35)
    uint32_t f2_val = 0u;
    const uint8_t wm_req[] = {{0x08u, 0x00u, 0x10u, 0x02u}};
    assert(is_pure_varint_dm_work_mode_req(wm_req, sizeof(wm_req), &f2_val) == 1);
    assert(f2_val == 2u);
    const uint8_t peer_info[] = {{0x0Au, 0x04u, 'O', 'P', 'P', 'O'}};
    assert(is_pure_varint_dm_work_mode_req(peer_info, sizeof(peer_info), &f2_val) == 0);

    // 4. OAF RFCOMM UUID matching (BE and LE for a49eaa15, plus shadow a49ebb15)
    const uint8_t aa15_be[16] = {{0xa4,0x9e,0xaa,0x15,0xcb,0x06,0x49,0x5c,0x9f,0x4f,0xbb,0x80,0xa9,0x0c,0xdf,0x00}};
    const uint8_t aa15_le[16] = {{0x00,0xdf,0x0c,0xa9,0x80,0xbb,0x4f,0x9f,0x5c,0x49,0x06,0xcb,0x15,0xaa,0x9e,0xa4}};
    const uint8_t bb15_be[16] = {{0xa4,0x9e,0xbb,0x15,0xcb,0x06,0x49,0x5c,0x9f,0x4f,0xbb,0x80,0xa9,0x0c,0xdf,0x00}};
    const uint8_t other[16]   = {{0x00,0x00,0x11,0x01,0x00,0x00,0x10,0x00,0x80,0x00,0x00,0x80,0x5f,0x9b,0x34,0xfb}};
    int is_le = -1;
    assert(is_oaf_rfcomm_aa15_uuid(aa15_be, &is_le) == 1 && is_le == 0);
    assert(is_oaf_rfcomm_aa15_uuid(aa15_le, &is_le) == 1 && is_le == 1);
    assert(is_oaf_rfcomm_aa15_uuid(bb15_be, NULL) == 0);
    assert(is_oaf_rfcomm_bb15_uuid(bb15_be) == 1);
    assert(is_oaf_rfcomm_aa15_uuid(other, NULL) == 0);
    assert(is_oaf_rfcomm_bb15_uuid(other) == 0);

    printf("BT_OAF_HOST_TEST_PASS\\n");
    return 0;
}}
""",
        encoding="utf-8",
    )
    exe = tmp_path / "bt_oaf_test"
    r_cc = subprocess.run(
        [
            gcc,
            "-std=gnu11",
            "-Wall",
            "-Wextra",
            "-Wno-pointer-to-int-cast",
            "-Wno-int-to-pointer-cast",
            "-Wno-format-truncation",
            f"-I{tmp_path}",
            str(driver),
            "-lpthread",
            "-ldl",
            "-o",
            str(exe),
        ],
        capture_output=True,
        text=True,
    )
    assert r_cc.returncode == 0, f"BT OAF host test compile failed:\n{r_cc.stderr}"
    r_run = subprocess.run([str(exe)], capture_output=True, text=True, check=True)
    assert "BT_OAF_HOST_TEST_PASS" in r_run.stdout


def test_a319_v042_all_fixes_and_host_units(tmp_path: Path) -> None:
    """Verify all 8 v0.4.2 fixes via static invariants, synthetic ELF patcher test, and real host C++17 execution."""
    import shutil
    import subprocess
    import sys

    gxx = shutil.which("g++")
    assert gxx is not None, "g++ is required for v0.4.2 host unit tests"

    # 1. HeyRelax + HeyOxygen Codec2 AVC output.delay 8 -> 16 surgical 1-byte patcher
    patcher = PORT_DIR / "shims" / "patch_swcodec_avc_delay.py"
    assert patcher.is_file()
    synth_elf = tmp_path / "libcodec2_soft_avcdec.so"
    raw = bytearray(b"\x7fELF" + b"\x00" * 0x20000)
    raw[0x1F58A : 0x1F592] = bytes.fromhex("1020c4f8089035f0")
    synth_elf.write_bytes(raw)

    patched_elf = tmp_path / "libcodec2_soft_avcdec_patched.so"
    r1 = subprocess.run(
        [sys.executable, str(patcher), str(synth_elf), str(patched_elf)],
        capture_output=True,
        text=True,
        check=True,
    )
    assert "Patched" in r1.stdout
    pbytes = patched_elf.read_bytes()
    assert len(pbytes) == len(raw)
    diffs = [i for i in range(len(raw)) if raw[i] != pbytes[i]]
    assert diffs == [0x1F58F], f"Expected single-byte patch at 0x1f58f, got {[hex(d) for d in diffs]}"
    assert pbytes[0x1F58A : 0x1F592] == bytes.fromhex("1020c4f8080035f0")

    # Idempotency check
    r2 = subprocess.run(
        [sys.executable, str(patcher), str(patched_elf), str(patched_elf)],
        capture_output=True,
        text=True,
        check=True,
    )
    assert "already patched" in r2.stdout

    # Unexpected bytes must fail closed
    bad_elf = tmp_path / "bad_avcdec.so"
    bad_raw = bytearray(raw)
    bad_raw[0x1F58A : 0x1F592] = bytes.fromhex("0000000000000000")
    bad_elf.write_bytes(bad_raw)
    r_bad = subprocess.run(
        [sys.executable, str(patcher), str(bad_elf), str(tmp_path / "bad_out.so")],
        capture_output=True,
        text=True,
    )
    assert r_bad.returncode != 0

    bridges_sh = (PORT_DIR / "build_bridges.sh").read_text(encoding="utf-8")
    assert "patch_swcodec_avc_delay.py" in bridges_sh
    assert "libcodec2_soft_avcdec.so" in bridges_sh

    # 2. Static invariants across sensors21_bridge_service, dccservice_stub, gw_bezel_daemon
    sens_txt = (BRIDGES_DIR / "sensors_bridge" / "sensors21_bridge_service.cpp").read_text(encoding="utf-8")
    for sym in (
        "kOppoEcgUvPerLsb",
        "0.21457672119",
        "kEcgStartupRailRawThreshold",
        "kEcgMaxStartupGuardPackets",
        "kVirtualOppoOrientationHandle",
        "makeVirtualOppoOrientationSensorInfo",
        "computeAndroidOrientationDegFromMatrix",
        "computeAndroidOrientationDegFromQuaternion",
        "computeAndroidOrientationDegFromAccelMag",
        "headingAccuracyRadToSensorStatus",
        "SensorType::ORIENTATION",
        "mLatestMagStatus",
    ):
        assert sym in sens_txt, f"Missing {sym} in sensors21_bridge_service.cpp"

    dcc_txt = (BRIDGES_DIR / "dcc_stub" / "dccservice_stub.cpp").read_text(encoding="utf-8")
    for sym in (
        "r.dataType != 0u && r.dataType != 1u",
        "kStressManualCfg",
        "kMcuMsgSportSensorData",
        "kMcuMsgSportPreAction",
        "kMcuMsgSportsTypeDataCtrl",
        "kMcuMsgSportSettingsReq",
        "kMcuMsgSwitchToMcuReq",
        "kMcuMsgSportBeginReq",
        "kMcuMsgSportControlReq",
        "kMcuMsgSportStopReq",
        "kMcuMsgSportCoachDataReq",
        "kMcuMsgSportCourseListReq",
        "kMcuMsgSportFatMaxReq",
        "kDefaultHealthStatePath",
        "/data/system/oww251_health_state.dat",
        "enableHealthPersistence",
        "saveHealthStateLocked",
        "loadHealthStateLocked",
        "mStepDayOffset",
        "clockUnsynced",
        "fsync(fd)",
        "fnv1a32",
    ):
        assert sym in dcc_txt, f"Missing {sym} in dccservice_stub.cpp"
    # Verify premature 1548 status=1 motion reminder is never emitted from SpO2 start handler
    # (only status=0 fresh real Samsung SpO2 cache is permitted when AFE4510S ECG is busy)
    spo2_req_idx = dcc_txt.index("case kMcuMsgSpo2MeasureReq:")
    spo2_req_end = dcc_txt.index("return true;", spo2_req_idx)
    spo2_req_blk = dcc_txt[spo2_req_idx:spo2_req_end]
    assert "encodeSpo2MeasureRespProto(0, 0u, 0u, 1u)" not in spo2_req_blk
    assert ", 1u)" not in spo2_req_blk, (
        "SpO2 START must NOT emit premature 1548 status=1 (causes HeyOxygen text overlap)"
    )
    assert "if (emitFreshRealSpo2)" in spo2_req_blk
    assert "encodeSpo2MeasureRespProto(freshAltM, freshSpo2Pct, 2u, 0u)" in spo2_req_blk
    assert "kMcuMsgOwStatusResp" in spo2_req_blk

    bezel_txt = (BRIDGES_DIR / "bezel_daemon" / "gw_bezel_daemon.cpp").read_text(encoding="utf-8")
    for sym in (
        "TouchTapStabilizer",
        "createUinputTouchMirror",
        "std::max<int64_t>(-800, std::min<int64_t>(800,",
        "kMaxRotarySliceCounts = 64",
        "BUS_VIRTUAL",
    ):
        assert sym in bezel_txt, f"Missing {sym} in gw_bezel_daemon.cpp"

    # 3. Host C++17 unit tests for REAL sensors21 (ECG true gain + rail guard + Compass math)
    #    and REAL dccservice_stub (SpO2 data_type=0/1 + accuracy=0/1 + protobuf pbFindBytesField)
    orient_start = sens_txt.index("static void computeAndroidOrientationDegFromMatrix(")
    orient_end = sens_txt.index("static V1_0::SensorStatus headingAccuracyRadToSensorStatus(", orient_start)
    orient_src = sens_txt[orient_start:orient_end]

    ecg_start = sens_txt.index("struct SamsungEcgStreamState {")
    ecg_end = sens_txt.index("static void translateSamsungEcgPacketToOppo(", ecg_start)
    ecg_decode_src = sens_txt[ecg_start:ecg_end]
    tr_end = sens_txt.index("\nstatic ", ecg_end + 40)
    ecg_translate_src = sens_txt[ecg_end:tr_end]

    pb_start = dcc_txt.index("void pbAppendVarint(")
    pb_end = dcc_txt.index("// ============================================================================\n// Verified OPPO SensorHub Protobuf Builders", pb_start)
    pb_src = dcc_txt[pb_start:pb_end]

    spo2_start = dcc_txt.index("struct ParsedSamsungSpo2 {")
    spo2_end = dcc_txt.index("struct ParsedSamsungHrv {", spo2_start)
    spo2_src = dcc_txt[spo2_start:spo2_end]

    v042_harness = tmp_path / "v042_units.cpp"
    v042_harness.write_text(
        f"""
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace V2_1 {{
enum class SensorType : int32_t {{}};
struct EventPayload {{ float data[16]; }};
struct Event {{
    int64_t timestamp = 0;
    int32_t sensorHandle = 0;
    SensorType sensorType{{}};
    EventPayload u{{}};
}};
}}

static constexpr int32_t kVirtualOppoEcgHandle = 0x5001;
static constexpr int32_t kOppoEcgSensorType = 69812;
static constexpr double kSamsungEcgMvPerLsb = 0.000266142;
static constexpr double kOppoEcgUvPerLsb = 0.21457672119 * 1.05;
static constexpr double kOppoEcgCountsPerMv = 1000.0 / kOppoEcgUvPerLsb;
static constexpr int64_t kEcgStartupRailRawThreshold = 950000LL;
static constexpr uint32_t kEcgMaxStartupGuardPackets = 10u;

static inline int32_t readLeInt32(const uint8_t* p) {{
    uint32_t v = static_cast<uint32_t>(p[0]) |
                 (static_cast<uint32_t>(p[1]) << 8) |
                 (static_cast<uint32_t>(p[2]) << 16) |
                 (static_cast<uint32_t>(p[3]) << 24);
    int32_t s = 0;
    std::memcpy(&s, &v, sizeof(s));
    return s;
}}
static inline void writeRawU32AsFloat(float* dst, uint32_t bits) {{
    std::memcpy(dst, &bits, sizeof(bits));
}}
static void writeLe32(uint8_t* p, int32_t v) {{
    uint32_t u = 0;
    std::memcpy(&u, &v, sizeof(u));
    p[0] = static_cast<uint8_t>(u & 0xFFu);
    p[1] = static_cast<uint8_t>((u >> 8) & 0xFFu);
    p[2] = static_cast<uint8_t>((u >> 16) & 0xFFu);
    p[3] = static_cast<uint8_t>((u >> 24) & 0xFFu);
}}

{orient_src}
{ecg_decode_src}
{ecg_translate_src}
{pb_src}
{spo2_src}

int main() {{
    // 1. ECG startup AFE4510S rail-saturation guard + true libecgprocess.so gain (4438.42 counts/mV) + +200mV DC non-clipping
    SamsungEcgStreamState st;
    uint8_t satPkt[128] = {{}};
    satPkt[58] = 0;
    satPkt[61] = 1;
    for (int i = 0; i < 10; ++i) writeLe32(satPkt + 16 + i * 4, 1012074);
    std::vector<V2_1::Event> evs;
    translateSamsungEcgPacketToOppo(satPkt, 1000000000LL, &st, &evs);
    assert(evs.empty() && !st.leadOnEstablished && st.startupGuardPackets == 1u);

    uint8_t okPkt[128] = {{}};
    okPkt[58] = 0;
    okPkt[61] = 1;
    writeLe32(okPkt + 116, 0);
    // +1.0 mV (3757 LSB), -1.0 mV (-3757 LSB), +200 mV DC (751478 LSB -> 887,683 counts, NOT clipped!)
    writeLe32(okPkt + 16, 3757);
    writeLe32(okPkt + 20, 3757);
    writeLe32(okPkt + 24, -3757);
    writeLe32(okPkt + 28, -3757);
    writeLe32(okPkt + 32, 751478);
    writeLe32(okPkt + 36, 751478);
    translateSamsungEcgPacketToOppo(okPkt, 1020000000LL, &st, &evs);
    assert(evs.size() == 3u && st.leadOnEstablished);
    assert(evs[0].u.data[2] == 0.0f);
    assert(std::fabs(evs[1].u.data[3] - 4438.0f) <= 5.0f);
    assert(std::fabs(evs[1].u.data[4] - (-4438.0f)) <= 5.0f);
    assert(std::fabs(evs[2].u.data[3] - 887683.0f) <= 50.0f);

    // 2. Virtual ORIENTATION (Compass) quaternion & accel+mag math
    float az = -1.0f, pitch = 0.0f, roll = 0.0f;
    const float s45 = 0.70710678f;
    assert(computeAndroidOrientationDegFromQuaternion(0.0f, 0.0f, 0.0f, 1.0f, true, &az, &pitch, &roll));
    assert(std::fabs(az - 0.0f) < 0.5f && std::fabs(pitch) < 0.5f && std::fabs(roll) < 0.5f);
    assert(computeAndroidOrientationDegFromQuaternion(0.0f, 0.0f, -s45, s45, true, &az, &pitch, &roll));
    assert(std::fabs(az - 90.0f) < 0.5f);
    assert(computeAndroidOrientationDegFromQuaternion(0.0f, 0.0f, 1.0f, 0.0f, true, &az, &pitch, &roll));
    assert(std::fabs(az - 180.0f) < 0.5f);
    assert(computeAndroidOrientationDegFromQuaternion(0.0f, 0.0f, s45, s45, true, &az, &pitch, &roll));
    assert(std::fabs(az - 270.0f) < 0.5f);
    assert(computeAndroidOrientationDegFromAccelMag(0.0f, 0.0f, 9.81f, 0.0f, 30.0f, -40.0f, &az, &pitch, &roll));
    assert(std::fabs(az - 0.0f) < 0.5f);
    assert(computeAndroidOrientationDegFromAccelMag(0.0f, 0.0f, 9.81f, -30.0f, 0.0f, -40.0f, &az, &pitch, &roll));
    assert(std::fabs(az - 90.0f) < 0.5f);
    assert(computeAndroidOrientationDegFromAccelMag(0.0f, 0.0f, 9.81f, 30.0f, 0.0f, -40.0f, &az, &pitch, &roll));
    assert(std::fabs(az - 270.0f) < 0.5f);

    // 3. SpO2 data_type == 0 & 1 acceptance + accuracy == 0 check + data_type == 2 MetaInfo ignore
    uint8_t sp0[28] = {{}};
    sp0[4] = 0; sp0[5] = 0; sp0[25] = 2; sp0[26] = 97; sp0[27] = 68;
    ParsedSamsungSpo2 p0 = parseSamsungSpo2ManualPacket(sp0, sizeof(sp0));
    assert(p0.isComplete && p0.spo2Pct == 97u && p0.hrBpm == 68u && p0.reliability == 2u);
    sp0[5] = 1; // Accuracy.ERROR must NOT emit complete reading
    ParsedSamsungSpo2 pErr = parseSamsungSpo2ManualPacket(sp0, sizeof(sp0));
    assert(!pErr.isComplete);
    uint8_t sp1[28] = {{}};
    sp1[4] = 1; sp1[5] = 0; sp1[25] = 3; sp1[26] = 99; sp1[27] = 71;
    ParsedSamsungSpo2 p1 = parseSamsungSpo2ManualPacket(sp1, sizeof(sp1));
    assert(p1.isComplete && p1.spo2Pct == 99u && p1.reliability == 3u);

    // 4. Protobuf pbAppendUInt64 + pbFindBytesField round-trip (used by Sports/AI Coach MCU handlers)
    std::vector<uint8_t> inner, outer;
    pbAppendUInt32(&inner, 2u, 1001u, true);
    pbAppendUInt64(&outer, 9u, 9876543210ULL, true);
    pbAppendBytes(&outer, 2u, inner);
    uint64_t sid = 0u;
    std::vector<uint8_t> extracted;
    assert(pbFindVarintField(outer.data(), outer.size(), 9u, &sid) && sid == 9876543210ULL);
    assert(pbFindBytesField(outer.data(), outer.size(), 2u, &extracted) && extracted == inner);

    std::printf("V042_HOST_UNITS_PASS\\n");
    return 0;
}}
""",
        encoding="utf-8",
    )
    v042_exe = tmp_path / "v042_units"
    r_cc = subprocess.run(
        [gxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", str(v042_harness), "-o", str(v042_exe)],
        capture_output=True,
        text=True,
    )
    assert r_cc.returncode == 0, f"v0.4.2 host unit compile failed:\n{r_cc.stderr}"
    r_run = subprocess.run([str(v042_exe)], capture_output=True, text=True, check=True)
    assert "V042_HOST_UNITS_PASS" in r_run.stdout

    # 4. Compile & execute FULL gw_bezel_daemon.cpp --self-test on host
    log_inc = tmp_path / "bezel_inc" / "log"
    log_inc.mkdir(parents=True, exist_ok=True)
    (log_inc / "log.h").write_text(
        "#pragma once\n#define ALOGI(...) ((void)0)\n#define ALOGW(...) ((void)0)\n#define ALOGE(...) ((void)0)\n",
        encoding="utf-8",
    )
    bezel_exe = tmp_path / "gw_bezel_daemon_host"
    r_bcc = subprocess.run(
        [
            gxx,
            "-std=c++17",
            "-Wall",
            "-Wextra",
            "-Werror",
            f"-I{tmp_path / 'bezel_inc'}",
            str(BRIDGES_DIR / "bezel_daemon" / "gw_bezel_daemon.cpp"),
            "-lpthread",
            "-ldl",
            "-o",
            str(bezel_exe),
        ],
        capture_output=True,
        text=True,
    )
    assert r_bcc.returncode == 0, f"gw_bezel_daemon host compile failed:\n{r_bcc.stderr}"
    r_brun = subprocess.run([str(bezel_exe), "--self-test"], capture_output=True, text=True, check=True)
    assert "[PASS] gw_bezel_daemon v2.1 self-test:" in r_brun.stdout
    assert "TouchTapStabilizer" in r_brun.stdout


def test_x3_oww261_a318_port_invariants_and_host_bt_units(tmp_path: Path) -> None:
    """Verify OPPO Watch X3 (OWW261_11_A.318) full port config, scripts, no-binary invariant, and host C BT dynamic model naming."""
    import os
    import shutil
    import subprocess

    x3_dir = PORT_DIR.parent / "oppo-watch-x3-cn"
    assert x3_dir.is_dir(), f"Missing X3 port dir: {x3_dir}"

    # 1. Zero binary blobs committed in porting/oppo-watch-x3-cn/
    banned_suffixes = {".so", ".apk", ".img", ".zip", ".bin", ".o", ".a", ".pem"}
    for p in x3_dir.rglob("*"):
        if p.is_file():
            assert p.suffix.lower() not in banned_suffixes, f"Binary file committed in X3 port: {p}"

    # 2. Declarative preadapt_config_a318.json identity, SKU, audio, and file staging invariants
    cfg_path = x3_dir / "preadapt_config_a318.json"
    cfg = json.loads(cfg_path.read_text(encoding="utf-8"))
    assert "OWW261_11_A.318" in cfg["donor"]["build_id"]
    assert "OPPO Watch X3" in cfg["donor"]["name"]

    sys_part = cfg["partitions"]["system"]
    sext_part = cfg["partitions"]["system_ext"]
    prod_part = cfg["partitions"]["product"]

    for prop_file in ("system/etc/prop.default", "system/build.prop"):
        sk = sys_part["prop_patches"][prop_file]["set_keys"]
        assert sk["ro.product.model"] == "OWW261"
        assert sk["ro.product.system.model"] == "OWW261"
        assert sk["ro.product.name"] == "OWW261"
        assert sk["ro.build.product"] == "OWW261"
        assert sk["ro.product.hardware"] == "XL901"
        assert sk["ro.separate.soft"] == "25901"
        assert sk["ro.boot.prjname"] == "25901"
        assert sk["ro.hw.phone.color"] == "00202511"
        assert sk["ro.oppo.market.name"] == "OPPO Watch X3"
        assert sk["ro.product.marketname"] == "OPPO Watch X3"
        assert sk["ro.vendor.oplus.market.name"] == "OPPO Watch X3"
        assert sk["net.bt.name"] == "OPPO Watch X3"
        assert sk["ro.vendor.build.policy"] == "25901,6,17.0.0"
        assert sk["ro.build.version.opporom"] == "V17.0.0"
        assert sk["ro.build.version.ota"] == "OWW261_11.A.318_3180_202610191219"
        assert sk["ro.build.display.id"] == "OWW261_11_A.318"
        assert sk["ro.build.display.full_id"] == "OWW261_11_A.318_261019"
        assert sk["sys.build.display.id"] == "OWW261_11_A.318"
        assert sk["sys.build.display.full_id"] == "OWW261_11_A.318_261019"
        assert sk["ro.build.id"] == "RKQ1.220916.001.11_A.318.261019124757"
        assert sk["ro.bootloader"] == "OWW261-OWW261_11_A.318_261019"
        assert sk["ro.build.fingerprint"] == "OPPO/OWW261/OWW261:11/RKQ1.220916.001.11_A.318.261019124757/01:user/release-keys"
        assert sk["ro.config.notification_sound"] == "Simple.ogg"
        assert sk["ro.vendor.oplus.support.deep_discharge"] == "true"
        assert sk["ro.oplus.boot1.ota"] == "true"
        assert sk["ro.oppo.salemode.state"] == "3"
        assert sk["ro.adb.secure"] == "0"
        assert sk["ro.gw_port.donor"] == "oppo-watch-x3-cn-oww261-11-a.318"
        assert sk["ro.gw_port.version"] == "oww261-a318-stage2-v0.5.0"
        assert sk["ro.gw_port.patch"] == "v0.5.0"

    assert sys_part["prop_patches"]["system/etc/prop.default"]["set_keys"]["ro.debuggable"] == "0"
    assert sys_part["prop_patches"]["system/build.prop"]["set_keys"]["ro.sf.lcd_density"] == "320"
    assert sext_part["prop_patches"]["build.prop"]["set_keys"]["ro.gw_port.version"] == "oww261-a318-stage2-v0.5.0"
    assert prod_part["prop_patches"]["build.prop"]["set_keys"]["ro.gw_port.version"] == "oww261-a318-stage2-v0.5.0"

    # No leaked X2 identity strings in donor metadata or prop_patches
    for part in cfg["partitions"].values():
        for patch in part.get("prop_patches", {}).values():
            for k, v in patch.get("set_keys", {}).items():
                for bad in ("OWW251", "oww251", "24908", "A.319", "a.319", "A.125", "Watch X2", "00000011", "OnTheHunt"):
                    assert bad not in str(v), f"Leaked X2 value {bad!r} in {k}={v!r}"

    # Every static add_files entry resolves to an existing file on disk
    added_files = {f["path"]: f for f in sys_part["add_files"]}
    sext_added_files = {f["path"]: f for f in sext_part["add_files"]}
    for part in cfg["partitions"].values():
        for f in part.get("add_files", []):
            src = f["source"]
            if "@BUILD_BRIDGES_DIR@" in src or "@BUILD_SELINUX_DIR@" in src:
                continue
            resolved = Path(src.replace("@X2_SHARED_DIR@", str(PORT_DIR.resolve())))
            if not resolved.is_absolute():
                resolved = x3_dir / resolved
            assert resolved.is_file(), f"Missing static overlay source for {f['path']}: {resolved}"

    assert added_files["system/etc/init/gw_oww251_port.rc"]["source"] == "overlay_files/gw_oww261_port_a318.rc"
    for req_file in (
        "system/bin/gw_bezel_daemon",
        "system/etc/permissions/android.hardware.nfc.xml",
        "system/etc/permissions/android.software.secure_lock_screen.xml",
        "system/lib/libnfc_nci_jni.so",
        "system/apex/com.android.media.swcodec/lib/libcodec2_soft_avcdec.so",
        "system/lib/libstagefright.so",
        "system/lib/libsensorservice.so",
        "system/lib/libbluetooth.so",
        "system/lib/libbluetoot0.so",
        "system/lib/libbacktrac0.so",
        "system/bin/init",
        "system/etc/tools/WatchBackKey.apk",
        "system/etc/tools/WatchBezelTune.apk",
        "system/etc/tools/WatchLogRecorder.apk",
        "system/etc/tools/WatchEngMenu.apk",
        "system/etc/tools/WatchPhotoPicker.apk",
        "system/etc/tools/WatchKeyRemap.apk",
        "system/etc/tools/WatchMinimalMode.apk",
        "system/reserve/HeyEcg/lib/arm/libecglib.so",
    ):
        assert req_file in added_files, f"Missing {req_file} in preadapt_config_a318.json"
    assert "lib/libqti_performance.so" in sext_added_files, "Missing zero-IPC libqti_performance.so in system_ext"

    # 3. X3 init RC + build/install script invariants (and zero battery/thermal safety bypass)
    rc_txt = (x3_dir / "overlay_files" / "gw_oww261_port_a318.rc").read_text(encoding="utf-8")
    assert "OWW251_11_A.319" not in rc_txt and "OWW251_11_A.125" not in rc_txt
    assert rc_txt.count("setprop sys.build.display.id OWW261_11_A.318") == 2
    assert "service gw_bezel_daemon /system/bin/gw_bezel_daemon" in rc_txt
    assert "exec u:r:gw_oww251_bridge:s0 root root -- /system/bin/gw_seed_reserve.sh" in rc_txt
    for unsafe_node in ("batt_temp", "chg_temp", "wpc_temp", "charge_control_limit"):
        assert f"write /sys/class/power_supply/battery/{unsafe_node}" not in rc_txt

    build_sh_path = x3_dir / "build_dsu_bundle_a318.sh"
    install_sh_path = x3_dir / "install.sh"
    assert os.access(build_sh_path, os.X_OK), "build_dsu_bundle_a318.sh must be executable"
    assert os.access(install_sh_path, os.X_OK), "install.sh must be executable"
    build_sh = build_sh_path.read_text(encoding="utf-8")
    assert "--oww-zip" in build_sh and "--oww-parts" in build_sh
    assert "preadapt_config_a318.json" in build_sh
    assert "gw_oww261_port_a318.rc" in build_sh
    assert "DONOR=oppo-watch-x3-cn-oww261-11-a.318" in build_sh
    assert "VERSION=oww261-a318-stage2-v0.5.0" in build_sh
    assert "WatchPhotoPicker.apk" in build_sh
    assert "WatchKeyRemap.apk" in build_sh
    assert "WatchMinimalMode.apk" in build_sh
    assert "reserve_libs" in build_sh
    install_sh = install_sh_path.read_text(encoding="utf-8")
    assert "/sdcard/oww261_a318_stage2_v0.5.0" in install_sh
    assert "/sdcard/oww261_a318_stage2_v0.4.6" in install_sh
    assert "/sdcard/oww261_a318_stage2_v0.4.5" in install_sh
    assert "/sdcard/oww261_a318_stage2_v0.4.4" in install_sh
    assert "/sdcard/oww261_a318_stage2_v0.4.3" in install_sh
    assert "dsu_install_on_watch.sh" in install_sh

    # 4. Host C execution test of libbluetooth_shim.c dynamic X3 vs X2 naming via mocked __system_property_get
    gcc = shutil.which("gcc")
    assert gcc is not None
    (tmp_path / "android").mkdir(exist_ok=True)
    (tmp_path / "sys").mkdir(exist_ok=True)
    (tmp_path / "android" / "log.h").write_text(
        "#define ANDROID_LOG_INFO 4\n#define ANDROID_LOG_ERROR 6\n"
        "static inline int __android_log_print(int p, const char* t, const char* f, ...) { (void)p;(void)t;(void)f; return 0; }\n",
        encoding="utf-8",
    )
    (tmp_path / "sys" / "system_properties.h").write_text(
        "#define PROP_VALUE_MAX 92\nint __system_property_get(const char* k, char* v);\n",
        encoding="utf-8",
    )
    shim_path = (PORT_DIR / "shims" / "libbluetooth_shim.c").resolve()
    for model_id, expected_base in (("OWW261", "OPPO Watch X3"), ("OWW251", "OPPO Watch X2")):
        other_base = "OPPO Watch X2" if expected_base == "OPPO Watch X3" else "OPPO Watch X3"
        drv = tmp_path / f"bt_name_{model_id}.c"
        drv.write_text(
            f"""
#define _GNU_SOURCE
#define _Static_assert(a, b)
#include <string.h>
#include <stdio.h>
#include <assert.h>

int __system_property_get(const char* k, char* v) {{
    if (strcmp(k, "ro.product.model") == 0) {{
        strcpy(v, "{model_id}");
        return (int)strlen(v);
    }}
    v[0] = '\\0';
    return 0;
}}

#include "{shim_path}"

int main(void) {{
    const uint8_t mac[6] = {{0x10, 0x20, 0x30, 0x40, 0xA1, 0xB2}};
    assert(strcmp(get_watch_market_name(), "{expected_base}") == 0);

    char name_mac[64], name_nomac[64];
    format_watch_bt_name(name_mac, sizeof(name_mac), 1, mac);
    format_watch_bt_name(name_nomac, sizeof(name_nomac), 0, mac);
    assert(strcmp(name_mac, "{expected_base} A1B2") == 0);
    assert(strcmp(name_nomac, "{expected_base}") == 0);

    assert(is_default_watch_mac_name("{expected_base} A1B2", (int)strlen("{expected_base} A1B2")) == 1);
    assert(is_default_watch_mac_name("{other_base} A1B2", (int)strlen("{other_base} A1B2")) == 0);

    uint8_t scan[31] = {{0}};
    size_t slen = build_a319_bb15_scan_resp(scan, mac);
    const size_t exp_nlen = strlen("{expected_base} A1B2");
    assert(slen == exp_nlen + 5u);
    assert(scan[0] == (uint8_t)(exp_nlen + 1u));
    assert(scan[1] == 0x09u);
    assert(memcmp(scan + 2u, "{expected_base} A1B2", exp_nlen) == 0);
    assert(scan[exp_nlen + 2u] == 2u && scan[exp_nlen + 3u] == 0x0Au);

    printf("BT_DYNAMIC_NAME_PASS %s -> %s (scan=%zu)\\n", "{model_id}", name_mac, slen);
    return 0;
}}
""",
            encoding="utf-8",
        )
        exe = tmp_path / f"bt_name_{model_id}"
        r_cc = subprocess.run(
            [
                gcc,
                "-std=gnu11",
                "-Wall",
                "-Wextra",
                "-Wno-pointer-to-int-cast",
                "-Wno-int-to-pointer-cast",
                "-Wno-format-truncation",
                "-rdynamic",
                f"-I{tmp_path}",
                str(drv),
                "-lpthread",
                "-ldl",
                "-o",
                str(exe),
            ],
            capture_output=True,
            text=True,
        )
        assert r_cc.returncode == 0, f"BT dynamic name host compile failed for {model_id}:\n{r_cc.stderr}"
        r_run = subprocess.run([str(exe)], capture_output=True, text=True, check=True)
        assert f"BT_DYNAMIC_NAME_PASS {model_id} -> {expected_base} A1B2" in r_run.stdout


def test_x3_oww261_a318_v043_all_fixes_and_host_units(tmp_path: Path) -> None:
    """Verify all X3 v0.4.3 fixes across NFC, Lockscreen, 320dpi, Power/Nighttime Sleep, Health/OSA/SkinTemp/60s, Touch/Bezel/Back/KeyRemap, and companion apps."""
    import shutil
    import subprocess

    # 1. NFC DH-only config + bridge sanitizer + JNI DH-only runtime routing
    nfc_conf = (PORT_DIR / "overlay_files" / "libnfc-nci.conf").read_text(encoding="utf-8")
    assert "NFA_MAX_EE_SUPPORTED=0" in nfc_conf
    assert "NXP_SE_APDU_GATE_SUPPORT=0" in nfc_conf
    nfc12_cpp = (BRIDGES_DIR / "nfc_bridge" / "nfc12_bridge_service.cpp").read_text(encoding="utf-8")
    assert "sanitizeHostOnlyNfcConfig" in nfc12_cpp
    nfc_jni_cpp = (BRIDGES_DIR / "nfc_bridge" / "nfc_nci_jni_bridge.cpp").read_text(encoding="utf-8")
    assert "resolveRuntimeEeHandle" in nfc_jni_cpp and "hasOffHostEe" in nfc_jni_cpp

    # 2. Lockscreen secure_lock_screen XML + 320dpi composer default + zero-IPC libqti_performance_noop.c
    lock_xml = (PORT_DIR / "overlay_files" / "android.software.secure_lock_screen.xml").read_text(encoding="utf-8")
    assert 'android.software.secure_lock_screen' in lock_xml
    assert 'android.software.device_admin' in lock_xml
    comp_cpp = (BRIDGES_DIR / "composer_drm_bridge" / "composer_drm_bridge.cpp").read_text(encoding="utf-8")
    assert "kDefaultDpiX1000 = 320000" in comp_cpp

    qti_c = (PORT_DIR / "shims" / "libqti_performance_noop.c").resolve()
    assert qti_c.is_file()
    qti_txt = qti_c.read_text(encoding="utf-8")
    for fn_name in (
        "native_perf_lock_acq",
        "native_perf_lock_rel",
        "native_perf_hint",
        "native_perf_get_feedback",
        "native_perf_io_prefetch_start",
        "native_perf_uxEngine_events",
        "native_perf_uxEngine_trigger",
        "JNI_OnLoad",
    ):
        assert fn_name in qti_txt, f"Missing {fn_name} in libqti_performance_noop.c"
    gcc = shutil.which("gcc")
    assert gcc is not None
    javac = shutil.which("javac")
    assert javac is not None
    jdk_inc = Path(javac).resolve().parent.parent / "include"
    qti_so = tmp_path / "libqti_performance_host.so"
    r_qti = subprocess.run(
        [
            gcc,
            "-std=gnu11",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-shared",
            "-fPIC",
            f"-I{jdk_inc}",
            f"-I{jdk_inc / 'linux'}",
            str(qti_c),
            "-o",
            str(qti_so),
        ],
        capture_output=True,
        text=True,
    )
    assert r_qti.returncode == 0, f"libqti_performance_noop.c host compile failed:\n{r_qti.stderr}"

    # 3. Runtime diag script & SELinux AVC cleanup invariants
    diag_sh = (PORT_DIR / "overlay_files" / "gw_oww251_diag.sh").read_text(encoding="utf-8")
    for sym in (
        "device_deep_sleep 0",
        "stay_on_while_plugged_in 0",
        "aod_switch_watchface",
        "doze_enabled 0",
        "hidden_api_policy 1",
        "captive_portal_mode 0",
        "connect.rom.miui.com/generate_204",
        "camera_assistant_ability 1",
        "com.heytap.wearable.temperature android.permission.BODY_SENSORS",
        "com.heytap.wearable.osa android.permission.BODY_SENSORS",
        "com.oplus.wearable.safety android.permission.CALL_PHONE",
        "ensure_watch_photo_picker_app",
        "ensure_watch_key_remap_app",
        "ensure_watch_minimal_mode_app",
        "com.gwadvanced.minimalmode WRITE_SETTINGS allow",
    ):
        assert sym in diag_sh, f"Missing {sym} in gw_oww251_diag.sh"

    selinux_py = (PORT_DIR / "selinux" / "generate_202504_bridge.py").read_text(encoding="utf-8")
    for sym in ("storaged", "settings_service", "vendor_default_prop", "mediaextractor_tmpfs", "appdomain_tmpfs"):
        assert sym in selinux_py, f"Missing SELinux AVC rule for {sym}"

    # 4. SensorHub / MCU / Health (Lift-to-Wake 372 + SleepMode 3329, 24h scheduler, MLX90632 SkinTemp, HeyOsa, AFE4510S exclusion, Password/BmSwitch/Safety)
    dcc_cpp = (BRIDGES_DIR / "dcc_stub" / "dccservice_stub.cpp").read_text(encoding="utf-8")
    for sym in (
        "kMcuMsgPreferenceBody",
        "parsePreferenceLiftWristSwitch",
        "isLiftWristAllowedLocked",
        "mSleepModeActive",
        "kMcuMsgHealthSwitchSet",
        "parseHealthSwitchMcuSet",
        "kMcuMsgTempDetailReq",
        "kMcuMsgTempStateSet",
        "encodeTemperatureStatsPacketProto",
        "encodeOsaActiveProto",
        "encodeOsaStateProto",
        "encodeOsaDataProto",
        "kDccEventTypeAfeEcgActive",
        "onAfeEcgActiveEvent",
        "kAfeEcgCooldownMs",
        "encodeBmSwitchResponseProto",
        "camera_assistant_ability",
        "3347",
        "17165",
    ):
        assert sym in dcc_cpp, f"Missing {sym} in dccservice_stub.cpp"

    sens_cpp = (BRIDGES_DIR / "sensors_bridge" / "sensors21_bridge_service.cpp").read_text(encoding="utf-8")
    for sym in (
        "kDccEventTypeAfeEcgActive",
        "notifyDccAfeEcgActive",
        "extractEmbeddedPpgFromSamsungEcgPacket",
    ):
        assert sym in sens_cpp, f"Missing {sym} in sensors21_bridge_service.cpp"

    # 5. Live host C++17 compile + --self-test execution of gw_bezel_daemon v3 (Touch v3, RightArc->360, CtrlPanel/WatchFace horiz, EdgeBack, KeyRemap/GridZoom)
    gxx = shutil.which("g++")
    assert gxx is not None
    (tmp_path / "log").mkdir(exist_ok=True)
    (tmp_path / "log" / "log.h").write_text(
        "#pragma once\n"
        "#include <stdio.h>\n"
        "#define ALOGV(...) do {} while (0)\n"
        "#define ALOGD(...) do {} while (0)\n"
        "#define ALOGI(...) do {} while (0)\n"
        "#define ALOGW(...) do {} while (0)\n"
        "#define ALOGE(...) do {} while (0)\n",
        encoding="utf-8",
    )
    bezel_src = (BRIDGES_DIR / "bezel_daemon" / "gw_bezel_daemon.cpp").resolve()
    bezel_txt = bezel_src.read_text(encoding="utf-8")
    assert "com.gwadvanced.minimalmode/.MinimalClockActivity" in bezel_txt
    bezel_exe = tmp_path / "gw_bezel_daemon_host"
    r_bz = subprocess.run(
        [gxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-O2", f"-I{tmp_path}", str(bezel_src), "-lpthread", "-ldl", "-o", str(bezel_exe)],
        capture_output=True,
        text=True,
    )
    assert r_bz.returncode == 0, f"gw_bezel_daemon.cpp host compile failed:\n{r_bz.stderr}"
    r_bz_run = subprocess.run([str(bezel_exe), "--self-test"], capture_output=True, text=True, check=True)
    assert "[PASS] gw_bezel_daemon" in r_bz_run.stdout
    assert "RightArc->360" in r_bz_run.stdout
    assert "KeyRemap/GridZoom" in r_bz_run.stdout

    # 6. Pure-source companion apps exist with ZERO binary blobs committed
    banned_suffixes = {".so", ".apk", ".img", ".zip", ".bin", ".o", ".a", ".pem", ".jks", ".dex", ".png"}
    for app_dir_name, req_files in (
        ("watch_photo_picker", ["AndroidManifest.xml", "build_apk.sh", "src/com/gwadvanced/photopicker/PhotoPickerActivity.java", "src/com/gwadvanced/photopicker/PhotoContentProvider.java"]),
        ("watch_key_siren", ["AndroidManifest.xml", "build_apk.sh", "src/com/gwadvanced/keyremap/DaemonClient.java", "src/com/gwadvanced/keyremap/MainActivity.java"]),
        ("watch_minimal_mode", ["AndroidManifest.xml", "build_apk.sh", "src/com/gwadvanced/minimalmode/MinimalClockActivity.java", "src/com/gwadvanced/minimalmode/PowerStateController.java"]),
    ):
        app_dir = PORT_DIR / "apps" / app_dir_name
        assert app_dir.is_dir(), f"Missing companion app dir: {app_dir}"
        for rf in req_files:
            assert (app_dir / rf).is_file(), f"Missing {rf} in {app_dir_name}"
        for p in app_dir.rglob("*"):
            if p.is_file():
                assert p.suffix.lower() not in banned_suffixes, f"Binary committed in {app_dir_name}: {p}"


def test_x3_oww261_a318_v044_overnight_power_and_sensor_gating(tmp_path: Path) -> None:
    """Verify v0.4.4 overnight battery optimizations & strict opt-in/auto-stop sensor gating via live host C++/C tests."""
    import shutil
    import subprocess

    gxx = shutil.which("g++")
    gcc = shutil.which("gcc")
    assert gxx is not None and gcc is not None

    # 1. Host C++17 execution test of DisplayOffWatcher (real Linux inotify O_TRUNC toggle) + evaluateBgSensorSchedule()
    dcc_path = BRIDGES_DIR / "dcc_stub" / "dccservice_stub.cpp"
    dcc_src = dcc_path.read_text(encoding="utf-8")
    watcher_start = dcc_src.index("static constexpr const char* kDisplayOffGuardPath")
    sched_end = dcc_src.index("// END GW_A319_HOST_TESTABLE_BG_SCHEDULER") + len("// END GW_A319_HOST_TESTABLE_BG_SCHEDULER")
    dcc_slice = dcc_src[watcher_start:sched_end]

    dcc_harness = tmp_path / "test_v044_dcc_power.cpp"
    dcc_harness.write_text(
        "#include <algorithm>\n#include <atomic>\n#include <cassert>\n#include <cstdint>\n#include <cstdio>\n"
        "#include <cstdlib>\n#include <cstring>\n#include <dlfcn.h>\n#include <fstream>\n#include <string>\n"
        "#include <fcntl.h>\n#include <poll.h>\n#include <sys/inotify.h>\n#include <unistd.h>\n\n"
        + dcc_slice
        + "\n\nint main() {\n"
        "    // 1a. DisplayOffWatcher must survive creation, repeated O_TRUNC in-place writes, and unlink/recreate,\n"
        "    //     dropping the /dev directory watch immediately once the direct file watch attaches.\n"
        "    const std::string guardPath = \"" + str(tmp_path / "display_off_guard") + "\";\n"
        "    unlink(guardPath.c_str());\n"
        "    DisplayOffWatcher watcher(guardPath.c_str());\n"
        "    assert(watcher.fd() >= 0);\n"
        "    assert(!watcher.hasFileWatch() && watcher.hasDirWatch());\n"
        "    auto writeGuard = [&](const char* v) {\n"
        "        std::ofstream ofs(guardPath, std::ios::trunc);\n"
        "        assert(ofs.good());\n"
        "        ofs << v;\n"
        "        ofs.flush();\n"
        "    };\n"
        "    auto waitEvent = [&]() -> bool {\n"
        "        struct pollfd pfd{watcher.fd(), POLLIN, 0};\n"
        "        return poll(&pfd, 1, 500) > 0 && (pfd.revents & POLLIN) != 0;\n"
        "    };\n"
        "    // Create guard file -> directory watch triggers, switches to direct file watch & drops dir watch.\n"
        "    writeGuard(\"1\\n\");\n"
        "    assert(waitEvent());\n"
        "    assert(watcher.drainAndRefresh());\n"
        "    assert(watcher.hasFileWatch() && !watcher.hasDirWatch());\n"
        "    // In-place O_TRUNC write (0\\n then 1\\n) MUST fire every single time!\n"
        "    writeGuard(\"0\\n\");\n"
        "    assert(waitEvent());\n"
        "    assert(watcher.drainAndRefresh());\n"
        "    writeGuard(\"1\\n\");\n"
        "    assert(waitEvent());\n"
        "    assert(watcher.drainAndRefresh());\n"
        "    // Unlink + recreate recovery\n"
        "    unlink(guardPath.c_str());\n"
        "    assert(waitEvent());\n"
        "    assert(watcher.drainAndRefresh());\n"
        "    assert(!watcher.hasFileWatch() && watcher.hasDirWatch());\n"
        "    writeGuard(\"0\\n\");\n"
        "    assert(waitEvent());\n"
        "    assert(watcher.drainAndRefresh());\n"
        "    assert(watcher.hasFileWatch() && !watcher.hasDirWatch());\n"
        "    unlink(guardPath.c_str());\n\n"
        "    // Native UX: isBgHealthProbesAllowed() defaults true (respects native 16129 switches, all default OFF)\n"
        "    // and supports global opt-out via persist.gw.bg_health_probes=0.\n"
        "    assert(isBgHealthProbesAllowed());\n"
        "    setenv(kPropBgHealthProbes, \"0\", 1);\n"
        "    assert(!isBgHealthProbesAllowed());\n"
        "    unsetenv(kPropBgHealthProbes);\n"
        "    assert(isBgHealthProbesAllowed());\n\n"
        "    // 1b. evaluateBgSensorSchedule(): default all-OFF -> zero probes, infinite sleep (nextWaitMs == -1).\n"
        "    BgSensorScheduleInput base{};\n"
        "    base.bootStartMs = 1000;\n"
        "    base.nowMs = 500000;\n"
        "    base.hasOffbody = true;\n"
        "    base.onWristState = 1u;\n"
        "    base.onWristSinceMs = 100000;\n"
        "    base.hasSkinTempSensor = true;\n"
        "    base.hasHrSensor = true;\n"
        "    auto outDef = evaluateBgSensorSchedule(base);\n"
        "    assert(outDef.startProbe == BgProbeKind::None);\n"
        "    assert(outDef.nextWaitMs == -1);\n\n"
        "    // 1c. Brief hand touch (< 60s dwell) even with ALL 4 switches enabled -> ZERO probes!\n"
        "    BgSensorScheduleInput brief = base;\n"
        "    brief.bgHrEnabled = true; brief.bgTempEnabled = true;\n"
        "    brief.bgStressEnabled = true; brief.bgSpo2Enabled = true;\n"
        "    brief.onWristSinceMs = brief.nowMs - 5000;  // hand placed for only 5s\n"
        "    auto outBrief = evaluateBgSensorSchedule(brief);\n"
        "    assert(outBrief.startProbe == BgProbeKind::None);\n"
        "    assert(outBrief.nextWaitMs >= 50000 && outBrief.nextWaitMs <= 60000);\n\n"
        "    // 1d. Off-wrist or missing offbody confirmation -> ZERO probes & infinite sleep!\n"
        "    BgSensorScheduleInput off = brief;\n"
        "    off.onWristState = 0u;\n"
        "    auto outOff = evaluateBgSensorSchedule(off);\n"
        "    assert(outOff.startProbe == BgProbeKind::None && outOff.nextWaitMs == -1);\n"
        "    BgSensorScheduleInput noOb = brief;\n"
        "    noOb.hasOffbody = false;\n"
        "    auto outNoOb = evaluateBgSensorSchedule(noOb);\n"
        "    assert(outNoOb.startProbe == BgProbeKind::None && outNoOb.nextWaitMs == -1);\n\n"
        "    // 1e. Sustained wear (>=60s) with all switches opted in -> strictly ONE probe at a time + optical stagger!\n"
        "    BgSensorScheduleInput worn = brief;\n"
        "    worn.onWristSinceMs = worn.nowMs - 120000;\n"
        "    auto out1 = evaluateBgSensorSchedule(worn);\n"
        "    assert(out1.startProbe == BgProbeKind::Temp);\n"
        "    worn.lastBgTempMs = worn.nowMs;\n"
        "    auto out2 = evaluateBgSensorSchedule(worn);\n"
        "    assert(out2.startProbe == BgProbeKind::Hr);\n"
        "    // After HR finishes, 2-min optical stagger prevents Stress/SpO2 from firing back-to-back!\n"
        "    worn.lastBgHrMs = worn.nowMs;\n"
        "    worn.lastBgOpticalDoneMs = worn.nowMs;\n"
        "    auto outStagger = evaluateBgSensorSchedule(worn);\n"
        "    assert(outStagger.startProbe == BgProbeKind::None);\n"
        "    assert(outStagger.nextWaitMs >= kBgOpticalStaggerMs - 1000);\n\n"
        "    // 1f. Nighttime screen-off pauses Stress probe (no unnecessary overnight HRV LEDs)!\n"
        "    BgSensorScheduleInput night = base;\n"
        "    night.bgStressEnabled = true;\n"
        "    night.displayOff = true;\n"
        "    night.nightOrSleep = true;\n"
        "    auto outNight = evaluateBgSensorSchedule(night);\n"
        "    assert(outNight.startProbe == BgProbeKind::None);\n"
        "    assert(outNight.nextWaitMs == 1800000LL);\n\n"
        "    // 1g. Foreground/ECG busy blocks ALL background probes.\n"
        "    BgSensorScheduleInput busy = worn;\n"
        "    busy.lastBgOpticalDoneMs = 0;\n"
        "    busy.fgBusy = true;\n"
        "    assert(evaluateBgSensorSchedule(busy).startProbe == BgProbeKind::None);\n"
        "    std::printf(\"[PASS] v0.4.4 DisplayOffWatcher + evaluateBgSensorSchedule OK\\n\");\n"
        "    return 0;\n"
        "}\n",
        encoding="utf-8",
    )
    dcc_exe = tmp_path / "test_v044_dcc_power"
    r1 = subprocess.run([gxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", str(dcc_harness), "-ldl", "-o", str(dcc_exe)], capture_output=True, text=True)
    assert r1.returncode == 0, f"dcc power host test compile failed:\n{r1.stderr}"
    r1_run = subprocess.run([str(dcc_exe)], capture_output=True, text=True, check=True)
    assert "[PASS] v0.4.4 DisplayOffWatcher + evaluateBgSensorSchedule OK" in r1_run.stdout

    # 2. Host C++17 execution test of health21_bridge_service HealthUpdateSchedule (15s/60s/300s) + dedup
    health_src = (BRIDGES_DIR / "health_bridge" / "health21_bridge_service.cpp").read_text(encoding="utf-8")
    h_start = health_src.index("// BEGIN GW_A319_HOST_TESTABLE_TELEMETRY")
    h_end = health_src.index("// END GW_A319_HOST_TESTABLE_TELEMETRY") + len("// END GW_A319_HOST_TESTABLE_TELEMETRY")
    h_slice = health_src[h_start:h_end]
    h_harness = tmp_path / "test_v044_health_sched.cpp"
    h_harness.write_text(
        "#include <algorithm>\n#include <cassert>\n#include <cerrno>\n#include <climits>\n"
        "#include <cstdint>\n#include <cstdio>\n#include <cstdlib>\n#include <cstring>\n#include <string>\n\n"
        + h_slice
        + "\n\nint main() {\n"
        "    HealthUpdateSchedule sched(10000);\n"
        "    assert(HealthUpdateSchedule::kPollOnlyFallbackMs == 15000);\n"
        "    assert(HealthUpdateSchedule::kFallbackMs == 60000);\n"
        "    assert(HealthUpdateSchedule::kScreenOffFallbackMs == 300000);\n"
        "    sched.setMode(false, false);\n"
        "    assert(sched.timeoutMs(10000, true) == 15000);   // poll-only fallback when netlink unavailable\n"
        "    sched.setMode(true, true);\n"
        "    assert(sched.timeoutMs(10000, true) == 60000);   // charging keeps 60s cadence even screen-off\n"
        "    sched.setMode(true, false);\n"
        "    assert(sched.timeoutMs(10000, false) == 60000);  // screen-on discharging: 60s\n"
        "    assert(sched.timeoutMs(10000, true) == 300000);  // screen-off discharging: 5m\n"
        "    sched.event(10050);\n"
        "    assert(sched.timeoutMs(10050, true) == 200);     // uevent wakes immediately after 250ms coalesce\n"
        "    sched.updated(10250);\n"
        "    assert(sched.timeoutMs(10250, true) == 300000);\n\n"
        "    HealthSnapshotSummary a{};\n"
        "    a.valid = true; a.batteryLevel = 88; a.batteryStatus = 3; a.batteryHealth = 2;\n"
        "    a.batteryVoltage = 4100; a.batteryTemperature = 280; a.batteryChargeCounter = 450000;\n"
        "    HealthSnapshotSummary b = a;\n"
        "    assert(healthTelemetryMateriallyChanged(HealthSnapshotSummary{}, a, 0, true));  // first publish\n"
        "    assert(!healthTelemetryMateriallyChanged(a, b, 300000, true));  // unchanged at 5m screen-off -> skip IPC!\n"
        "    assert(healthTelemetryMateriallyChanged(a, b, 600000, true));   // 10m screen-off heartbeat -> publish\n"
        "    assert(healthTelemetryMateriallyChanged(a, b, 120000, false));  // 2m screen-on heartbeat -> publish\n"
        "    b.batteryLevel = 87;\n"
        "    assert(healthTelemetryMateriallyChanged(a, b, 1000, true));     // level drop -> immediate publish\n"
        "    b = a; b.chargerWirelessOnline = true;\n"
        "    assert(healthTelemetryMateriallyChanged(a, b, 1000, true));     // wireless puck -> immediate publish\n"
        "    b = a; b.batteryTemperature = 285;\n"
        "    assert(healthTelemetryMateriallyChanged(a, b, 1000, true));     // +0.5C -> publish\n"
        "    std::printf(\"[PASS] v0.4.4 HealthUpdateSchedule + dedup OK\\n\");\n"
        "    return 0;\n"
        "}\n",
        encoding="utf-8",
    )
    h_exe = tmp_path / "test_v044_health_sched"
    r2 = subprocess.run([gxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", str(h_harness), "-o", str(h_exe)], capture_output=True, text=True)
    assert r2.returncode == 0, f"health schedule host test compile failed:\n{r2.stderr}"
    r2_run = subprocess.run([str(h_exe)], capture_output=True, text=True, check=True)
    assert "[PASS] v0.4.4 HealthUpdateSchedule + dedup OK" in r2_run.stdout

    # 3. Host C11 execution test of libbluetooth_shim.c two-phase low-power BLE advertising profile
    bt_src = (PORT_DIR / "shims" / "libbluetooth_shim.c").read_text(encoding="utf-8")
    b_start = bt_src.index("/* BEGIN GW_A319_HOST_TESTABLE_BLE_ADV_PROFILE */")
    b_end = bt_src.index("/* END GW_A319_HOST_TESTABLE_BLE_ADV_PROFILE */") + len("/* END GW_A319_HOST_TESTABLE_BLE_ADV_PROFILE */")
    b_slice = bt_src[b_start:b_end]
    b_harness = tmp_path / "test_v044_ble_adv.c"
    b_harness.write_text(
        "#include <assert.h>\n#include <stddef.h>\n#include <stdint.h>\n#include <stdio.h>\n\n"
        + b_slice
        + "\n\nint main(void) {\n"
        "    gw_bb15_adv_profile_t fast = gw_choose_bb15_adv_profile(0, 0);\n"
        "    assert(!fast.is_low_power && fast.min_interval == 160u && fast.max_interval == 210u && fast.tx_power == 1 && fast.duration_10ms == 6000u);\n"
        "    gw_bb15_adv_profile_t after_to = gw_choose_bb15_adv_profile(0, 1);\n"
        "    assert(after_to.is_low_power && after_to.min_interval == 1364u && after_to.max_interval == 1364u && after_to.tx_power == 0 && after_to.duration_10ms == 0u);\n"
        "    gw_bb15_adv_profile_t scr_off = gw_choose_bb15_adv_profile(1, 0);\n"
        "    assert(scr_off.is_low_power && scr_off.min_interval == 1364u && scr_off.max_interval == 1364u && scr_off.tx_power == 0 && scr_off.duration_10ms == 0u);\n"
        "    printf(\"[PASS] v0.4.4 BLE two-phase adv profile OK\\n\");\n"
        "    return 0;\n"
        "}\n",
        encoding="utf-8",
    )
    b_exe = tmp_path / "test_v044_ble_adv"
    r3 = subprocess.run([gcc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", str(b_harness), "-o", str(b_exe)], capture_output=True, text=True)
    assert r3.returncode == 0, f"ble adv host test compile failed:\n{r3.stderr}"
    r3_run = subprocess.run([str(b_exe)], capture_output=True, text=True, check=True)
    assert "[PASS] v0.4.4 BLE two-phase adv profile OK" in r3_run.stdout

    # 4. Host C++17 execution test of nfc_nci_jni_bridge.cpp screen-off RF discovery pause & resume
    nfc_inc = tmp_path / "nfc_v044_inc"
    (nfc_inc / "log").mkdir(parents=True, exist_ok=True)
    (nfc_inc / "log" / "log.h").write_text(
        "#pragma once\n#define ALOGV(...) do {} while (0)\n#define ALOGD(...) do {} while (0)\n"
        "#define ALOGI(...) do {} while (0)\n#define ALOGW(...) do {} while (0)\n#define ALOGE(...) do {} while (0)\n",
        encoding="utf-8",
    )
    (nfc_inc / "jni.h").write_text(
        "#pragma once\n#include <cstdint>\n#include <cstddef>\n"
        "typedef uint8_t jboolean; typedef int8_t jbyte; typedef int32_t jint; typedef int64_t jlong; typedef int32_t jsize;\n"
        "#define JNI_FALSE 0\n#define JNI_TRUE 1\n#define JNI_OK 0\n#define JNI_ERR (-1)\n#define JNI_EDETACHED (-2)\n"
        "#define JNI_VERSION_1_6 0x00010006\n#define JNIEXPORT\n#define JNICALL\n"
        "struct _jobject {}; typedef _jobject* jobject; struct _jclass : _jobject {}; typedef _jclass* jclass;\n"
        "struct _jstring : _jobject {}; typedef _jstring* jstring; struct _jarray : _jobject {}; typedef _jarray* jarray;\n"
        "struct _jbyteArray : _jarray {}; typedef _jbyteArray* jbyteArray; struct _jintArray : _jarray {}; typedef _jintArray* jintArray;\n"
        "struct _jobjectArray : _jarray {}; typedef _jobjectArray* jobjectArray;\n"
        "typedef struct _jfieldID* jfieldID; typedef struct _jmethodID* jmethodID;\n"
        "typedef struct { const char* name; const char* signature; void* fnPtr; } JNINativeMethod;\n"
        "struct JNIEnv_; typedef JNIEnv_ JNIEnv; struct JavaVM_; typedef JavaVM_ JavaVM;\n"
        "struct JNINativeInterface_ {\n"
        "  jclass (*FindClass)(JNIEnv*, const char*); jint (*RegisterNatives)(JNIEnv*, jclass, const JNINativeMethod*, jint);\n"
        "  jboolean (*ExceptionCheck)(JNIEnv*); void (*ExceptionClear)(JNIEnv*); void (*DeleteLocalRef)(JNIEnv*, jobject);\n"
        "  jclass (*GetObjectClass)(JNIEnv*, jobject); jobject (*NewGlobalRef)(JNIEnv*, jobject); void (*DeleteGlobalRef)(JNIEnv*, jobject);\n"
        "  jmethodID (*GetMethodID)(JNIEnv*, jclass, const char*, const char*); jfieldID (*GetFieldID)(JNIEnv*, jclass, const char*, const char*);\n"
        "  jint (*GetIntField)(JNIEnv*, jobject, jfieldID); void (*SetIntField)(JNIEnv*, jobject, jfieldID, jint);\n"
        "  jint (*GetArrayLength)(JNIEnv*, jarray); void (*GetByteArrayRegion)(JNIEnv*, jbyteArray, jsize, jsize, jbyte*);\n"
        "  jbyteArray (*NewByteArray)(JNIEnv*, jsize); void (*SetByteArrayRegion)(JNIEnv*, jbyteArray, jsize, jsize, const jbyte*);\n"
        "  jintArray (*NewIntArray)(JNIEnv*, jsize); void (*SetIntArrayRegion)(JNIEnv*, jintArray, jsize, jsize, const jint*);\n"
        "  jobject (*NewObject)(JNIEnv*, jclass, jmethodID, ...); void (*CallVoidMethod)(JNIEnv*, jobject, jmethodID, ...);\n"
        "  const char* (*GetStringUTFChars)(JNIEnv*, jstring, jboolean*); void (*ReleaseStringUTFChars)(JNIEnv*, jstring, const char*);\n"
        "};\n"
        "struct JNIEnv_ {\n"
        "  const JNINativeInterface_* f;\n"
        "  jclass FindClass(const char* n) { return f->FindClass(this, n); }\n"
        "  jint RegisterNatives(jclass c, const JNINativeMethod* m, jint k) { return f->RegisterNatives(this, c, m, k); }\n"
        "  jboolean ExceptionCheck() { return f->ExceptionCheck(this); } void ExceptionClear() { f->ExceptionClear(this); }\n"
        "  void DeleteLocalRef(jobject o) { f->DeleteLocalRef(this, o); }\n"
        "  jclass GetObjectClass(jobject o) { return f->GetObjectClass(this, o); }\n"
        "  jobject NewGlobalRef(jobject o) { return f->NewGlobalRef(this, o); } void DeleteGlobalRef(jobject o) { f->DeleteGlobalRef(this, o); }\n"
        "  jmethodID GetMethodID(jclass c, const char* n, const char* s) { return f->GetMethodID(this, c, n, s); }\n"
        "  jfieldID GetFieldID(jclass c, const char* n, const char* s) { return f->GetFieldID(this, c, n, s); }\n"
        "  jint GetIntField(jobject o, jfieldID id) { return f->GetIntField(this, o, id); }\n"
        "  void SetIntField(jobject o, jfieldID id, jint v) { f->SetIntField(this, o, id, v); }\n"
        "  void SetLongField(jobject, jfieldID, jlong) {}\n"
        "  void SetObjectField(jobject, jfieldID, jobject) {}\n"
        "  jint GetArrayLength(jarray a) { return f->GetArrayLength ? f->GetArrayLength(this, a) : 0; }\n"
        "  void GetByteArrayRegion(jbyteArray a, jsize s, jsize l, jbyte* b) { if (f->GetByteArrayRegion) f->GetByteArrayRegion(this, a, s, l, b); }\n"
        "  jbyteArray NewByteArray(jsize l) { return f->NewByteArray ? f->NewByteArray(this, l) : nullptr; }\n"
        "  void SetByteArrayRegion(jbyteArray a, jsize s, jsize l, const jbyte* b) { if (f->SetByteArrayRegion) f->SetByteArrayRegion(this, a, s, l, b); }\n"
        "  jintArray NewIntArray(jsize l) { return f->NewIntArray ? f->NewIntArray(this, l) : nullptr; }\n"
        "  void SetIntArrayRegion(jintArray a, jsize s, jsize l, const jint* b) { if (f->SetIntArrayRegion) f->SetIntArrayRegion(this, a, s, l, b); }\n"
        "  jobjectArray NewObjectArray(jsize, jclass, jobject) { return nullptr; }\n"
        "  void SetObjectArrayElement(jobjectArray, jsize, jobject) {}\n"
        "  jstring NewStringUTF(const char*) { return nullptr; }\n"
        "  template<typename... A> jobject NewObject(jclass c, jmethodID m, A...) { return f->NewObject ? f->NewObject(this, c, m) : nullptr; }\n"
        "  template<typename... A> void CallVoidMethod(jobject o, jmethodID m, A...) { if (f->CallVoidMethod) f->CallVoidMethod(this, o, m); }\n"
        "  const char* GetStringUTFChars(jstring s, jboolean* c) { return f->GetStringUTFChars ? f->GetStringUTFChars(this, s, c) : \"\"; }\n"
        "  void ReleaseStringUTFChars(jstring s, const char* c) { if (f->ReleaseStringUTFChars) f->ReleaseStringUTFChars(this, s, c); }\n"
        "};\n"
        "struct JNIInvokeInterface_ { jint (*GetEnv)(JavaVM*, void**, jint); jint (*AttachCurrentThread)(JavaVM*, void**, void*); jint (*DetachCurrentThread)(JavaVM*); };\n"
        "struct JavaVM_ {\n"
        "  const JNIInvokeInterface_* f;\n"
        "  jint GetEnv(void** p, jint v) { return f->GetEnv(this, p, v); }\n"
        "  jint AttachCurrentThread(void** p, void* a) { return f->AttachCurrentThread ? f->AttachCurrentThread(this, p, a) : JNI_OK; }\n"
        "  jint DetachCurrentThread() { return f->DetachCurrentThread ? f->DetachCurrentThread(this) : JNI_OK; }\n"
        "};\n"
        "extern \"C\" jint JNI_OnLoad(JavaVM* vm, void* reserved);\n",
        encoding="utf-8",
    )
    nfc_driver = tmp_path / "test_v044_nfc_screen.cpp"
    nfc_driver.write_text(
        "#include <jni.h>\n#include <cassert>\n#include <cstdint>\n#include <cstdio>\n#include <map>\n#include <string>\n#include <vector>\n"
        "struct tHAL_NFC_ENTRY {}; struct tNFA_DM_CBACK_DATA { uint8_t status; }; struct tNFA_CONN_EVT_DATA { uint8_t status; }; struct tNFA_EE_CBACK_DATA { uint8_t status; }; struct tNFA_EE_INFO {};\n"
        "typedef void (*tNFA_DM_CBACK)(uint8_t, tNFA_DM_CBACK_DATA*);\n"
        "typedef void (*tNFA_CONN_CBACK)(uint8_t, tNFA_CONN_EVT_DATA*);\n"
        "typedef void (*tNFA_EE_CBACK)(uint8_t, tNFA_EE_CBACK_DATA*);\n"
        "class NfcAdaptation { public: static NfcAdaptation& GetInstance(); void Initialize(); void Finalize(); tHAL_NFC_ENTRY* GetHalEntryFuncs(); void FactoryReset(); void DeviceShutdown(); };\n"
        "static tHAL_NFC_ENTRY gHal{};\n"
        "NfcAdaptation& NfcAdaptation::GetInstance() { static NfcAdaptation a; return a; }\n"
        "void NfcAdaptation::Initialize() {} void NfcAdaptation::Finalize() {} tHAL_NFC_ENTRY* NfcAdaptation::GetHalEntryFuncs() { return &gHal; } void NfcAdaptation::FactoryReset() {} void NfcAdaptation::DeviceShutdown() {}\n"
        "static tNFA_DM_CBACK gDmCb = nullptr; static tNFA_CONN_CBACK gConnCb = nullptr; static tNFA_EE_CBACK gEeCb = nullptr;\n"
        "static std::vector<std::string> gLog;\n"
        "void NFA_Init(tHAL_NFC_ENTRY*) {}\n"
        "uint8_t NFA_Enable(tNFA_DM_CBACK dm, tNFA_CONN_CBACK conn) { gDmCb = dm; gConnCb = conn; tNFA_DM_CBACK_DATA d{0}; dm(0, &d); return 0; }\n"
        "uint8_t NFA_Disable(bool) { if (gDmCb) { tNFA_DM_CBACK_DATA d{0}; gDmCb(1, &d); } return 0; }\n"
        "uint8_t NFA_EeRegister(tNFA_EE_CBACK cb) { gEeCb = cb; tNFA_EE_CBACK_DATA d{0}; cb(2, &d); return 0; }\n"
        "uint8_t NFA_EeDeregister(tNFA_EE_CBACK) { return 0; }\n"
        "uint8_t NFA_EeGetInfo(uint8_t* n, tNFA_EE_INFO*) { if (n) *n = 0; return 0; }\n"
        "uint8_t NFA_EeUpdateNow() { if (gEeCb) { tNFA_EE_CBACK_DATA d{0}; gEeCb(16, &d); } return 0; }\n"
        "uint8_t NFA_EeAddAidRouting(uint16_t, uint8_t, uint8_t*, uint8_t, uint8_t) { return 0; }\n"
        "uint8_t NFA_EeRemoveAidRouting(uint8_t, uint8_t*) { return 0; }\n"
        "uint8_t NFA_EeSetDefaultTechRouting(uint16_t, uint16_t, uint16_t, uint16_t, uint16_t, uint16_t, uint16_t) { return 0; }\n"
        "uint8_t NFA_EeClearDefaultTechRouting(uint16_t, uint16_t) { return 0; }\n"
        "uint8_t NFA_EeSetDefaultProtoRouting(uint16_t, uint8_t, uint8_t, uint8_t, uint8_t, uint8_t, uint8_t) { return 0; }\n"
        "uint8_t NFA_EeClearDefaultProtoRouting(uint16_t, uint8_t) { return 0; }\n"
        "uint8_t NFA_EnablePolling(uint16_t) { gLog.push_back(\"ENABLE_POLL\"); if (gConnCb) { tNFA_CONN_EVT_DATA d{0}; gConnCb(0, &d); } return 0; }\n"
        "uint8_t NFA_DisablePolling() { gLog.push_back(\"DISABLE_POLL\"); if (gConnCb) { tNFA_CONN_EVT_DATA d{0}; gConnCb(1, &d); } return 0; }\n"
        "uint8_t NFA_EnableListening() { return 0; } uint8_t NFA_DisableListening() { return 0; }\n"
        "uint8_t NFA_StartRfDiscovery() { gLog.push_back(\"START_DISC\"); if (gConnCb) { tNFA_CONN_EVT_DATA d{0}; gConnCb(30, &d); } return 0; }\n"
        "uint8_t NFA_StopRfDiscovery() { gLog.push_back(\"STOP_DISC\"); if (gConnCb) { tNFA_CONN_EVT_DATA d{0}; gConnCb(31, &d); } return 0; }\n"
        "uint8_t NFA_Select(uint8_t, uint8_t, uint8_t) { return 0; } uint8_t NFA_Deactivate(bool) { return 0; }\n"
        "uint8_t NFA_SendRawFrame(uint8_t*, uint16_t, uint16_t) { return 0; } uint8_t NFA_GetNCIVersion() { return 0x20; }\n"
        "uint16_t NFA_GetAidTableSize() { return 1024; } uint16_t NFA_GetRemainingAidTableSize() { return 1024; }\n"
        "uint8_t NFA_SetPowerSubStateForScreenState(uint8_t st) { gLog.push_back(\"PWR_\" + std::to_string(st)); return 0; }\n"
        "uint8_t NFA_RwDetectNDef() { return 0; } uint8_t NFA_RwReadNDef() { return 0; } uint8_t NFA_RwWriteNDef(uint8_t*, uint32_t) { return 0; }\n"
        "uint8_t NFA_RwPresenceCheck(uint8_t) { return 0; } uint8_t NFA_RwFormatTag() { return 0; } uint8_t NFA_RwSetTagReadOnly(bool) { return 0; }\n"
        "uint8_t NFA_EeAddSystemCodeRouting(uint16_t, uint16_t, uint8_t) { return 0; } uint8_t NFA_EeRemoveSystemCodeRouting(uint16_t) { return 0; }\n"
        "uint8_t NFA_EeAddT4tNfceeRouting(uint16_t, uint8_t, uint8_t, uint8_t, uint8_t, uint8_t, uint8_t) { return 0; } uint8_t NFA_EeClearT4tNfceeRouting(uint16_t) { return 0; }\n"
        "static std::map<std::string, std::map<std::string, void*>> gReg; static std::vector<std::string> gCls;\n"
        "static jclass mFind(JNIEnv*, const char* n) { gCls.emplace_back(n); return reinterpret_cast<jclass>(static_cast<uintptr_t>(gCls.size())); }\n"
        "static jint mReg(JNIEnv*, jclass c, const JNINativeMethod* m, jint n) { const auto& cn = gCls.at(reinterpret_cast<uintptr_t>(c) - 1u); for (jint i = 0; i < n; ++i) gReg[cn][std::string(m[i].name) + m[i].signature] = m[i].fnPtr; return JNI_OK; }\n"
        "static jboolean mEx(JNIEnv*) { return JNI_FALSE; } static void mClr(JNIEnv*) {} static void mDel(JNIEnv*, jobject) {}\n"
        "static jclass mCls(JNIEnv*, jobject) { return reinterpret_cast<jclass>(1); } static jobject mNewG(JNIEnv*, jobject o) { return o; }\n"
        "static jmethodID mMid(JNIEnv*, jclass, const char*, const char*) { return reinterpret_cast<jmethodID>(1); }\n"
        "static jfieldID mFid(JNIEnv*, jclass, const char*, const char*) { return reinterpret_cast<jfieldID>(1); }\n"
        "static jint mGetI(JNIEnv*, jobject, jfieldID) { return 0; } static void mSetI(JNIEnv*, jobject, jfieldID, jint) {} static void mCall(JNIEnv*, jobject, jmethodID, ...) {}\n"
        "static JNINativeInterface_ gEF{}; static JNIEnv_ gE{&gEF};\n"
        "static jint mGetEnv(JavaVM*, void** p, jint) { *p = &gE; return JNI_OK; }\n"
        "static JNIInvokeInterface_ gVF{mGetEnv, nullptr, nullptr}; static JavaVM_ gV{&gVF};\n"
        "int main() {\n"
        "    gEF.FindClass = mFind; gEF.RegisterNatives = mReg; gEF.ExceptionCheck = mEx; gEF.ExceptionClear = mClr;\n"
        "    gEF.DeleteLocalRef = mDel; gEF.GetObjectClass = mCls; gEF.NewGlobalRef = mNewG; gEF.DeleteGlobalRef = mDel;\n"
        "    gEF.GetMethodID = mMid; gEF.GetFieldID = mFid; gEF.GetIntField = mGetI; gEF.SetIntField = mSetI; gEF.CallVoidMethod = mCall;\n"
        "    assert(JNI_OnLoad(&gV, nullptr) == JNI_VERSION_1_6);\n"
        "    auto& mgr = gReg[\"com/android/nfc/dhimpl/NativeNfcManager\"];\n"
        "    using InitFn = jboolean (*)(JNIEnv*, jobject);\n"
        "    using EnDiscFn = void (*)(JNIEnv*, jobject, jint, jboolean, jboolean, jboolean, jboolean, jboolean);\n"
        "    using DisDiscFn = void (*)(JNIEnv*, jobject);\n"
        "    using ScrFn = void (*)(JNIEnv*, jobject, jint);\n"
        "    assert(reinterpret_cast<InitFn>(mgr[\"doInitialize()Z\"])(&gE, nullptr) == JNI_TRUE);\n"
        "    // Case A (v0.4.5): HCE / Card Emulation enabled (enableHostRouting=1, enableReaderMode=0):\n"
        "    // Screen OFF must disable active 13.56MHz polling while keeping passive listen-only discovery active!\n"
        "    reinterpret_cast<EnDiscFn>(mgr[\"doEnableDiscovery(IZZZZZ)V\"])(&gE, nullptr, 0x0F, 0, 0, 1, 0, 0);\n"
        "    gLog.clear();\n"
        "    reinterpret_cast<ScrFn>(mgr[\"doSetScreenState(I)V\"])(&gE, nullptr, 0x02);\n"
        "    assert(gLog.size() == 4u && gLog[0] == \"STOP_DISC\" && gLog[1] == \"DISABLE_POLL\" &&\n"
        "           gLog[2] == \"START_DISC\" && gLog[3] == \"PWR_3\");\n"
        "    gLog.clear();\n"
        "    // Screen ON_UNLOCKED (0x08) restores active polling cleanly!\n"
        "    reinterpret_cast<ScrFn>(mgr[\"doSetScreenState(I)V\"])(&gE, nullptr, 0x08);\n"
        "    assert(gLog.size() == 4u && gLog[0] == \"PWR_0\" && gLog[1] == \"STOP_DISC\" &&\n"
        "           gLog[2] == \"ENABLE_POLL\" && gLog[3] == \"START_DISC\");\n"
        "    // Case B: Reader-only mode (enableReaderMode=1, enableHostRouting=0):\n"
        "    // Screen OFF stops full RF discovery BEFORE setting power sub-state 3!\n"
        "    reinterpret_cast<DisDiscFn>(mgr[\"disableDiscovery()V\"])(&gE, nullptr);\n"
        "    reinterpret_cast<EnDiscFn>(mgr[\"doEnableDiscovery(IZZZZZ)V\"])(&gE, nullptr, 0x0F, 0, 1, 0, 0, 0);\n"
        "    gLog.clear();\n"
        "    reinterpret_cast<ScrFn>(mgr[\"doSetScreenState(I)V\"])(&gE, nullptr, 0x02);\n"
        "    assert(gLog.size() == 2u && gLog[0] == \"STOP_DISC\" && gLog[1] == \"PWR_3\");\n"
        "    gLog.clear();\n"
        "    reinterpret_cast<ScrFn>(mgr[\"doSetScreenState(I)V\"])(&gE, nullptr, 0x08);\n"
        "    assert(gLog.size() == 2u && gLog[0] == \"PWR_0\" && gLog[1] == \"START_DISC\");\n"
        "    std::printf(\"[PASS] v0.4.4 NFC screen-off RF discovery pause/resume OK\\n\");\n"
        "    return 0;\n"
        "}\n",
        encoding="utf-8",
    )
    nfc_exe = tmp_path / "test_v044_nfc_screen"
    nfc_src_path = (BRIDGES_DIR / "nfc_bridge" / "nfc_nci_jni_bridge.cpp").resolve()
    r4 = subprocess.run(
        [gxx, "-std=c++17", "-Wall", "-Wextra", "-Wno-unused-parameter", "-DGW_NFC_JNI_HOST_TEST",
         f"-I{nfc_inc}", str(nfc_src_path), str(nfc_driver), "-lpthread", "-o", str(nfc_exe)],
        capture_output=True, text=True,
    )
    assert r4.returncode == 0, f"nfc screen-off host test compile failed:\n{r4.stderr}"
    r4_run = subprocess.run([str(nfc_exe)], capture_output=True, text=True, check=True)
    assert "[PASS] v0.4.4 NFC screen-off RF discovery pause/resume OK" in r4_run.stdout

    # 5. Host C++17 execution test of sensors21_bridge_service:
    #    - internal Samsung bio raw sensor filter + 120s/300s virtual watchdog
    #    - 60s Checkup ECG + PPG/PWV 250 Hz lockstep simulation verified against exact X3 HeyResearch PwvDataBuilder.q/s/t/n
    sens_src = (BRIDGES_DIR / "sensors_bridge" / "sensors21_bridge_service.cpp").read_text(encoding="utf-8")
    sf_start = sens_src.index("// BEGIN GW_V044_HOST_TESTABLE_SENSOR_FILTER")
    sf_end = sens_src.index("// END GW_V044_HOST_TESTABLE_SENSOR_FILTER", sf_start) + len("// END GW_V044_HOST_TESTABLE_SENSOR_FILTER")
    sf_src = sens_src[sf_start:sf_end]
    pwv_start = sens_src.index("struct SamsungEcgStreamState {")
    pwv_end = sens_src.index("static void convertHidlEventToAidl(", pwv_start)
    pwv_src = sens_src[pwv_start:pwv_end]

    sens_harness = tmp_path / "test_v044_sensors_pwv.cpp"
    sens_harness.write_text(
        "#include <cassert>\n#include <cmath>\n#include <cstdint>\n#include <cstdio>\n"
        "#include <cstring>\n#include <fcntl.h>\n#include <string>\n#include <unistd.h>\n#include <vector>\n\n"
        "namespace V2_1 {\n"
        "enum class SensorType : int32_t {};\n"
        "struct EventPayload { float data[16]; };\n"
        "struct Event { int64_t timestamp = 0; int32_t sensorHandle = 0; SensorType sensorType{}; EventPayload u{}; };\n"
        "}\n"
        "constexpr int32_t kSamsungEcgSensorType = 69669;\n"
        "constexpr int32_t kOppoEcgSensorType = 69812;\n"
        "constexpr int32_t kOppoPpgRawG0SensorType = 69801;\n"
        "constexpr int32_t kOppoPpgRawIr0SensorType = 69803;\n"
        "constexpr int32_t kOppoPpgRawR0SensorType = 69806;\n"
        "constexpr int32_t kVirtualOppoEcgHandle = 0x4f570001;\n"
        "constexpr int32_t kVirtualOppoPpgG0Handle = 0x4f570002;\n"
        "constexpr int32_t kVirtualOppoPpgIr0Handle = 0x4f570003;\n"
        "constexpr int32_t kVirtualOppoPpgR0Handle = 0x4f570004;\n"
        "constexpr double kSamsungEcgMvPerLsb = 0.000266142;\n"
        "constexpr double kOppoEcgUvPerLsb = 0.21457672119 * 1.05;\n"
        "constexpr double kOppoEcgCountsPerMv = 1000.0 / kOppoEcgUvPerLsb;\n"
        "constexpr int64_t kEcgStartupRailRawThreshold = 950000LL;\n"
        "constexpr uint32_t kEcgMaxStartupGuardPackets = 10u;\n"
        "static inline void writeRawU32AsFloat(float* dst, uint32_t val) { std::memcpy(dst, &val, sizeof(uint32_t)); }\n"
        "static inline uint32_t readRawU32FromFloat(float f) { uint32_t u = 0; std::memcpy(&u, &f, sizeof(u)); return u; }\n"
        "static inline int32_t readLeInt32(const uint8_t* p) {\n"
        "    uint32_t u = static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |\n"
        "                 (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);\n"
        "    return static_cast<int32_t>(u);\n"
        "}\n"
        "static void writeLe32(uint8_t* p, int32_t v) {\n"
        "    uint32_t u = static_cast<uint32_t>(v);\n"
        "    p[0] = static_cast<uint8_t>(u & 0xFFu); p[1] = static_cast<uint8_t>((u >> 8) & 0xFFu);\n"
        "    p[2] = static_cast<uint8_t>((u >> 16) & 0xFFu); p[3] = static_cast<uint8_t>((u >> 24) & 0xFFu);\n"
        "}\n\n"
        + sf_src + "\n\n"
        + pwv_src + "\n\n"
        "int main() {\n"
        "    // 5a. Bio raw sensor filter + 120s/300s virtual watchdog\n"
        "    assert(isInternalSamsungBioRawSensor(69669, \"com.samsung.sensor.ecg\"));\n"
        "    assert(isInternalSamsungBioRawSensor(65590, \"com.samsung.sensor.hr_raw\"));\n"
        "    assert(isInternalSamsungBioRawSensor(65591, \"com.samsung.sensor.ppg\"));\n"
        "    assert(isInternalSamsungBioRawSensor(65592, \"com.samsung.sensor.bia\"));\n"
        "    assert(isInternalSamsungBioRawSensor(65593, \"com.samsung.sensor.eda\"));\n"
        "    assert(isInternalSamsungBioRawSensor(65594, \"com.samsung.sensor.mfm\"));\n"
        "    assert(!isInternalSamsungBioRawSensor(21, \"android.sensor.heart_rate\"));\n"
        "    assert(!isInternalSamsungBioRawSensor(34, \"android.sensor.low_latency_offbody_detect\"));\n"
        "    assert(!isInternalSamsungBioRawSensor(69686, \"com.samsung.sensor.skin_temp\"));\n"
        "    assert(shouldAutoShutoffVirtualSensor(true, 1000LL, kVirtualBioSensorMaxDurationNs));\n"
        "    assert(!shouldAutoShutoffVirtualSensor(false, 95LL * 1000000000LL, kVirtualBioSensorMaxDurationNs));\n"
        "    assert(shouldAutoShutoffVirtualSensor(false, 121LL * 1000000000LL, kVirtualBioSensorMaxDurationNs));\n\n"
        "    // 5b. 60s Checkup ECG + PPG/PWV 250 Hz lockstep verified against X3 HeyResearch PwvDataBuilder.q/s/t/n\n"
        "    SamsungEcgStreamState st;\n"
        "    std::vector<V2_1::Event> evs;\n"
        "    uint8_t pkt[128] = {};\n"
        "    // Lead-off packet: ZERO PPG emitted\n"
        "    pkt[58] = 1; writeLe32(pkt + 64, 500000);\n"
        "    translateSamsungEcgPacketToOppo(pkt, 1000000000LL, &st, &evs);\n"
        "    extractEmbeddedPpgFromSamsungEcgPacket(pkt, 1000000000LL, true, true, true, &st, &evs);\n"
        "    assert(evs.size() == 1u && evs[0].sensorHandle == kVirtualOppoEcgHandle);\n"
        "    // Lead-on packet with all-zero PPG words: ZERO fabricated PPG emitted\n"
        "    evs.clear(); std::memset(pkt, 0, sizeof(pkt));\n"
        "    pkt[58] = 0; pkt[61] = 1; writeLe32(pkt + 116, 1000);\n"
        "    for (int i = 0; i < 10; ++i) writeLe32(pkt + 16 + i * 4, 1000 + i * 50);\n"
        "    translateSamsungEcgPacketToOppo(pkt, 2000000000LL, &st, &evs);\n"
        "    extractEmbeddedPpgFromSamsungEcgPacket(pkt, 2000000000LL, true, true, false, &st, &evs);\n"
        "    for (const auto& e : evs) assert(e.sensorHandle == kVirtualOppoEcgHandle);\n\n"
        "    // Fresh session with real non-zero embedded PPG words across 2 packets (10 synchronized 250 Hz samples)\n"
        "    st.reset(); st.frameSeq = 0u;\n"
        "    std::vector<uint32_t> ecgFrames, g0Frames, ir0Frames;\n"
        "    bool pwvLeadOn = false;\n"
        "    auto feedPacket = [&](int64_t tsNs, int32_t g0, int32_t ir0, int32_t g1, int32_t ir1) {\n"
        "        std::memset(pkt, 0, sizeof(pkt));\n"
        "        pkt[58] = 0; pkt[61] = 1; writeLe32(pkt + 116, 1000);\n"
        "        for (int i = 0; i < 10; ++i) writeLe32(pkt + 16 + i * 4, 1000 + (i + 1) * 40);\n"
        "        // Exact Samsung ECGHandler v1 offsets: pkt[64]=IR0, pkt[72]=G0, pkt[76]=IR1, pkt[84]=G1\n"
        "        writeLe32(pkt + 64, ir0); writeLe32(pkt + 72, g0);\n"
        "        writeLe32(pkt + 76, ir1); writeLe32(pkt + 84, g1);\n"
        "        evs.clear();\n"
        "        translateSamsungEcgPacketToOppo(pkt, tsNs, &st, &evs);\n"
        "        extractEmbeddedPpgFromSamsungEcgPacket(pkt, tsNs, true, true, false, &st, &evs);\n"
        "        for (const auto& e : evs) {\n"
        "            if (e.sensorHandle == kVirtualOppoEcgHandle) {\n"
        "                if (!pwvLeadOn && e.u.data[1] == 1.0f) { pwvLeadOn = true; continue; }\n"
        "                const int sz = static_cast<int>(e.u.data[2]);\n"
        "                const uint32_t fr = readRawU32FromFloat(e.u.data[7]);\n"
        "                for (int k = 0; k < sz; ++k) ecgFrames.push_back(fr + static_cast<uint32_t>(k));\n"
        "            } else if (e.sensorHandle == kVirtualOppoPpgG0Handle && pwvLeadOn) {\n"
        "                // Exact PwvDataBuilder.s(): skips values[0], reads pd1..pd4 in values[1..4], frame at values[11]\n"
        "                assert(e.u.data[1] > 0.0f && e.u.data[1] <= 8388607.0f);\n"
        "                assert(e.u.data[5] == 4.0f);\n"
        "                g0Frames.push_back(readRawU32FromFloat(e.u.data[11]));\n"
        "            } else if (e.sensorHandle == kVirtualOppoPpgIr0Handle && pwvLeadOn) {\n"
        "                // Exact PwvDataBuilder.t(): skip = (int)values[5], skips skip floats + 1 int, then reads frame!\n"
        "                const int skip = static_cast<int>(e.u.data[5]);\n"
        "                assert(skip == 4);\n"
        "                const int frameIdxSlot = 6 + skip + 1;\n"
        "                assert(frameIdxSlot == 11);\n"
        "                assert(e.u.data[1] > 0.0f && e.u.data[1] <= 8388607.0f);\n"
        "                ir0Frames.push_back(readRawU32FromFloat(e.u.data[frameIdxSlot]));\n"
        "            }\n"
        "        }\n"
        "    };\n"
        "    feedPacket(3000000000LL, 410000, 520000, 412000, 522000);\n"
        "    feedPacket(3020000000LL, 414000, 524000, 416000, 526000);\n"
        "    assert(pwvLeadOn && ecgFrames.size() == 10u && g0Frames.size() == 10u && ir0Frames.size() == 10u);\n"
        "    for (size_t i = 0; i < 10u; ++i) {\n"
        "        assert(ecgFrames[i] == static_cast<uint32_t>(i));\n"
        "        assert(g0Frames[i] == ecgFrames[i] && ir0Frames[i] == ecgFrames[i]);\n"
        "    }\n"
        "    std::printf(\"[PASS] v0.4.4 sensors21 bio-filter + 60s-Checkup PWV 250Hz lockstep OK\\n\");\n"
        "    return 0;\n"
        "}\n",
        encoding="utf-8",
    )
    sens_exe = tmp_path / "test_v044_sensors_pwv"
    r5 = subprocess.run(
        [gxx, "-std=c++17", "-Wall", "-Wextra", "-Wno-unused-function", "-Werror", str(sens_harness), "-o", str(sens_exe)],
        capture_output=True, text=True,
    )
    assert r5.returncode == 0, f"sensors21 pwv host test compile failed:\n{r5.stderr}"
    r5_run = subprocess.run([str(sens_exe)], capture_output=True, text=True, check=True)
    assert "[PASS] v0.4.4 sensors21 bio-filter + 60s-Checkup PWV 250Hz lockstep OK" in r5_run.stdout

    # 6. Compile & execute the FULL dccservice_stub.cpp --self-test (all 24 suites) on host Linux
    inc = tmp_path / "dcc_host_inc"
    for sub in ("android", "binder", "log", "utils"):
        (inc / sub).mkdir(parents=True, exist_ok=True)
    (inc / "log" / "log.h").write_text(
        "#pragma once\n#define ALOGV(...) do {} while (0)\n#define ALOGD(...) do {} while (0)\n"
        "#define ALOGI(...) do {} while (0)\n#define ALOGW(...) do {} while (0)\n#define ALOGE(...) do {} while (0)\n",
        encoding="utf-8",
    )
    (inc / "android" / "sensor.h").write_text(
        "#pragma once\n#include <stdint.h>\n"
        "enum { ASENSOR_STATUS_NO_CONTACT = -1, ASENSOR_STATUS_UNRELIABLE = 0, ASENSOR_STATUS_ACCURACY_HIGH = 3 };\n"
        "typedef struct ASensorHeartRateEvent { float bpm; int8_t status; } ASensorHeartRateEvent;\n"
        "typedef struct ASensorEvent {\n"
        "    int32_t version; int32_t sensor; int32_t type; int32_t reserved0; int64_t timestamp;\n"
        "    union { float data[16]; float pressure; ASensorHeartRateEvent heart_rate; struct { uint64_t step_counter; } u64; };\n"
        "    uint32_t flags; int32_t reserved1[3];\n"
        "} ASensorEvent;\n",
        encoding="utf-8",
    )
    (inc / "utils" / "RefBase.h").write_text(
        "#pragma once\n#include <atomic>\n#include <cstddef>\n#include <cstdint>\n"
        "namespace android {\n"
        "using status_t = int32_t;\n"
        "constexpr status_t OK = 0, NO_ERROR = 0, BAD_VALUE = -22, DEAD_OBJECT = -32, INVALID_OPERATION = -38;\n"
        "class RefBase {\npublic:\n"
        "    RefBase() : mRefs(0) {}\n    virtual ~RefBase() = default;\n"
        "    void incStrong(const void*) const { mRefs.fetch_add(1, std::memory_order_relaxed); }\n"
        "    void decStrong(const void*) const { if (mRefs.fetch_sub(1, std::memory_order_acq_rel) == 1) delete this; }\n"
        "private:\n    mutable std::atomic<int32_t> mRefs;\n};\n"
        "template <typename T> class sp {\npublic:\n"
        "    sp() : mPtr(nullptr) {}\n    sp(std::nullptr_t) : mPtr(nullptr) {}\n"
        "    sp(T* p) : mPtr(p) { if (mPtr) mPtr->incStrong(this); }\n"
        "    sp(const sp& o) : mPtr(o.mPtr) { if (mPtr) mPtr->incStrong(this); }\n"
        "    template <typename U> sp(const sp<U>& o) : mPtr(o.get()) { if (mPtr) mPtr->incStrong(this); }\n"
        "    sp(sp&& o) noexcept : mPtr(o.mPtr) { o.mPtr = nullptr; }\n"
        "    ~sp() { if (mPtr) mPtr->decStrong(this); }\n"
        "    sp& operator=(const sp& o) { if (this != &o) { T* old = mPtr; mPtr = o.mPtr; if (mPtr) mPtr->incStrong(this); if (old) old->decStrong(this); } return *this; }\n"
        "    void clear() { if (mPtr) { T* old = mPtr; mPtr = nullptr; old->decStrong(this); } }\n"
        "    T* get() const { return mPtr; }\n    T* operator->() const { return mPtr; }\n    T& operator*() const { return *mPtr; }\n"
        "    explicit operator bool() const { return mPtr != nullptr; }\n"
        "    bool operator==(const sp& o) const { return mPtr == o.mPtr; }\n    bool operator!=(const sp& o) const { return mPtr != o.mPtr; }\n"
        "private:\n    T* mPtr;\n};\n"
        "template <typename T> class wp {\npublic:\n"
        "    wp() : mPtr(nullptr) {}\n    wp(const sp<T>& o) : mPtr(o.get()) {}\n"
        "    template <typename U> wp(const sp<U>& o) : mPtr(o.get()) {}\n    wp(T* p) : mPtr(p) {}\n"
        "    sp<T> promote() const { return sp<T>(mPtr); }\n"
        "private:\n    T* mPtr;\n};\n}\n",
        encoding="utf-8",
    )
    (inc / "utils" / "String8.h").write_text(
        "#pragma once\n#include <string>\nnamespace android {\nclass String8 {\npublic:\n"
        "    String8() = default;\n    explicit String8(const char* s) : mS(s ? s : \"\") {}\n"
        "    const char* c_str() const { return mS.c_str(); }\nprivate:\n    std::string mS;\n};\n}\n",
        encoding="utf-8",
    )
    (inc / "utils" / "String16.h").write_text(
        "#pragma once\n#include <string>\nnamespace android {\nclass String16 {\npublic:\n"
        "    String16() = default;\n    explicit String16(const char* s) : mS(s ? s : \"\") {}\n"
        "    const std::string& str() const { return mS; }\n    size_t size() const { return mS.size(); }\n"
        "    bool operator==(const String16& o) const { return mS == o.mS; }\nprivate:\n    std::string mS;\n};\n}\n",
        encoding="utf-8",
    )
    (inc / "binder" / "Parcel.h").write_text(
        "#pragma once\n#include <cstring>\n#include <string>\n#include <unistd.h>\n#include <vector>\n"
        "#include <utils/RefBase.h>\n#include <utils/String16.h>\nnamespace android {\nclass IBinder;\n"
        "class Parcel {\npublic:\n"
        "    void setDataPosition(size_t p) const { mPos = p; }\n"
        "    size_t dataAvail() const { return (mPos <= mBuf.size()) ? (mBuf.size() - mPos) : 0u; }\n"
        "    status_t writeInt32(int32_t v) { append(&v, sizeof(v)); return OK; }\n"
        "    status_t read(void* out, size_t n) const { return consume(out, n); }\n"
        "    status_t readInt32(int32_t* out) const { return consume(out, sizeof(*out)); }\n"
        "    status_t writeInt64(int64_t v) { append(&v, sizeof(v)); return OK; }\n"
        "    status_t writeNoException() { return writeInt32(0); }\n"
        "    int32_t readExceptionCode() const { int32_t c = -1; return readInt32(&c) == OK ? c : -1; }\n"
        "    status_t writeString16(const String16& s) { int32_t n = static_cast<int32_t>(s.str().size()); writeInt32(n); if (n > 0) append(s.str().data(), static_cast<size_t>(n)); return OK; }\n"
        "    status_t writeInterfaceToken(const String16& s) { return writeString16(s); }\n"
        "    bool enforceInterface(const String16& want) const { int32_t n = -1; if (readInt32(&n) != OK || n < 0 || static_cast<size_t>(n) > dataAvail()) return false; std::string got(reinterpret_cast<const char*>(mBuf.data() + mPos), static_cast<size_t>(n)); mPos += static_cast<size_t>(n); return got == want.str(); }\n"
        "    status_t writeByteArray(size_t len, const uint8_t* data) { writeInt32(static_cast<int32_t>(len)); if (len > 0 && data) append(data, len); return OK; }\n"
        "    const void* readInplace(size_t len) const { if (len > dataAvail()) return nullptr; const void* p = mBuf.data() + mPos; mPos += len; return p; }\n"
        "    status_t writeStrongBinder(const sp<IBinder>& b);\n    sp<IBinder> readStrongBinder() const;\n"
        "    status_t writeDupFileDescriptor(int fd) { return writeInt32(dup(fd)); }\nprivate:\n"
        "    void append(const void* p, size_t n) { const auto* b = static_cast<const uint8_t*>(p); if (mPos == mBuf.size()) { mBuf.insert(mBuf.end(), b, b + n); mPos += n; } else { if (mPos + n > mBuf.size()) mBuf.resize(mPos + n); std::memcpy(mBuf.data() + mPos, b, n); mPos += n; } }\n"
        "    status_t consume(void* out, size_t n) const { if (n > dataAvail()) return BAD_VALUE; std::memcpy(out, mBuf.data() + mPos, n); mPos += n; return OK; }\n"
        "    std::vector<uint8_t> mBuf;\n    mutable size_t mPos = 0;\n};\n}\n",
        encoding="utf-8",
    )
    (inc / "binder" / "IBinder.h").write_text(
        "#pragma once\n#include <binder/Parcel.h>\nnamespace android {\n"
        "class IBinder : public virtual RefBase {\npublic:\n"
        "    enum { FIRST_CALL_TRANSACTION = 1, INTERFACE_TRANSACTION = 0x5f4e5446, FLAG_ONEWAY = 1 };\n"
        "    class DeathRecipient : public virtual RefBase { public: virtual void binderDied(const wp<IBinder>& who) = 0; };\n"
        "    virtual status_t transact(uint32_t code, const Parcel& data, Parcel* reply, uint32_t flags = 0) = 0;\n"
        "    virtual status_t linkToDeath(const sp<DeathRecipient>&, void* = nullptr, uint32_t = 0) { return INVALID_OPERATION; }\n"
        "    virtual status_t unlinkToDeath(const wp<DeathRecipient>&, void* = nullptr, uint32_t = 0, wp<DeathRecipient>* = nullptr) { return OK; }\n};\n"
        "inline status_t Parcel::writeStrongBinder(const sp<IBinder>& b) { uintptr_t raw = reinterpret_cast<uintptr_t>(b.get()); if (b) b->incStrong(nullptr); return writeInt64(static_cast<int64_t>(raw)); }\n"
        "inline sp<IBinder> Parcel::readStrongBinder() const { int64_t raw = 0; if (consume(&raw, sizeof(raw)) != OK || raw == 0) return nullptr; return sp<IBinder>(reinterpret_cast<IBinder*>(static_cast<uintptr_t>(raw))); }\n}\n",
        encoding="utf-8",
    )
    (inc / "binder" / "Binder.h").write_text(
        "#pragma once\n#include <binder/IBinder.h>\nnamespace android {\n"
        "class BBinder : public IBinder {\npublic:\n"
        "    status_t transact(uint32_t code, const Parcel& data, Parcel* reply, uint32_t flags = 0) override { return onTransact(code, data, reply, flags); }\n"
        "    virtual status_t onTransact(uint32_t code, const Parcel& data, Parcel* reply, uint32_t flags = 0) { (void)code; (void)data; (void)reply; (void)flags; return OK; }\n};\n}\n",
        encoding="utf-8",
    )
    (inc / "binder" / "IServiceManager.h").write_text(
        "#pragma once\n#include <binder/IBinder.h>\nnamespace android {\n"
        "class IServiceManager : public virtual RefBase {\npublic:\n"
        "    sp<IBinder> checkService(const String16&) const { return nullptr; }\n"
        "    status_t addService(const String16&, const sp<IBinder>&, bool = false, int = 0) { return OK; }\n"
        "    enum { DUMP_FLAG_PRIORITY_DEFAULT = 0 };\n};\n"
        "inline sp<IServiceManager> defaultServiceManager() { return nullptr; }\n}\n",
        encoding="utf-8",
    )
    (inc / "binder" / "ProcessState.h").write_text(
        "#pragma once\n#include <utils/RefBase.h>\nnamespace android {\n"
        "class ProcessState : public virtual RefBase {\npublic:\n"
        "    static sp<ProcessState> self() { return new ProcessState(); }\n"
        "    void setThreadPoolMaxThreadCount(size_t) {}\n    void startThreadPool() {}\n};\n}\n",
        encoding="utf-8",
    )
    (inc / "binder" / "IPCThreadState.h").write_text(
        "#pragma once\n#include <sys/types.h>\nnamespace android {\nclass IPCThreadState {\npublic:\n"
        "    static IPCThreadState* self() { static IPCThreadState s; return &s; }\n"
        "    pid_t getCallingPid() const { return 0; }\n"
        "    void joinThreadPool(bool = true) {}\n};\n}\n",
        encoding="utf-8",
    )
    sensor_stubs = tmp_path / "host_libsensor_stubs.cpp"
    sensor_stubs.write_text(
        "#include <utils/RefBase.h>\n#include <utils/String8.h>\n#include <utils/String16.h>\n#include <android/sensor.h>\n"
        "struct ASensorEventQueue { void* looper; bool requestAdditionalInfo; };\nnamespace android {\n"
        "class Sensor { public: const String8& getName() const; int32_t getType() const; bool isWakeUpSensor() const; };\n"
        "class SensorEventQueue : public ASensorEventQueue, public RefBase { public: virtual ~SensorEventQueue(); int getFd() const; ssize_t read(ASensorEvent*, size_t); void sendAck(const ASensorEvent*, int); status_t enableSensor(Sensor const*) const; status_t disableSensor(Sensor const*) const; status_t setEventRate(Sensor const*, int64_t) const; };\n"
        "class SensorManager { public: static SensorManager& getInstanceForPackage(const String16&); ssize_t getSensorList(Sensor const* const**); sp<SensorEventQueue> createEventQueue(String8, int); };\n"
        "const String8& Sensor::getName() const { static String8 s(\"stub\"); return s; }\n"
        "int32_t Sensor::getType() const { return 0; }\nbool Sensor::isWakeUpSensor() const { return false; }\n"
        "SensorEventQueue::~SensorEventQueue() = default;\nint SensorEventQueue::getFd() const { return -1; }\n"
        "ssize_t SensorEventQueue::read(ASensorEvent*, size_t) { return 0; }\nvoid SensorEventQueue::sendAck(const ASensorEvent*, int) {}\n"
        "status_t SensorEventQueue::enableSensor(Sensor const*) const { return 0; }\n"
        "status_t SensorEventQueue::disableSensor(Sensor const*) const { return 0; }\n"
        "status_t SensorEventQueue::setEventRate(Sensor const*, int64_t) const { return 0; }\n"
        "SensorManager& SensorManager::getInstanceForPackage(const String16&) { static SensorManager m; return m; }\n"
        "ssize_t SensorManager::getSensorList(Sensor const* const** list) { static const Sensor* e = nullptr; *list = &e; return 0; }\n"
        "sp<SensorEventQueue> SensorManager::createEventQueue(String8, int) { return nullptr; }\n}\n",
        encoding="utf-8",
    )
    dcc_full_exe = tmp_path / "dccservice_stub_host"
    r6 = subprocess.run(
        [gxx, "-std=c++17", "-Wall", "-Wextra", "-O2", f"-I{inc}", str(dcc_path), str(sensor_stubs), "-lpthread", "-ldl", "-o", str(dcc_full_exe)],
        capture_output=True, text=True,
    )
    assert r6.returncode == 0, f"Full dccservice_stub.cpp host compile failed:\n{r6.stderr}"
    r6_run = subprocess.run([str(dcc_full_exe), "--self-test"], capture_output=True, text=True, check=True)
    assert "[PASS] oww251 dccservice_stub self-test:" in r6_run.stdout

    # 7. Static + shell syntax verification across dcc, sensors, health, composer, bezel, SELinux, nfc conf, diag.sh, X3 rc/json, and grab_hw_touch_logs.sh
    assert "uint32_t mOnWristState = 0u;" in dcc_src
    for sw in (
        "bool mBgHrEnabled = false;",
        "bool mBgTempEnabled = false;",
        "bool mBgStressEnabled = false;",
        "bool mBgSpo2Enabled = false;",
        "kAssessmentLeadWatchMaxMs = 95000",
        "stopForegroundMeasurementsLocked",
        "abortActiveForegroundMeasurements",
        "applyConfirmedOffbodyState",
        "if (!sOffbody || !wake) sOffbody = s;",
        "wantWristDown = wantWristTilt && !displayOff;",
    ):
        assert sw in dcc_src, f"Expected v0.4.4 invariant {sw} in dccservice_stub.cpp"
    assert "hdr.version >= 3u" in dcc_src
    assert "SemOpticalControlSet semCtrl" in dcc_src and "HwChannelState hrv" in dcc_src and "HwChannelState stress" in dcc_src
    assert "ensureConnectedLocked()" in dcc_src[dcc_src.index("bool disable("):dcc_src.index("bool disable(") + 450]
    for readonly_case in ("case kMcuMsgHrStatsReq:", "case kMcuMsgCombinedStatsReq:", "case kMcuMsgTempDetailReq:"):
        c_idx = dcc_src.index(readonly_case)
        c_end = dcc_src.index("return true;", c_idx)
        c_blk = dcc_src[c_idx:c_end]
        assert "mHrOneShotPending = true" not in c_blk
        if readonly_case == "case kMcuMsgCombinedStatsReq:":
            # X3 HeyTemperature relies on 7943 (temperature_=1) for stats; passive I2C MLX90632 probe
            # must stay strictly gated by reqTemp, screen-ON, sustained on-wrist wear, and 30m success cooldown.
            assert "reqTemp != 0u" in c_blk and "!displayOff" in c_blk and "sustainedWrist" in c_blk and "successCooldownOk" in c_blk
        else:
            assert "mTempOneShotPending = true" not in c_blk

    assert "readCurrentProfileUncached" in health_src
    assert "isInternalSamsungBioRawSensor" in sens_src
    assert "mVendorHrHandle" in sens_src
    assert "ev.u.data[5] = 4.0f;" in sens_src

    se_py = SELINUX_SCRIPT.read_text(encoding="utf-8")
    assert "(allow hal_sensors_default sysfs_ski_display_writable (file (read open getattr)))" in se_py
    assert "(allow hal_sensors_default sysfs_ski_display_readable (dir (search read open getattr)))" in se_py

    nfc_conf = (OVERLAY_DIR / "libnfc-nci.conf").read_text(encoding="utf-8")
    assert "SCREEN_OFF_POWER_STATE=1" in nfc_conf

    comp_src = (BRIDGES_DIR / "composer_drm_bridge" / "composer_drm_bridge.cpp").read_text(encoding="utf-8")
    assert "applyScreenOffCpuProfileLocked(displayOn);" in comp_src
    assert "/sys/devices/system/cpu/cpufreq/policy4/scaling_max_freq" in comp_src
    assert "/dev/cpuset/top-app/cpus" in comp_src

    bezel_src = (BRIDGES_DIR / "bezel_daemon" / "gw_bezel_daemon.cpp").read_text(encoding="utf-8")
    assert "int displayDirWd = -1;" in bezel_src
    assert "inotify_rm_watch(inotifyFd, displayDirWd)" in bezel_src

    diag_path = OVERLAY_DIR / "gw_oww251_diag.sh"
    diag_txt = diag_path.read_text(encoding="utf-8")
    assert subprocess.run(["sh", "-n", str(diag_path)], capture_output=True, text=True).returncode == 0
    for must_have in (
        "/data/system/.gw_nfc_initial_enabled",
        'deviceidle whitelist "-${pkg}"',
        "wifi_scan_always_enabled 0",
        "ble_scan_always_enabled 0",
        "device_idle_constants",
        "light_after_inactive_to=45000",
        "motion_inactive_to=0",
        "pm grant com.heytap.wearable.healthassessment android.permission.BODY_SENSORS",
        "pm grant com.heytap.wearable.research android.permission.BODY_SENSORS",
        "pm grant com.heytap.wearable.ecg android.permission.BODY_SENSORS",
        "sleep 1800",
    ):
        assert must_have in diag_txt, f"Missing {must_have} in gw_oww251_diag.sh"
    # Native UX & future-OTA cleanliness invariants: no hardcoded third-party app bans or global A-GPS disable
    assert "+com.gwadvanced.logrecorder" not in diag_txt
    assert "+com.gwadvanced.keyremap" not in diag_txt
    assert "tv.danmaku.bili" not in diag_txt
    assert "assisted_gps_enabled 0" not in diag_txt
    assert "network_recommendations_enabled 0" not in diag_txt

    x3_rc = (REPO_ROOT / "porting" / "oppo-watch-x3-cn" / "overlay_files" / "gw_oww261_port_a318.rc").read_text(encoding="utf-8")
    for svc in ("vendor.health-samsung", "vendor.secure_element_hal_service", "DM-daemon", "vendor.samsung.hardware.hyper-default"):
        assert f"service {svc} /system/bin/true" in x3_rc
        assert f"stop {svc}" in x3_rc
    for keep_svc in ("ril-daemon", "cpboot-daemon"):
        assert f"service {keep_svc}" not in x3_rc and f"stop {keep_svc}" not in x3_rc
    assert 'write /proc/sys/kernel/printk "3 4 1 3"' in x3_rc
    assert "persist.sys.oplus.StatsUpload false" in x3_rc
    assert "restart adbd" not in x3_rc

    x3_cfg = json.loads((REPO_ROOT / "porting" / "oppo-watch-x3-cn" / "preadapt_config_a318.json").read_text(encoding="utf-8"))
    for prop_path in ("system/etc/prop.default", "system/build.prop"):
        sk = x3_cfg["partitions"]["system"]["prop_patches"][prop_path]["set_keys"]
        assert sk["wifi.supplicant_scan_interval"] == "180"
        assert sk["vendor.perf.iop_v3.enable"] == "false"
        assert sk["ro.vendor.qti.sys.fw.use_trim_settings"] == "false"
        assert sk["persist.sys.oplus.StatsUpload"] == "false"

    grab_path = PORT_DIR / "scripts" / "grab_hw_touch_logs.sh"
    grab_txt = grab_path.read_text(encoding="utf-8")
    assert subprocess.run(["sh", "-n", str(grab_path)], capture_output=True, text=True).returncode == 0
    for diag_cmd in ("dumpsys deviceidle", "dumpsys batterystats --charged", "dumpsys alarm", "dumpsys sensorservice", "wakeup_sources"):
        assert diag_cmd in grab_txt


def test_x3_oww261_a318_v045_anomaly_and_stability_fixes(tmp_path: Path) -> None:
    """Verify v0.4.5 P0/P1 fixes via real host C++17/C11 anomaly tests (no-event stall, workout off-wrist, Composer restart, cross-midnight/sleep timer, BT zombie reconnect, SELinux, zero-wipe patcher)."""
    import os
    import shutil
    import subprocess

    gxx = shutil.which("g++")
    gcc = shutil.which("gcc")
    assert gxx is not None and gcc is not None

    # 1. sensors21_bridge_service: VirtualSensorLifecycle (no-event stall, Compass >5min + wake resume, bio brief/long blank, finite/idle watchdog wait)
    sens_src = (BRIDGES_DIR / "sensors_bridge" / "sensors21_bridge_service.cpp").read_text(encoding="utf-8")
    sf_start = sens_src.index("// BEGIN GW_V044_HOST_TESTABLE_SENSOR_FILTER")
    sf_end = sens_src.index("// END GW_V044_HOST_TESTABLE_SENSOR_FILTER", sf_start) + len("// END GW_V044_HOST_TESTABLE_SENSOR_FILTER")
    lc_start = sens_src.index("// BEGIN GW_V045_HOST_TESTABLE_SENSOR_LIFECYCLE")
    lc_end = sens_src.index("// END GW_V045_HOST_TESTABLE_SENSOR_LIFECYCLE", lc_start) + len("// END GW_V045_HOST_TESTABLE_SENSOR_LIFECYCLE")
    sens_lc_harness = tmp_path / "test_v045_sensor_lifecycle.cpp"
    sens_lc_harness.write_text(
        "#include <algorithm>\n#include <cassert>\n#include <cstdint>\n#include <cstdio>\n"
        "#include <cstring>\n#include <fcntl.h>\n#include <string>\n#include <unistd.h>\n\n"
        "constexpr int32_t kSamsungEcgSensorType = 69669;\n"
        "constexpr int32_t kVirtualOppoEcgHandle = 0x4f570001;\n"
        "constexpr int32_t kVirtualOppoPpgG0Handle = 0x4f570002;\n"
        "constexpr int32_t kVirtualOppoPpgIr0Handle = 0x4f570003;\n"
        "constexpr int32_t kVirtualOppoPpgR0Handle = 0x4f570004;\n\n"
        + sens_src[sf_start:sf_end] + "\n\n"
        + sens_src[lc_start:lc_end] + "\n\n"
        "int main() {\n"
        "    constexpr int64_t kSec = 1000000000LL;\n"
        "    VirtualSensorLifecycle lc;\n"
        "    // Idle: zero wakeups (infinite timeout == 0)\n"
        "    assert(lc.nextWatchdogTimeoutNs(10 * kSec, false) == 0);\n\n"
        "    // 1a. Zero-event bio stall: active ECG with zero incoming events MUST arm finite watchdog\n"
        "    //     and shut down HW at >= 15s while keeping SensorService subscription flag synced!\n"
        "    lc.setEcgSubscribed(true, 10 * kSec, false);\n"
        "    assert(lc.ecgSub && lc.ecgHwWanted());\n"
        "    int64_t wait1 = lc.nextWatchdogTimeoutNs(10 * kSec, false);\n"
        "    assert(wait1 >= kVirtualWatchdogMinWaitNs && wait1 <= kVirtualWatchdogMaxWaitNs);\n"
        "    lc.evaluate(24 * kSec, false);\n"
        "    assert(lc.ecgHwWanted());\n"
        "    lc.evaluate(25 * kSec, false);  // 15s with ZERO sensor events!\n"
        "    assert(lc.ecgSub && !lc.ecgHwWanted() && lc.ecgSuspend == VirtualSuspendReason::NoDataStall);\n"
        "    assert(lc.nextWatchdogTimeoutNs(25 * kSec, false) == 0);  // idle again -> zero wakeups\n"
        "    // Client re-subscribe clears stall cleanly\n"
        "    lc.setEcgSubscribed(true, 26 * kSec, false);\n"
        "    assert(lc.ecgHwWanted());\n"
        "    lc.noteEcgEvent(36 * kSec);\n"
        "    lc.evaluate(40 * kSec, false);\n"
        "    assert(lc.ecgHwWanted());\n"
        "    // Hard safety cap still fires at > 120s even with continuous events\n"
        "    lc.noteEcgEvent(145 * kSec);\n"
        "    lc.evaluate(147 * kSec, false);\n"
        "    assert(lc.ecgSub && !lc.ecgHwWanted() && lc.ecgSuspend == VirtualSuspendReason::MaxDuration);\n"
        "    lc.setEcgSubscribed(false, 148 * kSec, false);\n\n"
        "    // 1b. Compass (ORIENTATION): NO forced 5-min kill while screen is ON; suspends on screen OFF\n"
        "    //     and automatically resumes on screen ON without SensorService desync!\n"
        "    assert(kVirtualCompassMaxDurationNs == 0LL);\n"
        "    lc.setOrientSubscribed(true, 200 * kSec, false);\n"
        "    lc.evaluate(900 * kSec, false);  // 11+ minutes screen ON\n"
        "    assert(lc.orientSub && lc.orientHwWanted());\n"
        "    assert(lc.nextWatchdogTimeoutNs(900 * kSec, false) == 0);  // no periodic polling needed\n"
        "    lc.evaluate(910 * kSec, true);   // screen OFF\n"
        "    assert(lc.orientSub && !lc.orientHwWanted() && lc.orientSuspend == VirtualSuspendReason::DisplayOff);\n"
        "    lc.evaluate(1200 * kSec, false); // screen ON 5 min later -> auto-resumes!\n"
        "    assert(lc.orientSub && lc.orientHwWanted() && lc.orientSuspend == VirtualSuspendReason::None);\n"
        "    lc.setOrientSubscribed(false, 1210 * kSec, false);\n\n"
        "    // 1c. ECG/PPG brief screen blank (<= 10s) auto-resumes; long screen OFF (> 10s) stays suspended\n"
        "    lc.setPpgChannelSubscribed(kVirtualOppoPpgG0Handle, true, 1300 * kSec, false);\n"
        "    assert(lc.ppgHwWanted());\n"
        "    lc.evaluate(1302 * kSec, true);  // brief screen off\n"
        "    assert(lc.ppgSub() && !lc.ppgHwWanted());\n"
        "    lc.evaluate(1308 * kSec, false); // wake 6s later -> auto-resume\n"
        "    assert(lc.ppgHwWanted());\n"
        "    lc.evaluate(1310 * kSec, true);  // long screen off\n"
        "    lc.evaluate(1325 * kSec, false); // wake 15s later -> stays suspended until re-subscribe\n"
        "    assert(lc.ppgSub() && !lc.ppgHwWanted() && lc.ppgSuspend == VirtualSuspendReason::MaxDuration);\n"
        "    std::printf(\"[PASS] v0.4.5 VirtualSensorLifecycle anomaly tests OK\\n\");\n"
        "    return 0;\n"
        "}\n",
        encoding="utf-8",
    )
    sens_lc_exe = tmp_path / "test_v045_sensor_lifecycle"
    rc = subprocess.run([gxx, "-std=c++17", "-Wall", "-Wextra", "-Wno-unused-function", "-Werror", str(sens_lc_harness), "-o", str(sens_lc_exe)], capture_output=True, text=True)
    assert rc.returncode == 0, f"v0.4.5 sensor lifecycle test compile failed:\n{rc.stderr}"
    run = subprocess.run([str(sens_lc_exe)], capture_output=True, text=True, check=True)
    assert "[PASS] v0.4.5 VirtualSensorLifecycle anomaly tests OK" in run.stdout
    for marker in (
        "CLOCK_BOOTTIME",
        "SensorsDisplayOffWatcher",
        "std::isfinite(rawLux)",
        "mVendorLightDirectActive",
        "computeNextWatchdogWaitNs()",
        "displayWatchLoop()",
    ):
        assert marker in sens_src, f"Missing {marker} in sensors21_bridge_service.cpp"

    # 2. dccservice_stub: OpticalAfeArbiter + cross-midnight/sleep/fgBusy/backoff bg scheduler + CLOCK_BOOTTIME/ALARM
    dcc_src = (BRIDGES_DIR / "dcc_stub" / "dccservice_stub.cpp").read_text(encoding="utf-8")
    bg_start = dcc_src.index("static constexpr const char* kDisplayOffGuardPath")
    afe_end = dcc_src.index("// END GW_V045_HOST_TESTABLE_AFE_ARBITER", bg_start) + len("// END GW_V045_HOST_TESTABLE_AFE_ARBITER")
    dcc_v45_harness = tmp_path / "test_v045_dcc_anomalies.cpp"
    dcc_v45_harness.write_text(
        "#include <algorithm>\n#include <atomic>\n#include <cassert>\n#include <cstdint>\n#include <cstdio>\n"
        "#include <cstdlib>\n#include <cstring>\n#include <dlfcn.h>\n#include <fcntl.h>\n#include <fstream>\n"
        "#include <poll.h>\n#include <string>\n#include <sys/inotify.h>\n#include <unistd.h>\n\n"
        + dcc_src[bg_start:afe_end] + "\n\n"
        "int main() {\n"
        "    // 2a. OpticalAfeArbiter: strict mutual exclusion ECG > SpO2 > HRV > HR + workout off-wrist/pause yield\n"
        "    OpticalAfeInput in{};\n"
        "    in.sportActive = true; in.hrvMeasureActive = true; in.spo2MeasureActive = true; in.bridgeAfeEcgActive = true;\n"
        "    auto a1 = evaluateOpticalAfeAllocation(in);\n"
        "    assert(!a1.afeFree && !a1.wantSpo2 && !a1.wantHrv && !a1.wantHr);\n"
        "    in.bridgeAfeEcgActive = false;\n"
        "    auto a2 = evaluateOpticalAfeAllocation(in);\n"
        "    assert(a2.afeFree && a2.wantSpo2 && !a2.wantHrv && !a2.wantHr);\n"
        "    in.spo2MeasureActive = false;\n"
        "    auto a3 = evaluateOpticalAfeAllocation(in);\n"
        "    assert(a3.afeFree && !a3.wantSpo2 && a3.wantHrv && !a3.wantHr);  // HRV MUST NOT co-enable HR!\n"
        "    in.hrvMeasureActive = false;\n"
        "    auto a4 = evaluateOpticalAfeAllocation(in);\n"
        "    assert(a4.wantHr);  // Active on-wrist workout HR runs\n"
        "    in.sportOffWristPaused = true;\n"
        "    assert(!evaluateOpticalAfeAllocation(in).wantHr);  // Watch removed during workout -> HR paused!\n"
        "    in.sportOffWristPaused = false;\n"
        "    assert(evaluateOpticalAfeAllocation(in).wantHr);   // Watch re-worn -> HR resumes!\n"
        "    in.sportPaused = true;\n"
        "    assert(!evaluateOpticalAfeAllocation(in).wantHr);  // Manual workout pause -> HR paused!\n\n"
        "    // 2b. Event-driven fgBusy (zero 5s spin) + daytime OSA-only boundary + daytime nap + backoff\n"
        "    BgSensorScheduleInput s{};\n"
        "    s.bootStartMs = 1000; s.nowMs = 600000;\n"
        "    s.hasOffbody = true; s.onWristState = 1u; s.onWristSinceMs = 100000;\n"
        "    s.hasHrSensor = true; s.bgHrEnabled = true; s.fgBusy = true;\n"
        "    auto oBusy = evaluateBgSensorSchedule(s);\n"
        "    assert(oBusy.startProbe == BgProbeKind::None && oBusy.nextWaitMs == -1);  // zero 5s busy polling!\n\n"
        "    // Daytime OSA-only: schedules exact wait to 22:00 boundary instead of infinite -1\n"
        "    BgSensorScheduleInput osa{};\n"
        "    osa.bootStartMs = 1000; osa.nowMs = 600000;\n"
        "    osa.hasOffbody = true; osa.onWristState = 1u; osa.onWristSinceMs = 100000;\n"
        "    osa.bgOsaEnabled = true; osa.displayOff = true; osa.nightOrSleep = false;\n"
        "    osa.msUntilNightBoundary = 6LL * 3600LL * 1000LL;\n"
        "    auto oDayOsa = evaluateBgSensorSchedule(osa);\n"
        "    assert(oDayOsa.startProbe == BgProbeKind::None && oDayOsa.nextWaitMs == 6LL * 3600LL * 1000LL);\n"
        "    // Evening active use (22:30, screen ON, not in sleep mode): waits event-driven, no premature OSA SpO2\n"
        "    osa.nightOrSleep = true; osa.displayOff = false; osa.sleepModeActive = false;\n"
        "    auto oEveActive = evaluateBgSensorSchedule(osa);\n"
        "    assert(oEveActive.startProbe == BgProbeKind::None && oEveActive.nextWaitMs == -1);\n"
        "    // Daytime nap with real sleepModeActive=true (even when nightOrSleep=false): triggers OSA SpO2!\n"
        "    osa.nightOrSleep = false; osa.sleepModeActive = true; osa.displayOff = true;\n"
        "    auto oNap = evaluateBgSensorSchedule(osa);\n"
        "    assert(oNap.startProbe == BgProbeKind::Spo2 && oNap.nextWaitMs == -1);\n"
        "    // Backoff on probe failure holds off cleanly until retryBackoffUntilMs\n"
        "    osa.retryBackoffUntilMs = osa.nowMs + 60000LL;\n"
        "    auto oBackoff = evaluateBgSensorSchedule(osa);\n"
        "    assert(oBackoff.startProbe == BgProbeKind::None && oBackoff.nextWaitMs == 60000LL);\n"
        "    std::printf(\"[PASS] v0.4.5 DCC AFE arbiter + cross-midnight/sleep/backoff scheduler OK\\n\");\n"
        "    return 0;\n"
        "}\n",
        encoding="utf-8",
    )
    dcc_v45_exe = tmp_path / "test_v045_dcc_anomalies"
    rc = subprocess.run([gxx, "-std=c++17", "-Wall", "-Wextra", "-Wno-unused-function", "-Werror", str(dcc_v45_harness), "-ldl", "-o", str(dcc_v45_exe)], capture_output=True, text=True)
    assert rc.returncode == 0, f"v0.4.5 dcc anomaly test compile failed:\n{rc.stderr}"
    run = subprocess.run([str(dcc_v45_exe)], capture_output=True, text=True, check=True)
    assert "[PASS] v0.4.5 DCC AFE arbiter + cross-midnight/sleep/backoff scheduler OK" in run.stdout
    for marker in (
        "CLOCK_BOOTTIME",
        "CLOCK_BOOTTIME_ALARM",
        "TFD_TIMER_CANCEL_ON_SET",
        "0x7fffffff",
        "uptimeMs()",
        "mSportOwnerPid",
        "mSportOffWristPaused",
        "endSportSessionLocked",
        "validateSportSessionLocked",
        "msUntilNextSleepWindowBoundaryForTime",
        "25. Verify v0.4.5",
    ):
        assert marker in dcc_src, f"Missing {marker} in dccservice_stub.cpp"

    # 3. composer_drm_bridge: CpuPowerProfileController (write failure check, dynamic cpuset, Composer restart during screen-off with & without cache)
    comp_src = (BRIDGES_DIR / "composer_drm_bridge" / "composer_drm_bridge.cpp").read_text(encoding="utf-8")
    cp_start = comp_src.index("// BEGIN GW_V045_HOST_TESTABLE_CPU_PROFILE")
    cp_end = comp_src.index("// END GW_V045_HOST_TESTABLE_CPU_PROFILE", cp_start) + len("// END GW_V045_HOST_TESTABLE_CPU_PROFILE")
    comp_harness = tmp_path / "test_v045_cpu_profile.cpp"
    comp_harness.write_text(
        "#include <algorithm>\n#include <cassert>\n#include <cerrno>\n#include <cstdio>\n"
        "#include <cstdlib>\n#include <fcntl.h>\n#include <fstream>\n#include <string>\n"
        "#include <sys/stat.h>\n#include <unistd.h>\n#include <vector>\n\n"
        + comp_src[cp_start:cp_end] + "\n\n"
        "static void writeFile(const std::string& p, const std::string& s) {\n"
        "    std::ofstream o(p, std::ios::out | std::ios::trunc);\n"
        "    o << s << \"\\n\";\n"
        "}\n"
        "static std::string readFile(const std::string& p) {\n"
        "    std::string out;\n"
        "    assert(CpuPowerProfileController::readToken(p, &out));\n"
        "    return out;\n"
        "}\n"
        "int main(int argc, char** argv) {\n"
        "    assert(argc == 2);\n"
        "    const std::string dir = argv[1];\n"
        "    CpuProfilePaths p;\n"
        "    p.policy4ScalingMax = dir + \"/scaling_max_freq\";\n"
        "    p.policy4CpuinfoMax = dir + \"/cpuinfo_max_freq\";\n"
        "    p.policy4CpuinfoMin = dir + \"/cpuinfo_min_freq\";\n"
        "    p.policy0RelatedCpus = dir + \"/related_cpus\";\n"
        "    p.cpuPresent = dir + \"/present\";\n"
        "    p.topAppCpus = dir + \"/top_app_cpus\";\n"
        "    p.foregroundCpus = dir + \"/fg_cpus\";\n"
        "    p.baselineCache = dir + \"/baseline_cache\";\n"
        "    // Use non-hardcoded original cpusets (0-7 & 0-5) to prove 0-4 is NOT hardcoded!\n"
        "    writeFile(p.policy4ScalingMax, \"1200000\");\n"
        "    writeFile(p.policy4CpuinfoMax, \"1600000\");\n"
        "    writeFile(p.policy4CpuinfoMin, \"400000\");\n"
        "    writeFile(p.policy0RelatedCpus, \"0 1 2 3\");\n"
        "    writeFile(p.cpuPresent, \"0-7\");\n"
        "    writeFile(p.topAppCpus, \"0-7\");\n"
        "    writeFile(p.foregroundCpus, \"0-5\");\n\n"
        "    // 3a. Write failure (chmod 0444) MUST fail with error and MUST NOT update lastAppliedDisplayOn!\n"
        "    assert(chmod(p.policy4ScalingMax.c_str(), 0444) == 0);\n"
        "    CpuPowerProfileController c1(p);\n"
        "    auto rFail = c1.apply(false);\n"
        "    assert(!rFail.ok && rFail.failedPath == p.policy4ScalingMax && rFail.errNo != 0);\n"
        "    assert(c1.lastAppliedDisplayOn() == -1);\n"
        "    assert(chmod(p.policy4ScalingMax.c_str(), 0644) == 0);\n\n"
        "    // 3b. Normal screen-off clamp + readback verification succeeds\n"
        "    auto rOff = c1.apply(false);\n"
        "    assert(rOff.ok && !rOff.skippedNoOp && c1.lastAppliedDisplayOn() == 0);\n"
        "    assert(readFile(p.policy4ScalingMax) == \"400000\");\n"
        "    assert(readFile(p.topAppCpus) == \"0-3\" && readFile(p.foregroundCpus) == \"0-3\");\n\n"
        "    // 3c. Composer restart WHILE screen is OFF (with persisted baseline cache): restores 1200000, 0-7, 0-5!\n"
        "    CpuPowerProfileController cRestartWithCache(p);\n"
        "    auto rOn1 = cRestartWithCache.apply(true);\n"
        "    assert(rOn1.ok && cRestartWithCache.lastAppliedDisplayOn() == 1);\n"
        "    assert(readFile(p.policy4ScalingMax) == \"1200000\");\n"
        "    assert(readFile(p.topAppCpus) == \"0-7\" && readFile(p.foregroundCpus) == \"0-5\");\n\n"
        "    // 3d. Composer restart WHILE screen is OFF WITHOUT baseline cache (cache unlinked):\n"
        "    //     MUST NOT latch 400000 or 0-3 as normal active baseline!\n"
        "    assert(cRestartWithCache.apply(false).ok);\n"
        "    unlink(p.baselineCache.c_str());\n"
        "    CpuPowerProfileController cRestartNoCache(p);\n"
        "    auto rOn2 = cRestartNoCache.apply(true);\n"
        "    assert(rOn2.ok);\n"
        "    assert(readFile(p.policy4ScalingMax) == \"1600000\");\n"
        "    assert(readFile(p.topAppCpus) == \"0-7\" && readFile(p.foregroundCpus) == \"0-7\");\n"
        "    std::printf(\"[PASS] v0.4.5 CpuPowerProfileController restart & verify tests OK\\n\");\n"
        "    return 0;\n"
        "}\n",
        encoding="utf-8",
    )
    comp_exe = tmp_path / "test_v045_cpu_profile"
    comp_sim_dir = tmp_path / "cpu_sim"
    comp_sim_dir.mkdir()
    rc = subprocess.run([gxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", str(comp_harness), "-o", str(comp_exe)], capture_output=True, text=True)
    assert rc.returncode == 0, f"v0.4.5 cpu profile test compile failed:\n{rc.stderr}"
    run = subprocess.run([str(comp_exe), str(comp_sim_dir)], capture_output=True, text=True, check=True)
    assert "[PASS] v0.4.5 CpuPowerProfileController restart & verify tests OK" in run.stdout
    assert '"0-4"' not in comp_src, "composer_drm_bridge.cpp must not hardcode cpuset 0-4"

    # 4. health21_bridge_service: immediate wake/plug refresh + silent uevent stall degradation & recovery
    health_src = (BRIDGES_DIR / "health_bridge" / "health21_bridge_service.cpp").read_text(encoding="utf-8")
    h_start = health_src.index("// BEGIN GW_A319_HOST_TESTABLE_TELEMETRY")
    h_end = health_src.index("// END GW_A319_HOST_TESTABLE_TELEMETRY", h_start) + len("// END GW_A319_HOST_TESTABLE_TELEMETRY")
    h_v45_harness = tmp_path / "test_v045_health_stall.cpp"
    h_v45_harness.write_text(
        "#include <algorithm>\n#include <cassert>\n#include <cerrno>\n#include <climits>\n"
        "#include <cstdint>\n#include <cstdio>\n#include <cstdlib>\n#include <cstring>\n#include <string>\n\n"
        + health_src[h_start:h_end] + "\n\n"
        "int main() {\n"
        "    HealthUpdateSchedule s(10000);\n"
        "    s.setMode(true, false);\n"
        "    assert(s.timeoutMs(10000, true) == 300000);\n"
        "    // Screen-on / charger plug forces immediate 0ms refresh\n"
        "    s.forceImmediate(12000);\n"
        "    assert(s.timeoutMs(12000, false) == 0);\n"
        "    s.updated(12000);\n"
        "    // 2 missed uevent charging/level transitions trigger silent-stall degradation to 15s fallback\n"
        "    assert(!s.noteFallbackObservedChange(true, false));\n"
        "    assert(s.noteFallbackObservedChange(true, false));\n"
        "    assert(s.ueventSilentDegraded && s.timeoutMs(12000, true) == 15000);\n"
        "    // Real uevent clears degradation immediately\n"
        "    s.event(15000);\n"
        "    assert(!s.ueventSilentDegraded);\n"
        "    s.updated(15000);\n"
        "    assert(s.timeoutMs(15000, true) == 300000);\n"
        "    std::printf(\"[PASS] v0.4.5 HealthUpdateSchedule wake & uevent stall recovery OK\\n\");\n"
        "    return 0;\n"
        "}\n",
        encoding="utf-8",
    )
    h_v45_exe = tmp_path / "test_v045_health_stall"
    rc = subprocess.run([gxx, "-std=c++17", "-Wall", "-Wextra", "-Wno-unused-function", "-Werror", str(h_v45_harness), "-o", str(h_v45_exe)], capture_output=True, text=True)
    assert rc.returncode == 0, f"v0.4.5 health stall test compile failed:\n{rc.stderr}"
    run = subprocess.run([str(h_v45_exe)], capture_output=True, text=True, check=True)
    assert "[PASS] v0.4.5 HealthUpdateSchedule wake & uevent stall recovery OK" in run.stdout
    for marker in ("CLOCK_BOOTTIME", "HealthDisplayOffWatcher", "ENOBUFS"):
        assert marker in health_src, f"Missing {marker} in health21_bridge_service.cpp"

    # 5. libbluetooth_shim.c: gw_bt_link_health_t (idle zero wakeups + active zombie link teardown + RX reset + TX error teardown)
    bt_src = (PORT_DIR / "shims" / "libbluetooth_shim.c").read_text(encoding="utf-8")
    bt_start = bt_src.index("/* BEGIN GW_V045_HOST_TESTABLE_BT_LINK_HEALTH */")
    bt_end = bt_src.index("/* END GW_V045_HOST_TESTABLE_BT_LINK_HEALTH */", bt_start) + len("/* END GW_V045_HOST_TESTABLE_BT_LINK_HEALTH */")
    bt_v45_harness = tmp_path / "test_v045_bt_link_health.c"
    bt_v45_harness.write_text(
        "#include <assert.h>\n#include <stdint.h>\n#include <stdio.h>\n\n"
        + bt_src[bt_start:bt_end] + "\n\n"
        "int main(void) {\n"
        "    gw_bt_link_health_t h;\n"
        "    gw_bt_link_health_reset(&h, 1000);\n"
        "    // Quiet overnight idle for 8 hours: infinite poll (-1) and never falsely stale\n"
        "    assert(gw_bt_link_poll_timeout_ms(&h, 1000 + 8LL * 3600LL * 1000LL) == -1);\n"
        "    assert(!gw_bt_link_is_stale(&h, 1000 + 8LL * 3600LL * 1000LL));\n"
        "    // 1..2 unanswered TX frames stay infinite; 3rd arms finite deadline\n"
        "    assert(!gw_bt_link_on_tx(&h, 10000, 1));\n"
        "    assert(gw_bt_link_poll_timeout_ms(&h, 10000) == -1);\n"
        "    assert(!gw_bt_link_on_tx(&h, 15000, 1));\n"
        "    assert(gw_bt_link_poll_timeout_ms(&h, 15000) == -1);\n"
        "    assert(!gw_bt_link_on_tx(&h, 20000, 1));\n"
        "    assert(gw_bt_link_poll_timeout_ms(&h, 20000) == 35000);\n"
        "    // Receiving RX resets unanswered TX state immediately\n"
        "    gw_bt_link_on_rx(&h, 25000);\n"
        "    assert(gw_bt_link_poll_timeout_ms(&h, 25000) == -1 && !gw_bt_link_is_stale(&h, 90000));\n"
        "    // Half-open zombie link: >=3 unanswered TX past 45s triggers teardown & reconnect\n"
        "    assert(!gw_bt_link_on_tx(&h, 100000, 1));\n"
        "    assert(!gw_bt_link_on_tx(&h, 110000, 1));\n"
        "    assert(!gw_bt_link_on_tx(&h, 120000, 1));\n"
        "    assert(!gw_bt_link_is_stale(&h, 144999));\n"
        "    assert(gw_bt_link_is_stale(&h, 145000));\n"
        "    // 2 consecutive TX socket errors immediately mark link dead\n"
        "    gw_bt_link_health_reset(&h, 200000);\n"
        "    assert(!gw_bt_link_on_tx(&h, 201000, 0));\n"
        "    assert(gw_bt_link_on_tx(&h, 202000, 0));\n"
        "    printf(\"[PASS] v0.4.5 BT link health & zombie reconnect OK\\n\");\n"
        "    return 0;\n"
        "}\n",
        encoding="utf-8",
    )
    bt_v45_exe = tmp_path / "test_v045_bt_link_health"
    rc = subprocess.run([gcc, "-std=c11", "-Wall", "-Wextra", "-Werror", str(bt_v45_harness), "-o", str(bt_v45_exe)], capture_output=True, text=True)
    assert rc.returncode == 0, f"v0.4.5 bt link health test compile failed:\n{rc.stderr}"
    run = subprocess.run([str(bt_v45_exe)], capture_output=True, text=True, check=True)
    assert "[PASS] v0.4.5 BT link health & zombie reconnect OK" in run.stdout
    for marker in (
        "CLOCK_BOOTTIME",
        "g_ble_ind_fail_streak",
        "shutdown(rf_proxy->bt_fd, SHUT_RDWR)",
        'schedule_a319_bb15_adv_start("stale_ble_tx"',
        'schedule_a319_bb15_adv_start("rfcomm_disconnect"',
    ):
        assert marker in bt_src, f"Missing {marker} in libbluetooth_shim.c"

    # 6. SELinux minimal permissions + zero-wipe v0.4.4->v0.4.5 incremental patcher + baseband/Doze invariants
    se_py = SELINUX_SCRIPT.read_text(encoding="utf-8")
    for se_rule in (
        "(allow gw_oww251_bridge self (capability2 (block_suspend wake_alarm)))",
        '"sysfs_devices_system_cpu"',
        'for cg_t in ("cgroup", "cgroup_v2"):',
        "(allow gw_oww251_bridge {cg_t} (file (read write open getattr)))",
    ):
        assert se_rule in se_py, f"Missing SELinux rule {se_rule} in generate_202504_bridge.py"

    patch_v45 = REPO_ROOT / "porting" / "oppo-watch-x3-cn" / "apply_patch_a318_v045.sh"
    assert patch_v45.is_file() and os.access(patch_v45, os.X_OK), "apply_patch_a318_v045.sh must exist and be executable"
    assert subprocess.run(["sh", "-n", str(patch_v45)], capture_output=True, text=True).returncode == 0
    p_txt = patch_v45.read_text(encoding="utf-8")
    for req in (
        "#!/system/bin/sh",
        'Currently booted inside DSU',
        'V044_SYS_SHA="6ff47e7668a59c7db10fceb43b4bea849464c5edeff90344da48715d7abb1729"',
        "system_a318_v044_to_v045.bdp",
        "gsi_tool create-partition",
        "--install-dir /data/gsi/dsu/",
        "--partition-name system",
        "VERSION=oww261-a318-stage2-v0.4.5",
    ):
        assert req in p_txt, f"Missing {req} in apply_patch_a318_v045.sh"
    assert p_txt.index("CUR_SHA=") < p_txt.index("gsi_tool wipe"), "apply_patch_a318_v045.sh must validate CUR_SHA before gsi_tool wipe"

    diag_txt = (OVERLAY_DIR / "gw_oww251_diag.sh").read_text(encoding="utf-8")
    assert "com.heytap.wearable.notification" in diag_txt
    assert "com.heytap.wearable.ancs" in diag_txt
    assert "baseband_ws=" in diag_txt


def test_x3_oww261_a318_v046_fault_injection_and_safety(tmp_path: Path) -> None:
    """Verify v0.4.6 P0/P1 fixes via real fault-injection tests: SemSensor disable failure & backoff/reconnect,
    exact deadline poll & timerfd fallback, Sensors21 HardwareStateReconciler AFE preempt-abort & multi-threaded
    generation concurrency & Light re-prime retry & ECG >10s termination notice, CPU partial-write reverse rollback,
    NFC NFA failure injection, Binder DeathRecipient workout cleanup, and live zero-wipe shell tests."""
    import hashlib
    import os
    import shutil
    import subprocess

    gxx = shutil.which("g++")
    assert gxx is not None

    # ------------------------------------------------------------------
    # 1. dccservice_stub: SemOpticalControlSet + computeNextSensorPollTimeoutMs + CAP_WAKE_ALARM
    # ------------------------------------------------------------------
    dcc_src = (BRIDGES_DIR / "dcc_stub" / "dccservice_stub.cpp").read_text(encoding="utf-8")
    hw_start = dcc_src.index("// BEGIN GW_V046_HOST_TESTABLE_HARDWARE_STATE")
    hw_end = dcc_src.index("// END GW_V046_HOST_TESTABLE_HARDWARE_STATE", hw_start) + len("// END GW_V046_HOST_TESTABLE_HARDWARE_STATE")
    dcc_v46_harness = tmp_path / "test_v046_dcc_hw_state.cpp"
    dcc_v46_harness.write_text(
        "#include <algorithm>\n#include <cassert>\n#include <cstdint>\n#include <cstdio>\n"
        "#include <fstream>\n#include <string>\n#include <vector>\n\n"
        + dcc_src[hw_start:hw_end] + "\n\n"
        "int main() {\n"
        "    // 1a. SemSensor disable failure MUST keep actual==true & pendingDisable()==true (NO false-OFF!),\n"
        "    //     back off exponentially, reconnect at streak>=2, and clear actual ONLY on confirmed disable!\n"
        "    SemOpticalControlSet ctrl;\n"
        "    ctrl.spo2.requested = true;\n"
        "    ctrl.spo2.noteEnableResult(true);\n"
        "    assert(ctrl.spo2.actual && !ctrl.spo2.pending() && ctrl.anyActualOn());\n"
        "    ctrl.spo2.requested = false;\n"
        "    assert(ctrl.spo2.pendingDisable() && ctrl.anyPendingDisable());\n"
        "    int disCalls = 0, reconnCalls = 0;\n"
        "    // Attempt 1 fails -> actual stays TRUE, next retry in 500ms, no reconnect yet\n"
        "    bool ok1 = ctrl.reconcilePendingDisables(1000, 35, 57, 32,\n"
        "        [&](int32_t) { ++disCalls; return false; },\n"
        "        [&]() { ++reconnCalls; return true; });\n"
        "    assert(!ok1 && disCalls == 1 && reconnCalls == 0);\n"
        "    assert(ctrl.spo2.actual && ctrl.spo2.pendingDisable() && ctrl.spo2.disableFailStreak == 1u);\n"
        "    assert(ctrl.nextDisableRetryWaitMs(1000) == 500LL);\n"
        "    // Before backoff expires (t=1200ms): must NOT hammer IPC\n"
        "    bool okEarly = ctrl.reconcilePendingDisables(1200, 35, 57, 32,\n"
        "        [&](int32_t) { ++disCalls; return true; },\n"
        "        [&]() { ++reconnCalls; return true; });\n"
        "    assert(!okEarly && disCalls == 1);\n"
        "    // Attempt 2 at t=1500ms: fails first -> streak>=2 triggers reconnect + immediate retry -> succeeds!\n"
        "    bool failOnce = true;\n"
        "    bool ok2 = ctrl.reconcilePendingDisables(1500, 35, 57, 32,\n"
        "        [&](int32_t) { ++disCalls; if (failOnce) { failOnce = false; return false; } return true; },\n"
        "        [&]() { ++reconnCalls; return true; });\n"
        "    assert(ok2 && disCalls == 3 && reconnCalls == 1);\n"
        "    assert(!ctrl.spo2.actual && !ctrl.anyPendingDisable() && !ctrl.anyActualOn());\n"
        "    assert(ctrl.nextDisableRetryWaitMs(1500) == -1LL);\n\n"
        "    // 1b. Exact deadline poll timeout: NO fixed 1000ms active polling for SpO2/HRV/Temp/bg probes;\n"
        "    //     timerfd_settime failure (!bgTimerArmed) falls back cleanly to nextBgWaitMs!\n"
        "    ActivePollDeadlineInput idle{};\n"
        "    idle.nowMs = 10000; idle.hasWakeFd = true; idle.bgTimerArmed = true;\n"
        "    assert(computeNextSensorPollTimeoutMs(idle) == -1);\n"
        "    ActivePollDeadlineInput spo2Wait = idle;\n"
        "    spo2Wait.earliestActiveDeadlineMs = 40000; // 30s left\n"
        "    assert(computeNextSensorPollTimeoutMs(spo2Wait) == 30000);\n"
        "    ActivePollDeadlineInput sportLive = idle;\n"
        "    sportLive.sportActive = true; sportLive.sportLivePushActive = true;\n"
        "    assert(computeNextSensorPollTimeoutMs(sportLive) == 1000);\n"
        "    ActivePollDeadlineInput sportPaused = idle;\n"
        "    sportPaused.sportActive = true; sportPaused.sportLivePushActive = false;\n"
        "    assert(computeNextSensorPollTimeoutMs(sportPaused) == 15000);\n"
        "    ActivePollDeadlineInput timerFallback = idle;\n"
        "    timerFallback.bgTimerArmed = false; timerFallback.nextBgWaitMs = 180000;\n"
        "    assert(computeNextSensorPollTimeoutMs(timerFallback) == 180000);\n"
        "    ActivePollDeadlineInput retryWait = idle;\n"
        "    retryWait.semDisableRetryWaitMs = 500;\n"
        "    assert(computeNextSensorPollTimeoutMs(retryWait) == 500);\n\n"
        "    // 1c. CAP_WAKE_ALARM bit 35 parser\n"
        "    uint64_t eff = 0;\n"
        "    assert(parseCapWakeAlarmFromProcStatus(\"CapEff:\\t0000000800000000\\n\", &eff) && eff == (1ULL << 35u));\n"
        "    assert(!parseCapWakeAlarmFromProcStatus(\"CapEff:\\t00000000ffffffff\\n\", &eff));\n"
        "    std::printf(\"[PASS] v0.4.6 DCC SemOpticalControlSet + exact poll deadline + CAP_WAKE_ALARM OK\\n\");\n"
        "    return 0;\n"
        "}\n",
        encoding="utf-8",
    )
    dcc_v46_exe = tmp_path / "test_v046_dcc_hw_state"
    rc = subprocess.run([gxx, "-std=c++17", "-Wall", "-Wextra", "-Wno-unused-function", "-Werror", str(dcc_v46_harness), "-o", str(dcc_v46_exe)], capture_output=True, text=True)
    assert rc.returncode == 0, f"v0.4.6 dcc hw state test compile failed:\n{rc.stderr}"
    run = subprocess.run([str(dcc_v46_exe)], capture_output=True, text=True, check=True)
    assert "[PASS] v0.4.6 DCC SemOpticalControlSet + exact poll deadline + CAP_WAKE_ALARM OK" in run.stdout
    for dcc_marker in (
        "26. Verify v0.4.6",
        "mSportOwnerBinder",
        "mSportSessionId",
        "mDispatchThread",
        "kMaxPendingDispatches",
        "opticalBlockedByPendingDisable",
        "checkEffectiveCapWakeAlarm",
        "bgTimerArmed",
    ):
        assert dcc_marker in dcc_src, f"Missing {dcc_marker} in dccservice_stub.cpp"
    assert ".detach()" not in dcc_src[dcc_src.index("void scheduleDynamicResponseAsync"):dcc_src.index("void scheduleDynamicResponseAsync") + 2500], \
        "scheduleDynamicResponseAsync must NOT spawn detached std::thread per message"

    # ------------------------------------------------------------------
    # 2. sensors21_bridge_service: HardwareStateReconciler fault injection + concurrency + Light retry + ECG notice
    # ------------------------------------------------------------------
    sens_src = (BRIDGES_DIR / "sensors_bridge" / "sensors21_bridge_service.cpp").read_text(encoding="utf-8")
    sf_start = sens_src.index("// BEGIN GW_V044_HOST_TESTABLE_SENSOR_FILTER")
    sf_end = sens_src.index("// END GW_V044_HOST_TESTABLE_SENSOR_FILTER", sf_start) + len("// END GW_V044_HOST_TESTABLE_SENSOR_FILTER")
    lc_start = sens_src.index("// BEGIN GW_V045_HOST_TESTABLE_SENSOR_LIFECYCLE")
    lc_end = sens_src.index("// END GW_V045_HOST_TESTABLE_SENSOR_LIFECYCLE", lc_start) + len("// END GW_V045_HOST_TESTABLE_SENSOR_LIFECYCLE")
    rec_start = sens_src.index("// BEGIN GW_V046_HOST_TESTABLE_HW_RECONCILER")
    rec_end = sens_src.index("// END GW_V046_HOST_TESTABLE_HW_RECONCILER", rec_start) + len("// END GW_V046_HOST_TESTABLE_HW_RECONCILER")
    sens_v46_harness = tmp_path / "test_v046_sensors_reconciler.cpp"
    sens_v46_harness.write_text(
        "#include <algorithm>\n#include <atomic>\n#include <cassert>\n#include <chrono>\n"
        "#include <cstdint>\n#include <cstdio>\n#include <cstring>\n#include <fcntl.h>\n"
        "#include <functional>\n#include <map>\n#include <mutex>\n#include <string>\n"
        "#include <thread>\n#include <unistd.h>\n#include <vector>\n\n"
        "constexpr int32_t kSamsungEcgSensorType = 69669;\n"
        "constexpr int32_t kVirtualOppoEcgHandle = 0x4f570001;\n"
        "constexpr int32_t kVirtualOppoPpgG0Handle = 0x4f570002;\n"
        "constexpr int32_t kVirtualOppoPpgIr0Handle = 0x4f570003;\n"
        "constexpr int32_t kVirtualOppoPpgR0Handle = 0x4f570004;\n\n"
        + sens_src[sf_start:sf_end] + "\n\n"
        + sens_src[lc_start:lc_end] + "\n\n"
        + sens_src[rec_start:rec_end] + "\n\n"
        "int main() {\n"
        "    BridgeHardwareHandles h{10, 11, 12, 13, 14, 15, 16};\n"
        "    HardwareStateReconciler rec;\n"
        "    BridgeDesiredHardware d{};\n"
        "    d.hr = true; d.hrRaw = true; d.light = true;\n"
        "    rec.updateDesired(h, d);\n"
        "    int64_t nowNs = 10000000000LL;\n\n"
        "    // 2a. Backend unavailable: zero actual mutations, pending()==true, zero AFE notifications\n"
        "    int afeCount = 0;\n"
        "    assert(rec.reconcile(nowNs, [] { return false; }, [](int32_t, bool) { return 0; },\n"
        "                         [&](bool) { ++afeCount; return true; }, nullptr, nullptr) == HardwareStateReconciler::kErrBackendUnavailable);\n"
        "    auto s0 = rec.snapshot();\n"
        "    assert(!s0.hr.actual && s0.hr.pending() && !s0.hrRaw.actual && !s0.light.actual && afeCount == 0);\n\n"
        "    nowNs += HardwareStateReconciler::kRetryBaseBackoffNs;\n"
        "    // Bring backend up -> converges cleanly\n"
        "    std::map<int32_t, bool> hw;\n"
        "    auto normalAct = [&](int32_t handle, bool en) -> int32_t { hw[handle] = en; return 0; };\n"
        "    assert(rec.reconcile(nowNs, [] { return true; }, normalAct, nullptr, nullptr, nullptr) == 0);\n"
        "    assert(!rec.hasPending() && hw[h.hr] && hw[h.hrRaw] && hw[h.light]);\n\n"
        "    // 2b. Request ECG while HR disable fails -> MUST ABORT immediately; ECG NEVER enabled; AFE notified OFF!\n"
        "    d.hr = false; d.hrRaw = false; d.ecg = true;\n"
        "    rec.updateDesired(h, d);\n"
        "    bool lastAfe = true;\n"
        "    int32_t rcPreemptHr = rec.reconcile(\n"
        "        nowNs,\n"
        "        [] { return true; },\n"
        "        [&](int32_t handle, bool en) -> int32_t {\n"
        "            if (handle == h.hr && !en) return -5;\n"
        "            hw[handle] = en;\n"
        "            assert(!(hw[h.ecg] && (hw[h.hr] || hw[h.hrRaw])));\n"
        "            return 0;\n"
        "        },\n"
        "        [&](bool a) { lastAfe = a; return true; }, nullptr, nullptr);\n"
        "    assert(rcPreemptHr == -5 && !hw[h.ecg] && hw[h.hr] && !lastAfe);\n"
        "    assert(!rec.snapshot().ecg.actual && rec.snapshot().hr.actual && rec.snapshot().ecg.pendingEnable());\n\n"
        "    // 2c. Advance past backoff; HR disable succeeds, HR_RAW disable fails -> MUST ABORT immediately; ECG NEVER enabled!\n"
        "    nowNs += 500000000LL;\n"
        "    int32_t rcPreemptRaw = rec.reconcile(\n"
        "        nowNs,\n"
        "        [] { return true; },\n"
        "        [&](int32_t handle, bool en) -> int32_t {\n"
        "            if (handle == h.hrRaw && !en) return -6;\n"
        "            hw[handle] = en;\n"
        "            assert(!(hw[h.ecg] && (hw[h.hr] || hw[h.hrRaw])));\n"
        "            return 0;\n"
        "        },\n"
        "        [&](bool a) { lastAfe = a; return true; }, nullptr, nullptr);\n"
        "    assert(rcPreemptRaw == -6 && !hw[h.ecg] && !hw[h.hr] && hw[h.hrRaw] && !lastAfe);\n\n"
        "    // Now advance past 2nd backoff; both HR & HR_RAW can disable -> ECG enables cleanly\n"
        "    nowNs += 1000000000LL;\n"
        "    assert(rec.reconcile(nowNs, [] { return true; }, normalAct, [&](bool a) { lastAfe = a; return true; }, nullptr, nullptr) == 0);\n"
        "    assert(hw[h.ecg] && !hw[h.hr] && !hw[h.hrRaw] && lastAfe && !rec.hasPending());\n\n"
        "    // 2d. Request HR while ECG disable fails -> MUST ABORT immediately; HR NEVER enabled while ECG is ON!\n"
        "    d.ecg = false; d.hr = true;\n"
        "    rec.updateDesired(h, d);\n"
        "    int32_t rcEcgDisFail = rec.reconcile(\n"
        "        nowNs,\n"
        "        [] { return true; },\n"
        "        [&](int32_t handle, bool en) -> int32_t {\n"
        "            if (handle == h.ecg && !en) return -7;\n"
        "            hw[handle] = en;\n"
        "            assert(!(hw[h.ecg] && (hw[h.hr] || hw[h.hrRaw])));\n"
        "            return 0;\n"
        "        },\n"
        "        [&](bool a) { lastAfe = a; return true; }, nullptr, nullptr);\n"
        "    assert(rcEcgDisFail == -7 && hw[h.ecg] && !hw[h.hr] && lastAfe);\n"
        "    assert(rec.snapshot().ecg.actual && !rec.snapshot().hr.actual);\n\n"
        "    // Advance past backoff; clean ECG disable -> HR restores\n"
        "    nowNs += 500000000LL;\n"
        "    assert(rec.reconcile(nowNs, [] { return true; }, normalAct, [&](bool a) { lastAfe = a; return true; }, nullptr, nullptr) == 0);\n"
        "    assert(!hw[h.ecg] && hw[h.hr] && !lastAfe && !rec.hasPending());\n\n"
        "    // 2e. Light sensor re-prime fault injection: disable fail, transient 2x enable fail, persistent 3x fail\n"
        "    assert(rec.reprimeLight(nowNs, [] { return true; }, [&](int32_t, bool en) { return en ? 0 : -8; }, nullptr) == -8);\n"
        "    assert(rec.snapshot().light.actual); // disable failed -> actual stayed TRUE\n"
        "    int enAttempts = 0;\n"
        "    assert(rec.reprimeLight(nowNs, [] { return true; },\n"
        "        [&](int32_t handle, bool en) -> int32_t {\n"
        "            if (!en) { hw[handle] = false; return 0; }\n"
        "            ++enAttempts;\n"
        "            if (enAttempts < 3) return -9;\n"
        "            hw[handle] = true; return 0;\n"
        "        }, nullptr) == 0);\n"
        "    assert(enAttempts == 3 && hw[h.light] && rec.snapshot().light.actual && !rec.snapshot().light.pending());\n"
        "    // Persistent enable failure leaves light.actual==false & light.pendingEnable()==true -> healed by reconcile() after backoff\n"
        "    assert(rec.reprimeLight(nowNs, [] { return true; },\n"
        "        [&](int32_t handle, bool en) -> int32_t { if (!en) { hw[handle] = false; return 0; } return -10; }, nullptr) == -10);\n"
        "    assert(!hw[h.light] && !rec.snapshot().light.actual && rec.snapshot().light.pendingEnable());\n"
        "    nowNs += 500000000LL;\n"
        "    assert(rec.reconcile(nowNs, [] { return true; }, normalAct, nullptr, nullptr, nullptr) == 0);\n"
        "    assert(hw[h.light] && rec.snapshot().light.actual && !rec.hasPending());\n\n"
        "    // 2f. Multi-threaded concurrency & rapid screen on/off stress (generation preemption + zero AFE overlap)\n"
        "    std::mutex hwMtx;\n"
        "    std::atomic<int> afeOverlapCount{0};\n"
        "    auto concurrentAct = [&](int32_t handle, bool en) -> int32_t {\n"
        "        std::lock_guard<std::mutex> lk(hwMtx);\n"
        "        hw[handle] = en;\n"
        "        if (hw[h.ecg] && (hw[h.hr] || hw[h.hrRaw])) afeOverlapCount.fetch_add(1);\n"
        "        return 0;\n"
        "    };\n"
        "    auto shortSleep = [](uint32_t) { std::this_thread::sleep_for(std::chrono::microseconds(200)); };\n"
        "    std::vector<std::thread> workers;\n"
        "    for (int t = 0; t < 4; ++t) {\n"
        "        workers.emplace_back([&, t]() {\n"
        "            for (int iter = 0; iter < 30; ++iter) {\n"
        "                BridgeDesiredHardware nd{};\n"
        "                const int mode = (iter + t) % 4;\n"
        "                nd.ecg = (mode == 1);\n"
        "                nd.hr = (mode == 2);\n"
        "                nd.hrRaw = (mode == 3);\n"
        "                nd.rotVec = ((iter % 2) == 0);\n"
        "                nd.light = ((iter % 3) != 0);\n"
        "                rec.updateDesired(h, nd);\n"
        "                (void)rec.reconcile([] { return true; }, concurrentAct, nullptr, nullptr, shortSleep);\n"
        "            }\n"
        "        });\n"
        "    }\n"
        "    for (auto& w : workers) w.join();\n"
        "    // Final reconcile guarantees exact convergence with simulated hardware state!\n"
        "    assert(rec.reconcile([] { return true; }, concurrentAct, nullptr, nullptr, nullptr) == 0);\n"
        "    assert(afeOverlapCount.load() == 0);\n"
        "    auto sFinal = rec.snapshot();\n"
        "    assert(!sFinal.anyPending());\n"
        "    assert(sFinal.ecg.actual == hw[h.ecg] && sFinal.hr.actual == hw[h.hr] &&\n"
        "           sFinal.hrRaw.actual == hw[h.hrRaw] && sFinal.rotVec.actual == hw[h.rotVec] &&\n"
        "           sFinal.light.actual == hw[h.light]);\n"
        "    assert(!(hw[h.ecg] && (hw[h.hr] || hw[h.hrRaw])));\n\n"
        "    // 2g. ECG >10s screen-off emits exactly one termination notice; <=10s brief blank emits zero!\n"
        "    constexpr int64_t kSec = 1000000000LL;\n"
        "    VirtualSensorLifecycle lc;\n"
        "    lc.setEcgSubscribed(true, 10 * kSec, false);\n"
        "    lc.evaluate(12 * kSec, true);  // brief screen off\n"
        "    lc.evaluate(18 * kSec, false); // back on in 6s <= 10s -> resumes, NO termination notice\n"
        "    assert(lc.ecgHwWanted() && !lc.consumePendingEcgTerminationNotice());\n"
        "    lc.evaluate(20 * kSec, true);  // long screen off\n"
        "    lc.evaluate(35 * kSec, false); // back on after 15s > 10s -> suspended + ONE termination notice\n"
        "    assert(!lc.ecgHwWanted() && lc.consumePendingEcgTerminationNotice() && !lc.consumePendingEcgTerminationNotice());\n"
        "    std::printf(\"[PASS] v0.4.6 HardwareStateReconciler fault-injection & concurrency OK\\n\");\n"
        "    return 0;\n"
        "}\n",
        encoding="utf-8",
    )
    sens_v46_exe = tmp_path / "test_v046_sensors_reconciler"
    rc = subprocess.run([gxx, "-std=c++17", "-Wall", "-Wextra", "-Wno-unused-function", "-Werror", str(sens_v46_harness), "-lpthread", "-o", str(sens_v46_exe)], capture_output=True, text=True)
    assert rc.returncode == 0, f"v0.4.6 sensors reconciler test compile failed:\n{rc.stderr}"
    run = subprocess.run([str(sens_v46_exe)], capture_output=True, text=True, check=True)
    assert "[PASS] v0.4.6 HardwareStateReconciler fault-injection & concurrency OK" in run.stdout
    assert "resetAllForReinit()" in sens_src
    assert "emitSingleHidlEventFromPumpThread" in sens_src

    # ------------------------------------------------------------------
    # 3. composer_drm_bridge: CpuPowerProfileController partial write failure rollback & cache invalidation
    # ------------------------------------------------------------------
    comp_src = (BRIDGES_DIR / "composer_drm_bridge" / "composer_drm_bridge.cpp").read_text(encoding="utf-8")
    cp_start = comp_src.index("// BEGIN GW_V045_HOST_TESTABLE_CPU_PROFILE")
    cp_end = comp_src.index("// END GW_V045_HOST_TESTABLE_CPU_PROFILE", cp_start) + len("// END GW_V045_HOST_TESTABLE_CPU_PROFILE")
    comp_v46_harness = tmp_path / "test_v046_cpu_rollback.cpp"
    comp_v46_harness.write_text(
        "#include <algorithm>\n#include <cassert>\n#include <cerrno>\n#include <cstdio>\n"
        "#include <cstdlib>\n#include <fcntl.h>\n#include <fstream>\n#include <string>\n"
        "#include <sys/stat.h>\n#include <unistd.h>\n#include <vector>\n\n"
        + comp_src[cp_start:cp_end] + "\n\n"
        "static void writeFile(const std::string& p, const std::string& s) {\n"
        "    std::ofstream o(p, std::ios::out | std::ios::trunc); o << s << \"\\n\";\n"
        "}\n"
        "static std::string readFile(const std::string& p) {\n"
        "    std::string out; assert(CpuPowerProfileController::readToken(p, &out)); return out;\n"
        "}\n"
        "int main(int argc, char** argv) {\n"
        "    assert(argc == 2);\n"
        "    const std::string dir = argv[1];\n"
        "    CpuProfilePaths p;\n"
        "    p.policy4ScalingMax = dir + \"/scaling_max_freq\";\n"
        "    p.policy4CpuinfoMax = dir + \"/cpuinfo_max_freq\";\n"
        "    p.policy4CpuinfoMin = dir + \"/cpuinfo_min_freq\";\n"
        "    p.policy0RelatedCpus = dir + \"/related_cpus\";\n"
        "    p.cpuPresent = dir + \"/present\";\n"
        "    p.topAppCpus = dir + \"/top_app_cpus\";\n"
        "    p.foregroundCpus = dir + \"/fg_cpus\";\n"
        "    p.baselineCache = dir + \"/baseline_cache\";\n"
        "    writeFile(p.policy4ScalingMax, \"1200000\");\n"
        "    writeFile(p.policy4CpuinfoMax, \"1600000\");\n"
        "    writeFile(p.policy4CpuinfoMin, \"400000\");\n"
        "    writeFile(p.policy0RelatedCpus, \"0 1 2 3\");\n"
        "    writeFile(p.cpuPresent, \"0-7\");\n"
        "    writeFile(p.topAppCpus, \"0-7\");\n"
        "    writeFile(p.foregroundCpus, \"0-5\");\n\n"
        "    CpuPowerProfileController ctrl(p);\n"
        "    // First establish displayOn == 1\n"
        "    auto rInit = ctrl.apply(true);\n"
        "    assert(rInit.ok && ctrl.lastAppliedDisplayOn() == 1 && !ctrl.anyNodePending());\n"
        "    // Now make scaling_max_freq read-only so screen-off writes top-app & foreground FIRST, then FAILS!\n"
        "    assert(chmod(p.policy4ScalingMax.c_str(), 0444) == 0);\n"
        "    auto rPartial = ctrl.apply(false);\n"
        "    assert(!rPartial.ok && rPartial.failedPath == p.policy4ScalingMax);\n"
        "    assert(rPartial.rolledBack && rPartial.rollbackOk);\n"
        "    // Cache MUST be invalidated (-1) AND cpusets MUST be rolled back to 0-7 / 0-5!\n"
        "    assert(ctrl.lastAppliedDisplayOn() == -1);\n"
        "    assert(readFile(p.topAppCpus) == \"0-7\" && readFile(p.foregroundCpus) == \"0-5\");\n"
        "    assert(ctrl.policy4MaxState().pending());\n"
        "    // Next screen-on apply(true) MUST NOT skip with skippedNoOp!\n"
        "    assert(chmod(p.policy4ScalingMax.c_str(), 0644) == 0);\n"
        "    auto rWake = ctrl.apply(true);\n"
        "    assert(rWake.ok && !rWake.skippedNoOp && ctrl.lastAppliedDisplayOn() == 1 && !ctrl.anyNodePending());\n"
        "    assert(readFile(p.policy4ScalingMax) == \"1200000\" && readFile(p.topAppCpus) == \"0-7\" && readFile(p.foregroundCpus) == \"0-5\");\n"
        "    std::printf(\"[PASS] v0.4.6 CpuPowerProfileController partial-write rollback & cache invalidation OK\\n\");\n"
        "    return 0;\n"
        "}\n",
        encoding="utf-8",
    )
    comp_v46_exe = tmp_path / "test_v046_cpu_rollback"
    comp_v46_dir = tmp_path / "cpu_v46_sim"
    comp_v46_dir.mkdir()
    rc = subprocess.run([gxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", str(comp_v46_harness), "-o", str(comp_v46_exe)], capture_output=True, text=True)
    assert rc.returncode == 0, f"v0.4.6 cpu rollback test compile failed:\n{rc.stderr}"
    run = subprocess.run([str(comp_v46_exe), str(comp_v46_dir)], capture_output=True, text=True, check=True)
    assert "[PASS] v0.4.6 CpuPowerProfileController partial-write rollback & cache invalidation OK" in run.stdout
    assert "bool sendSamsungPowerModeLocked(" in comp_src

    # ------------------------------------------------------------------
    # 4. nfc_nci_jni_bridge: fault injection for NFA_DisablePolling / NFA_EnablePolling / RF stop/start failures
    # ------------------------------------------------------------------
    nfc_inc = tmp_path / "nfc_v46_inc"
    nfc_inc.mkdir()
    (nfc_inc / "jni.h").write_text(
        "#pragma once\n#include <cstdint>\n#include <cstddef>\n"
        "typedef uint8_t jboolean; typedef int8_t jbyte; typedef int32_t jint; typedef int64_t jlong; typedef int32_t jsize;\n"
        "#define JNI_FALSE 0\n#define JNI_TRUE 1\n#define JNI_OK 0\n#define JNI_ERR (-1)\n#define JNI_EDETACHED (-2)\n"
        "#define JNI_VERSION_1_6 0x00010006\n#define JNIEXPORT\n#define JNICALL\n"
        "struct _jobject {}; typedef _jobject* jobject; struct _jclass : _jobject {}; typedef _jclass* jclass;\n"
        "struct _jstring : _jobject {}; typedef _jstring* jstring; struct _jarray : _jobject {}; typedef _jarray* jarray;\n"
        "struct _jbyteArray : _jarray {}; typedef _jbyteArray* jbyteArray; struct _jintArray : _jarray {}; typedef _jintArray* jintArray;\n"
        "struct _jobjectArray : _jarray {}; typedef _jobjectArray* jobjectArray;\n"
        "typedef struct _jfieldID* jfieldID; typedef struct _jmethodID* jmethodID;\n"
        "typedef struct { const char* name; const char* signature; void* fnPtr; } JNINativeMethod;\n"
        "struct JNIEnv_; typedef JNIEnv_ JNIEnv; struct JavaVM_; typedef JavaVM_ JavaVM;\n"
        "struct JNINativeInterface_ {\n"
        "  jclass (*FindClass)(JNIEnv*, const char*); jint (*RegisterNatives)(JNIEnv*, jclass, const JNINativeMethod*, jint);\n"
        "  jboolean (*ExceptionCheck)(JNIEnv*); void (*ExceptionClear)(JNIEnv*); void (*DeleteLocalRef)(JNIEnv*, jobject);\n"
        "  jclass (*GetObjectClass)(JNIEnv*, jobject); jobject (*NewGlobalRef)(JNIEnv*, jobject); void (*DeleteGlobalRef)(JNIEnv*, jobject);\n"
        "  jmethodID (*GetMethodID)(JNIEnv*, jclass, const char*, const char*); jfieldID (*GetFieldID)(JNIEnv*, jclass, const char*, const char*);\n"
        "  jint (*GetIntField)(JNIEnv*, jobject, jfieldID); void (*SetIntField)(JNIEnv*, jobject, jfieldID, jint);\n"
        "  jint (*GetArrayLength)(JNIEnv*, jarray); void (*GetByteArrayRegion)(JNIEnv*, jbyteArray, jsize, jsize, jbyte*);\n"
        "  jbyteArray (*NewByteArray)(JNIEnv*, jsize); void (*SetByteArrayRegion)(JNIEnv*, jbyteArray, jsize, jsize, const jbyte*);\n"
        "  jintArray (*NewIntArray)(JNIEnv*, jsize); void (*SetIntArrayRegion)(JNIEnv*, jintArray, jsize, jsize, const jint*);\n"
        "  jobject (*NewObject)(JNIEnv*, jclass, jmethodID, ...); void (*CallVoidMethod)(JNIEnv*, jobject, jmethodID, ...);\n"
        "  const char* (*GetStringUTFChars)(JNIEnv*, jstring, jboolean*); void (*ReleaseStringUTFChars)(JNIEnv*, jstring, const char*);\n"
        "};\n"
        "struct JNIEnv_ {\n"
        "  const JNINativeInterface_* f;\n"
        "  jclass FindClass(const char* n) { return f->FindClass(this, n); }\n"
        "  jint RegisterNatives(jclass c, const JNINativeMethod* m, jint k) { return f->RegisterNatives(this, c, m, k); }\n"
        "  jboolean ExceptionCheck() { return f->ExceptionCheck(this); } void ExceptionClear() { f->ExceptionClear(this); }\n"
        "  void DeleteLocalRef(jobject o) { f->DeleteLocalRef(this, o); }\n"
        "  jclass GetObjectClass(jobject o) { return f->GetObjectClass(this, o); }\n"
        "  jobject NewGlobalRef(jobject o) { return f->NewGlobalRef(this, o); } void DeleteGlobalRef(jobject o) { f->DeleteGlobalRef(this, o); }\n"
        "  jmethodID GetMethodID(jclass c, const char* n, const char* s) { return f->GetMethodID(this, c, n, s); }\n"
        "  jfieldID GetFieldID(jclass c, const char* n, const char* s) { return f->GetFieldID(this, c, n, s); }\n"
        "  jint GetIntField(jobject o, jfieldID id) { return f->GetIntField(this, o, id); }\n"
        "  void SetIntField(jobject o, jfieldID id, jint v) { f->SetIntField(this, o, id, v); }\n"
        "  void SetLongField(jobject, jfieldID, jlong) {}\n"
        "  void SetObjectField(jobject, jfieldID, jobject) {}\n"
        "  jint GetArrayLength(jarray a) { return f->GetArrayLength ? f->GetArrayLength(this, a) : 0; }\n"
        "  void GetByteArrayRegion(jbyteArray a, jsize s, jsize l, jbyte* b) { if (f->GetByteArrayRegion) f->GetByteArrayRegion(this, a, s, l, b); }\n"
        "  jbyteArray NewByteArray(jsize l) { return f->NewByteArray ? f->NewByteArray(this, l) : nullptr; }\n"
        "  void SetByteArrayRegion(jbyteArray a, jsize s, jsize l, const jbyte* b) { if (f->SetByteArrayRegion) f->SetByteArrayRegion(this, a, s, l, b); }\n"
        "  jintArray NewIntArray(jsize l) { return f->NewIntArray ? f->NewIntArray(this, l) : nullptr; }\n"
        "  void SetIntArrayRegion(jintArray a, jsize s, jsize l, const jint* b) { if (f->SetIntArrayRegion) f->SetIntArrayRegion(this, a, s, l, b); }\n"
        "  jobjectArray NewObjectArray(jsize, jclass, jobject) { return nullptr; }\n"
        "  void SetObjectArrayElement(jobjectArray, jsize, jobject) {}\n"
        "  jstring NewStringUTF(const char*) { return nullptr; }\n"
        "  template<typename... A> jobject NewObject(jclass c, jmethodID m, A...) { return f->NewObject ? f->NewObject(this, c, m) : nullptr; }\n"
        "  template<typename... A> void CallVoidMethod(jobject o, jmethodID m, A...) { if (f->CallVoidMethod) f->CallVoidMethod(this, o, m); }\n"
        "  const char* GetStringUTFChars(jstring s, jboolean* c) { return f->GetStringUTFChars ? f->GetStringUTFChars(this, s, c) : \"\"; }\n"
        "  void ReleaseStringUTFChars(jstring s, const char* c) { if (f->ReleaseStringUTFChars) f->ReleaseStringUTFChars(this, s, c); }\n"
        "};\n"
        "struct JNIInvokeInterface_ { jint (*GetEnv)(JavaVM*, void**, jint); jint (*AttachCurrentThread)(JavaVM*, void**, void*); jint (*DetachCurrentThread)(JavaVM*); };\n"
        "struct JavaVM_ {\n"
        "  const JNIInvokeInterface_* f;\n"
        "  jint GetEnv(void** p, jint v) { return f->GetEnv(this, p, v); }\n"
        "  jint AttachCurrentThread(void** p, void* a) { return f->AttachCurrentThread ? f->AttachCurrentThread(this, p, a) : JNI_OK; }\n"
        "  jint DetachCurrentThread() { return f->DetachCurrentThread ? f->DetachCurrentThread(this) : JNI_OK; }\n"
        "};\n"
        "extern \"C\" jint JNI_OnLoad(JavaVM* vm, void* reserved);\n",
        encoding="utf-8",
    )
    nfc_v46_driver = tmp_path / "test_v046_nfc_faults.cpp"
    nfc_v46_driver.write_text(
        "#include <jni.h>\n#include <cassert>\n#include <cstdint>\n#include <cstdio>\n#include <map>\n#include <string>\n#include <vector>\n"
        "struct tHAL_NFC_ENTRY {}; struct tNFA_DM_CBACK_DATA { uint8_t status; };\n"
        "struct tNFA_CONN_EVT_DATA { uint8_t status; }; struct tNFA_EE_CBACK_DATA { uint8_t status; }; struct tNFA_EE_INFO {};\n"
        "using tNFA_DM_CBACK = void (*)(uint8_t, tNFA_DM_CBACK_DATA*);\n"
        "using tNFA_CONN_CBACK = void (*)(uint8_t, tNFA_CONN_EVT_DATA*);\n"
        "using tNFA_EE_CBACK = void (*)(uint8_t, tNFA_EE_CBACK_DATA*);\n"
        "class NfcAdaptation { public: static NfcAdaptation& GetInstance(); void Initialize(); void Finalize(); tHAL_NFC_ENTRY* GetHalEntryFuncs(); void FactoryReset(); void DeviceShutdown(); };\n"
        "static tHAL_NFC_ENTRY gHal{};\n"
        "NfcAdaptation& NfcAdaptation::GetInstance() { static NfcAdaptation s; return s; }\n"
        "void NfcAdaptation::Initialize() {} void NfcAdaptation::Finalize() {} tHAL_NFC_ENTRY* NfcAdaptation::GetHalEntryFuncs() { return &gHal; } void NfcAdaptation::FactoryReset() {} void NfcAdaptation::DeviceShutdown() {}\n"
        "static tNFA_DM_CBACK gDmCb = nullptr; static tNFA_CONN_CBACK gConnCb = nullptr; static tNFA_EE_CBACK gEeCb = nullptr;\n"
        "static std::vector<std::string> gLog;\n"
        "static bool gFailDisablePoll = false, gFailEnablePoll = false, gFailStopRf = false, gFailStartRf = false;\n"
        "void NFA_Init(tHAL_NFC_ENTRY*) {}\n"
        "uint8_t NFA_Enable(tNFA_DM_CBACK dm, tNFA_CONN_CBACK cn) { gDmCb = dm; gConnCb = cn; if (dm) { tNFA_DM_CBACK_DATA d{0}; dm(0, &d); } return 0; }\n"
        "uint8_t NFA_Disable(bool) { if (gDmCb) { tNFA_DM_CBACK_DATA d{0}; gDmCb(1, &d); } return 0; }\n"
        "uint8_t NFA_SetConfig(uint8_t, uint8_t, uint8_t*) { return 0; } uint8_t NFA_GetConfig(uint8_t, uint8_t*) { return 0; }\n"
        "uint8_t NFA_EeRegister(tNFA_EE_CBACK cb) { gEeCb = cb; return 0; } uint8_t NFA_EeDeregister(tNFA_EE_CBACK) { return 0; }\n"
        "uint8_t NFA_EeGetInfo(uint8_t* n, tNFA_EE_INFO*) { if (n) *n = 0; return 0; }\n"
        "uint8_t NFA_EeUpdateNow() { if (gEeCb) { tNFA_EE_CBACK_DATA d{0}; gEeCb(16, &d); } return 0; }\n"
        "uint8_t NFA_EeAddAidRouting(uint16_t, uint8_t, uint8_t*, uint8_t, uint8_t) { return 0; }\n"
        "uint8_t NFA_EeRemoveAidRouting(uint8_t, uint8_t*) { return 0; }\n"
        "uint8_t NFA_EeSetDefaultTechRouting(uint16_t, uint16_t, uint16_t, uint16_t, uint16_t, uint16_t, uint16_t) { return 0; }\n"
        "uint8_t NFA_EeClearDefaultTechRouting(uint16_t, uint16_t) { return 0; }\n"
        "uint8_t NFA_EeSetDefaultProtoRouting(uint16_t, uint8_t, uint8_t, uint8_t, uint8_t, uint8_t, uint8_t) { return 0; }\n"
        "uint8_t NFA_EeClearDefaultProtoRouting(uint16_t, uint8_t) { return 0; }\n"
        "uint8_t NFA_EnablePolling(uint16_t) { gLog.push_back(\"ENABLE_POLL\"); if (gFailEnablePoll) return 3; if (gConnCb) { tNFA_CONN_EVT_DATA d{0}; gConnCb(0, &d); } return 0; }\n"
        "uint8_t NFA_DisablePolling() { gLog.push_back(\"DISABLE_POLL\"); if (gFailDisablePoll) return 3; if (gConnCb) { tNFA_CONN_EVT_DATA d{0}; gConnCb(1, &d); } return 0; }\n"
        "uint8_t NFA_EnableListening() { return 0; } uint8_t NFA_DisableListening() { return 0; }\n"
        "uint8_t NFA_StartRfDiscovery() { gLog.push_back(\"START_DISC\"); if (gFailStartRf) return 3; if (gConnCb) { tNFA_CONN_EVT_DATA d{0}; gConnCb(30, &d); } return 0; }\n"
        "uint8_t NFA_StopRfDiscovery() { gLog.push_back(\"STOP_DISC\"); if (gFailStopRf) return 3; if (gConnCb) { tNFA_CONN_EVT_DATA d{0}; gConnCb(31, &d); } return 0; }\n"
        "uint8_t NFA_Select(uint8_t, uint8_t, uint8_t) { return 0; } uint8_t NFA_Deactivate(bool) { return 0; }\n"
        "uint8_t NFA_SendRawFrame(uint8_t*, uint16_t, uint16_t) { return 0; } uint8_t NFA_GetNCIVersion() { return 0x20; }\n"
        "uint16_t NFA_GetAidTableSize() { return 1024; } uint16_t NFA_GetRemainingAidTableSize() { return 1024; }\n"
        "uint8_t NFA_SetPowerSubStateForScreenState(uint8_t st) { gLog.push_back(\"PWR_\" + std::to_string(st)); return 0; }\n"
        "uint8_t NFA_RwDetectNDef() { return 0; } uint8_t NFA_RwReadNDef() { return 0; } uint8_t NFA_RwWriteNDef(uint8_t*, uint32_t) { return 0; }\n"
        "uint8_t NFA_RwPresenceCheck(uint8_t) { return 0; } uint8_t NFA_RwFormatTag() { return 0; } uint8_t NFA_RwSetTagReadOnly(bool) { return 0; }\n"
        "uint8_t NFA_EeAddSystemCodeRouting(uint16_t, uint16_t, uint8_t) { return 0; } uint8_t NFA_EeRemoveSystemCodeRouting(uint16_t) { return 0; }\n"
        "uint8_t NFA_EeAddT4tNfceeRouting(uint16_t, uint8_t, uint8_t, uint8_t, uint8_t, uint8_t, uint8_t) { return 0; } uint8_t NFA_EeClearT4tNfceeRouting(uint16_t) { return 0; }\n"
        "static std::map<std::string, std::map<std::string, void*>> gReg; static std::vector<std::string> gCls;\n"
        "static jclass mFind(JNIEnv*, const char* n) { gCls.emplace_back(n); return reinterpret_cast<jclass>(static_cast<uintptr_t>(gCls.size())); }\n"
        "static jint mReg(JNIEnv*, jclass c, const JNINativeMethod* m, jint n) { const auto& cn = gCls.at(reinterpret_cast<uintptr_t>(c) - 1u); for (jint i = 0; i < n; ++i) gReg[cn][std::string(m[i].name) + m[i].signature] = m[i].fnPtr; return JNI_OK; }\n"
        "static jboolean mEx(JNIEnv*) { return JNI_FALSE; } static void mClr(JNIEnv*) {} static void mDel(JNIEnv*, jobject) {}\n"
        "static jclass mCls(JNIEnv*, jobject) { return reinterpret_cast<jclass>(1); } static jobject mNewG(JNIEnv*, jobject o) { return o; }\n"
        "static jmethodID mMid(JNIEnv*, jclass, const char*, const char*) { return reinterpret_cast<jmethodID>(1); }\n"
        "static jfieldID mFid(JNIEnv*, jclass, const char*, const char*) { return reinterpret_cast<jfieldID>(1); }\n"
        "static jint mGetI(JNIEnv*, jobject, jfieldID) { return 0; } static void mSetI(JNIEnv*, jobject, jfieldID, jint) {} static void mCall(JNIEnv*, jobject, jmethodID, ...) {}\n"
        "static JNINativeInterface_ gEF{}; static JNIEnv_ gE{&gEF};\n"
        "static jint mGetEnv(JavaVM*, void** p, jint) { *p = &gE; return JNI_OK; }\n"
        "static JNIInvokeInterface_ gVF{mGetEnv, nullptr, nullptr}; static JavaVM_ gV{&gVF};\n"
        "int main() {\n"
        "    gEF.FindClass = mFind; gEF.RegisterNatives = mReg; gEF.ExceptionCheck = mEx; gEF.ExceptionClear = mClr;\n"
        "    gEF.DeleteLocalRef = mDel; gEF.GetObjectClass = mCls; gEF.NewGlobalRef = mNewG; gEF.DeleteGlobalRef = mDel;\n"
        "    gEF.GetMethodID = mMid; gEF.GetFieldID = mFid; gEF.GetIntField = mGetI; gEF.SetIntField = mSetI; gEF.CallVoidMethod = mCall;\n"
        "    assert(JNI_OnLoad(&gV, nullptr) == JNI_VERSION_1_6);\n"
        "    auto& mgr = gReg[\"com/android/nfc/dhimpl/NativeNfcManager\"];\n"
        "    using InitFn = jboolean (*)(JNIEnv*, jobject);\n"
        "    using EnDiscFn = void (*)(JNIEnv*, jobject, jint, jboolean, jboolean, jboolean, jboolean, jboolean);\n"
        "    using DisDiscFn = void (*)(JNIEnv*, jobject);\n"
        "    using ScrFn = void (*)(JNIEnv*, jobject, jint);\n"
        "    assert(reinterpret_cast<InitFn>(mgr[\"doInitialize()Z\"])(&gE, nullptr) == JNI_TRUE);\n"
        "    reinterpret_cast<EnDiscFn>(mgr[\"doEnableDiscovery(IZZZZZ)V\"])(&gE, nullptr, 0x0F, 0, 0, 1, 0, 0);\n"
        "    // Fault A: NFA_DisablePolling fails on screen-off -> MUST NOT set pollingPausedForScreenOff=true!\n"
        "    gFailDisablePoll = true; gLog.clear();\n"
        "    reinterpret_cast<ScrFn>(mgr[\"doSetScreenState(I)V\"])(&gE, nullptr, 0x02);\n"
        "    gFailDisablePoll = false; gLog.clear();\n"
        "    reinterpret_cast<ScrFn>(mgr[\"doSetScreenState(I)V\"])(&gE, nullptr, 0x02);\n"
        "    assert(gLog.size() == 4u && gLog[1] == \"DISABLE_POLL\");\n"
        "    // Fault B: NFA_EnablePolling fails on screen-on -> MUST RETAIN pollingPausedForScreenOff=true for retry!\n"
        "    gFailEnablePoll = true; gLog.clear();\n"
        "    reinterpret_cast<ScrFn>(mgr[\"doSetScreenState(I)V\"])(&gE, nullptr, 0x08);\n"
        "    assert(gLog.size() == 4u && gLog[2] == \"ENABLE_POLL\");\n"
        "    gFailEnablePoll = false; gLog.clear();\n"
        "    reinterpret_cast<ScrFn>(mgr[\"doSetScreenState(I)V\"])(&gE, nullptr, 0x08);\n"
        "    assert(gLog.size() == 4u && gLog[2] == \"ENABLE_POLL\");\n"
        "    // Fault C: Reader-only StopRfDiscovery fails on screen-off -> stays unpaused; StartRfDiscovery fails on screen-on -> retries!\n"
        "    reinterpret_cast<DisDiscFn>(mgr[\"disableDiscovery()V\"])(&gE, nullptr);\n"
        "    reinterpret_cast<EnDiscFn>(mgr[\"doEnableDiscovery(IZZZZZ)V\"])(&gE, nullptr, 0x0F, 0, 1, 0, 0, 0);\n"
        "    gFailStopRf = true; gLog.clear();\n"
        "    reinterpret_cast<ScrFn>(mgr[\"doSetScreenState(I)V\"])(&gE, nullptr, 0x02);\n"
        "    gFailStopRf = false; gLog.clear();\n"
        "    reinterpret_cast<ScrFn>(mgr[\"doSetScreenState(I)V\"])(&gE, nullptr, 0x02);\n"
        "    assert(gLog.size() == 2u && gLog[0] == \"STOP_DISC\");\n"
        "    gFailStartRf = true; gLog.clear();\n"
        "    reinterpret_cast<ScrFn>(mgr[\"doSetScreenState(I)V\"])(&gE, nullptr, 0x08);\n"
        "    assert(gLog.size() == 2u && gLog[1] == \"START_DISC\");\n"
        "    gFailStartRf = false; gLog.clear();\n"
        "    reinterpret_cast<ScrFn>(mgr[\"doSetScreenState(I)V\"])(&gE, nullptr, 0x08);\n"
        "    assert(gLog.size() == 2u && gLog[1] == \"START_DISC\");\n"
        "    std::printf(\"[PASS] v0.4.6 NFC NFA failure injection & retry state preservation OK\\n\");\n"
        "    return 0;\n"
        "}\n",
        encoding="utf-8",
    )
    nfc_v46_exe = tmp_path / "test_v046_nfc_faults"
    nfc_src_path = (BRIDGES_DIR / "nfc_bridge" / "nfc_nci_jni_bridge.cpp").resolve()
    rc = subprocess.run(
        [gxx, "-std=c++17", "-Wall", "-Wextra", "-Wno-unused-parameter", "-DGW_NFC_JNI_HOST_TEST",
         f"-I{nfc_inc}", str(nfc_src_path), str(nfc_v46_driver), "-lpthread", "-o", str(nfc_v46_exe)],
        capture_output=True, text=True,
    )
    assert rc.returncode == 0, f"v0.4.6 nfc fault test compile failed:\n{rc.stderr}"
    run = subprocess.run([str(nfc_v46_exe)], capture_output=True, text=True, check=True)
    assert "[PASS] v0.4.6 NFC NFA failure injection & retry state preservation OK" in run.stdout

    # ------------------------------------------------------------------
    # 5. Live shell execution fault-injection tests for BOTH apply_patch_a318_v045.sh & apply_patch_a318_v046.sh
    # ------------------------------------------------------------------
    patch_v45 = REPO_ROOT / "porting" / "oppo-watch-x3-cn" / "apply_patch_a318_v045.sh"
    patch_v46 = REPO_ROOT / "porting" / "oppo-watch-x3-cn" / "apply_patch_a318_v046.sh"
    for pscript in (patch_v45, patch_v46):
        assert pscript.is_file() and os.access(pscript, os.X_OK), f"{pscript.name} must exist and be executable"
        assert subprocess.run(["sh", "-n", str(pscript)], capture_output=True, text=True).returncode == 0

    def run_patcher_scenario(
        script_src: Path,
        is_v46: bool,
        gsi_status_mode: str,
        enable_rc: int = 0,
        post_enable_status: str = "enabled",
        extra_args: list[str] | None = None,
    ) -> tuple[subprocess.CompletedProcess[str], Path, Path]:
        sc_dir = tmp_path / f"sc_{script_src.stem}_{gsi_status_mode}_{enable_rc}_{post_enable_status}"
        patch_dir = sc_dir / "patch"
        sdcard_dir = sc_dir / "sdcard"
        target_dir = sdcard_dir / ("oww261_a318_stage2_v0.4.5" if is_v46 else "oww261_a318_stage2_v0.4.4")
        dsu_dir = sc_dir / "dsu"
        tmp_dir = sc_dir / "tmp"
        mock_bin = sc_dir / "mock_bin"
        for d in (patch_dir, target_dir, dsu_dir, tmp_dir, mock_bin):
            d.mkdir(parents=True, exist_ok=True)

        script_copy = patch_dir / script_src.name
        shutil.copy2(script_src, script_copy)

        v_old_bytes = b"OLD_SYSTEM_IMAGE_PAYLOAD_V045" if is_v46 else b"OLD_SYSTEM_IMAGE_PAYLOAD_V044"
        v_new_bytes = b"NEW_SYSTEM_IMAGE_PAYLOAD_V046" if is_v46 else b"NEW_SYSTEM_IMAGE_PAYLOAD_V045"
        v_old_sha = hashlib.sha256(v_old_bytes).hexdigest()
        v_new_sha = hashlib.sha256(v_new_bytes).hexdigest()
        sext_bytes = b"SEXT_IMG"
        prod_bytes = b"PROD_IMG"
        sext_sha = hashlib.sha256(sext_bytes).hexdigest()
        prod_sha = hashlib.sha256(prod_bytes).hexdigest()

        (target_dir / "system.img").write_bytes(v_old_bytes)
        (target_dir / "system_ext.img").write_bytes(sext_bytes)
        (target_dir / "product.img").write_bytes(prod_bytes)
        (target_dir / "dsu_install_on_watch.sh").write_text("#!/bin/sh\nexit 0\n", encoding="utf-8")
        wipe_sentinel = sc_dir / "INSTALL_SH_CALLED"
        (target_dir / "install.sh").write_text(
            f"#!/bin/sh\ntouch '{wipe_sentinel}'\nexit 0\n", encoding="utf-8",
        )
        os.chmod(target_dir / "install.sh", 0o755)

        if is_v46:
            (patch_dir / "system_a318_v045_to_v046.bdp").write_bytes(v_new_bytes)
            (patch_dir / "v046_release.env").write_text(
                f'V045_SYS_SHA="{v_old_sha}"\n'
                f'V046_SYS_SHA="{v_new_sha}"\n'
                f'V045_SEXT_SHA="{sext_sha}"\n'
                f'V045_PROD_SHA="{prod_sha}"\n',
                encoding="utf-8",
            )
        else:
            # v045 patcher uses hardcoded V044_SYS_SHA; place target already at V045_SYS_SHA to test DSU gates cleanly
            (target_dir / "system.img").write_bytes(v_new_bytes)
            (patch_dir / "system_a318_v044_to_v045.bdp").write_bytes(v_new_bytes)
            (patch_dir / "v045_release.env").write_text(
                f'V045_SYS_SHA="{v_new_sha}"\n'
                f'V045_SEXT_SHA="{sext_sha}"\n'
                f'V045_PROD_SHA="{prod_sha}"\n',
                encoding="utf-8",
            )

        applier = patch_dir / "blkdelta_apply"
        applier.write_text("#!/bin/sh\ncp \"$2\" \"$3\"\n", encoding="utf-8")
        os.chmod(applier, 0o755)

        gsi_log = sc_dir / "gsi_tool.log"
        gsi_state = sc_dir / "gsi_enabled_flag"
        mock_id = mock_bin / "id"
        mock_id.write_text("#!/bin/sh\nif [ \"$1\" = \"-u\" ]; then echo 0; else echo root; fi\n", encoding="utf-8")
        os.chmod(mock_id, 0o755)
        mock_ge = mock_bin / "getenforce"
        mock_ge.write_text("#!/bin/sh\necho Permissive\n", encoding="utf-8")
        os.chmod(mock_ge, 0o755)
        mock_df = mock_bin / "df"
        mock_df.write_text("#!/bin/sh\necho 'Filesystem 1024-blocks Used Available Capacity Mounted'\necho '/dev/fake 9999999 1000000 8000000 10% /sdcard'\n", encoding="utf-8")
        os.chmod(mock_df, 0o755)
        mock_gsi = mock_bin / "gsi_tool"
        mock_gsi.write_text(
            "#!/bin/sh\n"
            f"echo \"$*\" >> '{gsi_log}'\n"
            "cmd=\"$1\"\n"
            "case \"$cmd\" in\n"
            "  status)\n"
            f"    if [ -f '{gsi_state}' ]; then echo '{post_enable_status}'; exit 0; fi\n"
            f"    case '{gsi_status_mode}' in\n"
            "      fail) echo 'binder error' >&2; exit 1 ;;\n"
            "      unknown) echo 'not running'; exit 0 ;;\n"
            "      installed) echo 'installed'; exit 0 ;;\n"
            "    esac\n"
            "    ;;\n"
            "  create-partition) cat >/dev/null; exit 0 ;;\n"
            "  enable)\n"
            f"    touch '{gsi_state}'\n"
            f"    exit {enable_rc}\n"
            "    ;;\n"
            "  cancel|wipe) exit 0 ;;\n"
            "esac\n",
            encoding="utf-8",
        )
        os.chmod(mock_gsi, 0o755)

        env = os.environ.copy()
        env["OWW_TEST_PATH_PREFIX"] = str(mock_bin)
        env["OWW_DSU_INSTALL_DIR"] = str(dsu_dir)
        env["OWW_SDCARD_ROOT"] = str(sdcard_dir)
        env["OWW_TMP_ROOT"] = str(tmp_dir)
        proc = subprocess.run(
            ["sh", str(script_copy)] + (extra_args or []),
            env=env, capture_output=True, text=True,
        )
        return proc, gsi_log, wipe_sentinel

    for script_src, is_v46 in ((patch_v45, False), (patch_v46, True)):
        # Case A: gsi_tool status fails -> MUST abort, NEVER wipe, NEVER call install.sh!
        p_fail, log_fail, sent_fail = run_patcher_scenario(script_src, is_v46, "fail")
        assert p_fail.returncode != 0, f"{script_src.name} must fail when gsi_tool status fails"
        assert not sent_fail.exists(), f"{script_src.name} implicitly called install.sh (wipe risk!)"
        assert "wipe" not in log_fail.read_text(encoding="utf-8")

        # Case B: gsi_tool status unrecognized ("not running") without --wipe -> MUST abort, NEVER call install.sh!
        p_unk, log_unk, sent_unk = run_patcher_scenario(script_src, is_v46, "unknown")
        assert p_unk.returncode != 0, f"{script_src.name} must fail on unrecognized gsi_tool status without --wipe"
        assert not sent_unk.exists(), f"{script_src.name} implicitly called install.sh on unknown status!"
        assert "wipe" not in log_unk.read_text(encoding="utf-8")

        # Case C: gsi_tool enable --single-boot exits non-zero -> MUST fail and NEVER print [SUCCESS]!
        p_en_fail, _, sent_en = run_patcher_scenario(script_src, is_v46, "installed", enable_rc=1)
        assert p_en_fail.returncode != 0 and "[SUCCESS]" not in p_en_fail.stdout
        assert not sent_en.exists()

        # Case D: gsi_tool enable returns 0, but final gsi_tool status still reports disabled -> MUST fail!
        p_dis, _, sent_dis = run_patcher_scenario(script_src, is_v46, "installed", enable_rc=0, post_enable_status="disabled")
        assert p_dis.returncode != 0 and "[SUCCESS]" not in p_dis.stdout
        assert not sent_dis.exists()

        # Case E: Clean zero-wipe upgrade succeeds, verifies final enabled status, never wipes or calls install.sh!
        p_ok, log_ok, sent_ok = run_patcher_scenario(script_src, is_v46, "installed", enable_rc=0, post_enable_status="enabled")
        assert p_ok.returncode == 0, f"{script_src.name} zero-wipe happy path failed:\n{p_ok.stdout}\n{p_ok.stderr}"
        assert "[SUCCESS]" in p_ok.stdout
        assert not sent_ok.exists()
        log_txt = log_ok.read_text(encoding="utf-8")
        assert "create-partition" in log_txt and "enable --single-boot" in log_txt and "wipe" not in log_txt


def test_x3_oww261_a318_v047_cross_process_afe_rollback_and_dsu_parser(tmp_path: Path) -> None:
    """Verify v0.4.7 fixes via real fault-injection execution reproducing every v0.4.6 audit finding:
    1. Cross-process abstract UNIX DGRAM AFE4510S bidirectional ACK (`GWEV` -> `GWAK` OK/BUSY):
       SpO2 disable failure (500ms retry in DCC) forces `GWAK BUSY` so Sensors HAL NEVER enables ECG at t+35ms,
       backs off 500ms, and enables ECG ONLY after DCC confirms SpO2.actual==0 with `GWAK OK`; plus
       SendError/Timeout abort and `mAfeReleasePending` resync on lost AFE OFF notifications.
    2. HardwareStateReconciler exponential backoff (500ms -> 1s -> 2s -> 4s -> 8s -> 60s isolation),
       eliminating the 50ms (20 Hz) retry storm and preventing a broken sensor from stalling unrelated channels.
    3. CpuPowerProfileController write-succeeds-then-readback-fails rollback (both injected readback fail
       restoring 1200000 with rollbackOk=1, real chmod 0222 write-only node restoring 1200000 on disk with
       rollbackOk=0 because unverified, and double rollback failure reporting rollbackOk=0).
    4. Priority MCU async dispatch queue coalescing telemetry and protecting critical control responses.
    5. Live shell execution of v045/v046/v047 patchers: strict rejection of `not installed`, `not enabled`,
       `installed\\nnot enabled`, `normal`, and SHA-256-matched directory selection skipping stale first folders.
    6. SELinux self unix_dgram_socket rule + eSIM/cellular/thermal safety preservation.
    """
    import hashlib
    import os
    import shutil
    import subprocess

    gxx = shutil.which("g++")
    assert gxx is not None

    dcc_src = (PORT_DIR / "hal_bridges" / "dcc_stub" / "dccservice_stub.cpp").read_text(encoding="utf-8")
    sens_src = (PORT_DIR / "hal_bridges" / "sensors_bridge" / "sensors21_bridge_service.cpp").read_text(encoding="utf-8")
    comp_src = (PORT_DIR / "hal_bridges" / "composer_drm_bridge" / "composer_drm_bridge.cpp").read_text(encoding="utf-8")
    se_src = (PORT_DIR / "selinux" / "generate_202504_bridge.py").read_text(encoding="utf-8")

    # ------------------------------------------------------------------
    # 1 & 2. Cross-process UNIX DGRAM AFE handshake + SpO2 disable-fail race +
    #        exponential backoff (500ms..8s -> 60s fault isolation) + lost AFE OFF retry
    # ------------------------------------------------------------------
    hw_start = dcc_src.index("// BEGIN GW_V046_HOST_TESTABLE_HARDWARE_STATE")
    hw_end = dcc_src.index("// END GW_V046_HOST_TESTABLE_HARDWARE_STATE", hw_start) + len("// END GW_V046_HOST_TESTABLE_HARDWARE_STATE")
    afe_start = sens_src.index("// BEGIN GW_V047_HOST_TESTABLE_AFE_HANDSHAKE")
    afe_end = sens_src.index("// END GW_V047_HOST_TESTABLE_AFE_HANDSHAKE", afe_start) + len("// END GW_V047_HOST_TESTABLE_AFE_HANDSHAKE")
    rec_start = sens_src.index("// BEGIN GW_V046_HOST_TESTABLE_HW_RECONCILER")
    rec_end = sens_src.index("// END GW_V046_HOST_TESTABLE_HW_RECONCILER", rec_start) + len("// END GW_V046_HOST_TESTABLE_HW_RECONCILER")

    afe_harness = tmp_path / "test_v047_afe_and_backoff.cpp"
    afe_harness.write_text(
        "#include <algorithm>\n#include <atomic>\n#include <cassert>\n#include <cerrno>\n"
        "#include <chrono>\n#include <cstddef>\n#include <cstdint>\n#include <cstdio>\n"
        "#include <cstring>\n#include <fstream>\n#include <functional>\n#include <map>\n"
        "#include <mutex>\n#include <poll.h>\n#include <string>\n#include <sys/socket.h>\n"
        "#include <sys/un.h>\n#include <thread>\n#include <time.h>\n#include <unistd.h>\n"
        "#include <vector>\n\n"
        + dcc_src[hw_start:hw_end] + "\n\n"
        + sens_src[afe_start:afe_end] + "\n\n"
        + sens_src[rec_start:rec_end] + "\n\n"
        "int main() {\n"
        "    constexpr int64_t kMs = 1000000LL;\n"
        "    // 1a. Live abstract UNIX DGRAM bidirectional AFE ACK reproducing SpO2 disable failure -> 500ms retry:\n"
        "    //     Previously at t=1035ms Sensors HAL enabled ECG while SpO2.actual=1 & pendingDisable=1!\n"
        "    char sockName[64];\n"
        "    std::snprintf(sockName, sizeof(sockName), \"gw_v047_afe_test_%d\", static_cast<int>(getpid()));\n"
        "    std::mutex dccMtx;\n"
        "    SemOpticalControlSet dccSem{};\n"
        "    dccSem.spo2.requested = true;\n"
        "    dccSem.spo2.noteEnableResult(true); // SpO2 hardware is ON!\n"
        "    int64_t dccClockMs = 1000;\n"
        "    bool spo2DisableShouldFail = true;\n"
        "    int spo2DisableCalls = 0;\n"
        "    int spo2ReconnectCalls = 0;\n"
        "    std::atomic<bool> stopServer{false};\n"
        "    std::atomic<bool> serverReady{false};\n"
        "    std::atomic<int> busyAcksSent{0};\n"
        "    std::atomic<int> okAcksSent{0};\n\n"
        "    std::thread dccThread([&]() {\n"
        "        int sfd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);\n"
        "        assert(sfd >= 0);\n"
        "        sockaddr_un addr{};\n"
        "        addr.sun_family = AF_UNIX;\n"
        "        addr.sun_path[0] = '\\0';\n"
        "        const size_t nlen = std::strlen(sockName);\n"
        "        std::memcpy(addr.sun_path + 1, sockName, nlen);\n"
        "        const socklen_t alen = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1u + nlen);\n"
        "        assert(bind(sfd, reinterpret_cast<const sockaddr*>(&addr), alen) == 0);\n"
        "        serverReady.store(true);\n"
        "        while (!stopServer.load()) {\n"
        "            struct pollfd pfd{sfd, POLLIN, 0};\n"
        "            if (poll(&pfd, 1, 20) <= 0) continue;\n"
        "            uint8_t buf[32];\n"
        "            sockaddr_un peer{};\n"
        "            socklen_t peerLen = sizeof(peer);\n"
        "            ssize_t rn = recvfrom(sfd, buf, sizeof(buf), 0, reinterpret_cast<sockaddr*>(&peer), &peerLen);\n"
        "            if (rn != 10 || std::memcmp(buf, kDccEventMagic, 4u) != 0 || buf[4] != kDccEventTypeAfeEcgActive) continue;\n"
        "            const bool active = (buf[5] != 0u);\n"
        "            uint8_t ackStatus = kDccAfeAckOk;\n"
        "            {\n"
        "                std::lock_guard<std::mutex> lk(dccMtx);\n"
        "                if (active) {\n"
        "                    dccSem.spo2.requested = false;\n"
        "                    (void)dccSem.reconcilePendingDisables(\n"
        "                        dccClockMs, 35, 57, 32,\n"
        "                        [&](int32_t) -> bool { ++spo2DisableCalls; return !spo2DisableShouldFail; },\n"
        "                        [&]() -> bool { ++spo2ReconnectCalls; spo2DisableShouldFail = false; return true; });\n"
        "                    ackStatus = dccSem.anyActualOn() ? kDccAfeAckBusy : kDccAfeAckOk;\n"
        "                } else {\n"
        "                    ackStatus = kDccAfeAckOk;\n"
        "                }\n"
        "            }\n"
        "            if (ackStatus == kDccAfeAckBusy) busyAcksSent.fetch_add(1); else okAcksSent.fetch_add(1);\n"
        "            uint8_t ack[10] = {'G','W','A','K', kDccEventTypeAfeEcgActive, ackStatus, buf[6], buf[7], buf[8], buf[9]};\n"
        "            ssize_t sn = sendto(sfd, ack, sizeof(ack), MSG_NOSIGNAL, reinterpret_cast<const sockaddr*>(&peer), peerLen);\n"
        "            assert(sn == 10);\n"
        "        }\n"
        "        close(sfd);\n"
        "    });\n"
        "    while (!serverReady.load()) usleep(1000);\n\n"
        "    BridgeHardwareHandles h{101, 102, 103, 104, 105, 106, 107};\n"
        "    HardwareStateReconciler rec;\n"
        "    BridgeDesiredHardware d{};\n"
        "    d.ecg = true;\n"
        "    rec.updateDesired(h, d);\n"
        "    bool ecgHw = false;\n"
        "    int ecgEnableAttempts = 0;\n"
        "    auto actFn = [&](int32_t handle, bool en) -> int32_t {\n"
        "        if (handle == h.ecg) {\n"
        "            if (en) ++ecgEnableAttempts;\n"
        "            std::lock_guard<std::mutex> lk(dccMtx);\n"
        "            // HARD INVARIANT: ECG hardware and SpO2 optical hardware MUST NEVER be ON simultaneously!\n"
        "            assert(!(en && dccSem.spo2.actual));\n"
        "            ecgHw = en;\n"
        "        }\n"
        "        return 0;\n"
        "    };\n"
        "    auto liveAfeFn = [&](bool active) -> bool {\n"
        "        auto r = DccAfeHandshakeClient::requestAfeState(sockName, active, 300u, 2u);\n"
        "        return r.status == AfeHandshakeStatus::AckOk;\n"
        "    };\n\n"
        "    // t=1000ms: SpO2 disable fails (500ms backoff in DCC) -> DCC sends GWAK BUSY -> ECG MUST NOT enable!\n"
        "    int32_t rc1 = rec.reconcile(1000 * kMs, [] { return true; }, actFn, liveAfeFn, nullptr, nullptr);\n"
        "    assert(rc1 == HardwareStateReconciler::kErrAfeBusy);\n"
        "    assert(!ecgHw && ecgEnableAttempts == 0 && !rec.snapshot().ecg.actual);\n"
        "    assert(busyAcksSent.load() == 1);\n"
        "    assert(rec.nextRetryWaitNs(1000 * kMs) == 500 * kMs); // NOT 35ms and NOT 50ms!\n"
        "    // t=1035ms (exact user repro timestamp): backed off -> ZERO IPC, ECG stays OFF while SpO2.actual=1!\n"
        "    { std::lock_guard<std::mutex> lk(dccMtx); dccClockMs = 1035; assert(dccSem.spo2.actual && dccSem.anyPendingDisable()); }\n"
        "    assert(rec.reconcile(1035 * kMs, [] { return true; }, actFn, liveAfeFn, nullptr, nullptr) == 0);\n"
        "    assert(!ecgHw && ecgEnableAttempts == 0 && busyAcksSent.load() == 1);\n"
        "    // t=1500ms: SpO2 500ms retry expires -> DCC reconnects & disables SpO2 -> GWAK OK -> ECG enables cleanly!\n"
        "    { std::lock_guard<std::mutex> lk(dccMtx); dccClockMs = 1500; }\n"
        "    assert(rec.reconcile(1500 * kMs, [] { return true; }, actFn, liveAfeFn, nullptr, nullptr) == 0);\n"
        "    { std::lock_guard<std::mutex> lk(dccMtx); assert(!dccSem.spo2.actual && spo2ReconnectCalls == 1); }\n"
        "    assert(ecgHw && ecgEnableAttempts == 1 && rec.snapshot().ecg.actual && rec.snapshot().afeAckedOn && !rec.hasPending());\n\n"
        "    // Clean ECG OFF -> DCC receives AFE OFF and ACKs OK\n"
        "    d.ecg = false;\n"
        "    rec.updateDesired(h, d);\n"
        "    assert(rec.reconcile(1600 * kMs, [] { return true; }, actFn, liveAfeFn, nullptr, nullptr) == 0);\n"
        "    assert(!ecgHw && !rec.snapshot().ecg.actual && !rec.snapshot().afeRequestedOn && !rec.hasPending());\n"
        "    stopServer.store(true);\n"
        "    dccThread.join();\n\n"
        "    // 1b. Missing DCC socket (SendError) & blackhole socket (Timeout) MUST abort ECG enable!\n"
        "    auto missingRes = DccAfeHandshakeClient::requestAfeState(\"gw_v047_nonexistent_sock_99999\", true, 50u, 2u);\n"
        "    assert(missingRes.status == AfeHandshakeStatus::SendError && missingRes.attempts == 2u);\n"
        "    char bhName[64];\n"
        "    std::snprintf(bhName, sizeof(bhName), \"gw_v047_blackhole_%d\", static_cast<int>(getpid()));\n"
        "    int bhFd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);\n"
        "    assert(bhFd >= 0);\n"
        "    sockaddr_un bhAddr{}; bhAddr.sun_family = AF_UNIX; bhAddr.sun_path[0] = '\\0';\n"
        "    std::memcpy(bhAddr.sun_path + 1, bhName, std::strlen(bhName));\n"
        "    assert(bind(bhFd, reinterpret_cast<const sockaddr*>(&bhAddr),\n"
        "                static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1u + std::strlen(bhName))) == 0);\n"
        "    auto toRes = DccAfeHandshakeClient::requestAfeState(bhName, true, 40u, 2u);\n"
        "    close(bhFd);\n"
        "    assert(toRes.status == AfeHandshakeStatus::Timeout && toRes.attempts == 2u);\n\n"
        "    // 1c. Lost AFE OFF release notification retries with exponential backoff via mAfeReleasePending\n"
        "    HardwareStateReconciler recRel;\n"
        "    BridgeDesiredHardware dr{}; dr.ecg = true;\n"
        "    recRel.updateDesired(h, dr);\n"
        "    assert(recRel.reconcile(1000 * kMs, [] { return true; }, [](int32_t, bool) { return 0; },\n"
        "                            [](bool) { return true; }, nullptr, nullptr) == 0);\n"
        "    dr.ecg = false;\n"
        "    recRel.updateDesired(h, dr);\n"
        "    int relCalls = 0;\n"
        "    auto flakyRel = [&](bool active) -> bool { if (active) return true; ++relCalls; return relCalls >= 3; };\n"
        "    assert(recRel.reconcile(2000 * kMs, [] { return true; }, [](int32_t, bool) { return 0; }, flakyRel, nullptr, nullptr) == HardwareStateReconciler::kErrAfeComm);\n"
        "    assert(recRel.snapshot().afeReleasePending && recRel.hasPending() && recRel.nextRetryWaitNs(2000 * kMs) == 500 * kMs);\n"
        "    assert(recRel.reconcile(2500 * kMs, [] { return true; }, [](int32_t, bool) { return 0; }, flakyRel, nullptr, nullptr) == HardwareStateReconciler::kErrAfeComm);\n"
        "    assert(recRel.nextRetryWaitNs(2500 * kMs) == 1000 * kMs);\n"
        "    assert(recRel.reconcile(3500 * kMs, [] { return true; }, [](int32_t, bool) { return 0; }, flakyRel, nullptr, nullptr) == 0);\n"
        "    assert(!recRel.snapshot().afeReleasePending && !recRel.snapshot().afeRequestedOn && !recRel.hasPending() && relCalls == 3);\n\n"
        "    // 2. Exponential backoff (500ms -> 1s -> 2s -> 4s -> 8s -> 60s isolation) & single-sensor isolation\n"
        "    HardwareStateReconciler recIso;\n"
        "    BridgeDesiredHardware di{}; di.mag = true;\n"
        "    recIso.updateDesired(h, di);\n"
        "    int magCalls = 0, lightCalls = 0;\n"
        "    auto brokenMagAct = [&](int32_t handle, bool) -> int32_t {\n"
        "        if (handle == h.mag) { ++magCalls; return -12; }\n"
        "        if (handle == h.light) { ++lightCalls; return 0; }\n"
        "        return 0;\n"
        "    };\n"
        "    const int64_t expectedWaitsMs[6] = {500, 1000, 2000, 4000, 8000, 60000};\n"
        "    int64_t tNs = 10000 * kMs;\n"
        "    for (int i = 0; i < 6; ++i) {\n"
        "        assert(recIso.reconcile(tNs, [] { return true; }, brokenMagAct, nullptr, nullptr, nullptr) == -12);\n"
        "        assert(magCalls == i + 1);\n"
        "        assert(recIso.nextRetryWaitNs(tNs) == expectedWaitsMs[i] * kMs);\n"
        "        auto snap = recIso.snapshot();\n"
        "        assert(snap.mag.failStreak == static_cast<uint32_t>(i + 1) && snap.mag.lastError == -12);\n"
        "        assert(snap.mag.faultIsolated == (i == 5));\n"
        "        if (i < 5) tNs += expectedWaitsMs[i] * kMs;\n"
        "    }\n"
        "    // While mag is fault-isolated (10s into 60s window), toggling light MUST reconcile immediately with ZERO mag IPC!\n"
        "    di.light = true;\n"
        "    recIso.updateDesired(h, di);\n"
        "    assert(recIso.reconcile(tNs + 10000 * kMs, [] { return true; }, brokenMagAct, nullptr, nullptr, nullptr) == 0);\n"
        "    assert(lightCalls == 1 && magCalls == 6 && recIso.snapshot().light.actual && recIso.snapshot().mag.faultIsolated);\n"
        "    assert(recIso.nextRetryWaitNs(tNs + 10000 * kMs) == 50000 * kMs);\n\n"
        "    std::printf(\"[PASS] v0.4.7 cross-process AFE ACK + exponential backoff + fault isolation OK\\n\");\n"
        "    return 0;\n"
        "}\n",
        encoding="utf-8",
    )
    afe_exe = tmp_path / "test_v047_afe_and_backoff"
    rc = subprocess.run([gxx, "-std=c++17", "-Wall", "-Wextra", "-Wno-unused-function", "-Werror", str(afe_harness), "-lpthread", "-o", str(afe_exe)], capture_output=True, text=True)
    assert rc.returncode == 0, f"v0.4.7 AFE/backoff compile failed:\n{rc.stderr}"
    run = subprocess.run([str(afe_exe)], capture_output=True, text=True, check=True)
    assert "[PASS] v0.4.7 cross-process AFE ACK + exponential backoff + fault isolation OK" in run.stdout
    assert "mHwReconciler.nextRetryWaitNs(nowNs)" in sens_src
    assert "kVirtualWatchdogMinWaitNs" not in sens_src.split("computeNextWatchdogWaitNs()")[1].split("void reconcileVirtualSensors()")[0]

    # ------------------------------------------------------------------
    # 3. CpuPowerProfileController write-succeeded-then-readback-failed rollback & full re-verification
    # ------------------------------------------------------------------
    cpu_start = comp_src.index("// BEGIN GW_V045_HOST_TESTABLE_CPU_PROFILE")
    cpu_end = comp_src.index("// END GW_V045_HOST_TESTABLE_CPU_PROFILE", cpu_start) + len("// END GW_V045_HOST_TESTABLE_CPU_PROFILE")
    cpu_v47_harness = tmp_path / "test_v047_cpu_write_readback_rollback.cpp"
    cpu_v47_harness.write_text(
        "#include <algorithm>\n#include <cassert>\n#include <cerrno>\n#include <cstdio>\n"
        "#include <cstdlib>\n#include <cstring>\n#include <fcntl.h>\n#include <fstream>\n"
        "#include <string>\n#include <sys/stat.h>\n#include <unistd.h>\n#include <vector>\n\n"
        + comp_src[cpu_start:cpu_end] + "\n\n"
        "static void writeText(const std::string& p, const std::string& s) {\n"
        "    std::ofstream ofs(p, std::ios::out | std::ios::trunc);\n"
        "    ofs << s;\n"
        "    assert(ofs.good());\n"
        "}\n"
        "static std::string readTrim(const std::string& p) {\n"
        "    std::string out;\n"
        "    assert(CpuPowerProfileController::readToken(p, &out));\n"
        "    return out;\n"
        "}\n"
        "struct HookCtx {\n"
        "    std::string targetPath;\n"
        "    bool failFirstWriteReadback = false;\n"
        "    bool failRollbackToo = false;\n"
        "    int writeCount = 0;\n"
        "};\n"
        "static bool injectedWriteVerify(const std::string& path, const std::string& val,\n"
        "                                std::string* rbOut, int* errOut, void* rawCtx) {\n"
        "    auto* ctx = static_cast<HookCtx*>(rawCtx);\n"
        "    if (path == ctx->targetPath) {\n"
        "        ++ctx->writeCount;\n"
        "        if (ctx->failFirstWriteReadback && ctx->writeCount == 1) {\n"
        "            // Simulate exact bug: write(400000) MUTATES disk, then readback FAILS with EIO!\n"
        "            writeText(path, val + \"\\n\");\n"
        "            if (rbOut) rbOut->clear();\n"
        "            if (errOut) *errOut = EIO;\n"
        "            return false;\n"
        "        }\n"
        "        if (ctx->failRollbackToo && ctx->writeCount >= 2) {\n"
        "            if (rbOut) rbOut->clear();\n"
        "            if (errOut) *errOut = EACCES;\n"
        "            return false;\n"
        "        }\n"
        "    }\n"
        "    return CpuPowerProfileController::writeAndVerify(path, val, rbOut, errOut);\n"
        "}\n"
        "int main(int argc, char** argv) {\n"
        "    assert(argc == 2);\n"
        "    const std::string dir(argv[1]);\n"
        "    CpuProfilePaths p{};\n"
        "    p.policy4ScalingMax = dir + \"/scaling_max_freq\";\n"
        "    p.policy4CpuinfoMin = dir + \"/cpuinfo_min_freq\";\n"
        "    p.policy4CpuinfoMax = dir + \"/cpuinfo_max_freq\";\n"
        "    p.policy0RelatedCpus = dir + \"/related_cpus\";\n"
        "    p.cpuPresent = dir + \"/present\";\n"
        "    p.topAppCpus = dir + \"/top_app_cpus\";\n"
        "    p.foregroundCpus = dir + \"/fg_cpus\";\n"
        "    p.baselineCache = dir + \"/baseline.env\";\n"
        "    writeText(p.policy4ScalingMax, \"1200000\\n\");\n"
        "    writeText(p.policy4CpuinfoMin, \"400000\\n\");\n"
        "    writeText(p.policy4CpuinfoMax, \"1500000\\n\");\n"
        "    writeText(p.policy0RelatedCpus, \"0 1 2 3\\n\");\n"
        "    writeText(p.cpuPresent, \"0-4\\n\");\n"
        "    writeText(p.topAppCpus, \"0-4\\n\");\n"
        "    writeText(p.foregroundCpus, \"0-4\\n\");\n\n"
        "    // 3a. Write(400000) succeeds on disk -> readback fails -> MUST roll back failing node to 1200000!\n"
        "    CpuPowerProfileController ctrl(p);\n"
        "    HookCtx ctx{p.policy4ScalingMax, true, false, 0};\n"
        "    ctrl.setWriteVerifyHookForTest(&injectedWriteVerify, &ctx);\n"
        "    auto r1 = ctrl.apply(false);\n"
        "    assert(!r1.ok && r1.rolledBack && r1.rollbackOk);\n"
        "    assert(readTrim(p.policy4ScalingMax) == \"1200000\"); // NEVER stuck at 400000!\n"
        "    assert(readTrim(p.topAppCpus) == \"0-4\" && readTrim(p.foregroundCpus) == \"0-4\");\n"
        "    assert(ctrl.lastAppliedDisplayOn() == -1);\n\n"
        "    // 3b. Real filesystem chmod 0222 (write-only, ZERO mocks): write(400000) mutates disk, readback fails;\n"
        "    //     rollback restores 1200000 on disk AND sets rollbackOk=false because readback could not verify!\n"
        "    ctrl.setWriteVerifyHookForTest(nullptr, nullptr);\n"
        "    assert(chmod(p.policy4ScalingMax.c_str(), 0222) == 0);\n"
        "    auto r2 = ctrl.apply(false);\n"
        "    assert(!r2.ok && r2.rolledBack && !r2.rollbackOk);\n"
        "    assert(chmod(p.policy4ScalingMax.c_str(), 0644) == 0);\n"
        "    assert(readTrim(p.policy4ScalingMax) == \"1200000\"); // disk value already restored!\n"
        "    assert(readTrim(p.topAppCpus) == \"0-4\" && readTrim(p.foregroundCpus) == \"0-4\");\n\n"
        "    // 3c. Rollback double-failure (failing node stays 400000) -> final re-verify MUST report rollbackOk=false!\n"
        "    HookCtx ctxFail{p.policy4ScalingMax, true, true, 0};\n"
        "    ctrl.setWriteVerifyHookForTest(&injectedWriteVerify, &ctxFail);\n"
        "    auto r3 = ctrl.apply(false);\n"
        "    assert(!r3.ok && r3.rolledBack && !r3.rollbackOk);\n"
        "    assert(readTrim(p.policy4ScalingMax) == \"400000\");\n"
        "    // Next screen-on MUST NOT skip and restores 1200000 cleanly!\n"
        "    ctrl.setWriteVerifyHookForTest(nullptr, nullptr);\n"
        "    auto r4 = ctrl.apply(true);\n"
        "    assert(r4.ok && !r4.skippedNoOp && readTrim(p.policy4ScalingMax) == \"1200000\");\n"
        "    std::printf(\"[PASS] v0.4.7 CpuPowerProfileController write-then-readback-fail rollback OK\\n\");\n"
        "    return 0;\n"
        "}\n",
        encoding="utf-8",
    )
    cpu_v47_exe = tmp_path / "test_v047_cpu_write_readback_rollback"
    cpu_v47_dir = tmp_path / "cpu_v47_nodes"
    cpu_v47_dir.mkdir()
    rc = subprocess.run([gxx, "-std=c++17", "-Wall", "-Wextra", "-Wno-unused-function", "-Werror", str(cpu_v47_harness), "-o", str(cpu_v47_exe)], capture_output=True, text=True)
    assert rc.returncode == 0, f"v0.4.7 cpu rollback test compile failed:\n{rc.stderr}"
    run = subprocess.run([str(cpu_v47_exe), str(cpu_v47_dir)], capture_output=True, text=True, check=True)
    assert "[PASS] v0.4.7 CpuPowerProfileController write-then-readback-fail rollback OK" in run.stdout

    # ------------------------------------------------------------------
    # 4. Priority MCU async dispatch queue (telemetry coalescing + critical protection)
    # ------------------------------------------------------------------
    mq_start = dcc_src.index("// BEGIN GW_V047_HOST_TESTABLE_MCU_QUEUE")
    mq_end = dcc_src.index("// END GW_V047_HOST_TESTABLE_MCU_QUEUE", mq_start) + len("// END GW_V047_HOST_TESTABLE_MCU_QUEUE")
    mq_harness = tmp_path / "test_v047_mcu_priority_queue.cpp"
    mq_harness.write_text(
        "#include <algorithm>\n#include <cassert>\n#include <cstdint>\n#include <cstdio>\n"
        "#include <deque>\n#include <vector>\n\n"
        + dcc_src[mq_start:mq_end] + "\n\n"
        "int main() {\n"
        "    std::deque<PendingDispatch> q;\n"
        "    // Fill 4-slot queue with 2 critical control responses + 2 overwritable telemetry pushes.\n"
        "    assert(enqueueMcuDispatchWithPriority(&q, 4u, PendingDispatch{10, 1, 2155, 2156, {1}}).accepted);\n"
        "    assert(enqueueMcuDispatchWithPriority(&q, 4u, PendingDispatch{20, 2, 2317, 2318, {2}}).accepted);\n"
        "    assert(enqueueMcuDispatchWithPriority(&q, 4u, PendingDispatch{30, 3, 1547, 1548, {3}}).accepted);\n"
        "    // Matching telemetry under >=50% pressure coalesces in place with latest payload!\n"
        "    auto cRes = enqueueMcuDispatchWithPriority(&q, 4u, PendingDispatch{25, 4, 2317, 2318, {99}});\n"
        "    assert(cRes.accepted && cRes.coalesced && q.size() == 3u && q[1].payload[0] == 99);\n"
        "    // Add another telemetry type to reach full capacity (4/4).\n"
        "    assert(enqueueMcuDispatchWithPriority(&q, 4u, PendingDispatch{40, 5, 15105, 15109, {5}}).accepted);\n"
        "    assert(q.size() == 4u);\n"
        "    // Critical ECG lead-on response arrives on full queue -> MUST evict oldest telemetry (2318), NOT critical 2156!\n"
        "    auto e1 = enqueueMcuDispatchWithPriority(&q, 4u, PendingDispatch{50, 6, 3385, 3386, {6}});\n"
        "    assert(e1.accepted && e1.evictedTelemetry && !e1.evictedCritical && e1.droppedRespMsgId == 2318);\n"
        "    // Another critical response evicts remaining telemetry (15109), leaving 4/4 critical.\n"
        "    auto e2 = enqueueMcuDispatchWithPriority(&q, 4u, PendingDispatch{60, 7, 16129, 16130, {7}});\n"
        "    assert(e2.accepted && e2.evictedTelemetry && !e2.evictedCritical && e2.droppedRespMsgId == 15109);\n"
        "    // Now queue is 100% critical: incoming telemetry MUST be rejected without evicting any critical message!\n"
        "    auto dropTel = enqueueMcuDispatchWithPriority(&q, 4u, PendingDispatch{70, 8, 2153, 341, {8}});\n"
        "    assert(!dropTel.accepted && !dropTel.evictedCritical && q.size() == 4u && q.front().respMsgId == 2156);\n"
        "    std::printf(\"[PASS] v0.4.7 MCU priority dispatch queue OK\\n\");\n"
        "    return 0;\n"
        "}\n",
        encoding="utf-8",
    )
    mq_exe = tmp_path / "test_v047_mcu_priority_queue"
    rc = subprocess.run([gxx, "-std=c++17", "-Wall", "-Wextra", "-Wno-unused-function", "-Werror", str(mq_harness), "-o", str(mq_exe)], capture_output=True, text=True)
    assert rc.returncode == 0, f"v0.4.7 mcu queue test compile failed:\n{rc.stderr}"
    run = subprocess.run([str(mq_exe)], capture_output=True, text=True, check=True)
    assert "[PASS] v0.4.7 MCU priority dispatch queue OK" in run.stdout
    assert "27. Verify v0.4.7" in dcc_src
    assert "recvfrom(" in dcc_src and "buildDccEventAckPacket(" in dcc_src

    # ------------------------------------------------------------------
    # 5. Live shell execution of v045 / v046 / v047 patchers:
    #    exact gsi_tool status parsing (rejecting `not installed` / `not enabled`)
    #    & SHA-256-matched directory selection skipping stale first directories!
    # ------------------------------------------------------------------
    x3_dir = REPO_ROOT / "porting" / "oppo-watch-x3-cn"
    patchers = [
        (x3_dir / "apply_patch_a318_v045.sh", "v045", "V044_SYS_SHA", "V045_SYS_SHA", "system_a318_v044_to_v045.bdp", "v045_release.env"),
        (x3_dir / "apply_patch_a318_v046.sh", "v046", "V045_SYS_SHA", "V046_SYS_SHA", "system_a318_v045_to_v046.bdp", "v046_release.env"),
        (x3_dir / "apply_patch_a318_v047.sh", "v047", "V046_SYS_SHA", "V047_SYS_SHA", "system_a318_v046_to_v047.bdp", "v047_release.env"),
        (x3_dir / "apply_patch_a318_v048.sh", "v048", "V047_SYS_SHA", "V048_SYS_SHA", "system_a318_v047_to_v048.bdp", "v048_release.env"),
    ]
    for ppath, *_ in patchers:
        assert ppath.is_file() and os.access(ppath, os.X_OK), f"{ppath} missing or not executable"

    def run_v47_patcher_case(
        script_src: Path,
        tag: str,
        src_sha_var: str,
        dst_sha_var: str,
        bdp_name: str,
        env_name: str,
        pre_status: str,
        post_status: str = "enabled\nsingle-boot",
        multi_dir_stale_first: bool = False,
    ) -> tuple[subprocess.CompletedProcess, Path, Path, Path, Path]:
        case_root = tmp_path / f"v47_{tag}_{abs(hash((pre_status, post_status, multi_dir_stale_first))) % 1000000}"
        if case_root.exists():
            shutil.rmtree(case_root)
        patch_dir = case_root / "patch"
        sdcard_dir = case_root / "sdcard"
        dsu_dir = case_root / "dsu"
        tmp_dir = case_root / "tmp"
        mock_bin = case_root / "bin"
        for d in (patch_dir, sdcard_dir, dsu_dir, tmp_dir, mock_bin):
            d.mkdir(parents=True)

        v_old_bytes = f"OLD_SYSTEM_IMAGE_{tag}".encode("utf-8")
        v_new_bytes = f"NEW_SYSTEM_IMAGE_{tag}".encode("utf-8")
        v_old_sha = hashlib.sha256(v_old_bytes).hexdigest()
        v_new_sha = hashlib.sha256(v_new_bytes).hexdigest()
        sext_bytes = b"MOCK_SYSTEM_EXT_V047"
        prod_bytes = b"MOCK_PRODUCT_V047"
        sext_sha = hashlib.sha256(sext_bytes).hexdigest()
        prod_sha = hashlib.sha256(prod_bytes).hexdigest()

        script_copy = patch_dir / script_src.name
        script_txt = script_src.read_text(encoding="utf-8")
        if tag == "v045":
            script_txt = script_txt.replace(
                'V044_SYS_SHA="6ff47e7668a59c7db10fceb43b4bea849464c5edeff90344da48715d7abb1729"',
                f'V044_SYS_SHA="{v_old_sha}"',
            )
        script_copy.write_text(script_txt, encoding="utf-8")
        os.chmod(script_copy, 0o755)
        (patch_dir / bdp_name).write_bytes(v_new_bytes)
        (patch_dir / env_name).write_text(
            f'{src_sha_var}="{v_old_sha}"\n'
            f'{dst_sha_var}="{v_new_sha}"\n'
            f'{tag.upper()}_SEXT_SHA="{sext_sha}"\n'
            f'{tag.upper()}_PROD_SHA="{prod_sha}"\n',
            encoding="utf-8",
        )
        applier = patch_dir / "blkdelta_apply"
        applier.write_text("#!/bin/sh\ncp -f \"$2\" \"$3\"\n", encoding="utf-8")
        os.chmod(applier, 0o755)

        wipe_sentinel = case_root / "wipe_called"
        stale_dir = sdcard_dir / f"oww261_a318_stage2_v0.4.{tag[-1]}"
        if multi_dir_stale_first:
            # Stale directory listed FIRST in search order with WRONG system.img SHA-256!
            stale_dir.mkdir(parents=True)
            (stale_dir / "system.img").write_bytes(b"STALE_WRONG_VERSION_IMAGE")
            (stale_dir / "system_ext.img").write_bytes(sext_bytes)
            (stale_dir / "product.img").write_bytes(prod_bytes)
            (stale_dir / "dsu_install_on_watch.sh").write_text("#!/bin/sh\nexit 0\n", encoding="utf-8")
            real_dir = sdcard_dir / "Download" / "real_matched_x3_dir"
        else:
            real_dir = sdcard_dir / "oww261_a318_stage2_v0.4.6"
        real_dir.mkdir(parents=True)
        (real_dir / "system.img").write_bytes(v_old_bytes)
        (real_dir / "system_ext.img").write_bytes(sext_bytes)
        (real_dir / "product.img").write_bytes(prod_bytes)
        (real_dir / "dsu_install_on_watch.sh").write_text("#!/bin/sh\nexit 0\n", encoding="utf-8")
        (real_dir / "install.sh").write_text(f"#!/bin/sh\ntouch '{wipe_sentinel}'\nexit 0\n", encoding="utf-8")
        os.chmod(real_dir / "install.sh", 0o755)

        gsi_log = case_root / "gsi.log"
        gsi_state = case_root / "gsi_enabled"
        for tool_name, body in (
            ("id", "#!/bin/sh\necho 0\n"),
            ("getenforce", "#!/bin/sh\necho Permissive\n"),
            ("df", "#!/bin/sh\necho 'FS 1024-blocks Used Available Cap Mnt'\necho '/dev/fake 9999999 1000000 8000000 10% /sdcard'\n"),
        ):
            p = mock_bin / tool_name
            p.write_text(body, encoding="utf-8")
            os.chmod(p, 0o755)

        pre_file = case_root / "pre_status.txt"
        post_file = case_root / "post_status.txt"
        pre_file.write_text(pre_status + "\n", encoding="utf-8")
        post_file.write_text(post_status + "\n", encoding="utf-8")
        mock_gsi = mock_bin / "gsi_tool"
        mock_gsi.write_text(
            "#!/bin/sh\n"
            f"echo \"$*\" >> '{gsi_log}'\n"
            "case \"$1\" in\n"
            "  status)\n"
            f"    if [ -f '{gsi_state}' ]; then cat '{post_file}'; exit 0; fi\n"
            f"    cat '{pre_file}'; exit 0\n"
            "    ;;\n"
            "  create-partition) cat >/dev/null; exit 0 ;;\n"
            f"  enable) touch '{gsi_state}'; exit 0 ;;\n"
            "  cancel|wipe) exit 0 ;;\n"
            "esac\n",
            encoding="utf-8",
        )
        os.chmod(mock_gsi, 0o755)

        env = os.environ.copy()
        env["OWW_TEST_PATH_PREFIX"] = str(mock_bin)
        env["OWW_DSU_INSTALL_DIR"] = str(dsu_dir)
        env["OWW_SDCARD_ROOT"] = str(sdcard_dir)
        env["OWW_TMP_ROOT"] = str(tmp_dir)
        proc = subprocess.run(["sh", str(script_copy)], env=env, capture_output=True, text=True)
        return proc, gsi_log, wipe_sentinel, real_dir, stale_dir

    for ppath, tag, src_v, dst_v, bdp, envf in patchers:
        # 5a. `not installed` MUST abort immediately without touching system.img, create-partition, wipe, or install.sh!
        p_ni, log_ni, sent_ni, rdir_ni, _ = run_v47_patcher_case(ppath, tag, src_v, dst_v, bdp, envf, pre_status="not installed")
        assert p_ni.returncode != 0, f"{ppath.name} erroneously accepted 'not installed'!"
        assert not sent_ni.exists()
        assert "create-partition" not in log_ni.read_text(encoding="utf-8")
        assert "wipe" not in log_ni.read_text(encoding="utf-8")
        assert (rdir_ni / "system.img").read_bytes() == f"OLD_SYSTEM_IMAGE_{tag}".encode("utf-8")

        # 5b. Pre-check `not enabled` and `normal` MUST abort!
        for bad_pre in ("not enabled", "normal"):
            p_bad, log_bad, sent_bad, _, _ = run_v47_patcher_case(ppath, tag, src_v, dst_v, bdp, envf, pre_status=bad_pre)
            assert p_bad.returncode != 0 and not sent_bad.exists()
            assert "create-partition" not in log_bad.read_text(encoding="utf-8")

        # 5c. Post-enable `not enabled` AND `installed\nnot enabled` MUST fail and NEVER print [SUCCESS]!
        for bad_post in ("not enabled", "installed\nnot enabled", "GSI is not enabled"):
            p_ne, _, sent_ne, _, _ = run_v47_patcher_case(ppath, tag, src_v, dst_v, bdp, envf, pre_status="installed", post_status=bad_post)
            assert p_ne.returncode != 0, f"{ppath.name} falsely succeeded on post-enable status {bad_post!r}!"
            assert "[SUCCESS]" not in p_ne.stdout and not sent_ne.exists()

        # 5d. Multi-directory SHA-256 selection + exact SM-L705F multi-line gsi_tool status output!
        p_md, log_md, sent_md, rdir_md, sdir_md = run_v47_patcher_case(
            ppath, tag, src_v, dst_v, bdp, envf,
            pre_status="disabled\nboot once\ninstalled: system_gsi\n  public key (sha1): 2597ce470a130f61162feaae70afd97f00000000\ninstalled: product_gsi\n  public key (sha1): 2597ce470a130f61162feaae70afd97f00000000",
            post_status="enabled\nboot once\ninstalled: system_gsi\n  public key (sha1): 2597ce470a130f61162feaae70afd97f00000000\ninstalled: product_gsi\n  public key (sha1): 2597ce470a130f61162feaae70afd97f00000000",
            multi_dir_stale_first=True,
        )
        assert p_md.returncode == 0, f"{ppath.name} multi-dir SHA-256 match failed:\n{p_md.stdout}\n{p_md.stderr}"
        assert "[SUCCESS]" in p_md.stdout and not sent_md.exists()
        assert (sdir_md / "system.img").read_bytes() == b"STALE_WRONG_VERSION_IMAGE"
        assert (rdir_md / "system.img").read_bytes() == f"NEW_SYSTEM_IMAGE_{tag}".encode("utf-8")
        assert "create-partition" in log_md.read_text(encoding="utf-8")
        assert "wipe" not in log_md.read_text(encoding="utf-8")

    # ------------------------------------------------------------------
    # 6. SELinux self unix_dgram_socket permission + eSIM/thermal protection preservation
    # ------------------------------------------------------------------
    assert "(allow gw_oww251_bridge self (unix_dgram_socket" in se_src and "sendto" in se_src
    rc_txt = (x3_dir / "overlay_files" / "gw_oww261_port_a318.rc").read_text(encoding="utf-8")
    for preserved in ("rild", "cpboot-daemon"):
        assert f"stop {preserved}" not in rc_txt
    for unsafe_node in ("batt_temp", "chg_temp", "wpc_temp", "charge_control_limit"):
        assert f"write /sys/class/power_supply/battery/{unsafe_node}" not in rc_txt


def test_x3_v048_backend_gate_and_afe_restart(tmp_path: Path) -> None:
    """Run the production reconciler with a deterministic clock and an independent DCC state."""
    import subprocess

    src = (PORT_DIR / "hal_bridges/sensors_bridge/sensors21_bridge_service.cpp").read_text()
    body = src[src.index("// BEGIN GW_V046_HOST_TESTABLE_HW_RECONCILER"):
               src.index("// END GW_V046_HOST_TESTABLE_HW_RECONCILER")]
    unit = tmp_path / "restart.cpp"
    unit.write_text("""
#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
""" + body + r"""
int main() {
    using Rec = HardwareStateReconciler;
    constexpr int64_t ms = 1000000LL;
    BridgeHardwareHandles h{101,102,103,104,105,106,107};
    Rec rec;
    BridgeDesiredHardware d{};
    d.mag = d.light = true;
    rec.updateDesired(h,d);
    int probes = 0;
    auto unavailable = [&] { ++probes; return false; };
    int64_t t = 1000 * ms;
    for (int wait : {500,1000,2000,4000,8000,60000}) {
        int before = probes;
        assert(rec.reconcile(t, unavailable, nullptr, nullptr, nullptr, nullptr) == Rec::kErrBackendUnavailable);
        assert(rec.nextRetryWaitNs(t) == wait*ms);
        for (int i = 1; i <= 8; ++i) {
            (void)rec.reconcile(t+10*i*ms, unavailable, nullptr, nullptr, nullptr, nullptr);
            (void)rec.reprimeLight(t+10*i*ms, unavailable, nullptr, nullptr);
        }
        assert(probes == before + 1);
        assert(rec.nextRetryWaitNs(t+80*ms) == (wait-80)*ms);
        t += wait*ms;
    }
    auto ready = [] { return true; };
    auto toggle = [](int32_t, bool) { return 0; };
    assert(rec.reconcile(t, ready, toggle, nullptr, nullptr, nullptr) == 0);
    assert(!rec.hasPending());
    bool remote = false;
    int releases = 0;
    auto ack = [&](bool on) {
        if (!on && ++releases == 1) return false;
        remote = on;
        return true;
    };
    d.ecg = true;
    rec.updateDesired(h,d);
    assert(rec.reconcile(t, ready, toggle, ack, nullptr, nullptr) == 0);
    assert(remote && rec.isEcgActualOn());
    rec.resetAllForReinit();
    assert(!rec.isEcgActualOn() && rec.hasPending());
    assert(rec.reconcile(t, unavailable, toggle, ack, nullptr, nullptr) == Rec::kErrAfeComm);
    assert(remote && rec.nextRetryWaitNs(t) == 500*ms);
    assert(rec.reconcile(t+500*ms, unavailable, toggle, ack, nullptr, nullptr) == 0);
    assert(!remote && releases == 2 && !rec.hasPending());
    // A new process has no local memory of the previous owner's grant.
    Rec fresh;
    remote = true;
    fresh.resetAllForReinit();
    assert(fresh.reconcile(t, unavailable, toggle, ack, nullptr, nullptr) == 0);
    assert(!remote && !fresh.hasPending());
}
""")
    exe = tmp_path / "restart"
    subprocess.run(["g++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-pthread",
                    str(unit), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True, timeout=10)


def test_x3_v048_spo2_ui_and_tools(tmp_path: Path) -> None:
    import subprocess

    dcc = (BRIDGES_DIR / "dcc_stub/dccservice_stub.cpp").read_text()
    packet = dcc[dcc.index("struct ParsedSamsungSpo2 {"):dcc.index("struct ParsedSamsungHrv {")]
    start = dcc.index("    bool refreshSpo2UiLocked(")
    end = dcc.index("\n    }", dcc.index("    uint32_t uiWristStatusLocked()", start)) + 6
    source = tmp_path / "wrist.cpp"
    source.write_text("""
#include <cassert>
#include <cstdint>
#include <cstddef>
""" + packet + """
struct State {
    bool mHasOffbody = false, mSpo2MeasureActive = false;
    bool mSpo2DeferredForAfe = false, mSpo2UiRefreshed = false;
    int64_t mSpo2MeasureStartMs = 20, mLastOffbodyOffMs = 10;
    uint32_t mOnWristState = 0;
""" + dcc[start:end] + """
};
int main() {
    State s;
    uint8_t frame[28] = {};
    auto update = [&] { return s.refreshSpo2UiLocked(parseSamsungSpo2ManualPacket(frame, 28)); };
    assert(!s.uiWristStatusLocked() && !update());
    s.mSpo2MeasureActive = true;
    assert(s.uiWristStatusLocked() && update() && !update());
    s.mSpo2UiRefreshed = false;
    s.mHasOffbody = true;
    assert(!s.uiWristStatusLocked() && !update());  // WAIT with a prior OFF
    frame[25] = 1; frame[5] = 1;
    assert(!update());  // invalid accuracy
    frame[5] = 0;
    s.mSpo2DeferredForAfe = true;
    assert(!update() && !s.uiWristStatusLocked());
    s.mSpo2DeferredForAfe = false;
    s.mLastOffbodyOffMs = 21;
    assert(!update());  // fresh removal always wins
    s.mLastOffbodyOffMs = 10;
    assert(update() && s.uiWristStatusLocked() && !update());
    assert(!s.mOnWristState);  // UI refresh never starts background probes
    s.mSpo2MeasureActive = false;
    assert(!s.uiWristStatusLocked() && !update());
}
""")
    exe = tmp_path / "wrist"
    subprocess.run(["g++", "-std=c++17", str(source), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)

    x3 = PORT_DIR.parent / "oppo-watch-x3-cn"
    cfg = json.loads((x3 / "preadapt_config_a318.json").read_text())
    assert any(f["path"] == "system/etc/tools/NfcCardEmulator.apk"
               for f in cfg["partitions"]["system"]["add_files"])
    key = PORT_DIR / "apps/watch_key_siren"
    manifest = (key / "AndroidManifest.xml").read_text()
    assert ".SirenActivity" not in manifest and ".SirenService" not in manifest
    assert ".FlashlightActivity" in manifest and 'versionCode="2"' in manifest
    assert '"SIREN"' not in (key / "src/com/gwadvanced/keyremap/DaemonClient.java").read_text()
    assert "quick_center_show" in (PORT_DIR / "apps/watch_back_key/src/com/gwadvanced/watchback/BackAccessibilityService.java").read_text()


def test_x3_v049_pwv_embedded_ppg_samsung_v1_layout(tmp_path: Path) -> None:
    """TDD Phase 1: Samsung ECGHandler v1 layout (pkt[64]=IR0, pkt[72]=G0, pkt[76]=IR1, pkt[84]=G1),
    countFlag=0 (1 PPG/20ms) & countFlag=1 (2 PPG/20ms) uniform 250Hz linear interpolation,
    zero cross-channel contamination, bounded stale hold (<=3 pkts), and 250Hz minDelay."""
    import shutil
    import subprocess

    gxx = shutil.which("g++")
    assert gxx is not None, "g++ is required for host unit tests"

    sens_src = (BRIDGES_DIR / "sensors_bridge" / "sensors21_bridge_service.cpp").read_text(encoding="utf-8")
    # Advertised virtual PPG minDelay must allow 250 Hz (4000 us), not throttle at 100 Hz (10000 us)
    ppg_info_start = sens_src.index("static V2_1::SensorInfo makeVirtualOppoPpgSensorInfo(")
    ppg_info_end = sens_src.index("\n}\n", ppg_info_start) + 3
    assert "info.minDelay = 4000;" in sens_src[ppg_info_start:ppg_info_end], (
        "makeVirtualOppoPpgSensorInfo must advertise 4000 us (250 Hz) minDelay"
    )

    pwv_start = sens_src.index("struct SamsungEcgStreamState {")
    pwv_end = sens_src.index("static void convertHidlEventToAidl(", pwv_start)
    pwv_src = sens_src[pwv_start:pwv_end]

    harness = tmp_path / "test_v049_pwv_ppg.cpp"
    harness.write_text(
        "#include <cassert>\n"
        "#include <cmath>\n"
        "#include <cstdint>\n"
        "#include <cstdio>\n"
        "#include <cstring>\n"
        "#include <vector>\n\n"
        "namespace V2_1 {\n"
        "enum class SensorType : int32_t { META_DATA = 0 };\n"
        "struct Event { int64_t timestamp; int32_t sensorHandle; SensorType sensorType; struct { float data[16]; } u; };\n"
        "}\n"
        "static constexpr int32_t kVirtualOppoEcgHandle = 0x4f570001;\n"
        "static constexpr int32_t kVirtualOppoPpgG0Handle = 0x4f570002;\n"
        "static constexpr int32_t kVirtualOppoPpgIr0Handle = 0x4f570003;\n"
        "static constexpr int32_t kVirtualOppoPpgR0Handle = 0x4f570004;\n"
        "static constexpr int32_t kOppoEcgSensorType = 69812;\n"
        "static constexpr int32_t kOppoPpgRawG0SensorType = 69801;\n"
        "static constexpr int32_t kOppoPpgRawIr0SensorType = 69803;\n"
        "static constexpr int32_t kOppoPpgRawR0SensorType = 69806;\n"
        "static constexpr double kSamsungEcgMvPerLsb = 0.0002661416696947674;\n"
        "static constexpr double kOppoEcgCountsPerMv = 1000.0 / (0.21457672119 * 1.05);\n"
        "static constexpr int64_t kEcgStartupRailRawThreshold = 950000LL;\n"
        "static constexpr uint32_t kEcgMaxStartupGuardPackets = 25u;\n"
        "static inline int32_t readLeInt32(const uint8_t* p) {\n"
        "    uint32_t v = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);\n"
        "    return static_cast<int32_t>(v);\n"
        "}\n"
        "static inline void writeRawU32AsFloat(float* dst, uint32_t v) { std::memcpy(dst, &v, sizeof(v)); }\n"
        "static inline uint32_t readRawU32FromFloat(float f) { uint32_t v = 0; std::memcpy(&v, &f, sizeof(v)); return v; }\n"
        "static void writeLe32(uint8_t* p, int32_t v) {\n"
        "    uint32_t u = static_cast<uint32_t>(v);\n"
        "    p[0] = (uint8_t)(u & 0xFFu); p[1] = (uint8_t)((u >> 8) & 0xFFu);\n"
        "    p[2] = (uint8_t)((u >> 16) & 0xFFu); p[3] = (uint8_t)((u >> 24) & 0xFFu);\n"
        "}\n\n"
        + pwv_src + "\n\n"
        "static void makeEcgPkt(uint8_t pkt[128], uint8_t countFlag,\n"
        "                       int32_t ir0, int32_t w1, int32_t g0,\n"
        "                       int32_t ir1, int32_t w4, int32_t g1) {\n"
        "    std::memset(pkt, 0, 128);\n"
        "    pkt[58] = 0; pkt[61] = countFlag;\n"
        "    writeLe32(pkt + 116, 1000);\n"
        "    for (int i = 0; i < 10; ++i) writeLe32(pkt + 16 + i * 4, 1000 + (i + 1) * 40);\n"
        "    // Exact Samsung ECGHandler.parseECGEventVersion1 offsets (minus 2B header):\n"
        "    // pkt[64]=IR0, pkt[68]=word1, pkt[72]=G0, pkt[76]=IR1, pkt[80]=word4, pkt[84]=G1\n"
        "    writeLe32(pkt + 64, ir0); writeLe32(pkt + 68, w1); writeLe32(pkt + 72, g0);\n"
        "    writeLe32(pkt + 76, ir1); writeLe32(pkt + 80, w4); writeLe32(pkt + 84, g1);\n"
        "}\n\n"
        "int main() {\n"
        "    // 1. Verify exact G0 vs IR0 separation and uniform linear ramp for countFlag=1 (2 PPG/20ms)\n"
        "    // Linear ramp on G0: 100000 -> 101000 (+10ms) -> 102000 (+20ms) -> 103000 (+30ms) -> 104000 (+40ms)\n"
        "    // IR0 at completely distinct scale: 500000..504000\n"
        "    SamsungEcgStreamState st;\n"
        "    std::vector<V2_1::Event> evs;\n"
        "    uint8_t pkt[128];\n"
        "    makeEcgPkt(pkt, 1, 500000, 0, 100000, 501000, 0, 101000);\n"
        "    translateSamsungEcgPacketToOppo(pkt, 1000000000LL, &st, &evs, nullptr, true);\n"
        "    extractEmbeddedPpgFromSamsungEcgPacket(pkt, 1000000000LL, true, true, false, &st, &evs);\n"
        "    makeEcgPkt(pkt, 1, 502000, 0, 102000, 503000, 0, 103000);\n"
        "    translateSamsungEcgPacketToOppo(pkt, 1020000000LL, &st, &evs, nullptr, true);\n"
        "    extractEmbeddedPpgFromSamsungEcgPacket(pkt, 1020000000LL, true, true, false, &st, &evs);\n"
        "    std::vector<float> gVals, irVals;\n"
        "    std::vector<uint32_t> ecgFr, gFr, irFr;\n"
        "    bool lead = false;\n"
        "    for (const auto& e : evs) {\n"
        "        if (e.sensorHandle == kVirtualOppoEcgHandle) {\n"
        "            if (!lead && e.u.data[1] == 1.0f) { lead = true; continue; }\n"
        "            uint32_t fr = readRawU32FromFloat(e.u.data[7]);\n"
        "            for (int k = 0; k < (int)e.u.data[2]; ++k) ecgFr.push_back(fr + (uint32_t)k);\n"
        "        } else if (e.sensorHandle == kVirtualOppoPpgG0Handle) {\n"
        "            gVals.push_back(e.u.data[1]);\n"
        "            gFr.push_back(readRawU32FromFloat(e.u.data[11]));\n"
        "        } else if (e.sensorHandle == kVirtualOppoPpgIr0Handle) {\n"
        "            irVals.push_back(e.u.data[1]);\n"
        "            irFr.push_back(readRawU32FromFloat(e.u.data[11]));\n"
        "        }\n"
        "    }\n"
        "    assert(ecgFr.size() == 10u && gFr.size() == 10u && irFr.size() == 10u);\n"
        "    for (size_t i = 0; i < 10u; ++i) assert(ecgFr[i] == i && gFr[i] == i && irFr[i] == i);\n"
        "    // G0 must come from pkt[72]/pkt[84] (~100k..103k), NOT IR0 (~500k)!\n"
        "    assert(gVals[4] == 101000.0f);\n"
        "    assert(irVals[4] == 501000.0f);\n"
        "    // Packet 2 samples (indices 5..9) must be exact uniform +400/step linear ramp from 101000 -> 103000:\n"
        "    // 101400, 101800, 102200, 102600, 103000 (ZERO second-derivative glitch!)\n"
        "    assert(gVals[5] == 101400.0f && gVals[6] == 101800.0f && gVals[7] == 102200.0f &&\n"
        "           gVals[8] == 102600.0f && gVals[9] == 103000.0f);\n"
        "    assert(irVals[5] == 501400.0f && irVals[9] == 503000.0f);\n\n"
        "    // 2. Verify countFlag=0 (1 PPG sample per 20ms packet) ignores w[3..5] and interpolates uniformly\n"
        "    st.reset(); st.frameSeq = 0u; evs.clear();\n"
        "    // Put garbage 999999 in w[3..5] — must be ignored when countFlag=0!\n"
        "    makeEcgPkt(pkt, 0, 500000, 0, 200000, 999999, 999999, 999999);\n"
        "    translateSamsungEcgPacketToOppo(pkt, 2000000000LL, &st, &evs, nullptr, true);\n"
        "    extractEmbeddedPpgFromSamsungEcgPacket(pkt, 2000000000LL, true, true, false, &st, &evs);\n"
        "    makeEcgPkt(pkt, 0, 501000, 0, 201000, 888888, 888888, 888888);\n"
        "    translateSamsungEcgPacketToOppo(pkt, 2020000000LL, &st, &evs, nullptr, true);\n"
        "    extractEmbeddedPpgFromSamsungEcgPacket(pkt, 2020000000LL, true, true, false, &st, &evs);\n"
        "    gVals.clear();\n"
        "    for (const auto& e : evs) if (e.sensorHandle == kVirtualOppoPpgG0Handle) gVals.push_back(e.u.data[1]);\n"
        "    assert(gVals.size() == 10u);\n"
        "    // Packet 2 interpolates 200000 -> 201000 in 5 uniform steps (+200/step): 200200, 200400, 200600, 200800, 201000\n"
        "    assert(gVals[4] == 200000.0f && gVals[5] == 200200.0f && gVals[6] == 200400.0f &&\n"
        "           gVals[7] == 200600.0f && gVals[8] == 200800.0f && gVals[9] == 201000.0f);\n\n"
        "    // 3. Zero cross-channel bleed & zero 0.0f DC-collapse injection: IR0 present (500000) but G0==0\n"
        "    //    must suppress G0 events completely while emitting IR0 cleanly!\n"
        "    st.reset(); st.frameSeq = 0u; evs.clear();\n"
        "    makeEcgPkt(pkt, 1, 500000, 0, 0, 501000, 0, 0);\n"
        "    translateSamsungEcgPacketToOppo(pkt, 3000000000LL, &st, &evs, nullptr, false);\n"
        "    extractEmbeddedPpgFromSamsungEcgPacket(pkt, 3000000000LL, true, true, false, &st, &evs);\n"
        "    size_t g0DeadCnt = 0u, ir0LiveCnt = 0u;\n"
        "    for (const auto& e : evs) {\n"
        "        if (e.sensorHandle == kVirtualOppoPpgG0Handle) ++g0DeadCnt;\n"
        "        if (e.sensorHandle == kVirtualOppoPpgIr0Handle) { ++ir0LiveCnt; assert(e.u.data[1] >= 500000.0f); }\n"
        "    }\n"
        "    assert(g0DeadCnt == 0u && ir0LiveCnt > 0u);\n\n"
        "    // 4. Bounded stale hold + full-dropout carry reset: after >3 zero packets, stop holding AND clear carry!\n"
        "    st.reset(); st.frameSeq = 0u;\n"
        "    makeEcgPkt(pkt, 1, 500000, 0, 300000, 501000, 0, 301000);\n"
        "    evs.clear();\n"
        "    translateSamsungEcgPacketToOppo(pkt, 4000000000LL, &st, &evs, nullptr, true);\n"
        "    extractEmbeddedPpgFromSamsungEcgPacket(pkt, 4000000000LL, true, true, false, &st, &evs);\n"
        "    assert(st.ppgCarryValid);  // 5 samples produced, 4 emitted -> 1 carry sample saved\n"
        "    int staleZeroPkts = 0;\n"
        "    size_t gEventsOnPkt5 = 0;\n"
        "    for (int k = 1; k <= 5; ++k) {\n"
        "        makeEcgPkt(pkt, 1, 0, 0, 0, 0, 0, 0);\n"
        "        evs.clear();\n"
        "        translateSamsungEcgPacketToOppo(pkt, 4000000000LL + k * 20000000LL, &st, &evs, nullptr, true);\n"
        "        extractEmbeddedPpgFromSamsungEcgPacket(pkt, 4000000000LL + k * 20000000LL, true, true, false, &st, &evs);\n"
        "        size_t gCnt = 0;\n"
        "        for (const auto& e : evs) if (e.sensorHandle == kVirtualOppoPpgG0Handle) ++gCnt;\n"
        "        if (k <= 3) assert(gCnt > 0u);  // brief 1..3 pkt glitch held for lockstep\n"
        "        if (k == 5) gEventsOnPkt5 = gCnt;\n"
        "        ++staleZeroPkts;\n"
        "    }\n"
        "    assert(staleZeroPkts == 5 && gEventsOnPkt5 == 0u && !st.ppgCarryValid);\n\n"
        "    // 5. Partial-channel dropout (G0 dead >3 pkts while IR0 stays alive): ZERO G0 events emitted (never 0.0f)!\n"
        "    st.reset(); st.frameSeq = 0u;\n"
        "    makeEcgPkt(pkt, 1, 500000, 0, 300000, 501000, 0, 301000);\n"
        "    evs.clear();\n"
        "    translateSamsungEcgPacketToOppo(pkt, 5000000000LL, &st, &evs, nullptr, true);\n"
        "    extractEmbeddedPpgFromSamsungEcgPacket(pkt, 5000000000LL, true, true, false, &st, &evs);\n"
        "    for (int k = 1; k <= 5; ++k) {\n"
        "        makeEcgPkt(pkt, 1, 500000 + k * 100, 0, 0, 500050 + k * 100, 0, 0);\n"
        "        evs.clear();\n"
        "        translateSamsungEcgPacketToOppo(pkt, 5000000000LL + k * 20000000LL, &st, &evs, nullptr, true);\n"
        "        extractEmbeddedPpgFromSamsungEcgPacket(pkt, 5000000000LL + k * 20000000LL, true, true, false, &st, &evs);\n"
        "        size_t gCnt = 0u, irCnt = 0u;\n"
        "        for (const auto& e : evs) {\n"
        "            if (e.sensorHandle == kVirtualOppoPpgG0Handle) { ++gCnt; assert(e.u.data[1] > 0.0f); }\n"
        "            if (e.sensorHandle == kVirtualOppoPpgIr0Handle) ++irCnt;\n"
        "        }\n"
        "        assert(irCnt > 0u);\n"
        "        if (k >= 4) assert(gCnt == 0u);\n"
        "    }\n"
        "    std::printf(\"[PASS] v0.4.9 PWV Samsung v1 G0/IR0 layout + uniform 250Hz interp + bounded stale OK\\n\");\n"
        "    return 0;\n"
        "}\n",
        encoding="utf-8",
    )
    exe = tmp_path / "test_v049_pwv_ppg"
    r = subprocess.run([gxx, "-std=c++17", "-Wall", "-Wextra", "-Wno-unused-function", "-Werror",
                        str(harness), "-o", str(exe)], capture_output=True, text=True)
    assert r.returncode == 0, f"compile failed:\n{r.stderr}"
    run = subprocess.run([str(exe)], capture_output=True, text=True, check=True)
    assert "[PASS] v0.4.9 PWV Samsung v1 G0/IR0 layout + uniform 250Hz interp + bounded stale OK" in run.stdout


def test_x3_v049_wrist_temp_samsung_packed_and_x3_state(tmp_path: Path) -> None:
    """TDD Phase 2: Verify Samsung SkinTempSensor packed HIDL event parsing (data[0]==1.0f ->
    obj_temp at data[3]/data[7]/data[11], data[0]==2.0f -> data[2], header/trailer 0/3/4 ignored),
    dynamic fallback sensor type handling, X3 TemperatureContentView.b state semantics (1=No data,
    0=normal data with most-recent-first temps), 7944 always populating field 6, >=75s capture window
    (matching Samsung SkinTempHandler FREQUENCY=60s), and 30-min lockout only on success."""
    import shutil
    import subprocess

    gxx = shutil.which("g++")
    assert gxx is not None, "g++ is required for host unit tests"

    dcc_src = (BRIDGES_DIR / "dcc_stub" / "dccservice_stub.cpp").read_text(encoding="utf-8")
    # 1. Pure Samsung SkinTempSensor parser must exist and handle data[0]==1.0f/2.0f/0/3/4 + scalar fallback
    assert "extractSamsungSkinTempSamples(" in dcc_src, (
        "dccservice_stub.cpp must implement extractSamsungSkinTempSamples() for Samsung SkinTempSensor"
    )
    # 2. Acquisition window must cover Samsung SkinTempHandler FREQUENCY=60s (>= 75000 ms)
    m_dur = re.search(r"kTempSampleDurationMs\s*=\s*(\d+)", dcc_src)
    assert m_dur and int(m_dur.group(1)) >= 75000, (
        f"kTempSampleDurationMs must be >= 75000 ms to cover Samsung 60s cadence (got {m_dur and m_dur.group(1)})"
    )
    m_bg = re.search(r"kBgTempProbeMaxMs\s*=\s*(\d+)", dcc_src)
    assert m_bg and int(m_bg.group(1)) >= 75000, (
        f"kBgTempProbeMaxMs must be >= 75000 ms to cover Samsung 60s cadence (got {m_bg and m_bg.group(1)})"
    )
    # 3. Dynamic sensor type must be used instead of hardcoding 69686 when name-fallback matches
    assert "mSkinTempSensorType" in dcc_src, (
        "dccservice_stub.cpp must track discovered mSkinTempSensorType for fallback sensor matching"
    )
    # 4. Success-only 30-min rate limit (failure uses short retry cooldown, not 30-min lockout)
    assert "mLastTempProbeSuccessMs" in dcc_src and "mLastTempProbeFailMs" in dcc_src, (
        "dccservice_stub.cpp must separate mLastTempProbeSuccessMs (30m) from mLastTempProbeFailMs (short retry)"
    )

    # 5. Live host C++17 test of extractSamsungSkinTempSamples + encodeTemperatureStatsProto
    parser_start = dcc_src.index("// BEGIN GW_V049_HOST_TESTABLE_SKINTEMP")
    parser_end = dcc_src.index("// END GW_V049_HOST_TESTABLE_SKINTEMP", parser_start) + len("// END GW_V049_HOST_TESTABLE_SKINTEMP")
    pb_start = dcc_src.index("void pbAppendVarint(")
    pb_end = dcc_src.index("bool pbFindVarintField(", pb_start)
    # Include pbFindVarintField + pbFindBytesField for verification
    pb_find_end = dcc_src.index("// ============================================================================", pb_end)
    enc_start = dcc_src.index("std::vector<uint8_t> encodeTemperatureStatsProto(")
    enc_end = dcc_src.index("\n}\n", enc_start) + 3

    harness = tmp_path / "test_v049_skintemp.cpp"
    harness.write_text(
        "#include <cassert>\n"
        "#include <cmath>\n"
        "#include <cstdint>\n"
        "#include <cstdio>\n"
        "#include <cstring>\n"
        "#include <vector>\n\n"
        + dcc_src[pb_start:pb_find_end] + "\n\n"
        + dcc_src[parser_start:parser_end] + "\n\n"
        + dcc_src[enc_start:enc_end] + "\n\n"
        "int main() {\n"
        "    // A. Samsung SkinTempSensor header(0.0f) and trailer(4.0f) -> 0 samples\n"
        "    float hdr[16] = {0.0f, 1.0f, 0.0f, 0.0f, 2.0f};\n"
        "    SkinTempParsedBatch b = extractSamsungSkinTempSamples(hdr);\n"
        "    assert(b.count == 0);\n"
        "    float trl[16] = {4.0f};\n"
        "    assert(extractSamsungSkinTempSamples(trl).count == 0);\n\n"
        "    // B. Samsung SkinTempSensor normal batch(1.0f): up to 3 records at k=1,5,9 (idx, amb, obj, acc)\n"
        "    float norm[16] = {};\n"
        "    norm[0] = 1.0f;\n"
        "    norm[1] = 0.0f; norm[2] = 26.50f; norm[3] = 34.15f; norm[4] = 0.0f;\n"
        "    norm[5] = 1.0f; norm[6] = 26.40f; norm[7] = 34.65f; norm[8] = 1.0f;\n"
        "    norm[9] = 2.0f; norm[10] = 0.0f;  norm[11] = 0.0f;  norm[12] = 0.0f;  // empty 3rd slot\n"
        "    b = extractSamsungSkinTempSamples(norm);\n"
        "    assert(b.count == 2);\n"
        "    assert(std::fabs(b.objTempC[0] - 34.15f) < 0.01f);\n"
        "    assert(std::fabs(b.objTempC[1] - 34.65f) < 0.01f);\n\n"
        "    // C. Samsung SkinTempSensor debug event(2.0f): data[1]=amb, data[2]=obj, data[3]=acc\n"
        "    float dbg[16] = {};\n"
        "    dbg[0] = 2.0f; dbg[1] = 25.0f; dbg[2] = 35.10f; dbg[3] = 0.0f;\n"
        "    b = extractSamsungSkinTempSamples(dbg);\n"
        "    assert(b.count == 1 && std::fabs(b.objTempC[0] - 35.10f) < 0.01f);\n\n"
        "    // D. Direct scalar Celsius fallback (data[0] in [20, 45])\n"
        "    float sc[16] = {33.80f};\n"
        "    b = extractSamsungSkinTempSamples(sc);\n"
        "    assert(b.count == 1 && std::fabs(b.objTempC[0] - 33.80f) < 0.01f);\n\n"
        "    // E. X3 McuTemperatureStatsRecord state semantics:\n"
        "    //    Empty history -> remainingDays=0, state=1 ('No data', NEVER state=0 crash or blank!)\n"
        "    auto emptyP = encodeTemperatureStatsProto(1700000000u, {});\n"
        "    uint64_t f1 = 99, f2 = 99, f3 = 99;\n"
        "    assert(pbFindVarintField(emptyP.data(), emptyP.size(), 1u, &f1) && f1 == 0u);\n"
        "    assert(pbFindVarintField(emptyP.data(), emptyP.size(), 2u, &f2) && f2 == 1u);\n"
        "    assert(pbFindVarintField(emptyP.data(), emptyP.size(), 3u, &f3) && f3 >= 100u);\n\n"
        "    //    Populated history -> remainingDays=0, state=0 (normal data!), temps ordered most-recent-first\n"
        "    auto dataP = encodeTemperatureStatsProto(1700000000u, {10, -25, 45});\n"
        "    f2 = 99;\n"
        "    assert(pbFindVarintField(dataP.data(), dataP.size(), 2u, &f2) && f2 == 0u);\n"
        "    std::vector<uint8_t> packed;\n"
        "    assert(pbFindBytesField(dataP.data(), dataP.size(), 5u, &packed) && !packed.empty());\n"
        "    // First varint in packed field 5 must be 45 (most recent), NOT 10 (oldest)!\n"
        "    assert(packed[0] == 45u);\n"
        "    std::printf(\"[PASS] v0.4.9 WristTemp Samsung parser + X3 state=0/1 & recent-first OK\\n\");\n"
        "    return 0;\n"
        "}\n",
        encoding="utf-8",
    )
    exe = tmp_path / "test_v049_skintemp"
    r = subprocess.run([gxx, "-std=c++17", "-Wall", "-Wextra", "-Wno-unused-function", "-Werror",
                        str(harness), "-o", str(exe)], capture_output=True, text=True)
    assert r.returncode == 0, f"compile failed:\n{r.stderr}"
    run = subprocess.run([str(exe)], capture_output=True, text=True, check=True)
    assert "[PASS] v0.4.9 WristTemp Samsung parser + X3 state=0/1 & recent-first OK" in run.stdout


def test_x3_v049_checkup_spo2_afe_scheduling() -> None:
    """TDD Phase 3: Verify 60s checkup SpO2 & AFE4510S scheduler fixes in dccservice_stub.cpp:
    1. mAssessmentLeadWatchActive is decoupled from afeBusy / deferred SpO2 release / fgBusy
       (only real hardware mBridgeAfeEcgActive gates AFE4510S exclusion).
    2. Mid-flight ECG preemption extends mSpo2MeasureDeadlineMs so deferred SpO2 does not expire
       before ECG completes, and deferred release runs before timeout check + refreshes 407=1.
    3. Cold-start onAfeEcgActiveEvent(true) with loopRunning && !mOpticalHwActualOn &&
       !mOpticalTransitionInFlight grants immediate GWAK OK without 500ms BUSY backoff.
    4. Real SpO2 cache supports persisted wall-clock timestamp up to 45 min (2700s), and cancelling
       a deferred checkup SpO2 arms a single screen-on/on-wrist post-ECG real SPO2ManualSensor refresh."""
    dcc_src = (BRIDGES_DIR / "dcc_stub" / "dccservice_stub.cpp").read_text(encoding="utf-8")

    # 1. afeBusy must NOT include mAssessmentLeadWatchActive
    assert "const bool afeBusy = mBridgeAfeEcgActive || mAssessmentLeadWatchActive;" not in dcc_src, (
        "afeBusy must only depend on real hardware mBridgeAfeEcgActive, not mAssessmentLeadWatchActive"
    )
    assert "if (afeFree && !mAssessmentLeadWatchActive)" not in dcc_src, (
        "Deferred SpO2 release must depend on afeFree (hardware ECG off + cooldown), not !mAssessmentLeadWatchActive"
    )
    # 2. Mid-flight preemption extends deadline + deferred release precedes timeout + considers deferred deadline
    assert "kSpo2CheckupCacheFreshMs = 900000" in dcc_src, (
        "dccservice_stub.cpp must define kSpo2CheckupCacheFreshMs = 900000 (15-min real SpO2 cache window)"
    )
    assert "isRecentRealSpo2AvailableLocked(" in dcc_src, (
        "dccservice_stub.cpp must check both monotonic and persisted wall-clock real SpO2 freshness"
    )
    # 3. Cold-start GWAK OK guard using mOpticalTransitionInFlight
    assert "mOpticalTransitionInFlight" in dcc_src, (
        "dccservice_stub.cpp must track mOpticalTransitionInFlight for race-free cold-start GWAK OK"
    )
    # 4. Post-ECG one-shot real SpO2 refresh uses dedicated state independent of bgAllowed
    assert "mSpo2PostEcgRefreshPending" in dcc_src, (
        "dccservice_stub.cpp must arm one-shot post-ECG real SpO2 refresh after deferred checkup cancellation"
    )
    assert "mSpo2PostEcgRefreshActive" in dcc_src, (
        "dccservice_stub.cpp must run post-ECG SpO2 refresh via dedicated mSpo2PostEcgRefreshActive independent of bgAllowed"
    )
    # 5. considerDeadline must cover deferred SpO2 as well
    assert "considerDeadline(mSpo2MeasureActive && !mSpo2DeferredForAfe," not in dcc_src, (
        "considerDeadline must include deferred SpO2 deadline"
    )


def test_x3_v049_health_protocols_and_four_rings(tmp_path: Path) -> None:
    """TDD Phase 4: Verify X3 A.318 watch-side health protocol fixes & Four Rings tracking:
    1. 16129 Settings$HostSet fields (f18=HR, f6=OSA, f8=REM, f22=ALLSPO, f1..f4 goals) — NOT f5/f7/f26.
    2. 16133->16134 (Settings$McuAllSw), 16137->16138, 1543->1544, 1835->1836, 2329->2330 handlers.
    3. 1537->1538 SpO2$SpO2Item f2/f3 bit-packed ByteString (wire type 2, M1/a.java:638-650 exact decode).
    4. 2305->2306 HeartRate$HeartRateItem f1 offset in SECONDS (not minutes).
    5. Four Rings real activeHours bitmask, workout minutes/calories, user goals, kMaxStepHistory >= 512."""
    import shutil
    import subprocess

    gxx = shutil.which("g++")
    assert gxx is not None, "g++ is required for host unit tests"

    dcc_src = (BRIDGES_DIR / "dcc_stub" / "dccservice_stub.cpp").read_text(encoding="utf-8")
    for sym in (
        "// BEGIN GW_V049_HOST_TESTABLE_HEALTH_PROTOS",
        "encodeSpo2DetailPacketProto(",
        "encodeHrDetailPacketProto(",
        "encodeActivityStatsPacketProto(",
        "encodeHrStatDetailProto(",
        "kMcuMsgHealthAllSwReq",
        "kMcuMsgDailyOxygenStatsReq",
        "mActiveHoursMask",
        "mDailyWorkoutSec",
        "mDailySportCalories",
        "mStepGoal",
    ):
        assert sym in dcc_src, f"dccservice_stub.cpp missing Phase 4 symbol: {sym}"

    m_cap = re.search(r"kMaxStepHistory\s*=\s*(\d+)", dcc_src)
    assert m_cap and int(m_cap.group(1)) >= 512, (
        f"kMaxStepHistory must be >= 512 (got {m_cap and m_cap.group(1)})"
    )

    pb_start = dcc_src.index("void pbAppendVarint(")
    pb_end = dcc_src.index("// ============================================================================",
                           dcc_src.index("bool pbFindVarintField(", pb_start))
    hp_start = dcc_src.index("// BEGIN GW_V049_HOST_TESTABLE_HEALTH_PROTOS")
    hp_end = dcc_src.index("// END GW_V049_HOST_TESTABLE_HEALTH_PROTOS", hp_start) + len("// END GW_V049_HOST_TESTABLE_HEALTH_PROTOS")

    harness = tmp_path / "test_v049_health_protos.cpp"
    harness.write_text(
        "#include <algorithm>\n"
        "#include <cassert>\n"
        "#include <cmath>\n"
        "#include <cstdint>\n"
        "#include <cstdio>\n"
        "#include <cstring>\n"
        "#include <vector>\n\n"
        + dcc_src[pb_start:pb_end] + "\n\n"
        + dcc_src[hp_start:hp_end] + "\n\n"
        "int main() {\n"
        "    // 1. Settings$HostSet (16129): f18=HR, f6=OSA, f8=REM, f22=ALLSPO, f1..f4 goals.\n"
        "    //    Old wrong McuSet fields (f5=FC, f7=BREATHE, f26=VOICEPACK) must NOT toggle HR/Stress/AllSpO2!\n"
        "    std::vector<uint8_t> oldWrong, subOn;\n"
        "    pbAppendUInt32(&subOn, 1u, 1u, true);\n"
        "    pbAppendBytes(&oldWrong, 5u, subOn);\n"
        "    pbAppendBytes(&oldWrong, 7u, subOn);\n"
        "    pbAppendBytes(&oldWrong, 26u, subOn);\n"
        "    auto pWrong = parseHealthSwitchMcuSet(oldWrong.data(), oldWrong.size());\n"
        "    assert(!pWrong.hasHr && !pWrong.hasStress && !pWrong.hasAllSpo2 && !pWrong.hasOsa);\n\n"
        "    std::vector<uint8_t> hostSet, gStep, gCal, gEx, gAct;\n"
        "    pbAppendUInt32(&gStep, 1u, 10000u, true);\n"
        "    pbAppendUInt32(&gCal, 1u, 450u, true);\n"
        "    pbAppendUInt32(&gEx, 1u, 45u, true);\n"
        "    pbAppendUInt32(&gAct, 1u, 10u, true);\n"
        "    pbAppendBytes(&hostSet, 1u, gStep);\n"
        "    pbAppendBytes(&hostSet, 2u, gCal);\n"
        "    pbAppendBytes(&hostSet, 3u, gEx);\n"
        "    pbAppendBytes(&hostSet, 4u, gAct);\n"
        "    pbAppendBytes(&hostSet, 6u, subOn);   // OSA\n"
        "    pbAppendBytes(&hostSet, 8u, subOn);   // REM\n"
        "    pbAppendBytes(&hostSet, 18u, subOn);  // HR\n"
        "    pbAppendBytes(&hostSet, 22u, subOn);  // ALLSPO\n"
        "    auto pOk = parseHealthSwitchMcuSet(hostSet.data(), hostSet.size());\n"
        "    assert(pOk.hasHr && pOk.hrEnable);\n"
        "    assert(pOk.hasOsa && pOk.osaEnable);\n"
        "    assert(pOk.hasRem && pOk.remEnable);\n"
        "    assert(pOk.hasAllSpo2 && pOk.allSpo2Enable);\n"
        "    assert(pOk.hasStepGoal && pOk.stepGoal == 10000u);\n"
        "    assert(pOk.hasCalorieGoal && pOk.calorieGoal == 450u);\n"
        "    assert(pOk.hasExerciseGoal && pOk.exerciseGoal == 45u);\n"
        "    assert(pOk.hasActiveGoal && pOk.activeGoal == 10u);\n\n"
        "    // 2. SpO2$SpO2Item (1537->1538): f2=type_offset ByteString, f3=spo2 ByteString (M1/a.java:638-650)\n"
        "    std::vector<Spo2HistoryItem> spo2s = {{1700000025u, 97u}, {1700000145u, 95u}};\n"
        "    auto spPkt = encodeSpo2DetailPacketProto(spo2s, 0u);\n"
        "    uint64_t spStart = 0;\n"
        "    assert(pbFindVarintField(spPkt.data(), spPkt.size(), 2u, &spStart));\n"
        "    std::vector<uint8_t> spItem, f2Bytes, f3Bytes;\n"
        "    assert(pbFindBytesField(spPkt.data(), spPkt.size(), 4u, &spItem));\n"
        "    uint64_t minOff = 999;\n"
        "    assert(pbFindVarintField(spItem.data(), spItem.size(), 1u, &minOff) && minOff == 0u);\n"
        "    assert(pbFindBytesField(spItem.data(), spItem.size(), 2u, &f2Bytes) && f2Bytes.size() == 1u);\n"
        "    assert(pbFindBytesField(spItem.data(), spItem.size(), 3u, &f3Bytes) && f3Bytes.size() == 1u);\n"
        "    // Exact X3 M1/a.java:641-649 decode check:\n"
        "    const uint32_t decSec = (f2Bytes[0] >> 2) & 0x3fu;\n"
        "    const uint32_t decPct = ((f3Bytes[0] >> 3) & 0x1fu) + 69u;\n"
        "    const uint32_t decRel = f3Bytes[0] & 0x3u;\n"
        "    assert(spStart + minOff * 60u + decSec == 1700000025u);\n"
        "    assert(decPct == 97u && decRel >= 2u);\n"
        "    // P2-17: all-invalid SpO2 samples must omit f2(startTime)/f3(endTime)\n"
        "    std::vector<Spo2HistoryItem> badSpo2 = {{1700000025u, 50u}, {1700000145u, 120u}};\n"
        "    auto badPkt = encodeSpo2DetailPacketProto(badSpo2, 0u);\n"
        "    uint64_t badStart = 0;\n"
        "    assert(!pbFindVarintField(badPkt.data(), badPkt.size(), 2u, &badStart));\n\n"
        "    // 3. HeartRate$HeartRateItem (2305->2306): offset in SECONDS (M1/a.java:484)\n"
        "    std::vector<HrHistoryItem> hrs = {{1700000000u, 68u, 3u}, {1700000125u, 74u, 3u}};\n"
        "    auto hrPkt = encodeHrDetailPacketProto(hrs);\n"
        "    uint64_t hrStart = 0;\n"
        "    assert(pbFindVarintField(hrPkt.data(), hrPkt.size(), 2u, &hrStart));\n"
        "    // Walk all field-4 submessages; second item must reconstruct 1700000125u (offset==145s, NOT 2m!)\n"
        "    size_t pos = 0; int hrCount = 0; uint64_t secondOff = 0;\n"
        "    while (pos < hrPkt.size()) {\n"
        "        uint64_t tag = 0; assert(pbReadVarint(hrPkt.data(), hrPkt.size(), &pos, &tag));\n"
        "        uint32_t fn = static_cast<uint32_t>(tag >> 3), wt = static_cast<uint32_t>(tag & 7u);\n"
        "        if (wt == 0u) { uint64_t v = 0; assert(pbReadVarint(hrPkt.data(), hrPkt.size(), &pos, &v)); }\n"
        "        else if (wt == 2u) {\n"
        "            uint64_t sl = 0; assert(pbReadVarint(hrPkt.data(), hrPkt.size(), &pos, &sl));\n"
        "            if (fn == 4u) {\n"
        "                ++hrCount;\n"
        "                if (hrCount == 2) assert(pbFindVarintField(hrPkt.data() + pos, sl, 1u, &secondOff));\n"
        "            }\n"
        "            pos += static_cast<size_t>(sl);\n"
        "        }\n"
        "    }\n"
        "    assert(hrCount == 2 && hrStart + secondOff == 1700000125u && secondOff == 145u);\n\n"
        "    // 4. Four Rings (Daily$DailyUiStats + Daily$ActivityStatsPacket 1835->1836) + HrStatDetail (2329->2330)\n"
        "    FourRingsSummary fr{};\n"
        "    fr.steps = 2500u; fr.activeCalories = 280u; fr.distanceM = 1800u;\n"
        "    fr.exerciseMin = 35u; fr.activeHours = 7u;\n"
        "    fr.stepGoal = 10000u; fr.calorieGoal = 450u; fr.exerciseGoal = 45u; fr.activeHourGoal = 10u;\n"
        "    auto uiPkt = encodeDailyUiStatsProto(fr, 120u);\n"
        "    std::vector<uint8_t> dSub, gSub;\n"
        "    assert(pbFindBytesField(uiPkt.data(), uiPkt.size(), 1u, &dSub));\n"
        "    assert(pbFindBytesField(uiPkt.data(), uiPkt.size(), 2u, &gSub));\n"
        "    uint64_t cal = 0, exm = 0, actH = 0, gSteps = 0;\n"
        "    assert(pbFindVarintField(dSub.data(), dSub.size(), 2u, &cal) && cal == 280u);\n"
        "    assert(pbFindVarintField(dSub.data(), dSub.size(), 3u, &exm) && exm == 35u);\n"
        "    assert(pbFindVarintField(dSub.data(), dSub.size(), 4u, &actH) && actH == 7u);\n"
        "    assert(pbFindVarintField(gSub.data(), gSub.size(), 1u, &gSteps) && gSteps == 10000u);\n\n"
        "    auto actStats = encodeActivityStatsPacketProto(1700000000u, fr);\n"
        "    std::vector<uint8_t> actRec;\n"
        "    assert(pbFindBytesField(actStats.data(), actStats.size(), 4u, &actRec));\n"
        "    uint64_t recSteps = 0, recAct = 0;\n"
        "    assert(pbFindVarintField(actRec.data(), actRec.size(), 3u, &recSteps) && recSteps == 2500u);\n"
        "    assert(pbFindVarintField(actRec.data(), actRec.size(), 7u, &recAct) && recAct == 7u);\n\n"
        "    auto hrStats = encodeHrStatDetailProto(1700000000u, 62u, 88u, 55u);\n"
        "    std::vector<uint8_t> hrRec;\n"
        "    uint64_t restHr = 0;\n"
        "    assert(pbFindBytesField(hrStats.data(), hrStats.size(), 4u, &hrRec));\n"
        "    assert(pbFindVarintField(hrRec.data(), hrRec.size(), 3u, &restHr) && restHr == 62u);\n"
        "    std::printf(\"[PASS] v0.4.9 HealthProtos 16129+SpO2ByteString+HrSec+1835/2329+FourRings OK\\n\");\n"
        "    return 0;\n"
        "}\n",
        encoding="utf-8",
    )
    exe = tmp_path / "test_v049_health_protos"
    r = subprocess.run([gxx, "-std=c++17", "-Wall", "-Wextra", "-Wno-unused-function", "-Werror",
                        str(harness), "-o", str(exe)], capture_output=True, text=True)
    assert r.returncode == 0, f"compile failed:\n{r.stderr}"
    run = subprocess.run([str(exe)], capture_output=True, text=True, check=True)
    assert "[PASS] v0.4.9 HealthProtos 16129+SpO2ByteString+HrSec+1835/2329+FourRings OK" in run.stdout


def test_x3_v049_bt_ancs_dm_work_mode_and_oaf_shim(tmp_path: Path) -> None:
    """Phase 5+6 TDD: X3 6-field DM_WORK_MODE(35), OAF_LINK vs ANCS separation, SC REQ vs SC RSP, wear:health2, perm 106->100, MCU health CIDs, pending TX queue, adv suppression, shadow a49ebb15 retry."""
    import shutil
    import subprocess

    gcc = shutil.which("gcc")
    assert gcc is not None, "gcc is required for libbluetooth_shim host test"

    shim_path = (PORT_DIR / "shims" / "libbluetooth_shim.c").resolve()
    bt_src = shim_path.read_text(encoding="utf-8")

    # Static invariants for Phase 5 & Phase 6
    for sym in (
        "GW_DCC_EVENT_TYPE_OAF_LINK",
        "notify_dcc_oaf_link_state",
        "parse_dm_work_mode_req",
        "build_dm_work_mode_reply_v2",
        "is_mcu_health_sync_cid",
        "maybe_rewrite_dm_perm_106_to_100",
        "send_oaf_inbound_to_dcc",
        "gw_oaf_pending_queue_t",
        "gw_oaf_pending_q_push",
        "gw_oaf_pending_q_pop_channel",
        "shadow_retry_count",
    ):
        assert sym in bt_src, f"libbluetooth_shim.c missing Phase 5/6 symbol: {sym}"

    # BLE disconnect must suppress bb15 connectable adv when RFCOMM OAF is live
    conn_cb_idx = bt_src.index("static void shim_gatts_connection_cb(")
    conn_cb_end = bt_src.index("static void shim_gatts_service_added_cb(", conn_cb_idx)
    conn_cb_body = bt_src[conn_cb_idx:conn_cb_end]
    assert "!g_rfcomm_ancs_active" in conn_cb_body, "shim_gatts_connection_cb must suppress bb15 adv while RFCOMM is active"
    assert "g_aa15_ancs_has_ble = 0" in conn_cb_body, "shim_gatts_connection_cb must clear g_aa15_ancs_has_ble on disconnect"

    # RFCOMM disconnect must clear g_rfcomm_has_bt and emit OAF_LINK (never fake ANCS)
    rf_idx = bt_src.index("static void* oaf_rfcomm_stream_proxy_thread(")
    rf_end = bt_src.index("static int spawn_oaf_rfcomm_stream_proxy(", rf_idx)
    rf_body = bt_src[rf_idx:rf_end]
    assert "g_rfcomm_has_bt = 0" in rf_body, "RFCOMM teardown must clear g_rfcomm_has_bt"
    assert "notify_dcc_oaf_link_state(" in rf_body, "RFCOMM proxy must notify OAF_LINK state"
    assert "notify_dcc_ancs_state(" not in rf_body, "RFCOMM proxy must NEVER emit fake iOS ANCS state on Android"

    # shim_gatts_delete_service must also clear g_aa15_oobe_session_id and g_oaf_pending_q
    del_idx = bt_src.index("static int shim_gatts_delete_service(")
    del_end = bt_src.index("static int shim_gatts_send_indication(", del_idx)
    del_body = bt_src[del_idx:del_end]
    assert "g_aa15_oobe_session_id = 0" in del_body, "shim_gatts_delete_service must clear g_aa15_oobe_session_id"
    assert "gw_oaf_pending_q_clear(&g_oaf_pending_q)" in del_body, "shim_gatts_delete_service must clear g_oaf_pending_q"

    # P0-1: dispatch_gatts_req_write must NEVER call send_ble_oaf_single_frame synchronously on Fluoride thread
    wr_idx = bt_src.index("static void dispatch_gatts_req_write(")
    wr_end = bt_src.index("static void shim_gatts_req_write_char_cb(", wr_idx)
    wr_body = bt_src[wr_idx:wr_end]
    assert "send_ble_oaf_single_frame(" not in wr_body, (
        "dispatch_gatts_req_write must offload AA15 DM_WORK_MODE(35) to dm_work_mode_reply_thread"
    )
    assert "aa_task->is_aa15 = 1;" in wr_body, "AA15 DM_WORK_MODE(35) must dispatch via dm_task worker"
    # P0-2: disconnect/teardown paths must clear g_oaf_pending_q
    assert "gw_oaf_pending_q_clear(&g_oaf_pending_q)" in conn_cb_body
    assert "gw_oaf_pending_q_clear(&g_oaf_pending_q)" in rf_body
    # P1-6: RFCOMM bridge TX must verify tx_alive && tx_gen == rf_gen under tx_lock
    assert "rf_proxy->tx_alive && rf_proxy->tx_gen == rf_gen" in bt_src
    # P1-12: shadow RFCOMM retry counter resets upon recovery
    assert "mux->shadow_retry_count = 0u;" in bt_src
    # P2-14: channel-open worker coalesces opened_mask into g_oaf_pending_open_mask
    assert "g_oaf_pending_open_mask |= opened_mask;" in bt_src

    (tmp_path / "android").mkdir()
    (tmp_path / "sys").mkdir()
    (tmp_path / "android" / "log.h").write_text(
        "#define ANDROID_LOG_INFO 4\n#define ANDROID_LOG_WARN 5\n#define ANDROID_LOG_ERROR 6\n"
        "static inline int __android_log_print(int p, const char* t, const char* f, ...) { (void)p;(void)t;(void)f; return 0; }\n",
        encoding="utf-8",
    )
    (tmp_path / "sys" / "system_properties.h").write_text(
        "#define PROP_VALUE_MAX 92\n"
        "static inline int __system_property_get(const char* k, char* v) { (void)k; v[0]=0; return 0; }\n",
        encoding="utf-8",
    )

    driver = tmp_path / "bt_v049_test.c"
    driver.write_text(
        f"""
#define _GNU_SOURCE
#define _Static_assert(a, b)
#include "{shim_path}"
#include <assert.h>

static size_t make_sc_frame(uint8_t out[128], uint8_t msg_type, const char* prof,
                            uint8_t status, uint16_t sess_id) {{
    uint8_t body[96];
    size_t pos = 0u;
    body[pos++] = 0x00u;
    body[pos++] = 0x04u;
    body[pos++] = msg_type;
    write_be16(body + pos, 100u); pos += 2u;
    write_be16(body + pos, 200u); pos += 2u;
    size_t plen = strlen(prof);
    memcpy(body + pos, prof, plen); pos += plen;
    body[pos++] = ';';
    if (msg_type == 0x02u) {{
        body[pos++] = status;
        if (status == 0x00u) {{
            write_be16(body + pos, 1u); pos += 2u;
            write_be16(body + pos, sess_id); pos += 2u;
        }} else {{
            write_be16(body + pos, 0u); pos += 2u;
        }}
    }}
    return oaf_wrap_frame(out, body, pos);
}}

int main(void) {{
    // 1. X3 A.318 6-field DM_WORK_MODE(35) parse & reply_v2 (m55c0.bin 0x1071cf84)
    const uint8_t x3_wm_req[] = {{
        0x08u, 0x00u,                         // f1 work_mode = 0
        0x10u, 0x07u,                         // f2 req_seq = 7
        0x18u, 0x01u,                         // f3 = 1
        0x20u, 0x01u,                         // f4 phone_type = 1 (Android)
        0x28u, 0x01u,                         // f5 pairing_seq = 1 (primary)
        0x32u, 0x06u, 0xAAu, 0xBBu, 0xCCu, 0xDDu, 0xEEu, 0xFFu // f6 6-byte MAC
    }};
    gw_dm_work_mode_req_t parsed;
    memset(&parsed, 0, sizeof(parsed));
    assert(parse_dm_work_mode_req(x3_wm_req, sizeof(x3_wm_req), &parsed) == 1);
    assert(parsed.req_f2 == 7u);
    assert(parsed.has_f4 && parsed.phone_type == 1u);
    assert(parsed.has_f5 && parsed.pairing_seq == 1u);
    assert(parsed.has_f6 && parsed.f6_len == 6u && parsed.f6[0] == 0xAAu && parsed.f6[5] == 0xFFu);

    uint32_t compat_f2 = 0u;
    assert(is_pure_varint_dm_work_mode_req(x3_wm_req, sizeof(x3_wm_req), &compat_f2) == 1);
    assert(compat_f2 == 7u);

    // PeerDeviceInfo(35) has string in f1 (wire type 2) -> MUST be rejected!
    const uint8_t peer_info[] = {{0x0Au, 0x04u, 'O', 'P', 'P', 'O'}};
    assert(parse_dm_work_mode_req(peer_info, sizeof(peer_info), &parsed) == 0);
    assert(is_pure_varint_dm_work_mode_req(peer_info, sizeof(peer_info), &compat_f2) == 0);

    // Reply must echo f2=7, constant f3=1, f4=1, f5=1, f6=MAC, work_mode f1=1
    uint8_t wm_rsp[64];
    size_t wm_rlen = build_dm_work_mode_reply_v2(wm_rsp, 5u, &parsed);
    assert(wm_rlen >= 24u);
    uint16_t wm_blen = read_be16(wm_rsp);
    assert(wm_rlen == (size_t)wm_blen + 6u);
    assert(oaf_crc16_arc(wm_rsp, 2u) == read_be16(wm_rsp + 2u));
    assert(oaf_crc16_arc(wm_rsp + 4u, wm_blen) == read_be16(wm_rsp + 4u + wm_blen));
    assert(wm_rsp[6] == 0x00u && wm_rsp[7] == (uint8_t)GW_OAF_DM_CMD_WORK_MODE);
    gw_dm_work_mode_req_t dec_rsp;
    memset(&dec_rsp, 0, sizeof(dec_rsp));
    assert(parse_dm_work_mode_req(wm_rsp + 8u, (size_t)wm_blen - 4u, &dec_rsp) == 1);
    assert(dec_rsp.work_mode == 1u && dec_rsp.req_f2 == 7u && dec_rsp.f3 == 1u);
    assert(dec_rsp.has_f4 && dec_rsp.phone_type == 1u);
    assert(dec_rsp.has_f5 && dec_rsp.pairing_seq == 1u);
    assert(dec_rsp.has_f6 && dec_rsp.f6_len == 6u && dec_rsp.f6[0] == 0xAAu && dec_rsp.f6[5] == 0xFFu);

    uint8_t routed[64];
    assert(build_watch_dm_reply(routed, 5u, &parsed, 99u) == wm_rlen);
    assert(memcmp(routed, wm_rsp, wm_rlen) == 0);

    // 2. oaf_profile_matches accepts v2 aliases ("wear:health2", "wear:devicemanager2") & rejects ".game"
    assert(oaf_profile_matches((const uint8_t*)"wear:health", 11u, "wear:health") == 1);
    assert(oaf_profile_matches((const uint8_t*)"wear:health:1.0", 15u, "wear:health") == 1);
    assert(oaf_profile_matches((const uint8_t*)"wear:health2", 12u, "wear:health") == 1);
    assert(oaf_profile_matches((const uint8_t*)"wear:health2:1.0", 16u, "wear:health") == 1);
    assert(oaf_profile_matches((const uint8_t*)"wear:devicemanager2", 19u, "wear:devicemanager") == 1);
    assert(oaf_profile_matches((const uint8_t*)"wear:health.game", 16u, "wear:health") == 0);
    assert(oaf_profile_matches((const uint8_t*)"wear:health.ftsport_record2", 27u, "wear:health") == 0);
    assert(oaf_profile_matches((const uint8_t*)"wear:health20", 13u, "wear:health") == 0);

    // 3. SC REQ (0x01) and rejected SC RSP (status!=0) must NOT fire OAF_LINK; accepted SC RSP (status==0) MUST!
    uint8_t sc_req[128], sc_rej[128], sc_ok[128];
    size_t l_req = make_sc_frame(sc_req, 0x01u, "wear:health2", 0x00u, 0u);
    size_t l_rej = make_sc_frame(sc_rej, 0x02u, "wear:health2", 0x04u, 0u);
    size_t l_ok  = make_sc_frame(sc_ok,  0x02u, "wear:health2", 0x00u, 9u);

    g_aa15_ancs_conn_id = -1;
    g_aa15_health_session_id = 0u;
    g_aa15_health_conn_id = -1;
    gw_byte_vec_t v_req = {{sc_req, sc_req + l_req, sc_req + l_req}};
    gw_byte_vec_t v_rej = {{sc_rej, sc_rej + l_rej, sc_rej + l_rej}};
    gw_byte_vec_t v_ok  = {{sc_ok,  sc_ok  + l_ok,  sc_ok  + l_ok}};
    int link_notify = -1;
    uint8_t opened_mask = 0u;
    snoop_aa15_oaf_locked(42, &v_req, "rx", &link_notify, &opened_mask);
    assert(link_notify == -1 && g_aa15_ancs_conn_id == -1 && opened_mask == 0u);
    snoop_aa15_oaf_locked(42, &v_rej, "tx", &link_notify, &opened_mask);
    assert(link_notify == -1 && g_aa15_ancs_conn_id == -1 && opened_mask == 0u);
    snoop_aa15_oaf_locked(42, &v_ok, "tx", &link_notify, &opened_mask);
    assert(link_notify == 1 && g_aa15_ancs_conn_id == 42);
    assert(g_aa15_health_session_id == 9u && g_aa15_health_conn_id == 42);
    assert((opened_mask & (1u << GW_OAF_BRIDGE_CHAN_HEALTH)) != 0u);

    // Same for RFCOMM snooping
    gw_rfcomm_oaf_proxy_t rf;
    memset(&rf, 0, sizeof(rf));
    g_rfcomm_ancs_active = 0;
    g_ble_advertiser = &rf;  // opaque sentinel, never dereferenced
    g_a319_adv_id = 7;
    void* stop_iface = NULL;
    int stop_id = -1;
    link_notify = -1; opened_mask = 0u;
    snoop_rfcomm_oaf_frame_locked(&rf, sc_req, l_req, "rx", &link_notify, &opened_mask, &stop_iface, &stop_id);
    assert(link_notify == -1 && g_rfcomm_ancs_active == 0 && opened_mask == 0u);
    assert(stop_iface == NULL && stop_id == -1 && g_a319_adv_id == 7);
    snoop_rfcomm_oaf_frame_locked(&rf, sc_rej, l_rej, "tx", &link_notify, &opened_mask, &stop_iface, &stop_id);
    assert(link_notify == -1 && g_rfcomm_ancs_active == 0 && opened_mask == 0u);
    assert(stop_iface == NULL && stop_id == -1 && g_a319_adv_id == 7);
    snoop_rfcomm_oaf_frame_locked(&rf, sc_ok, l_ok, "tx", &link_notify, &opened_mask, &stop_iface, &stop_id);
    assert(link_notify == 1 && g_rfcomm_ancs_active == 1 && rf.health_session_id == 9u);
    assert((opened_mask & (1u << GW_OAF_BRIDGE_CHAN_HEALTH)) != 0u);
    assert(stop_iface == &rf && stop_id == 7 && g_a319_adv_id == -1);
    stop_iface = NULL; stop_id = -1;
    snoop_rfcomm_oaf_frame_locked(&rf, sc_ok, l_ok, "tx", &link_notify, &opened_mask, &stop_iface, &stop_id);
    assert(stop_iface == NULL && stop_id == -1);  // no double unregister
    g_ble_advertiser = NULL;

    // 4. Screenshot permission cmd 106 -> 100 rewrite with valid OAF CRC16
    const uint8_t perm_pb[] = {{0x08u, 0x01u, 0x10u, 0x01u}};
    uint8_t dm106[64], dm100[64];
    size_t l106 = build_oaf_dm_data_frame(dm106, sizeof(dm106), 5u, 106u, perm_pb, sizeof(perm_pb));
    size_t l100 = 0u, plen100 = 0u;
    const uint8_t* pptr100 = NULL;
    assert(maybe_rewrite_dm_perm_106_to_100(dm106, l106, 5u, dm100, sizeof(dm100), &l100, &pptr100, &plen100) == 1);
    assert(l100 == l106 && dm100[7] == 100u && plen100 == sizeof(perm_pb));
    assert(memcmp(pptr100, perm_pb, sizeof(perm_pb)) == 0);
    uint16_t b100 = read_be16(dm100);
    assert(oaf_crc16_arc(dm100 + 4u, b100) == read_be16(dm100 + 4u + b100));
    // Non-106 cmd untouched
    uint8_t dm7[64];
    size_t l7 = build_oaf_dm_data_frame(dm7, sizeof(dm7), 5u, 7u, perm_pb, sizeof(perm_pb));
    assert(maybe_rewrite_dm_perm_106_to_100(dm7, l7, 5u, dm100, sizeof(dm100), &l100, &pptr100, &plen100) == 0);

    // 5. MCU-owned health sync CIDs (disjoint from AP HeyHealthService P2/c.java)
    const uint8_t mcu_cids[] = {{10, 12, 47, 53, 61, 83, 85, 87, 121, 123, 198, 199, 218, 219, 229}};
    for (size_t i = 0; i < sizeof(mcu_cids); ++i) {{
        assert(is_mcu_health_sync_cid(mcu_cids[i]) == 1);
    }}
    const uint8_t ap_cids[] = {{3, 26, 39, 68, 106, 135, 161, 166, 225, 234}};
    for (size_t i = 0; i < sizeof(ap_cids); ++i) {{
        assert(is_mcu_health_sync_cid(ap_cids[i]) == 0);
    }}

    // 6. Bounded pending OAF TX queue (cap=16, FIFO per channel, TTL=300s)
    gw_oaf_pending_queue_t q;
    gw_oaf_pending_q_init(&q);
    for (uint8_t i = 0; i < 18u; ++i) {{
        uint8_t b = i;
        uint8_t ch = (i % 2u == 0u) ? GW_OAF_BRIDGE_CHAN_HEALTH : GW_OAF_BRIDGE_CHAN_DM;
        gw_oaf_pending_q_push(&q, ch, (uint8_t)(100u + i), &b, 1u, 1000LL + (int64_t)i);
    }}
    assert(q.count == GW_OAF_PENDING_Q_CAP);
    // Oldest 2 (i=0,1) were evicted, so earliest HEALTH is i=2 (cmd=102)
    uint8_t pop_cmd = 0u;
    uint8_t* pop_buf = NULL;
    size_t pop_len = 0u;
    assert(gw_oaf_pending_q_pop_channel(&q, GW_OAF_BRIDGE_CHAN_HEALTH, 2000LL, &pop_cmd, &pop_buf, &pop_len) == 1);
    assert(pop_cmd == 102u && pop_len == 1u && pop_buf != NULL && pop_buf[0] == 2u);
    free(pop_buf);
    // TTL expiry prunes items older than 300s
    assert(gw_oaf_pending_q_pop_channel(&q, GW_OAF_BRIDGE_CHAN_DM, 1000LL + GW_OAF_PENDING_Q_TTL_MS + 100LL,
                                        &pop_cmd, &pop_buf, &pop_len) == 0);
    assert(q.count == 0u);

    // P1-13: Most-populated-channel eviction preserves DM control frames under a heavy HEALTH burst
    //        AND when pushing a 4th DM frame into a queue holding 3 DM + 13 HEALTH!
    uint8_t dm_byte = 0x5Au;
    assert(gw_oaf_pending_q_push(&q, GW_OAF_BRIDGE_CHAN_DM, 142u, &dm_byte, 1u, 5000LL) == 1);
    for (uint8_t i = 0; i < 24u; ++i) {{
        assert(gw_oaf_pending_q_push(&q, GW_OAF_BRIDGE_CHAN_HEALTH, (uint8_t)(10u + i), &i, 1u, 5001LL + i) == 1);
    }}
    assert(q.count == GW_OAF_PENDING_Q_CAP);
    assert(gw_oaf_pending_q_pop_channel(&q, GW_OAF_BRIDGE_CHAN_DM, 6000LL, &pop_cmd, &pop_buf, &pop_len) == 1);
    assert(pop_cmd == 142u && pop_len == 1u && pop_buf != NULL && pop_buf[0] == 0x5Au);
    free(pop_buf);
    gw_oaf_pending_q_clear(&q);

    for (uint8_t d = 0; d < 3u; ++d) {{
        assert(gw_oaf_pending_q_push(&q, GW_OAF_BRIDGE_CHAN_DM, (uint8_t)(200u + d), &d, 1u, 6100LL + d) == 1);
    }}
    for (uint8_t h = 0; h < (uint8_t)(GW_OAF_PENDING_Q_CAP - 3u); ++h) {{
        assert(gw_oaf_pending_q_push(&q, GW_OAF_BRIDGE_CHAN_HEALTH, (uint8_t)(30u + h), &h, 1u, 6200LL + h) == 1);
    }}
    uint8_t dm4 = 3u;
    assert(gw_oaf_pending_q_push(&q, GW_OAF_BRIDGE_CHAN_DM, 203u, &dm4, 1u, 6300LL) == 1);
    // All 4 DM items (200, 201, 202, 203) must survive; oldest HEALTH was evicted instead!
    for (uint8_t d = 0; d < 4u; ++d) {{
        assert(gw_oaf_pending_q_pop_channel(&q, GW_OAF_BRIDGE_CHAN_DM, 6400LL, &pop_cmd, &pop_buf, &pop_len) == 1);
        assert(pop_cmd == (uint8_t)(200u + d) && pop_len == 1u && pop_buf != NULL && pop_buf[0] == d);
        free(pop_buf);
    }}
    gw_oaf_pending_q_clear(&q);

    // P0-2: reset_bb15_shadow_locked clears g_oaf_pending_q + g_oaf_pending_open_mask when !g_rfcomm_ancs_active
    g_rfcomm_ancs_active = 0;
    assert(gw_oaf_pending_q_push(&g_oaf_pending_q, GW_OAF_BRIDGE_CHAN_HEALTH, 218u, &dm_byte, 1u, 7000LL) == 1);
    g_oaf_pending_open_mask = 0x03u;
    assert(g_oaf_pending_q.count == 1u);
    reset_bb15_shadow_locked();
    assert(g_oaf_pending_q.count == 0u && g_oaf_pending_open_mask == 0u);

    printf("[PASS] v0.4.9 BT_OAF_SHIM_PHASE5_6 OK\\n");
    return 0;
}}
""",
        encoding="utf-8",
    )

    exe = tmp_path / "bt_v049_test"
    r_cc = subprocess.run(
        [
            gcc,
            "-std=gnu11",
            "-Wall",
            "-Wextra",
            "-Wno-pointer-to-int-cast",
            "-Wno-int-to-pointer-cast",
            "-Wno-format-truncation",
            f"-I{tmp_path}",
            str(driver),
            "-lpthread",
            "-ldl",
            "-o",
            str(exe),
        ],
        capture_output=True,
        text=True,
    )
    assert r_cc.returncode == 0, f"BT v0.4.9 host test compile failed:\n{r_cc.stderr}"
    r_run = subprocess.run([str(exe)], capture_output=True, text=True, check=True)
    assert "[PASS] v0.4.9 BT_OAF_SHIM_PHASE5_6 OK" in r_run.stdout


def test_x3_v049_dcc_gwor_health_sync_perm_and_oaf_link(tmp_path: Path) -> None:
    """Phase 5+6 TDD: DCC GWOR health sync responder, 1114/1115/1113 <-> cmd 142/106, OAF_LINK vs ANCS separation, and OAF TX retry queue."""
    import shutil
    import subprocess

    gxx = shutil.which("g++")
    assert gxx is not None, "g++ is required for DCC v0.4.9 host tests"

    dcc_path = PORT_DIR / "hal_bridges" / "dcc_stub" / "dccservice_stub.cpp"
    dcc_src = dcc_path.read_text(encoding="utf-8")

    for sym in (
        "kDccEventTypeOafLink",
        "kOafInboundReqMagic",
        "kMcuMsgSysPermissionNotify",
        "kMcuMsgSysPermissionQuery",
        "kMcuMsgSysPermissionRefresh",
        "onOafLinkStateEvent",
        "handleInboundOafRequest",
        "parseOafInboundRequestPacket",
        "mOafTxRetryQueue",
        "GW_V049_HOST_TESTABLE_OAF_SYNC",
    ):
        assert sym in dcc_src, f"dccservice_stub.cpp missing Phase 5/6 symbol: {sym}"

    # Verify onOafLinkStateEvent guards iOS BLE RPA via Settings.Secure phone_linkage_capacity
    oaf_ev_idx = dcc_src.index("void onOafLinkStateEvent(")
    oaf_ev_end = dcc_src.index("void onAncsStateEvent(", oaf_ev_idx)
    assert 'readAndroidSetting("secure", "phone_linkage_capacity")' in dcc_src[oaf_ev_idx:oaf_ev_end]

    # Verify syncLiveOafState no longer fabricates ancs_connect=1 or 7216 when !hasSeenAncsEvent
    sync_idx = dcc_src.index("auto syncLiveOafState =")
    sync_end = dcc_src.index("auto runContinuousPostOobeLoop =", sync_idx)
    sync_body = dcc_src[sync_idx:sync_end]
    assert "isOafLinkConnected()" in sync_body, "syncLiveOafState must track isOafLinkConnected() separately from ANCS"

    # Compile and execute GW_V049_HOST_TESTABLE_OAF_SYNC unit test
    oaf_start = dcc_src.index("// BEGIN GW_V049_HOST_TESTABLE_OAF_SYNC")
    oaf_end = dcc_src.index("// END GW_V049_HOST_TESTABLE_OAF_SYNC", oaf_start) + len("// END GW_V049_HOST_TESTABLE_OAF_SYNC")
    harness = tmp_path / "test_v049_oaf_sync.cpp"
    harness.write_text(
        "#include <cassert>\n"
        "#include <cstdint>\n"
        "#include <cstdio>\n"
        "#include <cstring>\n"
        "#include <vector>\n\n"
        "static constexpr uint8_t kOafInboundReqMagic[4] = {'G', 'W', 'O', 'R'};\n"
        "static constexpr uint8_t kOafBridgeChanDm = 0u;\n"
        "static constexpr uint8_t kOafBridgeChanHealth = 1u;\n"
        "static constexpr uint8_t kOafBridgeChanSports = 2u;\n"
        "static constexpr uint8_t kOafBridgeChanOobe = 3u;\n"
        "static constexpr size_t kOafInboundMaxPayload = 2040u;\n\n"
        + dcc_src[oaf_start:oaf_end] + "\n\n"
        "int main() {\n"
        "    const uint8_t body[] = {0x08u, 0x90u, 0x01u};\n"
        "    auto pkt = buildOafInboundRequestPacket(218u, kOafBridgeChanHealth, body, sizeof(body));\n"
        "    assert(pkt.size() == 8u + sizeof(body));\n"
        "    uint8_t cmd = 0u, chan = 0u;\n"
        "    const uint8_t* ptr = nullptr;\n"
        "    size_t plen = 0u;\n"
        "    assert(parseOafInboundRequestPacket(pkt.data(), pkt.size(), &cmd, &chan, &ptr, &plen));\n"
        "    assert(cmd == 218u && chan == kOafBridgeChanHealth && plen == sizeof(body));\n"
        "    assert(std::memcmp(ptr, body, sizeof(body)) == 0);\n"
        "    // Reject truncated or bad magic\n"
        "    assert(!parseOafInboundRequestPacket(pkt.data(), pkt.size() - 1u, &cmd, &chan, &ptr, &plen));\n"
        "    pkt[0] = 'X';\n"
        "    assert(!parseOafInboundRequestPacket(pkt.data(), pkt.size(), &cmd, &chan, &ptr, &plen));\n"
        "    std::printf(\"[PASS] v0.4.9 GWOR_PARSE OK\\n\");\n"
        "    return 0;\n"
        "}\n",
        encoding="utf-8",
    )
    exe = tmp_path / "test_v049_oaf_sync"
    r = subprocess.run([gxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", str(harness), "-o", str(exe)],
                       capture_output=True, text=True)
    assert r.returncode == 0, f"GWOR unit test compile failed:\n{r.stderr}"
    run = subprocess.run([str(exe)], capture_output=True, text=True, check=True)
    assert "[PASS] v0.4.9 GWOR_PARSE OK" in run.stdout

    # Also verify full dccservice_stub.cpp --self-test includes Phase 5+6 self-test coverage
    assert "v049OafSyncPermAndLink" in dcc_src, "dccservice_stub.cpp --self-test must exercise Phase 5+6"


def test_x3_oww261_a318_v050_power_charging_thermal_optimization(tmp_path: Path) -> None:
    """Verify v0.5.0 power consumption, charging speed, and wide fail-safe charging thermal relaxation."""
    import shutil
    import subprocess
    gxx = shutil.which("g++")
    gcc = shutil.which("gcc")
    assert gxx is not None and gcc is not None

    # 1. Host C++17 unit test: thermal20_bridge_service unit normalization, zone classification,
    #    broadly relaxed charging thresholds, and preserved hard shutdown safety ceilings.
    therm_src = (BRIDGES_DIR / "thermal_bridge" / "thermal20_bridge_service.cpp").read_text(encoding="utf-8")
    t_start = therm_src.index("// BEGIN GW_V050_HOST_TESTABLE_THERMAL")
    t_end = therm_src.index("// END GW_V050_HOST_TESTABLE_THERMAL") + len("// END GW_V050_HOST_TESTABLE_THERMAL")
    t_harness = tmp_path / "test_v050_thermal.cpp"
    t_harness.write_text(
        "#include <cassert>\n#include <climits>\n#include <cmath>\n#include <cstdint>\n#include <cstdio>\n#include <cstdlib>\n#include <cstring>\n#include <string>\n\n"
        "enum class TemperatureType : int32_t { UNKNOWN = -1, CPU = 0, GPU = 1, BATTERY = 2, SKIN = 3, USB_PORT = 4, POWER_AMPLIFIER = 5 };\n"
        "enum class ThrottlingSeverity : int32_t { NONE = 0, LIGHT = 1, MODERATE = 2, SEVERE = 3, CRITICAL = 4, EMERGENCY = 5, SHUTDOWN = 6 };\n\n"
        + therm_src[t_start:t_end]
        + "\n\nint main() {\n"
        "    // Unit normalization: non-battery thermal_zone ABI is always millideg-C (freezing 120 mC -> 0.12 C, never SHUTDOWN)\n"
        "    assert(std::fabs(normalizeThermalZoneTempC(TemperatureType::CPU, 42500) - 42.5f) < 0.01f);\n"
        "    assert(std::fabs(normalizeThermalZoneTempC(TemperatureType::CPU, -5000) - (-5.0f)) < 0.01f);\n"
        "    assert(std::fabs(normalizeThermalZoneTempC(TemperatureType::CPU, 120) - 0.12f) < 0.01f);\n"
        "    assert(std::fabs(normalizeThermalZoneTempC(TemperatureType::SKIN, 120) - 0.12f) < 0.01f);\n"
        "    assert(computeSeverity(TemperatureType::SKIN, normalizeThermalZoneTempC(TemperatureType::SKIN, 120)) == ThrottlingSeverity::NONE);\n"
        "    // BATTERY zone: millideg-C (>=1500) and deci-deg-C (<1500), including cold 6.6-12.0 C and hot 100.0 C\n"
        "    assert(std::fabs(normalizeThermalZoneTempC(TemperatureType::BATTERY, 42500) - 42.5f) < 0.01f);\n"
        "    assert(std::fabs(normalizeThermalZoneTempC(TemperatureType::BATTERY, 8000) - 8.0f) < 0.01f);\n"
        "    assert(std::fabs(normalizeThermalZoneTempC(TemperatureType::BATTERY, -5000) - (-5.0f)) < 0.01f);\n"
        "    assert(std::fabs(normalizeThermalZoneTempC(TemperatureType::BATTERY, 380) - 38.0f) < 0.01f);\n"
        "    assert(std::fabs(normalizeThermalZoneTempC(TemperatureType::BATTERY, 455) - 45.5f) < 0.01f);\n"
        "    assert(std::fabs(normalizeThermalZoneTempC(TemperatureType::BATTERY, 120) - 12.0f) < 0.01f);\n"
        "    assert(std::fabs(normalizeThermalZoneTempC(TemperatureType::BATTERY, 80) - 8.0f) < 0.01f);\n"
        "    assert(std::fabs(normalizeThermalZoneTempC(TemperatureType::BATTERY, 66) - 6.6f) < 0.01f);\n"
        "    assert(std::fabs(normalizeThermalZoneTempC(TemperatureType::BATTERY, -50) - (-5.0f)) < 0.01f);\n"
        "    assert(std::fabs(normalizeThermalZoneTempC(TemperatureType::BATTERY, 1000) - 100.0f) < 0.01f);\n"
        "    assert(computeSeverity(TemperatureType::BATTERY, normalizeThermalZoneTempC(TemperatureType::BATTERY, 80)) == ThrottlingSeverity::NONE);\n"
        "    assert(computeSeverity(TemperatureType::BATTERY, normalizeThermalZoneTempC(TemperatureType::BATTERY, 120)) == ThrottlingSeverity::NONE);\n"
        "    assert(computeSeverity(TemperatureType::BATTERY, normalizeThermalZoneTempC(TemperatureType::BATTERY, 1000)) == ThrottlingSeverity::SHUTDOWN);\n"
        "    // UB safety on LONG_MIN\n"
        "    assert(normalizeThermalZoneTempC(TemperatureType::BATTERY, LONG_MIN) < 0.0f);\n"
        "    // Classification including Exynos W1000 zones + token boundary safety\n"
        "    assert(classifyThermalZone(\"BIG\") == TemperatureType::CPU);\n"
        "    assert(classifyThermalZone(\"LITTLE\") == TemperatureType::CPU);\n"
        "    assert(classifyThermalZone(\"G3D\") == TemperatureType::GPU);\n"
        "    assert(classifyThermalZone(\"battery\") == TemperatureType::BATTERY);\n"
        "    assert(classifyThermalZone(\"blk_temp\") == TemperatureType::USB_PORT);\n"
        "    assert(classifyThermalZone(\"wpc_coil\") == TemperatureType::USB_PORT);\n"
        "    assert(classifyThermalZone(\"TZ_CP\") == TemperatureType::POWER_AMPLIFIER);\n"
        "    assert(classifyThermalZone(\"PA_THERM\") == TemperatureType::POWER_AMPLIFIER);\n"
        "    assert(classifyThermalZone(\"CAPACITOR\") == TemperatureType::SKIN);\n"
        "    // Relaxed LIGHT/MODERATE/SEVERE thermal thresholds with preserved CRITICAL/EMERGENCY/SHUTDOWN ceilings\n"
        "    assert(computeSeverity(TemperatureType::BATTERY, 48.0f) == ThrottlingSeverity::NONE);\n"
        "    assert(computeSeverity(TemperatureType::BATTERY, 48.5f) == ThrottlingSeverity::LIGHT);\n"
        "    assert(computeSeverity(TemperatureType::BATTERY, 52.0f) == ThrottlingSeverity::MODERATE);\n"
        "    assert(computeSeverity(TemperatureType::BATTERY, 55.0f) == ThrottlingSeverity::SEVERE);\n"
        "    assert(computeSeverity(TemperatureType::BATTERY, 58.0f) == ThrottlingSeverity::CRITICAL);\n"
        "    assert(computeSeverity(TemperatureType::BATTERY, 62.0f) == ThrottlingSeverity::EMERGENCY);\n"
        "    assert(computeSeverity(TemperatureType::BATTERY, 66.0f) == ThrottlingSeverity::SHUTDOWN);\n"
        "    assert(computeSeverity(TemperatureType::USB_PORT, 49.5f) == ThrottlingSeverity::NONE);\n"
        "    assert(computeSeverity(TemperatureType::USB_PORT, 50.0f) == ThrottlingSeverity::LIGHT);\n"
        "    assert(computeSeverity(TemperatureType::USB_PORT, 60.0f) == ThrottlingSeverity::CRITICAL);\n"
        "    assert(computeSeverity(TemperatureType::USB_PORT, 64.0f) == ThrottlingSeverity::EMERGENCY);\n"
        "    assert(computeSeverity(TemperatureType::USB_PORT, 68.0f) == ThrottlingSeverity::SHUTDOWN);\n"
        "    assert(computeSeverity(TemperatureType::SKIN, 48.5f) == ThrottlingSeverity::NONE);\n"
        "    assert(computeSeverity(TemperatureType::SKIN, 49.0f) == ThrottlingSeverity::LIGHT);\n"
        "    assert(computeSeverity(TemperatureType::SKIN, 59.0f) == ThrottlingSeverity::CRITICAL);\n"
        "    assert(computeSeverity(TemperatureType::SKIN, 63.0f) == ThrottlingSeverity::EMERGENCY);\n"
        "    assert(computeSeverity(TemperatureType::SKIN, 67.0f) == ThrottlingSeverity::SHUTDOWN);\n"
        "    assert(computeSeverity(TemperatureType::CPU, 77.5f) == ThrottlingSeverity::NONE);\n"
        "    assert(computeSeverity(TemperatureType::CPU, 88.5f) == ThrottlingSeverity::SEVERE);\n"
        "    assert(computeSeverity(TemperatureType::CPU, 92.0f) == ThrottlingSeverity::CRITICAL);\n"
        "    assert(computeSeverity(TemperatureType::CPU, 96.0f) == ThrottlingSeverity::EMERGENCY);\n"
        "    assert(computeSeverity(TemperatureType::CPU, 100.0f) == ThrottlingSeverity::SHUTDOWN);\n"
        "    std::printf(\"[PASS] v0.5.0 thermal unit/classification/thresholds OK\\n\");\n"
        "    return 0;\n"
        "}\n",
        encoding="utf-8",
    )
    t_exe = tmp_path / "test_v050_thermal"
    rt = subprocess.run([gxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", str(t_harness), "-o", str(t_exe)],
                        capture_output=True, text=True)
    assert rt.returncode == 0, f"v0.5.0 thermal test compile failed:\n{rt.stderr}"
    assert "[PASS] v0.5.0 thermal unit/classification/thresholds OK" in subprocess.run([str(t_exe)], capture_output=True, text=True, check=True).stdout

    # 2. Host C++17 unit test: health21_bridge_service ChargingThermalGovernor safety invariants,
    #    hysteresis, coil-trip persistence across sensor loss, voltage floor, UeventPlugTracker dedup.
    health_src = (BRIDGES_DIR / "health_bridge" / "health21_bridge_service.cpp").read_text(encoding="utf-8")
    h_start = health_src.index("// BEGIN GW_A319_HOST_TESTABLE_TELEMETRY")
    h_end = health_src.index("// END GW_A319_HOST_TESTABLE_TELEMETRY") + len("// END GW_A319_HOST_TESTABLE_TELEMETRY")
    h_harness = tmp_path / "test_v050_health_gov.cpp"
    h_harness.write_text(
        "#include <algorithm>\n#include <cassert>\n#include <cerrno>\n#include <climits>\n"
        "#include <cstdint>\n#include <cstdio>\n#include <cstdlib>\n#include <cstring>\n#include <string>\n\n"
        + health_src[h_start:h_end]
        + "\n\nint main() {\n"
        "    // Charging limits normalization\n"
        "    assert(normalizeChargingCurrentLimitUa(680, true) == 680000);\n"
        "    assert(normalizeChargingCurrentLimitUa(0, true) == 680000);\n"
        "    assert(normalizeChargingCurrentLimitUa(0, false) == 500000);\n"
        "    assert(normalizeChargingCurrentLimitUa(520000, true) == 520000);\n"
        "    assert(normalizeChargingVoltageLimitUv(4750) == 4750000);\n"
        "    assert(normalizeChargingVoltageLimitUv(0) == 5000000);\n"
        "    assert(normalizeChargingVoltageLimitUv(5000000) == 5000000);\n\n"
        "    // UeventPlugTracker: routine steady-state wpc ONLINE=1 ticks must NOT trigger plugChange!\n"
        "    UeventPlugTracker pt;\n"
        "    const char wpcOn[] = \"ACTION=change\\0SUBSYSTEM=power_supply\\0POWER_SUPPLY_NAME=wpc\\0POWER_SUPPLY_ONLINE=1\\0\";\n"
        "    const char wpcOff[] = \"ACTION=change\\0SUBSYSTEM=power_supply\\0POWER_SUPPLY_NAME=wpc\\0POWER_SUPPLY_ONLINE=0\\0\";\n"
        "    const char battTick[] = \"ACTION=change\\0SUBSYSTEM=power_supply\\0POWER_SUPPLY_NAME=battery\\0POWER_SUPPLY_CAPACITY=80\\0\";\n"
        "    assert(pt.observeUevent(wpcOn, sizeof(wpcOn) - 1u));    // first plug-in -> immediate\n"
        "    assert(!pt.observeUevent(wpcOn, sizeof(wpcOn) - 1u));   // repeated wpc tick -> coalesce/dedup!\n"
        "    assert(!pt.observeUevent(wpcOn, sizeof(wpcOn) - 1u));\n"
        "    assert(!pt.observeUevent(battTick, sizeof(battTick) - 1u));\n"
        "    assert(pt.observeUevent(wpcOff, sizeof(wpcOff) - 1u));  // unplug -> immediate\n"
        "    assert(!pt.observeUevent(wpcOff, sizeof(wpcOff) - 1u)); // repeated off -> dedup\n\n"
        "    // ChargingThermalGovernor: closed-loop [39.0 C, 48.0 C) relaxation + hard safety floors\n"
        "    ChargingThermalGovernor gov;\n"
        "    // Normal & cold charging: never engage, zero extra watchdog wakeups below 38.0 C\n"
        "    assert(!gov.evaluate({true, true, 375, true, 385, 4200}));\n"
        "    assert(gov.effectivePollTimeoutMs(60000) == 60000);\n"
        "    assert(!gov.evaluate({true, true, 100, true, 120, 4100})); // cold JEITA untouched\n"
        "    assert(!gov.evaluate({true, true, -50, true, -20, 4100})); // sub-zero JEITA untouched\n"
        "    // Enter relaxed Warm band [39.0 C, 48.0 C)\n"
        "    assert(gov.evaluate({true, true, 390, true, 430, 4300}));\n"
        "    assert(gov.effectivePollTimeoutMs(60000) == 10000); // 10s safety watchdog active\n"
        "    assert(gov.evaluate({true, true, 479, true, 484, 4430}));\n"
        "    // Lower hysteresis: stays active at 38.5 C, disengages below 38.0 C\n"
        "    assert(gov.evaluate({true, true, 385, true, 400, 4300}));\n"
        "    assert(!gov.evaluate({true, true, 379, true, 390, 4300}));\n"
        "    assert(gov.effectivePollTimeoutMs(60000) == 60000);\n"
        "    // Re-engage, then hit hard batt ceiling 48.0 C -> immediate disengage + 1.0 C cooldown (47.0 C)\n"
        "    assert(gov.evaluate({true, true, 430, true, 440, 4350}));\n"
        "    assert(!gov.evaluate({true, true, 480, true, 460, 4350}));\n"
        "    assert(gov.thermalTripped && gov.battTripped && !gov.blkTripped);\n"
        "    assert(!gov.evaluate({true, true, 475, true, 450, 4350})); // still cooling\n"
        "    assert(!gov.evaluate({true, true, 471, true, 450, 4350})); // still cooling\n"
        "    assert(gov.evaluate({true, true, 470, true, 450, 4350}));  // cooled <= 47.0 C -> re-engage\n"
        "    // Hard coil/blk_temp ceiling 48.5 C -> losing blk_temp MUST NOT clear blkTripped latch!\n"
        "    assert(!gov.evaluate({true, true, 430, true, 485, 4350}));\n"
        "    assert(gov.blkTripped && gov.thermalTripped);\n"
        "    assert(!gov.evaluate({true, true, 430, false, 0, 4350}));  // missing blk_temp keeps coil latch!\n"
        "    assert(gov.blkTripped && gov.thermalTripped);\n"
        "    assert(!gov.evaluate({true, true, 430, true, 476, 4350})); // still cooling > 47.5 C\n"
        "    assert(gov.evaluate({true, true, 430, true, 475, 4350}));  // valid blk_temp <= 47.5 C clears latch\n"
        "    assert(!gov.blkTripped && !gov.thermalTripped);\n"
        "    // Missing blk_temp (when not coil-tripped) tightens battery cap to 47.0 C with 46.0 C cooldown\n"
        "    assert(gov.evaluate({true, true, 469, false, 0, 4350}));\n"
        "    assert(!gov.evaluate({true, true, 470, false, 0, 4350}));\n"
        "    // Recovering blk_temp without cooling MUST NOT bypass the latched 46.0 C cooldown!\n"
        "    assert(!gov.evaluate({true, true, 470, true, 440, 4350}));\n"
        "    assert(!gov.evaluate({true, true, 465, true, 440, 4350}));\n"
        "    assert(!gov.evaluate({true, true, 461, true, 440, 4350}));\n"
        "    assert(gov.evaluate({true, true, 460, true, 440, 4350}));  // cooled <= 46.0 C -> re-engage\n"
        "    // Transient Not charging / Full / Unknown / failed status read MUST preserve latches;\n"
        "    // only confirmed Discharging clears thermal latches.\n"
        "    assert(isNonChargingLatchPreserved(true, \"Not charging\"));\n"
        "    assert(isNonChargingLatchPreserved(true, \"Full\"));\n"
        "    assert(isNonChargingLatchPreserved(true, \"Unknown\"));\n"
        "    assert(isNonChargingLatchPreserved(false, \"\"));\n"
        "    assert(!isNonChargingLatchPreserved(true, \"Discharging\"));\n"
        "    assert(!gov.evaluate({true, true, 430, true, 485, 4350}));\n"
        "    assert(gov.blkTripped && gov.thermalTripped);\n"
        "    assert(!gov.evaluate({false, false, 0, false, 0, 0, isNonChargingLatchPreserved(true, \"Not charging\")}));\n"
        "    assert(gov.blkTripped && gov.thermalTripped);\n"
        "    assert(!gov.evaluate({true, true, 430, false, 0, 4350}));   // resuming with BLK missing stays latched!\n"
        "    assert(!gov.evaluate({true, true, 430, true, 484, 4350}));  // still > 47.5 C cooldown!\n"
        "    assert(gov.evaluate({true, true, 430, true, 475, 4350}));   // cooled <= 47.5 C -> re-engage\n"
        "    // Simultaneous voltage OVP + overtemp MUST still latch battTripped!\n"
        "    assert(!gov.evaluate({true, true, 480, true, 440, 4490}));\n"
        "    assert(gov.battTripped && gov.thermalTripped);\n"
        "    assert(!gov.evaluate({true, true, 475, true, 440, 4350})); // voltage ok, still > 47.0 C\n"
        "    assert(gov.evaluate({true, true, 470, true, 440, 4350}));  // cooled <= 47.0 C -> re-engage\n"
        "    // Confirmed physical unplug resets all trips cleanly\n"
        "    assert(!gov.evaluate({false, true, 460, true, 470, 4350}));\n"
        "    assert(!gov.thermalTripped && !gov.battTripped && !gov.blkTripped && !gov.relaxActive);\n"
        "    // Fail-closed on OVP voltage >= 4480 mV, corrupt low voltage < 2500 mV, missing/corrupt temp\n"
        "    assert(!gov.evaluate({true, true, 430, true, 430, 4480}));\n"
        "    assert(!gov.evaluate({true, true, 430, true, 430, 0}));\n"
        "    assert(!gov.evaluate({true, true, 430, true, 430, 1}));\n"
        "    assert(!gov.evaluate({true, true, 430, true, 430, 2499}));\n"
        "    assert(gov.evaluate({true, true, 430, true, 430, 2500}));\n"
        "    assert(!gov.evaluate({true, false, 430, true, 430, 4200}));\n"
        "    assert(!gov.evaluate({true, true, 950, true, 430, 4200}));\n"
        "    assert(!gov.evaluate({true, true, 430, true, -300, 4200}));\n"
        "    std::printf(\"[PASS] v0.5.0 ChargingThermalGovernor + UeventPlugTracker OK\\n\");\n"
        "    return 0;\n"
        "}\n",
        encoding="utf-8",
    )
    h_exe = tmp_path / "test_v050_health_gov"
    rh = subprocess.run([gxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", str(h_harness), "-o", str(h_exe)],
                        capture_output=True, text=True)
    assert rh.returncode == 0, f"v0.5.0 health gov compile failed:\n{rh.stderr}"
    assert "[PASS] v0.5.0 ChargingThermalGovernor + UeventPlugTracker OK" in subprocess.run([str(h_exe)], capture_output=True, text=True, check=True).stdout

    # 3. Host C11 unit test: libbluetooth_shim.c display-off BLE adv downshift gating
    bt_src = (PORT_DIR / "shims" / "libbluetooth_shim.c").read_text(encoding="utf-8")
    b_start = bt_src.index("/* BEGIN GW_A319_HOST_TESTABLE_BLE_ADV_PROFILE */")
    b_end = bt_src.index("/* END GW_A319_HOST_TESTABLE_BLE_ADV_PROFILE */") + len("/* END GW_A319_HOST_TESTABLE_BLE_ADV_PROFILE */")
    b_harness = tmp_path / "test_v050_ble_downshift.c"
    b_harness.write_text(
        "#include <assert.h>\n#include <stddef.h>\n#include <stdint.h>\n#include <stdio.h>\n\n"
        + bt_src[b_start:b_end]
        + "\n\nint main(void) {\n"
        "    assert(gw_should_downshift_ble_adv_on_display_off(1, 3, 0, 1, 1, 0u) == 1);\n"
        "    assert(gw_should_downshift_ble_adv_on_display_off(0, 3, 0, 1, 1, 0u) == 0); // display ON\n"
        "    assert(gw_should_downshift_ble_adv_on_display_off(1, 3, 1, 1, 1, 0u) == 0); // already low-power\n"
        "    assert(gw_should_downshift_ble_adv_on_display_off(1, -1, 0, 1, 1, 0u) == 0); // no active adv\n"
        "    assert(gw_should_downshift_ble_adv_on_display_off(1, 3, 0, 1, 1, 1u) == 0); // peer connected\n"
        "    printf(\"[PASS] v0.5.0 BLE display-off adv downshift OK\\n\");\n"
        "    return 0;\n"
        "}\n",
        encoding="utf-8",
    )
    b_exe = tmp_path / "test_v050_ble_downshift"
    rb = subprocess.run([gcc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", str(b_harness), "-o", str(b_exe)],
                        capture_output=True, text=True)
    assert rb.returncode == 0, f"v0.5.0 BLE downshift compile failed:\n{rb.stderr}"
    assert "[PASS] v0.5.0 BLE display-off adv downshift OK" in subprocess.run([str(b_exe)], capture_output=True, text=True, check=True).stdout

    # 4. Host C++17 unit test: sensors21_bridge_service mAfeReleasePending isolates to 60s after 6 failures
    sens_src = (BRIDGES_DIR / "sensors_bridge" / "sensors21_bridge_service.cpp").read_text(encoding="utf-8")
    s_start = sens_src.index("// BEGIN GW_V046_HOST_TESTABLE_HW_RECONCILER")
    s_end = sens_src.index("// END GW_V046_HOST_TESTABLE_HW_RECONCILER") + len("// END GW_V046_HOST_TESTABLE_HW_RECONCILER")
    s_harness = tmp_path / "test_v050_afe_iso.cpp"
    s_harness.write_text(
        "#include <algorithm>\n#include <cassert>\n#include <cstdint>\n#include <cstdio>\n#include <functional>\n#include <mutex>\n\n"
        + sens_src[s_start:s_end]
        + "\n\nint main() {\n"
        "    constexpr int64_t kMs = 1000000LL;\n"
        "    HardwareStateReconciler rec;\n"
        "    rec.resetAllForReinit(); // sets mAfeReleasePending=true\n"
        "    int64_t t = 1000 * kMs;\n"
        "    const int64_t expected[] = {500 * kMs, 1000 * kMs, 2000 * kMs, 4000 * kMs, 8000 * kMs, 60000 * kMs, 60000 * kMs};\n"
        "    for (int i = 0; i < 7; ++i) {\n"
        "        assert(rec.reconcile(t, [] { return true; }, [](int32_t, bool) { return 0; },\n"
        "                             [](bool) { return false; }, nullptr, nullptr) == HardwareStateReconciler::kErrAfeComm);\n"
        "        int64_t w = rec.nextRetryWaitNs(t);\n"
        "        assert(w == expected[i]);\n"
        "        t += w;\n"
        "    }\n"
        "    // Recovery still clears mAfeReleasePending cleanly once DCC returns\n"
        "    assert(rec.reconcile(t, [] { return true; }, [](int32_t, bool) { return 0; },\n"
        "                         [](bool) { return true; }, nullptr, nullptr) == 0);\n"
        "    assert(!rec.hasPending());\n"
        "    std::printf(\"[PASS] v0.5.0 sensors AFE release 60s isolation OK\\n\");\n"
        "    return 0;\n"
        "}\n",
        encoding="utf-8",
    )
    s_exe = tmp_path / "test_v050_afe_iso"
    rs = subprocess.run([gxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", str(s_harness), "-o", str(s_exe)],
                        capture_output=True, text=True)
    assert rs.returncode == 0, f"v0.5.0 sensors AFE iso compile failed:\n{rs.stderr}"
    assert "[PASS] v0.5.0 sensors AFE release 60s isolation OK" in subprocess.run([str(s_exe)], capture_output=True, text=True, check=True).stdout

    # 5. Behavioral shell test: sync_vibrator_intensity boot_completed & write-failure gating
    diag_path = OVERLAY_DIR / "gw_oww251_diag.sh"
    assert subprocess.run(["sh", "-n", str(diag_path)], capture_output=True, text=True).returncode == 0
    diag_txt = diag_path.read_text(encoding="utf-8")
    vib_start = diag_txt.index("sync_vibrator_intensity() {")
    vib_end = diag_txt.index("\nmirror_crashes_to_cache()", vib_start)
    vib_fn = diag_txt[vib_start:vib_end].replace("/system/bin/cmd", "mock_cmd")
    vib_test_sh = tmp_path / "test_vib.sh"
    vib_flag = tmp_path / "vib_done"
    vib_log = tmp_path / "cmd_calls.log"
    vib_test_sh.write_text(
        f"#!/bin/sh\n"
        f"VIB_DONE_FLAG='{vib_flag}'\n"
        f"LAST_VIB_LEVEL=''\n"
        f"getprop() {{ echo \"${{MOCK_BOOT:-0}}\"; }}\n"
        f"mock_cmd() {{\n"
        f"  echo \"$*\" >> '{vib_log}'\n"
        f"  if [ \"$2\" = \"get\" ]; then\n"
        f"    [ \"${{MOCK_GET_FAIL:-0}}\" = \"1\" ] && return 1\n"
        f"    echo \"${{MOCK_VAL:-}}\"; return 0\n"
        f"  fi\n"
        f"  [ \"${{MOCK_PUT_FAIL:-0}}\" = \"1\" ] && return 1\n"
        f"  return 0\n"
        f"}}\n"
        f"{vib_fn}\n"
        f"# Case A: before boot_completed=1 -> must fail and NOT touch VIB_DONE_FLAG or set LAST_VIB_LEVEL\n"
        f"MOCK_BOOT=0; sync_vibrator_intensity && exit 10\n"
        f"[ ! -f \"$VIB_DONE_FLAG\" ] || exit 11\n"
        f"[ -z \"$LAST_VIB_LEVEL\" ] || exit 12\n"
        f"# Case B: boot_completed=1 but settings put fails -> must fail and NOT touch VIB_DONE_FLAG\n"
        f"MOCK_BOOT=1; MOCK_PUT_FAIL=1; sync_vibrator_intensity && exit 13\n"
        f"[ ! -f \"$VIB_DONE_FLAG\" ] || exit 14\n"
        f"[ -z \"$LAST_VIB_LEVEL\" ] || exit 15\n"
        f"# Case C: boot_completed=1 and settings put succeeds -> writes settings & sets flag/cache\n"
        f"MOCK_PUT_FAIL=0; MOCK_VAL=''; sync_vibrator_intensity || exit 16\n"
        f"[ -f \"$VIB_DONE_FLAG\" ] || exit 17\n"
        f"[ \"$LAST_VIB_LEVEL\" = \"_unset\" ] || exit 18\n"
        f"echo '[PASS] v0.5.0 sync_vibrator_intensity gating OK'\n",
        encoding="utf-8",
    )
    rvib = subprocess.run(["sh", str(vib_test_sh)], capture_output=True, text=True)
    assert rvib.returncode == 0, f"sync_vibrator_intensity behavioral test failed (rc={rvib.returncode}): {rvib.stderr}"
    assert "[PASS] v0.5.0 sync_vibrator_intensity gating OK" in rvib.stdout
    assert "put system haptic_feedback_enabled 1" in vib_log.read_text(encoding="utf-8")

    # 6. Static & safety invariants across RC, preadapt config, diag script, SELinux, and HAL bridges
    x3_dir = REPO_ROOT / "porting" / "oppo-watch-x3-cn"
    rc_x3 = (x3_dir / "overlay_files" / "gw_oww261_port_a318.rc").read_text(encoding="utf-8")
    for req in (
        "service common_dcs /system/bin/true",
        "service bsp_kevent /system/bin/true",
        "service iorapd /system/bin/true",
        "chown system system /sys/class/power_supply/battery/batt_swelling_control",
        "write /sys/class/power_supply/battery/batt_swelling_control 0",
    ):
        assert req in rc_x3, f"Missing {req} in gw_oww261_port_a318.rc"
    assert "write /sys/class/power_supply/battery/batt_swelling_control 1" not in rc_x3, (
        "RC must NEVER statically write batt_swelling_control 1; only closed-loop governor may toggle it"
    )
    assert not any(line.startswith("usb.config") for line in rc_x3.splitlines()), (
        "Corrupted tail line in gw_oww261_port_a318.rc"
    )

    cfg_x3 = json.loads((x3_dir / "preadapt_config_a318.json").read_text(encoding="utf-8"))
    for pfile in ("system/etc/prop.default", "system/build.prop"):
        assert cfg_x3["partitions"]["system"]["prop_patches"][pfile]["set_keys"]["ro.iorapd.enable"] == "false"
    sext_del = cfg_x3["partitions"]["system_ext"]["delete_paths"]
    assert "etc/init/common_dcs.rc" in sext_del and "etc/init/self_init_bsp_kevent.rc" in sext_del

    for marker in (
        "cmd settings put system enable_temp 0",
        "cmd settings put system mcu_monitor_enable 0",
        'thermal_ok=1',
        "OOBE_DONE_FLAG=",
        "VIB_DONE_FLAG=",
        "LAST_VIB_LEVEL=",
        "iw dev wlan0 set power_save on",
    ):
        assert marker in diag_txt, f"Missing {marker} in gw_oww251_diag.sh"

    nfc_src = (BRIDGES_DIR / "nfc_bridge" / "nfc12_bridge_service.cpp").read_text(encoding="utf-8")
    close_blk = nfc_src[nfc_src.index("NfcStatus closeCommon("):nfc_src.index("NfcStatus simpleVoidCall(")]
    assert "getExistingAidlNfc()" in close_blk and "getAidlNfc()" not in close_blk
    ex_blk = nfc_src[nfc_src.index("AIBinder* getExistingAidlNfc()"):nfc_src.index("AIBinder* getAidlNfc()")]
    assert "AServiceManager_checkService(kAidlNfcInstance)" in ex_blk
    assert "property_set(" not in ex_blk and "ensureNfcPvddReady(" not in ex_blk

    wifi_src = (BRIDGES_DIR / "wifi_bridge" / "wifi14_bridge_service.cpp").read_text(encoding="utf-8")
    ll_blk = wifi_src[
        wifi_src.index("Return<void> enableLinkLayerStatsCollection("):wifi_src.index("Return<void> getLinkLayerStats(")
    ]
    assert "STA_TX_ENABLE_LL_STATS" not in ll_blk and "okStatus()" in ll_blk

    comp_src = (BRIDGES_DIR / "composer_drm_bridge" / "composer_drm_bridge.cpp").read_text(encoding="utf-8")
    assert "mCachedMaxBacklight" in comp_src and "mLastWrittenDisplayState" in comp_src and "mFallbackLock" in comp_src
    assert "kDmaBufFailThreshold" in comp_src and "kCpuFallbackRetryFrames" in comp_src
    # Dirty-marker faults on confirmed OFF are exercised with actual production
    # code below. A cached return sequence is not a behavior contract.
    assert "ensureDisplayGuardLocked(false);" in comp_src

    dcc_src = (BRIDGES_DIR / "dcc_stub" / "dccservice_stub.cpp").read_text(encoding="utf-8")
    assert "syncBtShimDisplayState(true, true);" in dcc_src and "notifyBtShimDisplayState(displayOff)" in dcc_src
    pre_oobe_blk = dcc_src[dcc_src.index("DisplayOffWatcher preOobeDispWatch;"):dcc_src.index("OOBE watchdog: user_setup_complete=1")]
    assert pre_oobe_blk.index("preOobeDispWatch.ensureWatch();") < pre_oobe_blk.index("if (!isDisplayOffGuardActive()) continue;")
    assert "lastMonitorMs" in dcc_src
    assert "stStep.requested = wantStepCounter;" in dcc_src
    assert "'G', 'W', 'D', 'P'" in dcc_src and "(uint8_t)'G'" in bt_src and "(uint8_t)'P'" in bt_src
    assert "resetSwellingControlAsyncSafe();" in health_src
    assert "pipe2(gShutdownPipeFd" in health_src and "gShutdownSignal" in health_src
    assert "std::signal(SIGTERM, onTerminationSignal);" in health_src
    assert "watcher.hasWatch()" in sens_src and "pollTimeoutMs = watchLive ? -1 : 5000" in sens_src
    assert "mDisplayOffCached" in sens_src and "mDisplayStateDirty" in sens_src
    bezel_src = (BRIDGES_DIR / "bezel_daemon" / "gw_bezel_daemon.cpp").read_text(encoding="utf-8")
    assert "IN_Q_OVERFLOW" in bezel_src
    se_src = SELINUX_SCRIPT.read_text(encoding="utf-8")
    assert "(allow gw_oww251_bridge sysfs_thermal (file (read open getattr)))" in se_src
    assert "(allow gw_oww251_bridge sysfs_thermal (file (read write" not in se_src





def test_x3_v050_density_and_provider(tmp_path: Path) -> None:
    import subprocess

    x3 = PORT_DIR.parent / "oppo-watch-x3-cn"
    product = json.loads((x3 / "preadapt_config_a318.json").read_text())["partitions"]["product"]
    assert any(f["path"] == "app/webview/webview.apk" for f in product["add_files"])
    assert {"app/webview/oat", "app/webview/lib"} <= set(product["delete_paths"])
    diag = (PORT_DIR / "overlay_files/gw_oww251_diag.sh").read_text()
    fn = diag[diag.index("migrate_x3_density() {"):diag.index("configure_x3_tools() {")]
    script = fn.replace("/system/bin/cmd", "mock_cmd") + """
mock_cmd() {
    case "$1 $2" in
        "settings get") cat done 2>/dev/null || echo null ;;
        "settings put") echo "$5" > done ;;
        "window density")
            if [ -n "$3" ]; then
                [ "$fail" != 1 ] || return 1
                override="$3"
            else
                echo "Physical density: $physical"
                if [ -n "$override" ]; then echo "Override density: $override"; fi
            fi ;;
    esac
}
set -e
physical=340
fail=1
if migrate_x3_density; then exit 1; fi
test ! -e done
fail=0
migrate_x3_density
test "$override" = 320
override=340
migrate_x3_density
test "$override" = 340
rm done
override=300
migrate_x3_density
test "$override" = 300
rm done
physical=320
override=340
migrate_x3_density
test "$override" = 320
"""
    subprocess.run(["sh", "-c", script], cwd=tmp_path, check=True)


def test_v051_real_watch_power_and_charging_fixes(tmp_path: Path) -> None:
    """Verify v0.5.1 power & charging fixes derived from 2027-01-01 real SM-L705F telemetry:
    1. health21_bridge_service: screen-off discharging uevent filtering (UeventPlugTracker),
       discharging blk_temp/ADC short-circuit, and ChargingThermalGovernor 38.0 C pre-arm 10s poll.
    2. nfc_nci_jni_bridge: screen-off doEnableDiscovery / doStartStopPolling never re-enable active
       13.56 MHz polling while preserving passive Listen-only HCE card emulation.
    3. composer_drm_bridge: CpuPowerProfileController optional policy0 screen-off 1014 MHz cap,
       screen-on restore, restart-while-screen-off recovery, and rollback.
    4. dccservice_stub: pause CHUB Offbody/StepCounter/WristTilt while charging on puck + screen off.
    5. gw_oww251_diag.sh + gw_oww261_port_a318.rc: enable Light+Deep Doze (`cmd deviceidle enable all`),
       Wi-Fi idle/scan-throttle settings, remove dead schedutil writes, add vm idle tuning.
    """
    import os
    import shutil
    import subprocess

    gxx = os.environ.get("CXX") or shutil.which("g++") or shutil.which("clang++")
    assert gxx is not None, "g++ or clang++ (or CXX) is required for v0.5.1 host C++17 unit tests"

    # 1. health21_bridge_service: UeventPlugTracker battery dedup + ChargingThermalGovernor pre-arm
    health_src = (BRIDGES_DIR / "health_bridge" / "health21_bridge_service.cpp").read_text(encoding="utf-8")
    h_start = health_src.index("// BEGIN GW_A319_HOST_TESTABLE_TELEMETRY")
    h_end = health_src.index("// END GW_A319_HOST_TESTABLE_TELEMETRY") + len("// END GW_A319_HOST_TESTABLE_TELEMETRY")
    h_harness = tmp_path / "test_v051_health.cpp"
    h_harness.write_text(
        "#include <algorithm>\n#include <cassert>\n#include <cerrno>\n#include <climits>\n"
        "#include <cstdint>\n#include <cstdio>\n#include <cstdlib>\n#include <cstring>\n#include <string>\n\n"
        + health_src[h_start:h_end]
        + "\n\nint main() {\n"
        "    UeventPlugTracker tr;\n"
        "    const char b55[] = \"ACTION=change\\0SUBSYSTEM=power_supply\\0POWER_SUPPLY_NAME=battery\\0POWER_SUPPLY_STATUS=Discharging\\0POWER_SUPPLY_CAPACITY=55\\0POWER_SUPPLY_TEMP=300\\0POWER_SUPPLY_VOLTAGE_NOW=4000000\\0\";\n"
        "    const char b55Hot[] = \"ACTION=change\\0SUBSYSTEM=power_supply\\0POWER_SUPPLY_NAME=battery\\0POWER_SUPPLY_STATUS=Discharging\\0POWER_SUPPLY_CAPACITY=55\\0POWER_SUPPLY_TEMP=315\\0POWER_SUPPLY_VOLTAGE_NOW=4000000\\0\";\n"
        "    const char b55DropV[] = \"ACTION=change\\0SUBSYSTEM=power_supply\\0POWER_SUPPLY_NAME=battery\\0POWER_SUPPLY_STATUS=Discharging\\0POWER_SUPPLY_CAPACITY=55\\0POWER_SUPPLY_TEMP=315\\0POWER_SUPPLY_VOLTAGE_NOW=3850000\\0\";\n"
        "    const char b54[] = \"ACTION=change\\0SUBSYSTEM=power_supply\\0POWER_SUPPLY_NAME=battery\\0POWER_SUPPLY_STATUS=Discharging\\0POWER_SUPPLY_CAPACITY=54\\0POWER_SUPPLY_TEMP=315\\0POWER_SUPPLY_VOLTAGE_NOW=3850000\\0\";\n"
        "    const char bChg[] = \"ACTION=change\\0SUBSYSTEM=power_supply\\0POWER_SUPPLY_NAME=battery\\0POWER_SUPPLY_STATUS=Charging\\0POWER_SUPPLY_CAPACITY=54\\0\";\n"
        "    const char wpcIncomplete[] = \"ACTION=change\\0SUBSYSTEM=power_supply\\0POWER_SUPPLY_NAME=wpc\\0\";\n"
        "    auto r1 = tr.observeUeventDetailed(b55, sizeof(b55) - 1u);\n"
        "    assert(!r1.plugChanged && r1.isBatteryTick && r1.batteryStateChanged);\n"
        "    auto r2 = tr.observeUeventDetailed(b55, sizeof(b55) - 1u);\n"
        "    assert(!r2.plugChanged && r2.isBatteryTick && !r2.batteryStateChanged);\n"
        "    auto rTemp = tr.observeUeventDetailed(b55Hot, sizeof(b55Hot) - 1u);\n"
        "    assert(rTemp.isBatteryTick && rTemp.batteryStateChanged); // >=1.0 C temp jump preserved\n"
        "    auto rVolt = tr.observeUeventDetailed(b55DropV, sizeof(b55DropV) - 1u);\n"
        "    assert(rVolt.isBatteryTick && rVolt.batteryStateChanged); // >=100 mV drop preserved\n"
        "    auto r3 = tr.observeUeventDetailed(b54, sizeof(b54) - 1u);\n"
        "    assert(!r3.plugChanged && r3.isBatteryTick && r3.batteryStateChanged);\n"
        "    auto r4 = tr.observeUeventDetailed(b54, sizeof(b54) - 1u);\n"
        "    assert(!r4.plugChanged && r4.isBatteryTick && !r4.batteryStateChanged);\n"
        "    auto r5 = tr.observeUeventDetailed(bChg, sizeof(bChg) - 1u);\n"
        "    assert(!r5.plugChanged && r5.isBatteryTick && r5.batteryStateChanged);\n"
        "    auto rInc = tr.observeUeventDetailed(wpcIncomplete, sizeof(wpcIncomplete) - 1u);\n"
        "    assert(rInc.incompleteSupplyEvent);\n\n"
        "    // Wireless negotiated current upgrade (240 mA -> 680 mA) must notify callbacks immediately\n"
        "    HealthSnapshotSummary s240{}; s240.valid = true; s240.chargerWirelessOnline = true; s240.batteryLevel = 50; s240.maxChargingCurrent = 240000; s240.maxChargingVoltage = 5000000;\n"
        "    HealthSnapshotSummary s680 = s240; s680.maxChargingCurrent = 680000;\n"
        "    assert(healthTelemetryMateriallyChanged(s240, s680, 1000, true));\n\n"
        "    ChargingThermalGovernor gov;\n"
        "    assert(!gov.evaluate({true, true, 379, true, 400, 4200}));\n"
        "    assert(!gov.preArmWatchdog && gov.effectivePollTimeoutMs(60000) == 60000);\n"
        "    assert(!gov.evaluate({true, true, 380, true, 405, 4250}));\n"
        "    assert(gov.preArmWatchdog && gov.effectivePollTimeoutMs(60000) == 10000);\n"
        "    assert(!gov.evaluate({true, true, 389, true, 415, 4280}));\n"
        "    assert(gov.preArmWatchdog && gov.effectivePollTimeoutMs(60000) == 10000);\n"
        "    assert(gov.evaluate({true, true, 390, true, 420, 4300}));\n"
        "    assert(gov.relaxActive && !gov.preArmWatchdog && gov.effectivePollTimeoutMs(60000) == 10000);\n"
        "    assert(!gov.evaluate({true, true, 480, true, 450, 4350}));\n"
        "    assert(!gov.relaxActive && !gov.preArmWatchdog && gov.effectivePollTimeoutMs(60000) == 60000);\n"
        "    std::printf(\"[PASS] v0.5.1 health uevent dedup + pre-arm governor OK\\n\");\n"
        "    return 0;\n"
        "}\n",
        encoding="utf-8",
    )
    h_exe = tmp_path / "test_v051_health"
    rh = subprocess.run([gxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", str(h_harness), "-o", str(h_exe)],
                        capture_output=True, text=True)
    assert rh.returncode == 0, f"v0.5.1 health test compile failed:\n{rh.stderr}"
    assert "[PASS] v0.5.1 health uevent dedup + pre-arm governor OK" in subprocess.run([str(h_exe)], capture_output=True, text=True, check=True).stdout
    # Verify blk_temp short-circuit when not charging (on code lines, not comments)
    ts_blk = health_src[health_src.index("readChargingThermalSampleFromSysfs()"):health_src.index("drainPowerSupplyUevents(")]
    ts_code = "\n".join(l for l in ts_blk.splitlines() if not l.lstrip().startswith("//"))
    assert ts_code.index("if (!chargingStatus)") < ts_code.index("blk_temp")
    # Verify suspend-safe CLOCK_BOOTTIME_ALARM watchdog + thermal-first shutdown order
    assert "timerfd_create(CLOCK_BOOTTIME_ALARM" in health_src
    shut_blk = health_src[health_src.index("wpcAuth.requestStop();"):]
    assert shut_blk.index("wpcAuth.requestStop();") < shut_blk.index("resetSwellingControlAsyncSafe();") < shut_blk.index("wpcAuth.stop();")

    # 2. nfc_nci_jni_bridge: screen-off discovery policy never enables active polling
    nfc_src = (BRIDGES_DIR / "nfc_bridge" / "nfc_nci_jni_bridge.cpp").read_text(encoding="utf-8")
    n_start = nfc_src.index("// BEGIN GW_V051_HOST_TESTABLE_NFC_DISCOVERY_POLICY")
    n_end = nfc_src.index("// END GW_V051_HOST_TESTABLE_NFC_DISCOVERY_POLICY") + len("// END GW_V051_HOST_TESTABLE_NFC_DISCOVERY_POLICY")
    n_harness = tmp_path / "test_v051_nfc_policy.cpp"
    n_harness.write_text(
        "#include <cassert>\n#include <cstdint>\n#include <cstdio>\n\n"
        + nfc_src[n_start:n_end]
        + "\n\nint main() {\n"
        "    // Screen ON unlocked (8): normal polling + listening + RF discovery\n"
        "    auto pOn = planDiscoveryForScreenState(8, 0xEF, false, true, false);\n"
        "    assert(pOn.enablePolling && pOn.effectivePollMask == 0xEF && pOn.enableListening && pOn.startRfDiscovery);\n"
        "    assert(!pOn.pollingPausedForScreenOff && !pOn.rfDiscoveryPausedForScreenOff);\n"
        "    // Screen OFF unlocked (1) with HCE hostRouting: NEVER enable active polling; keep passive Listen RF\n"
        "    auto pOffHce = planDiscoveryForScreenState(1, 0xEF, false, true, false);\n"
        "    assert(!pOffHce.enablePolling && pOffHce.effectivePollMask == 0u);\n"
        "    assert(pOffHce.enableListening && pOffHce.startRfDiscovery);\n"
        "    assert(pOffHce.pollingPausedForScreenOff && !pOffHce.rfDiscoveryPausedForScreenOff);\n"
        "    // Screen OFF locked (2) without card emulation routing: stop RF discovery completely\n"
        "    auto pOffNoCe = planDiscoveryForScreenState(2, 0xEF, false, false, false);\n"
        "    assert(!pOffNoCe.enablePolling && !pOffNoCe.startRfDiscovery);\n"
        "    assert(pOffNoCe.pollingPausedForScreenOff && pOffNoCe.rfDiscoveryPausedForScreenOff);\n"
        "    // Screen OFF reader mode: stop RF discovery completely\n"
        "    auto pOffReader = planDiscoveryForScreenState(1, 0xEF, true, true, false);\n"
        "    assert(!pOffReader.enablePolling && !pOffReader.startRfDiscovery && pOffReader.rfDiscoveryPausedForScreenOff);\n"
        "    std::printf(\"[PASS] v0.5.1 NFC screen-off discovery policy OK\\n\");\n"
        "    return 0;\n"
        "}\n",
        encoding="utf-8",
    )
    n_exe = tmp_path / "test_v051_nfc_policy"
    rn = subprocess.run([gxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", str(n_harness), "-o", str(n_exe)],
                        capture_output=True, text=True)
    assert rn.returncode == 0, f"v0.5.1 NFC policy compile failed:\n{rn.stderr}"
    assert "[PASS] v0.5.1 NFC screen-off discovery policy OK" in subprocess.run([str(n_exe)], capture_output=True, text=True, check=True).stdout

    # 3. composer_drm_bridge: CpuPowerProfileController policy0 screen-off 1014 MHz cap + restore + rollback
    comp_src = (BRIDGES_DIR / "composer_drm_bridge" / "composer_drm_bridge.cpp").read_text(encoding="utf-8")
    cp_start = comp_src.index("// BEGIN GW_V045_HOST_TESTABLE_CPU_PROFILE")
    cp_end = comp_src.index("// END GW_V045_HOST_TESTABLE_CPU_PROFILE", cp_start) + len("// END GW_V045_HOST_TESTABLE_CPU_PROFILE")
    c_harness = tmp_path / "test_v051_policy0_cap.cpp"
    c_harness.write_text(
        "#include <algorithm>\n#include <cassert>\n#include <cerrno>\n#include <cstdio>\n"
        "#include <cstdlib>\n#include <fcntl.h>\n#include <fstream>\n#include <string>\n"
        "#include <sys/stat.h>\n#include <unistd.h>\n#include <vector>\n\n"
        + comp_src[cp_start:cp_end]
        + "\n\nstatic void wf(const std::string& p, const std::string& s) { std::ofstream o(p, std::ios::out | std::ios::trunc); o << s << \"\\n\"; }\n"
        "static std::string rf(const std::string& p) { std::string out; assert(CpuPowerProfileController::readToken(p, &out)); return out; }\n"
        "int main(int argc, char** argv) {\n"
        "    assert(argc == 2);\n"
        "    const std::string d = argv[1];\n"
        "    CpuProfilePaths p;\n"
        "    p.policy4ScalingMax = d + \"/p4_max\"; p.policy4CpuinfoMax = d + \"/p4_hwmax\"; p.policy4CpuinfoMin = d + \"/p4_hwmin\";\n"
        "    p.policy0ScalingMax = d + \"/p0_max\"; p.policy0CpuinfoMax = d + \"/p0_hwmax\"; p.policy0CpuinfoMin = d + \"/p0_hwmin\";\n"
        "    p.policy0RelatedCpus = d + \"/p0_rel\"; p.cpuPresent = d + \"/present\";\n"
        "    p.topAppCpus = d + \"/top\"; p.foregroundCpus = d + \"/fg\"; p.baselineCache = d + \"/cache\";\n"
        "    wf(p.policy4ScalingMax, \"1600000\"); wf(p.policy4CpuinfoMax, \"1600000\"); wf(p.policy4CpuinfoMin, \"507000\");\n"
        "    wf(p.policy0ScalingMax, \"1500000\"); wf(p.policy0CpuinfoMax, \"1500000\"); wf(p.policy0CpuinfoMin, \"208000\");\n"
        "    wf(p.policy0RelatedCpus, \"0 1 2 3\"); wf(p.cpuPresent, \"0-4\"); wf(p.topAppCpus, \"0-4\"); wf(p.foregroundCpus, \"0-4\");\n"
        "    CpuPowerProfileController ctrl(p);\n"
        "    assert(ctrl.apply(false).ok);\n"
        "    assert(rf(p.policy4ScalingMax) == \"507000\" && rf(p.policy0ScalingMax) == \"1014000\");\n"
        "    assert(rf(p.topAppCpus) == \"0-3\" && rf(p.foregroundCpus) == \"0-3\");\n"
        "    // Restart while screen OFF without baseline cache must NOT latch 1014000 as active max!\n"
        "    assert(unlink(p.baselineCache.c_str()) == 0);\n"
        "    CpuPowerProfileController ctrl2(p);\n"
        "    assert(ctrl2.apply(true).ok);\n"
        "    assert(rf(p.policy0ScalingMax) == \"1500000\" && rf(p.policy4ScalingMax) == \"1600000\");\n"
        "    // Fault injection via hook: OFF succeeds, then policy0 fails on ON -> policy4 & cpusets MUST still restore!\n"
        "    assert(ctrl2.apply(false).ok);\n"
        "    struct FailP0Ctx { std::string p0; bool fail = true; } fctx{p.policy0ScalingMax, true};\n"
        "    ctrl2.setWriteVerifyHookForTest([](const std::string& path, const std::string& val, std::string* rb, int* err, void* ctx) -> bool {\n"
        "        auto* c = static_cast<FailP0Ctx*>(ctx);\n"
        "        if (c->fail && path == c->p0) { if (err) *err = EIO; if (rb) *rb = \"1014000\"; return false; }\n"
        "        return CpuPowerProfileController::writeAndVerify(path, val, rb, err);\n"
        "    }, &fctx);\n"
        "    auto rOnFailP0 = ctrl2.apply(true);\n"
        "    assert(!rOnFailP0.ok && rOnFailP0.failedPath == p.policy0ScalingMax && !rOnFailP0.rolledBack);\n"
        "    assert(rf(p.policy4ScalingMax) == \"1600000\" && rf(p.topAppCpus) == \"0-4\" && rf(p.foregroundCpus) == \"0-4\");\n"
        "    // Next ON retry recovers policy0 cleanly\n"
        "    fctx.fail = false;\n"
        "    assert(ctrl2.apply(true).ok && rf(p.policy0ScalingMax) == \"1500000\");\n"
        "    // External lower policy0 limit (676000 < 1014000) must be preserved across OFF/ON!\n"
        "    wf(p.policy0ScalingMax, \"676000\");\n"
        "    assert(ctrl2.apply(false).ok && rf(p.policy0ScalingMax) == \"676000\");\n"
        "    assert(ctrl2.apply(true).ok && rf(p.policy0ScalingMax) == \"676000\");\n"
        "    // Rollback on policy0 write failure during OFF restores policy4/top-app/foreground!\n"
        "    wf(p.policy0ScalingMax, \"1500000\");\n"
        "    fctx.fail = true;\n"
        "    auto rFail = ctrl2.apply(false);\n"
        "    assert(!rFail.ok && rFail.failedPath == p.policy0ScalingMax && rFail.rolledBack && rFail.rollbackOk);\n"
        "    assert(rf(p.policy4ScalingMax) == \"1600000\" && rf(p.topAppCpus) == \"0-4\");\n"
        "    std::printf(\"[PASS] v0.5.1 CpuPowerProfileController policy0 cap & rollback OK\\n\");\n"
        "    return 0;\n"
        "}\n",
        encoding="utf-8",
    )
    c_exe = tmp_path / "test_v051_policy0_cap"
    c_dir = tmp_path / "p0_sim"
    c_dir.mkdir()
    rc = subprocess.run([gxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", str(c_harness), "-o", str(c_exe)], capture_output=True, text=True)
    assert rc.returncode == 0, f"v0.5.1 policy0 compile failed:\n{rc.stderr}"
    assert "[PASS] v0.5.1 CpuPowerProfileController policy0 cap & rollback OK" in subprocess.run([str(c_exe), str(c_dir)], capture_output=True, text=True, check=True).stdout

    # 4. dccservice_stub: WallJumpFilter suppresses spurious s2idle RTC sleeptime cancels (<60s)
    #    while preserving genuine wall-clock (>=60s) and timezone (tm_gmtoff) jumps.
    dcc_src = (BRIDGES_DIR / "dcc_stub" / "dccservice_stub.cpp").read_text(encoding="utf-8")
    wj_start = dcc_src.index("// BEGIN GW_V051_HOST_TESTABLE_WALL_JUMP_FILTER")
    wj_end = dcc_src.index("// END GW_V051_HOST_TESTABLE_WALL_JUMP_FILTER") + len("// END GW_V051_HOST_TESTABLE_WALL_JUMP_FILTER")
    wj_harness = tmp_path / "test_v051_wall_jump.cpp"
    wj_harness.write_text(
        "#include <cassert>\n#include <cstdint>\n#include <cstdio>\n#include <cstdlib>\n\n"
        + dcc_src[wj_start:wj_end]
        + "\n\nint main() {\n"
        "    // Spurious s2idle resume cancel (+2s wall, +1900ms boot -> 1s drift, same tz): ignore & disarm while screen-off\n"
        "    auto s1 = evaluateWallJumpEvent(10000, 5000000, 28800, 10002, 5001900, 28800, true);\n"
        "    assert(!s1.genuineJump && !s1.keepArmed);\n"
        "    // Small NTP slew (+12s drift) while screen-on: ignore, keep armed\n"
        "    auto s2 = evaluateWallJumpEvent(10000, 5000000, 28800, 10022, 5010000, 28800, false);\n"
        "    assert(!s2.genuineJump && s2.keepArmed);\n"
        "    // Genuine manual clock jump (+120s drift) while screen-on: trigger recalculation & keep armed\n"
        "    auto s3 = evaluateWallJumpEvent(10000, 5000000, 28800, 10125, 5005000, 28800, false);\n"
        "    assert(s3.genuineJump && s3.keepArmed);\n"
        "    // Timezone change (UTC+8 -> UTC+9) with zero wall drift: trigger recalculation\n"
        "    auto s4 = evaluateWallJumpEvent(10000, 5000000, 28800, 10005, 5005000, 32400, false);\n"
        "    assert(s4.genuineJump && s4.keepArmed);\n"
        "    std::printf(\"[PASS] v0.5.1 dcc WallJumpFilter OK\\n\");\n"
        "    return 0;\n"
        "}\n",
        encoding="utf-8",
    )
    wj_exe = tmp_path / "test_v051_wall_jump"
    rwj = subprocess.run([gxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", str(wj_harness), "-o", str(wj_exe)],
                         capture_output=True, text=True)
    assert rwj.returncode == 0, f"v0.5.1 wall jump compile failed:\n{rwj.stderr}"
    assert "[PASS] v0.5.1 dcc WallJumpFilter OK" in subprocess.run([str(wj_exe)], capture_output=True, text=True, check=True).stdout
    assert "pauseForChargingPuck" in dcc_src and "readActivelyChargingSysfs" in dcc_src
    assert "disarmWallJumpWatcher" in dcc_src

    # 5. Static invariants across logd.rc, preadapt_config_a318.json, build_dsu_bundle_a318.sh,
    #    gw_oww251_diag.sh, and gw_oww261_port_a318.rc
    logd_rc = (OVERLAY_DIR / "logd.rc").read_text(encoding="utf-8")
    logd_rc_active = "\n".join(l for l in logd_rc.splitlines() if not l.lstrip().startswith("#"))
    assert "file /proc/kmsg r" not in logd_rc_active, "logd.rc must drop /proc/kmsg to stop 992s LogKlog CPU storm"
    assert "file /dev/kmsg w" in logd_rc_active
    assert "group logd package_info readproc" in logd_rc_active and "group logd system" not in logd_rc_active
    assert "capabilities SYSLOG AUDIT_CONTROL" in logd_rc_active, "logd calls cap_set_proc(CAP_SYSLOG) at startup"
    x3_dir = REPO_ROOT / "porting" / "oppo-watch-x3-cn"
    cfg_x3 = json.loads((x3_dir / "preadapt_config_a318.json").read_text(encoding="utf-8"))
    add_paths = {f["path"]: f["source"] for f in cfg_x3["partitions"]["system"]["add_files"]}
    add_meta = {f["path"]: f for f in cfg_x3["partitions"]["system"]["add_files"]}
    assert add_paths.get("system/etc/init/logd.rc") == "@X2_SHARED_DIR@/overlay_files/logd.rc"
    assert add_meta["system/bin/hw/android.hardware.health@2.1-service.bridge"]["selinux"] == "u:object_r:gw_oww251_health_exec:s0"
    build_sh = (x3_dir / "build_dsu_bundle_a318.sh").read_text(encoding="utf-8")
    assert "overlay_files/logd.rc" in build_sh and "bpfloader.rc logd.rc" in build_sh

    diag_txt = (OVERLAY_DIR / "gw_oww251_diag.sh").read_text(encoding="utf-8")
    assert "cmd deviceidle enable all" in diag_txt
    assert "deviceidle_ok=1" in diag_txt
    assert "wifi_scan_throttle_enabled 1" in diag_txt
    assert "wifi_idle_ms 300000" in diag_txt
    assert "tune_scsc_wlan_power" in diag_txt
    assert "/sys/module/scsc_wlan/parameters/lls_disabled" in diag_txt
    assert "/sys/module/scsc_wlan/parameters/llslogs_disabled" in diag_txt
    rc_x3 = (x3_dir / "overlay_files" / "gw_oww261_port_a318.rc").read_text(encoding="utf-8")
    assert "schedutil/up_rate_limit_us" not in rc_x3
    assert "write /sys/devices/system/cpu/cpufreq/policy4/scaling_max_freq 1600000" in rc_x3
    assert "write /proc/sys/vm/dirty_expire_centisecs 3000" in rc_x3
    assert "write /proc/sys/vm/stat_interval 15" in rc_x3
    assert "chmod 0660 /dev/batt_misc" in rc_x3
    assert "chown root 2910 /dev/batt_misc" in rc_x3
    assert "group system 2910" in rc_x3
    assert "capabilities WAKE_ALARM" in rc_x3
    assert "seclabel u:r:gw_oww251_health:s0" in rc_x3
    assert "android.hardware.health@2.1-service.bridge\" --self-test" in build_sh

    # 6. Legitimate Samsung WPC ADT wireless charger authenticator invariants + host tests
    wpc_hdr = BRIDGES_DIR / "health_bridge" / "wpc_adt_auth.h"
    assert wpc_hdr.is_file(), "wpc_adt_auth.h must exist"
    wpc_txt = wpc_hdr.read_text(encoding="utf-8")
    assert "0xc00c4200UL" in wpc_txt
    assert "EC_GROUP_new_curve_GFp" in wpc_txt and "ECDSA_do_verify" in wpc_txt
    assert "kSamsungRootPubKey1" in wpc_txt and "kSamsungRootPubKey3" in wpc_txt
    assert "kAuthResultPassByte = 0x01" in wpc_txt and "kAuthResultFailByte = 0x02" in wpc_txt
    assert "WpcAdtAuthService" in health_src and "wpc_adt_auth.h" in health_src
    bridges_sh = (PORT_DIR / "build_bridges.sh").read_text(encoding="utf-8")
    h_link_idx = bridges_sh.index('link_exe "$OBJ/health21_bridge.o"')
    h_link_blk = bridges_sh[h_link_idx : h_link_idx + 260]
    assert "-lcrypto" in h_link_blk, "health21_bridge link command must link -lcrypto"
    selinux_py = (PORT_DIR / "selinux" / "generate_202504_bridge.py").read_text(encoding="utf-8")
    assert '(allow gw_oww251_health ccic_device (chr_file (ioctl read write open getattr)))' in selinux_py
    assert '(allowx gw_oww251_health ccic_device (ioctl chr_file (0x4200)))' in selinux_py
    assert '(allow gw_oww251_bridge ccic_device' not in selinux_py
    assert '"gw_oww251_health"' not in selinux_py[selinux_py.index("STAGE1_PERMISSIVE_DOMAINS"):selinux_py.index("STAGE2_PERMISSIVE_DOMAINS")]

    # Check if host compiler has OpenSSL headers/libcrypto to exercise real ECDSA-SHA1-secp160r1
    probe_ssl = tmp_path / "probe_ssl.cpp"
    probe_ssl.write_text("#include <openssl/ec.h>\n#include <openssl/ecdsa.h>\nint main(){return 0;}\n", encoding="utf-8")
    has_openssl = subprocess.run([gxx, str(probe_ssl), "-lcrypto", "-o", str(tmp_path / "probe_ssl")],
                                 capture_output=True, text=True).returncode == 0
    wpc_harness = tmp_path / "test_v051_wpc_adt_auth.cpp"
    wpc_harness.write_text(
        "#include <atomic>\n#include <cassert>\n#include <chrono>\n#include <cstdint>\n#include <cstdio>\n"
        "#include <cstring>\n#include <memory>\n#include <mutex>\n#include <thread>\n#include <vector>\n"
        f"#include \"{wpc_hdr.as_posix()}\"\n\n"
        "using namespace gw_wpc_auth;\n\n"
        "struct MockTransport final : public IWpcAdtTransport {\n"
        "    std::vector<std::vector<uint8_t>> sentCmds;\n"
        "    std::vector<std::vector<uint8_t>> responses;\n"
        "    size_t respIdx = 0;\n"
        "    bool openOk = true;\n"
        "    bool sessionValid = true;\n"
        "    bool reportOk = true;\n"
        "    int closeCount = 0;\n"
        "    int resultCalls = 0;\n"
        "    bool lastResult = false;\n"
        "    bool openSession() override { return openOk; }\n"
        "    void closeSession() override { ++closeCount; }\n"
        "    bool isSessionStillValid() const override { return sessionValid; }\n"
        "    int transceiveApdu(const uint8_t* cmd, size_t cmdLen, uint8_t* out, size_t cap) override {\n"
        "        sentCmds.emplace_back(cmd, cmd + cmdLen);\n"
        "        if (respIdx >= responses.size()) return -1;\n"
        "        const auto& r = responses[respIdx++];\n"
        "        if (r.empty() || r.size() > cap) return -1;\n"
        "        std::memcpy(out, r.data(), r.size());\n"
        "        return static_cast<int>(r.size());\n"
        "    }\n"
        "    bool reportVerificationResult(bool verified) override {\n"
        "        ++resultCalls;\n"
        "        lastResult = verified;\n"
        "        return reportOk;\n"
        "    }\n"
        "};\n\n"
        "#if !defined(GW_WPC_AUTH_NO_OPENSSL)\n"
        "static void bnToFixed21(const BIGNUM* bn, uint8_t out[21]) {\n"
        "    std::memset(out, 0, 21);\n"
        "    int n = BN_num_bytes(bn);\n"
        "    assert(n > 0 && n <= 21);\n"
        "    BN_bn2bin(bn, out + (21 - n));\n"
        "}\n"
        "static EC_KEY* makeKeyOnSecp160r1(const EC_GROUP* g, uint8_t pub41Out[41]) {\n"
        "    EC_KEY* k = EC_KEY_new();\n"
        "    assert(k && EC_KEY_set_group(k, g) == 1 && EC_KEY_generate_key(k) == 1);\n"
        "    size_t n = EC_POINT_point2oct(g, EC_KEY_get0_public_key(k), POINT_CONVERSION_UNCOMPRESSED, pub41Out, 41, nullptr);\n"
        "    assert(n == 41 && pub41Out[0] == 0x04);\n"
        "    return k;\n"
        "}\n"
        "static void signSha1(EC_KEY* k, const uint8_t* msg, size_t len, uint8_t r21[21], uint8_t s21[21]) {\n"
        "    uint8_t digest[20] = {};\n"
        "    assert(BoringSslWpcCrypto::computeSha1(msg, len, digest));\n"
        "    ECDSA_SIG* sig = ECDSA_do_sign(digest, 20, k);\n"
        "    assert(sig != nullptr);\n"
        "    const BIGNUM *br = nullptr, *bs = nullptr;\n"
        "    ECDSA_SIG_get0(sig, &br, &bs);\n"
        "    bnToFixed21(br, r21); bnToFixed21(bs, s21);\n"
        "    ECDSA_SIG_free(sig);\n"
        "}\n"
        "struct DeterministicCrypto final : public IWpcCryptoVerifier {\n"
        "    BoringSslWpcCrypto real;\n"
        "    uint8_t fixedRand[16] = {1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16};\n"
        "    std::function<void()> onChallengeVerify;\n"
        "    bool fillRandom(uint8_t* out, size_t len) const override {\n"
        "        assert(len == 16); std::memcpy(out, fixedRand, 16); return true;\n"
        "    }\n"
        "    bool verifyEcdsaSha1Secp160r1(const uint8_t pk[41], const uint8_t* m, size_t ml, const uint8_t r[21], const uint8_t s[21]) const override {\n"
        "        if (ml == 16 && onChallengeVerify) onChallengeVerify();\n"
        "        return real.verifyEcdsaSha1Secp160r1(pk, m, ml, r, s);\n"
        "    }\n"
        "    bool isValidPublicKeyPoint(const uint8_t pk[41]) const override { return real.isValidPublicKeyPoint(pk); }\n"
        "};\n"
        "#endif\n\n"
        "int main() {\n"
        "    assert(extractAuthMiscState(0x0200) == WpcAuthMiscState::Start);\n"
        "    assert(extractAuthMiscState(0x0400) == WpcAuthMiscState::Received);\n"
        "    assert(extractAuthMiscState(0x0600) == WpcAuthMiscState::Sent);\n"
        "    assert(extractAuthMiscState(0x0c00) == WpcAuthMiscState::Timeout);\n"
        "    assert(extractAuthMiscState(0x1000) == WpcAuthMiscState::Pass);\n"
        "    assert(extractAuthMiscState(0x1200) == WpcAuthMiscState::Retry);\n"
        "    assert(!isAuthTerminalAbortState(WpcAuthMiscState::None));\n"
        "    assert(isAuthTerminalAbortState(WpcAuthMiscState::Fail) && isAuthTerminalAbortState(WpcAuthMiscState::Timeout));\n"
        "#if !defined(GW_WPC_AUTH_NO_OPENSSL)\n"
        "    BoringSslWpcCrypto realCrypto;\n"
        "    assert(realCrypto.isValidPublicKeyPoint(kSamsungRootPubKey1));\n"
        "    assert(realCrypto.isValidPublicKeyPoint(kSamsungRootPubKey3));\n"
        "    auto grp = BoringSslWpcCrypto::createSecp160r1Group();\n"
        "    assert(grp != nullptr);\n"
        "    uint8_t rootPub41[41], chipPub41[41];\n"
        "    EC_KEY* rootKey = makeKeyOnSecp160r1(grp.get(), rootPub41);\n"
        "    EC_KEY* chipKey = makeKeyOnSecp160r1(grp.get(), chipPub41);\n"
        "    auto detCrypto = std::make_shared<DeterministicCrypto>();\n"
        "    std::vector<uint8_t> certResp(84, 0);\n"
        "    std::memcpy(certResp.data(), chipPub41 + 1, 40);\n"
        "    signSha1(rootKey, chipPub41 + 1, 40, certResp.data() + 40, certResp.data() + 61);\n"
        "    certResp[82] = 0x90; certResp[83] = 0x00;\n"
        "    std::vector<uint8_t> chalResp(44, 0);\n"
        "    signSha1(chipKey, detCrypto->fixedRand, 16, chalResp.data(), chalResp.data() + 21);\n"
        "    chalResp[42] = 0x90; chalResp[43] = 0x00;\n"
        "    { MockTransport t; t.responses = {certResp, chalResp};\n"
        "      auto rep = runWpcAdtAuthentication(t, *detCrypto, rootPub41);\n"
        "      assert(rep.outcome == WpcAuthOutcome::Verified && rep.resultDelivered && t.lastResult); }\n"
        "    { MockTransport t; t.responses = {certResp, chalResp}; t.sessionValid = false;\n"
        "      auto rep = runWpcAdtAuthentication(t, *detCrypto, rootPub41);\n"
        "      assert(rep.outcome == WpcAuthOutcome::Aborted && rep.resultDiscardedStale && t.resultCalls == 0); }\n"
        "    { MockTransport t; t.responses = {certResp, chalResp}; t.reportOk = false;\n"
        "      auto rep = runWpcAdtAuthentication(t, *detCrypto, rootPub41);\n"
        "      assert(rep.outcome == WpcAuthOutcome::Verified && !rep.resultDelivered && t.resultCalls == 1); }\n"
        "    { MockTransport t; auto badCert = certResp; badCert[50] ^= 0x80; t.responses = {badCert, chalResp};\n"
        "      auto rep = runWpcAdtAuthentication(t, *detCrypto, rootPub41);\n"
        "      assert(rep.outcome == WpcAuthOutcome::Rejected && rep.resultDelivered && !t.lastResult); }\n"
        "    { MockTransport t; t.responses = {certResp, chalResp};\n"
        "      auto rep = runWpcAdtAuthentication(t, *detCrypto, nullptr);\n"
        "      assert(rep.outcome == WpcAuthOutcome::Rejected && !t.lastResult); }\n"
        "    { MockTransport t; auto badChal = chalResp; badChal[25] ^= 0x01; t.responses = {certResp, badChal};\n"
        "      auto rep = runWpcAdtAuthentication(t, *detCrypto, rootPub41);\n"
        "      assert(rep.outcome == WpcAuthOutcome::Rejected && !t.lastResult); }\n"
        "    // Exercise real async WpcAdtAuthService worker with synchronized fake device (no detached threads)\n"
        "    struct FakeDevIo final : public IBattMiscDeviceIo {\n"
        "        std::mutex mu; std::condition_variable cv; std::vector<uint8_t> writtenResults;\n"
        "        std::vector<std::thread> ioWorkers;\n"
        "        std::vector<uint8_t> cert, chal; WpcAdtAuthService* svc = nullptr;\n"
        "        std::atomic<int>* misc = nullptr; std::atomic<bool>* attached = nullptr;\n"
        "        int step = 0;\n"
        "        ~FakeDevIo() override { joinWorkers(); }\n"
        "        void joinWorkers() { std::vector<std::thread> ws; { std::lock_guard<std::mutex> lk(mu); ws.swap(ioWorkers); } for (auto& t : ws) if (t.joinable()) t.join(); }\n"
        "        int openDev() override { return 42; }\n"
        "        void closeDev(int) override {}\n"
        "        int ioctlWrite(int, const uint8_t* d, size_t len) override {\n"
        "            if (len == 1) { std::lock_guard<std::mutex> lk(mu); writtenResults.push_back(d[0]); cv.notify_all(); return 1; }\n"
        "            step = (len == 5) ? 1 : 2;\n"
        "            std::lock_guard<std::mutex> lk(mu);\n"
        "            ioWorkers.emplace_back([this]() {\n"
        "                misc->store(0x000); svc->notifyMiscEvent(0x000, attached->load());\n"
        "                std::this_thread::sleep_for(std::chrono::milliseconds(5));\n"
        "                misc->store(0x600); svc->notifyMiscEvent(0x600, attached->load());\n"
        "                std::this_thread::sleep_for(std::chrono::milliseconds(5));\n"
        "                misc->store(0x400); svc->notifyMiscEvent(0x400, attached->load());\n"
        "            });\n"
        "            return static_cast<int>(len);\n"
        "        }\n"
        "        int ioctlRead(int, uint8_t* buf, size_t cap) override {\n"
        "            const auto& src = (step == 1) ? cert : chal;\n"
        "            assert(src.size() <= cap); std::memcpy(buf, src.data(), src.size());\n"
        "            return static_cast<int>(src.size());\n"
        "        }\n"
        "    };\n"
        "    auto io = std::make_shared<FakeDevIo>(); io->cert = certResp; io->chal = chalResp;\n"
        "    std::atomic<int> liveMisc{0x200}; std::atomic<bool> liveAttached{true};\n"
        "    io->misc = &liveMisc; io->attached = &liveAttached;\n"
        "    WpcAdtAuthService::Timings fastT{1, 1000, 20, 200, 20};\n"
        "    WpcAdtAuthService svc([&]() { return liveMisc.load(); }, [&]() { return liveAttached.load(); },\n"
        "                          nullptr, io, detCrypto, rootPub41, fastT);\n"
        "    io->svc = &svc; svc.start();\n"
        "    svc.notifyMiscEvent(0x200, true);\n"
        "    { std::unique_lock<std::mutex> lk(io->mu);\n"
        "      assert(io->cv.wait_for(lk, std::chrono::seconds(2), [&]() { return !io->writtenResults.empty(); }));\n"
        "      assert(io->writtenResults.size() == 1 && io->writtenResults[0] == 0x01); }\n"
        "    io->joinWorkers();\n"
        "    // Detach -> reattach -> detach DURING challenge verify MUST discard 0x01 (assert callback actually ran)!\n"
        "    std::atomic<bool> verifyHookRan{false};\n"
        "    liveAttached.store(false); svc.notifyMiscEvent(0, false);\n"
        "    detCrypto->onChallengeVerify = [&]() { verifyHookRan.store(true); liveAttached.store(false); svc.notifyMiscEvent(0, false); };\n"
        "    liveAttached.store(true); liveMisc.store(0x200); svc.notifyMiscEvent(0x200, true);\n"
        "    for (int i = 0; i < 200 && (!verifyHookRan.load() || svc.isRunningAuth()); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));\n"
        "    assert(verifyHookRan.load() && !svc.isRunningAuth());\n"
        "    { std::lock_guard<std::mutex> lk(io->mu); assert(io->writtenResults.size() == 1); }\n"
        "    detCrypto->onChallengeVerify = nullptr;\n"
        "    svc.requestStop(); svc.stop(); io->joinWorkers();\n"
        "    EC_KEY_free(rootKey); EC_KEY_free(chipKey);\n"
        "    std::printf(\"[PASS] v0.5.1 WPC ADT ECDSA-SHA1-secp160r1 + async worker OK\\n\");\n"
        "#else\n"
        "    std::printf(\"[PASS] v0.5.1 WPC ADT protocol framing OK (no host openssl)\\n\");\n"
        "#endif\n"
        "    return 0;\n"
        "}\n",
        encoding="utf-8",
    )
    wpc_exe = tmp_path / "test_v051_wpc_adt_auth"
    wpc_cmd = [gxx, "-std=c++17", "-Wall", "-Wextra", "-Werror", "-Wno-deprecated-declarations", "-pthread", str(wpc_harness), "-o", str(wpc_exe)]
    if has_openssl:
        wpc_cmd.append("-lcrypto")
    else:
        wpc_cmd.insert(1, "-DGW_WPC_AUTH_NO_OPENSSL")
    rwpc = subprocess.run(wpc_cmd, capture_output=True, text=True)
    assert rwpc.returncode == 0, f"v0.5.1 WPC ADT compile failed:\n{rwpc.stderr}"
    wpc_out = subprocess.run([str(wpc_exe)], capture_output=True, text=True, check=True).stdout
    assert "[PASS] v0.5.1 WPC ADT" in wpc_out


def test_v052_oaf_bb15_bridge_ble_reconnect_engmode_gnss(tmp_path):
    """Verify generic post-handoff 0000bb15<->HeyAccessory OAF bridge (exclusive session ownership,
    fragment reassembly, two-phase TX commit, versioned MCU pinning, capacity limits), BLE adv
    state reducer (screen-off disconnect -> wake upshift, in-flight reconcile, stale timeout guard),
    checked/non-truncating display_off guard, generated SELinux policy, and parsed airoha.anld-1-0."""
    import re, shutil, subprocess

    # 1. Structural & generated-artifact checks
    comp_src = (BRIDGES_DIR / "composer_drm_bridge" / "composer_drm_bridge.cpp").read_text(encoding="utf-8")
    assert "fchmod(gfd, 0644)" in comp_src and "(void)fchmod" not in comp_src
    assert "pwrite(gfd," in comp_src
    assert "O_TRUNC" not in comp_src[comp_src.index('open("/dev/.oww251_display_off"'):comp_src.index('open("/dev/.oww251_display_off"') + 240]
    assert "mLastWrittenDisplayState = -1;" in comp_src

    dcc_src = (BRIDGES_DIR / "dcc_stub" / "dccservice_stub.cpp").read_text(encoding="utf-8")
    assert "bool wasDisplayOff = isDisplayOffGuardActive();" in dcc_src
    assert "syncBtShimDisplayState(true, true);" in dcc_src
    assert "syncBtShimDisplayState(false, true);" in dcc_src
    assert "gLastKnownDisplayOff" in dcc_src
    assert "btDeliveredState = -1;" in dcc_src and "btPendingState == want" in dcc_src
    assert "if (forceTransition) {\n                            btRetryLeft = 4;" in dcc_src
    assert "btRetryLeft <= 0" not in dcc_src

    # Verify generated SELinux rules directly via generate_202504_bridge.py (real CIL output)
    import importlib.util
    sel_spec = importlib.util.spec_from_file_location("gen_sel", PORT_DIR / "selinux" / "generate_202504_bridge.py")
    gen_sel = importlib.util.module_from_spec(sel_spec)
    sel_spec.loader.exec_module(gen_sel)
    sel_in = tmp_path / "sel_in"
    vend_dir = sel_in / "vendor"
    odm_dir = sel_in / "odm"
    sel_out = tmp_path / "sel_out"
    vend_dir.mkdir(parents=True)
    odm_dir.mkdir(parents=True)
    plat_cil = sel_in / "plat_sepolicy.cil"
    plat_cil.write_text(
        "(classorder (file dir chr_file service_manager))\n"
        "(role object_r)\n(typeattribute dev_type)\n"
        "(type engineermode_app)\n(type dmabuf_system_heap_device)\n"
        "(type vendor_default_prop)\n(type default_android_service)\n"
        "(type linearmotor_service)\n(type bluetooth)\n(type device)\n"
        "(type system_app)\n(type platform_app)\n(type priv_app)\n",
        encoding="utf-8",
    )
    (vend_dir / "plat_pub_versioned.cil").write_text("", encoding="utf-8")
    (vend_dir / "vendor_sepolicy.cil").write_text("", encoding="utf-8")
    _, bridge_cil_path = gen_sel.generate_bridge(
        plat_cil, sel_in / "sext.cil", sel_in / "prod.cil",
        vend_dir, odm_dir, sel_out, permissive_bringup=False,
    )
    cil = bridge_cil_path.read_text(encoding="utf-8")
    assert "(allow engineermode_app dmabuf_system_heap_device (chr_file (ioctl read write open getattr map)))" in cil
    assert "(allow engineermode_app vendor_default_prop (file (read open getattr map)))" in cil
    assert "(allow engineermode_app default_android_service (service_manager (find)))" in cil
    assert "(allow engineermode_app linearmotor_service" not in cil
    assert "(allow engineermode_app gw_oww251_bridge" not in cil
    assert "(allow bluetooth device (file " not in cil
    assert "(roletype object_r gw_oww251_display_state)" in cil
    assert "(typeattributeset dev_type (gw_oww251_display_state))" in cil
    assert '(typetransition gw_oww251_bridge device file ".oww251_display_off" gw_oww251_display_state)' in cil
    assert "(allow bluetooth gw_oww251_display_state (file (read open getattr)))" in cil
    assert "(allow gw_oww251_health gw_oww251_display_state (file (read open getattr)))" in cil
    assert "(allow bluetooth gw_oww251_display_state (file (watch)))" not in cil

    # Parse actual service block in gw_oww261_port_a318.rc for airoha.anld-1-0
    rc_a318 = (PORT_DIR.parent / "oppo-watch-x3-cn" / "overlay_files" / "gw_oww261_port_a318.rc").read_text(encoding="utf-8")
    m_anld = re.search(r"(?ms)^service airoha\.anld-1-0 /vendor/bin/hw/anld\.sh\n((?:[ \t]+[^\n]+\n)+)", rc_a318)
    assert m_anld, "Missing airoha.anld-1-0 service block in gw_oww261_port_a318.rc"
    anld_body = m_anld.group(1)
    assert "user gps" in anld_body and "socket app_anld stream 660 gps system" in anld_body
    cap_lines = [ln.strip() for ln in anld_body.splitlines() if ln.strip().startswith("capabilities ")]
    assert cap_lines == ["capabilities BLOCK_SUSPEND WAKE_ALARM"], f"Unexpected capability lines: {cap_lines}"

    # 2. Host C11 tests of production OAF bridge & BLE advertising reducer
    gcc = shutil.which("clang") or shutil.which("gcc")
    if not gcc:
        pytest.skip("No host C compiler available")

    bt_src = (PORT_DIR / "shims" / "libbluetooth_shim.c").read_text(encoding="utf-8")
    # Structural checks for Round-2 & Round-3 runtime concurrency/lifecycle fixes in libbluetooth_shim.c
    worker_start = bt_src.index("static void* a319_bb15_adv_worker_thread(void* arg) {")
    worker_end = bt_src.index("static void schedule_a319_bb15_adv_start(const char* reason", worker_start)
    worker_fn = bt_src[worker_start:worker_end]
    assert "g_a319_submit_phase = ADV_SUBMIT_PENDING;" in worker_fn
    assert "!g_rfcomm_ancs_active" in worker_fn
    assert "usleep(50000)" not in worker_fn and "recover_missing_cb" not in worker_fn
    sched_fn = bt_src[worker_end:bt_src.index("static void reset_bb15_shadow_locked(void) {", worker_end)]
    assert "g_a319_submit_phase != ADV_SUBMIT_IDLE" in sched_fn and "preserve_lp" in sched_fn
    rfcomm_start = bt_src.index("g_rfcomm_ancs_active = 1;")
    rfcomm_act = bt_src[rfcomm_start:rfcomm_start + 800]
    assert "g_a319_adv_gen++;" in rfcomm_act and "g_a319_adv_in_flight = 0;" in rfcomm_act
    assert "g_a319_adv_id = -1;" in rfcomm_act and "out_unreg_adv_id" in rfcomm_act
    assert 'a319_bb15_adv_unregister_now(unreg_adv_iface, unreg_adv_id, "rfcomm_active")' in bt_src
    start_inv_start = bt_src.index("static void a319_adv_start_invoke(")
    start_inv = bt_src[start_inv_start:start_inv_start + 700]
    assert "(void)gw_read_display_off_flag();" in start_inv
    disp_flag_start = bt_src.index("static int gw_read_display_off_flag(void) {")
    disp_flag_fn = bt_src[disp_flag_start:disp_flag_start + 1200]
    assert "g_display_state_seq" in disp_flag_fn and "g_display_off_cached = val;" in disp_flag_fn
    assert "maybe_prepare_bb15_sc_reject_locked(" in bt_src and "br_watch_id, br_phone_id, br_prof" in bt_src
    assert "rx_replay.frames + replay_off" in bt_src

    br_start = bt_src.index("/* BEGIN GW_BB15_HOST_TESTABLE_POST_HANDOFF_BRIDGE */")
    br_end = bt_src.index("/* END GW_BB15_HOST_TESTABLE_POST_HANDOFF_BRIDGE */") + len("/* END GW_BB15_HOST_TESTABLE_POST_HANDOFF_BRIDGE */")
    adv_start = bt_src.index("/* BEGIN GW_A319_HOST_TESTABLE_BLE_ADV_PROFILE */")
    adv_end = bt_src.index("/* END GW_A319_HOST_TESTABLE_BLE_ADV_PROFILE */") + len("/* END GW_A319_HOST_TESTABLE_BLE_ADV_PROFILE */")

    harness = tmp_path / "test_v052_oaf_ble.c"
    harness.write_text(
        "#include <assert.h>\n#include <stddef.h>\n#include <stdint.h>\n#include <stdio.h>\n#include <string.h>\n\n"
        + bt_src[br_start:br_end]
        + "\n\n"
        + bt_src[adv_start:adv_end]
        + r"""

static size_t wrap_frame(uint8_t* out, const uint8_t* body, size_t blen) {
    out[0] = (uint8_t)((blen >> 8) & 0xffu);
    out[1] = (uint8_t)(blen & 0xffu);
    uint16_t hcrc = gw_bb15_br_crc16_arc(out, 2u);
    out[2] = (uint8_t)((hcrc >> 8) & 0xffu);
    out[3] = (uint8_t)(hcrc & 0xffu);
    memcpy(out + 4u, body, blen);
    uint16_t bcrc = gw_bb15_br_crc16_arc(body, blen);
    out[4u + blen] = (uint8_t)((bcrc >> 8) & 0xffu);
    out[5u + blen] = (uint8_t)(bcrc & 0xffu);
    return blen + 6u;
}

static size_t make_s1(uint8_t* out, uint8_t frag, uint8_t mtype,
                      uint16_t a, uint16_t b, const char* prof,
                      const uint8_t* extra, size_t elen) {
    uint8_t body[256];
    size_t pos = 0u;
    body[pos++] = 0x00u;
    body[pos++] = (uint8_t)(0x04u | (frag & 0x03u));
    body[pos++] = mtype;
    body[pos++] = (uint8_t)((a >> 8) & 0xffu);
    body[pos++] = (uint8_t)(a & 0xffu);
    body[pos++] = (uint8_t)((b >> 8) & 0xffu);
    body[pos++] = (uint8_t)(b & 0xffu);
    size_t pl = strlen(prof);
    memcpy(body + pos, prof, pl);
    pos += pl;
    body[pos++] = (uint8_t)';';
    if (extra && elen > 0u) {
        memcpy(body + pos, extra, elen);
        pos += elen;
    }
    return wrap_frame(out, body, pos);
}

static size_t make_s1_raw(uint8_t* out, uint8_t frag, const uint8_t* pl, size_t plen) {
    uint8_t body[256];
    body[0] = 0x00u;
    body[1] = (uint8_t)(0x04u | (frag & 0x03u));
    if (pl && plen > 0u) memcpy(body + 2u, pl, plen);
    return wrap_frame(out, body, 2u + plen);
}

static size_t make_data(uint8_t* out, uint16_t sess, uint8_t frag, int is_ctrl, const uint8_t* pl, size_t plen) {
    uint8_t body[256];
    body[0] = (uint8_t)(((sess >> 6) & 0x0Fu) | (is_ctrl ? 0x10u : 0x00u));
    body[1] = (uint8_t)(((sess & 0x3Fu) << 2) | (frag & 0x03u));
    if (pl && plen > 0u) memcpy(body + 2u, pl, plen);
    return wrap_frame(out, body, 2u + plen);
}

int main(void) {
    gw_bb15_bridge_state_t st;
    memset(&st, 0, sizeof(st));

    uint8_t f[256];
    char prof[GW_BB15_BRIDGE_PROFILE_CAP];
    uint16_t sid = 0u, wid_out = 0u, pid_out = 0u;
    uint8_t mtype = 0u;
    gw_bb15_rx_replay_t replay;
    gw_bb15_tx_plan_t plan;
    int64_t t = 1000LL;

    /* 1. Pinned MCU channels (including :version and 2-suffix aliases) stay SC_REJECT;
     *    unrelated sub-profiles like wear:health.game forward cleanly. */
    const char* pinned[] = {
        "wear:devicemanager", "wear:devicemanager2", "wear:devicemanager:1.0",
        "wear:health", "wear:health2", "wear:health:1.0", "wear:health2:1.0",
        "wear:sports", "wear:sports:1.0", "wear:oobe"
    };
    for (size_t i = 0; i < sizeof(pinned) / sizeof(pinned[0]); ++i) {
        size_t n = make_s1(f, 0u, 1u, 5097u, 12999u, pinned[i], NULL, 0u);
        assert(gw_bb15_bridge_on_rx(&st, 5, f, n, t, prof, &sid, &mtype, &wid_out, &pid_out, &replay) == GW_BB15_POST_SC_REJECT);
        assert(wid_out == 5097u && pid_out == 12999u && strcmp(prof, pinned[i]) == 0);
    }
    size_t ng = make_s1(f, 0u, 1u, 36729u, 9999u, "wear:health.game", NULL, 0u);
    assert(gw_bb15_bridge_on_rx(&st, 5, f, ng, t, prof, &sid, &mtype, &wid_out, &pid_out, &replay) == GW_BB15_POST_FORWARD_AA15);
    gw_bb15_bridge_reset(&st, 5);

    /* 2. Full lifecycle: SC req -> AppAuth req/rsp -> failed SC rsp (no phantom route) ->
     *    fragmented SC rsp (installs 3 sessions) -> data/ACK -> exclusive AA15 session reuse! */
    size_t n = make_s1(f, 0u, 1u, 48837u, 10395u, "wear:schoolmode", NULL, 0u);
    assert(gw_bb15_bridge_on_rx(&st, 5, f, n, t, prof, &sid, &mtype, &wid_out, &pid_out, &replay) == GW_BB15_POST_FORWARD_AA15);

    /* TX AppAuth req (mtype=5) routes to BB15 */
    n = make_s1(f, 0u, 5u, 10395u, 48837u, "wear:schoolmode", NULL, 0u);
    gw_bb15_bridge_prepare_tx(&st, 5, f, n, t, &plan);
    assert(plan.route_to_bb15 == 1 && plan.msg_type == 5u);
    gw_bb15_bridge_commit_tx(&st, &plan);

    /* Two-phase TX safety: if SC rsp send fails (no commit_tx), session 106 MUST NOT be installed */
    uint8_t sc_extra[] = {0x00u, 0x00u, 0x03u, 0x00u, 106u, 0x00u, 107u, 0x00u, 108u};
    n = make_s1(f, 0u, 2u, 10395u, 48837u, "wear:schoolmode", sc_extra, sizeof(sc_extra));
    gw_bb15_bridge_prepare_tx(&st, 5, f, n, t, &plan);
    assert(plan.route_to_bb15 == 1 && plan.mut_kind == GW_BB15_TX_MUT_INSTALL_SESSIONS);
    /* Simulate orig_fn failure -> do NOT call commit_tx */
    uint8_t chunk[8] = {1,2,3,4,5,6,7,8};
    n = make_data(f, 106u, 0u, 0, chunk, 4u);
    assert(gw_bb15_bridge_on_rx(&st, 5, f, n, t, prof, &sid, &mtype, &wid_out, &pid_out, &replay) == GW_BB15_POST_SWALLOW);

    /* Fragmented TX SC rsp (frag=1 + frag=3) reassembles and installs sessions 106, 107, 108 */
    n = make_s1(f, 1u, 2u, 10395u, 48837u, "wear:schoolmode", sc_extra, 3u);
    gw_bb15_bridge_prepare_tx(&st, 5, f, n, t, &plan);
    assert(plan.route_to_bb15 == 1);
    gw_bb15_bridge_commit_tx(&st, &plan);
    n = make_data(f, 1u, 3u, 0, sc_extra + 3u, sizeof(sc_extra) - 3u);
    gw_bb15_bridge_prepare_tx(&st, 5, f, n, t, &plan);
    assert(plan.route_to_bb15 == 1 && plan.mut_kind == GW_BB15_TX_MUT_INSTALL_SESSIONS && plan.sess_count == 3u);
    gw_bb15_bridge_commit_tx(&st, &plan);

    for (uint16_t s = 106u; s <= 108u; ++s) {
        n = make_data(f, s, 0u, 0, chunk, 4u);
        assert(gw_bb15_bridge_on_rx(&st, 5, f, n, t, prof, &sid, &mtype, &wid_out, &pid_out, &replay) == GW_BB15_POST_FORWARD_AA15);
        gw_bb15_bridge_prepare_tx(&st, 5, f, n, t, &plan);
        assert(plan.route_to_bb15 == 1);
    }

    /* Interleaved AA15 fragmented TX after BB15 frag=1 MUST NOT inherit BB15 route */
    n = make_s1(f, 1u, 5u, 10395u, 48837u, "wear:schoolmode", chunk, 4u);
    gw_bb15_bridge_prepare_tx(&st, 5, f, n, t, &plan);
    assert(plan.route_to_bb15 == 1);
    gw_bb15_bridge_commit_tx(&st, &plan);
    n = make_s1(f, 1u, 5u, 18928u, 62509u, "wear:calendar", chunk, 4u); /* native AA15 */
    gw_bb15_bridge_prepare_tx(&st, 5, f, n, t, &plan);
    assert(plan.route_to_bb15 == 0);
    gw_bb15_bridge_commit_tx(&st, &plan);
    n = make_data(f, 1u, 3u, 0, chunk, 4u); /* AA15 final frag */
    gw_bb15_bridge_prepare_tx(&st, 5, f, n, t, &plan);
    assert(plan.route_to_bb15 == 0);
    gw_bb15_bridge_commit_tx(&st, &plan);

    /* Exclusive session ownership: unrelated native AA15 TX SC rsp reuses session 106 -> revokes BB15 */
    uint8_t aa15_sc[] = {0x00u, 0x00u, 0x01u, 0x00u, 106u};
    n = make_s1(f, 0u, 2u, 18928u, 62509u, "wear:calendar", aa15_sc, sizeof(aa15_sc));
    gw_bb15_bridge_prepare_tx(&st, 5, f, n, t, &plan);
    assert(plan.route_to_bb15 == 0 && plan.mut_kind == GW_BB15_TX_MUT_REVOKE_AA15_SESSIONS);
    gw_bb15_bridge_commit_tx(&st, &plan);
    n = make_data(f, 106u, 0u, 0, chunk, 4u);
    gw_bb15_bridge_prepare_tx(&st, 5, f, n, t, &plan);
    assert(plan.route_to_bb15 == 0); /* 106 now exclusively AA15 */
    n = make_data(f, 107u, 0u, 0, chunk, 4u);
    gw_bb15_bridge_prepare_tx(&st, 5, f, n, t, &plan);
    assert(plan.route_to_bb15 == 1); /* 107 still BB15 */

    /* Fragmented native AA15 RX SC rsp (frag=1 + frag=3) revokes session 108 */
    uint8_t aa15_rx_sc[] = {0x00u, 0x00u, 0x01u, 0x00u, 108u};
    n = make_s1(f, 1u, 2u, 62509u, 18928u, "wear:calendar", aa15_rx_sc, 2u);
    gw_bb15_bridge_on_aa15_rx(&st, 5, f, n, t);
    n = make_data(f, 1u, 3u, 0, aa15_rx_sc + 2u, sizeof(aa15_rx_sc) - 2u);
    gw_bb15_bridge_on_aa15_rx(&st, 5, f, n, t);
    n = make_data(f, 108u, 0u, 0, chunk, 4u);
    gw_bb15_bridge_prepare_tx(&st, 5, f, n, t, &plan);
    assert(plan.route_to_bb15 == 0); /* 108 revoked by fragmented AA15 RX SC rsp */
    n = make_data(f, 107u, 0u, 0, chunk, 4u);
    gw_bb15_bridge_prepare_tx(&st, 5, f, n, t, &plan);
    assert(plan.route_to_bb15 == 1); /* 107 untouched */

    /* Round-3 P1-01: Concurrent native AA15 claim during unlocked orig_fn MUST NOT be overwritten by older BB15 commit */
    {
        gw_bb15_bridge_state_t st_race;
        memset(&st_race, 0, sizeof(st_race));
        n = make_s1(f, 0u, 1u, 48837u, 10395u, "wear:schoolmode", NULL, 0u);
        assert(gw_bb15_bridge_on_rx(&st_race, 5, f, n, t, prof, &sid, &mtype, &wid_out, &pid_out, &replay) == GW_BB15_POST_FORWARD_AA15);
        uint8_t bb_sc[] = {0x00u, 0x00u, 0x02u, 0x00u, 106u, 0x00u, 107u};
        n = make_s1(f, 0u, 2u, 10395u, 48837u, "wear:schoolmode", bb_sc, sizeof(bb_sc));
        gw_bb15_bridge_prepare_tx(&st_race, 5, f, n, t, &plan);
        assert(plan.route_to_bb15 == 1 && plan.mut_kind == GW_BB15_TX_MUT_INSTALL_SESSIONS);
        /* While orig_fn is unlocked, native AA15 claims session 106 */
        uint8_t cal_sc[] = {0x00u, 0x00u, 0x01u, 0x00u, 106u};
        n = make_s1(f, 0u, 2u, 62509u, 18928u, "wear:calendar", cal_sc, sizeof(cal_sc));
        gw_bb15_bridge_on_aa15_rx(&st_race, 5, f, n, t);
        /* Now older BB15 commit runs -> 106 MUST stay native AA15, only 107 installed on BB15 */
        gw_bb15_bridge_commit_tx(&st_race, &plan);
        n = make_data(f, 106u, 0u, 0, chunk, 4u);
        gw_bb15_bridge_prepare_tx(&st_race, 5, f, n, t, &plan);
        assert(plan.route_to_bb15 == 0);
        n = make_data(f, 107u, 0u, 0, chunk, 4u);
        gw_bb15_bridge_prepare_tx(&st_race, 5, f, n, t, &plan);
        assert(plan.route_to_bb15 == 1);
    }

    /* Round-3 P1-02: 20-session accepted SC rsp (>16!) installs and revokes ALL 20 sessions via 1024-bit bitmap */
    {
        gw_bb15_bridge_state_t st_big;
        memset(&st_big, 0, sizeof(st_big));
        n = make_s1(f, 0u, 1u, 48837u, 10395u, "wear:schoolmode", NULL, 0u);
        assert(gw_bb15_bridge_on_rx(&st_big, 5, f, n, t, prof, &sid, &mtype, &wid_out, &pid_out, &replay) == GW_BB15_POST_FORWARD_AA15);
        uint8_t sc20[3 + 40];
        sc20[0] = 0x00u; sc20[1] = 0x00u; sc20[2] = 20u;
        for (uint16_t k = 0; k < 20u; ++k) {
            uint16_t s = (uint16_t)(300u + k);
            sc20[3u + 2u * k] = (uint8_t)(s >> 8);
            sc20[4u + 2u * k] = (uint8_t)(s & 0xffu);
        }
        n = make_s1(f, 0u, 2u, 10395u, 48837u, "wear:schoolmode", sc20, sizeof(sc20));
        gw_bb15_bridge_prepare_tx(&st_big, 5, f, n, t, &plan);
        assert(plan.route_to_bb15 == 1 && plan.sess_count == 20u);
        gw_bb15_bridge_commit_tx(&st_big, &plan);
        /* Verify 19th and 20th sessions (318, 319) are routed */
        for (uint16_t s = 300u; s < 320u; ++s) {
            n = make_data(f, s, 0u, 0, chunk, 4u);
            gw_bb15_bridge_prepare_tx(&st_big, 5, f, n, t, &plan);
            assert(plan.route_to_bb15 == 1);
        }
        /* Native AA15 20-session SC rsp reuses session 319 in slot #20 -> revokes 319 accurately */
        uint8_t aa20[3 + 40];
        aa20[0] = 0x00u; aa20[1] = 0x00u; aa20[2] = 20u;
        for (uint16_t k = 0; k < 19u; ++k) {
            uint16_t s = (uint16_t)(400u + k);
            aa20[3u + 2u * k] = (uint8_t)(s >> 8);
            aa20[4u + 2u * k] = (uint8_t)(s & 0xffu);
        }
        aa20[3u + 38u] = (uint8_t)(319u >> 8);
        aa20[4u + 38u] = (uint8_t)(319u & 0xffu);
        n = make_s1(f, 0u, 2u, 62509u, 18928u, "wear:calendar", aa20, sizeof(aa20));
        gw_bb15_bridge_on_aa15_rx(&st_big, 5, f, n, t);
        n = make_data(f, 319u, 0u, 0, chunk, 4u);
        gw_bb15_bridge_prepare_tx(&st_big, 5, f, n, t, &plan);
        assert(plan.route_to_bb15 == 0);
        n = make_data(f, 318u, 0u, 0, chunk, 4u);
        gw_bb15_bridge_prepare_tx(&st_big, 5, f, n, t, &plan);
        assert(plan.route_to_bb15 == 1);
    }

    /* Round-3 P1-03 & P2-01: Tiny-MTU (23B ATT) RX holds pre-';' frames -> zero unnamed slots,
     * wear:health.game forwards with replay, pinned wear:devicemanager returns SC_REJECT with full metadata,
     * and retransmitted fragmented SC req never creates duplicate slots! */
    {
        /* (a) Pinned wear:devicemanager split at "wear:de" -> held on frag=1, SC_REJECT with metadata on frag=3 */
        uint8_t pin_p1[] = {1u, 0x13u, 0xe9u, 0x32u, 0xc7u, 'w','e','a','r',':','d','e'};
        const char* pin_p2 = "vicemanager;";
        n = make_s1_raw(f, 1u, pin_p1, sizeof(pin_p1));
        assert(gw_bb15_bridge_on_rx(&st, 5, f, n, t, prof, &sid, &mtype, &wid_out, &pid_out, &replay) == GW_BB15_POST_SWALLOW);
        assert(replay.count == 0u);
        n = make_s1_raw(f, 3u, (const uint8_t*)pin_p2, strlen(pin_p2));
        assert(gw_bb15_bridge_on_rx(&st, 5, f, n, t, prof, &sid, &mtype, &wid_out, &pid_out, &replay) == GW_BB15_POST_SC_REJECT);
        assert(wid_out == 0x13e9u && pid_out == 0x32c7u && strcmp(prof, "wear:devicemanager") == 0);

        /* (b) Non-pinned wear:health.game split at "wear:he" (prefix of pinned wear:health!) -> held then replayed! */
        uint8_t hg_p1[] = {1u, 0x8fu, 0x79u, 0x27u, 0x0fu, 'w','e','a','r',':','h','e'};
        const char* hg_p2 = "alth.game;";
        uint8_t f_hg1[64];
        size_t n_hg1 = make_s1_raw(f_hg1, 1u, hg_p1, sizeof(hg_p1));
        assert(gw_bb15_bridge_on_rx(&st, 5, f_hg1, n_hg1, t, prof, &sid, &mtype, &wid_out, &pid_out, &replay) == GW_BB15_POST_SWALLOW);
        n = make_s1_raw(f, 3u, (const uint8_t*)hg_p2, strlen(hg_p2));
        assert(gw_bb15_bridge_on_rx(&st, 5, f, n, t, prof, &sid, &mtype, &wid_out, &pid_out, &replay) == GW_BB15_POST_FORWARD_AA15);
        assert(replay.count == 1u && replay.lens[0] == n_hg1 && memcmp(replay.frames, f_hg1, n_hg1) == 0);
        assert(strcmp(prof, "wear:health.game") == 0);

        /* (c) Retransmitted tiny-MTU wear:soundRecorder SC req creates ONE slot (no duplicates -> TX prefix unambiguous) */
        uint8_t rec_p1[] = {1u, 0x6bu, 0xeau, 0x29u, 0x01u, 'w','e','a','r',':','s','o'};
        const char* rec_p2 = "undRecorder;";
        for (int attempt = 0; attempt < 2; ++attempt) {
            n = make_s1_raw(f, 1u, rec_p1, sizeof(rec_p1));
            assert(gw_bb15_bridge_on_rx(&st, 5, f, n, t, prof, &sid, &mtype, &wid_out, &pid_out, &replay) == GW_BB15_POST_SWALLOW);
            n = make_s1_raw(f, 3u, (const uint8_t*)rec_p2, strlen(rec_p2));
            assert(gw_bb15_bridge_on_rx(&st, 5, f, n, t, prof, &sid, &mtype, &wid_out, &pid_out, &replay) == GW_BB15_POST_FORWARD_AA15);
            assert(replay.count == 1u);
        }

        /* A notification prefix is staged locally; the complete name chooses the ATT route. */
        uint8_t tx_aa1[] = {5u, 0x29u, 0x01u, 0x6bu, 0xeau, 'w','e','a','r',':','s','o'};
        n = make_s1_raw(f, 1u, tx_aa1, sizeof(tx_aa1));
        gw_bb15_bridge_prepare_tx(&st, 5, f, n, t, &plan);
        assert(plan.hold_tx && !plan.route_to_bb15 && !plan.drop_tx);
        assert(gw_bb15_stage_prefix(&st, &plan, f, n));
        n = make_s1_raw(f, 3u, (const uint8_t*)rec_p2, strlen(rec_p2));
        gw_bb15_bridge_prepare_tx(&st, 5, f, n, t, &plan);
        assert(plan.replay_held && plan.route_to_bb15 && !plan.drop_tx);

        /* Tiny-MTU RX AppAuth rsp (mtype=6) split before ';' buffers and replays cleanly */
        uint8_t rx_aa1[] = {6u, 0x6bu, 0xeau, 0x29u, 0x01u, 'w','e','a','r',':','s','o'};
        n = make_s1_raw(f, 1u, rx_aa1, sizeof(rx_aa1));
        assert(gw_bb15_bridge_on_rx(&st, 5, f, n, t, prof, &sid, &mtype, &wid_out, &pid_out, &replay) == GW_BB15_POST_SWALLOW);
        n = make_s1_raw(f, 3u, (const uint8_t*)rec_p2, strlen(rec_p2));
        assert(gw_bb15_bridge_on_rx(&st, 5, f, n, t, prof, &sid, &mtype, &wid_out, &pid_out, &replay) == GW_BB15_POST_FORWARD_AA15);
        assert(replay.count == 1u);
    }

    /* Round-3 P1-04: Fragmented TX crossing initial 30s TTL boundary stays coherent */
    {
        gw_bb15_bridge_state_t st_ttl;
        memset(&st_ttl, 0, sizeof(st_ttl));
        n = make_s1(f, 0u, 1u, 0x6beau, 0x2901u, "wear:soundRecorder", NULL, 0u);
        assert(gw_bb15_bridge_on_rx(&st_ttl, 5, f, n, t, prof, &sid, &mtype, &wid_out, &pid_out, &replay) == GW_BB15_POST_FORWARD_AA15);
        /* Expired before frag=1 -> prepare_tx rejects cleanly */
        uint8_t exp_sc[] = {0x00u, 0x00u, 0x01u, 0x00u, 115u};
        n = make_s1(f, 0u, 2u, 0x2901u, 0x6beau, "wear:soundRecorder", exp_sc, sizeof(exp_sc));
        gw_bb15_bridge_prepare_tx(&st_ttl, 5, f, n, t + 31000LL, &plan);
        assert(plan.route_to_bb15 == 0);
        /* Valid frag=1 at t+29999 refreshes lifetime -> frag=3 at t+30001 succeeds & installs session 115! */
        n = make_s1(f, 1u, 2u, 0x2901u, 0x6beau, "wear:soundRecorder", exp_sc, 2u);
        gw_bb15_bridge_prepare_tx(&st_ttl, 5, f, n, t + 29999LL, &plan);
        assert(plan.route_to_bb15 == 1);
        gw_bb15_bridge_commit_tx(&st_ttl, &plan);
        n = make_data(f, 1u, 3u, 0, exp_sc + 2u, sizeof(exp_sc) - 2u);
        gw_bb15_bridge_prepare_tx(&st_ttl, 5, f, n, t + 30001LL, &plan);
        assert(plan.route_to_bb15 == 1 && plan.mut_kind == GW_BB15_TX_MUT_INSTALL_SESSIONS);
        gw_bb15_bridge_commit_tx(&st_ttl, &plan);
        n = make_data(f, 115u, 0u, 0, chunk, 4u);
        assert(gw_bb15_bridge_on_rx(&st_ttl, 5, f, n, t + 30002LL, prof, &sid, &mtype, &wid_out, &pid_out, &replay) == GW_BB15_POST_FORWARD_AA15);
    }

    /* Round-3 P1-05: Stale TX blocked on BOTH (a) reopened closing profile and (b) replaced slot across TX fragments */
    {
        gw_bb15_bridge_state_t st_gen;
        memset(&st_gen, 0, sizeof(st_gen));
        /* (a) Closing profile reopened while ST rsp is unlocked -> reopened profile survives stale ST commit! */
        n = make_s1(f, 0u, 1u, 48837u, 10395u, "wear:schoolmode", NULL, 0u);
        assert(gw_bb15_bridge_on_rx(&st_gen, 5, f, n, t, prof, &sid, &mtype, &wid_out, &pid_out, &replay) == GW_BB15_POST_FORWARD_AA15);
        n = make_s1(f, 0u, 3u, 48837u, 10395u, "wear:schoolmode", NULL, 0u);
        assert(gw_bb15_bridge_on_rx(&st_gen, 5, f, n, t, prof, &sid, &mtype, &wid_out, &pid_out, &replay) == GW_BB15_POST_FORWARD_AA15);
        uint8_t st_ok0[] = {0x00u};
        n = make_s1(f, 0u, 4u, 10395u, 48837u, "wear:schoolmode", st_ok0, sizeof(st_ok0));
        gw_bb15_bridge_prepare_tx(&st_gen, 5, f, n, t, &plan);
        assert(plan.route_to_bb15 == 1 && plan.mut_kind == GW_BB15_TX_MUT_CLEAR_PROFILE);
        uint32_t old_gen = plan.profile_slot_gen;
        /* New SC req reopens wear:schoolmode in same slot -> advances slot_gen */
        n = make_s1(f, 0u, 1u, 48837u, 10395u, "wear:schoolmode", NULL, 0u);
        assert(gw_bb15_bridge_on_rx(&st_gen, 5, f, n, t, prof, &sid, &mtype, &wid_out, &pid_out, &replay) == GW_BB15_POST_FORWARD_AA15);
        assert(st_gen.profiles[0].slot_gen != old_gen);
        /* Stale ST commit MUST NOT delete the reopened profile */
        gw_bb15_bridge_commit_tx(&st_gen, &plan);
        assert(st_gen.profiles[0].state == GW_BB15_PF_PENDING);

        /* (b) Fragmented TX bound to gen A -> slot retired & recreated as gen B -> frag=3 fails closed */
        uint8_t s111[] = {0x00u, 0x00u, 0x01u, 0x00u, 111u};
        n = make_s1(f, 1u, 2u, 10395u, 48837u, "wear:schoolmode", s111, 2u);
        gw_bb15_bridge_prepare_tx(&st_gen, 5, f, n, t, &plan);
        assert(plan.route_to_bb15 == 1);
        gw_bb15_bridge_commit_tx(&st_gen, &plan);
        /* Reopen bumps slot_gen to gen B before frag=3 arrives */
        n = make_s1(f, 0u, 1u, 48837u, 10395u, "wear:schoolmode", NULL, 0u);
        assert(gw_bb15_bridge_on_rx(&st_gen, 5, f, n, t, prof, &sid, &mtype, &wid_out, &pid_out, &replay) == GW_BB15_POST_FORWARD_AA15);
        n = make_data(f, 1u, 3u, 0, s111 + 2u, sizeof(s111) - 2u);
        gw_bb15_bridge_prepare_tx(&st_gen, 5, f, n, t, &plan);
        assert(plan.route_to_bb15 == 0 && plan.mut_kind == GW_BB15_TX_MUT_NONE);
    }

    /* Round-3 P1-06: Per-connection epoch isolates conn 5 from conn 6 reset AND blocks local CCCD-disable resurrection */
    {
        gw_bb15_bridge_state_t st_ep;
        memset(&st_ep, 0, sizeof(st_ep));
        n = make_s1(f, 0u, 1u, 48837u, 10395u, "wear:schoolmode", NULL, 0u);
        assert(gw_bb15_bridge_on_rx(&st_ep, 5, f, n, t, prof, &sid, &mtype, &wid_out, &pid_out, &replay) == GW_BB15_POST_FORWARD_AA15);
        uint8_t s120[] = {0x00u, 0x00u, 0x01u, 0x00u, 120u};
        n = make_s1(f, 0u, 2u, 10395u, 48837u, "wear:schoolmode", s120, sizeof(s120));
        gw_bb15_bridge_prepare_tx(&st_ep, 5, f, n, t, &plan);
        /* Unrelated connection 6 disconnects/resets -> MUST NOT cancel conn 5 commit */
        gw_bb15_bridge_reset(&st_ep, 6);
        gw_bb15_bridge_commit_tx(&st_ep, &plan);
        n = make_data(f, 120u, 0u, 0, chunk, 4u);
        assert(gw_bb15_bridge_on_rx(&st_ep, 5, f, n, t, prof, &sid, &mtype, &wid_out, &pid_out, &replay) == GW_BB15_POST_FORWARD_AA15);

        /* Local conn 5 CCCD disable (reset) while frag=1 is in flight -> commit MUST NOT recreate TX frag state */
        n = make_s1(f, 1u, 5u, 10395u, 48837u, "wear:schoolmode", chunk, 4u);
        gw_bb15_bridge_prepare_tx(&st_ep, 5, f, n, t, &plan);
        gw_bb15_bridge_reset(&st_ep, 5);
        gw_bb15_bridge_commit_tx(&st_ep, &plan);
        assert(gw_bb15_br_find_frag(st_ep.tx_frags, 5) == NULL);
    }

    /* Failed ST rsp preserves closing route for retry; closing expires after 15s */
    n = make_s1(f, 0u, 3u, 48837u, 10395u, "wear:schoolmode", NULL, 0u);
    assert(gw_bb15_bridge_on_rx(&st, 5, f, n, t, prof, &sid, &mtype, &wid_out, &pid_out, &replay) == GW_BB15_POST_FORWARD_AA15);
    uint8_t st_ok[] = {0x00u};
    n = make_s1(f, 0u, 4u, 10395u, 48837u, "wear:schoolmode", st_ok, sizeof(st_ok));
    gw_bb15_bridge_prepare_tx(&st, 5, f, n, t, &plan);
    assert(plan.route_to_bb15 == 1 && plan.mut_kind == GW_BB15_TX_MUT_CLEAR_PROFILE);
    /* Do NOT commit -> retry still routes to BB15 */
    gw_bb15_bridge_prepare_tx(&st, 5, f, n, t + 1000LL, &plan);
    assert(plan.route_to_bb15 == 1);
    /* After 15s closing TTL without ST rsp -> auto-reclaimed */
    n = make_data(f, 107u, 0u, 0, chunk, 4u);
    assert(gw_bb15_bridge_on_rx(&st, 5, f, n, t + 16000LL, prof, &sid, &mtype, &wid_out, &pid_out, &replay) == GW_BB15_POST_SWALLOW);

    /* Capacity overflow: 32 ESTABLISHED profiles -> 33rd returns SC_REJECT without evicting any */
    gw_bb15_bridge_reset(&st, -1);
    for (unsigned i = 0; i < GW_BB15_BRIDGE_MAX_PROFILES; ++i) {
        char pname[32];
        snprintf(pname, sizeof(pname), "wear:svc_%u", i);
        uint16_t wid = (uint16_t)(1000u + i);
        uint16_t pid = (uint16_t)(2000u + i);
        n = make_s1(f, 0u, 1u, wid, pid, pname, NULL, 0u);
        assert(gw_bb15_bridge_on_rx(&st, 5, f, n, t, prof, &sid, &mtype, &wid_out, &pid_out, &replay) == GW_BB15_POST_FORWARD_AA15);
        uint16_t sess = (uint16_t)(200u + i);
        uint8_t ext[] = {0x00u, 0x00u, 0x01u, (uint8_t)(sess >> 8), (uint8_t)(sess & 0xffu)};
        n = make_s1(f, 0u, 2u, pid, wid, pname, ext, sizeof(ext));
        gw_bb15_bridge_prepare_tx(&st, 5, f, n, t, &plan);
        assert(plan.route_to_bb15 == 1);
        gw_bb15_bridge_commit_tx(&st, &plan);
    }
    n = make_s1(f, 0u, 1u, 9999u, 8888u, "wear:svc_overflow", NULL, 0u);
    assert(gw_bb15_bridge_on_rx(&st, 5, f, n, t, prof, &sid, &mtype, &wid_out, &pid_out, &replay) == GW_BB15_POST_SC_REJECT);
    n = make_data(f, 200u, 0u, 0, chunk, 4u);
    gw_bb15_bridge_prepare_tx(&st, 5, f, n, t, &plan);
    assert(plan.route_to_bb15 == 1); /* First established service intact */

    /* 3. Production BLE advertising reducer regression matrix (Astra P1 #8, #9, #10 + P2 #12) */
    gw_a319_adv_reducer_t adv;
    memset(&adv, 0, sizeof(adv));
    adv.adv_id = -1;
    adv.gen = 10u;

    /* P1 #8: Disconnect while display OFF -> worker starts LOW_POWER (want_low_power==0!) ->
     *        start_cb commits active_low_power=1 -> GWDP 0 MUST upshift to FAST_60S! */
    adv.display_off_known = 1;
    adv.display_off_cached = 1;
    adv.want_low_power = 0;
    adv.in_flight = 1;
    adv.in_flight_gen = 10u;
    adv.in_flight_since_ms = 1000LL;
    gw_bb15_adv_profile_t lp = gw_choose_bb15_adv_profile(1, 0);
    assert(lp.is_low_power == 1 && lp.min_interval == 1364u && lp.max_interval == 1364u && lp.tx_power == 0);
    int prev_id = -1;
    assert(gw_a319_adv_reduce_start_cb(&adv, 10u, 2u, 0u, lp.is_low_power, 0u, 1, 1, 0, 0u, &prev_id) == GW_BLE_ADV_START_OK);
    assert(adv.adv_id == 2 && adv.active_low_power == 1 && adv.active_gen == 10u);
    int unreg_id = -1;
    assert(gw_a319_adv_reduce_display_change(&adv, 0, 2000LL, 1, 1, 1, 0, 0u, &unreg_id) == GW_BLE_ADV_DISPLAY_UPSHIFT);
    assert(unreg_id == 2 && adv.adv_id == -1 && adv.active_low_power == 0);

    /* P1 #9: Wake arrives while LOW_POWER start is in-flight -> start_cb reconciles to FAST_60S! */
    adv.gen = 20u;
    adv.in_flight = 1;
    adv.in_flight_gen = 20u;
    adv.in_flight_since_ms = 5000LL;
    adv.display_off_known = 1;
    adv.display_off_cached = 1;
    assert(gw_a319_adv_reduce_display_change(&adv, 0, 5300LL, 1, 1, 1, 0, 0u, &unreg_id) == GW_BLE_ADV_DISPLAY_NOOP);
    assert(gw_a319_adv_reduce_start_cb(&adv, 20u, 3u, 0u, 1, 0u, 1, 1, 0, 0u, &prev_id) == GW_BLE_ADV_START_RECONCILE_UPSHIFT);
    assert(adv.adv_id == -1);

    /* P1 #9 opposite race: OFF arrives while FAST_60S start is in-flight -> reconciles to LOW_POWER! */
    adv.gen = 25u;
    adv.in_flight = 1;
    adv.in_flight_gen = 25u;
    adv.in_flight_since_ms = 6000LL;
    assert(gw_a319_adv_reduce_display_change(&adv, 1, 6200LL, 1, 1, 1, 0, 0u, &unreg_id) == GW_BLE_ADV_DISPLAY_NOOP);
    assert(gw_a319_adv_reduce_start_cb(&adv, 25u, 4u, 0u, 0, 0u, 1, 1, 0, 0u, &prev_id) == GW_BLE_ADV_START_RECONCILE_DOWNSHIFT);
    assert(adv.adv_id == -1 && adv.want_low_power == 1);

    /* P1 #10: Delayed timeout from gen=40 with reused adv_id=2 MUST NOT clear gen=42 advertiser! */
    adv.gen = 42u;
    adv.adv_id = 2;
    adv.active_gen = 42u;
    adv.active_low_power = 0;
    int can_recheck = 0, entered_lp = 0;
    assert(gw_a319_adv_reduce_timeout_cb(&adv, 40u, 2u, 0x3cu, 1, 1, 1, 0, 0u, &can_recheck, &entered_lp) == 0);
    assert(adv.adv_id == 2 && adv.active_gen == 42u && can_recheck == 0);
    /* Matching gen=42 timeout DOES clear & transition to low-power */
    assert(gw_a319_adv_reduce_timeout_cb(&adv, 42u, 2u, 0x3cu, 1, 1, 1, 0, 0u, &can_recheck, &entered_lp) == 1);
    assert(adv.adv_id == -1 && can_recheck == 1 && entered_lp == 1 && adv.want_low_power == 1);

    /* At 15s and much later the controller may still own its set, so never resubmit. */
    adv.in_flight = 1;
    adv.in_flight_gen = 50u;
    adv.in_flight_since_ms = 10000LL;
    assert(gw_a319_adv_reduce_display_change(&adv, 0, 25000LL, 1, 1, 1, 0, 0u, &unreg_id) == GW_BLE_ADV_DISPLAY_NOOP);
    assert(gw_a319_adv_reduce_display_change(&adv, 0, 120000LL, 1, 1, 1, 0, 0u, &unreg_id) == GW_BLE_ADV_DISPLAY_NOOP);
    assert(adv.in_flight && adv.in_flight_gen == 50u);
    assert(gw_a319_adv_reduce_display_change(&adv, 0, 26000LL, 1, 1, 1, 1, 0u, &unreg_id) == GW_BLE_ADV_DISPLAY_NOOP);
    assert(gw_a319_adv_reduce_display_change(&adv, 0, 26000LL, 1, 1, 1, 0, 1u, &unreg_id) == GW_BLE_ADV_DISPLAY_NOOP);

    printf("[PASS] v0.5.2 post-handoff bb15 OAF bridge + BLE display reconnect OK\n");
    return 0;
}
""",
        encoding="utf-8",
    )
    exe = tmp_path / "test_v052_oaf_ble"
    cflags = [gcc, "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function"]
    if "clang" in Path(gcc).name.lower():
        cflags.append("-Wsometimes-uninitialized")
    rc = subprocess.run(cflags + [str(harness), "-o", str(exe)],
                        capture_output=True, text=True)
    assert rc.returncode == 0, f"v0.5.2 host C11 test compile failed:\n{rc.stderr}"
    run_out = subprocess.run([str(exe)], capture_output=True, text=True, check=True).stdout
    assert "[PASS] v0.5.2 post-handoff bb15 OAF bridge + BLE display reconnect OK" in run_out


def test_r2_real_gatt_submission_and_controller_lifecycle(tmp_path: Path) -> None:
    """Run production shim entry points; only Android properties, logging, allocator and backend are fakes."""
    import shutil
    import subprocess
    gcc = shutil.which("gcc")
    assert gcc
    (tmp_path / "android").mkdir()
    (tmp_path / "sys").mkdir()
    (tmp_path / "android/log.h").write_text(
        "#define ANDROID_LOG_INFO 4\n#define ANDROID_LOG_ERROR 6\n"
        "static inline int __android_log_print(int p,const char*t,const char*f,...){return 0;}\n")
    (tmp_path / "sys/system_properties.h").write_text(
        "#define PROP_VALUE_MAX 92\nstatic inline int __system_property_get(const char*k,char*v){*v=0;return 0;}\n")
    drv = tmp_path / "gw_r2.c"
    shim = PORT_DIR / "shims/libbluetooth_shim.c"
    drv.write_text(r'''
#define _GNU_SOURCE
/* The one pointer-sized Android callback object is intentionally not emulated.
 * Keep the remaining record layout guards even on this LP64 host. */
#define _Static_assert(c,m) _Static_assert((c) || (sizeof(void*)!=4 && __builtin_strcmp(m,"gw_adv_bind_state_t size must be 32")==0),m)
#include "libbluetooth_shim.c"
#include <assert.h>
void* _Znwj(size_t n) { return malloc(n); }
void _ZdlPv(void* p) { free(p); }
enum { NATIVE=54, BRIDGE=90, CID=17, IFACE=4 };
static const char *prof="wear:soundRecorder";
static int calls, credits, inside, localcredits, mode, failno, confirms[160], handles[160];
static size_t lengths[160]; static uint8_t wires[160][128];
static uint8_t reenter[100]; static size_t reenter_n;
static void trace_reset(void) {
    calls=credits=localcredits=inside=mode=failno=0; reenter_n=0;
}
static int appsend(const uint8_t *frame, size_t n, int confirm) {
    gw_byte_vec_t vec={(uint8_t*)frame,(uint8_t*)frame+n,(uint8_t*)frame+n};
    return shim_gatts_send_indication(IFACE,NATIVE,CID,confirm,&vec);
}
static void app_credit(int c,int status) {
    assert(c==CID && status==0); ++credits;
    if (!inside) {
        ++localcredits;
        assert(!pthread_mutex_trylock(&g_shim_lock)); pthread_mutex_unlock(&g_shim_lock);
        assert(!pthread_mutex_trylock(&g_gatts_ind_call_lock)); pthread_mutex_unlock(&g_gatts_ind_call_lock);
        if(reenter_n){size_t n=reenter_n;reenter_n=0; assert(appsend(reenter,n,0)==0);}
    }
}
static size_t sc(uint8_t*out,int type,const char* name,int status,const uint16_t* ids,unsigned count) {
    uint8_t pl[110]={0};pl[0]=type;write_be16(pl+1,10);write_be16(pl+3,20);
    size_t z=5; memcpy(pl+z,name,strlen(name));z+=strlen(name);pl[z++]=';';
    if(type==2){pl[z++]=status;write_be16(pl+z,count);z+=2;
        for(unsigned i=0;i<count;i++){write_be16(pl+z,ids[i]);z+=2;}}
    return build_oaf_ble_fragment_frame(out,128,1,0,pl,z);
}
static gw_bb15_post_rx_action_t open_bb(const char *name) {
    uint8_t raw[128]; size_t n=sc(raw,1,name,0,NULL,0);
    return gw_bb15_bridge_on_rx(&g_bb15_bridge,CID,raw,n,gw_monotonic_ms_now(),NULL,NULL,NULL,NULL,NULL,NULL);
}
static int has(int sid) {return gw_bb15_br_has_session(&g_bb15_bridge,CID,sid,gw_monotonic_ms_now());}
static pthread_t delayed_tid;
static void* delayed_fail(void* ignored) {
    shim_gatts_indication_sent_cb(CID,12);
    return NULL;
}
static int fake_send(int server,int handle,int conn,int confirm,void*v) {
    gw_byte_vec_t* bytes=v; int i=calls++;
    assert(conn==CID && server==IFACE && i<160);
    lengths[i]=(size_t)(bytes->end-bytes->begin);assert(lengths[i]<=128);
    memcpy(wires[i],bytes->begin,lengths[i]); handles[i]=handle; confirms[i]=confirm;
    if(mode==1 && i+1==failno) return 1; /* refused; no completion */
    if(mode==8 && i+1>=failno) return 1; /* sustained refusal */
    ++inside;
    if(mode==2 || mode==3 || mode==4 || mode==9) {
        pthread_mutex_lock(&g_shim_lock);
        if(mode==2){
            uint8_t raw[128];uint16_t id=106;
            size_t n=sc(raw,2,"native:other",0,&id,1);
            gw_bb15_bridge_on_aa15_rx(&g_bb15_bridge,CID,raw,n,gw_monotonic_ms_now());
        } else if(mode==3) assert(open_bb(prof)==GW_BB15_POST_SC_REJECT);
        else if(mode==4) gw_bb15_bridge_reset(&g_bb15_bridge,CID);
        else {
            uint8_t raw[128];size_t n=sc(raw,1,prof,0,NULL,0);
            gw_bb15_bridge_on_aa15_rx(&g_bb15_bridge,CID,raw,n,gw_monotonic_ms_now());
        }
        pthread_mutex_unlock(&g_shim_lock);
    }
    if (mode==10 && i+1==failno) assert(!pthread_create(&delayed_tid,NULL,delayed_fail,NULL));
    else if (mode!=7 || i+1!=failno)
        shim_gatts_indication_sent_cb(conn,mode==6 && i+1==failno ? 12:0);
    --inside;
    return 0;
}
static void boot(void) {
    trace_reset(); gw_bb15_bridge_reset(&g_bb15_bridge,-1); gatts_ind_q_clear_locked();
    g_aa15_server_if=IFACE; g_aa15_handles[1]=NATIVE;g_bb15_handles[1]=BRIDGE;
    g_bb15_shadow_ready=1; conn_set_handed_off_locked(CID,1);
    g_orig_gatts_send_indication=fake_send;g_orig_gatts_cb_valid=1;
    assert((uintptr_t)app_credit<=UINT32_MAX);
    g_orig_gatts_cb[BT_GATTS_CB_SLOT_INDICATION_SENT]=(uint32_t)(uintptr_t)app_credit;
    assert(open_bb(prof)==GW_BB15_POST_FORWARD_AA15);
}
static size_t piece(uint8_t*out,int frag,const void*pl,size_t n) {
    return build_oaf_ble_fragment_frame(out,128,1,frag,pl,n);
}
static int retire_calls, starts;
static void dummy_start(void) { ++starts; }
static void dummy_retire(void*o,uint8_t id) {++retire_calls;}
int main(void) {
    uint8_t first[128],mid[128],last[128],whole[128];
    uint8_t p[]={5,0,10,0,20,'w','e','a','r',':','s','o'};
    size_t a=piece(first,1,p,sizeof(p)), b=piece(mid,2,"u",1), c=piece(last,3,"ndRecorder;",11);
    for(int native=0; native<=1; ++native){
        boot();c=piece(last,3,native?"thern;":"ndRecorder;",native?6:11);
        /* Synchronously consume the local queue credit and request the next part. */
        memcpy(reenter,mid,b);reenter_n=b;
        assert(appsend(first,a,0)==0 && !calls && credits==2 && localcredits==2);
        assert(appsend(last,c,0)==0 && calls==3 && credits==3);
        for(int i=0;i<3;i++) assert(handles[i]==(native?NATIVE:BRIDGE) && !confirms[i]);
        assert(lengths[0]==a && !memcmp(wires[0],first,a));
        assert(lengths[1]==b && !memcmp(wires[1],mid,b));
        assert(lengths[2]==c && !memcmp(wires[2],last,c) && !g_gatts_ind_q_count);
    }
    /* A type-only watch-initiated request is already known native, even with ATT confirmation. */
    boot(); uint8_t typ=1;
    a=piece(first,1,&typ,1); const uint8_t tf[]={0,10,0,20,'n',';'};
    c=piece(last,3,tf,sizeof(tf));
    assert(appsend(first,a,1)==0 && appsend(last,c,1)==0 && calls==2 && !localcredits);
    assert(handles[0]==NATIVE && handles[1]==NATIVE && confirms[0] && confirms[1]);
    boot();a=piece(first,1,p,sizeof(p));c=piece(last,3,"undRecorder;",12);
    /* An ambiguous confirmed operation cannot be completed before the peer ACKs.
     * Fail synchronously rather than inventing confirmation or guessing a handle. */
    assert(appsend(first,a,1)!=0 && !calls && !credits);
    assert(appsend(last,c,1)!=0 && !calls);
    /* Same prefix, changed on-connection generation: no native leak or cross-generation replay. */
    boot();assert(!appsend(first,a,0));assert(open_bb(prof)==GW_BB15_POST_FORWARD_AA15);
    assert(appsend(last,c,0)!=0 && !calls);
    boot();assert(!appsend(first,a,0));
    gw_bb15_bridge_reset(&g_bb15_bridge,CID+1);
    assert(!appsend(last,c,0) && calls==2 && handles[0]==BRIDGE && handles[1]==BRIDGE);
    boot();assert(!appsend(first,a,0));mode=4;
    assert(appsend(last,c,0)!=0 && calls==1 && credits==1);
    boot();assert(!appsend(first,a,0)); mode=6;failno=1;
    assert(appsend(last,c,0)!=0 && calls==1 && credits==1);
    /* Worst legal 63-byte profile, each byte in its own notification. */
    boot();char name[64];memset(name,'x',63);name[63]=0;
    assert(open_bb(name)==GW_BB15_POST_FORWARD_AA15);
    uint8_t prefix[68]={5,0,10,0,20};memcpy(prefix+5,name,63);
    for(size_t i=0;i<68;i++){size_t n=piece(first,i?2:1,prefix+i,1);assert(!appsend(first,n,0));}
    c=piece(last,3,";",1);assert(!appsend(last,c,0) && calls==69 && localcredits==68 && credits==69);
    for(int i=0;i<calls;i++) assert(handles[i]==BRIDGE && lengths[i]==9);
    /* Real shim submission brackets: native last-old-SID claim, in-flight reopen, reset. */
    boot();uint16_t one[]={106},two[]={106,107},other[]={111};
    size_t n=sc(whole,2,prof,0,one,1);assert(!appsend(whole,n,0) && has(106));
    mode=2;n=sc(whole,2,prof,0,two,2);
    assert(!appsend(whole,n,0) && !has(106) && has(107));
    mode=3;n=sc(whole,2,prof,0,other,1);
    assert(!appsend(whole,n,0) && has(111));
    /* Native request for the name owns subsequent controls; an already delivered
     * unrelated BB SID stays routable until there is a real native ownership claim. */
    mode=9;assert(!appsend(whole,n,0) && has(111));
    mode=0;trace_reset();assert(!appsend(whole,n,0) && handles[0]==NATIVE && !has(111));
    boot();mode=4;n=sc(whole,2,prof,0,other,1);assert(!appsend(whole,n,0) && !has(111));
    /* Refusal never installs. Expired/failed transfers leave no physical credit or session. */
    boot();mode=8;failno=1;assert(appsend(whole,n,0)!=0 && !has(111) && !g_gatts_ind_q_count);
    /* Generate a reject longer than two mandatory-MTU packets, exercise real callback tags. */
    char longname[46];memset(longname,'z',45);longname[45]=0;
    const size_t reject_n=sc(whole,2,longname,1,NULL,0);
    uint8_t canonical[128];size_t canonical_n=0;
    for(int scenario=0;scenario<5;scenario++){
        boot(); uint32_t epoch=gw_bb15_br_ensure_conn_epoch(&g_bb15_bridge,CID);
        const int modes[]={0,1,8,6,4};mode=modes[scenario];failno=2;
        int rc=send_bb15_synthetic_frame_now(CID,epoch,whole,reject_n,"test-reject",epoch);
        assert(!credits);
        if(scenario<2) {
            assert(!rc);
            uint8_t concat[128];size_t written=0;
            for(int i=0;i<calls;i++){
                assert(handles[i]==BRIDGE && lengths[i]<=20);
                if (scenario==1 && i==1) continue; /* prior refusal, not accepted */
                memcpy(concat+written,wires[i]+6,lengths[i]-8u); written+=lengths[i]-8u;
            }
            assert(written==reject_n-8 && !memcmp(concat,whole+6,written));
            if(!scenario){memcpy(canonical,concat,written);canonical_n=written;}
            else {assert(canonical_n==written && !memcmp(concat,canonical,written));
                  assert(lengths[1]==lengths[2] && !memcmp(wires[1],wires[2],lengths[1]));}
        } else assert(rc && calls==(scenario==2?4:scenario==3?2:1));
        assert(!g_gatts_ind_q_count);
    }
    boot(); mode=10; failno=2; uint32_t async_epoch=gw_bb15_br_ensure_conn_epoch(&g_bb15_bridge,CID);
    assert(send_bb15_synthetic_frame_now(CID,async_epoch,whole,reject_n,"async-failure",async_epoch)!=0);
    pthread_join(delayed_tid,NULL); assert(calls==2 && !credits && !g_gatts_ind_q_count);
    /* No callback is not a refusal: timing out MUST NOT resend that chunk. */
    boot(); mode=7;failno=2;uint32_t epoch=gw_bb15_br_ensure_conn_epoch(&g_bb15_bridge,CID);
    assert(send_bb15_synthetic_frame_now(CID,epoch,whole,reject_n,"timeout",epoch)!=0);
    assert(calls==2 && g_gatts_ind_q_count==1 && !credits);
    assert(appsend(whole,reject_n,0)!=0 && calls==2); /* no reassignment to a new send */
    shim_gatts_indication_sent_cb(CID,0);assert(!g_gatts_ind_q_count && !credits);
    /* The real worker must not start with a "start-only" vtable. */
    void* vtable[BLE_ADV_VTABLE_SLOT_START_SET+1]={0}; void **iface=vtable;
    vtable[BLE_ADV_VTABLE_SLOT_START_SET]=(void*)dummy_start;
    g_ble_advertiser=&iface;g_bt_state_on=1;g_has_bdaddr=1;g_a319_adv_id=-1;g_a319_adv_gen=500;
    g_a319_submit_phase=ADV_SUBMIT_IDLE;g_a319_adv_in_flight=0;g_rfcomm_ancs_active=0;
    gw_a319_adv_task_t* task=calloc(1,sizeof(*task));task->gen=g_a319_adv_gen;
    a319_bb15_adv_worker_thread(task);assert(!starts && !g_a319_adv_in_flight && g_a319_submit_phase==ADV_SUBMIT_IDLE);
    assert(!a319_bb15_adv_unregister_now(&iface,30,"missing") && gw_adv_retirement_unknown());
    vtable[BLE_ADV_VTABLE_SLOT_UNREGISTER]=(void*)dummy_retire;
    assert(a319_bb15_adv_unregister_now(&iface,31,"present") && retire_calls==1);
    assert(gw_adv_retirement_unknown()); /* retirement of another id cannot clear 30 */
    puts("[PASS] R2 transport and controller host behaviors");
    return 0;
}
''')
    exe = tmp_path / "r2bt"
    subprocess.run([gcc, "-std=gnu11", "-no-pie", "-rdynamic", "-pthread",
                    "-I", str(tmp_path), "-I", str(shim.parent), str(drv), "-ldl", "-o", str(exe)],
                   check=True, capture_output=True, text=True)
    assert "[PASS]" in subprocess.run([str(exe)], check=True, capture_output=True,
                                      text=True, timeout=10).stdout



def test_r2_display_marker_io_and_dcc_retry_budget(tmp_path: Path) -> None:
    """Run the actual Composer method against a temporary file, and DCC's OFF branch against a fake poll clock."""
    import shutil
    import subprocess
    gxx = shutil.which("g++")
    assert gxx
    composer = (BRIDGES_DIR / "composer_drm_bridge/composer_drm_bridge.cpp").read_text()
    method = composer[composer.index("    void ensureDisplayGuardLocked(bool displayOn) {"):
                      composer.index("    void writeDisplayStateSideEffects(bool displayOn) {")]
    dcc = (BRIDGES_DIR / "dcc_stub/dccservice_stub.cpp").read_text()
    at = dcc.index("            int btDeliveredState = -1;")
    end = dcc.index("            // Publish initial display state", at)
    retry = dcc[at:end]
    off = dcc.index("                if (isDisplayOffGuardActive()) {", end)
    after = dcc.index("                if (wasDisplayOff) {", off)
    off_branch = dcc[off:after]
    drv = tmp_path / "guard_r2.cpp"
    drv.write_text(r'''
#include <cassert>
#include <cerrno>
#include <cstring>
#include <cstdint>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <poll.h>
#include <chrono>
#include <thread>
#include <vector>
#include <string>
#include <fstream>
#include <iterator>
static const char* path;
static int opens, chmods, writes, badchmod, failwrite, interrupted;
static int marker_open(const char* name,int flags,mode_t mode){
    assert(!strcmp(name,"/dev/.oww251_display_off")); assert(!(flags&O_TRUNC));
    ++opens;return ::open(path,flags,mode);
}
static int marker_chmod(int fd,mode_t mode){
    ++chmods;if(badchmod){errno=EPERM;return -1;}return ::fchmod(fd,mode);
}
static ssize_t marker_write(int fd,const void* data,size_t n,off_t off){
    ++writes;if(interrupted){interrupted=0;errno=EINTR;return -1;}
    if(failwrite && off==1){errno=EIO;return -1;}
    return ::pwrite(fd,data,n>1?1:n,off); // real short I/O, not modelled booleans
}
#define open marker_open
#define fchmod marker_chmod
#define pwrite marker_write
#define ALOGW(...) ((void)0)
struct Composer {bool mSelfTestMock=false;int mLastWrittenDisplayState=-1;
''' + method + r'''
};
#undef open
#undef fchmod
#undef pwrite
static std::string content(){std::ifstream in(path);return {std::istreambuf_iterator<char>(in),{}};}
static void marker(){
    Composer c;umask(0077);badchmod=1;c.ensureDisplayGuardLocked(false);
    assert(chmods==1 && c.mLastWrittenDisplayState==-1);
    struct stat orig{},cur{};assert(!stat(path,&orig));badchmod=0;interrupted=1;
    c.ensureDisplayGuardLocked(false);assert(c.mLastWrittenDisplayState==0 && content()=="1\n");
    assert(!stat(path,&cur) && (cur.st_mode&0777)==0644 && cur.st_ino==orig.st_ino);
    int op=opens;c.ensureDisplayGuardLocked(false);assert(op==opens);
    failwrite=1;c.ensureDisplayGuardLocked(true);assert(c.mLastWrittenDisplayState==-1);
    failwrite=0;c.ensureDisplayGuardLocked(false);assert(c.mLastWrittenDisplayState==0 && content()=="1\n");
    c.ensureDisplayGuardLocked(true);assert(content()=="0\n" && !stat(path,&cur) && cur.st_ino==orig.st_ino);
}
static std::vector<int> waits;
static int fake_poll(struct pollfd*, nfds_t nfds, int ms){assert(nfds==1);waits.push_back(ms);return 0;}
struct Watch{int fd(){return 7;}void ensureWatch(){}void drainAndRefresh(){}};
struct Hub{int wake=0;void wakeSensorLooper(){++wake;}};
#define poll fake_poll
static void run_off(int fail_budget,int ticks){
    Watch dispWatch;Hub hub;Hub* self=&hub;bool wasDisplayOff=false;
    int calls=0,closes=0;waits.clear();
    auto closeInputs=[&](){++closes;};
    auto isDisplayOffGuardActive=[](){return true;};
    auto notifyBtShimDisplayState=[&](bool off){assert(off);return ++calls>fail_budget;};
''' + retry + "\nfor(int tick=0;tick<ticks;++tick){\n" + off_branch + r'''
    }
    assert(closes==1 && hub.wake==1 && (int)waits.size()==ticks);
    if(fail_budget>4){assert(calls==5 && btRetryLeft==0);for(int i=0;i<4;i++) assert(waits[i]==1500);}
    else {assert(calls==fail_budget+1 && btDeliveredState==1);for(int i=0;i<fail_budget;i++) assert(waits[i]==1500);}
    for(int i=fail_budget>4 ? 4:fail_budget;i<ticks;i++) assert(waits[i]==-1);
}
int main(int argc,char** argv){assert(argc==2);path=argv[1];marker();run_off(10,9);run_off(1,6);run_off(0,4);}
''')
    exe = tmp_path / "r2guard"
    subprocess.run([gxx, "-std=c++17", str(drv), "-o", str(exe)], check=True, capture_output=True, text=True)
    subprocess.run([str(exe), str(tmp_path / "display.marker")], check=True, timeout=10)


def test_r3_tx_callback_settlement_late_st_and_conn_isolation(tmp_path: Path) -> None:
    '''Verify Round-4 final closure on real production entry points:
    1. Negative indication_sent_cb on app SC rsp / ST rsp never installs undelivered SIDs or drops closing route.
    2. Late unfragmented & fragmented RX ST rsp after reopen never wipes newly reopened/established sessions.
    3. Waiting on Connection A's synthetic reject callback never stalls unrelated Connection B GATT sends.
    4. Same-thread post-return single-slot callbacks & busy-queue notification prefixes deliver 100% of bytes.
    5. Generated SELinux gw_oww251_display_state compiles cleanly with filecon under secilc (when available).'''
    import importlib.util
    import shutil
    import subprocess

    gcc = shutil.which("gcc")
    assert gcc
    (tmp_path / "android").mkdir()
    (tmp_path / "sys").mkdir()
    (tmp_path / "android/log.h").write_text(
        "#define ANDROID_LOG_INFO 4\n#define ANDROID_LOG_ERROR 6\n"
        "static inline int __android_log_print(int p,const char*t,const char*f,...){return 0;}\n",
        encoding="utf-8",
    )
    (tmp_path / "sys/system_properties.h").write_text(
        "#define PROP_VALUE_MAX 92\nstatic inline int __system_property_get(const char*k,char*v){*v=0;return 0;}\n",
        encoding="utf-8",
    )
    shim = PORT_DIR / "shims/libbluetooth_shim.c"
    drv = tmp_path / "gw_r3.c"
    drv.write_text(r'''
#define _GNU_SOURCE
#define _Static_assert(c,m) _Static_assert((c) || (sizeof(void*)!=4 && __builtin_strcmp(m,"gw_adv_bind_state_t size must be 32")==0),m)
#include "libbluetooth_shim.c"
#include <assert.h>

void* _Znwj(size_t n) { return malloc(n); }
void _ZdlPv(void* p) { free(p); }

enum { AA_TX = 0x41, BB_TX = 0x91, AA_RX = 0x45, BB_RX = 0x95, CID_A = 5, CID_B = 6, IFACE = 7 };
static const uint16_t PHONE_ID = 48837u, WATCH_ID = 10395u;
static const char* PROF = "wear:schoolmode";

static int phys_count, ok_credits, err_credits, delayed_mode, strict_single, pending_cbs;
static int sync_fail_at, async_fail_at, stall_conn_a, conn_a_out, inject_rx_st;
static int phys_handles[128], phys_conns[128];
static size_t phys_lens[128];
static uint8_t phys_wires[128][256];
static uint8_t peer_bda[6] = {7, 9, 5, 6, 1, 2};

static void reset_fixture(void) {
    phys_count = ok_credits = err_credits = delayed_mode = strict_single = pending_cbs = 0;
    sync_fail_at = async_fail_at = stall_conn_a = conn_a_out = inject_rx_st = 0;
    gw_bb15_reset_runtime_locked(-1);
    gatts_ind_q_clear_locked();
    g_aa15_server_if = IFACE;
    g_aa15_handles[0] = AA_TX - 1; g_bb15_handles[0] = BB_TX - 1;
    g_aa15_handles[1] = AA_TX;     g_bb15_handles[1] = BB_TX;
    g_aa15_handles[4] = AA_RX;     g_bb15_handles[4] = BB_RX;
    g_bb15_shadow_ready = 1;
    g_orig_gatts_cb_valid = 1;
    conn_set_handed_off_locked(CID_A, 1);
}

static void on_app_sent(int c, int status) {
    assert(c == CID_A || c == CID_B);
    if (status == 0) __atomic_add_fetch(&ok_credits, 1, __ATOMIC_RELAXED);
    else __atomic_add_fetch(&err_credits, 1, __ATOMIC_RELAXED);
}

static void on_app_write(int c, int tr, const void* a, int h, int off, int need, int prep, void* v) {
    (void)c; (void)tr; (void)a; (void)h; (void)off; (void)need; (void)prep; (void)v;
}

static size_t make_s1_frame(uint8_t* out, uint8_t frag, uint8_t mtype,
                            uint16_t a, uint16_t b, const char* name,
                            const uint8_t* extra, size_t elen) {
    uint8_t pl[192];
    size_t pos = 0u;
    pl[pos++] = mtype;
    write_be16(pl + pos, a); pos += 2u;
    write_be16(pl + pos, b); pos += 2u;
    size_t nl = strlen(name);
    memcpy(pl + pos, name, nl); pos += nl;
    pl[pos++] = ';';
    if (extra && elen > 0u) { memcpy(pl + pos, extra, elen); pos += elen; }
    return build_oaf_ble_fragment_frame(out, 256u, 1u, frag, pl, pos);
}

static size_t make_raw_piece(uint8_t* out, uint16_t sid, uint8_t frag, const void* pl, size_t n) {
    return build_oaf_ble_fragment_frame(out, 256u, sid, frag, (const uint8_t*)pl, n);
}

static void rx_bb15(uint8_t* f, size_t n) {
    gw_byte_vec_t v = {f, f + n, f + n};
    shim_gatts_req_write_char_cb(CID_A, 12, peer_bda, BB_RX, 0, 0, 0, &v);
}

static int tx_conn(int cid, uint8_t* f, size_t n, int confirm) {
    gw_byte_vec_t v = {f, f + n, f + n};
    return shim_gatts_send_indication(IFACE, AA_TX, cid, confirm, &v);
}

static int fake_backend(int server, int h, int c, int confirm, void* vv) {
    (void)confirm;
    assert(server == IFACE && (c == CID_A || c == CID_B) && vv != NULL);
    gw_byte_vec_t* v = (gw_byte_vec_t*)vv;
    size_t n = (size_t)(v->end - v->begin);
    int idx = __atomic_fetch_add(&phys_count, 1, __ATOMIC_SEQ_CST);
    assert(idx < 128 && n < 256u);
    phys_handles[idx] = h;
    phys_conns[idx] = c;
    phys_lens[idx] = n;
    memcpy(phys_wires[idx], v->begin, n);

    if (inject_rx_st) {
        inject_rx_st = 0;
        uint8_t f[128], ok = 0u;
        size_t zn = make_s1_frame(f, 0u, 4u, PHONE_ID, WATCH_ID, PROF, &ok, 1u);
        rx_bb15(f, zn);
    }
    if (stall_conn_a && c == CID_A && !__atomic_load_n(&conn_a_out, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&conn_a_out, 1, __ATOMIC_RELEASE);
        return 0;
    }
    if (sync_fail_at && sync_fail_at == idx + 1) return 1;
    if (strict_single && pending_cbs > 0) return 1;
    if (delayed_mode) {
        pending_cbs++;
    } else {
        shim_gatts_indication_sent_cb(c, (async_fail_at == idx + 1) ? 12 : 0);
    }
    return 0;
}

static void* late_conn_a_completer(void* arg) {
    (void)arg;
    while (!__atomic_load_n(&conn_a_out, __ATOMIC_ACQUIRE)) usleep(1000);
    usleep(250000);
    shim_gatts_indication_sent_cb(CID_A, 0);
    return NULL;
}

int main(void) {
    assert((uintptr_t)on_app_sent <= UINT32_MAX && (uintptr_t)on_app_write <= UINT32_MAX);
    g_orig_gatts_send_indication = fake_backend;
    g_orig_gatts_cb[BT_GATTS_CB_SLOT_INDICATION_SENT] = (uint32_t)(uintptr_t)on_app_sent;
    g_orig_gatts_cb[BT_GATTS_CB_SLOT_REQ_WRITE_CHAR] = (uint32_t)(uintptr_t)on_app_write;

    uint8_t f[256];
    const uint8_t dbyte = 0x5Au;

    /* 1. P1-01: Negative indication_sent_cb (immediate & delayed) on SC rsp MUST NOT install new SID,
     *    and negative callback on TX ST rsp MUST preserve CLOSING slot for retry. */
    for (int delayed_neg = 0; delayed_neg <= 1; ++delayed_neg) {
        reset_fixture();
        size_t n = make_s1_frame(f, 0u, 1u, PHONE_ID, WATCH_ID, PROF, NULL, 0u);
        rx_bb15(f, n);
        uint8_t sc106[] = {0u, 0u, 1u, 0u, 106u};
        n = make_s1_frame(f, 0u, 2u, WATCH_ID, PHONE_ID, PROF, sc106, sizeof(sc106));
        assert(tx_conn(CID_A, f, n, 0) == 0);

        /* Reopen and attempt SC rsp for SID 107, which fails in indication_sent_cb */
        n = make_s1_frame(f, 0u, 1u, PHONE_ID, WATCH_ID, PROF, NULL, 0u);
        rx_bb15(f, n);
        uint8_t sc107[] = {0u, 0u, 1u, 0u, 107u};
        n = make_s1_frame(f, 0u, 2u, WATCH_ID, PHONE_ID, PROF, sc107, sizeof(sc107));
        if (delayed_neg) delayed_mode = 1;
        async_fail_at = phys_count + 1;
        assert(tx_conn(CID_A, f, n, 0) == 0);
        if (delayed_neg) {
            pending_cbs--;
            delayed_mode = 0;
            shim_gatts_indication_sent_cb(CID_A, 12);
        }
        assert(err_credits == 1);
        int base = phys_count;
        n = make_raw_piece(f, 106u, 0u, &dbyte, 1u);
        assert(tx_conn(CID_A, f, n, 0) == 0);
        n = make_raw_piece(f, 107u, 0u, &dbyte, 1u);
        assert(tx_conn(CID_A, f, n, 0) == 0);
        assert(phys_handles[base] == BB_TX && phys_handles[base + 1] == AA_TX);

        /* Peer sends RX ST req; first TX ST rsp fails in indication_sent_cb -> retry MUST still route to BB_TX */
        n = make_s1_frame(f, 0u, 3u, PHONE_ID, WATCH_ID, PROF, NULL, 0u);
        rx_bb15(f, n);
        uint8_t st_ok = 0u;
        n = make_s1_frame(f, 0u, 4u, WATCH_ID, PHONE_ID, PROF, &st_ok, 1u);
        async_fail_at = phys_count + 1;
        assert(tx_conn(CID_A, f, n, 0) == 0 && phys_handles[phys_count - 1] == BB_TX);
        async_fail_at = 0;
        assert(tx_conn(CID_A, f, n, 0) == 0 && phys_handles[phys_count - 1] == BB_TX);
    }

    /* 2. P1-02: Late RX ST rsp (during new SC rsp submission, unfrag after new SC rsp, and frag=1+3 after reopen)
     *    MUST NOT erase newly reopened/established SID 107. */
    for (int variant = 0; variant < 3; ++variant) {
        reset_fixture();
        size_t n = make_s1_frame(f, 0u, 1u, PHONE_ID, WATCH_ID, PROF, NULL, 0u);
        rx_bb15(f, n);
        uint8_t sc106[] = {0u, 0u, 1u, 0u, 106u};
        n = make_s1_frame(f, 0u, 2u, WATCH_ID, PHONE_ID, PROF, sc106, sizeof(sc106));
        assert(tx_conn(CID_A, f, n, 0) == 0);
        /* Watch initiates close */
        n = make_s1_frame(f, 0u, 3u, WATCH_ID, PHONE_ID, PROF, NULL, 0u);
        assert(tx_conn(CID_A, f, n, 0) == 0 && phys_handles[phys_count - 1] == BB_TX);
        /* Peer reopens before old ST rsp arrives */
        n = make_s1_frame(f, 0u, 1u, PHONE_ID, WATCH_ID, PROF, NULL, 0u);
        rx_bb15(f, n);
        if (variant == 0) inject_rx_st = 1; /* arrives while new SC rsp is inside orig_fn */
        uint8_t sc107[] = {0u, 0u, 1u, 0u, 107u};
        n = make_s1_frame(f, 0u, 2u, WATCH_ID, PHONE_ID, PROF, sc107, sizeof(sc107));
        assert(tx_conn(CID_A, f, n, 0) == 0 && phys_handles[phys_count - 1] == BB_TX);
        if (variant == 1) {
            uint8_t ok = 0u;
            n = make_s1_frame(f, 0u, 4u, PHONE_ID, WATCH_ID, PROF, &ok, 1u);
            rx_bb15(f, n);
        } else if (variant == 2) {
            /* Fragmented late RX ST rsp starting AFTER reopen */
            uint8_t p1[] = {4u, (uint8_t)(PHONE_ID >> 8), (uint8_t)PHONE_ID,
                            (uint8_t)(WATCH_ID >> 8), (uint8_t)WATCH_ID, 'w','e','a','r',':','s','c'};
            const uint8_t p2[] = {'h','o','o','l','m','o','d','e',';', 0x00u};
            n = make_raw_piece(f, 1u, 1u, p1, sizeof(p1));
            rx_bb15(f, n);
            n = make_raw_piece(f, 1u, 3u, p2, sizeof(p2));
            rx_bb15(f, n);
        }
        int idx = phys_count;
        n = make_raw_piece(f, 107u, 0u, &dbyte, 1u);
        assert(tx_conn(CID_A, f, n, 0) == 0 && phys_handles[idx] == BB_TX);
    }

    /* 3. P2-01: Connection A waiting 250 ms on synthetic SC_REJECT callback MUST NOT block Connection B. */
    {
        reset_fixture();
        stall_conn_a = 1;
        gw_dm_reply_task_t* rtask = maybe_prepare_bb15_sc_reject_locked(CID_A, WATCH_ID, PHONE_ID, "wear:devicemanager");
        assert(rtask != NULL);
        rtask->delay_ms = 0u;
        pthread_t th_a, th_done;
        assert(pthread_create(&th_a, NULL, dm_work_mode_reply_thread, rtask) == 0);
        assert(pthread_create(&th_done, NULL, late_conn_a_completer, NULL) == 0);
        while (!__atomic_load_n(&conn_a_out, __ATOMIC_ACQUIRE)) usleep(1000);
        int64_t t0 = gw_monotonic_ms_now();
        size_t n = make_raw_piece(f, 232u, 0u, &dbyte, 1u);
        assert(tx_conn(CID_B, f, n, 0) == 0);
        int64_t dt = gw_monotonic_ms_now() - t0;
        pthread_join(th_a, NULL);
        pthread_join(th_done, NULL);
        assert(dt < 100LL);
    }

    /* 4. P2-02: Same-thread post-return single-slot callbacks + busy prior callback deliver 26/26 bytes cleanly. */
    {
        reset_fixture();
        size_t n = make_s1_frame(f, 0u, 1u, PHONE_ID, WATCH_ID, PROF, NULL, 0u);
        rx_bb15(f, n);
        delayed_mode = 1;
        strict_single = 1;

        /* Leave an earlier unrelated frame unacknowledged on CID_A before staging frag=1! */
        size_t n_pre = make_raw_piece(f, 500u, 0u, &dbyte, 1u);
        assert(tx_conn(CID_A, f, n_pre, 0) == 0 && pending_cbs == 1 && ok_credits == 0);

        uint8_t full[256], sc_tail[] = {0u, 0u, 1u, 0u, 126u};
        size_t full_len = make_s1_frame(full, 0u, 2u, WATCH_ID, PHONE_ID, PROF, sc_tail, sizeof(sc_tail));
        size_t pay_len = full_len - 8u;
        int start_phys = phys_count;
        size_t off = 0u;
        unsigned frags = 0u;
        while (off < pay_len) {
            size_t take = (pay_len - off > 7u) ? 7u : (pay_len - off);
            uint8_t mode = (off == 0u) ? 1u : ((off + take == pay_len) ? 3u : 2u);
            size_t plen = make_raw_piece(f, 1u, mode, full + 6u + off, take);
            frags++;
            assert(tx_conn(CID_A, f, plen, 0) == 0);
            while (pending_cbs > 0) {
                pending_cbs--;
                shim_gatts_indication_sent_cb(CID_A, 0);
            }
            off += take;
        }
        assert(ok_credits == (int)(1u + frags) && err_credits == 0);
        uint8_t joined[256];
        size_t jlen = 0u;
        for (int i = start_phys; i < phys_count; ++i) {
            assert(phys_handles[i] == BB_TX);
            size_t chunk = phys_lens[i] - 8u;
            memcpy(joined + jlen, phys_wires[i] + 6u, chunk);
            jlen += chunk;
        }
        assert(jlen == pay_len && memcmp(joined, full + 6u, pay_len) == 0);
        assert(gw_bb15_br_has_session(&g_bb15_bridge, CID_A, 126u, gw_monotonic_ms_now()) == 1);
    }

    puts("[PASS] R3 callback settlement, late ST guard, and per-conn isolation OK");
    return 0;
}
''', encoding="utf-8")

    exe = tmp_path / "r3bt"
    cflags = [gcc, "-std=gnu11", "-no-pie", "-rdynamic", "-pthread"]
    probe32 = subprocess.run([gcc, "-m32", "-x", "c", "-", "-o", str(tmp_path / "p32")],
                             input="int main(void){return 0;}\n", text=True, capture_output=True)
    if probe32.returncode == 0:
        cflags.append("-m32")
    subprocess.run(cflags + ["-I", str(tmp_path), "-I", str(shim.parent), str(drv), "-ldl", "-o", str(exe)],
                   check=True, capture_output=True, text=True)
    out = subprocess.run([str(exe)], check=True, capture_output=True, text=True, timeout=15).stdout
    assert "[PASS] R3 callback settlement" in out

    # 5. P2-03: Compile generated SELinux CIL + filecon with secilc if available on host
    secilc = shutil.which("secilc")
    if secilc:
        sel_spec = importlib.util.spec_from_file_location("gen_sel_r3", PORT_DIR / "selinux" / "generate_202504_bridge.py")
        gen_sel = importlib.util.module_from_spec(sel_spec)
        sel_spec.loader.exec_module(gen_sel)
        s_in = tmp_path / "secilc_in"
        v_dir = s_in / "vendor"
        o_dir = s_in / "odm"
        s_out = tmp_path / "secilc_out"
        v_dir.mkdir(parents=True)
        o_dir.mkdir(parents=True)
        base_cil = s_in / "plat_sepolicy.cil"
        base_cil.write_text(
            "(handleunknown allow)\n(mls true)\n"
            "(sid kernel)\n(sid security)\n(sid unlabeled)\n"
            "(sidorder (kernel security unlabeled))\n"
            "(class file (create read write open getattr setattr unlink rename append execute entrypoint watch ioctl map))\n"
            "(class dir (create read write add_name remove_name rmdir search open getattr setattr))\n"
            "(class chr_file (ioctl read write open getattr map))\n"
            "(class lnk_file (read getattr))\n"
            "(class fifo_file (read write getattr))\n"
            "(class sock_file (write))\n"
            "(class fd (use))\n"
            "(class tcp_socket (create ioctl read write getattr setattr lock append bind connect listen accept getopt setopt shutdown name_bind node_bind))\n"
            "(class udp_socket (create ioctl read write getattr setattr bind connect getopt setopt shutdown name_bind node_bind))\n"
            "(class unix_dgram_socket (create ioctl read write getattr setattr bind connect getopt setopt shutdown sendto))\n"
            "(class unix_stream_socket (read write getattr getopt setopt connectto))\n"
            "(class netlink_generic_socket (create bind getattr setopt read write))\n"
            "(class netlink_kobject_uevent_socket (create bind getattr setopt read))\n"
            "(class binder (call transfer))\n"
            "(class service_manager (add find list))\n"
            "(class hwservice_manager (add find))\n"
            "(class property_service (set))\n"
            "(class process (fork sigchld transition rlimitinh siginh noatsecure getattr))\n"
            "(class capability (sys_admin sys_nice dac_override dac_read_search net_admin net_raw))\n"
            "(class capability2 (block_suspend wake_alarm))\n"
            "(classorder (file dir chr_file lnk_file fifo_file sock_file fd tcp_socket udp_socket unix_dgram_socket "
            "unix_stream_socket netlink_generic_socket netlink_kobject_uevent_socket binder "
            "service_manager hwservice_manager property_service process capability capability2))\n"
            "(sensitivity s0)\n(sensitivityorder (s0))\n"
            "(role r)\n(role object_r)\n"
            "(user u)\n(userrole u r)\n(userrole u object_r)\n"
            "(userlevel u (s0))\n(userrange u ((s0) (s0)))\n"
            "(type kernel_t)\n(roletype r kernel_t)\n(roletype object_r kernel_t)\n"
            + "".join(f"(typeattribute {a})\n" for a in (
                "domain", "file_type", "exec_type", "system_file_type", "mlstrustedsubject",
                "binder_in_vendor_violators", "coredomain", "appdomain", "dev_type",
            ))
            + "".join(f"(type {t})\n(roletype r {t})\n(roletype object_r {t})\n" for t in (
                "init", "servicemanager", "hwservicemanager", "surfaceflinger",
                "hal_graphics_allocator_default", "vold", "system_server", "bootanim",
                "gpu_device", "graphics_device", "device", "sysfs", "cache_file",
                "hal_graphics_allocator_hwservice", "hal_graphics_composer_hwservice",
                "hal_keymaster_hwservice", "hal_health_hwservice", "hidl_base_hwservice",
                "default_android_service", "adbd", "port", "node", "adb_keys_file",
                "system_data_file", "hal_sensors_hwservice", "hal_audio_hwservice",
                "hal_wifi_hwservice", "hal_wifi_supplicant_hwservice", "hal_light_hwservice",
                "hal_gatekeeper_hwservice", "hal_nfc_hwservice", "hal_thermal_hwservice",
                "ctl_start_prop", "ctl_default_prop", "property_socket", "bluetooth",
            ))
            + "(sidcontext kernel (u r kernel_t ((s0) (s0))))\n"
            "(sidcontext security (u object_r kernel_t ((s0) (s0))))\n"
            "(sidcontext unlabeled (u object_r kernel_t ((s0) (s0))))\n",
            encoding="utf-8",
        )
        (v_dir / "plat_pub_versioned.cil").write_text("", encoding="utf-8")
        (v_dir / "vendor_sepolicy.cil").write_text("", encoding="utf-8")
        _, bridge_cil = gen_sel.generate_bridge(
            base_cil, s_in / "sext.cil", s_in / "prod.cil",
            v_dir, o_dir, s_out, permissive_bringup=False,
        )
        fc_cil = s_in / "fc.cil"
        fc_cil.write_text(
            '(filecon "/dev/.oww251_display_off" file (u object_r gw_oww251_display_state ((s0) (s0))))\n',
            encoding="utf-8",
        )
        pol_out = tmp_path / "policy.30"
        fctx_out = tmp_path / "file_contexts"
        res = subprocess.run(
            [secilc, "-M", "true", "-c", "30", "-o", str(pol_out), "-f", str(fctx_out),
             str(base_cil), str(bridge_cil), str(fc_cil)],
            capture_output=True, text=True,
        )
        assert res.returncode == 0, f"secilc failed:\n{res.stderr}\n{res.stdout}"


def test_v053_builtin_pairing_full_chain_log_recorder(tmp_path):
    """Verify built-in automatic full-chain pairing log recorder script, high-retention
    budget math, ROM/diag/bundle wiring, pure LF line endings, and sh syntax (when available)."""
    import json, shutil, subprocess

    pair_sh_path = PORT_DIR / "scripts" / "gw_pair_log_recorder.sh"
    assert pair_sh_path.is_file(), "Missing gw_pair_log_recorder.sh"
    raw_bytes = pair_sh_path.read_bytes()
    assert b"\r" not in raw_bytes, "gw_pair_log_recorder.sh must use LF-only line endings for Android mksh"
    pair_src = raw_bytes.decode("utf-8")
    assert pair_src.startswith("#!/system/bin/sh\n")

    # 1. Full pairing pipeline coverage + generous retention defaults + safe controls
    for required in (
        "MAX_SESSIONS=6",
        "MAX_TOTAL_KB=524288",
        "FULL_SEG_KB=16384",
        "FULL_SEG_CNT=12",
        "PAIR_SEG_KB=8192",
        "PAIR_SEG_CNT=8",
        "gw_bt_shim",
        "dccservice_stub",
        "HeyAccessory",
        "HeyOobe",
        "HeyDeviceCompanion",
        "0000bb15",
        "0000aa15",
        "a49ebb15",
        "a49eaa15",
        "DM_WORK_MODE",
        "BondStateMachine",
        "persist.sys.oaflog.enable true",
        "persist.bluetooth.btsnooplogmode",
        "btsnoop_hci.log",
        "bt_config.conf",
        "accessory.db",
        "dumpsys bluetooth_manager",
        "choose_pair_log_budget",
        "prune_old_sessions",
        "sync_oobe_cache_mirror",
        "/cache/gw_pair_logs_latest.tar.gz",
        "oobe_periodic",
        "pack_logs",
    ):
        assert required in pair_src, f"Missing {required!r} in gw_pair_log_recorder.sh"

    # 2. X3 preadapt_config_a318.json, gw_oww251_diag.sh, and build_dsu_bundle_a318.sh wiring
    x3_cfg = json.loads((PORT_DIR.parent / "oppo-watch-x3-cn" / "preadapt_config_a318.json").read_text(encoding="utf-8"))
    sys_files = {f["path"]: f for f in x3_cfg["partitions"]["system"]["add_files"]}
    assert "system/bin/gw_pair_log_recorder.sh" in sys_files
    entry = sys_files["system/bin/gw_pair_log_recorder.sh"]
    assert entry["source"] == "@X2_SHARED_DIR@/scripts/gw_pair_log_recorder.sh"
    assert entry["mode"] == "0755" and entry["uid"] == 0 and entry["gid"] == 2000
    assert entry["selinux"] == "u:object_r:gw_oww251_bridge_exec:s0"

    diag_src = (OVERLAY_DIR / "gw_oww251_diag.sh").read_text(encoding="utf-8")
    assert "/system/bin/gw_pair_log_recorder.sh --auto" in diag_src
    assert "/sdcard/gw_pair_log_recorder.sh" in diag_src

    build_a318 = (PORT_DIR.parent / "oppo-watch-x3-cn" / "build_dsu_bundle_a318.sh").read_text(encoding="utf-8")
    assert "scripts/gw_pair_log_recorder.sh" in build_a318
    assert '"${OUT_DIR}/gw_pair_log_recorder.sh"' in build_a318

    # 3. Shell syntax & budget math execution when POSIX sh is available
    sh_bin = shutil.which("sh")
    if sh_bin:
        assert subprocess.run([sh_bin, "-n", str(pair_sh_path)], capture_output=True, text=True).returncode == 0
        b_start = pair_src.index("# BEGIN GW_PAIR_LOG_TESTABLE_BUDGET")
        b_end = pair_src.index("# END GW_PAIR_LOG_TESTABLE_BUDGET") + len("# END GW_PAIR_LOG_TESTABLE_BUDGET")
        test_sh = tmp_path / "test_pair_budget.sh"
        test_sh.write_text(
            "#!/bin/sh\nset -eu\n"
            "MAX_TOTAL_KB=524288\nFULL_SEG_KB=16384\nFULL_SEG_CNT=12\nPAIR_SEG_KB=8192\nPAIR_SEG_CNT=8\n"
            + pair_src[b_start:b_end]
            + "\n"
            "choose_pair_log_budget 1 2000000\n"
            "[ \"$BUDGET_OK\" = 1 ] && [ \"$FULL_R_KB\" = 16384 ] && [ \"$FULL_N\" = 12 ] && [ \"$PAIR_R_KB\" = 8192 ] && [ \"$PAIR_N\" = 8 ] && [ \"$TOTAL_CAP_KB\" = 524288 ]\n"
            "choose_pair_log_budget 1 400000\n"
            "[ \"$BUDGET_OK\" = 1 ] && [ \"$FULL_R_KB\" = 8192 ] && [ \"$FULL_N\" = 9 ] && [ \"$PAIR_R_KB\" = 4096 ] && [ \"$PAIR_N\" = 9 ]\n"
            "choose_pair_log_budget 1 5000\n"
            "[ \"$BUDGET_OK\" = 0 ]\n"
            "choose_pair_log_budget 0 0\n"
            "[ \"$BUDGET_OK\" = 1 ] && [ \"$FULL_R_KB\" = 8192 ] && [ \"$FULL_N\" = 5 ]\n"
            "echo PASS_PAIR_BUDGET\n",
            encoding="utf-8",
        )
        out = subprocess.run([sh_bin, str(test_sh)], capture_output=True, text=True, check=True).stdout
        assert "PASS_PAIR_BUDGET" in out


def test_v054_rfcomm_bb15_to_aa15_handoff(tmp_path):
    """Verify Android RFCOMM shadow a49ebb15 -> AP a49eaa15 handoff fix:
    detaching HeyAccessory from a49ebb15 when a49eaa15 connects while keeping
    a49ebb15 bt_fd alive in MCU-responder mode, proxy priority ordering, and
    byte-exact OAF session-1 SC/ST response builders."""
    import os, shutil, subprocess

    shim_src = (PORT_DIR / "shims" / "libbluetooth_shim.c").read_text(encoding="utf-8")
    for required in (
        "GW_V054_HOST_TESTABLE_RFCOMM_HANDOFF",
        "gw_rfcomm_proxy_needs_bb15_detach",
        "gw_rfcomm_proxy_blocks_bb15_attach",
        "gw_rfcomm_proxy_priority",
        "detach_rfcomm_bb15_for_aa15_handoff",
        "detach_rfcomm_proxy_app_fd_on_thread",
        "has_attached_rfcomm_aa15_for_peer",
        "maybe_handle_detached_rfcomm_s1",
        "terminate_detached_rfcomm_sessions",
        "gw_rfcomm_detached_should_reject_sc",
        "gw_rfcomm_sc_rsp_agent_ids",
        "build_oaf_sc_accept_rsp",
        "build_oaf_st_accept_rsp",
        "shutdown(afd, SHUT_WR)",
        "g_last_gwor_rfcomm_gen",
    ):
        assert required in shim_src, f"Missing {required!r} in libbluetooth_shim.c"

    def extract_fn(src: str, sig: str) -> str:
        start = src.index(sig)
        depth = 0
        i = src.index("{", start)
        while i < len(src):
            if src[i] == "{":
                depth += 1
            elif src[i] == "}":
                depth -= 1
                if depth == 0:
                    return src[start : i + 1]
            i += 1
        raise AssertionError(f"Unbalanced braces for {sig}")

    h_start = shim_src.index("/* BEGIN GW_V054_HOST_TESTABLE_RFCOMM_HANDOFF */")
    h_end = shim_src.index("/* END GW_V054_HOST_TESTABLE_RFCOMM_HANDOFF */") + len(
        "/* END GW_V054_HOST_TESTABLE_RFCOMM_HANDOFF */"
    )
    handoff_block = shim_src[h_start:h_end]

    oaf_helpers = "\n\n".join(
        [
            extract_fn(shim_src, "static uint16_t read_be16("),
            extract_fn(shim_src, "static void write_be16("),
            extract_fn(shim_src, "static uint16_t oaf_crc16_arc("),
            extract_fn(shim_src, "static size_t oaf_wrap_frame("),
            extract_fn(shim_src, "static size_t build_oaf_service_termination_req("),
            extract_fn(shim_src, "static size_t build_oaf_sc_accept_rsp("),
            extract_fn(shim_src, "static size_t build_oaf_st_accept_rsp("),
            extract_fn(shim_src, "static size_t build_oaf_sc_reject_rsp("),
        ]
    )

    cc = shutil.which("cc") or shutil.which("clang") or shutil.which("gcc")
    if not cc and os.name == "nt":
        for cand in (
            r"G:\data\WearOS_ClassingTimeTable\apple\.tools\Swift\Toolchains\6.4.2+NoAsserts\usr\bin\clang.exe",
        ):
            if os.path.isfile(cand):
                cc = cand
                break
    assert cc, "Need a C compiler (cc/clang/gcc) to run test_v054_rfcomm_bb15_to_aa15_handoff"

    c_src = (
        "#include <assert.h>\n#include <stdint.h>\n#include <stdio.h>\n#include <string.h>\n"
        "#define GW_MAX_BB15_PROFILE_LEN 64u\n"
        "#define GW_OAF_SC_REJECT_STATUS 0x04u\n\n"
        + handoff_block
        + "\n\n"
        + oaf_helpers
        + r"""
int main(void) {
    const uint8_t phone_a[6] = {0xdc, 0xc4, 0x9c, 0x2c, 0xd0, 0x5c};
    const uint8_t phone_b[6] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66};

    /* 1. Detach predicate: live attached shadow a49ebb15 for same peer must detach */
    assert(gw_rfcomm_proxy_needs_bb15_detach(1, 1, 1, 0, 175, 1, phone_a, phone_a) == 1);
    assert(gw_rfcomm_proxy_needs_bb15_detach(1, 1, 1, 1, -1, 1, phone_a, phone_a) == 0);
    assert(gw_rfcomm_proxy_needs_bb15_detach(1, 1, 0, 0, 175, 1, phone_a, phone_a) == 0);
    assert(gw_rfcomm_proxy_needs_bb15_detach(1, 1, 1, 0, 175, 1, phone_b, phone_a) == 0);
    assert(gw_rfcomm_proxy_needs_bb15_detach(1, 0, 1, 0, 175, 1, phone_a, phone_a) == 0);

    /* 2. Late shadow a49ebb15 must not disrupt already-attached AP a49eaa15 */
    assert(gw_rfcomm_proxy_blocks_bb15_attach(1, 1, 0, 0, 207, 1, phone_a, phone_a) == 1);
    assert(gw_rfcomm_proxy_blocks_bb15_attach(1, 1, 1, 0, 175, 1, phone_a, phone_a) == 0);
    assert(gw_rfcomm_proxy_blocks_bb15_attach(1, 1, 0, 0, 207, 1, phone_b, phone_a) == 0);

    /* 3. Channel routing priority: preferred GWOR > live a49eaa15 > attached a49ebb15 > detached a49ebb15 */
    int p_pref = gw_rfcomm_proxy_priority(1, 1, 11u, 11u);
    int p_aa15 = gw_rfcomm_proxy_priority(0, 0, 12u, 0u);
    int p_bb15 = gw_rfcomm_proxy_priority(1, 0, 11u, 0u);
    int p_det  = gw_rfcomm_proxy_priority(1, 1, 11u, 0u);
    assert(p_pref > p_aa15 && p_aa15 > p_bb15 && p_bb15 > p_det);

    /* 4. Post-handoff detached a49ebb15 SC REQ reject gating + TX/RX SC RSP agent ID extraction */
    assert(gw_rfcomm_detached_should_reject_sc(1, 20000LL, 1000LL) == 1);
    assert(gw_rfcomm_detached_should_reject_sc(0, 3500LL, 1000LL) == 1);
    assert(gw_rfcomm_detached_should_reject_sc(0, 7000LL, 1000LL) == 0);
    uint16_t ph = 0u, wt = 0u;
    gw_rfcomm_sc_rsp_agent_ids(1, 26853u, 64727u, &ph, &wt); /* TX SC RSP (phone-initiated DM) */
    assert(ph == 26853u && wt == 64727u);
    gw_rfcomm_sc_rsp_agent_ids(0, 6692u, 37753u, &ph, &wt);  /* RX SC RSP (watch-initiated sports) */
    assert(ph == 37753u && wt == 6692u);

    /* 5. Outward ST REQ (mtype=3) on detached a49ebb15 has phone_id first, watch_id second, valid CRC */
    uint8_t st_req[128];
    size_t st_req_len = build_oaf_service_termination_req(st_req, 26853u, 64727u, "wear:devicemanager");
    assert(st_req_len == 32u);
    assert(st_req[4] == 0x00u && st_req[5] == 0x04u && st_req[6] == 0x03u);
    assert(read_be16(st_req + 7u) == 26853u && read_be16(st_req + 9u) == 64727u);
    assert(oaf_crc16_arc(st_req + 4u, st_req_len - 6u) == read_be16(st_req + st_req_len - 2u));

    /* 6. Byte-exact OAF session-1 SC RSP match against watch btsnoop_hci.log capture:
     *    TX mtype=2 phone_id=26853 watch_id=64727 wear:devicemanager; status=0 nSess=1 sess=424 */
    uint8_t sc_out[128];
    size_t sc_len = build_oaf_sc_accept_rsp(sc_out, 26853u, 64727u, "wear:devicemanager", 424u);
    const uint8_t expected_sc[37] = {
        0x00, 0x1f, 0xc8, 0x41, 0x00, 0x04, 0x02, 0x68, 0xe5, 0xfc, 0xd7,
        'w','e','a','r',':','d','e','v','i','c','e','m','a','n','a','g','e','r',';',
        0x00, 0x00, 0x01, 0x01, 0xa8, 0xa5, 0x41
    };
    assert(sc_len == sizeof(expected_sc));
    assert(memcmp(sc_out, expected_sc, sizeof(expected_sc)) == 0);

    /* 7. ST RSP (mtype=4, status=0) and SC REJECT (mtype=2, status=4, nSess=0) CRC validity */
    uint8_t st_out[128];
    size_t st_len = build_oaf_st_accept_rsp(st_out, 26853u, 64727u, "wear:devicemanager");
    assert(st_len == 33u);
    assert(st_out[4] == 0x00u && st_out[5] == 0x04u && st_out[6] == 0x04u);
    assert(st_out[st_len - 3u] == 0x00u);
    assert(oaf_crc16_arc(st_out + 4u, st_len - 6u) == read_be16(st_out + st_len - 2u));

    uint8_t rej_out[128];
    size_t rej_len = build_oaf_sc_reject_rsp(rej_out, 43365u, 60914u, "wear:oobe");
    assert(rej_len > 16u);
    assert(rej_out[6] == 0x02u && rej_out[rej_len - 5u] == 0x04u);
    assert(rej_out[rej_len - 4u] == 0x00u && rej_out[rej_len - 3u] == 0x00u);
    assert(oaf_crc16_arc(rej_out + 4u, rej_len - 6u) == read_be16(rej_out + rej_len - 2u));

    puts("PASS_V054_RFCOMM_HANDOFF");
    return 0;
}
"""
    )
    c_file = tmp_path / "test_v054_rfcomm_handoff.c"
    exe_file = tmp_path / ("test_v054_rfcomm_handoff.exe" if os.name == "nt" else "test_v054_rfcomm_handoff")
    c_file.write_text(c_src, encoding="utf-8")
    comp = subprocess.run([cc, "-O2", "-Wall", "-Wextra", str(c_file), "-o", str(exe_file)], capture_output=True, text=True)
    assert comp.returncode == 0, f"Compile failed:\n{comp.stderr}"
    run = subprocess.run([str(exe_file)], capture_output=True, text=True)
    assert run.returncode == 0 and "PASS_V054_RFCOMM_HANDOFF" in run.stdout, f"Run failed:\n{run.stderr}\n{run.stdout}"


def test_x3_v055_esim_radio_bridge(tmp_path):
    """Verify SM-L705F eSIM & Telephony Radio V2 Bridge:
    1. X3-only VINTF manifest, RC service, preadapt config, CI workflow & build script invariants.
    2. SELinux rild hal_radio_service + enforcing gw_radio_bridge CIL + service_contexts +
       file_contexts + plat_sepolicy_and_mapping.sha256 + idempotence + conflict rejection.
    3. Incremental CI staging helper (stage_radio_bridge.py) producing all 10 overlays.
    4. Host C++17 compilation & execution of radio_wire.h against an in-memory mock AParcel
       covering all AIDL V2 parcelables, CellIdentity union, non-null TrafficDescriptor,
       SlotPortMapping / MEP rejection, ACK routing, and RequestTracker lifecycle."""
    import hashlib
    import importlib.util
    import json
    import os
    import shutil
    import subprocess
    import xml.etree.ElementTree as ET

    repo_root = PORT_DIR.parent.parent
    x3_dir = repo_root / "porting" / "oppo-watch-x3-cn"
    radio_dir = PORT_DIR / "hal_bridges" / "radio_bridge"

    # --- 1. Static VINTF / RC / preadapt / X2-isolation / CI invariants ---
    x3_vintf = x3_dir / "overlay_files" / "oww261_radio_bridge.xml"
    assert x3_vintf.is_file(), "Missing X3 radio bridge VINTF manifest"
    root_xml = ET.fromstring(x3_vintf.read_text(encoding="utf-8"))
    assert root_xml.tag == "manifest" and root_xml.attrib.get("type") == "framework"
    hals = {h.findtext("name"): (h.findtext("version"), h.findtext("interface/name"), h.findtext("interface/instance")) for h in root_xml.findall("hal")}
    assert hals == {
        "android.hardware.radio": ("1.4", "IRadio", "slot1"),
        "android.hardware.radio.config": ("1.1", "IRadioConfig", "default"),
    }, f"Unexpected X3 radio VINTF HALs: {hals}"

    # Verify X2 manifest remains untouched (strict X3 isolation)
    x2_vintf = (PORT_DIR / "overlay_files" / "oww251_bridges.xml").read_text(encoding="utf-8")
    assert "android.hardware.radio" not in x2_vintf, "X2 manifest must not declare radio bridge"

    x3_rc = (x3_dir / "overlay_files" / "gw_oww261_port_a318.rc").read_text(encoding="utf-8")
    for needle in (
        "service oww_radio_bridge /system/bin/hw/android.hardware.radio@1.4-service.bridge",
        "class hal",
        "user radio",
        "group radio",
        "seclabel u:r:gw_radio_bridge:s0",
    ):
        assert needle in x3_rc, f"Missing {needle!r} in gw_oww261_port_a318.rc"
    assert "interface android.hardware.radio@1.4::IRadio" not in x3_rc, (
        "Eagerly started class hal bridge must not declare incomplete HIDL inheritance interface lines"
    )

    unsup_inc = (radio_dir / "generated" / "radio14_unsupported.inc").read_text(encoding="utf-8")
    for ver_cb in (
        "getAllowedCarriersResponse_1_4",
        "setAllowedCarriersResponse_1_4",
        "startNetworkScanResponse_1_4",
    ):
        assert ver_cb in unsup_inc, f"Missing versioned HIDL 1.4 unsupported callback {ver_cb}"

    preadapt = json.loads((x3_dir / "preadapt_config_a318.json").read_text(encoding="utf-8"))
    sys_files = {e["path"]: e for e in preadapt["partitions"]["system"]["add_files"]}
    assert sys_files["system/bin/hw/android.hardware.radio@1.4-service.bridge"]["selinux"] == "u:object_r:gw_radio_bridge_exec:s0"
    assert sys_files["system/bin/hw/android.hardware.radio@1.4-service.bridge"]["mode"] == "0755"
    assert sys_files["system/etc/vintf/manifest/oww261_radio_bridge.xml"]["mode"] == "0644"
    assert sys_files["system/etc/selinux/plat_sepolicy_and_mapping.sha256"]["selinux"] == "u:object_r:sepolicy_file:s0"

    tx_hdr = (radio_dir / "generated" / "radio_v2_transactions.h").read_text(encoding="utf-8")
    for expected_hash in (
        "bb059adfc597be7a26032661374ee203320b3494",  # radio
        "0be135cf3de9586d6aabb58cb6af0ba425431743",  # config
        "cb458326b02e0e87143f24118543e8cc7d6a9e8e",  # data
        "50aefda34c9dd40090c8d5925e71d5b84530c3d0",  # messaging
        "09927560afccc75a063944fbbab3af48099261ca",  # modem
        "1b6608f238bd0b1c642df315621a7b605eafc883",  # network
        "4f348cc7aca716cc41c09ea95895c4b261231035",  # sim
        "8c5e0d53dc67b5ed221b2da0570a17684d973a20",  # voice
    ):
        assert expected_hash in tx_hdr, f"Missing verified SM-L705F AIDL V2 hash {expected_hash}"
    assert len([l for l in tx_hdr.splitlines() if "kHash" in l and ' = "' in l]) == 8
    for sym_eq in (
        "k_getSimSlotsStatus = 4u;",
        "k_setResponseFunctions = 7u;",
        "k_setSimSlotsMapping = 8u;",
        "k_getSimSlotsStatusResponse = 4u;",
        "k_setSimSlotsMappingResponse = 7u;",
        "k_getIccCardStatus = 9u;",
        "k_iccCloseLogicalChannel = 13u;",
        "k_iccIoForApp = 14u;",
        "k_iccOpenLogicalChannel = 15u;",
        "k_iccTransmitApduBasicChannel = 16u;",
        "k_iccTransmitApduLogicalChannel = 17u;",
        "k_responseAcknowledgement = 20u;",
        "k_setResponseFunctions = 28u;",
        "k_acknowledgeRequest = 1u;",
        "k_getIccCardStatusResponse = 10u;",
        "k_iccCloseLogicalChannelResponse = 14u;",
        "k_iccOpenLogicalChannelResponse = 16u;",
        "k_iccTransmitApduLogicalChannelResponse = 18u;",
    ):
        assert sym_eq in tx_hdr, f"Missing exact frozen AIDL V2 tx assignment {sym_eq!r} in radio_v2_transactions.h"

    build_sh = (radio_dir / "build_radio_bridge.sh").read_text(encoding="utf-8")
    for req in (
        "-nostdinc++",
        "-nostdlib++",
        "__ndk1",
        "libc++_shared",
        "liblog/include_vndk",
        "libsystem/include",
        "android.hidl.safe_union@1.0.so",
        '<<< "$ELF_SYMS"',
    ):
        assert req in build_sh, f"Missing {req!r} in build_radio_bridge.sh"

    wf_yml = (repo_root / ".github" / "workflows" / "build-x3-dsu-packages.yml").read_text(encoding="utf-8")
    for req in (
        "981aa5282109c68469dadb6cae80a1cf53a58fab",
        "build_radio_bridge.sh",
        "stage_radio_bridge.py",
        "plat_sepolicy_and_mapping.sha256",
        "secilc",
        "test_x3_v055_esim_radio_bridge",
    ):
        assert req in wf_yml, f"Missing {req!r} in build-x3-dsu-packages.yml"

    # --- 2. SELinux generator & incremental staging helper tests ---
    sel_path = PORT_DIR / "selinux" / "generate_202504_bridge.py"
    spec = importlib.util.spec_from_file_location("gw_sel_gen_test", sel_path)
    sel_mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(sel_mod)

    base_sc = (
        "activity u:object_r:activity_service:s0\n"
        "telephony.registry u:object_r:registry_service:s0\n"
    )
    sc1 = sel_mod.patch_radio_service_contexts(base_sc)
    sc2 = sel_mod.patch_radio_service_contexts(sc1)
    assert sc1 == sc2, "patch_radio_service_contexts must be idempotent"
    assert len(sel_mod.RADIO_SERVICE_CONTEXT_ENTRIES) == 9
    sc_map = sel_mod._parse_context_map(sc1)
    radio_entries = [e for e in sel_mod.RADIO_SERVICE_CONTEXT_ENTRIES if e[0].startswith("android.hardware.radio.")]
    assert len(radio_entries) == 8
    for svc_name, ctx in sel_mod.RADIO_SERVICE_CONTEXT_ENTRIES:
        assert sc_map.get(svc_name) == ctx, f"Missing or wrong context for {svc_name}: {sc_map.get(svc_name)}"
        if svc_name.startswith("android.hardware.radio."):
            assert ctx == "u:object_r:hal_radio_service:s0"
    assert sc_map.get("android.system.suspend.ISystemSuspend/default") == "u:object_r:system_suspend_control_service:s0"

    # Conflict rejection in plat_service_contexts, vendor_service_contexts, and vendor-must-not-hide-plat
    conflict_sc = base_sc + "android.hardware.radio.sim.IRadioSim/slot1 u:object_r:default_android_service:s0\n"
    try:
        sel_mod.patch_radio_service_contexts(conflict_sc)
        raise AssertionError("Expected ValueError on conflicting plat_service_contexts entry")
    except ValueError:
        pass
    try:
        sel_mod.patch_radio_service_contexts(
            conflict_sc,
            vendor_sc_text="android.hardware.radio.sim.IRadioSim/slot1 u:object_r:hal_radio_service:s0\n",
        )
        raise AssertionError("Valid vendor entry must NEVER hide a conflicting plat_service_contexts entry")
    except ValueError:
        pass
    try:
        sel_mod.patch_radio_service_contexts(
            base_sc,
            vendor_sc_text="android.hardware.radio.config.IRadioConfig/default u:object_r:other_service:s0\n",
        )
        raise AssertionError("Expected ValueError on conflicting vendor_service_contexts entry")
    except ValueError:
        pass
    # X2 isolation: include_radio=False must NOT add any android.hardware.radio.* service entries
    x2_sc = sel_mod.patch_radio_service_contexts(base_sc, include_radio=False)
    assert "android.hardware.radio." not in x2_sc
    assert "linearmotor" in x2_sc
    # P1-16: include_suspend_service=False omits ISystemSuspend when system_suspend_control_service is absent
    no_susp_sc = sel_mod.patch_radio_service_contexts(base_sc, include_radio=True, include_suspend_service=False)
    assert "android.hardware.radio.sim.IRadioSim/slot1" in no_susp_sc
    assert "android.system.suspend.ISystemSuspend/default" not in no_susp_sc

    base_fc = "/system/bin/hw/android\\.hardware\\.nfc@1\\.2-service\\.bridge u:object_r:gw_oww251_bridge_exec:s0\n"
    fc1 = sel_mod.patch_radio_file_contexts(base_fc)
    fc2 = sel_mod.patch_radio_file_contexts(fc1)
    assert fc1 == fc2
    assert "android\\.hardware\\.radio@1\\.4-service\\.bridge" in fc1
    assert "u:object_r:gw_radio_bridge_exec:s0" in fc1

    synth_plat_cil = "\n".join(
        [
            "(typeattribute domain)",
            "(typeattribute system_file_type)",
            "(typeattribute exec_type)",
            "(typeattribute file_type)",
            "(typeattribute coredomain)",
            "(typeattribute mlstrustedsubject)",
            "(typeattribute binder_in_vendor_violators)",
            "(typeattribute hal_telephony_server)",
            "(typeattribute hal_telephony)",
            "(typeattribute halserverdomain)",
            "(type init)",
            "(type rild)",
            "(type radio)",
            "(type servicemanager)",
            "(type hwservicemanager)",
            "(type hwservicemanager_prop)",
            "(type hal_telephony_hwservice)",
            "(type hal_radio_service)",
            "(type system_suspend_control_service)",
            "(type hidl_base_hwservice)",
            "(type binder_device)",
            "(type hwbinder_device)",
        ]
    )
    parsed_types = sel_mod.extract_cil_declared_types(synth_plat_cil)
    assert isinstance(parsed_types, set) and "rild" in parsed_types and "hal_radio_service" in parsed_types
    # Comments AND declaration-free typeattributeset references must NEVER satisfy type discovery
    comment_only_cil = "; (type rild) (type radio) (type hal_radio_service) (type hal_telephony_hwservice)\n"
    assert not sel_mod.extract_cil_declared_types(comment_only_cil)
    ref_only_cil = (
        "(typeattributeset domain (rild radio))\n"
        "(typeattributeset service_manager_type (hal_radio_service))\n"
        "(typeattributeset hwservice_manager_type (hal_telephony_hwservice hidl_base_hwservice))\n"
    )
    assert not sel_mod.extract_cil_declared_types(ref_only_cil), (
        "typeattributeset references must NEVER be accepted as type declarations"
    )
    for bad_cil in (comment_only_cil, ref_only_cil):
        try:
            sel_mod.patch_existing_radio_mapping(bad_cil, plat_cil=bad_cil, require_all=True)
            raise AssertionError("Declaration-free CIL must fail require_all=True")
        except ValueError:
            pass

    radio_cil_lines = sel_mod.generate_radio_bridge_cil(parsed_types, require_all=True)
    radio_cil_text = "\n".join(radio_cil_lines)
    assert "(type gw_radio_bridge)" in radio_cil_lines
    assert "(type gw_radio_bridge_exec)" in radio_cil_lines
    assert "(allow rild hal_radio_service (service_manager (add find)))" in radio_cil_lines
    assert "(allow rild system_suspend_control_service (service_manager (find)))" in radio_cil_lines
    assert "(allow gw_radio_bridge hal_telephony_hwservice (hwservice_manager (add find)))" in radio_cil_lines
    assert "(allow gw_radio_bridge hal_radio_service (service_manager (find)))" in radio_cil_lines
    assert "(allow gw_radio_bridge rild (binder (call transfer)))" in radio_cil_lines
    assert "(allow rild gw_radio_bridge (binder (call transfer)))" in radio_cil_lines
    assert "typepermissive" not in radio_cil_text, "gw_radio_bridge and rild MUST stay enforcing"
    assert "default_android_service" not in radio_cil_text, "Must never grant default_android_service"

    base_map = (
        "; existing 202504 mapping\n"
        "(roletype object_r hal_radio_service)\n"
        "(typeattributeset service_manager_type (hal_radio_service))\n"
        "(typeattributeset hal_radio_service_202504 (hal_radio_service))\n"
        "(typeattributeset init_30_0 (init))\n"
    )
    m1 = sel_mod.patch_existing_radio_mapping(base_map, synth_plat_cil, require_all=True)
    m2 = sel_mod.patch_existing_radio_mapping(m1, synth_plat_cil, require_all=True)
    assert m1 == m2, "patch_existing_radio_mapping must be strictly idempotent"
    assert "; BEGIN GW_RADIO_BRIDGE_V1" in m1 and "; END GW_RADIO_BRIDGE_V1" in m1
    assert "(typeattributeset init_30_0 (init))" in m1

    sha_str = sel_mod.compute_plat_sepolicy_sha256(b"plat-bytes", b"map-bytes")
    assert sha_str == hashlib.sha256(b"plat-bytesmap-bytes").hexdigest() + "\n"

    # Test stage_radio_bridge.py end-to-end on synthetic mounted system image
    stage_path = x3_dir / "stage_radio_bridge.py"
    st_spec = importlib.util.spec_from_file_location("gw_stage_radio_test", stage_path)
    st_mod = importlib.util.module_from_spec(st_spec)
    st_spec.loader.exec_module(st_mod)

    mnt = tmp_path / "mnt_sys"
    (mnt / "system" / "etc" / "selinux" / "mapping").mkdir(parents=True)
    # Mirror real SM-L705F system.img layout: `(type rild)` lives in vendor_sepolicy.cil AND
    # `(type hal_radio_service)` lives in plat_pub_versioned.cil — NEITHER is in plat_sepolicy.cil!
    plat_only_cil = "\n".join(
        line
        for line in synth_plat_cil.splitlines()
        if "(type rild)" not in line and "(type hal_radio_service)" not in line
    )
    (mnt / "system" / "etc" / "selinux" / "plat_sepolicy.cil").write_text(plat_only_cil, encoding="utf-8")
    (mnt / "system" / "etc" / "selinux" / "mapping" / "202504.cil").write_text(base_map, encoding="utf-8")
    (mnt / "system" / "etc" / "selinux" / "plat_service_contexts").write_text(base_sc, encoding="utf-8")
    (mnt / "system" / "etc" / "selinux" / "plat_file_contexts").write_text(base_fc, encoding="utf-8")
    fake_bt = tmp_path / "libbluetooth.so"
    fake_bt.write_bytes(b"\x7fELFbt")
    fake_radio = tmp_path / "android.hardware.radio@1.4-service.bridge"
    fake_radio.write_bytes(b"\x7fELFradio")
    stage_dir = tmp_path / "staged"
    overlays = st_mod.stage_overlays(
        repo_root=repo_root,
        mnt_sys=mnt,
        stage_dir=stage_dir,
        libbluetooth_so=fake_bt,
        radio_bridge_bin=fake_radio,
    )
    # Reject a non-SM-L705F base mapping lacking hal_radio_service bridging when vendor_cil is omitted
    (mnt / "system" / "etc" / "selinux" / "mapping" / "202504.cil").write_text(
        "; unrelated mapping\n(typeattributeset init_30_0 (init))\n", encoding="utf-8"
    )
    try:
        st_mod.stage_overlays(
            repo_root=repo_root,
            mnt_sys=mnt,
            stage_dir=tmp_path / "staged_bad",
            libbluetooth_so=fake_bt,
            radio_bridge_bin=fake_radio,
        )
        raise AssertionError("stage_overlays must reject base 202504.cil missing hal_radio_service bridging")
    except ValueError:
        pass
    (mnt / "system" / "etc" / "selinux" / "mapping" / "202504.cil").write_text(base_map, encoding="utf-8")
    assert len(overlays) == 10
    ov_by_path = {o["path"]: o for o in overlays}
    assert set(ov_by_path.keys()) == {
        "system/lib/libbluetooth.so",
        "system/bin/gw_oww251_diag.sh",
        "system/bin/gw_pair_log_recorder.sh",
        "system/bin/hw/android.hardware.radio@1.4-service.bridge",
        "system/etc/selinux/mapping/202504.cil",
        "system/etc/selinux/plat_service_contexts",
        "system/etc/selinux/plat_file_contexts",
        "system/etc/selinux/plat_sepolicy_and_mapping.sha256",
        "system/etc/vintf/manifest/oww261_radio_bridge.xml",
        "system/etc/init/gw_oww251_port.rc",
    }
    want_sha = hashlib.sha256(
        (mnt / "system" / "etc" / "selinux" / "plat_sepolicy.cil").read_bytes()
        + (stage_dir / "202504.cil").read_bytes()
    ).hexdigest()
    assert (stage_dir / "plat_sepolicy_and_mapping.sha256").read_text(encoding="ascii").strip() == want_sha
    assert b"\r\n" not in (stage_dir / "gw_oww251_port.rc").read_bytes()
    assert b"\r\n" not in (stage_dir / "oww261_radio_bridge.xml").read_bytes()

    # --- 3. Host C++17 unit test of radio_wire.h with faithful mock AParcel ---
    cxx = shutil.which("clang++") or shutil.which("g++") or shutil.which("c++")
    if not cxx and os.name == "nt":
        for cand in (
            r"G:\data\WearOS_ClassingTimeTable\apple\.tools\Swift\Toolchains\6.4.2+NoAsserts\usr\bin\clang++.exe",
        ):
            if os.path.isfile(cand):
                cxx = cand
                break
    assert cxx, "Need a C++17 compiler (clang++/g++) to test radio_wire.h"

    cpp_src = r"""
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

/* Minimal faithful mock of libbinder_ndk AParcel (4-byte aligned cursor, bounds-checked) */
using binder_status_t = int32_t;
static constexpr binder_status_t STATUS_OK = 0;
static constexpr binder_status_t STATUS_BAD_VALUE = -22;
static constexpr binder_status_t STATUS_NOT_ENOUGH_DATA = -61;

struct AParcel {
    std::vector<uint8_t> buf;
    mutable size_t pos = 0;
};

static inline size_t align4(size_t n) { return (n + 3u) & ~size_t(3u); }

static inline int32_t AParcel_getDataPosition(const AParcel* p) {
    return static_cast<int32_t>(p->pos);
}

static inline binder_status_t AParcel_setDataPosition(const AParcel* p, int32_t pos) {
    if (pos < 0 || static_cast<size_t>(pos) > p->buf.size()) return STATUS_BAD_VALUE;
    p->pos = static_cast<size_t>(pos);
    return STATUS_OK;
}

static inline void mockWriteBytes(AParcel* p, const void* src, size_t n) {
    if (p->pos + n > p->buf.size()) p->buf.resize(p->pos + n, 0);
    if (n > 0) std::memcpy(p->buf.data() + p->pos, src, n);
    p->pos += n;
}

static inline binder_status_t mockReadBytes(const AParcel* p, void* dst, size_t n) {
    if (p->pos + n > p->buf.size()) return STATUS_NOT_ENOUGH_DATA;
    if (n > 0) std::memcpy(dst, p->buf.data() + p->pos, n);
    p->pos += n;
    return STATUS_OK;
}

static inline binder_status_t AParcel_writeInt32(AParcel* p, int32_t v) {
    mockWriteBytes(p, &v, 4);
    return STATUS_OK;
}
static inline binder_status_t AParcel_readInt32(const AParcel* p, int32_t* v) {
    return mockReadBytes(p, v, 4);
}
static inline binder_status_t AParcel_writeInt64(AParcel* p, int64_t v) {
    mockWriteBytes(p, &v, 8);
    return STATUS_OK;
}
static inline binder_status_t AParcel_readInt64(const AParcel* p, int64_t* v) {
    return mockReadBytes(p, v, 8);
}
static inline binder_status_t AParcel_writeBool(AParcel* p, bool v) {
    int32_t iv = v ? 1 : 0;
    return AParcel_writeInt32(p, iv);
}
static inline binder_status_t AParcel_readBool(const AParcel* p, bool* v) {
    int32_t iv = 0;
    binder_status_t rc = AParcel_readInt32(p, &iv);
    if (rc == STATUS_OK) *v = (iv != 0);
    return rc;
}
static inline binder_status_t AParcel_writeByte(AParcel* p, int8_t v) {
    int32_t iv = static_cast<int32_t>(v);
    return AParcel_writeInt32(p, iv);
}
static inline binder_status_t AParcel_readByte(const AParcel* p, int8_t* v) {
    int32_t iv = 0;
    binder_status_t rc = AParcel_readInt32(p, &iv);
    if (rc == STATUS_OK) *v = static_cast<int8_t>(iv);
    return rc;
}

typedef bool (*AParcel_stringAllocator)(void* stringData, int32_t length, char** buffer);
static inline binder_status_t AParcel_writeString(AParcel* p, const char* s, int32_t len) {
    if (s == nullptr || len < 0) return AParcel_writeInt32(p, -1);
    AParcel_writeInt32(p, len);
    std::vector<uint8_t> tmp(align4(static_cast<size_t>(len) + 1u), 0);
    if (len > 0) std::memcpy(tmp.data(), s, static_cast<size_t>(len));
    mockWriteBytes(p, tmp.data(), tmp.size());
    return STATUS_OK;
}
static inline binder_status_t AParcel_readString(const AParcel* p, void* data, AParcel_stringAllocator alloc) {
    int32_t len = 0;
    binder_status_t rc = AParcel_readInt32(p, &len);
    if (rc != STATUS_OK) return rc;
    if (len < 0) {
        char* buf = nullptr;
        return alloc(data, -1, &buf) ? STATUS_OK : STATUS_BAD_VALUE;
    }
    size_t padded = align4(static_cast<size_t>(len) + 1u);
    if (p->pos + padded > p->buf.size()) return STATUS_NOT_ENOUGH_DATA;
    char* buf = nullptr;
    if (!alloc(data, len + 1, &buf)) return STATUS_BAD_VALUE;
    std::memcpy(buf, p->buf.data() + p->pos, static_cast<size_t>(len) + 1u);
    p->pos += padded;
    return STATUS_OK;
}

typedef bool (*AParcel_byteArrayAllocator)(void* arrayData, int32_t length, int8_t** outBuffer);
static inline binder_status_t AParcel_writeByteArray(AParcel* p, const int8_t* arr, int32_t len) {
    if (len < 0) return AParcel_writeInt32(p, -1);
    AParcel_writeInt32(p, len);
    size_t padded = align4(static_cast<size_t>(len));
    std::vector<uint8_t> tmp(padded, 0);
    if (len > 0 && arr) std::memcpy(tmp.data(), arr, static_cast<size_t>(len));
    mockWriteBytes(p, tmp.data(), tmp.size());
    return STATUS_OK;
}
static inline binder_status_t AParcel_readByteArray(const AParcel* p, void* data, AParcel_byteArrayAllocator alloc) {
    int32_t len = 0;
    binder_status_t rc = AParcel_readInt32(p, &len);
    if (rc != STATUS_OK) return rc;
    if (len < 0) {
        int8_t* buf = nullptr;
        return alloc(data, -1, &buf) ? STATUS_OK : STATUS_BAD_VALUE;
    }
    size_t padded = align4(static_cast<size_t>(len));
    if (p->pos + padded > p->buf.size()) return STATUS_NOT_ENOUGH_DATA;
    int8_t* buf = nullptr;
    if (!alloc(data, len, &buf)) return STATUS_BAD_VALUE;
    if (len > 0) std::memcpy(buf, p->buf.data() + p->pos, static_cast<size_t>(len));
    p->pos += padded;
    return STATUS_OK;
}

#define GW_RADIO_HOST_TEST 1
#include "radio_wire.h"

using namespace gw::radio;

int main() {
    /* 1. ACK routing & response/indication normalization */
    assert(!responseNeedsAidlAck(kRespSolicited));
    assert(!responseNeedsAidlAck(kRespSolicitedAck));
    assert(responseNeedsAidlAck(kRespSolicitedAckExp));
    assert(normalizeResponseTypeForHidl(kRespSolicitedAckExp) == kRespSolicited);
    assert(normalizeResponseTypeForHidl(kRespSolicitedAck) == kRespSolicitedAck);
    assert(!indicationNeedsAidlAck(kIndUnsolicited));
    assert(indicationNeedsAidlAck(kIndUnsolicitedAckExp));
    assert(normalizeIndicationTypeForHidl(kIndUnsolicitedAckExp) == kIndUnsolicited);

    /* 2. RadioResponseInfo roundtrip */
    {
        AParcel p;
        WireResponseInfo in{kRespSolicitedAckExp, 42, kErrNone};
        assert(parcel::writeResponseInfo(&p, in) == STATUS_OK);
        p.pos = 0;
        WireResponseInfo out{};
        assert(parcel::readResponseInfo(&p, &out) == STATUS_OK);
        assert(out.type == kRespSolicitedAckExp && out.serial == 42 && out.error == kErrNone);
    }

    /* 3. CardStatus with EID, USIM app, SlotPortMapping, AND trailing unknown V3 fields */
    {
        AParcel p;
        parcel::ParcelableWriter cw;
        assert(cw.begin(&p, true) == STATUS_OK);
        AParcel_writeInt32(&p, 1); /* CARDSTATE_PRESENT */
        AParcel_writeInt32(&p, 0); /* universalPinState */
        AParcel_writeInt32(&p, 0); /* gsmUmtsAppIndex */
        AParcel_writeInt32(&p, -1);
        AParcel_writeInt32(&p, -1);
        AParcel_writeInt32(&p, 1); /* 1 app */
        {
            parcel::ParcelableWriter aw;
            assert(aw.begin(&p, true) == STATUS_OK);
            AParcel_writeInt32(&p, 2); /* APPTYPE_USIM */
            AParcel_writeInt32(&p, 5); /* APPSTATE_READY */
            AParcel_writeInt32(&p, 0);
            parcel::writeString(&p, "A0000000871002");
            parcel::writeString(&p, "CMCC");
            AParcel_writeBool(&p, false);
            AParcel_writeInt32(&p, 3);
            AParcel_writeInt32(&p, 0);
            assert(aw.finish() == STATUS_OK);
        }
        parcel::writeString(&p, "3B9F9680");
        parcel::writeString(&p, "89860012345678901234");
        parcel::writeString(&p, "89049032005008882600012345678901");
        assert(parcel::writeSlotPortMapping(&p, WireSlotPortMapping{0, 1}) == STATUS_OK);
        AParcel_writeInt32(&p, 0); /* supportedMepMode = NONE */
        AParcel_writeInt32(&p, 0x12345678); /* future trailing field must be skipped cleanly */
        assert(cw.finish() == STATUS_OK);
        AParcel_writeInt32(&p, 0x7777); /* sentinel after CardStatus */

        p.pos = 0;
        WireCardStatus cs{};
        assert(parcel::readCardStatus(&p, &cs) == STATUS_OK);
        assert(cs.cardState == 1);
        assert(cs.applications.size() == 1);
        assert(cs.applications[0].aidPtr == "A0000000871002");
        assert(cs.applications[0].appLabelPtr == "CMCC");
        assert(cs.eid == "89049032005008882600012345678901");
        assert(cs.slotMap.physicalSlotId == 0 && cs.slotMap.portId == 1);
        int32_t sentinel = 0;
        assert(AParcel_readInt32(&p, &sentinel) == STATUS_OK && sentinel == 0x7777);
    }

    /* 4. CardStatus malformed/truncated and oversized apps array rejection */
    {
        AParcel p;
        AParcel_writeInt32(&p, 1); /* presence */
        AParcel_writeInt32(&p, 2); /* invalid size < 4 */
        p.pos = 0;
        WireCardStatus cs{};
        assert(parcel::readCardStatus(&p, &cs) == STATUS_BAD_VALUE);

        AParcel p2;
        parcel::ParcelableWriter cw;
        cw.begin(&p2, true);
        AParcel_writeInt32(&p2, 1);
        AParcel_writeInt32(&p2, 0);
        AParcel_writeInt32(&p2, -1);
        AParcel_writeInt32(&p2, -1);
        AParcel_writeInt32(&p2, -1);
        AParcel_writeInt32(&p2, kMaxParcelApps + 1);
        cw.finish();
        p2.pos = 0;
        assert(parcel::readCardStatus(&p2, &cs) == STATUS_BAD_VALUE);
    }

    /* 5. SimSlotStatus flattening & buildSlotPortMappings (active port preservation + MEP rejection) */
    {
        WireSimSlotStatus s0{};
        s0.cardState = 1;
        s0.atr = "3B9F";
        s0.eid = "89049032005008882600012345678901";
        s0.portInfo.push_back(WireSimPortInfo{"", -1, false});
        s0.portInfo.push_back(WireSimPortInfo{"898600", 0, true});
        ResolvedSlotView rv = flattenSimSlotStatus(s0);
        assert(rv.slotState == 1 && rv.activePortId == 1 && rv.iccid == "898600" && rv.eid == s0.eid);

        std::vector<WireSlotPortMapping> maps;
        assert(buildSlotPortMappings({0}, {s0}, &maps));
        assert(maps.size() == 1 && maps[0].physicalSlotId == 0 && maps[0].portId == 1);

        /* Ambiguous MEP: 2 active ports on same physical slot must be rejected */
        WireSimSlotStatus mep = s0;
        mep.portInfo[0].portActive = true;
        assert(!buildSlotPortMappings({0}, {mep}, &maps));
        /* Empty cache, out-of-range physical slot, and duplicate mappings must be rejected */
        assert(!buildSlotPortMappings({0}, {}, &maps));
        assert(!buildSlotPortMappings({2}, {s0}, &maps));
        assert(!buildSlotPortMappings({0, 0}, {s0}, &maps));

        /* P1-07: MEP_A1 (1) & MEP_A2 (2) shift portInfo index 0 -> HAL portId 1 (port 0 is ISD-R),
         * whereas NONE (0) & MEP_B (3) keep portId == portIndex. */
        WireSimSlotStatus mepA1{};
        mepA1.cardState = 1;
        mepA1.supportedMepMode = 1; /* MEP_A1 */
        mepA1.portInfo.push_back(WireSimPortInfo{"8986011111", 0, true});
        assert(portIndexToHalPortId(1, 0) == 1 && portIndexToHalPortId(2, 0) == 1);
        assert(portIndexToHalPortId(0, 0) == 0 && portIndexToHalPortId(3, 0) == 0);
        assert(flattenSimSlotStatus(mepA1).activePortId == 1);
        assert(buildSlotPortMappings({0}, {mepA1}, &maps) && maps.size() == 1 && maps[0].portId == 1);
        WireSimSlotStatus mepA2 = mepA1;
        mepA2.supportedMepMode = 2; /* MEP_A2 */
        assert(buildSlotPortMappings({0}, {mepA2}, &maps) && maps.size() == 1 && maps[0].portId == 1);
        WireSimSlotStatus mepB = mepA1;
        mepB.supportedMepMode = 3; /* MEP_B */
        assert(buildSlotPortMappings({0}, {mepB}, &maps) && maps.size() == 1 && maps[0].portId == 0);
    }

    /* 6. SimApdu (isEs10=false) & IccIo / IccIoResult */
    {
        AParcel p;
        WireSimApdu apdu{3, 0x80, 0xE2, 0x91, 0x00, 0x06, "BF3E035C015A", false};
        assert(parcel::writeSimApdu(&p, apdu) == STATUS_OK);
        p.pos = 0;
        parcel::ParcelableReader r;
        assert(r.begin(&p, true) == STATUS_OK && r.present);
        int32_t sid, cla, ins, p1, p2, p3;
        std::string data;
        bool isEs10 = true;
        assert(AParcel_readInt32(&p, &sid) == STATUS_OK && sid == 3);
        assert(AParcel_readInt32(&p, &cla) == STATUS_OK && cla == 0x80);
        assert(AParcel_readInt32(&p, &ins) == STATUS_OK && ins == 0xE2);
        assert(AParcel_readInt32(&p, &p1) == STATUS_OK && p1 == 0x91);
        assert(AParcel_readInt32(&p, &p2) == STATUS_OK && p2 == 0x00);
        assert(AParcel_readInt32(&p, &p3) == STATUS_OK && p3 == 0x06);
        assert(parcel::readString(&p, &data) == STATUS_OK && data == "BF3E035C015A");
        assert(AParcel_readBool(&p, &isEs10) == STATUS_OK && isEs10 == false);
        assert(r.finish() == STATUS_OK);
    }

    /* 7. RegStateResult + CellIdentity AIDL union (NO outer size wrapper on union!) */
    {
        AParcel p;
        parcel::ParcelableWriter rw;
        assert(rw.begin(&p, true) == STATUS_OK);
        AParcel_writeInt32(&p, 1); /* HOME */
        AParcel_writeInt32(&p, 14); /* LTE */
        AParcel_writeInt32(&p, 0);
        /* CellIdentity union: presence=1, tag=5 (LTE), NO outer size wrapper! */
        AParcel_writeInt32(&p, 1);
        AParcel_writeInt32(&p, 5);
        {
            parcel::ParcelableWriter lw;
            assert(lw.begin(&p, true) == STATUS_OK);
            parcel::writeString(&p, "460");
            parcel::writeString(&p, "00");
            AParcel_writeInt32(&p, 123456); /* ci */
            AParcel_writeInt32(&p, 42);     /* pci */
            AParcel_writeInt32(&p, 9876);   /* tac */
            AParcel_writeInt32(&p, 38400);  /* earfcn */
            {
                parcel::ParcelableWriter ow;
                assert(ow.begin(&p, true) == STATUS_OK);
                parcel::writeString(&p, "China Mobile");
                parcel::writeString(&p, "CMCC");
                parcel::writeString(&p, "46000");
                AParcel_writeInt32(&p, 2);
                assert(ow.finish() == STATUS_OK);
            }
            AParcel_writeInt32(&p, 20000); /* bandwidth */
            assert(lw.finish() == STATUS_OK);
        }
        parcel::writeString(&p, "46000");
        /* trailing accessTechnologySpecificInfo union: tag=2 (eutranInfo: LteVopsInfo + NrIndicators) */
        AParcel_writeInt32(&p, 1); /* union non-null */
        AParcel_writeInt32(&p, 2); /* tag=2 eutranInfo */
        {
            parcel::ParcelableWriter eu;
            assert(eu.begin(&p, true) == STATUS_OK);
            {
                parcel::ParcelableWriter vp;
                assert(vp.begin(&p, true) == STATUS_OK);
                AParcel_writeBool(&p, true);  /* isVopsSupported */
                AParcel_writeBool(&p, false); /* isEmcBearerSupported */
                assert(vp.finish() == STATUS_OK);
            }
            {
                parcel::ParcelableWriter nr;
                assert(nr.begin(&p, true) == STATUS_OK);
                AParcel_writeBool(&p, true);  /* isEndcAvailable */
                AParcel_writeBool(&p, false); /* isDcNrRestricted */
                AParcel_writeBool(&p, true);  /* isNrAvailable */
                assert(nr.finish() == STATUS_OK);
            }
            assert(eu.finish() == STATUS_OK);
        }
        assert(rw.finish() == STATUS_OK);

        p.pos = 0;
        WireRegStateResult reg{};
        assert(parcel::readRegStateResult(&p, &reg) == STATUS_OK);
        assert(reg.regState == 1 && reg.rat == 14 && reg.registeredPlmn == "46000");
        assert(reg.cellIdentity.tag == 5);
        assert(reg.cellIdentity.mcc == "460" && reg.cellIdentity.mnc == "00");
        assert(reg.cellIdentity.ci == 123456 && reg.cellIdentity.pci == 42 && reg.cellIdentity.tac == 9876);
        assert(reg.cellIdentity.opNames.alphaShort == "CMCC" && reg.cellIdentity.bandwidth == 20000);
        assert(reg.hasEutranInfo && reg.isVopsSupported && !reg.isEmcBearerSupported);
        assert(reg.isEndcAvailable && !reg.isDcNrRestricted && reg.isNrAvailable);
    }

    /* 8. DataProfileInfo MUST write non-null TrafficDescriptor (with @nullable dnn=null, osAppId=null) */
    {
        AParcel p;
        WireDataProfileInfo dp{};
        dp.profileId = 0;
        dp.apn = "cmnet";
        dp.protocol = 2;
        dp.roamingProtocol = 2;
        dp.enabled = true;
        dp.mtuV4 = 1500;
        assert(parcel::writeDataProfileInfo(&p, dp) == STATUS_OK);
        p.pos = 0;
        parcel::ParcelableReader r;
        assert(r.begin(&p, true) == STATUS_OK && r.present);
        int32_t tmp32;
        bool tmpb;
        std::string tmps;
        AParcel_readInt32(&p, &tmp32); assert(tmp32 == 0);
        parcel::readString(&p, &tmps); assert(tmps == "cmnet");
        AParcel_readInt32(&p, &tmp32); AParcel_readInt32(&p, &tmp32); AParcel_readInt32(&p, &tmp32);
        parcel::readString(&p, &tmps); parcel::readString(&p, &tmps);
        AParcel_readInt32(&p, &tmp32); AParcel_readInt32(&p, &tmp32); AParcel_readInt32(&p, &tmp32); AParcel_readInt32(&p, &tmp32);
        AParcel_readBool(&p, &tmpb); assert(tmpb == true);
        AParcel_readInt32(&p, &tmp32); AParcel_readInt32(&p, &tmp32);
        AParcel_readInt32(&p, &tmp32); assert(tmp32 == 1500);
        AParcel_readInt32(&p, &tmp32);
        AParcel_readBool(&p, &tmpb); AParcel_readBool(&p, &tmpb); AParcel_readBool(&p, &tmpb);
        /* Verify non-null TrafficDescriptor */
        parcel::ParcelableReader td;
        assert(td.begin(&p, true) == STATUS_OK && td.present == true);
        int32_t dnnLen = 0, osAppIdPres = 1;
        assert(AParcel_readInt32(&p, &dnnLen) == STATUS_OK && dnnLen == -1);
        assert(AParcel_readInt32(&p, &osAppIdPres) == STATUS_OK && osAppIdPres == 0);
        assert(td.finish() == STATUS_OK);
        assert(r.finish() == STATUS_OK);
    }

    /* 9. RequestTracker: isolation, exact-once take, vendorGen staleness, timeout, domain death */
    {
        RequestTracker rt;
        int32_t s1 = 0, s2 = 0, s3 = 0;
        assert(rt.insert(RadioDomain::Sim, 100, RequestKind::SimGetIccCardStatus, 1, 10, 1000, 5000, &s1));
        assert(rt.insert(RadioDomain::Config, 100, RequestKind::CfgGetSimSlotsStatus, 1, 20, 1000, 2000, &s2));
        assert(rt.insert(RadioDomain::Sim, 101, RequestKind::SimIccOpenLogicalChannel, 1, 10, 1000, 10000, &s3));
        assert(rt.size() == 3);

        PendingRequest peeked{};
        assert(rt.peek(RadioDomain::Sim, s1, 10, &peeked) && peeked.frameworkSerial == 100);
        assert(!rt.peek(RadioDomain::Sim, s1, 11, &peeked)); /* wrong vendorGen */

        /* P1-02: Mismatched vendorGen in take() MUST NOT erase the live generation's request! */
        PendingRequest taken{};
        assert(!rt.take(RadioDomain::Sim, s1, 11, &taken));
        assert(rt.take(RadioDomain::Sim, s1, 10, &taken) && taken.frameworkSerial == 100);
        assert(!rt.take(RadioDomain::Sim, s1, 10, &taken)); /* exact-once */

        /* Timeout expiry: s2 expires at 3000, s3 expires at 11000 */
        auto expired = rt.takeExpired(3500);
        assert(expired.size() == 1 && expired[0].domain == RadioDomain::Config && expired[0].vendorSerial == s2);

        /* P1-01: Domain-generation-scoped death cleanup leaves newer generation intact */
        int32_t s4 = 0;
        assert(rt.insert(RadioDomain::Sim, 102, RequestKind::SimGetIccCardStatus, 1, 11, 1000, 10000, &s4));
        auto simDead10 = rt.takeAllForDomainGen(RadioDomain::Sim, 10);
        assert(simDead10.size() == 1 && simDead10[0].vendorSerial == s3);
        assert(rt.size() == 1); /* gen 11 s4 survived! */
        auto simDead11 = rt.takeAllForDomainGen(RadioDomain::Sim, 11);
        assert(simDead11.size() == 1 && simDead11[0].vendorSerial == s4);
        assert(rt.size() == 0);

        /* P1-03: OrphanOpenTracker & P0-03 expectedResponseTx & P1-08 normalizeRadioErrorForHidl14 */
        OrphanOpenTracker ot;
        ot.record(10, 77, 1000);
        assert(ot.size() == 1);
        assert(!ot.consume(11, 77));
        assert(ot.consume(10, 77));
        assert(!ot.consume(10, 77));
        ot.record(10, 78, 1000);
        ot.record(11, 79, 1000);
        ot.clearGeneration(10);
        assert(ot.size() == 1 && ot.consume(11, 79));
        assert(expectedResponseTx(RequestKind::SimIccOpenLogicalChannel) == gw::radio::v2::SimResp::k_iccOpenLogicalChannelResponse);
        assert(expectedResponseTx(RequestKind::CfgGetSimSlotsStatus) == gw::radio::v2::ConfigResp::k_getSimSlotsStatusResponse);
        assert(normalizeRadioErrorForHidl14(67) == kErrOpNotAllowedDuringVoiceCall);
        assert(normalizeRadioErrorForHidl14(68) == kErrOperationNotAllowed);
        assert(normalizeRadioErrorForHidl14(70) == kErrModemErr);
        assert(normalizeRadioErrorForHidl14(17) == kErrNoSuchElement);
        assert(normalizeRadioErrorForHidl14(501) == 501);
        assert(normalizeRadioErrorForHidl14(999) == kErrGenericFailure);
    }

    /* 10. PhoneCapability (byte fields + byte[] logicalModemIds) & SetupDataCallResult (int64 + LinkAddress[]) */
    {
        AParcel p;
        parcel::ParcelableWriter pw;
        assert(pw.begin(&p, true) == STATUS_OK);
        AParcel_writeByte(&p, 1); /* maxActiveData */
        AParcel_writeByte(&p, 1); /* maxActiveInternetData */
        AParcel_writeBool(&p, true);
        int8_t modems[1] = {0};
        AParcel_writeByteArray(&p, modems, 1);
        assert(pw.finish() == STATUS_OK);
        p.pos = 0;
        WirePhoneCapability cap{};
        assert(parcel::readPhoneCapability(&p, &cap) == STATUS_OK);
        assert(cap.maxActiveData == 1 && cap.maxActiveInternetData == 1);
        assert(cap.isInternetLingeringSupported && cap.logicalModemIds.size() == 1 && cap.logicalModemIds[0] == 0);

        AParcel p2;
        parcel::ParcelableWriter dw;
        assert(dw.begin(&p2, true) == STATUS_OK);
        AParcel_writeInt32(&p2, 0);        /* cause = NONE */
        AParcel_writeInt64(&p2, -1);       /* suggestedRetryTime */
        AParcel_writeInt32(&p2, 1);        /* cid */
        AParcel_writeInt32(&p2, 2);        /* active = ACTIVE */
        AParcel_writeInt32(&p2, 2);        /* type = IPV4V6 */
        parcel::writeString(&p2, "rmnet0");
        AParcel_writeInt32(&p2, 1);        /* 1 LinkAddress */
        {
            parcel::ParcelableWriter law;
            assert(law.begin(&p2, true) == STATUS_OK);
            parcel::writeString(&p2, "10.0.0.2/24");
            AParcel_writeInt32(&p2, 0);
            AParcel_writeInt64(&p2, -1);
            AParcel_writeInt64(&p2, -1);
            assert(law.finish() == STATUS_OK);
        }
        AParcel_writeInt32(&p2, 1); parcel::writeString(&p2, "8.8.8.8");
        AParcel_writeInt32(&p2, 1); parcel::writeString(&p2, "10.0.0.1");
        AParcel_writeInt32(&p2, 0);
        AParcel_writeInt32(&p2, 1440);
        AParcel_writeInt32(&p2, 1440);
        assert(dw.finish() == STATUS_OK);
        p2.pos = 0;
        WireSetupDataCallResult dcr{};
        assert(parcel::readSetupDataCallResult(&p2, &dcr) == STATUS_OK);
        assert(dcr.cid == 1 && dcr.active == 2 && dcr.ifname == "rmnet0");
        assert(dcr.addresses.size() == 1 && dcr.addresses[0] == "10.0.0.2/24");
        assert(dcr.dnses.size() == 1 && dcr.dnses[0] == "8.8.8.8");
        assert(dcr.mtuV4 == 1440 && dcr.mtuV6 == 1440);
    }

    /* 11. Canonical PreferredNetworkType <-> RAF roundtrip across all 23 modes (0..22) */
    for (int32_t nw = 0; nw <= 22; ++nw) {
        int32_t expected = (nw == 3) ? 0 : nw; /* GSM_WCDMA_AUTO aliases GSM_WCDMA in RAF bitmask */
        assert(rafBitmapToPreferredNetworkType(preferredNetworkTypeToRafBitmap(nw)) == expected);
    }

    /* 12. P0-01 compile+runtime guarantee: EVERY tracked RequestKind maps to a non-zero AIDL V2 response tx */
    {
        assert(expectedResponseTx(RequestKind::GenericVoid) == 0u);
        for (uint16_t k = static_cast<uint16_t>(RequestKind::CfgGetSimSlotsStatus);
             k <= static_cast<uint16_t>(RequestKind::MsgDeleteSmsOnSim); ++k) {
            assert(expectedResponseTx(static_cast<RequestKind>(k)) != 0u);
        }
        assert(expectedResponseTx(RequestKind::NetGetDataRegState) == gw::radio::v2::NetResp::k_getDataRegistrationStateResponse);
        assert(expectedResponseTx(RequestKind::VoiceHangup) == gw::radio::v2::VoiceResp::k_hangupConnectionResponse);
        assert(expectedResponseTx(RequestKind::MsgSendSms) == gw::radio::v2::MsgResp::k_sendSmsResponse);
    }

    /* 13. P1-15: Nested parcelable parentEnd overflow rejection */
    {
        AParcel p;
        parcel::ParcelableWriter cw;
        assert(cw.begin(&p, true) == STATUS_OK);
        AParcel_writeInt32(&p, 1); /* cardState */
        AParcel_writeInt32(&p, 0); /* universalPinState */
        AParcel_writeInt32(&p, 0);
        AParcel_writeInt32(&p, -1);
        AParcel_writeInt32(&p, -1);
        AParcel_writeInt32(&p, 1); /* 1 app */
        /* Malicious nested AppStatus claiming size 2048 bytes (way beyond CardStatus parentEnd) */
        AParcel_writeInt32(&p, 1);    /* presence */
        AParcel_writeInt32(&p, 2048); /* nested size > parentEnd */
        AParcel_writeInt32(&p, 0);
        assert(cw.finish() == STATUS_OK);
        /* Append padding so underlying buffer is large enough that only parentEnd catches it */
        for (int i = 0; i < 600; ++i) AParcel_writeInt32(&p, 0);
        p.pos = 0;
        WireCardStatus cs{};
        assert(parcel::readCardStatus(&p, &cs) == STATUS_BAD_VALUE);
    }

    /* 14. P2-01: RequestTracker saturation & non-colliding re-insertion */
    {
        RequestTracker rt;
        std::vector<int32_t> serials;
        for (size_t i = 0; i < RequestTracker::kMaxPending; ++i) {
            int32_t vs = 0;
            assert(rt.insert(RadioDomain::Sim, static_cast<int32_t>(i), RequestKind::SimGetIccCardStatus, 1, 1, 100, 5000, &vs));
            serials.push_back(vs);
        }
        int32_t overflow = 0;
        assert(!rt.insert(RadioDomain::Sim, 999, RequestKind::SimGetIccCardStatus, 1, 1, 100, 5000, &overflow));
        PendingRequest popped{};
        assert(rt.take(RadioDomain::Sim, serials[0], 1, &popped) && popped.frameworkSerial == 0);
        int32_t reused = 0;
        assert(rt.insert(RadioDomain::Sim, 1000, RequestKind::SimGetIccCardStatus, 1, 1, 100, 5000, &reused));
        assert(rt.size() == RequestTracker::kMaxPending);
    }

    /* 15. P2-02 & P2-03: WireCall UusInfo + Dial UusInfo + CdmaSignalInfoRecord roundtrip */
    {
        AParcel p;
        std::vector<WireUusInfo> dialUus = {{1, 4, "HELLO_UUS"}};
        assert(parcel::writeDial(&p, "+8613800138000", 0, dialUus) == STATUS_OK);
        p.pos = 0;
        parcel::ParcelableReader dr;
        assert(dr.begin(&p, true) == STATUS_OK && dr.present);
        std::string addr; int32_t clir = -1, ucnt = 0;
        assert(parcel::readString(&p, &addr) == STATUS_OK && addr == "+8613800138000");
        assert(AParcel_readInt32(&p, &clir) == STATUS_OK && clir == 0);
        assert(AParcel_readInt32(&p, &ucnt) == STATUS_OK && ucnt == 1);
        WireUusInfo uout{};
        assert(parcel::readUusInfo(&p, &uout, dr.endPos) == STATUS_OK);
        assert(uout.uusType == 1 && uout.uusDcs == 4 && uout.uusData == "HELLO_UUS");
        assert(dr.finish() == STATUS_OK);

        AParcel pc;
        parcel::ParcelableWriter cw;
        assert(cw.begin(&pc, true) == STATUS_OK);
        AParcel_writeInt32(&pc, 0); /* ACTIVE */
        AParcel_writeInt32(&pc, 1); /* index */
        AParcel_writeInt32(&pc, 145); /* toa */
        AParcel_writeBool(&pc, false);
        AParcel_writeBool(&pc, true);
        AParcel_writeByte(&pc, 0);
        AParcel_writeBool(&pc, true);
        AParcel_writeBool(&pc, false);
        parcel::writeString(&pc, "+8610086");
        AParcel_writeInt32(&pc, 0);
        parcel::writeString(&pc, "CMCC");
        AParcel_writeInt32(&pc, 0);
        AParcel_writeInt32(&pc, 1);
        assert(parcel::writeUusInfo(&pc, WireUusInfo{2, 4, "RING_UUS"}) == STATUS_OK);
        AParcel_writeInt32(&pc, 1); /* audioQuality */
        assert(cw.finish() == STATUS_OK);
        pc.pos = 0;
        WireCall callOut{};
        assert(parcel::readCall(&pc, &callOut) == STATUS_OK);
        assert(callOut.number == "+8610086" && callOut.uusInfo.size() == 1 && callOut.uusInfo[0].uusData == "RING_UUS");

        AParcel pr;
        parcel::ParcelableWriter rw;
        assert(rw.begin(&pr, true) == STATUS_OK);
        AParcel_writeBool(&pr, true);
        AParcel_writeByte(&pr, 2);
        AParcel_writeByte(&pr, 1);
        AParcel_writeByte(&pr, 3);
        assert(rw.finish() == STATUS_OK);
        pr.pos = 0;
        WireCdmaSignalInfoRecord rec{};
        assert(parcel::readCdmaSignalInfoRecord(&pr, &rec) == STATUS_OK);
        assert(rec.isPresent && rec.signalType == 2 && rec.alertPitch == 1 && rec.signal == 3);
    }

    /* 16. Atomic RequestTracker::takeExpired -> OrphanOpenTracker transfer & MEP-A1/A2 port offset */
    {
        RequestTracker rt;
        OrphanOpenTracker ot;
        int32_t openSer = 0, cardSer = 0;
        assert(rt.insert(RadioDomain::Sim, 501, RequestKind::SimIccOpenLogicalChannel, 1, 7, 1000, 500, &openSer));
        assert(rt.insert(RadioDomain::Sim, 502, RequestKind::SimGetIccCardStatus, 1, 7, 1000, 500, &cardSer));
        auto exp = rt.takeExpired(1600, &ot);
        assert(exp.size() == 2 && rt.size() == 0);
        assert(ot.size() == 1);
        assert(ot.consume(7, openSer));
        assert(!ot.consume(7, cardSer));

        assert(portIndexToHalPortId(0, 0) == 0); /* NONE */
        assert(portIndexToHalPortId(1, 0) == 1); /* MEP_A1: 1-based */
        assert(portIndexToHalPortId(2, 1) == 2); /* MEP_A2: 1-based */
        assert(portIndexToHalPortId(3, 0) == 0); /* MEP_B: 0-based */

        WireSimSlotStatus mepA1{};
        mepA1.cardState = 1;
        mepA1.supportedMepMode = 1; /* MEP_A1 */
        mepA1.portInfo.push_back(WireSimPortInfo{"898600", 0, true});
        ResolvedSlotView rvA1 = flattenSimSlotStatus(mepA1);
        assert(rvA1.activePortId == 1);
        std::vector<WireSlotPortMapping> mapsA1;
        assert(buildSlotPortMappings({0}, {mepA1}, &mapsA1));
        assert(mapsA1.size() == 1 && mapsA1[0].physicalSlotId == 0 && mapsA1[0].portId == 1);
    }

    std::puts("PASS_V055_ESIM_RADIO_BRIDGE");
    return 0;
}
"""
    cpp_file = tmp_path / "test_v055_radio_wire.cpp"
    exe_file = tmp_path / ("test_v055_radio_wire.exe" if os.name == "nt" else "test_v055_radio_wire")
    cpp_file.write_text(cpp_src, encoding="utf-8")
    comp = subprocess.run(
        [cxx, "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror", f"-I{radio_dir}", str(cpp_file), "-o", str(exe_file)],
        capture_output=True,
        text=True,
    )
    assert comp.returncode == 0, f"C++17 compile failed:\n{comp.stderr}"
    run = subprocess.run([str(exe_file)], capture_output=True, text=True)
    assert run.returncode == 0 and "PASS_V055_ESIM_RADIO_BRIDGE" in run.stdout, f"Run failed:\n{run.stderr}\n{run.stdout}"

