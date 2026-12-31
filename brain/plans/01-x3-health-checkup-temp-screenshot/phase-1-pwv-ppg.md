Back to [[plans/01-x3-health-checkup-temp-screenshot/overview]]

# Phase 1: PWV Embedded PPG Extraction

## Goal
Fix Samsung ECG v1 embedded PPG extraction in `sensors21_bridge_service.cpp` so OPPO `libpwvLib.so` receives real Green PPG (`G0`) uniformly resampled at 250 Hz in strict 1:1 `frameSeq` lockstep with ECG and IR0.

## Changes
- `porting/oppo-watch-x2-cn/hal_bridges/sensors_bridge/sensors21_bridge_service.cpp`:
  - Fix channel mapping per Samsung `ECGHandler.parseECGEventVersion1`: `IR0 = w[0]/w[3]` (`pkt[64]/[76]`), `G0 = w[2]/w[5]` (`pkt[72]/[84]`), `R0 = w[1]/w[4]` (`pkt[68]/[80]`).
  - Respect `countFlag` (`0` -> 1 PPG sample/20ms; `1` -> 2 PPG samples/20ms).
  - Replace non-uniform `interp5` with exact uniform 250 Hz linear interpolation (`[0.2..1.0]` for 1 sample; `[0.4, 0.8, 1.2, 1.6, 2.0]` for 2 samples).
  - Delete `firstNonZero` cross-channel fallback; track per-channel state and bound stale-sample hold to 3 packets (60 ms).
  - Gate startup guard on valid Green PPG (up to 25 packets / 500 ms) and always emit lockstep PPG events once `leadOnEstablished` is true so `e[i] == j[i] == o[i]` never desynchronizes.
  - Set virtual PPG `minDelay = 4000` (250 Hz).
- `tests/test_oww251_port.py`: add failing-first host C++17 regression tests for G0/IR0 separation, `countFlag=0/1` uniform interpolation, no cross-channel bleed, bounded stale hold, and startup-guard frame lockstep.

## Data Structures
- `SamsungEcgStreamState`: add per-channel valid flags + `ppgStalePackets` counter (`kPpgMaxStalePackets = 3`).

## Verification
- Static: host `g++ -std=c++17 -Wall -Wextra -Werror` compile of `sensors21_bridge_service.cpp` host-testable slice and self-test.
- Runtime: failing test before fix, passing `--self-test` + `pytest -k v044` and new PWV test after fix.
