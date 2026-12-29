import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Segunda pagina del stack. Lista de conversaciones real: controller.conversations
// es un ConversationListModel (ver phone/src/ConversationListModel.hpp),
// equivalente movil de conversations_/listedKeys_ en
// client/src/MainWindow.cpp.
Page {
    id: page
    title: qsTr("Conversaciones")
    // Sin logo desenfocado aqui a proposito -- se reserva para login y para
    // un chat abierto (mismo criterio que loginBackground_/chatBackground_
    // en escritorio: la lista en si no lo llevaba tampoco alli, era
    // conversationList_ sobre fondo solido dentro de chatBackground_).
    background: Rectangle { color: theme.background }

    SettingsDialog {
        id: settingsDialog
    }

    // Fuente de iconos propia, empaquetada en el binario (ver
    // client/resources/icons/NOTICE.md) -- garantiza que simbolos como el
    // de apagado se vean igual en cualquier movil, sin depender de que el
    // sistema tenga esos codepoints en su fuente por defecto (ver el
    // comentario que habia antes en el boton de logout de aqui abajo).
    FontLoader {
        id: iconFont
        source: "assets/templar-icons.ttf"
    }
    // El simbolo de apagado se confunde con "cerrar la app", y cerrar sesion
    // deja el movil sin avisos.
    ConfirmDialog {
        id: logoutDialog
        title: qsTr("Cerrar sesion")
        message: controller.backgroundAlerts
            ? qsTr("Dejaras de recibir avisos en este movil hasta que vuelvas a entrar. Para salir sin perderlos, basta con cerrar la app.")
            : qsTr("Tendras que volver a escribir tu contraseña para entrar.")
        confirmText: qsTr("Cerrar sesion")
        tint: "#ff6b6b"
        onAccepted: controller.disconnectFromServer()
    }
    NewChatDialog {
        id: newChatDialog
    }
    CreateGroupDialog {
        id: createGroupDialog
    }

    header: TemplarToolBar {
        RowLayout {
            anchors.fill: parent
            anchors.leftMargin: 12
            anchors.rightMargin: 12
            spacing: 4

            Label {
                text: "TEMPLAR // " + controller.username
                textFormat: Text.PlainText
                font.bold: true
                color: theme.accent
                elide: Text.ElideRight
                Layout.fillWidth: true
            }

            TemplarButton {
                // "⏻" (simbolo de apagado, bloque "Miscellaneous
                // Technical") no estaba en la fuente de sistema de MIUI y
                // se veia como una caja rota -- ahora viene de
                // templar-icons.ttf, empaquetada en el binario, asi que no
                // depende de lo que traiga cada movil (ver
                // client/resources/icons/NOTICE.md).
                text: "⏻"
                font.family: iconFont.name
                font.pixelSize: 22
                flat: true
                onClicked: logoutDialog.open()
            }
            TemplarButton {
                id: settingsButton
                text: "≡"
                font.pixelSize: 26
                flat: true
                onClicked: settingsDialog.open()
            }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        TemplarStatus {
            Layout.fillWidth: true
        }

        // Mismo aviso que en LoginPage.qml -- se repite aqui por si el
        // usuario ya habia pasado de esa pantalla cuando la comprobacion en
        // segundo plano termina.
        Label {
            visible: updateChecker.updateAvailable
            text: qsTr("Hay una version nueva disponible (%1). <a href='%2'>Descargar</a>")
                .arg(updateChecker.latestVersion).arg(updateChecker.releaseUrl)
            textFormat: Text.RichText
            onLinkActivated: (link) => Qt.openUrlExternally(link)
            wrapMode: Text.WordWrap
            color: theme.accent
            horizontalAlignment: Text.AlignHCenter
            Layout.fillWidth: true
            Layout.margins: 8
        }

        // Invitaciones a grupo pendientes -- equivalente movil del panel
        // "Invitaciones pendientes" de la barra lateral en escritorio
        // (inviteList_/acceptInviteButton_/rejectInviteButton_ en
        // MainWindow), pero con Aceptar/Rechazar en cada fila en vez de
        // seleccionar una fila y usar un par de botones compartido -- mas
        // natural al tacto.
        ColumnLayout {
            Layout.fillWidth: true
            Layout.margins: 8
            spacing: 4
            visible: controller.pendingInvites.length > 0

            Label {
                text: qsTr("Invitaciones pendientes")
                font.family: theme.fontFamily
                font.bold: true
                color: theme.accent
                Layout.fillWidth: true
            }

            Repeater {
                model: controller.pendingInvites

                RowLayout {
                    Layout.fillWidth: true
                    spacing: 8

                    Label {
                        textFormat: Text.PlainText
                        text: qsTr("%1 (invitado por %2)").arg(modelData.groupName).arg(modelData.inviter)
                        color: theme.foreground
                        elide: Text.ElideRight
                        Layout.fillWidth: true
                    }
                    TemplarButton {
                        text: qsTr("Aceptar")
                        onClicked: controller.acceptGroupInvite(modelData.inviteId)
                    }
                    TemplarButton {
                        text: qsTr("Rechazar")
                        onClicked: controller.rejectGroupInvite(modelData.inviteId)
                    }
                }
            }
        }

        ListView {
            id: list
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            model: controller.conversations

            function timeLabel(seconds) {
                if (seconds <= 0) return ""
                var date = new Date(seconds * 1000)
                var today = new Date()
                return Qt.formatDateTime(date, date.toDateString() === today.toDateString()
                                               ? "HH:mm" : "dd/MM/yy")
            }

            move: Transition { NumberAnimation { properties: "y"; duration: 150 } }
            moveDisplaced: Transition { NumberAnimation { properties: "y"; duration: 150 } }

            delegate: TemplarItemDelegate {
                id: row
                required property string key
                required property string name
                required property bool isGroup
                required property bool online
                required property int unread
                required property string preview
                required property double lastTime

                readonly property bool isPeer: !isGroup && key !== "" && key !== controller.username
                readonly property color ink: pressed ? theme.background : theme.foreground
                readonly property color dim: pressed ? theme.background : theme.systemMessage

                width: ListView.view.width
                implicitHeight: Math.max(68, contentItem.implicitHeight + 24)
                leftPadding: 12
                rightPadding: 12
                onClicked: page.StackView.view.push("ChatPage.qml",
                                                    { peerName: name, peerKey: key, isGroup: isGroup })

                contentItem: RowLayout {
                    spacing: 12

                    // Presencia para personas; un signo para lo demas.
                    Label {
                        text: row.isPeer ? (row.online ? "●" : "○")
                            : row.isGroup ? "#" : row.key === "" ? "*" : "~"
                        color: row.pressed ? theme.background
                             : row.isPeer && row.online ? "#2ecc71" : theme.systemMessage
                        horizontalAlignment: Text.AlignHCenter
                        Layout.preferredWidth: 16
                    }

                    ColumnLayout {
                        Layout.fillWidth: true
                        spacing: 4

                        RowLayout {
                            spacing: 8
                            Label {
                                text: row.name
                                textFormat: Text.PlainText
                                font.bold: row.unread > 0
                                color: row.ink
                                elide: Text.ElideRight
                                Layout.fillWidth: true
                            }
                            Label {
                                text: list.timeLabel(row.lastTime)
                                font.pixelSize: theme.smallSize
                                color: row.unread > 0 && !row.pressed ? theme.accent : row.dim
                            }
                        }
                        RowLayout {
                            spacing: 8
                            visible: row.preview.length > 0 || row.unread > 0
                            Label {
                                text: row.preview
                                textFormat: Text.PlainText
                                font.pixelSize: theme.smallSize
                                color: row.dim
                                elide: Text.ElideRight
                                Layout.fillWidth: true
                            }
                            Label {
                                visible: row.unread > 0
                                text: "[" + row.unread + "]"
                                font.pixelSize: theme.smallSize
                                font.bold: true
                                color: row.pressed ? theme.background : theme.accent
                            }
                        }
                    }
                }
            }
        }
    }

    // Barra inferior con dos filas: los tres accesos principales arriba,
    // centrados, y debajo el mismo tipo de linea de estado que
    // LoginPage.qml -- Rectangle explicito porque el "footer" de Page trae
    // su propio panel de fondo claro por defecto en el estilo Basic, que
    // nuestros controles (fondo transparente en reposo) no tapan por si solos.
    footer: Rectangle {
        color: theme.background
        readonly property real safeBottom: page.ApplicationWindow.window
                                           ? page.ApplicationWindow.window.safeBottom : 0
        implicitHeight: footerColumn.implicitHeight + 16 + safeBottom

        ColumnLayout {
            id: footerColumn
            anchors.fill: parent
            anchors.margins: 8
            anchors.bottomMargin: 8 + parent.safeBottom
            spacing: 4

            RowLayout {
                Layout.fillWidth: true
                spacing: 8

                TemplarButton {
                    Layout.fillWidth: true
                    text: qsTr("Nuevo chat")
                    onClicked: newChatDialog.open()
                }
                TemplarButton {
                    Layout.fillWidth: true
                    text: qsTr("Nuevo grupo")
                    onClicked: createGroupDialog.open()
                }
            }

            Label {
                text: qsTr("Conectado a %1").arg(controller.serverAddress)
                visible: controller.online
                font.pixelSize: theme.smallSize
                color: theme.foreground
                Layout.alignment: Qt.AlignHCenter
            }
        }
    }
}
