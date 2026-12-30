package com.gwadvanced.keyremap;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.DialogInterface;
import android.content.Intent;
import android.content.SharedPreferences;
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
import android.widget.Switch;
import android.widget.TextView;
import android.widget.Toast;

import java.util.Locale;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * Standalone Wear companion app ("按键与警报") for SM-L705F physical watch keys &
 * Samsung Galaxy Watch Ultra-style 86dB Emergency Siren.
 *
 * Persists all physical button short/double/long bindings via localhost UDP (127.0.0.1:47321)
 * to gw_bezel_daemon (`/data/system/gw_keys.conf`) with zero idle CPU usage.
 */
public final class MainActivity extends Activity {
    private static final int REQ_PICK_APP = 1001;

    private static final int COL_BG = 0xFF000000;
    private static final int COL_CARD = 0xFF141B24;
    private static final int COL_CARD_STROKE = 0xFF233042;
    private static final int COL_ACCENT = 0xFF38BDF8;
    private static final int COL_ACCENT_DARK = 0xFF0C4A6E;
    private static final int COL_ORANGE = 0xFFF97316;
    private static final int COL_RED = 0xFFDC2626;
    private static final int COL_OK = 0xFF10B981;
    private static final int COL_WARN = 0xFFF59E0B;
    private static final int COL_BTN_OFF = 0xFF1E293B;
    private static final int COL_TEXT = 0xFFF8FAFC;
    private static final int COL_SUBTEXT = 0xFF94A3B8;

    private final ExecutorService ioExec = Executors.newSingleThreadExecutor();
    private final Handler uiHandler = new Handler(Looper.getMainLooper());

    private boolean connected = false;
    private boolean updatingUi = false;
    private DaemonClient.KeyState state = new DaemonClient.KeyState();
    private String pendingAppPickKeyField = null;

    private TextView statusBadge;
    private Switch countdownSwitch;
    private Switch masterEnableSwitch;
    private TextView telemetryText;
    private Button btnBindDetected;
    private Button[] longMsButtons = new Button[4];
    private final int[] longMsPresets = {1000, 1600, 2000, 3000};

