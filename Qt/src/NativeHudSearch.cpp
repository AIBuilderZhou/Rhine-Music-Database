#include "NativeHud.h"
#include "MusicData.h"
#include "DiscoverArtwork.h"
#include <QUrl>
#include <algorithm>
#include <cmath>

namespace {
constexpr double SearchInset = 53;
constexpr double SpotlightBarTop = 44;
constexpr double SpotlightBarHeight = 60;
constexpr double SpotlightTabTop = 153;
constexpr double SearchBarTop = 172;
constexpr double SearchBarHeight = 66;
constexpr double SearchTabTop = 252;
constexpr double SearchTabHeight = 36;
constexpr double SearchTableY = 302;
constexpr double SearchFooterY = 786;
constexpr double SearchKindGap = 26;
constexpr double SearchSortGap = 20;
constexpr double SearchTitleX = 107;
constexpr double SearchActionWidth = 136;

QJsonArray accent() {
    return {0.835, 0.639, 0.282, 1};
}

QJsonArray mutedInk(const QJsonArray &ink) {
    auto value = ink;
    value[3] = 0.55;
    return value;
}

QJsonArray faintInk(const QJsonArray &ink, double alpha) {
    auto value = ink;
    value[3] = alpha;
    return value;
}

QJsonArray searchBarFill(bool dark) {
    return dark ? QJsonArray{0.169, 0.200, 0.173, 1} : QJsonArray{0.898, 0.906, 0.855, 1};
}

QJsonArray searchTagFill(bool dark) {
    return dark ? QJsonArray{1, 1, 1, 0.07} : QJsonArray{0.10, 0.11, 0.10, 0.05};
}
}

/** 检索面板只重排弹窗内部；外框尺寸、位置和 QML 输入框几何均由宿主保持。 */
void NativeHud::searchPanel(double x, double y, double width) {
    searchToolbar(x, y, width);
    searchResultList(x, y, width);
    searchFooter(x, y, width);
}

