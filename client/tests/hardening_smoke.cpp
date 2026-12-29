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

templar::crypto::PrekeyBundle bundleOf(const CryptoEngine& e) {
  templar::crypto::PrekeyBundle b{};
  std::copy_n(e.identity().exchangeKeys().pk, crypto_box_PUBLICKEYBYTES, b.identityPkX25519);
  std::copy_n(e.identity().signingKeys().pk, crypto_sign_PUBLICKEYBYTES, b.identityPkEd25519);
  std::copy_n(e.signedPrekey().pk, crypto_box_PUBLICKEYBYTES, b.signedPrekeyPub);
  b.signedPrekeySig = e.signedPrekeySignature();
  return b;
}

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
  CryptoEngine a, b;
  auto first = a.encryptFirst("b", bundleOf(b), bytes("uno"));
  check(b.decryptFirst("a", first.senderIdentityPkX25519, first.senderEphemeralPk,
                       first.ciphertext, nullptr) == bytes("uno"),
        "primer mensaje");

  // Corrupto en el cuerpo, y con la clave DH de la cabecera cambiada (que es
  // lo que hacia girar el ratchet hacia un estado sin vuelta atras).
  Bytes good = a.encryptNext("b", bytes("dos"));
  Bytes body = good, header = good;
  body.back() ^= 1;
  header[0] ^= 1;
  check(throws([&] { b.decryptNext("a", body); }) && throws([&] { b.decryptNext("a", header); }),
        "mensajes corruptos rechazados");
  check(b.decryptNext("a", good) == bytes("dos"), "la conversacion sigue tras los corruptos");

  Bytes forged = first.ciphertext;
  forged.back() ^= 1;
  check(throws([&] {
          b.decryptFirst("a", first.senderIdentityPkX25519, first.senderEphemeralPk, forged,
                         nullptr);
        }) && b.decryptNext("a", a.encryptNext("b", bytes("tres"))) == bytes("tres"),
        "un primer mensaje falso no borra la sesion buena");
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
  testStore();
  testCertificate(static_cast<quint16>(atoi(argv[1])));
  return failures == 0 ? 0 : 1;
}
