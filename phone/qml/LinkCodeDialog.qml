import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// En el dispositivo nuevo: el codigo que hay que escribir en uno que ya se use.
// Abierto mientras controller.linkCode no este vacio.
Dialog {
    id: dialog
    modal: true
    anchors.centerIn: parent
    width: Math.min(parent ? parent.width - 32 : 360, 420)
    closePolicy: Popup.CloseOnEscape
    onRejected: controller.cancelLinking()

    background: Rectangle {
        color: theme.background
        border.color: theme.accent
        border.width: 1
    }

    header: Label {
        text: qsTr("Vincular este dispositivo")
        color: theme.accent
        font.bold: true
        wrapMode: Text.WordWrap
        padding: 12
    }

    contentItem: ColumnLayout {
        spacing: 12
        Label {
            text: qsTr("La contraseña es correcta, pero este dispositivo es nuevo en tu cuenta. Abre Templar en otro que ya uses y escribe alli este codigo:")
            color: theme.foreground
            wrapMode: Text.WordWrap
            Layout.fillWidth: true
        }
        Label {
            text: controller.linkCode
            color: theme.accent
            font.bold: true
            font.pixelSize: theme.uiSize * 2
            fontSizeMode: Text.HorizontalFit
            minimumPixelSize: 14
            horizontalAlignment: Text.AlignHCenter
            Layout.fillWidth: true
            Layout.topMargin: 8
            Layout.bottomMargin: 8
        }
        Label {
            text: "> " + (controller.linkDevicesOnline > 0
                ? qsTr("Esperando a que lo apruebes...")
                : qsTr("Ahora mismo no tienes ninguno conectado: abrelo y te lo pedira."))
            color: theme.accent
            wrapMode: Text.WordWrap
            Layout.fillWidth: true
        }
        Label {
            text: qsTr("No se lo digas a nadie: con el se entra en tu cuenta.")
            color: theme.systemMessage
            font.pixelSize: theme.smallSize
            wrapMode: Text.WordWrap
            Layout.fillWidth: true
        }
    }

    footer: ColumnLayout {
        spacing: 8
        TemplarButton {
            text: qsTr("Cancelar")
            Layout.fillWidth: true
            Layout.leftMargin: 12
            Layout.rightMargin: 12
            onClicked: dialog.reject()
        }
        TemplarButton {
            text: qsTr("He perdido los demas")
            tint: "#ff6b6b"
            Layout.fillWidth: true
            Layout.leftMargin: 12
            Layout.rightMargin: 12
            Layout.bottomMargin: 12
            onClicked: lostDialog.open()
        }
    }

    ConfirmDialog {
        id: lostDialog
        parent: Overlay.overlay
        title: qsTr("He perdido los demas")
        message: qsTr("Tu cuenta empezara con claves nuevas en este dispositivo. Los demas quedaran desvinculados, los mensajes que no hayas leido se perderan y a tus contactos les saldra un aviso de que tus claves han cambiado.")
        confirmText: qsTr("Empezar de cero")
        tint: "#ff6b6b"
        onAccepted: controller.resetAccountKeys()
    }
}
