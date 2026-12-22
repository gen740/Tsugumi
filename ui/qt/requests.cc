#include <QJSEngine>
#include <QJsonArray>
#include <QJsonDocument>
#include <QUuid>

#include "session.hh"

namespace tsugumi::qt {

auto Session::newId() const -> QString {
  return QUuid::createUuid().toString(QUuid::WithoutBraces);
}

QString Session::generationRequest(const QStringList& ids,
                                   bool comments) const {
  QFile file(":/requests.json");
  if (!file.open(QIODevice::ReadOnly) || ids.isEmpty()) return {};
  const auto catalog = QJsonDocument::fromJson(file.readAll()).object();
  const auto draft = catalog["draft"].toObject();
  const auto location =
      path_.isEmpty() ? draft["root"].toString()
                      : draft["child"].toString().replace("{scope}", scope());
  return catalog[comments ? "comments" : "draft"]["text"]
      .toString()
      .replace("{where}", location)
      .replace("{list}", "- " + ids.join("\n- "));
}

// Each panel owns its request sequence. Reading a conversation or a timeline
// must never occupy the process used to stop an active run.
void Session::query(const QString& operation, const QVariantMap& data,
                    QJSValue callback) {
  auto* engine = qjsEngine(this);
  if (!engine || !callback.isCallable()) return;
  const auto project = directory();
  auto payload = QJsonObject::fromVariantMap(data);
  static const QSet<QString> desktop{"draft",
                                     "reload",
                                     "trust",
                                     "group",
                                     "connect",
                                     "disconnect",
                                     "disconnectInputs",
                                     "disconnectOutputs",
                                     "documents",
                                     "replace",
                                     "artifacts",
                                     "sources",
                                     "dependencies",
                                     "cache",
                                     "clearCache"};
  static const QSet<QString> host{"show",
                                  "services",
                                  "putService",
                                  "removeService",
                                  "measureService",
                                  "binaryCaches",
                                  "putCaches",
                                  "providerStatus",
                                  "putProvider",
                                  "ConversationCreateRequest",
                                  "ConversationListRequest",
                                  "ConversationGetRequest",
                                  "ConversationSendRequest",
                                  "ConversationCancelRequest"};
  static const QHash<QString, QString> tools{{"shell", "project_shell"},
                                             {"inspect", "project_inspect"},
                                             {"read", "read"}};
  static const QHash<QString, QPair<QString, QString>> actions{
      {"latest", {"runs", "latest"}},
      {"invocations", {"runs", "invocations"}},
      {"history", {"runs", "history"}},
      {"versions", {"versions", "graph"}},
      {"validate", {"project", "validate"}},
      {"arrange", {"project", "layout"}},
      {"note", {"project", "add_note"}},
      {"delete", {"project", "delete_cards"}},
      {"copy", {"project", "copy"}},
      {"id", {"project", "card_id"}}};
  QStringList args;
  if (host.contains(operation)) {
    args = {"desktop", operation};
  } else if (project.isEmpty()) {
    callback.call({label("失敗"), QJSValue(QJSValue::NullValue)});
    return;
  } else if (desktop.contains(operation)) {
    args = {"desktop", operation, "--project", project};
  } else {
    auto name = tools.value(operation);
    if (const auto action = actions.constFind(operation);
        action != actions.cend()) {
      name = "tools";
      payload = {{"family", action->first},
                 {"action", action->second},
                 {"arguments", payload}};
    }
    if (name.isEmpty()) {
      callback.call({label("失敗"), QJSValue(QJSValue::NullValue)});
      return;
    }
    args = {"tool", name, "-", "--project", project};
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
  startRequest(*task, args, payload);
}
}  // namespace tsugumi::qt
