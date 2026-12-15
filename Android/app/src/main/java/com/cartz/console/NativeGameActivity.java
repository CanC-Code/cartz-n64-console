package com.cartz.console;

import android.app.Activity;
import android.content.Intent;
import android.graphics.Color;
import android.graphics.drawable.GradientDrawable;
import android.opengl.GLSurfaceView;
import android.os.Build;
import android.os.Bundle;
import android.util.Log;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.io.File;
import java.io.FileInputStream;
import java.util.Locale;

public class NativeGameActivity extends Activity {
    private static final String TAG = "CartZ-ConsoleUI";
    private static final int REQ_SELECT_ROM = 0x4E64;

    private GLRenderer mRenderer;
    private TextView mCartBadge;
    private Button mInsertPlayBtn;
    private Button mCamToggleBtn;
    private boolean mHasSelectedRom = false;

    static {
        System.loadLibrary("cartzconsole");
    }

    private GradientDrawable makePillBg(int fillColor, int strokeColor) {
        GradientDrawable gd = new GradientDrawable();
        gd.setColor(fillColor);
        gd.setCornerRadius(28f);
        gd.setStroke(2, strokeColor);
        return gd;
    }

    private String readRomTitleFromFile(File f) {
        if (f == null || !f.exists() || f.length() < 0x40) return null;
        try (FileInputStream fis = new FileInputStream(f)) {
            byte[] hdr = new byte[0x40];
            if (fis.read(hdr) < 0x40) return null;
            byte[] b0 = new byte[4];
            System.arraycopy(hdr, 0, b0, 0, 4);
            // Byte-swap if .v64 (0x37804012)
            if ((b0[0] & 0xFF) == 0x37 && (b0[1] & 0xFF) == 0x80) {
                for (int i = 0; i < hdr.length - 1; i += 2) {
                    byte tmp = hdr[i];
                    hdr[i] = hdr[i + 1];
                    hdr[i + 1] = tmp;
                }
            } else if ((b0[0] & 0xFF) == 0x40 && (b0[1] & 0xFF) == 0x12) {
                // Word-swap if little-endian .n64
                for (int i = 0; i < hdr.length - 3; i += 4) {
                    for (int j = 0; j < 2; j++) {
                        byte tmp = hdr[i + j];
                        hdr[i + j] = hdr[i + 3 - j];
                        hdr[i + 3 - j] = tmp;
                    }
                }
            }
            String title = new String(hdr, 0x20, 20, "US-ASCII").trim();
            if (!title.isEmpty()) return title;
        } catch (Exception ignored) {}
        return f.getName();
    }

