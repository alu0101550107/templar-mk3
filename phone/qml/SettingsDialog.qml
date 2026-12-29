import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Window

// Equivalente movil de SettingsDialog.cpp en el cliente de escritorio:
// mismos seis colores editables (fondo, texto general, acento, y los tres
// de mensajes), mismo criterio de "borrador propio, no se aplica a la app
// hasta pulsar Guardar" -- theme (ThemeController) no se toca hasta
// onAccepted, y "Cancelar" simplemente descarta el borrador sin tocar nada.
// Fondo/cabecera/pie propios (no standardButtons) para no depender de como
// los dibuje el estilo activo -- mismo motivo que TemplarColorPicker.qml.
Dialog {
    id: dialog
    modal: true
    anchors.centerIn: parent
    width: Math.min(parent ? parent.width - 32 : 360, 420)
    // Fijo, referencia externa (Screen.height) en vez de basarlo en
    // implicitHeight -- CUALQUIER expresion que mire implicitHeight aqui
    // (incluso "Math.min(implicitHeight, ...)") crea un bucle si el
    // ScrollView de mas abajo a su vez mira dialog.availableHeight: el
    // resultado no es un error visible, es un calculo que se queda a
    // medias y deja hueco vacio de sobra antes del pie (Cancelar/Guardar).
    // Con esto siempre hay la misma cantidad de alto disponible, y punto.
    height: Math.min(Screen.height * 0.85, parent ? parent.height : Screen.height)

    property color draftBackground: theme.background
    property color draftForeground: theme.foreground
    property color draftAccent: theme.accent
    property color draftOwnMessage: theme.ownMessage
    property color draftPeerMessage: theme.peerMessage
    property color draftSystemMessage: theme.systemMessage

    // Se relee cada vez que se abre el dialogo (ver onOpened) -- no es
    // NOTIFYable desde C++ porque el sistema puede cambiarlo mientras el
    // usuario esta fuera, en la pantalla de ajustes de Android, sin que la
    // app se entere en caliente.
    property bool batteryOptimizationIgnored: false

    // Se re-copia del tema real cada vez que se abre -- por si la vez
    // anterior se cancelo a mitad de editar, no debe arrastrar ese borrador
    // descartado a la siguiente apertura.
    onOpened: {
        draftBackground = theme.background
        draftForeground = theme.foreground
        draftAccent = theme.accent
        draftOwnMessage = theme.ownMessage
        draftPeerMessage = theme.peerMessage
        draftSystemMessage = theme.systemMessage
        textSizeSlider.value = theme.textSize
        batteryOptimizationIgnored = controller.isIgnoringBatteryOptimizations()
    }

    // El usuario concede el permiso desde FUERA de la app (la pantalla de
    // ajustes de Android) y vuelve -- sin esto, batteryOptimizationIgnored
    // se quedaria con el valor de cuando se abrio el dialogo hasta que se
    // cerrase y reabriese a mano.
    Connections {
        target: Qt.application
        function onStateChanged() {
            if (Qt.application.state === Qt.ApplicationActive && dialog.visible) {
                dialog.batteryOptimizationIgnored = controller.isIgnoringBatteryOptimizations()
            }
        }
    }

    onAccepted: {
        theme.background = draftBackground
        theme.foreground = draftForeground
        theme.accent = draftAccent
        theme.ownMessage = draftOwnMessage
        theme.peerMessage = draftPeerMessage
        theme.systemMessage = draftSystemMessage
        theme.textSize = textSizeSlider.value
        theme.save()
        language.setLanguage(languageCombo.currentValue)
    }

    background: Rectangle {
        color: theme.background
        border.color: theme.accent
        border.width: 1
    }

    header: Label {
        text: qsTr("Ajustes")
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
            text: qsTr("Guardar")
            Layout.fillWidth: true
            Layout.margins: 8
            onClicked: dialog.accept()
        }
    }

    // Pide la contraseña antes de activar la huella: BiometricBridge.enable()
    // necesita cifrarla con la clave del Keystore (ver BiometricHelper.java).
    // Se comprueba con la de la sesion abierta: una errata se guardaria sin mas
    // y la huella fallaria siempre al entrar.
    Dialog {
        id: biometricPasswordDialog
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
            text: qsTr("Confirma tu contraseña")
            color: theme.accent
            font.bold: true
            font.family: theme.fontFamily
            wrapMode: Text.WordWrap
            padding: 12
        }

        contentItem: TemplarTextField {
            id: biometricPasswordField
            placeholderText: qsTr("Contraseña")
            echoMode: TextInput.Password
        }

        footer: RowLayout {
            width: biometricPasswordDialog.width
            spacing: 8

            TemplarButton {
                text: qsTr("Cancelar")
                Layout.fillWidth: true
                Layout.margins: 8
                onClicked: biometricPasswordDialog.reject()
            }
            TemplarButton {
                text: qsTr("Confirmar")
                Layout.fillWidth: true
                Layout.margins: 8
                onClicked: biometricPasswordDialog.accept()
            }
        }

        onAccepted: {
            if (controller.checkPassword(biometricPasswordField.text)) {
                biometricErrorLabel.text = ""
                biometric.enable(biometricPasswordField.text, controller.username, controller.serverAddress)
            } else {
                biometricErrorLabel.text = qsTr("Esa no es la contraseña de '%1'.").arg(controller.username)
            }
            biometricPasswordField.text = ""
        }
        onRejected: biometricPasswordField.text = ""
        onOpened: biometricPasswordField.forceActiveFocus()
    }

    Connections {
        target: biometric
        function onEnableFinished(success, errorMessage) {
            if (!success && errorMessage !== "CANCELLED") biometricErrorLabel.text = errorMessage
        }
    }

    ConfirmDialog {
        id: removeDeviceDialog
        property int deviceId: 0
        title: qsTr("Quitar dispositivo")
        message: qsTr("Se cerrara la sesion en ese dispositivo y dejara de recibir tus mensajes.")
        confirmText: qsTr("Quitar")
        tint: "#ff6b6b"
        onAccepted: controller.removeDevice(deviceId)
    }

    // Un unico TemplarColorPicker compartido por las seis filas --
    // pickerTarget dice a cual de los draftXxx de arriba escribir cuando se
    // acepte (el propio picker no sabe nada de "campos", solo entrega un
    // color).
    TemplarColorPicker {
        id: colorPicker
        property string pickerTarget: ""
        onAccepted: {
            switch (colorPicker.pickerTarget) {
            case "background": dialog.draftBackground = colorPicker.pickedColor; break
            case "foreground": dialog.draftForeground = colorPicker.pickedColor; break
            case "accent": dialog.draftAccent = colorPicker.pickedColor; break
            case "ownMessage": dialog.draftOwnMessage = colorPicker.pickedColor; break
            case "peerMessage": dialog.draftPeerMessage = colorPicker.pickedColor; break
            case "systemMessage": dialog.draftSystemMessage = colorPicker.pickedColor; break
            }
        }
    }

    function pickColor(field, current) {
        colorPicker.pickerTarget = field
        colorPicker.pickedColor = current
        colorPicker.open()
    }

    // Asignado explicitamente a contentItem (en vez de dejarlo como hijo
    // suelto mas): sin esto, Popup no lo trata como EL contenido para
    // calcular availableHeight/sitio del pie, y el ColumnLayout de dentro
    // se sale por debajo tapando Cancelar/Guardar y hasta la pantalla de
    // detras -- el recorte (clip) del ScrollView nunca llegaba a aplicarse
    // donde de verdad hacia falta.
    contentItem: ScrollView {
        id: scrollArea
        clip: true
        ScrollBar.horizontal.policy: ScrollBar.AlwaysOff
        // Fijado a mano, IGUAL al ancho visible: sin esto, Flickable
        // calcula el ancho de contenido a partir del implicitWidth de los
        // hijos -- que para un Label con wrapMode es su ancho SIN cortar
        // en una sola linea, no el ya ajustado al layout -- y eso dejaba
        // arrastrar el contenido hacia los lados (rebotando solo al
        // soltar, el tipico "no hay nada ahi pero se puede tirar") aunque
        // en pantalla no hubiera de verdad nada mas ancho que ver.
        contentWidth: availableWidth

        ColumnLayout {
            id: contentColumn
            width: scrollArea.availableWidth
            spacing: 10

            RowLayout {
                Layout.fillWidth: true
                Label { text: qsTr("Fondo:"); color: theme.foreground; wrapMode: Text.WordWrap; Layout.fillWidth: true }
                Rectangle {
                    width: 64; height: 40
                    color: dialog.draftBackground
                    border.color: theme.accent
                    border.width: 1
                    MouseArea { anchors.fill: parent; onClicked: dialog.pickColor("background", dialog.draftBackground) }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                Label { text: qsTr("Texto general:"); color: theme.foreground; wrapMode: Text.WordWrap; Layout.fillWidth: true }
                Rectangle {
                    width: 64; height: 40
                    color: dialog.draftForeground
                    border.color: theme.accent
                    border.width: 1
                    MouseArea { anchors.fill: parent; onClicked: dialog.pickColor("foreground", dialog.draftForeground) }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                Label { text: qsTr("Bordes / botones:"); color: theme.foreground; wrapMode: Text.WordWrap; Layout.fillWidth: true }
                Rectangle {
                    width: 64; height: 40
                    color: dialog.draftAccent
                    border.color: theme.accent
                    border.width: 1
                    MouseArea { anchors.fill: parent; onClicked: dialog.pickColor("accent", dialog.draftAccent) }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                Label { text: qsTr("Tus mensajes:"); color: theme.foreground; wrapMode: Text.WordWrap; Layout.fillWidth: true }
                Rectangle {
                    width: 64; height: 40
                    color: dialog.draftOwnMessage
                    border.color: theme.accent
                    border.width: 1
                    MouseArea { anchors.fill: parent; onClicked: dialog.pickColor("ownMessage", dialog.draftOwnMessage) }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                Label { text: qsTr("Mensajes de los demas:"); color: theme.foreground; wrapMode: Text.WordWrap; Layout.fillWidth: true }
                Rectangle {
                    width: 64; height: 40
                    color: dialog.draftPeerMessage
                    border.color: theme.accent
                    border.width: 1
                    MouseArea { anchors.fill: parent; onClicked: dialog.pickColor("peerMessage", dialog.draftPeerMessage) }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                Label { text: qsTr("Mensajes de sistema:"); color: theme.foreground; wrapMode: Text.WordWrap; Layout.fillWidth: true }
                Rectangle {
                    width: 64; height: 40
                    color: dialog.draftSystemMessage
                    border.color: theme.accent
                    border.width: 1
                    MouseArea { anchors.fill: parent; onClicked: dialog.pickColor("systemMessage", dialog.draftSystemMessage) }
                }
            }

            RowLayout {
                Layout.fillWidth: true
                Label {
                    text: qsTr("Tamaño de letra: %1").arg(textSizeSlider.value)
                    color: theme.foreground
                    font.pixelSize: textSizeSlider.value
                    Layout.preferredWidth: contentColumn.width * 0.55
                    wrapMode: Text.WordWrap
                }
                TemplarSlider {
                    id: textSizeSlider
                    from: theme.minTextSize
                    to: theme.maxTextSize
                    stepSize: 1
                    snapMode: Slider.SnapAlways
                    Layout.fillWidth: true
                }
            }

            TemplarButton {
                text: qsTr("Valores por defecto")
                Layout.fillWidth: true
                Layout.topMargin: 8
                onClicked: {
                    dialog.draftBackground = theme.defaultBackground
                    dialog.draftForeground = theme.defaultForeground
                    dialog.draftAccent = theme.defaultAccent
                    dialog.draftOwnMessage = theme.defaultOwnMessage
                    dialog.draftPeerMessage = theme.defaultPeerMessage
                    dialog.draftSystemMessage = theme.defaultSystemMessage
                    textSizeSlider.value = theme.defaultTextSize
                }
            }

            Label {
                text: qsTr("Idioma")
                color: theme.accent
                font.bold: true
                wrapMode: Text.WordWrap
                Layout.fillWidth: true
                Layout.topMargin: 8
            }

            RowLayout {
                Layout.fillWidth: true
                Label { text: qsTr("Idioma de la interfaz:"); color: theme.foreground; wrapMode: Text.WordWrap; Layout.fillWidth: true }
                ComboBox {
                    id: languageCombo
                    implicitHeight: 48
                    textRole: "name"
                    valueRole: "code"
                    model: [
                        { code: "es", name: language.displayNameForCode("es") },
                        { code: "en", name: language.displayNameForCode("en") }
                    ]
                    Component.onCompleted: currentIndex = indexOfValue(language.currentCode)
                }
            }

            Label {
                text: qsTr("El cambio de idioma se aplica al reiniciar la app.")
                color: theme.systemMessage
                font.pixelSize: theme.smallSize
                wrapMode: Text.WordWrap
                Layout.fillWidth: true
            }

            Label {
                text: qsTr("Avisos de mensajes")
                color: theme.accent
                font.bold: true
                wrapMode: Text.WordWrap
                Layout.fillWidth: true
                Layout.topMargin: 8
            }

            RowLayout {
                Layout.fillWidth: true
                Label {
                    text: qsTr("Avisar tambien con la app cerrada")
                    color: theme.foreground
                    wrapMode: Text.WordWrap
                    Layout.fillWidth: true
                }
                // Se aplica al momento, sin esperar a Guardar.
                Switch {
                    checked: controller.backgroundAlerts
                    onToggled: controller.backgroundAlerts = checked
                }
            }

            Label {
                text: qsTr("Sin Google: Templar mantiene su propia conexion con tu servidor. El aviso dice quien te escribe, nunca el texto. Para que Android no la corte, dale este permiso:")
                color: theme.foreground
                wrapMode: Text.WordWrap
                Layout.fillWidth: true
            }

            TemplarButton {
                text: dialog.batteryOptimizationIgnored ? qsTr("Permiso concedido") : qsTr("Permitir en segundo plano")
                enabled: !dialog.batteryOptimizationIgnored
                Layout.fillWidth: true
                onClicked: controller.requestIgnoreBatteryOptimizations()
            }

            Label {
                text: qsTr("Algunos fabricantes (Xiaomi, Huawei, Oppo, Vivo, OnePlus...) tienen ADEMAS su propio ajuste de bateria, que puede seguir cerrando la app aunque concedas el permiso de arriba. Si notas que dejan de llegarte mensajes, revisa tambien esto:")
                color: theme.foreground
                wrapMode: Text.WordWrap
                Layout.fillWidth: true
                Layout.topMargin: 4
            }

            TemplarButton {
                text: qsTr("Ajustes de bateria del fabricante")
                Layout.fillWidth: true
                onClicked: controller.openManufacturerBatterySettings()
            }

            Label {
                visible: controller.loggedIn
                text: qsTr("Dispositivos")
                color: theme.accent
                font.bold: true
                Layout.fillWidth: true
                Layout.topMargin: 8
            }

            Repeater {
                model: controller.devices
                RowLayout {
                    id: deviceRow
                    required property var modelData
                    Layout.fillWidth: true
                    ColumnLayout {
                        spacing: 2
                        Layout.fillWidth: true
                        Label {
                            text: deviceRow.modelData.name
                            textFormat: Text.PlainText
                            color: theme.foreground
                            elide: Text.ElideRight
                            Layout.fillWidth: true
                        }
                        Label {
                            text: deviceRow.modelData.current ? qsTr("este")
                                : deviceRow.modelData.online ? qsTr("conectado")
                                : qsTr("visto el %1").arg(new Date(deviceRow.modelData.lastSeen * 1000)
                                                              .toLocaleString(Qt.locale(), Locale.ShortFormat))
                            color: deviceRow.modelData.current || deviceRow.modelData.online
                                ? theme.accent : theme.systemMessage
                            font.pixelSize: theme.smallSize
                            Layout.fillWidth: true
                        }
                    }
                    TemplarButton {
                        visible: !deviceRow.modelData.current
                        text: qsTr("Quitar")
                        tint: "#ff6b6b"
                        onClicked: {
                            removeDeviceDialog.deviceId = deviceRow.modelData.id
                            removeDeviceDialog.detail = deviceRow.modelData.name
                            removeDeviceDialog.open()
                        }
                    }
                }
            }

            Label {
                visible: controller.loggedIn
                text: qsTr("Para añadir otro, inicia sesion en el con tu usuario y contraseña.")
                color: theme.systemMessage
                font.pixelSize: theme.smallSize
                wrapMode: Text.WordWrap
                Layout.fillWidth: true
            }

            Label {
                text: qsTr("Version")
                color: theme.accent
                font.bold: true
                wrapMode: Text.WordWrap
                Layout.fillWidth: true
                Layout.topMargin: 8
            }

            // Enlace fijo, siempre visible (haya o no version nueva) -- a la
            // pagina del release, no a una descarga directa del .apk: Android
            // (Play Protect/Safe Browsing) se queda colgado al 100% con una
            // descarga directa iniciada fuera de un navegador real, algo que no
            // pasa si el usuario pincha "Descargar" desde la propia pagina.
            Label {
                text: updateChecker.updateAvailable
                    ? qsTr("Version %1 instalada -- hay una nueva: %2. <a href='%3'>Descargar</a>")
                          .arg(updateChecker.currentVersion).arg(updateChecker.latestVersion)
                          .arg(updateChecker.releaseUrl)
                    : qsTr("Version %1 instalada. <a href='%2'>Ver ultima version en GitHub</a>")
                          .arg(updateChecker.currentVersion).arg(updateChecker.releaseUrl)
                textFormat: Text.RichText
                onLinkActivated: (link) => Qt.openUrlExternally(link)
                wrapMode: Text.WordWrap
                color: theme.foreground
                Layout.fillWidth: true
            }

            // Oculto por completo si no hay hardware/huellas registradas (o en
            // escritorio, donde biometric.available siempre es false -- ver
            // BiometricBridge.cpp).
            RowLayout {
                visible: biometric.available && (controller.loggedIn || biometric.enabled)
                Layout.fillWidth: true
                Layout.topMargin: 8

                Label {
                    text: biometric.enabled ? qsTr("Inicio de sesión con huella (%1)").arg(biometric.username)
                                            : qsTr("Inicio de sesión con huella")
                    color: theme.foreground
                    Layout.fillWidth: true
                }

                Switch {
                    id: biometricSwitch
                    checked: biometric.enabled
                    onClicked: {
                        // El clic ya cambio "checked" localmente y rompio el
                        // binding -- se restaura de inmediato para que el
                        // interruptor siempre refleje biometric.enabled de
                        // verdad, y la accion de activar/desactivar depende
                        // del estado anterior, no del visual a medio cambiar.
                        var wasEnabled = biometric.enabled
                        checked = Qt.binding(function() {
                            return biometric.enabled
                        })
                        if (wasEnabled) biometric.disable()
                        else biometricPasswordDialog.open()
                    }
                }
            }

            Label {
                id: biometricErrorLabel
                visible: text.length > 0
                wrapMode: Text.WordWrap
                Layout.fillWidth: true
                color: "#ff6b6b"
            }
        }
    }
}
