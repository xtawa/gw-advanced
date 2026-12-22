#!/usr/bin/env python3
"""
V0.5 & V0.6 Offline Test Suite:
1. Power supply monitoring & Samsung wireless present-vs-online / thermal / missing-node tests
2. Cross-compilation of static ARMv7 gw_ui + ELF ABI + qemu-arm-static execution test
3. Native host 480x480 circular UI rendering across all network/ADB/battery/thermal/menu states -> PNG previews
"""

import os
import subprocess
import sys
import tempfile
from PIL import Image

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
POWERD = os.path.join(ROOT, "recovery/power/gw_powerd.sh")
UI_DIR = os.path.join(ROOT, "recovery/ui")
PREVIEW_DIR = os.path.join(ROOT, "docs/recovery/ui_previews")


def run_powerd_case(psy_tree: dict) -> dict:
    with tempfile.TemporaryDirectory() as td:
        psy_root = os.path.join(td, "power_supply")
        os.makedirs(psy_root)
        for sup, attrs in psy_tree.items():
            sdir = os.path.join(psy_root, sup)
            os.makedirs(sdir)
            for k, v in attrs.items():
                open(os.path.join(sdir, k), "w").write(str(v) + "\n")
        state_file = os.path.join(td, "gw_power.state")
        log_file = os.path.join(td, "gw_powerd.log")
        env = os.environ.copy()
        env.update({
            "GW_PSY_ROOT": psy_root,
            "GW_POWER_STATE": state_file,
            "GW_POWER_LOG": log_file,
            "GW_ONCE": "1",
            # These synthetic files use the Linux power_supply micro-unit convention.
            "GW_BATT_VOLTAGE_UNIT": "uV", "GW_FG_VOLTAGE_UNIT": "uV",
            "GW_BATT_CURRENT_UNIT": "uA", "GW_FG_CURRENT_UNIT": "uA",
        })
        subprocess.run(["sh", POWERD], env=env, check=True)
        out = {}
        for line in open(state_file):
            if "=" in line:
                k, v = line.strip().split("=", 1)
                out[k] = v
        return out


def test_power_monitor():
    print("[1/4] Checking gw_powerd.sh syntax & mock sysfs scenarios...")
    subprocess.run(["sh", "-n", POWERD], check=True)

    # 1. Wireless charging normal
    s = run_powerd_case({
        "battery": {
            "capacity": 64, "status": "Charging", "health": "Good",
            "temp": 352, "voltage_now": 4120000, "current_now": 480000,
            "charge_type": "Fast", "charge_counter": 377000,
            "charge_full": 590000, "charge_full_design": 590000,
        },
        "wireless": {"present": 1, "online": 1},
        "wpc": {"online": 1},
    })
    assert s["CAPACITY"] == "64"
    assert s["CHARGER_ONLINE"] == "1" and s["CHARGER_SOURCE"] == "Wireless"
    assert s["WIRELESS_ONLINE"] == "1" and s["WPC_ONLINE_RAW"] == "1"
    assert s["TEMP_C"] == "35.2" and s["TEMP_ALERT"] == "NONE"
    assert s["VOLT_MV"] == "4120" and s["CURR_MA"] == "480"
    assert s["FLASH_SAFE"] == "OK"

    # 2. Samsung quirk: wireless/present=1 while online=0 (MUST NOT report charging!)
    s = run_powerd_case({
        "battery": {
            "capacity": 58, "status": "Discharging", "health": "Good",
            "temp": 310, "voltage_now": 3890000, "current_now": -310000,
        },
        "wireless": {"present": 1, "online": 0},
        "wpc": {"online": 0},
    })
    assert s["CHARGER_ONLINE"] == "0" and s["CHARGER_SOURCE"] == "None"
    assert s["WIRELESS_ONLINE"] == "0" and s["WPC_ONLINE_RAW"] == "0"
    assert s["CURR_MA"] == "-310"
    assert s["BATT_EST_MW"] == "1205"

    # 3. Battery Full
    s = run_powerd_case({
        "battery": {"capacity": 100, "status": "Full", "health": "Good", "temp": 325, "voltage_now": 4380000, "current_now": 15000},
        "wireless": {"present": 1, "online": 1},
    })
    assert s["CAPACITY"] == "100" and s["STATUS"] == "Full" and s["FLASH_SAFE"] == "OK"

    # 4. Low battery warning (12% discharging)
    s = run_powerd_case({
        "battery": {"capacity": 12, "status": "Discharging", "health": "Good", "temp": 298, "voltage_now": 3560000, "current_now": -250000},
        "wireless": {"present": 1, "online": 0},
    })
    assert s["BATT_ALERT"] == "LOW" and s["FLASH_SAFE"] == "LOW_BATT"

    # 5. High temperature alert (46.8 C, approaching CPS4019 48.0 C cutoff)
    s = run_powerd_case({
        "battery": {"capacity": 70, "status": "Charging", "health": "Overheat", "temp": 468, "voltage_now": 4150000, "current_now": 200000},
        "wireless": {"present": 1, "online": 1},
    })
    assert s["TEMP_C"] == "46.8" and s["TEMP_ALERT"] == "HIGH" and s["FLASH_SAFE"] == "BLOCK_TEMP"

    # 6. Completely missing / unreadable sysfs -> honest N/A & Unknown (NO fake numbers!)
    s = run_powerd_case({})
    assert s["CAPACITY"] == "N/A"
    assert s["STATUS"] == "Unknown"
    assert s["HEALTH"] == "Unknown"
    assert s["TEMP_C"] == "N/A"
    assert s["VOLT_MV"] == "N/A"
    assert s["CURR_MA"] == "N/A"
    assert s["CHARGER_SOURCE"] == "Unknown"
    assert s["WIRELESS_ONLINE"] == "N/A" and s["WPC_ONLINE_RAW"] == "N/A"
    print("  PASS: all 6 power/wireless/thermal/missing-sysfs scenarios verified")


