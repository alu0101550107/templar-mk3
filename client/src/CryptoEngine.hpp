#pragma once

#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "templar/Wire.hpp"
#include "templar/crypto/Device.hpp"
#include "templar/crypto/DoubleRatchet.hpp"
#include "templar/crypto/Identity.hpp"
#include "templar/crypto/X3DH.hpp"

namespace templar::client {

using templar::proto::Bytes;

struct DeviceAddress {
  std::string user;
  uint32_t device = 0;
  auto operator<=>(const DeviceAddress&) const = default;
};

// Un mensaje cifrado para (o recibido de) un dispositivo. Los tres campos del
// medio son la cabecera X3DH: van en todos los mensajes hasta que el otro
// conteste, para que pueda leerlos aunque el primero se pierda.
struct SealedMessage {
  bool first = false;
  Bytes card;
  Bytes ephemeralPk;
  Bytes oneTimePrekey;
  Bytes ciphertext;
};

// Identidad criptografica de ESTE dispositivo y sus sesiones Double Ratchet con
// cada dispositivo ajeno.
//
// Con uno puede haber varias sesiones a la vez: si los dos se escriben por
// primera vez al mismo tiempo, cada uno empieza la suya. Se envia por la ultima
// que ha funcionado al recibir, y al recibir se prueban todas.
class CryptoEngine {
 public:
  // Identidad nueva, para una cuenta o un dispositivo nuevos.
  CryptoEngine();

  const templar::crypto::Identity& identity() const { return identity_; }
  const templar::crypto::X25519KeyPair& signedPrekey() const { return signedPrekey_; }
  const Bytes& signedPrekeySignature() const { return signedPrekeySig_; }

  void restoreIdentity(const templar::crypto::Identity& identity,
                       const templar::crypto::X25519KeyPair& signedPrekey,
                       const Bytes& signedPrekeySig);
  // La tarjeta firmada de este dispositivo: acompana a las sesiones nuevas.
  void setCard(const Bytes& card) { card_ = card; }

  // false si hace falta un bundle suyo antes de poder escribirle.
  bool canEncrypt(const DeviceAddress& peer) const;
  // El bundle y la tarjeta ya tienen que estar comprobados.
  void startSession(const DeviceAddress& peer, const templar::crypto::PrekeyBundle& bundle,
                    const templar::crypto::DeviceCard& card);
  SealedMessage encrypt(const DeviceAddress& peer, const Bytes& plaintext);

  // Lanza si no se puede leer, sin alterar nada. oneTimePrekey: la pareja
  // completa de message.oneTimePrekey, si se tiene. La tarjeta de un primer
  // mensaje tiene que estar comprobada; que descifre demuestra que es suya.
  Bytes decrypt(const DeviceAddress& peer, const SealedMessage& message,
                const templar::crypto::X25519KeyPair* oneTimePrekey);

  // Sus mensajes ya no se entienden: el proximo que se le mande empezara una
  // sesion nueva. Las de antes se conservan para leer lo que venga de camino.
  void renew(const DeviceAddress& peer);

  // Los dispositivos que se cree que tiene ahora una cuenta (los corrige el
  // servidor con SendStatus::Stale).
  std::vector<uint32_t> currentDevices(const std::string& user) const;
  void setCurrentDevices(const std::string& user, const std::vector<uint32_t>& devices);

  Bytes exportPeer(const DeviceAddress& peer) const;
  void importPeer(const DeviceAddress& peer, const Bytes& state);

 private:
  struct Session {
    templar::crypto::DoubleRatchet ratchet;
    Bytes theirEphemeral{};  // si la empezo el otro: identifica sus primeros mensajes
    // Si la empezamos nosotros y aun no ha contestado:
    bool unanswered = false;
    Bytes ephemeralPk{};
    Bytes oneTimePrekey{};
  };
  struct Peer {
    Bytes exchangePk;
    bool current = true;
    bool renew = false;
    std::deque<Session> sessions;  // la primera es la activa
  };
  static constexpr size_t kMaxSessions = 5;

  void addSession(Peer& peer, Session session);

  templar::crypto::Identity identity_;
  templar::crypto::X25519KeyPair signedPrekey_;
  Bytes signedPrekeySig_;
  Bytes card_;
  std::map<DeviceAddress, Peer> peers_;
};

}  // namespace templar::client
