#include "AppStorage.h"
#include "WindowsWindowSize.h"

#include <QDebug>
#include <QGuiApplication>
#include <QScreen>
#include <QTemporaryDir>
#include <QWindow>
#include <windows.h>

int main(int argc, char **argv) {
    QGuiApplication app(argc, argv);
    QTemporaryDir directory;
    if (!directory.isValid() || !AppStorage::initializePortable(directory.path()).isEmpty()) {
        qCritical() << "Could not isolate window placement settings";
        return 1;
    }

    QWindow window;
    window.setFlags(Qt::Window | Qt::WindowTitleHint | Qt::WindowSystemMenuHint |
                    Qt::WindowMinMaxButtonsHint);
    const auto workArea = window.screen()->availableGeometry();
    window.setGeometry(QRect(workArea.topLeft() + QPoint(24, 24), QSize(440, 560)));
    window.show();
    QCoreApplication::processEvents();
    const auto normalSize = window.size();
    const auto normalPosition = window.position();
    const auto handle = reinterpret_cast<HWND>(window.winId());
    WindowsWindowSize::track(&window);

    auto check = [&](const char *action, Qt::WindowState state, bool maximized) {
        QCoreApplication::processEvents();
        if (window.windowState() != state) {
            qCritical() << action << "did not set the window state:" << window.windowState();
            return false;
        }
        window.hide();
        const auto placement = WindowsWindowSize::restore(QSize(1280, 720));
        window.setVisible(true);
        if (placement.maximized != maximized || placement.size != normalSize ||
            placement.position != normalPosition) {
            qCritical() << action << "saved the wrong placement:" << placement.maximized << placement.size
                        << placement.position.value_or(QPoint());
            return false;
        }
        return true;
    };

    window.showMaximized();
    if (!check("Qt maximize", Qt::WindowMaximized, true)) {
        return 1;
    }
    window.showFullScreen();
    if (!check("Fullscreen from maximized", Qt::WindowFullScreen, true)) {
        return 1;
    }
    window.showNormal();
    if (!check("Qt restore", Qt::WindowNoState, false)) {
        return 1;
    }
    SendMessageW(handle, WM_NCLBUTTONDBLCLK, HTCAPTION, 0);
    if (!check("Title bar double-click", Qt::WindowMaximized, true)) {
        return 1;
    }
    SendMessageW(handle, WM_SYSCOMMAND, SC_RESTORE, 0);
    if (!check("Windows restore", Qt::WindowNoState, false)) {
        return 1;
    }
    SendMessageW(handle, WM_SYSCOMMAND, SC_MAXIMIZE, 0);
    window.showMinimized();
    return check("Minimize after Windows maximize", Qt::WindowMinimized, true) ? 0 : 1;
}
