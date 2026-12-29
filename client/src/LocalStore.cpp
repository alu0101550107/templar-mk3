#include "LocalStore.hpp"

#include <QByteArray>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QSaveFile>
#include <QStandardPaths>
#include <QString>

#include <algorithm>
#include <cstring>
#include <ctime>
#include <stdexcept>

namespace templar::client {

namespace {

// RAII para sqlite3_stmt*, igual patron que server/src/Database.cpp.
class Stmt {
 public:
  Stmt(sqlite3* db, const char* sql) {
    if (sqlite3_prepare_v2(db, sql, -1, &stmt_, nullptr) != SQLITE_OK) {
      throw std::runtime_error(std::string("LocalStore: prepare fallo: ") + sqlite3_errmsg(db));
    }
  }
  ~Stmt() { sqlite3_finalize(stmt_); }
  Stmt(const Stmt&) = delete;
  Stmt& operator=(const Stmt&) = delete;
  operator sqlite3_stmt*() const { return stmt_; }

 private:
  sqlite3_stmt* stmt_ = nullptr;
};

void bindText(sqlite3_stmt* s, int idx, const std::string& v) {
  sqlite3_bind_text(s, idx, v.data(), static_cast<int>(v.size()), SQLITE_TRANSIENT);
}

void bindBlob(sqlite3_stmt* s, int idx, const void* data, size_t len) {
  if (len == 0) {
    sqlite3_bind_zeroblob(s, idx, 0);
  } else {
    sqlite3_bind_blob(s, idx, data, static_cast<int>(len), SQLITE_TRANSIENT);
  }
}

Bytes columnBlob(sqlite3_stmt* s, int idx) {
  const void* data = sqlite3_column_blob(s, idx);
  int len = sqlite3_column_bytes(s, idx);
  if (data == nullptr || len == 0) return {};
  const auto* p = static_cast<const uint8_t*>(data);
  return Bytes(p, p + len);
}

void columnRaw(sqlite3_stmt* s, int idx, unsigned char* out, size_t expectedLen) {
  Bytes b = columnBlob(s, idx);
  if (b.size() != expectedLen) {
    throw std::runtime_error("LocalStore: columna con tamano inesperado (almacen corrupto)");
  }
  std::copy(b.begin(), b.end(), out);
}

std::string columnText(sqlite3_stmt* s, int idx) {
  const unsigned char* txt = sqlite3_column_text(s, idx);
  int len = sqlite3_column_bytes(s, idx);
  if (txt == nullptr) return {};
  return std::string(reinterpret_cast<const char*>(txt), len);
}

void stepDone(sqlite3* db, sqlite3_stmt* s, const char* what) {
  if (sqlite3_step(s) != SQLITE_DONE) {
    throw std::runtime_error(std::string("LocalStore: ") + what + " fallo: " + sqlite3_errmsg(db));
  }
}

constexpr char kMagic[4] = {'T', 'D', 'R', '1'};

}  // namespace

LocalStore::LocalStore()
    : dir_(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation).toStdString()) {}

LocalStore::~LocalStore() { lock(); }

void LocalStore::lock() {
  if (db_) {
    sqlite3_close(db_);
    db_ = nullptr;
  }
  dirty_ = false;
  sodium_memzero(key_.data(), key_.size());
}

std::string LocalStore::filePathFor(const std::string& username, bool legacy) const {
  const QString dir = QString::fromStdString(dir_);
  QDir().mkpath(dir);

  QString safe;
  for (char c : username) {
    bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '_' || c == '-' || c == '.';
    safe += ok ? QChar(c) : QChar('_');
  }
  if (safe.isEmpty()) safe = "usuario";
  // "a b" y "a_b" acababan en el mismo archivo. Si hubo que sustituir algo, se
  // anade un resumen del nombre real; los nombres normales no cambian.
  if (!legacy && safe.toStdString() != username) {
    const QByteArray hash =
        QCryptographicHash::hash(QByteArray::fromStdString(username), QCryptographicHash::Sha256);
    safe += "-" + QString::fromLatin1(hash.toHex().left(16));
  }

  return (dir + "/" + safe + ".tdb").toStdString();
}

void LocalStore::deriveKey(const std::string& password) {
  if (crypto_pwhash(key_.data(), key_.size(), password.c_str(), password.size(), salt_.data(),
                    crypto_pwhash_OPSLIMIT_INTERACTIVE, crypto_pwhash_MEMLIMIT_INTERACTIVE,
                    crypto_pwhash_ALG_DEFAULT) != 0) {
    throw std::runtime_error("LocalStore: fallo al derivar la clave local (sin memoria?)");
  }
}

