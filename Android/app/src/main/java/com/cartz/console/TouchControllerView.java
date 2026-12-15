package com.cartz.console;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.view.MotionEvent;
import android.view.View;

public class TouchControllerView extends View {

    public static final int BUTTON_A      = 0x8000;
    public static final int BUTTON_B      = 0x4000;
    public static final int BUTTON_Z      = 0x2000;
    public static final int BUTTON_START  = 0x1000;
    public static final int BUTTON_DPAD_UP    = 0x0800;
    public static final int BUTTON_DPAD_DOWN  = 0x0400;
    public static final int BUTTON_DPAD_LEFT  = 0x0200;
    public static final int BUTTON_DPAD_RIGHT = 0x0100;
    public static final int BUTTON_L      = 0x0020;
    public static final int BUTTON_R      = 0x0010;
    public static final int BUTTON_C_UP   = 0x0008;
    public static final int BUTTON_C_DOWN = 0x0004;
    public static final int BUTTON_C_LEFT = 0x0002;
    public static final int BUTTON_C_RIGHT = 0x0001;

    private int buttonMask = 0;
    private float stickX = 0.0f;
    private float stickY = 0.0f;

    private final Paint ringPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint fillPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint textPaint = new Paint(Paint.ANTI_ALIAS_FLAG);

    private final float[] buttonX = new float[16];
    private final float[] buttonY = new float[16];
    private final float[] buttonR = new float[16];
    private final int[] buttonIds = new int[16];
    private final String[] buttonLabels = new String[16];

    private int analogPointerId = -1;
    private float analogCenterX, analogCenterY;

    public TouchControllerView(Context context) {
        super(context);
        setFocusable(false);
        setBackgroundColor(Color.TRANSPARENT);
        ringPaint.setStyle(Paint.Style.STROKE);
        ringPaint.setStrokeWidth(2.5f);
        ringPaint.setColor(0x44FFFFFF);

        fillPaint.setStyle(Paint.Style.FILL);
        fillPaint.setColor(0x16FFFFFF);

        textPaint.setColor(0x77FFFFFF);
        textPaint.setTextAlign(Paint.Align.CENTER);
        textPaint.setTextSize(22f);
    }

    @Override
    protected void onSizeChanged(int w, int h, int oldw, int oldh) {
        super.onSizeChanged(w, h, oldw, oldh);
        float margin = w * 0.05f;
        float btnR = Math.min(w, h) * 0.085f;
        float yBottom = h * 0.80f;

        // Right-side face buttons (A, B, C cluster)
        addButton(0, BUTTON_A, "A", w - margin - btnR, yBottom, btnR);
        addButton(1, BUTTON_B, "B", w - margin - btnR * 3.2f, yBottom - btnR * 1.2f, btnR);
        addButton(2, BUTTON_C_UP, "C^", w - margin - btnR * 2.0f, yBottom - btnR * 2.7f, btnR * 0.68f);
        addButton(3, BUTTON_C_DOWN, "Cv", w - margin - btnR * 2.0f, yBottom - btnR * 0.75f, btnR * 0.68f);
        addButton(4, BUTTON_C_LEFT, "C<", w - margin - btnR * 3.0f, yBottom - btnR * 1.72f, btnR * 0.68f);
        addButton(5, BUTTON_C_RIGHT, "C>", w - margin - btnR * 1.0f, yBottom - btnR * 1.72f, btnR * 0.68f);

        // Left-side D-pad
        float dpadX = margin + btnR * 1.1f;
        float dpadY = h * 0.78f;
        addButton(6, BUTTON_DPAD_UP, "^", dpadX, dpadY - btnR * 1.05f, btnR * 0.75f);
        addButton(7, BUTTON_DPAD_DOWN, "v", dpadX, dpadY + btnR * 1.05f, btnR * 0.75f);
        addButton(8, BUTTON_DPAD_LEFT, "<", dpadX - btnR * 1.05f, dpadY, btnR * 0.75f);
        addButton(9, BUTTON_DPAD_RIGHT, ">", dpadX + btnR * 1.05f, dpadY, btnR * 0.75f);

        // Left analog stick center
        analogCenterX = margin + btnR * 3.4f;
        analogCenterY = h * 0.56f;

        // Shoulder buttons and Start
        addButton(10, BUTTON_L, "L", margin + btnR * 1.1f, h * 0.22f, btnR * 0.78f);
        addButton(11, BUTTON_R, "R", w - margin - btnR * 1.1f, h * 0.22f, btnR * 0.78f);
        addButton(12, BUTTON_Z, "Z", w - margin - btnR * 2.3f, h * 0.34f, btnR * 0.80f);
        addButton(13, BUTTON_START, "START", w * 0.5f, h * 0.88f, btnR * 0.78f);
    }

