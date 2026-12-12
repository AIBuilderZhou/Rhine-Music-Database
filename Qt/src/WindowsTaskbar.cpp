#include "WindowsTaskbar.h"
#include "AppIdentity.h"
#include "Engine.h"
#include "MusicData.h"
#include <QCoreApplication>
#include <QDebug>
#include <QEvent>
#include <QFont>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QGuiApplication>
#include <QIcon>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QPlatformSurfaceEvent>
#include <QWindow>
#include <QTimer>
#include <algorithm>
#include <cstring>
#include <dwmapi.h>
#include <iterator>

namespace {
enum Icon { Previous, Play, Pause, Next, Like, Liked };

QString windowCaption(HWND window) {
    const int length = GetWindowTextLengthW(window);
    QString caption(length + 1, Qt::Uninitialized);
    caption.resize(GetWindowTextW(window, reinterpret_cast<LPWSTR>(caption.data()), length + 1));
    return caption;
}

QString elapsedTime(qint64 milliseconds) {
    const auto seconds = qMax<qint64>(0, milliseconds) / 1000;
    return QStringLiteral("%1:%2").arg(seconds / 60).arg(seconds % 60, 2, 10, QLatin1Char('0'));
}

void updateWindowCaption(HWND window, const QString &trackTitle, std::optional<QString> &originalCaption) {
    if (!window || (trackTitle.isEmpty() && !originalCaption)) {
        return;
    }
    const auto current = windowCaption(window);
    if (!originalCaption) {
        originalCaption = current;
    }
    const auto &title = trackTitle.isEmpty() ? *originalCaption : trackTitle;
    if (current != title) {
        SetWindowTextW(window, reinterpret_cast<LPCWSTR>(title.utf16()));
    }
    if (trackTitle.isEmpty()) {
        originalCaption.reset();
    }
}

// 创建 Windows 图标与位图
HBITMAP createBitmap(const QImage &source) {
    const auto image = source.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = image.width();
    info.bmiHeader.biHeight = -image.height();
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void *pixels = nullptr;
    const auto bitmap = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &pixels, nullptr, 0);
    if (bitmap && pixels) {
        std::memcpy(pixels, image.constBits(), image.sizeInBytes());
    }
    return bitmap;
}

// 任务栏缩略图按钮图标
HICON createButtonIcon(int kind) {
    constexpr int SIZE = 32;
    QImage image(SIZE, SIZE, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);
    QPainterPath path;
    if (kind == Like || kind == Liked) {
        path.moveTo(16, 27);
        path.cubicTo(12, 23, 3, 17, 3, 10);
        path.cubicTo(3, 2, 12, 2, 16, 8);
        path.cubicTo(20, 2, 29, 2, 29, 10);
        path.cubicTo(29, 17, 20, 23, 16, 27);
    } else if (kind == Pause) {
        path.addRect(8, 6, 5, 20);
        path.addRect(19, 6, 5, 20);
    } else {
        if (kind == Previous) {
            painter.translate(SIZE, 0);
            painter.scale(-1, 1);
        }
        path.moveTo(8, 6);
        path.lineTo(23, 16);
        path.lineTo(8, 26);
        path.closeSubpath();
        if (kind != Play) {
            path.addRect(24, 6, 4, 20);
        }
    }
    painter.setPen(QPen(QColor(30, 30, 30), 2));
    painter.setBrush(kind == Liked ? QColor(238, 75, 100) : QColor(245, 245, 245));
    painter.drawPath(path);
    if (kind == Like) {
        painter.setPen(QPen(QColor(30, 30, 30), 2));
        painter.setBrush(QColor(100, 100, 100));
        painter.drawPath(path);
    }
    painter.end();

    const auto bitmap = createBitmap(image);
    const std::array<BYTE, SIZE * SIZE / 8> maskPixels{};
    const auto mask = CreateBitmap(SIZE, SIZE, 1, 1, maskPixels.data());
    HICON icon = nullptr;
    if (bitmap && mask) {
        ICONINFO info{};
        info.fIcon = TRUE;
        info.hbmColor = bitmap;
        info.hbmMask = mask;
        icon = CreateIconIndirect(&info);
    }
    if (bitmap) {
        DeleteObject(bitmap);
    }
    if (mask) {
        DeleteObject(mask);
    }
    return icon;
}
}

