//
//  Created by ktiays on 2026/12/25.
//  Copyright (c) 2026 ktiays. All rights reserved.
//

#include "Source/Resources/Internal/ResourceLocation.h"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <string>

// A Windows application registers its archives (KitGallery.resources, or UiUi.resources compiled
// into static storage for the system symbols) under their resource names, and a plain executable
// finds archives placed beside itself, as the native tests do.
namespace uiui::detail {
#if defined(UIUI_WIN32_SYSTEM_RESOURCES)
std::span<const uint8_t> win32SystemResourceArchive();
#endif

std::optional<std::filesystem::path> mainResourceDirectory() {
    return std::nullopt;
}

std::optional<std::filesystem::path> executableDirectory() {
    std::wstring buffer(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length == 0 || length >= buffer.size()) {
        return std::nullopt;
    }
    buffer.resize(length);
    return std::filesystem::path(buffer).parent_path();
}

std::span<const uint8_t> platformEmbeddedResource(std::string_view name) {
#if defined(UIUI_WIN32_SYSTEM_RESOURCES)
    if (name == "UiUi.resources") {
        return win32SystemResourceArchive();
    }
#else
    (void)name;
#endif
    return {};
}
} // namespace uiui::detail
