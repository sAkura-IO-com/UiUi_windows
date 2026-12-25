//
//  Created by ktiays on 2026/12/25.
//  Copyright (c) 2026 ktiays. All rights reserved.
//

#include "Typeset/Platform/Windows/WinText.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <d2d1.h>
#include <dwrite_2.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <vector>

// The Windows text engine: DirectWrite for fonts, measurement, segmentation and layout drawing,
// Direct2D drawing into a WIC bitmap for rasterization. A font description registers an
// IDWriteTextFormat pair (left-to-right and right-to-left reading order) once; measurement and
// segmentation results are cached by content. All platform objects are reached under one mutex.
namespace typeset::detail::win {
namespace {
using Microsoft::WRL::ComPtr;

constexpr size_t kMaxCachedTextLength = 128;
constexpr size_t kMeasureCacheSets = 1024;
constexpr size_t kSegmentCacheSets = 256;
constexpr wchar_t kSystemFamily[] = L"Segoe UI";
constexpr const char *kSystemFamilyUtf8 = "Segoe UI";
constexpr FLOAT kUnbounded = 1.0e7f;

std::wstring widen(std::string_view utf8) {
    if (utf8.empty()) {
        return {};
    }
    const int length = MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0
    );
    std::wstring result(static_cast<size_t>(std::max(0, length)), L'\0');
    if (length > 0) {
        MultiByteToWideChar(
            CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), result.data(), length
        );
    }
    return result;
}

std::string narrow(const wchar_t *text, size_t length) {
    if (!text || length == 0) {
        return {};
    }
    const int size = WideCharToMultiByte(
        CP_UTF8, 0, text, static_cast<int>(length), nullptr, 0, nullptr, nullptr
    );
    std::string result(static_cast<size_t>(std::max(0, size)), '\0');
    if (size > 0) {
        WideCharToMultiByte(
            CP_UTF8, 0, text, static_cast<int>(length), result.data(), size, nullptr, nullptr
        );
    }
    return result;
}

std::string narrow(const std::wstring &text) {
    return narrow(text.data(), text.size());
}

std::string localizedString(IDWriteLocalizedStrings *strings, UINT32 index = 0) {
    if (!strings || index >= strings->GetCount()) {
        return {};
    }
    UINT32 length = 0;
    if (FAILED(strings->GetStringLength(index, &length)) || length == 0) {
        return {};
    }
    std::wstring buffer(length + 1, L'\0');
    if (FAILED(strings->GetString(index, buffer.data(), length + 1))) {
        return {};
    }
    return narrow(buffer.data(), length);
}

// The en-us (or first) localized name of a font family, face or informational string list.
std::string localizedName(IDWriteLocalizedStrings *strings) {
    if (!strings || strings->GetCount() == 0) {
        return {};
    }
    UINT32 index = 0;
    BOOL exists = FALSE;
    if (SUCCEEDED(strings->FindLocaleName(L"en-us", &index, &exists)) && exists) {
        return localizedString(strings, index);
    }
    return localizedString(strings, 0);
}

void ensureCom() {
    thread_local bool initialized = false;
    if (!initialized) {
        initialized = true;
        const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        (void)hr;
    }
}

struct FontEntry {
    std::wstring family;
    std::string familyUtf8;
    std::string postScriptName;
    double pointSize = 17;
    int weight = 400;
    bool italic = false;
    ComPtr<IDWriteTextFormat> formatLtr;
    ComPtr<IDWriteTextFormat> formatRtl;
    FontMetrics metrics;
};

struct Engine {
    ComPtr<IDWriteFactory> dwrite;
    ComPtr<IDWriteFactory2> dwrite2;
    ComPtr<IDWriteFontFallback> fallback;
    ComPtr<ID2D1Factory> d2d;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IDWriteFontCollection> collection;
    std::vector<std::unique_ptr<FontEntry>> fonts;
    std::unordered_map<std::string, int> fontIndices;
    ComPtr<IDWriteTextFormat> segmentFormat;
    bool ready = false;
};

