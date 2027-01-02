package com.miwear.server;

import android.content.Context;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.RemoteException;
import android.provider.Settings;
import android.util.Log;
import com.xiaomi.miwear.service.IMiWearService;
import com.xiaomi.miwear.service.IMiWearServiceCallback;
import java.io.ByteArrayOutputStream;
import java.lang.reflect.Method;

/**
 * In-process HyperOS 4.0 Virtual CPC Bridge replacing the Qualcomm/BES2700
 * RpMsg/CpcServiceManager transport when running Xiaomi Watch 6 (lingxi)
 * standalone on Samsung Galaxy Watch Ultra (SM-L705F).
 *
 * Hooked from {@code MiWearManagerService.bindCpcService()} and
 * {@code isCpcReadyInternal()} inside {@code /system_ext/framework/miwear-services.jar}.
 */
public final class MiwearCPCBridge extends IMiWearService.Stub {
    private static final String TAG = "MiwearCPCBridge";
    private static volatile MiwearCPCBridge sInstance;
    private volatile IMiWearServiceCallback mConfirmedCallback;

    private final Handler mHandler;
    private final PairingBeaconHandler mPairingHandler;
    private final HealthSensorBridge mHealthBridge;
    private final WearNotificationHandler mNotificationHandler;
    private volatile IMiWearServiceCallback mCallback;
    private boolean mBootAnimCheckScheduled;

    private MiwearCPCBridge() {
        HandlerThread thread = new HandlerThread("MiwearCPCBridge");
        thread.start();
        mHandler = new Handler(thread.getLooper());
        mPairingHandler = new PairingBeaconHandler(this, mHandler);
        mHealthBridge = new HealthSensorBridge(mHandler);
        mNotificationHandler = new WearNotificationHandler();
        McuSettingsStore.setSysProp("persist.miwear.config.cpc_ready", "1");
        Log.i(TAG, "Initialized virtual CPC bridge for SM-L705F (lingxi HyperOS 4.0)");
    }

    public static boolean isEnabled() {
        String disabled = McuSettingsStore.getSysProp("persist.sys.miwear.bridge.disable", "0");
        return !"1".equals(disabled) && !"true".equalsIgnoreCase(disabled);
    }

    public static synchronized IMiWearService getService() {
        if (sInstance == null) {
            sInstance = new MiwearCPCBridge();
        }
        return sInstance;
    }

    public static Context getSystemContext() {
        try {
            Class<?> at = Class.forName("android.app.ActivityThread");
            Method current = at.getMethod("currentActivityThread");
            Object thread = current.invoke(null);
            if (thread != null) {
                Method getSysCtx = at.getMethod("getSystemContext");
                return (Context) getSysCtx.invoke(thread);
            }
        } catch (Throwable ignored) {
            // System context may not be available during earliest boot.
        }
        return null;
    }

    @Override
    public void attachCallback(IMiWearServiceCallback callback) throws RemoteException {
        mConfirmedCallback = null;
        mCallback = callback;
        if (callback == null) {
            Log.w(TAG, "CPC callback detached");
            return;
        }
        McuSettingsStore.setSysProp("persist.miwear.config.cpc_ready", "1");
        mHandler.post(() -> {
            if (mCallback != callback) return;
            try {
                mPairingHandler.ensureInitialized();
            } catch (RuntimeException e) {
                Log.e(TAG, "CPC initialization failed", e);
                return;
            }
            try {
                mHealthBridge.ensureInitialized();
            } catch (Throwable t) {
                Log.w(TAG, "HealthSensorBridge initialization skipped: " + t.getMessage());
            }
            ensureBootAnimationExit();
        });
        Log.i(TAG, "CPC callback attached");
    }

    @Override
    public void sendMessage(String channel, byte[] data) throws RemoteException {
        if (channel == null) {
            return;
        }
        final byte[] copy = data != null ? data.clone() : new byte[0];
        mHandler.post(() -> route(channel, copy));
    }

    public static void dispatchUpstream(String channel, byte[] data) {
        MiwearCPCBridge inst = sInstance;
        if (inst == null || channel == null || data == null) {
            return;
        }
        IMiWearServiceCallback cb = inst.mCallback;
        if (cb == null) {
            return;
        }
        try {
            cb.onMessageReceived(channel, data);
            if (inst.mCallback == cb && inst.mConfirmedCallback != cb) {
                inst.mConfirmedCallback = cb;
                Log.i(TAG, "CPC upstream callback delivered");
            }
        } catch (Throwable t) {
            Log.w(TAG, "dispatchUpstream(" + channel + ") failed: " + t.getMessage());
        }
    }

