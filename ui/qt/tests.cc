#include <QFile>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QTest>

#include "session.hh"

namespace {
using tsugumi::qt::Session;

bool CheckDemos(Session& session, const QString& demos) {
  int count = 0;
  for (auto language : {"ja", "en"}) {
    QDir root(QDir(demos).filePath(language));
    for (const auto& name : root.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
      QDir dir(root.filePath(name));
      if (!dir.exists("tsugumi.json")) continue;
      if (!session.open(QUrl::fromLocalFile(dir.absolutePath()))) {
        qCritical() << name << session.error();
        return false;
      }
      ++count;
      const auto cards = session.graph()["cards"].toList();
      for (const auto& item : cards) {
        const auto card = item.toMap();
        if (card["kind"] != "subgraph") continue;
        if (!session.enter(card["key"].toString()) || !session.back()) {
          qCritical() << name << session.error();
          return false;
        }
      }
    }
  }
  qInfo() << "Read" << count << "demo projects";
  return count > 0 &&
         session.open(
             QUrl::fromLocalFile(QDir(demos).filePath("ja/collatz"))) &&
         session.graph()["cards"].toList().size() == 7 &&
         session.graph()["forks"].toList().size() == 1 &&
         session.enter("collatz_r") &&
         session.graph()["bars"].toList().size() == 2 && session.back() &&
         session.scope().isEmpty();
}

auto Find(QQuickItem* root, const QString& name) -> QQuickItem* {
  if (root->objectName() == name) return root;
  for (auto* child : root->childItems())
    if (auto* item = Find(child, name)) return item;
  return nullptr;
}

// Stand in for the CLI in the Nix build sandbox. Use the same argument
// boundaries as a real project, including a folder with spaces in its name.
int Reply(const QStringList& args) {
  if (args.size() < 3 || args.at(args.size() - 2) != "--project" ||
      !QFile::exists(args.last() + "/tsugumi.json"))
    return 2;
  auto command = args.mid(0, args.size() - 2);
  if (command ==
      QStringList{"project", "inspect", "--json", R"({"sections":["run"]})"})
    puts(
        R"({"reply":"ProjectSnapshot","value":{"rev":"21","run":{"state":"idle"}}})");
  else if (command ==
           QStringList{"run", "--base-rev", "21", "--mode", "workflow"})
    puts(
        R"({"reply":"RunAccepted","value":{"run":{"state":"running","run_id":"123","active":[{"card":{"segments":["start"]},"stage":"execute"}]}}})");
  else if (command == QStringList{"runs", "cancel", "--run-id", "123"})
    puts(
        R"({"reply":"RunStatus","value":{"state":"cancelled","run_id":"123"}})");
  else if (command == QStringList{"run", "status", "--run-id", "123",
                                  "--wait-seconds", "1"})
    puts(
        R"({"reply":"RunStatus","value":{"state":"succeeded","run_id":"123"},"finished_cards":[{"card":{"segments":["start"]},"state":"succeeded"}]})");
  else
    return 2;
  return 0;
}

bool Trigger(const QDir& demos, const QDir& dir) {
  const auto source = demos.filePath("en/collatz/");
  QFile original(source + "tsugumi.json");
  if (!original.open(QIODevice::ReadOnly)) return false;
  auto json = QJsonDocument::fromJson(original.readAll()).object();
  json["name"] = "Qt smoke";
  json["runWorkerLimit"] = 0;
  json["canvas"] =
      QJsonObject{{"cards", QJsonArray{QJsonObject{{"id", "start"}}}},
                  {"connections", QJsonArray{}}};
  QFile file(dir.filePath("tsugumi.json"));
  return dir.mkpath("definitions/start") && file.open(QIODevice::WriteOnly) &&
         file.write(QJsonDocument(json).toJson()) > 0 &&
         QFile::copy(source + "definitions/start/_card.json",
                     dir.filePath("definitions/start/_card.json")) &&
         QFile::copy(source + "definitions/start/README.md",
                     dir.filePath("definitions/start/README.md")) &&
         QFile::copy(source + "tsugumi.lock", dir.filePath("tsugumi.lock"));
}
}  // namespace

