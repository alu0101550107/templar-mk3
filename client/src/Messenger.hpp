#pragma once

#include <QObject>
#include <QString>
#include <QTimer>
#include <QVector>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "CryptoEngine.hpp"
#include "DeviceLink.hpp"
#include "LocalStore.hpp"
#include "MessagePayload.hpp"
#include "NetworkManager.hpp"
#include "OutboundQueue.hpp"

namespace templar::client {

// Lo comun a los dos clientes entre la red y la pantalla: entrar en la cuenta,
// vincular dispositivos, cifrar, descifrar y mantener iguales todos los
// dispositivos de una persona. Las interfaces solo ensenan lo que dicen estas
// senales y guardan el historial.
class Messenger : public QObject {
  Q_OBJECT

 public:
  struct Device {
    quint32 id = 0;
    QString name;
    qint64 createdAt = 0;
    qint64 lastSeen = 0;
    bool online = false;
  };

  // Un mensaje que hay que ensenar y guardar.
  struct Message {
    std::string conversation;  // usuario o id de grupo
    bool isGroup = false;
    std::string sender;
    DecodedPayload content;    // Text, TextReply o FileBlobPointer
    std::string uid;           // para LocalStore::appendHistoryLine
    qint64 sentAt = 0;
    bool own = false;
    bool fromOtherDevice = false;  // propio, pero escrito en otro dispositivo
    quint32 mailboxId = 0;         // solo los ajenos
  };

  Messenger(NetworkManager& net, LocalStore& store, QObject* parent = nullptr);
  ~Messenger() override;

  // Con la conexion ya abierta. Acaban en registered(), loggedIn(),
  // linkRequired() o authFailed().
  void registerAccount(const std::string& username, const std::string& password);
  void login(const std::string& username, const std::string& password);
  // Tras linkRequired(): se han perdido los demas dispositivos. Deja la cuenta
  // solo con este y claves nuevas.
  void resetAccount();

  // true si el mensaje del servidor era para esta clase.
  bool handleFrame(templar::proto::MsgType type, const Bytes& payload);

  // Se ha cortado la conexion. Lo pendiente sale al volver a entrar.
  void pause();
  // Se cierra la sesion: olvida las claves y cierra el almacen. Devuelve cuantos
  // mensajes se quedan sin enviar.
  int logout();
  // ¿Es la contraseña con la que se abrio la sesion? Solo mientras se conserva.
  bool checkPassword(const std::string& password) const {
    return sessionOpen_ && !password_.empty() && password == password_;
  }

  // members: los del grupo, o nullptr en un chat normal (o con uno mismo).
  void send(const std::string& conversation, const std::vector<std::string>* members,
            const Bytes& payload);
  // Solo a los demas dispositivos propios: lo que aqui ya esta en pantalla.
  void shareOwn(const std::string& conversation, const Bytes& payload);
  void markRead(const std::string& conversation);

  const QVector<Device>& devices() const { return devices_; }
  quint32 deviceId() const { return deviceId_; }
  bool hasOtherDevices() const { return devices_.size() > 1; }
  void removeDevice(quint32 id);

  // false si el codigo no es el que ensena el otro dispositivo.
  bool approveLink(quint32 requestId, const QString& code);
  void rejectLink(quint32 requestId);

 signals:
  void registered();
  // resumed: la sesion ya estaba abierta y solo se habia cortado la conexion.
  void loggedIn(bool resumed);
  void authFailed(const QString& reason);

  // Este dispositivo no esta vinculado: hay que escribir `code` en otro.
  void linkRequired(const QString& code, int devicesOnline);
  // Otro dispositivo pide entrar en la cuenta.
  void linkPending(quint32 requestId, const QString& deviceName);
  void linkResolved(quint32 requestId, bool linked);
  void devicesChanged();
  // Este dispositivo ya no pertenece a la cuenta.
  void deviceRemoved();

  void messageReady(const templar::client::Messenger::Message& message);
  void readElsewhere(const std::string& conversation);
  void historyImported();
  void contactKeyChanged(const std::string& username);
  void undecryptable(const std::string& sender, const QString& detail);
  void sendFailed(const std::string& to, templar::client::OutboundQueue::Failure failure,
                  const QString& detail);

 private:
  enum class Stage { Idle, Registering, LoggingIn, Linking, Resetting, Ready };

  // Claves de un dispositivo que todavia no esta guardado.
  struct NewDevice {
    CryptoEngine crypto;
    PersistedAccount account;
    templar::crypto::X25519KeyPair linkKeys;
    Bytes linkSecret;
  };
  struct PendingLink {
    quint32 id = 0;
    Bytes linkPk;
    DeviceLink::Request request;
    Bytes mac;
  };

  static constexpr size_t kOneTimePrekeyLowWatermark = 5;
  static constexpr size_t kOneTimePrekeyTarget = 20;
  static constexpr size_t kMaxHistoryToShare = 8 * 1024 * 1024;
  static constexpr size_t kHistoryChunk = 200 * 1024;

  void onLoginOk(const Bytes& payload);
  void onLinkRequired(const Bytes& payload);
  void onLinkApproved(const Bytes& payload);
  void onRegisterOk();
  void onDeliver(const Bytes& payload);
  void onDeviceList(const Bytes& payload);
  void onLinkPending(const Bytes& payload);
  void onLinkResolved(const Bytes& payload);

  void openStore();
  void sendLogin(const Bytes& token);
  void fail(const QString& reason);
  void newOwnAccount();
  void writeDevice(templar::proto::Writer& w) const;
  // Guarda newDevice_ en el almacen, conservando el historial que se pueda.
  void saveNewDevice(bool fromScratch);
  void ensureOneTimePrekeys();
  bool trustAccount(const std::string& user, const Bytes& accountPk);
  void dispatch(const std::string& sender, const std::string& groupId, quint32 mailboxId,
                qint64 sentAt, const Bytes& plaintext);
  void recover(const DeviceAddress& peer);
  void sync(const Bytes& payload, const Bytes& uid);
  void flushReads();
  void shareHistory(quint32 deviceId);
  std::string storedUid(const std::string& sender, const Bytes& uid) const;

  NetworkManager& net_;
  LocalStore& store_;
  CryptoEngine crypto_;
  OutboundQueue outbox_{net_, crypto_};
  Stage stage_ = Stage::Idle;
  bool sessionOpen_ = false;  // sobrevive a los cortes
  bool storeUnreadable_ = false;
  std::string username_;
  std::string password_;
  quint32 deviceId_ = 0;
  std::optional<PersistedAccount> account_;
  std::optional<NewDevice> newDevice_;
  QVector<Device> devices_;
  std::vector<PendingLink> pendingLinks_;
  std::set<quint32> approvedLinks_;
  std::set<DeviceAddress> recovered_;  // en esta conexion
  std::set<std::string> pendingReads_;
  QTimer readTimer_;
};

}  // namespace templar::client
