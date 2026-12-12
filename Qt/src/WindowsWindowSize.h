#pragma once

#include <QSize>
#include <QPoint>
#include <QRect>
#include <optional>

class QScreen;
class QWindow;

namespace WindowsWindowSize {
struct Placement {
    QSize size;
    std::optional<QPoint> position;
    bool maximized;
};
Placement restore(QSize defaultSize);
void track(QWindow *window, bool startMaximized = false);
QSize logicalClientSize(const QWindow &window);
QRect fitToWorkArea(QSize size, const QRect &work, std::optional<QPoint> offset = std::nullopt);
void moveToScreen(QWindow &window, QScreen &target);
void dragFromFullscreen(QWindow &window);
}
