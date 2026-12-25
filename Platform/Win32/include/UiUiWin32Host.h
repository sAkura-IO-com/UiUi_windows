//
//  Created by ktiays on 2026/12/25.
//  Copyright (c) 2026 ktiays. All rights reserved.
//

#pragma once

#include "UiUi/Application/Window.h"
#include "UiUi/Application/WindowScene.h"
#include "UiUi/Controllers/ViewController.h"
#include <webgpu/webgpu.h>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace uiui {
class HomeGrabberView;

// The native Windows host: connects a WindowScene to a Win32 window through IPR's WebGPU renderer
// (Dawn over D3D12).
//
// The host creates a per-monitor DPI aware top-level window and follows its client size and DPI: the
// scene's bounds are the client area in points (physical pixels divided by the display scale) and the
// swapchain is configured at the physical pixel size. A WebGPU device is requested on start and
// arrives during the message loop; updates and rendering run on a display-cadence timer that pauses
// while nothing is pending and wakes on input, redraw requests, resizes and environment changes.
//
// Mouse, touch and pen pointers become digitizer frames of every contact down, with the same rules as
// the browser host: a primary mouse button press while UiUi does not draw the pointer simulates a
// touch (so click-and-drag scrolls and drags as a finger does), other buttons stay pointer presses.
// Hover is reported while no button is down; leaving the window reports an exited hover. The wheel
// becomes scroll phases through the same wheel interpreter as the browser host (a notched wheel is a
// discrete scroll, a precision touchpad's fractional wheel a continuous one, Control+wheel a pinch).
// Keys map to UiUi's key codes with the typed characters translated through the active keyboard
// layout.
//
// The scene's requests are honoured as the browser host does:
// - WindowScene::setPrefersDrawnPointer: while set (and the pointer is a mouse or pen) the host hides
//   the system cursor and turns on WindowScene::setDrawsPointer(true); a touch turns it off again.
// - WindowScene::setPrefersPointerLocked: the cursor is captured, clipped to the client area and
//   re-centred; mouse movements move a virtual pointer clamped to the window and reported as the
//   pointer's location, and WindowScene::setPointerLocked reports the state.
//
// The host reads the system's light/dark app theme (or Options::appearanceOverride) and applies the
// host's safe area insets and display corner radius to the scene.
class Win32Host final {
    public:
    struct Options {
        // The window title.
        std::wstring windowTitle = L"UIKit Gallery";
        // The initial client size in points.
        int width = 1280;
        int height = 800;
        // Forces the light or dark appearance instead of the system's app theme.
        std::optional<UserInterfaceStyle> appearanceOverride;
        // Reserved insets in points (top, left, bottom, right), like the browser gallery's status
        // bar and home indicator allowances. A positive bottom inset shows the home grabber.
        EdgeInsets safeAreaInsets{32, 0, 20, 0};
        // Container-concentric display corners in points; zero is square.
        double displayCornerRadius = 0;
        // Whether the window's title bar follows the dark appearance.
        bool darkTitleBar = true;
    };

    ~Win32Host();

    Win32Host(const Win32Host &) = delete;

    Win32Host &operator=(const Win32Host &) = delete;

    static std::shared_ptr<Win32Host> start(
        const Options &options, std::function<std::shared_ptr<ViewController>()> makeRootViewController
    );

    static std::shared_ptr<Win32Host> start(const Options &options, std::shared_ptr<ViewController> rootViewController);

    static std::shared_ptr<Win32Host> start(const Options &options, std::shared_ptr<View> rootView);

    const std::shared_ptr<WindowScene> &windowScene() const;

    const std::shared_ptr<Window> &contentWindow() const;

    const std::shared_ptr<HomeGrabberView> &homeGrabberView() const;

    // The WebGPU device the host renders with, once it has arrived; null before, and when WebGPU is
    // unavailable. Encoders of encoded contents (EncodedContentView) are registered on it with
    // `ipr::webgpu::registerContentEncoder` (IPR's WebGPU/Contents/ContentEncoder.h).
    WGPUDevice device() const;

    // Called once with the device when it arrives, at once when it already has. Register synchronous
    // encoders here.
    void setDeviceHandler(std::function<void(WGPUDevice device)> handler);

    // Called once with the device while the host prepares its WebGPU pipelines; the host withholds
    // the first frame until `completion` reports whether the client's pipelines succeeded.
    void setDevicePreparationHandler(
        std::function<void(WGPUDevice device, std::function<void(bool)> completion)> handler
    );

    // Runs the window's message loop until the window closes and returns its exit code. Input and
    // rendering advance on the message loop; the method blocks.
    int run();

    // Asks the window to close (thread-safe: posts the close request to the window's thread).
    void close();

    struct State;

    private:
    Win32Host();

    std::unique_ptr<State> state_;
};
} // namespace uiui
