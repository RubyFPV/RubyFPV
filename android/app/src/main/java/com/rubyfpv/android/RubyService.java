package com.rubyfpv.android;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.hardware.usb.UsbDevice;
import android.hardware.usb.UsbDeviceConnection;
import android.hardware.usb.UsbManager;
import android.os.Build;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.IBinder;
import android.util.Log;

import java.util.ArrayList;
import java.util.List;

/**
 * Foreground service that owns the USB radio connections and the native Ruby
 * controller (ruby_central + the station components, all threads of this
 * process). Keeps the link running while the screen is off or the activity is
 * recreated.
 */
public class RubyService extends Service {
    private static final String TAG = "RubyService";
    private static final String CHANNEL_ID = "ruby_link";
    private static final int NOTIFICATION_ID = 1;

    static final String ACTION_START = "com.rubyfpv.android.START";
    static final String ACTION_RESTART = "com.rubyfpv.android.RESTART";
    static final String ACTION_STOP = "com.rubyfpv.android.STOP";

    private static volatile boolean sRunning;

    private final List<UsbDeviceConnection> mConnections = new ArrayList<>();
    private HandlerThread mWorkerThread;
    private Handler mWorker;
    private boolean mNativeReady;

    static boolean isRunning() {
        return sRunning;
    }

    static void send(Context context, String action) {
        Intent intent = new Intent(context, RubyService.class).setAction(action);
        if (ACTION_STOP.equals(action)) {
            context.startService(intent);
        } else {
            context.startForegroundService(intent);
        }
    }

    @Override
    public void onCreate() {
        super.onCreate();
        mWorkerThread = new HandlerThread("ruby-service");
        mWorkerThread.start();
        mWorker = new Handler(mWorkerThread.getLooper());
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        String action = (intent != null && intent.getAction() != null) ? intent.getAction() : ACTION_START;
        if (ACTION_STOP.equals(action)) {
            mWorker.post(() -> {
                stopRuby();
                stopForeground(STOP_FOREGROUND_REMOVE);
                stopSelf();
            });
            return START_NOT_STICKY;
        }
        if (Build.VERSION.SDK_INT >= 29) {
            startForeground(NOTIFICATION_ID, buildNotification(), ServiceInfo.FOREGROUND_SERVICE_TYPE_CONNECTED_DEVICE);
        } else {
            startForeground(NOTIFICATION_ID, buildNotification());
        }
        sRunning = true;
        final boolean restart = ACTION_RESTART.equals(action);
        mWorker.post(() -> {
            if (restart) {
                stopRuby();
            }
            startRuby();
        });
        return START_NOT_STICKY;
    }

    @Override
    public void onDestroy() {
        mWorker.post(this::stopRuby);
        mWorkerThread.quitSafely();
        sRunning = false;
        super.onDestroy();
    }

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }

    // --- worker thread

    private void startRuby() {
        if (!mNativeReady) {
            try {
                AssetInstaller.installIfNeeded(this);
            } catch (Exception e) {
                Log.e(TAG, "Failed to install Ruby resources", e);
            }
            mNativeReady = RubyNative.nativeInit(getFilesDir().getAbsolutePath(), getCacheDir().getAbsolutePath());
            if (!mNativeReady) {
                Log.e(TAG, "Native runtime init failed");
                return;
            }
        }
        if (RubyNative.nativeIsRunning("ruby_central")) {
            return;
        }
        attachRadios();
        Log.i(TAG, RubyNative.nativeRadioCount() + " radio(s) attached, starting Ruby");
        RubyNative.nativeStart();
    }

    private void stopRuby() {
        if (mNativeReady) {
            RubyNative.nativeStop();
            RubyNative.nativeDetachRadios();
        }
        for (UsbDeviceConnection c : mConnections) {
            c.close();
        }
        mConnections.clear();
    }

    private void attachRadios() {
        if (!mConnections.isEmpty()) {
            return;
        }
        UsbManager usb = getSystemService(UsbManager.class);
        for (UsbDevice device : UsbRadios.findCandidates(usb)) {
            if (!usb.hasPermission(device)) {
                continue;
            }
            UsbDeviceConnection connection = usb.openDevice(device);
            if (connection == null) {
                Log.w(TAG, "Cannot open " + device.getDeviceName());
                continue;
            }
            int index = RubyNative.nativeAttachRadio(connection.getFileDescriptor(),
                    device.getVendorId(), device.getProductId(), device.getDeviceName());
            if (index < 0) {
                Log.w(TAG, String.format("devourer does not drive %04x:%04x (%s)",
                        device.getVendorId(), device.getProductId(), device.getProductName()));
                connection.close();
                continue;
            }
            Log.i(TAG, String.format("Attached %04x:%04x as radio %d", device.getVendorId(), device.getProductId(), index));
            mConnections.add(connection);
        }
    }

    private Notification buildNotification() {
        NotificationManager nm = getSystemService(NotificationManager.class);
        if (nm.getNotificationChannel(CHANNEL_ID) == null) {
            nm.createNotificationChannel(new NotificationChannel(CHANNEL_ID,
                    getString(R.string.notification_channel), NotificationManager.IMPORTANCE_LOW));
        }
        PendingIntent open = PendingIntent.getActivity(this, 0,
                new Intent(this, MainActivity.class), PendingIntent.FLAG_IMMUTABLE);
        PendingIntent stop = PendingIntent.getService(this, 1,
                new Intent(this, RubyService.class).setAction(ACTION_STOP), PendingIntent.FLAG_IMMUTABLE);
        return new Notification.Builder(this, CHANNEL_ID)
                .setSmallIcon(R.drawable.ic_launcher)
                .setContentTitle(getString(R.string.app_name))
                .setContentText(getString(R.string.notification_text))
                .setContentIntent(open)
                .addAction(new Notification.Action.Builder(null, "Stop", stop).build())
                .setOngoing(true)
                .build();
    }
}
