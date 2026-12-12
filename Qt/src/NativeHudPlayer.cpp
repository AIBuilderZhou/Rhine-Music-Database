#include "NativeHud.h"
#include "DiscoverArtwork.h"
#include "GlassPlayerBar.h"
#include "MusicData.h"
#include "PlayerBar.h"
#include "PlaybackQueueCard.h"
#include <algorithm>

void NativeHud::setDesktopPlayerViewport(double windowHeight, double screenHeight) {
    if (windowHeight <= 0. || screenHeight <= 0.) {
        m_desktopPlayerHeight.reset();
        return;
    }
    const double height = std::clamp(windowHeight * .088, screenHeight * .07, screenHeight * .083);
    m_desktopPlayerHeight = height * 1080. / windowHeight;
}

double NativeHud::desktopPlayerTop() const {
    if (!m_desktopPlayerHeight || m_responsive.compact()) {
        return 1080. - PlayerBar::RowHeight;
    }
    const double inset = frame["glassCase"].toBool() ? GlassPlayerBar::EdgeInset : 0.;
    return 1080. - inset - *m_desktopPlayerHeight;
}

/** 适配播放业务快照；状态栏组件不感知账号、歌词页面或播放器生命周期。 */
void NativeHud::playerBar(double width) {
    const auto &player = m_music->player;
    PlayerBar::State state;
    state.title = player.current.value("title").toString();
    state.artist = player.current.value("artist").toString();
    state.album = player.current.value("album").toString();
    state.cover = player.coverImage;
    state.status = player.status;
    state.mode = player.mode;
    state.positionMs = player.state["position"].toDouble();
    state.durationMs = player.state["duration"].toDouble();
    state.volume = player.state["volume"].toDouble();
    state.playing = player.state["playing"].toBool();
    state.loading = player.loading;
    const bool glass = frame["glassCase"].toBool() && (!m_responsive.compact() || dark);
    if (glass) {
        state.glassPlayPose = m_glassPlayMotion.update(state.playing, lastTime, reduced || state.loading);
    } else {
        m_glassPlayMotion = {};
    }
    // 播放状态翻转时从当前形态（可能正处在上一次过渡中途）开始新的变形；减少动态效果时直接跳到终点。
    if (!m_playMorphReady || reduced || frame["glassCase"].toBool()) {
        m_playMorphReady = true;
        m_playMorphTarget = state.playing;
        m_playMorphFrom = state.playing ? 1 : 0;
        m_playMorphStart = -1;
    } else if (state.playing != m_playMorphTarget) {
        m_playMorphFrom = playMorph(lastTime);
        m_playMorphTarget = state.playing;
        m_playMorphStart = lastTime;
    }
    state.playMorph = playMorph(lastTime);
    state.boxedPlayButton = m_boxedPlayButton;
    state.failed = player.failed;
    state.hasTrack = !player.current.isEmpty();
    const auto liked = m_music->songLiked(player.current);
    state.liked = liked.value_or(false);
    state.likeKnown = liked.has_value();
    state.canLike = state.hasTrack && (m_music->isSiren() || !m_music->uid.isEmpty()) &&
                    !m_music->writeLoading && m_music->canMutate("/like") &&
                    player.current.value("provider").toString(m_music->provider) == m_music->provider;
    state.seekable = player.state["seekable"].toBool();
    state.applicationVolume = PlatformFeatures::ApplicationVolume;
    state.musicVideo = PlatformFeatures::MusicVideo;
    state.sleepTimerActive = m_sleepTimer.active();
    state.sleepTimerWaitingTrack = m_sleepTimer.waitingForTrackEnd();
    state.sleepTimerAnimTime = reduced ? -1. : lastTime;
    state.sleepTimerLabel = m_sleepTimer.badgeText();
    state.overflowWasOpen = playerOverflowBounds.has_value();
    playerOverflowBounds.reset();
    playerOverflowTrigger.reset();
    state.overflowPointer = playerOverflowPointer;
    if (m_responsive.compact()) {
        playerOverflowPointer.reset();
        m_responsive.setPlayer(state);
        return;
    }
    if (m_playerAlbumTitle != state.album) {
        m_playerAlbumTitle = state.album;
        m_playerAlbumChanged = lastTime;
    }
    if (!reduced && modal.isEmpty()) {
        state.albumScrollTime = std::max(0., lastTime - m_playerAlbumChanged);
    }
    m_glassPlayerActive = frame["glassCase"].toBool();
    const double inset = m_glassPlayerActive ? GlassPlayerBar::EdgeInset : 0.;
    const double height = m_desktopPlayerHeight.value_or(m_glassPlayerActive ? GlassPlayerBar::RowHeight
                                                                             : PlayerBar::RowHeight);
    const QRectF bounds(inset, 1080. - inset - height, width - 2. * inset, height);
    m_glassSeekMotion.sample(lastTime);
    const bool appleGlass = m_glassPlayerActive && m_glassBackend == GlassBackend::Apple;
    const bool frosted = m_glassPlayerActive && m_glassBackend == GlassBackend::Frosted;
    const auto drawing = m_glassPlayerActive
                             ? GlassPlayerBar::render(state, bounds, dark, *m_glyphs,
                                                      appleGlass ? &glassPlayerSurface : nullptr,
                                                      m_glassSeekMotion.opacity, frosted)
                             : PlayerBar::render(state, bounds, dark, *m_glyphs);
    m_playerAlbumMarqueeActive = drawing.albumScrolling;
    if (frosted) {
        paintFrostedPanel(bounds, GlassPlayerBar::CornerRadius, GlassPlayerBar::FrostedOpacity);
    }
    if (!appleGlass) {
        for (const auto &command : drawing.commands) {
            commands.append(command);
        }
    }
    for (const auto &target : drawing.hits) {
        hits.append(target);
    }
    for (const auto &command : drawing.overflowCommands) {
        commands.append(command);
    }
    playerBounds = drawing.inputBounds;
    playerOverflowBounds = drawing.overflowBounds;
    playerOverflowTrigger = drawing.overflowTrigger;
    if (!playerOverflowBounds) {
        playerOverflowPointer.reset();
    }
    playerSeekRect = drawing.seek;
    playerVolumeRect = drawing.volume;
}

