# OPPO Watch X3 (`OWW261_11_A.318`) -> Galaxy Watch Ultra (`SM-L705F`) DSU Port

Reproducible Stage-2 EROFS DSU port of China domestic **OPPO Watch X3 (`OWW261_11_A.318`, project `25901`, ColorOS 17.0.0 Watch 8.0, Android 11 / SDK 30 / `armeabi-v7a`)** onto Samsung Galaxy Watch Ultra (`SM-L705F`, Exynos W1000 `s5e5535`, Android 16 vendor `202504`). The v0.5.0 integration includes the health, Bluetooth, power and thermal branches. Validate on hardware before distribution.

### v0.5.0 integration

Build matching system, system_ext and product images. The old system-only delta cannot replace WebView. The build stages a digest-pinned AOSP ARM WebView 128.0.6613.88 for the NFC card app crash seen in WebView 83. Set X3_WEBVIEW_APK to the exact offline APK or X3_KEEP_STOCK_WEBVIEW=1 to retain the donor provider. This is a legacy compatibility build. Verify provider selection with dumpsys webviewupdate and check the card app after boot. Test previously installed WebView updates separately for signer compatibility.

The X3 boot migration changes effective 340 dpi to 320 once, including a saved 340 override. Other custom densities are preserved.

The power branch disables the donor WatchTempController, raises HAL thresholds and can write batt_swelling_control. A forced process kill can skip cleanup. Validate thermal recovery and plug transitions on instrumented hardware before relying on this build.

## Verified Differences Adapted for X3 (`OWW261_11_A.318`) vs X2 (`OWW251_11_A.319`)

| Area | X2 (`OWW251_11_A.319`) | X3 (`OWW261_11_A.318`) | Adaptation Applied |
|---|---|---|---|
| Project / Identity Props | `OWW251` / `24908` / `24908,10,17.0.0;24912,10,17.0.0` | `OWW261` / `25901` / `XL901` / `25901,6,17.0.0` | Verbatim `/system/build_25901.prop` properties injected into `preadapt_config_a318.json` and `gw_oww261_port_a318.rc` |
| Display Density | `340` | **`320 dpi`** (`480x480` -> `240dp`, exact `2.0x`) | Fixed music-widget & Control Panel font squeezing in `preadapt_config_a318.json` & `composer_drm_bridge.cpp` |
| HeyTap Pairing Color SKU (`ro.hw.phone.color`) | `00000011` | `00202511` (verified in `HeySetupWizard` `OWW261` branch) | Updated to `00202511` so BLE FastPair & HeyTap Health recognize OPPO Watch X3 |
| Bluetooth Local Name & Link Health (`libbluetooth_shim.c`) | Hardcoded `"OPPO Watch X2"` | `"OPPO Watch X3 XXXX"` | Dynamic `ro.product.model`/`ro.product.marketname` detection, two-phase low-power BLE `0000bb15` advertising (`60s` fast -> `1000ms/-7dBm` standby), `CLOCK_BOOTTIME` timers, event-driven RFCOMM/BLE zombie-link detection + automatic disconnect/re-advertising recovery |
| NFC (`NfcNci.apk` / `nfc12_bridge` / `nfc_nci_jni_bridge`) | 139 methods | **140 methods + DH-only `NFA_MAX_EE_SUPPORTED=0` + `SCREEN_OFF_POWER_STATE=1`** | Bypasses locked Samsung eSE `0xC0`, checks every `NFA_*` polling/listening/discovery/power-substate return code before mutating state flags, disables active 13.56 MHz polling on screen-off while preserving passive HCE/Card Emulation listen mode, and persists user NFC OFF across reboots |
| Lockscreen Password | Missing `secure_lock_screen` | `android.software.secure_lock_screen.xml` + MCU `3347->3348` | Fixes `LockPatternUtils` crash and completes `PasswordSetSyncMcuActivity` handshake |
| Power / Overnight Deep Sleep / CPU & SELinux / Lift-to-Wake | QTI Perf storm + night MCU handoff | Zero-IPC `libqti_performance.so`, zero-spurious-wakeup `DisplayOffWatcher`, `CpuPowerProfileController` (node-level `requested`/`actual`/`pending`, readback verification, complete reverse rollback including write-succeeded/readback-failed nodes + mandatory full post-rollback disk re-verification, cache invalidation on failure, persisted baseline across Composer restarts, dynamic original cpuset restore without hardcoded `0-4`, verified Power HAL transactions, SELinux `sysfs_devices_system_cpu` + `cgroup`/`cgroup_v2` + `wake_alarm` + `gw_oww251_bridge self unix_dgram_socket`), `CLOCK_BOOTTIME` uevent `health@2.1` bridge (immediate plug/screen-on refresh + silent uevent stall recovery), motion-immune Wear Doze + notification/ANCS helper whitelist, `printk 3 4 1 3`, `wifi.supplicant_scan_interval=180`, unused Samsung vendor daemon pre-emption, read-only SIM/baseband wakeup telemetry | Eliminates overnight AP wakeups, partial-write CPU frequency lockups, silent SELinux/cpuset failures, permanent post-restart CPU capping, charging-status lag, and CHUB WOM bursts while keeping native X3 UX, 100% of `rild`/`HeyLPA`/`eUICC`/eSIM, and all thermal/battery safety cutoffs intact |
| Health / Unified Sensor Lifecycle / 60s Checkup / OSA / Skin Temp | Foreground-only | `HardwareStateReconciler` + `DccAfeHandshakeClient` + `VirtualSensorLifecycle` (strict `requested`/`actual`/`pending` separation, serialized `mExecLock` + `generation` preemption, bidirectional cross-process `GWEV`->`GWAK` AFE4510S ACK gating with checked `sendto()`/retries/timeout and `mAfeReleasePending` resync so ECG & SpO2/HRV/HR can NEVER overlap, per-channel exponential backoff `500ms -> 8s` + single-sensor `60s` fault isolation eliminating 50ms retry/log storms, Light re-prime retries, explicit native ECG lead-off termination notice after >10s screen-off/timeout/stall, deadline-bounded FMQ watchdog with 0 idle wakeups, no 5-min Compass kill while screen is ON), `SemOpticalControlSet` (zero SemSensor false-OFF drain with backoff + reconnect + conflict gate), Binder DeathRecipient + `sessionId` workout cleanup, priority-aware bounded MCU async dispatch queue preserving critical control messages over high-rate telemetry, exact deadline `poll()` timeout, `timerfd_settime()` fallback + `CAP_WAKE_ALARM` diagnostics, `CLOCK_BOOTTIME_ALARM` + wall-clock jump handling, real `sleepModeActive` preference + 22:00/08:00 boundaries, **60s Checkup ECG+PPG/PWV 250Hz lockstep**, MLX90632 Skin Temp, `HeyOsa` | Placing a hand on the watch never activates all sensors or leaves optical LEDs stuck ON; failed SemSensor/HAL disables never masquerade as OFF or trigger 20 Hz IPC storms; ECG never collides with pending-disable SpO2; removing the watch during a workout pauses HR and resumes on re-wear; 60s Health Checkup ECG+PPG/PWV stays in 250 Hz lockstep; real sensor data only (zero fabricated metrics) |
| Touch / Bezel / Back / Key Remap | v1 stabilizer | `TouchTapStabilizer` v3 (`SYN_DROPPED` & screen-off slot flush), right-arc-to-360° bezel, Control Panel & WatchFace horizontal bezel swipe, passive focus UDP, `KeyRemapController` + `WatchKeyRemap.apk` | Eliminates sleep touch lockup, multi-row drift, and back-key drop; adds customizable buttons and two-finger zoom for detected honeycomb grids |
| Camera / Safety / Media / Photo / Minimal Mode | — | `camera_assistant_ability=1`, `BmSwitch` `28161..28164`, `Safety` `17165` + grants, `hidden_api_policy=1` + CN captive portal, `WatchPhotoPicker.apk`, `WatchMinimalMode.apk` | Native AP Camera Remote, Bilibili playback fix, local watch photo picker, and standalone OLED minimal clock mode |
| Reserve APKs & JNI `.so` | 57 dirs (19 JNI apps) | 55 dirs (19 JNI apps incl. `LiCarWatch`, `HeyHeartRateBroadcast`) | `build_dsu_bundle_a318.sh` dynamically extracts all `lib/armeabi-v7a/*.so` across all `/system/reserve/*/*.apk` |

