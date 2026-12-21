#!/usr/bin/env python3
"""Host-only regression tests: provide fake sysfs, no ADB, device or partition I/O."""
import os
import shutil
from pathlib import Path
import subprocess
import tempfile
import unittest


MONITOR = Path(__file__).resolve().parents[1] / "recovery/power/gw_powerd.sh"
ABI = {"GW_BATT_CURRENT_UNIT": "uA", "GW_BATT_VOLTAGE_UNIT": "uV"}


NOTE_HEADER = "040000001400000003000000474e5500"
STOCK_BUILD_IDS = {
    "sec_battery": "5844ebce1093acc00e8a6b965273260e84527a53",
    "s2mpw05_fuelgauge": "acd8194b08250ff4455ee6ae823967eb16787eae",
}


def sample(tree, units=None, identity=None, notes=None, applets_only=False):
    with tempfile.TemporaryDirectory() as td:
        d = Path(td)
        root = d / "supplies"
        root.mkdir()
        for name, attrs in tree.items():
            (root / name).mkdir()
            for key, value in attrs.items():
                (root / name / key).write_text(str(value) + "\n", encoding="ascii")
        env = {key: value for key, value in os.environ.items() if not key.startswith("GW_")}
        env.update(units or {})
        module_root = d / "modules"
        if identity is not None:
            stubs = d / "stubs"
            stubs.mkdir()
            getprop = stubs / ("toolbox" if applets_only else "getprop")
            getprop.write_text(
                '#!/bin/sh\n' + ('[ "$1" = getprop ] || exit 1\nshift\n' if applets_only else "") +
                'case "$1" in\n'
                '  ro.product.system.model) printf "%s\\n" "$TEST_MODEL";;\n'
                '  ro.build.version.incremental) printf "%s\\n" "$TEST_BUILD";;\n'
                'esac\n', encoding="ascii"
            )
            getprop.chmod(0o755)
            if applets_only:
                toybox = stubs / "toybox"
                entries = ''.join(f'  {n}) exec "{shutil.which(n)}" "$@";;\n'
                                  for n in ("od", "tr", "cat", "mv", "sleep"))
                toybox.write_text('#!/bin/sh\nn=$1\nshift\ncase "$n" in\n' + entries +
                                  '  *) exit 127;;\nesac\n', encoding="ascii")
                toybox.chmod(0o755)
                env["PATH"] = str(stubs)
            else:
                env["PATH"] = str(stubs) + os.pathsep + env["PATH"]
            env["TEST_MODEL"], env["TEST_BUILD"] = identity
        for name, build_id in (notes or {}).items():
            path = module_root / name / "notes" / ".note.gnu.build-id"
            path.parent.mkdir(parents=True)
            path.write_bytes(bytes.fromhex(NOTE_HEADER + build_id))
        env["GW_MODULE_NOTES_ROOT"] = str(module_root)
        env.update(GW_PSY_ROOT=str(root), GW_POWER_STATE=str(d / "state"),
                   GW_POWER_LOG=str(d / "log"), GW_ONCE="1")
        subprocess.run([shutil.which(os.environ.get("GW_TEST_SHELL", "sh")), str(MONITOR)],
                       env=env, check=True, timeout=5, cwd=td)
        return dict(line.split("=", 1) for line in (d / "state").read_text().splitlines())


def batt(i, v=4000000):
    return {"battery": {"voltage_now": v, "current_now": i}}