void LocalStore::ensureSchema() {
  const char* sql =
      "CREATE TABLE IF NOT EXISTS identity ("
      "  id INTEGER PRIMARY KEY CHECK (id = 1),"
      "  ed25519_pk BLOB NOT NULL,"
      "  ed25519_sk BLOB NOT NULL,"
      "  x25519_pk BLOB NOT NULL,"
      "  x25519_sk BLOB NOT NULL,"
      "  signed_prekey_pk BLOB NOT NULL,"
      "  signed_prekey_sk BLOB NOT NULL,"
      "  signed_prekey_sig BLOB NOT NULL"
      ");"
      "CREATE TABLE IF NOT EXISTS account ("
      "  id INTEGER PRIMARY KEY CHECK (id = 1),"
      "  account_pk BLOB NOT NULL,"
      "  account_sk BLOB NOT NULL,"
      "  card BLOB NOT NULL,"
      "  token BLOB NOT NULL"
      ");"
      "CREATE TABLE IF NOT EXISTS contacts ("
      "  username TEXT PRIMARY KEY,"
      "  account_pk BLOB NOT NULL"
      ");"
      "CREATE TABLE IF NOT EXISTS peers ("
      "  username TEXT NOT NULL,"
      "  device INTEGER NOT NULL,"
      "  state BLOB NOT NULL,"
      "  PRIMARY KEY (username, device)"
      ");"
      "CREATE TABLE IF NOT EXISTS processed_messages ("
      "  mailbox_id INTEGER PRIMARY KEY"
      ");"
      "CREATE TABLE IF NOT EXISTS history ("
      "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
      "  conversation_key TEXT NOT NULL,"
      "  kind INTEGER NOT NULL,"
      "  who TEXT NOT NULL,"
      "  text TEXT NOT NULL,"
      "  created_at INTEGER NOT NULL DEFAULT 0,"
      "  raw_html INTEGER NOT NULL DEFAULT 0,"
      "  reply_to_sender TEXT NOT NULL DEFAULT '',"
      "  reply_to_text TEXT NOT NULL DEFAULT '',"
      "  uid TEXT"
      ");"
      "CREATE UNIQUE INDEX IF NOT EXISTS idx_history_uid ON history(uid);"
      "CREATE INDEX IF NOT EXISTS idx_history_conv ON history(conversation_key, id);"
      "CREATE TABLE IF NOT EXISTS unread_counts ("
      "  conversation_key TEXT PRIMARY KEY,"
      "  count INTEGER NOT NULL DEFAULT 0"
      ");"
      "CREATE TABLE IF NOT EXISTS known_groups ("
      "  group_id TEXT PRIMARY KEY"
      ");"
      "CREATE TABLE IF NOT EXISTS one_time_prekeys ("
      "  public_key BLOB PRIMARY KEY,"
      "  secret_key BLOB NOT NULL"
      ");"
      "CREATE TABLE IF NOT EXISTS attachments ("
      "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
      "  conversation_key TEXT NOT NULL,"
      "  own INTEGER NOT NULL,"
      "  who TEXT NOT NULL,"
      "  filename TEXT NOT NULL,"
      "  file_size INTEGER NOT NULL,"
      "  created_at INTEGER NOT NULL,"
      "  blob_id TEXT UNIQUE,"  // NULL = nunca se subio
      "  file_key BLOB NOT NULL,"
      "  file_header BLOB NOT NULL,"
      "  local_ref TEXT NOT NULL DEFAULT ''"
      ");"
      "CREATE INDEX IF NOT EXISTS idx_attachments_conv ON attachments(conversation_key, id);";

  exec(sql);
}

void LocalStore::exec(const char* sql) {
  char* errMsg = nullptr;
  if (sqlite3_exec(db_, sql, nullptr, nullptr, &errMsg) != SQLITE_OK) {
    std::string err = errMsg ? errMsg : "desconocido";
    sqlite3_free(errMsg);
    throw std::runtime_error("LocalStore: " + err);
  }
}

void LocalStore::migrateSchema() {
  // Compatibilidad con almacenes creados antes de que el historial pasara a
  // guardarse estructurado (kind/who/text) en vez de HTML ya coloreado
  // (Fase 4). No hay forma limpia de recuperar esos datos -- el HTML ya
  // tenia los colores horneados y no se puede separar de vuelta en
  // (kind, who, texto) -- asi que si detectamos el esquema viejo, se
  // recrea vacia en vez de dejar el almacen inutilizable.
  bool historyExists = false;
  bool hasKindColumn = false;
  bool hasCreatedAtColumn = false;
  bool hasRawHtmlColumn = false;
  bool hasReplyColumns = false;
  bool hasUidColumn = false;
  {
    Stmt s(db_, "PRAGMA table_info(history);");
    while (sqlite3_step(s) == SQLITE_ROW) {
      historyExists = true;
      std::string colName = columnText(s, 1);  // columna 1 = nombre
      if (colName == "kind") hasKindColumn = true;
      if (colName == "created_at") hasCreatedAtColumn = true;
      if (colName == "raw_html") hasRawHtmlColumn = true;
      if (colName == "reply_to_sender") hasReplyColumns = true;
      if (colName == "uid") hasUidColumn = true;
    }
  }

  if (historyExists && !hasKindColumn) {
    // Esquema anterior a los datos estructurados (Fase 4): HTML ya
    // coloreado, sin forma limpia de separarlo en (kind, who, texto) -- se
    // recrea vacia en vez de dejar el almacen inutilizable.
    char* errMsg = nullptr;
    if (sqlite3_exec(db_, "DROP TABLE history;", nullptr, nullptr, &errMsg) != SQLITE_OK) {
      std::string err = errMsg ? errMsg : "desconocido";
      sqlite3_free(errMsg);
      throw std::runtime_error("LocalStore: fallo migrando el esquema de historial: " + err);
    }
  } else {
    if (historyExists && !hasCreatedAtColumn) {
      // Historial ya estructurado, solo le falta la hora: anadir la columna
      // preserva todos los mensajes existentes (quedan con created_at = 0,
      // que se renderiza sin el prefijo [HH:MM] en vez de inventarse una hora).
      char* errMsg = nullptr;
      if (sqlite3_exec(db_, "ALTER TABLE history ADD COLUMN created_at INTEGER NOT NULL DEFAULT 0;",
                       nullptr, nullptr, &errMsg) != SQLITE_OK) {
        std::string err = errMsg ? errMsg : "desconocido";
        sqlite3_free(errMsg);
        throw std::runtime_error("LocalStore: fallo anadiendo la columna created_at: " + err);
      }
    }
    if (historyExists && !hasRawHtmlColumn) {
      // Igual que created_at: anadir la columna preserva los mensajes
      // existentes (quedan con raw_html = 0, es decir texto plano -- los
      // pocos enlaces de descarga guardados antes de esta migracion ya se
      // persistian como texto plano de todos modos, ver el comentario de
      // PendingBlobDownloadRecord).
      char* errMsg = nullptr;
      if (sqlite3_exec(db_, "ALTER TABLE history ADD COLUMN raw_html INTEGER NOT NULL DEFAULT 0;",
                       nullptr, nullptr, &errMsg) != SQLITE_OK) {
        std::string err = errMsg ? errMsg : "desconocido";
        sqlite3_free(errMsg);
        throw std::runtime_error("LocalStore: fallo anadiendo la columna raw_html: " + err);
      }
    }
    if (historyExists && !hasReplyColumns) {
      // Mensajes existentes se quedan sin cita (cadena vacia = "no es una
      // respuesta") -- no habia forma de saberlo antes de esta migracion.
      char* errMsg = nullptr;
      if (sqlite3_exec(db_,
                       "ALTER TABLE history ADD COLUMN reply_to_sender TEXT NOT NULL DEFAULT '';"
                       "ALTER TABLE history ADD COLUMN reply_to_text TEXT NOT NULL DEFAULT '';",
                       nullptr, nullptr, &errMsg) != SQLITE_OK) {
        std::string err = errMsg ? errMsg : "desconocido";
        sqlite3_free(errMsg);
        throw std::runtime_error("LocalStore: fallo anadiendo columnas de respuesta: " + err);
      }
    }
  }

  if (historyExists && hasKindColumn && !hasUidColumn) {
    exec("ALTER TABLE history ADD COLUMN uid TEXT;"
         "UPDATE history SET uid = lower(hex(randomblob(16)));");
  }

  ensureSchema();

  // De antes de que hubiera varios dispositivos: una sesion por usuario.
  exec("DROP TABLE IF EXISTS sessions;");
  bool hadPendingDownloads = false;
  {
    Stmt s(db_, "PRAGMA table_info(pending_blob_downloads);");
    hadPendingDownloads = sqlite3_step(s) == SQLITE_ROW;
  }
  if (hadPendingDownloads) {
    exec("INSERT OR IGNORE INTO attachments (conversation_key, own, who, filename, file_size, "
         "created_at, blob_id, file_key, file_header) SELECT origin_key, 0, sender, filename, "
         "file_size, 0, blob_id, file_key, file_header FROM pending_blob_downloads;"
         "DROP TABLE pending_blob_downloads;");
  }
}

