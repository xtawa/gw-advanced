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

## 2. Current Milestone State
- **V0.0 → V0.9 (`v0.9-rc3`, commit `f5e21f358`)**: **COMPLETE (Offline-Verified Candidate; both post-RC2 Drive audits, stock `adbd->su` `dyntransition` P0 fix, and all 5 P1 Pro-audit fixes applied; independent Pro-tier auditor verdict: `APPROVE`)**.
- **Stock Rollback AP**: `AP_recovery-sm-l705f-stock-L705FXXS3BZF4.tar.md5` (round-trip verified against stock `fa2ddaf7...`) uploaded alongside `v0.9-rc3` on Google Drive.
- **V1.0 (Real-Device Verification)**: **BLOCKED ON PHYSICAL SM-L705U / SM-L705F HARDWARE**.

## 3. Exact Top Pending Hardware Questions (First Boot Checklist)
1. **R-01 (AVB/SVB)**: Does unlocked SM-L705U (on SM-L705F BZF4) SBOOT boot `recovery-sm-l705f-v0.9-rc3-avb-testkey.img` or `recovery-sm-l705f-v0.9-rc3-unsigned.img` without changing `vbmeta`?
2. **R-03 (DEFEX)**: Does unlocked Orange-state stock recovery kernel (`CONFIG_SECURITY_DEFEX=y`, `[DEFEX] Device is unlocked and DEFEX will be disabled`) allow executing `/system/bin/gw_ui`, `/system/bin/gw_powerd.sh`, and `/system/bin/gw_wifiadb.sh`? If blocked in `dmesg`, rebuild using `scripts/build_recovery.sh --kernel <bakasu-Image>` (which disables DEFEX while retaining stock module cert `f2fcac75...`).
3. **R-04 (`scsc_wlan` AP)**: Does `hostapd` succeed on `wlan0` (matching `libwifimf.so`) or fall back to `wlan1`?
4. **R-06 (Quick Button)**: Capture exact `ev.code` from `/tmp/gw_ui.log` when pressing Watch Ultra's orange Quick Button.
5. **R-05 (CPS4019 Charging)**: Verify `current_now` sign convention (`mA` BZF4 profile), `wireless/online` vs `wpc/online` live values, and net charging rate during Wi-Fi ADB + OLED blanking.

## 4. Repository & Drive Coordinates
- Repo: `https://github.com/xtawa/gw-advanced` | Branch: `feat/sm-l705f-wifi-recovery`
- Drive root: `14hPkqU7SISpnqX1oLJb0epPMMrz2fyZC` | V0.9-rc3 folder (incl. stock rollback AP): `117ikIFLkEqYxXp31cIBYSg9erdL5p8Zx` (previous: `v0.9-rc2` `1_x7Xf0Z3qEYTSVrscACaePyvtkpGFol0`, `v0.9-rc1` `1kp4fvx1HAW9lfi9g4GCVcOW7w45shrqa`)
- **Security**: NEVER download, print, or commit `artifacts/signing/gw-avb-rsa4096.pem` to git.
