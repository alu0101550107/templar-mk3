#include "ChatView.hpp"

#include <QAbstractTextDocumentLayout>
#include <QDateTime>
#include <QMouseEvent>
#include <QPainter>
#include <QScrollBar>
#include <QTextBlock>
#include <QUrl>

#include "AttachmentLink.hpp"
#include "ChatText.hpp"
#include "MainWindow.hpp"

namespace templar::client {

namespace {
constexpr int kBarProperty = QTextFormat::UserProperty + 1;
constexpr int kIndent = 12;
constexpr int kQuoteMaxChars = 80;

// Un salto de linea dentro de un mensaje no abre un parrafo nuevo.
QString softBreaks(QString text) { return text.replace('\n', QChar::LineSeparator); }

QString truncatedForQuote(QString text) {
  text.replace('\n', ' ');
  return text.size() <= kQuoteMaxChars ? text : text.left(kQuoteMaxChars) + "…";
}

QString encoded(const QString& text) {
  return QString::fromLatin1(QUrl::toPercentEncoding(text));
}
}  // namespace

ChatView::ChatView(QWidget* parent) : QTextEdit(parent), scanlines_(":/scanlines.png") {
  setReadOnly(true);
  setFrameStyle(QFrame::NoFrame);
  setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
  viewport()->setAutoFillBackground(false);
  viewport()->setMouseTracking(true);  // para la mano sobre los enlaces
}

QTextCharFormat ChatView::format(const QColor& color, int pixelSize, bool bold) const {
  QTextCharFormat f;
  f.setForeground(color);
  f.setProperty(QTextFormat::FontPixelSize, pixelSize);
  f.setFontWeight(bold ? QFont::Bold : QFont::Normal);
  return f;
}

QTextCursor ChatView::beginBlock(int topMargin, const QColor& bar, Qt::Alignment align) {
  QTextBlockFormat f;
  f.setTopMargin(topMargin);
  f.setLeftMargin(align == Qt::AlignLeft ? kIndent : 0);
  f.setAlignment(align);
  if (bar.isValid()) f.setProperty(kBarProperty, bar);

  QTextCursor cursor(document());
  cursor.movePosition(QTextCursor::End);
  if (document()->isEmpty()) {
    cursor.setBlockFormat(f);
  } else {
    cursor.insertBlock(f, QTextCharFormat());
  }
  return cursor;
}

void ChatView::insertBody(QTextCursor& cursor, const QString& text, const QTextCharFormat& base) {
  qsizetype last = 0;
  for (auto it = urlPattern().globalMatch(text); it.hasNext();) {
    const QRegularExpressionMatch m = it.next();
    cursor.insertText(softBreaks(text.mid(last, m.capturedStart() - last)), base);
    QTextCharFormat link = base;
    link.setAnchor(true);
    link.setAnchorHref(m.captured());
    link.setFontUnderline(true);
    cursor.insertText(m.captured(), link);
    last = m.capturedEnd();
  }
  cursor.insertText(softBreaks(text.mid(last)), base);
}

bool ChatView::atEnd() const {
  return verticalScrollBar()->value() >= verticalScrollBar()->maximum() - 4;
}

void ChatView::scrollToEnd() { verticalScrollBar()->setValue(verticalScrollBar()->maximum()); }

void ChatView::appendDivider(const QString& text) {
  const bool follow = atEnd();
  QTextCursor cursor = beginBlock(14, QColor(), Qt::AlignHCenter);
  cursor.insertText("── " + text + " ──", format(theme_.systemMessage, theme_.smallSize()));
  if (follow) scrollToEnd();
}

void ChatView::appendLine(const ChatLine& line, bool showHeader) {
  // Quien esta leyendo mas arriba no quiere que un mensaje nuevo le baje.
  const bool follow = atEnd() || line.kind == LineKind::Own;
  const int small = theme_.smallSize();

  if (line.kind == LineKind::System) {
    QTextCursor cursor = beginBlock(6, QColor());
    QString prefix = "-- ";
    if (line.timestamp > 0) {
      prefix = QDateTime::fromSecsSinceEpoch(line.timestamp).toString("HH:mm") + " " + prefix;
    }
    insertBody(cursor, prefix + line.text, format(theme_.systemMessage, small));
    if (follow) scrollToEnd();
    return;
  }

  const QColor tint = line.kind == LineKind::Own ? theme_.ownMessage : theme_.peerMessage;
  QColor bar = tint;
  bar.setAlphaF(0.6f);
  int margin = 5;

  if (showHeader) {
    QTextCursor cursor = beginBlock(14, bar);
    cursor.insertText(line.who + ">", format(tint, small, /*bold=*/true));
    if (line.timestamp > 0) {
      cursor.insertText(
          "  " + QDateTime::fromSecsSinceEpoch(line.timestamp).toString("HH:mm"),
          format(theme_.systemMessage, small));
    }
    margin = 2;
  }
  if (!line.replyToText.isEmpty()) {
    QTextCursor cursor = beginBlock(margin, bar);
    cursor.insertText(softBreaks("│ " + line.replyToSender + "> " + line.replyToText),
                      format(theme_.systemMessage, small));
    margin = 2;
  }

  QTextCursor cursor = beginBlock(margin, bar);
  // El HTML guardado no se usa nunca tal cual: ver AttachmentLink.
  const auto attachment =
      line.rawHtml ? AttachmentLink::parse(line.text) : std::optional<AttachmentLink>();
  if (attachment) {
    QTextCharFormat link = format(tint, theme_.textSize, /*bold=*/true);
    link.setAnchor(true);
    link.setAnchorHref(attachment->kind == AttachmentLink::Kind::Download
                           ? "templar-download:" + attachment->target
                           : "templar-selffile:" + encoded(attachment->target));
    cursor.insertText("[ " + softBreaks(attachment->label) + " ]", link);
  } else {
    insertBody(cursor, line.text, format(tint, theme_.textSize));
    // Lleva la cita ya hecha (remitente + fragmento), no un identificador: ver
    // MainWindow::eventFilter.
    if (!line.rawHtml) {
      QColor dim = theme_.systemMessage;
      dim.setAlphaF(0.7f);
      QTextCharFormat reply = format(dim, small);
      cursor.insertText("  ", reply);
      reply.setAnchor(true);
      reply.setAnchorHref("templar-reply:" + encoded(line.who) + "|" +
                          encoded(truncatedForQuote(line.text)));
      cursor.insertText("↩", reply);
    }
  }
  if (follow) scrollToEnd();
}

void ChatView::paintEvent(QPaintEvent* event) {
  QTextEdit::paintEvent(event);

  QPainter painter(viewport());
  const int scroll = verticalScrollBar()->value();
  const int height = viewport()->height();
  for (QTextBlock block = cursorForPosition(QPoint(0, 0)).block(); block.isValid();
       block = block.next()) {
    const QRectF rect = document()->documentLayout()->blockBoundingRect(block);
    if (rect.top() - scroll > height) break;
    const QTextBlockFormat f = block.blockFormat();
    if (!f.hasProperty(kBarProperty)) continue;
    // El margen superior es parte del mensaje, salvo en la cabecera, que es lo
    // que separa un bloque del anterior.
    const qreal lead = f.topMargin() > 10 ? 0 : f.topMargin();
    painter.fillRect(QRectF(document()->documentMargin(), rect.top() - scroll - lead, 2,
                            rect.height() + lead),
                     f.colorProperty(kBarProperty));
  }

  // Ancladas al texto: al desplazar, Qt reaprovecha lo ya pintado.
  painter.setOpacity(0.22);
  painter.drawTiledPixmap(viewport()->rect(), scanlines_, QPointF(0, scroll % scanlines_.height()));
}

void ChatView::resizeEvent(QResizeEvent* event) {
  const bool follow = atEnd();
  QTextEdit::resizeEvent(event);
  if (follow) scrollToEnd();
}

void ChatView::mouseMoveEvent(QMouseEvent* event) {
  QTextEdit::mouseMoveEvent(event);
  viewport()->setCursor(anchorAt(event->pos()).isEmpty() ? Qt::IBeamCursor : Qt::PointingHandCursor);
}

}  // namespace templar::client
