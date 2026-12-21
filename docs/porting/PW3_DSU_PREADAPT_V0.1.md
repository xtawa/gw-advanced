# Pixel Watch 3 (`solios`, Android 16) -> Galaxy Watch Ultra (`SM-L705F`) EROFS DSU Pre-Adaptation v0.1

> **Status**: `OFFLINE_PRE_ADAPTED_UNVERIFIED_ON_HARDWARE`
> **Donor**: Google Pixel Watch 3 (45mm Wi-Fi/BT, `solios`, `CP1A.260305.014.W2`, Android 16 / SDK 36 / `armeabi-v7a`, SHA-256 `1556356b5481a79629c168785c4a60f0bd51b759f9f68b8e47c24cdc1a013269`)
> **Target**: Samsung Galaxy Watch Ultra (`SM-L705U` running `SM-L705F` `L705FXXS3BZF4`, Exynos W1000 `s5e5535`, Linux `6.1.134-android14-11`, Board API `202504`, unlocked BL + BakaSU)
> **Build Config**: [`porting/pixel-watch-3/preadapt_config.json`](../../porting/pixel-watch-3/preadapt_config.json)
> **Builder**: [`porting/pixel-watch-3/build_dsu_bundle.sh`](../../porting/pixel-watch-3/build_dsu_bundle.sh) + [`porting/common/ext4_to_erofs_preadapt.py`](../../porting/common/ext4_to_erofs_preadapt.py)

---

## 1. Hardware, Driver & Subsystem Adaptation Matrix

| Subsystem | `SM-L705F` Hardware / Vendor HAL | Adaptation Applied in PW3 DSU v0.1 | Verification Status |
|---|---|---|---|
| **Filesystem / fstab** | `fstab.s5e5535` requires `erofs` for `product` & `system_ext` (no ext4 fallback); kernel IKCONFIG `CONFIG_EROFS_FS_ZIP=y` (LZ4/LZ4HC, NO LZMA) | Lossless pure-Python ext4 -> PAX tar -> `mkfs.erofs -zlz4hc,9 -T0` preserving 100% UID/GID/mode/symlinks/`security.selinux`/binary 20B `security.capability`. Total bundle shrunk **3.31 GiB (3.55 GB) -> 2.05 GiB (2.21 GB)** (38% smaller) | `fsck.erofs --extract` PASS (`1.8.9` & `1.7.1`), `dump.erofs` xattrs & capabilities byte-verified |
| **Root Mount Points** | `fstab.s5e5535` mounts `/cache`, `/efs` (`sec_efs`), `/prism`, `/optics`, `/omr` — PW3 shipped `/cache` as symlink to `/data/cache` and omitted `/efs`/`/prism`/`/optics`/`/omr` | Deleted PW3 `/cache` symlink; created real directories matching exact stock Samsung labels: `/cache` (`0770 1000:2001 cache_file`), `/efs` (`0755 0:0 efs_file`), `/prism` (`0755 0:0 system_file`), `/optics` (`0755 0:0 vendor_file`), `/omr` (`0755 0:0 omr_file`) | Direct EROFS xattr byte verification PASS |
| **SELinux Policy** | `SM-L705F` `vendor_sepolicy.cil` + `odm_sepolicy.cil` + `plat_pub_versioned.cil` (`202504`) | PW3 `plat/system_ext/product` + `mapping/202504.cil` + `plat_sepolicy_genfs_202504.cil` compiled directly against `SM-L705F` `vendor`+`odm` | **POST-BUILD `secilc` EXIT 0** (1.5 MB `sepolicy`, ver=30); 0 missing context types |
| **VINTF / Treble HALs** | `SM-L705F` `vendor`+`odm` (`board_api_level=202504`) | Kept `hwservicemanager` active (removed `hwservicemanager.always_sets_disabled=true` from PW3 `build.prop`) | **POST-BUILD `libvintf` ALL STATIC CHECKS GOOD**; 0 missing `DT_NEEDED` across 88 vendor bins + 339 `.so` |
| **Display & AOD** | 480×480 circular AMOLED (`lx83805`/`lx83806`, `ro.sf.lcd_density=340` in vendor), `graphics.composer3@4`, `vendor.google_clockwork.displayoffload2@1` | Removed QTI `init.qti.display.rc`, `init.qti.display.sh`, `QdcmFF`, `colorservice`; kept `config.enable_display_offload=1` (1:1 VINTF match!) | VINTF verified |
| **GPU** | ARM Mali-G68 MP2 (`ro.hardware.egl=mali`, `ro.hardware.vulkan=mali`, `graphics.allocator@1`, `graphics.mapper@4.0`) | Vendor Mali libraries & HALs untouched; all `DT_NEEDED` libs present in PW3 `/system/lib` | ELF & VINTF verified |
| **Touchscreen** | `zinitix,ztm730_ts` (`zinitix_ts_ztm730.ko` in `vendor_dlkm`) | Added `/system/usr/idc/sec_touchscreen.idc` (`touch.deviceType = touchScreen`); disabled Pixel MCU touch offload (`persist.vendor.touch_offload=0`) | `dump.erofs` verified (`0644 0:0 system_file`) |
| **Physical Buttons** | DTBO verified: `s2mpw05-keys` -> `0x74` (`116 KEY_POWER`), `gpio_keys` (`key-back`) -> `0x244` (`580 KEY_APPSELECT`) | Added `/system/usr/keylayout/gpio_keys.kl` mapping `key 580 BACK WAKE` (preventing PW3 `Generic.kl` from mapping Back to `APP_SWITCH`) | `dump.erofs` verified (`0644 0:0 system_file`) |
| **Battery & Wireless Charging** | `cps4019` WPC wireless charger + `s2mpw05-charger` + `s2mpw05-fuelgauge` via `vendor.samsung.hardware.health-service` (`android.hardware.health.IHealth/default` @4) | Unmodified vendor health HAL + 1:1 VINTF match (`health@4`); works automatically under DSU | VINTF verified |
| **Wi-Fi & Bluetooth** | `scsc_wlan.ko` (`wifi@3`, `supplicant@4`), `scsc_bt` (`bluetooth@1.0`, SBC/SSC A2DP offload, no QTI LE Audio offload) | `insmod_sh_system` -> `insmod_sh_wifi` unchanged; disabled Pixel QTI LE Audio / Sniff offloads (`ro.bluetooth.leaudio_offload.supported=false`, `persist.bluetooth.leaudio_offload.disabled=true`, `persist.bluetooth.sniff_offload.enabled=false`); enabled A2DP/AVRCP/HFP/GATT | `build.prop` post-build verified |
| **MCU / QTI / Fitbit Cleanup** | Exynos W1000 has NO Qualcomm Snapdragon W5 or Pixel Cortex-M33 MCU | Removed `McuUpdater`, `McuData_seluna`, `SSRestartDetector`, `qcrilmsgtunnel`, `grilservice`, `SCONE-WEAR`, `HotwordEnrollment*HEXAGON*`, `Fitbit*`, `uimremote*`, `init.sota.rc`; set `ro.wear.comms.offload.enabled=false` | Post-build absence verified |
| **Bring-Up ADB (Safe)** | `vendor/etc/init/init.s5e5535.rc:375` triggers `kgdboc`/`fiq_debugger` on `ttyFIQ1` if `ro.debuggable=1`! | Kept **`ro.debuggable=0`**; added `/system/etc/init/gw_l705f_port.rc` (`on post-fs-data` + `on property:sys.boot_completed=1` -> `setprop sys.usb.config mtp,adb` + `restart adbd`) + `ro.adb.secure=0`, `persist.sys.usb.config=mtp,adb`, `service.adb.tcp.port=5555` | `build.prop` & EROFS verified |

