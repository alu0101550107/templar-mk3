#include "ClientController.hpp"

#include <sodium.h>

#include <QBuffer>
#include <QClipboard>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImageReader>
#include <QLocale>
#include <QNetworkInformation>
#include <QPainter>
#include <QSettings>
#include <QStandardPaths>
#include <QUrl>

#ifdef Q_OS_ANDROID
#include <QJniEnvironment>
#include <QJniObject>
#include <QtCore/qcoreapplication_platform.h>
#endif

#include "AttachmentLink.hpp"
#include "DebugLog.hpp"
#include "Language.hpp"
#include "templar/Wire.hpp"
#include "templar/crypto/Identity.hpp"

namespace templar::phone {

using namespace templar::proto;
using templar::client::AttachmentRecord;
using templar::client::DecodedPayload;
using templar::client::LocalStore;
using templar::client::MessagePayload;
using templar::client::OutboundMessage;
using templar::client::OutboundQueue;
using templar::client::PayloadKind;
using templar::client::PersistedIdentity;
using templar::client::UnlockResult;

namespace {
// Mismos umbrales que kOneTimePrekeyLowWatermark/kOneTimePrekeyTarget en
// MainWindow.hpp del escritorio.
constexpr size_t kOneTimePrekeyLowWatermark = 5;
constexpr size_t kOneTimePrekeyTarget = 20;

// Mismos limites que kMaxFileSize/kFileChunkSize en MainWindow.hpp del
// escritorio -- ver el comentario de OutgoingTransfer en el .hpp.
constexpr quint64 kMaxFileSize = 200ull * 1024 * 1024;
constexpr qint64 kFileChunkSize = 64 * 1024;
// Lo que se deja acumular sin salir: sin tope, un archivo de 200 MB por datos
// moviles acababa entero en memoria.
constexpr qint64 kMaxPendingUploadBytes = 2 * 1024 * 1024;

// Espera antes de cada intento de reconexion; el ultimo valor se repite.
constexpr int kReconnectDelaysMs[] = {1000, 2000, 5000, 10000, 30000, 60000};
// Lo que se espera la respuesta a una comprobacion de conexion viva.
constexpr int kProbeTimeoutMs = 8000;

// Mismo truco que onFileMetaReceived en el escritorio: si el nombre ya
// existe en el destino, se le anade " (1)", " (2)", etc. antes de la
// extension en vez de sobrescribir.
QString uniqueDownloadPath(const QString& dir, const QString& filename) {
  QString candidate = dir + "/" + filename;
  if (!QFile::exists(candidate)) return candidate;

  QFileInfo info(filename);
  QString base = info.completeBaseName();
  QString ext = info.suffix();
  for (int i = 1;; ++i) {
    QString altName = ext.isEmpty() ? QString("%1 (%2)").arg(base).arg(i)
                                    : QString("%1 (%2).%3").arg(base).arg(i).arg(ext);
    QString altPath = dir + "/" + altName;
    if (!QFile::exists(altPath)) return altPath;
  }
}

// Decide si un archivo descargado va a la coleccion de imagenes de
// MediaStore (Galeria) o a la de Descargas -- ver openMediaStoreFd. Basta
// con la extension: no hace falta abrir el archivo ni fiarse de nada que
// mande el otro lado mas alla de eso.
bool isVideoFilename(const QString& filename) {
  static const QSet<QString> extensions{"mp4", "mkv", "webm", "mov", "avi", "3gp", "m4v"};
  return extensions.contains(QFileInfo(filename).suffix().toLower());
}

Bytes makeThumbnail(QIODevice* source) {
  constexpr int kSide = 256;
  QImageReader reader(source);
  reader.setAutoTransform(true);  // las fotos del movil vienen giradas por EXIF
  const QSize full = reader.size();
  if (full.isValid()) {
    // Lado corto a kSide: se ensena recortada en cuadrado.
    reader.setScaledSize(full.scaled(kSide, kSide, Qt::KeepAspectRatioByExpanding)
                             .boundedTo({kSide * 4, kSide * 4}));
  }
  QImage image = reader.read();
  if (image.isNull()) return {};
  // JPEG no tiene transparencia; sin esto lo transparente sale con basura.
  if (image.hasAlphaChannel()) {
    QImage flat(image.size(), QImage::Format_RGB32);
    flat.fill(Qt::black);
    QPainter(&flat).drawImage(0, 0, image);
    image = flat;
  }
  QByteArray jpeg;
  QBuffer buffer(&jpeg);
  if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "JPEG", 75)) return {};
  return Bytes(jpeg.begin(), jpeg.end());
}

bool isImageFilename(const QString& filename) {
  const QString ext = QFileInfo(filename).suffix().toLower();
  return ext == "jpg" || ext == "jpeg" || ext == "png" || ext == "gif" || ext == "webp" ||
         ext == "bmp" || ext == "heic" || ext == "heif";
}

#ifdef Q_OS_ANDROID
constexpr char kNotificationHelper[] = "com/templar/phone/NotificationHelper";
constexpr char kWatchConfig[] = "com/templar/phone/WatchConfig";

QJniObject androidContext() { return QNativeInterface::QAndroidApplication::context(); }

Bytes toBytes(const QJniObject& array) {
  if (!array.isValid()) return {};
  QJniEnvironment env;
  const auto jarray = array.object<jbyteArray>();
  Bytes out(static_cast<size_t>(env->GetArrayLength(jarray)));
  env->GetByteArrayRegion(jarray, 0, static_cast<jsize>(out.size()),
                          reinterpret_cast<jbyte*>(out.data()));
  return out;
}
#endif
}  // namespace

ClientController* ClientController::instance_ = nullptr;

ClientController::ClientController(QObject* parent) : QObject(parent) {
  instance_ = this;

  // Se registra ya desde el arranque (no hace falta esperar al login) --
  // igual que "Sistema" en el escritorio, para que los mensajes de antes
  // de iniciar sesion (p.ej. errores de conexion) tengan donde aparecer.
  conversations_.upsert(QString::fromLatin1(kSystemKey), tr("Sistema"), false);
  // "Sistema" no es un peer de verdad, no tiene un estado online/offline
  // que mostrar -- a diferencia del escritorio (que directamente no le
  // pone icono, ver MainWindow::ensureConversationListed), aqui el punto
  // de presencia se dibuja para toda entrada que no sea grupo (ver
  // ChatListPage.qml), asi que lo mas simple es dejarlo fijo "en linea"
  // en vez de tocar tambien el QML para ocultarlo.
  conversations_.setOnline(QString::fromLatin1(kSystemKey), true);

  connect(&net_, &templar::client::NetworkManager::connected, this,
         &ClientController::onNetConnected);
  connect(&net_, &templar::client::NetworkManager::disconnected, this,
         &ClientController::onNetDisconnected);
  connect(&net_, &templar::client::NetworkManager::connectionError, this,
         &ClientController::onNetError);
  connect(&net_, &templar::client::NetworkManager::frameReceived, this,
         &ClientController::onFrameReceived);

  connect(&net_, &templar::client::NetworkManager::certificateNeedsTrust, this,
          &ClientController::onCertificateNeedsTrust);

  outbox_.onSent = [this](const OutboundMessage& m) {
    if (!m.ownLineText.isEmpty()) {
      logChat(m.peer, /*Own=*/1, username(), m.ownLineText, /*rawHtml=*/false,
              /*persistText=*/QString(), /*timestamp=*/0, m.replyToSender, m.replyToText);
    }
    trySaveSession(m.peer);
  };
  outbox_.onFailed = [this](const OutboundMessage& m, OutboundQueue::Failure failure,
                            const QString& detail) {
    const QString peer = QString::fromStdString(m.peer);
    switch (failure) {
      case OutboundQueue::Failure::BadSignature:
        setErrorText(tr("El bundle de '%1' tiene una firma invalida -- posible "
                        "intermediario. Mensaje NO enviado.")
                         .arg(peer));
        break;
      case OutboundQueue::Failure::BadBundle:
        setErrorText(tr("Bundle de prekeys con tamano invalido, se descarta."));
        break;
      case OutboundQueue::Failure::ServerError:
        setErrorText(tr("No se pudo iniciar conversacion: %1").arg(detail));
        break;
      case OutboundQueue::Failure::CryptoError:
        setErrorText(tr("No se pudo cifrar un mensaje para '%1': %2").arg(peer, detail));
        break;
    }
  };

  reconnectTimer_.setSingleShot(true);
  connect(&reconnectTimer_, &QTimer::timeout, this, &ClientController::reconnectNow);
  probeTimer_.setSingleShot(true);
  probeTimer_.setInterval(kProbeTimeoutMs);
  connect(&probeTimer_, &QTimer::timeout, this, [this] {
    net_.dropConnection();
    beginReconnect();
  });

  // Al volver la red o cambiar de wifi a datos, no esperar al siguiente
  // intento ni a que caduque el keepalive.
  if (QNetworkInformation::loadDefaultBackend()) {
    auto* info = QNetworkInformation::instance();
    connect(info, &QNetworkInformation::reachabilityChanged, this,
            [this](QNetworkInformation::Reachability r) {
              if (r == QNetworkInformation::Reachability::Online) checkConnectionNow();
            });
    connect(info, &QNetworkInformation::transportMediumChanged, this,
            &ClientController::checkConnectionNow);
  }
#ifndef Q_OS_ANDROID
  connect(qGuiApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState st) {
    if (st == Qt::ApplicationActive) onAppForeground();
  });
#endif

  fileSendTimer_ = new QTimer(this);
  connect(fileSendTimer_, &QTimer::timeout, this, &ClientController::sendNextFileChunk);

  setupAndroidNotifications();
}

ClientController::~ClientController() {
  if (instance_ == this) instance_ = nullptr;

  // net_ es el PRIMER miembro declarado en el .hpp, asi que se destruye EL
  // ULTIMO (los miembros se destruyen en orden inverso de declaracion) --
  // destruir un QSslSocket todavia conectado dispara disconnectFromHost()
  // dentro de su propio destructor, que emite `disconnected` de forma
  // SINCRONA. Sin este disconnect() explicito, esa senal reenganchaba
  // onNetDisconnected(), que tocaba conversations_/conversationHistory_ --
  // miembros declarados DESPUES de net_, y por tanto ya destruidos en ese
  // punto. Use-after-free real, confirmado por Android (Scudo: "invalid
  // chunk state when deallocating") al cerrar la app estando conectada.
  net_.disconnect();
}

void ClientController::setupAndroidNotifications() {
#ifdef Q_OS_ANDROID
  QJniObject activity = QNativeInterface::QAndroidApplication::context();
  if (!activity.isValid()) return;
  QJniObject::callStaticMethod<void>("com/templar/phone/NotificationHelper", "ensureChannel",
                                     "(Landroid/content/Context;)V", activity.object());
  QJniObject::callStaticMethod<void>("com/templar/phone/NotificationHelper", "requestPermission",
                                     "(Landroid/app/Activity;)V", activity.object());

  QJniObject app = activity.callObjectMethod("getApplication", "()Landroid/app/Application;");
  if (app.isValid()) {
    QJniObject::callStaticMethod<void>("com/templar/phone/AppStateTracker", "register",
                                       "(Landroid/app/Application;)V", app.object());
  }

  QJniEnvironment jniEnv;
  jniEnv.registerNativeMethods(
      "com/templar/phone/CameraHelper",
      {{"nativeOnPhotoCaptured", "(Ljava/lang/String;Z)V",
        reinterpret_cast<void*>(&ClientController::onPhotoCapturedJni)}});
  jniEnv.registerNativeMethods("com/templar/phone/AppStateTracker",
                               {{"nativeOnForeground", "()V",
                                 reinterpret_cast<void*>(&ClientController::onForegroundJni)}});
#endif
}

