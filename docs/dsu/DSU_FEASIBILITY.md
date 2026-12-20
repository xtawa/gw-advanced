# SM-L705F Android Dynamic System Updates (DSU) Feasibility Report (P2)

## 1. Static Firmware Component Inventory `[Static-Verified]`

| Component | Present in `L705FXXS3BZF4`? | Evidence | Impact |
|---|---|---|---|
| `gsid` daemon | **YES** | `027_system/system/bin/gsid`, `system/etc/init/gsid.rc`, SELinux `gsid` binderservicedomain | Core DSU slot image allocator & `IImageService` present. |
| `gsi_tool` CLI | **YES** | `027_system/system/bin/gsi_tool` | Enables root CLI one-shot DSU activation (`gsi_tool enable -s -d <slot>`). |
| `DynamicSystemService` | **YES** | SELinux `dynamic_system_service` in `system_ext_sepolicy.cil` | System server DSU hook present. |
| `DynamicSystemInstallationService` APK | **NO** | Absent from `09_file_inventory.csv` & `09_packages.csv` | Stock Settings UI DSU Loader is unavailable; must use `gsi_tool` / `IImageService` (root). |
| Kernel DM & FS Support | **YES** | `stock.config`: `CONFIG_DM_VERITY=y`, `CONFIG_DM_SNAPSHOT=y`, `CONFIG_DM_USER=y`, `CONFIG_EROFS_FS=y`, `CONFIG_F2FS_FS=y`, `ext4` | `dm-linear`, `dm-verity`, `erofs`, `f2fs`, `ext4` all supported. |
| First-stage mount (`fstab.s5e5535`) | **YES** | `system` & `system_dlkm` allow `erofs`, `f2fs`, `ext4` with `avb=vbmeta_system,avb_keys=/avb`; `/metadata` mounted in `first_stage_mount` | First-stage `init` supports multi-FS `system` images and `/metadata/gsi/dsu`. |
| Google GSI `/avb/*.avbpubkey` | **NO** | Absent from `init_boot.img` & `vendor_boot.img` ramdisks (`07_ramdisk_members.csv`) | Standard Google-signed GSIs will NOT verify against stock `/avb` keys; requires unlocked BL AVB tolerance or injecting GSI `.avbpubkey` / custom `vbmeta`. |
| `userdata` filesystem | **f2fs + `inlinecrypt` FBE** | `fstab.s5e5535`: `fileencryption=aes-256-xts:aes-256-cts:v2` | DSU scratch/slot images live in `/data/gsi/dsu/` backed by `fiemap` extents. **Note**: Static `userdata.img` sparse size (16 GiB raw template) MUST NOT be mistaken for actual free space on a live watch; real free space must be checked via `df -h /data` on device `[Pending-Device]`. |
| `super` dynamic pool | **5,836 MiB max (`group_basic`)** | Allocated: 5,069.6 MiB (`system` 4.20 GiB + 6 others); **766.4 MiB free in `super`** | DSU installs into `/data/gsi/dsu/` (not `super`), leaving factory `system` 100% untouched. |

---

## 2. Feasibility Assessment (7 Core Questions)

1. **Minimal DSU test image from stock `system.img`?**
   - **High Feasibility `[Analyzed]`**: Cloning stock `system.img` (or a trimmed EROFS/ext4 copy with a benign `build.prop` marker) into a DSU slot via `gsi_tool` tests DSU first-stage mount, `/metadata/gsi`, and one-shot rollback with **zero HAL/VINTF mismatch**.
2. **Compatible AOSP GSI (Android 16 / API 36, `armeabi-v7a`)?**
   - **Conditional Feasibility `[Analyzed]`**: **CRITICAL ABI CONSTRAINT** — SM-L705F vendor/ODM is **32-bit `armeabi-v7a` only** (`ro.vendor.product.cpu.abilist=armeabi-v7a,armeabi`, `abilist64` empty), whereas most standard Android 16 AOSP GSIs are **64-bit `arm64`-only**! Running an AOSP GSI requires either:
     - a **32-bit `arm`/`a64_bgN` / Wear OS 32-bit system image**, OR
     - verifying whether `arm64` 64-bit system can talk over Binder to 32-bit AIDL vendor HALs (possible in Binder IPC if 64-bit kernel `CONFIG_COMPAT=y` + 64-bit `init`/`servicemanager` are present, though VNDK/in-process HAL libraries like `gralloc`/Vulkan/EGL require matching 32-bit or 64-bit vendor `.so`s — SM-L705F `/vendor/lib` has **NO `/vendor/lib64`**, which blocks 64-bit `surfaceflinger` from loading 32-bit vendor EGL/Gralloc directly!).
3. **Extra logical partitions (`system_ext`, `product`) in DSU?**
   - Android 16 `gsid` supports multi-partition DSU slots (`system`, `system_ext`, `product`) inside `/data/gsi/dsu/<slot>/` `[Pending-Device]`.
4. **DSU compatibility with stock `vendor` / `odm`?**
   - Stock `vendor` exposes modern **AIDL HALs** (`composer3`, `health`, `wifi`, `bluetooth`, `sensors`, `vibrator`, `gnss`, `audio.core`, `keymint` V3, `board_api_level=202504`). This is a major advantage over older HIDL-only watches.
5. **Fallback after failed DSU boot?**
   - `gsi_tool enable -s -d <slot>` arms **one-shot (`-s`)** boot. If the DSU crashes or watchdogs, the next reboot automatically reverts to stock `system` in `super` without flashing or wiping!
6. **Suitability of DSU for Pixel Watch / ColorOS Watch porting?**
   - **Strongly recommended as the primary experimentation harness** before ever touching `super`: allows instant reversible testing of custom `system`/`product`/`system_ext` images while preserving stock One UI 8 Watch.
7. **Reuse of `upstream/meta-fresh` DSU & HAL container pattern?**
   - `meta-fresh` (`fresh-stage1` + `fresh-android` LXC) proved that an alternate OS can boot cleanly out of a Samsung watch DSU slot while reusing stock Samsung vendor HALs untouched. For Android-based ports (AOSP / Pixel Watch / ColorOS Watch), native Android DSU boot avoids needing an LXC wrapper altogether, while `meta-fresh`'s `gsi_tool enable -s` + `IImageService` deployment flow is directly applicable.

---

## 3. Recommended Phase-2 Execution Order (Once Device & V1.0 Recovery Are Verified)
1. Confirm live `/data` free space (`>= 6 GiB` recommended) and `gsid` binder responsiveness (`gsi_tool status`).
2. Test **Stock-System Clone DSU** (one-shot `-s`) to verify AVB behavior and rollback on SM-L705F.
3. Evaluate **32-bit (`armeabi-v7a`) Android 16 / Wear OS GSI** compatibility against stock AIDL `vendor` (`board_api_level=202504`).
