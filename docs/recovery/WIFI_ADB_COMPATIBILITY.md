# SM-L705F Wi-Fi (`scsc_wlan`) & Wireless ADB Compatibility Report

## 1. Wi-Fi Hardware & Stock Recovery Stack `[Static-Verified]`

Unlike Galaxy Watch 4 (Broadcom/Infineon `dhd`/`ifxdhd.ko`), Galaxy Watch Ultra (`SM-L705F` / Exynos W1000) uses **Samsung S.LSI SCSC Maxwell (`mx140`)**:

- **Kernel modules (already bundled & loaded by `vendor/etc/init/init.recovery.s5e5535.wlbt.rc`)**:
  1. `/system/lib/modules/rfkill.ko`
  2. `/lib/modules/cfg80211.ko`
  3. `/lib/modules/scsc_wlan.ko` (plus platform dependencies `scsc_platform_mif.ko`, `scsc_mx.ko`, `scsc_logring.ko`, `scsc_log_collection.ko`, `scsc_mmap.ko`)
- **Firmware (already bundled in recovery ramdisk)**:
  - `vendor/firmware/wifi/mx140_evt0.0.bin`, `mx140_evt0.1.bin`
  - `mx140_evt0.{0,1}_{common,wlan,wlan_sw}.hcf`, `slsi_reg_database.bin`, `platform.txt`
- **Stock userspace daemons reused**:
  - `mf_supplicant` & `mf_cli` (nl80211 STA client + control socket)
  - `hostapd` (WPA2-PSK CCMP SoftAP)
  - `dhcp` (udhcpc client, paired with our dedicated `/system/bin/gw_udhcp.sh` for IP + default route + DNS)
  - `dhcpd` (udhcpd server using stock `/vendor/etc/wifi/dhcpd.conf`, subnet `192.168.49.0/24`)

### `wlan0` vs `wlan1` AP Mode Mitigation
- `stock.config` sets `CONFIG_SCSC_AP_INTERFACE_NAME="wlan1"` and `CONFIG_SCSC_WLAN_MHS_STATIC_INTERFACE=y`.
- However, stock `vendor/etc/wifi/hostapd.conf` and `libwifimf.so` bind `hostapd` to `wlan0`.
- Therefore `gw_wifiadb.sh` starts `hostapd` on `wlan0` first (matching stock `wirelessd`) and automatically retries on `wlan1` if `hostapd` fails on `wlan0` and `/sys/class/net/wlan1` exists. `[Pending-Device]`

### MAC Address & DNS Behavior
- `CONFIG_SCSC_WLAN_MAC_ADDRESS_FILENAME="/efs/wifi/.mac.info"`. In recovery `/efs` is not mounted by default; `scsc_wlan` may generate a fallback MAC. `gw_wifiadb.sh` registers DHCP hostname `gw-ultra-rec` and displays the live IPv4 address prominently on screen.

---

## 2. Wireless ADB Security & Reliability Architecture

| Requirement | Implementation in GW-Advanced | Status |
|---|---|---|
| **No default unauth root ADB on untrusted LAN** | `prop.default` keeps **`ro.adb.secure=1`** by default. Authorized developer RSA keys are provisioned via `/cache/gw-recovery/adb_keys` or build-time `--adb-key`. | `[Implemented]` `[Offline-Tested]` |
| **Root maintenance shell after auth** | `ro.secure=0` and `ro.debuggable=1` allow `adbd` (`--root_seclabel=u:r:su:s0`) to serve a root shell **after** key authentication succeeds. | `[Implemented]` `[Pending-Device]` |
| **Fallback WPA2-PSK AP** | When STA is unconfigured or unreachable, generates persistent random SSID `GWULTRA-REC-XXXX` + 11-char WPA2-PSK CCMP passphrase stored in `/cache/gw-recovery/` (`0700`). | `[Implemented]` `[Offline-Tested]` |
| **Auto-reconnect & watchdog** | Persistent 5s loop monitors `mf_cli signal_poll` RSSI, IPv4 carrier, and `adbd` PID; retries STA up to 3× before failing over to AP; never exits so `init` does not kill the service process group. | `[Implemented]` `[Offline-Tested]` |
| **Safe large partition transfers** | `recovery/wifi/gw_adb_backup.sh` avoids `adb exec-in` truncation by transferring via `adb push`/`pull` into `/tmp` with mandatory pre-write and read-back SHA256 checks + protected partition blocklist. | `[Implemented]` `[Offline-Tested]` |
