# Pixel Watch 5 (goteria, Wear OS 7.1 / Android 17) → SM-L705F DSU Pre-Adaptation (v0.1)

## 1. Donor & Target Summary

| Field | Value |
|---|---|
| **Donor** | Google Pixel Watch 5 (`goteria` / 45mm `wisteria`), Wear OS 7.1 / Android 17 (`SDK 37.2`), `CP4A.261205.006`, security patch `2026-12-05` |
| **Donor OTA SHA-256** | `58a6fa85ddfeed6631b30b4a91e731054c6460da69c609d4e8393c344db627bb` |
| **HIDL Transplant Donor** | Same-build Pixel Watch 3 (`solios`, `CP4A.261205.006`, SHA-256 `47cb8014d21446a3aa9bb2993e2b3e75cd8e19176a5049c0b423001e0cb8c38b`) |
| **ABI** | Pure 32-bit `armeabi-v7a` (100% match with SM-L705F userspace) |
| **Target** | Samsung Galaxy Watch Ultra (`SM-L705F`, `L705FXXS3BZF4`, Exynos W1000 `s5e5535`, Android 16 / `board_api_level=202504`, 480×480 circular AMOLED, Linux 6.1.134) |
| **Display Match** | **1:1 native 480×480** (`bootanimation-goteria-480.zip` — no upscaling needed) |

---

## 2. Key Android 17 / PW5 Adaptations (Lessons Applied)

1. **Same-Build HIDL Restoration (`hwservicemanager` + `android.hidl.allocator@1.0`)**
   - Because PW5 ships with `first_api_level=37`, Google omitted `hwservicemanager` and `android.hidl.allocator@1.0-service` from `system_ext` and set `hwservicemanager.always_sets_disabled=true` in `system/build.prop`.
   - PW5 still retains `start hwservicemanager` in `/system/etc/init/hw/init.rc`, `android.hidl.manager@1.2` in `/system_ext/etc/vintf/manifest.xml`, `hwservicemanager_exec`/`hal_allocator_default_exec` in `plat_sepolicy.cil` & `plat_file_contexts`, and all HIDL client libs (`libaudiohal@7.0.so`, `android.hardware.gnss@2.1.so`, `com.google.android.bt.apex` HIDL HCI).
   - Transplanted the 5 identical-build (`CP4A.261205.006`) files from PW3 `system_ext` (`bin/hwservicemanager`, `bin/hw/android.hidl.allocator@1.0-service`, both `.rc` files, and `etc/vintf/manifest/android.hidl.allocator@1.0-service.xml`) with exact UID/GID/mode/SELinux xattrs and removed `hwservicemanager.always_sets_disabled`.
2. **Android 17 (`202604`) → SM-L705F (`202504`) SELinux Compilation**
   - [`patch_pw5_selinux.py`](../../porting/pixel-watch-5/selinux/patch_pw5_selinux.py) appends **+620** missing `(typeattributeset X_202504 (X))` bindings from SM-L705F `plat_pub_versioned.cil` into `/system/etc/selinux/mapping/202504.cil`, updates `plat_sepolicy_and_mapping.sha256` (`d200db249f9269ed...`), and deduplicates `/data/nfc(/.*)?` from `system_ext_file_contexts`.
   - Verified offline by executing PW5's own ARM32 `/system/bin/secilc` (via `qemu-arm-static`) with `202504.compat.cil` and `plat_sepolicy_genfs_202504.cil` against real SM-L705F `vendor` + `odm` CILs:
     - `secilc -c 30`: **PASS** (`1,856,683 B`)
     - `secilc -c 33`: **PASS** (`1,863,195 B`)
     - 5-partition `file_contexts` + service/property contexts: **0 duplicates, 0 undefined types** across 4,379 CIL types.
3. **PW5-Specific VINTF, Init, OMAPI & Android 17 `mmd.zram` Fixes**
   - **OMAPI**: PW5 natively ships `/system/etc/vintf/manifest/omapi.xml` — did **not** inject a duplicate `gw_l705f_omapi.xml`.
   - **Pixel/QTI VINTF & Init Cleanup**: Removed 3 non-optional Pixel `system_ext/etc/vintf/compatibility_matrix_{google_battery,wac_management,watch_charger}.xml`, `product/etc/vintf/compatibility_matrix.xml`, and Qualcomm `loc_sys_service.rc`, `qspa_system.rc`, `imsvtdaemon.rc`, `init.sota.rc`, `bluetooth_gci.rc`, `init.qti.display.rc`.
   - **Android 17 `mmd.zram` Conflict**: Disabled `mmd.zram.enabled=false` and `mmd.zram.writeback.enabled=false` in `product/etc/build.prop` so Android 17's `mmd` (1.5 GiB zram + 1 GiB writeback file) does not conflict with SM-L705F's native 1 GiB LZ4 `swapon_all` or consume 25% of the 4 GiB DSU `userdata_gsi`.
