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
