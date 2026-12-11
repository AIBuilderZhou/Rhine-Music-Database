#include "NativeScene.h"
#include "NativeViewer.h"
#include <algorithm>
#include <cmath>

bool NativeScene::canBrowse() const {
    return !decorativeArchive() && m_looping && m_targetDetail == 0 && m_detail < 0.2 && m_reveal >= 0.8;
}
void NativeScene::resetPointer(bool stopMomentum) {
    m_pendingHover.reset();
    m_captured = false;
    m_dragging = false;
    m_dragTrack.reset();
    m_holding = false;
    m_browsing = false;
    m_hover.reset();
    if (stopMomentum && m_momentum) {
        m_columnCamera.velocity = 0;
        m_rail.velocity = 0;
        m_momentum.reset();
    }
    m_cursor = canBrowse() ? "grab" : "default";
}
SceneMotion::DragProjection NativeScene::dragProjection() const {
    const auto center = Matrix::compose(m_actor.position, m_actor.rotation).point({0, 1.85, 0});
    const auto projection = m_projection * m_view;
    const auto project = [&](Vector motion) {
        const auto from = projection.point(center + motion * -0.5);
        const auto to = projection.point(center + motion * 0.5);
        return QPointF((to.x - from.x) * m_width / 2, -(to.y - from.y) * m_height / 2);
    };
    return {project({-5.2, 0, 0}), project({0, 0, -0.62})};
}

