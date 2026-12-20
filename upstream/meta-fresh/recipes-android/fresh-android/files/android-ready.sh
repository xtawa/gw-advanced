#!/bin/sh
# Waits until the graphics allocator of the Android container is registered.
i=0
while [ $i -lt 60 ]; do
    if [ "$(lxc-attach -n android --clear-env -- /system/bin/getprop init.svc.vendor.gralloc-v1 2>/dev/null)" = running ] &&
        lxc-attach -n android --clear-env -- /system/bin/service list 2>/dev/null | grep -q graphics.allocator; then
        : > /run/fresh/android/ready
        exit 0
    fi
    sleep 1
    i=$((i + 1))
done
echo "android-ready: no allocator after 60 s"
exit 1
