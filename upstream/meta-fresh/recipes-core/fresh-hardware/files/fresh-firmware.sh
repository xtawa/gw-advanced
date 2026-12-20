#!/bin/sh
# Answers the kernel's firmware request of this uevent, as Android's ueventd
# does. A request that is not answered to the end runs into the kernel's timeout.
set -e
dir=/sys$DEVPATH
image=/vendor/firmware/${FIRMWARE##*/}
[ -r "$image" ]
echo 1 > "$dir/loading"
dd if="$image" of="$dir/data" bs=4096 conv=notrunc 2> /dev/null
echo 0 > "$dir/loading"
