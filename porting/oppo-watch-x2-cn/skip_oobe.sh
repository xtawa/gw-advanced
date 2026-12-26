#!/system/bin/sh
# =============================================================================
# Optional One-Tap ColorOS Watch OOBE Skip Helper (OWW251 DSU)
#
# Executes HeySetupWizard's official finishSetupWizard (z0.j.i) provisioning
# sequence to enter the ColorOS Watch watchface/desktop directly while keeping
# Bluetooth ON and preserving "设置 -> 其他设置 -> 配对新手机" (OtherSettingActivity
# automatically re-enables com.heytap.wearable.oobe when launching MigrateQRCode).
#
# Run inside ColorOS Watch DSU (via Wi-Fi ADB :5555 or watch terminal):
#   sh /sdcard/skip_oobe.sh
# =============================================================================
set -eu

export PATH=/system/bin:/vendor/bin:/data/adb/ksu/bin:/data/adb/ap/bin:/data/adb/magisk:/sbin:/usr/bin:/bin

if [ "$(id -u)" -ne 0 ]; then
    exec su -c "/system/bin/sh '$0'"
fi

echo "[INFO] Marking ColorOS Watch OOBE setup complete (official z0.j.i sequence)..."
/system/bin/cmd settings put global oobe_skip_update_mcu 1
/system/bin/cmd settings put global device_provisioned 1
/system/bin/cmd settings put secure user_setup_complete 1
/system/bin/cmd settings put secure tv_user_setup_complete 1
/system/bin/cmd settings put secure setup_wizard_state 2
/system/bin/cmd settings put secure setup_wizard_skip_state 1

# Disable OOBE boot intercept (Settings -> 其他设置 -> 配对新手机 automatically
# calls setApplicationEnabledSetting(ENABLED) when tapped later).
/system/bin/pm disable com.heytap.wearable.oobe >/dev/null 2>&1 || \
    /system/bin/cmd package disable-user --user 0 com.heytap.wearable.oobe >/dev/null 2>&1 || true

# Ensure Bluetooth stays enabled for Settings pairing / OAF
/system/bin/cmd settings put global bluetooth_on 1 >/dev/null 2>&1 || true
/system/bin/svc bluetooth enable >/dev/null 2>&1 || true

echo "[INFO] Launching ColorOS Watch Launcher..."
/system/bin/am start -a android.intent.action.MAIN -c android.intent.category.HOME \
    -n com.heytap.wearable.launcher/.Launcher --ez extra_show_watch true >/dev/null 2>&1 || \
    /system/bin/am start -n com.heytap.wearable.launcher/.Launcher >/dev/null 2>&1 || true

echo "[PASS] Entered ColorOS Watch desktop! You can pair anytime via: 设置 -> 其他设置 -> 配对新手机"
