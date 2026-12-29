import QtQuick
import QtQuick.Controls

// Mismo aspecto que QPushButton en el cliente de escritorio (ver
// "QPushButton" / ":hover" / ":pressed" en client/src/Theme.cpp): fondo
// transparente con borde y texto de color de acento en reposo, se rellena
// de acento con texto de fondo al pasar el raton, y de "foreground" con
// texto de fondo al pulsar. Colores leidos de "theme" (ThemeController,
// expuesto globalmente desde main.cpp) en vez de fijos, para que Ajustes
// pueda cambiarlos en caliente en toda la app.
Button {
    id: control

    property color tint: theme.accent
    property bool filled: false   // accion principal: relleno en reposo

    // 48 es el minimo que recomienda Android para acertar con el dedo.
    implicitWidth: Math.max(48, contentItem.implicitWidth + 24)
    implicitHeight: 48

    hoverEnabled: true
    font.family: theme.fontFamily
    font.pixelSize: theme.uiSize

    // Sin esto, tocar CUALQUIER boton le roba el foco al campo de texto
    // activo -- y en Android perder el foco de un campo de texto cierra el
    // teclado en pantalla al momento. Los botones de esta app viven casi
    // siempre al lado de un TextField (enviar, emoji, adjuntar...), asi que
    // nunca deberian quedarse con el foco de teclado.
    focusPolicy: Qt.NoFocus

    contentItem: Text {
        text: control.text
        font: control.font
        // Solo fondo relleno al pulsar: "hovered" se queda activo en tactil
        // tras levantar el dedo y el boton parecia seguir pulsado.
        color: control.down || control.filled ? theme.background : control.tint
        opacity: control.enabled ? 1 : 0.4
        elide: Text.ElideRight
        horizontalAlignment: Text.AlignHCenter
        verticalAlignment: Text.AlignVCenter
    }

    background: Rectangle {
        color: control.down ? theme.foreground
             : control.filled ? control.tint
             : control.hovered ? Qt.alpha(control.tint, 0.15) : "transparent"
        opacity: control.enabled ? 1 : 0.4
        border.color: control.tint
        border.width: control.flat ? 0 : 1
    }
}