/** 用同一批可见实例做拾取；先检查卡片边界，再访问原生 BVH，不遍历部件对象树。 */
std::optional<NativeScene::Cell> NativeScene::pick(double x, double y) {
    if (decorativeArchive()) {
        return std::nullopt;
    }
    const auto inverse = (m_projection * m_view).inverse();
    const auto direction =
        (inverse.point({x / m_width * 2 - 1, -y / m_height * 2 + 1, 0.5}) - m_eye).normalized();
    // 资料库：可见面用模型真实包围盒算 —— 卡片在本地是轴对齐盒子，8 个角投影后的凸包就是
    // 它在屏幕上画出来的轮廓（盒脊本来就是盒子的一部分，自然包含，不再另写面板常数）。覆盖
    // 光标的多张卡里取射线进入盒子最近的那张，也就是画在最上面的那张。选中/归位中的卡也参与。
    if (archiveLayout() && m_mode == "archive") {
        const auto low = m_appearance.boundsMinimum;
        const auto high = m_appearance.boundsMaximum;
        const auto hull = [&](const Matrix &cardMatrix) {
            QVector<QPointF> corners;
            corners.reserve(8);
            for (int mask = 0; mask < 8; ++mask) {
                const auto value = (m_projection * m_view * cardMatrix)
                                       .point({(mask & 1) ? high.x : low.x, (mask & 2) ? high.y : low.y,
                                               (mask & 4) ? high.z : low.z});
                corners.append(QPointF((value.x + 1) * m_width / 2, (1 - value.y) * m_height / 2));
            }
            // 卡片很薄（厚 0.348、宽 5），投影后多个角几乎重合，按极角排序会给出非凸多边形；
            // 用单调链求真正的凸包，命中判定才不会漏掉薄边。
            std::sort(corners.begin(), corners.end(), [](const QPointF &first, const QPointF &second) {
                return first.x() == second.x() ? first.y() < second.y() : first.x() < second.x();
            });
            const auto cross = [](const QPointF &origin, const QPointF &first, const QPointF &second) {
                return (first.x() - origin.x()) * (second.y() - origin.y()) -
                       (first.y() - origin.y()) * (second.x() - origin.x());
            };
            QVector<QPointF> outline(corners.size() * 2);
            int size = 0;
            for (const auto &corner : corners) {
                while (size >= 2 && cross(outline.at(size - 2), outline.at(size - 1), corner) <= 0) {
                    --size;
                }
                outline[size++] = corner;
            }
            for (int index = int(corners.size()) - 2, floor = size + 1; index >= 0; --index) {
                while (size >= floor && cross(outline.at(size - 2), outline.at(size - 1), corners.at(index)) <= 0) {
                    --size;
                }
                outline[size++] = corners.at(index);
            }
            outline.resize(std::max(0, size - 1));
            return outline;
        };
        const auto inside = [](const QVector<QPointF> &outline, double px, double py) {
            bool positive = false;
            bool negative = false;
            for (qsizetype index = 0; index < outline.size(); ++index) {
                const auto &from = outline.at(index);
                const auto &to = outline.at((index + 1) % outline.size());
                const double side =
                    (to.x() - from.x()) * (py - from.y()) - (to.y() - from.y()) * (px - from.x());
                positive = positive || side > 1e-9;
                negative = negative || side < -1e-9;
            }
            return !(positive && negative);
        };
        // 射线在卡片本地空间跟包围盒求交，返回进入距离——这个像素上这张卡的深度。
        const auto depth = [&](const Matrix &cardMatrix) {
            const auto local = cardMatrix.inverse();
            const auto origin = local.point(m_eye);
            const auto heading = local.direction(direction);
            const double starts[]{origin.x, origin.y, origin.z};
            const double steps[]{heading.x, heading.y, heading.z};
            const double minimums[]{low.x, low.y, low.z};
            const double maximums[]{high.x, high.y, high.z};
            double near = -1e100;
            double far = 1e100;
            for (int axis = 0; axis < 3; ++axis) {
                if (steps[axis] == 0) {
                    if (starts[axis] < minimums[axis] || starts[axis] > maximums[axis]) {
                        return 1e100;
                    }
                    continue;
                }
                auto first = (minimums[axis] - starts[axis]) / steps[axis];
                auto last = (maximums[axis] - starts[axis]) / steps[axis];
                if (first > last) {
                    std::swap(first, last);
                }
                near = std::max(near, first);
                far = std::min(far, last);
            }
            return near > far || far < 0 ? 1e100 : std::max(near, 0.);
        };
        double nearestDepth = 1e100;
        std::optional<Cell> hitCell;
        const auto consider = [&](const Matrix &cardMatrix, const Cell &cell) {
            const auto outline = hull(cardMatrix);
            if (!inside(outline, x, y)) {
                return;
            }
            const double distance = depth(cardMatrix);
            if (distance < nearestDepth) {
                nearestDepth = distance;
                hitCell = cell;
            }
        };
        for (qsizetype index = 0; index < m_drawnCells.size(); ++index) {
            consider(m_drawnMatrices.at(index), m_drawnCells.at(index));
        }
        consider(Matrix::compose(m_actor.position, m_actor.rotation), m_actor.cell);
        for (const auto &actor : m_returning) {
            consider(Matrix::compose(actor.position, actor.rotation), actor.cell);
        }
        // 光标落在两张卡之间的缝上时交给下面的射线/兜底路径，不能在这里直接返回空。
        if (hitCell) {
            return hitCell;
        }
    }
    double nearest = 1e100;
    std::optional<Cell> result;
    const auto card = [&](const Matrix &matrix, Cell cell, bool allMeshes) {
        if (allMeshes && !archiveActorInSlot(cell.lane)) { return; }
        if (archiveLayout() && m_mode == "archive" && archiveTrackIndex(cell) < 0) {
            return;
        }
        const auto inverse = matrix.inverse();
        const auto origin = inverse.point(m_eye);
        const auto localDirection = inverse.direction(direction);
        // 保守边界包含原壳体、印刷与倾斜；只排除射线不可能到达的卡片。
        const double starts[]{origin.x, origin.y, origin.z};
        const double directions[]{localDirection.x, localDirection.y, localDirection.z};
        // 只对**盘面**那一层做射线筛选：原来的 -0.3..4.1 把整张卡（含上下留白）都算进去，
        // 命中点会落在留白上，行与行之间的有效高度实测 76/124/276px，点击就 off-by-one（#103）。
        const double minimum[]{-2.5, 2.8, -0.05};
        const double maximum[]{2.5, 3.7, 0.22};
        double low = -1e100;
        double high = 1e100;
        for (int axis = 0; axis < 3; ++axis) {
            if (directions[axis] == 0) {
                if (starts[axis] < minimum[axis] || starts[axis] > maximum[axis]) {
                    return;
                }
                continue;
            }
            auto first = (minimum[axis] - starts[axis]) / directions[axis];
            auto last = (maximum[axis] - starts[axis]) / directions[axis];
            if (first > last) {
                std::swap(first, last);
            }
            low = std::max(low, first);
            high = std::min(high, last);
        }
        if (low > high || high < 0 || low > nearest) {
            return;
        }
        const QVariantList originValues{origin.x, origin.y, origin.z};
        const QVariantList directionValues{localDirection.x, localDirection.y, localDirection.z};
        for (const auto mesh : m_appearance.pickingMeshes) {
            if (!allMeshes && !m_glassCase && mesh != m_appearance.pickingMeshes.first()) {
                continue;
            }
            const auto hit = m_picking.raycast(mesh, originValues, directionValues, 2);
            if (hit.isEmpty()) {
                continue;
            }
            const auto point = matrix.point({hit["x"].toDouble(), hit["y"].toDouble(), hit["z"].toDouble()});
            const auto distance = (point - m_eye).length();
            if (distance >= 5 && distance <= 300 && distance < nearest) {
                nearest = distance;
                result = cell;
            }
        }
    };
    for (int index = 0; index < m_drawnCells.size(); ++index) {
        card(m_drawnMatrices.at(index), m_drawnCells.at(index), false);
    }
    card(Matrix::compose(m_actor.position, m_actor.rotation), m_actor.cell, true);
    for (const auto &actor : m_returning) {
        card(Matrix::compose(actor.position, actor.rotation), actor.cell, true);
    }
    if (result) {
        return result;
    }
    // 射线完全没命中：点落在两张唱片之间的缝上（那里没有任何网格）。按屏幕位置补到
    // **同一列里最近的一张**，否则这些位置点了没反应，用户就以为"点不动"或"点到隔壁"。
    // 排序只在这里生效，绝不和上面的深度命中抢结果——玻璃主题的盒脊必须继续走精确命中
    // 那条路（frozen contract：glass archive picking）。
    double nearestScreen = 1e100;
    for (int index = 0; index < m_drawnCells.size(); ++index) {
        const Cell cell = m_drawnCells.at(index);
        if (archiveLayout() && m_mode == "archive" && archiveTrackIndex(cell) < 0) {
            continue;
        }
        const auto projection = m_projection * m_view * m_drawnMatrices.at(index);
        const auto at = [&](double lx, double ly) {
            const auto value = projection.point({lx, ly, 0.19});
            return QPointF((value.x + 1) * m_width / 2, (1 - value.y) * m_height / 2);
        };
        // 标签中心：用户视觉对齐的那一点（Printed_Label y 2.835..3.245 的中心）。
        const auto centre = at(0., 3.04);
        const auto left = at(-2.5, 3.04);
        const auto right = at(2.5, 3.04);
        if (std::abs(x - centre.x()) > std::abs(right.x() - left.x()) / 2) {
            continue;
        }
        const double distance = std::hypot(x - centre.x(), y - centre.y());
        if (distance < nearestScreen) {
            nearestScreen = distance;
            result = cell;
        }
    }
    return result;
}

