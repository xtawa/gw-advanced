# Architectural Decisions Record (ADR)

## ADR-001: Preserve Stock SM-L705F Recovery Kernel, DTB, and DTBO Byte-for-Byte
- **Status**: Accepted (V0.1–V0.9 default)
- **Context**: `recovery.img` contains a stock `6.1.134-android14-11` ARM64 kernel, 119,904 B DTB, and 653,780 B 7-entry DTBO with `CONFIG_MODULE_SIG_FORCE=y` tied to Samsung's built-in module certificate `f2fcac75...` and 206 stock `.ko` modules in the ramdisk.
- **Decision**: Default build copies `kernel`, `dtb`, and `recovery_dtbo` byte-for-byte from stock `recovery.img` without recompiling the kernel.
- **Consequences**: Eliminates kernel/module ABI mismatch risk and preserves all stock display/Wi-Fi/PMIC/CPS4019 drivers. If on-device testing reveals Samsung `CONFIG_SECURITY_DEFEX=y` blocks new root binaries in recovery, an optional `--kernel` override flag in our repack tool allows substituting the BakaSU `6.1.134` kernel (which disables DEFEX while retaining stock module cert `f2fcac75...`).

## ADR-002: Pure-Python Deterministic Boot Image v2 Unpack/Repack Tool
- **Status**: Accepted
- **Context**: Upstream `galaxy-watch-wifi-recovery` depends on a proprietary `magiskboot` binary extracted from a Magisk APK.
- **Decision**: Build a self-contained, auditable Python tool (`tools/bootimg_v2.py`) supporting Boot Header v2 unpack/repack, `newc` cpio manipulation with deterministic metadata (sorted entries, fixed mtime=0, explicit mode/uid/gid), LZ4-legacy (`lz4 -l -12`) compression, 4K-aligned Samsung tail handling, optional AVB `SHA256_RSA4096` footer signing, and Odin `.tar.md5` packaging.
- **Consequences**: 100% reproducible builds in Linux & GitHub Actions CI with zero external binary blobs; verifies byte-for-byte round-trip parity on unmodified stock `recovery.img`.

## ADR-003: Offline Host `libsepol` SELinux Policy Patcher
- **Status**: Accepted
- **Context**: Upstream `sepolicy/patch-sepolicy.sh` requires a live rooted watch running `magiskpolicy`. We have no connected device and need repeatable CI builds.
- **Decision**: Implement a native C tool (`tools/sepolicy_patch.c`) linking Linux `libsepol` (`policydb_read` / `policydb_write` / `avtab_insert` / `ebitmap_set_bit`) to patch binary policy v30 offline, validated with `seinfo` and `sesearch`.
- **Consequences**: Fully deterministic, offline-verifiable SELinux patching with exact rule auditing (`recovery/sepolicy/rules.conf`).

## ADR-004: Security-First Wireless ADB Authentication
- **Status**: Accepted
- **Context**: Upstream GW4 recovery sets `ro.adb.secure=0` unconditionally, exposing unauthenticated root ADB on any joined Wi-Fi network.
- **Decision**:
  1. Keep `ro.adb.secure=1` in `prop.default` by default, while setting `ro.secure=0` and `ro.debuggable=1` only as needed for maintenance root shell AFTER key authentication.
  2. Support provisioning authorized developer public keys via `/cache/gw-recovery/adb_keys` (bind-mounted or copied to `/adb_keys` and `/data/misc/adb/adb_keys` before `adbd` starts) or build-time key injection (`--adb-key <pub>`).
  3. On fallback AP mode (`GWULTRA-REC-XXXX`), always enforce strong random WPA2-PSK CCMP passphrase persisted in `/cache/gw-recovery/` with `0700` permissions; never expose unauthenticated ADB on a joined LAN.
  4. Provide an explicit, opt-in build/runtime switch for lab-only AP recovery without pre-installed key, clearly warning on screen (`ADB: OPEN AP`).

## ADR-005: Dedicated `gw_udhcp.sh` for Route + DNS Without Touching Stock `udhcp_script.mf`
- **Status**: Accepted
- **Context**: Stock `system/bin/udhcp_script.mf` configures IP/broadcast only and ignores DHCP router/DNS options. Modifying it could subtly alter stock `wirelessd` behavior.
- **Decision**: Keep `system/bin/udhcp_script.mf` untouched and add `/system/bin/gw_udhcp.sh` to configure IP, default gateway, and `/tmp/resolv.conf` cleanly for GW-Advanced Wi-Fi recovery.

## ADR-006: 32-Bit Static ARMv7 C Binary for Round-Screen Recovery UI (`gw_ui`)
- **Status**: Accepted
- **Context**: SM-L705F recovery userspace is 32-bit ARM EABI5 (`/system/bin/linker` only, no `linker64`). Dynamic linking against Android Bionic libraries from host Linux is fragile without exact NDK/API-36 stubs.
- **Decision**: Compile `recovery/ui/gw_ui.c` with `arm-linux-gnueabihf-gcc -static -O2 -Wall -Wextra` using direct Linux kernel ioctls (`DRM_IOCTL_*`, `FBIO*`, `/dev/input/event*`, `/sys/class/power_supply/*`, `/sys/class/backlight/*`). Also compile the exact same rendering & state code natively for `x86_64` host testing (`-DGW_UI_HOST_TEST`) to generate real 480×480 PNG previews and run automated tests.
- **Consequences**: Zero shared library dependencies on device, verified under `qemu-arm-static`, and pixel-accurate host UI verification across all simulated states.

## ADR-007: Dual-Output AVB Strategy Pending Real-Device Verification
- **Status**: Accepted
- **Context**: Stock `recovery.img` carries both an 800 B Samsung `SignerVer03` tail and a `SHA256_RSA4096` AVB footer referenced by `vbmeta.img`. Unlocked Samsung watches accept custom AVB-signed images (`boot.img` BakaSU proof) or unsigned images depending on `vbmeta` state and flashing method (`dd` vs Brokkr/NetOdin).
- **Decision**: Build pipeline outputs:
  1. `recovery-gw-advanced-unsigned.img` (112 MiB, `SEANDROIDENFORCE` preserved, stale `SignerVer03` stripped, no AVB footer)
  2. `recovery-gw-advanced-avb.img` (112 MiB, signed with user-provided or ephemeral test `SHA256_RSA4096` key, never committing private keys to git)
  3. Matching `SHA256SUMS` and Odin `.tar.md5` manifest.
  Real-device verification determines which variant boots cleanly without modifying `vbmeta`.
