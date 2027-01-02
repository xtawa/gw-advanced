package com.miwear.server;

import android.bluetooth.BluetoothAdapter;
import android.content.Context;
import android.provider.Settings;
import android.util.Log;
import java.lang.reflect.Method;
import java.util.HashMap;
import java.util.Locale;
import java.util.Map;

/**
 * Manages virtual MCU property storage and Xiaomi Watch 6 (lingxi) device
 * identity for HyperOS 4.0 SettingsListSync queries when running without a
 * physical Vela/BES2700 co-processor.
 */
public final class McuSettingsStore {
    private static final String TAG = "McuSettingsStore";

    // Xiaomi Watch 6 eSIM CN (lingxi, M2609W1, miwear.watch.q61lte) PID verified
    // from physical Watch 6 pairing QR (redir=34487 = 0x86B7). Override via
    // persist.sys.miwear.pid (e.g. 22326 for Watch 5) / persist.sys.miwear.model.
    public static final int DEFAULT_MIWEAR_PID = 0x86B7; // 34487
    public static final String DEFAULT_MIWEAR_MODEL = "miwear.watch.q61lte";
    public static final String DEFAULT_WATCH_MODEL = "M2609W1";
    public static final String DEFAULT_WATCH_PRODUCT = "lingxi";
    public static final String DEFAULT_WATCH_DID = "1173098916";
    public static final String DEFAULT_FW_VERSION = "2.0.100";

    private static final Map<String, String> DEFAULTS = new HashMap<>();

    static {
        DEFAULTS.put("persist.screen.wrist_tilt_enable", "1");
        DEFAULTS.put("persist.screen.wrist_tilt_mode", "0");
        DEFAULTS.put("persist.screen.wrist_tilt_duration", "5000");
        DEFAULTS.put("persist.screen.wrist_display", "1");
        DEFAULTS.put("persist.screen.dimmer_timeout", "10000");
        DEFAULTS.put("persist.screen.back_home_time", "10000");
        DEFAULTS.put("persist.screen.brightness_value", "100");
        DEFAULTS.put("persist.screen.auto_brightness", "1");
        DEFAULTS.put("persist.screen.aod_mode", "0");
        DEFAULTS.put("persist.screen.aod_duration", "0");
        DEFAULTS.put("persist.screen.touch_single_click", "1");
        DEFAULTS.put("persist.smart_assistant.first_launch", "false");
        DEFAULTS.put("persist.smart_assistant.main_switch", "1");
        DEFAULTS.put("persist.smart_assistant.home_reminder_sw", "1");
        DEFAULTS.put("persist.important_tip_switch", "1");
        DEFAULTS.put("persist.disturb_manual_state", "0");
        DEFAULTS.put("persist.disturb_state", "0");
        DEFAULTS.put("persist.disturb_type", "0");
        DEFAULTS.put("persist.music_output_ap", "1");
        DEFAULTS.put("persist.show_android_media", "1");
        DEFAULTS.put("notify_unread_mcu", "0");
        DEFAULTS.put("system.sleepmode", "0");
        DEFAULTS.put("persist.miwear.priv.policy", "1");
        DEFAULTS.put("persist.private.user_experience_improve_plan", "0");
        DEFAULTS.put("persist.gesture_switch_state", "0");
        DEFAULTS.put("persist.system_time_format", "24");
        DEFAULTS.put("persist.locale", "zh-CN");
        DEFAULTS.put("persist.system_tz", "Asia/Shanghai");
        DEFAULTS.put("persist.media.MuteMode", "0");
        DEFAULTS.put("persist.media.RingVolume", "4");
        DEFAULTS.put("persist.media.AlarmVolume", "4");
        DEFAULTS.put("persist.media.MediaVolume", "4");
        DEFAULTS.put("audio.safevolume.state", "0");
        DEFAULTS.put("persist.vibration.mode", "2");
        DEFAULTS.put("persist.vibration_disable", "0");
        DEFAULTS.put("persist.reminder_manager.offbody_mode", "1");
        DEFAULTS.put("persist.charge.disabled", "0");
        DEFAULTS.put("persist.miwearsettings.airplane_mode_on", "0");
        DEFAULTS.put("persist.vitality_index_model", "1");
        DEFAULTS.put("persist.shake_wrist_operation", "0");
        DEFAULTS.put("persist.flip_wrist_operation", "0");
        DEFAULTS.put("persist.snap_operation", "0");
        DEFAULTS.put("persist.reddot_notify_model", "1");
        DEFAULTS.put("persist.longpress.watch_face", "1");
        DEFAULTS.put("persist.notifications_auto_screen", "1");
        DEFAULTS.put("persist.access_gesture_tutorial", "0");
        DEFAULTS.put("persist.miwear_auto_mode_switch", "0");
        DEFAULTS.put("persist.power.off", "0");
        DEFAULTS.put("persist.app_capability", "2251799815127040");
        DEFAULTS.put("persist.ecg_version", "1.0.0");
        DEFAULTS.put("persist.wear_perference.model", "0");
        DEFAULTS.put("persist.system.sw_ver", DEFAULT_FW_VERSION);
        DEFAULTS.put("persist.system.os_ver", "OS4.0.53.5.VQFACNXM");
        DEFAULTS.put("persist.system.hw_ver", "1.0");
        DEFAULTS.put("persist.system.imei", "");
        DEFAULTS.put("persist.system.eid", "");
        DEFAULTS.put("persist.miwear_companion_device_type", "1");
        DEFAULTS.put("persist.miwear_companion_user_id", "");
        DEFAULTS.put("persist.miwear_companion_device_mac", "");
        DEFAULTS.put("miwear_conn_status", "0");
        DEFAULTS.put("bt_conn_status", "0");
        DEFAULTS.put("ro.factory.sku", "CN");
        DEFAULTS.put("ro.factory.model_id", "miwear.watch.q61lte");
        DEFAULTS.put("ro.factory.psn", "55100/GWULTRA00001");
        DEFAULTS.put("ro.factory.bsn", "GWL705FLINGXI01");
    }