#ifdef Q_OS_ANDROID
void ClientController::onPhotoCapturedJni(JNIEnv* env, jclass, jstring path, jboolean success) {
  Q_UNUSED(env);
  ClientController* self = instance_;
  if (!self) return;
  QString qpath = path ? QJniObject(path).toString() : QString();
  bool ok = success != 0;
  // Este callback lo invoca Android en SU propio hilo (el hilo de UI de
  // Java), no en el hilo de Qt donde vive ClientController/fileSendTimer_
  // -- llamar a QTimer::start() (dentro de sendFile(), via
  // onPhotoCaptureFinished) desde el hilo equivocado no funciona bien
  // (Qt exige que un QTimer se arranque desde su propio hilo). invokeMethod
  // con Qt::QueuedConnection reenvia la llamada al hilo correcto.
  QMetaObject::invokeMethod(
      self, [self, qpath, ok]() { self->onPhotoCaptureFinished(qpath, ok); },
      Qt::QueuedConnection);
}

// Llega tambien en el hilo de UI de Java.
void ClientController::onForegroundJni(JNIEnv*, jclass) {
  ClientController* self = instance_;
  if (!self) return;
  QMetaObject::invokeMethod(self, [self]() { self->onAppForeground(); }, Qt::QueuedConnection);
}
#endif

void ClientController::capturePhoto(const QString& peerKey) {
#ifdef Q_OS_ANDROID
  // Mismas condiciones que sendFile() (ya no hace falta que el destinatario
  // este en linea, los grupos si estan soportados, y el chat contigo mismo
  // tampoco necesita sesion -- ver el comentario de startSelfFileAttach) --
  // se comprueban aqui tambien para no molestar al usuario con la camara
  // del sistema si el envio va a fallar de todos modos.
  bool isSelf = peerKey.toStdString() == myUsername_;
  if (!isSelf && !conversations_.isGroupChat(peerKey) &&
      !crypto_.hasSession(peerKey.toStdString())) {
    setErrorText(tr("Manda primero un mensaje de texto a %1 para establecer la conversacion "
                    "antes de enviar archivos.")
                     .arg(peerKey));
    return;
  }
  if (outgoingTransfer_ || activeDownload_) {
    setErrorText(tr("Ya hay una transferencia de archivo en curso, espera a que termine."));
    return;
  }

  QJniObject activity = QNativeInterface::QAndroidApplication::context();
  if (!activity.isValid()) return;
  pendingPhotoPeerKey_ = peerKey;

  // "<paquete>.qtprovider" -- misma autoridad que declara el <provider>
  // FileProvider en AndroidManifest.xml (android:authorities="${applicationId}.qtprovider").
  QJniObject packageName = activity.callObjectMethod("getPackageName", "()Ljava/lang/String;");
  QString authorityStr = packageName.toString() + ".qtprovider";
  QJniObject jAuthority = QJniObject::fromString(authorityStr);

  QJniObject::callStaticMethod<void>(
      "com/templar/phone/CameraHelper", "capturePhoto",
      "(Landroid/app/Activity;Ljava/lang/String;)V", activity.object(), jAuthority.object<jstring>());
#else
  Q_UNUSED(peerKey);
#endif
}

void ClientController::onPhotoCaptureFinished(const QString& path, bool success) {
  QString peerKey = pendingPhotoPeerKey_;
  pendingPhotoPeerKey_.clear();
  if (!success || path.isEmpty() || peerKey.isEmpty()) return;
  sendFile(peerKey, QUrl::fromLocalFile(path));
}

#ifdef Q_OS_ANDROID
int ClientController::openMediaStoreFd(bool isImage, const QString& displayName) {
  QJniObject activity = QNativeInterface::QAndroidApplication::context();
  if (!activity.isValid()) return -1;
  QJniObject jName = QJniObject::fromString(displayName);
  const char* method = isImage ? "openImageOutputFd" : "openDownloadOutputFd";
  return QJniObject::callStaticMethod<jint>("com/templar/phone/MediaStoreHelper", method,
                                            "(Landroid/content/Context;Ljava/lang/String;)I",
                                            activity.object(), jName.object<jstring>());
}

QString ClientController::finalizeMediaStoreWrite(bool keep) {
  QJniObject activity = QNativeInterface::QAndroidApplication::context();
  if (!activity.isValid()) return {};
  return QJniObject::callStaticObjectMethod("com/templar/phone/MediaStoreHelper", "finishPending",
                                            "(Landroid/content/Context;Z)Ljava/lang/String;",
                                            activity.object(), static_cast<jboolean>(keep))
      .toString();
}

QString ClientController::queryContentDisplayName(const QUrl& fileUrl) {
  QJniObject activity = QNativeInterface::QAndroidApplication::context();
  if (!activity.isValid()) return QString();
  QJniObject jUri = QJniObject::fromString(fileUrl.toString());
  QJniObject result = QJniObject::callStaticObjectMethod(
      "com/templar/phone/ContentUriHelper", "queryDisplayName",
      "(Landroid/content/Context;Ljava/lang/String;)Ljava/lang/String;", activity.object(),
      jUri.object<jstring>());
  return result.isValid() ? result.toString() : QString();
}
#endif

QString ClientController::resolveOriginalFilename(const QUrl& fileUrl) {
  QString name;
#ifdef Q_OS_ANDROID
  if (fileUrl.scheme() == "content") name = queryContentDisplayName(fileUrl);
#endif
  if (name.isEmpty()) name = fileUrl.fileName();
  return QFileInfo(name).fileName();
}

bool ClientController::isInForeground() const {
#ifdef Q_OS_ANDROID
  // QGuiApplication::applicationState() de Qt no cambia de forma fiable en
  // Android con ConnectionService corriendo (el proceso sigue "activo"
  // aunque la Activity este pausada) -- se le pregunta a Android
  // directamente en su lugar, via AppStateTracker.
  return QJniObject::callStaticMethod<jboolean>("com/templar/phone/AppStateTracker",
                                                "isInForeground");
#else
  return qGuiApp->applicationState() == Qt::ApplicationActive;
#endif
}

bool ClientController::isBeingRead(const QString& conversationKey) const {
  // Tener el chat abierto no basta: con la app minimizada nadie lo esta
  // leyendo, y el mensaje se quedaba sin marcar como nuevo.
  return conversationKey == activeConversationKey_ && isInForeground();
}

void ClientController::copyText(const QString& text) { QGuiApplication::clipboard()->setText(text); }

void ClientController::moveToBackground() {
#ifdef Q_OS_ANDROID
  QJniObject activity = QNativeInterface::QAndroidApplication::context();
  if (activity.isValid()) activity.callMethod<jboolean>("moveTaskToBack", "(Z)Z", true);
#endif
}

void ClientController::startBackgroundConnectionService() {
#ifdef Q_OS_ANDROID
  QJniObject activity = QNativeInterface::QAndroidApplication::context();
  if (!activity.isValid()) return;
  QJniObject::callStaticMethod<void>("com/templar/phone/ConnectionService", "start",
                                     "(Landroid/content/Context;)V", activity.object());
#endif
}

void ClientController::stopBackgroundConnectionService() {
#ifdef Q_OS_ANDROID
  QJniObject activity = QNativeInterface::QAndroidApplication::context();
  if (!activity.isValid()) return;
  QJniObject::callStaticMethod<void>("com/templar/phone/ConnectionService", "stop",
                                     "(Landroid/content/Context;)V", activity.object());
#endif
}

void ClientController::notifyMessage(quint32 mailboxId, const std::string& conversationKey,
                                     const QString& title, const std::string& sender) {
#ifdef Q_OS_ANDROID
  const bool isGroup = conversationKey != sender;
  QJniObject::callStaticMethod<void>(
      kNotificationHelper, "onEvent",
      "(Landroid/content/Context;IJLjava/lang/String;Ljava/lang/String;Ljava/lang/String;)V",
      androidContext().object(), jint(isGroup ? 1 : 0), jlong(mailboxId),
      QJniObject::fromString(QString::fromStdString(conversationKey)).object<jstring>(),
      QJniObject::fromString(title).object<jstring>(),
      QJniObject::fromString(QString::fromStdString(sender)).object<jstring>());
#else
  Q_UNUSED(mailboxId);
  Q_UNUSED(conversationKey);
  Q_UNUSED(title);
  Q_UNUSED(sender);
#endif
}

void ClientController::publishOpenConversation() {
#ifdef Q_OS_ANDROID
  const QJniObject key = activeConversationKey_.isNull()
                             ? QJniObject()
                             : QJniObject::fromString(activeConversationKey_);
  QJniObject::callStaticMethod<void>(kNotificationHelper, "setOpenConversation",
                                     "(Landroid/content/Context;Ljava/lang/String;)V",
                                     androidContext().object(), key.object<jstring>());
#endif
}

bool ClientController::backgroundAlerts() const {
  return QSettings().value("notifications/background", true).toBool();
}

void ClientController::setBackgroundAlerts(bool value) {
  if (backgroundAlerts() == value) return;
  QSettings().setValue("notifications/background", value);
  if (value) {
    registerWatch();
  } else {
    unregisterWatch();
    // Sin vigilante, el servicio vuelve a sostener la conexion de la app.
    if (loggedIn_) startBackgroundConnectionService();
  }
  emit backgroundAlertsChanged();
}

void ClientController::registerWatch() {
  if (!online_ || !backgroundAlerts()) return;
#ifdef Q_OS_ANDROID
  const bool english = templar::currentLanguage() != templar::Language::Spanish;
  const Bytes token = toBytes(QJniObject::callStaticObjectMethod(
      kWatchConfig, "prepare",
      "(Landroid/content/Context;Ljava/lang/String;ILjava/lang/String;Ljava/lang/String;Z)[B",
      androidContext().object(), QJniObject::fromString(host_).object<jstring>(), jint(port_),
      QJniObject::fromString(username()).object<jstring>(),
      QJniObject::fromString(net_.rememberedCertificate(host_, port_)).object<jstring>(),
      jboolean(english)));
  Writer w;
  w.u8(1);
  w.blob(token);
  net_.sendFrame(MsgType::SetWatch, w.take());
#endif
}

void ClientController::unregisterWatch() {
#ifdef Q_OS_ANDROID
  if (online_) {
    const Bytes token = toBytes(QJniObject::callStaticObjectMethod(
        kWatchConfig, "currentToken", "(Landroid/content/Context;)[B", androidContext().object()));
    if (!token.empty()) {
      Writer w;
      w.u8(0);
      w.blob(token);
      net_.sendFrame(MsgType::SetWatch, w.take());
    }
  }
  QJniObject::callStaticMethod<void>(kWatchConfig, "clear", "(Landroid/content/Context;)V",
                                     androidContext().object());
#endif
}

void ClientController::openRequestedConversation() {
#ifdef Q_OS_ANDROID
  const QJniObject key = QJniObject::callStaticObjectMethod(
      "com/templar/phone/TemplarActivity", "popRequestedConversation", "()Ljava/lang/String;");
  if (key.isValid()) requestedConversation_ = key.toString();
#endif
  if (!loggedIn_ || requestedConversation_.isEmpty()) return;
  // Un grupo no esta en la lista hasta que llega MyGroups, ni un contacto nuevo
  // hasta su primer mensaje: se vuelve a probar con cada frame.
  if (!conversations_.contains(requestedConversation_)) return;
  const QString chat = std::exchange(requestedConversation_, QString());
  emit openConversationRequested(chat, conversations_.nameOf(chat),
                                 conversations_.isGroupChat(chat));
}

bool ClientController::isIgnoringBatteryOptimizations() const {
#ifdef Q_OS_ANDROID
  QJniObject activity = QNativeInterface::QAndroidApplication::context();
  if (!activity.isValid()) return true;
  return QJniObject::callStaticMethod<jboolean>(
      "com/templar/phone/BatteryOptimizationHelper", "isIgnoring", "(Landroid/content/Context;)Z",
      activity.object());
#else
  return true;
#endif
}

void ClientController::requestIgnoreBatteryOptimizations() {
#ifdef Q_OS_ANDROID
  QJniObject activity = QNativeInterface::QAndroidApplication::context();
  if (!activity.isValid()) return;
  QJniObject::callStaticMethod<void>("com/templar/phone/BatteryOptimizationHelper", "requestIgnore",
                                     "(Landroid/app/Activity;)V", activity.object());
#endif
}

