#!/usr/bin/env python3
"""
V0.2-V0.4 Offline Test Suite (hardened after P0/P1 audit):
1. Shell syntax checks + toybox toolset audit (verifies NO awk dependency)
2. Init RC static validation (gw_recovery.rc)
3. Wireless Download / NetOdin non-interference tests (ro.boot.wirelessd, pidof, NUL-padded 1024B misc BCB, cmdline)
4. STA key blocking (BLOCKED_NO_KEY), STA key auth, AP fallback, and mock /proc/net/tcp client counting
5. Offline libsepol SELinux patching of REAL SM-L705F stock sepolicy + P0-1/P0-2/P0-3/P1-1 sesearch assertions
"""

import os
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


def test_shell_syntax_and_toybox():
    print("[1/5] Checking shell syntax and toybox compatibility (no awk)...")
    for rel in [
        "recovery/wifi/gw_wifiadb.sh",
        "recovery/wifi/gw_udhcp.sh",
        "recovery/wifi/gw_adb_backup.sh",
        "recovery/power/gw_powerd.sh",
    ]:
        p = os.path.join(ROOT, rel)
        cmd = ["bash", "-n", p] if rel.endswith("backup.sh") else ["sh", "-n", p]
        subprocess.run(cmd, check=True)
        if not rel.endswith("backup.sh"):
            src = open(p).read()
            # Ensure on-device scripts never invoke `awk` (absent from SM-L705F recovery toybox)
            for line in src.splitlines():
                s = line.strip()
                if s.startswith("#"):
                    continue
                assert "awk " not in s and "\tawk" not in s, f"Disallowed awk call in {rel}: {s}"
    print("  PASS: all recovery shell scripts pass syntax check with zero awk dependencies")


def test_init_rc():
    print("[2/5] Validating recovery/rootdir/gw_recovery.rc...")
    rc = open(os.path.join(ROOT, "recovery/rootdir/gw_recovery.rc")).read()
    for token in [
        "on boot",
        "start gw_wifiadb",
        "service gw_wifiadb /system/bin/sh /system/bin/gw_wifiadb.sh",
        "service gw_powerd /system/bin/sh /system/bin/gw_powerd.sh",
        "service gw_ui /system/bin/gw_ui",
        "service gw_httpd /system/bin/gw_httpd",
        "seclabel u:r:recovery:s0",
    ]:
        assert token in rc, f"Missing expected RC line: {token}"
    assert "service recovery " not in rc
    assert "service wirelessd " not in rc
    print("  PASS: gw_recovery.rc defines isolated services without altering stock recovery/wirelessd")


