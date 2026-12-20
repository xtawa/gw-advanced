# One UI 6 Watch on a One UI 8 bootloader (Galaxy Watch 4)

Runs One UI 6 Watch (Android 14, kernel 4.19) on a Galaxy Watch 4 that has been updated to One UI 8 Watch.

| Watch | `MODEL` | One UI 6 firmware | Bootloader |
|---|---|---|---|
| SM-R870 (44 mm) | `R870` (default) | `R870XXU1IYI1` | `R870XXS2JZG3` |
| SM-R860 (40 mm) | `R860` | `R860XXU1IYI1` | `R860XXS2JZG3` |

The One UI 8 update raises the bootloader revision from 1 to 2, and an eFuse keeps it there. One UI 6 is signed for revision 1, so Odin and NetOdin refuse it. With an unlocked bootloader it can still run on the new bootloader, once the incompatibilities below are fixed.

## What has to change

| Problem on the new bootloader | Fix |
|---|---|
| Images signed for revision 1 are rejected | Samsung footer removed from `vbmeta`, `vbmeta_system`, `dtbo`; `vbmeta` flags `3` |
| The bootloader's device tree overlay does not apply | missing nodes added to the device tree |
| An uncompressed kernel does not start | kernel gzipped |
| TEEgris rejects the One UI 6 trustlets, `/data` does not mount | One UI 8 trustlets bind-mounted over `/vendor/tee` |
| The stock Wi-Fi module does not fit the rebuilt kernel | rebuilt modules bind-mounted over `/lib/modules` |
| `acpm_ipc` crashes, the panel is asleep, the second core and CPU power-down do not work, black screen until the boot animation | kernel and device tree changes |
| The hypervisor expects the 5.15 kernel | kernel built without UH, RKP and KDP |

The kernel is [gw4-kernel-4.19](https://github.com/NoszonyLab/gw4-kernel-4.19). Apart from the stripped footers, all changes are in `boot`; `super` and `metadata` stay stock. Each problem is explained in `docs/LESSONS.md`.

## Requirements

- One of the watches above, with an unlocked bootloader and Magisk.
- [galaxy-watch-wifi-recovery](https://github.com/NoszonyLab/galaxy-watch-wifi-recovery) on the recovery partition. All flashing goes through it, and it is the way back.
- The One UI 6 firmware for the watch, a Magisk APK, a Linux computer with podman.

## Usage

```bash
export MODEL=R870   # or R860
./build.sh tools Magisk-v31.1.apk
./build.sh toolchain
./build.sh source
./build.sh kernel
./build.sh firmware AP_..._meta_WATCH_OS14.tar.md5
./build.sh trustlets backup-JZG3/super.img
./build.sh magisk Magisk-v31.1.apk
./build.sh images work/magisk_patched.img   # work-R860/ for the R860
```

Backup, flashing and the way back to One UI 8 are in `docs/BUILDING.md`. **Flashing wipes user data.**

Decide about `/data` before the first boot: the factory `userdata.img` uses only 2 GiB of the 8.3 GiB partition. See `docs/USERDATA.md`.

## Updates

Do not install over-the-air updates, they bring back One UI 8.

## License

GPL-2.0-or-later, see `LICENSE.md`. The kernel is GPL-2.0-only. Built images contain Samsung firmware and must not be shared.
