#include "Database.hpp"

#include <sodium.h>

#include <algorithm>
#include <ctime>
#include <filesystem>
#include <iostream>
#include <cstdio>
#include <stdexcept>

#include "templar/Protocol.hpp"

namespace templar::server {

namespace {

// RAII para sqlite3_stmt*: evita fugas si una excepción salta a mitad de
// una consulta.
class Stmt {
 public:
  Stmt(sqlite3* db, const char* sql) {
    if (sqlite3_prepare_v2(db, sql, -1, &stmt_, nullptr) != SQLITE_OK) {
      throw std::runtime_error(std::string("SQLite prepare fallo: ") + sqlite3_errmsg(db));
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

void bindBlob(sqlite3_stmt* s, int idx, const Bytes& v) {
  if (v.empty()) {
    sqlite3_bind_zeroblob(s, idx, 0);
  } else {
    sqlite3_bind_blob(s, idx, v.data(), static_cast<int>(v.size()), SQLITE_TRANSIENT);
  }
}

Bytes columnBlob(sqlite3_stmt* s, int idx) {
  const void* data = sqlite3_column_blob(s, idx);
  int len = sqlite3_column_bytes(s, idx);
  if (data == nullptr || len == 0) return {};
  const auto* p = static_cast<const uint8_t*>(data);
  return Bytes(p, p + len);
}

std::string columnText(sqlite3_stmt* s, int idx) {
  const unsigned char* txt = sqlite3_column_text(s, idx);
  int len = sqlite3_column_bytes(s, idx);
  if (txt == nullptr) return {};
  return std::string(reinterpret_cast<const char*>(txt), len);
}

// Id de grupo opaco y no adivinable: 16 bytes aleatorios en hex. No es un
// UUID con formato estandar, pero cumple la misma funcion (identificador
// unico e imposible de enumerar) sin anadir una dependencia nueva.
std::string randomGroupId() {
  unsigned char raw[16];
  randombytes_buf(raw, sizeof(raw));
  char hex[sizeof(raw) * 2 + 1];
  for (size_t i = 0; i < sizeof(raw); ++i) {
    std::snprintf(hex + i * 2, 3, "%02x", raw[i]);
  }
  return std::string(hex, sizeof(raw) * 2);
}

// Mismo criterio que randomGroupId(): id opaco y no adivinable, 16 bytes
// aleatorios en hex. El id de un blob hace de "capability" en si mismo --
// quien lo tiene (solo llega dentro de un mensaje ya cifrado a un
// destinatario concreto) puede descargarlo, no hay una comprobacion de
// permisos aparte para DownloadBlob.
std::string randomBlobId() {
  unsigned char raw[16];
  randombytes_buf(raw, sizeof(raw));
  char hex[sizeof(raw) * 2 + 1];
  for (size_t i = 0; i < sizeof(raw); ++i) {
    std::snprintf(hex + i * 2, 3, "%02x", raw[i]);
  }
  return std::string(hex, sizeof(raw) * 2);
}

bool columnExists(sqlite3* db, const char* table, const char* column) {
  std::string sql = std::string("PRAGMA table_info(") + table + ");";
  sqlite3_stmt* stmt = nullptr;
  if (sqlite3_prepare_v2(db, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) return false;
  bool found = false;
  while (sqlite3_step(stmt) == SQLITE_ROW) {
    const unsigned char* name = sqlite3_column_text(stmt, 1);
    if (name && std::string(reinterpret_cast<const char*>(name)) == column) {
      found = true;
      break;
    }
  }
  sqlite3_finalize(stmt);
  return found;
}

void stepDone(sqlite3* db, sqlite3_stmt* s, const char* what) {
  if (sqlite3_step(s) != SQLITE_DONE) {
    throw std::runtime_error(std::string(what) + " fallo: " + sqlite3_errmsg(db));
  }
}

// BEGIN al crearla; ROLLBACK al destruirla si no se llego a commit().
class Transaction {
 public:
  explicit Transaction(sqlite3* db) : db_(db) { run("BEGIN IMMEDIATE;"); }
  ~Transaction() {
    if (!done_) sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
  }
  Transaction(const Transaction&) = delete;
  Transaction& operator=(const Transaction&) = delete;
  void commit() {
    run("COMMIT;");
    done_ = true;
  }

 private:
  void run(const char* sql) {
    if (sqlite3_exec(db_, sql, nullptr, nullptr, nullptr) != SQLITE_OK) {
      throw std::runtime_error(std::string("SQLite: ") + sqlite3_errmsg(db_));
    }
  }
  sqlite3* db_;
  bool done_ = false;
};

int64_t nowSeconds() { return static_cast<int64_t>(std::time(nullptr)); }

}  // namespace

Database::Database(const std::string& path) {
  setAsideOldDatabase(path);
  if (sqlite3_open(path.c_str(), &db_) != SQLITE_OK) {
    std::string err = db_ ? sqlite3_errmsg(db_) : "desconocido";
    throw std::runtime_error("No se pudo abrir la base de datos: " + err);
  }

  execOrThrow("PRAGMA journal_mode=WAL;");
  execOrThrow("PRAGMA foreign_keys=ON;");
  createSchema();
}

// Las cuentas de antes tenian una unica identidad, y no hay clave de cuenta con
// la que firmar dispositivos: no se pueden convertir sin sus duenos. Se guarda
// la base de datos por si hiciera falta y se empieza de cero.
void Database::setAsideOldDatabase(const std::string& path) {
  if (!std::filesystem::exists(path)) return;
  sqlite3* db = nullptr;
  if (sqlite3_open(path.c_str(), &db) != SQLITE_OK) {
    sqlite3_close(db);
    throw std::runtime_error("No se pudo abrir la base de datos: " + path);
  }
  const bool old = columnExists(db, "users", "identity_pk_x25519");
  // Todo a un unico archivo antes de moverlo, sin dejar nada en el -wal.
  if (old) sqlite3_wal_checkpoint_v2(db, nullptr, SQLITE_CHECKPOINT_TRUNCATE, nullptr, nullptr);
  sqlite3_close(db);
  if (!old) return;

  const std::string backup = path + ".anterior-" + std::to_string(nowSeconds());
  std::filesystem::rename(path, backup);
  for (const char* suffix : {"-wal", "-shm"}) {
    if (std::filesystem::exists(path + suffix)) {
      std::filesystem::rename(path + suffix, backup + suffix);
    }
  }
  std::cout << "[Servidor] La base de datos es de una version sin dispositivos. Se conserva en "
            << backup << " y se empieza una nueva: las cuentas hay que volver a crearlas.\n";
}

void Database::createSchema() {
  execOrThrow(
      "CREATE TABLE IF NOT EXISTS users ("
      "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
      "  username TEXT UNIQUE NOT NULL,"
      "  password_hash TEXT NOT NULL,"
      "  account_pk BLOB NOT NULL"
      ");"
      // AUTOINCREMENT: el id de un dispositivo quitado no se vuelve a usar.
      "CREATE TABLE IF NOT EXISTS devices ("
      "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
      "  user_id INTEGER NOT NULL REFERENCES users(id) ON DELETE CASCADE,"
      "  card BLOB NOT NULL,"
      "  signed_prekey_pub BLOB NOT NULL,"
      "  signed_prekey_sig BLOB NOT NULL,"
      "  token_hash BLOB NOT NULL,"
      "  name TEXT NOT NULL,"
      "  created_at INTEGER NOT NULL,"
      "  last_seen INTEGER NOT NULL"
      ");"
      "CREATE INDEX IF NOT EXISTS idx_devices_user ON devices(user_id);"
      "CREATE TABLE IF NOT EXISTS mailbox ("
      "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
      "  device_id INTEGER NOT NULL REFERENCES devices(id) ON DELETE CASCADE,"
      "  sender_username TEXT NOT NULL,"
      "  sender_device INTEGER NOT NULL,"
      "  group_id TEXT NOT NULL,"
      "  quiet INTEGER NOT NULL,"
      "  is_first INTEGER NOT NULL,"
      "  card BLOB NOT NULL,"
      "  ephemeral_pk BLOB NOT NULL,"
      "  one_time_prekey BLOB NOT NULL,"
      "  ciphertext BLOB NOT NULL,"
      "  created_at INTEGER NOT NULL"
      ");"
      "CREATE INDEX IF NOT EXISTS idx_mailbox_device ON mailbox(device_id, id);"
      "CREATE TABLE IF NOT EXISTS sent_ids ("
      "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
      "  device_id INTEGER NOT NULL REFERENCES devices(id) ON DELETE CASCADE,"
      "  message_id BLOB NOT NULL,"
      "  sent_at INTEGER NOT NULL,"
      "  UNIQUE (device_id, message_id)"
      ");"
      "CREATE TABLE IF NOT EXISTS one_time_prekeys ("
      "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
      "  device_id INTEGER NOT NULL REFERENCES devices(id) ON DELETE CASCADE,"
      "  public_key BLOB NOT NULL,"
      "  used INTEGER NOT NULL DEFAULT 0,"
      "  UNIQUE (device_id, public_key)"
      ");"
      "CREATE TABLE IF NOT EXISTS groups ("
      "  id TEXT PRIMARY KEY,"
      "  name TEXT NOT NULL,"
      "  admin_username TEXT NOT NULL,"
      "  created_at INTEGER NOT NULL"
      ");"
      "CREATE TABLE IF NOT EXISTS group_members ("
      "  group_id TEXT NOT NULL REFERENCES groups(id),"
      "  username TEXT NOT NULL,"
      "  joined_at INTEGER NOT NULL,"
      "  PRIMARY KEY (group_id, username)"
      ");"
      "CREATE TABLE IF NOT EXISTS group_invites ("
      "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
      "  group_id TEXT NOT NULL REFERENCES groups(id),"
      "  invitee_username TEXT NOT NULL,"
      "  inviter_username TEXT NOT NULL,"
      "  created_at INTEGER NOT NULL"
      ");"
      "CREATE TABLE IF NOT EXISTS watch_tokens ("
      "  device_id INTEGER PRIMARY KEY REFERENCES devices(id) ON DELETE CASCADE,"
      "  token_hash BLOB NOT NULL"
      ");"
      "CREATE TABLE IF NOT EXISTS blobs ("
      "  id TEXT PRIMARY KEY,"
      "  owner_username TEXT NOT NULL,"
      "  size INTEGER NOT NULL,"
      "  created_at INTEGER NOT NULL,"
      "  complete INTEGER NOT NULL DEFAULT 0"
      ");");
}

Database::~Database() {
  if (db_) sqlite3_close(db_);
}

void Database::execOrThrow(const char* sql) {
  char* errMsg = nullptr;
  if (sqlite3_exec(db_, sql, nullptr, nullptr, &errMsg) != SQLITE_OK) {
    std::string err = errMsg ? errMsg : "desconocido";
    sqlite3_free(errMsg);
    throw std::runtime_error("SQLite exec fallo (" + std::string(sql) + "): " + err);
  }
}

int64_t Database::userId(const std::string& username) {
  Stmt s(db_, "SELECT id FROM users WHERE username = ?;");
  bindText(s, 1, username);
  return sqlite3_step(s) == SQLITE_ROW ? sqlite3_column_int64(s, 0) : 0;
}

uint32_t Database::insertDevice(int64_t userId, const NewDevice& device) {
  Stmt s(db_,
         "INSERT INTO devices (user_id, card, signed_prekey_pub, signed_prekey_sig, token_hash, "
         "name, created_at, last_seen) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?7);");
  sqlite3_bind_int64(s, 1, userId);
  bindBlob(s, 2, device.card);
  bindBlob(s, 3, device.signedPrekeyPub);
  bindBlob(s, 4, device.signedPrekeySig);
  bindBlob(s, 5, device.tokenHash);
  bindText(s, 6, device.name);
  sqlite3_bind_int64(s, 7, nowSeconds());
  stepDone(db_, s, "insertDevice");
  return static_cast<uint32_t>(sqlite3_last_insert_rowid(db_));
}

std::optional<uint32_t> Database::createUser(const std::string& username,
                                             const std::string& passwordHash,
                                             const Bytes& accountPk, const NewDevice& device) {
  std::lock_guard<std::mutex> lock(mutex_);
  Transaction tx(db_);
  {
    Stmt s(db_, "INSERT INTO users (username, password_hash, account_pk) VALUES (?, ?, ?);");
    bindText(s, 1, username);
    bindText(s, 2, passwordHash);
    bindBlob(s, 3, accountPk);
    int rc = sqlite3_step(s);
    if (rc == SQLITE_CONSTRAINT) return std::nullopt;  // username duplicado (UNIQUE)
    if (rc != SQLITE_DONE) {
      throw std::runtime_error(std::string("createUser fallo: ") + sqlite3_errmsg(db_));
    }
  }
  uint32_t deviceId = insertDevice(sqlite3_last_insert_rowid(db_), device);
  tx.commit();
  return deviceId;
}

std::optional<Database::UserRecord> Database::findUser(const std::string& username) {
  std::lock_guard<std::mutex> lock(mutex_);

  Stmt s(db_, "SELECT id, username, password_hash, account_pk FROM users WHERE username = ?;");
  bindText(s, 1, username);
  if (sqlite3_step(s) != SQLITE_ROW) return std::nullopt;

  UserRecord rec;
  rec.id = sqlite3_column_int64(s, 0);
  rec.username = columnText(s, 1);
  rec.passwordHash = columnText(s, 2);
  rec.accountPk = columnBlob(s, 3);
  return rec;
}

uint32_t Database::resetAccount(const std::string& username, const Bytes& accountPk,
                                const NewDevice& device) {
  std::lock_guard<std::mutex> lock(mutex_);
  Transaction tx(db_);
  int64_t user = userId(username);
  {
    Stmt s(db_, "UPDATE users SET account_pk = ? WHERE id = ?;");
    bindBlob(s, 1, accountPk);
    sqlite3_bind_int64(s, 2, user);
    stepDone(db_, s, "resetAccount");
  }
  {
    Stmt s(db_, "DELETE FROM devices WHERE user_id = ?;");
    sqlite3_bind_int64(s, 1, user);
    stepDone(db_, s, "resetAccount");
  }
  uint32_t deviceId = insertDevice(user, device);
  tx.commit();
  return deviceId;
}

std::optional<uint32_t> Database::addDevice(const std::string& username, const NewDevice& device) {
  std::lock_guard<std::mutex> lock(mutex_);
  Transaction tx(db_);
  int64_t user = userId(username);
  {
    Stmt count(db_, "SELECT COUNT(*) FROM devices WHERE user_id = ?;");
    sqlite3_bind_int64(count, 1, user);
    if (sqlite3_step(count) != SQLITE_ROW ||
        sqlite3_column_int64(count, 0) >= static_cast<int64_t>(proto::kMaxDevicesPerUser)) {
      return std::nullopt;
    }
  }
  uint32_t deviceId = insertDevice(user, device);
  tx.commit();
  return deviceId;
}

bool Database::removeDevice(const std::string& username, uint32_t deviceId) {
  std::lock_guard<std::mutex> lock(mutex_);
  Stmt s(db_, "DELETE FROM devices WHERE id = ? AND user_id = ?;");
  sqlite3_bind_int64(s, 1, deviceId);
  sqlite3_bind_int64(s, 2, userId(username));
  stepDone(db_, s, "removeDevice");
  return sqlite3_changes(db_) > 0;
}

std::vector<Database::DeviceRecord> Database::listDevices(const std::string& username) {
  std::lock_guard<std::mutex> lock(mutex_);
  Stmt s(db_,
         "SELECT id, card, signed_prekey_pub, signed_prekey_sig, name, created_at, last_seen "
         "FROM devices WHERE user_id = ? ORDER BY id;");
  sqlite3_bind_int64(s, 1, userId(username));
  std::vector<DeviceRecord> out;
  while (sqlite3_step(s) == SQLITE_ROW) {
    out.push_back({static_cast<uint32_t>(sqlite3_column_int64(s, 0)), columnBlob(s, 1),
                   columnBlob(s, 2), columnBlob(s, 3), columnText(s, 4),
                   sqlite3_column_int64(s, 5), sqlite3_column_int64(s, 6)});
  }
  return out;
}

std::optional<uint32_t> Database::findDevice(const std::string& username, const Bytes& tokenHash) {
  std::lock_guard<std::mutex> lock(mutex_);
  Stmt s(db_, "SELECT id FROM devices WHERE user_id = ? AND token_hash = ?;");
  sqlite3_bind_int64(s, 1, userId(username));
  bindBlob(s, 2, tokenHash);
  if (sqlite3_step(s) != SQLITE_ROW) return std::nullopt;
  return static_cast<uint32_t>(sqlite3_column_int64(s, 0));
}

void Database::touchDevice(uint32_t deviceId) {
  std::lock_guard<std::mutex> lock(mutex_);
  Stmt s(db_, "UPDATE devices SET last_seen = ? WHERE id = ?;");
  sqlite3_bind_int64(s, 1, nowSeconds());
  sqlite3_bind_int64(s, 2, deviceId);
  stepDone(db_, s, "touchDevice");
}

Database::StoreResult Database::storeMessage(const OutgoingMessage& message) {
  std::lock_guard<std::mutex> lock(mutex_);
  Transaction tx(db_);
  using Status = StoreResult::Status;

  {
    Stmt s(db_, "SELECT sent_at FROM sent_ids WHERE device_id = ? AND message_id = ?;");
    sqlite3_bind_int64(s, 1, message.senderDevice);
    bindBlob(s, 2, message.messageId);
    if (sqlite3_step(s) == SQLITE_ROW) return {Status::Duplicate, sqlite3_column_int64(s, 0), {}, {}};
  }

  std::vector<uint32_t> devices;
  {
    Stmt s(db_, "SELECT id FROM devices WHERE user_id = ? ORDER BY id;");
    sqlite3_bind_int64(s, 1, userId(message.recipient));
    while (sqlite3_step(s) == SQLITE_ROW) {
      auto id = static_cast<uint32_t>(sqlite3_column_int64(s, 0));
      if (id == message.senderDevice) continue;
      if (message.onlyDevice != 0 && id != message.onlyDevice) continue;
      devices.push_back(id);
    }
  }
  std::vector<uint32_t> covered;
  for (const Envelope& e : message.envelopes) covered.push_back(e.deviceId);
  std::sort(covered.begin(), covered.end());
  if (covered != devices || devices.empty()) return {Status::Stale, 0, {}, devices};

  StoreResult result{Status::Stored, nowSeconds(), {}, {}};
  bool anyStored = false;
  for (const Envelope& e : message.envelopes) {
    {
      Stmt count(db_,
                 "SELECT COUNT(*), COALESCE(SUM(LENGTH(ciphertext)), 0) FROM mailbox "
                 "WHERE device_id = ?;");
      sqlite3_bind_int64(count, 1, e.deviceId);
      if (sqlite3_step(count) == SQLITE_ROW &&
          (sqlite3_column_int64(count, 0) >= kMaxPendingMailboxPerDevice ||
           sqlite3_column_int64(count, 1) + static_cast<int64_t>(e.ciphertext.size()) >
               kMaxPendingMailboxBytes)) {
        // Un dispositivo olvidado en un cajon no debe impedir que lleguen los
        // mensajes a los que si se usan.
        result.mailboxIds.push_back(0);
        continue;
      }
    }
    Stmt s(db_,
           "INSERT INTO mailbox (device_id, sender_username, sender_device, group_id, quiet, "
           "is_first, card, ephemeral_pk, one_time_prekey, ciphertext, created_at) "
           "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?);");
    sqlite3_bind_int64(s, 1, e.deviceId);
    bindText(s, 2, message.sender);
    sqlite3_bind_int64(s, 3, message.senderDevice);
    bindText(s, 4, message.groupId);
    sqlite3_bind_int(s, 5, message.quiet ? 1 : 0);
    sqlite3_bind_int(s, 6, e.isFirst ? 1 : 0);
    bindBlob(s, 7, e.card);
    bindBlob(s, 8, e.ephemeralPk);
    bindBlob(s, 9, e.oneTimePrekey);
    bindBlob(s, 10, e.ciphertext);
    sqlite3_bind_int64(s, 11, result.sentAt);
    stepDone(db_, s, "storeMessage");
    result.mailboxIds.push_back(sqlite3_last_insert_rowid(db_));
    anyStored = true;
  }
  if (!anyStored) return {Status::MailboxFull, 0, {}, {}};

  {
    Stmt s(db_, "INSERT INTO sent_ids (device_id, message_id, sent_at) VALUES (?, ?, ?);");
    sqlite3_bind_int64(s, 1, message.senderDevice);
    bindBlob(s, 2, message.messageId);
    sqlite3_bind_int64(s, 3, result.sentAt);
    stepDone(db_, s, "storeMessage");
  }
  {
    Stmt s(db_,
           "DELETE FROM sent_ids WHERE device_id = ?1 AND id <= "
           "(SELECT id FROM sent_ids WHERE device_id = ?1 ORDER BY id DESC LIMIT 1 OFFSET ?2);");
    sqlite3_bind_int64(s, 1, message.senderDevice);
    sqlite3_bind_int64(s, 2, kMaxSentIdsPerDevice);
    stepDone(db_, s, "storeMessage");
  }
  tx.commit();
  return result;
}

std::vector<Database::MailboxRow> Database::fetchPending(uint32_t deviceId) {
  std::lock_guard<std::mutex> lock(mutex_);

  Stmt s(db_,
         "SELECT id, sender_username, sender_device, group_id, is_first, card, ephemeral_pk, "
         "one_time_prekey, ciphertext, created_at FROM mailbox WHERE device_id = ? ORDER BY id;");
  sqlite3_bind_int64(s, 1, deviceId);

  std::vector<MailboxRow> out;
  while (sqlite3_step(s) == SQLITE_ROW) {
    MailboxRow row;
    row.id = sqlite3_column_int64(s, 0);
    row.sender = columnText(s, 1);
    row.senderDevice = static_cast<uint32_t>(sqlite3_column_int64(s, 2));
    row.groupId = columnText(s, 3);
    row.envelope = {deviceId,         sqlite3_column_int(s, 4) != 0, columnBlob(s, 5),
                    columnBlob(s, 6), columnBlob(s, 7),              columnBlob(s, 8)};
    row.sentAt = sqlite3_column_int64(s, 9);
    out.push_back(std::move(row));
  }
  return out;
}

void Database::ackMessage(int64_t mailboxId, uint32_t deviceId) {
  std::lock_guard<std::mutex> lock(mutex_);

  Stmt s(db_, "DELETE FROM mailbox WHERE id = ? AND device_id = ?;");
  sqlite3_bind_int64(s, 1, mailboxId);
  sqlite3_bind_int64(s, 2, deviceId);
  stepDone(db_, s, "ackMessage");
}

std::vector<Database::PendingSummary> Database::fetchPendingSummaries(uint32_t deviceId,
                                                                      int64_t sinceId) {
  std::lock_guard<std::mutex> lock(mutex_);

  Stmt s(db_,
         "SELECT m.id, m.sender_username, m.group_id, g.name FROM mailbox m "
         "LEFT JOIN groups g ON g.id = m.group_id "
         "WHERE m.device_id = ? AND m.id > ? AND m.quiet = 0 ORDER BY m.id;");
  sqlite3_bind_int64(s, 1, deviceId);
  sqlite3_bind_int64(s, 2, sinceId);

  std::vector<PendingSummary> out;
  while (sqlite3_step(s) == SQLITE_ROW) {
    out.push_back({sqlite3_column_int64(s, 0), columnText(s, 1), columnText(s, 2),
                   columnText(s, 3)});
  }
  return out;
}

void Database::setWatchToken(uint32_t deviceId, const Bytes& tokenHash) {
  std::lock_guard<std::mutex> lock(mutex_);
  Stmt s(db_, "INSERT OR REPLACE INTO watch_tokens (device_id, token_hash) VALUES (?, ?);");
  sqlite3_bind_int64(s, 1, deviceId);
  bindBlob(s, 2, tokenHash);
  stepDone(db_, s, "setWatchToken");
}

void Database::removeWatchToken(uint32_t deviceId) {
  std::lock_guard<std::mutex> lock(mutex_);
  Stmt s(db_, "DELETE FROM watch_tokens WHERE device_id = ?;");
  sqlite3_bind_int64(s, 1, deviceId);
  stepDone(db_, s, "removeWatchToken");
}

std::optional<uint32_t> Database::findWatchDevice(const std::string& username,
                                                  const Bytes& tokenHash) {
  std::lock_guard<std::mutex> lock(mutex_);
  Stmt s(db_,
         "SELECT w.device_id FROM watch_tokens w JOIN devices d ON d.id = w.device_id "
         "WHERE d.user_id = ? AND w.token_hash = ?;");
  sqlite3_bind_int64(s, 1, userId(username));
  bindBlob(s, 2, tokenHash);
  if (sqlite3_step(s) != SQLITE_ROW) return std::nullopt;
  return static_cast<uint32_t>(sqlite3_column_int64(s, 0));
}

std::string Database::createGroup(const std::string& name, const std::string& adminUsername) {
  std::lock_guard<std::mutex> lock(mutex_);

  std::string id = randomGroupId();
  int64_t now = static_cast<int64_t>(std::time(nullptr));

  {
    Stmt s(db_, "INSERT INTO groups (id, name, admin_username, created_at) VALUES (?, ?, ?, ?);");
    bindText(s, 1, id);
    bindText(s, 2, name);
    bindText(s, 3, adminUsername);
    sqlite3_bind_int64(s, 4, now);
    if (sqlite3_step(s) != SQLITE_DONE) {
      throw std::runtime_error(std::string("createGroup fallo: ") + sqlite3_errmsg(db_));
    }
  }
  {
    Stmt s(db_, "INSERT INTO group_members (group_id, username, joined_at) VALUES (?, ?, ?);");
    bindText(s, 1, id);
    bindText(s, 2, adminUsername);
    sqlite3_bind_int64(s, 3, now);
    if (sqlite3_step(s) != SQLITE_DONE) {
      throw std::runtime_error(std::string("createGroup (miembro admin) fallo: ") +
                               sqlite3_errmsg(db_));
    }
  }
  return id;
}

std::optional<Database::GroupRecord> Database::findGroup(const std::string& groupId) {
  std::lock_guard<std::mutex> lock(mutex_);

  Stmt s(db_, "SELECT id, name, admin_username FROM groups WHERE id = ?;");
  bindText(s, 1, groupId);
  if (sqlite3_step(s) != SQLITE_ROW) return std::nullopt;

  GroupRecord rec;
  rec.id = columnText(s, 0);
  rec.name = columnText(s, 1);
  rec.adminUsername = columnText(s, 2);
  return rec;
}

bool Database::isGroupMember(const std::string& groupId, const std::string& username) {
  std::lock_guard<std::mutex> lock(mutex_);

  Stmt s(db_, "SELECT 1 FROM group_members WHERE group_id = ? AND username = ?;");
  bindText(s, 1, groupId);
  bindText(s, 2, username);
  return sqlite3_step(s) == SQLITE_ROW;
}

void Database::addGroupMember(const std::string& groupId, const std::string& username) {
  std::lock_guard<std::mutex> lock(mutex_);

  Stmt s(db_,
        "INSERT OR IGNORE INTO group_members (group_id, username, joined_at) VALUES (?, ?, ?);");
  bindText(s, 1, groupId);
  bindText(s, 2, username);
  sqlite3_bind_int64(s, 3, static_cast<int64_t>(std::time(nullptr)));
  if (sqlite3_step(s) != SQLITE_DONE) {
    throw std::runtime_error(std::string("addGroupMember fallo: ") + sqlite3_errmsg(db_));
  }
}

void Database::removeGroupMember(const std::string& groupId, const std::string& username) {
  std::lock_guard<std::mutex> lock(mutex_);

  Stmt s(db_, "DELETE FROM group_members WHERE group_id = ? AND username = ?;");
  bindText(s, 1, groupId);
  bindText(s, 2, username);
  if (sqlite3_step(s) != SQLITE_DONE) {
    throw std::runtime_error(std::string("removeGroupMember fallo: ") + sqlite3_errmsg(db_));
  }
}

std::vector<std::string> Database::listGroupMembers(const std::string& groupId) {
  std::lock_guard<std::mutex> lock(mutex_);

  Stmt s(db_, "SELECT username FROM group_members WHERE group_id = ? ORDER BY joined_at ASC;");
  bindText(s, 1, groupId);

  std::vector<std::string> out;
  while (sqlite3_step(s) == SQLITE_ROW) {
    out.push_back(columnText(s, 0));
  }
  return out;
}

void Database::setGroupAdmin(const std::string& groupId, const std::string& newAdmin) {
  std::lock_guard<std::mutex> lock(mutex_);

  Stmt s(db_, "UPDATE groups SET admin_username = ? WHERE id = ?;");
  bindText(s, 1, newAdmin);
  bindText(s, 2, groupId);
  if (sqlite3_step(s) != SQLITE_DONE) {
    throw std::runtime_error(std::string("setGroupAdmin fallo: ") + sqlite3_errmsg(db_));
  }
}

void Database::deleteGroup(const std::string& groupId) {
  std::lock_guard<std::mutex> lock(mutex_);

  for (const char* sql : {"DELETE FROM group_invites WHERE group_id = ?;",
                          "DELETE FROM group_members WHERE group_id = ?;",
                          "DELETE FROM groups WHERE id = ?;"}) {
    Stmt s(db_, sql);
    bindText(s, 1, groupId);
    if (sqlite3_step(s) != SQLITE_DONE) {
      throw std::runtime_error(std::string("deleteGroup fallo: ") + sqlite3_errmsg(db_));
    }
  }
}

std::vector<Database::GroupWithMembers> Database::listGroupsForUser(const std::string& username) {
  std::vector<GroupRecord> groups;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    Stmt s(db_,
          "SELECT g.id, g.name, g.admin_username FROM groups g "
          "JOIN group_members gm ON gm.group_id = g.id WHERE gm.username = ?;");
    bindText(s, 1, username);
    while (sqlite3_step(s) == SQLITE_ROW) {
      GroupRecord rec;
      rec.id = columnText(s, 0);
      rec.name = columnText(s, 1);
      rec.adminUsername = columnText(s, 2);
      groups.push_back(std::move(rec));
    }
  }

  std::vector<GroupWithMembers> out;
  out.reserve(groups.size());
  for (auto& g : groups) {
    GroupWithMembers gwm;
    gwm.members = listGroupMembers(g.id);
    gwm.group = std::move(g);
    out.push_back(std::move(gwm));
  }
  return out;
}

int64_t Database::enqueueGroupInvite(const std::string& groupId, const std::string& inviteeUsername,
                                     const std::string& inviterUsername) {
  std::lock_guard<std::mutex> lock(mutex_);

  {
    Stmt count(db_, "SELECT COUNT(*) FROM group_invites WHERE invitee_username = ?;");
    bindText(count, 1, inviteeUsername);
    if (sqlite3_step(count) == SQLITE_ROW &&
        sqlite3_column_int64(count, 0) >= kMaxPendingInvitesPerRecipient) {
      throw std::runtime_error("'" + inviteeUsername + "' tiene demasiadas invitaciones "
                               "pendientes, prueba mas tarde.");
    }
  }

  Stmt s(db_,
        "INSERT INTO group_invites (group_id, invitee_username, inviter_username, created_at) "
        "VALUES (?, ?, ?, ?);");
  bindText(s, 1, groupId);
  bindText(s, 2, inviteeUsername);
  bindText(s, 3, inviterUsername);
  sqlite3_bind_int64(s, 4, static_cast<int64_t>(std::time(nullptr)));
  if (sqlite3_step(s) != SQLITE_DONE) {
    throw std::runtime_error(std::string("enqueueGroupInvite fallo: ") + sqlite3_errmsg(db_));
  }
  return sqlite3_last_insert_rowid(db_);
}

std::vector<Database::GroupInviteRow> Database::fetchPendingInvites(const std::string& username) {
  std::lock_guard<std::mutex> lock(mutex_);

  Stmt s(db_,
        "SELECT gi.id, gi.group_id, g.name, gi.inviter_username FROM group_invites gi "
        "JOIN groups g ON g.id = gi.group_id "
        "WHERE gi.invitee_username = ? ORDER BY gi.id ASC;");
  bindText(s, 1, username);

  std::vector<GroupInviteRow> out;
  while (sqlite3_step(s) == SQLITE_ROW) {
    GroupInviteRow row;
    row.id = sqlite3_column_int64(s, 0);
    row.groupId = columnText(s, 1);
    row.groupName = columnText(s, 2);
    row.inviterUsername = columnText(s, 3);
    out.push_back(std::move(row));
  }
  return out;
}

std::optional<std::string> Database::resolveInvite(int64_t inviteId, const std::string& username) {
  std::lock_guard<std::mutex> lock(mutex_);

  std::string groupId;
  {
    Stmt s(db_, "SELECT group_id FROM group_invites WHERE id = ? AND invitee_username = ?;");
    sqlite3_bind_int64(s, 1, inviteId);
    bindText(s, 2, username);
    if (sqlite3_step(s) != SQLITE_ROW) return std::nullopt;
    groupId = columnText(s, 0);
  }

  Stmt del(db_, "DELETE FROM group_invites WHERE id = ? AND invitee_username = ?;");
  sqlite3_bind_int64(del, 1, inviteId);
  bindText(del, 2, username);
  if (sqlite3_step(del) != SQLITE_DONE) {
    throw std::runtime_error(std::string("resolveInvite fallo: ") + sqlite3_errmsg(db_));
  }
  return groupId;
}

void Database::addOneTimePrekeys(uint32_t deviceId, const std::vector<Bytes>& publicKeys) {
  std::lock_guard<std::mutex> lock(mutex_);

  // handlePublishOtpk (Router.cpp) ya limita cada LLAMADA a <=200 claves,
  // pero nada impide llamarlo en bucle sin fin -- este es el tope TOTAL
  // acumulado: lo que sobre de aqui en adelante se descarta en silencio,
  // mismo criterio que ya usa handlePublishOtpk para claves con tamano
  // invalido.
  int64_t existing = 0;
  {
    Stmt count(db_, "SELECT COUNT(*) FROM one_time_prekeys WHERE device_id = ? AND used = 0;");
    sqlite3_bind_int64(count, 1, deviceId);
    if (sqlite3_step(count) == SQLITE_ROW) existing = sqlite3_column_int64(count, 0);
  }

  for (const Bytes& pub : publicKeys) {
    if (existing >= kMaxOneTimePrekeysPerDevice) break;

    Stmt s(db_, "INSERT OR IGNORE INTO one_time_prekeys (device_id, public_key) VALUES (?, ?);");
    sqlite3_bind_int64(s, 1, deviceId);
    bindBlob(s, 2, pub);
    if (sqlite3_step(s) != SQLITE_DONE) {
      throw std::runtime_error(std::string("addOneTimePrekeys fallo: ") + sqlite3_errmsg(db_));
    }
    if (sqlite3_changes(db_) > 0) ++existing;  // 0 = ya la teniamos, usada o no
  }
}

std::optional<Bytes> Database::takeOneTimePrekey(uint32_t deviceId) {
  std::lock_guard<std::mutex> lock(mutex_);

  int64_t id;
  Bytes pub;
  {
    Stmt s(db_,
          "SELECT id, public_key FROM one_time_prekeys "
          "WHERE device_id = ? AND used = 0 ORDER BY id ASC LIMIT 1;");
    sqlite3_bind_int64(s, 1, deviceId);
    if (sqlite3_step(s) != SQLITE_ROW) return std::nullopt;
    id = sqlite3_column_int64(s, 0);
    pub = columnBlob(s, 1);
  }

  {
    Stmt mark(db_, "UPDATE one_time_prekeys SET used = 1 WHERE id = ?;");
    sqlite3_bind_int64(mark, 1, id);
    if (sqlite3_step(mark) != SQLITE_DONE) {
      throw std::runtime_error(std::string("takeOneTimePrekey fallo: ") + sqlite3_errmsg(db_));
    }
  }

  Stmt prune(db_,
            "DELETE FROM one_time_prekeys WHERE device_id = ?1 AND used = 1 AND id <= "
            "(SELECT id FROM one_time_prekeys WHERE device_id = ?1 AND used = 1 "
            "ORDER BY id DESC LIMIT 1 OFFSET ?2);");
  sqlite3_bind_int64(prune, 1, deviceId);
  sqlite3_bind_int64(prune, 2, kMaxUsedOneTimePrekeysPerDevice);
  if (sqlite3_step(prune) != SQLITE_DONE) {
    throw std::runtime_error(std::string("takeOneTimePrekey fallo: ") + sqlite3_errmsg(db_));
  }
  return pub;
}

std::string Database::createBlobRecord(const std::string& ownerUsername, uint64_t declaredSize) {
  std::lock_guard<std::mutex> lock(mutex_);

  std::string id = randomBlobId();
  Stmt s(db_,
        "INSERT INTO blobs (id, owner_username, size, created_at, complete) "
        "VALUES (?, ?, ?, ?, 0);");
  bindText(s, 1, id);
  bindText(s, 2, ownerUsername);
  sqlite3_bind_int64(s, 3, static_cast<int64_t>(declaredSize));
  sqlite3_bind_int64(s, 4, static_cast<int64_t>(std::time(nullptr)));
  if (sqlite3_step(s) != SQLITE_DONE) {
    throw std::runtime_error(std::string("createBlobRecord fallo: ") + sqlite3_errmsg(db_));
  }
  return id;
}

void Database::markBlobComplete(const std::string& blobId) {
  std::lock_guard<std::mutex> lock(mutex_);

  Stmt s(db_, "UPDATE blobs SET complete = 1 WHERE id = ?;");
  bindText(s, 1, blobId);
  if (sqlite3_step(s) != SQLITE_DONE) {
    throw std::runtime_error(std::string("markBlobComplete fallo: ") + sqlite3_errmsg(db_));
  }
}

std::optional<Database::BlobRecord> Database::findBlob(const std::string& blobId) {
  std::lock_guard<std::mutex> lock(mutex_);

  Stmt s(db_, "SELECT id, owner_username, size, created_at, complete FROM blobs WHERE id = ?;");
  bindText(s, 1, blobId);
  if (sqlite3_step(s) != SQLITE_ROW) return std::nullopt;

  BlobRecord rec;
  rec.id = columnText(s, 0);
  rec.ownerUsername = columnText(s, 1);
  rec.size = static_cast<uint64_t>(sqlite3_column_int64(s, 2));
  rec.createdAt = sqlite3_column_int64(s, 3);
  rec.complete = sqlite3_column_int(s, 4) != 0;
  return rec;
}

std::vector<std::string> Database::listBlobsCreatedBefore(int64_t epochSeconds) {
  std::lock_guard<std::mutex> lock(mutex_);

  Stmt s(db_, "SELECT id FROM blobs WHERE created_at < ?;");
  sqlite3_bind_int64(s, 1, epochSeconds);

  std::vector<std::string> out;
  while (sqlite3_step(s) == SQLITE_ROW) {
    out.push_back(columnText(s, 0));
  }
  return out;
}

void Database::deleteBlobRecord(const std::string& blobId) {
  std::lock_guard<std::mutex> lock(mutex_);

  Stmt s(db_, "DELETE FROM blobs WHERE id = ?;");
  bindText(s, 1, blobId);
  if (sqlite3_step(s) != SQLITE_DONE) {
    throw std::runtime_error(std::string("deleteBlobRecord fallo: ") + sqlite3_errmsg(db_));
  }
}

std::vector<std::string> Database::listBlobIdsForOwner(const std::string& ownerUsername) {
  std::lock_guard<std::mutex> lock(mutex_);

  Stmt s(db_, "SELECT id FROM blobs WHERE owner_username = ?;");
  bindText(s, 1, ownerUsername);

  std::vector<std::string> out;
  while (sqlite3_step(s) == SQLITE_ROW) {
    out.push_back(columnText(s, 0));
  }
  return out;
}

}  // namespace templar::server
