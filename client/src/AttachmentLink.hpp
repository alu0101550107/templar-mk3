#pragma once

#include <QString>
#include <optional>
#include <string>

namespace templar::client {

// El unico HTML que llega a guardarse en el historial es el enlace a un
// adjunto. Como parte de lo que lleva dentro la manda otra persona, no se
// confia nunca en ese HTML al mostrarlo: se analiza con un patron estricto y,
// si no encaja, la linea se trata como texto normal. Cubre tambien los
// historiales guardados antes de validar el identificador al recibirlo.
struct AttachmentLink {
  enum class Kind { Download, SelfFile };
  Kind kind;
  QString target;  // id del blob, o ruta local ya decodificada
  QString label;   // texto plano, sin escapar

  QString toHtml() const;
  static std::optional<AttachmentLink> parse(const QString& html);
};

// Los identificadores que genera el servidor: 32 cifras hexadecimales.
bool isValidBlobId(const std::string& blobId);

}  // namespace templar::client
