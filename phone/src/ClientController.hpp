#pragma once

#include <sodium.h>

#include <QFile>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#ifdef Q_OS_ANDROID
#include <jni.h>
#endif

#include "ChatHistoryModel.hpp"
#include "ConversationListModel.hpp"
#include "LocalStore.hpp"
#include "MessagePayload.hpp"
#include "Messenger.hpp"
#include "NetworkManager.hpp"
#include "templar/Protocol.hpp"
#include "templar/crypto/FileCrypto.hpp"

namespace templar::phone {

// Backend puro (QObject normal, nada de Qt Widgets) que expone a QML lo
// mismo que MainWindow orquesta en el cliente de escritorio para conectar,
// registrar e iniciar sesion -- ver client/src/MainWindow.cpp
// (onConnectClicked/onRegisterClicked/onLoginClicked y los casos
// RegisterOk/RegisterErr/LoginOk/LoginErr de onFrameReceived) para el
// equivalente linea a linea. QML solo lee propiedades y llama a metodos
// invocables; toda la logica de red/cripto/persistencia vive aqui, no en
// las paginas .qml.
//
// Reusa tal cual NetworkManager/CryptoEngine/LocalStore de client/src/ --
// ninguna de las tres toca Qt Widgets, asi que no hizo falta adaptar nada.
class ClientController : public QObject {
  Q_OBJECT
  Q_PROPERTY(bool connected READ isConnected NOTIFY connectedChanged)
  // loggedIn: hay una sesion abierta en la app; sobrevive a los cortes de red.
  // online: ademas, el servidor nos tiene dentro ahora mismo.
  Q_PROPERTY(bool online READ isOnline NOTIFY onlineChanged)
  // Conectando, registrando o iniciando sesion.
  Q_PROPERTY(bool busy READ isBusy NOTIFY busyChanged)
  Q_PROPERTY(bool loggedIn READ isLoggedIn NOTIFY loggedInChanged)
  // Avisar de mensajes nuevos con la app cerrada (solo Android).
  Q_PROPERTY(bool backgroundAlerts READ backgroundAlerts WRITE setBackgroundAlerts NOTIFY
                 backgroundAlertsChanged)
  Q_PROPERTY(QString statusText READ statusText NOTIFY statusTextChanged)
  Q_PROPERTY(QString errorText READ errorText NOTIFY errorTextChanged)
  Q_PROPERTY(QString username READ username NOTIFY usernameChanged)
  // "host:puerto" ya normalizado (con el puerto por defecto aplicado si no
  // se escribio ninguno) -- lo que de verdad se le pidio a NetworkManager,
  // no el texto en crudo que haya escrito el usuario. Vacio mientras no se
  // haya intentado conectar todavia.
  Q_PROPERTY(QString serverAddress READ serverAddress NOTIFY serverAddressChanged)
  // QObject* en vez del tipo concreto: es lo que QML/ListView esperan para
  // usarlo como "model" sin tener que registrar ConversationListModel como
  // tipo QML aparte.
  Q_PROPERTY(QObject* conversations READ conversationsObject CONSTANT)
  // Historial de la conversacion activa (ver setActiveConversation) --
  // mismo criterio de QObject* que conversations de arriba.
  Q_PROPERTY(QObject* history READ historyObject CONSTANT)
  // Invitaciones a grupo pendientes de aceptar/rechazar -- equivalente
  // movil del panel "Invitaciones pendientes" de la barra lateral en
  // escritorio (inviteList_ en MainWindow.hpp), pero como QVariantList de
  // QVariantMap {inviteId, groupName, inviter} en vez de
  // QListWidgetItem+userData, para que ChatListPage.qml lo muestre con un
  // Repeater normal.
  Q_PROPERTY(QVariantList pendingInvites READ pendingInvites NOTIFY pendingInvitesChanged)
  // Estado de la transferencia de archivo en curso (de entrada o de
  // salida, solo puede haber una a la vez -- ver outgoingTransfer_/
  // incomingTransfer_) -- equivalente movil de transferLabel_/
  // transferProgress_ en el escritorio. Texto vacio significa "sin
  // transferencia activa".
  // Este dispositivo es nuevo en la cuenta: el codigo que hay que escribir en
  // otro. Vacio si no se esta vinculando.
  Q_PROPERTY(QString linkCode READ linkCode NOTIFY linkCodeChanged)
  Q_PROPERTY(int linkDevicesOnline READ linkDevicesOnline NOTIFY linkCodeChanged)
  // Otro dispositivo que pide entrar en la cuenta: {id, name}; id 0 si ninguno.
  Q_PROPERTY(QVariantMap linkRequest READ linkRequest NOTIFY linkRequestChanged)
  // Los de la cuenta: {id, name, current, online, lastSeen}.
  Q_PROPERTY(QVariantList devices READ devices NOTIFY devicesChanged)
  Q_PROPERTY(QString fileTransferStatus READ fileTransferStatus NOTIFY fileTransferStatusChanged)
  Q_PROPERTY(double fileTransferProgress READ fileTransferProgress NOTIFY fileTransferProgressChanged)
  // Respuesta pendiente -- equivalente movil de hasPendingReply_/
  // pendingReplyToSender_/pendingReplyToText_ en MainWindow del escritorio.
  // ChatPage.qml los usa para mostrar la barra "Respondiendo a..." encima
  // del campo de mensaje.
  Q_PROPERTY(bool hasPendingReply READ hasPendingReply NOTIFY pendingReplyChanged)
  Q_PROPERTY(QString pendingReplySender READ pendingReplySender NOTIFY pendingReplyChanged)
  Q_PROPERTY(QString pendingReplyText READ pendingReplyText NOTIFY pendingReplyChanged)

