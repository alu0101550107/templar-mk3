// Maneja ClientController (lo que hay detras de las pantallas del movil) contra
// un servidor real, a traves de un intermediario que puede cortar la conexion o
// dejarla muda. Uso: templar_phone_smoke <puerto de un templar_server local>
#include <sodium.h>

#include <QFile>
#include <QGuiApplication>
#include <QImage>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>
#include <QUuid>
#include <iostream>

#include "ClientController.hpp"
#include "templar/crypto/Identity.hpp"

using templar::phone::ChatHistoryModel;
using templar::phone::ClientController;
using templar::phone::ConversationListModel;

namespace {
int failures = 0;
void check(bool ok, const char* what) {
  std::cout << (ok ? "[OK] " : "[FAIL] ") << what << std::endl;
  if (!ok) ++failures;
}
template <class F>
bool waitFor(F f, int ms = 10000) {
  return QTest::qWaitFor(f, ms);
}

class Proxy : public QObject {
 public:
  explicit Proxy(quint16 target) {
    server_.listen(QHostAddress::LocalHost);
    connect(&server_, &QTcpServer::newConnection, this, [this, target] {
      while (QTcpSocket* in = server_.nextPendingConnection()) {
        if (refuse) {
          in->abort();
          in->deleteLater();
          continue;
        }
        ++accepted;
        auto* out = new QTcpSocket(in);
        out->connectToHost(QHostAddress::LocalHost, target);
        sockets_ << in;
        auto mute = std::make_shared<bool>(false);
        mutes_ << mute;
        connect(in, &QTcpSocket::readyRead, out, [=] { auto d = in->readAll(); if (!*mute) out->write(d); });
        connect(out, &QTcpSocket::readyRead, in, [=] { auto d = out->readAll(); if (!*mute) in->write(d); });
        connect(in, &QTcpSocket::disconnected, out, [=] { out->abort(); });
        connect(out, &QTcpSocket::disconnected, in, [=] { in->disconnectFromHost(); });
      }
    });
  }
  QString address() const { return "127.0.0.1:" + QString::number(server_.serverPort()); }
  void cut() {
    for (auto& s : sockets_) if (s) s->abort();
  }
  // La conexion sigue "abierta" pero ya no pasa nada: lo que se ve al cambiar
  // de red.
  void mute() { for (auto& m : mutes_) *m = true; }
  bool refuse = false;
  int accepted = 0;

 private:
  QTcpServer server_;
  QList<QPointer<QTcpSocket>> sockets_;
  QList<std::shared_ptr<bool>> mutes_;
};

QStringList texts(ClientController& c, const QString& key) {
  c.setActiveConversation(key);
  auto* h = static_cast<ChatHistoryModel*>(c.historyObject());
  QStringList out;
  for (int i = 0; i < h->rowCount(); ++i) {
    if (h->data(h->index(i), ChatHistoryModel::KindRole).toInt() != 0)
      out << h->data(h->index(i), ChatHistoryModel::TextRole).toString();
  }
  c.clearActiveConversation();
  return out;
}
QVariant listData(ClientController& c, const QString& key, int role) {
  auto* m = static_cast<ConversationListModel*>(c.conversationsObject());
  for (int i = 0; i < m->rowCount(); ++i) {
    if (m->data(m->index(i), ConversationListModel::KeyRole).toString() == key)
      return role < 0 ? QVariant(i) : m->data(m->index(i), role);
  }
  return {};
}
}  // namespace

