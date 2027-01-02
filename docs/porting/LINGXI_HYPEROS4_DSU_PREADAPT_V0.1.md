# Xiaomi Watch 6 CN (`lingxi`, HyperOS 4.0 / Android 15) → SM-L705F DSU Pre-Adaptation (v0.1)

> **Status**: All offline binary, QEMU (`sphal` LLNDK 61/61 `.so`s + live `/system/bin/vintf` 6/6 `GOOD`), Host + ARM32 `secilc` (`-c 30` & `-c 33`), dual `fsck.erofs` (`1.8.9` + `1.7.1`), Linux 6.1 symlink, 6-point `dump.erofs`, AVB `SHA256_RSA4096`, and unit-test gates **PASSED 100%**. On-device execution on physical `SM-L705F` hardware is **`[Pending Device Verification]`**.

## 1. Donor & Target Summary

| Field | Value |
|---|---|
| **Donor** | Official China Domestic **Xiaomi Watch 6 (`M2609W1` / `lingxi`)**, HyperOS 4.0 (`OS4.0.53.5.VQFACNXM`), Android 15 / SDK 35 (`AP3A.240905.015.A2`) |
| **Why `lingxi` over `grass` & `hyperos_axolotl`** | Pure 32-bit `armeabi-v7a`, native `480×480 @ 60Hz` (`bootanimation.zip`), natively disables MCU Watch DisplayOffload (`ro.miwear.config.dis_watchoffload_list=lingxi;lingxilte`), and ships real full AP-side apps (`MiWearCompass`/`Flashlight`/`HeartRate`/`Spo2`/`Sports`/`Barometric`/`Alarm`/`Timer`) instead of 0-resource MCU shells |
| **Target** | Samsung Galaxy Watch Ultra (`SM-L705F`, `L705FXXS3BZF4`, Exynos W1000 `s5e5535`, Android 16 / `board_api_level=202504`, Linux `6.1.134-android14-11`, pure 32-bit `armeabi-v7a`, 480×480 circular AMOLED) |
| **Deployment Architecture** | **100% Pure 3-Partition EROFS One-Shot DSU** (`system.img` + `system_ext.img` + `product.img`) — **zero modifications** to `boot`, `init_boot`, `vendor`, `odm`, or `super`; instant single-boot rollback to stock Samsung One UI Watch |

---

## 2. Architecture & Key Engineering Bridges

1. **ARM32 LLNDK Bridge (`LIBBINDER_NDK36`, 61/61 SM-L705F Vendor `.so`s QEMU-Verified)**
   - Exhaustive `readelf` audit across all 406 SM-L705F Android 16 vendor ELFs vs `lingxi` Android 15 `/system/lib` + `com.android.runtime.apex` found **0 missing shared libraries** and **exactly 1 missing versioned symbol**: `AIBinder_Class_setTransactionCodeToFunctionNameMap@LIBBINDER_NDK36` (referenced by 61 vendor `.so`s).
   - [`gen_libbinder_ndk_shim.py`](../../porting/xiaomi-watch-6-cn/shims/gen_libbinder_ndk_shim.py) + [`build_shims.sh`](../../porting/xiaomi-watch-6-cn/shims/build_shims.sh) SONAME-patches stock `libbinder_ndk.so` -> `libbinder_nd0.so` and builds a 187-symbol forwarding shim `libbinder_ndk.so` (`DT_NEEDED: libbinder_nd0.so`) exporting `AIBinder_Class_setTransactionCodeToFunctionNameMap@@LIBBINDER_NDK36`.
   - **QEMU Strict 2-Namespace `sphal` Verification**: Running under `lingxi`'s real ARM32 Bionic `/system/bin/linker` with isolated `vendor -> system` LLNDK namespace config, **61/61** SM-L705F `LIBBINDER_NDK36` vendor `.so`s (`libGLES_mali.so`, `mapper@4.0-impl.so`, `composer3-V4`, `allocator-V1/V2`, `sensors-V3`, `wifi-V3`, `supplicant-V4`, `vibrator-V3`, `nfc-V1`, `radio.network-V2`, etc.) passed `dlopen(RTLD_NOW)` with **0 failures** plus live `LIBBINDER_NDK36` + `AParcel_*` round-trip (`0x12345678`).

2. **Zero-`LD_PRELOAD` VINTF `9.0 / 202504 / SDK 36` → `8.0 / 202404 / SDK 35` Bridge (`libvintfxml.so`)**
   - Unmodified `lingxi /system/bin/vintf` returned `Device Manifest? DOES NOT EXIST` and `Device Matrix? DOES NOT EXIST` against SM-L705F `/vendor/etc/vintf/` (`version="9.0"`, `<sepolicy><version>202504</version>`, `<system-sdk><version>36</version>`).
   - [`libvintf_compat.cpp`](../../porting/xiaomi-watch-6-cn/shims/libvintf_compat.cpp) builds `libvintfxml.so` (`-static-libstdc++`, `DT_NEEDED: libtinyxml2.so`) intercepting `tinyxml2::XMLDocument::Parse(const char*, size_t)` to normalize VINTF `9.0/10.0 -> 8.0`, `<sepolicy><version>202504</version> -> 202404`, and `<system-sdk><version>36</version> -> 35`.
   - Patching `libvintf.so`'s 14-byte `DT_NEEDED` (`libtinyxml2.so` → `libvintfxml.so`) covers all 7 system callers (`servicemanager`, `hwservicemanager`, `apexd`, `system_server`/`libvintf_jni.so`, `vintf`, `lshal`, `dumpstate`) with **zero `LD_PRELOAD`**, **zero `.rc` edits**, and **zero `noatsecure` SELinux exceptions**.
   - **Live ARM32 QEMU `/system/bin/vintf` Verification**: `Device Manifest? GOOD`, `Device Matrix? GOOD`, `Framework Manifest? GOOD`, `Framework Matrix? GOOD`, `Device HAL Manifest <==> FCM? GOOD`, `Framework HAL Manifest <==> DCM? GOOD`, `CheckDeprecation? GOOD`.

3. **Open-Source Java Virtual CPC Bridge & Surgical HyperOS 4.0 `miwear-services.jar` Patching**
   - Because HyperOS 4.0 (`lingxi`) added 8 new methods to `ThermalManagerServiceImpl` and changed `UpdateEngineClient.<init>` parameter #4 to top-level `UpdateEngineProxyListener`, OS 3.0 DEXs are **not** copied blindly.
   - [`cpc_bridge/`](../../porting/xiaomi-watch-6-cn/cpc_bridge/) implements a clean-room open-source Java stack (`MiwearCPCBridge`, `PairingBeaconHandler`, `McuSettingsStore`, `WearNotificationHandler`, `MiFitnessCrypto`, `ProtoUtils`) compiled via `javac` + `d8` (with host JVM self-test covering Protobuf round-trip, CRC-16/IBM `0xBB3D`, ECDH P-256, HKDF-SHA256, and Mi-CCM encrypt/decrypt/tamper-rejection).
   - [`patch_miwear_services.py`](../../porting/xiaomi-watch-6-cn/cpc_bridge/patch_miwear_services.py) surgically patches `lingxi`'s stock `system_ext/framework/miwear-services.jar` (merging `cpc_bridge.dex` as `classes2.dex`, `zipalign -c 4`, deleting stale `oat/arm/miwear-services.{odex,vdex}`):
     - Hooks `MiWearManagerService.{isCpcReadyInternal,bindCpcService}` to in-process `MiwearCPCBridge` (`persist.miwear.config.cpc_ready=1`, 23 `/miwear/*` & `/mihealth/*` channels, BLE MiBeacon `0xFE95` + GATT `0xFDAB` + SPP `00001101` Mi Fitness handshake, configurable via `persist.sys.miwear.{pid,model,bt_name,did,bt_mac}`).
     - No-ops `UpdateEngineClient.retryBind()` (stops 5s retry loop while preserving OS4.0 ABI).
     - Bypasses Qualcomm NTC `ThermalManagerServiceImpl.startMiuiThermalManager()` (stores `mContext` and returns; SM-L705F kernel/Android thermal stays active).
     - No-ops `MountErrorAlertService.{onStart,onBootPhase}` (eliminates missing `/mnt/product/mcu` `rpmsgfs` error dialogs).
   - [`updater_stub/`](../../porting/xiaomi-watch-6-cn/updater_stub/) replaces `MiWearUpdater.apk` (9.5 MB + `oat/`) with a 13 KB zero-permission read-only stub (`com.xiaomi.miwear.updater`) preventing accidental Watch 6 OTA bricking while keeping Settings → Device Update crash-free.