bool NativeHud::setGlassSeekExpanded(bool expanded) {
    const bool hasSeek = playerSeekRect.has_value() ||
                         (m_responsive.compact() && !state().value("seek").isNull());
    expanded = expanded && m_glassPlayerActive && hasSeek;
    if (m_glassSeekExpanded == expanded) {
        return false;
    }
    m_glassSeekExpanded = expanded;
    m_glassSeekMotion.set(expanded, lastTime, reduced, .13, .16);
    return true;
}

/** 播放键形态 0..1，smoothstep 缓动；静止时直接返回目标端点。 */
double NativeHud::playMorph(double time) const {
    const double target = m_playMorphTarget ? 1 : 0;
    if (m_playMorphStart < 0) {
        return target;
    }
    const double progress = std::clamp((time - m_playMorphStart) / PlayMorphDuration, 0.0, 1.0);
    const double eased = progress * progress * (3 - 2 * progress);
    return m_playMorphFrom + (target - m_playMorphFrom) * eased;
}

/** 队列面板 */
void NativeHud::playerPanel(double x, double y, double width) {
    const auto &player = m_music->player;
    if (!m_queueArtwork) {
        m_queueArtwork = new DiscoverArtwork(m_host, this, CoverThumbnailDimension);
    }
    m_queueArtwork->show(m_music->provider + ":" + QString::number(m_music->accountGeneration()) + ":queue",
                         {});
    queueOffset = std::clamp(queueOffset, 0, PlaybackQueueCard::maximumOffset(player.queue.size()));
    PlaybackQueueCard::Model model;
    model.bounds = {x, y, width, 836};
    model.tracks = player.queue.items();
    model.current = player.current;
    model.cover = player.coverImage;
    model.mode = player.mode;
    model.status = player.status;
    model.currentIndex = player.queue.indexOf(player.current);
    model.offset = queueOffset;
    model.playing = player.state["playing"].toBool();
    model.dark = dark || frame["glassCase"].toBool();
    model.glass = frame["glassCase"].toBool();
    model.image = [this](QString url) { return m_queueArtwork ? m_queueArtwork->image(url) : QString(); };
    PlaybackQueueCard::Canvas canvas;
    canvas.fill = [this](double left, double top, double w, double h, QJsonArray color) {
        fill(left, top, w, h, color);
    };
    canvas.text = [this](QString value, double left, double top, double size, QString weight,
                         QJsonArray color) { text(value, left, top, size, weight, 0, color); };
    canvas.fit = [this](QString value, double size, double w, QString weight) {
        return fit(value, size, w, weight);
    };
    canvas.hit = [this](double left, double top, double w, double h, QString action, QString label) {
        hit(left, top, w, h, action, label);
    };
    canvas.image = [this](QString key, double left, double top, double w, double h) {
        // 队列卡片已把歌曲 URL 解析为 Host 缓存键，这里直接提交给 Canvas 取样。
        image(key, left, top, w, h);
    };
    m_queueScrollRail = player.queue.size() > PlaybackQueueCard::VisibleRows
                            ? PlaybackQueueCard::scrollRail(model)
                            : QRectF();
    m_queueScrollThumb = QRectF();
    if (!m_queueScrollRail.isEmpty()) {
        const int count = int(player.queue.size());
        const int reach = PlaybackQueueCard::maximumOffset(count);
        const double thumbHeight = std::clamp(
            m_queueScrollRail.height() * PlaybackQueueCard::VisibleRows / double(count), 28., 40.);
        const double travel = reach > 0 ? std::clamp(double(queueOffset) / reach, 0., 1.) : 0.;
        m_queueScrollThumb =
            QRectF(m_queueScrollRail.x(),
                   m_queueScrollRail.top() + travel * (m_queueScrollRail.height() - thumbHeight),
                   m_queueScrollRail.width(), thumbHeight);
    }
    if (m_responsive.compact()) {
        m_responsive.setQueue(model);
        return;
    }
    PlaybackQueueCard::paint(model, canvas);
}

void NativeHud::scrollQueueRailTo(double y) {
    const int count = int(m_music->player.queue.size());
    const int reach = PlaybackQueueCard::maximumOffset(count);
    if (m_queueScrollRail.isEmpty() || count <= PlaybackQueueCard::VisibleRows || reach <= 0) {
        return;
    }
    const double fraction =
        std::clamp((y - m_queueScrollRail.top()) /
                       std::max(1., m_queueScrollRail.height() - m_queueScrollThumb.height()),
                   0., 1.);
    queueOffset = std::clamp(int(std::lround(fraction * reach)), 0, reach);
}
