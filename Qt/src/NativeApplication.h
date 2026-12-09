#pragma once
#include "NativeHud.h"
#include "GlobalShortcuts.h"
#include "NativeScene.h"

class NativeApplication : public QObject {
  public:
    NativeApplication(Host *host, Glyphs *glyphs, NativeScene *scene, QJsonObject content,
                      QObject *parent = nullptr);
    void initialize();
    void setStartupScenePrepared();
    QJsonObject sessionState() const;
    bool restoreSessionState(const QJsonObject &saved);
    void saveSession();
    QJsonObject step(double time, double width, bool reuseScene = false, double windowWidth = 393.);
    void poll(double time, bool force = false);
    void mediaAction(QString action);
    void pointer(QString type, double x, double y);
    MusicLibrary music;
    GlobalShortcuts shortcuts;
    NativeHud hud;

  private:
    enum class ProtectedStartup { None, FirstRun, PluginLogin };
    ProtectedStartup m_protectedStartup = ProtectedStartup::None;
    bool m_bootClockPending = false;
    bool m_startupScenePrepared = false;
    bool m_startupReady = false;
    double m_startupStartedAt = 0.;
    Host *m_host;
    NativeScene *m_scene;
    bool m_dragging = false;
    bool m_hudPointerSequence = false;
    bool m_moved = false;
    QPointF m_down;
    /// 正在拖动的滚动条：0 无、1 播放队列、2 评论列表、3 同专辑曲目、4 详情正文、5 曲目卡。
    int m_railDrag = 0;
    /// 指针相对滑块顶端的偏移；按在滑块上时不改变滚动位置。
    double m_railGrab = 0;
    QRectF railThumb(int drag) const;
    void beginRailDrag(double y);
    void applyRailDrag(double y);
    HudSceneActions sceneActions(NativeScene *scene);
    void setSceneMode(QString mode);
    void beginProtectedStartup(ProtectedStartup reason);
    void updateProtectedStartupProgress(double time);
    void completeProtectedStartup();
    void traceProtectedStartup(const char *event) const;
    void finishDesktopStartup();
    QString m_startupDetailKey;
    QByteArray m_lastSavedSession;
    void playViewerTransition(bool wasVisible);
};
