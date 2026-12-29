#include "Messenger.hpp"

#include <QDateTime>
#include <QDebug>
#include <QSysInfo>
#ifdef Q_OS_ANDROID
#include <QJniObject>
#endif

#include <algorithm>
#include <stdexcept>
#include <utility>

namespace templar::client {

using namespace templar::proto;
using templar::crypto::DeviceCard;

namespace {
template <size_t N>
Bytes toBytes(const unsigned char (&raw)[N]) {
  return Bytes(raw, raw + N);
}

void wipe(std::string& s) {
  sodium_memzero(s.data(), s.size());
  s.clear();
}

Bytes randomBytes(size_t n) {
  Bytes out(n);
  randombytes_buf(out.data(), out.size());
  return out;
}

// Para reconocerlo en la lista de dispositivos. Sin el nombre del equipo, que a
// menudo lleva el de su dueno y esto lo ve el servidor.
std::string thisDeviceName() {
#ifdef Q_OS_ANDROID
  const QString maker = QJniObject::getStaticObjectField<jstring>("android/os/Build", "MANUFACTURER").toString();
  const QString model = QJniObject::getStaticObjectField<jstring>("android/os/Build", "MODEL").toString();
  const QString name = maker + " " + model;
#else
  const QString name = QSysInfo::prettyProductName();
#endif
  return name.simplified().left(40).toStdString();
}

PersistedIdentity snapshot(const CryptoEngine& crypto) {
  PersistedIdentity out;
  out.ed = crypto.identity().signingKeys();
  out.x = crypto.identity().exchangeKeys();
  out.signedPrekey = crypto.signedPrekey();
  out.signedPrekeySig = crypto.signedPrekeySignature();
  return out;
}

bool isUserContent(PayloadKind kind) {
  return kind == PayloadKind::Text || kind == PayloadKind::TextReply ||
         kind == PayloadKind::FileBlobPointer;
}
}  // namespace

Messenger::Messenger(NetworkManager& net, LocalStore& store, QObject* parent)
    : QObject(parent), net_(net), store_(store) {
  outbox_.trustAccount = [this](const std::string& user, const Bytes& pk) {
    return trustAccount(user, pk);
  };
  outbox_.saveSessions = [this](const std::vector<DeviceAddress>& peers) {
    LocalStore::Batch batch(store_);
    for (const DeviceAddress& p : peers) store_.savePeer(p.user, p.device, crypto_.exportPeer(p));
    batch.commit();
  };
  outbox_.onSent = [this](const OutboundMessage& m, int64_t sentAt) {
    if (!m.showWhenSent) return;
    if (sentAt == 0) sentAt = QDateTime::currentSecsSinceEpoch();
    Message out;
    out.conversation = m.to;
    out.sender = username_;
    out.content = MessagePayload::decode(m.payload);
    out.uid = storedUid(username_, m.uid);
    out.sentAt = sentAt;
    out.own = true;
    emit messageReady(out);
    sync(MessagePayload::encodeSyncSent(m.to, false, static_cast<uint64_t>(sentAt), m.payload),
         m.uid);
  };
  outbox_.onFailed = [this](const OutboundMessage& m, OutboundQueue::Failure failure,
                            const QString& detail) {
    if (m.quiet) {
      qWarning() << "Mensaje interno no enviado:" << detail;
      return;
    }
    emit sendFailed(m.to, failure, detail);
  };
  readTimer_.setSingleShot(true);
  readTimer_.setInterval(800);
  connect(&readTimer_, &QTimer::timeout, this, &Messenger::flushReads);
}

Messenger::~Messenger() { wipe(password_); }

// --- Entrar ---

void Messenger::writeDevice(Writer& w) const {
  w.blob(newDevice_->account.card);
  w.blob(newDevice_->crypto.signedPrekey().pk, crypto_box_PUBLICKEYBYTES);
  w.blob(newDevice_->crypto.signedPrekeySignature());
  w.blob(newDevice_->account.token);
  w.str(thisDeviceName());
}

void Messenger::newOwnAccount() {
  newDevice_.emplace();
  newDevice_->account.key = templar::crypto::generateEd25519KeyPair();
  newDevice_->account.token = randomBytes(kDeviceTokenBytes);
  const auto& id = newDevice_->crypto.identity();
  newDevice_->account.card = DeviceCard::issue(newDevice_->account.key, username_,
                                               id.exchangeKeys().pk, id.signingKeys().pk)
                                 .serialize();
}

void Messenger::registerAccount(const std::string& username, const std::string& password) {
  username_ = username;
  password_ = password;
  newOwnAccount();
  stage_ = Stage::Registering;
  Writer w;
  w.str(username_);
  w.str(password_);
  writeDevice(w);
  net_.sendFrame(MsgType::Register, w.take());
}

void Messenger::openStore() {
  storeUnreadable_ = false;
  account_.reset();
  if (!store_.exists(username_)) return;
  try {
    storeUnreadable_ = store_.unlock(username_, password_) == UnlockResult::WrongPassword;
  } catch (const std::exception& e) {
    qWarning() << "Almacen local ilegible:" << e.what();
    store_.lock();
    storeUnreadable_ = true;
  }
  if (store_.isUnlocked()) account_ = store_.loadAccount();
}

void Messenger::login(const std::string& username, const std::string& password) {
  if (!sessionOpen_) {
    username_ = username;
    password_ = password;
    openStore();
  }
  stage_ = Stage::LoggingIn;
  sendLogin(account_ ? account_->token : Bytes());
}

void Messenger::sendLogin(const Bytes& token) {
  Writer w;
  w.str(username_);
  w.str(password_);
  w.blob(token);
  net_.sendFrame(MsgType::Login, w.take());
}

void Messenger::fail(const QString& reason) {
  stage_ = Stage::Idle;
  newDevice_.reset();
  if (!sessionOpen_) {
    store_.lock();
    account_.reset();
    wipe(password_);
  }
  emit authFailed(reason);
}

void Messenger::saveNewDevice(bool fromScratch) {
  if (fromScratch) {
    // Cuenta recien creada: lo que hubiera con ese nombre era de otra.
    store_.resetAndUnlock(username_, password_);
  } else if (storeUnreadable_) {
    store_.setAsideAndUnlock(username_, password_);
  } else if (!store_.isUnlocked()) {
    store_.unlock(username_, password_);
  }
  storeUnreadable_ = false;
  store_.saveDeviceKeys(snapshot(newDevice_->crypto), newDevice_->account);
  account_ = newDevice_->account;
  newDevice_.reset();
}

void Messenger::onRegisterOk() {
  if (stage_ != Stage::Registering && stage_ != Stage::Resetting) return;
  const bool isNew = stage_ == Stage::Registering;
  try {
    saveNewDevice(isNew);
  } catch (const std::exception& e) {
    fail(tr("La cuenta se ha creado, pero no se han podido guardar sus claves en este "
            "dispositivo: %1")
             .arg(QString::fromUtf8(e.what())));
    return;
  }
  if (!isNew) {
    stage_ = Stage::LoggingIn;
    sendLogin(account_->token);
    return;
  }
  stage_ = Stage::Idle;
  store_.lock();
  account_.reset();
  emit registered();
}

void Messenger::onLoginOk(const Bytes& payload) {
  if (stage_ != Stage::LoggingIn) return;
  if (payload.empty()) {
    fail(tr("El servidor es de una version anterior. Hay que actualizarlo."));
    return;
  }
  Reader r(payload);
  deviceId_ = r.u32();
  const bool resumed = sessionOpen_;

  if (!resumed) {
    try {
      auto identity = store_.loadIdentity();
      if (!identity || !account_) throw std::runtime_error("faltan las claves");
      crypto_ = CryptoEngine();
      crypto_.restoreIdentity(templar::crypto::Identity(identity->ed, identity->x),
                              identity->signedPrekey, identity->signedPrekeySig);
      crypto_.setCard(account_->card);
      for (const auto& peer : store_.loadPeers()) {
        try {
          crypto_.importPeer({peer.username, peer.device}, peer.state);
        } catch (const std::exception& e) {
          qWarning() << "Sesion guardada ilegible:" << e.what();
        }
      }
    } catch (const std::exception& e) {
      fail(tr("No se pudo leer el almacen local: %1").arg(QString::fromUtf8(e.what())));
      net_.disconnectFromServer();
      return;
    }
  }
  sessionOpen_ = true;
  stage_ = Stage::Ready;
  recovered_.clear();
  pendingLinks_.clear();
  emit loggedIn(resumed);
  if (stage_ != Stage::Ready) return;
  ensureOneTimePrekeys();
  outbox_.resume();
}

void Messenger::pause() {
  outbox_.pause();
  pendingLinks_.clear();
  if (stage_ != Stage::Idle) stage_ = Stage::Idle;
  newDevice_.reset();
  if (!sessionOpen_) {
    store_.lock();
    account_.reset();
    wipe(password_);
  }
}

int Messenger::logout() {
  const int unsent = outbox_.clear();
  sessionOpen_ = false;
  pause();
  readTimer_.stop();
  pendingReads_.clear();
  approvedLinks_.clear();
  devices_.clear();
  crypto_ = CryptoEngine();
  username_.clear();
  deviceId_ = 0;
  emit devicesChanged();
  return unsent;
}

void Messenger::ensureOneTimePrekeys() {
  try {
    const size_t have = store_.countOneTimePrekeys();
    if (have < kOneTimePrekeyLowWatermark) {
      std::vector<std::pair<Bytes, Bytes>> fresh;
      for (size_t n = have; n < kOneTimePrekeyTarget; ++n) {
        auto kp = templar::crypto::generateX25519KeyPair();
        fresh.emplace_back(toBytes(kp.pk), toBytes(kp.sk));
      }
      store_.saveOneTimePrekeys(fresh);
    }
    // Se publican todas: el servidor ignora las que ya conoce.
    const std::vector<Bytes> publics = store_.listOneTimePrekeyPublics();
    Writer w;
    w.u32(static_cast<uint32_t>(publics.size()));
    for (const Bytes& pub : publics) w.blob(pub);
    net_.sendFrame(MsgType::PublishOtpk, w.take());
  } catch (const std::exception& e) {
    qWarning() << "No se han podido publicar claves de un solo uso:" << e.what();
  }
}

// --- Vincular: el dispositivo nuevo ---

void Messenger::onLinkRequired(const Bytes& payload) {
  if (stage_ != Stage::LoggingIn) return;
  if (sessionOpen_) {
    // Reconectando: lo han quitado de la cuenta mientras no estaba.
    emit deviceRemoved();
    return;
  }
  Reader r(payload);
  const int online = static_cast<int>(r.u32());

  stage_ = Stage::Linking;
  newDevice_.emplace();
  newDevice_->account.token = randomBytes(kDeviceTokenBytes);
  newDevice_->linkKeys = templar::crypto::generateX25519KeyPair();

  const std::string code = DeviceLink::newCode();
  DeviceLink::Request request;
  request.username = username_;
  request.deviceName = thisDeviceName();
  request.exchangePk = toBytes(newDevice_->crypto.identity().exchangeKeys().pk);
  request.signingPk = toBytes(newDevice_->crypto.identity().signingKeys().pk);
  request.linkPk = toBytes(newDevice_->linkKeys.pk);
  request.salt = DeviceLink::newSalt();
  newDevice_->linkSecret = DeviceLink::deriveKey(code, request.salt);

  Writer w;
  w.blob(request.exchangePk);
  w.blob(request.signingPk);
  w.blob(newDevice_->crypto.signedPrekey().pk, crypto_box_PUBLICKEYBYTES);
  w.blob(newDevice_->crypto.signedPrekeySignature());
  w.blob(newDevice_->account.token);
  w.str(request.deviceName);
  w.blob(request.linkPk);
  w.blob(request.salt);
  w.blob(DeviceLink::mac(newDevice_->linkSecret, request));
  net_.sendFrame(MsgType::LinkRequest, w.take());
  emit linkRequired(QString::fromStdString(code), online);
}

void Messenger::onLinkApproved(const Bytes& payload) {
  if (stage_ != Stage::Linking || !newDevice_) return;
  Reader r(payload);
  const Bytes cardBytes = r.blob();
  DeviceLink::Sealed sealed;
  sealed.ephemeralPk = r.blob();
  sealed.package = r.blob();

  auto package = DeviceLink::open(newDevice_->linkSecret, newDevice_->linkKeys, cardBytes, sealed);
  const auto card = DeviceCard::parse(cardBytes);
  const auto& id = newDevice_->crypto.identity();
  if (!package || !card || !card->verify(username_) ||
      toBytes(card->exchangePk) != toBytes(id.exchangeKeys().pk) ||
      toBytes(card->signingPk) != toBytes(id.signingKeys().pk)) {
    fail(tr("La aprobacion no es autentica: puede que alguien este interfiriendo. No se ha "
            "vinculado nada."));
    return;
  }

  try {
    Reader p(*package);
    Bytes secret = p.blob();
    auto& key = newDevice_->account.key;
    if (secret.size() != sizeof(key.sk)) throw std::runtime_error("paquete invalido");
    std::copy(secret.begin(), secret.end(), key.sk);
    sodium_memzero(secret.data(), secret.size());
    crypto_sign_ed25519_sk_to_pk(key.pk, key.sk);
    if (toBytes(key.pk) != toBytes(card->accountPk)) throw std::runtime_error("clave equivocada");
    newDevice_->account.card = cardBytes;
    std::vector<std::pair<std::string, Bytes>> contacts;
    for (uint32_t n = p.u32(); n > 0; --n) {
      std::string name = p.str();
      contacts.emplace_back(std::move(name), p.blob());
    }
    saveNewDevice(/*fromScratch=*/false);
    LocalStore::Batch batch(store_);
    for (const auto& [name, pk] : contacts) store_.setContactKey(name, pk);
    batch.commit();
    sodium_memzero(package->data(), package->size());
  } catch (const std::exception& e) {
    fail(tr("No se ha podido vincular: %1").arg(QString::fromUtf8(e.what())));
    return;
  }
  stage_ = Stage::LoggingIn;
  sendLogin(account_->token);
}

void Messenger::resetAccount() {
  if (stage_ != Stage::Linking) return;
  newOwnAccount();
  stage_ = Stage::Resetting;
  Writer w;
  writeDevice(w);
  net_.sendFrame(MsgType::ResetAccount, w.take());
}

// --- Vincular: un dispositivo que ya esta dentro ---

void Messenger::onLinkPending(const Bytes& payload) {
  Reader r(payload);
  PendingLink link;
  link.id = r.u32();
  link.request.username = username_;
  link.request.deviceName = r.str();
  link.request.exchangePk = r.blob();
  link.request.signingPk = r.blob();
  link.request.linkPk = r.blob();
  link.request.salt = r.blob();
  link.mac = r.blob();
  const QString name = QString::fromStdString(link.request.deviceName);
  const quint32 id = link.id;
  std::erase_if(pendingLinks_, [&](const PendingLink& l) { return l.id == id; });
  pendingLinks_.push_back(std::move(link));
  emit linkPending(id, name);
}

bool Messenger::approveLink(quint32 requestId, const QString& code) {
  auto it = std::find_if(pendingLinks_.begin(), pendingLinks_.end(),
                         [&](const PendingLink& l) { return l.id == requestId; });
  if (it == pendingLinks_.end() || !account_) return false;
  const DeviceLink::Request& request = it->request;
  const Bytes key = DeviceLink::deriveKey(code.toStdString(), request.salt);
  if (!DeviceLink::verifyMac(key, request, it->mac)) return false;
  if (request.exchangePk.size() != crypto_box_PUBLICKEYBYTES ||
      request.signingPk.size() != crypto_sign_PUBLICKEYBYTES) {
    return false;
  }

  const Bytes card = DeviceCard::issue(account_->key, username_, request.exchangePk.data(),
                                       request.signingPk.data())
                         .serialize();
  Writer package;
  package.blob(account_->key.sk, sizeof(account_->key.sk));
  const auto contacts = store_.contactKeys();
  package.u32(static_cast<uint32_t>(contacts.size()));
  for (const auto& [name, pk] : contacts) {
    package.str(name);
    package.blob(pk);
  }
  Bytes plaintext = package.take();
  const DeviceLink::Sealed sealed = DeviceLink::seal(key, request.linkPk, card, plaintext);
  sodium_memzero(plaintext.data(), plaintext.size());

  Writer w;
  w.u32(requestId);
  w.blob(card);
  w.blob(sealed.ephemeralPk);
  w.blob(sealed.package);
  net_.sendFrame(MsgType::LinkApprove, w.take());
  approvedLinks_.insert(requestId);
  return true;
}

void Messenger::rejectLink(quint32 requestId) {
  Writer w;
  w.u32(requestId);
  net_.sendFrame(MsgType::LinkReject, w.take());
}

void Messenger::onLinkResolved(const Bytes& payload) {
  Reader r(payload);
  const quint32 requestId = r.u32();
  const quint32 deviceId = r.u32();
  std::erase_if(pendingLinks_, [&](const PendingLink& l) { return l.id == requestId; });
  // Solo quien lo aprobo le manda el historial, o llegaria repetido.
  if (approvedLinks_.erase(requestId) != 0 && deviceId != 0) shareHistory(deviceId);
  emit linkResolved(requestId, deviceId != 0);
}

void Messenger::shareHistory(quint32 deviceId) {
  std::vector<Bytes> chunks = store_.exportHistory(kMaxHistoryToShare, kHistoryChunk);
  for (size_t i = 0; i < chunks.size(); ++i) {
    OutboundMessage m;
    m.to = username_;
    m.uid = randomBytes(kMessageIdBytes);
    m.payload = MessagePayload::encodeSyncHistory(chunks[i], i + 1 == chunks.size());
    m.onlyDevice = deviceId;
    m.quiet = true;
    outbox_.enqueue(std::move(m));
  }
}

void Messenger::onDeviceList(const Bytes& payload) {
  Reader r(payload);
  QVector<Device> devices;
  for (uint32_t n = r.u32(); n > 0; --n) {
    Device d;
    d.id = r.u32();
    d.name = QString::fromStdString(r.str());
    d.createdAt = static_cast<qint64>(r.u64());
    d.lastSeen = static_cast<qint64>(r.u64());
    d.online = r.u8() != 0;
    devices.push_back(d);
  }
  devices_ = std::move(devices);
  emit devicesChanged();
}

void Messenger::removeDevice(quint32 id) {
  Writer w;
  w.u32(id);
  net_.sendFrame(MsgType::RemoveDevice, w.take());
}

// --- Enviar ---

std::string Messenger::storedUid(const std::string& sender, const Bytes& uid) const {
  // Con el remitente dentro: nadie puede hacer que se descarte un mensaje de
  // otro mandando antes uno con su identificador.
  Writer w;
  w.str(sender);
  w.blob(uid);
  unsigned char hash[16];
  crypto_generichash(hash, sizeof(hash), w.bytes().data(), w.bytes().size(), nullptr, 0);
  char hex[sizeof(hash) * 2 + 1];
  sodium_bin2hex(hex, sizeof(hex), hash, sizeof(hash));
  return hex;
}

void Messenger::send(const std::string& conversation, const std::vector<std::string>* members,
                     const Bytes& payload) {
  OutboundMessage m;
  m.uid = randomBytes(kMessageIdBytes);
  m.payload = payload;
  if (!members && conversation != username_) {
    m.to = conversation;
    m.showWhenSent = true;
    outbox_.enqueue(std::move(m));
    return;
  }

  // En un grupo (o una nota propia) se ensena ya: no hay un unico envio cuya
  // respuesta esperar.
  Message out;
  out.conversation = conversation;
  out.isGroup = members != nullptr;
  out.sender = username_;
  out.content = MessagePayload::decode(payload);
  out.uid = storedUid(username_, m.uid);
  out.sentAt = QDateTime::currentSecsSinceEpoch();
  out.own = true;
  const Bytes uid = m.uid;
  if (members) {
    m.groupId = conversation;
    // Copia: al avisar, la interfaz podria cambiar la lista.
    const std::vector<std::string> recipients = *members;
    emit messageReady(out);
    for (const std::string& member : recipients) {
      if (member == username_) continue;
      m.to = member;
      outbox_.enqueue(m);
    }
  } else {
    emit messageReady(out);
  }
  sync(MessagePayload::encodeSyncSent(conversation, out.isGroup, static_cast<uint64_t>(out.sentAt),
                                      payload),
       uid);
}

void Messenger::shareOwn(const std::string& conversation, const Bytes& payload) {
  sync(MessagePayload::encodeSyncSent(
           conversation, false, static_cast<uint64_t>(QDateTime::currentSecsSinceEpoch()), payload),
       randomBytes(kMessageIdBytes));
}

void Messenger::sync(const Bytes& payload, const Bytes& uid) {
  if (!hasOtherDevices()) return;
  OutboundMessage m;
  m.to = username_;
  m.uid = uid;
  m.payload = payload;
  m.quiet = true;
  outbox_.enqueue(std::move(m));
}

void Messenger::markRead(const std::string& conversation) {
  if (!sessionOpen_ || !hasOtherDevices()) return;
  // Con una conversacion animada abierta seria un envio por cada mensaje.
  pendingReads_.insert(conversation);
  if (!readTimer_.isActive()) readTimer_.start();
}

void Messenger::flushReads() {
  for (const std::string& conversation : std::exchange(pendingReads_, {})) {
    sync(MessagePayload::encodeSyncRead(conversation), randomBytes(kMessageIdBytes));
  }
}

bool Messenger::trustAccount(const std::string& user, const Bytes& accountPk) {
  // La propia no se aprende: es la que es, o alguien se hace pasar por nosotros.
  if (user == username_) return account_ && accountPk == toBytes(account_->key.pk);
  const auto known = store_.contactKey(user);
  if (known && *known == accountPk) return true;
  store_.setContactKey(user, accountPk);
  if (known) emit contactKeyChanged(user);
  return true;
}

// --- Recibir ---

void Messenger::recover(const DeviceAddress& peer) {
  if (!recovered_.insert(peer).second) return;
  crypto_.renew(peer);
  OutboundMessage m;
  m.to = peer.user;
  m.uid = randomBytes(kMessageIdBytes);
  m.payload = MessagePayload::encodeNop();
  m.onlyDevice = peer.device;
  m.quiet = true;
  outbox_.enqueue(std::move(m));
}

void Messenger::onDeliver(const Bytes& payload) {
  if (stage_ != Stage::Ready) return;
  Reader r(payload);
  const uint32_t mailboxId = r.u32();
  const std::string groupId = r.str();
  DeviceAddress peer;
  peer.user = r.str();
  peer.device = r.u32();
  SealedMessage sealed;
  sealed.first = r.u8() != 0;
  sealed.card = r.blob();
  sealed.ephemeralPk = r.blob();
  sealed.oneTimePrekey = r.blob();
  sealed.ciphertext = r.blob();
  const auto sentAt = static_cast<qint64>(r.u64());

  auto ack = [&] {
    Writer w;
    w.u32(mailboxId);
    net_.sendFrame(MsgType::Ack, w.take());
  };
  if (store_.wasProcessed(mailboxId)) {
    ack();
    return;
  }

  bool needPrekeys = false;
  try {
    // El mensaje, la sesion que lo descifro y la marca de procesado se guardan
    // juntos: si falla el disco no se confirma nada, y el servidor lo repite.
    LocalStore::Batch batch(store_);
    std::optional<Bytes> plaintext;
    try {
      std::optional<DeviceCard> card;
      std::optional<templar::crypto::X25519KeyPair> otpk;
      if (sealed.first) {
        card = DeviceCard::parse(sealed.card);
        if (!card || !card->verify(peer.user) ||
            (peer.user == username_ && !trustAccount(peer.user, toBytes(card->accountPk)))) {
          throw std::runtime_error("tarjeta de dispositivo invalida");
        }
        if (sealed.oneTimePrekey.size() == crypto_box_PUBLICKEYBYTES) {
          auto secret = store_.oneTimePrekeySecret(sealed.oneTimePrekey);
          if (secret && secret->size() == crypto_box_SECRETKEYBYTES) {
            otpk.emplace();
            std::copy(sealed.oneTimePrekey.begin(), sealed.oneTimePrekey.end(), otpk->pk);
            std::copy(secret->begin(), secret->end(), otpk->sk);
          }
        }
      }
      plaintext = crypto_.decrypt(peer, sealed, otpk ? &*otpk : nullptr);
      // Hasta aqui no estaba demostrado que la tarjeta fuera de quien escribe.
      if (card) trustAccount(peer.user, toBytes(card->accountPk));
      if (otpk) {
        store_.deleteOneTimePrekey(sealed.oneTimePrekey);
        needPrekeys = store_.countOneTimePrekeys() < kOneTimePrekeyLowWatermark;
      }
      store_.savePeer(peer.user, peer.device, crypto_.exportPeer(peer));
    } catch (const std::exception& e) {
      emit undecryptable(peer.user, QString::fromUtf8(e.what()));
      recover(peer);
    }
    if (plaintext) {
      try {
        dispatch(peer.user, groupId, mailboxId, sentAt, *plaintext);
      } catch (const std::exception& e) {
        qWarning() << "Mensaje descartado:" << e.what();
      }
    }
    store_.markProcessed(mailboxId);
    batch.commit();
  } catch (const std::exception& e) {
    qWarning() << "No se ha podido guardar un mensaje:" << e.what();
    return;
  }
  ack();
  if (needPrekeys) ensureOneTimePrekeys();
}

void Messenger::dispatch(const std::string& sender, const std::string& groupId, quint32 mailboxId,
                         qint64 sentAt, const Bytes& plaintext) {
  if (plaintext.size() <= kMessageIdBytes) throw std::runtime_error("demasiado corto");
  const auto split = plaintext.begin() + static_cast<std::ptrdiff_t>(kMessageIdBytes);
  const Bytes uid(plaintext.begin(), split);
  DecodedPayload content = MessagePayload::decode(Bytes(split, plaintext.end()));
  if (content.kind == PayloadKind::Nop) return;

  Message out;
  out.uid = storedUid(sender, uid);
  out.sender = sender;
  if (sender != username_) {
    if (!isUserContent(content.kind)) throw std::runtime_error("tipo inesperado");
    if (store_.hasMessage(out.uid)) return;
    out.isGroup = !groupId.empty();
    out.conversation = out.isGroup ? groupId : sender;
    out.content = std::move(content);
    out.sentAt = sentAt;
    out.mailboxId = mailboxId;
    emit messageReady(out);
    return;
  }

  switch (content.kind) {
    case PayloadKind::SyncSent:
      if (content.conversation.empty() || store_.hasMessage(out.uid)) return;
      out.content = MessagePayload::decode(content.inner);
      if (!isUserContent(out.content.kind)) throw std::runtime_error("tipo inesperado");
      out.conversation = content.conversation;
      out.isGroup = content.isGroup;
      out.sentAt = static_cast<qint64>(content.sentAt);
      out.own = true;
      out.fromOtherDevice = true;
      emit messageReady(out);
      break;
    case PayloadKind::SyncRead:
      emit readElsewhere(content.conversation);
      break;
    case PayloadKind::SyncHistory:
      store_.importHistory(content.inner);
      if (content.last) emit historyImported();
      break;
    default:
      throw std::runtime_error("tipo inesperado");
  }
}

bool Messenger::handleFrame(MsgType type, const Bytes& payload) {
  switch (type) {
    case MsgType::RegisterOk:
      onRegisterOk();
      return true;
    case MsgType::LoginOk:
      onLoginOk(payload);
      return true;
    case MsgType::RegisterErr:
    case MsgType::LoginErr: {
      Reader r(payload);
      fail(QString::fromStdString(r.str()));
      return true;
    }
    case MsgType::LinkRequired:
      onLinkRequired(payload);
      return true;
    case MsgType::LinkApproved:
      onLinkApproved(payload);
      return true;
    case MsgType::LinkRejected: {
      if (stage_ != Stage::Linking) return true;
      Reader r(payload);
      fail(QString::fromStdString(r.str()));
      return true;
    }
    case MsgType::LinkPending:
      onLinkPending(payload);
      return true;
    case MsgType::LinkResolved:
      onLinkResolved(payload);
      return true;
    case MsgType::DeviceList:
      onDeviceList(payload);
      return true;
    case MsgType::DeviceRemoved:
      emit deviceRemoved();
      return true;
    case MsgType::PrekeyBundle:
      outbox_.handleBundle(payload);
      return true;
    case MsgType::PrekeyBundleErr:
      outbox_.handleBundleError(payload);
      return true;
    case MsgType::SendResult:
      outbox_.handleSendResult(payload);
      return true;
    case MsgType::DeliverMsg:
      onDeliver(payload);
      return true;
    default:
      return false;
  }
}

}  // namespace templar::client
