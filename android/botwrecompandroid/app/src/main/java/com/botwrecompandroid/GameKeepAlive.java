package com.botwrecompandroid;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ServiceInfo;
import android.os.Build;
import android.os.IBinder;
import android.util.Log;

// While the game itself runs (after Play; not the start screen): a foreground service in the app's process, so a game
// left in the background is not the first one Android's low-memory killer ends (a backgrounded process with the game's
// memory ranks as cached, and the largest of those goes first - unsaved progress lost). It does nothing else.
// Android 12+ refuses to start a foreground service from the background: it is asked for when the game starts and again
// at each return to the game's screen until it runs; a refusal is only logged. Without the notification permission the
// service still runs, only its notification is hidden. LARECOMP_KEEP_ALIVE=0 (the "env" extra) turns it off.
public class GameKeepAlive extends Service {
    private static final String TAG = "BOTWRecompAndroid";
    private static final String CHANNEL = "game_kept";
    private static final int ID = 2;
    private static volatile boolean on;  // (in the foreground: set once startForeground took, cleared in onDestroy)

    static boolean enabled() {
        try {
            return !"0".equals(android.system.Os.getenv("LARECOMP_KEEP_ALIVE"));
        } catch (Throwable t) {
            return true;
        }
    }

    /** Asks for the service unless it already runs (the game runs; the screen shows, or it was just started). */
    static void ensure(Context c) {
        if (on || !enabled()) return;
        try {
            c.startForegroundService(new Intent(c, GameKeepAlive.class));
        } catch (Exception e) {  // (ForegroundServiceStartNotAllowedException from the background: asked again at the next return)
            Log.w(TAG, "keep-alive service not started: " + e);
        }
    }

    static void stop(Context c) {
        c.stopService(new Intent(c, GameKeepAlive.class));
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        NotificationManager nm = getSystemService(NotificationManager.class);
        if (nm != null)
            nm.createNotificationChannel(new NotificationChannel(CHANNEL, getString(R.string.keepalive_channel),
                    NotificationManager.IMPORTANCE_LOW));
        Intent open = getPackageManager().getLaunchIntentForPackage(getPackageName());
        PendingIntent pi = open == null ? null : PendingIntent.getActivity(this, 0, open, PendingIntent.FLAG_IMMUTABLE);
        Notification n = new Notification.Builder(this, CHANNEL)
                .setSmallIcon(R.mipmap.ic_launcher)
                .setContentTitle(getString(R.string.keepalive_title))
                .setContentText(getString(R.string.keepalive_text))
                .setOngoing(true)
                .setOnlyAlertOnce(true)
                .setContentIntent(pi)
                .build();
        try {
            if (Build.VERSION.SDK_INT >= 34) startForeground(ID, n, ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE);
            else startForeground(ID, n);
            on = true;
            Log.i(TAG, "keep-alive service: on (the game stays in memory in the background)");
        } catch (Exception e) {
            Log.w(TAG, "keep-alive service: not in the foreground: " + e);
            stopSelf();
        }
        return START_NOT_STICKY;
    }

    @Override
    public void onDestroy() {
        on = false;
        Log.i(TAG, "keep-alive service: off");
        super.onDestroy();
    }

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }
}