void NativeHud::searchToolbar(double x, double y, double width) {
    const auto left = x + SearchInset;
    const auto usable = width - SearchInset * 2;
    const auto muted = mutedInk(ink());
    const auto gold = accent();

    // 检索条背景
    const auto inset = glassInsetFill();
    fill(left, y + SearchBarTop, usable, SearchBarHeight, inset.isEmpty() ? searchBarFill(dark) : inset);
    fill(left, y + SearchBarTop, 3, SearchBarHeight, glassAccent(gold));
    text("QUERY / 检索词", left + 18, y + SearchBarTop + 10, 9, "regular", 0.08, muted);

    const QStringList kinds{"song", "album", "playlist", "artist"};
    const auto labels = m_music->isLocal() ? QStringList{"歌曲", "专辑", "文件夹", "歌手"}
                                           : QStringList{"歌曲", "专辑", "歌单", "歌手"};
    int activeKind = kinds.indexOf(m_music->searchKind);
    if (activeKind < 0 && m_music->searchKind == "folder") {
        activeKind = 2;
    }
    double cursor = left;
    for (int index = 0; index < labels.size(); ++index) {
        const auto label = labels.at(index);
        const auto labelWidth = m_glyphs->width(label, 13, "regular");
        const bool active = index == activeKind;
        hit(cursor - 4, y + SearchTabTop, labelWidth + 8, SearchTabHeight,
            "music:kind:" + QString::number(index), label);
        text(label, cursor, y + SearchTabTop + 10, 13, active ? "demibold" : "regular", 0,
             active ? ink() : muted);
        if (active) {
            fill(cursor, y + SearchTabTop + SearchTabHeight - 3, labelWidth, 3, gold);
        }
        cursor += labelWidth + SearchKindGap;
    }

    const bool songs =
        std::any_of(m_music->lists[0].cbegin(), m_music->lists[0].cend(),
                    [](const QJsonValue &value) { return value.toObject()["kind"].toString() == "song"; });
    if (songs) {
        const QStringList groupLabels{"原序", "歌手分组", "专辑分组"};
        const QStringList groupKeys{"none", "artist", "album"};
        QVector<double> widths;
        double total = 0;
        for (const auto &label : groupLabels) {
            const auto labelWidth = m_glyphs->width(label, 11, "regular");
            widths.append(labelWidth);
            total += labelWidth;
        }
        total += SearchSortGap * (groupLabels.size() - 1);
        double sortX = x + width - SearchInset - total;
        fill(sortX - 16, y + SearchTabTop + 6, 1, SearchTabHeight - 12, faintInk(ink(), 0.18));
        for (int index = 0; index < groupLabels.size(); ++index) {
            const auto label = groupLabels.at(index);
            const bool active = groupBy == groupKeys.at(index);
            hit(sortX - 4, y + SearchTabTop, widths.at(index) + 8, SearchTabHeight,
                "music:group:" + QString::number(index), label);
            text(label, sortX, y + SearchTabTop + 11, 11, active ? "demibold" : "regular", 0,
                 active ? ink() : muted);
            if (active) {
                fill(sortX, y + SearchTabTop + SearchTabHeight - 2, widths.at(index), 2, gold);
            }
            sortX += widths.at(index) + SearchSortGap;
        }
    }

    rule(left, y + SearchTabTop + SearchTabHeight, usable, 0.18);
    text("ID / 编号", left, y + SearchTableY, 9, "regular", 0.07, muted);
    text("TITLE / 音乐", left + SearchTitleX, y + SearchTableY, 9, "regular", 0.07, muted);
    text("OPEN", x + width - SearchActionWidth, y + SearchTableY, 9, "regular", 0.07, muted);
    rule(left, y + SearchTableY + 16, usable, 0.24);

    if (!activeGroup.isEmpty()) {
        // 分组内的返回入口
        const auto label = QStringLiteral("← 全部分组");
        const auto labelWidth = m_glyphs->width(label, 11, "regular") + 16;
        const auto actionX = x + width - SearchInset - 150 - labelWidth;
        hit(actionX, y + SearchTableY - 7, labelWidth, 28, "music:group-back", "全部分组");
        text(label, actionX + 8, y + SearchTableY, 11, "regular", 0, ink());
    }
}

void NativeHud::searchResultList(double x, double y, double width) {
    const auto left = x + SearchInset;
    const auto usable = width - SearchInset * 2;
    const QRectF viewport(left, y + ResultListTop, usable, ResultListBottom - ResultListTop);
    const auto values = rows(0);
    const auto muted = mutedInk(ink());
    searchRowCount = int(values.size());
    const auto maximum = searchScrollMaximum();
    searchScroll = std::clamp(searchScroll, 0., maximum);

    if (values.isEmpty()) {
        const auto message = m_music->sourceMessage(0);
        text(fit(message, 18, usable, "demibold"), left, y + ResultListTop + 92, 18, "demibold");
        return;
    }

    const auto firstHit = hits.size();
    save();
    clip(viewport.x(), viewport.y(), viewport.width(), viewport.height());
    const auto first = std::max(0, int(std::floor(searchScroll / ResultRowHeight)) - 1);
    const auto last = std::min(int(values.size()) - 1,
                               int(std::ceil((searchScroll + viewport.height()) / ResultRowHeight)) + 1);
    for (int index = first; index <= last; ++index) {
        const auto rowY = y + ResultListTop + index * ResultRowHeight - searchScroll;
        resultListRow(values.at(index), x, rowY, width, m_music->keyword, 0);
    }
    restore();
    HudScroll::clipHits(hits, int(firstHit), viewport);

    const auto railX = x + width - 24;
    const auto railTop = viewport.top() + 8;
    const auto railHeight = viewport.height() - 16;
    const auto track = QRectF(railX, railTop, 3, railHeight);
    const auto rail =
        HudScroll::rail(track, searchRowCount * ResultRowHeight, viewport.height(), searchScroll, 30.);
    fill(track.x(), track.y(), track.width(), track.height(), faintInk(ink(), 0.10));
    if (rail.visible) {
        fill(rail.thumb.x(), rail.thumb.y(), rail.thumb.width(), rail.thumb.height(), faintInk(ink(), 0.45));
    }
}

