#include "ConversationList.hpp"

#include <QDateTime>
#include <QIcon>
#include <QPainter>

namespace templar::client {

namespace {
constexpr int kPadding = 10;
constexpr int kGlyphWidth = 22;

QFont sized(QFont font, int pixels, bool bold = false) {
  font.setPixelSize(pixels);
  font.setBold(bold);
  return font;
}

QString timeLabel(qint64 seconds) {
  if (seconds <= 0) return {};
  const QDateTime when = QDateTime::fromSecsSinceEpoch(seconds);
  return when.toString(when.date() == QDate::currentDate() ? "HH:mm" : "dd/MM/yy");
}
}  // namespace

bool ConversationItem::operator<(const QListWidgetItem& other) const {
  const bool system = data(KeyRole).toString().isEmpty();
  const bool otherSystem = other.data(KeyRole).toString().isEmpty();
  if (system != otherSystem) return system;
  return data(TimeRole).toLongLong() > other.data(TimeRole).toLongLong();
}

QSize ConversationDelegate::sizeHint(const QStyleOptionViewItem& option, const QModelIndex&) const {
  return {option.rect.width(), QFontMetrics(sized(option.font, theme_.uiSize())).height() +
                                   QFontMetrics(sized(option.font, theme_.smallSize())).height() +
                                   2 * kPadding};
}

void ConversationDelegate::paint(QPainter* painter, const QStyleOptionViewItem& option,
                                 const QModelIndex& index) const {
  painter->save();
  const QRect box = option.rect;
  QColor wash = theme_.accent;
  if (option.state & QStyle::State_Selected) {
    wash.setAlphaF(0.16f);
    painter->fillRect(box, wash);
    painter->fillRect(QRect(box.left(), box.top(), 3, box.height()), theme_.accent);
  } else if (option.state & QStyle::State_MouseOver) {
    wash.setAlphaF(0.07f);
    painter->fillRect(box, wash);
  }

  const int unread = index.data(ConversationItem::UnreadRole).toInt();
  const QFont nameFont = sized(option.font, theme_.uiSize(), unread > 0);
  const QFont smallFont = sized(option.font, theme_.smallSize());
  const int nameHeight = QFontMetrics(nameFont).height();
  QRect row = box.adjusted(kPadding, kPadding, -kPadding, 0);
  row.setHeight(nameHeight);

  const QRect glyphBox(row.left(), row.top(), kGlyphWidth - 8, nameHeight);
  const QString glyph = index.data(ConversationItem::GlyphRole).toString();
  if (glyph.isEmpty()) {
    index.data(Qt::DecorationRole).value<QIcon>().paint(painter, glyphBox, Qt::AlignCenter);
  } else {
    painter->setFont(nameFont);
    painter->setPen(theme_.systemMessage);
    painter->drawText(glyphBox, Qt::AlignCenter, glyph);
  }
  row.setLeft(row.left() + kGlyphWidth);

  // Lo de la derecha primero: el nombre y el mensaje se recortan a lo que quede.
  auto line = [&](QRect rect, const QString& left, const QFont& leftFont, const QColor& leftColor,
                  const QString& right, const QFont& rightFont, const QColor& rightColor) {
    if (!right.isEmpty()) {
      painter->setFont(rightFont);
      painter->setPen(rightColor);
      painter->drawText(rect, Qt::AlignRight | Qt::AlignVCenter, right);
      rect.setRight(rect.right() - QFontMetrics(rightFont).horizontalAdvance(right) - 8);
    }
    painter->setFont(leftFont);
    painter->setPen(leftColor);
    painter->drawText(rect, Qt::AlignLeft | Qt::AlignVCenter,
                      QFontMetrics(leftFont).elidedText(left, Qt::ElideRight, rect.width()));
  };
  line(row, index.data(ConversationItem::NameRole).toString(), nameFont, theme_.foreground,
       timeLabel(index.data(ConversationItem::TimeRole).toLongLong()), smallFont,
       unread > 0 ? theme_.accent : theme_.systemMessage);
  row.moveTop(row.bottom() + 1);
  row.setHeight(QFontMetrics(smallFont).height());
  line(row, index.data(ConversationItem::PreviewRole).toString(), smallFont, theme_.systemMessage,
       unread > 0 ? QString("[%1]").arg(unread) : QString(), sized(option.font, theme_.smallSize(), true),
       theme_.accent);
  painter->restore();
}

}  // namespace templar::client
