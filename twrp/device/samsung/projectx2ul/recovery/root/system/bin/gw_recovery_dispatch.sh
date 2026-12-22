#!/system/bin/sh
#
# Copyright (C) 2026 GW-Advanced Project
# SPDX-License-Identifier: Apache-2.0
#
# Dual-Mode Recovery Dispatcher for Samsung Galaxy Watch Ultra (SM-L705F)
# Installed at /system/bin/recovery during build post-processing (moving the
# compiled TWRP binary to /system/bin/recovery_twrp).
#
# Safety guarantee on USB-less Galaxy Watch:
#   - When bootloader enters Wireless Download (NetOdin / Brokkr,
#     ro.boot.wirelessd=1 or 2), dispatch immediately to the unmodified
#     stock Android 16 recovery binary (/system/stock16/bin/recovery)
#     so Samsung NetOdin stays 100% functional as an unbrickable lifeline.
#   - Otherwise, launch real TWRP (/system/bin/recovery_twrp).
#

wd_prop="$(getprop ro.boot.wirelessd 2>/dev/null)"
if [ "$wd_prop" = "1" ] || [ "$wd_prop" = "2" ]; then
    echo "gw_recovery_dispatch: ro.boot.wirelessd=$wd_prop -> stock NetOdin recovery" > /dev/kmsg 2>/dev/null || true
    exec /system/bin/gw_stock_exec.sh recovery "$@"
fi

if [ -x /system/bin/recovery_twrp ]; then
    echo "gw_recovery_dispatch: launching TWRP (/system/bin/recovery_twrp)" > /dev/kmsg 2>/dev/null || true
    exec /system/bin/recovery_twrp "$@"
fi

# Emergency fallback if recovery_twrp is ever missing
echo "gw_recovery_dispatch: WARN recovery_twrp missing, falling back to stock recovery" > /dev/kmsg 2>/dev/null || true
exec /system/bin/gw_stock_exec.sh recovery "$@"
