#!/bin/sh
# Swap in compressed memory: half of the RAM (uncompressed size), lz4
set -e
Z=/sys/block/zram0
case $1 in
start)
    echo lz4 > $Z/comp_algorithm
    awk '/^MemTotal:/ { printf "%dK\n", $2 / 2 }' /proc/meminfo > $Z/disksize
    mkswap /dev/zram0 > /dev/null
    swapon -p 100 /dev/zram0
    ;;
stop)
    swapoff /dev/zram0
    echo 1 > $Z/reset
    ;;
esac
