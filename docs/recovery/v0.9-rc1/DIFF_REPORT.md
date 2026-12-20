# SM-L705F Stock vs Candidate Recovery Diff Report (`v0.9-rc1`)

> **WARNING**: Offline-built candidate ONLY. **NOT verified on physical SM-L705F hardware.**

## Binary Invariants
- Stock `recovery.img` SHA256: `fa2ddaf70b1728d0afa0e01f4f75dcb308d73d87ebbd9509ad4c78b80eeb1dc9`
- Candidate Unsigned SHA256: `cb00dfee1720b7579d903f431916f7597a6704f2377b109313304fc93d9299bd` (117440512 B)
- Candidate AVB-Signed SHA256: `0155d5ee54e5bf805e066a7e5517a2a6d0bdfe4f9549733d594f94ba1d573eff` (117440512 B, `ephemeral_test_key`)
- Partition Size Exact Match (112 MiB): `True`
- Boot Header v2 / Page Size 2048 Match: `True` / `True`
- Kernel Byte-Identical to Stock: `True`
- DTB Byte-Identical to Stock: `True`
- Recovery DTBO Byte-Identical to Stock: `True`
- Ramdisk LZ4 Delta: `+275539 B` (Free partition headroom: `45.29 MiB`)
- Stock Files Removed: `0` (zero stock binaries/configs deleted)

## Added Ramdisk Files
| Path | Mode | Size (B) |
|---|---|---:|
| `system/bin/gw_powerd.sh` | `0o100755` | 6985 |
| `system/bin/gw_udhcp.sh` | `0o100755` | 1326 |
| `system/bin/gw_ui` | `0o100755` | 382244 |
| `system/bin/gw_wifiadb.sh` | `0o100755` | 13207 |
| `system/etc/init/gw_recovery.rc` | `0o100644` | 723 |
| `vendor/etc/wifi/gw_ap.conf` | `0o100644` | 324 |

## Modified Stock Ramdisk Files
| Path | Stock Size (B) | Candidate Size (B) | Mode |
|---|---:|---:|---|
| `prop.default` | 28746 | 28746 | `0o100644` |
| `sepolicy` | 1558232 | 1558316 | `0o100644` |