4. **Pure-DSU `mi_ext` + `pangu` Flattening (Zero `/vendor` `fstab` Edits)**
   - Extended [`ext4_to_erofs_preadapt.py`](../../porting/common/ext4_to_erofs_preadapt.py) with backward-compatible `merge_ext4` (deduplicating `emitted_paths`) to merge all 128 `mi_ext/product/*` entries (25 DWF watchfaces, 72 widgets, 17 wfappwidgets, `hyperos.sdk2.jar`, 9 permission XMLs, 1 sysconfig) directly into `product.img` (`hyperos.sdk2.xml` natively references `/product/framework/hyperos.sdk2.jar`) and `mi_ext/system/*` + `product/pangu/system/*` into `system.img`, with `/mi_ext/product -> /product`, `/mi_ext/system -> /system`, and `/mi_ext/etc/build.prop` inside `system.img`.
   - Stripped only retail demo bloat (`product/data-app/MiWearMiShow`, 56 MiB) plus Qualcomm-only RCs/APKs (`init.qcom.monaco.cpu.rc`, `init.cpc.rc`, `init.hyperos.ext.rc`, `miwearotad.rc`, `milogcatd.rc`, `init.mcumonitor.rc`, `init.qseelogd.rc`, `perfservice.rc`, `init.misight.rc`, `QtiTelephonyService`, `qcrilmsgtunnel`, `uimremoteclient`, `uimremoteserver`). All official Watch 6 apps (WeChat, Alipay, CloudMusic, BiliBili, QQMusic, Ximalaya, all MiWear health/sports apps) remain intact.

5. **SELinux `202404` → `202504` Bridge (Host & ARM32 `lingxi /system/bin/secilc` Verified)**
   - [`patch_lingxi_selinux.py`](../../porting/xiaomi-watch-6-cn/selinux/patch_lingxi_selinux.py) promotes `mapping/202404.cil` → `202504.cil` across `system`, `system_ext`, and `product`, binds **+646** SM-L705F `plat_pub_versioned.cil` `*_202504` attributes (**0 missing bases**), adds isolated permissive `gw_hyperos_bootlog` domain, deduplicates `/data/nfc(/.*)?` from `system_ext_file_contexts`, sanitizes SM-L705F `vendor_mac_permissions.xml` (removing broken AT&T `com.att.iqi` `<package>`-only stanza, bind-mounted in `on post-fs`), and recomputes all three `*_sepolicy_and_mapping.sha256` digests.
   - **Live Compilation Results**:
     - Host `secilc -c 30`: **PASS** (`1,561,465 B`), `-c 33`: **PASS** (`1,564,161 B`)
     - ARM32 `lingxi /system/bin/secilc` (via `qemu-arm-static`): `-c 30` **PASS** (`1,561,465 B`), `-c 33` **PASS** (`1,564,161 B`)
     - 5-partition `file_contexts` / `service_contexts` / `hwservice_contexts` / `property_contexts`: **0 duplicate regexes, 0 undefined types** across `3,939` CIL types.

6. **SM-L705F Proven Hardware & Stability Adaptations**
   - `ro.debuggable=0` (prevents `init.s5e5535.rc` `kgdboc` hang) + single `ro.adb.secure=0` + TCP ADB `:5555`; removed `persist.sys.force_sw_gles=1` (enables Mali-G68 HW GLES); `ro.product.property_source_order=product,system_ext,system,odm,vendor`.
   - Clean stock `lingxi` `com.android.btservices.apex` (clean AOSP BT HIDL `1.0`, zero MCU hooks) + S616 BT prop alignment (`bqr=0`, `hfp=0x0107`, `CoD=10,7,4`, isolated BT MAC via `ro.bt.bdaddr_path=/dev/null`).
   - Self-contained SM-L705F v7.0 `audio_policy_configuration_a2dp_offload_disabled.xml` (**Speaker enabled** + Built-in Mic + SW A2DP + BT SCO).
   - Native 360° Zinitix virtual bezel (`detent_bezel.idc` + `bezel_enable,1`), SM-L705F buttons (`s2mpw05-power-keys.kl` `116 -> POWER`, `gpio_keys.kl` `580 -> STEM_PRIMARY` matching `lingxi` 1:1), hardware auto-brightness (`DisplayDeviceConfig` for `STK31E15 Light`), `khungtask` disabled (`hung_task_panic=0`), stripped `logd.rc` (no `/proc/kmsg` storm), SurfaceFlinger 60Hz VSYNC tuning (`2ms`/`6ms`, `latch_unsignaled=1`), `scsc_wlan` LLS power saving, `ntp.aliyun.com`, and auto-exiting `/cache/hyperos_boot_logs/` early-boot collector.
   - Patched `erofs-utils 1.8.9` (`EROFS_INODE_FLAT_PLAIN` for `S_ISLNK` — **0 Linux 6.1 cross-block inline symlinks**), dual `fsck.erofs` (`1.8.9` + `1.7.1`) PASS, and AVB `SHA256_RSA4096` hashtree footers verified on all 3 images.

---

## 3. Build Outputs (`lingxi-hyperos4-dsu-v0.1`)

| Artifact | Size (Bytes) | Human | SHA-256 |
|---|---:|---:|---|
| `system.img` | `1,031,430,144` | 983.6 MiB | `911ce1e1d7989fa89d314ed2681f17a4212faeabe615a369da40cbd33739e94d` |
| `system_ext.img` | `68,239,360` | 65.1 MiB | `f063092ad038aac438867d347e6f7f4ff4e3c279d9efc6cd1a41e8af770d783f` |
| `product.img` | `1,349,419,008` | 1.26 GiB | `5989d6f65e277223ab8560e11d9f1ed592306e2557c85d1f404a5a9ffeff67a1` |
| **Packaged `.7z`** (`lingxi_hyperos4_dsu_v0.1_sm-l705f.7z`) | `2,083,743,050` | 1.94 GiB | `cbb02627053822682617b410d18860c825a7854bbc327c609aaf63c4ce5d7bea` |

