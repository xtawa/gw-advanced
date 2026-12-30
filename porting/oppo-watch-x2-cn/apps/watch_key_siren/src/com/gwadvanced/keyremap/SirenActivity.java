package com.gwadvanced.keyremap;

import android.app.Activity;
import android.content.Intent;
import android.content.SharedPreferences;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.util.Locale;

/**
 * High-contrast pulsing crimson/white SOS Emergency Siren screen designed for
 * SM-L705F 480x480 round display. Wakes screen even when locked and provides an
 * unmistakable full-width STOP button.
 */
public final class SirenActivity extends Activity implements SirenService.StateListener {
    public static final String EXTRA_AUTO_START = "auto_start";
    public static final String PREFS_NAME = "gw_keyremap_prefs";
    public static final String PREF_COUNTDOWN = "siren_countdown_3s";

    private static final int COL_RED_BRIGHT = 0xFFDC2626;
    private static final int COL_RED_DARK = 0xFF450A0A;
    private static final int COL_AMBER = 0xFFF59E0B;
    private static final int COL_BLACK = 0xFF09090B;

    private final Handler uiHandler = new Handler(Looper.getMainLooper());
    private LinearLayout rootLayout;
    private TextView headerText;
    private TextView statusText;
    private TextView subText;
    private Button stopBtn;
    private boolean flashPhase = false;
    private boolean activeNow = false;
    private boolean countdownNow = false;

