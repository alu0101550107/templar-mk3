// Reproduce el bug reportado: cerrar la ventana de un usuario y volver a
// abrirla, y comprobar que (a) una conversacion YA establecida sigue
// funcionando, y (b) alguien puede iniciar una conversacion NUEVA con ese
// usuario despues del reinicio (antes de este fix, su identidad quedaba
// "huerfana" en el servidor).
//
// No necesita red: opera directamente sobre LocalStore + CryptoEngine, las
// mismas clases que usa MainWindow, simulando "cerrar la app" con destruir
// y reconstruir esos objetos dentro del mismo proceso de test.

#include <QCoreApplication>
#include <QFile>
#include <QStandardPaths>

#include <iostream>
#include <stdexcept>

#include "CryptoEngine.hpp"
#include "CryptoHelper.hpp"
#include "LocalStore.hpp"
#include "MessagePayload.hpp"
#include "templar/crypto/Identity.hpp"

using namespace templar::client;
using namespace templar::crypto;

namespace {

void check(bool cond, const char* what) {
  if (!cond) throw std::runtime_error(std::string("FALLO: ") + what);
}

std::string storeFilePath(const std::string& username) {
  QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
  return (dir + "/" + QString::fromStdString(username) + ".tdb").toStdString();
}

PersistedIdentity snapshotIdentity(const CryptoEngine& c) {
  PersistedIdentity id;
  id.ed = c.identity().signingKeys();
  id.x = c.identity().exchangeKeys();
  id.signedPrekey = c.signedPrekey();
  id.signedPrekeySig = c.signedPrekeySignature();
  return id;
}

Bytes text(const char* s) { return MessagePayload::encodeText(s); }
std::string read(const Bytes& b) { return MessagePayload::decode(b).text; }

}  // namespace

int main(int argc, char* argv[]) {
  initSodium();
  QCoreApplication app(argc, argv);

  const std::string aliceUser = "persist_test_alice";
  const std::string bobUser = "persist_test_bob";
  const std::string carolUser = "persist_test_carol";
  const std::string password = "password123";

  // Limpieza de restos de una ejecucion anterior fallida.
  QFile::remove(QString::fromStdString(storeFilePath(aliceUser)));
  QFile::remove(QString::fromStdString(storeFilePath(bobUser)));

  try {
    // --- "Primera sesion": Alice y Bob hablan ---
    TestDevice alice(aliceUser), bob(bobUser), carol(carolUser);
    LocalStore bobStore1;
    check(!bobStore1.exists(bobUser), "bob todavia no tiene almacen");
    check(bobStore1.unlock(bobUser, password) == UnlockResult::CreatedNew,
         "primer unlock de bob debe crear un almacen nuevo");
    const PersistedAccount account{bob.account, bob.card.serialize(), Bytes(32, 7)};
    bobStore1.saveDeviceKeys(snapshotIdentity(bob.engine), account);

    alice.meet(bob);
    check(read(bob.engine.decrypt(alice.address(),
                                  alice.engine.encrypt(bob.address(), text("hola bob, soy alice")),
                                  nullptr)) == "hola bob, soy alice",
         "bob debe descifrar el primer mensaje de alice");
    const SealedMessage reply = bob.engine.encrypt(alice.address(), text("hola alice, soy bob"));
    check(!reply.first && read(alice.engine.decrypt(bob.address(), reply, nullptr)) ==
                              "hola alice, soy bob",
         "alice debe descifrar la respuesta de bob");
    bobStore1.savePeer(aliceUser, 1, bob.engine.exportPeer(alice.address()));
    bobStore1.appendHistoryLine(aliceUser, 2, aliceUser, "hola bob, soy alice", false, 1000, "", "",
                                "uid-1");
    bobStore1.appendHistoryLine(aliceUser, 2, aliceUser, "repetido", false, 1000, "", "", "uid-1");
    std::cout << "[OK]   primera_sesion_intercambio_normal\n";

    // --- Bob cierra la ventana y vuelve a abrir la app ---
    bobStore1.lock();
    CryptoEngine bob2;
    LocalStore bobStore2;
    check(bobStore2.exists(bobUser) &&
              bobStore2.unlock(bobUser, password) == UnlockResult::LoadedExisting,
         "el segundo unlock de bob debe encontrar el almacen ya creado");
    auto restored = bobStore2.loadIdentity();
    auto restoredAccount = bobStore2.loadAccount();
    check(restored && restoredAccount && restoredAccount->card == account.card &&
              restoredAccount->token == account.token,
         "deben haber quedado las claves del dispositivo");
    bob2.restoreIdentity(Identity(restored->ed, restored->x), restored->signedPrekey,
                         restored->signedPrekeySig);
    bob2.setCard(restoredAccount->card);
    for (const auto& peer : bobStore2.loadPeers()) {
      bob2.importPeer({peer.username, peer.device}, peer.state);
    }
    check(bobStore2.loadHistory(aliceUser).size() == 1 && bobStore2.hasMessage("uid-1"),
         "un mensaje repetido no se guarda dos veces");

    check(read(bob2.decrypt(alice.address(),
                            alice.engine.encrypt(bob.address(), text("sigues ahi, bob?")),
                            nullptr)) == "sigues ahi, bob?",
         "la conversacion existente debe seguir tras reiniciar");
    std::cout << "[OK]   conversacion_existente_sobrevive_reinicio\n";

    // El servidor sigue repartiendo el bundle del registro: tiene que valer.
    carol.meet(bob);
    check(read(bob2.decrypt(carol.address(),
                            carol.engine.encrypt(bob.address(), text("hola bob, soy carol")),
                            nullptr)) == "hola bob, soy carol",
         "una conversacion nueva debe funcionar con la identidad ya registrada");
    std::cout << "[OK]   conversacion_nueva_tras_reinicio_con_identidad_estable\n";

    // --- El historial, de un dispositivo a otro ---
    for (int i = 0; i < 500; ++i) {
      bobStore2.appendHistoryLine("grupo", 1, bobUser, "linea " + std::to_string(i), false,
                                  2000 + i, "", "", "g-" + std::to_string(i));
    }
    bobStore2.rememberGroupKey("grupo");
    const auto chunks = bobStore2.exportHistory(1024 * 1024, 8 * 1024);
    LocalStore other;
    other.unlock(aliceUser, password);
    other.appendHistoryLine("grupo", 1, bobUser, "linea 7", false, 2007, "", "", "g-7");
    for (int round = 0; round < 2; ++round) {
      for (const Bytes& c : chunks) other.importHistory(c);
    }
    const auto lines = other.loadHistory("grupo");
    check(chunks.size() > 1 && lines.size() == 500 && lines[0].text == "linea 0" &&
              lines[499].text == "linea 499" && other.loadHistory(aliceUser).size() == 1 &&
              other.loadKnownGroupKeys().size() == 1,
         "el historial debe llegar entero, en orden y sin repetir");
    std::cout << "[OK]   historial_copiado_a_otro_dispositivo\n";

  } catch (const std::exception& e) {
    std::cerr << "[FAIL] " << e.what() << "\n";
    QFile::remove(QString::fromStdString(storeFilePath(aliceUser)));
    QFile::remove(QString::fromStdString(storeFilePath(bobUser)));
    return 1;
  }

  QFile::remove(QString::fromStdString(storeFilePath(aliceUser)));
  QFile::remove(QString::fromStdString(storeFilePath(bobUser)));

  std::cout << "Todos los tests de persistencia pasaron.\n";
  return 0;
}
