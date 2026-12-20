# Galaxy Watch4 kernel (4.19)

Linux 4.19 for the Samsung Galaxy Watch4 (Exynos W920): Samsung's 4.19.151 source merged with the
[CIP](https://www.cip-project.org/) kernel `v4.19.325-cip137`.

## Branches

| Branch | Contents |
|---|---|
| `main` | Samsung source, CIP, the bootloader rev2 patches, a charge limit, a boot splash, multigenerational LRU |
| `r870-android-bl2` | `main` and the SM-R870 (44 mm) device tree and defconfig: for One UI |
| `r860-android-bl2` | `main` and the SM-R860 (40 mm) defconfig: for One UI |
| `r870-asteroid-bl2` | `r870-android-bl2` and what AsteroidOS needs: for AsteroidOS next to One UI |

The boot partition holds one kernel for all systems on the watch, so `r870-asteroid-bl2` also runs One UI.
With One UI alone use `r870-android-bl2`.

Bootloader rev2 is the one that comes with One UI 8 Watch. **Do not flash these kernels on bootloader
rev1.**

The `samsung/*` tags are the unmodified Samsung releases.

## Installing

The releases are [AnyKernel3](https://github.com/osm0sis/AnyKernel3) zips. They replace the kernel and
its modules on a watch that already runs One UI 6 from
[gw4-oneui6-downgrade](https://github.com/NoszonyLab/gw4-oneui6-downgrade); Magisk and the rest of `boot`
stay. From Android, with root:

```bash
adb push gw4-kernel-r870-android-bl2-*.zip /data/local/tmp/kernel.zip
adb shell "su -c 'cd /data/local/tmp && unzip -p kernel.zip META-INF/com/google/android/update-binary > ak3.sh && AKHOME=/data/local/tmp/anykernel sh ak3.sh 3 1 /data/local/tmp/kernel.zip'"
adb reboot
```

The old image is kept in `/data/local/tmp/boot-before-kernel.img`. Copy it to the computer before
rebooting.

## Building

Needs AOSP clang `r383902` and `aarch64-linux-android-4.9` binutils.

```bash
export ARCH=arm64 PLATFORM_VERSION=14 ANDROID_MAJOR_VERSION=u
kmake() {
    make O=out CC=clang CLANG_TRIPLE=aarch64-linux-gnu- \
         CROSS_COMPILE=aarch64-linux-android- HOSTCFLAGS=-fcommon "$@"
}

kmake exynos5515-freshbl_defconfig    # SM-R860: exynos5515-freshbs_defconfig

# The rev2 hypervisor does not work with the 4.19 clients
for opt in UH RKP KDP KDP_CRED KDP_NS KDP_DMAP; do
    scripts/config --file out/.config --disable "$opt"
done

kmake olddefconfig
kmake -j"$(nproc)"
```

[gw4-oneui6-downgrade](https://github.com/NoszonyLab/gw4-oneui6-downgrade) does this in a container and builds
the boot image.

## License

GPL-2.0, see `COPYING`.
