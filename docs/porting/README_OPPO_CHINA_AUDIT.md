# OPPO Watch China Domestic (ColorOS Watch) Firmware & Porting Audit

> **Verdict**: China domestic OPPO Watch (`OWW261` Watch X3 / `OWW251` Watch X2 / `OWW231` Watch X / `OWW211/212` Watch 3) **CANNOT** boot via DSU on Samsung Galaxy Watch Ultra (`SM-L705F`, Android 16 / API 36 / `board_api_level=202504`).

## 1. Live OPPO CN OTA API Verification

We implemented OPPO's current CN OTA v3 protocol (`component-otapc-cn.allawntech.com/update/v3`, RSA-OAEP + AES-CTR v2 key negotiation) and ran a live control test:

| Target Model | Region / Endpoint | Payload Tested | Live Server Response |
|---|---|---|---|
| `PKB110` (Control: OPPO Find X8 CN phone) | CN (`component-otapc-cn.allawntech.com/update/v3`) | `PKB110_11.A.01_0001_202401010000` | **HTTP 200 OK** — returned valid signed ColorOS OTA download URL (proving our client + encryption + headers are 100% valid) |
| `OWW251` (OPPO Watch X2 China) | CN (`component-otapc-cn.allawntech.com/update/v3`) | `OWW251_11.A.87_0870_202503180024` | `ERR 2004: artifactV1Result is empty` |
| `OWW231` (OPPO Watch X China) | CN (`component-otapc-cn.allawntech.com/update/v3`) | `OWW231_11.A.221_2210_202610092014` | `ERR 2004: artifactV1Result is empty` |
| `OWW221` / `OWW212` (OPPO Watch 4 Pro / 3 Pro China) | CN (`component-otapc-cn.allawntech.com/update/v3`) | Official CN versions | `ERR 2004: artifactV1Result is empty` |

**Conclusion on Acquisition**: OPPO serves China domestic watch OTAs through the HeyTap Health (`欢太健康`) / IoT watch update pipeline rather than the public phone OTA server. Third-party `.ofp` factory dumps (`onfix.cn`, `firmware.mrauthtool.com`, `smgroupmaster.com`) are paywalled/login-gated and require authorized OPPO EDL/decrypt tooling.

## 2. Hard Architectural Incompatibility (Verified From Real China Watch Dumps)

Inspection of real China OPPO Watch device trees & firmware properties (`Stvev25/OWW261-TWRP`, `Stvev25/OWW251-TWRP`, `Stvev25/OWW231-TWRP`) proves:

1. **5-Version Android / Treble ABI Chasm**:
   - **China ColorOS Watch (`OWW261` X3, `OWW251` X2, `OWW231` X)**: Built on **Android 11 (`SDK 30`, `RKQ1.220916.001`, `VNDK 30`)** with legacy HIDL HALs.
   - **Galaxy Watch Ultra (`SM-L705F` `L705FXXS3BZF4`)**: **Android 16 (`SDK 36`, `board_api_level=202504`, Linux 6.1.134)** with AIDL-only vendor HALs (`graphics.composer3@4`, `health@4`, `sensors@3`, `wifi@3`).
   - Android 11 `system`/`product` lacks `202504.cil` SEPolicy mapping, lacks AIDL v3/v4 framework clients, and cannot link or pass VINTF/SELinux against `SM-L705F` `vendor`.
2. **BES RTOS Dual-Chip MCU Dependency**:
   - ColorOS Watch China offloads watchfaces, Always-On Display, notifications, health sensors, and low-power mode to a proprietary **BES2700/BES2800 RTOS MCU** (`ro.oplus.mcutype=bes`, `vendor-oplus-hardware-transfer@1.0`, `oplus_bes_wlan_diag`, `oppo_mcu_diag`). Exynos W1000 (`s5e5535`) has no BES MCU hardware or IPC bus.

## 3. Global Wear OS Reference File (`global-wearos-ref/`)

The file archived under `global-wearos-ref/OPLUS_OPWWE251_OWWE251_11_A.127_FullOTA_9b8e40f5.zip` (SHA-256 `f53546cceabcdbf3b9d47bd33d048a75b419fcad1be999c8e79467a406854913`) is the **Global Wear OS 5.0 (Android 14 / SDK 34)** build for OPPO Watch X2 / OnePlus Watch 3 (`OPWWE251`/`OWWE251`). It is **NOT** China domestic ColorOS Watch and also lacks `202504.cil` (`plat_sepolicy_vers=202404`); it is preserved strictly for architectural reference.

## 4. Recommended Alternative for China Domestic Ecosystem on Galaxy Watch Ultra

Use our pre-adapted **China Domestic Galaxy Watch Ultra (`SM-L7050` CHC, `L7050ZCS3BZF4`) One-Shot EROFS DSU** (`gw-advanced/donors/samsung-l7050-chc/preadapt-dsu-v0.1/`), which natively matches `SM-L705F`'s Android 16 / API 36 / `202504` / Exynos W1000 stack and includes China headless Wear OS (no VPN activation), Baidu Map/Location, Alipay Watch, Bixby CN, Ximalaya, and Codoon.