std::mutex &engineMutex() {
    static std::mutex value;
    return value;
}

HRESULT createFormat(
    Engine &engine,
    const std::wstring &family,
    DWRITE_FONT_WEIGHT weight,
    DWRITE_FONT_STYLE style,
    FLOAT pointSize,
    bool rightToLeft,
    ComPtr<IDWriteTextFormat> &out
) {
    ComPtr<IDWriteTextFormat> format;
    HRESULT hr = engine.dwrite->CreateTextFormat(
        family.c_str(),
        nullptr,
        weight,
        style,
        DWRITE_FONT_STRETCH_NORMAL,
        pointSize,
        L"en-us",
        &format
    );
    if (FAILED(hr)) {
        return hr;
    }
    format->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    format->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    const DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_NONE, 0, 0};
    format->SetTrimming(&trimming, nullptr);
    if (rightToLeft) {
        format->SetReadingDirection(DWRITE_READING_DIRECTION_RIGHT_TO_LEFT);
        // Trailing alignment is the left edge in a right-to-left paragraph: the run starts at x
        // and its glyphs are ordered right to left, as the browser's canvas draws it.
        format->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
    } else {
        format->SetReadingDirection(DWRITE_READING_DIRECTION_LEFT_TO_RIGHT);
        format->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    }
    ComPtr<IDWriteTextFormat1> format1;
    if (SUCCEEDED(format.As(&format1)) && engine.fallback) {
        format1->SetFontFallback(engine.fallback.Get());
    }
    out = std::move(format);
    return S_OK;
}

bool initializeEngine(Engine &engine) {
    ensureCom();
    if (FAILED(DWriteCreateFactory(
            DWRITE_FACTORY_TYPE_SHARED,
            __uuidof(IDWriteFactory),
            reinterpret_cast<IUnknown **>(engine.dwrite.GetAddressOf())
        ))) {
        return false;
    }
    engine.dwrite.As(&engine.dwrite2);
    if (engine.dwrite2) {
        engine.dwrite2->GetSystemFontFallback(&engine.fallback);
    }
    engine.dwrite->GetSystemFontCollection(&engine.collection, FALSE);
    if (FAILED(D2D1CreateFactory(
            D2D1_FACTORY_TYPE_SINGLE_THREADED,
            __uuidof(ID2D1Factory),
            nullptr,
            reinterpret_cast<void **>(engine.d2d.GetAddressOf())
        ))) {
        return false;
    }
    HRESULT hr = CoCreateInstance(
        CLSID_WICImagingFactory2,
        nullptr,
        CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(engine.wic.GetAddressOf())
    );
    if (FAILED(hr)) {
        hr = CoCreateInstance(
            CLSID_WICImagingFactory,
            nullptr,
            CLSCTX_INPROC_SERVER,
            IID_PPV_ARGS(engine.wic.GetAddressOf())
        );
    }
    if (FAILED(hr)) {
        return false;
    }
    createFormat(
        engine,
        kSystemFamily,
        DWRITE_FONT_WEIGHT_NORMAL,
        DWRITE_FONT_STYLE_NORMAL,
        17.0f,
        false,
        engine.segmentFormat
    );
    engine.ready = engine.segmentFormat != nullptr;
    return engine.ready;
}

// The engine, initialized on first use. The caller holds engineMutex().
Engine &engineLocked() {
    static Engine value;
    static std::once_flag once;
    std::call_once(once, [] { initializeEngine(value); });
    return value;
}

bool hasFamily(Engine &engine, const std::wstring &family) {
    if (!engine.collection) {
        return false;
    }
    UINT32 index = 0;
    BOOL exists = FALSE;
    if (SUCCEEDED(engine.collection->FindFamilyName(family.c_str(), &index, &exists)) && exists) {
        return true;
    }
    return false;
}