bool LocalStore::exists(const std::string& username) const {
  return QFile::exists(QString::fromStdString(filePathFor(username))) ||
         QFile::exists(QString::fromStdString(filePathFor(username, /*legacy=*/true)));
}

UnlockResult LocalStore::unlock(const std::string& username, const std::string& password) {
  lock();

  const std::string path = filePathFor(username);
  const std::string legacyPath = filePathFor(username, /*legacy=*/true);
  if (path != legacyPath && !QFile::exists(QString::fromStdString(path)) &&
      QFile::exists(QString::fromStdString(legacyPath))) {
    // Guardado con el nombre antiguo. Puede ser de otra cuenta con la que
    // chocaba: solo se adopta si nuestra contrasena lo abre.
    filePath_ = legacyPath;
    if (unlockCurrentFile(password) == UnlockResult::LoadedExisting) {
      filePath_ = path;
      persistToDisk();
      QFile::remove(QString::fromStdString(legacyPath));
      return UnlockResult::LoadedExisting;
    }
    lock();
  }

  filePath_ = path;
  return unlockCurrentFile(password);
}

UnlockResult LocalStore::unlockCurrentFile(const std::string& password) {
  QFile file(QString::fromStdString(filePath_));

  if (!file.exists()) {
    randombytes_buf(salt_.data(), salt_.size());
    deriveKey(password);

    if (sqlite3_open(":memory:", &db_) != SQLITE_OK) {
      throw std::runtime_error("LocalStore: no se pudo crear la base de datos en memoria");
    }
    migrateSchema();
    persistToDisk();
    return UnlockResult::CreatedNew;
  }

  if (!file.open(QIODevice::ReadOnly)) {
    throw std::runtime_error("LocalStore: no se pudo abrir el almacen local existente");
  }
  QByteArray raw = file.readAll();
  file.close();

  constexpr int kMagicLen = 4;
  constexpr int kSaltLen = crypto_pwhash_SALTBYTES;
  constexpr int kNonceLen = crypto_aead_xchacha20poly1305_IETF_NPUBBYTES;
  constexpr int kHeaderLen = kMagicLen + kSaltLen + kNonceLen;

  if (raw.size() < kHeaderLen || std::memcmp(raw.constData(), kMagic, kMagicLen) != 0) {
    throw std::runtime_error("LocalStore: archivo de almacen local invalido o corrupto");
  }

  std::copy(raw.begin() + kMagicLen, raw.begin() + kMagicLen + kSaltLen, salt_.begin());
  unsigned char nonce[kNonceLen];
  std::copy(raw.begin() + kMagicLen + kSaltLen, raw.begin() + kHeaderLen, nonce);

  deriveKey(password);

  Bytes ciphertext(raw.begin() + kHeaderLen, raw.end());
  if (ciphertext.size() < crypto_aead_xchacha20poly1305_IETF_ABYTES) {
    throw std::runtime_error("LocalStore: almacen local corrupto (demasiado corto)");
  }

  Bytes plaintext(ciphertext.size() - crypto_aead_xchacha20poly1305_IETF_ABYTES);
  unsigned long long plaintextLen = 0;
  if (crypto_aead_xchacha20poly1305_ietf_decrypt(plaintext.data(), &plaintextLen, nullptr,
                                                 ciphertext.data(), ciphertext.size(), nullptr, 0,
                                                 nonce, key_.data()) != 0) {
    sodium_memzero(key_.data(), key_.size());
    return UnlockResult::WrongPassword;
  }
  plaintext.resize(plaintextLen);

  if (sqlite3_open(":memory:", &db_) != SQLITE_OK) {
    sodium_memzero(plaintext.data(), plaintext.size());
    throw std::runtime_error("LocalStore: no se pudo crear la base de datos en memoria");
  }

  // sqlite3_deserialize necesita un buffer reservado con sqlite3_malloc si
  // le pedimos que se encargue de liberarlo (SQLITE_DESERIALIZE_FREEONCLOSE).
  void* sqliteBuf = sqlite3_malloc64(plaintext.size());
  if (!sqliteBuf) {
    sodium_memzero(plaintext.data(), plaintext.size());
    throw std::runtime_error("LocalStore: sin memoria al cargar el almacen local");
  }
  std::memcpy(sqliteBuf, plaintext.data(), plaintext.size());
  size_t plaintextSize = plaintext.size();
  sodium_memzero(plaintext.data(), plaintext.size());

  int rc = sqlite3_deserialize(db_, "main", static_cast<unsigned char*>(sqliteBuf), plaintextSize,
                               plaintextSize,
                               SQLITE_DESERIALIZE_FREEONCLOSE | SQLITE_DESERIALIZE_RESIZEABLE);
  if (rc != SQLITE_OK) {
    throw std::runtime_error("LocalStore: fallo al cargar la base de datos deserializada");
  }

  // Un almacen ya existente puede venir de una version anterior con un
  // esquema distinto -- migrar antes de que cualquier llamada posterior
  // (loadHistory, etc.) intente usar columnas que todavia no existen.
  migrateSchema();

  return UnlockResult::LoadedExisting;
}

