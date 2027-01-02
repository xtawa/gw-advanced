package com.miwear.server;

import android.content.BroadcastReceiver;
import android.content.ContentResolver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.database.ContentObserver;
import android.hardware.Sensor;
import android.hardware.SensorEvent;
import android.hardware.SensorEventListener;
import android.hardware.SensorManager;
import android.net.Uri;
import android.os.BatteryManager;
import android.os.Handler;
import android.os.PowerManager;
import android.provider.Settings;
import android.util.Log;
import java.io.ByteArrayOutputStream;
import java.util.HashMap;
import java.util.Map;

/**
 * Low-power, event-driven AP sensor & MCU-feature bridge for Xiaomi Watch 6 (lingxi)
 * running standalone on Samsung Galaxy Watch Ultra (SM-L705F) without a BES2700 MCU.
 *
 * Power & performance architecture:
 *  - ZERO continuous background polling or idle optical PPG LED drain.
 *  - Passive hardware-batched sensors only:
 *      * TYPE_STEP_COUNTER (19) with 60 s hardware SensorHub FIFO batching.
 *      * TYPE_LOW_LATENCY_OFFBODY_DETECT (34) interrupt-driven on/off-wrist state.
 *  - Strictly on-demand optical Heart Rate (TYPE_HEART_RATE = 21):
 *      * Enabled ONLY during active measurement/workout AND while on-body.
 *      * Auto-stopped on off-body, screen-off, or hard 45 s safety timeout.
 *  - On-demand Barometer (TYPE_PRESSURE = 6, SM-L705F LPS28DFW):
 *      * Single one-shot sample on /miwear/smallapps/barometer requests + persistent
 *        calibrationMode / manualAlti storage.
 *  - Real sticky BatteryManager telemetry (level, charge status, temperature) for
 *    Mi Fitness DeviceStatus (id=1), /miwear/temperature, and /miwear/battery_power/cpc.
 *  - Event-driven ContentObserver mirroring for MCU-only HyperOS settings toggles
 *    (Power Saver <-> low_power, DND <-> zen_mode, Raise-to-Wake <-> ambient_tilt_to_wake).
 */
public final class HealthSensorBridge {
    private static final String TAG = "HealthSensorBridge";

    private static final int CPC_MSG_FITNESS = 6;
    private static final int CPC_FIELD_FITNESS = 7;
    private static final int CPC_MSG_SMALLAPPS = 9;
    private static final int CPC_FIELD_SMALLAPPS = 10;
    private static final int SMALLAPPS_TYPE_BAROMETER = 1;

    private static final int STEP_BATCH_LATENCY_US = 60_000_000; // 60 s SensorHub FIFO
    private static final long DEFAULT_HR_TIMEOUT_MS = 45_000L;
    private static final long PRESSURE_FRESH_MS = 15_000L;
    private static final long PRESSURE_TIMEOUT_MS = 3_000L;

    // FitnessCpcProto$FitnessCpc *_TO_MCU -> *_TO_AP response type mapping
    private static final Map<Integer, Integer> FITNESS_REQ_TO_RSP = new HashMap<>();