4. **Temporary Speaker Disable (Crash-Free & Reversible)**
   - In [`audio_policy_configuration_a2dp_offload_disabled.xml`](../../porting/pixel-watch-5/overlay_files/audio_policy_configuration_a2dp_offload_disabled.xml), kept `Speaker` port so `audioserver` / `audio.primary.s5e5535.so` initializes cleanly, detached `compressed_offload` and `haptic` bypass routes from `Speaker`, and mapped all **14/14** `DEVICE_CATEGORY_SPEAKER` volume curves to `SILENT_VOLUME_CURVE` (`-96 dB` digital mute) while keeping Bluetooth A2DP / SCO / Headset untouched.
   - Set default stream volumes to `0` and tagged `ro.gw_port.speaker_disabled=1` in `system/build.prop`.
   - **To re-enable speaker later**: restore normal speaker volume curves in `audio_policy_configuration_a2dp_offload_disabled.xml` and remove `ro.config.*_vol_default` / `ro.gw_port.speaker_disabled` in `preadapt_config.json`, then rebuild `system.img`.
5. **Linux 6.1.134 EROFS Inline Symlink Protection + AVB Signing**
   - Built with `erofs-utils 1.8.9` patched to emit `EROFS_INODE_FLAT_PLAIN` for `S_ISLNK`, eliminating the 2 cross-block inline symlinks (`/system/bin/ulimit`, `/odm/etc`) that trigger `-EFSCORRUPTED` on Linux ≤ 6.1.
   - Appended & cryptographically verified AVB `SHA256_RSA4096` hashtree footers (`AVBf`) on all 3 partitions, verified by dual `fsck.erofs` (`1.8.9` + `1.7.1`) and 6-point post-build `dump.erofs` audit.

---

## 3. Build Outputs (`pw5-dsu-v0.1`)

| Partition | Size (Bytes) | Human | SHA-256 |
|---|---:|---:|---|
| `system.img` | `1,556,238,336` | 1.45 GiB | `9da7408a61e8afc40b3db9203d48ad4628d69a59bcdfe14e20945b0f42f30b4c` |
| `system_ext.img` | `155,271,168` | 148.1 MiB | `d12c46a387d503d59f08b7bdd110d2ebfe93480d54d1f0c30ec66f6a0256715b` |
| `product.img` | `1,160,839,168` | 1.08 GiB | `675da0f184207bd0762bade28403e8c6be8d1e83e24f78ff9f012b937fb31077` |

---

## 4. Flashing & Rollback (One-Shot Safe DSU)

1. Extract `pw5_wearos71_dsu_v0.1_sm-l705f.7z` on watch `/sdcard/pw5_dsu_v0.1/` (needs ~7 GiB free on `/data`).
2. Run as root (via MT Manager or ADB shell):
   ```sh
   su -c "sh /sdcard/pw5_dsu_v0.1/install.sh"
   ```
3. Charge watch to **≥ 50%** on wireless charger, then reboot (`reboot`).
4. **Instant Rollback**: Installed with `--single-boot`. If anything fails or you want stock One UI Watch back, simply force-reboot (hold both buttons until Samsung logo) — watch returns to stock system automatically. To reclaim space: `su -c "sh /sdcard/pw5_dsu_v0.1/wipe_dsu.sh"`.

---

## 5. v0.1.1 Zero-Wipe Incremental Update (`/cache/pw5_boot_logs/` Auto-Collector)

- **Why**: First physical boot on SM-L705F confirmed display + `bootanimation-goteria-480.zip` work cleanly, then stalled on boot animation and rebooted back to stock.
- **Changes (`system.img` only; `userdata_gsi` / `system_ext_gsi` / `product_gsi` preserved 100%)**:
  - Added `/system/bin/gw_pw5_bootlog.sh` launched at `on post-fs` (immediately after `/cache` mounts) in isolated permissive SELinux domain `u:r:gw_pw5_bootlog:s0` (keeping the rest of Android 17 SELinux Enforcing; ARM32 `secilc -c 30` & `-c 33` verified).
  - Continuously flushes `logcat -b all`, `logcat -b crash`, `dmesg`, `timeline.txt`, `snapshot_latest.txt` (`ps`, `getprop`, `service list`, `lshal`), `/data/tombstones`, and `/sys/fs/pstore` to `/cache/pw5_boot_logs/latest/` with `sync`.
  - Updated `system.img`: `1,556,242,432 B`, SHA-256 `e44c3714af0dfdef8cb8b7eba3c45eec455a4dda40a877b0936da8746fe279f8`.
- **MB-Level Zero-Wipe Delta Patch (`BDP1` `blkdelta`, ~13.98 MiB patch instead of 1.1 GiB!)**:
  1. Unzip `pw5_wearos71_patch_v0.1_to_v0.1.1_sm-l705f.zip` on watch `/sdcard/pw5_patch_v011/`.
  2. Run `su -c "sh /sdcard/pw5_patch_v011/apply_patch.sh"` (auto-discovers `/sdcard/pw5_dsu_v0.1/system.img` OR installed `/data/gsi/dsu/system_gsi.0000`, patches bit-exact to v0.1.1, updates `system_gsi` only with `--single-boot`, preserves `userdata_gsi` / `system_ext_gsi` / `product_gsi`).
  3. Reboot (battery ≥ 50%); after rebooting back to stock, run `su -c "sh /sdcard/grab_pw5_boot_logs.sh"` to export `/sdcard/Download/pw5_boot_logs.tar.gz`.