## Build

```bash
./porting/oppo-watch-x3-cn/build_dsu_bundle_a318.sh \
  --oww-zip        /path/to/OWW261_11_OTA_3180_all_202610191219.zip \
  --vendor-selinux /path/to/l705f/vendor/etc/selinux \
  --odm-selinux    /path/to/l705f/odm/etc/selinux \
  --out-dir        /path/to/dsu_out_oww261_a318_v0.5.0
```

(Or pass `--oww-parts /path/to/extracted/parts` containing `system.img`, `system_ext.img`, `product.img`.)

### X3 v0.4.8 watch UX

* Reuse the v0.4.7 tool signing key for updates. The builder checks the adjacent
  `build_oww261_v0.4.7/watchback.jks` when the current work directory has no key.
  Set `WATCH_TOOLS_KEYSTORE` for a custom path. WatchBackKey v3 and WatchKeyRemap v2
  rebuild from source by default. Older prebuilt overrides are incompatible.
* The builder fetches [NFC卡模拟 9.2.0](https://sj.qq.com/appdetail/com.yuanwofei.cardemulator)
  from Tencent, verifies the pinned SHA-256, package, signature, SDK and ABI, then stages
  the unchanged APK. For offline builds pass `--nfc-card-apk /path/to/NfcCardEmulator.apk`.
  On first boot the ordinary user app is installed unless already present. No root or
  NFC permissions are granted automatically. Test compatibility on the target watch.
* X3 applies font scale 0.94 once if the system scale is unset or 1.0. User changes
  and 320 dpi are retained. Verify the quick panel in Chinese on the round display.
* Check bezel GET focus while opening the grid (`grid`), quick panel (`ctrl_panel`)
  and dial (`watchface`). Detection uses event class names and `quick_center_show`.
  A launcher exposing only generic classes may require additional scene signals.
* Check manual SpO2 during acquisition, removal, and an ECG handoff. READY can
  refresh the UI once. Only completed sensor results supply a new measurement.

## Strict Zero-Wipe Incremental Upgrade (`v0.4.7 -> v0.4.8`)

Run on stock Samsung One UI Watch. The incremental script needs a release bundle containing
`blkdelta_apply`, `system_a318_v047_to_v048.bdp` and `v048_release.env` with source and target
hashes. Keep the matching extracted v0.4.7 folder on the watch. Include hashes for any retained
`system_ext` and `product` images in the release metadata. A script alone cannot update a watch.

The default mode replaces only `system_gsi`. It recognizes root slot, image and AVB key records
as metadata and requires an explicit enabled status after installation. Avoid the full installer
and the optional `--wipe` flag when retaining user data.

```sh
sh /sdcard/oww261_a318_patch_v048/apply_patch_a318_v048.sh
```
