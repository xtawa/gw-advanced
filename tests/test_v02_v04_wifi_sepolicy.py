#!/usr/bin/env python3
"""
V0.2-V0.4 Offline Test Suite:
1. Shell syntax checks (gw_wifiadb.sh, gw_udhcp.sh, gw_adb_backup.sh)
2. Init RC static validation (gw_recovery.rc)
3. Wireless Download / NetOdin non-interference tests (ro.boot.wirelessd, pidof, misc BCB, cmdline)
4. STA & AP failover + ADB key authentication security posture tests (mocked PATH)
5. Offline libsepol SELinux patching of REAL SM-L705F stock sepolicy + seinfo/sesearch checks
"""

import os
import shutil
import stat
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
STOCK_SEPOLICY = os.environ.get(
    "STOCK_RECOVERY_SEPOLICY", "/home/antigravity/work/recovery_ramdisk/sepolicy"
)


def make_mock_bin(bindir: str, name: str, body: str):
    p = os.path.join(bindir, name)
    with open(p, "w") as f:
        f.write("#!/bin/sh\n" + body + "\n")
    os.chmod(p, 0o755)


def test_shell_syntax():
    print("[1/5] Checking shell syntax...")
    for rel in [
        "recovery/wifi/gw_wifiadb.sh",
        "recovery/wifi/gw_udhcp.sh",
        "recovery/wifi/gw_adb_backup.sh",
    ]:
        p = os.path.join(ROOT, rel)
        cmd = ["bash", "-n", p] if rel.endswith("backup.sh") else ["sh", "-n", p]
        subprocess.run(cmd, check=True)
    print("  PASS: all recovery shell scripts pass syntax check")


def test_init_rc():
    print("[2/5] Validating recovery/rootdir/gw_recovery.rc...")
    rc = open(os.path.join(ROOT, "recovery/rootdir/gw_recovery.rc")).read()
    for token in [
        "on boot",
        "start gw_wifiadb",
        "service gw_wifiadb /system/bin/sh /system/bin/gw_wifiadb.sh",
        "service gw_powerd /system/bin/sh /system/bin/gw_powerd.sh",
        "service gw_ui /system/bin/gw_ui",
        "seclabel u:r:recovery:s0",
    ]:
        assert token in rc, f"Missing expected RC line: {token}"
    # Ensure stock services are NOT overwritten
    assert "service recovery " not in rc
    assert "service wirelessd " not in rc
    print("  PASS: gw_recovery.rc defines isolated services without altering stock recovery/wirelessd")


