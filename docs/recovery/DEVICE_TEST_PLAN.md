# SM-L705F Real-Device Test Plan (V0.9 → V1.0 Gate)

> **Status**: Candidate `v0.9-rc3` is **OFFLINE-TESTED ONLY** and **NOT YET DEVICE-VERIFIED**.
> **Rule**: Do NOT mark V1.0 or claim reliable unbrick capability until EVERY P0 gate below passes on physical SM-L705U/SM-L705F hardware.

---

## Pre-Flight Checklist (Mandatory Before Any Write)
1. Confirm normal One UI 8 Watch (`L705FXXS3BZF4`) boots cleanly with working **BakaSU root** (`su -c id` returns `uid=0`) and wireless ADB enabled.
2. Confirm watch battery **>= 60%** (and wireless charging puck available on desk).
3. Back up live partitions from rooted Android before touching `recovery`:
   - `dd if=/dev/block/by-name/recovery of=/sdcard/stock_recovery_live.img bs=1048576`
   - Pull to PC and verify `sha256sum` matches stock `fa2ddaf70b1728d0afa0e01f4f75dcb308d73d87ebbd9509ad4c78b80eeb1dc9`.
   - Also back up `vbmeta` and `misc` read-only.
4. Prepare `/cache/gw-recovery/` from rooted Android (**mandatory for Wi-Fi ADB because stock SM-L705F `adbd` hardcodes `auth_required=1`**):
   - `adb_keys`: Copy your workstation `~/.android/adbkey.pub` to `/cache/gw-recovery/adb_keys` (`0644`).
   - `wpa.conf` (optional): Home/lab 2.4 GHz / 5 GHz WPA2 network config (`0600`).
5. Keep full stock `SAMFW.COM_SM-L705F_TGY_L705FXXS3BZF4_fac.zip` + Brokkr Flash ready on host PC.

---

## Stage 1: Safe Flash & Boot Gate (AVB/SVB & DEFEX Verification)
1. Flash `recovery-sm-l705f-v0.9-rc3-avb-testkey.img` (Hypothesis A) to `/dev/block/by-name/recovery` **from rooted Android via `dd`** (NOT NetOdin) and verify read-back `sha256sum` matches exact candidate hash.
2. Reboot to recovery (`su -c 'reboot recovery'`).
   - **If SBOOT rejects recovery**: Watch falls back or reboots to normal Android. Inspect `/proc/last_kmsg` from rooted Android to see exact `avb_slot_verify` / `SecureBoot` error, then test `recovery-sm-l705f-v0.9-rc3-unsigned.img` (Hypothesis B) before ever considering `vbmeta` changes.
3. Observe screen & network:
   - If `gw_ui` renders 480×480 status screen → **PASS Display Gate** (check `/tmp/gw_ui.log` for DRM vs fbdev).
   - If screen stays black but Wi-Fi ADB connects → inspect `/tmp/gw_ui.log`, `/tmp/gw_wifiadb.log`, and `dmesg | grep -iE 'avc|defex|drm|fb'`!
   - **If DEFEX killed `gw_ui` or `gw_wifiadb.sh`**: Record exact `dmesg` DEFEX line, then rebuild candidate with `--kernel <bakasu-defex-free-Image>` (preserving stock module cert `f2fcac75...`).
   - **If SELinux AVC blocked a service**: Capture `dmesg | grep 'avc: denied'`, add minimal rule to `recovery/sepolicy/rules.conf` (or temporarily test `--sepolicy-mode=diag-permissive` to harvest all AVCs in one boot).

---

## Stage 2: Functional Verification Gates (Must ALL Pass for V1.0)

| Gate | Test Procedure | Pass Criteria |
|---|---|---|
| **G1: Wi-Fi STA & AP** | Test STA join with `wpa.conf`, DHCP IP + DNS ping; disconnect router → confirm auto-reconnect & AP fallback (`GWULTRA-REC-XXXX` WPA2-PSK). | Valid IPv4, RSSI updates in UI, clean failover to AP (`192.168.49.1`), no `scsc_wlan` crash. |
| **G2: Authenticated Wi-Fi ADB** | Connect with authorized key (`adb connect <IP>:5555`); test connection from a **second host without key** (must be rejected!). Run `adb shell id`, `adb pull`, `gw_adb_backup.sh backup boot test_boot.img`. | Authorized host gets maintenance shell + bit-exact SHA256 partition backup; unauthorized host denied. |
| **G3: Wireless Download (NetOdin) Preservation** | Reboot via bootloader Wireless Download combo AND via UI `"Wireless Download"` menu. | Yellow Samsung Wireless Download screen appears, `SM-L705F-XXXX` AP starts, Brokkr/NetOdin detects device, `gw_wifiadb.sh` log shows clean yield (`WIRELESS_DOWNLOAD`). |
| **G4: Stock Recovery Hand-off** | Select `"Stock Recovery"` in `gw_ui` menu. | `gw_ui` releases DRM/fbdev master; stock Samsung recovery menu renders and responds to buttons. |
| **G5: Physical Buttons & Touch** | Press Upper key, Lower key, **Quick Button**, long-press Power, and screen tap zones; read `/tmp/gw_ui.log`. | Record exact verified `ev.code` for Quick Button; confirm all menus and confirmation dialogs work; confirm 120s idle blank keeps Wi-Fi ADB alive. |
| **G6: Battery & CPS4019 Wireless Charging** | Place watch on wireless charger in recovery for 15 minutes during idle AND during sustained `adb pull`. Record `/tmp/gw_power.state` & raw `/sys/class/power_supply/*`. | `wireless/online=1` only when on puck (0 off puck); verify `current_now` sign convention; confirm battery % increases (or document exact thermal/net-current limit); confirm temperature stays safely < 46 °C and hardware thermal protection remains active. |
