#include "AppStorage.h"
#include "MusicApi.h"
#include "MusicPlayer.h"
#include "PlaybackReporter.h"
#include "ProviderRegistry.h"
#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>

namespace {
bool waitFor(const auto &ready, int timeoutMs = 1500) {
    QElapsedTimer clock;
    clock.start();
    while (!ready() && clock.elapsed() < timeoutMs) {
        QCoreApplication::processEvents();
        QThread::msleep(1);
    }
    return ready();
}

QJsonObject makeTrack(const QString &provider, const QString &id, qint64 durationMs = 200000) {
    return QJsonObject{
        {QStringLiteral("provider"), provider},
        {QStringLiteral("kind"), QStringLiteral("song")},
        {QStringLiteral("id"), id},
        {QStringLiteral("key"), provider + QStringLiteral(":song:") + id},
        {QStringLiteral("title"), QStringLiteral("Track ") + id},
        {QStringLiteral("artist"), QStringLiteral("Artist")},
        {QStringLiteral("album"), QStringLiteral("Album")},
        {QStringLiteral("albumID"), QStringLiteral("9001")},
        {QStringLiteral("duration"), durationMs},
        {QStringLiteral("wiki"), QStringLiteral("should-be-stripped")},
        {QStringLiteral("description"), QStringLiteral("should-also-be-stripped")},
    };
}

QJsonObject makeAudio(const QString &level = QStringLiteral("exhigh"), qint64 br = 320000) {
    return QJsonObject{
        {QStringLiteral("url"), QStringLiteral("https://example.invalid/track.mp3")},
        {QStringLiteral("qualityId"), level},
        {QStringLiteral("tier"), QStringLiteral("hq")},
        {QStringLiteral("providerTier"), level},
        {QStringLiteral("level"), level},
        {QStringLiteral("bitrate"), br},
        {QStringLiteral("br"), br},
        {QStringLiteral("format"), QStringLiteral("mp3")},
    };
}

QJsonObject makeDescriptor(const QString &id, bool playbackReport) {
    QJsonObject operations{
        {QStringLiteral("playback"), true},
        {QStringLiteral("songs"), true},
    };
    if (playbackReport) {
        operations.insert(QStringLiteral("playbackReport"), true);
    }
    return QJsonObject{
        {QStringLiteral("schemaVersion"), 2},
        {QStringLiteral("apiVersion"), QStringLiteral("2.1")},
        {QStringLiteral("id"), id},
        {QStringLiteral("version"), QStringLiteral("1.0.0")},
        {QStringLiteral("display"),
         QJsonObject{{QStringLiteral("name"), id},
                     {QStringLiteral("label"), id.toUpper()},
                     {QStringLiteral("detail"), QStringLiteral("Fixture")}}},
        {QStringLiteral("operations"), operations},
        {QStringLiteral("capabilities"),
         QJsonObject{{QStringLiteral("playback"), true}, {QStringLiteral("account"), true}}},
        {QStringLiteral("media"),
         QJsonObject{{QStringLiteral("hosts"), QJsonArray{QStringLiteral("127.0.0.1")}},
                     {QStringLiteral("allowHttp"), true}}},
        {QStringLiteral("credentials"),
         QJsonObject{{QStringLiteral("namespace"), id},
                     {QStringLiteral("shape"), QStringLiteral("opaque")},
                     {QStringLiteral("auth"),
                      QJsonObject{{QStringLiteral("anyOf"),
                                   QJsonArray{QJsonObject{{QStringLiteral("cookie"),
                                                           QStringLiteral("SESSION")}}}}}}}},
    };
}

bool writeDescriptors(const QString &root) {
    const QString directory = root + QStringLiteral("/MusicBridge/plugins/descriptors");
    if (!QDir().mkpath(directory)) {
        return false;
    }
    for (const auto &[id, enabled] :
         std::vector<std::pair<QString, bool>>{{QStringLiteral("alpha"), true},
                                               {QStringLiteral("beta"), false}}) {
        QFile file(directory + QLatin1Char('/') + id + QStringLiteral(".json"));
        if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            return false;
        }
        file.write(QJsonDocument(makeDescriptor(id, enabled)).toJson(QJsonDocument::Indented));
    }
    return true;
}

