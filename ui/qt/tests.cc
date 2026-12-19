#include <QFile>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <cstdio>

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
  if (args == QStringList{"call", "ConversationSendRequest", "-"}) {
    QFile input;
    if (!input.open(stdin, QIODevice::ReadOnly)) return 2;
    const auto msg = QJsonDocument::fromJson(input.readAll()).object();
    if (msg["text"] != "Qt test" || msg["conversation_id"] != "sample" ||
        msg["turn_id"].toString().isEmpty())
      return 2;
    puts(
        R"({"conversation":{"id":"sample","title":"Sent","rows":[{"role":"user","text":"Qt test"}]}})");
    return 0;
  }
  if (args.size() == 3 && args[0] == "call") {
    if (args[1] == "ShowRequest")
      puts(R"({"project_id":"sample-project"})");
    else if (args[1] == "ConversationCreateRequest")
      puts(R"({"conversation":{"id":"sample","rows":[]}})");
    else
      return 2;
    return 0;
  }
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
  else if (command ==
           QStringList{"runs", "history", "--json", R"({"limit":40})"})
    puts(
        R"({"reply":"RunPage","value":{"runs":[{"status":{"run_id":"123","state":"succeeded","accepted_at":"500","ended_at":"700"}}]}})");
  else if (command ==
           QStringList{"runs", "latest", "--json", R"({"run_id":"123"})"})
    puts(
        R"({"reply":"InvocationPage","value":{"records":[{"card":{"segments":["start"]},"state":"succeeded","invocation":1,"stages":[{"phase":"execute","start":"500","end":"699"}]}]}})");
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
  QTemporaryDir shelf;
  if (!shelf.isValid()) return 1;
  qputenv("TSUGUMI_DEMOS_DIR", demos.toUtf8());
  qputenv("TSUGUMI_PROJECTS_DIR", shelf.path().toUtf8());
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
  tsugumi::qt::InstallArtwork(engine);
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
  if (win->grabWindow().isNull() || !click("closeChat") ||
      win->property("showChat").toBool() || !click("toggleSidebar") ||
      win->property("showSidebar").toBool() || !click("toggleSidebar") ||
      !click("openChat") || !win->property("showChat").toBool()) {
    qCritical() << "Top strip controls are obstructed";
    return 1;
  }
  if (!click("card:collatz_r")) return 1;
  QTest::keyClick(win, Qt::Key_Return);
  if (session.scope() != "collatz_r" || !find("card:loop") ||
      !find("scope:collatz_cpp") || !session.navigate("collatz_cpp") ||
      session.scope() != "collatz_cpp" || !session.back()) {
    qCritical() << "Card navigation failed" << session.scope();
    return 1;
  }
  if (!QMetaObject::invokeMethod(find("workflow"), "find") || !click("search"))
    return 1;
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
      session.revision().isEmpty() || !click("trigger:start") ||
      !QTest::qWaitFor([&] { return !session.busy() && !session.active(); },
                       15000) ||
      session.state() != "succeeded" ||
      session.activity()["start"] != "succeeded") {
    qCritical() << "Trigger run failed" << session.state() << session.error();
    return 1;
  }
  if (!real) {
    if (!click("trigger:start") ||
        !QTest::qWaitFor([&] { return session.active(); }, 3000) ||
        session.activity()["start"] != "execute" || !click("trigger:start") ||
        !QTest::qWaitFor([&] { return session.state() == "cancelled"; },
                         3000)) {
      qCritical() << "Run cancellation failed" << session.error();
      return 1;
    }
  }
  if (!click("panel:timeline") ||
      !QTest::qWaitFor(
          [&] { return find("panels")->property("count").toInt() > 0; },
          5000) ||
      !click("closePanel")) {
    qCritical() << "Timeline failed" << find("panels")->property("error")
                << find("panels")->property("querying");
    return 1;
  }
  if (!real) {
    if (!click("chatText")) return 1;
    find("chatText")->setProperty("text", "Qt test");
    QTest::keyClick(win, Qt::Key_Return);
    if (!QTest::qWaitFor(
            [&] { return find("chat")->property("title") == "Sent"; }, 5000)) {
      qCritical() << "Chat failed" << find("chat")->property("error")
                  << find("chat")->property("pending");
      return 1;
    }
  }
  if (!click("goHome") || !session.directory().isEmpty() ||
      !find("chat")->property("title").toString().isEmpty() ||
      !click("browseDemos") || !QTest::qWaitFor([&] {
        return find("demo:report") && find("demo:report")->isVisible();
      }) ||
      !click("demo:report") ||
      !session.directory().startsWith(QDir(shelf.path()).canonicalPath() +
                                      "/") ||
      !QTest::qWaitFor([&] { return find("card:generate") != nullptr; })) {
    qCritical() << "Home or demo copy failed" << session.directory()
                << session.error();
    return 1;
  }
  if (real) {
    auto* commands = find("operations");
    const auto settled = [&] {
      return !session.busy() && !commands->property("saving").toBool();
    };
    if (!click("arrange") || !QTest::qWaitFor(settled, 15000) ||
        session.revision().isEmpty()) {
      qCritical() << "Host arrange failed" << commands->property("content")
                  << session.error();
      return 1;
    }
    const auto count = session.graph()["cards"].toList().size();
    QMetaObject::invokeMethod(commands, "draft");
    if (!QTest::qWaitFor([&] {
          return find("actionText") && find("actionText")->isVisible();
        }))
      return 1;
    find("actionText")->setProperty("text", "Test draft");
    if (!click("applyAction") || !QTest::qWaitFor(settled, 15000) ||
        session.graph()["cards"].toList().size() != count + 1) {
      qCritical() << "Draft failed" << commands->property("content")
                  << session.error();
      return 1;
    }
  }
  // Offscreen also exercises the in-window menu on machines with Cocoa.
  if (!session.nativeMenus()) {
    QSignalSpy quit(&engine, &QQmlEngine::quit);
    QTest::keyClick(win, Qt::Key_Q, Qt::ControlModifier);
    if (quit.count() != 1) {
      qCritical() << "Expected one Quit action, got" << quit.count();
      return 1;
    }
  }
  qInfo() << "Home, demos, sidebar, chat, navigation, search, run and timeline "
             "passed"
          << (real ? "with host" : "with CLI fixture");
  return warnings ? 1 : 0;
}
