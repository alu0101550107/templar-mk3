import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts

// Tercera pagina del stack: un chat en concreto. Se le pasan peerName (para
// el titulo), peerKey (el username 1-a-1 o id de grupo -- lo que
// ConversationListModel usa como clave) e isGroup al hacer
// push("ChatPage.qml", { ... }) desde ChatListPage.qml.
Page {
    id: page
    property string peerName: "?"
    property string peerKey: ""
    property bool isGroup: false
    // Solo el admin de un grupo ve los botones +/- (anadir/expulsar
    // miembro) -- mismo criterio que addMemberButton_/kickButton_ en
    // MainWindow::updateGroupHeader del escritorio. No es una property
    // binding normal porque controller.groupAdmin()/groupMembers() son
    // lecturas puntuales (Q_INVOKABLE), no propiedades NOTIFYables: hay que
    // refrescarla a mano cuando llega groupInfoChanged.
    property bool isGroupAdmin: false
    // Punto de presencia junto al nombre en la cabecera -- mismo dato
    // (ConversationListModel::online) que el punto de ChatListPage.qml,
    // pero leido a mano en vez de con un role de modelo porque aqui no hay
    // ListView/delegate de por medio.
    property bool peerOnline: false

    // --- Busqueda dentro de esta conversacion -- equivalente movil de
    // searchToggleButton_/searchBarWidget_ en el escritorio (ver
    // MainWindow::onSearchTextChanged/onSearchNextClicked/onSearchPrevClicked).
    // Adaptada a que aqui el historial es una lista de mensajes discretos
    // (ListView + ChatHistoryModel), no un unico texto continuo como el
    // QTextEdit del escritorio: cada "coincidencia" es un MENSAJE entero
    // que contiene la busqueda (ChatHistoryModel::findMatches), no una
    // posicion de caracter suelta -- navegar entre coincidencias
    // desplaza/centra la lista sobre ese mensaje en vez de mover un cursor
    // de texto.
    property bool searchBarVisible: false
    property var searchMatches: []
    property int searchMatchPos: -1

    function toggleSearchBar() {
        if (page.searchBarVisible) {
            closeSearchBar()
        } else {
            page.searchBarVisible = true
            searchField.forceActiveFocus()
            searchField.selectAll()
        }
    }

    function closeSearchBar() {
        page.searchBarVisible = false
        searchField.clear()
        page.searchMatches = []
        page.searchMatchPos = -1
    }

    // Cada tecleo relanza la busqueda desde el principio -- mismo criterio
    // que onSearchTextChanged en el escritorio (siempre salta a la primera
    // coincidencia del texto que se acaba de escribir).
    function runSearch(query) {
        page.searchMatches = query.length > 0 ? controller.history.findMatches(query) : []
        page.searchMatchPos = page.searchMatches.length > 0 ? 0 : -1
        if (page.searchMatchPos >= 0) {
            showMatch()
        }
    }

    function showMatch() {
        historyView.followEnd = false
        historyView.positionViewAtIndex(page.searchMatches[page.searchMatchPos], ListView.Center)
    }

    function searchNext() {
        if (page.searchMatches.length === 0) return
        page.searchMatchPos = (page.searchMatchPos + 1) % page.searchMatches.length
        showMatch()
    }

    function searchPrev() {
        if (page.searchMatches.length === 0) return
        page.searchMatchPos = (page.searchMatchPos - 1 + page.searchMatches.length) % page.searchMatches.length
        showMatch()
    }

    property int memberCount: 0

    function refreshAdminStatus() {
        memberCount = page.isGroup ? controller.groupMembers(page.peerKey).length : 0
        isGroupAdmin = page.isGroup && controller.groupAdmin(page.peerKey) === controller.username
    }

    function refreshOnlineStatus() {
        peerOnline = controller.conversations.isOnline(page.peerKey)
    }

    // Fragmento a mandar a controller.startReply al deslizar un mensaje --
    // mismo criterio y mismo limite que truncatedForQuote en MainWindow.cpp
    // del escritorio, para no arrastrar mensajes enteros (posiblemente muy
    // largos) dentro de cada respuesta.
    function truncatedForQuote(text) {
        var oneLine = text.replace(/\n/g, " ")
        return oneLine.length <= 80 ? oneLine : oneLine.substring(0, 80) + "…"
    }

    Component.onCompleted: {
        refreshAdminStatus()
        refreshOnlineStatus()
        controller.setActiveConversation(page.peerKey)
    }

    // Se dispara siempre que esta pagina se destruye, sea cual sea el
    // motivo (flecha de atras, gesto del sistema, o el boton "Salir" de
    // un grupo) -- a diferencia de ponerlo solo en el onClicked de la
    // flecha, esto cubre TODAS las formas de salir del chat.
    Component.onDestruction: controller.clearActiveConversation()

    Connections {
        target: controller
        function onGroupInfoChanged(key) {
            if (key === page.peerKey) page.refreshAdminStatus()
        }
    }

    // ConversationListModel no tiene una senal propia de "cambio de
    // presencia" -- reusa dataChanged (la senal estandar de
    // QAbstractItemModel) directamente, igual de valido que una senal a
    // medida ya que solo nos interesa "algo cambio, vuelve a leer".
    Connections {
        target: controller.conversations
        function onDataChanged() { page.refreshOnlineStatus() }
    }

    title: peerName
    background: null  // TemplarBackground de abajo ya cubre toda la pagina

    TemplarBackground {
        anchors.fill: parent
        logoOpacity: 0.07  // el texto va encima, a todo el ancho: que no estorbe
    }

    // Fuente de iconos propia, empaquetada en el binario (ver
    // client/resources/icons/NOTICE.md) -- garantiza que simbolos como el
    // de enviar se vean igual en cualquier movil, sin depender de que el
    // sistema tenga esos codepoints en su fuente por defecto.
    FontLoader {
        id: iconFont
        source: "assets/templar-icons.ttf"
    }

    EmojiPicker {
        id: emojiPicker
        // Se abre justo encima de la fila de envio, centrado -- se
        // comporta como un desplegable, igual que en el escritorio (ahi se
        // posiciona justo encima de emojiButton_).
        x: (page.width - width) / 2
        y: parent.height - height - composer.height - 24
           - (page.ApplicationWindow.window ? page.ApplicationWindow.window.safeBottom : 0)
        onEmojiSelected: function (emoji) { messageField.insert(messageField.cursorPosition, emoji) }
    }

    AddMemberDialog {
        id: addMemberDialog
        groupKey: page.peerKey
    }
    KickMemberDialog {
        id: kickMemberDialog
        groupKey: page.peerKey
    }

    FileDialog {
        id: fileDialog
        title: qsTr("Selecciona un archivo para enviar")
        onAccepted: controller.sendFile(page.peerKey, selectedFile)
    }

    ConfirmDialog {
        id: leaveDialog
        title: qsTr("Salir del grupo")
        message: qsTr("¿Salir de '%1'? Para volver a entrar te tendran que invitar otra vez.").arg(page.peerName)
        confirmText: qsTr("Salir")
        tint: "#ff6b6b"
        onAccepted: {
            if (controller.leaveGroup(page.peerKey)) page.StackView.view.pop()
        }
    }

    TemplarMenu {
        id: messageMenu
        property string text: ""
        property string who: ""
        property bool canReply: false

        Action {
            text: qsTr("Copiar")
            onTriggered: controller.copyText(messageMenu.text)
        }
        Action {
            text: qsTr("Responder")
            enabled: messageMenu.canReply
            onTriggered: page.replyTo(messageMenu.who, messageMenu.text)
        }
    }

    function openInfo() {
        messageField.focus = false  // que no se quede el teclado abierto
        page.StackView.view.push("ChatInfoPage.qml", {
            peerName: page.peerName, peerKey: page.peerKey, isGroup: page.isGroup
        })
    }

    function replyTo(who, text) {
        controller.startReply(who, page.truncatedForQuote(text))
        messageField.forceActiveFocus()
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
                opacity: infoTap.pressed ? 0.5 : 1

                // Tocar el nombre abre la ficha del chat.
                TapHandler {
                    id: infoTap
                    enabled: page.peerKey !== ""
                    margin: 8
                    onTapped: page.openInfo()
                }

                Label {
                    text: page.title
                    textFormat: Text.PlainText
                    font.bold: true
                    color: page.peerKey === "" ? theme.systemMessage : theme.peerMessage
                    elide: Text.ElideRight
                    Layout.fillWidth: true
                }
                Label {
                    text: page.peerKey === "" ? qsTr("registro local")
                        : page.peerKey === controller.username ? qsTr("notas para ti")
                        : page.isGroup ? qsTr("CANAL CIFRADO · %1 miembros").arg(page.memberCount)
                        : qsTr("CANAL CIFRADO · %1").arg(page.peerOnline ? qsTr("en linea") : qsTr("ausente"))
                    font.pixelSize: theme.smallSize
                    color: theme.systemMessage
                    elide: Text.ElideRight
                    Layout.fillWidth: true
                }
            }

            TemplarButton {
                text: "\uE001"  // lupa -- ver build_icon_font.py
                font.family: iconFont.name
                font.pixelSize: 22
                flat: true
                onClicked: page.toggleSearchBar()
            }
            TemplarButton {
                text: "…"
                font.pixelSize: 22
                flat: true
                visible: page.isGroup
                onClicked: groupMenu.popup(this, 0, height)

                TemplarMenu {
                    id: groupMenu
                    Action {
                        text: qsTr("Anadir miembro")
                        enabled: page.isGroupAdmin
                        onTriggered: addMemberDialog.open()
                    }
                    Action {
                        text: qsTr("Expulsar miembro")
                        enabled: page.isGroupAdmin
                        onTriggered: kickMemberDialog.open()
                    }
                    Action {
                        text: qsTr("Salir del grupo")
                        onTriggered: leaveDialog.open()
                    }
                }
            }
        }
    }

    // Envia el texto del campo de mensaje si no esta vacio y limpia el
    // campo -- comparten esta funcion el boton "Enviar" y pulsar Enter en
    // el propio campo.
    function sendCurrentMessage() {
        var text = messageField.text.trim()
        if (text.length === 0) return
        var accepted = page.isGroup ? controller.sendGroupMessage(page.peerKey, text)
                                    : controller.sendMessage(page.peerKey, text)
        // Sin conexion el texto se queda donde estaba.
        if (!accepted) return
        messageField.clear()
        historyView.scrollToEnd()
        // Por si el foco se movio igualmente (p.ej. al pulsar Enviar) --
        // recuperarlo aqui mantiene el teclado abierto para el siguiente
        // mensaje en vez de tener que volver a tocar el campo cada vez.
        messageField.forceActiveFocus()
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 8
        anchors.bottomMargin: 8 + (page.ApplicationWindow.window ? page.ApplicationWindow.window.safeBottom : 0)
        spacing: 8

        TemplarStatus {
            Layout.fillWidth: true
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 4
            visible: page.searchBarVisible

            TemplarTextField {
                id: searchField
                Layout.fillWidth: true
                placeholderText: qsTr("Buscar en esta conversacion...")
                onTextChanged: page.runSearch(text)
                onAccepted: page.searchNext()
            }
            Label {
                text: page.searchMatches.length > 0
                    ? (page.searchMatchPos + 1) + "/" + page.searchMatches.length
                    : (searchField.text.length > 0 ? qsTr("sin resultados") : "")
                color: theme.systemMessage
                font.pixelSize: theme.smallSize
            }
            TemplarButton {
                text: "↑"
                flat: true
                onClicked: page.searchPrev()
            }
            TemplarButton {
                text: "↓"
                flat: true
                onClicked: page.searchNext()
            }
            TemplarButton {
                text: "✕"
                flat: true
                onClicked: page.closeSearchBar()
            }
        }

        ListView {
            id: historyView
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            spacing: 2
            model: controller.history

            // Separador de fecha entre mensajes de dias distintos --
            // mismo criterio que MainWindow::dateDividerHtml/
            // appendLiveLine en el escritorio, pero resuelto con el
            // mecanismo de secciones nativo de ListView en vez de
            // insertar una linea mas a mano en el modelo (ver
            // ChatHistoryModel::DateSectionRole).
            section.property: "dateSection"
            section.criteria: ViewSection.FullString
            section.delegate: Item {
                width: ListView.view.width
                // Los mensajes sin hora (timestamp <= 0, de antes de que
                // el historial la guardara) comparten seccion "" -- sin
                // texto que mostrar, no se reserva alto para su cabecera.
                height: section.length > 0 ? dateLabel.implicitHeight + 8 : 0
                Label {
                    id: dateLabel
                    anchors.horizontalCenter: parent.horizontalCenter
                    anchors.bottom: parent.bottom
                    visible: section.length > 0
                    text: "── " + section + " ──"
                    font.family: theme.fontFamily
                    font.pixelSize: theme.smallSize
                    color: theme.systemMessage
                }
            }

            // Se sigue el final solo si ya se estaba en el: leyendo mensajes
            // antiguos, uno nuevo no debe arrancar al lector de donde esta.
            // Qt.callLater porque el alto de un texto envuelto aun no esta
            // recalculado en este momento. heightChanged: al abrirse el
            // teclado la lista encoge sin que cambie el numero de mensajes.
            property bool followEnd: true
            property int unseen: 0
            property int knownCount: 0

            function scrollToEnd() {
                followEnd = true
                unseen = 0
                Qt.callLater(positionViewAtEnd)
            }

            onMovementEnded: {
                followEnd = atYEnd
                if (atYEnd) unseen = 0
            }
            onCountChanged: {
                if (followEnd) Qt.callLater(positionViewAtEnd)
                else if (count > knownCount) unseen += count - knownCount
                knownCount = count
            }
            onHeightChanged: if (followEnd) Qt.callLater(positionViewAtEnd)
            onContentHeightChanged: if (followEnd && !moving) Qt.callLater(positionViewAtEnd)

            delegate: MessageDelegate {
                highlighted: page.searchMatchPos >= 0 &&
                             page.searchMatches[page.searchMatchPos] === index
                onReplyRequested: page.replyTo(who, text)
                onMenuRequested: {
                    messageMenu.text = linkKind === "" ? text : linkLabel
                    messageMenu.who = who
                    messageMenu.canReply = canReply
                    messageMenu.popup()
                }
            }

            TemplarScanlines { anchors.fill: parent }

            TemplarButton {
                anchors.right: parent.right
                anchors.bottom: parent.bottom
                anchors.margins: 8
                visible: !historyView.followEnd
                filled: true
                text: historyView.unseen > 0 ? "↓ " + historyView.unseen : "↓"
                onClicked: historyView.scrollToEnd()
            }
        }

        // Estado de la transferencia de archivo en curso (envio o
        // recepcion) -- equivalente movil de transferLabel_/
        // transferProgress_ en el escritorio.
        Label {
            text: controller.fileTransferStatus
            visible: text.length > 0
            color: theme.systemMessage
            font.pixelSize: theme.smallSize
            wrapMode: Text.WordWrap
            Layout.fillWidth: true
        }
        ProgressBar {
            visible: controller.fileTransferStatus.length > 0
            from: 0
            to: 1
            value: controller.fileTransferProgress
            Layout.fillWidth: true
        }

        // Barra "Respondiendo a..." -- equivalente movil de replyBarWidget_
        // en el escritorio. Aparece al deslizar un mensaje (ver el
        // DragHandler del delegate de arriba) y se limpia sola al mandar o
        // al salir del chat (ver ClientController::setActiveConversation/
        // clearActiveConversation).
        RowLayout {
            Layout.fillWidth: true
            spacing: 4
            visible: controller.hasPendingReply

            Label {
                text: qsTr("Respondiendo a %1: %2")
                    .arg(controller.pendingReplySender).arg(controller.pendingReplyText)
                textFormat: Text.PlainText
                wrapMode: Text.WordWrap
                maximumLineCount: 2
                elide: Text.ElideRight
                font.pixelSize: theme.smallSize
                color: theme.systemMessage
                Layout.fillWidth: true
            }
            TemplarButton {
                text: "✕"
                flat: true
                onClicked: controller.cancelReply()
            }
        }

        RowLayout {
            id: composer
            Layout.fillWidth: true
            spacing: 6
            // "Sistema" (peerKey vacio) es solo lectura -- mismo criterio
            // que isRealChat en MainWindow::onConversationSelected del
            // escritorio.
            visible: page.peerKey !== ""

            // Crece con el texto hasta unas cinco lineas; despues se desplaza.
            Rectangle {
                Layout.fillWidth: true
                Layout.preferredHeight: Math.max(48, Math.min(messageField.implicitHeight,
                                                              theme.textSize * 7))
                color: "#8c000000"
                border.color: theme.accent
                border.width: 1

                Text {
                    id: prompt
                    x: 10
                    y: messageField.topPadding
                    text: ">"
                    font: messageField.font
                    color: theme.ownMessage
                }

                ScrollView {
                    anchors.fill: parent
                    anchors.leftMargin: prompt.x + prompt.width
                    ScrollBar.horizontal.policy: ScrollBar.AlwaysOff

                    TextArea {
                        id: messageField
                        placeholderText: qsTr("Mensaje...")
                        placeholderTextColor: theme.systemMessage
                        wrapMode: TextArea.Wrap
                        textFormat: TextEdit.PlainText
                        color: theme.ownMessage
                        selectionColor: theme.accent
                        selectedTextColor: theme.background
                        font.family: theme.fontFamily
                        font.pixelSize: theme.textSize
                        topPadding: Math.max(8, (48 - contentMetrics.height) / 2)
                        bottomPadding: topPadding
                        leftPadding: 8
                        background: null

                        FontMetrics { id: contentMetrics; font: messageField.font }

                        // Cursor de bloque, como en una terminal.
                        cursorDelegate: Rectangle {
                            id: cursor
                            width: contentMetrics.averageCharacterWidth
                            color: theme.ownMessage
                            visible: messageField.activeFocus
                            SequentialAnimation on opacity {
                                running: cursor.visible
                                loops: Animation.Infinite
                                PropertyAction { value: 0.75 }
                                PauseAnimation { duration: 530 }
                                PropertyAction { value: 0 }
                                PauseAnimation { duration: 530 }
                            }
                        }

                        // En el movil, Intro hace un salto de linea (se envia
                        // con el boton); con teclado de verdad, envia.
                        Keys.onPressed: (event) => {
                            var enter = event.key === Qt.Key_Return || event.key === Qt.Key_Enter
                            if (enter && Qt.platform.os !== "android"
                                    && !(event.modifiers & Qt.ShiftModifier)) {
                                event.accepted = true
                                page.sendCurrentMessage()
                            }
                        }
                    }
                }
            }

            TemplarButton {
                text: "+"
                font.pixelSize: 22
                Layout.alignment: Qt.AlignBottom
                onClicked: attachMenu.open()

                TemplarMenu {
                    id: attachMenu
                    // Pegado al boton, que baja al cerrarse el teclado.
                    y: -height
                    Action {
                        text: qsTr("Emoji")
                        onTriggered: emojiPicker.open()
                    }
                    Action {
                        text: qsTr("Archivo")
                        onTriggered: fileDialog.open()
                    }
                    Action {
                        text: qsTr("Foto")
                        onTriggered: controller.capturePhoto(page.peerKey)
                    }
                }
            }
            TemplarButton {
                text: "➤"
                font.family: iconFont.name
                font.pixelSize: 20
                implicitWidth: 56
                filled: true
                Layout.alignment: Qt.AlignBottom
                onClicked: page.sendCurrentMessage()
            }
        }
    }
}
