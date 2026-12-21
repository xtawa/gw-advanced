# SM-L705F Stock vs Candidate Recovery Diff Report (`v0.9-rc3`)

> **WARNING**: Offline-built candidate ONLY. **NOT verified on physical SM-L705F hardware.**

## Binary Invariants
- Stock `recovery.img` SHA256: `fa2ddaf70b1728d0afa0e01f4f75dcb308d73d87ebbd9509ad4c78b80eeb1dc9`
- Candidate Unsigned SHA256: `03a28b4c55c27d88fbafdd67bdaf6de55c87aaba327d2680ddbeaa69c71f62eb` (117440512 B)
- Candidate AVB-Signed SHA256: `33aead96a1d8b6447892089781af20eaa756d96ba19775ce4236b28aff617fc6` (117440512 B, `ephemeral_test_key`)
- Partition Size Exact Match (112 MiB): `True`
- Boot Header v2 / Page Size 2048 Match: `True` / `True`
- Kernel Byte-Identical to Stock: `True`
- DTB Byte-Identical to Stock: `True`
- Recovery DTBO Byte-Identical to Stock: `True`
- Ramdisk LZ4 Delta: `+282224 B` (Free partition headroom: `45.29 MiB`)
- Stock Files Removed: `0` (zero stock binaries/configs deleted)

## Added Ramdisk Files
| Path | Mode | Size (B) |
|---|---|---:|
| `system/bin/gw_powerd.sh` | `0o100755` | 11007 |
| `system/bin/gw_udhcp.sh` | `0o100755` | 1326 |
| `system/bin/gw_ui` | `0o100755` | 386340 |
| `system/bin/gw_wifiadb.sh` | `0o100755` | 16009 |
| `system/etc/init/gw_recovery.rc` | `0o100644` | 808 |
| `vendor/etc/wifi/gw_ap.conf` | `0o100644` | 324 |
| `vendor/etc/wifi/gw_dhcpd.conf` | `0o100644` | 410 |

## Modified Stock Ramdisk Files
| Path | Stock Size (B) | Candidate Size (B) | Mode |
|---|---:|---:|---|
| `prop.default` | 28746 | 28746 | `0o100644` |
| `sepolicy` | 1558232 | 1559564 | `0o100644` |
