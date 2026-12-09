#pragma once
#include <QPointF>
#include <QtGlobal>
#include <cmath>
#include <optional>

/**
 * 3D 资料库唱片单击引信与双击判定器：
 * - 开启双击动作时，首次点击启动 0.5s（500ms）单击引信，避免一次双击同时触发单击与双击（如重复播放或抢先切页）；
 * - 引信时长内且窗口逻辑坐标距离满足系统阈值时发生第二次点击，直接判定为双击并取消单击；
 * - 引信到期未发生第二次点击，则触发单击；关闭双击动作时单击零延迟立即触发。
 */
class ArchiveDoubleClick {
  public:
    static constexpr int DefaultFuseMs = 500;

    enum class Outcome { SingleClick, DeferSingleClick, DoubleClick };

    struct Candidate {
        int target = -1;
        qint64 atMs = -1;
        QPointF logicalPoint;
    };

    void clear() {
        m_candidate.reset();
    }

    bool hasCandidate() const {
        return m_candidate.has_value();
    }

    Outcome tap(int target, qint64 nowMs, QPointF logicalPoint, int fuseMs, double distance,
                bool hasDoubleClickAction) {
        if (hasDoubleClickAction && m_candidate && m_candidate->target == target && fuseMs > 0 &&
            nowMs >= m_candidate->atMs && nowMs - m_candidate->atMs <= fuseMs &&
            std::hypot(logicalPoint.x() - m_candidate->logicalPoint.x(),
                       logicalPoint.y() - m_candidate->logicalPoint.y()) <= distance) {
            m_candidate.reset();
            return Outcome::DoubleClick;
        }
        if (hasDoubleClickAction && fuseMs > 0) {
            m_candidate = Candidate{target, nowMs, logicalPoint};
            return Outcome::DeferSingleClick;
        }
        m_candidate.reset();
        return Outcome::SingleClick;
    }

  private:
    std::optional<Candidate> m_candidate;
};
