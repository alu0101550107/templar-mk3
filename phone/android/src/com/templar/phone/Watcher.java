package com.templar.phone;

import android.content.Context;
import android.content.SharedPreferences;
import android.os.PowerManager;
import android.os.SystemClock;
import android.util.Log;

import java.io.ByteArrayOutputStream;
import java.io.DataInputStream;
import java.io.DataOutputStream;
import java.io.IOException;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.cert.CertificateException;
import java.security.cert.X509Certificate;

import javax.net.ssl.SSLContext;
import javax.net.ssl.SSLParameters;
import javax.net.ssl.SSLSocket;
import javax.net.ssl.SSLSocketFactory;
import javax.net.ssl.TrustManager;
import javax.net.ssl.X509TrustManager;

// Mantiene una conexion propia con el servidor para avisar de mensajes nuevos.
// No depende de Qt: sigue funcionando con la app cerrada, en un proceso que solo
// contiene esto. No recibe mensajes, solo "hay algo nuevo de X".
//
// La CPU puede dormir mientras se espera: el paquete que llega la despierta, y a
// partir de ahi hold() la mantiene en marcha lo justo para avisar.
final class Watcher implements Runnable {
    private static final String TAG = "TemplarWatch";

    // Tipos de Protocol.hpp.
    private static final int WATCH = 46, WATCH_OK = 47, WATCH_ERR = 48, PING = 49, PONG = 50,
            WATCH_EVENT = 51;
    private static final int MAX_FRAME = 64 * 1024;

    private static final int CONNECT_TIMEOUT_MS = 15000;
    private static final int PONG_TIMEOUT_MS = 10000;
    private static final long[] RETRY_MS = {1000, 2000, 5000, 15000, 30000, 60000};

    private final Context context;
    private final PowerManager.WakeLock wakeLock;
    private final Object lock = new Object();

    private Thread thread;         // protegidos por lock
    private boolean stopped;
    private Socket socket;
    private boolean retryNow;
    private int attempt;

    private volatile boolean online;
    private volatile long lastReceived;

    final WatchConfig config;

