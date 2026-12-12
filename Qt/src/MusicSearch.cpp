#include "MusicLibrary.h"
#include "MusicData.h"
#include "PlatformFeatures.h"
#include "ProviderRegistry.h"
#include <QDateTime>
#include <QJsonDocument>
#include <QTimer>
#include <algorithm>
#include <limits>

namespace {
constexpr int IndexPageSize = 40;
constexpr int IndexCacheDelayMs = 200;
constexpr int IndexRetryMs = 30000;
const QStringList OnlineKinds{"song", "album", "playlist", "artist"};

QString searchIdentity(const QJsonObject &item) {
    return item.value("provider").toString() + ":" + item.value("kind").toString() + ":" +
           item.value("id").toString();
}

bool matchesSearch(const QJsonObject &item, const QString &query) {
    return (item["title"].toString() + " " + item["artist"].toString() + " " + item["album"].toString())
        .contains(query, Qt::CaseInsensitive);
}

bool includesPage(const QString &tag, const QString &kind) {
    return tag.isEmpty() || tag == "online" || tag == kind;
}
}

void MusicLibrary::rememberSearch(const QString &query) {
    searchHistory.removeAll(query);
    searchHistory.prepend(query);
    while (searchHistory.size() > 12) {
        searchHistory.removeLast();
    }
    host->setPreference(
        "search-history",
        QString::fromUtf8(
            QJsonDocument(QJsonArray::fromStringList(searchHistory)).toJson(QJsonDocument::Compact)));
}

void MusicLibrary::searchAll(QString text, bool commit) {
    const auto &registry = ProviderRegistry::instance();
    if (!registry.contains(provider) ||
        (text.contains("://") && registry.capability(provider, "resolveLink", false))) {
        if (commit) {
            search(std::move(text));
        }
        return;
    }
    const auto query = text.trimmed();
    const bool online = !isLocal() && !isSiren() && registry.capability(provider, "search", false);
    if (!m_searchAll || keyword != query) {
        ++m_generation;
        m_searchAll = true;
        m_searchCommitted = false;
        m_pendingSirenSearch = false;
        searchLoading = false;
        m_searchPages.clear();
        m_searchOnlineMatches = {};
        keyword = query;
        searchKind = "all";
        searchCursor = 0;
        groupLane = -1;
        groupName.clear();
        groupIndices.clear();
        lists[0] = {};
        totals[0] = offsets[0] = rowMemory[0] = 0;
        hasMore[0] = false;
        m_searchQueryLimit = registry.maxQueryLength(provider);
        refreshSearchLibrary();
        mergeSearchResults();
    }
    if (!commit || query.isEmpty() || query.toUcs4().size() > m_searchQueryLimit) {
        changed();
        return;
    }
    if (isSiren() && hasMore[3] && lists[3].isEmpty()) {
        loadSirenCatalog();
    }
    if (m_searchCommitted) {
        if (searchCanRetry()) {
            loadSearchPages({}, true);
            return;
        }
        if (searchLoading || !m_searchOnlineMatches.isEmpty()) {
            return;
        }
    }

    m_searchCommitted = true;
    rememberSearch(query);
    if (online && (!host->offline || host->fixture)) {
        if (!m_searchOnlineApi) {
            m_searchOnlineApi = std::make_unique<MusicApi>(host);
        }
        m_searchOnlineApi->provider = provider;
        for (const auto &kind : OnlineKinds) {
            m_searchPages.insert(kind, {});
        }
        loadSearchPages({});
    } else {
        changed();
    }
}

void MusicLibrary::resumePendingSearch() {
    // 面板关闭时会取消输入防抖，重开时继续尚未提交的关键词。
    if (m_searchAll && !m_searchCommitted && !keyword.isEmpty()) {
        searchAll(keyword);
    }
}

void MusicLibrary::loadMoreSearch(const QString &tag) {
    if (m_searchAll) {
        loadSearchPages(tag);
    } else {
        loadMoreSource(0);
    }
}

bool MusicLibrary::searchHasMore(const QString &tag) const {
    if (!m_searchAll) {
        return hasMore[0];
    }
    for (auto it = m_searchPages.cbegin(); it != m_searchPages.cend(); ++it) {
        if ((it->loading || it->more) && includesPage(tag, it.key())) {
            return true;
        }
    }
    return false;
}

bool MusicLibrary::searchCanRetry() const {
    return m_searchAll && !searchLoading &&
           std::any_of(m_searchPages.cbegin(), m_searchPages.cend(),
                       [](const SearchPage &page) { return !page.error.isEmpty(); });
}