WindowsTaskbar::WindowsTaskbar(Engine *engine, QWindow *window) : m_engine(engine) {
    m_buttonActivation = [this](ThumbnailButton button) { activateButton(button); };
    m_buttonAction = [this](const QString &action) { m_engine->action(action); };
    m_showTrackTitle = engine->host.preference(QStringLiteral("taskbar-title")) != "app";
    connect(&engine->host, &Host::preferenceChanged, this, [this](const QString &key, const QString &value) {
        if (key == QLatin1String("taskbar-title")) {
            m_showTrackTitle = value != "app";
            updateTitle();
        }
    });
    connect(&engine->app->music.player, &MusicPlayer::changed, this, &WindowsTaskbar::updateTitle);
    const auto initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    m_comInitialized = SUCCEEDED(initialized);
    if (FAILED(initialized) && initialized != RPC_E_CHANGED_MODE) {
        qWarning() << "Taskbar COM initialization failed:" << initialized;
        return;
    }
    m_createdMessage = RegisterWindowMessageW(L"TaskbarButtonCreated");
    if (!m_createdMessage) {
        return;
    }
    for (int i = 0; i < int(m_icons.size()); ++i) {
        m_icons[i] = createButtonIcon(i);
    }
    QCoreApplication::instance()->installNativeEventFilter(this);
    connect(&engine->app->music.player, &MusicPlayer::changed, this, &WindowsTaskbar::updateButtons);
    connect(&engine->app->music.player, &MusicPlayer::changed, this, &WindowsTaskbar::updatePreview);
    connect(&engine->app->music, &MusicLibrary::invalidated, this, &WindowsTaskbar::updateButtons);
    bindWindow(window);
}

/** 提前监听系统就绪消息，窗口创建后再绑定；晚绑定仍可注册已经就绪的任务栏按钮。 */
void WindowsTaskbar::bindWindow(QWindow *window) {
    const auto handle = window ? reinterpret_cast<HWND>(window->winId()) : nullptr;
    if (m_window == window && m_handle == handle) {
        return;
    }
    if (m_window) {
        m_window->removeEventFilter(this);
    }
    updateWindowCaption(m_handle, {}, m_windowCaption);
    resetToolbar();
    m_window = window;
    m_handle = handle;
    if (!m_handle) {
        return;
    }
    m_window->installEventFilter(this);
    // FancyZones requires a normal resizable top-level window. Qt removes these
    // styles for FramelessWindowHint; keep them while handling the client frame below.
    if (m_window->flags().testFlag(Qt::FramelessWindowHint)) {
        const auto style = GetWindowLongPtrW(m_handle, GWL_STYLE);
        SetWindowLongPtrW(m_handle, GWL_STYLE,
                          style | WS_CAPTION | WS_THICKFRAME | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX);
        SetWindowPos(m_handle, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    }
    updateTitle();
    initializeToolbar();
}

void WindowsTaskbar::resetToolbar() {
    resetPreview();
    if (m_taskbar) {
        m_taskbar->Release();
        m_taskbar = nullptr;
    }
    m_taskbarTooltip.reset();
    m_submittedTips = {};
    m_buttonsAdded = false;
    m_lastState = -1;
}

/** 只在 Explorer 已确认当前 HWND 就绪后注册；重复显示沿用已有按钮。 */
void WindowsTaskbar::initializeToolbar() {
    if (!m_handle || !m_readyWindows.contains(quintptr(m_handle))) {
        return;
    }
    if (!m_taskbar) {
        auto result =
            CoCreateInstance(CLSID_TaskbarList, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&m_taskbar));
        if (SUCCEEDED(result)) {
            result = m_taskbar->HrInit();
        }
        if (FAILED(result)) {
            qWarning() << "Taskbar toolbar initialization failed:" << result;
            resetToolbar();
            return;
        }
        initializePreview();
    }
    updateTaskbarTooltip();
    updateButtons();
}

void WindowsTaskbar::ensureIconWindow() {
    if (m_iconHandle || !m_handle) {
        return;
    }
    static constexpr wchar_t kClass[] = LR"(RhineTaskbarIconWindow)";
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        // 隐藏标签必须有自己的窗口过程：DWM 的缩略图请求和 Explorer 的按钮命令都是同步投递，
        // 不走 Qt 的事件循环，接在 QAbstractNativeEventFilter 上收不到。
        wc.lpfnWndProc = iconWindowProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = kClass;
        RegisterClassExW(&wc);
        registered = true;
    }
    m_iconHandle = CreateWindowExW(WS_EX_TOOLWINDOW, kClass, LR"(Rhine taskbar icon)", WS_POPUP, 0, 0, 1, 1,
                                   m_handle, nullptr, GetModuleHandleW(nullptr), this);
    if (m_iconHandle) {
        SetWindowLongPtrW(m_iconHandle, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
        const auto caption = QString::fromLatin1(AppIdentity::DisplayName);
        SetWindowTextW(m_iconHandle, reinterpret_cast<LPCWSTR>(caption.utf16()));
    }
}

