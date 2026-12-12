#include "MusicLibrary.h"
#include "MusicData.h"
#include "PlaybackQueue.h"
#include "ProviderRegistry.h"
#include <QDateTime>
#include <QElapsedTimer>
#include <QTimer>
#include <algorithm>
#include <cstdlib>
#include <utility>

namespace {
const QString DiscoverKey = QStringLiteral("archive:discover");
const QString SearchKey = QStringLiteral("archive:search");
const QString PlaybackQueueKey = QStringLiteral("playback:queue");
const QString LikedArchiveKey = QStringLiteral("archive:source:1");
const QString AlbumKey = QStringLiteral("archive:album");
const QStringList TemporaryColumns{DiscoverKey, SearchKey, PlaybackQueueKey, AlbumKey};
constexpr int TemporaryColumnGap = 2;
constexpr int ArchiveOverviewDwellMs = 300;
constexpr int ArchiveFirstPlaylistPage = 48;
constexpr int ArchivePlaylistPageLookahead = 12;

bool traceArchiveLoad() {
    static const bool enabled = qEnvironmentVariableIntValue("RHINE_ARCHIVE_LOAD_TRACE") == 1;
    return enabled;
}

int cyclicIndex(qint64 index, int count) {
    return int((index % count + count) % count);
}

bool collectionItem(const QJsonObject &item) {
    const auto kind = item["kind"].toString();
    return kind == "album" || kind == "playlist" || kind == "folder";
}

bool archiveGatewayFailure(const QJsonObject &failure) {
    return failure["code"].toInt() == 502 || failure["upstreamHttpStatus"].toInt() == 502 ||
           failure["upstreamCode"].toInt() == 502 ||
           failure["errorKey"] == "network.connection-reset" ||
           failure["errorKey"] == "network.interrupted" ||
           failure["upstreamErrorKey"] == "network.connection-reset";
}

bool retryableArchiveFailure(const MusicReply &reply) {
    const int code = reply.failure["code"].toInt();
    if (reply.failure["authExpired"].toBool() || code == 401 || code == 403 || code == 404) {
        return false;
    }
    return archiveGatewayFailure(reply.failure) || archiveGatewayFailure(reply.failure["lastFailure"].toObject()) ||
           archiveGatewayFailure(reply.failure["primaryFailure"].toObject()) ||
           reply.error.contains(QStringLiteral("ECONNRESET"), Qt::CaseInsensitive);
}

QJsonArray songIds(const QJsonArray &songs) {
    QJsonArray ids;
    for (const auto &value : songs) {
        ids.append(value.toObject()["id"]);
    }
    return ids;
}

int archiveTrackPosition(const QJsonArray &songs, const QJsonObject &song) {
    const auto identity = PlaybackQueue::identity(song);
    const auto track = std::find_if(songs.cbegin(), songs.cend(), [&identity](const auto &entry) {
        return PlaybackQueue::identity(entry.toObject()) == identity;
    });
    return track == songs.cend() ? -1 : int(track - songs.cbegin());
}
}

void MusicLibrary::restoreArchivePlaybackSelection() {
    // 首次播放快照只恢复状态，不触发普通切歌通知。
    auto song = player.current;
    if (song.isEmpty() && !player.queue.isEmpty()) {
        song = player.queue.at(std::max(0, player.queue.index()));
    }
    if (!selectArchiveSongForDetail(song) && song.isEmpty()) {
        selectArchivePlaybackFallback(song);
    }
}

QString MusicLibrary::archiveItemKey(const QJsonObject &item) const {
    const auto id = item["id"].toString();
    if (id.isEmpty()) {
        return {};
    }
    return item["provider"].toString(provider) + ':' + item["kind"].toString() + ':' + id;
}

bool MusicLibrary::isArchivePlaybackFolder(const std::shared_ptr<MusicDirectory> &folder) const {
    if (!folder || !m_archivePlaybackFolder) {
        return false;
    }
    if (folder == m_archivePlaybackFolder) {
        return true;
    }
    const auto key = archiveItemKey(folder->item);
    return !key.isEmpty() && !folder->item["virtual"].toBool() &&
           !m_archivePlaybackFolder->item["virtual"].toBool() && key == archiveItemKey(m_archivePlaybackFolder->item);
}

QString MusicLibrary::archivePlaybackKey() const {
    const auto entry = m_archiveEntries.constFind(m_archivePlaybackKey);
    return entry != m_archiveEntries.cend() && isArchivePlaybackFolder(entry->folder) ? m_archivePlaybackKey
                                                                                     : QString{};
}

bool MusicLibrary::archiveSelectionIsPlaybackSource() const {
    return !player.current.isEmpty() && isArchivePlaybackFolder(directory);
}

bool MusicLibrary::archiveCanReturnToPlaybackSource() const {
    return m_archivePlaybackFolder && !player.current.isEmpty() && !archiveSelectionIsPlaybackSource();
}

void MusicLibrary::rememberArchivePlaybackSource(const std::shared_ptr<MusicDirectory> &folder) {
    m_archivePlaybackFolder = folder;
    m_archivePlaybackKey.clear();
    if (!folder) {
        return;
    }
    if (archiveViewing() && directory == folder) {
        m_archivePlaybackKey = m_archiveKey;
        return;
    }
    const auto key = archiveItemKey(folder->item);
    m_archivePlaybackKey = m_archiveOrder.contains(key) ? key : DiscoverKey;
}

bool MusicLibrary::archiveReturnToPlaybackSource() {
    if (!archiveCanReturnToPlaybackSource()) {
        return false;
    }
    if (!m_archiveOrder.contains(m_archivePlaybackKey) && !TemporaryColumns.contains(m_archivePlaybackKey)) {
        m_archivePlaybackKey = DiscoverKey;
    }
    const auto key = m_archivePlaybackKey;
    const auto entry = m_archiveEntries.constFind(key);
    if (entry == m_archiveEntries.cend() || !isArchivePlaybackFolder(entry->folder)) {
        const auto &folder = m_archivePlaybackFolder;
        m_archiveEntries[key] = ArchiveEntry{folder->item, folder, 0, true};
    }
    activateArchiveColumn(key);
    const auto songs = directory->orderedSongs();
    const auto playing = PlaybackQueue::identity(player.current);
    const auto found = std::find_if(songs.cbegin(), songs.cend(), [&playing](const auto &value) {
        return PlaybackQueue::identity(value.toObject()) == playing;
    });
    if (found != songs.cend()) {
        archiveSelectTrack(int(found - songs.cbegin()), false);
    }
    return true;
}

bool MusicLibrary::archiveViewing() const {
    if (!m_archiveInitialized) {
        return false;
    }
    const auto entry = m_archiveEntries.constFind(m_archiveKey);
    return entry == m_archiveEntries.cend() ? !directory : directory == entry->folder;
}

QVector<MusicLibrary::ArchiveColumn> MusicLibrary::archiveColumns() const {
    QVector<ArchiveColumn> result;
    result.reserve(m_archiveOrder.size() + TemporaryColumns.size());
    const auto append = [&](const QString &key, int position) {
        const auto entry = m_archiveEntries.constFind(key);
        if (entry != m_archiveEntries.cend()) {
            const auto &folder = entry->folder;
            const auto &item = folder ? folder->item : entry->item;
            auto subtitle = item["artist"].toString();
            const auto count = item["trackCount"].toInt();
            if (subtitle.isEmpty() && count > 0) {
                subtitle = QStringLiteral("%1 首").arg(count);
            }
            int total = item["trackCount"].toInt(-1);
            if (total < 0 && folder && entry->loaded && (entry->lane <= 0 || !hasMore[entry->lane])) {
                total = int(std::max(folder->ids.size(), folder->songs.size()));
            }
            const bool searchSnapshot = key == SearchKey && item["virtual"].toBool();
            result.append(ArchiveColumn{key, item["title"].toString(),
                                        searchSnapshot ? QStringLiteral("search") : item["kind"].toString(),
                                        subtitle, position, folder ? folder->index : 0,
                                        folder ? folder->orderedSongs() : QJsonArray{},
                                        (!entry->loaded && entry->loading) ||
                                            (directoryLoading && key == m_archiveKey),
                                        total, archiveItemKey(item)});
        }
    };
    for (int i = 0; i < m_archiveOrder.size(); ++i) {
        append(m_archiveOrder[i], i);
    }
    const int temporaryStart = int(m_archiveOrder.size()) + TemporaryColumnGap;
    for (int i = 0; i < TemporaryColumns.size(); ++i) {
        append(TemporaryColumns.at(i), temporaryStart + i);
    }
    return result;
}

int MusicLibrary::archiveColumnPosition() const {
    const auto temporaryIndex = TemporaryColumns.indexOf(m_archiveKey);
    if (temporaryIndex >= 0) {
        return int(m_archiveOrder.size() + TemporaryColumnGap + temporaryIndex);
    }
    return std::max(0, int(m_archiveOrder.indexOf(m_archiveKey)));
}

int MusicLibrary::archiveColumnStepOffset(bool forward) const {
    const auto order = archiveColumnOrder();
    const int count = int(order.size());
    const int current = int(order.indexOf(m_archiveKey));
    if (count < 2 || current < 0) {
        return 0;
    }
    const int regularCount = int(m_archiveOrder.size());
    const auto position = [&](int index) {
        return index < regularCount
                   ? index
                   : regularCount + TemporaryColumnGap + int(TemporaryColumns.indexOf(order.at(index)));
    };
    const int target = current + (forward ? 1 : -1);
    const int wrapped = cyclicIndex(target, count);
    const int period = position(count - 1) - position(0) + 1;
    return position(current) - position(wrapped) - ((target - wrapped) / count) * period;
}

