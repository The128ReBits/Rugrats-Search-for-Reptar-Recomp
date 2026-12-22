package recomp.rugrats;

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

/* Keeps the app in the foreground while Builder copies the disc or builds the game, so Android does not freeze it
   when the user switches to another app (a cached app is frozen and the build would pause). It does no work itself:
   the work runs on Builder's thread in the same process. Started by Builder when a copy or build begins (the app
   is on screen then, as Android requires), stopped when it ends. The app does not ask for the notification
   permission (Android 13+): without it the service still runs and its progress notification is simply not shown
   (Android lists the app under the quick settings' active apps instead); with it (older Android) it is shown. */
public class BuildService extends Service {
    static final String CHANNEL = "build";
    static final int ID_RUN = 1;
    static volatile BuildService running;
    static String text = "Building the game...";
    static int prog = -1;

    static void channel(Context c) {
        if (Build.VERSION.SDK_INT < 26) return;
        NotificationManager nm = (NotificationManager) c.getSystemService(NOTIFICATION_SERVICE);
        if (nm.getNotificationChannel(CHANNEL) == null)
            nm.createNotificationChannel(new NotificationChannel(CHANNEL, "Game build", NotificationManager.IMPORTANCE_LOW));
    }

    @SuppressWarnings("deprecation")
    static Notification note(Context c, String t, int p, boolean ongoing) {
        channel(c);
        Notification.Builder b = Build.VERSION.SDK_INT >= 26 ? new Notification.Builder(c, CHANNEL) : new Notification.Builder(c);
        Intent open = new Intent(c, Builder.class).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        int fl = PendingIntent.FLAG_UPDATE_CURRENT | (Build.VERSION.SDK_INT >= 23 ? PendingIntent.FLAG_IMMUTABLE : 0);
        b.setSmallIcon(ongoing ? android.R.drawable.stat_sys_download : android.R.drawable.stat_sys_download_done)
         .setContentTitle("Babygames").setContentText(t).setOngoing(ongoing).setAutoCancel(!ongoing).setOnlyAlertOnce(true)
         .setContentIntent(PendingIntent.getActivity(c, 0, open, fl));
        if (ongoing) b.setProgress(1000, Math.max(p, 0), p < 0);
        return b.build();
    }

    /* from Builder (UI thread, app on screen). A refusal only means the build may pause in the background. */
    static void begin(Context c) {
        text = "Building the game..."; prog = -1;
        try {
            Intent i = new Intent(c, BuildService.class);
            if (Build.VERSION.SDK_INT >= 26) c.startForegroundService(i); else c.startService(i);
        } catch (Exception e) { }
    }

    /* from any thread */
    static long lastNote;
    static void update(String t, int p) {
        text = t; prog = p;
        long now = System.currentTimeMillis();
        if (now - lastNote < 250 && p >= 0 && p < 1000) return;   /* Android drops notifications above ~5 a second */
        lastNote = now;
        BuildService s = running;
        if (s != null) ((NotificationManager) s.getSystemService(NOTIFICATION_SERVICE)).notify(ID_RUN, note(s, t, p, true));
    }

    /* from any thread */
    static void end(Context c) {
        BuildService s = running;
        if (s != null) s.stopSelf();
        else c.stopService(new Intent(c, BuildService.class));
    }

    @Override public int onStartCommand(Intent i, int flags, int id) {
        Notification n = note(this, text, prog, true);
        try {
            if (Build.VERSION.SDK_INT >= 34) startForeground(ID_RUN, n, ServiceInfo.FOREGROUND_SERVICE_TYPE_SPECIAL_USE);
            else startForeground(ID_RUN, n);
            running = this;
        } catch (Exception e) { stopSelf(); }
        return START_NOT_STICKY;
    }

    @Override public void onDestroy() {
        running = null;
        stopForeground(true);
        super.onDestroy();
    }

    @Override public IBinder onBind(Intent i) { return null; }
}