UnlockResult LocalStore::resetAndUnlock(const std::string& username, const std::string& password) {
  lock();
  QFile::remove(QString::fromStdString(filePathFor(username)));
  QDir(QString::fromStdString(filePathFor(username) + ".mini")).removeRecursively();
  return unlock(username, password);
}

void LocalStore::setAsideAndUnlock(const std::string& username, const std::string& password) {
  lock();
  const QString path = QString::fromStdString(filePathFor(username));
  const QString aside = path + ".anterior-" + QString::number(std::time(nullptr));
  if (QFile::exists(path) && !QFile::rename(path, aside)) {
    throw std::runtime_error("LocalStore: no se pudo apartar el almacen anterior");
  }
  QDir().rename(path + ".mini", aside + ".mini");
  unlock(username, password);
}

LocalStore::Batch::~Batch() {
  if (!open_) return;
  try {
    commit();
  } catch (const std::exception&) {
    // Se volvera a intentar con el proximo cambio: sigue todo en memoria.
  }
}

void LocalStore::Batch::commit() {
  if (!open_) return;
  open_ = false;
  if (--store_.batchDepth_ == 0 && store_.dirty_) store_.writeToDisk();
}

void LocalStore::persistToDisk() {
  dirty_ = true;
  if (batchDepth_ == 0) writeToDisk();
}

void LocalStore::writeToDisk() {
  if (!db_) return;

  sqlite3_int64 size = 0;
  unsigned char* serialized = sqlite3_serialize(db_, "main", &size, 0);
  if (!serialized) {
    throw std::runtime_error("LocalStore: fallo al serializar la base de datos en memoria");
  }
  Bytes plaintext(serialized, serialized + size);
  sqlite3_free(serialized);

  unsigned char nonce[crypto_aead_xchacha20poly1305_IETF_NPUBBYTES];
  randombytes_buf(nonce, sizeof(nonce));

  Bytes ciphertext(plaintext.size() + crypto_aead_xchacha20poly1305_IETF_ABYTES);
  unsigned long long ciphertextLen = 0;
  crypto_aead_xchacha20poly1305_ietf_encrypt(ciphertext.data(), &ciphertextLen, plaintext.data(),
                                             plaintext.size(), nullptr, 0, nullptr, nonce,
                                             key_.data());
  ciphertext.resize(ciphertextLen);
  sodium_memzero(plaintext.data(), plaintext.size());

  // QSaveFile escribe en un temporal, lo vuelca a disco y sustituye el bueno
  // de una sola vez, y solo si TODO se escribio bien. Antes se borraba el
  // bueno primero y sin mirar los errores: con el disco lleno o un corte se
  // perdian la identidad y el historial.
  QString finalPath = QString::fromStdString(filePath_);
  QSaveFile out(finalPath);
  if (!out.open(QIODevice::WriteOnly)) {
    throw std::runtime_error("LocalStore: no se pudo escribir el almacen local");
  }
  out.write(kMagic, sizeof(kMagic));
  out.write(reinterpret_cast<const char*>(salt_.data()), salt_.size());
  out.write(reinterpret_cast<const char*>(nonce), sizeof(nonce));
  out.write(reinterpret_cast<const char*>(ciphertext.data()),
            static_cast<qint64>(ciphertext.size()));
  if (!out.commit()) {  // falla tambien si fallo cualquiera de los write()
    throw std::runtime_error("LocalStore: no se pudo guardar el almacen local (¿disco lleno?)");
  }
  dirty_ = false;
}

void LocalStore::saveDeviceKeys(const PersistedIdentity& identity,
                                const PersistedAccount& account) {
  Batch batch(*this);
  exec("DELETE FROM peers; DELETE FROM one_time_prekeys; DELETE FROM processed_messages;");
  {
    Stmt a(db_,
           "INSERT OR REPLACE INTO account (id, account_pk, account_sk, card, token) "
           "VALUES (1, ?, ?, ?, ?);");
    bindBlob(a, 1, account.key.pk, sizeof(account.key.pk));
    bindBlob(a, 2, account.key.sk, sizeof(account.key.sk));
    bindBlob(a, 3, account.card.data(), account.card.size());
    bindBlob(a, 4, account.token.data(), account.token.size());
    stepDone(db_, a, "saveDeviceKeys");
  }
  Stmt s(db_,
        "INSERT INTO identity (id, ed25519_pk, ed25519_sk, x25519_pk, x25519_sk, "
        "signed_prekey_pk, signed_prekey_sk, signed_prekey_sig) "
        "VALUES (1, ?, ?, ?, ?, ?, ?, ?) "
        "ON CONFLICT(id) DO UPDATE SET "
        "  ed25519_pk=excluded.ed25519_pk, ed25519_sk=excluded.ed25519_sk, "
        "  x25519_pk=excluded.x25519_pk, x25519_sk=excluded.x25519_sk, "
        "  signed_prekey_pk=excluded.signed_prekey_pk, "
        "  signed_prekey_sk=excluded.signed_prekey_sk, "
        "  signed_prekey_sig=excluded.signed_prekey_sig;");
  bindBlob(s, 1, identity.ed.pk, crypto_sign_PUBLICKEYBYTES);
  bindBlob(s, 2, identity.ed.sk, crypto_sign_SECRETKEYBYTES);
  bindBlob(s, 3, identity.x.pk, crypto_box_PUBLICKEYBYTES);
  bindBlob(s, 4, identity.x.sk, crypto_box_SECRETKEYBYTES);
  bindBlob(s, 5, identity.signedPrekey.pk, crypto_box_PUBLICKEYBYTES);
  bindBlob(s, 6, identity.signedPrekey.sk, crypto_box_SECRETKEYBYTES);
  bindBlob(s, 7, identity.signedPrekeySig.data(), identity.signedPrekeySig.size());

  stepDone(db_, s, "saveDeviceKeys");
  dirty_ = true;
  batch.commit();
}

