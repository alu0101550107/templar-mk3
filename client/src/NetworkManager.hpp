#pragma once

#include <QObject>
#include <QSslCertificate>
#include <QSslSocket>
#include <QTimer>

#include "templar/Protocol.hpp"

namespace templar::client {

// Envuelve QSslSocket con el framing TLV de templar::proto. La conexion
// siempre va cifrada con TLS. Si el certificado del servidor es autofirmado
// (servidor casero sin CA publica detras), la confianza se decide por TOFU
// (trust-on-first-use, el mismo criterio que known_hosts de SSH): la
// primera vez que se habla con un host:puerto se le ensena la huella al
// usuario y, si la acepta, se recuerda; si en una conexion futura el
// certificado cambiase sin avisar, se vuelve a preguntar con un aviso fuerte
// (ver certificateNeedsTrust). Nunca se envia nada antes de decidir. Si el
// certificado viene de una CA reconocida (p.ej. Let's Encrypt), TOFU NO se
// aplica -- ver el comentario de onEncrypted() en el .cpp para el porque.
class NetworkManager : public QObject {
  Q_OBJECT

 public:
  explicit NetworkManager(QObject* parent = nullptr);

  void connectToServer(const QString& host, quint16 port);
  void disconnectFromServer();
  // Corta en seco (sin despedida TLS), para una conexion que ya no responde.
  void dropConnection() { socket_.abort(); }
  // Bytes aceptados por sendFrame que aun no han salido.
  qint64 bytesToWrite() const { return socket_.bytesToWrite() + socket_.encryptedBytesToWrite(); }
  void sendFrame(templar::proto::MsgType type, const templar::proto::Bytes& payload);

  // El usuario acepto la huella de certificateNeedsTrust: se recuerda y se
  // vuelve a conectar al mismo sitio.
  void trustCertificateAndReconnect(const QString& host, quint16 port, const QString& fingerprint);

  // Huella (hexadecimal) del certificado autofirmado en el que se confia, "CA"
  // si lo avala una autoridad, o vacio si no se conoce ese servidor.
  static QString rememberedCertificate(const QString& host, quint16 port);

 signals:
  // Solo se emite tras completarse el handshake TLS Y pasar la comprobacion
  // TOFU -- a diferencia de QTcpSocket::connected, que solo confirma que el
  // TCP crudo conecto (sin ninguna garantia de que sea de verdad el servidor
  // esperado).
  void connected();
  void disconnected();
  void connectionError(QString message);
  // El servidor presento un certificado autofirmado que no conocemos
  // (changed = false) o que no coincide con lo que recordamos (changed = true).
  // La conexion ya esta cerrada: no se deja abierta mientras el usuario lee,
  // el servidor la cortaria por no haber iniciado sesion.
  void certificateNeedsTrust(QString host, quint16 port, QString fingerprint, bool changed);
  void frameReceived(templar::proto::MsgType type, templar::proto::Bytes payload);

 private slots:
  void onEncrypted();
  void onSslErrors(const QList<QSslError>& errors);
  void onReadyRead();
  void onSocketError(QAbstractSocket::SocketError error);

 private:
  // Lo que se recuerda de cada host:puerto: la huella de su certificado
  // autofirmado, o kCaMarker si se presento con uno de una CA reconocida.
  static void rememberCertificate(const QString& host, quint16 port, const QString& value);
  static QString knownHostsFilePath();
  void enableKeepAlive();
  void abortSilently();

  QSslSocket socket_;
  templar::proto::FrameParser parser_;
  QString pendingHost_;
  quint16 pendingPort_ = 0;
  QTimer handshakeTimer_;
};

}  // namespace templar::client
