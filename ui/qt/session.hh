#pragma once

#include <QDateTime>
#include <QDir>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QJSValue>
#include <QJsonObject>
#include <QPainterPath>
#include <QProcess>
#include <QQmlEngine>
#include <QTimer>
#include <QUrl>
#include <QVariantMap>
#include <QWindow>
#include <memory>

namespace tsugumi::qt {

void InstallArtwork(QQmlEngine& engine);
void InstallReportPreview();

class ArtifactZip;

// One request in flight and one coalesced invalidation per screen.
class DesktopChannel final : public QObject {
  Q_OBJECT
 public:
  explicit DesktopChannel(QObject* parent = nullptr);
  ~DesktopChannel() override;
  void open(const QString& cli, const QStringList& args);
  Q_INVOKABLE void close();
  Q_INVOKABLE void send(const QVariantMap& data);
 signals:
  void received(const QVariantMap& value);
  void failed();

 private:
  void read(QProcess* child);
  void fail();
  QProcess* process_ = nullptr;
  QTimer refresh_;
  QVariantMap queued_;
  bool pending_ = false, changed_ = false, browser_ = false;
};

class Session : public QObject {
  Q_OBJECT
  Q_PROPERTY(DesktopChannel* accounts READ accounts CONSTANT)
  Q_PROPERTY(DesktopChannel* decisions READ decisions CONSTANT)
  Q_PROPERTY(QUrl reportView READ reportView CONSTANT)
  Q_PROPERTY(QVariantMap graph READ graph NOTIFY graphChanged)
  Q_PROPERTY(QString scope READ scope NOTIFY graphChanged)
  Q_PROPERTY(QString project READ project NOTIFY graphChanged)
  Q_PROPERTY(QString directory READ directory NOTIFY graphChanged)
  Q_PROPERTY(QVariantList hierarchy READ hierarchy NOTIFY graphChanged)
  Q_PROPERTY(QVariantList library READ library NOTIFY graphChanged)
  Q_PROPERTY(QVariantList recents READ recents NOTIFY recentsChanged)
  Q_PROPERTY(QVariantList demos READ demos CONSTANT)
  Q_PROPERTY(QUrl projectsFolder READ projectsFolder CONSTANT)
  Q_PROPERTY(QString fixedFont READ fixedFont CONSTANT)
  Q_PROPERTY(bool nativeMenus READ nativeMenus CONSTANT)
  Q_PROPERTY(QVariantMap preferences READ preferences NOTIFY preferencesChanged)
  Q_PROPERTY(bool english READ english CONSTANT)
  Q_PROPERTY(QString error READ error NOTIFY errorChanged)
  Q_PROPERTY(bool canConnect READ canConnect CONSTANT)
  Q_PROPERTY(QString revision READ revision NOTIFY runChanged)
  Q_PROPERTY(QString state READ state NOTIFY runChanged)
  Q_PROPERTY(QString runId READ runId NOTIFY runChanged)
  Q_PROPERTY(bool busy READ busy NOTIFY runChanged)
  Q_PROPERTY(qint64 startTime MEMBER start_ NOTIFY runChanged)
  Q_PROPERTY(qint64 endTime MEMBER end_ NOTIFY runChanged)
  Q_PROPERTY(bool active READ active NOTIFY runChanged)
  Q_PROPERTY(QVariantMap counts READ counts NOTIFY runChanged)
  Q_PROPERTY(QVariantMap activity READ activity NOTIFY runChanged)

