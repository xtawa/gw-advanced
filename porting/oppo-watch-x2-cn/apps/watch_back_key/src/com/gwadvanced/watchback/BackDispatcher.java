package com.gwadvanced.watchback;

import android.content.Context;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.widget.Toast;

import java.net.DatagramPacket;
import java.net.DatagramSocket;
import java.net.InetAddress;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.atomic.AtomicBoolean;
import java.util.concurrent.atomic.AtomicLong;

/**
 * Dispatches system BACK cleanly after the transparent trigger activity finishes
 * so focus returns to the underlying foreground app first.
 *
 * Resilient 3-tier global execution strategy:
 *   1. Kernel-native path (<3 ms, zero fork): UDP `BACK` to gw_bezel_daemon
 *      (127.0.0.1:47321), which injects EV_KEY KEY_BACK (158) via uinput so Back works
 *      globally across Compose apps (Bilibili), Control Panel, dialogs, Settings,
 *      WatchFaces, and all 3rd-party apps without needing AccessibilityService focus.
 *   2. Accessibility fast path (<5 ms): BackAccessibilityService.performBack().
 *   3. Root fallback (works out of the box with BakaSU): `su -c "input keyevent 4"`,
 *      plus one-shot auto-enable of BackAccessibilityService so passive window focus
 *      tracking and Accessibility fallback stay connected.
 */
public final class BackDispatcher {
    private static final String DAEMON_HOST = "127.0.0.1";
    private static final int DAEMON_PORT = 47321;
    private static final int UDP_TIMEOUT_MS = 120;
    private static final long DEBOUNCE_MS = 120L;
    private static final long FOCUS_SETTLE_MS = 60L;
    private static final String SERVICE_COMPONENT =
            "com.gwadvanced.watchback/com.gwadvanced.watchback.BackAccessibilityService";

    private static final ExecutorService EXECUTOR = Executors.newSingleThreadExecutor();
    private static final Handler MAIN = new Handler(Looper.getMainLooper());
    private static final AtomicLong LAST_TRIGGER_MS = new AtomicLong(0L);
    private static final AtomicBoolean BOOTSTRAP_ATTEMPTED = new AtomicBoolean(false);

    private BackDispatcher() {}

    public static void triggerBack(final Context appCtx) {
        final long now = SystemClock.uptimeMillis();
        final long prev = LAST_TRIGGER_MS.get();
        if (now - prev < DEBOUNCE_MS) {
            return;
        }
        if (!LAST_TRIGGER_MS.compareAndSet(prev, now)) {
            return;
        }

        EXECUTOR.execute(new Runnable() {
            @Override
            public void run() {
                try {
                    Thread.sleep(FOCUS_SETTLE_MS);
                } catch (InterruptedException ignored) {
                    Thread.currentThread().interrupt();
                }

                // Tier 1: Native kernel KEY_BACK injection via gw_bezel_daemon uinput
                if (sendDaemonBack()) {
                    if (!BackAccessibilityService.isConnected()
                            && BOOTSTRAP_ATTEMPTED.compareAndSet(false, true)) {
                        enableAccessibilityViaSu();
                    }
                    return;
                }

                // Tier 2: AccessibilityService GLOBAL_ACTION_BACK
                if (BackAccessibilityService.performBack()) {
                    return;
                }

                // Tier 3: Root shell fallback + one-shot AccessibilityService bootstrap
                boolean rootOk = runSuCommand("input keyevent 4");
                if (rootOk) {
                    if (BOOTSTRAP_ATTEMPTED.compareAndSet(false, true)) {
                        enableAccessibilityViaSu();
                    }
                    return;
                }

                MAIN.post(new Runnable() {
                    @Override
                    public void run() {
                        Toast.makeText(
                                appCtx,
                                "请授予「返回」Root 或开启无障碍服务",
                                Toast.LENGTH_SHORT
                        ).show();
                    }
                });
            }
        });
    }

    private static boolean sendDaemonBack() {
        try (DatagramSocket sock = new DatagramSocket()) {
            sock.setSoTimeout(UDP_TIMEOUT_MS);
            sock.connect(InetAddress.getByName(DAEMON_HOST), DAEMON_PORT);
            byte[] tx = "BACK\n".getBytes(StandardCharsets.UTF_8);
            sock.send(new DatagramPacket(tx, tx.length));
            byte[] rx = new byte[64];
            DatagramPacket in = new DatagramPacket(rx, rx.length);
            sock.receive(in);
            String reply = new String(in.getData(), in.getOffset(), in.getLength(),
                    StandardCharsets.UTF_8).trim();
            return reply.startsWith("OK back");
        } catch (Throwable ignored) {
            return false;
        }
    }

    private static void enableAccessibilityViaSu() {
        final String cmd =
                "cur=$(settings get secure enabled_accessibility_services 2>/dev/null); "
                        + "case \"$cur\" in "
                        + "  *\"" + SERVICE_COMPONENT + "\"*) ;; "
                        + "  \"\"|null) settings put secure enabled_accessibility_services \"" + SERVICE_COMPONENT + "\" ;; "
                        + "  *) settings put secure enabled_accessibility_services \"${cur}:" + SERVICE_COMPONENT + "\" ;; "
                        + "esac; "
                        + "settings put secure accessibility_enabled 1";
        runSuCommand(cmd);
    }

    private static boolean runSuCommand(String shellCmd) {
        Process proc = null;
        try {
            proc = new ProcessBuilder("su", "-c", shellCmd)
                    .redirectErrorStream(true)
                    .start();
            int code = proc.waitFor();
            return code == 0;
        } catch (Throwable ignored) {
            return false;
        } finally {
            if (proc != null) {
                try {
                    proc.destroy();
                } catch (Throwable ignored) {
                }
            }
        }
    }
}