    static {
        FITNESS_REQ_TO_RSP.put(2, 1);    // SPO2_SYNC_TO_MCU -> TO_AP
        FITNESS_REQ_TO_RSP.put(4, 3);    // STRESS_SYNC_TO_MCU -> TO_AP
        FITNESS_REQ_TO_RSP.put(6, 5);    // HR_SYNC_TO_MCU -> TO_AP
        FITNESS_REQ_TO_RSP.put(8, 7);    // BREATH_SYNC_TO_MCU -> TO_AP
        FITNESS_REQ_TO_RSP.put(10, 9);   // SPORT_SETTING_SYNC_TO_MCU -> TO_AP
        FITNESS_REQ_TO_RSP.put(16, 15);  // SPORT_VOLUME_SYNC_TO_MCU -> TO_AP
        FITNESS_REQ_TO_RSP.put(20, 19);  // SLEEP_SYNC_TO_MCU -> TO_AP
        FITNESS_REQ_TO_RSP.put(27, 26);  // ECG_SYNC_TO_MCU -> TO_AP
        FITNESS_REQ_TO_RSP.put(39, 38);  // SPORT_SINGLE_SETTING_TO_MCU -> TO_AP
        FITNESS_REQ_TO_RSP.put(63, 62);  // HEALTH_SUMMARY_SYNC_TO_MCU -> TO_AP
        FITNESS_REQ_TO_RSP.put(66, 65);  // CALORIE_SYNC_TO_MCU -> TO_AP
        FITNESS_REQ_TO_RSP.put(68, 67);  // HEALTH_RESEARCH_INFO_TO_MCU -> TO_AP
        FITNESS_REQ_TO_RSP.put(70, 69);  // HR_RESEARCH_HEALTH_INFO_TO_MCU -> TO_AP
        FITNESS_REQ_TO_RSP.put(72, 71);  // BP_RESEARCH_HEALTH_INFO_TO_MCU -> TO_AP
        FITNESS_REQ_TO_RSP.put(74, 73);  // BV_RESEARCH_HEALTH_INFO_TO_MCU -> TO_AP
        FITNESS_REQ_TO_RSP.put(78, 77);  // SPORT_TODAY_READY_RSP_TO_MCU -> REQ_TO_AP
    }

    public static final class BatterySnapshot {
        public final int levelPct;
        /** Xiaomi DeviceStatus BatteryInfo charge status: 1=CHARGING, 2=NOT_CHARGING, 3=FULL, 4=UNKNOWN. */
        public final int xiaomiChargeState;
        /** Tenths of a degree Celsius (Android BatteryManager EXTRA_TEMPERATURE, e.g. 315 = 31.5 C). */
        public final int tempDeciC;

        public BatterySnapshot(int levelPct, int xiaomiChargeState, int tempDeciC) {
            this.levelPct = levelPct;
            this.xiaomiChargeState = xiaomiChargeState;
            this.tempDeciC = tempDeciC;
        }
    }

    private final Handler mHandler;
    private final Map<String, byte[]> mFitnessConfigStore = new HashMap<>();

    private boolean mInitialized;
    private boolean mPassiveSensorsRegistered;
    private boolean mSettingsObserversRegistered;
    private boolean mSyncingSettings;
    private SensorManager mSensorManager;

    // Passive SensorHub state
    private volatile boolean mOnBody = true;
    private volatile float mLatestSteps = 0f;

    // On-demand Heart Rate state
    private boolean mHrActive;
    private volatile int mLatestHeartRateBpm = 0;
    private volatile long mLatestHeartRateTsMs = 0L;

    // On-demand Barometer state (SM-L705F LPS28DFW)
    private boolean mBaroActive;
    private volatile float mLatestPressureHpa = 1013.25f;
    private volatile long mLatestPressureTsMs = 0L;
    private int mBaroCalibrationMode = 0; // NONE=0, MANUAL=1, GNSS=2, MONITOR=3
    private int mBaroManualAlti = 0;
    private int mBaroViewIndex = 1;       // BAROMETER_VIEW=1, ALTITUDE_VIEW=2
    private int mBaroMaxHpa = 0;
    private int mBaroMinHpa = 0;
    private int mAltiMaxM = Integer.MIN_VALUE;
    private int mAltiMinM = Integer.MAX_VALUE;

    private final Runnable mHrAutoStop = this::stopOnDemandHeartRate;
    private final Runnable mBaroTimeoutStop = () -> {
        stopOneShotPressure();
        dispatchBarometerState();
    };

    private final SensorEventListener mPassiveListener = new SensorEventListener() {
        @Override
        public void onSensorChanged(SensorEvent event) {
            if (event == null || event.sensor == null || event.values == null || event.values.length == 0) {
                return;
            }
            int type = event.sensor.getType();
            if (type == Sensor.TYPE_STEP_COUNTER) {
                mLatestSteps = event.values[0];
            } else if (type == Sensor.TYPE_LOW_LATENCY_OFFBODY_DETECT) {
                boolean nowOnBody = event.values[0] >= 0.5f;
                if (mOnBody != nowOnBody) {
                    mOnBody = nowOnBody;
                    Log.i(TAG, "Off-body state changed: onBody=" + nowOnBody);
                    if (!nowOnBody && mHrActive) {
                        stopOnDemandHeartRate();
                    }
                }
            }
        }

        @Override
        public void onAccuracyChanged(Sensor sensor, int accuracy) {
            // No-op.
        }
    };

