#include "CryptoEngine.hpp"

#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace templar::client {

using namespace templar::crypto;

namespace {

constexpr size_t kRatchetHeaderLen = crypto_box_PUBLICKEYBYTES + 8;

// El servidor solo ve un blob de "ciphertext" opaco (ver Router.cpp) --
// dentro de ese blob empaquetamos nosotros la cabecera del ratchet (clave DH
// actual + PN + N) seguida del ciphertext AEAD real. Esto evita tocar el
// protocolo de red para nada relacionado con el ratchet.
Bytes packRatchetMessage(const RatchetMessage& msg) {
  Bytes out = msg.header.serialize();
  out.insert(out.end(), msg.ciphertext.begin(), msg.ciphertext.end());
  return out;
}

RatchetMessage unpackRatchetMessage(const Bytes& wire) {
  if (wire.size() < kRatchetHeaderLen) {
    throw std::runtime_error("Mensaje de ratchet demasiado corto (cabecera incompleta)");
  }
  Bytes headerBytes(wire.begin(), wire.begin() + kRatchetHeaderLen);
  RatchetMessage msg;
  msg.header = RatchetHeader::parse(headerBytes);
  msg.ciphertext.assign(wire.begin() + kRatchetHeaderLen, wire.end());
  return msg;
}

// AD = IK_X25519 del iniciador de X3DH || IK_X25519 del receptor, en ese
// orden fijo en ambos lados -- quien manda el primer mensaje siempre hizo de
// iniciador, asi que ambos calculan exactamente los mismos bytes.
Bytes buildAssociatedData(const unsigned char initiatorIk[crypto_box_PUBLICKEYBYTES],
                          const unsigned char responderIk[crypto_box_PUBLICKEYBYTES]) {
  Bytes ad;
  ad.insert(ad.end(), initiatorIk, initiatorIk + crypto_box_PUBLICKEYBYTES);
  ad.insert(ad.end(), responderIk, responderIk + crypto_box_PUBLICKEYBYTES);
  return ad;
}

}  // namespace

CryptoEngine::CryptoEngine() {
  signedPrekey_ = generateX25519KeyPair();
  Bytes spkBytes(signedPrekey_.pk, signedPrekey_.pk + crypto_box_PUBLICKEYBYTES);
  signedPrekeySig_ = identity_.sign(spkBytes);
}

void CryptoEngine::restoreIdentity(const Identity& identity, const X25519KeyPair& signedPrekey,
                                   const Bytes& signedPrekeySig) {
  identity_ = identity;
  signedPrekey_ = signedPrekey;
  signedPrekeySig_ = signedPrekeySig;
}

bool CryptoEngine::canEncrypt(const DeviceAddress& address) const {
  auto it = peers_.find(address);
  return it != peers_.end() && !it->second.renew && !it->second.sessions.empty();
}

void CryptoEngine::addSession(Peer& peer, Session session) {
  peer.sessions.push_front(std::move(session));
  if (peer.sessions.size() > kMaxSessions) peer.sessions.pop_back();
}

void CryptoEngine::startSession(const DeviceAddress& address, const PrekeyBundle& bundle,
                                const DeviceCard& card) {
  const Bytes exchangePk(std::begin(card.exchangePk), std::end(card.exchangePk));
  auto it = peers_.find(address);
  if (it != peers_.end() && it->second.exchangePk != exchangePk) {
    throw std::runtime_error("las claves de un dispositivo no pueden cambiar");
  }

  InitiatorResult result = x3dhInitiate(identity_, bundle);
  Bytes ad = buildAssociatedData(identity_.exchangeKeys().pk, bundle.identityPkX25519);
  Session session{DoubleRatchet::initAsSender(result.sharedSecret, result.ephemeral,
                                              bundle.signedPrekeyPub, ad)};
  session.unanswered = true;
  session.ephemeralPk.assign(std::begin(result.ephemeral.pk), std::end(result.ephemeral.pk));
  if (bundle.hasOneTimePrekey) {
    session.oneTimePrekey.assign(std::begin(bundle.oneTimePrekeyPub),
                                 std::end(bundle.oneTimePrekeyPub));
  }

  Peer& peer = peers_[address];
  peer.exchangePk = exchangePk;
  peer.current = true;
  peer.renew = false;
  addSession(peer, std::move(session));
}

SealedMessage CryptoEngine::encrypt(const DeviceAddress& address, const Bytes& plaintext) {
  if (!canEncrypt(address)) {
    throw std::runtime_error("no hay sesion con un dispositivo de '" + address.user + "'");
  }
  Session& session = peers_.at(address).sessions.front();
  SealedMessage out;
  out.ciphertext = packRatchetMessage(session.ratchet.encrypt(plaintext));
  if (session.unanswered) {
    out.first = true;
    out.card = card_;
    out.ephemeralPk = session.ephemeralPk;
    out.oneTimePrekey = session.oneTimePrekey;
  }
  return out;
}

