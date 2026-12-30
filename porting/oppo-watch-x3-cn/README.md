# OPPO Watch X3 (`OWW261_11_A.318`) -> Galaxy Watch Ultra (`SM-L705F`) DSU Port

Reproducible Stage-2 EROFS DSU port of China domestic **OPPO Watch X3 (`OWW261_11_A.318`, project `25901`, ColorOS 17.0.0 Watch 8.0, Android 11 / SDK 30 / `armeabi-v7a`)** onto Samsung Galaxy Watch Ultra (`SM-L705F`, Exynos W1000 `s5e5535`, Android 16 vendor `202504`), upgraded to **`v0.4.3`** based on live device telemetry (`session_20261230`).

## Verified Differences Adapted for X3 (`OWW261_11_A.318`) vs X2 (`OWW251_11_A.319`)

| Area | X2 (`OWW251_11_A.319`) | X3 (`OWW261_11_A.318`) | Adaptation Applied |
|---|---|---|---|
| Project / Identity Props | `OWW251` / `24908` / `24908,10,17.0.0;24912,10,17.0.0` | `OWW261` / `25901` / `XL901` / `25901,6,17.0.0` | Verbatim `/system/build_25901.prop` properties injected into `preadapt_config_a318.json` and `gw_oww261_port_a318.rc` |
| Display Density | `340` | **`320 dpi`** (`480x480` -> `240dp`, exact `2.0x`) | Fixed music-widget & Control Panel font squeezing in `preadapt_config_a318.json` & `composer_drm_bridge.cpp` |
| HeyTap Pairing Color SKU (`ro.hw.phone.color`) | `00000011` | `00202511` (verified in `HeySetupWizard` `OWW261` branch) | Updated to `00202511` so BLE FastPair & HeyTap Health recognize OPPO Watch X3 |
| Bluetooth Local Name (`libbluetooth_shim.c`) | Hardcoded `"OPPO Watch X2"` | `"OPPO Watch X3 XXXX"` | Dynamic `ro.product.model`/`ro.product.marketname` detection in shared `libbluetooth_shim.c` |
| NFC (`NfcNci.apk` / `nfc12_bridge` / `nfc_nci_jni_bridge`) | 139 methods | **140 methods + DH-only `NFA_MAX_EE_SUPPORTED=0`** | Bypasses locked Samsung eSE `0xC0` `NFA_DM_ENABLE_EVT` stall while keeping Device Host (`0x00`) HCE + Tag R/W active |
| Lockscreen Password | Missing `secure_lock_screen` | `android.software.secure_lock_screen.xml` + MCU `3347->3348` | Fixes `LockPatternUtils` crash and completes `PasswordSetSyncMcuActivity` handshake |
| Power / Nighttime Sleep / Lift-to-Wake | QTI Perf storm + night MCU handoff | Zero-IPC `libqti_performance.so`, `device_deep_sleep=0`, AOD guard, MCU `372`/`3329` Sleep Mode lift-to-wake gating, inotify display-off watchdog | Eliminates ~955/160s `IPerf@2.2` lookups, nighttime screen-on hang, and Sleep Mode wrist-wake |
| Health / 60s Checkup / OSA / Skin Temp / 24h | Foreground-only | AFE4510S ECG/PPG/SpO2 mutual exclusion + embedded PPG extraction, MLX90632 Skin Temp (`15875..15881`), `HeyOsa` (`17665..17672`, `2563/2564`), 24h on-wrist staggered scheduler (`16129->16130`) | Zero Nanohub silent resets; real sensor data only (zero fabricated metrics); persistent v2 ring buffers |
| Touch / Bezel / Back / Key Remap & Siren | v1 stabilizer | `TouchTapStabilizer` v3 (`SYN_DROPPED` & screen-off slot flush), right-arc-to-360° bezel, Control Panel & WatchFace horizontal bezel swipe, passive focus UDP, `KeyRemapController` + `WatchKeyRemap.apk` | Eliminates sleep touch lockup, multi-row drift, and back-key drop; adds customizable buttons & high-decibel emergency siren |
| Camera / Safety / Media / Photo / Minimal Mode | — | `camera_assistant_ability=1`, `BmSwitch` `28161..28164`, `Safety` `17165` + grants, `hidden_api_policy=1` + CN captive portal, `WatchPhotoPicker.apk`, `WatchMinimalMode.apk` | Native AP Camera Remote, Bilibili playback fix, local watch photo picker, and standalone OLED minimal clock mode |
| Reserve APKs & JNI `.so` | 57 dirs (19 JNI apps) | 55 dirs (19 JNI apps incl. `LiCarWatch`, `HeyHeartRateBroadcast`) | `build_dsu_bundle_a318.sh` dynamically extracts all `lib/armeabi-v7a/*.so` across all `/system/reserve/*/*.apk` |

## Build

```bash
./porting/oppo-watch-x3-cn/build_dsu_bundle_a318.sh \
  --oww-zip        /path/to/OWW261_11_OTA_3180_all_202610191219.zip \
  --vendor-selinux /path/to/l705f/vendor/etc/selinux \
  --odm-selinux    /path/to/l705f/odm/etc/selinux \
  --out-dir        /path/to/dsu_out_oww261_a318_v0.4.3
```

(Or pass `--oww-parts /path/to/extracted/parts` containing `system.img`, `system_ext.img`, `product.img`.)
