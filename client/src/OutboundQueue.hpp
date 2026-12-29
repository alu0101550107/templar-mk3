#pragma once

#include <QString>
#include <deque>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "CryptoEngine.hpp"
#include "templar/Protocol.hpp"

namespace templar::client {

class NetworkManager;

// Un mensaje (ya codificado con MessagePayload, sin cifrar) pendiente de salir.
struct OutboundMessage {
  std::string to;
  // Vacio para un mensaje 1-a-1; si no, este envio es la copia para `to` de un
  // mensaje de grupo.
  std::string groupId;
  Bytes uid;  // identifica el mensaje en todos los dispositivos
  Bytes payload;
  uint32_t onlyDevice = 0;  // 0 = todos los de `to`
  // Trafico interno: ni avisa en el movil del otro ni se menciona si falla.
  bool quiet = false;
  // Hay que ensenarlo en el chat propio cuando el servidor lo acepte.
  bool showWhenSent = false;
};

// Cola de salida comun al cliente de escritorio y al movil.
//
// Cada mensaje se cifra una vez por dispositivo del destinatario. No se da por
// enviado hasta que el servidor contesta: si la conexion se corta antes, se
// vuelve a mandar el mismo sobre, y el servidor descarta el repetido. De cada
// destinatario hay uno en camino a la vez, para que lleguen en orden; los de
// destinatarios distintos no se esperan entre si.
class OutboundQueue {
 public:
  enum class Failure {
    BadBundle,     // respuesta ilegible del servidor
    BadSignature,  // claves mal firmadas: posible intermediario
    ServerError,   // el servidor lo rechaza (detalle = motivo)
    TooLong,
    CryptoError,
  };

  OutboundQueue(NetworkManager& net, CryptoEngine& crypto) : net_(net), crypto_(crypto) {}

  std::function<void(const OutboundMessage&, int64_t sentAt)> onSent;
  std::function<void(const OutboundMessage&, Failure, const QString& detail)> onFailed;
  // Decide si la cuenta que firma los dispositivos de `user` es de fiar.
  std::function<bool(const std::string& user, const Bytes& accountPk)> trustAccount;
  // Hay que guardar esas sesiones ANTES de que salga nada cifrado con ellas:
  // si se perdiera el cambio, la misma clave cifraria dos mensajes.
  std::function<void(const std::vector<DeviceAddress>&)> saveSessions;

  void enqueue(OutboundMessage message);
  void handleBundle(const Bytes& payload);
  void handleBundleError(const Bytes& payload);
  void handleSendResult(const Bytes& payload);

  // Sin conexion: lo pendiente se conserva para resume().
  void pause();
  void resume();
  // Devuelve cuantos mensajes visibles se quedan sin enviar.
  int clear();

 private:
  struct Item {
    OutboundMessage message;
    Bytes messageId;
    Bytes frame;  // vacio mientras no este cifrado
    int staleRetries = 0;
  };
  struct Lane {
    std::deque<Item> items;
    bool waiting = false;  // por un bundle o por un SendResult
  };
  static constexpr int kMaxStaleRetries = 5;

  void pump(const std::string& to);
  void failFront(const std::string& to, Failure failure, const QString& detail);
  void finishFront(const std::string& to, int64_t sentAt);
  void requestBundle(const std::string& to, const std::vector<uint32_t>& devices);
  void sealAndSend(const std::string& to, Item& item, const std::vector<uint32_t>& devices);

  NetworkManager& net_;
  CryptoEngine& crypto_;
  std::map<std::string, Lane> lanes_;
  bool paused_ = true;
};

}  // namespace templar::client