QString MusicLibrary::searchOnlineName() const {
    return m_searchAll && m_searchOnlineApi ? MusicApi::providerName(m_searchOnlineApi->provider) : QString();
}

void MusicLibrary::loadSearchPages(const QString &tag, bool retryFailed) {
    QStringList requests;
    for (const auto &kind : OnlineKinds) {
        auto page = m_searchPages.find(kind);
        if (page != m_searchPages.end() && !page->loading && includesPage(tag, kind) &&
            (retryFailed ? !page->error.isEmpty() : page->more)) {
            page->loading = true;
            page->error.clear();
            requests.append(kind);
        }
    }
    if (requests.isEmpty()) {
        return;
    }
    const auto token = m_generation;
    const auto alive = valid(token, &m_generation);
    const auto query = keyword;
    searchLoading = true;
    mergeSearchResults();
    changed();
    for (const auto &kind : requests) {
        if (!alive()) {
            return;
        }
        const int offset = m_searchPages.value(kind).offset;
        m_searchOnlineApi->call(
            "search", {query, kind, offset},
            [this, kind](MusicReply reply) {
                auto &state = m_searchPages[kind];
                state.loading = false;
                const auto page = reply.value.toObject();
                const auto count = page["rawCount"].toInt();
                state.more = reply.ok() && page["more"].toBool() && count > 0;
                state.offset += count;
                state.error = reply.error;
                if (reply.ok()) {
                    m_searchOnlineMatches = MusicData::unique(m_searchOnlineMatches, page["items"].toArray());
                }
                searchLoading = std::any_of(m_searchPages.cbegin(), m_searchPages.cend(),
                                            [](const SearchPage &state) { return state.loading; });
                mergeSearchResults();
                changed();
            },
            alive);
    }
}

void MusicLibrary::refreshSearchLibrary() {
    m_searchLibraryLanes = {lists[1], lists[2], lists[3], lists[4]};
    m_searchLibraryMatches = {};
    if (keyword.isEmpty() || keyword.toUcs4().size() > m_searchQueryLimit) {
        return;
    }
    QSet<QString> seen;
    const auto collect = [&](const QJsonObject &item) {
        if (item["id"].toString().isEmpty() || !matchesSearch(item, keyword)) {
            return;
        }
        const auto key = searchIdentity(item);
        if (!seen.contains(key)) {
            seen.insert(key);
            m_searchLibraryMatches.append(item);
        }
    };
    for (const auto &key : m_searchCollectionOrder) {
        const auto &collection = m_searchCollections.constFind(key).value();
        collect(collection.item);
        for (const auto &value : collection.songs) {
            collect(value.toObject());
        }
    }
    if constexpr (!PlatformFeatures::DesktopMusicSearch) {
        // 移动端使用已经载入的资料库曲目，不启动后台索引扫描。
        if (m_archiveAccountGeneration == m_accountGeneration) {
            for (const auto &key : m_archiveOrder) {
                const auto entry = m_archiveEntries.constFind(key);
                if (entry != m_archiveEntries.cend() && entry->loaded && entry->folder && entry->lane == 0) {
                    for (const auto &value : entry->folder->songs) {
                        collect(value.toObject());
                    }
                }
            }
        }
    }
    for (const auto &lane : m_searchLibraryLanes) {
        for (const auto &value : lane) {
            collect(value.toObject());
        }
    }
    if (isSiren()) {
        const auto artists = sirenArtistMatches(keyword);
        for (const auto &value : artists) {
            collect(value.toObject());
        }
    }
}

