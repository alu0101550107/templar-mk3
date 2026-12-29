import QtQuick
import QtQuick.Layouts

// Avisos comunes a la lista y al chat: conexion perdida y ultimo error.
ColumnLayout {
    spacing: 0
    // Un layout dentro de otro se estira por defecto, tambien estando vacio.
    Layout.fillHeight: false
    visible: controller.errorText.length > 0 || (controller.loggedIn && !controller.online)

    TemplarBanner {
        Layout.fillWidth: true
        visible: controller.loggedIn && !controller.online
        tint: "#ffb347"
        text: qsTr("SIN CONEXION. Reconectando... (toca para reintentar ya)")
        onClicked: controller.retryConnection()
    }
    TemplarBanner {
        Layout.fillWidth: true
        visible: controller.errorText.length > 0
        tint: "#ff6b6b"
        text: controller.errorText + "  [x]"
        onClicked: controller.clearError()
    }
}