void ClientController::openManufacturerBatterySettings() {
#ifdef Q_OS_ANDROID
  QJniObject activity = QNativeInterface::QAndroidApplication::context();
  if (!activity.isValid()) return;
  QJniObject::callStaticMethod<void>("com/templar/phone/BatteryOptimizationHelper",
                                     "openManufacturerSettings", "(Landroid/app/Activity;)V",
                                     activity.object());
#endif
}

void ClientController::setConnected(bool value) {
  if (connected_ == value) return;
  connected_ = value;
  emit connectedChanged();
}

void ClientController::setOnline(bool value) {
  if (online_ == value) return;
  online_ = value;
  emit onlineChanged();
}

void ClientController::setBusy(bool value) {
  if (busy_ == value) return;
  busy_ = value;
  emit busyChanged();
}

bool ClientController::requireOnline() {
  if (online_) return true;
  setErrorText(tr("Sin conexion con el servidor. Se esta reintentando."));
  return false;
}

void ClientController::setLoggedIn(bool value) {
  if (loggedIn_ == value) return;
  loggedIn_ = value;
  emit loggedInChanged();
}

void ClientController::setStatusText(const QString& text) {
  if (statusText_ == text) return;
  statusText_ = text;
  emit statusTextChanged();
}

void ClientController::setErrorText(const QString& text) {
  if (errorText_ == text) return;
  errorText_ = text;
  emit errorTextChanged();
}

void ClientController::setUsername(const std::string& value) {
  if (myUsername_ == value) return;
  myUsername_ = value;
  emit usernameChanged();
}

void ClientController::setServerAddress(const QString& value) {
  if (serverAddress_ == value) return;
  serverAddress_ = value;
  emit serverAddressChanged();
}

void ClientController::setFileTransferStatus(const QString& status) {
  if (fileTransferStatus_ == status) return;
  fileTransferStatus_ = status;
  emit fileTransferStatusChanged();
}

void ClientController::setFileTransferProgress(double value) {
  if (fileTransferProgress_ == value) return;
  fileTransferProgress_ = value;
  emit fileTransferProgressChanged();
}

void ClientController::connectToServer(const QString& hostAndPort) {
  QString host = hostAndPort.trimmed();
  quint16 port = 8080;
  int colonIdx = host.lastIndexOf(':');
  if (colonIdx > 0) {
    bool ok = false;
    uint parsedPort = host.mid(colonIdx + 1).toUInt(&ok);
    if (ok && parsedPort > 0 && parsedPort <= 65535) {
      port = static_cast<quint16>(parsedPort);
      host = host.left(colonIdx);
    }
  }

  host_ = host;
  port_ = port;
  setServerAddress(host + ":" + QString::number(port));
  setStatusText(tr("Conectando..."));
  setConnected(false);
  net_.connectToServer(host, port);
}

QString ClientController::rememberedServerAddress() const {
  return QSettings().value("lastServerAddress").toString();
}

QString ClientController::rememberedUsername() const {
  return QSettings().value("lastUsername").toString();
}

void ClientController::disconnectFromServer() {
  endSession();
  net_.disconnectFromServer();
}

void ClientController::subscribePresence(const QString& peerUsername) {
  Writer w;
  w.str(peerUsername.toStdString());
  net_.sendFrame(MsgType::SubscribePresence, w.take());
}

void ClientController::startChat(const QString& peerUsername) {
  templar::phone::debugLog(QStringLiteral("startChat: recibido raw=%1 (len=%2)")
                                .arg(peerUsername)
                                .arg(peerUsername.length()));
  QString trimmed = peerUsername.trimmed();
  if (trimmed.isEmpty()) {
    templar::phone::debugLog(QStringLiteral("startChat: trimmed vacio, abortando"));
    return;
  }
  setErrorText("");
  if (conversations_.contains(trimmed)) {
    templar::phone::debugLog(QStringLiteral("startChat: %1 ya estaba en la lista").arg(trimmed));
    emit openConversationRequested(trimmed, conversations_.nameOf(trimmed), false);
    return;
  }
  if (!requireOnline()) return;
  templar::phone::debugLog(QStringLiteral("startChat: preguntando al servidor por %1").arg(trimmed));
  pendingChatLookups_.insert(trimmed);
  Writer w;
  w.str(trimmed.toStdString());
  net_.sendFrame(MsgType::LookupUser, w.take());
}

void ClientController::debugLog(const QString& message) { templar::phone::debugLog(message); }

void ClientController::createGroup(const QString& name, const QStringList& inviteUsernames) {
  QString trimmed = name.trimmed();
  if (trimmed.isEmpty()) return;
  if (!requireOnline()) return;
  pendingGroupInvitees_ = inviteUsernames;
  Writer w;
  w.str(trimmed.toStdString());
  net_.sendFrame(MsgType::CreateGroup, w.take());
}

void ClientController::inviteToGroup(const QString& groupKey, const QString& username) {
  QString trimmed = username.trimmed();
  if (trimmed.isEmpty()) return;
  if (!requireOnline()) return;
  Writer w;
  w.str(groupKey.toStdString());
  w.str(trimmed.toStdString());
  net_.sendFrame(MsgType::InviteToGroup, w.take());
}

void ClientController::kickFromGroup(const QString& groupKey, const QString& username) {
  if (username.isEmpty() || !requireOnline()) return;
  Writer w;
  w.str(groupKey.toStdString());
  w.str(username.toStdString());
  net_.sendFrame(MsgType::KickFromGroup, w.take());
}

bool ClientController::leaveGroup(const QString& groupKey) {
  std::string groupId = groupKey.toStdString();
  if (groupId.empty() || !requireOnline()) return false;

  Writer w;
  w.str(groupId);
  net_.sendFrame(MsgType::LeaveGroup, w.take());

  // Salir es una accion propia -- se refleja ya en la UI sin esperar
  // confirmacion del servidor (a diferencia de una expulsion, que la
  // decide otra persona y por eso si hay que esperar su notificacion, ver
  // GroupMemberKicked).
  conversations_.removeEntry(groupKey);
  if (activeConversationKey_ == groupKey) {
    activeConversationKey_ = QString();
    history_.setLines({});
  }
  return true;
}

QString ClientController::groupAdmin(const QString& groupKey) const {
  return conversations_.adminOf(groupKey);
}

QStringList ClientController::groupMembers(const QString& groupKey) const {
  return conversations_.membersOf(groupKey);
}

void ClientController::respondToGroupInvite(quint32 inviteId, bool accept) {
  if (!requireOnline()) return;
  Writer w;
  w.u32(inviteId);
  net_.sendFrame(accept ? MsgType::AcceptGroupInvite : MsgType::RejectGroupInvite, w.take());

  // Se quita de la lista en caliente (optimista), igual que
  // respondToSelectedInvite en el escritorio -- no se espera confirmacion
  // del servidor para que desaparezca del panel.
  for (int i = 0; i < pendingInvites_.size(); ++i) {
    if (pendingInvites_.at(i).toMap().value("inviteId").toUInt() == inviteId) {
      pendingInvites_.removeAt(i);
      break;
    }
  }
  emit pendingInvitesChanged();
}

void ClientController::acceptGroupInvite(quint32 inviteId) { respondToGroupInvite(inviteId, true); }

void ClientController::rejectGroupInvite(quint32 inviteId) {
  respondToGroupInvite(inviteId, false);
}

void ClientController::setActiveConversation(const QString& key) {
  // No tiene sentido dejar una respuesta pendiente apuntando a un mensaje
  // de un chat distinto al que se esta a punto de escribir.
  cancelReply();
  activeConversationKey_ = key;
  auto it = conversationHistory_.find(key.toStdString());
  history_.setLines(it != conversationHistory_.end() ? it->second : std::vector<ChatLine>{});
  clearUnread(key.toStdString());
  publishOpenConversation();
}

void ClientController::clearActiveConversation() {
  cancelReply();
  activeConversationKey_ = QString();
  publishOpenConversation();
  history_.setLines({});
}

void ClientController::markUnread(const std::string& key) {
  int newCount = ++unreadCounts_[key];
  conversations_.setUnreadCount(QString::fromStdString(key), newCount);
  if (localStore_.isUnlocked()) {
    try {
      localStore_.setUnreadCount(key, newCount);
    } catch (const std::exception&) {
    }
  }
}

void ClientController::clearUnread(const std::string& key) {
  auto it = unreadCounts_.find(key);
  if (it == unreadCounts_.end() || it->second == 0) return;
  it->second = 0;
  conversations_.setUnreadCount(QString::fromStdString(key), 0);
  if (localStore_.isUnlocked()) {
    try {
      localStore_.setUnreadCount(key, 0);
    } catch (const std::exception&) {
    }
  }
}

void ClientController::logChat(const std::string& peerKey, int kind, const QString& who,
                               const QString& text, bool rawHtml, const QString& persistText,
                               qint64 timestamp, const QString& replyToSender,
                               const QString& replyToText) {
  qint64 effectiveTimestamp = timestamp != 0 ? timestamp : QDateTime::currentSecsSinceEpoch();
  ChatLine line{kind, who, text, effectiveTimestamp, rawHtml, replyToSender, replyToText};
  showLine(peerKey, line);

  if (localStore_.isUnlocked()) {
    try {
      const QString& toPersist = persistText.isEmpty() ? text : persistText;
      localStore_.appendHistoryLine(peerKey, kind, who.toStdString(), toPersist.toStdString(),
                                    rawHtml, effectiveTimestamp, replyToSender.toStdString(),
                                    replyToText.toStdString());
    } catch (const std::exception&) {
      // Un fallo persistiendo no debe romper el envio/recepcion en vivo --
      // mismo criterio que MainWindow::logChat en el escritorio.
    }
  }
}

void ClientController::showLine(const std::string& key, const ChatLine& line) {
  conversationHistory_[key].push_back(line);
  // isNull distingue "ningun chat abierto" de "Sistema", cuya clave es "".
  if (!activeConversationKey_.isNull() && activeConversationKey_.toStdString() == key) {
    history_.append(line);
  }
  refreshPreview(key);
}

void ClientController::refreshPreview(const std::string& key) {
  auto it = conversationHistory_.find(key);
  if (it == conversationHistory_.end() || it->second.empty()) return;
  const ChatLine& line = it->second.back();
  QString text = line.text;
  if (line.rawHtml) {
    const auto link = templar::client::AttachmentLink::parse(line.text);
    if (link) text = link->label;
  }
  const QString qkey = QString::fromStdString(key);
  if (line.kind == 1 && key != myUsername_) {
    text = tr("tu: %1").arg(text);
  } else if (line.kind == 2 && conversations_.isGroupChat(qkey)) {
    text = line.who + ": " + text;
  }
  conversations_.setPreview(qkey, text.left(200).simplified(), line.timestamp);
}

void ClientController::logConnection(const QString& text) {
  // Solo en pantalla: con mala cobertura llenarian el historial guardado.
  showLine(kSystemKey, ChatLine{/*System=*/0, QString(), text,
                                QDateTime::currentSecsSinceEpoch(), false, QString(), QString()});
}

void ClientController::logSystem(const QString& text) {
  logChat(kSystemKey, /*System=*/0, QString(), text);
}

void ClientController::startReply(const QString& sender, const QString& text) {
  pendingReplyToSender_ = sender;
  pendingReplyToText_ = text;
  hasPendingReply_ = true;
  emit pendingReplyChanged();
}

void ClientController::cancelReply() {
  if (!hasPendingReply_) return;
  hasPendingReply_ = false;
  pendingReplyToSender_.clear();
  pendingReplyToText_.clear();
  emit pendingReplyChanged();
}

Bytes ClientController::encodeOutgoingText(const std::string& text) const {
  if (hasPendingReply_) {
    return MessagePayload::encodeTextReply(text, pendingReplyToSender_.toStdString(),
                                           pendingReplyToText_.toStdString());
  }
  return MessagePayload::encodeText(text);
}

void ClientController::fanOutToGroup(const QString& groupKey, const Bytes& payload) {
  for (const QString& member : conversations_.membersOf(groupKey)) {
    if (member == username()) continue;
    outbox_.enqueue(OutboundMessage{member.toStdString(), groupKey.toStdString(), payload, {}, {}, {}});
  }
}