LRESULT CALLBACK WindowsTaskbar::iconWindowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_NCCREATE) {
        const auto *create = reinterpret_cast<const CREATESTRUCTW *>(lParam);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        return DefWindowProcW(window, message, wParam, lParam);
    }
    auto *taskbar = reinterpret_cast<WindowsTaskbar *>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!taskbar) {
        return DefWindowProcW(window, message, wParam, lParam);
    }
    if (taskbar->forwardIconWindowCommand(message, wParam, lParam)) {
        return 0;
    }
    MSG event{};
    event.hwnd = window;
    event.message = message;
    event.wParam = wParam;
    event.lParam = lParam;
    qintptr result = 0;
    if (taskbar->handleWindowEvent(event, &result)) {
        return result;
    }
    return DefWindowProcW(window, message, wParam, lParam);
}

bool WindowsTaskbar::forwardIconWindowCommand(UINT message, WPARAM wParam, LPARAM lParam) {
    // 隐藏标签不是独立窗口，它只是主窗口在任务栏上的第二张脸：Explorer 点缩略图、
    // 系统菜单的还原/最小化、以及关闭都会投给它。留在标签上只会操作这颗 1×1 窗口
    // （主窗口仍最小化，关闭也只销毁标签并留下失效句柄）。
    switch (message) {
    case WM_ACTIVATE:
        // 与微软 TabThumbnails 示例一致：任务栏激活标签时把激活交回主窗口。
        if (LOWORD(wParam) == WA_ACTIVE && m_window) {
            QTimer::singleShot(0, this, [this] {
                if (m_window) {
                    m_window->requestActivate();
                }
            });
        }
        return false;
    case WM_SYSCOMMAND: {
        // 除关闭外的系统命令一律转给主窗口，移动/缩放/最小化/还原才作用在真正的窗口上。
        if ((wParam & 0xFFF0) == SC_CLOSE) {
            return false;
        }
        if (m_handle && IsWindow(m_handle)) {
            SendMessageW(m_handle, WM_SYSCOMMAND, wParam, lParam);
            return true;
        }
        return false;
    }
    case WM_CLOSE:
        // 关闭缩略图等于关闭应用：交回主窗口走正常关闭流程，标签本身保留到窗口真正析构。
        if (m_window) {
            QTimer::singleShot(0, this, [this] {
                if (m_window) {
                    m_window->close();
                }
            });
        }
        return true;
    case WM_NCDESTROY:
        // 窗口被系统销毁时不留失效句柄，注册与自检都以句柄是否存在为准。
        m_iconHandle = nullptr;
        m_tabProperties = 0;
        return false;
    default:
        return false;
    }
}

void WindowsTaskbar::initializePreview() {
    if (!m_handle) {
        return;
    }
    // ITaskbarList3 的按钮属于真实任务栏按钮；DWM 缩略图也必须由同一个顶层 HWND 提供。
    // 注册隐藏 tab 会生成第二张缩略图，按钮命令和自定义预览都可能落到错误窗口。
    // 隐藏辅助窗口承载自绘缩略图，主窗口保持系统默认，Peek 才是实况。
    ensureIconWindow();
    const BOOL enabled = TRUE;
    HRESULT result = E_FAIL;
    if (m_iconHandle) {
        result = DwmSetWindowAttribute(m_iconHandle, DWMWA_HAS_ICONIC_BITMAP, &enabled, sizeof(enabled));
        if (SUCCEEDED(result)) {
            result = DwmSetWindowAttribute(m_iconHandle, DWMWA_FORCE_ICONIC_REPRESENTATION, &enabled,
                                           sizeof(enabled));
        }
        if (SUCCEEDED(result) && m_taskbar) {
            result = m_taskbar->RegisterTab(m_iconHandle, m_handle);
            if (SUCCEEDED(result)) {
                result = m_taskbar->SetTabOrder(m_iconHandle, m_handle);
            }
        }
        // 缩略图（悬停预览）用隐藏标签的自绘位图；Peek 仍然显示主窗口实况，
        // 否则 Peek 会把这张静态位图放大到全屏。
        if (SUCCEEDED(result)) {
            ITaskbarList4 *advance = nullptr;
            if (SUCCEEDED(m_taskbar->QueryInterface(IID_PPV_ARGS(&advance))) && advance) {
                // 记下实际生效的属性：Peek 一旦回退到标签位图，自检要能看到。
                if (SUCCEEDED(advance->SetTabProperties(m_iconHandle, STPF_USEAPPPEEKALWAYS))) {
                    m_tabProperties = STPF_USEAPPPEEKALWAYS;
                }
                advance->Release();
            }
        }
    }
    if (FAILED(result)) {
        qWarning() << "Taskbar custom preview setup failed:" << result;
    }
    m_previewConfigured = SUCCEEDED(result);
    // 属性生效后强制提交一次当前状态，避免属性设置前的变更被缓存挡住。
    m_previewStateKey.clear();
    updateTitle();
    updatePreview();
}

