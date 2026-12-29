#pragma once

#include <sqlite3.h>

#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include "templar/Wire.hpp"

namespace templar::server {

using templar::proto::Bytes;

// Wrapper sobre SQLite. El servidor solo guarda material PÚBLICO (claves
// públicas, prekeys firmadas, blobs cifrados de mensajes) y el hash de
// contraseña -- nunca claves privadas ni texto plano. Todos los accesos se
// serializan con un mutex propio: para el volumen de un chat de grupo
// pequeño es más que suficiente y evita la complejidad de un hilo dedicado
// a DB (que sí valdría la pena si esto creciera mucho).
class Database {
 public:
  explicit Database(const std::string& path);
  ~Database();

  Database(const Database&) = delete;
  Database& operator=(const Database&) = delete;

  struct UserRecord {
    int64_t id;
    std::string username;
    std::string passwordHash;
    Bytes accountPk;
  };

  struct NewDevice {
    Bytes card;
    Bytes signedPrekeyPub;
    Bytes signedPrekeySig;
    Bytes tokenHash;
    std::string name;
  };

  struct DeviceRecord {
    uint32_t id;
    Bytes card;
    Bytes signedPrekeyPub;
    Bytes signedPrekeySig;
    std::string name;
    int64_t createdAt;
    int64_t lastSeen;
  };

  // La parte de un mensaje cifrada para un dispositivo concreto.
  struct Envelope {
    uint32_t deviceId;
    bool isFirst;
    Bytes card;  // este y los dos siguientes, vacios si !isFirst
    Bytes ephemeralPk;
    Bytes oneTimePrekey;
    Bytes ciphertext;
  };

  struct OutgoingMessage {
    Bytes messageId;
    std::string sender;
    uint32_t senderDevice;
    std::string recipient;
    std::string groupId;      // vacio si es 1-a-1
    uint32_t onlyDevice = 0;  // 0 = todos los dispositivos del destinatario
    bool quiet = false;
    std::vector<Envelope> envelopes;
  };

  struct StoreResult {
    enum class Status { Stored, Duplicate, Stale, MailboxFull } status;
    int64_t sentAt = 0;
    // Stored: id de buzon de cada envelopes[i]; 0 si el buzon de ese
    // dispositivo estaba lleno y se ha quedado sin el.
    std::vector<int64_t> mailboxIds;
    std::vector<uint32_t> devices;  // Stale: los que tiene ahora
  };

  struct MailboxRow {
    int64_t id;
    std::string sender;
    uint32_t senderDevice;
    std::string groupId;
    Envelope envelope;
    int64_t sentAt;
  };

  // Lo justo de un mensaje pendiente para avisar de el (ver MsgType::Watch).
  struct PendingSummary {
    int64_t id;
    std::string senderUsername;
    std::string groupId;  // vacío si es un mensaje 1-a-1
    std::string groupName;
  };

  struct GroupRecord {
    std::string id;
    std::string name;
    std::string adminUsername;
  };

  struct GroupWithMembers {
    GroupRecord group;
    std::vector<std::string> members;
  };

  struct GroupInviteRow {
    int64_t id;
    std::string groupId;
    std::string groupName;
    std::string inviterUsername;
  };

  // Solo metadatos -- los bytes cifrados en si viven en disco, no aqui (ver
  // BlobStore). No se guarda el nombre real del archivo: viaja dentro del
  // mensaje FileBlobPointer, cifrado extremo a extremo, el servidor no
  // necesita saberlo para nada de lo que hace con el blob.
  struct BlobRecord {
    std::string id;
    std::string ownerUsername;
    uint64_t size;
    int64_t createdAt;
    bool complete;
  };

  // --- Cuentas y dispositivos ---

  // Crea la cuenta con su primer dispositivo. nullopt si el nombre ya existe.
  std::optional<uint32_t> createUser(const std::string& username, const std::string& passwordHash,
                                     const Bytes& accountPk, const NewDevice& device);
  std::optional<UserRecord> findUser(const std::string& username);
  // Cambia la clave de cuenta y deja un unico dispositivo, el nuevo. Lo que
  // hubiera pendiente estaba cifrado para los otros: se borra con ellos.
  uint32_t resetAccount(const std::string& username, const Bytes& accountPk,
                        const NewDevice& device);
  // nullopt si ya tiene kMaxDevicesPerUser.
  std::optional<uint32_t> addDevice(const std::string& username, const NewDevice& device);
  bool removeDevice(const std::string& username, uint32_t deviceId);
  std::vector<DeviceRecord> listDevices(const std::string& username);
  std::optional<uint32_t> findDevice(const std::string& username, const Bytes& tokenHash);
  void touchDevice(uint32_t deviceId);

  // --- Buzon, uno por dispositivo ---

  // Todo o nada: comprueba que los sobres cubren justo los dispositivos del
  // destinatario y los guarda en la misma transaccion.
  StoreResult storeMessage(const OutgoingMessage& message);
  std::vector<MailboxRow> fetchPending(uint32_t deviceId);
  // Solo borra la fila si es de ese dispositivo.
  void ackMessage(int64_t mailboxId, uint32_t deviceId);
  // Sin los silenciosos.
  std::vector<PendingSummary> fetchPendingSummaries(uint32_t deviceId, int64_t sinceId);

  // --- Tokens de aviso (ver MsgType::SetWatch) ---
  // Uno por dispositivo: el nuevo sustituye al anterior.
  void setWatchToken(uint32_t deviceId, const Bytes& tokenHash);
  void removeWatchToken(uint32_t deviceId);
  std::optional<uint32_t> findWatchDevice(const std::string& username, const Bytes& tokenHash);

