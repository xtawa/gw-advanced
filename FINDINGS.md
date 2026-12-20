# SM-L705F Static Firmware & Reference Research Findings

> Every finding below specifies its verification level: `[Static-Verified]` (proved directly from binary/DTB/report evidence) vs `[Pending-Device]` (requires physical SM-L705F hardware).

---

## 1. Colab Deep Analysis Audit (`GW-Advanced_SM-L705F_TGY_Deep_Analysis.ipynb`)

- **Completeness `[Static-Verified]`**: The Colab pipeline extracted 34 images (7 logical from `super.img`), 42 PIT entries, 17 AVB descriptors, 4 boot headers (`boot`, `init_boot`, `vendor_boot`, `recovery`), 16 DTB/DTBO entries, 11 filesystems, 7,352 file inventory rows, 603 VINTF/HAL rows, 2,332 ELF binaries, and 296 APK/APEX entries.
- **Only Error Logged (`errors.json`) `[Static-Verified]`**:
  - `CSC_OLB_L705FOLB3BZF4.../omr.img.lz4`: `rc=0, files=0`.
  - **Root cause verified**: Factory `omr.img` (20 MiB ext4, 45,156 B sparse) is intentionally an empty ext4 filesystem (only `lost+found`). Not a real extraction failure.
- **Gaps Supplemented in This Workspace `[Static-Verified]`**:
  1. Decompiled `recovery.img` embedded `dtb` and all 7 `recovery_dtbo` overlays (`dtbo_00`..`dtbo_06`) via `dtc`.
  2. Verified byte-level identity: `recovery.kernel == boot.kernel`, `recovery.dtb == vendor_boot.dtb`, `recovery.recovery_dtbo == dtbo.img[:653780]`.
  3. Dissected `recovery.img`'s 800-byte Samsung SVB tail (`SEANDROIDENFORCE` + `SignerVer03` + `SM-L705F_EUR_XX_EKEY4`).
  4. Inspected strings/symbols of `recovery`, `wirelessd`, `libwifimf.so`, `charger`, `sec-battery.ko`, `cps4019-charger.ko`, `s2mpw05_key_5535.ko`, and `dpolicy`.
  5. Analyzed stock `recovery` SELinux binary policy (`sepolicy`, v30, MLS enabled) with `seinfo`/`sesearch`.
  6. Diffed stock `boot.img` vs BakaSU rooted `boot.img` & `boot-unsign.img`.

---

## 2. Stock Boot vs BakaSU Root Boot Comparison `[Static-Verified]`

The acquired Root Boot Image is **BakaSU** (KernelSU-family kernel-level root built via `xtawa/galaxy-watch-bakasu-boot-build`, NOT Magisk ramdisk patching).

| Attribute | Stock `boot.img` | BakaSU `boot.img` (Signed) | BakaSU `boot-unsign.img` |
|---|---|---|---|
| **File Size** | 67,108,864 B (64 MiB) | 67,108,864 B (64 MiB) | 67,108,864 B (64 MiB) |
| **SHA256** | `83e5475b49eb4357...` | `041c918e54ed6a83...` | `80a9938f399eadcf...` |
| **Boot Header** | v4, `hdr_sz=1584`, `osv=0x200001a7`, `ramdisk=0`, `sig=0` | Identical v4 header (`ksize` updated) | Identical v4 header (`ksize` updated) |
| **Kernel Size** | 37,702,144 B (`e1e515a9...`) | 37,767,680 B (`0d9c8c57...`) | 37,767,680 B (`0d9c8c57...`) |
| **Kernel Release** | `6.1.134-android14-11` | `6.1.134-android14-11` | `6.1.134-android14-11` |
| **Ramdisk / Init** | None (ramdisk lives in `init_boot.img` & `vendor_boot.img`) | None | None |
| **Config Changes** | Stock (`UH=y`, `RKP=y`, `KDP=y`, `DEFEX=y`, `KSU=n`) | `UH=n`, `RKP=n`, `KDP=n`, `DEFEX=n`, `KSU=y`, `KSU_TRACEPOINT_HOOK=y`, `SYSTEM_TRUSTED_KEYS="certs/gw-stock-gki.pem"` | Same as signed |
| **Module Trust** | Built-in cert `f2fcac75...` (`CONFIG_MODULE_SIG_FORCE=y`) | Preserves stock cert `f2fcac75...` + build cert `984157a4...` so stock `.ko` modules load | Same |
| **Samsung SVB Tail** | 800 B @ `37,707,776` (4K-aligned, `SEANDROIDENFORCE` + `SignerVer03` + `L705FXXS3BZF4`) | 2,336 B tail shifted to `37,773,312` (4K-aligned preserved, `SEANDROIDENFORCE` + `SignerVer03` copied) | Same |
| **AVB Footer** | Samsung `SHA256_RSA4096` (`529fbeb5...`), `orig_sz=37,708,576`, `vb_off=37,711,872` | Custom `SHA256_RSA4096` key, `orig_sz=37,774,112`, `vb_off=37,777,408` | **No AVB footer** (zero-padded) |

