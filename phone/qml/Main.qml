import QtQuick
import QtQuick.Controls
import QtQuick.Layouts
import QtQuick.Window

ApplicationWindow {
    id: window

    // --- Tamano de ventana ---
    // En Android/iOS la ventana YA es la pantalla del movil -- pedir un
    // tamano tipo "movil medio" ahi (pensado para simular un movil DENTRO
    // de un monitor de escritorio) la encoge a una fraccion de si misma en
    // vez de ocupar la pantalla entera. isMobilePlatform separa ambos
    // casos. En movil NO se fija width/height a mano (ni Screen.width
    // tampoco -- eso es el alto FISICO total de la pantalla, e incluye el
    // area de las barras del sistema, asi que forzarlo corta el contenido
    // por abajo): se deja sin asignar para que la plataforma reserve ella
    // misma el area realmente disponible bajo la barra de estado y encima
    // de la de navegacion, igual que hace cualquier app Android normal. En
    // escritorio se mantiene la simulacion de tamano de movil de siempre.
    readonly property bool isMobilePlatform: Qt.platform.os === "android" || Qt.platform.os === "ios"

    readonly property real minWindowWidth: 320
    readonly property real maxWindowWidth: 480
    readonly property real phoneAspectRatio: 19.5 / 9

    width: isMobilePlatform ? undefined
        : Math.max(minWindowWidth, Math.min(maxWindowWidth, Screen.desktopAvailableWidth * 0.28))
    height: isMobilePlatform ? undefined
        : Math.min(Screen.desktopAvailableHeight * 0.85, width * phoneAspectRatio)

    // Sin esto, la ventana sigue siendo redimensionable aunque le pidamos
    // un tamano inicial concreto -- y la mayoria de gestores de ventanas en
    // mosaico (Hyprland, i3, sway...) tilean cualquier ventana redimensionable
    // como una mas, ignorando el tamano pedido. minimumSize == maximumSize
    // es la convencion estandar en Linux para decir "esta ventana es de
    // tamano fijo, tratala como flotante", y la mayoria de esos gestores la
    // respetan. En movil no aplica: la ventana no es flotante ni se puede
    // redimensionar de todos modos.
    minimumWidth: isMobilePlatform ? undefined : width
    maximumWidth: isMobilePlatform ? undefined : width
    minimumHeight: isMobilePlatform ? undefined : height
    maximumHeight: isMobilePlatform ? undefined : height

    // Letra de toda la app: los controles la heredan de aqui. El tamano se elige
    // en Ajustes.
    font.family: theme.fontFamily
    font.pixelSize: theme.uiSize
    color: theme.background

    // Para los controles que se usan tal cual (casillas, desplegables...).
    palette {
        window: theme.background
        windowText: theme.foreground
        base: theme.background
        text: theme.foreground
        button: theme.background
        buttonText: theme.accent
        light: Qt.alpha(theme.accent, 0.3)
        midlight: Qt.alpha(theme.accent, 0.2)
        mid: theme.accent
        dark: theme.accent
        highlight: theme.accent
        highlightedText: theme.background
    }

    // La app ocupa la pantalla entera, tambien detras de la barra de estado. Lo
    // que no puede quedar tapado se aparta con safeTop/safeBottom; por eso los
    // margenes automaticos de ApplicationWindow van a cero.
    flags: isMobilePlatform
        ? Qt.Window | Qt.ExpandedClientAreaHint | Qt.NoTitleBarBackgroundHint : Qt.Window
    topPadding: 0
    bottomPadding: 0
    readonly property real safeTop: stackView.SafeArea.margins.top
    readonly property real safeBottom: stackView.SafeArea.margins.bottom

    visible: true
    title: "Templar"

    // Boton/gesto "atras" de Android: sin esto, Qt trata el evento como un
    // cierre de ventana normal y la app entera se sale en vez de navegar.
    // Los Dialog/Popup (SettingsDialog, NewChatDialog, ...) no necesitan
    // nada aparte -- QtQuick Controls ya los cierra solo con el boton atras
    // (closePolicy: Popup.CloseOnEscape se dispara tambien con Key_Back).
    // Dentro de un chat (depth > 2) se vuelve a la lista. En la lista la app
    // pasa a segundo plano en vez de cerrarse: cerrarla corta la conexion y
    // deja de recibir mensajes. En el login se sale normalmente. Solo en
    // movil: en escritorio la X cierra sin mas.
    onClosing: (close) => {
        if (isMobilePlatform && stackView.depth > 2) {
            close.accepted = false
            stackView.pop()
        } else if (isMobilePlatform && controller.loggedIn) {
            close.accepted = false
            controller.moveToBackground()
        }
    }

    // Contenedor de navegacion: cada "pantalla principal" (login, lista de
    // chats, chat en concreto) es una Page que se push()/pop() aqui encima,
    // en vez de una ventana nueva -- en movil solo hay UNA ventana. Las
    // "ventanas pequenas" (ajustes, nuevo chat/grupo) mas adelante seran
    // Dialog/Drawer flotando sobre la pagina activa, no pantallas del stack.
    StackView {
        id: stackView
        anchors.fill: parent
        initialItem: "LoginPage.qml"
    }

    function openConversation(key, name, isGroup) {
        while (stackView.depth > 3) stackView.pop(StackView.Immediate)  // ficha del chat
        if (stackView.currentItem && stackView.currentItem.peerKey === key) return
        while (stackView.depth > 2) stackView.pop(StackView.Immediate)
        stackView.push("ChatPage.qml", { peerName: name, peerKey: key, isGroup: isGroup })
    }

    ConfirmDialog {
        id: certificateDialog
        property bool changed: false
        property string server: ""
        // Sin tocar fuera por accidente: hay que decidir.
        closePolicy: Popup.CloseOnEscape
        tint: changed ? "#ff6b6b" : theme.accent
        title: changed ? qsTr("EL CERTIFICADO HA CAMBIADO") : qsTr("Servidor sin verificar")
        message: (changed
            ? qsTr("%1 presenta un certificado distinto al de siempre. Puede que se haya reinstalado el servidor, o que alguien este interceptando la conexion para quedarse con tu contraseña. No sigas sin preguntar a quien lo administra.")
            : qsTr("Es la primera vez que te conectas a %1 y su certificado no lo avala ninguna autoridad. Comprueba con quien lo administra que la huella es esta."))
            .arg(server)
        confirmText: qsTr("Confiar y conectar")
        onAccepted: controller.acceptCertificate()
        onRejected: controller.rejectCertificate()
    }

    LinkCodeDialog { id: linkCodeDialog }
    LinkApproveDialog { id: linkApproveDialog }

    Connections {
        target: controller
        function onLinkCodeChanged() {
            if (controller.linkCode !== "") linkCodeDialog.open()
            else linkCodeDialog.close()
        }
        function onLinkRequestChanged() {
            const request = controller.linkRequest
            if (request.id === linkApproveDialog.requestId && linkApproveDialog.visible) return
            linkApproveDialog.close()
            linkApproveDialog.requestId = request.id
            linkApproveDialog.deviceName = request.name
            if (request.id !== 0) linkApproveDialog.open()
        }
        // La sesion sobrevive a los cortes de red: solo se vuelve al login al
        // salir de verdad.
        function onLoggedInChanged() {
            if (!controller.loggedIn) stackView.pop(null)
        }
        function onOpenConversationRequested(key, name, isGroup) {
            window.openConversation(key, name, isGroup)
        }
        function onRemovedFromGroup(key) {
            if (stackView.depth < 3 || stackView.currentItem.peerKey !== key) return
            while (stackView.depth > 2) stackView.pop(StackView.Immediate)
        }
        function onCertificatePrompt(server, fingerprint, changed) {
            certificateDialog.server = server
            certificateDialog.detail = "SHA-256  " + fingerprint
            certificateDialog.changed = changed
            certificateDialog.open()
        }
    }
}