std::optional<PersistedAccount> LocalStore::loadAccount() {
  Stmt s(db_, "SELECT account_pk, account_sk, card, token FROM account WHERE id = 1;");
  if (sqlite3_step(s) != SQLITE_ROW) return std::nullopt;
  PersistedAccount out;
  columnRaw(s, 0, out.key.pk, sizeof(out.key.pk));
  columnRaw(s, 1, out.key.sk, sizeof(out.key.sk));
  out.card = columnBlob(s, 2);
  out.token = columnBlob(s, 3);
  return out;
}

std::optional<Bytes> LocalStore::contactKey(const std::string& username) {
  Stmt s(db_, "SELECT account_pk FROM contacts WHERE username = ?;");
  bindText(s, 1, username);
  if (sqlite3_step(s) != SQLITE_ROW) return std::nullopt;
  return columnBlob(s, 0);
}

void LocalStore::setContactKey(const std::string& username, const Bytes& accountPk) {
  Stmt s(db_, "INSERT OR REPLACE INTO contacts (username, account_pk) VALUES (?, ?);");
  bindText(s, 1, username);
  bindBlob(s, 2, accountPk.data(), accountPk.size());
  stepDone(db_, s, "setContactKey");
  persistToDisk();
}

std::vector<std::pair<std::string, Bytes>> LocalStore::contactKeys() {
  Stmt s(db_, "SELECT username, account_pk FROM contacts;");
  std::vector<std::pair<std::string, Bytes>> out;
  while (sqlite3_step(s) == SQLITE_ROW) out.emplace_back(columnText(s, 0), columnBlob(s, 1));
  return out;
}

std::optional<PersistedIdentity> LocalStore::loadIdentity() {
  Stmt s(db_,
        "SELECT ed25519_pk, ed25519_sk, x25519_pk, x25519_sk, signed_prekey_pk, "
        "signed_prekey_sk, signed_prekey_sig FROM identity WHERE id = 1;");
  if (sqlite3_step(s) != SQLITE_ROW) return std::nullopt;

  PersistedIdentity id;
  columnRaw(s, 0, id.ed.pk, crypto_sign_PUBLICKEYBYTES);
  columnRaw(s, 1, id.ed.sk, crypto_sign_SECRETKEYBYTES);
  columnRaw(s, 2, id.x.pk, crypto_box_PUBLICKEYBYTES);
  columnRaw(s, 3, id.x.sk, crypto_box_SECRETKEYBYTES);
  columnRaw(s, 4, id.signedPrekey.pk, crypto_box_PUBLICKEYBYTES);
  columnRaw(s, 5, id.signedPrekey.sk, crypto_box_SECRETKEYBYTES);
  id.signedPrekeySig = columnBlob(s, 6);
  return id;
}

void LocalStore::savePeer(const std::string& username, uint32_t device, const Bytes& state) {
  Stmt s(db_, "INSERT OR REPLACE INTO peers (username, device, state) VALUES (?, ?, ?);");
  bindText(s, 1, username);
  sqlite3_bind_int64(s, 2, device);
  bindBlob(s, 3, state.data(), state.size());
  stepDone(db_, s, "savePeer");
  persistToDisk();
}

std::vector<LocalStore::PeerState> LocalStore::loadPeers() {
  Stmt s(db_, "SELECT username, device, state FROM peers;");
  std::vector<PeerState> out;
  while (sqlite3_step(s) == SQLITE_ROW) {
    out.push_back({columnText(s, 0), static_cast<uint32_t>(sqlite3_column_int64(s, 1)),
                   columnBlob(s, 2)});
  }
  return out;
}

bool LocalStore::wasProcessed(uint32_t mailboxId) {
  Stmt s(db_, "SELECT 1 FROM processed_messages WHERE mailbox_id = ?;");
  sqlite3_bind_int64(s, 1, mailboxId);
  return sqlite3_step(s) == SQLITE_ROW;
}

void LocalStore::markProcessed(uint32_t mailboxId) {
  Stmt s(db_, "INSERT OR IGNORE INTO processed_messages (mailbox_id) VALUES (?);");
  sqlite3_bind_int64(s, 1, mailboxId);
  stepDone(db_, s, "markProcessed");
  // Mas de los que el servidor llega a guardar pendientes para un dispositivo.
  exec("DELETE FROM processed_messages WHERE mailbox_id <= (SELECT mailbox_id FROM "
       "processed_messages ORDER BY mailbox_id DESC LIMIT 1 OFFSET 2000);");
  persistToDisk();
}