def run_wifiadb_scenario(name: str, extra_env: dict, mock_overrides: dict,
                         misc_bytes: bytes = b"\x00" * 1024,
                         cmdline: str = "bootconfig androidboot.serialconsole=0"):
    with tempfile.TemporaryDirectory() as td:
        bindir = os.path.join(td, "bin")
        os.makedirs(bindir)
        sysnet = os.path.join(td, "sys_net")
        os.makedirs(sysnet)
        if not extra_env.get("_DELAY_WLAN"):
            os.mkdir(os.path.join(sysnet, "wlan0"))
        misc = os.path.join(td, "misc")
        open(misc, "wb").write(misc_bytes)
        cmdf = os.path.join(td, "cmdline")
        open(cmdf, "w").write(cmdline)
        tcpf = os.path.join(td, "proc_tcp")
        open(tcpf, "w").write(
            "  sl  local_address rem_address   st tx_queue rx_queue\n"
            "   0: 2A0AA8C0:15B3 010AA8C0:C123 01 00000000:00000000\n"
            "   1: 00000000:15B3 00000000:0000 0A 00000000:00000000\n"
        )
        props_log = os.path.join(td, "setprop.log")
        state_file = os.path.join(td, "gw_net.state")
        log_file = os.path.join(td, "gw_wifiadb.log")
        gw_tmp = os.path.join(td, "gw-tmp")
        os.makedirs(gw_tmp)
        prod_keys = os.path.join(td, "prod_adb_keys")
        data_keys = os.path.join(td, "data_adb_keys")

        defaults = {
            "getprop": 'echo ""',
            "setprop": f'echo "$*" >> "{props_log}"',
            "pidof": "exit 1",
            "mount": "exit 1",
            "umount": "exit 0",
            "ip": 'if [ "$2" = add ]; then touch "$GW_TMP/ap_ip"; fi; if [ "$1" = "-4" ]; then addr=192.168.1.55; [ ! -e "$GW_TMP/ap_ip" ] || addr=192.168.49.1; echo "    inet $addr/24"; fi; exit 0',
            "mf_supplicant": "exit 0",
            "dhcp": "exit 0",
            "hostapd": '/bin/sleep 0.6 </dev/null >/dev/null 2>&1 & echo "$!" > "$3"',
            "dhcpd": 'exec /bin/sleep 0.3',
            "lsmod": "echo 'scsc_wlan 12345 0'",
            "sleep": "exit 0",
            "usleep": "exit 0",
            # Explicitly block awk in mock PATH to verify zero awk usage
            "awk": 'echo "FORBIDDEN: awk is absent in SM-L705F recovery" >&2; exit 127',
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
            "GW_PROC_TCP": tcpf,
            "GW_SYS_NET": sysnet,
            "GW_AP_CONF_BASE": os.path.join(ROOT, "recovery/wifi/gw_ap.conf"),
            "GW_DHCPD_CONF_BASE": os.path.join(ROOT, "recovery/wifi/gw_dhcpd.conf"),
            "GW_ADB_KEYS_PROD": prod_keys,
            "GW_ADB_KEYS_DATA": data_keys,
            "GW_ONCE": "1",
        })
        env.update(extra_env)

        for fname, content in extra_env.get("_STAGE_FILES", []):
            open(os.path.join(gw_tmp, fname), "w").write(content)
        env.pop("_STAGE_FILES", None)
        env.pop("_DELAY_WLAN", None)

        # Isolate daemon pidfiles and test sockets from other scenarios.
        script = open(os.path.join(ROOT, "recovery/wifi/gw_wifiadb.sh")).read()
        script = script.replace("/tmp/", td + "/")
        r = subprocess.run(
            ["sh", "-c", script],
            env=env, capture_output=True, text=True, timeout=10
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
    rc, st, props, _ = run_wifiadb_scenario("prop", {}, {"getprop": '[ "$1" = "ro.boot.wirelessd" ] && echo 1'})
    assert rc == 0 and st.get("STATE") == "WIRELESS_DOWNLOAD" and "ctl.stop recovery" not in props and "ctl.start gw_httpd" not in props

    rc, st, props, _ = run_wifiadb_scenario("pidof", {}, {"pidof": '[ "$1" = "wirelessd" ] && echo 420'})
    assert rc == 0 and st.get("STATE") == "WIRELESS_DOWNLOAD" and "ctl.stop recovery" not in props and "ctl.start gw_httpd" not in props

    # BCB with recovery args placed after offset 64 + NUL bytes (tests P1-2 fix!)
    bcb = (b"boot-recovery" + b"\x00" * 70 + b"recovery\n--wireless_download\n").ljust(1024, b"\x00")
    rc, st, props, _ = run_wifiadb_scenario("bcb_offset", {}, {}, misc_bytes=bcb)
    assert rc == 0 and st.get("STATE") == "WIRELESS_DOWNLOAD" and "ctl.stop recovery" not in props and "ctl.start gw_httpd" not in props

    rc, st, props, _ = run_wifiadb_scenario("cmdline", {}, {}, cmdline="bootconfig androidboot.wirelessd=2")
    assert rc == 0 and st.get("STATE") == "WIRELESS_DOWNLOAD" and "ctl.stop recovery" not in props and "ctl.start gw_httpd" not in props
    print("  PASS: all 4 Wireless Download trigger paths cleanly yield without starting gw_ui/gw_httpd")


def test_wifi_and_adb_security():
    print("[4/5] Testing STA interactive prompt mode, STA key+prompt, AP fallback, and gw_httpd launch...")
    # v1.0: STA mode WITHOUT pre-provisioned adb_keys enters INTERACTIVE prompt mode (gated by gw_ui /dev/socket/adbd)
    rc, st, props, _ = run_wifiadb_scenario(
        "sta_interactive_prompt",
        {"_STAGE_FILES": [("wpa.conf", 'network={\n  ssid="LabWiFi"\n  psk="secretpass"\n}\n')]},
        {},
    )
    assert rc == 0
    assert st.get("MODE") == "STA" and st.get("STATE") == "CONNECTED"
    assert st.get("ADB_AUTH") == "INTERACTIVE" and st.get("ADB_STATE") == "PROMPT_READY"
    assert "service.adb.tcp.port 5555" in props
    assert "ctl.start gw_httpd" in props

    assert not st["ADB_LISTEN"]  # missing adbd, even if a socket exists
    rc, st, _, _ = run_wifiadb_scenario("listen", {}, {
        "pidof": 'test "$1" = adbd'
    })
    assert rc == 0 and st["ADB_LISTEN"] == "5555" and st["ADB_CLIENTS"] == "1"
    rc, st, _, _ = run_wifiadb_scenario("other_port", {"GW_ADB_PORT": "5560"}, {
        "pidof": 'test "$1" = adbd'
    })
    assert rc == 0 and not st["ADB_LISTEN"] and st["ADB_CLIENTS"] == "0"

    # STA mode WITH adb_keys -> KEY+PROMPT READY + TCP 5555 enabled
    rc, st, props, _ = run_wifiadb_scenario(
        "sta_with_key",
        {"_STAGE_FILES": [
            ("wpa.conf", 'network={\n  ssid="LabWiFi"\n  psk="secretpass"\n}\n'),
            ("adb_keys", "QAAA... dev@host\n"),
        ]},
        {},
    )
    assert rc == 0
    assert st.get("ADB_AUTH") == "KEY+PROMPT" and st.get("ADB_STATE") == "READY"
    assert "service.adb.tcp.port 5555" in props

    # AP fallback mode (no wpa.conf) -> AP_ACTIVE with GWULTRA-REC-XXXX & 192.168.49.1
    rc, st, props, _ = run_wifiadb_scenario("ap_fallback", {}, {})
    assert rc == 0
    assert st.get("MODE") == "AP" and st.get("STATE") == "AP_ACTIVE"
    assert st.get("IP") == "192.168.49.1"
    assert st.get("SSID", "").startswith("GWULTRA-REC-")
    assert st.get("ADB_AUTH") == "INTERACTIVE" and st.get("ADB_STATE") == "PROMPT_READY"
    assert "ctl.start gw_httpd" in props
    print("  PASS: STA interactive prompt, STA key+prompt, AP fallback, and gw_httpd verified with awk disabled")


def test_wifi_failures():
    rc, st, _, log = run_wifiadb_scenario("late_wlan", {"_DELAY_WLAN": "1"}, {
        "sleep": 'mkdir -p "$GW_SYS_NET/wlan0"'
    })
    assert rc == 0 and st["STATE"] == "AP_ACTIVE" and "state=DRIVER" in log
    rc, st, _, _ = run_wifiadb_scenario("no_wlan", {"GW_SYS_NET": "/nonexistent/gw-test"}, {})
    assert rc != 0 and st["NOTE"] == "No wlan0" and not st["IP"]
    for name, override, note in [
        ("ap_crash", {"hostapd": "exit 0"}, "AP start failed"),
        ("no_addr", {"ip": 'if [ "$2" = add ]; then exit 1; fi'}, "AP address failed"),
        ("dhcpd_exit", {"dhcpd": "exit 1", "sleep": 'exec /bin/sleep 0.03'}, "AP daemon exited"),
    ]:
        rc, st, _, _ = run_wifiadb_scenario(name, {}, override)
        assert rc != 0 and st["STATE"] == "ERROR" and st["NOTE"] == note and not st["IP"]
    rc, st, _, _ = run_wifiadb_scenario("sta_fallback", {"_STAGE_FILES": [
        ("wpa.conf", 'network={}') ]}, {"mf_supplicant": "exit 1"})
    assert rc == 0 and st["STATE"] == "AP_ACTIVE"
    rc, st, _, _ = run_wifiadb_scenario("wlan1", {}, {
        "hostapd": 'if grep -q "^interface=wlan0" "$4"; then mkdir -p "$GW_SYS_NET/wlan1"; exit 1; fi; /bin/sleep 0.6 </dev/null >/dev/null 2>&1 & echo "$!" > "$3"'
    })
    assert rc == 0 and st["IFACE"] == "wlan1" and st["STATE"] == "AP_ACTIVE"


def test_offline_sepolicy():
    print("[5/5] Testing offline libsepol SELinux patching + v1.0 rule assertions...")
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

        info = subprocess.check_output(["seinfo", out_pol], text=True)
        assert "Policy Version:             30" in info
        assert "Permissives:           0" in info

        checks = [
            ("recovery", "shell_exec", "file", "entrypoint"),
            ("recovery", "system_file", "file", "entrypoint"),
            ("init", "recovery", "process", "noatsecure"),
            ("recovery", "adbd_config_prop", "property_service", "set"),     # P0-1
            ("recovery", "ctl_adbd_prop", "property_service", "set"),        # RC3
            ("recovery", "rootfs", "file", "write"),                          # P0-2
            ("recovery", "adb_keys_file", "file", "write"),                   # P0-2
            ("recovery", "port", "tcp_socket", "name_bind"),                  # v1.0 gw_httpd :8080
            ("recovery", "node", "tcp_socket", "node_bind"),                  # v1.0 gw_httpd :8080
            ("recovery", "adbd_socket", "sock_file", "write"),                # v1.0 gw_ui /dev/socket/adbd
            ("recovery", "su", "unix_stream_socket", "connectto"),            # v1.0 gw_ui -> su-hosted adbd
            ("recovery", "adbd", "unix_stream_socket", "connectto"),          # v1.0 gw_ui -> adbd
            ("recovery", "init", "unix_stream_socket", "connectto"),          # v1.0 gw_ui -> init socket
            ("recovery", "tmpfs", "file", "lock"),                            # v1.0 gw_httpd flock
            ("recovery", "tmpfs", "dir", "mounton"),                          # v1.0 /cache persist
            ("recovery", "labeledfs", "filesystem", "mount"),                 # v1.0 /cache persist
            ("adbd", "su", "process", "transition"),                          # P0-3
            ("adbd", "su", "process", "dyntransition"),                       # RC3 P0-A
            ("adbd", "tmpfs", "file", "write"),                               # RC3 P0
            ("su", "su", "tcp_socket", "listen"),                             # RC3 P0-B
            ("su", "port", "tcp_socket", "name_bind"),                        # RC3 P0-B
            ("su", "node", "tcp_socket", "node_bind"),                        # RC3 P0-B
            ("su", "adb_keys_file", "file", "read"),                          # RC3 P0-B
            ("su", "adbd_config_prop", "file", "read"),                       # RC3 P0-B
            ("su", "functionfs", "file", "write"),                            # RC3 P0-B
            ("su", "ffs_control_prop", "property_service", "set"),            # RC3 P0-B
            ("su", "proc_last_kmsg", "file", "read"),                         # RC3 diagnostics
            ("su", "sysfs_battery", "file", "read"),                          # RC3 Pro-audit P1-1
            ("su", "cache_file", "dir", "mounton"),                           # RC3 Pro-audit P1-2
            ("su", "tmpfs", "dir", "mounton"),                                # RC3 Pro-audit P1-2
            ("su", "recovery_block_device", "blk_file", "write"),             # P0-3
            ("su", "tmpfs", "file", "write"),                                 # P0-3
            ("su", "system_file", "file", "execute_no_trans"),                # P0-3
            ("recovery", "proc_modules", "file", "read"),                     # P1-1
            ("recovery", "proc_cmdline", "file", "read"),                     # RC3
            ("recovery", "proc_net_tcp_udp", "file", "read"),                 # RC3 Pro-audit P1-3
            ("recovery", "system_lib_file", "system", "module_load"),         # RC3 Pro-audit P1-4
            ("recovery", "shell_data_file", "file", "write"),                 # P1-1
        ]
        for s, t, c, p in checks:
            out = subprocess.check_output(["sesearch", "-A", "-s", s, "-t", t, "-c", c, "-p", p, out_pol], text=True)
            assert p in out, f"Missing SELinux allow rule: {s} -> {t}:{c} {p}"

        # Also test optional diag-permissive ruleset
        out_diag = os.path.join(td, "sepolicy.diag")
        subprocess.run(
            [bin_path, out_pol, os.path.join(ROOT, "recovery/sepolicy/rules_diag_permissive.conf"), out_diag, "--strict"],
            check=True, capture_output=True, text=True
        )
        info_diag = subprocess.check_output(["seinfo", out_diag], text=True)
        assert "Permissives:           4" in info_diag
        print(f"  PASS: all {len(checks)} P0/P1/RC3 SELinux rules verified via seinfo & sesearch")


def main():
    test_shell_syntax_and_toybox()
    test_init_rc()
    test_netodin_preservation()
    test_wifi_and_adb_security()
    test_wifi_failures()
    test_offline_sepolicy()
    print("\nALL V0.2-V0.4 TESTS PASSED.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
