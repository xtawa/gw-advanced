#!/bin/sh
# Starts and stops the GNSS processes of the Android container.
ANDROID="lxc-attach -n android --clear-env --"
SERVICES="sec_gnss_service gpsd"

running() { lxc-info -n android -s 2>/dev/null | grep -q RUNNING; }
prop() { $ANDROID /system/bin/getprop "$1" 2>/dev/null; }

case $1 in
start)
    running || { echo "the Android container does not run"; exit 1; }
    for s in $SERVICES; do
        $ANDROID /system/bin/setprop ctl.start $s || exit 1
    done
    ;;
stop)
    if running; then
        for s in $SERVICES; do
            $ANDROID /system/bin/setprop ctl.stop $s
        done
        for s in $SERVICES; do
            i=0
            while :; do
                case $(prop init.svc.$s) in stopped | "") break ;; esac
                i=$((i + 1))
                [ $i -lt 50 ] || { echo "$s does not stop"; break; }
                sleep 0.2
            done
        done
    fi
    # always: the core keeps its power after gpsd
    exec /usr/libexec/fresh-gnss/off
    ;;
*)
    echo "usage: $0 start|stop"
    exit 2
    ;;
esac