 public:
  explicit ClientController(QObject* parent = nullptr);
  // Necesario para poder desconectar net_ ANTES de que empiecen a
  // destruirse el resto de miembros -- ver el comentario junto a la
  // implementacion en el .cpp.
  ~ClientController() override;

  bool isConnected() const { return connected_; }
  bool isLoggedIn() const { return loggedIn_; }
  bool isOnline() const { return online_; }
  bool isBusy() const { return busy_; }
  bool backgroundAlerts() const;
  void setBackgroundAlerts(bool value);
  QString statusText() const { return statusText_; }
  QString errorText() const { return errorText_; }
  QString username() const { return QString::fromStdString(myUsername_); }
  QString serverAddress() const { return serverAddress_; }
  QObject* conversationsObject() { return &conversations_; }
  QObject* historyObject() { return &history_; }
  QVariantList pendingInvites() const { return pendingInvites_; }
  QString linkCode() const { return linkCode_; }
  int linkDevicesOnline() const { return linkDevicesOnline_; }
  QVariantMap linkRequest() const;
  QVariantList devices() const;
  QString fileTransferStatus() const { return fileTransferStatus_; }
  double fileTransferProgress() const { return fileTransferProgress_; }
  bool hasPendingReply() const { return hasPendingReply_; }
  QString pendingReplySender() const { return pendingReplyToSender_; }
  QString pendingReplyText() const { return pendingReplyToText_; }

  // Cierra la sesion a proposito: olvida la contraseña y no reconecta.
  Q_INVOKABLE void disconnectFromServer();
  // Las dos conectan primero y siguen solas; tras registrarse se inicia sesion.
  Q_INVOKABLE void registerAccount(const QString& hostAndPort, const QString& username,
                                   const QString& password);
  Q_INVOKABLE void login(const QString& hostAndPort, const QString& username,
                         const QString& password);

  // Respuesta del usuario a certificatePrompt.
  Q_INVOKABLE void acceptCertificate();
  Q_INVOKABLE void rejectCertificate();

  Q_INVOKABLE void cancelLinking();
  // Se han perdido los demas dispositivos: la cuenta empieza con claves nuevas.
  Q_INVOKABLE void resetAccountKeys();
  // false si el codigo no es el que ensena el otro.
  Q_INVOKABLE bool approveLink(quint32 requestId, const QString& code);
  Q_INVOKABLE void rejectLink(quint32 requestId);
  Q_INVOKABLE void removeDevice(quint32 deviceId);

  Q_INVOKABLE void retryConnection() { checkConnectionNow(); }
  Q_INVOKABLE void copyText(const QString& text);
  Q_INVOKABLE void clearError() { setErrorText(QString()); }

  // Deja la app en segundo plano sin cerrarla (boton atras en la lista).
  Q_INVOKABLE void moveToBackground();

  // Ultimo servidor/usuario usados, recordados via QSettings para que
  // LoginPage.qml los precargue al abrir la app -- la contrasena NUNCA se
  // guarda aqui (ni en ningun otro sitio): la clave de cifrado del propio
  // LocalStore se deriva de ella, asi que guardarla dentro de algo que la
  // necesita para desbloquearse no tendria sentido, y hacerlo aparte
  // (Android Keystore) es una pieza de trabajo distinta y mayor, fuera de
  // alcance por ahora.
  Q_INVOKABLE QString rememberedServerAddress() const;
  Q_INVOKABLE QString rememberedUsername() const;
  // ¿Hay un vigilante que avise aunque la app no tenga la sesion abierta? Sigue
  // en marcha si solo se cerro la app; al cerrar sesion se retira.
  Q_INVOKABLE bool alertsArmed() const;
  // ¿Es la contraseña de la sesion abierta?
  Q_INVOKABLE bool checkPassword(const QString& password) const;

  // Anade un chat 1-a-1 a la lista (si no estaba ya) y se suscribe a su
  // presencia -- pero solo tras preguntar al servidor si el usuario existe
  // (LookupUser); si no existe, no se anade y se avisa con startChatFailed.
  Q_INVOKABLE void startChat(const QString& peerUsername);

  // Puente hacia DebugLog::debugLog() para QML -- no hace nada salvo en un
  // build compilado con -DTEMPLAR_DEBUG_LOGGING=ON (ver phone/CMakeLists.txt
  // y phone/src/DebugLog.hpp), asi que se puede llamar sin condicion desde
  // cualquier .qml sin que afecte al build normal.
  Q_INVOKABLE void debugLog(const QString& message);

