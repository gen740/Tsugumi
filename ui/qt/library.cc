#include <QCoreApplication>
#include <QDesktopServices>
#include <QDirIterator>
#include <QJsonArray>
#include <QJsonDocument>
#include <QKeySequence>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QWindow>

#include "session.hh"

namespace tsugumi::qt {
namespace {
auto DemoRoot(bool english) -> QDir {
  auto base = qEnvironmentVariable("TSUGUMI_DEMOS_DIR");
  if (base.isEmpty())
    base = QCoreApplication::applicationDirPath() + "/../share/tsugumi/demos";
  return QDir(base + (english ? "/en" : "/ja"));
}

// Populate an owned sibling first. A failed copy never touches an existing
// project.
auto CopyTree(const QDir& src, const QDir& dest) -> bool {
  QDirIterator it(src.absolutePath(),
                  QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden,
                  QDirIterator::Subdirectories);
  while (it.hasNext()) {
    const auto info = it.nextFileInfo();
    const auto target = dest.filePath(src.relativeFilePath(info.filePath()));
    if (info.isSymLink()) return false;
    if (info.isDir()) {
      if (!dest.mkpath(target)) return false;
    } else if (!info.isFile() || !QFile::copy(info.filePath(), target) ||
               !QFile::setPermissions(
                   target, info.permissions() | QFileDevice::WriteOwner)) {
      return false;
    }
  }
  return dest.exists("tsugumi.json");
}
auto Preferences() -> QSettings {
  return QSettings(
      QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation) +
          "/desktop.ini",
      QSettings::IniFormat);
}
}  // namespace

auto Session::loadPreferences() -> QVariantMap {
  return Preferences().value("interface").toMap();
}

auto Session::preferredLanguage() -> QString {
  return loadPreferences().value("language").toString();
}

QString Session::shortcut(int key, int modifiers) const {
  if (key == Qt::Key_unknown || (key >= Qt::Key_Shift && key <= Qt::Key_Alt))
    return {};
  auto combo = QKeyCombination::fromCombined(key | modifiers);
  return QKeySequence(combo).toString(QKeySequence::PortableText);
}

void Session::prefer(const QString& name, const QVariant& value) {
  preferences_.insert(name, value);
  if (remember_) {
    auto settings = Preferences();
    auto updated = settings.value("interface").toMap();
    updated.insert(name, value);
    settings.setValue("interface", updated);
  }
  emit preferencesChanged();
}

auto Session::recents() const -> QVariantList {
  return remember_ ? Preferences().value("recents").toList() : QVariantList{};
}

void Session::remember() {
  auto list = recents();
  list.removeIf(
      [&](const QVariant& v) { return v.toMap()["path"] == directory(); });
  list.prepend(QVariantMap{{"name", project_},
                           {"path", directory()},
                           {"opened", QDateTime::currentMSecsSinceEpoch()}});
  Preferences().setValue("recents", list.mid(0, 50));
  emit recentsChanged();
}

void Session::forget(const QStringList& paths) {
  if (!remember_) return;
  auto list = recents();
  list.removeIf([&](const QVariant& v) {
    return paths.contains(v.toMap()["path"].toString());
  });
  Preferences().setValue("recents", list);
  emit recentsChanged();
}

auto Session::age(qint64 timestamp) const -> QString {
  const auto s = (QDateTime::currentMSecsSinceEpoch() - timestamp) / 1000;
  if (s < 60) return label("たった今");
  if (s < 3600)
    return label("{0} 分前").replace("{0}", QString::number(s / 60));
  if (s < 86400)
    return label("{0} 時間前").replace("{0}", QString::number(s / 3600));
  return label("{0} 日前").replace("{0}", QString::number(s / 86400));
}

auto Session::projectsFolder() const -> QUrl {
  return QUrl::fromLocalFile(qEnvironmentVariable(
      "TSUGUMI_PROJECTS_DIR",
      QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation) +
          "/Tsugumi"));
}

auto Session::demos() const -> QVariantList {
  QFile file(DemoRoot(english_).filePath("index.json"));
  if (!file.open(QIODevice::ReadOnly)) return {};
  return QJsonDocument::fromJson(file.readAll())
      .object()["demos"]
      .toArray()
      .toVariantList();
}

void Session::copyDemo(const QString& id) {
  if (busy() || active()) return;
  const auto catalog = demos();
  for (const auto& item : catalog) {
    const auto demo = item.toMap();
    if (demo["id"] != id) continue;
    const auto name = demo["path"].toString();
    if (name.isEmpty() || name == "." || name == ".." || name.contains('/') ||
        name.contains('\\'))
      break;
    const auto source = QDir(DemoRoot(english_).filePath(name));
    QDir parent(projectsFolder().toLocalFile());
    if (!parent.mkpath(".")) break;
    QTemporaryDir stage(parent.filePath(".tsugumi-XXXXXX"));
    if (!stage.isValid() || !CopyTree(source, QDir(stage.path()))) break;
    auto target = parent.filePath(name);
    for (int i = 2; parent.exists(target); ++i)
      target = parent.filePath(name + "-" + QString::number(i));
    if (!parent.rename(stage.path(), target)) break;
    stage.setAutoRemove(false);
    open(QUrl::fromLocalFile(target));
    return;
  }
  fail(label("失敗") + " · " + id);
}

void Session::create(const QUrl& url) {
  if (!canConnect() || busy() || active() || !url.isLocalFile()) return;
  const auto path = url.toLocalFile();
  if (QFileInfo::exists(path)) {
    fail(label("同じ名前のフォルダがすでにあります。"));
    return;
  }
  const QJsonObject request{{"path", path},
                            {"create", true},
                            {"browser", false},
                            {"hold_only", true}};
  call(Request::Create, {"call", "ShowRequest",
                         QString::fromUtf8(QJsonDocument(request).toJson(
                             QJsonDocument::Compact))});
}

void Session::newWindow(const QString& path) {
  QStringList args{"--language", english_ ? "en" : "ja"};
  const QUrl url(path);
  if (!path.isEmpty()) args << (url.isLocalFile() ? url.toLocalFile() : path);
  if (!QProcess::startDetached(QCoreApplication::applicationFilePath(), args))
    fail(label("失敗"));
}

void Session::openFolder(const QString& path) {
  if (QFileInfo(path).isDir())
    QDesktopServices::openUrl(QUrl::fromLocalFile(path));
}

auto Session::home() -> bool {
  if (busy() || active()) return false;
  graph_.clear();
  routes_.clear();
  library_.clear();
  path_.clear();
  hierarchy_.clear();
  project_.clear();
  revision_.clear();
  dismiss();
  updateRun({}, {});
  emit graphChanged();
  emit recentsChanged();
  return true;
}

auto Session::navigate(const QString& target) -> bool {
  if (target == scope()) return true;
  if (target.isEmpty()) return load(root_, {});
  for (const auto& item : std::as_const(hierarchy_))
    if (item.toMap()["scope"] == target) return load(root_, target.split('/'));
  return false;
}
}  // namespace tsugumi::qt
