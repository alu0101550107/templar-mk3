#pragma once

#include <QListWidgetItem>
#include <QStyledItemDelegate>

#include "Theme.hpp"

namespace templar::client {

// Una fila de la barra lateral. text(), font() e icon() siguen diciendo lo
// mismo que antes ("nombre (2)", negrita, punto de presencia); lo demas va en
// estos roles y lo pinta ConversationDelegate.
class ConversationItem : public QListWidgetItem {
 public:
  enum Role {
    KeyRole = Qt::UserRole,
    NameRole,
    PreviewRole,
    TimeRole,
    UnreadRole,
    GlyphRole,  // en vez del punto de presencia: "*" sistema, "~" notas, "#" grupo
  };

  explicit ConversationItem(const QString& name) : QListWidgetItem(name) {
    setData(NameRole, name);
  }

  // "Sistema" fija arriba; el resto, lo mas reciente primero.
  bool operator<(const QListWidgetItem& other) const override;
};

class ConversationDelegate : public QStyledItemDelegate {
 public:
  using QStyledItemDelegate::QStyledItemDelegate;

  void setTheme(const Theme& theme) { theme_ = theme; }
  QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override;
  void paint(QPainter* painter, const QStyleOptionViewItem& option,
             const QModelIndex& index) const override;

 private:
  Theme theme_ = Theme::defaults();
};

}  // namespace templar::client
