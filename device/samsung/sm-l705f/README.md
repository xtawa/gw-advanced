# Samsung Galaxy Watch Ultra (`SM-L705F` / `projectx2ul`) Device Support

- **Model**: `SM-L705F` (TGY region, stock firmware `L705FXXS3BZF4`)
- **Codename / Platform**: `projectx2ul` / `projectx2ulxx` / `erd5535` / `SRPXC18C003`
- **SoC**: Samsung Exynos W1000 (`s5e5535`)
- **Kernel**: ARM64 GKI `6.1.134-android14-11` (uncompressed `Image`, `37,702,144 B`)
- **Userspace ABI**: 32-bit `armeabi-v7a,armeabi` (`/system/bin/linker` only)
- **Recovery Partition**: PIT ID 21, `117,440,512 B` (112 MiB), Boot Header v2 (`page_size=2048`, `header_size=1660`)
- **Display**: 480×480 round AMOLED (`lx83806_sdc_x2_large`, `exynos-drm.ko`, 340 dpi)
- **Touch / Haptics**: Zinitix ZTM730 (`zinitix_ts_ztm730.ko`), Cirrus CS40L26 (`input-cs40l26-i2c.ko`)
- **Wi-Fi**: Samsung S.LSI SCSC Maxwell (`scsc_wlan.ko` + `vendor/firmware/wifi/mx140_*`)
- **Power / Wireless Charging**: PMIC `s2mpw05` (`s2mpw05-charger.ko`, `s2mpw05-fuelgauge.ko`, `sec-battery.ko`) + WPC `cps4019` (`cps4019-charger.ko`, `tx-off-high-temp = 48.0 °C`)
- **Verified Machine Manifest**: [`device.json`](device.json)
