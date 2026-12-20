# SM-L705F Wireless Download (NetOdin / Brokkr) Preservation Analysis

## 1. Exact Wireless Download Architecture `[Static-Verified]`

Static dissection of `recovery.img` proves that Samsung's yellow **"DOWNLOAD MODE / Wireless-download"** screen is **NOT** executed inside `sboot.bin` — it runs inside the **`recovery` partition** using the same `6.1.134` kernel, DTB/DTBO, and ramdisk:

1. **Bootloader hand-off**: Bootloader boots `recovery.img` with `ro.boot.wirelessd=1` (or `2`) and/or a `misc` BCB command.
2. **Init (`init.rc` & `init.recovery.s5e5535.rc`)**:
   - `init.recovery.s5e5535.wlbt.rc` loads `rfkill.ko`, `cfg80211.ko`, and `scsc_wlan.ko`.
   - `on fs && property:ro.boot.wirelessd=1` (and `=2`) grants `0600` permissions on `/dev/block/mmcblk0`, `bota`, `steady`, `debug`.
   - `service recovery /system/bin/recovery` starts automatically; `service wirelessd /system/bin/wirelessd` is declared `disabled` in `u:r:wirelessd:s0`.
3. **Recovery → `wirelessd`**:
   - `/system/bin/recovery` (`bootable/recovery/wirelessd/wirelessd.cpp`) checks `ro.boot.wirelessd` and spawns `/system/bin/wirelessd`.
   - `/system/bin/wirelessd` links `/system/lib/libwifimf.so` which manages `wlan0` via `/system/bin/hostapd` (`/vendor/etc/wifi/hostapd.conf`), `192.168.49.1/24`, `/system/bin/dhcpd` (`/vendor/etc/wifi/dhcpd.conf`), and `/system/bin/mf_supplicant` + `/system/bin/dhcp` (`/system/bin/udhcp_script.mf`).
   - `wirelessd` speaks the Odin protocol directly and performs Samsung signature & rollback verification (`check_signature`, `[EFUSE] RB Count`, `KERNEL RB count`, `SYSTEM RB count`) before writing `/dev/block/mmcblk0`.

---

## 2. Three Independent Recovery Paths & Shared Failure Modes

| Path | Trigger | Active Components | Isolation Guarantees |
|---|---|---|---|
| **Path 1: GW-Advanced Wi-Fi Recovery** | Normal recovery boot (`ro.boot.wirelessd` empty/0) | `gw_wifiadb.sh` + `gw_powerd.sh` + `gw_ui` + `adbd` (TCP 5555) | Uses dedicated `gw_udhcp.sh` & `gw_ap.conf`; leaves stock `recovery`, `wirelessd`, `libwifimf.so`, `hostapd.conf`, `udhcp_script.mf` untouched. |
| **Path 2: Stock Samsung Recovery** | Menu entry `"Stock Recovery"` in `gw_ui` | `gw_ui` drops DRM master, closes display, calls `setprop ctl.start recovery` | Stock `/system/bin/recovery` binary & resources (`res/`) are 100% unmodified in the ramdisk. |
| **Path 3: Stock Wireless Download (NetOdin / Brokkr)** | Bootloader key combo / `reboot,download` / `ro.boot.wirelessd=1\|2` | Stock `recovery` → `wirelessd` → `libwifimf.so` | `gw_wifiadb.sh` checks **4 independent signals** (`ro.boot.wirelessd`, `pidof wirelessd`, `misc` BCB, `/proc/cmdline`) before touching `recovery`, display, or `wlan0`, and exits `0` immediately. |

### Shared Failure-Mode Warning (Honest Assessment)
Because **Paths 1, 2, and 3 all live in PIT Partition 21 (`recovery`)**:
- **Common-mode risk**: If `sboot.bin` refuses to boot a modified `recovery.img` (AVB/SVB mismatch) OR if the recovery kernel/init crashes before `recovery` starts, **Wireless Download will also fail to boot**.
- **No Unverified Unbrick Claim**: Until verified on real SM-L705F hardware, this recovery MUST NOT be claimed as a guaranteed unbrick mechanism.
- **Mandatory Flashing Rule**: Flash candidate `recovery.img` **only from a bootable rooted Android session (`dd`)** with read-back SHA256 verification so that if recovery fails to boot, normal Android remains bootable to restore stock `recovery.img`!