void NativeHud::resultListRow(const Row &entry, double x, double y, double width, const QString &query,
                              int lane, const QString &coverKey) {
    const auto left = x + SearchInset;
    const auto usable = width - SearchInset * 2;
    const auto muted = mutedInk(ink());
    const auto &value = entry.value;
    const auto title = value["title"].toString();
    const bool showCover = lane > 0;
    const auto coverX = left + SearchTitleX;
    const auto titleX = coverX + (showCover ? LibraryCoverColumn : 0.);
    const auto titleWidth = width - 308 - (titleX - coverX);

    rule(left, y + ResultRowHeight - 1, usable, 0.16);
    text(fit(value["id"].toString(), 10, 92, "regular"), left, y + 20, 10, "regular", 0, muted);
    if (showCover && value["kind"] != "group") {
        const auto coverY = y + (ResultRowHeight - LibraryCoverSize) / 2;
        fill(coverX, coverY, LibraryCoverSize, LibraryCoverSize, searchTagFill(dark));
        image(coverKey, coverX, coverY, LibraryCoverSize, LibraryCoverSize);
    }
    searchTitle(title, query, titleX, y + 11, 18, titleWidth);

    auto kind = value["kind"].toString().toUpper();
    if (kind.isEmpty()) {
        kind = QStringLiteral("SONG");
    }
    auto detail = value["artist"].toString();
    if (detail.isEmpty()) {
        detail = value["album"].toString();
    }
    if (value.contains("playCount")) {
        detail += " / " + QString::number(value["playCount"].toDouble(), 'f', 0) + QStringLiteral(" 次播放");
    }
    const auto detailY = y + std::max(40., 11. + 18. * textScale() + 4.);
    const auto tagWidth = m_glyphs->width(kind, 8, "regular") + 10;
    fill(titleX, detailY, tagWidth, 14, searchTagFill(dark));
    text(kind, titleX + 5, detailY + 1, 8, "regular", 0.06, muted);
    text(fit(detail, 10, titleWidth - tagWidth - 8, "regular"),
         titleX + tagWidth + 8, detailY, 10, "regular", 0, muted);
    const bool playFromSearch = lane == 0 && m_music->desktopArchiveEnabled() &&
                                value["kind"] == "song" && entry.index >= 0;
    const auto actionX = x + width - SearchActionWidth;
    if (playFromSearch) {
        text("播放 ▶", actionX, y + 20, 11, "demibold");
        hit(actionX - 10, y, left + usable - actionX + 10, ResultRowHeight,
            "music:search-play:0:" + QString::number(entry.index), "播放 " + title);
    } else {
        text("查看 ↗", actionX, y + 20, 11, "regular", 0, muted);
    }

    const auto action =
        value["kind"].toString() == "group"
            ? "music:expand:" + QString::fromUtf8(QUrl::toPercentEncoding(value["key"].toString()))
            : "music:result:" + QString::number(lane) + ":" + QString::number(entry.index);
    hit(left, y, playFromSearch ? actionX - 10 - left : usable, ResultRowHeight, action, title);
}

/** 标题按完整字宽截断后，再给匹配关键词画下划线。 */
void NativeHud::searchTitle(const QString &title, const QString &query, double x, double y, double size,
                            double width) {
    const auto shown = fit(title, size, width, "demibold");
    text(shown, x, y, size, "demibold");
    if (query.isEmpty()) {
        return;
    }
    const auto index = shown.indexOf(query, 0, Qt::CaseInsensitive);
    if (index < 0) {
        return;
    }
    const auto prefixWidth = m_glyphs->width(shown.left(index), size, "demibold");
    const auto matchWidth = m_glyphs->width(shown.mid(index, query.size()), size, "demibold");
    if (matchWidth > 0) {
        fill(x + prefixWidth, y + size + 1, matchWidth, 2, glassAccent(accent()));
    }
}