    private final SensorEventListener mHrListener = new SensorEventListener() {
        @Override
        public void onSensorChanged(SensorEvent event) {
            if (event == null || event.values == null || event.values.length == 0) {
                return;
            }
            int bpm = Math.round(event.values[0]);
            if (bpm >= 30 && bpm <= 240) {
                mLatestHeartRateBpm = bpm;
                mLatestHeartRateTsMs = System.currentTimeMillis();
            }
        }

        @Override
        public void onAccuracyChanged(Sensor sensor, int accuracy) {
            // No-op.
        }
    };

    private final SensorEventListener mBaroListener = new SensorEventListener() {
        @Override
        public void onSensorChanged(SensorEvent event) {
            if (event == null || event.values == null || event.values.length == 0) {
                return;
            }
            float hpa = event.values[0];
            if (hpa > 300.0f && hpa < 1200.0f) {
                recordPressureSample(hpa);
                stopOneShotPressure();
                dispatchBarometerState();
            }
        }

        @Override
        public void onAccuracyChanged(Sensor sensor, int accuracy) {
            // No-op.
        }
    };

    private final BroadcastReceiver mScreenOffReceiver = new BroadcastReceiver() {
        @Override
        public void onReceive(Context context, Intent intent) {
            if (intent != null && Intent.ACTION_SCREEN_OFF.equals(intent.getAction())) {
                if (mHrActive) {
                    stopOnDemandHeartRate();
                }
                if (mBaroActive) {
                    stopOneShotPressure();
                }
            }
        }
    };

    public HealthSensorBridge(Handler handler) {
        mHandler = handler;
    }

    public void ensureInitialized() {
        if (mInitialized) {
            return;
        }
        Context ctx = MiwearCPCBridge.getSystemContext();
        if (ctx == null) {
            return;
        }
        mInitialized = true;
        loadPersistedBarometerCalibration(ctx);
        try {
            Object svc = ctx.getSystemService(Context.SENSOR_SERVICE);
            if (svc instanceof SensorManager) {
                mSensorManager = (SensorManager) svc;
            }
        } catch (Throwable t) {
            Log.w(TAG, "SensorManager lookup failed: " + t.getMessage());
        }
        registerPassiveSensors();
        registerScreenOffGuard(ctx);
        registerMcuSettingsObservers(ctx);
        Log.i(TAG, "Initialized low-power HealthSensorBridge (passive=" + mPassiveSensorsRegistered
                + " observers=" + mSettingsObserversRegistered + ")");
    }

    private void registerPassiveSensors() {
        if (mPassiveSensorsRegistered || mSensorManager == null) {
            return;
        }
        boolean any = false;
        try {
            Sensor step = mSensorManager.getDefaultSensor(Sensor.TYPE_STEP_COUNTER);
            if (step != null) {
                boolean ok = mSensorManager.registerListener(
                        mPassiveListener, step, SensorManager.SENSOR_DELAY_NORMAL, STEP_BATCH_LATENCY_US);
                any |= ok;
            }
        } catch (Throwable t) {
            Log.w(TAG, "Step counter registration skipped: " + t.getMessage());
        }
        try {
            Sensor offbody = mSensorManager.getDefaultSensor(Sensor.TYPE_LOW_LATENCY_OFFBODY_DETECT);
            if (offbody != null) {
                boolean ok = mSensorManager.registerListener(
                        mPassiveListener, offbody, SensorManager.SENSOR_DELAY_NORMAL);
                any |= ok;
            }
        } catch (Throwable t) {
            Log.w(TAG, "Off-body detector registration skipped: " + t.getMessage());
        }
        mPassiveSensorsRegistered = any;
    }

    private void registerScreenOffGuard(Context ctx) {
        try {
            IntentFilter f = new IntentFilter();
            f.addAction(Intent.ACTION_SCREEN_OFF);
            ctx.registerReceiver(mScreenOffReceiver, f);
        } catch (Throwable t) {
            Log.w(TAG, "Screen-off guard registration skipped: " + t.getMessage());
        }
    }

