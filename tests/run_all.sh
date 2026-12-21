#!/usr/bin/env bash
# GW-Advanced Master Offline Test Runner
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"

echo "============================================================"
echo " GW-Advanced SM-L705F Master Offline Verification Suite"
echo "============================================================"

echo ""
echo ">>> [Suite 1/6] V0.1 Stock Recovery Round-Trip & AVB Tests"
python3 tests/test_v01_roundtrip.py

echo ""
echo ">>> [Suite 2/6] V0.2-V0.4 Wi-Fi, ADB, NetOdin & Offline SELinux Tests"
python3 tests/test_v02_v04_wifi_sepolicy.py

echo ""
echo ">>> [Suite 3/6] BZF4 Power Telemetry Units Regression Tests (sh & bash)"
GW_TEST_SHELL=sh python3 tests/test_power_telemetry_units.py
GW_TEST_SHELL=bash python3 tests/test_power_telemetry_units.py

echo ""
echo ">>> [Suite 4/6] Local Power Telemetry Init Lifecycle Tests (sh & bash)"
LOCAL_INIT_TEST_SHELL=sh python3 tests/test_gw_recovery_local_startup.py
LOCAL_INIT_TEST_SHELL=bash python3 tests/test_gw_recovery_local_startup.py

echo ""
echo ">>> [Suite 5/6] V0.5-V0.6 Power Monitor, ARMv7 QEMU & 480x480 UI Tests"
python3 tests/test_v05_v06_power_ui.py

echo ""
echo ">>> [Suite 6/6] V0.8 Integrated Build & Bit-for-Bit Reproducibility Tests"
python3 tests/test_v08_integration.py

echo ""
echo "============================================================"
echo " ALL 6 OFFLINE SUITES PASSED (NOT YET DEVICE-VERIFIED)"
echo "============================================================"
