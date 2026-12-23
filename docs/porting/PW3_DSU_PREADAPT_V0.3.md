# Pixel Watch 3 (`solios`, Android 16) -> Galaxy Watch Ultra (`SM-L705F`) EROFS DSU Pre-Adaptation v0.3

> **Status**: `OFFLINE_PRE_ADAPTED_AND_VERIFIED_PENDING_FIRST_WATCH_BOOT`
> **Donor**: Google Pixel Watch 3 (45mm Wi-Fi/BT, `solios`, `CP1A.260305.014.W2`, Android 16 / SDK 36 / `armeabi-v7a`, donor zip SHA-256 `1556356b5481a79629c168785c4a60f0bd51b759f9f68b8e47c24cdc1a013269`)
> **Target**: Samsung Galaxy Watch Ultra (`SM-L705U` running `SM-L705F` `L705FXXS3BZF4`, Exynos W1000 `s5e5535`/`erd5535`, Linux `6.1.134-android14-11`, `ro.board.api_level=202504`, 480×480 circular 340 dpi, unlocked BL + BakaSU)
> **Build Config**: [`porting/pixel-watch-3/preadapt_config.json`](../../porting/pixel-watch-3/preadapt_config.json)
> **Builders**: [`porting/pixel-watch-3/build_dsu_bundle.sh`](../../porting/pixel-watch-3/build_dsu_bundle.sh) + [`porting/pixel-watch-3/repack_erofs_preadapt.py`](../../porting/pixel-watch-3/repack_erofs_preadapt.py) + [`porting/common/ext4_to_erofs_preadapt.py`](../../porting/common/ext4_to_erofs_preadapt.py)

---

## 1. Deep Reverse-Engineering Upgrades (v0.2 -> v0.3)

Every change in v0.3 is grounded in binary/ELF/APK/kernel-module disassembly and live SM-L705F telemetry (`probe.txt`, `dsu_probe.txt`, stock `vendor`/`odm`/`vendor_dlkm` rootfs):