int MusicLibrary::archiveTrackIndex() const {
    const auto entry = m_archiveEntries.constFind(m_archiveKey);
    return entry != m_archiveEntries.cend() && entry->folder ? entry->folder->index : 0;
}

int MusicLibrary::archiveSourceLane() const {
    const auto entry = m_archiveEntries.constFind(m_archiveKey);
    return entry == m_archiveEntries.cend() ? selectedLane : entry->sourceLane;
}

QString MusicLibrary::archiveKeyAtPosition(int position) const {
    if (position >= 0 && position < m_archiveOrder.size()) {
        return m_archiveOrder.at(position);
    }
    const auto key = TemporaryColumns.value(position - m_archiveOrder.size() - TemporaryColumnGap);
    return m_archiveEntries.contains(key) ? key : QString{};
}

QStringList MusicLibrary::archiveColumnOrder() const {
    QStringList order = m_archiveOrder;
    for (const auto &key : TemporaryColumns) {
        if (m_archiveEntries.contains(key)) {
            order.append(key);
        }
    }
    return order;
}

void MusicLibrary::prefetchArchiveOverview(std::optional<int> position) {
    const auto key = position && archiveViewing() ? archiveKeyAtPosition(*position) : QString{};
    if (key == m_archiveOverviewKey) {
        return;
    }
    m_archiveOverviewKey = key;
    m_archiveRevalidationKey.clear();
    if (key.isEmpty()) {
        if (m_archiveOverviewTimer) {
            m_archiveOverviewTimer->stop();
        }
        scheduleArchiveRevalidation();
        return;
    }
    startArchiveDwell();
}

void MusicLibrary::preloadPluginArchive() {
    m_startupArchiveAccount = m_accountGeneration;
    m_startupArchiveTracksReady.reset();
    m_startupArchiveKey.clear();
    scheduleArchiveRefresh();
}

MusicLibrary::PluginArchivePreload MusicLibrary::pluginArchivePreloadStage() const {
    if (m_startupArchiveAccount != m_accountGeneration) {
        return PluginArchivePreload::Deferred;
    }
    if (!m_loginPlaylistCatalogReady.has_value()) {
        return PluginArchivePreload::Catalog;
    }
    if (!*m_loginPlaylistCatalogReady) {
        return PluginArchivePreload::Deferred;
    }
    if (!m_startupArchiveTracksReady.has_value()) {
        return PluginArchivePreload::Tracks;
    }
    return *m_startupArchiveTracksReady ? PluginArchivePreload::Ready : PluginArchivePreload::Deferred;
}

void MusicLibrary::finishPluginArchivePreload() {
    m_startupArchiveAccount.reset();
    m_startupArchiveKey.clear();
}

void MusicLibrary::startArchiveDwell() {
    if (!m_archiveOverviewTimer) {
        m_archiveOverviewTimer = new QTimer(this);
        m_archiveOverviewTimer->setSingleShot(true);
        m_archiveOverviewTimer->setTimerType(Qt::PreciseTimer);
        connect(m_archiveOverviewTimer, &QTimer::timeout, this, &MusicLibrary::scheduleArchiveRefresh);
    }
    // 预览或确认的歌单变化后重新计时。
    m_archiveOverviewTimer->start(ArchiveOverviewDwellMs);
}

bool MusicLibrary::isOnlineArchivePlaylist(const QJsonObject &item) const {
    return !isLocal() && !isSiren() && item["kind"] == "playlist" &&
           !item["virtual"].toBool() && !item["localCollection"].toBool();
}

bool MusicLibrary::isNeteaseArchivePlaylist(const QJsonObject &item) const {
    return provider == "netease" && item["provider"].toString(provider) == provider &&
           isOnlineArchivePlaylist(item);
}

MusicLibrary::ArchivePlaylistState MusicLibrary::archivePlaylistState() const {
    const auto entry = m_archiveEntries.constFind(m_archiveKey);
    if (!directory || entry == m_archiveEntries.cend() || entry->folder != directory ||
        !isNeteaseArchivePlaylist(entry->item)) {
        return ArchivePlaylistState::None;
    }
    if (entry->retryState != ArchivePlaylistState::None) {
        return entry->retryState;
    }
    return !entry->loaded && (entry->loading || entry->request == 0) ? ArchivePlaylistState::Loading
                                                                    : ArchivePlaylistState::None;
}

bool MusicLibrary::retryArchivePlaylist() {
    if (archivePlaylistState() != ArchivePlaylistState::RetryableFailure) {
        return false;
    }
    auto &entry = m_archiveEntries[m_archiveKey];
    entry.retryState = ArchivePlaylistState::Loading;
    directoryLoading |= !entry.loaded;
    advanceArchiveLoads();
    changed();
    return true;
}

bool MusicLibrary::archivePlaylistNeedsRevalidation(const ArchiveEntry &entry) const {
    if (!entry.loaded || !isOnlineArchivePlaylist(entry.item) || entry.retryState != ArchivePlaylistState::None) {
        return false;
    }
    const auto now = QDateTime::currentMSecsSinceEpoch();
    return entry.needsRevalidation || entry.needsDetails || entry.fetchedMs <= 0 || entry.fetchedMs > now ||
           now - entry.fetchedMs >= ArchiveCollectionFreshnessMs;
}

void MusicLibrary::scheduleArchiveRevalidation() {
    if (m_archiveKey.isEmpty() || m_archiveRevalidationKey == m_archiveKey ||
        !m_archiveOverviewKey.isEmpty() || !archiveViewing()) {
        return;
    }
    const auto entry = m_archiveEntries.constFind(m_archiveKey);
    if (entry == m_archiveEntries.cend() || entry->loading || !archivePlaylistNeedsRevalidation(*entry)) {
        return;
    }
    m_archiveRevalidationKey = m_archiveKey;
    startArchiveDwell();
}

/** 已确认且缺数据的歌单位于预取和校验之前，只接续当前选择。 */
void MusicLibrary::advanceArchiveLoads() {
    if (m_archiveKey.isEmpty() || !archiveViewing() || m_archiveDetailRequest != 0) {
        return;
    }
    const auto active = m_archiveEntries.constFind(m_archiveKey);
    if (active == m_archiveEntries.cend()) {
        return;
    }
    if (active->retryState == ArchivePlaylistState::Loading && !active->loading) {
        loadArchiveColumn(m_archiveKey, true);
        return;
    }
    if (active->lane == 0 && !active->loaded && active->request == 0) {
        loadArchiveColumn(m_archiveKey, active->needsRevalidation);
        return;
    }
    if (directoryLoading || m_archivePendingTrack ||
        (m_archiveOverviewTimer && m_archiveOverviewTimer->isActive())) {
        return;
    }
    if (m_archiveRevalidationKey == m_archiveKey) {
        m_archiveRevalidationKey.clear();
        if (archivePlaylistNeedsRevalidation(*active)) {
            loadArchiveColumn(m_archiveKey, true);
        }
        return;
    }
    if (directoryInfo) {
        return;
    }
    const auto canLoad = [this](const QString &key) {
        const auto entry = m_archiveEntries.constFind(key);
        return entry != m_archiveEntries.cend() && !entry->loaded && entry->request == 0;
    };
    if (m_archiveOverviewKey.isEmpty()) {
        if (pluginArchivePreloadStage() == PluginArchivePreload::Tracks && m_startupArchiveKey.isEmpty()) {
            // 个人库目录按现有队列加载；开场额外预取一张真实歌单的首批曲目。
            const auto available = std::find_if(
                m_archiveOrder.cbegin(), m_archiveOrder.cend(), [&](const auto &key) {
                    const auto &entry = m_archiveEntries.constFind(key).value();
                    return canLoad(key) && isOnlineArchivePlaylist(entry.item) &&
                           entry.item["trackCount"].toInt(-1) != 0;
                });
            if (available != m_archiveOrder.cend()) {
                m_startupArchiveKey = *available;
                loadArchiveColumn(m_startupArchiveKey);
                return;
            }
            m_startupArchiveTracksReady = true;
        }
        if (directory && !directory->songs.isEmpty()) {
            return;
        }
        const bool hasTracks = std::any_of(m_archiveEntries.cbegin(), m_archiveEntries.cend(),
                                           [](const auto &entry) {
                                               return entry.folder && !entry.folder->songs.isEmpty();
                                           });
        if (!hasTracks) {
            // An empty default collection cannot initiate a gesture. Seed the scene from a known nonempty rack.
            const auto available = std::find_if(
                m_archiveOrder.cbegin(), m_archiveOrder.cend(), [&](const auto &key) {
                    return canLoad(key) && m_archiveEntries.value(key).item["trackCount"].toInt() > 0;
                });
            if (available != m_archiveOrder.cend()) {
                loadArchiveColumn(*available);
            }
        }
        return;
    }
    const auto order = archiveColumnOrder();
    const int center = int(order.indexOf(m_archiveOverviewKey));
    if (center < 0) {
        return;
    }
    // The latest preview takes priority. Resume at most one request per refresh.
    const int count = int(order.size());
    for (const int offset : {0, -1, 1}) {
        const auto &key = order.at(cyclicIndex(center + offset, count));
        if (canLoad(key)) {
            loadArchiveColumn(key);
            return;
        }
    }
}