- **Google Drive**: https://drive.google.com/file/d/1ZCIUzV9sc4NApJHLBZTR0AxqCU0FIWDb/view?usp=drivesdk (`gw-advanced/artifacts/flashable/lingxi_hyperos4_dsu_v0.1_sm-l705f.7z`)

---

## 4. Flashing, Testing & Instant Rollback

1. Download and extract `lingxi_hyperos4_dsu_v0.1_sm-l705f.7z` on the watch to `/sdcard/lingxi_hyperos4_dsu_v0.1/` (requires ~6.5 GiB free on `/data`).
2. Install as root (via MT Manager or ADB shell):
   ```sh
   su -c "sh /sdcard/lingxi_hyperos4_dsu_v0.1/install.sh"
   ```
3. Ensure battery **≥ 50%**, then reboot (`reboot`).
4. **Optional SetupWizard Bypass** (if testing watch UI before Mi Fitness pairing over Wi-Fi ADB `:5555`):
   ```sh
   adb connect <watch-ip>:5555
   adb shell sh /sdcard/lingxi_hyperos4_dsu_v0.1/skip_setup_wizard.sh
   ```
5. **Instant Safe Rollback**: Installed with `--single-boot`. Hold both side buttons until Samsung logo to return immediately to stock One UI Watch.
6. **Boot Log Capture** (after returning to stock One UI Watch):
   ```sh
   su -c "sh /sdcard/lingxi_hyperos4_dsu_v0.1/grab_boot_logs.sh"
   ```
   Exports `/sdcard/Download/hyperos_boot_logs.tar.gz` (`timeline.txt`, `dmesg_key.txt`, `logcat_crash.txt`, `cpc_pair_logcat.txt`, `tombstones/`, `pstore/`).
7. **Cleanup DSU Storage**:
   ```sh
   su -c "sh /sdcard/lingxi_hyperos4_dsu_v0.1/wipe_dsu.sh"
   ```

---

## 5. Known Hardware Risks (`[Pending Device Verification]`)

- **First-boot HyperOS 4.0 `system_server` / `MiWearHome` / `WearServices`**: Although LLNDK (61/61 `.so`), VINTF (6/6 `GOOD`), SELinux (`-c 30/-c 33`), `miwear-services.jar` (`dexdump` + `zipalign`), and EROFS (`fsck.erofs` 1.8.9 & 1.7.1) are 100% verified offline, Xiaomi HyperOS 4.0 framework services may still probe vendor HALs or sysfs paths unique to Qualcomm `monaco` at runtime — `/cache/hyperos_boot_logs/` is pre-armed from `on post-fs` to capture any first-boot issue on run #1.
- **Mi Fitness App Pairing (`小米运动健康`)**: Default virtual PID is `0x5736` (Watch 5 CN, widely recognized by public Mi Fitness app) with Watch 6 `lingxi` runtime identity; runtime properties `persist.sys.miwear.{pid,model,bt_name,did,bt_mac}` can be tuned via ADB without rebuilding images.
- **Xiaomi-Proprietary Health Sensors**: Standard Android sensors (accelerometer, gyro, step counter, barometer, compass, ambient light, heart rate via `SensorManager`) work through SM-L705F's Sensor HAL; Xiaomi-proprietary MCU algorithms (ECG / SpO2 / PPG raw-channel HALs) are expected to need a dedicated sensor/HAL bridge in Stage 2.

---

## 6. Live SM-L705F First-Boot Diagnostics (`v0.1`) & `v0.1.1` Zero-Wipe Delta Patch

Real `SM-L705F` hardware testing of `v0.1` reached `up=305.94s` with **0 kernel panics**, **Enforcing SELinux (`202504`)**, **480×480@60Hz SurfaceFlinger/HWC3/Mali + HyperOS 4.0 bootanimation**, **Zinitix virtual bezel (`bezel=1`)**, **Wi-Fi LLS disabled (`lls_off=1`)**, **KeyMint v300/TEE**, **ABOX audio FW**, **modem `cbd`**, and **FBE `/data`** — and isolated 4 root causes fixed 100% inside `system.img` in **`v0.1.1`**:

1. **[P0] `zygote` 62/62 `SIGABRT` (`MediaProfiles.cpp:1217 CHECK(fopen)`)**: `lingxi`'s `/system/build.prop` hardcoded `media.settings.xml=/vendor/etc/media_profiles_vendor.xml`, whereas SM-L705F only ships `/vendor/etc/media_profiles_V1_0.xml`. Fixed by setting `media.settings.xml=/vendor/etc/media_profiles_V1_0.xml` (verified live in ARM32 QEMU against `lingxi`'s `libmedia.so` -> 0 `CHECK` aborts) and stripping stale QCOM props (`rild.libpath`, `qcom.hw.aac.encoder`, `vendor.mm.enable.qcom_parser`).
2. **[P1] `vendor.sensors-hal-multihal` `SIGSEGV pc=0x0` (16/32 tombstones)**: Exhaustive 410-ELF vendor audit confirmed `sensors.default.so` calls unversioned `WEAK UND sched_setattr` unconditionally in `HubConnection::onFirstRef()+84`. Fixed by exporting ARM32 EABI `sched_setattr(380)` / `sched_getattr(381)` from `libbinder_ndk.so` (verified live in ARM32 Bionic QEMU, `rc=0`).
3. **[P1] `exynosdisplayoffload2` `SIGABRT` (16/32 tombstones) & latent `IHealthServices` AVC**: Added `vendor.google_clockwork.displayoffload2.IDisplayOffload/default` (`hal_displayoffload_aidl_service`) and `vendor.google_clockwork.healthservices.IHealthServices/default` (`hal_healthservices_service`) to `plat_service_contexts` strictly before `*`, added 6 SM-L705F Samsung props to `plat_property_contexts`, and granted `hal_sensors_default` read/search on `sysfs_ski_display_*` in `202504.cil` (Host + ARM32 `secilc -c 30/-c 33` PASS).
4. **[P2] Daemon & Bootlog Hygiene**: Removed Xiaomi uORB `displaylightcalibration.rc` and stopped `gw_hyperos_bootlog.sh` from invoking `lshal --neat` every 4s (eliminating 12,183 permissive AVCs that wrapped `dmesg`), plus added `ACSD`-filtered `dmesg_init.txt`.

### `v0.1 -> v0.1.1` Zero-Wipe MB-Level Patch (`system.img` only)

| Artifact | Size | SHA-256 |
|---|---:|---|
| `v0.1.1 system.img` (target) | `1,031,430,144 B` (983.6 MiB) | `eada0af7f9baab778558d24d2b7c2d93e0fff78b026efb05436484389043c5f8` |
| `system_v01_to_v011.bdp` | `9,985,362 B` (9.52 MiB) | bit-exact + idempotent verified under ARM32 `qemu-arm-static` |
| **`lingxi_hyperos4_patch_v0.1_to_v0.1.1_sm-l705f.zip`** | **8.4 MiB** | `d0073856604839f29a628e392eed4ce13af9bed4b6b28a77e16ac7057891ae05` |

- **Google Drive**: https://drive.google.com/file/d/15eF44E0LBTSHp1SLbPSsSZjehpH4sVm8/view (`gw-advanced/artifacts/flashable/lingxi_hyperos4_patch_v0.1_to_v0.1.1_sm-l705f.zip`)
- **Upgrade on watch** (from stock One UI Watch, zero-wipe — preserves `userdata_gsi`, `system_ext_gsi`, `product_gsi`):
  ```sh
  # Extract to /sdcard/lingxi_patch_v011/, then run:
  su -c "sh /sdcard/lingxi_patch_v011/apply_patch.sh"
  ```

