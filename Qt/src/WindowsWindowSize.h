#pragma once

#include <QSize>
#include <QPoint>
#include <optional>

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
}
