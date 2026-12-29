#pragma once

#include <sqlite3.h>

#include <array>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "templar/Wire.hpp"
#include "templar/crypto/Identity.hpp"

namespace templar::client {

using templar::proto::Bytes;

enum class UnlockResult {
  LoadedExisting,  // ya existia un almacen para ese usuario y la contrasena lo desbloqueo
  CreatedNew,      // no existia almacen para ese usuario -- se creo uno vacio
  WrongPassword,   // existia un almacen pero la contrasena no lo descifra
};

struct PersistedIdentity {
  templar::crypto::Ed25519KeyPair ed;
  templar::crypto::X25519KeyPair x;
  templar::crypto::X25519KeyPair signedPrekey;
  Bytes signedPrekeySig;
};

// Una linea de historial guardada tal cual (sin colores ni HTML) para que
// se pueda re-renderizar con el tema visual que este activo en el momento
// de mostrarla, incluso si el usuario cambio los colores despues de que se
// guardara. `kind` es un entero opaco para LocalStore -- quien lo llama
// (MainWindow) define su propio enum y castea.
struct HistoryLine {
  int kind;
  std::string who;
  std::string text;
  // Epoch en segundos (UTC). 0 = desconocido -- mensajes guardados antes de
  // que el historial tuviera hora (migracion no destructiva, ver
  // migrateSchema); MainWindow los renderiza sin el prefijo [HH:MM].
  int64_t createdAt;
  // true si `text` es HTML crudo (p.ej. el enlace "Descargar" de un
  // FileBlobPointer) en vez de texto plano a escapar -- ver
  // ChatLine::rawHtml en MainWindow.hpp/ClientController.hpp. Persistido a
  // proposito desde que los enlaces de descarga sobreviven a un reinicio
  // (ver PendingBlobDownloadRecord).
  bool rawHtml = false;
  // Vacios si este mensaje no responde a otro. Si no, es una COPIA
  // (recortada) del mensaje original -- ver MessagePayload::TextReply.
  std::string replyToSender;
  std::string replyToText;
  // Identifica el mensaje, igual en todos los dispositivos de la cuenta: asi el
  // que llega por dos caminos (en vivo y con el historial copiado) sale una vez.
  std::string uid;
};

// La cuenta vista desde este dispositivo.
struct PersistedAccount {
  templar::crypto::Ed25519KeyPair key;  // la misma en todos los de la cuenta
  Bytes card;                           // crypto::DeviceCard de este dispositivo
  Bytes token;                          // con el que el servidor lo reconoce
};

// Un archivo enviado o recibido en una conversacion. Es lo que
// lista la ficha del chat (Multimedia y Documentos) y lo que hay detras de cada
// enlace "Descargar".
struct AttachmentRecord {
  int64_t id = 0;
  std::string conversationKey;
  bool own = false;
  std::string who;
  std::string filename;
  uint64_t fileSize = 0;
  int64_t createdAt = 0;
  // Vacios si nunca salio de este dispositivo (chat con uno mismo).
  std::string blobId;
  Bytes fileKey;
  Bytes fileHeader;
  // Ruta o content:// de la copia local; vacio si no esta en el dispositivo.
  std::string localRef;
};

// Almacen local cifrado: identidad, sesiones de Double Ratchet establecidas
// e historial de conversaciones -- todo lo que antes solo vivia en RAM y se
// perdia al cerrar el cliente.
//
// Se guarda como un unico blob en disco: una base de datos SQLite completa,
// mantenida en memoria durante la sesion (sqlite3_serialize/deserialize) y
// cifrada por encima con XChaCha20-Poly1305, con la clave derivada via
// Argon2id de la contrasena de la cuenta (se reusa esa contrasena a
// proposito -- ver discusion de diseno -- en vez de pedir una passphrase
// local aparte). Se vuelve a cifrar y escribir a disco tras cada mutacion.
//
// Cada dispositivo tiene el suyo, con su propia identidad. Lo unico comun a
// todos los de una cuenta es la clave de PersistedAccount.
class LocalStore {
 public:
  // La carpeta de datos se fija aqui: la de la aplicacion en este momento.
  LocalStore();
  ~LocalStore();

  LocalStore(const LocalStore&) = delete;
  LocalStore& operator=(const LocalStore&) = delete;

