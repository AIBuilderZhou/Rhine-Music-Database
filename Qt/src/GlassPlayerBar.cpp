#include "GlassPlayerBar.h"
#include <QJsonObject>
#include <algorithm>
#include <cmath>
#include <span>

namespace {
QString clock(double milliseconds) {
    const auto seconds = qint64(std::max(0., milliseconds) / 1000);
    return QStringLiteral("%1:%2").arg(seconds / 60).arg(seconds % 60, 2, 10, QLatin1Char('0'));
}

QString roundedRect(const QRectF &rect, double radius) {
    return QStringLiteral("M %1 %2 H %3 Q %4 %2 %4 %5 V %6 Q %4 %7 %3 %7 "
                          "H %1 Q %8 %7 %8 %6 V %5 Q %8 %2 %1 %2 Z")
        .arg(rect.left() + radius)
        .arg(rect.top())
        .arg(rect.right() - radius)
        .arg(rect.right())
        .arg(rect.top() + radius)
        .arg(rect.bottom() - radius)
        .arg(rect.bottom())
        .arg(rect.left());
}

QString roundedTrianglePath(double cx, double cy, double height, double radius, double direction) {
    constexpr double halfSqrt3 = 0.8660254037844386;
    constexpr double arcKappa = 0.769800358919501;
    const double r = std::clamp(radius, 0.08, height * 0.28);
    const double side = std::max(0.1, height - 2. * r);
    const double width = halfSqrt3 * side + 2. * r;
    const double kr = arcKappa * r;
    const double d = direction < 0. ? -1. : 1.;
    const auto px = [&](double lx) { return cx + d * lx; };
    const auto py = [&](double ly) { return cy + ly; };

    const double c1x = -width / 2. + r;
    const double c1y = -side / 2.;
    const double c2x = c1x;
    const double c2y = side / 2.;
    const double c3x = width / 2. - r;

    const double l1x = -width / 2.;
    const double l1y = c1y;
    const double l2x = -width / 2.;
    const double l2y = c2y;
    const double u1x = c1x + 0.5 * r;
    const double u1y = c1y - halfSqrt3 * r;
    const double u3x = c3x + 0.5 * r;
    const double u3y = -halfSqrt3 * r;
    const double b3x = c3x + 0.5 * r;
    const double b3y = halfSqrt3 * r;
    const double b2x = c2x + 0.5 * r;
    const double b2y = c2y + halfSqrt3 * r;

    return QStringLiteral("M %1 %2 L %3 %4 "
                          "C %5 %6 %7 %8 %9 %10 "
                          "L %11 %12 "
                          "C %13 %14 %15 %16 %17 %18 "
                          "L %19 %20 "
                          "C %21 %22 %23 %24 %1 %2 Z")
        .arg(px(l2x), 0, 'f', 2)
        .arg(py(l2y), 0, 'f', 2)
        .arg(px(l1x), 0, 'f', 2)
        .arg(py(l1y), 0, 'f', 2)
        .arg(px(l1x), 0, 'f', 2)
        .arg(py(l1y - kr), 0, 'f', 2)
        .arg(px(u1x - halfSqrt3 * kr), 0, 'f', 2)
        .arg(py(u1y - 0.5 * kr), 0, 'f', 2)
        .arg(px(u1x), 0, 'f', 2)
        .arg(py(u1y), 0, 'f', 2)
        .arg(px(u3x), 0, 'f', 2)
        .arg(py(u3y), 0, 'f', 2)
        .arg(px(u3x + halfSqrt3 * kr), 0, 'f', 2)
        .arg(py(u3y + 0.5 * kr), 0, 'f', 2)
        .arg(px(b3x + halfSqrt3 * kr), 0, 'f', 2)
        .arg(py(b3y - 0.5 * kr), 0, 'f', 2)
        .arg(px(b3x), 0, 'f', 2)
        .arg(py(b3y), 0, 'f', 2)
        .arg(px(b2x), 0, 'f', 2)
        .arg(py(b2y), 0, 'f', 2)
        .arg(px(b2x - halfSqrt3 * kr), 0, 'f', 2)
        .arg(py(b2y + 0.5 * kr), 0, 'f', 2)
        .arg(px(l2x), 0, 'f', 2)
        .arg(py(l2y + kr), 0, 'f', 2);
}

struct PlayKeyframe {
    double time;
    double scale;
    double opacity;
};

// 从参考 GIF 的轮廓尺寸和亮度取样。时间从两枚图标交接处起算，单位为秒。
constexpr double CollapseDuration = .105;
constexpr double RecoveryDuration = .18;
constexpr PlayKeyframe PauseRebound[] = {
    {0., .32, .46},  {.07, .72, .75}, {.14, .98, 1.}, {.21, 1.08, 1.},
    {.28, 1.05, 1.}, {.35, 1.01, 1.}, {.40, 1., 1.},
};
constexpr PlayKeyframe PlayRebound[] = {
    {0., .32, .46},   {.07, .79, .60}, {.14, 1.02, .78}, {.21, 1.10, .88},
    {.28, 1.10, .94}, {.35, 1.05, 1.}, {.42, 1.02, 1.},  {.49, 1., 1.},
};

std::span<const PlayKeyframe> rebound(bool playing) {
    return playing ? std::span<const PlayKeyframe>{PauseRebound} : std::span<const PlayKeyframe>{PlayRebound};
}

double ease(double progress) {
    const double t = std::clamp(progress, 0., 1.);
    return t * t * (3. - 2. * t);
}
}

