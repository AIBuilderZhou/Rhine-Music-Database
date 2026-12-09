#include "ArchiveDoubleClick.h"
#include <QCoreApplication>
#include <QDebug>

/** 3D 资料库唱片 0.5s 单击反应引信与双击防冲突回归测试。 */
int main(int argc, char **argv) {
    QCoreApplication application(argc, argv);
    int testCount = 0;
    bool passed = true;
    const auto check = [&](bool value, const char *name) {
        ++testCount;
        if (!value) {
            qCritical() << "Archive double-click test failed:" << name;
            passed = false;
        }
    };

    constexpr int fuseMs = ArchiveDoubleClick::DefaultFuseMs;
    check(fuseMs == 500, "default single-click fuse duration is 0.5s (500ms)");

    // 1. 单击与双击同时开启（含单击=播放、双击=播放或详情）：
    //    引信期内第二次点击只触发一次双击，不触发单击，避免一次双击发起两次播放。
    {
        ArchiveDoubleClick detector;
        int singleTriggers = 0;
        int doubleTriggers = 0;
        const auto dispatch = [&](int target, qint64 nowMs, QPointF logicalPoint) {
            const auto outcome = detector.tap(target, nowMs, logicalPoint, fuseMs, 5., true);
            if (outcome == ArchiveDoubleClick::Outcome::SingleClick) {
                ++singleTriggers;
            } else if (outcome == ArchiveDoubleClick::Outcome::DoubleClick) {
                ++doubleTriggers;
            }
            return outcome;
        };

        check(dispatch(3, 1000, {200., 300.}) == ArchiveDoubleClick::Outcome::DeferSingleClick,
              "first tap defers single-click into 0.5s fuse");
        check(singleTriggers == 0 && doubleTriggers == 0,
              "first tap does not trigger playback before fuse expires");
        check(dispatch(3, 1499, {203., 304.}) == ArchiveDoubleClick::Outcome::DoubleClick,
              "second tap within 500ms and 5px logical distance triggers double-click");
        check(singleTriggers == 0 && doubleTriggers == 1,
              "double-click fires exactly once with zero single-click playback conflict");
    }

    // 2. 超过 0.5s 引信后第二次点击不再合并为双击，而是进入新的单击引信。
    {
        ArchiveDoubleClick detector;
        check(detector.tap(1, 1000, {100., 100.}, fuseMs, 5., true) ==
                  ArchiveDoubleClick::Outcome::DeferSingleClick,
              "first tap arms fuse");
        check(detector.tap(1, 1501, {100., 100.}, fuseMs, 5., true) ==
                  ArchiveDoubleClick::Outcome::DeferSingleClick,
              "tap after 500ms fuse starts a new fuse rather than double-click");
    }

    // 3. 点空白处清除候选后，再次点击同一张唱片不会误判为双击。
    {
        ArchiveDoubleClick detector;
        check(detector.tap(4, 1000, {120., 120.}, fuseMs, 5., true) ==
                  ArchiveDoubleClick::Outcome::DeferSingleClick,
              "first disc tap sets candidate");
        detector.clear();
        check(!detector.hasCandidate(), "clear removes double-click candidate");
        check(detector.tap(4, 1200, {120., 120.}, fuseMs, 5., true) ==
                  ArchiveDoubleClick::Outcome::DeferSingleClick,
              "tap after blank click does not trigger double-click");
    }

    // 4. 连续点击不同唱片或逻辑距离超过系统阈值，均不会误判为双击。
    {
        ArchiveDoubleClick detector;
        check(detector.tap(1, 1000, {100., 100.}, fuseMs, 5., true) ==
                  ArchiveDoubleClick::Outcome::DeferSingleClick,
              "tap disc 1");
        check(detector.tap(2, 1150, {100., 100.}, fuseMs, 5., true) ==
                  ArchiveDoubleClick::Outcome::DeferSingleClick,
              "tap disc 2 within 500ms is not a double-click on disc 1");
        check(detector.tap(2, 1300, {106., 100.}, fuseMs, 5., true) ==
                  ArchiveDoubleClick::Outcome::DeferSingleClick,
              "tap exceeding 5px logical distance is not a double-click");
    }

    // 5. 关闭双击动作时，单击不进入引信，零延迟直接触发。
    {
        ArchiveDoubleClick detector;
        check(detector.tap(0, 1000, {50., 50.}, fuseMs, 5., false) ==
                  ArchiveDoubleClick::Outcome::SingleClick,
              "disabled double-click fires single-click immediately");
        check(!detector.hasCandidate(), "disabled double-click leaves no pending candidate");
    }

    if (!passed) {
        return 1;
    }
    qInfo().noquote() << "Archive double-click checks passed (" << testCount << "assertions )";
    return 0;
}