QByteArray tinyWavResponse() {
    QByteArray wav(44 + 64, '\0');
    memcpy(wav.data(), "RIFF", 4);
    const quint32 fileSize = quint32(wav.size() - 8);
    memcpy(wav.data() + 4, &fileSize, 4);
    memcpy(wav.data() + 8, "WAVEfmt ", 8);
    const quint32 fmtSize = 16;
    memcpy(wav.data() + 16, &fmtSize, 4);
    const quint16 pcm = 1;
    const quint16 channels = 1;
    const quint32 sampleRate = 8000;
    const quint32 byteRate = 16000;
    const quint16 blockAlign = 2;
    const quint16 bitsPerSample = 16;
    memcpy(wav.data() + 20, &pcm, 2);
    memcpy(wav.data() + 22, &channels, 2);
    memcpy(wav.data() + 24, &sampleRate, 4);
    memcpy(wav.data() + 28, &byteRate, 4);
    memcpy(wav.data() + 32, &blockAlign, 2);
    memcpy(wav.data() + 34, &bitsPerSample, 2);
    memcpy(wav.data() + 36, "data", 4);
    const quint32 dataSize = 64;
    memcpy(wav.data() + 40, &dataSize, 4);
    return "HTTP/1.1 200 OK\r\nContent-Type: audio/wav\r\nContent-Length: " +
           QByteArray::number(wav.size()) + "\r\nConnection: close\r\n\r\n" + wav;
}
} // namespace

int main(int argc, char **argv) {
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
        qputenv("QT_QPA_PLATFORM", "offscreen");
    }
    QGuiApplication application(argc, argv);

    int testCount = 0;
    bool passed = true;
    const auto check = [&](bool value, const char *name) {
        ++testCount;
        if (!value) {
            qCritical() << "Playback report test failed:" << name;
            passed = false;
        }
    };

    QTemporaryDir root;
    check(root.isValid() && AppStorage::initializePortable(root.path()).isEmpty() &&
              writeDescriptors(root.path()),
          "isolated test root and plugin descriptors initialize cleanly");
    if (!passed) {
        return 1;
    }

#if defined(Q_OS_WIN) || defined(Q_OS_LINUX)
#ifdef Q_OS_WIN
    const auto credentialPath = AppStorage::dataDirectory() + QStringLiteral("/account.dpapi");
#else
    const auto credentialPath = AppStorage::dataDirectory() + QStringLiteral("/account.credential");
#endif
    const QByteArray credentialMarker("existing credential fixture");
    {
        QFile file(credentialPath);
        if (!file.open(QIODevice::WriteOnly) || file.write(credentialMarker) != credentialMarker.size()) {
            return 1;
        }
    }
    // 单独验证 Host 构造时的隔离，不依赖 CTest 的进程级保护。平台文件位于临时目录。
    qunsetenv("RHINE_DISABLE_PLATFORM_CREDENTIALS");
    const auto platformCredentialPreserved = [&] {
        QFile file(credentialPath);
        return file.open(QIODevice::ReadOnly) && file.readAll() == credentialMarker;
    };
#endif
    Host host(root.path(), true);
    ProviderRegistry::instance().load(
        root.path(), QJsonArray{QJsonObject{{QStringLiteral("manifest"), makeDescriptor(QStringLiteral("alpha"), true)}},
                                QJsonObject{{QStringLiteral("manifest"), makeDescriptor(QStringLiteral("beta"), false)}}});
    host.offline = false;
    host.setProvider(QStringLiteral("alpha"));
    host.acceptCookies(QStringLiteral("[\"SESSION=token-1\"]"), host.epoch, {}, QStringLiteral("alpha"));
    check(host.authenticated(), "fixture alpha account authenticates");
#if defined(Q_OS_WIN) || defined(Q_OS_LINUX)
    check(platformCredentialPreserved(), "fixture login preserves the platform credential file");
