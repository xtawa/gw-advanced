# SM-L705F Multi-Donor EROFS DSU Pre-Adaptation Pipeline

This directory contains reproducible, no-root, lossless pre-adaptation tooling and declarative configs for building **Linux 6.1 LZ4HC EROFS One-Shot DSU** bundles targeting **Samsung Galaxy Watch Ultra (`SM-L705U` running `SM-L705F` `L705FXXS3BZF4`, Exynos W1000 `s5e5535`, Board API `202504`, unlocked BL + BakaSU)**.

## Directory Structure

- [`common/ext4_to_erofs_preadapt.py`](common/ext4_to_erofs_preadapt.py) — Lossless pure-Python `ext4` -> POSIX PAX tar -> LZ4HC EROFS builder (preserves UID/GID/mode/symlinks/`security.selinux`/binary 20-byte `security.capability`, with optional `merge_ext4` subtree flattening).
- [`common/erofs_to_erofs_preadapt.py`](common/erofs_to_erofs_preadapt.py) — Lossless pure-Python uncompressed `EROFS` (compact/extended inodes, inline & shared xattrs) -> POSIX PAX tar -> LZ4HC EROFS builder.
- [`common/dsu_stage2_loopback.sh`](common/dsu_stage2_loopback.sh) — Read-only on-watch diagnostic & live kernel EROFS loopback mount verification script.
- [`common/dsu_install_on_watch.sh`](common/dsu_install_on_watch.sh) — Universal one-shot multi-partition (`system` + `system_ext` + `product`) DSU installer with LAN HTTP pull, SHA-256 checks, free-space guard, and strict `--no-reboot` / `--single-boot` safety.
- [`pixel-watch-3/`](pixel-watch-3/) — Google Pixel Watch 3 (`solios`, Android 16 `CP1A.260305.014.W2`) DSU pre-adaptation config, overlay files (`gw_l705f_port.rc`, `gpio_keys.kl`, `sec_touchscreen.idc`), and bundle builder.
- [`pixel-watch-5/`](pixel-watch-5/) — Google Pixel Watch 5 (`goteria`/`wisteria`, Wear OS 7.1 / Android 17 `CP4A.261205.006`) DSU pre-adaptation config, SELinux bridge, overlays, and bundle builder.
- [`l7050-chc/`](l7050-chc/) — China Domestic Galaxy Watch Ultra (`SM-L7050` CHC, Android 16 `L7050ZCS3BZF4`) DSU pre-adaptation config, overlay hook (`gw_l705f_chc_dsu.rc`), and bundle builder.
- [`xiaomi-watch-6-cn/`](xiaomi-watch-6-cn/) — China Domestic Xiaomi Watch 6 (`lingxi`, HyperOS 4.0 / Android 15 `OS4.0.53.5.VQFACNXM`) pure 3-partition EROFS DSU with ARM32 `LIBBINDER_NDK36` + `libvintfxml.so` shims, open-source Java `MiwearCPCBridge`, safe `MiWearUpdater` stub, `mi_ext` flattening, and `202404->202504` SELinux bridge.

## Note on `erofs-utils` Version

Ubuntu 24.04's packaged `mkfs.erofs 1.7.1` can emit corrupted compressed clusters in `--tar=f` mode when an output EROFS image exceeds 2 GiB (e.g., `SM-L7050` `system.img`). Always build `> 2 GiB` EROFS images with **`erofs-utils >= 1.8.9`** (patched for Linux 6.1 `EROFS_INODE_FLAT_PLAIN` symlinks) and verify every built image with `fsck.erofs --extract <image>`.

## Documentation & Audit Reports

- [`docs/porting/DONOR_COMPARISON_AND_L7050_FLASHABILITY.md`](../docs/porting/DONOR_COMPARISON_AND_L7050_FLASHABILITY.md)
- [`docs/porting/PW3_DSU_PREADAPT_V0.1.md`](../docs/porting/PW3_DSU_PREADAPT_V0.1.md)
- [`docs/porting/PW5_DSU_PREADAPT_V0.1.md`](../docs/porting/PW5_DSU_PREADAPT_V0.1.md)
- [`docs/porting/L7050_CHC_DSU_PREADAPT_V0.1.md`](../docs/porting/L7050_CHC_DSU_PREADAPT_V0.1.md)
- [`docs/porting/LINGXI_HYPEROS4_DSU_PREADAPT_V0.1.md`](../docs/porting/LINGXI_HYPEROS4_DSU_PREADAPT_V0.1.md)
- [`docs/porting/README_OPPO_CHINA_AUDIT.md`](../docs/porting/README_OPPO_CHINA_AUDIT.md)
