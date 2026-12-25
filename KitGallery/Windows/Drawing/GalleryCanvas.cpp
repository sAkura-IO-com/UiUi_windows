//
//  Created by ktiays on 2026/12/25.
//  Copyright (c) 2026 ktiays. All rights reserved.
//

#include "KitGallery/Darwin/KitGallery/Gallery/Drawing/GalleryCanvas.h"
#include "Scene/ImageContent.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

// The Windows gallery's drawing surface: a software 2D canvas at three pixels per point with a
// top-left origin, kept as premultiplied BGRA8, matching the browser's OffscreenCanvas and Android's
// Canvas.
namespace {

constexpr double kScale = 3.0;
constexpr int kSubsamples = 4;

struct Rgba {
    double red = 0;
    double green = 0;
    double blue = 0;
    double alpha = 1;
};

void blendPixel(std::vector<uint8_t> &pixels, size_t width, size_t x, size_t y, double red, double green, double blue, double alpha) {
    if (x >= width || alpha <= 0.0) {
        return;
    }
    alpha = std::clamp(alpha, 0.0, 1.0);
    red = std::clamp(red, 0.0, 1.0);
    green = std::clamp(green, 0.0, 1.0);
    blue = std::clamp(blue, 0.0, 1.0);
    uint8_t *dst = pixels.data() + (y * width + x) * 4;
    const double inverse = 1.0 - alpha;
    const double sr = red * alpha * 255.0;
    const double sg = green * alpha * 255.0;
    const double sb = blue * alpha * 255.0;
    const double sa = alpha * 255.0;
    dst[0] = static_cast<uint8_t>(std::lround(std::min(255.0, sb + dst[0] * inverse)));
    dst[1] = static_cast<uint8_t>(std::lround(std::min(255.0, sg + dst[1] * inverse)));
    dst[2] = static_cast<uint8_t>(std::lround(std::min(255.0, sr + dst[2] * inverse)));
    dst[3] = static_cast<uint8_t>(std::lround(std::min(255.0, sa + dst[3] * inverse)));
}

class SoftwareCanvas final : public GalleryCanvas {
    public:
    SoftwareCanvas(size_t width, size_t height) : width_(width), height_(height), pixels_(width * height * 4, 0) {}

    void fillRect(ipr::Rect rect, GalleryColor color) override {
        fill(false, rect, color);
    }

    void fillEllipse(ipr::Rect rect, GalleryColor color) override {
        fill(true, rect, color);
    }

    void drawImage(const std::shared_ptr<const uiui::Image> &image, ipr::Rect frame) override {
        if (!image || !image->source()) {
            return;
        }
        std::vector<uint8_t> source;
        const auto size = image->pixelSize();
        const auto sourceWidth = static_cast<size_t>(size.width);
        const auto sourceHeight = static_cast<size_t>(size.height);
        if (sourceWidth < 1 || sourceHeight < 1 ||
            !image->source()->rasterize(sourceWidth, sourceHeight, size, source) ||
            source.size() < sourceWidth * sourceHeight * 4) {
            return;
        }
        const double left = frame.origin.x * kScale;
        const double top = frame.origin.y * kScale;
        const double right = (frame.origin.x + frame.size.width) * kScale;
        const double bottom = (frame.origin.y + frame.size.height) * kScale;
        if (!(right > left) || !(bottom > top)) {
            return;
        }
        const int x0 = std::max(0, static_cast<int>(std::floor(left)));
        const int y0 = std::max(0, static_cast<int>(std::floor(top)));
        const int x1 = std::min(static_cast<int>(width_), static_cast<int>(std::ceil(right)));
        const int y1 = std::min(static_cast<int>(height_), static_cast<int>(std::ceil(bottom)));
        const double scaleX = static_cast<double>(sourceWidth) / (right - left);
        const double scaleY = static_cast<double>(sourceHeight) / (bottom - top);
        for (int y = y0; y < y1; ++y) {
            const double v = (static_cast<double>(y) + 0.5 - top) * scaleY - 0.5;
            const int v0 = static_cast<int>(std::floor(v));
            const double fv = v - v0;
            const int v0c = std::clamp(v0, 0, static_cast<int>(sourceHeight) - 1);
            const int v1c = std::clamp(v0 + 1, 0, static_cast<int>(sourceHeight) - 1);
            for (int x = x0; x < x1; ++x) {
                const double u = (static_cast<double>(x) + 0.5 - left) * scaleX - 0.5;
                const int u0 = static_cast<int>(std::floor(u));
                const double fu = u - u0;
                const int u0c = std::clamp(u0, 0, static_cast<int>(sourceWidth) - 1);
                const int u1c = std::clamp(u0 + 1, 0, static_cast<int>(sourceWidth) - 1);
                const uint8_t *p00 = source.data() + (static_cast<size_t>(v0c) * sourceWidth + u0c) * 4;
                const uint8_t *p10 = source.data() + (static_cast<size_t>(v0c) * sourceWidth + u1c) * 4;
                const uint8_t *p01 = source.data() + (static_cast<size_t>(v1c) * sourceWidth + u0c) * 4;
                const uint8_t *p11 = source.data() + (static_cast<size_t>(v1c) * sourceWidth + u1c) * 4;
                const double w00 = (1.0 - fu) * (1.0 - fv);
                const double w10 = fu * (1.0 - fv);
                const double w01 = (1.0 - fu) * fv;
                const double w11 = fu * fv;
                uint8_t premultiplied[4];
                for (int channel = 0; channel < 4; ++channel) {
                    premultiplied[channel] = static_cast<uint8_t>(std::lround(
                        p00[channel] * w00 + p10[channel] * w10 + p01[channel] * w01 + p11[channel] * w11
                    ));
                }
                blendPremultiplied(x, static_cast<size_t>(y), premultiplied);
            }
        }
    }