bool resolveFace(
    Engine &engine,
    const std::wstring &family,
    DWRITE_FONT_WEIGHT weight,
    DWRITE_FONT_STYLE style,
    ComPtr<IDWriteFontFace> &face,
    std::string &postScriptName
) {
    if (!engine.collection) {
        return false;
    }
    UINT32 familyIndex = 0;
    BOOL exists = FALSE;
    if (FAILED(engine.collection->FindFamilyName(family.c_str(), &familyIndex, &exists)) || !exists) {
        return false;
    }
    ComPtr<IDWriteFontFamily> fontFamily;
    if (FAILED(engine.collection->GetFontFamily(familyIndex, &fontFamily))) {
        return false;
    }
    ComPtr<IDWriteFont> font;
    if (FAILED(fontFamily->GetFirstMatchingFont(weight, DWRITE_FONT_STRETCH_NORMAL, style, &font))) {
        return false;
    }
    if (FAILED(font->CreateFontFace(&face))) {
        return false;
    }
    ComPtr<IDWriteLocalizedStrings> names;
    BOOL nameExists = FALSE;
    if (SUCCEEDED(font->GetInformationalStrings(
            DWRITE_INFORMATIONAL_STRING_POSTSCRIPT_NAME, &names, &nameExists
        )) &&
        nameExists) {
        postScriptName = localizedName(names.Get());
    }
    return true;
}

struct MeasureCacheEntry {
    uint64_t hash = 0;
    int font = -1;
    uint64_t kernBits = 0;
    std::u16string text;
    double width = 0;
    uint32_t stamp = 0;
};

struct SegmentCacheEntry {
    uint64_t hash = 0;
    std::u16string text;
    std::vector<uint8_t> flags;
    uint32_t stamp = 0;
};

uint64_t hashUTF16(uint64_t seed, const char16_t *text, size_t length) {
    uint64_t hash = seed;
    for (size_t index = 0; index < length; ++index) {
        hash ^= static_cast<uint64_t>(text[index]);
        hash *= 1099511628211ULL;
    }
    return hash;
}

uint64_t normalizedDoubleBits(double value) {
    return std::bit_cast<uint64_t>(value == 0.0 ? 0.0 : value);
}

bool textEquals(const std::u16string &cached, const char16_t *text, size_t length) {
    return cached.size() == length &&
           (length == 0 || std::memcmp(cached.data(), text, length * sizeof(char16_t)) == 0);
}

double measureUncached(Engine &engine, const FontEntry &entry, const char16_t *text, size_t length, double kern) {
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(engine.dwrite->CreateTextLayout(
            reinterpret_cast<const WCHAR *>(text),
            static_cast<UINT32>(length),
            entry.formatLtr.Get(),
            kUnbounded,
            kUnbounded,
            &layout
        ))) {
        return 0;
    }
    ComPtr<IDWriteTextLayout1> layout1;
    if (SUCCEEDED(layout.As(&layout1))) {
        const DWRITE_TEXT_RANGE range{0, static_cast<UINT32>(length)};
        layout1->SetPairKerning(TRUE, range);
        if (kern != 0.0) {
            layout1->SetCharacterSpacing(0, static_cast<FLOAT>(kern), 0, range);
        }
    }
    DWRITE_TEXT_METRICS metrics{};
    if (FAILED(layout->GetMetrics(&metrics))) {
        return 0;
    }
    return metrics.widthIncludingTrailingWhitespace;
}

std::vector<uint8_t> segmentUncached(Engine &engine, const char16_t *text, size_t length) {
    std::vector<uint8_t> flags(length + 1, 0);
    flags[0] |= GraphemeBoundary;
    flags[length] |= GraphemeBoundary;
    if (length == 0 || !engine.segmentFormat) {
        return flags;
    }
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(engine.dwrite->CreateTextLayout(
            reinterpret_cast<const WCHAR *>(text),
            static_cast<UINT32>(length),
            engine.segmentFormat.Get(),
            kUnbounded,
            kUnbounded,
            &layout
        ))) {
        return flags;
    }
    UINT32 count = 0;
    layout->GetClusterMetrics(nullptr, 0, &count);
    if (count == 0) {
        return flags;
    }
    std::vector<DWRITE_CLUSTER_METRICS> clusters(count);
    if (FAILED(layout->GetClusterMetrics(clusters.data(), count, &count))) {
        return flags;
    }
    size_t position = 0;
    for (UINT32 index = 0; index < count; ++index) {
        position += clusters[index].length;
        if (position > length) {
            break;
        }
        flags[position] |= GraphemeBoundary;
        if (position < length && clusters[index].canWrapLineAfter) {
            flags[position] |= LineBreakOpportunity;
        }
    }
    return flags;
}

