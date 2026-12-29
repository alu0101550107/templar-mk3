#include <QDebug>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QTranslator>

#include "BiometricBridge.hpp"
#include "ClientController.hpp"
#include "Language.hpp"
#include "LanguageController.hpp"
#include "ThemeController.hpp"
#include "UpdateChecker.hpp"
#include "templar/crypto/Identity.hpp"

int main(int argc, char* argv[]) {
  templar::crypto::initSodium();

  // Sin fijar esto, Qt elige un estilo de Qt Quick Controls por plataforma
  // (Fusion/Basic en escritorio, Material en Android) -- Material anima el
  // placeholder como una "etiqueta flotante" que sube al escribir, algo que
  // nuestros TemplarXxx (pensados para el estilo Basic, con fondo pintado a
  // mano) no esperan. Fijar "Basic" en todas las plataformas hace que el
  // movil se comporte igual que el escritorio.
  QQuickStyle::setStyle("Basic");

  QGuiApplication app(argc, argv);
  QGuiApplication::setOrganizationName("Templar");
  QGuiApplication::setApplicationName("templar_phone");

  // Mismo criterio que el cliente de escritorio (ver client/src/main.cpp):
  // el codigo fuente (qsTr()) esta en espanol, asi que ese idioma no
  // necesita traductor instalado.
  QTranslator translator;
  templar::Language language = templar::currentLanguage();
  if (language != templar::Language::Spanish &&
      translator.load(QStringLiteral(":/i18n/templar_phone_%1.qm").arg(templar::languageCode(language)))) {
    QCoreApplication::installTranslator(&translator);
  }

  // Android no trae JetBrains Mono: sin empaquetarla, la app salia con la letra
  // del sistema, que no es monoespaciada.
  for (const char* file : {"JetBrainsMono-Regular.ttf", "JetBrainsMono-Bold.ttf"}) {
    QFontDatabase::addApplicationFont(
        QStringLiteral(":/qt/qml/Templar/qml/assets/") + QLatin1String(file));
  }

  templar::phone::ClientController controller;
  templar::phone::ThemeController theme;
  templar::phone::BiometricBridge biometric;
  templar::phone::LanguageController language_ctl;
  templar::UpdateChecker updateChecker;
  // En segundo plano, no bloquea el arranque -- ver el comentario de
  // checkIfDue() (como mucho una vez al dia, silenciosa si falla).
  updateChecker.checkIfDue();

  QQmlApplicationEngine engine;
  engine.rootContext()->setContextProperty("controller", &controller);
  engine.rootContext()->setContextProperty("theme", &theme);
  engine.rootContext()->setContextProperty("biometric", &biometric);
  engine.rootContext()->setContextProperty("language", &language_ctl);
  engine.rootContext()->setContextProperty("updateChecker", &updateChecker);

  QObject::connect(
      &engine, &QQmlApplicationEngine::objectCreationFailed, &app,
      []() { QCoreApplication::exit(-1); }, Qt::QueuedConnection);
  engine.loadFromModule("Templar", "Main");

  return app.exec();
}
