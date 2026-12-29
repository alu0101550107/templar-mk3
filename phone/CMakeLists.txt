# Cliente movil (Qt Quick/QML). ClientController (src/ClientController.cpp)
# reusa TAL CUAL NetworkManager/CryptoEngine/LocalStore de client/src/ --
# ninguna de las tres depende de Qt Widgets, asi que sirven sin adaptar nada
# como backend de red/cripto/persistencia para las paginas QML.
#
# A diferencia de client/ y server/ (que cogen sqlite3 del sistema via
# pkg-config), aqui se enlaza contra third_party/sqlite3 -- Android no tiene
# un libsqlite3.so publico estable, asi que hace falta llevarlo vendorizado.
# Se usa el mismo target vendorizado tambien en el build de escritorio (en
# vez de tener dos rutas de compilacion distintas) para que lo que se prueba
# aqui sea exactamente lo que se compilaria para el movil de verdad.

set(CMAKE_AUTOMOC ON)

find_package(Qt6 REQUIRED COMPONENTS Quick QuickControls2 QuickDialogs2 Network)
# Opcional a proposito -- ver el comentario equivalente en client/CMakeLists.txt.
find_package(Qt6 QUIET COMPONENTS LinguistTools)

# Sin esta llamada, qt6_add_qml_module no deja el modulo QML en un estado
# que Android pueda resolver en tiempo de ejecucion (fallaba con "Module
# 'Templar' contains no type named 'Main'" pese a que el .so se enlazaba
# bien) -- se detecto por bisection contra un proyecto de prueba identico
# que si funcionaba y que si llamaba a esta macro.
qt_standard_project_setup(REQUIRES 6.5)

if(POLICY QTP0001)
  qt_policy(SET QTP0001 NEW)
endif()

qt6_add_executable(templar_phone
  src/main.cpp
  src/ClientController.cpp
  src/BiometricBridge.cpp
  src/ThemeController.cpp
  src/ConversationListModel.cpp
  src/ChatHistoryModel.cpp
  src/DebugLog.cpp
  ${CMAKE_SOURCE_DIR}/client/src/NetworkManager.cpp
  ${CMAKE_SOURCE_DIR}/client/src/CryptoEngine.cpp
  ${CMAKE_SOURCE_DIR}/client/src/LocalStore.cpp
  ${CMAKE_SOURCE_DIR}/client/src/MessagePayload.cpp
  ${CMAKE_SOURCE_DIR}/client/src/OutboundQueue.cpp
  ${CMAKE_SOURCE_DIR}/client/src/AttachmentLink.cpp
  ${CMAKE_SOURCE_DIR}/client/src/Theme.cpp
  ${CMAKE_SOURCE_DIR}/client/src/Language.cpp
  ${CMAKE_SOURCE_DIR}/client/src/UpdateChecker.cpp
  src/LanguageController.cpp
)
target_include_directories(templar_phone PRIVATE ${CMAKE_SOURCE_DIR}/client/src)
# Version compilada en el binario -- ver UpdateChecker.cpp y el
# project(... VERSION x.y.z) del CMakeLists.txt raiz.
target_compile_definitions(templar_phone PRIVATE TEMPLAR_APP_VERSION="${PROJECT_VERSION}")

# Apagado por defecto a proposito -- ver DebugLog.hpp. Se activa solo para
# generar un APK de diagnostico puntual (-DTEMPLAR_DEBUG_LOGGING=ON) cuando
# un fallo solo se reproduce en un dispositivo remoto que no se puede
# depurar en directo; el build que se publica de verdad nunca lo lleva.
option(TEMPLAR_DEBUG_LOGGING
  "Vuelca logs detallados a un archivo en el dispositivo, para depurar un fallo remoto" OFF)
if(TEMPLAR_DEBUG_LOGGING)
  message(STATUS "TEMPLAR_DEBUG_LOGGING activado -- este build NO es para publicar")
  target_compile_definitions(templar_phone PRIVATE TEMPLAR_DEBUG_LOGGING)
endif()

