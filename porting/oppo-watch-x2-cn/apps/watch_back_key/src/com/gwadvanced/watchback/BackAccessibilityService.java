package com.gwadvanced.watchback;

import android.accessibilityservice.AccessibilityService;
import android.content.Intent;
import android.database.ContentObserver;
import android.os.Handler;
import android.os.Looper;
import android.provider.Settings;
import android.view.accessibility.AccessibilityEvent;

import java.net.DatagramPacket;
import java.net.DatagramSocket;
import java.net.InetAddress;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * Ultra-lightweight AccessibilityService with two zero-polling responsibilities:
 *   1. Performing GLOBAL_ACTION_BACK fallback when requested by BackDispatcher.
 *   2. Forwarding window and launcher scene tokens ("FOCUS <pkg>/<cls>")
 *      over localhost UDP (127.0.0.1:47321) to gw_bezel_daemon so the virtual bezel
 *      can switch Control Panel pages and WatchFace/Health tiles horizontally with
 *      ZERO background polling and ZERO view-hierarchy inspection.
 */
public final class BackAccessibilityService extends AccessibilityService {
    private static final String DAEMON_HOST = "127.0.0.1";
    private static final int DAEMON_PORT = 47321;

    private static volatile BackAccessibilityService sInstance;
    private static volatile String sLastFocusToken = "";
    private static final ExecutorService UDP_EXEC = Executors.newSingleThreadExecutor();

    private static final String LAUNCHER = "com.heytap.wearable.launcher";
    private static final String PANEL = "quick_center_show";
    private String baseToken = "";
    private String beforePanel = "";
    private boolean panelVisible;
    private boolean observing;
    private final ContentObserver panelObserver = new ContentObserver(new Handler(Looper.getMainLooper())) {
        @Override public void onChange(boolean selfChange) {
            refreshPanel();
        }
    };

    private void refreshPanel() {
        boolean wasVisible = panelVisible;
        try {
            panelVisible = Settings.Global.getInt(getContentResolver(), PANEL, 0) == 1;
        } catch (SecurityException ignored) {
            panelVisible = false;
        }
        if (wasVisible && !panelVisible && isPanelWindow(baseToken)) {
            baseToken = beforePanel;
        }
        publishScene();
    }

    private static boolean isPanelWindow(String name) {
        return name.contains("GlobalWindow") || name.contains("QuickCenter") ||
                name.contains("QuickSettings") || name.contains("ControlPanel") ||
                name.contains("ControlCenter") || name.contains("StatusBarWindowView");
    }

    private void stopObserving() {
        if (observing) {
            getContentResolver().unregisterContentObserver(panelObserver);
            observing = false;
        }
    }

    public static boolean performBack() {
        BackAccessibilityService svc = sInstance;
        if (svc == null) {
            return false;
        }
        try {
            return svc.performGlobalAction(GLOBAL_ACTION_BACK);
        } catch (Throwable ignored) {
            return false;
        }
    }

    public static boolean isConnected() {
        return sInstance != null;
    }

    @Override
    protected void onServiceConnected() {
        super.onServiceConnected();
        sInstance = this;
        sLastFocusToken = "";
        stopObserving();
        try {
            getContentResolver().registerContentObserver(Settings.Global.getUriFor(PANEL), false, panelObserver);
            observing = true;
        } catch (SecurityException ignored) {
            // ROM may restrict access. Window events still work.
        }
        refreshPanel();
    }

    @Override
    public void onAccessibilityEvent(AccessibilityEvent event) {
        if (event == null) {
            return;
        }
        final CharSequence pkgCs = event.getPackageName();
        final CharSequence clsCs = event.getClassName();
        final String pkg = (pkgCs != null) ? sanitizeToken(pkgCs.toString()) : "";
        final String cls = (clsCs != null) ? sanitizeToken(clsCs.toString()) : "";
        if (pkg.isEmpty() && cls.isEmpty()) {
            return;
        }
        // Ignore our own transparent trigger activity and transient non-interactive toasts/IMEs
        if ("com.gwadvanced.watchback".equals(pkg)
                || cls.contains("Toast")
                || cls.contains("InputMethod")) {
            return;
        }

        boolean window = event.getEventType() == AccessibilityEvent.TYPE_WINDOW_STATE_CHANGED;
        // A single Launcher activity hosts multiple pages. Only accept scene
        // classes from the foreground launcher, never text or a view tree.
        if (!window) {
            if (!LAUNCHER.equals(pkg) || (!baseToken.isEmpty() && !baseToken.startsWith(LAUNCHER + "/")) ||
                    !isLauncherScene(cls)) return;
        }
        if (panelVisible && (LAUNCHER.equals(pkg) || "com.android.systemui".equals(pkg))) {
            // Keep the last underlying page for a close without an Activity change.
            publishScene();
            return;
        }
        if (isPanelWindow(cls) && !isPanelWindow(baseToken)) beforePanel = baseToken;
        baseToken = cls.isEmpty() ? pkg : (pkg + "/" + cls);
        publishScene();
    }

    private static boolean isLauncherScene(String name) {
        return name.equals("android.widget.GridView") || name.contains("Honeycomb") || name.contains("HoneyComb") ||
                name.contains("Beehive") || name.contains("BeeHive") ||
                name.contains("AppGrid") || name.contains("AppsGrid") ||
                name.contains("Hexagon") || name.contains("BubbleGrid") || name.contains("GridMenu") ||
                name.contains("AppList") || name.contains("AppsList") || name.contains("AllApps") ||
                name.contains("WatchFace") || name.contains("Watchface") || name.contains("TilePager");
    }

    private void publishScene() {
        final String token = panelVisible ? LAUNCHER + "/QuickCenter" :
                (baseToken.isEmpty() ? "unknown" : baseToken);
        if (token.equals(sLastFocusToken)) {
            return;
        }
        sLastFocusToken = token;

        UDP_EXEC.execute(new Runnable() {
            @Override
            public void run() {
                sendFocusPacket(token);
            }
        });
    }

    private static String sanitizeToken(String s) {
        if (s == null) return "";
        String t = s.trim();
        if (t.length() > 160) {
            t = t.substring(0, 160);
        }
        StringBuilder sb = new StringBuilder(t.length());
        for (int i = 0; i < t.length(); i++) {
            char c = t.charAt(i);
            if (c > 0x20 && c < 0x7f) {
                sb.append(c);
            }
        }
        return sb.toString();
    }

    private static void sendFocusPacket(String token) {
        try (DatagramSocket sock = new DatagramSocket()) {
            byte[] payload = ("FOCUS " + token + "\n").getBytes(StandardCharsets.UTF_8);
            InetAddress addr = InetAddress.getByName(DAEMON_HOST);
            sock.send(new DatagramPacket(payload, payload.length, addr, DAEMON_PORT));
        } catch (Throwable ignored) {
            // Best-effort passive notification; never crash or log-spam if daemon is restarting.
        }
    }

    @Override
    public void onInterrupt() {
        // No-op.
    }

    @Override
    public boolean onUnbind(Intent intent) {
        stopObserving();
        if (sInstance == this) {
            sInstance = null;
            sLastFocusToken = "";
        }
        return super.onUnbind(intent);
    }

    @Override
    public void onDestroy() {
        stopObserving();
        if (sInstance == this) {
            sInstance = null;
            sLastFocusToken = "";
        }
        super.onDestroy();
    }
}
