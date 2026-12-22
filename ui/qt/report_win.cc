#include <windows.h>
#include <shlwapi.h>
#include <WebView2.h>
#include <wrl/client.h>

#include <QCoreApplication>
#include <QDir>
#include <QLibrary>
#include <QLibraryInfo>
#include <QPointer>
#include <QQuickWindow>
#include <QStandardPaths>
#include <QTimer>
#include <atomic>
#include <utility>

#include "report.hh"

namespace tsugumi::qt {
namespace {
using Microsoft::WRL::ComPtr;

// MinGW provides ComPtr but not WRL's event helper. Use the SDK's explicit
// IIDs, with one reference held by the caller until registration returns.
template <class Interface, class A, class B, class Fn>
class Handler final : public Interface {
 public:
  Handler(const IID& id, Fn fn) : id_(id), fn_(std::move(fn)) {}
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** result) override {
    if (!result) return E_POINTER;
    *result = nullptr;
    if (iid != IID_IUnknown && iid != id_) return E_NOINTERFACE;
    *result = static_cast<Interface*>(this);
    AddRef();
    return S_OK;
  }
  ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
  ULONG STDMETHODCALLTYPE Release() override {
    const auto n = --refs_;
    if (!n) delete this;
    return n;
  }
  HRESULT STDMETHODCALLTYPE Invoke(A a, B b) override { return fn_(a, b); }

 private:
  std::atomic<ULONG> refs_ = 1;
  IID id_;
  Fn fn_;
};

template <class I, class A, class B, class Fn>
auto MakeHandler(const IID& id, HRESULT (STDMETHODCALLTYPE I::*)(A, B), Fn fn) {
  ComPtr<I> ptr;
  ptr.Attach(new Handler<I, A, B, Fn>(id, std::move(fn)));
  return ptr;
}
#define WEB_CALLBACK(I, ...) MakeHandler(IID_##I, &I::Invoke, __VA_ARGS__).Get()

constexpr auto kReport = L"https://tsugumi.invalid/index.html";

template <class T>
bool IsReport(T* request) {
  LPWSTR uri = nullptr;
  if (FAILED(request->get_Uri(&uri))) return false;
  const bool page = uri && wcscmp(uri, kReport) == 0;
  CoTaskMemFree(uri);
  return page;
}

class EdgeView final : public QObject, public NativeReport::View {
 public:
  EdgeView(NativeReport* item, const QString& html)
      : item_(item), page_(html.toUtf8()) {
    QTimer::singleShot(0, this, [this] {
      if (FAILED(start())) emit item_->failed();
    });
  }
  ~EdgeView() override {
    if (controller_) controller_->Close();
  }
  void place(QRect rect) override {
    bounds_ = rect;
    if (!controller_) return;
    const auto scale = item_->window()->devicePixelRatio();
    const int x = qRound(rect.x() * scale), y = qRound(rect.y() * scale);
    controller_->put_Bounds({x, y, x + qRound(rect.width() * scale),
                             y + qRound(rect.height() * scale)});
    controller_->NotifyParentWindowPositionChanged();
  }

 private:
  HRESULT start() {
    // Load only from the distribution's Qt bin folder or beside the app.
    static const auto create = [] {
      for (const auto& dir : {QCoreApplication::applicationDirPath(),
                              QLibraryInfo::path(QLibraryInfo::BinariesPath)}) {
        auto fn = QLibrary::resolve(dir + "/WebView2Loader.dll",
                                    "CreateCoreWebView2EnvironmentWithOptions");
        if (fn)
          return reinterpret_cast<
              decltype(&CreateCoreWebView2EnvironmentWithOptions)>(fn);
      }
      return static_cast<decltype(&CreateCoreWebView2EnvironmentWithOptions)>(
          nullptr);
    }();
    if (!create) return E_FAIL;
    const auto folder =
        QDir::toNativeSeparators(
            QStandardPaths::writableLocation(QStandardPaths::CacheLocation) +
            "/WebView2")
            .toStdWString();
    return create(
        nullptr, folder.c_str(), nullptr,
        WEB_CALLBACK(ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler,
                     [self = QPointer<EdgeView>(this)](
                         HRESULT hr, ICoreWebView2Environment* env) {
                       if (self &&
                           (FAILED(hr) || !env || FAILED(self->attach(env))))
                         emit self->item_->failed();
                       return S_OK;
                     }));
  }

  HRESULT attach(ICoreWebView2Environment* env) {
    environment_ = env;
    ComPtr<ICoreWebView2Environment10> v10;
    ComPtr<ICoreWebView2ControllerOptions> options;
    if (FAILED(env->QueryInterface(
            IID_ICoreWebView2Environment10,
            reinterpret_cast<void**>(v10.GetAddressOf()))) ||
        FAILED(v10->CreateCoreWebView2ControllerOptions(&options)) ||
        FAILED(options->put_IsInPrivateModeEnabled(TRUE)))
      return E_FAIL;
    const auto parent = reinterpret_cast<HWND>(item_->window()->winId());
    return v10->CreateCoreWebView2ControllerWithOptions(
        parent, options.Get(),
        WEB_CALLBACK(ICoreWebView2CreateCoreWebView2ControllerCompletedHandler,
                     [self = QPointer<EdgeView>(this)](
                         HRESULT hr, ICoreWebView2Controller* control) {
                       if (!self) {
                         if (control) control->Close();
                       } else if (FAILED(hr) || !control ||
                                  FAILED(self->display(control)))
                         emit self->item_->failed();
                       return S_OK;
                     }));
  }

