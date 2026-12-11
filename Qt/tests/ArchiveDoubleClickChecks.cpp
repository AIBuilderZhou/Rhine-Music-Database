#include "ArchiveDoubleClick.h"
#include <QCoreApplication>
#include <QDebug>

int main(int argc, char **argv) {
    QCoreApplication application(argc, argv);
    bool passed = true;
    const auto check = [&](bool value, const char *name) {
        if (!value) {
            qCritical() << "Archive double-click test failed:" << name;
            passed = false;
        }
    };

    ArchiveDoubleClick detector;
    constexpr QPointF origin(100., 100.);
    check(!detector.tap(1, 2, 1000, origin, 400, 5, true), "first click executes the single action");
    check(detector.tap(1, 2, 1400, {103., 104.}, 400, 5, true), "second click at the system thresholds");
    check(!detector.tap(1, 2, 1450, origin, 400, 5, true), "third click starts a new pair");
    check(!detector.tap(1, 2, 1851, origin, 400, 5, true), "expired click executes the single action");
    check(!detector.tap(1, 2, 1900, {106., 100.}, 400, 5, true), "movement outside the system threshold");
    check(!detector.tap(1, 3, 1950, origin, 400, 5, true), "different disc in the same column");
    check(!detector.tap(2, 3, 2000, origin, 400, 5, true), "same disc index in a different column");
    detector.clear();
    check(!detector.tap(2, 3, 2050, origin, 400, 5, true), "blank click breaks the pair");
    check(!detector.tap(2, 3, 2100, origin, 400, 5, false), "disabled double-click executes single action");
    check(!detector.tap(2, 3, 2150, origin, 400, 5, true), "disabled click leaves no candidate");
    return passed ? 0 : 1;
}
