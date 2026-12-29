#include "Session.hpp"

#include <iostream>

#include "LogSafe.hpp"
#include "Router.hpp"

namespace templar::server {

using namespace templar::proto;
namespace asio = boost::asio;

Session::Session(SslStream socket, Router& router, std::string remoteAddress)
    : socket_(std::move(socket)),
      router_(router),
      remoteAddress_(std::move(remoteAddress)),
      preAuthTimer_(socket_.get_executor()) {
  parser_.setMaxFrameSize(kMaxFramePreAuth);
}

void Session::start() {
  preAuthTimer_.expires_after(kPreAuthTimeout);
  asio::co_spawn(socket_.get_executor(), [self = shared_from_this()] { return self->run(); },
                 asio::detached);
  asio::co_spawn(
      socket_.get_executor(), [self = shared_from_this()] { return self->watchPreAuthTimeout(); },
      asio::detached);
}

asio::awaitable<void> Session::watchPreAuthTimeout() {
  // Se sale con el plazo cumplido (hay que cerrar) o cancelado: por un
  // login/registro correcto o porque la sesion ya acabo. Si es un vigilante,
  // o espera a ser vinculado, cancelado significa que hay un plazo nuevo.
  for (;;) {
    boost::system::error_code ec;
    co_await preAuthTimer_.async_wait(asio::redirect_error(asio::use_awaitable, ec));
    if (!ec) break;
    if (closed_ || (!isWatching() && linkingUser_.empty())) co_return;
  }

  boost::system::error_code closeEc;
  socket_.lowest_layer().close(closeEc);
}

void Session::revoke() {
  revoked_ = true;
  asio::co_spawn(
      socket_.get_executor(),
      [self = shared_from_this()]() -> asio::awaitable<void> {
        asio::steady_timer grace(co_await asio::this_coro::executor, std::chrono::seconds(2));
        co_await grace.async_wait(asio::use_awaitable);
        boost::system::error_code ec;
        self->socket_.lowest_layer().close(ec);
      },
      asio::detached);
}

void Session::deliver(MsgType type, const Bytes& payload) {
  auto self = shared_from_this();
  auto frame = std::make_shared<Bytes>(encodeFrame(type, payload));

  asio::post(socket_.get_executor(), [self, frame] { self->enqueueFrame(frame); });
}

void Session::enqueueFrame(std::shared_ptr<Bytes> frame) {
  if (closed_) return;

  if (queuedBytes_ + frame->size() > kMaxQueuedBytes) {
    std::cerr << "[Sesion] '" << logSafe(username_)
              << "' no lee lo que se le envia, se cierra la conexion.\n";
    closed_ = true;
    // La cola no se vacia aqui: async_write puede estar usando el primer
    // elemento. Lo hace su completion handler, al que este close() despierta.
    boost::system::error_code ec;
    socket_.lowest_layer().close(ec);
    return;
  }

  bool writeInProgress = !writeQueue_.empty();
  queuedBytes_ += frame->size();
  writeQueue_.push_back(std::move(frame));
  // Si ya habia algo en la cola, esa escritura en curso continuara sola
  // (ver el completion handler de doWrite) hasta llegar a este frame.
  if (!writeInProgress) doWrite();
}

bool Session::sendBlob(std::string blobId, std::ifstream file) {
  if (downloads_.size() >= kMaxDownloads) return false;
  downloads_.push_back(Download{std::move(blobId), std::move(file)});
  pumpDownloads();
  return true;
}

// Cada fragmento se relee respetando el prefijo de longitud que escribio
// BlobStore::appendChunk -- NO en trozos de tamano fijo, porque cada
// fragmento es un "mensaje" independiente de crypto_secretstream en el
// cliente, y su pull() exige recibir exactamente los mismos limites que uso
// el push() original (ver el comentario de appendChunk).
void Session::pumpDownloads() {
  while (!closed_ && !downloads_.empty() && writeQueue_.size() < kDownloadWindow) {
    Download& d = downloads_.front();

    Bytes chunk;
    bool haveChunk = false;
    unsigned char lenBuf[4];
    if (d.file.read(reinterpret_cast<char*>(lenBuf), 4)) {
      uint32_t chunkLen = (uint32_t(lenBuf[0]) << 24) | (uint32_t(lenBuf[1]) << 16) |
                          (uint32_t(lenBuf[2]) << 8) | uint32_t(lenBuf[3]);
      if (chunkLen <= kMaxFrameSize) {
        chunk.resize(chunkLen);
        haveChunk = chunkLen == 0 ||
                    static_cast<bool>(d.file.read(reinterpret_cast<char*>(chunk.data()),
                                                  static_cast<std::streamsize>(chunkLen)));
      }
    }

    Writer w;
    w.str(d.blobId);
    if (haveChunk) {
      w.blob(chunk);
    } else {
      // Fin de archivo, o truncado a mitad de un fragmento: el cliente
      // distingue ambos casos porque solo el ultimo lleva TAG_FINAL.
      downloads_.pop_front();
    }
    enqueueFrame(std::make_shared<Bytes>(
        encodeFrame(haveChunk ? MsgType::BlobData : MsgType::BlobEnd, w.take())));
  }
}

void Session::doWrite() {
  auto self = shared_from_this();
  asio::async_write(
      socket_, asio::buffer(*writeQueue_.front()),
      [self](boost::system::error_code ec, size_t) {
        if (ec) {
          // El bucle de lectura (run()) descubrira el mismo fallo al
          // intentar leer y cerrara la sesion; no hace falta duplicarlo.
          self->closed_ = true;
          self->writeQueue_.clear();
          self->queuedBytes_ = 0;
          self->downloads_.clear();
          return;
        }
        self->queuedBytes_ -= self->writeQueue_.front()->size();
        self->writeQueue_.pop_front();
        if (!self->writeQueue_.empty()) {
          self->doWrite();
        }
        self->pumpDownloads();
      });
}

asio::awaitable<void> Session::run() {
  try {
    std::array<uint8_t, 4096> buf;
    for (;;) {
      size_t n = co_await socket_.async_read_some(asio::buffer(buf), asio::use_awaitable);
      parser_.feed(buf.data(), n);

      while (auto frame = parser_.next()) {
        router_.handleFrame(shared_from_this(), frame->type, frame->payload);
      }
    }
  } catch (const std::exception& e) {
    std::cerr << "[Sesion] Conexion cerrada ('" << (username_.empty() ? "sin login" : logSafe(username_))
              << "'): " << e.what() << "\n";
  }

  router_.onDisconnect(shared_from_this());
  closed_ = true;
  preAuthTimer_.cancel();

  // Cierre a nivel TCP directamente (sin el close_notify de TLS): esto es
  // una desconexion, no un cierre ordenado, y ya estamos en el manejador de
  // error del bucle de lectura -- intentar un shutdown TLS aqui solo
  // anadiria otra operacion asincrona que puede fallar igual.
  boost::system::error_code ec;
  socket_.lowest_layer().shutdown(asio::ip::tcp::socket::shutdown_both, ec);
  socket_.lowest_layer().close(ec);
}

}  // namespace templar::server