  // Crea un grupo con `name` e invita a `inviteUsernames` en cuanto el
  // servidor confirma que existe (ver GroupCreated en onFrameReceived) --
  // mismo orden que MainWindow::onCreateGroupClicked/CreateGroupDialog.
  Q_INVOKABLE void createGroup(const QString& name, const QStringList& inviteUsernames);

  // Invita/expulsa a un miembro de un grupo ya existente -- mismo par de
  // acciones que addMemberButton_/kickButton_ en el escritorio
  // (MainWindow::onAddMemberClicked/onKickClicked), pero sin la
  // comprobacion de que soy admin: el servidor la aplica igualmente, y la
  // UI ya oculta estos botones a quien no lo sea (ver
  // ChatPage.qml::isGroupAdmin).
  Q_INVOKABLE void inviteToGroup(const QString& groupKey, const QString& username);
  Q_INVOKABLE void kickFromGroup(const QString& groupKey, const QString& username);

  // Cualquier miembro puede salir de un grupo, no solo el admin (si el
  // admin sale, el servidor promueve automaticamente al mas antiguo de los
  // que quedan -- ver GroupMemberLeft) -- mismo criterio que
  // MainWindow::onLeaveGroupClicked en el escritorio. Se refleja ya en la
  // UI sin esperar confirmacion del servidor, igual que alli.
  // Devuelve false si no hay conexion.
  Q_INVOKABLE bool leaveGroup(const QString& groupKey);

  // Lecturas puntuales para que QML decida que mostrar (botones +/- de
  // ChatPage.qml, lista de candidatos de KickMemberDialog.qml) sin tener
  // que exponer ConversationListModel entero como tipo QML aparte.
  Q_INVOKABLE QString groupAdmin(const QString& groupKey) const;
  Q_INVOKABLE QStringList groupMembers(const QString& groupKey) const;

  // Acepta/rechaza una invitacion a grupo (ver pendingInvites) -- mismo
  // par que AcceptGroupInvite/RejectGroupInvite en el escritorio
  // (respondToGroupInvite en MainWindow.cpp). Al aceptar, el servidor
  // manda un MyGroups solo a esta sesion con el grupo ya incluido -- no
  // hace falta actualizar conversations_ a mano aqui, el caso MyGroups de
  // onFrameReceived ya lo hace.
  Q_INVOKABLE void acceptGroupInvite(quint32 inviteId);
  Q_INVOKABLE void rejectGroupInvite(quint32 inviteId);

  // Fija que conversacion muestra `history` ahora mismo y recarga su
  // contenido desde memoria -- ChatPage.qml lo llama en
  // Component.onCompleted con su propio peerKey. Solo tiene sentido para
  // chats 1-a-1 por ahora (ver sendMessage).
  Q_INVOKABLE void setActiveConversation(const QString& key);

  // Se llama al salir de un chat (volver a ChatListPage) -- sin esto,
  // activeConversationKey_ se quedaba fijo en el ultimo chat abierto para
  // siempre (nada lo limpiaba al navegar hacia atras), asi que cualquier
  // mensaje nuevo de esa misma persona seguia contando como "ya la estas
  // viendo" -- ni marcaba no leido ni el contador volvia a aparecer, ni
  // aunque hubieras vuelto a la lista o cerrado la app del todo.
  Q_INVOKABLE void clearActiveConversation();

  // Manda un mensaje de texto a un chat 1-a-1 -- si ya hay sesion de
  // Double Ratchet con ese peer, cifra directo (encryptNext); si no, pide
  // su prekey bundle al servidor y completa el envio (X3DH/encryptFirst)
  // en cuanto llega (ver el caso PrekeyBundle en onFrameReceived). No
  // sirve para grupos -- ver sendGroupMessage.
  // Devuelve false si no se pudo aceptar (p.ej. sin conexion): el texto debe
  // seguir en el campo.
  Q_INVOKABLE bool sendMessage(const QString& peerKey, const QString& text);

  // Deslizar un mensaje (ver ChatPage.qml) llama a esto -- el siguiente
  // sendMessage/sendGroupMessage se manda como respuesta a `text` (una
  // COPIA recortada del mensaje original, no una referencia -- ver el
  // comentario de MessagePayload::TextReply) y se limpia solo al enviar o
  // al cambiar de conversacion (ver setActiveConversation/
  // clearActiveConversation).
  Q_INVOKABLE void startReply(const QString& sender, const QString& text);
  Q_INVOKABLE void cancelReply();

  // Manda un mensaje de texto a un grupo -- equivalente movil de
  // MainWindow::sendGroupMessage en el escritorio. El cifrado sigue siendo
  // puramente 1-a-1 (ver el comentario de SendGroupMsg en Protocol.hpp): se
  // manda un envio independiente por cada miembro, cada uno cifrado con la
  // sesion de Double Ratchet que ya exista (o se bootstree) con esa
  // persona. Ver OutboundQueue. Devuelve lo mismo que sendMessage.
  Q_INVOKABLE bool sendGroupMessage(const QString& groupKey, const QString& text);

