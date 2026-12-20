# SM-L705F (`projectx2ul`) System & Recovery Architecture

> All facts below are derived directly from static analysis of `SAMFW.COM_SM-L705F_TGY_L705FXXS3BZF4_fac.zip` (SHA256: `45dc45a1c9eb72338d340ebba04212a5fb03c31483d1483d0cf685a5df6f9a08`), unpacked stock images, and decompiled DTB/DTBO. Items not yet verified on real hardware are explicitly marked **[Pending Device Verification]**.

---

## 1. Firmware Container & PIT Layout

Source archive contains 4 Odin packages:
- **BL** (`BL_L705FXXS3BZF4_QB111284714_REV00_user_low_ship_MULTI_CERT.tar.md5`): `sboot.bin`, `harx.bin`, `uh.bin`, `tzsw.img`, `tzar.img`, `ldfw.img`, `keystorage.bin`, `up_param.bin`, `vbmeta.img` (all `.lz4`). **DO NOT MODIFY.**
- **AP** (`AP_L705FXXS3BZF4_QB111284714_REV00_user_low_ship_MULTI_CERT_meta_WATCH_OS16.tar.md5`): `boot.img`, `init_boot.img`, `vendor_boot.img`, `recovery.img`, `dtbo.img`, `vbmeta.img`, `vbmeta_system.img`, `misc.bin`, `super.img` (sparse → 6,123,683,840 B raw), `userdata.img` (sparse → 17,179,869,184 B raw), `meta-data/fota.zip`.
- **CP** (`CP_L705FXXS3BZF4_CP35056618_QB111284714_REV00_user_low_ship_MULTI_CERT.tar.md5`): `modem.bin.lz4`. **DO NOT MODIFY.**
- **CSC** (`CSC_OLB_L705FOLB3BZF4_QB111284720_REV00_user_low_ship_MULTI_CERT.tar.md5`): `PROJECTX2UL_USA_OPEN.pit` (42 PIT entries), `prism.img`, `optics.img`, `cache.img`, `omr.img`, `meta-data/fota.zip`.

### Key PIT Partitions (`PROJECTX2UL_USA_OPEN.pit`, 512 B blocks)

| PIT ID | Partition | Image File | Start Block | Block Count | Exact Capacity | Notes |
|---:|---|---|---:|---:|---:|---|
| 18 | `BOOT` | `boot.img` | 428,032 | 131,072 | **64 MiB** (67,108,864 B) | Boot v4, GKI kernel only (`ramdisk=0`) |
| 19 | `INIT_BOOT` | `init_boot.img` | 559,104 | 32,768 | **16 MiB** (16,777,216 B) | Boot v4, generic ramdisk (36 entries) |
| 20 | `VENDOR_BOOT` | `vendor_boot.img` | 591,872 | 131,072 | **64 MiB** (67,108,864 B) | Vendor Boot v4, 2 vendor ramdisks + DTB + bootconfig |
| 21 | **`RECOVERY`** | **`recovery.img`** | 722,944 | 229,376 | **112 MiB** (117,440,512 B) | **Dedicated Boot v2 standalone recovery** |
| 22 | `DTBO` | `dtbo.img` | 952,320 | 16,384 | **8 MiB** (8,388,608 B) | 7 DTBO overlays (`PROJECTX2UL_USA_OPEN`) |
| 23 | `RADIO` | `modem.bin` | 968,704 | 102,400 | **50 MiB** | Modem (untouched) |
| 25 | `VBMETA` | `vbmeta.img` | 1,072,128 | 1,024 | **512 KiB** | Top-level AVB metadata |
| 26 | `VBMETA_SYSTEM` | `vbmeta_system.img` | 1,073,152 | 1,024 | **512 KiB** | Dynamic partition AVB hashtrees |
| 27 | `METADATA` | `metadata.img` | 1,074,176 | 65,536 | **32 MiB** | ext4, FBE metadata encryption keys |
| 31 | `SUPER` | `super.img` | 1,402,880 | 11,960,320 | **5,840 MiB** (6,123,683,840 B) | Dynamic logical partitions (`group_basic` max 5,836 MiB) |
| 34 | `CACHE` | `cache.img` | 14,428,160 | 409,600 | **200 MiB** | ext4; safe non-encrypted store for recovery configs |
| 37 | `USERDATA` | `userdata.img` | 14,888,960 | remaining | remaining eMMC | f2fs + `inlinecrypt` FBE (`aes-256-xts:aes-256-cts:v2`) |

---

## 2. Boot & Recovery Image Structures