  // Agrupa varios cambios en un solo volcado a disco. commit() lanza si no se
  // pudo guardar; sin commit() se intenta igualmente al salir, sin lanzar.
  class Batch {
   public:
    explicit Batch(LocalStore& store) : store_(store) { ++store_.batchDepth_; }
    ~Batch();
    Batch(const Batch&) = delete;
    Batch& operator=(const Batch&) = delete;
    void commit();

   private:
    LocalStore& store_;
    bool open_ = true;
  };

  bool exists(const std::string& username) const;

  UnlockResult unlock(const std::string& username, const std::string& password);

  // Como resetAndUnlock, pero lo que hubiera se aparta en vez de borrarse: es
  // un almacen que esta contrasena no abre.
  void setAsideAndUnlock(const std::string& username, const std::string& password);

  // Borra cualquier almacen local previo para este usuario y crea uno
  // nuevo vacio. Se usa tras un REGISTRO exitoso: una cuenta recien
  // registrada nunca debe heredar la identidad/sesiones de un almacen
  // local anterior con el mismo nombre de usuario (p.ej. de pruebas contra
  // otro servidor, o una cuenta vieja borrada y re-registrada) -- eso es
  // justo lo que causaba que la identidad del cliente dejara de coincidir
  // con la que el servidor tiene guardada.
  UnlockResult resetAndUnlock(const std::string& username, const std::string& password);

  // Cierra la base de datos y borra la clave de memoria. Deja el objeto
  // listo para un unlock() posterior (p.ej. tras Desconectar).
  void lock();

  bool isUnlocked() const { return db_ != nullptr; }

  // --- Identidad ---
  // Claves nuevas para este dispositivo (cuenta recien creada o recien
  // vinculado): las sesiones de las anteriores ya no sirven y se borran. El
  // historial se queda.
  void saveDeviceKeys(const PersistedIdentity& identity, const PersistedAccount& account);
  std::optional<PersistedIdentity> loadIdentity();
  std::optional<PersistedAccount> loadAccount();

  // --- Clave de cuenta de cada contacto ---
  // La primera que se ve se da por buena; si un dia cambia, se avisa.
  std::optional<Bytes> contactKey(const std::string& username);
  void setContactKey(const std::string& username, const Bytes& accountPk);
  std::vector<std::pair<std::string, Bytes>> contactKeys();

  // --- Sesiones (blob opaco: ver CryptoEngine::exportPeer) ---
  struct PeerState {
    std::string username;
    uint32_t device;
    Bytes state;
  };
  void savePeer(const std::string& username, uint32_t device, const Bytes& state);
  std::vector<PeerState> loadPeers();

  // --- Mensajes ya procesados ---
  // El servidor repite los que no le consta que se hayan recibido, y con el
  // ratchet no se pueden descifrar dos veces.
  bool wasProcessed(uint32_t mailboxId);
  void markProcessed(uint32_t mailboxId);

  // --- Historial de conversaciones ---
  // conversationKey: username del peer, o "" para el log de sistema.
  // createdAt: epoch (segundos) a guardar; 0 (por defecto) significa "usar
  // la hora actual" -- el llamador lo fija explicito solo para un mensaje
  // RECIBIDO, con la hora real de envio que manda el servidor (ver
  // MsgType::DeliverMsg), en vez de la hora en que este dispositivo lo
  // proceso (que puede ser mucho despues si el destinatario estaba
  // desconectado cuando se envio).
  void appendHistoryLine(const std::string& conversationKey, int kind, const std::string& who,
                         const std::string& text, bool rawHtml = false, int64_t createdAt = 0,
                         const std::string& replyToSender = "", const std::string& replyToText = "",
                         const std::string& uid = "");
  bool hasMessage(const std::string& uid);
  std::vector<HistoryLine> loadHistory(const std::string& conversationKey);
  std::vector<std::string> listConversationKeys();

  // Para un dispositivo recien vinculado: lo mas reciente que quepa en maxBytes,
  // en trozos de como mucho chunkBytes. Sin el registro de "Sistema" ni enlaces
  // a archivos que solo estan en este dispositivo.
  std::vector<Bytes> exportHistory(size_t maxBytes, size_t chunkBytes);
  void importHistory(const Bytes& chunk);