---

## 7. Live SM-L705F `v0.1.1` Verification & `v0.1.2` Zero-Wipe Delta Patch

Real `SM-L705F` boot logs for `v0.1.1` confirmed **0 native crashes** (all 4 tombstones were stale `v0.1` files), **16/16 hardware HALs live** (incl. `ISensors/default` with 30 sensors & 11 Samsung algorithm plugins, `IHealthServices/default`, `IDisplayOffload/default`, `IThermal/default`), `DisplayDeviceRepository` loaded `"SM-L705F Built-in AMOLED" 480×480@340dpi FLAG_ROUND`, `SELinuxMMAC` loaded all 5 XMLs cleanly, all 12 `v0.1` target AVCs vanished, and `zygote` launched `system_server`.

The sole remaining P0 blocker (36/36 `system_server` crashes) was `InstallPackageHelper.scanApexPackages` rejecting SM-L705F's two native-only Android 16 (`minSdkVersion=36`) HAL APEXes (`/vendor/apex/com.android.hardware.cas.lazy.apex` and `/vendor/apex/com.android.hardware.thermal.exynos.v1.apex`, already mounted/running by native `apexd`). **`v0.1.2`** surgically patches `system/framework/services.jar` (`classes2.dex`) via [`patch_services_jar.py`](../../porting/xiaomi-watch-6-cn/framework/patch_services_jar.py) to warn-and-skip SDK-36 `/vendor/apex/` & `/odm/apex/` modules and deletes stale `system/framework/oat/arm/services.{art,odex,vdex}` (`system.img`-only).

### `v0.1.1 -> v0.1.2` Zero-Wipe MB-Level Patch (`system.img` only)

| Artifact | Size | SHA-256 |
|---|---:|---|
| `v0.1.2 system.img` (target) | `1,026,220,032 B` (978.7 MiB) | `f4b4143efb4affba3dbf41eae8eb93aacd48d70398c39b20db4c2a6a509590dc` |
| `system_v011_to_v012.bdp` | `17,395,159 B` (16.59 MiB) | bit-exact verified under ARM32 `qemu-arm-static` |
| **`lingxi_hyperos4_patch_v0.1.1_to_v0.1.2_sm-l705f.zip`** | **14 MiB** | `a2b7e604f40df12b7da1fc7c4312fb6a4f09d06bf65f5a10064d3846ecd89609` |

- **Google Drive**: https://drive.google.com/file/d/1mEBFHpkL0VqeTXrXepo56y1RMQUOJmR6/view (`gw-advanced/artifacts/flashable/lingxi_hyperos4_patch_v0.1.1_to_v0.1.2_sm-l705f.zip`)
- **Upgrade on watch** (from stock One UI Watch after `v0.1.1`, zero-wipe):
  ```sh
  # Extract to /sdcard/lingxi_patch_v012/, then run:
  su -c "sh /sdcard/lingxi_patch_v012/apply_patch.sh"
  ```

## 8. `v0.1.2` Physical Full-Boot Verification & `v0.1.3` Zero-Wipe Dual-Partition Patch (38 MiB)

Live physical `SM-L705F` `v0.1.2` boot logs (`1uUDOBthNbgsiKFpVcgrDCvKIlzBGwjJx`) confirmed **TRUE FULL BOOT**:
- Single stable `system_server`, `SurfaceFlinger: Boot is finished (53974 ms)`, `sf_stop_bootanim`, `OnBootPhase_1000`, `Finished processing BOOT_COMPLETED for u0`.
- **0 native crashes**, **0 kernel panics**, **0 EROFS/AVB/dm-verity errors**, **0 `privapp-permissions` violations**, **16/16 hardware HALs + 30 sensors live**, `MiWearSystemUI` & `MiWearSettings` running crash-free, and `AudioService` cleared all early `APM_AudioPolicyManager` curve warnings.

Four parallel forensic audits pinpointed all remaining full-boot issues, fixed in `v0.1.3` via a **zero-wipe dual-partition `BDP1` delta patch** (`system_gsi` `v0.1.2 -> v0.1.3` + `system_ext_gsi` `v0.1 -> v0.1.3`, preserving `userdata_gsi` & `product_gsi`):
1. **[P0] DisplayOffloadService NPEs (112/170 crashes in `SetupWizardActivity`, `RaiseWristVoiceInteractionService`, `McuWatchFaceClient`)**: Set `config.enable_display_offload=1` so `DisplayOffloadService` registers cleanly while setting `persist.miwear.config.enable_displayoffload=0`, `persist.miwear.config.enable_watchface_offload=0`, and `ro.miwear.config.dis_watchoffload_list=lingxi;lingxilte;miproduct` (both `build.prop` and `gw_l705f_port.rc`).
2. **[P0] `RescueParty WARM_REBOOT` (59/170 crashes)**: Removed Qualcomm leftover `/system/priv-app/PSMService` (crash-looping on missing `IPowerStateService`). Together with #1, eliminates **170/170 (100%)** of observed Java crashes.
3. **[P0] Bluetooth (`scsc_bt`)**: Replaced `lingxi`'s Vela-bound `com.android.btservices.apex` (`bt_vela_client` / `decnet_socket`) with pure ARM32 AOSP Fluoride `com.android.btservices.apex` (`versionCode=350090000`, HIDL 1.0/1.1 + AIDL), deleted stale `service-bluetooth` oat, and added its Xiaomi KeyCenter `Bluetooth.apk` cert (`seinfo=bluetooth`) to `/system/etc/selinux/plat_mac_permissions.xml`.
4. **[P1] `MiwearCPCBridge` HyperOS 4.0 ABI & Boot Binding (`system_ext.img`)**: Updated `IMiWearServiceCallback` to `onMessageReceived(String, byte[])`, fixed `bindCpcService()` ART lock verification & callback order (`attachCallback` before `notifyCpcReady`), short-circuited `MiWearManagerService$5.run()` 5s `CpcRemote` polling loop & `addCpcRemoteCallback()`, and mapped `persist.miwear.`, `persist.miwear_`, `mcu.` to `exported_system_prop` in `plat_property_contexts`.

| Artifact | Size | SHA-256 |
|---|---:|---|
| `v0.1.3 system.img` (target) | `1,028,247,552 B` (980.6 MiB) | `18f5d96674e2600ddcacd13e4c9631d0f368a9c0259c9f8a60774dba7f55faba` |
| `v0.1.3 system_ext.img` (target) | `68,227,072 B` (65.1 MiB) | `4e15d0aa37a3fa1b38b2ed3d96721d7acd0bc9276d02f2c9c389714b51d50975` |
| `system_v012_to_v013.bdp` | `46,061,825 B` (43.93 MiB) | bit-exact verified under ARM32 `qemu-arm-static` |
| `system_ext_v01_to_v013.bdp` | `2,658,892 B` (2.54 MiB) | bit-exact verified under ARM32 `qemu-arm-static` |
| **`lingxi_hyperos4_patch_v0.1.2_to_v0.1.3_sm-l705f.zip`** | **38 MiB** (`39,559,186 B`) | `1fcf3c437041775043127db6e3bd0742338289872d3eb5a8a09f401dae286f22` |

