#include "AppIdentity.h"
#include "AppStorage.h"
#include "Host.h"
#include "qrcodegen.hpp"
#include <QPainter>

QImage platformQR(const QString &text) {
    const auto utf8 = text.toUtf8();
    // 两端使用同一字节模式、M 级纠错和模块比例，登录协议载荷保持不变。
    const std::vector<uint8_t> bytes(utf8.begin(), utf8.end());
    const auto qr = qrcodegen::QrCode::encodeSegments({qrcodegen::QrSegment::makeBytes(bytes)},
                                                      qrcodegen::QrCode::Ecc::MEDIUM, 1, 40, -1, false);
    constexpr int border = 4, scale = 8;
    QImage image((qr.getSize() + 2 * border) * scale, (qr.getSize() + 2 * border) * scale,
                 QImage::Format_RGB32);
    image.fill(Qt::white);
    QPainter painter(&image);
    for (int y = 0; y < qr.getSize(); ++y) {
        for (int x = 0; x < qr.getSize(); ++x) {
            if (qr.getModule(x, y)) {
                painter.fillRect((x + border) * scale, (y + border) * scale, scale, scale, Qt::black);
            }
        }
    }
    return image;
}
#ifndef Q_OS_MACOS
bool platformActivates() {
    return AppStorage::settings().value(AppIdentity::PlayerPreference, false).toBool();
}
void platformSetActivates(bool value) {
    AppStorage::settings().setValue(AppIdentity::PlayerPreference, value);
}
#endif

#ifdef Q_OS_LINUX
#include <QCoreApplication>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusObjectPath>
#include <QDBusVariant>
#include <QDBusVirtualObject>
#include <QDateTime>
#include <QDebug>
#include <QUrl>
#include <QVariantMap>
#include <cmath>
#include <utility>

namespace {
constexpr auto MprisObjectPath = "/org/mpris/MediaPlayer2";
constexpr auto MprisRootInterface = "org.mpris.MediaPlayer2";
constexpr auto MprisPlayerInterface = "org.mpris.MediaPlayer2.Player";
constexpr auto MprisServiceName = "org.mpris.MediaPlayer2.rhine";

struct MprisState {
    QString title;
    QString artist;
    QString album;
    QString coverPath;
    bool playing = false;
    bool seekable = false;
    qint64 positionMs = 0;
    qint64 durationMs = 0;
    double volume = 1.0;
    qint64 updatedAtMs = 0;
    /// 播放模式（off/all/one/shuffle），由播放服务随快照下发。
    QString mode = QStringLiteral("all");
    /// 播放状态（Playing/Paused/Stopped），由播放服务随快照下发。
    QString status;
};

QString playbackStatus(const MprisState &state) {
    if (!state.status.isEmpty()) {
        return state.status;
    }
    if (state.title.isEmpty()) {
        return QStringLiteral("Stopped");
    }
    return state.playing ? QStringLiteral("Playing") : QStringLiteral("Paused");
}

/** 两次上报之间按墙钟补足进度，避免桌面面板从 MPRIS 轮询时看到固定位置。 */
qint64 currentPositionMs(const MprisState &state) {
    qint64 position = state.positionMs;
    if (state.playing && state.updatedAtMs > 0) {
        position += qMax<qint64>(0, QDateTime::currentMSecsSinceEpoch() - state.updatedAtMs);
    }
    if (state.durationMs > 0) {
        position = qMin(position, state.durationMs);
    }
    return qMax<qint64>(0, position);
}

/** 引擎的循环与随机是互斥单选模式，这里映射到 MPRIS 的 LoopStatus 与 Shuffle 两个属性。 */
QString loopStatusFromMode(const QString &mode) {
    if (mode == QLatin1String("one")) {
        return QStringLiteral("Track");
    }
    if (mode == QLatin1String("off")) {
        return QStringLiteral("None");
    }
    return QStringLiteral("Playlist"); // all 与 shuffle 都循环整个队列
}

bool shuffleFromMode(const QString &mode) {
    return mode == QLatin1String("shuffle");
}

QString metadataKey(const MprisState &state) {
    return state.title + QChar(0x1f) + state.artist + QChar(0x1f) + state.album + QChar(0x1f) +
           state.coverPath + QChar(0x1f) + QString::number(state.durationMs);
}

/** MPRIS 要求 mpris:trackid 是合法的对象路径；同一首歌在进程内保持稳定即可。 */
QString trackObjectPath(const MprisState &state) {
    const auto key = state.title + QChar(0x1f) + state.artist + QChar(0x1f) + state.album;
    return QStringLiteral("/org/rhine/music/track/%1").arg(qHash(key), 8, 16, QLatin1Char('0'));
}

class MprisObject : public QDBusVirtualObject {
  public:
    explicit MprisObject(std::function<void(QString)> action, QObject *parent = nullptr)
        : QDBusVirtualObject(parent), m_action(std::move(action)) {
    }

