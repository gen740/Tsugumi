// Exercise the platform renderer with a real display connection. The Nix
// sandbox has none, so its separate offscreen check covers the fallback.
#ifdef __APPLE__
#import <AppKit/AppKit.h>
#import <WebKit/WebKit.h>
#endif
#include <QGuiApplication>
#include <QQmlComponent>
#include <QQuickWindow>
#include <QScreen>
#include <QSignalSpy>
#include <QTest>

#include "report.hh"
#include "session.hh"

int main(int argc, char** argv) {
  using namespace tsugumi::qt;
  InitializeReportEngine();
  QGuiApplication app(argc, argv);
#ifdef __APPLE__
  [NSApp setActivationPolicy:NSApplicationActivationPolicyProhibited];
#endif
  Session session(true);
  InstallReportPreview();
  QQmlEngine engine;
  QQmlComponent component(&engine, session.reportView());
  if (component.isError()) {
    qCritical() << component.errors();
    return 1;
  }
  QQuickWindow window;
  window.setFlags(Qt::Tool | Qt::FramelessWindowHint |
                  Qt::WindowDoesNotAcceptFocus);
  window.resize(640, 360);
#ifdef __APPLE__
  window.setOpacity(0.0);
#endif
  std::unique_ptr<QQuickItem> item(
      qobject_cast<QQuickItem*>(component.create()));
  if (!item) return 1;
  item->setParentItem(window.contentItem());
  item->setSize(window.size());
  QSignalSpy loaded(item.get(), SIGNAL(loaded()));
  QSignalSpy failed(item.get(), SIGNAL(failed()));
  window.show();
  auto report = QStringLiteral(R"(<!doctype html><style>
body {margin:0;background:#fff;color:#1c293d;font:18px system-ui;}
header {border-top:8px solid #205039;padding:22px 30px;font-size:28px;font-weight:600}
section {display:grid;grid-template-columns:1fr 1fr}
article {background:#c5e8df;padding:28px 30px;} article+article {background:#b6cdfc}
b {display:block;font-size:40px}p {margin:26px 30px;}
</style><header>Quarterly report</header><section>
<article>North<b>1,234</b></article><article>South<b>576</b></article></section>
<p>Amounts by region</p><script>document.body.innerHTML='unexpected'</script>)");
  report += "<!--" + QString(2300000, 'x') + "-->";
  item->setProperty("html", report);
  if (!QTest::qWaitFor([&] { return !loaded.empty() || !failed.empty(); },
                       30000) ||
      !failed.empty()) {
    qCritical() << "HTML renderer failed";
    return 1;
  }
  QTest::qWait(350);
  QImage rendered;
#ifdef __APPLE__
  NSView* parent = (__bridge NSView*)reinterpret_cast<void*>(window.winId());
  WKWebView* web = nil;
  for (NSView* child in parent.subviews)
    if ([child isKindOfClass:WKWebView.class]) web = (WKWebView*)child;
  if (!web ||
      web.configuration.defaultWebpagePreferences.allowsContentJavaScript ||
      web.configuration.websiteDataStore.isPersistent)
    return 1;
  auto result = std::make_shared<QImage>();
  [web takeSnapshotWithConfiguration:nil
                   completionHandler:^(NSImage* image, NSError*) {
                     NSData* bytes = image.TIFFRepresentation;
                     *result = QImage::fromData(
                         static_cast<const uchar*>(bytes.bytes), bytes.length);
                   }];
  if (!QTest::qWaitFor([&] { return !result->isNull(); }, 10000)) return 1;
  rendered = *result;
#elif defined(_WIN32)
  rendered = window.screen()->grabWindow(window.winId()).toImage();
#else
  rendered = window.grabWindow();
#endif
  if (argc > 1 && !rendered.save(QString::fromLocal8Bit(argv[1]))) return 1;
  if (rendered.isNull()) return 1;
  const auto a =
      rendered.pixelColor(rendered.width() * 45 / 100, rendered.height() / 2);
  const auto b =
      rendered.pixelColor(rendered.width() * 90 / 100, rendered.height() / 2);
  if (!(a.green() > a.red() + 15 && a.green() > a.blue() &&
        b.blue() > b.green() + 15)) {
    qCritical() << "Missing CSS grid or script executed" << a << b;
    return 1;
  }
  item.reset();
#ifdef __APPLE__
  if (web.superview) return 1;
#endif
  qInfo() << "Native HTML grid, large document, script isolation and teardown "
             "passed";
  return 0;
}
