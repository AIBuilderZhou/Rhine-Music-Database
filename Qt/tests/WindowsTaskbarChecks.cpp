#include "WindowsTaskbar.h"
#include "AppIdentity.h"
#include "Engine.h"
#include "MusicData.h"
#include "WindowsWindowSize.h"
#include <QCoreApplication>
#include <QDebug>
#include <QElapsedTimer>
#include <QEvent>
#include <QGuiApplication>
#include <QScreen>
#include <QScopedValueRollback>
#include <QThread>
#include <QWindow>
#include <algorithm>
#include <dwmapi.h>
#include <functional>
#include <vector>

namespace {
QString caption(HWND window) {
    wchar_t title[512]{};
    return QString::fromWCharArray(title, GetWindowTextW(window, title, 512));
}

bool waitFor(const std::function<bool()> &ready) {
    QElapsedTimer elapsed;
    elapsed.start();
    while (!ready() && elapsed.elapsed() < 5000) {
        QCoreApplication::processEvents();
        QThread::msleep(5);
    }
    return ready();
}
}

/** 在交互桌面验证真实 Explorer 通知与 COM 注册，不创建 Vulkan 设备或访问音乐账号。 */
bool runWindowsTaskbarChecks(Engine &engine) {
    QGuiApplication::setQuitOnLastWindowClosed(false);
    bool passed = true;
    const auto check = [&](bool value, const char *message) {
        qInfo() << (value ? "PASS:" : "FAIL:") << message;
        passed = passed && value;
    };
    WindowsTaskbar taskbar(&engine);
    std::vector<QString> activatedActions;
    taskbar.m_buttonAction = [&activatedActions](const QString &action) {
        activatedActions.push_back(action);
    };
    QWindow window;
    window.setTitle(QStringLiteral("Rhine taskbar regression"));
    window.setFlags(Qt::Window | Qt::FramelessWindowHint | Qt::WindowTitleHint | Qt::WindowSystemMenuHint |
                    Qt::WindowMinMaxButtonsHint | Qt::WindowCloseButtonHint);
    window.resize(360, 600);
    // 主程序在窗口显示前绑定，让任务栏样式在 Explorer 创建按钮前就生效。
    engine.setWindow(&window);
    taskbar.bindWindow(&window);
    window.show();
    const auto ensureTaskbarReady = [&](QWindow &target) {
        if (waitFor([&] { return taskbar.m_readyWindows.contains(quintptr(target.winId())); })) {
            return true;
        }
        // 远程/自动化桌面可能不向普通窗口投递该消息，但仍可验证后续真实 COM 注册。
        MSG created{};
        created.hwnd = reinterpret_cast<HWND>(target.winId());
        created.message = taskbar.m_createdMessage;
        qintptr result = 0;
        taskbar.nativeEventFilter({}, &created, &result);
        return waitFor([&] { return taskbar.m_readyWindows.contains(quintptr(target.winId())); });
    };
    check(ensureTaskbarReady(window), "pre-bound frameless window records taskbar readiness");
    check(waitFor([&] { return taskbar.m_taskbar && taskbar.m_buttonsAdded; }),
          "native taskbar accepts thumbnail buttons");
    const auto hwnd = reinterpret_cast<HWND>(window.winId());
    auto tab = taskbar.m_iconHandle;
    check(taskbar.m_handle == hwnd && taskbar.m_previewConfigured,
          "custom preview and thumbnail controls share the real taskbar window");
    check(tab && tab != hwnd && taskbar.thumbnailWindow() == tab && GetWindow(tab, GW_OWNER) == hwnd &&
              !IsWindowVisible(tab) && (GetWindowLongPtrW(tab, GWL_EXSTYLE) & WS_EX_TOOLWINDOW),
          "taskbar cover and buttons use a hidden owned tab");
    check((taskbar.m_tabProperties & STPF_USEAPPPEEKALWAYS) == STPF_USEAPPPEEKALWAYS,
          "the hidden tab keeps the app window as the Peek source");
    check(taskbar.m_taskbarTooltipTarget == tab && taskbar.m_taskbarTooltip,
          "the thumbnail tooltip follows the displayed tab instead of the main window");
    check(!taskbar.buttonFromId(WindowsTaskbar::FirstButtonId - 1) &&
              taskbar.buttonFromId(WindowsTaskbar::FirstButtonId) ==
                  WindowsTaskbar::ThumbnailButton::Previous &&
              taskbar.buttonFromId(taskbar.buttonId(WindowsTaskbar::ThumbnailButton::Like)) ==
                  WindowsTaskbar::ThumbnailButton::Like &&
              !taskbar.buttonFromId(taskbar.buttonId(WindowsTaskbar::ThumbnailButton::Like) + 1),
          "thumbnail button id mapping covers every valid boundary");
    // 隐藏标签在任务栏上代表主窗口：点击缩略图的还原、系统菜单的最小化/还原、关闭
    // 都要交回主窗口。留在标签上只会操作这颗 1×1 窗口（主窗口仍最小化，关闭只销毁标签）。
    SendMessageW(hwnd, WM_SYSCOMMAND, SC_MINIMIZE, 0);
    check(waitFor([&] { return IsIconic(hwnd); }), "the regression window minimizes for the forwarding check");
    SendMessageW(tab, WM_SYSCOMMAND, SC_RESTORE, 0);
    check(waitFor([&] { return !IsIconic(hwnd); }), "restoring the hidden tab restores the main window");
    SendMessageW(tab, WM_SYSCOMMAND, SC_MINIMIZE, 0);
    check(waitFor([&] { return IsIconic(hwnd); }), "minimizing the hidden tab minimizes the main window");
    SendMessageW(tab, WM_SYSCOMMAND, SC_RESTORE, 0);
    check(waitFor([&] { return !IsIconic(hwnd); }),
          "the main window restores again for the remaining checks");
    // 最小化/还原会让 Qt 重新注册任务栏标签，后面的断言必须用新句柄。
    check(waitFor([&] { return taskbar.m_iconHandle != nullptr && IsWindow(taskbar.m_iconHandle); }),
          "the hidden tab is registered again after restore");
    tab = taskbar.m_iconHandle;

    {
        QScopedValueRollback<bool> preferences(engine.host.offline, false);
        check(engine.host.preference("taskbar-title").isEmpty(),
              "taskbar test starts with an empty preference");
        const auto appCaption = caption(hwnd);
        const auto softwareSuffix = QStringLiteral(" - ") + QString::fromLatin1(AppIdentity::DisplayName);
        const auto trackTitle = QStringLiteral("测试歌曲 - 测试歌手") + softwareSuffix;
        auto &player = engine.app->music.player;
        const QJsonObject firstTrack{{"kind", "song"},
                                     {"id", "taskbar-first"},
                                     {"key", "taskbar-first"},
                                     {"title", QStringLiteral("测试歌曲")},
                                     {"artist", QStringLiteral("测试歌手")}};
        const QJsonObject secondTrack{{"kind", "song"},
                                      {"id", "taskbar-second"},
                                      {"key", "taskbar-second"},
                                      {"title", QStringLiteral("下一首")},
                                      {"artist", QStringLiteral("测试歌手")}};
        player.current = firstTrack;
        player.queue.syncSnapshot({firstTrack, secondTrack}, 0);
        player.loading = false;
        player.failed = false;
        player.state = {{"playing", true},   {"requested", true},  {"buffering", false},
                        {"position", 45000}, {"duration", 180000}, {"error", ""}};
        emit player.changed();
        check(caption(hwnd) == trackTitle, "track title with the application name is selected by default");
        check(taskbar.m_previewTitle == QStringLiteral("测试歌曲") &&
                  taskbar.m_previewArtist == QStringLiteral("测试歌手") &&
                  taskbar.m_previewPositionMs == 45000 && taskbar.m_previewDurationMs == 180000 &&
                  taskbar.m_previewStatus == QStringLiteral("播放中"),
              "native preview receives title, artist, playback time and state");
        const auto previewRefreshes = taskbar.m_previewRefreshCount;
        const auto tooltipRefreshes = taskbar.m_tooltipRefreshCount;
        for (const int position : {45100, 45250, 45999}) {
            player.state["position"] = position;
            emit player.changed();
        }
        check(taskbar.m_previewRefreshCount == previewRefreshes &&
                  taskbar.m_tooltipRefreshCount == tooltipRefreshes,
              "sub-second playback updates avoid redundant native taskbar refreshes");
        player.state["position"] = 46000;
        emit player.changed();
        check(taskbar.m_previewRefreshCount == previewRefreshes + 1,
              "thumbnail refresh is coalesced to displayed seconds");

        engine.app->hud.action("setting:taskbar-title:app");
        check(caption(hwnd) == appCaption && engine.host.preference("taskbar-title") == "app",
              "selecting the application title takes effect during playback");
        engine.app->hud.action("setting:taskbar-title:track");
        check(caption(hwnd) == trackTitle && engine.host.preference("taskbar-title") == "track",
              "track title updates the native taskbar captions and saves the preference");

        player.current = {{"kind", "song"}, {"title", QStringLiteral("另一首歌")}};
        emit player.changed();
        check(caption(hwnd) == QStringLiteral("另一首歌") + softwareSuffix,
              "track changes update both captions and omit missing artist metadata");
        player.current = {};
        player.queue.clear();
        player.state = {{"playing", false}, {"requested", false}, {"buffering", false}, {"error", ""}};
        emit player.changed();
        check(caption(hwnd) == appCaption, "clearing playback restores the original caption");

        auto model = taskbar.thumbnailState();
        check(taskbar.playbackStatusLabel() == QString::fromLatin1(AppIdentity::DisplayName) &&
                  !model.enabled[int(WindowsTaskbar::ThumbnailButton::Previous)] &&
                  !model.enabled[int(WindowsTaskbar::ThumbnailButton::Toggle)] &&
                  !model.enabled[int(WindowsTaskbar::ThumbnailButton::Next)],
              "empty playback disables transport controls and shows the application identity");

        player.current = firstTrack;
        player.queue.syncSnapshot({firstTrack, secondTrack}, 0);
        player.loading = true;
        player.failed = false;
        player.state = {{"playing", false}, {"requested", true}, {"buffering", false},
                        {"position", 0},    {"duration", 0},     {"error", ""}};
        emit player.changed();
        model = taskbar.thumbnailState();
        check(taskbar.playbackStatusLabel() == QStringLiteral("加载中…") &&
                  taskbar.m_previewStatus == QStringLiteral("加载中…"),
              "loading has an explicit status instead of being reported as paused");
        check(model.playing && model.enabled[int(WindowsTaskbar::ThumbnailButton::Previous)] &&
                  model.enabled[int(WindowsTaskbar::ThumbnailButton::Toggle)] &&
                  model.enabled[int(WindowsTaskbar::ThumbnailButton::Next)],
              "loading keeps previous, pause-intent and next controls available");

        activatedActions.clear();
        const auto clickButton = [&](WindowsTaskbar::ThumbnailButton button) {
            PostMessageW(hwnd, WM_COMMAND, MAKEWPARAM(taskbar.buttonId(button), THBN_CLICKED), 0);
        };
        clickButton(WindowsTaskbar::ThumbnailButton::Previous);
        clickButton(WindowsTaskbar::ThumbnailButton::Toggle);
        clickButton(WindowsTaskbar::ThumbnailButton::Next);
        check(waitFor([&] { return activatedActions.size() == 3; }),
              "thumbnail command messages reach the real taskbar window");
        check(activatedActions == std::vector<QString>{QStringLiteral("player:prev"),
                                                       QStringLiteral("player:pause"),
                                                       QStringLiteral("player:next")},
              "transport buttons map to previous, intent-based pause and next");
        PostMessageW(hwnd, WM_COMMAND, MAKEWPARAM(0x7fff, THBN_CLICKED), 0);
        QThread::msleep(25);
        QCoreApplication::processEvents();
        check(activatedActions.size() == 3, "unknown thumbnail button ids are ignored");

        player.current = {};
        player.queue.clear();
        player.loading = false;
        player.state = {{"playing", false}, {"requested", false}, {"buffering", false}, {"error", ""}};
        taskbar.updateButtons();
        PostMessageW(hwnd, WM_COMMAND,
                     MAKEWPARAM(taskbar.buttonId(WindowsTaskbar::ThumbnailButton::Toggle), THBN_CLICKED), 0);
        QThread::msleep(25);
        QCoreApplication::processEvents();
        check(activatedActions.size() == 3, "disabled thumbnail controls do not dispatch playback");

        player.current = firstTrack;
        player.queue.syncSnapshot({firstTrack, secondTrack}, 0);
        player.state = {{"playing", false}, {"requested", true}, {"buffering", true},
                        {"position", 0},    {"duration", 0},     {"error", ""}};
        check(taskbar.playbackStatusLabel() == QStringLiteral("缓冲中…") && taskbar.thumbnailState().playing,
              "buffering is distinct from paused and keeps the pause control visible");

        // 缓冲时 requested=true、playing=false：图标是暂停，点击也必须发暂停，
        // 不能交给 toggle() 按 playing 判成恢复。
        activatedActions.clear();
        taskbar.updateButtons();
        PostMessageW(hwnd, WM_COMMAND,
                     MAKEWPARAM(taskbar.buttonId(WindowsTaskbar::ThumbnailButton::Toggle), THBN_CLICKED), 0);
        check(waitFor([&] { return activatedActions.size() == 1; }) &&
                  activatedActions.front() == QStringLiteral("player:pause"),
              "buffering sends a pause command instead of resuming");

        player.state = {{"playing", false}, {"requested", false}, {"buffering", false},
                        {"position", 0},    {"duration", 0},      {"error", ""}};
        check(taskbar.playbackStatusLabel() == QStringLiteral("已暂停"),
              "an intentional stopped request is reported as paused");

        player.failed = true;
        player.state["error"] = QStringLiteral("decoder failed");
        model = taskbar.thumbnailState();
        check(taskbar.playbackStatusLabel() == QStringLiteral("播放失败") && model.enabled[1] &&
                  !model.playing,
              "failed playback exposes retry through the play control");
        // 失败后重试不能变成 setPaused(false)：只能走 toggle() 的失败分支重新拉流。
        activatedActions.clear();
        taskbar.updateButtons();
        PostMessageW(hwnd, WM_COMMAND,
                     MAKEWPARAM(taskbar.buttonId(WindowsTaskbar::ThumbnailButton::Toggle), THBN_CLICKED), 0);
        check(waitFor([&] { return activatedActions.size() == 1; }) &&
                  activatedActions.front() == QStringLiteral("player:toggle"),
              "a failed track keeps the retry path on the play control");
        player.failed = false;

        // 加载新歌时点「暂停加载」：按钮要可用，且点下去要记住"加载完成后保持暂停"。
        player.loading = true;
        player.state = {{"playing", false}, {"requested", true}, {"buffering", true},
                        {"position", 0},    {"duration", 0},     {"error", ""}};
        emit player.changed();
        model = taskbar.thumbnailState();
        check(model.enabled[1], "loading a new track keeps the pause control enabled");
        check(taskbar.toggleTooltip() == QStringLiteral("暂停加载"),
              "the toggle tooltip announces the pending load");
        // 播放中 → 加载新歌：图标都是暂停，只有文案从「暂停」变成「暂停加载」，
        // 缓存必须包含加载状态，否则 Explorer 一直拿到旧文案。
        player.state = {{"playing", true},   {"requested", true},  {"buffering", false},
                        {"position", 45000}, {"duration", 180000}, {"error", ""}};
        player.loading = false;
        taskbar.updateButtons();
        check(taskbar.m_submittedTips[1] == QStringLiteral("暂停"),
              "a playing track submits the pause label");
        player.state = {{"playing", false}, {"requested", true}, {"buffering", true},
                        {"position", 0},    {"duration", 0},     {"error", ""}};
        player.loading = true;
        taskbar.updateButtons();
        check(taskbar.m_submittedTips[1] == QStringLiteral("暂停加载"),
              "switching to a loading track resubmits the loading label");
        player.toggle();
        check(player.waitsForPause(), "pausing while loading is remembered for the pending track");
        check(taskbar.toggleTooltip() == QStringLiteral("继续加载"),
              "the toggle tooltip follows the paused-while-loading state");
        // 文案也要进缓存比较，否则其他状态位不变时 Explorer 仍拿着旧文案。
        taskbar.updateButtons();
        check(taskbar.m_submittedTips[1] == QStringLiteral("继续加载"),
              "the paused-while-loading label is submitted to Explorer");
        // 已经点过暂停：同一颗按钮要能取消暂停意图，不能继续发暂停。
        activatedActions.clear();
        PostMessageW(hwnd, WM_COMMAND,
                     MAKEWPARAM(taskbar.buttonId(WindowsTaskbar::ThumbnailButton::Toggle), THBN_CLICKED), 0);
        check(waitFor([&] { return activatedActions.size() == 1; }) &&
                  activatedActions.front() == QStringLiteral("player:resume"),
              "the waiting-for-pause button asks for a resume");
        // 命令链确实走到播放器，而不只是发了字符串。
        engine.app->hud.action("player:resume");
        check(!player.waitsForPause(), "resume cancels the pending pause for a loading track");
        engine.app->hud.action("player:pause");
        check(player.waitsForPause(), "pause keeps a loading track paused when it finishes");

        // 服务模式：暂停意图由服务持有，界面只能读快照里的 preparingPlayback。
        // 快照来自 playbackSnapshot()（服务进程里就是这么算的），不手写期望值。
        player.playbackFromService = false;
        const auto pausedSnapshot = player.playbackSnapshot();
        // 先把缓存推到另一个状态，否则下面的断言可能只是读到上一次的提交结果。
        player.loading = false;
        player.state = {{"playing", true},   {"requested", true},  {"buffering", false},
                        {"position", 45000}, {"duration", 180000}, {"error", ""}};
        taskbar.updateButtons();
        check(taskbar.m_submittedTips[1] == QStringLiteral("暂停"),
              "the service block starts from a submitted pause label");
        // 应用服务快照：加载中且服务已接受暂停意图。
        player.playbackFromService = true;
        player.loading = pausedSnapshot["loading"].toBool();
        player.preparingPlayback = pausedSnapshot["preparingPlayback"].toBool();
        taskbar.updateButtons();
        check(!pausedSnapshot["preparingPlayback"].toBool() && player.waitsForPause() &&
                  taskbar.m_submittedTips[1] == QStringLiteral("继续加载"),
              "a paused-while-loading service snapshot submits the resumed-load label");

        player.playbackFromService = false;
        player.setPaused(false);
        const auto preparingSnapshot = player.playbackSnapshot();
        player.playbackFromService = true;
        player.preparingPlayback = preparingSnapshot["preparingPlayback"].toBool();
        taskbar.updateButtons();
        check(preparingSnapshot["preparingPlayback"].toBool() && !player.waitsForPause() &&
                  taskbar.m_submittedTips[1] == QStringLiteral("暂停加载"),
              "a still-preparing service snapshot submits the pause-load label");
        player.playbackFromService = false;
        player.preparingPlayback = false;
        player.loading = false;
        player.state["requested"] = false;
        emit player.changed();

        // 冷加载首次取址：requested 与 playing 都为假、服务仍在准备。文案是「暂停加载」，
        // 点下去必须是暂停；按 playIntent() 判断会发成恢复，歌曲拿到地址后仍会自动播放。
        player.playbackFromService = true;
        player.preparingPlayback = true;
        player.loading = true;
        player.failed = false;
        player.state = {{"playing", false}, {"requested", false}, {"buffering", false},
                        {"position", 0},    {"duration", 0},      {"error", ""}};
        emit player.changed();
        check(!player.playIntent() && !player.waitsForPause() &&
                  taskbar.toggleTooltip() == QStringLiteral("暂停加载"),
              "the first address fetch announces the pending pause");
        check(taskbar.thumbnailState().playing,
              "the loading control shows pause before any play intent exists");
        activatedActions.clear();
        taskbar.updateButtons();
        PostMessageW(hwnd, WM_COMMAND,
                     MAKEWPARAM(taskbar.buttonId(WindowsTaskbar::ThumbnailButton::Toggle), THBN_CLICKED), 0);
        check(waitFor([&] { return activatedActions.size() == 1; }) &&
                  activatedActions.front() == QStringLiteral("player:pause"),
              "the first address fetch pauses instead of resuming");
        player.playbackFromService = false;
        player.preparingPlayback = false;
        player.loading = false;

        player.coverImage = QStringLiteral("missing-taskbar-cover");
        player.loading = false;
        player.state = {{"playing", false}, {"requested", false}, {"buffering", false},
                        {"position", 0},    {"duration", 0},      {"error", ""}};
        emit player.changed();
        check(taskbar.m_previewCover.isNull() && !taskbar.m_previewStateKey.isEmpty() &&
                  !taskbar.previewImage({160, 120}).isNull(),
              "a missing cover falls back without leaving the preview unloaded");
        const auto missingCoverRefreshes = taskbar.m_previewRefreshCount;
        emit player.changed();
        check(taskbar.m_previewRefreshCount == missingCoverRefreshes,
              "an unchanged missing cover does not churn DWM invalidations");
    }
    MSG preview{};
    preview.hwnd = hwnd;
    qintptr result = 0;
    preview.message = WM_DWMSENDICONICTHUMBNAIL;
    preview.lParam = MAKELPARAM(160, 240);
    check(taskbar.nativeEventFilter({}, &preview, &result) && result == 0,
          "the taskbar window supplies its iconic thumbnail");
    qintptr liveResult = -1;
    preview.message = WM_DWMSENDICONICLIVEPREVIEWBITMAP;
    check(!taskbar.nativeEventFilter({}, &preview, &liveResult) && liveResult == -1,
          "Peek keeps the main window live instead of a static bitmap");
    {
        // DWM 的缩略图请求是同步投递到标签 HWND 的，不经过 Qt 的事件过滤器。
        // 这里用 SendMessageW 复现真实投递：隐藏窗口必须有自己的窗口过程。
        // 最小化等生命周期会让 Qt 重新注册标签，所以每次都取当前句柄。
        const auto liveTab = taskbar.m_iconHandle;
        check(liveTab && IsWindow(liveTab), "the hidden tab is registered for synchronous messages");
        const auto before = taskbar.m_thumbnailRequests;
        check(SendMessageW(liveTab, WM_DWMSENDICONICTHUMBNAIL, 0, MAKELPARAM(160, 240)) == 0 &&
                  taskbar.m_thumbnailRequests == before + 1,
              "the hidden tab answers synchronous thumbnail requests");
        const auto smallBefore = taskbar.m_thumbnailRequests;
        check(SendMessageW(liveTab, WM_DWMSENDICONICTHUMBNAIL, 0, MAKELPARAM(96, 48)) == 0 &&
                  taskbar.m_thumbnailRequests == smallBefore + 1,
              "small thumbnails still reach the hidden tab");
        MSG filtered{};
        filtered.hwnd = liveTab;
        filtered.message = WM_DWMSENDICONICTHUMBNAIL;
        filtered.lParam = MAKELPARAM(96, 48);
        qintptr filteredResult = -1;
        check(!taskbar.nativeEventFilter({}, &filtered, &filteredResult),
              "the hidden tab no longer relies on the Qt event filter");
        // 悬浮预览的按钮属于注册的标签，点击回到标签 HWND。
        activatedActions.clear();
        taskbar.updateButtons();
        PostMessageW(liveTab, WM_COMMAND,
                     MAKEWPARAM(taskbar.buttonId(WindowsTaskbar::ThumbnailButton::Next), THBN_CLICKED), 0);
        check(waitFor([&] { return activatedActions.size() == 1; }) &&
                  activatedActions.front() == QStringLiteral("player:next"),
              "thumbnail commands posted to the hidden tab are handled");
    }
    taskbar.m_previewCover = QImage(24, 16, QImage::Format_RGB32);
    taskbar.m_previewCover.fill(Qt::red);
    const auto cover = taskbar.previewImage({180, 120});
    check(cover.size() == QSize(120, 120) && cover.pixelColor(60, 30) == QColor(Qt::red) &&
              cover.pixelColor(104, 16) == QColor(Qt::red) && cover.pixelColor(60, 112).lightness() < 120,
          "thumbnail renders an edge-to-edge cover without a non-interactive playback badge");
    const auto shortThumbnail = taskbar.previewImage({96, 48});
    check(shortThumbnail.size() == QSize(48, 48),
          "thumbnail never exceeds the shorter dimension requested by DWM");
    const auto tinyThumbnail = taskbar.previewImage({31, 17});
    check(tinyThumbnail.size() == QSize(17, 17), "thumbnail honors DWM requests below the former 64px floor");
    const auto tallThumbnail = taskbar.previewImage({48, 96});
    check(tallThumbnail.size() == QSize(48, 48),
          "thumbnail also bounds width when DWM requests a tall image");
    const auto onePixelThumbnail = taskbar.previewImage({1, 1});
    check(onePixelThumbnail.size() == QSize(1, 1), "thumbnail accepts a one-pixel DWM request");
    const auto invalidThumbnail = taskbar.previewImage({0, 10});
    check(invalidThumbnail.isNull(), "thumbnail rejects zero-sized DWM requests");
    const auto bounded = taskbar.previewImage({4096, 4096});
    check(bounded.size() == QSize(512, 512), "thumbnail rendering remains bounded at 512px");
    const auto style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    check((style & WS_CAPTION) == WS_CAPTION && (style & WS_THICKFRAME),
          "frameless window retains FancyZones eligibility styles");
    const auto titleHit = [&](int x = 20, int y = 16) {
        const auto dpr = window.devicePixelRatio();
        POINT point{qRound(x * dpr), qRound(y * dpr)};
        ClientToScreen(hwnd, &point);
        return SendMessageW(hwnd, WM_NCHITTEST, 0, MAKELPARAM(point.x, point.y));
    };
    check(titleHit() == HTCAPTION, "custom title bar uses native window movement");
    check(titleHit(window.width() - 66) != HTCAPTION, "window buttons remain clickable");
    const auto screens = QGuiApplication::screens();
    if (screens.size() > 1) {
        check(titleHit(window.width() - 154) != HTCAPTION, "screen switch stays outside the drag area");
    }

    const auto normalGeometry = window.geometry();
    MONITORINFO monitor{sizeof(MONITORINFO)};
    const bool knownMonitor = GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor);
    check(knownMonitor, "fullscreen regression resolves the active monitor");
    if (knownMonitor) {
        const auto clientMatches = [&](const RECT &expected) {
            RECT client{};
            return GetClientRect(hwnd, &client) && client.right == expected.right - expected.left &&
                   client.bottom == expected.bottom - expected.top &&
                   WindowsWindowSize::logicalClientSize(window) == window.size();
        };
        for (const bool maximized : {false, true}) {
            if (maximized) {
                window.showMaximized();
                check(waitFor([&] { return IsZoomed(hwnd) && clientMatches(monitor.rcWork); }),
                      "maximized client area excludes the taskbar");
                check(titleHit(20, 1) == HTCAPTION, "maximized title bar is draggable from the top edge");
            }
            engine.toggleFullscreen();
            check(waitFor([&] {
                      return engine.nativeFullscreenRequested() && clientMatches(monitor.rcMonitor);
                  }),
                  maximized ? "fullscreen from maximized covers the monitor"
                            : "fullscreen from a normal window covers the monitor");
            check(titleHit() != HTCAPTION, "fullscreen client area does not act as a title bar");
            check(engine.keyEvent(Qt::Key_Escape, Qt::NoModifier, {}), "Esc exits fullscreen");
            check(waitFor([&] {
                      if (engine.nativeFullscreenRequested()) {
                          return false;
                      }
                      if (maximized) {
                          return IsZoomed(hwnd) && clientMatches(monitor.rcWork);
                      }
                      return window.geometry() == normalGeometry &&
                             WindowsWindowSize::logicalClientSize(window) == normalGeometry.size();
                  }),
                  maximized ? "exiting fullscreen restores the maximized client area"
                            : "exiting fullscreen restores the normal client area");
            check(titleHit() == HTCAPTION, "exiting fullscreen restores title bar hit testing");
        }
        window.showNormal();
    }
    auto *target = screens.at((screens.indexOf(window.screen()) + 1) % screens.size());
    engine.toggleFullscreen();
    engine.action("window:next-screen");
    check(waitFor([&] {
              return window.screen() == target && engine.nativeFullscreenRequested() &&
                     reinterpret_cast<HWND>(window.winId()) == hwnd;
          }),
          "switching displays preserves fullscreen and the native handle, including a single-screen no-op");
    // 让 Esc 在还原窗口后有可执行的资料库操作，验证一次长按只会退出全屏。
    auto &music = engine.app->music;
    auto &hud = engine.app->hud;
    music.refreshArchive();
    auto playing = MusicData::item("song", "51", "Playing");
    auto browsing = MusicData::item("song", "52", "Browsing");
    playing["provider"] = music.provider;
    browsing["provider"] = music.provider;
    check(music.openArchiveSnapshot("Playing collection", {playing}, playing, true, true) &&
              music.openArchiveSnapshot("Other collection", {browsing}, browsing, false),
          "archive has a separate playback source");
    const auto guideShows = [&](const QString &label) {
        return std::any_of(hud.commands.cbegin(), hud.commands.cend(), [&](const auto &value) {
            const auto cmd = value.toArray();
            return cmd[0] == "text" && cmd[1] == label;
        });
    };
    const QJsonObject archive{{"mode", "archive"}, {"selected", 0}, {"detail", 1}};
    hud.draw(archive, 1920, 10.);
    check(guideShows("Esc") && guideShows("退出全屏") && !guideShows("返回正在播放的列表"),
          "the fullscreen archive guide shows the active Escape action");
    engine.keyEvent(Qt::Key_Escape, Qt::NoModifier, {});
    check(waitFor([&] {
              return window.visibility() == QWindow::Windowed && window.screen() == target &&
                     target->availableGeometry().contains(window.geometry().center());
          }),
          "exiting fullscreen keeps the window on the target display");
    hud.draw(archive, 1920, 10.5);
    check(guideShows("Esc") && guideShows("返回正在播放的列表") && !guideShows("退出全屏"),
          "the windowed archive guide restores the return shortcut");
    engine.keyEvent(Qt::Key_Escape, Qt::NoModifier, {}, true);
    check(music.current["id"] == browsing["id"], "holding Escape does not leave the browsing collection");
    engine.keyEvent(Qt::Key_Escape, Qt::NoModifier, {});
    check(music.archiveSelectionIsPlaybackSource() && music.current["id"] == playing["id"],
          "a fresh Escape returns to the playback source");
    const auto handle = window.winId();
    window.hide();
    window.show();
    check(waitFor([&] { return window.isExposed(); }), "window restores after hiding");
    check(window.winId() == handle && taskbar.m_buttonsAdded,
          "restoration preserves the handle and registered buttons");
    window.destroy();
    check(!window.handle() && !taskbar.m_handle && !taskbar.m_iconHandle && (!tab || !IsWindow(tab)) &&
              !taskbar.m_buttonsAdded && taskbar.m_tabProperties == 0,
          "native destruction clears registration without recreating a window");
    window.show();
    check(waitFor([&] {
              return taskbar.m_handle == reinterpret_cast<HWND>(window.winId()) && taskbar.m_taskbar &&
                     taskbar.m_buttonsAdded;
          }),
          "new native handle registers thumbnail buttons");
    {
        // 关闭缩略图等于关闭应用：关闭请求要交给主窗口处理，标签不能留下失效句柄。
        // 这里拦下 QCloseEvent，主窗口保持可用，只验证投递方向与句柄状态。
        struct CloseWatcher : QObject {
            int *requests = nullptr;
            bool eventFilter(QObject *, QEvent *event) override {
                if (event->type() == QEvent::Close) {
                    ++*requests;
                    return true;
                }
                return false;
            }
        } watcher;
        int closeRequests = 0;
        watcher.requests = &closeRequests;
        window.installEventFilter(&watcher);
        SendMessageW(taskbar.m_iconHandle, WM_CLOSE, 0, 0);
        check(waitFor([&] { return closeRequests == 1; }),
              "closing the hidden tab asks the main window to close");
        check(!taskbar.m_iconHandle || IsWindow(taskbar.m_iconHandle),
              "closing never leaves a stale tab handle");
        window.removeEventFilter(&watcher);
    }
    QWindow lateWindow;
    lateWindow.setTitle(QStringLiteral("Rhine late taskbar binding"));
    lateWindow.setFlags(Qt::Window | Qt::WindowTitleHint | Qt::WindowSystemMenuHint |
                        Qt::WindowMinMaxButtonsHint | Qt::WindowCloseButtonHint);
    lateWindow.resize(320, 240);
    lateWindow.show();
    check(ensureTaskbarReady(lateWindow), "normal window records taskbar readiness");
    taskbar.bindWindow(&lateWindow);
    check(waitFor([&] {
              return taskbar.m_handle == reinterpret_cast<HWND>(lateWindow.winId()) && taskbar.m_taskbar &&
                     taskbar.m_buttonsAdded;
          }),
          "late binding reuses an existing taskbar button");
    taskbar.bindWindow(nullptr);
    lateWindow.hide();
    engine.setWindow(nullptr);
    window.hide();
    return passed;
}
