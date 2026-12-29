#include "templar/crypto/Device.hpp"

#include <cstring>

namespace templar::crypto {

namespace {
Bytes statement(const std::string& username, const unsigned char* exchangePk,
                const unsigned char* signingPk) {
  static constexpr char kDomain[] = "templar-device-1";
  Bytes out(kDomain, kDomain + sizeof(kDomain));
  out.insert(out.end(), exchangePk, exchangePk + crypto_box_PUBLICKEYBYTES);
  out.insert(out.end(), signingPk, signingPk + crypto_sign_PUBLICKEYBYTES);
  // Al final, y todo lo anterior mide siempre lo mismo: no hay ambiguedad.
  out.insert(out.end(), username.begin(), username.end());
  return out;
}
}  // namespace

DeviceCard DeviceCard::issue(const Ed25519KeyPair& account, const std::string& username,
                             const unsigned char exchangePk[crypto_box_PUBLICKEYBYTES],
                             const unsigned char signingPk[crypto_sign_PUBLICKEYBYTES]) {
  DeviceCard card;
  std::memcpy(card.exchangePk, exchangePk, sizeof(card.exchangePk));
  std::memcpy(card.signingPk, signingPk, sizeof(card.signingPk));
  std::memcpy(card.accountPk, account.pk, sizeof(card.accountPk));
  const Bytes message = statement(username, exchangePk, signingPk);
  crypto_sign_detached(card.signature, nullptr, message.data(), message.size(), account.sk);
  return card;
}

bool DeviceCard::verify(const std::string& username) const {
  const Bytes message = statement(username, exchangePk, signingPk);
  return crypto_sign_verify_detached(signature, message.data(), message.size(), accountPk) == 0;
}

Bytes DeviceCard::serialize() const {
  Bytes out;
  out.reserve(kSize);
  out.insert(out.end(), std::begin(exchangePk), std::end(exchangePk));
  out.insert(out.end(), std::begin(signingPk), std::end(signingPk));
  out.insert(out.end(), std::begin(accountPk), std::end(accountPk));
  out.insert(out.end(), std::begin(signature), std::end(signature));
  return out;
}

std::optional<DeviceCard> DeviceCard::parse(const Bytes& data) {
  if (data.size() != kSize) return std::nullopt;
  DeviceCard card;
  const uint8_t* p = data.data();
  auto take = [&p](unsigned char* out, size_t n) {
    std::memcpy(out, p, n);
    p += n;
  };
  take(card.exchangePk, sizeof(card.exchangePk));
  take(card.signingPk, sizeof(card.signingPk));
  take(card.accountPk, sizeof(card.accountPk));
  take(card.signature, sizeof(card.signature));
  return card;
}

}  // namespace templar::crypto
