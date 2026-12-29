#pragma once

#include <algorithm>
#include <string>

#include "CryptoEngine.hpp"

// Una cuenta con un solo dispositivo, sin red: lo que hace falta para que dos
// CryptoEngine hablen entre si en una prueba.
struct TestDevice {
  explicit TestDevice(std::string user) : name(std::move(user)) {
    account = templar::crypto::generateEd25519KeyPair();
    issueCard();
  }
  void issueCard() {
    card = templar::crypto::DeviceCard::issue(account, name, engine.identity().exchangeKeys().pk,
                                              engine.identity().signingKeys().pk);
    engine.setCard(card.serialize());
  }
  templar::crypto::PrekeyBundle bundle() const {
    templar::crypto::PrekeyBundle b{};
    std::copy_n(card.exchangePk, crypto_box_PUBLICKEYBYTES, b.identityPkX25519);
    std::copy_n(card.signingPk, crypto_sign_PUBLICKEYBYTES, b.identityPkEd25519);
    std::copy_n(engine.signedPrekey().pk, crypto_box_PUBLICKEYBYTES, b.signedPrekeyPub);
    b.signedPrekeySig = engine.signedPrekeySignature();
    return b;
  }
  templar::client::DeviceAddress address() const { return {name, 1}; }
  void meet(const TestDevice& other) {
    engine.startSession(other.address(), other.bundle(), other.card);
  }

  std::string name;
  templar::client::CryptoEngine engine;
  templar::crypto::Ed25519KeyPair account;
  templar::crypto::DeviceCard card;
};
