#include "SleepTimerController.h"
#include <algorithm>

SleepTimerController::SleepTimerController(QObject *parent) : QObject(parent) {
    m_timer.setInterval(250);
    connect(&m_timer, &QTimer::timeout, this, &SleepTimerController::onTick);
}

void SleepTimerController::setCallbacks(std::function<void()> pausePlayback,
                                        std::function<void(bool)> setPauseAfterTrack) {
    m_pausePlayback = std::move(pausePlayback);
    m_setPauseAfterTrack = std::move(setPauseAfterTrack);
}

void SleepTimerController::setFinishCurrentTrack(bool enabled) {
    if (m_finishCurrentTrack == enabled) {
        return;
    }
    m_finishCurrentTrack = enabled;
    syncTransitionGuard();
    emit changed();
}

void SleepTimerController::clearStatusMessage() {
    if (m_statusMessage.isEmpty()) {
        return;
    }
    m_statusMessage.clear();
    emit changed();
}

int SleepTimerController::remainingSeconds() const {
    if (m_mode == Mode::Countdown) {
        return m_remainingMs > 0 ? int((m_remainingMs + 999) / 1000) : 0;
    }
    return -1;
}

QString SleepTimerController::formatCountdown(int totalSeconds) {
    const int clamped = std::max(0, totalSeconds);
    const int minutes = clamped / 60;
    const int seconds = clamped % 60;
    return QStringLiteral("%1:%2")
        .arg(minutes, 2, 10, QLatin1Char('0'))
        .arg(seconds, 2, 10, QLatin1Char('0'));
}

QString SleepTimerController::badgeText() const {
    if (m_mode != Mode::Countdown) {
        return {};
    }
    return formatCountdown(remainingSeconds());
}

void SleepTimerController::startMinutes(int minutes) {
    const int clamped = std::clamp(minutes, MinMinutes, MaxMinutes);
    m_mode = Mode::Countdown;
    m_remainingMs = qint64(clamped) * 60 * 1000;
    m_lastNotifiedSecond = remainingSeconds();
    m_statusMessage.clear();
    syncTransitionGuard();
    syncTimer();
    emit changed();
}

void SleepTimerController::cancel() {
    if (m_mode == Mode::Off) {
        setPlayerPauseAfterTrack(false);
        return;
    }
    m_mode = Mode::Off;
    m_remainingMs = 0;
    m_lastNotifiedSecond = -1;
    m_statusMessage.clear();
    setPlayerPauseAfterTrack(false);
    syncTimer();
    emit changed();
}

void SleepTimerController::observePlayback(bool hasTrack, bool playing, qint64 endSerial,
                                           qint64 sleepStopSerial, double remainingTrackMs) {
    m_trackActive = hasTrack;
    m_trackPlaying = playing;
    m_trackRemainingMs = hasTrack && remainingTrackMs >= 0. ? remainingTrackMs : -1.;
    if (m_mode == Mode::AfterTrack) {
        if (sleepStopSerial != m_anchorSleepStopSerial) {
            m_anchorSleepStopSerial = sleepStopSerial;
            m_anchorEndSerial = endSerial;
            // 播放服务侧已完成曲终暂停，界面侧同步归位即可。
            triggerStop(false);
            return;
        }
        if (endSerial != m_anchorEndSerial) {
            m_anchorEndSerial = endSerial;
            triggerStop(true);
            return;
        }
        return;
    }
    m_anchorEndSerial = endSerial;
    m_anchorSleepStopSerial = sleepStopSerial;
    syncTransitionGuard();
}

void SleepTimerController::onTick() {
    if (!m_clock.isValid()) {
        m_clock.start();
        return;
    }
    const qint64 elapsed = m_clock.restart();
    advanceMs(elapsed);
}

void SleepTimerController::advanceMs(qint64 elapsedMs) {
    if (elapsedMs <= 0 || m_mode != Mode::Countdown) {
        return;
    }
    m_remainingMs = std::max<qint64>(0, m_remainingMs - elapsedMs);
    if (m_remainingMs == 0) {
        if (m_finishCurrentTrack && m_trackActive && m_trackPlaying) {
            m_mode = Mode::AfterTrack;
            m_lastNotifiedSecond = -1;
            m_statusMessage = QStringLiteral("定时已到，等待当前歌曲播完后停止");
            setPlayerPauseAfterTrack(true);
            syncTimer();
            emit changed();
            return;
        }
        triggerStop(true);
        return;
    }
    syncTransitionGuard();
    const int currentSecond = remainingSeconds();
    if (currentSecond != m_lastNotifiedSecond) {
        m_lastNotifiedSecond = currentSecond;
        emit changed();
    }
}

void SleepTimerController::triggerStop(bool invokePause) {
    setPlayerPauseAfterTrack(false);
    if (invokePause && m_pausePlayback) {
        m_pausePlayback();
    }
    m_mode = Mode::Off;
    m_remainingMs = 0;
    m_lastNotifiedSecond = -1;
    m_statusMessage = QStringLiteral("定时已到，播放已暂停");
    syncTimer();
    emit changed();
}

void SleepTimerController::setPlayerPauseAfterTrack(bool enabled) {
    if (m_playerPauseArmed == enabled) {
        return;
    }
    m_playerPauseArmed = enabled;
    if (m_setPauseAfterTrack) {
        m_setPauseAfterTrack(enabled);
    }
}

void SleepTimerController::syncTransitionGuard() {
    if (m_mode == Mode::AfterTrack) {
        setPlayerPauseAfterTrack(true);
        return;
    }
    // 倒计时进入最后 15 秒且确定会在当前曲目播完前归零时，提前抑制自动过渡，避免曲尾抢跑混音切歌。
    const bool guard = m_mode == Mode::Countdown && m_finishCurrentTrack && m_trackActive && m_trackPlaying &&
                       m_remainingMs > 0 && m_remainingMs <= TransitionGuardMs &&
                       m_trackRemainingMs > double(m_remainingMs);
    setPlayerPauseAfterTrack(guard);
}

void SleepTimerController::syncTimer() {
    if (m_mode == Mode::Countdown) {
        m_clock.restart();
        if (!m_timer.isActive()) {
            m_timer.start();
        }
    } else {
        m_timer.stop();
        m_clock.invalidate();
    }
}