---

## 2. Built Bundle Artifacts (`pw3_dsu_v0.1`)

| File | Size | SHA-256 |
|---|---:|---|
| `system.img` | 1,038,712,832 B (991 MiB) | `3a02ad58d3756e4682d92d0fe231e53aa6e916b049cba5b981c14cec28ad0c12` |
| `system_ext.img` | 116,191,232 B (111 MiB) | `0e85787867e5e2d70b06230486a248b43b59865a15b6535f3bdfd9791ff94f4d` |
| `product.img` | 1,050,218,496 B (1,002 MiB) | `331066a98606a5610c06afe736a12425b2f94c005cad3174200e52ba7c2eade4` |

Total: **2,205,122,560 bytes (2.05 GiB / 2.21 GB)** (all 3 images verified with `fsck.erofs --extract` on both `1.8.9` and `1.7.1`).

---

## 3. On-Watch Physical Test Runbook (Tomorrow)

> **Note**: Stock `SM-L705F` (`toybox 0.8.12-android`) does **not** include `curl` or `wget`, so `adb push` + `--dir` is the primary recommended workflow. Over 5 GHz Wi-Fi ADB, pushing the 2.05 GiB compressed EROFS bundle takes ~2–4 minutes.

### Step A — Stage 2 Read-Only Loopback Sanity Check (Zero Writes)
```bash
adb connect <WATCH_IP>:5555
adb shell "mkdir -p /data/local/tmp/pw3_dsu"
adb push dsu_stage2_loopback.sh dsu_install_on_watch.sh SHA256SUMS.txt \
         system_ext.img /data/local/tmp/pw3_dsu/
adb shell "su -c 'sh /data/local/tmp/pw3_dsu/dsu_stage2_loopback.sh /data/local/tmp/pw3_dsu/system_ext.img'"
adb pull /data/local/tmp/stage2_loopback_report.txt .
```
Confirm `[PASS] EROFS LZ4HC kernel mount & xattr verification succeeded!` and `service check gsi: found` before proceeding.

### Step B — Push Remaining Images & Install One-Shot DSU
1. Push `system.img` and `product.img` into the same staging folder on the watch:
   ```bash
   adb push system.img product.img /data/local/tmp/pw3_dsu/
   ```
2. Place watch on the wireless charger (battery ≥ 50%) and run:
   ```bash
   adb shell "su -c 'sh /data/local/tmp/pw3_dsu/dsu_install_on_watch.sh --dir /data/local/tmp/pw3_dsu --userdata-gib 4'"
   ```
   *(Optional: if you have installed `curl` or busybox `wget` on the watch, you can serve the bundle from PC via `python3 -m http.server 8000` and run `--url http://<PC_IP>:8000` instead.)*
3. Confirm `gsi_tool status` reports `installed` / `enabled (one-shot)` (and verify `gsi_tool create-partition` completes cleanly on stock `gsid`), then reboot:
   ```bash
   adb shell "su -c reboot"
   ```
4. Wait 2–4 minutes for first boot. Reconnect `adb connect <WATCH_IP>:5555` and capture diagnostics (`logcat -d`, `dmesg`, `getprop ro.gw_port.donor`, `dumpsys battery`).

### Step C — Instant One-Shot Rollback
Because `one-shot` (`--single-boot`) is active, **any forced reboot (hold Home + Back ~10 seconds)** or `adb reboot` immediately boots back into stock `SM-L705F` One UI Watch + BakaSU without touching a single stock partition! To clean up staging & DSU space afterward:
```bash
adb shell "su -c 'gsi_tool wipe && rm -rf /data/local/tmp/pw3_dsu'"
```
