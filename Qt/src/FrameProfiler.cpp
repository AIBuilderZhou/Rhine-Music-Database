#include <QtGlobal>
#include "FrameProfiler.h"
#include "AppleTransitionPlan.h"
#include "AudioOutputFormat.h"
#include "DiagnosticsDirectory.h"
#ifdef Q_OS_IOS
#include "IOSWindow.h"
#endif

#include "fg/FgConfig.h"
#include "Engine.h"
#include "ProcessMetrics.h"
#include "render/RenderModePolicy.h"
#ifdef Q_OS_DARWIN
#include "render/MetalRenderDiagnostics.h"
#endif
#if defined(Q_OS_IOS) || defined(Q_OS_MACOS) || defined(Q_OS_WIN)
#include "render/HudPaintStats.h"
#endif
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSaveFile>
#include <QScreen>
#include <QStandardPaths>
#include <QSysInfo>
#include <QThread>
#include <QTimeZone>
#include <QUrl>
#include <QUuid>
#include <algorithm>
#include <cmath>
#include <rhi/qrhi.h>
#include <QDateTime>
#include <QJsonArray>
#include <QQuickWindow>

namespace {
#ifdef Q_OS_IOS
/** 与崩溃报告共用目录，只枚举性能面板生成的文件。 */
QFileInfoList performanceReports(const QDir &directory) {
    return directory.entryInfoList({QStringLiteral("rhine-performance-*.json")},
                                   QDir::Files | QDir::NoSymLinks, QDir::Time);
}
#endif

QString transitionTime(qint64 ms) {
    return QStringLiteral("%1:%2.%3")
        .arg(ms / 60000, 2, 10, QLatin1Char('0'))
        .arg(ms / 1000 % 60, 2, 10, QLatin1Char('0'))
        .arg(ms % 1000, 3, 10, QLatin1Char('0'));
}

QString playbackRateLine(const QJsonObject &audio) {
    const auto rate = audio["nativeRenderedTempo"].toDouble(audio["nativePlayingRate"].toDouble());
    QString status;
    if (audio["playing"].toBool()) {
        if (audio["nativeRateRestoring"].toBool()) {
            return QStringLiteral("当前曲目  %1× → 1.000× · 回速中").arg(rate, 0, 'f', 3);
        }
        if (audio["nativeRateRestored"].toBool()) {
            status = QStringLiteral("已恢复原速");
        } else if (std::abs(rate - 1.0) <= 0.001) {
            status = QStringLiteral("原速播放");
        } else {
            status = QStringLiteral("变速播放");
        }
    } else if (audio["latchedError"].toBool()) {
        status = QStringLiteral("播放失败");
    } else if (audio["requested"].toBool()) {
        status = QStringLiteral("等待播放");
    } else if (audio["mediaStatus"].toInt() == QMediaPlayer::EndOfMedia) {
        status = QStringLiteral("已播完");
    } else {
        status = QStringLiteral("暂停");
    }
    const double playingRate = audio["playing"].toBool() ? rate : 0.0;
    return QStringLiteral("当前曲目  %1 · %2×").arg(status).arg(playingRate, 0, 'f', 3);
}

QString nextTransitionLines(const QJsonObject &audio) {
    using Phase = AppleTransitionPlan::Phase;
    using Kind = AppleTransitionPlan::Kind;
    if (!audio.contains("transitionPhase")) {
        using Preparation = AppleTransitionPreparation;
        switch (Preparation(audio["transitionPreparation"].toInt())) {
        case Preparation::WaitingForPlayback:
            return QStringLiteral("等待当前曲目开始播放");
        case Preparation::ResolvingSource:
            return QStringLiteral("正在获取下一首音源");
        case Preparation::Accepted:
            return QStringLiteral("转场未就绪 · 自然切换");
        case Preparation::SourceUnavailable:
            return QStringLiteral("下一首音源获取失败 · 自然切换");
        case Preparation::PlaybackUnavailable:
            return QStringLiteral("当前音源或输出无法预载 · 自然切换");
        case Preparation::Natural:
            return QStringLiteral("自然切换");
        }
        return {};
    }
    if (!audio.contains("transitionKind")) {
        return QStringLiteral("正在预载音源并分析");
    }

    const auto kind = Kind(audio["transitionKind"].toInt());
    QString text;
    switch (kind) {
    case Kind::Original:
        text = QStringLiteral("自然切换");
        break;
    case Kind::Trim:
        text = QStringLiteral("跳过首尾静音");
        break;
    case Kind::Fade:
        text = QStringLiteral("原速淡化");
        break;
    case Kind::BeatMatch:
        text = audio["transitionAlignment"].toInt() == int(AppleTransitionPlan::Alignment::Bar)
                   ? QStringLiteral("保音高对拍 · 小节首拍对齐")
                   : QStringLiteral("保音高对拍 · 拍点对齐");
        break;
    }
    const auto phase = Phase(audio["transitionPhase"].toInt());
    if (phase == Phase::Unavailable) {
        text = QStringLiteral("已分析 · 本次自然切换");
    } else if (phase == Phase::Recovering) {
        text = QStringLiteral("转场中断 · 正在恢复当前曲目音量");
    } else if (phase == Phase::Armed) {
        text += audio["transitionIncomingPlaying"].toBool() ? QStringLiteral(" · 切入中")
                                                            : QStringLiteral(" · 已调度");
    } else if (phase == Phase::Ready) {
        text += QStringLiteral(" · 已预卷");
    } else if (phase == Phase::Waiting && kind != Kind::Original) {
        text += QStringLiteral(" · 已分析，等待切入");
    } else if (phase == Phase::Loading || phase == Phase::Seeking || phase == Phase::Prerolling) {
        text += QStringLiteral(" · 预卷中");
    }
    if (kind != Kind::Original && phase != Phase::Unavailable && phase != Phase::Recovering) {
        text += QStringLiteral("\n当前出点 %1 · 下一首入点 %2\n切入速度 %3× · 叠播 %4 ms")
                    .arg(transitionTime(audio["transitionAtMs"].toInteger()),
                         transitionTime(audio["transitionIncomingMs"].toInteger()))
                    .arg(audio["transitionRate"].toDouble(), 0, 'f', 3)
                    .arg(audio["transitionOverlapMs"].toInteger());
    }
    static const QStringList notes{"C", "C♯", "D", "E♭", "E", "F", "F♯", "G", "A♭", "A", "B♭", "B"};
    const auto tonic = audio["transitionIncomingTonic"].toInt(-1);
    const auto outgoingBpm = audio["transitionOutgoingBpm"].toDouble();
    const auto bpm = audio["transitionIncomingBpm"].toDouble();
    const auto barMs = audio["transitionIncomingBarMs"].toInteger(-1);
    const auto key = tonic >= 0 && tonic < notes.size()
                         ? notes[tonic] + (audio["transitionIncomingMinor"].toBool() ? " 小调" : " 大调")
                         : QStringLiteral("未识别");
    auto tempo = bpm > 0 ? QStringLiteral("%1 BPM").arg(bpm, 0, 'f', 1) : QStringLiteral("未识别");
    if (bpm > 0 && outgoingBpm > 0) {
        tempo.prepend(QStringLiteral("%1 → ").arg(outgoingBpm, 0, 'f', 1));
    }
    const auto bar = barMs >= 0 ? QStringLiteral("%1 · %2 拍/小节")
                                      .arg(transitionTime(barMs))
                                      .arg(audio["transitionIncomingBeatsPerBar"].toInt())
                                : QStringLiteral("未识别");
    return text + QStringLiteral("\n调性 %1 · 拍速 %2\n小节首拍 %3").arg(key, tempo, bar);
}

/** 当前场景图使用的图形 API 名；性能面板、设置页与环境诊断共用同一份显示文本。 */
QString graphicsApiName(QQuickWindow *window) {
    if (!window || !window->rendererInterface()) {
        return {};
    }
    switch (window->rendererInterface()->graphicsApi()) {
    case QSGRendererInterface::Metal:
        return QStringLiteral("Metal");
    case QSGRendererInterface::Direct3D12:
        return QStringLiteral("Direct3D12");
    case QSGRendererInterface::Vulkan:
        return QStringLiteral("Vulkan");
    case QSGRendererInterface::OpenGL:
        return QStringLiteral("OpenGL");
    case QSGRendererInterface::Software:
        return QStringLiteral("Software");
    default:
        return {};
    }
}
} // namespace

