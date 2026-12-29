#include "ConversationListModel.hpp"

#include <algorithm>

namespace templar::phone {

ConversationListModel::ConversationListModel(QObject* parent) : QAbstractListModel(parent) {}

int ConversationListModel::rowCount(const QModelIndex& parent) const {
  if (parent.isValid()) return 0;
  return static_cast<int>(entries_.size());
}

QVariant ConversationListModel::data(const QModelIndex& index, int role) const {
  if (!index.isValid() || index.row() < 0 || index.row() >= static_cast<int>(entries_.size())) {
    return {};
  }
  const Entry& e = entries_[static_cast<size_t>(index.row())];
  switch (role) {
    case KeyRole:
      return e.key;
    case NameRole:
      return e.name;
    case IsGroupRole:
      return e.isGroup;
    case OnlineRole:
      return e.online;
    case UnreadRole:
      return e.unreadCount;
    case PreviewRole:
      return e.preview;
    case LastTimeRole:
      return e.lastTime;
    default:
      return {};
  }
}

QHash<int, QByteArray> ConversationListModel::roleNames() const {
  return {
      {KeyRole, "key"},
      {NameRole, "name"},
      {IsGroupRole, "isGroup"},
      {OnlineRole, "online"},
      {UnreadRole, "unread"},
      {PreviewRole, "preview"},
      {LastTimeRole, "lastTime"},
  };
}

int ConversationListModel::indexOfKey(const QString& key) const {
  for (size_t i = 0; i < entries_.size(); ++i) {
    if (entries_[i].key == key) return static_cast<int>(i);
  }
  return -1;
}

bool ConversationListModel::contains(const QString& key) const { return indexOfKey(key) >= 0; }

bool ConversationListModel::upsert(const QString& key, const QString& name, bool isGroup) {
  int idx = indexOfKey(key);
  if (idx >= 0) {
    Entry& e = entries_[static_cast<size_t>(idx)];
    if (e.name != name) {
      e.name = name;
      QModelIndex mi = index(idx);
      emit dataChanged(mi, mi, {NameRole});
    }
    return false;
  }

  Entry e;
  e.key = key;
  e.name = name;
  e.isGroup = isGroup;
  auto pos = std::find_if(entries_.begin(), entries_.end(),
                          [&e](const Entry& other) { return comesBefore(e, other); });
  int row = static_cast<int>(pos - entries_.begin());
  beginInsertRows(QModelIndex(), row, row);
  entries_.insert(pos, e);
  endInsertRows();
  return true;
}

void ConversationListModel::setOnline(const QString& key, bool online) {
  int idx = indexOfKey(key);
  if (idx < 0) return;
  Entry& e = entries_[static_cast<size_t>(idx)];
  if (e.online == online) return;
  e.online = online;
  QModelIndex mi = index(idx);
  emit dataChanged(mi, mi, {OnlineRole});
}

bool ConversationListModel::isOnline(const QString& key) const {
  int idx = indexOfKey(key);
  if (idx < 0) return false;
  return entries_[static_cast<size_t>(idx)].online;
}

void ConversationListModel::setUnreadCount(const QString& key, int count) {
  int idx = indexOfKey(key);
  if (idx < 0) return;
  Entry& e = entries_[static_cast<size_t>(idx)];
  if (e.unreadCount == count) return;
  e.unreadCount = count;
  QModelIndex mi = index(idx);
  emit dataChanged(mi, mi, {UnreadRole});
}

bool ConversationListModel::comesBefore(const Entry& a, const Entry& b) {
  if (a.key.isEmpty() != b.key.isEmpty()) return b.key.isEmpty();
  return a.lastTime > b.lastTime;
}

void ConversationListModel::setPreview(const QString& key, const QString& text, qint64 time) {
  int idx = indexOfKey(key);
  if (idx < 0) return;
  Entry& e = entries_[static_cast<size_t>(idx)];
  if (e.preview == text && e.lastTime == time) return;
  e.preview = text;
  e.lastTime = time;
  emit dataChanged(index(idx), index(idx), {PreviewRole, LastTimeRole});

  const Entry moved = e;
  int target = 0;
  for (int i = 0; i < static_cast<int>(entries_.size()); ++i) {
    if (i != idx && !comesBefore(moved, entries_[static_cast<size_t>(i)])) ++target;
  }
  if (target == idx) return;
  // beginMoveRows cuenta el destino antes de quitar la fila de su sitio.
  beginMoveRows(QModelIndex(), idx, idx, QModelIndex(), target > idx ? target + 1 : target);
  entries_.erase(entries_.begin() + idx);
  entries_.insert(entries_.begin() + target, moved);
  endMoveRows();
}

QStringList ConversationListModel::peerKeys() const {
  QStringList keys;
  for (const Entry& e : entries_) {
    if (!e.isGroup) keys << e.key;
  }
  return keys;
}

void ConversationListModel::setAllPeersOffline() {
  for (const QString& key : peerKeys()) {
    if (!key.isEmpty()) setOnline(key, false);
  }
}

void ConversationListModel::removeGroupsExcept(const QSet<QString>& keys) {
  for (int i = static_cast<int>(entries_.size()) - 1; i >= 0; --i) {
    const Entry& e = entries_[static_cast<size_t>(i)];
    if (!e.isGroup || keys.contains(e.key)) continue;
    beginRemoveRows(QModelIndex(), i, i);
    entries_.erase(entries_.begin() + i);
    endRemoveRows();
  }
}

void ConversationListModel::clear() {
  if (entries_.empty()) return;
  beginResetModel();
  entries_.clear();
  endResetModel();
}

void ConversationListModel::setGroupInfo(const QString& key, const QString& admin,
                                         const QStringList& members) {
  int idx = indexOfKey(key);
  if (idx < 0) return;
  entries_[static_cast<size_t>(idx)].admin = admin;
  entries_[static_cast<size_t>(idx)].members = members;
}

void ConversationListModel::setAdmin(const QString& key, const QString& admin) {
  int idx = indexOfKey(key);
  if (idx < 0) return;
  entries_[static_cast<size_t>(idx)].admin = admin;
}

void ConversationListModel::addMember(const QString& key, const QString& username) {
  int idx = indexOfKey(key);
  if (idx < 0) return;
  QStringList& members = entries_[static_cast<size_t>(idx)].members;
  if (!members.contains(username)) members.push_back(username);
}

void ConversationListModel::removeMember(const QString& key, const QString& username) {
  int idx = indexOfKey(key);
  if (idx < 0) return;
  entries_[static_cast<size_t>(idx)].members.removeAll(username);
}

void ConversationListModel::removeEntry(const QString& key) {
  int idx = indexOfKey(key);
  if (idx < 0) return;
  beginRemoveRows(QModelIndex(), idx, idx);
  entries_.erase(entries_.begin() + idx);
  endRemoveRows();
}

QString ConversationListModel::adminOf(const QString& key) const {
  int idx = indexOfKey(key);
  if (idx < 0) return {};
  return entries_[static_cast<size_t>(idx)].admin;
}

QStringList ConversationListModel::membersOf(const QString& key) const {
  int idx = indexOfKey(key);
  if (idx < 0) return {};
  return entries_[static_cast<size_t>(idx)].members;
}

QString ConversationListModel::nameOf(const QString& key) const {
  int idx = indexOfKey(key);
  if (idx < 0) return key;
  return entries_[static_cast<size_t>(idx)].name;
}

bool ConversationListModel::isGroupChat(const QString& key) const {
  int idx = indexOfKey(key);
  if (idx < 0) return false;
  return entries_[static_cast<size_t>(idx)].isGroup;
}

}  // namespace templar::phone
