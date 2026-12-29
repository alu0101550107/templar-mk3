#pragma once

#include <QDateTime>
#include <QRegularExpression>

namespace templar::client {

// Lo que los dos clientes tienen que decidir igual al pintar un chat.

// Solo http(s) escrito tal cual: lo que se ve es exactamente lo que se abre.
inline const QRegularExpression& urlPattern() {
  static const QRegularExpression url("https?://[^\\s<>\"']*[^\\s<>\"'.,;:!?)\\]]",
                                      QRegularExpression::CaseInsensitiveOption);
  return url;
}

// ¿Va `line` bajo la misma cabecera "nombre> hora" que la anterior?
template <typename Line>
bool continuesBlock(const Line& previous, const Line& line) {
  constexpr qint64 kSameBlockSeconds = 5 * 60;
  return static_cast<int>(line.kind) != 0 && previous.kind == line.kind &&
         previous.who == line.who && line.timestamp >= previous.timestamp &&
         line.timestamp - previous.timestamp < kSameBlockSeconds &&
         QDateTime::fromSecsSinceEpoch(previous.timestamp).date() ==
             QDateTime::fromSecsSinceEpoch(line.timestamp).date();
}

}  // namespace templar::client