### Normal Boot Chain (Android 16 GKI 6.1)
1. **`boot.img`** (Boot Header v4, page_size 4096, header_size 1584, `os_version=0x200001a7` = Android 16 / SPL 2026-07):
   - Uncompressed ARM64 Linux kernel `Image` (`6.1.134-android14-11`, 37,702,144 B, magic `4d5a40fa`, SHA256 `e1e515a99330340a379cf4fccc67c6aa48cef2052e88300c3ac80119c773b75f`).
   - No ramdisk (`ramdisk_size=0`), no GKI signature (`sig_size=0`).
   - Samsung 800 B SVB tail (`SEANDROIDENFORCE` + `SignerVer03` + `L705FXXS3BZF4`) at offset `37,707,776` (4K-aligned).
   - AVB VBMeta (`2112 B` at `37,711,872`) + `AVBf` footer (`64 B` at EOF).
2. **`init_boot.img`** (Boot Header v4, page_size 4096):
   - LZ4-legacy ramdisk (2,929,185 B) holding `/init`, `getprop`, `setprop`, `snapuserd.rc`, `system/etc/ramdisk/build.prop`.
3. **`vendor_boot.img`** (Vendor Boot Header v4, page_size 4096):
   - Cmdline: `" bootconfig"`.
   - Bootconfig (56 B): `buildtime_bootconfig=enable\nandroidboot.serialconsole=0\n`.
   - 2 vendor ramdisks: `type=1` (platform: `fstab.s5e5535`, `first_stage_ramdisk/fstab.s5e5535`) and `type=3` (dlkm: early boot `.ko` modules).
   - DTB (`119,904 B`) — byte-identical to `recovery.img` DTB.

### Dedicated Recovery Partition (`recovery.img`)
SM-L705F uses a **dedicated, completely self-contained Boot Header v2 `recovery.img`** (`117,440,512 B` = 112 MiB):

| Field / Section | Offset (Hex) | Size (Bytes) | Details |
|---|---:|---:|---|
| Boot Header v2 | `0x00000000` | 1,660 (padded to 2,048) | `page_size=2048`, `header_version=2`, `board="SRPXC18C003"`, `os_version=0x200001a7` |
| Cmdline | — | — | `bootconfig buildtime_bootconfig=enable androidboot.serialconsole=0 loop.max_part=7` |
| `kernel` | `0x00000800` | 37,702,144 | Byte-identical to stock `boot.img` uncompressed ARM64 `6.1.134-android14-11` |
| `ramdisk` | `0x023f5800` | 31,189,895 | LZ4-legacy (`02 21 4c 18`) compressed `newc` cpio (`67,932,160 B` uncompressed, 206 `.ko` modules, `sepolicy`, `dpolicy`, `wirelessd`, `adbd`, `mf_supplicant`, `hostapd`, `dhcp`, `dhcpd`, `charger`) |
| `recovery_dtbo` | `0x041b4800` | 653,780 | 7-entry DTBO table (`0xd7b7ab1e`), byte-identical to `dtbo.img` payload |
| `dtb` | `0x04254800` | 119,904 | Main `s5e5535` FDT (`0xd00dfeed`), byte-identical to `vendor_boot.img` DTB |
| Samsung SVB Tail | `0x04272000` | 800 | `SEANDROIDENFORCE` + `SignerVer03` (`111284714R`, `L705FXXS3BZF4`, `SM-L705F_EUR_XX_EKEY4`, `recovery.img`) |
| Zero pad + AVB VBMeta | `0x04273000` | 2,112 | `SHA256_RSA4096`, Hash descriptor (`orig_sz=69,673,760`) |
| Free Headroom | `0x04273840` | ~47,763,328 (~45.5 MiB) | Zero-padded to 112 MiB partition boundary |
| `AVBf` Footer | `0x06ffffc0` | 64 | `AVBf` v1.0 pointing to `vb_off=69,677,056`, `vb_sz=2,112` |

### Dynamic Partitions (`super.img`, `group_basic` max = 6,119,489,536 B / 5,836.0 MiB)

| Logical Partition | Filesystem | Allocated Size | AVB Verified |
|---|---|---:|---|
| `system` | EROFS (fstab also allows f2fs/ext4) | 4,404,404,224 B (4,200.4 MiB) | Yes (`vbmeta`, `vbmeta_system`) |
| `product` | EROFS | 595,021,824 B (567.5 MiB) | Yes |
| `vendor` | EROFS | 174,596,096 B (166.5 MiB) | Yes |
| `system_ext` | EROFS | 116,215,808 B (110.8 MiB) | Yes |
| `system_dlkm` | EROFS (fstab allows f2fs/ext4) | 12,214,272 B (11.6 MiB) | Yes |
| `vendor_dlkm` | EROFS | 11,735,040 B (11.2 MiB) | Yes |
| `odm` | EROFS | 1,691,648 B (1.6 MiB) | Yes |
| **Total Allocated** | — | **5,315,878,912 B (5,069.6 MiB)** | **~766.4 MiB free in `group_basic`** |