---

## 6. v0.1.2 Zero-Wipe MB-Level Fix (Android 17 `SELinuxMMAC` Bootloop Resolved)

- **Root Cause Confirmed from Live `/cache/pw5_boot_logs/`**:
  - Every hardware HAL (`TEEGRIS`/`tzdaemon`, `SurfaceFlinger`, `exynosdisplayoffload2`, `hwservicemanager`, `audio@7.0`, `bluetooth@1.0`, `gnss@2.1`, `sensors`, `wifi`, `healthservices`) came up `running` cleanly.
  - `system_server` died in a 5-second loop in `PackageManagerService.<init>` with:
    `SELinuxMMAC: <package> tag found but flag ignore_mac_permissions_package is enabled. This tag will be ignored.` -> `IllegalStateException: Only seinfo tag XOR package tags are allowed within a signer stanza` while parsing SM-L705F `/vendor/etc/selinux/vendor_mac_permissions.xml` (1 legacy AT&T `com.att.iqi` `<package>`-only signer out of 150 signers).
- **Fix (`v0.1.2`)**:
  - [`patch_pw5_selinux.py`](../../porting/pixel-watch-5/selinux/patch_pw5_selinux.py) strips the 1 obsolete `<package>`-only signer (`com.att.iqi`), preserving all 149 valid signers into `/system/etc/selinux/vendor_mac_permissions_l705f.xml` (`u:object_r:mac_perms_file:s0`), and grants `init` `file mounton` on `vendor_configs_file`/`mac_perms_file`/`vendor_file` plus `hwservicemanager` binder transfer to `gw_pw5_bootlog`.
  - [`gw_l705f_port.rc`](../../porting/pixel-watch-5/overlay_files/gw_l705f_port.rc) runs `mount none /system/etc/selinux/vendor_mac_permissions_l705f.xml /vendor/etc/selinux/vendor_mac_permissions.xml bind` synchronously in `on post-fs` (before `zygote`/`system_server`).
  - Removed unrouted `compressed_offload` `<mixPort>` from audio policy XML to silence `AudioPolicyEngine` skipped-element warning (speaker remains muted).
  - Updated `system.img`: `1,556,406,272 B`, SHA-256 `d17fb807394cd7371ca8caf4f64a38f5d07daa97e960ada29b0f1be5e5f89adc`.
- **MB-Level Zero-Wipe Delta Patch (`v0.1.1 -> v0.1.2`)**:
  1. Unzip `pw5_wearos71_patch_v0.1.1_to_v0.1.2_sm-l705f.zip` to `/sdcard/pw5_patch_v012/`.
  2. Run `su -c "sh /sdcard/pw5_patch_v012/apply_patch.sh"`, then reboot (battery ≥ 50%).

---

## 7. v0.1.3 Zero-Wipe MB-Level Fix (Pairing Identity + Android 17 NFC Crashloop + `pair_logcat`)

- **Root Causes Confirmed from Live `v0.1.2` `/cache/pw5_boot_logs/` (4-Way Audit)**:
  1. **Watch BT Class of Device Hijacked to Smartphone (`90,2,12`)**: SM-L705F `/vendor/build.prop` sets `bluetooth.device.class_of_device=90,2,12`, overriding PW5 `system/build.prop` (`10,7,4` = Wearable Wristwatch; confirmed in `BTA_dm_on_hw_on: Read default class of device [0x5a, 0x2, 0xc]`).
  2. **FastPair Model ID (`66F8A5`) Missing (`0xFE2C` omitted)**: `SetupWizardOverlayFastPairGoteriaBtWifi.apk` is gated on `ro.boot.product.hardware.sku=swp5100` (unset on SM-L705F), and `user` builds ignore `debug_google_fast_pair_service_model_id`. `FastPairConfiguration.fetchModelId()` checks `ro.oem.fastpair_id` first ahead of RRO overlays.
  3. **Missing PW5 `/vendor/build.prop` Companion & BT DID Props**: Under DSU, stock SM-L705F `/vendor/build.prop` omits `ro.oem.companion_package`, `ro.oem.companion_digest`, `ro.oem.supports_emergency_calls`, and `bluetooth.device_id.product_id=0x3105`. Also cleaned dangling `com.google.android.wearable.pixel.pdms` from `ro.oem.home_package_names`.
  4. **`com.google.android.nfc` 1-Second `SIGABRT` Crashloop + 407× Enforcing AVC**: Android 17 `libnfc_nci_jni.so` loads `/product/etc/libnfc-nci.conf`, merges SM-L705F AIDL `INfc::getConfig()` (17 vendor-owned keys), and hits `CHECK(!key_exists)` on 3 colliding keys (`DEFAULT_ROUTE`, `DEFAULT_ISODEP_ROUTE`, `DEFAULT_OFFHOST_ROUTE`). `stat("/data/vendor/nfc/libnfc-nci-update.conf")` also triggered Enforcing AVCs.
  5. **Non-Blocking / External Factors Identified**: Samsung TEEGRIS `CANNOT_ATTEST_IDS` (`ret -66`) is gracefully bypassed by `KeyAttestationHandler` (non-fatal); `com.google.android.gsf` `EACCES` is intentional Android 17 `sharedUserMaxSdkVersion=36` UID separation. However, `sysproxy` requires an active VPN/proxy on the phone **before** pairing starts (otherwise GMS Checkin fails twice and enters 2-hour backoff), and tapping the Language button mid-pairing crashes `WizardManagerActivity` (`Intent does not contain WizardStack`).
