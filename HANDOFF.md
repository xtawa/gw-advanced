# GW-Advanced Session Handoff Guide

> Resume work losslessly in any new session or model by reading these persisted files instead of re-scanning `upstream/` or raw firmware dumps.

## 1. Minimum Context Set (Read First)
1. [`PROJECT_INDEX.md`](PROJECT_INDEX.md) — Reference repos, reuse matrix, GW4 vs Watch Ultra / W920 vs W1000 diffs.
2. [`ARCHITECTURE.md`](ARCHITECTURE.md) — SM-L705F PIT, Boot v4 / Recovery v2 layout, dynamic partitions, recovery design.
3. [`FINDINGS.md`](FINDINGS.md) — Static firmware evidence & BakaSU root boot comparison.
4. [`DECISIONS.md`](DECISIONS.md) — Key ADRs.
5. [`TASKS.md`](TASKS.md), [`TEST_RESULTS.md`](TEST_RESULTS.md), [`RISKS.md`](RISKS.md).
6. [`docs/recovery/v0.9-rc2/DRIVE_ARTIFACTS.md`](docs/recovery/v0.9-rc2/DRIVE_ARTIFACTS.md) & [`docs/recovery/v0.9-rc2/DIFF_REPORT.md`](docs/recovery/v0.9-rc2/DIFF_REPORT.md).

## 2. Current Milestone State
- **V0.0 → V0.9 (`v0.9-rc2`)**: **COMPLETE (Offline-Verified Candidate; all 5 P0 + 4 P1 code-review findings fixed)**.
- **Pending Optional Hardening**: 7 P2 + 3 P3 code-review polish items (non-blocking for basic bringup; see audit backlog).
- **V1.0 (Real-Device Verification)**: **BLOCKED ON PHYSICAL SM-L705F HARDWARE**.

## 3. Exact Top Pending Hardware Questions (First Boot Checklist)
1. **R-01 (AVB/SVB)**: Does unlocked SM-L705F SBOOT boot `recovery-sm-l705f-v0.9-rc2-avb-*.img` or `recovery-sm-l705f-v0.9-rc2-unsigned.img` without changing `vbmeta`?
2. **R-03 (DEFEX)**: Does stock recovery kernel (`CONFIG_SECURITY_DEFEX=y`) allow executing `/system/bin/gw_ui` and `/system/bin/gw_wifiadb.sh`? If blocked in `dmesg`, rebuild using `scripts/build_recovery.sh --kernel <bakasu-Image>` (which disables DEFEX while retaining stock module cert `f2fcac75...`).
3. **R-04 (`scsc_wlan` AP)**: Does `hostapd` succeed on `wlan0` (matching `libwifimf.so`) or fall back to `wlan1`?
4. **R-06 (Quick Button)**: Capture exact `ev.code` from `/tmp/gw_ui.log` when pressing Watch Ultra's orange Quick Button.
5. **R-05 (CPS4019 Charging)**: Verify `current_now` sign convention and net charging rate during Wi-Fi ADB + OLED blanking.

## 4. Repository & Drive Coordinates
- Repo: `https://github.com/xtawa/gw-advanced` | Branch: `feat/sm-l705f-wifi-recovery`
- Drive root: `14hPkqU7SISpnqX1oLJb0epPMMrz2fyZC` | V0.9-rc2 folder: `1_x7Xf0Z3qEYTSVrscACaePyvtkpGFol0` (previous `v0.9-rc1`: `1kp4fvx1HAW9lfi9g4GCVcOW7w45shrqa`)
- **Security**: NEVER download, print, or commit `artifacts/signing/gw-avb-rsa4096.pem` to git.