    void setAction(std::function<void(QString)> action) {
        m_action = std::move(action);
    }

    QString introspect(const QString &) const override {
        // 返回接口而不再包一层 <node>：QDBusVirtualObject 会把这段 XML 并入
        // 当前对象节点，再包一层会变成匿名子节点，MPRIS 客户端就找不到播放器接口。
        return QStringLiteral(R"(
  <interface name="org.mpris.MediaPlayer2">
    <method name="Raise"/>
    <method name="Quit"/>
    <property name="Identity" type="s" access="read"/>
    <property name="DesktopEntry" type="s" access="read"/>
    <property name="CanQuit" type="b" access="read"/>
    <property name="CanRaise" type="b" access="read"/>
    <property name="HasTrackList" type="b" access="read"/>
    <property name="SupportedUriSchemes" type="as" access="read"/>
    <property name="SupportedMimeTypes" type="as" access="read"/>
  </interface>
  <interface name="org.mpris.MediaPlayer2.Player">
    <method name="Next"/>
    <method name="Previous"/>
    <method name="Pause"/>
    <method name="PlayPause"/>
    <method name="Stop"/>
    <method name="Play"/>
    <method name="Seek">
      <arg name="Offset" type="x" direction="in"/>
    </method>
    <method name="SetPosition">
      <arg name="TrackId" type="o" direction="in"/>
      <arg name="Position" type="x" direction="in"/>
    </method>
    <method name="OpenUri">
      <arg name="Uri" type="s" direction="in"/>
    </method>
    <signal name="Seeked">
      <arg name="Position" type="x"/>
    </signal>
    <property name="PlaybackStatus" type="s" access="read"/>
    <property name="Rate" type="d" access="readwrite"/>
    <property name="Metadata" type="a{sv}" access="read"/>
    <property name="LoopStatus" type="s" access="readwrite"/>
    <property name="Shuffle" type="b" access="readwrite"/>
    <property name="Volume" type="d" access="readwrite"/>
    <property name="Position" type="x" access="read"/>
    <property name="MinimumRate" type="d" access="read"/>
    <property name="MaximumRate" type="d" access="read"/>
    <property name="CanGoNext" type="b" access="read"/>
    <property name="CanGoPrevious" type="b" access="read"/>
    <property name="CanPlay" type="b" access="read"/>
    <property name="CanPause" type="b" access="read"/>
    <property name="CanSeek" type="b" access="read"/>
    <property name="CanControl" type="b" access="read"/>
  </interface>
)");
    }

