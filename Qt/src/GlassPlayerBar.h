#pragma once

#include "HudGlassSurface.h"
#include "PlayerBar.h"

namespace GlassPlayerBar {
constexpr double EdgeInset = 12.;
constexpr double RowHeight = 82.;
constexpr double CornerRadius = 33. * RowHeight / PlayerBar::RowHeight;
constexpr double FrostedOpacity = .79;
constexpr double PlayHeight = 36.4;
constexpr double SkipHeight = 23.4;

class PlayMotion {
  public:
    GlassPlayPose update(bool playing, double time, bool snap);
    bool active(double time) const;

  private:
    GlassPlayPose sample(double time) const;
    std::optional<bool> m_target;
    GlassPlayPose m_from;
    double m_start = -1.;
};

void appendSkipIcon(QJsonArray &commands, QPointF center, double height, double direction,
                    const QJsonArray &color);
void appendPlayIcon(QJsonArray &commands, QPointF center, double height, const PlayerBar::State &state,
                    const QJsonArray &color);

PlayerBar::Drawing render(const PlayerBar::State &state, const QRectF &row, bool dark, Glyphs &glyphs,
                          HudGlassSurface *nativeSurface, double focus, bool frosted);
}