void WindowsTaskbar::resetPreview() {
    m_previewConfigured = false;
    m_tabProperties = 0;
    if (m_iconHandle) {
        if (m_taskbar && IsWindow(m_iconHandle)) {
            m_taskbar->UnregisterTab(m_iconHandle);
        }
        if (IsWindow(m_iconHandle)) {
            DestroyWindow(m_iconHandle);
        }
        m_iconHandle = nullptr;
    }
    m_previewStateKey.clear();
    m_previewCoverKey.clear();
    m_previewCover = {};
    m_previewTitle.clear();
    m_previewArtist.clear();
    m_previewStatus.clear();
    m_previewPositionMs = 0;
    m_previewDurationMs = 0;
    m_taskbarTooltipTarget = nullptr;
}

void WindowsTaskbar::updateTitle() {
    if (!m_handle) {
        return;
    }
    const auto &track = m_engine->app->music.player.current;
    QString title;
    if (m_showTrackTitle && track["kind"] == "song") {
        title = track["title"].toString().simplified();
        const auto artist = track["artist"].toString().simplified();
        if (!title.isEmpty()) {
            if (!artist.isEmpty()) {
                title += QStringLiteral(" - ") + artist;
            }
            title += QStringLiteral(" - ") + QString::fromLatin1(AppIdentity::DisplayName);
        }
    }
    // Explorer 读取原生窗口标题，直接设置 caption 以统一分隔符和软件名称。
    updateWindowCaption(m_handle, title, m_windowCaption);
    updateTaskbarTooltip();
}

QString WindowsTaskbar::playbackStatusLabel() const {
    const auto &player = m_engine->app->music.player;
    if (player.current.isEmpty()) {
        return QString::fromLatin1(AppIdentity::DisplayName);
    }
    if (player.loading) {
        return QStringLiteral("加载中…");
    }
    if (playbackFailed()) {
        return QStringLiteral("播放失败");
    }
    if (player.state.value("buffering").toBool()) {
        return QStringLiteral("缓冲中…");
    }
    if (player.state.value("requested").toBool() || player.state.value("playing").toBool()) {
        return QStringLiteral("播放中");
    }
    return QStringLiteral("已暂停");
}

/** 原生任务栏提示保留完整歌曲信息，避免缩略图标题被系统截断。 */
void WindowsTaskbar::updateTaskbarTooltip() {
    if (!m_taskbar || !m_handle) {
        return;
    }
    const auto &player = m_engine->app->music.player;
    const auto &track = player.current;
    QString tooltip;
    if (m_showTrackTitle && track["kind"] == "song") {
        QStringList lines;
        const auto title = track["title"].toString().simplified();
        const auto artist = track["artist"].toString().simplified();
        const auto album = track["album"].toString().simplified();
        if (!title.isEmpty()) {
            lines.append(title);
        }
        if (!artist.isEmpty()) {
            lines.append(artist);
        } else if (!album.isEmpty()) {
            lines.append(album);
        }
        lines.append(playbackStatusLabel());
        tooltip = lines.join(QLatin1Char('\n'));
    } else {
        tooltip = QString::fromLatin1(AppIdentity::DisplayName);
    }
    // 提示必须跟着实际显示缩略图的窗口走：悬停缩略图由注册的隐藏标签提供，
    // 发给主窗口时 Explorer 读不到，也会在标签重建后继续用旧目标。
    const auto target = thumbnailWindow();
    if (m_taskbarTooltipTarget == target && m_taskbarTooltip && *m_taskbarTooltip == tooltip) {
        return;
    }
    const auto result = m_taskbar->SetThumbnailTooltip(target, reinterpret_cast<LPCWSTR>(tooltip.utf16()));
    if (SUCCEEDED(result)) {
        m_taskbarTooltipTarget = target;
        m_taskbarTooltip = tooltip;
        ++m_tooltipRefreshCount;
    }
}

bool WindowsTaskbar::playbackFailed() const {
    const auto &player = m_engine->app->music.player;
    return player.failed || !player.state.value("error").toString().isEmpty();
}

