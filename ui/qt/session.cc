#include "session.hh"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QStandardPaths>
#include <utility>

#include "workflow.hh"

namespace tsugumi::qt {

Session::Session(bool english, Mode mode)
    : remember_(mode == Mode::Interactive), english_(english) {
  if (remember_) preferences_ = loadPreferences();
  if (english) {
    QFile file(":/en.json");
    if (file.open(QIODevice::ReadOnly))
      translations_ = QJsonDocument::fromJson(file.readAll()).object();
  }
  if (mode == Mode::Snapshot) return;
  cli_ = qEnvironmentVariable("TSUGUMI_CLI");
  if (cli_.isEmpty()) cli_ = QStandardPaths::findExecutable("tsugumi");
#ifdef Q_OS_MACOS
  const QString helper = "/Applications/Tsugumi.app/Contents/Helpers/tsugumi";
  if (cli_.isEmpty() && QFileInfo(helper).isExecutable()) cli_ = helper;
#endif
  connect(&process_, &QProcess::finished, this, &Session::complete);
  connect(&process_, &QProcess::errorOccurred, this, [this](auto e) {
    if (e == QProcess::FailedToStart) complete(-1);
  });
  poll_.setSingleShot(true);
  connect(&poll_, &QTimer::timeout, this, &Session::status);
}

Session::~Session() {
  // Only the CLI observation belongs to this window. Closing it must not
  // cancel a run owned by the host.
  for (auto* task :
       findChildren<QProcess*>(QString(), Qt::FindDirectChildrenOnly)) {
    task->disconnect();
    if (task->state() != QProcess::NotRunning) {
      task->kill();
      task->waitForFinished();
    }
  }
  process_.disconnect(this);
  if (process_.state() != QProcess::NotRunning) {
    process_.kill();
    process_.waitForFinished();
  }
}

auto Session::label(const QString& ja) const -> QString {
  auto entry = translations_.value(ja);
  return entry.isObject() ? entry["text"].toString(ja) : entry.toString(ja);
}

void Session::fail(const QString& message) {
  error_ = message;
  emit errorChanged();
}

void Session::dismiss() { fail({}); }

int Session::hitWire(QPointF world, double tolerance) const {
  QPainterPathStroker stroke;
  stroke.setWidth(2 * tolerance);
  const QMarginsF halo(tolerance, tolerance, tolerance, tolerance);
  for (int i = routes_.size() - 1; i >= 0; --i) {
    const auto& path = routes_.at(i);
    if (!path.isEmpty() && (path.controlPointRect() + halo).contains(world) &&
        stroke.createStroke(path).contains(world))
      return i;
  }
  return -1;
}

auto Session::load(const QDir& root, const QStringList& path) -> bool {
  try {
    QDir dir = root;
    for (const auto& id : path) dir = ChildFolder(dir, id);
    QList<QPainterPath> routes;
    auto next = ReadWorkflow(dir, routes);
    if (path.isEmpty()) {
      hierarchy_ = ReadOutline(root, next);
      library_ = ReadLibrary(root);
    }
    root_ = root;
    path_ = path;
    graph_ = std::move(next);
    routes_ = std::move(routes);
    if (path.isEmpty()) project_ = graph_.value("name").toString();
    dismiss();
    emit graphChanged();
    return true;
  } catch (const std::exception& e) {
    fail(label("読み込み失敗") + " · " + QString::fromUtf8(e.what()));
    return false;
  }
}

auto Session::open(const QUrl& url) -> bool {
  if (!url.isLocalFile() || busy() || active()) return false;
  const QFileInfo info(url.toLocalFile());
  if (!info.exists()) {
    fail(label("読み込み失敗") + " · " + url.toLocalFile());
    return false;
  }
  if (!load(
          QDir(info.isDir() ? info.canonicalFilePath() : info.canonicalPath()),
          {}))
    return false;
  revision_.clear();
  updateRun({}, {});
  if (remember_) remember();
  return true;
}

auto Session::enter(const QString& id) -> bool {
  const auto nodes = graph_.value("cards").toList();
  for (const auto& node : nodes) {
    const auto card = node.toMap();
    if (card.value("key") == id && card.value("kind") == "subgraph")
      return load(root_, path_ + QStringList{id});
  }
  return false;
}

auto Session::back() -> bool {
  return !path_.isEmpty() && load(root_, path_.mid(0, path_.size() - 1));
}

void Session::reload(const QString& revision) {
  if (!graph_.empty() && !busy() && !active()) {
    // A completed save returns the new revision. Reload its documents once
    // without a second inspect resetting the camera and selection.
    revision_ = revision;
    if (!load(root_, path_)) revision_.clear();
    updateRun({}, {});
  }
}

auto Session::busy() const -> bool {
  return stopping_ ||
         (request_ != Request::None && request_ != Request::Status);
}

auto Session::active() const -> bool {
  return state_ == "queued" || state_ == "preparing" || state_ == "running" ||
         state_ == "cancelling";
}

void Session::inspect() {
  if (!canConnect() || graph_.empty() || busy() || active()) return;
  call(Request::Inspect, "project_inspect", {{"sections", QJsonArray{"run"}}});
}

void Session::requestRun(bool experiment) {
  if (!canConnect() || graph_.empty() || !path_.isEmpty() || busy() || active())
    return;
  experiment_ = experiment;
  if (revision_.isEmpty()) {
    runAfterInspect_ = true;
    inspect();
  } else
    startRun();
}

void Session::startRun() {
  if (revision_.isEmpty() || busy() || active() || !path_.isEmpty()) return;
  call(Request::Start, "run",
       {{"base_rev", revision_},
        {"mode", experiment_ ? "experiment" : "workflow"}});
}

void Session::status() {
  if (run_id_.isEmpty()) return;
  call(Request::Status, "run_status",
       {{"run_id", run_id_}, {"wait_seconds", 1}});
}

void Session::cancelRun() {
  if (!active() || busy() || run_id_.isEmpty() || state_ == "cancelling")
    return;
  if (request_ == Request::Status) {
    stopping_ = true;
    emit runChanged();
    return;
  }
  poll_.stop();
  call(Request::Cancel, "tools",
       {{"family", "runs"},
        {"action", "cancel"},
        {"arguments", QJsonObject{{"run_id", run_id_}}}});
}

void Session::startRequest(QProcess& task, const QStringList& args,
                           const QJsonObject& input) const {
  task.start(cli_, args);
  task.write(QJsonDocument(input).toJson(QJsonDocument::Compact));
  task.closeWriteChannel();
}

void Session::call(Request request, const QString& name,
                   const QJsonObject& input) {
  dismiss();
  request_ = request;
  emit runChanged();
  const QStringList args =
      request == Request::Create
          ? QStringList{"desktop", name}
          : QStringList{"tool", name, "-", "--project", directory()};
  startRequest(process_, args, input);
}

void Session::complete(int code) {
  const auto request = std::exchange(request_, Request::None);
  const auto out = process_.readAllStandardOutput();
  const auto err = process_.readAllStandardError();
  const auto reply = QJsonDocument::fromJson(out).object();
  const auto value = reply["value"].toObject();
  const auto stop = std::exchange(stopping_, false);
  const bool start = std::exchange(runAfterInspect_, false);
  if (code != 0 || reply.isEmpty() || reply["reply"] == "Failure") {
    revision_.clear();
    updateRun({}, {});
    const auto detail =
        QString::fromUtf8(err.isEmpty() ? out : err).trimmed().left(1200);
    fail(label("失敗") + " · " +
         (detail.isEmpty() ? process_.errorString() : detail));
    return;
  }
  if (request == Request::Create) {
    const auto path = reply["path"].toString();
    if (!path.isEmpty() && !graph_.isEmpty()) {
      newWindow(path);
      emit runChanged();
      return;
    }
    if (path.isEmpty() || !open(QUrl::fromLocalFile(path))) {
      if (path.isEmpty()) fail(label("読み込み失敗"));
      emit runChanged();
    }
    return;
  }
  if (request == Request::Cancel && reply["reply"] != "RunStatus") {
    status();
    return;
  }
  if (request == Request::Inspect) {
    revision_ = value["rev"].toVariant().toString();
    if (revision_.isEmpty() || !load(root_, path_)) {
      if (revision_.isEmpty()) fail(label("読み込み失敗"));
      revision_.clear();
      emit runChanged();
      return;
    }
  }
  const auto run =
      reply["reply"] == "RunStatus" ? value : value["run"].toObject();
  updateRun(run, reply);
  if (stop && active()) cancelRun();
  if (start && !active()) startRun();
}

void Session::updateRun(const QJsonObject& run, const QJsonObject& reply) {
  start_ = run["accepted_at"].toVariant().toLongLong();
  if (!start_) start_ = run["started_at"].toVariant().toLongLong();
  end_ = run["ended_at"].toVariant().toLongLong();
  state_ = run["state"].toString();
  run_id_ = run["run_id"].toString();
  partial_run_ = run["partial_run"].toBool();
  uses_partial_result_ = run["uses_partial_result"].toBool();
  activity_.clear();
  counts_.clear();
  auto add = [&](const QJsonArray& list, bool active) {
    for (const QJsonValue item : list) {
      QStringList parts;
      for (auto part : item["card"]["segments"].toArray())
        parts.append(part.toString());
      auto status =
          active ? item["stage"].toString() : item["state"].toString();
      const auto path = parts.join('/');
      activity_[path] = status;
      if (!item["invocation"].isUndefined())
        counts_[path] = item["invocation"].toVariant().toString();
    }
  };
  add(reply["finished_cards"].toArray(), false);
  add(run["active"].toArray(), true);
  const auto failure = run["failure"]["diagnostic"].toString();
  if (!failure.isEmpty()) fail(failure);
  if (active() && !run_id_.isEmpty()) poll_.start(250);
  emit runChanged();
}

}  // namespace tsugumi::qt
