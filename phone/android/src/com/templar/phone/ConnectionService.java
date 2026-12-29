package com.templar.phone;

import android.app.AlarmManager;
import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.app.Service;
import android.content.Context;
import android.content.Intent;
import android.net.ConnectivityManager;
import android.net.Network;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.PowerManager;
import android.os.SystemClock;
import android.util.Log;

import androidx.core.app.NotificationCompat;
import androidx.core.content.ContextCompat;

// Servicio en primer plano. Tiene dos modos:
//
// - Con avisos activos (WatchConfig): aloja al vigilante, que mantiene su propia
//   conexion. Si el sistema mata el proceso -- HyperOS lo hace SIEMPRE al quitar
//   la app de recientes ("SwipeUpClean" en `dumpsys activity exit-info`) -- hay
//   tres cosas que lo levantan otra vez: START_STICKY, la alarma periodica y el
//   arranque del movil. El proceso nuevo no carga Qt.
// - Sin ellos (servidor antiguo o avisos desactivados): solo mantiene vivo el
//   proceso con la CPU despierta mientras la app este conectada, y muere con ella.
public class ConnectionService extends Service {
    private static final String TAG = "TemplarWatch";
    private static final String CHANNEL_ID = "templar_service";
    private static final int NOTIFICATION_ID = 2;
    private static final String ACTION_CHECK = "com.templar.phone.CHECK";
    // Cada cuanto se comprueba la conexion. Tambien evita que el router o la
    // operadora la olviden por inactividad.
    private static final long CHECK_INTERVAL_MS = 5 * 60 * 1000;

    private static ConnectionService instance;

    private Watcher watcher;
    private PowerManager.WakeLock appWakeLock;
    private ConnectivityManager.NetworkCallback networkCallback;

    @Override
    public void onCreate() {
        super.onCreate();
        instance = this;
        NotificationChannel channel = new NotificationChannel(CHANNEL_ID,
                WatchConfig.isEnglish(this) ? "Background connection" : "Conexion en segundo plano",
                NotificationManager.IMPORTANCE_LOW);
        channel.setShowBadge(false);
        getSystemService(NotificationManager.class).createNotificationChannel(channel);

        networkCallback = new ConnectivityManager.NetworkCallback() {
            @Override
            public void onAvailable(Network network) {
                new Handler(Looper.getMainLooper()).post(() -> {
                    if (watcher != null) watcher.poke();
                });
            }
        };
        getSystemService(ConnectivityManager.class).registerDefaultNetworkCallback(networkCallback);
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        try {
            startForeground(NOTIFICATION_ID, buildNotification());
        } catch (Exception e) {
            // Android no deja arrancarlo desde segundo plano si la app no esta
            // exenta del ahorro de bateria.
            Log.e(TAG, "no se puede pasar a primer plano", e);
            stopSelf();
            return START_NOT_STICKY;
        }

        WatchConfig config = WatchConfig.load(this);
        if (config != null) {
            if (watcher != null && !config.sameAs(watcher.config)) stopWatcher();
            if (watcher == null) watcher = new Watcher(this, config);
            watcher.start();
            if (intent != null && ACTION_CHECK.equals(intent.getAction())) watcher.poke();
            scheduleCheck(this, CHECK_INTERVAL_MS);
            if (appWakeLock != null && appWakeLock.isHeld()) appWakeLock.release();
        } else {
            stopWatcher();
            cancelCheck(this);
            if (!TemplarActivity.isAlive()) {
                stopSelf();
                return START_NOT_STICKY;
            }
            if (appWakeLock == null) {
                appWakeLock = getSystemService(PowerManager.class).newWakeLock(
                        PowerManager.PARTIAL_WAKE_LOCK, "Templar::ConnectionService");
                appWakeLock.setReferenceCounted(false);
            }
            appWakeLock.acquire();
        }
        return START_STICKY;
    }

    @Override
    public void onDestroy() {
        instance = null;
        stopWatcher();
        getSystemService(ConnectivityManager.class).unregisterNetworkCallback(networkCallback);
        if (appWakeLock != null && appWakeLock.isHeld()) appWakeLock.release();
        super.onDestroy();
    }

    private void stopWatcher() {
        if (watcher != null) watcher.stop();
        watcher = null;
    }

    @Override
    public IBinder onBind(Intent intent) {
        return null;
    }

