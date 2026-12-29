# 07 -- Varios dispositivos por cuenta

Archivos relevantes: `crypto/src/Device.cpp`, `client/src/{Messenger,DeviceLink,
CryptoEngine}.cpp`, `server/src/{Database,Router}.cpp`.

## La idea

Cada dispositivo tiene sus propias claves y sus propias sesiones: nunca se copian de
uno a otro. Un mensaje se cifra aparte para cada dispositivo del destinatario y para
los demas del que escribe.

El problema es saber que un dispositivo es de quien dice. Si bastara con que lo
dijera el servidor, uno malicioso podria añadirse a si mismo y leerlo todo. Por eso
cada cuenta tiene una **clave de cuenta** (Ed25519) y cada dispositivo una
`DeviceCard`: sus claves publicas firmadas con ella. Los clientes no cifran para un
dispositivo sin una tarjeta valida.

## Vincular uno nuevo

1. El nuevo entra con usuario y contraseña. El servidor no reconoce su token y
   contesta `LinkRequired`.
2. Genera un codigo de 60 bits (`XXXX-XXXX-XXXX`), lo enseña, y manda sus claves
   publicas con un MAC calculado con el codigo. **El codigo no se envia.**
3. La persona lo escribe en uno que ya tenga. Ese comprueba el MAC: si alguien ha
   cambiado las claves por el camino, no cuadra.
4. Firma la tarjeta del nuevo y le manda, cifrados con el codigo y un intercambio
   X25519, la clave de cuenta y las claves conocidas de sus contactos.
5. El que aprobo le manda el historial en trozos cifrados: los mensajes mas
   recientes, hasta 8 MB. Los archivos no viajan, pero se pueden descargar mientras
   sigan en el servidor (30 dias).

Con la contraseña sola no se entra. Una peticion caduca a los 10 minutos.

## Mantenerlos iguales

- Lo que se envia desde uno llega a los demas como `SyncSent`; al leer una
  conversacion se manda `SyncRead`.
- Cada mensaje lleva un identificador aleatorio dentro de lo cifrado. Con el se
  descarta lo repetido, venga en vivo o en el historial copiado.
- Dos mensajes enviados en el mismo segundo pueden quedar en distinto orden.

## Quitar uno, o perderlos todos

Quitar un dispositivo lo desconecta y borra sus claves del servidor. Lo que ya habia
recibido sigue en el, cifrado con la contraseña.

Si se pierden todos, «He perdido los demas» deja la cuenta con una clave nueva en
este dispositivo. A los contactos les sale un aviso: es exactamente lo que verian si
alguien suplantara la cuenta, asi que conviene confirmarlo por otro medio.

## Limitaciones

- La primera clave de cuenta de un contacto se da por buena (como en SSH). No hay
  forma de compararla en persona todavia.
- Un dispositivo quitado se queda con la clave de cuenta. Solo le serviria con la
  complicidad del servidor; si te lo han robado desbloqueado, empieza de cero.
- Una nota propia escrita sin conexion no llega a los demas si se cierra la app
  antes de reconectar.