/**
 * 复用原生计时与 Qt 渲染信号；关闭面板且没有录制时不运行采样定时器。
 * 命令行 CSV 保留原格式，用户诊断只记录白名单性能数值，不采集业务内容。
 */
FrameProfiler::FrameProfiler(Engine *engine, const QString &path, QObject *parent)
    : QObject(parent), m_engine(engine), file(path), stream(&file) {
    clock.start();
    epochMs = QDateTime::currentMSecsSinceEpoch();
    setReportDirectory(diagnosticsDirectory());
    m_sampleTimer.setInterval(500);
    // 详情默认 1 s 重建一次：headline（一行）保持 500 ms，长文本的布局次数减半。
    // 设成 0 表示每次采样都重建，用于排查"数字跳得太慢"。
    {
        bool ok = false;
        const int configured = qEnvironmentVariableIntValue("RHINE_PROFILER_DETAILS_MS", &ok);
        if (ok && configured >= 0) {
            m_detailsIntervalMs = configured;
        }
    }
    connect(&m_sampleTimer, &QTimer::timeout, this, &FrameProfiler::sample);
    connect(engine, &Engine::updated, this, &FrameProfiler::collectStep);
    connect(qApp, &QCoreApplication::aboutToQuit, this, [this] {
        if (m_recording) {
            saveRecording();
        }
    });
    if (!path.isEmpty()) {
        if (file.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
            // 新列一律追加在末尾：旧分析脚本按列号读前 14 列，插在中间会让历史数据整体错位。
            // 新增列口径：fg_* 取呈现层最近一次 publish 的值，ledger_* 来自
            // Engine::performance() 的异步快照——两者都不保证与同一行的 render_frames 属于
            // 同一帧；ledger_*_peak 是最近 240 个渲染帧的**滚动**峰值（不是 lifetime 峰值）。
            stream << "timestamp_ms,step_cpu_ms,scene_native_ms,scene_metadata_ms,scene_buffers_ms,"
                      "latest_present_gap_ms,latest_sync_cpu_ms,latest_submit_cpu_ms,presents,draws,"
                      "returning_cards,culled_cards,shadow_only_cards,latest_gpu_draw_calls,"
                      "gpu_timing_status,render_frames,fg_frame_id,fg_frame_ms,fg_swapchain_recreates,"
                      "fg_device_idle_waits,fg_resize_skips,"
                      "fg_submits_per_frame,fg_slot_wait_ms,fg_begin_p95_ms,fg_begin_p99_ms,"
                      "fg_end_p95_ms,fg_end_p99_ms,"
                      "ledger_resources_peak,ledger_resources_peak_frame,ledger_texture_bytes_peak,"
                      "ledger_texture_bytes_peak_frame,ledger_frame_bindings,ledger_frame_cover_uploads,"
                      "ledger_cover_uploads_per_frame,ledger_cover_retransmit_per_kframe,gpu_time_ms,"
                      "fg_presented,fg_interpolated,fg_rendered,archive_sync_ms,application_ms,hud_draw_ms,"
                      "fg_present_epoch_ms,fg_scene_layer_ms,fg_scene_begin_ms,fg_scene_sync_ms,"
                      "fg_scene_record_ms,fg_scene_submit_ms,fg_overlay_layer_ms,fg_overlay_begin_ms,"
                      "fg_overlay_sync_ms,fg_overlay_record_ms,fg_overlay_submit_ms,"
                      "hud_paints_total,hud_dirty_pixels_total,hud_canvas_pixels_total\n";
        } else {
            qWarning() << "Cannot open frame profile:" << file.errorString();
        }
    }
    updateSampling();
}

/** 渲染线程只写原子计数与有界帧间隔队列，文件和业务状态始终由 GUI 线程访问。 */
void FrameProfiler::attach(QQuickWindow *window) {
    if (m_window) {
        if (m_window == window) {
            return; // 同一个窗口重复 attach：不建第二组连接
        }
        // 窗口销毁并重建时会带着新窗口回来；旧窗口的 QPointer 可能尚未清空（deleteLater 尚未执行），
        // 这里先断开旧连接再挂新窗口。
        disconnect(m_window, nullptr, this, nullptr);
    }
    m_window = window;
    connect(
        window, &QQuickWindow::beforeSynchronizing, this,
        [this] {
            syncTimer.invalidate();
            if (m_enabled.load(std::memory_order_relaxed)) {
                syncTimer.start();
            }
        },
        Qt::DirectConnection);
    connect(
        window, &QQuickWindow::afterSynchronizing, this,
        [this] {
            if (m_enabled.load(std::memory_order_relaxed) && syncTimer.isValid()) {
                syncNs.store(syncTimer.nsecsElapsed(), std::memory_order_relaxed);
            }
        },
        Qt::DirectConnection);
    connect(
        window, &QQuickWindow::beforeRendering, this,
        [this] {
            renderTimer.invalidate();
            if (m_enabled.load(std::memory_order_relaxed)) {
                renderTimer.start();
                QMutexLocker lock(&m_gapMutex);
                if (m_adapterName.isEmpty() && m_window) {
                    auto *renderer = m_window->rendererInterface();
                    auto *rhi = static_cast<QRhi *>(
                        renderer->getResource(m_window, QSGRendererInterface::RhiResource));
                    if (rhi) {
                        m_adapterName = QString::fromUtf8(rhi->driverInfo().deviceName);
                    }
                    m_backendName = graphicsApiName(m_window);
                }
            }
        },
        Qt::DirectConnection);
    connect(
        window, &QQuickWindow::afterRendering, this,
        [this, window] {
            if (m_enabled.load(std::memory_order_relaxed) && renderTimer.isValid()) {
                submitNs.store(renderTimer.nsecsElapsed(), std::memory_order_relaxed);
#ifdef Q_OS_DARWIN
                RhineRender::observeMetalWindow(window);
#else
                Q_UNUSED(window);
#endif
            }
        },
        Qt::DirectConnection);
    connect(
        window, &QQuickWindow::frameSwapped, this,
        [this] {
            if (!m_enabled.load(std::memory_order_relaxed)) {
                return;
            }
            const auto now = clock.nsecsElapsed();
            const auto previous = presentNs.exchange(now, std::memory_order_relaxed);
            presentGapNs.store(previous ? now - previous : 0, std::memory_order_relaxed);
            presents.fetch_add(1, std::memory_order_relaxed);
            QMutexLocker lock(&m_gapMutex);
            if (previous && m_gapsMs.size() < 4096) {
                m_gapsMs.append((now - previous) / 1000000.);
            }
            if (m_capture.load(std::memory_order_relaxed)) {
                if (m_trace.size() < 36000) {
                    m_trace.append({now, previous ? now - previous : 0,
                                    syncNs.load(std::memory_order_relaxed),
                                    submitNs.load(std::memory_order_relaxed)});
                } else {
                    ++m_omittedTraceFrames;
                }
            }
        },
        Qt::DirectConnection);
    // 隐藏窗口暂停实时面板刷新；录制仍每秒两次采样，保留后台资源释放证据。
    connect(window, &QWindow::visibilityChanged, this, [this] { updateSampling(); });
    updateSampling();
}

