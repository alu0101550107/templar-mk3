#include "MainWindow.hpp"

#include <QAction>
#include <QApplication>
#include <QCloseEvent>
#include <QDateTime>
#include <QDebug>
#include <QDesktopServices>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFont>
#include <QFrame>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPalette>
#include <QPixmap>
#include <QProgressBar>
#include <QPushButton>
#include <QSettings>
#include <QSplitter>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QStyle>
#include <QTextEdit>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>

#include "AttachmentLink.hpp"
#include "BackgroundWidget.hpp"
#include "ChatText.hpp"
#include "ChatView.hpp"
#include "ConversationList.hpp"
#include "CreateGroupDialog.hpp"
#include "NewChatDialog.hpp"
#include "EmojiPicker.hpp"
#include "Language.hpp"
#include "LinkDialogs.hpp"
#include "SettingsDialog.hpp"
#include "templar/Wire.hpp"

namespace {
constexpr int kHeaderHeight = 58;

const QPixmap& logoPixmap() {
  static const QPixmap pixmap(":/great_helmet_logo.png");
  return pixmap;
}

// Los roles que Theme::toQss() sabe pintar.
template <typename W>
W* styled(W* widget, const char* property, const QVariant& value) {
  widget->setProperty(property, value);
  return widget;
}
QFrame* rule() {
  auto* line = styled(new QFrame(), "role", "rule");
  line->setFixedHeight(1);
  return line;
}
}  // namespace