    /**
     * Event-driven synchronization between Xiaomi MCU-only Secure/Global settings
     * and Android 15 system state (zero polling).
     */
    private void registerMcuSettingsObservers(Context ctx) {
        if (mSettingsObserversRegistered) {
            return;
        }
        try {
            ContentResolver cr = ctx.getContentResolver();
            if (cr == null) {
                return;
            }
            Uri sleepUri = Settings.Secure.getUriFor("mcu.system.sleepmode");
            Uri disturbUri = Settings.Secure.getUriFor("mcu.persist.disturb_manual_state");
            Uri wristUri = Settings.Secure.getUriFor("mcu.persist.screen.wrist_tilt_enable");
            Uri tiltUri = Settings.Secure.getUriFor("ambient_tilt_to_wake");
            Uri zenUri = Settings.Global.getUriFor("zen_mode");
            if (sleepUri == null || disturbUri == null || wristUri == null || tiltUri == null || zenUri == null) {
                return;
            }

            ContentObserver obs = new ContentObserver(mHandler) {
                @Override
                public void onChange(boolean selfChange, Uri uri) {
                    if (mSyncingSettings || uri == null) {
                        return;
                    }
                    mSyncingSettings = true;
                    try {
                        handleObservedSettingChange(ctx, cr, uri, sleepUri, disturbUri, wristUri, tiltUri, zenUri);
                    } catch (Throwable t) {
                        Log.w(TAG, "MCU setting sync error: " + t.getMessage());
                    } finally {
                        mSyncingSettings = false;
                    }
                }
            };
            cr.registerContentObserver(sleepUri, false, obs);
            cr.registerContentObserver(disturbUri, false, obs);
            cr.registerContentObserver(wristUri, false, obs);
            cr.registerContentObserver(tiltUri, false, obs);
            cr.registerContentObserver(zenUri, false, obs);
            mSettingsObserversRegistered = true;
        } catch (Throwable t) {
            Log.w(TAG, "MCU settings observer registration skipped: " + t.getMessage());
        }
    }

    private void handleObservedSettingChange(
            Context ctx, ContentResolver cr, Uri uri,
            Uri sleepUri, Uri disturbUri, Uri wristUri, Uri tiltUri, Uri zenUri) {
        if (uri.equals(sleepUri)) {
            int sleep = parseIntSetting(Settings.Secure.getString(cr, "mcu.system.sleepmode"), 0);
            boolean enableSaver = sleep > 0;
            Settings.Global.putInt(cr, "low_power", enableSaver ? 1 : 0);
            try {
                Object pmObj = ctx.getSystemService(Context.POWER_SERVICE);
                if (pmObj instanceof PowerManager) {
                    PowerManager.class.getMethod("setPowerSaveModeEnabled", boolean.class)
                            .invoke(pmObj, enableSaver);
                }
            } catch (Throwable ignored) {
                // Global low_power already updated.
            }
            Log.i(TAG, "Mirrored mcu.system.sleepmode=" + sleep + " -> low_power=" + enableSaver);
        } else if (uri.equals(disturbUri)) {
            int dnd = parseIntSetting(Settings.Secure.getString(cr, "mcu.persist.disturb_manual_state"), 0);
            Settings.Secure.putString(cr, "mcu.persist.disturb_state", dnd > 0 ? "1" : "0");
            Settings.Global.putInt(cr, "zen_mode", dnd > 0 ? 1 : 0);
        } else if (uri.equals(zenUri)) {
            int zen = Settings.Global.getInt(cr, "zen_mode", 0);
            String state = zen > 0 ? "1" : "0";
            Settings.Secure.putString(cr, "mcu.persist.disturb_state", state);
            Settings.Secure.putString(cr, "mcu.persist.disturb_manual_state", state);
        } else if (uri.equals(wristUri)) {
            int en = parseIntSetting(Settings.Secure.getString(cr, "mcu.persist.screen.wrist_tilt_enable"), 1);
            Settings.Secure.putInt(cr, "ambient_tilt_to_wake", en > 0 ? 1 : 0);
        } else if (uri.equals(tiltUri)) {
            int en = Settings.Secure.getInt(cr, "ambient_tilt_to_wake", 1);
            Settings.Secure.putString(cr, "mcu.persist.screen.wrist_tilt_enable", en > 0 ? "1" : "0");
        }
    }

