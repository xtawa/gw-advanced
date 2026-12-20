# SM-L705F Battery Driver & Wireless Charging Analysis (V0.5)

## 1. Verified Hardware & Driver Stack `[Static-Verified]`

From stock `recovery.img` ramdisk modules and decompiled `recovery_dtbo` (`dtbo_00.dts`, `cps4019-charger@30`):

| Subsystem | Driver Module (in stock recovery ramdisk) | Power Supply / Sysfs Node | Key Details |
|---|---|---|---|
| **Battery Manager** | `lib/modules/sec-battery.ko` | `/sys/class/power_supply/battery/` | Main telemetry hub (`capacity`, `status`, `health`, `temp`, `voltage_now`, `current_now`, `charge_type`, `charge_counter`, `charge_full`, `charge_full_design`). |
| **PMIC / System Charger** | `lib/modules/s2mpw05_mfd.ko`, `s2mpw05-charger.ko`, `s2mpw05-muic.ko` | `/sys/class/power_supply/s2mpw05-charger/` | Exynos W1000 main PMIC charger interface. |
| **Fuel Gauge** | `lib/modules/s2mpw05-fuelgauge.ko`, `s2mpw05_adc_5535.ko` | `/sys/class/power_supply/s2mpw05-fuelgauge/` | Backup source for `capacity`, `voltage_now`, `current_now`, `temp`. |
| **Wireless Power Receiver (WPC)** | `lib/modules/cps4019-charger.ko` | `/sys/class/power_supply/wireless/` & `/sys/class/power_supply/wpc/` | I²C `@0x30` (`compatible = "cps4019,i2c"`), DT thermal cutoff `cps4019,tx-off-high-temp = <0x1e0>` (**48.0 °C**), `cc_cv_threshold = 0x37`, `half_bridge_threshold = 0x3c`. |
| **Thermistors** | `lib/modules/sec_thermistor.ko`, `exynos_thermal_v2.ko` | Thermal zones + `battery/temp` | `sec_ap_thermistor`, `sec_cp_thermistor`, `batt_temp` in tenths of °C. |
| **Stock Charger Binary** | `/system/bin/charger` | `android.hardware.health@2.0/2.1` | Present in recovery ramdisk for offline LPM charging mode. |

---

## 2. Critical Samsung Telemetry Semantics & Safety Rules

1. **`wireless/present` vs `wireless/online` Quirk**:
   - Proven in `upstream/meta-fresh/recipes-nemomobile/mce/mce/0001-battery-udev-present-is-no-charger-when-there-is-online.patch`: Samsung's `wireless` power supply reports `present=1` permanently (indicating the hardware receiver coil/IC exists).
   - **`gw_powerd.sh` strictly checks `wireless/online` and `wpc/online`** (never `present`) to determine whether a wireless charger is actively supplying power.
2. **No Synthetic `"Full"` Guessing**:
   - Trust the kernel `battery/status` string (`Charging`, `Discharging`, `Not charging`, `Full`, `Unknown`).
3. **Units & Power Estimate Honesty**:
   - `temp`: tenths of °C (`352` → `35.2 °C`).
   - `voltage_now`: normalized `µV → mV` if `> 100000`.
   - `current_now`: normalized `µA → mA` if `|I| > 10000`; sign convention (positive = charging vs discharging) varies across Samsung fuel-gauge kernels and MUST be verified on hardware `[Pending-Device]`. Raw sign is displayed transparently.
   - `V × |I|` is labeled strictly as **`Batt Est (mW)`**, NEVER as wireless charger pad input power.
   - Any missing or unreadable sysfs node displays **`N/A`** or **`Unknown`** — zero fabricated values.
4. **Hard Safety Boundaries**:
   - `gw_powerd.sh` is **strictly read-only**. It NEVER writes to `wc_enable`, `batt_slate_mode`, thermal thresholds, or voltage/current registers.
   - Advisory alerts only: `TEMP_WARN >= 42.0 °C`, `TEMP_HIGH >= 46.0 °C` (below CPS4019's `48.0 °C` hardware cutoff), `LOW_BATT <= 15%`, `CRIT_BATT <= 8%`.
   - **Never auto-powers off mid-operation**: High-risk writes (`gw_adb_backup.sh restore`) check battery >= 25% or active charging **before** starting, never aborting midway through `dd`.

---

## 3. Wireless Charging Feasibility in Recovery `[Analyzed]` / `[Pending-Device]`

- **Kernel Independence**: Because `sec-battery.ko`, `s2mpw05-charger.ko`, `s2mpw05-fuelgauge.ko`, and `cps4019-charger.ko` are all loaded in recovery ramdisk by the stock kernel, basic WPC negotiation, battery charging regulation, and thermal throttling operate inside kernel space independent of Android Framework / `system_server`.
- **Open `[Pending-Device]` Verification Items**:
  1. Confirm whether `cps4019-charger.ko` requires any external firmware blob from `/vendor/firmware` (none appeared in recovery ramdisk; CPS4019 typically runs from internal MTP/OTP flash).
  2. Confirm whether `android.hardware.health` HAL or Samsung charging daemon is needed to exit low-current trickle mode in recovery.
  3. Measure actual net battery current (`current_now` sign & magnitude) during sustained Wi-Fi ADB transfer with OLED blanked (120s idle blank) vs screen on, verifying whether net-positive charging is sustained below 44 °C.