void ClientController::trySaveSession(const std::string& peer) {
  if (!localStore_.isUnlocked()) return;
  try {
    localStore_.saveSession(peer, crypto_.exportSession(peer));
  } catch (const std::exception&) {
    // idem logChat: no debe romper el flujo en vivo.
  }
}

std::optional<templar::crypto::X25519KeyPair> ClientController::takeMatchingOneTimePrekey(
    const Bytes& usedOneTimePrekeyPub) {
  if (usedOneTimePrekeyPub.empty() || !localStore_.isUnlocked()) return std::nullopt;
  try {
    auto secret = localStore_.takeOneTimePrekeySecret(usedOneTimePrekeyPub);
    if (!secret || secret->size() != crypto_box_SECRETKEYBYTES ||
        usedOneTimePrekeyPub.size() != crypto_box_PUBLICKEYBYTES) {
      return std::nullopt;
    }
    templar::crypto::X25519KeyPair kp{};
    std::copy(usedOneTimePrekeyPub.begin(), usedOneTimePrekeyPub.end(), kp.pk);
    std::copy(secret->begin(), secret->end(), kp.sk);
    return kp;
  } catch (const std::exception&) {
    return std::nullopt;
  }
}

void ClientController::ensureOneTimePrekeys() {
  if (!localStore_.isUnlocked()) return;
  try {
    if (localStore_.countOneTimePrekeys() < kOneTimePrekeyLowWatermark) {
      std::vector<std::pair<Bytes, Bytes>> fresh;
      for (size_t n = localStore_.countOneTimePrekeys(); n < kOneTimePrekeyTarget; ++n) {
        auto kp = templar::crypto::generateX25519KeyPair();
        Bytes pub(kp.pk, kp.pk + crypto_box_PUBLICKEYBYTES);
        Bytes sec(kp.sk, kp.sk + crypto_box_SECRETKEYBYTES);
        fresh.emplace_back(std::move(pub), std::move(sec));
      }
      localStore_.saveOneTimePrekeys(fresh);
    }

    // Se republica el pool local completo, no solo lo nuevo -- el servidor
    // ignora silenciosamente las que ya tenia (misma clave publica).
    std::vector<Bytes> publics = localStore_.listOneTimePrekeyPublics();
    Writer w;
    w.u32(static_cast<uint32_t>(publics.size()));
    for (const Bytes& pub : publics) w.blob(pub);
    net_.sendFrame(MsgType::PublishOtpk, w.take());
  } catch (const std::exception&) {
    // idem: no debe impedir que el login cuente como exitoso.
  }
}

void ClientController::loadHistoryFromStore() {
  knownGroupKeys_.clear();
  for (const std::string& groupId : localStore_.loadKnownGroupKeys()) {
    knownGroupKeys_.insert(groupId);
  }

  for (const std::string& key : localStore_.listConversationKeys()) {
    // Un grupo (actual o viejo) nunca se lista aqui con la clave en crudo
    // como si fuera un usuario -- si todavia soy miembro, el MyGroups que
    // llega justo despues de LoginOk lo listara con su nombre real
    // (conversations_.upsert con isGroup=true); si ya no lo soy, no vuelve
    // a listarse en absoluto. Pero en AMBOS casos su historial se carga
    // igual, abajo -- antes se saltaba entero con este mismo "if" (bug
    // real: el historial de un grupo desaparecia al cerrar y reabrir la
    // app, aunque el grupo en si seguia ahi via MyGroups).
    // "Sistema" y el chat contigo mismo ya estan registrados con su
    // etiqueta correcta ("Sistema"/"Tú") desde antes de llamar a esta
    // funcion -- a diferencia de ensureConversationListed en el
    // escritorio (que no toca nada si la clave ya existe),
    // ConversationListModel::upsert SI actualiza el nombre cuando
    // difiere (hace falta para que un grupo renombrado se refresque), asi
    // que sin este "if" el bucle de aqui abajo pisaba esas dos etiquetas
    // con la clave en crudo (bug real: "Sistema" se quedaba en blanco
    // tras cerrar y reabrir sesion, en cuanto hubiera algun mensaje de
    // sistema persistido).
    if (key != kSystemKey && key != myUsername_ && !knownGroupKeys_.count(key)) {
      QString qkey = QString::fromStdString(key);
      bool isNew = conversations_.upsert(qkey, qkey, /*isGroup=*/false);
      if (isNew) subscribePresence(qkey);
    }

    std::vector<ChatLine> lines;
    for (const auto& hl : localStore_.loadHistory(key)) {
      lines.push_back(ChatLine{hl.kind, QString::fromStdString(hl.who),
                               QString::fromStdString(hl.text), hl.createdAt, hl.rawHtml,
                               QString::fromStdString(hl.replyToSender),
                               QString::fromStdString(hl.replyToText)});
    }
    conversationHistory_[key] = std::move(lines);
    refreshPreview(key);
  }
}

bool ClientController::sendMessage(const QString& peerKey, const QString& text) {
  std::string peer = peerKey.toStdString();
  std::string plaintext = text.toStdString();
  if (peer.empty() || plaintext.empty()) return false;

  // Se capturan ANTES de mandar nada: cancelReply() (al final de esta
  // funcion) los borra, y el bootstrap X3DH (rama de abajo) los necesita
  // mas tarde, cuando ya se habran limpiado.
  QString replySender = pendingReplyToSender_;
  QString replyText = pendingReplyToText_;

  if (peer == myUsername_) {
    // Chat contigo mismo: una nota local, no un mensaje de verdad -- no
    // hay a quien mas llegarle, asi que no tiene sentido cifrar/mandar
    // nada por la red (ver el comentario de startSelfFileAttach).
    logChat(peer, /*Own=*/1, username(), text, /*rawHtml=*/false, /*persistText=*/QString(),
           /*timestamp=*/0, replySender, replyText);
    cancelReply();
    return true;
  }
  // Sin conexion el texto se queda en el campo: darlo por enviado seria
  // mentir, y la sesion cifrada avanzaria sin el.
  if (!requireOnline()) return false;

  outbox_.enqueue(
      OutboundMessage{peer, "", encodeOutgoingText(plaintext), text, replySender, replyText});
  cancelReply();
  return true;
}

bool ClientController::sendGroupMessage(const QString& groupKey, const QString& text) {
  std::string groupId = groupKey.toStdString();
  std::string plaintext = text.toStdString();
  if (groupId.empty() || plaintext.empty()) return false;
  if (conversations_.membersOf(groupKey).isEmpty() || !requireOnline()) return false;

  // Se registra la linea propia una sola vez, ya (optimista): no se espera a
  // que cada reparto individual confirme para mostrarla.
  logChat(groupId, /*Own=*/1, username(), text, /*rawHtml=*/false, /*persistText=*/QString(),
         /*timestamp=*/0, pendingReplyToSender_, pendingReplyToText_);
  fanOutToGroup(groupKey, encodeOutgoingText(plaintext));
  cancelReply();
  return true;
}

void ClientController::sendFile(const QString& peerKey, const QUrl& fileUrl) {
  std::string peer = peerKey.toStdString();
  if (peer.empty()) return;
  if (peer == myUsername_) {
    startSelfFileAttach(fileUrl);
    return;
  }
  if (!requireOnline()) return;
  bool isGroup = conversations_.isGroupChat(peerKey);
  if (!isGroup && !crypto_.hasSession(peer)) {
    setErrorText(tr("Manda primero un mensaje de texto a %1 para establecer la conversacion "
                    "antes de enviar archivos.")
                     .arg(peerKey));
    return;
  }
  if (outgoingTransfer_ || activeDownload_) {
    setErrorText(tr("Ya hay una transferencia de archivo en curso, espera a que termine."));
    return;
  }

  // QFile abre "content://..." directo en Android (el motor de archivos
  // propio de Qt para Android lo resuelve via el content resolver del
  // sistema) igual que una ruta normal en el resto de plataformas -- no
  // hace falta distinguir el esquema aqui.
  auto file = std::make_unique<QFile>(fileUrl.isLocalFile() ? fileUrl.toLocalFile()
                                                             : fileUrl.toString());
  qint64 size = file->size();
  if (size <= 0 || !file->open(QIODevice::ReadOnly)) {
    setErrorText(tr("No se pudo abrir el archivo seleccionado para leerlo."));
    return;
  }
  if (static_cast<quint64>(size) > kMaxFileSize) {
    setErrorText(
        tr("El archivo supera el limite de %1 MB de esta version.").arg(kMaxFileSize / (1024 * 1024)));
    return;
  }

  OutgoingTransfer transfer;
  transfer.peer = peer;
  transfer.isGroup = isGroup;
  transfer.filename = resolveOriginalFilename(fileUrl);
  if (transfer.filename.isEmpty()) transfer.filename = tr("archivo_enviado");
  transfer.totalSize = static_cast<quint64>(size);
  transfer.file = std::move(file);
  transfer.key = templar::crypto::generateFileKey();
  transfer.encryptor = std::make_unique<templar::crypto::FileEncryptor>(transfer.key);
  outgoingTransfer_ = std::move(transfer);

  Writer w;
  w.u64(outgoingTransfer_->totalSize);
  w.str(outgoingTransfer_->filename.toStdString());
  net_.sendFrame(MsgType::UploadBlobBegin, w.take());

  setFileTransferStatus(tr("Subiendo: %1").arg(outgoingTransfer_->filename));
  setFileTransferProgress(0.0);
  // fileSendTimer_ arranca al llegar UploadBlobBeginOk con el blobId (ver
  // onFrameReceived).
}

void ClientController::startSelfFileAttach(const QUrl& fileUrl) {
  QString sourcePath = fileUrl.isLocalFile() ? fileUrl.toLocalFile() : fileUrl.toString();
  QFile sourceFile(sourcePath);
  if (!sourceFile.exists()) {
    setErrorText(tr("No se pudo leer el archivo seleccionado."));
    return;
  }

  // Se copia (no se referencia la ruta original) para que el enlace siga
  // funcionando aunque el archivo original se mueva o se borre despues.
  // Se guarda dentro del almacenamiento propio de la app (no Descargas):
  // en Android hace falta que sea una ruta que qtprovider_paths.xml cubra
  // para poder generar un content:// via FileProvider en openSelfFile.
  QString destDir =
      QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/mis_archivos";
  QDir().mkpath(destDir);
  QString filename = resolveOriginalFilename(fileUrl);
  if (filename.isEmpty()) filename = tr("archivo");
  QString destPath = uniqueDownloadPath(destDir, filename);

  if (!sourceFile.copy(destPath)) {
    setErrorText(tr("No se pudo guardar una copia local del archivo."));
    return;
  }

  QFileInfo destInfo(destPath);
  double mb = static_cast<double>(destInfo.size()) / (1024.0 * 1024.0);
  QString sizeText = QString::number(mb, 'f', mb < 0.1 ? 3 : 1) + " MB";
  // rawHtml=true igual que el enlace de descarga normal -- este SI se
  // puede persistir tal cual, no depende de ninguna clave que solo viva
  // en memoria.
  QString link = "<a href='templar-selffile:" +
                QString::fromLatin1(QUrl::toPercentEncoding(destPath)) + "'>📄 " +
                filename.toHtmlEscaped() + " (" + sizeText + ")</a>";
  logChat(myUsername_, /*Own=*/1, username(), link, /*rawHtml=*/true);

  AttachmentRecord rec;
  rec.conversationKey = myUsername_;
  rec.own = true;
  rec.who = myUsername_;
  rec.filename = filename.toStdString();
  rec.fileSize = static_cast<uint64_t>(destInfo.size());
  rec.localRef = destPath.toStdString();
  QFile copy(destPath);
  rememberAttachment(std::move(rec), copy.open(QIODevice::ReadOnly) ? &copy : nullptr);
}

void ClientController::openSelfFile(const QString& path) {
  if (!openLocalRef(path)) setErrorText(tr("No se pudo abrir el archivo: ") + path);
}

