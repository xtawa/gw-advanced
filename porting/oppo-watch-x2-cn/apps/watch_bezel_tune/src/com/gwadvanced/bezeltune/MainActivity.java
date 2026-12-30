package com.gwadvanced.bezeltune;

import android.app.Activity;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.CompoundButton;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.SeekBar;
import android.widget.Switch;
import android.widget.TextView;
import android.widget.Toast;

import java.net.DatagramPacket;
import java.net.DatagramSocket;
import java.net.InetAddress;
import java.nio.charset.StandardCharsets;
import java.util.HashMap;
import java.util.Locale;
import java.util.Map;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.RejectedExecutionException;

/**
 * Standalone Wear companion app ("表圈调节") for gw_bezel_daemon (UDP 127.0.0.1:47321).
 *
 * Lets the user tune SM-L705F virtual bezel behavior in real time without root or reboot:
 *   - Global touch-scroll mode (all apps) vs high-sensitivity native rotary crown mode
 *   - Sensitivity 1..100 with quick presets
 *   - Right-side semicircle activation (12-6 o'clock / 1-5 o'clock / full 360°)
 *   - Direction inversion, live angle/filter telemetry, and built-in scroll test list
 */
public class MainActivity extends Activity {

    private static final String DAEMON_HOST = "127.0.0.1";
    private static final int DAEMON_PORT = 47321;
    private static final int UDP_TIMEOUT_MS = 250;
    private static final long POLL_INTERVAL_MS = 300L;

    private static final int COL_BG = 0xFF000000;
    private static final int COL_CARD = 0xFF141B24;
    private static final int COL_CARD_STROKE = 0xFF233042;
    private static final int COL_ACCENT = 0xFF38BDF8;
    private static final int COL_ACCENT_DARK = 0xFF0C4A6E;
    private static final int COL_OK = 0xFF10B981;
    private static final int COL_WARN = 0xFFF59E0B;
    private static final int COL_BTN_OFF = 0xFF1E293B;
    private static final int COL_TEXT = 0xFFF8FAFC;
    private static final int COL_SUBTEXT = 0xFF94A3B8;

    // BEGIN GW_A319_HOST_TESTABLE_UI
    private static final class CommandGate {
        private long generation = 0L;
        private int writesPending = 0;
        private boolean pollPending = false;
        private boolean destroyed = false;

        private static final class Ticket {
            final long generation;
            final boolean mutation;
            Ticket(long generation, boolean mutation) {
                this.generation = generation;
                this.mutation = mutation;
            }
        }

        Ticket begin(boolean mutation) {
            if (destroyed || (!mutation && pollPending)) return null;
            if (mutation) { generation++; writesPending++; }
            else pollPending = true;
            return new Ticket(generation, mutation);
        }

        boolean complete(Ticket t) {
            if (t.mutation) writesPending--;
            else pollPending = false;
            return !destroyed && t.generation == generation &&
                    (t.mutation || writesPending == 0);
        }

        void destroy() { destroyed = true; }
    }

    private static final class DaemonReply {
        final Map<String, String> fields;
        DaemonReply(Map<String, String> fields) { this.fields = fields; }
        int integer(String key) { return Integer.parseInt(fields.get(key)); }
        int integerOrDefault(String key, int fallback) {
            String raw = fields.get(key);
            return raw == null ? fallback : Integer.parseInt(raw);
        }
        long counter(String key) { return Long.parseLong(fields.get(key)); }
        String string(String key) { return fields.get(key); }

        private static boolean range(Map<String, String> f, String key, int min, int max) {
            String raw = f.get(key);
            if (raw == null) return false;
            int n = Integer.parseInt(raw);
            return n >= min && n <= max;
        }

        private static boolean optRange(Map<String, String> f, String key, int min, int max) {
            return f.get(key) == null || range(f, key, min, max);
        }