    // -------------------------------------------------------------------------
    // On-Demand Optical Heart Rate (Zero Idle Drain)
    // -------------------------------------------------------------------------

    public synchronized boolean startOnDemandHeartRate(long timeoutMs) {
        ensureInitialized();
        if (!mOnBody) {
            Log.i(TAG, "Skipping on-demand HR start: watch is off-body");
            return false;
        }
        if (mSensorManager == null) {
            return false;
        }
        long clampedTimeout = Math.max(5_000L, Math.min(timeoutMs, 120_000L));
        if (!mHrActive) {
            try {
                Sensor hr = mSensorManager.getDefaultSensor(Sensor.TYPE_HEART_RATE);
                if (hr == null) {
                    Log.w(TAG, "TYPE_HEART_RATE sensor unavailable");
                    return false;
                }
                boolean ok = mSensorManager.registerListener(
                        mHrListener, hr, SensorManager.SENSOR_DELAY_NORMAL);
                if (!ok) {
                    return false;
                }
                mHrActive = true;
                Log.i(TAG, "Started on-demand TYPE_HEART_RATE (timeout=" + clampedTimeout + "ms)");
            } catch (Throwable t) {
                Log.w(TAG, "TYPE_HEART_RATE start failed: " + t.getMessage());
                return false;
            }
        }
        mHandler.removeCallbacks(mHrAutoStop);
        mHandler.postDelayed(mHrAutoStop, clampedTimeout);
        return true;
    }

    public synchronized void stopOnDemandHeartRate() {
        mHandler.removeCallbacks(mHrAutoStop);
        if (!mHrActive) {
            return;
        }
        mHrActive = false;
        if (mSensorManager != null) {
            try {
                mSensorManager.unregisterListener(mHrListener);
            } catch (Throwable ignored) {
                // Best-effort cleanup.
            }
        }
        Log.i(TAG, "Stopped on-demand TYPE_HEART_RATE (0 mW idle)");
    }

    public boolean isHeartRateActive() {
        return mHrActive;
    }

    public boolean isOnBody() {
        return mOnBody;
    }

    public float getLatestSteps() {
        return mLatestSteps;
    }

    public int getLatestHeartRateBpm() {
        return mLatestHeartRateBpm;
    }

    // -------------------------------------------------------------------------
    // /miwear/smallapps/barometer (SmallappsProto$Smallapps$Barometer)
    // -------------------------------------------------------------------------

    public void handleBarometerCpc(byte[] payload) {
        ensureInitialized();
        if (payload != null && payload.length > 0) {
            byte[] smallapps = ProtoUtils.extractLengthDelimitedField(payload, CPC_FIELD_SMALLAPPS);
            if (smallapps == null) {
                smallapps = payload;
            }
            byte[] baro = ProtoUtils.extractLengthDelimitedField(smallapps, 2);
            if (baro != null) {
                int mode = ProtoUtils.extractVarintField(baro, 7, -1);
                int manualAlti = ProtoUtils.extractVarintField(baro, 8, Integer.MIN_VALUE);
                int viewIdx = ProtoUtils.extractVarintField(baro, 9, -1);
                boolean updated = false;
                if (mode >= 0) {
                    mBaroCalibrationMode = mode;
                    updated = true;
                }
                if (manualAlti != Integer.MIN_VALUE) {
                    mBaroManualAlti = manualAlti;
                    updated = true;
                }
                if (viewIdx > 0) {
                    mBaroViewIndex = viewIdx;
                }
                if (updated) {
                    persistBarometerCalibration();
                }
            }
        }
        long now = System.currentTimeMillis();
        if (mSensorManager != null && (now - mLatestPressureTsMs) > PRESSURE_FRESH_MS) {
            if (startOneShotPressure()) {
                return;
            }
        }
        dispatchBarometerState();
    }

