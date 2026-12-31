# X3 Skin Temp, PWV PPG & 60s Checkup Hardware Ground Truth

## SM-L705F SkinTempSensor (MLX90632) & X3 HeyTemperature
- `sensors.default.so@0xa50ec` + `SkinTempHandler.java`: `data[0]` is a **packet tag** (`0..4`), NOT Celsius.
  - `data[0] == 1.0f`: packed batch of up to 3 samples at slots `k=1,5,9` -> `(idx, amb=data[k+1], obj=data[k+2], acc=data[k+3])` at `FREQUENCY=60s` (must allow `>=75s` capture window; 6s always fails!).
  - `data[0] == 2.0f`: single sample `obj=data[2]`. Tags `0,3,4`: metadata/ignore.
- X3 `HeyTemperature` `McuTemperatureStatsRecord`: `state=0` = normal data, `state=1` = no data, `state=2` = no effective data (inverted vs old stub). Field 5 packed deltas are **most-recent-first**. `7944` field 6 must always be populated (`state=1` when empty) or UI renders blank.
- Only arm the 30-min skin-temp cooldown after a **successful** reading (`mLastTempProbeSuccessMs`), using a short 60s cooldown on failures.

## SM-L705F ECG v1 Embedded PPG & X3 `libpwvLib.so` v3.0.3
- `ECGHandler.parseECGEventVersion1`: `pkt[64/76]=IR0`, `pkt[68/80]=R0`, `pkt[72/84]=G0`; `countFlag=0` -> 1 PPG/pkt, `countFlag=1` -> 2 PPG/pkt. (Old bridge swapped `G0` and `IR0`.)
- `libpwvLib.so` v3.0.3 ignores `IR0`, averages `gpd1..4` (`G0`), and requires uniform 250 Hz lockstep (`e==g0==ir0`), `ac/dc ∈ [0.0005, 0.01]`, `pat_cnt >= 6` in `[44, 400]` ms. Zero cross-channel bleed; cap stale hold to `3` packets; `minDelay=4000` us.

## 60s Checkup SpO2 & AFE4510S Exclusivity
- Single shared AFE4510S forbids overlapping ECG `69669` with optical SemSensors, **but** `mAssessmentLeadWatchActive` (`1553`) is NOT hardware ECG — only `mBridgeAfeEcgActive` (`GWEV type=3`) holds AFE4510S.
- Extend `mSpo2MeasureDeadlineMs` on mid-flight ECG preemption; serve real persisted SpO2 cache up to 15 min (`900s`); run post-ECG one-shot refresh via `mSpo2PostEcgRefreshActive` (independent of `bgAllowed`); never emit premature `1548 status=1`.
