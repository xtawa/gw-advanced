# V0.9-rc2 Google Drive Artifact Index (P0 + P1 Audit Fixes Applied)

> **Status**: `OFFLINE_CANDIDATE_UNVERIFIED_ON_HARDWARE` — **NOT verified on physical SM-L705F hardware.**
> **Drive Folder**: [`images/recovery/v0.9-rc2`](https://drive.google.com/drive/folders/1_x7Xf0Z3qEYTSVrscACaePyvtkpGFol0)

| File | Size | SHA256 | Google Drive Link |
|---|---:|---|---|
| `recovery-sm-l705f-v0.9-rc2-unsigned.img` | 117,440,512 B (112 MiB) | `7c4090ab7c155f78acddf010867538ab9cf75d1002b139d12df3622a04252008` | [Drive File](https://drive.google.com/file/d/1f0NAiRwd9UGUh15-uj7nwrTOZ9jxVbWU/view) |
| `recovery-sm-l705f-v0.9-rc2-avb-testkey.img` | 117,440,512 B (112 MiB) | `70b85b9209192980b2e45e643e4cf493c103a8a7f4c6cfbad74cef87899e9e86` | [Drive File](https://drive.google.com/file/d/1G8keGpi3uoUeFuib_GAr1SyQITmXOzkb/view) |
| `AP_recovery-sm-l705f-v0.9-rc2-avb.tar.md5` | 53,125,192 B (50.7 MiB) | `c1e2df490b8f596a52b1ea2803c22e863d4d29ca9bcfef520093d7c182322bc7` | [Drive File](https://drive.google.com/file/d/16GiY0P1G2JTIIEqalMSR4DpJr1dMKhdS/view) |
| `SHA256SUMS.txt` | 323 B | — | [Drive File](https://drive.google.com/file/d/1cBArYHtBvFTqmPeK0UgLuQBeMXvphJoh/view) |
| `BUILD_MANIFEST.json` | 1,496 B | — | [Drive File](https://drive.google.com/file/d/1pFwXbXYsE5lIGDaiROBC0TP9ciLBNFBm/view) |
| `DIFF_REPORT.md` | 1,518 B | — | [Drive File](https://drive.google.com/file/d/1_rqCGgaW4E4TidvYktEAsoZxCk9etI3W/view) |
| `DIFF_REPORT.json` | 1,582 B | — | [Drive File](https://drive.google.com/file/d/1VwfwbYFyZFXkjAbLeRfn4OVh8Q8-7_9L/view) |
| `AVB_REPORT.json` | 1,054 B | — | [Drive File](https://drive.google.com/file/d/1us39jlPcZIv__L_8t_o1phY6Gw276RcZ/view) |

## P0 + P1 Fixes Included in `v0.9-rc2`
- **P0-1**: Added `recovery -> adbd_config_prop:property_service { set }` (`service.adb.tcp.port` real SM-L705F label).
- **P0-2**: Build-time `--adb-key` writes directly to `product/etc/security/adb_keys`; added runtime SELinux staging rules for `rootfs` / `adb_keys_file` / `adb_data_file`.
- **P0-3**: Added minimal `su` maintenance/backup rules (`tmpfs`, `recovery_block_device`, `boot_block_device`, `system_file`, `capability`) so ADB root shell works in Enforcing mode.
- **P0-4**: Replaced missing `awk` with toybox `grep -cE`; blocked TCP 5555 on STA when no `adb_keys` are provisioned (`BLOCKED_NO_KEY`).
- **P0-5**: Hardened `gw_adb_backup.sh` with Fail-Closed battery gate (unreadable capacity refuses write, `wpc/online` checked, `>= 15%` charging floor) and true 64 MiB chunked transfer + `/tmp` space check.
- **P1-1**: Added `proc_modules` & `shell_data_file` SELinux rules + explicit `CONFIG_SECURITY_DEFEX` build notice.
- **P1-2**: Added dedicated `gw_dhcpd.conf` (4 leases), clean STA/AP process teardown, AP watchdog, 8s boot delay, and 1024 B NUL-stripped BCB check.
- **P1-3**: Hardened `gw_ui.c` DRM master/error checks, full `munmap` + `RMFB` + `DESTROY_DUMB` cleanup, `card0..3` probing, and dirty-frame-only rendering.
- **P1-4**: Added `EVIOCGABS` touch scaling, `SYN_REPORT` framing, event queue, periodic `/dev/input` rescan, and OLED black-frame blanking fallback.
