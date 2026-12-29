#pragma once

#include <cstdint>
#include <optional>

#include "templar/Wire.hpp"

namespace templar::proto {

enum class MsgType : uint8_t {
  // --- Cuentas y dispositivos ---
  // Una cuenta puede tener varios dispositivos. Cada uno tiene sus claves, su
  // buzon y un token secreto que, ademas de la contrasena, hace falta para
  // entrar como el. "card" es una crypto::DeviceCard serializada.

  // Cliente -> servidor: str username, str password, blob card, blob
  // signedPrekeyPub, blob signedPrekeySig, blob token (32 bytes), str
  // deviceName. Crea la cuenta con su primer dispositivo.
  Register = 1,
  // u32 deviceId.
  RegisterOk = 2,
  RegisterErr = 3,
  // str username, str password, blob token (vacio si este dispositivo no esta
  // vinculado). Respuestas: LoginOk, LoginErr o LinkRequired.
  Login = 4,
  // u32 deviceId.
  LoginOk = 5,
  LoginErr = 6,
  // u32 n, n * blob: claves de un solo uso de este dispositivo.
  PublishOtpk = 7,
  // str username, u32 n, n * u32 deviceId (n = 0: todos los que tenga).
  FetchPrekeyBundle = 8,
  // str username, u32 n, y por cada uno: u32 deviceId, blob card, blob
  // signedPrekeyPub, blob signedPrekeySig, blob oneTimePrekey (vacio si no
  // quedan). Nunca incluye el dispositivo que pregunta.
  PrekeyBundle = 9,
  // str username, str motivo.
  PrekeyBundleErr = 10,
  // blob messageId (16 bytes), str to, str groupId (vacio si es 1-a-1), u32
  // onlyDevice (0 = todos), u8 quiet, u32 n, y por cada dispositivo de `to`:
  // u32 deviceId, u8 isFirst, blob card, blob ephemeralPk, blob oneTimePrekey,
  // blob ciphertext. Los tres del medio van vacios si !isFirst.
  //
  // Hay que cubrir exactamente los dispositivos de `to` (sin contar el que
  // envia, si es la propia cuenta): si falta o sobra alguno no se entrega a
  // ninguno y se responde Stale con la lista buena. Repetir un envio con el
  // mismo messageId es inofensivo. quiet: no merece un aviso en el movil.
  SendMsg = 11,
  // u32 mailboxId, str groupId, str sender, u32 senderDevice, u8 isFirst, blob
  // card, blob ephemeralPk, blob oneTimePrekey, blob ciphertext, u64 sentAt
  // (epoch de cuando el servidor lo recibio, no de cuando se entrega).
  DeliverMsg = 12,
  Ack = 13,
  // Cliente -> servidor: "avisame si el usuario X se conecta o desconecta".
  // Payload: str username. El servidor responde de inmediato con un
  // PresenceUpdate del estado actual, y de nuevo cada vez que cambie
  // mientras la sesion siga conectada (suscripcion solo en memoria, no se
  // persiste en ningun sitio).
  SubscribePresence = 14,
  // Servidor -> cliente: str username, u8 online (1/0).
  PresenceUpdate = 15,

  // --- Grupos ---
  // El cifrado sigue siendo 1-a-1: un mensaje de grupo se manda como un SendMsg
  // por miembro, con el groupId puesto. El servidor solo enruta y autoriza
  // (solo el admin invita/expulsa, solo los miembros mandan/reciben); nunca ve
  // texto plano.

