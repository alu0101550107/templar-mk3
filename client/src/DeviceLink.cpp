#include "DeviceLink.hpp"

#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace templar::client {

using namespace templar::crypto;
using templar::proto::Writer;

namespace {
constexpr char kAlphabet[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
constexpr size_t kCodeChars = 12;
constexpr size_t kNonce = crypto_aead_xchacha20poly1305_IETF_NPUBBYTES;
constexpr size_t kTag = crypto_aead_xchacha20poly1305_IETF_ABYTES;

Bytes keyedHash(const Bytes& key, const Bytes& message) {
  Bytes out(crypto_generichash_BYTES);
  crypto_generichash(out.data(), out.size(), message.data(), message.size(), key.data(),
                     key.size());
  return out;
}

Bytes packageKey(const Bytes& key, const DhOutput& dh, const unsigned char* ephemeralPk,
                 const unsigned char* linkPk) {
  Writer w;
  w.str("templar-link-package");
  w.blob(dh.data(), dh.size());
  w.blob(ephemeralPk, crypto_box_PUBLICKEYBYTES);
  w.blob(linkPk, crypto_box_PUBLICKEYBYTES);
  Bytes material = w.take();
  Bytes out = keyedHash(key, material);
  sodium_memzero(material.data(), material.size());
  return out;
}
}  // namespace

std::string DeviceLink::newCode() {
  std::string out;
  for (size_t i = 0; i < kCodeChars; ++i) {
    if (i > 0 && i % 4 == 0) out += '-';
    out += kAlphabet[randombytes_uniform(32)];
  }
  return out;
}

std::string DeviceLink::normalizeCode(const std::string& typed) {
  std::string out;
  for (char c : typed) {
    if (c == '-' || c == ' ') continue;
    if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    if (c == 'O') c = '0';
    if (c == 'I' || c == 'L') c = '1';
    if (c == '\0' || std::strchr(kAlphabet, c) == nullptr) return {};
    out += c;
  }
  return out.size() == kCodeChars ? out : std::string();
}

Bytes DeviceLink::newSalt() {
  Bytes salt(crypto_pwhash_SALTBYTES);
  randombytes_buf(salt.data(), salt.size());
  return salt;
}

Bytes DeviceLink::deriveKey(const std::string& code, const Bytes& salt) {
  const std::string normalized = normalizeCode(code);
  if (normalized.empty() || salt.size() != crypto_pwhash_SALTBYTES) return {};
  Bytes key(crypto_generichash_KEYBYTES);
  if (crypto_pwhash(key.data(), key.size(), normalized.data(), normalized.size(), salt.data(),
                    crypto_pwhash_OPSLIMIT_INTERACTIVE, crypto_pwhash_MEMLIMIT_INTERACTIVE,
                    crypto_pwhash_ALG_ARGON2ID13) != 0) {
    throw std::runtime_error("Sin memoria para derivar la clave del codigo");
  }
  return key;
}

Bytes DeviceLink::mac(const Bytes& key, const Request& request) {
  Writer w;
  w.str("templar-link-request");
  w.str(request.username);
  w.str(request.deviceName);
  w.blob(request.exchangePk);
  w.blob(request.signingPk);
  w.blob(request.linkPk);
  w.blob(request.salt);
  return keyedHash(key, w.take());
}

bool DeviceLink::verifyMac(const Bytes& key, const Request& request, const Bytes& received) {
  if (key.empty()) return false;
  const Bytes expected = mac(key, request);
  return received.size() == expected.size() &&
         sodium_memcmp(received.data(), expected.data(), expected.size()) == 0;
}

DeviceLink::Sealed DeviceLink::seal(const Bytes& key, const Bytes& linkPk, const Bytes& card,
                                    const Bytes& plaintext) {
  if (linkPk.size() != crypto_box_PUBLICKEYBYTES) throw std::runtime_error("Peticion invalida");
  X25519KeyPair ephemeral = generateX25519KeyPair();
  Bytes aead = packageKey(key, diffieHellman(ephemeral.sk, linkPk.data()), ephemeral.pk,
                          linkPk.data());
  Sealed out;
  out.ephemeralPk.assign(std::begin(ephemeral.pk), std::end(ephemeral.pk));
  out.package.resize(kNonce + plaintext.size() + kTag);
  randombytes_buf(out.package.data(), kNonce);
  crypto_aead_xchacha20poly1305_ietf_encrypt(out.package.data() + kNonce, nullptr,
                                             plaintext.data(), plaintext.size(), card.data(),
                                             card.size(), nullptr, out.package.data(), aead.data());
  sodium_memzero(aead.data(), aead.size());
  sodium_memzero(ephemeral.sk, sizeof(ephemeral.sk));
  return out;
}

std::optional<Bytes> DeviceLink::open(const Bytes& key, const X25519KeyPair& linkKeys,
                                      const Bytes& card, const Sealed& sealed) {
  if (sealed.ephemeralPk.size() != crypto_box_PUBLICKEYBYTES ||
      sealed.package.size() < kNonce + kTag) {
    return std::nullopt;
  }
  Bytes aead;
  try {
    aead = packageKey(key, diffieHellman(linkKeys.sk, sealed.ephemeralPk.data()),
                      sealed.ephemeralPk.data(), linkKeys.pk);
  } catch (const std::exception&) {
    return std::nullopt;
  }
  Bytes out(sealed.package.size() - kNonce - kTag);
  const int rc = crypto_aead_xchacha20poly1305_ietf_decrypt(
      out.data(), nullptr, nullptr, sealed.package.data() + kNonce, sealed.package.size() - kNonce,
      card.data(), card.size(), sealed.package.data(), aead.data());
  sodium_memzero(aead.data(), aead.size());
  if (rc != 0) return std::nullopt;
  return out;
}

}  // namespace templar::client
