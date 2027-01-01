Back to [[plans/01-x3-health-checkup-temp-screenshot/overview]]

# Phase 3: 60s Checkup SpO2 & AFE4510S Scheduler

## Goal
Eliminate SpO2 scheduling deadlocks and premature timeouts during/around 60s health checkup while strictly preserving AFE4510S ECG vs SpO2/HR/HRV hardware mutual exclusion.

## Changes
- `porting/oppo-watch-x2-cn/hal_bridges/dcc_stub/dccservice_stub.cpp`:
  - Remove `mAssessmentLeadWatchActive` from `afeBusy`, deferred SpO2 release (`L6219/6226`), and `fgBusy` — only real hardware `mBridgeAfeEcgActive` holds AFE4510S.
  - Extend `mSpo2MeasureDeadlineMs` (+75s) when mid-flight `onAfeEcgActiveEvent(true)` defers an active SpO2 measurement, check deferred release before timeout, include deferred deadline in `considerDeadline`, and emit `407=1` on deferred resume.
  - Fix cold-start `GWAK BUSY` in `onAfeEcgActiveEvent(true)`: return `kDccAfeAckOk` immediately when `!mOpticalHwActualOn && mSensorLoopRunning` instead of forcing 500ms backoff.
  - Persist `mLatestSpo2TsSec` across restarts, keep real-SpO2 checkup cache window at `15 min` (`900s`, matching stock OPPO checkup), and arm a one-shot `mSpo2PostEcgRefreshPending` -> `mSpo2PostEcgRefreshActive` capture (independent of `bgAllowed`) after a deferred checkup `1547` is cancelled by `1547 {switch=0}`.
- `tests/test_oww251_port.py` & `dccservice_stub.cpp --self-test`: add failing-first tests for `1553`+`1547` non-deadlock when ECG off, mid-flight ECG preemption deadline extension, cold-start `GWAK OK`, and post-ECG refresh trigger.

## Data Structures
- `SensorHubBridge`: add `mLatestSpo2TsSec` (persisted), `mSpo2PostEcgRefreshPending`, and `mSpo2PostEcgRefreshActive`.

## Verification
- Static: host `g++ -std=c++17 -Wall -Wextra -Werror` compile.
- Runtime: failing-first TDD test -> passing `dccservice_stub --self-test` + `pytest`.
