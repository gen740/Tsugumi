#include <qtwebenginequickglobal.h>

#include <QBuffer>
#include <QQuickWebEngineProfile>
#include <QWebEngineUrlRequestInfo>
#include <QWebEngineUrlRequestInterceptor>
#include <QWebEngineUrlRequestJob>
#include <QWebEngineUrlScheme>
#include <QWebEngineUrlSchemeHandler>

#include "report.hh"

namespace tsugumi::qt {
namespace {
const QUrl kPage("tsugumi-report:/index.html");

// This profile belongs to one preview only. The view never receives an
// HTTP or file origin. The interceptor can run on Chromium's IO thread.
class EmbeddedOnly final : public QWebEngineUrlRequestInterceptor {
 public:
  using QWebEngineUrlRequestInterceptor::QWebEngineUrlRequestInterceptor;
  void interceptRequest(QWebEngineUrlRequestInfo& request) override {
    const bool main = request.resourceType() ==
                      QWebEngineUrlRequestInfo::ResourceTypeMainFrame;
    const auto url = request.requestUrl();
    if (main ? url != kPage : url.scheme() != "data") request.block(true);
  }
};
}  // namespace

// Serving an in-memory device also supports reports above Chromium's
// data URL size limit. Never write the artifact to a temporary directory.
class ReportSource : public QWebEngineUrlSchemeHandler {
  Q_OBJECT
 public:
  Q_INVOKABLE QUrl prepare(QObject* object, const QString& html) {
    auto* profile = qobject_cast<QQuickWebEngineProfile*>(object);
    if (!profile || !profile->isOffTheRecord()) return {};
    if (!profile->urlSchemeHandler("tsugumi-report")) {
      profile->setUrlRequestInterceptor(new EmbeddedOnly(profile));
      profile->installUrlSchemeHandler("tsugumi-report", this);
    }
    data_ = StaticHtml(html).toUtf8();
    return kPage;
  }
  void requestStarted(QWebEngineUrlRequestJob* job) override {
    if (job->requestUrl() != kPage || job->requestMethod() != "GET")
      return job->fail(QWebEngineUrlRequestJob::RequestDenied);
    auto* buffer = new QBuffer(job);
    buffer->setData(data_);
    buffer->open(QIODevice::ReadOnly);
    job->reply("text/html", buffer);
  }

 private:
  QByteArray data_;
};

void InitializeReportEngine() {
  QWebEngineUrlScheme scheme("tsugumi-report");
  scheme.setSyntax(QWebEngineUrlScheme::Syntax::Path);
  QWebEngineUrlScheme::registerScheme(scheme);
  QtWebEngineQuick::initialize();
}

void RegisterReportEngine() {
  qmlRegisterType<ReportSource>("Tsugumi.Desktop", 1, 0, "ReportSource");
}
}  // namespace tsugumi::qt

#include "report_linux.moc"