void NativeHud::searchFooter(double x, double y, double width) {
    const auto loaded = int(m_music->lists[0].size());
    if (loaded == 0) {
        return;
    }
    const auto muted = mutedInk(ink());
    fill(x + SearchInset, y + SearchFooterY + 3, 5, 5, glassAccent(accent()));
    text(fit(m_music->sourceMessage(0), 10, width - 320, "regular"), x + SearchInset + 13, y + SearchFooterY, 10,
         "regular", 0, muted);

    const auto total = std::max(m_music->totals[0], loaded);
    QString hint = QStringLiteral("全部已载入");
    if (m_music->searchLoading) {
        hint = QStringLiteral("正在加载…");
    } else if (m_music->hasMore[0]) {
        hint = QStringLiteral("SCROLL / 滚动加载");
    }
    const auto label =
        QStringLiteral("已载入 ") + QString::number(loaded) + " / " + QString::number(total) + " · " + hint;
    const auto labelWidth = m_glyphs->width(label, 9, "regular");
    text(label, x + width - SearchInset - labelWidth, y + SearchFooterY, 9, "regular", 0.04, muted);
}

QJsonArray NativeHud::searchTags() const {
    if (query.trimmed() != m_music->keyword || m_music->lists[0].isEmpty()) {
        return {};
    }
    QSet<QString> available;
    for (const auto &value : m_music->lists[0]) {
        const auto item = value.toObject();
        available.insert(item["kind"].toString());
        if (item["searchLibrary"].toBool()) {
            available.insert("library");
        }
        if (item["searchOnline"].toBool()) {
            available.insert("online");
        }
    }
    auto online = m_music->searchOnlineName();
    if (online.startsWith(QStringLiteral("网易云"))) {
        online = QStringLiteral("网易云");
    }
    const QList<QPair<QString, QString>> labels{
        {"song", "歌曲"},     {"album", "专辑"},     {"playlist", "歌单"}, {"artist", "歌手"},
        {"folder", "文件夹"}, {"library", "资料库"}, {"online", online}};
    QJsonArray tags{QJsonObject{{"id", "all"}, {"label", "全部"}}};
    for (const auto &[id, label] : labels) {
        if (available.contains(id) && !label.isEmpty()) {
            tags.append(QJsonObject{{"id", id}, {"label", label}});
        }
    }
    return tags;
}

void NativeHud::spotlightSearchPanel(double x, double y, double width) {
    spotlightToolbar(x, y, width);
    spotlightResultList(x, y, width);
    spotlightFooter(x, y, width);
}

