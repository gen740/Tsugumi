#import <AppKit/AppKit.h>

#include <QWindow>

// Qt's expanded client area leaves the centered document title above the
// Quick scene. Keep it in the Window menu, with only the breadcrumb on screen.
void ConfigureTitleBar(QWindow* window) {
  NSView* view = (__bridge NSView*)reinterpret_cast<void*>(window->winId());
  NSWindow* frame = view.window;
  frame.titleVisibility = NSWindowTitleHidden;
  frame.titlebarAppearsTransparent = YES;
  frame.titlebarSeparatorStyle = NSTitlebarSeparatorStyleNone;
  frame.toolbarStyle = NSWindowToolbarStyleUnified;
  frame.toolbar = [[NSToolbar alloc] initWithIdentifier:@"Tsugumi.Main"];
  frame.toolbar.visible = YES;
}