void MusicLibrary::mergeSearchResults() {
    QHash<QString, QJsonObject> results;
    QStringList order;
    const auto merge = [&](QJsonObject item, const QString &source) {
        if (item["provider"].toString(provider) != provider) {
            return;
        }
        const auto key = searchIdentity(item);
        auto match = results.find(key);
        if (match == results.end()) {
            order.append(key);
            item[source] = true;
            results.insert(key, item);
        } else {
            for (auto field = item.constBegin(); field != item.constEnd(); ++field) {
                const auto current = match->value(field.key());
                if (!match->contains(field.key()) || (current.isString() && current.toString().isEmpty())) {
                    match->insert(field.key(), field.value());
                }
            }
            match->insert(source, true);
        }
    };
    for (const auto &value : m_searchLibraryMatches) {
        merge(value.toObject(), "searchLibrary");
    }
    for (const auto &value : m_searchOnlineMatches) {
        merge(value.toObject(), "searchOnline");
    }
    QJsonArray merged;
    // Keep rows in place as index batches and the different online categories arrive.
    for (const auto &value : lists[0]) {
        const auto key = searchIdentity(value.toObject());
        if (results.contains(key)) {
            merged.append(results.take(key));
        }
    }
    for (const auto &key : order) {
        if (results.contains(key)) {
            merged.append(results.take(key));
        }
    }
    lists[0] = std::move(merged);
    totals[0] = lists[0].size();
    hasMore[0] = searchHasMore({});
    m_searchStatus.clear();
    if (keyword.toUcs4().size() > m_searchQueryLimit) {
        m_searchStatus = QStringLiteral("请输入 1–%1 字关键词").arg(m_searchQueryLimit);
    } else if (!lists[0].isEmpty()) {
        m_searchStatus = QStringLiteral("找到 %1 条结果").arg(totals[0]);
    } else if (!searchLoading) {
        for (const auto &kind : OnlineKinds) {
            const auto error = m_searchPages.value(kind).error;
            if (!error.isEmpty()) {
                m_searchStatus = QStringLiteral("在线检索失败：") + error;
                break;
            }
        }
    }
}

void MusicLibrary::resetSearchIndex() {
    ++m_searchIndexGeneration;
    if (m_searchIndexTimer) {
        m_searchIndexTimer->stop();
    }
    m_searchIndexBusy = false;
    m_searchIndexAccount.clear();
    m_searchIndexPlaylistsPending = m_searchIndexAlbumsPending = false;
    m_searchIndexAlbumOffset = 0;
    m_searchPlaylistRetryAt = m_searchAlbumRetryAt = 0;
    m_searchCollections.clear();
    m_searchCollectionOrder.clear();
    if (m_searchAll) {
        refreshSearchLibrary();
        mergeSearchResults();
    }
}

void MusicLibrary::syncSearchPlaylistScope() {
    const auto scope = accountKey() + ':' + QString::number(m_accountGeneration);
    if (scope != m_searchPlaylistScope) {
        m_searchPlaylistScope = scope;
        m_cachedSearchPlaylists.clear();
        m_cachedSongPlaylists.clear();
        ++m_searchPlaylistRevision;
    }
}

void MusicLibrary::cacheSearchPlaylist(const QJsonObject &item, const QJsonArray &ids, const QJsonArray &songs) {
    if (item["kind"] != "playlist" || item["virtual"].toBool() ||
        item["provider"].toString(provider) != provider || item["id"].toString().isEmpty()) {
        return;
    }
    syncSearchPlaylistScope();
    const auto key = archiveItemKey(item);
    QSet<QString> members;
    const auto &values = ids.isEmpty() ? songs : ids;
    for (const auto &value : values) {
        const auto id = value.isString() ? value.toString() : value.toObject()["id"].toString();
        if (!id.isEmpty()) {
            members.insert(id);
        }
    }
    auto &cached = m_cachedSearchPlaylists[key];
    if (cached.item == item && cached.songs == members) {
        return;
    }
    for (const auto &id : cached.songs) {
        if (!members.contains(id)) {
            m_cachedSongPlaylists.remove(id, key);
        }
    }
    for (const auto &id : members) {
        if (!cached.songs.contains(id)) {
            m_cachedSongPlaylists.insert(id, key);
        }
    }
    cached = {item, std::move(members)};
    ++m_searchPlaylistRevision;
}

void MusicLibrary::forgetSearchPlaylist(const QJsonObject &item) {
    const auto key = archiveItemKey(item);
    const auto cached = m_cachedSearchPlaylists.find(key);
    if (cached == m_cachedSearchPlaylists.end()) {
        return;
    }
    for (const auto &id : cached->songs) {
        m_cachedSongPlaylists.remove(id, key);
    }
    m_cachedSearchPlaylists.erase(cached);
    ++m_searchPlaylistRevision;
}

QList<QJsonObject> MusicLibrary::cachedSearchPlaylists(const QJsonObject &song) const {
    QList<QJsonObject> matches;
    if (song["kind"] != "song" || song["provider"].toString(provider) != provider) {
        return matches;
    }
    for (const auto &key : m_cachedSongPlaylists.values(song["id"].toString())) {
        matches.append(m_cachedSearchPlaylists.constFind(key)->item);
    }
    std::sort(matches.begin(), matches.end(), [](const QJsonObject &a, const QJsonObject &b) {
        const auto byTitle = QString::compare(a["title"].toString(), b["title"].toString(), Qt::CaseInsensitive);
        return byTitle == 0 ? a["id"].toString() < b["id"].toString() : byTitle < 0;
    });
    return matches;
}

