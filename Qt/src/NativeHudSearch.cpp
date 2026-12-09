#include "NativeHud.h"
#include "MusicData.h"
#include "DiscoverArtwork.h"
#include <QUrl>
#include <algorithm>
#include <cmath>

namespace {
constexpr double SearchInset = 53;
constexpr double SpotlightHeaderHeight = 88.;
constexpr double SpotlightMaxHeight = 682.;
constexpr double SpotlightInset = 22.;
constexpr double SpotlightRadius = 23.;
#ifdef Q_OS_WIN
constexpr double SpotlightFrostedOpacity = .70;
#else
constexpr double SpotlightFrostedOpacity = .80;
#endif
constexpr double SpotlightBodyGap = 8.;
constexpr double SpotlightTagBand = 44.;
constexpr double SpotlightBottomInset = 12.;

double spotlightPanelWidth(double stageWidth) {
    return std::max(0., std::min(890., stageWidth - 44.));
}

QString spotlightRoundedPath(const QRectF &rect, double radius) {
    const auto l = rect.left();
    const auto r = rect.right();
    const auto t = rect.top();
    const auto b = rect.bottom();
    return QStringLiteral("M %1 %2 H %3 Q %4 %2 %4 %5 V %6 Q %4 %7 %3 %7 "
                          "H %1 Q %8 %7 %8 %6 V %5 Q %8 %2 %1 %2 Z")
        .arg(l + radius).arg(t).arg(r - radius).arg(r)
        .arg(t + radius).arg(b - radius).arg(b).arg(l);
}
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

/** 先截断标题，再标记可见的关键词并返回排版宽度。 */
double NativeHud::searchTitle(const QString &title, const QString &query, double x, double y, double size,
                              double width, const QString &weight, const QJsonArray &underline) {
    const auto shown = fit(title, size, width, weight);
    text(shown, x, y, size, weight);
    const auto index = query.isEmpty() ? -1 : shown.indexOf(query, 0, Qt::CaseInsensitive);
    if (index >= 0) {
        const auto prefixWidth = m_glyphs->width(shown.left(index), size, weight);
        const auto matchWidth = m_glyphs->width(shown.mid(index, query.size()), size, weight);
        if (matchWidth > 0) {
            const auto color = underline.isEmpty() ? glassAccent(accent()) : underline;
            fill(x + prefixWidth, y + size * textScale() + 1, matchWidth, 2, color);
        }
    }
    return m_glyphs->width(shown, size, weight);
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
    const auto trimmed = query.trimmed();
    if (trimmed.isEmpty() || trimmed != m_music->keyword || m_music->lists[0].isEmpty()) {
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

bool NativeHud::spotlightSearchOpen() const {
    return PlatformFeatures::DesktopMusicSearch && modal == "search" && !isPlaylistSearchScoped();
}

void NativeHud::selectSearchTag(QString id) {
    m_pendingSearchPlay.reset();
    m_page.reset();
    m_searchTag = id == "all" ? QString() : std::move(id);
    listOffset = 0;
    resetResultViews();
    ensureSearchFilled();
}

void NativeHud::cycleSearchTag(bool backwards) {
    const auto tags = searchTags();
    if (tags.isEmpty()) {
        return;
    }
    const auto current = m_searchTag.isEmpty() ? QStringLiteral("all") : m_searchTag;
    int selected = 0;
    for (int index = 0; index < tags.size(); ++index) {
        if (tags.at(index).toObject()["id"] == current) {
            selected = index;
            break;
        }
    }
    const auto next = (selected + (backwards ? -1 : 1) + tags.size()) % tags.size();
    selectSearchTag(tags.at(next).toObject()["id"].toString());
}

QRectF NativeHud::spotlightBounds(double stageWidth) const {
    const auto panelWidth = spotlightPanelWidth(stageWidth);
    const auto height = m_spotlightReveal ? m_spotlightReveal->sample(lastTime)[0] : m_spotlightLayout.height;
    return {(stageWidth - panelWidth) / 2., 176., panelWidth,
            std::clamp(height, SpotlightHeaderHeight, SpotlightMaxHeight)};
}

QRectF NativeHud::spotlightInput(const QRectF &bounds) const {
    return {bounds.x() + 62., bounds.y() + 15., std::max(0., bounds.width() - 126.), 58.};
}

QRectF NativeHud::searchViewport(const QRectF &bounds) const {
    if (!spotlightSearchOpen()) {
        return {bounds.x() + SearchInset, bounds.y() + ResultListTop, bounds.width() - SearchInset * 2.,
                ResultListBottom - ResultListTop};
    }
    return {bounds.x() + SpotlightInset, bounds.y() + m_spotlightLayout.resultsTop,
            std::max(0., bounds.width() - SpotlightInset * 2.),
            std::max(0., bounds.height() - m_spotlightLayout.resultsTop - SpotlightBottomInset)};
}

NativeHud::GlassBackend NativeHud::spotlightGlassBackend() const {
    if (glassBackend == GlassBackend::Apple) {
        return GlassBackend::Apple;
    }
#ifdef Q_OS_WIN
    return GlassBackend::Frosted;
#else
    return frame["glassCase"].toBool() ? GlassBackend::Frosted : GlassBackend::None;
#endif
}

void NativeHud::updateSpotlightLayout(double stageWidth, double time) {
    SpotlightLayout layout;
    if (!query.trimmed().isEmpty()) {
        layout.progress = m_music->searchIndexProgress();
        layout.retryOnline = query.trimmed() == m_music->keyword && m_music->searchCanRetry();
        layout.tags = searchTags();
        double top = SpotlightHeaderHeight + SpotlightBodyGap;
        if (layout.progress["active"].toBool()) {
            top += 30.;
        }
        if (layout.retryOnline) {
            top += 30.;
        }
        const auto available = std::max(1., spotlightPanelWidth(stageWidth) - SpotlightInset * 2.);
        double x = 0.;
        for (const auto &value : layout.tags) {
            const auto label = value.toObject()["label"].toString();
            const auto tagWidth = std::min(available, m_glyphs->width(label, 13 * textScale(), "demibold") + 22.);
            if (x > 0. && x + tagWidth > available) {
                x = 0.;
                top += 38.;
            }
            layout.tagAreas.append({SpotlightInset + x, top, tagWidth, 32.});
            x += tagWidth + 7.;
        }
        if (!layout.tagAreas.isEmpty()) {
            top += SpotlightTagBand;
        }
        layout.resultsTop = top;
        const auto count = rows(0).size();
        const auto resultHeight = count == 0 ? 54. : double(count) * ResultRowHeight;
        layout.height = std::min(SpotlightMaxHeight, top + resultHeight + SpotlightBottomInset);
    }
    if (reduced) {
        m_spotlightReveal.reset();
    } else if (layout.height != m_spotlightLayout.height) {
        const auto from = spotlightBounds(stageWidth).height();
        m_spotlightReveal.emplace(from, layout.height, 0., time, .30);
    } else if (m_spotlightReveal && time >= m_spotlightReveal->start + m_spotlightReveal->duration) {
        m_spotlightReveal.reset();
    }
    m_spotlightLayout = std::move(layout);
}

void NativeHud::drawSpotlight(double width) {
    const auto bounds = spotlightBounds(width);
    const auto backend = spotlightGlassBackend();
    const bool native = backend == GlassBackend::Apple;
    const auto surface = bounds.translated(0., motion.offset);
    save();
    alpha(motion.opacity);
    paintModalScrim(width);
    if (backend == GlassBackend::Frosted) {
        paintFrostedPanel(surface, SpotlightRadius, SpotlightFrostedOpacity);
        m_frostedPagePainted = true;
    } else if (!native) {
        const auto color = dark ? QJsonArray{.126, .143, .134, 1.} : QJsonArray{.946, .948, .919, 1.};
        op({"fill-path", spotlightRoundedPath(surface, SpotlightRadius), color});
    }
    restore();

    QJsonArray underlay;
    if (native) {
        underlay.swap(commands);
    }
    hits = {};
    save();
    if (!native) {
        alpha(motion.opacity);
    }
    translate(0., motion.offset);
    spotlightToolbar(bounds);
    const auto viewport = searchViewport(bounds);
    if (!query.trimmed().isEmpty() && !viewport.isEmpty()) {
        spotlightResultList(viewport);
    } else {
        searchRowCount = 0;
    }
    restore();
    if (native) {
        movePageToGlass(surface, std::move(underlay));
        glassPageSurface.cornerRadius = SpotlightRadius;
        glassPageSurface.opacity = motion.opacity;
    }
}

void NativeHud::spotlightToolbar(const QRectF &bounds) {
    const auto input = spotlightInput(bounds);
    const auto muted = mutedInk(ink());
    const auto inset = glassInsetFill();
    const QRectF bar(bounds.x() + 13., input.y(), bounds.width() - 26., input.height());
    op({"fill-path", spotlightRoundedPath(bar, 16.), searchTagFill(dark)});
    if (spotlightGlassBackend() == GlassBackend::Apple && !inset.isEmpty()) {
        fill(input.x(), input.y(), input.width(), input.height(), inset);
    }
    save();
    translate(bounds.x() + 25., input.y() + 17.);
    op({"path", "M 21 21 L 15 15 M 17 10 Q 17 17 10 17 Q 3 17 3 10 Q 3 3 10 3 Q 17 3 17 10 Z", 2.4, muted});
    restore();
    const auto closeX = bounds.right() - 46.;
    const auto closeY = input.center().y() - 10.;
    save();
    translate(closeX, closeY);
    op({"path", "M 4 4 L 16 16 M 4 16 L 16 4", 1.55, muted});
    restore();
    hit(closeX - 10., closeY - 11., 40., 42., "close-modal", QStringLiteral("关闭搜索"));

    const auto visibleHeight = bounds.height() - SpotlightHeaderHeight;
    if (query.trimmed().isEmpty() || visibleHeight <= 0.) {
        return;
    }
    const auto left = bounds.x() + SpotlightInset;
    const auto usable = bounds.width() - SpotlightInset * 2.;
    const QRectF body(left, bounds.y() + SpotlightHeaderHeight - 2., usable, visibleHeight + 2.);
    const auto firstHit = hits.size();
    save();
    clip(body.x(), body.y(), body.width(), body.height());
    rule(left, body.y(), usable, 0.15);
    const auto &progress = m_spotlightLayout.progress;
    if (progress["active"].toBool()) {
        const auto top = body.y() + 11.;
        text(QStringLiteral("正在索引"), left, top, 12, "regular", 0, muted);
        const auto trackX = left + 76.;
        const auto trackWidth = std::max(0., usable - 150.);
        fill(trackX, top + 8., trackWidth, 4., faintInk(ink(), .12));
        const int total = progress["total"].toInt();
        const int done = progress["done"].toInt();
        const bool determinate = !progress["discovering"].toBool() && total > 0;
        const double fraction = determinate ? double(done) / total : .12;
        fill(trackX, top + 8., trackWidth * fraction, 4., glassAccent(accent()));
        if (determinate) {
            text(QStringLiteral("%1 / %2").arg(done).arg(total), trackX + trackWidth + 12., top, 12,
                 "regular", 0, muted);
        }
    }
    if (m_spotlightLayout.retryOnline) {
        const auto top = body.y() + 7. + (progress["active"].toBool() ? 30. : 0.);
        button(QStringLiteral("重试在线检索"), left, top, std::min(usable, 128.), 26., "music:search-retry",
               12);
    }
    for (int index = 0; index < m_spotlightLayout.tags.size(); ++index) {
        const auto tag = m_spotlightLayout.tags.at(index).toObject();
        const auto id = tag["id"].toString();
        const auto label = tag["label"].toString();
        const bool active = m_searchTag.isEmpty() ? id == "all" : m_searchTag == id;
        const auto area = m_spotlightLayout.tagAreas.at(index).translated(bounds.topLeft());
        const auto color = active ? faintInk(glassAccent(accent()), .24) : searchTagFill(dark);
        op({"fill-path", spotlightRoundedPath(area, 9.), color});
        text(fit(label, 13, area.width() - 22., "demibold"), area.x() + 11.,
             area.y() + (area.height() - 13 * textScale()) / 2. - 1., 13, "demibold", 0,
             active ? ink() : muted);
        hit(area.x(), area.y(), area.width(), area.height(), "music:search-tag:" + id, label);
    }
    restore();
    HudScroll::clipHits(hits, int(firstHit), body);
}

void NativeHud::spotlightResultList(const QRectF &viewport) {
    const auto values = rows(0);
    const auto muted = mutedInk(ink());
    searchRowCount = int(values.size());
    searchScroll = std::clamp(searchScroll, 0., searchScrollMaximum());
    const auto firstHit = hits.size();
    save();
    clip(viewport.x(), viewport.y(), viewport.width(), viewport.height());
    if (values.isEmpty()) {
        const auto message =
            m_searchTag.isEmpty() ? m_music->sourceMessage(0) : QStringLiteral("此标签暂无匹配结果");
        const auto status = query.trimmed() == m_music->keyword ? message : QStringLiteral("正在检索音乐…");
        text(fit(status, 15, viewport.width() - 24., "regular"), viewport.x() + 12.,
             viewport.top() + 15., 15, "regular", 0, muted);
        restore();
        return;
    }

    const auto candidate = std::find_if(values.cbegin(), values.cend(),
                                        [](const Row &row) { return row.value["kind"] == "song"; });
    const auto first = std::max(0, int(std::floor(searchScroll / ResultRowHeight)));
    const auto last = std::min(int(values.size()),
                               int(std::ceil((searchScroll + viewport.height()) / ResultRowHeight)) + 1);
    auto &artwork = prepareLibraryArtwork(values, 0, first, last);
    for (int index = first; index < last; ++index) {
        const auto rowY = viewport.top() + index * ResultRowHeight - searchScroll;
        const auto &row = values.at(index);
        const auto &item = row.value;
        const auto title = item["title"].toString();
        const bool song = item["kind"] == "song";
        const bool selected = candidate != values.cend() && candidate->index == row.index;
        const auto usable = viewport.width() - 7.;
        const auto left = viewport.x();
        if (selected) {
            const QRectF highlighted(left, rowY + 2., usable, ResultRowHeight - 5.);
            op({"fill-path", spotlightRoundedPath(highlighted, 14.), faintInk(ink(), .16)});
        }
        const auto coverX = left + 12.;
        const auto coverY = rowY + (ResultRowHeight - LibraryCoverSize) / 2.;
        const auto cover = artwork.image(item["cover"].toString());
        if (cover.isEmpty()) {
            op({"fill-path", spotlightRoundedPath({coverX, coverY, LibraryCoverSize, LibraryCoverSize}, 8.),
                searchTagFill(dark)});
            text(QStringLiteral("♪"), coverX + 17., coverY + 11., 17, "demibold", 0, muted);
        } else {
            op({"rounded-image", cover, coverX, coverY, LibraryCoverSize, LibraryCoverSize, 8});
        }
        const auto actionWidth = selected ? 92. : song ? 64. : 0.;
        const auto titleX = coverX + LibraryCoverColumn;
        const auto titleWidth = usable - (titleX - left) - actionWidth - 10.;
        const auto detail = MusicData::searchSubtitle(item);
        searchTitle(title, query.trimmed(), titleX, rowY + (detail.isEmpty() ? 23. : 9.), 18., titleWidth);
        if (!detail.isEmpty()) {
            const auto detailY = rowY + std::max(37., 11. + 18. * textScale());
            text(fit(detail, 12., titleWidth, "regular"), titleX, detailY, 12., "regular", 0, muted);
        }
        const auto suffix = QString::number(row.index);
        const auto actionX = left + usable - actionWidth;
        hit(left, rowY, usable - actionWidth, ResultRowHeight, "music:result:0:" + suffix, title);
        if (song) {
            text(QStringLiteral("播放"), actionX + 12., rowY + 26., 12., "demibold", 0., muted);
            if (selected) {
                const QRectF keycap(left + usable - 37., rowY + 24., 24., 24.);
                op({"fill-path", spotlightRoundedPath(keycap, 6.), faintInk(ink(), .18)});
                text(QStringLiteral("↵"), keycap.x() + 6., keycap.y() + 3., 12., "demibold");
            }
            hit(actionX, rowY, actionWidth, ResultRowHeight, "music:search-play:0:" + suffix, "播放 " + title);
        }
    }
    restore();
    HudScroll::clipHits(hits, int(firstHit), viewport);
    const QRectF track(viewport.right() - 3., viewport.top() + 4., 3., std::max(0., viewport.height() - 8.));
    const auto rail =
        HudScroll::rail(track, searchRowCount * ResultRowHeight, viewport.height(), searchScroll, 30.);
    if (rail.visible) {
        fill(rail.thumb.x(), rail.thumb.y(), rail.thumb.width(), rail.thumb.height(), faintInk(ink(), .45));
    }
}
double NativeHud::searchScrollMaximum() const {
    return HudScroll::maximum(searchRowCount * ResultRowHeight, searchViewport(modalBounds(width)).height());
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
    const auto resultsTop = std::max(m_spotlightLayout.resultsTop,
                                     SpotlightHeaderHeight + SpotlightBodyGap + SpotlightTagBand);
    const auto height = spotlightSearchOpen() ? SpotlightMaxHeight - resultsTop - SpotlightBottomInset
                                              : ResultListBottom - ResultListTop;
    if (count * ResultRowHeight < height) {
        m_music->loadMoreSearch(m_searchTag);
    }
}
