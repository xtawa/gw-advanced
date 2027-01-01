Back to [[plans/01-x3-health-checkup-temp-screenshot/overview]]

# Phase 2: Wrist Temperature Parsing, Encoding & Acquisition

## Goal
Fix `HeyTemperature` blank screen and zero-sample drops in `dccservice_stub.cpp` based on Samsung `SkinTempSensor`/`SkinTempHandler` (`FREQUENCY=60s`) and X3 `TemperatureContentView.b`.

## Changes
- `porting/oppo-watch-x2-cn/hal_bridges/dcc_stub/dccservice_stub.cpp`:
  - Track discovered `mSkinTempSensorType` dynamically instead of hardcoding `69686`.
  - Add pure `extractSamsungSkinTempSamples(const float data[16], ...)` decoding Samsung normal batches (`data[0]==1.0f` -> `obj_temp` at `data[3], data[7], data[11]`), debug events (`data[0]==2.0f` -> `data[2]`), ignoring header/trailer (`0/3/4`), and supporting scalar `data[0]` fallback.
  - Fix `encodeTemperatureUiStatsProto` (`15878` & `7944.6`): `state=1` ("No data") when empty, `state=0` (normal) + most-recent-first `temperatures` when populated, `yAxisRange=200`.
  - Always include field 6 (`temperature`) in `7944` (`CombinedStatsDataRsp`) so `HeyTemperature` never remains at `(-1, -1)`.
  - Increase `kTempSampleDurationMs` and `kBgTempProbeMaxMs` to `75000ms` (75s), call `setEventRate(sSkinTemp, 1000000)`, stamp 30-min rate limit only on success (`60s` fail cooldown), relax on-demand gate (drop 10s dwell & optical-idle check; keep `!displayOff && !mBridgeAfeEcgActive && notOffWrist`), trigger on-demand probe from `7943` when empty/stale, and default `mBgTempEnabled=true` (respecting `persist.gw.bg_health_probes=0`).
- `tests/test_oww251_port.py` & `dccservice_stub.cpp --self-test`: add failing-first tests for Samsung packed `data[0]==1.0f` parsing, non-69686 fallback type, `state=0/1` & `7944.6` non-blank encoding, and failure retry without 30-min lockout.

## Data Structures
- `SkinTempParsedBatch { float objTempC[3]; int count; }`

## Verification
- Static: host `g++ -std=c++17 -Wall -Wextra -Werror` compile of `dccservice_stub.cpp`.
- Runtime: failing-first TDD test -> passing `dccservice_stub --self-test` + `pytest`.
