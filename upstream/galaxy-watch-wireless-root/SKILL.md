---
name: gw4-root
description: Use when restoring root on a Galaxy Watch 4 SM-R870 or SM-R860 after a clean system install — firmware download, boot.img extraction, Magisk patching, the DirtyFrag v6 exploit chain, factory reset and Magisk setup. Also for debugging exploit, marker, bootstrap and SELinux problems on the watch.
---

# Root Galaxy Watch 4 (SM-R870, SM-R860)

Procedure for restoring root after a clean system. Does not flash `boot.img` via NetOdin/Brokkr (Wi-Fi): SVB rejects unsigned boot images. Does not suggest Odin or download mode (project rule). Reference firmware: `R870XXS2JZG3` (SM-R870, kernel `5.15.180-33003255-abR870XXS2JZG3`) or `R860XXS2JZG3` (SM-R860, kernel `5.15.180-33003255-abR860XXS2JZG3`), Magisk 31.1.

Binaries, sources and documentation are in this repository.

Requirements: bootloader unlocked (`orange`, `flash.locked=0`), `adb` on the same Wi-Fi network as the watch, the repo cloned locally. The full list is in `README.md`.

## Step-by-step procedure

### 0. Firmware and boot.img

Download the firmware for your watch from samfw.com (region XEO): SM-R870 `R870XXS2JZG3`, or SM-R860 `R860XXS2JZG3`. The commands below show the SM-R870 file names. For SM-R860, extract `boot.img` from the `R860XXS2JZG3` package.

```sh
tar -xf AP_R870XXS2JZG3_*.tar.md5 boot.img.lz4
lz4 -d boot.img.lz4 boot.img
# SHA-256 stock, SM-R870 (R870XXS2JZG3): 026bf467bfba1634ee552939abe5a4067966afa22d3a59085e89fa57059e9828```

### 1. Patching boot.img with Magisk from the ADB shell

The Magisk app does its patch with `boot_patch.sh` and binaries from its APK. The same script runs from the ADB shell, so no tap on the watch is needed and the Magisk app is not required for this step. Magisk does not need root for it. The APK is only unpacked on the computer; the Magisk app is installed later, in step 5.

```sh
unzip -q Magisk-v31.1.apk -d magisk-apk
W=/data/local/tmp/magisk-patch
adb shell "rm -rf $W && mkdir -p $W"
adb push magisk-apk/assets/boot_patch.sh magisk-apk/assets/util_functions.sh $W/
adb push magisk-apk/lib/armeabi-v7a/libmagiskboot.so $W/magiskboot
adb push magisk-apk/lib/armeabi-v7a/libmagiskinit.so $W/magiskinit
adb push magisk-apk/lib/armeabi-v7a/libmagisk.so $W/magisk
adb push magisk-apk/lib/armeabi-v7a/libinit-ld.so $W/init-ld
adb push boot.img $W/boot.img
adb shell "cd $W && chmod 755 magiskboot magiskinit magisk init-ld && BOOTMODE=false sh boot_patch.sh boot.img"
adb pull $W/new-boot.img magisk-boot.img
adb push magisk-boot.img /data/local/tmp/magisk-boot.img
```

`BOOTMODE=false` is needed: in boot mode the script calls `magisk --preinit-device`, which this way of running does not set up. The run ends with `Repack to boot image: [new-boot.img]` and exit code 0. Output lines such as `Failed to patch` are not all errors.

The GUI route still works: Magisk → Install → Patch firmware / image → `boot.img` on the watch, then `adb pull /sdcard/Download/magisk_patched-*.img magisk-boot.img`.

A saved `magisk-boot.img` from the same model and firmware version can be reused. A boot image patched for one watch does not go on the other.

### 2. Uploading the exploit chain

```sh
# run from the repository root (SM-R870; for SM-R860 use bin/oneui8-r860/ everywhere below)
adb push bin/oneui8-r870/dirtyfrag_exploit /data/local/tmp/
adb push bin/oneui8-r870/df_shellcode.bin  /data/local/tmp/
adb push bin/oneui8-r870/dfroot_w4.ko      /data/local/tmp/dfroot.ko
adb push bin/oneui8-r870/dfroot_bootstrap  /data/local/tmp/
adb push bin/oneui8-r870/classes.dex       /data/local/tmp/
adb push bin/oneui8-r870/splicehelper      /data/local/tmp/
adb shell chmod 755 /data/local/tmp/dirtyfrag_exploit /data/local/tmp/dfroot_bootstrap /data/local/tmp/splicehelper
```

