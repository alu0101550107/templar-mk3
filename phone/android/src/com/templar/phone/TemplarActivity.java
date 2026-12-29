package com.templar.phone;

import android.content.Intent;

// Subclase minima de QtActivity, solo para poder interceptar
// onActivityResult -- QtActivityBase (la clase real detras de QtActivity)
// no expone ningun punto de extension para registrar oyentes de resultado
// de actividad. No cambia nada del comportamiento normal de Qt: deja que
// QtActivity procese el resultado primero (super.onActivityResult) y
// simplemente reenvia el aviso a CameraHelper despues.
public class TemplarActivity extends org.qtproject.qt.android.bindings.QtActivity {
    // Antes de super.onCreate() (que dispara el primer onStart() de esta
    // misma Activity un poco despues): AppStateTracker cuenta arranques y
    // paradas desde 0, asi que si se registrase mas tarde -- p.ej. desde
    // ClientController en C++, que corre en un hilo nativo aparte con
    // orden incierto respecto al ciclo de vida de la Activity -- se
    // perderia ese primer onStart y el contador quedaria descuadrado en
    // -1 el resto de la sesion. Registrado aqui, siempre correcto.
    @Override
    public void onCreate(android.os.Bundle savedInstanceState) {
        AppStateTracker.register(getApplication());
        alive = true;
        // Al recrearse por el sistema llega el mismo Intent de la primera vez.
        if (savedInstanceState == null) takeConversation(getIntent());
        super.onCreate(savedInstanceState);
        drawBehindSystemBars();
        makeRoomForKeyboard();
    }

    // El teclado se cuenta como margen inferior de la ventana: Qt lo recibe en
    // SafeArea y cada pantalla aparta lo suyo (safeBottom en Main.qml), sin que la
    // barra de arriba se mueva. Va con adjustResize en el manifiesto: sin eso, Qt
    // pide a Android que desplace la ventana entera. Encoger la vista no sirve, Qt
    // mantiene su ventana a pantalla completa.
    private void makeRoomForKeyboard() {
        androidx.core.view.ViewCompat.setOnApplyWindowInsetsListener(
                findViewById(android.R.id.content), (view, insets) -> {
            int system = androidx.core.view.WindowInsetsCompat.Type.systemBars();
            int keyboard = insets.getInsets(
                    androidx.core.view.WindowInsetsCompat.Type.ime()).bottom;
            androidx.core.graphics.Insets bars = insets.getInsets(system);
            if (keyboard <= bars.bottom) return insets;
            return new androidx.core.view.WindowInsetsCompat.Builder(insets)
                    .setInsets(system, androidx.core.graphics.Insets.of(
                            bars.left, bars.top, bars.right, keyboard))
                    .build();
        });
    }

    // La app pinta tambien detras de las barras del sistema (ver Main.qml). Qt lo
    // pide solo hasta Android 15: del 16 en adelante cree que viene activado, y
    // eso solo es cierto con targetSdk 35 o mas. Sin esto, alli la ventana se
    // queda desplazada hacia abajo.
    private void drawBehindSystemBars() {
        android.view.Window window = getWindow();
        androidx.core.view.WindowCompat.setDecorFitsSystemWindows(window, false);
        window.setStatusBarColor(android.graphics.Color.TRANSPARENT);
        window.setNavigationBarColor(android.graphics.Color.TRANSPARENT);
        // El fondo es oscuro: con el movil en modo claro, los iconos saldrian
        // negros sobre negro.
        androidx.core.view.WindowInsetsControllerCompat bars =
                androidx.core.view.WindowCompat.getInsetsController(window, window.getDecorView());
        bars.setAppearanceLightStatusBars(false);
        bars.setAppearanceLightNavigationBars(false);
    }

    @Override
    protected void onResume() {
        super.onResume();
        drawBehindSystemBars();
    }

    private static volatile boolean alive;
    private static String requestedConversation;

    static boolean isAlive() {
        return alive;
    }

    private static synchronized void takeConversation(Intent intent) {
        String key = intent == null ? null
                : intent.getStringExtra(NotificationHelper.EXTRA_CONVERSATION);
        if (key != null) requestedConversation = key;
    }

    // Chat del aviso que se ha pulsado, o null. Lo recoge ClientController cuando
    // ya puede abrirlo, que puede ser despues de iniciar sesion.
    public static synchronized String popRequestedConversation() {
        String key = requestedConversation;
        requestedConversation = null;
        return key;
    }

    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        takeConversation(intent);
        AppStateTracker.notifyForeground();
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        CameraHelper.onActivityResult(requestCode, resultCode);
    }

    // Sin esto: al deslizar la app fuera de recientes, super.onDestroy()
    // (QtActivityBase -> QtNative.terminateQtNativeApplication, sincrono en
    // el hilo principal) se ha visto colgado 20+ segundos en dispositivos
    // reales -- confirmado con el volcado de dropbox del ANR, dos veces
    // (la primera se penso arreglada con ConnectionService.onTaskRemoved(),
    // pero ese aviso llega al MISMO hilo principal y nunca se procesa si ya
    // esta atascado aqui esperando el semaforo de Qt).
    //
    // isFinishing() distingue esto de un onDestroy() por cambio de
    // configuracion (rotacion, etc.), donde la Activity se recrea al
    // instante y matar el proceso seria catastrofico -- solo es true
    // cuando de verdad se esta cerrando para siempre (finish() explicito,
    // o el sistema destruyendo la tarea al deslizarla). En ese caso no
    // hace falta un apagado ordenado de Qt: LocalStore hace commit de cada
    // mensaje al vuelo, no hay nada que perder.
    @Override
    protected void onDestroy() {
        if (isFinishing()) {
            ConnectionService.prepareForKill(this);
            android.os.Process.killProcess(android.os.Process.myPid());
            return;
        }
        super.onDestroy();
    }
}