void NativeHud::spotlightToolbar(double x, double y, double width) {
    const auto left = x + SearchInset;
    const auto usable = width - SearchInset * 2;
    const auto muted = mutedInk(ink());
    const auto inset = glassInsetFill();
    const auto top = y + SpotlightBarTop;
    fill(left, top, usable, SpotlightBarHeight, inset.isEmpty() ? searchBarFill(dark) : inset);
    save();
    translate(left + 15, top + 18);
    op({"path", "M 21 21 L 15 15 M 17 10 Q 17 17 10 17 Q 3 17 3 10 Q 3 3 10 3 Q 17 3 17 10 Z", 2.4, muted});
    restore();
    button(QStringLiteral("关闭"), left + usable - 76, top + 6, 70, 48, "close-modal", 14);

    const auto progress = m_music->searchIndexProgress();
    if (progress["active"].toBool()) {
        const auto progressY = y + 126;
        text(QStringLiteral("正在索引"), left, progressY - 4, 12, "regular", 0, muted);
        const auto trackX = left + 76;
        const auto trackWidth = usable - 166;
        fill(trackX, progressY + 5, trackWidth, 4, searchTagFill(dark));
        const int total = progress["total"].toInt();
        const int done = progress["done"].toInt();
        if (!progress["discovering"].toBool() && total > 0) {
            fill(trackX, progressY + 5, trackWidth * done / total, 4, glassAccent(accent()));
            text(QStringLiteral("%1 / %2").arg(done).arg(total), trackX + trackWidth + 12, progressY - 4, 12,
                 "regular", 0, muted);
        } else {
            fill(trackX, progressY + 5, trackWidth * .12, 4, glassAccent(accent()));
        }
    }

    double cursor = left;
    for (const auto &value : searchTags()) {
        const auto tag = value.toObject();
        const auto id = tag["id"].toString();
        const auto label = tag["label"].toString();
        const bool active = m_searchTag.isEmpty() ? id == "all" : m_searchTag == id;
        const auto size = m_glyphs->width(label, 13 * textScale(), "demibold") + 22;
        const auto top = y + SpotlightTabTop;
        const auto right = cursor + size;
        const auto bottom = top + SearchTabHeight;
        const auto path = QStringLiteral("M %1 %2 H %3 Q %4 %2 %4 %5 V %6 Q %4 %7 %3 %7 "
                                         "H %1 Q %8 %7 %8 %6 V %5 Q %8 %2 %1 %2 Z")
                              .arg(cursor + 9.)
                              .arg(top)
                              .arg(right - 9.)
                              .arg(right)
                              .arg(top + 9.)
                              .arg(bottom - 9.)
                              .arg(bottom)
                              .arg(cursor);
        op({"fill-path", path, active ? faintInk(ink(), 0.17) : searchTagFill(dark)});
        text(label, cursor + 11, top + (SearchTabHeight - 13 * textScale()) / 2 - 2, 13, "demibold", 0,
             active ? ink() : muted);
        hit(cursor, top, size, SearchTabHeight, "music:search-tag:" + id, label);
        cursor += size + 8;
    }
    rule(left, y + SearchListTop - 10, usable, 0.16);
}