---

## 3. GW-Advanced Wi-Fi Recovery Architecture (SM-L705F)

```mermaid
flowchart LR
    Boot["SBOOT -> recovery.img<br/>(Stock 6.1.134 Kernel + DTB/DTBO)"] --> Init["/system/bin/init"]
    Init --> WLBT["init.recovery.s5e5535.wlbt.rc<br/>insmod rfkill, cfg80211, scsc_wlan"]
    Init --> StockRec["service recovery<br/>(checks ro.boot.wirelessd & BCB)"]
    Init --> GWBoot["service gw_wifiadb<br/>(/system/bin/gw_wifiadb.sh)"]
    GWBoot --> CheckWD{"Wireless Download active?<br/>(ro.boot.wirelessd / wirelessd PID / BCB)"}
    CheckWD -- "YES" --> YieldWD["Exit 0 immediately<br/>Stock wirelessd keeps wlan0 + screen<br/>(NetOdin / Brokkr 100% preserved)"]
    CheckWD -- "NO (Normal Recovery)" --> TakeOver["Stop stock recovery UI<br/>Start gw_powerd + gw_ui"]
    TakeOver --> NetMgr["Wi-Fi Manager<br/>1) /cache/gw-recovery/wpa.conf (STA + DHCP + DNS)<br/>2) Fallback WPA2-PSK AP (GWULTRA-REC-XXXX)"]
    NetMgr --> ADBMgr["Authenticated Wi-Fi ADB<br/>(ro.adb.secure=1 default; key from /cache or /adb_keys;<br/>explicit temporary open-AP override only if user-configured)"]
    TakeOver --> PowerMon["Battery & Thermal Monitor<br/>(/sys/class/power_supply/{battery,wireless,wpc,s2mpw05-*})"]
    TakeOver --> UI["480x480 Round-Screen UI (gw_ui)<br/>DRM /dev/dri/card0 -> fbdev fallback<br/>Upper/Lower/Quick keys + Touch + Idle Blank"]
    UI -- "Menu: Stock Recovery" --> RestoreStock["Release display -> ctl.start recovery"]
    UI -- "Menu: Wireless Download" --> RebootWD["sys.powerctl=reboot,download / BCB"]
```

### Design Pillars
1. **Zero Kernel/DTB/DTBO Modification**: Byte-for-byte stock `kernel`, `dtb`, and `recovery_dtbo` are preserved in every build.
2. **Stock Driver & Binary Reuse**: Uses stock `scsc_wlan.ko` + `mx140` firmware, `cps4019-charger.ko`, `s2mpw05-*.ko`, `sec-battery.ko`, `exynos-drm.ko`, `zinitix_ts_ztm730.ko`, `mf_supplicant`, `mf_cli`, `hostapd`, `dhcp`, `dhcpd`, `adbd`, `recovery`, and `wirelessd`.
3. **Three Independent Recovery Paths**:
   - **Path A (GW-Advanced Wi-Fi Recovery)**: Normal recovery boot → `gw_wifiadb.sh` + `gw_powerd.sh` + `gw_ui` (with ADB over Wi-Fi, battery/charging telemetry, safe menus).
   - **Path B (Stock Samsung Recovery)**: Menu entry `"Stock Recovery"` stops `gw_ui`, releases DRM/fbdev master, and restarts stock `/system/bin/recovery` cleanly.
   - **Path C (Stock Wireless Download / NetOdin)**: Triggered via bootloader key combo (`ro.boot.wirelessd=1`/`2`) or `misc` BCB; `gw_wifiadb.sh` detects this BEFORE touching `wlan0`, `recovery`, or the display, and exits immediately with zero interference.
4. **Decoupled Core Services**: Wi-Fi, ADB, and battery monitoring run independently of `gw_ui`. Even if display/input init fails on first hardware test, Wi-Fi ADB and log capture remain operational.
5. **Security-First Wireless ADB**:
   - Default policy enforces **ADB public-key authentication** (`ro.adb.secure=1` + authorized keys loaded from `/cache/gw-recovery/adb_keys` or `/adb_keys`).
   - Unauthenticated ADB is NEVER enabled on untrusted LANs by default; an explicit opt-in flag file (`/cache/gw-recovery/allow_ap_only_unauth`) is required only on the watch's own WPA2-PSK hotspot if no key has been provisioned yet, and is clearly flagged on-screen.
6. **Offline SELinux Patching**: Native host C tool (`tools/sepolicy_patch.c` linked with `libsepol`) patches binary policy v30 offline, adding minimal domain transition/entrypoint rules for `gw_wifiadb` / `gw_ui` / `gw_powerd` and documenting exact rule deltas (no global `setenforce 0`).
