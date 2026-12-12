#pragma once

#include <QSize>
#include <QRect>
#include <QString>
#include <QtGlobal>

#include <algorithm>
#include <cmath>

namespace RhineRender {

constexpr int MinimumRenderPercent = 50;
constexpr int MaximumRenderPercent = 200;
constexpr int MinimumSupersample = 1;
constexpr int MaximumSupersample = 2;
#ifdef Q_OS_IOS
constexpr bool SupportsRenderUpscaling = false;
constexpr bool SupportsFrameGeneration = false;
#else
constexpr bool SupportsRenderUpscaling = true;
constexpr bool SupportsFrameGeneration = true;
#endif

inline int defaultRenderPercent() {
    return 100;
}

constexpr int MotionRenderPercent = 60;

/** 浏览、唱片转场和集合切换共用一个分辨率档位，停稳时直接解除锁定。 */
class MotionResolution {
  public:
    void beginScroll(qint64 nowMs) {
        m_scrollStartMs = m_lastScrollMs = nowMs;
        m_scrollTravel = 0.;
    }

    // 输入使用实际滑过的曲目或架位数，触摸、滚轮和列表惯性共用同一速度判据。
    void scroll(double travel, qint64 nowMs) {
        if (active() || travel == 0.) {
            return;
        }
        constexpr qint64 windowMs = 160;
        constexpr double minimumTravel = .6;
        constexpr double mediumSpeed = 6. / 1000.; // 每毫秒移动的曲目或架位数
        if (m_lastScrollMs < 0 || nowMs - m_lastScrollMs > windowMs) {
            beginScroll(nowMs);
            return;
        }
        if (nowMs - m_scrollStartMs > windowMs) {
            m_scrollStartMs = m_lastScrollMs;
            m_scrollTravel = 0.;
        }
        m_lastScrollMs = nowMs;
        m_scrollTravel += travel;
        if (std::abs(m_scrollTravel) >=
            std::max(minimumTravel, (nowMs - m_scrollStartMs) * mediumSpeed)) {
            lock(true);
        }
    }

    void beginDiscTransition(bool sampledLow, bool returning) {
        if (returning && !sampledLow) {
            // 放回默认沿用上限，让随后达到阈值的浏览手势接管分辨率。
            *this = {};
        } else {
            lock(sampledLow);
        }
    }

    void beginCollectionTransition(bool phone) {
        lock(phone);
    }

    void beginPlaybackScroll() {
        lock(true);
    }

    void advance(bool scrolling, bool settled) {
        if (m_firstSample) {
            m_firstSample = false;
        } else if (settled && !scrolling && active()) {
            *this = {};
        }
    }

    bool active() const {
        return m_tier != Tier::Idle;
    }

    bool low() const {
        return m_tier == Tier::Low;
    }

  private:
    enum class Tier { Idle, Cap, Low };

    void lock(bool low) {
        m_tier = low ? Tier::Low : Tier::Cap;
        m_firstSample = true;
        beginScroll(-1);
    }

    Tier m_tier = Tier::Idle;
    bool m_firstSample = false;
    qint64 m_scrollStartMs = -1;
    qint64 m_lastScrollMs = -1;
    double m_scrollTravel = 0.;
};

/** 低档以输出尺寸为基准，等比缩小视口并保持纹理原点。 */
inline QRect motionRenderViewport(QSize target, QSize output, bool low, bool yUpInFramebuffer) {
    QSize extent = target;
    if (low && !target.isEmpty() && !output.isEmpty()) {
        constexpr double lowScale = MotionRenderPercent / 100.;
        const double scale = std::min({1., lowScale * output.width() / target.width(),
                                       lowScale * output.height() / target.height()});
        extent = {qMax(1, qRound(target.width() * scale)), qMax(1, qRound(target.height() * scale))};
    }
    const int y = yUpInFramebuffer ? 0 : target.height() - extent.height();
    return {{0, y}, extent};
}

/**
 * 用户请求的 AA/帧生成与最终生效值。
 * 基础渲染倍率与旧版超采样因子的乘积超过 100% 时，超采样独占画质路径。
 * 保留 AA 和帧生成请求，乘积降回 100% 或以下时恢复。
 */
struct RenderMode {
    int renderPercent = 100;
    int supersample = 1;
    QString requestedAaMode = QStringLiteral("off");
    bool requestedFrameGeneration = false;
    bool supersampling = false;
    QString aaMode = QStringLiteral("off");
    bool frameGeneration = false;
};

inline int normalizedRenderPercent(int value, int fallback = defaultRenderPercent()) {
    const int usable = value > 0 ? value : fallback;
    return std::clamp(usable, MinimumRenderPercent, MaximumRenderPercent);
}

inline int normalizedSupersample(int value) {
    return std::clamp(value > 0 ? value : MinimumSupersample, MinimumSupersample, MaximumSupersample);
}

inline bool supersamplingEnabled(int renderPercent, int supersample) {
    const int percent = normalizedRenderPercent(renderPercent);
    const int factor = normalizedSupersample(supersample);
    return factor * percent > 100;
}

/** 设备纹理轴长有限时等比收缩离屏目标，保留请求倍率与窗口尺寸。 */
inline QSize fitRenderTextureSize(QSize requested, int maxTextureDimension) {
    if (maxTextureDimension <= 0 ||
        std::max(requested.width(), requested.height()) <= maxTextureDimension) {
        return requested;
    }
    return requested.scaled(maxTextureDimension, maxTextureDimension, Qt::KeepAspectRatio)
        .expandedTo(QSize(1, 1));
}

inline RenderMode resolveRenderMode(int renderPercent, int supersample, const QString &requestedAaMode,
                                    bool requestedFrameGeneration) {
    RenderMode result;
    result.renderPercent = normalizedRenderPercent(renderPercent);
    result.supersample = normalizedSupersample(supersample);
    result.supersampling = result.supersample * result.renderPercent > 100;
    result.requestedAaMode = requestedAaMode.trimmed().toLower();
    if (result.requestedAaMode.isEmpty()) {
        result.requestedAaMode = QStringLiteral("off");
    }
    result.requestedFrameGeneration = requestedFrameGeneration;
    // iOS 的 MetalFX 时域抗锯齿和超分共用一条路径。
    if (SupportsRenderUpscaling && !result.supersampling) {
        result.aaMode = result.requestedAaMode;
    }
    result.frameGeneration = SupportsFrameGeneration && result.requestedFrameGeneration && !result.supersampling;
    return result;
}

inline RenderMode currentRenderMode(const QString &requestedAaMode, bool requestedFrameGeneration) {
    const int renderPercent = qEnvironmentVariableIntValue("RHINE_RENDER_SCALE");
    return resolveRenderMode(renderPercent,
                             qEnvironmentVariableIntValue("RHINE_SUPERSAMPLE"), requestedAaMode,
                             requestedFrameGeneration);
}

} // namespace RhineRender