- **Fixes (`v0.1.3`)**:
  - [`preadapt_config.json`](../../porting/pixel-watch-5/preadapt_config.json) & [`gw_l705f_port.rc`](../../porting/pixel-watch-5/overlay_files/gw_l705f_port.rc): force `bluetooth.device.class_of_device=10,7,4` and `bluetooth.device_id.product_id=0x3105` in `on post-fs`/`post-fs-data`/`boot` + `system/build.prop` (+ `product/etc/build.prop`); set `ro.oem.fastpair_id=66F8A5`, `ro.oem.companion_package=com.google.android.apps.wear.companion`, `ro.oem.companion_digest=78f631ae7d905e163085a790049b875db65cab52`, `ro.oem.supports_emergency_calls=true`, and clean `ro.oem.home_package_names=com.google.android.wearable.sysui;com.google.android.apps.safetyhub` (speaker remains muted).
  - [`libnfc-nci.conf`](../../porting/pixel-watch-5/overlay_files/libnfc-nci.conf) + [`gw_l705f_port.rc`](../../porting/pixel-watch-5/overlay_files/gw_l705f_port.rc) + [`patch_pw5_selinux.py`](../../porting/pixel-watch-5/selinux/patch_pw5_selinux.py): removed the 3 colliding vendor AIDL keys, staged at `/system/etc/libnfc-nci_l705f.conf` (`u:object_r:system_file:s0`), bind-mounted over `/product/etc/libnfc-nci.conf` in `on post-fs`, and added 3 neverallow-verified CIL rules (`init system_file mounton`, `nfc vendor_nfc_vendor_data_file dir search`, `system_app wear_global_status_bar_prop`).
  - [`gw_pw5_bootlog.sh`](../../porting/pixel-watch-5/overlay_files/gw_pw5_bootlog.sh): added dedicated non-truncated `pair_logcat.txt` (`-r 4096 -n 2`), post-boot OOBE `settings get` + `dumpsys bluetooth_manager`/`companiondevice`/`nfc` in `snapshot_latest.txt`, and `nfc_pid`/prop checks in `timeline.txt`.
  - Updated `system.img`: `1,556,414,464 B`, SHA-256 `553ce394361287bf916689d850872b9d116b5ba5d904fb4e69160839f0260350` (ARM32 `secilc -c 30` = `1,857,720 B` & `-c 33` = `1,864,232 B` PASS, 0 Linux 6.1 symlink violations, AVB + dual `fsck.erofs` PASS).
- **MB-Level Zero-Wipe Delta Patch (`v0.1.2 -> v0.1.3`, `12.71 MiB`)**:
  - Archive: `pw5_wearos71_patch_v0.1.2_to_v0.1.3_sm-l705f.zip` (`13,327,922 B`, SHA-256 `1f4bc3ec96885a14f432381bba620022b7649e3fe771ae72249dbbe58ce64a16`, `qemu-arm-static` bit-exact roundtrip PASS)
  - Google Drive: https://drive.google.com/file/d/1YLipY62fd6d35w5BUJdIRGpBKN3HSjs-/view?usp=drivesdk
  - Steps:
    1. Unzip `pw5_wearos71_patch_v0.1.2_to_v0.1.3_sm-l705f.zip` to `/sdcard/pw5_patch_v013/`.
    2. Run `su -c "sh /sdcard/pw5_patch_v013/apply_patch.sh"`, then reboot (battery ≥ 50%).
    3. **Before pairing**: enable phone VPN/proxy first, unpair any stale Pixel Watch BT entry on phone, and do not tap the watch's Language button mid-pairing.

---

## 8. v0.1.4 Zero-Wipe MB-Level Fix (Full Pairing Diagnostics + HCI `btsnoop` + Lockfile Fix + `swp5100` SKU)

- **Findings from Live `v0.1.3` Logs (`pw5_boot_logs.zip (2)`)**:
  - Confirmed all `v0.1.3` fixes active: `com.google.android.nfc` (PID 1713) stayed up with **0 crashes** (`logcat_crash.txt` = 0 B), `BTA_dm_on_hw_on: [0xa, 0x7, 0x4]` (Watch CoD), `0x3105`, `ro.oem.fastpair_id=66F8A5`, PW5 companion package/digest props, and 0 BT/NFC/SetupWizard AVCs.
  - Caught 3 logging bugs explaining why the subsequent wiped boot was not captured:
    1. Persistent `/cache/pw5_boot_logs/.collector.pid` survived across reboots; if an early daemon reused the previous boot's PID (`413`), `gw_pw5_bootlog.sh` silently exited without rotating or recording the new boot.
    2. `logcat -e <regex>` only matches log message bodies (not tags) and stdio-buffered `-f`, leaving `pair_logcat.txt` at 0 bytes.
    3. Enforcing `system_server` / `nfc` / `bluetooth` lacked `fd { use }` + `fifo_file` permissions on `gw_pw5_bootlog`, causing `dumpsys` / `settings` to fail with `FAILED_TRANSACTION`.