  // Cliente -> servidor: str name. El servidor genera un id opaco aleatorio,
  // crea el grupo con el emisor como admin y unico miembro inicial.
  CreateGroup = 16,
  // Servidor -> cliente (respuesta a CreateGroup): str groupId, str name.
  GroupCreated = 17,
  // Cliente -> servidor (solo admin): str groupId, str inviteeUsername.
  InviteToGroup = 18,
  // Servidor -> cliente (al invitado; en vivo si esta online, o al hacer
  // login si no lo estaba -- misma logica de cola que el mailbox de DMs):
  // u32 inviteId, str groupId, str groupName, str inviterUsername.
  GroupInvite = 19,
  // Cliente -> servidor: u32 inviteId. El groupId real lo determina el
  // servidor a partir del inviteId (ownership-checked contra la sesion),
  // no hace falta que el cliente lo repita.
  AcceptGroupInvite = 20,
  RejectGroupInvite = 21,
  // Servidor -> cliente (a los miembros ya existentes que esten online, para
  // que refresquen su UI): str groupId, str username.
  GroupMemberJoined = 22,
  // Cliente -> servidor (solo admin): str groupId, str username.
  KickFromGroup = 23,
  // Servidor -> cliente (a los miembros restantes online Y al expulsado, que
  // debe quitar el grupo de su barra lateral): str groupId, str username.
  GroupMemberKicked = 24,
  // 25 y 26 eran SendGroupMsg y DeliverGroupMsg: ahora los de grupo van en
  // SendMsg y DeliverMsg.

  // Servidor -> cliente, tras LoginOk y cuando otro dispositivo de la misma
  // cuenta cambia algo: snapshot completo de
  // los grupos del usuario. u32 groupCount, y por cada uno: str groupId,
  // str name, str adminUsername, u32 memberCount, memberCount * str.
  MyGroups = 27,
  // Servidor -> cliente: fallo generico en una operacion de grupo (crear,
  // invitar, expulsar). str context (p.ej. "invite"), str message.
  GroupErr = 28,
  // Cliente -> servidor: str groupId. Cualquier miembro puede salir,
  // incluido el admin -- si el admin sale y quedan mas miembros, se
  // promueve automaticamente al mas antiguo de los que quedan.
  LeaveGroup = 29,
  // Servidor -> cliente (a los miembros que quedan, online): str groupId,
  // str username (quien se fue), str currentAdminUsername (el admin
  // vigente tras la salida, cambie o no). El que se va NO recibe esta
  // notificacion de vuelta -- actualiza su propia UI de inmediato al
  // mandar LeaveGroup, sin esperar confirmacion.
  GroupMemberLeft = 30,

  // --- Archivos como blob cifrado en el servidor ---
  // Sustituye al envio de archivos trocito-a-trocito por el canal Double
  // Ratchet de cada destinatario (demasiado caro para grupos -- repetiria
  // el archivo entero por miembro -- e inviable con el destinatario
  // desconectado -- miles de filas de buzon por un solo archivo). Ahora: el
  // archivo se cifra UNA vez con una clave simetrica aleatoria propia (ver
  // templar::crypto::FileCrypto, crypto_secretstream_xchacha20poly1305 --
  // nada que ver con ninguna sesion Double Ratchet), se sube UNA vez al
  // servidor como blob opaco, y lo unico que viaja por el canal cifrado de
  // cada destinatario (mensaje FileBlobPointer, ver MessagePayload.hpp) es
  // un puntero pequeno: el id del blob mas la clave para abrirlo. El
  // servidor guarda bytes que no puede descifrar -- ni gana ni pierde
  // privacidad respecto al mecanismo anterior, solo pasa de enrutador puro
  // a tambien guardar (temporalmente) datos opacos.

  // Cliente -> servidor: u64 totalSize, str filename (solo para mostrar en
  // el error si se rechaza; el nombre real viaja dentro de
  // FileBlobPointer, cifrado). El servidor comprueba aqui el limite de
  // tamano de verdad (antes solo lo aplicaba el cliente, por cortesia).
  UploadBlobBegin = 31,
  // Servidor -> cliente: str blobId (id opaco aleatorio, asignado aqui).
  UploadBlobBeginOk = 32,
  // Servidor -> cliente: str reason.
  UploadBlobBeginErr = 33,
  // Cliente -> servidor, repetido una vez por fragmento: str blobId, blob
  // chunkCifrado (ya cifrado con FileCrypto antes de salir del cliente).
  UploadBlobChunk = 34,
  // Cliente -> servidor, una vez al terminar de mandar todos los
  // fragmentos: str blobId.
  UploadBlobEnd = 35,
  UploadBlobEndOk = 36,
  UploadBlobEndErr = 37,