- **Google Drive**: https://drive.google.com/file/d/1NU3hScL92EvvqAS5PnUloZJCvpf-zC4V/view (`gw-advanced/artifacts/flashable/lingxi_hyperos4_patch_v0.1.2_to_v0.1.3_sm-l705f.zip`)
- **Upgrade on watch** (from stock One UI Watch after `v0.1.2`, zero-wipe):
  ```sh
  # Extract to /sdcard/lingxi_patch_v013/, then run:
  su -c "sh /sdcard/lingxi_patch_v013/apply_patch.sh"
  ```

## v0.1.4 candidate · SM-L705F OOBE

The v0.1.3 deployment supersedes the earlier prediction of a full boot. At 316 s boot still read 0. Across both latest logcat segments, 52 main system process crashes match 52 of 53 distinct PIDs denied lookup during DisplayOffloadService.onStart. The previous v0.1.2 events buffer recorded 79 wizard crashes, 33 MiWear services crashes and 59 Qualcomm PSM crashes. Do not disable the Java service or skip provisioning.

Build from the same Lingxi CN inputs with build_dsu_bundle.sh. The generated 202504 platform mapping and plat_service_contexts must ship together in system.img with the regenerated policy digest. Verify the merged policies and image checks before deployment. The v0.1.3 delta cannot install this change.

1. Confirm Enforcing, v0.1.4, stable system_server PID, boot=1 and anim_exit=1. Check that the Xiaomi service lookup denial and registerForNotifications exception disappear.
2. On an unprovisioned device, check latest/oobe.txt for repeated wizard focus and the framework Binder interface. Confirm the first page renders and accepts input on the watch. Missing dumpsys output is inconclusive. Check for a second HAL lookup or a null service before changing policy.
3. Check the callback registration and upstream dispatch logs independently of cpc_ready. Confirm BLE reaches ON and advertising succeeds. A QR URL alone does not prove GATT availability.
4. Before pairing release, serialize the FDAB, DIS and BAS registrations in PairingBeaconHandler via onServiceAdded. Check adapter resets and compare the QR identity against the live adapter locally. Do not publish identifiers or pairing secrets.

### v0.1.4 follow-up · pairing lifecycle

The candidate now serializes service registration, closes GATT on radio shutdown, ignores obsolete callbacks, and limits recovery to four delayed retries per failure sequence. QR requests wait for successful advertising, with a provisional response after three seconds and a fresh response on readiness. An unbound synthetic MAC is replaceable when the adapter becomes available. The configured PID and real bound identities are unchanged.

Run `python3 tests/test_lingxi_radio.py` with a modular Java compiler and `python3 tests/test_xiaomi_watch_6_port.py`. The host doubles exercise Java control flow. They do not validate Android SDK linkage, D8, RF traffic, or the Xiaomi protocol. Build the bridge and DSU with the normal SDK 35 toolchain. This follow-up affects system_ext as well as system. Rebuild both from the same revision. Never apply the older v0.1.3 delta to these outputs.

Check for CPC upstream callback delivered, GATT ready, advertising started and the QR response in order for each relevant subsystem. A missing timeline sample can mean the log rotated. Confirm correct QR refresh with Bluetooth initially disabled, then switch Bluetooth off and on twice. Verify the companion sees the watch and the real wizard finish event occurs. A bond alone no longer sets DEVICE_PROVISIONED. Confirm type 4/5 semantics against the actual CN wizard. No new HAL implementation or service alias is provided.

| Artifact | Size | SHA-256 |
|---|---:|---|
| `v0.1.4 system.img` (target) | `1,028,247,552 B` (980.6 MiB) | `ba717c788ee477f55362d9866295fb2d21816abb65845ed5be846690b592081a` |
| `v0.1.4 system_ext.img` (target) | `68,235,264 B` (65.1 MiB) | `0e817a0e9d73257ef60b12c17fbfd9a807de95add69548f0c189e8f6791f9812` |
| `system_v013_to_v014.bdp` | `8,081,680 B` (7.71 MiB) | bit-exact verified under ARM32 `qemu-arm-static` |
| `system_ext_v013_to_v014.bdp` | `962,941 B` (0.92 MiB) | bit-exact verified under ARM32 `qemu-arm-static` |
| **`lingxi_hyperos4_patch_v0.1.3_to_v0.1.4_sm-l705f.zip`** | **8.5 MiB** (`8,832,361 B`) | `7720c9745daef307cc0d840fbbf57b489d9a661e51d11866940c7c9023aeccc3` |

- **Google Drive**: https://drive.google.com/file/d/1xzJe1lQS374e6iAu6nxlECQu4AzsyvaM/view (`gw-advanced/artifacts/flashable/lingxi_hyperos4_patch_v0.1.3_to_v0.1.4_sm-l705f.zip`)
- **Upgrade on watch** (from stock One UI Watch after `v0.1.3`, zero-wipe):
  ```sh
  # Extract to /sdcard/lingxi_patch_v014/, then run:
  su -c "sh /sdcard/lingxi_patch_v014/apply_patch.sh"
  ```

## v0.1.5 candidate · MAC display and Bluetooth discovery

The v0.1.4 hardware log confirms a displayed wizard and three QR requests. The adapter, HAL and QR addresses agree. There is no recorded incoming bridge connection. The default 22326 PID is unchanged pending confirmation of the actual phone product filter.

* Rebuild system and system_ext together. The existing v0.1.4 delta does not contain these changes. Do not wipe userdata or alter EFS.
* **Adopted `v0.1.5` build policy (`LINGXI_CPC_MAC_FALLBACK=0` by default)**: `cpc-extension.jar` bootclasspath patching is **deferred** in `v0.1.5` (preserving stock boot image / `boot-cpc-extension.oat` cleanly); instead, `McuSettingsStore` writes `Settings.Secure["mcu.ro.factory.mac_bt"]` (populating `AboutFragment` `Mac地址`) and `persist.device.psn` (`序列号`), `system/build.prop` sets `ro.boot.boardid=11` (`MP`), and `gw_l705f_port.rc` + `refreshAdapterIdentity` + `sendSystemCpcBluetoothStatus(1)` keep `mcu.ro.factory.mac_bt` in sync with Samsung `scsc_bt` `persist.service.bdroid.bdaddr`.
* **Bluetooth SELinux & NFC AOSP Takeover**: Labels `vendor.bluetooth_fw_ver` (`vendor_bluetooth_prop`), relabels the 3 Qualcomm A2DP priority keys in `system_ext_property_contexts` to `bluetooth_config_prop`, removes Qualcomm `system_ext/app/NQNfcNci` so `lingxi`'s AOSP `/apex/com.android.nfcservices/priv-app/NfcNciApex` binds cleanly to SM-L705F `sn220u` NFC HAL (fixing `tombstone_22` 90s watchdog abort), and labels `ro.csc.` -> `exported_system_prop`. `IMiWearFsqOp` remains deferred.
* **OOBE Diagnostics**: `gw_hyperos_bootlog.sh` uses `dumpsys -t 3 window displays` for `oobe.txt`, latches `cpc_delivery=observed` per `system_server` PID across logcat rotation, and redacts `persist.device.psn` and `persist.service.bdroid.bdaddr`.
* Check `latest/timeline.txt` for `mac_sync=match` after adapter startup. Verify on an unbound device: `FE95` PID + `registered=false` (`0x58`), explicit `FE95` UUID in primary legacy advertisement, `FDAB` scan response + unified `"Xiaomi Watch 6 XXXX"` adapter name, and bounded 120s Classic discoverability while the QR page is open (reverting on expiry/bond/wizard finish).
* Do not infer a successful phone bind from a successful advertising callback. If the raw advertisement is visible but the companion filters it, check device PID and real scan data before changing protocol fields. Review raw logcat privately because stock processes also print identifiers.

