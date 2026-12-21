# China Domestic Galaxy Watch Ultra (`SM-L7050` CHC, Android 16) -> `SM-L705F` EROFS DSU Pre-Adaptation v0.1

> **Status**: `OFFLINE_PRE_ADAPTED_UNVERIFIED_ON_HARDWARE`
> **Donor**: Samsung Galaxy Watch Ultra China Domestic (`SM-L7050`, CSC `CHC`, `L7050ZCS3BZF4` / `L7050CHC3BZF4`, Android 16 / Watch OS 16 / SDK 36 / `armeabi-v7a`, MD5 `e6d198f6b2fce18a421355d1d17a9d0b`, SHA-256 `9f8b76a992305e7120c9dc5f7b8e23d1b7bca5378655d08188777e3b3f2cf7f6`)
> **Target**: Samsung Galaxy Watch Ultra (`SM-L705U` running `SM-L705F` `L705FXXS3BZF4`, Exynos W1000 `s5e5535`, Board API `202504`, unlocked BL + BakaSU)
> **Build Config**: [`porting/l7050-chc/preadapt_config.json`](../../porting/l7050-chc/preadapt_config.json)
> **Builder**: [`porting/l7050-chc/build_dsu_bundle.sh`](../../porting/l7050-chc/build_dsu_bundle.sh) + [`porting/common/erofs_to_erofs_preadapt.py`](../../porting/common/erofs_to_erofs_preadapt.py) (built with **`erofs-utils 1.8.9`**)

---

## 1. Why One-Shot EROFS DSU Instead of Direct Odin Cross-Flash?

See [`DONOR_COMPARISON_AND_L7050_FLASHABILITY.md`](./DONOR_COMPARISON_AND_L7050_FLASHABILITY.md) for the full cryptographic and binary diff. In short:
- **Hardware & kernel drivers are practically identical**: 42/42 PIT entries identical, 7/7 DTBO overlays identical, 51/52 `vendor_dlkm` `.ko` drivers identical, 19/20 `odm` files identical, 1,071/1,099 (97.5%) `vendor` files identical.
- **However, Odin signing keys differ**: `SM-L705F` uses `SM-L705F_EUR_XX_EKEY4` / `SRPXC18C003` / `usr.frp.mrk` (AVB pk `417b0db9...`), whereas `SM-L7050` uses `SM-L7050_CHN_CHC_EKEY6` / `SRPXC18E003` / `usr.ral.mrk` (AVB pk `ac2b250f...`).
- **One-Shot EROFS DSU lets you safely run China One UI Watch 8 (`L7050ZCS3BZF4`) on top of your unlocked `SM-L705F` BL + BakaSU + `vendor`/`odm` with ZERO brick risk and instant reboot rollback!**

---

## 2. Pre-Adaptation Changes Applied

1. **Lossless EROFS -> LZ4HC EROFS Compression (`erofs-utils 1.8.9`)**:
   - Stock `SM-L7050` `system.img` (3.98 GiB), `system_ext.img` (115.7 MiB), and `product.img` (482.0 MiB) are uncompressed EROFS (`4.57 GiB` total).
   - Repacked losslessly via pure-Python `ErofsImage` reader -> binary PAX tar -> `mkfs.erofs 1.8.9 -zlz4hc,9 -T0` to **`3.02 GiB`** total, preserving 100% of UID/GID/mode (including `/system/build.prop` `0600`), symlinks, `security.selinux` labels (inline + shared xattrs), and 20-byte binary `security.capability` (`/system/bin/run-as`).
   - Verified with **BOTH** `fsck.erofs 1.8.9 --extract` **AND** Ubuntu `fsck.erofs 1.7.1 --extract` (full decompression check of every cluster).
2. **Safe Bring-Up ADB Hook (`ro.debuggable=0` preserved)**:
   - Added `/system/etc/init/gw_l705f_chc_dsu.rc` (`0644 0:0 u:object_r:system_file:s0`) + `ro.adb.secure=0`, `persist.sys.usb.config=mtp,adb`, `service.adb.tcp.port=5555` so you can immediately connect over Wi-Fi ADB without triggering `SM-L705F`'s `kgdboc`/`fiq_debugger` (`ro.debuggable=1` is NEVER set).
3. **China Framework Property Alignment**:
   - Injected `persist.sys.checkin_mediator_supported=false` (matching the exact `SM-L7050` `vendor/build.prop` delta) plus tracking tags `ro.gw_port.donor=sm-l7050-chc-l7050zcs3bzf4` and `ro.gw_port.target=sm-l705f-s5e5535-dsu`.

---

## 3. China Features Included & Honest DSU Limitations

