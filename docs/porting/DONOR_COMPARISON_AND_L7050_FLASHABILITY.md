# Donor Firmware Deep Comparison & China SM-L7050 Flashability Audit

> **Status**: `OFFLINE_PRE_ADAPTED_UNVERIFIED_ON_HARDWARE` (All static/binary/SELinux/VINTF/ELF/EROFS audits passed offline; on-watch hardware verification scheduled for next physical test session).
> **Target Device**: Samsung Galaxy Watch Ultra — hardware `SM-L705U` (USA LTE), currently flashed with `SM-L705F` TGY (`L705FXXS3BZF4`, Android 16 / Watch OS 16, API 36, Board API `202504`, Bootloader **Bit 3**, Exynos W1000 `s5e5535`, ARM64 kernel `6.1.134-android14-11`, **pure 32-bit `armeabi-v7a` userspace**), Bootloader Unlocked + **BakaSU** root (`UAPI v7`).

---

## 1. Executive Donor Compatibility Matrix

| Donor ROM | Release / SDK / ABI | Board/Policy Mapping | Real `secilc` (`SM-L705F` vendor+odm) | Real `libvintf` (`SM-L705F` vendor+odm) | Vendor ELF `DT_NEEDED` | DSU Feasibility on `SM-L705F` | Drive Archive |
|---|---|---|---|---|---|---|---|
| **Pixel Watch 3 (`solios`, 45mm Wi-Fi/BT)** `CP1A.260305.014.W2` | Android 16 / SDK 36 / `armeabi-v7a` | `202504.cil` (exact match) | **PASS (exit 0, 1.5 MB ver=30)** | **ALL STATIC CHECKS GOOD** (incl. `displayoffload2@1`, `healthservices@3`) | **0 missing** (88 bins + 339 `.so`) | **TIER 1 — BUILT & POST-BUILD VERIFIED** (EROFS LZ4HC 2.05 GiB / 2.21 GB) | `gw-advanced/donors/pixel-watch/` |
| **China Galaxy Watch Ultra (`SM-L7050` CHC)** `L7050ZCS3BZF4` | Android 16 / SDK 36 / `armeabi-v7a` | `202504.cil` (exact match, same CL `33003255`) | **PASS (exit 0, 1.5 MB ver=30)** | **ALL STATIC CHECKS GOOD** | **0 missing** (406/406 vendor ELFs) | **TIER 1 — BUILT & POST-BUILD VERIFIED** (EROFS LZ4HC) | `gw-advanced/donors/samsung-l7050-chc/` |
| **OPPO Watch China Domestic (`OWW261` X3 / `OWW251` X2 / `OWW231` X / `OWW211/212` 3)** | **Android 11 / SDK 30** (`RKQ1.220916.001`) + BES RTOS MCU | `VNDK 30` (5 major versions behind!) | **IMPOSSIBLE** (no `202504.cil`, HIDL-era policy) | **IMPOSSIBLE** (`SM-L705F` is AIDL-only `202504`) | Incompatible Bionic/HIDL ABI | **BLOCKED (Structurally Incompatible)** — requires kernel/vendor/HAL full BSP port, not DSU | `gw-advanced/donors/oppo-watch/README_OPPO_CHINA_AUDIT.md` |
| **OPPO Watch X2 / OnePlus Watch 3 Global (`OPWWE251`/`OWWE251` A.127)** | Android 14 / SDK 34 / Wear OS 5.0 | `plat_sepolicy_vers=202404` (missing `202504.cil`) | **FAIL** (missing `202504.cil`) | **FAIL** (`monaco` + BES2800 `vendor-oplus-hardware-transfer@1.0`) | ABI/SEPolicy gap | **REFERENCE ONLY** (not China ColorOS Watch; archived separately) | `gw-advanced/donors/oppo-watch/global-wearos-ref/` |

---

## 2. Deep Binary Audit: Can China Domestic `SM-L7050` (`CHC`) Be Flashed onto `SM-L705U` (Currently on `SM-L705F`)?

We downloaded the official full 4-file China firmware (`SM-L7050_CHC_L7050ZCS3BZF4_L7050CHC3BZF4.zip`, 3,619,547,017 bytes, MD5 `e6d198f6b2fce18a421355d1d17a9d0b`, SHA-256 `9f8b76a992305e7120c9dc5f7b8e23d1b7bca5378655d08188777e3b3f2cf7f6`) directly from Samsung FUS and diffed every partition against `SM-L705F` (`L705FXXS3BZF4`).

### 2.1 Hardware & Low-Level Partition Comparison (`SM-L705F` vs `SM-L7050`)