- **Fixes (`v0.1.4`)**:
  - [`gw_pw5_bootlog.sh`](../../porting/pixel-watch-5/overlay_files/gw_pw5_bootlog.sh): moved lockfile to boot-volatile `/dev/.gw_pw5_bootlog.pid` with `/proc/$OLD_PID/cmdline` check; replaced `logcat -e` with full tag+message `pair_logcat.txt` extraction from 30 MiB rolling `logcat_all.txt*`; copies `/data/misc/bluetooth/logs/btsnoop_hci.log*` into `btsnoop/`; writes post-boot `dumpsys_pairing.txt` (`settings`, `activity top`, `bluetooth_manager`, `companiondevice`, `connectivity`, `nfc`).
  - [`patch_pw5_selinux.py`](../../porting/pixel-watch-5/selinux/patch_pw5_selinux.py): added neverallow-verified `fd`/`fifo_file`/`binder` IPC rules for `system_server`/`bluetooth`/`nfc` <-> `gw_pw5_bootlog`.
  - [`gw_l705f_port.rc`](../../porting/pixel-watch-5/overlay_files/gw_l705f_port.rc) & [`preadapt_config.json`](../../porting/pixel-watch-5/preadapt_config.json): enabled `persist.bluetooth.btsnooplogmode=full`, `persist.bluetooth.btsnoopdefaultmode=full`, `persist.logd.size=4M`, `VERBOSE` log tags for SetupWizard/FastPair/WearBluetooth/WearableService/Checkin, and `ro.boot.product.hardware.sku=swp5100` (natively activating `SetupWizardOverlayFastPairGoteriaBtWifi.apk`).
  - Updated `system.img`: `1,556,414,464 B`, SHA-256 `1a1fbdbc0fa9963ee5bb72a29be08faa480b71da5cee04994af71567b2d64da4` (ARM32 `secilc -c 30` = `1,857,852 B` & `-c 33` = `1,864,364 B` PASS, 0 Linux 6.1 symlink violations, AVB + dual `fsck.erofs` PASS).
- **MB-Level Zero-Wipe Delta Patch (`v0.1.3 -> v0.1.4`, `12.44 MiB`)**:
  - Archive: `pw5_wearos71_patch_v0.1.3_to_v0.1.4_sm-l705f.zip` (`13,039,667 B`, SHA-256 `bcb7f14a063554fbbee160755398f9adbd51fbcb80ef805aa5ace65ba19bff8a`, `qemu-arm-static` bit-exact roundtrip PASS)
  - Google Drive: https://drive.google.com/file/d/1fxVBsYDAHMXDF8z91wfyh2Eow0WauZwv/view?usp=drivesdk
  - Steps:
    1. Unzip `pw5_wearos71_patch_v0.1.3_to_v0.1.4_sm-l705f.zip` to `/sdcard/pw5_patch_v014/`.
    2. Run `su -c "sh /sdcard/pw5_patch_v014/apply_patch.sh"`.
    3. If `userdata_gsi` still contains an old pairing, run `install.sh` in the updated full bundle dir to wipe `userdata_gsi` cleanly, then reboot (battery ≥ 50%) and test pairing with phone VPN enabled.

---

## 9. v0.1.5 Zero-Wipe MB-Level Fix (`khungtaskd` 4-Minute Panic Fix + Isolated BT MAC + S616 BT Alignment)

