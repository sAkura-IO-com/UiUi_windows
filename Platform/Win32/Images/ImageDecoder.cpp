//
//  Created by ktiays on 2026/12/25.
//  Copyright (c) 2026 ktiays. All rights reserved.
//

#include "Source/Images/Internal/ImageDecoder.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <cmath>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>

// The Windows image decoder: WIC decodes PNG, JPEG, GIF, BMP and the other codecs installed with
// Windows into premultiplied BGRA8. As on the other platforms, pixels are taken as sRGB and
// embedded color profiles and gamma are ignored.
namespace uiui::detail {
namespace {
using Microsoft::WRL::ComPtr;

void ensureComInitialized() {
    thread_local bool initialized = false;
    if (!initialized) {
        initialized = true;
        (void)CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    }
}

ComPtr<IWICImagingFactory> createImagingFactory() {
    ensureComInitialized();
    ComPtr<IWICImagingFactory> factory;
    HRESULT hr = CoCreateInstance(
        CLSID_WICImagingFactory2, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(factory.GetAddressOf())
    );
    if (FAILED(hr)) {
        hr = CoCreateInstance(
            CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(factory.GetAddressOf())
        );
    }
    return factory;
}

// Decoded pixels: top-down rows of premultiplied BGRA8, matching the native image decoder format.
class DecodedImageSource final : public ipr::ImageSource {
    public:
    DecodedImageSource(size_t width, size_t height, bool opaque, std::vector<uint8_t> pixels)
        : width_(width), height_(height), opaque_(opaque), pixels_(std::move(pixels)) {}

    ipr::Size pixelSize() const override {
        return {double(width_), double(height_)};
    }

    bool isOpaque() const override {
        return opaque_;
    }

    bool rasterize(
        size_t width, size_t height, ipr::Size contentSize, std::vector<uint8_t> &pixels
    ) const override {
        if (contentSize != pixelSize() || width < width_ || height < height_ || width > SIZE_MAX / 4 ||
            height > SIZE_MAX / (width * 4)) {
            return false;
        }
        if (width == width_ && height == height_) {
            pixels = pixels_;
            return true;
        }
        pixels.assign(width * height * 4, 0);
        for (size_t y = 0; y < height_; ++y) {
            std::memcpy(pixels.data() + y * width * 4, pixels_.data() + y * width_ * 4, width_ * 4);
        }
        return true;
    }

    bool rasterizeRegion(ipr::Rect region, std::vector<uint8_t> &pixels) const override {
        if (!(region.origin.x >= 0) || !(region.origin.y >= 0) || !(region.size.width >= 1) ||
            !(region.size.height >= 1) || region.origin.x + region.size.width > double(width_) ||
            region.origin.y + region.size.height > double(height_) ||
            region.origin.x != std::floor(region.origin.x) || region.origin.y != std::floor(region.origin.y) ||
            region.size.width != std::floor(region.size.width) ||
            region.size.height != std::floor(region.size.height)) {
            return false;
        }
        const auto x = size_t(region.origin.x);
        const auto y = size_t(region.origin.y);
        const auto width = size_t(region.size.width);
        const auto height = size_t(region.size.height);
        pixels.resize(width * height * 4);
        for (size_t row = 0; row < height; ++row) {
            std::memcpy(
                pixels.data() + row * width * 4, pixels_.data() + ((y + row) * width_ + x) * 4, width * 4
            );
        }
        return true;
    }

    private:
    size_t width_;
    size_t height_;
    bool opaque_;
    std::vector<uint8_t> pixels_;
};
} // namespace

std::shared_ptr<const ipr::ImageSource> decodeImage(std::span<const uint8_t> data) {
    if (data.empty() || data.size() > 64 * 1024 * 1024) {
        return nullptr;
    }
    const ComPtr<IWICImagingFactory> factory = createImagingFactory();
    if (!factory) {
        return nullptr;
    }
    ComPtr<IWICStream> stream;
    if (FAILED(factory->CreateStream(&stream))) {
        return nullptr;
    }
    if (FAILED(stream->InitializeFromMemory(
            const_cast<BYTE *>(data.data()), static_cast<DWORD>(data.size())
        ))) {
        return nullptr;
    }
    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(factory->CreateDecoderFromStream(
            stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder
        ))) {
        return nullptr;
    }
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame))) {
        return nullptr;
    }
    UINT width = 0;
    UINT height = 0;
    if (FAILED(frame->GetSize(&width, &height)) || width == 0 || height == 0 ||
        double(width) * double(height) > 16 * 1024 * 1024) {
        return nullptr;
    }
    ComPtr<IWICFormatConverter> converter;
    if (FAILED(factory->CreateFormatConverter(&converter))) {
        return nullptr;
    }
    if (FAILED(converter->Initialize(
            frame.Get(),
            GUID_WICPixelFormat32bppPBGRA,
            WICBitmapDitherTypeNone,
            nullptr,
            0.0,
            WICBitmapPaletteTypeCustom
        ))) {
        return nullptr;
    }
    const size_t count = static_cast<size_t>(width) * static_cast<size_t>(height);
    std::vector<uint8_t> pixels(count * 4);
    if (FAILED(converter->CopyPixels(nullptr, width * 4, static_cast<UINT>(pixels.size()), pixels.data()))) {
        return nullptr;
    }
    bool opaque = true;
    for (size_t index = 0; index < count; ++index) {
        if (pixels[index * 4 + 3] != 255) {
            opaque = false;
            break;
        }
    }
    return std::make_shared<DecodedImageSource>(width, height, opaque, std::move(pixels));
}
} // namespace uiui::detail
