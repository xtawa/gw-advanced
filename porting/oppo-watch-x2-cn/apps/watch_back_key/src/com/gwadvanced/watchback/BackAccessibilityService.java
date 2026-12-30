package com.gwadvanced.watchback;

import android.accessibilityservice.AccessibilityService;
import android.content.Intent;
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
 *   2. Forwarding passive TYPE_WINDOW_STATE_CHANGED focus tokens ("FOCUS <pkg>/<cls>")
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
    }

    @Override
    public void onAccessibilityEvent(AccessibilityEvent event) {
        if (event == null || event.getEventType() != AccessibilityEvent.TYPE_WINDOW_STATE_CHANGED) {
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

        final String token = cls.isEmpty() ? pkg : (pkg + "/" + cls);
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
        if (sInstance == this) {
            sInstance = null;
            sLastFocusToken = "";
        }
        return super.onUnbind(intent);
    }

    @Override
    public void onDestroy() {
        if (sInstance == this) {
            sInstance = null;
            sLastFocusToken = "";
        }
        super.onDestroy();
    }
}
