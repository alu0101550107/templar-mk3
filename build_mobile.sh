#!/usr/bin/env bash
# Templar mk3 -- compila el cliente movil para Android y genera el APK.
#
# A diferencia de setup.sh (cliente de escritorio) y deploy_server.sh
# (servidor), este script NO instala el entorno -- Qt para Android, el SDK
# y el NDK se instalan una vez de forma interactiva (Qt Online Installer,
# sobre todo) y no tiene sentido intentar automatizar eso. Ver
# phone/BUILD.md para la parte de instalacion del entorno.
#
# Lo que SI automatiza este script es la parte repetible: encontrar el Qt
# para Android/NDK/JDK 17 ya instalados, configurar CMake, compilar, y
# generar el APK -- y opcionalmente instalarlo en un dispositivo conectado
# por USB con depuracion habilitada.
#
# Uso:
#   ./build_mobile.sh              # compila y genera el APK
#   ./build_mobile.sh --install    # ademas lo instala en el dispositivo conectado (adb)
#
# Variables de entorno para saltarse la autodeteccion (si tienes varias
# versiones instaladas y quieres una concreta):
#   QT_ANDROID_DIR   (p.ej. ~/Qt/6.11.1/android_arm64_v8a)
#   QT_HOST_DIR      (p.ej. ~/Qt/6.11.1/gcc_64)
#   ANDROID_SDK_ROOT (p.ej. ~/Android/Sdk)
#   ANDROID_NDK_ROOT (p.ej. ~/Android/Sdk/ndk/27.2.12479018)
#   JAVA17_HOME      (p.ej. /usr/lib/jvm/java-17-openjdk)
#   TEMPLAR_KEYSTORE, TEMPLAR_KEY_ALIAS, TEMPLAR_KEYSTORE_PASS (clave de firma)

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BUILD_DIR="$SCRIPT_DIR/build-android"
DO_INSTALL=0

for arg in "$@"; do
  case "$arg" in
    --install) DO_INSTALL=1 ;;
    *)
      echo "Argumento no reconocido: $arg (uso: $0 [--install])" >&2
      exit 1
      ;;
  esac
done

# --- Aviso si el CMakeLists.txt no se ha subido de version desde el
#     ultimo tag de git -- ya paso de verdad: se genero el APK de un
#     release nuevo sin bumpear antes la version, y la app se quedo
#     reportando la version vieja (UpdateChecker::currentVersion viene de
#     PROJECT_VERSION, compilado en el binario -- no tiene nada que ver
#     con el tag de git). Solo un aviso, no bloquea el build -- por si de
#     verdad quieres generar un APK de prueba sin tocar la version.
#     SKIP_VERSION_CHECK=1 lo salta sin preguntar (uso en CI/scripts).
if [ -z "${SKIP_VERSION_CHECK:-}" ] && git -C "$SCRIPT_DIR" rev-parse --git-dir >/dev/null 2>&1; then
  CMAKE_VERSION="$(grep -oP 'project\(templar_mk3 VERSION \K[0-9]+\.[0-9]+\.[0-9]+' "$SCRIPT_DIR/CMakeLists.txt" || true)"
  LATEST_TAG="$(git -C "$SCRIPT_DIR" tag --list 'v*' --sort=-v:refname | head -n1)"
  if [ -n "$CMAKE_VERSION" ] && [ -n "$LATEST_TAG" ]; then
    LATEST_TAG_VERSION="${LATEST_TAG#v}"
    HIGHEST="$(printf '%s\n%s\n' "$CMAKE_VERSION" "$LATEST_TAG_VERSION" | sort -V | tail -n1)"
    if [ "$CMAKE_VERSION" = "$LATEST_TAG_VERSION" ]; then
      echo "!!! CMakeLists.txt sigue en la version $CMAKE_VERSION, igual que el ultimo tag ($LATEST_TAG)." >&2
      echo "!!! ¿Se te olvido bumpear la version antes de este build?" >&2
      read -r -p "    Continuar de todos modos? [y/N] " _reply
      [ "$_reply" = "y" ] || [ "$_reply" = "Y" ] || exit 1
    elif [ "$HIGHEST" = "$LATEST_TAG_VERSION" ]; then
      echo "!!! CMakeLists.txt esta en $CMAKE_VERSION, POR DEBAJO del ultimo tag ($LATEST_TAG)." >&2
      read -r -p "    Continuar de todos modos? [y/N] " _reply
      [ "$_reply" = "y" ] || [ "$_reply" = "Y" ] || exit 1
    fi
  fi
fi

