#include <QJsonDocument>
#include <utility>

#include "session.hh"

namespace tsugumi::qt {

void Session::observeDecisions() {
  if (canConnect() && !directory().isEmpty())
    decisions_.open(cli_, {"desktop", "decisions", "--project", directory()});
}

DesktopChannel::DesktopChannel(QObject* parent) : QObject(parent) {
  refresh_.setSingleShot(true);
  connect(&refresh_, &QTimer::timeout, this, [this] { send({}); });
}

DesktopChannel::~DesktopChannel() {
  close();
  for (auto* child : findChildren<QProcess*>()) {
    if (child->state() != QProcess::NotRunning &&
        !child->waitForFinished(2500)) {
      child->kill();
      child->waitForFinished();
    }
  }
}

void DesktopChannel::close() {
  refresh_.stop();
  queued_.clear();
  auto* child = std::exchange(process_, nullptr);
  if (!child) return;
  child->disconnect(this);
  child->closeWriteChannel();
  if (child->state() == QProcess::NotRunning)
    child->deleteLater();
  else
    connect(child, &QProcess::finished, child, &QObject::deleteLater);
}

void DesktopChannel::fail() {
  close();
  emit failed();
}

void DesktopChannel::open(const QString& cli, const QStringList& args) {
  close();
  auto* child = new QProcess(this);
  process_ = child;
  pending_ = changed_ = false;
  connect(child, &QProcess::readyReadStandardOutput, this,
          [this, child] { read(child); });
  connect(child, &QProcess::finished, this, [this] { fail(); });
  connect(child, &QProcess::errorOccurred, this, [this](auto error) {
    if (error == QProcess::FailedToStart) fail();
  });
  child->start(cli, args);
  send({});
}

void DesktopChannel::send(const QVariantMap& data) {
  if (!process_) return;
  refresh_.stop();
  if (pending_) {
    if (data.isEmpty()) {
      changed_ = true;
      return;
    }
    // A click may coincide with a background read. Keep one explicit
    // operation and check its target against the reply before sending.
    if (queued_.isEmpty())
      queued_ = data;
    else
      fail();
    return;
  }
  pending_ = true;
  process_->write(
      QJsonDocument::fromVariant(data).toJson(QJsonDocument::Compact) + '\n');
}

void DesktopChannel::read(QProcess* child) {
  while (process_ == child && child->canReadLine()) {
    const auto value = QJsonDocument::fromJson(child->readLine()).object();
    if (value.isEmpty()) return fail();
    if (value["changed"].toBool()) {
      if (pending_)
        changed_ = true;
      else if (!refresh_.isActive())
        refresh_.start(150);
      continue;
    }
    pending_ = false;
    if (!queued_.isEmpty() && !value["offline"].toBool()) {
      auto next = std::exchange(queued_, {});
      if (next.value("id").toString() ==
          value["decision"].toObject()["id"].toString()) {
        send(next);
        continue;
      }
    }
    if (value["asleep"].toBool()) {
      // Keep one idle adapter while the project is only being browsed.
      refresh_.start(3000);
      continue;
    }
    if (std::exchange(changed_, false)) refresh_.start(150);
    emit received(value.toVariantMap());
  }
}
}  // namespace tsugumi::qt