    bool handleMessage(const QDBusMessage &message, const QDBusConnection &connection) override {
        const auto interface = message.interface();
        const auto member = message.member();
        if (interface == QLatin1String("org.freedesktop.DBus.Properties")) {
            if (member == QLatin1String("Get")) {
                const auto arguments = message.arguments();
                const auto value =
                    property(arguments.value(0).toString(), arguments.value(1).toString());
                if (!value.isValid()) {
                    connection.send(message.createErrorReply(QDBusError::UnknownProperty,
                                                             QStringLiteral("未知的 MPRIS 属性")));
                    return true;
                }
                connection.send(
                    message.createReply(QVariantList{QVariant::fromValue(QDBusVariant(value))}));
                return true;
            }
            if (member == QLatin1String("GetAll")) {
                connection.send(message.createReply(
                    QVariantList{QVariant::fromValue(allProperties(message.arguments().value(0).toString()))}));
                return true;
            }
            if (member == QLatin1String("Set")) {
                const auto arguments = message.arguments();
                if (arguments.value(0).toString() != QLatin1String(MprisPlayerInterface)) {
                    connection.send(message.createReply());
                    return true;
                }
                const auto name = arguments.value(1).toString();
                const auto value = arguments.value(2).value<QDBusVariant>().variant();
                if (name == QLatin1String("Volume")) {
                    const double volume = qBound(0., value.toDouble(), 1.);
                    m_state.volume = volume;
                    sendAction(QStringLiteral("volume:") + QString::number(volume));
                    emitChanged({QStringLiteral("Volume")});
                } else if (name == QLatin1String("LoopStatus")) {
                    const auto requested = value.toString();
                    QString mode;
                    if (requested == QLatin1String("Track")) {
                        mode = QStringLiteral("one");
                    } else if (requested == QLatin1String("Playlist")) {
                        mode = QStringLiteral("all");
                    } else if (requested == QLatin1String("None")) {
                        mode = QStringLiteral("off");
                    } else {
                        connection.send(message.createErrorReply(
                            QDBusError::InvalidArgs, QStringLiteral("未知的循环模式")));
                        return true;
                    }
                    // 随机播放本身即循环整个队列，此时写 Playlist 视为已满足。
                    if (!(shuffleFromMode(m_state.mode) &&
                          requested == QLatin1String("Playlist"))) {
                        m_state.mode = mode;
                        sendAction(QStringLiteral("mode:") + mode);
                        emitChanged({QStringLiteral("LoopStatus"), QStringLiteral("Shuffle")});
                    }
                } else if (name == QLatin1String("Rate")) {
                    // 非 double 会被 toDouble() 静默读成 0.0，从而误触发暂停。
                    if (value.typeId() != QMetaType::Double) {
                        connection.send(message.createErrorReply(
                            QDBusError::InvalidArgs, QStringLiteral("播放速率必须是 double")));
                        return true;
                    }
                    const double rate = value.toDouble();
                    if (!std::isfinite(rate) || rate < 0.0) {
                        connection.send(message.createErrorReply(
                            QDBusError::InvalidArgs, QStringLiteral("播放速率不能为负数")));
                        return true;
                    }
                    // 规范：客户端写 0.0 时应视作调用了 Pause；本播放器没有变速能力，
                    // 其余值按 MinimumRate/MaximumRate 允许忽略。
                    if (rate == 0.0) {
                        sendAction(QStringLiteral("pause"));
                    }
                } else if (name == QLatin1String("Shuffle")) {
                    // 只转达意图：具体落成哪个模式由播放服务决定，下一次上报会
                    // 连同 LoopStatus 一起公告。这里若改本地快照并立刻公告，单曲
                    // 循环下关闭随机就会先报一次错误的 Playlist。
                    if (value.toBool() != shuffleFromMode(m_state.mode)) {
                        sendAction(value.toBool() ? QStringLiteral("mode:shuffle")
                                                  : QStringLiteral("mode:shuffle:off"));
                    }
                }
                connection.send(message.createReply());
                return true;
            }
            return false;
        }
        if (interface == QLatin1String(MprisRootInterface)) {
            if (member == QLatin1String("Raise")) {
                sendAction(QStringLiteral("raise"));
                connection.send(message.createReply());
                return true;
            }
            if (member == QLatin1String("Quit")) {
                sendAction(QStringLiteral("quit"));
                connection.send(message.createReply());
                return true;
            }
            return false;
        }
        if (interface != QLatin1String(MprisPlayerInterface)) {
            return false;
        }
        if (member == QLatin1String("Play")) {
            sendAction(QStringLiteral("resume"));
        } else if (member == QLatin1String("Pause")) {
            sendAction(QStringLiteral("pause"));
        } else if (member == QLatin1String("PlayPause")) {
            sendAction(QStringLiteral("toggle"));
        } else if (member == QLatin1String("Stop")) {
            sendAction(QStringLiteral("stop"));
        } else if (member == QLatin1String("Next")) {
            sendAction(QStringLiteral("next"));
        } else if (member == QLatin1String("Previous")) {
            sendAction(QStringLiteral("prev"));
        } else if (member == QLatin1String("Seek")) {
            // 相对跳转：回退越过开头按 0，越过结尾按规范等价于 Next。
            if (canSeek()) {
                const qint64 target = currentPositionMs(m_state) +
                                      message.arguments().value(0).toLongLong() / 1000;
                // 时长未知（dur == 0）时无法判断“越过结尾”，交给音频层夹取。
                if (m_state.durationMs > 0 && target > m_state.durationMs) {
                    sendAction(QStringLiteral("next"));
                } else {
                    seekTo(qMax<qint64>(0, target));
                }
            }
        } else if (member == QLatin1String("SetPosition")) {
            // 延迟到达的跳转请求可能属于上一首；对象路径与当前曲目不一致时忽略。
            const auto requested = message.arguments().value(0).value<QDBusObjectPath>().path();
            const qint64 position = message.arguments().value(1).toLongLong() / 1000;
            // 规范：trackid 不匹配、负位置、超过曲长、不可 seek 时一律什么都不做。
            if (canSeek() && !m_state.title.isEmpty() && requested == trackObjectPath(m_state) &&
                position >= 0 && (m_state.durationMs <= 0 || position <= m_state.durationMs)) {
                seekTo(position);
            }
        } else if (member == QLatin1String("OpenUri")) {
            // 播放地址由应用自己的队列管理，不接受外部 URI。
        } else {
            return false;
        }
        connection.send(message.createReply());
        return true;
    }

