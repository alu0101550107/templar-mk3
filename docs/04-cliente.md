# 04 -- El cliente: Qt, MainWindow, LocalStore

Archivos principales: `client/src/{MainWindow,NetworkManager,CryptoEngine,
LocalStore,MessagePayload}.{hpp,cpp}`.

## Señales y slots de Qt, en dos parrafos

Si nunca has usado Qt: el patron central es "señales y slots". Un objeto
`QPushButton` **emite** una señal (`clicked()`) cuando lo pulsan. En
cualquier otro sitio del programa puedes **conectar** esa señal a un
**slot** (un metodo normal, marcado `private slots:` en la clase) para que
se llame automaticamente cuando la señal se dispare:

```cpp
connect(sendButton_, &QPushButton::clicked, this, &MainWindow::onSendClicked);
```

Es como un callback tipado y verificado en tiempo de compilacion, pero
desacoplado: `QPushButton` no sabe nada de `MainWindow`, ni le importa
quien (si alguien) esta escuchando. Todo el codigo de este proyecto que
reacciona a algo -- un clic, datos que llegan por red, un timer -- esta
organizado asi. El constructor de `MainWindow` (`MainWindow.cpp:45-101`) es
basicamente una lista larga de estos `connect()`, cableando cada boton/señal
a su slot.

## La forma del archivo: dos pantallas en un `QStackedWidget`

`MainWindow` tiene un `QStackedWidget` con dos paginas (`buildLoginPage()` y
`buildChatPage()`) -- solo una visible a la vez, se cambia con
`stack_->setCurrentWidget(...)` al loguear/desconectar. Vale la pena leer
esas dos funciones primero: construyen literalmente todos los widgets y
dejan claro que existe en la interfaz antes de mirar la logica que los
mueve.

## NetworkManager: el socket, envuelto

`client/src/NetworkManager.hpp`/`.cpp`. Une dos cosas: un `QSslSocket` (la
conexion TLS de verdad) y un `FrameParser` (el mismo de
[01-protocolo-de-red.md](01-protocolo-de-red.md), reusado tal cual).

El flujo de datos ENTRANTES:

```cpp
void NetworkManager::onReadyRead() {
  QByteArray chunk = socket_.readAll();
  parser_.feed(...);
  while (auto frame = parser_.next()) {
    emit frameReceived(frame->type, frame->payload);
  }
}
```

`onReadyRead()` es un slot conectado a `QSslSocket::readyRead` -- Qt lo
llama automaticamente cada vez que hay bytes nuevos en el socket. El
`while` es necesario por la misma razon que en el servidor: puede haber
llegado mas de un frame completo de golpe.

`connectToServer()` no dispara `connected()` en cuanto el TCP conecta --
espera al *handshake* TLS completo Y a que el certificado sea de fiar
(`onEncrypted()`). Solo entonces emite la señal `connected()` que el resto
del programa escucha:

