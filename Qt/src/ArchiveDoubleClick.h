#pragma once
#include <QPointF>
#include <QtGlobal>
#include <cmath>
#include <optional>

/**
 * 3D 资料库唱片双击判定器：在窗口逻辑坐标中严格按系统双击间隔与距离阈值判定，
 * 并在单击会切页时延迟提交单击，避免拦截第二次点击。
 */
class ArchiveDoubleClick {
  public:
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

    Outcome tap(int target, qint64 nowMs, QPointF logicalPoint, int intervalMs, double distance,
                bool hasDoubleClickAction, bool deferSingleClick) {
        if (hasDoubleClickAction && m_candidate && m_candidate->target == target && intervalMs > 0 &&
            nowMs >= m_candidate->atMs && nowMs - m_candidate->atMs <= intervalMs &&
            std::hypot(logicalPoint.x() - m_candidate->logicalPoint.x(),
                       logicalPoint.y() - m_candidate->logicalPoint.y()) <= distance) {
            m_candidate.reset();
            return Outcome::DoubleClick;
        }
        if (hasDoubleClickAction && intervalMs > 0) {
            m_candidate = Candidate{target, nowMs, logicalPoint};
            if (deferSingleClick) {
                return Outcome::DeferSingleClick;
            }
        } else {
            m_candidate.reset();
        }
        return Outcome::SingleClick;
    }

  private:
    std::optional<Candidate> m_candidate;
};
