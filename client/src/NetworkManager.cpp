#include "NetworkManager.hpp"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QHostAddress>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTextStream>

#ifdef Q_OS_LINUX
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#endif

namespace templar::client {

using namespace templar::proto;

namespace {
const QString kCaMarker = QStringLiteral("CA");
constexpr int kHandshakeTimeoutMs = 15000;

bool isLoopback(const QString& host) {
  return host.compare("localhost", Qt::CaseInsensitive) == 0 || QHostAddress(host).isLoopback();
}
}  // namespace

NetworkManager::NetworkManager(QObject* parent) : QObject(parent) {
  connect(&socket_, &QSslSocket::encrypted, this, &NetworkManager::onEncrypted);
  connect(&socket_, &QSslSocket::sslErrors, this, &NetworkManager::onSslErrors);
  connect(&socket_, &QSslSocket::disconnected, this, &NetworkManager::disconnected);
  connect(&socket_, &QSslSocket::readyRead, this, &NetworkManager::onReadyRead);
  connect(&socket_, &QAbstractSocket::errorOccurred, this, &NetworkManager::onSocketError);

  // Un servidor que acepta el TCP y no contesta dejaba "Conectando..." para
  // siempre.
  handshakeTimer_.setSingleShot(true);
  handshakeTimer_.setInterval(kHandshakeTimeoutMs);
  connect(&handshakeTimer_, &QTimer::timeout, this, [this] {
    abortSilently();
    emit connectionError(tr("El servidor no responde."));
  });
}

void NetworkManager::connectToServer(const QString& host, quint16 port) {
  pendingHost_ = host;
  pendingPort_ = port;
  abortSilently();
  // Medio frame de la conexion anterior desalinearia todo lo que llegue ahora.
  parser_ = FrameParser();
  handshakeTimer_.start();
  socket_.connectToHostEncrypted(host, port);
}

void NetworkManager::abortSilently() {
  // Sin senales: quien nunca llego a recibir connected() (o ya esta pidiendo
  // otra conexion) no debe recibir un disconnected().
  QSignalBlocker blocker(socket_);
  socket_.abort();
}

void NetworkManager::disconnectFromServer() {
  handshakeTimer_.stop();
  socket_.disconnectFromHost();
}

void NetworkManager::sendFrame(MsgType type, const Bytes& payload) {
  if (!socket_.isEncrypted()) return;
  Bytes frame = encodeFrame(type, payload);
  socket_.write(reinterpret_cast<const char*>(frame.data()), static_cast<qint64>(frame.size()));
}

void NetworkManager::onSslErrors(const QList<QSslError>& errors) {
  Q_UNUSED(errors);
  QSslCertificate cert = socket_.peerCertificate();
  // Autofirmado (sin ninguna CA detras) -- el caso de un servidor casero
  // sin dominio/Let's Encrypt. Aqui SI se ignoran los errores (nunca va a
  // haber una CA publica detras a proposito): la confianza real para este
  // caso se decide aparte, por huella, en onEncrypted() (TOFU). Un
  // certificado que SI viene de una CA reconocida (p.ej. Let's Encrypt)
  // pero tiene algun otro problema real (caducado, dominio que no
  // coincide, revocado...) ya NO se ignora -- antes esto se colaba
  // tambien sin querer al ignorar TODO incondicionalmente.
  if (cert.isNull() || !cert.isSelfSigned()) return;
  socket_.ignoreSslErrors();
}

void NetworkManager::onEncrypted() {
  handshakeTimer_.stop();
  QSslCertificate cert = socket_.peerCertificate();
  if (cert.isNull()) {
    emit connectionError("El servidor no presento ningun certificado TLS.");
    socket_.abort();
    return;
  }

  // Un certificado firmado por una CA reconocida (p.ej. Let's Encrypt) ya
  // paso la validacion de cadena de Qt antes de llegar aqui (ver
  // onSslErrors). No se fija su huella exacta: certbot genera un par de
  // claves nuevo en cada renovacion (cada ~60 dias) y eso dejaria fuera a
  // todos los clientes. Si se recuerda que ESTE host usa CA: sin ello, a
  // alguien en medio le bastaba presentar un certificado autofirmado para
  // que se aceptara como "primera vez" y recibir la contrasena.
  if (!cert.isSelfSigned()) {
    rememberCertificate(pendingHost_, pendingPort_, kCaMarker);
  } else {
    const QString fingerprint =
        QString::fromLatin1(cert.digest(QCryptographicHash::Sha256).toHex());
    const QString known = rememberedCertificate(pendingHost_, pendingPort_);
    if (known.isEmpty() && isLoopback(pendingHost_)) {
      // En la propia maquina no hay red en la que ponerse en medio.
      rememberCertificate(pendingHost_, pendingPort_, fingerprint);
    } else if (known != fingerprint) {
      const QString host = pendingHost_;
      const quint16 port = pendingPort_;
      abortSilently();
      emit certificateNeedsTrust(host, port, fingerprint, /*changed=*/!known.isEmpty());
      return;
    }
  }

  enableKeepAlive();
  emit connected();
}

void NetworkManager::trustCertificateAndReconnect(const QString& host, quint16 port,
                                                  const QString& fingerprint) {
  rememberCertificate(host, port, fingerprint);
  connectToServer(host, port);
}

void NetworkManager::enableKeepAlive() {
  // Sin esto, si el movil cambia de red o el router olvida la conexion, el
  // socket se queda "conectado" para siempre y los mensajes no llegan. Lo hace
  // el kernel, sin despertar a la app: a los 2 minutos de silencio pregunta, y
  // sin respuesta da la conexion por muerta en 1 minuto mas.
  socket_.setSocketOption(QAbstractSocket::KeepAliveOption, 1);
#ifdef Q_OS_LINUX  // tambien Android
  const int fd = static_cast<int>(socket_.socketDescriptor());
  const int idle = 120;
  const int interval = 20;
  const int count = 3;
  setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
  setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &interval, sizeof(interval));
  setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &count, sizeof(count));
  // Lo mismo para lo que ya se envio y nadie confirma.
  const unsigned int userTimeoutMs = 60000;
  setsockopt(fd, IPPROTO_TCP, TCP_USER_TIMEOUT, &userTimeoutMs, sizeof(userTimeoutMs));
