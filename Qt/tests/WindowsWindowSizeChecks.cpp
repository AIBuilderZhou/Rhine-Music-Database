#include "AppStorage.h"
#include "WindowsWindowSize.h"

#include <QDebug>
#include <QGuiApplication>
#include <QScreen>
#include <QTemporaryDir>
#include <QWindow>
#include <algorithm>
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
    const auto testSize = QSize(440, 560).boundedTo(workArea.size()).expandedTo(QSize(320, 540));
    const auto space = workArea.size() - testSize;
    const QPoint offset(std::clamp(space.width(), 0, 24), std::clamp(space.height(), 0, 24));
    window.setGeometry(QRect(workArea.topLeft() + offset, testSize));
    window.show();
    QCoreApplication::processEvents();
    const auto normalSize = window.size();
    const auto normalPosition = window.position();
    const auto handle = reinterpret_cast<HWND>(window.winId());
    if (WindowsWindowSize::logicalClientSize(window) != normalSize) {
        qCritical() << "Native client size disagrees with Qt logical size at DPR"
                    << window.devicePixelRatio() << WindowsWindowSize::logicalClientSize(window) << normalSize;
        return 1;
    }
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
    if (!check("Minimize after Windows maximize", Qt::WindowMinimized, true)) {
        return 1;
    }
    window.hide();

    const auto saved = WindowsWindowSize::restore(QSize(1280, 720));
    QWindow reopened;
    reopened.setFlags(window.flags());
    reopened.setGeometry(QRect(saved.position.value_or(workArea.topLeft()), saved.size));
    reopened.show();
    WindowsWindowSize::track(&reopened, saved.maximized);
    QCoreApplication::processEvents();
    if (reopened.windowState() != Qt::WindowMaximized ||
        !IsZoomed(reinterpret_cast<HWND>(reopened.winId()))) {
        qCritical() << "A saved maximized window did not reopen maximized";
        return 1;
    }
    reopened.hide();
    const auto placement = WindowsWindowSize::restore(QSize(1280, 720));
    if (!placement.maximized || placement.size != normalSize || placement.position != normalPosition) {
        qCritical() << "Reopening maximized overwrote the saved normal geometry";
        return 1;
    }
    return 0;
}
