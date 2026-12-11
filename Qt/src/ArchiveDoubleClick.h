#pragma once

#include <QPointF>
#include <QtGlobal>
#include <cmath>
#include <optional>

/** 识别同一资料库唱片的连续点击。首次点击由调用方立即执行。 */
class ArchiveDoubleClick {
  public:
    void clear() {
        m_candidate.reset();
    }

    bool tap(int column, int track, qint64 nowMs, QPointF logicalPoint, int intervalMs, int distance,
             bool enabled) {
        if (!enabled || intervalMs <= 0) {
            clear();
            return false;
        }
        if (m_candidate && m_candidate->column == column && m_candidate->track == track &&
            nowMs >= m_candidate->atMs && nowMs - m_candidate->atMs <= intervalMs &&
            std::hypot(logicalPoint.x() - m_candidate->logicalPoint.x(),
                       logicalPoint.y() - m_candidate->logicalPoint.y()) <= distance) {
            clear();
            return true;
        }
        m_candidate = Candidate{column, track, nowMs, logicalPoint};
        return false;
    }

  private:
    struct Candidate {
        int column;
        int track;
        qint64 atMs;
        QPointF logicalPoint;
    };

    std::optional<Candidate> m_candidate;
};