    private final Map<String, String> mRuntimeValues = new HashMap<>();

    public static String getSysProp(String key, String def) {
        try {
            Class<?> sp = Class.forName("android.os.SystemProperties");
            Method get = sp.getMethod("get", String.class, String.class);
            String val = (String) get.invoke(null, key, def);
            return val != null ? val : def;
        } catch (Throwable t) {
            return def;
        }
    }

    public static void setSysProp(String key, String value) {
        String normalized = value == null ? "" : value;
        if (normalized.equals(getSysProp(key, null))) {
            return;
        }
        try {
            Class<?> sp = Class.forName("android.os.SystemProperties");
            Method set = sp.getMethod("set", String.class, String.class);
            set.invoke(null, key, normalized);
        } catch (Throwable t) {
            Throwable cause = t.getCause() != null ? t.getCause() : t;
            Log.w(TAG, "setSysProp(" + key + ") failed: " + cause.getClass().getSimpleName());
        }
    }

    private static int parsePid(String raw) {
        if (raw == null || raw.isEmpty()) {
            return 0;
        }
        try {
            int pid = (raw.startsWith("0x") || raw.startsWith("0X"))
                    ? Integer.parseInt(raw.substring(2), 16)
                    : Integer.parseInt(raw);
            return (pid > 0 && pid < 65535) ? pid : 0;
        } catch (NumberFormatException ignored) {
            return 0;
        }
    }

    public static int getWatchPid() {
        int pid = parsePid(getSysProp("persist.sys.miwear.pid", ""));
        if (pid != 0) {
            return pid;
        }
        Context ctx = MiwearCPCBridge.getSystemContext();
        if (ctx != null && ctx.getContentResolver() != null) {
            try {
                pid = parsePid(Settings.Secure.getString(
                        ctx.getContentResolver(), "mcu.persist.system.pid"));
            } catch (RuntimeException ignored) {
                // Fall back to system properties.
            }
        }
        if (pid == 0) {
            pid = parsePid(getSysProp("mcu.persist.system.pid", ""));
        }
        return pid != 0 ? pid : DEFAULT_MIWEAR_PID;
    }