int main(int argc, char** argv) {
  if (argc > 2) {
    QStringList args;
    for (int i = 1; i < argc; ++i) args.append(QString::fromLocal8Bit(argv[i]));
    return Reply(args);
  }
  QGuiApplication app(argc, argv);
  QQuickStyle::setStyle("Basic");
  if (argc != 2) return 2;
  const auto demos = app.arguments().at(1);
  const bool real = qEnvironmentVariableIsSet("TSUGUMI_QT_TEST_CLI");
  qputenv("TSUGUMI_CLI", real ? qgetenv("TSUGUMI_QT_TEST_CLI")
                              : app.applicationFilePath().toUtf8());
  Session session(true);
  if (session.label("開く") != "Open" || !CheckDemos(session, demos)) return 1;
  QTemporaryDir project(QDir::tempPath() + "/Qt test XXXXXX");
  if (!project.isValid() || !Trigger(demos, project.path())) return 1;
  const auto url = QUrl::fromLocalFile(project.path());
  QFile broken(project.filePath("layout.bin"));
  if (!broken.open(QIODevice::WriteOnly)) return 1;
  broken.write("broken");
  broken.close();
  const auto before = session.project();
  if (session.open(url) || session.error().isEmpty() ||
      session.project() != before || !broken.remove())
    return 1;
  session.dismiss();

  bool warnings = false;
  QQmlApplicationEngine engine;
  QObject::connect(&engine, &QQmlApplicationEngine::warnings, &app,
                   [&] { warnings = true; });
  engine.setInitialProperties({{"session", QVariant::fromValue(&session)}});
  engine.load(QUrl("qrc:/Main.qml"));
  if (engine.rootObjects().isEmpty()) return 1;
  auto* win = qobject_cast<QQuickWindow*>(engine.rootObjects().first());
  if (!QTest::qWaitForWindowExposed(win)) return 1;
  auto find = [&](const QString& name) {
    return Find(win->contentItem(), name);
  };
  auto click = [&](const QString& name) {
    auto* item = find(name);
    if (!item || !item->isVisible() || !item->isEnabled()) return false;
    QTest::mouseClick(
        win, Qt::LeftButton, {},
        item->mapToScene(item->boundingRect().center()).toPoint());
    return true;
  };
  if (win->grabWindow().isNull() || !click("card:collatz_r")) return 1;
  QTest::keyClick(win, Qt::Key_Return);
  if (session.scope() != "collatz_r" || !find("card:loop") || !session.back()) {
    qCritical() << "Card navigation failed" << session.scope();
    return 1;
  }
  if (!click("search")) return 1;
  QTest::keyClick(win, Qt::Key_R);
  QTest::keyClick(win, Qt::Key_E);
  QTest::keyClick(win, Qt::Key_C);
  QTest::keyClick(win, Qt::Key_Return);
  const auto* record = find("card:record");
  if (!record || !record->property("picked").toBool()) {
    qCritical() << "Card search failed";
    return 1;
  }
  if (!session.open(url) || !click("connectRun") ||
      !QTest::qWaitFor([&] { return !session.busy(); }, 10000) ||
      session.revision().isEmpty() || !click("connectRun") ||
      !QTest::qWaitFor([&] { return !session.busy() && !session.active(); },
                       15000) ||
      session.state() != "succeeded" ||
      session.activity()["start"] != "succeeded") {
    qCritical() << "Trigger run failed" << session.state() << session.error();
    return 1;
  }
  if (!real) {
    if (!click("connectRun") ||
        !QTest::qWaitFor([&] { return session.active(); }, 3000) ||
        session.activity()["start"] != "execute" || !click("cancelRun") ||
        !QTest::qWaitFor([&] { return session.state() == "cancelled"; },
                         3000)) {
      qCritical() << "Run cancellation failed" << session.error();
      return 1;
    }
  }
  qInfo() << "Offscreen navigation, search, revision and trigger run passed"
          << (real ? "with host" : "with CLI fixture");
  return warnings ? 1 : 0;
}