    Watcher(Context context, WatchConfig config) {
        this.config = config;
        this.context = context.getApplicationContext();
        PowerManager pm = context.getSystemService(PowerManager.class);
        wakeLock = pm.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "Templar::Watcher");
        // Un solo temporizador: cada hold() alarga el anterior.
        wakeLock.setReferenceCounted(false);
    }

    void start() {
        synchronized (lock) {
            if (thread != null) return;
            thread = new Thread(this, "templar-watch");
            thread.start();
        }
    }

    void stop() {
        synchronized (lock) {
            stopped = true;
            closeSocket();
            lock.notifyAll();
        }
    }

    boolean isOnline() {
        return online;
    }

    // Comprueba que la conexion siga viva, o reintenta ya si no la hay. Lo llaman
    // la alarma periodica y los cambios de red.
    void poke() {
        hold(PONG_TIMEOUT_MS + 5000);
        if (!online) {
            synchronized (lock) {
                retryNow = true;
                attempt = 0;
                lock.notifyAll();
            }
            return;
        }
        final Socket current;
        synchronized (lock) {
            current = socket;
        }
        if (current == null) return;
        final long asked = SystemClock.elapsedRealtime();
        // Escribir puede bloquear si la red ha desaparecido: nunca en el hilo principal.
        new Thread(() -> {
            try {
                send(current, PING, new byte[0]);
                while (lastReceived < asked) {
                    if (SystemClock.elapsedRealtime() - asked > PONG_TIMEOUT_MS) {
                        throw new IOException("sin respuesta al ping");
                    }
                    Thread.sleep(200);
                }
            } catch (Exception e) {
                Log.i(TAG, "conexion muerta: " + e.getMessage());
                close(current);
            }
        }, "templar-ping").start();
    }

    private void hold(long ms) {
        wakeLock.acquire(ms);
    }

    @Override
    public void run() {
        while (true) {
            synchronized (lock) {
                if (stopped) return;
            }
            try {
                hold(CONNECT_TIMEOUT_MS + 5000);
                listen();
            } catch (Exception e) {
                Log.i(TAG, "desconectado: " + e);
            }
            setOnline(false);
            synchronized (lock) {
                closeSocket();
                long wait = RETRY_MS[Math.min(attempt++, RETRY_MS.length - 1)];
                long until = SystemClock.elapsedRealtime() + wait;
                // Con la CPU dormida esta espera se alarga; la alarma periodica
                // (ver ConnectionService) y la vuelta de la red la cortan.
                while (!stopped && !retryNow) {
                    long left = until - SystemClock.elapsedRealtime();
                    if (left <= 0) break;
                    try {
                        lock.wait(left);
                    } catch (InterruptedException e) {
                        break;
                    }
                }
                retryNow = false;
            }
        }
    }

    private void listen() throws Exception {
        Socket raw = new Socket();
        synchronized (lock) {
            if (stopped) return;
            socket = raw;
        }
        raw.connect(new InetSocketAddress(config.host, config.port), CONNECT_TIMEOUT_MS);
        raw.setKeepAlive(true);
        raw.setTcpNoDelay(true);
        raw.setSoTimeout(CONNECT_TIMEOUT_MS);

        SSLSocket tls = (SSLSocket) factory(config.pin)
                .createSocket(raw, config.host, config.port, true);
        if (config.pin.equals("CA")) {
            // Sin esto valdria el certificado de cualquier otro dominio.
            SSLParameters params = tls.getSSLParameters();
            params.setEndpointIdentificationAlgorithm("HTTPS");
            tls.setSSLParameters(params);
        }
        tls.startHandshake();
        synchronized (lock) {
            if (stopped) {
                close(tls);
                return;
            }
            socket = tls;
        }

        SharedPreferences prefs = WatchConfig.prefs(context);
        ByteArrayOutputStream body = new ByteArrayOutputStream();
        DataOutputStream out = new DataOutputStream(body);
        writeBlob(out, config.user.getBytes(StandardCharsets.UTF_8));
        writeBlob(out, config.token);
        out.writeLong(prefs.getLong("lastMessage", 0));
        out.writeLong(prefs.getLong("lastInvite", 0));
        send(tls, WATCH, body.toByteArray());

        DataInputStream in = new DataInputStream(tls.getInputStream());
        while (true) {
            int length = in.readInt();
            hold(5000);
            lastReceived = SystemClock.elapsedRealtime();
            if (length < 1 || length > MAX_FRAME) throw new IOException("frame invalido");
            int type = in.readUnsignedByte();
            byte[] payload = new byte[length - 1];
            in.readFully(payload);

            if (type == WATCH_OK) {
                tls.setSoTimeout(0);
                synchronized (lock) {
                    attempt = 0;
                }
                setOnline(true);
                Log.i(TAG, "escuchando");
            } else if (type == WATCH_ERR) {
                Log.w(TAG, "el servidor no reconoce el token");
                WatchConfig.deactivate(context);
                stop();
                // Sin configuracion, el servicio decide si aun hace falta.
                ConnectionService.start(context);
                return;
            } else if (type == WATCH_EVENT) {
                DataInputStream event = new DataInputStream(
                        new java.io.ByteArrayInputStream(payload));
                int kind = event.readUnsignedByte();
                long id = event.readLong();
                String key = readString(event);
                String title = readString(event);
                String sender = readString(event);
                Log.i(TAG, "aviso tipo " + kind + " id " + id);
                NotificationHelper.onEvent(context, kind, id, key, title, sender);
            }
        }
    }

    private void setOnline(boolean value) {
        if (online == value) return;
        online = value;
        ConnectionService.refreshNotification();
    }

    // Todos los envios pasan por aqui, desde dos hilos.
    private synchronized void send(Socket target, int type, byte[] payload) throws IOException {
        ByteArrayOutputStream frame = new ByteArrayOutputStream();
        DataOutputStream out = new DataOutputStream(frame);
        out.writeInt(payload.length + 1);
        out.writeByte(type);
        out.write(payload);
        target.getOutputStream().write(frame.toByteArray());
        target.getOutputStream().flush();
    }

    private static void writeBlob(DataOutputStream out, byte[] data) throws IOException {
        out.writeInt(data.length);
        out.write(data);
    }

    private static String readString(DataInputStream in) throws IOException {
        int length = in.readInt();
        if (length < 0 || length > in.available()) throw new IOException("aviso invalido");
        byte[] data = new byte[length];
        in.readFully(data);
        return new String(data, StandardCharsets.UTF_8);
    }

    private void closeSocket() {
        close(socket);
        socket = null;
    }

    // En otro hilo: cerrar un SSLSocket intenta despedirse, y eso es red.
    private static void close(final Socket target) {
        if (target == null) return;
        new Thread(() -> {
            try {
                target.close();
            } catch (IOException e) {
                // Ya estaba cerrado.
            }
        }, "templar-close").start();
    }

    // Con un autofirmado solo vale el que el usuario acepto en la app. Si cambia,
    // se falla sin enviar el token: decidir que hacer es cosa de la app.
    private static SSLSocketFactory factory(final String pin) throws Exception {
        if (pin.equals("CA")) return (SSLSocketFactory) SSLSocketFactory.getDefault();
        SSLContext ssl = SSLContext.getInstance("TLS");
        ssl.init(null, new TrustManager[]{new X509TrustManager() {
            @Override
            public void checkClientTrusted(X509Certificate[] chain, String authType)
                    throws CertificateException {
                throw new CertificateException();
            }

            @Override
            public void checkServerTrusted(X509Certificate[] chain, String authType)
                    throws CertificateException {
                StringBuilder hex = new StringBuilder();
                try {
                    byte[] digest = MessageDigest.getInstance("SHA-256")
                            .digest(chain[0].getEncoded());
                    for (byte b : digest) hex.append(String.format("%02x", b));
                } catch (Exception e) {
                    throw new CertificateException(e);
                }
                if (pin.isEmpty() || !hex.toString().equals(pin)) {
                    throw new CertificateException("certificado distinto al aceptado");
                }
            }

            @Override
            public X509Certificate[] getAcceptedIssuers() {
                return new X509Certificate[0];
            }
        }}, null);
        return ssl.getSocketFactory();
    }
}