  // Manda un archivo a un chat 1-a-1 o a un grupo -- equivalente movil de
  // MainWindow::startOutgoingFileTransfer. El archivo se cifra UNA vez con
  // una clave propia y se sube UNA vez al servidor como blob opaco; solo
  // un puntero pequeno (FileBlobPointer) viaja por el canal cifrado de
  // cada destinatario (o de cada miembro, en fan-out, si es un grupo) --
  // ver el comentario de UploadBlobBegin en Protocol.hpp. Ya no hace falta
  // que el destinatario este en linea: el puntero se pone en cola normal
  // si esta desconectado, igual que un mensaje de texto. Solo una
  // transferencia -- de entrada o de salida -- a la vez en toda la app.
  // fileUrl es la url que entrega FileDialog en QML (soporta content://
  // en Android ademas de file:// normal).
  Q_INVOKABLE void sendFile(const QString& peerKey, const QUrl& fileUrl);

  // Se llama al pulsar el enlace "Descargar" de un mensaje FileBlobPointer
  // en ChatPage.qml (ver ChatHistoryModel::RawHtmlRole). No hace nada si
  // blobId no esta en la tabla de adjuntos -- p.ej. si la app se
  // reinicio desde que llego el puntero (la clave solo vive en memoria a
  // proposito, ver el comentario junto a LocalStore::attachmentByBlob).
  Q_INVOKABLE void startBlobDownload(const QString& blobId);

  // Se llama al pulsar un enlace de un archivo adjuntado en el chat
  // CONTIGO MISMO (ver startSelfFileAttach) -- a diferencia de un
  // FileBlobPointer normal, esto no descarga nada, solo abre un archivo
  // que ya esta en el dispositivo. En Android usa FileProvider (mismo
  // mecanismo que CameraHelper.java) para poder pasarselo a otra app
  // (visor de PDF, galeria, etc.); en el resto de plataformas usa
  // QDesktopServices::openUrl directo.
  Q_INVOKABLE void openSelfFile(const QString& path);

  // Saca una foto con la app de camara del sistema (via CameraHelper.java/
  // TemplarActivity.java) y, si sale bien, la manda con el mismo sendFile()
  // de arriba -- mismas restricciones (1-a-1, peer online, sin
  // transferencia ya en curso), solo cambia de donde sale el archivo. No
  // hace nada en plataformas que no sean Android.
  Q_INVOKABLE void capturePhoto(const QString& peerKey);

  // Tres pasos para que el proceso sobreviva de verdad en segundo plano
  // en la mayoria de moviles (ConnectionService por si solo no basta en
  // muchos fabricantes -- ver BatteryOptimizationHelper.java). Ninguno
  // hace nada en plataformas que no sean Android (isIgnoring... devuelve
  // true, los otros dos no hacen nada).
  //
  // isIgnoringBatteryOptimizations(): si YA se concedio la excepcion
  // oficial de Android -- para no pedirle al usuario algo que ya tiene.
  Q_INVOKABLE bool isIgnoringBatteryOptimizations() const;
  // requestIgnoreBatteryOptimizations(): dialogo OFICIAL del sistema
  // (Settings.ACTION_REQUEST_IGNORE_BATTERY_OPTIMIZATIONS) -- funciona
  // igual en cualquier fabricante.
  Q_INVOKABLE void requestIgnoreBatteryOptimizations();
  // openManufacturerBatterySettings(): la pantalla PROPIA del fabricante
  // (autoarranque/sin restricciones en Xiaomi, Huawei, Oppo, Vivo,
  // OnePlus...) cuando existe, o los detalles genericos de la app si no
  // se reconoce el fabricante o su pantalla no esta donde se esperaba.
  Q_INVOKABLE void openManufacturerBatterySettings();

  // --- Ficha del chat (ChatInfoPage.qml) ---
  // Lo mas reciente primero. links: {url, who, own, timestamp}.
  Q_INVOKABLE QVariantList chatLinks(const QString& key) const;
  // {id, name, ext, size, who, own, timestamp, media, local}.
  Q_INVOKABLE QVariantList chatAttachments(const QString& key);
  // data:image/... o vacio si no hay miniatura.
  Q_INVOKABLE QString attachmentThumbnail(double id) const;
  // La abre si esta en el dispositivo y, si no, la descarga.
  Q_INVOKABLE void openAttachment(double id);

 signals:
  void attachmentsChanged(const QString& key);
  void connectedChanged();
  void loggedInChanged();
  void statusTextChanged();
  void errorTextChanged();
  void usernameChanged();
  void serverAddressChanged();
  // Distinta de loggedInChanged: se emite solo la vez que un login termina
  // bien, para que QML pueda navegar a ChatListPage sin tener que vigilar
  // `loggedIn` a mano con un Connections/onLoggedInChanged.
  void loginSucceeded();
  // El servidor (o el almacen local) ha rechazado las credenciales.
  void authRejected();
  void onlineChanged();
  void busyChanged();
  void backgroundAlertsChanged();
  // El servidor presenta un certificado autofirmado sin confirmar (changed =
  // distinto del recordado). No se conecta hasta acceptCertificate().
  void certificatePrompt(const QString& server, const QString& fingerprint, bool changed);
  // Hay que mostrar este chat (lo acaba de crear el usuario).
  // startChat() no ha podido abrir el chat; el motivo, para el dialogo.
  void startChatFailed(const QString& reason);
  void openConversationRequested(const QString& key, const QString& name, bool isGroup);
  void removedFromGroup(const QString& groupKey);

