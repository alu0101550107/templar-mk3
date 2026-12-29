// Las clases de produccion que hay debajo de las dos interfaces (NetworkManager,
// LocalStore, Messenger) contra un templar_server real: conversaciones, varios
// dispositivos por cuenta, cortes, y lo que tiene que rechazarse.
// Uso: templar_e2e_smoke <puerto de un templar_server en 127.0.0.1>
#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QStandardPaths>
#include <algorithm>
#include <iostream>

#include "Messenger.hpp"
#include "templar/Wire.hpp"

using namespace templar::client;
using namespace templar::proto;

namespace {
int failures = 0;
void check(bool ok, const char* what) {
  std::cout << (ok ? "[OK] " : "[FAIL] ") << what << std::endl;
  if (!ok) ++failures;
}
template <class F>
bool waitFor(F f, int ms = 10000) {
  QElapsedTimer t;
  t.start();
  while (!f()) {
    if (t.elapsed() > ms) return false;
    QCoreApplication::processEvents(QEventLoop::WaitForMoreEvents | QEventLoop::AllEvents, 20);
  }
  return true;
}
void settle(int ms = 400) {
  waitFor([] { return false; }, ms);
}

quint16 port = 0;
const std::string kPassword = "password123";

// Un dispositivo: hace lo minimo que haria la interfaz.
struct Device {
  struct Dir {  // cada uno en su carpeta
    explicit Dir(const QString& n) { QCoreApplication::setApplicationName("templar_e2e_" + n); }
  };
  Device(std::string u, const QString& name) : dir(name), user(std::move(u)), messenger(net, store) {
    path = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/" +
           QString::fromStdString(user) + ".tdb";
    QObject::connect(&net, &NetworkManager::connected, [this] {
      if (registerNext) messenger.registerAccount(user, kPassword);
      else messenger.login(user, kPassword);
    });
    QObject::connect(&net, &NetworkManager::disconnected, [this] { online = false; messenger.pause(); });
    QObject::connect(&net, &NetworkManager::frameReceived, [this](MsgType type, Bytes payload) {
      if (messenger.handleFrame(type, payload)) return;
      Reader r(payload);
      if (type == MsgType::GroupCreated) group = r.str();
      if (type == MsgType::GroupInvite) invite = r.u32();
      if (type == MsgType::GroupInviteResolved && r.u32() == invite) invite = 0;
    });
    QObject::connect(&messenger, &Messenger::registered, [this] {
      registerNext = false;
      messenger.login(user, kPassword);
    });
    QObject::connect(&messenger, &Messenger::loggedIn, [this](bool) { online = true; code.clear(); });
    QObject::connect(&messenger, &Messenger::authFailed, [this](const QString& r) { error = r; });
    QObject::connect(&messenger, &Messenger::linkRequired, [this](const QString& c, int n) {
      code = c;
      others = n;
    });
    QObject::connect(&messenger, &Messenger::linkPending, [this](quint32 id, const QString&) { request = id; });
    QObject::connect(&messenger, &Messenger::linkResolved, [this](quint32, bool) { request = 0; });
    QObject::connect(&messenger, &Messenger::deviceRemoved, [this] { removed = true; });
    QObject::connect(&messenger, &Messenger::historyImported, [this] { imported = true; });
    QObject::connect(&messenger, &Messenger::contactKeyChanged, [this](const std::string& u) { keyChanges.push_back(u); });
    QObject::connect(&messenger, &Messenger::undecryptable, [this](const std::string&, const QString&) { ++unreadable; });
    QObject::connect(&messenger, &Messenger::readElsewhere, [this](const std::string& c) { read = c; });
    QObject::connect(&messenger, &Messenger::sendFailed,
                     [this](const std::string&, OutboundQueue::Failure f, const QString&) { failed = f; });
    QObject::connect(&messenger, &Messenger::messageReady, [this](const Messenger::Message& m) {
      store.appendHistoryLine(m.conversation, m.own ? 1 : 2, m.sender, m.content.text, false, m.sentAt,
                              "", "", m.uid);
    });
  }
  ~Device() {
    net.disconnect();
    messenger.disconnect();
  }

