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
    private TextView mDrawerStatus;
    private LinearLayout mDrawerPanel;
    private Button mCamToggleBtn;
    private boolean mDrawerOpen = false;
    private boolean mHasSelectedRom = false;

    static {
        System.loadLibrary("cartzconsole");
    }

    private GradientDrawable makePillBg(int fillColor, int strokeColor, float radius) {
        GradientDrawable gd = new GradientDrawable();
        gd.setColor(fillColor);
        gd.setCornerRadius(radius);
        gd.setStroke(2, strokeColor);
        return gd;
    }

    private String readRomTitleFromFile(File f) {
        if (f == null || !f.exists() || f.length() < 0x40) return null;
        try (FileInputStream fis = new FileInputStream(f)) {
            byte[] hdr = new byte[0x40];
            if (fis.read(hdr) < 0x40) return null;
            if ((hdr[0] & 0xFF) == 0x37 && (hdr[1] & 0xFF) == 0x80) {
                for (int i = 0; i < hdr.length - 1; i += 2) {
                    byte tmp = hdr[i];
                    hdr[i] = hdr[i + 1];
                    hdr[i + 1] = tmp;
                }
            } else if ((hdr[0] & 0xFF) == 0x40 && (hdr[1] & 0xFF) == 0x12) {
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

    private void setDrawerOpen(boolean open) {
        mDrawerOpen = open;
        if (mDrawerPanel != null) {
            mDrawerPanel.setVisibility(open ? View.VISIBLE : View.GONE);
        }
    }

    private String mLastMountedRomPath = null;

    private void mountAndInsertCurrentRom(boolean focusTv) {
        File rom = RomPickerActivity.findInstalledRom(getFilesDir());
        if (rom != null) {
            String path = rom.getAbsolutePath();
            if (!path.equals(mLastMountedRomPath)) {
                boolean ok = NativeBridge.nativeMountCartz(path);
                mLastMountedRomPath = path;
                Log.i(TAG, "Mounted ROM: " + rom.getName() + " ok=" + ok);
            }
        }
        if (mRenderer != null) {
            if (focusTv) {
                mRenderer.insertCartridgeAndFocusTv();
            } else {
                mRenderer.setFocusTv(false);
            }
            if (mCamToggleBtn != null) {
                mCamToggleBtn.setText(mRenderer.isFocusTv() ? "3D Console Cam" : "TV Cam");
            }
        }
    }

    private void refreshInstalledRomState(boolean autoInsertOnNewRom) {
        File rom = RomPickerActivity.findInstalledRom(getFilesDir());
        if (rom != null) {
            mHasSelectedRom = true;
            String title = readRomTitleFromFile(rom);
            int accent = (title != null && title.toUpperCase(Locale.US).contains("DIDDY"))
                ? 0xE63946 : 0x2A9D8F;
            if (mCartBadge != null) {
                mCartBadge.setText("CART: " + title);
            }
            if (mDrawerStatus != null) {
                mDrawerStatus.setText("Loaded: " + title + " (" + rom.getName() + ")");
            }
            if (mRenderer != null) {
                mRenderer.setCartridgeMetadata(title, accent, true);
            }
            if (autoInsertOnNewRom) {
                mountAndInsertCurrentRom(false);
            }
        } else {
            mHasSelectedRom = false;
            if (mCartBadge != null) {
                mCartBadge.setText("CART: NONE SELECTED");
            }
            if (mDrawerStatus != null) {
                mDrawerStatus.setText("No ROM loaded. Open menu to select a ROM.");
            }
            if (mRenderer != null) {
                mRenderer.setCartridgeMetadata(null, 0xD93829, false);
            }
        }
    }

    private Button makeDrawerButton(String label, int bgColor, int borderColor, View.OnClickListener listener) {
        Button b = new Button(this);
        b.setText(label);
        b.setTextColor(Color.WHITE);
        b.setTextSize(13f);
        b.setAllCaps(false);
        b.setGravity(Gravity.START | Gravity.CENTER_VERTICAL);
        b.setPadding(24, 18, 24, 18);
        b.setBackground(makePillBg(bgColor, borderColor, 18f));
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
            LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT
        );
        lp.setMargins(0, 10, 0, 0);
        b.setLayoutParams(lp);
        b.setOnClickListener(listener);
        return b;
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

        // Controller touch overlay behind top-left menu trigger/drawer
        TouchControllerView touchPad = new TouchControllerView(this);
        rootLayout.addView(touchPad, new FrameLayout.LayoutParams(
            FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT
        ));

        // Top-left hamburger icon + compact cartridge status pill
        LinearLayout topLeftRow = new LinearLayout(this);
        topLeftRow.setOrientation(LinearLayout.HORIZONTAL);
        topLeftRow.setGravity(Gravity.CENTER_VERTICAL);
        topLeftRow.setPadding(20, 20, 20, 12);

        Button hamburgerBtn = new Button(this);
        hamburgerBtn.setText("\u2630");
        hamburgerBtn.setTextColor(Color.WHITE);
        hamburgerBtn.setTextSize(18f);
        hamburgerBtn.setPadding(24, 10, 24, 10);
        hamburgerBtn.setBackground(makePillBg(0xDD161B22, 0x8879C0FF, 24f));
        hamburgerBtn.setOnClickListener(v -> setDrawerOpen(!mDrawerOpen));
        topLeftRow.addView(hamburgerBtn);

        mCartBadge = new TextView(this);
        mCartBadge.setText("CART: NONE SELECTED");
        mCartBadge.setTextColor(Color.WHITE);
        mCartBadge.setTextSize(12f);
        mCartBadge.setPadding(22, 12, 22, 12);
        mCartBadge.setBackground(makePillBg(0xCC161B22, 0x66FFFFFF, 24f));
        LinearLayout.LayoutParams badgeLp = new LinearLayout.LayoutParams(
            LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT
        );
        badgeLp.setMargins(12, 0, 0, 0);
        mCartBadge.setLayoutParams(badgeLp);
        topLeftRow.addView(mCartBadge);

        FrameLayout.LayoutParams topLp = new FrameLayout.LayoutParams(
            FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT
        );
        topLp.gravity = Gravity.TOP | Gravity.START;
        rootLayout.addView(topLeftRow, topLp);

        // Slide-down menu drawer anchored under top-left hamburger icon
        mDrawerPanel = new LinearLayout(this);
        mDrawerPanel.setOrientation(LinearLayout.VERTICAL);
        mDrawerPanel.setPadding(22, 20, 22, 22);
        mDrawerPanel.setBackground(makePillBg(0xF011161D, 0x9979C0FF, 24f));
        mDrawerPanel.setVisibility(View.GONE);

        TextView drawerTitle = new TextView(this);
        drawerTitle.setText("CartZ Console Menu");
        drawerTitle.setTextColor(Color.WHITE);
        drawerTitle.setTextSize(15f);
        mDrawerPanel.addView(drawerTitle);

        mDrawerStatus = new TextView(this);
        mDrawerStatus.setText("No ROM loaded. Open menu to select a ROM.");
        mDrawerStatus.setTextColor(0xFFB0C4DE);
        mDrawerStatus.setTextSize(12f);
        mDrawerStatus.setPadding(0, 6, 0, 8);
        mDrawerPanel.addView(mDrawerStatus);

        mDrawerPanel.addView(makeDrawerButton(
            "Select ROM (.z64 / .n64 / .v64 / .cartz)",
            0xCC1F6FEB, 0x8879C0FF,
            v -> {
                setDrawerOpen(false);
                Intent i = new Intent(this, RomPickerActivity.class);
                i.putExtra(RomPickerActivity.EXTRA_FORCE_PICK, true);
                startActivityForResult(i, REQ_SELECT_ROM);
            }
        ));

        mDrawerPanel.addView(makeDrawerButton(
            "Insert Cartridge & Focus TV",
            0xCC2EA043, 0x887EE787,
            v -> {
                setDrawerOpen(false);
                mountAndInsertCurrentRom(true);
            }
        ));

        mCamToggleBtn = makeDrawerButton(
            "TV Cam",
            0xCC30363D, 0x668B949E,
            v -> {
                setDrawerOpen(false);
                if (mRenderer != null) {
                    boolean nextFocus = !mRenderer.isFocusTv();
                    mRenderer.setFocusTv(nextFocus);
                    mCamToggleBtn.setText(nextFocus ? "3D Console Cam" : "TV Cam");
                }
            }
        );
        mDrawerPanel.addView(mCamToggleBtn);

        mDrawerPanel.addView(makeDrawerButton(
            "Eject Virtual Cartridge",
            0xCC6E2C2C, 0x88F85149,
            v -> {
                setDrawerOpen(false);
                RomPickerActivity.clearInstalledRoms(getFilesDir());
                refreshInstalledRomState(false);
            }
        ));

        FrameLayout.LayoutParams drawerLp = new FrameLayout.LayoutParams(
            520, FrameLayout.LayoutParams.WRAP_CONTENT
        );
        drawerLp.gravity = Gravity.TOP | Gravity.START;
        drawerLp.setMargins(20, 88, 0, 0);
        rootLayout.addView(mDrawerPanel, drawerLp);

        setContentView(rootLayout);
        refreshInstalledRomState(false);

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
        refreshInstalledRomState(false);
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode == REQ_SELECT_ROM && resultCode == RESULT_OK) {
            refreshInstalledRomState(true);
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