# --- Localizar Qt para Android + el kit de escritorio (QT_HOST_PATH) ---
if [ -z "${QT_ANDROID_DIR:-}" ]; then
  echo "==> Buscando una instalacion de Qt para Android en ~/Qt..."
  # Coge la version mas alta si hay varias instaladas (orden de version,
  # no alfabetico -- para que 6.9 no "gane" a 6.11 por comparacion de texto).
  QT_ANDROID_DIR="$(find "$HOME/Qt" -maxdepth 1 -mindepth 1 -type d 2>/dev/null \
    | sort -t. -k1,1n -k2,2n -k3,3n \
    | while read -r d; do
        [ -f "$d/android_arm64_v8a/lib/cmake/Qt6/qt.toolchain.cmake" ] && echo "$d/android_arm64_v8a"
      done | tail -n1)"
fi
if [ -z "$QT_ANDROID_DIR" ] || [ ! -f "$QT_ANDROID_DIR/lib/cmake/Qt6/qt.toolchain.cmake" ]; then
  echo "No se encontro un kit de Qt para Android (arm64-v8a)." >&2
  echo "Instalalo con el Qt Online Installer (ver phone/BUILD.md, seccion 1.1)," >&2
  echo "o si ya lo tienes en una ruta distinta a ~/Qt/<version>/android_arm64_v8a," >&2
  echo "indicala con: QT_ANDROID_DIR=/ruta/a/android_arm64_v8a $0" >&2
  exit 1
fi
QT_VERSION_DIR="$(dirname "$QT_ANDROID_DIR")"
echo "    Qt para Android: $QT_ANDROID_DIR"

if [ -z "${QT_HOST_DIR:-}" ]; then
  QT_HOST_DIR="$QT_VERSION_DIR/gcc_64"
fi
if [ ! -d "$QT_HOST_DIR" ]; then
  echo "No se encontro el kit de escritorio de Qt (QT_HOST_PATH) en $QT_HOST_DIR." >&2
  echo "Hace falta instalar tambien el kit 'Desktop gcc 64-bit' de la misma version" >&2
  echo "de Qt (ver phone/BUILD.md, seccion 1.1), o indicalo con:" >&2
  echo "    QT_HOST_DIR=/ruta/a/gcc_64 $0" >&2
  exit 1
fi
echo "    Qt de escritorio (QT_HOST_PATH): $QT_HOST_DIR"

# --- Localizar el Android SDK y NDK ---
ANDROID_SDK_ROOT="${ANDROID_SDK_ROOT:-$HOME/Android/Sdk}"
if [ ! -d "$ANDROID_SDK_ROOT" ]; then
  echo "No se encontro el Android SDK en $ANDROID_SDK_ROOT." >&2
  echo "Indicalo con: ANDROID_SDK_ROOT=/ruta/al/sdk $0" >&2
  exit 1
fi
echo "    Android SDK: $ANDROID_SDK_ROOT"

if [ -z "${ANDROID_NDK_ROOT:-}" ]; then
  # Coge la version de NDK mas alta instalada bajo <SDK>/ndk/.
  ANDROID_NDK_ROOT="$(find "$ANDROID_SDK_ROOT/ndk" -maxdepth 1 -mindepth 1 -type d 2>/dev/null \
    | sort -V | tail -n1)"
fi
if [ -z "$ANDROID_NDK_ROOT" ] || [ ! -d "$ANDROID_NDK_ROOT" ]; then
  echo "No se encontro ningun NDK instalado en $ANDROID_SDK_ROOT/ndk/." >&2
  echo "Instalalo desde el SDK Manager (Android Studio) o el Qt Online Installer," >&2
  echo "o indicalo con: ANDROID_NDK_ROOT=/ruta/al/ndk/<version> $0" >&2
  exit 1
fi
echo "    Android NDK: $ANDROID_NDK_ROOT"

# --- Localizar JDK 17 (el AGP no funciona con JDK muy nuevo, ver phone/BUILD.md 1.3) ---
if [ -z "${JAVA17_HOME:-}" ]; then
  for candidate in /usr/lib/jvm/java-17-openjdk /usr/lib/jvm/java-17-openjdk-amd64 /usr/lib/jvm/temurin-17-jdk; do
    if [ -x "$candidate/bin/java" ]; then
      JAVA17_HOME="$candidate"
      break
    fi
  done
fi
if [ -z "${JAVA17_HOME:-}" ] || [ ! -x "$JAVA17_HOME/bin/java" ]; then
  echo "No se encontro un JDK 17 instalado (hace falta EXACTAMENTE para el paso de" >&2
  echo "empaquetado del APK -- ver phone/BUILD.md seccion 1.3, JDK mas nuevo rompe" >&2
  echo "compileReleaseJavaWithJavac con un error de jlink)." >&2
  echo "Instalalo (Arch: sudo pacman -S jdk17-openjdk / Debian-Ubuntu: sudo apt-get" >&2
  echo "install openjdk-17-jdk), o si ya lo tienes en otra ruta:" >&2
  echo "    JAVA17_HOME=/ruta/al/jdk17 $0" >&2
  exit 1