void WindowsTaskbar::updatePreview() {
    if (!m_handle) {
        return;
    }
    const auto &player = m_engine->app->music.player;
    const auto &track = player.current;
    const auto coverKey = player.coverImage;
    const auto duration = player.state.value("duration").toVariant().toLongLong();
    const auto position = player.state.value("position").toVariant().toLongLong();
    m_previewTitle = track["title"].toString().simplified();
    m_previewArtist = track["artist"].toString().simplified();
    if (m_previewArtist.isEmpty()) {
        m_previewArtist = track["album"].toString().simplified();
    }
    m_previewStatus = playbackStatusLabel();
    m_previewPositionMs = position;
    m_previewDurationMs = duration;
    const auto key = QStringList{PlaybackQueue::identity(track),
                                 m_previewTitle,
                                 m_previewArtist,
                                 coverKey,
                                 QString::number(position / 1000),
                                 QString::number(duration / 1000),
                                 m_previewStatus}
                         .join(QChar(0x1f));
    const bool coverPending = !coverKey.isEmpty() && coverKey != m_previewCoverKey;
    if (key == m_previewStateKey && !coverPending) {
        return;
    }
    auto cover = coverKey == m_previewCoverKey ? m_previewCover : QImage();
    if (!coverKey.isEmpty() && cover.isNull()) {
        cover = m_engine->host.image(coverKey);
    }
    m_previewStateKey = key;
    m_previewCoverKey = coverKey;
    m_previewCover = cover;
    ++m_previewRefreshCount;
    // 只作废缓存，让 DWM 带真实尺寸重新来讨；自己推位图时必须猜尺寸，容易提交超过请求的图。
    DwmInvalidateIconicBitmaps(thumbnailWindow());
}

QImage WindowsTaskbar::previewImage(QSize bounds) const {
    const int available = std::min(bounds.width(), bounds.height());
    if (available <= 0) {
        return {};
    }
    const int side = std::min(available, 512);
    QImage image(side, side, QImage::Format_ARGB32_Premultiplied);
    image.fill(QColor(15, 18, 24));
    QPainter painter(&image);
    painter.setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing |
                           QPainter::SmoothPixmapTransform);

    const auto coverHeight = qRound(side * 0.68);
    const QRect coverRect(0, 0, side, coverHeight);
    const auto cover = m_previewCover.isNull() ? QImage() : m_previewCover;
    if (!cover.isNull()) {
        const auto scaled =
            cover.scaled(coverRect.size(), Qt::KeepAspectRatioByExpanding, Qt::SmoothTransformation);
        const QRect sourceRect((scaled.width() - side) / 2, (scaled.height() - coverHeight) / 2, side,
                               coverHeight);
        painter.drawImage(coverRect, scaled, sourceRect);
    } else {
        painter.fillRect(coverRect, QColor(28, 32, 43));
        const auto iconSide = qMax(32, qRound(side * 0.30));
        const auto icon = QGuiApplication::windowIcon().pixmap(iconSide, iconSide).toImage();
        if (!icon.isNull()) {
            painter.drawImage(QRect((side - iconSide) / 2, (coverHeight - iconSide) / 2, iconSide, iconSide),
                              icon);
        }
    }

    QLinearGradient shade(0, coverHeight - side * 0.14, 0, coverHeight + side * 0.10);
    shade.setColorAt(0, QColor(12, 15, 21, 0));
    shade.setColorAt(0.45, QColor(12, 15, 21, 205));
    shade.setColorAt(1, QColor(12, 15, 21));
    painter.fillRect(
        QRect(0, qRound(coverHeight - side * 0.14), side, qRound(side - coverHeight + side * 0.14)), shade);

    const int margin = qMax(8, qRound(side * 0.06));
    auto titleFont = QFontDatabase::systemFont(QFontDatabase::GeneralFont);
    titleFont.setWeight(QFont::DemiBold);
    titleFont.setPixelSize(qMax(10, qRound(side * 0.075)));
    auto artistFont = QFontDatabase::systemFont(QFontDatabase::GeneralFont);
    artistFont.setPixelSize(qMax(8, qRound(side * 0.055)));
    auto detailFont = QFontDatabase::systemFont(QFontDatabase::GeneralFont);
    detailFont.setPixelSize(qMax(7, qRound(side * 0.047)));

    const auto title =
        m_previewTitle.isEmpty() ? QString::fromLatin1(AppIdentity::DisplayName) : m_previewTitle;
    painter.setFont(titleFont);
    painter.setPen(QColor(245, 247, 252));
    const QFontMetrics titleMetrics(titleFont);
    const QRect titleRect(margin, qRound(side * 0.69), side - margin * 2, qRound(side * 0.10));
    painter.drawText(titleRect, Qt::AlignLeft | Qt::AlignVCenter,
                     titleMetrics.elidedText(title, Qt::ElideRight, titleRect.width()));

    painter.setFont(artistFont);
    painter.setPen(QColor(174, 184, 201));
    const QFontMetrics artistMetrics(artistFont);
    const auto artist =
        m_previewArtist.isEmpty() ? QString::fromLatin1(AppIdentity::DisplayName) : m_previewArtist;
    const QRect artistRect(margin, qRound(side * 0.79), side - margin * 2, qRound(side * 0.08));
    painter.drawText(artistRect, Qt::AlignLeft | Qt::AlignVCenter,
                     artistMetrics.elidedText(artist, Qt::ElideRight, artistRect.width()));

    const bool showTransientStatus = m_previewStatus == QStringLiteral("加载中…") ||
                                     m_previewStatus == QStringLiteral("缓冲中…") ||
                                     m_previewStatus == QStringLiteral("播放失败");
    const auto timing =
        showTransientStatus || m_previewDurationMs <= 0
            ? m_previewStatus
            : elapsedTime(m_previewPositionMs) + QStringLiteral(" / ") + elapsedTime(m_previewDurationMs);
    painter.setFont(detailFont);
    painter.setPen(QColor(139, 150, 168));
    const QRect timingRect(margin, qRound(side * 0.88), side - margin * 2, qRound(side * 0.06));
    painter.drawText(timingRect, Qt::AlignRight | Qt::AlignVCenter, timing);

    const auto progress = m_previewDurationMs > 0
                              ? std::clamp(double(m_previewPositionMs) / m_previewDurationMs, 0.0, 1.0)
                              : 0.0;
    const int progressTop = qRound(side * 0.955);
    const int progressHeight = qMax(2, qRound(side * 0.012));
    const QRect progressBack(margin, progressTop, side - margin * 2, progressHeight);
    painter.fillRect(progressBack, QColor(255, 255, 255, 38));
    painter.fillRect(
        QRect(progressBack.topLeft(), QSize(qRound(progressBack.width() * progress), progressHeight)),
        QColor(207, 179, 118));

    painter.setPen(QPen(QColor(207, 179, 118), qMax(1, side / 256)));
    painter.drawLine(0, 0, side, 0);
    return image;
}