void FrameProfiler::collectStep() {
    if (!m_enabled.load(std::memory_order_relaxed)) {
        return;
    }
    const auto &timings = m_engine->scene.timings;
    ++m_stepCount;
    m_stepTotalMs += timings.engineMs;
    m_stepMaxMs = qMax(m_stepMaxMs, timings.engineMs);
    if (!file.isOpen()) {
        return;
    }
    // GUI 和渲染线程采样不同步，最近一次呈现间隔不是 GPU 耗时。
    const auto frame = m_engine->frame();
    // performance() 只取一次：同一行里要读多个键，分开调用会跨帧、互相矛盾。
    const QVariantMap performance = m_engine->performance();
    // 帧号与整帧耗时只有呈现层知道（Engine 只记渲染帧数），所以单独取一份。
    const RhineFg::Stats fg = RhineFg::stats();
    stream << epochMs + clock.elapsed() << ',' << timings.engineMs << ',' << timings.simulateMs << ','
           << timings.metadataMs << ',' << timings.buffersMs << ','
           << presentGapNs.load(std::memory_order_relaxed) / 1000000. << ','
           << syncNs.load(std::memory_order_relaxed) / 1000000. << ','
           << submitNs.load(std::memory_order_relaxed) / 1000000. << ','
           << presents.load(std::memory_order_relaxed) << ',' << frame["draws"].toArray().size() << ','
           << frame["returningCards"].toInt() << ',' << frame["culledCards"].toInt() << ','
           << frame["shadowCards"].toInt() << ',' << performance.value("gpuDrawCalls").toULongLong()
           << ','
           // "没测到"和"没请求"必须能分开：只写一个空的 gpu 时间，事后没法判断
           // 是驱动不给样本还是我们没开时间戳（"没测到"是否成立就靠这一列）。
           << performance.value("gpuTimingStatus").toString() << ','
           << performance.value("renderFrames").toULongLong() << ',' << fg.frameId << ',' << fg.frameMs << ','
           << fg.swapchainRecreates << ',' << fg.deviceIdleWaits << ',' << fg.resizeSkips
           << ','
           // 提交次数与两个离屏边界的等待（begin=帧槽等待，end=离屏收尾）。
           << fg.submitsPerFrame << ',' << fg.slotWaitMs << ',' << fg.beginP95Ms << ',' << fg.beginP99Ms
           << ',' << fg.endP95Ms << ',' << fg.endP99Ms
           << ','
           // 整帧资源账本（峰值是滚动 240 帧，帧号对得上 render_frames）。
           << performance.value("gpuResourcesPeak").toULongLong() << ','
           << performance.value("gpuResourcesPeakFrame").toULongLong() << ','
           << performance.value("gpuTextureBytesPeak").toULongLong() << ','
           << performance.value("gpuTextureBytesPeakFrame").toULongLong() << ','
           << performance.value("frameBindings").toULongLong() << ','
           << performance.value("frameCoverUploads").toULongLong() << ','
           << performance.value("coverUploadsPerFrame").toDouble() << ','
           << performance.value("coverRetransmitPerKFrame").toDouble()
           << ','
           // 最近一次完成的整帧 GPU 时间；FG 开关的 A/B 成本靠它与 render_frames 一起折算。
           << performance.value("gpuTimeMs").toDouble() << ',' << fg.presented << ',' << fg.interpolated
           << ',' << fg.rendered << ',' << timings.archiveSyncMs << ',' << timings.applicationMs << ','
           << timings.hudDrawMs << ',' << fg.lastProfiledPresentMs;
    for (const auto &layer : {fg.sceneLayerTiming, fg.overlayLayerTiming}) {
        stream << ',' << layer.totalMs << ',' << layer.beginMs << ',' << layer.syncMs << ',' << layer.recordMs
               << ',' << layer.submitMs;
    }
#if defined(Q_OS_IOS) || defined(Q_OS_MACOS) || defined(Q_OS_WIN)
    const auto &hudPaint = RhineRender::hudPaintStats();
    stream << ',' << hudPaint.paints.load(std::memory_order_relaxed) << ','
           << hudPaint.dirtyPixels.load(std::memory_order_relaxed) << ','
           << hudPaint.canvasPixels.load(std::memory_order_relaxed);
#else
    // Keep the CSV columns present when the HUD backend has no paint counters.
    stream << ",,,";
#endif
    stream << '\n';
}

FrameProfiler::~FrameProfiler() {
    m_enabled.store(false, std::memory_order_relaxed);
#ifdef Q_OS_DARWIN
    RhineRender::setMetalDiagnosticsEnabled(false);
    if (m_recording) {
        RhineRender::markMetalDiagnosticsRecording(false);
    }
#endif
    m_capture.store(false, std::memory_order_relaxed);
    if (file.isOpen()) {
        stream.flush();
    }
}

void FrameProfiler::toggleVisible() {
    m_visible = !m_visible;
    updateSampling();
    emit visibleChanged();
    emit changed();
}

void FrameProfiler::toggleRecording() {
    if (m_recording) {
        saveRecording();
    } else if (!m_samples.isEmpty()) {
        saveRecording();
    } else {
        startRecording();
    }
}

void FrameProfiler::setReportDirectory(const QString &directory) {
    if (m_recording) {
        return;
    }
    m_directory = directory;
#ifdef Q_OS_IOS
    const auto reports = performanceReports(QDir(m_directory));
    m_reportPath = reports.isEmpty() ? QString() : reports.first().absoluteFilePath();
    emit recordingChanged();
#endif
}

bool FrameProfiler::sharesReports() const {
#ifdef Q_OS_IOS
    return true;
#else
    return false;
#endif
}

bool FrameProfiler::reportShareEnabled() const {
#ifdef Q_OS_IOS
    return !m_recording && !m_saving && !m_sharingReport && !m_reportPath.isEmpty();
#else
    return false;
#endif
}

void FrameProfiler::openReportFolder() {
#ifndef Q_OS_IOS
    if (QDir().mkpath(m_directory)) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(m_directory));
    }
#endif
}

void FrameProfiler::shareReport() {
#ifdef Q_OS_IOS
    if (!reportShareEnabled()) {
        return;
    }
    if (!QFileInfo(m_reportPath).isFile()) {
        m_reportPath.clear();
        m_status = QStringLiteral("诊断报告已不存在，请重新收集。");
    } else {
        // 分享扩展可能延后读取文件；系统回调结束之前保留本次报告。
        m_sharingReport = shareIOSFile(m_reportPath, [profiler = QPointer(this)] {
            if (profiler) {
                profiler->m_sharingReport = false;
                emit profiler->recordingChanged();
            }
        });
        m_status = m_sharingReport ? QStringLiteral("诊断收集已完成，可以分享报告。")
                                   : QStringLiteral("无法打开系统分享面板，请重试。");
    }
    emit recordingChanged();
    emit statusChanged();
    emit changed();
#endif
}

/** 只在需要时开启原生计时，重置统计基线，避免把暂停期间的时间当成卡顿。 */
bool FrameProfiler::windowShown() const {
    if (m_window) {
        return m_window->isVisible() && m_window->visibility() != QWindow::Minimized;
    }
    // FG 呈现层接管窗口时 attach() 从未被调用，这里没有 QQuickWindow 可问。
    // 退回看呈现层的统计，否则 shown 恒为 false、采样器永远不启动，
    // 面板就停在"等待采样"——帧生成模式下监视器全空就是这个原因。
    return RhineFg::stats().layerActive;
}

