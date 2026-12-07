#pragma once

#include <QJsonArray>
#include <QRectF>
#include <QString>
#include <optional>

struct GlassPlayPose {
    double pauseMix = 0.;
    double scale = 1.;
    double opacity = 1.;
    bool operator==(const GlassPlayPose &) const = default;
};

struct HudGlassTabBar {
    int selectedIndex = -1;
    QString title;
    QString subtitle;
    QString cover;
    bool hasTrack = false;
    bool playing = false;
    bool loading = false;
    std::optional<GlassPlayPose> playPose;
    bool presented = true;
    QString displayTitle() const {
        return title.isEmpty() ? QStringLiteral("未在播放") : title;
    }
    const char *playSymbol() const {
        if (loading) {
            return "ellipsis";
        }
        const bool showPause = playPose ? playPose->pauseMix >= .5 : playing;
        return showPause ? "pause.fill" : "play.fill";
    }
    const char *playLabel() const {
        if (loading) {
            return "正在载入";
        }
        return playing ? "暂停" : "播放";
    }
    bool operator==(const HudGlassTabBar &) const = default;
};

namespace HudGlassMiniPlayer {
inline constexpr double ArtworkWidth = 32.;
inline constexpr double LeadingInset = 14.;
}

struct HudGlassSurface {
    QRectF bounds;
    double cornerRadius = 0;
    QJsonArray commands;
    QRectF progressBounds;
    QJsonArray progressCommands;
    double opacity = 1.;
    double offsetY = 0.;
    bool acceptsInput = true;
    std::optional<HudGlassTabBar> tabBar;
    bool departing = false;
};

struct HudGlassTab {
    const char *route;
    const char *title;
    const char *symbol;
};

inline constexpr HudGlassTab hudGlassTabs[] = {
    {"home", "资料库", "music.note.square.stack.fill"},
    {"discover", "发现", "safari"},
    {"search", "搜索", "magnifyingglass"},
    {"settings", "设置", "slider.horizontal.3"},
};
