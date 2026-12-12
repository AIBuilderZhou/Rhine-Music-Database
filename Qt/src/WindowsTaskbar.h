#pragma once
#include <QAbstractNativeEventFilter>
#include <QImage>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <array>
#include <functional>
#include <optional>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <shobjidl.h>

class Engine;
class QWindow;

// Windows 任务栏控制
class WindowsTaskbar : public QObject, public QAbstractNativeEventFilter {
  public:
    explicit WindowsTaskbar(Engine *engine, QWindow *window = nullptr);
    ~WindowsTaskbar() override;
    void bindWindow(QWindow *window);
    bool nativeEventFilter(const QByteArray &eventType, void *message, qintptr *result) override;

  protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

  private:
    friend bool runWindowsTaskbarChecks(Engine &engine);
    enum class ThumbnailButton : UINT { Previous = 0, Toggle = 1, Next = 2, Like = 3 };
    static constexpr UINT FirstButtonId = 0x5200;
    struct ThumbnailState {
        std::array<bool, 4> enabled{};
        bool playing = false;
        bool liked = false;
        /// 「继续加载」文案；必须计入缓存比较，否则其他状态位不变时 Explorer 收不到新文案。
        bool waitingForPause = false;
        /// 加载中与播放中可能徽标相同但文案不同（「暂停加载」/「暂停」），也必须计入比较。
        bool loading = false;
        int packed() const;
    };

    void updateButtons();
    void resetToolbar();
    void initializeToolbar();
    void initializePreview();
    void resetPreview();
    void updatePreview();
    void updateTitle();
    void updateTaskbarTooltip();
    QString playbackStatusLabel() const;
    /// 失败判定与文案保持一致：`MusicPlayer::failed` 与状态里的错误字段要共用同一条件。
    bool playbackFailed() const;
    ThumbnailState thumbnailState() const;
    bool buttonEnabled(ThumbnailButton button) const;
    void activateButton(ThumbnailButton button);
    static std::optional<ThumbnailButton> buttonFromId(UINT id);
    static UINT buttonId(ThumbnailButton button);
    QImage previewImage(QSize bounds) const;
    QString toggleTooltip() const;
    /// 任务栏「切换」按钮下一次点击是否表示暂停：加载中按等待暂停意图，其余按播放意图。
    /// 图标、提示与命令共用它，冷加载取址时 requested/playing 都为假也不会误发恢复。
    bool toggleWantsPause() const;
    bool handleWindowEvent(const MSG &event, qintptr *result);
    /// 隐藏标签在任务栏上代表主窗口：激活、系统命令与关闭都转给主窗口，标签自己只承接缩略图。
    bool forwardIconWindowCommand(UINT message, WPARAM wParam, LPARAM lParam);
    // 隐藏窗口自己处理 Explorer/DWM 的同步消息；Qt 的事件过滤器只覆盖 Qt 创建的窗口。
    static LRESULT CALLBACK iconWindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam);
    Engine *m_engine;
    QPointer<QWindow> m_window;
    HWND m_handle = nullptr;
    HWND m_iconHandle = nullptr;
    void ensureIconWindow();
    HWND thumbnailWindow() const { return m_iconHandle ? m_iconHandle : m_handle; }
    std::optional<QString> m_windowCaption;
    QString m_previewCoverKey;
    QImage m_previewCover;
    QString m_previewStateKey;
    QString m_previewTitle;
    QString m_previewArtist;
    QString m_previewStatus;
    qint64 m_previewPositionMs = 0;
    qint64 m_previewDurationMs = 0;
    std::optional<QString> m_taskbarTooltip;
    /// 提示实际提交到的窗口；标签重建或创建晚于首次设提示时都要重新提交。
    HWND m_taskbarTooltipTarget = nullptr;
    quint64 m_previewRefreshCount = 0;
    quint64 m_tooltipRefreshCount = 0;
    /// 实际提交给 Explorer 的按钮文案，供自检核对缓存比较有没有漏掉文案变化。
    std::array<QString, 4> m_submittedTips{};
    quint64 m_thumbnailRequests = 0;
    /// 实际生效的标签属性，供自检核对 Peek 没有回退到静态位图。
    DWORD m_tabProperties = 0;
    std::function<void(ThumbnailButton)> m_buttonActivation;
    std::function<void(const QString &)> m_buttonAction;
    ITaskbarList3 *m_taskbar = nullptr;
    UINT m_createdMessage = 0;
    QSet<quintptr> m_readyWindows;
    bool m_comInitialized = false;
    bool m_previewConfigured = false;
    bool m_buttonsAdded = false;
    bool m_showTrackTitle = false;
    int m_lastState = -1;
    std::array<HICON, 6> m_icons{};
};