UINT WindowsTaskbar::buttonId(ThumbnailButton button) {
    return FirstButtonId + UINT(button);
}

std::optional<WindowsTaskbar::ThumbnailButton> WindowsTaskbar::buttonFromId(UINT id) {
    if (id < FirstButtonId || id > buttonId(ThumbnailButton::Like)) {
        return std::nullopt;
    }
    return ThumbnailButton(id - FirstButtonId);
}

int WindowsTaskbar::ThumbnailState::packed() const {
    return int(enabled[0]) | (int(enabled[1]) << 1) | (int(enabled[2]) << 2) | (int(enabled[3]) << 3) |
           (int(playing) << 4) | (int(liked) << 5) | (int(waitingForPause) << 6) | (int(loading) << 7);
}

QString WindowsTaskbar::toggleTooltip() const {
    const auto &player = m_engine->app->music.player;
    if (!player.loading) {
        return player.playIntent() ? QStringLiteral("暂停") : QStringLiteral("播放");
    }
    // 加载中点过暂停后，这颗按钮用来取消暂停意图，文案必须跟着状态走。
    return player.waitsForPause() ? QStringLiteral("继续加载") : QStringLiteral("暂停加载");
}

bool WindowsTaskbar::toggleWantsPause() const {
    const auto &player = m_engine->app->music.player;
    // 冷加载取址时 requested 与 playing 都是 false，playIntent() 会把「暂停加载」判成
    // 恢复；加载中必须按等待暂停意图判断，与 toggleTooltip() 的文案同源。
    if (player.loading) {
        return !player.waitsForPause();
    }
    return player.playIntent();
}

bool WindowsTaskbar::handleWindowEvent(const MSG &event, qintptr *result) {
    if (event.message == WM_DWMSENDICONICTHUMBNAIL) {
        ++m_thumbnailRequests;
        const auto picture = previewImage(QSize(HIWORD(event.lParam), LOWORD(event.lParam)));
        if (!picture.isNull()) {
            if (const auto bitmap = createBitmap(picture)) {
                DwmSetIconicThumbnail(event.hwnd, bitmap, 0);
                DeleteObject(bitmap);
            }
        }
        if (result) {
            *result = 0;
        }
        return true;
    }
    if (event.message == WM_COMMAND && HIWORD(event.wParam) == THBN_CLICKED) {
        const auto button = buttonFromId(LOWORD(event.wParam));
        if (!button) {
            return false;
        }
        if (buttonEnabled(*button)) {
            QTimer::singleShot(0, this, [this, button = *button] { m_buttonActivation(button); });
        }
        if (result) {
            *result = 0;
        }
        return true;
    }
    return false;
}

