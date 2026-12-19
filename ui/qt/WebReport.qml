import QtQuick
import QtWebEngine
import Tsugumi.Desktop 1.0

WebEngineView {
    id: view
    property string html: ""
    property url page
    signal failed()
    signal loaded()
    ReportSource { id: documentSource }
    profile: WebEngineProfile { offTheRecord: true }
    settings.javascriptEnabled: false
    settings.javascriptCanOpenWindows: false
    settings.localContentCanAccessFileUrls: false
    settings.localContentCanAccessRemoteUrls: false
    settings.localStorageEnabled: false
    settings.dnsPrefetchEnabled: false
    settings.pluginsEnabled: false
    settings.autoLoadIconsForPage: false
    settings.errorPageEnabled: false
    settings.unknownUrlSchemePolicy: WebEngineSettings.DisallowUnknownUrlSchemes
    onHtmlChanged: {
        if (!html) { stop(); return }
        page = documentSource.prepare(profile,html)
        if (!page.toString()) { failed(); return }
        url = page
    }
    onNavigationRequested: request => {
        if (!request.isMainFrame || request.url.toString() !== page.toString() ||
            request.navigationType !== WebEngineNavigationRequest.OtherNavigation) request.reject()
    }
    onContextMenuRequested: request => request.accepted = true
    onLoadingChanged: info => {
        if (info.status === WebEngineView.LoadFailedStatus) failed()
        else if (info.status === WebEngineView.LoadSucceededStatus) loaded()
    }
    onRenderProcessTerminated: failed()
}