  // --- Grupos ---

  // Genera un id opaco aleatorio (no adivinable), crea el grupo con
  // `adminUsername` como admin y unico miembro inicial. Devuelve el id.
  std::string createGroup(const std::string& name, const std::string& adminUsername);

  std::optional<GroupRecord> findGroup(const std::string& groupId);

  bool isGroupMember(const std::string& groupId, const std::string& username);

  void addGroupMember(const std::string& groupId, const std::string& username);

  // No falla si `username` no era miembro (idempotente).
  void removeGroupMember(const std::string& groupId, const std::string& username);

  std::vector<std::string> listGroupMembers(const std::string& groupId);

  // Cambia el admin de un grupo existente (p.ej. al salir el admin y
  // promover al miembro mas antiguo que queda).
  void setGroupAdmin(const std::string& groupId, const std::string& newAdmin);

  // Borra el grupo entero (fila propia, miembros e invitaciones pendientes
  // asociadas) -- se usa cuando el ultimo miembro sale.
  void deleteGroup(const std::string& groupId);

  // Todos los grupos de los que `username` es miembro, cada uno con su
  // lista de miembros ya cargada -- para el snapshot MyGroups al loguear.
  std::vector<GroupWithMembers> listGroupsForUser(const std::string& username);

  int64_t enqueueGroupInvite(const std::string& groupId, const std::string& inviteeUsername,
                             const std::string& inviterUsername);

  std::vector<GroupInviteRow> fetchPendingInvites(const std::string& username);

  // Borra la invitacion solo si `inviteId` pertenece de verdad a `username`
  // (mismo criterio de propiedad que ackMessage). Devuelve el groupId si la
  // borro, nullopt si no existia o no era suya.
  std::optional<std::string> resolveInvite(int64_t inviteId, const std::string& username);

  // --- One-time prekeys (X3DH) ---
  // Solo se guarda la parte publica -- la privada nunca sale del cliente
  // que la genero. Cada clave se entrega como mucho una vez:
  // takeOneTimePrekey la marca como usada en vez de borrarla, porque el
  // cliente republica todo su pool en cada login y una clave borrada
  // volveria a entrar y se entregaria dos veces (el segundo en usarla
  // perdia su primer mensaje: el destinatario ya habia gastado la privada).
  void addOneTimePrekeys(uint32_t deviceId, const std::vector<Bytes>& publicKeys);
  std::optional<Bytes> takeOneTimePrekey(uint32_t deviceId);

  // --- Blobs de archivo (ver BlobStore.hpp) ---

  // Genera un id opaco nuevo, inserta la fila (complete=0) y lo devuelve.
  std::string createBlobRecord(const std::string& ownerUsername, uint64_t declaredSize);
  void markBlobComplete(const std::string& blobId);
  std::optional<BlobRecord> findBlob(const std::string& blobId);
  // Ids de blobs creados antes de `epochSeconds` -- para el barrido
  // periodico de limpieza (ver el temporizador en main.cpp).
  std::vector<std::string> listBlobsCreatedBefore(int64_t epochSeconds);
  void deleteBlobRecord(const std::string& blobId);
  // Ids de TODOS los blobs de un dueno, completos o no -- usado por
  // BlobStore::beginUpload para calcular su ocupacion real en disco antes
  // de aplicar la cuota por usuario.
  std::vector<std::string> listBlobIdsForOwner(const std::string& ownerUsername);

 private:
  void execOrThrow(const char* sql);
  void createSchema();
  // Aparta (no borra) una base de datos de antes de que hubiera dispositivos.
  void setAsideOldDatabase(const std::string& path);
  // Las dos con mutex_ ya tomado.
  int64_t userId(const std::string& username);
  uint32_t insertDevice(int64_t userId, const NewDevice& device);

  // Topes de filas pendientes por dispositivo -- generosos para
  // acumulacion offline real (alguien desconectado dias), acotados para
  // que una cuenta (legitima o comprometida) no pueda llenar sin limite el
  // buzon/las invitaciones de otra persona. Ver storeMessage/
  // enqueueGroupInvite.
  static constexpr int64_t kMaxPendingMailboxPerDevice = 1000;
  // Y en bytes: 1000 mensajes del tamano maximo serian 250 MB que
  // habria que cargar en memoria en cada login de ese destinatario.
  static constexpr int64_t kMaxPendingMailboxBytes = 16 * 1024 * 1024;
  static constexpr int64_t kMaxPendingInvitesPerRecipient = 50;
  // Tope total (no por llamada -- eso ya lo limita handlePublishOtpk en
  // Router) de one-time prekeys guardadas por dispositivo, para que nadie
  // pueda llenar el almacenamiento del servidor llamando PublishOtpk en
  // bucle sin fin. Ver addOneTimePrekeys.
  static constexpr int64_t kMaxOneTimePrekeysPerDevice = 500;
  // Claves ya entregadas que se recuerdan por dispositivo (las mas recientes).
  // Muy por encima del pool que un cliente conserva y puede republicar (20).
  static constexpr int64_t kMaxUsedOneTimePrekeysPerDevice = 2000;

  // Identificadores recordados por dispositivo emisor, para no entregar dos
  // veces lo que se reenvia tras un corte.
  static constexpr int64_t kMaxSentIdsPerDevice = 500;

  sqlite3* db_ = nullptr;
  std::mutex mutex_;
};

}  // namespace templar::server