    private void route(String channel, byte[] payload) {
        try {
            if ("/miwear/system/cpc".equals(channel)) {
                mPairingHandler.handleSystemCpc(payload);
            } else if ("/miwear/setupWizard".equals(channel)) {
                mPairingHandler.handleSetupWizard(payload);
            } else if ("/miwear/watch_face/cpc".equals(channel)) {
                mPairingHandler.handleWatchfaceCpc(payload);
            } else if ("/miwear/updater/cpc_res_version".equals(channel)) {
                mPairingHandler.handleCpcResVersion(payload);
            } else if ("/mihealth/watch_face".equals(channel)
                    || "/miwear/watch_face".equals(channel)) {
                mPairingHandler.handleWatchFaceWearPacket(channel, payload, true);
            } else if ("/miwear/smallapps/barometer".equals(channel)) {
                mHealthBridge.handleBarometerCpc(payload);
            } else if (channel.startsWith("/miwear/fitness/")) {
                mHealthBridge.handleFitnessCpc(channel, payload);
            } else if ("/miwear/temperature".equals(channel)
                    || "/miwear/battery_power/cpc".equals(channel)) {
                mHealthBridge.handleBatteryOrTempCpc(channel, payload);
            } else if (channel.startsWith("/mihealth/")) {
                mPairingHandler.handleOutgoingWearPacketFromAp(channel, payload);
            } else if ("/miwear/system".equals(channel)
                    || "/miwear/updater".equals(channel)
                    || "/miwear/GestureService".equals(channel)
                    || "/miwear/notif".equals(channel)
                    || "/miwear/account/cpc".equals(channel)
                    || "/miwear/httpproxy/cpc".equals(channel)
                    || "/miwear/lockscreen/to_mcu".equals(channel)
                    || channel.startsWith("/miwear/modes/")
                    || "/miwear/snapshot".equals(channel)
                    || "/miwear/home".equals(channel)
                    || "/miwear/media".equals(channel)
                    || channel.startsWith("/MiwearUsageStats/")) {
                ByteArrayOutputStream ack = new ByteArrayOutputStream();
                ProtoUtils.writeVarintField(ack, 1, 0);
                dispatchUpstream(channel, ack.toByteArray());
            } else {
                ByteArrayOutputStream ack = new ByteArrayOutputStream();
                ProtoUtils.writeVarintField(ack, 1, 0);
                dispatchUpstream(channel, ack.toByteArray());
            }
        } catch (Throwable t) {
            Log.w(TAG, "route(" + channel + ") error", t);
        }
    }

    public void ensureBootAnimationExit() {
        if (mBootAnimCheckScheduled) {
            return;
        }
        mBootAnimCheckScheduled = true;
        mHandler.postDelayed(() -> {
            String exit = McuSettingsStore.getSysProp("service.bootanim.exit", "0");
            if (!"1".equals(exit) && "1".equals(McuSettingsStore.getSysProp("sys.boot_completed", "0"))) {
                Log.w(TAG, "Boot animation still active after 15s; requesting graceful exit");
                McuSettingsStore.setSysProp("service.bootanim.exit", "1");
            }
        }, 15000L);
    }

    public void markDeviceProvisioned() {
        Context ctx = getSystemContext();
        if (ctx == null) {
            return;
        }
        try {
            Settings.Global.putInt(ctx.getContentResolver(), Settings.Global.DEVICE_PROVISIONED, 1);
            Settings.Secure.putInt(ctx.getContentResolver(), "user_setup_complete", 1);
            Settings.Secure.putInt(ctx.getContentResolver(), "setup_wizard_has_run", 1);
            McuSettingsStore.setSysProp("mcu.persist.setup_wizard", "1");
            Log.i(TAG, "Marked DEVICE_PROVISIONED=1, user_setup_complete=1");
        } catch (Throwable t) {
            Log.w(TAG, "markDeviceProvisioned error", t);
        }
    }

    public void onDeviceBonded(String userId) {
        // Report the bind result first. Only the wizard finish/skip event provisions the device.
        dispatchUpstream("/miwear/setupWizard", buildBtPairResultPacket(true));
        dispatchUpstream("/miwear/setupWizard", buildMiwearBindResultPacket(0));
        Log.i(TAG, "Device bound; waiting for wizard completion");
    }

    public void onIncomingWearPacket(int type, int id, byte[] payload) {
        if (type == 1) {
            dispatchUpstream("/mihealth/account", payload);
        } else if (type == 2) {
            dispatchUpstream("/mihealth/system", payload);
            dispatchUpstream("/miwear/system", payload);
        } else if (type == 7) {
            dispatchUpstream("/mihealth/notification", payload);
            mNotificationHandler.handleRemoteNotification(payload);
        } else {
            String ch = mapWearPacketTypeToChannel(type);
            if (ch != null) {
                dispatchUpstream(ch, payload);
            }
        }
    }

