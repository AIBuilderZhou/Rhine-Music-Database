#pragma once

#include "MobileTarget.h"
#include <QStringView>

namespace ArchiveKeyboard {
inline constexpr bool DefaultVerticalCollections = !RHINE_MOBILE;
inline constexpr auto PreferenceKey = "archive-arrow-keys";
inline constexpr auto VerticalCollectionsValue = "vertical-collections";
inline constexpr auto VerticalTracksValue = "vertical-tracks";

inline bool verticalCollections(QStringView preference) {
    if (preference == u"vertical-collections") {
        return true;
    }
    if (preference == u"vertical-tracks") {
        return false;
    }
    return DefaultVerticalCollections;
}

inline int trackStep(QStringView key, bool verticalCollections = DefaultVerticalCollections) {
    if (key == (verticalCollections ? u"ArrowLeft" : u"ArrowUp")) {
        return -1;
    }
    if (key == (verticalCollections ? u"ArrowRight" : u"ArrowDown")) {
        return 1;
    }
    return 0;
}

inline int collectionStep(QStringView key, bool verticalCollections = DefaultVerticalCollections,
                          bool fromGamepad = false) {
    const int direction = verticalCollections && !fromGamepad ? -1 : 1;
    if (key == (verticalCollections ? u"ArrowUp" : u"ArrowLeft")) {
        return direction;
    }
    return key == (verticalCollections ? u"ArrowDown" : u"ArrowRight") ? -direction : 0;
}
}
