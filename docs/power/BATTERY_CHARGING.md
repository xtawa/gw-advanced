# SM-L705F battery and CPS4019 recovery telemetry (L705FXXS3BZF4)

## Verified in the stock TGY recovery

The source is the extracted `SAMFW.COM_SM-L705F_TGY_L705FXXS3BZF4_fac` recovery, not a custom recovery image. The ramdisk's `lib/modules/modules.load.recovery` lists the Exynos W1000 PMIC, Samsung battery manager, fuel gauge, charger, wireless receiver and thermal modules; `modules.dep` records their dependency graph. The recovery DTBO pairs `battery` with `s2mpw05-fuelgauge` and `s2mpw05-charger`, and configures `cps4019-charger@30`. In the seven inspected DTBO entries, `cps4019,tx-off-high-temp=480` is a **DT configuration**, not a measured receiver cutoff.

| Source | Exact stock export | What it does not prove |
|---|---|---|
| `battery` (`sec-battery.ko`) | `voltage_now`: **µV**. `sec_bat_get_property` multiplies the gauge-cached millivolts by 1000. | A cached zero on probe/read failure is not measured 0 V. |
| `battery` | `current_now`: **mA**, not the generic Linux µA convention. `sec_bat_get_battery_info` requests gauge property 17 with selector 1 (the mA path in `s2mpw05_fg_get_property`), caches it and the battery getter exports it unchanged. | Offline analysis does not establish pad draw or net charging at runtime. Preserve the kernel sign. |
| `s2mpw05-fuelgauge` | The stock descriptor registers only property 4 (`online`). The internal voltage/current callbacks do not make those nodes visible in its standard sysfs directory. | Other builds may export direct values; never assume this model's primary units for a direct gauge node. |
| `wireless` (`sec-battery.ko`) | `online` is a Boolean cable-type result; `present` is tied to the receiver configuration. | Neither proves pack current. In particular, never use `present=1` as charging. |

The generic [Linux power_supply ABI](https://docs.kernel.org/power/power_supply_class.html) uses microvolts and microamps. Do not apply that policy to a vendor callback established to return mA, and never choose units by magnitude.

## Read-only monitor behavior

- The monitor applies the BZF4 defaults to **`battery` only**, after seeing `ro.product.system.model=SM-L705F`, `ro.build.version.incremental=L705FXXS3BZF4` and both matching active GNU module build notes in `/sys/module/{sec_battery,s2mpw05_fuelgauge}/notes`. The notes are rechecked per sample so missing/late/changed modules are not treated as identified. This is a telemetry attribution check, not a boot or security policy. Without that evidence, the stock defaults remain unknown rather than being inherited by another build.
- The extracted stock ramdisk has multicall `toolbox` (`getprop`) and `toybox` (`od`, `tr`, `cat`, `mv`, `sleep`), not separate binaries for those commands. The monitor can call the installed applets directly if command links are absent.
- State includes `UNIT_PROFILE`, `VOLT_RAW/UNIT/SOURCE` and `CURR_RAW/UNIT/SOURCE`. Explicit, independently verified per-node overrides are available via `GW_BATT_VOLTAGE_UNIT` / `GW_FG_VOLTAGE_UNIT` (`uV` or `mV`) and `GW_BATT_CURRENT_UNIT` / `GW_FG_CURRENT_UNIT` (`uA` or `mA`). Missing nodes or unknown units suppress the respective display conversion. Capacity is separate; a normalized current can remain unknown even when a percentage is available.
- The integer `VOLT_MV` and `CURR_MA` truncate toward zero; the estimate retains fractional mA internally before rounding down to integer mW. `BATT_EST_MW` is an **absolute battery-pack estimate**, not the wireless pad's input power or a direction flag. Never infer `Full` from `Not charging`, or charging from a single telemetry snapshot.
- The monitor reads sysfs and only writes its own state/log files. It does not change thermal thresholds, charger controls or partition operations. The existing `FLASH_SAFE` field is advisory: measured high temperature blocks; otherwise known capacity ≥25%, or ≥15% with the source online, meets its capacity check. Missing temperature does not prove a safe temperature.

## Cold/off-mode versus active recovery

Stock recovery starts the `default` and `hal` classes on `boot`; its generic ramdisk init defines `/system/bin/charger`, and the binary has HIDL Health 2.0/2.1 and a system-default fallback. The Samsung/S5E5535 init files do not supply an extra charger service. CPS4019 and PMIC modules have dependencies and a hardware configuration in the image. This is evidence that the software pieces are available, **not** that a cold pad attach reaches recovery, probes the receiver, enables sufficient pack current, or works while the screen/Wi-Fi is active.

No physical watch was connected for the analysis. Compare authorized read-only samples on/off the same pad under a controlled stock boot state. Record time, screen/network load, temperature, `battery/status`, signed current and a sufficiently long capacity trend; use a charge counter only when its node is actually exposed and reliable. In active recovery, compare screen on vs off to test sustained net charging separately from cold/off-mode behavior. Keep hardware protections intact.