if(ANDROID)
  math(EXPR _templar_version_code
    "${PROJECT_VERSION_MAJOR} * 10000 + ${PROJECT_VERSION_MINOR} * 100 + ${PROJECT_VERSION_PATCH}")
  # Manifest propio (android/AndroidManifest.xml) en vez del que genera Qt
  # por defecto -- solo para fijar el package id y el nombre visible de la
  # app ("Templar" en vez del generico "org.qtproject.example.templar_phone").
  set_target_properties(templar_phone PROPERTIES
    QT_ANDROID_PACKAGE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/android"
    # SDK 35+ obliga al modo "edge-to-edge" (contenido bajo la barra de
    # estado/navegacion) sin forma de desactivarlo -- sin gestionar los
    # insets a mano esto deja una franja del color por defecto del sistema
    # (blanca) sin cubrir arriba. Bajado hasta que el manejo de insets se
    # implemente como caracteristica real en vez de dejarlo como efecto
    # secundario no gestionado.
    QT_ANDROID_TARGET_SDK_VERSION 34
    # Salen de la version del CMakeLists.txt raiz (1.0.7 -> 10007). Android
    # rechaza una actualizacion con un codigo menor que el instalado.
    QT_ANDROID_VERSION_NAME "${PROJECT_VERSION}"
    QT_ANDROID_VERSION_CODE ${_templar_version_code}
  )

  # NetworkManager usa QSslSocket (TLS) -- el backend TLS de Qt para
  # Android (libplugins_tls_qopensslbackend_*.so, que SI se empaqueta
  # solo) necesita libssl/libcrypto en tiempo de ejecucion, y esas NO se
  # empaquetan solas: hay que apuntarlas explicitamente via
  # QT_ANDROID_EXTRA_LIBS. Sin esto, el plugin TLS no puede cargarse -- y
  # un fallo de dlopen() de un plugin durante la inicializacion temprana
  # de Qt es la causa mas comun documentada del crash "FORTIFY:
  # pthread_mutex_lock called on a destroyed mutex" en el hilo hwuiTask
  # que se ve en el movil real (la app se cierra sola nada mas abrirse).
  # Vienen precompiladas con el propio SDK de Android (repo
  # https://github.com/KDAB/android_openssl que instala el Qt Online
  # Installer bajo Android/Sdk/android_openssl).
  set(_openssl_root "$ENV{ANDROID_SDK_ROOT}/android_openssl/ssl_3/${CMAKE_ANDROID_ARCH_ABI}")
  if(NOT _openssl_root OR NOT EXISTS "${_openssl_root}/libssl_3.so")
    set(_openssl_root "${ANDROID_SDK_ROOT}/android_openssl/ssl_3/${CMAKE_ANDROID_ARCH_ABI}")
  endif()
  if(EXISTS "${_openssl_root}/libssl_3.so")
    set_property(TARGET templar_phone APPEND PROPERTY QT_ANDROID_EXTRA_LIBS
      "${_openssl_root}/libssl_3.so"
      "${_openssl_root}/libcrypto_3.so"
    )
  else()
    message(WARNING
      "No se encontro android_openssl para ${CMAKE_ANDROID_ARCH_ABI} en "
      "${_openssl_root} -- la app probablemente crasheara al iniciar "
      "(plugin TLS sin libssl/libcrypto). Instalalo desde el Qt "
      "Maintenance Tool (componente 'Android OpenSSL') o clona "
      "https://github.com/KDAB/android_openssl en Android/Sdk/android_openssl.")
  endif()
endif()