    private TextView valFuncShort, valFuncDouble, valFuncLong;
    private TextView valActionShort, valActionDouble, valActionLong;
    private TextView valTopShort, valTopDouble, valTopLong;
    private Button btnReset;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        setContentView(buildUi());
        refreshUi();
    }

    @Override
    protected void onResume() {
        super.onResume();
        sendDaemon("KEYGET", false);
    }

    @Override
    protected void onDestroy() {
        ioExec.shutdownNow();
        super.onDestroy();
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode == REQ_PICK_APP && resultCode == RESULT_OK && data != null) {
            String comp = data.getStringExtra(AppPickerActivity.EXTRA_COMPONENT);
            String field = pendingAppPickKeyField;
            pendingAppPickKeyField = null;
            if (field != null && comp != null && !comp.isEmpty()) {
                sendDaemon("KEYSET " + field + "=" + comp, true);
            }
        }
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
        if (bold) tv.setTypeface(Typeface.DEFAULT_BOLD);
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
        TextView tv = makeLabel(title, 12.5f, COL_TEXT, true);
        row.addView(tv, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        Switch sw = new Switch(this);
        sw.setOnCheckedChangeListener(listener);
        row.addView(sw);
        parent.addView(row);
        return sw;
    }

    private TextView addBindingRow(LinearLayout parent, final String gestureLabel,
                                   final String fieldName, final String dialogTitle) {
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setBackground(roundBg(0xFF1B2432, COL_CARD_STROKE, 10));
        row.setPadding(dp(10), dp(8), dp(10), dp(8));

        TextView kLabel = makeLabel(gestureLabel, 12f, COL_SUBTEXT, true);
        row.addView(kLabel, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        TextView vLabel = makeLabel("--", 12f, COL_TEXT, true);
        vLabel.setGravity(Gravity.END);
        LinearLayout.LayoutParams vlp = new LinearLayout.LayoutParams(
                0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        vlp.leftMargin = dp(8);
        row.addView(vLabel, vlp);

        row.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                if (!connected) {
                    Toast.makeText(MainActivity.this, "守护进程未连接", Toast.LENGTH_SHORT).show();
                    return;
                }
                showActionPicker(dialogTitle, fieldName);
            }
        });

        LinearLayout.LayoutParams rlp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        rlp.topMargin = dp(6);
        parent.addView(row, rlp);
        return vLabel;
    }

    private View buildUi() {
        ScrollView sv = new ScrollView(this);
        sv.setBackgroundColor(COL_BG);
        sv.setFillViewport(true);
        sv.setFocusable(true);
        sv.setFocusableInTouchMode(true);
        sv.requestFocus();

        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setGravity(Gravity.CENTER_HORIZONTAL);
        root.setPadding(dp(22), dp(30), dp(22), dp(72));
        sv.addView(root, new ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        // 1. Header & daemon badge
        TextView title = makeLabel("按键与警报", 16f, COL_TEXT, true);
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

        // 2. Samsung Ultra 86dB Emergency Siren Card
        LinearLayout sirenCard = makeCard();
        sirenCard.setBackground(roundBg(0xFF221015, 0xFF7F1D1D, 14));
        sirenCard.addView(makeLabel("三星 Ultra 高分贝紧急警报", 13f, 0xFFFCA5A5, true));
        TextView sirenDesc = makeLabel(
                "默认长按功能键 / 橙色快捷键即可响起 86dB 双频共振警报（停止后自动恢复原音量）",
                10.5f, COL_SUBTEXT, false);
        LinearLayout.LayoutParams sdlp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        sdlp.topMargin = dp(3);
        sdlp.bottomMargin = dp(8);
        sirenCard.addView(sirenDesc, sdlp);

        Button btnSiren = new Button(this);
        btnSiren.setText("拉响 / 测试高分贝警报");
        btnSiren.setAllCaps(false);
        btnSiren.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13.5f);
        btnSiren.setTypeface(Typeface.DEFAULT_BOLD);
        btnSiren.setTextColor(Color.WHITE);
        btnSiren.setBackground(roundBg(COL_RED, 0xFFF87171, 12));
        btnSiren.setMinHeight(dp(42));
        btnSiren.setMinimumHeight(dp(42));
        btnSiren.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                Intent i = new Intent(MainActivity.this, SirenActivity.class);
                i.putExtra(SirenActivity.EXTRA_AUTO_START, true);
                startActivity(i);
            }
        });
        sirenCard.addView(btnSiren, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        SharedPreferences sp = getSharedPreferences(SirenActivity.PREFS_NAME, MODE_PRIVATE);
        countdownSwitch = makeSwitchRow(sirenCard, "响起前 3 秒倒计时预警",
                new CompoundButton.OnCheckedChangeListener() {
                    @Override
                    public void onCheckedChanged(CompoundButton buttonView, boolean isChecked) {
                        getSharedPreferences(SirenActivity.PREFS_NAME, MODE_PRIVATE)
                                .edit().putBoolean(SirenActivity.PREF_COUNTDOWN, isChecked).apply();
                    }
                });
        countdownSwitch.setChecked(sp.getBoolean(SirenActivity.PREF_COUNTDOWN, false));
        LinearLayout.LayoutParams cdRowLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        cdRowLp.topMargin = dp(6);
        sirenCard.getChildAt(sirenCard.getChildCount() - 1).setLayoutParams(cdRowLp);
        root.addView(sirenCard);

        // 3. Master enable + Long-Press threshold + Live Key Telemetry Card
        LinearLayout cfgCard = makeCard();
        masterEnableSwitch = makeSwitchRow(cfgCard, "启用实体按键重映射",
                new CompoundButton.OnCheckedChangeListener() {
                    @Override
                    public void onCheckedChanged(CompoundButton buttonView, boolean isChecked) {
                        if (updatingUi) return;
                        sendDaemon("KEYSET enabled=" + (isChecked ? 1 : 0), true);
                    }
                });

        TextView longTitle = makeLabel("长按触发时长", 12f, COL_SUBTEXT, true);
        LinearLayout.LayoutParams ltlp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        ltlp.topMargin = dp(8);
        ltlp.bottomMargin = dp(4);
        cfgCard.addView(longTitle, ltlp);

        LinearLayout longRow = new LinearLayout(this);
        longRow.setOrientation(LinearLayout.HORIZONTAL);
        String[] longLabels = {"1.0s", "1.6s", "2.0s", "3.0s"};
        for (int i = 0; i < longMsPresets.length; i++) {
            final int ms = longMsPresets[i];
            Button b = makeChipButton(longLabels[i], new View.OnClickListener() {
                @Override
                public void onClick(View v) {
                    sendDaemon("KEYSET long_ms=" + ms, true);
                }
            });
            LinearLayout.LayoutParams plp = new LinearLayout.LayoutParams(
                    0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
            if (i > 0) plp.leftMargin = dp(4);
            longRow.addView(b, plp);
            longMsButtons[i] = b;
        }
        cfgCard.addView(longRow);

        telemetryText = makeLabel("按键监测: 等待连接...", 10.5f, COL_SUBTEXT, false);
        LinearLayout.LayoutParams tlp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        tlp.topMargin = dp(8);
        cfgCard.addView(telemetryText, tlp);

        LinearLayout teleBtns = new LinearLayout(this);
        teleBtns.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams tblp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        tblp.topMargin = dp(6);
        Button btnRefresh = makeChipButton("刷新状态", new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                sendDaemon("KEYGET", false);
            }
        });
        btnBindDetected = makeChipButton("锁定识别中键", new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                if (state.lastCode > 0 && state.lastCode != 116 && state.lastCode != 580) {
                    sendDaemon("KEYSET action_code=" + state.lastCode, true);
                } else if (state.detectedAction > 0) {
                    sendDaemon("KEYSET action_code=" + state.detectedAction, true);
                } else {
                    Toast.makeText(MainActivity.this, "请先按一次橙色中键再点刷新", Toast.LENGTH_SHORT).show();
                }
            }
        });
        LinearLayout.LayoutParams halfL = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        halfL.rightMargin = dp(4);
        LinearLayout.LayoutParams halfR = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        halfR.leftMargin = dp(4);
        teleBtns.addView(btnRefresh, halfL);
        teleBtns.addView(btnBindDetected, halfR);
        cfgCard.addView(teleBtns, tblp);
        root.addView(cfgCard);

        // 4. Lower Function Button (code 580) Card
        LinearLayout funcCard = makeCard();
        funcCard.addView(makeLabel("下键 / 功能键 (Code 580)", 13f, COL_ACCENT, true));
        valFuncShort = addBindingRow(funcCard, "短按", "func_short", "下键 · 短按动作");
        valFuncDouble = addBindingRow(funcCard, "双击", "func_double", "下键 · 双击动作");
        valFuncLong = addBindingRow(funcCard, "长按", "func_long", "下键 · 长按动作");
        root.addView(funcCard);

        // 5. Middle Orange Action Button Card
        LinearLayout actionCard = makeCard();
        actionCard.addView(makeLabel("中键 / 橙色快捷键 (自动识别)", 13f, COL_ORANGE, true));
        valActionShort = addBindingRow(actionCard, "短按", "action_short", "中键 · 短按动作");
        valActionDouble = addBindingRow(actionCard, "双击", "action_double", "中键 · 双击动作");
        valActionLong = addBindingRow(actionCard, "长按", "action_long", "中键 · 长按动作");
        root.addView(actionCard);

        // 6. Upper Power/Crown Button (code 116) Card
        LinearLayout topCard = makeCard();
        topCard.addView(makeLabel("上键 / 表冠电源键 (Code 116)", 13f, COL_TEXT, true));
        topCard.addView(makeLabel("默认全部透传系统，仅在自定义时接管", 10f, COL_SUBTEXT, false));
        valTopShort = addBindingRow(topCard, "短按", "top_short", "上键 · 短按动作");
        valTopDouble = addBindingRow(topCard, "双击", "top_double", "上键 · 双击动作");
        valTopLong = addBindingRow(topCard, "长按", "top_long", "上键 · 长按动作");
        root.addView(topCard);

        // 7. Reset Card
        LinearLayout resetCard = makeCard();
        btnReset = makeChipButton("恢复默认按键配置", new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                sendDaemon("KEYRESET", true);
            }
        });
        resetCard.addView(btnReset, new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        root.addView(resetCard);

        return sv;
    }

    private void showActionPicker(String title, final String fieldName) {
        final String[] items = new String[DaemonClient.BUILTIN_LABELS.length + 1];
        System.arraycopy(DaemonClient.BUILTIN_LABELS, 0, items, 0, DaemonClient.BUILTIN_LABELS.length);
        items[DaemonClient.BUILTIN_LABELS.length] = "选择任意已安装应用...";

        new AlertDialog.Builder(this)
                .setTitle(title)
                .setItems(items, new DialogInterface.OnClickListener() {
                    @Override
                    public void onClick(DialogInterface dialog, int which) {
                        if (which == DaemonClient.BUILTIN_ACTIONS.length) {
                            pendingAppPickKeyField = fieldName;
                            startActivityForResult(new Intent(MainActivity.this, AppPickerActivity.class),
                                    REQ_PICK_APP);
                        } else {
                            sendDaemon("KEYSET " + fieldName + "=" + DaemonClient.BUILTIN_ACTIONS[which], true);
                        }
                    }
                })
                .setNegativeButton("取消", null)
                .show();
    }

    private void sendDaemon(final String cmd, final boolean notifyOnError) {
        ioExec.execute(new Runnable() {
            @Override
            public void run() {
                final String raw = DaemonClient.send(cmd);
                final DaemonClient.KeyState parsed = DaemonClient.KeyState.parse(raw);
                uiHandler.post(new Runnable() {
                    @Override
                    public void run() {
                        if (parsed != null) {
                            connected = true;
                            state = parsed;
                        } else {
                            connected = false;
                            if (notifyOnError) {
                                Toast.makeText(MainActivity.this,
                                        "保存失败或守护进程未运行", Toast.LENGTH_SHORT).show();
                            }
                        }
                        refreshUi();
                    }
                });
            }
        });
    }

    private void styleChip(Button btn, boolean active) {
        if (active) {
            btn.setBackground(roundBg(COL_ACCENT_DARK, COL_ACCENT, 10));
            btn.setTextColor(COL_TEXT);
        } else {
            btn.setBackground(roundBg(COL_BTN_OFF, COL_CARD_STROKE, 10));
            btn.setTextColor(COL_SUBTEXT);
        }
    }

    private void refreshUi() {
        updatingUi = true;
        try {
            if (!connected) {
                statusBadge.setText("未连接按键守护进程");
                statusBadge.setBackground(roundBg(COL_WARN, 0, 12));
            } else if (state.enabled) {
                statusBadge.setText("已连接 · 按键重映射运行中");
                statusBadge.setBackground(roundBg(COL_OK, 0, 12));
            } else {
                statusBadge.setText("已连接 · 重映射已暂停");
                statusBadge.setBackground(roundBg(COL_ACCENT_DARK, COL_ACCENT, 12));
            }

            masterEnableSwitch.setEnabled(connected);
            masterEnableSwitch.setChecked(state.enabled);
            btnReset.setEnabled(connected);
            btnBindDetected.setEnabled(connected);

            for (int i = 0; i < longMsButtons.length; i++) {
                longMsButtons[i].setEnabled(connected);
                styleChip(longMsButtons[i], state.longMs == longMsPresets[i]);
            }

            if (!connected) {
                telemetryText.setText("等待连接 gw_bezel_daemon (UDP 47321)...");
            } else {
                String actStr = (state.actionCode > 0)
                        ? ("手动锁定 " + state.actionCode)
                        : (state.detectedAction > 0 ? ("自动识别 " + state.detectedAction) : "自动识别中");
                telemetryText.setText(String.format(
                        Locale.US, "中键: %s · 最近按键: %d (%s) · 已触发 %d 次",
                        actStr, state.lastCode, state.lastDev, state.fired));
            }

            valFuncShort.setText(DaemonClient.describeAction(state.funcShort, getPackageManager()));
            valFuncDouble.setText(DaemonClient.describeAction(state.funcDouble, getPackageManager()));
            valFuncLong.setText(DaemonClient.describeAction(state.funcLong, getPackageManager()));

            valActionShort.setText(DaemonClient.describeAction(state.actionShort, getPackageManager()));
            valActionDouble.setText(DaemonClient.describeAction(state.actionDouble, getPackageManager()));
            valActionLong.setText(DaemonClient.describeAction(state.actionLong, getPackageManager()));

            valTopShort.setText(DaemonClient.describeAction(state.topShort, getPackageManager()));
            valTopDouble.setText(DaemonClient.describeAction(state.topDouble, getPackageManager()));
            valTopLong.setText(DaemonClient.describeAction(state.topLong, getPackageManager()));
        } finally {
            updatingUi = false;
        }
    }
}
