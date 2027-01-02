#!/usr/bin/env python3
"""Offline unit tests for Pixel Watch 5 (Wear OS 7.1 / Android 17) -> SM-L705F DSU pipeline."""

from __future__ import annotations

import hashlib
import json
import os
import subprocess
import sys
import unittest

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PW5_DIR = os.path.join(REPO_ROOT, "porting", "pixel-watch-5")
PW5_SELINUX_DIR = os.path.join(PW5_DIR, "selinux")


class TestPw5PreAdapt(unittest.TestCase):
    def _load_cfg(self) -> dict:
        with open(os.path.join(PW5_DIR, "preadapt_config.json"), "r", encoding="utf-8") as fp:
            return json.load(fp)

    def test_pw5_config_safety_and_android17_invariants(self) -> None:
        cfg = self._load_cfg()
        self.assertEqual(cfg["donor"]["build_id"], "CP4A.261205.006")
        self.assertEqual(cfg["donor"]["android_release"], "17")
        self.assertEqual(cfg["donor"]["abi"], "armeabi-v7a")

        sys_cfg = cfg["partitions"]["system"]
        # 1. Root mount points for SM-L705F fstab.s5e5535
        self.assertIn("cache", sys_cfg["delete_paths"])
        added_dirs = {d["path"]: d for d in sys_cfg["add_dirs"]}
        for req, label in (
            ("cache", "u:object_r:cache_file:s0"),
            ("efs", "u:object_r:efs_file:s0"),
            ("prism", "u:object_r:system_file:s0"),
            ("optics", "u:object_r:vendor_file:s0"),
            ("omr", "u:object_r:omr_file:s0"),
        ):
            self.assertIn(req, added_dirs, f"Missing SM-L705F mount point /{req}")
            self.assertEqual(added_dirs[req]["selinux"], label)
        self.assertEqual((added_dirs["cache"]["uid"], added_dirs["cache"]["gid"]), (1000, 2001))

        # 2. Never set ro.debuggable=1 (triggers kgdboc/fiq_debugger on SM-L705F)
        for pname, pcfg in cfg["partitions"].items():
            for bp, patch in pcfg.get("prop_patches", {}).items():
                self.assertNotEqual(
                    patch.get("set_keys", {}).get("ro.debuggable"),
                    "1",
                    f"ro.debuggable=1 forbidden on SM-L705F ({pname}:{bp})",
                )

        # 3. System props: remove hwservicemanager.always_sets_disabled, configure ADB & audio
        sys_bp = sys_cfg["prop_patches"]["system/build.prop"]
        self.assertIn("hwservicemanager.always_sets_disabled", sys_bp["remove_keys"])
        self.assertEqual(sys_bp["set_keys"]["ro.adb.secure"], "0")
        self.assertEqual(sys_bp["set_keys"]["service.adb.tcp.port"], "5555")
        self.assertEqual(sys_bp["set_keys"]["ro.wear.comms.offload.enabled"], "false")
        self.assertEqual(sys_bp["set_keys"]["config.enable_wristorientation"], "0")
        self.assertEqual(sys_bp["set_keys"]["persist.bluetooth.a2dp_offload.disabled"], "true")

        # 4. System files: patched SELinux 202504.cil + sha256, NO duplicate gw_l705f_omapi.xml (PW5 ships omapi.xml)
        sys_added = {f["path"] for f in sys_cfg["add_files"]}
        self.assertIn("system/etc/selinux/mapping/202504.cil", sys_added)
        self.assertIn("system/etc/selinux/plat_sepolicy_and_mapping.sha256", sys_added)
        self.assertNotIn("system/etc/vintf/manifest/gw_l705f_omapi.xml", sys_added)

        # 5. system_ext: 5 borrowed HIDL files + etc/vintf/manifest dir + Pixel VINTF matrix cleanup
        sext_cfg = cfg["partitions"]["system_ext"]
        sext_dirs = {d["path"]: d for d in sext_cfg["add_dirs"]}
        self.assertIn("etc/vintf/manifest", sext_dirs)
        sext_files = {f["path"]: f for f in sext_cfg["add_files"]}
        self.assertEqual(sext_files["bin/hwservicemanager"]["selinux"], "u:object_r:hwservicemanager_exec:s0")
        self.assertEqual(sext_files["bin/hwservicemanager"]["gid"], 2000)
        self.assertEqual(sext_files["bin/hwservicemanager"]["mode"], "0755")
        self.assertEqual(
            sext_files["bin/hw/android.hidl.allocator@1.0-service"]["selinux"],
            "u:object_r:hal_allocator_default_exec:s0",
        )
        self.assertEqual(sext_files["bin/hw/android.hidl.allocator@1.0-service"]["gid"], 2000)
        for req in (
            "etc/init/hwservicemanager.rc",
            "etc/init/android.hidl.allocator@1.0-service.rc",
            "etc/vintf/manifest/android.hidl.allocator@1.0-service.xml",
            "etc/selinux/system_ext_file_contexts",
        ):
            self.assertIn(req, sext_files)
        for dead_vintf in (
            "etc/vintf/compatibility_matrix_google_battery.xml",
            "etc/vintf/compatibility_matrix_wac_management.xml",
            "etc/vintf/compatibility_matrix_watch_charger.xml",
            "etc/init/loc_sys_service.rc",
            "etc/init/qspa_system.rc",
        ):
            self.assertIn(dead_vintf, sext_cfg["delete_paths"])

        # 6. product: disable Android 17 mmd zram/writeback, restore FitbitClockwork, add DisplayDeviceConfig & wisteria_btwifi
        prod_cfg = cfg["partitions"]["product"]
        prod_bp = prod_cfg["prop_patches"]["etc/build.prop"]
        self.assertEqual(prod_bp["set_keys"]["mmd.zram.enabled"], "false")
        self.assertEqual(prod_bp["set_keys"]["mmd.zram.writeback.enabled"], "false")
        self.assertEqual(prod_bp["set_keys"]["ro.product.product.device"], "wisteria_btwifi")
        self.assertEqual(prod_bp["set_keys"]["ro.product.product.name"], "wisteria_btwifi")
        self.assertIn("ro.product.ab_ota_partitions", prod_bp["remove_keys"])
        # Fitbit core app restored for Google Health binding; retail demo, Pixel ECG & PDMS stay stripped
        for restored in (
            "priv-app/FitbitClockwork",
            "etc/permissions/privapp-permissions_fitbit_app.xml",
            "etc/permissions/fitbit_app_feature.xml",
        ):
            self.assertNotIn(restored, prod_cfg["delete_paths"], f"{restored} must remain restored in product.img")
        for kept_stripped in (
            "priv-app/FitbitRetailClockwork2026",
            "priv-app/FitbitEcgClockwork",
            "priv-app/PDMS",
        ):
            self.assertIn(kept_stripped, prod_cfg["delete_paths"])
        prod_dirs = {d["path"]: d for d in prod_cfg["add_dirs"]}
        self.assertIn("etc/displayconfig", prod_dirs)
        prod_files = {f["path"] for f in prod_cfg["add_files"]}
        for req in (
            "etc/displayconfig/display_id_4633128672291735937.xml",
            "etc/displayconfig/display_port_129.xml",
            "etc/build_s5e5535.prop",
            "etc/build_erd5535.prop",
            "etc/libnfc-nci.conf",
            "etc/selinux/product_file_contexts",
        ):
            self.assertIn(req, prod_files)

        # 7. Every non-placeholder overlay file exists on disk
        for pname, pcfg in cfg["partitions"].items():
            for fspec in pcfg.get("add_files", []):
                if (
                    "@BUILD_SELINUX_DIR@" not in fspec["source"]
                    and "@BUILD_HIDL_DIR@" not in fspec["source"]
                    and "@BUILD_TOOLS_DIR@" not in fspec["source"]
                ):
                    full = os.path.join(PW5_DIR, fspec["source"])
                    self.assertTrue(os.path.isfile(full), f"Missing overlay file ({pname}): {full}")
                self.assertTrue(fspec["selinux"].startswith("u:object_r:"))

        with open(os.path.join(PW5_DIR, "overlay_files", "build_s5e5535.prop"), encoding="utf-8") as fp:
            hwprop = fp.read()
        self.assertIn("ro.product.product.device=wisteria_btwifi", hwprop)
        self.assertIn("ro.product.product.name=wisteria_btwifi", hwprop)
        self.assertIn("ro.product.bootanim.file=bootanimation-goteria-480.zip", hwprop)
        self.assertIn("ro.power.location.x=448", hwprop)
        self.assertIn("ro.stem_primary.location.x=448", hwprop)

        # 7b. Android 17 DisplayDeviceConfig XML schema & STK31E15 Light auto-brightness validation
        import xml.etree.ElementTree as ET
        ddc_path = os.path.join(PW5_DIR, "overlay_files", "display_id_4633128672291735937.xml")
        ddc_root = ET.parse(ddc_path).getroot()
        self.assertEqual(ddc_root.tag, "displayConfiguration")
        self.assertEqual(ddc_root.findtext("lightSensor/type"), "android.sensor.light")
        self.assertEqual(ddc_root.findtext("lightSensor/name"), "STK31E15 Light")
        ab = ddc_root.find("autoBrightness")
        self.assertIsNotNone(ab)
        self.assertEqual(ab.attrib.get("enabled"), "true")
        lux_pts = ab.findall("luxToBrightnessMapping/map/point")
        self.assertGreaterEqual(len(lux_pts), 6)
        self.assertEqual(float(lux_pts[0].findtext("first")), 0.0)
        nits_pts = ddc_root.findall("screenBrightnessMap/point")
        self.assertGreaterEqual(len(nits_pts), 4)
        vals = [float(p.findtext("value")) for p in nits_pts]
        nits = [float(p.findtext("nits")) for p in nits_pts]
        self.assertEqual(vals, sorted(vals))
        self.assertEqual(nits, sorted(nits))

        # 7c. Native Samsung 360-degree virtual bezel IDC resolution (30 detents/rev = 4.774)
        with open(os.path.join(PW5_DIR, "overlay_files", "detent_bezel.idc"), encoding="utf-8") as fp:
            bezel_idc = fp.read()
        self.assertIn("device.type = rotaryEncoder", bezel_idc)
        self.assertIn("device.res = 4.774", bezel_idc)
        self.assertIn("device.scalingFactor = -1.0", bezel_idc)

        # 8. Temporary speaker-disable guard: all DEVICE_CATEGORY_SPEAKER volumes -> SILENT_VOLUME_CURVE
        audio_xml_path = os.path.join(PW5_DIR, "overlay_files", "audio_policy_configuration_a2dp_offload_disabled.xml")
        root = ET.parse(audio_xml_path).getroot()
        spk_vols = [v for v in root.findall(".//volume") if v.attrib.get("deviceCategory") == "DEVICE_CATEGORY_SPEAKER"]
        self.assertGreaterEqual(len(spk_vols), 12)
        for v in spk_vols:
            self.assertEqual(v.attrib.get("ref"), "SILENT_VOLUME_CURVE", f"Unmuted speaker stream: {v.attrib}")
            self.assertEqual(len(list(v)), 0)
        self.assertEqual(sys_bp["set_keys"]["ro.gw_port.speaker_disabled"], "1")

        # 9. Early /cache boot-log collector, zero-polling Wi-Fi keepalive, sanitized vendor_mac_permissions.xml & NFC fix
        sys_files_map = {f["path"]: f for f in sys_cfg["add_files"]}
        self.assertIn("system/bin/gw_pw5_bootlog.sh", sys_files_map)
        self.assertEqual(sys_files_map["system/bin/gw_pw5_bootlog.sh"]["selinux"], "u:object_r:gw_pw5_bootlog_exec:s0")
        self.assertEqual(sys_files_map["system/bin/gw_pw5_bootlog.sh"]["mode"], "0755")
        self.assertIn("system/bin/gw_wifi_keepalive.sh", sys_files_map)
        self.assertEqual(sys_files_map["system/bin/gw_wifi_keepalive.sh"]["selinux"], "u:object_r:gw_pw5_bootlog_exec:s0")
        self.assertEqual(sys_files_map["system/bin/gw_wifi_keepalive.sh"]["mode"], "0755")
        self.assertIn("system/framework/gw_wifi_keepalive.jar", sys_files_map)
        self.assertEqual(sys_files_map["system/framework/gw_wifi_keepalive.jar"]["source"], "@BUILD_TOOLS_DIR@/gw_wifi_keepalive.jar")
        self.assertEqual(sys_files_map["system/framework/gw_wifi_keepalive.jar"]["selinux"], "u:object_r:system_file:s0")
        self.assertEqual(sys_files_map["system/framework/gw_wifi_keepalive.jar"]["mode"], "0644")
        wk_java = os.path.join(PW5_DIR, "tools", "gw_wifi_keepalive", "GwWifiKeepalive.java")
        wk_build = os.path.join(PW5_DIR, "tools", "gw_wifi_keepalive", "build_jar.sh")
        self.assertTrue(os.path.isfile(wk_java), f"Missing {wk_java}")
        self.assertTrue(os.path.isfile(wk_build), f"Missing {wk_build}")
        with open(wk_java, encoding="utf-8") as fp:
            wk_src = fp.read()
        self.assertIn("TRANSPORT_WIFI", wk_src)
        self.assertIn("removeCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET)", wk_src)
        self.assertIn("persist.gw_port.wifi_keepalive", wk_src)
        with open(os.path.join(PW5_DIR, "overlay_files", "gw_wifi_keepalive.sh"), encoding="utf-8") as fp:
            wk_sh = fp.read()
        self.assertIn("CLASSPATH=/system/framework/gw_wifi_keepalive.jar", wk_sh)
        self.assertIn("com.gwadvanced.pw5.GwWifiKeepalive", wk_sh)
        self.assertIn("system/etc/selinux/vendor_mac_permissions_l705f.xml", sys_files_map)
        self.assertEqual(
            sys_files_map["system/etc/selinux/vendor_mac_permissions_l705f.xml"]["selinux"],
            "u:object_r:mac_perms_file:s0",
        )
        self.assertIn("system/etc/libnfc-nci_l705f.conf", sys_files_map)
        self.assertEqual(sys_files_map["system/etc/libnfc-nci_l705f.conf"]["selinux"], "u:object_r:system_file:s0")

        # 10. v0.1.3-v0.1.5 Pairing identity, SKU, khungtask fix, isolated BT MAC & S616 BT alignment
        self.assertIn("ro.khungtask.enable", sys_bp["remove_keys"])
        self.assertIn("ro.khungtask.timeout", sys_bp["remove_keys"])
        self.assertEqual(sys_bp["set_keys"]["ro.khungtask.enable"], "false")
        self.assertEqual(sys_bp["set_keys"]["ro.bt.bdaddr_path"], "/dev/null")
        self.assertEqual(sys_bp["set_keys"]["persist.bluetooth.bqr.event_mask"], "0")
        self.assertEqual(sys_bp["set_keys"]["persist.bluetooth.bqr.min_interval_ms"], "0")
        self.assertEqual(sys_bp["set_keys"]["bluetooth.hfp.version.config"], "0x0107")
        self.assertEqual(sys_bp["set_keys"]["bluetooth.headset_client.exit_sniff_while_ring"], "false")
        self.assertEqual(sys_bp["set_keys"]["bluetooth.hfp.reject_sco_if_hfpc_connected"], "false")
        self.assertEqual(sys_bp["set_keys"]["bluetooth.hfp.hf_services_mask.config"], "0x00000060")
        self.assertEqual(sys_bp["set_keys"]["bluetooth.hardware.degraded_performance_mode.enabled"], "false")
        self.assertEqual(sys_bp["set_keys"]["bluetooth.btm.sec.concurrent_peer_auth.enabled"], "true")
        self.assertEqual(sys_bp["set_keys"]["bluetooth.profile.opp.enabled"], "false")
        self.assertEqual(sys_bp["set_keys"]["bluetooth.profile.asha.central.enabled"], "false")
        self.assertEqual(sys_bp["set_keys"]["bluetooth.device.class_of_device"], "10,7,4")
        self.assertEqual(sys_bp["set_keys"]["bluetooth.device_id.product_id"], "0x3105")
        self.assertEqual(sys_bp["set_keys"]["ro.boot.product.hardware.sku"], "swp5100")
        self.assertEqual(sys_bp["set_keys"]["ro.oem.fastpair_id"], "66F8A5")
        self.assertEqual(sys_bp["set_keys"]["ro.oem.companion_package"], "com.google.android.apps.wear.companion")
        self.assertEqual(sys_bp["set_keys"]["ro.oem.companion_digest"], "78f631ae7d905e163085a790049b875db65cab52")
        self.assertEqual(sys_bp["set_keys"]["ro.oem.supports_emergency_calls"], "true")
        self.assertNotIn("pixel.pdms", sys_bp["set_keys"]["ro.oem.home_package_names"])
        self.assertEqual(sys_bp["set_keys"]["persist.bluetooth.btsnooplogmode"], "disabled")
        self.assertEqual(sys_bp["set_keys"]["persist.bluetooth.btsnoopdefaultmode"], "disabled")
        self.assertEqual(sys_bp["set_keys"]["ro.surface_flinger.vsync_event_phase_offset_ns"], "2000000")
        self.assertEqual(sys_bp["set_keys"]["ro.surface_flinger.vsync_sf_event_phase_offset_ns"], "6000000")
        self.assertEqual(sys_bp["set_keys"]["debug.sf.latch_unsignaled"], "1")
        self.assertEqual(prod_bp["set_keys"]["bluetooth.device.class_of_device"], "10,7,4")
        self.assertEqual(prod_bp["set_keys"]["persist.bluetooth.bqr.event_mask"], "0")
        self.assertEqual(prod_bp["set_keys"]["bluetooth.hfp.version.config"], "0x0107")
        self.assertEqual(prod_bp["set_keys"]["bluetooth.profile.opp.enabled"], "false")
        self.assertEqual(prod_bp["set_keys"]["ro.oem.fastpair_id"], "66F8A5")
        self.assertEqual(prod_bp["set_keys"]["ro.oem.companion_package"], "com.google.android.apps.wear.companion")

        # 11. Android 17 libnfc-nci.conf must NOT duplicate AIDL INfc::getConfig() vendor routing keys
        with open(os.path.join(PW5_DIR, "overlay_files", "libnfc-nci.conf"), encoding="utf-8") as fp:
            nfc_lines = [ln.strip() for ln in fp if ln.strip() and not ln.strip().startswith("#")]
        for forbidden_key in ("DEFAULT_ROUTE=", "DEFAULT_ISODEP_ROUTE=", "DEFAULT_OFFHOST_ROUTE="):
            self.assertFalse(
                any(ln.startswith(forbidden_key) for ln in nfc_lines),
                f"libnfc-nci.conf must not duplicate vendor AIDL key {forbidden_key}",
            )

        with open(os.path.join(PW5_DIR, "overlay_files", "gw_l705f_port.rc"), encoding="utf-8") as fp:
            rc_txt = fp.read()
        self.assertIn(
            "mount none /system/etc/selinux/vendor_mac_permissions_l705f.xml /vendor/etc/selinux/vendor_mac_permissions.xml bind",
            rc_txt,
        )
        self.assertIn(
            "mount none /system/etc/libnfc-nci_l705f.conf /product/etc/libnfc-nci.conf bind",
            rc_txt,
        )
        self.assertIn("write /proc/sys/kernel/hung_task_panic 0", rc_txt)
        self.assertIn("write /proc/sys/kernel/hung_task_timeout_secs 0", rc_txt)
        self.assertIn("setprop khungtask.enable false", rc_txt)
        self.assertIn("setprop bluetooth.device.class_of_device 10,7,4", rc_txt)
        self.assertIn("setprop bluetooth.device_id.product_id 0x3105", rc_txt)
        self.assertIn("setprop persist.bluetooth.bqr.event_mask 0", rc_txt)
        self.assertIn("setprop bluetooth.hfp.version.config 0x0107", rc_txt)
        self.assertIn("setprop bluetooth.profile.opp.enabled false", rc_txt)
        self.assertIn("setprop persist.bluetooth.btsnooplogmode disabled", rc_txt)
        self.assertIn("setprop debug.sf.latch_unsignaled 1", rc_txt)
        self.assertIn("setprop debug.sf.high_fps_late_app_phase_offset_ns 2000000", rc_txt)
        self.assertIn("setprop debug.sf.high_fps_late_sf_phase_offset_ns 6000000", rc_txt)
        self.assertIn("service gw_wifi_keepalive /system/bin/sh /system/bin/gw_wifi_keepalive.sh", rc_txt)
        self.assertIn("start gw_wifi_keepalive", rc_txt)
        self.assertIn("on property:persist.gw_port.wifi_keepalive=0", rc_txt)
        self.assertNotIn("VERBOSE", rc_txt)

        with open(os.path.join(PW5_DIR, "overlay_files", "gw_pw5_bootlog.sh"), encoding="utf-8") as fp:
            bl_txt = fp.read()
        self.assertIn('LOCK="/dev/.gw_pw5_bootlog.pid"', bl_txt)
        self.assertNotIn('LOCK="${BASE}/.collector.pid"', bl_txt)
        self.assertIn("bezel_enable,1", bl_txt)
        self.assertIn("/sys/class/sec/tsp/cmd", bl_txt)
        self.assertIn("/sys/module/scsc_wlan/parameters/lls_disabled", bl_txt)
        self.assertIn("cw_disable_wifimediator", bl_txt)
        self.assertIn("captive_portal_mode", bl_txt)
        self.assertIn("ntp.aliyun.com", bl_txt)
        self.assertIn(".enable_continuous", bl_txt)
        self.assertIn("pair_logcat.txt", bl_txt)
        self.assertIn("dumpsys_pairing.txt", bl_txt)
        self.assertIn("btsnoop_hci.log", bl_txt)
        self.assertLess(bl_txt.index("btsnoop_hci.log"), bl_txt.index("pair_logcat.txt.tmp"))

        with open(os.path.join(PW5_DIR, "grab_boot_logs.sh"), encoding="utf-8") as fp:
            gb_txt = fp.read()
        self.assertIn("/proc/reset_summary", gb_txt)
        self.assertIn("/proc/reset_reason", gb_txt)
        self.assertIn("/sys/fs/pstore", gb_txt)

    def test_pw5_scripts_syntax_and_guards(self) -> None:
        for rel in (
            "install.sh",
            "upgrade_keep_data.sh",
            "apply_patch_v011.sh",
            "apply_patch_v012.sh",
            "apply_patch_v013.sh",
            "apply_patch_v014.sh",
            "apply_patch_v015.sh",
            "apply_patch_v016.sh",
            "grab_boot_logs.sh",
            "wipe_dsu.sh",
            "overlay_files/gw_pw5_bootlog.sh",
            "overlay_files/gw_wifi_keepalive.sh",
        ):
            subprocess.run(["sh", "-n", os.path.join(PW5_DIR, rel)], check=True)
        for rel in (
            "build_dsu_bundle.sh",
            "tools/gw_wifi_keepalive/build_jar.sh",
        ):
            subprocess.run(["bash", "-n", os.path.join(PW5_DIR, rel)], check=True)

        with open(os.path.join(PW5_DIR, "build_dsu_bundle.sh"), encoding="utf-8") as fp:
            btxt = fp.read()
        self.assertIn("add_avb_hashtree_footer.sh", btxt)
        self.assertIn("patch_pw5_selinux.py", btxt)
        self.assertIn("202504.compat.cil", btxt)
        self.assertIn("hwservicemanager", btxt)
        self.assertIn("build_jar.sh", btxt)
        self.assertIn("@BUILD_TOOLS_DIR@", btxt)
        self.assertIn("PW5_SYSTEM_ONLY", btxt)
        self.assertIn("PW5_BUILD_PARTS", btxt)

        with open(os.path.join(PW5_DIR, "install.sh"), encoding="utf-8") as fp:
            itxt = fp.read()
        self.assertIn("setenforce 0", itxt)
        self.assertIn("trap restore_selinux EXIT INT TERM", itxt)
        self.assertIn("gsi_tool cancel", itxt)

        # Zero-wipe updaters must NEVER call gsi_tool wipe or overwrite userdata
        for rel in ("upgrade_keep_data.sh", "apply_patch_v011.sh", "apply_patch_v012.sh", "apply_patch_v013.sh", "apply_patch_v014.sh", "apply_patch_v015.sh", "apply_patch_v016.sh"):
            with open(os.path.join(PW5_DIR, rel), encoding="utf-8") as fp:
                utxt = fp.read()
            self.assertNotIn("gsi_tool wipe", utxt, f"{rel} must never wipe userdata")
            self.assertIn("--partition-name system", utxt)
            self.assertIn("--single-boot", utxt)
            if rel == "apply_patch_v016.sh":
                self.assertIn("--partition-name product", utxt)
                self.assertIn("product_v01_to_v016.bdp", utxt)
                self.assertIn("system_v015_to_v016.bdp", utxt)

    def test_pw5_selinux_patcher_logic(self) -> None:
        sys.path.insert(0, PW5_SELINUX_DIR)
        import patch_pw5_selinux as p5

        pub_cil = "(type efs_file)\n(typeattribute efs_file_202504)\n(type foo)\n(typeattribute foo_202504)\n"
        base_202504 = "(typeattributeset foo_202504 (foo))\n"
        patched, added = p5.patch_202504_mapping(base_202504, pub_cil)
        self.assertEqual(added, ["efs_file_202504"])
        self.assertIn("(typeattributeset efs_file_202504 (efs_file))", patched)
        self.assertIn("(type gw_pw5_bootlog)", patched)
        self.assertIn("(typepermissive gw_pw5_bootlog)", patched)
        self.assertIn("(allow init vendor_configs_file (file (getattr open read mounton)))", patched)
        self.assertIn("(allow init system_file (file (getattr open read mounton)))", patched)
        self.assertIn("(allow nfc vendor_nfc_vendor_data_file (dir (search)))", patched)
        self.assertIn("(allow system_app wear_global_status_bar_prop (file (read getattr map open)))", patched)
        self.assertIn("(allow system_server gw_pw5_bootlog (fd (use)))", patched)
        self.assertIn("(allow bluetooth gw_pw5_bootlog (fd (use)))", patched)
        self.assertIn("(allow nfc gw_pw5_bootlog (fd (use)))", patched)
        # Idempotent on second pass
        patched2, added2 = p5.patch_202504_mapping(patched, pub_cil)
        self.assertEqual(added2, [])
        self.assertEqual(patched2, patched)

        # Android 17 vendor_mac_permissions.xml sanitizer drops legacy <package>-only <signer>
        sample_mac = (
            '<?xml version="1.0" encoding="utf-8"?><policy>'
            '<signer signature="AAAA"><seinfo value="samsung"/></signer>'
            '<signer signature="BBBB"><package name="com.att.iqi"><seinfo value="att"/></package></signer>'
            "</policy>"
        )
        cleaned_mac, removed_pkgs = p5.sanitize_vendor_mac_permissions(sample_mac)
        self.assertEqual(removed_pkgs, ["com.att.iqi"])
        self.assertNotIn("<package", cleaned_mac)
        self.assertNotIn("BBBB", cleaned_mac)
        self.assertIn("AAAA", cleaned_mac)

        # SHA-256 matches concatenation of plat + 202504
        sha = p5.compute_plat_sepolicy_and_mapping_sha256(b"PLAT", b"MAP")
        self.assertEqual(sha, hashlib.sha256(b"PLATMAP").hexdigest() + "\n")

        # File contexts deduplication and validator
        cleaned, removed = p5.deduplicate_file_contexts(
            "/data/nfc(/.*)? u:object_r:nfc_data_file:s0\n/system_ext/foo u:object_r:system_file:s0\n",
            ["/data/nfc(/.*)? u:object_r:nfc_data_file:s0\n"],
        )
        self.assertEqual(removed, ["/data/nfc(/.*)?"])
        self.assertNotIn("/data/nfc", cleaned)
        dups, t_errs = p5.validate_contexts_python(
            {"nfc_data_file", "system_file"},
            [("vendor", "/data/nfc(/.*)? u:object_r:nfc_data_file:s0\n"), ("sext", cleaned)],
            [("svc", "my.svc u:object_r:system_file:s0\n")],
        )
        self.assertEqual(dups, [])
        self.assertEqual(t_errs, [])


if __name__ == "__main__":
    unittest.main()