bool ClientController::openLocalRef(const QString& ref) {
#ifdef Q_OS_ANDROID
  QJniObject activity = QNativeInterface::QAndroidApplication::context();
  if (!activity.isValid()) return false;

  // "<paquete>.qtprovider" -- misma autoridad que capturePhoto()/
  // CameraHelper.java usan para el mismo <provider> FileProvider.
  QJniObject packageName = activity.callObjectMethod("getPackageName", "()Ljava/lang/String;");
  QJniObject jAuthority = QJniObject::fromString(packageName.toString() + ".qtprovider");
  QJniObject jRef = QJniObject::fromString(ref);
  return QJniObject::callStaticMethod<jboolean>(
      "com/templar/phone/FileOpenHelper", "openFile",
      "(Landroid/app/Activity;Ljava/lang/String;Ljava/lang/String;)Z", activity.object(),
      jAuthority.object<jstring>(), jRef.object<jstring>());
#else
  return QFileInfo::exists(ref) && QDesktopServices::openUrl(QUrl::fromLocalFile(ref));
#endif
}

void ClientController::sendNextFileChunk() {
  if (!outgoingTransfer_ || outgoingTransfer_->blobId.empty()) {
    fileSendTimer_->stop();
    return;
  }
  if (net_.bytesToWrite() > kMaxPendingUploadBytes) return;  // se reintenta en el siguiente tic
  auto& t = *outgoingTransfer_;

  QByteArray buf = t.file->read(kFileChunkSize);
  // Se sabe si es el ultimo fragmento sin "mirar hacia adelante" porque ya
  // conocemos t.totalSize de antemano -- crypto_secretstream necesita
  // saberlo EN EL MOMENTO (para marcarlo TAG_FINAL), no se puede anadir esa
  // marca despues.
  bool isLast = (t.sentBytes + static_cast<quint64>(buf.size())) >= t.totalSize;

  Bytes plainChunk(buf.constData(), buf.constData() + buf.size());
  Bytes cipherChunk = t.encryptor->encryptChunk(plainChunk, isLast);

  Writer w;
  w.str(t.blobId);
  w.blob(cipherChunk);
  net_.sendFrame(MsgType::UploadBlobChunk, w.take());

  t.sentBytes += static_cast<quint64>(buf.size());
  setFileTransferProgress(t.totalSize > 0
                              ? static_cast<double>(t.sentBytes) / static_cast<double>(t.totalSize)
                              : 1.0);

  if (isLast) {
    fileSendTimer_->stop();
    Writer end;
    end.str(t.blobId);
    net_.sendFrame(MsgType::UploadBlobEnd, end.take());
  }
}

void ClientController::sendBlobPointerAndFinish() {
  if (!outgoingTransfer_) return;
  OutgoingTransfer t = std::move(*outgoingTransfer_);
  outgoingTransfer_.reset();

  Bytes keyBytes(t.key.begin(), t.key.end());
  Bytes headerBytes(t.encryptor->header().begin(), t.encryptor->header().end());
  Bytes pointerPayload = MessagePayload::encodeFileBlobPointer(t.blobId, t.filename.toStdString(),
                                                                t.totalSize, keyBytes, headerBytes);

  AttachmentRecord rec;
  rec.conversationKey = t.peer;
  rec.own = true;
  rec.who = myUsername_;
  rec.filename = t.filename.toStdString();
  rec.fileSize = t.totalSize;
  rec.blobId = t.blobId;
  rec.fileKey = keyBytes;
  rec.fileHeader = headerBytes;
  t.file->seek(0);
  rememberAttachment(std::move(rec), t.file.get());
  t.file->close();

  setFileTransferStatus("");
  setFileTransferProgress(0.0);

  if (t.isGroup) {
    // Mismo mecanismo de fan-out que un mensaje de texto de grupo -- la
    // subida ya se hizo UNA vez, esto solo manda un puntero pequeno por
    // miembro.
    logChat(t.peer, /*Own=*/1, username(), tr("Archivo enviado: %1").arg(t.filename));

    fanOutToGroup(QString::fromStdString(t.peer), pointerPayload);
  } else {
    outbox_.enqueue(OutboundMessage{t.peer, "", pointerPayload,
                                    tr("Archivo enviado: %1").arg(t.filename), {}, {}});
  }
}

void ClientController::onFileBlobPointerReceived(const std::string& originKey,
                                                  const std::string& sender,
                                                  const std::string& blobId,
                                                  const QString& filename, quint64 fileSize,
                                                  const Bytes& fileKey, const Bytes& fileHeader,
                                                  qint64 sentAt) {
  if (!templar::client::isValidBlobId(blobId) || fileSize > kMaxFileSize ||
      fileKey.size() != templar::crypto::kFileKeyBytes ||
      fileHeader.size() != templar::crypto::kFileHeaderBytes) {
    setErrorText(tr("Se rechaza un puntero de archivo invalido de %1.")
                     .arg(QString::fromStdString(sender)));
    return;
  }

  AttachmentRecord rec;
  rec.conversationKey = originKey;
  rec.who = sender;
  rec.filename = filename.toStdString();
  rec.fileSize = fileSize;
  rec.createdAt = sentAt;
  rec.blobId = blobId;
  rec.fileKey = fileKey;
  rec.fileHeader = fileHeader;
  rememberAttachment(std::move(rec), nullptr);

  double mb = static_cast<double>(fileSize) / (1024.0 * 1024.0);
  QString sizeText = QString::number(mb, 'f', mb < 0.1 ? 3 : 1) + " MB";
  // rawHtml=true: la unica linea que nosotros mismos generamos con HTML de
  // proposito (ver ChatHistoryModel::RawHtmlRole) -- el nombre del archivo
  // SI se escapa a mano porque ese si viene de otra persona. Se persiste
  // este mismo enlace (no un texto de repuesto): como la clave tambien se
  // guarda arriba, sigue funcionando tras reiniciar la app, hasta que se
  // descargue o el blob caduque en el servidor (30 dias).
  QString link = "<a href='templar-download:" + QString::fromStdString(blobId) + "'>⬇ " +
                tr("Descargar") + " " + filename.toHtmlEscaped() + " (" + sizeText + ")</a>";
  logChat(originKey, /*Peer=*/2, QString::fromStdString(sender), link, /*rawHtml=*/true,
         /*persistText=*/QString(), sentAt);
  if (!isBeingRead(QString::fromStdString(originKey))) markUnread(originKey);
}

void ClientController::startBlobDownload(const QString& blobIdQ) {
  const auto rec = localStore_.isUnlocked() ? localStore_.attachmentByBlob(blobIdQ.toStdString())
                                            : std::nullopt;
  if (!rec) {
    setErrorText(tr("Ese archivo ya no esta disponible."));
    return;
  }
  openAttachment(static_cast<double>(rec->id));
}

void ClientController::rememberAttachment(AttachmentRecord rec, QIODevice* image) {
  if (!localStore_.isUnlocked()) return;
  const QString key = QString::fromStdString(rec.conversationKey);
  try {
    const int64_t id = localStore_.addAttachment(rec);
    if (id != 0 && image && isImageFilename(QString::fromStdString(rec.filename))) {
      localStore_.saveThumbnail(id, makeThumbnail(image));
    }
  } catch (const std::exception&) {
    // Mismo criterio que logChat: no debe romper el envio ni la recepcion.
  }
  emit attachmentsChanged(key);
}

QVariantList ClientController::chatLinks(const QString& key) const {
  QVariantList out;
  const auto it = conversationHistory_.find(key.toStdString());
  if (it == conversationHistory_.end()) return out;
  for (auto line = it->second.rbegin(); line != it->second.rend(); ++line) {
    if (line->kind == 0 || line->rawHtml) continue;
    for (const QString& url : ChatHistoryModel::urlsIn(line->text)) {
      out.append(QVariantMap{{"url", url},
                             {"who", line->who},
                             {"own", line->kind == 1},
                             {"timestamp", line->timestamp}});
    }
  }
  return out;
}

QVariantList ClientController::chatAttachments(const QString& key) {
  QVariantList out;
  if (!localStore_.isUnlocked()) return out;
  for (const AttachmentRecord& rec : localStore_.loadAttachments(key.toStdString())) {
    const QString name = QString::fromStdString(rec.filename);
    out.append(QVariantMap{{"id", static_cast<double>(rec.id)},
                           {"name", name},
                           {"ext", QFileInfo(name).suffix().left(5).toUpper()},
                           {"size", QLocale().formattedDataSize(static_cast<qint64>(rec.fileSize), 1,
                                                                QLocale::DataSizeTraditionalFormat)},
                           {"who", QString::fromStdString(rec.who)},
                           {"own", rec.own},
                           {"timestamp", static_cast<qint64>(rec.createdAt)},
                           {"media", isImageFilename(name) || isVideoFilename(name)},
                           {"local", !rec.localRef.empty()}});
  }
  return out;
}

QString ClientController::attachmentThumbnail(double id) const {
  const Bytes image = localStore_.loadThumbnail(static_cast<int64_t>(id));
  if (image.empty()) return {};
  return "data:image/jpeg;base64," +
         QString::fromLatin1(QByteArray(reinterpret_cast<const char*>(image.data()),
                                        static_cast<qsizetype>(image.size()))
                                 .toBase64());
}

void ClientController::openAttachment(double id) {
  if (!localStore_.isUnlocked()) return;
  auto rec = localStore_.attachment(static_cast<int64_t>(id));
  if (!rec) return;
  if (!rec->localRef.empty()) {
    if (openLocalRef(QString::fromStdString(rec->localRef))) return;
    if (rec->blobId.empty()) {
      setErrorText(tr("No se pudo abrir el archivo: ") + QString::fromStdString(rec->filename));
      return;
    }
    // Se borro del dispositivo: se vuelve a bajar.
    localStore_.setAttachmentLocalRef(rec->id, "");
    emit attachmentsChanged(QString::fromStdString(rec->conversationKey));
  }
  startAttachmentDownload(*rec);
}

void ClientController::startAttachmentDownload(const AttachmentRecord& rec) {
  if (!requireOnline()) return;
  if (activeDownload_ || outgoingTransfer_) {
    setErrorText(tr("Ya hay una transferencia de archivo en curso, espera a que termine."));
    return;
  }
  if (rec.fileKey.size() != templar::crypto::kFileKeyBytes ||
      rec.fileHeader.size() != templar::crypto::kFileHeaderBytes) {
    return;
  }
  templar::crypto::FileKey key{};
  templar::crypto::FileHeader header{};
  std::copy(rec.fileKey.begin(), rec.fileKey.end(), key.begin());
  std::copy(rec.fileHeader.begin(), rec.fileHeader.end(), header.begin());

  // .fileName() descarta cualquier componente de ruta (p.ej.
  // "../../etc/passwd") -- nunca hay que confiar en el nombre que manda el
  // otro lado como una ruta real.
  QString safeName = QFileInfo(QString::fromStdString(rec.filename)).fileName();
  if (safeName.isEmpty()) safeName = tr("archivo_recibido");

  auto file = std::make_unique<QFile>();
  bool usesMediaStore = false;
  QString displayName = safeName;

#ifdef Q_OS_ANDROID
  {
    int fd = openMediaStoreFd(isImageFilename(safeName), safeName);
    if (fd >= 0) {
      if (file->open(fd, QIODevice::WriteOnly, QFileDevice::AutoCloseHandle)) {
        usesMediaStore = true;
      } else {
        // No deberia pasar en la practica (abrir un fd recien devuelto por
        // el sistema), pero si pasa hay que borrar la fila "pendiente" que
        // MediaStoreHelper ya inserto para no dejarla huerfana antes de
        // caer al fichero privado de abajo.
        finalizeMediaStoreWrite(/*keep=*/false);
      }
    }
  }
#endif

  if (!usesMediaStore) {
    QString downloadsDir = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    QDir().mkpath(downloadsDir);
    QString destPath = uniqueDownloadPath(downloadsDir, safeName);
    file->setFileName(destPath);
    if (!file->open(QIODevice::WriteOnly)) {
      setErrorText(tr("No se pudo crear el archivo de destino para la descarga."));
      return;
    }
    displayName = QFileInfo(destPath).fileName();
  }

  ActiveBlobDownload active;
  active.attachmentId = rec.id;
  active.blobId = rec.blobId;
  active.originKey = rec.conversationKey;
  active.sender = rec.who;
  active.filename = displayName;
  active.totalSize = rec.fileSize;
  active.file = std::move(file);
  active.usesMediaStore = usesMediaStore;
  active.decryptor = std::make_unique<templar::crypto::FileDecryptor>(key, header);
  activeDownload_ = std::move(active);

  setFileTransferStatus(tr("Descargando: %1").arg(activeDownload_->filename));
  setFileTransferProgress(0.0);

  Writer w;
  w.str(rec.blobId);
  net_.sendFrame(MsgType::DownloadBlob, w.take());
}