    private final Runnable pulseTask = new Runnable() {
        @Override
        public void run() {
            flashPhase = !flashPhase;
            updateFlashColors();
            uiHandler.postDelayed(this, countdownNow ? 350L : 260L);
        }
    };

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        configureWakeWindow();
        setContentView(buildUi());
        handleLaunchIntent(getIntent());
    }

    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        setIntent(intent);
        handleLaunchIntent(intent);
    }

    @Override
    protected void onResume() {
        super.onResume();
        SirenService.setStateListener(this);
        uiHandler.removeCallbacks(pulseTask);
        uiHandler.post(pulseTask);
    }

    @Override
    protected void onPause() {
        uiHandler.removeCallbacks(pulseTask);
        SirenService.setStateListener(null);
        super.onPause();
    }

    @Override
    public boolean onKeyDown(int keyCode, KeyEvent event) {
        if (keyCode == KeyEvent.KEYCODE_BACK) {
            stopSirenAndFinish();
            return true;
        }
        return super.onKeyDown(keyCode, event);
    }

    private void configureWakeWindow() {
        if (Build.VERSION.SDK_INT >= 27) {
            setShowWhenLocked(true);
            setTurnScreenOn(true);
        }
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        WindowManager.LayoutParams lp = getWindow().getAttributes();
        lp.screenBrightness = 1.0f;
        getWindow().setAttributes(lp);
    }

    private void handleLaunchIntent(Intent intent) {
        boolean autoStart = (intent == null) || intent.getBooleanExtra(EXTRA_AUTO_START, true);
        if (autoStart && !SirenService.isActive()) {
            SharedPreferences sp = getSharedPreferences(PREFS_NAME, MODE_PRIVATE);
            int countdownSec = sp.getBoolean(PREF_COUNTDOWN, false) ? 3 : 0;
            Intent svc = new Intent(this, SirenService.class);
            svc.setAction(SirenService.ACTION_START);
            svc.putExtra(SirenService.EXTRA_COUNTDOWN_SEC, countdownSec);
            if (Build.VERSION.SDK_INT >= 26) {
                startForegroundService(svc);
            } else {
                startService(svc);
            }
        }
    }

    private int dp(int v) {
        return Math.round(TypedValue.applyDimension(
                TypedValue.COMPLEX_UNIT_DIP, v, getResources().getDisplayMetrics()));
    }

    private GradientDrawable pill(int fill, int stroke, int radiusDp) {
        GradientDrawable gd = new GradientDrawable();
        gd.setColor(fill);
        gd.setCornerRadius(dp(radiusDp));
        if (stroke != 0) {
            gd.setStroke(dp(2), stroke);
        }
        return gd;
    }

    private View buildUi() {
        rootLayout = new LinearLayout(this);
        rootLayout.setOrientation(LinearLayout.VERTICAL);
        rootLayout.setGravity(Gravity.CENTER);
        rootLayout.setBackgroundColor(COL_RED_DARK);
        rootLayout.setPadding(dp(26), dp(26), dp(26), dp(26));

        headerText = new TextView(this);
        headerText.setText("SOS · 紧急警报");
        headerText.setTextSize(TypedValue.COMPLEX_UNIT_SP, 17f);
        headerText.setTypeface(Typeface.DEFAULT_BOLD);
        headerText.setTextColor(Color.WHITE);
        headerText.setGravity(Gravity.CENTER);
        rootLayout.addView(headerText);

        statusText = new TextView(this);
        statusText.setText("86 dB 鸣响中");
        statusText.setTextSize(TypedValue.COMPLEX_UNIT_SP, 20f);
        statusText.setTypeface(Typeface.DEFAULT_BOLD);
        statusText.setTextColor(Color.WHITE);
        statusText.setGravity(Gravity.CENTER);
        LinearLayout.LayoutParams slp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        slp.topMargin = dp(8);
        rootLayout.addView(statusText, slp);

        subText = new TextView(this);
        subText.setText("最大音量 + 强震求救");
        subText.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f);
        subText.setTextColor(0xFFFEE2E2);
        subText.setGravity(Gravity.CENTER);
        LinearLayout.LayoutParams sublp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        sublp.topMargin = dp(4);
        sublp.bottomMargin = dp(18);
        rootLayout.addView(subText, sublp);

        stopBtn = new Button(this);
        stopBtn.setText("停止警报");
        stopBtn.setAllCaps(false);
        stopBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 17f);
        stopBtn.setTypeface(Typeface.DEFAULT_BOLD);
        stopBtn.setTextColor(COL_RED_BRIGHT);
        stopBtn.setBackground(pill(Color.WHITE, 0xFFFCA5A5, 32));
        stopBtn.setMinHeight(dp(58));
        stopBtn.setMinimumHeight(dp(58));
        stopBtn.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                stopSirenAndFinish();
            }
        });
        LinearLayout.LayoutParams blp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, dp(58));
        rootLayout.addView(stopBtn, blp);

        return rootLayout;
    }

    private void updateFlashColors() {
        if (!activeNow) {
            rootLayout.setBackgroundColor(COL_BLACK);
            return;
        }
        if (countdownNow) {
            rootLayout.setBackgroundColor(flashPhase ? COL_AMBER : COL_RED_DARK);
            headerText.setTextColor(flashPhase ? Color.BLACK : Color.WHITE);
            statusText.setTextColor(flashPhase ? Color.BLACK : Color.WHITE);
            subText.setTextColor(flashPhase ? 0xFF1F2937 : 0xFFFEF3C7);
        } else {
            rootLayout.setBackgroundColor(flashPhase ? COL_RED_BRIGHT : COL_BLACK);
            headerText.setTextColor(Color.WHITE);
            statusText.setTextColor(Color.WHITE);
            subText.setTextColor(flashPhase ? 0xFFFEE2E2 : 0xFFFCA5A5);
        }
    }

    @Override
    public void onSirenStateChanged(boolean active, boolean countingDown, int countdownLeft, int elapsedSec) {
        activeNow = active;
        countdownNow = countingDown;
        if (!active) {
            statusText.setText("警报已停止");
            subText.setText("音量已自动恢复");
            stopBtn.setText("关闭");
            updateFlashColors();
            return;
        }
        if (countingDown) {
            statusText.setText(String.format(Locale.US, "%d 秒后拉响警报", countdownLeft));
            subText.setText("点击下方按钮可立即取消");
            stopBtn.setText("取消警报");
        } else {
            int mins = elapsedSec / 60;
            int secs = elapsedSec % 60;
            statusText.setText(String.format(Locale.US, "鸣响中  %02d:%02d", mins, secs));
            subText.setText("86 dB 双频共振求救 · 停止后恢复音量");
            stopBtn.setText("停止警报");
        }
        updateFlashColors();
    }

    private void stopSirenAndFinish() {
        Intent svc = new Intent(this, SirenService.class);
        svc.setAction(SirenService.ACTION_STOP);
        startService(svc);
        finish();
    }
}
