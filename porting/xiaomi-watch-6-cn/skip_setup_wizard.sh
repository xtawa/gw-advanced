#!/system/bin/sh
# Optional ADB helper: skip Xiaomi Watch 6 MiWearSetupWizard and enter HyperOS 4.0 Home directly
# Usage (from host over Wi-Fi ADB :5555):
#   adb shell sh /data/local/tmp/skip_setup_wizard.sh
set -eu
settings put global device_provisioned 1
settings put secure user_setup_complete 1
settings put secure setup_wizard_has_run 1
settings put global setup_skipped 1
setprop mcu.persist.setup_wizard 1 || true
setprop persist.setup_wizard 1 || true
am force-stop com.xiaomi.miwear.setupwizard || true
am start -a android.intent.action.MAIN -c android.intent.category.HOME || true
echo "[DONE] HyperOS 4.0 SetupWizard skipped -> Home launched."