void FrameProfiler::updateSampling() {
    const bool shown = windowShown();
    const bool enabled = (m_visible && shown) || m_recording || file.isOpen();
#ifdef Q_OS_DARWIN
    RhineRender::setMetalDiagnosticsEnabled((m_visible && shown) || m_recording);
#endif
    m_engine->host.enablePlaybackDiagnostics((m_visible && shown) || m_recording);
    const bool previous = m_enabled.exchange(enabled, std::memory_order_relaxed);
    if (enabled != previous) {
        if (enabled) {
            m_detailsBuiltMs = 0; // 刚打开就补一次详情，别让用户先看 1 秒空白。
            m_previousProfiling = m_engine->scene.isProfiling();
            m_engine->scene.profileFrames(true);
            m_previousSampleNs = clock.nsecsElapsed();
            m_previousCpuNs = readProcessMetrics().cpuNanoseconds;
            m_previousPresents = presents.load(std::memory_order_relaxed);
            const auto fg = RhineFg::stats();
            m_previousFgPresented = fg.presented;
            m_previousFgInterpolated = fg.interpolated;
            m_previousFgRendered = fg.rendered;
            m_previousSceneFrames = m_engine->performance().value("renderFrames").toULongLong();
        } else {
            m_engine->scene.profileFrames(m_previousProfiling);
        }
        presentNs.store(0, std::memory_order_relaxed);
        QMutexLocker lock(&m_gapMutex);
        m_gapsMs.clear();
        m_stepCount = 0;
        m_stepTotalMs = m_stepMaxMs = 0;
    }
    // 纯命令行 CSV 沿用事件驱动写入，不额外唤醒窗口。
    if ((m_visible && shown) || m_recording) {
        m_sampleTimer.start();
    } else {
        m_sampleTimer.stop();
    }
}

