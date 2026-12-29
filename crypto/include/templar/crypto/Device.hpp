#pragma once

#include <optional>
#include <string>

#include "templar/crypto/Identity.hpp"

namespace templar::crypto {

// Una cuenta puede estar en varios dispositivos, y cada uno tiene sus propias
// claves: las privadas nunca se copian de uno a otro. Lo que los une es la
// clave de cuenta (Ed25519), con la que se firma la tarjeta de cada uno. Asi el
// servidor no puede colar un dispositivo suyo en la cuenta de nadie: no tendria
// la firma.
struct DeviceCard {
  unsigned char exchangePk[crypto_box_PUBLICKEYBYTES]{};
  unsigned char signingPk[crypto_sign_PUBLICKEYBYTES]{};
  unsigned char accountPk[crypto_sign_PUBLICKEYBYTES]{};
  unsigned char signature[crypto_sign_BYTES]{};

  static constexpr size_t kSize = crypto_box_PUBLICKEYBYTES + 2 * crypto_sign_PUBLICKEYBYTES +
                                  crypto_sign_BYTES;

  static DeviceCard issue(const Ed25519KeyPair& account, const std::string& username,
                          const unsigned char exchangePk[crypto_box_PUBLICKEYBYTES],
                          const unsigned char signingPk[crypto_sign_PUBLICKEYBYTES]);

  // Que la firma sea de accountPk. Que accountPk sea la de esa persona lo tiene
  // que comprobar quien llama (ver LocalStore::contactKey).
  bool verify(const std::string& username) const;

  Bytes serialize() const;
  static std::optional<DeviceCard> parse(const Bytes& data);
};

}  // namespace templar::crypto
