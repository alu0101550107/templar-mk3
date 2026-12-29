import QtQuick
import QtQuick.Controls

// Franja de aviso a todo el ancho (sin conexion, errores). Se pulsa entera.
Rectangle {
    id: banner
    property alias text: label.text
    property color tint: theme.accent
    signal clicked()

    implicitHeight: visible ? Math.max(40, label.implicitHeight + 16) : 0
    color: Qt.alpha(tint, 0.15)

    Rectangle { width: 3; height: parent.height; color: banner.tint }

    Label {
        id: label
        anchors.verticalCenter: parent.verticalCenter
        x: 12
        width: parent.width - 24
        wrapMode: Text.WordWrap
        textFormat: Text.PlainText
        color: banner.tint
        font.pixelSize: theme.smallSize
    }

    TapHandler { onTapped: banner.clicked() }
}
