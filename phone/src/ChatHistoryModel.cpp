#include "ChatHistoryModel.hpp"

#include <QDateTime>
#include <QLocale>
#include <QRegularExpression>

#include "AttachmentLink.hpp"
#include "Language.hpp"

namespace templar::phone {

namespace {
constexpr qint64 kSameBlockSeconds = 5 * 60;

// StyledText junta los espacios seguidos, como HTML.
QString styledFragment(const QString& plain) {
  QString out = plain.toHtmlEscaped();
  out.replace("  ", " &nbsp;");
  out.replace("\n", "<br>");
  return out;
}

// Solo http(s) escrito tal cual: lo que se ve es exactamente lo que se abre.
const QRegularExpression& urlPattern() {
  static const QRegularExpression url("https?://[^\\s<>\"']*[^\\s<>\"'.,;:!?)\\]]",
                                      QRegularExpression::CaseInsensitiveOption);
  return url;
}

QString styledBody(const QString& text) {
  QString out;
  qsizetype last = 0;
  for (auto it = urlPattern().globalMatch(text); it.hasNext();) {
    const QRegularExpressionMatch m = it.next();
    out += styledFragment(text.mid(last, m.capturedStart() - last));
    const QString escaped = m.captured().toHtmlEscaped();
    out += "<a href=\"" + escaped + "\">" + escaped + "</a>";
    last = m.capturedEnd();
  }
  return out + styledFragment(text.mid(last));
}

bool continuesBlock(const ChatLine& previous, const ChatLine& line) {
  return line.kind != 0 && previous.kind == line.kind && previous.who == line.who &&
         line.timestamp - previous.timestamp < kSameBlockSeconds &&
         line.timestamp >= previous.timestamp &&
         QDateTime::fromSecsSinceEpoch(previous.timestamp).date() ==
             QDateTime::fromSecsSinceEpoch(line.timestamp).date();
}
}  // namespace

ChatHistoryModel::ChatHistoryModel(QObject* parent) : QAbstractListModel(parent) {}

int ChatHistoryModel::rowCount(const QModelIndex& parent) const {
  if (parent.isValid()) return 0;
  return static_cast<int>(lines_.size());
}

QVariant ChatHistoryModel::data(const QModelIndex& index, int role) const {
  if (!index.isValid() || index.row() < 0 || index.row() >= static_cast<int>(lines_.size())) {
    return {};
  }
  const ChatLine& line = lines_[static_cast<size_t>(index.row())];
  switch (role) {
    case BodyRole:
      return styledBody(line.text);
    case LinkKindRole:
    case LinkTargetRole:
    case LinkLabelRole: {
      if (!line.rawHtml) return QString();
      const auto link = templar::client::AttachmentLink::parse(line.text);
      if (!link) return QString();
      if (role == LinkTargetRole) return link->target;
      if (role == LinkLabelRole) return link->label;
      return link->kind == templar::client::AttachmentLink::Kind::Download ? QString("download")
                                                                           : QString("selffile");
    }
    case ShowHeaderRole:
      return index.row() == 0 ||
             !continuesBlock(lines_[static_cast<size_t>(index.row() - 1)], line);
    case KindRole:
      return line.kind;
    case WhoRole:
      return line.who;
    case TextRole:
      return line.text;
    case TimestampRole:
      return line.timestamp;
    case RawHtmlRole:
      return line.rawHtml;
    case ReplyToSenderRole:
      return line.replyToSender;
    case ReplyToTextRole:
      return line.replyToText;
    case DateSectionRole: {
      if (line.timestamp <= 0) return QString();
      QDate date = QDateTime::fromSecsSinceEpoch(line.timestamp).date();
      QLocale locale = templar::languageLocale(templar::currentLanguage());
      return locale.toString(date, locale.dateFormat(QLocale::LongFormat));
    }
    default:
      return {};
  }
}

QHash<int, QByteArray> ChatHistoryModel::roleNames() const {
  return {
      {KindRole, "kind"},
      {WhoRole, "who"},
      {TextRole, "text"},
      {TimestampRole, "timestamp"},
      {RawHtmlRole, "rawHtml"},
      {DateSectionRole, "dateSection"},
      {ReplyToSenderRole, "replyToSender"},
      {ReplyToTextRole, "replyToText"},
      {BodyRole, "body"},
      {LinkKindRole, "linkKind"},
      {LinkTargetRole, "linkTarget"},
      {LinkLabelRole, "linkLabel"},
      {ShowHeaderRole, "showHeader"},
  };
}

void ChatHistoryModel::setLines(const std::vector<ChatLine>& lines) {
  beginResetModel();
  lines_ = lines;
  endResetModel();
}

void ChatHistoryModel::append(const ChatLine& line) {
  int row = static_cast<int>(lines_.size());
  beginInsertRows(QModelIndex(), row, row);
  lines_.push_back(line);
  endInsertRows();
}

QStringList ChatHistoryModel::urlsIn(const QString& text) {
  QStringList out;
  for (auto it = urlPattern().globalMatch(text); it.hasNext();) out << it.next().captured();
  return out;
}

QVariantList ChatHistoryModel::findMatches(const QString& query) const {
  QVariantList result;
  if (query.isEmpty()) return result;
  for (int i = 0; i < static_cast<int>(lines_.size()); ++i) {
    if (lines_[static_cast<size_t>(i)].text.contains(query, Qt::CaseInsensitive)) result.append(i);
  }
  return result;
}

}  // namespace templar::phone