    private void refreshInstalledRomState() {
        File rom = RomPickerActivity.findInstalledRom(getFilesDir());
        if (rom != null) {
            mHasSelectedRom = true;
            String title = readRomTitleFromFile(rom);
            int accent = title != null && title.toUpperCase(Locale.US).contains("DIDDY")
                ? 0xE63946 : 0x2A9D8F;
            if (mCartBadge != null) {
                mCartBadge.setText("CART: " + title);
            }
            if (mRenderer != null) {
                mRenderer.setCartridgeMetadata(title, accent);
            }
            if (mInsertPlayBtn != null) {
                mInsertPlayBtn.setText("Insert Cart & Focus TV");
            }
        }
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        requestWindowFeature(Window.FEATURE_NO_TITLE);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_FULLSCREEN);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_LAYOUT_NO_LIMITS);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);

        FrameLayout rootLayout = new FrameLayout(this);
        rootLayout.setBackgroundColor(Color.BLACK);

        GLSurfaceView glView = new GLSurfaceView(this);
        glView.setEGLContextClientVersion(2);
        String filesDir = getFilesDir().getAbsolutePath();
        mRenderer = new GLRenderer(this, filesDir, getAssets());
        glView.setRenderer(mRenderer);
        glView.setRenderMode(GLSurfaceView.RENDERMODE_CONTINUOUSLY);
        rootLayout.addView(glView, new FrameLayout.LayoutParams(
            FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT
        ));

        // Top HUD bar: Select ROM, Insert Cart & Focus TV, Console/TV camera toggle
        LinearLayout topBar = new LinearLayout(this);
        topBar.setOrientation(LinearLayout.HORIZONTAL);
        topBar.setGravity(Gravity.CENTER_VERTICAL);
        topBar.setPadding(24, 24, 24, 16);

        mCartBadge = new TextView(this);
        mCartBadge.setText("CART: NONE SELECTED");
        mCartBadge.setTextColor(Color.WHITE);
        mCartBadge.setTextSize(13f);
        mCartBadge.setPadding(24, 12, 24, 12);
        mCartBadge.setBackground(makePillBg(0xCC161B22, 0x66FFFFFF));
        topBar.addView(mCartBadge);

        Button selectRomBtn = new Button(this);
        selectRomBtn.setText("Select ROM");
        selectRomBtn.setTextColor(Color.WHITE);
        selectRomBtn.setTextSize(13f);
        selectRomBtn.setAllCaps(false);
        selectRomBtn.setPadding(28, 12, 28, 12);
        selectRomBtn.setBackground(makePillBg(0xCC1F6FEB, 0x8879C0FF));
        LinearLayout.LayoutParams selLp = new LinearLayout.LayoutParams(
            LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT
        );
        selLp.setMargins(14, 0, 0, 0);
        selectRomBtn.setLayoutParams(selLp);
        selectRomBtn.setOnClickListener(v -> {
            Intent i = new Intent(this, RomPickerActivity.class);
            i.putExtra(RomPickerActivity.EXTRA_FORCE_PICK, true);
            startActivityForResult(i, REQ_SELECT_ROM);
        });
        topBar.addView(selectRomBtn);

        mInsertPlayBtn = new Button(this);
        mInsertPlayBtn.setText("Insert Cart & Focus TV");
        mInsertPlayBtn.setTextColor(Color.WHITE);
        mInsertPlayBtn.setTextSize(13f);
        mInsertPlayBtn.setAllCaps(false);
        mInsertPlayBtn.setPadding(28, 12, 28, 12);
        mInsertPlayBtn.setBackground(makePillBg(0xCC2EA043, 0x887EE787));
        LinearLayout.LayoutParams playLp = new LinearLayout.LayoutParams(
            LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT
        );
        playLp.setMargins(14, 0, 0, 0);
        mInsertPlayBtn.setLayoutParams(playLp);
        mInsertPlayBtn.setOnClickListener(v -> {
            File rom = RomPickerActivity.findInstalledRom(getFilesDir());
            if (rom != null) {
                boolean ok = NativeBridge.nativeMountCartz(rom.getAbsolutePath());
                Log.i(TAG, "Mounted ROM on insert: " + rom.getName() + " ok=" + ok);
            }
            if (mRenderer != null) {
                mRenderer.insertCartridgeAndFocusTv();
            }
            if (mCamToggleBtn != null) {
                mCamToggleBtn.setText("3D Console Cam");
            }
        });
        topBar.addView(mInsertPlayBtn);

        mCamToggleBtn = new Button(this);
        mCamToggleBtn.setText("TV Cam");
        mCamToggleBtn.setTextColor(Color.WHITE);
        mCamToggleBtn.setTextSize(13f);
        mCamToggleBtn.setAllCaps(false);
        mCamToggleBtn.setPadding(24, 12, 24, 12);
        mCamToggleBtn.setBackground(makePillBg(0xCC30363D, 0x668B949E));
        LinearLayout.LayoutParams camLp = new LinearLayout.LayoutParams(
            LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT
        );
        camLp.setMargins(14, 0, 0, 0);
        mCamToggleBtn.setLayoutParams(camLp);
        mCamToggleBtn.setOnClickListener(v -> {
            if (mRenderer != null) {
                boolean nextFocus = !mRenderer.isFocusTv();
                mRenderer.setFocusTv(nextFocus);
                mCamToggleBtn.setText(nextFocus ? "3D Console Cam" : "TV Cam");
            }
        });
        topBar.addView(mCamToggleBtn);

        FrameLayout.LayoutParams topParams = new FrameLayout.LayoutParams(
            FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT
        );
        topParams.gravity = Gravity.TOP | Gravity.START;
        rootLayout.addView(topBar, topParams);

        TouchControllerView touchPad = new TouchControllerView(this);
        rootLayout.addView(touchPad, new FrameLayout.LayoutParams(
            FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT
        ));

        setContentView(rootLayout);
        refreshInstalledRomState();

        final View decor = getWindow().getDecorView();
        decor.setSystemUiVisibility(
              View.SYSTEM_UI_FLAG_LAYOUT_STABLE
            | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
            | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
            | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
            | View.SYSTEM_UI_FLAG_FULLSCREEN
            | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY);

        decor.post(() -> {
            if (Build.VERSION.SDK_INT >= 30) {
                WindowInsetsController c = decor.getWindowInsetsController();
                if (c != null) {
                    c.hide(WindowInsets.Type.systemBars());
                    c.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
                }
            }
        });

        try {
            Intent svc = new Intent(this, BkaService.class);
            svc.putExtra("noChrome", true);
            if (Build.VERSION.SDK_INT >= 26) {
                startForegroundService(svc);
            } else {
                startService(svc);
            }
        } catch (Exception e) {
            Log.w(TAG, "startForegroundService failed: " + e.getMessage());
        }
    }

    @Override
    protected void onResume() {
        super.onResume();
        refreshInstalledRomState();
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode == REQ_SELECT_ROM) {
            refreshInstalledRomState();
            if (mHasSelectedRom && mRenderer != null) {
                mRenderer.setFocusTv(false);
            }
        }
    }

    private int hwButtons = 0;
    private float hwStickX = 0.0f;
    private float hwStickY = 0.0f;

    private int mapKeyCodeToN64(int keyCode) {
        switch (keyCode) {
            case KeyEvent.KEYCODE_BUTTON_A:
            case KeyEvent.KEYCODE_ENTER:
            case KeyEvent.KEYCODE_SPACE:
                return TouchControllerView.BUTTON_A;
            case KeyEvent.KEYCODE_BUTTON_B:
            case KeyEvent.KEYCODE_ESCAPE:
                return TouchControllerView.BUTTON_B;
            case KeyEvent.KEYCODE_BUTTON_X:
            case KeyEvent.KEYCODE_BUTTON_L1:
                return TouchControllerView.BUTTON_L;
            case KeyEvent.KEYCODE_BUTTON_Y:
            case KeyEvent.KEYCODE_BUTTON_R1:
                return TouchControllerView.BUTTON_R;
            case KeyEvent.KEYCODE_BUTTON_L2:
                return TouchControllerView.BUTTON_Z;
            case KeyEvent.KEYCODE_BUTTON_START:
                return TouchControllerView.BUTTON_START;
            case KeyEvent.KEYCODE_DPAD_UP:
                return TouchControllerView.BUTTON_DPAD_UP;
            case KeyEvent.KEYCODE_DPAD_DOWN:
                return TouchControllerView.BUTTON_DPAD_DOWN;
            case KeyEvent.KEYCODE_DPAD_LEFT:
                return TouchControllerView.BUTTON_DPAD_LEFT;
            case KeyEvent.KEYCODE_DPAD_RIGHT:
                return TouchControllerView.BUTTON_DPAD_RIGHT;
            default:
                return 0;
        }
    }

    @Override
    public boolean dispatchKeyEvent(KeyEvent event) {
        int btn = mapKeyCodeToN64(event.getKeyCode());
        if (btn != 0) {
            if (event.getAction() == KeyEvent.ACTION_DOWN) {
                hwButtons |= btn;
                NativeBridge.nativeUpdateInput(hwButtons, hwStickX, hwStickY);
                return true;
            } else if (event.getAction() == KeyEvent.ACTION_UP) {
                hwButtons &= ~btn;
                NativeBridge.nativeUpdateInput(hwButtons, hwStickX, hwStickY);
                return true;
            }
        }
        return super.dispatchKeyEvent(event);
    }

    @Override
    public boolean dispatchGenericMotionEvent(MotionEvent event) {
        if ((event.getSource() & android.view.InputDevice.SOURCE_JOYSTICK) == android.view.InputDevice.SOURCE_JOYSTICK
                && event.getAction() == MotionEvent.ACTION_MOVE) {
            float x = event.getAxisValue(MotionEvent.AXIS_X);
            float y = event.getAxisValue(MotionEvent.AXIS_Y);
            hwStickX = Math.abs(x) > 0.15f ? x : 0.0f;
            hwStickY = Math.abs(y) > 0.15f ? y : 0.0f;
            NativeBridge.nativeUpdateInput(hwButtons, hwStickX, hwStickY);
            return true;
        }
        return super.dispatchGenericMotionEvent(event);
    }
}
