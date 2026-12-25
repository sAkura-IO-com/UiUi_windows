//
//  Created by ktiays on 2026/12/25.
//  Copyright (c) 2026 ktiays. All rights reserved.
//

// KitGallery on Windows: the split-view gallery (a split view with the component list in its sidebar,
// collapsing to the list's navigation stack in a narrow window) rendered by IPR's WebGPU backend into
// a native Win32 window. `--component=<name>` selects the initial component page, `--appearance=dark`
// or `--appearance=light` overrides the system appearance, `--width=<points>` and `--height=<points>`
// size the initial client area.

#include "KitGallery/Darwin/KitGallery/Gallery/GalleryScene.h"
#include "KitGallery/Darwin/KitGalleryIOS/Gallery/GalleryListViewController.h"
#include "Platform/Win32/include/UiUiWin32Host.h"
#include "Source/Resources/Internal/ResourceLocation.h"
#if !defined(NOMINMAX)
#define NOMINMAX
#endif
#if !defined(WIN32_LEAN_AND_MEAN)
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>

namespace uiui::detail {
std::span<const uint8_t> kitGalleryResourceArchive();
}

namespace {
std::string narrow(const wchar_t *text) {
    if (!text) {
        return {};
    }
    const int length = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (length <= 1) {
        return {};
    }
    std::string result(static_cast<size_t>(length - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, result.data(), length - 1, nullptr, nullptr);
    return result;
}

std::optional<size_t> componentNamed(std::string_view name) {
    if (name.empty()) {
        return std::nullopt;
    }
    for (size_t component = 0; component < galleryComponentCount(); ++component) {
        if (galleryComponentName(component) == name) {
            return component;
        }
    }
    return std::nullopt;
}
} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    uiui::Win32Host::Options options;
    options.windowTitle = L"UIKit Gallery";

    std::optional<size_t> requestedComponent;
    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int index = 1; index < argc && argv; ++index) {
        const std::string argument = narrow(argv[index]);
        constexpr std::string_view componentPrefix = "--component=";
        constexpr std::string_view appearancePrefix = "--appearance=";
        constexpr std::string_view widthPrefix = "--width=";
        constexpr std::string_view heightPrefix = "--height=";
        if (argument.rfind(componentPrefix, 0) == 0) {
            requestedComponent = componentNamed(argument.substr(componentPrefix.size()));
        } else if (argument == "--component" && index + 1 < argc) {
            requestedComponent = componentNamed(narrow(argv[index + 1]));
            ++index;
        } else if (argument.rfind(appearancePrefix, 0) == 0) {
            const std::string value = argument.substr(appearancePrefix.size());
            if (value == "dark") {
                options.appearanceOverride = uiui::UserInterfaceStyle::Dark;
            } else if (value == "light") {
                options.appearanceOverride = uiui::UserInterfaceStyle::Light;
            }
        } else if (argument.rfind(widthPrefix, 0) == 0) {
            const int width = std::atoi(argument.c_str() + widthPrefix.size());
            if (width >= 320) {
                options.width = width;
            }
        } else if (argument.rfind(heightPrefix, 0) == 0) {
            const int height = std::atoi(argument.c_str() + heightPrefix.size());
            if (height >= 480) {
                options.height = height;
            }
        }
    }
    if (argv) {
        LocalFree(argv);
    }

    uiui::detail::registerEmbeddedResource("KitGallery.resources", uiui::detail::kitGalleryResourceArchive());
    const auto host = uiui::Win32Host::start(options, [&requestedComponent] {
        auto split = makeGallerySplitViewController(requestedComponent);
        if (const auto navigation = std::dynamic_pointer_cast<uiui::NavigationController>(
                split->viewController(uiui::SplitViewController::Column::Primary)
            )) {
            if (!navigation->viewControllers().empty()) {
                navigation->viewControllers().front()->setTitle("UIKit Gallery");
            }
        }
        return split;
    });
    return host->run();
}
