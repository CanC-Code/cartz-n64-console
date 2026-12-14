package com.cartz.console;

import android.app.Activity;
import android.os.Build;
import android.os.Bundle;
import android.view.View;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;

public class NativeGameActivity extends Activity {
    static { System.loadLibrary("cartzconsole"); }

    

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        requestWindowFeature(Window.FEATURE_NO_TITLE);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_FULLSCREEN);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_LAYOUT_NO_LIMITS);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);

        // Content view MUST be set before touching window insets —
        // the decor view doesn't exist until this call.
        GameView gv = new GameView(this);
        // --- r140 START_TEST: Wrap GameView to allow overlay UI ---
        android.widget.FrameLayout rootLayout = new android.widget.FrameLayout(this);
        rootLayout.addView(gv);
        
        android.widget.Button startBtn = new android.widget.Button(this);
        startBtn.setText("START");
        startBtn.setAlpha(0.7f);
        startBtn.setBackgroundColor(0xFFFF0000); // Red for visibility
        
        android.widget.FrameLayout.LayoutParams params = new android.widget.FrameLayout.LayoutParams(
                android.widget.FrameLayout.LayoutParams.WRAP_CONTENT,
                android.widget.FrameLayout.LayoutParams.WRAP_CONTENT
        );
        params.gravity = android.view.Gravity.TOP | android.view.Gravity.END;
        params.setMargins(50, 100, 50, 50);
        
        startBtn.setOnTouchListener(new View.OnTouchListener() {
            @Override
            public boolean onTouch(View v, android.view.MotionEvent event) {
                if (event.getAction() == android.view.MotionEvent.ACTION_DOWN) {
                    NativeBridge.setVirtualInput(0x1000, 0, 0); // N64 START_BUTTON
                    android.util.Log.d("BKA-Native", "VirtualInput: START DOWN");
                } else if (event.getAction() == android.view.MotionEvent.ACTION_UP) {
                    NativeBridge.setVirtualInput(0, 0, 0);
                    android.util.Log.d("BKA-Native", "VirtualInput: START UP");
                }
                return false;
            }
        });
        
        rootLayout.addView(startBtn, params);
        TouchControllerView touchPad = new TouchControllerView(this);
        rootLayout.addView(touchPad, new android.widget.FrameLayout.LayoutParams(
                android.widget.FrameLayout.LayoutParams.MATCH_PARENT,
                android.widget.FrameLayout.LayoutParams.MATCH_PARENT
        ));
        setContentView(rootLayout);
        // --------------------------------------


        final View decor = getWindow().getDecorView();
        decor.setSystemUiVisibility(
              View.SYSTEM_UI_FLAG_LAYOUT_STABLE
            | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
            | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
            | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
            | View.SYSTEM_UI_FLAG_FULLSCREEN
            | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY);

        decor.post(new Runnable() {
            @Override public void run() {
                if (Build.VERSION.SDK_INT >= 30) {
                    WindowInsetsController c = decor.getWindowInsetsController();
                    if (c != null) {
                        c.hide(WindowInsets.Type.systemBars());
                        c.setSystemBarsBehavior(
                            WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
                    }
                }
            }
        });

        // Start BkaService which handles: extraction (first launch), engine
        // boot (background thread, keeps UI responsive), and keeps process
        // alive as a foreground service. GameView above renders RDRAM frames.
        try {
            android.content.Intent svc = new android.content.Intent(this, BkaService.class);
            svc.putExtra("noChrome", true);
            if (Build.VERSION.SDK_INT >= 26) {
                startForegroundService(svc);
            } else {
                startService(svc);
            }
        } catch (Exception e) {
            android.util.Log.w("BKA-Native", "startForegroundService failed: " + e.getMessage());
        }
    }

    private int hwButtons = 0;
    private float hwStickX = 0.0f;
    private float hwStickY = 0.0f;

    private int mapKeyCodeToN64(int keyCode) {
        switch (keyCode) {
            case android.view.KeyEvent.KEYCODE_BUTTON_A:
            case android.view.KeyEvent.KEYCODE_ENTER:
            case android.view.KeyEvent.KEYCODE_SPACE:
                return TouchControllerView.BUTTON_A;
            case android.view.KeyEvent.KEYCODE_BUTTON_B:
            case android.view.KeyEvent.KEYCODE_ESCAPE:
                return TouchControllerView.BUTTON_B;
            case android.view.KeyEvent.KEYCODE_BUTTON_X:
            case android.view.KeyEvent.KEYCODE_BUTTON_L1:
                return TouchControllerView.BUTTON_L;
            case android.view.KeyEvent.KEYCODE_BUTTON_Y:
            case android.view.KeyEvent.KEYCODE_BUTTON_R1:
                return TouchControllerView.BUTTON_R;
            case android.view.KeyEvent.KEYCODE_BUTTON_L2:
                return TouchControllerView.BUTTON_Z;
            case android.view.KeyEvent.KEYCODE_BUTTON_START:
                return TouchControllerView.BUTTON_START;
            case android.view.KeyEvent.KEYCODE_DPAD_UP:
                return TouchControllerView.BUTTON_DPAD_UP;
            case android.view.KeyEvent.KEYCODE_DPAD_DOWN:
                return TouchControllerView.BUTTON_DPAD_DOWN;
            case android.view.KeyEvent.KEYCODE_DPAD_LEFT:
                return TouchControllerView.BUTTON_DPAD_LEFT;
            case android.view.KeyEvent.KEYCODE_DPAD_RIGHT:
                return TouchControllerView.BUTTON_DPAD_RIGHT;
            default:
                return 0;
        }
    }

    @Override
    public boolean dispatchKeyEvent(android.view.KeyEvent event) {
        int btn = mapKeyCodeToN64(event.getKeyCode());
        if (btn != 0) {
            if (event.getAction() == android.view.KeyEvent.ACTION_DOWN) {
                hwButtons |= btn;
                NativeBridge.nativeUpdateInput(hwButtons, hwStickX, hwStickY);
                return true;
            } else if (event.getAction() == android.view.KeyEvent.ACTION_UP) {
                hwButtons &= ~btn;
                NativeBridge.nativeUpdateInput(hwButtons, hwStickX, hwStickY);
                return true;
            }
        }
        return super.dispatchKeyEvent(event);
    }

    @Override
    public boolean dispatchGenericMotionEvent(android.view.MotionEvent event) {
        if ((event.getSource() & android.view.InputDevice.SOURCE_JOYSTICK) == android.view.InputDevice.SOURCE_JOYSTICK
                && event.getAction() == android.view.MotionEvent.ACTION_MOVE) {
            float x = event.getAxisValue(android.view.MotionEvent.AXIS_X);
            float y = event.getAxisValue(android.view.MotionEvent.AXIS_Y);
            hwStickX = Math.abs(x) > 0.15f ? x : 0.0f;
            hwStickY = Math.abs(y) > 0.15f ? y : 0.0f;
            NativeBridge.nativeUpdateInput(hwButtons, hwStickX, hwStickY);
            return true;
        }
        return super.dispatchGenericMotionEvent(event);
    }
}