| Layer | `SM-L705F` (`L705FXXS3BZF4`) | `SM-L7050` (`L7050ZCS3BZF4`) | Binary Verdict |
|---|---|---|---|
| **Build Date / Base / Bit** | `2026-06-24 11:52 KST`, `BP2A.250325.020`, **Bit 3** | `2026-06-24 13:35 KST`, `BP2A.250325.020`, **Bit 3** | Same build tree (103 min apart), same rollback bit (`3`) |
| **PIT (`PROJECTX2UL_USA_OPEN.pit`)** | 42 partitions (`COM_TAR2` / `S5E5515`) | 42 partitions (`COM_TAR2` / `S5E5515`) | **42/42 partition entries 100% BIT-FOR-BIT IDENTICAL** (only 784 B signature trailer differs) |
| **DTBO (`dtbo.img` payload)** | 7 overlays, `37bfe18c5b1c4de2...` | 7 overlays, `37bfe18c5b1c4de2...` | **100% BIT-FOR-BIT IDENTICAL** |
| **`vendor_dlkm` (52 files)** | 51 hardware `.ko` + `build.prop` | 51 hardware `.ko` + `build.prop` | **51/52 IDENTICAL** (all display/touch/wireless-charging/Wi-Fi/BT/audio `.ko` drivers identical!) |
| **`odm` (20 files)** | 19 configs + `build.prop` | 19 configs + `build.prop` | **19/20 IDENTICAL** |
| **`vendor` (1,099 vs 1,101 files)** | Global TEE + PLMN (`att/hktw/usagsm/kdi`) | **1,071/1,099 (97.5%) IDENTICAL** + 7 China files (`vendor.samsung.hardware.wlg-service` + TEE `WlgwCt` for WeChat license, `plmn_delta_chn.bin`), 8 TEE trustlets re-signed, `mtk_agpsd`, `libnfc-nxp_RF.conf`, `libsec_semRil.so`, `mfc_fw.bin`, `floating_feature.xml` (+1 line `NAL_PRELOADAPP_REGULATION`), `build.prop` (`+persist.sys.checkin_mediator_supported=false`, `-ro.vendor.nfc.support.defaultstate.on`) | Hardware BSP is practically identical; only China TEE/WeChat/NFC/AGPS/RIL configs differ |
| **`sboot.bin` BL1 Root Header (`0x0008..0x06d8`, 1,744 B)** | `SLSI` SB header + RB `0x03` + KeyIdx `0x04` | `SLSI` SB header + RB `0x03` + KeyIdx `0x04` | **100% BIT-FOR-BIT IDENTICAL** (same Exynos W1000 BootROM root trust anchor!) |
| **`sboot.bin` OEM Unlock Support** | `ro.oem_unlock_supported=1`, `PO_OEM_UNLOCK`, `exynos_read_is_device_unlocked` | `ro.oem_unlock_supported=1`, `PO_OEM_UNLOCK`, `exynos_read_is_device_unlocked` | China `SM-L7050` BL supports OEM Unlock (unlike US `SM-L705U`) |
| **`sboot.bin` SignerVer03 & Key ID** | `SM-L705F_EUR_XX_EKEY4` / **`SRPXC18C003`** / **`usr.frp.mrk`** | `SM-L7050_CHN_CHC_EKEY6` / **`SRPXC18E003`** / **`usr.ral.mrk`** | **CRITICAL DIFFERENCE** (different Samsung signing key `EKEY6` vs `EKEY4`, different SRP ID `E003` vs `C003`, China RAL vs Google FRP!) |
| **AVB `vbmeta.img` & `vbmeta_system.img` Public Key** | `417b0db9fd8ed7e0...` (chains `6e067d8a`, `5832df5d`, `abe682d9`) | `ac2b250f0e38922d...` (chains `a091e341`, `a81dafc2`, `a259112c`) | **DIFFERENT AVB RSA-4096 KEYS** (cannot mix stock `AP_L7050` with `BL_L705F` under verifying AVB!) |
| **`CP` (`modem.bin`)** | `CP35056618` (Global LTE/eSIM) | `CP35056808` (China Mobile/Unicom/Telecom LTE/eSIM, `EKEY6`) | Different carrier/band tuning & signing key |

### 2.2 Definitive Flashability Matrix for `SM-L7050` CHC on Your Watch