def test_build_and_elf_qemu():
    print("[2/4] Building static ARMv7 gw_ui & native host gw_ui_host...")
    subprocess.run(["make", "-C", UI_DIR, "clean"], check=True, stdout=subprocess.DEVNULL)
    subprocess.run(["make", "-C", UI_DIR, "all"], check=True)

    arm_bin = os.path.join(UI_DIR, "build/gw_ui")
    host_bin = os.path.join(UI_DIR, "build/gw_ui_host")
    assert os.path.isfile(arm_bin) and os.path.isfile(host_bin)

    finfo = subprocess.check_output(["file", "-b", arm_bin], text=True).strip()
    print(f"  ARM binary: {finfo} ({os.path.getsize(arm_bin)} B)")
    assert "ELF 32-bit LSB executable" in finfo
    assert "ARM" in finfo
    assert "statically linked" in finfo

    print("[3/4] Running qemu-arm-static sanity check on ARMv7 gw_ui...")
    # Under qemu-arm-static without DRM/fbdev, gw_ui should gracefully fail display open and exit 1
    # Use timeout so it finishes cleanly (~5s retry loop)
    r = subprocess.run(["qemu-arm-static", arm_bin], capture_output=True, text=True, timeout=15)
    assert r.returncode == 1, f"Expected graceful exit 1 when no display device, got {r.returncode}"
    print("  PASS: ARMv7 static gw_ui executes cleanly under qemu-arm-static")


def write_kv(path: str, kv: dict):
    with open(path, "w") as f:
        for k, v in kv.items():
            f.write(f"{k}={v}\n")