class Units(unittest.TestCase):
    def test_small_signed_current_and_both_sides_of_old_threshold(self):
        for i in (0, 5000, -5000, 9999, -9999, 10000, -10000, 10001, -10001, 480000):
            with self.subTest(current=i):
                result = sample(batt(i), ABI)
                self.assertEqual(result["CURR_RAW"], str(i))
                self.assertEqual(result["CURR_SOURCE"], "battery")
                self.assertEqual(result["CURR_UNIT"], "uA")
                self.assertEqual(result["CURR_MA"], str((abs(i) // 1000) * (-1 if i < 0 else 1)))
                self.assertEqual(result["BATT_EST_MW"], str(4000 * abs(i) // 1000000))

    def test_voltage_does_not_jump_at_the_old_threshold(self):
        for v in (99999, 100000, 100001):
            with self.subTest(voltage=v):
                self.assertEqual(sample(batt(100000, v), ABI)["VOLT_MV"], str(v // 1000))

    def test_fractional_milliamps_are_retained_for_power(self):
        result = sample(batt(-999), ABI)
        self.assertEqual((result["CURR_MA"], result["CURR_RAW"], result["BATT_EST_MW"]),
                         ("0", "-999", "3"))
        self.assertEqual(sample(batt(1999, 3905000), ABI)["BATT_EST_MW"], "7")

    def test_unknown_units_preserve_raw_signed_values(self):
        result = sample(batt(-5000))
        self.assertEqual((result["CURR_RAW"], result["VOLT_RAW"]), ("-5000", "4000000"))
        self.assertEqual((result["CURR_UNIT"], result["VOLT_UNIT"]), ("unknown", "unknown"))
        for key in ("CURR_MA", "VOLT_MV", "BATT_EST_MW"):
            self.assertEqual(result[key], "N/A")

    def test_fuel_gauge_does_not_inherit_primary_units(self):
        tree = {"battery": {"voltage_now": 4000000},
                "s2mpw05-fuelgauge": {"current_now": -5}}
        result = sample(tree, ABI)
        self.assertEqual((result["VOLT_SOURCE"], result["CURR_SOURCE"], result["CURR_MA"]),
                         ("battery", "s2mpw05-fuelgauge", "N/A"))
        result = sample(tree, dict(ABI, GW_FG_CURRENT_UNIT="mA"))
        self.assertEqual((result["VOLT_MV"], result["CURR_MA"], result["BATT_EST_MW"]),
                         ("4000", "-5", "20"))

    def test_primary_preferred_and_fuel_gauge_voltage(self):
        tree = {"battery": {"current_now": 6},
                "s2mpw05-fuelgauge": {"current_now": 500000, "voltage_now": 4050}}
        units = {"GW_BATT_CURRENT_UNIT": "mA", "GW_FG_CURRENT_UNIT": "uA",
                 "GW_FG_VOLTAGE_UNIT": "mV"}
        result = sample(tree, units)
        self.assertEqual((result["CURR_MA"], result["VOLT_MV"], result["BATT_EST_MW"]),
                         ("6", "4050", "24"))
        self.assertEqual(result["VOLT_SOURCE"], "s2mpw05-fuelgauge")

    def test_unavailable_and_malformed_fields(self):
        self.assertEqual(sample({}, ABI)["CURR_SOURCE"], "none")
        for value in ("oops", "1.2", "--8"):
            with self.subTest(value=value):
                result = sample(batt(value), ABI)
                self.assertEqual((result["CURR_RAW"], result["BATT_EST_MW"]), ("N/A", "N/A"))
        self.assertEqual(sample(batt(5, -4000000), ABI)["VOLT_MV"], "N/A")
        result = sample(batt(5000), dict(ABI, GW_BATT_CURRENT_UNIT="uV"))
        self.assertEqual((result["CURR_UNIT"], result["CURR_MA"], result["BATT_EST_MW"]),
                         ("unknown", "N/A", "N/A"))

    def test_decimal_parsing_and_arithmetic_guard(self):
        self.assertEqual(sample(batt("+00008000"), ABI)["CURR_MA"], "8")
        self.assertEqual(sample(batt("-00000000"), ABI)["CURR_MA"], "0")
        self.assertEqual(sample(batt("10000000000"), ABI)["CURR_MA"], "N/A")
        result = sample(batt(999999999, 999999999), {"GW_BATT_CURRENT_UNIT": "mA",
                                                     "GW_BATT_VOLTAGE_UNIT": "mV"})
        self.assertEqual(result["BATT_EST_MW"], "N/A")


    def test_bzf4_uses_variant_specific_realistic_mixed_units(self):
        for raw, expected_power in ((-73, 304), (126, 524), (0, 0), (5, 20)):
            with self.subTest(current=raw):
                r = sample(batt(raw, 4166000), identity=("SM-L705F", "L705FXXS3BZF4"),
                           notes=STOCK_BUILD_IDS)
                self.assertEqual(r["UNIT_PROFILE"], "sm-l705f-bzf4")
                self.assertEqual((r["VOLT_MV"], r["VOLT_UNIT"]), ("4166", "uV"))
                self.assertEqual((r["CURR_MA"], r["CURR_UNIT"]), (str(raw), "mA"))
                self.assertEqual(r["BATT_EST_MW"], str(expected_power))

    def test_model_build_and_both_active_modules_must_match(self):
        cases = (
            (("SM-L705U", "L705FXXS3BZF4"), STOCK_BUILD_IDS),
            (("SM-L705F", "L705FXXS3NEW1"), STOCK_BUILD_IDS),
            (("", ""), STOCK_BUILD_IDS),
            (("SM-L705F", "L705FXXS3BZF4"), {}),
            (("SM-L705F", "L705FXXS3BZF4"), {"sec_battery": STOCK_BUILD_IDS["sec_battery"]}),
            (("SM-L705F", "L705FXXS3BZF4"), dict(STOCK_BUILD_IDS, sec_battery="00" * 20)),
        )
        for ident, notes in cases:
            with self.subTest(identity=ident, notes=notes.keys()):
                r = sample(batt(-73), identity=ident, notes=notes)
                self.assertEqual((r["UNIT_PROFILE"], r["CURR_RAW"], r["CURR_MA"],
                                  r["BATT_EST_MW"]), ("unverified", "-73", "N/A", "N/A"))

    def test_bzf4_missing_battery_cannot_read_internal_fuel_gauge(self):
        tree = {"battery": {"capacity": 56},
                "s2mpw05-fuelgauge": {"online": 1}, "wireless": {"online": 1}}
        r = sample(tree, identity=("SM-L705F", "L705FXXS3BZF4"), notes=STOCK_BUILD_IDS)
        self.assertEqual((r["UNIT_PROFILE"], r["CAPACITY"], r["CHARGER_ONLINE"]),
                         ("sm-l705f-bzf4", "56", "1"))
        self.assertEqual((r["CURR_SOURCE"], r["VOLT_SOURCE"], r["BATT_EST_MW"]),
                         ("none", "none", "N/A"))
        # A vendor variant can expose a direct gauge value; don't inherit mA.
        tree["s2mpw05-fuelgauge"]["current_now"] = -73000
        r = sample(tree, identity=("SM-L705F", "L705FXXS3BZF4"), notes=STOCK_BUILD_IDS)
        self.assertEqual((r["CURR_SOURCE"], r["CURR_RAW"], r["CURR_UNIT"], r["CURR_MA"]),
                         ("s2mpw05-fuelgauge", "-73000", "unknown", "N/A"))

    def test_bzf4_ramdisk_can_use_multicall_without_applet_links(self):
        r = sample(batt(126, 4166000), identity=("SM-L705F", "L705FXXS3BZF4"),
                   notes=STOCK_BUILD_IDS, applets_only=True)
        self.assertEqual((r["UNIT_PROFILE"], r["CURR_MA"], r["BATT_EST_MW"]),
                         ("sm-l705f-bzf4", "126", "524"))

    def test_bzf4_zero_cached_voltage_does_not_become_measured_power(self):
        r = sample(batt(-73, 0), identity=("SM-L705F", "L705FXXS3BZF4"), notes=STOCK_BUILD_IDS)
        self.assertEqual((r["VOLT_RAW"], r["VOLT_MV"], r["CURR_MA"], r["BATT_EST_MW"]),
                         ("0", "N/A", "-73", "N/A"))


if __name__ == "__main__":
    unittest.main(verbosity=2)