    void update(QString title, QString artist, QString album, const QVariantMap &state,
                const QString &coverPath) {
        const auto previousStatus = playbackStatus(m_state);
        const auto previousMetadata = metadataKey(m_state);
        const double previousVolume = m_state.volume;
        const auto previousLoopStatus = loopStatusFromMode(m_state.mode);
        const bool previousShuffle = shuffleFromMode(m_state.mode);
        const bool previousCanPlay = !m_state.title.isEmpty();
        const bool previousCanSeek = previousCanPlay && m_state.seekable;

        m_state.title = title.left(256);
        m_state.artist = artist.left(256);
        m_state.album = album.left(256);
        m_state.coverPath = coverPath;
        m_state.playing = state.value("playing").toBool();
        m_state.seekable = state.value("seekable").toBool();
        m_state.positionMs = state.value("position").toLongLong();
        m_state.durationMs = state.value("duration").toLongLong();
        m_state.volume = qBound(0., state.value("volume", 1.0).toDouble(), 1.);
        const auto mode = state.value("mode").toString();
        if (!mode.isEmpty()) {
            m_state.mode = mode;
        }
        const auto status = state.value("status").toString();
        if (!status.isEmpty()) {
            m_state.status = status;
        }
        m_state.updatedAtMs = QDateTime::currentMSecsSinceEpoch();

        QStringList changed;
        if (playbackStatus(m_state) != previousStatus) {
            changed.append(QStringLiteral("PlaybackStatus"));
        }
        if (metadataKey(m_state) != previousMetadata) {
            changed.append(QStringLiteral("Metadata"));
        }
        if (!qFuzzyCompare(previousVolume + 1., m_state.volume + 1.)) {
            changed.append(QStringLiteral("Volume"));
        }
        const bool canPlay = !m_state.title.isEmpty();
        const bool canSeek = canPlay && m_state.seekable;
        if (canPlay != previousCanPlay) {
            changed.append(QStringLiteral("CanPlay"));
            changed.append(QStringLiteral("CanPause"));
            changed.append(QStringLiteral("CanGoNext"));
            changed.append(QStringLiteral("CanGoPrevious"));
        }
        if (canSeek != previousCanSeek) {
            changed.append(QStringLiteral("CanSeek"));
        }
        if (loopStatusFromMode(m_state.mode) != previousLoopStatus) {
            changed.append(QStringLiteral("LoopStatus"));
        }
        if (shuffleFromMode(m_state.mode) != previousShuffle) {
            changed.append(QStringLiteral("Shuffle"));
        }
        emitChanged(changed);
    }

