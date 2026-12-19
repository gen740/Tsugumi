#include <QJSEngine>
#include <QJsonArray>
#include <QJsonDocument>
#include <QUuid>

#include "session.hh"

namespace tsugumi::qt {

auto Session::newId() const -> QString {
  return QUuid::createUuid().toString(QUuid::WithoutBraces);
}

// Each panel owns its request sequence. Reading a conversation or a timeline
// must never occupy the process used to stop an active run.
void Session::query(const QString& operation, const QVariantMap& data,
                    QJSValue callback) {
  auto* engine = qjsEngine(this);
  if (!engine || !callback.isCallable()) return;
  const auto project = directory();
  auto object = QJsonObject::fromVariantMap(data);
  if (operation == "draft") {
    // Never replace a document with a truncated, filtered or malformed read.
    auto document =
        QJsonDocument::fromJson(object["document"].toString().toUtf8())
            .object();
    auto canvas = document["canvas"].toObject();
    auto cards = canvas["cards"].toArray();
    const auto id = object["id"].toString();
    if (id.isEmpty() || !canvas["cards"].isArray() ||
        !canvas["connections"].isArray()) {
      callback.call({label("読み込み失敗"), QJSValue(QJSValue::NullValue)});
      return;
    }
    cards.append(QJsonObject{{"id", id}});
    canvas["cards"] = cards;
    document["canvas"] = canvas;
    const auto encoded = QString::fromUtf8(
        QJsonDocument(document).toJson(QJsonDocument::Compact));
    const QJsonObject graph{{"value_type", "SetProject"},
                            {"value", QJsonObject{{"json", encoded}}}};
    const QJsonObject card{
        {"id", id},
        {"card_json", R"({"type":"draft","symbol":"pencil.and.outline"})"},
        {"readme", "---\ntitle: " + id + "\ndescription:\n---\n\n" +
                       object["description"].toString() + "\n"}};
    const QJsonObject definition{{"value_type", "PutDefinition"},
                                 {"value", card}};
    object = {{"base_rev", object.value("base_rev")},
              {"changes", QJsonArray{graph, definition}}};
  }
  const auto json = QJsonDocument(object).toJson(QJsonDocument::Compact);
  static const QSet<QString> desktop{
      "connect",      "disconnect", "disconnectInputs", "disconnectOutputs",
      "documents",    "replace",    "artifacts",        "sources",
      "dependencies", "cache",      "clearCache"};
  static const QSet<QString> settings{
      "services",     "putService", "removeService",  "measureService",
      "binaryCaches", "putCaches",  "providerStatus", "putProvider"};
  const bool input =
      settings.contains(operation) || desktop.contains(operation) ||
      operation == "ConversationSendRequest" || operation == "shell" ||
      operation == "note" || operation == "draft";
  const auto payload = input ? QStringLiteral("-") : QString::fromUtf8(json);
  static const QHash<QString, QStringList> commands{
      {"latest", {"runs", "latest"}},
      {"invocations", {"runs", "invocations"}},
      {"history", {"runs", "history"}},
      {"versions", {"versions", "graph"}},
      {"validate", {"project", "validate"}},
      {"arrange", {"project", "layout"}},
      {"note", {"project", "add", "note"}},
      {"delete", {"project", "delete", "cards"}},
      {"shell", {"project", "shell"}},
      {"copy", {"project", "copy"}},
      {"id", {"project", "card", "id"}},
      {"draft", {"project", "save"}},
      {"inspect", {"project", "inspect"}},
      {"read", {"read"}}};
  auto args = commands.value(operation);
  if (settings.contains(operation)) {
    args = {"desktop", operation};
  } else if (desktop.contains(operation) && !project.isEmpty()) {
    args = {"desktop", operation, "--project", project};
  } else if (!args.isEmpty() && !project.isEmpty()) {
    args << "--json" << payload << "--project" << project;
  } else if (operation == "ShowRequest" ||
             operation == "ConversationCreateRequest" ||
             operation == "ConversationListRequest" ||
             operation == "ConversationGetRequest" ||
             operation == "ConversationSendRequest" ||
             operation == "ConversationCancelRequest") {
    args = {"call", operation, payload};
  } else {
    callback.call({label("失敗"), QJSValue(QJSValue::NullValue)});
    return;
  }
  if (!canConnect()) {
    callback.call({label("未接続"), QJSValue(QJSValue::NullValue)});
    return;
  }
  auto* task = new QProcess(this);
  auto finish = [this, task, callback, engine, operation](int code) mutable {
    task->deleteLater();
    const auto out = task->readAllStandardOutput();
    const auto err = task->readAllStandardError();
    const auto decoded = QJsonDocument::fromJson(out);
    auto reply = decoded.object();
    if (decoded.isObject() &&
        (operation == "binaryCaches" || operation == "putCaches") &&
        !reply.contains("caches"))
      reply["caches"] = QJsonArray{};
    QString error;
    if (operation == "read" && code == 0) {
      reply = QJsonObject{{"content", QString::fromUtf8(out)}};
    } else if ((operation == "putProvider" || operation == "putCaches") &&
               (code != 0 || reply.isEmpty())) {
      // Never show the raw input or child process diagnostics for secret
      // writes.
      error = label("保存できませんでした。設定を確認してください。");
    } else if (code != 0 || reply["reply"] == "Failure" || reply.isEmpty()) {
      error = reply["message"].toString(
          reply.value("value")["diagnostic"].toString());
      if (error.isEmpty())
        error =
            QString::fromUtf8(err.isEmpty() ? out : err).trimmed().left(800);
      if (error.isEmpty()) error = label("失敗") + " · " + task->errorString();
    } else if (operation == "shell") {
      const auto value = reply["value"].toObject();
      for (const auto key : {"stdout_bytes", "stderr_bytes"}) {
        const auto bytes = value[key];
        reply[key] = bytes.isString()
                         ? bytes.toString()
                         : QString::fromUtf8(QByteArray::fromBase64(
                               bytes["base64"].toString().toLatin1()));
      }
      reply["value"] = value["exit_code"];
    }
    callback.call({error, engine->toScriptValue(reply.toVariantMap())});
  };
  connect(task, &QProcess::errorOccurred, engine,
          [finish](QProcess::ProcessError e) mutable {
            if (e == QProcess::FailedToStart) finish(-1);
          });
  connect(task, &QProcess::finished, engine, finish);
  task->start(cli_, args);
  if (input) task->write(json);
  task->closeWriteChannel();
}
}  // namespace tsugumi::qt
