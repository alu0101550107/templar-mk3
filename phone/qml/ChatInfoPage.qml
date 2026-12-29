import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Ficha de un chat, a la que se llega tocando su nombre: todo lo que se ha
// compartido en el, en tres apartados. Mismo aspecto de terminal que el chat:
// lo propio en verde y lo ajeno en azul.
Page {
    id: page
    property string peerName: "?"
    property string peerKey: ""
    property bool isGroup: false

    property var links: []
    property var media: []
    property var documents: []

    function refresh() {
        links = controller.chatLinks(peerKey)
        var all = controller.chatAttachments(peerKey)
        media = all.filter((a) => a.media)
        documents = all.filter((a) => !a.media)
    }

    function tintOf(own) { return own ? theme.ownMessage : theme.peerMessage }
    function stamp(item) {
        var when = item.timestamp > 0
            ? " · " + Qt.formatDateTime(new Date(item.timestamp * 1000), "dd/MM/yy HH:mm") : ""
        return item.who + when
    }

    Component.onCompleted: {
        refresh()
        // Se abre por el primer apartado que tenga algo.
        sections.setCurrentIndex(links.length > 0 ? 0 : media.length > 0 ? 1
                                                      : documents.length > 0 ? 2 : 0)
    }

    Connections {
        target: controller
        function onAttachmentsChanged(key) { if (key === page.peerKey) page.refresh() }
    }
    // Un enlace que llega con la ficha abierta.
    Connections {
        target: controller.history
        function onRowsInserted() { page.links = controller.chatLinks(page.peerKey) }
    }

    background: null
    TemplarBackground {
        anchors.fill: parent
        logoOpacity: 0.07
    }

    header: TemplarToolBar {
        RowLayout {
            anchors.fill: parent
            anchors.leftMargin: 4
            anchors.rightMargin: 4
            spacing: 0

            TemplarButton {
                text: "←"
                font.pixelSize: 22
                flat: true
                onClicked: page.StackView.view.pop()
            }
            ColumnLayout {
                Layout.fillWidth: true
                Layout.leftMargin: 4
                spacing: 0
                Label {
                    text: page.peerName
                    textFormat: Text.PlainText
                    font.bold: true
                    color: theme.peerMessage
                    elide: Text.ElideRight
                    Layout.fillWidth: true
                }
                Label {
                    text: qsTr("ARCHIVO DEL CANAL")
                    font.pixelSize: theme.smallSize
                    color: theme.systemMessage
                    elide: Text.ElideRight
                    Layout.fillWidth: true
                }
            }
        }
    }

    TemplarMenu {
        id: linkMenu
        property string url: ""
        Action {
            text: qsTr("Copiar")
            onTriggered: controller.copyText(linkMenu.url)
        }
    }

    component Empty: Label {
        width: parent ? parent.width : 0
        topPadding: 32
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.WordWrap
        color: theme.systemMessage
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.bottomMargin: page.ApplicationWindow.window ? page.ApplicationWindow.window.safeBottom : 0
        spacing: 0

        TemplarStatus { Layout.fillWidth: true }

        // Pestanas: la activa, en negativo.
        RowLayout {
            Layout.fillWidth: true
            spacing: 0
            Repeater {
                model: [
                    { name: qsTr("LINKS"), count: page.links.length },
                    { name: qsTr("MEDIA"), count: page.media.length },
                    { name: qsTr("DOCS"), count: page.documents.length }
                ]
                delegate: AbstractButton {
                    id: tab
                    required property var modelData
                    required property int index
                    readonly property bool current: sections.currentIndex === index
                    Layout.fillWidth: true
                    Layout.preferredWidth: 1
                    implicitHeight: 48
                    focusPolicy: Qt.NoFocus
                    onClicked: sections.currentIndex = index
                    contentItem: Text {
                        text: tab.modelData.name + " " + tab.modelData.count
                        font.family: theme.fontFamily
                        font.pixelSize: theme.uiSize
                        font.bold: tab.current
                        color: tab.current ? theme.background : theme.accent
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                        elide: Text.ElideRight
                    }
                    background: Rectangle {
                        color: tab.current ? theme.accent
                             : tab.down ? Qt.alpha(theme.accent, 0.25) : "transparent"
                    }
                }
            }
        }
        Rectangle { Layout.fillWidth: true; height: 1; color: theme.accent }

        SwipeView {
            id: sections
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true

            ListView {
                clip: true
                model: page.links
                header: Empty {
                    visible: page.links.length === 0
                    height: visible ? implicitHeight : 0
                    text: qsTr("-- nadie ha compartido enlaces")
                }
                delegate: AbstractButton {
                    id: link
                    required property var modelData
                    width: ListView.view.width
                    height: Math.max(56, linkColumn.implicitHeight + 20)
                    focusPolicy: Qt.NoFocus
                    onClicked: Qt.openUrlExternally(modelData.url)
                    onPressAndHold: {
                        linkMenu.url = modelData.url
                        linkMenu.popup()
                    }
                    background: Rectangle {
                        color: link.down ? Qt.alpha(theme.accent, 0.2) : "transparent"
                        Rectangle {
                            anchors.bottom: parent.bottom
                            width: parent.width
                            height: 1
                            color: "#222222"
                        }
                    }
                    contentItem: Item {
                        Column {
                            id: linkColumn
                            x: 12
                            anchors.verticalCenter: parent.verticalCenter
                            width: parent.width - 24
                            spacing: 2
                            Text {
                                width: parent.width
                                // Entera, no solo el titulo: que se vea adonde lleva.
                                text: link.modelData.url
                                textFormat: Text.PlainText
                                wrapMode: Text.WrapAnywhere
                                maximumLineCount: 3
                                elide: Text.ElideRight
                                font.family: theme.fontFamily
                                font.pixelSize: theme.uiSize
                                color: page.tintOf(link.modelData.own)
                            }
                            Text {
                                width: parent.width
                                text: page.stamp(link.modelData)
                                textFormat: Text.PlainText
                                elide: Text.ElideRight
                                font.family: theme.fontFamily
                                font.pixelSize: theme.smallSize
                                color: theme.systemMessage
                            }
                        }
                    }
                }
            }

            GridView {
                id: grid
                clip: true
                cellWidth: Math.floor(width / Math.max(3, Math.floor(width / 160)))
                cellHeight: cellWidth
                model: page.media
                header: Empty {
                    visible: page.media.length === 0
                    height: visible ? implicitHeight : 0
                    text: qsTr("-- ni fotos ni videos")
                }
                delegate: AbstractButton {
                    id: tile
                    required property var modelData
                    readonly property color tint: page.tintOf(modelData.own)
                    width: grid.cellWidth
                    height: grid.cellHeight
                    focusPolicy: Qt.NoFocus
                    onClicked: controller.openAttachment(modelData.id)
                    Accessible.name: modelData.name
                    background: Rectangle {
                        anchors.fill: parent
                        anchors.margins: 2
                        color: tile.down ? Qt.alpha(tile.tint, 0.3) : "#0a0a0a"
                        border.width: 1
                        border.color: Qt.alpha(tile.tint, 0.6)
                    }
                    contentItem: Item {
                        Image {
                            id: thumb
                            anchors.fill: parent
                            anchors.margins: 3
                            source: controller.attachmentThumbnail(tile.modelData.id)
                            asynchronous: true
                            fillMode: Image.PreserveAspectCrop
                            opacity: tile.down ? 0.6 : 1
                        }
                        // Sin miniatura: aun sin descargar, o es un video.
                        Column {
                            visible: thumb.status !== Image.Ready
                            anchors.centerIn: parent
                            width: parent.width - 16
                            spacing: 4
                            Text {
                                width: parent.width
                                horizontalAlignment: Text.AlignHCenter
                                text: (tile.modelData.local ? "▶ " : "↓ ") + tile.modelData.ext
                                textFormat: Text.PlainText
                                font.family: theme.fontFamily
                                font.pixelSize: theme.uiSize
                                font.bold: true
                                color: tile.tint
                            }
                            Text {
                                width: parent.width
                                horizontalAlignment: Text.AlignHCenter
                                text: tile.modelData.size
                                elide: Text.ElideRight
                                font.family: theme.fontFamily
                                font.pixelSize: theme.smallSize
                                color: theme.systemMessage
                            }
                        }
                        Rectangle {
                            visible: thumb.status === Image.Ready && !tile.modelData.local
                            anchors.right: parent.right
                            anchors.bottom: parent.bottom
                            anchors.margins: 3
                            width: 24
                            height: 24
                            color: "#c0000000"
                            Text {
                                anchors.centerIn: parent
                                text: "↓"
                                font.family: theme.fontFamily
                                font.pixelSize: theme.uiSize
                                color: tile.tint
                            }
                        }
                    }
                }
            }

            ListView {
                clip: true
                model: page.documents
                header: Empty {
                    visible: page.documents.length === 0
                    height: visible ? implicitHeight : 0
                    text: qsTr("-- ningun documento")
                }
                delegate: AbstractButton {
                    id: doc
                    required property var modelData
                    readonly property color tint: page.tintOf(modelData.own)
                    width: ListView.view.width
                    height: Math.max(64, docRow.implicitHeight + 20)
                    focusPolicy: Qt.NoFocus
                    onClicked: controller.openAttachment(modelData.id)
                    background: Rectangle {
                        color: doc.down ? Qt.alpha(theme.accent, 0.2) : "transparent"
                        Rectangle {
                            anchors.bottom: parent.bottom
                            width: parent.width
                            height: 1
                            color: "#222222"
                        }
                    }
                    contentItem: Item {
                        RowLayout {
                            id: docRow
                            anchors.verticalCenter: parent.verticalCenter
                            x: 12
                            width: parent.width - 24
                            spacing: 12
                            Rectangle {
                                implicitWidth: Math.max(48, extension.implicitWidth + 12)
                                implicitHeight: 40
                                color: "transparent"
                                border.width: 1
                                border.color: doc.tint
                                Text {
                                    id: extension
                                    anchors.centerIn: parent
                                    text: doc.modelData.ext || "?"
                                    textFormat: Text.PlainText
                                    font.family: theme.fontFamily
                                    font.pixelSize: theme.smallSize
                                    font.bold: true
                                    color: doc.tint
                                }
                            }
                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 2
                                Text {
                                    Layout.fillWidth: true
                                    text: doc.modelData.name
                                    textFormat: Text.PlainText
                                    elide: Text.ElideMiddle
                                    font.family: theme.fontFamily
                                    font.pixelSize: theme.uiSize
                                    color: doc.tint
                                }
                                Text {
                                    Layout.fillWidth: true
                                    text: doc.modelData.size + " · " + page.stamp(doc.modelData)
                                    textFormat: Text.PlainText
                                    elide: Text.ElideRight
                                    font.family: theme.fontFamily
                                    font.pixelSize: theme.smallSize
                                    color: theme.systemMessage
                                }
                            }
                            Text {
                                visible: !doc.modelData.local
                                text: "↓"
                                font.family: theme.fontFamily
                                font.pixelSize: 22
                                color: doc.tint
                            }
                        }
                    }
                }
            }
        }

        Label {
            Layout.fillWidth: true
            Layout.margins: 8
            visible: text.length > 0
            text: controller.fileTransferStatus
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            color: theme.systemMessage
            font.pixelSize: theme.smallSize
        }
        ProgressBar {
            Layout.fillWidth: true
            visible: controller.fileTransferStatus.length > 0
            value: controller.fileTransferProgress
        }
    }
}
