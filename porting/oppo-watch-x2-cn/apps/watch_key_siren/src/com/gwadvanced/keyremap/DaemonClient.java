package com.gwadvanced.keyremap;

import android.content.ComponentName;
import android.content.pm.ActivityInfo;
import android.content.pm.PackageManager;

import java.net.DatagramPacket;
import java.net.DatagramSocket;
import java.net.InetAddress;
import java.nio.charset.StandardCharsets;
import java.util.HashMap;
import java.util.Map;

/**
 * Localhost UDP client (127.0.0.1:47321) for gw_bezel_daemon's physical key
 * remapper protocol (`KEYGET`, `KEYSET`, `KEYRESET`, `BACK`).
 */
public final class DaemonClient {
    public static final String HOST = "127.0.0.1";
    public static final int PORT = 47321;
    public static final int TIMEOUT_MS = 280;

    public static final String[] BUILTIN_ACTIONS = {
            "DEFAULT",
            "SIREN",
            "BACK",
            "HOME",
            "RECENTS",
            "FLASHLIGHT",
            "MINIMAL_MODE",
            "ENG_MENU",
            "POWER_MENU",
            "NONE",
    };

    public static final String[] BUILTIN_LABELS = {
            "系统默认 (不拦截)",
            "86dB 紧急高分贝警报",
            "全局返回 (原生内核)",
            "返回表盘桌面 (Home)",
            "最近任务 (多任务)",
            "高亮度手电筒 / SOS",
            "极简省电表盘",
            "工程菜单 (硬件诊断)",
            "长按电源/关机菜单",
            "禁用 (无动作)",
    };

    public static final class KeyState {
        public boolean enabled = true;
        public int longMs = 1600;
        public int actionCode = 0;
        public String topShort = "DEFAULT";
        public String topDouble = "DEFAULT";
        public String topLong = "DEFAULT";
        public String funcShort = "BACK";
        public String funcDouble = "DEFAULT";
        public String funcLong = "SIREN";
        public String actionShort = "FLASHLIGHT";
        public String actionDouble = "DEFAULT";
        public String actionLong = "SIREN";
        public int detectedAction = 0;
        public int lastCode = 0;
        public String lastDev = "none";
        public long fired = 0;

        public static KeyState parse(String raw) {
            if (raw == null || !raw.startsWith("OK ")) {
                return null;
            }
            Map<String, String> f = new HashMap<>();
            for (String tok : raw.substring(3).trim().split("\\s+")) {
                int eq = tok.indexOf('=');
                if (eq <= 0 || eq == tok.length() - 1) {
                    continue;
                }
                f.put(tok.substring(0, eq), tok.substring(eq + 1));
            }
            if (!f.containsKey("key_ver")) {
                return null;
            }
            KeyState s = new KeyState();
            try {
                s.enabled = parseIntOr(f.get("enabled"), 1) == 1;
                s.longMs = parseIntOr(f.get("long_ms"), 1600);
                s.actionCode = parseIntOr(f.get("action_code"), 0);
                s.topShort = strOr(f.get("top_short"), "DEFAULT");
                s.topDouble = strOr(f.get("top_double"), "DEFAULT");
                s.topLong = strOr(f.get("top_long"), "DEFAULT");
                s.funcShort = strOr(f.get("func_short"), "BACK");
                s.funcDouble = strOr(f.get("func_double"), "DEFAULT");
                s.funcLong = strOr(f.get("func_long"), "SIREN");
                s.actionShort = strOr(f.get("action_short"), "FLASHLIGHT");
                s.actionDouble = strOr(f.get("action_double"), "DEFAULT");
                s.actionLong = strOr(f.get("action_long"), "SIREN");
                s.detectedAction = parseIntOr(f.get("detected_action"), 0);
                s.lastCode = parseIntOr(f.get("last_code"), 0);
                s.lastDev = strOr(f.get("last_dev"), "none");
                s.fired = parseLongOr(f.get("fired"), 0L);
            } catch (Exception ignored) {
                return null;
            }
            return s;
        }

        private static int parseIntOr(String v, int def) {
            if (v == null) return def;
            return Integer.parseInt(v);
        }

        private static long parseLongOr(String v, long def) {
            if (v == null) return def;
            return Long.parseLong(v);
        }

        private static String strOr(String v, String def) {
            return (v != null && !v.isEmpty()) ? v : def;
        }
    }

    private DaemonClient() {}

    public static String send(String cmd) {
        try (DatagramSocket sock = new DatagramSocket()) {
            sock.setSoTimeout(TIMEOUT_MS);
            sock.connect(InetAddress.getByName(HOST), PORT);
            byte[] tx = (cmd + "\n").getBytes(StandardCharsets.UTF_8);
            sock.send(new DatagramPacket(tx, tx.length));
            byte[] rx = new byte[1024];
            DatagramPacket in = new DatagramPacket(rx, rx.length);
            sock.receive(in);
            if (in.getLength() >= rx.length) {
                return null;
            }
            return new String(in.getData(), in.getOffset(), in.getLength(),
                    StandardCharsets.UTF_8).trim();
        } catch (Exception ignored) {
            return null;
        }
    }

    public static String describeAction(String action, PackageManager pm) {
        if (action == null || action.isEmpty()) {
            return BUILTIN_LABELS[0];
        }
        for (int i = 0; i < BUILTIN_ACTIONS.length; i++) {
            if (BUILTIN_ACTIONS[i].equals(action)) {
                return BUILTIN_LABELS[i];
            }
        }
        String comp = action.startsWith("APP:") ? action.substring(4) : action;
        if (pm != null && comp.contains("/")) {
            try {
                ComponentName cn = ComponentName.unflattenFromString(comp);
                if (cn != null) {
                    ActivityInfo ai = pm.getActivityInfo(cn, 0);
                    CharSequence lbl = ai.loadLabel(pm);
                    if (lbl != null && lbl.length() > 0) {
                        return "应用: " + lbl;
                    }
                }
            } catch (Exception ignored) {
            }
        }
        int slash = comp.indexOf('/');
        String pkg = (slash > 0) ? comp.substring(0, slash) : comp;
        int dot = pkg.lastIndexOf('.');
        String shortPkg = (dot >= 0 && dot + 1 < pkg.length()) ? pkg.substring(dot + 1) : pkg;
        return "应用: " + shortPkg;
    }
}
