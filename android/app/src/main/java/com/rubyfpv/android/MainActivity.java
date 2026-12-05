package com.rubyfpv.android;

import android.Manifest;
import android.app.Activity;
import android.app.PendingIntent;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.PackageManager;
import android.graphics.Color;
import android.graphics.PixelFormat;
import android.hardware.usb.UsbDevice;
import android.hardware.usb.UsbManager;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.widget.Button;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.TextView;

import java.util.ArrayDeque;
import java.util.HashSet;
import java.util.Set;

/**
 * Full screen controller UI: the decoded video on a SurfaceView, Ruby's OSD and
 * menus (rendered natively by ruby_central) on a translucent SurfaceView above
 * it, and the controller buttons Ruby expects (Menu/Back/Plus/Minus and the
 * three quick actions) as on-screen buttons, a keyboard or a gamepad.
 */
public class MainActivity extends Activity {
    private static final String ACTION_USB_PERMISSION = "com.rubyfpv.android.USB_PERMISSION";
    private static final int REQUEST_NOTIFICATIONS = 1;
    private static final long STATUS_PERIOD_MS = 500;

    private final Handler mHandler = new Handler(Looper.getMainLooper());
    private final ArrayDeque<UsbDevice> mPermissionQueue = new ArrayDeque<>();
    private final Set<String> mRequested = new HashSet<>();
    private UsbManager mUsb;
    private boolean mPermissionPending;
    private boolean mStartWhenResolved;

    private FrameLayout mVideoFrame;
    private SurfaceView mVideoView;
    private SurfaceView mOverlayView;
    private View mControls;
    private TextView mStatus;
    private int mVideoWidth;
    private int mVideoHeight;

    private final BroadcastReceiver mUsbReceiver = new BroadcastReceiver() {
        @Override
        public void onReceive(Context context, Intent intent) {
            String action = intent.getAction();
            UsbDevice device = getUsbDevice(intent);
            if (ACTION_USB_PERMISSION.equals(action)) {
                mPermissionPending = false;
                requestNextPermission();
            } else if (UsbManager.ACTION_USB_DEVICE_ATTACHED.equals(action)) {
                onRadioAttached(device);
            } else if (UsbManager.ACTION_USB_DEVICE_DETACHED.equals(action)) {
                if (device != null) {
                    mRequested.remove(device.getDeviceName());
                }
                if (UsbRadios.isCandidate(device) && RubyService.isRunning()) {
                    RubyService.send(MainActivity.this, RubyService.ACTION_RESTART);
                }
            }
        }
    };

    private final Runnable mStatusPoll = new Runnable() {
        @Override
        public void run() {
            updateStatus();
            mHandler.postDelayed(this, STATUS_PERIOD_MS);
        }
    };

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        mUsb = (UsbManager) getSystemService(Context.USB_SERVICE);
        setContentView(buildLayout());
        hideSystemBars();

        IntentFilter filter = new IntentFilter();
        filter.addAction(ACTION_USB_PERMISSION);
        filter.addAction(UsbManager.ACTION_USB_DEVICE_ATTACHED);
        filter.addAction(UsbManager.ACTION_USB_DEVICE_DETACHED);
        // The flag is ignored before Android 13; system USB broadcasts still arrive.
        registerReceiver(mUsbReceiver, filter, Context.RECEIVER_NOT_EXPORTED);

        if (Build.VERSION.SDK_INT >= 33
                && checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(new String[] {Manifest.permission.POST_NOTIFICATIONS}, REQUEST_NOTIFICATIONS);
        }

