#include "NativeHud.h"
#include "CommentsController.h"
#include "PlatformFeatures.h"
#include <QStringList>
#include <QVector>
#include <algorithm>
#include <cmath>

namespace {
const QJsonArray Amber{0.835, 0.639, 0.282, 1};
constexpr double AvatarSize = 46;
constexpr double ContentX = 62;
constexpr double ContentSize = 21;
constexpr double ContentLine = 38;
constexpr double MetaSize = 17;
constexpr double ReplySize = 17;
constexpr double ReplyLine = 30;

QJsonArray inkColor(bool dark) {
    return dark ? QJsonArray{0.92, 0.93, 0.88, 1} : QJsonArray{0.133, 0.165, 0.145, 1};
}

QJsonArray muted(const QJsonArray &value) {
    auto color = value;
    color[3] = 0.62;
    return color;
}

QJsonArray soft(bool dark) {
    return dark ? QJsonArray{0.18, 0.22, 0.18, 1} : QJsonArray{0.898, 0.906, 0.855, 1};
}
}

double NativeHud::commentsListTop() const {
    return PlatformFeatures::PagedSongDetail ? 394 : 452;
}

void NativeHud::commentsPanel(double x, double width) {
    auto &comments = m_music->comments;
    const auto scale = textScale();
    const auto foreground = inkColor(dark);
    const auto secondary = muted(foreground);
    const double listTop = commentsListTop();
    const QRectF viewport(x - 4, listTop, width + 8, CommentsListBottom - listTop);
    const auto maximum = std::max(0., commentsContentBottom - CommentsListBottom);
    commentsScroll = std::clamp(commentsScroll, 0., maximum);

    if (!PlatformFeatures::PagedSongDetail) {
        fill(x - 24, 260, width + 48, 3, foreground);
        fill(x, 282, 8, 8, Amber);
        text("COMMENT ARCHIVE / 评论档案", x + 18, 278, 15, "demibold", 0, secondary);
        text("歌曲评论", x, 300, 40, "bold");
        const auto titleWidth = m_glyphs->width("歌曲评论", 40, "bold");
        text("Comments", x + titleWidth + 14, 314, 20, "regular", 0, secondary);
        button("关闭", x + width - 80, 276, 80, 48, "comments:close", 18);
    }

    const auto sourceHead = comments.sourceName.isEmpty() ? m_music->providerName() : comments.sourceName;
    QString sourceRest;
    if (m_music->provider == "siren") {
        if (!comments.sourceLabel.isEmpty()) {
            sourceRest = QStringLiteral(" · 已匹配 ") + comments.sourceLabel;
        } else if (comments.status == "loading") {
            sourceRest = QStringLiteral(" · 正在匹配歌曲…");
        } else {
            sourceRest = QStringLiteral(" · 未匹配到歌曲");
        }
    }
    if (comments.total > 0) {
        sourceRest += QStringLiteral(" · ") + CommentsController::compactCount(comments.total) +
                      QStringLiteral(" 条评论");
    }
    const auto sourceHeadWidth = m_glyphs->width(sourceHead, 18, "demibold");
    const double sourceY = PlatformFeatures::PagedSongDetail ? 288 : 358;
    const double sourceWidth = PlatformFeatures::PagedSongDetail ? width - 52 : width;
    text(sourceHead, x, sourceY, 18, "demibold");
    if (!sourceRest.isEmpty()) {
        text(fit(sourceRest, 18, sourceWidth - sourceHeadWidth - 12), x + sourceHeadWidth + 6, sourceY, 18,
             "regular", 0, secondary);
    }

    const double controlsY = listTop - 62;
    const auto chip = [&](const QString &label, const QString &action, bool active, double cx) {
        constexpr double chipWidth = 102;
        if (active) {
            auto tint = Amber;
            tint[3] = 0.16;
            fill(cx, controlsY, chipWidth, 40, tint);
            fill(cx, controlsY + 37, chipWidth, 3, Amber);
        }
        text(label, cx + 12, controlsY + 10, 18, active ? "demibold" : "regular", 0,
             active ? foreground : secondary);
        hit(cx - 4, controlsY - 4, chipWidth + 8, 48, action, label);
    };
    chip(QStringLiteral("热门"), QStringLiteral("comments:sort:hot"), comments.sort == "hot", x);
    chip(QStringLiteral("最新"), QStringLiteral("comments:sort:new"), comments.sort == "new", x + 110);
    const auto refreshWidth = m_glyphs->width("刷新 ↻", 17, "regular");
    text("刷新 ↻", x + width - refreshWidth, controlsY + 10, 17, "regular", 0, secondary);
    hit(x + width - refreshWidth - 10, controlsY - 4, refreshWidth + 20, 48, "comments:refresh", "刷新评论");

    const auto firstHit = hits.size();
    save();
    clip(viewport.x(), viewport.y(), viewport.width(), viewport.height());
    double y = listTop - commentsScroll;
    if (comments.status == "loading" || comments.status == "idle") {
        const auto message = comments.message.isEmpty() ? QStringLiteral("正在读取评论…") : comments.message;
        const auto lines = m_glyphs->wrap(message, width - 24, 18);
        for (int index = 0; index < int(lines.size()); ++index) {
            text(lines.at(index), x, y + 24 * scale + index * 30 * scale, 18, "regular", 0, secondary);
        }
        y += (24 + lines.size() * 30 + 16) * scale;
    } else if (comments.status == "error" || comments.status == "empty") {
        const auto message = comments.message.isEmpty() ? QStringLiteral("暂无评论") : comments.message;
        const auto lines = m_glyphs->wrap(message, width - 24, 18);
        for (int index = 0; index < int(lines.size()); ++index) {
            text(lines.at(index), x, y + 24 * scale + index * 30 * scale, 18, "regular", 0, secondary);
        }
        y += (24 + lines.size() * 30 + 16) * scale;
        button("重新加载", x, y, 150, 48, "comments:retry", 18);
        y += 66 * scale;
    } else {
        for (const auto &item : comments.items) {
            const auto id = item["id"].toString();
            const auto avatarUrl = item["avatarUrl"].toString();
            comments.ensureAvatar(avatarUrl);
            const auto avatarKey = comments.avatar(avatarUrl);
            if (!avatarKey.isEmpty()) {
                image(avatarKey, x, y, AvatarSize, AvatarSize);
            } else {
                auto placeholder = secondary;
                placeholder[3] = 0.12;
                fill(x, y, AvatarSize, AvatarSize, placeholder);
                const auto initial = item["nickname"].toString().trimmed().left(1);
                centeredText(initial, x + AvatarSize / 2, y + AvatarSize / 2, 18, "demibold", true);
            }
            limited(item["nickname"].toString(), x + ContentX, y - 2, 20, width - ContentX - 104, "demibold");
            const auto time = CommentsController::relativeTime(item["time"].toDouble());
            if (!time.isEmpty()) {
                text(time, x + width - 92, y + 2, 16, "regular", 0, secondary);
            }
            const auto expanded = item["expanded"].toBool();
            auto lines = m_glyphs->wrap(item["content"].toString(), width - ContentX, ContentSize);
            const bool truncated = !expanded && lines.size() > 6;
            if (!expanded && lines.size() > 6) {
                lines = lines.mid(0, 6);
            }
            double rowY = y + 36 * scale;
            for (const auto &line : lines) {
                text(line, x + ContentX, rowY, ContentSize, "regular");
                rowY += ContentLine * scale;
            }
            const double metaY = rowY + 12 * scale;
            const auto liked = QStringLiteral("♥ ") + CommentsController::compactCount(item["likedCount"].toInt());
            text(liked, x + ContentX, metaY, MetaSize, "regular", 0, secondary);
            const auto replyCount = item["replyCount"].toInt();
            const auto repliesExpanded = item["repliesExpanded"].toBool();
            if (replyCount > 0) {
                const auto label = repliesExpanded
                                       ? QStringLiteral("收起回复 ↑")
                                       : QString::number(replyCount) + QStringLiteral(" 条回复 ↓");
                const auto replyX = x + ContentX + m_glyphs->width(liked, MetaSize, "regular") + 24;
                limited(label, replyX, metaY, MetaSize, width - (replyX - x) - 14, "regular");
                hit(replyX - 10, metaY - 14, 180, 48, "comments:replies:" + id, label);
            }
            if (truncated || expanded) {
                const auto label = expanded ? QStringLiteral("收起") : QStringLiteral("展开全文");
                limited(label, x + width - 84, metaY, MetaSize, 84, "regular");
                hit(x + width - 94, metaY - 14, 96, 48, "comments:expand:" + id, label);
            }
            double afterMeta = metaY + 36 * scale;
            const auto replies = repliesExpanded ? item["replies"].toArray() : item["inlineReplies"].toArray();
            if (!replies.isEmpty() || item["repliesLoading"].toBool() ||
                !item["repliesError"].toString().isEmpty()) {
                const double blockTop = afterMeta + 8;
                const double innerX = x + ContentX + 16;
                const double innerWidth = width - ContentX - 32;
                struct ReplyBlock {
                    QString prefix;
                    double prefixWidth = 0;
                    QStringList lines;
                };
                QVector<ReplyBlock> blocks;
                double blockHeight = 32 * scale;
                for (const auto &replyValue : replies) {
                    const auto reply = replyValue.toObject();
                    auto prefix = reply["nickname"].toString();
                    const auto target = reply["replyTo"].toString();
                    if (!target.isEmpty()) {
                        prefix += QStringLiteral(" 回复 @") + target;
                    }
                    prefix += QStringLiteral("：");
                    const auto text = prefix + reply["content"].toString();
                    ReplyBlock block;
                    block.prefix = prefix;
                    block.prefixWidth = m_glyphs->width(prefix, ReplySize, "demibold");
                    block.lines = m_glyphs->wrap(text, innerWidth, ReplySize);
                    blocks.append(block);
                    blockHeight += (block.lines.size() * ReplyLine + 10) * scale;
                }
                QString statusText;
                QString statusAction;
                if (item["repliesLoading"].toBool()) {
                    statusText = QStringLiteral("正在加载回复…");
                } else if (!item["repliesError"].toString().isEmpty()) {
                    statusText = QStringLiteral("回复加载失败，点击重试");
                    statusAction = "comments:replies:" + id;
                } else if (replyCount > replies.size() && !repliesExpanded) {
                    statusText = QStringLiteral("查看全部 %1 条回复 ↓").arg(replyCount);
                    statusAction = "comments:replies:" + id;
                } else if (repliesExpanded && item["repliesHasMore"].toBool()) {
                    statusText = QStringLiteral("查看更多回复 ↓");
                    statusAction = "comments:replies-more:" + id;
                }
                if (!statusText.isEmpty()) {
                    blockHeight += 34 * scale;
                }
                fill(x + ContentX, blockTop, width - ContentX, blockHeight, soft(dark));
                double replyY = blockTop + 16 * scale;
                for (const auto &block : blocks) {
                    const bool inlineName = block.prefixWidth < innerWidth - 48;
                    if (inlineName) {
                        text(block.prefix, innerX, replyY, ReplySize, "demibold");
                    }
                    for (int line = 0; line < block.lines.size(); ++line) {
                        auto value = block.lines.at(line);
                        auto lineX = innerX;
                        if (inlineName && line == 0) {
                            value = value.mid(block.prefix.size());
                            lineX += block.prefixWidth;
                        }
                        if (!value.isEmpty()) {
                            text(value, lineX, replyY + line * ReplyLine * scale, ReplySize, "regular", 0,
                                 secondary);
                        }
                    }
                    replyY += (block.lines.size() * ReplyLine + 10) * scale;
                }
                if (!statusText.isEmpty()) {
                    limited(statusText, innerX, replyY + 4 * scale, ReplySize, innerWidth, "regular");
                    if (!statusAction.isEmpty()) {
                        hit(x + ContentX, replyY - 6, width - ContentX, 42, statusAction, statusText);
                    }
                }
                afterMeta = blockTop + blockHeight + 12 * scale;
            }
            const auto rowBottom = afterMeta + 10 * scale;
            auto divider = foreground;
            divider[3] = 0.14;
            fill(x, rowBottom, width, 1, divider);
            y = rowBottom + 28 * scale;
        }
        if (comments.hasMore) {
            if (comments.loadingMore) {
                centeredText("正在加载更多…", x + width / 2, y + 26, 17, "regular", true);
            } else {
                centeredText("加载更多评论 ↓", x + width / 2, y + 26, 17, "regular", true);
                hit(x, y, width, 56, "comments:load-more", "加载更多评论");
            }
            y += 64;
        } else if (!comments.items.isEmpty()) {
            centeredText("END OF COMMENTS / 评论到底了", x + width / 2, y + 26, 14, "regular", true);
            y += 64;
        }
    }
    restore();
    if (PlatformFeatures::PagedSongDetail) {
        HudScroll::clipHits(hits, firstHit, viewport);
    }
    // y 是叠加了本次滚动偏移的绘制坐标；内容总高度必须去掉偏移，
    // 否则越往下滚可滚范围越小，滚轮会被反复夹回造成抽搐。
    commentsContentBottom = y + commentsScroll;
    // 评论可滚，但原来没有任何位置指示（#120 反馈）：右侧给一条轨道 + 滑块。
    // 评论档案与普通布局使用不同的列表起点，滚动条沿当前视口计算。
    const double listHeight = viewport.height();
    const double contentHeight = commentsContentBottom - listTop;
    if (contentHeight > listHeight) {
        const double thumb = std::clamp(listHeight * listHeight / contentHeight, 28., 40.);
        const double travel = std::clamp(commentsScroll / (contentHeight - listHeight), 0., 1.);
        auto railTrack = foreground;
        railTrack[3] = 0.14;
        auto railThumb = foreground;
        railThumb[3] = 0.45;
        fill(x + width + 8, listTop, 2, listHeight, railTrack);
        fill(x + width + 8, listTop + travel * (listHeight - thumb), 2, thumb, railThumb);
        m_commentsScrollRail = QRectF(x + width + 8, listTop, 2, listHeight);
        m_commentsScrollThumb =
            QRectF(x + width + 8, listTop + travel * (listHeight - thumb), 2, thumb);
    } else {
        m_commentsScrollRail = QRectF();
        m_commentsScrollThumb = QRectF();
    }
}

void NativeHud::scrollCommentsRailTo(double y) {
    const double maximum = std::max(0., commentsContentBottom - CommentsListBottom);
    if (m_commentsScrollRail.isEmpty() || maximum <= 0) {
        return;
    }
    const double fraction =
        std::clamp((y - m_commentsScrollRail.top()) /
                       std::max(1., m_commentsScrollRail.height() - m_commentsScrollThumb.height()),
                   0., 1.);
    commentsScroll = fraction * maximum;
}