  // Admin y/o miembros de `groupKey` acaban de cambiar (alguien se unio,
  // fue expulsado, salio, o el admin se reasigno). ChatPage.qml escucha
  // esto para refrescar isGroupAdmin en caliente, ya que ese valor se lee
  // con groupAdmin()/groupMembers() (llamadas puntuales, no propiedades
  // NOTIFYables) y QML no detectaria el cambio por si solo.
  void groupInfoChanged(const QString& groupKey);
  void pendingInvitesChanged();
  void linkCodeChanged();
  void linkRequestChanged();
  void devicesChanged();
  void fileTransferStatusChanged();
  void fileTransferProgressChanged();
  void pendingReplyChanged();

 private slots:
  void onNetConnected();
  void onNetDisconnected();
  void onNetError(const QString& message);
  void onCertificateNeedsTrust(const QString& host, quint16 port, const QString& fingerprint,
                               bool changed);
  void onFrameReceived(templar::proto::MsgType type, templar::proto::Bytes payload);
  // Conectado a fileSendTimer_->timeout() -- lee y manda un fragmento de
  // outgoingTransfer_ cada vez, equivalente movil de
  // MainWindow::sendNextFileChunk.
  void sendNextFileChunk();

 private:
  // Clave de la conversacion "Sistema" -- equivalente movil de
  // MainWindow::kSystemKey en el escritorio. Hay que volver a registrarla
  // tras cada endSession(), que vacia conversations_.
  static constexpr const char* kSystemKey = "";

  void setConnected(bool value);
  void setLoggedIn(bool value);
  void setOnline(bool value);
  void setBusy(bool value);
  // false (y aviso en pantalla) si ahora mismo no hay conexion.
  bool requireOnline();

  // --- Conexion y sesion -- ver el bloque "Reconexion" del .cpp ---
  enum class AuthAction { None, Register, Login };
  void connectToServer(const QString& hostAndPort);
  void startAuth(AuthAction action, const QString& hostAndPort, const QString& username,
                 const QString& password);
  void sendPendingAuth();
  void cancelPendingAuth();
  void beginReconnect();
  void reconnectNow();
  // Reintenta ya, o comprueba que la conexion que parece viva lo este.
  void checkConnectionNow();
  void onAppForeground();
  void resumeSession();
  void endSession();
  void connectMessenger();
  void onLoggedIn(bool resumed);
  void onMessage(const templar::client::Messenger::Message& message);
  void onSendFailed(const std::string& to, templar::client::OutboundQueue::Failure failure,
                    const QString& detail);
  // La linea con la que se ensena un archivo. Vacia si el puntero no es valido.
  QString rememberFile(const templar::client::Messenger::Message& message);
  void removeInvite(quint32 inviteId);
  void setLinkCode(const QString& code, int devicesOnline = 0);
  void removeLinkRequest(quint32 requestId);
  void setStatusText(const QString& text);
  void setErrorText(const QString& text);
  void setUsername(const std::string& value);
  void setServerAddress(const QString& value);
  void subscribePresence(const QString& peerUsername);
  void respondToGroupInvite(quint32 inviteId, bool accept);

  // Mismo par que markUnread/clearUnread en el escritorio -- incrementa/
  // limpia el contador tanto en memoria (unreadCounts_, para grupos que
  // todavia no estan listados en conversations_) como en el modelo (para
  // que ChatListPage.qml lo pinte) y en LocalStore (para que sobreviva a
  // cerrar la app).
  void markUnread(const std::string& key);
  // tell: avisar a los demas dispositivos propios de que se ha leido.
  void clearUnread(const std::string& key, bool tell = true);

