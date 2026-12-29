import QtQuick
import QtQuick.Controls

Menu {
    id: menu
    implicitWidth: 240
    padding: 1

    background: Rectangle {
        color: theme.background
        border.color: theme.accent
        border.width: 1
    }

    delegate: MenuItem {
        id: item
        implicitHeight: visible ? 48 : 0
        contentItem: Text {
            text: "> " + item.text
            font.family: theme.fontFamily
            font.pixelSize: theme.uiSize
            color: !item.enabled ? theme.systemMessage
                 : item.down || item.highlighted ? theme.background : theme.accent
            verticalAlignment: Text.AlignVCenter
            leftPadding: 8
            elide: Text.ElideRight
        }
        background: Rectangle {
            color: item.enabled && (item.down || item.highlighted) ? theme.accent : "transparent"
        }
    }
}