/** 聚合半秒内的实际呈现事件，保留帧间隔尾部和峰值；采样本身不请求场景绘制。 */
void FrameProfiler::sample() {
    const auto now = clock.nsecsElapsed();
    const auto elapsedNs = qMax<qint64>(1, now - m_previousSampleNs);
    const auto process = readProcessMetrics();
    const auto count = presents.load(std::memory_order_relaxed);
    const auto resources = m_engine->performance();
    const auto sceneFrames = resources.value("renderFrames").toULongLong();
    QList<double> gaps;
    {
        QMutexLocker lock(&m_gapMutex);
        gaps.swap(m_gapsMs);
    }
    std::sort(gaps.begin(), gaps.end());
    const auto percentile = [&gaps](double fraction) {
        if (gaps.isEmpty()) {
            return 0.;
        }
        return gaps[qBound<qsizetype>(0, qsizetype(std::ceil(gaps.size() * fraction)) - 1, gaps.size() - 1)];
    };
    const auto over = [&gaps](double milliseconds) {
        return int(std::count_if(gaps.begin(), gaps.end(),
                                 [milliseconds](double gap) { return gap > milliseconds; }));
    };
    const double cpu = process.cpuNanoseconds >= 0 && m_previousCpuNs >= 0
                           ? qMax(0., (process.cpuNanoseconds - m_previousCpuNs) * 100. / elapsedNs)
                           : -1.;
    m_metrics.clear();
    for (const auto *key : {"idle", "sceneSleeping", "visible", "steps", "sceneUpdates", "hudUpdates",
                            "renderFrames", "gpuResources", "bindingCreations", "gpuMusicTextureBytes",
                            "coverUploads", "gpuDrawCalls", "timerActive",
                            // 整帧资源账本：峰值是最近 240 个渲染帧的滚动峰值，
                            // *_peak_frame 是持有该峰值的渲染帧号（与 renderFrames 同口径）。
                            "gpuResourcesPeak", "gpuResourcesPeakFrame", "gpuTextureBytesPeak",
                            "gpuTextureBytesPeakFrame", "frameBindings", "frameCoverUploads",
                            "coverUploadsPerFrame", "coverRetransmitPerKFrame", "resourceBudgetMb"}) {
        m_metrics.insert(QString::fromLatin1(key), resources.value(QString::fromLatin1(key)));
    }
    m_metrics.insert("elapsedMs", clock.elapsed() - m_recordStartedMs);
    m_metrics.insert("sampleDurationMs", elapsedNs / 1000000.);
    m_metrics.insert("qtFps", (count - m_previousPresents) * 1000000000. / elapsedNs);
    m_metrics.insert("sceneFps", (sceneFrames - m_previousSceneFrames) * 1000000000. / elapsedNs);
    m_metrics.insert("presentCount", qulonglong(count));
    m_metrics.insert("gapSamples", gaps.size());
    m_metrics.insert("gapP50Ms", percentile(.5));
    m_metrics.insert("gapP95Ms", percentile(.95));
    m_metrics.insert("gapP99Ms", percentile(.99));
    m_metrics.insert("gapMaxMs", gaps.isEmpty() ? 0. : gaps.last());
    m_metrics.insert("over33ms", over(33.333));
    m_metrics.insert("over50ms", over(50));
    m_metrics.insert("over100ms", over(100));
    m_metrics.insert("mainProcessResidentBytes", process.residentBytes);
    m_metrics.insert("mainProcessCpuOneCorePercent", cpu);
    m_metrics.insert("stepSamples", qulonglong(m_stepCount));
    const auto hud = m_engine->state();
    m_metrics.insert("compactLayout", hud.value("compactLayout").toBool());
    m_metrics.insert("sceneMode", hud.value("mode"));
    m_metrics.insert("archiveOverview", m_engine->frame().value("archiveOverview").toDouble());
    m_metrics.insert("hudModal", hud.value("modal"));
    m_metrics.insert("lyricsMode", hud.value("lyricsMode"));
    m_metrics.insert("commentsMode", hud.value("commentsMode"));
    m_metrics.insert("sceneLayerVisible", m_engine->sceneLayerVisible());
    m_metrics.insert("sceneLayerFrozen", m_engine->sceneLayerFrozen());
    m_metrics.insert("stepMeanCpuMs", m_stepCount ? m_stepTotalMs / m_stepCount : 0.);
    m_metrics.insert("stepMaxCpuMs", m_stepMaxMs);
    m_metrics.insert("latestSyncCpuMs", syncNs.load(std::memory_order_relaxed) / 1000000.);
    m_metrics.insert("latestSubmitCpuMs", submitNs.load(std::memory_order_relaxed) / 1000000.);
    // HUD 局部重绘账本：本窗口内实际重画了多少像素。`hudDirtyPercent` 接近 100
    // 就说明命令流整屏都在变（局部重绘无效），远小于 100 才是这条优化在起作用。
#if defined(Q_OS_IOS) || defined(Q_OS_MACOS) || defined(Q_OS_WIN)
    {
        auto &hud = RhineRender::hudPaintStats();
        const quint64 hudPaints = hud.paints.exchange(0, std::memory_order_relaxed);
        const quint64 hudDirty = hud.dirtyPixels.exchange(0, std::memory_order_relaxed);
        const quint64 hudCanvas = hud.canvasPixels.exchange(0, std::memory_order_relaxed);
        const quint64 cullSeen = hud.cullConsidered.exchange(0, std::memory_order_relaxed);
        const quint64 cullSkip = hud.cullSkipped.exchange(0, std::memory_order_relaxed);
        m_metrics.insert("hudPaints", qulonglong(hudPaints));
        m_metrics.insert("hudDirtyPercent", hudCanvas > 0 ? 100. * double(hudDirty) / double(hudCanvas) : 0.);
        // 相交预筛命中率：滑列表时静态画面一条都没动，这个数应该很高。
        m_metrics.insert("hudCullPercent", cullSeen > 0 ? 100. * double(cullSkip) / double(cullSeen) : 0.);
    }
#endif
    m_metrics.insert("gpuTimeMs", resources.value("gpuTimeMs"));
    // 状态与数值分开透传：面板要在"没有样本"时说明是没样本、没请求还是设备不支持。
    m_metrics.insert("gpuTimingStatus", resources.value("gpuTimingStatus"));
#ifdef Q_OS_DARWIN
    m_metrics.insert("metalDiagnostics", RhineRender::takeMetalDiagnostics());
#endif
    {
        QMutexLocker lock(&m_gapMutex);
        m_metrics.insert("gpuAdapter", m_adapterName);
        m_metrics.insert("gpuBackend", m_backendName);
    }
    const RhineFg::Stats fg = RhineFg::stats();
    // 实际渲染尺寸必须是数值字段；QSize 直接放进 QVariantMap 会被 QJsonValue 转成 null。
    const auto renderer = m_engine->renderTelemetry.snapshot();
    const int renderWidth = renderer.value("renderWidth").toInt();
    const int renderHeight = renderer.value("renderHeight").toInt();
    const int displayWidth = renderer.value("displayWidth").toInt();
    const int displayHeight = renderer.value("displayHeight").toInt();
    m_metrics.insert("renderWidth", renderWidth);
    m_metrics.insert("renderHeight", renderHeight);
    m_metrics.insert("displayWidth", displayWidth);
    m_metrics.insert("displayHeight", displayHeight);
    m_metrics.insert("effectiveRenderScale", displayWidth > 0 ? double(renderWidth) / displayWidth : 0.);
#ifdef Q_OS_DARWIN
    const auto renderSettings = m_engine->renderConfiguration.snapshot();
    const bool fgGpuBudgetExceeded = renderer.value("details").toMap().value("presentation").toMap()
                                         .value("fgGpuBudgetExceeded").toBool();
    const auto renderMode = RhineRender::resolveRenderMode(
        renderSettings.renderPercent, renderSettings.supersample, renderSettings.modeName,
        renderSettings.interpolation && renderSettings.nativeInterpolationAvailable);
    const bool frameGenerationRequested = renderSettings.interpolation;
    const bool frameGenerationEffective =
        renderMode.frameGeneration && !fgGpuBudgetExceeded && m_engine->sceneLayer() == Engine::SceneLayer::Live;
#else
    constexpr bool fgGpuBudgetExceeded = false;
    const auto renderMode = RhineRender::currentRenderMode(qEnvironmentVariable("RHINE_AA_MODE"),
                                                           RhineFg::parseBool(qgetenv("RHINE_FG"), false));
    const bool frameGenerationRequested = renderMode.requestedFrameGeneration;
    const bool frameGenerationEffective = renderMode.frameGeneration &&
                                          fg.layerActive && fg.interpolationAvailable;
#endif
    m_metrics.insert("renderScalePercent", renderMode.renderPercent);
    m_metrics.insert("supersample", renderMode.supersample);
    m_metrics.insert("supersampling", renderMode.supersampling);
    m_metrics.insert("aaModeRequested", renderMode.requestedAaMode);
    m_metrics.insert("aaModeEffective", renderMode.aaMode);
    m_metrics.insert("frameGenerationRequested", frameGenerationRequested);
    m_metrics.insert("frameGenerationEffective", frameGenerationEffective);
    QString frameGenerationBlockedReason;
    if (renderMode.supersampling) {
        frameGenerationBlockedReason = QStringLiteral("supersampling");
    } else if (fgGpuBudgetExceeded) {
        frameGenerationBlockedReason = QStringLiteral("gpu-budget");
    }
    m_metrics.insert("frameGenerationBlockedReason", frameGenerationBlockedReason);
    // —— 帧生成呈现层 ——
    // FG 路径把 present 收归呈现层自己，Qt 的 frameSwapped 永远不会触发：上面的
    // qtFps / 帧间隔在那种模式下恒定是 0。所以这里改成读呈现层自己的统计，
    // 并在它接管时用它的数字覆盖同一批字段，保持下面 formatMetrics 的写法不变。
    const double fgPresentedFps = (fg.presented - m_previousFgPresented) * 1000000000. / elapsedNs;
    const double fgInterpolatedFps = (fg.interpolated - m_previousFgInterpolated) * 1000000000. / elapsedNs;
    const double fgRenderFps = (fg.rendered - m_previousFgRendered) * 1000000000. / elapsedNs;
    m_previousFgPresented = fg.presented;
    m_previousFgInterpolated = fg.interpolated;
    m_previousFgRendered = fg.rendered;
    m_metrics.insert("fgLayerActive", fg.layerActive);
    m_metrics.insert("fgDefaultWindow", fg.defaultWindow);
    m_metrics.insert("fgPresentedFps", fgPresentedFps);
    m_metrics.insert("fgInterpolatedFps", fgInterpolatedFps);
    m_metrics.insert("fgRenderFps", fgRenderFps);
    m_metrics.insert("fgInterpolationWanted", fg.interpolationWanted);
    m_metrics.insert("fgInterpolationAvailable", fg.interpolationAvailable);
    m_metrics.insert("fgInterpolationActive", fg.interpolationActive);
    m_metrics.insert("fgAcquireMs", fg.acquireMs);
    m_metrics.insert("fgSceneMs", fg.sceneMs);
    m_metrics.insert("fgPrepareMs", fg.prepareMs);
    m_metrics.insert("fgDispatchMs", fg.dispatchMs);
    m_metrics.insert("fgCompositeMs", fg.compositeMs);
    // 整帧耗时取代原来的"上屏"耗时：后者在 endFrame 之后重新起表，只量到记账语句，
    // 恒≈0 却占着一列指标，会让人误以为上屏不要钱。
    m_metrics.insert("fgFrameMs", fg.frameMs);
    m_metrics.insert("fgFrameId", fg.frameId);
    m_metrics.insert("fgSwapchainRecreates", fg.swapchainRecreates);
    m_metrics.insert("fgDeviceIdleWaits", fg.deviceIdleWaits);
    m_metrics.insert("fgResizeSkips", fg.resizeSkips);
    m_metrics.insert("fgAcquireTimeouts", fg.acquireTimeouts);
    // 帧槽等待 / 离屏收尾的 EMA 与原始分位分开暴露。面板要能回答"每帧提交几次、
    // begin 等槽多久、end 收尾多久"，而不是只有一个含混的"起始/收尾"。
    m_metrics.insert("fgSubmitsPerFrame", fg.submitsPerFrame);
    m_metrics.insert("fgSlotWaitMs", fg.slotWaitMs);
    m_metrics.insert("fgBeginMs", fg.beginMs);
    m_metrics.insert("fgEndMs", fg.endMs);
    m_metrics.insert("fgBeginP95Ms", fg.beginP95Ms);
    m_metrics.insert("fgBeginP99Ms", fg.beginP99Ms);
    m_metrics.insert("fgEndP95Ms", fg.endP95Ms);
    m_metrics.insert("fgEndP99Ms", fg.endP99Ms);
    m_metrics.insert("fgSwapchainImages", fg.swapchainImages);
    m_metrics.insert("fgSwapchainFormat", fg.swapchainFormat);
    // 呈现模式决定帧率上限：FG 层自己建的交换链知道确切值；走默认路径时交换链归 Qt，
    // 拿不到真实值，这里如实写"自管"而不是猜一个（实测默认路径是 FIFO ≈ 半刷新率）。
    m_metrics.insert("fgPresentMode", fg.layerActive && !fg.presentMode.isEmpty()
                                          ? fg.presentMode
                                          : QStringLiteral("Qt 自管"));
    m_metrics.insert("fgAdapter", fg.adapterName);
    m_metrics.insert("fgBackend", fg.backendName);
    m_metrics.insert("fgDepthReady", fg.depthReady);
    m_metrics.insert("fgMotionVectorsReady", fg.motionVectorsReady);
    m_metrics.insert("fgRenderWidth", fg.renderSize.width());
    m_metrics.insert("fgRenderHeight", fg.renderSize.height());
    m_metrics.insert("fgDisplayWidth", fg.displaySize.width());
    m_metrics.insert("fgDisplayHeight", fg.displaySize.height());
    if (fg.layerActive && !fg.defaultWindow) {
        // 自管呈现记录应用侧的提交完成时间。实际显示间隔由系统合成器和显示设备决定。
#ifdef Q_OS_LINUX
        // qtFps 在这里只是"场景渲染帧"：呈现计数含插值帧与重复帧，直接当帧率会让人
        // 误判 Vulkan 比 OpenGL 快，而动画推进其实更慢。标题上的数字另由下面的
        // headlineFps 决定，呈现/渲染/插值三个数在帧生成详情块里都能看到。
        m_metrics.insert("qtFps", m_metrics.value("sceneFps"));
#else
        m_metrics.insert("qtFps", fgPresentedFps);
#endif
        m_metrics.insert("presentCount", qulonglong(fg.presented));
        m_metrics.insert("gapSamples", fg.sampleCount);
        m_metrics.insert("gapP50Ms", fg.gapP50Ms);
        m_metrics.insert("gapP95Ms", fg.gapP95Ms);
        m_metrics.insert("gapP99Ms", fg.gapP99Ms);
        m_metrics.insert("gapMaxMs", fg.gapMaxMs);
        m_metrics.insert("over33ms", fg.over33);
        m_metrics.insert("over50ms", fg.over50);
        m_metrics.insert("over100ms", fg.over100);
        if (!fg.adapterName.isEmpty()) {
            m_metrics.insert("gpuAdapter", fg.adapterName);
        }
        if (!fg.backendName.isEmpty()) {
            m_metrics.insert("gpuBackend", fg.backendName);
        }
    }
#ifdef Q_OS_LINUX
    // Linux 自管呈现可能提交重复帧，面板沿用渲染帧与生成帧的统计口径。
    const bool interpolating = fg.layerActive && fg.interpolationAvailable && fg.interpolationWanted;
    m_metrics.insert("headlineFps",
                     interpolating ? fgRenderFps + fgInterpolatedFps : m_metrics.value("qtFps").toDouble());
#endif
    m_previousSampleNs = now;
    m_previousCpuNs = process.cpuNanoseconds;
    m_previousPresents = count;
    m_previousSceneFrames = sceneFrames;
    m_stepCount = 0;
    m_stepTotalMs = m_stepMaxMs = 0;
    auto audio = m_engine->host.playbackSnapshot();
    if (m_engine->app) {
        const auto &player = m_engine->app->music.player;
        audio["controllerFailed"] = player.failed;
        audio["controllerLoading"] = player.loading;
        audio["controllerPlaying"] = player.state["playing"].toBool();
    }
    m_metrics.insert("audio", audio.toVariantMap());
    if (m_visible && m_detailsEnabled) {
        updateTransitionDetails(audio);
    }
    // 详情按自己的节奏重建：面板收起时完全不建，展开时默认 1 s 一次。
    // headline 仍然每次采样都刷——它只有一行，重排成本可以忽略。
    const bool detailsDue = m_detailsBuiltMs == 0 || m_detailsIntervalMs <= 0 ||
                            clock.elapsed() - m_detailsBuiltMs >= m_detailsIntervalMs;
    const bool wantDetails = m_visible && m_detailsEnabled && detailsDue;
    if (m_visible) {
        formatMetrics(wantDetails);
    }
    if (wantDetails) {
        m_detailsBuiltMs = clock.elapsed();
    }
    if (m_recording) {
        m_samples.append(QJsonObject::fromVariantMap(m_metrics));
        const auto previousStatus = m_status;
        m_status =
            QStringLiteral("正在收集 %1 秒 · 最长 10 分钟").arg((clock.elapsed() - m_recordStartedMs) / 1000);
        if (m_status != previousStatus) {
            emit statusChanged();
        }
        if (!m_saving && (m_samples.size() >= 1200 || clock.elapsed() - m_recordStartedMs >= 600000)) {
            saveRecording();
        }
    }
    // 只发指标本身：QML 的 headline / details 各自绑更细的信号，不再被这条拖着重估。
    emit metricsChanged();
    emit changed();
}