  // Anade `line` al historial en memoria de `peerKey`, la persiste en
  // LocalStore, y si esa conversacion es la activa la refleja tambien en
  // `history_` en caliente -- equivalente movil de MainWindow::logChat.
  // persistText: si no esta vacio, es lo que se guarda en LocalStore EN
  // VEZ de `text` -- solo hace falta cuando text es HTML crudo
  // (rawHtml=true) cuyo enlace ya no funcionara tras un reinicio (ver
  // LocalStore::attachmentByBlob), para no dejar markup sin escapar en el
  // historial recargado.
  // timestamp: 0 (por defecto) usa la hora actual -- se fija explicito solo
  // al procesar un DeliverMsg/DeliverGroupMsg, con la hora real de envio
  // que manda el servidor (campo sentAt), para que un mensaje recibido de
  // alguien desconectado muestre cuando se mando, no cuando se entrego.
  // replyToSender/replyToText: vacios si no responde a nada -- ver
  // ChatHistoryModel::ChatLine::replyToSender.
  void logChat(const std::string& peerKey, int kind, const QString& who, const QString& text,
              bool rawHtml = false, const QString& persistText = QString(), qint64 timestamp = 0,
              const QString& replyToSender = QString(), const QString& replyToText = QString(),
              const std::string& uid = std::string());
  // Anade una linea a la conversacion "Sistema" -- equivalente movil de
  // MainWindow::logSystem. Solo se llama para eventos importantes
  // (conectar/desconectar/login/registro/errores), no para cada
  // setStatusText/setErrorText que ya existe en el codigo.
  void logSystem(const QString& text);
  // Igual, para cortes y reconexiones: no se guarda en el historial.
  void logConnection(const QString& text);
  void showLine(const std::string& key, const ChatLine& line);
  // Ultimo mensaje y hora en la lista de chats.
  void refreshPreview(const std::string& key);

  // Codifica el texto tecleado como Text o TextReply segun haya o no una
  // respuesta pendiente -- equivalente movil de
  // MainWindow::encodeOutgoingText.
  templar::proto::Bytes encodeOutgoingText(const std::string& text) const;

  // Adjuntar un archivo en el chat CONTIGO MISMO (peer == myUsername_) no
  // pasa por el servidor -- se copia a una carpeta propia de la app (para
  // que sobreviva aunque el original se mueva o se borre) y se deja un
  // enlace que lo abre con la app del sistema via FileProvider (ver
  // FileOpenHelper.java) -- equivalente movil de
  // MainWindow::startSelfFileAttach.
  void startSelfFileAttach(const QUrl& fileUrl);

  // Repuebla conversations_/conversationHistory_ desde LocalStore tras un
  // login con almacen existente -- equivalente movil de
  // MainWindow::loadHistoryFromStore. Los grupos conocidos (via
  // loadKnownGroupKeys) se saltan aqui porque MyGroups ya los repuebla por
  // su cuenta con nombre/admin/miembros frescos del servidor.
  void loadHistoryFromStore();

  // --- Transferencia de archivos -- equivalentes moviles uno a uno de las
  // funciones homonimas en MainWindow.cpp del escritorio (ver el
  // comentario de sendFile para el mecanismo). ---
  void sendBlobPointerAndFinish();
  // Apunta el archivo en la ficha del chat, con miniatura si `image` lo es.
  int64_t rememberAttachment(templar::client::AttachmentRecord rec, QIODevice* image);
  // ownAttachment: ver OutgoingTransfer.
  void beginUpload(const QString& path, const QString& filename, const std::string& peer,
                   bool isGroup, int64_t ownAttachment);
  void startAttachmentDownload(const templar::client::AttachmentRecord& rec);
  // false si la copia local ya no existe o nada sabe abrirla.
  bool openLocalRef(const QString& ref);
  void onBlobDataReceived(const std::string& blobId, const templar::proto::Bytes& chunk);
  void onBlobEndReceived(const std::string& blobId);
  void onBlobNotFound(const std::string& blobId, const QString& reason);
  void cancelActiveTransfers();
  void setFileTransferStatus(const QString& status);
  void setFileTransferProgress(double value);

  // --- Notificaciones nativas de Android -- equivalente movil de
  // trayIcon_ en el escritorio. No hay QSystemTrayIcon en
  // Android, asi que esto llama via JNI a NotificationHelper.java (ver
  // phone/android/src/com/templar/phone/NotificationHelper.java); en
  // cualquier otra plataforma no hacen nada. ---

  // Crea el canal de notificaciones y pide el permiso POST_NOTIFICATIONS
  // (obligatorio desde Android 13) -- se llama una vez, al arrancar.
  void setupAndroidNotifications();

  bool isInForeground() const;
  // El chat esta abierto Y la app delante: ni se avisa ni cuenta como no leido.
  bool isBeingRead(const QString& conversationKey) const;

  // Pide un aviso para el mensaje `mailboxId`. Se llama siempre, tambien con el
  // chat delante: NotificationHelper.java decide si toca enseñarlo y evita
  // repetir los que ya haya mostrado el vigilante. Nunca lleva el texto.
  void notifyMessage(quint32 mailboxId, const std::string& conversationKey,
                     const QString& title, const std::string& sender);
  // Le dice a Android que chat esta abierto, y retira su aviso.
  void publishOpenConversation();

  // --- Avisos con la app cerrada (Watcher.java) ---
  // Registra en el servidor el token del vigilante; al confirmarlo
  // (SetWatchOk) se pone en marcha.
  void registerWatch();
  void unregisterWatch();
  // Abre el chat del aviso que se haya pulsado, en cuanto exista en la lista.
  void openRequestedConversation();
  QString requestedConversation_;

