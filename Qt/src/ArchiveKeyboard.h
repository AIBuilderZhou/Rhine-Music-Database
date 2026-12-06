#pragma once

#include "MobileTarget.h"
#include <QStringView>

namespace ArchiveKeyboard {
inline constexpr bool VerticalCollections = !RHINE_MOBILE;

inline int trackStep(QStringView key) {
    if (key == (VerticalCollections ? u"ArrowLeft" : u"ArrowUp")) {
        return -1;
    }
    if (key == (VerticalCollections ? u"ArrowRight" : u"ArrowDown")) {
        return 1;
    }
    return 0;
}

inline int collectionStep(QStringView key) {
    if (key == (VerticalCollections ? u"ArrowUp" : u"ArrowLeft")) {
        return 1;
    }
    if (key == (VerticalCollections ? u"ArrowDown" : u"ArrowRight")) {
        return -1;
    }
    return 0;
}
}