    private synchronized boolean startOneShotPressure() {
        if (mBaroActive) {
            return true;
        }
        if (mSensorManager == null) {
            return false;
        }
        try {
            Sensor p = mSensorManager.getDefaultSensor(Sensor.TYPE_PRESSURE);
            if (p == null) {
                return false;
            }
            boolean ok = mSensorManager.registerListener(
                    mBaroListener, p, SensorManager.SENSOR_DELAY_NORMAL);
            if (!ok) {
                return false;
            }
            mBaroActive = true;
            mHandler.removeCallbacks(mBaroTimeoutStop);
            mHandler.postDelayed(mBaroTimeoutStop, PRESSURE_TIMEOUT_MS);
            return true;
        } catch (Throwable t) {
            Log.w(TAG, "TYPE_PRESSURE one-shot failed: " + t.getMessage());
            return false;
        }
    }

    private synchronized void stopOneShotPressure() {
        mHandler.removeCallbacks(mBaroTimeoutStop);
        if (!mBaroActive) {
            return;
        }
        mBaroActive = false;
        if (mSensorManager != null) {
            try {
                mSensorManager.unregisterListener(mBaroListener);
            } catch (Throwable ignored) {
                // Best-effort cleanup.
            }
        }
    }

    private void recordPressureSample(float hpa) {
        mLatestPressureHpa = hpa;
        mLatestPressureTsMs = System.currentTimeMillis();
        int baroInt = Math.round(hpa);
        if (mBaroMaxHpa == 0 || baroInt > mBaroMaxHpa) {
            mBaroMaxHpa = baroInt;
        }
        if (mBaroMinHpa == 0 || baroInt < mBaroMinHpa) {
            mBaroMinHpa = baroInt;
        }
        int alti = computeAltitudeMeters(hpa);
        if (mAltiMaxM == Integer.MIN_VALUE || alti > mAltiMaxM) {
            mAltiMaxM = alti;
        }
        if (mAltiMinM == Integer.MAX_VALUE || alti < mAltiMinM) {
            mAltiMinM = alti;
        }
    }

    private int computeAltitudeMeters(float hpa) {
        if (mBaroCalibrationMode == 1) {
            return mBaroManualAlti;
        }
        // Standard ISA barometric formula referenced to 1013.25 hPa
        double ratio = Math.max(0.1, hpa / 1013.25);
        return (int) Math.round(44330.0 * (1.0 - Math.pow(ratio, 0.190294957)));
    }

    public byte[] buildBarometerPacket() {
        int baro = Math.round(mLatestPressureHpa);
        int baroMax = mBaroMaxHpa > 0 ? mBaroMaxHpa : baro;
        int baroMin = mBaroMinHpa > 0 ? mBaroMinHpa : baro;
        int alti = computeAltitudeMeters(mLatestPressureHpa);
        int altiMax = mAltiMaxM != Integer.MIN_VALUE ? mAltiMaxM : alti;
        int altiMin = mAltiMinM != Integer.MAX_VALUE ? mAltiMinM : alti;

        ByteArrayOutputStream b = new ByteArrayOutputStream();
        ProtoUtils.writeVarintField(b, 1, alti);
        ProtoUtils.writeVarintField(b, 2, altiMax);
        ProtoUtils.writeVarintField(b, 3, altiMin);
        ProtoUtils.writeVarintField(b, 4, baro);
        ProtoUtils.writeVarintField(b, 5, baroMax);
        ProtoUtils.writeVarintField(b, 6, baroMin);
        ProtoUtils.writeVarintField(b, 7, mBaroCalibrationMode);
        ProtoUtils.writeVarintField(b, 8, mBaroManualAlti);
        ProtoUtils.writeVarintField(b, 9, mBaroViewIndex);

        ByteArrayOutputStream smallapps = new ByteArrayOutputStream();
        ProtoUtils.writeVarintField(smallapps, 1, SMALLAPPS_TYPE_BAROMETER);
        ProtoUtils.writeBytesField(smallapps, 2, b.toByteArray());

        ByteArrayOutputStream pkt = new ByteArrayOutputStream();
        ProtoUtils.writeVarintField(pkt, 1, CPC_MSG_SMALLAPPS);
        ProtoUtils.writeBytesField(pkt, CPC_FIELD_SMALLAPPS, smallapps.toByteArray());
        return pkt.toByteArray();
    }

    private void dispatchBarometerState() {
        MiwearCPCBridge.dispatchUpstream("/miwear/smallapps/barometer", buildBarometerPacket());
    }