  private:
    QVariantMap metadata() const {
        QVariantMap values;
        if (m_state.title.isEmpty()) {
            return values;
        }
        values.insert(QStringLiteral("mpris:trackid"),
                      QVariant::fromValue(QDBusObjectPath(trackObjectPath(m_state))));
        if (m_state.durationMs > 0) {
            values.insert(QStringLiteral("mpris:length"), qlonglong(m_state.durationMs * 1000));
        }
        values.insert(QStringLiteral("xesam:title"), m_state.title);
        if (!m_state.artist.isEmpty()) {
            values.insert(QStringLiteral("xesam:artist"), QStringList{m_state.artist});
        }
        if (!m_state.album.isEmpty()) {
            values.insert(QStringLiteral("xesam:album"), m_state.album);
        }
        if (!m_state.coverPath.isEmpty()) {
            values.insert(QStringLiteral("mpris:artUrl"),
                          QUrl::fromLocalFile(m_state.coverPath).toString());
        }
        return values;
    }

    QVariant property(const QString &interface, const QString &name) const {
        if (interface == QLatin1String(MprisRootInterface)) {
            if (name == QLatin1String("Identity")) {
                return QString::fromUtf8(AppIdentity::DisplayName);
            }
            if (name == QLatin1String("DesktopEntry")) {
                return QStringLiteral("rhine-music-database");
            }
            if (name == QLatin1String("CanQuit") || name == QLatin1String("CanRaise")) {
                return true;
            }
            if (name == QLatin1String("HasTrackList")) {
                return false;
            }
            if (name == QLatin1String("SupportedUriSchemes")) {
                return QStringList{QStringLiteral("file"), QStringLiteral("http"), QStringLiteral("https")};
            }
            if (name == QLatin1String("SupportedMimeTypes")) {
                return QStringList{QStringLiteral("audio/mpeg"), QStringLiteral("audio/flac"),
                                   QStringLiteral("audio/ogg"), QStringLiteral("audio/wav"),
                                   QStringLiteral("audio/mp4")};
            }
            return {};
        }
        if (interface != QLatin1String(MprisPlayerInterface)) {
            return {};
        }
        const bool hasTrack = !m_state.title.isEmpty();
        if (name == QLatin1String("PlaybackStatus")) {
            return playbackStatus(m_state);
        }
        if (name == QLatin1String("Metadata")) {
            return metadata();
        }
        if (name == QLatin1String("LoopStatus")) {
            return loopStatusFromMode(m_state.mode);
        }
        if (name == QLatin1String("Shuffle")) {
            return shuffleFromMode(m_state.mode);
        }
        if (name == QLatin1String("Position")) {
            return qlonglong(currentPositionMs(m_state) * 1000);
        }
        if (name == QLatin1String("Volume")) {
            return m_state.volume;
        }
        if (name == QLatin1String("Rate") || name == QLatin1String("MinimumRate") ||
            name == QLatin1String("MaximumRate")) {
            return 1.0;
        }
        if (name == QLatin1String("CanControl")) {
            return true;
        }
        if (name == QLatin1String("CanPlay") || name == QLatin1String("CanPause") ||
            name == QLatin1String("CanGoNext") || name == QLatin1String("CanGoPrevious")) {
            return hasTrack;
        }
        if (name == QLatin1String("CanSeek")) {
            return hasTrack && m_state.seekable;
        }
        return {};
    }

