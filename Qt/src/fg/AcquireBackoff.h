#pragma once

namespace RhineFg {

/**
 * acquire 连续超时后的重试退避策略。纯逻辑，不碰窗口、交换链或 GPU。
 *
 * 场景：窗口被别的窗口整块盖住时合成器不再取图，acquire 每帧超时。原来这里无条件立即
 * 重排下一次呈现（延迟 0），于是每步都要同步尺寸、恢复设备、检查资源，形成全速空转，
 * 把 GUI 线程占满，恢复可见时反而排在空转后面。
 *
 * 前几次仍立即重试：前台窗口偶尔超时是正常的，退避会把出帧拖慢。连续超时到阈值就退到
 * 定时重试，再深一层降到低频。成功呈现或窗口重新可见都会清零。
 *
 * 独立成 header 是为了能在没有 GPU 的环境里被回归用例直接驱动（见 FgCapabilityChecks）。
 */
struct AcquireBackoff
{
    /// 连续超时次数不超过它时仍然立即重试（延迟 0）。
    static constexpr int retryImmediateTimes = 3;
    /// 连续超时后的重试间隔。
    static constexpr int backoffMs = 16;
    /// 深层退避：连续超时超过 deepBackoffAfter 次之后的重试间隔。
    static constexpr int deepBackoffMs = 100;
    /// 超过这个连续超时次数就认为窗口被遮挡，深层退避并冻结场景层。
    static constexpr int deepBackoffAfter = 30;

    /// 本帧 acquire 超时。
    void noteTimeout() {
        ++m_consecutive;
    }
    /// 本帧成功上屏：回到全速。
    void notePresented() {
        m_consecutive = 0;
    }
    /// 窗口重新可见（或收到任何窗口事件）：回到全速。
    void noteWindowVisible() {
        m_consecutive = 0;
    }

    int consecutive() const {
        return m_consecutive;
    }
    /// 是否已判定为遮挡：此时不该再推进场景层，那些帧没人取。
    bool occluded() const {
        return m_consecutive > deepBackoffAfter;
    }
    /// 下一次呈现的调度延迟（毫秒）。
    int retryDelayMs() const {
        if (m_consecutive <= retryImmediateTimes) {
            return 0;
        }
        return occluded() ? deepBackoffMs : backoffMs;
    }

private:
    int m_consecutive = 0;
};

} // namespace RhineFg