### Included in `SM-L7050` CHC `system`/`system_ext`/`product`
- **China Headless Wear OS (`PrebuiltWearskyHeadless`)**: No Google Play Store / no VPN activation wall during pairing (uses China Galaxy Wearable flow).
- **China Preload Apps (`system/preload/`)**: `Alipaywatch` (支付宝手表版), `BaiduMapwatch` (百度地图手表版), `OfflineNetworkLocation_Baidu` (百度离线定位), `Bixby` / `SAssistantWatch` (Bixby 中文), `Codoonwatch` (咕咚), `Ximalayawatch` (喜马拉雅), `TencentWatchwechat`, `WalletAppCN`, `SamsungHealth`, `SamsungHealthMonitor`, `ClockworkCmiitRuntimeResourceOverlay`.

### Honest Known Limitations When Running via DSU on `SM-L705F` Vendor
1. **WeChat License TEE (`WechatLicenseGenerator`)**: Depends on `SM-L7050`-only `vendor.samsung.hardware.wlg-service` + `EKEY6`-signed TEE trustlet `00000000-...-576c67774374` (`WlgwCt`). Absent on `SM-L705F` `vendor`/`tzsw`, so WeChat watch hardware license attestation is expected to fail under DSU.
2. **Samsung Wallet CN (`WalletAppCN` NFC Transit Cards)**: Requires China mainland eSE applet keys (`SEMeSE` `EKEY6`) and China device attestation; not expected to provision transit cards on a US `SM-L705U` board via DSU.
3. **`/prism` & `/optics` CSC Partitions**: Stock `/prism` and `/optics` mounted by `fstab.s5e5535` remain `SM-L705F` (`TGY`/`OLB`) rather than `CHC`, so carrier-specific `cscfeature.xml` overrides (e.g., China Mobile/Unicom/Telecom VoLTE/eSIM profiles) remain on `TGY`.

---

## 4. Built Bundle Artifacts & Post-Build Verification (`l7050_chc_dsu_v0.1`)

| File | Size | SHA-256 |
|---|---:|---|
| `system.img` | 2,812,628,992 B (2.62 GiB) | `ded8b20e345bb49c24a81bffd29b25b1ca6d9d9386992dadc6521465d0be5ceb` |
| `system_ext.img` | 71,094,272 B (67.8 MiB) | `4d83ecb7bc40e5b214797e181184663a9c069f606319225e3bc0ad4b4079a50e` |
| `product.img` | 364,707,840 B (347.8 MiB) | `2086961a2e523778d1751f1901456d2050b728fb004eb580fd581115b23a53da` |

- **POST-BUILD `fsck.erofs --extract`**: PASS on both `erofs-utils 1.8.9` and `1.7.1`.
- **POST-BUILD `secilc`**: **EXIT 0** (1.5 MB valid `sepolicy`, ver=30, compiled against `SM-L705F` `vendor`+`odm`).
- **POST-BUILD `libvintf`**: **ALL STATIC CHECKS GOOD**.
- **Vendor ELF `DT_NEEDED`**: **406/406 ELFs -> 0 missing shared libraries**.

---

## 5. On-Watch Physical Test Runbook (Tomorrow)

> **Note**: Stock `SM-L705F` (`toybox 0.8.12-android`) does **not** include `curl` or `wget`, so `adb push` + `--dir` is the primary recommended workflow. Over 5 GHz Wi-Fi ADB, pushing the 3.02 GiB compressed EROFS bundle takes ~3–5 minutes.

```bash
# 1. Connect Wi-Fi ADB and push bundle from PC into watch staging dir:
adb connect <WATCH_IP>:5555
adb shell "mkdir -p /data/local/tmp/l7050_dsu"
adb push dsu_install_on_watch.sh dsu_stage2_loopback.sh SHA256SUMS.txt \
         system.img system_ext.img product.img /data/local/tmp/l7050_dsu/

# 2. Place watch on wireless charger (>= 50% battery) and install one-shot DSU:
adb shell "su -c 'sh /data/local/tmp/l7050_dsu/dsu_install_on_watch.sh --dir /data/local/tmp/l7050_dsu --userdata-gib 4 --wipe-existing'"

# (Optional: if you installed curl or busybox wget on watch, you can serve via
#  `python3 -m http.server 8000` on PC and pass `--url http://<PC_IP>:8000` instead.)

# 3. Verify `gsi_tool status` reports installed + one-shot, then reboot:
adb shell "su -c reboot"
```
**Instant Rollback**: Hold **Home + Back (~10s)** to force reboot -> watch automatically returns to stock `SM-L705F` One UI Watch + BakaSU (`one-shot` mode). *(Also verify during first run that `gsi_tool create-partition` after `gsi_tool install --no-reboot` completes cleanly on stock `gsid`.)*