        static DaemonReply parse(String reply) {
            if (reply == null || !reply.startsWith("OK ")) return null;
            Map<String, String> f = new HashMap<>();
            for (String token : reply.substring(3).trim().split("\\s+")) {
                int eq = token.indexOf('=');
                if (eq <= 0 || eq == token.length() - 1) return null;
                if (f.put(token.substring(0, eq), token.substring(eq + 1)) != null) return null;
            }
            try {
                if (!"2".equals(f.get("ver")) ||
                        !("rotary".equals(f.get("mode")) || "touch".equals(f.get("mode"))) ||
                        !range(f, "enabled", 0, 1) || !range(f, "sens", 1, 100) ||
                        !range(f, "right_only", 0, 1) || !range(f, "arc_min", 0, 59) ||
                        !range(f, "arc_max", 0, 59) || !range(f, "invert", 0, 1) ||
                        !range(f, "accel", 0, 1) || !range(f, "angle", -1, 59) ||
                        !range(f, "grabbed", 0, 1) ||
                        !optRange(f, "haptic", 0, 1) ||
                        !optRange(f, "haptic_strength", 1, 100) ||
                        !optRange(f, "full_ring", 0, 1) ||
                        !optRange(f, "ctrl_horiz", 0, 1) ||
                        !optRange(f, "wf_horiz", 0, 1) ||
                        !optRange(f, "edge_back", 0, 2)) return null;
                String focus = f.get("focus");
                if (focus != null && !("normal".equals(focus)
                        || "ctrl_panel".equals(focus)
                        || "watchface".equals(focus))) return null;
                long total = Long.parseLong(f.get("total"));
                long passed = Long.parseLong(f.get("passed"));
                long filtered = Long.parseLong(f.get("filtered"));
                if (total < 0 || passed < 0 || filtered < 0 ||
                        passed > total || filtered > total - passed) return null;
            } catch (NumberFormatException e) {
                return null;
            }
            return new DaemonReply(f);
        }
    }
    // END GW_A319_HOST_TESTABLE_UI

    private final CommandGate commandGate = new CommandGate();
    private final ExecutorService ioExec = Executors.newSingleThreadExecutor();
    private final Handler uiHandler = new Handler(Looper.getMainLooper());

    private boolean connected = false;
    private boolean enabled = true;
    private String mode = "rotary";
    private int sensitivity = 55;
    private boolean rightOnly = true;
    private int arcMin = 0;
    private int arcMax = 30;
    private boolean invert = false;
    private boolean accel = true;
    private boolean haptic = true;
    private int hapticStrength = 55;
    private boolean fullRingAfterRight = true;
    private boolean ctrlPanelHoriz = true;
    private boolean watchfaceHoriz = true;
    private int edgeBackMode = 1; // 0=off, 1=smart (3rd-party/Compose), 2=force-all
    private String focusMode = "normal";
    private int lastAngle = -1;
    private long totalEvents = 0;
    private long passedEvents = 0;
    private long filteredEvents = 0;
    private int grabbed = 0;

    private boolean updatingUi = false;
    private boolean draggingSeek = false;
    private boolean draggingHapticSeek = false;
    private boolean pollingActive = false;

    private TextView statusBadge;
    private TextView telemetryText;
    private Switch enableSwitch;
    private Button btnModeRotary;
    private Button btnModeTouch;
    private TextView modeHintText;
    private TextView sensValueText;
    private SeekBar sensSeekBar;
    private Switch rightOnlySwitch;
    private Switch fullRingSwitch;
    private TextView arcSummaryText;
    private Button btnArcHalf;
    private Button btnArcTight;
    private Button btnArcFull;
    private Switch ctrlHorizSwitch;
    private Switch wfHorizSwitch;
    private Switch edgeBackSwitch;
    private Button btnEdgeSmart;
    private Button btnEdgeForce;
    private Switch accelSwitch;
    private Switch hapticSwitch;
    private TextView hapticValueText;
    private SeekBar hapticSeekBar;
    private Switch invertSwitch;
    private Button btnReset;

