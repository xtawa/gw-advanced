#!/usr/bin/env python3
"""Offline unit tests for SM-L705F DSU pre-adaptation configs, scripts, and EROFS builders."""

import json
import os
import subprocess
import tempfile
import unittest

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
COMMON_DIR = os.path.join(REPO_ROOT, "porting", "common")
PW3_DIR = os.path.join(REPO_ROOT, "porting", "pixel-watch-3")
L7050_DIR = os.path.join(REPO_ROOT, "porting", "l7050-chc")


class TestDsuPreAdaptConfigs(unittest.TestCase):
    def _load_cfg(self, path: str) -> dict:
        with open(path, "r", encoding="utf-8") as fp:
            return json.load(fp)

    def test_pw3_config_safety_invariants(self) -> None:
        cfg = self._load_cfg(os.path.join(PW3_DIR, "preadapt_config.json"))
        sys_cfg = cfg["partitions"]["system"]

        # 1. Must replace PW3 /cache symlink and add Samsung mount points
        self.assertIn("cache", sys_cfg["delete_paths"])
        added_dirs = {d["path"]: d for d in sys_cfg["add_dirs"]}
        for req in ("cache", "efs", "prism", "optics", "omr"):
            self.assertIn(req, added_dirs, f"Missing required SM-L705F mount point /{req}")
            self.assertTrue(added_dirs[req]["selinux"].startswith("u:object_r:"))
        self.assertEqual(added_dirs["cache"]["uid"], 1000)
        self.assertEqual(added_dirs["cache"]["gid"], 2001)
        self.assertEqual(added_dirs["efs"]["selinux"], "u:object_r:efs_file:s0")
        self.assertEqual(added_dirs["prism"]["selinux"], "u:object_r:system_file:s0")
        self.assertEqual(added_dirs["optics"]["selinux"], "u:object_r:vendor_file:s0")
        self.assertEqual(added_dirs["omr"]["selinux"], "u:object_r:omr_file:s0")

        # 2. Must NEVER set ro.debuggable=1 (triggers kgdboc/fiq_debugger on SM-L705F!)
        for pname, pcfg in cfg["partitions"].items():
            for bp, patch in pcfg.get("prop_patches", {}).items():
                self.assertNotEqual(
                    patch.get("set_keys", {}).get("ro.debuggable"),
                    "1",
                    f"ro.debuggable=1 forbidden on SM-L705F ({pname}:{bp})",
                )

        # 3. Must remove hwservicemanager.always_sets_disabled & enable ADB bring-up
        sys_bp = sys_cfg["prop_patches"]["system/build.prop"]
        self.assertIn("hwservicemanager.always_sets_disabled", sys_bp["remove_keys"])
        self.assertEqual(sys_bp["set_keys"]["ro.adb.secure"], "0")
        self.assertEqual(sys_bp["set_keys"]["service.adb.tcp.port"], "5555")
        self.assertEqual(sys_bp["set_keys"]["ro.wear.comms.offload.enabled"], "false")
        self.assertEqual(sys_bp["set_keys"]["config.enable_wristorientation"], "0")
        self.assertEqual(sys_bp["set_keys"]["persist.bluetooth.a2dp_offload.disabled"], "true")
        self.assertEqual(sys_bp["set_keys"]["ro.gw_port.version"], "pw3-dsu-v0.3.3")
        self.assertIn("persist.sys.force_sw_gles", sys_bp["remove_keys"])

        # 3b. Must inject patched 202504.cil, plat_sepolicy_and_mapping.sha256, OMAPI VINTF fragment, and deduped system_ext_file_contexts
        sys_added = {f["path"] for f in sys_cfg["add_files"]}
        self.assertIn("system/etc/selinux/mapping/202504.cil", sys_added)
        self.assertIn("system/etc/selinux/plat_sepolicy_and_mapping.sha256", sys_added)
        self.assertIn("system/etc/vintf/manifest/gw_l705f_omapi.xml", sys_added)
        with open(os.path.join(PW3_DIR, "overlay_files", "gw_l705f_omapi.xml"), encoding="utf-8") as fp:
            omapi_xml = fp.read()
        self.assertIn("<name>android.se.omapi</name>", omapi_xml)
        self.assertIn("<fqname>ISecureElementService/default</fqname>", omapi_xml)
        sext_added = {f["path"] for f in cfg["partitions"]["system_ext"]["add_files"]}
        self.assertIn("etc/selinux/system_ext_file_contexts", sext_added)

        # 4. All overlay files across every partition must exist (or use @BUILD_SELINUX_DIR@) & match hardware contracts
        for pname, pcfg in cfg["partitions"].items():
            for fspec in pcfg.get("add_files", []):
                if "@BUILD_SELINUX_DIR@" not in fspec["source"]:
                    src = os.path.join(PW3_DIR, fspec["source"])
                    self.assertTrue(os.path.isfile(src), f"Missing overlay file ({pname}): {src}")
                self.assertTrue(fspec["selinux"].startswith("u:object_r:"))

        with open(os.path.join(PW3_DIR, "overlay_files", "gpio_keys.kl"), encoding="utf-8") as fp:
            kl = fp.read()
        self.assertIn("key 580", kl)
        self.assertIn("STEM_PRIMARY", kl)

        with open(os.path.join(PW3_DIR, "overlay_files", "s2mpw05-power-keys.kl"), encoding="utf-8") as fp:
            pkl = fp.read()
        self.assertIn("key 116", pkl)
        self.assertIn("POWER", pkl)

        with open(os.path.join(PW3_DIR, "overlay_files", "sec_touchscreen.idc"), encoding="utf-8") as fp:
            idc = fp.read()
        self.assertIn("touch.deviceType = touchScreen", idc)

        with open(os.path.join(PW3_DIR, "overlay_files", "detent_bezel.idc"), encoding="utf-8") as fp:
            bidc = fp.read()
        self.assertIn("device.type = rotaryEncoder", bidc)
        self.assertIn("device.scalingFactor = -1.0", bidc)

        with open(os.path.join(PW3_DIR, "overlay_files", "gw_l705f_port.rc"), encoding="utf-8") as fp:
            rc = fp.read()
        self.assertIn("setprop sys.usb.config mtp,adb", rc)
        self.assertIn("start adbd", rc)
        self.assertIn("restart adbd", rc)

        with open(os.path.join(PW3_DIR, "overlay_files", "build_s5e5535.prop"), encoding="utf-8") as fp:
            hwprop = fp.read()
        self.assertIn("ro.product.bootanim.file=bootanimation-456.zip", hwprop)
        self.assertIn("ro.power.location.x=448", hwprop)
        self.assertIn("ro.stem_primary.location.x=448", hwprop)

        with open(os.path.join(PW3_DIR, "overlay_files", "libnfc-nci.conf"), encoding="utf-8") as fp:
            nfc = fp.read()
        self.assertIn("POLLING_TECH_MASK=0xCF", nfc)
        self.assertIn("HOST_LISTEN_TECH_MASK=0x07", nfc)
        self.assertIn("OFFHOST_LISTEN_TECH_MASK=0x07", nfc)

        with open(
            os.path.join(PW3_DIR, "overlay_files", "audio_policy_configuration_a2dp_offload_disabled.xml"),
            encoding="utf-8",
        ) as fp:
            audio_xml = fp.read()
        self.assertIn('version="7.0"', audio_xml)
        self.assertNotIn("xi:include", audio_xml)
        self.assertNotIn("AUDIO_DEVICE_IN_2MIC", audio_xml)

        prod_cfg = cfg["partitions"]["product"]
        prod_added = {f["path"] for f in prod_cfg["add_files"]}
        self.assertIn("etc/build_s5e5535.prop", prod_added)
        self.assertIn("etc/build_erd5535.prop", prod_added)
        self.assertIn("etc/libnfc-nci.conf", prod_added)
        for dead in (
            "etc/sysconfig/felica_feature.xml",
            "etc/sysconfig/vendor-apex-allowlist-mcudata.xml",
            "etc/sysconfig/eos.xml",
            "etc/sysconfig/ramdump_service_feature.xml",
        ):
            self.assertIn(dead, prod_cfg["delete_paths"])
        # Regression guard: deleted /product/overlay/* RROs MUST be pruned from immutable overlay config XML
        # (otherwise Android 16 Zygote OverlayConfigParser.parseOverlay throws fatal IllegalStateException!)
        self.assertIn("overlay/config/PixelWatchExperience2023AndNewerImmutable-config.xml", prod_added)
        with open(
            os.path.join(PW3_DIR, "overlay_files", "PixelWatchExperience2023AndNewerImmutable-config.xml"),
            encoding="utf-8",
        ) as fp:
            ovl_xml = fp.read()
        self.assertNotIn("com.google.android.grilservice.overlay.pixelwatch", ovl_xml)
        self.assertNotIn("com.google.android.apps.scone.coex.overlay.pixelwatch", ovl_xml)
        self.assertIn("PixelWatchExperience2022AndNewerImmutable-config.xml", ovl_xml)
        self.assertIn("ro.product.ab_ota_partitions", prod_cfg["prop_patches"]["etc/build.prop"]["remove_keys"])


    def test_l7050_chc_config_safety_invariants(self) -> None:
        cfg = self._load_cfg(os.path.join(L7050_DIR, "preadapt_config.json"))
        sys_cfg = cfg["partitions"]["system"]
        for pname, pcfg in cfg["partitions"].items():
            for bp, patch in pcfg.get("prop_patches", {}).items():
                self.assertNotEqual(
                    patch.get("set_keys", {}).get("ro.debuggable"),
                    "1",
                    f"ro.debuggable=1 forbidden on SM-L705F ({pname}:{bp})",
                )
        sys_bp = sys_cfg["prop_patches"]["system/build.prop"]
        self.assertEqual(sys_bp["set_keys"]["ro.adb.secure"], "0")
        self.assertEqual(sys_bp["set_keys"]["persist.sys.checkin_mediator_supported"], "false")
        for fspec in sys_cfg["add_files"]:
            src = os.path.join(L7050_DIR, fspec["source"])
            self.assertTrue(os.path.isfile(src), f"Missing overlay file: {src}")

    def test_shell_scripts_posix_syntax_and_safety_guards(self) -> None:
        for rel in (
            "porting/common/dsu_install_on_watch.sh",
            "porting/common/dsu_stage2_loopback.sh",
            "porting/pixel-watch-3/install.sh",
            "porting/pixel-watch-3/wipe_dsu.sh",
            "porting/oppo-watch-x2-cn/install.sh",
            "porting/oppo-watch-x2-cn/wipe_dsu.sh",
        ):
            full = os.path.join(REPO_ROOT, rel)
            subprocess.run(["sh", "-n", full], check=True)
        for rel in (
            "porting/common/add_avb_hashtree_footer.sh",
            "porting/pixel-watch-3/build_dsu_bundle.sh",
            "porting/l7050-chc/build_dsu_bundle.sh",
            "porting/oppo-watch-x2-cn/build_dsu_bundle.sh",
        ):
            full = os.path.join(REPO_ROOT, rel)
            subprocess.run(["bash", "-n", full], check=True)

        # Ensure all 3 DSU builders append verified AVB hashtree footers (prevents dm-verity -E2BIG panic!)
        for rel in (
            "porting/pixel-watch-3/build_dsu_bundle.sh",
            "porting/l7050-chc/build_dsu_bundle.sh",
            "porting/oppo-watch-x2-cn/build_dsu_bundle.sh",
        ):
            with open(os.path.join(REPO_ROOT, rel), encoding="utf-8") as fp:
                btxt = fp.read()
            self.assertIn("add_avb_hashtree_footer.sh", btxt, f"Missing AVB hashtree footer step in {rel}")

        # Ensure one-tap install.sh includes the SELinux gsid Binder-FD workaround + restore trap
        for rel in ("porting/pixel-watch-3/install.sh", "porting/oppo-watch-x2-cn/install.sh"):
            with open(os.path.join(REPO_ROOT, rel), encoding="utf-8") as fp:
                itxt = fp.read()
            self.assertIn("setenforce 0", itxt)
            self.assertIn("trap restore_selinux EXIT INT TERM", itxt)
            self.assertIn("gsi_tool cancel", itxt)

        with open(os.path.join(COMMON_DIR, "dsu_install_on_watch.sh"), encoding="utf-8") as fp:
            installer = fp.read()
        self.assertIn("--no-reboot", installer)
        self.assertIn("--single-boot", installer)
        self.assertIn("sha256sum -c SHA256SUMS.txt", installer)
        self.assertIn('INSTALL_DIR="/data/gsi/dsu/"', installer)
        self.assertIn("df -Pk /data", installer)
        self.assertNotIn("dd if=", installer)
        # Regression guards for 32-bit Android mksh/toybox overflow (>2 GiB): forbid $((...)) and wc -c
        code_lines = "\n".join(
            ln for ln in installer.splitlines() if not ln.lstrip().startswith("#")
        )
        self.assertNotIn("$((", code_lines, "32-bit mksh $((...)) overflows at 2 GiB; use awk instead")
        self.assertNotIn("wc -c", code_lines, "32-bit Android toybox wc -c overflows at 2 GiB; use stat -c%s instead")
        self.assertIn("stat -c%s", code_lines)

        # Verify 64-bit awk math expressions directly for >2 GiB sizes (L7050 system.img + 4 GiB userdata)
        ud_bytes = subprocess.check_output(
            ["awk", "-v", "g=4", 'BEGIN { printf "%.0f", g * 1073741824 }'], text=True
        ).strip()
        self.assertEqual(ud_bytes, "4294967296")
        subprocess.run(
            ["awk", "-v", "s=2812628992", "BEGIN { exit !((s + 0) > 0 && ((s + 0) % 4096) == 0) }"],
            check=True,
        )
        res_bad = subprocess.run(
            ["awk", "-v", "s=2812628993", "BEGIN { exit !((s + 0) > 0 && ((s + 0) % 4096) == 0) }"],
            check=False,
        )
        self.assertNotEqual(res_bad.returncode, 0)
        need_kb = subprocess.check_output(
            [
                "awk", "-v", "u=4294967296", "-v", "a=2812628992", "-v", "b=71094272", "-v", "c=364707840",
                'BEGIN { printf "%.0f", (u + a + b + c + 1073741824) / 1024 }',
            ],
            text=True,
        ).strip()
        self.assertEqual(need_kb, "8415176")

    def test_pax_tar_binary_xattr_and_erofs_roundtrip(self) -> None:
        import sys
        sys.path.insert(0, COMMON_DIR)
        from ext4_to_erofs_preadapt import write_pax_entry
        from erofs_to_erofs_preadapt import ErofsImage

        cap_val = bytes.fromhex("01000002c0000000000000000000000000000000")
        with tempfile.TemporaryDirectory() as td:
            tar_p = os.path.join(td, "test.tar")
            img_p = os.path.join(td, "test.erofs")
            with open(tar_p, "wb") as fp:
                write_pax_entry(
                    fp, "./", 0o755, 0, 0, b"5",
                    xattrs={b"security.selinux": b"u:object_r:rootfs:s0"},
                )
                write_pax_entry(
                    fp, "bin/", 0o755, 0, 2000, b"5",
                    xattrs={b"security.selinux": b"u:object_r:system_file:s0"},
                )
                write_pax_entry(
                    fp, "bin/run-as", 0o750, 0, 2000, b"0",
                    data=b"ELF_DUMMY_PAYLOAD",
                    xattrs={
                        b"security.selinux": b"u:object_r:runas_exec:s0",
                        b"security.capability": cap_val,
                    },
                )
                write_pax_entry(
                    fp, "bin/sh-link", 0o777, 0, 0, b"2",
                    linkname="/system/bin/sh",
                    xattrs={b"security.selinux": b"u:object_r:system_file:s0"},
                )
                fp.write(b"\x00" * 1024)

            subprocess.run(["mkfs.erofs", "--tar=f", "-T0", "--quiet", img_p, tar_p], check=True)
            subprocess.run(["fsck.erofs", "--extract", img_p], check=True, stdout=subprocess.DEVNULL)

            eimg = ErofsImage(img_p)
            try:
                root = eimg.read_inode(eimg.root_nid)
                self.assertEqual(root["xattrs"][b"security.selinux"], b"u:object_r:rootfs:s0")
                top = {n: nid for n, nid, _ in eimg.iter_dir(root)}
                bdir = eimg.read_inode(top["bin"])
                ents = {n: nid for n, nid, _ in eimg.iter_dir(bdir)}
                runas = eimg.read_inode(ents["run-as"])
                self.assertEqual(runas["uid"], 0)
                self.assertEqual(runas["gid"], 2000)
                self.assertEqual(runas["mode"] & 0o7777, 0o750)
                self.assertEqual(runas["xattrs"][b"security.selinux"], b"u:object_r:runas_exec:s0")
                self.assertEqual(runas["xattrs"][b"security.capability"], cap_val)
                self.assertEqual(eimg.read_data(runas), b"ELF_DUMMY_PAYLOAD")
                link = eimg.read_inode(ents["sh-link"])
                self.assertEqual(eimg.read_data(link), b"/system/bin/sh")
            finally:
                eimg.close()

    def test_pw3_selinux_patcher_unit(self) -> None:
        import importlib.util

        patcher_path = os.path.join(PW3_DIR, "selinux", "patch_pw3_selinux.py")
        spec = importlib.util.spec_from_file_location("patch_pw3_selinux", patcher_path)
        self.assertIsNotNone(spec)
        assert spec and spec.loader
        mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(mod)

        pw3_map = "(typeattributeset init_202504 (init))\n"
        pub = (
            "(type init)\n(typeattribute init_202504)\n"
            "(type tzdaemon_prop)\n(typeattribute tzdaemon_prop_202504)\n"
            "(type hal_tee_service)\n(typeattribute hal_tee_service_202504)\n"
            "(typeattribute base_typeattr_1_202504)\n"
        )
        patched, added = mod.patch_202504_mapping(pw3_map, pub)
        self.assertEqual(added, ["hal_tee_service_202504", "tzdaemon_prop_202504"])
        self.assertIn("(typeattributeset tzdaemon_prop_202504 (tzdaemon_prop))", patched)
        self.assertIn("(typeattributeset hal_tee_service_202504 (hal_tee_service))", patched)
        self.assertNotIn("base_typeattr_1_202504", patched)
        # Idempotent
        patched2, added2 = mod.patch_202504_mapping(patched, pub)
        self.assertEqual(added2, [])
        self.assertEqual(patched2, patched)

        # File contexts dedup removes /data/nfc(/.*)? present in vendor_file_contexts
        sext_fc = "# header\n/data/nfc(/.*)? u:object_r:nfc_data_file:s0\n/system_ext/bin/foo u:object_r:system_file:s0\n"
        vend_fc = "/data/nfc(/.*)? u:object_r:nfc_data_file:s0\n"
        cleaned, removed = mod.deduplicate_file_contexts(sext_fc, [vend_fc])
        self.assertEqual(removed, ["/data/nfc(/.*)?"])
        self.assertNotIn("/data/nfc(/.*)?", cleaned)
        self.assertIn("/system_ext/bin/foo", cleaned)

        # SHA-256 matches concatenation of plat_sepolicy.cil + 202504.cil
        import hashlib
        expected = hashlib.sha256(b"PLAT" + b"MAP").hexdigest() + "\n"
        self.assertEqual(mod.compute_plat_sepolicy_and_mapping_sha256(b"PLAT", b"MAP"), expected)


if __name__ == "__main__":
    unittest.main()
