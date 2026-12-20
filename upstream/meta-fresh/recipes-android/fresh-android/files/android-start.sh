#!/bin/sh
# Starts Android in an LXC container: One UI's own init, system and vendor from
# the watch's partitions, with a minimal init.rc. Runs in the foreground.
set -e
SHARE=/usr/share/fresh-android
STATE=/var/lib/fresh-android
RUN=/run/fresh/android
ROOT=$RUN/root
DEV=$RUN/dev

# The services taken from the partitions' own init scripts
SYSTEM_RC="servicemanager.rc logd.rc"
SYSTEM_EXT_RC="hwservicemanager.rc android.hidl.allocator@1.0-service.rc"
VENDOR_RC="vndservicemanager.rc android.hardware.graphics.allocator-V1-service.rc android.hardware.bluetooth@1.0-service.rc"
# NFC is off until it is asked for: touch /etc/fresh-nfc, systemctl enable nfcd
[ ! -e /etc/fresh-nfc ] || VENDOR_RC="$VENDOR_RC nfc-service-nxp.rc"
# gpsd and its HAL are of class main: fresh-gnss starts them
VENDOR_RC="$VENDOR_RC init.gps.rc vendor.samsung.hardware.gnss@2.1-service.rc"
APEXES="com.android.runtime com.android.os.statsd"

log() { echo "android-start: $*"; }

mkdir -p $RUN $ROOT $STATE/data
rm -f $RUN/ready

# system is mapped by first-stage init, as the device mapper name "system"
if ! mountpoint -q $ROOT; then
    for d in /sys/block/dm-*; do
        [ "$(cat $d/dm/name)" = system ] && mount -t ext4 -o ro,noload /dev/${d##*/} $ROOT
    done
fi
for p in vendor product odm; do
    mountpoint -q $ROOT/$p || mount --bind /$p $ROOT/$p
done

# A policy, once per boot: One UI's own with every domain permissive
if [ ! -e $RUN/policy-loaded ]; then
    mkdir -p $RUN/selinux
    mount -t selinuxfs selinuxfs $RUN/selinux
    sepolicy-permissive < /odm/etc/selinux/precompiled_sepolicy > $RUN/policy
    dd if=$RUN/policy of=$RUN/selinux/load bs=8M 2>/dev/null
    umount $RUN/selinux
    rm $RUN/policy
    : > $RUN/policy-loaded
    log "policy loaded"
fi

# APEX payloads (ext4 images in a zip), mounted for the container and for libhybris
mkdir -p $RUN/mnt/apex
for a in $APEXES; do
    if ! mountpoint -q $RUN/mnt/apex/$a; then
        unzip -p $ROOT/system/apex/$a.apex apex_payload.img > $RUN/$a.img
        mkdir -p $RUN/mnt/apex/$a
        mount -t ext4 -o loop,ro,noload $RUN/$a.img $RUN/mnt/apex/$a
    fi
done
cp $SHARE/apex-info-list.xml $RUN/mnt/

# The Bluetooth address: the watch's own from the efs partition with the locally
# administered bit set. With the original one a phone would take this system for
# One UI and pairing would replace One UI's keys. Without an address, no HAL.
BT=$RUN/mnt/vendor/efs/bluetooth
mkdir -p $BT $RUN/efs
if [ ! -s $BT/bt_addr ]; then
    efs=$(grep -lx PARTNAME=efs /sys/class/block/*/uevent)
    efs=${efs%/uevent}
    if mount -t ext4 -o ro,noload /dev/${efs##*/} $RUN/efs; then
        addr=$(cat $RUN/efs/bluetooth/bt_addr)
        umount $RUN/efs
        case $addr in
        [0-9A-Fa-f][0-9A-Fa-f]:*:*:*:*:*) printf '%02X:%s' $((0x${addr%%:*} | 2)) "${addr#*:}" > $BT/bt_addr ;;
        esac
    fi
    chown -R 1000:1002 $BT
fi
if [ ! -s $BT/bt_addr ]; then
    log "no Bluetooth address"
    VENDOR_RC=$(echo "$VENDOR_RC" | sed 's/ [^ ]*bluetooth[^ ]*//')
fi