def test_ui_scenarios():
    print("[4/4] Rendering 480x480 TWRP circular UI previews across all scenarios...")
    os.makedirs(PREVIEW_DIR, exist_ok=True)
    host_bin = os.path.join(UI_DIR, "build/gw_ui_host")

    scenarios = [
        ("01_home_sta_wireless_charging", "home", 0,
         {"STATE": "CONNECTED", "MODE": "STA", "IFACE": "wlan0", "SSID": "Lab-5G", "IP": "192.168.10.42", "RSSI": "-54", "ADB_STATE": "PROMPT_READY", "ADB_PORT": "5555", "ADB_AUTH": "INTERACTIVE", "ADB_CLIENTS": "1", "NOTE": "STA online"},
         {"CAPACITY": "78", "STATUS": "Charging", "HEALTH": "Good", "CHARGER_ONLINE": "1", "CHARGER_SOURCE": "Wireless", "WIRELESS_ONLINE": "1", "WPC_ONLINE_RAW": "1", "TEMP_C": "35.4", "TEMP_ALERT": "NONE", "UNIT_PROFILE": "sm-l705f-bzf4", "VOLT_UNIT": "uV", "VOLT_MV": "4180", "CURR_UNIT": "mA", "CURR_MA": "126", "BATT_EST_MW": "526", "BATT_ALERT": "NONE", "FLASH_SAFE": "OK"},
         {"ARMED": "0", "PIN": "482913", "PORT": "8080"}, None, None),
        ("02_home_ap_fallback_auth_wait", "home", 0,
         {"STATE": "AP_ACTIVE", "MODE": "AP", "IFACE": "wlan0", "SSID": "GWULTRA-REC-9A4F", "AP_PASS": "k7m3p-x9w2r", "IP": "192.168.49.1", "ADB_STATE": "PROMPT_READY", "ADB_PORT": "5555", "ADB_AUTH": "INTERACTIVE", "ADB_CLIENTS": "0", "NOTE": "WPA2 AP ready"},
         {"CAPACITY": "100", "STATUS": "Full", "HEALTH": "Good", "CHARGER_ONLINE": "1", "CHARGER_SOURCE": "Wireless", "WIRELESS_ONLINE": "1", "WPC_ONLINE_RAW": "1", "TEMP_C": "33.1", "TEMP_ALERT": "NONE", "UNIT_PROFILE": "sm-l705f-bzf4", "VOLT_UNIT": "uV", "VOLT_MV": "4380", "CURR_UNIT": "mA", "CURR_MA": "12", "BATT_EST_MW": "52", "BATT_ALERT": "NONE", "FLASH_SAFE": "OK"},
         {"ARMED": "1", "PIN": "739204", "PORT": "8080"}, None, None),
        ("03_home_reconnecting_low_batt", "home", 0,
         {"STATE": "RECONNECTING", "MODE": "STA", "IFACE": "wlan0", "SSID": "Lab-5G", "IP": "N/A", "ADB_STATE": "READY", "ADB_PORT": "5555", "ADB_AUTH": "KEY+PROMPT", "ADB_CLIENTS": "0", "NOTE": "Link lost (retry 2/3)"},
         {"CAPACITY": "12", "STATUS": "Discharging", "HEALTH": "Good", "CHARGER_ONLINE": "0", "CHARGER_SOURCE": "None", "WIRELESS_ONLINE": "0", "WPC_ONLINE_RAW": "0", "TEMP_C": "30.2", "TEMP_ALERT": "NONE", "UNIT_PROFILE": "sm-l705f-bzf4", "VOLT_UNIT": "uV", "VOLT_MV": "3580", "CURR_UNIT": "mA", "CURR_MA": "-260", "BATT_EST_MW": "930", "BATT_ALERT": "LOW", "FLASH_SAFE": "LOW_BATT"},
         {"ARMED": "0", "PIN": "482913", "PORT": "8080"}, None, None),
        ("04_home_high_temp_alert", "home", 0,
         {"STATE": "CONNECTED", "MODE": "STA", "IFACE": "wlan0", "SSID": "Lab-5G", "IP": "192.168.10.99", "RSSI": "-61", "ADB_STATE": "READY", "ADB_PORT": "5555", "ADB_AUTH": "KEY+PROMPT", "ADB_CLIENTS": "1", "NOTE": "IP changed"},
         {"CAPACITY": "65", "STATUS": "Charging", "HEALTH": "Overheat", "CHARGER_ONLINE": "1", "CHARGER_SOURCE": "Wireless", "WIRELESS_ONLINE": "1", "WPC_ONLINE_RAW": "1", "TEMP_C": "46.8", "TEMP_ALERT": "HIGH", "UNIT_PROFILE": "sm-l705f-bzf4", "VOLT_UNIT": "uV", "VOLT_MV": "4140", "CURR_UNIT": "mA", "CURR_MA": "190", "BATT_EST_MW": "786", "BATT_ALERT": "NONE", "FLASH_SAFE": "BLOCK_TEMP"},
         {"ARMED": "0", "PIN": "482913", "PORT": "8080"}, None, None),
        ("05_home_battery_unreadable", "home", 0,
         {"STATE": "CONNECTED", "MODE": "STA", "IFACE": "wlan0", "SSID": "Lab-5G", "IP": "192.168.10.42", "RSSI": "-58", "ADB_STATE": "READY", "ADB_PORT": "5555", "ADB_AUTH": "KEY+PROMPT", "ADB_CLIENTS": "0", "NOTE": "STA online"},
         {"CAPACITY": "N/A", "STATUS": "Unknown", "HEALTH": "Unknown", "CHARGER_ONLINE": "Unknown", "CHARGER_SOURCE": "Unknown", "WIRELESS_ONLINE": "N/A", "WPC_ONLINE_RAW": "N/A", "TEMP_C": "N/A", "TEMP_ALERT": "NONE", "UNIT_PROFILE": "unverified", "VOLT_UNIT": "unknown", "VOLT_MV": "N/A", "CURR_UNIT": "unknown", "CURR_MA": "N/A", "BATT_EST_MW": "N/A", "BATT_ALERT": "NONE", "FLASH_SAFE": "UNKNOWN"},
         {"ARMED": "0", "PIN": "482913", "PORT": "8080"}, None, None),
        ("06_main_menu", "menu", 8,
         {"STATE": "CONNECTED", "MODE": "STA", "IP": "192.168.10.42"},
         {"CAPACITY": "78", "STATUS": "Charging", "CHARGER_ONLINE": "1", "CHARGER_SOURCE": "Wireless", "TEMP_C": "35.4"},
         {"ARMED": "0", "PIN": "482913", "PORT": "8080"}, None, None),
        ("07_confirm_wireless_download", "confirm", 0,
         {"STATE": "CONNECTED", "MODE": "STA", "IP": "192.168.10.42"},
         {"CAPACITY": "14", "STATUS": "Discharging", "CHARGER_ONLINE": "0", "BATT_ALERT": "LOW", "TEMP_C": "31.0"},
         {"ARMED": "0", "PIN": "482913", "PORT": "8080"}, None, None),
        ("08_battery_details", "battery", 0,
         {"STATE": "CONNECTED", "MODE": "STA", "IP": "192.168.10.42"},
         {"CAPACITY": "78", "STATUS": "Charging", "HEALTH": "Good", "CHARGE_TYPE": "Fast", "CHARGER_ONLINE": "1", "CHARGER_SOURCE": "Wireless", "WIRELESS_ONLINE": "1", "WPC_ONLINE_RAW": "1", "TEMP_C": "35.4", "TEMP_ALERT": "NONE", "UNIT_PROFILE": "sm-l705f-bzf4", "VOLT_UNIT": "uV", "VOLT_MV": "4166", "CURR_UNIT": "mA", "CURR_MA": "126", "BATT_EST_MW": "524", "CHARGE_FULL": "590000", "CHARGE_FULL_DESIGN": "590000", "FLASH_SAFE": "OK"},
         {"ARMED": "0", "PIN": "482913", "PORT": "8080"}, None, None),
        ("09_twrp_more_tools", "more", 1,
         {"STATE": "CONNECTED", "MODE": "STA", "IP": "192.168.10.42", "SSID": "Lab-5G"},
         {"CAPACITY": "78", "STATUS": "Charging", "CHARGER_ONLINE": "1", "CHARGER_SOURCE": "Wireless", "TEMP_C": "35.4", "FLASH_SAFE": "OK"},
         {"ARMED": "0", "PIN": "482913", "PORT": "8080"}, None, None),
        ("10_twrp_web_flash_armed", "web", 0,
         {"STATE": "CONNECTED", "MODE": "STA", "IP": "192.168.10.42", "SSID": "Lab-5G"},
         {"CAPACITY": "78", "STATUS": "Charging", "CHARGER_ONLINE": "1", "CHARGER_SOURCE": "Wireless", "TEMP_C": "35.4", "FLASH_SAFE": "OK"},
         {"ARMED": "1", "PIN": "739204", "PORT": "8080"}, None, None),
        ("11_twrp_adb_auth_prompt", "adb_prompt", 1,
         {"STATE": "CONNECTED", "MODE": "STA", "IP": "192.168.10.42", "SSID": "Lab-5G"},
         {"CAPACITY": "78", "STATUS": "Charging", "CHARGER_ONLINE": "1", "CHARGER_SOURCE": "Wireless", "TEMP_C": "35.4", "FLASH_SAFE": "OK"},
         {"ARMED": "0", "PIN": "482913", "PORT": "8080"}, None,
         "QAAAAL1sampleRsaPublicKeyBodyForGalaxyWatchUltraRecoveryTest== alice@dev-laptop"),
        ("12_twrp_flash_confirm_recovery", "flash_confirm", 0,
         {"STATE": "CONNECTED", "MODE": "STA", "IP": "192.168.10.42"},
         {"CAPACITY": "82", "STATUS": "Charging", "CHARGER_ONLINE": "1", "CHARGER_SOURCE": "Wireless", "TEMP_C": "34.8", "FLASH_SAFE": "OK"},
         {"ARMED": "1", "PIN": "739204", "PORT": "8080"},
         {"ID": "job1", "STATUS": "WAIT_CONFIRM", "PART": "recovery", "TIER": "standard", "MODE": "STAGED", "FORMAT": "RAW", "SIZE_BYTES": "117440512", "PART_BYTES": "117440512", "SHA256": "a9f38b12c40e71d59834ab21ff009812", "PROGRESS": "0", "MSG": "Awaiting watch approval"}, None),
        ("13_twrp_flash_confirm_efs_danger", "flash_confirm", 0,
         {"STATE": "CONNECTED", "MODE": "STA", "IP": "192.168.10.42"},
         {"CAPACITY": "82", "STATUS": "Charging", "CHARGER_ONLINE": "1", "CHARGER_SOURCE": "Wireless", "TEMP_C": "34.8", "FLASH_SAFE": "OK"},
         {"ARMED": "1", "PIN": "739204", "PORT": "8080"},
         {"ID": "job2", "STATUS": "WAIT_CONFIRM", "PART": "efs", "TIER": "efs_danger", "MODE": "STAGED", "FORMAT": "RAW", "SIZE_BYTES": "20971520", "PART_BYTES": "20971520", "SHA256": "deadbeef1234567890abcdef", "PROGRESS": "0", "MSG": "CRITICAL EFS PARTITION"}, None),
        ("14_twrp_flash_progress_sparse", "flash_progress", 0,
         {"STATE": "CONNECTED", "MODE": "STA", "IP": "192.168.10.42"},
         {"CAPACITY": "82", "STATUS": "Charging", "CHARGER_ONLINE": "1", "CHARGER_SOURCE": "Wireless", "TEMP_C": "36.1", "FLASH_SAFE": "OK"},
         {"ARMED": "1", "PIN": "739204", "PORT": "8080"},
         {"ID": "job3", "STATUS": "FLASHING", "PART": "super", "TIER": "standard", "MODE": "STREAM", "FORMAT": "SPARSE", "SIZE_BYTES": "2201170739", "PART_BYTES": "6123683840", "SHA256": "4b21c908e1f0a3421987", "PROGRESS": "68", "MSG": "Streaming sparse blocks..."}, None),
        ("15_twrp_flash_done", "flash_progress", 1,
         {"STATE": "CONNECTED", "MODE": "STA", "IP": "192.168.10.42"},
         {"CAPACITY": "82", "STATUS": "Charging", "CHARGER_ONLINE": "1", "CHARGER_SOURCE": "Wireless", "TEMP_C": "36.0", "FLASH_SAFE": "OK"},
         {"ARMED": "1", "PIN": "739204", "PORT": "8080"},
         {"ID": "job1", "STATUS": "DONE", "PART": "recovery", "TIER": "standard", "MODE": "STAGED", "FORMAT": "RAW", "SIZE_BYTES": "117440512", "PART_BYTES": "117440512", "SHA256": "a9f38b12c40e71d59834ab21ff009812", "PROGRESS": "100", "MSG": "SHA-256 read-back VERIFIED!"}, None),
    ]

    with tempfile.TemporaryDirectory() as td:
        for name, page, sel, net_kv, pwr_kv, web_kv, fr_kv, adb_pk in scenarios:
            nf = os.path.join(td, f"{name}.net")
            pf = os.path.join(td, f"{name}.pwr")
            wf = os.path.join(td, f"{name}.web")
            ppm = os.path.join(td, f"{name}.ppm")
            png = os.path.join(PREVIEW_DIR, f"{name}.png")
            write_kv(nf, net_kv)
            write_kv(pf, pwr_kv)
            write_kv(wf, web_kv)
            cmd = [host_bin, "--net", nf, "--power", pf, "--web", wf, "--page", page, "--sel", str(sel), "--out", ppm]
            if fr_kv:
                ff = os.path.join(td, f"{name}.fr")
                write_kv(ff, fr_kv)
                cmd += ["--flash-req", ff]
            if adb_pk:
                cmd += ["--adb-pk", adb_pk]
            subprocess.run(cmd, check=True)
            img = Image.open(ppm)
            assert img.size == (480, 480)
            # Corner pixel (0,0) must be black (outside circular display mask)
            assert img.getpixel((0, 0)) == (0, 0, 0), f"{name}: corner pixel not masked!"
            # Center region must contain non-black UI pixels
            bbox = img.getbbox()
            assert bbox is not None and (bbox[2] - bbox[0]) > 200
            img.save(png)
    print(f"  PASS: rendered & verified {len(scenarios)} circular 480x480 PNG previews in docs/recovery/ui_previews/")


def main():
    test_power_monitor()
    test_build_and_elf_qemu()
    test_ui_scenarios()
    print("\nALL V0.5-V0.6 POWER & UI TESTS PASSED.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