void NativeHud::spotlightResultList(double x, double y, double width) {
    const auto left = x + SearchInset;
    const auto usable = width - SearchInset * 2;
    const QRectF viewport(left, y + SearchListTop, usable, ResultListBottom - SearchListTop);
    const auto values = rows(0);
    const auto muted = mutedInk(ink());
    searchRowCount = int(values.size());
    searchScroll = std::clamp(searchScroll, 0., searchScrollMaximum());

    if (values.isEmpty()) {
        const auto message =
            m_searchTag.isEmpty() ? m_music->sourceMessage(0) : QStringLiteral("此标签暂无匹配结果");
        const auto status = query.trimmed() == m_music->keyword ? message : QStringLiteral("正在检索音乐…");
        text(fit(status, 15, usable, "regular"), left + 12, viewport.top() + 30, 15, "regular", 0, muted);
        return;
    }

    const auto candidate = std::find_if(values.cbegin(), values.cend(),
                                        [](const Row &row) { return row.value["kind"] == "song"; });
    const auto firstHit = hits.size();
    save();
    clip(viewport.x(), viewport.y(), viewport.width(), viewport.height());
    const auto first = std::max(0, int(std::floor(searchScroll / ResultRowHeight)) - 1);
    const auto last = std::min(int(values.size()),
                               int(std::ceil((searchScroll + viewport.height()) / ResultRowHeight)) + 2);
    auto &artwork = prepareLibraryArtwork(values, 0, first, last);
    for (int index = first; index < last; ++index) {
        const auto rowY = viewport.top() + index * ResultRowHeight - searchScroll;
        const auto &row = values.at(index);
        const auto &item = row.value;
        const auto title = item["title"].toString();
        const bool song = item["kind"] == "song";
        if (candidate != values.cend() && candidate->index == row.index) {
            fill(left, rowY + 2, usable, ResultRowHeight - 5, searchTagFill(dark));
        }
        const auto coverX = left + 12;
        const auto coverY = rowY + (ResultRowHeight - LibraryCoverSize) / 2;
        const auto cover = artwork.image(item["cover"].toString());
        fill(coverX, coverY, LibraryCoverSize, LibraryCoverSize, searchTagFill(dark));
        if (cover.isEmpty()) {
            text(QStringLiteral("♪"), coverX + 17, coverY + 11, 17, "demibold", 0, muted);
        } else {
            op({"rounded-image", cover, coverX, coverY, LibraryCoverSize, LibraryCoverSize, 8});
        }
        const auto titleX = coverX + LibraryCoverColumn;
        const auto titleWidth = usable - (titleX - left) - (song ? 95 : 12);
        const auto detail = MusicData::searchSubtitle(item);
        searchTitle(title, query.trimmed(), titleX, rowY + (detail.isEmpty() ? 23 : 9), 18, titleWidth);
        if (!detail.isEmpty()) {
            const auto detailY = rowY + std::max(37., 11. + 18. * textScale());
            text(fit(detail, 12, titleWidth, "regular"), titleX, detailY, 12, "regular", 0, muted);
        }
        const auto suffix = QString::number(row.index);
        hit(left, rowY, usable - (song ? 80 : 0), ResultRowHeight, "music:result:0:" + suffix, title);
        if (song) {
            text(QStringLiteral("播放"), left + usable - 61, rowY + 24, 12, "demibold", 0, muted);
            hit(left + usable - 80, rowY, 80, ResultRowHeight, "music:search-play:0:" + suffix,
                "播放 " + title);
        }
    }
    restore();
    HudScroll::clipHits(hits, int(firstHit), viewport);

    const QRectF track(x + width - 31, viewport.top() + 8, 4, viewport.height() - 16);
    const auto rail =
        HudScroll::rail(track, searchRowCount * ResultRowHeight, viewport.height(), searchScroll, 30.);
    if (rail.visible) {
        fill(rail.thumb.x(), rail.thumb.y(), rail.thumb.width(), rail.thumb.height(), faintInk(ink(), 0.45));
    }
}

void NativeHud::spotlightFooter(double x, double y, double width) {
    if (searchRowCount == 0) {
        return;
    }
    const auto values = rows(0);
    const bool playable = std::any_of(values.cbegin(), values.cend(),
                                      [](const Row &row) { return row.value["kind"] == "song"; });
    const auto muted = mutedInk(ink());
    const auto notice = m_music->sourceMessage(0);
    text(fit(notice, 11, width - 360, "regular"), x + SearchInset, y + SearchFooterY, 11, "regular", 0,
         muted);
    if (playable) {
        const auto label = QStringLiteral("↵  播放第一首");
        const auto labelWidth = m_glyphs->width(label, 11 * textScale(), "regular");
        text(label, x + width - SearchInset - labelWidth, y + SearchFooterY, 11, "regular", 0, muted);
    }
}

double NativeHud::searchScrollMaximum() const {
    return HudScroll::maximum(searchRowCount * ResultRowHeight, ResultListBottom - SearchListTop);
}

void NativeHud::resetResultViews() {
    searchScroll = 0;
    searchRowCount = 0;
    m_searchAutoFillSize = -1;
    savedScroll = 0;
    savedRowCount = 0;
    m_savedAutoFillSize = -1;
}

void NativeHud::ensureSearchFilled() {
    if (modal != "search" || closing || query.trimmed() != m_music->keyword || m_music->searchLoading ||
        !m_music->searchHasMore(m_searchTag)) {
        return;
    }
    const auto count = int(rows(0).size());
    if (count <= m_searchAutoFillSize) {
        return;
    }
    m_searchAutoFillSize = count;
    if (count * ResultRowHeight < ResultListBottom - SearchListTop) {
        m_music->loadMoreSearch(m_searchTag);
    }
}
