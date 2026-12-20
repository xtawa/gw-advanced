### AnyKernel3 Ramdisk Mod Script
## osm0sis @ xda-developers

# The build workflow fills in the model and the version.
properties() { '
kernel.string=gw4-kernel-4.19 @VERSION@ for the SM-@MODEL@
do.devicecheck=0
do.modules=0
do.systemless=0
do.cleanup=1
do.cleanuponabort=1
supported.versions=14
'; }

BLOCK=/dev/block/by-name/boot;
IS_SLOT_DEVICE=0;
RAMDISK_COMPRESSION=auto;
PATCH_VBMETA_FLAG=auto;

. tools/ak3-core.sh;

# R870XXS2JZG3: the digit after XXS is the bootloader revision
case $(getprop ro.boot.bootloader) in
  @MODEL@??[SU]2*) ;;
  *) abort "This kernel is for the SM-@MODEL@ with bootloader rev2. Aborting...";;
esac;

# only the kernel and its two modules change, the ramdisk is not repacked
split_boot;

RD=$SPLITIMG/ramdisk.cpio;
for m in ifxdhd lcd; do
  magiskboot cpio $RD "exists overlay.d/sbin/kmod-$m.ko" \
    || abort "boot is not from gw4-oneui6-downgrade. Aborting...";
done;
magiskboot cpio $RD \
  "add 0644 overlay.d/sbin/kmod-ifxdhd.ko $AKHOME/kmod/ifxdhd.ko" \
  "add 0644 overlay.d/sbin/kmod-lcd.ko $AKHOME/kmod/lcd.ko" \
  || abort "Replacing the kernel modules failed. Aborting...";

BACKUP=/data/local/tmp/boot-before-kernel.img;
cp -f $BOOTIMG $BACKUP && cmp $BOOTIMG $BACKUP \
  || abort "Backing up boot failed. Aborting...";
ui_print "Old boot image: $BACKUP";

flash_boot;

sync;
echo 3 > /proc/sys/vm/drop_caches;
size=$(wc -c < $AKHOME/boot-new.img);
want=$(sha256sum < $AKHOME/boot-new.img);
[ "$(head -c $size $BLOCK | sha256sum)" == "$want" ] \
  || abort "boot does not match the new image. Do not reboot, write $BACKUP back.";
ui_print "boot verified";
