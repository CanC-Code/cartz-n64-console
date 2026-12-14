package com.cartz.console;

import android.content.res.AssetManager;
import android.view.Surface;

public class NativeBridge {

    static {
        System.loadLibrary("cartzconsole");
    }

    // Still used for context initialization in the C++ layer
    public static native void nativeInit(Object context);

    // REMOVED: runOtrGeneration (Moved to OtrService.java)

    // Used for booting the engine once extraction is confirmed
    public static native boolean nativeMountCartz(String cartzPath);
    public static native void nativeGameBoot(String otrPath, AssetManager assetManager);

    // Passes the native window surface reference to handle pause/resume states
    public static native void setSurface(Surface surface);

    public static native void surfaceReady(int width, int height);

    public static native void updateTexture(int unused);

    public static native void nativeUpdateInput(int buttonMask, float stickX, float stickY);
    public static native void setVirtualInput(int buttons, int stickX, int stickY);
}