fi
echo "    JDK 17 (para empaquetar): $JAVA17_HOME"

# --- Configurar ---
echo "==> Configurando el proyecto con CMake..."
cmake -S "$SCRIPT_DIR" -B "$BUILD_DIR" \
  -DCMAKE_TOOLCHAIN_FILE="$QT_ANDROID_DIR/lib/cmake/Qt6/qt.toolchain.cmake" \
  -DQT_HOST_PATH="$QT_HOST_DIR" \
  -DANDROID_SDK_ROOT="$ANDROID_SDK_ROOT" \
  -DANDROID_NDK_ROOT="$ANDROID_NDK_ROOT" \
  -DCMAKE_BUILD_TYPE=Release \
  -DTEMPLAR_BUILD_PHONE=ON

# --- Compilar + generar el APK ---
echo "==> Compilando templar_phone y generando el APK (puede tardar varios minutos)..."
JAVA_HOME="$JAVA17_HOME" ANDROID_USER_HOME="$HOME/.android" \
  cmake --build "$BUILD_DIR" --target templar_phone_make_apk -j"$(nproc)"

UNSIGNED_APK="$BUILD_DIR/phone/android-build/build/outputs/apk/release/android-build-release-unsigned.apk"
if [ ! -f "$UNSIGNED_APK" ]; then
  echo "La compilacion no genero el APK esperado en $UNSIGNED_APK" >&2
  exit 1
fi

# --- Firmar ---
# Tiene que ser SIEMPRE la misma clave: Android rechaza actualizar una app
# instalada con otra firma ("conflicto con un paquete", ya paso con la
# v1.0.6). Las versiones publicadas llevan la de ~/.android/debug.keystore,
# asi que es la que se usa por defecto. Si no esta, se para en vez de crear
# una nueva.
KEYSTORE="${TEMPLAR_KEYSTORE:-$HOME/.android/debug.keystore}"
KEY_ALIAS="${TEMPLAR_KEY_ALIAS:-androiddebugkey}"
export TEMPLAR_KEYSTORE_PASS="${TEMPLAR_KEYSTORE_PASS:-android}"
if [ ! -f "$KEYSTORE" ]; then
  echo "No se encuentra la clave de firma en $KEYSTORE." >&2
  echo "Sin la clave de siempre, el APK no se podra instalar como actualizacion." >&2
  exit 1
fi
BUILD_TOOLS="$(find "$ANDROID_SDK_ROOT/build-tools" -maxdepth 1 -mindepth 1 -type d | sort -V | tail -n1)"
APK_PATH="$BUILD_DIR/templar.apk"
echo "==> Firmando con $KEYSTORE..."
rm -f "$APK_PATH"
"$BUILD_TOOLS/zipalign" -P 16 4 "$UNSIGNED_APK" "$APK_PATH"
JAVA_HOME="$JAVA17_HOME" "$BUILD_TOOLS/apksigner" sign --ks "$KEYSTORE" --ks-key-alias "$KEY_ALIAS" \
  --ks-pass env:TEMPLAR_KEYSTORE_PASS "$APK_PATH"

echo ""
echo "Listo. APK generado en:"
echo "    $APK_PATH"

# --- Instalar en un dispositivo conectado (opcional) ---
if [ "$DO_INSTALL" = "1" ]; then
  ADB="$ANDROID_SDK_ROOT/platform-tools/adb"
  if [ ! -x "$ADB" ]; then
    echo "No se encuentra adb en $ADB, no se puede instalar automaticamente." >&2
    exit 1
  fi
  echo ""
  echo "==> Instalando en el dispositivo conectado..."
  DEVICE_COUNT="$("$ADB" devices | grep -c "device$" || true)"
  if [ "$DEVICE_COUNT" -lt 1 ]; then
    echo "No hay ningun dispositivo Android conectado y autorizado (revisa 'adb devices')." >&2
    exit 1
  fi
  "$ADB" install -r "$APK_PATH"
  echo "Instalado (-r conserva los datos si ya estaba instalada de antes)."
else
  echo ""
  echo "Para instalarlo en un dispositivo conectado por USB (con depuracion habilitada):"
  echo "    $0 --install"
  echo "o a mano:"
  echo "    $ANDROID_SDK_ROOT/platform-tools/adb install -r $APK_PATH"
fi
