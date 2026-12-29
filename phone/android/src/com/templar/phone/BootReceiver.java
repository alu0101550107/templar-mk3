package com.templar.phone;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;

// Vuelve a poner en marcha los avisos tras reiniciar el movil o actualizar la app.
public class BootReceiver extends BroadcastReceiver {
    @Override
    public void onReceive(Context context, Intent intent) {
        if (WatchConfig.load(context) != null) ConnectionService.start(context);
    }
}