bool WindowsTaskbar::eventFilter(QObject *watched, QEvent *event) {
    if (watched == m_window) {
        if (event->type() == QEvent::PlatformSurface) {
            auto *surface = static_cast<QPlatformSurfaceEvent *>(event);
            if (surface->surfaceEventType() == QPlatformSurfaceEvent::SurfaceAboutToBeDestroyed) {
                m_readyWindows.remove(quintptr(m_handle));
                resetToolbar();
                m_handle = nullptr;
                m_windowCaption.reset();
            } else {
                bindWindow(m_window);
            }
        } else if (event->type() == QEvent::WinIdChange) {
            if (m_window->handle()) {
                bindWindow(m_window);
            } else {
                // 句柄销毁时不能调用 winId()，否则会在析构过程中重新创建原生窗口。
                m_readyWindows.remove(quintptr(m_handle));
                resetToolbar();
                m_handle = nullptr;
                m_windowCaption.reset();
            }
        } else if (event->type() == QEvent::Show) {
            QTimer::singleShot(0, this, [this] {
                updateTitle();
                initializeToolbar();
            });
        }
    }
    return QObject::eventFilter(watched, event);
}

// 移除消息入口，释放图标与 COM 引用
WindowsTaskbar::~WindowsTaskbar() {
    QCoreApplication::instance()->removeNativeEventFilter(this);
    bindWindow(nullptr);
    for (const auto icon : m_icons) {
        if (icon) {
            DestroyIcon(icon);
        }
    }
    if (m_comInitialized) {
        CoUninitialize();
    }
}

WindowsTaskbar::ThumbnailState WindowsTaskbar::thumbnailState() const {
    const auto &music = m_engine->app->music;
    const auto &player = music.player;
    const auto track = player.current;
    const bool hasTrack = !track.isEmpty();
    const bool canSkip = hasTrack && !player.queue.isEmpty();
    const bool canLike = hasTrack && track["kind"] == "song" && music.editable() && !music.uid.isEmpty() &&
                         !music.writeLoading && music.canMutate("/like");
    const bool liked = (music.likedIDs && MusicData::indexOf(*music.likedIDs, track["id"]) >= 0) ||
                       MusicData::indexOfId(music.lists[1], track["id"].toString()) >= 0 ||
                       music.subscriptionStates.value(track["key"].toString()) == "subscribed";
    ThumbnailState state;
    state.enabled[int(ThumbnailButton::Previous)] = canSkip;
    // 加载中仍允许暂停载入意图；失败后的同一个按钮也负责重试。
    state.enabled[int(ThumbnailButton::Toggle)] = hasTrack;
    state.enabled[int(ThumbnailButton::Next)] = canSkip;
    state.enabled[int(ThumbnailButton::Like)] = canLike;
    // 图标、提示与命令同源：加载中按等待暂停意图，其余按播放意图。
    state.playing = toggleWantsPause();
    state.liked = liked;
    // 服务模式下暂停意图只存在于服务快照，必须用 waitsForPause() 而不是本地字段。
    state.waitingForPause = hasTrack && player.waitsForPause();
    state.loading = hasTrack && player.loading;
    return state;
}

bool WindowsTaskbar::buttonEnabled(ThumbnailButton button) const {
    return thumbnailState().enabled[int(button)];
}

void WindowsTaskbar::activateButton(ThumbnailButton button) {
    if (!buttonEnabled(button)) {
        return;
    }
    QString action;
    switch (button) {
    case ThumbnailButton::Previous:
        action = QStringLiteral("player:prev");
        break;
    case ThumbnailButton::Toggle: {
        // 图标、提示与命令使用同一判定（toggleWantsPause）：加载中看等待暂停意图，
        // 否则冷加载取址阶段 requested/playing 都为假，会把「暂停加载」发成恢复。
        // 失败后的同一颗按钮负责重试，重试和换曲重载都只能回到 toggle() 的失败分支。
        const auto model = thumbnailState();
        action = playbackFailed() ? QStringLiteral("player:toggle")
                 : model.playing  ? QStringLiteral("player:pause")
                                  : QStringLiteral("player:resume");
        break;
    }
    case ThumbnailButton::Next:
        action = QStringLiteral("player:next");
        break;
    case ThumbnailButton::Like:
        action = QStringLiteral("music:like-current");
        break;
    }
    m_buttonAction(action);
    updateButtons();
}