  HRESULT display(ICoreWebView2Controller* control) {
    controller_ = control;
    place(bounds_);
    ComPtr<ICoreWebView2> web;
    ComPtr<ICoreWebView2_22> filters;
    ComPtr<ICoreWebView2Settings> settings;
    if (FAILED(control->get_CoreWebView2(&web)) ||
        FAILED(web->get_Settings(&settings)) ||
        FAILED(settings->put_IsScriptEnabled(FALSE)) ||
        FAILED(settings->put_IsWebMessageEnabled(FALSE)) ||
        FAILED(settings->put_AreHostObjectsAllowed(FALSE)) ||
        FAILED(settings->put_AreDefaultContextMenusEnabled(FALSE)) ||
        FAILED(settings->put_AreDevToolsEnabled(FALSE)) ||
        FAILED(web->QueryInterface(
            IID_ICoreWebView2_22,
            reinterpret_cast<void**>(filters.GetAddressOf()))) ||
        FAILED(filters->AddWebResourceRequestedFilterWithRequestSourceKinds(
            L"*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL,
            COREWEBVIEW2_WEB_RESOURCE_REQUEST_SOURCE_KINDS_ALL)))
      return E_FAIL;
    EventRegistrationToken token{};
    const auto self = QPointer<EdgeView>(this);
    if (FAILED(web->add_WebResourceRequested(
            WEB_CALLBACK(
                ICoreWebView2WebResourceRequestedEventHandler,
                [self](auto*,
                       ICoreWebView2WebResourceRequestedEventArgs* event) {
                  return self ? self->respond(event) : E_ABORT;
                }),
            &token)) ||
        FAILED(web->add_NavigationStarting(
            WEB_CALLBACK(
                ICoreWebView2NavigationStartingEventHandler,
                [self](auto*, ICoreWebView2NavigationStartingEventArgs* nav) {
                  const bool allow = self && IsReport(nav) &&
                                     !std::exchange(self->started_, true);
                  return nav->put_Cancel(!allow);
                }),
            &token)) ||
        FAILED(web->add_FrameNavigationStarting(
            WEB_CALLBACK(
                ICoreWebView2NavigationStartingEventHandler,
                [](auto*, auto* nav) { return nav->put_Cancel(TRUE); }),
            &token)) ||
        FAILED(web->add_NewWindowRequested(
            WEB_CALLBACK(
                ICoreWebView2NewWindowRequestedEventHandler,
                [](auto*, auto* popup) { return popup->put_Handled(TRUE); }),
            &token)) ||
        FAILED(web->add_NavigationCompleted(
            WEB_CALLBACK(ICoreWebView2NavigationCompletedEventHandler,
                         [self](auto*, auto* event) {
                           BOOL ok = FALSE;
                           event->get_IsSuccess(&ok);
                           if (self && !std::exchange(self->finished_, true)) {
                             if (ok)
                               emit self->item_->loaded();
                             else
                               emit self->item_->failed();
                           }
                           return S_OK;
                         }),
            &token)))
      return E_FAIL;
    control->put_IsVisible(TRUE);
    return web->Navigate(kReport);
  }

  HRESULT respond(ICoreWebView2WebResourceRequestedEventArgs* event) {
    ComPtr<ICoreWebView2WebResourceRequest> request;
    ComPtr<ICoreWebView2WebResourceResponse> response;
    ComPtr<IStream> stream;
    if (SUCCEEDED(event->get_Request(&request)) && IsReport(request.Get()) &&
        !page_.isEmpty()) {
      stream.Attach(
          SHCreateMemStream(reinterpret_cast<const BYTE*>(page_.constData()),
                            static_cast<UINT>(page_.size())));
      page_.clear();
    }
    if (FAILED(environment_->CreateWebResourceResponse(
            stream.Get(), stream ? 200 : 403, stream ? L"OK" : L"Forbidden",
            L"Content-Type: text/html; charset=utf-8\r\nCache-Control: "
            L"no-store\r\nX-DNS-Prefetch-Control: off",
            &response)))
      return E_FAIL;
    return event->put_Response(response.Get());
  }

  NativeReport* item_;
  QByteArray page_;
  QRect bounds_;
  ComPtr<ICoreWebView2Environment> environment_;
  ComPtr<ICoreWebView2Controller> controller_;
  bool started_ = false, finished_ = false;
};
#undef WEB_CALLBACK
}  // namespace

std::unique_ptr<NativeReport::View> EmbedReport(NativeReport* item,
                                                const QString& page) {
  return std::make_unique<EdgeView>(item, page);
}
}  // namespace tsugumi::qt
