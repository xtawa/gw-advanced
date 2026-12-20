# GW-Advanced — Samsung Galaxy Watch Ultra (`SM-L705F` / Exynos W1000)

System porting infrastructure and **Wi-Fi Recovery (`v0.9-rc1`)** for the **Samsung Galaxy Watch Ultra (`SM-L705F`, `projectx2ul`, Exynos W1000 `s5e5535`, TGY `L705FXXS3BZF4`, Android 16 / Watch OS 16, Kernel `6.1.134-android14-11`)**.

> **Status**: Offline-built & offline-verified candidate (`V0.9-rc1`). **NOT YET VERIFIED ON PHYSICAL HARDWARE.** Do not claim V1.0 stability or guaranteed unbrick capability until all hardware gates in [`docs/recovery/DEVICE_TEST_PLAN.md`](docs/recovery/DEVICE_TEST_PLAN.md) pass.

---

## Key Knowledge Base Documents
- [`PROJECT_INDEX.md`](PROJECT_INDEX.md) — Recursive index of archived NoszonyLab reference repos, dependency graph, reuse matrix, and GW4 vs Watch Ultra / W920 vs W1000 diffs
- [`ARCHITECTURE.md`](ARCHITECTURE.md) — SM-L705F PIT layout, Boot v4 / Recovery v2 headers, dynamic partitions, and recovery architecture
- [`FINDINGS.md`](FINDINGS.md) — Static firmware findings, Colab audit, and Stock Boot vs BakaSU Root Boot byte-level comparison
- [`DECISIONS.md`](DECISIONS.md) — Engineering ADRs (offline `libsepol`, ADB key auth, pure-Python Boot v2 tool, dual AVB output)
- [`TASKS.md`](TASKS.md) | [`TEST_RESULTS.md`](TEST_RESULTS.md) | [`RISKS.md`](RISKS.md) | [`HANDOFF.md`](HANDOFF.md)

## Technical Reports
- [`docs/avb/AVB_SVB_ANALYSIS.md`](docs/avb/AVB_SVB_ANALYSIS.md) — AVB, Samsung SVB (`SignerVer03`), and NetOdin trust chain analysis
- [`docs/recovery/NETODIN_PRESERVATION.md`](docs/recovery/NETODIN_PRESERVATION.md) — Wireless Download (`wirelessd`) preservation & 3-path isolation
- [`docs/recovery/WIFI_ADB_COMPATIBILITY.md`](docs/recovery/WIFI_ADB_COMPATIBILITY.md) — SCSC `mx140` Wi-Fi & authenticated ADB architecture
- [`docs/power/BATTERY_CHARGING.md`](docs/power/BATTERY_CHARGING.md) — `s2mpw05` + `cps4019` battery & wireless charging analysis
- [`docs/dsu/DSU_FEASIBILITY.md`](docs/dsu/DSU_FEASIBILITY.md) — P2 Android DSU feasibility report
- [`docs/CROSS_PLATFORM_ROADMAP.md`](docs/CROSS_PLATFORM_ROADMAP.md) — P3 Pixel Watch & ColorOS Watch porting roadmap
- [`docs/recovery/DEVICE_TEST_PLAN.md`](docs/recovery/DEVICE_TEST_PLAN.md) & [`docs/recovery/DISASTER_RECOVERY.md`](docs/recovery/DISASTER_RECOVERY.md)

## Quick Build & Offline Verification

```bash
# Run all offline verification suites (V0.1 - V0.8)
./tests/run_all.sh

# Build deterministic V0.9 candidate images from stock L705FXXS3BZF4 recovery.img
./scripts/build_recovery.sh \
  --stock /path/to/stock_recovery.img \
  --out ./out/v0.9-rc1 \
  --version v0.9-rc1 \
  --adb-key ~/.android/adbkey.pub
```

## Repository Policy
- `upstream/` and `kernel-branches/` are **pinned read-only snapshots** (`UPSTREAMS.md`); never modify them.
- Large binary firmware and candidate `.img` / `.tar.md5` artifacts are stored in Google Drive; GitHub stores source code, tooling, docs, tests, UI previews, and SHA256 manifests.
- Never commit private signing keys (`*.pem`) or device credentials.
