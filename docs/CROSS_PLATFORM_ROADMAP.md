# Cross-Platform Porting Roadmap: Pixel Watch & ColorOS Watch on SM-L705F (P3)

> **Scope Notice**: This document is a P3 pre-research plan. Cross-platform ROM porting is **explicitly excluded** from the P0/V0.9 Wi-Fi Recovery deliverable and begins only after V1.0 Recovery + P2 DSU one-shot rollback are verified on physical SM-L705F hardware.

---

## 1. Immutable Target Baseline (Preserve from SM-L705F)

Every cross-platform port MUST keep SM-L705F's hardware-coupled layers untouched:
- **Bootloader & Trust**: `sboot.bin`, `uh.bin`, `tzsw.img`, `tzar.img`, `harx.bin`, `keystorage.bin`, `PROJECTX2UL_USA_OPEN.pit`
- **Kernel & DTB/DTBO**: `6.1.134-android14-11` ARM64 GKI kernel (stock or BakaSU variant with stock module cert `f2fcac75...`), `dtb`, `dtbo`
- **Vendor / ODM / DLKMs**: `vendor.img`, `odm.img`, `vendor_dlkm.img`, `system_dlkm.img` (Mali GPU/EGL/Vulkan, Exynos `hwc3`, SCSC Wi-Fi/BT, `cps4019` WPC, `s2mpw05` PMIC, Zinitix ZTM730 touch, CS40L26 haptics, Airoha GNSS, TEEgris KeyMint V3, Shannon modem/eSIM)
- **Modem**: `modem.bin` (CP)

---

## 2. Target vs Donor Architecture Comparison Plan

| Layer | SM-L705F Target (`L705FXXS3BZF4`) | Pixel Watch Donor Research Plan (PW2 / PW3 / PW4) | ColorOS Watch Donor Research Plan (OPPO Watch X / X2 / Watch 4) |
|---|---|---|---|
| **Userspace CPU ABI** | **`armeabi-v7a` (32-bit only!)** | **CRITICAL CHECK**: Verify whether donor Wear OS 5/6 (`Android 14/15/16`) system is `armeabi-v7a` or `arm64-v8a`. If donor is 64-bit-only, in-process 32-bit vendor libs (EGL/Vulkan/Gralloc) CANNOT load directly into 64-bit `surfaceflinger`. | **CRITICAL CHECK**: Many Snapdragon W5 ColorOS Watch builds use `armeabi-v7a` (or hybrid 32/64) — verify exact ELF ABI via Colab pipeline before selecting donor. |
| **Android API / Wear OS** | Android 16 (API 36, Watch OS 16, board API `202504`) | Match closest Android API level (Wear OS 6 / Android 16 preferred to match `compatibility_matrix.202504.xml`). | Inspect donor API level (likely Android 13/14/15 Wear OS / Android-based ColorOS Watch); expect VINTF & Binder AIDL version gaps if API < 36. |
| **VINTF / HALs** | Modern AIDL (`composer3`, `health`, `wifi`, `bluetooth`, `sensors`, `vibrator`, `gnss`, `audio.core`, `keymint` V3, `google_clockwork.displayoffload2`, `google_clockwork.healthservices`) | High overlap on Google Clockwork AIDL interfaces (`displayoffload2`, `healthservices`, `ClockworkSystemUI`, `PrebuiltGmsCoreForClockworkWearable`). | Significant divergence: OPPO uses custom HeyTap / ColorOS health, dual-chip MCU bridge (BES2700/RT500) services that do NOT exist on Exynos W1000. |
| **Framework & SystemUI** | One UI 8 Watch (`ClockworkSystemUI` + Samsung overlays + `Sem*` framework APIs) | Stock Google Wear OS `ClockworkSystemUI`, Google Watch Faces, Fitbit/Wear Services (remove Pixel-specific co-processor/MCU dependencies). | ColorOS Watch SystemUI, OHealth bridge, HeyTap account & phone-pairing stack; requires stubbing/replacing Snapdragon+BES dual-engine IPC. |
| **SELinux & Linker NS** | Policy v30, `plat_sepolicy.cil` + `mapping` + `vendor_sepolicy.cil`, `linkerconfig` | Re-generate `plat`/`system_ext`/`product` CIL mappings against SM-L705F `202504` vendor CIL; verify no `neverallow` breaks. | Major SELinux policy reconciliation required for ColorOS custom domains and vendor HAL access. |
| **APEX & VNDK** | Android 16 APEXes (`com.android.*`), VNDK deprecated in favor of LL-NDK/AIDL | Must align APEXes with target kernel `6.1.134` BPF/uapi compatibility. | Must verify donor APEXes against kernel `6.1.134` (`netbpfload`, `adbd`, `art`). |

---

## 3. Per-Subsystem Bring-Up Risk Matrix

| Subsystem | Pixel Watch on SM-L705F | ColorOS Watch on SM-L705F |
|---|---|---|
| **Display & Touch (480×480)** | Medium (standard `composer3` AIDL + `ztm730` input) | Medium-High (DPI/round mask + dual-chip AOD expectations) |
| **Physical Buttons (Upper/Lower/Quick)** | Low-Medium (remap via `Generic.kl` / Wear stem keycodes) | Medium (remap crown/quick-button intents) |
| **Wi-Fi & Bluetooth** | Low-Medium (standard AIDL `wifi` + `bluetooth` HALs) | Medium (verify ColorOS BT companion stack vs stock AIDL) |
| **Audio & Vibration (CS40L26)** | Medium (AIDL `audio.core` + `vibrator` HAL) | Medium-High (custom ColorOS haptic/audio policy XMLs) |
| **Heart Rate / Sensors / GPS** | Medium-High (Samsung `semsensorservices` vs Google `healthservices` / `sensors-multihal`) | High (ColorOS expects MCU sensor offload; needs Android `sensors-multihal` bridge) |
| **AOD & Deep Sleep** | Medium-High (`vendor.google_clockwork.displayoffload2` already present on SM-L705F!) | High (ColorOS relies on BES co-processor for AOD/sleep) |
| **Battery & Charging** | Low-Medium (standard AIDL `health` HAL) | Medium (remove OPPO dual-chip battery reporting hooks) |
| **Phone Pairing & Wear Services** | Medium-High (Google Wear OS Companion / GMS attestation & KeyMint `Device is compromised` state) | High (HeyTap / OHealth pairing protocol + region checks) |
| **eSIM / Cellular (LTE)** | **Very High / Restricted**: Samsung `vendor.samsung.hardware.sehradio` + `euicc.wmservice` + TEEgris trustlets are tightly coupled to Samsung framework & carrier certs; expect Wi-Fi-only first! | **Very High / Restricted**: Incompatible RIL/eUICC stack; expect Wi-Fi-only first. |

---

## 4. Phased Execution Plan (Post-V1.0)
1. **Donor Acquisition & Static Audit**: Run the same Colab deep-analysis pipeline (`01..10_*.csv`) on candidate Pixel Watch (matching 32-bit `armeabi-v7a` + Android 15/16 if available) and ColorOS Watch firmware images.
2. **Automated Diff Matrix**: Diff `09_vintf_hal.csv`, `09_elf.csv` (ABI check FIRST!), `09_selinux.csv`, and `09_build_properties.csv` against SM-L705F.
3. **DSU-Only Prototyping**: Assemble candidate `system`+`product`+`system_ext` images and test strictly via one-shot DSU (`gsi_tool enable -s`) with V1.0 Wi-Fi Recovery as the recovery & log-capture channel.