 public:
  enum class Mode { Interactive, Snapshot, Test };
  explicit Session(bool english, Mode mode = Mode::Test);
  static QString preferredLanguage();
  QUrl reportView() const;
  DesktopChannel* accounts() { return &accounts_; }
  DesktopChannel* decisions() { return &decisions_; }
  Q_INVOKABLE void observeAccounts();
  Q_INVOKABLE void observeDecisions();
  Q_INVOKABLE QString generationRequest(const QStringList& ids,
                                        bool comments) const;
  Q_INVOKABLE QStringList groupIds() const;
  auto preferences() const -> QVariantMap { return preferences_; }
  Q_INVOKABLE QString shortcut(int key, int modifiers) const;
  Q_INVOKABLE void prefer(const QString& name, const QVariant& value);
  auto english() const -> bool { return english_; }
  auto fixedFont() const -> QString {
    return QFontDatabase::systemFont(QFontDatabase::FixedFont).family();
  }
  auto nativeMenus() const -> bool {
    return QGuiApplication::platformName() == "cocoa";
  }
  auto directory() const -> QString {
    return graph_.isEmpty() ? QString() : root_.absolutePath();
  }
  auto hierarchy() const -> const QVariantList& { return hierarchy_; }
  auto library() const -> QVariantList { return library_; }
  auto recents() const -> QVariantList;
  auto demos() const -> QVariantList;
  auto projectsFolder() const -> QUrl;
  Q_INVOKABLE void query(const QString& operation, const QVariantMap& data,
                         QJSValue callback);
  Q_INVOKABLE void member(QVariantMap data, const QUrl& destination,
                          QJSValue callback);
  Q_INVOKABLE void cancelMember();
  Q_INVOKABLE QString beginArchive(const QUrl& destination);
  Q_INVOKABLE QString finishArchive(bool publish);
  Q_INVOKABLE QString newId() const;
  Q_INVOKABLE int hitWire(QPointF world, double tolerance) const;
  Q_INVOKABLE bool home();
  Q_INVOKABLE void forget(const QStringList& paths);
  Q_INVOKABLE void copyDemo(const QString& id);
  Q_INVOKABLE void create(const QUrl& folder);
  Q_INVOKABLE void newWindow(const QString& path = {});
  Q_INVOKABLE bool navigate(const QString& scope);
  Q_INVOKABLE QString age(qint64 timestamp) const;
  Q_INVOKABLE bool openRecent(const QString& path) {
    return open(QUrl::fromLocalFile(path));
  }
  Q_INVOKABLE void openFolder(const QString& path);
  Q_INVOKABLE void requestRun(bool experiment);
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
  auto counts() const -> const QVariantMap& { return counts_; }
  auto activity() const -> const QVariantMap& { return activity_; }

  Q_INVOKABLE QString label(const QString& ja) const;
  Q_INVOKABLE bool open(const QUrl& folder);
  Q_INVOKABLE bool enter(const QString& id);
  Q_INVOKABLE bool back();
  Q_INVOKABLE void reload(const QString& revision = {});
  Q_INVOKABLE void dismiss();
  Q_INVOKABLE void inspect();
  Q_INVOKABLE void startRun();
  Q_INVOKABLE void cancelRun();

 signals:
  void graphChanged();
  void recentsChanged();
  void preferencesChanged();
  void errorChanged();
  void runChanged();

 private:
  enum class Request { None, Create, Inspect, Start, Status, Cancel };
  static QVariantMap loadPreferences();
  QProcess* member_ = nullptr;
  std::shared_ptr<ArtifactZip> archive_;
  void remember();
  bool remember_, english_, runAfterInspect_ = false, experiment_ = false;
  QList<QPainterPath> routes_;
  QVariantList library_, hierarchy_;
  QVariantMap preferences_;
  bool load(const QDir& root, const QStringList& path);
  void fail(const QString& message);
  void startRequest(QProcess& task, const QStringList& args,
                    const QJsonObject& input) const;
  void call(Request request, const QString& name, const QJsonObject& input);
  void complete(int code);
  void status();
  void updateRun(const QJsonObject& run, const QJsonObject& reply);

  DesktopChannel accounts_, decisions_;
  QJsonObject translations_;
  QDir root_;
  QStringList path_;
  QString project_, error_;
  QVariantMap graph_;
  QString cli_, revision_, run_id_, state_;
  QVariantMap activity_, counts_;
  QProcess process_;
  QTimer poll_;
  Request request_ = Request::None;
  qint64 start_ = 0, end_ = 0;
  bool stopping_ = false;
};

}  // namespace tsugumi::qt
