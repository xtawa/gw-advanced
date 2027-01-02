package com.gwadvanced.pw5;

import android.content.Context;
import android.content.ContextWrapper;
import android.net.ConnectivityManager;
import android.net.Network;
import android.net.NetworkCapabilities;
import android.net.NetworkRequest;
import android.os.Binder;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.Message;
import android.os.Messenger;
import android.os.Process;
import android.util.Log;
import java.lang.reflect.Constructor;
import java.lang.reflect.Method;

/**
 * Lightweight zero-polling Wi-Fi NetworkRequest keepalive for Pixel Watch 5 DSU on SM-L705F.
 *
 * Keeps wlan0 connected indefinitely for LAN/ADB even when direct Wi-Fi cannot pass Google's
 * captive-portal check (e.g. mainland China router without proxy), while keeping Bluetooth
 * COMPANION_PROXY (phone VPN) as the Active Default Network for Google/Gemini/Fitbit/Play traffic.
 *
 * Mechanism:
 *   Holds a single non-INTERNET TRANSPORT_WIFI NetworkRequest (matching WearSettings' own
 *   REQUEST while inside Wi-Fi settings). Because the request does not require
 *   NET_CAPABILITY_INTERNET or NET_CAPABILITY_VALIDATED, ConnectivityService never sends
 *   CMD_UNWANTED_NETWORK (score=0) to tear down unvalidated Wi-Fi, yet default INTERNET
 *   requests still route through VALIDATED COMPANION_PROXY (or switch to Wi-Fi automatically
 *   whenever a Google-reachable Wi-Fi is connected).
 *
 * Memory optimization:
 *   Primary path calls IConnectivityManager.requestNetwork() directly without initializing
 *   ActivityThread.systemMain(), saving ~17 MiB PSS (~38 MiB PSS vs ~55 MiB PSS) with 0% idle
 *   CPU (blocked on Looper epoll_wait). Falls back to ConnectivityManager(ContextWrapper, icm)
 *   if a future Android release changes the internal AIDL method signature.
 *
 * Opt-out:
 *   setprop persist.gw_port.wifi_keepalive 0
 */
public final class GwWifiKeepalive {
    private static final String TAG = "GwWifiKeepalive";
    private static final int LEGACY_TYPE_NONE = -1;
    // Keep strong references to binder token and Messenger so GC never collects them.
    private static Object sRetainedCallback;
    private static Binder sRetainedToken;

