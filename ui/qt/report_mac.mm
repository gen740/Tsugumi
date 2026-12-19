#import <AppKit/AppKit.h>
#import <WebKit/WebKit.h>

#include <QPointer>
#include <QQuickWindow>

#include "report.hh"

using tsugumi::qt::NativeReport;

@interface ReportNavigation : NSObject <WKNavigationDelegate> {
 @public
  QPointer<NativeReport> owner;
}
@end

@implementation ReportNavigation
- (void)webView:(WKWebView*)view
    decidePolicyForNavigationAction:(WKNavigationAction*)action
                    decisionHandler:(void (^)(WKNavigationActionPolicy))decide {
  const bool initial = action.navigationType == WKNavigationTypeOther &&
      action.targetFrame.isMainFrame && [action.request.URL.scheme isEqualToString:@"about"];
  decide(initial ? WKNavigationActionPolicyAllow : WKNavigationActionPolicyCancel);
}
- (void)webView:(WKWebView*)view didFinishNavigation:(WKNavigation*)navigation {
  if (owner) emit owner->loaded();
}
- (void)webViewWebContentProcessDidTerminate:(WKWebView*)view {
  if (owner) emit owner->failed();
}
@end

namespace tsugumi::qt {
namespace {
class WebKitView final : public NativeReport::View {
 public:
  WebKitView(NativeReport* item, const QString& html) {
    NSView* parent = (__bridge NSView*)reinterpret_cast<void*>(item->window()->winId());
    auto* config = [[WKWebViewConfiguration alloc] init];
    config.websiteDataStore = WKWebsiteDataStore.nonPersistentDataStore;
    config.defaultWebpagePreferences.allowsContentJavaScript = NO;
    // As in SwiftUI, an isolated client script prevents speculative
    // connections on a click before the navigation delegate gets control.
    auto* script = [[WKUserScript alloc]
        initWithSource:@"for (const type of ['click','auxclick','submit']) {"
                           "document.addEventListener(type,e=>{"
                           "if(type==='submit'||e.target?.closest?.('a,area'))e.preventDefault();},true);}"
                           "document.addEventListener('DOMContentLoaded',()=>{"
                           "for(const el of document.querySelectorAll('a,area,form,[formaction]'))"
                           "for(const attr of ['href','xlink:href','ping','action','formaction'])el.removeAttribute(attr);});"
        injectionTime:WKUserScriptInjectionTimeAtDocumentStart
        forMainFrameOnly:NO inContentWorld:WKContentWorld.defaultClientWorld];
    [config.userContentController addUserScript:script];
    view_ = [[WKWebView alloc] initWithFrame:NSZeroRect configuration:config];
    guard_ = [[ReportNavigation alloc] init];
    guard_->owner = item;
    view_.navigationDelegate = guard_;
    view_.allowsLinkPreview = NO;
    [parent addSubview:view_];
    auto* rules = @"[{\"trigger\":{\"url-filter\":\".*\"},\"action\":{\"type\":\"block\"}},"
                     "{\"trigger\":{\"url-filter\":\"^data:\"},\"action\":{\"type\":\"ignore-previous-rules\"}},"
                     "{\"trigger\":{\"url-filter\":\"^about:\"},\"action\":{\"type\":\"ignore-previous-rules\"}}]";
    __weak WKWebView* weak = view_;
    __weak ReportNavigation* delegate = guard_;
    auto* page = html.toNSString();
    [WKContentRuleListStore.defaultStore compileContentRuleListForIdentifier:@"Tsugumi.Qt.StaticReport"
        encodedContentRuleList:rules completionHandler:^(WKContentRuleList* list, NSError*) {
      WKWebView* current = weak;
      ReportNavigation* navigation = delegate;
      if (!current || !navigation || !navigation->owner) return;
      if (!list) {
        emit navigation->owner->failed();
        return;
      }
      [current.configuration.userContentController addContentRuleList:list];
      [current loadHTMLString:page baseURL:nil];
    }];
  }
  ~WebKitView() override {
    guard_->owner.clear();
    view_.navigationDelegate = nil;
    [view_ stopLoading];
    [view_ removeFromSuperview];
  }
  void place(QRect bounds) override {
    auto* parent = view_.superview;
    const auto y = parent.isFlipped ? bounds.y() :
        parent.bounds.size.height - bounds.y() - bounds.height();
    view_.frame = NSMakeRect(bounds.x(), y, bounds.width(), bounds.height());
  }
 private:
  WKWebView* view_;
  ReportNavigation* guard_;
};
}  // namespace

std::unique_ptr<NativeReport::View> EmbedReport(NativeReport* item,
                                                const QString& page) {
  return std::make_unique<WebKitView>(item, page);
}
}  // namespace tsugumi::qt