#endif

    MusicApi api(&host);
    api.provider = QStringLiteral("alpha");

    QVector<QJsonObject> reports;
    QString nextReplyReason;
    int failNextReportCode = 0;
    host.fixture = [&](const QString &route, const QJsonObject &params) {
        if (route != QLatin1String("/native/alpha/playbackReport")) {
            return QJsonObject{{"body", QJsonObject{{"code", 500}}}};
        }
        const auto payload = params[QStringLiteral("args")].toArray().first().toObject();
        reports.append(payload);
        if (failNextReportCode > 0) {
            const int code = failNextReportCode;
            failNextReportCode = 0;
            return QJsonObject{{"body", QJsonObject{{"code", code}, {"message", QStringLiteral("限流")}}}};
        }
        QJsonObject value{{QStringLiteral("reported"), true},
                          {QStringLiteral("sessionId"), payload[QStringLiteral("sessionId")]}};
        if (!nextReplyReason.isEmpty()) {
            value.insert(QStringLiteral("reason"), nextReplyReason);
            nextReplyReason.clear();
        }
        return QJsonObject{{"body", QJsonObject{{"code", 200}, {"value", value}}}};
    };

    qint64 monoMs = 10000;
    qint64 epochMs = 1700000000000LL;
    PlaybackReporter reporter(&host, &api);
    reporter.setClock({[&] { return monoMs; }, [&] { return epochMs; }});
    const auto advance = [&](qint64 deltaMs) {
        monoMs += deltaMs;
        epochMs += deltaMs;
    };

    const auto tickState = [](bool playing, double positionMs, double durationMs = 200000.0,
                              bool buffering = false) {
        return QJsonObject{
            {QStringLiteral("playing"), playing},
            {QStringLiteral("buffering"), buffering},
            {QStringLiteral("position"), positionMs},
            {QStringLiteral("duration"), durationMs},
        };
    };

    // 1. 完整生命周期：暂停态恢复 -> <3s 不上报 -> 满 3s start -> 满 30s progress -> 暂停 state
    //    -> 连续 seek 防抖 -> 切模式 state -> 自然播完 finish -> 二次 finish 幂等去重
    const auto track1 = makeTrack(QStringLiteral("alpha"), QStringLiteral("101"), 200000);
    reporter.beginTrack(track1, makeAudio(), QStringLiteral("alpha:playlist:555"), false,
                        QStringLiteral("all"), false, false, false);
    const QRegularExpression sessionPattern(QStringLiteral("^[A-Z0-9]{12}$"));
    check(sessionPattern.match(reporter.currentSessionId()).hasMatch(),
          "sessionId matches 12-char uppercase alphanumeric contract");
    const auto session1 = reporter.currentSessionId();
    const auto playId1 = reporter.currentPlayId();

    advance(5000);
    reporter.onTick(tickState(false, 0.0), false, false, QStringLiteral("all"));
    check(waitFor([&] { return true; }, 10) && reports.isEmpty() && reporter.listenedMs() == 0,
          "paused restore does not accrue listened time or send start");

    for (int i = 1; i <= 2; ++i) {
        advance(1000);
        reporter.onTick(tickState(true, double(i * 1000)), false, false, QStringLiteral("all"));
    }
    QCoreApplication::processEvents();
    check(reports.isEmpty(), "playing under 3s does not report start");

    advance(1000);
    reporter.onTick(tickState(true, 3000.0), false, false, QStringLiteral("all"));
    check(waitFor([&] { return reports.size() == 1; }), "3s active playback emits start");
    check(!reports.isEmpty() && reports.last()[QStringLiteral("event")] == QLatin1String("start") &&
              reports.last()[QStringLiteral("sessionId")] == session1 &&
              reports.last()[QStringLiteral("playId")] == playId1 &&
              reports.last()[QStringLiteral("playedSeconds")].toInt() == 3 &&
              reports.last()[QStringLiteral("source")].toObject()[QStringLiteral("kind")] ==
                  QLatin1String("playlist") &&
              reports.last()[QStringLiteral("source")].toObject()[QStringLiteral("id")] ==
                  QLatin1String("555") &&
              !reports.last()[QStringLiteral("track")].toObject().contains(QStringLiteral("wiki")),
          "start payload contains normalized source, ids, and compact track");

    // 再播放 30 秒（每次推进 1 秒避免触发休眠跳变钳位）
    for (int i = 4; i <= 33; ++i) {
        advance(1000);
        reporter.onTick(tickState(true, double(i * 1000)), false, false, QStringLiteral("all"));
    }
    check(waitFor([&] { return reports.size() == 2; }) &&
              reports.last()[QStringLiteral("event")] == QLatin1String("progress") &&
              reports.last()[QStringLiteral("playedSeconds")].toInt() == 33,
          "30s active playback emits progress heartbeat with exact playedSeconds");

    // 暂停后经过 60 秒不应累加听歌时长，只立即发一次暂停 state
    advance(500);
    reporter.onTick(tickState(false, 33000.0), false, false, QStringLiteral("all"));
    check(waitFor([&] { return reports.size() == 3; }) &&
              reports.last()[QStringLiteral("event")] == QLatin1String("state") &&
              !reports.last()[QStringLiteral("playing")].toBool(),
          "pausing emits state(playing=false)");
    advance(60000);
    reporter.onTick(tickState(false, 33000.0), false, false, QStringLiteral("all"));
    QCoreApplication::processEvents();
    check(reports.size() == 3 && reporter.listenedMs() == 33000,
          "staying paused for 60s accrues zero listening time");

    // 恢复播放后连续多次 seek，仅防抖合并为一次 state 且不虚增时长
    advance(1000);
    reporter.onTick(tickState(true, 33500.0), false, false, QStringLiteral("all"));
    check(waitFor([&] { return reports.size() == 4; }) &&
              reports.last()[QStringLiteral("event")] == QLatin1String("state") &&
              reports.last()[QStringLiteral("playing")].toBool(),
          "resuming emits state(playing=true)");
    reporter.onSeek(120000.0);
    advance(500);
    reporter.onTick(tickState(true, 120500.0), false, false, QStringLiteral("all"));
    reporter.onSeek(150000.0);
    advance(1000);
    reporter.onTick(tickState(true, 151000.0), false, false, QStringLiteral("all"));
    QCoreApplication::processEvents();
    check(reports.size() == 4, "seek state changes wait for debounce window");
    advance(1500);
    reporter.onTick(tickState(true, 152500.0), false, false, QStringLiteral("all"));
    check(waitFor([&] { return reports.size() == 5; }) &&
              reports.last()[QStringLiteral("event")] == QLatin1String("state") &&
              reports.last()[QStringLiteral("progressSeconds")].toInt() == 152,
          "debounced seek emits one consolidated state event without inflating played time");

    // 切换播放模式触发防抖 state
    reporter.onModeChanged(QStringLiteral("shuffle"));
    advance(2000);
    reporter.onTick(tickState(true, 154500.0), false, false, QStringLiteral("shuffle"));
    check(waitFor([&] { return reports.size() == 6; }) &&
              reports.last()[QStringLiteral("playMode")] == QLatin1String("shuffle"),
          "mode change updates playMode in debounced state");

    // 2. 休眠/唤醒单次大跨度 tick 钳位 <= 2000ms
    const qint64 beforeJumpMs = reporter.listenedMs();
    advance(600000);
    reporter.onTick(tickState(true, 156500.0), false, false, QStringLiteral("shuffle"));
    check(reporter.listenedMs() - beforeJumpMs == PlaybackReporter::MaxTickDeltaMs,
          "sleep/wake tick delta clamps to MaxTickDeltaMs");

    // 结束曲目并验证 finish 幂等去重
    advance(500);
    reporter.onTick(tickState(false, 200000.0, 200000.0), false, false, QStringLiteral("shuffle"), true);
    reporter.onTrackFinished(QStringLiteral("ended"), 200000.0);
    reporter.onTrackFinished(QStringLiteral("ended"), 200000.0);
    check(waitFor([&] { return reports.size() == 7; }) &&
              reports.last()[QStringLiteral("event")] == QLatin1String("finish") &&
              reports.last()[QStringLiteral("reason")] == QLatin1String("ended") &&
              reports.last()[QStringLiteral("playedSeconds")].toInt() == 41,
          "natural completion sends a single finish report with exact playedSeconds");

    // 3. 快速切歌 (<3s) 零上报，极短曲目 (2s) 自然播完仍正常上报 finish
    const int beforeQuickSkip = reports.size();
    reporter.beginTrack(makeTrack(QStringLiteral("alpha"), QStringLiteral("102"), 180000), makeAudio(),
                        QStringLiteral("archive:source:1"), false, QStringLiteral("shuffle"), false, false,
                        false);
    check(reporter.currentSessionId() == session1 && reporter.currentPlayId() != playId1,
          "switching tracks preserves sessionId and rotates playId");
    advance(1500);
    reporter.onTick(tickState(true, 1500.0, 180000.0), false, false, QStringLiteral("shuffle"));
    reporter.onTrackFinished(QStringLiteral("switched"), 1500.0);
    QCoreApplication::processEvents();
    check(reports.size() == beforeQuickSkip, "quick skip under 3s sends zero network reports");

    reporter.beginTrack(makeTrack(QStringLiteral("alpha"), QStringLiteral("103"), 2000), makeAudio(),
                        QStringLiteral("archive:source:1"), false, QStringLiteral("one"), false, false,
                        false);
    advance(1000);
    reporter.onTick(tickState(true, 1000.0, 2000.0), false, false, QStringLiteral("one"));
    advance(1000);
    reporter.onTick(tickState(false, 2000.0, 2000.0), false, false, QStringLiteral("one"), true);
    reporter.onTrackFinished(QStringLiteral("ended"), 2000.0);
    check(waitFor([&] { return reports.size() == beforeQuickSkip + 1; }) &&
              reports.last()[QStringLiteral("event")] == QLatin1String("finish") &&
              reports.last()[QStringLiteral("playedSeconds")].toInt() == 2 &&
              reports.last()[QStringLiteral("source")].toObject()[QStringLiteral("kind")] ==
                  QLatin1String("liked"),
          "short 2s track finishing naturally still submits finish with liked source");

    // 4. reload == true（换音质/流恢复）保留 playId 与已累计时长，不重复发 start
    const int beforeReload = reports.size();
    reporter.beginTrack(makeTrack(QStringLiteral("alpha"), QStringLiteral("104"), 180000),
                        makeAudio(QStringLiteral("standard"), 128000), QString(), false,
                        QStringLiteral("all"), false, false, false);
    const auto playId104 = reporter.currentPlayId();
    for (int i = 1; i <= 3; ++i) {
        advance(1000);
        reporter.onTick(tickState(true, double(i * 1000), 180000.0), false, false, QStringLiteral("all"));
    }
    check(waitFor([&] { return reports.size() == beforeReload + 1; }), "track 104 reports start");
    reporter.beginTrack(makeTrack(QStringLiteral("alpha"), QStringLiteral("104"), 180000),
                        makeAudio(QStringLiteral("lossless"), 999000), QString(), false,
                        QStringLiteral("all"), false, true, false, true);
    check(reporter.currentPlayId() == playId104 && reporter.listenedMs() == 3000,
          "reload preserves playId and accumulated listened time");
    advance(1000);
    reporter.onTick(tickState(true, 4000.0, 180000.0), false, false, QStringLiteral("all"));
    QCoreApplication::processEvents();
    check(reports.size() == beforeReload + 1, "reload does not emit duplicate start");
    reporter.onTrackFinished(QStringLiteral("stopped"), 4000.0);
    check(waitFor([&] { return reports.size() == beforeReload + 2; }) &&
              reports.last()[QStringLiteral("reason")] == QLatin1String("stopped") &&
              reports.last()[QStringLiteral("audio")].toObject()[QStringLiteral("cached")].toBool() &&
              reports.last()[QStringLiteral("audio")].toObject()[QStringLiteral("level")] ==
                  QLatin1String("lossless"),
          "finish after reload reflects updated audio metadata and cached flag");
    reporter.resetSession();
    check(reporter.currentSessionId().isEmpty(), "resetSession clears sessionId after stop");

    // 5. 门控隔离：试听、本地、离线、未登录、未声明 playbackReport 的插件均不上报
    const int beforeGating = reports.size();
    reporter.beginTrack(makeTrack(QStringLiteral("alpha"), QStringLiteral("105"), 180000), makeAudio(),
                        QString(), false, QStringLiteral("all"), true, false, false);
    for (int i = 1; i <= 4; ++i) {
        advance(1000);
        reporter.onTick(tickState(true, double(i * 1000), 180000.0), false, false, QStringLiteral("all"));
    }
    reporter.onTrackFinished(QStringLiteral("ended"), 4000.0);

    reporter.beginTrack(makeTrack(QStringLiteral("local"), QStringLiteral("106"), 180000), makeAudio(),
                        QString(), false, QStringLiteral("all"), false, false, false);
    for (int i = 1; i <= 4; ++i) {
        advance(1000);
        reporter.onTick(tickState(true, double(i * 1000), 180000.0), false, false, QStringLiteral("all"));
    }
    reporter.onTrackFinished(QStringLiteral("ended"), 4000.0);

    host.offline = true;
    reporter.beginTrack(makeTrack(QStringLiteral("alpha"), QStringLiteral("107"), 180000), makeAudio(),
                        QString(), false, QStringLiteral("all"), false, false, false);
    for (int i = 1; i <= 4; ++i) {
        advance(1000);
        reporter.onTick(tickState(true, double(i * 1000), 180000.0), false, false, QStringLiteral("all"));
    }
    reporter.onTrackFinished(QStringLiteral("ended"), 4000.0);
    host.offline = false;

    host.setProvider(QStringLiteral("beta"));
    api.provider = QStringLiteral("beta");
    host.acceptCookies(QStringLiteral("[\"SESSION=token-b\"]"), host.epoch, {}, QStringLiteral("beta"));
    reporter.beginTrack(makeTrack(QStringLiteral("beta"), QStringLiteral("108"), 180000), makeAudio(),
                        QString(), false, QStringLiteral("all"), false, false, false);
    for (int i = 1; i <= 4; ++i) {
        advance(1000);
        reporter.onTick(tickState(true, double(i * 1000), 180000.0), false, false, QStringLiteral("all"));
    }
    reporter.onTrackFinished(QStringLiteral("ended"), 4000.0);
    QCoreApplication::processEvents();
    check(reports.size() == beforeGating,
          "trial, local, offline, and non-playbackReport providers emit zero reports");

    // 未登录态不上报
    host.setProvider(QStringLiteral("alpha"));
    api.provider = QStringLiteral("alpha");
    host.logout();
    reporter.beginTrack(makeTrack(QStringLiteral("alpha"), QStringLiteral("109"), 180000), makeAudio(),
                        QString(), false, QStringLiteral("all"), false, false, false);
    for (int i = 1; i <= 4; ++i) {
        advance(1000);
        reporter.onTick(tickState(true, double(i * 1000), 180000.0), false, false, QStringLiteral("all"));
    }
    reporter.onTrackFinished(QStringLiteral("ended"), 4000.0);
    QCoreApplication::processEvents();
    check(reports.size() == beforeGating, "logged-out alpha account emits zero reports");

    // 6. 限流冷却与来源解析覆盖
    host.acceptCookies(QStringLiteral("[\"SESSION=token-2\"]"), host.epoch, {}, QStringLiteral("alpha"));
    nextReplyReason = QStringLiteral("rate-limited");
    const int beforeCooldown = reports.size();
    reporter.beginTrack(makeTrack(QStringLiteral("alpha"), QStringLiteral("110"), 180000), makeAudio(),
                        QStringLiteral("alpha:album:888"), false, QStringLiteral("all"), false, false,
                        false);
    for (int i = 1; i <= 3; ++i) {
        advance(1000);
        reporter.onTick(tickState(true, double(i * 1000), 180000.0), false, false, QStringLiteral("all"));
    }
    check(waitFor([&] { return reports.size() == beforeCooldown + 1; }),
          "initial start triggers rate-limited response");
    advance(1000);
    reporter.onTick(tickState(true, 4000.0, 180000.0), false, false, QStringLiteral("all"));
    reporter.onTrackFinished(QStringLiteral("stopped"), 4000.0);
    QCoreApplication::processEvents();
    check(reports.size() == beforeCooldown + 1, "rate-limited cooldown blocks follow-up reports");
    advance(PlaybackReporter::RateLimitCooldownMs + 1000);

    const auto albumSource = PlaybackReporter::parseCollectionSource(QStringLiteral("alpha:album:77"), false);
    const auto artistSource = PlaybackReporter::parseCollectionSource(QStringLiteral("alpha:artist:88"), true);
    const auto likedSource = PlaybackReporter::parseCollectionSource(QStringLiteral("archive:source:1"), false);
    const auto otherSource = PlaybackReporter::parseCollectionSource(QStringLiteral("archive:source:2"), false);
    check(albumSource[QStringLiteral("kind")] == QLatin1String("album") &&
              albumSource[QStringLiteral("id")] == QLatin1String("77") &&
              !albumSource[QStringLiteral("temporary")].toBool() &&
              artistSource[QStringLiteral("kind")] == QLatin1String("artist") &&
              artistSource[QStringLiteral("id")] == QLatin1String("88") &&
              artistSource[QStringLiteral("temporary")].toBool() &&
              likedSource[QStringLiteral("kind")] == QLatin1String("liked") &&
              otherSource[QStringLiteral("kind")] == QLatin1String("other"),
          "collection source parser handles playlist, album, artist, liked, and temporary flags");

    // 7. 同一条音源切换、登录状态变化和异步回执的隔离。
    const auto scopedTrack = makeTrack(QStringLiteral("alpha"), QStringLiteral("111"), 180000);
    const auto beginScopedTrack = [&](bool trial = false, bool reload = false) {
        reporter.beginTrack(scopedTrack, makeAudio(), QStringLiteral("alpha:playlist:555"), false,
                            QStringLiteral("all"), trial, false, false, reload);
    };
    const auto listen = [&](int seconds, int position = 0) {
        for (int second = 1; second <= seconds; ++second) {
            advance(1000);
            reporter.onTick(tickState(true, position + second * 1000.0, 180000.0), false, false,
                            QStringLiteral("all"));
        }
        QCoreApplication::processEvents();
    };

    reporter.resetSession();
    const auto beforeTrial = reports.size();
    beginScopedTrack(true);
    listen(10);
    const auto previewPlayId = reporter.currentPlayId();
    beginScopedTrack(false, true);
    listen(1, 10000);
    check(reports.size() == beforeTrial && reporter.currentPlayId() != previewPlayId,
          "switching from trial to full audio excludes trial time and starts a new play");
    listen(2, 11000);
    check(reports.size() == beforeTrial + 1 && reports.last()["event"] == QLatin1String("start") &&
              reports.last()["playedSeconds"].toInt() == 3,
          "full audio reaches the threshold using only full playback");
    advance(1000);
    reporter.onTick(tickState(false, 0.0, 0.0), true, false, QStringLiteral("all"));
    beginScopedTrack(true, true);
    listen(5, 13000);
    reporter.onTrackFinished(QStringLiteral("ended"), 18000);
    QCoreApplication::processEvents();
    check(reports.size() == beforeTrial + 2 && reports.last()["event"] == QLatin1String("finish") &&
              reports.last()["playedSeconds"].toInt() == 3 &&
              reports.last()["progressSeconds"].toInt() == 13,
          "switching to trial settles full playback without reporting the trial segment");

    reporter.resetSession();
    host.logout();
    const auto beforeLogin = reports.size();
    beginScopedTrack();
    listen(12);
    const auto guestSessionId = reporter.currentSessionId();
    host.acceptCookies(QStringLiteral("[\"SESSION=login-during-track\"]"), host.epoch, {},
                       QStringLiteral("alpha"));
    host.bumpEpoch();
    listen(1, 12000);
    check(reports.size() == beforeLogin, "login does not report earlier guest listening time");
    listen(3, 13000);
    check(reports.size() == beforeLogin + 1 && reports.last()["event"] == QLatin1String("start") &&
              reports.last()["playedSeconds"].toInt() == 3 &&
              reports.last()["progressSeconds"].toInt() == 16 &&
              reports.last()["sessionId"].toString() != guestSessionId,
          "login starts a new report for the still-playing track after three fresh seconds");
    const auto loggedInPlayId = reporter.currentPlayId();
    host.bumpEpoch();
    listen(1, 16000);
    reporter.onTrackFinished(QStringLiteral("ended"), 180000);
    QCoreApplication::processEvents();
    check(reports.size() == beforeLogin + 2 && reports.last()["event"] == QLatin1String("finish") &&
              reports.last()["playedSeconds"].toInt() == 4 &&
              reports.last()["playId"].toString() == loggedInPlayId,
          "invalidating login requests for the same account preserves the active report and its finish");

    reporter.resetSession();
    beginScopedTrack();
    listen(3);
    const auto stoppedSessionId = reporter.currentSessionId();
    reporter.onTrackFinished(QStringLiteral("stopped"));
    check(reporter.inFlightCount() > 0, "old finish is pending when playback stops");
    reporter.resetSession();
    beginScopedTrack();
    const auto restartedSessionId = reporter.currentSessionId();
    QCoreApplication::processEvents();
    check(restartedSessionId != stoppedSessionId && reporter.currentSessionId() == restartedSessionId &&
              reporter.inFlightCount() == 0,
          "a delayed finish response cannot replace a restarted playback session");

    reporter.resetSession();
    nextReplyReason = QStringLiteral("rate-limited");
    beginScopedTrack();
    listen(3);
    const auto beforeAccountSwitch = reports.size();
    reporter.onTrackFinished(QStringLiteral("stopped"));
    reporter.resetSession();
    beginScopedTrack();
    listen(4);
    check(reports.size() == beforeAccountSwitch, "stopping and restarting preserves the same account cooldown");

    reporter.resetSession();
    host.logout();
    host.acceptCookies(QStringLiteral("[\"SESSION=another-account\"]"), host.epoch, {},
                       QStringLiteral("alpha"));
    host.bumpEpoch();
    beginScopedTrack();
    listen(3);
    check(reports.size() == beforeAccountSwitch + 1 && reports.last()["event"] == QLatin1String("start"),
          "a different account does not inherit the prior account cooldown");

    reporter.resetSession();
    host.logout();
    host.acceptCookies(QStringLiteral("[\"SESSION=login-during-track\"]"), host.epoch, {},
                       QStringLiteral("alpha"));
    host.bumpEpoch();
    beginScopedTrack();
    listen(3);
    check(reports.size() == beforeAccountSwitch + 1, "switching back retains that account's cooldown");
    reporter.resetSession();
    host.logout();
    host.acceptCookies(QStringLiteral("[\"SESSION=integration-account\"]"), host.epoch, {},
                       QStringLiteral("alpha"));

    // 8. MusicPlayer 端到端集成（换歌保留旧歌 finish 不受 m_generation 递增影响 + flush + 错误隔离）
    QTcpServer server;
    QObject::connect(&server, &QTcpServer::newConnection, &server, [&] {
        while (auto *socket = server.nextPendingConnection()) {
            QObject::connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            QObject::connect(socket, &QTcpSocket::readyRead, socket, [socket] {
                socket->readAll();
                socket->write(tinyWavResponse());
                socket->disconnectFromHost();
            });
        }
    });
    check(server.listen(QHostAddress::LocalHost), "local WAV fixture server listens");
    if (server.isListening()) {
        const QString mediaUrl = QStringLiteral("http://127.0.0.1:%1/track.wav").arg(server.serverPort());
        const int beforePlayer = reports.size();
        MusicPlayer player(&host, &api);
        qint64 playerMonoMs = 1000;
        qint64 playerEpochMs = 1700001000000LL;
        player.playbackReporter().setClock({[&] { return playerMonoMs; }, [&] { return playerEpochMs; }});
        host.fixture = [&](const QString &route, const QJsonObject &params) {
            if (route == QLatin1String("/native/alpha/playback")) {
                auto audio = makeAudio();
                audio.insert(QStringLiteral("url"), mediaUrl);
                return QJsonObject{{"body", QJsonObject{{"code", 200}, {"value", audio}}}};
            }
            if (route == QLatin1String("/native/alpha/playbackReport")) {
                const auto payload = params[QStringLiteral("args")].toArray().first().toObject();
                reports.append(payload);
                if (failNextReportCode > 0) {
                    const int code = failNextReportCode;
                    failNextReportCode = 0;
                    return QJsonObject{{"body", QJsonObject{{"code", code}, {"message", QStringLiteral("忽略")}}}};
                }
                return QJsonObject{
                    {"body", QJsonObject{{"code", 200},
                                         {"value", QJsonObject{{QStringLiteral("reported"), true},
                                                               {QStringLiteral("sessionId"),
                                                                payload[QStringLiteral("sessionId")]}}}}}};
            }
            return QJsonObject{{"body", QJsonObject{{"code", 500}}}};
        };

        const auto songA = makeTrack(QStringLiteral("alpha"), QStringLiteral("201"), 180000);
        const auto songB = makeTrack(QStringLiteral("alpha"), QStringLiteral("202"), 180000);
        player.play(songA, QJsonArray{songA, songB}, 0, false, std::nullopt,
                    MusicPlayer::CollectionSource{QStringLiteral("alpha:playlist:300"),
                                                  QJsonArray{QStringLiteral("201"), QStringLiteral("202")},
                                                  false, false});
        check(waitFor([&] { return !player.loading && !player.failed; }),
              "MusicPlayer completes fixture playback initialization");

        // 驱动虚拟时钟通过 3 秒起播阈值
        for (int i = 0; i < 4; ++i) {
            playerMonoMs += 1000;
            playerEpochMs += 1000;
            player.playbackReporter().onTick(tickState(true, double((i + 1) * 1000), 180000.0), false, false,
                                             player.mode);
        }
        check(waitFor([&] { return reports.size() == beforePlayer + 1; }) && !reports.isEmpty() &&
                  reports.last()[QStringLiteral("event")] == QLatin1String("start"),
              "MusicPlayer integration triggers start report after 3s");

        // 即使报告接口返回 500，也不影响播放器状态；随后切歌时旧曲目 finish 仍能发出
        failNextReportCode = 500;
        player.setMode(QStringLiteral("one"));
        playerMonoMs += 2500;
        playerEpochMs += 2500;
        player.playbackReporter().onTick(tickState(true, 6500.0, 180000.0), false, false, player.mode);
        check(waitFor([&] { return reports.size() == beforePlayer + 2; }) && !player.failed,
              "report error does not mark MusicPlayer failed");

        player.play(songB, std::nullopt, 1);
        player.flushPlaybackReport(true, 1000, false);
        check(reports.size() >= beforePlayer + 3 &&
                  reports.at(beforePlayer + 2)[QStringLiteral("event")] == QLatin1String("finish") &&
                  reports.at(beforePlayer + 2)[QStringLiteral("reason")] == QLatin1String("switched") &&
                  reports.at(beforePlayer + 2)[QStringLiteral("track")].toObject()[QStringLiteral("id")] ==
                      QLatin1String("201"),
              "switching track in MusicPlayer settles previous track even as generation increments");

        check(waitFor([&] { return !player.loading && !player.failed; }),
              "second track prepares cleanly");
        for (int i = 0; i < 4; ++i) {
            playerMonoMs += 1000;
            playerEpochMs += 1000;
            player.playbackReporter().onTick(tickState(true, double((i + 1) * 1000), 180000.0), false, false,
                                             player.mode);
        }
        player.flushPlaybackReport(true, 1000, true);
        check(!reports.isEmpty() && reports.last()[QStringLiteral("event")] == QLatin1String("finish") &&
                  reports.last()[QStringLiteral("reason")] == QLatin1String("stopped") &&
                  reports.last()[QStringLiteral("track")].toObject()[QStringLiteral("id")] ==
                      QLatin1String("202"),
              "shutdown flush settles active track and clears in-flight count");
        player.stop();
    }

    host.setProvider(QStringLiteral("alpha"));
    host.logout();
    host.setProvider(QStringLiteral("beta"));
    host.logout();
    check(!host.hasCredential(QStringLiteral("alpha")) && !host.hasCredential(QStringLiteral("beta")),
          "logging out the last fixture account clears in-memory credentials");
#if defined(Q_OS_WIN) || defined(Q_OS_LINUX)
    check(platformCredentialPreserved(), "fixture refresh and logout preserve the platform credential file");
#endif
    qInfo() << "Playback report checks:" << testCount << (passed ? "passed" : "FAILED");
    return passed ? 0 : 1;
}
