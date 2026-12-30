package com.gwadvanced.keyremap;

import android.app.Activity;
import android.content.Intent;
import android.content.IntentFilter;
import android.graphics.Color;
import android.graphics.Typeface;
import android.os.BatteryManager;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowManager;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.Locale;

/**
 * Pure-black OLED ultra-low-power minimal watchface (safe alternative to RTOS freeze mode).
 * Displays dim time, date, and battery percentage; long-press or Back returns to system.
 */
public final class MinimalModeActivity extends Activity {
    private final Handler handler = new Handler(Looper.getMainLooper());
    private TextView timeText;
    private TextView dateText;
    private TextView battText;

    private final SimpleDateFormat timeFmt = new SimpleDateFormat("HH:mm", Locale.US);
    private final SimpleDateFormat dateFmt = new SimpleDateFormat("MM月dd日 EEEE", Locale.CHINA);

    private final Runnable tickTask = new Runnable() {
        @Override
        public void run() {
            refreshClock();
            handler.postDelayed(this, 10000L);
        }
    };

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        WindowManager.LayoutParams lp = getWindow().getAttributes();
        lp.screenBrightness = 0.14f;
        getWindow().setAttributes(lp);

        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setGravity(Gravity.CENTER);
        root.setBackgroundColor(Color.BLACK);
        root.setPadding(24, 24, 24, 24);

        TextView tag = new TextView(this);
        tag.setText("极简省电模式");
        tag.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11f);
        tag.setTextColor(0xFF10B981);
        tag.setGravity(Gravity.CENTER);
        root.addView(tag);

        timeText = new TextView(this);
        timeText.setTextSize(TypedValue.COMPLEX_UNIT_SP, 44f);
        timeText.setTypeface(Typeface.DEFAULT_BOLD);
        timeText.setTextColor(0xFFE2E8F0);
        timeText.setGravity(Gravity.CENTER);
        root.addView(timeText);

        dateText = new TextView(this);
        dateText.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13f);
        dateText.setTextColor(0xFF94A3B8);
        dateText.setGravity(Gravity.CENTER);
        root.addView(dateText);

        battText = new TextView(this);
        battText.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13f);
        battText.setTextColor(0xFF34D399);
        battText.setGravity(Gravity.CENTER);
        LinearLayout.LayoutParams blp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        blp.topMargin = 14;
        root.addView(battText, blp);

        TextView hint = new TextView(this);
        hint.setText("长按屏幕或按返回键退出");
        hint.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10f);
        hint.setTextColor(0xFF475569);
        hint.setGravity(Gravity.CENTER);
        LinearLayout.LayoutParams hlp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        hlp.topMargin = 18;
        root.addView(hint, hlp);

        root.setOnLongClickListener(new View.OnLongClickListener() {
            @Override
            public boolean onLongClick(View v) {
                finish();
                return true;
            }
        });

        setContentView(root);
    }

    @Override
    protected void onResume() {
        super.onResume();
        refreshClock();
        handler.removeCallbacks(tickTask);
        handler.postDelayed(tickTask, 10000L);
    }

    @Override
    protected void onPause() {
        handler.removeCallbacks(tickTask);
        super.onPause();
    }

    private void refreshClock() {
        Date now = new Date();
        timeText.setText(timeFmt.format(now));
        dateText.setText(dateFmt.format(now));
        int pct = -1;
        try {
            Intent batt = registerReceiver(null, new IntentFilter(Intent.ACTION_BATTERY_CHANGED));
            if (batt != null) {
                int level = batt.getIntExtra(BatteryManager.EXTRA_LEVEL, -1);
                int scale = batt.getIntExtra(BatteryManager.EXTRA_SCALE, 100);
                if (level >= 0 && scale > 0) {
                    pct = (level * 100) / scale;
                }
            }
        } catch (Throwable ignored) {
        }
        battText.setText(pct >= 0 ? String.format(Locale.US, "电量 %d%%", pct) : "电量 --");
    }
}