// Compares PostScript names and family names without regard to case (ASCII names).
bool equalsIgnoreCase(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (size_t index = 0; index < a.size(); ++index) {
        char ca = a[index];
        char cb = b[index];
        if (ca >= 'A' && ca <= 'Z') {
            ca = static_cast<char>(ca - 'A' + 'a');
        }
        if (cb >= 'A' && cb <= 'Z') {
            cb = static_cast<char>(cb - 'A' + 'a');
        }
        if (ca != cb) {
            return false;
        }
    }
    return true;
}

struct FaceRecord {
    std::string family;
    std::string postScriptName;
    std::string fullName;
    int weight = 400;
    bool italic = false;
};

const std::vector<FaceRecord> &faceRecords(Engine &engine) {
    static std::vector<FaceRecord> records;
    static bool built = false;
    if (built || !engine.collection) {
        return records;
    }
    built = true;
    const UINT32 familyCount = engine.collection->GetFontFamilyCount();
    for (UINT32 familyIndex = 0; familyIndex < familyCount; ++familyIndex) {
        ComPtr<IDWriteFontFamily> family;
        if (FAILED(engine.collection->GetFontFamily(familyIndex, &family))) {
            continue;
        }
        ComPtr<IDWriteLocalizedStrings> familyNames;
        family->GetFamilyNames(&familyNames);
        const std::string familyName = localizedName(familyNames.Get());
        const UINT32 fontCount = family->GetFontCount();
        for (UINT32 fontIndex = 0; fontIndex < fontCount; ++fontIndex) {
            ComPtr<IDWriteFont> font;
            if (FAILED(family->GetFont(fontIndex, &font))) {
                continue;
            }
            ComPtr<IDWriteFontFace> face;
            if (FAILED(font->CreateFontFace(&face))) {
                continue;
            }
            FaceRecord record;
            record.family = familyName;
            record.weight = static_cast<int>(font->GetWeight());
            record.italic = font->GetStyle() != DWRITE_FONT_STYLE_NORMAL;
            ComPtr<IDWriteLocalizedStrings> names;
            BOOL exists = FALSE;
            if (SUCCEEDED(font->GetInformationalStrings(
                    DWRITE_INFORMATIONAL_STRING_POSTSCRIPT_NAME, &names, &exists
                )) &&
                exists) {
                record.postScriptName = localizedName(names.Get());
            }
            names.Reset();
            exists = FALSE;
            if (SUCCEEDED(font->GetInformationalStrings(
                    DWRITE_INFORMATIONAL_STRING_FULL_NAME, &names, &exists
                )) &&
                exists) {
                record.fullName = localizedName(names.Get());
            }
            records.push_back(std::move(record));
        }
    }
    return records;
}

// A region's render target and bitmap while text is drawn into it.
struct DrawState {
    std::mutex mutex;
    ComPtr<IWICBitmap> bitmap;
    ComPtr<ID2D1RenderTarget> target;
    size_t width = 0;
    size_t height = 0;
    double scale = 1;
    double originX = 0;
    double originY = 0;
};

DrawState &drawState() {
    static DrawState value;
    return value;
}

