import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Pregunta con dos salidas. Tocar fuera o "atras" equivale a cancelar.
Dialog {
    id: dialog
    property string message: ""
    property string detail: ""       // p.ej. una huella, en letra pequena
    property string confirmText: ""
    property color tint: theme.accent

    modal: true
    anchors.centerIn: parent
    width: Math.min(parent ? parent.width - 32 : 360, 420)

    background: Rectangle {
        color: theme.background
        border.color: dialog.tint
        border.width: 1
    }

    header: Label {
        text: dialog.title
        color: dialog.tint
        font.bold: true
        wrapMode: Text.WordWrap
        padding: 12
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
            text: dialog.confirmText
            tint: dialog.tint
            Layout.fillWidth: true
            Layout.leftMargin: 12
            Layout.rightMargin: 12
            Layout.bottomMargin: 12
            onClicked: dialog.accept()
        }
    }

    contentItem: ColumnLayout {
        spacing: 12
        Label {
            text: dialog.message
            textFormat: Text.PlainText
            color: theme.foreground
            wrapMode: Text.WordWrap
            Layout.fillWidth: true
        }
        Label {
            text: dialog.detail
            visible: text.length > 0
            textFormat: Text.PlainText
            color: dialog.tint
            font.pixelSize: theme.smallSize
            wrapMode: Text.WordWrap
            Layout.fillWidth: true
        }
    }
}