void LocalStore::appendHistoryLine(const std::string& conversationKey, int kind,
                                   const std::string& who, const std::string& text,
                                   bool rawHtml, int64_t createdAt,
                                   const std::string& replyToSender,
                                   const std::string& replyToText, const std::string& uid) {
  Stmt s(db_,
        "INSERT OR IGNORE INTO history (conversation_key, kind, who, text, created_at, raw_html, "
        "reply_to_sender, reply_to_text, uid) "
        "VALUES (?, ?, ?, ?, ?, ?, ?, ?, COALESCE(NULLIF(?, ''), lower(hex(randomblob(16)))));");
  bindText(s, 1, conversationKey);
  sqlite3_bind_int(s, 2, kind);
  bindText(s, 3, who);
  bindText(s, 4, text);
  sqlite3_bind_int64(s, 5, createdAt != 0 ? createdAt : static_cast<int64_t>(std::time(nullptr)));
  sqlite3_bind_int(s, 6, rawHtml ? 1 : 0);
  bindText(s, 7, replyToSender);
  bindText(s, 8, replyToText);
  bindText(s, 9, uid);

  if (sqlite3_step(s) != SQLITE_DONE) {
    throw std::runtime_error(std::string("LocalStore: appendHistoryLine fallo: ") +
                             sqlite3_errmsg(db_));
  }
  persistToDisk();
}

std::vector<HistoryLine> LocalStore::loadHistory(const std::string& conversationKey) {
  Stmt s(db_,
        "SELECT kind, who, text, created_at, raw_html, reply_to_sender, reply_to_text, "
        "COALESCE(uid, '') FROM history WHERE conversation_key = ? ORDER BY created_at, id;");
  bindText(s, 1, conversationKey);

  std::vector<HistoryLine> out;
  while (sqlite3_step(s) == SQLITE_ROW) {
    HistoryLine line;
    line.kind = sqlite3_column_int(s, 0);
    line.who = columnText(s, 1);
    line.text = columnText(s, 2);
    line.createdAt = sqlite3_column_int64(s, 3);
    line.rawHtml = sqlite3_column_int(s, 4) != 0;
    line.replyToSender = columnText(s, 5);
    line.replyToText = columnText(s, 6);
    line.uid = columnText(s, 7);
    out.push_back(std::move(line));
  }
  return out;
}

bool LocalStore::hasMessage(const std::string& uid) {
  Stmt s(db_, "SELECT 1 FROM history WHERE uid = ?;");
  bindText(s, 1, uid);
  return sqlite3_step(s) == SQLITE_ROW;
}

namespace {
constexpr const char* kAttachmentColumns =
    "SELECT id, conversation_key, own, who, filename, file_size, created_at, "
    "COALESCE(blob_id, ''), file_key, file_header, local_ref FROM attachments ";

AttachmentRecord readAttachment(sqlite3_stmt* s) {
  AttachmentRecord rec;
  rec.id = sqlite3_column_int64(s, 0);
  rec.conversationKey = columnText(s, 1);
  rec.own = sqlite3_column_int(s, 2) != 0;
  rec.who = columnText(s, 3);
  rec.filename = columnText(s, 4);
  rec.fileSize = static_cast<uint64_t>(sqlite3_column_int64(s, 5));
  rec.createdAt = sqlite3_column_int64(s, 6);
  rec.blobId = columnText(s, 7);
  rec.fileKey = columnBlob(s, 8);
  rec.fileHeader = columnBlob(s, 9);
  rec.localRef = columnText(s, 10);
  return rec;
}
}  // namespace

int64_t LocalStore::addAttachment(const AttachmentRecord& rec) {
  Stmt s(db_,
         "INSERT OR IGNORE INTO attachments (conversation_key, own, who, filename, file_size, "
         "created_at, blob_id, file_key, file_header, local_ref) "
         "VALUES (?, ?, ?, ?, ?, ?, NULLIF(?, ''), ?, ?, ?);");
  bindText(s, 1, rec.conversationKey);
  sqlite3_bind_int(s, 2, rec.own ? 1 : 0);
  bindText(s, 3, rec.who);
  bindText(s, 4, rec.filename);
  sqlite3_bind_int64(s, 5, static_cast<int64_t>(rec.fileSize));
  sqlite3_bind_int64(s, 6,
                     rec.createdAt != 0 ? rec.createdAt : static_cast<int64_t>(std::time(nullptr)));
  bindText(s, 7, rec.blobId);
  bindBlob(s, 8, rec.fileKey.data(), rec.fileKey.size());
  bindBlob(s, 9, rec.fileHeader.data(), rec.fileHeader.size());
  bindText(s, 10, rec.localRef);
  if (sqlite3_step(s) != SQLITE_DONE) {
    throw std::runtime_error(std::string("LocalStore: addAttachment fallo: ") +
                             sqlite3_errmsg(db_));
  }
  if (sqlite3_changes(db_) == 0) return 0;
  const int64_t id = sqlite3_last_insert_rowid(db_);
  persistToDisk();
  return id;
}

std::vector<AttachmentRecord> LocalStore::loadAttachments(const std::string& conversationKey) {
  const std::string sql =
      std::string(kAttachmentColumns) + "WHERE conversation_key = ? ORDER BY id DESC;";
  Stmt s(db_, sql.c_str());
  bindText(s, 1, conversationKey);
  std::vector<AttachmentRecord> out;
  while (sqlite3_step(s) == SQLITE_ROW) out.push_back(readAttachment(s));
  return out;
}

std::optional<AttachmentRecord> LocalStore::attachment(int64_t id) {
  const std::string sql = std::string(kAttachmentColumns) + "WHERE id = ?;";
  Stmt s(db_, sql.c_str());
  sqlite3_bind_int64(s, 1, id);
  if (sqlite3_step(s) != SQLITE_ROW) return std::nullopt;
  return readAttachment(s);
}

std::optional<AttachmentRecord> LocalStore::attachmentByBlob(const std::string& blobId) {
  const std::string sql = std::string(kAttachmentColumns) + "WHERE blob_id = ?;";
  Stmt s(db_, sql.c_str());
  bindText(s, 1, blobId);
  if (sqlite3_step(s) != SQLITE_ROW) return std::nullopt;
  return readAttachment(s);
}

void LocalStore::setAttachmentLocalRef(int64_t id, const std::string& localRef) {
  Stmt s(db_, "UPDATE attachments SET local_ref = ? WHERE id = ?;");
  bindText(s, 1, localRef);
  sqlite3_bind_int64(s, 2, id);
  if (sqlite3_step(s) != SQLITE_DONE) {
    throw std::runtime_error(std::string("LocalStore: setAttachmentLocalRef fallo: ") +
                             sqlite3_errmsg(db_));
  }
  persistToDisk();
}