  // Cliente -> servidor: str blobId.
  DownloadBlob = 38,
  // Servidor -> cliente, repetido una vez por fragmento: str blobId, blob
  // chunkCifrado.
  BlobData = 39,
  // Servidor -> cliente, al terminar de mandar todos los fragmentos: str
  // blobId.
  BlobEnd = 40,
  // Servidor -> cliente: str blobId, str reason (no existe, caduco, o
  // nunca se completo la subida).
  BlobNotFound = 41,

  // --- Comprobar si un usuario existe ---
  // Cliente -> servidor: str username. Solo comprueba existencia, sin las
  // consecuencias de FetchPrekeyBundle (que consume una one-time prekey del
  // usuario consultado cada vez que se llama).
  LookupUser = 42,
  // Servidor -> cliente: str username (el mismo que se pregunto, para que el
  // cliente sepa a que consulta responde), u8 exists (1/0).
  LookupUserResult = 43,

  // --- Avisos con la app cerrada ---
  // Un movil no puede tener la app entera viva todo el dia, y guardar la
  // contraseña para que otro proceso entre por ella seria peor. En su lugar la
  // app registra un token aleatorio que SOLO sirve para saber que hay mensajes
  // pendientes y de quien: con el no se leen, ni se envian, ni se confirman.

  // Cliente -> servidor (con sesion iniciada): u8 enable, blob token (32 bytes).
  SetWatch = 44,
  // Servidor -> cliente: u8 enable.
  SetWatchOk = 45,
  // Vigilante -> servidor, en una conexion propia sin login: str username,
  // blob token, u64 sinceMessage, u64 sinceInvite (ultimos ids ya avisados).
  Watch = 46,
  // Servidor -> vigilante. Tras WatchOk llega un WatchEvent por cada cosa
  // pendiente, y despues uno por cada cosa nueva.
  WatchOk = 47,
  WatchErr = 48,
  // En los dos sentidos vacio. Lo manda el cliente; sin el, el servidor corta
  // al vigilante pasado un rato (ver Session::kWatchIdleTimeout).
  Ping = 49,
  Pong = 50,
  // u8 kind (0 mensaje, 1 mensaje de grupo, 2 invitacion), u64 id, str
  // conversationKey (usuario o groupId), str title (nombre a mostrar), str
  // sender. Los ids de mensaje son los mismos mailboxId de DeliverMsg.
  WatchEvent = 51,

  // Respuesta a SendMsg: blob messageId, u8 SendStatus, u64 sentAt, u32 n,
  // n * u32 deviceId (solo con Stale: los que tiene ahora), str motivo.
  SendResult = 52,

  // --- Vincular otro dispositivo ---
  // El nuevo ensena un codigo y la persona lo escribe en uno que ya tenga. El
  // codigo nunca pasa por el servidor, y con el se autentican las dos partes:
  // ni el servidor puede hacerse pasar por el nuevo, ni por el que aprueba.

