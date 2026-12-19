#pragma once

#include <QQuickItem>
#include <QUrl>
#include <memory>

namespace tsugumi::qt {
void InitializeReportEngine();
void RegisterReportEngine();
QUrl ReportComponent();
QString StaticHtml(const QString& html);

#if defined(Q_OS_MACOS) || defined(Q_OS_WIN)
// This child covers only the preview area. The owning Loader is destroyed
// on source view, a changed selection, or a closed artifact browser.
class NativeReport : public QQuickItem {
  Q_OBJECT
  Q_PROPERTY(QString html READ html WRITE setHtml NOTIFY htmlChanged)
 public:
  NativeReport();
  ~NativeReport() override;
  QString html() const { return html_; }
  void setHtml(const QString& value);
  class View {
   public:
    virtual ~View() = default;
    virtual void place(QRect bounds) = 0;
  };
 signals:
  void htmlChanged();
  void loaded();
  void failed();

 private:
  void sync();
  QString html_;
  QRect bounds_;
  std::unique_ptr<View> view_;
  QMetaObject::Connection frame_;
};
std::unique_ptr<NativeReport::View> EmbedReport(NativeReport* item,
                                                const QString& page);
#endif
}  // namespace tsugumi::qt
