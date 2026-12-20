# meta-fresh

[AsteroidOS](https://asteroidos.org) for the Samsung Galaxy Watch 4 44 mm (SM-R870), as a Yocto layer. It runs
next to One UI 6: the system starts from a DSU slot and a restart goes back to One UI.

- display, touch, buttons, touch bezel, vibration, speaker
- volumes of their own for media, notifications, the assistant and the alarm
- Wi-Fi, Bluetooth and internet through the phone
- heart rate, motion, pressure, light and step sensors, GNSS
- always-on display drawn by the sensor hub, deep sleep
- gesture keyboard
- cycling computer, Spotify player and charge limit as apps

## Requirements

- A Samsung Galaxy Watch 4 (SM-R870) with One UI 6 from
  [gw4-oneui6-downgrade](https://github.com/NoszonyLab/gw4-oneui6-downgrade) and the kernel from
  [gw4-kernel-4.19](https://github.com/NoszonyLab/gw4-kernel-4.19), branch `r870-asteroid-bl2`.
- Root, to put the image into a DSU slot.
- A way back: [galaxy-watch-wifi-recovery](https://github.com/NoszonyLab/galaxy-watch-wifi-recovery) on the
  recovery partition.

Nothing of Samsung's is in this repository or in the image: its system, vendor, init scripts, APEXes and
SELinux policy are read from the watch's partitions at run time.

## Build

Add this layer and those of the apps to `bblayers.conf` of an AsteroidOS build (`MACHINE=fresh`):

| Layer | What it is |
|---|---|
| `meta-fresh` | this repository |
| `layer/` of [asteroid-ride](https://github.com/NoszonyLab/asteroid-ride) | cycling computer |
| `layer/` of [asteroid-phone-link](https://github.com/NoszonyLab/asteroid-phone-link) | internet through the phone |
| `layer/` of [asteroid-gw4-aod-offload](https://github.com/NoszonyLab/asteroid-gw4-aod-offload) | always-on display |
| `layer/` of [asteroid-glide](https://github.com/NoszonyLab/asteroid-glide) | gesture keyboard |

```sh
bitbake asteroid-image
```

To start it, write the image to a DSU slot with `IImageService` and arm a one-shot boot with
`gsi_tool enable -s -d <slot>`.

## Recipes

| Recipe | What it does |
|---|---|
| `fresh-stage1` | `/system/bin/init` of the slot: from Android's first-stage init to systemd |
| `fresh-android` | One UI's init, service managers and HALs in an LXC container |
| `fresh-ssh` | SSH in the settings: on and off, password, keys |
| `fresh-setup` | Wi-Fi, connman, logs on `/cache/asteroid` |
| `fresh-hardware` | vibration, touch bezel, buttons, swap in zram, firmware and frequency boost for audio |
| `fresh-sensors` | heart rate, motion, pressure and light from the sensor hub for sensorfw |
| `fresh-gnss` | position, speed, altitude and satellites on D-Bus from the vendor's GNSS HAL |
| `libhybris`, `qt6-qpa-hwcomposer-plugin`, `asteroid-launcher` | Samsung's display and buttons |

## License

GPL-2.0-or-later, see [`LICENSE.md`](LICENSE.md).
