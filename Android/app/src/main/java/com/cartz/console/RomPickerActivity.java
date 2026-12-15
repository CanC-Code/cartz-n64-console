package com.cartz.console;

import android.app.Activity;
import android.content.Intent;
import android.database.Cursor;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.provider.OpenableColumns;
import android.util.Log;

import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.util.Locale;

/**
 * Picks a .cartz, .z64, .n64, or .v64 ROM, copies it to filesDir/auto_rom.<ext>,
 * and notifies NativeGameActivity.
 */
public class RomPickerActivity extends Activity {
    private static final String TAG = "CartZ-RomPicker";
    private static final int REQ_PICK_ROM = 0xDB0B;
    public static final String EXTRA_FORCE_PICK = "com.cartz.console.EXTRA_FORCE_PICK";
    public static final String EXTRA_EJECT_ROM = "com.cartz.console.EXTRA_EJECT_ROM";

    static void clearInstalledRoms(File filesDir) {
        for (String old : new String[]{"auto_rom.cartz", "auto_rom.z64", "auto_rom.n64", "auto_rom.v64"}) {
            File f = new File(filesDir, old);
            if (f.exists()) {
                //noinspection ResultIgnored
                f.delete();
            }
        }
    }

    static File findInstalledRom(File filesDir) {
        String[] names = {"auto_rom.cartz", "auto_rom.z64", "auto_rom.n64", "auto_rom.v64"};
        for (String name : names) {
            File f = new File(filesDir, name);
            if (f.exists() && f.length() > 1024) return f;
        }
        return null;
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        Log.i(TAG, "picker onCreate");

        Intent intent = getIntent();
        if (intent != null && intent.getBooleanExtra(EXTRA_EJECT_ROM, false)) {
            clearInstalledRoms(getFilesDir());
            setResult(RESULT_OK);
            finish();
            return;
        }

        boolean forcePick = intent != null && intent.getBooleanExtra(EXTRA_FORCE_PICK, false);
        if (!forcePick && findInstalledRom(getFilesDir()) != null) {
            startBkaService();
            setResult(RESULT_OK);
            finish();
            return;
        }

        Intent pick = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        pick.addCategory(Intent.CATEGORY_OPENABLE);
        pick.setType("*/*");
        pick.putExtra(Intent.EXTRA_ALLOW_MULTIPLE, false);
        try {
            startActivityForResult(pick, REQ_PICK_ROM);
        } catch (Exception e) {
            Log.w(TAG, "ACTION_OPEN_DOCUMENT unavailable, falling back to ACTION_GET_CONTENT: " + e.getMessage());
            Intent fallback = new Intent(Intent.ACTION_GET_CONTENT);
            fallback.addCategory(Intent.CATEGORY_OPENABLE);
            fallback.setType("*/*");
            try {
                startActivityForResult(Intent.createChooser(fallback, "Select N64 ROM"), REQ_PICK_ROM);
            } catch (Exception ex) {
                Log.e(TAG, "startActivityForResult failed: " + ex.getMessage());
                finish();
            }
        }
    }

    private String resolveExtension(Uri uri) {
        String name = null;
        try (Cursor c = getContentResolver().query(uri, null, null, null, null)) {
            if (c != null && c.moveToFirst()) {
                int idx = c.getColumnIndex(OpenableColumns.DISPLAY_NAME);
                if (idx >= 0) name = c.getString(idx);
            }
        } catch (Exception ignored) {}
        if (name == null) name = uri.getLastPathSegment();
        if (name != null) {
            String lower = name.toLowerCase(Locale.US);
            if (lower.endsWith(".cartz")) return ".cartz";
            if (lower.endsWith(".n64")) return ".n64";
            if (lower.endsWith(".v64")) return ".v64";
            if (lower.endsWith(".z64")) return ".z64";
        }
        return ".z64";
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode != REQ_PICK_ROM) return;

        Uri uri = (data != null) ? data.getData() : null;
        if (resultCode != RESULT_OK || uri == null) {
            setResult(RESULT_CANCELED);
            finish();
            return;
        }

        try {
            final int takeFlags = Intent.FLAG_GRANT_READ_URI_PERMISSION;
            getContentResolver().takePersistableUriPermission(uri, takeFlags);
        } catch (Exception ignored) {}

        String ext = resolveExtension(uri);
        clearInstalledRoms(getFilesDir());

        File outFile = new File(getFilesDir(), "auto_rom" + ext);
        try (InputStream in = getContentResolver().openInputStream(uri);
             FileOutputStream out = new FileOutputStream(outFile)) {
            if (in == null) { finish(); return; }
            byte[] buf = new byte[65536];
            int n; long total = 0;
            while ((n = in.read(buf)) > 0) { out.write(buf, 0, n); total += n; }
            out.flush();
            Log.i(TAG, "copied " + total + " bytes to " + outFile.getName());
            if (total < 1024) {
                //noinspection ResultIgnored
                outFile.delete();
                finish();
                return;
            }
            startBkaService();
            setResult(RESULT_OK);
        } catch (Exception e) {
            Log.e(TAG, "copy failed: " + e.getMessage());
        }
        finish();
    }

    private void startBkaService() {
        Intent svc = new Intent(this, BkaService.class);
        if (Build.VERSION.SDK_INT >= 26) {
            try { startForegroundService(svc); }
            catch (Exception e) { Log.w(TAG, "startForegroundService failed: " + e.getMessage()); }
        } else {
            startService(svc);
        }
    }
}
