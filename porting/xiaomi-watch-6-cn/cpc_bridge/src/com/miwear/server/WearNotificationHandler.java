package com.miwear.server;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.content.Context;
import android.os.Bundle;
import android.os.PowerManager;
import android.os.VibrationEffect;
import android.os.Vibrator;
import android.util.Log;

/**
 * Decodes incoming Mi Fitness WearPacket type 7 (Notification) payloads and
 * mirrors them to local Android notifications with standard VibrationEffect
 * haptic feedback and screen wake-up.
 */
public final class WearNotificationHandler {
    private static final String TAG = "WearNotifHandler";
    private static final String CHANNEL_ID = "phone_notifications";

    private NotificationManager mNotificationManager;
    private boolean mChannelCreated;

    public void handleRemoteNotification(byte[] wearPacket) {
        if (wearPacket == null || wearPacket.length == 0) {
            return;
        }
        try {
            byte[] notifBlock = ProtoUtils.extractLengthDelimitedField(wearPacket, 9);
            if (notifBlock == null) {
                Log.d(TAG, "handleRemoteNotification: field 9 (Notification) not found");
                return;
            }
            byte[] notifyData = ProtoUtils.extractLengthDelimitedField(notifBlock, 1);
            if (notifyData != null) {
                processNotifyData(notifyData);
                return;
            }
            byte[] cancelBlock = ProtoUtils.extractLengthDelimitedField(notifBlock, 3);
            if (cancelBlock != null) {
                int uid = ProtoUtils.extractVarintField(cancelBlock, 1, 0);
                cancelLocalNotification(uid);
                return;
            }
            int cancelUid = ProtoUtils.extractVarintField(notifBlock, 3, -1);
            if (cancelUid >= 0) {
                cancelLocalNotification(cancelUid);
            }
        } catch (Throwable t) {
            Log.w(TAG, "handleRemoteNotification error", t);
        }
    }

    private void processNotifyData(byte[] notifyData) {
        String appId = ProtoUtils.extractStringField(notifyData, 1);
        String appName = ProtoUtils.extractStringField(notifyData, 2);
        String title = ProtoUtils.extractStringField(notifyData, 3);
        String text = ProtoUtils.extractStringField(notifyData, 4);
        String subTitle = ProtoUtils.extractStringField(notifyData, 5);
        int uid = ProtoUtils.extractVarintField(notifyData, 7, 0);
        if (uid == 0) {
            uid = (appId + ":" + title + ":" + text).hashCode() & 0x7FFFFFFF;
        }
        Log.i(TAG, "RemoteNotification item: appId=" + appId + ", title=" + title + ", uid=" + uid);
        postLocalNotification(appId, appName, title, text, subTitle, uid);
    }

    private synchronized NotificationManager getNotificationManager(Context ctx) {
        if (mNotificationManager == null && ctx != null) {
            mNotificationManager =
                    (NotificationManager) ctx.getSystemService(Context.NOTIFICATION_SERVICE);
        }
        return mNotificationManager;
    }

    private synchronized void ensureChannel(NotificationManager nm) {
        if (mChannelCreated || nm == null) {
            return;
        }
        try {
            NotificationChannel ch = new NotificationChannel(
                    CHANNEL_ID, "Phone Notifications", NotificationManager.IMPORTANCE_HIGH);
            ch.enableVibration(true);
            nm.createNotificationChannel(ch);
            mChannelCreated = true;
        } catch (Throwable t) {
            Log.w(TAG, "ensureChannel error", t);
        }
    }

    private void postLocalNotification(
            String appId, String appName, String title, String text, String subTitle, int uid) {
        Context ctx = MiwearCPCBridge.getSystemContext();
        NotificationManager nm = getNotificationManager(ctx);
        if (ctx == null || nm == null) {
            Log.w(TAG, "postLocalNotification: Context or NotificationManager not ready");
            return;
        }
        ensureChannel(nm);
        try {
            Bundle extras = new Bundle();
            if (!title.isEmpty()) {
                extras.putString("android.title", title);
            }
            if (!text.isEmpty()) {
                extras.putString("android.text", text);
            }
            if (!appName.isEmpty()) {
                extras.putString("android.subText", appName);
            } else if (!subTitle.isEmpty()) {
                extras.putString("android.subText", subTitle);
            }
            Notification notif = new Notification.Builder(ctx, CHANNEL_ID)
                    .setSmallIcon(android.R.drawable.ic_dialog_info)
                    .setContentTitle(title.isEmpty() ? appName : title)
                    .setContentText(text)
                    .setAutoCancel(true)
                    .addExtras(extras)
                    .build();
            nm.notify("miwear_" + appId, uid, notif);
            wakeScreen(ctx);
            triggerHapticFeedback(ctx);
        } catch (Throwable t) {
            Log.w(TAG, "postLocalNotification error", t);
        }
    }

    private void cancelLocalNotification(int uid) {
        Context ctx = MiwearCPCBridge.getSystemContext();
        NotificationManager nm = getNotificationManager(ctx);
        if (nm == null) {
            return;
        }
        try {
            nm.cancel(uid);
        } catch (Throwable t) {
            Log.w(TAG, "cancelLocalNotification error", t);
        }
    }

    private void wakeScreen(Context ctx) {
        try {
            PowerManager pm = (PowerManager) ctx.getSystemService(Context.POWER_SERVICE);
            if (pm != null) {
                @SuppressWarnings("deprecation")
                PowerManager.WakeLock wl = pm.newWakeLock(
                        PowerManager.SCREEN_BRIGHT_WAKE_LOCK | PowerManager.ACQUIRE_CAUSES_WAKEUP,
                        "MiwearBridge:NotificationWakeLock");
                wl.acquire(3000L);
            }
        } catch (Throwable ignored) {
            // Best-effort screen wake.
        }
    }

    private void triggerHapticFeedback(Context ctx) {
        try {
            Vibrator vib = (Vibrator) ctx.getSystemService(Context.VIBRATOR_SERVICE);
            if (vib != null && vib.hasVibrator()) {
                vib.vibrate(VibrationEffect.createOneShot(180L, VibrationEffect.DEFAULT_AMPLITUDE));
            }
        } catch (Throwable ignored) {
            // Best-effort vibration.
        }
    }
}
