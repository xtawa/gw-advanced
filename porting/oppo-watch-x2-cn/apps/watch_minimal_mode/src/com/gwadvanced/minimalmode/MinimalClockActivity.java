package com.gwadvanced.minimalmode;

import android.app.Activity;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.RectF;
import android.graphics.Typeface;
import android.os.BatteryManager;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.os.VibrationEffect;
import android.os.Vibrator;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.view.Window;
import android.view.WindowManager;

import java.text.SimpleDateFormat;
import java.util.Calendar;
import java.util.Locale;

/**
 * Pure-black OLED Ultra-Low-Power Minimal Time Mode ("极简时钟").
 *
 * Replaces the unavailable BES2700 Long-Battery MCU mode on SM-L705F:
 * - Pure #000000 OLED canvas with dim tabular HH:mm, date, and battery %
 * - Zero background animation loop (updates strictly on ACTION_TIME_TICK / ACTION_BATTERY_CHANGED)
 * - Ultra-dim window brightness (0.02f) and normal screen-off timeout (never holds KEEP_SCREEN_ON)
 * - Deterministic +/-6px anti-burn-in pixel shift each minute
 * - Saves & disables Wi-Fi, Bluetooth, auto-sync, lift-to-wake, and animations while active
 * - Exits cleanly ONLY via continuous 3-second hold on screen or hardware button, restoring all settings
 */
public final class MinimalClockActivity extends Activity {
    private static final long HOLD_TO_EXIT_MS = 3000L;
    private static final long HINT_VISIBLE_MS = 2200L;
    private static final long HOLD_FRAME_MS = 33L;

    private final Handler mHandler = new Handler(Looper.getMainLooper());
    private MinimalClockView mClockView;

    private int mBatteryPct = -1;
    private boolean mCharging = false;
    private boolean mReceiversRegistered = false;
    private boolean mExiting = false;

    private boolean mHoldActive = false;
    private boolean mHoldViaKey = false;
    private long mHoldStartMs = 0L;
    private boolean mShowHint = false;

    private final Runnable mHoldTick = new Runnable() {
        @Override
        public void run() {
            if (!mHoldActive || mExiting) {
                return;
            }
            long elapsed = SystemClock.uptimeMillis() - mHoldStartMs;
            float progress = Math.min(1.0f, (float) elapsed / (float) HOLD_TO_EXIT_MS);
            if (mClockView != null) {
                mClockView.setHoldProgress(progress);
            }
            if (elapsed >= HOLD_TO_EXIT_MS) {
                performCleanExit();
            } else {
                mHandler.postDelayed(this, HOLD_FRAME_MS);
            }
        }
    };

    private final Runnable mHideHintTask = new Runnable() {
        @Override
        public void run() {
            mShowHint = false;
            if (mClockView != null) {
                mClockView.setShowHint(false);
            }
        }
    };

    private final BroadcastReceiver mClockBatteryReceiver = new BroadcastReceiver() {
        @Override
        public void onReceive(Context context, Intent intent) {
            if (intent == null) {
                return;
            }
            String action = intent.getAction();
            if (Intent.ACTION_BATTERY_CHANGED.equals(action)) {
                updateBatteryFromIntent(intent);
            }
            if (mClockView != null) {
                mClockView.refreshClock(mBatteryPct, mCharging);
            }
        }
    };

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        requestWindowFeature(Window.FEATURE_NO_TITLE);

        // Apply pure-black fullscreen & ultra-dim brightness WITHOUT FLAG_KEEP_SCREEN_ON
        // so the display turns off normally per screen_off_timeout to maximize battery life.
        Window win = getWindow();
        if (win != null) {
            win.addFlags(WindowManager.LayoutParams.FLAG_FULLSCREEN);
            WindowManager.LayoutParams lp = win.getAttributes();
            lp.screenBrightness = 0.02f;
            win.setAttributes(lp);
        }

        PowerStateController.enterMinimalMode(this);

        mClockView = new MinimalClockView(this);
        setContentView(mClockView);
        applyImmersiveSystemUi();