class LayoutRenderer final : public IDWriteTextRenderer {
public:
    LayoutRenderer(ID2D1RenderTarget *target, ID2D1Brush *brush, FLOAT offsetX, FLOAT offsetY)
        : target_(target), brush_(brush), offsetX_(offsetX), offsetY_(offsetY) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **object) override {
        if (!object) {
            return E_POINTER;
        }
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IDWritePixelSnapping) ||
            riid == __uuidof(IDWriteTextRenderer)) {
            *object = this;
            AddRef();
            return S_OK;
        }
        *object = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return static_cast<ULONG>(InterlockedIncrement(&references_));
    }

    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG remaining = static_cast<ULONG>(InterlockedDecrement(&references_));
        if (remaining == 0) {
            delete this;
        }
        return remaining;
    }

    HRESULT STDMETHODCALLTYPE IsPixelSnappingDisabled(void *, BOOL *isDisabled) override {
        if (isDisabled) {
            *isDisabled = TRUE;
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetCurrentTransform(void *, DWRITE_MATRIX *transform) override {
        if (transform) {
            *transform = DWRITE_MATRIX{1, 0, 0, 1, 0, 0};
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetPixelsPerDip(void *, FLOAT *pixelsPerDip) override {
        if (pixelsPerDip) {
            *pixelsPerDip = 1.0f;
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DrawGlyphRun(
        void *,
        FLOAT baselineOriginX,
        FLOAT baselineOriginY,
        DWRITE_MEASURING_MODE measuringMode,
        const DWRITE_GLYPH_RUN *glyphRun,
        const DWRITE_GLYPH_RUN_DESCRIPTION *,
        IUnknown *
    ) override {
        target_->DrawGlyphRun(
            D2D1::Point2F(baselineOriginX + offsetX_, baselineOriginY + offsetY_),
            glyphRun,
            brush_,
            measuringMode
        );
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DrawUnderline(
        void *, FLOAT, FLOAT, const DWRITE_UNDERLINE *, IUnknown *
    ) override {
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DrawStrikethrough(
        void *, FLOAT, FLOAT, const DWRITE_STRIKETHROUGH *, IUnknown *
    ) override {
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DrawInlineObject(void *, FLOAT, FLOAT, IDWriteInlineObject *, BOOL, BOOL, IUnknown *)
        override {
        return S_OK;
    }

private:
    ~LayoutRenderer() = default;

    ID2D1RenderTarget *target_ = nullptr;
    ID2D1Brush *brush_ = nullptr;
    FLOAT offsetX_ = 0;
    FLOAT offsetY_ = 0;
    LONG references_ = 1;
};
} // namespace

int fontIndex(const std::string &family, double pointSize, int weight, bool italic) {
    std::lock_guard lock(engineMutex());
    Engine &engine = engineLocked();
    if (!engine.ready) {
        return 0;
    }
    char key[128];
    const uint64_t sizeBits = normalizedDoubleBits(pointSize);
    const int written = std::snprintf(
        key,
        sizeof(key),
        "%d|%llu|%d|%d|",
        weight,
        static_cast<unsigned long long>(sizeBits),
        italic ? 1 : 0,
        static_cast<int>(family.size())
    );
    std::string lookup(key, static_cast<size_t>(std::max(0, written)));
    lookup += family;
    if (const auto found = engine.fontIndices.find(lookup); found != engine.fontIndices.end()) {
        return found->second;
    }
    auto entry = std::make_unique<FontEntry>();
    entry->pointSize = pointSize;
    entry->weight = weight;
    entry->italic = italic;
    std::wstring wanted = widen(family);
    if (wanted.empty() || !hasFamily(engine, wanted)) {
        wanted = kSystemFamily;
    }
    if (!hasFamily(engine, wanted)) {
        wanted.clear();
    }
    entry->family = wanted;
    entry->familyUtf8 = narrow(wanted);
    const auto dweight = static_cast<DWRITE_FONT_WEIGHT>(std::clamp(weight, 1, 999));
    const auto dstyle = italic ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL;
    createFormat(
        engine, wanted, dweight, dstyle, static_cast<FLOAT>(pointSize), false, entry->formatLtr
    );
    createFormat(
        engine, wanted, dweight, dstyle, static_cast<FLOAT>(pointSize), true, entry->formatRtl
    );
    if (!entry->formatLtr || !entry->formatRtl) {
        return 0;
    }
    ComPtr<IDWriteFontFace> face;
    if (resolveFace(engine, wanted, dweight, dstyle, face, entry->postScriptName) && face) {
        DWRITE_FONT_METRICS metrics{};
        face->GetMetrics(&metrics);
        const double em = metrics.designUnitsPerEm > 0 ? static_cast<double>(metrics.designUnitsPerEm) : 2048.0;
        const double scale = pointSize / em;
        entry->metrics.ascent = metrics.ascent * scale;
        entry->metrics.descent = metrics.descent * scale;
        entry->metrics.capHeight = metrics.capHeight * scale;
        entry->metrics.xHeight = metrics.xHeight * scale;
    }
    const int index = static_cast<int>(engine.fonts.size());
    engine.fonts.push_back(std::move(entry));
    engine.fontIndices.emplace(std::move(lookup), index);
    return index;
}

FontMetrics fontMetrics(int font) {
    std::lock_guard lock(engineMutex());
    Engine &engine = engineLocked();
    if (font < 0 || static_cast<size_t>(font) >= engine.fonts.size()) {
        return {};
    }
    return engine.fonts[static_cast<size_t>(font)]->metrics;
}

std::string fontFamily(int font) {
    std::lock_guard lock(engineMutex());
    Engine &engine = engineLocked();
    if (font < 0 || static_cast<size_t>(font) >= engine.fonts.size()) {
        return {};
    }
    return engine.fonts[static_cast<size_t>(font)]->familyUtf8;
}

std::string fontPostScriptName(int font) {
    std::lock_guard lock(engineMutex());
    Engine &engine = engineLocked();
    if (font < 0 || static_cast<size_t>(font) >= engine.fonts.size()) {
        return {};
    }
    return engine.fonts[static_cast<size_t>(font)]->postScriptName;
}

double measure(int font, const char16_t *text, size_t length, double kern) {
    if (length == 0) {
        return 0;
    }
    std::lock_guard lock(engineMutex());
    Engine &engine = engineLocked();
    if (!engine.ready || font < 0 || static_cast<size_t>(font) >= engine.fonts.size()) {
        return 0;
    }
    const FontEntry &entry = *engine.fonts[static_cast<size_t>(font)];
    if (length <= kMaxCachedTextLength) {
        static std::array<std::array<MeasureCacheEntry, 2>, kMeasureCacheSets> cache;
        static uint32_t clock = 0;
        const uint64_t kernBits = normalizedDoubleBits(kern);
        uint64_t hash = 14695981039346656037ULL;
        hash ^= static_cast<uint64_t>(font);
        hash *= 1099511628211ULL;
        hash ^= kernBits;
        hash *= 1099511628211ULL;
        hash = hashUTF16(hash, text, length);
        auto &ways = cache[hash & (kMeasureCacheSets - 1)];
        for (auto &item : ways) {
            if (item.stamp != 0 && item.hash == hash && item.font == font && item.kernBits == kernBits &&
                textEquals(item.text, text, length)) {
                item.stamp = ++clock;
                return item.width;
            }
        }
        const double width = measureUncached(engine, entry, text, length, kern);
        MeasureCacheEntry &victim = ways[0].stamp <= ways[1].stamp ? ways[0] : ways[1];
        victim.hash = hash;
        victim.font = font;
        victim.kernBits = kernBits;
        victim.text.assign(text, length);
        victim.width = width;
        victim.stamp = ++clock;
        return width;
    }
    return measureUncached(engine, entry, text, length, kern);
}

std::vector<uint8_t> segment(const char16_t *text, size_t length) {
    if (length == 0) {
        return {GraphemeBoundary};
    }
    std::lock_guard lock(engineMutex());
    Engine &engine = engineLocked();
    if (length <= kMaxCachedTextLength) {
        static std::array<std::array<SegmentCacheEntry, 2>, kSegmentCacheSets> cache;
        static uint32_t clock = 0;
        const uint64_t hash = hashUTF16(14695981039346656037ULL, text, length);
        auto &ways = cache[hash & (kSegmentCacheSets - 1)];
        for (auto &item : ways) {
            if (item.stamp != 0 && item.hash == hash && textEquals(item.text, text, length)) {
                item.stamp = ++clock;
                return item.flags;
            }
        }
        std::vector<uint8_t> flags = segmentUncached(engine, text, length);
        SegmentCacheEntry &victim = ways[0].stamp <= ways[1].stamp ? ways[0] : ways[1];
        victim.hash = hash;
        victim.text.assign(text, length);
        victim.flags = flags;
        victim.stamp = ++clock;
        return flags;
    }
    return segmentUncached(engine, text, length);
}

void beginDrawing(
    size_t width,
    size_t height,
    double scale,
    double originX,
    double originY,
    double clipWidth,
    double clipHeight
) {
    DrawState &draw = drawState();
    draw.mutex.lock();
    {
        std::lock_guard lock(engineMutex());
        Engine &engine = engineLocked();
        draw.bitmap.Reset();
        draw.target.Reset();
        if (engine.ready && width > 0 && height > 0 &&
            SUCCEEDED(engine.wic->CreateBitmap(
                static_cast<UINT>(width),
                static_cast<UINT>(height),
                GUID_WICPixelFormat32bppPBGRA,
                WICBitmapCacheOnLoad,
                &draw.bitmap
            ))) {
            const D2D1_RENDER_TARGET_PROPERTIES properties = D2D1::RenderTargetProperties(
                D2D1_RENDER_TARGET_TYPE_DEFAULT,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
                96.0f,
                96.0f
            );
            engine.d2d->CreateWicBitmapRenderTarget(draw.bitmap.Get(), properties, &draw.target);
        }
    }
    draw.width = width;
    draw.height = height;
    draw.scale = scale;
    draw.originX = originX;
    draw.originY = originY;
    if (!draw.target) {
        return;
    }
    draw.target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    draw.target->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    draw.target->BeginDraw();
    draw.target->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
    const D2D1_MATRIX_3X2_F transform =
        D2D1::Matrix3x2F::Scale(static_cast<FLOAT>(scale), static_cast<FLOAT>(scale)) *
        D2D1::Matrix3x2F::Translation(static_cast<FLOAT>(-originX), static_cast<FLOAT>(-originY));
    draw.target->SetTransform(transform);
    draw.target->PushAxisAlignedClip(
        D2D1::RectF(0.0f, 0.0f, static_cast<FLOAT>(clipWidth), static_cast<FLOAT>(clipHeight)),
        D2D1_ANTIALIAS_MODE_ALIASED
    );
}

void drawText(
    int font,
    const char16_t *text,
    size_t length,
    double kern,
    double x,
    double y,
    Color color,
    bool rightToLeft
) {
    if (length == 0) {
        return;
    }
    DrawState &draw = drawState();
    ComPtr<IDWriteTextLayout> layout;
    ComPtr<ID2D1SolidColorBrush> brush;
    {
        std::lock_guard lock(engineMutex());
        Engine &engine = engineLocked();
        if (!draw.target || !engine.ready || font < 0 || static_cast<size_t>(font) >= engine.fonts.size()) {
            return;
        }
        const FontEntry &entry = *engine.fonts[static_cast<size_t>(font)];
        if (FAILED(engine.dwrite->CreateTextLayout(
                reinterpret_cast<const WCHAR *>(text),
                static_cast<UINT32>(length),
                rightToLeft ? entry.formatRtl.Get() : entry.formatLtr.Get(),
                kUnbounded,
                kUnbounded,
                &layout
            ))) {
            return;
        }
        ComPtr<IDWriteTextLayout1> layout1;
        if (SUCCEEDED(layout.As(&layout1))) {
            const DWRITE_TEXT_RANGE range{0, static_cast<UINT32>(length)};
            layout1->SetPairKerning(TRUE, range);
            if (kern != 0.0) {
                layout1->SetCharacterSpacing(0, static_cast<FLOAT>(kern), 0, range);
            }
        }
        const auto channel = [](double value) {
            return static_cast<FLOAT>(std::clamp(value, 0.0, 1.0));
        };
        draw.target->CreateSolidColorBrush(
            D2D1::ColorF(
                channel(color.red), channel(color.green), channel(color.blue), channel(color.alpha)
            ),
            &brush
        );
    }
    if (!brush) {
        return;
    }
    // TextLayout draws with its baseline at y: the layout box's top-left sits one first-line
    // baseline above it.
    DWRITE_LINE_METRICS lineMetrics{};
    UINT32 lineCount = 0;
    layout->GetLineMetrics(&lineMetrics, 1, &lineCount);
    const FLOAT baseline = lineCount > 0 ? lineMetrics.baseline : 0.0f;
    ComPtr<LayoutRenderer> renderer(new LayoutRenderer(draw.target.Get(), brush.Get(), 0.0f, 0.0f));
    layout->Draw(
        nullptr, renderer.Get(), static_cast<FLOAT>(x), static_cast<FLOAT>(y - baseline)
    );
}

std::vector<uint8_t> finishDrawing(size_t width, size_t height) {
    DrawState &draw = drawState();
    std::vector<uint8_t> pixels(width * height * 4, 0);
    if (draw.target) {
        draw.target->EndDraw();
    }
    if (draw.bitmap && width > 0 && height > 0) {
        ComPtr<IWICBitmapLock> lock;
        if (SUCCEEDED(draw.bitmap->Lock(nullptr, WICBitmapLockRead, &lock)) && lock) {
            UINT stride = 0;
            UINT size = 0;
            BYTE *data = nullptr;
            if (SUCCEEDED(lock->GetStride(&stride)) && SUCCEEDED(lock->GetDataPointer(&size, &data)) &&
                data) {
                for (size_t row = 0; row < height; ++row) {
                    std::memcpy(
                        pixels.data() + row * width * 4,
                        data + static_cast<size_t>(row) * stride,
                        width * 4
                    );
                }
            }
        }
    }
    draw.target.Reset();
    draw.bitmap.Reset();
    draw.mutex.unlock();
    return pixels;
}

std::optional<FaceInfo> findFace(std::string_view name) {
    if (name.empty()) {
        return std::nullopt;
    }
    std::lock_guard lock(engineMutex());
    Engine &engine = engineLocked();
    const auto &records = faceRecords(engine);
    const FaceRecord *best = nullptr;
    int bestScore = 0;
    for (const FaceRecord &record : records) {
        int score = 0;
        if (equalsIgnoreCase(record.postScriptName, name) || equalsIgnoreCase(record.fullName, name)) {
            score = 3;
        } else if (equalsIgnoreCase(record.family, name)) {
            score = 1;
            // The regular upright face represents a family.
            if (!record.italic && record.weight == 400) {
                score = 2;
            } else if (!record.italic) {
                score = 2;
            }
        }
        if (score > bestScore) {
            bestScore = score;
            best = &record;
        }
    }
    if (!best) {
        return std::nullopt;
    }
    FaceInfo info;
    info.family = best->family;
    info.postScriptName = best->postScriptName;
    info.weight = best->weight;
    info.italic = best->italic;
    return info;
}

bool isRightToLeft(char32_t character) {
    return (character >= 0x0590 && character <= 0x08FF) || (character >= 0xFB1D && character <= 0xFDFF) ||
           (character >= 0xFE70 && character <= 0xFEFF) || (character >= 0x10800 && character <= 0x10FFF) ||
           (character >= 0x1E800 && character <= 0x1EFFF);
}

bool isLeftToRight(char32_t character) {
    if ((character >= 'A' && character <= 'Z') || (character >= 'a' && character <= 'z')) {
        return true;
    }
    // Letters of the other scripts, short of the punctuation, symbol and emoji blocks.
    return character >= 0x00C0 && !isRightToLeft(character) &&
           !(character >= 0x2000 && character <= 0x2BFF) && !(character >= 0x3000 && character <= 0x303F) &&
           !(character >= 0xFE00 && character <= 0xFE0F) && !(character >= 0x1F000 && character <= 0x1FFFF);
}
} // namespace typeset::detail::win
