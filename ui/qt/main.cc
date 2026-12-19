#include <QCommandLineParser>
#include <QGuiApplication>
#include <QIcon>
#include <QLocale>
#include <QQmlApplicationEngine>
#include <QQuickStyle>
#include <QQuickWindow>

#include "session.hh"

using tsugumi::qt::Session;

int main(int argc, char** argv) {
  QGuiApplication app(argc, argv);
  QQuickStyle::setStyle("Basic");
  app.setWindowIcon(QIcon(":/tsugumi-icon.svg"));
  QCoreApplication::setApplicationName("Tsugumi Qt");
  QCommandLineParser parser;
  parser.addHelpOption();
  parser.addOption({"language", "Interface language (ja or en)", "language"});
  parser.addOption(
      {"snapshot", "Save the rendered window as a PNG and exit", "file"});
  parser.addPositionalArgument("project", "Tsugumi project folder",
                               "[project]");
  parser.process(app);
  const auto language = parser.value("language");
  Session session(language.isEmpty()
                      ? QLocale::system().language() != QLocale::Japanese
                      : language == "en");
  const auto image = parser.value("snapshot");
  if (!parser.positionalArguments().isEmpty()) {
    if (!session.open(
            QUrl::fromLocalFile(QFileInfo(parser.positionalArguments().first())
                                    .absoluteFilePath())) &&
        !image.isEmpty()) {
      qCritical() << session.error();
      return 1;
    }
  }

  QQmlApplicationEngine engine;
  bool warnings = false;
  QObject::connect(&engine, &QQmlApplicationEngine::warnings, &app,
                   [&] { warnings = true; });
  engine.setInitialProperties({{"session", QVariant::fromValue(&session)}});
  engine.load(QUrl("qrc:/Main.qml"));
  if (engine.rootObjects().isEmpty()) return 1;
  auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
  if (!image.isEmpty()) {
    QTimer::singleShot(300, &app, [&] {
      const auto frame = window->grabWindow();
      app.exit(!warnings && !frame.isNull() && frame.save(image) ? 0 : 1);
    });
  }
  return app.exec();
}
