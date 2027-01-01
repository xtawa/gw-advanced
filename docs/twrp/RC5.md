# SM-L705F TWRP rc5 test plan

Use the default build for Wi-Fi testing. Record the Wi-Fi page after 45 seconds. A missing status file appears as “Wi-Fi: no service”. Check init.svc.gw_wifiadb and /tmp/gw_wifiadb.log in that case. For “No wlan0”, check module loading and SCSC firmware messages in dmesg. For “AP start failed”, check /tmp/gw_hostapd.log. Reconnect can start a stopped supervisor. Test station association, fallback AP discovery, client DHCP, authenticated ADB and NetOdin separately. The UI checks daemon liveness and interface address. Radio visibility still requires an external client.

While /cache is mounted writable, /cache/gw-recovery/wifi.status stores the last 16 state transitions without SSIDs, passwords or client addresses. The full /tmp/gw_net.state includes AP credentials. Do not share it.

## Experimental Android 11 DSU file encryption

Only select dsu_fbe_lab in the build workflow for a separate clean build tree. Choose ext4 or f2fs matching the actual DSU mount. For local builds run the following before lunch, pointing at the disposable device tree.

    python3 twrp/tools/configure_dsu_fbe.py /path/to/twrp_src/device/samsung/projectx2ul ext4

The generated dsu-fbe.fstab selects upstream TWRP FBE support and replaces the physical data target with /dev/block/mapper/userdata_gsi. It requests a read-only mount with no journal replay or roll-forward, for the AES-XTS/CTS v2 profile only. The build does not create a mapper, initialize metadata, install Samsung KeyMint services or handle credentials itself. A normal cold recovery boot may have no such mapping. A missing mapper, an encrypted metadata layer or an incompatible hardware service can prevent access even with the correct screen credential. Never format data to resolve those failures.

Check mapper availability and /tmp/recovery.log locally before testing the native TWRP unlock screen. Confirm a known non-sensitive file under /data/media/0 can be opened after legitimate unlock. Mount success alone does not demonstrate CE unlock. No hardware decryption result is available yet. Do not use this experiment for Samsung Android 16 userdata.
