import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Pagina raiz del StackView (ver Main.qml). "controller" es el
// ClientController expuesto como contexto global desde main.cpp -- toda la
// logica de red/cripto/persistencia vive ahi (ver
// phone/src/ClientController.cpp), esta pagina solo lee sus propiedades y
// llama a sus metodos, igual que MainWindow::onConnectClicked/
// onRegisterClicked/onLoginClicked en el cliente de escritorio pero
// separando vista y logica en vez de mezclarlas en la misma clase.
//
// Mismo aspecto que el cliente de escritorio: colores/fuente de
// Theme::defaults() (client/src/Theme.cpp) y el mismo fondo desenfocado que
// loginBackground_ (ver TemplarBackground.qml).
Page {
    id: page
    title: "Templar"
    background: null  // TemplarBackground de abajo ya cubre toda la pagina

    // controller.errorText es de solo lectura (ver ClientController.hpp) --
    // los errores de la huella (que no pasan por ClientController en
    // absoluto) necesitan su propio sitio donde guardarse.
    property string biometricError: ""
    property bool usedBiometric: false
    property bool alertsOff: false

    function refreshAlerts() {
        // Sin ninguna cuenta usada aun no hay avisos que echar en falta.
        alertsOff = controller.backgroundAlerts && !controller.alertsArmed()
                    && controller.rememberedUsername().length > 0
    }

    function signIn() {
        usedBiometric = false
        biometricError = ""
        controller.login(hostField.text, userField.text, passField.text)
    }

    // Navega en cuanto un login termina bien -- separado de "loggedIn" (que
    // tambien se pondria a true al restaurar sesion en un futuro arranque
    // automatico) para no disparar una navegacion no deseada en ese caso.
    Connections {
        target: controller
        function onLoggedInChanged() { page.refreshAlerts() }
        function onBackgroundAlertsChanged() { page.refreshAlerts() }
        function onAuthRejected() {
            if (!page.usedBiometric) return
            page.biometricError = qsTr("La huella es correcta, pero el servidor no acepta la contraseña guardada para '%1'. Entra escribiendola y vuelve a activar la huella en Ajustes.").arg(biometric.username)
        }
        function onLoginSucceeded() {
            page.biometricError = ""
            passField.clear()
            page.StackView.view.push("ChatListPage.qml")
        }
    }

    // La contraseña guardada es de una cuenta concreta: se entra en esa, sea
    // cual sea la ultima que se haya usado.
    Connections {
        target: biometric
        function onUnlockFinished(success, password, errorMessage) {
            if (success) {
                page.biometricError = ""
                page.usedBiometric = true
                hostField.text = biometric.server
                userField.text = biometric.username
                controller.login(biometric.server, biometric.username, password)
            } else if (errorMessage === "INVALIDATED") {
                page.biometricError = qsTr("Han cambiado las huellas del telefono. Entra con tu contraseña y vuelve a activar la huella en Ajustes.")
            } else if (errorMessage !== "CANCELLED") {
                page.biometricError = errorMessage
            }
        }
    }

    // Precarga servidor/usuario del ultimo login -- la contrasena nunca se
    // recuerda (ver el comentario de rememberedServerAddress en
    // ClientController.hpp), asi que solo ahorra tener que retocar esos dos
    // campos cada vez, no un login de un solo toque.
    Component.onCompleted: {
        var savedHost = controller.rememberedServerAddress()
        if (savedHost.length > 0) hostField.text = savedHost
        var savedUser = controller.rememberedUsername()
        if (savedUser.length > 0) userField.text = savedUser
        biometric.adopt(savedUser, savedHost)
        refreshAlerts()
    }

    SettingsDialog {
        id: settingsDialog
    }

    TemplarBackground {
        anchors.fill: parent
        logoOpacity: 0.28
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 24
        anchors.topMargin: 24 + (page.ApplicationWindow.window ? page.ApplicationWindow.window.safeTop : 0)
        anchors.bottomMargin: 24 + (page.ApplicationWindow.window ? page.ApplicationWindow.window.safeBottom : 0)
        spacing: 16

        Label {
            text: "TEMPLAR"
            font.family: theme.fontFamily
            font.pixelSize: 34
            font.bold: true
            font.letterSpacing: 6
            color: theme.accent
            Layout.alignment: Qt.AlignHCenter
            Layout.topMargin: 12
            Layout.bottomMargin: 12
        }

        TemplarTextField {
            id: hostField
            placeholderText: qsTr("Servidor (host:puerto)")
            enabled: !controller.busy
            inputMethodHints: Qt.ImhUrlCharactersOnly | Qt.ImhNoAutoUppercase
            Layout.fillWidth: true
        }

        TemplarTextField {
            id: userField
            placeholderText: qsTr("Usuario")
            enabled: !controller.busy
            // Las mayusculas cuentan: que el teclado no ponga la primera solo.
            inputMethodHints: Qt.ImhNoAutoUppercase | Qt.ImhNoPredictiveText
            Layout.fillWidth: true
        }

        TemplarTextField {
            id: passField
            placeholderText: qsTr("Contraseña")
            echoMode: TextInput.Password
            enabled: !controller.busy
            onAccepted: page.signIn()
            Layout.fillWidth: true
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            TemplarButton {
                text: qsTr("Registrarse")
                enabled: !controller.busy
                Layout.fillWidth: true
                onClicked: controller.registerAccount(hostField.text, userField.text, passField.text)
            }
            TemplarButton {
                text: qsTr("Iniciar sesion")
                filled: true
                enabled: !controller.busy
                Layout.fillWidth: true
                onClicked: page.signIn()
            }
        }

        // Oculto si no hay huella activada.
        TemplarButton {
            text: qsTr("Entrar con huella como %1").arg(biometric.username)
            visible: biometric.available && biometric.enabled
            enabled: !controller.busy
            Layout.fillWidth: true
            onClicked: biometric.unlock()
        }

        // Mismo criterio que loginErrorLabel_ en el cliente de escritorio:
        // oculta mientras no haya error, texto en rojo cuando lo hay.
        Label {
            text: [controller.errorText, page.biometricError].filter(t => t.length > 0).join("\n\n")
            visible: text.length > 0
            wrapMode: Text.WordWrap
            color: "#ff6b6b"
            font.bold: true
            horizontalAlignment: Text.AlignHCenter
            Layout.fillWidth: true
        }

        Label {
            visible: page.alertsOff
            text: qsTr("Avisos apagados: no te enteraras de mensajes nuevos hasta que inicies sesion.")
            wrapMode: Text.WordWrap
            color: "#ffb347"
            font.pixelSize: theme.smallSize
            horizontalAlignment: Text.AlignHCenter
            Layout.fillWidth: true
        }

        // Aviso discreto de version nueva -- oculto salvo que
        // updateChecker (comprobado una vez al arrancar, en segundo plano)
        // encuentre un release mas nuevo que este binario. Nunca bloquea
        // nada ni interrumpe con un dialogo, solo un enlace.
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
        }

        Item { Layout.fillHeight: true }

        // Fila inferior: mismo patron que bottomRow en el cliente de
        // escritorio (MainWindow::MainWindow) -- el estado de conexion a la
        // izquierda (ocupa todo el ancho sobrante) y el boton de ajustes
        // pegado a la derecha, ambos en la misma fila.
        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            Label {
                text: controller.statusText
                wrapMode: Text.WordWrap
                font.pixelSize: theme.smallSize
                color: theme.foreground
                Layout.fillWidth: true
            }

            TemplarButton {
                text: "≡"
                font.pixelSize: 26
                onClicked: settingsDialog.open()
            }
        }
    }
}