    public static String getMiwearModel() {
        String model = getSysProp("persist.sys.miwear.model", "");
        return model.isEmpty() ? DEFAULT_MIWEAR_MODEL : model;
    }

    public static String getWatchDid() {
        String did = getSysProp("persist.sys.miwear.did", "");
        if (!did.isEmpty()) {
            return did;
        }
        did = getSysProp("ro.factory.did", "");
        return did.isEmpty() ? DEFAULT_WATCH_DID : did;
    }

    public static String getWatchPsn() {
        String psn = getSysProp("persist.sys.miwear.psn", "");
        if (!psn.isEmpty()) {
            return psn;
        }
        psn = getSysProp("ro.factory.psn", "");
        return psn.isEmpty() ? "55100/GWULTRA00001" : psn;
    }

    private static volatile String adapterIdentity;

    // Refresh only the synthetic fallback on unbound devices. Preserve configured identities.
    public synchronized void refreshAdapterIdentity(boolean bonded) {
        if (bonded) return;
        String saved = getSysProp("persist.sys.miwear.bt_mac", "");
        String fallback = fallbackMac();
        if (isValidMac(saved) && !saved.equalsIgnoreCase(fallback)) {
            setSysProp("mcu.ro.factory.mac_bt", saved);
            mirrorSecureMac(saved);
            return;
        }
        if (isValidMac(getSysProp("ro.factory.mac_bt", ""))) return;
        BluetoothAdapter adapter = BluetoothAdapter.getDefaultAdapter();
        if (adapter == null || !adapter.isEnabled()) return;
        String live;
        try {
            live = adapter.getAddress();
        } catch (SecurityException e) {
            Log.w(TAG, "Adapter address unavailable");
            return;
        }
        if (!isValidMac(live)) return;
        adapterIdentity = live.toUpperCase(Locale.US);
        setSysProp("persist.sys.miwear.bt_mac", adapterIdentity);
        setSysProp("mcu.ro.factory.mac_bt", adapterIdentity);
        seedIdentityAndProperties();
        Log.i(TAG, "Refreshed provisional Bluetooth identity");
    }

    public static String getWatchMac() {
        String current = adapterIdentity;
        if (current != null) return current;
        String propMac = getSysProp("persist.sys.miwear.bt_mac", "");
        if (isValidMac(propMac)) {
            return propMac.toUpperCase(Locale.US);
        }
        propMac = getSysProp("ro.factory.mac_bt", "");
        if (isValidMac(propMac)) {
            return propMac.toUpperCase(Locale.US);
        }
        try {
            BluetoothAdapter adapter = BluetoothAdapter.getDefaultAdapter();
            if (adapter != null) {
                String addr = adapter.getAddress();
                if (isValidMac(addr) && !"02:00:00:00:00:00".equals(addr)) {
                    return addr.toUpperCase(Locale.US);
                }
            }
        } catch (Throwable ignored) {
            // Fall back to deterministic local MAC derived from serialno.
        }
        return fallbackMac();
    }

    private static String fallbackMac() {
        String serial = getSysProp("ro.serialno", "L705FLINGXI");
        int h = serial.hashCode();
        return String.format(
                Locale.US,
                "C4:6A:B7:%02X:%02X:%02X",
                (h >>> 16) & 0xFF,
                (h >>> 8) & 0xFF,
                h & 0xFF);
    }

    public static String getQrMode() {
        String mode = getSysProp("persist.miwear.qr_mode", "hlth");
        if ("v3".equalsIgnoreCase(mode)) {
            return "v3";
        }
        if ("legacy".equalsIgnoreCase(mode)) {
            return "legacy";
        }
        return "hlth";
    }

