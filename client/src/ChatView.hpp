#pragma once

#include <QPixmap>
#include <QTextCharFormat>
#include <QTextEdit>

#include "Theme.hpp"

namespace templar::client {

struct ChatLine;

// El historial, con el mismo aspecto que MessageDelegate.qml en el movil: una
// cabecera "nombre> hora" por bloque, el texto en el color de quien escribe,
// una linea a su izquierda y lineas de barrido por encima.
//
// Inserta texto con formato en vez de HTML: lo que escribe otra persona no
// llega nunca a interpretarse.
class ChatView : public QTextEdit {
  Q_OBJECT

 public:
  explicit ChatView(QWidget* parent = nullptr);

  void setTheme(const Theme& theme) { theme_ = theme; }
  void appendDivider(const QString& text);
  void appendLine(const ChatLine& line, bool showHeader);
  void scrollToEnd();

 protected:
  void paintEvent(QPaintEvent* event) override;
  void mouseMoveEvent(QMouseEvent* event) override;
  void resizeEvent(QResizeEvent* event) override;

 private:
  // Empieza un parrafo; bar invalido = sin linea a la izquierda.
  QTextCursor beginBlock(int topMargin, const QColor& bar, Qt::Alignment align = Qt::AlignLeft);
  QTextCharFormat format(const QColor& color, int pixelSize, bool bold = false) const;
  static void insertBody(QTextCursor& cursor, const QString& text, const QTextCharFormat& format);
  bool atEnd() const;

  Theme theme_ = Theme::defaults();
  QPixmap scanlines_;
};

}  // namespace templar::client
