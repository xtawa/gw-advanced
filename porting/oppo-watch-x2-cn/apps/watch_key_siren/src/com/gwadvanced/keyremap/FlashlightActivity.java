package com.gwadvanced.keyremap;

import android.app.Activity;
import android.graphics.Color;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.WindowManager;
import android.widget.FrameLayout;
import android.widget.TextView;

/**
 * Max-brightness OLED Flashlight + Red Night Light + Morse SOS Strobe.
 * Tap anywhere to cycle White -> Red -> SOS Strobe -> White; long-press or Back to exit.
 */
public final class FlashlightActivity extends Activity {
    private static final int MODE_WHITE = 0;
    private static final int MODE_RED = 1;
    private static final int MODE_SOS = 2;

    // Morse "... --- ..." durations (ms): on, off alternating
    private static final long[] SOS_TIMINGS = {
            160, 140, 160, 140, 160, 360,
            460, 140, 460, 140, 460, 360,
            160, 140, 160, 140, 160, 900
    };

    private final Handler handler = new Handler(Looper.getMainLooper());
    private FrameLayout root;
    private TextView hint;
    private int mode = MODE_WHITE;
    private int sosIdx = 0;

    private final Runnable sosStep = new Runnable() {
        @Override
        public void run() {
            if (mode != MODE_SOS) return;
            boolean on = (sosIdx % 2 == 0);
            root.setBackgroundColor(on ? Color.WHITE : Color.BLACK);
            hint.setTextColor(on ? 0x66000000 : 0x88FFFFFF);
            long delay = SOS_TIMINGS[sosIdx];
            sosIdx = (sosIdx + 1) % SOS_TIMINGS.length;
            handler.postDelayed(this, delay);
        }
    };

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        WindowManager.LayoutParams lp = getWindow().getAttributes();
        lp.screenBrightness = 1.0f;
        getWindow().setAttributes(lp);

        root = new FrameLayout(this);
        hint = new TextView(this);
        hint.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11f);
        hint.setGravity(Gravity.CENTER);
        FrameLayout.LayoutParams hlp = new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.WRAP_CONTENT,
                Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL);
        hlp.bottomMargin = 38;
        root.addView(hint, hlp);

        root.setOnClickListener(new View.OnClickListener() {
            @Override
            public void onClick(View v) {
                mode = (mode + 1) % 3;
                applyMode();
            }
        });
        root.setOnLongClickListener(new View.OnLongClickListener() {
            @Override
            public boolean onLongClick(View v) {
                finish();
                return true;
            }
        });

        setContentView(root);
        applyMode();
    }

    private void applyMode() {
        handler.removeCallbacks(sosStep);
        if (mode == MODE_WHITE) {
            root.setBackgroundColor(Color.WHITE);
            hint.setText("强光白 · 轻触切换 / 长按退出");
            hint.setTextColor(0x66000000);
        } else if (mode == MODE_RED) {
            root.setBackgroundColor(0xFFDC2626);
            hint.setText("红光夜视 · 轻触切换 / 长按退出");
            hint.setTextColor(0xCCFFFFFF);
        } else {
            hint.setText("SOS 爆闪 · 轻触切换 / 长按退出");
            sosIdx = 0;
            handler.post(sosStep);
        }
    }

    @Override
    protected void onDestroy() {
        handler.removeCallbacks(sosStep);
        super.onDestroy();
    }
}
