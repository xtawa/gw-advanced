# OPPO Watch X3 (`OWW261_11_A.318`) -> Galaxy Watch Ultra (`SM-L705F`) DSU Port

Reproducible Stage-2 EROFS DSU port of China domestic **OPPO Watch X3 (`OWW261_11_A.318`, project `25901`, ColorOS 17.0.0 Watch 8.0, Android 11 / SDK 30 / `armeabi-v7a`)** onto Samsung Galaxy Watch Ultra (`SM-L705F`, Exynos W1000 `s5e5535`, Android 16 vendor `202504`), upgraded to **`v0.4.4`** with comprehensive overnight battery & sensor power optimizations.

## Verified Differences Adapted for X3 (`OWW261_11_A.318`) vs X2 (`OWW251_11_A.319`)

| Area | X2 (`OWW251_11_A.319`) | X3 (`OWW261_11_A.318`) | Adaptation Applied |
|---|---|---|---|
| Project / Identity Props | `OWW251` / `24908` / `24908,10,17.0.0;24912,10,17.0.0` | `OWW261` / `25901` / `XL901` / `25901,6,17.0.0` | Verbatim `/system/build_25901.prop` properties injected into `preadapt_config_a318.json` and `gw_oww261_port_a318.rc` |
| Display Density | `340` | **`320 dpi`** (`480x480` -> `240dp`, exact `2.0x`) | Fixed music-widget & Control Panel font squeezing in `preadapt_config_a318.json` & `composer_drm_bridge.cpp` |
| HeyTap Pairing Color SKU (`ro.hw.phone.color`) | `00000011` | `00202511` (verified in `HeySetupWizard` `OWW261` branch) | Updated to `00202511` so BLE FastPair & HeyTap Health recognize OPPO Watch X3 |
| Bluetooth Local Name (`libbluetooth_shim.c`) | Hardcoded `"OPPO Watch X2"` | `"OPPO Watch X3 XXXX"` | Dynamic `ro.product.model`/`ro.product.marketname` detection + two-phase low-power BLE `0000bb15` advertising (`60s` fast -> `1000ms/-7dBm` standby) |
| NFC (`NfcNci.apk` / `nfc12_bridge` / `nfc_nci_jni_bridge`) | 139 methods | **140 methods + DH-only `NFA_MAX_EE_SUPPORTED=0` + `SCREEN_OFF_POWER_STATE=0`** | Bypasses locked Samsung eSE `0xC0`, pauses RF discovery on screen-off, and persists user NFC OFF across reboots |
| Lockscreen Password | Missing `secure_lock_screen` | `android.software.secure_lock_screen.xml` + MCU `3347->3348` | Fixes `LockPatternUtils` crash and completes `PasswordSetSyncMcuActivity` handshake |
| Power / Overnight Deep Sleep / Lift-to-Wake | QTI Perf storm + night MCU handoff | Zero-IPC `libqti_performance.so`, zero-spurious-wakeup `DisplayOffWatcher` (direct file watch + `/dev` watch drop) plugged into `sensorHubWorkerLoop`, screen-off Cortex-A78 cap + `0-3` LITTLE cpuset, uevent-aware `health@2.1` bridge (`15s/60s/300s` + cached build-id + material-change dedup), motion-immune Wear Doze + trimmed whitelist, `printk 3 4 1 3`, `wifi.supplicant_scan_interval=180`, unused Samsung vendor daemon pre-emption (`vendor.health-samsung`, NXP eSE, `DM-daemon`, `hyper-default`), `hal_sensors_default` display sysfs SELinux rules | Eliminates overnight AP wakeups, screen-off big-core spikes, CHUB WOM Sleep/Theater bursts, and redundant `WAKE_ALARM`/`BLOCK_SUSPEND` daemons while keeping native X3 UX, eSIM/RIL, and all thermal/battery safety cutoffs 100% intact |
| Health / 60s Checkup (ECG+PPG PWV) / OSA / Skin Temp / Opt-In Scheduler | Foreground-only | Strict opt-in background probes (default OFF, legacy v2->v3 migration, native `16129` toggles preserved + optional `persist.gw.bg_health_probes=0` opt-out), default OFF-WRIST, non-wakeup Offbody, 60s wear dwell + passive-query non-triggering, screen-off/off-wrist/listener-drop immediate teardown, non-extendable deadlines, internal Samsung bio raw sensors hidden from public `getSensorsList()` + 120s/300s virtual watchdog, **60s Checkup ECG+PPG/PWV fix** (`values[5]=4.0f` skipCount, `values[1..4]` PD1..PD4, `+2` ECG frame stride, 250 Hz post-lead-on frame lockstep `e[i]==j[i]==o[i]`, 95s assessment window, `BODY_SENSORS` pre-grants), AFE4510S ECG/PPG/SpO2 mutual exclusion, MLX90632 Skin Temp (`15875..15881`), `HeyOsa` (`17665..17672`, `2563/2564`) | Placing a hand on the watch never activates all sensors or leaves optical LEDs stuck ON; 60s Health Checkup ECG + optical PPG/PWV streams stay in exact 250 Hz frame lockstep; real sensor data only (zero fabricated metrics) |
| Touch / Bezel / Back / Key Remap & Siren | v1 stabilizer | `TouchTapStabilizer` v3 (`SYN_DROPPED` & screen-off slot flush), right-arc-to-360° bezel, Control Panel & WatchFace horizontal bezel swipe, passive focus UDP, `KeyRemapController` + `WatchKeyRemap.apk` | Eliminates sleep touch lockup, multi-row drift, and back-key drop; adds customizable buttons & high-decibel emergency siren |
| Camera / Safety / Media / Photo / Minimal Mode | — | `camera_assistant_ability=1`, `BmSwitch` `28161..28164`, `Safety` `17165` + grants, `hidden_api_policy=1` + CN captive portal, `WatchPhotoPicker.apk`, `WatchMinimalMode.apk` | Native AP Camera Remote, Bilibili playback fix, local watch photo picker, and standalone OLED minimal clock mode |
| Reserve APKs & JNI `.so` | 57 dirs (19 JNI apps) | 55 dirs (19 JNI apps incl. `LiCarWatch`, `HeyHeartRateBroadcast`) | `build_dsu_bundle_a318.sh` dynamically extracts all `lib/armeabi-v7a/*.so` across all `/system/reserve/*/*.apk` |

## Build

```bash
./porting/oppo-watch-x3-cn/build_dsu_bundle_a318.sh \
  --oww-zip        /path/to/OWW261_11_OTA_3180_all_202610191219.zip \
  --vendor-selinux /path/to/l705f/vendor/etc/selinux \
  --odm-selinux    /path/to/l705f/odm/etc/selinux \
  --out-dir        /path/to/dsu_out_oww261_a318_v0.4.4
```

(Or pass `--oww-parts /path/to/extracted/parts` containing `system.img`, `system_ext.img`, `product.img`.)