  // Arranca/para ConnectionService (foreground service, ver
  // phone/android/src/com/templar/phone/ConnectionService.java) -- sin
  // esto Android corta la red de la app pocos segundos despues de
  // minimizarla, matando el socket de NetworkManager aunque el proceso
  // siga vivo. Se arranca al conectar y se para al desconectar, para que
  // la notificacion persistente ("Conectado en segundo plano") solo se
  // vea mientras de verdad hay una conexion que mantener viva.
  void startBackgroundConnectionService();
  void stopBackgroundConnectionService();

  // Llamado desde el metodo native de CameraHelper.java cuando la app de
  // camara del sistema devuelve el control -- si success es true, manda el
  // archivo ya capturado (en pendingPhotoPeerKey_) con sendFile().
  void onPhotoCaptureFinished(const QString& path, bool success);

  // pendingPhotoPeerKey_: a que chat va la foto que se esta capturando --
  // hace falta guardarlo porque capturePhoto() vuelve de inmediato (la app
  // de camara del sistema corre en su propio proceso/actividad) y el
  // resultado llega mas tarde, en otra llamada por completo.
  QString pendingPhotoPeerKey_;

  // Puente hacia el callback estatico de JNI (registrado una vez via
  // QJniEnvironment::registerNativeMethods) -- solo puede haber una
  // ClientController viva en toda la app (creada una vez en main.cpp), asi
  // que un puntero estatico basta para que ese callback (que no tiene
  // "this" propio) sepa a quien avisar.
  static ClientController* instance_;

#ifdef Q_OS_ANDROID
  // Firma JNI exacta que espera CameraHelper.java para su metodo
  // "native static void nativeOnPhotoCaptured(String, boolean)".
  static void onPhotoCapturedJni(JNIEnv* env, jclass clazz, jstring path, jboolean success);
  // AppStateTracker.nativeOnForeground(): la app vuelve a estar delante.
  static void onForegroundJni(JNIEnv* env, jclass clazz);

  // Pide a MediaStoreHelper.java (openImageOutputFd/openDownloadOutputFd)
  // un descriptor de fichero nativo hacia una entrada nueva de MediaStore
  // -- Galeria si isImage, la coleccion de Descargas si no -- para que
  // startBlobDownload pueda envolverlo en un QFile y escribir ahi
  // directamente en vez de en el directorio privado de la app. Devuelve -1
  // si MediaStore no aplica (Android < 10) o si algo fallo; el llamador
  // cae de vuelta al fichero privado de siempre en ese caso. Llamada
  // sincrona (a diferencia de capturePhoto/CameraHelper) porque abrir el
  // descriptor no implica lanzar ninguna Activity ajena.
  int openMediaStoreFd(bool isImage, const QString& displayName);

  // Cierra el ciclo "IS_PENDING" que MediaStore exige para escrituras por
  // streaming (ver el comentario de MediaStoreHelper.java): keep=true
  // aclara la marca para que la fila se vuelva visible en Galeria/
  // Descargas; keep=false borra la fila entera. Solo tiene efecto si la
  // ultima llamada a openMediaStoreFd de verdad devolvio un descriptor
  // valido -- ver ActiveBlobDownload::usesMediaStore.
  // Devuelve el content:// de lo guardado (vacio si no se conserva).
  QString finalizeMediaStoreWrite(bool keep);

  // Pide a ContentUriHelper.java el nombre real (OpenableColumns.
  // DISPLAY_NAME) de un content:// que viene del selector de archivos del
  // sistema -- ver el comentario de resolveOriginalFilename, que es quien
  // llama a esto.
  QString queryContentDisplayName(const QUrl& fileUrl);
#endif

  // Nombre a mostrar/mandar para un archivo que el usuario acaba de
  // elegir (sendFile/startSelfFileAttach). En Android, el selector de
  // archivos del sistema entrega un content://, y QUrl::fileName() ahi
  // solo devuelve el ID opaco del documento del proveedor (p.ej.
  // "msf:1000000123"), nunca el nombre real ni su extension -- por eso una
  // foto de la camara (que llega como file:// normal, via
  // QUrl::fromLocalFile) siempre acertaba el nombre y un archivo elegido
  // del selector no. queryContentDisplayName() consulta el nombre de
  // verdad al proveedor; si eso falla (o fuera de Android/content://) cae
  // a QUrl::fileName() como hasta ahora.
  QString resolveOriginalFilename(const QUrl& fileUrl);

  templar::client::NetworkManager net_;
  templar::client::LocalStore localStore_;
  // Entrar, cifrar, descifrar y repartir entre dispositivos. Usa net_ y localStore_.
  templar::client::Messenger messenger_{net_, localStore_};
  ConversationListModel conversations_;
  ChatHistoryModel history_;

  // Historial completo de cada conversacion 1-a-1, en memoria -- equivalente
  // movil de conversations_ (el mapa, no el modelo QML de arriba) en
  // MainWindow.hpp. `history_` solo refleja la entrada de
  // activeConversationKey_.
  std::unordered_map<std::string, std::vector<ChatLine>> conversationHistory_;
  QString activeConversationKey_;

  // Ids de grupo recordados via LocalStore::rememberGroupKey -- para que
  // loadHistoryFromStore() no confunda un grupo con historial local con un
  // chat 1-a-1 antes de que llegue el MyGroups del servidor. Ver el
  // comentario de rememberGroupKey en LocalStore.hpp.
  std::unordered_set<std::string> knownGroupKeys_;

