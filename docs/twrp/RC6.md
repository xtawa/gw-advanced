# SM-L705F TWRP rc6 verification

Use a clean TWRP build with all seven patches. rc6 deliberately keeps the panel lit at 12/255 under the lock overlay. This is a low-brightness workaround, not panel suspend. Confirm that idle timeout and the power button each lock the UI, a short press or touch restores brightness, and the slider remains locked until swiped. Test Arm Web, Disarm Web and PIN rotation repeatedly. A reboot after a long press alone cannot distinguish a system crash from a forced restart. Compare /proc/uptime over an authorized ADB connection before and after the event. Check /sys/fs/pstore after a reset if the kernel recorded it.

## Direct ADB

In AP mode the watch is 192.168.49.1. Addresses .20 through .23 belong to clients. In STA mode use the IP shown on the watch. The UI appends the configured TCP port (default 5555) when adbd is running and a wildcard listener is present. Use adb connect with that endpoint, or enter the address manually in WearOS Toolbox. The Web PIN is not an ADB pairing code. Arm Web and discovery are unnecessary.

For direct access from known computers, supply one or more lines of Android adbkey.pub in GW_ADB_PUBLIC_KEYS at packaging time (optional Actions secret of the same name). Never supply the private adbkey. Only use a personal build for this option. An existing /cache/gw-recovery/adb_keys list takes precedence over baked keys. The app on a phone has its own ADB identity and needs its own public key. A stock Android wireless-debugging pairing port does not identify the Recovery endpoint. ADB authentication stays enabled.

A key in the recovery image remains trusted on subsequent boots unless overridden by the cache list. Rebuild without the key to permanently remove it. Do not publish a personalized image.