void MusicLibrary::maintainSearchIndex() {
    syncSearchPlaylistScope();
    if constexpr (!PlatformFeatures::DesktopMusicSearch) {
        return;
    }
    const auto operations = ProviderRegistry::instance().descriptor(provider)["operations"].toObject();
    const bool playlists = operations["userPlaylists"].toBool();
    const bool albums = operations["likedAlbums"].toBool() &&
                        ProviderRegistry::instance().capability(provider, "likedAlbums", false);
    const auto account = (uid.isEmpty() || isLocal() || isSiren() || (!playlists && !albums) ||
                          (host->offline && !host->fixture))
                             ? QString()
                             : accountKey() + ":" + uid + ":" + QString::number(m_accountGeneration);
    if (account == m_searchIndexAccount) {
        return;
    }
    resetSearchIndex();
    if (account.isEmpty()) {
        return;
    }
    m_searchIndexAccount = account;
    m_searchIndexPlaylistsPending = playlists;
    m_searchIndexAlbumsPending = albums;
    scheduleSearchIndex(1500);
}

void MusicLibrary::scheduleSearchIndex(int delay) {
    if (!m_searchIndexTimer) {
        m_searchIndexTimer = new QTimer(this);
        m_searchIndexTimer->setSingleShot(true);
        connect(m_searchIndexTimer, &QTimer::timeout, this, &MusicLibrary::advanceSearchIndex);
    }
    m_searchIndexTimer->start(delay);
}

QJsonObject MusicLibrary::searchIndexProgress() const {
    const int total = m_searchCollections.size();
    const int done = int(std::count_if(m_searchCollections.cbegin(), m_searchCollections.cend(),
                                       [](const IndexedCollection &value) { return value.complete; }));
    const bool discovering = m_searchIndexPlaylistsPending || m_searchIndexAlbumsPending ||
                             sirenCatalogLoading || (isLocal() && local && local->busy) ||
                             (restoringAccount && m_searchIndexAccount.isEmpty());
    return {{"active", discovering || done < total},
            {"discovering", discovering},
            {"done", done},
            {"total", total}};
}

void MusicLibrary::addSearchCollections(const QJsonArray &items) {
    for (const auto &value : items) {
        const auto item = value.toObject();
        if (item["id"].toString().isEmpty()) {
            continue;
        }
        const auto key = searchIdentity(item);
        if (!m_searchCollections.contains(key)) {
            m_searchCollectionOrder.append(key);
            m_searchCollections.insert(key, {item});
        }
    }
}

void MusicLibrary::refreshSearchCollection(const QJsonObject &item, bool remove) {
    forgetSearchPlaylist(item);
    if (m_searchIndexAccount.isEmpty() || item["id"].toString().isEmpty()) {
        return;
    }
    const auto key = searchIdentity(item);
    if (remove) {
        m_searchCollections.remove(key);
        m_searchCollectionOrder.removeAll(key);
    } else {
        addSearchCollections({item});
        m_searchCollections[key] = {item, {}, {}, 0, false, true};
    }
    // Obsolete responses can no longer recreate the removed collection or publish old tracks.
    ++m_searchIndexGeneration;
    m_searchIndexBusy = false;
    scheduleSearchIndex();
    publishSearchIndex();
}

void MusicLibrary::publishSearchIndex() {
    if (m_searchAll) {
        refreshSearchLibrary();
        mergeSearchResults();
    }
    // An index batch only changes the search, even when a collection is open in the scene.
    publishChange(Change::ArchiveSelection);
}