### Implications for Recovery & DSU
1. **Unlocked Bootloader + Custom AVB Footer**: The BakaSU build demonstrates a working flashable packaging convention (`AP_*.tar.md5` with 4K-aligned `SEANDROIDENFORCE` + custom `SHA256_RSA4096` AVB footer) for `boot.img` on an unlocked SM-L705F.
2. **NOT Proof of Recovery Acceptance**: Presence of a rooted `boot.img` does **NOT** prove that SBOOT or `wirelessd` (NetOdin/Brokkr) accepts a modified `recovery.img` without updating/disabling `vbmeta` or flashing via rooted `dd`. Both AVB-signed and unsigned `recovery.img` candidates MUST be produced and tested carefully on real hardware (see `docs/avb/AVB_SVB_ANALYSIS.md`).
3. **CRITICAL DEFEX FINDING**: Notice BakaSU explicitly disabled `CONFIG_SECURITY_DEFEX` in its custom boot kernel. In contrast, stock `recovery.img` runs the **stock kernel** where `CONFIG_SECURITY_DEFEX=y`, `CONFIG_SECURITY_DEFEX_USER=y`, `CONFIG_SECURITY_DEFEX_SINGLE_FILE=y`, and `dpolicy` (22,143 B) is in the recovery ramdisk! This is a top-priority `[Pending-Device]` item: we must verify whether DEFEX restricts new root binaries in `/system/bin/` under stock recovery kernel, and prepare both a stock-kernel candidate and a fallback path (using BakaSU's DEFEX-free `6.1.134` kernel which preserves stock module cert `f2fcac75...`, only if stock kernel DEFEX blocks execution on-device).

---

## 3. Recovery Subsystems Static Evidence

### 3.1 Userspace ABI `[Static-Verified]`
- Every binary in `recovery.img` (`adbd`, `recovery`, `wirelessd`, `hostapd`, `mf_supplicant`, `charger`, `sh`) is **ELF 32-bit LSB PIE executable, ARM EABI5**, dynamically linked to `/system/bin/linker`.
- `prop.default`: `ro.system.product.cpu.abilist=armeabi-v7a,armeabi`, `ro.system.product.cpu.abilist64=` (empty).
- Therefore, custom recovery binaries (`gw_ui`) MUST be compiled as **32-bit ARM static ELF** (`arm-linux-gnueabihf-gcc -static -march=armv7-a`) so they execute on ARM64 `CONFIG_COMPAT=y` kernel with zero shared-library/Bionic version fragility.

### 3.2 Wi-Fi (`scsc_wlan`) `[Static-Verified]`
- `vendor/etc/init/init.recovery.s5e5535.wlbt.rc` runs on `on init`:
  ```rc
  insmod /system/lib/modules/rfkill.ko
  insmod /lib/modules/cfg80211.ko
  insmod /lib/modules/scsc_wlan.ko
  ```
- Firmware already in recovery ramdisk: `vendor/firmware/wifi/mx140_evt0.0.bin`, `mx140_evt0.1.bin`, `*.hcf`, `slsi_reg_database.bin`, `platform.txt`.
- `init.recovery.samsung.rc` sets `wifi.interface wlan0` and creates `/data_mirror/vendor/wifi/{hostapd,wpa/sockets}`.
- `libwifimf.so` (used by `wirelessd`) confirms both STA (`mf_supplicant -iwlan0 -Dnl80211`) and SoftAP (`hostapd` with `interface=wlan0`, `ip addr add 192.168.49.1/24 dev wlan0`, `dhcpd /vendor/etc/wifi/dhcpd.conf`).
- **Bug/limitation in stock `system/bin/udhcp_script.mf`**: Sets IP/broadcast only; does **not** configure default route (`$router`) or DNS (`$dns` → `/tmp/resolv.conf`). Our recovery adds a dedicated `/system/bin/gw_udhcp.sh` leaving `udhcp_script.mf` untouched.

### 3.3 Wireless Download (`wirelessd`) `[Static-Verified]`
- `init.rc` defines `service wirelessd /system/bin/wirelessd` (`disabled`, `seclabel u:r:wirelessd:s0`) and `on fs && property:ro.boot.wirelessd=1` / `=2` setting permissions on `/dev/block/mmcblk0`, `bota`, `steady`, `debug`.
- Stock `/system/bin/recovery` (`bootable/recovery/wirelessd/wirelessd.cpp`) checks `ro.boot.wirelessd` and spawns `/system/bin/wirelessd`, which links `libwifimf.so` for SoftAP/STA and verifies Samsung signatures (`check_signature`, `[EFUSE] RB Count: Device(%d), Flash Image(%d)`).
- **Consequence**: `wirelessd` lives inside `recovery.img`. Any Wi-Fi recovery overlay MUST yield immediately whenever `ro.boot.wirelessd` is non-empty, `wirelessd` PID is running, or `/dev/block/by-name/misc` BCB contains `wireless`.

### 3.4 Battery & Wireless Charging (`s2mpw05` + `cps4019` + `sec-battery`) `[Static-Verified]`
- Recovery ramdisk already ships all battery/charging kernel modules: `sec-battery.ko`, `s2mpw05-charger.ko`, `s2mpw05-fuelgauge.ko`, `s2mpw05-muic.ko`, `s2mpw05_adc_5535.ko`, `cps4019-charger.ko`, `sec_thermistor.ko`.
- Decompiled `dtbo_00.dts` (`cps4019-charger@30`) confirms exact `power_supply` names:
  - `battery`, `s2mpw05-charger`, `s2mpw05-fuelgauge`, `wireless`, `wpc`
  - Thermal threshold: `cps4019,tx-off-high-temp = <0x1e0>` (48.0 °C).
- Stock `system/bin/charger` uses `android.hardware.health@2.0/2.1` + `/sys/class/power_supply/*`.
- Kernel-level wireless charging state machine (`sec-battery.ko` + `cps4019-charger.ko`) operates in kernel space (module-driven polling & thermal protection); whether user-space `charger` or Health HAL is needed to sustain full charging current in recovery is `[Pending-Device]`.

### 3.5 Display & Physical Inputs `[Static-Verified]` / `[Pending-Device]`
- Panel: **480×480** round AMOLED (`lx83806_x2_large`, `480x480@60hs` / `480x480@30ns`, 340 dpi).
- Graphics: `exynos-drm.ko` + `drm_display_helper.ko` + `mcd-panel-lx83806_sdc_x2_large.ko` loaded in recovery.
- Confirmed DTBO keys:
  - Upper button: `s2mpw05-keys` → `KEY_POWER` (`0x74` = 116)
  - Lower button: `gpio-keys` (`gpa3-0`, `key-back`) → `KEY_APPSELECT` (`0x244` = 580)
- **Quick Button `[Pending-Device]`**: Not present as a third `linux,code` in `dtbo_00..06`'s `gpio-keys` / `s2mpw05-keys` nodes (may be routed via sensor hub `chub`/`ssp`, `sec_key_notifier`, or another input event code such as `KEY_WINK` / `KEY_HOMEPAGE` / `KEY_STEM_PRIMARY`). `gw_ui` handles all candidate codes and logs raw `ev.code` values to `/tmp/gw_ui.log`.
- Touch: Zinitix ZTM730 (`zinitix_ts_ztm730.ko`, `vendor/firmware/ztm730_projectx2.bin`).

### 3.6 SELinux Binary Policy `[Static-Verified]`
- Stock `recovery.img` `sepolicy` (1,558,232 B): Policy Version **30** (MLS enabled), 107 classes, 3,848 types, 79,552 allow rules, 0 permissive domains.
- Verified with host `seinfo`: standard SELinux binary format loadable and modifiable offline by Linux `libsepol`.
- Verified `CONFIG_SECURITY_SELINUX_DEVELOP=y` in `stock.config`, though Samsung kernels may still guard enforcing mode; minimal `allow` rules + scoped permissive domains (`recovery`, `adbd`, `su`, `shell` only when needed) are applied directly in the binary policy offline.

### 3.7 DSU Readiness `[Static-Verified]`
- Present in `system.img`: `system/bin/gsid`, `system/bin/gsi_tool`, `system/etc/init/gsid.rc`, `dynamic_system_service` in SELinux.
- Present in `stock.config`: `CONFIG_DM_VERITY=y`, `CONFIG_DM_SNAPSHOT=y`, `CONFIG_DM_USER=y`, `CONFIG_EROFS_FS=y`, `CONFIG_F2FS_FS=y`.
- Present in `fstab.s5e5535`: `system` & `system_dlkm` support `erofs`/`f2fs`/`ext4` with `avb=vbmeta_system,avb_keys=/avb`.
- **Missing in stock TGY**: `DynamicSystemInstallationService` APK and `/avb/*.avbpubkey` files in `init_boot`/`vendor_boot` ramdisks.
- **Conclusion**: CLI/root-driven DSU (`gsi_tool` / `IImageService`) is statically viable (similar to `meta-fresh`), while Settings UI DSU Loader and stock Google GSI key verification are absent.
