import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Equivalente movil de MainWindow::onAddMemberClicked en el escritorio
// (QInputDialog::getText ahi, un solo TextField aqui). `groupKey` lo fija
// ChatPage.qml justo antes de abrir el dialogo -- no valida contra el
// servidor que el usuario exista ni que ya sea miembro, igual que el
// escritorio: el error real (si lo hay) llega como GroupErr.
Dialog {
    id: dialog
    property string groupKey: ""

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
        text: qsTr("Anadir miembro")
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
            onClicked: dialog.reject()
        }
        TemplarButton {
            text: qsTr("Invitar")
            Layout.fillWidth: true
            Layout.margins: 8
            onClicked: dialog.accept()
        }
    }

    onOpened: {
        usernameField.text = ""
        usernameField.forceActiveFocus()
    }

    onAccepted: {
        var name = usernameField.text.trim()
        if (name.length > 0) controller.inviteToGroup(groupKey, name)
    }

    ColumnLayout {
        width: dialog.availableWidth

        TemplarTextField {
            id: usernameField
            inputMethodHints: Qt.ImhNoAutoUppercase | Qt.ImhNoPredictiveText
            placeholderText: qsTr("Usuario a invitar")
            Layout.fillWidth: true
            onAccepted: dialog.accept()
        }
    }
}