        Intent stickyBatt = registerReceiver(null, new IntentFilter(Intent.ACTION_BATTERY_CHANGED));
        if (stickyBatt != null) {
            updateBatteryFromIntent(stickyBatt);
        }
        mClockView.refreshClock(mBatteryPct, mCharging);
    }

    @Override
    protected void onStart() {
        super.onStart();
        if (!mReceiversRegistered) {
            IntentFilter filter = new IntentFilter();
            filter.addAction(Intent.ACTION_TIME_TICK);
            filter.addAction(Intent.ACTION_TIME_CHANGED);
            filter.addAction(Intent.ACTION_TIMEZONE_CHANGED);
            filter.addAction(Intent.ACTION_BATTERY_CHANGED);
            registerReceiver(mClockBatteryReceiver, filter);
            mReceiversRegistered = true;
        }
        if (mClockView != null) {
            mClockView.refreshClock(mBatteryPct, mCharging);
        }
    }

    @Override
    protected void onResume() {
        super.onResume();
        applyImmersiveSystemUi();
        if (mClockView != null) {
            mClockView.refreshClock(mBatteryPct, mCharging);
        }
    }

    @Override
    protected void onPause() {
        cancelHold(false);
        super.onPause();
    }

    @Override
    protected void onStop() {
        if (mReceiversRegistered) {
            try {
                unregisterReceiver(mClockBatteryReceiver);
            } catch (IllegalArgumentException ignored) {
            }
            mReceiversRegistered = false;
        }
        super.onStop();
    }

    @Override
    protected void onDestroy() {
        mHandler.removeCallbacksAndMessages(null);
        super.onDestroy();
    }

    @Override
    public void onBackPressed() {
        // Ignore single back press to prevent accidental exit; show subtle 3-second hold hint.
        flashExitHint();
    }

    @Override
    public boolean onKeyDown(int keyCode, KeyEvent event) {
        if (isHoldExitKey(keyCode)) {
            if (event != null && event.getRepeatCount() == 0) {
                startHold(true);
            }
            return true;
        }
        return super.onKeyDown(keyCode, event);
    }

    @Override
    public boolean onKeyUp(int keyCode, KeyEvent event) {
        if (isHoldExitKey(keyCode)) {
            if (mHoldActive && mHoldViaKey) {
                cancelHold(true);
            }
            return true;
        }
        return super.onKeyUp(keyCode, event);
    }

    private static boolean isHoldExitKey(int keyCode) {
        return keyCode == KeyEvent.KEYCODE_BACK
                || keyCode == KeyEvent.KEYCODE_F1
                || keyCode == KeyEvent.KEYCODE_STEM_PRIMARY
                || keyCode == KeyEvent.KEYCODE_STEM_1
                || keyCode == KeyEvent.KEYCODE_STEM_2
                || keyCode == KeyEvent.KEYCODE_MENU
                || keyCode == KeyEvent.KEYCODE_ENTER;
    }

    private void applyImmersiveSystemUi() {
        View decor = getWindow() != null ? getWindow().getDecorView() : null;
        if (decor != null) {
            @SuppressWarnings("deprecation")
            int flags = View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                    | View.SYSTEM_UI_FLAG_FULLSCREEN
                    | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                    | View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                    | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                    | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION;
            decor.setSystemUiVisibility(flags);
        }
    }

    private void updateBatteryFromIntent(Intent intent) {
        int level = intent.getIntExtra(BatteryManager.EXTRA_LEVEL, -1);
        int scale = intent.getIntExtra(BatteryManager.EXTRA_SCALE, 100);
        if (level >= 0 && scale > 0) {
            mBatteryPct = Math.max(0, Math.min(100, (level * 100) / scale));
        }
        int status = intent.getIntExtra(BatteryManager.EXTRA_STATUS, -1);
        mCharging = (status == BatteryManager.BATTERY_STATUS_CHARGING
                || status == BatteryManager.BATTERY_STATUS_FULL);
    }

    private void startHold(boolean viaKey) {
        if (mExiting || mHoldActive) {
            return;
        }
        mHoldActive = true;
        mHoldViaKey = viaKey;
        mHoldStartMs = SystemClock.uptimeMillis();
        mHandler.removeCallbacks(mHideHintTask);
        mShowHint = true;
        if (mClockView != null) {
            mClockView.setShowHint(true);
            mClockView.setHoldProgress(0.01f);
        }
        mHandler.removeCallbacks(mHoldTick);
        mHandler.postDelayed(mHoldTick, HOLD_FRAME_MS);
    }

    private void cancelHold(boolean showBriefHint) {
        if (!mHoldActive) {
            return;
        }
        mHoldActive = false;
        mHoldViaKey = false;
        mHandler.removeCallbacks(mHoldTick);
        if (mClockView != null) {
            mClockView.setHoldProgress(0.0f);
        }
        if (showBriefHint) {
            flashExitHint();
        }
    }

    private void flashExitHint() {
        mShowHint = true;
        if (mClockView != null) {
            mClockView.setShowHint(true);
        }
        mHandler.removeCallbacks(mHideHintTask);
        mHandler.postDelayed(mHideHintTask, HINT_VISIBLE_MS);
    }

    private void performCleanExit() {
        if (mExiting) {
            return;
        }
        mExiting = true;
        mHoldActive = false;
        mHandler.removeCallbacksAndMessages(null);
        vibrateConfirm();
        if (mClockView != null) {
            mClockView.setExiting(true);
        }
        PowerStateController.exitMinimalMode(this);
        finishAndRemoveTask();
    }

    private void vibrateConfirm() {
        try {
            Vibrator vib = (Vibrator) getSystemService(Context.VIBRATOR_SERVICE);
            if (vib != null && vib.hasVibrator()) {
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                    vib.vibrate(VibrationEffect.createOneShot(45L, VibrationEffect.DEFAULT_AMPLITUDE));
                } else {
                    @SuppressWarnings("deprecation")
                    long ms = 45L;
                    vib.vibrate(ms);
                }
            }
        } catch (Throwable ignored) {
        }
    }

    private final class MinimalClockView extends View {
        private final Paint mTimePaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint mDatePaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint mBattPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint mHintPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint mArcBgPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Paint mArcPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final RectF mArcRect = new RectF();

        private String mTimeText = "--:--";
        private String mDateText = "";
        private String mBattText = "--%";
        private boolean mLowBattery = false;
        private boolean mIsCharging = false;
        private float mShiftX = 0.0f;
        private float mShiftY = 0.0f;
        private float mHoldProgress = 0.0f;
        private boolean mHintVisible = false;
        private boolean mIsExiting = false;

        MinimalClockView(Context context) {
            super(context);
            setBackgroundColor(Color.BLACK);
            setKeepScreenOn(false);

            Typeface thinSans = Typeface.create("sans-serif-thin", Typeface.NORMAL);
            Typeface lightSans = Typeface.create("sans-serif-light", Typeface.NORMAL);

            mTimePaint.setColor(0xFFB8C2CC);  // Soft OLED-efficient luminance
            mTimePaint.setTypeface(thinSans);
            mTimePaint.setTextAlign(Paint.Align.CENTER);
            mTimePaint.setFontFeatureSettings("tnum");

            mDatePaint.setColor(0xFF6B7785);
            mDatePaint.setTypeface(lightSans);
            mDatePaint.setTextAlign(Paint.Align.CENTER);

            mBattPaint.setColor(0xFF6B7785);
            mBattPaint.setTypeface(lightSans);
            mBattPaint.setTextAlign(Paint.Align.CENTER);

            mHintPaint.setColor(0xFF526070);
            mHintPaint.setTypeface(lightSans);
            mHintPaint.setTextAlign(Paint.Align.CENTER);

            mArcBgPaint.setStyle(Paint.Style.STROKE);
            mArcBgPaint.setColor(0xFF1E293B);
            mArcBgPaint.setStrokeCap(Paint.Cap.ROUND);

            mArcPaint.setStyle(Paint.Style.STROKE);
            mArcPaint.setColor(0xFF38BDF8);
            mArcPaint.setStrokeCap(Paint.Cap.ROUND);
        }

        void refreshClock(int batteryPct, boolean charging) {
            Calendar cal = Calendar.getInstance();
            Locale loc = Locale.getDefault();
            mTimeText = new SimpleDateFormat("HH:mm", loc).format(cal.getTime());
            if (Locale.CHINESE.getLanguage().equals(loc.getLanguage())) {
                mDateText = new SimpleDateFormat("M月d日 E", loc).format(cal.getTime());
            } else {
                mDateText = new SimpleDateFormat("EEE, MMM d", loc).format(cal.getTime());
            }
            mIsCharging = charging;
            mLowBattery = (batteryPct >= 0 && batteryPct <= 15 && !charging);
            if (batteryPct >= 0) {
                mBattText = (charging ? "\u26A1 " : "") + batteryPct + "%";
            } else {
                mBattText = "--%";
            }

            // Deterministic +/-6px anti-burn-in pixel shift cycling gently every minute.
            int minuteIndex = cal.get(Calendar.HOUR_OF_DAY) * 60 + cal.get(Calendar.MINUTE);
            double angle = (minuteIndex % 12) * (Math.PI / 6.0);
            mShiftX = (float) Math.round(Math.cos(angle) * 6.0);
            mShiftY = (float) Math.round(Math.sin(angle) * 6.0);
            invalidate();
        }

        void setHoldProgress(float progress) {
            mHoldProgress = progress;
            invalidate();
        }

        void setShowHint(boolean show) {
            mHintVisible = show;
            invalidate();
        }

        void setExiting(boolean exiting) {
            mIsExiting = exiting;
            invalidate();
        }

        @Override
        public boolean onTouchEvent(MotionEvent event) {
            if (event == null) {
                return false;
            }
            switch (event.getActionMasked()) {
                case MotionEvent.ACTION_DOWN:
                    startHold(false);
                    return true;
                case MotionEvent.ACTION_UP:
                case MotionEvent.ACTION_CANCEL:
                    cancelHold(true);
                    return true;
                default:
                    return true;
            }
        }

        @Override
        protected void onDraw(Canvas canvas) {
            super.onDraw(canvas);
            canvas.drawColor(Color.BLACK);

            final int w = getWidth();
            final int h = getHeight();
            final int minDim = Math.min(w, h);
            if (minDim <= 0) {
                return;
            }

            final float cx = (w * 0.5f) + mShiftX;
            final float cy = (h * 0.5f) + mShiftY;

            mTimePaint.setTextSize(minDim * 0.25f);
            mDatePaint.setTextSize(minDim * 0.056f);
            mBattPaint.setTextSize(minDim * 0.058f);
            mHintPaint.setTextSize(minDim * 0.044f);

            // Date above center
            canvas.drawText(mDateText, cx, cy - minDim * 0.16f, mDatePaint);

            // Large thin digital HH:mm at optical center
            Paint.FontMetrics fm = mTimePaint.getFontMetrics();
            float timeBaseline = cy - (fm.ascent + fm.descent) * 0.5f;
            canvas.drawText(mTimeText, cx, timeBaseline, mTimePaint);

            // Battery % below time
            if (mLowBattery) {
                mBattPaint.setColor(0xFFD97706);
            } else if (mIsCharging) {
                mBattPaint.setColor(0xFF34D399);
            } else {
                mBattPaint.setColor(0xFF6B7785);
            }
            canvas.drawText(mBattText, cx, cy + minDim * 0.21f, mBattPaint);

            // Subtle exit hint only when user touches or presses a key
            if (mIsExiting) {
                mHintPaint.setColor(0xFF38BDF8);
                canvas.drawText(getContext().getString(R.string.exiting_hint),
                        w * 0.5f, h * 0.86f, mHintPaint);
            } else if (mHintVisible || mHoldProgress > 0.0f) {
                mHintPaint.setColor(0xFF526070);
                canvas.drawText(getContext().getString(R.string.hold_to_exit),
                        w * 0.5f, h * 0.86f, mHintPaint);
            }

            // Thin circular OLED progress arc ONLY while actively holding to exit
            if (mHoldProgress > 0.0f) {
                float stroke = Math.max(4.0f, minDim * 0.016f);
                mArcBgPaint.setStrokeWidth(stroke);
                mArcPaint.setStrokeWidth(stroke);
                float pad = stroke * 1.4f;
                mArcRect.set(pad, pad, w - pad, h - pad);
                canvas.drawArc(mArcRect, -90.0f, 360.0f, false, mArcBgPaint);
                canvas.drawArc(mArcRect, -90.0f, 360.0f * mHoldProgress, false, mArcPaint);
            }
        }
    }
}