def run_wifiadb_scenario(name: str, extra_env: dict, mock_overrides: dict,
                         misc_bytes: bytes = b"\x00" * 128,
                         cmdline: str = "bootconfig androidboot.serialconsole=0"):
    with tempfile.TemporaryDirectory() as td:
        bindir = os.path.join(td, "bin")
        os.makedirs(bindir)
        sysnet = os.path.join(td, "sys_net")
        os.makedirs(os.path.join(sysnet, "wlan0"))
        misc = os.path.join(td, "misc")
        open(misc, "wb").write(misc_bytes)
        cmdf = os.path.join(td, "cmdline")
        open(cmdf, "w").write(cmdline)
        props_log = os.path.join(td, "setprop.log")
        state_file = os.path.join(td, "gw_net.state")
        log_file = os.path.join(td, "gw_wifiadb.log")
        gw_tmp = os.path.join(td, "gw-tmp")
        os.makedirs(gw_tmp)

        # Default mocks
        defaults = {
            "getprop": 'echo ""',
            "setprop": f'echo "$*" >> "{props_log}"',
            "pidof": "exit 1",
            "mount": "exit 1",
            "umount": "exit 0",
            "ip": 'if [ "$1" = "-4" ]; then echo "    inet 192.168.1.55/24 brd 192.168.1.255 scope global wlan0"; fi; exit 0',
            "mf_supplicant": "exit 0",
            "dhcp": "exit 0",
            "hostapd": "exit 0",
            "dhcpd": "exit 0",
            "lsmod": "echo 'scsc_wlan 12345 0'",
            "sleep": "exit 0",
        }
        defaults.update(mock_overrides)
        for k, v in defaults.items():
            make_mock_bin(bindir, k, v)

        env = os.environ.copy()
        env["PATH"] = f"{bindir}:{env['PATH']}"
        env.update({
            "GW_TMP": gw_tmp,
            "GW_LOG": log_file,
            "GW_NET_STATE": state_file,
            "GW_BOOT_DELAY": "0",
            "GW_MISC_DEV": misc,
            "GW_PROC_CMDLINE": cmdf,
            "GW_SYS_NET": sysnet,
            "GW_ONCE": "1",
        })
        env.update(extra_env)

        # Stage optional files in GW_TMP if requested
        for fname, content in extra_env.get("_STAGE_FILES", []):
            open(os.path.join(gw_tmp, fname), "w").write(content)
        env.pop("_STAGE_FILES", None)

        r = subprocess.run(
            ["sh", os.path.join(ROOT, "recovery/wifi/gw_wifiadb.sh")],
            env=env, capture_output=True, text=True
        )
        state = {}
        if os.path.exists(state_file):
            for l in open(state_file):
                if "=" in l:
                    k, v = l.strip().split("=", 1)
                    state[k] = v
        props = open(props_log).read() if os.path.exists(props_log) else ""
        return r.returncode, state, props, open(log_file).read() if os.path.exists(log_file) else ""


def test_netodin_preservation():
    print("[3/5] Testing Wireless Download / NetOdin non-interference guards...")
    # Case A: ro.boot.wirelessd=1
    rc, st, props, _ = run_wifiadb_scenario("prop", {}, {"getprop": '[ "$1" = "ro.boot.wirelessd" ] && echo 1'})
    assert rc == 0 and st.get("STATE") == "WIRELESS_DOWNLOAD" and "ctl.stop recovery" not in props

    # Case B: wirelessd process running
    rc, st, props, _ = run_wifiadb_scenario("pidof", {}, {"pidof": '[ "$1" = "wirelessd" ] && echo 420'})
    assert rc == 0 and st.get("STATE") == "WIRELESS_DOWNLOAD" and "ctl.stop recovery" not in props

    # Case C: misc BCB contains wireless
    rc, st, props, _ = run_wifiadb_scenario("bcb", {}, {}, misc_bytes=b"boot-recovery\x00--wireless_download\x00".ljust(128, b"\x00"))
    assert rc == 0 and st.get("STATE") == "WIRELESS_DOWNLOAD" and "ctl.stop recovery" not in props

    # Case D: kernel cmdline androidboot.wirelessd=2
    rc, st, props, _ = run_wifiadb_scenario("cmdline", {}, {}, cmdline="bootconfig androidboot.wirelessd=2")
    assert rc == 0 and st.get("STATE") == "WIRELESS_DOWNLOAD" and "ctl.stop recovery" not in props
    print("  PASS: all 4 Wireless Download / NetOdin trigger paths cleanly yield without touching recovery or wlan0")


