Back to [[plans/01-x3-health-checkup-temp-screenshot/overview]]

# Phase 4: Watch-Side Health Protocols & Four Rings Accuracy

## Goal
Fix X3 A.318 `HeyHealthService` protobuf wire bugs and replace step-only Four Rings estimation with tracked active hours, workout minutes, sport calories, and user goals.

## Changes
- `porting/oppo-watch-x2-cn/hal_bridges/dcc_stub/dccservice_stub.cpp`:
  - Fix `16129` (`63:1`) `parseHealthSwitchHostSet` to decode `Settings$HostSet` (`f18=HR, f6=OSA, f22=ALLSPO`, plus daily goals `f1..f4, f19`) instead of `Settings$McuSet` (`5/7/8/26`).
  - Handle `16133 -> 16134` (`Settings$McuAllSw`) and `16137 -> 16138` boot-time switch queries.
  - Fix `1537 -> 1538` (`DailySpO2DetailFetcher`) to encode `SpO2$SpO2Item` fields 2 & 3 as packed `ByteString` (`typeOffset` and `spo2` bit-packed bytes).
  - Fix `2305 -> 2306` (`HeartRateDetailFetcher`) to encode `HeartRateItem.offset_` in seconds (not minutes).
  - Implement dynamic `1835 -> 1836` (`Daily$ActivityStatsPacket`), `2329 -> 2330` (`HeartRate$HrStatDetail`), and `1543 -> 1544` (`SpO2$DailyOxygenStatsData`).
  - Upgrade Four Rings state: persist `mActiveHoursMask`, `mDailyWorkoutSec`, `mDailySportCalories`, and user goals (`mStepGoal/mCalorieGoal/mExerciseGoal/mActiveHourGoal`), increase `mStepHistory` cap to 512 buckets.
- `tests/test_oww251_port.py` & `dccservice_stub.cpp --self-test`: add failing-first tests for `Settings$HostSet` `16129`, `SpO2Item` ByteString packing, HR seconds offset, `1835/2329/1543`, and Four Rings active-hours/workout tracking.

## Data Structures
- `HealthPersistStateV3` / v4 extension preserving backward load compatibility with v3 files.

## Verification
- Static: host `g++ -std=c++17 -Wall -Wextra -Werror` compile.
- Runtime: failing-first TDD test -> passing `dccservice_stub --self-test` + `pytest`.