#endif
}

QString NetworkManager::knownHostsFilePath() {
  QString dir = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
  QDir().mkpath(dir);
  return dir + "/known_hosts.txt";
}

QString NetworkManager::rememberedCertificate(const QString& host, quint16 port) {
  const QString key = host.toLower() + ":" + QString::number(port);
  QFile file(knownHostsFilePath());
  if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) return {};
  QTextStream in(&file);
  while (!in.atEnd()) {
    const QStringList parts = in.readLine().split(' ');
    if (parts.size() == 2 && parts[0].toLower() == key) return parts[1];
  }
  return {};
}

void NetworkManager::rememberCertificate(const QString& host, quint16 port, const QString& value) {
  if (rememberedCertificate(host, port) == value) return;
  const QString key = host.toLower() + ":" + QString::number(port);
  const QString path = knownHostsFilePath();

  QStringList lines;
  QFile readFile(path);
  if (readFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
    QTextStream in(&readFile);
    while (!in.atEnd()) {
      const QString line = in.readLine();
      const QStringList parts = line.split(' ');
      if (parts.size() == 2 && parts[0].toLower() != key) lines << line;
    }
    readFile.close();
  }
  lines << key + " " + value;

  // QSaveFile: un corte a medias no debe borrar lo que ya se recordaba.
  QSaveFile out(path);
  if (!out.open(QIODevice::WriteOnly | QIODevice::Text)) return;
  out.write((lines.join('\n') + "\n").toUtf8());
  out.commit();
}

void NetworkManager::onReadyRead() {
  QByteArray chunk = socket_.readAll();
  parser_.feed(reinterpret_cast<const uint8_t*>(chunk.constData()),
              static_cast<size_t>(chunk.size()));

  try {
    while (auto frame = parser_.next()) {
      emit frameReceived(frame->type, frame->payload);
    }
  } catch (const std::exception& e) {
    emit connectionError(QString::fromStdString(e.what()));
    socket_.disconnectFromHost();
  }
}

void NetworkManager::onSocketError(QAbstractSocket::SocketError) {
  handshakeTimer_.stop();
  emit connectionError(socket_.errorString());
}

}  // namespace templar::client