  void connect() { net.connectToServer("127.0.0.1", port); }
  bool enter() {
    connect();
    return waitFor([&] { return online; });
  }
  bool create() {
    registerNext = true;
    return enter();
  }
  void leave() {
    messenger.logout();
    net.disconnectFromServer();
    online = false;
  }
  void send(const std::string& to, const std::string& text) {
    messenger.send(to, nullptr, MessagePayload::encodeText(text));
  }
  std::string lines(const std::string& key) {
    std::string out;
    for (const auto& l : store.loadHistory(key)) out += (out.empty() ? "" : "|") + l.text;
    return out;
  }
  // Dos mensajes del mismo segundo pueden quedar en distinto orden en cada uno.
  std::vector<std::string> sorted(const std::string& key) {
    std::vector<std::string> out;
    for (const auto& l : store.loadHistory(key)) out.push_back(l.text);
    std::sort(out.begin(), out.end());
    return out;
  }
  bool sees(const std::string& key, const std::string& expected) {
    if (waitFor([&] { return lines(key) == expected; }, 6000)) return true;
    std::cout << "   " << user << " ve en " << key << ": " << lines(key) << "\n   y no: " << expected << "\n";
    return false;
  }

  Dir dir;
  std::string user;
  QString path;
  NetworkManager net;
  LocalStore store;
  Messenger messenger;
  bool registerNext = false, online = false, removed = false, imported = false;
  QString code, error;
  int others = -1, unreadable = 0;
  quint32 request = 0, invite = 0;
  std::string read = "-", group;
  std::vector<std::string> keyChanges;
  std::optional<OutboundQueue::Failure> failed;
};

// Un PrekeyBundle como los del servidor, con la tarjeta firmada por `account`.
Bytes bundleFor(const std::string& to, const std::string& nameInCard,
                const templar::crypto::Ed25519KeyPair& account) {
  CryptoEngine e;
  Writer w;
  w.str(to);
  w.u32(1);
  w.u32(999);
  w.blob(templar::crypto::DeviceCard::issue(account, nameInCard, e.identity().exchangeKeys().pk,
                                            e.identity().signingKeys().pk)
             .serialize());
  w.blob(e.signedPrekey().pk, crypto_box_PUBLICKEYBYTES);
  w.blob(e.signedPrekeySignature());
  w.blob(Bytes());
  return w.take();
}
}  // namespace