void MusicLibrary::scheduleArchiveRefresh() {
    if (!m_archiveInitialized || m_archiveRefreshScheduled) {
        return;
    }
    m_archiveRefreshScheduled = true;
    QTimer::singleShot(0, this, [this] {
        m_archiveRefreshScheduled = false;
        refreshArchive();
    });
}

void MusicLibrary::refreshArchive() {
    m_archiveInitialized = true;
    const auto account = accountKey() + ':' + uid;
    const bool accountChanged =
        m_archiveAccount != account || m_archiveAccountGeneration != m_accountGeneration;
    const std::array<QJsonArray, 4> sources{lists[1], lists[2], lists[3], lists[4]};
    const bool columnsChanged = accountChanged || m_archiveSourceItems != sources;
    if (accountChanged) {
        if (archiveViewing() && !m_archiveKey.isEmpty()) {
            directory.reset();
            directoryLoading = directoryInfo = false;
            ++m_directoryGeneration;
            choose({}, false, false);
        }
        m_archiveAccount = account;
        m_archiveAccountGeneration = m_accountGeneration;
        m_archiveEntries.clear();
        m_archiveDetailRequest = 0;
        m_archiveOrder.clear();
        m_archiveRequestedLanes.clear();
        m_archiveRequestedCursors.clear();
        m_archiveKey.clear();
        prefetchArchiveOverview(std::nullopt);
        m_archiveRevalidationKey.clear();
        m_archiveReturnKey.clear();
        m_archiveReturnDestination.clear();
        m_archiveLastRegularKey.clear();
        m_archivePendingTrack.reset();
        m_archivePlaybackKey.clear();
        m_archivePlaybackFolder.reset();
    }
    if (columnsChanged) {
        m_archiveSourceItems = sources;
        const auto restoredCollections = std::exchange(m_restoredArchiveCollections, {});
        const auto now = QDateTime::currentMSecsSinceEpoch();
        bool activePlaylistChanged = false;
        QStringList order;
        QSet<QString> keep(TemporaryColumns.cbegin(), TemporaryColumns.cend());
        auto lanes = sourceOrder();
        lanes.removeAll(1);
        lanes.prepend(1);
        for (const auto lane : lanes) {
            if (lane <= 0 || lane >= int(lists.size()) || !laneVisible(lane)) {
                continue;
            }
            const auto &items = lists[lane];
            const bool trackSource = !items.isEmpty() && items.first().toObject()["kind"] == "song";
            if (trackSource || (lane == 1 && (isLocal() || isSiren() || !uid.isEmpty()))) {
                const auto key = QStringLiteral("archive:source:%1").arg(lane);
                auto &entry = m_archiveEntries[key];
                if (!entry.folder) {
                    entry.folder = std::make_shared<MusicDirectory>();
                }
                entry.item = {{"kind", "playlist"},
                              {"provider", provider},
                              {"virtual", true},
                              {"key", key},
                              {"id", key},
                              {"title", columns.value(lane)},
                              {"trackCount", std::max(totals[lane], int(items.size()))}};
                entry.lane = lane;
                entry.sourceLane = lane;
                entry.folder->item = entry.item;
                entry.folder->updateSongs(items, entry.folder->sortField);
                entry.folder->ids = lane == 1 && likedIDs ? *likedIDs : songIds(items);
                entry.folder->cursor = int(items.size());
                entry.loaded = true;
                order.append(key);
                keep.insert(key);
                continue;
            }
            for (const auto &value : items) {
                const auto item = value.toObject();
                if (!collectionItem(item)) {
                    continue;
                }
                const auto key = archiveItemKey(item);
                if (!key.isEmpty() && !keep.contains(key)) {
                    auto &entry = m_archiveEntries[key];
                    entry.sourceLane = lane;
                    const bool onlinePlaylist = isOnlineArchivePlaylist(item);
                    if (entry.folder) {
                        entry.folder->item["title"] = item["title"];
                        if (entry.item["trackCount"] != item["trackCount"]) {
                            entry.needsRevalidation = true;
                            if (onlinePlaylist) {
                                activePlaylistChanged |= key == m_archiveKey;
                                if (entry.loading) {
                                    entry.loading = false;
                                    entry.request = 0;
                                }
                            } else {
                                entry.loaded = entry.loading = false;
                                entry.request = 0;
                                entry.fetchedMs = 0;
                            }
                        }
                    }
                    const auto saved = restoredCollections.value(key).toObject();
                    const auto fetchedMs = saved["fetchedMs"].toInteger();
                    const bool sameCount = saved["trackCount"].toInt(-1) == item["trackCount"].toInt(-1);
                    const bool fresh = fetchedMs > 0 && now - fetchedMs < ArchiveCollectionFreshnessMs;
                    if (!entry.folder && (item["kind"] == "playlist" || item["kind"] == "album") &&
                        (fetchedMs > 0 || (onlinePlaylist && fetchedMs == ArchiveCollectionUnknownFetchMs)) &&
                        fetchedMs <= now && (onlinePlaylist || (fresh && sameCount)) &&
                        saved["songs"].isArray() && saved["ids"].isArray()) {
                        const auto songs = saved["songs"].toArray();
                        const auto ids = saved["ids"].toArray();
                        const bool partialLocal = isLocal() &&
                            (songs.size() < ids.size() || songs.size() < item["trackCount"].toInt());
                        if (!partialLocal && songs.size() <= ArchiveCollectionCachedSongs &&
                            ids.size() <= ArchiveCollectionCachedIds) {
                            const auto detail = saved["detail"].toObject();
                            const bool hasDetail = !detail.isEmpty() && archiveItemKey(detail) == key;
                            entry.folder = std::make_shared<MusicDirectory>();
                            entry.folder->item = hasDetail ? detail : item;
                            entry.folder->item["title"] = item["title"];
                            entry.needsDetails = !hasDetail && !isLocal() && !item["localCollection"].toBool();
                            entry.folder->updateSongs(songs, entry.folder->sortField);
                            entry.folder->ids = ids;
                            entry.folder->cursor = MusicData::cursor(songs, ids);
                            entry.loaded = true;
                            entry.fetchedMs = fetchedMs;
                            entry.needsRevalidation = onlinePlaylist &&
                                (!sameCount || saved["needsRevalidation"].toBool());
                            cacheSearchPlaylist(entry.folder->item, ids, songs);
                        }
                    }
                    entry.item = item;
                    keep.insert(key);
                    order.append(key);
                }
            }
        }
        for (auto i = m_archiveEntries.begin(); i != m_archiveEntries.end();) {
            if (!keep.contains(i.key())) {
                // 原生喜欢歌单到达后，切歌时也不把旧的应用生成列重新挂到发现列上。
                if (i->lane == 1 && i.key() == m_archivePlaybackKey) {
                    m_archivePlaybackFolder.reset();
                    m_archivePlaybackKey.clear();
                }
                i = m_archiveEntries.erase(i);
            } else {
                ++i;
            }
        }
        m_archiveOrder = std::move(order);
        if (activePlaylistChanged) {
            scheduleArchiveRevalidation();
        }
        const auto active = m_archiveEntries.constFind(m_archiveKey);
        if (active != m_archiveEntries.cend() && active->lane > 0 && archiveViewing() &&
            !directoryInfo && frame["mode"] != "detail") {
            const auto song = active->folder->orderedSongs().at(active->folder->index).toObject();
            if (song.isEmpty() != current.isEmpty() ||
                PlaybackQueue::identity(song) != PlaybackQueue::identity(current)) {
                choose(song, false, false);
            }
        }
    }
    if (!m_archiveEntries.contains(m_archiveKey)) {
        if (!m_archiveKey.isEmpty() && directory && directory->parent == nullptr) {
            directory.reset();
            directoryLoading = directoryInfo = false;
            ++m_directoryGeneration;
        }
        m_archiveKey.clear();
        if (!m_archiveOrder.isEmpty() && !directory && frame["mode"] != "detail") {
            const auto firstUsable =
                std::find_if(m_archiveOrder.cbegin(), m_archiveOrder.cend(), [this](const auto &key) {
                    const auto &entry = m_archiveEntries.constFind(key).value();
                    return entry.lane == 0 || hasMore[entry.lane] || !entry.folder->songs.isEmpty();
                });
            activateArchiveColumn(firstUsable == m_archiveOrder.cend() ? m_archiveOrder.first()
                                                                       : *firstUsable);
        }
    }
    if (columnsChanged) {
        // The earlier source notification may have rendered before the queued archive refresh.
        publishChange(Change::General);
    }
    if (!isLocal() && (isSiren() || !uid.isEmpty()) && !accountLoading && !restoringAccount && !personalLoading) {
        const auto currentColumn = m_archiveOrder.indexOf(m_archiveKey);
        const bool atEnd = currentColumn >= 0 && currentColumn + 2 >= m_archiveOrder.size();
        for (const auto lane : {1, 2, 4}) {
            if (isSiren() && lane != 1) {
                continue;
            }
            const auto cursor = lane == 1 ? likedCursor : (lane == 2 ? playlistCursor : albumCursor);
            const bool first = lists[lane].isEmpty() && !m_archiveRequestedLanes.contains(lane);
            const bool append = atEnd && lane > 1 && !lists[lane].isEmpty() &&
                                m_archiveRequestedCursors.value(lane, -1) != cursor;
            if ((lane == 2 ? laneVisible(2) || laneVisible(3) : laneVisible(lane)) && hasMore[lane] &&
                (first || append)) {
                m_archiveRequestedLanes.insert(lane);
                m_archiveRequestedCursors[lane] = cursor;
                loadMoreSource(lane);
                break;
            }
        }
    }
    advanceArchiveTrackPage();
    advanceArchiveLoads();
    if (m_archiveKey.isEmpty() && pluginArchivePreloadStage() == PluginArchivePreload::Tracks) {
        m_startupArchiveTracksReady = true;
    }
}

