//
//  Created by ktiays on 2026/12/25.
//  Copyright (c) 2026 ktiays. All rights reserved.
//

#include "Typeset/Font.h"
#include "Typeset/Platform/Windows/WinFont.h"
#include "Typeset/Source/Validation.h"
#include <bit>
#include <cmath>
#include <mutex>
#include <stdexcept>
#include <unordered_map>

// The Windows build's fonts: DirectWrite faces. The system font is Segoe UI; named faces are looked
// up by PostScript name, full name or family name in the system font collection.
namespace typeset {
namespace {
double validPointSize(double pointSize) {
    if (!std::isfinite(pointSize) || pointSize <= 0 || pointSize > 16384) {
        throw std::invalid_argument("A font size must be finite, positive and at most 16384 points");
    }
    return pointSize;
}

FontWeight weightFromCSS(int cssWeight) {
    static constexpr FontWeight weights[] = {
        FontWeight::UltraLight,
        FontWeight::Thin,
        FontWeight::Light,
        FontWeight::Regular,
        FontWeight::Medium,
        FontWeight::Semibold,
        FontWeight::Bold,
        FontWeight::Heavy,
        FontWeight::Black,
    };
    FontWeight nearest = FontWeight::Regular;
    int distance = 100000;
    for (const auto weight : weights) {
        const int candidate = std::abs(detail::cssWeight(weight) - cssWeight);
        if (candidate < distance) {
            distance = candidate;
            nearest = weight;
        }
    }
    return nearest;
}

struct FontStorageKey {
    std::string family;
    uint64_t pointSizeBits = 0;
    FontWeight weight = FontWeight::Regular;
    bool italic = false;
    bool hasLeading = false;
    uint64_t leadingBits = 0;

    bool operator==(const FontStorageKey &) const = default;
};

struct FontStorageKeyHash {
    size_t operator()(const FontStorageKey &key) const noexcept {
        uint64_t hash = 14695981039346656037ULL;
        const auto mix = [&](uint64_t value) {
            hash ^= value;
            hash *= 1099511628211ULL;
        };
        mix(key.pointSizeBits);
        mix(static_cast<uint64_t>(key.weight));
        mix(static_cast<uint64_t>(key.italic ? 1 : 0));
        mix(static_cast<uint64_t>(key.hasLeading ? 1 : 0));
        mix(key.leadingBits);
        for (const char character : key.family) {
            mix(static_cast<unsigned char>(character));
        }
        return static_cast<size_t>(hash);
    }
};

uint64_t normalizedDoubleBits(double value) {
    return std::bit_cast<uint64_t>(value == 0.0 ? 0.0 : value);
}

std::shared_ptr<const Font::Storage> makeStorage(
    std::string family,
    double pointSize,
    FontWeight weight,
    bool italic,
    std::optional<double> leading = {}
) {
    const double validated = validPointSize(pointSize);
    const FontStorageKey key{
        family,
        normalizedDoubleBits(validated),
        weight,
        italic,
        leading.has_value(),
        leading ? normalizedDoubleBits(*leading) : 0,
    };
    static std::mutex mutex;
    static std::unordered_map<FontStorageKey, std::shared_ptr<const Font::Storage>, FontStorageKeyHash> cache;
    std::lock_guard lock(mutex);
    if (const auto found = cache.find(key); found != cache.end()) {
        return found->second;
    }
    if (cache.size() >= 256) {
        cache.clear();
    }
    auto storage = std::make_shared<Font::Storage>();
    storage->family = std::move(family);
    storage->pointSize = validated;
    storage->weight = weight;
    storage->italic = italic;
    storage->leading = leading;
    cache.emplace(key, storage);
    return storage;
}
} // namespace

Font::Font() : Font(system(17)) {}

Font::Font(std::shared_ptr<const Storage> storage) : storage_(std::move(storage)) {}

Font Font::system(double pointSize, FontWeight weight) {
    return Font(makeStorage({}, pointSize, weight, false));
}

std::optional<Font> Font::named(std::string_view postScriptName, double pointSize) {
    validPointSize(pointSize);
    const auto face = detail::win::findFace(postScriptName);
    if (!face) {
        return std::nullopt;
    }
    return Font(makeStorage(face->family, pointSize, weightFromCSS(face->weight), face->italic));
}

Font Font::withSize(double pointSize) const {
    return Font(makeStorage(storage_->family, pointSize, storage_->weight, storage_->italic));
}

Font Font::withWeight(FontWeight weight) const {
    return Font(makeStorage(storage_->family, storage_->pointSize, weight, storage_->italic, storage_->leading));
}

Font Font::withItalic() const {
    return Font(makeStorage(storage_->family, storage_->pointSize, storage_->weight, true, storage_->leading));
}

Font Font::withLeading(double leading) const {
    if (!std::isfinite(leading)) {
        throw std::invalid_argument("A font's leading must be finite");
    }
    return Font(makeStorage(storage_->family, storage_->pointSize, storage_->weight, storage_->italic, leading));
}

double Font::pointSize() const {
    return storage_->pointSize;
}

FontWeight Font::weight() const {
    return storage_->weight;
}

bool Font::isItalic() const {
    return storage_->italic;
}

std::string Font::familyName() const {
    const int font = storage_->font();
    std::string resolved = detail::win::fontFamily(font);
    return resolved.empty() ? storage_->family : resolved;
}

std::string Font::postScriptName() const {
    return detail::win::fontPostScriptName(storage_->font());
}

double Font::ascender() const {
    return storage_->fontMetrics().ascent;
}

double Font::descender() const {
    return -storage_->fontMetrics().descent;
}

double Font::leading() const {
    return storage_->leading.value_or(0);
}

double Font::capHeight() const {
    return storage_->fontMetrics().capHeight;
}

double Font::xHeight() const {
    return storage_->fontMetrics().xHeight;
}

double Font::lineHeight() const {
    return ascender() - descender();
}

bool Font::operator==(const Font &other) const {
    return storage_->family == other.storage_->family && storage_->pointSize == other.storage_->pointSize &&
           storage_->weight == other.storage_->weight && storage_->italic == other.storage_->italic &&
           storage_->leading == other.storage_->leading;
}

const void *Font::platformFont() const {
    return storage_.get();
}
} // namespace typeset
