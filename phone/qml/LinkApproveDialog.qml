import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// En un dispositivo que ya esta dentro: pide el codigo del nuevo.
Dialog {
    id: dialog
    property int requestId: 0
    property string deviceName: ""

    modal: true
    // Arriba, para que el teclado no tape el campo.
    x: parent ? (parent.width - width) / 2 : 0
    y: parent ? parent.height * 0.1 : 0
    width: Math.min(parent ? parent.width - 32 : 360, 420)
    // Hay que decidir: ni tocar fuera ni "atras".
    closePolicy: Popup.NoAutoClose

    onOpened: {
        codeField.text = ""
        wrongLabel.visible = false
        codeField.forceActiveFocus()
    }

    background: Rectangle {
        color: theme.background
        border.color: theme.accent
        border.width: 1
    }

    header: Label {
        text: qsTr("Vincular un dispositivo")
        color: theme.accent
        font.bold: true
        wrapMode: Text.WordWrap
        padding: 12
    }

    contentItem: ColumnLayout {
        spacing: 12
        Label {
            text: qsTr("Alguien con tu contraseña quiere entrar en tu cuenta desde un dispositivo nuevo (%1). Si eres tu, escribe el codigo que enseña. Si no, rechazalo y cambia de contraseña.").arg(dialog.deviceName)
            textFormat: Text.PlainText
            color: theme.foreground
            wrapMode: Text.WordWrap
            Layout.fillWidth: true
        }
        TemplarTextField {
            id: codeField
            placeholderText: "XXXX-XXXX-XXXX"
            inputMethodHints: Qt.ImhUppercaseOnly | Qt.ImhNoPredictiveText | Qt.ImhNoAutoUppercase
            Layout.fillWidth: true
            onTextEdited: wrongLabel.visible = false
            onAccepted: approveButton.clicked()
        }
        Label {
            id: wrongLabel
            visible: false
            text: qsTr("Ese no es el codigo que enseña el otro dispositivo.")
            color: "#ff6b6b"
            wrapMode: Text.WordWrap
            Layout.fillWidth: true
        }
    }

    footer: ColumnLayout {
        spacing: 8
        TemplarButton {
            id: approveButton
            text: qsTr("Vincular")
            enabled: codeField.text.length > 0
            Layout.fillWidth: true
            Layout.leftMargin: 12
            Layout.rightMargin: 12
            onClicked: {
                if (!controller.approveLink(dialog.requestId, codeField.text)) wrongLabel.visible = true
            }
        }
        TemplarButton {
            text: qsTr("Rechazar")
            tint: "#ff6b6b"
            Layout.fillWidth: true
            Layout.leftMargin: 12
            Layout.rightMargin: 12
            Layout.bottomMargin: 12
            onClicked: controller.rejectLink(dialog.requestId)
        }
    }
}
