# Hardware (SM-R870)

## Recovery partition

| Item | Value |
|---|---|
| Partition | `/dev/block/by-name/recovery` (`mmcblk0p19`) |
| Image size | 55 574 528 bytes |
| Boot image | header version 2, kernel gzip, ramdisk `lz4_legacy`, with `dtb` and `recovery_dtbo` |
| Stock `R870XXS2JZG3` recovery, SHA-256 | `f33cfb9bc6fc5909b14d0a5ef4ddc2edab8797b5341b0d207a450e874b69a809` |

## Hardware seen from recovery

| Item | Value |
|---|---|
| Display | `/dev/graphics/fb0`, 450×450, 32 bpp, virtual 450×900, stride 1800; no `/dev/dri` |
| Backlight | `/sys/class/backlight/panel` |
| Upper key | `s2mpw03-power-keys`, `KEY_POWER` |
| Lower key | `gpio_keys`, `KEY_APPSELECT` |
| Wrist motion | `LPM_MOTION`, `KEY_HOMEPAGE` (ignored by the menu) |
| Touch | `sec_touchscreen`, `BTN_TOUCH` |
| Wi-Fi | `dhd`/`ifxdhd`/`bcm43xx` modules from `modules.load.recovery` |
