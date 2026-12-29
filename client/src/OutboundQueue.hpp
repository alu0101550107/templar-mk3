#pragma once

#include <QString>
#include <deque>
#include <functional>
#include <string>

#include "templar/Wire.hpp"

namespace templar::client {

class CryptoEngine;
class NetworkManager;

// Un mensaje (ya codificado con MessagePayload, sin cifrar) pendiente de salir.
struct OutboundMessage {
  std::string peer;
  // Vacio para un mensaje 1-a-1; si no, este envio es la copia para `peer` de
  // un mensaje de grupo.
  std::string groupId;
  templar::proto::Bytes payload;
  // Que apuntar en el historial propio cuando salga (vacio = nada: en un
  // grupo la linea propia se apunta una sola vez al repartirlo).
  QString ownLineText;
  QString replyToSender;
  QString replyToText;
};

// Cola de salida comun al cliente de escritorio y al movil.
//
// Para escribir por primera vez a alguien hay que pedir antes su bundle de
// prekeys, y la respuesta del servidor no dice de quien es: solo puede haber
// UNA peticion en vuelo. Antes cada cliente guardaba un unico mensaje
// pendiente, y un segundo envio antes de que llegara la respuesta pisaba al
// primero, que se perdia sin aviso. Aqui esperan todos, en orden.
class OutboundQueue {
 public:
  enum class Failure {
    BadBundle,     // tamanos invalidos o respuesta ilegible
    BadSignature,  // firma invalida: posible intermediario
    ServerError,   // PrekeyBundleErr (detalle = motivo del servidor)
    CryptoError,
  };

  OutboundQueue(NetworkManager& net, CryptoEngine& crypto) : net_(net), crypto_(crypto) {}

  std::function<void(const OutboundMessage&)> onSent;
  std::function<void(const OutboundMessage&, Failure, const QString& detail)> onFailed;

  void enqueue(OutboundMessage message);
  // Respuestas del servidor a FetchPrekeyBundle.
  void handleBundle(const templar::proto::Bytes& payload);
  void handleBundleError(const QString& reason);

  // La conexion se corto: la peticion en vuelo ya no va a tener respuesta. Lo
  // que esperaba se conserva para resume().
  void pause();
  void resume();
  void clear();

 private:
  void pump();
  void sendCiphertext(const OutboundMessage& message, bool isFirst,
                      const templar::proto::Bytes& identityPk,
                      const templar::proto::Bytes& ephemeralPk,
                      const templar::proto::Bytes& ciphertext,
                      const templar::proto::Bytes& oneTimePrekeyPub);

  NetworkManager& net_;
  CryptoEngine& crypto_;
  std::deque<OutboundMessage> queue_;
  bool fetchInFlight_ = false;
  bool paused_ = false;
};

}  // namespace templar::client
