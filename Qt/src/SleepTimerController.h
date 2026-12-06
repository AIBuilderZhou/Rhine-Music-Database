#pragma once
#include <QElapsedTimer>
#include <QObject>
#include <QString>
#include <QTimer>
#include <functional>

/**
 * 定时停止播放控制器：支持固定分钟倒计时，以及可选的到点后播完当前歌曲再停止。
 * 曲终停止状态同步到播放核心，确保独立播放服务下生效且不与自动过渡冲突。
 */
class SleepTimerController : public QObject {
    Q_OBJECT
  public:
    enum class Mode { Off, Countdown, AfterTrack };

    static constexpr int MinMinutes = 1;
    static constexpr int MaxMinutes = 999;
    static constexpr qint64 TransitionGuardMs = 15 * 1000;

    explicit SleepTimerController(QObject *parent = nullptr);

    void setCallbacks(std::function<void()> pausePlayback, std::function<void(bool)> setPauseAfterTrack);

    Mode mode() const {
        return m_mode;
    }
    bool active() const {
        return m_mode != Mode::Off;
    }
    bool waitingForTrackEnd() const {
        return m_mode == Mode::AfterTrack;
    }
    bool finishCurrentTrack() const {
        return m_finishCurrentTrack;
    }
    void setFinishCurrentTrack(bool enabled);

    int remainingSeconds() const;
    QString badgeText() const;
    QString statusMessage() const {
        return m_statusMessage;
    }
    void clearStatusMessage();

    void startMinutes(int minutes);
    void cancel();

    /// 在曲目播放状态、进度、结束序号或曲终停止序号变化时调用。
    void observePlayback(bool hasTrack, bool playing, qint64 endSerial, qint64 sleepStopSerial,
                         double remainingTrackMs);
    /// 推进内部倒计时（毫秒）；供定时器与单元测试共用。
    void advanceMs(qint64 elapsedMs);

    static QString formatCountdown(int totalSeconds);

  signals:
    void changed();

  private:
    void onTick();
    void triggerStop(bool invokePause = true);
    void setPlayerPauseAfterTrack(bool enabled);
    void syncTransitionGuard();
    void syncTimer();

    Mode m_mode = Mode::Off;
    bool m_finishCurrentTrack = false;
    bool m_playerPauseArmed = false;
    qint64 m_remainingMs = 0;
    qint64 m_anchorEndSerial = 0;
    qint64 m_anchorSleepStopSerial = 0;
    bool m_trackActive = false;
    bool m_trackPlaying = false;
    double m_trackRemainingMs = -1;
    int m_lastNotifiedSecond = -1;
    QString m_statusMessage;

    QTimer m_timer;
    QElapsedTimer m_clock;
    std::function<void()> m_pausePlayback;
    std::function<void(bool)> m_setPauseAfterTrack;
};