void LocalStore::setAttachmentBlob(int64_t id, const std::string& blobId, const Bytes& fileKey,
                                   const Bytes& fileHeader) {
  Stmt s(db_, "UPDATE attachments SET blob_id = ?, file_key = ?, file_header = ? WHERE id = ?;");
  bindText(s, 1, blobId);
  bindBlob(s, 2, fileKey.data(), fileKey.size());
  bindBlob(s, 3, fileHeader.data(), fileHeader.size());
  sqlite3_bind_int64(s, 4, id);
  stepDone(db_, s, "setAttachmentBlob");
  persistToDisk();
}

std::vector<Bytes> LocalStore::exportHistory(size_t maxBytes, size_t chunkBytes) {
  // Cada trozo: u32 n, y n registros {u8 tipo, blob datos}.
  std::vector<std::pair<uint8_t, Bytes>> records;
  size_t total = 0;
  {
    Stmt s(db_,
           "SELECT conversation_key, conversation_key IN (SELECT group_id FROM known_groups), "
           "kind, who, text, created_at, raw_html, reply_to_sender, reply_to_text, uid "
           "FROM history WHERE conversation_key <> '' AND kind <> 0 AND uid IS NOT NULL "
           "AND NOT (raw_html = 1 AND text LIKE '%templar-selffile:%') "
           "ORDER BY created_at DESC, id DESC;");
    while (sqlite3_step(s) == SQLITE_ROW) {
      templar::proto::Writer w;
      w.str(columnText(s, 0));
      w.u8(static_cast<uint8_t>(sqlite3_column_int(s, 1)));
      w.u8(static_cast<uint8_t>(sqlite3_column_int(s, 2)));
      w.str(columnText(s, 3));
      w.str(columnText(s, 4));
      w.u64(static_cast<uint64_t>(sqlite3_column_int64(s, 5)));
      w.u8(static_cast<uint8_t>(sqlite3_column_int(s, 6)));
      w.str(columnText(s, 7));
      w.str(columnText(s, 8));
      w.str(columnText(s, 9));
      if (w.bytes().size() + 16 > chunkBytes) continue;
      if (total + w.bytes().size() > maxBytes) break;
      total += w.bytes().size();
      records.emplace_back(0, w.take());
    }
  }
  {
    const std::string sql =
        std::string(kAttachmentColumns) + "WHERE blob_id IS NOT NULL ORDER BY id DESC LIMIT 2000;";
    Stmt s(db_, sql.c_str());
    while (sqlite3_step(s) == SQLITE_ROW) {
      const AttachmentRecord rec = readAttachment(s);
      templar::proto::Writer w;
      w.str(rec.conversationKey);
      w.u8(rec.own ? 1 : 0);
      w.str(rec.who);
      w.str(rec.filename);
      w.u64(rec.fileSize);
      w.u64(static_cast<uint64_t>(rec.createdAt));
      w.str(rec.blobId);
      w.blob(rec.fileKey);
      w.blob(rec.fileHeader);
      records.emplace_back(1, w.take());
    }
  }
  // Primero lo mas antiguo: los adjuntos se listan por orden de llegada.
  std::reverse(records.begin(), records.end());

  std::vector<Bytes> chunks;
  size_t i = 0;
  while (i < records.size()) {
    templar::proto::Writer body;
    uint32_t count = 0;
    while (i < records.size() &&
           (count == 0 || body.bytes().size() + records[i].second.size() + 16 <= chunkBytes)) {
      body.u8(records[i].first);
      body.blob(records[i].second);
      ++count;
      ++i;
    }
    templar::proto::Writer w;
    w.u32(count);
    Bytes chunk = w.take();
    chunk.insert(chunk.end(), body.bytes().begin(), body.bytes().end());
    chunks.push_back(std::move(chunk));
  }
  return chunks;
}

void LocalStore::importHistory(const Bytes& chunk) {
  Batch batch(*this);
  templar::proto::Reader r(chunk);
  for (uint32_t n = r.u32(); n > 0; --n) {
    const uint8_t type = r.u8();
    const Bytes data = r.blob();
    templar::proto::Reader d(data);
    if (type == 0) {
      const std::string key = d.str();
      const bool isGroup = d.u8() != 0;
      const int kind = d.u8();
      const std::string who = d.str();
      const std::string text = d.str();
      const auto createdAt = static_cast<int64_t>(d.u64());
      const bool rawHtml = d.u8() != 0;
      const std::string replyToSender = d.str();
      const std::string replyToText = d.str();
      const std::string uid = d.str();
      if (key.empty() || uid.empty()) continue;
      if (isGroup) rememberGroupKey(key);
      appendHistoryLine(key, kind, who, text, rawHtml, createdAt, replyToSender, replyToText, uid);
    } else if (type == 1) {
      AttachmentRecord rec;
      rec.conversationKey = d.str();
      rec.own = d.u8() != 0;
      rec.who = d.str();
      rec.filename = d.str();
      rec.fileSize = d.u64();
      rec.createdAt = static_cast<int64_t>(d.u64());
      rec.blobId = d.str();
      rec.fileKey = d.blob();
      rec.fileHeader = d.blob();
      if (!rec.blobId.empty()) addAttachment(rec);
    }
  }
  batch.commit();
}