void MusicLibrary::activateArchiveColumn(const QString &key, bool play, bool preserveDetail, Change change,
                                         const QJsonObject &playbackSong, bool followingPlayback,
                                         const QJsonObject &previewSong) {
    auto entry = m_archiveEntries.find(key);
    if (entry == m_archiveEntries.end()) {
        return;
    }
    if (key == PlaybackQueueKey && !preserveDetail && entry->folder &&
        entry->folder->songs != player.queue.items()) {
        updateArchiveQueueEntry(*entry, player.queue.items());
    }
    // 确认后停止候选及邻列预取。当前列立即走正常请求，若已有同列请求则沿用。
    prefetchArchiveOverview(std::nullopt);
    const bool same = m_archiveKey == key && directory == entry->folder && !directoryInfo &&
                      (frame["mode"] == "archive" || preserveDetail);
    if (!same) {
        cancelPersonalRefresh();
        m_archiveRevalidationKey.clear();
        if (m_archiveOverviewTimer) {
            m_archiveOverviewTimer->stop();
        }
        m_sourcePlayback.reset();
        m_playLiked = false;
        m_archivePendingTrack.reset();
        ++m_directoryGeneration;
        m_archiveKey = key;
        if (m_archiveOrder.contains(key)) {
            m_archiveLastRegularKey = key;
        }
        if (!entry->folder) {
            entry->folder = std::make_shared<MusicDirectory>();
            entry->folder->item = entry->item;
        }
        directory = entry->folder;
        directoryInfo = false;
        directoryLoading = !entry->loaded && entry->retryState != ArchivePlaylistState::RetryableFailure;
        if (!preserveDetail) {
            frame["mode"] = "archive";
            emit modeRequested("archive");
            if (previewSong.isEmpty()) {
                choose(directory->songs.isEmpty() ? QJsonObject{}
                                                  : directory->orderedSongs().at(directory->index).toObject(),
                       false, false, change);
            }
        }
    }
    if (!entry->loaded && !entry->loading && entry->retryState != ArchivePlaylistState::RetryableFailure) {
        entry->request = 0;
        directoryLoading = true;
    } else if (!same && !preserveDetail) {
        scheduleArchiveRevalidation();
    }
    if (play && !refreshArchivePlaylistForUse(true)) {
        if (entry->loaded && !directory->songs.isEmpty()) {
            archiveSelectTrack(0, false);
            playDirectoryItems();
        } else if (entry->retryState != ArchivePlaylistState::RetryableFailure &&
                   (!entry->loaded || directory->cursor < directory->ids.size())) {
            m_archivePendingTrack = ArchiveTrackRequest{key, 0, TrackAction::Preview, -1, true};
        }
    }
    if (!playbackSong.isEmpty()) {
        m_archivePendingTrack = ArchiveTrackRequest{
            .key = key, .playbackSong = playbackSong, .followingPlayback = followingPlayback};
    } else if (!previewSong.isEmpty()) {
        m_archivePendingTrack = ArchiveTrackRequest{.key = key, .explicitSelection = true,
                                                    .preferredTrack = previewSong};
        advanceArchiveTrackPage();
    }
    advanceArchiveLoads();
    changed(change);
}

QString MusicLibrary::archiveLikedColumn() const {
    if (!isLocal() && !isSiren() && (uid.isEmpty() || accountExpired)) {
        return {};
    }
    if (!isSiren()) {
        for (const auto &key : m_archiveOrder) {
            const auto entry = m_archiveEntries.constFind(key);
            if (entry != m_archiveEntries.cend() && entry->sourceLane == 2 && entry->item["kind"] == "playlist" &&
                !entry->item["virtual"].toBool() &&
                (entry->item["special"].toBool() || entry->item["isFavorite"].toBool())) {
                return key;
            }
        }
    }
    return m_archiveEntries.contains(LikedArchiveKey) ? LikedArchiveKey : QString{};
}

QString MusicLibrary::archivePlaybackSourceColumn() const {
    const auto &sourceKey = player.queue.collectionKey();
    if (sourceKey.isEmpty()) {
        return {};
    }
    for (const auto &key : m_archiveOrder) {
        const auto entry = m_archiveEntries.constFind(key);
        if (entry == m_archiveEntries.cend()) {
            continue;
        }
        if (entry->lane > 0 && (sourceKey == key || sourceKey.startsWith(archiveItemKey(entry->item) + ':'))) {
            // 兼容曾带显示标题、并可能被标为临时的应用生成栏目。
            return key;
        }
        if (!player.queue.collectionTemporary() && key == sourceKey) {
            return key;
        }
    }
    if (sourceKey == LikedArchiveKey || sourceKey.startsWith(provider + ":playlist:" + LikedArchiveKey + ':')) {
        // 原生歌单替换了重复的喜欢栏目后，旧队列仍可按曲目身份恢复。
        return archiveLikedColumn();
    }
    return {};
}

void MusicLibrary::requestArchivePlaybackScroll(const QString &key, int index) {
    constexpr int trackDistanceThreshold = 7;
    if (!directory || (frame["mode"] != "archive" && frame["mode"] != "detail")) {
        return;
    }
    const auto destination = m_archiveEntries.constFind(key);
    if (destination == m_archiveEntries.cend()) {
        return;
    }
    const auto &item = destination->folder ? destination->folder->item : destination->item;
    const bool differentCollection = key != m_archiveKey ||
                                     archiveItemKey(item) != archiveItemKey(directory->item);
    if (differentCollection || (index >= 0 && std::abs(index - directory->index) > trackDistanceThreshold)) {
        emit archivePlaybackScrollRequested();
    }
}

bool MusicLibrary::selectArchivePlaybackTrack(const QString &key, int index, bool followingPlayback) {
    if (followingPlayback) {
        requestArchivePlaybackScroll(key, index);
    }
    m_archivePlaybackFolder = m_archiveEntries.value(key).folder;
    m_archivePlaybackKey = key;
    activateArchiveColumn(key, false, true);
    return archiveSelectTrack(index, false);
}

/** 优先用已知来源；真实歌单尚未补齐时，沿用资料库的加载及分页。 */
bool MusicLibrary::selectArchiveSongForDetail(const QJsonObject &song, bool followingPlayback) {
    if (song["kind"] != "song" || song["id"].toString().isEmpty()) {
        return false;
    }
    if (m_archivePlaybackKey == PlaybackQueueKey) {
        return selectArchivePlaybackFallback(song, followingPlayback);
    }
    if (m_archivePlaybackFolder) {
        auto key = m_archivePlaybackKey;
        if (!m_archiveOrder.contains(key) && !TemporaryColumns.contains(key)) {
            key = DiscoverKey;
        }
        const auto currentSource = m_archiveEntries.value(key).folder;
        const bool sourceIsVisible = isArchivePlaybackFolder(currentSource);
        // 来源列可能已补页，优先从当前列查找；临时列被替换时可恢复原来的播放来源。
        int index = sourceIsVisible ? archiveTrackPosition(currentSource->orderedSongs(), song) : -1;
        if (index < 0 && !sourceIsVisible) {
            index = archiveTrackPosition(m_archivePlaybackFolder->orderedSongs(), song);
            if (index >= 0) {
                const auto &folder = m_archivePlaybackFolder;
                m_archiveEntries[key] = ArchiveEntry{folder->item, folder, 0, true};
            }
        }
        if (index >= 0) {
            return selectArchivePlaybackTrack(key, index, followingPlayback);
        }
    }

    const auto key = archivePlaybackSourceColumn();
    const auto entry = m_archiveEntries.constFind(key);
    if (entry != m_archiveEntries.cend()) {
        const auto folder = entry->folder;
        const int index = folder ? archiveTrackPosition(folder->orderedSongs(), song) : -1;
        if (index >= 0) {
            return selectArchivePlaybackTrack(key, index, followingPlayback);
        }
        const bool canLoad = !entry->loaded ||
            (entry->lane > 0 ? hasMore[entry->lane] : folder && folder->cursor < folder->ids.size() &&
                 folder->ids.contains(song["id"]));
        if (canLoad && entry->retryState != ArchivePlaylistState::RetryableFailure) {
            if (followingPlayback) {
                requestArchivePlaybackScroll(key, -1);
            }
            activateArchiveColumn(key, false, true, Change::General, song, followingPlayback);
            return true;
        }
    }

    return selectArchivePlaybackFallback(song, followingPlayback);
}

