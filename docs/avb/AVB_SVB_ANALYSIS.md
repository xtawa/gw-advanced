# SM-L705F AVB / SVB / NetOdin Trust Chain Analysis (V0.7)

> **Evidence Taxonomy**:
> - `[Static-Verified]`: Observed directly in `SAMFW.COM_SM-L705F_TGY_L705FXXS3BZF4_fac.zip` binaries, AVB metadata, and BakaSU artifacts.
> - `[Reference-Derived]`: Observed on Galaxy Watch 4 (`upstream/gw4-oneui6-downgrade`, `upstream/galaxy-watch-wifi-recovery`) — **not** assumed identical on W1000 without device testing.
> - `[Pending-Device]`: Unverified hypothesis requiring physical SM-L705F test execution.

---

## 1. Three Distinct Verification Layers (Do NOT Conflate)

| Layer | Enforcer | Scope & Artifact | Unlocked Bootloader Behavior |
|---|---|---|---|
| **1. NetOdin / Brokkr Flashing Check** | Userspace `/system/bin/wirelessd` inside `recovery.img` | Checks Samsung `SignerVer03` signature & `[EFUSE] RB Count` (`check_signature`, `KERNEL RB count`, `SYSTEM RB count`) when flashing `.tar.md5` over Wi-Fi Download mode. `[Static-Verified]` | On unlocked BL, Brokkr/Odin accepts custom-AVB-signed AP packages (proven by user's BakaSU `AP_20261220_073745.tar.md5` workflow) or rejects unsigned Samsung images depending on `ro.boot.em.status` / `ro.boot.device_lock`. `[Pending-Device]` for `recovery.img`. |
| **2. Samsung Verified Boot (SVB / `SignerVer03`)** | Bootloader (`sboot.bin`, EL3/BL2) | 800-byte Samsung tail appended after Boot Image payload (`SEANDROIDENFORCE` + `SignerVer03` + `L705FXXS3BZF4` + `SM-L705F_EUR_XX_EKEY4` + RSA sig). Enforces binary revision (`3` in `L705FXXS3BZF4`). `[Static-Verified]` | `[Reference-Derived]` from GW4: Unlocked BL rejects stale `SignerVer03` with older binary revision (`CHECK FAIL DEVICE: X, BINARY: Y`), while treating stripped tail as a custom binary (Orange state). On SM-L705F BakaSU `boot.img`, keeping rev-3 `SEANDROIDENFORCE`+`SignerVer03` tail alongside a custom AVB footer was used; exact `recovery.img` behavior is `[Pending-Device]`. |
| **3. Android Verified Boot 2.0 (AVB / `libavb`)** | Bootloader (`sboot.bin`) + Android `init` first-stage mount | `vbmeta.img`, `vbmeta_system.img`, and per-partition `AVBf` footers (`avbtool 1.3.0`, `SHA256_RSA4096`). `[Static-Verified]` | Unlocked BL enters Orange state and tolerates verification errors on `boot`/`recovery` only if SBOOT treats `AVB_SLOT_VERIFY_FLAGS_ALLOW_VERIFICATION_ERROR` consistently for recovery mode. `[Pending-Device]`. |

---

## 2. Exact Stock AVB Inventory (`L705FXXS3BZF4`) `[Static-Verified]`

All 17 stock AVB-signed partitions use **one single RSA-4096 key** (`Public key SHA1 = 529fbeb55f897b53aec24761113110bf3f4ab0c5`, `Algorithm = SHA256_RSA4096`, `Rollback Index = 0`, `Flags = 0`, `avbtool 1.3.0`):

### Top-Level `vbmeta.img` (9,168 B; identical in `BL` and `AP`)
- **Chain Partition Descriptors**:
  - `dtbo` (Rollback Index Location `1`, key `529fbeb5...`)
  - `prism` (Rollback Index Location `2`, key `529fbeb5...`)
  - `optics` (Rollback Index Location `3`, key `529fbeb5...`)
- **Direct Hash Descriptors** (verified directly inside `vbmeta.img`, NOT chained):
  - `boot`: `orig_sz=37,708,576`, `digest=cb89a46c...`
  - `init_boot`: `orig_sz=2,937,616`, `digest=e481754c...`
  - **`recovery`**: `orig_sz=69,673,760`, `digest=1915791a...`
  - `vendor_boot`: `orig_sz=9,405,200`, `digest=ca62deee...`
- **Direct Hashtree Descriptors** (`dm-verity` v1, 4 KiB blocks, FEC 2 roots):
  - `system`, `system_ext`, `product`, `vendor`, `vendor_dlkm`, `system_dlkm`, `odm` (also mirrored in `vbmeta_system.img`, 4,432 B).
- **Security Patch Level Properties**:
  - `com.android.build.{boot,system,vendor}.os_version = '16'`
  - `com.android.build.{boot,system,vendor}.security_patch = '2026-07-05'`

### `recovery.img` AVB + SVB Layout `[Static-Verified]`
```
[0x00000000 .. 0x04271FFF]  Boot Header v2 + kernel + ramdisk.lz4 + recovery_dtbo + dtb (69,672,960 B)
[0x04272000 .. 0x0427231F]  Samsung 800 B tail: SEANDROIDENFORCE + SignerVer03 (L705FXXS3BZF4, rev 3)
                             └── AVB Hash Descriptor covers [0 .. 69,673,760)
[0x04272320 .. 0x04272FFF]  Zero padding to 4096-byte boundary
[0x04273000 .. 0x0427383F]  AVB VBMeta block (2,112 B, SHA256_RSA4096)
[0x04273840 .. 0x06FFFFBF]  Zero padding (~45.5 MiB headroom)
[0x06FFFFC0 .. 0x06FFFFFF]  AVBf Footer (64 B: orig_sz=69,673,760, vb_off=69,677,056, vb_sz=2,112)
```

---

## 3. Boot vs Recovery Verification Differences & BakaSU Evidence

1. **BakaSU Root Boot (`boot.img`)**:
   - Kept Boot Header v4, shifted Samsung `SEANDROIDENFORCE`+`SignerVer03` tail to 4K-aligned end of new kernel (`37,773,312`), and appended a **custom `SHA256_RSA4096` AVB VBMeta + `AVBf` footer** (also generated `boot-unsign.img` with no AVB footer).
   - **Important**: Even with custom-signed `boot.img` working on an unlocked SM-L705F, `boot` and `recovery` have **separate code paths in `sboot.bin`** and both have direct Hash descriptors in `vbmeta.img`.
2. **Conditions Required for Modified `recovery.img` to Boot `[Pending-Device]`**:
   - **Hypothesis A (Unlocked BL accepts custom AVB footer)**: SBOOT in Orange state accepts `recovery-gw-advanced-avb.img` (custom `SHA256_RSA4096` AVB footer + `SEANDROIDENFORCE`, matching BakaSU's `boot.img` format) without touching `vbmeta.img`.
   - **Hypothesis B (Unlocked BL prefers unsigned / stripped `SignerVer03`)**: SBOOT checks `SignerVer03` if present and rejects mismatched RSA signature over modified ramdisk; stripping `SignerVer03` and leaving `SEANDROIDENFORCE` only (`recovery-gw-advanced-unsigned.img`) avoids SVB mismatch.
   - **Hypothesis C (`vbmeta` verification flags required)**: If SBOOT strictly enforces `vbmeta`'s `recovery` Hash descriptor even when unlocked, a disabled-verification `vbmeta` (`flags=3`, matching `upstream/gw4-oneui6-downgrade`) may be required — **note**: changing `vbmeta` triggers a userdata wipe on Samsung devices, so Hypotheses A & B MUST be tested FIRST via rooted `dd` while normal Android remains bootable!

---

## 4. Custom Signing Strategy & Non-Goals

- **Implemented in `tools/avb_tool.py` & `scripts/build_recovery.sh`**:
  - Always generates **both** `recovery-gw-advanced-unsigned.img` (`SEANDROIDENFORCE` only, no `SignerVer03`, no AVB footer) and `recovery-gw-advanced-avb.img` (`SEANDROIDENFORCE` + custom `SHA256_RSA4096` AVB footer + deterministic salt).
  - Supports user-supplied private key (`--avb-key /path/to/key.pem`, kept outside git) or an ephemeral CI test key (explicitly marked test-only).
- **Hard Constraints**:
  - NEVER modify `sboot.bin`, `uh.bin`, `tzsw.img`, `tzar.img`, `harx.bin`, or `PROJECTX2UL_USA_OPEN.pit`.
  - NEVER commit private signing keys (`gw-avb-rsa4096.pem` or any `.pem`) to the repository.
