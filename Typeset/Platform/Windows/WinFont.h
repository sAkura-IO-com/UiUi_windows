//
//  Created by ktiays on 2026/12/25.
//  Copyright (c) 2026 ktiays. All rights reserved.
//

#pragma once

#include "Typeset/Font.h"
#include "Typeset/Platform/Windows/WinText.h"
#include <optional>
#include <string>

namespace typeset {
namespace detail {
inline int cssWeight(FontWeight weight) {
    switch (weight) {
        case FontWeight::UltraLight:
            return 100;
        case FontWeight::Thin:
            return 200;
        case FontWeight::Light:
            return 300;
        case FontWeight::Regular:
            return 400;
        case FontWeight::Medium:
            return 500;
        case FontWeight::Semibold:
            return 600;
        case FontWeight::Bold:
            return 700;
        case FontWeight::Heavy:
            return 800;
        case FontWeight::Black:
            return 900;
    }
    return 400;
}
} // namespace detail

// A Windows font: the system UI family ("Segoe UI") or a named face, at a size, weight and slant,
// measured by DirectWrite. Metrics are read from the engine once, on first use.
struct Font::Storage {
    // The family of a named face; empty for the system UI family.
    std::string family;
    double pointSize = 17;
    FontWeight weight = FontWeight::Regular;
    bool italic = false;
    std::optional<double> leading;
    mutable int winFont = -1;
    mutable std::optional<detail::win::FontMetrics> metrics;

    int font() const {
        if (winFont < 0) {
            winFont = detail::win::fontIndex(family, pointSize, detail::cssWeight(weight), italic);
        }
        return winFont;
    }

    const detail::win::FontMetrics &fontMetrics() const {
        if (!metrics) {
            metrics = detail::win::fontMetrics(font());
        }
        return *metrics;
    }
};

namespace detail {
// The storage of a Windows font, which `platformFont()` exposes.
inline const Font::Storage &winFont(const Font &font) {
    return *static_cast<const Font::Storage *>(font.platformFont());
}
} // namespace detail
} // namespace typeset