    private void loadPersistedBarometerCalibration(Context ctx) {
        try {
            ContentResolver cr = ctx.getContentResolver();
            if (cr == null) {
                return;
            }
            mBaroCalibrationMode = parseIntSetting(
                    Settings.Secure.getString(cr, "mcu.barometer.calibration_mode"), 0);
            mBaroManualAlti = parseIntSetting(
                    Settings.Secure.getString(cr, "mcu.barometer.manual_alti"), 0);
        } catch (Throwable ignored) {
            // Fall back to default sea-level reference.
        }
    }

    private void persistBarometerCalibration() {
        try {
            Context ctx = MiwearCPCBridge.getSystemContext();
            if (ctx != null && ctx.getContentResolver() != null) {
                Settings.Secure.putString(ctx.getContentResolver(),
                        "mcu.barometer.calibration_mode", Integer.toString(mBaroCalibrationMode));
                Settings.Secure.putString(ctx.getContentResolver(),
                        "mcu.barometer.manual_alti", Integer.toString(mBaroManualAlti));
            }
        } catch (Throwable ignored) {
            // Non-fatal.
        }
    }

    // -------------------------------------------------------------------------
    // /miwear/fitness/* (FitnessCpcProto$FitnessCpc)
    // -------------------------------------------------------------------------

    public void handleFitnessCpc(String channel, byte[] payload) {
        ensureInitialized();
        if (channel == null) {
            return;
        }
        try {
            byte[] fitness = payload != null
                    ? ProtoUtils.extractLengthDelimitedField(payload, CPC_FIELD_FITNESS)
                    : null;
            if (fitness == null && payload != null && payload.length > 0) {
                fitness = payload;
            }
            if (fitness == null || fitness.length == 0) {
                ByteArrayOutputStream ack = new ByteArrayOutputStream();
                ProtoUtils.writeVarintField(ack, 1, CPC_MSG_FITNESS);
                MiwearCPCBridge.dispatchUpstream(channel, ack.toByteArray());
                return;
            }

            int reqType = ProtoUtils.extractVarintField(fitness, 1, 0);
            // Persist latest config message per channel so AP health apps receive consistent state.
            synchronized (mFitnessConfigStore) {
                mFitnessConfigStore.put(channel, fitness.clone());
            }

            // Trigger on-demand HR if realtime sport starts; stop if sport stops.
            if (reqType == 21) { // CONFIG_SPORT_START_REALTIME_TO_AP
                byte[] rt = ProtoUtils.extractLengthDelimitedField(fitness, 14);
                int cmd = rt != null ? ProtoUtils.extractVarintField(rt, 1, 0) : 1;
                if (cmd > 0) {
                    startOnDemandHeartRate(DEFAULT_HR_TIMEOUT_MS);
                } else {
                    stopOnDemandHeartRate();
                }
            }

            Integer rspType = FITNESS_REQ_TO_RSP.get(reqType);
            byte[] outFitness = (rspType != null)
                    ? rewriteLeadingVarintField1(fitness, rspType)
                    : fitness;

            ByteArrayOutputStream env = new ByteArrayOutputStream();
            ProtoUtils.writeVarintField(env, 1, CPC_MSG_FITNESS);
            ProtoUtils.writeBytesField(env, CPC_FIELD_FITNESS, outFitness);
            MiwearCPCBridge.dispatchUpstream(channel, env.toByteArray());
        } catch (Throwable t) {
            Log.w(TAG, "handleFitnessCpc(" + channel + ") error: " + t.getMessage());
            ByteArrayOutputStream ack = new ByteArrayOutputStream();
            ProtoUtils.writeVarintField(ack, 1, 0);
            MiwearCPCBridge.dispatchUpstream(channel, ack.toByteArray());
        }
    }

    public byte[] getStoredFitnessConfig(String channel) {
        synchronized (mFitnessConfigStore) {
            byte[] raw = mFitnessConfigStore.get(channel);
            return raw != null ? raw.clone() : null;
        }
    }

    // -------------------------------------------------------------------------
    // /miwear/temperature & /miwear/battery_power/cpc & Real Battery Snapshot
    // -------------------------------------------------------------------------

