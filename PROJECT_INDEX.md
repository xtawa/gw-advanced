# GW-Advanced Project Index & Reference Knowledge Base

> Target Device: **Samsung Galaxy Watch Ultra (`SM-L705F` / `projectx2ul` / `erd5535`)**
> SoC: **Samsung Exynos W1000 (`s5e5535`)** | Region: **TGY** | Stock Firmware: **`L705FXXS3BZF4`** (Android 16 / Watch OS 16, API 36, Kernel `6.1.134-android14-11`)
> Policy: Archived upstream repositories under `upstream/` and `kernel-branches/` are **read-only references** and MUST NOT be modified.

---

## 1. Upstream Repository & Snapshot Index

All reference snapshots are pinned in [`UPSTREAMS.md`](UPSTREAMS.md) via [`.github/workflows/import-upstreams.yml`](.github/workflows/import-upstreams.yml). They are source snapshots without `.git` history.

| Repository | Branch | Pinned Commit | Local Path | License (SPDX) | Primary Purpose |
|---|---|---|---|---|---|
| [NoszonyLab/galaxy-watch-wifi-recovery](https://github.com/NoszonyLab/galaxy-watch-wifi-recovery) | `main` | `22bb9be4` | `upstream/galaxy-watch-wifi-recovery` | `GPL-2.0-only` | Minimal stock-recovery overlay adding Wi-Fi STA/AP + ADB + fbdev/DRM status UI (`gw4ui.c`) while preserving Wireless Download (`wirelessd`) on GW4 (`SM-R860`/`SM-R870`). |
| [NoszonyLab/galaxy-watch-wireless-root](https://github.com/NoszonyLab/galaxy-watch-wireless-root) | `main` | `09c94ea1` | `upstream/galaxy-watch-wireless-root` | `GPL-2.0-only` | Wireless root chain (`dirtyfrag_exploit`, `dfroot_w4.ko`, `adbkeeper`) for GW4 One UI 8 (`R860`/`R870`) to flash Magisk boot without NetOdin SVB rejection. |
| [NoszonyLab/gw4-boot-menu](https://github.com/NoszonyLab/gw4-boot-menu) | `main` | `1f2908be` | `upstream/gw4-boot-menu` | `GPL-2.0-only` | Pre-init circular-screen framebuffer boot menu (`src/init.c`, `menu.c`, `state.c`, `setting.c`, `supervise.c`) with comprehensive host unit tests (`tests/host.sh`, `topng.py`) and QEMU integration tests (`tests/qemu.py`). |
| [NoszonyLab/gw4-oneui6-downgrade](https://github.com/NoszonyLab/gw4-oneui6-downgrade) | `main` | `02a81dae` | `upstream/gw4-oneui6-downgrade` | `GPL-2.0-only` | Running One UI 6 (Android 14 / Kernel 4.19) on rev2 Bootloader; documents Samsung `SignerVer03` stripping (`scripts/strip-signature.py`), DTBO/DTB patching (`scripts/dt-table.py`, `patch-dts.py`), TEEgris trustlet replacement, EL3 `SMC_CMD_CPUPM_ENABLE`, and FBE/inlinecrypt userdata resizing (`scripts/userdata/`). |
| [NoszonyLab/meta-fresh](https://github.com/NoszonyLab/meta-fresh) | `main` | `e08db1c6` | `upstream/meta-fresh` | `GPL-2.0-or-later` | Yocto layer booting AsteroidOS on GW4 via Android DSU slot (`gsi_tool enable -s -d <slot>`), keeping One UI untouched and reusing Samsung Android HALs in an LXC container (`fresh-stage1`, `fresh-android`, `libhybris`, `mce` battery/powerkey patches, `fresh-sensors`, `fresh-gnss`, `fresh-ssh`). |
| [NoszonyLab/gw4-kernel-4.19](https://github.com/NoszonyLab/gw4-kernel-4.19) | `main` | `b29f6202` | `upstream/gw4-kernel-4.19` | `GPL-2.0-only` | Linux 4.19 CIP-merged Exynos W920 (`s5e5515`) kernel tree for GW4 (`exynos5515-freshbs_defconfig`). |
| `gw4-kernel-4.19` | `feature/systemd-lxc` | `cf5c486d` | `kernel-branches/feature-systemd-lxc` | `GPL-2.0-only` | Adds `freshbl` (SM-R870) DTS/defconfig + `binderfs.c`, `mali_kbase_context.c`, `pstore/ram.c`, `kernel/fork.c` patches for systemd + Android-in-LXC. |
| `gw4-kernel-4.19` | `r860-android-bl2` | `32b6c9ae` | `kernel-branches/r860-android-bl2` | `GPL-2.0-only` | SM-R860 (`freshbs`) defconfig tuned for rev2 BL (`nouh`, Android). |
| `gw4-kernel-4.19` | `r870-android-bl2` | `dab7d44e` | `kernel-branches/r870-android-bl2` | `GPL-2.0-only` | SM-R870 (`freshbl`) DTS + defconfig for One UI 6 on rev2 BL. |
| `gw4-kernel-4.19` | `r870-asteroid-bl2` | `783a34c9` | `kernel-branches/r870-asteroid-bl2` | `GPL-2.0-only` | SM-R870 (`freshbl`) DTS + defconfig + LXC/systemd/binderfs/mali/pstore patches for `meta-fresh` AsteroidOS. |

---

## 2. Key Reference Source File Map

### `upstream/galaxy-watch-wifi-recovery` (Primary P0 Blueprint)
- `build.sh`: Unpacks stock `recovery.img` via `magiskboot unpack -n` (preserving kernel/DTB/recovery_dtbo byte-for-byte), decompresses LZ4 ramdisk, edits `prop.default`, injects overlay + `gw4ui` + patched `sepolicy`, recompresses `lz4 -l -12`, repacks with `magiskboot repack -n`, verifies kernel/DTB/DTBO byte identity.
- `overlay/system/etc/init/wifiadb.rc`: Starts `wifiadb` oneshot service on `on boot` in `u:r:recovery:s0`; defines `wifiadb_ui` service.
- `overlay/system/bin/wifiadb.sh`: Waits 8s, aborts immediately if `ro.boot.wirelessd` is set, `wirelessd` is running, or `misc` BCB contains `wireless`; stops `recovery`, starts `wifiadb_ui`; mounts `/cache` read-only briefly for `wpa.conf` / `hostapd.conf`; tries STA via `mf_supplicant` + `dhcp`, falls back to persistent WPA2 AP via `hostapd` + `dhcpd`; starts `adbd` on TCP 5555; loops forever polling `mf_cli signal_poll` so `init` does not kill the service process group.
- `overlay/vendor/etc/wifi/wifiadb-ap.conf`: Base `nl80211` WPA2-PSK CCMP `hostapd` config on `wlan0`.
- `sepolicy/rules.te` & `sepolicy/patch-sepolicy.sh`: Adds 5 `allow` rules (`init`/`recovery` transitions on `shell_exec` and `system_file`) and marks `recovery`, `adbd`, `su`, `shell` permissive. **Limitation**: `patch-sepolicy.sh` requires a live rooted watch running `magiskpolicy`; GW-Advanced replaces this with an **offline host `libsepol` patcher**.
- `ui/gw4ui.c`, `ui/font.h`, `ui/mkfont.py`: Static 32-bit ARM binary rendering to DRM dumb buffers (`/dev/dri/card0`) with `fbdev` (`/dev/graphics/fb0`) fallback, circular chord clipping, `/sys/class/backlight` blanking, `/dev/input/event*` polling (`KEY_POWER`, `KEY_APPSELECT`, `KEY_BACK`, `BTN_TOUCH`).
- `docs/LESSONS.md`: Crucial Samsung watch operational lessons (Wireless Download lives in recovery; `init` kills finished oneshot pgroups; `adb exec-in` truncates large writes; `/proc/last_kmsg` holds SBOOT logs; `recovery` uses its own DTB/DTBO).

### `upstream/gw4-boot-menu` (UI & Host/QEMU Testing Blueprint)
- `src/menu.c`, `src/state.c`, `src/setting.c`, `src/supervise.c`: Cleanly separated headless state machine + circular framebuffer renderer enabling pure host unit tests without hardware.
- `tests/test_menu.c`, `tests/test_state.c`, `tests/topng.py`: Renders raw 32-bit framebuffer dumps into PNG previews on host.

### `upstream/gw4-oneui6-downgrade` (SVB/AVB/DTB Reference)
- `docs/LESSONS.md`: Detailed breakdown of Samsung `SignerVer03` binary revision checks (`CHECK FAIL DEVICE: X, BINARY: Y`), bootloader self-applied DTBO overlays, TEEgris trustlet signature matching, `CONFIG_UH`/`RKP`/`KDP` behavior, and FBE `inlinecrypt` userdata hazards.
- `scripts/strip-signature.py`, `scripts/dt-table.py`, `scripts/patch-dts.py`: Exact parsing/stripping utilities for Samsung AVB/SVB footers and DTBO tables.

### `upstream/meta-fresh` (DSU & Battery/Hardware Reference)
- `recipes-core/fresh-stage1/files/stage1.c`: Minimal `/system/bin/init` pivoting from Android DSU first-stage mount to alternate userspace, handling `devtmpfs`, watchdog feeding, and `/cache` logging.
- `recipes-nemomobile/mce/mce/0001-battery-udev-present-is-no-charger-when-there-is-online.patch`: **Critical Samsung quirk**: `/sys/class/power_supply/wireless/present` is always `1` (indicates hardware receiver exists); `online` MUST be checked instead of `present` to detect active wireless charging.
- `recipes-nemomobile/mce/mce/0002-battery-udev-a-setting-to-not-guess-that-the-battery.patch`: Do not synthesize `Full` from high capacity + `Not charging`; trust kernel `status`.

---

## 3. Technical Dependency Graph

```mermaid
flowchart TD
    StockFW["SM-L705F Stock TGY Firmware<br/>(L705FXXS3BZF4)"] --> StockRec["Stock recovery.img<br/>(Boot v2, 112 MiB, s5e5535)"]
    StockFW --> StockBoot["Stock boot/init_boot/vendor_boot<br/>(Boot v4, Kernel 6.1.134)"]
    StockFW --> VBMeta["vbmeta.img / vbmeta_system.img<br/>(AVB 1.3.0, SHA256_RSA4096)"]
    StockRec --> UnpackRepack["V0.1 Pure-Python Boot v2<br/>Unpack/Repack Pipeline"]
    GWR["upstream/galaxy-watch-wifi-recovery"] -. "Overlay / RC / WirelessD guard blueprint" .-> WiFiADB["V0.2-V0.4 SM-L705F Wi-Fi + ADB<br/>(scsc_wlan / mf_supplicant / hostapd / adbd)"]
    GWR -. "SEPolicy rules reference" .-> OfflineSepol["V0.4 Offline libsepol Patcher<br/>(replaces on-device magiskpolicy)"]
    MetaFresh["upstream/meta-fresh"] -. "MCE wireless online/present quirk" .-> PowerMon["V0.5 Battery & CPS4019 Wireless<br/>Power Monitor + Thermal Guards"]
    BootMenu["upstream/gw4-boot-menu"] -. "Headless UI + PNG preview tests" .-> RecUI["V0.6 480x480 Round-Screen UI<br/>(DRM + fbdev, 3-button + touch)"]
    Downgrade["upstream/gw4-oneui6-downgrade"] -. "SVB SignerVer03 & AVB analysis" .-> AVBStudy["V0.7 AVB / SVB Chain Study"]
    MetaFresh -. "DSU gsi_tool & HAL reuse pattern" .-> DSUStudy["P2 DSU Feasibility & P3 Porting Plan"]
    UnpackRepack --> Integration["V0.8-V0.9 Integrated Recovery Candidate<br/>+ Offline Test Suite + CI"]
    WiFiADB --> Integration
    OfflineSepol --> Integration
    PowerMon --> Integration
    RecUI --> Integration
    AVBStudy --> Integration
```

---

## 4. Code Reuse Matrix

| Upstream Component | License | Reuse Strategy for SM-L705F | Directly Reusable? | Notes |
|---|---|---|---|---|
| `galaxy-watch-wifi-recovery` overlay pattern (`wifiadb.rc`, `wifiadb.sh` structure) | GPL-2.0-only | **Clean-room SM-L705F rewrite** inspired by architecture | Concept/Pattern only | Must adapt for `scsc_wlan`, DNS/route DHCP script, ADB key auth (`ro.adb.secure=1` default), reconnect watchdog, power status export, and richer NetOdin guards. |
| `galaxy-watch-wifi-recovery/sepolicy/patch-sepolicy.sh` | GPL-2.0-only | **Replaced** | No (requires live watch) | Replaced with native x86_64 C `libsepol` offline binary policy patcher (`tools/sepolicy_patch.c`). |
| `galaxy-watch-wifi-recovery/ui/gw4ui.c` + `font.h` | GPL-2.0-only | **New SM-L705F UI** (`recovery/ui/`) | Pattern/Font concept | Rewritten for 480×480 round AMOLED, full battery/wireless-charge/thermal telemetry, multi-page menu, confirmation dialogs, Quick Button + touch support, headless simulation backend. |
| `gw4-boot-menu` host test harness (`topng.py`, mock state) | GPL-2.0-only | **Pattern adopted** | Concept | Inspires our host simulator (`tests/ui_sim.py` + `tests/test_ui_host`) generating PNG screenshots across all network/battery/thermal scenarios. |
| `gw4-oneui6-downgrade` (`strip-signature.py`, `dt-table.py`) | GPL-2.0-only | **Reference for AVB/SVB & DTBO parsers** | Reference | Confirmed `SignerVer03` structure matches SM-L705F's 800 B Samsung tail (`SM-L705F_EUR_XX_EKEY4`, rev 3). |
| `galaxy-watch-wireless-root` (`dirtyfrag_exploit`, `dfroot_w4.ko`) | GPL-2.0-only | **Not used** | **NO (GW4 5.15/4.19 only)** | SM-L705F already has BakaSU kernel-level root (`6.1.134`) and unlocked BL workflow. Never reuse W920 exploit/LKM on W1000. |
| `gw4-kernel-4.19` & `kernel-branches/*` | GPL-2.0-only | **Not used** | **NO (Exynos W920 / 4.19)** | SM-L705F uses GKI Linux `6.1.134-android14-11` on Exynos W1000 (`s5e5535`). Stock recovery kernel is reused byte-for-byte. |
| `meta-fresh` (`fresh-stage1`, `mce` battery patches, DSU flow) | GPL-2.0-or-later | **Design reference for P0 power & P2/P3 DSU** | Design / Quirk knowledge | `wireless/present` vs `online` quirk applied directly to SM-L705F power monitor; DSU one-shot boot architecture informs P2. |

---

## 5. Galaxy Watch 4 (`SM-R860`/`R870`) vs Galaxy Watch Ultra (`SM-L705F`) & Exynos W920 vs W1000 Differences

| Dimension | Galaxy Watch 4 (`SM-R860`/`R870`) | Galaxy Watch Ultra (`SM-L705F` TGY) | Porting Impact |
|---|---|---|---|
| **SoC / Platform** | Exynos W920 (`s5e5515` / `fresh`) | Exynos W1000 (`s5e5535` / `erd5535` / `projectx2ul`) | Zero binary/DTB/driver portability; all low-level drivers must come from SM-L705F stock firmware. |
| **CPU Architecture** | 2× Cortex-A55 (ARM64 kernel, 32-bit `armeabi-v7a` userspace) | 1× Cortex-A78 + 4× Cortex-A55 (ARM64 kernel, 32-bit `armeabi-v7a` userspace) | Recovery userspace binaries MUST remain **32-bit ARM EABI5** (`armeabi-v7a`) or static ARMv7 ELF; stock recovery has `/system/bin/linker` only (no `linker64`). |
| **Android / Wear OS** | One UI 6 (Android 14) / One UI 8 (Android 16) | One UI 8 Watch / Android 16 (`BP2A.250325.020`, SDK 36, board API `202504`) | Modern AIDL VINTF (`composer3`, `health`, `wifi`, `keymint` V3); SELinux policy v30 (3848 types, 79552 rules). |
| **Kernel** | 4.19 (One UI 6) / 5.15 (One UI 8), gzip-compressed on BL rev2 | **6.1.134-android14-11** GKI, **uncompressed ARM64 `Image`** (`37,702,144 B`) | Recovery kernel is byte-identical to stock `boot.img` kernel; keep untouched (`boot.img` is Boot v4 with `init_boot` + `vendor_boot`; `recovery.img` is Boot v2 standalone). |
| **Boot Partition Split** | `boot` + `recovery` + `dtbo` | `boot` (64 MiB, v4 kernel-only) + `init_boot` (16 MiB, v4) + `vendor_boot` (64 MiB, v4) + **`recovery` (112 MiB, v2 self-contained)** + `dtbo` (8 MiB) | Dedicated 112 MiB `recovery` partition with ~45.5 MiB free space after stock payload (66.45 MiB). |
| **Wi-Fi Chip & Driver** | Broadcom/Infineon (`dhd` / `ifxdhd.ko`) | **Samsung S.LSI SCSC Maxwell (`scsc_wlan.ko`, `mx140_evt0.0/0.1.bin`)** | Stock `init.recovery.s5e5535.wlbt.rc` ALREADY `insmod`s `rfkill.ko`, `cfg80211.ko`, `scsc_wlan.ko` on `on init`! Firmware & tools (`mf_supplicant`, `mf_cli`, `hostapd`, `dhcp`, `dhcpd`) are built into stock recovery. |
| **Display Stack** | DECON `fbdev` only (`/dev/graphics/fb0`), 396×396 / 450×450 | **Exynos DRM (`exynos-drm.ko`, `mcd-panel-lx83806_sdc_x2_large.ko`)**, **480×480** round AMOLED, 340 dpi | Recovery UI MUST probe DRM (`/dev/dri/card0`) first and retain `fbdev` (`/dev/graphics/fb0`) fallback, scaled for 480×480. |
| **Touch & Haptics** | Touch bezel + GW4 TSP | **Zinitix ZTM730** (`zinitix_ts_ztm730.ko` + `ztm730_projectx2.bin`), Cirrus **CS40L26** haptics (`input-cs40l26-i2c.ko`) | No rotating bezel; UI supports upper/lower/Quick buttons + touch tap/swipe. |
| **Physical Buttons** | 2 keys (`KEY_POWER` 0x74, `KEY_APPSELECT` 0x244) | `s2mpw05-keys` (`KEY_POWER` 0x74) + `gpio-keys` (`KEY_APPSELECT` 0x244) + **Quick Button** (exact recovery `ev.code` unconfirmed statically; candidate codes handled + logged) | Must map `KEY_POWER`, `KEY_APPSELECT`/`KEY_BACK`, Quick Button candidates (`KEY_WINK`/`KEY_HOMEPAGE`/`KEY_STEM_PRIMARY`), and touch. |
| **PMIC / Battery / Wireless Charge** | S2MPW03 / older WPC IC | **S2MPW05** (`s2mpw05-charger.ko`, `s2mpw05-fuelgauge.ko`, `sec-battery.ko`) + **CPS4019** wireless charger (`cps4019-charger.ko`) | All 4 power/wireless kernel modules are ALREADY loaded in stock recovery ramdisk; power supplies are `battery`, `s2mpw05-charger`, `s2mpw05-fuelgauge`, `wireless`, `wpc`. |
| **Kernel Security (DEFEX/UH)** | `setenforce 0` ineffective; `UH`/`RKP`/`KDP` on stock | `stock.config` has `CONFIG_SECURITY_SELINUX_DEVELOP=y`, `CONFIG_SECURITY_DEFEX=y` (+ `dpolicy` in recovery ramdisk), `CONFIG_UH=y`, `CONFIG_RKP=y`, `CONFIG_KDP=y` | **Critical risk**: Stock recovery kernel has `CONFIG_SECURITY_DEFEX=y`! Running unsigned custom root binaries in recovery must be assessed for DEFEX impact (see `RISKS.md` & `DECISIONS.md`). |
| **Root Method** | Magisk / DirtyFrag wireless root | **BakaSU** (KSU-based kernel root built from Samsung opensource `6.1.134`, preserving stock module cert `f2fcac75...`, disabling `UH`/`RKP`/`KDP`/`DEFEX`, custom AVB `SHA256_RSA4096`) | Proves unlocked BL boots custom-AVB-signed `boot.img` while preserving stock kernel module trust; does **NOT** prove `recovery.img` AVB/SVB acceptance without device testing. |
| **Binary Revision (eFuse)** | BL rev 1 → 2 (`R870XXS2...`) | **BL rev 3** (`L705FXXS3BZF4`, `SM-L705F_EUR_XX_EKEY4`) | Never flash older binary revision Samsung-signed images; never touch BL/PIT/Modem/TEE. |