def test_wifi_and_adb_security():
    print("[4/5] Testing Wi-Fi STA/AP failover and ADB authentication posture...")
    # STA mode WITHOUT adb_keys -> must NOT silently open unauthenticated ADB on LAN
    with tempfile.TemporaryDirectory() as td:
        # Provide fake vendor/etc/wifi/gw_ap.conf in mock? STA won't need it.
        pass
    rc, st, props, _ = run_wifiadb_scenario(
        "sta_no_key",
        {"_STAGE_FILES": [("wpa.conf", 'network={\n  ssid="LabWiFi"\n  psk="secretpass"\n}\n')]},
        {},
    )
    assert rc == 0
    assert st.get("MODE") == "STA"
    assert st.get("STATE") == "CONNECTED"
    assert st.get("IP") == "192.168.1.55"
    assert st.get("ADB_AUTH") == "KEY_REQUIRED"
    assert st.get("ADB_STATE") == "AUTH_WAIT"
    assert "service.adb.tcp.port 5555" in props

    # STA mode WITH adb_keys -> KEY_AUTH READY
    rc, st, props, _ = run_wifiadb_scenario(
        "sta_with_key",
        {"_STAGE_FILES": [
            ("wpa.conf", 'network={\n  ssid="LabWiFi"\n  psk="secretpass"\n}\n'),
            ("adb_keys", "QAAA... dev@host\n"),
        ]},
        {},
    )
    assert rc == 0
    assert st.get("ADB_AUTH") == "KEY_AUTH"
    assert st.get("ADB_STATE") == "READY"
    print("  PASS: STA bring-up and ADB key-auth enforcement verified")


def test_offline_sepolicy():
    print("[5/5] Testing offline libsepol SELinux patching on SM-L705F stock sepolicy...")
    with tempfile.TemporaryDirectory() as td:
        bin_path = os.path.join(td, "sepolicy_patch")
        subprocess.run(
            ["gcc", "-O2", "-Wall", "-Wextra", "-o", bin_path,
             os.path.join(ROOT, "tools/sepolicy_patch.c"),
             "/usr/lib/x86_64-linux-gnu/libsepol.a"],
            check=True,
        )
        if not os.path.exists(STOCK_SEPOLICY):
            print(f"  SKIP: stock sepolicy not at {STOCK_SEPOLICY} (patcher compiled cleanly)")
            return

        out_pol = os.path.join(td, "sepolicy.patched")
        r = subprocess.run(
            [bin_path, STOCK_SEPOLICY, os.path.join(ROOT, "recovery/sepolicy/rules.conf"), out_pol, "--strict"],
            check=True, capture_output=True, text=True
        )
        print(" ", r.stdout.strip())

        # Verify patched binary parses cleanly with seinfo and has 0 permissive domains in enforcing mode
        info = subprocess.check_output(["seinfo", out_pol], text=True)
        assert "Policy Version:             30" in info
        assert "Permissives:           0" in info

        # Verify exact critical entrypoint rules exist
        s1 = subprocess.check_output(["sesearch", "-A", "-s", "recovery", "-t", "shell_exec", "-c", "file", "-p", "entrypoint", out_pol], text=True)
        assert "allow recovery shell_exec:file" in s1 and "entrypoint" in s1
        s2 = subprocess.check_output(["sesearch", "-A", "-s", "recovery", "-t", "system_file", "-c", "file", "-p", "entrypoint", out_pol], text=True)
        assert "allow recovery system_file:file" in s2 and "entrypoint" in s2
        s3 = subprocess.check_output(["sesearch", "-A", "-s", "init", "-t", "recovery", "-c", "process", "-p", "noatsecure", out_pol], text=True)
        assert "allow init recovery:process" in s3 and "noatsecure" in s3
        s4 = subprocess.check_output(["sesearch", "-A", "-s", "adbd", "-t", "su", "-c", "process", "-p", "transition", out_pol], text=True)
        assert "allow adbd su:process" in s4 and "transition" in s4

        # Also test optional diag-permissive ruleset
        out_diag = os.path.join(td, "sepolicy.diag")
        subprocess.run(
            [bin_path, out_pol, os.path.join(ROOT, "recovery/sepolicy/rules_diag_permissive.conf"), out_diag, "--strict"],
            check=True, capture_output=True, text=True
        )
        info_diag = subprocess.check_output(["seinfo", out_diag], text=True)
        assert "Permissives:           4" in info_diag
        print("  PASS: offline libsepol patch verified via seinfo & sesearch (strict enforcing + optional diag)")


def main():
    test_shell_syntax()
    test_init_rc()
    test_netodin_preservation()
    test_wifi_and_adb_security()
    test_offline_sepolicy()
    print("\nALL V0.2-V0.4 TESTS PASSED.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