void LocalStore::saveThumbnail(int64_t id, const Bytes& image) {
  if (!db_ || image.empty()) return;
  const QString dir = QString::fromStdString(thumbnailDir());
  QDir().mkpath(dir);
  // nonce || cifrado, con el id como dato autenticado: no se pueden permutar.
  Bytes out(crypto_aead_xchacha20poly1305_IETF_NPUBBYTES + image.size() +
            crypto_aead_xchacha20poly1305_IETF_ABYTES);
  randombytes_buf(out.data(), crypto_aead_xchacha20poly1305_IETF_NPUBBYTES);
  const std::string ad = std::to_string(id);
  crypto_aead_xchacha20poly1305_ietf_encrypt(
      out.data() + crypto_aead_xchacha20poly1305_IETF_NPUBBYTES, nullptr, image.data(),
      image.size(), reinterpret_cast<const unsigned char*>(ad.data()), ad.size(), nullptr,
      out.data(), key_.data());
  QSaveFile file(dir + "/" + QString::number(id));
  if (!file.open(QIODevice::WriteOnly)) return;  // sin miniatura se ve el nombre
  file.write(reinterpret_cast<const char*>(out.data()), static_cast<qint64>(out.size()));
  file.commit();
}

Bytes LocalStore::loadThumbnail(int64_t id) const {
  if (!db_) return {};
  QFile file(QString::fromStdString(thumbnailDir()) + "/" + QString::number(id));
  if (!file.open(QIODevice::ReadOnly)) return {};
  const QByteArray raw = file.readAll();
  constexpr qsizetype kNonce = crypto_aead_xchacha20poly1305_IETF_NPUBBYTES;
  constexpr qsizetype kTag = crypto_aead_xchacha20poly1305_IETF_ABYTES;
  if (raw.size() <= kNonce + kTag) return {};
  const auto* data = reinterpret_cast<const unsigned char*>(raw.constData());
  const std::string ad = std::to_string(id);
  Bytes out(static_cast<size_t>(raw.size() - kNonce - kTag));
  if (crypto_aead_xchacha20poly1305_ietf_decrypt(
          out.data(), nullptr, nullptr, data + kNonce,
          static_cast<unsigned long long>(raw.size() - kNonce),
          reinterpret_cast<const unsigned char*>(ad.data()), ad.size(), data, key_.data()) != 0) {
    return {};
  }
  return out;
}

std::vector<std::string> LocalStore::listConversationKeys() {
  Stmt s(db_, "SELECT DISTINCT conversation_key FROM history;");
  std::vector<std::string> out;
  while (sqlite3_step(s) == SQLITE_ROW) {
    out.push_back(columnText(s, 0));
  }
  return out;
}

void LocalStore::setUnreadCount(const std::string& conversationKey, int count) {
  Stmt s(db_,
        "INSERT INTO unread_counts (conversation_key, count) VALUES (?, ?) "
        "ON CONFLICT(conversation_key) DO UPDATE SET count = excluded.count;");
  bindText(s, 1, conversationKey);
  sqlite3_bind_int(s, 2, count);

  if (sqlite3_step(s) != SQLITE_DONE) {
    throw std::runtime_error(std::string("LocalStore: setUnreadCount fallo: ") +
                             sqlite3_errmsg(db_));
  }
  persistToDisk();
}

std::unordered_map<std::string, int> LocalStore::loadUnreadCounts() {
  Stmt s(db_, "SELECT conversation_key, count FROM unread_counts WHERE count > 0;");
  std::unordered_map<std::string, int> out;
  while (sqlite3_step(s) == SQLITE_ROW) {
    out[columnText(s, 0)] = sqlite3_column_int(s, 1);
  }
  return out;
}

void LocalStore::rememberGroupKey(const std::string& groupId) {
  Stmt s(db_, "INSERT OR IGNORE INTO known_groups (group_id) VALUES (?);");
  bindText(s, 1, groupId);
  if (sqlite3_step(s) != SQLITE_DONE) {
    throw std::runtime_error(std::string("LocalStore: rememberGroupKey fallo: ") +
                             sqlite3_errmsg(db_));
  }
  persistToDisk();
}

std::vector<std::string> LocalStore::loadKnownGroupKeys() {
  Stmt s(db_, "SELECT group_id FROM known_groups;");
  std::vector<std::string> out;
  while (sqlite3_step(s) == SQLITE_ROW) {
    out.push_back(columnText(s, 0));
  }
  return out;
}

void LocalStore::saveOneTimePrekeys(const std::vector<std::pair<Bytes, Bytes>>& keyPairs) {
  for (const auto& [publicKey, secretKey] : keyPairs) {
    Stmt s(db_, "INSERT OR IGNORE INTO one_time_prekeys (public_key, secret_key) VALUES (?, ?);");
    bindBlob(s, 1, publicKey.data(), publicKey.size());
    bindBlob(s, 2, secretKey.data(), secretKey.size());
    if (sqlite3_step(s) != SQLITE_DONE) {
      throw std::runtime_error(std::string("LocalStore: saveOneTimePrekeys fallo: ") +
                               sqlite3_errmsg(db_));
    }
  }
  persistToDisk();  // una vez para todas: cada volcado cifra el almacen entero
}

size_t LocalStore::countOneTimePrekeys() {
  Stmt s(db_, "SELECT COUNT(*) FROM one_time_prekeys;");
  if (sqlite3_step(s) != SQLITE_ROW) return 0;
  return static_cast<size_t>(sqlite3_column_int64(s, 0));
}

std::vector<Bytes> LocalStore::listOneTimePrekeyPublics() {
  Stmt s(db_, "SELECT public_key FROM one_time_prekeys;");
  std::vector<Bytes> out;
  while (sqlite3_step(s) == SQLITE_ROW) {
    out.push_back(columnBlob(s, 0));
  }
  return out;
}

std::optional<Bytes> LocalStore::oneTimePrekeySecret(const Bytes& publicKey) {
  Stmt s(db_, "SELECT secret_key FROM one_time_prekeys WHERE public_key = ?;");
  bindBlob(s, 1, publicKey.data(), publicKey.size());
  if (sqlite3_step(s) != SQLITE_ROW) return std::nullopt;
  return columnBlob(s, 0);
}

void LocalStore::deleteOneTimePrekey(const Bytes& publicKey) {
  Stmt s(db_, "DELETE FROM one_time_prekeys WHERE public_key = ?;");
  bindBlob(s, 1, publicKey.data(), publicKey.size());
  stepDone(db_, s, "deleteOneTimePrekey");
  persistToDisk();
}

}  // namespace templar::client
