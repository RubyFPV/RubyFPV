package com.rubyfpv.android;

import android.view.Surface;

/** JNI entry points of librubycompat.so (app/src/main/cpp/runtime/ruby_jni.cpp). */
public final class RubyNative {
    static {
        System.loadLibrary("rubycompat");
    }

    private RubyNative() {}

    // Ruby input events (r_central/keyboard.h INPUT_EVENT_PRESS_*).
    public static final int INPUT_MENU = 1;
    public static final int INPUT_BACK = 2;
    public static final int INPUT_MINUS = 4;
    public static final int INPUT_PLUS = 8;
    public static final int INPUT_QA1 = 16;
    public static final int INPUT_QA2 = 32;
    public static final int INPUT_QA3 = 64;

    public static native boolean nativeInit(String filesDir, String cacheDir);
    public static native int nativeAttachRadio(int fd, int vendorId, int productId, String usbPath);
    public static native void nativeDetachRadios();
    public static native int nativeRadioCount();
    public static native boolean nativeStart();
    public static native void nativeStop();
    public static native boolean nativeIsRunning(String component);
    public static native void nativeSetOverlaySurface(Surface surface);
    public static native void nativeSetVideoSurface(Surface surface);
    public static native void nativeInput(int event);
    /** {width, height, codec (1 = H264, 2 = H265), decoded frames} */
    public static native int[] nativeVideoInfo();
    public static native String nativeStatus();
}