| Area | Root Cause Discovered via Reverse Engineering | Fix Applied in v0.3 | Verification |
|---|---|---|---|
| **Default-On Wi-Fi ADB (`:5555`) Hardening** | `system/etc/init/hw/init.usb.rc:104` runs `setprop sys.usb.config ${persist.sys.usb.config}` on `boot`. If `sys.usb.config` is already `mtp,adb`, re-setting it in `gw_l705f_port.rc` does **not** re-fire `vendor/etc/init/init.s5e5535.usb.rc:93` (`on property:sys.usb.config=mtp,adb -> start adbd`). | Added explicit **`start adbd`** in `on boot` AND **`restart adbd`** (plus `persist/service.adb.tcp.port 5555`, `sys.usb.config mtp,adb`) in `on property:sys.boot_completed=1` inside `overlay_files/gw_l705f_port.rc`. Kept **`ro.debuggable=0`** (avoiding `init.s5e5535.rc:375` `kgdboc`/`fiq_debugger`) and **`ro.adb.secure=0`**. Verified `plat_sepolicy.cil` explicitly allows `init -> adbd` transition (`u:r:adbd:s0`). | Live ARMv7 `secilc` PASS; `build.prop` & `.rc` verified inside built `system.img` |
| **Missing Hardware Prop Import (`/product/etc/build_${ro.boot.hardware}.prop`)** | `product/etc/build.prop:62` executes `import /product/etc/build_${ro.boot.hardware}.prop`. Real watch `dsu_probe.txt` reports `ro.boot.hardware=s5e5535` (`ro.board.platform=erd5535`), but PW3 only shipped `build_sol.prop` and `build_helios.prop`. Consequently, `ro.product.bootanim.file` (read by `libbootanimation.so` — `/product/media/` only contains `bootanimation-408.zip` & `bootanimation-456.zip`, no `bootanimation.zip`) and `ro.power.location.*` / `ro.stem_primary.location.*` (read by `com.google.android.wearable.jar` `WearableButtons`) were all unset in v0.2. | Added both `/product/etc/build_s5e5535.prop` and `/product/etc/build_erd5535.prop` (`0644 0:0 u:object_r:system_file:s0`) scaled to SM-L705F 480×480 circular coordinates: `ro.power.location.x=448, y=120` (top-right ~2 o'clock; rotated `32, 360`), `ro.stem_primary.location.x=448, y=360` (bottom-right ~4 o'clock; rotated `32, 120`), `ro.product.bootanim.file=bootanimation-456.zip`, and `ro.product.{device,name}_for_attestation=sol`. | Direct EROFS xattr & content verification PASS |
| **Critical Audio Policy Fix (`audioserver` XInclude Failure + BT A2DP Offload)** | Disassembly of PW3 `libaudiopolicycomponents.so` (`AudioPolicyConfig::loadFromApmXmlConfigWithFallback`) plus `xmllint --xinclude` on SM-L705F `/vendor/etc/` proved a **fatal audio bug in v0.2**: SM-L705F's `/vendor/etc/audio_policy_configuration.xml` (v1.0) includes nonexistent `a2dp_audio_policy_configuration.xml`, and `/vendor/etc/audio_policy_configuration_le_offload_disabled.xml` includes nonexistent `a2dp_in_audio_policy_configuration_7_0.xml` — both fail `libxml2` `xmlXIncludeProcess()` under AOSP `audioserver` (dropping to silent `setDefault()` stub!). Stock Samsung One UI uses `/vendor/etc/audio_policy_configuration_sec.xml` (v7.0), which also contains Samsung-only `AUDIO_DEVICE_IN_2MIC` (absent in PW3 `/system/lib/*audio*.so`). Furthermore, SM-L705F `/vendor/lib/hw/audio.bluetooth.default.so` binds Samsung's proprietary `ISehBluetoothAudioProviderFactory`, whereas PW3 `com.google.android.bt.apex` binds AOSP `android.hardware.bluetooth.audio`. | Set `persist.bluetooth.a2dp_offload.disabled=true` in `system/build.prop` and `product/etc/build.prop` (overriding `/vendor/build.prop`'s `false` while `ro.bluetooth.a2dp_offload.supported=true`). This directs PW3 `libaudiopolicycomponents.so` to load `/system/etc/audio_policy_configuration_a2dp_offload_disabled.xml` (absent in `/odm/etc` and `/vendor/etc`; `audioserver` has SELinux read access to `system_file`). Installed self-contained v7.0 `/system/etc/audio_policy_configuration_a2dp_offload_disabled.xml` derived from SM-L705F `audio_policy_configuration_sec.xml` + `bluetooth_audio_policy_configuration_7_0.xml` + `r_submix_audio_policy_configuration.xml` + `audio_policy_volumes.xml` + `default_volume_tables.xml`, omitting Samsung-only `AUDIO_DEVICE_IN_2MIC`, nonexistent `a2dpsink` HAL, and primary-module A2DP offload. | `xmllint --noout` PASS; 46/46 `AUDIO_*` enums verified present in PW3 `/system/lib/*audio*.so`; zero `xi:include` |
| **Physical Buttons (`s2mpw05-power-keys.kl` & `gpio_keys.kl`)** | Decoded PW3 `framework-res.apk` + `AndroidOverlayPixelWatchSysUi.apk` + `ClockworkSystemUI` + `services.jar`: PW3 is a 2-button Wear OS 6 system where `POWER` handles Home/Launcher (`config_shortPressOnPowerBehavior=5`), Wallet (`doublePress=3`), Power Menu (`veryLongPress=1`), and Water Lock exit, while `STEM_PRIMARY` is the **only** physical trigger for Recents (`config_shortPressOnStemPrimaryBehavior=1`), Last App (`doublePress=1`), and Assistant (`longPress=1`, since `config_longPressOnPowerBehavior=0`). Wear OS 6 uses native left-edge swipe (+ predictive back) for Back on every screen. | Added explicit `/system/usr/keylayout/s2mpw05-power-keys.kl` (`key 116 POWER WAKE`) for `/dev/input/event4` and updated `/system/usr/keylayout/gpio_keys.kl` (`key 580 STEM_PRIMARY WAKE`) for `/dev/input/event0`. Kernel 10s hard-reset (`sec_hard_reset_hook` on raw `KEY_POWER + KEY_APPSELECT`) operates below Android `.kl` and remains unaffected. | `dump.erofs` & `ErofsImage` xattr verification PASS |
| **Capacitive Virtual Rotating Bezel (`detent_bezel.idc`)** | Disassembled live SM-L705F `vendor_dlkm` `zinitix_ts_ztm730.ko` (AArch64 `.text` + `.rodata` + relocations) and PW3 `libinputflinger.so` (`CursorScrollAccumulator::process`, `RotaryEncoderInputMapper::reconfigure`/`sync`): (1) `ztm730_input_open` and `ztm730_aod_open` automatically invoke `ztm730_bezel_open` (enabling `DEF_OPTIONAL_MODE_WHEEL_ON_BIT` without Samsung `sysinput` HAL); (2) `ztm730_touch_work` emits `EV_REL REL_WHEEL` **`+1` for `[CW]`** and **`-1` for `[CCW]`** plus `EV_ABS ABS_MISC (0x28)`; (3) PW3 `CursorScrollAccumulator::process` passes raw `REL_WHEEL` sign unchanged, `RotaryEncoderInputMapper::sync` emits `AXIS_SCROLL = raw * device.scalingFactor` (auto-negating at `DISPLAY_ORIENTATION_180`), and Wear OS Views (`config_verticalScrollFactor=64.0dp`) scroll DOWN when `AXIS_SCROLL < 0`. | Added `/system/usr/idc/detent_bezel.idc` (`device.internal = 1`, `device.type = rotaryEncoder`, `device.res = 3.82` for 24 detents / 2π rad, `device.scalingFactor = -1.0` so CW scrolls DOWN ~64dp per detent). | ELF disassembly verified; EROFS xattr verification PASS |
| **NFC (`libnfc-nci.conf`) & Pixel/FeliCa Cleanup** | PW3 `/product/etc/libnfc-nci.conf` had `POLLING_TECH_MASK=0x00` (all tag polling disabled), `OFFHOST_LISTEN_TECH_MASK=0x04` (Japan FeliCa-only), and `HOST_LISTEN_TECH_MASK=0x01` (Type A only). SM-L705F ships NXP PN547/SNxxx (`/dev/pn547`, `/vendor/etc/libnfc-nxp.conf`, `HOST_LISTEN_TECH_MASK=0x07`, eSE1, global non-FeliCa XSA). PW3 also shipped unused Japan FeliCa, MCU allowlist, SCONE/EOS, ramdump, and Pixel adaptive charging sysconfigs. | Replaced `/product/etc/libnfc-nci.conf` with SM-L705F-aligned config (`POLLING_TECH_MASK=0xCF`, `HOST_LISTEN_TECH_MASK=0x07`, `OFFHOST_LISTEN_TECH_MASK=0x07`, `DEFAULT_ROUTE=0x00`, `DEFAULT_ISODEP_ROUTE=0x00`, `DEFAULT_OFFHOST_ROUTE=0x01`, `NFA_MAX_EE_SUPPORTED=0x02`). Deleted `etc/felica`, `etc/sysconfig/{felica_feature,vendor-apex-allowlist-mcudata,eos,ramdump_service_feature,adaptivecharging}.xml`. | `com.google.android.nfcservices.apex` keys & EROFS xattrs verified |
| **WristOrientation, BT & A/B Prop Cleanup** | PW3 `system/build.prop` had `config.enable_wristorientation=1` (causing `wear-service.jar` to attempt binding nonexistent `vendor.google_clockwork.wristorientation@1.0`). PW3 `product/etc/build.prop` retained 30 Qualcomm A/B partitions (`ro.product.ab_ota_partitions`), Pixel Seluna BT ID (`bluetooth.device_id.product_id=12547`), `persist.bluetooth.vendor.btsnoop=true`, and conflicting `bluetooth.hfp.version.config=0x109`. | Set `config.enable_wristorientation=0` in `system/build.prop`; removed `ro.product.ab_ota_partitions`, `bluetooth.device_id.product_id`, `persist.bluetooth.vendor.btsnoop`, and `bluetooth.hfp.version.config` from `product/etc/build.prop`; bumped `ro.gw_port.version=pw3-dsu-v0.3`. | Post-build `build.prop` assertions PASS |

---

## 2. Full Hardware & Subsystem Audit Matrix (SM-L705F vs PW3 v0.3)

| Subsystem | SM-L705F Hardware / Vendor HAL | PW3 v0.3 Status | Verification Level |
|---|---|---|---|
| **EROFS / fstab / Mount Points** | `fstab.s5e5535` requires `erofs` for `product` & `system_ext`; kernel LZ4/LZ4HC only; mounts `/cache`, `/efs`, `/prism`, `/optics`, `/omr` | LZ4HC level 9 EROFS built with `mkfs.erofs 1.8.9`; all 5 mount points present with exact stock UID/GID/mode/SELinux xattrs; both 20B binary `security.capability` preserved (`run-as`, `simpleperf_app_runner`) | **Offline Verified** (`fsck.erofs 1.8.9` & `1.7.1`, `ErofsImage` byte audit) |
| **SELinux Enforcing Policy** | `ro.board.api_level=202504`, `vendor_sepolicy.cil` + `odm_sepolicy.cil` + `plat_pub_versioned.cil` | All 10 v0.3 + vendor/odm CILs compile cleanly under live Android 16 ARMv7 `/system/bin/secilc` (`-m -M true -G -N -c 30`) -> **exit 0** (`1,514,915` B `sepolicy.bin`) | **Offline Verified** (live ARMv7 `secilc` via `qemu-arm-static`) |
| **Wi-Fi ADB (`:5555`)** | USB-less watch; `init.s5e5535.usb.rc` (`sys.usb.configfs=2`), `ro.debuggable=0` mandatory | `ro.debuggable=0`, `ro.adb.secure=0`, `service.adb.tcp.port=5555`, `persist.adb.tcp.port=5555`, `persist.sys.usb.config=mtp,adb`; `gw_l705f_port.rc` runs `start adbd` on `boot` & `restart adbd` on `boot_completed=1` | **Offline Verified** (ARM `adbd_main` + SELinux + `.rc`); **Pending Physical Boot** |
| **Display & AOD / DisplayOffload** | 480×480 340 dpi circular AMOLED (`mcd_panel`), `graphics.composer3@4`, Mali-G68 MP2 (`mali`), `vendor.google_clockwork.displayoffload2` (AIDL) + `@2.1` (HIDL) | `config.enable_display_offload=1`, `build_s5e5535.prop` -> `bootanimation-456.zip`; QTI display daemons/apps removed; 1:1 VINTF match | **Offline Verified** (VINTF + ELF + props); **Pending Physical Boot** |
| **Touchscreen** | Zinitix ZTM730 (`zinitix_ts_ztm730.ko`), `"sec_touchscreen"` `0..479`, `KEY_SLEEP` (142) palm-cover | `/system/usr/idc/sec_touchscreen.idc` (`touch.deviceType = touchScreen`), `persist.vendor.touch_offload=0`, `Generic.kl` maps `142 -> SLEEP` | **Offline Verified** (driver + IDC); **Pending Physical Boot** |
| **Rotary Bezel** | Zinitix capacitive virtual bezel (`"detent_bezel"` `/dev/input/event5`, auto-enabled by `ztm730_input_open`), `REL_WHEEL` `+1` CW / `-1` CCW | `/system/usr/idc/detent_bezel.idc` (`device.type = rotaryEncoder`, `device.res = 3.82`, `device.scalingFactor = -1.0`) | **Offline Verified** (`.ko` + `libinputflinger.so` disassembly); **Pending Physical Boot** |
| **Physical Buttons** | `s2mpw05-power-keys` (`116 KEY_POWER`, 2 o'clock), `gpio_keys` (`580 KEY_APPSELECT`, 4 o'clock); Quick Button middle key unconfirmed in DTBO | `s2mpw05-power-keys.kl` (`116 -> POWER WAKE`), `gpio_keys.kl` (`580 -> STEM_PRIMARY WAKE`), `build_s5e5535.prop` 480×480 button coordinates | **Offline Verified** (DTBO + `framework-res` + overlays); **Pending Physical Boot** (Quick Button event code TBD on device) |
| **Sensors & HealthServices** | `android.hardware.sensors.ISensors` (v3, 15 standard Wear OS sensors + 26 Samsung sensors), `vendor.google_clockwork.healthservices` (v3), `llob` feature | 1:1 AIDL/VINTF match; `config.enable_wristorientation=0` disables missing Pixel `wristorientation@1.0` binding; Fitbit/MCU bloat removed | **Offline Verified** (VINTF + `sensors.default.so` + `wear-service.jar`); **Pending Physical Boot** |
| **Audio & BT Audio** | `android.hardware.audio@7.0` (`audio.primary.s5e5535.so`, TAS25xx amp, ABOX DSP), `audio.effect@7.0`, `soundtrigger@2.3` | Self-contained v7.0 `/system/etc/audio_policy_configuration_a2dp_offload_disabled.xml` + `persist.bluetooth.a2dp_offload.disabled=true` + `ro.audio.ihaladaptervendorextension_enabled=false` + `media.settings.xml=/vendor/etc/media_profiles_V1_0.xml` | **Offline Verified** (`libaudiopolicycomponents.so` + `xmllint` + 46 enums); **Pending Physical Boot** (BT A2DP media with `audio.bluetooth.default.so` needs on-watch check) |
| **Vibrator / Haptics** | CS40L26 (`input_cs40l26_i2c.ko`), `android.hardware.vibrator` AIDL v2 (`IVibrator` + `IVibratorManager`, `compose`, `CLICK`/`TICK`/`DOUBLE_CLICK`/`HEAVY_CLICK`/`PWLE`) | Native AIDL v2 match; audited `PixelWatchHapticsOverlay2023Newer.apk` (`thud`/`click`/`tick` primitives; unsupported primitives safely fall back in Android 16 framework) | **Offline Verified** (HAL binary + overlay XML); **Pending Physical Boot** |
| **Wi-Fi** | `scsc_wlan.ko`, `android.hardware.wifi` (v3), `supplicant` (v4), `hostapd` (v3) | Stock `insmod_sh_wifi`, `wifi.rc`, `wifi_slsi.rc`, `wifi.interface=wlan0` untouched; 1:1 AIDL/VINTF match | **Offline Verified** (VINTF + vendor `.rc`); **Pending Physical Boot** |
| **Bluetooth** | `scsc_bt.ko`, `android.hardware.bluetooth@1.0` (HIDL) | `hwservicemanager` active; QTI BT HAL, LE Audio profiles, HFP SWB, Sniff offload, A2DP offload, Seluna product ID, and default btsnoop disabled; A2DP/AVRCP/GATT/HFP 1.7 preserved | **Offline Verified** (VINTF + `com.google.android.bt.apex` + props); **Pending Physical Boot** |
| **NFC / Secure Element** | NXP PN547/SNxxx (`/dev/pn547`), `android.hardware.nfc` (AIDL), `android.hardware.secure_element` (`ISecureElement/eSE1`), HCE/HCE-F | Replaced `libnfc-nci.conf` (`POLLING_TECH_MASK=0xCF`, `HOST/OFFHOST_LISTEN_TECH_MASK=0x07`, `DEFAULT_ROUTE=0x00`, `DEFAULT_OFFHOST_ROUTE=0x01`); removed Japan FeliCa configs | **Offline Verified** (NCI APEX + `libnfc-nxp.conf`); **Pending Physical Boot** |
| **GNSS** | Airoha AG3335 (`airoha_gps_driver.ko`), `android.hardware.gnss@2.1` + `@1.1` (HIDL), `airoha.anld-1-0`, `mtk_agpsd` | `hwservicemanager` active; `init.gps.rc` untouched; 1:1 VINTF match | **Offline Verified** (VINTF + vendor `.rc`); **Pending Physical Boot** |
| **Battery / Wireless Charging** | `cps4019` WPC + `s2mpw05-charger`/`fuelgauge`, `android.hardware.health` AIDL v4 | 1:1 VINTF match; removed Pixel-only `adaptivecharging.xml` | **Offline Verified** (VINTF + `probe.txt`); **Pending Physical Boot** |
| **PW3 Product Overlays Audit** | Audited all 40 APKs under `product/overlay/` & `system_ext/overlay/` via custom Android 16 compact `resources.arsc` + AXML decoder | Verified `PixelWatchAndroidOverlay2023/2024`, `PixelWatchHapticsOverlay2023Newer`, `WatchSpeakerModeOverlay`, `FrameworksOverlayClockwork`, `PixelWatchWearServicesOverlay2023/2024`, `AndroidOverlayPixelWatchSysUi`, `SysUIOverlayPixelWatch2024` contain zero fatal hardware/MCU/FeliCa hardcodes conflicting with SM-L705F | **Offline Verified** (all 40 overlay APKs parsed) |

---

## 3. Built Bundle Artifacts (`pw3_dsu_v0.3`)

| File | Size | 4096-Aligned | SHA-256 |
|---|---:|:---:|---|
| `system.img` | `1,038,721,024 B` (991 MiB) | Yes (`253,594` blocks) | `66ff1762850bb5c174cb04e99ea5a35f76ff5cd371dfd42da29ea6fc943962ec` |
| `system_ext.img` | `114,712,576 B` (110 MiB) | Yes (`28,006` blocks) | `e4c8560ce90a2b0f348c97be8412e408add83fcaa33d2e577209f6693f7c2726` |
| `product.img` | `1,025,425,408 B` (978 MiB) | Yes (`250,348` blocks) | `ecc3ad36e5f6d81464aa91f48d7b8d3b58814248b7854b2b19412a5c047ed1e4` |

Total: **2,178,859,008 bytes (2.03 GiB / 2.18 GB)** — built with `mkfs.erofs 1.8.9` (`-zlz4hc,9 -T0`), verified with `fsck.erofs --extract` on both `1.8.9` and system `1.7.1`, verified with live Android 16 ARMv7 `/system/bin/secilc` against SM-L705F `202504` `vendor` + `odm` CILs (exit 0, `1,514,915` B `sepolicy.bin`), and verified with `python3 -m unittest tests/test_dsu_preadapt.py -v` (4/4 PASS).

---

## 4. On-Watch One-Shot DSU Installation & Rollback

### Step 1 — Push Bundle to Watch (`/data/local/tmp/pw3_dsu/`)
```bash
adb connect <WATCH_IP>:5555
adb shell "mkdir -p /data/local/tmp/pw3_dsu"
adb push dsu_install_on_watch.sh dsu_stage2_loopback.sh SHA256SUMS.txt \
         system.img system_ext.img product.img /data/local/tmp/pw3_dsu/
```

### Step 2 — Run Directly in Watch Root Shell (`#` prompt)
Keep watch on the wireless charger (`>= 50%` battery):
```sh
# 1. Read-only EROFS loopback sanity check (zero writes)
sh /data/local/tmp/pw3_dsu/dsu_stage2_loopback.sh /data/local/tmp/pw3_dsu/system_ext.img

# 2. Install multi-partition ONE-SHOT DSU (4 GiB userdata_gsi; never modifies stock super/boot/recovery)
sh /data/local/tmp/pw3_dsu/dsu_install_on_watch.sh --dir /data/local/tmp/pw3_dsu --userdata-gib 4

# 3. Boot into Pixel Watch 3 Wear OS 6 (first boot takes 2-4 minutes; Wi-Fi ADB :5555 auto-starts)
reboot
```

### Step 3 — First-Boot Diagnostic Capture (Over Wi-Fi ADB `:5555`)
```bash
adb connect <WATCH_IP>:5555
adb shell "getprop ro.gw_port.version; getprop ro.product.bootanim.file; getprop sys.usb.config; getprop service.adb.tcp.port"
adb shell "dumpsys media.audio_policy | head -n 40"
adb shell "dumpsys input | grep -E 'detent_bezel|sec_touchscreen|gpio_keys|s2mpw05|RotaryEncoder' -A 5"
adb shell "dumpsys sensorservice | head -n 60"
adb logcat -d > pw3_v03_firstboot_logcat.txt
```

### Step 4 — Instant One-Shot Rollback (Zero Risk to Stock System)
Because `--single-boot` (`one-shot`) is active, **any forced reboot (hold Top + Bottom buttons ~10 seconds)** or normal `reboot` returns immediately to stock `SM-L705F` One UI Watch + BakaSU untouched. Clean up DSU space anytime with:
```sh
gsi_tool wipe && rm -rf /data/local/tmp/pw3_dsu
```
