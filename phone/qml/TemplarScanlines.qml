import QtQuick

// Lineas de barrido de un monitor antiguo, muy tenues. Una imagen de 1x3
// repetida: no cuesta nada dibujarla y no recibe toques.
Image {
    source: "assets/scanlines.png"
    fillMode: Image.Tile
    smooth: false
    opacity: 0.22
}