std::optional<NativeScene::ArchiveIndexTarget> NativeScene::archiveIndexPick(double x, double y) const {
    if (!archiveLayout() || m_mode != "archive" || m_archiveOverview <= 0.01 ||
        m_archiveIndexHits.isEmpty() || m_viewer->isOpen()) {
        return std::nullopt;
    }
    const auto inverse = (m_projection * m_view).inverse();
    const auto direction =
        (inverse.point({x / m_width * 2 - 1, -y / m_height * 2 + 1, 0.5}) - m_eye).normalized();
    double nearest = 1e100;
    std::optional<ArchiveIndexTarget> result;
    for (const auto &entry : m_archiveIndexHits) {
        const auto localOrigin = entry.inverseModel.point(m_eye);
        const auto localDir = entry.inverseModel.direction(direction);
        if (std::abs(localDir.z) < 1e-8) {
            continue;
        }
        const double t = -localOrigin.z / localDir.z;
        if (t <= 0.) {
            continue;
        }
        const double u = localOrigin.x + localDir.x * t;
        const double v = localOrigin.y + localDir.y * t;
        // 按各标牌/歌单文字实测局部 UV 区间做精确三维射线命中检测。
        if (u < entry.minU || u > entry.maxU || v < entry.minV || v > entry.maxV) {
            continue;
        }
        const double distance = (entry.model.point({u, v, 0.}) - m_eye).length();
        if (distance >= 5. && distance <= 300. && distance < nearest) {
            nearest = distance;
            result = ArchiveIndexTarget{entry.position, entry.lane - m_archiveCell.lane};
        }
    }
    return result;
}

