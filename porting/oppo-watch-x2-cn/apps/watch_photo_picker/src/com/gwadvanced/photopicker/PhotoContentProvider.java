package com.gwadvanced.photopicker;

import android.content.ContentProvider;
import android.content.ContentValues;
import android.database.Cursor;
import android.database.MatrixCursor;
import android.net.Uri;
import android.os.Environment;
import android.os.ParcelFileDescriptor;
import android.provider.OpenableColumns;

import java.io.File;
import java.io.FileNotFoundException;
import java.io.IOException;
import java.util.Locale;

/**
 * Read-only ContentProvider exposing local watch images under external storage via
 * content://com.gwadvanced.photopicker.provider/<relative-path> so Android 11 apps
 * receiving ACTION_PICK / ACTION_GET_CONTENT results can open them cleanly without
 * FileUriExposedException.
 */
public final class PhotoContentProvider extends ContentProvider {
    public static final String AUTHORITY = "com.gwadvanced.photopicker.provider";

    public static Uri buildUriForFile(File file) {
        try {
            File root = Environment.getExternalStorageDirectory().getCanonicalFile();
            File target = file.getCanonicalFile();
            String rootPath = root.getPath();
            String targetPath = target.getPath();
            if (!targetPath.startsWith(rootPath + File.separator)) {
                return null;
            }
            String rel = targetPath.substring(rootPath.length() + 1);
            Uri.Builder b = new Uri.Builder().scheme("content").authority(AUTHORITY);
            for (String seg : rel.split("/")) {
                if (!seg.isEmpty()) b.appendPath(seg);
            }
            return b.build();
        } catch (IOException e) {
            return null;
        }
    }

    private File resolveSafeFile(Uri uri) throws FileNotFoundException {
        if (uri == null || !AUTHORITY.equals(uri.getAuthority())) {
            throw new FileNotFoundException("Invalid URI authority");
        }
        String rel = uri.getPath();
        if (rel == null || rel.isEmpty() || "/".equals(rel)) {
            throw new FileNotFoundException("Empty path");
        }
        while (rel.startsWith("/")) rel = rel.substring(1);
        try {
            File root = Environment.getExternalStorageDirectory().getCanonicalFile();
            File target = new File(root, rel).getCanonicalFile();
            String rootPrefix = root.getPath() + File.separator;
            if (!target.getPath().startsWith(rootPrefix) || !target.isFile()) {
                throw new FileNotFoundException("Outside storage root or missing: " + rel);
            }
            return target;
        } catch (IOException e) {
            throw new FileNotFoundException(e.getMessage());
        }
    }

    public static String guessMimeType(String name) {
        String low = name == null ? "" : name.toLowerCase(Locale.US);
        if (low.endsWith(".png")) return "image/png";
        if (low.endsWith(".webp")) return "image/webp";
        if (low.endsWith(".gif")) return "image/gif";
        if (low.endsWith(".bmp")) return "image/bmp";
        return "image/jpeg";
    }

    @Override
    public boolean onCreate() {
        return true;
    }

    @Override
    public String getType(Uri uri) {
        try {
            return guessMimeType(resolveSafeFile(uri).getName());
        } catch (FileNotFoundException e) {
            return "image/*";
        }
    }

    @Override
    public Cursor query(Uri uri, String[] projection, String selection, String[] selectionArgs, String sortOrder) {
        File f;
        try {
            f = resolveSafeFile(uri);
        } catch (FileNotFoundException e) {
            return null;
        }
        String[] cols = (projection != null && projection.length > 0)
                ? projection
                : new String[]{OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE, "mime_type"};
        MatrixCursor cursor = new MatrixCursor(cols, 1);
        Object[] row = new Object[cols.length];
        for (int i = 0; i < cols.length; i++) {
            String c = cols[i];
            if (OpenableColumns.DISPLAY_NAME.equals(c)) {
                row[i] = f.getName();
            } else if (OpenableColumns.SIZE.equals(c)) {
                row[i] = f.length();
            } else if ("mime_type".equals(c)) {
                row[i] = guessMimeType(f.getName());
            } else if ("_data".equals(c)) {
                row[i] = f.getAbsolutePath();
            } else {
                row[i] = null;
            }
        }
        cursor.addRow(row);
        return cursor;
    }

    @Override
    public ParcelFileDescriptor openFile(Uri uri, String mode) throws FileNotFoundException {
        File f = resolveSafeFile(uri);
        return ParcelFileDescriptor.open(f, ParcelFileDescriptor.MODE_READ_ONLY);
    }

    @Override
    public Uri insert(Uri uri, ContentValues values) {
        throw new UnsupportedOperationException("Read-only provider");
    }

    @Override
    public int delete(Uri uri, String selection, String[] selectionArgs) {
        throw new UnsupportedOperationException("Read-only provider");
    }

    @Override
    public int update(Uri uri, ContentValues values, String selection, String[] selectionArgs) {
        throw new UnsupportedOperationException("Read-only provider");
    }
}