    std::vector<uint8_t> takePixels() {
        return std::move(pixels_);
    }

    private:
    void blendPremultiplied(int x, size_t y, const uint8_t premultiplied[4]) {
        uint8_t *dst = pixels_.data() + (y * width_ + static_cast<size_t>(x)) * 4;
        const double inverse = 1.0 - static_cast<double>(premultiplied[3]) / 255.0;
        for (int channel = 0; channel < 3; ++channel) {
            dst[channel] = static_cast<uint8_t>(std::lround(
                std::min(255.0, static_cast<double>(premultiplied[channel]) + dst[channel] * inverse)
            ));
        }
        dst[3] = static_cast<uint8_t>(std::lround(
            std::min(255.0, static_cast<double>(premultiplied[3]) + dst[3] * inverse)
        ));
    }

    void fill(bool ellipse, ipr::Rect rect, GalleryColor color) {
        const double left = rect.origin.x * kScale;
        const double top = rect.origin.y * kScale;
        const double right = (rect.origin.x + rect.size.width) * kScale;
        const double bottom = (rect.origin.y + rect.size.height) * kScale;
        if (!(right > left) || !(bottom > top)) {
            return;
        }
        const double centerX = (left + right) * 0.5;
        const double centerY = (top + bottom) * 0.5;
        const double radiusX = (right - left) * 0.5;
        const double radiusY = (bottom - top) * 0.5;
        const int x0 = std::max(0, static_cast<int>(std::floor(left)));
        const int y0 = std::max(0, static_cast<int>(std::floor(top)));
        const int x1 = std::min(static_cast<int>(width_), static_cast<int>(std::ceil(right)));
        const int y1 = std::min(static_cast<int>(height_), static_cast<int>(std::ceil(bottom)));
        for (int y = y0; y < y1; ++y) {
            for (int x = x0; x < x1; ++x) {
                int covered = 0;
                for (int sy = 0; sy < kSubsamples; ++sy) {
                    for (int sx = 0; sx < kSubsamples; ++sx) {
                        const double px = static_cast<double>(x) + (sx + 0.5) / kSubsamples;
                        const double py = static_cast<double>(y) + (sy + 0.5) / kSubsamples;
                        bool inside = px >= left && px < right && py >= top && py < bottom;
                        if (ellipse) {
                            const double nx = (px - centerX) / radiusX;
                            const double ny = (py - centerY) / radiusY;
                            inside = nx * nx + ny * ny <= 1.0;
                        }
                        if (inside) {
                            ++covered;
                        }
                    }
                }
                if (covered > 0) {
                    const double coverage = static_cast<double>(covered) / (kSubsamples * kSubsamples);
                    blendPixel(pixels_, width_, static_cast<size_t>(x), static_cast<size_t>(y), color.red, color.green, color.blue, color.alpha * coverage);
                }
            }
        }
    }

    size_t width_;
    size_t height_;
    std::vector<uint8_t> pixels_;
};

// Pixels drawn once: top-down rows of premultiplied BGRA8.
class PixelSource final : public ipr::ImageSource {
    public:
    PixelSource(size_t width, size_t height, std::vector<uint8_t> pixels)
        : width_(width), height_(height), pixels_(std::move(pixels)) {}

    ipr::Size pixelSize() const override {
        return {double(width_), double(height_)};
    }

    bool rasterize(
        size_t width, size_t height, ipr::Size contentSize, std::vector<uint8_t> &pixels
    ) const override {
        if (contentSize != pixelSize() || width < width_ || height < height_) {
            return false;
        }
        pixels.assign(width * height * 4, 0);
        for (size_t row = 0; row < height_; ++row) {
            std::memcpy(pixels.data() + row * width * 4, pixels_.data() + row * width_ * 4, width_ * 4);
        }
        return true;
    }

    private:
    size_t width_;
    size_t height_;
    std::vector<uint8_t> pixels_;
};
} // namespace

std::shared_ptr<ipr::ImageContent>
makeGalleryImageContent(ipr::Size size, const std::function<void(GalleryCanvas &)> &draw) {
    const auto width = static_cast<size_t>(std::max(1.0, std::ceil(size.width * kScale)));
    const auto height = static_cast<size_t>(std::max(1.0, std::ceil(size.height * kScale)));
    SoftwareCanvas canvas(width, height);
    if (draw) {
        draw(canvas);
    }
    auto result =
        std::make_shared<ipr::ImageContent>(std::make_shared<PixelSource>(width, height, canvas.takePixels()));
    result->setScale(kScale);
    return result;
}