void FrameProfiler::setDetailsEnabled(bool enabled) {
    if (m_detailsEnabled == enabled) {
        return;
    }
    m_detailsEnabled = enabled;
    if (enabled) {
        // 展开时立刻补一次，不等下一个刷新间隔。
        m_detailsBuiltMs = 0;
    }
    emit detailsEnabledChanged();
}

/** 单独刷新短文本，避免播放速率变化触发整个性能详情重排。 */
void FrameProfiler::updateTransitionDetails(const QJsonObject &audio) {
    QString text;
    const auto transition = m_engine->host.preference("apple-smart-transition");
    const bool transitionEnabled = transition.isEmpty() || transition == "on";
    if ((audio["outputBackend"].toInt() == 2 || audio["outputBackend"].toInt() == 3) &&
        transitionEnabled) {
        text = playbackRateLine(audio);
        if (m_engine->app) {
            const auto &player = m_engine->app->music.player;
            const auto next = player.queue.at(player.queue.nextIndex(player.mode));
            if (next.isEmpty() || PlaybackQueue::identity(next) == PlaybackQueue::identity(player.current)) {
                text += QStringLiteral("\n下一首  无");
            } else {
                text += QStringLiteral("\n下一首  %1\n%2")
                            .arg(next["title"].toString(), nextTransitionLines(audio));
            }
        }
    }
    if (text != m_transitionDetails) {
        m_transitionDetails = text;
        emit transitionDetailsChanged();
    }
}

