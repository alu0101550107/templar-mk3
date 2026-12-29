import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Equivalente movil de newChatPeerEdit_/newChatButton_ en el cliente de
// escritorio (client/src/MainWindow.cpp::onNewChatClicked). Se queda abierto
// hasta que el servidor confirma que el usuario existe; si no, lo dice aqui y
// deja corregir el nombre.
Dialog {
    id: dialog
    property bool checking: false

    function submit() {
        var name = usernameField.text.trim()
        controller.debugLog("NewChatDialog: submit, name='" + name + "' (len=" + name.length + ")")
        if (name.length === 0 || checking) return
        errorLabel.text = ""
        checking = true
        controller.startChat(name)
    }

    Connections {
        target: controller
        enabled: dialog.visible
        function onOpenConversationRequested() { dialog.close() }
        function onStartChatFailed(reason) {
            dialog.checking = false
            errorLabel.text = reason
            usernameField.forceActiveFocus()
            usernameField.selectAll()
        }
        function onOnlineChanged() { dialog.checking = false }
    }
    modal: true
    parent: Overlay.overlay
    x: parent ? (parent.width - width) / 2 : 0
    // Centrado en lo que deja libre el teclado.
    y: parent ? Math.max(ApplicationWindow.window ? ApplicationWindow.window.safeTop : 0,
                         (parent.height - height - (ApplicationWindow.window ? ApplicationWindow.window.safeBottom : 0)) / 2) : 0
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
            text: dialog.checking ? qsTr("Buscando...") : qsTr("Crear")
            enabled: !dialog.checking && usernameField.text.trim().length > 0
            Layout.fillWidth: true
            Layout.margins: 8
            onClicked: {
                dialog.submit()
            }
        }
    }

    onOpened: {
        controller.debugLog("NewChatDialog: abierto")
        usernameField.text = ""
        errorLabel.text = ""
        checking = false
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

    ColumnLayout {
        width: dialog.availableWidth

        TemplarTextField {
            id: usernameField
            inputMethodHints: Qt.ImhNoAutoUppercase | Qt.ImhNoPredictiveText
            placeholderText: qsTr("Usuario")
            Layout.fillWidth: true
            onAccepted: dialog.submit()
            onTextChanged: controller.debugLog(
                "NewChatDialog: usernameField.text ahora='" + text + "' (len=" + text.length + ")")
        }
        Label {
            id: errorLabel
            visible: text.length > 0
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            color: "#ff6b6b"
            Layout.fillWidth: true
        }
    }
}