- **Avalado por una autoridad** (Let's Encrypt): se acepta, y en
  `known_hosts.txt` queda la marca `CA`. Si ese servidor presenta despues un
  autofirmado, se avisa igual que con un cambio de huella.
- **Autofirmado nuevo o distinto al de siempre**: se cierra la conexion sin
  enviar nada y se emite `certificateNeedsTrust`. La interfaz enseña la
  huella y solo `trustCertificateAndReconnect()` la guarda y reconecta.
- **En loopback** (127.0.0.1) se confia sin preguntar.

Una conexion muerta se detecta con keepalive TCP y `TCP_USER_TIMEOUT`; el
handshake tiene 15 s de limite.

## OutboundQueue: una sola cola de salida

`client/src/OutboundQueue.hpp`/`.cpp`. Todo lo que se cifra pasa por aqui, en
orden. Si no hay sesion con el destinatario, la cola pide su bundle y espera:
como `PrekeyBundle` no dice de quien es, solo puede haber una peticion en
curso. Asi dos mensajes seguidos a un contacto nuevo salen los dos, y un
grupo con varios miembros nuevos no mezcla sus bundles.

## AttachmentLink: el historial guardado no es HTML de fiar

`client/src/AttachmentLink.hpp`/`.cpp`. Los adjuntos se guardan en el
historial como un enlace HTML. Al pintarlo nunca se usa ese HTML: se analiza
de forma estricta y se vuelve a generar. Si no encaja exactamente, se enseña
como texto, y lo que escribe un contacto no puede colar etiquetas.

## CryptoEngine: el puente entre la cripto pura y la red

`client/src/CryptoEngine.hpp`/`.cpp`. Mantiene la `Identity` propia y un
mapa `peer -> DoubleRatchet` (`sessions_`) con las conversaciones ya
establecidas. Cuatro metodos publicos, dos pares:

- `encryptFirst`/`decryptFirst`: el primer mensaje de una conversacion
  nueva -- ejecutan X3DH por dentro y dejan la sesion creada.
- `encryptNext`/`decryptNext`: mensajes siguientes de una sesion que ya
  existe -- van directos a `DoubleRatchet::encrypt`/`decrypt`.

`MainWindow` decide cual usar mirando `crypto_.hasSession(peer)` antes de
mandar cualquier cosa (ver `onSendClicked`, `MainWindow.cpp`). Este objeto
no sabe nada de Qt ni de sockets -- solo cifra/descifra bytes dado un
nombre de usuario como clave. Es el que hace de "traductor" entre lo que
llega/sale por `NetworkManager` (bytes+metadatos de protocolo) y lo que
entiende `crypto/` (bundles, mensajes de ratchet).

## MessagePayload: que hay DENTRO del plaintext

`client/src/MessagePayload.hpp`/`.cpp`. El Double Ratchet cifra `Bytes`
crudos sin saber que significan -- pero un mensaje real necesita distinguir
"esto es texto" de "esto es un trozo de un archivo". `MessagePayload` es un
framing pequeño e interno (nada que ver con el framing de red) que envuelve
el plaintext ANTES de cifrarlo:

```cpp
enum class PayloadKind : uint8_t { Text = 0, FileMeta = 1, FileChunk = 2, FileEnd = 3 };
```

`MessagePayload::encodeText("hola")` produce los bytes que de verdad se le
pasan a `crypto_.encryptNext(...)`; al otro lado, tras descifrar,
`MessagePayload::decode(plaintext)` dice de que tipo era y da acceso a los
campos correspondientes (`decoded.text`, `decoded.filename`, `decoded.chunk`...).
Asi, transferir un archivo reusa exactamente el mismo canal cifrado que un
mensaje de texto -- para el Double Ratchet y para el servidor, un
`FileChunk` es indistinguible de cualquier otro blob cifrado.

## Ficha del chat (solo movil)

`phone/qml/ChatInfoPage.qml`, al tocar el nombre en la cabecera de un chat:
enlaces, multimedia y documentos compartidos. Los enlaces salen del historial
(`ClientController::chatLinks`); los archivos, de la tabla `attachments` de
`LocalStore`, que apunta tanto lo enviado como lo recibido junto con su clave.
Asi se pueden volver a bajar mientras el servidor conserve el blob (30 dias), y
`local_ref` dice donde esta la copia ya descargada.

Las miniaturas van en `<almacen>.tdb.mini/`, una por archivo y cifradas con la
misma clave que el almacen. Solo se generan de fotos que ya estan en el
dispositivo: no se descarga nada sin pulsarlo.

## LocalStore: SQLite en memoria, cifrado a disco

`client/src/LocalStore.hpp`/`.cpp`. Esta es la pieza que hace que cerrar la
app y volver a abrirla no pierda nada. Vale la pena entender el mecanismo
porque es poco habitual:

1. Al desbloquear (`unlock(username, password)`), se deriva una clave de 32
   bytes de la contrasena via **Argon2id** (`crypto_pwhash`,
   `deriveKey()`) -- lento a proposito, para que probar contraseñas por
   fuerza bruta sobre el archivo robado sea caro.
2. Si ya existe un archivo en disco para ese username, se lee, se
   **descifra** (XChaCha20-Poly1305 con esa clave) y el resultado -- una
   base de datos SQLite completa serializada -- se carga con
   `sqlite3_deserialize` **en memoria**. A partir de ahi, todas las
   consultas (`appendHistoryLine`, `saveSession`, ...) son SQL normal contra
   esa base de datos en RAM.
3. Tras cada mutacion, `persistToDisk()` vuelve a serializar la base de
   datos entera (`sqlite3_serialize`), la cifra, y la escribe a disco de
   forma atomica (`QSaveFile`: si la escritura falla o se corta, el archivo
   anterior sigue intacto).

Tablas: `identity` (las claves privadas de X3DH), `sessions` (el estado
serializado de cada `DoubleRatchet`, uno por peer), `history` (cada linea de
chat, con `conversation_key` -- username del peer, o id de grupo, o `""`
para el log de sistema), `unread_counts`, `known_groups` (ver
[05-grupos.md](05-grupos.md)), `one_time_prekeys` (la mitad PRIVADA de las
OTPK propias, hasta que se consuman).

El nombre del archivo lleva un sufijo hash del usuario, para que dos nombres
parecidos no compartan almacen. Uno con el nombre antiguo se adopta si la
contraseña lo abre.

`migrateSchema()` es el mecanismo para cuando el formato de una tabla
cambia entre versiones del programa: usa `PRAGMA table_info(tabla)` para
detectar columnas viejas o que faltan, y aplica un `ALTER TABLE` no
destructivo cuando es posible (p.ej. añadir `created_at` conservando todo
el historial existente) o recrea la tabla vacia cuando el formato antiguo
no se puede traducir de forma limpia (con un comentario explicando por
que en cada caso). Se llama SIEMPRE antes de la primera consulta, tanto en
una base de datos recien creada como en una restaurada de disco.

## MainWindow: donde se junta todo

`client/src/MainWindow.hpp`/`.cpp` es el archivo mas grande del proyecto
porque es literalmente donde toda la orquestacion vive: recibe eventos de
`NetworkManager` (`onFrameReceived`, un `switch` sobre `MsgType` del mismo
estilo que `Router::handleFrame` en el servidor), decide que hacer con
`CryptoEngine` y `LocalStore`, y actualiza los widgets.

Un patron que se repite mucho y vale la pena reconocer: **separar la accion
real de la parte que abre un dialogo modal**. Por ejemplo,
`onAttachClicked()` solo abre el `QFileDialog` y, si el usuario elige un
archivo, llama a `startOutgoingFileTransfer(path)` -- que es donde esta TODA
la logica real. La razon es doble: (1) es mejor diseño, separa "pedir un
dato al usuario" de "que hacer con el dato", y (2) hace que se pueda probar
`startOutgoingFileTransfer` directamente en un test automatizado
(`QMetaObject::invokeMethod`) sin tener que lidiar con un dialogo modal de
verdad, que es notoriamente fragil de automatizar. El mismo patron se repite
con las invitaciones a grupo: en vez de un `QMessageBox` modal que
interrumpiria lo que estuvieras haciendo, la invitacion se queda en un panel
no-modal de la barra lateral (`inviteList_`) hasta que la mires.

Otro patron: **`ensureConversationListed(key, label)` es idempotente**. Se
llama desde muchos sitios distintos (recibir un mensaje, crear un grupo,
cargar el historial al loguear...) y siempre es seguro llamarla aunque esa
conversacion ya este listada -- comprueba `listedKeys_` y no hace nada si
ya estaba. Esto evita que cada sitio que "podria ser la primera vez que se
ve a este peer" tenga que llevar la cuenta el mismo de si ya la anadio o no.

## El cliente movil: ClientController

`phone/src/ClientController.{hpp,cpp}` hace en el movil lo que `MainWindow`
en el escritorio, sin widgets: expone propiedades y metodos a QML. Dos
estados que conviene no confundir:

- `loggedIn`: hay una sesion abierta. Sobrevive a los cortes de red, asi que
  el chat sigue en pantalla.
- `online`: ahora mismo hay conexion y login hecho.

Al perder la conexion reintenta a los 1, 2, 5, 10, 30 y 60 s, y de inmediato
si el sistema avisa de que vuelve la red o la app pasa a primer plano. Para
poder repetir el login, la contraseña se queda en memoria (nunca en disco)
hasta cerrar sesion. El protocolo no tiene ping: para saber si la conexion
sigue viva se manda un `LookupUser` del propio usuario y se espera 8 s.

El escritorio no reconecta solo.

### Avisos con la app cerrada, sin Google

Quitar la app de recientes mata el proceso (en HyperOS siempre: se ve como
`SwipeUpClean` en `adb shell dumpsys activity exit-info com.templar.phone`), asi
que la conexion de `ClientController` no sirve para avisar. Lo hace un
**vigilante** aparte, en Java y sin Qt:

1. Tras el login, la app registra en el servidor un token aleatorio
   (`SetWatch`). Solo sirve para saber que hay mensajes y de quien: con el no se
   puede leer, enviar ni confirmar nada, y la contraseña no se guarda.
2. `ConnectionService` (servicio en primer plano) aloja a `Watcher`, que abre su
   propia conexion TLS con ese token, comprueba el certificado aceptado en la
   app y recibe un `WatchEvent` por mensaje.
3. `NotificationHelper` enseña un aviso por conversacion. El id del mensaje evita
   repetirlo si tambien llega por la app.

Si el sistema mata el proceso lo levantan `START_STICKY`, una alarma cada 5
minutos (que ademas comprueba la conexion con un `Ping`) y `BootReceiver` al
reiniciar el movil. No se mantiene la CPU despierta: el paquete que llega la
despierta, y se retiene solo unos segundos.

Para depurar: `adb logcat -s TemplarWatch TemplarNotif`.

El aspecto es el de una terminal: JetBrains Mono, lineas de barrido, cada
mensaje como `[hora] nombre>` y color propio para cada lado. El tamaño de
letra (`ThemeController::textSize`, de 13 a 24) se cambia en Ajustes; los
controles tactiles miden 48 px como minimo.
