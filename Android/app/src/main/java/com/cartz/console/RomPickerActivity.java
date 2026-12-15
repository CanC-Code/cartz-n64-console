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
 * Picks a .cartz, .z64, .n64, or .v64 ROM, stores it in filesDir/auto_rom.<ext>,
 * and launches BkaService.
 */
public class RomPickerActivity extends Activity {
    private static final String TAG = "CartZ-RomPicker";
    private static final int REQ_PICK_ROM = 0xDB0B;
    public static final String EXTRA_FORCE_PICK = "com.cartz.console.EXTRA_FORCE_PICK";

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

        boolean forcePick = getIntent() != null && getIntent().getBooleanExtra(EXTRA_FORCE_PICK, false);
        if (!forcePick && findInstalledRom(getFilesDir()) != null) {
            startBkaService();
            setResult(RESULT_OK);
            finish();
            return;
        }

        Intent pick = new Intent(Intent.ACTION_GET_CONTENT);
        pick.setType("*/*");
        pick.addCategory(Intent.CATEGORY_OPENABLE);
        try {
            startActivityForResult(
                Intent.createChooser(pick, "Select N64 ROM (.cartz, .z64, .n64, .v64)"),
                REQ_PICK_ROM
            );
        } catch (Exception e) {
            Log.e(TAG, "startActivityForResult failed: " + e.getMessage());
            finish();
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

        if (resultCode != RESULT_OK || data == null || data.getData() == null) {
            setResult(RESULT_CANCELED);
            finish();
            return;
        }

        Uri uri = data.getData();
        String ext = resolveExtension(uri);
        for (String old : new String[]{"auto_rom.cartz", "auto_rom.z64", "auto_rom.n64", "auto_rom.v64"}) {
            new File(getFilesDir(), old).delete();
        }

        File outFile = new File(getFilesDir(), "auto_rom" + ext);
        try (InputStream in = getContentResolver().openInputStream(uri);
             FileOutputStream out = new FileOutputStream(outFile)) {
            if (in == null) { finish(); return; }
            byte[] buf = new byte[65536];
            int n; long total = 0;
            while ((n = in.read(buf)) > 0) { out.write(buf, 0, n); total += n; }
            Log.i(TAG, "copied " + total + " bytes to " + outFile.getName());
            if (total < 1024) {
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
