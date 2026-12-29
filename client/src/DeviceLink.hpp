#pragma once

#include <optional>
#include <string>

#include "templar/Wire.hpp"
#include "templar/crypto/Identity.hpp"

namespace templar::client {

using templar::proto::Bytes;

// Criptografia para vincular un dispositivo nuevo (ver MsgType::LinkRequired).
// El nuevo ensena un codigo de un solo uso y la persona lo escribe en uno que ya
// tenga. De ahi sale una clave que el servidor no conoce, con la que
//  - el que aprueba comprueba que las claves que recibe son las del dispositivo
//    que la persona tiene delante, y
//  - el nuevo comprueba que quien le entrega la cuenta sabe el codigo.
class DeviceLink {
 public:
  // Lo que se autentica de la peticion del dispositivo nuevo.
  struct Request {
    std::string username;
    std::string deviceName;
    Bytes exchangePk;
    Bytes signingPk;
    Bytes linkPk;
    Bytes salt;
  };

  struct Sealed {
    Bytes ephemeralPk;
    Bytes package;
  };

  // 60 bits, como XXXX-XXXX-XXXX sin letras que se confundan (I, L, O, U).
  static std::string newCode();
  // Admite minusculas, espacios, y O/I/L escritas por 0/1. Vacio si no es un
  // codigo completo.
  static std::string normalizeCode(const std::string& typed);

  static Bytes newSalt();
  // Costosa a proposito (Argon2id): el servidor ve la sal y el mac, y podria
  // probar codigos sin limite.
  static Bytes deriveKey(const std::string& code, const Bytes& salt);

  static Bytes mac(const Bytes& key, const Request& request);
  static bool verifyMac(const Bytes& key, const Request& request, const Bytes& mac);

  static Sealed seal(const Bytes& key, const Bytes& linkPk, const Bytes& card,
                     const Bytes& plaintext);
  static std::optional<Bytes> open(const Bytes& key, const templar::crypto::X25519KeyPair& linkKeys,
                                   const Bytes& card, const Sealed& sealed);
};

}  // namespace templar::client
