package com.templar.phone;

import android.Manifest;
import android.app.Activity;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.util.Log;

import androidx.core.app.ActivityCompat;
import androidx.core.app.NotificationCompat;
import androidx.core.app.NotificationManagerCompat;
import androidx.core.content.ContextCompat;

import java.util.HashMap;
import java.util.HashSet;
import java.util.Map;
import java.util.Set;

// Un aviso por conversacion. Nunca lleva el texto del mensaje (puede verse en la
// pantalla de bloqueo), solo de quien es y cuantos hay.
//
// Un mismo mensaje puede llegar por dos caminos: el vigilante (Watcher) y la
// propia app si sigue abierta. Los dos acaban aqui, y el id decide si ya se ha
// avisado.
public class NotificationHelper {
    // Con vibracion: el canal anterior ("templar_messages") no la tenia, y un
    // canal ya creado no se puede cambiar desde la app.
    private static final String CHANNEL_ID = "templar_chats";
    private static final int NOTIFICATION_ID = 1;
    private static final int PERMISSION_REQUEST_CODE = 1001;
    static final String EXTRA_CONVERSATION = "templar.conversation";

    private static final int KIND_GROUP = 1, KIND_INVITE = 2;

    private static final Set<Long> seen = new HashSet<>();
    private static final Map<String, Integer> counts = new HashMap<>();
    // Chat abierto en pantalla, o null.
    private static String openConversation;

    public static void ensureChannel(Context context) {
        NotificationManagerCompat manager = NotificationManagerCompat.from(context);
        NotificationChannel channel = new NotificationChannel(CHANNEL_ID,
                WatchConfig.isEnglish(context) ? "Messages" : "Mensajes",
                NotificationManager.IMPORTANCE_HIGH);
        channel.enableVibration(true);
        manager.createNotificationChannel(channel);
        manager.deleteNotificationChannel("templar_messages");
    }

    public static void requestPermission(Activity activity) {
        if (ContextCompat.checkSelfPermission(activity, Manifest.permission.POST_NOTIFICATIONS)
                != PackageManager.PERMISSION_GRANTED) {
            ActivityCompat.requestPermissions(activity,
                    new String[]{Manifest.permission.POST_NOTIFICATIONS}, PERMISSION_REQUEST_CODE);
        }
    }

    public static synchronized void setOpenConversation(Context context, String key) {
        openConversation = key;
        if (key != null) clear(context, key);
    }

    public static synchronized void clear(Context context, String key) {
        counts.remove(key);
        NotificationManagerCompat.from(context).cancel(key, NOTIFICATION_ID);
    }

    public static synchronized void clearAll(Context context) {
        counts.clear();
        seen.clear();
        NotificationManager manager = context.getSystemService(NotificationManager.class);
        for (android.service.notification.StatusBarNotification n
                : manager.getActiveNotifications()) {
            if (n.getTag() != null && n.getId() == NOTIFICATION_ID) {
                manager.cancel(n.getTag(), NOTIFICATION_ID);
            }
        }
    }

    public static synchronized void onEvent(Context context, int kind, long id, String key,
                                            String title, String sender) {
        // Las invitaciones llevan su propia numeracion: en negativo no chocan.
        if (!seen.add(kind == KIND_INVITE ? -id : id)) return;
        SharedPreferences prefs = WatchConfig.prefs(context);
        String field = kind == KIND_INVITE ? "lastInvite" : "lastMessage";
        if (id > prefs.getLong(field, 0)) prefs.edit().putLong(field, id).commit();

        if (AppStateTracker.isInForeground() && key.equals(openConversation)) return;
        if (ContextCompat.checkSelfPermission(context, Manifest.permission.POST_NOTIFICATIONS)
                != PackageManager.PERMISSION_GRANTED && android.os.Build.VERSION.SDK_INT >= 33) {
            Log.w("TemplarNotif", "sin permiso para mostrar avisos");
            return;
        }

        boolean english = WatchConfig.isEnglish(context);
        int count = counts.containsKey(key) ? counts.get(key) + 1 : 1;
        counts.put(key, count);
        String text;
        if (kind == KIND_INVITE) {
            text = sender + (english ? " invites you to this group" : " te invita a este grupo");
        } else if (count > 1) {
            text = count + (english ? " new messages" : " mensajes nuevos");
        } else {
            text = (kind == KIND_GROUP ? sender + ": " : "")
                    + (english ? "new message" : "nuevo mensaje");
        }

        Intent open = new Intent(context, TemplarActivity.class)
                .setAction(Intent.ACTION_MAIN)
                .addCategory(Intent.CATEGORY_LAUNCHER)
                .setFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_SINGLE_TOP)
                .putExtra(EXTRA_CONVERSATION, kind == KIND_INVITE ? "" : key);
        // Un requestCode por chat: si no, todos compartirian el ultimo extra.
        PendingIntent tap = PendingIntent.getActivity(context, key.hashCode(), open,
                PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE);
        try {
            // Aqui y no solo al abrir la app: el proceso puede haber arrancado solo.
            ensureChannel(context);
            NotificationManagerCompat.from(context).notify(key, NOTIFICATION_ID,
                    new NotificationCompat.Builder(context, CHANNEL_ID)
                            .setSmallIcon(R.drawable.ic_notification)
                            .setContentTitle(title.isEmpty() ? "Templar" : title)
                            .setContentText(text)
                            .setColor(0xFF33FF33)
                            .setCategory(NotificationCompat.CATEGORY_MESSAGE)
                            .setAutoCancel(true)
                            .setNumber(count)
                            .setContentIntent(tap)
                            .setPriority(NotificationCompat.PRIORITY_HIGH)
                            .build());
            Log.i("TemplarNotif", "aviso mostrado, id " + id);
        } catch (Exception e) {
            Log.e("TemplarNotif", "fallo mostrando un aviso", e);
        }
    }
}
