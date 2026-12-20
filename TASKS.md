# GW-Advanced SM-L705F Milestone & Task Tracker

Status legend:
- `[Analyzed]` — Static evidence gathered from firmware / upstream source
- `[Implemented]` — Code/scripts/configs written in repository
- `[Compiled]` — Cross-compiled / built cleanly for target ABI
- `[Offline-Tested]` — Passed automated host/QEMU/static verification tests
- `[Pending-Device]` — Requires physical SM-L705F hardware to verify
- `[Device-Verified]` — Verified on physical SM-L705F watch

---

## Milestones

- **V0.0 — Knowledge Base & SM-L705F Firmware Research**: `[Analyzed]` `[Offline-Tested]`
  - [x] Full recursive scan of all 6 archived NoszonyLab repos + 4 kernel branch snapshots (`PROJECT_INDEX.md`)
  - [x] Colab report audit (`errors.json` `omr.img` root cause verified) + supplemented DTB/DTBO/SELinux/binary analysis (`FINDINGS.md`)
  - [x] Stock `boot.img` vs BakaSU root `boot.img` byte-level comparison (`FINDINGS.md`)
  - [x] Dedicated 112 MiB Boot v2 `recovery.img` architecture documented (`ARCHITECTURE.md`)
- **V0.1 — Stock Recovery Unpack & Deterministic Repack**: `[Pending]`
  - [ ] Pure-Python Boot v2 unpack/repack + deterministic `newc` cpio + LZ4-legacy tool (`tools/bootimg_v2.py`)
  - [ ] Unmodified stock `recovery.img` round-trip verification (header, kernel/DTB/DTBO byte identity, partition capacity)
- **V0.2 — Wi-Fi Adaptation (`scsc_wlan`)**: `[Pending]`
  - [ ] Verify stock `rfkill.ko`/`cfg80211.ko`/`scsc_wlan.ko` + `mx140` firmware dependency chain
  - [ ] Implement `recovery/wifi/gw_wifiadb.sh`, `gw_udhcp.sh`, `gw_ap.conf`, reconnect monitor
- **V0.3 — Authenticated Wi-Fi ADB**: `[Pending]`
  - [ ] Implement ADB key provisioning (`/cache/gw-recovery/adb_keys` + build-time key), TCP 5555 management, connection telemetry, safe backup helper
- **V0.4 — Offline SELinux & Wireless Download Preservation**: `[Pending]`
  - [ ] Build native offline `libsepol` binary patcher (`tools/sepolicy_patch.c`) + minimal `rules.conf`
  - [ ] Init RC integration (`recovery/rootdir/`) + NetOdin/`wirelessd` non-interference proof & tests
- **V0.5 — Battery Monitoring & Wireless Charging (`s2mpw05` + `cps4019`)**: `[Pending]`
  - [ ] Power supply parser & thermal/low-battery monitor (`recovery/power/`) + mock sysfs test suite
  - [ ] Wireless charging dependency & safety analysis (`docs/power/BATTERY_CHARGING.md`)
- **V0.6 — 480×480 Round-Screen Recovery UI (`gw_ui`)**: `[Pending]`
  - [ ] Static ARMv7 DRM + fbdev circular UI (`recovery/ui/gw_ui.c`), menu, confirmations, 3-button + touch + idle blank
  - [ ] Host UI simulator + automated PNG visual test suite across all network/battery/thermal states
- **V0.7 — AVB / SVB Boot Chain Study**: `[Pending]`
  - [ ] Complete `docs/avb/AVB_SVB_ANALYSIS.md` + AVB footer signer/verifier tool (`tools/avb_tool.py`)
- **V0.8 — Full Integration, Offline Test Suite & CI**: `[Pending]`
  - [ ] End-to-end automated build script (`scripts/build_recovery.sh`), GitHub Actions CI (`.github/workflows/recovery-ci.yml`), full offline test runner (`tests/run_all.sh`)
- **V0.9 — Device Test Candidate Delivery**: `[Pending]`
  - [ ] Candidate `recovery.img` artifacts (unsigned + AVB-signed) + SHA256SUMS + diff report + Drive archive
  - [ ] DSU feasibility report (`docs/dsu/DSU_FEASIBILITY.md`), Pixel Watch & ColorOS Watch porting roadmap (`docs/CROSS_PLATFORM_ROADMAP.md`), Real-Device Test Plan & Disaster Recovery Plan (`docs/recovery/`)
- **V1.0 — Real-Device Verified Release**: `[Pending-Device]`
  - [ ] Real hardware boot, Wi-Fi ADB, NetOdin, display, buttons, wireless charging, thermal protection, partition backup/restore verification
