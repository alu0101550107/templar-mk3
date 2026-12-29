// Vincular un segundo dispositivo con las ventanas de verdad: el codigo sale en
// uno, se escribe en el otro, y a partir de ahi los dos ensenan lo mismo.
// Uso: templar_link_smoke <puerto de un templar_server en 127.0.0.1>
#include <QApplication>
#include <QDir>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QTest>
#include <QTextEdit>
#include <iostream>

#include "LinkDialogs.hpp"
#include "MainWindow.hpp"
#include "NewChatHelper.hpp"
#include "SettingsDialog.hpp"
#include "templar/crypto/Identity.hpp"

using namespace templar::client;

namespace {
int failures = 0;
void check(bool ok, const char* what) {
  std::cout << (ok ? "[OK] " : "[FAIL] ") << what << std::endl;
  if (!ok) ++failures;
}
template <class F>
bool waitFor(F f, int ms = 10000) { return QTest::qWaitFor(f, ms); }

void fillLogin(MainWindow& w, const QString& port, const QString& user) {
  w.findChild<QLineEdit*>("hostEdit")->setText("127.0.0.1");
  w.findChild<QLineEdit*>("portEdit")->setText(port);
  w.findChild<QLineEdit*>("usernameEdit")->setText(user);
  w.findChild<QLineEdit*>("passwordEdit")->setText("password123");
}
QListWidgetItem* entry(MainWindow& w, const QString& key) {
  auto* list = w.findChild<QListWidget*>("conversationList");
  for (int i = 0; i < list->count(); ++i)
    if (list->item(i)->data(Qt::UserRole).toString() == key) return list->item(i);
  return nullptr;
}
void open(MainWindow& w, const QString& key) {
  if (auto* item = entry(w, key)) w.findChild<QListWidget*>("conversationList")->setCurrentItem(item);
}
QString chat(MainWindow& w) { return w.findChild<QTextEdit*>("chatView")->toPlainText(); }
void say(MainWindow& w, const QString& text) {
  w.findChild<QLineEdit*>("messageEdit")->setText(text);
  w.findChild<QPushButton*>("sendButton")->click();
}
}  // namespace

int main(int argc, char* argv[]) {
  templar::crypto::initSodium();
  QApplication app(argc, argv);
  if (argc != 2) return 2;
  QStandardPaths::setTestModeEnabled(true);
  auto fresh = [](const char* name) {
    QApplication::setApplicationName(name);
    QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)).removeRecursively();
  };
  const QString port = argv[1];
  fresh("templar_link_b");
  MainWindow bob;
  fresh("templar_link_a1");
  MainWindow first;
  fresh("templar_link_a2");
  MainWindow second;
  for (MainWindow* w : {&bob, &first, &second}) w->show();

  fillLogin(bob, port, "l_bob");
  clickWhenEnabled(&bob, "registerButton");
  fillLogin(first, port, "l_ana");
  clickWhenEnabled(&first, "registerButton");
  waitForChatPage(&bob);
  waitForChatPage(&first);
  startChatViaDialog(&first, "l_bob");
  waitFor([&] { return entry(first, "l_bob") != nullptr; });
  open(first, "l_bob");
  say(first, "antes de vincular");
  waitFor([&] { return chat(first).contains("antes de vincular"); });

  fillLogin(second, port, "l_ana");
  clickWhenEnabled(&second, "loginButton");
  LinkCodeDialog* codeDialog = nullptr;
  LinkApproveDialog* approve = nullptr;
  check(waitFor([&] {
          codeDialog = second.findChild<LinkCodeDialog*>();
          approve = first.findChild<LinkApproveDialog*>();
          return codeDialog && approve;
        }),
        "sale el codigo en el nuevo y la pregunta en el otro");
  if (!codeDialog || !approve) return 1;
  const QString code = codeDialog->findChild<QLabel*>("linkCodeLabel")->text();
  auto* edit = approve->findChild<QLineEdit*>("linkCodeEdit");
  auto* button = approve->findChild<QPushButton*>("linkApproveButton");
  edit->setText("ZZZZ-ZZZZ-ZZZZ");
  button->click();
  check(approve->isVisible() && code.size() == 14, "un codigo equivocado no cierra la pregunta");
  edit->setText(code);
  button->click();
  check(waitForChatPage(&second) &&
            waitFor([&] { return !second.findChild<LinkCodeDialog*>() && !first.findChild<LinkApproveDialog*>(); }),
        "con el bueno entra y se cierran los dos avisos");
  check(waitFor([&] { return entry(second, "l_bob") != nullptr; }), "la conversacion aparece en el nuevo");
  open(second, "l_bob");
  check(chat(second).contains("antes de vincular"), "con su historial");

  say(second, "desde el segundo");
  check(waitFor([&] { return chat(first).contains("desde el segundo"); }) &&
            chat(second).contains("desde el segundo"),
        "lo escrito en uno sale en el otro");

  // Los dos con otra conversacion delante: no leido en ambos, y leerlo en uno lo quita del otro.
  open(first, "l_ana");
  open(second, "l_ana");
  open(bob, "l_ana");
  say(bob, "hola a los dos");
  auto unread = [&](MainWindow& w) { return entry(w, "l_bob") && entry(w, "l_bob")->text().endsWith("(1)"); };
  check(waitFor([&] { return unread(first) && unread(second); }),
        "un mensaje nuevo cuenta como no leido en los dos");
  open(first, "l_bob");
  check(waitFor([&] { return entry(second, "l_bob") && entry(second, "l_bob")->text() == "l_bob"; }),
        "leerlo en uno lo marca leido en el otro");

  // Un archivo en las notas propias viaja al otro dispositivo.
  QTemporaryFile file(QDir::tempPath() + "/templar_link_XXXXXX.txt");
  (void)file.open();
  file.write("contenido");
  file.flush();
  open(first, "l_ana");
  QMetaObject::invokeMethod(&first, "startOutgoingFileTransfer", Q_ARG(QString, file.fileName()));
  check(waitFor([&] { return chat(second).contains("Descargar"); }) && !chat(first).contains("Descargar"),
        "un archivo propio se puede descargar en el otro");

  // Quitar el segundo desde Ajustes del primero.
  QTimer::singleShot(200, [&] {
    auto* settings = first.findChild<SettingsDialog*>();
    if (!settings) return;
    auto* list = settings->findChild<QListWidget*>("deviceList");
    auto* remove = settings->findChild<QPushButton*>("removeDeviceButton");
    check(list->count() == 2, "Ajustes ensena los dos dispositivos");
    for (int i = 0; i < list->count(); ++i) {
      list->setCurrentRow(i);
      if (remove->isEnabled()) break;
    }
    QTimer::singleShot(200, [] {
      if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget()))
        box->button(QMessageBox::Yes)->click();
    });
    remove->click();
    check(waitFor([&] { return list->count() == 1; }), "y permite quitar el otro");
    settings->reject();
  });
  QMetaObject::invokeMethod(&first, "onSettingsClicked");
  check(waitFor([&] { return second.findChild<QPushButton*>("loginButton")->isVisible(); }),
        "el dispositivo quitado vuelve a la pantalla de entrada");
  return failures == 0 ? 0 : 1;
}
