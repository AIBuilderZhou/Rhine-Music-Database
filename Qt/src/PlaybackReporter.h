#pragma once
#include "MusicApi.h"
#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <functional>

/**
 * 平台无关的在线播放记录与听歌时长上报追踪器。
 *
 * 仅在真实播放活跃时按单调时钟累计时长，屏蔽暂停、缓冲、拖动与休眠跳变，
 * 并在达到有效阈值后通过插件 operation `playbackReport` 同步生命周期事件。
 */
class PlaybackReporter : public QObject {
    Q_OBJECT
  public:
    struct Clock {
        std::function<qint64()> monotonicMs;
        std::function<qint64()> epochMs;
    };

    static constexpr qint64 StartReportDelayMs = 3000;
    static constexpr qint64 ProgressReportIntervalMs = 30000;
    static constexpr qint64 StateDebounceMs = 2000;
    static constexpr qint64 MaxTickDeltaMs = 2000;
    static constexpr qint64 RateLimitCooldownMs = 300000;

    PlaybackReporter(Host *host, MusicApi *api, QObject *parent = nullptr);

    void setClock(Clock clock);
    void beginTrack(const QJsonObject &track, const QJsonObject &audio, const QString &collectionKey,
                    bool collectionTemporary, const QString &mode, bool trial, bool cached,
                    bool alternative, bool reload = false);
    void onTick(const QJsonObject &state, bool loading, bool failed, const QString &mode,
                bool ending = false);
    void onSeek(double positionMs);
    void onModeChanged(const QString &mode);
    void onTrackFinished(const QString &reason, double finalPositionMs = -1.0);
    void resetSession();
    void flush(bool waitForCompletion = false, int timeoutMs = 1500, bool finishActive = false);

    int inFlightCount() const { return m_inFlightCount; }
    QString currentSessionId() const { return m_sessionId; }
    QString currentPlayId() const { return m_playId; }
    qint64 listenedMs() const { return m_listenedMs; }

    static QJsonObject parseCollectionSource(const QString &collectionKey, bool temporary);
    static QString generateSessionId();

  signals:
    void inFlightCleared();

  private:
    bool syncAccountScope();
    void beginReportSegment();
    bool canReport() const;
    void applyCooldown(qint64 durationMs);
    int resolvedTotalSeconds() const;
    int resolvedPlayedSeconds(int totalSeconds) const;
    int resolvedProgressSeconds(int totalSeconds) const;
    void sendReport(const QString &event, bool playing, const QString &reason = {});

    Host *m_host = nullptr;
    MusicApi *m_api = nullptr;
    Clock m_clock;
    QString m_sessionId;
    quint64 m_sessionGeneration = 0;
    int m_accountEpoch = -1;
    QByteArray m_accountScope;
    QHash<QByteArray, qint64> m_cooldowns;
    QString m_playId;
    QJsonObject m_track;
    QJsonObject m_audio;
    QJsonObject m_source;
    QString m_mode = QStringLiteral("all");
    bool m_active = false;
    bool m_trial = false;
    bool m_startReported = false;
    bool m_finishReported = false;
    bool m_wasPlaying = false;
    bool m_hasPendingState = false;
    qint64 m_listenedMs = 0;
    qint64 m_sinceLastProgressMs = 0;
    qint64 m_lastTickMonoMs = -1;
    qint64 m_pendingStateAtMonoMs = 0;
    qint64 m_startedAtMs = 0;
    double m_lastPositionMs = 0.0;
    double m_lastDurationMs = 0.0;
    int m_inFlightCount = 0;
};
