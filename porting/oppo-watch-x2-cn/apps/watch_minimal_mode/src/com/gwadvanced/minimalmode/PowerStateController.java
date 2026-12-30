package com.gwadvanced.minimalmode;

import android.bluetooth.BluetoothAdapter;
import android.content.ContentResolver;
import android.content.Context;
import android.content.SharedPreferences;
import android.net.wifi.WifiManager;
import android.provider.Settings;
import android.util.Log;

/**
 * Saves and disables high-drain radios/animations/gestures when entering Minimal Time Mode,
 * and restores the exact prior user settings upon clean exit.
 *
 * Designed as an AP-native replacement for BES2700 Long-Battery mode on SM-L705F.
 * All privileged writes are individually guarded so non-privileged installs degrade gracefully.
 */
final class PowerStateController {
    private static final String TAG = "WatchMinimalMode";
    private static final String PREFS = "minimal_mode_saved_state";

    private static final String KEY_ACTIVE = "active";
    private static final String KEY_WIFI_SAVED = "wifi_saved";
    private static final String KEY_WIFI_WAS_ON = "wifi_was_on";
    private static final String KEY_BT_SAVED = "bt_saved";
    private static final String KEY_BT_WAS_ON = "bt_was_on";
    private static final String KEY_SYNC_SAVED = "sync_saved";
    private static final String KEY_SYNC_WAS_ON = "sync_was_on";
    private static final String KEY_WRIST_SAVED = "wrist_saved";
    private static final String KEY_WRIST_PREV = "wrist_prev";
    private static final String KEY_ANIM_SAVED = "anim_saved";
    private static final String KEY_ANIM_WIN = "anim_win";
    private static final String KEY_ANIM_TRANS = "anim_trans";
    private static final String KEY_ANIM_DUR = "anim_dur";

    private PowerStateController() {}

    static void enterMinimalMode(Context context) {
        final Context appCtx = context.getApplicationContext();
        final SharedPreferences prefs = appCtx.getSharedPreferences(PREFS, Context.MODE_PRIVATE);
        final boolean alreadySaved = prefs.getBoolean(KEY_ACTIVE, false);
        final SharedPreferences.Editor ed = prefs.edit();

        if (!alreadySaved) {
            ed.putBoolean(KEY_ACTIVE, true);
        }

        // 1. Save & disable Wi-Fi
        try {
            WifiManager wm = (WifiManager) appCtx.getSystemService(Context.WIFI_SERVICE);
            if (wm != null) {
                boolean wasOn = wm.isWifiEnabled();
                if (!alreadySaved) {
                    ed.putBoolean(KEY_WIFI_SAVED, true);
                    ed.putBoolean(KEY_WIFI_WAS_ON, wasOn);
                }
                if (wasOn) {
                    @SuppressWarnings("deprecation")
                    boolean ok = wm.setWifiEnabled(false);
                    Log.i(TAG, "enterMinimalMode: disable Wi-Fi -> " + ok);
                }
            }
        } catch (Throwable t) {
            Log.w(TAG, "enterMinimalMode: Wi-Fi control skipped: " + t.getMessage());
        }

        // 2. Save & disable Bluetooth
        try {
            BluetoothAdapter bt = BluetoothAdapter.getDefaultAdapter();
            if (bt != null) {
                boolean wasOn = bt.isEnabled();
                if (!alreadySaved) {
                    ed.putBoolean(KEY_BT_SAVED, true);
                    ed.putBoolean(KEY_BT_WAS_ON, wasOn);
                }
                if (wasOn) {
                    boolean ok = bt.disable();
                    Log.i(TAG, "enterMinimalMode: disable Bluetooth -> " + ok);
                }
            }
        } catch (Throwable t) {
            Log.w(TAG, "enterMinimalMode: Bluetooth control skipped: " + t.getMessage());
        }

        // 3. Save & disable master auto-sync
        try {
            boolean wasSync = ContentResolver.getMasterSyncAutomatically();
            if (!alreadySaved) {
                ed.putBoolean(KEY_SYNC_SAVED, true);
                ed.putBoolean(KEY_SYNC_WAS_ON, wasSync);
            }
            if (wasSync) {
                ContentResolver.setMasterSyncAutomatically(false);
                Log.i(TAG, "enterMinimalMode: disabled master auto-sync");
            }
        } catch (Throwable t) {
            Log.w(TAG, "enterMinimalMode: auto-sync control skipped: " + t.getMessage());
        }

        // 4. Save & disable lift-to-wake (OPPO Settings.System "input_wrist")
        final ContentResolver cr = appCtx.getContentResolver();
        try {
            int prevWrist = Settings.System.getInt(cr, "input_wrist", 1);
            if (!alreadySaved) {
                ed.putBoolean(KEY_WRIST_SAVED, true);
                ed.putInt(KEY_WRIST_PREV, prevWrist);
            }
            if (prevWrist != 0) {
                Settings.System.putInt(cr, "input_wrist", 0);
                Log.i(TAG, "enterMinimalMode: set input_wrist=0 (prev=" + prevWrist + ")");
            }
        } catch (Throwable t) {
            Log.w(TAG, "enterMinimalMode: input_wrist write skipped: " + t.getMessage());
        }

        // 5. Save & disable global window/transition/animator scales (best-effort; requires WRITE_SECURE_SETTINGS)
        try {
            String prevWin = Settings.Global.getString(cr, Settings.Global.WINDOW_ANIMATION_SCALE);
            String prevTrans = Settings.Global.getString(cr, Settings.Global.TRANSITION_ANIMATION_SCALE);
            String prevDur = Settings.Global.getString(cr, Settings.Global.ANIMATOR_DURATION_SCALE);
            if (!alreadySaved) {
                ed.putBoolean(KEY_ANIM_SAVED, true);
                ed.putString(KEY_ANIM_WIN, prevWin != null ? prevWin : "1.0");
                ed.putString(KEY_ANIM_TRANS, prevTrans != null ? prevTrans : "1.0");
                ed.putString(KEY_ANIM_DUR, prevDur != null ? prevDur : "1.0");
            }
            Settings.Global.putString(cr, Settings.Global.WINDOW_ANIMATION_SCALE, "0.0");
            Settings.Global.putString(cr, Settings.Global.TRANSITION_ANIMATION_SCALE, "0.0");
            Settings.Global.putString(cr, Settings.Global.ANIMATOR_DURATION_SCALE, "0.0");
        } catch (Throwable t) {
            Log.w(TAG, "enterMinimalMode: animation scale write skipped: " + t.getMessage());
        }

        ed.apply();
    }

