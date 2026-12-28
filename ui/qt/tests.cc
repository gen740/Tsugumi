#include <archive.h>
#include <archive_entry.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

#include <QDesktopServices>
#include <QFile>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <cstdio>

#include "report.hh"
#include "session.hh"

namespace {
using tsugumi::qt::Session;

class BrowserCapture final : public QObject {
  Q_OBJECT
 public:
  int launches = 0;
 public slots:
  void open(const QUrl& url) {
    if (url.host() == "auth.openai.com" &&
        url.path() == "/api/accounts/authorize" && url.hasQuery())
      ++launches;
  }
};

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
  if (count == 0 ||
      !session.open(QUrl::fromLocalFile(QDir(demos).filePath("ja/collatz"))))
    return false;
  // The four-way junction has one stem and two side branches. Their
  // segments are for display only, never targets for a disconnect.
  const auto scene = session.graph();
  const auto wires = scene["wires"].toList();
  if (scene["cards"].toList().size() != 7 ||
      scene["forks"].toList().size() != 3 || wires.size() != 12) {
    qCritical() << "Unexpected Collatz junctions" << scene["forks"]
                << wires.size();
    return false;
  }
  for (qsizetype i = 0; i < wires.size(); ++i) {
    const auto link = wires[i].toMap();
    const auto mid = link["middle"].toPointF();
    if (i < 9 ? session.hitWire(mid, 1) != i : session.hitWire(mid, 1) >= 0) {
      qCritical() << "Unexpected wire hit" << i << mid
                  << session.hitWire(mid, 1);
      return false;
    }
  }
  return session.enter("collatz_r") &&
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
  if (args.size() >= 2 && args[0] == "desktop" &&
      (args[1] == "decisions" || args[1] == "chatgpt")) {
    QFile input;
    if (!input.open(stdin, QIODevice::ReadOnly | QIODevice::Unbuffered))
      return 2;
    int turn = 0;
    while (true) {
      const auto line = input.readLine();
      if (line.isEmpty()) break;
      const auto data = QJsonDocument::fromJson(line).object();
      if (args[1] == "decisions") {
        if (!qEnvironmentVariableIsSet("QT_TEST_DECISION") || turn >= 3)
          puts(R"({"decision":{}})");
        else {
          if (data.contains("allow")) {
            if (data["id"] != QString::number(turn + 1) ||
                data["allow"].toBool() != (turn == 1))
              return 2;
            ++turn;
          }
          if (turn == 3)
            puts(R"({"decision":{}})");
          else if (turn == 2)
            puts(
                R"({"decision":{"id":"3","asked":["operation_approval\nproject.save\n{}"]}})");
          else {
            const QJsonObject request{
                {"id", QString::number(turn + 1)},
                {"call_id", "call-47"},
                {"conversation_id", turn ? "external-test" : "sample"},
                {"asked",
                 QJsonArray{
                     "operation_approval\nproject.save\n{\"permissions\":["
                     "\"network report\",\"host_folder_read generate "
                     "Inputs\"]}"}}};
            puts(QJsonDocument(QJsonObject{{"decision", request}})
                     .toJson(QJsonDocument::Compact)
                     .constData());
          }
        }
      } else if (data["action"] == "begin") {
        puts(
            R"({"url":"https://auth.openai.com/api/accounts/authorize?client_id=fixture"})");
        if (!turn)
          puts(R"({"state":"pending","provider":"anthropic","revision":"a"})");
        else
          puts(
              R"({"state":"complete","provider":"anthropic","revision":"a","client_id":"test","plan_enabled":true,"accounts":[{"client_id":"test","email":"fixture@example.com","signed_in":true,"plan_enabled":true,"active":true}],"welcome":"test"})");
      } else if (data["action"] == "welcomed" && data["client_id"] == "test") {
        puts(
            R"({"state":"complete","provider":"anthropic","revision":"a","accounts":[{"client_id":"test","email":"fixture@example.com","signed_in":true,"plan_enabled":true,"active":true}]})");
      } else {
        if (data["action"] == "cancel") ++turn;
        puts(
            R"({"provider":"anthropic","revision":"a","state":"idle","accounts":[],"revoked":true})");
      }
      fflush(stdout);
    }
    return 0;
  }
  if (args.size() == 2 && args.first() == "desktop" &&
      args[1] == "ConversationCreateRequest") {
    puts(R"({"conversation":{"id":"sample","rows":[]}})");
    return 0;
  }
  if (args.size() == 2 && args.first() == "desktop" &&
      !args.last().startsWith("Conversation")) {
    QFile input;
    if (!input.open(stdin, QIODevice::ReadOnly)) return 2;
    const auto item = QJsonDocument::fromJson(input.readAll()).object();
    if (args.last() == "show" && !item["path"].toString().isEmpty())
      puts(R"({"project_id":"sample-project"})");
    else if (args.last() == "services")
      puts(
          R"({"host_public_key":"test","services":[{"id":"local","name":"Local","capabilities":{"native_system":"test"}}]})");
    else if (args.last() == "binaryCaches")
      puts("{}");
    else if (args.last() == "providerStatus" || args.last() == "putProvider") {
      if (args.last() == "putProvider" && item["api_key"] != "dummy") return 2;
      const QJsonObject status{{"id", item["id"]},
                               {"configured", args.last() == "putProvider"}};
      puts(QJsonDocument(status).toJson(QJsonDocument::Compact).constData());
    } else
      return 2;
    return 0;
  }
  if (args == QStringList{"desktop", "ConversationSendRequest"}) {
    QFile input;
    if (!input.open(stdin, QIODevice::ReadOnly)) return 2;
    const auto msg = QJsonDocument::fromJson(input.readAll()).object();
    if (msg.contains("display")) {
      const auto prompt = msg["text"].toString();
      if (prompt.isEmpty() || msg["display"].toString().isEmpty() ||
          msg.contains("selected_cards") || msg["turn_id"].toString().isEmpty())
        return 2;
      // Check the selected IDs and request type against the bundled templates.
      QFile file(":/requests.json");
      if (!file.open(QIODevice::ReadOnly)) return 2;
      const auto requests = QJsonDocument::fromJson(file.readAll()).object();
      const auto expected = [&](const QString& kind, const QString& list) {
        return requests[kind]["text"]
            .toString()
            .replace("{where}", requests["draft"]["root"].toString())
            .replace("{list}", list);
      };
      QString title;
      if (prompt == expected("comments", "- second"))
        title = "Comments";
      else if (prompt == expected("draft", "- first\n- second"))
        title = "Both";
      else if (prompt == expected("draft", "- first"))
        title = "One";
      else
        return 2;
      QJsonObject row{{"role", "user"}, {"text", msg["display"]}};
      const QJsonObject conversation{
          {"id", "sample"}, {"title", title}, {"rows", QJsonArray{row}}};
      puts(QJsonDocument(QJsonObject{{"conversation", conversation}})
               .toJson(QJsonDocument::Compact)
               .constData());
      return 0;
    }
    if (msg["text"] != "Qt test" || msg["conversation_id"] != "sample" ||
        msg["turn_id"].toString().isEmpty())
      return 2;
    puts(
        R"({"conversation":{"id":"sample","title":"Sent","rows":[{"role":"user","text":"Qt test"}]}})");
    return 0;
  }
  if (args.size() < 3 || args.at(args.size() - 2) != "--project" ||
      !QFile::exists(args.last() + "/tsugumi.json"))
    return 2;
  auto command = args.mid(0, args.size() - 2);
  if (command.first() == "desktop") {
    QFile in;
    if (!in.open(stdin, QIODevice::ReadOnly)) return 2;
    const auto body = QJsonDocument::fromJson(in.readAll()).object();
    if (command.last() == "trust") {
      if (!body.contains("trusted"))
        puts(R"({"decision":"Unknown"})");
      else if (body["trusted"] == false)
        puts(R"({"decision":"Untrusted"})");
      else
        return 2;
      return 0;
    }
    if (command.last() == "artifacts" && body["run_id"] == "b8f65325-3c3c-4415-bd77-0bea910f4b27") {
      puts(
          R"({"artifacts":[{"artifact_id":"e215332b-509d-4961-a2f7-76809db2a2da","run_id":"b8f65325-3c3c-4415-bd77-0bea910f4b27","card":{"segments":["generate"]},"invocation":1,"label":"1.1","members":[{"path":"sales.csv","hash":"h","size_bytes":27}],"outputs":[{"port":"csv"}]},{"artifact_id":"damaged","card":{"segments":["generate"]},"invocation":2,"broken":true,"members":[{"path":"other.txt","hash":"k","size_bytes":3}]},{"artifact_id":"45432e34-6b2d-4ef4-9f48-7f657702062b","run_id":"b8f65325-3c3c-4415-bd77-0bea910f4b27","card":{"segments":["generate"]},"invocation":3,"members":[{"path":"utf8.txt","hash":"u","size_bytes":65540},{"path":"report.html","hash":"t","size_bytes":233}]}]})");
      return 0;
    }
    if (command.last() == "member") {
      if (body["artifact_id"] == "raster") {
        const auto name = body["member"].toString();
        if (name != "sample.tiff" && name != "sample.webp") return 2;
        QFile input(QDir(args.last()).filePath(name));
        if (!input.open(QIODevice::ReadOnly)) return 2;
        const auto bytes = input.read(body["limit"].toInt());
        return fwrite(bytes.constData(), 1, bytes.size(), stdout) ==
                       size_t(bytes.size())
                   ? 0
                   : 2;
      }
      if (body["member"] == "report.html") {
        fputs(
            R"(<h1>Quarterly report</h1><p>Amounts by region</p><table cellspacing='2' cellpadding='10'><tr><th>Region</th><th>Sales</th></tr><tr><td>North</td><td>1234</td></tr><tr><td>South</td><td>576</td></tr></table><img src='unavailable.png'>)",
            stdout);
        return 0;
      }
      if (body["artifact_id"] == "e215332b-509d-4961-a2f7-76809db2a2da" &&
          body["member"] == "sales.csv") {
        fputs("date,total\n2026-01-01,1234\n", stdout);
        return 0;
      }
      if (body["artifact_id"] == "45432e34-6b2d-4ef4-9f48-7f657702062b") {
        const auto data =
            QByteArray(65535, 'a') + QByteArray::fromHex("f09f8cb3") + "Z";
        const auto chunk =
            data.mid(body["offset"].toInt(), body["limit"].toInt(-1));
        fwrite(chunk.constData(), 1, chunk.size(), stdout);
        return 0;
      }
      if (body["artifact_id"] == "damaged" && body["open_anyway"].toBool()) {
        fputs("old", stdout);
        return 0;
      }
    }
    return 2;
  }
  if (command.size() != 3 || command.first() != "tool" || command.last() != "-")
    return 2;
  QFile input;
  if (!input.open(stdin, QIODevice::ReadOnly)) return 2;
  const auto body = QJsonDocument::fromJson(input.readAll()).object();
  const auto name = command[1];
  const auto runs = [&](const QString& action, const QJsonObject& arguments) {
    return name == "tools" && body == QJsonObject{{"family", "runs"},
                                                  {"action", action},
                                                  {"arguments", arguments}};
  };
  const QString run = "b8f65325-3c3c-4415-bd77-0bea910f4b27";
  if (name == "project_inspect" &&
      body == QJsonObject{{"sections", QJsonArray{"run"}}})
    puts(
        R"({"reply":"ProjectSnapshot","value":{"rev":"21","run":{"state":"idle"}}})");
  else if (name == "run" &&
           body == QJsonObject{{"base_rev", "21"},
                               {"mode", qEnvironmentVariable("QT_TEST_RUN_MODE",
                                                             "workflow")}})
    puts(
        R"({"reply":"RunAccepted","value":{"run":{"state":"running","run_id":"b8f65325-3c3c-4415-bd77-0bea910f4b27","active":[{"card":{"segments":["start"]},"stage":"execute"}]}}})");
  else if (runs("cancel", {{"run_id", run}}))
    puts(
        R"({"reply":"RunStatus","value":{"state":"cancelled","run_id":"b8f65325-3c3c-4415-bd77-0bea910f4b27"}})");
  else if (name == "run_status" &&
           body == QJsonObject{{"run_id", run}, {"wait_seconds", 1}})
    puts(
        R"({"reply":"RunStatus","value":{"state":"succeeded","run_id":"b8f65325-3c3c-4415-bd77-0bea910f4b27"},"finished_cards":[{"card":{"segments":["start"]},"state":"succeeded"}]})");
  else if (runs("history", {{"limit", 40}}) ||
           runs(
               "history",
               {{"artifacts_only", true}, {"card", "generate"}, {"limit", 40}}))
    puts(
        R"({"reply":"RunPage","value":{"runs":[{"status":{"run_id":"b8f65325-3c3c-4415-bd77-0bea910f4b27","state":"succeeded","accepted_at":"500","ended_at":"700"}}]}})");
  else if (runs("latest", {{"run_id", run}}))
    puts(
        R"({"reply":"InvocationPage","value":{"records":[{"card":{"segments":["start"]},"state":"succeeded","invocation":1,"stages":[{"phase":"execute","start":"500","end":"699"}]}]}})");
  else
    return 2;
  return 0;
}

bool Trigger(const QDir& demos, const QDir& dir, bool checkpoint = false) {
  const auto source = demos.filePath("en/collatz/");
  QFile original(source + "tsugumi.json");
  if (!original.open(QIODevice::ReadOnly)) return false;
  auto json = QJsonDocument::fromJson(original.readAll()).object();
  json["name"] = "Qt smoke";
  json["runWorkerLimit"] = 0;
  json["canvas"] =
      QJsonObject{{"cards", QJsonArray{QJsonObject{{"id", "start"}}}},
                  {"connections", QJsonArray{}}};
  if (checkpoint) {
    json["canvas"] =
        QJsonDocument::fromJson(
            R"({"cards":[{"id":"start"},{"id":"notice"}],"connections":[{"from":{"card":"start","port":"out"},"to":{"card":"notice","port":"in"}}]})")
            .object();
    QFile def(dir.filePath("definitions/notice/_card.json"));
    QFile info(dir.filePath("definitions/notice/README.md"));
    if (!dir.mkpath("definitions/notice") || !def.open(QIODevice::WriteOnly) ||
        !info.open(QIODevice::WriteOnly) ||
        info.write("---\ntitle: Notice\ndescription: Test checkpoint\n---\n") <=
            0 ||
        def.write(
            R"({"type":"checkpoint","symbol":"none","maxRuns":1,"recordIO":"project","notification":{"title":"","body":"Keep","sound":"dekita"}})") <=
            0)
      return false;
  }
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
#ifdef _WIN32
    // Artifact members are binary. The Windows CRT otherwise rewrites LF.
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    QStringList args;
    for (int i = 1; i < argc; ++i) args.append(QString::fromLocal8Bit(argv[i]));
    return Reply(args);
  }
  const auto doctype = QStringLiteral("\ufeff <!--report--> <!DOCTYPE html>");
  const auto html = tsugumi::qt::StaticHtml(doctype + "<img src='bad'>");
  if (!html.startsWith(doctype + "<meta") ||
      !html.contains("default-src 'none'") ||
      !html.contains("form-action 'none'") ||
      !tsugumi::qt::StaticHtml("<!--><img src='bad'>--><!DOCTYPE html>")
           .startsWith("<meta"))
    return 1;
  tsugumi::qt::InitializeReportEngine();
  QGuiApplication app(argc, argv);
  QQuickStyle::setStyle("Basic");
  if (argc != 2) return 2;
  const auto demos = app.arguments().at(1);
  const auto snapshots = qEnvironmentVariable("TSUGUMI_QT_TEST_IMAGES");
  const bool real = qEnvironmentVariableIsSet("TSUGUMI_QT_TEST_CLI");
  qputenv("TSUGUMI_CLI", real ? qgetenv("TSUGUMI_QT_TEST_CLI")
                              : app.applicationFilePath().toUtf8());
  QTemporaryDir shelf;
  if (!shelf.isValid()) return 1;
  qputenv("TSUGUMI_DEMOS_DIR", demos.toUtf8());
  qputenv("TSUGUMI_PROJECTS_DIR", shelf.path().toUtf8());
  const bool japanese = qEnvironmentVariableIsSet("TSUGUMI_QT_TEST_JA");
  Session session(!japanese);
  if (Session(!japanese, Session::Mode::Snapshot).canConnect()) return 1;
  if (session.label("開く") != (japanese ? "開く" : "Open") ||
      !CheckDemos(session, demos))
    return 1;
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
  tsugumi::qt::InstallReportPreview();
  QQmlApplicationEngine engine;
  // Also compile the platform view in CI, without creating a browser
  // process in a display-less build sandbox.
  QQmlComponent preview(&engine, tsugumi::qt::ReportComponent());
  if (!preview.isReady()) {
    qCritical() << preview.errors();
    return 1;
  }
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
    QTest::qWait(32);  // Settle layout after showing or switching a pane.
    auto* item = find(name);
    if (!item || !item->isVisible() || !item->isEnabled()) {
      qCritical() << "Missing or disabled" << name << item;
      return false;
    }
    QTest::mouseClick(
        win, Qt::LeftButton, {},
        item->mapToScene(item->boundingRect().center()).toPoint());
    return true;
  };
  auto snap = [&](const QString& file) {
    if (snapshots.isEmpty()) return;
    QTest::qWait(160);
    if (!win->grabWindow().save(QDir(snapshots).filePath(file + ".png")))
      qCritical() << "Cannot save snapshot" << file;
  };
  auto download = [&](QObject* browser, bool live) {
    const auto path = shelf.filePath("artifacts.zip");
    if (!QMetaObject::invokeMethod(
            browser, "downloadAll",
            Q_ARG(QVariant, QUrl::fromLocalFile(path))) ||
        !QTest::qWaitFor(
            [&] { return !browser->property("archiving").toBool(); }, 15000) ||
        !QFile::exists(path)) {
      qCritical() << "ZIP export failed" << browser->property("error");
      return false;
    }
    std::unique_ptr<struct archive, decltype(&archive_read_free)> zip(
        archive_read_new(), archive_read_free);
    archive_read_support_format_zip(zip.get());
    if (archive_read_open_filename(zip.get(),
                                   QFile::encodeName(path).constData(),
                                   16384) != ARCHIVE_OK)
      return false;
    int count = 0;
    bool csv = false;
    archive_entry* entry;
    int state;
    const auto run = live ? session.runId() : QStringLiteral("b8f65325-3c3c-4415-bd77-0bea910f4b27");
    while ((state = archive_read_next_header(zip.get(), &entry)) ==
           ARCHIVE_OK) {
      const auto name = QString::fromUtf8(archive_entry_pathname(entry));
      if (!name.startsWith(run + "/") || name.contains("other.txt"))
        return false;
      QByteArray contents(archive_entry_size(entry), Qt::Uninitialized);
      if (archive_read_data(zip.get(), contents.data(), contents.size()) !=
          contents.size())
        return false;
      if (name.endsWith("/sales.csv"))
        csv = contents.contains(live ? "region,product" : "1234");
      ++count;
    }
    return state == ARCHIVE_EOF && csv && count == (live ? 1 : 3) &&
           (live || browser->property("error").toString().contains("1"));
  };
  auto shown = [&](const QString& name) {
    return QTest::qWaitFor(
        [&] { return find(name) && find(name)->isVisible(); }, 1500);
  };
  if (!session.nativeMenus() &&
      (!(win->flags() & Qt::FramelessWindowHint) || !find("resize7") ||
       !find("closeWindow") || !click("maximizeWindow") ||
       !QTest::qWaitFor(
           [&] { return win->visibility() == QWindow::Maximized; }) ||
       !click("maximizeWindow") || !QTest::qWaitFor([&] {
         return win->visibility() == QWindow::Windowed;
       }))) {
    qCritical() << "Window frame controls failed" << win->visibility();
    return 1;
  }
  if (!session.nativeMenus()) {
    QTest::mouseDClick(win, Qt::LeftButton, {},
                       QPoint(win->width() * 2 / 3, 18));
    if (!QTest::qWaitFor(
            [&] { return win->visibility() == QWindow::Maximized; }, 1200) ||
        !click("maximizeWindow") || !QTest::qWaitFor([&] {
          return win->visibility() == QWindow::Windowed;
        })) {
      qCritical() << "Caption double-click failed";
      return 1;
    }
  }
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
  auto* side = find("side:collatz_r");
  if (!side) return 1;
  QTest::mouseClick(win, Qt::LeftButton, Qt::ShiftModifier,
                    side->mapToScene(side->boundingRect().center()).toPoint());
  if (!session.scope().isEmpty() || !record->property("picked").toBool() ||
      !find("card:collatz_r")->property("picked").toBool()) {
    qCritical()
        << "Sidebar multi-selection opened a child or lost the active Card";
    return 1;
  }
  if (!session.open(url) || !click("connectRun") ||
      !QTest::qWaitFor(
          [&] {
            return find("declineTrust") && find("declineTrust")->isVisible();
          },
          10000)) {
    qCritical() << "Missing initial trust question";
    return 1;
  }
  snap("trust");
  if (!click("declineTrust") ||
      !QTest::qWaitFor(
          [&] { return !session.busy() && !session.revision().isEmpty(); },
          10000) ||
      session.revision().isEmpty() || !click("trigger:start") ||
      !QTest::qWaitFor([&] { return !session.busy() && !session.active(); },
                       15000) ||
      session.state() != "succeeded" ||
      session.activity()["start"] != "succeeded") {
    qCritical() << "Trigger run failed" << session.state() << session.error();
    return 1;
  }
  if (!real) {
    if (!click("mode")) return 1;
    qputenv("QT_TEST_RUN_MODE", "experiment");
    QTest::keyClick(win, Qt::Key_R, Qt::ControlModifier);
    if (!QTest::qWaitFor([&] { return session.active(); }, 3000) ||
        session.activity()["start"] != "execute" || !click("trigger:start") ||
        !QTest::qWaitFor([&] { return session.state() == "cancelled"; },
                         3000)) {
      qCritical() << "Experiment shortcut or cancellation failed"
                  << session.error();
      return 1;
    }
    qunsetenv("QT_TEST_RUN_MODE");
    if (!click("mode")) return 1;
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
            [&] {
              return find("chat")->property("title") == "Sent" &&
                     !session.busy() && session.revision() == "21";
            },
            5000)) {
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
  win->resize(1270, 814);
  if (!snapshots.isEmpty()) session.prefer("appearance", "dark");
  QTest::qWait(160);
  if (!click("settings") || !shown("settings:appearance") ||
      !click("settings:appearance") || !shown("gridSetting") ||
      !click("gridSetting") ||
      session.preferences().value("grid", true).toBool() ||
      !click("gridSetting") || !click("settings:shortcuts")) {
    qCritical() << "Preferences failed";
    return 1;
  }
  snap("shortcuts");
  if (!click("shortcut:Ctrl+Shift+N")) return 1;
  QTest::keyClick(win, Qt::Key_F7);
  if (session.preferences().value("key:Ctrl+Shift+N") != "F7") {
    qCritical() << "Shortcut capture failed";
    return 1;
  }
  if (!click("shortcut:Ctrl+Shift+N")) return 1;
  QTest::keyClick(win, Qt::Key_N, Qt::ControlModifier);
  if (session.preferences().value("key:Ctrl+Shift+N") != "F7") {
    qCritical() << "Conflicting shortcut was accepted";
    return 1;
  }
  auto* endpoints = find("hostSettings");
  const auto ready = [&] {
    return QTest::qWaitFor(
        [&] {
          return endpoints && endpoints->property("loaded").toBool() &&
                 !endpoints->property("pending").toBool();
        },
        9000);
  };
  if (!click("settings:services") || !ready() || !shown("hostPublicKey") ||
      !click("addHostEntry") || !shown("serviceId") ||
      !click("cancelHostEntry") || !click("settings:binaryCaches") ||
      !ready() || !click("addHostEntry") || !shown("hostEndpoint") ||
      !click("cancelHostEntry") || !click("settings:api") || !ready() ||
      !click("hostEdit:openai") || !shown("credentialInput")) {
    qCritical() << "Host settings unavailable"
                << endpoints->property("failure");
    return 1;
  }
  // Never write a value into a real Host's secret store in the UI check.
  if (real) {
    if (!click("cancelHostEntry")) return 1;
  } else {
    auto* key = find("credentialInput");
    key->setProperty("text", "dummy");
    if (!click("saveHostEntry") || !ready() ||
        !key->property("text").toString().isEmpty() ||
        !find("hostStatus:openai") ||
        find("hostStatus:openai")->property("text").toString() !=
            session.label("設定済み")) {
      qCritical() << "Provider status was not updated"
                  << endpoints->property("failure");
      return 1;
    }
  }
  if (!real || qEnvironmentVariableIsSet("TSUGUMI_QT_TEST_SIGNIN")) {
    BrowserCapture browser;
    QDesktopServices::setUrlHandler("https", &browser, "open");
    if (!shown("signIn") || !click("signIn") || !shown("cancelSignIn") ||
        !QTest::qWaitFor([&] { return browser.launches == 1; })) {
      snap("auth-error");
      qCritical() << "Browser sign-in did not start";
      return 1;
    }
    snap("auth-wait");
    if (!click("cancelSignIn") || !shown("signIn")) return 1;
    if (!real) {
      if (!click("signIn") || !shown("gotIt") || !click("gotIt") ||
          !shown("signOut") || browser.launches != 2) {
        snap("auth-error");
        qCritical() << "Sign-in cancellation, retry or welcome failed";
        return 1;
      }
      snap("auth-ready");
      if (!click("signOut") ||
          !QTest::qWaitFor([&] { return !find("signOut"); }))
        return 1;
    }
    QDesktopServices::unsetUrlHandler("https");
  }
  auto* sheet = win->property("sheet").value<QObject*>();
  if (real) {
    if (!click("settings:project") ||
        !QTest::qWaitFor(
            [&] { return !sheet->property("revision").toString().isEmpty(); },
            12000)) {
      qCritical() << "Project settings failed" << sheet->property("error");
      return 1;
    }
    snap("project");
    const auto checked = [&](const QString& field) {
      auto* toggle = find("record:" + field);
      return toggle && toggle->property("checked").toBool();
    };
    if (!checked("pushOutputs") || !click("settings:history") ||
        !checked("recordViews") || !click("record:recordViews") ||
        checked("recordViews")) {
      qCritical() << "Incorrect default recording or cache setting";
      return 1;
    }
    snap("history");
    if (!click("settings:project") || !click("projectName")) return 1;
    auto* name = find("projectName");
    name->setProperty("cursorPosition",
                      name->property("text").toString().size());
    QTest::keyClick(win, Qt::Key_Space);
    QTest::keyClick(win, Qt::Key_2);
    const auto stale = sheet->property("revision").toString().toLongLong();
    const auto newTitle = name->property("text").toString();
    if (newTitle == session.project() || !click("saveSettings") ||
        !QTest::qWaitFor(
            [&] {
              return !sheet->property("visible").toBool() &&
                     session.project() == newTitle;
            },
            12000)) {
      qCritical() << "Project settings save failed"
                  << find("operations")->property("content")
                  << sheet->property("error");
      return 1;
    }
    QFile updated(QDir(session.directory()).filePath("tsugumi.json"));
    if (!updated.open(QIODevice::ReadOnly)) return 1;
    const auto savedProject =
        QJsonDocument::fromJson(updated.readAll()).object();
    if (savedProject["recordViews"].toBool(true) ||
        !savedProject["pushOutputs"].toBool(true) ||
        !savedProject["agentExclude"].toArray().contains(".git"))
      return 1;
    updated.close();
    // The host must reject the old form even if its fields are valid.
    QProcess conflict;
    conflict.start(qEnvironmentVariable("TSUGUMI_QT_TEST_CLI"),
                   {"desktop", "replace", "--project", session.directory()});
    const QJsonObject document{{"path", "tsugumi.json"}, {"json", "{}"}};
    const QJsonObject request{{"revision", stale},
                              {"op_id", session.newId()},
                              {"documents", QJsonArray{document}}};
    conflict.write(QJsonDocument(request).toJson());
    conflict.closeWriteChannel();
    if (!conflict.waitForFinished(10000) || conflict.exitCode() == 0 ||
        !conflict.readAllStandardError().contains("revision changed")) {
      qCritical() << "Missing revision conflict";
      return 1;
    }
  } else if (!click("closeSettings"))
    return 1;
  if (!click("side:generate")) return 1;
  if (!real) {
    auto* browser = win->property("browser").value<QObject*>();
    QTest::keyClick(win, Qt::Key_A);
    if (!QTest::qWaitFor(
            [&] {
              return find("artifactText") && find("artifactText")
                                                 ->property("text")
                                                 .toString()
                                                 .contains("1234");
            },
            6000)) {
      qCritical() << "Artifact preview failed" << browser->property("error");
      return 1;
    }
    snap("artifacts");
    if (!download(browser, false)) {
      qCritical() << "Failed to pack valid members";
      return 1;
    }
    if (!click("artifact:1") || !shown("openBroken") ||
        !find("artifactText")->property("text").toString().isEmpty() ||
        !click("openBroken") || !QTest::qWaitFor([&] {
          return find("artifactText")->property("text").toString() == "old";
        })) {
      qCritical() << "Broken artifact approval failed"
                  << browser->property("error");
      return 1;
    }
    if (!click("artifact:2") || !QTest::qWaitFor([&] {
          return find("artifactText")
              ->property("text")
              .toString()
              .endsWith(QString::fromUtf8("\xf0\x9f\x8c\xb3"));
        }) ||
        !click("nextMemberPage") || !QTest::qWaitFor([&] {
          return find("artifactText")->property("text").toString() == "Z";
        }) ||
        !click("artifact:3") || !shown("reportPreview") ||
        !QTest::qWaitFor([&] {
          return find("reportPreview")->property("documentHeight").toDouble() >
                 80;
        })) {
      qCritical() << "Artifact pagination or report preview failed"
                  << browser->property("error");
      return 1;
    }
    snap("html");
    if (!click("htmlToggle") || !shown("artifactText") ||
        !find("artifactText")
             ->property("text")
             .toString()
             .contains("<h1>Quarterly"))
      return 1;
    QUrl previous;
    auto* raster = find("artifactImage");
    if (!raster) return 1;
    for (const auto& format : {"tiff", "webp"}) {
      const auto name = QString("sample.") + format;
      const auto path = QDir(session.directory()).filePath(name);
      QImage image(680, 360, QImage::Format_RGB32);
      image.fill(previous.isEmpty() ? Qt::green : Qt::blue);
      if (!image.save(path, format)) {
        qCritical() << "Missing Qt image encoder" << format;
        return 1;
      }
      const QVariantMap file{{"path", name},
                             {"size_bytes", QFileInfo(path).size()},
                             {"hash", "fixture"}};
      const QVariantMap entry{
          {"file", file}, {"artifact", QVariantMap{{"artifact_id", "raster"}}}};
      if (!QMetaObject::invokeMethod(browser, "selectFile",
                                     Q_ARG(QVariant, entry)) ||
          !QTest::qWaitFor(
              [&] {
                const auto url = raster->property("source").toUrl();
                return url.scheme() == "image" && url.host() == "artifact" &&
                       url != previous &&
                       raster->property("status").toInt() == 1 &&
                       raster->property("paintedWidth").toDouble() > 0;
              },
              6000)) {
        qCritical() << "Could not load" << format << browser->property("error")
                    << raster->property("source");
        return 1;
      }
      // Confirm the second request painted its own image, even when both
      // source files have the same dimensions.
      QTest::qWait(80);
      const auto frame = win->grabWindow();
      const auto center = raster->mapToScene(raster->boundingRect().center());
      const auto pixel =
          frame.pixelColor((center * frame.devicePixelRatio()).toPoint());
      if (previous.isEmpty() ? pixel.green() < 230 || pixel.blue() > 25
                             : pixel.blue() < 230 || pixel.green() > 25) {
        qCritical() << "Stale image preview" << format << pixel;
        return 1;
      }
      previous = raster->property("source").toUrl();
    }
    if (!click("closeArtifacts") || !QTest::qWaitFor([&] {
          return raster->property("source").toUrl().isEmpty();
        }))
      return 1;
  }
  if (real) {
    // Check the real desktop adapter without contacting a model provider.
    const auto invoke = [&](const QStringList& args, const QJsonObject& data) {
      QProcess cli;
      cli.start(qEnvironmentVariable("TSUGUMI_QT_TEST_CLI"), args);
      cli.write(QJsonDocument(data).toJson(QJsonDocument::Compact));
      cli.closeWriteChannel();
      if (!cli.waitForFinished(12000) || cli.exitCode()) return QJsonObject();
      return QJsonDocument::fromJson(cli.readAllStandardOutput()).object();
    };
    const auto opened =
        invoke({"desktop", "show"}, {{"path", session.directory()}});
    const auto projectId = opened["project_id"].toString();
    if (projectId.isEmpty()) return 1;
    const auto conversation = invoke({"desktop", "ConversationCreateRequest"},
                                     {{"project_id", projectId}});
    const auto chatId = conversation["conversation"]["id"].toString();
    if (chatId.isEmpty() ||
        invoke({"desktop", "ConversationGetRequest"},
               {{"conversation_id", chatId}})
                .value("conversation")["id"] != chatId ||
        invoke({"desktop", "ConversationListRequest"},
               {{"project_id", projectId}})["conversations"]
            .toArray()
            .empty() ||
        invoke({"desktop", "ConversationCancelRequest"},
               {{"conversation_id", chatId}})
                .value("conversation")["id"] != chatId) {
      qCritical() << "Desktop chat creation, restore or cancel failed";
      return 1;
    }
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
    auto groups = [&] { return session.graph()["groups"].toList(); };
    auto* work = find("workflow");
    const auto previousCards = session.graph()["cards"].toList().size();
    if (!click("card:generate")) return 1;
    auto* extra = find("card:aggregate");
    if (!extra) return 1;
    QTest::mouseClick(
        win, Qt::LeftButton, Qt::ShiftModifier,
        extra->mapToScene(extra->boundingRect().center()).toPoint());
    QTest::keyClick(win, Qt::Key_G);
    if (!QTest::qWaitFor(settled, 15000) || groups().size() != 1 ||
        groups()[0].toMap()["cards"].toStringList().size() != 2) {
      qCritical() << "Group failed" << commands->property("content")
                  << work->property("selection");
      snap("group-error");
      return 1;
    }
    auto* editor = work->property("groups").value<QObject*>();
    if (!editor ||
        !QMetaObject::invokeMethod(editor, "present",
                                   Q_ARG(QVariant, groups()[0])) ||
        !shown("groupName") || !click("groupColor:green") ||
        !click("groupCard:render") || !click("groupPort:generate\tcsv"))
      return 1;
    find("groupName")->setProperty("text", "Report");
    snap("groups");
    if (!click("applyGroup") || !QTest::qWaitFor(settled, 15000) ||
        groups().isEmpty() || groups()[0].toMap()["name"] != "Report" ||
        groups()[0].toMap()["color"] != "green" ||
        groups()[0].toMap()["cards"].toList().size() != 3 ||
        groups()[0].toMap()["outputs"].toList().size() != 1) {
      qCritical() << "Update group failed" << groups()
                  << commands->property("content");
      return 1;
    }
    snap("group-frame");
    if (!QMetaObject::invokeMethod(editor, "present",
                                   Q_ARG(QVariant, groups()[0])) ||
        !click("ungroup") || !QTest::qWaitFor(settled, 15000) ||
        !groups().isEmpty() ||
        session.graph()["cards"].toList().size() != previousCards) {
      qCritical() << "Ungroup failed" << commands->property("content");
      return 1;
    }
    if (!click("side:generate")) return 1;
    QTest::keyClick(win, Qt::Key_S);
    if (!QTest::qWaitFor(
            [&] {
              return sheet->property("visible").toBool() &&
                     !sheet->property("revision").toString().isEmpty();
            },
            12000) ||
        !shown("reuseWorker")) {
      qCritical() << "Card settings failed" << sheet->property("error");
      return 1;
    }
    snap("card");
    if (!click("cardName")) return 1;
    auto* title = find("cardName");
    title->setProperty("cursorPosition",
                       title->property("text").toString().size());
    QTest::keyClick(win, Qt::Key_Space);
    QTest::keyClick(win, Qt::Key_2);
    const auto editedTitle = title->property("text").toString();
    if (!click("settings:comments") || !shown("comment")) return 1;
    find("comment")->setProperty("text", "Output review");
    if (!click("addComment")) return 1;
    if (!click("settings:source") || !QTest::qWaitFor(
                                         [&] {
                                           return find("sourceText") &&
                                                  find("sourceText")
                                                      ->property("text")
                                                      .toString()
                                                      .contains("import csv");
                                         },
                                         8000)) {
      qCritical() << "Card source missing" << sheet->property("error");
      snap("source-error");
      return 1;
    }
    snap("source");
    auto* source = find("sourceText");
    source->forceActiveFocus();
    const auto python = source->property("text").toString();
    source->setProperty("cursorPosition", python.size());
    QTest::keyClick(win, Qt::Key_Return);
    const auto edited = source->property("text").toString();
    const auto sourcePath = [&](const QString& button, const QString& path) {
      if (!click(button) || !shown("sourcePath")) return false;
      auto* field = find("sourcePath");
      for (const auto bad :
           {"../outside.py", "src/main.py", "_card.json", "_inputs.fbs"}) {
        field->setProperty("text", bad);
        if (find("applySource")->isEnabled()) return false;
      }
      field->setProperty("text", path);
      return click("applySource");
    };
    const QString srcDir = session.directory() + "/definitions/generate/src/";
    if (!sourcePath("addSource", "src/extra.py")) return 1;
    source->forceActiveFocus();
    QTest::keyClick(win, Qt::Key_4);
    QTest::keyClick(win, Qt::Key_2);
    if (!sourcePath("renameSource", "src/rows.py") ||
        source->property("text").toString() != "42" ||
        QFile::exists(srcDir + "rows.py")) {
      qCritical() << "Failed to stage a source rename"
                  << source->property("text");
      return 1;
    }
    if (edited == python || !sheet->property("dirty").toBool() ||
        !click("settings:general") || !click("reuseWorker") ||
        !click("saveSettings") || !QTest::qWaitFor(settled, 15000) ||
        sheet->property("visible").toBool()) {
      qCritical() << "Card save failed" << commands->property("content")
                  << sheet->property("error");
      return 1;
    }
    QFile saved(session.directory() + "/definitions/generate/_card.json");
    if (!saved.open(QIODevice::ReadOnly) ||
        !QJsonDocument::fromJson(saved.readAll())
             .object()["reuseWorker"]
             .toBool()) {
      qCritical() << "Missing worker edit";
      return 1;
    }
    QFile readme(session.directory() + "/definitions/generate/README.md");
    QFile comments(session.directory() +
                   "/definitions/generate/_comments.json");
    if (editedTitle != "generate 2" || !readme.open(QIODevice::ReadOnly) ||
        !readme.readAll().contains(editedTitle.toUtf8()) ||
        !comments.open(QIODevice::ReadOnly) ||
        !comments.readAll().contains("Output review")) {
      qCritical() << "Card metadata was not saved";
      return 1;
    }
    QFile modified(session.directory() + "/definitions/generate/src/main.py");
    if (!modified.open(QIODevice::ReadOnly) ||
        modified.readAll() != edited.toUtf8()) {
      qCritical() << "Missing source edit" << python.size() << edited.size()
                  << modified.size();
      return 1;
    }
    QFile created(srcDir + "rows.py");
    if (QFile::exists(srcDir + "extra.py") ||
        !created.open(QIODevice::ReadOnly) || created.readAll() != "42" ||
        !click("side:generate")) {
      qCritical() << "Missing new source";
      return 1;
    }
    created.close();
    QTest::keyClick(win, Qt::Key_S);
    if (!QTest::qWaitFor(
            [&] { return !sheet->property("revision").toString().isEmpty(); },
            12000) ||
        !click("settings:source") || !click("source:src/rows.py") ||
        !QTest::qWaitFor(
            [&] { return source->property("text").toString() == "42"; },
            7000) ||
        !click("deleteSource") || !click("applySource") || !created.exists() ||
        !click("saveSettings") || !QTest::qWaitFor(settled, 15000) ||
        created.exists()) {
      qCritical() << "Guarded source removal failed"
                  << commands->property("content") << sheet->property("error");
      return 1;
    }
    auto* canvas = find("workflow");
    const auto zoom = canvas->property("zoom");
    const auto wires = [&] { return session.graph()["wires"].toList().size(); };
    const auto beforeCut = wires();
    if (!click("port:generate:out:csv") || !shown("disconnectWire")) {
      qCritical() << "Wire editor did not open";
      return 1;
    }
    snap("connections");
    if (!click("disconnectWire") || !QTest::qWaitFor(settled, 15000) ||
        wires() != beforeCut - 1 || canvas->property("zoom") != zoom) {
      qCritical() << "Wire removal failed" << commands->property("content")
                  << wires() << beforeCut << zoom << canvas->property("zoom");
      return 1;
    }
    const auto point = [&](const QString& name) {
      auto* item = find(name);
      return item ? item->mapToScene(item->boundingRect().center()).toPoint()
                  : QPoint();
    };
    const auto from = point("port:generate:out:csv");
    const auto to = point("port:aggregate:in:csv");
    QTest::mousePress(win, Qt::LeftButton, {}, from);
    QTest::mouseMove(win, to, 30);
    snap("drag");
    QTest::mouseRelease(win, Qt::LeftButton, {}, to);
    if (!QTest::qWaitFor(settled, 15000) || wires() != beforeCut) {
      qCritical() << "Wire reconnect failed" << from << to
                  << commands->property("content");
      return 1;
    }
    // Starting from the occupied input must ask before moving this wire.
    const auto unchanged = session.revision();
    const auto start = point("port:start:out:out");
    QTest::mousePress(win, Qt::LeftButton, {}, to);
    QTest::mouseMove(win, start, 30);
    QTest::mouseRelease(win, Qt::LeftButton, {}, start);
    if (start.isNull() || !shown("replaceWire") ||
        !click("cancelWireReplacement") || session.revision() != unchanged ||
        wires() != beforeCut || !settled()) {
      qCritical() << "Occupied input did not preserve the old connection"
                  << start;
      return 1;
    }
    QTest::mouseClick(win, Qt::LeftButton, {}, (from + to) / 2);
    if (!shown("cutWire")) {
      qCritical() << "Cannot select a reconnected wire";
      return 1;
    }
    QTest::keyClick(win, Qt::Key_Escape);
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
    QString draft;
    for (const auto& value : session.graph()["cards"].toList()) {
      const auto node = value.toMap();
      if (node["kind"] == "draft") draft = node["key"].toString();
    }
    if (draft.isEmpty()) return 1;
    QTest::qWait(90);
    const auto dropOnDraft = [&](const QString& name, qsizetype count) {
      const auto src = point(name);
      const auto body = point("card:" + draft);
      if (src.isNull() || body.isNull()) return false;
      QTest::mousePress(win, Qt::LeftButton, {}, src);
      QTest::mouseMove(win, body, 30);
      QTest::mouseRelease(win, Qt::LeftButton, {}, body);
      return QTest::qWaitFor(settled, 15000) && wires() == count;
    };
    if (!dropOnDraft("port:generate:out:csv", beforeCut + 1) ||
        !dropOnDraft("port:start:out:out", beforeCut + 2) ||
        !dropOnDraft("port:start:out:out", beforeCut + 2)) {
      qCritical() << "Dropping on a Draft must add distinct wires" << draft
                  << wires() << commands->property("content");
      return 1;
    }
    snap("draft-wires");
    if (!click("port:" + draft + ":in:") || !shown("disconnectWire") ||
        !click("disconnectWire") || !QTest::qWaitFor(settled, 15000) ||
        wires() != beforeCut + 1) {
      qCritical() << "Could not remove one unnamed Draft connection" << wires()
                  << commands->property("content");
      return 1;
    }
    if (!session.enter("archive") || !click("card:copy")) return 1;
    const auto childCount = session.graph()["cards"].toList().size();
    QMetaObject::invokeMethod(commands, "draft");
    if (!shown("actionText")) return 1;
    find("actionText")->setProperty("text", "Child Draft");
    if (!click("applyAction") || !QTest::qWaitFor(settled, 15000) ||
        session.graph()["cards"].toList().size() != childCount + 1) {
      qCritical() << "Nested draft failed" << commands->property("content");
      return 1;
    }
    QString child;
    for (const auto& c : session.graph()["cards"].toList())
      if (c.toMap()["kind"] == "draft") child = c.toMap()["key"].toString();
    const auto prompt = session.generationRequest({"archive/" + child}, false);
    const auto childWires = wires();
    if (child.isEmpty() || !prompt.contains("child workflow archive") ||
        !prompt.endsWith("- archive/" + child) || !shown("generateDrafts") ||
        !QMetaObject::invokeMethod(
            commands, "edit", Q_ARG(QVariant, "connect"),
            Q_ARG(QVariant, QVariant(QVariantMap{{"from_card", "copy"},
                                                 {"from_port", "archive"},
                                                 {"to_card", child},
                                                 {"to_port", ""}})),
            Q_ARG(QVariant, QVariant())) ||
        !QTest::qWaitFor(settled, 15000) || wires() != childWires + 1) {
      qCritical() << "Nested draft connection failed"
                  << commands->property("content");
      return 1;
    }
    if (!click("side:copy")) return 1;
    QTest::keyClick(win, Qt::Key_G);
    if (!QTest::qWaitFor(settled, 15000) || groups().size() != 1) {
      qCritical() << "Nested group failed" << commands->property("content");
      return 1;
    }
    snap("child-group");
    if (!session.back() || !groups().empty() || wires() != beforeCut + 1 ||
        session.graph()["cards"].toList().size() != count + 1) {
      qCritical() << "Child edit crossed project scope";
      return 1;
    }
    // Change a definition in the disposable demo, then review the exact
    // widening twice. No Card is executed with the changed definition.
    const auto base = session.revision();
    if (base.isEmpty() || !session.directory().startsWith(
                              QDir(shelf.path()).canonicalPath() + "/"))
      return 1;
    QFile changed(session.directory() + "/definitions/generate/_card.json");
    if (!changed.open(QIODevice::ReadOnly)) return 1;
    auto definition = QJsonDocument::fromJson(changed.readAll()).object();
    changed.close();
    auto grants = definition["grants"].toObject();
    grants["network"] = true;
    definition["grants"] = grants;
    if (!changed.open(QIODevice::WriteOnly) ||
        changed.write(QJsonDocument(definition).toJson()) < 0)
      return 1;
    changed.close();
    const auto review = [&] {
      return click("connectRun") && shown("reloadExternal") &&
             click("reloadExternal") &&
             QTest::qWaitFor(
                 [&] {
                   return find("grant:network generate") &&
                          find("grant:network generate")->isVisible();
                 },
                 9000);
    };
    if (!review() || !click("grant:network generate") ||
        find("allowDecision")->isEnabled() || !click("denyDecision") ||
        session.revision() != base || !review()) {
      qCritical() << "External reload permission check failed"
                  << commands->property("content") << session.revision();
      snap("reload-error");
      return 1;
    }
    snap("reload-approval");
    if (!click("allowDecision") || !QTest::qWaitFor(
                                       [&] {
                                         return settled() &&
                                                !session.revision().isEmpty() &&
                                                session.revision() != base;
                                       },
                                       10000)) {
      qCritical() << "External reload save failed"
                  << commands->property("content");
      return 1;
    }
    QTemporaryDir alerts;
    if (!alerts.isValid() || !Trigger(demos, alerts.path(), true) ||
        !session.open(QUrl::fromLocalFile(alerts.path())) ||
        !click("side:notice"))
      return 1;
    QTest::keyClick(win, Qt::Key_S);
    if (!QTest::qWaitFor(
            [&] { return !sheet->property("revision").toString().isEmpty(); },
            12000) ||
        !click("checkpointTitle")) {
      qCritical() << "Could not open checkpoint settings"
                  << sheet->property("error");
      return 1;
    }
    QTest::keyClick(win, Qt::Key_Q);
    snap("checkpoint");
    QFile def(QDir(alerts.path()).filePath("definitions/notice/_card.json"));
    if (!click("saveSettings") || !QTest::qWaitFor(settled, 15000) ||
        !def.open(QIODevice::ReadOnly))
      return 1;
    const auto notice =
        QJsonDocument::fromJson(def.readAll())["notification"].toObject();
    if (notice["title"].toString().toLower() != "q" ||
        notice["body"] != "Keep" || notice["sound"] != "dekita") {
      qCritical() << "Checkpoint notification lost a field" << notice
                  << commands->property("content");
      return 1;
    }
  }
  const auto report = qEnvironmentVariable("TSUGUMI_QT_TEST_REPORT");
  if (real && !report.isEmpty()) {
    auto* browser = win->property("browser").value<QObject*>();
    if (!session.openRecent(report) || !click("side:generate")) return 1;
    QTest::keyClick(win, Qt::Key_S);
    if (!QTest::qWaitFor(
            [&] { return !sheet->property("revision").toString().isEmpty(); },
            12000))
      return 1;
    snap("report-settings");
    if (!shown("settings:log") || !click("settings:log") ||
        !QTest::qWaitFor(
            [&] {
              return find("cardLog") &&
                     find("cardLog")->property("text").toString().contains(
                         "wrote 500 rows");
            },
            10000)) {
      snap("log-error");
      qCritical() << "Recorded log missing" << sheet->property("error");
      return 1;
    }
    snap("log");
    if (!click("settings:artifacts")) return 1;
    if (!QTest::qWaitFor(
            [&] {
              return find("artifactText") &&
                     find("artifactText")->isVisible() &&
                     find("artifactText")
                         ->property("text")
                         .toString()
                         .contains("region,product");
            },
            10000)) {
      qCritical() << "Host artifact missing" << browser->property("error");
      return 1;
    }
    snap("report-artifacts");
    if (!download(browser, true)) {
      qCritical() << "Host ZIP failed";
      return 1;
    }
    QFile csv(shelf.filePath("export.csv"));
    if (!QMetaObject::invokeMethod(
            browser, "read", Q_ARG(QVariant, 0),
            Q_ARG(QVariant, QUrl::fromLocalFile(csv.fileName()))) ||
        !QTest::qWaitFor([&] { return !browser->property("reading").toBool(); },
                         10000) ||
        !csv.open(QIODevice::ReadOnly) ||
        csv.size() != browser->property("size").toLongLong() ||
        !csv.readAll().contains("region,product") || !click("closeArtifacts")) {
      qCritical() << "Export failed" << browser->property("error");
      return 1;
    }
  }
  if (!real) {
    QTemporaryDir drafts;
    QDir root(drafts.path());
    const auto write = [&](const QString& path, const QByteArray& bytes) {
      QFile file(root.filePath(path));
      return file.open(QIODevice::WriteOnly) &&
             file.write(bytes) == bytes.size();
    };
    for (QString id : {"first", "second"}) {
      auto folder = "definitions/" + id + "/";
      if (!root.mkpath(folder) ||
          !write(folder + "_card.json",
                 R"({"type":"draft","symbol":"pencil.and.outline"})"))
        return 1;
    }
    if (!write(
            "definitions/first/_comments.json",
            R"({"comments":[{"id":"done","text":"OK","resolved":true},{"id":"info","text":"Note","finding":true}]})") ||
        !write("definitions/second/_comments.json",
               R"({"comments":[{"id":"change","text":"Please add a chart"}]})"))
      return 1;
    qputenv("QT_TEST_DECISION", "1");
    QSignalSpy failure(session.decisions(),
                       &tsugumi::qt::DesktopChannel::failed);
    if (!write(
            "tsugumi.json",
            R"({"name":"Report","canvas":{"cards":[{"id":"first"},{"id":"second"}],"connections":[]}})") ||
        !session.open(QUrl::fromLocalFile(drafts.path())) ||
        !shown("permissionDetails") || !click("permissionDetails")) {
      qCritical() << "Missing decisions";
      return 1;
    }
    snap("approval");
    if (!click("denyDecision") || !QTest::qWaitFor([&] {
          return find("allowDecision") && find("allowDecision")->isEnabled();
        }) ||
        !click("allowDecision") || !QTest::qWaitFor([&] {
          return find("allowDecision") && !find("allowDecision")->isEnabled() &&
                 find("denyDecision") && find("denyDecision")->isEnabled();
        })) {
      qCritical() << "Decision order, resolution or invalid preview failed";
      return 1;
    }
    QTest::keyClick(win, Qt::Key_Escape);
    if (!QTest::qWaitFor([&] {
          return !find("allowDecision") || !find("allowDecision")->isVisible();
        }) ||
        !failure.isEmpty()) {
      qCritical() << "Escape did not decline the displayed decision";
      return 1;
    }
    qunsetenv("QT_TEST_DECISION");
    win->setProperty("showChat", true);
    if (!click("chatText")) return 1;
    find("chatText")->setProperty("text", "Unsent");
    if (!click("card:first")) return 1;
    QTest::keyClick(win, Qt::Key_D, Qt::ShiftModifier);
    if (!shown("declineTrust") || !click("declineTrust") ||
        !QTest::qWaitFor([&] {
          return find("chat")->property("title") == "One" && !session.busy();
        }) ||
        !click("generateDrafts") || !QTest::qWaitFor([&] {
          return find("chat")->property("title") == "Both" && !session.busy();
        }) ||
        find("chatText")->property("text") != "Unsent") {
      qCritical() << "Draft requests failed" << find("chat")->property("error")
                  << find("chat")->property("title");
      snap("draft-error");
      return 1;
    }
    snap("generate");
    if (!click("generateComments") || !QTest::qWaitFor([&] {
          return find("chat")->property("title") == "Comments" &&
                 !session.busy();
        }) ||
        find("chatText")->property("text") != "Unsent") {
      qCritical()
          << "Comment generation included resolved comments or findings";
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
  qInfo() << "Home, navigation, frame controls, run, timeline, settings, "
             "shortcuts, groups, Drafts, chat and artifacts passed"
          << (real ? "with host" : "with CLI fixture");
  return warnings ? 1 : 0;
}

#include "tests.moc"