GlassPlayPose GlassPlayerBar::PlayMotion::update(bool playing, double time, bool snap) {
    if (!m_target || snap) {
        m_start = -1.;
    } else if (playing != *m_target) {
        m_from = sample(time);
        m_start = time;
    }
    m_target = playing;
    return sample(time);
}

bool GlassPlayerBar::PlayMotion::active(double time) const {
    if (m_start < 0.) {
        return false;
    }
    const double targetMix = *m_target ? 1. : 0.;
    const double duration =
        m_from.pauseMix == targetMix ? RecoveryDuration : CollapseDuration + rebound(*m_target).back().time;
    return time - m_start < duration;
}

GlassPlayPose GlassPlayerBar::PlayMotion::sample(double time) const {
    const double targetMix = *m_target ? 1. : 0.;
    if (!active(time)) {
        return {targetMix};
    }
    const double elapsed = time - m_start;
    if (m_from.pauseMix == targetMix) {
        // 快速反向时，若当前图标恰好已是目标，只把它平滑恢复到原尺寸。
        const double progress = ease(elapsed / RecoveryDuration);
        return {targetMix, std::lerp(m_from.scale, 1., progress), std::lerp(m_from.opacity, 1., progress)};
    }
    const auto frames = rebound(*m_target);
    const double targetTime = elapsed - CollapseDuration;
    const double mix = std::lerp(m_from.pauseMix, targetMix, ease((targetTime + .018) / .036));
    if (targetTime < 0.) {
        const double progress = ease(elapsed / CollapseDuration);
        return {mix, std::lerp(m_from.scale, frames.front().scale, progress),
                std::lerp(m_from.opacity, frames.front().opacity, progress)};
    }
    const auto next = std::upper_bound(frames.begin(), frames.end(), targetTime,
                                       [](double time, const auto &frame) { return time < frame.time; });
    if (next == frames.end()) {
        return {targetMix};
    }
    const auto &previous = *(next - 1);
    const double progress = (targetTime - previous.time) / (next->time - previous.time);
    return {mix, std::lerp(previous.scale, next->scale, progress),
            std::lerp(previous.opacity, next->opacity, progress)};
}

void GlassPlayerBar::appendSkipIcon(QJsonArray &commands, QPointF center, double height, double direction,
                                    const QJsonArray &color) {
    const double ratio = height / SkipHeight;
    const double d = direction < 0. ? -1. : 1.;
    for (const double offset : {-10. * ratio, 10. * ratio}) {
        const auto path = roundedTrianglePath(center.x() + d * offset, center.y(), height, 1.82 * ratio, d);
        commands.append(QJsonArray{"fill-path", path, color});
    }
}

void GlassPlayerBar::appendPlayIcon(QJsonArray &commands, QPointF center, double height,
                                    const PlayerBar::State &state, const QJsonArray &color) {
    if (state.loading) {
        const double dot = std::max(4., height * .14);
        const double gap = height * .28;
        for (const double dx : {-gap, 0., gap}) {
            commands.append(
                QJsonArray{"ellipse", color, center.x() + dx - dot / 2., center.y() - dot / 2., dot, dot});
        }
        return;
    }
    const auto pose = state.glassPlayPose.value_or(GlassPlayPose{state.playing ? 1. : 0.});
    const double opacity = color.at(3).toDouble(1.) * pose.opacity;
    commands.append(QJsonArray{"save"});
    commands.append(QJsonArray{"translate", center.x(), center.y()});
    if (pose.scale != 1.) {
        commands.append(QJsonArray{"scale", pose.scale, pose.scale});
    }
    if (pose.pauseMix < 1.) {
        auto playColor = color;
        playColor[3] = opacity * (1. - pose.pauseMix);
        const auto path = roundedTrianglePath(0., 0., height, height * .075, 1.);
        commands.append(QJsonArray{"fill-path", path, playColor});
    }
    if (pose.pauseMix > 0.) {
        auto pauseColor = color;
        pauseColor[3] = opacity * pose.pauseMix;
        const double barHeight = height * .96;
        const double barWidth = height * .28;
        const double barGap = height * .25;
        const double top = -barHeight / 2.;
        for (const double x : {-barGap / 2. - barWidth, barGap / 2.}) {
            const auto path = roundedRect({x, top, barWidth, barHeight}, barWidth * .28);
            commands.append(QJsonArray{"fill-path", path, pauseColor});
        }
    }
    commands.append(QJsonArray{"restore"});
}