int main(int argc, char* argv[]) {
  templar::crypto::initSodium();
  QCoreApplication app(argc, argv);
  if (argc != 2) return 2;
  port = static_cast<quint16>(atoi(argv[1]));
  QStandardPaths::setTestModeEnabled(true);  // nunca los datos reales
  for (const char* n : {"a1", "a2", "a3", "a4", "b"}) {
    QCoreApplication::setApplicationName(QString("templar_e2e_") + n);
    QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)).removeRecursively();
  }

  Device a1("ana", "a1"), a2("ana", "a2"), a3("ana", "a3"), a4("ana", "a4"), b("bob", "b");
  check(a1.create() && b.create(), "registrarse y entrar");

  // --- Uno a uno ---
  a1.send("bob", "a-1");  // los dos a la vez, sin haberse hablado nunca
  b.send("ana", "b-1");
  const bool crossed = waitFor([&] {
    return a1.store.loadHistory("bob").size() == 2 && b.store.loadHistory("ana").size() == 2;
  });
  check(crossed, "dos primeros mensajes cruzados llegan los dos");
  for (int i = 0; i < 20; ++i) a1.send("bob", "r" + std::to_string(i));
  waitFor([&] { return b.store.loadHistory("ana").size() == 22; });
  b.send("ana", "fin");
  check(waitFor([&] { return a1.store.loadHistory("bob").size() == 23; }) &&
            b.store.loadHistory("ana")[21].text == "r19",
        "una rafaga llega entera y en orden");
  a1.send("nadie_existe", "hola");
  check(waitFor([&] { return a1.failed.has_value(); }) && a1.lines("nadie_existe").empty(),
        "a un usuario inexistente: error, y no aparece como enviado");

  // --- Vincular ---
  a2.connect();
  waitFor([&] { return !a2.code.isEmpty() && a1.request != 0; });
  check(a2.others == 1 && a1.request != 0 && !a2.online, "un dispositivo nuevo pide permiso");
  check(!a1.messenger.approveLink(a1.request, "0000-0000-0000") && !a2.online,
        "con otro codigo no entra");
  check(a1.messenger.approveLink(a1.request, a2.code.toLower()) &&
            waitFor([&] { return a2.online && a2.imported; }),
        "con su codigo entra");
  check(a2.lines("bob") == a1.lines("bob") && a2.store.loadHistory("bob").size() == 23,
        "y recibe el historial");

  a3.connect();
  waitFor([&] { return a1.request != 0 && a2.request != 0; });
  a2.messenger.rejectLink(a2.request);
  check(waitFor([&] { return !a3.error.isEmpty() && a1.request == 0; }) && !a3.online,
        "rechazado: no entra, y la peticion se retira en los demas");

  // --- Los dos a la vez ---
  const std::string base = a1.lines("bob");
  a1.send("bob", "desde a1");
  const std::string s1 = base + "|desde a1";
  check(a2.sees("bob", s1) && a1.sees("bob", s1), "lo enviado desde uno sale en el otro");
  a2.send("bob", "desde a2");
  const std::string s2 = s1 + "|desde a2";
  check(a1.sees("bob", s2) && a2.sees("bob", s2), "y al reves");
  b.send("ana", "para los dos");
  const std::string s3 = s2 + "|para los dos";
  check(a1.sees("bob", s3) && a2.sees("bob", s3) && b.store.loadHistory("ana").size() == 26,
        "lo recibido sale en los dos, y al otro le llega una vez");
  a1.send("ana", "nota");
  check(a2.sees("ana", "nota") && a1.sees("ana", "nota"), "las notas propias tambien");
  a2.messenger.markRead("bob");
  check(waitFor([&] { return a1.read == "bob"; }), "leer en uno lo marca leido en el otro");

  // --- Grupo ---
  {
    Writer w;
    w.str("lab");
    a1.net.sendFrame(MsgType::CreateGroup, w.take());
    waitFor([&] { return !a1.group.empty(); });
    Writer inv;
    inv.str(a1.group);
    inv.str("bob");
    a1.net.sendFrame(MsgType::InviteToGroup, inv.take());
    waitFor([&] { return b.invite != 0; });
    Writer acc;
    acc.u32(b.invite);
    b.net.sendFrame(MsgType::AcceptGroupInvite, acc.take());
    settle();
    const std::vector<std::string> members{"ana", "bob"};
    a2.messenger.send(a1.group, &members, MessagePayload::encodeText("g1"));
    check(b.sees(a1.group, "g1") && a1.sees(a1.group, "g1"), "grupo: desde el segundo dispositivo");
    b.messenger.send(a1.group, &members, MessagePayload::encodeText("g2"));
    check(a1.sees(a1.group, "g1|g2") && a2.sees(a1.group, "g1|g2"), "grupo: llega a los dos");
  }

  // --- Cortes ---
  a1.net.dropConnection();
  a1.messenger.pause();
  a1.online = false;
  b.send("ana", "durante el corte");
  a2.send("bob", "tambien");
  a1.send("bob", "en cola");
  waitFor([&] { return a2.store.loadHistory("bob").size() == 28; });
  check(a1.enter() && waitFor([&] { return a1.store.loadHistory("bob").size() == 29; }) &&
            waitFor([&] { return a2.store.loadHistory("bob").size() == 29; }) &&
            waitFor([&] { return b.store.loadHistory("ana").size() == 29; }),
        "tras un corte llega todo, tambien lo que estaba en cola");
  for (int i = 0; i < 5; ++i) {  // cortar justo despues de enviar
    a1.send("bob", "corte" + std::to_string(i));
    settle(i * 4);
    a1.net.dropConnection();
    a1.messenger.pause();
    a1.online = false;
    a1.enter();
  }
  waitFor([&] { return b.store.loadHistory("ana").size() >= 34; });
  settle();
  check(b.store.loadHistory("ana").size() == 34 && a1.store.loadHistory("bob").size() == 34 &&
            a2.store.loadHistory("bob").size() == 34,
        "cortar a mitad de un envio ni lo pierde ni lo repite");
  a2.leave();
  b.send("ana", "a2 estaba cerrado");
  check(a1.sees("bob", a1.lines("bob")) && a2.enter() &&
            waitFor([&] { return a2.store.loadHistory("bob").size() == 35; }),
        "al volver a abrir uno, se pone al dia");

  // --- Sesion estropeada: el otro restaura una copia vieja de sus datos ---
  {
    b.leave();
    QFile::remove(b.path + ".copia");
    QFile::copy(b.path, b.path + ".copia");
    b.enter();
    for (int i = 0; i < 3; ++i) {
      b.send("ana", "x");
      a1.send("bob", "y");
      settle(150);
    }
    b.leave();
    QFile::remove(b.path);
    QFile::copy(b.path + ".copia", b.path);
    b.enter();
    a1.send("bob", "no se entiende");
    settle(800);
    a1.send("bob", "ya se entiende");
    a2.send("bob", "y desde a2");
    check(waitFor([&] {
            const std::string t = b.lines("ana");
            return t.find("ya se entiende") != std::string::npos && t.find("y desde a2") != std::string::npos;
          }),
          "tras restaurar una copia vieja, la conversacion se recupera sola");
    b.send("ana", "recuperado");
    check(waitFor([&] { return a1.lines("bob").ends_with("recuperado"); }) &&
              waitFor([&] { return a2.lines("bob").ends_with("recuperado"); }),
          "y en el otro sentido");
  }

  // --- Lo que hay que rechazar ---
  {
    const auto mallory = templar::crypto::generateEd25519KeyPair();
    b.failed.reset();
    b.send("eva", "secreto");  // antes de que conteste el servidor, un bundle falso
    b.messenger.handleFrame(MsgType::PrekeyBundle, bundleFor("eva", "otra", mallory));
    check(b.failed == OutboundQueue::Failure::BadSignature,
          "tarjeta de otro usuario: no se envia nada");
    settle();
    a2.failed.reset();
    // El servidor intenta colar un dispositivo propio firmado con otra cuenta.
    const size_t devices = static_cast<size_t>(a2.messenger.devices().size());
    a2.send("ana", "nota privada");
    a2.messenger.handleFrame(MsgType::PrekeyBundle, bundleFor("ana", "ana", mallory));
    settle();
    check(devices == 2 && a2.messenger.devices().size() == 2 && a1.lines("ana").ends_with("nota privada"),
          "un dispositivo propio ajeno a la cuenta no recibe nada, y los buenos si");
  }

  // --- Quitar ---
  a1.messenger.removeDevice(a2.messenger.deviceId());
  check(waitFor([&] { return a2.removed; }) &&
            waitFor([&] { return a1.messenger.devices().size() == 1; }),
        "quitar un dispositivo lo echa");
  a2.leave();
  const std::string gone = "ya sin a2";
  b.send("ana", gone);
  check(waitFor([&] { return a1.lines("bob").ends_with(gone); }), "y los demas siguen");
  a2.code.clear();
  a2.imported = false;
  a2.connect();
  check(waitFor([&] { return !a2.code.isEmpty(); }) && !a2.online, "para volver hay que vincularlo otra vez");
  check(waitFor([&] { return a1.request != 0; }) &&
            a1.messenger.approveLink(a1.request, a2.code) &&
            waitFor([&] { return a2.online && a2.imported; }) &&
            waitFor([&] { return a2.sorted("bob") == a1.sorted("bob"); }),
        "y al volver recupera lo que se perdio, sin repetir lo que tenia");

  // --- Perderlos todos ---
  a1.leave();
  a2.leave();
  a4.connect();
  waitFor([&] { return !a4.code.isEmpty(); });
  a4.messenger.resetAccount();
  check(waitFor([&] { return a4.online; }) && a4.others == 0, "sin los demas se puede empezar de cero");
  b.keyChanges.clear();
  b.send("ana", "sigues siendo tu?");
  check(waitFor([&] { return a4.lines("bob") == "sigues siendo tu?"; }) &&
            b.keyChanges == std::vector<std::string>{"ana"},
        "el contacto recibe un aviso de que las claves han cambiado");
  a4.send("bob", "si");
  check(waitFor([&] { return b.lines("ana").ends_with("si"); }) && b.keyChanges.size() == 1,
        "y siguen hablando, sin mas avisos");
  a1.code.clear();
  a1.connect();
  check(waitFor([&] { return !a1.code.isEmpty(); }) && !a1.online, "los de antes ya no entran");

  std::cout << "mensajes ilegibles (los de la copia vieja): a1 " << a1.unreadable << ", a2 "
            << a2.unreadable << ", b " << b.unreadable << "\n";
  return failures == 0 ? 0 : 1;
}
