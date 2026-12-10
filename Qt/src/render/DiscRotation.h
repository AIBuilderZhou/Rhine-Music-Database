// issue #150：关掉「唱片旋转」后，已经转开的唱片必须回到初始角度。
//
// 原来的角度只在旋转时前进、从不下落：设置一关，角度就停在半路，封面标签永远歪着。
// 但「不再推进」不等于「该回正」——暂停、弹窗、翻页、切到歌词只是临时冻结，回来还
// 应该从原角度接着转；只有设置本身不再要求旋转时才回正。这里把这段判断与角度推进
// 收成纯函数，运行期与离线用例共用同一实现：周期、阈值写错不会崩，只会让唱片停在
// 奇怪的角上或者引擎睡不着，只有用例拦得住。
#pragma once

#include "SceneLifetimePolicy.h"

#include <QtCore/QtGlobal>

#include <algorithm>
#include <cmath>

namespace DiscRotation {

/// 一圈 20 秒。
constexpr double TurnPeriodSeconds = 20;
constexpr double Arc = 2 * 3.14159265358979323846; // 2π
/// 单步最多吃掉 50ms：引擎休眠或节奏跳帧后不补转不可见期间的角度。
constexpr double StepLimitSeconds = .05;

/// 设置是否要求旋转。平台能力与减弱动态同属设置语义，任一不满足都不该继续转，
/// 也就都该回正——把角度冻在半路和开着转一样是"用户没要的静态歪斜"。
inline bool requested(bool settingOn, bool available, bool reduced) {
    return settingOn && available && !reduced;
}

/// 接续可见的视觉时钟推进角度，结果始终落在 [0, 2π)。
inline double advance(double angle, double seconds) {
    if (seconds <= 0) {
        return angle;
    }
    const auto step = std::clamp(seconds, 0., StepLimitSeconds);
    return std::fmod(angle + step * (Arc / TurnPeriodSeconds), Arc);
}

/**
 * 关闭旋转后的回正：与归位卡片共用 SceneLifetime 的指数衰减，落到阈值以下直接归零，
 * 引擎才能用 `settled()` 判定回正结束并允许休眠。
 */
inline double returnStep(double angle, double seconds, bool reduced) {
    return SceneLifetime::returnAngleStep(angle, std::clamp(seconds, 0., StepLimitSeconds), reduced);
}

/// 一帧的角度更新。`rotating` 是「这一帧真的在转」（还要求可见、详情页、播放中……），
/// `requested` 是「设置还要求旋转」；两者都不成立时保持当前角度，不补转也不回正。
inline double step(double angle, double seconds, bool rotating, bool requested, bool reduced) {
    if (rotating) {
        return advance(angle, seconds);
    }
    if (!requested) {
        return returnStep(angle, seconds, reduced);
    }
    return angle;
}

/// 回正是否已结束（`returnStep` 会收敛到精确的 0）。
inline bool settled(double angle) {
    return angle == 0;
}

} // namespace DiscRotation