  // Servidor -> cliente, en lugar de LoginOk: la contrasena es buena, pero este
  // dispositivo no esta vinculado. u32 n: dispositivos de la cuenta conectados.
  LinkRequired = 53,
  // Nuevo -> servidor: blob exchangePk, blob signingPk, blob signedPrekeyPub,
  // blob signedPrekeySig, blob token, str deviceName, blob linkPk, blob salt,
  // blob mac.
  LinkRequest = 54,
  // Servidor -> dispositivos de la cuenta: u32 requestId, str deviceName, blob
  // exchangePk, blob signingPk, blob linkPk, blob salt, blob mac.
  LinkPending = 55,
  // Dispositivo ya vinculado -> servidor: u32 requestId, blob card, blob
  // ephemeralPk, blob package (cifrado con el codigo; el servidor no lo lee).
  LinkApprove = 56,
  // u32 requestId.
  LinkReject = 57,
  // Servidor -> nuevo: blob card, blob ephemeralPk, blob package. Despues
  // el cliente entra con un Login normal por la misma conexion.
  LinkApproved = 58,
  // Servidor -> nuevo: str motivo.
  LinkRejected = 59,
  // Servidor -> dispositivos de la cuenta: esa peticion ya no esta pendiente.
  // u32 requestId, u32 deviceId (0 si no se vinculo).
  LinkResolved = 60,
  // Tras LinkRequired, si ya no se tiene ninguno de los otros: blob card, blob
  // signedPrekeyPub, blob signedPrekeySig, blob token, str deviceName. La
  // cuenta empieza con claves nuevas y los demas dispositivos quedan fuera.
  // Responde con RegisterOk o RegisterErr.
  ResetAccount = 61,
  ListDevices = 62,
  // Tambien se manda solo tras LoginOk y cada vez que cambia: u32 n, y por cada
  // uno u32 deviceId, str name, u64 createdAt, u64 lastSeen, u8 online.
  DeviceList = 63,
  // u32 deviceId.
  RemoveDevice = 64,
  // Servidor -> cliente: este dispositivo ya no pertenece a la cuenta.
  DeviceRemoved = 65,
  // Servidor -> cliente: u32 inviteId, contestada desde otro dispositivo.
  GroupInviteResolved = 66,
};

enum class SendStatus : uint8_t { Ok = 0, Stale = 1, Error = 2 };

constexpr size_t kMessageIdBytes = 16;
constexpr size_t kDeviceTokenBytes = 32;
constexpr size_t kMaxDevicesPerUser = 10;
// Por dispositivo. Un SendMsg con el maximo de dispositivos cabe en el tope de
// frame del servidor (Session::kMaxFrameLoggedIn).
constexpr size_t kMaxCiphertextBytes = 256 * 1024;

// Cota de seguridad: ningún mensaje legítimo del protocolo debería acercarse
// a esto. Protege contra un peer que anuncie una longitud absurda para forzar
// una asignación de memoria gigante (DoS).
constexpr uint32_t kMaxFrameSize = 16u * 1024 * 1024;

struct Frame {
  MsgType type;
  Bytes payload;
};

// Empaqueta un frame completo: [4 bytes BE longitud = 1(tipo) + payload][1 byte tipo][payload]
Bytes encodeFrame(MsgType type, const Bytes& payload);

// Acumula bytes crudos de un stream TCP y va extrayendo frames completos.
// Necesario porque TCP no respeta límites de mensaje: un frame puede llegar
// partido en varias lecturas, o varios frames pueden llegar juntos en una sola.
// Se usa igual en el servidor (Boost.Asio) y en el cliente (QTcpSocket).
class FrameParser {
 public:
  // Tope de longitud aceptado, kMaxFrameSize salvo que se pida menos (el
  // servidor usa uno mucho menor, sobre todo antes del login -- ver
  // Session.hpp). Se aplica a los frames que se extraigan a partir de ahora.
  void setMaxFrameSize(uint32_t maxFrameSize) { maxFrameSize_ = maxFrameSize; }

  void feed(const uint8_t* data, size_t len);
  void feed(const Bytes& data) { feed(data.data(), data.size()); }

  // Devuelve el siguiente frame completo si ya está disponible, o
  // std::nullopt si aún faltan bytes por llegar. Puede lanzar
  // std::runtime_error si la longitud declarada es inválida.
  std::optional<Frame> next();

 private:
  Bytes buf_;
  uint32_t maxFrameSize_ = kMaxFrameSize;
};

}  // namespace templar::proto