pick() { # target directory, source directory, files
    t=$1 s=$2
    shift 2
    rm -rf $t
    mkdir -p $t
    for f; do cp $s/$f $t/; done
}
pick $RUN/init-system $ROOT/system/etc/init $SYSTEM_RC
mkdir -p $RUN/init-system/hw
cp $SHARE/init.rc $RUN/init-system/hw/
pick $RUN/init-system_ext $ROOT/system/system_ext/etc/init $SYSTEM_EXT_RC
pick $RUN/init-vendor /vendor/etc/init $VENDOR_RC

for d in vendor vendor/log vendor/log/hwc misc log; do
    mkdir -p $STATE/data/$d
    chown 1000:1000 $STATE/data/$d
done
mkdir -p $STATE/data/vendor/nfc
chown 1027:1027 $STATE/data/vendor/nfc
chmod 770 $STATE/data/vendor/nfc
# init.gps.rc makes them on post-fs-data; gpsd's user writes with the group "system"
for d in vendor/gps vendor/gps/sgee; do
    mkdir -p $STATE/data/$d
    chown 1000:1000 $STATE/data/$d
    chmod 771 $STATE/data/$d
done

# A fresh /dev every time: init crashes on an old property area
umount -R -l $DEV 2>/dev/null || true
mkdir -p $DEV
mount -t tmpfs -o mode=755,nosuid tmpfs $DEV
mkdir -p $DEV/binderfs $DEV/socket $DEV/graphics $DEV/input $DEV/snd $DEV/shm $DEV/pts
mount -t binder -o stats=global binder $DEV/binderfs
chmod 666 $DEV/binderfs/binder $DEV/binderfs/hwbinder $DEV/binderfs/vndbinder
ln -s pts/ptmx $DEV/ptmx
node() { # name major minor uid gid mode
    mknod $DEV/$1 c $2 $3
    chown $4:$5 $DEV/$1
    chmod $6 $DEV/$1
}
dup() { # host node, name, uid, gid, mode
    [ -c /dev/$1 ] || return 0
    node $2 $((0x$(stat -c %t /dev/$1))) $((0x$(stat -c %T /dev/$1))) $3 $4 $5
}
node null 1 3 0 0 0666
node zero 1 5 0 0 0666
node full 1 7 0 0 0666
node random 1 8 0 0 0666
node urandom 1 9 0 0 0666
node kmsg 1 11 0 1000 0660
node tty 5 0 0 0 0666
dup graphics/fb0 graphics/fb0 1000 1003 0660
dup ion ion 1000 1000 0664
dup mali0 mali0 1000 1003 0666
dup ttySAC1 ttySAC1 1002 1002 0660
dup pn547 pn547 1027 1027 0660
dup rfkill rfkill 1000 1002 0660
dup gnss_ipc gnss_ipc 1000 1000 0660
dup pmsg0 pmsg0 0 1007 0222
BOOT_ID=$(cat /proc/sys/kernel/random/boot_id)
dup ashmem ashmem 0 0 0666
dup ashmem ashmem$BOOT_ID 0 0 0666
for v in /dev/video*; do dup ${v#/dev/} ${v#/dev/} 1000 1003 0660; done

# The same for libhybris in the host system
[ -e /dev/ashmem$BOOT_ID ] || { mknod /dev/ashmem$BOOT_ID c $((0x$(stat -c %t /dev/ashmem))) $((0x$(stat -c %T /dev/ashmem))); chmod 666 /dev/ashmem$BOOT_ID; }
for d in __properties__ socket binderfs; do ln -sfn $DEV/$d /dev/$d; done
for d in binder hwbinder vndbinder; do ln -sfn $DEV/binderfs/$d /dev/$d; done
mountpoint -q /system || mount --bind $ROOT/system /system
mountpoint -q /apex || mount --rbind $RUN/mnt/apex /apex
for d in /sys/class/rfkill/*; do
    # the HAL powers the chip through it
    [ "$(cat $d/name)" = "bcm43xx Bluetooth" ] && chown 1002:1002 $d/state $d/type
done
chmod 644 /sys/devices/platform/138c0000.decon_f/vsync 2>/dev/null || true

exec lxc-start -n android -F -l INFO -o $RUN/lxc.log
