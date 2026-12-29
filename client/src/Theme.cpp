#include "Theme.hpp"

#include <QSettings>
#include <algorithm>
#include <utility>

namespace templar::client {

Theme Theme::defaults() {
  Theme t;
  t.background = QColor("#0a0a0a");
  t.foreground = QColor("#d8d8d8");
  t.accent = QColor("#33ff33");
  t.ownMessage = QColor("#33ff66");
  t.peerMessage = QColor("#4da6ff");
  t.systemMessage = QColor("#888888");
  t.fontFamily = "JetBrains Mono";
  return t;
}

Theme Theme::load() {
  QSettings settings;
  Theme d = defaults();
  Theme t;
  settings.beginGroup("theme");
  t.background = QColor(settings.value("background", d.background.name()).toString());
  t.foreground = QColor(settings.value("foreground", d.foreground.name()).toString());
  t.accent = QColor(settings.value("accent", d.accent.name()).toString());
  t.ownMessage = QColor(settings.value("ownMessage", d.ownMessage.name()).toString());
  t.peerMessage = QColor(settings.value("peerMessage", d.peerMessage.name()).toString());
  t.systemMessage = QColor(settings.value("systemMessage", d.systemMessage.name()).toString());
  t.fontFamily = settings.value("fontFamily", d.fontFamily).toString();
  t.textSize = std::clamp(settings.value("fontPixelSize", d.textSize).toInt(), kMinTextSize, kMaxTextSize);
  settings.endGroup();

  // Si algun color guardado esta corrupto/vacio, no dejar la UI con colores
  // invalidos -- cae de vuelta al valor por defecto de ese campo.
  if (!t.background.isValid()) t.background = d.background;
  if (!t.foreground.isValid()) t.foreground = d.foreground;
  if (!t.accent.isValid()) t.accent = d.accent;
  if (!t.ownMessage.isValid()) t.ownMessage = d.ownMessage;
  if (!t.peerMessage.isValid()) t.peerMessage = d.peerMessage;
  if (!t.systemMessage.isValid()) t.systemMessage = d.systemMessage;
  if (t.fontFamily.isEmpty()) t.fontFamily = d.fontFamily;

  return t;
}

void Theme::save() const {
  QSettings settings;
  settings.beginGroup("theme");
  settings.setValue("background", background.name());
  settings.setValue("foreground", foreground.name());
  settings.setValue("accent", accent.name());
  settings.setValue("ownMessage", ownMessage.name());
  settings.setValue("peerMessage", peerMessage.name());
  settings.setValue("systemMessage", systemMessage.name());
  settings.setValue("fontFamily", fontFamily);
  settings.setValue("fontPixelSize", textSize);
  settings.endGroup();
}

QString Theme::toQss() const {
  // Mismo lenguaje que el cliente movil: terminal, sin esquinas redondeadas,
  // y el relleno solo para la accion principal (propiedad "filled").
  QString qss = R"(
QWidget {
  background-color: @bg; color: @fg;
  font-family: "@font", "JetBrains Mono", monospace; font-size: @uipx;
  selection-background-color: @accent; selection-color: @bg;
}
QLabel { background: transparent; border: none; }
QLabel[role="title"] { color: @accent; font-size: 38px; font-weight: bold; }
QLabel[role="heading"] { color: @accent; font-weight: bold; }
QLabel[role="peer"] { color: @peer; font-weight: bold; }
QLabel[role="dim"] { color: @dim; font-size: @smallpx; }
QLabel[role="error"] { color: #ff6b6b; font-weight: bold; }
QLabel[role="code"] { color: @accent; font-size: 30px; font-weight: bold; }
QDialogButtonBox { dialogbuttonbox-buttons-have-icons: 0; }
QLineEdit, QListWidget, QComboBox, QTextEdit {
  background-color: rgba(0, 0, 0, 140); color: @fg;
  border: 1px solid @accent; border-radius: 0; padding: 7px;
}
QLineEdit:disabled, QComboBox:disabled { border-color: #444444; color: #666666; }
QComboBox QAbstractItemView { border: 1px solid @accent; }
QListWidget::item { padding: 5px; }
QListWidget::item:hover { background-color: @wash; }
QListWidget::item:selected { background-color: @accent; color: @bg; }
QPushButton {
  background-color: transparent; color: @accent;
  border: 1px solid @accent; border-radius: 0; padding: 7px 8px;
}
QPushButton:hover:!disabled, QPushButton:focus { background-color: @wash; }
QPushButton[filled="true"]:!disabled { background-color: @accent; color: @bg; }
QPushButton:pressed:!disabled { background-color: @fg; color: @bg; }
QPushButton[flat="true"] { border: none; }
QPushButton:disabled { color: #555555; border-color: #444444; }
QWidget#sidebar, QWidget#loginColumn, QWidget#chatHeader, QWidget#searchBarWidget,
QWidget#replyBarWidget { background: transparent; }
QListWidget#conversationList { background: transparent; border: none; padding: 0; }
QFrame#composer { background-color: rgba(0, 0, 0, 140); border: 1px solid @accent; }
QFrame#composer[inactive="true"] { border-color: #444444; }
QFrame#composer QLineEdit { background: transparent; border: none; padding: 7px 7px 7px 0; }
QFrame#composer QLabel { color: @own; }
QTextEdit#chatView { background: transparent; border: none; padding: 0; }
QFrame[role="rule"] { background-color: @accent; border: none; }
QSplitter::handle { background-color: @accent; }
QProgressBar { border: 1px solid @accent; border-radius: 0; text-align: center; background: transparent; }
QProgressBar::chunk { background-color: @wash; }
QScrollBar:vertical { background: transparent; width: 8px; margin: 0; }
QScrollBar::handle:vertical { background: @wash; min-height: 32px; }
QScrollBar::handle:vertical:hover { background: @accent; }
QScrollBar::add-line, QScrollBar::sub-line { height: 0; width: 0; }
QScrollBar::add-page, QScrollBar::sub-page { background: transparent; }
QMenu, QToolTip { background-color: @bg; color: @fg; border: 1px solid @accent; }
QMenu::item { padding: 6px 18px; }
QMenu::item:selected { background-color: @accent; color: @bg; }
QTabWidget::pane { border: 1px solid @accent; }
QTabBar::tab { color: @dim; padding: 6px 10px; border-bottom: 2px solid transparent; }
QTabBar::tab:selected { color: @accent; border-bottom-color: @accent; }
)";
  const std::pair<const char*, QString> values[] = {
      {"@smallpx", QString::number(smallSize()) + "px"},
      {"@uipx", QString::number(uiSize()) + "px"},
      {"@accent", accent.name()},
      {"@wash", QString("rgba(%1, %2, %3, 38)").arg(accent.red()).arg(accent.green()).arg(accent.blue())},
      {"@peer", peerMessage.name()},
      {"@font", fontFamily},
      {"@own", ownMessage.name()},
      {"@dim", systemMessage.name()},
      {"@bg", background.name()},
      {"@fg", foreground.name()},
  };
  for (const auto& [name, value] : values) qss.replace(QLatin1String(name), value);
  return qss;
}

}  // namespace templar::client
