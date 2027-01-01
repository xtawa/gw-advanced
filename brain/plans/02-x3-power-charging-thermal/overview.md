# Plan: X3 A.318 Power Consumption, Charging Speed & Wide Thermal Relaxation

Target: OPPO Watch X3 (`OWW261_11_A.318`) DSU on Samsung Galaxy Watch Ultra (`SM-L705F` / `L705FXXS3BZF4`, Exynos W1000 `s5e5535`, `sec-battery.ko` + `sec-sysfs.ko` + `sb-temp.ko` + `cps4019-charger.ko`).

## Verified Hardware & Software Boundaries

- `siop_level`, `batt_tune_*`, `batt_temp_control_test`, `charging_enabled` do **not** exist in stock SM-L705F `.ko` modules; `battery/lcd` is a dead write (`bat+0x79` never read).
- `sec-battery.ko` (`sec_bat_thermal_check`) enters `Warm` at `42.0°C` (`VOTER_SWELLING=19`: drops float voltage `4430 -> 4270 mV`, asserts `WPC-PHM`).
- `/sys/class/power_supply/battery/batt_swelling_control` (`0664`) clears only `VOTER_SWELLING=19` while leaving `VOTER_VBAT_OVP`, `VOTER_SYSOVLO`, `VOTER_FULL_CHARGE`, `sb-step` (`step-watch7`), `sb-temp` (`forced-ept` 49°C), `cps4019` (`tx-off-high-temp` 48°C), and `s2mpw05` PMIC hardware protection intact.
- X3 `wear-services.jar`: `WatchTempController` reads wrong/unreadable `thermal_zone10` (`enable_temp=1` default) causing false brightness clamp, `turnOffModem()`, 3s auto-shutdown, and 60s `SkinLowTempStrategy` wake alarms; `McuRecoveryMonitor` (`mcu_monitor_enable=1` default) acquires 20-min wakelocks and 5s `setExact` alarms.

## Phases (Independently Verifiable)

1. **Charging Thermal Relaxation & Telemetry**
   - `thermal20_bridge_service.cpp`: fix deci-°C (`120 < |raw| < 1000`) -> `380°C` SHUTDOWN bug; fix `CP`/`BLK`/`WPC` zone classification; widen `BATTERY` (`LIGHT=46..SHUTDOWN=66°C`), `USB_PORT` (`48..68°C`), `SKIN`/`PA` (`47..67°C`) while keeping CPU/GPU (`75..100°C`) & hard shutdown floors intact.
   - `health21_bridge_service.cpp`: add closed-loop fail-safe `ChargingThermalGovernor` toggling `batt_swelling_control` ONLY when actively charging in `[40.5°C, 47.0°C)` (hysteresis `45.0°C`, `blk_temp < 48.0°C`, `voltage_mv < 4480`, 10s active watchdog, startup + `SIGTERM`/`SIGINT` reset to `0`, fail-closed on any missing/invalid sensor); fix `plugChangeOut` wireless uevent wake storm; read real `current_max`/`voltage_max`; netlink reopen retry; cache verified `readCurrentProfile()`.
   - `gw_oww261_port_a318.rc` & `preadapt_config_a318.json`: chown/reset `batt_swelling_control 0`; set `ro.iorapd.enable=false`; pre-empt dead `common_dcs` & `bsp_kevent`.
   - `gw_oww251_diag.sh`: set `enable_temp=0` & `mcu_monitor_enable=0`.
2. **Display, Sensor & Bezel Wake-Storm Fixes**
   - `composer_drm_bridge.cpp`: check `alreadyRequested && mPowerOffConfirmed` before `writeDisplayStateSideEffects(false)`; un-latch `mForceCpuFallback` (3 consecutive fails + retry on wake/180 frames); cache `max_brightness`.
   - `sensors21_bridge_service.cpp`: fault-isolate `mAfeReleasePending` (stop 8s infinite screen-off wake loop); cache atomic `mDisplayOff` in `displayWatchLoop()` + fast-path `eventPumpLoop()`.
   - `gw_bezel_daemon.cpp`: exponential backoff + screen-off pause for missing evdev probes; cache `mDisplayOff` from inotify; guard touch forwarding while screen off.
3. **DCC, BT, NFC, Wi-Fi & Diag Idle Power Reduction**
   - `dccservice_stub.cpp`: pre-OOBE display-off sleep; post-OOBE `lastMonitorMs` dedup; `WatchfaceIdleMonitor` 60s backoff when non-watchface holds screen; pause `sStepCounter` when off-wrist + display off; send display-off hint to `libbluetooth_shim`.
   - `libbluetooth_shim.c`: downshift active `FAST_60S` BLE adv burst to `LOW_POWER` on display-off; cache `dlsym("_Znwj"/"_ZdlPv")`.
   - `nfc12_bridge_service.cpp`: `closeCommon()` uses live binder only (never boots `vendor.nfc_hal_service` / `pvdd` on close).
   - `wifi14_bridge_service.cpp`: no-op `enableLinkLayerStatsCollection` (unused stats).
   - `gw_oww251_diag.sh`: done flags + backoff on boot watcher; gate heavy boot `snapshot`s behind `.gw_want_boot_logcat`; skip redundant vibrator writes; re-apply `iw wlan0 power_save on`.
4. **Host Unit Tests, Full Pytest & Independent Pro Review**
   - Host C/C++ tests in `tests/test_oww251_port.py` covering every governor safety floor, hysteresis, thermal scaling, uevent dedup, bezel backoff, NFC close, and BLE downshift; 100% pytest pass + independent `pro` review.