void WindowsTaskbar::updateButtons() {
    if (!m_taskbar || !m_window || !m_handle) {
        return;
    }
    const auto model = thumbnailState();
    const int state = model.packed();
    if (m_buttonsAdded && state == m_lastState) {
        return;
    }
    const auto &player = m_engine->app->music.player;
    const std::array<int, 4> icons{Previous, model.playing ? Pause : Play, Next, model.liked ? Liked : Like};
    const std::array<QString, 4> tips{QStringLiteral("上一首"), toggleTooltip(), QStringLiteral("下一首"),
                                      model.liked ? QStringLiteral("取消喜欢") : QStringLiteral("喜欢")};
    std::array<THUMBBUTTON, 4> buttons{};
    for (int i = 0; i < int(buttons.size()); ++i) {
        auto &button = buttons[i];
        button.dwMask = THB_ICON | THB_TOOLTIP | THB_FLAGS;
        button.iId = FirstButtonId + UINT(i);
        button.hIcon = m_icons[icons[i]];
        lstrcpynW(button.szTip, reinterpret_cast<const wchar_t *>(tips[i].utf16()),
                  int(std::size(button.szTip)));
        button.dwFlags = model.enabled[i] ? THBF_ENABLED : THBF_DISABLED;
    }
    auto applyButtons = [&](HWND target) {
        return m_buttonsAdded ? m_taskbar->ThumbBarUpdateButtons(target, UINT(buttons.size()), buttons.data())
                              : m_taskbar->ThumbBarAddButtons(target, UINT(buttons.size()), buttons.data());
    };
    auto result = applyButtons(m_handle);
    if (m_iconHandle) {
        const auto iconResult = applyButtons(m_iconHandle);
        if (FAILED(result)) {
            result = iconResult;
        }
    }
    if (SUCCEEDED(result)) {
        m_buttonsAdded = true;
        m_lastState = state;
        m_submittedTips = tips;
        updateTaskbarTooltip();
    } else {
        qWarning() << "Taskbar thumbnail toolbar update failed:" << result;
    }
}

bool WindowsTaskbar::nativeEventFilter(const QByteArray &, void *message, qintptr *result) {
    const auto event = static_cast<MSG *>(message);
    if (m_createdMessage && event->message == m_createdMessage) {
        m_readyWindows.insert(quintptr(event->hwnd));
        if (event->hwnd == m_handle) {
            resetToolbar();
            initializeToolbar();
        }
        return false;
    }
    if (event->message == WM_NCDESTROY) {
        m_readyWindows.remove(quintptr(event->hwnd));
        if (event->hwnd == m_handle) {
            resetToolbar();
            m_handle = nullptr;
        }
    }
    if (!m_window || event->hwnd != m_handle) {
        // 隐藏标签的同步消息由它自己的窗口过程处理，这里不重复接管。
        return false;
    }
    if (handleWindowEvent(*event, result)) {
        return true;
    }
    if (event->hwnd == m_handle && m_window->flags().testFlag(Qt::FramelessWindowHint)) {
        if (event->message == WM_NCCALCSIZE && event->wParam) {
            // Retain the custom title bar; maximized client geometry must exclude
            // the taskbar. In fullscreen, keep the rectangle proposed by Qt.
            if (!m_engine->nativeFullscreenRequested() && IsZoomed(m_handle)) {
                auto &client = reinterpret_cast<NCCALCSIZE_PARAMS *>(event->lParam)->rgrc[0];
                MONITORINFO monitor{sizeof(MONITORINFO)};
                if (GetMonitorInfoW(MonitorFromRect(&client, MONITOR_DEFAULTTONEAREST), &monitor)) {
                    client = monitor.rcWork;
                }
            }
            *result = 0;
            return true;
        }
        if (event->message == WM_NCHITTEST && !m_engine->nativeFullscreenRequested()) {
            POINT point{short(LOWORD(event->lParam)), short(HIWORD(event->lParam))};
            ScreenToClient(m_handle, &point);
            const auto dpr = m_window->devicePixelRatio();
            const QPointF logical(point.x / dpr, point.y / dpr);
            if (logical.y() >= 0 && logical.y() < 32) {
                // WindowChrome 的三个窗口按钮及多屏时的换屏按钮各占 44 个逻辑像素。
                const int buttons = QGuiApplication::screens().size() > 1 ? 4 : 3;
                const int border = IsZoomed(m_handle) ? 0 : 5;
                if (logical.y() >= border && logical.x() >= border &&
                    logical.x() < m_window->width() - 44 * buttons) {
                    *result = HTCAPTION;
                    return true;
                }
            }
        }
    }
    return false;
}