    QVariantMap allProperties(const QString &interface) const {
        QVariantMap values;
        if (interface == QLatin1String(MprisRootInterface)) {
            for (const auto *name : {"Identity", "DesktopEntry", "CanQuit", "CanRaise", "HasTrackList",
                                     "SupportedUriSchemes", "SupportedMimeTypes"}) {
                values.insert(QString::fromLatin1(name),
                              property(interface, QString::fromLatin1(name)));
            }
        } else if (interface == QLatin1String(MprisPlayerInterface)) {
            for (const auto *name : {"PlaybackStatus", "Rate", "Metadata", "LoopStatus", "Shuffle",
                                     "Volume", "Position", "MinimumRate", "MaximumRate",
                                     "CanGoNext", "CanGoPrevious", "CanPlay", "CanPause",
                                     "CanSeek", "CanControl"}) {
                values.insert(QString::fromLatin1(name),
                              property(interface, QString::fromLatin1(name)));
            }
        }
        return values;
    }

    bool canSeek() const {
        return !m_state.title.isEmpty() && m_state.seekable;
    }

    void seekTo(qint64 positionMs) {
        m_state.positionMs = qMax<qint64>(0, positionMs);
        if (m_state.durationMs > 0) {
            m_state.positionMs = qMin(m_state.positionMs, m_state.durationMs);
        }
        m_state.updatedAtMs = QDateTime::currentMSecsSinceEpoch();
        sendAction(QStringLiteral("seek:") + QString::number(m_state.positionMs));
        QDBusMessage signal = QDBusMessage::createSignal(QString::fromLatin1(MprisObjectPath),
                                                         QString::fromLatin1(MprisPlayerInterface),
                                                         QStringLiteral("Seeked"));
        signal << qlonglong(m_state.positionMs * 1000);
        QDBusConnection::sessionBus().send(signal);
    }

    void emitChanged(const QStringList &names) {
        if (names.isEmpty()) {
            return;
        }
        QVariantMap changed;
        for (const auto &name : names) {
            changed.insert(name, property(QString::fromLatin1(MprisPlayerInterface), name));
        }
        QDBusMessage signal = QDBusMessage::createSignal(QString::fromLatin1(MprisObjectPath),
                                                         QStringLiteral("org.freedesktop.DBus.Properties"),
                                                         QStringLiteral("PropertiesChanged"));
        signal << QString::fromLatin1(MprisPlayerInterface) << changed << QStringList{};
        QDBusConnection::sessionBus().send(signal);
    }

    void sendAction(const QString &action) {
        if (m_action) {
            m_action(action);
        }
    }

    std::function<void(QString)> m_action;
    MprisState m_state;
};

MprisObject *mprisObject(std::function<void(QString)> action = {}) {
    static MprisObject *object = nullptr;
    if (!object) {
        object = new MprisObject(std::move(action), QCoreApplication::instance());
        auto bus = QDBusConnection::sessionBus();
        if (!bus.isConnected()) {
            qWarning() << "MPRIS: 没有可用的会话总线，系统媒体控件不可用";
            return object;
        }
        auto service = QString::fromLatin1(MprisServiceName);
        if (!bus.registerService(service)) {
            service += QStringLiteral(".instance") + QString::number(QCoreApplication::applicationPid());
            if (!bus.registerService(service)) {
                qWarning().noquote() << "MPRIS: 注册服务名失败：" << bus.lastError().message();
                return object;
            }
        }
        if (!bus.registerVirtualObject(QString::fromLatin1(MprisObjectPath), object,
                                       QDBusConnection::SingleNode)) {
            qWarning().noquote() << "MPRIS: 导出播放器对象失败：" << bus.lastError().message();
        } else {
            qInfo().noquote() << "MPRIS: 已注册系统媒体播放器" << service;
        }
    } else if (action) {
        object->setAction(std::move(action));
    }
    return object;
}
} // namespace

void platformMediaCommands(std::function<void(QString)> callback) {
    mprisObject(std::move(callback));
}

void platformMediaInfo(QString title, QString artist, QString album, QVariantMap state,
                       const QString &coverPath) {
    mprisObject()->update(std::move(title), std::move(artist), std::move(album), state, coverPath);
}
#elif !defined(Q_OS_MACOS) && !defined(Q_OS_WIN) && !defined(Q_OS_IOS)
// 空桩只留给既没有原生媒体集成、也没有专用实现的平台。
void platformMediaCommands(std::function<void(QString)>) {
}
void platformMediaInfo(QString, QString, QString, QVariantMap, const QString &) {
}
#endif
