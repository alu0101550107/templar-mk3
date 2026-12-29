#include "OutboundQueue.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

#include "CryptoEngine.hpp"
#include "NetworkManager.hpp"

namespace templar::client {

using namespace templar::proto;

void OutboundQueue::enqueue(OutboundMessage message) {
  queue_.push_back(std::move(message));
  pump();
}

void OutboundQueue::pause() {
  fetchInFlight_ = false;
  paused_ = true;
}

void OutboundQueue::resume() {
  paused_ = false;
  pump();
}

void OutboundQueue::clear() {
  queue_.clear();
  fetchInFlight_ = false;
  paused_ = false;
}

void OutboundQueue::pump() {
  while (!paused_ && !fetchInFlight_ && !queue_.empty()) {
    if (!crypto_.hasSession(queue_.front().peer)) {
      fetchInFlight_ = true;
      Writer w;
      w.str(queue_.front().peer);
      net_.sendFrame(MsgType::FetchPrekeyBundle, w.take());
      return;
    }

    // Fuera de la cola antes de avisar: los callbacks pueden encolar mas.
    OutboundMessage message = std::move(queue_.front());
    queue_.pop_front();
    try {
      Bytes ciphertext = crypto_.encryptNext(message.peer, message.payload);
      sendCiphertext(message, false, {}, {}, ciphertext, {});
    } catch (const std::exception& e) {
      if (onFailed) onFailed(message, Failure::CryptoError, QString::fromUtf8(e.what()));
      continue;
    }
    if (onSent) onSent(message);
  }
}

void OutboundQueue::handleBundle(const Bytes& payload) {
  if (!fetchInFlight_ || queue_.empty()) return;
  fetchInFlight_ = false;
  OutboundMessage message = std::move(queue_.front());
  queue_.pop_front();

  Failure failure = Failure::BadBundle;
  QString detail;
  bool sent = false;
  try {
    Reader r(payload);
    templar::crypto::PrekeyBundle bundle{};
    Bytes idX = r.blob();
    Bytes idEd = r.blob();
    Bytes spk = r.blob();
    bundle.signedPrekeySig = r.blob();
    Bytes otpk = r.blob();

    if (idX.size() == crypto_box_PUBLICKEYBYTES && idEd.size() == crypto_sign_PUBLICKEYBYTES &&
        spk.size() == crypto_box_PUBLICKEYBYTES &&
        (otpk.empty() || otpk.size() == crypto_box_PUBLICKEYBYTES)) {
      std::copy(idX.begin(), idX.end(), bundle.identityPkX25519);
      std::copy(idEd.begin(), idEd.end(), bundle.identityPkEd25519);
      std::copy(spk.begin(), spk.end(), bundle.signedPrekeyPub);
      bundle.hasOneTimePrekey = !otpk.empty();
      if (bundle.hasOneTimePrekey) {
        std::copy(otpk.begin(), otpk.end(), bundle.oneTimePrekeyPub);
      }

      if (!bundle.verify()) {
        failure = Failure::BadSignature;
      } else {
        failure = Failure::CryptoError;
        OutboundFirstMessage first = crypto_.encryptFirst(message.peer, bundle, message.payload);
        sendCiphertext(message, true, first.senderIdentityPkX25519, first.senderEphemeralPk,
                       first.ciphertext, otpk);
        sent = true;
      }
    }
  } catch (const std::exception& e) {
    detail = QString::fromUtf8(e.what());
  }

  if (sent) {
    if (onSent) onSent(message);
  } else if (onFailed) {
    onFailed(message, failure, detail);
  }
  pump();
}

void OutboundQueue::handleBundleError(const QString& reason) {
  if (!fetchInFlight_ || queue_.empty()) return;
  fetchInFlight_ = false;
  OutboundMessage message = std::move(queue_.front());
  queue_.pop_front();
  if (onFailed) onFailed(message, Failure::ServerError, reason);
  pump();
}

void OutboundQueue::sendCiphertext(const OutboundMessage& message, bool isFirst,
                                   const Bytes& identityPk, const Bytes& ephemeralPk,
                                   const Bytes& ciphertext, const Bytes& oneTimePrekeyPub) {
  Writer w;
  if (!message.groupId.empty()) w.str(message.groupId);
  w.str(message.peer);
  w.u8(isFirst ? 1 : 0);
  w.blob(identityPk);
  w.blob(ephemeralPk);
  w.blob(ciphertext);
  w.blob(oneTimePrekeyPub);  // solo aplica al primer mensaje
  net_.sendFrame(message.groupId.empty() ? MsgType::SendMsg : MsgType::SendGroupMsg, w.take());
}

}  // namespace templar::client