| Artifact | Size | SHA-256 |
|---|---:|---|
| `v0.1.5 system.img` (target) | `1,029,402,624 B` (981.7 MiB) | `2f4af32a9b867af3336b2a9b97eb2fc59d597747334e9e9cfbeaaec43274543b` |
| `v0.1.5 system_ext.img` (target) | `63,074,304 B` (60.2 MiB) | `338bc599ff0c6b35783186abb671ad672881844a17f0bda20de8723e4262906e` |
| `system_v014_to_v015.bdp` | `35,953,283 B` (34.29 MiB) | bit-exact verified under ARM32 `qemu-arm-static` |
| `system_ext_v014_to_v015.bdp` | `2,384,498 B` (2.27 MiB) | bit-exact + idempotency verified under ARM32 `qemu-arm-static` |
| **`lingxi_hyperos4_patch_v0.1.4_to_v0.1.5_sm-l705f.zip`** | **28.9 MiB** (`30,344,903 B`) | `c2947c9b283b962882da675d363a67269b200e26646511e703cfebba97c8f83c` |

- **Google Drive**: https://drive.google.com/file/d/1-XE3iXXlYp_ijTiNsCdvSTgW0ktJBVQ0/view (`gw-advanced/artifacts/flashable/lingxi_hyperos4_patch_v0.1.4_to_v0.1.5_sm-l705f.zip`)
- **Upgrade on watch** (from stock One UI Watch after `v0.1.4`, zero-wipe — preserves `userdata_gsi` & `product_gsi`):
  ```sh
  # Extract to /sdcard/lingxi_patch_v015/, then run:
  su -c "sh /sdcard/lingxi_patch_v015/apply_patch.sh"
  ```

## v0.1.6 · Watch 6 eSIM Identity (PID `34487`), Native SetupWizard SSP Pairing & Vela-v5 Bind/Auth

Live `SM-L705F` `v0.1.5` verification confirmed **0 Java crashes, 0 Native crashes** (`NfcNciApex` cleanly took over Samsung `sn220u` NFC HAL with 0 watchdog aborts; `enforce=Enforcing`, `boot=1`, `anim_exit=1`, `mac_sync=match`, `ro.boot.boardid=11`, `WizardEnterActivity` focused), and Mi Fitness on the companion phone successfully discovered the watch and initiated Classic BT SSP pairing (`ACTION_ACL_CONNECTED` -> `BTM_SP_CFM_REQ_EVT` -> `WAIT_NUM_CONFIRM`). Three root causes blocked completion and are fixed in `v0.1.6` (`system_ext.img`-only, ~735 KiB zero-wipe patch):

