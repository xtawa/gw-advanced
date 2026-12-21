# V0.9-rc3 Google Drive Artifact Index (Pro-Audited Candidate + Stock Rollback AP)

> **Status**: `OFFLINE_CANDIDATE_UNVERIFIED_ON_HARDWARE` — **NOT verified on physical SM-L705U / SM-L705F hardware.**
> **Build Commit**: `f5e21f358` (branch `feat/sm-l705f-wifi-recovery`, clean working tree)
> **Pre-Delivery Audit**: Independent `pro`-tier subagent binary/SELinux/packaging audit passed (`VERDICT: APPROVE`).
> **Drive Folder**: [`images/recovery/v0.9-rc3`](https://drive.google.com/drive/folders/117ikIFLkEqYxXp31cIBYSg9erdL5p8Zx)

## Candidate Firmware & Verification Manifests (`v0.9-rc3`)

| File | Size | SHA256 / Odin MD5 | Google Drive Link |
|---|---:|---|---|
| `recovery-sm-l705f-v0.9-rc3-avb-testkey.img` | 117,440,512 B (112 MiB) | `33aead96a1d8b6447892089781af20eaa756d96ba19775ce4236b28aff617fc6` | [Drive File](https://drive.google.com/file/d/1AM7DMq80y1Wbjwa549gwYxvLCp8IV0o-/view) |
| `recovery-sm-l705f-v0.9-rc3-unsigned.img` | 117,440,512 B (112 MiB) | `03a28b4c55c27d88fbafdd67bdaf6de55c87aaba327d2680ddbeaa69c71f62eb` | [Drive File](https://drive.google.com/file/d/1Zlve6F-v5N3rht24dkeJHyGtN_gSnf5m/view) |
| `AP_recovery-sm-l705f-v0.9-rc3-avb.tar.md5` | 53,135,432 B (50.7 MiB) | SHA256: `1341b2993a3b899e298ac24a471e7fccbd4760f5d75f159d5ee0fda466a8f35f`<br>Odin MD5: `b9a552a93de6dc10eb7f43a90bf7fa46` | [Drive File](https://drive.google.com/file/d/1SzmfbfJza33FmMU70nRz29DglD6mmGm4/view) |
| `SHA256SUMS.txt` | 323 B | — | [Drive File](https://drive.google.com/file/d/1j5AhQdBavMPHuHigWNbxAbHzujnTdIZ_/view) |
| `BUILD_MANIFEST.json` | 1,496 B | — | [Drive File](https://drive.google.com/file/d/1D_ITaVNUoiMJi-_nWPPMKpGo9lJ-_PoA/view) |
| `DIFF_REPORT.md` | 1,519 B | — | [Drive File](https://drive.google.com/file/d/1BgHli931yHQMxnaeARsQmKYwht-KqnKc/view) |
| `DIFF_REPORT.json` | 1,583 B | — | [Drive File](https://drive.google.com/file/d/1PR9HVHGHuQenJHm0eEHnA2sc16XvIRht/view) |
| `AVB_REPORT.json` | 1,018 B | — | [Drive File](https://drive.google.com/file/d/11y8mmxsVOnaJS3V8EEBb0mGSkVwsFZEu/view) |

## Stock `SM-L705F` (`L705FXXS3BZF4`) Rollback Packages

| File | Size | Checksums & Verification | Google Drive Link |
|---|---:|---|---|
| `AP_recovery-sm-l705f-stock-L705FXXS3BZF4.tar.md5` | 52,848,719 B (50.4 MiB) | SHA256: `1e406ffcf02686855bf79ea49effd4549c6d6e910a6d3283f28a71cb0720d881`<br>Odin MD5: `fe14e5129e9bbccacd3b19fb283b3ad0`<br>Contains official Samsung-signed `recovery.img.lz4` (round-trip verified `fa2ddaf70b1728d0afa0e01f4f75dcb308d73d87ebbd9509ad4c78b80eeb1dc9`) | [Drive File](https://drive.google.com/file/d/1e1sPwCYDDVGUWVVY0TitRO0wHujPAml9/view) |
| `recovery.img` (raw stock 112 MiB for rooted `dd` restore) | 117,440,512 B (112 MiB) | SHA256: `fa2ddaf70b1728d0afa0e01f4f75dcb308d73d87ebbd9509ad4c78b80eeb1dc9` (stock `SignerVer03` + official AVB verified) | [Drive File](https://drive.google.com/file/d/1dXl2pXFvdZrhL_GEmwqQcrFYgAXFJCul/view) |

## Key Fixes & Improvements Included in `v0.9-rc3` (since `v0.9-rc2`)

1. **Critical P0 SELinux Fix for Stock `adbd` (`_Z9adbd_mainv` ARM32 Disassembly Verified)**:
   - Added `allow adbd su:process { dyntransition }` so stock `/system/bin/adbd` does not crash at `PLOG(FATAL)` when switching to `u:r:su:s0` under `ro.secure=0` / `ro.debuggable=1`.
   - Added full `su`-hosted `adbd` daemon SELinux permissions (TCP 5555 `port`/`node`/`tcp_socket`, `adb_keys_file`, `adb_data_file`, `adbd_config_prop`, `adbd_prop`, `ffs_control_prop`, `serialno_prop`, `functionfs`, `adbd_socket`, `recovery_socket`, `init:unix_stream_socket`, `ptmx_device`, `devpts`, `kmsg_device`, `syslog_read`, `proc_last_kmsg`, `labeledfs`), plus `adbd -> tmpfs`, `recovery -> ctl_adbd_prop`, and `recovery -> proc_cmdline`.
   - Documented mandatory ADB public key provisioning (`/cache/gw-recovery/adb_keys` or build-time `--adb-key`) because stock `adbd` hardcodes `auth_required=1` regardless of `ro.adb.secure=0`.
2. **BZF4 Power Telemetry Profile & Wireless Charging Differentiation** (`GW-Advanced-SM-L705F-BZF4-GW4-Power-Audit.zip`):
   - Verified `sec-battery.ko` and `s2mpw05-fuelgauge.ko` `.note.gnu.build-id` provenance and BZF4 `battery/voltage_now` (µV, cached `0` -> `N/A`) vs `battery/current_now` (mA vendor scaling).
   - Separated `WIRELESS_ONLINE` (boolean `wireless/online`) from `WPC_ONLINE_RAW` (raw `cps4019` `wpc/online` state) across `gw_powerd.sh` and `gw_ui.c`.
3. **Independent Local Telemetry & UI Startup** (`GW-Advanced-RC2-Local-Startup-Audit.zip`):
   - `gw_recovery.rc` starts `gw_powerd` directly on `on boot` before Wi-Fi readiness so OLED battery/charging telemetry works locally even without Wi-Fi.
   - `gw_ui.c` uses compile-time `-DGW_VERSION` (`v0.9-rc3`) and displays `WIRELESS_ONLINE`, `WPC_ONLINE_RAW`, `UNIT_PROFILE`, `VOLT_UNIT`, and `CURR_UNIT` on the Battery Telemetry screen.
4. **Independent Pro-Tier Pre-Delivery Audit Fixes (`5 P1 + 4 P2`, re-verified `VERDICT: APPROVE`)**:
   - Added `su -> sysfs_battery:{dir,file,lnk_file}`, `su -> {rootfs,tmpfs,cache_file}:dir mounton`, `recovery -> proc_net_tcp_udp:file`, and `recovery -> system_lib_file:system module_load`; removed unnecessary `bind` on `su -> init:unix_stream_socket`.
   - Fixed post-`policydb_destroy` `db.policyvers` read in `tools/sepolicy_patch.c`.
   - Hardened `scripts/build_recovery.sh` (`-dirty` suffix on dirty tree, basename normalization in `AVB_REPORT.json`) and updated `docs/recovery/DEVICE_TEST_PLAN.md` and CI workflows (all 6 offline suites passing).