void ClientController::onBlobDataReceived(const std::string& blobId, const Bytes& chunk) {
  if (!activeDownload_ || activeDownload_->blobId != blobId) return;
  auto& d = *activeDownload_;

  try {
    templar::crypto::FileDecryptor::Result result = d.decryptor->decryptChunk(chunk);
    d.file->write(reinterpret_cast<const char*>(result.plaintext.data()),
                 static_cast<qint64>(result.plaintext.size()));
    d.receivedBytes += result.plaintext.size();
    if (result.isLast) d.finalTagSeen = true;

    setFileTransferProgress(d.totalSize > 0 ? static_cast<double>(d.receivedBytes) /
                                                  static_cast<double>(d.totalSize)
                                            : 1.0);
  } catch (const std::exception& e) {
    logChat(d.originKey, /*Peer=*/2, QString::fromStdString(d.sender),
           tr("[ALERTA] Fallo descifrando '%1': %2").arg(d.filename, QString::fromUtf8(e.what())));
#ifdef Q_OS_ANDROID
    // Mismo criterio que el fichero privado de siempre: lo ya escrito se
    // queda (solo se avisa), no se borra por un fallo de descifrado a
    // medias -- aqui eso significa aclarar IS_PENDING, no borrar la fila.
    if (d.usesMediaStore) finalizeMediaStoreWrite(/*keep=*/true);
#endif
    activeDownload_.reset();
    setFileTransferStatus("");
  }
}

void ClientController::onBlobEndReceived(const std::string& blobId) {
  if (!activeDownload_ || activeDownload_->blobId != blobId) return;
  ActiveBlobDownload d = std::move(*activeDownload_);
  activeDownload_.reset();

  QString savedPath = d.file->fileName();
  d.file->close();

  QString localRef = savedPath;
#ifdef Q_OS_ANDROID
  if (d.usesMediaStore) localRef = finalizeMediaStoreWrite(/*keep=*/true);
#endif

  setFileTransferStatus("");

  // Sin ruta local que mostrar cuando fue a MediaStore (vive detras de un
  // content:// interno, no de una ruta de fichero) -- se describe el
  // destino en palabras en su lugar.
  QString location =
      d.usesMediaStore ? (isImageFilename(d.filename) ? tr("Galeria") : tr("Descargas")) : savedPath;

  if (d.finalTagSeen) {
    if (localStore_.isUnlocked()) {
      try {
        localStore_.setAttachmentLocalRef(d.attachmentId, localRef.toStdString());
        QFile saved(localRef);
        if (isImageFilename(d.filename) && saved.open(QIODevice::ReadOnly)) {
          localStore_.saveThumbnail(d.attachmentId, makeThumbnail(&saved));
        }
      } catch (const std::exception&) {
      }
      emit attachmentsChanged(QString::fromStdString(d.originKey));
    }
    logChat(d.originKey, /*Peer=*/2, QString::fromStdString(d.sender),
           tr("Archivo '%1' recibido y verificado -> %2").arg(d.filename, location));
  } else {
    logChat(d.originKey, /*Peer=*/2, QString::fromStdString(d.sender),
           tr("[ALERTA] El archivo '%1' llego incompleto (se corto en transito) -- no te fies "
              "del contenido.")
               .arg(d.filename));
  }
}

void ClientController::onBlobNotFound(const std::string& blobId, const QString& reason) {
  if (!activeDownload_ || activeDownload_->blobId != blobId) return;
  ActiveBlobDownload d = std::move(*activeDownload_);
  activeDownload_.reset();

#ifdef Q_OS_ANDROID
  if (d.usesMediaStore) {
    finalizeMediaStoreWrite(/*keep=*/false);
  } else {
    d.file->remove();
  }
#else
  d.file->remove();
#endif

  setFileTransferStatus("");

  logChat(d.originKey, /*Peer=*/2, QString::fromStdString(d.sender),
         tr("[ALERTA] No se pudo descargar '%1': %2").arg(d.filename, reason));
}

void ClientController::cancelActiveTransfers() {
  fileSendTimer_->stop();
  if (outgoingTransfer_ || activeDownload_) {
    setErrorText(tr("Se corto la conexion durante la transferencia. Vuelve a intentarlo."));
  }
  outgoingTransfer_.reset();
  // Lo recibido a medias se borra: el enlace sigue valiendo para repetirla.
  if (activeDownload_ && activeDownload_->usesMediaStore) {
#ifdef Q_OS_ANDROID
    finalizeMediaStoreWrite(/*keep=*/false);
#endif
  } else if (activeDownload_) {
    activeDownload_->file->remove();
  }
  activeDownload_.reset();
  setFileTransferStatus("");
  setFileTransferProgress(0.0);
}

Bytes ClientController::buildRegisterPayload(const std::string& username,
                                             const std::string& password) const {
  const auto& ex = crypto_.identity().exchangeKeys();
  const auto& ed = crypto_.identity().signingKeys();
  const auto& spk = crypto_.signedPrekey();

  Writer w;
  w.str(username);
  w.str(password);
  w.blob(ex.pk, crypto_box_PUBLICKEYBYTES);
  w.blob(ed.pk, crypto_sign_PUBLICKEYBYTES);
  w.blob(spk.pk, crypto_box_PUBLICKEYBYTES);
  w.blob(crypto_.signedPrekeySignature());
  return w.take();
}

void ClientController::registerAccount(const QString& hostAndPort, const QString& username,
                                       const QString& password) {
  setErrorText("");
  if (username.isEmpty() || password.size() < 8) {
    setErrorText(
        tr("El usuario no puede estar vacio y la contrasena necesita al menos 8 caracteres."));
    return;
  }
  startAuth(AuthAction::Register, hostAndPort, username, password);
}

void ClientController::login(const QString& hostAndPort, const QString& username,
                             const QString& password) {
  setErrorText("");
  startAuth(AuthAction::Login, hostAndPort, username, password);
}

void ClientController::startAuth(AuthAction action, const QString& hostAndPort,
                                 const QString& username, const QString& password) {
  if (busy_ || loggedIn_) return;
  if (hostAndPort.trimmed().isEmpty()) {
    setErrorText(tr("Escribe la direccion del servidor."));
    return;
  }
  setBusy(true);
  pendingAction_ = action;
  pendingUsername_ = username.trimmed().toStdString();
  pendingPassword_ = password.toStdString();
  // Siempre una conexion nueva: el servidor corta a los 20 s a quien se queda
  // sin iniciar sesion, y antes habia que escribirlo todo en ese tiempo.
  connectToServer(hostAndPort);
}

void ClientController::sendPendingAuth() {
  if (pendingAction_ == AuthAction::Register) {
    // Identidad nueva para cada cuenta: la que hubiera en memoria puede ser de
    // otra con la que se entro antes sin cerrar la app.
    crypto_ = templar::client::CryptoEngine();
    cryptoOwner_ = pendingUsername_;
    net_.sendFrame(MsgType::Register, buildRegisterPayload(pendingUsername_, pendingPassword_));
  } else if (pendingAction_ == AuthAction::Login) {
    Writer w;
    w.str(pendingUsername_);
    w.str(pendingPassword_);
    net_.sendFrame(MsgType::Login, w.take());
  }
}

void ClientController::cancelPendingAuth() {
  pendingAction_ = AuthAction::None;
  sodium_memzero(pendingPassword_.data(), pendingPassword_.size());
  pendingPassword_.clear();
  setBusy(false);
}

void ClientController::onCertificateNeedsTrust(const QString& host, quint16 port,
                                               const QString& fingerprint, bool changed) {
  // Nada de reintentos hasta que el usuario decida.
  reconnectTimer_.stop();
  promptHost_ = host;
  promptPort_ = port;
  promptFingerprint_ = fingerprint;
  setStatusText(tr("Certificado sin confirmar."));
  // En grupos de 4, para poder compararla de un vistazo.
  QString pretty = fingerprint.toUpper();
  for (qsizetype i = pretty.size() - 4; i > 0; i -= 4) pretty.insert(i, ' ');
  emit certificatePrompt(host + ":" + QString::number(port), pretty, changed);
}

void ClientController::acceptCertificate() {
  if (promptFingerprint_.isEmpty()) return;
  setStatusText(tr("Conectando..."));
  net_.trustCertificateAndReconnect(promptHost_, promptPort_, promptFingerprint_);
  promptFingerprint_.clear();
}

void ClientController::rejectCertificate() {
  if (promptFingerprint_.isEmpty()) return;
  promptFingerprint_.clear();
  if (loggedIn_) endSession();
  cancelPendingAuth();
  setStatusText(tr("Desconectado"));
}

void ClientController::onNetConnected() {
  setConnected(true);
  reconnectTimer_.stop();
  if (!loggedIn_) {
    setStatusText(tr("Conectado."));
    logSystem(tr("Conectado."));
  }
#ifdef TEMPLAR_DEBUG_LOGGING
  // Build de diagnostico puntual -- ver phone/src/DebugLog.hpp. Se anuncia
  // aqui (no en el arranque) para que aparezca ya dentro del chat
  // "Sistema", que solo se ve tras iniciar sesion.
  logSystem(QStringLiteral("[DEBUG] Log detallado en: %1").arg(templar::phone::debugLogFilePath()));
#endif
  sendPendingAuth();
}

void ClientController::onNetDisconnected() {
  setConnected(false);
  if (loggedIn_) {
    beginReconnect();
    return;
  }
  setStatusText(tr("Desconectado"));
  if (busy_) {
    setErrorText(tr("El servidor cerro la conexion."));
    cancelPendingAuth();
  }
}

void ClientController::onNetError(const QString& message) {
  if (loggedIn_) {
    beginReconnect();
    return;
  }
  setStatusText(tr("Desconectado"));
  // Sin nada en marcha es el corte normal por no iniciar sesion: no debe
  // tapar el error que el usuario este leyendo.
  if (busy_) {
    setErrorText(message);
    cancelPendingAuth();
  }
}

// --- Reconexion ---
//
// loggedIn_ significa "hay una sesion abierta en la app" y sobrevive a los
// cortes: chats, historial y almacen local siguen en pantalla. online_ dice si
// ademas el servidor nos tiene dentro ahora mismo.

void ClientController::beginReconnect() {
  probeTimer_.stop();
  setConnected(false);
  if (online_) {
    setOnline(false);
    logConnection(tr("Conexion perdida. Reconectando..."));
    cancelActiveTransfers();
    outbox_.pause();
    conversations_.setAllPeersOffline();
  }
  if (reconnectTimer_.isActive() || !promptFingerprint_.isEmpty()) return;
  constexpr int kSteps = static_cast<int>(std::size(kReconnectDelaysMs));
  reconnectTimer_.start(kReconnectDelaysMs[std::min(reconnectAttempt_, kSteps - 1)]);
  ++reconnectAttempt_;
  setStatusText(tr("Sin conexion. Reconectando..."));
}

void ClientController::reconnectNow() {
  if (!loggedIn_ || online_ || !promptFingerprint_.isEmpty()) return;
  reconnectTimer_.stop();
  pendingAction_ = AuthAction::Login;
  pendingUsername_ = myUsername_;
  pendingPassword_ = sessionPassword_;
  net_.connectToServer(host_, port_);
}

