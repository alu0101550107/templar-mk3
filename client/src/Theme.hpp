#pragma once

#include <QColor>
#include <QString>

class QSettings;

namespace templar::client {

// Paleta y tipografia configurables desde Ajustes. Es una preferencia del
// dispositivo (no de la cuenta) -- se guarda con QSettings, sin cifrar,
// separada de LocalStore (que sí guarda material sensible).
struct Theme {
  QColor background;
  QColor foreground;
  QColor accent;
  QColor ownMessage;
  QColor peerMessage;
  QColor systemMessage;
  QString fontFamily;
  // En pixeles. Solo lo usa el escritorio: el movil tiene el suyo aparte.
  int textSize = 15;

  static constexpr int kMinTextSize = 12;
  static constexpr int kMaxTextSize = 24;
  // Botones y listas no crecen mas alla de lo que cabe; el texto del chat si.
  int uiSize() const { return textSize < 18 ? textSize : 18; }
  int smallSize() const { return uiSize() > 14 ? uiSize() - 3 : 11; }

  static Theme defaults();

  static Theme load();  // de QSettings; si no hay nada guardado, devuelve defaults()
  void save() const;    // a QSettings

  // Genera la hoja de estilos QSS completa para aplicar a la ventana.
  QString toQss() const;
};

}  // namespace templar::client