The KO is model-specific: its vermagic names the watch (`strings bin/oneui8-r870/dfroot_w4.ko | grep vermagic` shows `R870XXS2JZG3`). Push the set from the folder that matches the watch and the firmware from step 0.

### 3. Exploit

Two terminals. The SA setup must keep running for the whole duration of the exploit (5 minutes).

**Terminal 1 — SA setup:**
```sh
adb shell "CLASSPATH=/data/local/tmp/classes.dex exec app_process /system/bin DirtyFragSetup"
# Wait for: "OK encap=..."
```

**Terminal 2 — exploit** (within 5 minutes of OK):
```sh
adb shell /data/local/tmp/dirtyfrag_exploit
```

Success: `hook fired` → `bootstrap started` → `*** SUCCESS: boot.img flashed! ***`

No markers or a hang → reboot and start again from step 3 (a reboot clears `/dev`).

### 4. Factory reset

The watch may bootloop after the first start with the Magisk image (cause not established, probably the `/data` state). Factory reset (wipe data). The watch then boots with our boot image and a clean `/data`.

### 5. Configuration

```sh
adb mdns services          # port changes after reboot
adb pair IP:PORT CODE
adb connect IP:PORT
adb install apk/Magisk-v31.1.apk
# Optional:
adb install apk/gw4-adb-keeper.apk
adb shell pm grant com.gw4root.adbkeeper android.permission.WRITE_SECURE_SETTINGS
```

### 6. Magisk initial setup → root

On the watch, open the Magisk app first. If it shows "Requires additional setup", tap **OK**. The watch reboots. After the reboot, clear the app data (**Settings → Apps → Magisk → Clear data**) and open the app again. Root works at once, and the dialog does not come back.

Then check root:

```sh
adb shell su -c id
# uid=0(root) gid=0(root) groups=0(root) context=u:r:magisk:s0
```

## How the exploit chain works

| Component | What it does |
|---|---|
| `DirtyFragSetup.java` | Opens an IPSec SA with AES-256-CBC, writes the parameters to `df_params`, keeps the transform alive for 5 min |
| `dirtyfrag_exploit.c` | Reads the SA parameters; patches `crash_dump32` in the page cache (replaced with `splicehelper`); writes the KO into the page cache of `libbinderdebug.so` through the bridge; injects the shellcode into the tail slack of `libc++.so`; places a trampoline on `sentry::sentry`; triggers the hook via an orphan; waits for markers; restores the originals |
| `shellcode_v6.S` (ARM32 Thumb-2) | uid==0 && tid==1 guard; mutex `/dev/df` (O_CREAT\|O_EXCL, no unlink); fork worker→grandchild; the grandchild writes `u:r:vendor_modprobe:s0` to `/proc/self/attr/exec` and execve's `/vendor/bin/insmod` with the KO |
| `dfroot_w4.ko` (ARM64 LKM) | Resolves `kallsyms_lookup_name` via kprobe; patches `avc_has_perm` and `avc_has_perm_noaudit` → return 0 (SELinux off); patches `task_defex_enforce` and `task_defex_user_exec` → return 0 (DEFEX off); invalidates the page cache of `crash_dump32`; starts the bootstrap via `call_usermodehelper` |
| `dfroot_bootstrap` | `dd magisk-boot.img` onto `/dev/block/by-name/boot`; marker `/dev/dfm6` = success |
| `splicehelper.c` | ARM32 no-libc binary; reads 16 B from the vendor file (read mode) or splices 16 B into a pipe (splice mode); runs in the `crash_dump` domain |

## Diagnostic markers

| Marker | Meaning |
|---|---|
| `/dev/df` | Shellcode hook fired (mutex) |
| `/dev/dxw` | Shellcode worker started |
| `/dev/dxs` | Grandchild finished (wait4 returned the status) |
| `/dev/dxb0`..`dxb3` | Bits of the insmod exit code |
| `/dev/dfm0` | KO bootstrap started (UMH) |
| `/dev/dfm1` | Bootstrap script started |
| `/dev/dfm6` | dd finished successfully |
| `/dev/dfm_nosrc` | `magisk-boot.img` missing |
| `/dev/dfm_ddfail` | dd returned an error |

## Pitfalls and open questions

All known pitfalls, the open questions and the reasoning behind them are in `docs/LESSONS.md`.

## Rebuilding

Instructions in `docs/BUILDING.md`.

## Documentation

- `docs/LESSONS.md`: what worked, pitfalls, unresolved questions, where the full knowledge lives
- `docs/BUILDING.md`: rebuilding from source