bool MusicLibrary::selectArchivePlaybackFallback(const QJsonObject &song, bool followingPlayback) {
    if (player.queue.isEmpty()) {
        m_archivePlaybackFolder.reset();
        m_archivePlaybackKey.clear();
        if (!isLocal() && !isSiren() && (uid.isEmpty() || accountExpired)) {
            choose({}, false, false);
            return false;
        }
        const auto liked = archiveLikedColumn();
        if (liked.isEmpty()) {
            return false;
        }
        activateArchiveColumn(liked, false, true);
        return archiveSelectTrack(0, false);
    }

    auto &entry = m_archiveEntries[PlaybackQueueKey];
    auto songs = player.queue.items();
    if (archiveTrackPosition(songs, song) < 0) {
        songs.append(song);
    }
    updateArchiveQueueEntry(entry, songs);
    if (m_archiveKey != PlaybackQueueKey) {
        m_archiveReturnDestination = PlaybackQueueKey;
        m_archiveReturnKey = m_archiveKey;
        m_archiveReturnTrack = archiveTrackIndex();
    }
    return selectArchivePlaybackTrack(PlaybackQueueKey, archiveTrackPosition(entry.folder->orderedSongs(), song),
                                      followingPlayback);
}

void MusicLibrary::updateArchiveQueueEntry(ArchiveEntry &entry, const QJsonArray &songs) {
    if (!entry.folder) {
        entry.folder = std::make_shared<MusicDirectory>();
        entry.folder->item = {{"kind", "playlist"}, {"id", PlaybackQueueKey}, {"key", PlaybackQueueKey},
                              {"title", QStringLiteral("播放队列")}, {"virtual", true}};
    }
    auto &folder = *entry.folder;
    folder.updateSongs(songs, folder.sortField);
    folder.ids = songIds(songs);
    folder.cursor = int(folder.ids.size());
    folder.item["trackCount"] = songs.size();
    entry.item = folder.item;
    entry.loaded = true;
}

void MusicLibrary::refreshArchivePlaybackQueue() {
    // 离开队列后保留原列，供仍在归位的唱片使用；再次打开时再同步队列。
    if (m_archivePlaybackKey != PlaybackQueueKey && m_archiveKey != PlaybackQueueKey) {
        return;
    }
    auto entry = m_archiveEntries.find(PlaybackQueueKey);
    const auto &songs = player.queue.items();
    if (entry != m_archiveEntries.end() && entry->folder && songs != entry->folder->songs) {
        updateArchiveQueueEntry(*entry, songs);
        publishChange(Change::General);
    }
}

bool MusicLibrary::refreshArchivePlaylistForUse(bool play, const QJsonObject &preferredTrack) {
    const auto entry = m_archiveEntries.constFind(m_archiveKey);
    if (!directory || entry == m_archiveEntries.cend() || entry->folder != directory ||
        !isOnlineArchivePlaylist(entry->item)) {
        return false;
    }
    if (play) {
        m_archivePendingTrack =
            ArchiveTrackRequest{.key = m_archiveKey, .playAll = true, .preferredTrack = preferredTrack};
    }
    m_archiveRevalidationKey.clear();
    loadArchiveColumn(m_archiveKey, true);
    return true;
}

void MusicLibrary::loadArchiveColumn(const QString &key, bool refresh) {
    auto entry = m_archiveEntries.find(key);
    if (entry == m_archiveEntries.end() || (entry->loaded && !refresh) ||
        (entry->loading && (!refresh || entry->refreshing))) {
        return;
    }
    if (!entry->folder) {
        entry->folder = std::make_shared<MusicDirectory>();
        entry->folder->item = entry->item;
    }
    const auto item = entry->item;
    const auto request = ++m_archiveRequest;
    m_archiveDetailRequest = request;
    entry->request = request;
    entry->cacheGeneration = m_archiveCacheGeneration;
    entry->loading = true;
    entry->refreshing = refresh;
    if (!entry->loaded && key == m_archiveKey && directory == entry->folder) {
        directoryLoading = true;
    }
    if (isLocal()) {
        const auto songs = local->tracks(item);
        finishArchiveLoad(key, request, MusicReply{QJsonArray{item, songs, songIds(songs)}, {}});
        return;
    }
    const auto account = m_accountGeneration;
    const auto alive = valid(account, &m_accountGeneration);
    if (item["localCollection"].toBool() && collections) {
        const auto ids = QJsonArray::fromStringList(collections->tracks(item["id"].toString()));
        const auto page = MusicData::slice(ids, 0, 100);
        if (page.isEmpty()) {
            finishArchiveLoad(key, request, MusicReply{QJsonArray{item, QJsonArray{}, ids}, {}});
            return;
        }
        api.call(
            "songs", {QJsonValue(page)},
            [this, key, request, item, ids, page](MusicReply reply) {
                if (reply.ok()) {
                    reply.value = QJsonArray{item, MusicData::ordered(page, reply.value.toArray()), ids};
                }
                finishArchiveLoad(key, request, std::move(reply));
            },
            alive);
        return;
    }
    if (traceArchiveLoad() && isOnlineArchivePlaylist(item)) {
        qInfo("archive_playlist_probe event=request epoch=%lld request=%llu current=%d songs=%lld",
              QDateTime::currentMSecsSinceEpoch(), static_cast<unsigned long long>(request), key == m_archiveKey,
              static_cast<long long>(entry->folder->songs.size()));
    }
    auto requestItem = item;
    const bool indexRefresh = refresh && isOnlineArchivePlaylist(item) && !m_searchIndexAccount.isEmpty();
    if (indexRefresh || (!entry->loaded && api.provider == "netease" && isOnlineArchivePlaylist(item))) {
        // Older plugins ignore the hint. The ID list still describes the full playlist.
        requestItem["archiveTrackLimit"] = indexRefresh ? SearchIndexPlaylistPage : ArchiveFirstPlaylistPage;
    }
    api.call(
        "detail", {requestItem},
        [this, key, request](MusicReply reply) { finishArchiveLoad(key, request, std::move(reply)); },
        alive, refresh, indexRefresh ? MusicApi::Cache::SearchIndex : MusicApi::Cache::Default);
}

