#pragma once

#include <QApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QLineEdit>
#include <QPushButton>
#include <QString>
#include <QTest>
#include <QTimer>

// Abre el NewChatDialog real de `window` (pulsando su boton "Nuevo chat") y lo
// rellena/acepta desde un QTimer, porque exec() bloquea hasta que se cierra.
inline void startChatViaDialog(QWidget* window, const QString& peer) {
  QTimer::singleShot(200, [peer] {
    for (QWidget* w : QApplication::topLevelWidgets()) {
      auto* d = qobject_cast<QDialog*>(w);
      if (!d) continue;
      auto* edit = d->findChild<QLineEdit*>("newChatUserEdit");
      auto* buttons = d->findChild<QDialogButtonBox*>("newChatDialogButtons");
      if (!edit || !buttons) continue;
      edit->setText(peer);
      buttons->button(QDialogButtonBox::Ok)->click();
      return;
    }
  });
  window->findChild<QPushButton*>("newChatButton")->click();
}

// Pulsa un boton en cuanto este activo. Registrarse e iniciar sesion quedan
// desactivados mientras hay una peticion en vuelo, y Argon2 tarda lo que tarda:
// una espera fija falla con el equipo cargado.
inline void clickWhenEnabled(QWidget* window, const char* buttonName) {
  auto* button = window->findChild<QPushButton*>(buttonName);
  if (QTest::qWaitFor([button] { return button->isEnabled(); }, 10000)) button->click();
}

// Espera a que el inicio de sesion termine (el chat ya esta en pantalla).
inline bool waitForChatPage(QWidget* window) {
  auto* newChat = window->findChild<QPushButton*>("newChatButton");
  return QTest::qWaitFor([newChat] { return newChat->isVisible() && newChat->isEnabled(); }, 10000);
}
