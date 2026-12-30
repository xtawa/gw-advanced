package com.gwadvanced.photopicker;

import android.Manifest;
import android.app.Activity;
import android.app.WallpaperManager;
import android.content.ClipData;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.media.MediaScannerConnection;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.Handler;
import android.os.Looper;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

import java.io.File;
import java.io.FileOutputStream;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Comparator;
import java.util.Date;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Locale;
import java.util.Set;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * Standalone circular-watch local photo picker & gallery manager.
 *
 * - Serves ACTION_PICK / ACTION_GET_CONTENT / ACTION_OPEN_DOCUMENT (image/*) directly
 *   on the watch without needing a paired phone, returning a content:// URI.
 * - Launches directly from the watch app drawer ("本地选图") to browse local photos in
 *   /sdcard/Pictures, /sdcard/DCIM, /sdcard/Download, /sdcard/WatchFaces, preview them
 *   in a 480x480 circular watchface frame, export center-cropped 480x480 watchface images,
 *   or set them as system wallpaper.
 */
public final class PhotoPickerActivity extends Activity {
    private static final int REQ_STORAGE_PERM = 1001;
    private static final int MAX_IMAGES = 240;
    private static final int WATCHFACE_SIZE = 480;

    private final Handler mUi = new Handler(Looper.getMainLooper());
    private final ExecutorService mBg = Executors.newSingleThreadExecutor();
    private final List<File> mFiles = new ArrayList<>();

    private boolean mPickMode;
    private FrameLayout mRoot;
    private ScrollView mGridScroll;
    private LinearLayout mGridBody;
    private TextView mStatusView;
    private View mPreviewOverlay;
    private File mSelectedFile;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        String action = getIntent() != null ? getIntent().getAction() : null;
        mPickMode = Intent.ACTION_PICK.equals(action)
                || Intent.ACTION_GET_CONTENT.equals(action)
                || Intent.ACTION_OPEN_DOCUMENT.equals(action);

        buildUi();
        if (hasStoragePermission()) {
            scanPhotosAsync();
        } else if (Build.VERSION.SDK_INT >= 23) {
            requestPermissions(new String[]{
                    Manifest.permission.READ_EXTERNAL_STORAGE,
                    Manifest.permission.WRITE_EXTERNAL_STORAGE
            }, REQ_STORAGE_PERM);
        } else {
            scanPhotosAsync();
        }
    }

    @Override
    protected void onDestroy() {
        super.onDestroy();
        mBg.shutdownNow();
    }

    @Override
    public void onBackPressed() {
        if (mPreviewOverlay != null && mPreviewOverlay.getVisibility() == View.VISIBLE) {
            mPreviewOverlay.setVisibility(View.GONE);
            return;
        }
        super.onBackPressed();
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        if (requestCode == REQ_STORAGE_PERM) {
            scanPhotosAsync();
        }
    }

    private boolean hasStoragePermission() {
        if (Build.VERSION.SDK_INT < 23) return true;
        return checkSelfPermission(Manifest.permission.READ_EXTERNAL_STORAGE) == PackageManager.PERMISSION_GRANTED;
    }

    private int dp(int v) {
        return Math.round(TypedValue.applyDimension(
                TypedValue.COMPLEX_UNIT_DIP, v, getResources().getDisplayMetrics()));
    }

    private void buildUi() {
        mRoot = new FrameLayout(this);
        mRoot.setBackgroundColor(Color.BLACK);

        mGridScroll = new ScrollView(this);
        mGridScroll.setVerticalScrollBarEnabled(false);

        mGridBody = new LinearLayout(this);
        mGridBody.setOrientation(LinearLayout.VERTICAL);
        mGridBody.setGravity(Gravity.CENTER_HORIZONTAL);
        mGridBody.setPadding(dp(18), dp(24), dp(18), dp(42));

        TextView title = new TextView(this);
        title.setText(mPickMode ? "选择手表本地图片" : "本地选图 / 相册");
        title.setTextColor(Color.WHITE);
        title.setTextSize(15f);
        title.setTypeface(Typeface.DEFAULT_BOLD);
        title.setGravity(Gravity.CENTER);
        mGridBody.addView(title);

        mStatusView = new TextView(this);
        mStatusView.setText("正在扫描 /sdcard 图片…");
        mStatusView.setTextColor(0xFF94A3B8);
        mStatusView.setTextSize(11f);
        mStatusView.setGravity(Gravity.CENTER);
        LinearLayout.LayoutParams stLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        stLp.topMargin = dp(4);
        stLp.bottomMargin = dp(8);
        mGridBody.addView(mStatusView, stLp);

        TextView refreshBtn = makePillButton("刷新本地图片", 0xFF1E293B, 0xFF38BDF8);
        refreshBtn.setOnClickListener(v -> scanPhotosAsync());
        LinearLayout.LayoutParams btnLp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        btnLp.bottomMargin = dp(10);
        mGridBody.addView(refreshBtn, btnLp);

        mGridScroll.addView(mGridBody, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        mRoot.addView(mGridScroll, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        setContentView(mRoot);
    }

    private TextView makePillButton(String text, int bgColor, int textColor) {
        TextView tv = new TextView(this);
        tv.setText(text);
        tv.setTextColor(textColor);
        tv.setTextSize(12f);
        tv.setTypeface(Typeface.DEFAULT_BOLD);
        tv.setGravity(Gravity.CENTER);
        tv.setPadding(dp(14), dp(8), dp(14), dp(8));
        GradientDrawable bg = new GradientDrawable();
        bg.setColor(bgColor);
        bg.setCornerRadius(dp(18));
        bg.setStroke(dp(1), 0x44FFFFFF);
        tv.setBackground(bg);
        return tv;
    }

    private static boolean isImageFile(File f) {
        if (f == null || !f.isFile() || f.length() < 64) return false;
        String n = f.getName().toLowerCase(Locale.US);
        if (n.startsWith(".")) return false;
        return n.endsWith(".jpg") || n.endsWith(".jpeg") || n.endsWith(".png")
                || n.endsWith(".webp") || n.endsWith(".bmp");
    }

    private void collectDir(File dir, int depth, Set<String> seen, List<File> out) {
        if (dir == null || !dir.isDirectory() || depth > 4 || out.size() >= MAX_IMAGES) return;
        File[] children = dir.listFiles();
        if (children == null) return;
        for (File c : children) {
            if (out.size() >= MAX_IMAGES) break;
            String name = c.getName();
            if (name.startsWith(".")) continue;
            if (c.isDirectory()) {
                if ("Android".equals(name) || "cache".equalsIgnoreCase(name)) continue;
                collectDir(c, depth + 1, seen, out);
            } else if (isImageFile(c)) {
                String path = c.getAbsolutePath();
                if (seen.add(path)) out.add(c);
            }
        }
    }

    private void scanPhotosAsync() {
        mStatusView.setText("正在扫描 /sdcard 图片…");
        mBg.execute(() -> {
            File ext = Environment.getExternalStorageDirectory();
            List<File> found = new ArrayList<>();
            Set<String> seen = new LinkedHashSet<>();
            String[] priorityDirs = {
                    "Pictures/WatchFaces", "Pictures", "DCIM", "Download",
                    "WatchFaces", "Movies", "Documents", ""
            };
            for (String rel : priorityDirs) {
                File d = rel.isEmpty() ? ext : new File(ext, rel);
                collectDir(d, rel.isEmpty() ? 3 : 0, seen, found);
            }
            Collections.sort(found, new Comparator<File>() {
                @Override
                public int compare(File a, File b) {
                    return Long.compare(b.lastModified(), a.lastModified());
                }
            });
            mUi.post(() -> renderGrid(found));
        });
    }

    private void renderGrid(List<File> files) {
        mFiles.clear();
        mFiles.addAll(files);
        while (mGridBody.getChildCount() > 3) {
            mGridBody.removeViewAt(3);
        }
        if (files.isEmpty()) {
            mStatusView.setText("未找到图片\n可将图片放入 /sdcard/Pictures 或 /sdcard/DCIM");
            return;
        }
        mStatusView.setText("共 " + files.size() + " 张图片 · 点击预览/选择");

        int cellSize = dp(86);
        int gap = dp(8);
        LinearLayout row = null;
        for (int i = 0; i < files.size(); i++) {
            final File f = files.get(i);
            if (i % 2 == 0) {
                row = new LinearLayout(this);
                row.setOrientation(LinearLayout.HORIZONTAL);
                row.setGravity(Gravity.CENTER);
                LinearLayout.LayoutParams rlp = new LinearLayout.LayoutParams(
                        ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
                rlp.bottomMargin = gap;
                mGridBody.addView(row, rlp);
            }

            LinearLayout card = new LinearLayout(this);
            card.setOrientation(LinearLayout.VERTICAL);
            card.setGravity(Gravity.CENTER_HORIZONTAL);
            card.setPadding(dp(4), dp(4), dp(4), dp(4));
            GradientDrawable cardBg = new GradientDrawable();
            cardBg.setColor(0xFF111827);
            cardBg.setCornerRadius(dp(12));
            cardBg.setStroke(dp(1), 0x3364748B);
            card.setBackground(cardBg);

            final ImageView thumb = new ImageView(this);
            thumb.setScaleType(ImageView.ScaleType.CENTER_CROP);
            thumb.setBackgroundColor(0xFF1F2937);
            card.addView(thumb, new LinearLayout.LayoutParams(cellSize, cellSize));

            TextView nameTv = new TextView(this);
            String nm = f.getName();
            if (nm.length() > 11) nm = nm.substring(0, 9) + "…";
            nameTv.setText(nm);
            nameTv.setTextColor(0xFFCBD5E1);
            nameTv.setTextSize(9.5f);
            nameTv.setGravity(Gravity.CENTER);
            nameTv.setSingleLine(true);
            LinearLayout.LayoutParams nlp = new LinearLayout.LayoutParams(cellSize, ViewGroup.LayoutParams.WRAP_CONTENT);
            nlp.topMargin = dp(3);
            card.addView(nameTv, nlp);

            card.setOnClickListener(v -> showPreview(f));

            LinearLayout.LayoutParams clp = new LinearLayout.LayoutParams(
                    ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
            clp.leftMargin = gap / 2;
            clp.rightMargin = gap / 2;
            row.addView(card, clp);

            loadThumbnailAsync(f, thumb, cellSize);
        }
    }

    private void loadThumbnailAsync(final File file, final ImageView target, final int reqPx) {
        mBg.execute(() -> {
            Bitmap bm = decodeSampled(file, reqPx, reqPx);
            if (bm != null) {
                mUi.post(() -> target.setImageBitmap(bm));
            }
        });
    }

    private static Bitmap decodeSampled(File file, int reqW, int reqH) {
        try {
            BitmapFactory.Options opts = new BitmapFactory.Options();
            opts.inJustDecodeBounds = true;
            BitmapFactory.decodeFile(file.getAbsolutePath(), opts);
            int w = opts.outWidth;
            int h = opts.outHeight;
            if (w <= 0 || h <= 0) return null;
            int sample = 1;
            while ((w / sample) > reqW * 2 && (h / sample) > reqH * 2) {
                sample *= 2;
            }
            opts.inJustDecodeBounds = false;
            opts.inSampleSize = sample;
            opts.inPreferredConfig = Bitmap.Config.RGB_565;
            return BitmapFactory.decodeFile(file.getAbsolutePath(), opts);
        } catch (Throwable t) {
            return null;
        }
    }

    private static Bitmap makeSquareCenterCrop(Bitmap src, int size) {
        int sw = src.getWidth();
        int sh = src.getHeight();
        int side = Math.min(sw, sh);
        int x0 = (sw - side) / 2;
        int y0 = (sh - side) / 2;
        Bitmap cropped = Bitmap.createBitmap(src, x0, y0, side, side);
        Bitmap scaled = Bitmap.createScaledBitmap(cropped, size, size, true);
        if (cropped != src && cropped != scaled) cropped.recycle();
        return scaled;
    }

    private static Bitmap maskCircle(Bitmap square) {
        int sz = Math.min(square.getWidth(), square.getHeight());
        Bitmap out = Bitmap.createBitmap(sz, sz, Bitmap.Config.ARGB_8888);
        Canvas c = new Canvas(out);
        Path p = new Path();
        p.addCircle(sz * 0.5f, sz * 0.5f, sz * 0.49f, Path.Direction.CW);
        c.clipPath(p);
        c.drawBitmap(square, 0, 0, new Paint(Paint.ANTI_ALIAS_FLAG | Paint.FILTER_BITMAP_FLAG));
        return out;
    }

    private void showPreview(final File file) {
        mSelectedFile = file;
        if (mPreviewOverlay != null) {
            mRoot.removeView(mPreviewOverlay);
        }

        ScrollView overlay = new ScrollView(this);
        overlay.setBackgroundColor(0xF5000000);
        overlay.setVerticalScrollBarEnabled(false);

        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setGravity(Gravity.CENTER_HORIZONTAL);
        box.setPadding(dp(20), dp(18), dp(20), dp(36));

        final ImageView previewImg = new ImageView(this);
        int pvSize = dp(132);
        previewImg.setScaleType(ImageView.ScaleType.FIT_CENTER);
        box.addView(previewImg, new LinearLayout.LayoutParams(pvSize, pvSize));

        TextView info = new TextView(this);
        info.setText(file.getName() + "\n" + (file.length() / 1024) + " KB");
        info.setTextColor(0xFFCBD5E1);
        info.setTextSize(10.5f);
        info.setGravity(Gravity.CENTER);
        LinearLayout.LayoutParams ilp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        ilp.topMargin = dp(6);
        ilp.bottomMargin = dp(10);
        box.addView(info, ilp);

        LinearLayout.LayoutParams blp = new LinearLayout.LayoutParams(
                dp(170), ViewGroup.LayoutParams.WRAP_CONTENT);
        blp.bottomMargin = dp(7);

        if (mPickMode) {
            TextView pickRaw = makePillButton("确认选择原图", 0xFF0284C7, Color.WHITE);
            pickRaw.setOnClickListener(v -> returnPickedFile(file));
            box.addView(pickRaw, blp);

            TextView pickCrop = makePillButton("裁成480圆表图并选", 0xFF0F766E, Color.WHITE);
            pickCrop.setOnClickListener(v -> exportCroppedAsync(file, true, false));
            box.addView(pickCrop, blp);
        } else {
            TextView exportWf = makePillButton("保存为480表盘图", 0xFF0284C7, Color.WHITE);
            exportWf.setOnClickListener(v -> exportCroppedAsync(file, false, false));
            box.addView(exportWf, blp);

            TextView setWall = makePillButton("设为系统壁纸", 0xFF4F46E5, Color.WHITE);
            setWall.setOnClickListener(v -> exportCroppedAsync(file, false, true));
            box.addView(setWall, blp);

            TextView delBtn = makePillButton("删除此图片", 0xFF7F1D1D, 0xFFFECACA);
            delBtn.setOnClickListener(v -> {
                if (file.delete()) {
                    Toast.makeText(this, "已删除 " + file.getName(), Toast.LENGTH_SHORT).show();
                    overlay.setVisibility(View.GONE);
                    scanPhotosAsync();
                } else {
                    Toast.makeText(this, "删除失败（检查存储权限）", Toast.LENGTH_SHORT).show();
                }
            });
            box.addView(delBtn, blp);
        }

        TextView closeBtn = makePillButton("返回列表", 0xFF1E293B, 0xFF94A3B8);
        closeBtn.setOnClickListener(v -> overlay.setVisibility(View.GONE));
        box.addView(closeBtn, blp);

        overlay.addView(box, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        mPreviewOverlay = overlay;
        mRoot.addView(mPreviewOverlay, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        mBg.execute(() -> {
            Bitmap bm = decodeSampled(file, WATCHFACE_SIZE, WATCHFACE_SIZE);
            if (bm != null) {
                Bitmap sq = makeSquareCenterCrop(bm, 320);
                Bitmap circ = maskCircle(sq);
                if (sq != bm) sq.recycle();
                bm.recycle();
                mUi.post(() -> previewImg.setImageBitmap(circ));
            }
        });
    }

    private void exportCroppedAsync(final File srcFile, final boolean returnResult, final boolean setWallpaper) {
        Toast.makeText(this, "处理中…", Toast.LENGTH_SHORT).show();
        mBg.execute(() -> {
            try {
                Bitmap bm = decodeSampled(srcFile, WATCHFACE_SIZE, WATCHFACE_SIZE);
                if (bm == null) throw new IllegalStateException("无法解码图片");
                Bitmap sq = makeSquareCenterCrop(bm, WATCHFACE_SIZE);
                if (sq != bm) bm.recycle();

                if (setWallpaper) {
                    WallpaperManager wm = WallpaperManager.getInstance(this);
                    wm.setBitmap(sq);
                    sq.recycle();
                    mUi.post(() -> Toast.makeText(this, "已设为系统壁纸", Toast.LENGTH_SHORT).show());
                    return;
                }

                File outDir = new File(Environment.getExternalStoragePublicDirectory(
                        Environment.DIRECTORY_PICTURES), "WatchFaces");
                if (!outDir.exists()) outDir.mkdirs();
                String stamp = new SimpleDateFormat("yyyyMMdd_HHmmss", Locale.US).format(new Date());
                File outFile = new File(outDir, "wf_" + stamp + ".jpg");
                try (FileOutputStream fos = new FileOutputStream(outFile)) {
                    sq.compress(Bitmap.CompressFormat.JPEG, 92, fos);
                }
                sq.recycle();
                MediaScannerConnection.scanFile(this, new String[]{outFile.getAbsolutePath()},
                        new String[]{"image/jpeg"}, null);

                mUi.post(() -> {
                    Toast.makeText(this, "已保存: Pictures/WatchFaces/" + outFile.getName(), Toast.LENGTH_SHORT).show();
                    if (returnResult) {
                        returnPickedFile(outFile);
                    } else {
                        if (mPreviewOverlay != null) mPreviewOverlay.setVisibility(View.GONE);
                        scanPhotosAsync();
                    }
                });
            } catch (Throwable t) {
                mUi.post(() -> Toast.makeText(this, "处理失败: " + t.getMessage(), Toast.LENGTH_SHORT).show());
            }
        });
    }

    private void returnPickedFile(File file) {
        Uri uri = PhotoContentProvider.buildUriForFile(file);
        if (uri == null) {
            Toast.makeText(this, "无法生成 content URI", Toast.LENGTH_SHORT).show();
            return;
        }
        Intent result = new Intent();
        result.setDataAndType(uri, PhotoContentProvider.guessMimeType(file.getName()));
        result.setClipData(ClipData.newRawUri(file.getName(), uri));
        result.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
        setResult(RESULT_OK, result);
        finish();
    }
}