void MusicLibrary::finishArchiveLoad(const QString &key, quint64 request, MusicReply reply) {
    if (m_archiveDetailRequest == request) {
        m_archiveDetailRequest = 0;
    }
    auto entry = m_archiveEntries.find(key);
    if (entry == m_archiveEntries.end() || entry->request != request) {
        scheduleArchiveRefresh();
        return;
    }
    entry->loading = false;
    entry->refreshing = false;
    const bool currentColumn = key == m_archiveKey && directory == entry->folder;
    const bool initialLoad = !entry->loaded;
    const bool onlinePlaylist = isOnlineArchivePlaylist(entry->item);
    if (currentColumn && initialLoad) {
        directoryLoading = false;
    }
    const auto result = reply.value.toArray();
    const auto detail = result.at(0).toObject();
    QElapsedTimer trace;
    if (onlinePlaylist && traceArchiveLoad()) {
        trace.start();
        qInfo("archive_playlist_probe event=reply epoch=%lld request=%llu songs=%lld ids=%lld current=%d cache=%d ok=%d",
              QDateTime::currentMSecsSinceEpoch(), static_cast<unsigned long long>(request),
              static_cast<long long>(result.at(1).toArray().size()),
              static_cast<long long>(result.at(2).toArray().size()), currentColumn, reply.fromCache, reply.ok());
    }
    const bool invalidDetail = onlinePlaylist && reply.ok() &&
        (archiveItemKey(detail) != archiveItemKey(entry->item) ||
         !result.at(1).isArray() || !result.at(2).isArray());
    entry->retryState = isNeteaseArchivePlaylist(entry->item) && !reply.ok() && retryableArchiveFailure(reply)
                            ? ArchivePlaylistState::RetryableFailure
                            : ArchivePlaylistState::None;
    if (m_startupArchiveAccount == m_accountGeneration && key == m_startupArchiveKey) {
        m_startupArchiveTracksReady = reply.ok() && !invalidDetail;
    }
    if (!reply.ok() || invalidDetail) {
        const bool authExpired = reply.failure["authExpired"].toBool();
        const auto code = reply.failure["code"].toInt();
        if (onlinePlaylist && (authExpired || code == 403 || code == 404)) {
            forgetSearchPlaylist(entry->item);
            entry->loaded = false;
            entry->fetchedMs = 0;
            entry->needsRevalidation = true;
            details.remove(entry->item["key"].toString());
            if (isArchivePlaybackFolder(entry->folder)) {
                m_archivePlaybackKey.clear();
                m_archivePlaybackFolder.reset();
            }
            entry->folder = std::make_shared<MusicDirectory>();
            entry->folder->item = entry->item;
            if (currentColumn) {
                ++m_directoryGeneration;
                directory = entry->folder;
                directoryLoading = false;
                if (directoryInfo) {
                    tracks = {};
                    trackIDs = {};
                } else if (frame["mode"] == "archive") {
                    choose({}, false, false);
                }
            }
        }
        QJsonObject playbackSong;
        bool followingPlayback = false;
        if (currentColumn) {
            if (!entry->loaded) {
                if (m_archivePendingTrack && m_archivePendingTrack->key == key) {
                    playbackSong = m_archivePendingTrack->playbackSong;
                    followingPlayback = m_archivePendingTrack->followingPlayback;
                }
                m_archivePendingTrack.reset();
            }
            status = QStringLiteral("读取失败：") +
                (invalidDetail ? QStringLiteral("元数据格式无效") : reply.error);
        }
        if (authExpired && !restoringAccount) {
            restoreAccount({}, true);
        }
        if (!playbackSong.isEmpty() && selectArchivePlaybackFallback(playbackSong, followingPlayback)) {
            return;
        }
        changed();
        return;
    }
    auto &folder = *entry->folder;
    if (!detail.isEmpty()) {
        folder.item = detail;
        entry->needsDetails = false;
        details.insert(detail["key"].toString(), detail);
    }
    auto songs = result.at(1).toArray();
    const auto ids = result.at(2).toArray();
    const bool sameOrder = ids == folder.ids;
    const int previousCursor = sameOrder ? folder.cursor : 0;
    if (!sameOrder) {
        folder.prefetchedCursor = -1;
    }
    if (!ids.isEmpty() && sameOrder && !folder.songs.isEmpty()) {
        // 曲目顺序未变时保留已经补齐的页，首批元数据仍以新响应为准。
        songs = MusicData::ordered(ids, MusicData::unique(songs, folder.songs));
    }
    if (currentColumn && !initialLoad && !sameOrder) {
        // 旧分页基于另一份 ID 顺序，待选目标由新的游标继续补齐。
        ++m_directoryGeneration;
        directoryLoading = false;
        if (m_archivePendingTrack) {
            m_archivePendingTrack->attemptedCursor = -1;
        }
    }
    folder.updateSongs(songs, folder.sortField);
    folder.ids = ids;
    folder.cursor = std::max(previousCursor, MusicData::cursor(folder.songs, folder.ids));
    folder.item["trackCount"] =
        std::max({folder.item["trackCount"].toInt(), int(folder.ids.size()), int(folder.songs.size())});
    entry->loaded = true;
    if (trace.isValid()) {
        qInfo("archive_playlist_probe event=publish epoch=%lld request=%llu songs=%lld ids=%lld current=%d elapsed_us=%lld",
              QDateTime::currentMSecsSinceEpoch(), static_cast<unsigned long long>(request),
              static_cast<long long>(folder.songs.size()), static_cast<long long>(folder.ids.size()),
              currentColumn, trace.nsecsElapsed() / 1000);
    }
    if (entry->cacheGeneration == m_archiveCacheGeneration) {
        if (!folder.item["localCollection"].toBool()) {
            cacheSearchPlaylist(folder.item, folder.ids, folder.songs);
        }
        entry->fetchedMs = onlinePlaylist && reply.fromCache
                               ? ArchiveCollectionUnknownFetchMs
                               : QDateTime::currentMSecsSinceEpoch();
        entry->needsRevalidation = false;
        if (currentColumn && onlinePlaylist && reply.fromCache) {
            scheduleArchiveRevalidation();
        }
    }
    if (currentColumn) {
        status = QStringLiteral("已打开：") + folder.item["title"].toString();
        if (directoryInfo) {
            if (initialLoad) {
                showDirectoryInfo(false);
            } else {
                const bool coverChanged = current["cover"] != folder.item["cover"];
                current = folder.item;
                tracks = folder.orderedSongs();
                trackIDs = folder.ids;
                if (coverChanged) {
                    loadCover(current);
                }
                changed();
            }
            return;
        }
        if (!m_archivePendingTrack) {
            if (!folder.songs.isEmpty()) {
                archiveSelectTrack(folder.index, false);
            } else if (frame["mode"] == "archive") {
                choose({}, false, false);
            }
        }
    }
    changed();
}

/** 旧版快照只保存曲目，打开资料时补齐详情并保留已恢复的曲目与分页。 */
void MusicLibrary::loadRestoredArchiveDetails() {
    const auto entry = m_archiveEntries.constFind(m_archiveKey);
    if (entry == m_archiveEntries.cend() || entry->folder != directory || !entry->needsDetails) {
        return;
    }
    if (isOnlineArchivePlaylist(entry->item)) {
        scheduleArchiveRevalidation();
        return;
    }
    const auto key = m_archiveKey;
    const auto folder = directory;
    const auto selection = m_selectionGeneration;
    api.call(
        "detail", {entry->item},
        [this, key, folder, selection](MusicReply reply) {
            const auto detail = reply.value.toArray().at(0).toObject();
            auto entry = m_archiveEntries.find(key);
            if (!reply.ok() || archiveItemKey(detail) != key || entry == m_archiveEntries.end() ||
                entry->folder != folder || !entry->needsDetails) {
                return;
            }
            folder->item = detail;
            entry->needsDetails = false;
            details.insert(detail["key"].toString(), detail);
            if (directory == folder && directoryInfo && selection == m_selectionGeneration) {
                current = detail;
                loadCover(current);
                changed();
            }
        },
        valid(m_accountGeneration, &m_accountGeneration));
}

/** 已确认的编辑只作废目标歌单的旧请求和未更新的快照。 */
void MusicLibrary::archivePlaylistEdited(const QString &id, bool tracksChanged) {
    for (auto &entry : m_archiveEntries) {
        if (entry.item["id"] != id || !isOnlineArchivePlaylist(entry.item)) {
            continue;
        }
        entry.request = 0;
        entry.loading = false;
        entry.retryState = ArchivePlaylistState::None;
        entry.needsRevalidation = true;
        const bool active = entry.folder && entry.folder == directory;
        if (active) {
            if (tracksChanged) {
                ++m_directoryGeneration;
                directoryLoading = !entry.loaded;
                if (m_archivePendingTrack) {
                    m_archivePendingTrack->attemptedCursor = -1;
                }
            }
            scheduleArchiveRevalidation();
        } else if (tracksChanged) {
            if (isArchivePlaybackFolder(entry.folder)) {
                m_archivePlaybackKey.clear();
                m_archivePlaybackFolder.reset();
            }
            entry.loaded = false;
            entry.fetchedMs = 0;
            entry.folder.reset();
        }
    }
}

bool MusicLibrary::archiveMoveColumn(int step, bool fromDetail, bool play) {
    if (step == 0 || (!fromDetail && !archiveViewing()) ||
        (!fromDetail && std::none_of(m_archiveEntries.cbegin(), m_archiveEntries.cend(),
                                     [](const ArchiveEntry &entry) {
                                         return entry.folder && !entry.folder->songs.isEmpty();
                                     }))) {
        return false;
    }
    const auto order = archiveColumnOrder();
    if (order.isEmpty()) {
        if (fromDetail) {
            directory.reset();
            directoryLoading = directoryInfo = false;
            ++m_directoryGeneration;
            choose({}, false, false);
            frame["mode"] = "archive";
            emit modeRequested("archive");
        }
        return fromDetail;
    }
    const auto currentIndex = order.indexOf(m_archiveKey);
    const auto start = currentIndex >= 0 ? currentIndex : (step > 0 ? -1 : 0);
    const auto target = cyclicIndex(qint64(start) + step, int(order.size()));
    if (!fromDetail && order[target] == m_archiveKey) {
        return false;
    }
    const auto &key = order[target];
    const auto destination = m_archiveEntries.constFind(key);
    const bool selectionOnly = !fromDetail && !play && !archiveOverviewActive && frame["mode"] == "archive" &&
                               destination != m_archiveEntries.cend() && destination->loaded &&
                               destination->folder && !destination->folder->songs.isEmpty();
    activateArchiveColumn(key, play && key != m_archiveKey, false,
                          selectionOnly ? Change::ArchiveSelection : Change::General);
    return true;
}

bool MusicLibrary::archiveSelectColumnAtPosition(int position) {
    if (!archiveViewing()) {
        return false;
    }
    const auto key = archiveKeyAtPosition(position);
    if (key.isEmpty() || key == m_archiveKey) {
        return false;
    }
    activateArchiveColumn(key);
    return true;
}

bool MusicLibrary::archiveMoveDetailTrack(int step, TrackAction action) {
    if (step == 0) {
        return false;
    }
    const auto identity = PlaybackQueue::identity(current);
    const bool showingPlaying = !identity.isEmpty() && identity == PlaybackQueue::identity(player.current);
    if (showingPlaying && m_archivePlaybackFolder && !isArchivePlaybackFolder(directory) &&
        player.queue.size() > 1) {
        if (action == TrackAction::Play) {
            player.next(step);
            return true;
        }
        archiveReturnToPlaybackSource();
    }
    const auto findTrack = [&identity](const QJsonArray &songs) {
        const auto pos = std::find_if(songs.cbegin(), songs.cend(), [&identity](const auto &value) {
            return !identity.isEmpty() && PlaybackQueue::identity(value.toObject()) == identity;
        });
        return pos != songs.cend() ? int(pos - songs.cbegin()) : -1;
    };
    if (directory && !directory->songs.isEmpty()) {
        const auto songs = directory->orderedSongs();
        const int index = findTrack(songs);
        if (index >= 0 || directoryInfo) {
            const int start = index >= 0 ? index : (step > 0 ? -1 : 0);
            if (archiveViewing()) {
                if (action == TrackAction::Preview) {
                    frame["mode"] = "archive";
                    emit modeRequested("archive");
                }
                return selectArchiveTrack(qint64(start) + step, action, true);
            }
            const int target = cyclicIndex(qint64(start) + step, int(songs.size()));
            selectDirectory(target, action == TrackAction::Preview ? "archive" : "detail");
            if (action == TrackAction::Play) {
                return playDirectoryIndex(target);
            }
            if (action == TrackAction::Details && host->preference("detail-autoplay") == "on") {
                playDirectoryIndex(target);
            }
            return true;
        }
    }
    if (showingPlaying && player.queue.size() > 1 && action == TrackAction::Play) {
        player.next(step);
        return true;
    }
    return false;
}