- **Root Causes Proven from S24 Phone Diagnostics + SM-L705F `/proc/reset_summary`**:
  1. **`WearableBt` (`5e8945b0-...`) Block Explained & Solved**: Phone-side `dumpsys WearableService` proved `com.samsung.wearable.watch7plugin` owned `ConnectionConfiguration[Name=24:24:B7:33:E5:5B]`, rejecting Pixel Watch App `putConnection()`/`setConnectionEnabled()` with `Package mismatch`. After removing `watch7plugin`, `WearableBt` connected (`1.73 MB` synced over 37s), `wlan0` associated to 5GHz (`5200MHz`), Android 17 `clsact` qdisc attached cleanly (`qdisc created (iface:wlan0 qdisc:clsact)`), and DHCP succeeded (`192.168.1.252`), advancing OOBE all the way to "Add Google Account".
  2. **Deterministic 4-Minute `khungtaskd` Kernel Panic on `tzdev.ko`**: Stock-side `/proc/reset_summary` captured `[242.677112] Kernel panic - not syncing: hung_task: blocked tasks` triggered by `khungtaskd` (pid 47) on Samsung TEEGRIS `tzdev.ko`'s two permanently idle `TASK_UNINTERRUPTIBLE` (`D`) kthreads (`ree_time:169`, `tzdev_iw_events:171`). PW5 `system/build.prop` enabled `ro.khungtask.enable=true` + `ro.khungtask.timeout=120` (`/system/etc/init/llkd.rc` -> `hung_task_panic=1`, `hung_task_timeout_secs=120`), whereas stock SM-L705F leaves `ro.khungtask.enable` disabled.
  3. **S24 `RE_COD: 0x7A020C` & S616 BR/EDR ACL Stability**: Watch HCI `0x0c24` correctly sent Watch CoD `0x0A0704 -> 0x3A0704`; S24 only retained a stale `0x7A020C` cache for `24:24:B7:33:E5:5B` from `v0.1.1`/`v0.1.2`. Meanwhile, PW5 `system/build.prop` and SM-L705F `/vendor/build.prop` diverged from SM-L705F stock `product/etc/build.prop` on BQR (`30`/`1000` vs `0`/`0`), HFP (`0x0108` vs `0x0107`), sniff/SCO flags, Pixel `degraded_performance_mode`, and `opp`/`asha` profiles.