void ClientController::checkConnectionNow() {
  if (!loggedIn_) return;
  if (!online_) {
    // Solo si se estaba esperando: con un intento en marcha, reiniciarlo lo
    // retrasaria.
    if (reconnectTimer_.isActive()) {
      reconnectAttempt_ = 0;
      reconnectNow();
    }
    return;
  }
  if (probeTimer_.isActive()) return;
  // El protocolo no tiene ping: se pregunta por uno mismo, que cualquier
  // version del servidor contesta. Cualquier frame que llegue vale de prueba.
  probeTimer_.start();
  Writer w;
  w.str(myUsername_);
  net_.sendFrame(MsgType::LookupUser, w.take());
}

void ClientController::onAppForeground() {
  checkConnectionNow();
  if (loggedIn_ && !activeConversationKey_.isEmpty()) {
    clearUnread(activeConversationKey_.toStdString());
    publishOpenConversation();
  }
  openRequestedConversation();
}

void ClientController::resumeSession() {
  reconnectAttempt_ = 0;
  reconnectTimer_.stop();
  cancelPendingAuth();
  setOnline(true);
  setErrorText("");
  setStatusText(tr("Conectado como %1.").arg(username()));
  logConnection(tr("Conexion recuperada."));
  // El servidor olvida las suscripciones al cortar, y manda otra vez las
  // invitaciones pendientes.
  pendingInvites_.clear();
  emit pendingInvitesChanged();
  for (const QString& peer : conversations_.peerKeys()) {
    if (!peer.isEmpty() && peer != username()) subscribePresence(peer);
  }
  ensureOneTimePrekeys();
  registerWatch();
  outbox_.resume();
}

void ClientController::endSession() {
  unregisterWatch();
  requestedConversation_.clear();
  reconnectTimer_.stop();
  probeTimer_.stop();
  reconnectAttempt_ = 0;
  setOnline(false);
  setLoggedIn(false);
  setStatusText(tr("Desconectado"));
  localStore_.lock();
  sodium_memzero(sessionPassword_.data(), sessionPassword_.size());
  sessionPassword_.clear();
  stopBackgroundConnectionService();
  cancelReply();
  outbox_.clear();
  cancelActiveTransfers();
  setErrorText("");

  // ClientController es un unico objeto que vive mientras dure la app --
  // sobrevive a un logout. Sin esto, los chats/historial/grupos de la cuenta
  // anterior se quedaban pegados en pantalla al iniciar sesion despues con
  // una cuenta distinta (bug real reportado).
  setUsername("");
  pendingChatLookups_.clear();
  conversations_.clear();
  conversationHistory_.clear();
  conversations_.upsert(QString::fromLatin1(kSystemKey), tr("Sistema"), false);
  conversations_.setOnline(QString::fromLatin1(kSystemKey), true);
  knownGroupKeys_.clear();
  history_.setLines({});
  activeConversationKey_ = QString();
  pendingGroupInvitees_.clear();
  pendingInvites_.clear();
  emit pendingInvitesChanged();
  unreadCounts_.clear();
}