void MusicLibrary::advanceSearchIndex() {
    if (m_searchIndexBusy || m_searchIndexAccount.isEmpty()) {
        return;
    }
    if (searchLoading || restoringAccount || personalLoading || directoryLoading || writeLoading ||
        accountLoading || m_archiveDetailRequest != 0) {
        scheduleSearchIndex();
        return;
    }

    QString operation;
    QJsonArray args;
    QString key;
    bool refresh = false;
    const auto now = QDateTime::currentMSecsSinceEpoch();
    qint64 nextRetry = std::numeric_limits<qint64>::max();
    if (m_searchIndexPlaylistsPending) {
        nextRetry = std::min(nextRetry, m_searchPlaylistRetryAt);
    }
    if (m_searchIndexAlbumsPending) {
        nextRetry = std::min(nextRetry, m_searchAlbumRetryAt);
    }
    if (m_searchIndexPlaylistsPending && m_searchPlaylistRetryAt <= now) {
        operation = "userPlaylists";
        args = {uid};
        refresh = m_searchPlaylistRetryAt != 0;
    } else if (m_searchIndexAlbumsPending && m_searchAlbumRetryAt <= now) {
        operation = "likedAlbums";
        args = {m_searchIndexAlbumOffset};
        refresh = m_searchAlbumRetryAt != 0;
    } else {
        for (const auto &id : m_searchCollectionOrder) {
            const auto &entry = m_searchCollections.constFind(id).value();
            if (entry.complete) {
                continue;
            }
            if (entry.retryAt <= now) {
                key = id;
                break;
            }
            nextRetry = std::min(nextRetry, entry.retryAt);
        }
        if (key.isEmpty()) {
            if (nextRetry != std::numeric_limits<qint64>::max()) {
                scheduleSearchIndex(int(std::clamp<qint64>(nextRetry - now, IndexDelayMs, IndexRetryMs)));
            }
            return;
        }
        const auto &entry = m_searchCollections.constFind(key).value();
        refresh = entry.refresh || entry.retryAt != 0;
        if (entry.ids.isEmpty()) {
            operation = "detail";
            auto item = entry.item;
            if (item["kind"] == "playlist") {
                item["archiveTrackLimit"] = SearchIndexPlaylistPage;
            }
            args = {item};
        } else {
            operation = "songs";
            args = {QJsonValue(MusicData::slice(entry.ids, entry.cursor, IndexPageSize))};
        }
    }

    m_searchIndexBusy = true;
    const auto alive = valid(m_searchIndexGeneration, &m_searchIndexGeneration);
    api.call(
        operation, args,
        [this, operation, key, args](MusicReply reply) {
            m_searchIndexBusy = false;
            bool success = reply.ok();
            if (success && key.isEmpty()) {
                const auto page = reply.value.toObject();
                addSearchCollections(page["items"].toArray());
                const int count = page["rawCount"].toInt();
                const bool more = page["more"].toBool();
                success = page["items"].isArray() && !page["incomplete"].toBool() &&
                          (!more || (operation == "likedAlbums" && count > 0));
                if (success && operation == "userPlaylists") {
                    m_searchIndexPlaylistsPending = false;
                } else if (success) {
                    m_searchIndexAlbumOffset += count;
                    m_searchIndexAlbumsPending = more;
                }
            } else if (success) {
                auto &entry = m_searchCollections[key];
                if (operation == "detail") {
                    const auto detail = reply.value.toArray();
                    const auto item = detail.at(0).toObject();
                    const auto songs = detail.at(1).toArray();
                    const auto ids = detail.at(2).toArray();
                    const auto expected = item["trackCount"].toInt(entry.item["trackCount"].toInt());
                    success = item["id"] == entry.item["id"] && detail.at(1).isArray() &&
                              (songs.size() >= expected || !ids.isEmpty());
                    if (success) {
                        entry.item = item;
                        entry.songs = songs;
                        entry.ids = ids;
                        entry.cursor = MusicData::cursor(songs, ids);
                        cacheSearchPlaylist(item, ids, songs);
                    }
                } else {
                    success = reply.value.isArray();
                    if (success) {
                        entry.songs = MusicData::unique(entry.songs, reply.value.toArray());
                        entry.cursor += int(args.at(0).toArray().size());
                    }
                }
                entry.complete = success && entry.cursor >= entry.ids.size();
            }

            const auto retryAfter = reply.failure["retryAfterMs"].toInt();
            const bool limited =
                reply.failure["code"].toInt() == 429 || reply.failure["upstreamHttpStatus"].toInt() == 429;
            if (!success) {
                const auto retryAt = QDateTime::currentMSecsSinceEpoch() + std::max(IndexRetryMs, retryAfter);
                if (operation == "userPlaylists") {
                    m_searchPlaylistRetryAt = retryAt;
                } else if (operation == "likedAlbums") {
                    m_searchAlbumRetryAt = retryAt;
                } else {
                    m_searchCollections[key].retryAt = retryAt;
                }
            }
            const int nextDelay = success && reply.fromCache ? IndexCacheDelayMs : IndexDelayMs;
            scheduleSearchIndex(limited || retryAfter > 0 ? std::max(IndexRetryMs, retryAfter) : nextDelay);
            publishSearchIndex();
        },
        alive, refresh, MusicApi::Cache::SearchIndex);
}
