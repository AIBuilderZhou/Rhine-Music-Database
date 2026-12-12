#pragma once

#include <QPointF>
#include <algorithm>
#include <array>
#include <cmath>

namespace RhineRender {

// 低频刷新足以表现缓慢流动，也能避免歌词页为了背景重新进入 60Hz 调度。
constexpr int LyricsBackdropIntervalMs = 66;

/** 背景只在目标页可见、实际播放且未减少动效时推进。 */
inline bool lyricsBackdropShouldAnimate(bool visible, bool playbackActive, bool reducedMotion,
                                        bool engineVisible) {
    return visible && playbackActive && !reducedMotion && engineVisible;
}

/** 四个色块在各自象限内错相移动。时间单位为秒，坐标归一化到整个背景。 */
inline QPointF lyricsBackdropCenter(int index, double seconds) {
    const double x = index == 0 || index == 3 ? .24 : .76;
    const double y = index < 2 ? .24 : .76;
    return {x + .22 * std::sin(seconds * .48 + index * 1.7),
            y + .20 * std::cos(seconds * .39 + index * 1.3)};
}

/** 每帧只处理四个取色点。暗色压缩高光，避免浅色封面令白色歌词失去对比。 */
inline std::array<float, 3> lyricsBackdropTint(std::array<float, 3> rgb, const std::array<float, 4> &paper,
                                              bool dark) {
    const float luma = .2126f * rgb[0] + .7152f * rgb[1] + .0722f * rgb[2];
    // 保留中间调的层次，重点压低接近白色的高光。
    const float highlight = std::max(0.f, luma - .15f);
    const float gain = .88f / (1.f + 3.8f * highlight * highlight);
    for (int channel = 0; channel < 3; ++channel) {
        const float tint = std::lerp(luma, rgb[channel], dark ? .77f : .88f);
        rgb[channel] = dark ? std::min(.46f, .48f * paper[channel] + gain * tint)
                            : std::min(.96f, 1.02f * std::lerp(tint, paper[channel], .16f));
    }
    return rgb;
}

} // namespace RhineRender
