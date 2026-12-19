#include <QCommandLineParser>
#include <QGuiApplication>
#include <QIcon>
#include <QLocale>
#include <QQmlApplicationEngine>
#include <QQuickStyle>
#include <QQuickWindow>

#include "report.hh"
#include "session.hh"

using tsugumi::qt::Session;
#ifdef Q_OS_MACOS
void ConfigureTitleBar(QWindow* window);
#endif

int main(int argc, char** argv) {
  tsugumi::qt::InitializeReportEngine();
  QGuiApplication app(argc, argv);
  QQuickStyle::setStyle("Basic");
  app.setWindowIcon(QIcon(":/tsugumi-icon.svg"));
  QCoreApplication::setOrganizationName("Tsugumi");
  QCoreApplication::setApplicationName("Tsugumi Qt");
  QGuiApplication::setApplicationDisplayName("Tsugumi");
  QCommandLineParser parser;
  parser.addHelpOption();
  parser.addOption(
      {"size", "Initial content size in points (WIDTHxHEIGHT)", "size"});
  parser.addOption({"appearance", "Window appearance (system, light or dark)",
                    "appearance", "system"});
  parser.addOption({"language", "Interface language (ja or en)", "language"});
  parser.addOption(
      {"snapshot", "Save the rendered window as a PNG and exit", "file"});
  parser.addPositionalArgument("project", "Tsugumi project folder",
                               "[project]");
  parser.process(app);
  const auto image = parser.value("snapshot");
  auto language = parser.value("language");
  if (language.isEmpty() && image.isEmpty())
    language = Session::preferredLanguage();
  Session session(language.isEmpty()
                      ? QLocale::system().language() != QLocale::Japanese
                      : language == "en",
                  image.isEmpty() ? Session::Mode::Interactive
                                  : Session::Mode::Snapshot);
  if (!parser.positionalArguments().isEmpty()) {
    if (!session.open(
            QUrl::fromLocalFile(QFileInfo(parser.positionalArguments().first())
                                    .absoluteFilePath())) &&
        !image.isEmpty()) {
      qCritical() << session.error();
      return 1;
    }
  }

  tsugumi::qt::InstallReportPreview();
  QQmlApplicationEngine engine;
  tsugumi::qt::InstallArtwork(engine);
  bool warnings = false;
  QObject::connect(&engine, &QQmlApplicationEngine::warnings, &app,
                   [&] { warnings = true; });
  QVariantMap properties{{"session", QVariant::fromValue(&session)}};
  const auto appearance = parser.value("appearance");
  if (appearance == "dark" || appearance == "light")
    properties.insert("dark", appearance == "dark");
  engine.setInitialProperties(properties);
  engine.load(QUrl("qrc:/Main.qml"));
  if (engine.rootObjects().isEmpty()) return 1;
  auto* window = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
#ifdef Q_OS_MACOS
  if (session.nativeMenus()) ConfigureTitleBar(window);
#endif
  if (parser.isSet("size")) {
    const auto size = parser.value("size").split('x');
    const int width = size.value(0).toInt(), height = size.value(1).toInt();
    if (size.size() != 2 || width < 800 || height < 520 || width > 8192 ||
        height > 8192)
      parser.showHelp(2);
    window->resize(width, height);
  } else if (session.nativeMenus()) {
    window->resize(1100, 712);
  }
  if (!image.isEmpty()) {
    QTimer::singleShot(300, &app, [&] {
      const auto frame = window->grabWindow();
      app.exit(!frame.isNull() && frame.save(image) && !warnings ? 0 : 1);
    });
  }
  return app.exec();
}
