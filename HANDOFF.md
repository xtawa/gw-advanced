# GW-Advanced Session Handoff Guide

> Resume work losslessly in any new session or model by reading these persisted files instead of re-scanning `upstream/` or raw firmware dumps.

## 1. Minimum Context Set (Read First)
1. [`PROJECT_INDEX.md`](PROJECT_INDEX.md) — Reference repos, reuse matrix, GW4 vs Watch Ultra / W920 vs W1000 diffs.
2. [`ARCHITECTURE.md`](ARCHITECTURE.md) — SM-L705F PIT, Boot v4 / Recovery v2 layout, dynamic partitions, recovery design.
3. [`FINDINGS.md`](FINDINGS.md) — Static firmware evidence & BakaSU root boot comparison.
4. [`DECISIONS.md`](DECISIONS.md) — Key ADRs.
5. [`TASKS.md`](TASKS.md), [`TEST_RESULTS.md`](TEST_RESULTS.md), [`RISKS.md`](RISKS.md).
6. [`docs/recovery/v0.9-rc3/DRIVE_ARTIFACTS.md`](docs/recovery/v0.9-rc3/DRIVE_ARTIFACTS.md) & [`docs/recovery/v0.9-rc3/DIFF_REPORT.md`](docs/recovery/v0.9-rc3/DIFF_REPORT.md).
7. [`docs/NATIVE_WEAROS_PORTING_PIPELINE.md`](docs/NATIVE_WEAROS_PORTING_PIPELINE.md) — End-to-end Native Wear OS (Pixel Watch) porting architecture & stage gates.
8. [`docs/porting/DONOR_COMPARISON_AND_L7050_FLASHABILITY.md`](docs/porting/DONOR_COMPARISON_AND_L7050_FLASHABILITY.md) — Multi-donor audit (Pixel Watch 3, China `SM-L7050` CHC Odin vs DSU flashability, OPPO Watch China ColorOS Watch).
9. [`docs/porting/PW3_DSU_PREADAPT_V0.1.md`](docs/porting/PW3_DSU_PREADAPT_V0.1.md) & [`docs/porting/L7050_CHC_DSU_PREADAPT_V0.1.md`](docs/porting/L7050_CHC_DSU_PREADAPT_V0.1.md) — Pre-adapted EROFS DSU bundles & physical test runbooks.

## 2. Current Milestone State
- **Wi-Fi Recovery `v0.9-rc3` + Stock Rollback AP (`feat/sm-l705f-wifi-recovery`)**: **COMPLETE (Offline-Verified, Pro-Approved)**; ready for on-watch `dd` testing.
- **Multi-Donor EROFS DSU Pre-Adaptation `v0.1` (`feat/sm-l705f-dsu-preadapt`)**: **COMPLETE (Offline-Verified, Pro-Reaudited)**:
  - **Pixel Watch 3 (`solios` Android 16 `CP1A.260305.014.W2`) EROFS DSU v0.1**: Built (`2.05 GiB`, `erofs-utils 1.8.9`, LZ4HC), post-build `fsck.erofs --extract` (1.8.9 & 1.7.1), Android 16 `secilc` (exit 0), `libvintf` (ALL STATIC CHECKS GOOD), and stock Samsung `/cache`/`/efs`/`/prism`/`/optics`/`/omr` labels verified.
  - **China Galaxy Watch Ultra (`SM-L7050` CHC `L7050ZCS3BZF4`) EROFS DSU v0.1 + Odin Flashability Audit**: Built (`3.02 GiB`, `erofs-utils 1.8.9`, LZ4HC), post-build `fsck.erofs --extract` (1.8.9 & 1.7.1), `secilc` (exit 0), `libvintf` (ALL STATIC CHECKS GOOD), 406/406 vendor ELFs (0 missing `DT_NEEDED`). Direct full Odin cross-flash (`BL_L7050` `EKEY6`/`SRPXC18E003`/`usr.ral.mrk`) is NOT recommended vs safe one-shot DSU.
  - **OPPO Watch China Domestic (`OWW261`/`OWW251`/`OWW231`)**: Audited & documented as structurally incompatible with DSU (Android 11 / SDK 30 + BES RTOS MCU; CN watch OTA absent on phone OTA server, `.ofp` paywalled); Global Wear OS 5.0 (`OPWWE251` A.127) archived separately under `oppo-watch/global-wearos-ref/`.
  - **32-bit `mksh` Overflow Fix**: Pro-audit caught 32-bit signed integer wrap at 2 GiB in `SM-L705F` `/system/bin/sh` (`mksh R59`); all byte math in `porting/common/dsu_install_on_watch.sh` migrated to `/system/bin/awk` (exact to 2^53) and live-verified on real 32-bit Android 16 `mksh` + `awk` via `qemu-arm`.
- **Hardware Validation (V1.0 Recovery + Stage 2/3/6 DSU)**: **PENDING PHYSICAL SM-L705U/SM-L705F TEST SESSION**.

## 3. Exact Top Pending Hardware Questions (Tomorrow's Physical Test Checklist)
1. **Stage 2 EROFS Loopback**: Run `dsu_stage2_loopback.sh` with `system_ext.img` to confirm live `SM-L705F` kernel mounts LZ4HC EROFS + `service check gsi: found`.
2. **Stage 3/6.1 One-Shot DSU Boot (Pixel Watch 3 `pw3_dsu_v0.1` first, then `l7050_chc_dsu_v0.1`)**: Push via `adb push` + run `dsu_install_on_watch.sh --dir ... --userdata-gib 4`; verify `gsi_tool create-partition` after `gsi_tool install --no-reboot` succeeds on stock `gsid`, then `reboot` and capture `logcat` / `dmesg` / display / touch / `gpio_keys` Back button / `cps4019` wireless charging / Wi-Fi ADB.
3. **Recovery `v0.9-rc3` (R-01 / R-03 / R-04 / R-05 / R-06)**: Test AVB/DEFEX, `hostapd` (`wlan0` vs `wlan1`), orange Quick Button evdev code, and CPS4019 charging curve.

## 4. Repository & Drive Coordinates
- Repo: `https://github.com/xtawa/gw-advanced` | Branches: `feat/sm-l705f-wifi-recovery`, `feat/sm-l705f-dsu-preadapt`
- Drive root: `14hPkqU7SISpnqX1oLJb0epPMMrz2fyZC`
  - Recovery `v0.9-rc3` + Stock Rollback AP: `117ikIFLkEqYxXp31cIBYSg9erdL5p8Zx`
  - Donors root (`gw-advanced/donors/`): `1ZgHloUSL0zVvqn4yQBjoWZUY6NmXkznR`
    - Pixel Watch 3 stock + `preadapt-dsu-v0.1/`: `1sbKHktcC1HeNSHORgydmyq6Jn__G3Ez3` / `1ga46L4D2YfIWTrg8xblStnGc5BPAgRHu`
    - China `SM-L7050` CHC stock + `preadapt-dsu-v0.1/`: `1ZaBzl-fMtBkbdtqIULDqRuzA0aQg7f8i` / `1NGDDzY9lJpt_lACELspNXYWfnV4RJV8b`
    - OPPO Watch China audit + `global-wearos-ref/`: `14s4mOgEEEou8cVnRgR20niL-JZDb1D_f` / `1onX0HIRMDrx2fACMTjDRMhEhLuqESkl2`
- **Security**: NEVER download, print, or commit `artifacts/signing/gw-avb-rsa4096.pem` or binary firmware images to git.
