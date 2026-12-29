import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Equivalente movil de newChatPeerEdit_/newChatButton_ en el cliente de
// escritorio (client/src/MainWindow.cpp::onNewChatClicked): solo pide un
// nombre de usuario y lo anade a la lista, sin validar contra el servidor
// que exista -- la comprobacion real llega al mandar el primer mensaje.
Dialog {
    id: dialog
    modal: true
    anchors.centerIn: parent
    width: Math.min(parent ? parent.width - 32 : 300, 420)

    background: Rectangle {
        color: theme.background
        border.color: theme.accent
        border.width: 1
    }

    header: Label {
        text: qsTr("Nuevo chat")
        color: theme.accent
        font.bold: true
        font.family: theme.fontFamily
        padding: 12
    }

    footer: RowLayout {
        width: dialog.width
        spacing: 8

        TemplarButton {
            text: qsTr("Cancelar")
            Layout.fillWidth: true
            Layout.margins: 8
            onClicked: {
                controller.debugLog("NewChatDialog: Cancelar pulsado")
                dialog.reject()
            }
        }
        TemplarButton {
            text: qsTr("Crear")
            Layout.fillWidth: true
            Layout.margins: 8
            onClicked: {
                controller.debugLog("NewChatDialog: Crear pulsado, usernameField.text='" +
                                     usernameField.text + "' (len=" + usernameField.text.length + ")")
                dialog.accept()
            }
        }
    }

    onOpened: {
        controller.debugLog("NewChatDialog: abierto")
        usernameField.text = ""
        // Pedir el foco EN el propio onOpened, mientras el Popup todavia
        // esta terminando de activarse como ventana, ha dejado el dialogo
        // entero sin aparecer en al menos un dispositivo real (Samsung
        // Galaxy S26 Ultra, reportado: "Nuevo chat" -- que hace esto --
        // nunca llega a abrirse, mientras que "Nuevo grupo" -- misma
        // estructura de Dialog pero SIN esta llamada -- si funciona).
        // Retrasarlo un poco deja que el dialogo termine de activarse antes
        // de pedir foco + teclado.
        focusTimer.start()
    }

    Timer {
        id: focusTimer
        interval: 100
        onTriggered: {
            usernameField.forceActiveFocus()
            Qt.inputMethod.show()
        }
    }

    onAccepted: {
        var name = usernameField.text.trim()
        controller.debugLog("NewChatDialog: onAccepted, name='" + name + "' (len=" + name.length + ")")
        if (name.length > 0) controller.startChat(name)
    }

    ColumnLayout {
        width: dialog.availableWidth

        TemplarTextField {
            id: usernameField
            inputMethodHints: Qt.ImhNoAutoUppercase | Qt.ImhNoPredictiveText
            placeholderText: qsTr("Usuario")
            Layout.fillWidth: true
            onAccepted: dialog.accept()
            onTextChanged: controller.debugLog(
                "NewChatDialog: usernameField.text ahora='" + text + "' (len=" + text.length + ")")
        }
    }
}
