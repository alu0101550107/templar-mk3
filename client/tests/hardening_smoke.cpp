// Comprueba, sin interfaz, los fallos que se corrigieron en el codigo comun a
// los dos clientes: enlaces manipulados, mensajes corruptos que rompian la
// conversacion, almacen local que se perdia o se mezclaba, y certificados.
// Uso: templar_hardening_smoke <puerto de un templar_server en 127.0.0.1>
#include <QCoreApplication>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QStandardPaths>
#include <QTimer>
#include <iostream>

#include "AttachmentLink.hpp"
#include "CryptoEngine.hpp"
#include "CryptoHelper.hpp"
#include "DeviceLink.hpp"
#include "LocalStore.hpp"
#include "NetworkManager.hpp"

using namespace templar::client;
using templar::proto::Bytes;

namespace {
int failures = 0;
void check(bool ok, const char* what) {
  std::cout << (ok ? "[OK] " : "[FAIL] ") << what << "\n";
  if (!ok) ++failures;
}

Bytes bytes(const char* s) { return Bytes(s, s + strlen(s)); }

template <class F>
bool throws(F f) {
  try {
    f();
  } catch (const std::exception&) {
    return true;
  }
  return false;
}

void testLinks() {
  const QString id(32, 'a');
  auto good = AttachmentLink::parse("<a href='templar-download:" + id + "'>⬇ a &lt;b&gt; (1 MB)</a>");
  check(good && good->target == id && good->label == "⬇ a <b> (1 MB)", "enlace legitimo");
  check(good && AttachmentLink::parse(good->toHtml())->label == good->label, "ida y vuelta");
  check(!AttachmentLink::parse("<a href='templar-download:x'><img src=\"http://e/x\"></a>") &&
            !AttachmentLink::parse("<a href='templar-download:" + id + "'>x</a><img src='h'>") &&
            !AttachmentLink::parse("<a href='http://e'>x</a>"),
        "HTML manipulado rechazado");
  check(!isValidBlobId("a'><img src='http://e'>") && isValidBlobId(id.toStdString()), "blobId");
}

void testCrypto() {
  TestDevice a("a"), b("b");
  a.meet(b);
  const SealedMessage first = a.engine.encrypt(b.address(), bytes("uno"));
  check(first.first && b.engine.decrypt(a.address(), first, nullptr) == bytes("uno"),
        "primer mensaje");
  a.engine.decrypt(b.address(), b.engine.encrypt(a.address(), bytes("hola")), nullptr);

  // Corrupto en el cuerpo, y con la clave DH de la cabecera cambiada (que es
  // lo que hacia girar el ratchet hacia un estado sin vuelta atras).
  const SealedMessage good = a.engine.encrypt(b.address(), bytes("dos"));
  SealedMessage body = good, header = good;
  body.ciphertext.back() ^= 1;
  header.ciphertext[0] ^= 1;
  check(throws([&] { b.engine.decrypt(a.address(), body, nullptr); }) &&
            throws([&] { b.engine.decrypt(a.address(), header, nullptr); }),
        "mensajes corruptos rechazados");
  check(b.engine.decrypt(a.address(), good, nullptr) == bytes("dos"),
        "la conversacion sigue tras los corruptos");

  SealedMessage forged = first;
  forged.ciphertext.back() ^= 1;
  check(throws([&] { b.engine.decrypt(a.address(), forged, nullptr); }) &&
            b.engine.decrypt(a.address(), a.engine.encrypt(b.address(), bytes("tres")), nullptr) ==
                bytes("tres"),
        "un primer mensaje falso no borra la sesion buena");

  // Los dos se escriben a la vez por primera vez.
  TestDevice c("c"), d("d");
  c.meet(d);
  d.meet(c);
  const SealedMessage fromC = c.engine.encrypt(d.address(), bytes("c1"));
  const SealedMessage fromD = d.engine.encrypt(c.address(), bytes("d1"));
  bool ok = c.engine.decrypt(d.address(), fromD, nullptr) == bytes("d1") &&
            d.engine.decrypt(c.address(), fromC, nullptr) == bytes("c1");
  for (int i = 0; i < 4 && ok; ++i) {
    ok = d.engine.decrypt(c.address(), c.engine.encrypt(d.address(), bytes("x")), nullptr) ==
             bytes("x") &&
         c.engine.decrypt(d.address(), d.engine.encrypt(c.address(), bytes("y")), nullptr) ==
             bytes("y");
  }
  check(ok, "dos primeros mensajes cruzados: la conversacion sigue");
}

void testLinking() {
  using templar::crypto::DeviceCard;
  TestDevice a("ana");
  auto parsed = DeviceCard::parse(a.card.serialize());
  check(parsed && parsed->verify("ana") && !parsed->verify("eva"),
        "una tarjeta solo vale para su usuario");
  Bytes tampered = a.card.serialize();
  tampered[0] ^= 1;
  check(!DeviceCard::parse(tampered)->verify("ana"), "tarjeta alterada rechazada");

  const std::string code = DeviceLink::newCode();
  auto link = templar::crypto::generateX25519KeyPair();
  DeviceLink::Request request;
  request.username = "ana";
  request.deviceName = "movil";
  request.exchangePk = Bytes(32, 1);
  request.signingPk = Bytes(32, 2);
  request.linkPk = Bytes(link.pk, link.pk + sizeof(link.pk));
  request.salt = DeviceLink::newSalt();
  const Bytes key = DeviceLink::deriveKey(code, request.salt);
  const Bytes mac = DeviceLink::mac(key, request);
  std::string typed = " " + code + " ";
  for (char& ch : typed) ch = ch == '-' ? ' ' : static_cast<char>(tolower(ch));
  check(DeviceLink::verifyMac(DeviceLink::deriveKey(typed, request.salt), request, mac),
        "el codigo vale en minusculas y sin guiones");
  DeviceLink::Request swapped = request;
  swapped.exchangePk[0] ^= 1;
  check(!DeviceLink::verifyMac(key, swapped, mac) &&
            !DeviceLink::verifyMac(DeviceLink::deriveKey("AAAA-AAAA-AAAA", request.salt), request, mac),
        "codigo equivocado o claves cambiadas por el camino: se nota");

  const Bytes card = a.card.serialize();
  const auto sealed = DeviceLink::seal(key, request.linkPk, card, bytes("secreto"));
  const auto opened = DeviceLink::open(key, link, card, sealed);
  Bytes otherKey = key;
  otherKey[0] ^= 1;
  check(opened && *opened == bytes("secreto") && !DeviceLink::open(otherKey, link, card, sealed) &&
            !DeviceLink::open(key, link, tampered, sealed),
        "el paquete solo se abre con el codigo y su tarjeta");
}

void testStore() {
  LocalStore s;
  s.unlock("a_b", "clave-uno");
  s.appendHistoryLine("x", 1, "a_b", "de a_b");
  s.unlock("a b", "clave-dos");
  check(s.loadHistory("x").empty(), "'a b' y 'a_b' no comparten almacen");
  s.appendHistoryLine("x", 1, "a b", "de a b");
  check(s.unlock("a_b", "clave-uno") == UnlockResult::LoadedExisting &&
            s.loadHistory("x").size() == 1 && s.loadHistory("x")[0].text == "de a_b",
        "'a_b' conserva lo suyo");

  // Un almacen guardado con el nombre de archivo antiguo se adopta.
  const QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
  s.lock();
  QFile::rename(dir + "/a_b.tdb", dir + "/c_d.tdb");
  check(s.unlock("c d", "clave-uno") == UnlockResult::LoadedExisting &&
            s.loadHistory("x").size() == 1 && !QFile::exists(dir + "/c_d.tdb"),
        "almacen antiguo adoptado");

  // Sin poder escribir, falla con aviso y el archivo bueno sigue intacto.
  s.unlock("lleno", "clave-tres");
  s.appendHistoryLine("x", 1, "l", "primera");
  QFile::setPermissions(dir, QFile::ReadOwner | QFile::ExeOwner);
  const bool threw = throws([&] { s.appendHistoryLine("x", 1, "l", "segunda"); });
  QFile::setPermissions(dir, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
  check(threw && s.unlock("lleno", "clave-tres") == UnlockResult::LoadedExisting &&
            s.loadHistory("x").size() == 1,
        "un fallo al guardar no pierde el almacen");
}

void testCertificate(quint16 port) {
  // Resuelve a 127.0.0.1 pero no cuenta como "la propia maquina".
  const QString host = "templar.localhost";
  NetworkManager net;
  QString result, fingerprint;
  QEventLoop loop;
  auto finish = [&](const QString& r) {
    if (result.isEmpty()) result = r;
    loop.quit();
  };
  QObject::connect(&net, &NetworkManager::connected, [&] { finish("connected"); });
  QObject::connect(&net, &NetworkManager::connectionError, [&](QString e) { finish("error " + e); });
  QObject::connect(&net, &NetworkManager::certificateNeedsTrust,
                   [&](QString, quint16, QString fp, bool changed) {
                     fingerprint = fp;
                     finish(changed ? "changed" : "unknown");
                   });
  auto run = [&](auto action) {
    result.clear();
    action();
    QTimer::singleShot(5000, &loop, &QEventLoop::quit);
    if (result.isEmpty()) loop.exec();
    return result;
  };
  auto remember = [&](const QString& value) {
    QFile f(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/known_hosts.txt");
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return;
    f.write((host + ":" + QString::number(port) + " " + value + "\n").toUtf8());
  };

  QString r = run([&] { net.connectToServer(host, port); });
  if (r.startsWith("error")) std::cout << r.toStdString() << "\n";
  check(r == "unknown", "certificado desconocido: se pregunta");
  check(run([&] { net.trustCertificateAndReconnect(host, port, fingerprint); }) == "connected",
        "aceptado: conecta");
  check(run([&] { net.connectToServer(host, port); }) == "connected", "aceptado: se recuerda");
  remember(QString(64, '0'));
  check(run([&] { net.connectToServer(host, port); }) == "changed", "huella distinta: se avisa");
  remember("CA");
  check(run([&] { net.connectToServer(host, port); }) == "changed",
        "de una CA a autofirmado: se avisa");
  check(run([&] { net.connectToServer("127.0.0.1", port); }) == "connected",
        "la propia maquina no pregunta");
}
}  // namespace

int main(int argc, char* argv[]) {
  templar::crypto::initSodium();
  QCoreApplication app(argc, argv);
  QCoreApplication::setApplicationName("templar_hardening_smoke");
  if (argc != 2) {
    std::cerr << "Uso: templar_hardening_smoke <puerto>\n";
    return 2;
  }
  // Almacen propio y vacio: no tocar nunca el de una instalacion real.
  QStandardPaths::setTestModeEnabled(true);
  QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)).removeRecursively();
  testLinks();
  testCrypto();
  testLinking();
  testStore();
  testCertificate(static_cast<quint16>(atoi(argv[1])));
  return failures == 0 ? 0 : 1;
}
