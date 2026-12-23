# Pixel Watch 3 (`solios`, Android 16) -> Galaxy Watch Ultra (`SM-L705F`) EROFS DSU Pre-Adaptation v0.2

> **Status**: `OFFLINE_PRE_ADAPTED_AND_VERIFIED_PENDING_FIRST_WATCH_BOOT`
> **Donor**: Google Pixel Watch 3 (45mm Wi-Fi/BT, `solios`, `CP1A.260305.014.W2`, Android 16 / SDK 36 / `armeabi-v7a`)
> **Target**: Samsung Galaxy Watch Ultra (`SM-L705U` running `SM-L705F` `L705FXXS3BZF4`, Exynos W1000 `s5e5535`, Linux `6.1.134-android14-11`, `ro.board.api_level=202504`, unlocked BL + BakaSU)
> **Build Config**: [`porting/pixel-watch-3/preadapt_config.json`](../../porting/pixel-watch-3/preadapt_config.json)
> **Builder**: [`porting/pixel-watch-3/build_dsu_bundle.sh`](../../porting/pixel-watch-3/build_dsu_bundle.sh) + [`porting/common/ext4_to_erofs_preadapt.py`](../../porting/common/ext4_to_erofs_preadapt.py)

---

## 1. Real-Device `dsu_probe.txt` Upgrades (v0.1 -> v0.2)

Built and audited directly against real SM-L705F hardware telemetry (`dsu_probe.txt` + stock `vendor` rootfs):

| Area | Root Cause Found in v0.1 vs Real SM-L705F `dsu_probe.txt` | Fix Applied in v0.2 |
|---|---|---|
| **Audio HAL Crash Prevention** | `system_ext/etc/build.prop` enabled Qualcomm `ro.audio.ihaladaptervendorextension_enabled=true` loading `libaudiohalvendorextn.so` (absent on SM-L705F `/vendor`); `system/build.prop` enabled QTI tunnel/offload audio (`tunnel.audio.encode`, `av.offload.enable`, `audio.offload.gapless.enabled`) and pointed `media.settings.xml` at nonexistent `/vendor/etc/media_profiles_vendor.xml`. | Disabled `ro.audio.ihaladaptervendorextension_enabled=false`, deleted `ro.audio.ihaladaptervendorextension_libname` & QTI audio offload keys, and pointed `media.settings.xml` at SM-L705F's real `/vendor/etc/media_profiles_V1_0.xml`. |
| **Bluetooth (`scsc_bt` HIDL `bluetooth@1.0`) Pairing** | `product/etc/build.prop` still enabled QTI BT vendor HAL (`persist.vendor.bluetooth.bluetooth_hal.enabled=true`), Pixel UWB/BT Channel Sounding, HFP SWB, and LE Audio profiles (`csip`, `mcp`, `ccp`, `vcp`), which conflict with Exynos `scsc_bt` (`bluetooth@1.0`). | Removed QTI BT vendor props & `etc/init/bluetooth_gci.rc`; explicitly set `csip`, `mcp`, `ccp`, `vcp`, `hfp.swb` to `false` while preserving A2DP/AVRCP/GATT/HFP/HID. |
| **VINTF Matrix Alignment** | `system_ext/etc/vintf/wrist_orientation_framework_compatibility_matrix.xml` required `vendor.google_clockwork.wristorientation@1.0` and `product/etc/vintf/compatibility_matrix.xml` required `vendor.google.google_battery` + `IWacManagementService` (none exist on SM-L705F, whereas `displayoffload@2.1`, `displayoffload2`, and `healthservices@3` are exact 1:1 matches!). | Removed both Pixel-only compatibility matrices; retained matching Clockwork displayoffload & healthservices matrices. |
| **Qualcomm & Pixel Hardware Cleanup** | Remaining QTI daemons/props (`persist.vendor.cne.feature`, `ro.vendor.use_data_netmgrd`, `persist.timed.enable`, `sys.qca1530`, `telephony_product_privapp-permissions-qti.xml`, `vendor.qti.hardware.data.connection-*.xml`) and Pixel-only hardware apps (`FitbitClockwork`, `FactoryOtaWearPrebuilt`, `CccDkTimeSyncService`). | Removed all leftover QTI/Pixel/Fitbit apps, permissions, and props cleanly. |
| **Early Boot Wi-Fi/TCP ADB (`:5555`)** | `gw_l705f_port.rc` previously only triggered `sys.usb.config mtp,adb` after `sys.boot_completed=1`. On USB-less SM-L705F, `init.s5e5535.usb.rc` starts `adbd` on `sys.usb.config=mtp,adb`. | Set `persist.adb.tcp.port=5555`, `service.adb.tcp.port=5555`, and `sys.usb.config=mtp,adb` at `on boot` as well as `sys.boot_completed=1` (while keeping `ro.debuggable=0` to avoid `init.s5e5535.rc:375` `kgdboc`/`fiq_debugger` trigger). |
| **Multi-Partition `gsi_tool` Verification** | Verified against real SM-L705F `dsu_probe.txt` (`gsi_tool` + `gsid` strings) and AOSP `gsi_tool.cpp`/`gsi_service.cpp`. | Confirmed native `gsi_tool install` + `create-partition system_ext` + `create-partition product` + automatic `one_shot=true` under `/data/gsi/dsu/`. |
| **VNDK v34 Audit** | Verified across all SM-L705F `/vendor` + `/odm` ELFs (`0` ELF binaries require any library absent from `/vendor/lib` + Android 16 LLNDK). | Verified zero missing `DT_NEEDED` symbols. |

