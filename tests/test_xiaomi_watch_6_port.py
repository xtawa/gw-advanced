#!/usr/bin/env python3
"""Offline unit tests for Xiaomi Watch 6 CN (lingxi, HyperOS 4.0 / Android 15) -> SM-L705F DSU pipeline."""

from __future__ import annotations

import hashlib
import importlib.util
import json
import os
import subprocess
import sys
import unittest
import xml.etree.ElementTree as ET
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parent.parent
LX_DIR = REPO_ROOT / "porting" / "xiaomi-watch-6-cn"
COMMON_DIR = REPO_ROOT / "porting" / "common"


def _load_module(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, str(path))
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    sys.modules[name] = mod
    spec.loader.exec_module(mod)
    return mod


class TestXiaomiWatch6PreAdapt(unittest.TestCase):
    def _load_cfg(self) -> dict:
        return json.loads((LX_DIR / "preadapt_config.json").read_text(encoding="utf-8"))

    def test_config_safety_and_sm_l705f_invariants(self) -> None:
        cfg = self._load_cfg()
        sys_cfg = cfg["partitions"]["system"]
        sext_cfg = cfg["partitions"]["system_ext"]
        prod_cfg = cfg["partitions"]["product"]

        # 1. Root mountpoints + Samsung SELinux labels + /cache real dir (not broken symlink)
        self.assertIn("cache", sys_cfg["delete_paths"])
        added_dirs = {d["path"]: d for d in sys_cfg["add_dirs"]}
        for req, label in (
            ("cache", "u:object_r:cache_file:s0"),
            ("efs", "u:object_r:efs_file:s0"),
            ("omr", "u:object_r:omr_file:s0"),
            ("optics", "u:object_r:vendor_file:s0"),
            ("prism", "u:object_r:system_file:s0"),
            ("mi_ext/etc", "u:object_r:system_file:s0"),
        ):
            self.assertIn(req, added_dirs, f"Missing SM-L705F dir /{req}")
            self.assertEqual(added_dirs[req]["selinux"], label)
        self.assertEqual((added_dirs["cache"]["uid"], added_dirs["cache"]["gid"]), (1000, 2001))

        # 2. NEVER set ro.debuggable=1 (triggers init.s5e5535.rc kgdboc hang on ttyFIQ1)
        for pname, pcfg in cfg["partitions"].items():
            for bp, patch in pcfg.get("prop_patches", {}).items():
                self.assertNotEqual(
                    patch.get("set_keys", {}).get("ro.debuggable"),
                    "1",
                    f"ro.debuggable=1 forbidden on SM-L705F ({pname}:{bp})",
                )

        # 3. Critical system/build.prop fixes
        sys_bp = sys_cfg["prop_patches"]["system/build.prop"]
        for rem in ("persist.sys.force_sw_gles", "logd.logpersistd", "rild.libpath", "qcom.hw.aac.encoder", "vendor.mm.enable.qcom_parser"):
            self.assertIn(rem, sys_bp["remove_keys"])
        sk = sys_bp["set_keys"]
        self.assertEqual(sk["media.settings.xml"], "/vendor/etc/media_profiles_V1_0.xml")
        self.assertEqual(sk["ro.debuggable"], "0")
        self.assertEqual(sk["ro.adb.secure"], "0")
        self.assertEqual(sk["ro.logd.kernel"], "false")
        self.assertEqual(sk["ro.product.property_source_order"], "product,system_ext,system,odm,vendor")
        self.assertEqual(sk["config.enable_display_offload"], "1")
        self.assertEqual(sk["persist.miwear.config.enable_displayoffload"], "0")
        self.assertEqual(sk["persist.miwear.config.enable_watchface_offload"], "0")
        self.assertEqual(sk["ro.miwear.config.dis_watchoffload_list"], "lingxi;lingxilte;miproduct")
        self.assertEqual(sk["persist.miwear.debug.skip_home_offload"], "1")
        self.assertEqual(sk["persist.miwear.config.cpc_ready"], "1")
        self.assertEqual(sk["persist.bluetooth.a2dp_offload.disabled"], "true")
        self.assertEqual(sk["ro.bt.bdaddr_path"], "/dev/null")
        self.assertEqual(sk["ro.khungtask.enable"], "false")
        self.assertEqual(sk["service.adb.tcp.port"], "5555")
        self.assertEqual(sk["ro.mi.os.version.name"], "OS4.0")
        self.assertEqual(sk["ro.boot.boardid"], "11")
        self.assertEqual(sk["ro.surface_flinger.supports_background_blur"], "1")
        self.assertEqual(sk["qemu.sf.lcd_density"], "320")
        self.assertEqual(sk["ro.config.density_override"], "320")
        self.assertEqual(sk["persist.sys.timezone"], "Asia/Shanghai")
        self.assertEqual(sk["ro.config.alarm_alert"], "Sunrise.mp3")
        self.assertEqual(sk["ro.config.ringtone"], "MiRemix.ogg")

        # 4. LLNDK & VINTF shims + SELinux 202504 + AOSP Fluoride BT APEX + SM-L705F overlays
        sys_files = {f["path"]: f for f in sys_cfg["add_files"]}
        for req in (
            "system/apex/com.android.btservices.apex",
            "system/framework/services.jar",
            "system/lib/libbinder_ndk.so",
            "system/lib/libbinder_nd0.so",
            "system/lib/libvintfxml.so",
            "system/lib/libvintf.so",
            "system/etc/init/gw_l705f_port.rc",
            "system/etc/init/logd.rc",
            "system/etc/init/init.system_common.rc",
            "system/bin/gw_hyperos_bootlog.sh",
            "system/usr/keylayout/gpio_keys.kl",
            "system/usr/keylayout/s2mpw05-power-keys.kl",
            "system/usr/idc/sec_touchscreen.idc",
            "system/usr/idc/detent_bezel.idc",
            "system/etc/audio_policy_configuration_a2dp_offload_disabled.xml",
            "system/etc/selinux/mapping/202504.cil",
            "system/etc/selinux/plat_sepolicy_and_mapping.sha256",
            "system/etc/selinux/plat_file_contexts",
            "system/etc/selinux/plat_service_contexts",
            "system/etc/selinux/plat_property_contexts",
            "system/etc/selinux/plat_mac_permissions.xml",
            "system/etc/selinux/vendor_mac_permissions_l705f.xml",
            "mi_ext/etc/build.prop",
        ):
            self.assertIn(req, sys_files, f"Missing system overlay: {req}")
        self.assertEqual(
            sys_files["system/bin/gw_hyperos_bootlog.sh"]["selinux"],
            "u:object_r:gw_hyperos_bootlog_exec:s0",
        )
        self.assertEqual(
            sys_files["system/etc/selinux/plat_service_contexts"]["selinux"],
            "u:object_r:service_contexts_file:s0",
        )
        self.assertEqual(
            sys_files["system/etc/selinux/plat_property_contexts"]["selinux"],
            "u:object_r:property_contexts_file:s0",
        )
        self.assertEqual(
            sys_files["system/etc/selinux/plat_mac_permissions.xml"]["selinux"],
            "u:object_r:mac_perms_file:s0",
        )

        # 5. Pure-DSU mi_ext flattening: symlinks + merge_ext4
        sys_links = {s["path"]: s["target"] for s in sys_cfg["add_symlinks"]}
        self.assertEqual(sys_links.get("mi_ext/product"), "/product")
        self.assertEqual(sys_links.get("mi_ext/system"), "/system")
        self.assertEqual(len(sys_cfg.get("merge_ext4", [])), 2)
        self.assertEqual(len(prod_cfg.get("merge_ext4", [])), 1)
        self.assertEqual(prod_cfg["merge_ext4"][0]["src_prefix"], "product")
        self.assertEqual(prod_cfg["merge_ext4"][0]["dst_prefix"], "")

        # 6. Qualcomm/MCU RCs & bloat deleted; stale oat deleted alongside patched jars/apks/apex
        for dead in (
            "system/etc/init/init.qcom.monaco.cpu.rc",
            "system/etc/init/init.cpc.rc",
            "system/etc/init/init.hyperos.ext.rc",
            "system/etc/init/miwearotad.rc",
            "system/etc/init/milogcatd.rc",
            "system/etc/init/displaylightcalibration.rc",
            "system/priv-app/PSMService",
            "system/framework/oat/arm/services.art",
            "system/framework/oat/arm/services.odex",
            "system/framework/oat/arm/services.vdex",
            "system/framework/oat/arm/apex@com.android.btservices@javalib@service-bluetooth.jar@classes.odex",
            "system/framework/oat/arm/apex@com.android.btservices@javalib@service-bluetooth.jar@classes.vdex",
        ):
            self.assertIn(dead, sys_cfg["delete_paths"])
        for dead in (
            "etc/init/init.mcumonitor.rc",
            "etc/init/init.qseelogd.rc",
            "etc/init/perfservice.rc",
            "app/QtiTelephonyService",
            "app/NQNfcNci",
            "priv-app/qcrilmsgtunnel",
            "framework/oat/arm/miwear-services.odex",
            "framework/oat/arm/miwear-services.vdex",
        ):
            self.assertIn(dead, sext_cfg["delete_paths"])
        sext_files = {f["path"] for f in sext_cfg["add_files"]}
        self.assertIn("framework/miwear-services.jar", sext_files)
        self.assertIn("etc/selinux/system_ext_property_contexts", sext_files)

        for dead in (
            "app/uimremoteclient",
            "app/uimremoteserver",
            "app/MiWearUpdater/oat",
            "data-app/MiWearMiShow",
            "pangu",
        ):
            self.assertIn(dead, prod_cfg["delete_paths"])
        prod_files = {f["path"] for f in prod_cfg["add_files"]}
        self.assertIn("app/MiWearUpdater/MiWearUpdater.apk", prod_files)
        self.assertIn("etc/displayconfig/display_id_4633128672291735937.xml", prod_files)
        self.assertIn("etc/displayconfig/display_port_129.xml", prod_files)
        self.assertIn("ro.product.ab_ota_partitions", prod_cfg["prop_patches"]["etc/build.prop"]["remove_keys"])

    def test_overlay_files_and_shell_scripts(self) -> None:
        ov = LX_DIR / "overlay_files"
        # Hardware keys match lingxi Watch 6 layout: top-right (116) -> STEM_PRIMARY, bottom-right (580) -> POWER
        top_kl = (ov / "s2mpw05-power-keys.kl").read_text(encoding="utf-8")
        bot_kl = (ov / "gpio_keys.kl").read_text(encoding="utf-8")
        self.assertRegex(top_kl, r"(?m)^key\s+116\s+STEM_PRIMARY\s+WAKE$")
        self.assertRegex(bot_kl, r"(?m)^key\s+580\s+POWER\s+WAKE$")

        # Audio policy XML parses cleanly and leaves Speaker ENABLED (not routed to SILENT_VOLUME_CURVE for MUSIC)
        ap_xml = (ov / "audio_policy_configuration_a2dp_offload_disabled.xml").read_text(encoding="utf-8")
        ap_root = ET.fromstring(ap_xml)
        self.assertEqual(ap_root.attrib.get("version"), "7.0")
        music_speaker_muted = False
        for vol in ap_root.findall(".//volume"):
            if vol.attrib.get("stream") == "AUDIO_STREAM_MUSIC" and vol.attrib.get("deviceCategory") == "DEVICE_CATEGORY_SPEAKER":
                if vol.attrib.get("ref") == "SILENT_VOLUME_CURVE":
                    music_speaker_muted = True
        self.assertFalse(music_speaker_muted, "Speaker should remain enabled for HyperOS 4.0")

        # DisplayDeviceConfig XML targets SM-L705F STK31E15 Light sensor
        disp_root = ET.fromstring((ov / "display_id_4633128672291735937.xml").read_text(encoding="utf-8"))
        self.assertEqual(disp_root.findtext("./lightSensor/name"), "STK31E15 Light")

        # logd.rc strips /proc/kmsg r and system group (ignoring header comments)
        logd_active = "\n".join(
            l for l in (ov / "logd.rc").read_text(encoding="utf-8").splitlines()
            if not l.strip().startswith("#")
        )
        self.assertNotIn("/proc/kmsg", logd_active)
        self.assertNotIn("group logd system", logd_active)

        # Bootlog helper uses boot-volatile /dev lockfile and auto-exits when booted & provisioned
        bl_txt = (ov / "gw_hyperos_bootlog.sh").read_text(encoding="utf-8")
        self.assertIn('LOCK="/dev/.gw_hyperos_bootlog.pid"', bl_txt)
        self.assertIn("bezel_enable,1", bl_txt)
        self.assertIn("lls_disabled", bl_txt)
        self.assertIn("ntp.aliyun.com", bl_txt)
        self.assertIn("key_smart_assistant_main_switch", bl_txt)
        self.assertIn("background_blur_enable", bl_txt)
        self.assertIn("display_sensor_input.txt", bl_txt)
        self.assertIn("lshal_latest.txt", bl_txt)
        self.assertIn("dmesg_init.txt", bl_txt)
        self.assertIn("dmesg_tick2.txt", bl_txt)
        self.assertIn("dumpsys -t 3 window displays", bl_txt)

        # MiwearCPCBridge uses HyperOS 4.0 IMiWearServiceCallback.onMessageReceived ABI
        cb_stub = (LX_DIR / "cpc_bridge" / "stubs" / "com" / "xiaomi" / "miwear" / "service" / "IMiWearServiceCallback.java").read_text(encoding="utf-8")
        bridge_java = (LX_DIR / "cpc_bridge" / "src" / "com" / "miwear" / "server" / "MiwearCPCBridge.java").read_text(encoding="utf-8")
        self.assertIn("void onMessageReceived(String channel, byte[] data)", cb_stub)
        self.assertIn("cb.onMessageReceived(channel, data);", bridge_java)
        self.assertIn("mHealthBridge.handleBarometerCpc(payload);", bridge_java)

        # libbinder_ndk shim generator includes ARM32 EABI sched_setattr / sched_getattr
        gen_txt = (LX_DIR / "shims" / "gen_libbinder_ndk_shim.py").read_text(encoding="utf-8")
        self.assertIn("sched_setattr", gen_txt)
        self.assertIn("__NR_sched_setattr 380", gen_txt)

        # Updater stub manifest has zero dangerous/network permissions
        upd_manifest = (LX_DIR / "updater_stub" / "AndroidManifest.xml").read_text(encoding="utf-8")
        ET.fromstring(upd_manifest)
        self.assertIn('package="com.xiaomi.miwear.updater"', upd_manifest)
        self.assertNotIn("android.permission.INTERNET", upd_manifest)
        self.assertNotIn("android.permission.REBOOT", upd_manifest)

        # All shell scripts pass `sh -n` / `bash -n`
        for sh_script in (
            ov / "gw_hyperos_bootlog.sh",
            LX_DIR / "install.sh",
            LX_DIR / "apply_patch_v011.sh",
            LX_DIR / "apply_patch_v012.sh",
            LX_DIR / "apply_patch_v013.sh",
            LX_DIR / "apply_patch_v014.sh",
            LX_DIR / "apply_patch_v015.sh",
            LX_DIR / "apply_patch_v016.sh",
            LX_DIR / "apply_patch_v017.sh",
            LX_DIR / "apply_patch_v018.sh",
            LX_DIR / "grab_boot_logs.sh",
            LX_DIR / "skip_setup_wizard.sh",
            LX_DIR / "wipe_dsu.sh",
        ):
            subprocess.run(["sh", "-n", str(sh_script)], check=True)
        for bash_script in (
            LX_DIR / "build_dsu_bundle.sh",
            LX_DIR / "shims" / "build_shims.sh",
            LX_DIR / "cpc_bridge" / "build_cpc_bridge.sh",
            LX_DIR / "updater_stub" / "build_updater_stub.sh",
        ):
            subprocess.run(["bash", "-n", str(bash_script)], check=True)

    def test_lingxi_offload_registration(self) -> None:
        mod = _load_module("patch_lingxi_selinux", LX_DIR / "selinux" / "patch_lingxi_selinux.py")
        name = "vendor.xiaomi.hardware.displayoffload.IMiWearDisplayOffload/default"
        typ = "gw_lingxi_displayoffload_service"
        wildcard = "* u:object_r:default_android_service:s0"
        sc, _ = mod.patch_plat_service_contexts(wildcard)
        self.assertLess(sc.index(f"{name}  u:object_r:{typ}:s0"), sc.index(wildcard))
        self.assertEqual(mod.patch_plat_service_contexts(sc), (sc, []))
        valid = [("plat_service_contexts", sc)]
        mod.validate_offload_contexts(valid)
        for conflict in [f"{name} u:object_r:other:s0", f"another u:object_r:{typ}:s0"]:
            with self.assertRaises(ValueError):
                mod.validate_offload_contexts(valid + [("vendor_service_contexts", conflict)])
        for attrs in ("", "(typeattribute hal_service_type)"):
            cil, _ = mod.synthesize_plat_202504_mapping("", "", attrs)
            self.assertIn(f"(roletype object_r {typ})", cil)
            self.assertIn(f"(typeattributeset service_manager_type ({typ}))", cil)
            self.assertEqual(f"(typeattributeset hal_service_type ({typ}))" in cil, bool(attrs))
            self.assertEqual([line for line in cil.splitlines() if line.startswith("(allow ") and typ in line],
                             [f"(allow system_server {typ} (service_manager (find)))"])
            self.assertNotIn("default_android_service", cil)
            self.assertEqual(mod.synthesize_plat_202504_mapping(cil, "", attrs)[0], cil)

    def test_selinux_bridge_unit_logic(self) -> None:
        mod = _load_module("patch_lingxi_selinux", LX_DIR / "selinux" / "patch_lingxi_selinux.py")

        plat_24 = (
            "(typeattribute foo_202404)\n"
            "(typeattributeset foo_202404 (foo))\n"
            "(typeattribute bar_202404)\n"
            "(typeattributeset bar_202404 (bar))\n"
        )
        pub_ver = (
            "(type foo)\n(type bar)\n(type tzdaemon_prop)\n"
            "(typeattribute foo_202504)\n"
            "(typeattribute tzdaemon_prop_202504)\n"
        )
        sys_cils = "(type foo)\n(type bar)\n(type system_file)\n"
        out_cil, added = mod.synthesize_plat_202504_mapping(plat_24, pub_ver, sys_cils)

        # Duplicate `(typeattribute foo_202504)` dropped because pub_ver declares it
        self.assertNotIn("(typeattribute foo_202504)", out_cil)
        # Missing SM-L705F binding appended
        self.assertEqual(added, ["tzdaemon_prop_202504"])
        self.assertIn("(typeattributeset tzdaemon_prop_202504 (tzdaemon_prop))", out_cil)
        # Isolated permissive bootlog domain + hal_sensors_default + hal_power_default rules emitted
        self.assertIn("(typepermissive gw_hyperos_bootlog)", out_cil)
        self.assertIn("(allow hal_sensors_default sysfs_ski_display_writable (dir (search)))", out_cil)
        self.assertIn("(allow hal_power_default sysfs_batteryinfo (dir (search)))", out_cil)

        # Service contexts insert strictly before wildcard `*`
        sc_out, sc_added = mod.patch_plat_service_contexts(
            "window u:object_r:window_service:s0\n* u:object_r:default_android_service:s0\n"
        )
        self.assertEqual(len(sc_added), 3)
        self.assertLess(
            sc_out.index("vendor.google_clockwork.displayoffload2.IDisplayOffload/default"),
            sc_out.rindex("\n*"),
        )
        self.assertLess(
            sc_out.index("vendor.google_clockwork.healthservices.IHealthServices/default"),
            sc_out.rindex("\n*"),
        )

        # Property contexts add SM-L705F Samsung + density_override + MiWear CPC + BT/CSC props idempotently
        pc_out, pc_added = mod.patch_plat_property_contexts("debug. u:object_r:debug_prop:s0\n")
        for req_prop in ("ro.em.version", "ro.product_ship", "ro.config.density_override", "ro.csc.", "vendor.bluetooth_fw_ver", "persist.miwear.", "persist.miwear_", "mcu."):
            self.assertIn(req_prop, pc_added)
        self.assertIn("ro.config.density_override  u:object_r:exported_config_prop:s0 exact int", pc_out)
        _, pc_added_2 = mod.patch_plat_property_contexts(pc_out)
        self.assertEqual(pc_added_2, [])

        # system_ext_property_contexts relabels Qcom BT A2DP & leftover system keys out of vendor_qcom_boot_prop
        sext_pc_in = (
            "bluetooth.a2dp.source.ldac_priority.config u:object_r:vendor_qcom_boot_prop:s0\n"
            "persist.backup.ntpServer u:object_r:vendor_qcom_boot_prop:s0\n"
            "ro.logdumpd.enabled u:object_r:vendor_qcom_boot_prop:s0\n"
        )
        sext_pc_out, relabeled = mod.patch_system_ext_property_contexts(sext_pc_in)
        self.assertEqual(
            relabeled,
            [
                "bluetooth.a2dp.source.ldac_priority.config",
                "persist.backup.ntpServer",
                "ro.logdumpd.enabled",
            ],
        )
        self.assertIn("bluetooth.a2dp.source.ldac_priority.config  u:object_r:bluetooth_config_prop:s0", sext_pc_out)
        self.assertIn("persist.backup.ntpServer  u:object_r:exported_system_prop:s0", sext_pc_out)
        self.assertIn("ro.logdumpd.enabled  u:object_r:exported_system_prop:s0", sext_pc_out)
        _, relabeled_2 = mod.patch_system_ext_property_contexts(sext_pc_out)
        self.assertEqual(relabeled_2, [])

        # plat_mac_permissions appends AOSP Fluoride BT signer idempotently
        pm_in = '<?xml version="1.0" encoding="utf-8"?><policy><signer signature="AAAA"><seinfo value="bluetooth"/></signer></policy>'
        pm_out, pm_added = mod.patch_plat_mac_permissions(pm_in)
        self.assertTrue(pm_added)
        self.assertIn(mod.AOSP_FLUORIDE_BT_SIGNER_HEX, pm_out)
        _, pm_added_2 = mod.patch_plat_mac_permissions(pm_out)
        self.assertFalse(pm_added_2)

        # File contexts dedup removes /data/nfc(/.*)?
        cleaned_fc, removed = mod.deduplicate_file_contexts(
            "/data/nfc(/.*)? u:object_r:nfc_data_file:s0\n/system_ext/bin/foo u:object_r:system_file:s0\n",
            ["/data/nfc(/.*)? u:object_r:vendor_nfc_data_file:s0\n"],
        )
        self.assertEqual(removed, ["/data/nfc(/.*)?"])
        self.assertNotIn("/data/nfc", cleaned_fc)
        self.assertIn("/system_ext/bin/foo", cleaned_fc)

        # Sanitize vendor_mac_permissions strips <package>-only signer but keeps <seinfo> signer
        mmac_in = (
            '<?xml version="1.0" encoding="utf-8"?>'
            "<policy>"
            '<signer signature="AAAA"><seinfo value="samsung"/></signer>'
            '<signer signature="BBBB"><package name="com.att.iqi"/></signer>'
            "</policy>"
        )
        mmac_out, rem_pkgs = mod.sanitize_vendor_mac_permissions(mmac_in)
        self.assertEqual(rem_pkgs, ["com.att.iqi"])
        self.assertNotIn("com.att.iqi", mmac_out)
        self.assertIn('value="samsung"', mmac_out)

        # SHA-256 matches exact concatenation
        d = mod.compute_sepolicy_and_mapping_sha256(b"abc", b"123")
        self.assertEqual(d.strip(), hashlib.sha256(b"abc123").hexdigest())

    def test_patch_build_prop_deduplicates_repeated_keys(self) -> None:
        mod = _load_module("ext4_to_erofs_preadapt", COMMON_DIR / "ext4_to_erofs_preadapt.py")
        raw = b"ro.adb.secure=1\npersist.sys.force_sw_gles=1\nro.adb.secure=1\nro.debuggable=0\n"
        out = mod.patch_build_prop(
            raw,
            {
                "remove_keys": ["persist.sys.force_sw_gles"],
                "set_keys": {"ro.adb.secure": "0", "ro.debuggable": "0"},
            },
        ).decode("utf-8")
        self.assertEqual(out.count("ro.adb.secure="), 1)
        self.assertIn("ro.adb.secure=0", out)
        self.assertNotIn("persist.sys.force_sw_gles", out)

    def test_patch_miwear_services_smali_transforms(self) -> None:
        mod = _load_module("patch_miwear_services", LX_DIR / "cpc_bridge" / "patch_miwear_services.py")
        sample_thermal = (
            ".class public Lcom/android/server/power/ThermalManagerServiceImpl;\n"
            ".method public startMiuiThermalManager(Landroid/content/Context;)V\n"
            "    .registers 4\n"
            "    const-string v0, \"old\"\n"
            "    return-void\n"
            ".end method\n"
        )
        patched = mod.patch_thermal_manager(sample_thermal)
        self.assertIn("iput-object p1, p0, Lcom/android/server/power/ThermalManagerServiceImpl;->mContext:Landroid/content/Context;", patched)
        self.assertNotIn('"old"', patched)

        sample_mount = (
            ".method public onStart()V\n    .registers 2\n    invoke-direct {p0}, LX;->y()V\n    return-void\n.end method\n"
            ".method public onBootPhase(I)V\n    .registers 3\n    invoke-direct {p0}, LX;->z()V\n    return-void\n.end method\n"
        )
        patched_m = mod.patch_mount_error_alert(sample_mount)
        self.assertNotIn("invoke-direct", patched_m)

        sample_r5 = (
            "    const-string v0, \"ap\"\n\n"
            "    invoke-static {v0}, Landroid/os/CpcRemote;->checkRemote(Ljava/lang/String;)Z\n\n"
            "    move-result v0\n\n"
            "    if-eqz v0, :cond_20\n"
        )
        patched_r5 = mod.patch_miwear_manager_service_runnable5(sample_r5)
        self.assertIn("MiwearCPCBridge;->isEnabled()Z", patched_r5)
        self.assertIn(":cond_bridge_ready", patched_r5)
        self.assertEqual(mod.patch_miwear_manager_service_runnable5(patched_r5), patched_r5)

        sample_mo = (
            "    iget-object v2, p0, Lcom/android/server/media/MediaOffloadService;->mRemoteCallback:Ljava/lang/Runnable;\n\n"
            "    invoke-static {v2}, Landroid/os/CpcRemote;->addRemoteCallback(Ljava/lang/Runnable;)V\n\n"
            "    :goto_55\n"
        )
        patched_mo = mod.patch_media_offload_service(sample_mo)
        self.assertIn("MiwearCPCBridge;->isEnabled()Z", patched_mo)
        self.assertIn("goto :goto_55", patched_mo)
        self.assertEqual(mod.patch_media_offload_service(patched_mo), patched_mo)

    def test_patch_services_jar_scan_apex_transform(self) -> None:
        mod = _load_module("patch_services_jar", LX_DIR / "framework" / "patch_services_jar.py")
        sample = (
            ".method public scanApexPackages([Landroid/apex/ApexInfo;IILcom/android/internal/pm/parsing/PackageParser2;Ljava/util/concurrent/ExecutorService;)Ljava/util/List;\n"
            "    :goto_5a\n"
            + mod.OLD_THROW_SNIPPET
            + "\n    throw v0\n.end method\n"
        )
        patched = mod.patch_install_package_helper(sample)
        self.assertIn('const-string v3, "/vendor/apex/"', patched)
        self.assertIn('const-string v4, "Requires newer sdk version"', patched)
        self.assertIn("goto :goto_5a", patched)
        self.assertNotIn("instance-of v0, v1, Lcom/android/server/pm/PackageManagerException;", patched)
        # Idempotent on second call
        self.assertEqual(mod.patch_install_package_helper(patched), patched)


if __name__ == "__main__":
    unittest.main()