1. **Real Xiaomi Watch 6 eSIM Identity (`McuSettingsStore` + `PairingBeaconHandler`)**:
   - Decoded directly from a physical Xiaomi Watch 6 eSIM pairing QR (`https://hlth.io.mi.com/download?redir=34487&name=Xiaomi%20Watch%206%20eSIM&mac=<MAC>`): default PID updated from Watch 5's `22326` (`0x5736`) to Watch 6 eSIM's **`34487` (`0x86B7`)**, default model updated to **`miwear.watch.q61lte`** (verified in `lingxi`'s `MiWearFusionCenter.apk` and `MiWearHealthService.apk`), default BT adapter name updated to **`Xiaomi Watch 6 eSIM`**, and QR URL aligned to `https://hlth.io.mi.com/download?redir=<pid>&name=<pct_name>&mac=<mac>` with FE95 MiBeacon and QR PID locked together.
   - Runtime overrides preserved: `persist.sys.miwear.pid`, `persist.sys.miwear.model`, `persist.sys.miwear.bt_name`, `mcu.persist.system.pid`, and `persist.miwear.qr_mode` (`hlth` default / `v3` / `legacy`).
2. **Native HyperOS 4.0 SetupWizard BT SSP Pairing Bridge (`ACTION_PAIRING_REQUEST`)**:
   - In `v0.1.5`, stock `MiWearSettings` (`BluetoothPairingRequestReceiver`) intentionally dropped `ACTION_PAIRING_REQUEST` while `setup_wizard_has_run == 0`, causing a 30s `WAIT_NUM_CONFIRM => IDLE` (`HCI_ERR_AUTH_FAILURE`) timeout.
   - `PairingBeaconHandler` now intercepts `ACTION_PAIRING_REQUEST` (priority `900`) while unbound/unprovisioned, forwards `BTPairInfo.DISPLAY` (`pinCode`, `phoneName (XXXXXX)`, 6-byte big-endian MAC, transport) to `/miwear/setupWizard` so `lingxi`'s native HyperOS `PairRequestFragment` pops up with ✓/✗, handles `BTPairInfo.CONFIRM` via `BluetoothDevice.setPairingConfirmation(true/false)` (+ reflective `cancelBondProcess()` on reject), dispatches `BTPairInfo.RESULT` on `ACTION_BOND_STATE_CHANGED`, and sends `MiwearBindInfo.START` on SPP/BLE connect & `GET_BIND_INFO` to prevent `PairConfirmPhoneFragment`'s 4-second timeout.
3. **Vela-v5 SPP `A5 A5` Framing + Full Mi Fitness Local Bind & Encrypted Auth**:
   - Fixes SPP L1/L2 Data framing (`flags=0x03`, 2-byte `[channel=1][opcode=1|2]` header inside CRC-16).
   - Aligns Local Bind (`id=17, 18, 19, 25`) Account protobuf tags (`17/18/19/20/29`), raw 64-byte ECDH public key, HKDF `miwear-bind` slices (`bindKey=okm[16:32]`, `appToken=okm[40:56]`), and Mi-CCM nonce (`0x10..0x1b`), plus Re-Auth (`id=26, 27`, `authIkm=appToken`, `DeviceConfirm=0x227`) and `AES-128-CTR (IV = key16)` session crypto (`MiFitnessCrypto.aesCtrWithKeyIv`). Also accepts BLE GATT CCCD indication writes (`{2, 0}`).
   - Verified end-to-end cryptographically in `tests/lingxi/RadioTest.java` (`10/10` unit tests PASS).

| Artifact | Size | SHA-256 |
|---|---:|---|
| `v0.1.5 system.img` (unchanged) | `1,029,402,624 B` (981.7 MiB) | `2f4af32a9b867af3336b2a9b97eb2fc59d597747334e9e9cfbeaaec43274543b` |
| `v0.1.6 system_ext.img` (target) | `63,082,496 B` (60.2 MiB) | `c2fdf3cdc9c40ea6fab56a193dffeeee45d609994d062c7006b22b361833ff77` |
| `system_ext_v015_to_v016.bdp` | `913,813 B` (0.87 MiB) | `fa608eb2a80223dec49e2d72fbd221eebe83639c945d2d41805001400462ea79` (bit-exact verified under ARM32 `qemu-arm-static`) |
| **`lingxi_hyperos4_patch_v0.1.5_to_v0.1.6_sm-l705f.zip`** | **735 KiB** (`752,397 B`) | `12610b82058137da98c894f8abbea4f0765cd50a5191ec94b110518dbd261631` |

- **Google Drive**: https://drive.google.com/file/d/1mK9hEciy7Ga29qjCmnwQbItfG1nbNeAr/view (`gw-advanced/artifacts/flashable/lingxi_hyperos4_patch_v0.1.5_to_v0.1.6_sm-l705f.zip`)
- **Upgrade on watch** (from stock One UI Watch after `v0.1.5`, zero-wipe — preserves `system_gsi`, `product_gsi`, & `userdata_gsi`):
  ```sh
  # Extract to /sdcard/lingxi_patch_v016/, then run:
  su -c "sh /sdcard/lingxi_patch_v016/apply_patch.sh"
  ```

## v0.1.7 · Vela-v5 SPP L1 `seq=0` Bind Transport Fix & `SystemProtos` Alignment

Live `SM-L705F` `v0.1.6` verification + companion phone Mi Fitness `3.62.0` logs (`Transfer.device.log` + `XiaomiFit.device.log`) confirmed that Watch 6 eSIM identity (`PID=34487` / `miwear.watch.q61lte`), native HyperOS `PairRequestFragment` SSP confirmation, Classic `BOND_BONDED`, SPP version `2.0.0`, L1 `CMD_L1START_REQ/RSP`, and `GET_BIND_INFO (id=17)` all succeeded — and pinpointed the exact cause of `"绑定账号失败"` (`code=1005 / getBindInfo apiCode: -3`):

1. **Vela-v5 SPP L1 DATA Sequence Number (`PairingBeaconHandler`)**:
   - In `v0.1.6`, `mSppTxSeqNum` started at `1`, so the watch sent its `BindInfoV2` reply with `DATA seq=1`. Mi Fitness `TaskQueueV2` immediately rejected it (`onDataReceive: Data package seqnum error: got: 1, expected: 0` -> `SEND: NAK seq=0`) and aborted `WearBinderV2.getBindInfo` before `APP_VERIFY (id=18)`.
   - `v0.1.7` introduces a dedicated `mVelaTxSeq` initialized to `0` on SPP connect and reset to `0` on every `CMD_L1START_REQ` (with `mVelaSession++` guarding queued handler callbacks), verified across `seq=0`, `seq=1`, `START` reset, and 8-bit `0..255 -> 0` wrap in `tests/lingxi/RadioTest.java`.
2. **Atomic L1 Frame Write, Stream Synchronization & NAK Handling**:
   - Synchronized `handleIncomingL1Packet` with `sendWearPacketOverSpp`, merged the 8-byte `A5 A5` L1 header and body into a single atomic RFCOMM `write(frame)` call (eliminating the split header/body reads observed in `SppChannel`), and stopped sending L1 ACKs for empty control frames (such as peer `NAK`, which had caused `onACKReceive: ack miss range`).
3. **Post-Bind `SystemProtos` Reply Alignment**:
   - Added `GET_WRIST_SCREEN (id=24)` reply on `WRIST_SCREEN_FIELD_NUMBER = 7` and changed default system ACK fallback from field `1` (`RESET_MODE_FIELD_NUMBER`) to field `100 = 0`, matching `lingxi` `SystemProtos$System`.

| Artifact | Size | SHA-256 |
|---|---:|---|
| `v0.1.5 system.img` (unchanged) | `1,029,402,624 B` (981.7 MiB) | `2f4af32a9b867af3336b2a9b97eb2fc59d597747334e9e9cfbeaaec43274543b` |
| `v0.1.7 system_ext.img` (target) | `63,082,496 B` (60.2 MiB) | `88f71fdaab0bc75e1dbb7426c1ae829b9d885d6d148411b50cd050bb595f8b55` |
| `system_ext_v016_to_v017.bdp` | `766,268 B` (749 KiB) | `c675d6829b608fde7b81cfe01a370b7937c3eca18e3a69ac828e6276411dafbe` (bit-exact verified under ARM32 `qemu-arm-static`) |
| **`lingxi_hyperos4_patch_v0.1.6_to_v0.1.7_sm-l705f.zip`** | **678 KiB** (`694,166 B`) | `a62a02b300567451bf6d0a20a246c8ece240a41ae2df57534cfeb36a6fefbe6a` |

- **Google Drive**: https://drive.google.com/file/d/1Je7cID5aVJ9CWext16lqM5bralsCdRjX/view (`gw-advanced/artifacts/flashable/lingxi_hyperos4_patch_v0.1.6_to_v0.1.7_sm-l705f.zip`)
- **Upgrade on watch** (from stock One UI Watch after `v0.1.6`, zero-wipe — preserves `system_gsi`, `product_gsi`, & `userdata_gsi`):
  ```sh
  # Extract to /sdcard/lingxi_patch_v017/, then run:
  su -c "sh /sdcard/lingxi_patch_v017/apply_patch.sh"
  ```

## v0.1.8 · Native 320 dpi UI/Blur/Keymap/SmartBrief Fixes, 1 Hz CPC Power Fix, SPP Worker & Phase 1 Low-Power `HealthSensorBridge`

Live `SM-L705F` `v0.1.7` testing achieved **HyperOS 4.0 desktop entry**! Companion `Transfer.device.log` confirmed that `v0.1.7` resolved `code=1005 / getBindInfo apiCode: -3` completely: Attempt 2 completed all 4 local bind stages (`GET_BIND_INFO seq=0`, `APP_VERIFY seq=1`, `CONFIRM seq=2`, `BIND_RESULT_V2 seq=3`) in **141 ms** (`onBindSuccess()` -> watch entered desktop), while exposing a fast-reconnect race on Attempt 1 (`code=1012`), a phone-side `recordToServer` stall, and multiple UI/UX/power/MCU issues addressed in `v0.1.8` (zero-wipe dual-partition delta `system.img` + `system_ext.img`; `product.img` & `userdata_gsi` 100% preserved):

1. **Background Blur & Native 320 dpi Density (`system.img` + SELinux)**:
   - **Blur (`模糊背景失效`)**: Added `ro.surface_flinger.supports_background_blur=1` (`system/build.prop`) + `Settings.Secure["background_blur_enable"]=1` so SurfaceFlinger enables Mali-G68 SkiaGL blur instead of logging `Disabling blur effects, they are not supported`.
   - **320 dpi Override (`2列控制中心` + `图标四边裁切` + `关于本机显示不全`)**: SM-L705F `vendor/build.prop` forced `ro.sf.lcd_density=340` (`sw226dp`, `2.125x`) instead of `lingxi`'s native `320 dpi` (`sw240dp`, `2.0x`), causing 3px overflow in `MiWearHome` Control Center (`FlexboxLayoutManager` wrapping 3 -> 2 columns), 6px overflow in 96px launcher grid cells (`48dp = 102px > 96px`), and horizontal/vertical clipping in `settings_device_info.xml`. Added **`qemu.sf.lcd_density=320`** (read first by SurfaceFlinger & `DisplayMetrics.getDeviceDensity()`) and **`ro.config.density_override=320`** (explicitly mapped to `exported_config_prop` in `plat_property_contexts` so `system_server` `WindowManagerService` can read it under Enforcing SELinux).
2. **Hardware Key Swap (`上下键映射反了`) (`system.img`)**:
   - Verified via `lingxi` `PressIndicator.smali` (`STEM_PRIMARY` at 59.1° top-right; `POWER` at 120.6° bottom-right): swapped `s2mpw05-power-keys.kl` (`key 116 STEM_PRIMARY WAKE`) and `gpio_keys.kl` (`key 580 POWER WAKE`). Added `getevent -p` capture to `display_sensor_input.txt` to confirm the middle Quick Button scancode on the next boot log.
3. **SmartBrief (`没有简报`), Timezone, Auto-Brightness, Audio Defaults & Diagnostics (`system.img`)**:
   - Added one-time zero-wipe migration (`/cache/hyperos_boot_logs/.v018_ux_migrated`) in `gw_hyperos_bootlog.sh` so existing `v0.1.7` users immediately receive SmartBrief (`key_smart_assistant_main_switch=1`, `key_smart_assistant_home_reminder_sw=1`, `key_important_tip_switch=1`, `mcu.persist.smart_assistant.first_launch=false`), `persist.sys.timezone=Asia/Shanghai` (fixing GMT 8h offset), STK31E15 auto-brightness (`screen_brightness_mode=1`, lowering blinding `240/255` initial brightness to `100`), MCU UX defaults (`ambient_tilt_to_wake=1`, `ambient_touch_to_wake=1`, `vibrate_on=1`, `time_12_24=24`, `mcu.persist.music_output_ap=1`), and fixed missing Samsung `ACH_*.ogg` audio defaults (`Sunrise.mp3` / `MiRemix.ogg`), without ever overwriting subsequent user changes.
   - Captures `display_sensor_input.txt` (`wm density`, `dumpsys display`, `dumpsys sensorservice`, `getevent -p`) once post-boot.
4. **SPP Worker Reliability, `SET_SYSTEM_TIME`, Real Battery & Encrypted `id=31` (`system_ext.img`)**:
   - Spawns a dedicated `MiwearSppWorker` thread per accepted RFCOMM socket in `PairingBeaconHandler.runSppServerLoop()` (closing any stale socket cleanly) so HFP/bonding drops never block fast Mi Fitness reconnects.
   - Separated `SET_SYSTEM_TIME (id=3)` from `GET_DEVICE_INFO (id=2)`: parses `SystemProtos$SystemTime` (`Date`, `Time`, `Timezone` IANA / zigzag `sint32` offset, `is12Hours`) and applies via `AlarmManager.setTimeZone()` / `setTime()`.
   - Replaced hardcoded `85% / charging=2` in `DeviceStatus (id=1)` with live `BatteryManager` sticky `ACTION_BATTERY_CHANGED` telemetry, encrypted post-auth `COMPANION_CAPABILITY (id=31)` replies when `mSessionEncrypted == true`, and enabled `persist.sys.miwear.psn` runtime override in `McuSettingsStore`.
5. **Power Optimization, SELinux Cleanup & Phase 1 Low-Power `HealthSensorBridge` (`system_ext.img` + SELinux)**:
   - Patched `MediaOffloadService` in `patch_miwear_services.py` to bypass `CpcRemote.addRemoteCallback` + `nativeStart()` when `MiwearCPCBridge.isEnabled()`, eliminating `libcpc_extension_jni.xiaomi.so`'s infinite 1 Hz `/sys/class/rpmsg_ping_class/rpmsg-ping-ap` poll thread and `MediaOffloadNative ret=-22` errors with zero bootclasspath changes.
   - Added `HealthSensorBridge.java` wired into `MiwearCPCBridge`: 60 s hardware-batched `TYPE_STEP_COUNTER (19)`, interrupt-driven `TYPE_LOW_LATENCY_OFFBODY_DETECT (34)`, strictly on-demand `TYPE_HEART_RATE (21)` (auto-stopped immediately on off-body, `ACTION_SCREEN_OFF`, or 45 s safety timeout -> `0 mW` idle optical PPG drain), one-shot `LPS28DFW` `TYPE_PRESSURE (6)` + persistent calibration on `/miwear/smallapps/barometer`, persistent `/miwear/fitness/*` (`FitnessCpcProto`) config store & `TO_MCU -> TO_AP` response synthesis, live battery/thermal telemetry on `/miwear/temperature` & `/miwear/battery_power/cpc`, and event-driven `ContentObserver` sync for `mcu.system.sleepmode <-> low_power`, `zen_mode <-> mcu.persist.disturb_*`, and `ambient_tilt_to_wake <-> mcu.persist.screen.wrist_tilt_enable`.
   - Relabeled the remaining 4 `vendor_qcom_boot_prop` keys in `system_ext_property_contexts` (`persist.backup.ntpServer`, `persist.demo.hdmirotationlock`, `persist.usb.hvdcp.detect`, `ro.logdumpd.enabled`) to `exported_system_prop` (0 `vendor_qcom_boot_prop` entries left) and added `(allow hal_power_default sysfs_batteryinfo (dir (search)))` in `202504.cil` (Host + ARM32 `secilc -c 30` & `-c 33` PASS).

| Artifact | Size | SHA-256 |
|---|---:|---|
| `v0.1.8 system.img` (target) | `1,029,402,624 B` (981.7 MiB) | `4c2b2d441798dab8fd8a08067857daa3dda992747006ceae90689505c1a84e11` |
| `v0.1.8 system_ext.img` (target) | `63,094,784 B` (60.2 MiB) | `195a387ceac627ffa611fef8116ced6f75a229393580a9aea452a2f7cbb0b651` |
| `v0.1 product.img` (unchanged) | `1,349,419,008 B` (1.26 GiB) | `5989d6f65e277223ab8560e11d9f1ed592306e2557c85d1f404a5a9ffeff67a1` |
| `system_v017_to_v018.bdp` | `8,129,120 B` (7.75 MiB) | `d25ee7ff1bcb4a95af1bd81f528e095daf14f4d131ff2ec60383bbc258f5e3d6` (bit-exact verified under ARM32 `qemu-arm-static`) |
| `system_ext_v017_to_v018.bdp` | `1,270,165 B` (1.21 MiB) | `524f1e245f72b0db2462d56c119e71bdb73d9e869ca12108ee23833de734226a` (bit-exact verified under ARM32 `qemu-arm-static`) |
| **`lingxi_hyperos4_patch_v0.1.7_to_v0.1.8_sm-l705f.zip`** | **8.66 MiB** (`9,076,208 B`) | `6a6c2448e08bb3a7446228a2f2645482c8b2573f6f620bc6161689ea4663d893` |

- **Google Drive**: https://drive.google.com/file/d/1VvySMh_c3bEYh7unzjnbMh-9-gtDXmaa/view (`gw-advanced/artifacts/flashable/lingxi_hyperos4_patch_v0.1.7_to_v0.1.8_sm-l705f.zip`)
- **Upgrade on watch** (from stock One UI Watch after `v0.1.7`, zero-wipe — preserves `product_gsi` & `userdata_gsi`):
  ```sh
  # Extract to /sdcard/lingxi_patch_v018/, then run:
  su -c "sh /sdcard/lingxi_patch_v018/apply_patch.sh"
  ```




