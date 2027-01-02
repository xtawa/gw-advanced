#!/system/bin/sh
# Launches the zero-polling Wi-Fi NetworkRequest keepalive daemon for Pixel Watch 5 DSU.
# Keeps wlan0 connected indefinitely for LAN/ADB when direct Wi-Fi cannot pass Google's
# captive-portal check, while preserving Bluetooth COMPANION_PROXY as the Active Default Network.
# Disable anytime via: setprop persist.gw_port.wifi_keepalive 0
export CLASSPATH=/system/framework/gw_wifi_keepalive.jar
exec /system/bin/app_process -Xusejit:false -Xms1m -Xmx8m /system/bin com.gwadvanced.pw5.GwWifiKeepalive
