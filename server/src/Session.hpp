#pragma once

#include <boost/asio.hpp>
#include <boost/asio/ssl.hpp>

#include <chrono>
#include <deque>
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

  void setUsername(std::string username) {
    username_ = std::move(username);
    // Login/registro exitosos son las dos unicas llamadas a esto -- cancela
    // el vigilante de kPreAuthTimeout (ver watchPreAuthTimeout), que ya no
    // hace falta una vez la sesion esta autenticada.
    preAuthTimer_.cancel();
  }
  const std::string& username() const { return username_; }
  bool isLoggedIn() const { return !username_.empty(); }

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
  // real). Se cancela en cuanto setUsername() confirma un login/registro
  // exitoso; si expira antes de eso, cierra el socket a bajo nivel -- el
  // async_read_some bloqueado en run() falla solo y la limpieza normal
  // (onDisconnect, etc.) se dispara igual que cualquier desconexion.
  static constexpr std::chrono::seconds kPreAuthTimeout{20};
  boost::asio::awaitable<void> watchPreAuthTimeout();

  // Arranca el siguiente envio de la cola si no hay ya uno en curso. Boost.Asio
  // prohibe tener mas de un async_write() en vuelo a la vez sobre el mismo
  // socket -- si deliver() llamara a async_write() directamente cada vez,
  // una rafaga de mensajes seguidos (p.ej. los bloques de un archivo grande)
  // podria solapar dos escrituras y corromper el framing en el receptor.
  // Solo se llama desde el strand del socket, nunca hace falta un mutex.
  void doWrite();

  SslStream socket_;
  Router& router_;
  templar::proto::FrameParser parser_;
  std::string username_;
  std::string remoteAddress_;
  std::deque<std::shared_ptr<templar::proto::Bytes>> writeQueue_;
  boost::asio::steady_timer preAuthTimer_;
};

}  // namespace templar::server