void FrameProfiler::formatMetrics(bool withDetails) {
    const auto fps = m_metrics.value("headlineFps", m_metrics.value("qtFps")).toDouble();
    const auto headline = QStringLiteral("%1 FPS").arg(fps, 0, 'f', 0);
    if (headline != m_headline) {
        m_headline = headline;
        emit headlineChanged();
    }
    if (!withDetails) {
        return;
    }

    const auto adapter = m_metrics.value("gpuAdapter").toString();
    auto backend = m_metrics.value("gpuBackend").toString();
    if (backend.isEmpty()) {
        backend = graphicsApiName(m_window);
    }

    const bool customPresenter = m_metrics.value("fgLayerActive").toBool() &&
                                 !m_metrics.value("fgDefaultWindow").toBool();
    const auto dimension = [this, customPresenter](const char *key, const char *fgKey) {
        const int presenterSize = m_metrics.value(fgKey).toInt();
        return customPresenter && presenterSize > 0 ? presenterSize : m_metrics.value(key).toInt();
    };
    const int renderWidth = dimension("renderWidth", "fgRenderWidth");
    const int renderHeight = dimension("renderHeight", "fgRenderHeight");
    const int displayWidth = dimension("displayWidth", "fgDisplayWidth");
    const int displayHeight = dimension("displayHeight", "fgDisplayHeight");
    const auto resolution = [](int width, int height) {
        if (width <= 0 || height <= 0) {
            return QStringLiteral("—");
        }
        return QStringLiteral("%1 × %2").arg(width).arg(height);
    };
    auto renderSize = resolution(renderWidth, renderHeight);
    if (renderWidth > 0 && renderHeight > 0 && displayWidth > 0 && displayHeight > 0) {
        renderSize += QStringLiteral(" · %1%").arg(100.0 * renderWidth / displayWidth, 0, 'f', 0);
    }

    auto interpolation = QStringLiteral("关闭");
    if (m_metrics.value("frameGenerationEffective").toBool()) {
        interpolation = QStringLiteral("开启");
    } else if (m_metrics.value("frameGenerationRequested").toBool()) {
        const auto reason = m_metrics.value("frameGenerationBlockedReason").toString();
        if (reason == "supersampling") {
            interpolation = QStringLiteral("暂停（超采样）");
        } else if (reason == "gpu-budget") {
            interpolation = QStringLiteral("暂停（GPU 预算）");
        } else {
            interpolation = QStringLiteral("未生效");
        }
    }

    const QVariantMap renderDetails{
        {"backend", backend.isEmpty() ? QStringLiteral("—") : backend},
        {"gpu", adapter.isEmpty() ? QStringLiteral("—") : adapter},
        {"renderSize", renderSize},
        {"outputSize", resolution(displayWidth, displayHeight)},
        {"interpolation", interpolation},
    };
    if (renderDetails != m_renderDetails) {
        m_renderDetails = renderDetails;
        emit renderDetailsChanged();
    }

    const auto previousDetails = m_details;
    m_details.clear();
    const auto audio = m_metrics.value("audio").toMap();
    const int outputBackend = audio.value("outputBackend").toInt();
    if (outputBackend == 2) {
        const auto codec = quint32(audio.value("sourceCodecFourCC").toDouble());
        const auto rate = audio.value("sourceSampleRateHz").toInt();
        const auto channels = audio.value("sourceChannels").toInt();
        QString trackFormat = QStringLiteral("未提供");
        if (rate > 0 && channels > 0) {
            trackFormat = QStringLiteral("%1 Hz / %2 声道").arg(rate).arg(channels);
        }
        if (codec != 0) {
            QByteArray name;
            for (int shift = 24; shift >= 0; shift -= 8) {
                name.append(char((codec >> shift) & 0xff));
            }
            trackFormat += QStringLiteral(" · %1").arg(QString::fromLatin1(name).trimmed());
        }
        m_details = QStringLiteral("音频输出链路 · AVPlayer\n源音轨  %1\n进度 / 时长  %2 / %3 ms"
                                    "\n前向缓冲  %4 ms · AVPlayer 错误码  %5")
                         .arg(trackFormat)
                         .arg(audio.value("positionMs").toLongLong())
                         .arg(audio.value("durationMs").toLongLong())
                         .arg(audio.value("nativeBufferedMs").toLongLong())
                         .arg(audio.value("nativeErrorCode").toLongLong());
        if (audio.value("routeSampleRateHz").toDouble() > 0) {
            m_details += QStringLiteral("\n系统路由  %1 Hz / %2 声道")
                             .arg(audio.value("routeSampleRateHz").toInt())
                             .arg(audio.value("routeChannels").toInt());
        } else if (audio.value("outputSystemFormatStatus").toInt() == 1) {
            m_details +=
                QStringLiteral("\n系统流格式  %1")
                    .arg(AudioOutputFormat::describe(audio.value("outputSystemSampleRateHz").toInt(),
                                                     audio.value("outputSystemChannels").toInt(),
                                                     audio.value("outputSystemSampleFormat").toInt()));
        }
        if (audio.contains("routeSpatialAudioEnabled")) {
            m_details += audio.value("routeSpatialAudioEnabled").toBool()
                             ? QStringLiteral("\n系统路由空间音频  已启用")
                             : QStringLiteral("\n系统路由空间音频  未启用");
        }
    } else {
        m_details = QStringLiteral("音频状态 / 错误码  %1 / %2\n进度 / 时长  %3 / %4 ms\n"
                                    "缓冲  %5% · 解码缓冲  %6\n解码格式  %7 Hz / %8 声道\n"
                                    "输出设备数  %9 · 系统网络状态  %10")
                         .arg(audio.value("mediaStatus").toInt())
                         .arg(audio.value("errorCode").toInt())
                         .arg(audio.value("positionMs").toLongLong())
                         .arg(audio.value("durationMs").toLongLong())
                         .arg(audio.value("bufferProgress").toDouble() * 100, 0, 'f', 0)
                         .arg(audio.value("decodedBuffers").toLongLong())
                         .arg(audio.value("sampleRateHz").toInt())
                         .arg(audio.value("channels").toInt())
                         .arg(audio.value("outputCount").toInt())
                         .arg(audio.contains("networkReachability")
                                  ? QString::number(audio.value("networkReachability").toInt())
                                  : QStringLiteral("未采集"));
        const auto audioFormat = [&](const char *rate, const char *channels, const char *format) {
            return AudioOutputFormat::describe(audio.value(rate).toInt(), audio.value(channels).toInt(),
                                               audio.value(format).toInt());
        };
        const bool outputKnown = audio.value("outputClientFormatStatus").toInt() == 1;
        const bool wasapi = outputBackend == 3;
        QString outputPath =
            outputBackend == 1 ? QStringLiteral("QAudioSink / 系统音频路径") : QStringLiteral("未获取");
        if (wasapi) {
            switch (audio.value("outputShareMode").toInt()) {
            case 1:
                outputPath = QStringLiteral("WASAPI · 共享");
                break;
            case 2:
                outputPath = QStringLiteral("WASAPI · 独占");
                break;
            default:
                outputPath =
                    outputKnown ? QStringLiteral("WASAPI · 模式未获取") : QStringLiteral("WASAPI · 未打开");
                break;
            }
        }
        QString submittedFormat = audioFormat("outputSampleRateHz", "outputChannels", "outputSampleFormat");
        const int validBits = audio.value("outputValidBits").toInt();
        const int containerBits = audio.value("outputContainerBits").toInt();
        if (wasapi && outputKnown && validBits > 0 && containerBits >= validBits &&
            audio.value("outputSampleFormat").toInt() != QAudioFormat::Float) {
            const auto bits =
                validBits == containerBits
                    ? QStringLiteral("PCM %1 位").arg(validBits)
                    : QStringLiteral("PCM %1 位有效 / %2 位容器").arg(validBits).arg(containerBits);
            submittedFormat = QStringLiteral("%1 Hz / %2 / %3 声道")
                                  .arg(audio.value("outputSampleRateHz").toInt())
                                  .arg(bits)
                                  .arg(audio.value("outputChannels").toInt());
        }
        QStringList conversions;
        if (audio.value("outputSampleRateConverted").toBool()) {
            conversions << QStringLiteral("采样率");
        }
        if (audio.value("outputSampleFormatConverted").toBool()) {
            conversions << QStringLiteral("采样格式");
        }
        if (audio.value("outputChannelLayoutConverted").toBool()) {
            conversions << QStringLiteral("声道布局");
        }
        const int resampler = audio.value("outputResampler", -1).toInt();
        const bool preferSource = audio.value("outputPolicy").toInt() == 1;
        m_details +=
            QStringLiteral("\n\n音频输出链路 · %1\n输出  %2\n解码 PCM  %3\n应用提交  %4\n%5  %6\n"
                           "设备首选  %7\n硬件格式  未获取\n")
                .arg(preferSource ? QStringLiteral("保留源格式") : QStringLiteral("跟随系统"), outputPath,
                     audioFormat("sampleRateHz", "channels", "sampleFormat"), submittedFormat,
                     wasapi ? QStringLiteral("系统混音格式") : QStringLiteral("系统当前"),
                     audioFormat("outputSystemSampleRateHz", "outputSystemChannels",
                                 "outputSystemSampleFormat"),
                     audioFormat("outputPreferredSampleRateHz", "outputPreferredChannels",
                                 "outputPreferredSampleFormat"));
        if (audio.value("outputSystemFormatStatus").toInt() == 2) {
            m_details += QStringLiteral("系统路由采样率  %1 Hz / %2 声道（采样格式未知）\n")
                             .arg(audio.value("outputSystemSampleRateHz").toInt())
                             .arg(audio.value("outputSystemChannels").toInt());
        }
        m_details +=
            QStringLiteral("转换  %1 · %2%3\n重采样  %4 · 抖动 %5\n转换均值 / 峰值  %6 / %7 ms\n"
                           "输出缓冲  %8 ms · 欠载 %9\n输出错误 / 重建  %10 / %11\n系统内部转换  未测量")
                .arg(outputKnown
                         ? (conversions.isEmpty() ? QStringLiteral("PCM 格式保持") : conversions.join(" / "))
                         : QStringLiteral("未打开"))
                .arg(preferSource ? QStringLiteral("优先保留音源格式")
                                  : QStringLiteral("匹配系统或设备首选格式"))
                .arg(audio.value("outputFallback").toBool() ? QStringLiteral("（源格式不支持，已回退）")
                                                            : QString())
                .arg(resampler < 0    ? QStringLiteral("未运行")
                     : resampler == 0 ? QStringLiteral("旁路")
                                      : QStringLiteral("SWR / filter_size=64"))
                .arg(audio.value("outputDither").toBool() ? QStringLiteral("TPDF") : QStringLiteral("关"))
                .arg(audio.value("outputResampleMeanMs").toDouble(), 0, 'f', 3)
                .arg(audio.value("outputResampleMaxMs").toDouble(), 0, 'f', 3)
                .arg(audio.value("outputBufferMs").toDouble(), 0, 'f', 1)
                .arg(audio.value("outputUnderruns").toInt())
                .arg(audio.value("outputError").toInt())
                .arg(audio.value("outputRebuilds").toInt());
        const auto wasapiError = quint32(audio.value("outputWasapiError").toInt());
        if (wasapiError != 0) {
            m_details += QStringLiteral("\nWASAPI 错误  0x%1").arg(wasapiError, 8, 16, QLatin1Char('0'));
        }
    }
    if (m_details != previousDetails) {
        emit detailsChanged();
    }
}