        // Ask for every plugged-in radio first, then start the controller.
        mStartWhenResolved = true;
        for (UsbDevice device : UsbRadios.findCandidates(mUsb)) {
            queuePermission(device);
        }
        requestNextPermission();
    }

    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        if (UsbManager.ACTION_USB_DEVICE_ATTACHED.equals(intent.getAction())) {
            onRadioAttached(getUsbDevice(intent));
        }
    }

    @Override
    protected void onResume() {
        super.onResume();
        hideSystemBars();
        mHandler.post(mStatusPoll);
    }

    @Override
    protected void onPause() {
        mHandler.removeCallbacks(mStatusPoll);
        super.onPause();
    }

    @Override
    protected void onDestroy() {
        unregisterReceiver(mUsbReceiver);
        RubyNative.nativeSetOverlaySurface(null);
        RubyNative.nativeSetVideoSurface(null);
        super.onDestroy();
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) {
            hideSystemBars();
        }
    }

    // ------------------------------------------------------------------
    // USB radios

    private static UsbDevice getUsbDevice(Intent intent) {
        if (Build.VERSION.SDK_INT >= 33) {
            return intent.getParcelableExtra(UsbManager.EXTRA_DEVICE, UsbDevice.class);
        }
        @SuppressWarnings("deprecation")
        UsbDevice device = intent.getParcelableExtra(UsbManager.EXTRA_DEVICE);
        return device;
    }

    private void onRadioAttached(UsbDevice device) {
        if (!UsbRadios.isCandidate(device)) {
            return;
        }
        if (mUsb.hasPermission(device)) {
            if (RubyService.isRunning()) {
                RubyService.send(this, RubyService.ACTION_RESTART);
            }
            return;
        }
        // Restart the controller with the new radio once the user allowed it.
        mStartWhenResolved = true;
        queuePermission(device);
        requestNextPermission();
    }

    private void queuePermission(UsbDevice device) {
        if (mUsb.hasPermission(device) || !mRequested.add(device.getDeviceName())) {
            return;
        }
        mPermissionQueue.add(device);
    }

    private void requestNextPermission() {
        if (mPermissionPending) {
            return;
        }
        UsbDevice device = mPermissionQueue.poll();
        if (device == null) {
            if (mStartWhenResolved) {
                mStartWhenResolved = false;
                RubyService.send(this, RubyService.isRunning() ? RubyService.ACTION_RESTART : RubyService.ACTION_START);
            }
            return;
        }
        Intent intent = new Intent(ACTION_USB_PERMISSION).setPackage(getPackageName());
        int flags = PendingIntent.FLAG_UPDATE_CURRENT
                | (Build.VERSION.SDK_INT >= 31 ? PendingIntent.FLAG_MUTABLE : 0);
        PendingIntent pending = PendingIntent.getBroadcast(this, 0, intent, flags);
        mPermissionPending = true;
        mUsb.requestPermission(device, pending);
    }

    // ------------------------------------------------------------------
    // Layout

    private View buildLayout() {
        FrameLayout root = new FrameLayout(this);
        root.setBackgroundColor(Color.BLACK);

        mVideoFrame = new FrameLayout(this);
        mVideoView = new SurfaceView(this);
        mVideoView.getHolder().addCallback(new SurfaceHolder.Callback() {
            @Override
            public void surfaceCreated(SurfaceHolder holder) {
                RubyNative.nativeSetVideoSurface(holder.getSurface());
            }

            @Override
            public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
                RubyNative.nativeSetVideoSurface(holder.getSurface());
            }

            @Override
            public void surfaceDestroyed(SurfaceHolder holder) {
                RubyNative.nativeSetVideoSurface(null);
            }
        });
        mVideoFrame.addView(mVideoView, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT, Gravity.CENTER));
        root.addView(mVideoFrame, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        mOverlayView = new SurfaceView(this);
        mOverlayView.setZOrderMediaOverlay(true);
        mOverlayView.getHolder().setFormat(PixelFormat.TRANSLUCENT);
        mOverlayView.getHolder().addCallback(new SurfaceHolder.Callback() {
            @Override
            public void surfaceCreated(SurfaceHolder holder) {
                RubyNative.nativeSetOverlaySurface(holder.getSurface());
            }

            @Override
            public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
                RubyNative.nativeSetOverlaySurface(holder.getSurface());
            }

            @Override
            public void surfaceDestroyed(SurfaceHolder holder) {
                RubyNative.nativeSetOverlaySurface(null);
            }
        });
        // Tapping the picture shows/hides the on-screen buttons and status.
        mOverlayView.setOnClickListener(v ->
                mControls.setVisibility(mControls.getVisibility() == View.VISIBLE ? View.GONE : View.VISIBLE));
        root.addView(mOverlayView, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        mControls = buildControls();
        root.addView(mControls, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));

        mStatus = new TextView(this);
        mStatus.setTextColor(0xFFFFFFFF);
        mStatus.setShadowLayer(3, 1, 1, Color.BLACK);
        mStatus.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12);
        mStatus.setPadding(dp(8), dp(8), dp(8), dp(8));
        FrameLayout.LayoutParams statusParams = new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM | Gravity.START);
        root.addView(mStatus, statusParams);
        return root;
    }

    private View buildControls() {
        FrameLayout layer = new FrameLayout(this);

        LinearLayout right = new LinearLayout(this);
        right.setOrientation(LinearLayout.VERTICAL);
        right.addView(button("MENU", RubyNative.INPUT_MENU));
        right.addView(button("▲", RubyNative.INPUT_PLUS));
        right.addView(button("▼", RubyNative.INPUT_MINUS));
        right.addView(button("BACK", RubyNative.INPUT_BACK));
        layer.addView(right, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.END | Gravity.CENTER_VERTICAL));

        LinearLayout left = new LinearLayout(this);
        left.setOrientation(LinearLayout.VERTICAL);
        left.addView(button("QA1", RubyNative.INPUT_QA1));
        left.addView(button("QA2", RubyNative.INPUT_QA2));
        left.addView(button("QA3", RubyNative.INPUT_QA3));
        Button stop = makeButton("STOP");
        stop.setOnClickListener(v -> {
            RubyService.send(this, RubyService.ACTION_STOP);
            finish();
        });
        left.addView(stop);
        layer.addView(left, new FrameLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.START | Gravity.CENTER_VERTICAL));
        return layer;
    }

    private Button button(String label, int event) {
        Button b = makeButton(label);
        b.setOnClickListener(v -> RubyNative.nativeInput(event));
        return b;
    }

    private Button makeButton(String label) {
        Button b = new Button(this);
        b.setText(label);
        b.setAllCaps(false);
        b.setTextColor(0xFFFFFFFF);
        b.setBackgroundColor(0x60303030);
        b.setFocusable(false);
        LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(dp(72), dp(52));
        params.setMargins(dp(6), dp(4), dp(6), dp(4));
        b.setLayoutParams(params);
        return b;
    }

    private int dp(int value) {
        return Math.round(TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, value, getResources().getDisplayMetrics()));
    }

    private void hideSystemBars() {
        if (Build.VERSION.SDK_INT >= 30) {
            WindowInsetsController controller = getWindow().getInsetsController();
            if (controller != null) {
                controller.hide(WindowInsets.Type.systemBars());
                controller.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            }
        } else {
            getWindow().getDecorView().setSystemUiVisibility(
                    View.SYSTEM_UI_FLAG_FULLSCREEN | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                            | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY | View.SYSTEM_UI_FLAG_LAYOUT_STABLE);
        }
    }

    // ------------------------------------------------------------------
    // Status and video aspect

    private void updateStatus() {
        if (!RubyService.isRunning()) {
            mStatus.setText(mUsb != null && UsbRadios.findCandidates(mUsb).isEmpty()
                    ? getString(R.string.no_radio) : "");
            return;
        }
        String status = RubyNative.nativeStatus();
        int[] info = RubyNative.nativeVideoInfo();
        if (info != null && info.length >= 2 && info[0] > 0 && info[1] > 0
                && (info[0] != mVideoWidth || info[1] != mVideoHeight)) {
            mVideoWidth = info[0];
            mVideoHeight = info[1];
            fitVideo();
        }
        boolean showDetails = mControls.getVisibility() == View.VISIBLE;
        mStatus.setText(showDetails && status != null ? status : "");
    }

    /** Letterbox the video surface to the stream's aspect ratio. */
    private void fitVideo() {
        int frameW = mVideoFrame.getWidth();
        int frameH = mVideoFrame.getHeight();
        if (frameW == 0 || frameH == 0 || mVideoWidth == 0 || mVideoHeight == 0) {
            return;
        }
        int w = frameW;
        int h = (int) ((long) frameW * mVideoHeight / mVideoWidth);
        if (h > frameH) {
            h = frameH;
            w = (int) ((long) frameH * mVideoWidth / mVideoHeight);
        }
        FrameLayout.LayoutParams params = (FrameLayout.LayoutParams) mVideoView.getLayoutParams();
        if (params.width != w || params.height != h) {
            params.width = w;
            params.height = h;
            params.gravity = Gravity.CENTER;
            mVideoView.setLayoutParams(params);
        }
    }

    // ------------------------------------------------------------------
    // Keyboard and gamepad

    private static int inputForKey(int keyCode) {
        switch (keyCode) {
            case KeyEvent.KEYCODE_DPAD_UP:
            case KeyEvent.KEYCODE_VOLUME_UP:
                return RubyNative.INPUT_PLUS;
            case KeyEvent.KEYCODE_DPAD_DOWN:
            case KeyEvent.KEYCODE_VOLUME_DOWN:
                return RubyNative.INPUT_MINUS;
            case KeyEvent.KEYCODE_DPAD_CENTER:
            case KeyEvent.KEYCODE_ENTER:
            case KeyEvent.KEYCODE_NUMPAD_ENTER:
            case KeyEvent.KEYCODE_SPACE:
            case KeyEvent.KEYCODE_BUTTON_A:
                return RubyNative.INPUT_MENU;
            case KeyEvent.KEYCODE_BACK:
            case KeyEvent.KEYCODE_ESCAPE:
            case KeyEvent.KEYCODE_DEL:
            case KeyEvent.KEYCODE_BUTTON_B:
                return RubyNative.INPUT_BACK;
            case KeyEvent.KEYCODE_1:
            case KeyEvent.KEYCODE_BUTTON_X:
                return RubyNative.INPUT_QA1;
            case KeyEvent.KEYCODE_2:
            case KeyEvent.KEYCODE_BUTTON_Y:
                return RubyNative.INPUT_QA2;
            case KeyEvent.KEYCODE_3:
            case KeyEvent.KEYCODE_BUTTON_L1:
                return RubyNative.INPUT_QA3;
            default:
                return 0;
        }
    }

    @Override
    public boolean onKeyDown(int keyCode, KeyEvent event) {
        int input = inputForKey(keyCode);
        if (input == 0) {
            return super.onKeyDown(keyCode, event);
        }
        if (RubyService.isRunning()) {
            RubyNative.nativeInput(input);
        } else if (keyCode == KeyEvent.KEYCODE_BACK) {
            return super.onKeyDown(keyCode, event);
        }
        return true;
    }

    @Override
    public boolean onKeyUp(int keyCode, KeyEvent event) {
        if (inputForKey(keyCode) != 0 && RubyService.isRunning()) {
            return true;
        }
        return super.onKeyUp(keyCode, event);
    }
}