    private final Runnable pollTask = new Runnable() {
        @Override
        public void run() {
            if (!pollingActive) return;
            sendDaemonCommand("GET", false);
            uiHandler.postDelayed(this, POLL_INTERVAL_MS);
        }
    };

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        setContentView(buildUi());
        refreshUi();
    }

    @Override
    protected void onResume() {
        super.onResume();
        pollingActive = true;
        sendDaemonCommand("GET", true);
        uiHandler.removeCallbacks(pollTask);
        uiHandler.postDelayed(pollTask, POLL_INTERVAL_MS);
    }

    @Override
    protected void onPause() {
        pollingActive = false;
        uiHandler.removeCallbacks(pollTask);
        super.onPause();
    }

    @Override
    protected void onDestroy() {
        pollingActive = false;
        uiHandler.removeCallbacks(pollTask);
        commandGate.destroy();
        ioExec.shutdownNow();
        super.onDestroy();
    }

    private int dp(int v) {
        return Math.round(TypedValue.applyDimension(
                TypedValue.COMPLEX_UNIT_DIP, v, getResources().getDisplayMetrics()));
    }

    private GradientDrawable roundBg(int fillColor, int strokeColor, int radiusDp) {
        GradientDrawable gd = new GradientDrawable();
        gd.setColor(fillColor);
        gd.setCornerRadius(dp(radiusDp));
        if (strokeColor != 0) {
            gd.setStroke(dp(1), strokeColor);
        }
        return gd;
    }

    private LinearLayout makeCard() {
        LinearLayout card = new LinearLayout(this);
        card.setOrientation(LinearLayout.VERTICAL);
        card.setBackground(roundBg(COL_CARD, COL_CARD_STROKE, 14));
        card.setPadding(dp(12), dp(10), dp(12), dp(10));
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.bottomMargin = dp(8);
        card.setLayoutParams(lp);
        return card;
    }

    private TextView makeLabel(String text, float sp, int color, boolean bold) {
        TextView tv = new TextView(this);
        tv.setText(text);
        tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, sp);
        tv.setTextColor(color);
        if (bold) {
            tv.setTypeface(Typeface.DEFAULT_BOLD);
        }
        return tv;
    }

    private Button makeChipButton(String text, View.OnClickListener listener) {
        Button b = new Button(this);
        b.setText(text);
        b.setAllCaps(false);
        b.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f);
        b.setTextColor(COL_TEXT);
        b.setPadding(dp(6), dp(6), dp(6), dp(6));
        b.setMinHeight(dp(34));
        b.setMinimumHeight(dp(34));
        b.setMinWidth(0);
        b.setMinimumWidth(0);
        b.setBackground(roundBg(COL_BTN_OFF, COL_CARD_STROKE, 10));
        b.setOnClickListener(listener);
        return b;
    }

    private Switch makeSwitchRow(LinearLayout parent, String title,
                                 CompoundButton.OnCheckedChangeListener listener) {
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        TextView tv = makeLabel(title, 13f, COL_TEXT, true);
        LinearLayout.LayoutParams tlp = new LinearLayout.LayoutParams(
                0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        row.addView(tv, tlp);

        Switch sw = new Switch(this);
        sw.setOnCheckedChangeListener(listener);
        row.addView(sw);
        parent.addView(row);
        return sw;
    }

    private View buildUi() {
        ScrollView sv = new ScrollView(this);
        sv.setBackgroundColor(COL_BG);
        sv.setFillViewport(true);
        sv.setVerticalScrollBarEnabled(true);
        sv.setFocusable(true);
        sv.setFocusableInTouchMode(true);
        sv.requestFocus();

        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setGravity(Gravity.CENTER_HORIZONTAL);
        // Circular watch safe insets (480x480 @ 340dpi)
        root.setPadding(dp(22), dp(30), dp(22), dp(68));
        sv.addView(root, new ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        // 1. Header + live badge
        TextView title = makeLabel("表圈调节 v3", 16f, COL_TEXT, true);
        title.setGravity(Gravity.CENTER);
        root.addView(title);

        statusBadge = makeLabel("连接服务中...", 11f, COL_TEXT, true);
        statusBadge.setGravity(Gravity.CENTER);
        statusBadge.setPadding(dp(10), dp(3), dp(10), dp(3));
        statusBadge.setBackground(roundBg(COL_WARN, 0, 12));
        LinearLayout.LayoutParams blp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        blp.topMargin = dp(5);
        blp.bottomMargin = dp(8);
        root.addView(statusBadge, blp);

        // 2. Live telemetry card
        LinearLayout teleCard = makeCard();
        telemetryText = makeLabel("滑动右侧表圈查看实时角度", 11.5f, COL_SUBTEXT, false);
        telemetryText.setGravity(Gravity.CENTER);
        teleCard.addView(telemetryText);
        root.addView(teleCard);

        // 3. Master enable card
        LinearLayout enableCard = makeCard();
        enableSwitch = makeSwitchRow(enableCard, "启用增强表圈", (btn, isChecked) -> {
            if (updatingUi) return;
            enabled = isChecked;
            pushCurrentConfig();
        });
        root.addView(enableCard);

        // 4. Mode card
        LinearLayout modeCard = makeCard();
        modeCard.addView(makeLabel("生效模式", 12.5f, COL_TEXT, true));
        LinearLayout modeRow = new LinearLayout(this);
        modeRow.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams mrlp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        mrlp.topMargin = dp(6);
        modeCard.addView(modeRow, mrlp);

        btnModeRotary = makeChipButton("原生表冠(推荐)", v -> {
            mode = "rotary";
            pushCurrentConfig();
        });
        btnModeTouch = makeChipButton("触控兼容", v -> {
            mode = "touch";
            pushCurrentConfig();
        });
        LinearLayout.LayoutParams halfLeft = new LinearLayout.LayoutParams(
                0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        halfLeft.rightMargin = dp(4);
        LinearLayout.LayoutParams halfRight = new LinearLayout.LayoutParams(
                0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        halfRight.leftMargin = dp(4);
        modeRow.addView(btnModeRotary, halfLeft);
        modeRow.addView(btnModeTouch, halfRight);

        modeHintText = makeLabel("", 10.5f, COL_SUBTEXT, false);
        LinearLayout.LayoutParams mhlp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        mhlp.topMargin = dp(5);
        modeCard.addView(modeHintText, mhlp);
        root.addView(modeCard);

        // 5. Sensitivity card
        LinearLayout sensCard = makeCard();
        sensValueText = makeLabel("灵敏度: 55", 13f, COL_TEXT, true);
        sensCard.addView(sensValueText);

        sensSeekBar = new SeekBar(this);
        sensSeekBar.setMax(99); // maps 0..99 -> 1..100
        sensSeekBar.setProgress(54);
        LinearLayout.LayoutParams slp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        slp.topMargin = dp(6);
        slp.bottomMargin = dp(6);
        sensCard.addView(sensSeekBar, slp);

        sensSeekBar.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override
            public void onProgressChanged(SeekBar seekBar, int progress, boolean fromUser) {
                if (!fromUser || updatingUi) return;
                sensitivity = progress + 1;
                updateSensLabel();
            }

            @Override
            public void onStartTrackingTouch(SeekBar seekBar) {
                draggingSeek = true;
            }

            @Override
            public void onStopTrackingTouch(SeekBar seekBar) {
                draggingSeek = false;
                sensitivity = seekBar.getProgress() + 1;
                pushCurrentConfig();
            }
        });

        LinearLayout presetRow = new LinearLayout(this);
        presetRow.setOrientation(LinearLayout.HORIZONTAL);
        int[] presets = {25, 55, 80, 100};
        String[] labels = {"低", "中", "高", "极速"};
        for (int i = 0; i < presets.length; i++) {
            final int val = presets[i];
            Button pb = makeChipButton(labels[i], v -> {
                sensitivity = val;
                pushCurrentConfig();
            });
            LinearLayout.LayoutParams plp = new LinearLayout.LayoutParams(
                    0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
            if (i > 0) plp.leftMargin = dp(4);
            presetRow.addView(pb, plp);
        }
        sensCard.addView(presetRow);
        root.addView(sensCard);

        // 6. Active arc / right-only + Behavior A full-ring continuation card
        LinearLayout arcCard = makeCard();
        rightOnlySwitch = makeSwitchRow(arcCard, "仅右侧半圈激活", (btn, isChecked) -> {
            if (updatingUi) return;
            rightOnly = isChecked;
            if (rightOnly && arcMin == 0 && arcMax == 59) {
                arcMin = 0;
                arcMax = 30;
            }
            pushCurrentConfig();
        });
        fullRingSwitch = makeSwitchRow(arcCard, "激活后全圈 360° 连滑", (btn, isChecked) -> {
            if (updatingUi) return;
            fullRingAfterRight = isChecked;
            pushCurrentConfig();
        });

        arcSummaryText = makeLabel("", 10.5f, COL_SUBTEXT, false);
        LinearLayout.LayoutParams aslp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        aslp.topMargin = dp(4);
        aslp.bottomMargin = dp(6);
        arcCard.addView(arcSummaryText, aslp);

        btnArcHalf = makeChipButton("右半圈 (12–6点)", v -> {
            rightOnly = true;
            arcMin = 0;
            arcMax = 30;
            pushCurrentConfig();
        });
        btnArcTight = makeChipButton("右侧精简 (1–5点)", v -> {
            rightOnly = true;
            arcMin = 5;
            arcMax = 25;
            pushCurrentConfig();
        });
        btnArcFull = makeChipButton("全圈 360° 随时激活", v -> {
            rightOnly = false;
            pushCurrentConfig();
        });

        LinearLayout.LayoutParams btnStack = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        btnStack.bottomMargin = dp(5);
        arcCard.addView(btnArcHalf, btnStack);
        arcCard.addView(btnArcTight, btnStack);
        arcCard.addView(btnArcFull, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        root.addView(arcCard);

        // 6b. Smart horizontal routing (Behavior B & C) + strict Edge Back card
        LinearLayout smartCard = makeCard();
        smartCard.addView(makeLabel("场景切换与返回手势", 12.5f, COL_ACCENT, true));
        ctrlHorizSwitch = makeSwitchRow(smartCard, "控制中心左右翻页", (btn, isChecked) -> {
            if (updatingUi) return;
            ctrlPanelHoriz = isChecked;
            pushCurrentConfig();
        });
        wfHorizSwitch = makeSwitchRow(smartCard, "表盘/卡片左右切换", (btn, isChecked) -> {
            if (updatingUi) return;
            watchfaceHoriz = isChecked;
            pushCurrentConfig();
        });
        edgeBackSwitch = makeSwitchRow(smartCard, "左边缘横滑返回", (btn, isChecked) -> {
            if (updatingUi) return;
            edgeBackMode = isChecked ? (edgeBackMode == 2 ? 2 : 1) : 0;
            pushCurrentConfig();
        });
        LinearLayout edgeRow = new LinearLayout(this);
        edgeRow.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams erlp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        erlp.topMargin = dp(4);
        smartCard.addView(edgeRow, erlp);
        btnEdgeSmart = makeChipButton("智能防冲突(推荐)", v -> {
            edgeBackMode = 1;
            pushCurrentConfig();
        });
        btnEdgeForce = makeChipButton("全应用强制", v -> {
            edgeBackMode = 2;
            pushCurrentConfig();
        });
        LinearLayout.LayoutParams elp1 = new LinearLayout.LayoutParams(
                0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        elp1.rightMargin = dp(4);
        LinearLayout.LayoutParams elp2 = new LinearLayout.LayoutParams(
                0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        elp2.leftMargin = dp(4);
        edgeRow.addView(btnEdgeSmart, elp1);
        edgeRow.addView(btnEdgeForce, elp2);
        TextView smartHint = makeLabel(
                "需开启「返回」无障碍服务以感知控制中心与表盘；左滑需水平主导(dx>1.8×dy)防纵滑误触",
                10f, COL_SUBTEXT, false);
        LinearLayout.LayoutParams shlp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        shlp.topMargin = dp(5);
        smartCard.addView(smartHint, shlp);
        root.addView(smartCard);

        // 7. Accel + Samsung CS40L26 Haptic + Invert + reset card
        LinearLayout optCard = makeCard();
        accelSwitch = makeSwitchRow(optCard, "快滑惯性加速 (三星手感)", (btn, isChecked) -> {
            if (updatingUi) return;
            accel = isChecked;
            pushCurrentConfig();
        });
        hapticSwitch = makeSwitchRow(optCard, "表圈震动反馈 (三星模式)", (btn, isChecked) -> {
            if (updatingUi) return;
            haptic = isChecked;
            pushCurrentConfig();
        });
        hapticValueText = makeLabel("震动强度: 55", 11.5f, COL_SUBTEXT, false);
        LinearLayout.LayoutParams hvlp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        hvlp.topMargin = dp(4);
        optCard.addView(hapticValueText, hvlp);

        hapticSeekBar = new SeekBar(this);
        hapticSeekBar.setMax(99); // maps 0..99 -> 1..100
        hapticSeekBar.setProgress(54);
        LinearLayout.LayoutParams hslp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        hslp.topMargin = dp(2);
        hslp.bottomMargin = dp(6);
        optCard.addView(hapticSeekBar, hslp);
        hapticSeekBar.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override
            public void onProgressChanged(SeekBar seekBar, int progress, boolean fromUser) {
                if (!fromUser || updatingUi) return;
                hapticStrength = progress + 1;
                hapticValueText.setText(String.format(Locale.US, "震动强度: %d", hapticStrength));
            }

            @Override
            public void onStartTrackingTouch(SeekBar seekBar) {
                draggingHapticSeek = true;
            }

            @Override
            public void onStopTrackingTouch(SeekBar seekBar) {
                draggingHapticSeek = false;
                hapticStrength = seekBar.getProgress() + 1;
                pushCurrentConfig();
            }
        });
        invertSwitch = makeSwitchRow(optCard, "反转滚动方向", (btn, isChecked) -> {
            if (updatingUi) return;
            invert = isChecked;
            pushCurrentConfig();
        });
        btnReset = makeChipButton("恢复默认设置", v -> sendDaemonCommand("RESET", true));
        LinearLayout.LayoutParams rlp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        rlp.topMargin = dp(8);
        optCard.addView(btnReset, rlp);
        root.addView(optCard);

        // 8. Built-in scroll test list
        LinearLayout testCard = makeCard();
        TextView testTitle = makeLabel("右侧表圈实时滚动测试区", 12f, COL_ACCENT, true);
        testTitle.setGravity(Gravity.CENTER);
        testCard.addView(testTitle);
        for (int i = 1; i <= 10; i++) {
            TextView row = makeLabel(
                    String.format(Locale.US, "测试行 %02d  ·  滑右边缘感受速度", i),
                    11.5f, (i % 2 == 0) ? COL_TEXT : COL_SUBTEXT, false);
            row.setGravity(Gravity.CENTER);
            row.setPadding(dp(4), dp(8), dp(4), dp(8));
            if (i % 2 == 0) {
                row.setBackground(roundBg(0xFF1B2432, 0, 8));
            }
            LinearLayout.LayoutParams ilp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            ilp.topMargin = dp(4);
            testCard.addView(row, ilp);
        }
        root.addView(testCard);

        return sv;
    }

    private void pushCurrentConfig() {
        String cmd = String.format(
                Locale.US,
                "SET enabled=%d mode=%s sens=%d right_only=%d arc_min=%d arc_max=%d invert=%d accel=%d "
                        + "haptic=%d haptic_strength=%d full_ring=%d ctrl_horiz=%d wf_horiz=%d edge_back=%d",
                enabled ? 1 : 0, mode, sensitivity,
                rightOnly ? 1 : 0, arcMin, arcMax, invert ? 1 : 0, accel ? 1 : 0,
                haptic ? 1 : 0, hapticStrength,
                fullRingAfterRight ? 1 : 0, ctrlPanelHoriz ? 1 : 0,
                watchfaceHoriz ? 1 : 0, edgeBackMode);
        refreshUi();
        sendDaemonCommand(cmd, true);
    }

    private void sendDaemonCommand(final String cmd, final boolean updateControls) {
        final CommandGate.Ticket ticket = commandGate.begin(!"GET".equals(cmd));
        if (ticket == null) return; // at most one GET, never queue polling behind itself
        try {
            ioExec.execute(() -> {
                String reply = null;
                try (DatagramSocket sock = new DatagramSocket()) {
                    sock.setSoTimeout(UDP_TIMEOUT_MS);
                    sock.connect(InetAddress.getByName(DAEMON_HOST), DAEMON_PORT);
                    byte[] tx = (cmd + "\n").getBytes(StandardCharsets.UTF_8);
                    sock.send(new DatagramPacket(tx, tx.length));
                    byte[] rx = new byte[1024];
                    DatagramPacket in = new DatagramPacket(rx, rx.length);
                    sock.receive(in);
                    // Reject potentially truncated packets rather than infer settings.
                    if (in.getLength() < rx.length) {
                        reply = new String(in.getData(), in.getOffset(), in.getLength(),
                                StandardCharsets.UTF_8).trim();
                    }
                } catch (Exception ignored) {
                    reply = null;
                }
                final String finalReply = reply;
                uiHandler.post(() -> {
                    if (commandGate.complete(ticket)) applyDaemonReply(finalReply, ticket.mutation);
                });
            });
        } catch (RejectedExecutionException e) {
            if (commandGate.complete(ticket)) applyDaemonReply(null, ticket.mutation);
        }
    }

    private void applyDaemonReply(String rawReply, boolean mutation) {
        DaemonReply reply = DaemonReply.parse(rawReply);
        if (reply == null) {
            connected = false;
            if (mutation) Toast.makeText(this,
                    "ERR persist-failed".equals(rawReply) ? "保存失败，原设置保留" : "设置未确认，请重试",
                    Toast.LENGTH_SHORT).show();
            refreshUi();
            return;
        }
        connected = true;
        enabled = reply.integer("enabled") == 1;
        mode = reply.string("mode");
        if (!draggingSeek) sensitivity = reply.integer("sens");
        rightOnly = reply.integer("right_only") == 1;
        arcMin = reply.integer("arc_min");
        arcMax = reply.integer("arc_max");
        invert = reply.integer("invert") == 1;
        accel = reply.integer("accel") == 1;
        haptic = reply.integerOrDefault("haptic", 1) == 1;
        if (!draggingHapticSeek) hapticStrength = reply.integerOrDefault("haptic_strength", 55);
        fullRingAfterRight = reply.integerOrDefault("full_ring", 1) == 1;
        ctrlPanelHoriz = reply.integerOrDefault("ctrl_horiz", 1) == 1;
        watchfaceHoriz = reply.integerOrDefault("wf_horiz", 1) == 1;
        edgeBackMode = reply.integerOrDefault("edge_back", 1);
        String f = reply.string("focus");
        focusMode = (f != null) ? f : "normal";
        lastAngle = reply.integer("angle");
        totalEvents = reply.counter("total");
        passedEvents = reply.counter("passed");
        filteredEvents = reply.counter("filtered");
        grabbed = reply.integer("grabbed");
        refreshUi();
    }

    private void updateSensLabel() {
        if ("rotary".equals(mode)) {
            int counts = 100 + (sensitivity * 460) / 100;
            int px = Math.round(counts * 0.265625f);
            sensValueText.setText(String.format(
                    Locale.US, "灵敏度: %d (每格约 %dpx · %d 脉冲)", sensitivity, px, counts));
        } else {
            int px = 21 + (sensitivity * 111) / 100;
            sensValueText.setText(String.format(
                    Locale.US, "灵敏度: %d (每格约 %dpx 滑动)", sensitivity, px));
        }
    }

    private void styleToggleButton(Button btn, boolean active) {
        if (active) {
            btn.setBackground(roundBg(COL_ACCENT_DARK, COL_ACCENT, 10));
            btn.setTextColor(COL_TEXT);
        } else {
            btn.setBackground(roundBg(COL_BTN_OFF, COL_CARD_STROKE, 10));
            btn.setTextColor(COL_SUBTEXT);
        }
    }

    private String formatClockHour(int angle) {
        if (angle < 0 || angle > 59) return "--";
        float hour = angle / 5.0f;
        if (hour < 0.05f) hour = 12.0f;
        return String.format(Locale.US, "%.1f点 (%d/60)", hour, angle);
    }

    private String formatFocusLabel(String focus) {
        if ("ctrl_panel".equals(focus)) return "控制中心(横翻)";
        if ("watchface".equals(focus)) return "表盘/卡片(横切)";
        return "普通列表(纵滚)";
    }

    private void refreshUi() {
        updatingUi = true;
        try {
            if (!connected) {
                statusBadge.setText("未连接守护进程 (需 v0.3.7+)");
                statusBadge.setBackground(roundBg(COL_WARN, 0, 12));
            } else if (!enabled) {
                statusBadge.setText("已连接 · 表圈增强关闭");
                statusBadge.setBackground(roundBg(COL_ACCENT_DARK, COL_ACCENT, 12));
            } else if (grabbed == 1) {
                statusBadge.setText("已连接 · 三星调教已接管");
                statusBadge.setBackground(roundBg(COL_OK, 0, 12));
            } else {
                statusBadge.setText("已连接 · 未接管，保留原始输入");
                statusBadge.setBackground(roundBg(COL_ACCENT_DARK, COL_ACCENT, 12));
            }

            if (!connected) {
                telemetryText.setText("实时状态不可用，等待有效回复");
            } else if (lastAngle >= 0) {
                telemetryText.setText(String.format(
                        Locale.US, "位置: %s · %s\n生效 %d · 拦截 %d (总 %d)",
                        formatClockHour(lastAngle), formatFocusLabel(focusMode),
                        passedEvents, filteredEvents, totalEvents));
            } else {
                telemetryText.setText(String.format(
                        Locale.US, "滑动右侧边缘查看位置 · %s\n生效 %d · 拦截 %d",
                        formatFocusLabel(focusMode), passedEvents, filteredEvents));
            }

            // Do not write unverified defaults while disconnected / loading.
            enableSwitch.setEnabled(connected);
            btnModeRotary.setEnabled(connected);
            btnModeTouch.setEnabled(connected);
            sensSeekBar.setEnabled(connected);
            rightOnlySwitch.setEnabled(connected);
            fullRingSwitch.setEnabled(connected && rightOnly);
            btnArcHalf.setEnabled(connected);
            btnArcTight.setEnabled(connected);
            btnArcFull.setEnabled(connected);
            ctrlHorizSwitch.setEnabled(connected);
            wfHorizSwitch.setEnabled(connected);
            edgeBackSwitch.setEnabled(connected);
            btnEdgeSmart.setEnabled(connected);
            btnEdgeForce.setEnabled(connected);
            accelSwitch.setEnabled(connected);
            hapticSwitch.setEnabled(connected);
            hapticSeekBar.setEnabled(connected && haptic);
            invertSwitch.setEnabled(connected);
            btnReset.setEnabled(connected);

            enableSwitch.setChecked(enabled);
            boolean isRotary = "rotary".equals(mode);
            styleToggleButton(btnModeRotary, isRotary);
            styleToggleButton(btnModeTouch, !isRotary);
            modeHintText.setText(isRotary
                    ? "原生滚轮事件输出（需成功接管表圈）"
                    : "中轴触控模拟，适合极少数不支持表冠的第三方应用");

            if (!draggingSeek) {
                sensSeekBar.setProgress(Math.max(0, Math.min(99, sensitivity - 1)));
            }
            updateSensLabel();

            rightOnlySwitch.setChecked(rightOnly);
            fullRingSwitch.setChecked(fullRingAfterRight);
            if (!rightOnly) {
                arcSummaryText.setText("当前范围: 全圈 360° 随时响应");
            } else if (fullRingAfterRight) {
                arcSummaryText.setText(String.format(
                        Locale.US, "起始激活弧: %s ~ %s (激活后可整圈连滑，停顿0.45s复位)",
                        formatClockHour(arcMin), formatClockHour(arcMax)));
            } else {
                arcSummaryText.setText(String.format(
                        Locale.US, "当前有效弧段: %s ~ %s (左侧严格屏蔽)",
                        formatClockHour(arcMin), formatClockHour(arcMax)));
            }
            styleToggleButton(btnArcHalf, rightOnly && arcMin == 0 && arcMax == 30);
            styleToggleButton(btnArcTight, rightOnly && arcMin == 5 && arcMax == 25);
            styleToggleButton(btnArcFull, !rightOnly);

            ctrlHorizSwitch.setChecked(ctrlPanelHoriz);
            wfHorizSwitch.setChecked(watchfaceHoriz);
            edgeBackSwitch.setChecked(edgeBackMode != 0);
            styleToggleButton(btnEdgeSmart, edgeBackMode == 1);
            styleToggleButton(btnEdgeForce, edgeBackMode == 2);

            accelSwitch.setChecked(accel);
            hapticSwitch.setChecked(haptic);
            if (!draggingHapticSeek) {
                hapticSeekBar.setProgress(Math.max(0, Math.min(99, hapticStrength - 1)));
            }
            hapticValueText.setText(haptic
                    ? String.format(Locale.US, "震动强度: %d (CS40L26 速度自适应)", hapticStrength)
                    : "震动强度: 已关闭");
            invertSwitch.setChecked(invert);
        } finally {
            updatingUi = false;
        }
    }

}