Bytes CryptoEngine::decrypt(const DeviceAddress& address, const SealedMessage& message,
                            const X25519KeyPair* oneTimePrekey) {
  const RatchetMessage wire = unpackRatchetMessage(message.ciphertext);
  auto it = peers_.find(address);

  if (it != peers_.end()) {
    auto& sessions = it->second.sessions;
    for (size_t i = 0; i < sessions.size(); ++i) {
      if (message.first && sessions[i].theirEphemeral != message.ephemeralPk) continue;
      Bytes plaintext;
      try {
        plaintext = sessions[i].ratchet.decrypt(wire);
      } catch (const std::exception&) {
        if (message.first) throw;
        continue;
      }
      sessions[i].unanswered = false;
      it->second.renew = false;
      if (i > 0) {
        Session active = std::move(sessions[i]);
        sessions.erase(sessions.begin() + static_cast<std::ptrdiff_t>(i));
        sessions.push_front(std::move(active));
      }
      return plaintext;
    }
  }
  if (!message.first) throw std::runtime_error("ninguna sesion lo puede leer");

  const auto card = DeviceCard::parse(message.card);
  if (!card || message.ephemeralPk.size() != crypto_box_PUBLICKEYBYTES) {
    throw std::runtime_error("cabecera de primer mensaje invalida");
  }
  if (!message.oneTimePrekey.empty() && !oneTimePrekey) {
    throw std::runtime_error("usa una clave de un solo uso que ya no existe");
  }
  const Bytes exchangePk(std::begin(card->exchangePk), std::end(card->exchangePk));
  if (it != peers_.end() && it->second.exchangePk != exchangePk) {
    throw std::runtime_error("las claves de un dispositivo no pueden cambiar");
  }

  SharedSecret sk = x3dhRespond(identity_, signedPrekey_, oneTimePrekey, card->exchangePk,
                                message.ephemeralPk.data());
  Bytes ad = buildAssociatedData(card->exchangePk, identity_.exchangeKeys().pk);
  Session session{DoubleRatchet::initAsReceiver(sk, signedPrekey_, ad)};
  // Solo se guarda si es autentico: un primer mensaje falso no deja rastro.
  Bytes plaintext = session.ratchet.decrypt(wire);
  session.theirEphemeral = message.ephemeralPk;

  Peer& peer = peers_[address];
  if (peer.exchangePk.empty()) peer.exchangePk = exchangePk;
  peer.renew = false;
  addSession(peer, std::move(session));
  return plaintext;
}

void CryptoEngine::renew(const DeviceAddress& address) {
  auto it = peers_.find(address);
  if (it != peers_.end()) it->second.renew = true;
}

std::vector<uint32_t> CryptoEngine::currentDevices(const std::string& user) const {
  std::vector<uint32_t> out;
  for (auto it = peers_.lower_bound({user, 0}); it != peers_.end() && it->first.user == user; ++it) {
    if (it->second.current) out.push_back(it->first.device);
  }
  return out;
}

void CryptoEngine::setCurrentDevices(const std::string& user,
                                     const std::vector<uint32_t>& devices) {
  for (auto it = peers_.lower_bound({user, 0}); it != peers_.end() && it->first.user == user; ++it) {
    it->second.current =
        std::find(devices.begin(), devices.end(), it->first.device) != devices.end();
  }
}

Bytes CryptoEngine::exportPeer(const DeviceAddress& address) const {
  const Peer& peer = peers_.at(address);
  templar::proto::Writer w;
  w.u8(1);  // version
  w.blob(peer.exchangePk);
  w.u8(peer.current ? 1 : 0);
  w.u8(peer.renew ? 1 : 0);
  w.u32(static_cast<uint32_t>(peer.sessions.size()));
  for (const Session& session : peer.sessions) {
    w.blob(session.ratchet.serialize());
    w.blob(session.theirEphemeral);
    w.u8(session.unanswered ? 1 : 0);
    w.blob(session.ephemeralPk);
    w.blob(session.oneTimePrekey);
  }
  return w.take();
}

void CryptoEngine::importPeer(const DeviceAddress& address, const Bytes& state) {
  templar::proto::Reader r(state);
  if (r.u8() != 1) throw std::runtime_error("sesion guardada en un formato desconocido");
  Peer peer;
  peer.exchangePk = r.blob();
  peer.current = r.u8() != 0;
  peer.renew = r.u8() != 0;
  for (uint32_t n = r.u32(); n > 0; --n) {
    Session session{DoubleRatchet::deserialize(r.blob())};
    session.theirEphemeral = r.blob();
    session.unanswered = r.u8() != 0;
    session.ephemeralPk = r.blob();
    session.oneTimePrekey = r.blob();
    peer.sessions.push_back(std::move(session));
  }
  peers_[address] = std::move(peer);
}

}  // namespace templar::client