    public static String legacyBtName() {
        String mac = getWatchMac().replace(":", "");
        String suffix = mac.length() >= 4 ? mac.substring(mac.length() - 4) : "64A3";
        return "Xiaomi Watch 6 " + suffix;
    }

    public static String getWatchBtName() {
        String custom = getSysProp("persist.sys.miwear.bt_name", "");
        if (!custom.isEmpty()) {
            return custom;
        }
        if ("legacy".equals(getQrMode())) {
            return legacyBtName();
        }
        return "Xiaomi Watch 6 eSIM";
    }

    private static boolean isValidMac(String mac) {
        return mac != null && mac.matches("(?i)([0-9a-f]{2}:){5}[0-9a-f]{2}")
                && !"02:00:00:00:00:00".equals(mac)
                && !"00:00:00:00:00:00".equals(mac)
                && !"FF:FF:FF:FF:FF:FF".equalsIgnoreCase(mac);
    }

    public synchronized void seedIdentityAndProperties() {
        String mac = getWatchMac();
        String did = getWatchDid();
        String psn = getWatchPsn();

        mRuntimeValues.put("ro.factory.mac_bt", mac);
        mRuntimeValues.put("ro.factory.mac_wifi", mac);
        mRuntimeValues.put("ro.factory.did", did);
        mRuntimeValues.put("ro.factory.psn", psn);
        mRuntimeValues.put("ro.factory.bsn", "GWL705FLINGXI01");
        mRuntimeValues.put("ro.factory.model_id", getMiwearModel());
        mRuntimeValues.put("ro.factory.sku", "CN");

        setIfEmpty("persist.device.did", did);
        setIfEmpty("persist.device.psn", psn);
        setIfEmpty("persist.sys.miwear.did", did);
        setIfEmpty("persist.sys.miwear.bt_mac", mac);
        if (!mac.equalsIgnoreCase(fallbackMac())) {
            setSysProp("mcu.ro.factory.mac_bt", mac);
            mirrorSecureMac(mac);
        }
        Log.i(TAG, "Seeded watch identity");
    }

    private static void mirrorSecureMac(String mac) {
        if (!isValidMac(mac)) return;
        try {
            Context ctx = MiwearCPCBridge.getSystemContext();
            if (ctx != null) {
                Settings.Secure.putString(ctx.getContentResolver(), "mcu.ro.factory.mac_bt", mac);
            }
        } catch (Throwable ignored) {
            // SettingsProvider may not be ready during earliest boot; retried on BT STATE_ON.
        }
    }

    private static void setIfEmpty(String prop, String value) {
        if (getSysProp(prop, "").isEmpty()) {
            setSysProp(prop, value);
        }
    }

    public synchronized void put(String key, String value) {
        if (key == null) {
            return;
        }
        mRuntimeValues.put(key, value == null ? "" : value);
        if (key.startsWith("persist.") || key.startsWith("mcu.")) {
            setSysProp(key, value);
        }
    }

    public synchronized String resolve(String key) {
        if (key == null || key.isEmpty()) {
            return "";
        }
        if (mRuntimeValues.containsKey(key)) {
            return mRuntimeValues.get(key);
        }
        if ("persist.setup_wizard".equals(key)) {
            String mcuVal = getSysProp("mcu.persist.setup_wizard", "");
            if (!mcuVal.isEmpty()) {
                return mcuVal;
            }
            return getSysProp("persist.setup_wizard", "0");
        }
        if ("ro.build.version.incremental".equals(key)) {
            return getSysProp("ro.build.version.incremental", "OS4.0.53.5.VQFACNXM");
        }
        if ("ro.build.version.release".equals(key)) {
            return getSysProp("ro.build.version.release", "15");
        }
        if ("ro.factory.did".equals(key)) {
            return getWatchDid();
        }
        if ("ro.factory.mac_bt".equals(key) || "ro.factory.mac_wifi".equals(key)) {
            return getWatchMac();
        }
        String live = getSysProp(key, "");
        if (!live.isEmpty()) {
            return live;
        }
        String def = DEFAULTS.get(key);
        return def != null ? def : "";
    }
}
