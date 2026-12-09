#include "PlaybackReporter.h"
#include "PlaybackQueue.h"
#include "ProviderRegistry.h"
#include <QDateTime>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QPointer>
#include <QRandomGenerator>
#include <QTimer>
#include <QUuid>
#include <algorithm>
#include <cmath>
#include <memory>

namespace {
PlaybackReporter::Clock defaultClock() {
    auto elapsed = std::make_shared<QElapsedTimer>();
    elapsed->start();
    return PlaybackReporter::Clock{
        [elapsed]() { return elapsed->elapsed(); },
        []() { return QDateTime::currentMSecsSinceEpoch(); },
    };
}

QJsonObject compactTrack(const QJsonObject &track) {
    auto compact = track;
    compact.remove(QStringLiteral("wiki"));
    compact.remove(QStringLiteral("description"));
    return compact;
}

QJsonObject compactAudio(const QJsonObject &audio, bool cached, bool alternative) {
    QJsonObject result;
    for (const auto &key : {"qualityId", "tier", "providerTier", "level", "format", "type", "extName"}) {
        if (audio.contains(key) && !audio[key].isNull()) {
            result[key] = audio[key];
        }
    }
    if (audio.contains(QStringLiteral("bitrate"))) {
        result[QStringLiteral("bitrate")] = audio[QStringLiteral("bitrate")];
    }
    if (audio.contains(QStringLiteral("br"))) {
        result[QStringLiteral("br")] = audio[QStringLiteral("br")];
    }
    result[QStringLiteral("cached")] = cached;
    result[QStringLiteral("alternative")] = alternative;
    return result;
}

QString normalizePlayMode(const QString &mode) {
    if (mode == QLatin1String("one") || mode == QLatin1String("shuffle") ||
        mode == QLatin1String("off")) {
        return mode;
    }
    return QStringLiteral("all");
}
} // namespace

PlaybackReporter::PlaybackReporter(Host *host, MusicApi *api, QObject *parent)
    : QObject(parent), m_host(host), m_api(api), m_clock(defaultClock()) {
}

void PlaybackReporter::setClock(Clock clock) {
    if (clock.monotonicMs && clock.epochMs) {
        m_clock = std::move(clock);
    }
}

QString PlaybackReporter::generateSessionId() {
    static constexpr char Alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    QString id;
    id.reserve(12);
    auto *rng = QRandomGenerator::global();
    for (int i = 0; i < 12; ++i) {
        id.append(QLatin1Char(Alphabet[rng->bounded(36)]));
    }
    return id;
}

QJsonObject PlaybackReporter::parseCollectionSource(const QString &collectionKey, bool temporary) {
    QJsonObject source{{QStringLiteral("kind"), QStringLiteral("other")},
                       {QStringLiteral("temporary"), temporary}};
    if (collectionKey.isEmpty()) {
        return source;
    }
    source[QStringLiteral("key")] = collectionKey;
    if (collectionKey == QLatin1String("archive:source:1")) {
        source[QStringLiteral("kind")] = QStringLiteral("liked");
        return source;
    }
    if (collectionKey.startsWith(QLatin1String("archive:source:"))) {
        return source;
    }
    const auto parts = collectionKey.split(QLatin1Char(':'));
    if (parts.size() >= 3) {
        const auto kind = parts.at(1);
        const auto id = parts.at(2);
        if ((kind == QLatin1String("playlist") || kind == QLatin1String("album") ||
             kind == QLatin1String("artist")) &&
            !id.isEmpty()) {
            source[QStringLiteral("kind")] = kind;
            source[QStringLiteral("id")] = id;
        }
    }
    return source;
}

void PlaybackReporter::beginTrack(const QJsonObject &track, const QJsonObject &audio,
                                  const QString &collectionKey, bool collectionTemporary,
                                  const QString &mode, bool trial, bool cached, bool alternative,
                                  bool reload) {
    if (!m_host || !m_api) {
        return;
    }
    const auto trackIdentity = PlaybackQueue::identity(track);
    if (reload && m_active && !m_finishReported && m_trial == trial && !trackIdentity.isEmpty() &&
        PlaybackQueue::identity(m_track) == trackIdentity) {
        m_track = compactTrack(track);
        m_audio = compactAudio(audio, cached, alternative);
        m_mode = normalizePlayMode(mode);
        return;
    }

    if (m_active && !m_finishReported) {
        onTrackFinished(QStringLiteral("switched"));
    }

    syncAccountScope();
    m_track = compactTrack(track);
    m_audio = compactAudio(audio, cached, alternative);
    m_source = parseCollectionSource(collectionKey, collectionTemporary);
    m_mode = normalizePlayMode(mode);
    m_active = !m_track.isEmpty();
    m_trial = trial;
    m_lastPositionMs = 0.0;
    m_lastDurationMs = std::max(0.0, m_track[QStringLiteral("duration")].toDouble());
    beginReportSegment();
}

