#include "SleepTimerController.h"
#include <QCoreApplication>
#include <QDebug>

/** 定时停止播放、曲终停止同步播放服务、自动过渡防冲突回归。 */
int main(int argc, char **argv) {
    QCoreApplication application(argc, argv);
    int testCount = 0;
    bool passed = true;
    const auto check = [&](bool value, const char *name) {
        ++testCount;
        if (!value) {
            qCritical() << "Sleep timer test failed:" << name;
            passed = false;
        }
    };

    int pauses = 0;
    bool playerPauseAfterTrack = false;
    int pauseAfterTrackCalls = 0;

    SleepTimerController timer;
    timer.setCallbacks(
        [&] { ++pauses; },
        [&](bool enabled) {
            playerPauseAfterTrack = enabled;
            ++pauseAfterTrackCalls;
        });

    // 1. 普通倒计时模式（未勾选播完当前歌曲）：归零后立即暂停，不干预自动过渡。
    timer.setFinishCurrentTrack(false);
    timer.observePlayback(true, true, 1, 0, 90 * 1000);
    timer.startMinutes(15);
    check(timer.active() && timer.mode() == SleepTimerController::Mode::Countdown && !playerPauseAfterTrack,
          "startMinutes enters countdown mode without arming after-track pause");
    check(timer.badgeText() == QStringLiteral("15:00"), "15 minute badge formats as 15:00");
    timer.advanceMs(65 * 1000);
    check(timer.badgeText() == QStringLiteral("13:55"), "countdown decrements accurately");
    timer.advanceMs(14 * 60 * 1000);
    check(!timer.active() && pauses == 1 && !playerPauseAfterTrack,
          "countdown expiry pauses immediately when finishCurrentTrack is off");

    // 2. 勾选「定时结束后播完当前歌曲再停止」：
    //    倒计时剩余 > 15 秒时不提前抑制自动过渡；进入最后 15 秒且早于曲终时提前抑制自动过渡；
    //    归零后进入 AfterTrack 等待曲终（badgeText 为空，用跳动省略号代替剩余时长）。
    timer.setFinishCurrentTrack(true);
    timer.observePlayback(true, true, 3, 0, 120 * 1000);
    timer.startMinutes(1);
    check(!playerPauseAfterTrack, "long countdown does not prematurely disable automatic transition");
    timer.advanceMs(50 * 1000); // 剩 10 秒，曲目还剩 120 秒
    check(playerPauseAfterTrack, "last 15s before track end arms pauseAfterTrack to guard transition");
    timer.advanceMs(10 * 1000); // 归零
    check(timer.active() && timer.waitingForTrackEnd() && timer.badgeText().isEmpty() && pauses == 1 &&
              playerPauseAfterTrack,
          "expiry enters AfterTrack waiting state with empty badgeText and armed player guard");

    // 播放服务侧在曲终完成暂停并递增 sleepStopSerial 后，控制器归位且不再重复 pause，自动过渡解除抑制。
    timer.observePlayback(true, false, 4, 1, 0);
    check(!timer.active() && !timer.waitingForTrackEnd() && pauses == 1 && !playerPauseAfterTrack,
          "service sleepStopSerial completes timer without duplicate pause and disarms guard");

    // 3. 兜底路径：若仅 endSerial 递增（直连无 sleepStopSerial 场景），控制器主动调用暂停。
    timer.observePlayback(true, true, 5, 1, 60 * 1000);
    timer.startMinutes(1);
    timer.advanceMs(60 * 1000);
    check(timer.waitingForTrackEnd() && playerPauseAfterTrack, "re-enters AfterTrack waiting state");
    timer.observePlayback(true, true, 6, 1, 0);
    check(!timer.active() && pauses == 2 && !playerPauseAfterTrack,
          "endSerial fallback pauses playback and disarms guard");

    // 4. 勾选「播完当前歌曲再停止」但到点时已暂停：直接停止。
    timer.observePlayback(true, false, 6, 1, 50 * 1000);
    timer.startMinutes(1);
    timer.advanceMs(60 * 1000);
    check(!timer.active() && pauses == 3 && !playerPauseAfterTrack,
          "expiry stops immediately when playback is already paused");

    // 5. 等待曲终期间取消定时会立即解除播放核心的曲终停止标志，恢复自动过渡。
    timer.observePlayback(true, true, 7, 1, 90 * 1000);
    timer.startMinutes(1);
    timer.advanceMs(60 * 1000);
    check(timer.waitingForTrackEnd() && playerPauseAfterTrack, "waitingForTrackEnd arms guard before cancel");
    timer.cancel();
    check(!timer.active() && !playerPauseAfterTrack && pauseAfterTrackCalls > 0,
          "cancel resets timer and restores automatic transition");

    if (!passed) {
        return 1;
    }
    qInfo().noquote() << "Sleep timer checks passed (" << testCount << "assertions )";
    return 0;
}
