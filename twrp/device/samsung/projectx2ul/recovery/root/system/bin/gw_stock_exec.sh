#!/system/bin/sh
#
# Copyright (C) 2026 GW-Advanced Project
# SPDX-License-Identifier: Apache-2.0
#
# Execute an ABI-isolated Android 16 stock recovery binary from /system/stock16/bin
# using its matching Android 16 shared libraries in /system/stock16/lib while
# keeping TWRP 12.1's Bionic core runtime (libc/libm/libdl/linker) intact.
# Verified via readelf -V: all SM-L705F stock binaries & libs require <= LIBC_R.
#

if [ "$#" -lt 1 ]; then
    echo "usage: gw_stock_exec.sh <binary> [args...]" >&2
    exit 2
fi

tool="$1"
shift

case "$tool" in
    */*|..|.)
        echo "gw_stock_exec: invalid tool name: $tool" >&2
        exit 2
        ;;
esac

bin="/system/stock16/bin/$tool"
if [ ! -x "$bin" ]; then
    echo "gw_stock_exec: missing executable $bin" >&2
    exit 127
fi

export LD_LIBRARY_PATH="/system/stock16/lib:/system/lib"
exec "$bin" "$@"
