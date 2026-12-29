import QtQuick
import QtQuick.Controls
import QtQuick.Layouts

// Calco movil de EmojiPicker.cpp/.hpp del escritorio: mismas categorias y
// listas de emojis, pero como Popup de QML en vez de QWidget con
// Qt::Popup -- mismo comportamiento (se cierra solo al pulsar fuera o
// pulsar Escape), sin necesidad de una ventana nativa aparte. No incluye
// ningun asset de imagen propio: solo inserta el caracter unicode, la
// fuente de emoji del sistema es quien decide como se dibuja.
Popup {
    id: popup

    signal emojiSelected(string emoji)

    width: Math.min(parent ? parent.width - 16 : 360, 400)
    height: 320
    modal: false
    focus: true
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

    background: Rectangle {
        color: theme.background
        border.color: theme.accent
        border.width: 1
    }

    // Mismo set curado y mismo orden que kCategories en EmojiPicker.cpp.
    readonly property var categories: [
        { title: qsTr("Caras"), emojis: "😀 😃 😄 😁 😆 😅 🤣 😂 🙂 🙃 😉 😊 😇 🥰 😍 🤩 😘 😋 😛 😜 🤪 🤑 🤗 🤭 🤫 🤔 😐 😑 😶 🙄 😏 😴 🤤 😪 😮 😲 🥺 😢 😭 😤 😡 🤯 🥳 😎 🤓 🥵 🥶 😷 🤒".split(" ") },
        { title: qsTr("Gestos"), emojis: "👍 👎 👌 ✌️ 🤞 🤟 🤘 👋 🤙 💪 🙏 👏 🙌 🤝 👊 ✊ 👆 👇 👉 👈 🖐️ ✋ 🤚 💅 🤦 🤷".split(" ") },
        { title: qsTr("Amor"), emojis: "❤️ 🧡 💛 💚 💙 💜 🖤 🤍 🤎 💔 💕 💞 💓 💗 💖 💘 💝 💟".split(" ") },
        { title: qsTr("Animales"), emojis: "🐶 🐱 🐭 🐹 🐰 🦊 🐻 🐼 🐨 🐯 🦁 🐮 🐷 🐸 🐵 🐔 🐧 🐦 🦆 🦉 🦄 🐴 🐝 🐛 🦋 🐌 🐢 🐍 🐙 🐬 🐳 🐘 🦒 🌵 🌲 🌸 🌻 🌈 ☀️ 🌙 ⭐ ⚡ 🔥 💧 ❄️".split(" ") },
        { title: qsTr("Comida"), emojis: "🍏 🍎 🍌 🍉 🍇 🍓 🍒 🍑 🥭 🍍 🥑 🍆 🍕 🍔 🍟 🌭 🥪 🌮 🌯 🍣 🍜 🍝 🍿 🍩 🍪 🎂 🍰 🍫 🍬 🍭 🍺 🍻 🍷 🍹 ☕ 🍵".split(" ") },
        { title: qsTr("Actividades"), emojis: "⚽ 🏀 🏈 ⚾ 🎾 🏐 🏓 🎮 🎲 🎯 🎳 🎸 🎧 🎨 🎬 🏆 🥇 🎉 🎊 🎁 🎈".split(" ") },
        { title: qsTr("Objetos"), emojis: "💡 📱 💻 ⌨️ 🖥️ 🖨️ 📷 📸 🔋 🔌 💰 💵 💎 🔧 🔨 🔒 🔑 📌 📎 ✂️ 📝 📅 ⏰ ⌚".split(" ") },
        { title: qsTr("Simbolos"), emojis: "✅ ❌ ❓ ❗ ⚠️ 🚫 ♻️ 🔴 🟠 🟡 🟢 🔵 🟣 ⚪ ⚫ ➕ ➖ ➗ ✖️ 💯 🆗 🆕".split(" ") }
    ]

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 4
        spacing: 4

        TabBar {
            id: tabBar
            Layout.fillWidth: true
            background: Rectangle { color: "transparent" }

            Repeater {
                model: popup.categories
                TabButton {
                    id: tabButton
                    text: modelData.title
                    font.family: theme.fontFamily
                    font.pixelSize: 10
                    contentItem: Text {
                        text: tabButton.text
                        font: tabButton.font
                        color: theme.foreground
                        horizontalAlignment: Text.AlignHCenter
                        verticalAlignment: Text.AlignVCenter
                        elide: Text.ElideRight
                    }
                    background: Rectangle {
                        color: "transparent"
                        Rectangle {
                            anchors.bottom: parent.bottom
                            width: parent.width
                            height: 2
                            color: theme.accent
                            visible: tabButton.checked
                        }
                    }
                }
            }
        }

        StackLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            currentIndex: tabBar.currentIndex

            Repeater {
                model: popup.categories

                GridView {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    cellWidth: 46
                    cellHeight: 46
                    clip: true
                    model: modelData.emojis

                    delegate: ItemDelegate {
                        width: 46
                        height: 46

                        contentItem: Text {
                            text: modelData
                            font.pixelSize: 26
                            horizontalAlignment: Text.AlignHCenter
                            verticalAlignment: Text.AlignVCenter
                        }
                        background: Rectangle {
                            color: parent.hovered || parent.down ? theme.accent : "transparent"
                            opacity: 0.3
                        }
                        onClicked: {
                            popup.emojiSelected(modelData)
                            popup.close()
                        }
                    }
                }
            }
        }
    }
}