namespace templar::client {

using namespace templar::proto;

MainWindow::MainWindow(QWidget* parent) : QWidget(parent) {
  setWindowTitle("Templar mk3");  // nombre de marca, no se traduce
  resize(980, 660);
  setMinimumSize(640, 420);

  stack_ = new QStackedWidget();
  loginPage_ = buildLoginPage();
  chatPage_ = buildChatPage();
  stack_->addWidget(loginPage_);
  stack_->addWidget(chatPage_);
  stack_->setCurrentWidget(loginPage_);

  statusLabel_ = styled(new QLabel(tr("Desconectado.")), "role", "dim");
  updateBanner_ = styled(new QLabel(), "role", "dim");
  updateBanner_->setObjectName("updateBanner");
  updateBanner_->setTextFormat(Qt::RichText);
  updateBanner_->setOpenExternalLinks(true);
  updateBanner_->setVisible(false);
  settingsButton_ = styled(new QPushButton(tr("≡ Ajustes")), "flat", true);
  closeButton_ = styled(new QPushButton("✕"), "flat", true);
  closeButton_->setObjectName("closeButton");
  closeButton_->setToolTip(tr("Cerrar (sigue en la bandeja del sistema)"));

  auto* bottomRow = new QHBoxLayout();
  bottomRow->setContentsMargins(12, 2, 4, 2);
  bottomRow->setSpacing(12);
  bottomRow->addWidget(statusLabel_, /*stretch=*/1);
  bottomRow->addWidget(updateBanner_);
  bottomRow->addWidget(settingsButton_);
  bottomRow->addWidget(closeButton_);

  auto* layout = new QVBoxLayout(this);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(0);
  layout->addWidget(stack_, /*stretch=*/1);
  layout->addWidget(rule());
  layout->addLayout(bottomRow);

  // El log de sistema es una "conversacion" mas en la barra lateral, pero
  // fija y separada de los chats reales -- asi los avisos de conexion nunca
  // se mezclan con mensajes de un peer.
  ensureConversationListed(kSystemKey, tr("Sistema"));
  conversationList_->setCurrentRow(0);

  setLoggedInUiState(false);

  connect(registerButton_, &QPushButton::clicked, this, &MainWindow::onRegisterClicked);
  connect(loginButton_, &QPushButton::clicked, this, &MainWindow::onLoginClicked);
  connect(passwordEdit_, &QLineEdit::returnPressed, this, &MainWindow::onLoginClicked);
  connect(usernameEdit_, &QLineEdit::returnPressed, passwordEdit_, qOverload<>(&QWidget::setFocus));
  connect(disconnectButton_, &QPushButton::clicked, this, &MainWindow::onDisconnectClicked);
  connect(sendButton_, &QPushButton::clicked, this, &MainWindow::onSendClicked);
  connect(messageEdit_, &QLineEdit::returnPressed, this, &MainWindow::onSendClicked);
  connect(newChatButton_, &QPushButton::clicked, this, &MainWindow::onNewChatClicked);
  connect(createGroupButton_, &QPushButton::clicked, this, &MainWindow::onCreateGroupClicked);
  connect(kickButton_, &QPushButton::clicked, this, &MainWindow::onKickClicked);
  connect(leaveGroupButton_, &QPushButton::clicked, this, &MainWindow::onLeaveGroupClicked);
  connect(addMemberButton_, &QPushButton::clicked, this, &MainWindow::onAddMemberClicked);
  connect(acceptInviteButton_, &QPushButton::clicked, this, &MainWindow::onAcceptInviteClicked);
  connect(rejectInviteButton_, &QPushButton::clicked, this, &MainWindow::onRejectInviteClicked);
  connect(emojiButton_, &QPushButton::clicked, this, &MainWindow::onEmojiButtonClicked);
  connect(attachButton_, &QPushButton::clicked, this, &MainWindow::onAttachClicked);
  connect(settingsButton_, &QPushButton::clicked, this, &MainWindow::onSettingsClicked);
  // close() dispara un QCloseEvent normal -- pasa por closeEvent() como si
  // se hubiera pulsado la X nativa de la ventana, sin duplicar esa logica.
  connect(closeButton_, &QPushButton::clicked, this, &QWidget::close);
  connect(replyBarCloseButton_, &QPushButton::clicked, this, &MainWindow::cancelReply);
  connect(searchToggleButton_, &QPushButton::clicked, this, &MainWindow::onSearchToggleClicked);
  connect(searchCloseButton_, &QPushButton::clicked, this, &MainWindow::closeSearchBar);
  connect(searchEdit_, &QLineEdit::textChanged, this, &MainWindow::onSearchTextChanged);
  connect(searchEdit_, &QLineEdit::returnPressed, this, &MainWindow::onSearchNextClicked);
  connect(searchNextButton_, &QPushButton::clicked, this, &MainWindow::onSearchNextClicked);
  connect(searchPrevButton_, &QPushButton::clicked, this, &MainWindow::onSearchPrevClicked);
  connect(conversationList_, &QListWidget::currentItemChanged, this,
         &MainWindow::onConversationSelected);

  connect(&net_, &NetworkManager::connected, this, &MainWindow::onNetConnected);
  connect(&net_, &NetworkManager::disconnected, this, &MainWindow::onNetDisconnected);
  connect(&net_, &NetworkManager::connectionError, this, &MainWindow::onNetError);
  connect(&net_, &NetworkManager::frameReceived, this, &MainWindow::onFrameReceived);

  connect(&net_, &NetworkManager::certificateNeedsTrust, this,
          &MainWindow::onCertificateNeedsTrust);

  connect(&messenger_, &Messenger::registered, this, &MainWindow::onRegistered);
  connect(&messenger_, &Messenger::loggedIn, this, &MainWindow::onLoggedIn);
  connect(&messenger_, &Messenger::authFailed, this, &MainWindow::onAuthFailed);
  connect(&messenger_, &Messenger::linkRequired, this, &MainWindow::onLinkRequired);
  connect(&messenger_, &Messenger::linkPending, this, &MainWindow::onLinkPending);
  connect(&messenger_, &Messenger::linkResolved, this, [this](quint32 requestId, bool linked) {
    auto it = approveDialogs_.find(requestId);
    if (it != approveDialogs_.end()) {
      if (it->second) it->second->deleteLater();
      approveDialogs_.erase(it);
    }
    if (linked) logSystem(tr("Se ha vinculado un dispositivo nuevo a tu cuenta."));
  });
  connect(&messenger_, &Messenger::deviceRemoved, this, [this] {
    net_.disconnectFromServer();
    setLoginError(tr("Este dispositivo se ha desvinculado de la cuenta."));
  });
  connect(&messenger_, &Messenger::messageReady, this, &MainWindow::onMessage);
  connect(&messenger_, &Messenger::sendFailed, this, &MainWindow::onSendFailed);
  connect(&messenger_, &Messenger::readElsewhere, this,
          [this](const std::string& key) { clearUnread(key, /*tell=*/false); });
  connect(&messenger_, &Messenger::historyImported, this, [this] {
    loadHistoryFromStore(/*includeSystem=*/false);
    logSystem(tr("Historial copiado desde tu otro dispositivo."));
  });
  connect(&messenger_, &Messenger::contactKeyChanged, this, [this](const std::string& user) {
    const QString text =
        tr("Las claves de %1 han cambiado: ha empezado de cero en otro dispositivo, o alguien se "
           "hace pasar por esa persona. Confirmalo por otro medio antes de contar nada delicado.")
            .arg(QString::fromStdString(user));
    if (listedKeys_.count(user)) {
      logChat(user, LineKind::System, QString(), text);
    } else {
      logSystem(text);
    }
  });
  connect(&messenger_, &Messenger::undecryptable, this,
          [this](const std::string& sender, const QString& detail) {
            logSystem(tr("No se pudo descifrar un mensaje de '%1': %2")
                          .arg(QString::fromStdString(sender), detail));
          });

  fileSendTimer_ = new QTimer(this);
  connect(fileSendTimer_, &QTimer::timeout, this, &MainWindow::sendNextFileChunk);

  connect(&updateChecker_, &templar::UpdateChecker::updateAvailableChanged, this,
         &MainWindow::onUpdateAvailable);
  // En segundo plano, no bloquea el arranque -- ver el comentario de
  // checkIfDue() (como mucho una vez al dia, silenciosa si falla).
  updateChecker_.checkIfDue();

  theme_ = Theme::load();
  applyTheme();

  setupTrayIcon();
}

void MainWindow::onUpdateAvailable() {
  updateBanner_->setText(
      tr("Hay una version nueva disponible (%1). <a href='%2'>Descargar</a>")
          .arg(updateChecker_.latestVersion(), updateChecker_.releaseUrl()));
  updateBanner_->setVisible(true);
}

MainWindow::~MainWindow() {
  // Los miembros se destruyen en orden inverso al de declaracion: net_ (el
  // primero declarado) se destruye EL ULTIMO. Al destruirse, el QTcpSocket
  // interno dispara disconnectFromHost(), que emite disconnected() de forma
  // sincrona -- y ese slot (onNetDisconnected) toca conversations_ y otros
  // miembros que para entonces YA se destruyeron, un use-after-free real
  // que corrompe el heap. Desconectar todas las senales de net_ antes de
  // que empiece la destruccion evita que eso pueda pasar.
  net_.disconnect();
  messenger_.disconnect();
}

// --- Bandeja del sistema ---

void MainWindow::setupTrayIcon() {
  if (!QSystemTrayIcon::isSystemTrayAvailable()) {
    // Sin bandeja disponible (algunos entornos minimalistas) -- cerrar la
    // ventana cierra la app de verdad, como haria cualquier programa normal.
    return;
  }

  trayMenu_ = new QMenu(this);
  QAction* showAction = trayMenu_->addAction(tr("Abrir Templar"));
  QAction* quitAction = trayMenu_->addAction(tr("Salir"));
  connect(showAction, &QAction::triggered, this, &MainWindow::onTrayShowClicked);
  connect(quitAction, &QAction::triggered, this, &MainWindow::onTrayQuitClicked);

  trayIcon_ = new QSystemTrayIcon(QIcon(logoPixmap()), this);
  trayIcon_->setToolTip("Templar");  // nombre de marca, no se traduce
  trayIcon_->setContextMenu(trayMenu_);
  connect(trayIcon_, &QSystemTrayIcon::activated, this, &MainWindow::onTrayActivated);
  trayIcon_->show();
}

bool MainWindow::shouldNotify() const { return isHidden() || !isActiveWindow(); }

void MainWindow::closeEvent(QCloseEvent* event) {
  if (!trayIcon_) {
    event->accept();  // sin bandeja disponible: cerrar de verdad
    return;
  }

  hide();
  event->ignore();

  if (!trayHintShown_) {
    trayHintShown_ = true;
    trayIcon_->showMessage(
        tr("Templar sigue activo"),
        tr("Sigue conectado en segundo plano. Haz clic aqui para volver a abrirlo, o usa "
           "'Salir' en el menu de la bandeja para cerrarlo del todo."),
        QSystemTrayIcon::Information, 5000);
  }
}

bool MainWindow::eventFilter(QObject* watched, QEvent* event) {
  if (watched == chatView_->viewport() && event->type() == QEvent::MouseButtonRelease) {
    auto* mouseEvent = static_cast<QMouseEvent*>(event);
    // Con texto seleccionado se estaba copiando, no pulsando un enlace.
    if (mouseEvent->button() == Qt::LeftButton && !chatView_->textCursor().hasSelection()) {
      QString anchor = chatView_->anchorAt(mouseEvent->pos());
      static const QString kDownloadPrefix = "templar-download:";
      static const QString kSelfFilePrefix = "templar-selffile:";
      static const QString kReplyPrefix = "templar-reply:";
      if (anchor.startsWith(kDownloadPrefix)) {
        startBlobDownload(anchor.mid(kDownloadPrefix.size()).toStdString());
        return true;  // consumido: no dejar que QTextEdit intente seleccionar texto
      }
      if (anchor.startsWith(kSelfFilePrefix)) {
        QString path =
            QUrl::fromPercentEncoding(anchor.mid(kSelfFilePrefix.size()).toUtf8());
        if (!QDesktopServices::openUrl(QUrl::fromLocalFile(path))) {
          logSystem(tr("No se pudo abrir el archivo: ") + path);
        }
        return true;
      }
      const QUrl url(anchor);
      if (url.scheme() == "http" || url.scheme() == "https") {
        QDesktopServices::openUrl(url);
        return true;
      }
      if (anchor.startsWith(kReplyPrefix)) {
        QString rest = anchor.mid(kReplyPrefix.size());
        int sep = rest.indexOf('|');
        if (sep >= 0) {
          QString sender = QUrl::fromPercentEncoding(rest.left(sep).toUtf8());
          QString text = QUrl::fromPercentEncoding(rest.mid(sep + 1).toUtf8());
          startReply(sender, text);
        }
        return true;
      }
    }
  }
  return QWidget::eventFilter(watched, event);
}

void MainWindow::onTrayActivated(QSystemTrayIcon::ActivationReason reason) {
  if (reason == QSystemTrayIcon::Trigger || reason == QSystemTrayIcon::DoubleClick) {
    onTrayShowClicked();
  }
}

void MainWindow::onTrayShowClicked() {
  show();
  raise();
  activateWindow();
}

void MainWindow::onTrayQuitClicked() { qApp->quit(); }

// --- Construccion de pantallas ---

QWidget* MainWindow::buildLoginPage() {
  // Recuerda el ultimo servidor y usuario usados (nunca la contrasena) --
  // mismo criterio y misma clave de QSettings que rememberedServerAddress/
  // rememberedUsername en el cliente movil (ver ClientController.cpp), para
  // no tener que retocar ambos campos cada vez que se abre la app.
  QString rememberedAddress = QSettings().value("lastServerAddress").toString();
  QString rememberedHost = "127.0.0.1";
  QString rememberedPort = "8080";
  int addressColonIdx = rememberedAddress.lastIndexOf(':');
  if (addressColonIdx > 0) {
    rememberedHost = rememberedAddress.left(addressColonIdx);
    rememberedPort = rememberedAddress.mid(addressColonIdx + 1);
  }

  hostEdit_ = new QLineEdit(rememberedHost);
  hostEdit_->setObjectName("hostEdit");
  portEdit_ = new QLineEdit(rememberedPort);
  portEdit_->setObjectName("portEdit");
  portEdit_->setFixedWidth(90);
  hostEdit_->setPlaceholderText(tr("servidor"));
  portEdit_->setPlaceholderText(tr("puerto"));

  auto* connRow = new QHBoxLayout();
  connRow->addWidget(hostEdit_, /*stretch=*/1);
  connRow->addWidget(portEdit_);

  usernameEdit_ = new QLineEdit(QSettings().value("lastUsername").toString());
  usernameEdit_->setObjectName("usernameEdit");
  usernameEdit_->setPlaceholderText(tr("usuario"));
  passwordEdit_ = new QLineEdit();
  passwordEdit_->setObjectName("passwordEdit");
  passwordEdit_->setPlaceholderText(tr("contrasena (min. 8 caracteres)"));
  passwordEdit_->setEchoMode(QLineEdit::Password);
  registerButton_ = new QPushButton(tr("Registrarse"));
  registerButton_->setObjectName("registerButton");
  loginButton_ = styled(new QPushButton(tr("Iniciar sesion")), "filled", true);
  loginButton_->setObjectName("loginButton");

  auto* authRow = new QHBoxLayout();
  authRow->addWidget(registerButton_);
  authRow->addWidget(loginButton_);

  loginErrorLabel_ = styled(new QLabel(), "role", "error");
  loginErrorLabel_->setTextFormat(Qt::PlainText);
  loginErrorLabel_->setWordWrap(true);
  loginErrorLabel_->setAlignment(Qt::AlignCenter);
  loginErrorLabel_->setVisible(false);

  loginBackground_ = new BackgroundWidget();
  loginBackground_->setBackgroundPixmap(logoPixmap(), /*blurRadius=*/20.0, /*opacity=*/0.28);

  auto* title = styled(new QLabel("T E M P L A R"), "role", "title");
  title->setAlignment(Qt::AlignCenter);

  auto* column = new QWidget();
  column->setObjectName("loginColumn");
  column->setFixedWidth(440);
  auto* columnLayout = new QVBoxLayout(column);
  columnLayout->setSpacing(14);
  columnLayout->addWidget(title);
  columnLayout->addSpacing(18);
  columnLayout->addLayout(connRow);
  columnLayout->addWidget(usernameEdit_);
  columnLayout->addWidget(passwordEdit_);
  columnLayout->addLayout(authRow);
  columnLayout->addWidget(loginErrorLabel_);

  auto* pageLayout = new QVBoxLayout(loginBackground_);
  pageLayout->addStretch(2);
  pageLayout->addWidget(column, 0, Qt::AlignHCenter);
  pageLayout->addStretch(3);
  return loginBackground_;
}

QWidget* MainWindow::buildChatPage() {
  connectedAsLabel_ = styled(new QLabel(), "role", "heading");
  connectedAsLabel_->setTextFormat(Qt::PlainText);
  // U+23FB (simbolo de apagado) de la fuente de iconos empaquetada, igual que
  // el boton de cerrar sesion del movil. El font-family va en la hoja de
  // estilo del propio boton porque la global (QWidget { font-family }) pisa
  // cualquier setFont().
  disconnectButton_ = styled(new QPushButton(QString::fromUtf8("\xE2\x8F\xBB")), "flat", true);
  disconnectButton_->setObjectName("disconnectButton");
  disconnectButton_->setStyleSheet("QPushButton { font-family: \"Templar Icons\"; font-size: 18px; padding: 0px 12px; }");
  disconnectButton_->setToolTip(tr("Cerrar sesion"));
  searchToggleButton_ = styled(new QPushButton("\uE001"), "flat", true);  // lupa -- ver build_icon_font.py
  searchToggleButton_->setStyleSheet("QPushButton { font-family: \"Templar Icons\"; font-size: 18px; padding: 0px 12px; }");
  searchToggleButton_->setObjectName("searchToggleButton");
  searchToggleButton_->setToolTip(tr("Buscar en esta conversacion"));

  auto* topRow = new QHBoxLayout();
  topRow->setContentsMargins(12, 0, 0, 0);
  topRow->addWidget(connectedAsLabel_, /*stretch=*/1);
  topRow->addWidget(disconnectButton_);

  conversationList_ = new QListWidget();
  conversationList_->setObjectName("conversationList");
  conversationList_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
  conversationList_->setMouseTracking(true);
  conversationDelegate_ = new ConversationDelegate(conversationList_);
  conversationList_->setItemDelegate(conversationDelegate_);
  newChatButton_ = new QPushButton(tr("Nuevo chat"));
  newChatButton_->setObjectName("newChatButton");

  createGroupButton_ = new QPushButton(tr("Nuevo grupo"));
  createGroupButton_->setObjectName("createGroupButton");

  // Panel de invitaciones pendientes: nada de dialogo modal que pueda
  // interrumpir al usuario en mitad de otra cosa -- se queda aqui, en la
  // propia ventana, hasta que decida mirarlo. Oculto por defecto, solo se
  // muestra mientras inviteList_ tenga algo (ver updateInvitePanelVisibility).
  inviteLabel_ = styled(new QLabel(tr("Invitaciones pendientes")), "role", "heading");
  inviteLabel_->setObjectName("inviteLabel");
  inviteLabel_->setVisible(false);
  inviteList_ = new QListWidget();
  inviteList_->setObjectName("inviteList");
  inviteList_->setMaximumHeight(80);
  inviteList_->setVisible(false);
  acceptInviteButton_ = new QPushButton(tr("Aceptar"));
  acceptInviteButton_->setObjectName("acceptInviteButton");
  acceptInviteButton_->setVisible(false);
  rejectInviteButton_ = new QPushButton(tr("Rechazar"));
  rejectInviteButton_->setObjectName("rejectInviteButton");
  rejectInviteButton_->setVisible(false);

  auto* inviteButtonsRow = new QHBoxLayout();
  inviteButtonsRow->addWidget(acceptInviteButton_);
  inviteButtonsRow->addWidget(rejectInviteButton_);

  auto* newButtonsRow = new QHBoxLayout();
  newButtonsRow->addWidget(newChatButton_, 1);
  newButtonsRow->addWidget(createGroupButton_, 1);

  auto* sidebarFooter = new QVBoxLayout();
  sidebarFooter->setContentsMargins(8, 8, 8, 8);
  sidebarFooter->addWidget(inviteLabel_);
  sidebarFooter->addWidget(inviteList_);
  sidebarFooter->addLayout(inviteButtonsRow);
  sidebarFooter->addLayout(newButtonsRow);

  auto* sidebarWidget = new QWidget();
  sidebarWidget->setObjectName("sidebar");
  sidebarWidget->setMinimumWidth(240);
  auto* sidebarLayout = new QVBoxLayout(sidebarWidget);
  sidebarLayout->setContentsMargins(0, 0, 0, 0);
  sidebarLayout->setSpacing(0);
  auto* sidebarHeader = new QWidget();
  sidebarHeader->setObjectName("chatHeader");
  sidebarHeader->setFixedHeight(kHeaderHeight);
  sidebarHeader->setLayout(topRow);
  sidebarLayout->addWidget(sidebarHeader);
  sidebarLayout->addWidget(rule());
  sidebarLayout->addWidget(conversationList_, /*stretch=*/1);
  sidebarLayout->addWidget(rule());
  sidebarLayout->addLayout(sidebarFooter);

  chatView_ = new ChatView();
  chatView_->setObjectName("chatView");
  // QTextEdit (a diferencia de QTextBrowser) no tiene una senal
  // anchorClicked propia -- se detecta el click a mano en eventFilter().
  chatView_->viewport()->installEventFilter(this);

  searchEdit_ = new QLineEdit();
  searchEdit_->setObjectName("searchEdit");
  searchEdit_->setPlaceholderText(tr("Buscar en esta conversacion..."));
  searchPrevButton_ = styled(new QPushButton("↑"), "flat", true);
  searchPrevButton_->setObjectName("searchPrevButton");
  searchPrevButton_->setToolTip(tr("Coincidencia anterior"));
  searchNextButton_ = styled(new QPushButton("↓"), "flat", true);
  searchNextButton_->setObjectName("searchNextButton");
  searchNextButton_->setToolTip(tr("Coincidencia siguiente"));
  searchCountLabel_ = styled(new QLabel(), "role", "dim");
  searchCountLabel_->setObjectName("searchCountLabel");
  searchCloseButton_ = styled(new QPushButton("✕"), "flat", true);
  searchCloseButton_->setObjectName("searchCloseButton");

  auto* searchRow = new QHBoxLayout();
  searchRow->setContentsMargins(0, 0, 0, 0);
  searchRow->addWidget(searchEdit_, /*stretch=*/1);
  searchRow->addWidget(searchCountLabel_);
  searchRow->addWidget(searchPrevButton_);
  searchRow->addWidget(searchNextButton_);
  searchRow->addWidget(searchCloseButton_);
  searchBarWidget_ = new QWidget();
  searchBarWidget_->setObjectName("searchBarWidget");
  searchBarWidget_->setLayout(searchRow);
  searchBarWidget_->setVisible(false);

  chatTitleLabel_ = styled(new QLabel(), "role", "peer");
  chatTitleLabel_->setObjectName("chatTitleLabel");
  chatTitleLabel_->setTextFormat(Qt::PlainText);
  groupInfoLabel_ = styled(new QLabel(), "role", "dim");
  groupInfoLabel_->setObjectName("groupInfoLabel");
  groupInfoLabel_->setTextFormat(Qt::PlainText);
  addMemberButton_ = new QPushButton(tr("Anadir miembro..."));
  addMemberButton_->setObjectName("addMemberButton");
  addMemberButton_->setVisible(false);
  kickButton_ = new QPushButton(tr("Expulsar..."));
  kickButton_->setObjectName("kickButton");
  kickButton_->setVisible(false);
  leaveGroupButton_ = new QPushButton(tr("Salir del grupo"));
  leaveGroupButton_->setObjectName("leaveGroupButton");
  leaveGroupButton_->setVisible(false);

  auto* titleColumn = new QVBoxLayout();
  titleColumn->setSpacing(2);
  titleColumn->addStretch(1);
  titleColumn->addWidget(chatTitleLabel_);
  titleColumn->addWidget(groupInfoLabel_);
  titleColumn->addStretch(1);
  auto* chatHeader = new QWidget();
  chatHeader->setObjectName("chatHeader");
  chatHeader->setFixedHeight(kHeaderHeight);
  auto* groupHeaderRow = new QHBoxLayout(chatHeader);
  groupHeaderRow->setContentsMargins(14, 0, 6, 0);
  groupHeaderRow->addLayout(titleColumn, /*stretch=*/1);
  groupHeaderRow->addWidget(addMemberButton_);
  groupHeaderRow->addWidget(kickButton_);
  groupHeaderRow->addWidget(leaveGroupButton_);
  groupHeaderRow->addWidget(searchToggleButton_);

  replyBarLabel_ = styled(new QLabel(), "role", "dim");
  replyBarLabel_->setTextFormat(Qt::PlainText);
  replyBarLabel_->setObjectName("replyBarLabel");
  replyBarLabel_->setWordWrap(true);
  replyBarCloseButton_ = styled(new QPushButton("✕"), "flat", true);
  replyBarCloseButton_->setObjectName("replyBarCloseButton");
  auto* replyBarRow = new QHBoxLayout();
  replyBarRow->setContentsMargins(0, 0, 0, 0);
  replyBarRow->addWidget(replyBarLabel_, /*stretch=*/1);
  replyBarRow->addWidget(replyBarCloseButton_);
  replyBarWidget_ = new QWidget();
  replyBarWidget_->setObjectName("replyBarWidget");
  replyBarWidget_->setLayout(replyBarRow);
  replyBarWidget_->setVisible(false);

  messageEdit_ = new QLineEdit();
  messageEdit_->setObjectName("messageEdit");
  messageEdit_->setPlaceholderText(tr("mensaje..."));
  auto* prompt = new QLabel(">");
  composer_ = new QFrame();
  composer_->setObjectName("composer");
  auto* composerRow = new QHBoxLayout(composer_);
  composerRow->setContentsMargins(11, 1, 1, 1);
  composerRow->setSpacing(8);
  composerRow->addWidget(prompt);
  composerRow->addWidget(messageEdit_, /*stretch=*/1);
  emojiButton_ = new QPushButton("☺");
  emojiButton_->setObjectName("emojiButton");
  emojiButton_->setToolTip(tr("Insertar emoji"));
  attachButton_ = new QPushButton("+");
  attachButton_->setObjectName("attachButton");
  attachButton_->setToolTip(tr("Enviar archivo"));
  // U+27A4 (flecha solida) en vez del texto "Enviar" -- de la fuente
  // empaquetada en el binario (ver client/resources/icons/NOTICE.md), asi
  // que se ve igual independientemente de que fuentes tenga el sistema.
  sendButton_ = styled(new QPushButton(QString::fromUtf8("\xE2\x9E\xA4")), "filled", true);
  sendButton_->setObjectName("sendButton");
  sendButton_->setStyleSheet("QPushButton { font-family: \"Templar Icons\"; }");
  sendButton_->setToolTip(tr("Enviar"));
  // Mas ancho que emojiButton_/attachButton_ -- es el boton que se pulsa mas
  // a menudo al escribir, conviene que el area clicable sea comoda. El alto
  // lo iguala equalizeRowHeights() (la fuente de icono tiene metricas de
  // linea distintas).
  sendButton_->setMinimumWidth(64);

  auto* sendRow = new QHBoxLayout();
  sendRow->addWidget(composer_, /*stretch=*/1);
  sendRow->addWidget(emojiButton_);
  sendRow->addWidget(attachButton_);
  sendRow->addWidget(sendButton_);

  transferLabel_ = styled(new QLabel(), "role", "dim");
  transferLabel_->setTextFormat(Qt::PlainText);
  transferLabel_->setObjectName("transferLabel");
  transferLabel_->setVisible(false);
  transferProgress_ = new QProgressBar();
  transferProgress_->setObjectName("transferProgress");
  transferProgress_->setRange(0, 100);
  transferProgress_->setVisible(false);

  auto* transferRow = new QHBoxLayout();
  transferRow->addWidget(transferLabel_);
  transferRow->addWidget(transferProgress_, /*stretch=*/1);

  auto* chatBody = new QVBoxLayout();
  chatBody->setContentsMargins(10, 8, 10, 10);
  chatBody->addWidget(searchBarWidget_);
  chatBody->addWidget(chatView_, /*stretch=*/1);
  chatBody->addLayout(transferRow);
  chatBody->addWidget(replyBarWidget_);
  chatBody->addLayout(sendRow);
  auto* chatLayout = new QVBoxLayout();
  chatLayout->setContentsMargins(0, 0, 0, 0);
  chatLayout->setSpacing(0);
  chatLayout->addWidget(chatHeader);
  chatLayout->addWidget(rule());
  chatLayout->addLayout(chatBody, /*stretch=*/1);
  chatBackground_ = new BackgroundWidget();
  chatBackground_->setBackgroundPixmap(logoPixmap(), /*blurRadius=*/24.0, /*opacity=*/0.07);
  chatBackground_->setLayout(chatLayout);

  auto* splitter = new QSplitter();
  splitter->addWidget(sidebarWidget);
  splitter->addWidget(chatBackground_);
  splitter->setStretchFactor(0, 0);
  splitter->setStretchFactor(1, 1);
  splitter->setSizes({300, 680});
  splitter->setHandleWidth(1);
  splitter->setChildrenCollapsible(false);

  return splitter;
}

// --- Tema visual ---

bool MainWindow::sameLocalDay(qint64 epochSecsA, qint64 epochSecsB) {
  return QDateTime::fromSecsSinceEpoch(epochSecsA).date() ==
        QDateTime::fromSecsSinceEpoch(epochSecsB).date();
}

QString MainWindow::dateText(qint64 epochSecs) {
  // El patron tambien depende del idioma (el espanol usa "d 'de' MMMM 'de'
  // yyyy"; el ingles no tiene ese "de").
  const QLocale locale = languageLocale(currentLanguage());
  return locale.toString(QDateTime::fromSecsSinceEpoch(epochSecs).date(),
                         locale.dateFormat(QLocale::LongFormat));
}

void MainWindow::appendLiveLine(const std::string& key, const ChatLine& line) {
  if (activeConversation_ != key) return;
  const auto& history = conversations_[key];

  bool needDivider = line.timestamp > 0;
  if (needDivider && history.size() >= 2) {
    const ChatLine& prev = history[history.size() - 2];
    if (prev.timestamp > 0 && sameLocalDay(prev.timestamp, line.timestamp)) needDivider = false;
  }
  if (needDivider) chatView_->appendDivider(dateText(line.timestamp));
  chatView_->appendLine(line, history.size() < 2 || !continuesBlock(history[history.size() - 2], line));
}

void MainWindow::applyTheme() {
  qApp->setStyleSheet(theme_.toQss());
  // El color de los enlaces de un QLabel no se puede poner en la hoja de estilo.
  QPalette palette = qApp->palette();
  palette.setColor(QPalette::Link, theme_.accent);
  palette.setColor(QPalette::LinkVisited, theme_.accent);
  qApp->setPalette(palette);

  if (loginBackground_) loginBackground_->setBaseColor(theme_.background);
  if (chatBackground_) chatBackground_->setBaseColor(theme_.background);

  chatView_->setTheme(theme_);
  conversationDelegate_->setTheme(theme_);
  conversationList_->doItemsLayout();

  equalizeRowHeights();
  renderActiveConversation();
}

void MainWindow::equalizeRowHeights() {
  // Cada fila de widgets contiguos (campo de texto + botones, o botones
  // sueltos) se iguala al mas alto de la fila: las fuentes de emoji/icono y
  // el padding distinto de QLineEdit y QPushButton los dejaban desparejos.
  auto equalize = [](std::initializer_list<QWidget*> row) {
    int height = 0;
    for (QWidget* w : row) {
      if (!w) return;
      w->setMinimumHeight(0);
      w->setMaximumHeight(QWIDGETSIZE_MAX);
      w->ensurePolished();
      height = std::max(height, w->sizeHint().height());
    }
    for (QWidget* w : row) w->setFixedHeight(height);
  };
  equalize({composer_, emojiButton_, attachButton_, sendButton_});
  equalize({searchEdit_, searchPrevButton_, searchNextButton_, searchCloseButton_});
}

void MainWindow::onSettingsClicked() {
  SettingsDialog dialog(theme_, updateChecker_, loggedIn_ ? &messenger_ : nullptr, this);
  if (dialog.exec() == QDialog::Accepted) {
    theme_ = dialog.resultTheme();
    theme_.save();
    applyTheme();

    Language chosenLanguage = dialog.resultLanguage();
    if (chosenLanguage != currentLanguage()) {
      setLanguage(chosenLanguage);
      logSystem(tr("Idioma cambiado. Reinicia Templar para que se aplique."));
    }
  }
}

// --- Gestion de conversaciones ---

QIcon MainWindow::presenceIcon(bool online) const {
  QPixmap pixmap(12, 12);
  pixmap.fill(Qt::transparent);

  QPainter painter(&pixmap);
  painter.setRenderHint(QPainter::Antialiasing);
  painter.setPen(Qt::NoPen);
  painter.setBrush(online ? QColor("#2ecc71") : QColor("#777777"));
  painter.drawEllipse(1, 1, 10, 10);

  return QIcon(pixmap);
}

void MainWindow::ensureConversationListed(const std::string& key, const QString& label) {
  if (listedKeys_.count(key)) return;
  listedKeys_.insert(key);
  conversations_[key];  // crea el historial vacio si no existia

  bool isGroup = groups_.count(key) != 0;
  // "Sistema" y el chat contigo mismo no son peers de verdad -- ninguno de
  // los dos tiene un estado online/offline que suscribir ni mostrar (ver
  // el comentario de startSelfFileAttach para por que el chat contigo
  // mismo tampoco toca la red en absoluto).
  bool isPseudo = (key == kSystemKey || key == myUsername_);

  auto* item = new ConversationItem(label);
  item->setData(Qt::UserRole, QString::fromStdString(key));
  if (key == kSystemKey) {
    item->setData(ConversationItem::GlyphRole, "*");
  } else if (key == myUsername_) {
    item->setData(ConversationItem::GlyphRole, "~");
  } else if (isGroup) {
    item->setData(ConversationItem::GlyphRole, "#");
  }
  if (!isPseudo && !isGroup) {
    // Gris por defecto hasta que llegue la respuesta de la suscripcion.
    item->setIcon(presenceIcon(false));
  }
  conversationList_->addItem(item);
  refreshPreview(key);

  if (!isPseudo && !isGroup && loggedIn_) {
    Writer w;
    w.str(key);
    net_.sendFrame(MsgType::SubscribePresence, w.take());
  }
}

void MainWindow::refreshPreview(const std::string& key) {
  QListWidgetItem* item = findConversationItem(key);
  if (!item) return;
  const auto& history = conversations_[key];
  if (!history.empty()) {
    const ChatLine& line = history.back();
    QString text = line.text;
    if (line.rawHtml) {
      if (const auto link = AttachmentLink::parse(line.text)) text = link->label;
    }
    if (line.kind == LineKind::Own && key != myUsername_) {
      text = tr("tu: %1").arg(text);
    } else if (line.kind == LineKind::Peer && groups_.count(key)) {
      text = line.who + ": " + text;
    }
    item->setData(ConversationItem::PreviewRole, text.left(200).simplified());
    item->setData(ConversationItem::TimeRole, line.timestamp);
  }
  conversationList_->sortItems();
}

void MainWindow::logSystem(const QString& text) {
  ChatLine line{LineKind::System, QString(), text, QDateTime::currentSecsSinceEpoch(), false,
               QString(), QString()};
  conversations_[kSystemKey].push_back(line);
  appendLiveLine(kSystemKey, line);
  refreshPreview(kSystemKey);
  if (localStore_.isUnlocked()) {
    try {
      localStore_.appendHistoryLine(kSystemKey, static_cast<int>(LineKind::System), "",
                                    text.toStdString());
    } catch (const std::exception& e) {
      // No usar logSystem() aqui (recursion) -- un fallo al persistir un
      // mensaje de log no debe impedir que el propio mensaje se muestre.
      qWarning() << "LocalStore: fallo guardando linea de sistema:" << e.what();
    }
  }
}

void MainWindow::logChat(const std::string& peerKey, LineKind kind, const QString& who,
                         const QString& text, bool rawHtml, const QString& persistText,
                         qint64 timestamp, const QString& replyToSender,
                         const QString& replyToText, const std::string& uid) {
  // Un grupo que ya no (o todavia no) esta en la lista se guarda sin mas: su
  // clave es un identificador que no significa nada para nadie.
  if (!knownGroupKeys_.count(peerKey) || groups_.count(peerKey)) {
    ensureConversationListed(peerKey, QString::fromStdString(peerKey));
  }
  qint64 effectiveTimestamp = timestamp != 0 ? timestamp : QDateTime::currentSecsSinceEpoch();
  ChatLine line{kind, who, text, effectiveTimestamp, rawHtml, replyToSender, replyToText};
  conversations_[peerKey].push_back(line);
  appendLiveLine(peerKey, line);
  refreshPreview(peerKey);
  if (localStore_.isUnlocked()) {
    try {
      const QString& toPersist = persistText.isEmpty() ? text : persistText;
      localStore_.appendHistoryLine(peerKey, static_cast<int>(kind), who.toStdString(),
                                    toPersist.toStdString(), rawHtml, effectiveTimestamp,
                                    replyToSender.toStdString(), replyToText.toStdString(), uid);
    } catch (const std::exception& e) {
      // Un fallo de persistencia local NUNCA debe poder cortar el flujo de
      // mensajeria en vivo (el mensaje ya se mostro arriba, ya se envio o
      // ya se descifro -- solo falla guardarlo para la proxima vez).
      qWarning() << "LocalStore: fallo guardando mensaje de" << QString::fromStdString(peerKey)
                 << ":" << e.what();
    }
  }
}

void MainWindow::startReply(const QString& sender, const QString& text) {
  pendingReplyToSender_ = sender;
  pendingReplyToText_ = text;
  hasPendingReply_ = true;
  replyBarLabel_->setText(tr("Respondiendo a %1: %2").arg(sender, text));
  replyBarWidget_->setVisible(true);
  messageEdit_->setFocus();
}

void MainWindow::cancelReply() {
  hasPendingReply_ = false;
  pendingReplyToSender_.clear();
  pendingReplyToText_.clear();
  replyBarWidget_->setVisible(false);
}

Bytes MainWindow::encodeOutgoingText(const std::string& text) const {
  if (hasPendingReply_) {
    return MessagePayload::encodeTextReply(text, pendingReplyToSender_.toStdString(),
                                           pendingReplyToText_.toStdString());
  }
  return MessagePayload::encodeText(text);
}

void MainWindow::loadHistoryFromStore(bool includeSystem) {
  for (const std::string& groupId : localStore_.loadKnownGroupKeys()) {
    knownGroupKeys_.insert(groupId);
  }
  // El log de sistema puede ya tener lineas de ESTA sesion (p.ej. "Conectado
  // a ...", registradas antes del login) -- las cargadas del almacen van
  // primero para no romper el orden cronologico.
  std::vector<ChatLine> priorSystem;
  for (const auto& hl : includeSystem ? localStore_.loadHistory(kSystemKey)
                                      : std::vector<HistoryLine>{}) {
    priorSystem.push_back(ChatLine{static_cast<LineKind>(hl.kind), QString::fromStdString(hl.who),
                                   QString::fromStdString(hl.text), hl.createdAt, hl.rawHtml,
                                   QString::fromStdString(hl.replyToSender),
                                   QString::fromStdString(hl.replyToText)});
  }
  auto& sys = conversations_[kSystemKey];
  sys.insert(sys.begin(), priorSystem.begin(), priorSystem.end());

  for (const std::string& key : localStore_.listConversationKeys()) {
    if (key == kSystemKey) continue;

    // Un grupo (actual o viejo) NUNCA se lista aqui con la clave en crudo:
    // si todavia soy miembro, el handler de MyGroups (que llega en un frame
    // aparte, justo despues de LoginOk) lo listara el con su nombre real y
    // sin punto de presencia en cuanto llegue; si ya no soy miembro
    // (expulsado/sali/se borro mientras estaba desconectado), no vuelve a
    // listarse en absoluto -- pero su historial se sigue cargando abajo por
    // si alguna vez hace falta. Listarlo aqui de entrada mostraria el id
    // opaco como si fuera un nombre de usuario, con un punto de presencia
    // que no significa nada para un grupo.
    if (!knownGroupKeys_.count(key)) {
      ensureConversationListed(key, QString::fromStdString(key));
    }

    std::vector<ChatLine> lines;
    for (const auto& hl : localStore_.loadHistory(key)) {
      lines.push_back(ChatLine{static_cast<LineKind>(hl.kind), QString::fromStdString(hl.who),
                               QString::fromStdString(hl.text), hl.createdAt, hl.rawHtml,
                               QString::fromStdString(hl.replyToSender),
                               QString::fromStdString(hl.replyToText)});
    }
    conversations_[key] = std::move(lines);
    refreshPreview(key);
  }
  refreshPreview(kSystemKey);

  renderActiveConversation();
}

void MainWindow::renderActiveConversation() {
  // El documento se reconstruye entero -- cualquier busqueda en curso
  // (posicion del cursor, resaltado) queda invalida.
  resetSearchState();

  chatView_->clear();
  qint64 lastShownDay = 0;
  bool haveLastShownDay = false;
  const ChatLine* previous = nullptr;
  for (const ChatLine& line : conversations_[activeConversation_]) {
    if (line.timestamp > 0 && (!haveLastShownDay || !sameLocalDay(lastShownDay, line.timestamp))) {
      chatView_->appendDivider(dateText(line.timestamp));
      lastShownDay = line.timestamp;
      haveLastShownDay = true;
    }
    chatView_->appendLine(line, !previous || !continuesBlock(*previous, line));
    previous = &line;
  }
  chatView_->scrollToEnd();
}

// --- Busqueda dentro de la conversacion abierta ---

void MainWindow::onSearchToggleClicked() {
  if (searchBarWidget_->isVisible()) {
    closeSearchBar();
  } else {
    searchBarWidget_->setVisible(true);
    searchEdit_->setFocus();
    searchEdit_->selectAll();
  }
}

void MainWindow::closeSearchBar() {
  searchBarWidget_->setVisible(false);
  resetSearchState();
}

void MainWindow::resetSearchState() {
  searchEdit_->blockSignals(true);
  searchEdit_->clear();
  searchEdit_->blockSignals(false);
  searchCountLabel_->clear();
  // Quita el resaltado de cualquier coincidencia previa y deja el cursor al
  // principio, listo para la proxima busqueda.
  QTextCursor cursor = chatView_->textCursor();
  cursor.clearSelection();
  cursor.movePosition(QTextCursor::Start);
  chatView_->setTextCursor(cursor);
}

void MainWindow::updateSearchMatchCount() {
  QString query = searchEdit_->text();
  if (query.isEmpty()) {
    searchCountLabel_->clear();
    return;
  }

  QString plain = chatView_->toPlainText();
  int count = 0;
  int from = 0;
  while (true) {
    int idx = plain.indexOf(query, from, Qt::CaseInsensitive);
    if (idx < 0) break;
    ++count;
    from = idx + query.length();
  }
  searchCountLabel_->setText(count > 0 ? tr("%n resultado(s)", "", count) : tr("sin resultados"));
}

void MainWindow::onSearchTextChanged(const QString& text) {
  updateSearchMatchCount();
  if (text.isEmpty()) return;

  // Cada tecleo relanza la busqueda desde el principio del documento -- asi
  // siempre salta a la primera coincidencia del texto que se acaba de
  // escribir, en vez de seguir desde donde quedo la busqueda anterior.
  QTextCursor cursor = chatView_->textCursor();
  cursor.movePosition(QTextCursor::Start);
  chatView_->setTextCursor(cursor);
  chatView_->find(text);
}

void MainWindow::onSearchNextClicked() {
  QString query = searchEdit_->text();
  if (query.isEmpty()) return;

  if (chatView_->find(query)) return;

  // No hay mas coincidencias hacia adelante -- se da la vuelta al principio
  // del documento y se intenta una vez mas.
  QTextCursor cursor = chatView_->textCursor();
  cursor.movePosition(QTextCursor::Start);
  chatView_->setTextCursor(cursor);
  chatView_->find(query);
}

void MainWindow::onSearchPrevClicked() {
  QString query = searchEdit_->text();
  if (query.isEmpty()) return;

  if (chatView_->find(query, QTextDocument::FindBackward)) return;

  // Igual que onSearchNextClicked pero dando la vuelta al final.
  QTextCursor cursor = chatView_->textCursor();
  cursor.movePosition(QTextCursor::End);
  chatView_->setTextCursor(cursor);
  chatView_->find(query, QTextDocument::FindBackward);
}

QListWidgetItem* MainWindow::findConversationItem(const std::string& key) const {
  for (int i = 0; i < conversationList_->count(); ++i) {
    QListWidgetItem* item = conversationList_->item(i);
    if (item->data(Qt::UserRole).toString().toStdString() == key) return item;
  }
  return nullptr;
}

void MainWindow::selectConversation(const std::string& key) {
  if (QListWidgetItem* item = findConversationItem(key)) {
    conversationList_->setCurrentItem(item);
  }
}

void MainWindow::updateSidebarUnreadStyle(const std::string& peerKey) {
  QListWidgetItem* item = findConversationItem(peerKey);
  if (!item) return;

  int count = 0;
  auto it = unreadCounts_.find(peerKey);
  if (it != unreadCounts_.end()) count = it->second;

  QFont font = item->font();
  font.setBold(count > 0);
  item->setFont(font);

  QString label = displayLabelFor(peerKey);
  item->setText(count > 0 ? QString("%1 (%2)").arg(label).arg(count) : label);
  item->setData(ConversationItem::NameRole, label);
  item->setData(ConversationItem::UnreadRole, count);
}

QString MainWindow::displayLabelFor(const std::string& key) const {
  auto it = groups_.find(key);
  if (it != groups_.end()) return QString::fromStdString(it->second.name);
  if (key == kSystemKey) return tr("Sistema");
  if (key == myUsername_) return tr("Tú");
  return QString::fromStdString(key);
}

void MainWindow::markUnread(const std::string& peerKey) {
  int newCount = ++unreadCounts_[peerKey];
  updateSidebarUnreadStyle(peerKey);

  if (localStore_.isUnlocked()) {
    try {
      localStore_.setUnreadCount(peerKey, newCount);
    } catch (const std::exception& e) {
      qWarning() << "LocalStore: fallo guardando contador de no leidos de"
                 << QString::fromStdString(peerKey) << ":" << e.what();
    }
  }
}

void MainWindow::clearUnread(const std::string& peerKey, bool tell) {
  auto it = unreadCounts_.find(peerKey);
  if (it == unreadCounts_.end() || it->second == 0) return;  // ya estaba limpio

  if (tell) messenger_.markRead(peerKey);
  unreadCounts_[peerKey] = 0;
  updateSidebarUnreadStyle(peerKey);

  if (localStore_.isUnlocked()) {
    try {
      localStore_.setUnreadCount(peerKey, 0);
    } catch (const std::exception& e) {
      qWarning() << "LocalStore: fallo limpiando contador de no leidos de"
                 << QString::fromStdString(peerKey) << ":" << e.what();
    }
  }
}

void MainWindow::loadUnreadCountsFromStore() {
  unreadCounts_ = localStore_.loadUnreadCounts();
  for (const auto& [key, count] : unreadCounts_) {
    (void)count;
    updateSidebarUnreadStyle(key);
  }
}

void MainWindow::onConversationSelected(QListWidgetItem* current, QListWidgetItem*) {
  if (!current) return;
  // No tiene sentido dejar una respuesta pendiente apuntando a un mensaje
  // de un chat distinto al que se esta a punto de escribir.
  cancelReply();
  activeConversation_ = current->data(Qt::UserRole).toString().toStdString();
  renderActiveConversation();

  if (activeConversation_ != kSystemKey) clearUnread(activeConversation_);

  setLoggedInUiState(loggedIn_);
  if (messageEdit_->isEnabled()) messageEdit_->setFocus();
  updateChatHeader();
}

void MainWindow::onNewChatClicked() {
  if (!loggedIn_) return;

  // Se queda abierto hasta que el servidor confirma que el usuario existe (ver
  // el case LookupUserResult de onFrameReceived).
  NewChatDialog dialog(this);
  newChatDialog_ = &dialog;
  connect(&dialog, &NewChatDialog::submitted, this, [this, &dialog](const QString& name) {
    const std::string peer = name.toStdString();
    // Si ya esta en la barra lateral no hay nada que comprobar.
    if (listedKeys_.count(peer)) {
      selectConversation(peer);
      dialog.accept();
      return;
    }
    pendingChatLookups_.insert(peer);
    Writer w;
    w.str(peer);
    net_.sendFrame(MsgType::LookupUser, w.take());
  });
  dialog.exec();
  pendingChatLookups_.clear();  // cancelado: lo que conteste ya no abre nada
}

// --- Grupos ---

void MainWindow::updateChatHeader() {
  const auto it = groups_.find(activeConversation_);
  const bool isGroup = it != groups_.end();
  chatTitleLabel_->setText(displayLabelFor(activeConversation_));

  QString detail;
  if (activeConversation_ == kSystemKey) {
    detail = tr("registro local");
  } else if (activeConversation_ == myUsername_) {
    detail = tr("notas para ti");
  } else if (isGroup) {
    detail = tr("CANAL CIFRADO · %1 miembros · admin: %2")
                 .arg(it->second.members.size())
                 .arg(QString::fromStdString(it->second.adminUsername));
  } else {
    detail = tr("CANAL CIFRADO · %1")
                 .arg(onlinePeers_.count(activeConversation_) ? tr("en linea") : tr("ausente"));
  }
  groupInfoLabel_->setText(detail);

  const bool isAdmin = isGroup && it->second.adminUsername == myUsername_;
  addMemberButton_->setVisible(isAdmin);
  kickButton_->setVisible(isAdmin);
  kickButton_->setEnabled(isAdmin && it->second.members.size() > 1);
  leaveGroupButton_->setVisible(isGroup);  // cualquier miembro puede salir, no solo el admin
}

void MainWindow::removeGroupFromSidebar(const std::string& groupId) {
  if (QListWidgetItem* item = findConversationItem(groupId)) {
    delete conversationList_->takeItem(conversationList_->row(item));
  }
  listedKeys_.erase(groupId);
  if (activeConversation_ == groupId) selectConversation(kSystemKey);
}

void MainWindow::onCreateGroupClicked() {
  if (!loggedIn_) return;

  QStringList contacts;
  for (const std::string& key : listedKeys_) {
    if (key == kSystemKey || groups_.count(key)) continue;
    contacts << QString::fromStdString(key);
  }
  contacts.sort();

  CreateGroupDialog dialog(contacts, this);
  if (dialog.exec() != QDialog::Accepted) return;

  QString name = dialog.resultName();
  if (name.isEmpty()) return;

  pendingGroupInvitees_.clear();
  for (const QString& contact : dialog.resultSelectedContacts()) {
    pendingGroupInvitees_.push_back(contact.toStdString());
  }

  Writer w;
  w.str(name.toStdString());
  net_.sendFrame(MsgType::CreateGroup, w.take());
}

void MainWindow::onKickClicked() {
  auto it = groups_.find(activeConversation_);
  if (it == groups_.end() || it->second.adminUsername != myUsername_) return;

  QStringList candidates;
  for (const std::string& member : it->second.members) {
    if (member != myUsername_) candidates << QString::fromStdString(member);
  }
  if (candidates.isEmpty()) return;

  bool ok = false;
  QString chosen = QInputDialog::getItem(this, tr("Expulsar miembro"), tr("Elige a quien expulsar:"),
                                         candidates, 0, /*editable=*/false, &ok);
  if (!ok || chosen.isEmpty()) return;

  Writer w;
  w.str(activeConversation_);
  w.str(chosen.toStdString());
  net_.sendFrame(MsgType::KickFromGroup, w.take());
}

void MainWindow::onLeaveGroupClicked() {
  auto it = groups_.find(activeConversation_);
  if (it == groups_.end()) return;
  std::string groupId = activeConversation_;
  QString name = displayLabelFor(groupId);
  if (QMessageBox::question(
          this, tr("Salir del grupo"),
          tr("¿Salir de '%1'? Para volver a entrar te tendran que invitar otra vez.").arg(name)) !=
      QMessageBox::Yes) {
    return;
  }
  if (!groups_.count(groupId)) return;  // expulsado mientras se decidia

  Writer w;
  w.str(groupId);
  net_.sendFrame(MsgType::LeaveGroup, w.take());

  // Salir es una accion propia -- se refleja ya en la UI sin esperar
  // confirmacion del servidor (a diferencia de una expulsion, que la
  // decide otra persona y por eso si hay que esperar su notificacion).
  groups_.erase(groupId);
  removeGroupFromSidebar(groupId);
  logSystem(tr("Has salido del grupo '%1'.").arg(name));
}

void MainWindow::onAddMemberClicked() {
  auto it = groups_.find(activeConversation_);
  if (it == groups_.end() || it->second.adminUsername != myUsername_) return;

  bool ok = false;
  QString username = QInputDialog::getText(this, tr("Anadir miembro"), tr("Usuario a invitar:"),
                                           QLineEdit::Normal, "", &ok)
                         .trimmed();
  if (!ok || username.isEmpty()) return;

  Writer w;
  w.str(activeConversation_);
  w.str(username.toStdString());
  net_.sendFrame(MsgType::InviteToGroup, w.take());
}

void MainWindow::onGroupInviteReceived(uint32_t inviteId, const std::string& groupName,
                                       const std::string& inviter) {
  auto* item = new QListWidgetItem(
      tr("%1 (invitado por %2)")
          .arg(QString::fromStdString(groupName), QString::fromStdString(inviter)));
  item->setData(Qt::UserRole, static_cast<qulonglong>(inviteId));
  inviteList_->addItem(item);
  updateInvitePanelVisibility();

  logSystem(tr("%1 te invito al grupo '%2' -- puedes aceptarla o rechazarla en el panel de "
               "invitaciones de la barra lateral.")
                .arg(QString::fromStdString(inviter), QString::fromStdString(groupName)));
}

void MainWindow::respondToGroupInvite(uint32_t inviteId, bool accept) {
  Writer w;
  w.u32(inviteId);
  net_.sendFrame(accept ? MsgType::AcceptGroupInvite : MsgType::RejectGroupInvite, w.take());
}

void MainWindow::onAcceptInviteClicked() { respondToSelectedInvite(true); }

void MainWindow::onRejectInviteClicked() { respondToSelectedInvite(false); }

void MainWindow::respondToSelectedInvite(bool accept) {
  QListWidgetItem* item = inviteList_->currentItem();
  if (!item) item = inviteList_->item(0);
  if (!item) return;

  uint32_t inviteId = static_cast<uint32_t>(item->data(Qt::UserRole).toULongLong());
  respondToGroupInvite(inviteId, accept);

  delete inviteList_->takeItem(inviteList_->row(item));
  updateInvitePanelVisibility();
}

void MainWindow::removeInvite(uint32_t inviteId) {
  for (int row = 0; row < inviteList_->count(); ++row) {
    if (inviteList_->item(row)->data(Qt::UserRole).toULongLong() != inviteId) continue;
    delete inviteList_->takeItem(row);
    break;
  }
  updateInvitePanelVisibility();
}

void MainWindow::updateInvitePanelVisibility() {
  bool hasInvites = inviteList_->count() > 0;
  inviteLabel_->setVisible(hasInvites);
  inviteList_->setVisible(hasInvites);
  acceptInviteButton_->setVisible(hasInvites);
  rejectInviteButton_->setVisible(hasInvites);
}

// --- Transferencia de archivos ---

QString MainWindow::uniqueDownloadPath(const QString& dir, const QString& filename) const {
  QString candidate = dir + "/" + filename;
  if (!QFile::exists(candidate)) return candidate;

  QFileInfo info(filename);
  QString base = info.completeBaseName();
  QString ext = info.suffix();
  for (int i = 1;; ++i) {
    QString altName =
        ext.isEmpty() ? QString("%1 (%2)").arg(base).arg(i) : QString("%1 (%2).%3").arg(base).arg(i).arg(ext);
    QString altPath = dir + "/" + altName;
    if (!QFile::exists(altPath)) return altPath;
  }
}

void MainWindow::onEmojiButtonClicked() {
  auto* picker = new EmojiPicker(this);
  connect(picker, &EmojiPicker::emojiSelected, this, &MainWindow::insertEmoji);

  // Se posiciona justo encima del boton que lo abrio, no en el centro de la
  // ventana -- se comporta como un desplegable, no como un dialogo aparte.
  QPoint pos = emojiButton_->mapToGlobal(QPoint(0, -picker->height()));
  picker->move(pos);
  picker->show();
}

void MainWindow::insertEmoji(const QString& emoji) {
  messageEdit_->insert(emoji);
  messageEdit_->setFocus();
}

void MainWindow::onAttachClicked() {
  if (!loggedIn_) return;

  QString path = QFileDialog::getOpenFileName(this, tr("Selecciona un archivo para enviar"));
  if (path.isEmpty()) return;

  startOutgoingFileTransfer(path);
}

void MainWindow::startOutgoingFileTransfer(const QString& path) {
  std::string peer = activeConversation_;
  if (peer.empty() || peer == kSystemKey) {
    logSystem(tr("Selecciona una conversacion antes de adjuntar un archivo."));
    return;
  }
  if (peer == myUsername_) {
    startSelfFileAttach(path);
    return;
  }
  beginUpload(path, peer, groups_.count(peer) != 0, /*ownAttachment=*/0);
}

bool MainWindow::beginUpload(const QString& path, const std::string& peer, bool isGroup,
                             int64_t ownAttachment) {
  // Ya no hace falta que el destinatario este en linea: el archivo se sube
  // al servidor de una vez, y solo un puntero pequeno (FileBlobPointer) va
  // por su canal cifrado -- ese si se pone en cola normal si esta
  // desconectado, igual que un mensaje de texto.
  if (outgoingTransfer_ || activeDownload_) {
    logSystem(tr("Ya hay una transferencia de archivo en curso, espera a que termine."));
    return false;
  }

  QFileInfo info(path);
  qint64 size = info.size();
  if (size <= 0) {
    logSystem(tr("No se pudo leer el archivo seleccionado."));
    return false;
  }
  if (static_cast<uint64_t>(size) > kMaxFileSize) {
    logSystem(tr("El archivo supera el limite de %1 MB de esta version.")
                 .arg(kMaxFileSize / (1024 * 1024)));
    return false;
  }

  auto file = std::make_unique<QFile>(path);
  if (!file->open(QIODevice::ReadOnly)) {
    logSystem(tr("No se pudo abrir el archivo seleccionado para leerlo."));
    return false;
  }

  OutgoingTransfer transfer;
  transfer.peer = peer;
  transfer.isGroup = isGroup;
  transfer.ownAttachment = ownAttachment;
  transfer.filename = info.fileName();
  transfer.totalSize = static_cast<uint64_t>(size);
  transfer.file = std::move(file);
  transfer.key = templar::crypto::generateFileKey();
  transfer.encryptor = std::make_unique<templar::crypto::FileEncryptor>(transfer.key);
  outgoingTransfer_ = std::move(transfer);

  Writer w;
  w.u64(outgoingTransfer_->totalSize);
  w.str(outgoingTransfer_->filename.toStdString());
  net_.sendFrame(MsgType::UploadBlobBegin, w.take());

  transferLabel_->setText(tr("Subiendo: %1").arg(outgoingTransfer_->filename));
  transferProgress_->setValue(0);
  transferLabel_->setVisible(true);
  transferProgress_->setVisible(true);
  // fileSendTimer_ arranca al llegar UploadBlobBeginOk con el blobId (ver
  // onFrameReceived) -- todavia no hay nada que mandar sin el.
  return true;
}

void MainWindow::startSelfFileAttach(const QString& path) {
  QFileInfo info(path);
  if (!info.exists() || !info.isFile()) {
    logSystem(tr("No se pudo leer el archivo seleccionado."));
    return;
  }

  // Se copia (no se referencia la ruta original) para que el enlace siga
  // funcionando aunque el archivo original se mueva, se renombre o se
  // borre despues -- coherente con lo que se espera de una nota guardada.
  QString destDir =
      QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + "/mis_archivos";
  QDir().mkpath(destDir);
  QString destPath = uniqueDownloadPath(destDir, info.fileName());

  if (!QFile::copy(path, destPath)) {
    logSystem(tr("No se pudo guardar una copia local del archivo."));
    return;
  }

  QFileInfo destInfo(destPath);
  double mb = static_cast<double>(destInfo.size()) / (1024.0 * 1024.0);
  QString sizeText = QString::number(mb, 'f', mb < 0.1 ? 3 : 1) + " MB";
  // rawHtml=true igual que el enlace de descarga normal -- este SI se
  // puede persistir tal cual (a diferencia de un puntero de blob, esto no
  // depende de ninguna clave que solo viva en memoria).
  QString link = "<a href='templar-selffile:" +
                QString::fromLatin1(QUrl::toPercentEncoding(destPath)) + "'>📄 " +
                info.fileName().toHtmlEscaped() + " (" + sizeText + ")</a>";
  logChat(myUsername_, LineKind::Own, QString::fromStdString(myUsername_), link, /*rawHtml=*/true);

  AttachmentRecord rec;
  rec.conversationKey = myUsername_;
  rec.own = true;
  rec.who = myUsername_;
  rec.filename = info.fileName().toStdString();
  rec.fileSize = static_cast<uint64_t>(destInfo.size());
  rec.localRef = destPath.toStdString();
  try {
    const int64_t id = localStore_.addAttachment(rec);
    if (messenger_.hasOtherDevices()) beginUpload(destPath, myUsername_, false, id);
  } catch (const std::exception& e) {
    qWarning() << "LocalStore: fallo guardando un adjunto:" << e.what();
  }
}

void MainWindow::sendNextFileChunk() {
  if (!outgoingTransfer_ || outgoingTransfer_->blobId.empty()) {
    fileSendTimer_->stop();
    return;
  }
  auto& t = *outgoingTransfer_;

  QByteArray buf = t.file->read(kFileChunkSize);
  // A diferencia del hash-al-final de antes: crypto_secretstream necesita
  // saber EN EL MOMENTO si un fragmento es el ultimo (para marcarlo TAG_FINAL),
  // no se puede anadir esa marca despues -- se calcula sin necesidad de
  // "mirar hacia adelante" porque ya sabemos t.totalSize de antemano.
  bool isLast = (t.sentBytes + static_cast<uint64_t>(buf.size())) >= t.totalSize;

  Bytes plainChunk(buf.constData(), buf.constData() + buf.size());
  Bytes cipherChunk = t.encryptor->encryptChunk(plainChunk, isLast);

  Writer w;
  w.str(t.blobId);
  w.blob(cipherChunk);
  net_.sendFrame(MsgType::UploadBlobChunk, w.take());

  t.sentBytes += static_cast<uint64_t>(buf.size());
  int percent = t.totalSize > 0 ? static_cast<int>((t.sentBytes * 100) / t.totalSize) : 100;
  transferProgress_->setValue(percent);

  if (isLast) {
    fileSendTimer_->stop();
    Writer end;
    end.str(t.blobId);
    net_.sendFrame(MsgType::UploadBlobEnd, end.take());
  }
}

void MainWindow::sendBlobPointerAndFinish() {
  if (!outgoingTransfer_) return;
  OutgoingTransfer t = std::move(*outgoingTransfer_);
  outgoingTransfer_.reset();
  t.file->close();

  Bytes keyBytes(t.key.begin(), t.key.end());
  Bytes headerBytes(t.encryptor->header().begin(), t.encryptor->header().end());
  Bytes pointerPayload = MessagePayload::encodeFileBlobPointer(t.blobId, t.filename.toStdString(),
                                                                t.totalSize, keyBytes, headerBytes);

  transferProgress_->setVisible(false);
  transferLabel_->setVisible(false);

  if (t.ownAttachment != 0) {
    try {
      localStore_.setAttachmentBlob(t.ownAttachment, t.blobId, keyBytes, headerBytes);
    } catch (const std::exception& e) {
      qWarning() << "LocalStore: fallo guardando un adjunto:" << e.what();
    }
    messenger_.shareOwn(t.peer, pointerPayload);
    return;
  }
  auto group = groups_.find(t.peer);
  if (t.isGroup && group == groups_.end()) return;  // ya no estamos en el
  messenger_.send(t.peer, t.isGroup ? &group->second.members : nullptr, pointerPayload);
}

QString MainWindow::rememberFile(const Messenger::Message& m) {
  const DecodedPayload& f = m.content;
  if (!isValidBlobId(f.blobId) || f.fileSize > kMaxFileSize ||
      f.fileKey.size() != templar::crypto::kFileKeyBytes ||
      f.fileHeader.size() != templar::crypto::kFileHeaderBytes) {
    logSystem(tr("Se rechaza un puntero de archivo invalido de %1.")
                  .arg(QString::fromStdString(m.sender)));
    return {};
  }

  AttachmentRecord rec;
  rec.conversationKey = m.conversation;
  rec.own = m.own;
  rec.who = m.sender;
  rec.filename = f.filename;
  rec.fileSize = f.fileSize;
  rec.createdAt = m.sentAt;
  rec.blobId = f.blobId;
  rec.fileKey = f.fileKey;
  rec.fileHeader = f.fileHeader;
  try {
    localStore_.addAttachment(rec);
  } catch (const std::exception& e) {
    qWarning() << "LocalStore: fallo guardando un adjunto:" << e.what();
  }

  const QString filename = QString::fromStdString(f.filename);
  if (m.own && !m.fromOtherDevice) return tr("Archivo enviado: %1").arg(filename);

  double mb = static_cast<double>(f.fileSize) / (1024.0 * 1024.0);
  QString sizeText = QString::number(mb, 'f', mb < 0.1 ? 3 : 1) + " MB";
  // La unica linea con HTML que generamos nosotros (ver ChatLine::rawHtml): el
  // nombre del archivo SI se escapa, porque viene de otra persona. El enlace
  // funciona hasta que el blob caduque en el servidor (30 dias).
  return "<a href='templar-download:" + QString::fromStdString(f.blobId) + "'>⬇ " +
         tr("Descargar") + " " + filename.toHtmlEscaped() + " (" + sizeText + ")</a>";
}

void MainWindow::onMessage(const Messenger::Message& m) {
  const bool isFile = m.content.kind == PayloadKind::FileBlobPointer;
  if (m.isGroup) knownGroupKeys_.insert(m.conversation);

  const QString text = isFile ? rememberFile(m) : QString::fromStdString(m.content.text);
  if (text.isEmpty()) return;
  const QString sender = QString::fromStdString(m.sender);
  logChat(m.conversation, m.own ? LineKind::Own : LineKind::Peer, sender, text,
          /*rawHtml=*/isFile && (!m.own || m.fromOtherDevice), /*persistText=*/QString(), m.sentAt,
          QString::fromStdString(m.content.replyToSender),
          QString::fromStdString(m.content.replyToText), m.uid);

  if (m.own) {
    // Si se ha contestado desde otro dispositivo, alli ya se habia leido.
    if (m.fromOtherDevice) clearUnread(m.conversation, /*tell=*/false);
    return;
  }
  if (m.conversation != activeConversation_) {
    markUnread(m.conversation);
  } else {
    messenger_.markRead(m.conversation);
  }
  if (trayIcon_ && shouldNotify()) {
    // Contenido generico a proposito: el texto real no aparece en la
    // notificacion del sistema (puede verse en la pantalla de bloqueo o quedar
    // en el historial).
    const QString body = m.isGroup ? (isFile ? tr("Nuevo archivo de %1") : tr("Nuevo mensaje de %1")).arg(sender)
                                   : (isFile ? tr("Nuevo archivo") : tr("Nuevo mensaje"));
    trayIcon_->showMessage(displayLabelFor(m.conversation), body, QSystemTrayIcon::Information, 4000);
  }
}

void MainWindow::onSendFailed(const std::string& to, OutboundQueue::Failure failure,
                              const QString& detail) {
  const QString peer = QString::fromStdString(to);
  switch (failure) {
    case OutboundQueue::Failure::BadSignature:
      logSystem(tr("Las claves de '%1' no estan bien firmadas -- posible intermediario. "
                   "Mensaje NO enviado.")
                    .arg(peer));
      break;
    case OutboundQueue::Failure::BadBundle:
      logSystem(tr("El servidor ha enviado claves ilegibles de '%1'. Mensaje NO enviado.").arg(peer));
      break;
    case OutboundQueue::Failure::ServerError:
      logSystem(tr("Mensaje NO enviado a '%1': %2").arg(peer, detail));
      break;
    case OutboundQueue::Failure::TooLong:
      logSystem(tr("Mensaje NO enviado: es demasiado largo."));
      break;
    case OutboundQueue::Failure::CryptoError:
      logSystem(tr("No se pudo cifrar un mensaje para '%1': %2").arg(peer, detail));
      break;
  }
}

void MainWindow::startBlobDownload(const std::string& blobId) {
  const auto pending =
      localStore_.isUnlocked() ? localStore_.attachmentByBlob(blobId) : std::nullopt;
  if (!pending || pending->fileKey.size() != templar::crypto::kFileKeyBytes ||
      pending->fileHeader.size() != templar::crypto::kFileHeaderBytes) {
    logSystem(tr("Ese archivo ya no esta disponible."));
    return;
  }
  if (activeDownload_) {
    logSystem(tr("Ya hay una descarga en curso, espera a que termine."));
    return;
  }

  templar::crypto::FileKey key{};
  templar::crypto::FileHeader header{};
  std::copy(pending->fileKey.begin(), pending->fileKey.end(), key.begin());
  std::copy(pending->fileHeader.begin(), pending->fileHeader.end(), header.begin());

  QString downloadsDir = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
  QDir().mkpath(downloadsDir);
  // .fileName() descarta cualquier componente de ruta (p.ej.
  // "../../etc/passwd") -- nunca hay que confiar en el nombre que manda el
  // otro lado como una ruta real.
  QString safeName = QFileInfo(QString::fromStdString(pending->filename)).fileName();
  if (safeName.isEmpty()) safeName = tr("archivo_recibido");
  QString destPath = uniqueDownloadPath(downloadsDir, safeName);

  auto file = std::make_unique<QFile>(destPath);
  if (!file->open(QIODevice::WriteOnly)) {
    logSystem(tr("No se pudo crear el archivo de destino para la descarga."));
    return;
  }

  ActiveBlobDownload active;
  active.blobId = blobId;
  active.attachmentId = pending->id;
  active.originKey = pending->conversationKey;
  active.sender = pending->who;
  active.filename = QFileInfo(destPath).fileName();
  active.totalSize = pending->fileSize;
  active.file = std::move(file);
  active.decryptor = std::make_unique<templar::crypto::FileDecryptor>(key, header);
  activeDownload_ = std::move(active);

  transferLabel_->setText(tr("Descargando: %1").arg(activeDownload_->filename));
  transferProgress_->setValue(0);
  transferLabel_->setVisible(true);
  transferProgress_->setVisible(true);

  Writer w;
  w.str(blobId);
  net_.sendFrame(MsgType::DownloadBlob, w.take());
}

void MainWindow::onBlobDataReceived(const std::string& blobId, const Bytes& chunk) {
  if (!activeDownload_ || activeDownload_->blobId != blobId) return;
  auto& d = *activeDownload_;

  try {
    templar::crypto::FileDecryptor::Result result = d.decryptor->decryptChunk(chunk);
    d.file->write(reinterpret_cast<const char*>(result.plaintext.data()),
                 static_cast<qint64>(result.plaintext.size()));
    d.receivedBytes += result.plaintext.size();
    if (result.isLast) d.finalTagSeen = true;

    int percent =
        d.totalSize > 0 ? static_cast<int>((d.receivedBytes * 100) / d.totalSize) : 100;
    transferProgress_->setValue(percent);
  } catch (const std::exception& e) {
    logChat(d.originKey, LineKind::Peer, QString::fromStdString(d.sender),
           tr("[ALERTA] Fallo descifrando '%1': %2").arg(d.filename, QString::fromUtf8(e.what())));
    activeDownload_.reset();
    transferProgress_->setVisible(false);
    transferLabel_->setVisible(false);
  }
}

void MainWindow::onBlobEndReceived(const std::string& blobId) {
  if (!activeDownload_ || activeDownload_->blobId != blobId) return;
  ActiveBlobDownload d = std::move(*activeDownload_);
  activeDownload_.reset();

  QString savedPath = d.file->fileName();
  d.file->close();

  transferProgress_->setVisible(false);
  transferLabel_->setVisible(false);

  if (d.finalTagSeen) {
    if (localStore_.isUnlocked()) {
      try {
        localStore_.setAttachmentLocalRef(d.attachmentId, savedPath.toStdString());
      } catch (const std::exception& e) {
        qWarning() << "LocalStore: fallo guardando donde esta un archivo:" << e.what();
      }
    }
    logChat(d.originKey, LineKind::Peer, QString::fromStdString(d.sender),
           tr("Archivo '%1' recibido y verificado -> %2").arg(d.filename, savedPath));
  } else {
    logChat(d.originKey, LineKind::Peer, QString::fromStdString(d.sender),
           tr("[ALERTA] El archivo '%1' llego incompleto (se corto en transito) -- no te fies "
              "del contenido.")
               .arg(d.filename));
  }
}

void MainWindow::onBlobNotFound(const std::string& blobId, const std::string& reason) {
  if (!activeDownload_ || activeDownload_->blobId != blobId) return;
  ActiveBlobDownload d = std::move(*activeDownload_);
  activeDownload_.reset();
  d.file->remove();

  transferProgress_->setVisible(false);
  transferLabel_->setVisible(false);

  logChat(d.originKey, LineKind::Peer, QString::fromStdString(d.sender),
         tr("[ALERTA] No se pudo descargar '%1': %2")
             .arg(d.filename, QString::fromStdString(reason)));
}

void MainWindow::cancelActiveTransfers() {
  fileSendTimer_->stop();
  outgoingTransfer_.reset();
  if (activeDownload_) activeDownload_->file->remove();  // a medias: se puede volver a pedir
  activeDownload_.reset();
  transferProgress_->setVisible(false);
  transferLabel_->setVisible(false);
}

// --- UI state ---

void MainWindow::setLoginError(const QString& message) {
  loginErrorLabel_->setText(message);
  loginErrorLabel_->setVisible(!message.isEmpty());
}

void MainWindow::setLoggedInUiState(bool loggedIn) {
  newChatButton_->setEnabled(loggedIn);
  createGroupButton_->setEnabled(loggedIn);
  bool isRealChat = (activeConversation_ != kSystemKey);
  messageEdit_->setEnabled(loggedIn && isRealChat);
  sendButton_->setEnabled(loggedIn && isRealChat);
  emojiButton_->setEnabled(loggedIn && isRealChat);
  attachButton_->setEnabled(loggedIn && isRealChat);
  composer_->setProperty("inactive", !(loggedIn && isRealChat));
  composer_->style()->unpolish(composer_);
  composer_->style()->polish(composer_);
}

// --- Slots de conexion/autenticacion ---

void MainWindow::onDisconnectClicked() { net_.disconnectFromServer(); }

void MainWindow::setAuthInFlight(bool inFlight) {
  authInFlight_ = inFlight;
  if (!inFlight) pendingAuth_ = AuthAction::None;
  // Los campos tambien: la contrasena se vuelve a leer al conectar.
  for (QWidget* w : std::initializer_list<QWidget*>{hostEdit_, portEdit_, usernameEdit_,
                                                    passwordEdit_, registerButton_, loginButton_}) {
    w->setEnabled(!inFlight);
  }
}

void MainWindow::startAuth(AuthAction action) {
  if (authInFlight_ || loggedIn_) return;
  setLoginError("");
  usernameEdit_->setText(usernameEdit_->text().trimmed());
  const QString host = hostEdit_->text().trimmed();
  const uint port = portEdit_->text().toUInt();
  if (host.isEmpty() || port == 0 || port > 65535) {
    setLoginError(tr("Escribe la direccion y el puerto del servidor."));
    return;
  }
  if (usernameEdit_->text().isEmpty() || passwordEdit_->text().toStdString().size() < 8) {
    setLoginError(
        tr("El usuario no puede estar vacio y la contrasena necesita al menos 8 caracteres."));
    return;
  }
  setAuthInFlight(true);
  pendingAuth_ = action;
  statusLabel_->setText(tr("Conectando..."));
  QSettings().setValue("lastServerAddress", host + ":" + portEdit_->text());
  // Siempre una conexion nueva: el servidor corta a los 20 s a quien se queda
  // sin iniciar sesion.
  net_.connectToServer(host, static_cast<quint16>(port));
}

void MainWindow::sendPendingAuth() {
  const std::string username = usernameEdit_->text().toStdString();
  const std::string password = passwordEdit_->text().toStdString();
  if (pendingAuth_ == AuthAction::Register) {
    messenger_.registerAccount(username, password);
  } else if (pendingAuth_ == AuthAction::Login) {
    myUsername_ = username;
    QSettings().setValue("lastUsername", usernameEdit_->text());
    messenger_.login(username, password);
  }
}

void MainWindow::onRegisterClicked() { startAuth(AuthAction::Register); }

void MainWindow::onLoginClicked() { startAuth(AuthAction::Login); }

void MainWindow::onRegistered() {
  logSystem(tr("Registro exitoso. Iniciando sesion..."));
  pendingAuth_ = AuthAction::Login;
  sendPendingAuth();
}

void MainWindow::onAuthFailed(const QString& reason) {
  closeLinkDialogs();
  setAuthInFlight(false);
  setLoginError(reason);
  logSystem(tr("Error de inicio de sesion: %1").arg(reason));
}

void MainWindow::onLinkRequired(const QString& code, int devicesOnline) {
  closeLinkDialogs();
  auto* dialog = new LinkCodeDialog(code, devicesOnline, this);
  dialog->setAttribute(Qt::WA_DeleteOnClose);
  linkCodeDialog_ = dialog;
  connect(dialog, &LinkCodeDialog::resetRequested, &messenger_, &Messenger::resetAccount);
  connect(dialog, &QDialog::rejected, this, [this] {
    setAuthInFlight(false);
    net_.disconnectFromServer();
  });
  dialog->open();
}

void MainWindow::onLinkPending(quint32 requestId, const QString& deviceName) {
  auto* dialog = new LinkApproveDialog(
      deviceName, [this, requestId](const QString& code) { return messenger_.approveLink(requestId, code); },
      this);
  dialog->setAttribute(Qt::WA_DeleteOnClose);
  approveDialogs_[requestId] = dialog;
  connect(dialog, &QDialog::rejected, &messenger_,
          [this, requestId] { messenger_.rejectLink(requestId); });
  if (trayIcon_ && shouldNotify()) {
    trayIcon_->showMessage(tr("Dispositivo nuevo"), tr("Alguien quiere entrar en tu cuenta."),
                           QSystemTrayIcon::Warning, 8000);
  }
  dialog->open();
}

void MainWindow::closeLinkDialogs() {
  // Sin pasar por reject(), que significa que lo ha decidido la persona.
  if (linkCodeDialog_) linkCodeDialog_->deleteLater();
  linkCodeDialog_.clear();
  for (auto& [_, dialog] : approveDialogs_) {
    if (dialog) dialog->deleteLater();
  }
  approveDialogs_.clear();
}

void MainWindow::onLoggedIn() {
  closeLinkDialogs();
  setLoginError("");
  loggedIn_ = true;
  setAuthInFlight(false);
  passwordEdit_->clear();
  setLoggedInUiState(true);
  connectedAsLabel_->setText("TEMPLAR // " + QString::fromStdString(myUsername_));
  logSystem(tr("Sesion iniciada como %1.").arg(QString::fromStdString(myUsername_)));
  stack_->setCurrentWidget(chatPage_);

  // Antes de cargar el historial, para que quede siempre la segunda, justo
  // despues de "Sistema".
  ensureConversationListed(myUsername_, tr("Tú"));
  try {
    loadHistoryFromStore();
    loadUnreadCountsFromStore();
  } catch (const std::exception& e) {
    logSystem(tr("No se pudo restaurar el almacen local por completo: %1")
                  .arg(QString::fromUtf8(e.what())));
  }
}

// --- Slots de chat ---

void MainWindow::onSendClicked() {
  if (!loggedIn_) return;

  std::string peer = activeConversation_;
  std::string text = messageEdit_->text().toStdString();
  if (peer.empty() || peer == kSystemKey || text.empty()) return;

  auto group = groups_.find(peer);
  messenger_.send(peer, group != groups_.end() ? &group->second.members : nullptr,
                  encodeOutgoingText(text));
  messageEdit_->clear();
  cancelReply();
}

void MainWindow::onNetConnected() {
  QString endpoint = hostEdit_->text() + ":" + portEdit_->text();
  statusLabel_->setText(tr("Conectado a %1").arg(endpoint));
  logSystem(tr("Conectado a %1").arg(endpoint));
  sendPendingAuth();
}

void MainWindow::clearAccountState() {
  localStore_.lock();
  cancelReply();
  conversations_.clear();
  listedKeys_.clear();
  groups_.clear();
  knownGroupKeys_.clear();
  unreadCounts_.clear();
  onlinePeers_.clear();
  pendingGroupInvitees_.clear();
  inviteList_->clear();
  updateInvitePanelVisibility();
  {
    QSignalBlocker blocker(conversationList_);
    conversationList_->clear();
  }
  activeConversation_ = kSystemKey;
  ensureConversationListed(kSystemKey, tr("Sistema"));
  conversationList_->setCurrentRow(0);
  updateChatHeader();
  renderActiveConversation();
}

void MainWindow::onNetDisconnected() {
  const int unsent = messenger_.logout();
  closeLinkDialogs();
  statusLabel_->setText(tr("Desconectado."));
  if (!loggedIn_) {
    // Sin nada en marcha es el corte normal por no iniciar sesion: no debe
    // borrar lo escrito ni tapar el error que se este leyendo.
    if (authInFlight_) setLoginError(tr("El servidor cerro la conexion."));
    setAuthInFlight(false);
    return;
  }
  loggedIn_ = false;
  if (newChatDialog_) newChatDialog_->reject();
  setLoggedInUiState(false);
  clearAccountState();
  logSystem(tr("Conexion cerrada."));
  cancelActiveTransfers();
  pendingChatLookups_.clear();
  if (unsent > 0) {
    setLoginError(tr("Se corto la conexion y %n mensaje(s) no llegaron a salir.", nullptr, unsent));
  }
  stack_->setCurrentWidget(loginPage_);
}

void MainWindow::onCertificateNeedsTrust(const QString& host, quint16 port,
                                         const QString& fingerprint, bool changed) {
  statusLabel_->setText(tr("Certificado sin confirmar."));
  // En grupos de 4, para poder compararla de un vistazo.
  QString pretty = fingerprint.toUpper();
  for (int i = pretty.size() - 4; i > 0; i -= 4) pretty.insert(i, ' ');

  auto* box = new QMessageBox(this);
  box->setAttribute(Qt::WA_DeleteOnClose);
  box->setIcon(changed ? QMessageBox::Critical : QMessageBox::Warning);
  box->setTextFormat(Qt::PlainText);
  box->setWindowTitle(changed ? tr("El certificado ha cambiado") : tr("Servidor sin verificar"));
  box->setText(
      (changed ? tr("%1:%2 presenta un certificado distinto al de siempre. Puede que se haya "
                    "reinstalado el servidor, o que alguien este interceptando la conexion para "
                    "quedarse con tu contrasena. No sigas sin preguntar a quien lo administra.")
               : tr("Es la primera vez que te conectas a %1:%2 y su certificado no lo avala "
                    "ninguna autoridad. Comprueba con quien lo administra que la huella es esta."))
          .arg(host)
          .arg(port));
  box->setInformativeText(tr("Huella SHA-256:\n%1").arg(pretty));
  auto* trust = box->addButton(tr("Confiar y conectar"), QMessageBox::AcceptRole);
  auto* cancel = box->addButton(tr("Cancelar"), QMessageBox::RejectRole);
  box->setDefaultButton(cancel);
  box->setEscapeButton(cancel);
  connect(box, &QMessageBox::buttonClicked, this, [=, this](QAbstractButton* clicked) {
    if (clicked != trust) {
      setAuthInFlight(false);
      statusLabel_->setText(tr("Desconectado."));
      return;
    }
    statusLabel_->setText(tr("Conectando..."));
    net_.trustCertificateAndReconnect(host, port, fingerprint);
  });
  box->open();
}

void MainWindow::onNetError(QString message) {
  statusLabel_->setText(tr("Error: %1").arg(message));
  logSystem(tr("Error de red: %1").arg(message));
  if (authInFlight_) {
    messenger_.logout();
    closeLinkDialogs();
    setAuthInFlight(false);
    setLoginError(message);
  }
}

void MainWindow::onFrameReceived(MsgType type, Bytes payload) {
  try {
    if (messenger_.handleFrame(type, payload)) return;
    switch (type) {
      case MsgType::UploadBlobBeginOk: {
        if (!outgoingTransfer_) break;
        Reader r(payload);
        outgoingTransfer_->blobId = r.str();
        fileSendTimer_->start(0);  // ya tenemos blobId, ahora si se puede empezar a mandar
        break;
      }
      case MsgType::UploadBlobBeginErr: {
        Reader r(payload);
        logSystem(
            tr("No se pudo empezar a subir el archivo: %1").arg(QString::fromStdString(r.str())));
        outgoingTransfer_.reset();
        transferLabel_->setVisible(false);
        transferProgress_->setVisible(false);
        break;
      }
      case MsgType::UploadBlobEndOk:
        sendBlobPointerAndFinish();
        break;
      case MsgType::UploadBlobEndErr: {
        Reader r(payload);
        logSystem(
            tr("Fallo terminando de subir el archivo: %1").arg(QString::fromStdString(r.str())));
        outgoingTransfer_.reset();
        transferLabel_->setVisible(false);
        transferProgress_->setVisible(false);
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
        onBlobNotFound(blobId, reason);
        break;
      }
      case MsgType::PresenceUpdate: {
        Reader r(payload);
        std::string username = r.str();
        bool online = r.u8() != 0;
        if (QListWidgetItem* item = findConversationItem(username)) {
          item->setIcon(presenceIcon(online));
        }
        if (online) {
          onlinePeers_.insert(username);
        } else {
          onlinePeers_.erase(username);
        }
        if (username == activeConversation_) updateChatHeader();
        break;
      }
      case MsgType::GroupCreated: {
        Reader r(payload);
        std::string groupId = r.str();
        std::string name = r.str();

        GroupInfo info;
        info.id = groupId;
        info.name = name;
        info.adminUsername = myUsername_;
        info.members = {myUsername_};
        groups_[groupId] = info;
        knownGroupKeys_.insert(groupId);
        if (localStore_.isUnlocked()) {
          try {
            localStore_.rememberGroupKey(groupId);
          } catch (const std::exception& e) {
            qWarning() << "LocalStore: fallo recordando el grupo" << QString::fromStdString(groupId)
                      << ":" << e.what();
          }
        }

        ensureConversationListed(groupId, QString::fromStdString(name));
        selectConversation(groupId);
        logSystem(tr("Grupo '%1' creado.").arg(QString::fromStdString(name)));

        for (const std::string& invitee : pendingGroupInvitees_) {
          Writer w;
          w.str(groupId);
          w.str(invitee);
          net_.sendFrame(MsgType::InviteToGroup, w.take());
        }
        pendingGroupInvitees_.clear();
        break;
      }
      case MsgType::GroupInvite: {
        Reader r(payload);
        uint32_t inviteId = r.u32();
        r.str();  // groupId: no hace falta guardarlo, el servidor ya lo resuelve por inviteId
        std::string groupName = r.str();
        std::string inviter = r.str();
        onGroupInviteReceived(inviteId, groupName, inviter);
        break;
      }
      case MsgType::GroupInviteResolved: {
        Reader r(payload);
        removeInvite(r.u32());
        break;
      }
      case MsgType::GroupMemberJoined: {
        Reader r(payload);
        std::string groupId = r.str();
        std::string username = r.str();

        auto it = groups_.find(groupId);
        if (it != groups_.end()) {
          auto& members = it->second.members;
          if (std::find(members.begin(), members.end(), username) == members.end()) {
            members.push_back(username);
          }
          if (username != myUsername_) {
            logChat(groupId, LineKind::System, QString(),
                   tr("%1 se unio al grupo.").arg(QString::fromStdString(username)));
          }
          if (groupId == activeConversation_) updateChatHeader();
        }
        break;
      }
      case MsgType::GroupMemberKicked: {
        Reader r(payload);
        std::string groupId = r.str();
        std::string username = r.str();

        if (username == myUsername_) {
          groups_.erase(groupId);
          removeGroupFromSidebar(groupId);
          logSystem(tr("Has sido expulsado de un grupo."));
        } else {
          auto it = groups_.find(groupId);
          if (it != groups_.end()) {
            auto& members = it->second.members;
            members.erase(std::remove(members.begin(), members.end(), username), members.end());
            logChat(groupId, LineKind::System, QString(),
                   tr("%1 fue expulsado del grupo.").arg(QString::fromStdString(username)));
            if (groupId == activeConversation_) updateChatHeader();
          }
        }
        break;
      }
      case MsgType::GroupMemberLeft: {
        Reader r(payload);
        std::string groupId = r.str();
        std::string username = r.str();
        std::string currentAdmin = r.str();

        // Quien se va nunca recibe esta notificacion de vuelta (ya
        // actualizo su propia UI al mandar LeaveGroup), asi que este caso
        // siempre es sobre otro miembro.
        auto it = groups_.find(groupId);
        if (it != groups_.end()) {
          auto& members = it->second.members;
          members.erase(std::remove(members.begin(), members.end(), username), members.end());
          it->second.adminUsername = currentAdmin;
          logChat(groupId, LineKind::System, QString(),
                 tr("%1 salio del grupo.").arg(QString::fromStdString(username)));
          if (groupId == activeConversation_) updateChatHeader();
        }
        break;
      }
      case MsgType::MyGroups: {
        Reader r(payload);
        uint32_t count = r.u32();

        std::unordered_set<std::string> freshIds;
        for (uint32_t i = 0; i < count; ++i) {
          GroupInfo info;
          info.id = r.str();
          info.name = r.str();
          info.adminUsername = r.str();
          uint32_t memberCount = r.u32();
          info.members.reserve(memberCount);
          for (uint32_t j = 0; j < memberCount; ++j) info.members.push_back(r.str());

          freshIds.insert(info.id);
          groups_[info.id] = info;
          knownGroupKeys_.insert(info.id);
          if (localStore_.isUnlocked()) {
            try {
              localStore_.rememberGroupKey(info.id);
            } catch (const std::exception& e) {
              qWarning() << "LocalStore: fallo recordando el grupo"
                        << QString::fromStdString(info.id) << ":" << e.what();
            }
          }
          ensureConversationListed(info.id, QString::fromStdString(info.name));
          updateSidebarUnreadStyle(info.id);
        }

        // Grupos que conociamos pero ya no aparecen en el snapshot (p.ej.
        // nos expulsaron mientras estabamos desconectados): se quitan.
        for (auto it = groups_.begin(); it != groups_.end();) {
          if (freshIds.count(it->first)) {
            ++it;
            continue;
          }
          removeGroupFromSidebar(it->first);
          it = groups_.erase(it);
        }
        updateChatHeader();
        break;
      }
      case MsgType::LookupUserResult: {
        Reader r(payload);
        std::string username = r.str();
        bool exists = r.u8() != 0;
        if (pendingChatLookups_.erase(username) == 0) break;
        if (exists) {
          ensureConversationListed(username, QString::fromStdString(username));
          selectConversation(username);
          if (newChatDialog_) newChatDialog_->accept();
        } else if (newChatDialog_) {
          newChatDialog_->showError(
              tr("El usuario '%1' no existe.").arg(QString::fromStdString(username)));
        }
        break;
      }
      case MsgType::GroupErr: {
        Reader r(payload);
        std::string context = r.str();
        QString message = QString::fromStdString(r.str());
        logSystem(tr("Error de grupo (%1): %2").arg(QString::fromStdString(context), message));
        break;
      }
      default:
        break;
    }
  } catch (const std::exception& e) {
    logSystem(tr("Error procesando mensaje del servidor: %1").arg(QString::fromUtf8(e.what())));
  }
}

}  // namespace templar::client
