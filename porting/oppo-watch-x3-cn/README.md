# OPPO Watch X3 (`OWW261_11_A.318`) -> Galaxy Watch Ultra (`SM-L705F`) DSU Port

Reproducible Stage-2 EROFS DSU port of China domestic **OPPO Watch X3 (`OWW261_11_A.318`, project `25901`, ColorOS 17.0.0 Watch 8.0, Android 11 / SDK 30 / `armeabi-v7a`)** onto Samsung Galaxy Watch Ultra (`SM-L705F`, Exynos W1000 `s5e5535`, Android 16 vendor `202504`), upgraded to **`v0.4.5`** with unified sensor lifecycle management, `CLOCK_BOOTTIME` deep-sleep scheduling, verified CPU/cpuset & SELinux hardening, screen-off HCE listen-only NFC, and BT stale-link recovery.

## Verified Differences Adapted for X3 (`OWW261_11_A.318`) vs X2 (`OWW251_11_A.319`)

| Area | X2 (`OWW251_11_A.319`) | X3 (`OWW261_11_A.318`) | Adaptation Applied |
|---|---|---|---|
| Project / Identity Props | `OWW251` / `24908` / `24908,10,17.0.0;24912,10,17.0.0` | `OWW261` / `25901` / `XL901` / `25901,6,17.0.0` | Verbatim `/system/build_25901.prop` properties injected into `preadapt_config_a318.json` and `gw_oww261_port_a318.rc` |
| Display Density | `340` | **`320 dpi`** (`480x480` -> `240dp`, exact `2.0x`) | Fixed music-widget & Control Panel font squeezing in `preadapt_config_a318.json` & `composer_drm_bridge.cpp` |
| HeyTap Pairing Color SKU (`ro.hw.phone.color`) | `00000011` | `00202511` (verified in `HeySetupWizard` `OWW261` branch) | Updated to `00202511` so BLE FastPair & HeyTap Health recognize OPPO Watch X3 |
| Bluetooth Local Name & Link Health (`libbluetooth_shim.c`) | Hardcoded `"OPPO Watch X2"` | `"OPPO Watch X3 XXXX"` | Dynamic `ro.product.model`/`ro.product.marketname` detection, two-phase low-power BLE `0000bb15` advertising (`60s` fast -> `1000ms/-7dBm` standby), `CLOCK_BOOTTIME` timers, event-driven RFCOMM/BLE zombie-link detection + automatic disconnect/re-advertising recovery |
| NFC (`NfcNci.apk` / `nfc12_bridge` / `nfc_nci_jni_bridge`) | 139 methods | **140 methods + DH-only `NFA_MAX_EE_SUPPORTED=0` + `SCREEN_OFF_POWER_STATE=1`** | Bypasses locked Samsung eSE `0xC0`, disables active 13.56 MHz polling on screen-off while preserving passive HCE/Card Emulation listen mode (stops full RF only in reader-only mode), and persists user NFC OFF across reboots |
| Lockscreen Password | Missing `secure_lock_screen` | `android.software.secure_lock_screen.xml` + MCU `3347->3348` | Fixes `LockPatternUtils` crash and completes `PasswordSetSyncMcuActivity` handshake |
| Power / Overnight Deep Sleep / CPU & SELinux / Lift-to-Wake | QTI Perf storm + night MCU handoff | Zero-IPC `libqti_performance.so`, zero-spurious-wakeup `DisplayOffWatcher`, `CpuPowerProfileController` (readback-verified sysfs/cpuset writes, persisted baseline across Composer restarts, dynamic original cpuset restore without hardcoded `0-4`, SELinux `sysfs_devices_system_cpu` + `cgroup`/`cgroup_v2` + `wake_alarm`), `CLOCK_BOOTTIME` uevent `health@2.1` bridge (immediate plug/screen-on refresh + silent uevent stall recovery), motion-immune Wear Doze + notification/ANCS helper whitelist, `printk 3 4 1 3`, `wifi.supplicant_scan_interval=180`, unused Samsung vendor daemon pre-emption, read-only SIM/baseband wakeup telemetry | Eliminates overnight AP wakeups, silent SELinux/cpuset failures, permanent post-restart CPU capping, charging-status lag, and CHUB WOM bursts while keeping native X3 UX, 100% of `rild`/`HeyLPA`/`eUICC`/eSIM, and all thermal/battery safety cutoffs intact |
| Health / Unified Sensor Lifecycle / 60s Checkup / OSA / Skin Temp | Foreground-only | `VirtualSensorLifecycle` (separates `SensorService` subscriptions from HW suspend state, deadline-bounded FMQ watchdog catching 15s zero-event stalls with 0 idle wakeups, no 5-min Compass kill while screen is ON + auto-resume on wake, screen-on `TYPE_LIGHT` re-prime + NaN guard), strict `OpticalAfeArbiter` (`ECG > SpO2 > HRV > HR`), workout off-wrist pause & on-wrist auto-resume + paused-state schedule release + owner PID/binderDied cleanup, `CLOCK_BOOTTIME` + `CLOCK_BOOTTIME_ALARM` + `TFD_TIMER_CANCEL_ON_SET` wall-clock jump handling, real `sleepModeActive` preference (daytime naps) + 22:00/08:00 night-boundary scheduling, event-driven `fgBusy` wait + failure exponential backoff, **60s Checkup ECG+PPG/PWV 250Hz lockstep**, MLX90632 Skin Temp, `HeyOsa` | Placing a hand on the watch never activates all sensors or leaves optical LEDs stuck ON; removing the watch during a workout pauses HR and resumes on re-wear; 60s Health Checkup ECG+PPG/PWV stays in 250 Hz lockstep; real sensor data only (zero fabricated metrics) |
| Touch / Bezel / Back / Key Remap & Siren | v1 stabilizer | `TouchTapStabilizer` v3 (`SYN_DROPPED` & screen-off slot flush), right-arc-to-360° bezel, Control Panel & WatchFace horizontal bezel swipe, passive focus UDP, `KeyRemapController` + `WatchKeyRemap.apk` | Eliminates sleep touch lockup, multi-row drift, and back-key drop; adds customizable buttons & high-decibel emergency siren |
| Camera / Safety / Media / Photo / Minimal Mode | — | `camera_assistant_ability=1`, `BmSwitch` `28161..28164`, `Safety` `17165` + grants, `hidden_api_policy=1` + CN captive portal, `WatchPhotoPicker.apk`, `WatchMinimalMode.apk` | Native AP Camera Remote, Bilibili playback fix, local watch photo picker, and standalone OLED minimal clock mode |
| Reserve APKs & JNI `.so` | 57 dirs (19 JNI apps) | 55 dirs (19 JNI apps incl. `LiCarWatch`, `HeyHeartRateBroadcast`) | `build_dsu_bundle_a318.sh` dynamically extracts all `lib/armeabi-v7a/*.so` across all `/system/reserve/*/*.apk` |

## Build

```bash
./porting/oppo-watch-x3-cn/build_dsu_bundle_a318.sh \
  --oww-zip        /path/to/OWW261_11_OTA_3180_all_202610191219.zip \
  --vendor-selinux /path/to/l705f/vendor/etc/selinux \
  --odm-selinux    /path/to/l705f/odm/etc/selinux \
  --out-dir        /path/to/dsu_out_oww261_a318_v0.4.5
```

(Or pass `--oww-parts /path/to/extracted/parts` containing `system.img`, `system_ext.img`, `product.img`.)

## Zero-Wipe Incremental Upgrade (`v0.4.4 -> v0.4.5`)

Run on stock Samsung One UI Watch (never inside DSU); preserves `userdata_gsi` (pairing, apps, watchfaces, settings) by replacing only `system_gsi` in place:

```sh
sh /sdcard/oww261_a318_patch_v045/apply_patch_a318_v045.sh
```