- **Fixes (`v0.1.5`)**:
  - [`preadapt_config.json`](../../porting/pixel-watch-5/preadapt_config.json) & [`gw_l705f_port.rc`](../../porting/pixel-watch-5/overlay_files/gw_l705f_port.rc):
    - Removed `ro.khungtask.enable`/`ro.khungtask.timeout`, set `ro.khungtask.enable=false`, and wrote `hung_task_panic=0`, `hung_task_timeout_secs=0`, `khungtask.enable=false` across `post-fs`/`post-fs-data`/`boot`/`sys.boot_completed=1`.
    - Set `ro.bt.bdaddr_path=/dev/null` in `system/build.prop` (locks before vendor `.rc` runs; SM-L705F `BluetoothAddress::get_local_address()` cleanly falls through to auto-generate & persist an isolated `22:XX:XX:XX:XX:XX` BT MAC inside DSU's `userdata_gsi` with **zero `/vendor`, `/mnt/vendor/efs`, or SELinux changes**).
    - Aligned S616 BT props to SM-L705F stock (`persist.bluetooth.bqr.event_mask=0`, `min_interval_ms=0`, `bluetooth.hfp.version.config=0x0107`, `exit_sniff_while_ring=false`, `reject_sco_if_hfpc_connected=false`, `hf_services_mask=0x00000060`, `degraded_performance_mode=false`, `concurrent_peer_auth=true`, `opp.enabled=false`, `asha.central.enabled=false`) in both `system/build.prop` (+ `product/etc/build.prop`) and `gw_l705f_port.rc` `setprop`.
    - Dropped `log.tag.WearableService=VERBOSE` log flood (speaker remains muted).
  - [`gw_pw5_bootlog.sh`](../../porting/pixel-watch-5/overlay_files/gw_pw5_bootlog.sh) & [`grab_boot_logs.sh`](../../porting/pixel-watch-5/grab_boot_logs.sh): copy `btsnoop_hci.log` before bounded 25k-line `pair_logcat.txt` extraction, log `hung_panic`/`hung_sec`/`bt_mac` on every timeline tick, and automatically collect post-reboot `/proc/reset_summary`, `/proc/reset_reason`, `/sys/fs/pstore/*`, and `/proc/last_kmsg` when exporting logs from stock One UI Watch.
  - Updated `system.img`: `1,556,418,560 B`, SHA-256 `da058f5af6fea2df643594fd4f73f7cdab6d10fee84a797116404d9f41c22b6b` (ARM32 `secilc -c 30` = `1,857,852 B` & `-c 33` = `1,864,364 B` PASS, 0 Linux 6.1 symlink violations, AVB + dual `fsck.erofs` PASS).
- **MB-Level Zero-Wipe Delta Patch (`v0.1.4 -> v0.1.5`, `12.46 MiB`)**:
  - Archive: `pw5_wearos71_patch_v0.1.4_to_v0.1.5_sm-l705f.zip` (`13,066,845 B`, SHA-256 `f2dc0e3b791cb3345938ec20f4a7fad4b49ddc9c8c7f0a9481bd6ec12b10f90e`, `qemu-arm-static` bit-exact roundtrip + idempotent re-run PASS)
  - Google Drive: https://drive.google.com/file/d/17oItoyF1rw22XqIEaoOxitDMF2RbZhKl/view?usp=drivesdk
  - Steps:
    1. Unzip `pw5_wearos71_patch_v0.1.4_to_v0.1.5_sm-l705f.zip` to `/sdcard/pw5_patch_v015/`.
    2. Run `su -c "sh /sdcard/pw5_patch_v015/apply_patch.sh"`.
    3. Because `v0.1.5` assigns a new isolated BT MAC (`22:XX:XX:XX:XX:XX`) and the prior OOBE was interrupted mid-way, run `install.sh` inside the updated full bundle dir to recreate a clean `userdata_gsi`, forget the old `Pixel Watch 5 5T7X` entry on the phone, and pair cleanly in Pixel Watch App (with phone VPN enabled and watch battery ≥ 50%).

---

## 10. v0.1.6 Zero-Wipe MB-Level Dual-Partition Upgrade (Gemini DCI + Fitbit Restore + Native 360° Bezel + Auto-Brightness + Smoothness/Battery + Always-On Wi-Fi)

- **Root Causes Proven from Live `v0.1.5` Watch + S24 Dual-Device Diagnostics**:
  1. **Gemini "未能下载设备信息"**: Phone Google App (`OobeActivity`) computes `SHA-256(Build.DEVICE + "/" + Build.MANUFACTURER)` and fetches `https://www.gstatic.com/bisto/device_customization/<hash>/info.pb`. `goteria/Google` returns HTTP `404` HTML (`Invalid DCI proto`), whereas stock PW5 `wisteria_btwifi/Google` returns HTTP `200 OK` (`336,225 B` valid Pixel Watch 5 DCI protobuf).
  2. **Google Health / Fitbit Binding Failure**: Phone `com.fitbit.FitbitMobile` requires watch-side `FitbitClockwork` (`com.fitbit.FitbitMobile`) to advertise Wearable capabilities `auth:1.1`/`auth:1.2` (`CronusException$NoAuthCapability`); `v0.1` had stripped `FitbitClockwork` from `product.img`.
  3. **Two-Layer Wi-Fi Drop on Leaving Wi-Fi Settings**: (a) `WearWifiMediator` disables the Wi-Fi radio 53s after leaving Wi-Fi settings when `COMPANION_PROXY` is connected; (b) Android `ConnectivityService` sends `CMD_UNWANTED_NETWORK -> CMD_DISCONNECT` (~30–80s later) to unvalidated mainland Wi-Fi once `wearable.settings` releases its non-`INTERNET` `NetworkRequest`. Switching captive portal to MIUI keeps Wi-Fi up but marks Wi-Fi `IS_VALIDATED`, hijacking `Active default network` away from `COMPANION_PROXY` and breaking Google/Gemini/Fitbit. Solution: combine `cw_disable_wifimediator=1` + `captive_portal_mode=1` + default Google captive portal with a zero-polling `gw_wifi_keepalive` daemon holding a single non-`INTERNET` `TRANSPORT_WIFI` `NetworkRequest` (live-proven: `wlan0` stays connected indefinitely for LAN/ADB while `COMPANION_PROXY` stays `Active default network` returning `HTTP/1.1 204` from `https://www.google.com/generate_204`).
  4. **Virtual Bezel Disabled**: SM-L705F `zinitix_ts_ztm730.ko` boots with `bezel:0` and requires `bezel_enable,1` written to `/sys/class/sec/tsp/cmd`; stock SM-L705F `detent_bezel.idc` uses `device.res = 4.774` (30 detents/rev).
  5. **Stutter & Fast Battery Drain**:
     - `gw_pw5_bootlog.sh` looped every 12s forever (`dmesg`, 2× `logcat -d`, 6× `dumpsys`, `btsnoop` copy, `sync`), keeping the watch awake 54% of screen-off time;
     - Missing `/product/etc/displayconfig/display_id_4633128672291735937.xml` disabled `AutomaticBrightnessController` (`controller_null`), locking OLED brightness at 80% 100% of screen-on time despite hardware `STK31E15 Light`;
     - Zero SurfaceFlinger VSYNC phase offsets (`0`/`0`) + `debug.sf.latch_unsignaled=0` caused 22.8% SysUI jank (18ms frame wall);
     - `scsc_wlan` LLS firmware polling and unreachable `time.android.com` NTP retries added extra background wakelocks.
- **Fixes (`v0.1.6`, ZERO-WIPE `system.img` + `product.img`; `userdata_gsi` & `system_ext_gsi` preserved 100%; speaker remains muted)**:
  - [`build_s5e5535.prop`](../../porting/pixel-watch-5/overlay_files/build_s5e5535.prop) & [`preadapt_config.json`](../../porting/pixel-watch-5/preadapt_config.json): set `ro.product.product.device=wisteria_btwifi` & `ro.product.product.name=wisteria_btwifi`; restore `priv-app/FitbitClockwork`, `etc/permissions/privapp-permissions_fitbit_app.xml`, and `etc/permissions/fitbit_app_feature.xml` in `product.img` (keeping `FitbitRetailClockwork2026`, `FitbitEcgClockwork`, and `PDMS` stripped).
  - [`display_id_4633128672291735937.xml`](../../porting/pixel-watch-5/overlay_files/display_id_4633128672291735937.xml): Android 17 `DisplayDeviceConfig` installed at `/product/etc/displayconfig/display_id_4633128672291735937.xml` and `/product/etc/displayconfig/display_port_129.xml`, unlocking `STK31E15 Light` auto-brightness.
  - [`detent_bezel.idc`](../../porting/pixel-watch-5/overlay_files/detent_bezel.idc) & [`gw_pw5_bootlog.sh`](../../porting/pixel-watch-5/overlay_files/gw_pw5_bootlog.sh): native Samsung 360° bezel (`bezel_enable,1` + `device.res=4.774`), `scsc_wlan` `lls_disabled=1`/`llslogs_disabled=1`, default `cw_disable_wifimediator=1`, `captive_portal_mode=1`, & `ntp_server=ntp.aliyun.com` when unset, and clean auto-exit + logcat stop once booted & provisioned (re-enable continuous debug logging via `touch /cache/pw5_boot_logs/.enable_continuous`).
  - [`GwWifiKeepalive.java`](../../porting/pixel-watch-5/tools/gw_wifi_keepalive/GwWifiKeepalive.java), [`build_jar.sh`](../../porting/pixel-watch-5/tools/gw_wifi_keepalive/build_jar.sh), & [`gw_wifi_keepalive.sh`](../../porting/pixel-watch-5/overlay_files/gw_wifi_keepalive.sh): source-built `/system/framework/gw_wifi_keepalive.jar` started on `sys.boot_completed=1` (`service gw_wifi_keepalive`, `user system`, `u:r:gw_pw5_bootlog:s0`, opt-out `setprop persist.gw_port.wifi_keepalive 0`), holding a single zero-polling non-`INTERNET` `TRANSPORT_WIFI` `NetworkRequest` via direct `IConnectivityManager.requestNetwork` so unvalidated mainland Wi-Fi stays up for LAN/ADB while Bluetooth `COMPANION_PROXY` remains `Active default network`.
  - [`gw_l705f_port.rc`](../../porting/pixel-watch-5/overlay_files/gw_l705f_port.rc) & [`preadapt_config.json`](../../porting/pixel-watch-5/preadapt_config.json): disable `btsnoop=full` and the 10 `VERBOSE` log tags; set 60Hz VSYNC phase offsets (`app=2ms`, `sf=6ms`) + `debug.sf.latch_unsignaled=1`; re-arm TCP `:5555` ADB on `sys.usb.config=none`.
  - [`apply_patch_v016.sh`](../../porting/pixel-watch-5/apply_patch_v016.sh) & [`build_dsu_bundle.sh`](../../porting/pixel-watch-5/build_dsu_bundle.sh): dual-partition MB-level `BDP1` ZERO-WIPE updater (`system_v015_to_v016.bdp` + `product_v01_to_v016.bdp`) and `PW5_BUILD_PARTS="system product"` build mode.
- **Cloud Build Outputs (`pw5-dsu-v0.1.6-fitbit-gemini-bezel-perf`)**:
  - Updated `system.img`: `1,556,426,752 B` (raw `1,544,249,344 B`), SHA-256 `e37f4785f7fb1b5f5156715a2f97b2626ba849ddb051497d8f1647d60198c3ef` (`gw_wifi_keepalive.jar` `4,397 B` SHA-256 `e2582889229341927cafecfac598467ca19b91ffef7764503e3d5551034e4423`; ARM32 `secilc -c 30` = `1,857,852 B` & `-c 33` = `1,864,364 B` PASS, 0 Linux 6.1 symlink violations, AVB + dual `fsck.erofs` PASS).
  - Updated `product.img`: `1,185,599,488 B` (raw `1,176,322,048 B`), SHA-256 `9f70714b978aeff03c4e8d801ee515ba3179fbeaf357836e00471af969e2bfd4` (0 Linux 6.1 symlink violations, AVB + dual `fsck.erofs` PASS).
- **MB-Level Zero-Wipe Dual-Partition Delta Patch (`v0.1.5 -> v0.1.6`, `39.97 MiB`)**:
  - Archive: `pw5_wearos71_patch_v0.1.5_to_v0.1.6_sm-l705f.zip` (`41,907,114 B`, SHA-256 `51bb6b4606c1e6fd866a0eb2ce7059de0794f6113a2c6b4d8222852e3a141651`)
    - `system_v015_to_v016.bdp`: `14,757,829 B` (`14.07 MiB`, SHA-256 `1dbc25dd75b7fed73001011a4bdfec3c4c44c7e8c5c31dbbf4f1325f79d75ec4`, `qemu-arm-static` roundtrip + idempotent re-run PASS)
    - `product_v01_to_v016.bdp`: `35,206,057 B` (`33.58 MiB`, SHA-256 `f79a7c06b96a54ec3d1abd25ab08861f3f073ef613f971acf9d749f50a4dd758`, `qemu-arm-static` roundtrip + idempotent re-run PASS)
  - Google Drive: https://drive.google.com/file/d/1xUYuDsScYevt02l_bsnLf0ErtetnF1yy/view?usp=drivesdk
  - Steps (ZERO-WIPE — preserves paired `userdata_gsi` & Google account):
    1. Unzip `pw5_wearos71_patch_v0.1.5_to_v0.1.6_sm-l705f.zip` to `/sdcard/pw5_patch_v016/` on stock Samsung One UI Watch.
    2. Run `su -c "sh /sdcard/pw5_patch_v016/apply_patch.sh"`.
    3. Charge to ≥ 50% and reboot directly into PW5 DSU `v0.1.6` (no wipe needed).
