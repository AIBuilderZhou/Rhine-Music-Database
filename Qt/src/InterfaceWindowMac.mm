#include "InterfaceWindowMac.h"
#import <AppKit/AppKit.h>
#include <QGuiApplication>
#include <QWindow>

namespace {
NSWindow *nativeMacWindow(QWindow *window) {
    if (!window || QGuiApplication::platformName() != QLatin1String("cocoa")) {
        return nil;
    }
    NSView *view = (__bridge NSView *)reinterpret_cast<void *>(window->winId());
    if (!view) {
        return nil;
    }
    return view.window;
}
} // namespace

/** 无窗口的测试控制器只保留辅助身份，不占据 Dock 或参与被测的调度组。 */
void configureTestControllerAsAccessory() {
    [NSApp setActivationPolicy:NSApplicationActivationPolicyAccessory];
}

/** 配置 macOS 主窗口为标准无边框透明顶栏 */
void configureMacImmersiveWindow(QWindow *window) {
    NSWindow *nsWindow = nativeMacWindow(window);
    if (!nsWindow) {
        return;
    }
    nsWindow.titleVisibility = NSWindowTitleHidden;
    nsWindow.titlebarAppearsTransparent = YES;
}

/** 同步 macOS 主窗口外观与当前明暗主题 */
void updateMacWindowAppearance(QWindow *window, bool dark) {
    NSWindow *nsWindow = nativeMacWindow(window);
    if (!nsWindow) {
        return;
    }
    NSAppearanceName targetName = dark ? NSAppearanceNameDarkAqua : NSAppearanceNameAqua;
    if (nsWindow.appearance && [nsWindow.appearance.name isEqualToString:targetName]) {
        return;
    }
    nsWindow.appearance = [NSAppearance appearanceNamed:targetName];
}