  // --- Adjuntos de cada conversacion ---
  // Devuelve el id de la fila, o 0 si ese blob ya estaba registrado (gana el
  // primero: nadie puede cambiar despues la clave o el nombre de un archivo).
  int64_t addAttachment(const AttachmentRecord& rec);
  std::vector<AttachmentRecord> loadAttachments(const std::string& conversationKey);
  std::optional<AttachmentRecord> attachment(int64_t id);
  std::optional<AttachmentRecord> attachmentByBlob(const std::string& blobId);
  void setAttachmentLocalRef(int64_t id, const std::string& localRef);
  // Un archivo propio que se guardo solo aqui y despues se ha subido.
  void setAttachmentBlob(int64_t id, const std::string& blobId, const Bytes& fileKey,
                         const Bytes& fileHeader);
  // Miniaturas, cada una en su archivo y cifrada con la misma clave: dentro de
  // la base de datos habria que volver a cifrarlas todas con cada mensaje.
  void saveThumbnail(int64_t id, const Bytes& image);
  Bytes loadThumbnail(int64_t id) const;  // vacio si no hay

  // --- Contadores de "no leido" por conversacion ---
  // Persistentes a proposito: si llega un mensaje mientras esa conversacion
  // no esta abierta y cierras la app sin haberla mirado, el contador sigue
  // ahi la proxima vez que inicies sesion (a diferencia de simplemente
  // guardarlo en memoria, que se perderia).
  void setUnreadCount(const std::string& conversationKey, int count);
  std::unordered_map<std::string, int> loadUnreadCounts();

  // --- Grupos conocidos ---
  // Solo el id: el nombre/admin/miembros los da el servidor de nuevo en
  // cada login (ver MsgType::MyGroups), pero el CLIENTE necesita poder
  // reconocer que una conversation_key con historial local es (o fue) un
  // grupo incluso DESPUES de perder la membresia (expulsado, salido, o el
  // grupo se borro) -- si no, al recargar el historial local antes de que
  // llegue el snapshot del servidor, esa clave se confundiria con un peer
  // normal (aparece con el id en crudo como nombre y un punto de
  // presencia falso). Ver MainWindow::loadHistoryFromStore.
  void rememberGroupKey(const std::string& groupId);
  std::vector<std::string> loadKnownGroupKeys();

  // --- One-time prekeys (X3DH) ---
  // Pareja publica/privada generada localmente; la publica se sube al
  // servidor (ver MsgType::PublishOtpk) para que la reparta UNA sola vez a
  // quien inicie una conversacion nueva. La privada se queda aqui hasta que
  // ESTE cliente vea esa misma clave publica en un primer mensaje entrante
  // -- entonces se usa para la 4a DH de X3DH y se borra (un solo uso: si
  // se reusara, se perderia la propiedad de seguridad que aporta).
  // Pares (publica, secreta).
  void saveOneTimePrekeys(const std::vector<std::pair<Bytes, Bytes>>& keyPairs);
  size_t countOneTimePrekeys();
  std::vector<Bytes> listOneTimePrekeyPublics();
  // Buscar y borrar van por separado: la privada solo se gasta si el mensaje que
  // dice usarla es autentico.
  std::optional<Bytes> oneTimePrekeySecret(const Bytes& publicKey);
  void deleteOneTimePrekey(const Bytes& publicKey);

 private:
  std::string thumbnailDir() const { return filePath_ + ".mini"; }
  void ensureSchema();
  void migrateSchema();
  void exec(const char* sql);
  void deriveKey(const std::string& password);
  void persistToDisk();  // aplazado si hay un Batch abierto
  void writeToDisk();
  UnlockResult unlockCurrentFile(const std::string& password);
  // legacy: nombre que usaban las versiones anteriores (ver el .cpp).
  std::string filePathFor(const std::string& username, bool legacy = false) const;

  sqlite3* db_ = nullptr;
  int batchDepth_ = 0;
  bool dirty_ = false;
  std::array<unsigned char, 32> key_{};
  std::array<unsigned char, crypto_pwhash_SALTBYTES> salt_{};
  std::string dir_;
  std::string filePath_;
};

}  // namespace templar::client
