package com.cartz.console;

public class Native {
    static { System.loadLibrary("cartzconsole"); }
    public static native void startEngine(String dir);
    public static native boolean isEngineRunning();
    public static native void fillArgb(int[] out);
}