    public static String mapWearPacketTypeToChannel(int type) {
        switch (type) {
            case 1: return "/mihealth/account";
            case 2: return "/mihealth/system";
            case 4: return "/mihealth/watch_face";
            case 5: return "/mihealth/nfc";
            case 7: return "/mihealth/notification";
            case 8: return "/mihealth/fitness";
            case 9: return "/mihealth/lpa";
            case 10: return "/mihealth/weather";
            case 11: return "/mihealth/stock";
            case 12: return "/mihealth/calendar";
            case 13: return "/mihealth/factory";
            case 14: return "/mihealth/aivs";
            case 15: return "/mihealth/market";
            case 16: return "/mihealth/gnss";
            case 17: return "/mihealth/clock";
            case 18: return "/mihealth/media";
            case 19: return "/mihealth/alexa";
            case 20: return "/mihealth/thirdparty_app";
            case 21: return "/mihealth/contact";
            case 22: return "/mihealth/mass";
            case 23: return "/mihealth/interconnection";
            default: return null;
        }
    }

    public static byte[] buildBtPairDisplayPacket(
            int pinCode, String name, byte[] addr, int transport) {
        ByteArrayOutputStream disp = new ByteArrayOutputStream();
        ProtoUtils.writeVarintField(disp, 1, Math.max(0, pinCode));
        ProtoUtils.writeStringField(disp, 2, (name == null || name.isEmpty()) ? "Phone" : name);
        ProtoUtils.writeBytesField(disp, 3, addr != null ? addr : new byte[6]);
        ProtoUtils.writeVarintField(disp, 4, transport);

        ByteArrayOutputStream body = new ByteArrayOutputStream();
        ProtoUtils.writeVarintField(body, 1, 1); // BTPairInfo.DISPLAY
        ProtoUtils.writeBytesField(body, 2, disp.toByteArray());

        ByteArrayOutputStream mid = new ByteArrayOutputStream();
        ProtoUtils.writeVarintField(mid, 1, 1); // SetupWizard.BT_PAIR_INFO
        ProtoUtils.writeBytesField(mid, 2, body.toByteArray());

        ByteArrayOutputStream out = new ByteArrayOutputStream();
        ProtoUtils.writeVarintField(out, 1, 1);
        ProtoUtils.writeBytesField(out, 2, mid.toByteArray());
        return out.toByteArray();
    }

    public static byte[] buildBtPairResultPacket(boolean success) {
        ByteArrayOutputStream r = new ByteArrayOutputStream();
        ProtoUtils.writeVarintField(r, 1, success ? 1 : 0);

        ByteArrayOutputStream body = new ByteArrayOutputStream();
        ProtoUtils.writeVarintField(body, 1, 3);
        ProtoUtils.writeBytesField(body, 4, r.toByteArray());

        ByteArrayOutputStream mid = new ByteArrayOutputStream();
        ProtoUtils.writeVarintField(mid, 1, 1);
        ProtoUtils.writeBytesField(mid, 2, body.toByteArray());

        ByteArrayOutputStream out = new ByteArrayOutputStream();
        ProtoUtils.writeVarintField(out, 1, 1);
        ProtoUtils.writeBytesField(out, 2, mid.toByteArray());
        return out.toByteArray();
    }

    public static byte[] buildMiwearBindStartPacket() {
        ByteArrayOutputStream inner = new ByteArrayOutputStream();
        ProtoUtils.writeVarintField(inner, 1, 0); // MiwearBindInfo.START

        ByteArrayOutputStream mid = new ByteArrayOutputStream();
        ProtoUtils.writeVarintField(mid, 1, 2); // SetupWizard.MIWEAR_BIND_INFO
        ProtoUtils.writeBytesField(mid, 3, inner.toByteArray());

        ByteArrayOutputStream out = new ByteArrayOutputStream();
        ProtoUtils.writeVarintField(out, 1, 1);
        ProtoUtils.writeBytesField(out, 2, mid.toByteArray());
        return out.toByteArray();
    }

    public static byte[] buildMiwearBindResultPacket(int resultCode) {
        ByteArrayOutputStream r = new ByteArrayOutputStream();
        ProtoUtils.writeVarintField(r, 1, resultCode);

        ByteArrayOutputStream inner = new ByteArrayOutputStream();
        ProtoUtils.writeVarintField(inner, 1, 1);
        ProtoUtils.writeBytesField(inner, 2, r.toByteArray());

        ByteArrayOutputStream mid = new ByteArrayOutputStream();
        ProtoUtils.writeVarintField(mid, 1, 2);
        ProtoUtils.writeBytesField(mid, 3, inner.toByteArray());

        ByteArrayOutputStream out = new ByteArrayOutputStream();
        ProtoUtils.writeVarintField(out, 1, 1);
        ProtoUtils.writeBytesField(out, 2, mid.toByteArray());
        return out.toByteArray();
    }
}
