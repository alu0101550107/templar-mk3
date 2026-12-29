package com.templar.phone;

import android.content.Context;
import android.content.SharedPreferences;
import android.util.Base64;

import java.security.SecureRandom;

// Lo que el vigilante (Watcher.java) necesita para funcionar sin la app: a que
// servidor conectar, con que certificado, y el token de avisos. NO incluye la
// contraseña: con el token solo se sabe que hay mensajes y de quien (ver
// SetWatch en common/include/templar/Protocol.hpp).
//
// commit() y no apply(): el sistema puede matar el proceso en el instante
// siguiente (al quitar la app de recientes), y apply() escribe mas tarde.
final class WatchConfig {
    private static final String PREFS = "templar_watch";

    final String host;
    final int port;
    final String user;
    final byte[] token;
    // Huella SHA-256 en hexadecimal del certificado autofirmado aceptado en la
    // app, o "CA" si lo avala una autoridad reconocida.
    final String pin;

    private WatchConfig(SharedPreferences p) {
        host = p.getString("host", "");
        port = p.getInt("port", 0);
        user = p.getString("user", "");
        token = Base64.decode(p.getString("token", ""), Base64.NO_WRAP);
        pin = p.getString("pin", "");
    }

    // Para saber si el vigilante en marcha se ha quedado con datos viejos.
    boolean sameAs(WatchConfig o) {
        return o != null && host.equals(o.host) && port == o.port && user.equals(o.user)
                && pin.equals(o.pin) && java.util.Arrays.equals(token, o.token);
    }

    static SharedPreferences prefs(Context context) {
        return context.getSharedPreferences(PREFS, Context.MODE_PRIVATE);
    }

    // null si no hay avisos que atender.
    static WatchConfig load(Context context) {
        SharedPreferences p = prefs(context);
        return p.getBoolean("active", false) ? new WatchConfig(p) : null;
    }

    // --- Llamados desde ClientController.cpp ---

    // Devuelve el token que hay que registrar en el servidor: el de siempre si
    // es la misma cuenta, o uno nuevo.
    static byte[] prepare(Context context, String host, int port, String user, String pin,
                          boolean english) {
        SharedPreferences p = prefs(context);
        WatchConfig old = new WatchConfig(p);
        SharedPreferences.Editor e = p.edit().putString("pin", pin).putBoolean("english", english);
        byte[] token = old.token;
        if (token.length != 32 || !old.host.equals(host) || old.port != port
                || !old.user.equals(user)) {
            token = new byte[32];
            new SecureRandom().nextBytes(token);
            // Los ids de mensaje son de cada servidor.
            NotificationHelper.clearAll(context);
            e.putString("host", host).putInt("port", port).putString("user", user)
                    .putString("token", Base64.encodeToString(token, Base64.NO_WRAP))
                    .putBoolean("active", false)
                    .remove("lastMessage").remove("lastInvite");
        }
        e.commit();
        return token;
    }

    // El servidor ya conoce el token: el vigilante puede empezar.
    static void activate(Context context) {
        prefs(context).edit().putBoolean("active", true).commit();
        ConnectionService.start(context);
    }

    static boolean isActive(Context context) {
        return load(context) != null;
    }

    // Token guardado, para retirarlo del servidor al cerrar sesion.
    static byte[] currentToken(Context context) {
        return new WatchConfig(prefs(context)).token;
    }

    static void clear(Context context) {
        boolean english = isEnglish(context);
        prefs(context).edit().clear().putBoolean("english", english).commit();
    }

    // El servidor ya no reconoce el token (se ha reinstalado, o hay demasiados
    // moviles). La app lo vuelve a registrar en el proximo inicio de sesion.
    static void deactivate(Context context) {
        prefs(context).edit().putBoolean("active", false)
                .remove("lastMessage").remove("lastInvite").commit();
    }

    static boolean isEnglish(Context context) {
        return prefs(context).getBoolean("english", false);
    }
}