/** 宿主代数隔离回包，凭据作用域决定是否需要为当前曲目另开播放会话。 */
bool PlaybackReporter::syncAccountScope() {
    const bool authenticated = m_host->authenticated();
    const bool hasAccountScope = !m_accountScope.isEmpty();
    if (m_accountEpoch == m_host->epoch && authenticated == hasAccountScope) {
        return false;
    }

    m_accountEpoch = m_host->epoch;
    QByteArray scope;
    if (authenticated) {
        const auto &provider = m_api->provider;
        scope = provider.toUtf8() + ':' + m_host->cacheVariant(provider).toUtf8() + ':' +
                m_host->cacheScopeIdentity(provider);
    }
    if (m_accountScope == scope) {
        return false;
    }
    m_accountScope = std::move(scope);
    m_sessionId.clear();
    return true;
}

/** 只清理上报计时，保留当前音源、队列来源和播放器进度。 */
void PlaybackReporter::beginReportSegment() {
    if (m_sessionId.isEmpty()) {
        m_sessionId = generateSessionId();
        ++m_sessionGeneration;
    }
    m_playId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    m_startReported = false;
    m_finishReported = false;
    m_wasPlaying = false;
    m_hasPendingState = false;
    m_listenedMs = 0;
    m_sinceLastProgressMs = 0;
    m_lastTickMonoMs = m_clock.monotonicMs();
    m_pendingStateAtMonoMs = 0;
    m_startedAtMs = 0;
}

void PlaybackReporter::onTick(const QJsonObject &state, bool loading, bool failed, const QString &mode,
                              bool ending) {
    if (!m_active || !m_host) {
        return;
    }
    if (syncAccountScope()) {
        beginReportSegment();
    }

    m_mode = normalizePlayMode(mode);
    const qint64 nowMono = m_clock.monotonicMs();
    const qint64 nowEpoch = m_clock.epochMs();
    if (m_lastTickMonoMs < 0) {
        m_lastTickMonoMs = nowMono;
    }
    const qint64 rawDelta = std::max<qint64>(0, nowMono - m_lastTickMonoMs);
    m_lastTickMonoMs = nowMono;

    const bool playing = state[QStringLiteral("playing")].toBool();
    const bool buffering = state[QStringLiteral("buffering")].toBool();
    const bool activePlayback = playing && !buffering && !loading && !failed;

    // 换音质会先停掉旧音源，加载中的位置不能覆盖旧音源的结算进度。
    if (!loading) {
        if (state.contains(QStringLiteral("position"))) {
            m_lastPositionMs = std::max(0.0, state[QStringLiteral("position")].toDouble());
        }
        if (state[QStringLiteral("duration")].toDouble() > 0.0) {
            m_lastDurationMs = state[QStringLiteral("duration")].toDouble();
        }
    }

    const bool eligible = !m_trial && !m_host->offline && !m_accountScope.isEmpty();
    if (eligible && (activePlayback || (ending && m_wasPlaying && !loading && !failed))) {
        // 钳位单次帧间隔，避免系统休眠唤醒产生虚假听歌时长。
        const qint64 delta = std::min(rawDelta, MaxTickDeltaMs);
        m_listenedMs += delta;
        m_sinceLastProgressMs += delta;
        if (m_startedAtMs <= 0) {
            m_startedAtMs = std::max<qint64>(1, nowEpoch - delta);
        }
    }

    if (ending) {
        m_wasPlaying = false;
        m_hasPendingState = false;
        return;
    }

    if (loading || failed) {
        return;
    }

    if (!m_startReported) {
        if (activePlayback && m_listenedMs >= StartReportDelayMs && canReport()) {
            sendReport(QStringLiteral("start"), true);
            m_startReported = true;
            m_sinceLastProgressMs = 0;
            m_hasPendingState = false;
        }
    } else {
        if (m_wasPlaying != playing) {
            m_hasPendingState = false;
            sendReport(QStringLiteral("state"), playing);
        } else if (m_hasPendingState && (nowMono - m_pendingStateAtMonoMs) >= StateDebounceMs) {
            m_hasPendingState = false;
            sendReport(QStringLiteral("state"), playing);
        } else if (activePlayback && m_sinceLastProgressMs >= ProgressReportIntervalMs) {
            m_sinceLastProgressMs = 0;
            sendReport(QStringLiteral("progress"), true);
        }
    }

    m_wasPlaying = playing;
}

