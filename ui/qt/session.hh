#pragma once

#include <QDir>
#include <QJsonObject>
#include <QProcess>
#include <QTimer>
#include <QUrl>
#include <QVariantMap>

namespace tsugumi::qt {

class Session : public QObject {
  Q_OBJECT
  Q_PROPERTY(QVariantMap graph READ graph NOTIFY graphChanged)
  Q_PROPERTY(QString scope READ scope NOTIFY graphChanged)
  Q_PROPERTY(QString project READ project NOTIFY graphChanged)
  Q_PROPERTY(QString error READ error NOTIFY errorChanged)
  Q_PROPERTY(bool canConnect READ canConnect CONSTANT)
  Q_PROPERTY(QString revision READ revision NOTIFY runChanged)
  Q_PROPERTY(QString state READ state NOTIFY runChanged)
  Q_PROPERTY(QString runId READ runId NOTIFY runChanged)
  Q_PROPERTY(bool busy READ busy NOTIFY runChanged)
  Q_PROPERTY(bool active READ active NOTIFY runChanged)
  Q_PROPERTY(QVariantMap activity READ activity NOTIFY runChanged)

 public:
  explicit Session(bool english);
  ~Session() override;
  auto graph() const -> const QVariantMap& { return graph_; }
  auto scope() const -> QString { return path_.join('/'); }
  auto project() const -> QString { return project_; }
  auto error() const -> QString { return error_; }
  auto canConnect() const -> bool { return !cli_.isEmpty(); }
  auto revision() const -> QString { return revision_; }
  auto runId() const -> QString { return run_id_; }
  auto state() const -> QString { return state_; }
  auto busy() const -> bool;
  auto active() const -> bool;
  auto activity() const -> const QVariantMap& { return activity_; }

  Q_INVOKABLE QString label(const QString& ja) const;
  Q_INVOKABLE bool open(const QUrl& folder);
  Q_INVOKABLE bool enter(const QString& id);
  Q_INVOKABLE bool back();
  Q_INVOKABLE void reload();
  Q_INVOKABLE void dismiss();
  Q_INVOKABLE void inspect();
  Q_INVOKABLE void startRun();
  Q_INVOKABLE void cancelRun();

 signals:
  void graphChanged();
  void errorChanged();
  void runChanged();

 private:
  enum class Request { None, Inspect, Start, Status, Cancel };
  bool load(const QDir& root, const QStringList& path);
  void fail(const QString& message);
  void call(Request request, QStringList args);
  void complete(int code);
  void status();
  void updateRun(const QJsonObject& run, const QJsonObject& reply);

  QJsonObject translations_;
  QDir root_;
  QStringList path_;
  QString project_, error_;
  QVariantMap graph_;
  QString cli_, revision_, run_id_, state_;
  QVariantMap activity_;
  QProcess process_;
  QTimer poll_;
  Request request_ = Request::None;
  bool stopping_ = false;
};

}  // namespace tsugumi::qt