  // --- Responder a un mensaje --- equivalente movil de hasPendingReply_/
  // pendingReplyToSender_/pendingReplyToText_ en MainWindow.hpp.
  bool hasPendingReply_ = false;
  QString pendingReplyToSender_;
  QString pendingReplyToText_;

  // Invitados marcados al llamar a createGroup(): se guardan aqui hasta
  // que llega GroupCreated con el id real del grupo ya creado, momento en
  // el que se manda un InviteToGroup por cada uno.
  QStringList pendingGroupInvitees_;

  // Usuarios por los que se ha preguntado con LookupUser y aun no ha llegado
  // la respuesta (ver startChat).
  QSet<QString> pendingChatLookups_;

  // Mensajes sin leer por conversacion -- equivalente movil de
  // unreadCounts_ en MainWindow.hpp. Se mantiene aparte de conversations_
  // (y no solo dentro del modelo) porque un grupo puede acumular no
  // leidos antes de que su MyGroups llegue y lo liste -- ver markUnread.
  std::unordered_map<std::string, int> unreadCounts_;

  // Invitaciones a grupo recibidas y todavia sin aceptar/rechazar -- cada
  // entrada es un QVariantMap {inviteId (quint32), groupName, inviter}.
  QVariantList pendingInvites_;

  QString linkCode_;
  int linkDevicesOnline_ = 0;
  QList<QPair<quint32, QString>> linkRequests_;

  // --- Transferencia de archivos -- mismos structs/limites/mecanismo que
  // OutgoingTransfer/PendingBlobDownload/ActiveBlobDownload en
  // MainWindow.hpp del escritorio (ver el comentario de sendFile para el
  // mecanismo completo). ---
  struct OutgoingTransfer {
    std::string peer;  // peer 1-a-1, o groupId si isGroup
    bool isGroup = false;
    QString filename;
    quint64 totalSize = 0;
    quint64 sentBytes = 0;
    std::unique_ptr<QFile> file;
    templar::crypto::FileKey key{};
    std::unique_ptr<templar::crypto::FileEncryptor> encryptor;
    // Vacio hasta que llega UploadBlobBeginOk -- sendNextFileChunk no
    // arranca antes de tenerlo.
    std::string blobId;
    // Archivo del chat propio: ya esta guardado y en pantalla, y se sube solo
    // para los demas dispositivos.
    int64_t ownAttachment = 0;
  };
  std::optional<OutgoingTransfer> outgoingTransfer_;

  // Un puntero a archivo recibido y todavia sin descargar -- desaparece
  // de aqui en cuanto se pulsa el enlace (startBlobDownload lo mueve a
  // activeDownload_).

  // La descarga en curso ahora mismo -- solo puede haber una a la vez.
  struct ActiveBlobDownload {
    qint64 attachmentId = 0;
    std::string blobId;
    std::string originKey;
    std::string sender;
    QString filename;
    quint64 totalSize = 0;
    quint64 receivedBytes = 0;
    std::unique_ptr<QFile> file;
    std::unique_ptr<templar::crypto::FileDecryptor> decryptor;
    // true en cuanto un fragmento llega marcado como el ultimo de la
    // secuencia -- si BlobEnd llega sin que esto se haya puesto a true, el
    // archivo se corto en transito.
    bool finalTagSeen = false;
    // true si `file` envuelve un descriptor abierto via MediaStoreHelper
    // (openMediaStoreFd) en vez de una ruta normal -- indica que hace
    // falta llamar a finalizeMediaStoreWrite() al terminar/cancelar/fallar
    // esta descarga para aclarar o borrar la fila pendiente de MediaStore.
    // Siempre false fuera de Android.
    bool usesMediaStore = false;
  };
  std::optional<ActiveBlobDownload> activeDownload_;

  QTimer* fileSendTimer_ = nullptr;
  QString fileTransferStatus_;
  double fileTransferProgress_ = 0.0;

  std::string myUsername_;
  // Recordados al llamar a registerAccount()/login(): las respuestas
  // RegisterOk/LoginOk no repiten el usuario/contrasena, asi que hace falta
  // tenerlos a mano para poder desbloquear LocalStore cuando lleguen (mismo
  // patron que pendingLoginPassword_ en MainWindow del escritorio).
  std::string pendingUsername_;
  std::string pendingPassword_;
  AuthAction pendingAction_ = AuthAction::None;
  QString host_;
  quint16 port_ = 0;
  QTimer reconnectTimer_;
  int reconnectAttempt_ = 0;
  QTimer probeTimer_;

  QString promptHost_;
  quint16 promptPort_ = 0;
  QString promptFingerprint_;

  bool connected_ = false;
  bool loggedIn_ = false;
  bool online_ = false;
  bool busy_ = false;
  QString statusText_ = QStringLiteral("Desconectado");
  QString errorText_;
  QString serverAddress_;
};

}  // namespace templar::phone
