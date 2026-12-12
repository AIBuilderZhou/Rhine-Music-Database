#pragma once
#include <QtGlobal>
#include "MusicPlayer.h"
#include "InterfaceSession.h"
#include <QLocalServer>
#include <QLocalSocket>
#include <QElapsedTimer>
#include <QTimer>
#include <QPointer>
#include <QStringList>
#include <memory>

/** 音频与协议的唯一所有者；此对象不创建窗口、QML 引擎、场景或图形设备。 */
class PlaybackService : public QObject {
    Q_OBJECT
  public:
    PlaybackService(QString root, QString guiExecutable, bool offline, QObject *parent = nullptr);
    ~PlaybackService() override;
    bool listen(const QString &endpoint);
#ifdef Q_OS_WIN
    void expectInterface();
#endif
    void showInterface();
    void shutdown();

  private:
    class SessionWriter;
    struct Client {
        QByteArray buffer;
        QJsonObject previous;
    };
    Host m_host;
    MusicApi m_api;
    MusicPlayer m_player;
    StorageCoordinator m_storage;
    QLocalServer m_server;
    QHash<QLocalSocket *, Client> m_clients;
    QPointer<QLocalSocket> m_gui;
    QStringList m_pendingPluginPackages;
#ifdef Q_OS_LINUX
    /// 当前界面进程启动时解析出的图形后端；与本次启动的解析结果不同即需要重建界面。
    QString m_guiBackend;
    bool m_restartingInterface = false;
    QTimer m_interfaceReadyDeadline;
    void restartInterface();
#endif
    void resumeMedia();
    void stopMedia();
    void pushMediaStatus();
    QString mediaStatus() const;
    InterfaceSession m_interfaceSession;
    QTimer m_poll;
#ifdef Q_OS_WIN
    QTimer m_interfaceDeadline;
#endif
    // 会话落盘可能被慢盘或病毒扫描拖到数百毫秒，不能占用音频泵所在线程。
    std::unique_ptr<SessionWriter> m_sessionWriter;
    QElapsedTimer m_clock;
    int m_selectionSerial = 0;
    QJsonObject m_selectedTrack;
    /// 进入随机前的循环模式，供系统媒体控件关闭 Shuffle 时恢复。
    QString m_lastNonShuffleMode = QStringLiteral("all");
    /// 最近一次推给系统媒体控件的模式与状态；变化时绕过 1 秒节流立即推送。
    QString m_lastPushedMode;
    QString m_lastPushedStatus;
    /// MPRIS 的 Stopped 是播放核心没有的状态：本地闩锁表达，直到真正重新播放。
    bool m_mediaStopped = false;
    qint64 m_lastEndSerial = 0;
    /// 不可 seek 的源停止后只能重新加载曲目，从 0 开始播放。
    bool m_restartOnPlay = false;
    QElapsedTimer m_stopClock;
    QString m_previousTrackIdentity;
    bool m_stopping = false;
    void read(QLocalSocket *socket);
    void dispatch(QLocalSocket *socket, const QJsonObject &request);
    bool queuePluginPackages(const QJsonValue &value, QString &error);
    void deliverPluginPackages();
    QJsonObject hostCommand(const QString &method, const QJsonObject &arguments, bool &known);
    bool playerCommand(const QString &method, const QJsonObject &arguments);
    bool lyricsCommand(const QString &method, const QJsonObject &arguments);
    void send(QLocalSocket *socket, const QJsonObject &message);
    void publish();
    void restoreSession();
    void saveSession();
};
