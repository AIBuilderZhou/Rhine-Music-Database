#pragma once

#include "render/ArchiveHudLabel.h"
#include <QCache>
#include <QColor>
#include <QHashFunctions>
#include <QImage>
#include <QList>
#include <QSize>
#include <QString>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <thread>
#include <variant>

class Glyphs;

// CPU-side archive texture preparation. The font owner outlives the worker.
class ArchiveTextureWorker {
  public:
    static constexpr int SpineWidth = 24;
    static constexpr int SpineHeight = 256;
    static constexpr int SpineColumns = 64;
    static constexpr int SpineRows = 8;
    static constexpr int NativeSpineScale = 4;

    struct SpineRequest {
        QString title;
        QColor color;
        int scaleQuarter = NativeSpineScale;
        bool operator==(const SpineRequest &) const = default;

        friend size_t qHash(const SpineRequest &request, size_t seed = 0) noexcept {
            return qHashMulti(seed, request.title, request.color.rgba(), request.scaleQuarter);
        }
    };

    ArchiveTextureWorker(const Glyphs &fontOwner, bool glass);
    ~ArchiveTextureWorker();

    void prefetchSpines(const QList<SpineRequest> &requests);
    void prefetchHud(const QList<ArchiveHudLabel::Content> &requests);
    QImage spine(const SpineRequest &request);
    QList<QImage> hud(const ArchiveHudLabel::Content &request);

    // Returns zero when the texture limit is smaller than the minimum atlas.
    static int spineScaleQuarter(QSize renderSize, QSize displaySize, int maxTextureDimension,
                                 bool lowDetail = false);
    static QSize spineTileSize(int scaleQuarter);
    static QImage paintSpine(Glyphs &glyphs, bool glass, const SpineRequest &request);
    static QList<QImage> paintHud(const ArchiveHudLabel::Content &request);

  private:
    struct HudRequest {
        ArchiveHudLabel::Content content;
        bool operator==(const HudRequest &) const = default;

        friend size_t qHash(const HudRequest &request, size_t seed = 0) noexcept {
            const auto &content = request.content;
            return qHashMulti(seed, content.title, content.count, content.position, content.kind,
                              content.playing);
        }
    };
    using Request = std::variant<SpineRequest, HudRequest>;

    void run(Glyphs &glyphs, bool glass);

    std::mutex mutex;
    std::condition_variable changed;
    QList<SpineRequest> pendingSpines;
    QList<HudRequest> pendingHud;
    std::optional<Request> active;
    bool stopping = false;
    // Keep the same byte budget even when a higher tier uses larger tiles.
    QCache<SpineRequest, QImage> readySpines{3 * 1024 * 1024};
    QCache<HudRequest, QList<QImage>> readyHud{12};
    std::thread worker;
};