void PlaybackReporter::onSeek(double positionMs) {
    if (!m_active) {
        return;
    }
    m_lastPositionMs = std::max(0.0, positionMs);
    if (m_startReported) {
        m_hasPendingState = true;
        m_pendingStateAtMonoMs = m_clock.monotonicMs();
    }
}

void PlaybackReporter::onModeChanged(const QString &mode) {
    m_mode = normalizePlayMode(mode);
    if (!m_active) {
        return;
    }
    if (m_startReported) {
        m_hasPendingState = true;
        m_pendingStateAtMonoMs = m_clock.monotonicMs();
    }
}

void PlaybackReporter::onTrackFinished(const QString &reason, double finalPositionMs) {
    if (!m_active || m_finishReported) {
        return;
    }
    m_finishReported = true;
    m_active = false;
    m_hasPendingState = false;
    if (finalPositionMs >= 0.0) {
        m_lastPositionMs = finalPositionMs;
    }
    if (!canReport()) {
        return;
    }

    const int totalSeconds = resolvedTotalSeconds();
    const int playedSeconds = resolvedPlayedSeconds(totalSeconds);
    const bool naturalShortEnd = reason == QLatin1String("ended") && playedSeconds >= 1;
    if (playedSeconds < 3 && !naturalShortEnd) {
        return;
    }
    sendReport(QStringLiteral("finish"), false, reason);
}

void PlaybackReporter::resetSession() {
    m_active = false;
    m_finishReported = true;
    m_startReported = false;
    m_wasPlaying = false;
    m_hasPendingState = false;
    m_listenedMs = 0;
    m_sinceLastProgressMs = 0;
    m_startedAtMs = 0;
    m_playId.clear();
    m_sessionId.clear();
}

void PlaybackReporter::flush(bool waitForCompletion, int timeoutMs, bool finishActive) {
    if (finishActive && m_active && !m_finishReported) {
        onTrackFinished(QStringLiteral("stopped"));
    } else if (m_hasPendingState && m_active && m_startReported) {
        m_hasPendingState = false;
        sendReport(QStringLiteral("state"), m_wasPlaying);
    }

    if (!waitForCompletion || m_inFlightCount <= 0 || timeoutMs <= 0) {
        return;
    }

    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    connect(this, &PlaybackReporter::inFlightCleared, &loop, &QEventLoop::quit);
    connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    timer.start(timeoutMs);
    loop.exec(QEventLoop::ExcludeUserInputEvents);
}

bool PlaybackReporter::canReport() const {
    if (!m_host || !m_api || m_host->playbackConnection() || m_host->offline) {
        return false;
    }
    if (m_host->epoch != m_accountEpoch || m_accountScope.isEmpty() || !m_host->authenticated() ||
        m_trial || m_track.isEmpty()) {
        return false;
    }
    const auto trackProvider = m_track[QStringLiteral("provider")].toString();
    const auto activeProvider = trackProvider.isEmpty() ? m_api->provider : trackProvider;
    if (activeProvider.isEmpty() || activeProvider == QLatin1String("local") ||
        activeProvider != m_api->provider) {
        return false;
    }
    const auto operations =
        ProviderRegistry::instance().descriptor(activeProvider)[QStringLiteral("operations")].toObject();
    if (!operations[QStringLiteral("playbackReport")].toBool()) {
        return false;
    }
    return m_clock.monotonicMs() >= m_cooldowns.value(m_accountScope);
}

void PlaybackReporter::applyCooldown(qint64 durationMs) {
    const auto now = m_clock.monotonicMs();
    m_cooldowns.removeIf([now](QHash<QByteArray, qint64>::iterator entry) { return entry.value() <= now; });
    auto &deadline = m_cooldowns[m_accountScope];
    deadline = std::max(deadline, now + durationMs);
}

