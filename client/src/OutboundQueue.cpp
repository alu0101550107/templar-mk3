#include "OutboundQueue.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

#include "NetworkManager.hpp"

namespace templar::client {

using namespace templar::proto;
using templar::crypto::DeviceCard;

void OutboundQueue::enqueue(OutboundMessage message) {
  // Margen para la cabecera del ratchet, el uid y lo que anade SyncSent.
  if (message.payload.size() + 1024 > kMaxCiphertextBytes) {
    if (onFailed) onFailed(message, Failure::TooLong, {});
    return;
  }
  Item item;
  item.messageId.resize(kMessageIdBytes);
  randombytes_buf(item.messageId.data(), item.messageId.size());
  const std::string to = message.to;
  item.message = std::move(message);
  lanes_[to].items.push_back(std::move(item));
  pump(to);
}

void OutboundQueue::pause() {
  paused_ = true;
  for (auto& [_, lane] : lanes_) lane.waiting = false;
}

void OutboundQueue::resume() {
  paused_ = false;
  std::vector<std::string> names;
  for (const auto& [to, _] : lanes_) names.push_back(to);
  for (const std::string& to : names) pump(to);
}

int OutboundQueue::clear() {
  int unsent = 0;
  for (const auto& [_, lane] : lanes_) {
    for (const Item& item : lane.items) unsent += item.message.quiet ? 0 : 1;
  }
  lanes_.clear();
  paused_ = true;
  return unsent;
}

void OutboundQueue::pump(const std::string& to) {
  auto it = lanes_.find(to);
  if (it == lanes_.end()) return;
  Lane& lane = it->second;
  if (paused_ || lane.waiting) return;
  if (lane.items.empty()) {
    lanes_.erase(it);
    return;
  }

  Item& item = lane.items.front();
  if (item.frame.empty()) {
    std::vector<uint32_t> devices = item.message.onlyDevice != 0
                                        ? std::vector<uint32_t>{item.message.onlyDevice}
                                        : crypto_.currentDevices(to);
    std::vector<uint32_t> missing;
    for (uint32_t id : devices) {
      if (!crypto_.canEncrypt({to, id})) missing.push_back(id);
    }
    lane.waiting = true;
    if (devices.empty() || !missing.empty()) {
      requestBundle(to, missing);
    } else {
      sealAndSend(to, item, devices);
    }
    return;
  }
  lane.waiting = true;
  net_.sendFrame(MsgType::SendMsg, item.frame);
}

void OutboundQueue::requestBundle(const std::string& to, const std::vector<uint32_t>& devices) {
  Writer w;
  w.str(to);
  w.u32(static_cast<uint32_t>(devices.size()));
  for (uint32_t id : devices) w.u32(id);
  net_.sendFrame(MsgType::FetchPrekeyBundle, w.take());
}

void OutboundQueue::sealAndSend(const std::string& to, Item& item,
                                const std::vector<uint32_t>& devices) {
  Bytes plaintext = item.message.uid;
  plaintext.insert(plaintext.end(), item.message.payload.begin(), item.message.payload.end());
  try {
    Writer w;
    w.blob(item.messageId);
    w.str(to);
    w.str(item.message.groupId);
    w.u32(item.message.onlyDevice);
    w.u8(item.message.quiet ? 1 : 0);
    w.u32(static_cast<uint32_t>(devices.size()));
    std::vector<DeviceAddress> used;
    for (uint32_t id : devices) {
      SealedMessage sealed = crypto_.encrypt({to, id}, plaintext);
      w.u32(id);
      w.u8(sealed.first ? 1 : 0);
      w.blob(sealed.card);
      w.blob(sealed.ephemeralPk);
      w.blob(sealed.oneTimePrekey);
      w.blob(sealed.ciphertext);
      used.push_back({to, id});
    }
    if (saveSessions) saveSessions(used);
    item.frame = w.take();
  } catch (const std::exception& e) {
    failFront(to, Failure::CryptoError, QString::fromUtf8(e.what()));
    return;
  }
  net_.sendFrame(MsgType::SendMsg, item.frame);
}

void OutboundQueue::failFront(const std::string& to, Failure failure, const QString& detail) {
  Lane& lane = lanes_.at(to);
  // Fuera de la cola antes de avisar: los callbacks pueden encolar mas.
  OutboundMessage message = std::move(lane.items.front().message);
  lane.items.pop_front();
  lane.waiting = false;
  if (onFailed) onFailed(message, failure, detail);
  pump(to);
}

void OutboundQueue::finishFront(const std::string& to, int64_t sentAt) {
  Lane& lane = lanes_.at(to);
  OutboundMessage message = std::move(lane.items.front().message);
  lane.items.pop_front();
  lane.waiting = false;
  if (onSent) onSent(message, sentAt);
  pump(to);
}

void OutboundQueue::handleBundle(const Bytes& payload) {
  Reader r(payload);
  const std::string to = r.str();
  auto it = lanes_.find(to);
  if (it == lanes_.end() || !it->second.waiting || it->second.items.empty() ||
      !it->second.items.front().frame.empty()) {
    return;
  }
  const uint32_t onlyDevice = it->second.items.front().message.onlyDevice;

  Failure failure = Failure::BadBundle;
  QString detail;
  try {
    const uint32_t count = r.u32();
    std::vector<uint32_t> received;
    Bytes accountPk;
    for (uint32_t i = 0; i < count; ++i) {
      const uint32_t id = r.u32();
      const auto card = DeviceCard::parse(r.blob());
      const Bytes spk = r.blob();
      const Bytes sig = r.blob();
      const Bytes otpk = r.blob();
      if (!card || spk.size() != crypto_box_PUBLICKEYBYTES ||
          (!otpk.empty() && otpk.size() != crypto_box_PUBLICKEYBYTES)) {
        throw std::runtime_error("tamanos invalidos");
      }
      templar::crypto::PrekeyBundle bundle{};
      std::copy(std::begin(card->exchangePk), std::end(card->exchangePk), bundle.identityPkX25519);
      std::copy(std::begin(card->signingPk), std::end(card->signingPk), bundle.identityPkEd25519);
      std::copy(spk.begin(), spk.end(), bundle.signedPrekeyPub);
      bundle.signedPrekeySig = sig;
      bundle.hasOneTimePrekey = !otpk.empty();
      std::copy(otpk.begin(), otpk.end(), bundle.oneTimePrekeyPub);

      const Bytes account(std::begin(card->accountPk), std::end(card->accountPk));
      if (accountPk.empty()) accountPk = account;
      failure = Failure::BadSignature;
      if (!card->verify(to) || !bundle.verify() || account != accountPk) {
        throw std::runtime_error("firma invalida");
      }
      if (i == 0 && trustAccount && !trustAccount(to, accountPk)) {
        throw std::runtime_error("cuenta equivocada");
      }
      failure = Failure::CryptoError;
      crypto_.startSession({to, id}, bundle, *card);
      failure = Failure::BadBundle;
      received.push_back(id);
    }

    // Los que se pidieron y no estan, ya no son de esa cuenta.
    std::vector<uint32_t> devices;
    if (onlyDevice != 0) {
      devices = received;
    } else {
      for (uint32_t id : crypto_.currentDevices(to)) {
        if (crypto_.canEncrypt({to, id})) devices.push_back(id);
      }
      crypto_.setCurrentDevices(to, devices);
    }
    // Sin nadie a quien mandarselo (el unico otro dispositivo propio se acaba
    // de quitar): no hay nada que entregar.
    if (devices.empty()) {
      finishFront(to, 0);
      return;
    }
    sealAndSend(to, it->second.items.front(), devices);
    return;
  } catch (const std::exception& e) {
    detail = QString::fromUtf8(e.what());
  }
  failFront(to, failure, detail);
}

void OutboundQueue::handleBundleError(const Bytes& payload) {
  Reader r(payload);
  const std::string to = r.str();
  const QString reason = QString::fromStdString(r.str());
  auto it = lanes_.find(to);
  if (it == lanes_.end() || !it->second.waiting || it->second.items.empty()) return;
  failFront(to, Failure::ServerError, reason);
}

void OutboundQueue::handleSendResult(const Bytes& payload) {
  Reader r(payload);
  const Bytes messageId = r.blob();
  const auto status = static_cast<SendStatus>(r.u8());
  const auto sentAt = static_cast<int64_t>(r.u64());
  std::vector<uint32_t> devices;
  for (uint32_t n = r.u32(); n > 0; --n) devices.push_back(r.u32());
  const QString reason = QString::fromStdString(r.str());

  auto it = std::find_if(lanes_.begin(), lanes_.end(), [&](const auto& entry) {
    return entry.second.waiting && !entry.second.items.empty() &&
           entry.second.items.front().messageId == messageId;
  });
  if (it == lanes_.end()) return;
  const std::string to = it->first;
  Item& item = it->second.items.front();

  switch (status) {
    case SendStatus::Ok:
      finishFront(to, sentAt);
      return;
    case SendStatus::Error:
      failFront(to, Failure::ServerError, reason);
      return;
    case SendStatus::Stale:
      break;
  }

  if (devices.empty()) {  // ver handleBundle
    finishFront(to, 0);
    return;
  }
  if (++item.staleRetries > kMaxStaleRetries) {
    failFront(to, Failure::ServerError, reason);
    return;
  }
  // El destinatario ha vinculado o quitado algun dispositivo.
  item.frame.clear();
  if (item.message.onlyDevice == 0) crypto_.setCurrentDevices(to, devices);
  std::vector<uint32_t> missing;
  for (uint32_t id : devices) {
    if (!crypto_.canEncrypt({to, id})) missing.push_back(id);
  }
  if (missing.empty()) {
    sealAndSend(to, item, devices);
  } else {
    requestBundle(to, missing);
  }
}

}  // namespace templar::client
