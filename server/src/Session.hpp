#pragma once

#include <boost/asio.hpp>
#include <boost/asio/ssl.hpp>

#include <atomic>
#include <chrono>
#include <deque>
#include <fstream>
#include <memory>
#include <string>

#include "templar/Protocol.hpp"

namespace templar::server {

class Router;

// Una conexión TLS con un cliente (el handshake ya se completo en
// handleConnection(), antes de construir el Session). El socket se crea sobre un
// boost::asio::strand propio (asignado en el accept), así que todas las
// lecturas/escrituras de esta sesión quedan serializadas automáticamente sin
// necesidad de mutex, incluso si el io_context corre en un pool de hilos.
class Session : public std::enable_shared_from_this<Session> {
 public:
  using SslStream = boost::asio::ssl::stream<boost::asio::ip::tcp::socket>;

  Session(SslStream socket, Router& router, std::string remoteAddress);

  void start();

  // Empuja un frame a este cliente. Seguro de llamar desde cualquier hilo:
  // internamente se postea al strand del socket.
  void deliver(templar::proto::MsgType type, const templar::proto::Bytes& payload);

  // Envia un blob ya abierto fragmento a fragmento (BlobData... BlobEnd),
  // leyendo del disco solo a medida que el cliente va recibiendo: nunca hay
  // mas de kDownloadWindow fragmentos en memoria. Solo desde el strand de la
  // sesion (es decir, desde Router::handleFrame). Devuelve false si esta
  // sesion ya tiene demasiadas descargas en curso.
  bool sendBlob(std::string blobId, std::ifstream file);

  void setLoggedIn(std::string username, uint32_t deviceId) {
    username_ = std::move(username);
    deviceId_ = deviceId;
    linkingUser_.clear();
    parser_.setMaxFrameSize(kMaxFrameLoggedIn);
    // Cancela el vigilante de kPreAuthTimeout (ver watchPreAuthTimeout), que
    // ya no hace falta una vez la sesion esta autenticada.
    preAuthTimer_.cancel();
  }
  const std::string& username() const { return username_; }
  uint32_t deviceId() const { return deviceId_; }
  bool isLoggedIn() const { return !username_.empty() && !revoked_; }

  // El dispositivo se ha quitado de la cuenta: deja de poder hacer nada ya, y
  // la conexion se cierra en cuanto le ha dado tiempo a leer el motivo. Seguro
  // desde cualquier hilo.
  void revoke();

  // Contrasena correcta pero dispositivo sin vincular: puede quedarse un rato
  // esperando a que lo aprueben desde otro.
  void setLinking(std::string username) {
    linkingUser_ = std::move(username);
    preAuthTimer_.expires_after(kLinkTimeout);
  }
  const std::string& linkingUser() const { return linkingUser_; }

  // Conexion de un vigilante (MsgType::Watch): solo recibe WatchEvent. No
  // cuenta como login, asi que el resto de operaciones la siguen rechazando.
  void setWatching(std::string username) {
    watchedUser_ = std::move(username);
    touchWatch();
  }
  const std::string& watchedUser() const { return watchedUser_; }
  bool isWatching() const { return !watchedUser_.empty(); }
  // Ha dado senales de vida: vuelve a empezar kWatchIdleTimeout.
  void touchWatch() { preAuthTimer_.expires_after(kWatchIdleTimeout); }

  // Direccion IP del peer, leida en listener() al aceptar -- se usa para el
  // limite de intentos de login y para devolver la plaza en el recuento de
  // conexiones por IP. No se vuelve a leer del socket a proposito: si el
  // peer ya hubiera cerrado fallaria, y se liberaria la plaza de otra clave.
  const std::string& remoteAddress() const { return remoteAddress_; }

 private:
  boost::asio::awaitable<void> run();

  // Una conexion que completa el handshake TLS pero nunca manda Login ni
  // Register ocuparia un socket/Session indefinidamente si no fuera por
  // esto -- deliberadamente NO es un timeout de inactividad general (una
  // sesion ya logueada puede estar en silencio horas de forma legitima,
  // solo recibiendo mensajes push; cortarla rompera la entrega en tiempo
  // real). Se cancela en cuanto setLoggedIn() confirma un login/registro
  // exitoso; si expira antes de eso, cierra el socket a bajo nivel -- el
  // async_read_some bloqueado en run() falla solo y la limpieza normal
  // (onDisconnect, etc.) se dispara igual que cualquier desconexion.
  static constexpr std::chrono::seconds kPreAuthTimeout{20};
  boost::asio::awaitable<void> watchPreAuthTimeout();

  // Los moviles cambian de red sin despedirse: sin esto, cada cambio dejaria
  // una conexion muerta. El vigilante manda un Ping cada pocos minutos.
  static constexpr std::chrono::minutes kWatchIdleTimeout{40};
  static constexpr std::chrono::minutes kLinkTimeout{10};

  // Arranca el siguiente envio de la cola si no hay ya uno en curso. Boost.Asio
  // prohibe tener mas de un async_write() en vuelo a la vez sobre el mismo
  // socket -- si deliver() llamara a async_write() directamente cada vez,
  // una rafaga de mensajes seguidos (p.ej. los bloques de un archivo grande)
  // podria solapar dos escrituras y corromper el framing en el receptor.
  // Solo se llama desde el strand del socket, nunca hace falta un mutex.
  void doWrite();

  // Encola un frame ya montado (solo desde el strand) y corta la conexion si
  // el cliente acumula demasiado sin leer.
  void enqueueFrame(std::shared_ptr<templar::proto::Bytes> frame);
  // Rellena la cola con fragmentos de la descarga en curso, si hay hueco.
  void pumpDownloads();

  // Antes del login solo son legitimos Register/Login, de unos cientos de
  // bytes: sin un tope propio, cada conexion anonima podia hacer que se le
  // reservaran 16 MB. Despues, lo mayor es un mensaje para el maximo de
  // dispositivos (kMaxDevicesPerUser * kMaxCiphertextBytes) mas cabeceras.
  static constexpr uint32_t kMaxFramePreAuth = 64 * 1024;
  static constexpr uint32_t kMaxFrameLoggedIn = 3 * 1024 * 1024;
  // Bytes pendientes de enviar a un cliente que no lee. Por encima de lo que
  // puede ocupar un buzon entero (Database::kMaxPendingMailboxBytes).
  static constexpr size_t kMaxQueuedBytes = 24 * 1024 * 1024;
  static constexpr size_t kDownloadWindow = 4;
  static constexpr size_t kMaxDownloads = 4;

  struct Download {
    std::string blobId;
    std::ifstream file;
  };

  SslStream socket_;
  Router& router_;
  templar::proto::FrameParser parser_;
  std::string username_;
  uint32_t deviceId_ = 0;
  std::atomic<bool> revoked_ = false;
  std::string linkingUser_;
  std::string watchedUser_;
  std::string remoteAddress_;
  std::deque<std::shared_ptr<templar::proto::Bytes>> writeQueue_;
  size_t queuedBytes_ = 0;
  bool closed_ = false;  // no encolar nada mas: la conexion ya se esta cerrando
  std::deque<Download> downloads_;
  boost::asio::steady_timer preAuthTimer_;
};

}  // namespace templar::server