/** 玻璃播放栏共用已定位的控件，进度条的外观和命中区独立于经典播放栏。 */
PlayerBar::Drawing GlassPlayerBar::render(const PlayerBar::State &state, const QRectF &row, bool dark,
                                          Glyphs &glyphs, HudGlassSurface *nativeSurface, double focus,
                                          bool frosted) {
    const auto muted = dark ? QJsonArray{.83, .86, .80, 1} : QJsonArray{.23, .26, .24, 1};
    const auto line = dark ? QJsonArray{.60, .63, .57, 1} : QJsonArray{.31, .35, .31, 1};
    const auto accent = dark ? QJsonArray{110. / 255., 180. / 255., 255. / 255., 1.}
                             : QJsonArray{34. / 255., 102. / 255., 190. / 255., 1.};
    const bool glass = nativeSurface || frosted;
    auto drawing =
        glass ? PlayerBar::renderGlassControls(state, row, dark, glyphs, CornerRadius, muted, line, accent)
              : PlayerBar::renderGlassControls(state, row, dark, glyphs, CornerRadius, {}, {}, accent);
    if (!glass) {
        const auto paper = dark ? QJsonArray{.133, .161, .137, 1} : QJsonArray{.933, .937, .894, 1};
        drawing.commands.prepend(QJsonArray{"fill-path", roundedRect(row, CornerRadius), paper});
    }

    const auto span = std::clamp(row.width() * .21, 188., 352.);
    const auto center = row.center().x();
    const auto seekTop = row.center().y() + 24.;
    const QRectF seek(center - span / 2., seekTop, span, row.bottom() - seekTop);
    const bool canSeek = state.seekable && state.durationMs > 0;
    const double expansion = canSeek ? std::clamp(focus, 0., 1.) : 0.;
    constexpr double expandedThickness = 11.;
    const double thickness = std::lerp(3., expandedThickness, expansion);
    const QRectF track(seek.left(), seek.center().y() - thickness / 2., seek.width(), thickness);
    const auto path = roundedRect(track, thickness / 2.);
    const auto rail = dark ? QJsonArray{.42, .45, .38, 1} : QJsonArray{.62, .64, .55, 1};
    const QJsonArray played{1., 1., 1., 1.};
    QJsonArray progress;
    auto &commands = nativeSurface ? progress : drawing.commands;
    commands.append(QJsonArray{"fill-path", path, rail});
    const double fraction =
        state.durationMs > 0 ? std::clamp(state.positionMs / state.durationMs, 0., 1.) : 0.;
    if (fraction > 0.) {
        // 裁切同一条轨道，进度的实际终点与拖动比例保持一致。
        commands.append(QJsonArray{"save"});
        commands.append(
            QJsonArray{"clip", track.left(), track.top(), track.width() * fraction, track.height()});
        commands.append(QJsonArray{"fill-path", path, played});
        commands.append(QJsonArray{"restore"});
    }
    if (canSeek) {
        drawing.seek = seek;
        drawing.hits.append(QJsonObject{{"x", seek.x()},
                                        {"y", seek.y()},
                                        {"width", seek.width()},
                                        {"height", seek.height()},
                                        {"action", "player:seek-fraction:0"},
                                        {"label", "播放进度"},
                                        {"fixed", true}});
    }
    if (expansion > 0.) {
        const auto elapsed = clock(state.positionMs);
        const auto remaining = QStringLiteral("−") + clock(state.durationMs - state.positionMs);
        const auto size = 15. * glyphs.textScale();
        const auto weight = QStringLiteral("demibold");
        const auto elapsedBounds = glyphs.boundsAtSize(elapsed, size, weight);
        const auto remainingBounds = glyphs.boundsAtSize(remaining, size, weight);
        const auto glyphBottom = [](const QVariantMap &bounds) {
            return bounds.value("y").toDouble() + bounds.value("height").toDouble();
        };
        // 按字形实际下缘留白，始终以最粗轨道的上缘为基准。
        const auto labelBottom = seek.center().y() - expandedThickness / 2. - 5.;
        const auto top = labelBottom - std::max(glyphBottom(elapsedBounds), glyphBottom(remainingBounds));
        const auto left = track.left() - elapsedBounds.value("x").toDouble();
        const auto right = track.right() - remainingBounds.value("x").toDouble() -
                           remainingBounds.value("width").toDouble();
        auto ink = dark ? QJsonArray{.94, .95, .89, 1} : QJsonArray{.14, .16, .14, 1};
        ink[3] = expansion;
        commands.append(QJsonArray{"text", elapsed, left, top, size, weight, 0, ink});
        commands.append(QJsonArray{"text", remaining, right, top, size, weight, 0, ink});
    }
    if (nativeSurface) {
        // 进度条和时间文字单独栅格化，音量、封面和播放控件仍使用原前景层。
        nativeSurface->bounds = row;
        nativeSurface->cornerRadius = CornerRadius;
        nativeSurface->commands = drawing.commands;
        nativeSurface->progressBounds = QRectF(track.left() - 2., row.top(), track.width() + 4., row.height());
        nativeSurface->progressCommands = std::move(progress);
    }
    return drawing;
}