    private void addButton(int idx, int id, String label, float x, float y, float r) {
        buttonIds[idx] = id;
        buttonLabels[idx] = label;
        buttonX[idx] = x;
        buttonY[idx] = y;
        buttonR[idx] = r;
    }

    @Override
    protected void onDraw(Canvas canvas) {
        super.onDraw(canvas);
        float stickRadius = Math.min(getWidth(), getHeight()) * 0.12f;
        float knobRadius = stickRadius * 0.42f;

        for (int i = 0; i < 14; i++) {
            boolean pressed = (buttonMask & buttonIds[i]) != 0;
            fillPaint.setColor(pressed ? 0x44FFFFFF : 0x10FFFFFF);
            ringPaint.setColor(pressed ? 0xAAFFFFFF : 0x38FFFFFF);
            canvas.drawCircle(buttonX[i], buttonY[i], buttonR[i], fillPaint);
            canvas.drawCircle(buttonX[i], buttonY[i], buttonR[i], ringPaint);
            canvas.drawText(buttonLabels[i], buttonX[i], buttonY[i] + 7f, textPaint);
        }

        ringPaint.setColor(0x38FFFFFF);
        fillPaint.setColor(0x10FFFFFF);
        canvas.drawCircle(analogCenterX, analogCenterY, stickRadius, fillPaint);
        canvas.drawCircle(analogCenterX, analogCenterY, stickRadius, ringPaint);

        fillPaint.setColor(analogPointerId != -1 ? 0x66FFFFFF : 0x28FFFFFF);
        canvas.drawCircle(
            analogCenterX + stickX * (stickRadius - knobRadius),
            analogCenterY + stickY * (stickRadius - knobRadius),
            knobRadius,
            fillPaint
        );
    }

    @Override
    public boolean onTouchEvent(MotionEvent event) {
        int action = event.getActionMasked();
        int pointerIndex = event.getActionIndex();
        int pointerId = event.getPointerId(pointerIndex);
        float stickRadius = Math.min(getWidth(), getHeight()) * 0.12f;

        switch (action) {
            case MotionEvent.ACTION_DOWN:
            case MotionEvent.ACTION_POINTER_DOWN:
                handleTouchDown(pointerId, event.getX(pointerIndex), event.getY(pointerIndex), stickRadius);
                break;
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_POINTER_UP:
                handleTouchUp(pointerId, event.getX(pointerIndex), event.getY(pointerIndex));
                break;
            case MotionEvent.ACTION_MOVE:
                for (int i = 0; i < event.getPointerCount(); i++) {
                    handleTouchMove(event.getPointerId(i), event.getX(i), event.getY(i), stickRadius);
                }
                break;
            case MotionEvent.ACTION_CANCEL:
                resetAll();
                break;
        }
        NativeBridge.nativeUpdateInput(buttonMask, stickX, stickY);
        invalidate();
        return true;
    }

    private void handleTouchDown(int pointerId, float x, float y, float stickRadius) {
        if (analogPointerId == -1 && isWithin(x, y, analogCenterX, analogCenterY, stickRadius)) {
            analogPointerId = pointerId;
            updateStick(x, y, stickRadius);
            return;
        }
        for (int i = 0; i < 14; i++) {
            if (isWithin(x, y, buttonX[i], buttonY[i], buttonR[i])) {
                buttonMask |= buttonIds[i];
                break;
            }
        }
    }

    private void handleTouchUp(int pointerId, float x, float y) {
        if (pointerId == analogPointerId) {
            analogPointerId = -1;
            stickX = 0;
            stickY = 0;
            return;
        }
        for (int i = 0; i < 14; i++) {
            if (isWithin(x, y, buttonX[i], buttonY[i], buttonR[i])) {
                buttonMask &= ~buttonIds[i];
                break;
            }
        }
    }

    private void handleTouchMove(int pointerId, float x, float y, float stickRadius) {
        if (pointerId == analogPointerId) {
            updateStick(x, y, stickRadius);
        }
    }

    private void updateStick(float x, float y, float stickRadius) {
        float dx = (x - analogCenterX) / stickRadius;
        float dy = (y - analogCenterY) / stickRadius;
        float len = (float) Math.sqrt(dx * dx + dy * dy);
        if (len > 1.0f) {
            dx /= len;
            dy /= len;
        }
        stickX = dx;
        stickY = dy;
    }

    private boolean isWithin(float x, float y, float cx, float cy, float r) {
        float dx = x - cx;
        float dy = y - cy;
        return (dx * dx + dy * dy) <= (r * r);
    }

    private void resetAll() {
        buttonMask = 0;
        stickX = 0;
        stickY = 0;
        analogPointerId = -1;
    }
}
