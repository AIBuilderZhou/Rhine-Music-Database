#pragma once

#include "HudGlassSurface.h"
#include <QVector>
#include <functional>
#include <memory>
#include <optional>

class Glyphs;
class Host;
class QJsonObject;
class QString;
class QWindow;

// Apple 上屏窗口的原生覆盖层。原生导航回调复用 Qt 路由。
class AppleHudGlass {
  public:
    explicit AppleHudGlass(std::function<void(QString)> navigate = {});
    ~AppleHudGlass();

    bool prepare(QWindow *window);
    void clear();
    std::optional<double> bottomBarInset() const;
    void update(const HudGlassSurface &page, const HudGlassSurface &player, const HudGlassSurface &feedback,
                const QVector<HudGlassSurface> &surfaces, const QJsonObject &state, const QRectF &performancePanelBounds, Glyphs &glyphs,
                Host &host);

  private:
    struct State;
    std::unique_ptr<State> m_state;
};