void NativeScene::setArchiveIndexHover(std::optional<QPointF> point) {
    std::optional<int> nextHover;
    if (point && archiveLayout() && m_mode == "archive" && m_archiveOverview > 0.01 &&
        !m_archiveIndexHits.isEmpty() && !m_viewer->isOpen()) {
        const auto inverse = (m_projection * m_view).inverse();
        const auto direction =
            (inverse.point({point->x() / m_width * 2 - 1, -point->y() / m_height * 2 + 1, 0.5}) - m_eye)
                .normalized();
        double nearest = 1e100;
        for (const auto &entry : m_archiveIndexHits) {
            const auto localOrigin = entry.inverseModel.point(m_eye);
            const auto localDir = entry.inverseModel.direction(direction);
            if (std::abs(localDir.z) < 1e-8) {
                continue;
            }
            const double t = -localOrigin.z / localDir.z;
            if (t <= 0.) {
                continue;
            }
            const double u = localOrigin.x + localDir.x * t;
            const double v = localOrigin.y + localDir.y * t;
            if (u < entry.minU || u > entry.maxU || v < entry.minV || v > entry.maxV) {
                continue;
            }
            const double distance = (entry.model.point({u, v, 0.}) - m_eye).length();
            if (distance >= 5. && distance <= 300. && distance < nearest) {
                nearest = distance;
                nextHover = entry.lane;
            }
        }
    }
    const QString nextCursor = nextHover ? QStringLiteral("pointer") : QStringLiteral("grab");
    if (m_archiveIndexHover != nextHover || m_cursor != nextCursor) {
        m_archiveIndexHover = nextHover;
        m_cursor = nextCursor;
        m_changed = true;
    }
}