bool MusicLibrary::archiveMoveTrack(int step, bool play) {
    return directory && step != 0 && archiveCommitTrackTarget(qint64(directory->index) + step, play);
}

bool MusicLibrary::archiveCommitTrackTarget(qint64 index, bool play) {
    return selectArchiveTrack(index, play ? TrackAction::Play : TrackAction::Preview, true);
}

bool MusicLibrary::archivePlayPendingTrack() {
    if (!m_archivePendingTrack || m_archivePendingTrack->key != m_archiveKey) {
        return false;
    }
    m_archivePendingTrack->action = TrackAction::Play;
    return true;
}

bool MusicLibrary::archiveTrackHasMore() const {
    const auto entry = m_archiveEntries.constFind(m_archiveKey);
    return archiveViewing() && directory && entry != m_archiveEntries.cend() &&
           (!entry->loaded ||
            (entry->lane > 0 ? hasMore[entry->lane] : directory->cursor < directory->ids.size()));
}

bool MusicLibrary::archiveSelectTrack(int index, bool play) {
    return selectArchiveTrack(index, play ? TrackAction::Play : TrackAction::Preview, false, play);
}

bool MusicLibrary::playSelectedArchiveTrack() {
    if (current["kind"] != "song" || current["id"].toString().isEmpty()) {
        return false;
    }
    m_sourcePlayback.reset();
    m_archivePendingTrack.reset();
    if (directory && !archiveSelectionIsPlaybackSource()) {
        if (!refreshArchivePlaylistForUse(true, current)) {
            playDirectoryTrack(current, directorySource(), true);
        }
    } else {
        player.play(current);
    }
    return true;
}

bool MusicLibrary::appendSelectedArchiveTrack() {
    return player.enqueue(current, false);
}

bool MusicLibrary::queueSelectedArchiveTrackNext() {
    return player.enqueue(current, true);
}

bool MusicLibrary::selectArchiveTrack(qint64 index, TrackAction action, bool cyclic, bool explicitSelection) {
    if (!archiveViewing() || !directory || (!cyclic && index < 0)) {
        return false;
    }
    const auto it = m_archiveEntries.constFind(m_archiveKey);
    if (it == m_archiveEntries.cend()) {
        return false;
    }
    const auto songs = directory->orderedSongs();
    const auto count = int(songs.size());
    m_archivePendingTrack.reset();
    if (index >= count && archiveTrackHasMore()) {
        if (!it->loaded && it->retryState == ArchivePlaylistState::RetryableFailure) {
            return false;
        }
        const auto pendingIndex = cyclic ? index - directory->index : index;
        m_archivePendingTrack =
            ArchiveTrackRequest{m_archiveKey, pendingIndex, action, -1, false, cyclic, explicitSelection};
        if (!it->loaded && !it->loading) {
            m_archiveEntries[m_archiveKey].request = 0;
            directoryLoading = true;
        }
        scheduleArchiveRefresh();
        return true;
    }
    if (count == 0) {
        return false;
    }
    // A backward wrap uses the available tail. Forward navigation can extend the column first.
    const auto target = cyclic ? cyclicIndex(index, count) : int(std::min(index, qint64(count - 1)));
    if ((cyclic || index >= count) && target == directory->index && !directoryInfo) {
        return false;
    }
    // A restored playback folder can also back a temporary rack, so its selection can affect both.
    const bool previewOnly = action == TrackAction::Preview && frame["mode"] == "archive" && !directoryInfo &&
                             !archiveOverviewActive &&
                             std::count_if(m_archiveEntries.cbegin(), m_archiveEntries.cend(),
                                           [this](const ArchiveEntry &entry) { return entry.folder == directory; }) == 1;
    const auto change = previewOnly ? Change::ArchiveSelection : Change::General;
    directoryInfo = false;
    directory->index = target;
    directory->page = target / 40 * 40;
    // 距已加载尾部不足一页时就补下一页：等越界才请求会表现为翻页停顿。
    const bool moreTracks = directory->artistSongsPaged ? directory->artistSongsMore
                                                        : directory->cursor < directory->ids.size();
    if (moreTracks && target + ArchivePlaylistPageLookahead >= int(songs.size())) {
        loadDirectoryPage();
    }
    const auto item = songs.at(target).toObject();
    if (explicitSelection) {
        directory->lastSelectedTrack = PlaybackQueue::identity(item);
    }
    if (current["kind"] != "song" || PlaybackQueue::identity(current) != PlaybackQueue::identity(item)) {
        choose(item, false, frame["mode"] == "detail", change);
    }
    if (action == TrackAction::Details && !archiveOverviewActive) {
        frame["mode"] = "detail";
        emit modeRequested("detail");
        if (!wantsSongDetails) {
            loadSongWiki();
        }
        if (host->preference("detail-autoplay") == "on") {
            playDirectoryIndex(target);
        }
    } else if (action == TrackAction::Play) {
        playDirectoryIndex(target);
    }
    changed(change);
    return true;
}

void MusicLibrary::advanceArchiveTrackPage() {
    if (!directory || !archiveViewing()) {
        return;
    }
    const auto entry = m_archiveEntries.constFind(m_archiveKey);
    if (entry == m_archiveEntries.cend() || !entry->loaded || directoryLoading) {
        return;
    }
    const int lane = entry->lane;
    if (!m_archivePendingTrack) {
        // Request one page ahead while the existing rows can still be browsed.
        if (lane == 0 && !host->offline && api.provider == "netease" &&
            frame["mode"] == "archive" && !directoryInfo && !archiveOverviewActive &&
            isOnlineArchivePlaylist(entry->item) && directory->sortField == "none" &&
            !directory->sortDescending && !directory->songs.isEmpty() &&
            directory->index + ArchivePlaylistPageLookahead >= directory->songs.size() &&
            directory->cursor < directory->ids.size() &&
            directory->prefetchedCursor != directory->cursor) {
            directory->prefetchedCursor = directory->cursor;
            if (traceArchiveLoad()) {
                qInfo("archive_playlist_probe event=prefetch epoch=%lld request=0 songs=%lld cursor=%d current=1",
                      QDateTime::currentMSecsSinceEpoch(), static_cast<long long>(directory->songs.size()),
                      directory->cursor);
            }
            loadDirectoryPage();
        }
        return;
    }
    if (m_archivePendingTrack->key != m_archiveKey || (lane > 0 && sourceLoading()) ||
        (m_archivePendingTrack->playAll && entry->refreshing)) {
        return;
    }
    auto &pending = *m_archivePendingTrack;
    const auto count = int(directory->songs.size());
    const bool more = lane > 0 ? hasMore[lane] : directory->cursor < directory->ids.size();
    const int cursor = lane > 0 ? count : directory->cursor;
    if (pending.playAll && !pending.preferredTrack.isEmpty()) {
        const auto songs = directory->orderedSongs();
        const auto preferred = pending.preferredTrack;
        const auto index = archiveTrackPosition(songs, preferred);
        if (index >= 0 || directory->ids.contains(preferred["id"])) {
            m_archivePendingTrack.reset();
            if (index >= 0) {
                selectArchiveTrack(index, TrackAction::Preview, false);
            }
            const auto song = index >= 0 ? songs.at(index).toObject() : preferred;
            playDirectoryTrack(song, directorySource(), true);
            return;
        }
    }
    if (!pending.playAll && !pending.preferredTrack.isEmpty()) {
        const auto track = pending.preferredTrack;
        const auto index = archiveTrackPosition(directory->orderedSongs(), track);
        if (index >= 0) {
            const auto explicitSelection = pending.explicitSelection;
            m_archivePendingTrack.reset();
            selectArchiveTrack(index, TrackAction::Preview, false, explicitSelection);
            return;
        }
        if (pending.attemptedCursor == cursor) {
            m_archivePendingTrack.reset();
            return;
        }
        if (!more || !directory->ids.contains(track["id"])) {
            m_archivePendingTrack.reset();
            if (!directory->songs.isEmpty()) {
                archiveSelectTrack(directory->index, false);
            } else {
                choose({}, false, false);
            }
            status = QStringLiteral("歌单中找不到这首歌");
            changed();
            return;
        }
    } else if (!pending.playbackSong.isEmpty()) {
        if (!player.current.isEmpty() &&
            PlaybackQueue::identity(player.current) != PlaybackQueue::identity(pending.playbackSong)) {
            if (archivePlaybackSourceColumn() != pending.key) {
                m_archivePendingTrack.reset();
                return;
            }
            pending.playbackSong = player.current;
        }
        const auto song = pending.playbackSong;
        const bool followingPlayback = pending.followingPlayback;
        const int index = archiveTrackPosition(directory->orderedSongs(), song);
        if (index >= 0) {
            m_archivePendingTrack.reset();
            selectArchivePlaybackTrack(m_archiveKey, index, followingPlayback);
            return;
        }
        if (!more || pending.attemptedCursor == cursor ||
            (lane == 0 && !directory->ids.contains(song["id"]))) {
            m_archivePendingTrack.reset();
            selectArchivePlaybackFallback(song, followingPlayback);
            return;
        }
    } else {
        // 排序补页可能把新曲目插入当前项之前。用当前项的新位置重新计算目标。
        const auto index = pending.cyclic ? directory->index + pending.index : pending.index;
        if (index < count || !more) {
            const auto request = pending;
            m_archivePendingTrack.reset();
            if (count > 0 && selectArchiveTrack(index, request.action, request.cyclic, request.explicitSelection) &&
                request.playAll) {
                playDirectoryItems();
            }
            return;
        }
        if (pending.attemptedCursor == cursor) {
            m_archivePendingTrack.reset();
            return;
        }
    }
    pending.attemptedCursor = cursor;
    if (lane > 0) {
        loadMoreSource(lane);
    } else {
        loadDirectoryPage();
    }
}