int main(int argc, char* argv[]) {
  templar::crypto::initSodium();
  QGuiApplication app(argc, argv);
  QGuiApplication::setApplicationName("templar_phone_smoke");
  QStandardPaths::setTestModeEnabled(true);  // nunca los datos reales
  if (argc != 2) return 2;
  const QString direct = QString("127.0.0.1:%1").arg(argv[1]);
  const QString tag = QUuid::createUuid().toString(QUuid::Id128).left(6);
  const QString alice = "alice_" + tag, bob = "bob_" + tag, carol = "carol_" + tag;
  const QString pw = "password123";

  Proxy proxy(static_cast<quint16>(atoi(argv[1])));
  ClientController a, b;

  a.registerAccount(proxy.address(), alice, pw);
  a.registerAccount(proxy.address(), alice, pw);  // doble pulsacion
  b.registerAccount(direct, bob, pw);
  check(waitFor([&] { return a.isOnline() && b.isOnline(); }) && proxy.accepted == 1,
        "registrarse inicia sesion solo, y la doble pulsacion no molesta");

  QString refusal;
  const auto spy = QObject::connect(&a, &ClientController::startChatFailed,
                                    [&](const QString& reason) { refusal = reason; });
  a.startChat("no_existe_nadie");
  check(waitFor([&] { return refusal.contains("no_existe_nadie"); }) &&
            !listData(a, "no_existe_nadie", -1).isValid() && a.errorText().isEmpty(),
        "un usuario inexistente se avisa y no crea chat");
  QObject::disconnect(spy);
  check(a.checkPassword(pw) && !a.checkPassword("otra cosa"),
        "la huella solo se activa con la contrasena de la sesion");

  a.startChat(bob);
  waitFor([&] { return listData(a, bob, -1).isValid(); });
  a.sendMessage(bob, "uno");
  a.sendMessage(bob, "dos");
  a.sendMessage(bob, "tres");
  check(waitFor([&] { return texts(b, alice).size() == 3; }) &&
            texts(b, alice) == QStringList({"uno", "dos", "tres"}) &&
            waitFor([&] { return texts(a, bob).size() == 3; }),
        "tres mensajes seguidos a un contacto nuevo llegan todos y en orden");
  check(listData(a, bob, ConversationListModel::PreviewRole).toString().endsWith("tres") &&
            listData(a, bob, -1).toInt() == 0,
        "la lista ensena el ultimo mensaje y pone el chat arriba");

  // --- Ficha del chat: enlaces, multimedia y documentos ---
  {
    QTemporaryDir dir;
    const QString photo = dir.filePath("playa.png"), report = dir.filePath("informe.pdf");
    QImage image(1200, 800, QImage::Format_RGB32);
    image.fill(Qt::darkGreen);
    image.save(photo);
    QFile pdf(report);
    (void)pdf.open(QIODevice::WriteOnly);
    pdf.write(QByteArray(100000, 'x'));
    pdf.close();
    auto sendOne = [&](const QString& path, int expected) {
      a.sendFile(bob, QUrl::fromLocalFile(path));
      return waitFor([&] { return b.chatAttachments(alice).size() == expected; }) &&
             waitFor([&] { return a.fileTransferStatus().isEmpty(); });
    };
    check(sendOne(photo, 1) && sendOne(report, 2) && a.chatAttachments(bob).size() == 2,
          "los archivos quedan en la ficha de los dos lados");
    const QVariantMap doc = b.chatAttachments(alice)[0].toMap(), pic = b.chatAttachments(alice)[1].toMap();
    check(doc["name"] == "informe.pdf" && !doc["media"].toBool() && pic["media"].toBool() &&
              !pic["own"].toBool() && !pic["local"].toBool() &&
              b.attachmentThumbnail(pic["id"].toDouble()).isEmpty(),
          "separa multimedia de documentos y sabe que falta por descargar");
    check(!a.attachmentThumbnail(a.chatAttachments(bob)[1].toMap()["id"].toDouble()).isEmpty(),
          "lo enviado tiene miniatura");
    b.openAttachment(pic["id"].toDouble());
    check(waitFor([&] { return b.chatAttachments(alice)[1].toMap()["local"].toBool(); }) &&
              b.attachmentThumbnail(pic["id"].toDouble()).startsWith("data:image/jpeg"),
          "al descargar una foto aparece su miniatura");
    // Lo enviado no guarda copia, pero se puede volver a bajar.
    a.openAttachment(a.chatAttachments(bob)[0].toMap()["id"].toDouble());
    check(waitFor([&] { return a.chatAttachments(bob)[0].toMap()["local"].toBool(); }),
          "lo que envie tambien se puede recuperar");
    a.sendMessage(bob, "mira https://a.example/x?y=1&z=2. y http://b.example, vale?");
    check(waitFor([&] { return b.chatLinks(alice).size() == 2; }) &&
              b.chatLinks(alice)[0].toMap()["url"] == "https://a.example/x?y=1&z=2" &&
              b.chatLinks(alice)[1].toMap()["url"] == "http://b.example",
          "los enlaces salen limpios de signos de puntuacion");
  }
  QTest::qWait(300);
  const int before = static_cast<int>(texts(a, bob).size());

  // --- Corte ---
  proxy.refuse = true;
  proxy.cut();
  check(waitFor([&] { return !a.isOnline(); }) && a.isLoggedIn() && texts(a, bob).size() == before,
        "un corte no cierra la sesion ni vacia los chats");
  check(!a.sendMessage(bob, "perdido") && texts(a, bob).size() == before,
        "sin conexion no se da por enviado");
  b.sendMessage(alice, "mientras no estabas");
  QTest::qWait(1500);
  proxy.refuse = false;
  check(waitFor([&] { return a.isOnline(); }, 15000), "reconecta sola");
  check(waitFor([&] { return texts(a, bob).size() == before + 1; }), "llega lo enviado durante el corte");
  a.sendMessage(bob, "ya he vuelto");
  check(waitFor([&] { return texts(b, alice).last() == "ya he vuelto"; }),
        "se puede escribir tras reconectar");
  check(waitFor([&] { return listData(a, bob, ConversationListModel::OnlineRole).toBool(); }),
        "la presencia se recupera");

  // --- Conexion muerta sin que nadie la cierre ---
  proxy.mute();
  a.retryConnection();
  check(waitFor([&] { return !a.isOnline(); }, 12000) && waitFor([&] { return a.isOnline(); }),
        "detecta una conexion muerta y reconecta");
  QTest::qWait(500);
  check(listData(b, alice, ConversationListModel::OnlineRole).toBool(),
        "los demas no la ven desconectada por la conexion vieja");

  // --- Cambio de cuenta sin cerrar la app ---
  a.disconnectFromServer();
  check(!a.isLoggedIn() && !listData(a, bob, -1).isValid(), "al salir no queda nada en pantalla");
  a.registerAccount(direct, carol, pw);
  waitFor([&] { return a.isOnline(); });
  a.startChat(bob);
  waitFor([&] { return listData(a, bob, -1).isValid(); });
  a.sendMessage(bob, "soy carol");
  check(waitFor([&] { return texts(b, carol) == QStringList("soy carol"); }),
        "otra cuenta en la misma app usa sus propias claves");
  a.disconnectFromServer();
  a.login(direct, alice, pw);
  waitFor([&] { return a.isOnline(); });
  check(texts(a, bob).size() == before + 2 && a.chatAttachments(bob).size() == 2 &&
            !a.attachmentThumbnail(a.chatAttachments(bob)[1].toMap()["id"].toDouble()).isEmpty(),
        "la primera cuenta recupera su historial y su ficha");
  a.sendMessage(bob, "alice otra vez");
  check(waitFor([&] { return texts(b, alice).last() == "alice otra vez"; }) &&
            waitFor([&] { return texts(a, bob).last() == "alice otra vez"; }),
        "y sigue la misma conversacion cifrada");

  // --- Segundo dispositivo de la misma cuenta ---
  {
    QGuiApplication::setApplicationName("templar_phone_smoke_2");
    ClientController c;
    c.login(direct, alice, pw);
    check(waitFor([&] { return !c.linkCode().isEmpty() && a.linkRequest()["id"].toUInt() != 0; }) &&
              !c.isLoggedIn() && c.linkDevicesOnline() == 1,
          "un dispositivo nuevo ensena un codigo y el otro lo pide");
    const quint32 request = a.linkRequest()["id"].toUInt();
    check(!a.approveLink(request, "nada") && a.approveLink(request, c.linkCode()) &&
              waitFor([&] { return c.isOnline() && texts(c, bob) == texts(a, bob); }) &&
              c.linkCode().isEmpty() && a.linkRequest()["id"].toUInt() == 0,
          "con el codigo entra y recibe el historial");
    check(c.chatAttachments(bob).size() == 2 &&
              waitFor([&] { return a.devices().size() == 2 && c.devices().size() == 2; }),
          "tambien la ficha del chat y la lista de dispositivos");
    c.sendMessage(bob, "desde el segundo");
    check(waitFor([&] { return texts(a, bob).last() == "desde el segundo"; }) &&
              texts(c, bob).last() == "desde el segundo",
          "lo enviado desde uno sale en el otro");

    QTemporaryDir dir;
    QFile note(dir.filePath("nota.txt"));
    (void)note.open(QIODevice::WriteOnly);
    note.write("hola");
    note.close();
    c.sendFile(alice, QUrl::fromLocalFile(note.fileName()));
    check(waitFor([&] { return a.chatAttachments(alice).size() == 1; }) &&
              c.chatAttachments(alice).size() == 1 && texts(c, alice).size() == 1,
          "un archivo propio llega al otro dispositivo, una vez");
    a.openAttachment(a.chatAttachments(alice)[0].toMap()["id"].toDouble());
    check(waitFor([&] { return a.chatAttachments(alice)[0].toMap()["local"].toBool(); }),
          "y se puede descargar");

    for (const QVariant& d : a.devices()) {
      if (!d.toMap()["current"].toBool()) a.removeDevice(d.toMap()["id"].toUInt());
    }
    check(waitFor([&] { return !c.isLoggedIn(); }) && !c.errorText().isEmpty() &&
              waitFor([&] { return a.devices().size() == 1; }) && a.isOnline(),
          "al quitarlo se cierra su sesion y la otra sigue");
    c.login(direct, alice, pw);
    waitFor([&] { return !c.linkCode().isEmpty(); });
    c.cancelLinking();
    check(!c.isBusy() && waitFor([&] { return a.linkRequest()["id"].toUInt() == 0; }),
          "cancelar retira la peticion");
  }

  a.disconnectFromServer();
  a.login(direct, alice, "no es esta");
  check(waitFor([&] { return !a.isBusy(); }) && !a.isLoggedIn() && !a.errorText().isEmpty(),
        "contrasena incorrecta: avisa y deja volver a intentarlo");
  return failures == 0 ? 0 : 1;
}
