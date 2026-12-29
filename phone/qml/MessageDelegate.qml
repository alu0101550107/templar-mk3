import QtQuick
import QtQuick.Controls

// Una linea del chat, con aspecto de terminal de los de antes: la idea viene
// del chat cifrado de "El increible Hulk" (2008), donde Bruce Banner era
// Mr. Green y hablaba con Mr. Blue. Por eso lo propio va entero en verde y lo
// ajeno en azul (o los colores que se elijan en Ajustes), sin burbujas, y el
// texto ocupa todo el ancho.
Item {
    id: root

    required property int index
    required property int kind          // 0 sistema, 1 propio, 2 de otra persona
    required property string who
    required property string text
    required property string body
    required property double timestamp
    required property string replyToSender
    required property string replyToText
    required property string linkKind
    required property string linkTarget
    required property string linkLabel
    required property bool showHeader

    property bool highlighted: false    // coincidencia actual de la busqueda
    readonly property bool canReply: kind !== 0 && linkKind === ""
    readonly property color tint: kind === 1 ? theme.ownMessage
                                : kind === 2 ? theme.peerMessage : theme.systemMessage

    signal replyRequested()
    signal menuRequested()

    width: ListView.view ? ListView.view.width : 0
    height: column.height + (showHeader ? 14 : 4)

    Item {
        id: content
        width: parent.width
        height: parent.height

        Rectangle {
            anchors.fill: parent
            visible: root.highlighted
            color: Qt.alpha(theme.accent, 0.25)
        }

        // Sin hueco entre lineas seguidas de la misma persona.
        Rectangle {
            visible: root.kind !== 0
            y: root.showHeader ? 12 : 0
            width: 2
            height: parent.height - y
            color: Qt.alpha(root.tint, 0.6)
        }

        Column {
            id: column
            x: 12
            y: root.showHeader ? 12 : 2
            width: parent.width - 16
            spacing: 2

            Row {
                visible: root.showHeader && root.kind !== 0
                spacing: 8
                Text {
                    text: root.who + ">"
                    textFormat: Text.PlainText
                    width: Math.min(implicitWidth, column.width * 0.75)
                    elide: Text.ElideRight
                    font.family: theme.fontFamily
                    font.pixelSize: theme.smallSize
                    font.bold: true
                    color: root.tint
                }
                Text {
                    visible: root.timestamp > 0
                    text: Qt.formatDateTime(new Date(root.timestamp * 1000), "HH:mm")
                    font.family: theme.fontFamily
                    font.pixelSize: theme.smallSize
                    color: theme.systemMessage
                }
            }

            Row {
                visible: root.replyToText.length > 0
                spacing: 6
                Rectangle { width: 2; height: quote.height; color: theme.systemMessage }
                Text {
                    id: quote
                    width: column.width - 8
                    text: root.replyToSender + "> " + root.replyToText
                    textFormat: Text.PlainText
                    wrapMode: Text.Wrap
                    maximumLineCount: 2
                    elide: Text.ElideRight
                    font.family: theme.fontFamily
                    font.pixelSize: theme.smallSize
                    color: theme.systemMessage
                }
            }

            Text {
                visible: root.linkKind === ""
                width: column.width
                text: root.kind === 0 ? "-- " + root.body : root.body
                textFormat: Text.StyledText
                wrapMode: Text.Wrap
                font.family: theme.fontFamily
                font.pixelSize: root.kind === 0 ? theme.smallSize : theme.textSize
                lineHeight: 1.15
                color: root.tint
                linkColor: root.tint
                onLinkActivated: (link) => {
                    if (/^https?:\/\//i.test(link)) Qt.openUrlExternally(link)
                }
            }

            TemplarButton {
                visible: root.linkKind !== ""
                width: Math.min(implicitWidth, column.width)
                text: root.linkLabel
                tint: root.tint
                onClicked: {
                    if (root.linkKind === "download") controller.startBlobDownload(root.linkTarget)
                    else controller.openSelfFile(root.linkTarget)
                }
            }
        }

        Text {
            text: "↩"
            x: -28
            anchors.verticalCenter: parent.verticalCenter
            font.family: theme.fontFamily
            font.pixelSize: 20
            color: theme.accent
            opacity: Math.max(0, Math.min(1, content.x / 48))
        }

        Behavior on x {
            enabled: !drag.active
            NumberAnimation { duration: 150; easing.type: Easing.OutQuad }
        }

        // Deslizar a la derecha para responder; siempre vuelve a su sitio.
        DragHandler {
            id: drag
            target: content
            enabled: root.canReply
            yAxis.enabled: false
            xAxis.minimum: 0
            xAxis.maximum: 72
            onActiveChanged: {
                if (active) return
                if (content.x > 48) root.replyRequested()
                content.x = 0
            }
        }

        TapHandler {
            acceptedButtons: Qt.LeftButton
            onLongPressed: root.menuRequested()
        }
        TapHandler {
            acceptedButtons: Qt.RightButton
            onTapped: root.menuRequested()
        }
    }
}