int PlaybackReporter::resolvedTotalSeconds() const {
    const double durationMs = m_lastDurationMs > 0.0
                                  ? m_lastDurationMs
                                  : std::max(0.0, m_track[QStringLiteral("duration")].toDouble());
    if (durationMs <= 0.0) {
        return 0;
    }
    return std::max(1, int(std::llround(durationMs / 1000.0)));
}

int PlaybackReporter::resolvedPlayedSeconds(int totalSeconds) const {
    const int seconds = int(m_listenedMs / 1000);
    return totalSeconds > 0 ? std::min(seconds, totalSeconds) : seconds;
}

int PlaybackReporter::resolvedProgressSeconds(int totalSeconds) const {
    const int seconds = std::max(0, int(std::floor(m_lastPositionMs / 1000.0)));
    return totalSeconds > 0 ? std::min(seconds, totalSeconds) : seconds;
}

void PlaybackReporter::sendReport(const QString &event, bool playing, const QString &reason) {
    if (!canReport()) {
        return;
    }

    const int totalSeconds = resolvedTotalSeconds();
    const int playedSeconds = resolvedPlayedSeconds(totalSeconds);
    const int progressSeconds = resolvedProgressSeconds(totalSeconds);
    const qint64 nowEpoch = m_clock.epochMs();
    const qint64 startedAt = m_startedAtMs > 0 ? m_startedAtMs : nowEpoch;

    QJsonObject payload{
        {QStringLiteral("event"), event},
        {QStringLiteral("playId"), m_playId},
        {QStringLiteral("sessionId"), m_sessionId},
        {QStringLiteral("track"), m_track},
        {QStringLiteral("audio"), m_audio},
        {QStringLiteral("source"), m_source},
        {QStringLiteral("playing"), playing},
        {QStringLiteral("playMode"), m_mode},
        {QStringLiteral("progressSeconds"), progressSeconds},
        {QStringLiteral("playedSeconds"), playedSeconds},
        {QStringLiteral("totalSeconds"), totalSeconds},
        {QStringLiteral("startedAtMs"), startedAt},
        {QStringLiteral("eventAtMs"), nowEpoch},
    };
    if (!reason.isEmpty()) {
        payload[QStringLiteral("reason")] = reason;
    }

    ++m_inFlightCount;
    QPointer<PlaybackReporter> self(this);
    const int requestEpoch = m_host->epoch;
    const auto requestScope = m_accountScope;
    const auto sessionGeneration = m_sessionGeneration;
    m_api->call(
        QStringLiteral("playbackReport"), QJsonArray{payload},
        [self, requestEpoch, requestScope, sessionGeneration](MusicReply reply) {
            if (!self) {
                return;
            }
            self->m_inFlightCount = std::max(0, self->m_inFlightCount - 1);
            if (self->m_inFlightCount == 0) {
                emit self->inFlightCleared();
            }
            if (!self || !self->m_host || self->m_host->epoch != requestEpoch ||
                self->m_accountScope != requestScope) {
                return;
            }
            if (reply.ok()) {
                const auto result = reply.value.toObject();
                const auto sid = result[QStringLiteral("sessionId")].toString();
                if (!sid.isEmpty() && !self->m_sessionId.isEmpty() &&
                    self->m_sessionGeneration == sessionGeneration) {
                    self->m_sessionId = sid;
                }
                if (result[QStringLiteral("reason")].toString() == QLatin1String("rate-limited")) {
                    self->applyCooldown(RateLimitCooldownMs);
                }
                return;
            }
            const int code = reply.failure[QStringLiteral("code")].toInt();
            const int upstreamCode = reply.failure[QStringLiteral("upstreamHttpStatus")].toInt();
            const qint64 retryAfterMs = qint64(reply.failure[QStringLiteral("retryAfterMs")].toDouble());
            if (code == 405 || code == 429 || code == 509 || upstreamCode == 405 || upstreamCode == 429 ||
                upstreamCode == 509 || retryAfterMs > 0) {
                const qint64 cooldown = std::max(RateLimitCooldownMs, retryAfterMs);
                self->applyCooldown(cooldown);
            }
        },
        [self]() { return bool(self); }, true);
}