    static void exitMinimalMode(Context context) {
        final Context appCtx = context.getApplicationContext();
        final SharedPreferences prefs = appCtx.getSharedPreferences(PREFS, Context.MODE_PRIVATE);
        if (!prefs.getBoolean(KEY_ACTIVE, false)) {
            return;
        }

        // 1. Restore Wi-Fi
        if (prefs.getBoolean(KEY_WIFI_SAVED, false) && prefs.getBoolean(KEY_WIFI_WAS_ON, false)) {
            try {
                WifiManager wm = (WifiManager) appCtx.getSystemService(Context.WIFI_SERVICE);
                if (wm != null && !wm.isWifiEnabled()) {
                    @SuppressWarnings("deprecation")
                    boolean ok = wm.setWifiEnabled(true);
                    Log.i(TAG, "exitMinimalMode: restore Wi-Fi -> " + ok);
                }
            } catch (Throwable t) {
                Log.w(TAG, "exitMinimalMode: Wi-Fi restore skipped: " + t.getMessage());
            }
        }

        // 2. Restore Bluetooth
        if (prefs.getBoolean(KEY_BT_SAVED, false) && prefs.getBoolean(KEY_BT_WAS_ON, false)) {
            try {
                BluetoothAdapter bt = BluetoothAdapter.getDefaultAdapter();
                if (bt != null && !bt.isEnabled()) {
                    boolean ok = bt.enable();
                    Log.i(TAG, "exitMinimalMode: restore Bluetooth -> " + ok);
                }
            } catch (Throwable t) {
                Log.w(TAG, "exitMinimalMode: Bluetooth restore skipped: " + t.getMessage());
            }
        }

        // 3. Restore master auto-sync
        if (prefs.getBoolean(KEY_SYNC_SAVED, false) && prefs.getBoolean(KEY_SYNC_WAS_ON, false)) {
            try {
                ContentResolver.setMasterSyncAutomatically(true);
                Log.i(TAG, "exitMinimalMode: restored master auto-sync");
            } catch (Throwable t) {
                Log.w(TAG, "exitMinimalMode: auto-sync restore skipped: " + t.getMessage());
            }
        }

        final ContentResolver cr = appCtx.getContentResolver();

        // 4. Restore lift-to-wake (input_wrist)
        if (prefs.getBoolean(KEY_WRIST_SAVED, false)) {
            int prevWrist = prefs.getInt(KEY_WRIST_PREV, 1);
            try {
                Settings.System.putInt(cr, "input_wrist", prevWrist);
                Log.i(TAG, "exitMinimalMode: restored input_wrist=" + prevWrist);
            } catch (Throwable t) {
                Log.w(TAG, "exitMinimalMode: input_wrist restore skipped: " + t.getMessage());
            }
        }

        // 5. Restore global animation scales
        if (prefs.getBoolean(KEY_ANIM_SAVED, false)) {
            try {
                Settings.Global.putString(cr, Settings.Global.WINDOW_ANIMATION_SCALE,
                        prefs.getString(KEY_ANIM_WIN, "1.0"));
                Settings.Global.putString(cr, Settings.Global.TRANSITION_ANIMATION_SCALE,
                        prefs.getString(KEY_ANIM_TRANS, "1.0"));
                Settings.Global.putString(cr, Settings.Global.ANIMATOR_DURATION_SCALE,
                        prefs.getString(KEY_ANIM_DUR, "1.0"));
            } catch (Throwable t) {
                Log.w(TAG, "exitMinimalMode: animation scale restore skipped: " + t.getMessage());
            }
        }

        prefs.edit().clear().apply();
    }
}
