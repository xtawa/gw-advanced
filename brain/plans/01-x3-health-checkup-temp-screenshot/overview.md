# X3 A.318 Health Sync, 60s Checkup, PWV PPG, Wrist Temp & Screenshot Fixes

## Context

Static diagnosis on `ae0ea49` flagged four X3 A.318 (`OWW261_11_A.318`) user-facing failures on SM-L705F. Full reverse engineering of X3 A.318 APKs (`HeyHealthService`, `HeyHealthAssessment`, `HeyResearch`, `HeyTemperature`, `HeyOxygen`, `HeySystemUI`, `HeyDeviceCompanion`, `HeyAccessory`), X3 `libpwvLib.so`, BES2700 MCU firmware (`m55c0.bin` + `m55c0_ex.bin`), and Samsung SM-L705F `sensors.default.so` + `semsensorservice.jar` proved exact root causes across all four subsystems.

## Scope

- **In scope**:
  - `porting/oppo-watch-x2-cn/hal_bridges/sensors_bridge/sensors21_bridge_service.cpp` (shared by X3): PWV embedded PPG extraction & 250 Hz resampling.
  - `porting/oppo-watch-x2-cn/hal_bridges/dcc_stub/dccservice_stub.cpp` (shared by X3): wrist temperature parsing/encoding/scheduling, 60s checkup SpO2/AFE scheduling, watch-side health protocols (`16129`, `1537->1538`, `2305->2306`, `1835/2329/1543`, Four Rings), `1114/1115/1113` screenshot permissions, inbound `GWOR` health-sync responder, and outbound OAF retry queue.
  - `porting/oppo-watch-x2-cn/shims/libbluetooth_shim.c` (shared by X3): `wear:health2`/`wear:devicemanager2` matching, inbound `wear:health` MCU-CID interception -> `GWOR`, `cmd 106 -> 100` permission rewrite + `cmd 142` auto-sync, bounded pending TX queue on session reconnect, `oobe` cleanup fix.
  - `tests/test_oww251_port.py`: host-compiled C/C++ TDD regression tests and static/runtime assertions.
- **Out of scope**:
  - Fabricating clinical vitals (SpO2/ECG/PWV/Temp) — real hardware samples only.
  - Modifying stock X3 APKs or Samsung vendor binaries.
  - Rebuilding full 1.9 GB EROFS images (no ARM32 NDK/AOSP tree in VM; host C++17/C11 unit tests & `--self-test` verify all native logic).

## Constraints & Alternatives Considered

- **AFE4510S Hardware Mutex**: On SM-L705F, `ECGSensor (69669)` and `SPO2ManualSensor (35)` share TI AFE4510S (concurrent enable triggers CHUB `Mode:3 -> RC:4` reset). `HeyResearch` aborts 60s checkup if ECG stops >1s. Alternative A (pause ECG mid-checkup) breaks ECG+PWV; Alternative B (synthesize SpO2 from ECG packet) fabricates clinical data; **Chosen C**: decouple `mAssessmentLeadWatchActive` from `afeBusy`, fix `16129 f22` All-Day SpO2 + mid-flight preemption + cold-start `GWAK OK`, persist 45-min real SpO2 cache, and trigger immediate post-ECG real `SPO2ManualSensor` refresh when deferred checkup SpO2 is cancelled.
- **Inbound Phone OAF -> DCC Transport**: Alternative A (new abstract socket) requires SELinux policy changes; **Chosen B**: reuse existing `@gw_oww251_dcc_events` socket (already permitted `bluetooth -> gw_oww251_bridge`) with distinct `GWOR` magic (`4B "GWOR" | 1B cmd | 1B chan | 2B BE len | payload`), preserving `GWEV`/`GWAK` compatibility.

## Phases

1. [[plans/01-x3-health-checkup-temp-screenshot/phase-1-pwv-ppg]]
2. [[plans/01-x3-health-checkup-temp-screenshot/phase-2-wrist-temp]]
3. [[plans/01-x3-health-checkup-temp-screenshot/phase-3-checkup-spo2]]
4. [[plans/01-x3-health-checkup-temp-screenshot/phase-4-health-protocols-rings]]
5. [[plans/01-x3-health-checkup-temp-screenshot/phase-5-oaf-sync-screenshot]]
6. [[plans/01-x3-health-checkup-temp-screenshot/phase-6-bt-ancs-rfcomm-ksc]]

## Verification

- `/opt/pipx/bin/pytest tests/test_oww251_port.py -q` (includes host `g++ -std=c++17 -Wall -Wextra -Werror` and `gcc` compilation + `--self-test` execution for `dccservice_stub.cpp`, `sensors21_bridge_service.cpp`, and `libbluetooth_shim.c`)
- `bash tests/run_all.sh`