    public static void main(String[] args) {
        Looper.prepareMainLooper();
        if ("0".equals(getSystemProperty("persist.gw_port.wifi_keepalive"))) {
            Log.i(TAG, "Disabled via persist.gw_port.wifi_keepalive=0; idling without request");
            Looper.loop();
            return;
        }

        final String pkg = (Process.myUid() == Process.SHELL_UID)
                ? "com.android.shell"
                : "android";

        for (int attempt = 1; ; attempt++) {
            try {
                IBinder binder = getConnectivityBinder();
                Class<?> icmCls = Class.forName("android.net.IConnectivityManager");
                Class<?> stubCls = Class.forName("android.net.IConnectivityManager$Stub");
                Object icm = stubCls.getMethod("asInterface", IBinder.class).invoke(null, binder);
                linkConnectivityServiceDeath(binder);

                NetworkRequest req = new NetworkRequest.Builder()
                        .addTransportType(NetworkCapabilities.TRANSPORT_WIFI)
                        .removeCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET)
                        .build();

                String mode;
                if (tryDirectBinderRequest(icmCls, icm, pkg, req)) {
                    mode = "direct-icm";
                } else {
                    requestViaConnectivityManagerFallback(icmCls, icm, pkg, req);
                    mode = "cm-fallback";
                }
                Log.i(TAG, "Registered non-INTERNET TRANSPORT_WIFI keepalive (uid="
                        + Process.myUid() + ", pkg=" + pkg + ", mode=" + mode + ")");
                break;
            } catch (Throwable t) {
                Log.w(TAG, "Attempt " + attempt + " failed; retrying in 3s: " + t);
                try {
                    Thread.sleep(3000);
                } catch (InterruptedException ignored) {
                }
            }
        }
        Looper.loop();
    }

    private static IBinder getConnectivityBinder() throws Exception {
        Class<?> smCls = Class.forName("android.os.ServiceManager");
        IBinder binder = (IBinder) smCls.getMethod("getService", String.class)
                .invoke(null, Context.CONNECTIVITY_SERVICE);
        if (binder == null) {
            throw new IllegalStateException("connectivity binder not ready");
        }
        return binder;
    }

    @SuppressWarnings({"unchecked", "rawtypes"})
    private static boolean tryDirectBinderRequest(
            Class<?> icmCls, Object icm, String pkg, NetworkRequest req) {
        try {
            Method target = findRequestNetworkMethod(icmCls);
            if (target == null) {
                return false;
            }
            NetworkCapabilities nc = (NetworkCapabilities)
                    NetworkRequest.class.getField("networkCapabilities").get(req);
            Class<?> typeCls = Class.forName("android.net.NetworkRequest$Type");
            int reqType = ((Enum) Enum.valueOf((Class) typeCls, "REQUEST")).ordinal();

            Messenger messenger = new Messenger(new Handler(Looper.getMainLooper()) {
                @Override
                public void handleMessage(Message msg) {
                    // CALLBACK_AVAILABLE=2, CALLBACK_LOST=5 in ConnectivityManager
                    if (msg.what == 2 || msg.what == 5) {
                        Log.i(TAG, "Wi-Fi keepalive event what=" + msg.what);
                    }
                }
            });
            Binder token = new Binder();
            sRetainedCallback = messenger;
            sRetainedToken = token;

            Object registered = target.invoke(
                    icm,
                    Process.myUid(),
                    nc,
                    reqType,
                    messenger,
                    0,
                    token,
                    LEGACY_TYPE_NONE,
                    0,
                    pkg,
                    null,
                    0);
            Log.i(TAG, "Direct IConnectivityManager.requestNetwork -> " + registered);
            return true;
        } catch (Throwable t) {
            Log.w(TAG, "Direct IConnectivityManager path unavailable (" + t + "); falling back");
            return false;
        }
    }

    private static Method findRequestNetworkMethod(Class<?> icmCls) {
        for (Method m : icmCls.getDeclaredMethods()) {
            if (!"requestNetwork".equals(m.getName())) {
                continue;
            }
            Class<?>[] p = m.getParameterTypes();
            if (p.length == 11
                    && p[0] == int.class
                    && p[1] == NetworkCapabilities.class
                    && p[2] == int.class
                    && p[3] == Messenger.class
                    && p[4] == int.class
                    && p[5] == IBinder.class
                    && p[6] == int.class
                    && p[7] == int.class
                    && p[8] == String.class
                    && p[9] == String.class
                    && p[10] == int.class) {
                return m;
            }
        }
        return null;
    }

    private static void requestViaConnectivityManagerFallback(
            Class<?> icmCls, Object icm, final String pkg, NetworkRequest req) throws Exception {
        Class<?> atCls = Class.forName("android.app.ActivityThread");
        Object at = atCls.getMethod("systemMain").invoke(null);
        Context sysCtx = (Context) atCls.getMethod("getSystemContext").invoke(at);
        Context wrapped = new ContextWrapper(sysCtx) {
            @Override
            public String getPackageName() {
                return pkg;
            }

            @Override
            public String getOpPackageName() {
                return pkg;
            }

            @Override
            public String getAttributionTag() {
                return null;
            }
        };
        Constructor<ConnectivityManager> ctor =
                ConnectivityManager.class.getConstructor(Context.class, icmCls);
        ConnectivityManager cm = ctor.newInstance(wrapped, icm);
        ConnectivityManager.NetworkCallback cb = new ConnectivityManager.NetworkCallback() {
            @Override
            public void onAvailable(Network network) {
                Log.i(TAG, "Wi-Fi keepalive active on network " + network);
            }

            @Override
            public void onLost(Network network) {
                Log.i(TAG, "Wi-Fi network lost: " + network + " (request stays armed)");
            }
        };
        sRetainedCallback = cb;
        cm.requestNetwork(req, cb);
    }

    private static void linkConnectivityServiceDeath(IBinder binder) {
        try {
            binder.linkToDeath(new IBinder.DeathRecipient() {
                @Override
                public void binderDied() {
                    Log.w(TAG, "connectivity service died; exiting for init restart");
                    System.exit(1);
                }
            }, 0);
        } catch (Throwable t) {
            Log.w(TAG, "Could not linkToDeath on connectivity service: " + t);
        }
    }

    private static String getSystemProperty(String key) {
        try {
            Class<?> spCls = Class.forName("android.os.SystemProperties");
            return (String) spCls.getMethod("get", String.class, String.class)
                    .invoke(null, key, "");
        } catch (Throwable ignored) {
            return "";
        }
    }
}
