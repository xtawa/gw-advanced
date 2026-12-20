# SM-L705F Fault Recovery & Rollback Plan (Disaster Recovery)

> **Warning**: Until V1.0 hardware testing completes, **do NOT assume Wireless Download will remain available if `recovery` is corrupted**. Follow these recovery tiers strictly.

---

## Golden Rules (Never Violate)
1. **Never flash `BL`, `PIT`, `CP (modem)`, `TEE`, `efs`, or `sec_efs`**.
2. **Always keep normal Android bootable** before testing a new `recovery.img`. Never modify `boot.img` and `recovery.img` in the same test cycle!
3. **Never unplug/interrupt power during `dd`**, and always verify read-back `sha256sum` BEFORE rebooting.

---

## Recovery Scenarios & Exact Rollback Procedures

### Scenario A: Modified `recovery.img` fails to boot, loops, or black-screens (Normal Android still boots)
1. Force-reboot to normal One UI 8 Watch (hold **Upper + Lower** buttons ~8–10s until Samsung logo appears).
2. Once booted into One UI 8 Watch with BakaSU root, capture bootloader/kernel failure reason:
   ```bash
   adb shell "su -c 'cat /proc/last_kmsg'" > last_kmsg_recovery_fail.txt
   ```
3. Immediately restore verified stock `recovery.img`:
   ```bash
   adb push stock_recovery_live.img /data/local/tmp/recovery.img
   adb shell "su -c 'dd if=/data/local/tmp/recovery.img of=/dev/block/by-name/recovery bs=1048576 conv=fsync && sync'"
   adb shell "su -c 'sha256sum /dev/block/by-name/recovery'"
   # Must equal fa2ddaf70b1728d0afa0e01f4f75dcb308d73d87ebbd9509ad4c78b80eeb1dc9
   ```

### Scenario B: `gw_ui` black screen / unresponsive, but Wi-Fi ADB works
1. Connect over Wi-Fi ADB (`adb connect <IP>:5555`).
2. Pull diagnostics: `adb pull /tmp/gw_ui.log /tmp/gw_wifiadb.log /tmp/gw_power.state` and `adb shell dmesg > dmesg.txt`.
3. Either switch to stock UI (`adb shell setprop ctl.start recovery`) or restore stock `recovery.img` using `recovery/wifi/gw_adb_backup.sh restore <IP>:5555 recovery stock_recovery_live.img --confirm-write`.

### Scenario C: Normal Android fails to boot, Wireless Download still boots
1. Enter **Wireless Download Mode** via bootloader key sequence.
2. Connect host PC to the watch's `SM-L705F-XXXX` Wi-Fi AP.
3. Launch **Brokkr Flash** (or NetOdin) and flash the original stock `AP_L705FXXS3BZF4...tar.md5` (or stock `boot.img` tar) — **matching or newer binary revision (`>= 3`)**.

### Scenario D: Worst-Case Common-Mode Failure (Neither Android nor Recovery/Wireless Download boots)
- **Prevention**: Avoided completely by Golden Rule #2 (never modify `boot` and `recovery` simultaneously; always confirm normal Android boots cleanly with BakaSU root before touching `recovery`).
- **Hardware fallback**: If both `boot` and `recovery` were ever broken simultaneously, SM-L705F lacks a user-accessible USB port and would require Samsung service jig / pogo-pin UART/USB fixture. Therefore **Golden Rule #2 is mandatory**.