void NativeScene::navigatePlane(SceneMotion::DragPosition coordinate) {
    const Cell goal{int(std::floor(coordinate.lane + 0.5)), int(std::floor(coordinate.row + 0.5))};
    const auto from = m_actor.cell;
    if (goal == from) {
        return;
    }
    const auto steps = std::min(64, std::max(std::abs(goal.lane - from.lane), std::abs(goal.row - from.row)));
    m_navigating = true;
    for (int index = 1; index <= steps; ++index) {
        const Cell cell{int(std::floor(from.lane + double(goal.lane - from.lane) * index / steps + 0.5)),
                        int(std::floor(from.row + double(goal.row - from.row) * index / steps + 0.5))};
        if (cell != m_actor.cell) {
            select(fileAt(cell), {{"cell", QJsonObject{{"lane", cell.lane}, {"row", cell.row}}}});
        }
    }
    m_navigating = false;
}
void NativeScene::moveArchive(double x, double y) {
    const bool pending = !m_drag.active;
    m_drag.move(x, y, m_clock * 1000);
    m_moved = m_moved || m_drag.moved;
    if (!m_drag.active) {
        return;
    }
    if (pending) {
        m_startTrack = {m_columnCamera.value, m_rail.value};
    }
    m_hover.reset();
    m_lastInteraction = m_clock;
    m_cursor = "grabbing";
    const auto lane = m_startTrack.lane + m_drag.value.lane * 5.2;
    m_dragTrack = SceneMotion::DragPosition{lane, m_startTrack.row - m_drag.value.row * 0.62};
    const double laneTravel = (m_dragTrack->lane - m_columnCamera.value) / 5.2;
    const double rowTravel = (m_rail.value - m_dragTrack->row) / 0.62;
    recordArchiveScroll(std::abs(laneTravel) > std::abs(rowTravel) ? laneTravel : rowTravel,
                        qRound64(m_clock * 1000.));
    m_columnCamera = {m_dragTrack->lane, 0};
    m_rail = {m_dragTrack->row, 0};
    navigatePlane({m_columnCamera.value / 5.2 + 2, (-m_rail.value - 2.17) / 0.62 + 15.5});
}
void NativeScene::pointer(QString type, double x, double y, double delta) {
    m_changed = true;
    if (m_viewer->isOpen()) {
        m_viewer->pointer(type, x, y, delta);
        return;
    }
    if (type == "pointercancel" || type == "lostpointercapture") {
        resetPointer(false);
    } else if (type == "pointerleave") {
        m_pendingHover.reset();
        m_pointer = {};
        m_hover.reset();
    } else if (type == "pointerdown") {
        if (!canBrowse() && !m_canInspect) {
            return;
        }
        m_pendingHover.reset();
        m_captured = true;
        m_moved = m_momentum.has_value();
        m_down = {x, y};
        m_previous = {x, y};
        m_browsing = canBrowse();
        m_momentum.reset();
        if (m_browsing) {
            m_columnCamera.velocity = 0;
            m_rail.velocity = 0;
        }
        m_holding = m_browsing;
        m_dragging = !m_browsing && m_canInspect;
        m_startTrack = {m_columnCamera.value, m_rail.value};
        m_drag.start(x, y, dragProjection(), m_clock * 1000);
        beginArchiveScroll(qRound64(m_clock * 1000.));
        m_hover.reset();
    } else if (type == "pointermove") {
        if (!m_captured) {
            m_pendingHover = QPointF(x, y);
            return;
        }
        m_moved = m_moved || std::hypot(x - m_down.x(), y - m_down.y()) > 7;
        if (m_browsing) {
            if (!canBrowse()) {
                resetPointer();
                return;
            }
            moveArchive(x, y);
        } else if (m_dragging && m_canInspect) {
            m_targetRotation = std::clamp(m_targetRotation + (x - m_previous.x()) * 0.004, -0.8, 0.8);
            m_previous = {x, y};
        }
    } else if (type == "pointerup" && m_captured) {
        if (m_browsing && canBrowse()) {
            moveArchive(x, y);
            if (m_drag.active && !m_reduced) {
                m_momentum.emplace(SceneMotion::DragPosition{m_columnCamera.value / 5.2 + 2,
                                                             (-m_rail.value - 2.17) / 0.62 + 15.5},
                                   m_drag.releaseVelocity(m_clock * 1000, false));
                m_momentumTime = m_clock;
            } else if (!m_drag.active && !m_moved) {
                const auto cell = pick(x, y);
                if (cell) {
                    select(fileAt(*cell), {{"cell", QJsonObject{{"lane", cell->lane}, {"row", cell->row}}}});
                }
            }
        }
        resetPointer(false);
    }
}
void NativeScene::rebase() {
    Cell shift;
    if (std::abs(m_actor.cell.lane) > 2048) {
        shift.lane = int(std::floor((m_actor.cell.lane - 2) / 5.0 + 0.5)) * 5;
    }
    if (std::abs(m_actor.cell.row) > 2048) {
        shift.row = int(std::floor((m_actor.cell.row - 12) / 8.0)) * 8;
    }
    if (shift == Cell{}) {
        return;
    }
    m_hover.reset();
    m_hoverLifts.clear();
    m_actor.cell.lane -= shift.lane;
    m_actor.cell.row -= shift.row;
    m_origin.lane += shift.lane;
    m_origin.row += shift.row;
    m_laneFocus.value -= shift.lane;
    m_shoulder.value -= shift.row;
    m_columnCamera.value -= shift.lane * 5.2;
    m_rail.value += shift.row * 0.62;
    for (auto &actor : m_returning) {
        actor.cell.lane -= shift.lane;
        actor.cell.row -= shift.row;
    }
    for (auto &pulse : m_pulses) {
        pulse.cell.lane -= shift.lane;
        pulse.cell.row -= shift.row;
    }
}
void NativeScene::openViewer() {
    m_changed = true;
    m_viewer->open(m_clock);
}
bool NativeScene::viewerOpen() const {
    return m_viewer->isOpen();
}
bool NativeScene::viewerTargetVisible() const {
    return m_viewer->targetVisible();
}
void NativeScene::coverFront(bool front) {
    m_changed = true;
    m_viewer->coverFront(front);
}
void NativeScene::viewerAction(QString action) {
    m_changed = true;
    m_viewer->action(action, m_clock);
}
void NativeScene::viewerKey(QString key) {
    m_changed = true;
    m_viewer->key(key, m_clock);
}