    public void handleBatteryOrTempCpc(String channel, byte[] payload) {
        ensureInitialized();
        BatterySnapshot snap = readBatteryStatus();
        ByteArrayOutputStream rsp = new ByteArrayOutputStream();
        if ("/miwear/temperature".equals(channel)) {
            ProtoUtils.writeVarintField(rsp, 1, snap.tempDeciC);
        } else {
            ProtoUtils.writeVarintField(rsp, 1, snap.levelPct);
            ProtoUtils.writeVarintField(rsp, 2, snap.xiaomiChargeState);
            ProtoUtils.writeVarintField(rsp, 3, snap.tempDeciC);
        }
        MiwearCPCBridge.dispatchUpstream(channel, rsp.toByteArray());
    }

    /**
     * Reads real SM-L705F battery level, charge status, and temperature from Android's
     * sticky {@code ACTION_BATTERY_CHANGED} broadcast (zero polling, zero wakeups).
     */
    public static BatterySnapshot readBatteryStatus() {
        try {
            Context ctx = MiwearCPCBridge.getSystemContext();
            if (ctx != null) {
                IntentFilter filter = new IntentFilter();
                filter.addAction(Intent.ACTION_BATTERY_CHANGED);
                Intent battery = ctx.registerReceiver(null, filter);
                if (battery != null) {
                    int level = battery.getIntExtra(BatteryManager.EXTRA_LEVEL, -1);
                    int scale = battery.getIntExtra(BatteryManager.EXTRA_SCALE, 100);
                    int pct = (level >= 0 && scale > 0)
                            ? Math.max(0, Math.min(100, (level * 100) / scale))
                            : 85;
                    int status = battery.getIntExtra(
                            BatteryManager.EXTRA_STATUS, BatteryManager.BATTERY_STATUS_UNKNOWN);
                    int xiaomiCharge;
                    if (status == BatteryManager.BATTERY_STATUS_CHARGING) {
                        xiaomiCharge = 1;
                    } else if (status == BatteryManager.BATTERY_STATUS_FULL) {
                        xiaomiCharge = 3;
                    } else if (status == BatteryManager.BATTERY_STATUS_DISCHARGING
                            || status == BatteryManager.BATTERY_STATUS_NOT_CHARGING) {
                        xiaomiCharge = 2;
                    } else {
                        xiaomiCharge = 4;
                    }
                    int tempDeciC = battery.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, 300);
                    return new BatterySnapshot(pct, xiaomiCharge, tempDeciC);
                }
            }
        } catch (Throwable ignored) {
            // Fall back to safe defaults if BatteryService is not yet up.
        }
        return new BatterySnapshot(85, 2, 300);
    }

    /** Rewrites field 1 (varint type) of a protobuf message while preserving all remaining fields verbatim. */
    static byte[] rewriteLeadingVarintField1(byte[] msg, int newField1Value) {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        ProtoUtils.writeVarintField(out, 1, newField1Value);
        int pos = 0;
        while (pos < msg.length) {
            int fieldStart = pos;
            int[] tag = ProtoUtils.readVarint(msg, pos);
            if (tag == null) {
                break;
            }
            int fieldNum = tag[0] >>> 3;
            int wireType = tag[0] & 0x07;
            pos = tag[1];
            if (wireType == 0) {
                int[] val = ProtoUtils.readVarint(msg, pos);
                if (val == null) {
                    break;
                }
                pos = val[1];
            } else if (wireType == 1) {
                pos += 8;
            } else if (wireType == 2) {
                int[] len = ProtoUtils.readVarint(msg, pos);
                if (len == null) {
                    break;
                }
                pos = len[1] + len[0];
            } else if (wireType == 5) {
                pos += 4;
            } else {
                break;
            }
            if (pos > msg.length) {
                break;
            }
            if (fieldNum != 1) {
                out.write(msg, fieldStart, pos - fieldStart);
            }
        }
        return out.toByteArray();
    }

    private static int parseIntSetting(String raw, int fallback) {
        if (raw == null || raw.isEmpty()) {
            return fallback;
        }
        try {
            return Integer.parseInt(raw.trim());
        } catch (NumberFormatException ignored) {
            return fallback;
        }
    }
}