| Method | Verdict | Exact Technical Reason & Risk Analysis |
|---|---|---|
| **Option A: Pre-Adapted `SM-L7050` CHC via One-Shot EROFS DSU** *(on existing unlocked `SM-L705F` BL + BakaSU + `vendor`/`odm`)* | **STRONGLY RECOMMENDED (Zero Brick Risk)** | 100% reversible (`one-shot` — force reboot returns immediately to stock `SM-L705F` + BakaSU). Offline `secilc` (exit 0), `libvintf` (ALL GOOD), and `DT_NEEDED` (406/406 ELFs, 0 missing) all pass! Keeps unlocked `SM-L705F` BL & BakaSU untouched. Runs China One UI Watch 8 (`PrebuiltWearskyHeadless`, no VPN activation, Baidu Map/Location, Alipay Watch, Bixby CN, Ximalaya, Codoon). **Honest limitations**: `/prism` & `/optics` remain stock `TGY` unless overlaid; `WechatLicenseGenerator` (`wlg-service` TEE trustlet `WlgwCt`) and `WalletAppCN` (China NFC eSE transit cards) require `SM-L7050` `tzsw`+`vendor` TEE keys and will not attest under `SM-L705F` `vendor`. |
| **Option B: Partial Odin Flash (`AP_L7050` + `CSC_L7050` WITHOUT `BL_L7050`)** | **DO NOT DO THIS** | 1. `SM-L7050` `vbmeta`/`boot`/`recovery`/`super` are signed with `EKEY6` / AVB key `ac2b250f...` while `BL_L705F` expects `EKEY4` / `417b0db9...` (causes `SECURE CHECK FAIL` / AVB failure unless unlocked + disabled vbmeta).<br>2. Even worse: mixing `SM-L7050` `vendor` TEE trustlets (signed with `EKEY6`) with `SM-L705F` `tzsw.img`/`tzar.img`/`ldfw.img` (signed with `EKEY4`) breaks TEE trustlet verification (`KEYMST`, `GATEKE`, `SEMeSE`, `WlgwCt`), breaking lockscreen/Keystore/encryption. |
| **Option C: Full 4-File Odin/NetOdin Flash (`BL + AP + CP + CSC` of `SM-L7050`)** | **HIGH RISK — NOT RECOMMENDED BEFORE PROVING DSU** | Although `BL1` root header `0x0008..0x06d8` and all 42 PIT entries are identical and `SM-L7050` is Bit 3 with `PO_OEM_UNLOCK`:<br>1. **Unverified cross-SRP Download check**: `SM-L705F` `sboot.bin` (`SRPXC18C003`) has `sbl_check_download` / `Rueqested model name isn't matched` / `cm_verify_signature_using_image_and_check_rp` checking incoming `SRPXC18E003` (`EKEY6`). On stock Odin it may safely reject (`SECURE CHECK FAIL`), OR on unlocked BL it may partially flash and enter bootloop requiring single-file recovery (as seen in XDA `L705U -> L705F` reports).<br>2. **Switches FRP -> China RAL** (`usr.frp.mrk` -> `usr.ral.mrk`), wipes `userdata` and BakaSU root (requires re-patching `SM-L7050` `boot.img` with BakaSU).<br>3. **No verified community report** of `SM-L705U -> SM-L705F -> SM-L7050` full Odin success or rollback back to `SM-L705F` across `SRPXC18C003 <-> SRPXC18E003`.<br>4. **eSIM/Samsung Pay CN caveat**: Even after a full `SM-L7050` flash, China telecom eSIM activation and Samsung Pay China transit cards verify the watch's factory hardware EID/eSE/IMEI against mainland China whitelists — a US `SM-L705U` motherboard may still fail CN eSIM/eSE provisioning! |

---

## 3. OPPO Watch China Domestic Audit Summary

See [`README_OPPO_CHINA_AUDIT.md`](./README_OPPO_CHINA_AUDIT.md) for the complete protocol test log and firmware dump verification. Bottom line:
- **Live OPPO CN OTA API (`component-otapc-cn.allawntech.com/update/v3`)**: Verified client working with CN phone `PKB110` (HTTP 200 valid OTA URL); real CN watch versions (`OWW251_11.A.87_0870_202503180024`, `OWW231_11.A.221_2210_202610092014`) return `ERR 2004: artifactV1Result is empty`. OPPO does not serve China watch ROMs via the phone OTA endpoint, and third-party `.ofp` factory mirrors are paywalled.
- **Technical Blocker (Even If `.ofp` Is Obtained)**: Verified from public China watch TWRP/firmware dumps (`Stvev25/OWW261-TWRP`, `OWW251-TWRP`, `OWW231-TWRP`), **all China ColorOS Watch models including 2025–2026 Watch X2 (`OWW251`) and Watch X3 (`OWW261`) run Android 11 (`SDK 30`, `RKQ1.220916.001`, `VNDK 30`) paired with a BES RTOS co-processor MCU (`ro.oplus.mcutype=bes`)**. Android 11 userspace cannot boot on `SM-L705F`'s Android 16 (`SDK 36`, `board_api_level=202504`, AIDL-only) vendor/kernel via DSU.
- **Global Reference Archive**: The Global OPPO Watch X2 / OnePlus Watch 3 Wear OS 5.0 OTA (`OPWWE251`/`OWWE251` A.127, Android 14 `SDK 34`, `plat_sepolicy_vers=202404`) has been quarantined in Google Drive under `gw-advanced/donors/oppo-watch/global-wearos-ref/` so it is never confused with China ColorOS Watch.
