#include "Router.hpp"

#include <sodium.h>

#include <algorithm>
#include <ctime>
#include <fstream>
#include <iostream>
#include <vector>

#include "LogSafe.hpp"
#include "Session.hpp"
#include "templar/crypto/Device.hpp"
#include "templar/crypto/Identity.hpp"

namespace templar::server {

using namespace templar::proto;

namespace {

// Tope de lo que se vuelca del buzon en un login. Por encima de
// Database::kMaxPendingMailboxBytes: solo es una red de seguridad.
constexpr size_t kMaxMailboxFlushBytes = 16 * 1024 * 1024;

constexpr size_t kMaxUsernameBytes = 64;
constexpr size_t kMaxDeviceNameBytes = 64;

constexpr size_t kWatchTokenBytes = 32;
enum WatchKind : uint8_t { kWatchMessage = 0, kWatchGroupMessage = 1, kWatchInvite = 2 };

// Los tokens son aleatorios de 256 bits: basta un hash rapido para que una
// copia de la base de datos no sirva para usarlos.
Bytes hashToken(const Bytes& token) {
  Bytes out(crypto_generichash_BYTES);
  crypto_generichash(out.data(), out.size(), token.data(), token.size(), nullptr, 0);
  return out;
}

Bytes watchEvent(uint8_t kind, int64_t id, const std::string& conversationKey,
                 const std::string& title, const std::string& sender) {
  Writer w;
  w.u8(kind);
  w.u64(static_cast<uint64_t>(id));
  w.str(conversationKey);
  w.str(title);
  w.str(sender);
  return w.take();
}

bool hasControlChars(const std::string& text) {
  return std::any_of(text.begin(), text.end(),
                     [](unsigned char c) { return c < 0x20 || c == 0x7f; });
}

void sendErr(const std::shared_ptr<Session>& session, MsgType type, const std::string& reason) {
  Writer w;
  w.str(reason);
  session->deliver(type, w.take());
}

void sendGroupErr(const std::shared_ptr<Session>& session, const std::string& context,
                  const std::string& reason) {
  Writer w;
  w.str(context);
  w.str(reason);
  session->deliver(MsgType::GroupErr, w.take());
}

constexpr const char* kUpdateClient =
    "Tu version de Templar es demasiado antigua para este servidor. Actualizala.";

// Lee y valida lo que describe a un dispositivo nuevo en Register y
// ResetAccount. nullopt si algo no cuadra.
std::optional<Database::NewDevice> readDevice(Reader& r, const std::string& username,
                                              Bytes& accountPk) {
  Database::NewDevice device;
  device.card = r.blob();
  device.signedPrekeyPub = r.blob();
  device.signedPrekeySig = r.blob();
  Bytes token = r.blob();
  device.name = r.str();
  auto card = templar::crypto::DeviceCard::parse(device.card);
  if (!card || !card->verify(username) || token.size() != kDeviceTokenBytes ||
      device.name.size() > kMaxDeviceNameBytes || hasControlChars(device.name) ||
      device.signedPrekeyPub.size() != crypto_box_PUBLICKEYBYTES ||
      device.signedPrekeySig.size() != crypto_sign_BYTES ||
      !templar::crypto::verify(card->signingPk, device.signedPrekeyPub, device.signedPrekeySig)) {
    return std::nullopt;
  }
  device.tokenHash = hashToken(token);
  accountPk.assign(std::begin(card->accountPk), std::end(card->accountPk));
  return device;
}

Bytes u32Payload(uint32_t value) {
  Writer w;
  w.u32(value);
  return w.take();
}

Bytes deliverPayload(int64_t mailboxId, const std::string& groupId, const std::string& sender,
                     uint32_t senderDevice, const Database::Envelope& e, int64_t sentAt) {
  Writer w;
  w.u32(static_cast<uint32_t>(mailboxId));
  w.str(groupId);
  w.str(sender);
  w.u32(senderDevice);
  w.u8(e.isFirst ? 1 : 0);
  w.blob(e.card);
  w.blob(e.ephemeralPk);
  w.blob(e.oneTimePrekey);
  w.blob(e.ciphertext);
  w.u64(static_cast<uint64_t>(sentAt));
  return w.take();
}

void sendResult(const std::shared_ptr<Session>& session, const Bytes& messageId, SendStatus status,
                int64_t sentAt, const std::vector<uint32_t>& devices, const std::string& reason) {
  Writer w;
  w.blob(messageId);
  w.u8(static_cast<uint8_t>(status));
  w.u64(static_cast<uint64_t>(sentAt));
  w.u32(static_cast<uint32_t>(devices.size()));
  for (uint32_t id : devices) w.u32(id);
  w.str(reason);
  session->deliver(MsgType::SendResult, w.take());
}

}  // namespace

Router::Router(Database& db, BlobStore& blobStore) : db_(db), blobStore_(blobStore) {
  templar::crypto::initSodium();
}

void Router::handleFrame(const std::shared_ptr<Session>& session, MsgType type,
                         const Bytes& payload) {
  try {
    switch (type) {
      case MsgType::Register:
        handleRegister(session, payload);
        break;
      case MsgType::Login:
        handleLogin(session, payload);
        break;
      case MsgType::LinkRequest:
        handleLinkRequest(session, payload);
        break;
      case MsgType::LinkApprove:
        handleLinkApprove(session, payload);
        break;
      case MsgType::LinkReject:
        handleLinkReject(session, payload);
        break;
      case MsgType::ResetAccount:
        handleResetAccount(session, payload);
        break;
      case MsgType::ListDevices:
        if (session->isLoggedIn()) pushDeviceList(session->username());
        break;
      case MsgType::RemoveDevice:
        handleRemoveDevice(session, payload);
        break;
      case MsgType::LookupUser:
        handleLookupUser(session, payload);
        break;
      case MsgType::FetchPrekeyBundle:
        handleFetchPrekeyBundle(session, payload);
        break;
      case MsgType::SendMsg:
        handleSendMsg(session, payload);
        break;
      case MsgType::Ack:
        handleAck(session, payload);
        break;
      case MsgType::SubscribePresence:
        handleSubscribePresence(session, payload);
        break;
      case MsgType::CreateGroup:
        handleCreateGroup(session, payload);
        break;
      case MsgType::InviteToGroup:
        handleInviteToGroup(session, payload);
        break;
      case MsgType::AcceptGroupInvite:
        handleAcceptGroupInvite(session, payload);
        break;
      case MsgType::RejectGroupInvite:
        handleRejectGroupInvite(session, payload);
        break;
      case MsgType::KickFromGroup:
        handleKickFromGroup(session, payload);
        break;
      case MsgType::PublishOtpk:
        handlePublishOtpk(session, payload);
        break;
      case MsgType::LeaveGroup:
        handleLeaveGroup(session, payload);
        break;
      case MsgType::UploadBlobBegin:
        handleUploadBlobBegin(session, payload);
        break;
      case MsgType::UploadBlobChunk:
        handleUploadBlobChunk(session, payload);
        break;
      case MsgType::UploadBlobEnd:
        handleUploadBlobEnd(session, payload);
        break;
      case MsgType::SetWatch:
        handleSetWatch(session, payload);
        break;
      case MsgType::Watch:
        handleWatch(session, payload);
        break;
      case MsgType::Ping:
        handlePing(session);
        break;
      case MsgType::DownloadBlob:
        handleDownloadBlob(session, payload);
        break;
      default:
        std::cerr << "[Router] Tipo de mensaje no soportado en Fase 1: "
                  << static_cast<int>(type) << "\n";
    }
  } catch (const std::exception& e) {
    std::cerr << "[Router] Error procesando frame de '"
              << (session->username().empty() ? "?" : logSafe(session->username()))
              << "': " << logSafe(e.what())
              << "\n";
  }
}

bool Router::isRegisterLocked(const std::string& ip) {
  std::lock_guard<std::mutex> lock(registerAttemptsMutex_);
  auto it = registerAttemptsByIp_.find(ip);
  if (it == registerAttemptsByIp_.end()) return false;

  auto now = std::chrono::steady_clock::now();
  auto& timestamps = it->second;
  timestamps.erase(std::remove_if(timestamps.begin(), timestamps.end(),
                                  [&](auto t) { return now - t > kRegisterAttemptWindow; }),
                   timestamps.end());
  return timestamps.size() >= kMaxRegisterAttempts;
}

void Router::recordRegisterAttempt(const std::string& ip) {
  std::lock_guard<std::mutex> lock(registerAttemptsMutex_);
  registerAttemptsByIp_[ip].push_back(std::chrono::steady_clock::now());
}

bool Router::tryRegisterConnection(const std::string& ip) {
  std::lock_guard<std::mutex> lock(connectionsMutex_);
  int& count = connectionsByIp_[ip];
  if (count >= kMaxConnectionsPerIp) return false;
  ++count;
  return true;
}

void Router::unregisterConnection(const std::string& ip) {
  std::lock_guard<std::mutex> lock(connectionsMutex_);
  auto it = connectionsByIp_.find(ip);
  if (it == connectionsByIp_.end()) return;
  if (--it->second <= 0) connectionsByIp_.erase(it);
}

void Router::handleRegister(const std::shared_ptr<Session>& session, const Bytes& payload) {
  const std::string& ip = session->remoteAddress();
  if (isRegisterLocked(ip)) {
    // Mismo criterio que el log de login fallido de arriba -- formato
    // estable para que fail2ban lo banee por firewall.
    std::cerr << "[Servidor] Registro rechazado (limite de tasa) desde " << ip << "\n";
    sendErr(session, MsgType::RegisterErr,
           "Demasiados registros desde esta direccion. Espera un momento antes de volver a "
           "intentarlo.");
    return;
  }
  recordRegisterAttempt(ip);

  Reader r(payload);
  std::string username = r.str();
  std::string password = r.str();
  Bytes accountPk;
  std::optional<Database::NewDevice> device;
  try {
    device = readDevice(r, username, accountPk);
  } catch (const std::exception&) {
    // Los clientes de antes de los dispositivos mandan otros campos.
    sendErr(session, MsgType::RegisterErr, kUpdateClient);
    return;
  }

  if (username.empty() || username.size() > kMaxUsernameBytes || hasControlChars(username) ||
      password.size() < 8 || !device) {
    sendErr(session, MsgType::RegisterErr, "Datos de registro invalidos.");
    return;
  }

  // La contrasena viaja cifrada por el TLS de transporte (ver main.cpp) --
  // aqui solo se protege ademas con Argon2id antes de guardarla, para que
  // ni el propio operador del servidor pueda leerla en la base de datos.
  char hashBuf[crypto_pwhash_STRBYTES];
  if (crypto_pwhash_str(hashBuf, password.c_str(), password.size(),
                        crypto_pwhash_OPSLIMIT_INTERACTIVE,
                        crypto_pwhash_MEMLIMIT_INTERACTIVE) != 0) {
    sendErr(session, MsgType::RegisterErr, "Fallo interno al proteger la contrasena.");
    return;
  }

  auto deviceId = db_.createUser(username, hashBuf, accountPk, *device);
  if (!deviceId) {
    sendErr(session, MsgType::RegisterErr, "El nombre de usuario ya esta en uso.");
    return;
  }

  session->deliver(MsgType::RegisterOk, u32Payload(*deviceId));
}

bool Router::isLoginLocked(const std::string& ip) {
  std::lock_guard<std::mutex> lock(loginAttemptsMutex_);
  auto it = loginAttemptsByIp_.find(ip);
  if (it == loginAttemptsByIp_.end()) return false;
  return std::chrono::steady_clock::now() < it->second.lockedUntil;
}

void Router::recordLoginFailure(const std::string& ip) {
  std::lock_guard<std::mutex> lock(loginAttemptsMutex_);
  auto now = std::chrono::steady_clock::now();
  auto& state = loginAttemptsByIp_[ip];

  if (state.windowStart == std::chrono::steady_clock::time_point{} ||
      now - state.windowStart > kLoginFailureWindow) {
    state.failures = 0;
    state.windowStart = now;
  }

  ++state.failures;
  if (state.failures >= kMaxLoginFailures) {
    state.lockedUntil = now + kLoginLockout;
    // Se reinicia el conteo: al expirar el bloqueo, empieza una ventana
    // nueva en vez de bloquear de nuevo instantaneamente.
    state.failures = 0;
    state.windowStart = now;
  }
}

void Router::recordLoginSuccess(const std::string& ip) {
  std::lock_guard<std::mutex> lock(loginAttemptsMutex_);
  loginAttemptsByIp_.erase(ip);
}

void Router::handleLogin(const std::shared_ptr<Session>& session, const Bytes& payload) {
  if (session->isLoggedIn() || session->isWatching()) return;

  Reader r(payload);
  std::string username = r.str();
  std::string password = r.str();
  const bool oldClient = r.empty();
  Bytes token = oldClient ? Bytes() : r.blob();

  const std::string& ip = session->remoteAddress();
  if (isLoginLocked(ip)) {
    sendErr(session, MsgType::LoginErr,
           "Demasiados intentos fallidos. Espera un momento antes de volver a intentarlo.");
    return;
  }

  auto user = db_.findUser(username);
  // Mensaje de error genérico en ambos casos (usuario inexistente / password
  // incorrecta) para no filtrar qué usuarios existen.
  const char* genericErr = "Usuario o contrasena incorrectos.";

  if (!user || crypto_pwhash_str_verify(user->passwordHash.c_str(), password.c_str(),
                                        password.size()) != 0) {
    recordLoginFailure(ip);
    // Formato estable a proposito -- es la linea que un filtro de fail2ban
    // (ver deploy_server.sh/docs) busca para banear por firewall a quien
    // insiste con credenciales invalidas, por debajo del rate-limit interno
    // de arriba (que solo retrasa, no bloquea a nivel de red).
    std::cerr << "[Servidor] Login fallido desde " << ip << "\n";
    sendErr(session, MsgType::LoginErr, genericErr);
    return;
  }
  recordLoginSuccess(ip);

  if (oldClient) {
    sendErr(session, MsgType::LoginErr, kUpdateClient);
    return;
  }
  auto deviceId = token.size() == kDeviceTokenBytes ? db_.findDevice(username, hashToken(token))
                                                    : std::nullopt;
  if (!deviceId) {
    session->setLinking(username);
    session->deliver(MsgType::LinkRequired,
                     u32Payload(static_cast<uint32_t>(findOnline(username).size())));
    return;
  }

  session->setLoggedIn(username, *deviceId);
  bool wasOffline;
  {
    std::lock_guard<std::mutex> lock(onlineMutex_);
    auto& devices = online_[username];
    wasOffline = devices.empty();
    devices[*deviceId] = session;
  }
  db_.touchDevice(*deviceId);

  session->deliver(MsgType::LoginOk, u32Payload(*deviceId));
  pushDeviceList(username);
  sendMyGroups(session);
  flushGroupInvites(session);
  flushMailbox(session);
  {
    std::lock_guard<std::mutex> lock(linkMutex_);
    for (const auto& [_, request] : linkRequests_) {
      if (request.username == username) {
        session->deliver(MsgType::LinkPending, request.pendingPayload);
      }
    }
  }
  if (wasOffline) notifyPresenceSubscribers(username, true);
}

void Router::handleLinkRequest(const std::shared_ptr<Session>& session, const Bytes& payload) {
  const std::string username = session->linkingUser();
  if (username.empty()) return;

  Reader r(payload);
  LinkRequest request;
  request.username = username;
  request.session = session;
  request.exchangePk = r.blob();
  request.signingPk = r.blob();
  request.device.signedPrekeyPub = r.blob();
  request.device.signedPrekeySig = r.blob();
  Bytes token = r.blob();
  request.device.name = r.str();
  Bytes linkPk = r.blob();
  Bytes salt = r.blob();
  Bytes mac = r.blob();

  if (request.exchangePk.size() != crypto_box_PUBLICKEYBYTES ||
      request.signingPk.size() != crypto_sign_PUBLICKEYBYTES ||
      request.device.signedPrekeyPub.size() != crypto_box_PUBLICKEYBYTES ||
      request.device.signedPrekeySig.size() != crypto_sign_BYTES ||
      !templar::crypto::verify(request.signingPk.data(), request.device.signedPrekeyPub,
                               request.device.signedPrekeySig) ||
      token.size() != kDeviceTokenBytes || request.device.name.size() > kMaxDeviceNameBytes ||
      hasControlChars(request.device.name) || linkPk.size() != crypto_box_PUBLICKEYBYTES ||
      salt.size() > 64 || mac.size() > 64) {
    sendErr(session, MsgType::LinkRejected, "Peticion invalida.");
    return;
  }
  request.device.tokenHash = hashToken(token);

  Bytes pending;
  uint32_t replaced = 0;
  {
    std::lock_guard<std::mutex> lock(linkMutex_);
    // Una por conexion: pedirla otra vez sustituye a la anterior.
    for (auto it = linkRequests_.begin(); it != linkRequests_.end(); ++it) {
      if (it->second.session.lock() == session) {
        replaced = it->first;
        linkRequests_.erase(it);
        break;
      }
    }
    uint32_t id = nextLinkId_++;
    Writer w;
    w.u32(id);
    w.str(request.device.name);
    w.blob(request.exchangePk);
    w.blob(request.signingPk);
    w.blob(linkPk);
    w.blob(salt);
    w.blob(mac);
    pending = request.pendingPayload = w.take();
    linkRequests_[id] = std::move(request);
  }
  if (replaced) resolveLink(replaced, username, 0);
  deliverToUser(username, MsgType::LinkPending, pending);
}

void Router::resolveLink(uint32_t requestId, const std::string& username, uint32_t deviceId) {
  Writer w;
  w.u32(requestId);
  w.u32(deviceId);
  deliverToUser(username, MsgType::LinkResolved, w.take());
}

void Router::handleLinkApprove(const std::shared_ptr<Session>& session, const Bytes& payload) {
  if (!session->isLoggedIn()) return;

  Reader r(payload);
  uint32_t requestId = r.u32();
  Bytes cardBytes = r.blob();
  Bytes ephemeralPk = r.blob();
  Bytes package = r.blob();

  LinkRequest request;
  {
    std::lock_guard<std::mutex> lock(linkMutex_);
    auto it = linkRequests_.find(requestId);
    if (it == linkRequests_.end() || it->second.username != session->username()) return;
    request = std::move(it->second);
    linkRequests_.erase(it);
  }

  auto card = templar::crypto::DeviceCard::parse(cardBytes);
  auto user = db_.findUser(session->username());
  auto target = request.session.lock();
  std::optional<uint32_t> deviceId;
  std::string reason = "La aprobacion no es valida.";
  if (target && user && card && card->verify(session->username()) &&
      std::equal(user->accountPk.begin(), user->accountPk.end(), std::begin(card->accountPk),
                 std::end(card->accountPk)) &&
      std::equal(request.exchangePk.begin(), request.exchangePk.end(),
                 std::begin(card->exchangePk), std::end(card->exchangePk)) &&
      std::equal(request.signingPk.begin(), request.signingPk.end(), std::begin(card->signingPk),
                 std::end(card->signingPk))) {
    request.device.card = cardBytes;
    deviceId = db_.addDevice(session->username(), request.device);
    reason = "La cuenta ya tiene el maximo de dispositivos. Quita alguno.";
  }
  if (deviceId) {
    Writer w;
    w.blob(cardBytes);
    w.blob(ephemeralPk);
    w.blob(package);
    target->deliver(MsgType::LinkApproved, w.take());
    std::cout << "[Servidor] Dispositivo vinculado a '" << logSafe(session->username()) << "'\n";
  } else if (target) {
    sendErr(target, MsgType::LinkRejected, reason);
  }
  resolveLink(requestId, session->username(), deviceId.value_or(0));
  if (deviceId) pushDeviceList(session->username());
}

void Router::handleLinkReject(const std::shared_ptr<Session>& session, const Bytes& payload) {
  if (!session->isLoggedIn()) return;

  Reader r(payload);
  uint32_t requestId = r.u32();
  std::shared_ptr<Session> target;
  {
    std::lock_guard<std::mutex> lock(linkMutex_);
    auto it = linkRequests_.find(requestId);
    if (it == linkRequests_.end() || it->second.username != session->username()) return;
    target = it->second.session.lock();
    linkRequests_.erase(it);
  }
  if (target) sendErr(target, MsgType::LinkRejected, "Se ha rechazado desde otro dispositivo.");
  resolveLink(requestId, session->username(), 0);
}

void Router::handleResetAccount(const std::shared_ptr<Session>& session, const Bytes& payload) {
  const std::string username = session->linkingUser();
  if (username.empty()) return;

  Reader r(payload);
  Bytes accountPk;
  auto device = readDevice(r, username, accountPk);
  if (!device) {
    sendErr(session, MsgType::RegisterErr, "Datos invalidos.");
    return;
  }
  auto previous = db_.listDevices(username);
  uint32_t deviceId = db_.resetAccount(username, accountPk, *device);
  std::cout << "[Servidor] '" << logSafe(username) << "' empieza con claves nuevas desde "
            << session->remoteAddress() << "\n";
  for (const auto& old : previous) disconnectDevice(username, old.id);
  session->deliver(MsgType::RegisterOk, u32Payload(deviceId));
}

void Router::handleRemoveDevice(const std::shared_ptr<Session>& session, const Bytes& payload) {
  if (!session->isLoggedIn()) return;

  Reader r(payload);
  uint32_t deviceId = r.u32();
  if (!db_.removeDevice(session->username(), deviceId)) return;
  disconnectDevice(session->username(), deviceId);
  pushDeviceList(session->username());
}

void Router::disconnectDevice(const std::string& username, uint32_t deviceId) {
  std::shared_ptr<Session> watcher;
  {
    std::lock_guard<std::mutex> lock(onlineMutex_);
    auto it = watchers_.find(username);
    if (it != watchers_.end()) {
      auto device = it->second.find(deviceId);
      if (device != it->second.end()) watcher = device->second.lock();
    }
  }
  // Al reconectar recibira WatchErr y dejara de insistir.
  if (watcher) watcher->revoke();
  if (auto target = findOnlineDevice(username, deviceId)) {
    target->deliver(MsgType::DeviceRemoved, {});
    target->revoke();
  }
}

void Router::pushDeviceList(const std::string& username) {
  auto devices = db_.listDevices(username);
  Writer w;
  w.u32(static_cast<uint32_t>(devices.size()));
  for (const auto& device : devices) {
    w.u32(device.id);
    w.str(device.name);
    w.u64(static_cast<uint64_t>(device.createdAt));
    w.u64(static_cast<uint64_t>(device.lastSeen));
    w.u8(findOnlineDevice(username, device.id) ? 1 : 0);
  }
  deliverToUser(username, MsgType::DeviceList, w.take());
}

void Router::handleLookupUser(const std::shared_ptr<Session>& session, const Bytes& payload) {
  if (!session->isLoggedIn()) return;

  Reader r(payload);
  std::string target = r.str();

  Writer w;
  w.str(target);
  w.u8(db_.findUser(target) ? 1 : 0);
  session->deliver(MsgType::LookupUserResult, w.take());
}

void Router::handleFetchPrekeyBundle(const std::shared_ptr<Session>& session, const Bytes& payload) {
  if (!session->isLoggedIn()) return;

  Reader r(payload);
  std::string target = r.str();
  uint32_t count = r.u32();
  if (count > kMaxDevicesPerUser) return;
  std::vector<uint32_t> wanted;
  for (uint32_t i = 0; i < count; ++i) wanted.push_back(r.u32());

  if (!db_.findUser(target)) {
    Writer w;
    w.str(target);
    w.str("Usuario '" + target + "' no encontrado.");
    session->deliver(MsgType::PrekeyBundleErr, w.take());
    return;
  }

  auto devices = db_.listDevices(target);
  std::erase_if(devices, [&](const auto& device) {
    return device.id == session->deviceId() ||
           (!wanted.empty() && std::find(wanted.begin(), wanted.end(), device.id) == wanted.end());
  });

  Writer w;
  w.str(target);
  w.u32(static_cast<uint32_t>(devices.size()));
  for (const auto& device : devices) {
    w.u32(device.id);
    w.blob(device.card);
    w.blob(device.signedPrekeyPub);
    w.blob(device.signedPrekeySig);
    // Si no queda ninguna, el iniciador cae al modo de 3-DH (ver
    // PrekeyBundle::hasOneTimePrekey en el cliente).
    w.blob(db_.takeOneTimePrekey(device.id).value_or(Bytes()));
  }
  session->deliver(MsgType::PrekeyBundle, w.take());
}

void Router::handlePublishOtpk(const std::shared_ptr<Session>& session, const Bytes& payload) {
  if (!session->isLoggedIn()) return;

  Reader r(payload);
  uint32_t count = r.u32();
  if (count > 200) return;  // cota de seguridad ante un cliente que mande un lote absurdo

  std::vector<Bytes> publicKeys;
  publicKeys.reserve(count);
  for (uint32_t i = 0; i < count; ++i) {
    Bytes pub = r.blob();
    if (pub.size() != crypto_box_PUBLICKEYBYTES) continue;  // descarta silenciosamente lo invalido
    publicKeys.push_back(std::move(pub));
  }

  db_.addOneTimePrekeys(session->deviceId(), publicKeys);
}

void Router::handleSendMsg(const std::shared_ptr<Session>& session, const Bytes& payload) {
  if (!session->isLoggedIn()) return;

  Reader r(payload);
  Database::OutgoingMessage message;
  message.messageId = r.blob();
  message.sender = session->username();
  message.senderDevice = session->deviceId();
  message.recipient = r.str();
  message.groupId = r.str();
  message.onlyDevice = r.u32();
  message.quiet = r.u8() != 0;
  uint32_t count = r.u32();
  if (message.messageId.size() != kMessageIdBytes || count > kMaxDevicesPerUser) return;
  size_t biggest = 0;
  for (uint32_t i = 0; i < count; ++i) {
    Database::Envelope e;
    e.deviceId = r.u32();
    e.isFirst = r.u8() != 0;
    e.card = r.blob();
    e.ephemeralPk = r.blob();
    e.oneTimePrekey = r.blob();
    e.ciphertext = r.blob();
    if (e.card.size() > crypto::DeviceCard::kSize ||
        e.ephemeralPk.size() > crypto_box_PUBLICKEYBYTES ||
        e.oneTimePrekey.size() > crypto_box_PUBLICKEYBYTES) {
      return;
    }
    biggest = std::max(biggest, e.ciphertext.size());
    message.envelopes.push_back(std::move(e));
  }

  auto fail = [&](const std::string& reason) {
    sendResult(session, message.messageId, SendStatus::Error, 0, {}, reason);
  };
  // Sin este limite, alguien podria usar SendMsg como canal alternativo para
  // volcar megas en el buzon de una victima, sin pasar por BlobStore.
  if (biggest > kMaxCiphertextBytes) {
    fail("Mensaje no enviado: es demasiado largo.");
    return;
  }
  // Autorizacion server-side: tanto quien manda como el destinatario deben
  // ser miembros actuales del grupo.
  if (!message.groupId.empty() && (!db_.isGroupMember(message.groupId, message.sender) ||
                                   !db_.isGroupMember(message.groupId, message.recipient))) {
    std::cerr << "[Router] SendMsg: '" << logSafe(message.sender) << "' o '"
              << logSafe(message.recipient) << "' no es miembro de '" << logSafe(message.groupId)
              << "'\n";
    fail("Mensaje NO entregado a '" + message.recipient + "': ya no esta en el grupo.");
    return;
  }

  using Status = Database::StoreResult::Status;
  Database::StoreResult result = db_.storeMessage(message);
  switch (result.status) {
    case Status::Stale:
      sendResult(session, message.messageId, SendStatus::Stale, 0, result.devices, "");
      return;
    case Status::MailboxFull:
      std::cerr << "[Router] Buzon de '" << logSafe(message.recipient) << "' lleno\n";
      fail("Mensaje NO entregado a '" + message.recipient +
           "': tiene demasiados mensajes pendientes. Prueba cuando se haya conectado.");
      return;
    case Status::Duplicate:
      sendResult(session, message.messageId, SendStatus::Ok, result.sentAt, {}, "");
      return;
    case Status::Stored:
      break;
  }

  // Quien no este conectado lo recibira en su proximo login (flushMailbox).
  for (size_t i = 0; i < message.envelopes.size(); ++i) {
    const Database::Envelope& e = message.envelopes[i];
    if (result.mailboxIds[i] == 0) continue;
    if (auto device = findOnlineDevice(message.recipient, e.deviceId)) {
      device->deliver(MsgType::DeliverMsg,
                      deliverPayload(result.mailboxIds[i], message.groupId, message.sender,
                                     message.senderDevice, e, result.sentAt));
    }
    if (!message.quiet) {
      const bool group = !message.groupId.empty();
      notifyWatchers(message.recipient, e.deviceId, group ? kWatchGroupMessage : kWatchMessage,
                     result.mailboxIds[i], group ? message.groupId : message.sender,
                     message.sender);
    }
  }
  sendResult(session, message.messageId, SendStatus::Ok, result.sentAt, {}, "");
}

void Router::handleSubscribePresence(const std::shared_ptr<Session>& session, const Bytes& payload) {
  if (!session->isLoggedIn()) return;

  Reader r(payload);
  std::string target = r.str();
  if (target.size() > kMaxUsernameBytes) return;

  bool isOnline;
  {
    std::lock_guard<std::mutex> lock(onlineMutex_);
    auto& targets = presenceTargets_[session.get()];
    if (targets.size() < kMaxPresenceSubscriptions && targets.insert(target).second) {
      presenceSubscribers_[target][session.get()] = session;
    }
    isOnline = online_.contains(target);
  }

  Writer w;
  w.str(target);
  w.u8(isOnline ? 1 : 0);
  session->deliver(MsgType::PresenceUpdate, w.take());
}

void Router::notifyPresenceSubscribers(const std::string& username, bool isOnline) {
  Writer w;
  w.str(username);
  w.u8(isOnline ? 1 : 0);
  Bytes payload = w.take();

  std::lock_guard<std::mutex> lock(onlineMutex_);
  auto it = presenceSubscribers_.find(username);
  if (it == presenceSubscribers_.end()) return;
  for (const auto& [_, weakSession] : it->second) {
    if (auto subscriber = weakSession.lock()) {
      subscriber->deliver(MsgType::PresenceUpdate, payload);
    }
  }
}

void Router::handleAck(const std::shared_ptr<Session>& session, const Bytes& payload) {
  if (!session->isLoggedIn()) return;

  Reader r(payload);
  uint32_t mailboxId = r.u32();
  db_.ackMessage(mailboxId, session->deviceId());
}

void Router::flushMailbox(const std::shared_ptr<Session>& session) {
  size_t flushed = 0;
  for (const auto& row : db_.fetchPending(session->deviceId())) {
    flushed += row.envelope.ciphertext.size();
    if (flushed > kMaxMailboxFlushBytes) break;
    session->deliver(MsgType::DeliverMsg, deliverPayload(row.id, row.groupId, row.sender,
                                                         row.senderDevice, row.envelope,
                                                         row.sentAt));
  }
}

void Router::flushGroupInvites(const std::shared_ptr<Session>& session) {
  for (const auto& row : db_.fetchPendingInvites(session->username())) {
    pushGroupInvite(session, row.id, row.groupId, row.groupName, row.inviterUsername);
  }
}

void Router::sendMyGroups(const std::shared_ptr<Session>& session) {
  auto groups = db_.listGroupsForUser(session->username());

  Writer w;
  w.u32(static_cast<uint32_t>(groups.size()));
  for (const auto& gwm : groups) {
    w.str(gwm.group.id);
    w.str(gwm.group.name);
    w.str(gwm.group.adminUsername);
    w.u32(static_cast<uint32_t>(gwm.members.size()));
    for (const auto& member : gwm.members) w.str(member);
  }
  session->deliver(MsgType::MyGroups, w.take());
}

void Router::pushGroupInvite(const std::shared_ptr<Session>& session, int64_t inviteId,
                             const std::string& groupId, const std::string& groupName,
                             const std::string& inviter) {
  Writer w;
  w.u32(static_cast<uint32_t>(inviteId));
  w.str(groupId);
  w.str(groupName);
  w.str(inviter);
  session->deliver(MsgType::GroupInvite, w.take());
}

void Router::handleSetWatch(const std::shared_ptr<Session>& session, const Bytes& payload) {
  if (!session->isLoggedIn()) return;

  Reader r(payload);
  bool enable = r.u8() != 0;
  Bytes token = r.blob();
  if (token.size() != kWatchTokenBytes) return;
  if (enable) {
    db_.setWatchToken(session->deviceId(), hashToken(token));
  } else {
    db_.removeWatchToken(session->deviceId());
    std::lock_guard<std::mutex> lock(onlineMutex_);
    auto it = watchers_.find(session->username());
    if (it != watchers_.end()) {
      it->second.erase(session->deviceId());
      if (it->second.empty()) watchers_.erase(it);
    }
  }

  Writer w;
  w.u8(enable ? 1 : 0);
  session->deliver(MsgType::SetWatchOk, w.take());
}

void Router::handleWatch(const std::shared_ptr<Session>& session, const Bytes& payload) {
  if (session->isLoggedIn() || session->isWatching()) return;

  Reader r(payload);
  std::string username = r.str();
  Bytes token = r.blob();
  auto sinceMessage = static_cast<int64_t>(r.u64());
  auto sinceInvite = static_cast<int64_t>(r.u64());

  // Un token caducado no cuenta como login fallido: lo mandaria una y otra vez
  // el movil de alguien legitimo, y fail2ban acabaria bloqueandolo.
  auto deviceId = token.size() == kWatchTokenBytes
                      ? db_.findWatchDevice(username, hashToken(token))
                      : std::nullopt;
  if (!deviceId) {
    session->deliver(MsgType::WatchErr, {});
    return;
  }

  session->setWatching(username);
  {
    std::lock_guard<std::mutex> lock(onlineMutex_);
    watchers_[username][*deviceId] = session;
  }
  session->deliver(MsgType::WatchOk, {});

  // Despues de apuntarlo en watchers_: lo que llegue entre medias puede salir
  // dos veces, pero nunca perderse.
  for (const auto& row : db_.fetchPendingSummaries(*deviceId, sinceMessage)) {
    bool group = !row.groupId.empty();
    session->deliver(MsgType::WatchEvent,
                     watchEvent(group ? kWatchGroupMessage : kWatchMessage, row.id,
                                group ? row.groupId : row.senderUsername,
                                group ? row.groupName : row.senderUsername, row.senderUsername));
  }
  for (const auto& row : db_.fetchPendingInvites(username)) {
    if (row.id <= sinceInvite) continue;
    session->deliver(MsgType::WatchEvent, watchEvent(kWatchInvite, row.id, row.groupId,
                                                     row.groupName, row.inviterUsername));
  }
}

void Router::handlePing(const std::shared_ptr<Session>& session) {
  if (session->isWatching()) {
    session->touchWatch();
  } else if (!session->isLoggedIn()) {
    return;
  }
  session->deliver(MsgType::Pong, {});
}

void Router::notifyWatchers(const std::string& username, uint32_t onlyDevice, uint8_t kind, int64_t id,
                            const std::string& conversationKey, const std::string& sender) {
  std::vector<std::shared_ptr<Session>> targets;
  {
    std::lock_guard<std::mutex> lock(onlineMutex_);
    auto it = watchers_.find(username);
    if (it == watchers_.end()) return;
    for (const auto& [deviceId, weakSession] : it->second) {
      if (onlyDevice != 0 && deviceId != onlyDevice) continue;
      if (auto watcher = weakSession.lock()) targets.push_back(std::move(watcher));
    }
  }
  if (targets.empty()) return;

  std::string title = sender;
  if (kind != kWatchMessage) {
    auto group = db_.findGroup(conversationKey);
    title = group ? group->name : "";
  }
  Bytes payload = watchEvent(kind, id, conversationKey, title, sender);
  for (const auto& watcher : targets) watcher->deliver(MsgType::WatchEvent, payload);
}

std::vector<std::shared_ptr<Session>> Router::findOnline(const std::string& username) {
  std::lock_guard<std::mutex> lock(onlineMutex_);
  std::vector<std::shared_ptr<Session>> out;
  auto it = online_.find(username);
  if (it == online_.end()) return out;
  for (const auto& [_, weakSession] : it->second) {
    if (auto session = weakSession.lock()) out.push_back(std::move(session));
  }
  return out;
}

std::shared_ptr<Session> Router::findOnlineDevice(const std::string& username, uint32_t deviceId) {
  std::lock_guard<std::mutex> lock(onlineMutex_);
  auto it = online_.find(username);
  if (it == online_.end()) return nullptr;
  auto device = it->second.find(deviceId);
  return device == it->second.end() ? nullptr : device->second.lock();
}

void Router::deliverToUser(const std::string& username, MsgType type, const Bytes& payload,
                           const Session* except) {
  for (const auto& session : findOnline(username)) {
    if (session.get() != except) session->deliver(type, payload);
  }
}

void Router::handleCreateGroup(const std::shared_ptr<Session>& session, const Bytes& payload) {
  if (!session->isLoggedIn()) return;

  Reader r(payload);
  std::string name = r.str();
  if (name.empty() || name.size() > 128) {
    sendGroupErr(session, "create", "Nombre de grupo invalido.");
    return;
  }

  std::string groupId = db_.createGroup(name, session->username());

  Writer w;
  w.str(groupId);
  w.str(name);
  session->deliver(MsgType::GroupCreated, w.take());
  for (const auto& other : findOnline(session->username())) {
    if (other != session) sendMyGroups(other);
  }
}

void Router::handleInviteToGroup(const std::shared_ptr<Session>& session, const Bytes& payload) {
  if (!session->isLoggedIn()) return;

  Reader r(payload);
  std::string groupId = r.str();
  std::string invitee = r.str();

  auto group = db_.findGroup(groupId);
  if (!group) {
    sendGroupErr(session, "invite", "El grupo ya no existe.");
    return;
  }
  if (group->adminUsername != session->username()) {
    sendGroupErr(session, "invite", "Solo el admin del grupo puede invitar.");
    return;
  }
  if (!db_.findUser(invitee)) {
    sendGroupErr(session, "invite", "El usuario '" + invitee + "' no existe.");
    return;
  }
  if (db_.isGroupMember(groupId, invitee)) {
    sendGroupErr(session, "invite", "'" + invitee + "' ya es miembro del grupo.");
    return;
  }

  int64_t inviteId;
  try {
    inviteId = db_.enqueueGroupInvite(groupId, invitee, session->username());
  } catch (const std::exception& e) {
    sendGroupErr(session, "invite", e.what());
    return;
  }

  for (const auto& inviteeSession : findOnline(invitee)) {
    pushGroupInvite(inviteeSession, inviteId, groupId, group->name, session->username());
  }
  // Si esta offline, se le manda al hacer login (flushGroupInvites).
  notifyWatchers(invitee, 0, kWatchInvite, inviteId, groupId, session->username());
}

void Router::handleAcceptGroupInvite(const std::shared_ptr<Session>& session, const Bytes& payload) {
  if (!session->isLoggedIn()) return;

  Reader r(payload);
  uint32_t inviteId = r.u32();

  auto groupId = db_.resolveInvite(inviteId, session->username());
  if (!groupId) return;  // invitacion inexistente o de otro usuario -- se ignora
  deliverToUser(session->username(), MsgType::GroupInviteResolved, u32Payload(inviteId),
                session.get());

  db_.addGroupMember(*groupId, session->username());

  // El recien llegado no tenia nombre/admin/lista de miembros de este grupo
  // (solo sabia el id y el nombre por la invitacion) -- se le manda el
  // snapshot completo, igual que al hacer login, para que quede consistente
  // de una sola vez en vez de reconstruirlo a partir de deltas.
  for (const auto& own : findOnline(session->username())) sendMyGroups(own);

  // Avisa al resto de miembros ya existentes para que refresquen su lista
  // en tiempo real si estan online (el recien llegado tambien esta en esta
  // lista y se auto-notifica, pero es un no-op inofensivo del lado cliente).
  Writer w;
  w.str(*groupId);
  w.str(session->username());
  Bytes notif = w.take();
  for (const auto& member : db_.listGroupMembers(*groupId)) {
    deliverToUser(member, MsgType::GroupMemberJoined, notif);
  }
}

void Router::handleRejectGroupInvite(const std::shared_ptr<Session>& session, const Bytes& payload) {
  if (!session->isLoggedIn()) return;

  Reader r(payload);
  uint32_t inviteId = r.u32();
  if (!db_.resolveInvite(inviteId, session->username())) return;  // solo borra, no une
  deliverToUser(session->username(), MsgType::GroupInviteResolved, u32Payload(inviteId),
                session.get());
}

void Router::handleKickFromGroup(const std::shared_ptr<Session>& session, const Bytes& payload) {
  if (!session->isLoggedIn()) return;

  Reader r(payload);
  std::string groupId = r.str();
  std::string target = r.str();

  auto group = db_.findGroup(groupId);
  if (!group) {
    sendGroupErr(session, "kick", "El grupo ya no existe.");
    return;
  }
  if (group->adminUsername != session->username()) {
    sendGroupErr(session, "kick", "Solo el admin del grupo puede expulsar.");
    return;
  }
  if (target == group->adminUsername) {
    sendGroupErr(session, "kick", "El admin no puede expulsarse a si mismo.");
    return;
  }
  if (!db_.isGroupMember(groupId, target)) {
    sendGroupErr(session, "kick", "'" + target + "' no es miembro del grupo.");
    return;
  }

  // Se captura la lista ANTES de borrar: el propio expulsado tambien debe
  // enterarse (para quitar el grupo de su barra lateral), y ya no
  // aparecera en group_members despues de removeGroupMember.
  std::vector<std::string> membersBeforeKick = db_.listGroupMembers(groupId);
  db_.removeGroupMember(groupId, target);

  Writer w;
  w.str(groupId);
  w.str(target);
  Bytes notif = w.take();
  for (const auto& member : membersBeforeKick) {
    deliverToUser(member, MsgType::GroupMemberKicked, notif);
  }
}

void Router::handleLeaveGroup(const std::shared_ptr<Session>& session, const Bytes& payload) {
  if (!session->isLoggedIn()) return;

  Reader r(payload);
  std::string groupId = r.str();

  auto group = db_.findGroup(groupId);
  if (!group) return;
  if (!db_.isGroupMember(groupId, session->username())) return;

  // Se captura ANTES de borrar (mismo motivo que en el kick): hace falta
  // saber quien quedaba para poder avisarles.
  std::vector<std::string> membersBefore = db_.listGroupMembers(groupId);
  db_.removeGroupMember(groupId, session->username());
  for (const auto& other : findOnline(session->username())) {
    if (other != session) sendMyGroups(other);
  }

  std::vector<std::string> remaining;
  for (const auto& member : membersBefore) {
    if (member != session->username()) remaining.push_back(member);
  }

  if (remaining.empty()) {
    // Nadie mas en el grupo: no tiene sentido dejarlo huerfano.
    db_.deleteGroup(groupId);
    return;
  }

  std::string currentAdmin = group->adminUsername;
  if (currentAdmin == session->username()) {
    // El admin se va y quedan mas personas: se promueve automaticamente al
    // mas antiguo de los que quedan (membersBefore ya viene ordenado por
    // joined_at, y remaining preserva ese orden al filtrar).
    currentAdmin = remaining.front();
    db_.setGroupAdmin(groupId, currentAdmin);
  }

  Writer w;
  w.str(groupId);
  w.str(session->username());
  w.str(currentAdmin);
  Bytes notif = w.take();
  for (const auto& member : remaining) {
    deliverToUser(member, MsgType::GroupMemberLeft, notif);
  }
  // El que se va no recibe esta notificacion -- ya actualizo su propia UI
  // de inmediato al mandar LeaveGroup, sin esperar al servidor.
}

void Router::handleUploadBlobBegin(const std::shared_ptr<Session>& session, const Bytes& payload) {
  if (!session->isLoggedIn()) return;

  Reader r(payload);
  uint64_t totalSize = r.u64();
  r.str();  // filename: solo informativo (el cliente lo repite en el error si hace falta),
            // no se guarda -- el nombre real viaja dentro de FileBlobPointer, cifrado.

  try {
    std::string blobId = blobStore_.beginUpload(session->username(), totalSize);
    Writer w;
    w.str(blobId);
    session->deliver(MsgType::UploadBlobBeginOk, w.take());
  } catch (const std::exception& e) {
    sendErr(session, MsgType::UploadBlobBeginErr, e.what());
  }
}

void Router::handleUploadBlobChunk(const std::shared_ptr<Session>& session, const Bytes& payload) {
  if (!session->isLoggedIn()) return;

  Reader r(payload);
  std::string blobId = r.str();
  Bytes chunk = r.blob();

  try {
    blobStore_.appendChunk(blobId, session->username(), chunk);
  } catch (const std::exception& e) {
    // Sin respuesta de error dedicada por fragmento (a diferencia de
    // Begin/End) -- mismo criterio que SendGroupMsg: un fragmento suelto
    // rechazado no es motivo para colgar la conexion, y UploadBlobEnd (que
    // si tiene su propio error) es donde el cliente se entera de que algo
    // fue mal en general.
    std::cerr << "[Router] UploadBlobChunk fallo: " << logSafe(e.what()) << "\n";
  }
}

void Router::handleUploadBlobEnd(const std::shared_ptr<Session>& session, const Bytes& payload) {
  if (!session->isLoggedIn()) return;

  Reader r(payload);
  std::string blobId = r.str();

  try {
    blobStore_.finishUpload(blobId, session->username());
    Writer w;
    w.str(blobId);
    session->deliver(MsgType::UploadBlobEndOk, w.take());
  } catch (const std::exception& e) {
    sendErr(session, MsgType::UploadBlobEndErr, e.what());
  }
}

void Router::handleDownloadBlob(const std::shared_ptr<Session>& session, const Bytes& payload) {
  if (!session->isLoggedIn()) return;

  Reader r(payload);
  std::string blobId = r.str();

  auto path = blobStore_.pathForCompletedBlob(blobId);
  std::ifstream in;
  if (path) in.open(*path, std::ios::binary);
  if (!path || !in) {
    Writer w;
    w.str(blobId);
    w.str("No existe, no termino de subirse, o ya caduco.");
    session->deliver(MsgType::BlobNotFound, w.take());
    return;
  }

  if (!session->sendBlob(blobId, std::move(in))) {
    Writer w;
    w.str(blobId);
    w.str("Demasiadas descargas a la vez, espera a que termine alguna.");
    session->deliver(MsgType::BlobNotFound, w.take());
  }
}

void Router::onDisconnect(const std::shared_ptr<Session>& session) {
  unregisterConnection(session->remoteAddress());

  if (session->isWatching()) {
    std::lock_guard<std::mutex> lock(onlineMutex_);
    auto it = watchers_.find(session->watchedUser());
    if (it == watchers_.end()) return;
    std::erase_if(it->second, [&](const auto& entry) {
      auto watcher = entry.second.lock();
      return !watcher || watcher == session;
    });
    if (it->second.empty()) watchers_.erase(it);
    return;
  }
  if (!session->linkingUser().empty()) {
    uint32_t abandoned = 0;
    {
      std::lock_guard<std::mutex> lock(linkMutex_);
      for (auto it = linkRequests_.begin(); it != linkRequests_.end(); ++it) {
        if (it->second.session.lock() != session) continue;
        abandoned = it->first;
        linkRequests_.erase(it);
        break;
      }
    }
    if (abandoned) resolveLink(abandoned, session->linkingUser(), 0);
    return;
  }
  // No isLoggedIn(): a un dispositivo quitado tambien hay que darlo de baja.
  if (session->username().empty()) return;

  bool wentOffline = false;
  {
    std::lock_guard<std::mutex> lock(onlineMutex_);
    auto it = online_.find(session->username());
    if (it != online_.end()) {
      auto device = it->second.find(session->deviceId());
      if (device != it->second.end() && device->second.lock() == session) it->second.erase(device);
      if (it->second.empty()) {
        online_.erase(it);
        wentOffline = true;
      }
    }

    auto targets = presenceTargets_.find(session.get());
    if (targets != presenceTargets_.end()) {
      for (const auto& target : targets->second) {
        auto subs = presenceSubscribers_.find(target);
        if (subs == presenceSubscribers_.end()) continue;
        subs->second.erase(session.get());
        if (subs->second.empty()) presenceSubscribers_.erase(subs);
      }
      presenceTargets_.erase(targets);
    }
  }
  // Si el usuario ya volvio a entrar por otra conexion (reconexion tras un
  // corte), la vieja muere mas tarde y no debe marcarlo como desconectado.
  if (wentOffline) notifyPresenceSubscribers(session->username(), false);
  try {
    db_.touchDevice(session->deviceId());
    pushDeviceList(session->username());
  } catch (const std::exception& e) {
    std::cerr << "[Router] onDisconnect: " << logSafe(e.what()) << "\n";
  }
}

}  // namespace templar::server