bool MusicLibrary::archiveBack() {
    if (!directory && m_archiveEntries.contains(m_archiveKey)) {
        activateArchiveColumn(m_archiveKey);
        return true;
    }
    if (!archiveHasReturn()) {
        return false;
    }
    auto target = m_archiveReturnKey;
    const bool restore = target != m_archiveKey && m_archiveEntries.contains(target);
    if (!restore) {
        target = m_archiveLastRegularKey;
    }
    if (!m_archiveEntries.contains(target)) {
        target = m_archiveOrder.value(0);
    }
    m_archiveReturnDestination.clear();
    const int track = m_archiveReturnTrack;
    m_archiveReturnKey.clear();
    if (target.isEmpty()) {
        m_archiveKey.clear();
        directory.reset();
        directoryLoading = directoryInfo = false;
        ++m_directoryGeneration;
        choose({});
        return true;
    }
    activateArchiveColumn(target);
    if (restore) {
        archiveSelectTrack(track, false);
    }
    return true;
}

/**
 * 竖屏档案页只能展示歌曲列，不能落入按栏目枚举歌单的旧资料库视图。
 * 目录丢失而列条目仍在时，回到当前、最近或首个可用的歌曲列；成功恢复返回 true。
 */
bool MusicLibrary::restoreArchiveView() {
    if (!m_archiveInitialized || directory || archiveViewing() || m_archiveEntries.isEmpty()) {
        return false;
    }
    // 优先沿用用户所在列，其次是最近浏览的普通列，最后退回第一列。
    QString target = m_archiveKey;
    if (!m_archiveEntries.contains(target)) {
        target = m_archiveLastRegularKey;
    }
    if (!m_archiveEntries.contains(target)) {
        target = m_archiveOrder.value(0);
    }
    if (!m_archiveEntries.contains(target)) {
        return false;
    }
    activateArchiveColumn(target);
    return archiveViewing();
}

bool MusicLibrary::archiveHasReturn() const {
    return archiveViewing() && !m_archiveReturnDestination.isEmpty() &&
           m_archiveReturnDestination == m_archiveKey;
}

bool MusicLibrary::openArchiveCollection(QJsonObject item, bool play, bool fromDiscovery) {
    return openArchiveCollectionColumn(std::move(item), play, fromDiscovery ? DiscoverKey : QString{});
}

bool MusicLibrary::openSearchCollection(QJsonObject item) {
    if (item["kind"] != "album" && item["kind"] != "playlist") {
        return false;
    }
    return openArchiveCollectionColumn(std::move(item), false, SearchKey);
}

bool MusicLibrary::openSearchPlaylistTrack(const QJsonObject &song, const QString &playlistId) {
    if (song["kind"] != "song" || song["provider"].toString(provider) != provider || playlistId.isEmpty()) {
        return false;
    }
    const auto key = archiveItemKey({{"kind", "playlist"}, {"id", playlistId}});
    const auto cached = m_cachedSearchPlaylists.constFind(key);
    if (cached == m_cachedSearchPlaylists.cend() || !cached->songs.contains(song["id"].toString())) {
        return false;
    }
    return openArchiveCollectionColumn(cached->item, false, DiscoverKey, song);
}

bool MusicLibrary::openArchiveCollectionColumn(QJsonObject item, bool play, const QString &temporaryKey,
                                               const QJsonObject &previewSong) {
    if (!collectionItem(item)) {
        return false;
    }
    const auto key = archiveItemKey(item);
    if (key.isEmpty()) {
        return false;
    }
    const bool saved = m_archiveOrder.contains(key);
    if (!saved && temporaryKey.isEmpty()) {
        return false;
    }
    m_archiveInitialized = true;
    const auto &destination = saved ? key : temporaryKey;
    if (!temporaryKey.isEmpty() && m_archiveKey != destination) {
        m_archiveReturnDestination = destination;
        m_archiveReturnKey = m_archiveKey;
        m_archiveReturnTrack = archiveTrackIndex();
    }
    if (!saved) {
        auto &entry = m_archiveEntries[destination];
        if (archiveItemKey(entry.item) != key) {
            entry = ArchiveEntry{};
            entry.item = std::move(item);
        }
    }
    if (!previewSong.isEmpty()) {
        auto &entry = m_archiveEntries[destination];
        const auto indexed = m_searchCollections.constFind(key);
        if (!entry.loaded && !entry.loading && indexed != m_searchCollections.cend() &&
            (!indexed->ids.isEmpty() || !indexed->songs.isEmpty())) {
            if (!entry.folder) {
                entry.folder = std::make_shared<MusicDirectory>();
            }
            auto &folder = *entry.folder;
            folder.item = indexed->item;
            folder.ids = indexed->ids;
            folder.cursor = indexed->cursor;
            folder.updateSongs(folder.ids.isEmpty() ? indexed->songs : MusicData::ordered(folder.ids, indexed->songs),
                               folder.sortField);
            entry.loaded = true;
            entry.fetchedMs = ArchiveCollectionUnknownFetchMs;
            entry.retryState = ArchivePlaylistState::None;
        }
    }
    activateArchiveColumn(destination, play, false, Change::General, {}, false, previewSong);
    return true;
}

void MusicLibrary::openSongAlbum() {
    const auto albumId = current["albumID"].toString();
    if (current["kind"] != "song" || albumId.isEmpty()) {
        return;
    }
    auto album = MusicData::item("album", albumId, current["album"].toString(), current["artist"].toString(),
                                 provider);
    album["cover"] = current["cover"].toString();
    if (!openArchiveCollectionColumn(album, false, AlbumKey)) {
        enterDirectory(std::move(album));
    }
}

bool MusicLibrary::openArchiveSnapshot(QString title, QJsonArray songs, QJsonObject selected, bool play,
                                       bool fromDiscovery) {
    if (songs.isEmpty() || selected["kind"] != "song") {
        return false;
    }
    const int index = MusicData::indexOfId(songs, selected["id"].toString());
    if (index < 0) {
        return false;
    }
    m_archiveInitialized = true;
    const auto &key = fromDiscovery ? DiscoverKey : SearchKey;
    if (m_archiveKey != key) {
        m_archiveReturnDestination = key;
        m_archiveReturnKey = m_archiveKey;
        m_archiveReturnTrack = archiveTrackIndex();
    }
    auto folder = std::make_shared<MusicDirectory>();
    folder->item = {{"provider", provider},
                    {"kind", "playlist"},
                    {"virtual", true},
                    {"id", key},
                    {"key", key},
                    {"title", std::move(title)},
                    {"trackCount", int(songs.size())}};
    folder->songs = std::move(songs);
    folder->ids = songIds(folder->songs);
    folder->cursor = int(folder->ids.size());
    folder->index = index;
    m_archiveEntries[key] = ArchiveEntry{folder->item, folder, 0, true};
    activateArchiveColumn(key);
    return !play || archiveSelectTrack(index, true);
}

bool MusicLibrary::openDiscoveredSong(QString title, const QJsonArray &songs, const QJsonObject &song) {
    const auto existing = m_archiveEntries.value(DiscoverKey).folder;
    if (m_archiveKey == DiscoverKey && frame["mode"] == "detail" && existing &&
        existing->item["virtual"].toBool()) {
        // 在发现详情里打开另一个结果时，追加新唱片并保留旧唱片的落位。
        QSet<QString> known;
        for (const auto &value : existing->songs) {
            known.insert(PlaybackQueue::identity(value.toObject()));
        }
        for (const auto &value : songs) {
            if (!known.contains(PlaybackQueue::identity(value.toObject()))) {
                existing->songs.append(value);
                known.insert(PlaybackQueue::identity(value.toObject()));
            }
        }
        existing->ids = songIds(existing->songs);
        existing->cursor = int(existing->ids.size());
        existing->item["trackCount"] = existing->songs.size();
    } else if (!existing || existing->songs != songs || existing->item["title"] != title) {
        if (!openArchiveSnapshot(std::move(title), songs, song, false, true)) {
            return false;
        }
    } else {
        activateArchiveColumn(DiscoverKey, false, true);
    }
    const int index = MusicData::indexOfId(directory->orderedSongs(), song["id"].toString());
    if (!selectArchiveTrack(index, TrackAction::Preview, false)) {
        return false;
    }
    if (frame["mode"] != "detail") {
        frame["mode"] = "detail";
        emit modeRequested("detail");
    }
    if (!wantsSongDetails) {
        loadSongWiki();
    }
    playDirectoryTrack(song, QueueSource{.ids = songIds(songs), .items = songs}, true);
    return true;
}
