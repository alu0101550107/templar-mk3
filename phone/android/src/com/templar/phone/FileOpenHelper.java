package com.templar.phone;

import android.app.Activity;
import android.content.Intent;
import android.net.Uri;
import android.webkit.MimeTypeMap;

import androidx.core.content.FileProvider;

import java.io.File;
import java.util.Locale;

// Abre un archivo local (adjuntado en el chat CONTIGO MISMO, ver
// ClientController::openSelfFile) con la app del sistema que corresponda a
// su tipo (visor de PDF, galeria, etc.) -- mismo mecanismo de FileProvider
// que CameraHelper.java usa para entregarle una foto a la app de camara,
// pero al reves: aqui es TEMPLAR quien le pasa un archivo propio a OTRA
// app, asi que hace falta FLAG_GRANT_READ_URI_PERMISSION en vez de
// _WRITE_.
public class FileOpenHelper {
    //
    // ref es una ruta propia o el content:// que dio MediaStoreHelper. Devuelve
    // false si el archivo ya no existe o ninguna app sabe abrirlo.
    public static boolean openFile(Activity activity, String authority, String ref) {
        try {
            Uri uri;
            String mime;
            if (ref.startsWith("content://")) {
                uri = Uri.parse(ref);
                activity.getContentResolver().openFileDescriptor(uri, "r").close();
                mime = activity.getContentResolver().getType(uri);
            } else {
                File file = new File(ref);
                if (!file.exists()) return false;
                uri = FileProvider.getUriForFile(activity, authority, file);
                // Por el ultimo punto: getFileExtensionFromUrl devuelve vacio
                // si el nombre lleva espacios o tildes.
                String ext = ref.substring(ref.lastIndexOf('.') + 1).toLowerCase(Locale.ROOT);
                mime = MimeTypeMap.getSingleton().getMimeTypeFromExtension(ext);
            }
            if (mime == null) mime = "*/*";

            Intent intent = new Intent(Intent.ACTION_VIEW);
            intent.setDataAndType(uri, mime);
            intent.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION);
            intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
            activity.startActivity(intent);
            return true;
        } catch (Exception e) {
            return false;
        }
    }
}