---

## 2. Built Bundle Artifacts (`pw3_dsu_v0.2`)

| File | Size | SHA-256 |
|---|---:|---|
| `system.img` | `1,038,712,832 B` (991 MiB) | `4f498b7900787b898c4a8053e77657145e35a56ff267dc6e691deaab87d3f388` |
| `system_ext.img` | `114,712,576 B` (110 MiB) | `555229fcb079f6dc7a7d2606ad7308ba753b0db5ecbce11517478958df2f50bc` |
| `product.img` | `1,025,425,408 B` (978 MiB) | `d6519393be5818a70341cf45b2c4578dcbfdadce0aa7a9586e9829ccfee9d5f5` |

Total: **2,178,850,816 bytes (2.03 GiB / 2.18 GB)** — built with `mkfs.erofs 1.8.9` (`-zlz4hc,9 -T0`), verified via `fsck.erofs --extract` on both `1.8.9` and `1.7.1`, and verified with live Android 16 `secilc` against SM-L705F `202504` `vendor` + `odm` CILs.

---

## 3. On-Watch One-Shot DSU Installation & Rollback

### Step 1 — Push Bundle to Watch (`/data/local/tmp/pw3_dsu/`)
```bash
adb connect <WATCH_IP>:5555
adb shell "mkdir -p /data/local/tmp/pw3_dsu"
adb push dsu_install_on_watch.sh dsu_stage2_loopback.sh SHA256SUMS.txt \
         system.img system_ext.img product.img /data/local/tmp/pw3_dsu/
```

### Step 2 — Run Directly in Watch Root Shell (`#` prompt, no `adb shell` needed)
Keep watch on the wireless charger (`>= 50%` battery):
```sh
# 1. Read-only EROFS loopback sanity check (zero writes)
sh /data/local/tmp/pw3_dsu/dsu_stage2_loopback.sh /data/local/tmp/pw3_dsu/system_ext.img

# 2. Install multi-partition ONE-SHOT DSU (4 GiB userdata_gsi, never touches stock super/boot/recovery)
sh /data/local/tmp/pw3_dsu/dsu_install_on_watch.sh --dir /data/local/tmp/pw3_dsu --userdata-gib 4

# 3. Boot into Pixel Watch 3 Wear OS (first boot takes 2-4 minutes)
reboot
```

### Step 3 — Instant One-Shot Rollback (Zero Risk to Stock System)
Because `one-shot` (`--single-boot`) is active, **any forced reboot (hold Home + Back ~10 seconds)** or normal `reboot` immediately returns to your stock `SM-L705F` One UI Watch + BakaSU untouched. Clean up DSU space anytime with:
```sh
gsi_tool wipe && rm -rf /data/local/tmp/pw3_dsu
```