void ClientController::onFrameReceived(MsgType type, Bytes payload) {
  probeTimer_.stop();  // ha llegado algo: la conexion esta viva
  try {
    switch (type) {
      case MsgType::RegisterOk: {
        setErrorText("");
        setStatusText(tr("Registro exitoso. Iniciando sesion..."));
        logSystem(tr("Registro exitoso como %1.").arg(QString::fromStdString(pendingUsername_)));

        // Una cuenta recien registrada NUNCA debe heredar el almacen local
        // de una cuenta anterior con el mismo nombre de usuario -- ver el
        // comentario de resetAndUnlock en LocalStore.hpp.
        try {
          localStore_.resetAndUnlock(pendingUsername_, pendingPassword_);

          PersistedIdentity toSave;
          toSave.ed = crypto_.identity().signingKeys();
          toSave.x = crypto_.identity().exchangeKeys();
          toSave.signedPrekey = crypto_.signedPrekey();
          toSave.signedPrekeySig = crypto_.signedPrekeySignature();
          localStore_.saveIdentity(toSave);
          localStore_.lock();  // todavia no hemos iniciado sesion de verdad
        } catch (const std::exception&) {
          // Un fallo guardando el almacen local no debe impedir que el
          // registro en el servidor cuente como exitoso.
        }
        pendingAction_ = AuthAction::Login;
        sendPendingAuth();
        break;
      }
      case MsgType::RegisterErr: {
        Reader r(payload);
        QString reason = QString::fromStdString(r.str());
        cancelPendingAuth();
        setErrorText(reason);
        logSystem(tr("Error de registro: %1").arg(reason));
        break;
      }
      case MsgType::LoginOk: {
        if (online_ || pendingAction_ != AuthAction::Login) break;
        if (loggedIn_) {
          resumeSession();
          break;
        }
        QSettings settings;
        settings.setValue("lastServerAddress", serverAddress_);
        settings.setValue("lastUsername", QString::fromStdString(pendingUsername_));
        sessionPassword_ = pendingPassword_;
        if (cryptoOwner_ != pendingUsername_) {
          // Identidad y sesiones de otra cuenta usada antes sin cerrar la app:
          // cifrar con ellas mezclaria las dos.
          crypto_ = templar::client::CryptoEngine();
          cryptoOwner_ = pendingUsername_;
        }
        setUsername(pendingUsername_);
        setErrorText("");
        setLoggedIn(true);
        setOnline(true);
        startBackgroundConnectionService();
        logSystem(tr("Sesion iniciada como %1.").arg(QString::fromStdString(myUsername_)));

        // Se registra ANTES de loadHistoryFromStore() (mas abajo) para que
        // siempre quede como segunda entrada fija, justo despues de
        // "Sistema" -- upsert no reordena nada despues de la primera vez
        // que se anade una clave.
        conversations_.upsert(QString::fromStdString(myUsername_), tr("Tú"), false);
        // Siempre "en linea" -- eres tu mismo, mismo criterio de
        // simplicidad que kSystemKey de arriba.
        conversations_.setOnline(QString::fromStdString(myUsername_), true);

        // Un almacen ilegible no debe dejar la app a medio entrar.
        UnlockResult unlockResult = UnlockResult::WrongPassword;
        try {
          unlockResult = localStore_.unlock(myUsername_, sessionPassword_);
        } catch (const std::exception& e) {
          logSystem(QString::fromUtf8(e.what()));
        }
        cancelPendingAuth();

        if (unlockResult == UnlockResult::WrongPassword) {
          QString msg =
              tr("Sesion iniciada, pero no se pudo desbloquear el almacen local (¿cambiaste la "
                 "contrasena desde otro dispositivo?).");
          setStatusText(msg);
          logSystem(msg);
        } else if (unlockResult == UnlockResult::LoadedExisting) {
          try {
            auto persisted = localStore_.loadIdentity();
            if (persisted) {
              templar::crypto::Identity restoredIdentity(persisted->ed, persisted->x);
              crypto_.restoreIdentity(restoredIdentity, persisted->signedPrekey,
                                      persisted->signedPrekeySig);
            }
            for (const std::string& peer : localStore_.listSessionPeers()) {
              auto session = localStore_.loadSession(peer);
              if (session) crypto_.importSession(peer, *session);
            }
            // De versiones anteriores a la ficha del chat.
            for (const auto& old : localStore_.loadPendingBlobDownloads()) {
              AttachmentRecord rec;
              rec.conversationKey = old.originKey;
              rec.who = old.sender;
              rec.filename = old.filename;
              rec.fileSize = old.fileSize;
              rec.blobId = old.blobId;
              rec.fileKey = old.fileKey;
              rec.fileHeader = old.fileHeader;
              localStore_.addAttachment(rec);
              localStore_.deletePendingBlobDownload(old.blobId);
            }
            loadHistoryFromStore();

            // Solo actualiza el modelo para conversaciones YA listadas
            // aqui (los chats 1-a-1, que loadHistoryFromStore acaba de
            // listar) -- para un grupo, cuyo MyGroups todavia no ha
            // llegado, se aplica mas abajo en ese mismo caso (ver
            // MsgType::MyGroups), igual que updateSidebarUnreadStyle en
            // el escritorio.
            unreadCounts_ = localStore_.loadUnreadCounts();
            for (const auto& [key, count] : unreadCounts_) {
              conversations_.setUnreadCount(QString::fromStdString(key), count);
            }

            setStatusText(tr("Conectado como %1 (almacen local restaurado).")
                              .arg(QString::fromStdString(myUsername_)));
            logSystem(tr("Almacen local desbloqueado: identidad, sesiones e historial restaurados."));
          } catch (const std::exception& e) {
            QString msg = tr("Sesion iniciada, pero fallo restaurando el almacen local: %1")
                              .arg(QString::fromUtf8(e.what()));
            setStatusText(msg);
            logSystem(msg);
          }
        } else {  // CreatedNew
          PersistedIdentity toSave;
          toSave.ed = crypto_.identity().signingKeys();
          toSave.x = crypto_.identity().exchangeKeys();
          toSave.signedPrekey = crypto_.signedPrekey();
          toSave.signedPrekeySig = crypto_.signedPrekeySignature();
          localStore_.saveIdentity(toSave);
          setStatusText(tr("Conectado como %1.").arg(QString::fromStdString(myUsername_)));
        }
        ensureOneTimePrekeys();
        registerWatch();

        emit loginSucceeded();
        break;
      }
      case MsgType::LoginErr: {
        Reader r(payload);
        QString reason = QString::fromStdString(r.str());
        // Rechazado al reconectar: la cuenta ya no vale o hay demasiados
        // intentos. Insistir solo empeoraria lo segundo.
        if (loggedIn_) endSession();
        cancelPendingAuth();
        setErrorText(reason);
        logSystem(tr("Error de inicio de sesion: %1").arg(reason));
        break;
      }
      case MsgType::PresenceUpdate: {
        Reader r(payload);
        std::string peerUsername = r.str();
        bool online = r.u8() != 0;
        conversations_.setOnline(QString::fromStdString(peerUsername), online);
        break;
      }
      case MsgType::GroupCreated: {
        Reader r(payload);
        std::string groupId = r.str();
        std::string name = r.str();
        QString qGroupId = QString::fromStdString(groupId);
        QString myself = QString::fromStdString(myUsername_);
        conversations_.upsert(qGroupId, QString::fromStdString(name), /*isGroup=*/true);
        // Quien crea el grupo queda de admin y unico miembro inicial en el
        // servidor -- los invitados aparecen en members_ solo al llegar su
        // GroupMemberJoined respectivo, no antes.
        conversations_.setGroupInfo(qGroupId, myself, {myself});
        knownGroupKeys_.insert(groupId);
        if (localStore_.isUnlocked()) {
          try {
            localStore_.rememberGroupKey(groupId);
          } catch (const std::exception&) {
          }
        }
        for (const QString& invitee : pendingGroupInvitees_) {
          Writer iw;
          iw.str(groupId);
          iw.str(invitee.toStdString());
          net_.sendFrame(MsgType::InviteToGroup, iw.take());
        }
        pendingGroupInvitees_.clear();
        break;
      }
      case MsgType::LookupUserResult: {
        Reader r(payload);
        QString username = QString::fromStdString(r.str());
        bool exists = r.u8() != 0;
        if (!pendingChatLookups_.remove(username)) break;
        templar::phone::debugLog(
            QStringLiteral("LookupUserResult: %1 exists=%2").arg(username).arg(exists));
        if (exists) {
          bool isNew = conversations_.upsert(username, username, /*isGroup=*/false);
          templar::phone::debugLog(
              QStringLiteral("startChat: upsert(%1) devolvio isNew=%2").arg(username).arg(isNew));
          if (isNew) subscribePresence(username);
          emit openConversationRequested(username, username, false);
        } else {
          setErrorText(tr("El usuario '%1' no existe.").arg(username));
        }
        break;
      }
      case MsgType::GroupErr: {
        Reader r(payload);
        r.str();  // contexto ("create"/"invite"/...) -- no se distingue todavia en la UI movil
        setErrorText(QString::fromStdString(r.str()));
        break;
      }
      case MsgType::MyGroups: {
        Reader r(payload);
        uint32_t count = r.u32();
        QSet<QString> current;
        for (uint32_t i = 0; i < count; ++i) {
          std::string groupId = r.str();
          std::string name = r.str();
          std::string admin = r.str();
          uint32_t memberCount = r.u32();
          QStringList members;
          members.reserve(static_cast<int>(memberCount));
          for (uint32_t j = 0; j < memberCount; ++j) members << QString::fromStdString(r.str());
          QString qGroupId = QString::fromStdString(groupId);
          current.insert(qGroupId);
          conversations_.upsert(qGroupId, QString::fromStdString(name), /*isGroup=*/true);
          conversations_.setGroupInfo(qGroupId, QString::fromStdString(admin), members);
          refreshPreview(groupId);
          knownGroupKeys_.insert(groupId);
          // Al iniciar sesion el grupo se lista aqui por primera vez: hay que
          // ponerle el contador que se cargo en LoginOk.
          auto ucIt = unreadCounts_.find(groupId);
          if (ucIt != unreadCounts_.end() && ucIt->second > 0) {
            conversations_.setUnreadCount(qGroupId, ucIt->second);
          }
          if (localStore_.isUnlocked()) {
            try {
              localStore_.rememberGroupKey(groupId);
            } catch (const std::exception&) {
            }
          }
        }
        conversations_.removeGroupsExcept(current);
        for (const QString& g : current) emit groupInfoChanged(g);
        break;
      }
      case MsgType::GroupMemberJoined: {
        Reader r(payload);
        QString groupId = QString::fromStdString(r.str());
        QString joined = QString::fromStdString(r.str());
        conversations_.addMember(groupId, joined);
        emit groupInfoChanged(groupId);
        break;
      }
      case MsgType::GroupMemberKicked: {
        Reader r(payload);
        QString groupId = QString::fromStdString(r.str());
        QString kicked = QString::fromStdString(r.str());
        if (kicked == QString::fromStdString(myUsername_)) {
          conversations_.removeEntry(groupId);
          emit removedFromGroup(groupId);
        } else {
          conversations_.removeMember(groupId, kicked);
          emit groupInfoChanged(groupId);
        }
        break;
      }
      case MsgType::GroupMemberLeft: {
        Reader r(payload);
        QString groupId = QString::fromStdString(r.str());
        QString left = QString::fromStdString(r.str());
        QString currentAdmin = QString::fromStdString(r.str());
        conversations_.removeMember(groupId, left);
        conversations_.setAdmin(groupId, currentAdmin);
        emit groupInfoChanged(groupId);
        break;
      }
      case MsgType::PrekeyBundle: {
        outbox_.handleBundle(payload);
        break;
      }
      case MsgType::PrekeyBundleErr: {
        Reader r(payload);
        outbox_.handleBundleError(QString::fromStdString(r.str()));
        break;
      }
      case MsgType::UploadBlobBeginOk: {
        if (!outgoingTransfer_) break;
        Reader r(payload);
        outgoingTransfer_->blobId = r.str();
        fileSendTimer_->start(5);  // ya tenemos blobId, ahora si se puede empezar a mandar
        break;
      }
      case MsgType::UploadBlobBeginErr: {
        Reader r(payload);
        setErrorText(
            tr("No se pudo empezar a subir el archivo: %1").arg(QString::fromStdString(r.str())));
        outgoingTransfer_.reset();
        setFileTransferStatus("");
        break;
      }
      case MsgType::UploadBlobEndOk:
        sendBlobPointerAndFinish();
        break;
      case MsgType::UploadBlobEndErr: {
        Reader r(payload);
        setErrorText(
            tr("Fallo terminando de subir el archivo: %1").arg(QString::fromStdString(r.str())));
        outgoingTransfer_.reset();
        setFileTransferStatus("");
        break;
      }
      case MsgType::BlobData: {
        Reader r(payload);
        std::string blobId = r.str();
        Bytes chunk = r.blob();
        onBlobDataReceived(blobId, chunk);
        break;
      }
      case MsgType::BlobEnd: {
        Reader r(payload);
        std::string blobId = r.str();
        onBlobEndReceived(blobId);
        break;
      }
      case MsgType::BlobNotFound: {
        Reader r(payload);
        std::string blobId = r.str();
        std::string reason = r.str();
        onBlobNotFound(blobId, QString::fromStdString(reason));
        break;
      }
      case MsgType::DeliverMsg: {
        Reader r(payload);
        uint32_t mailboxId = r.u32();
        std::string sender = r.str();
        bool isFirst = r.u8() != 0;
        Bytes senderIdentityPkX25519 = r.blob();
        Bytes senderEphemeralPk = r.blob();
        Bytes ciphertext = r.blob();
        Bytes usedOneTimePrekeyPub = r.blob();
        auto sentAt = static_cast<qint64>(r.u64());

        // El descifrado/procesado va en su PROPIO try -- si falla (sesion
        // desincronizada, mensaje corrupto, o un reenvio del servidor de
        // un mensaje que ya procesamos en un login anterior, ver
        // Router::flushMailbox en el servidor), el Ack de mas abajo tiene
        // que mandarse IGUAL. Si no, el servidor considera el mensaje
        // "pendiente" para siempre y lo reenvia en cada login futuro,
        // fallando exactamente igual cada vez -- un mensaje irrecuperable
        // se queda atascado en un bucle infinito en vez de descartarse.
        try {
          Bytes plaintext;
          if (isFirst) {
            auto otpk = takeMatchingOneTimePrekey(usedOneTimePrekeyPub);
            plaintext = crypto_.decryptFirst(sender, senderIdentityPkX25519, senderEphemeralPk,
                                             ciphertext, otpk ? &*otpk : nullptr);
          } else {
            plaintext = crypto_.decryptNext(sender, ciphertext);
          }

          DecodedPayload decoded = MessagePayload::decode(plaintext);
          switch (decoded.kind) {
            case PayloadKind::Text:
            case PayloadKind::TextReply: {
              trySaveSession(sender);
              QString qsender = QString::fromStdString(sender);
              bool isNew = conversations_.upsert(qsender, qsender, /*isGroup=*/false);
              if (isNew) subscribePresence(qsender);
              logChat(sender, /*Peer=*/2, qsender, QString::fromStdString(decoded.text),
                     /*rawHtml=*/false, /*persistText=*/QString(), sentAt,
                     QString::fromStdString(decoded.replyToSender),
                     QString::fromStdString(decoded.replyToText));
              if (!isBeingRead(qsender)) markUnread(sender);
              notifyMessage(mailboxId, sender, qsender, sender);
              break;
            }
            case PayloadKind::FileBlobPointer:
              trySaveSession(sender);
              if (conversations_.upsert(QString::fromStdString(sender),
                                        QString::fromStdString(sender), /*isGroup=*/false)) {
                subscribePresence(QString::fromStdString(sender));
              }
              onFileBlobPointerReceived(sender, sender, decoded.blobId,
                                       QString::fromStdString(decoded.filename),
                                       decoded.fileSize, decoded.fileKey, decoded.fileHeader,
                                       sentAt);
              notifyMessage(mailboxId, sender, QString::fromStdString(sender), sender);
              break;
            case PayloadKind::FileMeta:
            case PayloadKind::FileChunk:
            case PayloadKind::FileEnd:
              // Formato viejo (archivo trocito a trocito por el Double
              // Ratchet) -- ya no se genera, pero un mensaje de este tipo
              // podria seguir en el buzon de alguien que no ha hecho login
              // desde antes del cambio. Se ignora sin romper nada (llegar
              // aqui solo significa perder ese archivo concreto, no el resto
              // de la conversacion).
              trySaveSession(sender);
              break;
          }
        } catch (const std::exception& e) {
          setErrorText(tr("No se pudo descifrar un mensaje de '%1': %2")
                           .arg(QString::fromStdString(sender), QString::fromUtf8(e.what())));
        }

        Writer ack;
        ack.u32(mailboxId);
        net_.sendFrame(MsgType::Ack, ack.take());
        break;
      }
      case MsgType::DeliverGroupMsg: {
        Reader r(payload);
        uint32_t mailboxId = r.u32();
        std::string groupId = r.str();
        std::string sender = r.str();
        bool isFirst = r.u8() != 0;
        Bytes senderIdentityPkX25519 = r.blob();
        Bytes senderEphemeralPk = r.blob();
        Bytes ciphertext = r.blob();
        Bytes usedOneTimePrekeyPub = r.blob();
        auto sentAt = static_cast<qint64>(r.u64());

        // Mismo motivo que en DeliverMsg de arriba: el Ack tiene que
        // mandarse pase lo que pase con el descifrado, o el servidor
        // reintenta este mensaje en bucle en cada login futuro.
        try {
          Bytes plaintext;
          if (isFirst) {
            auto otpk = takeMatchingOneTimePrekey(usedOneTimePrekeyPub);
            plaintext = crypto_.decryptFirst(sender, senderIdentityPkX25519, senderEphemeralPk,
                                             ciphertext, otpk ? &*otpk : nullptr);
          } else {
            plaintext = crypto_.decryptNext(sender, ciphertext);
          }
          trySaveSession(sender);

          DecodedPayload decoded = MessagePayload::decode(plaintext);
          if (decoded.kind == PayloadKind::Text || decoded.kind == PayloadKind::TextReply) {
            logChat(groupId, /*Peer=*/2, QString::fromStdString(sender),
                   QString::fromStdString(decoded.text), /*rawHtml=*/false,
                   /*persistText=*/QString(), sentAt, QString::fromStdString(decoded.replyToSender),
                   QString::fromStdString(decoded.replyToText));
            if (!isBeingRead(QString::fromStdString(groupId))) markUnread(groupId);
            QString qGroupId = QString::fromStdString(groupId);
            notifyMessage(mailboxId, groupId, conversations_.nameOf(qGroupId), sender);
          } else if (decoded.kind == PayloadKind::FileBlobPointer) {
            onFileBlobPointerReceived(groupId, sender, decoded.blobId,
                                     QString::fromStdString(decoded.filename), decoded.fileSize,
                                     decoded.fileKey, decoded.fileHeader, sentAt);
            QString qGroupId = QString::fromStdString(groupId);
            notifyMessage(mailboxId, groupId, conversations_.nameOf(qGroupId), sender);
          }
          // FileMeta/FileChunk/FileEnd (formato viejo): se ignoran, ver el
          // comentario equivalente en el case DeliverMsg.
        } catch (const std::exception& e) {
          setErrorText(tr("No se pudo descifrar un mensaje de grupo de '%1': %2")
                           .arg(QString::fromStdString(sender), QString::fromUtf8(e.what())));
        }

        Writer ack;
        ack.u32(mailboxId);
        net_.sendFrame(MsgType::Ack, ack.take());
        break;
      }
      case MsgType::SetWatchOk: {
        Reader r(payload);
        // El usuario ha podido desactivarlos mientras llegaba la respuesta.
        if (r.u8() == 0 || !loggedIn_ || !backgroundAlerts()) break;
#ifdef Q_OS_ANDROID
        QJniObject::callStaticMethod<void>(kWatchConfig, "activate",
                                           "(Landroid/content/Context;)V",
                                           androidContext().object());
#endif
        break;
      }
      case MsgType::GroupInvite: {
        Reader r(payload);
        uint32_t inviteId = r.u32();
        r.str();  // groupId: no hace falta guardarlo, Accept/RejectGroupInvite solo mandan inviteId
        std::string groupName = r.str();
        std::string inviter = r.str();

        QVariantMap entry;
        entry["inviteId"] = static_cast<quint32>(inviteId);
        entry["groupName"] = QString::fromStdString(groupName);
        entry["inviter"] = QString::fromStdString(inviter);
        pendingInvites_.push_back(entry);
        emit pendingInvitesChanged();
        break;
      }
      default:
        break;
    }
  } catch (const std::exception& e) {
    setErrorText(tr("Error procesando mensaje del servidor: %1").arg(QString::fromUtf8(e.what())));
  }
  if (type == MsgType::LoginOk || !requestedConversation_.isEmpty()) openRequestedConversation();
}

}  // namespace templar::phone