QJsonObject FrameProfiler::environment() const {
    auto backend = graphicsApiName(m_window);
    if (backend.isEmpty()) {
        backend = QStringLiteral("unknown");
    }
    return {{"os", QSysInfo::prettyProductName()},
            {"architecture", QSysInfo::currentCpuArchitecture()},
            {"qt", qVersion()},
            {"logicalCpuCount", QThread::idealThreadCount()},
            {"graphicsApi", backend},
            {"gpuAdapter", m_metrics.value("gpuAdapter").toString()},
            {"windowWidth", m_window ? m_window->width() : 0},
            {"windowHeight", m_window ? m_window->height() : 0},
            {"devicePixelRatio", m_window ? m_window->devicePixelRatio() : 0},
            {"screenRefreshHz", m_window && m_window->screen() ? m_window->screen()->refreshRate() : 0}};
}

/** 手动开启有界采集；与界面可见性解耦，便于记录最小化后的内存释放。 */
bool FrameProfiler::startRecording() {
    if (m_recording || !m_samples.isEmpty()) {
        return false;
    }
#ifdef Q_OS_IOS
    if (m_sharingReport) {
        return false;
    }
#endif
    if (!QDir().mkpath(m_directory)) {
        m_status = QStringLiteral("无法创建诊断目录，请检查文稿目录权限。");
        emit statusChanged();
        emit changed();
        return false;
    }
    // 丢弃打开面板时已有的半个采样区间，让录制从用户按下按钮时开始。
    sample();
#ifdef Q_OS_DARWIN
    RhineRender::setMetalDiagnosticsEnabled(false);
    RhineRender::markMetalDiagnosticsRecording(true);
#endif
    m_recordStartedMs = clock.elapsed();
    m_recordStoppedMs = 0;
    presentNs.store(0, std::memory_order_relaxed);
    {
        QMutexLocker lock(&m_gapMutex);
        m_trace.clear();
        m_omittedTraceFrames = 0;
        m_capture.store(true, std::memory_order_relaxed);
    }
    m_engine->host.playbackDiagnostics.start();
    m_audioReport = {};
    m_recording = true;
    m_status = QStringLiteral("正在收集性能与音频诊断，请复现问题后停止并导出。");
    updateSampling();
    m_engine->host.playbackDiagnostics.record("snapshot", m_engine->host.playbackSnapshot());
    emit recordingChanged();
    emit statusChanged();
    emit changed();
    return true;
}

/** 原子保存有界数值采样；失败时保留内存中的记录，允许用户再次导出。 */
bool FrameProfiler::saveRecording() {
    if (!m_recording && m_samples.isEmpty()) {
        return false;
    }
    if (m_saving) {
        return false;
    }
#ifdef Q_OS_IOS
    // 导出失败后仍可分享上一份报告。分享扩展尚在读取时，不能重试导出并清理旧报告。
    if (m_sharingReport) {
        return false;
    }
#endif
    m_saving = true;
    if (m_recording) {
        sample();
#ifdef Q_OS_DARWIN
        RhineRender::markMetalDiagnosticsRecording(false);
#endif
        m_recordStoppedMs = clock.elapsed();
        m_engine->host.playbackDiagnostics.record("snapshot", m_engine->host.playbackSnapshot());
        m_engine->host.playbackDiagnostics.stop();
        m_audioReport = m_engine->host.playbackDiagnostics.report();
    }
    m_recording = false;
    QJsonArray trace;
    quint64 omitted = 0;
    {
        QMutexLocker lock(&m_gapMutex);
        m_capture.store(false, std::memory_order_relaxed);
        omitted = m_omittedTraceFrames;
        for (const auto &frame : m_trace) {
            trace.append(QJsonArray{(frame.timestampNs / 1000000.) - m_recordStartedMs,
                                    frame.gapNs / 1000000., frame.syncCpuNs / 1000000.,
                                    frame.submitCpuNs / 1000000.});
        }
    }
    const auto name = "rhine-performance-" + QDateTime::currentDateTimeUtc().toString("yyyyMMdd-HHmmss-zzz") +
                      "-" + QUuid::createUuid().toString(QUuid::WithoutBraces) + ".json";
    QSaveFile report(QDir(m_directory).filePath(name));
    const QJsonObject document{
        {"schema", 2},
        {"startedUtc", QDateTime::fromMSecsSinceEpoch(epochMs + m_recordStartedMs, QTimeZone::UTC)
                           .toString(Qt::ISODateWithMs)},
        {"durationMs", m_recordStoppedMs - m_recordStartedMs},
        {"environment", environment()},
        {"notes", "Qt frame callbacks include overlay repaints. Gaps measure application callbacks or "
                  "present submissions, and include idle intervals. Actual display times require system tracing. "
                  "CPU is main-process "
                  "single-core percent; RSS excludes Node. Sync/submit are CPU wall time, not GPU time. No "
                  "account, request payload, track, screenshot, URL, IP, raw error, device identity or "
                  "environment-variable content is collected. Audio fields use numeric allowlists."},
        {"samples", m_samples},
        {"audioPlayback", m_audioReport},
        {"frameColumns", QJsonArray{"elapsedMs", "presentGapMs", "syncCpuMs", "submitCpuMs"}},
        {"frames", trace},
        {"omittedTraceFrames", qint64(omitted)}};
    const auto bytes = QJsonDocument(document).toJson(QJsonDocument::Compact);
    if (!report.open(QIODevice::WriteOnly) || report.write(bytes) != bytes.size() || !report.commit()) {
        m_status = QStringLiteral("导出失败，记录已保留；请检查目录权限后点击“重试导出”。");
        m_saving = false;
        updateSampling();
        emit statusChanged();
        emit recordingChanged();
        emit changed();
        return false;
    }
    m_samples = {};
    m_audioReport = {};
    m_engine->host.playbackDiagnostics.clear();
    {
        QMutexLocker lock(&m_gapMutex);
        QList<FrameEvent>().swap(m_trace);
    }
#ifdef Q_OS_IOS
    m_reportPath = report.fileName();
    // 新报告已原子写入。旧报告清理失败只保留其文件，不影响新报告的分享。
    const auto reports = performanceReports(QDir(m_directory));
    for (const auto &previous : reports) {
        if (previous.fileName() != name && !QFile::remove(previous.absoluteFilePath())) {
            qWarning("无法清理旧的性能诊断报告，已保留该文件。");
        }
    }
    m_status = QStringLiteral("诊断收集已完成，可以分享报告。");
#else
    m_status = QStringLiteral("已保存：%1").arg(QFileInfo(report.fileName()).fileName());
#endif
    m_saving = false;
    updateSampling();
    emit statusChanged();
    emit recordingChanged();
    emit changed();
    return true;
}