    // Al quitar la app de recientes hay que matar el proceso a mano: el apagado
    // ordenado de Qt (QtActivityBase.onDestroy) se ha visto colgado mas de 20 s,
    // y Android lo da por ANR. No se pierde nada, LocalStore guarda cada mensaje
    // al momento. Los avisos vuelven solos en un proceso limpio.
    @Override
    public void onTaskRemoved(Intent rootIntent) {
        super.onTaskRemoved(rootIntent);
        // Como el proceso muere aqui dentro, Android cree que no se entrego y repite
        // el aviso al servicio ya reiniciado: sin Qt cargado no hay nada que matar.
        if (!TemplarActivity.isAlive()) return;
        prepareForKill(this);
        if (WatchConfig.load(this) == null) stopSelf();
        android.os.Process.killProcess(android.os.Process.myPid());
    }

    // Deja una alarma cercana por si START_STICKY tarda o el sistema lo ignora.
    static void prepareForKill(Context context) {
        if (WatchConfig.load(context) != null) scheduleCheck(context, 2000);
    }

    private static PendingIntent checkIntent(Context context) {
        return PendingIntent.getForegroundService(context, 0,
                new Intent(context, ConnectionService.class).setAction(ACTION_CHECK),
                PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE);
    }

    private static void scheduleCheck(Context context, long delayMs) {
        AlarmManager alarms = context.getSystemService(AlarmManager.class);
        long at = SystemClock.elapsedRealtime() + delayMs;
        PendingIntent intent = checkIntent(context);
        try {
            // Exacta sin pedir otro permiso: basta la exencion de bateria.
            alarms.setExactAndAllowWhileIdle(AlarmManager.ELAPSED_REALTIME_WAKEUP, at, intent);
        } catch (SecurityException e) {
            alarms.setAndAllowWhileIdle(AlarmManager.ELAPSED_REALTIME_WAKEUP, at, intent);
        }
    }

    private static void cancelCheck(Context context) {
        context.getSystemService(AlarmManager.class).cancel(checkIntent(context));
    }

    private Notification buildNotification() {
        boolean english = WatchConfig.isEnglish(this);
        String text;
        if (WatchConfig.load(this) == null) {
            text = english ? "Connected in the background" : "Conectado en segundo plano";
        } else if (watcher != null && watcher.isOnline()) {
            text = english ? "Waiting for messages" : "Esperando mensajes";
        } else {
            text = english ? "Connecting..." : "Conectando...";
        }
        PendingIntent open = PendingIntent.getActivity(this, 0,
                new Intent(this, TemplarActivity.class).setAction(Intent.ACTION_MAIN)
                        .addCategory(Intent.CATEGORY_LAUNCHER)
                        .setFlags(Intent.FLAG_ACTIVITY_NEW_TASK
                                | Intent.FLAG_ACTIVITY_SINGLE_TOP),
                PendingIntent.FLAG_IMMUTABLE);
        return new NotificationCompat.Builder(this, CHANNEL_ID)
                .setSmallIcon(R.drawable.ic_notification)
                .setContentTitle("Templar")
                .setContentText(text)
                .setContentIntent(open)
                .setOngoing(true)
                .setOnlyAlertOnce(true)
                .setShowWhen(false)
                .setPriority(NotificationCompat.PRIORITY_LOW)
                // Android 12+ la esconde 10 s si no se pide: tras reiniciar parecia que
                // los avisos no habian vuelto.
                .setForegroundServiceBehavior(NotificationCompat.FOREGROUND_SERVICE_IMMEDIATE)
                .build();
    }

    // El vigilante ha conectado o ha perdido la conexion.
    static void refreshNotification() {
        new Handler(Looper.getMainLooper()).post(() -> {
            ConnectionService service = instance;
            if (service == null) return;
            service.getSystemService(NotificationManager.class)
                    .notify(NOTIFICATION_ID, service.buildNotification());
        });
    }

    public static void start(Context context) {
        try {
            ContextCompat.startForegroundService(context,
                    new Intent(context, ConnectionService.class));
        } catch (Exception e) {
            Log.e(TAG, "no se puede arrancar el servicio", e);
        }
    }

    public static void stop(Context context) {
        cancelCheck(context);
        context.stopService(new Intent(context, ConnectionService.class));
    }
}
