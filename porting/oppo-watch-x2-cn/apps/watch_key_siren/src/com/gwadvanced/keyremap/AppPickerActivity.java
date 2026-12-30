package com.gwadvanced.keyremap;

import android.app.Activity;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.content.pm.ResolveInfo;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.os.Bundle;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import java.util.ArrayList;
import java.util.Collections;
import java.util.Comparator;
import java.util.List;

/**
 * Round-watch picker listing all installed launcher activities so any hardware
 * key gesture can launch ANY installed Wear/Android app directly.
 */
public final class AppPickerActivity extends Activity {
    public static final String EXTRA_COMPONENT = "component";
    public static final String EXTRA_LABEL = "label";

    private static final int COL_BG = 0xFF000000;
    private static final int COL_CARD = 0xFF141B24;
    private static final int COL_STROKE = 0xFF233042;
    private static final int COL_TEXT = 0xFFF8FAFC;
    private static final int COL_SUBTEXT = 0xFF94A3B8;

    private static final class Entry {
        final String label;
        final String component;
        final String pkg;

        Entry(String label, String component, String pkg) {
            this.label = label;
            this.component = component;
            this.pkg = pkg;
        }
    }

    private int dp(int v) {
        return Math.round(TypedValue.applyDimension(
                TypedValue.COMPLEX_UNIT_DIP, v, getResources().getDisplayMetrics()));
    }

    private GradientDrawable roundBg(int fill, int stroke, int rad) {
        GradientDrawable gd = new GradientDrawable();
        gd.setColor(fill);
        gd.setCornerRadius(dp(rad));
        if (stroke != 0) gd.setStroke(dp(1), stroke);
        return gd;
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);

        ScrollView sv = new ScrollView(this);
        sv.setBackgroundColor(COL_BG);
        sv.setFillViewport(true);
        sv.setFocusable(true);
        sv.setFocusableInTouchMode(true);
        sv.requestFocus();

        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setPadding(dp(20), dp(28), dp(20), dp(68));
        sv.addView(root, new ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));

        TextView header = new TextView(this);
        header.setText("选择要启动的应用");
        header.setTextSize(TypedValue.COMPLEX_UNIT_SP, 15f);
        header.setTypeface(Typeface.DEFAULT_BOLD);
        header.setTextColor(COL_TEXT);
        header.setGravity(Gravity.CENTER);
        LinearLayout.LayoutParams hlp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        hlp.bottomMargin = dp(10);
        root.addView(header, hlp);

        PackageManager pm = getPackageManager();
        Intent query = new Intent(Intent.ACTION_MAIN);
        query.addCategory(Intent.CATEGORY_LAUNCHER);
        List<ResolveInfo> resolved = pm.queryIntentActivities(query, 0);
        List<Entry> entries = new ArrayList<>();
        if (resolved != null) {
            for (ResolveInfo ri : resolved) {
                if (ri.activityInfo == null) continue;
                String pkg = ri.activityInfo.packageName;
                String cls = ri.activityInfo.name;
                if (pkg == null || cls == null) continue;
                CharSequence lblCs = ri.loadLabel(pm);
                String lbl = (lblCs != null && lblCs.length() > 0) ? lblCs.toString().trim() : pkg;
                entries.add(new Entry(lbl, pkg + "/" + cls, pkg));
            }
        }
        Collections.sort(entries, new Comparator<Entry>() {
            @Override
            public int compare(Entry a, Entry b) {
                return a.label.compareToIgnoreCase(b.label);
            }
        });

        if (entries.isEmpty()) {
            TextView empty = new TextView(this);
            empty.setText("未发现可启动的应用");
            empty.setTextColor(COL_SUBTEXT);
            empty.setGravity(Gravity.CENTER);
            root.addView(empty);
        } else {
            for (final Entry e : entries) {
                LinearLayout row = new LinearLayout(this);
                row.setOrientation(LinearLayout.VERTICAL);
                row.setBackground(roundBg(COL_CARD, COL_STROKE, 12));
                row.setPadding(dp(12), dp(9), dp(12), dp(9));

                TextView title = new TextView(this);
                title.setText(e.label);
                title.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13f);
                title.setTypeface(Typeface.DEFAULT_BOLD);
                title.setTextColor(COL_TEXT);
                row.addView(title);

                TextView sub = new TextView(this);
                sub.setText(e.pkg);
                sub.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10f);
                sub.setTextColor(COL_SUBTEXT);
                row.addView(sub);

                row.setOnClickListener(new View.OnClickListener() {
                    @Override
                    public void onClick(View v) {
                        Intent res = new Intent();
                        res.putExtra(EXTRA_COMPONENT, e.component);
                        res.putExtra(EXTRA_LABEL, e.label);
                        setResult(RESULT_OK, res);
                        finish();
                    }
                });

                LinearLayout.LayoutParams rlp = new LinearLayout.LayoutParams(
                        ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
                rlp.bottomMargin = dp(6);
                root.addView(row, rlp);
            }
        }

        setContentView(sv);
    }
}