qt6_add_qml_module(templar_phone
  URI Templar
  VERSION 1.0
  QML_FILES
    qml/Main.qml
    qml/LoginPage.qml
    qml/ChatListPage.qml
    qml/ChatPage.qml
    qml/TemplarBackground.qml
    qml/TemplarTextField.qml
    qml/TemplarButton.qml
    qml/TemplarToolBar.qml
    qml/TemplarItemDelegate.qml
    qml/TemplarSlider.qml
    qml/TemplarColorPicker.qml
    qml/SettingsDialog.qml
    qml/NewChatDialog.qml
    qml/CreateGroupDialog.qml
    qml/AddMemberDialog.qml
    qml/KickMemberDialog.qml
    qml/EmojiPicker.qml
    qml/TemplarBanner.qml
    qml/TemplarStatus.qml
    qml/TemplarMenu.qml
    qml/TemplarScanlines.qml
    qml/ConfirmDialog.qml
    qml/MessageDelegate.qml
    qml/ChatInfoPage.qml
  RESOURCES
    # Copias propias de los assets del escritorio (client/resources/): cada
    # modulo QML gestiona sus propios recursos, no hay una forma limpia de
    # compartir un .qrc entre dos targets de CMake distintos sin liarla mas
    # de lo que merece la pena. great_helmet_logo_blurred.png es el mismo
    # logo pre-desenfocado (ImageMagick, radio ~20px) en vez de desenfocado
    # en tiempo real via shader -- mismo resultado visual, sin depender de
    # que MultiEffect renderice bien en cada dispositivo.
    qml/assets/great_helmet_logo_blurred.png
    # Subset de Noto Sans Symbols2 (OFL-1.1) con solo los glifos de icono
    # que usa la app -- ver client/resources/icons/NOTICE.md. Empaquetado
    # para que los iconos se vean igual en cualquier movil, sin depender
    # de que el sistema tenga esos codepoints en su fuente por defecto.
    qml/assets/templar-icons.ttf
    # JetBrains Mono (OFL-1.1, ver JetBrainsMono-OFL.txt), recortada a latin,
    # griego, cirilico y simbolos de terminal.
    qml/assets/JetBrainsMono-Regular.ttf
    qml/assets/JetBrainsMono-Bold.ttf
    qml/assets/JetBrainsMono-OFL.txt
    qml/assets/scanlines.png
)

target_link_libraries(templar_phone PRIVATE
  templar_common
  templar_crypto
  Qt6::Quick
  Qt6::QuickControls2
  Qt6::QuickDialogs2
  Qt6::Network
  templar_sqlite3
)

# Prueba de integracion del cliente movil -- ver tests/phone_smoke.cpp.
# Requiere un templar_server real corriendo.
if(NOT ANDROID)
  find_package(Qt6 REQUIRED COMPONENTS Test)
  qt6_add_executable(templar_phone_smoke
    tests/phone_smoke.cpp
    src/ClientController.cpp
    src/ConversationListModel.cpp
    src/ChatHistoryModel.cpp
    src/DebugLog.cpp
    ${CMAKE_SOURCE_DIR}/client/src/NetworkManager.cpp
    ${CMAKE_SOURCE_DIR}/client/src/CryptoEngine.cpp
    ${CMAKE_SOURCE_DIR}/client/src/LocalStore.cpp
    ${CMAKE_SOURCE_DIR}/client/src/MessagePayload.cpp
    ${CMAKE_SOURCE_DIR}/client/src/OutboundQueue.cpp
    ${CMAKE_SOURCE_DIR}/client/src/AttachmentLink.cpp
    ${CMAKE_SOURCE_DIR}/client/src/Language.cpp
  )
  target_include_directories(templar_phone_smoke PRIVATE src ${CMAKE_SOURCE_DIR}/client/src)
  target_link_libraries(templar_phone_smoke PRIVATE
    templar_common templar_crypto Qt6::Gui Qt6::Network Qt6::Test templar_sqlite3)
endif()

# i18n -- mismo criterio que client/CMakeLists.txt (ver el comentario de
# alli): lupdate es un paso manual (templar_phone_lupdate), lrelease corre en
# cada build normal.
if(Qt6LinguistTools_FOUND)
  set(TEMPLAR_PHONE_TS_FILES ${CMAKE_CURRENT_SOURCE_DIR}/i18n/templar_phone_en.ts)
  qt6_add_lupdate(templar_phone TS_FILES ${TEMPLAR_PHONE_TS_FILES}
    LUPDATE_TARGET templar_phone_lupdate
    OPTIONS -target-language en)
  qt6_add_lrelease(templar_phone
    TS_FILES ${TEMPLAR_PHONE_TS_FILES}
    QM_FILES_OUTPUT_VARIABLE TEMPLAR_PHONE_QM_FILES
  )
  qt6_add_resources(templar_phone "templar_phone_i18n"
    PREFIX "/i18n"
    BASE "${CMAKE_CURRENT_BINARY_DIR}"
    FILES ${TEMPLAR_PHONE_QM_FILES}
  )
else()
  message(WARNING
    "Qt6 LinguistTools no encontrado -- templar_phone se compilara sin la "
    "traduccion al ingles embebida (quedara solo en espanol). Instala "
    "qt6-tools (Arch) o qt6-l10n-tools/qttools5-dev-tools (Debian) y "
    "reconfigura para incluirla.")
endif()
