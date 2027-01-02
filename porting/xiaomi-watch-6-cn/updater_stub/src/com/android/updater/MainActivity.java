package com.android.updater;

import android.app.Activity;
import android.graphics.Color;
import android.os.Bundle;
import android.util.TypedValue;
import android.view.Gravity;
import android.widget.LinearLayout;
import android.widget.TextView;

/**
 * Safe read-only replacement for Xiaomi Watch 6 MiWearUpdater on SM-L705F DSU.
 * Prevents accidental Watch 6 OTA installation while keeping Settings -> Device
 * Update crash-free.
 */
public class MainActivity extends Activity {
    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);

        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setGravity(Gravity.CENTER);
        root.setBackgroundColor(Color.BLACK);
        int pad = Math.round(TypedValue.applyDimension(
                TypedValue.COMPLEX_UNIT_DIP, 24f, getResources().getDisplayMetrics()));
        root.setPadding(pad, pad, pad, pad);

        TextView title = new TextView(this);
        title.setText("HyperOS 4.0 DSU");
        title.setTextColor(Color.WHITE);
        title.setTextSize(TypedValue.COMPLEX_UNIT_SP, 18f);
        title.setGravity(Gravity.CENTER);

        TextView body = new TextView(this);
        body.setText("OS4.0.53.5.VQFACNXM\nSM-L705F Port\n\nOTA disabled for device safety.");
        body.setTextColor(Color.LTGRAY);
        body.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13f);
        body.setGravity(Gravity.CENTER);
        body.setPadding(0, pad / 2, 0, 0);

        root.addView(title);
        root.addView(body);
        setContentView(root);
    }
}
