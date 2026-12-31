# SM-L705F Charging, Thermal & X3 A.318 Power Ground Truth

Verified by static AArch64 disassembly of stock `L705FXXS3BZF4` `.ko` modules (`sec-battery.ko`, `sec-sysfs.ko`, `sb-adc.ko`, `sb-temp.ko`, `sb-step.ko`, `sb-core.ko`, `cps4019-charger.ko`, `s2mpw05-charger.ko`, `ems.ko`), DTBO (`dtb_001/002`), and X3 A.318 (`OWW261_11_A.318`) smali.

## Kernel Charging & Thermal (`SM-L705F` / `s5e5535`)
- **Nonexistent on SM-L705F**: `siop_level`, `batt_tune_*`, `batt_temp_control_test`, `charging_enabled`, `batt_full_capacity`, `hv_charger_status`.
- **Dead write**: `/sys/class/power_supply/battery/lcd` writes `bat+0x79`, zero reads anywhere in `sec-battery.ko`/`sec-sysfs.ko`.
- **Thermistors (`sb-adc.ko`)**: `battery/batt_temp` & `battery/blk_temp` (read-only deci-°C; `store_attrs` is 8B no-op).
- **Wireless charging DTBO (`current_group_7`, Watch Ultra fast puck)**: `680 mA` peak, `chg_float_voltage = 4430 mV`, `high_temp_float = 4270 mV`.
  - `sec-battery.ko` (`sec_bat_thermal_check`): enters `Warm` at `batt_temp >= 42.0°C` (`VOTER_SWELLING=19`: drops float voltage `4430 -> 4270 mV`, asserts `WPC-PHM`), `Overheat` cutoff at `>= 50.0°C`.
  - `sb-temp.ko` (DT-only, zero sysfs): `temp-watch6` steps `FCC` down at `blk_temp >= 42.0°C`; `forced-ept` sends Qi EPT at `blk_temp >= 49.0°C`.
  - `cps4019-charger.ko`: `tx-off-high-temp = 48.0°C` (DT-only).
- **`battery/batt_swelling_control` (`0664`)**: clears ONLY `VOTER_SWELLING=19`; leaves `VOTER_VBAT_OVP`, `VOTER_SYSOVLO`, `VOTER_FULL_CHARGE`, `sb-step`, `sb-temp` (`forced-ept`), `cps4019` HW OTP/OVP, and `s2mpw05` PMIC protection intact. Must only be toggled by a fail-closed governor (`health21_bridge_service.cpp`, `[40.5°C, 47.0°C)` / `blk_temp < 48.0°C` / `V < 4480 mV`, 10s watchdog, reset to `0` on startup/unplug/`SIGTERM`).

## Exynos W1000 (`s5e5535`) Power Notes
- CPUFreq governor is Samsung EMS **EGO** (`ems.ko`), not `schedutil`. `ecs_dynamic` handles CPU4 sparing when `top-app`/`foreground` cpusets restrict to `0-3`. `ecs/cpus` expects a hex bitmask (`bitmap_parse`), not a cpulist.
- `/sys/devices/platform/exynos-ufcc/ucc/cstate_control`: default `1` = LPM enabled (`0` disables C-states; never set to `0`).

## X3 A.318 (`OWW261_11_A.318`) Framework Thermal / Wake Culprits
- `WatchTempController` (`wear-services.jar`): reads missing `sdm-skin-therm-usr` → falls back to wrong/denied `thermal_zone10` → false brightness clamp, `turnOffModem()`, 3s shutdown, and 60s `SkinLowTempStrategy` `setExactAndAllowWhileIdle` alarms. Disable via `Settings.System enable_temp=0`.
- `McuRecoveryMonitor` (`wear-services.jar`): acquires 20-min wakelock + 5s `setExact` alarms probing nonexistent `oplus,sensor-hub/reset`. Disable via `Settings.System mcu_monitor_enable=0`.
- `ThermalManagerService` only shuts down on `ThrottlingSeverity::SHUTDOWN`; `BatteryService` shuts down at `config_shutdownBatteryTemperature = 68.0°C`.
- `common_dcs`, `bsp_kevent`, `iorapd` are dead/unneeded daemons on SM-L705F DSU.
