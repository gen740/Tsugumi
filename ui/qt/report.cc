#include "report.hh"

#include <QGuiApplication>
#include <QQuickWindow>

#include "session.hh"

namespace tsugumi::qt {
// Match ArtifactHTMLPreview.document. Only unambiguous comments, white
// space and a leading doctype may precede the policy. Never move markup
// ahead of it to preserve a malformed document's rendering mode.
QString StaticHtml(const QString& html) {
  static const QString meta = QStringLiteral(
      "<meta http-equiv=\"Content-Security-Policy\" content=\"default-src "
      "'none'; "
      "img-src data:; style-src 'unsafe-inline' data:; font-src data:; "
      "base-uri 'none'; form-action 'none'\"><meta charset=\"utf-8\">"
      "<meta http-equiv=\"x-dns-prefetch-control\" content=\"off\">");
  QStringView text(html);
  qsizetype at = 0;
  while (at < text.size()) {
    if (QStringView(u"\ufeff \t\n\r\f").contains(text[at])) {
      ++at;
    } else if (text.sliced(at).startsWith(u"<!--")) {
      const auto close = text.indexOf('>', at + 4);
      if (close < at + 6 || text.sliced(close - 2, 2) != u"--")
        return meta + html;
      at = close + 1;
    } else
      break;
  }
  if (text.sliced(at).startsWith(u"<!doctype", Qt::CaseInsensitive)) {
    const auto close = text.indexOf('>', at);
    if (close >= 0) return html.left(close + 1) + meta + text.sliced(close + 1);
  }
  return meta + html;
}

QUrl Session::reportView() const {
  const auto platform = QGuiApplication::platformName();
  if (platform == "offscreen" || platform == "minimal") return {};
  return ReportComponent();
}

QUrl ReportComponent() {
#if defined(Q_OS_MACOS) || defined(Q_OS_WIN)
  return QUrl("qrc:/NativeReportView.qml");
#else
  return QUrl("qrc:/WebReport.qml");
#endif
}

#if defined(Q_OS_MACOS) || defined(Q_OS_WIN)
void InitializeReportEngine() {}
void RegisterReportEngine() {
  qmlRegisterType<NativeReport>("Tsugumi.Desktop", 1, 0, "NativeReport");
}

NativeReport::NativeReport() {
  connect(this, &QQuickItem::windowChanged, this, [this](QQuickWindow* win) {
    disconnect(frame_);
    view_.reset();
    if (win) {
      frame_ = connect(win, &QQuickWindow::afterAnimating, this,
                       &NativeReport::sync);
      win->update();
    }
  });
  connect(this, &QQuickItem::visibleChanged, this, &NativeReport::sync);
}

NativeReport::~NativeReport() = default;

void NativeReport::setHtml(const QString& value) {
  if (html_ == value) return;
  html_ = value;
  view_.reset();
  emit htmlChanged();
  if (window()) window()->update();
}

void NativeReport::sync() {
  if (!isVisible() || !window() || html_.isEmpty()) {
    view_.reset();
    return;
  }
  const auto rect = mapRectToScene(boundingRect()).toAlignedRect();
  if (view_ && bounds_ == rect) return;
  bounds_ = rect;
  if (!view_) view_ = EmbedReport(this, StaticHtml(html_));
  if (view_) view_->place(rect);
}
#endif
}  // namespace tsugumi::qt
