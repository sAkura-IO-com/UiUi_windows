//
//  Created by ktiays on 2026/12/25.
//  Copyright (c) 2026 ktiays. All rights reserved.
//

#include "Platform/Win32/include/UiUiWin32Host.h"
#include "Platform/Internal/FrameTargetClock.h"
#include "Platform/Web/Internal/AnimationFrameLoop.h"
#include "Platform/Web/Internal/WheelEventInterpreter.h"
#include "UiUi/Application/Application.h"
#include "UiUi/Events/EventDispatcher.h"
#include "UiUi/Events/InputEvents.h"
#include "UiUi/Events/Internal/ScrollEvent/ScrollEvent.h"
#include "UiUi/Events/PointerEvent.h"
#include "UiUi/Views/HomeGrabber/HomeGrabberView.h"
#include "UiUi/Views/ScrollView/ScrollView.h"
#include "Diagnostics/Diagnostics.h"
#include "WebGPU/Device.h"
#include "WebGPU/Handle.h"
#include "WebGPU/LayerRenderer.h"
#include "WebGPU/RenderOutput.h"
#if !defined(NOMINMAX)
#define NOMINMAX
#endif
#if !defined(WIN32_LEAN_AND_MEAN)
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <string>
#include <variant>
#include <vector>

// The Win32 host: a top-level window presenting IPR's WebGPU renderer through a Dawn surface created
// from the window's HWND. Input messages are translated into the same UiUi events the browser host
// sends: digitizer frames for mouse, touch and pen contacts, hover, wheel and transform frames through
// the wheel interpreter, and key events with the characters the active keyboard layout produces.

namespace uiui {
namespace {

constexpr UINT_PTR kFrameTimerId = 1;
constexpr UINT kFrameTimerMilliseconds = 8;
constexpr const wchar_t *kWindowClassName = L"UiUiWin32HostWindow";
constexpr int kMousePointer = 0x4D00;
constexpr int kPointerMessageOffset = 0x5000;

double nowSeconds() {
    static const double frequency = [] {
        LARGE_INTEGER value{};
        QueryPerformanceFrequency(&value);
        return value.QuadPart > 0 ? static_cast<double>(value.QuadPart) : 1.0;
    }();
    LARGE_INTEGER counter{};
    QueryPerformanceCounter(&counter);
    return static_cast<double>(counter.QuadPart) / frequency;
}

void appendUTF8(std::string &out, char32_t code) {
    if (code < 0x80) {
        out.push_back(static_cast<char>(code));
    } else if (code < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (code >> 6)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    } else if (code < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (code >> 12)));
        out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (code >> 18)));
        out.push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
    }
}

// The characters of a key: UTF-16 code units from ToUnicodeEx as UTF-8.
std::string keyCharacters(int first, int second) {
    std::string result;
    if (first == 0) {
        return result;
    }
    if (first >= 0xD800 && first <= 0xDBFF && second >= 0xDC00 && second <= 0xDFFF) {
        appendUTF8(result, 0x10000 + ((char32_t(first) - 0xD800) << 10) + (char32_t(second) - 0xDC00));
        return result;
    }
    appendUTF8(result, char32_t(first));
    if (second != 0) {
        appendUTF8(result, char32_t(second));
    }
    return result;
}

// Pass-through system overlay window hosting the scene's HomeGrabberView above application windows.
class HomeIndicatorWindow final : public Window {
    public:
    HomeIndicatorWindow() {
        setWindowLevel(AlertLevel + 100.0);
        setClipsToBounds(false);
    }

    std::shared_ptr<View> hitTest(ipr::Point point) override {
        const auto hit = Window::hitTest(point);
        return hit.get() == this ? nullptr : hit;
    }
};

bool systemPrefersDarkAppearance() {
    DWORD value = 1;
    DWORD size = sizeof(value);
    HKEY key = nullptr;
    if (RegOpenKeyExW(
            HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
            0,
            KEY_QUERY_VALUE,
            &key
        ) != ERROR_SUCCESS) {
        return false;
    }
    const LSTATUS status = RegQueryValueExW(key, L"AppsUseLightTheme", nullptr, nullptr, reinterpret_cast<BYTE *>(&value), &size);
    RegCloseKey(key);
    return status == ERROR_SUCCESS && value == 0;
}

void setDarkTitleBar(HWND hwnd, bool dark) {
    const BOOL value = dark ? TRUE : FALSE;
    // DWMWA_USE_IMMERSIVE_DARK_MODE: 20 on Windows 10 2004 and later, 19 on earlier builds.
    if (FAILED(DwmSetWindowAttribute(hwnd, 20, &value, sizeof(value)))) {
        DwmSetWindowAttribute(hwnd, 19, &value, sizeof(value));
    }
}

void enablePerMonitorDpiAwareness() {
    // Must run before any window exists. Older systems fall back to system DPI awareness.
    if (!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {
        SetProcessDPIAware();
    }
}
} // namespace

struct Win32Host::State {
    Options options;
    HWND hwnd = nullptr;
    HINSTANCE instance = nullptr;
    bool classRegistered = false;
    bool destroyed = false;
    bool running = false;
    bool timerRunning = false;

    std::shared_ptr<WindowScene> windowScene;
    std::shared_ptr<Window> contentWindow;
    std::shared_ptr<Window> homeIndicatorWindow;
    std::shared_ptr<HomeGrabberView> homeGrabberView;
    std::shared_ptr<View> root;

    std::shared_ptr<ipr::webgpu::DeviceRequest> request;
    std::shared_ptr<ipr::webgpu::Device> device;
    std::shared_ptr<ipr::webgpu::SurfaceOutput> output;
    std::unique_ptr<ipr::webgpu::LayerRenderer> renderer;
    std::function<void(WGPUDevice)> deviceHandler;
    std::function<void(WGPUDevice, std::function<void(bool)>)> devicePreparationHandler;

    double cssWidth = 0;
    double cssHeight = 0;
    double pixelRatio = 0;
    UserInterfaceStyle appearance = UserInterfaceStyle::Unspecified;
    EdgeInsets safeAreaInsets;
    double displayCornerRadius = -1;
    uint64_t ticks = 0;
    detail::FrameTargetClock frameClock;
    size_t reportedUnsupported = 0;
    size_t pendingPreparations = 0;
    bool outputConfigured = false;
    bool rendererScaleConfigured = false;
    bool pendingReadyReport = false;
    bool reportedReady = false;
    bool failed = false;
    bool reportedLoss = false;
    bool sizeDirty = true;
    bool environmentApplied = false;

    // Contacts down, by host pointer identifier.
    struct Contact {
        int pointer = 0;
        TouchContact contact;
    };

    std::vector<Contact> contacts;
    uint64_t nextIdentifier = 0;
    EventButtonMask buttons = EventButtonMask::None;
    KeyModifierFlags modifiers = KeyModifierFlags::None;
    double lastInputTime = 0;

    // Hover and cursor state.
    bool mouseTracking = false;
    ipr::Point lastMousePoint{};
    bool prefersDrawnPointer = false;
    bool drawsPointer = false;
    bool pointerLocked = false;
    bool cursorHidden = false;
    ipr::Point virtualPointer{};
    bool virtualPointerInitialized = false;

    // The wheel events as scroll and transform input (detail::WheelEventInterpreter).
    detail::WheelEventInterpreter wheelInterpreter;
    // The frame loop, which pauses while nothing is pending (detail::AnimationFrameLoop).
    detail::AnimationFrameLoop frameLoop;

    void report(const std::string &text, bool failure = false) const {
        std::fprintf(failure ? stderr : stdout, "UiUi: %s\n", text.c_str());
    }

    void fail(const std::string &text) {
        failed = true;
        report(text, true);
    }

    bool isReady() const {
        return device && renderer && pendingPreparations == 0 && !failed;
    }

    template <typename Body> void dispatch(Body &&body) {
        try {
            body();
        } catch (const std::exception &error) {
            std::fprintf(stderr, "UiUi event dispatch failed: %s\n", error.what());
        }
    }

    // ---- Timer and frame loop ----

    void startTimer() {
        if (hwnd && !timerRunning) {
            timerRunning = SetTimer(hwnd, kFrameTimerId, kFrameTimerMilliseconds, nullptr) != 0;
        }
    }

    void stopTimer() {
        if (timerRunning && hwnd) {
            KillTimer(hwnd, kFrameTimerId);
        }
        timerRunning = false;
    }

    // Requests the frame loop when it is paused; every source of change calls this.
    void wake() {
        if (!failed && frameLoop.wake()) {
            startTimer();
        }
    }

    void onTimer() {
        if (destroyed) {
            stopTimer();
            return;
        }
        if (!tick(nowSeconds())) {
            stopTimer();
        }
    }

    // ---- Geometry and traits ----

    double windowPixelRatio() const {
        if (!hwnd) {
            return 1.0;
        }
        const UINT dpi = GetDpiForWindow(hwnd);
        return dpi > 0 ? static_cast<double>(dpi) / 96.0 : 1.0;
    }

    // The trait collection of the window: its appearance, the display's scale and the client area's
    // size. From 700 points wide it has the pad idiom and a regular width; narrower, it has the phone
    // idiom and a compact width. Its height is always regular.
    void updateTraits() {
        TraitCollection traits;
        traits.userInterfaceStyle = appearance;
        traits.userInterfaceLevel = UserInterfaceLevel::Base;
        traits.accessibilityContrast = AccessibilityContrast::Normal;
        traits.displayScale = pixelRatio > 0 ? pixelRatio : 1;
        const bool regularWidth = cssWidth >= 700;
        traits.horizontalSizeClass =
            regularWidth ? UserInterfaceSizeClass::Regular : UserInterfaceSizeClass::Compact;
        traits.verticalSizeClass = UserInterfaceSizeClass::Regular;
        traits.userInterfaceIdiom = regularWidth ? UserInterfaceIdiom::Pad : UserInterfaceIdiom::Phone;
        traits.preferredContentSizeCategory = ContentSizeCategory::Large;
        traits.legibilityWeight = LegibilityWeight::Regular;
        traits.layoutDirection = TraitEnvironmentLayoutDirection::LeftToRight;
        try {
            Application::setBaseFallbackTraitCollection(traits);
            windowScene->setTraitCollection(traits);
        } catch (const std::exception &error) {
            std::fprintf(stderr, "UiUi trait update failed: %s\n", error.what());
        }
    }

    // Reads the system's appearance and applies the host's environment: safe area and corners.
    void updateEnvironment() {
        const auto style =
            options.appearanceOverride ? *options.appearanceOverride
                                       : (systemPrefersDarkAppearance() ? UserInterfaceStyle::Dark : UserInterfaceStyle::Light);
        if (style != appearance) {
            appearance = style;
            updateTraits();
            if (options.darkTitleBar && hwnd) {
                setDarkTitleBar(hwnd, appearance == UserInterfaceStyle::Dark);
            }
        }
        const EdgeInsets insets = options.safeAreaInsets;
        if (!environmentApplied || insets != safeAreaInsets) {
            safeAreaInsets = insets;
            dispatch([&] {
                windowScene->setSafeAreaInsets(insets);
                if (homeIndicatorWindow) {
                    homeIndicatorWindow->setHidden(insets.bottom <= 0);
                }
            });
        }
        if (!environmentApplied || options.displayCornerRadius != displayCornerRadius) {
            displayCornerRadius = options.displayCornerRadius;
            dispatch([&] {
                windowScene->setDisplayCorners(std::max(0.0, displayCornerRadius), {0, 0, cssWidth, cssHeight});
            });
        }
        environmentApplied = true;
    }

    // Matches the swapchain to the client area in physical pixels and the scene's bounds to the client
    // area in points; false while the window has no client area.
    bool updateSize() {
        if (!hwnd) {
            return false;
        }
        RECT client{};
        if (!GetClientRect(hwnd, &client)) {
            return false;
        }
        const int pixelWidth = client.right - client.left;
        const int pixelHeight = client.bottom - client.top;
        if (pixelWidth <= 0 || pixelHeight <= 0) {
            return false;
        }
        const double ratio = windowPixelRatio();
        const double width = static_cast<double>(pixelWidth) / ratio;
        const double height = static_cast<double>(pixelHeight) / ratio;
        if (!sizeDirty && width == cssWidth && height == cssHeight && ratio == pixelRatio &&
            (!output || outputConfigured) && (!renderer || rendererScaleConfigured)) {
            return true;
        }
        const bool geometryChanged = width != cssWidth || height != cssHeight || ratio != pixelRatio;
        if (geometryChanged) {
            cssWidth = width;
            cssHeight = height;
            pixelRatio = ratio;
            outputConfigured = false;
            rendererScaleConfigured = false;
        }
        if (output && !outputConfigured) {
            // The scene fills the whole client area opaquely and LayerRenderer renders into a retained
            // frame target before copying into the swapchain, so the swapchain needs neither alpha
            // compositing nor sampling/readback usages.
            if (!output->configure(
                    static_cast<uint32_t>(pixelWidth),
                    static_cast<uint32_t>(pixelHeight),
                    ipr::webgpu::SurfaceOutputOptions{.opaque = true, .sampleable = false}
                )) {
                return false;
            }
            outputConfigured = true;
        }
        if (geometryChanged) {
            const ipr::Rect bounds{0, 0, width, height};
            try {
                if (root) {
                    root->setFrame(bounds);
                }
                contentWindow->setFrame(bounds);
                if (homeIndicatorWindow) {
                    homeIndicatorWindow->setFrame(bounds);
                }
                if (homeGrabberView) {
                    homeGrabberView->setFrame(bounds);
                }
                windowScene->setBounds(bounds);
            } catch (const std::exception &error) {
                std::fprintf(stderr, "UiUi resize failed: %s\n", error.what());
            }
            updateTraits();
            dispatch([&] { windowScene->setDisplayCorners(std::max(0.0, displayCornerRadius), bounds); });
        }
        if (renderer && !rendererScaleConfigured) {
            renderer->setRenderScale(ratio);
            renderer->setNeedsRedraw();
            rendererScaleConfigured = true;
        }
        sizeDirty = false;
        return true;
    }

    // ---- WebGPU startup and rendering ----

    void finishPreparation(bool succeeded) {
        if (failed || pendingPreparations == 0) {
            return;
        }
        if (!succeeded) {
            pendingPreparations = 0;
            fail("The WebGPU renderer could not create its pipelines.");
            return;
        }
        --pendingPreparations;
        if (pendingPreparations > 0) {
            return;
        }
        renderer->setOutput(output);
        if (homeIndicatorWindow && homeGrabberView) {
            homeIndicatorWindow->eventDispatcher()->update(nowSeconds());
            homeGrabberView->resetAutoHide();
        }
        if (!reportedReady) {
            pendingReadyReport = true;
        }
        wake();
    }

    void deviceDidArrive(std::unique_ptr<ipr::webgpu::Device> value) {
        if (destroyed) {
            return;
        }
        if (!value) {
            fail("WebGPU is not available on this system.");
            return;
        }
        device = std::move(value);
        WGPUSurfaceSourceWindowsHWND windowSource = WGPU_SURFACE_SOURCE_WINDOWS_HWND_INIT;
        windowSource.hinstance = instance;
        windowSource.hwnd = hwnd;
        WGPUSurfaceDescriptor descriptor = WGPU_SURFACE_DESCRIPTOR_INIT;
        descriptor.label = ipr::webgpu::stringView("UiUi Win32 Window");
        descriptor.nextInChain = &windowSource.chain;
        WGPUSurface surface = wgpuInstanceCreateSurface(device->instance(), &descriptor);
        if (!surface) {
            fail("The window cannot present WebGPU frames.");
            return;
        }
        output = std::make_shared<ipr::webgpu::SurfaceOutput>(*device, surface);
        wgpuSurfaceRelease(surface);
        renderer = std::make_unique<ipr::webgpu::LayerRenderer>(device);
        renderer->setRecordsFrameMetrics(false);
        // A redraw request wakes the paused frame loop.
        renderer->setRedrawHandler([this] { wake(); });
        renderer->setLayer(windowScene->layer());
        // Configures the output at the client area's pixel size; prepareAsync needs only the format.
        updateSize();
        if (deviceHandler) {
            deviceHandler(device->device());
        }
        ++pendingPreparations;
        if (devicePreparationHandler) {
            ++pendingPreparations;
        }
        renderer->prepareAsync(output->format(), [this](bool succeeded) { finishPreparation(succeeded); });
        if (devicePreparationHandler) {
            devicePreparationHandler(device->device(), [this](bool succeeded) { finishPreparation(succeeded); });
        }
    }

    void reportUnsupportedFeatures() {
        if (!renderer) {
            return;
        }
        const auto &features = renderer->unsupportedFeatures();
        if (features.size() == reportedUnsupported) {
            return;
        }
        reportedUnsupported = features.size();
        std::string list;
        for (const std::string &feature : features) {
            list += (list.empty() ? "" : ", ") + feature;
        }
        std::fprintf(stderr, "IPR: not supported on WebGPU: %s\n", list.c_str());
    }

    bool tick(double time) {
        if (failed || destroyed) {
            frameLoop.stop();
            return false;
        }
        if (!device) {
            if (request) {
                request->processEvents();
            }
            if (failed) {
                frameLoop.stop();
                return false;
            }
            return frameLoop.continueAfterTick(true);
        }
        device->processEvents();
        if (failed) {
            frameLoop.stop();
            return false;
        }
        if (device->isLost()) {
            if (!reportedLoss) {
                reportedLoss = true;
                report("The WebGPU device was lost.", true);
            }
            frameLoop.stop();
            return false;
        }
        if (pendingPreparations > 0) {
            return frameLoop.continueAfterTick(true);
        }
        if (frameLoop.takeResumed()) {
            // The first tick after a pause: its interval spans the pause; the environment is read at once.
            frameClock.markPaused();
            ticks = 0;
            sizeDirty = true;
        }
        if (!renderer || !updateSize()) {
            return frameLoop.continueAfterTick(true);
        }
        if (ticks++ % 15 == 0) {
            updateEnvironment();
        }
        const UpdateInfo updateInfo{time, frameClock.targetTimestamp(time)};
        dispatchFrames(wheelInterpreter.tick(nowSeconds()));
        try {
            windowScene->update(updateInfo);
            for (const auto &window : windowScene->windows()) {
                if (window->windowScene() == windowScene) {
                    window->layoutIfNeeded();
                }
            }
            if (renderer->needsRedraw()) {
                renderer->renderIfNeeded();
            }
        } catch (const std::exception &error) {
            std::fprintf(stderr, "UiUi frame failed: %s\n", error.what());
        }
        if (pendingReadyReport && renderer->submittedFrameCount() > 0) {
            pendingReadyReport = false;
            reportedReady = true;
            report("WebGPU — " + device->adapterDescription());
        }
        reportUnsupportedFeatures();
        // The loop pauses once neither a redraw nor an update is pending, nor an asynchronous GPU luma
        // readback, nor a wheel sequence that waits for the pause that ends it.
        return frameLoop.continueAfterTick(
            renderer->needsRedraw() || renderer->hasPendingWork() || windowScene->hasPendingUpdates() ||
            wheelInterpreter.isActive()
        );
    }

    // ---- Input ----

    int modifierBits() const {
        int bits = 0;
        if (GetKeyState(VK_SHIFT) & 0x8000) {
            bits |= Shift;
        }
        if (GetKeyState(VK_CONTROL) & 0x8000) {
            bits |= ControlModifier;
        }
        if (GetKeyState(VK_MENU) & 0x8000) {
            bits |= Option;
        }
        if ((GetKeyState(VK_LWIN) | GetKeyState(VK_RWIN)) & 0x8000) {
            bits |= Command;
        }
        if (GetKeyState(VK_CAPITAL) & 1) {
            bits |= CapsLock;
        }
        return bits;
    }

    KeyModifierFlags modifierFlags(int bits) const {
        KeyModifierFlags flags = KeyModifierFlags::None;
        if (bits & Shift) {
            flags = flags | KeyModifierFlags::Shift;
        }
        if (bits & ControlModifier) {
            flags = flags | KeyModifierFlags::Control;
        }
        if (bits & Option) {
            flags = flags | KeyModifierFlags::Alternate;
        }
        if (bits & Command) {
            flags = flags | KeyModifierFlags::Command;
        }
        if (bits & CapsLock) {
            flags = flags | KeyModifierFlags::AlphaShift;
        }
        if (GetKeyState(VK_NUMLOCK) & 1) {
            flags = flags | KeyModifierFlags::NumericPad;
        }
        return flags;
    }

    EventButtonMask currentMouseButtons() const {
        EventButtonMask mask = EventButtonMask::None;
        if (GetKeyState(VK_LBUTTON) & 0x8000) {
            mask = mask | EventButtonMask::Primary;
        }
        if (GetKeyState(VK_RBUTTON) & 0x8000) {
            mask = mask | EventButtonMask::Secondary;
        }
        return mask;
    }

    // An input event's time on the host clock, never earlier than the previous input's.
    double eventTime(double seconds) {
        lastInputTime = std::max(lastInputTime, seconds);
        return lastInputTime;
    }

    double eventTimeNow() {
        return eventTime(nowSeconds());
    }

    ipr::Point pointFromClientPixels(POINT point) const {
        const double ratio = pixelRatio > 0 ? pixelRatio : 1.0;
        return {static_cast<double>(point.x) / ratio, static_cast<double>(point.y) / ratio};
    }

    ipr::Point clientPoint(LPARAM lParam) const {
        POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        return pointFromClientPixels(point);
    }

    Contact *contact(int pointer) {
        for (auto &entry : contacts) {
            if (entry.pointer == pointer) {
                return &entry;
            }
        }
        return nullptr;
    }

    bool mouseContactActive() {
        return contact(kMousePointer) != nullptr;
    }

    void updateCursor() {
        cursorHidden = drawsPointer || pointerLocked;
        if (cursorHidden) {
            SetCursor(nullptr);
        } else {
            SetCursor(LoadCursorW(nullptr, IDC_ARROW));
        }
    }

    // Sets whether UiUi draws the pointer (and the system cursor is hidden) for the drawn-pointer
    // design, mirroring the browser host's uiuiSetPrefersDrawnPointer.
    void setDrawsPointer(bool draws) {
        if (draws == drawsPointer) {
            return;
        }
        drawsPointer = draws;
        updateCursor();
        dispatch([&] { windowScene->setDrawsPointer(draws); });
    }

    // A mouse or pen keeps the drawn pointer on when the scene asks for it; a touch turns it off.
    void followPointerType(bool touch) {
        setDrawsPointer(prefersDrawnPointer && !touch);
    }

    void ensureMouseLeaveTracking() {
        if (mouseTracking) {
            return;
        }
        TRACKMOUSEEVENT tracking{sizeof(TRACKMOUSEEVENT), TME_LEAVE, hwnd, 0};
        if (TrackMouseEvent(&tracking)) {
            mouseTracking = true;
        }
    }

    // One digitizer frame: the changed contact in its phase and every other contact down as Moved at
    // its last location. The same rules as the browser host: a primary mouse press while UiUi does not
    // draw the pointer simulates a touch, so click-and-drag scrolls and drags as a finger does.
    void pointer(
        PointerPhase phase,
        int pointer,
        PointerKind kind,
        ipr::Point location,
        double pressure,
        int buttonBits,
        int modifierBitMask,
        double time
    ) {
        if (phase == PointerPhase::Began) {
            std::erase_if(contacts, [&](const Contact &entry) { return entry.pointer == pointer; });
            Contact entry;
            entry.pointer = pointer;
            entry.contact.identifier = ++nextIdentifier;
            const bool simulatesTouch = kind == PointerKind::Mouse && !windowScene->drawsPointer() &&
                                        static_cast<EventButtonMask>(buttonBits) == EventButtonMask::Primary;
            entry.contact.kind = simulatesTouch ? PointerKind::Touch : kind;
            if (entry.contact.kind == PointerKind::Mouse) {
                entry.contact.pathIndex = 0;
            }
            contacts.push_back(entry);
        }
        Contact *changed = contact(pointer);
        if (!changed) {
            return;
        }
        // A mouse press simulating a touch carries no buttons.
        kind = changed->contact.kind;
        changed->contact.phase = phase;
        changed->contact.location = location;
        changed->contact.pressure = pressure;
        if (kind == PointerKind::Mouse && (phase == PointerPhase::Began || phase == PointerPhase::Moved)) {
            buttons = static_cast<EventButtonMask>(buttonBits);
        }
        modifiers = modifierFlags(modifierBitMask);
        TouchesFrame frame;
        frame.timestamp = time;
        frame.buttonMask = kind == PointerKind::Mouse ? buttons : EventButtonMask::None;
        frame.modifierFlags = modifiers;
        for (auto &entry : contacts) {
            if (&entry != changed) {
                entry.contact.phase = PointerPhase::Moved;
            }
            frame.contacts.push_back(entry.contact);
        }
        if (phase == PointerPhase::Ended || phase == PointerPhase::Cancelled) {
            std::erase_if(contacts, [&](const Contact &entry) { return entry.pointer == pointer; });
            if (kind == PointerKind::Mouse) {
                buttons = EventButtonMask::None;
            }
        }
        dispatch([&] {
            if (homeIndicatorWindow && !homeIndicatorWindow->isHidden() && homeGrabberView) {
                homeGrabberView->observeSceneTouches(frame);
            }
            windowScene->sendEvent(frame);
        });
    }

    void hover(ipr::Point location, bool exited, int modifierBitMask, double time) {
        dispatch([&] {
            windowScene->dispatchHover(
                {location, exited, static_cast<uint32_t>(modifierBitMask), time, EventButtonMask::None}
            );
        });
    }

    bool isScrollOverscrolled(ipr::Point pageDelta) const {
        const ipr::Point delta{-pageDelta.x, -pageDelta.y};
        for (const auto &window : windowScene->windows()) {
            if (window->windowScene() != windowScene || window->isHidden()) {
                continue;
            }
            for (const auto &recognizer :
                 window->eventDispatcher()->scrollEvent()->keptGestureRecognizers()) {
                const auto scrollView = std::dynamic_pointer_cast<ScrollView>(recognizer->view());
                if (!scrollView || !scrollView->isTracking()) {
                    continue;
                }
                const auto offset = scrollView->contentOffset();
                const auto minimum = scrollView->minimumContentOffset();
                const auto maximum = scrollView->maximumContentOffset();
                if ((delta.x > 0 && offset.x < minimum.x - 0.5) ||
                    (delta.x < 0 && offset.x > maximum.x + 0.5) ||
                    (delta.y > 0 && offset.y < minimum.y - 0.5) ||
                    (delta.y < 0 && offset.y > maximum.y + 0.5)) {
                    return true;
                }
            }
        }
        return false;
    }

    void dispatchFrames(const std::vector<detail::WheelEventInterpreter::Frame> &frames) {
        for (const auto &frame : frames) {
            dispatch([&] {
                if (const auto *scroll = std::get_if<ScrollFrame>(&frame)) {
                    windowScene->dispatchScroll(*scroll);
                } else {
                    windowScene->dispatchTransform(std::get<TransformFrame>(frame));
                }
            });
        }
    }

    void wheel(ipr::Point location, ipr::Point delta, ipr::Point wheelDelta, int modifierBitMask, double time) {
        detail::WheelEventInterpreter::Wheel value;
        value.location = location;
        value.delta = delta;
        value.mode = detail::WheelEventInterpreter::DeltaMode::Pixel;
        value.wheelDelta = wheelDelta;
        value.controlKey = (modifierBitMask & ControlModifier) != 0;
        value.modifiers = static_cast<uint32_t>(modifierBitMask);
        value.timestamp = time;
        value.pageHeight = cssHeight;
        value.overscrolled = isScrollOverscrolled(delta);
        dispatchFrames(wheelInterpreter.wheel(value));
    }

    // The pointer's location for mouse events: the virtual pointer while the pointer is locked.
    ipr::Point mouseLocation(LPARAM lParam) {
        if (pointerLocked) {
            return virtualPointer;
        }
        return clientPoint(lParam);
    }

    void mouseButtonDown(LPARAM lParam) {
        wake();
        if (!isReady()) {
            return;
        }
        if (GetFocus() != hwnd) {
            SetFocus(hwnd);
        }
        followPointerType(false);
        const int modifierBitMask = modifierBits();
        const auto mask = currentMouseButtons();
        const ipr::Point location = mouseLocation(lParam);
        lastMousePoint = location;
        if (!mouseContactActive()) {
            if (!pointerLocked) {
                SetCapture(hwnd);
            }
            pointer(
                PointerPhase::Began,
                kMousePointer,
                PointerKind::Mouse,
                location,
                0.0,
                static_cast<int>(mask),
                modifierBitMask,
                eventTimeNow()
            );
        } else {
            pointer(
                PointerPhase::Moved,
                kMousePointer,
                PointerKind::Mouse,
                location,
                0.0,
                static_cast<int>(mask),
                modifierBitMask,
                eventTimeNow()
            );
        }
    }

    void mouseButtonUp(LPARAM lParam) {
        wake();
        if (!isReady()) {
            return;
        }
        if (!mouseContactActive()) {
            return;
        }
        const int modifierBitMask = modifierBits();
        const auto remaining = currentMouseButtons();
        const ipr::Point location = mouseLocation(lParam);
        lastMousePoint = location;
        if (remaining != EventButtonMask::None) {
            // Another button is still down: the contact moves on with the remaining buttons.
            pointer(
                PointerPhase::Moved,
                kMousePointer,
                PointerKind::Mouse,
                location,
                0.0,
                static_cast<int>(remaining),
                modifierBitMask,
                eventTimeNow()
            );
            return;
        }
        pointer(
            PointerPhase::Ended,
            kMousePointer,
            PointerKind::Mouse,
            location,
            0.0,
            static_cast<int>(remaining),
            modifierBitMask,
            eventTimeNow()
        );
        if (!pointerLocked && GetCapture() == hwnd) {
            ReleaseCapture();
        }
        // A mouse whose button is released hovers again where it is, as a pointer hovers once its
        // touch ends: the pointer interactions ask for their regions there without waiting for a move.
        const int hoverModifiers = modifierBits();
        hover(location, false, hoverModifiers, eventTimeNow());
    }

    void mouseMove(LPARAM lParam) {
        wake();
        if (!isReady()) {
            return;
        }
        ensureMouseLeaveTracking();
        const int modifierBitMask = modifierBits();
        if (pointerLocked) {
            lockedMouseMove(modifierBitMask);
            return;
        }
        followPointerType(false);
        const ipr::Point location = clientPoint(lParam);
        lastMousePoint = location;
        if (mouseContactActive()) {
            pointer(
                PointerPhase::Moved,
                kMousePointer,
                PointerKind::Mouse,
                location,
                0.0,
                static_cast<int>(currentMouseButtons()),
                modifierBitMask,
                eventTimeNow()
            );
            return;
        }
        hover(location, false, modifierBitMask, eventTimeNow());
    }

    void mouseLeave() {
        mouseTracking = false;
        wake();
        if (!isReady() || pointerLocked || mouseContactActive()) {
            return;
        }
        hover(lastMousePoint, true, modifierBits(), eventTimeNow());
    }

    void wheelMessage(WPARAM wParam, LPARAM lParam, bool horizontal) {
        wake();
        if (!isReady()) {
            return;
        }
        // Wheel messages carry screen coordinates.
        POINT point{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        ScreenToClient(hwnd, &point);
        const ipr::Point location = pointFromClientPixels(point);
        const double raw = static_cast<double>(GET_WHEEL_DELTA_WPARAM(wParam));
        if (raw == 0) {
            return;
        }
        const double pixels = raw / 120.0 * 100.0;
        const int modifierBitMask = modifierBits();
        if (horizontal) {
            wheel(location, {pixels, 0}, {raw, 0}, modifierBitMask, eventTimeNow());
        } else {
            wheel(location, {0, -pixels}, {0, raw}, modifierBitMask, eventTimeNow());
        }
    }

    void requestPointerLock(bool lock) {
        if (lock == pointerLocked) {
            return;
        }
        if (lock) {
            RECT client{};
            GetClientRect(hwnd, &client);
            POINT center{(client.left + client.right) / 2, (client.top + client.bottom) / 2};
            POINT topLeft{client.left, client.top};
            POINT bottomRight{client.right, client.bottom};
            ClientToScreen(hwnd, &center);
            ClientToScreen(hwnd, &topLeft);
            ClientToScreen(hwnd, &bottomRight);
            RECT clip{topLeft.x, topLeft.y, bottomRight.x, bottomRight.y};
            ClipCursor(&clip);
            SetCursorPos(center.x, center.y);
            SetCapture(hwnd);
            if (!virtualPointerInitialized) {
                virtualPointer = {cssWidth * 0.5, cssHeight * 0.5};
                virtualPointerInitialized = true;
            }
            pointerLocked = true;
            updateCursor();
            dispatch([&] { windowScene->setPointerLocked(true); });
        } else {
            pointerLocked = false;
            ClipCursor(nullptr);
            if (GetCapture() == hwnd && !mouseContactActive()) {
                ReleaseCapture();
            }
            updateCursor();
            dispatch([&] { windowScene->setPointerLocked(false); });
        }
    }

    // While locked the cursor is held at the client area's centre and its movements move the virtual
    // pointer, clamped to the window, which stands for the pointer's location.
    void lockedMouseMove(int modifierBitMask) {
        RECT client{};
        if (!GetClientRect(hwnd, &client)) {
            return;
        }
        POINT cursor{};
        if (!GetCursorPos(&cursor)) {
            return;
        }
        ScreenToClient(hwnd, &cursor);
        const double ratio = pixelRatio > 0 ? pixelRatio : 1.0;
        const double centerX = static_cast<double>(client.left + client.right) * 0.5;
        const double centerY = static_cast<double>(client.top + client.bottom) * 0.5;
        const double dx = (static_cast<double>(cursor.x) - centerX) / ratio;
        const double dy = (static_cast<double>(cursor.y) - centerY) / ratio;
        if (dx == 0.0 && dy == 0.0) {
            return;
        }
        POINT center{static_cast<LONG>(std::lround(centerX)), static_cast<LONG>(std::lround(centerY))};
        ClientToScreen(hwnd, &center);
        SetCursorPos(center.x, center.y);
        if (!virtualPointerInitialized) {
            virtualPointer = {cssWidth * 0.5, cssHeight * 0.5};
            virtualPointerInitialized = true;
        }
        virtualPointer.x = std::clamp(virtualPointer.x + dx, 0.0, cssWidth);
        virtualPointer.y = std::clamp(virtualPointer.y + dy, 0.0, cssHeight);
        lastMousePoint = virtualPointer;
        if (mouseContactActive()) {
            pointer(
                PointerPhase::Moved,
                kMousePointer,
                PointerKind::Mouse,
                virtualPointer,
                0.0,
                static_cast<int>(currentMouseButtons()),
                modifierBitMask,
                eventTimeNow()
            );
        } else {
            hover(virtualPointer, false, modifierBitMask, eventTimeNow());
        }
    }

    // A Windows key code as UiUi's key; Unknown for keys the framework does not name.
    static Key mapKey(WPARAM key) {
        switch (key) {
            case VK_ESCAPE:
                return Key::Escape;
            case VK_RETURN:
                return Key::Return;
            case VK_SPACE:
                return Key::Space;
            case VK_TAB:
                return Key::Tab;
            case VK_LEFT:
                return Key::Left;
            case VK_RIGHT:
                return Key::Right;
            case VK_UP:
                return Key::Up;
            case VK_DOWN:
                return Key::Down;
            case VK_BACK:
            case VK_DELETE:
                return Key::Delete;
            default:
                return Key::Unknown;
        }
    }

    // The text a key press produces in the active keyboard layout (shifted, Caps Lock, dead keys
    // resolved against the thread's keyboard state).
    static std::string charactersFor(WPARAM key, UINT scanCode) {
        if (key == VK_BACK || key == VK_TAB || key == VK_RETURN || key == VK_ESCAPE || key == VK_DELETE) {
            return {};
        }
        if (key == VK_SHIFT || key == VK_CONTROL || key == VK_MENU || key == VK_LWIN || key == VK_RWIN ||
            key == VK_CAPITAL || key == VK_NUMLOCK || key == VK_LCONTROL || key == VK_RCONTROL ||
            key == VK_LSHIFT || key == VK_RSHIFT || key == VK_LMENU || key == VK_RMENU) {
            return {};
        }
        std::array<BYTE, 256> keyboardState{};
        if (!GetKeyboardState(keyboardState.data())) {
            return {};
        }
        wchar_t buffer[8] = {};
        const int count = ToUnicodeEx(
            static_cast<UINT>(key),
            scanCode,
            keyboardState.data(),
            buffer,
            8,
            0x4, // do not change keyboard state (dead keys stay usable)
            GetKeyboardLayout(0)
        );
        if (count <= 0) {
            return {};
        }
        return keyCharacters(buffer[0], count > 1 ? buffer[1] : 0);
    }

    void keyMessage(WPARAM key, LPARAM lParam, bool pressed) {
        wake();
        if (!isReady()) {
            return;
        }
        const bool repeats = (lParam & (1 << 30)) != 0;
        const UINT scanCode = static_cast<UINT>((lParam >> 16) & 0xFF);
        const Key value = mapKey(key);
        const std::string characters = charactersFor(key, scanCode);
        const int modifierBitMask = modifierBits();
        if (value == Key::Escape && pressed) {
            cancelInput();
        }
        dispatch([&] {
            windowScene->dispatchKey(
                {value, pressed, repeats, static_cast<uint32_t>(modifierBitMask), characters}
            );
        });
    }

    void pointerMessage(UINT message, WPARAM wParam) {
        wake();
        if (!isReady()) {
            return;
        }
        const UINT32 pointerId = GET_POINTERID_WPARAM(wParam);
        POINTER_INFO info{};
        if (!GetPointerInfo(pointerId, &info)) {
            return;
        }
        PointerKind kind;
        if (info.pointerType == PT_TOUCH) {
            kind = PointerKind::Touch;
        } else if (info.pointerType == PT_PEN) {
            kind = PointerKind::Pen;
        } else {
            // Mouse pointers are handled through the mouse messages.
            return;
        }
        POINT pixel = info.ptPixelLocation;
        ScreenToClient(hwnd, &pixel);
        const ipr::Point location = pointFromClientPixels(pixel);
        double pressure = 0.0;
        if (info.pointerType == PT_PEN) {
            POINTER_PEN_INFO penInfo{};
            if (GetPointerPenInfo(pointerId, &penInfo)) {
                pressure = std::clamp(static_cast<double>(penInfo.pressure) / 1024.0, 0.0, 1.0);
            }
        } else {
            POINTER_TOUCH_INFO touchInfo{};
            if (GetPointerTouchInfo(pointerId, &touchInfo)) {
                pressure = std::clamp(static_cast<double>(touchInfo.pressure) / 1024.0, 0.0, 1.0);
            }
        }
        const int hostPointer = kPointerMessageOffset + static_cast<int>(pointerId & 0x0FFF);
        const bool active = contact(hostPointer) != nullptr;
        PointerPhase phase = PointerPhase::Moved;
        if (message == WM_POINTERDOWN) {
            phase = active ? PointerPhase::Moved : PointerPhase::Began;
        } else if (message == WM_POINTERUPDATE) {
            if (!active) {
                return;
            }
            if (info.pointerFlags & POINTER_FLAG_CANCELED) {
                phase = PointerPhase::Cancelled;
            }
        } else {
            if (!active) {
                return;
            }
            phase = PointerPhase::Ended;
        }
        followPointerType(kind == PointerKind::Touch);
        pointer(phase, hostPointer, kind, location, pressure, 0, modifierBits(), eventTimeNow());
        if (phase == PointerPhase::Ended || phase == PointerPhase::Cancelled) {
            followPointerType(false);
        }
    }

    void cancelInput() {
        contacts.clear();
        wheelInterpreter.cancel();
        buttons = EventButtonMask::None;
        dispatch([&] { windowScene->cancelAllPointers(); });
    }

    void deactivate() {
        if (pointerLocked) {
            requestPointerLock(false);
        }
        if (!mouseContactActive() && GetCapture() == hwnd) {
            ReleaseCapture();
        }
        cancelInput();
    }

    // ---- Window procedure ----

    LRESULT handleMessage(UINT message, WPARAM wParam, LPARAM lParam) {
        switch (message) {
            case WM_ERASEBKGND:
                return 1;
            case WM_PAINT: {
                PAINTSTRUCT paint{};
                BeginPaint(hwnd, &paint);
                EndPaint(hwnd, &paint);
                if (renderer && isReady()) {
                    renderer->setNeedsRedraw();
                }
                wake();
                return 0;
            }
            case WM_SIZE:
                sizeDirty = true;
                if (renderer) {
                    renderer->setNeedsRedraw();
                }
                wake();
                return 0;
            case WM_DPICHANGED: {
                const RECT *suggested = reinterpret_cast<const RECT *>(lParam);
                if (suggested) {
                    SetWindowPos(
                        hwnd,
                        nullptr,
                        suggested->left,
                        suggested->top,
                        suggested->right - suggested->left,
                        suggested->bottom - suggested->top,
                        SWP_NOZORDER | SWP_NOACTIVATE
                    );
                }
                sizeDirty = true;
                wake();
                return 0;
            }
            case WM_GETMINMAXINFO: {
                auto *info = reinterpret_cast<MINMAXINFO *>(lParam);
                const double ratio = windowPixelRatio();
                info->ptMinTrackSize.x = static_cast<LONG>(std::lround(320 * ratio));
                info->ptMinTrackSize.y = static_cast<LONG>(std::lround(480 * ratio));
                return 0;
            }
            case WM_TIMER:
                if (wParam == kFrameTimerId) {
                    onTimer();
                }
                return 0;
            case WM_SETTINGCHANGE:
            case WM_THEMECHANGED:
                if (message == WM_THEMECHANGED ||
                    (lParam && lstrcmpiW(reinterpret_cast<LPCWSTR>(lParam), L"ImmersiveColorSet") == 0)) {
                    updateEnvironment();
                    wake();
                }
                return 0;
            case WM_ACTIVATE:
                if (LOWORD(wParam) == WA_INACTIVE) {
                    deactivate();
                }
                return 0;
            case WM_KILLFOCUS:
                deactivate();
                return 0;
            case WM_SETCURSOR:
                if (LOWORD(lParam) == HTCLIENT) {
                    updateCursor();
                    return TRUE;
                }
                break;
            case WM_MOUSEMOVE:
                mouseMove(lParam);
                return 0;
            case WM_LBUTTONDOWN:
            case WM_RBUTTONDOWN:
            case WM_MBUTTONDOWN:
            case WM_XBUTTONDOWN:
                mouseButtonDown(lParam);
                return 0;
            case WM_LBUTTONUP:
            case WM_RBUTTONUP:
            case WM_MBUTTONUP:
            case WM_XBUTTONUP:
                mouseButtonUp(lParam);
                return 0;
            case WM_MOUSELEAVE:
                mouseLeave();
                return 0;
            case WM_MOUSEWHEEL:
                wheelMessage(wParam, lParam, false);
                return 0;
            case WM_MOUSEHWHEEL:
                wheelMessage(wParam, lParam, true);
                return 0;
            case WM_CAPTURECHANGED:
                if (reinterpret_cast<HWND>(lParam) != hwnd && mouseContactActive()) {
                    // Capture was taken by another window: cancel the mouse contact.
                    pointer(
                        PointerPhase::Cancelled,
                        kMousePointer,
                        PointerKind::Mouse,
                        lastMousePoint,
                        0.0,
                        0,
                        modifierBits(),
                        eventTimeNow()
                    );
                }
                return 0;
            case WM_POINTERDOWN:
            case WM_POINTERUPDATE:
            case WM_POINTERUP:
                pointerMessage(message, wParam);
                return 0;
            case WM_KEYDOWN:
                keyMessage(wParam, lParam, true);
                return 0;
            case WM_KEYUP:
                keyMessage(wParam, lParam, false);
                return 0;
            case WM_SYSKEYDOWN:
                if (wParam == VK_F4) {
                    break;
                }
                keyMessage(wParam, lParam, true);
                return 0;
            case WM_SYSKEYUP:
                if (wParam == VK_F4) {
                    break;
                }
                keyMessage(wParam, lParam, false);
                return 0;
            case WM_CHAR:
            case WM_UNICHAR:
            case WM_DEADCHAR:
            case WM_SYSCHAR:
            case WM_SYSDEADCHAR:
                // Characters come from ToUnicodeEx on key down; swallowed so the window does not beep.
                return 0;
            case WM_CLOSE:
                DestroyWindow(hwnd);
                return 0;
            case WM_DESTROY:
                stopTimer();
                destroyed = true;
                PostQuitMessage(0);
                return 0;
            default:
                break;
        }
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }

    static LRESULT CALLBACK windowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
        State *state = reinterpret_cast<State *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (!state && message == WM_NCCREATE) {
            auto *create = reinterpret_cast<const CREATESTRUCTW *>(lParam);
            state = static_cast<State *>(create->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
            state->hwnd = hwnd;
            state->instance = create->hInstance;
        }
        if (state) {
            return state->handleMessage(message, wParam, lParam);
        }
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }

    bool createWindow() {
        instance = GetModuleHandleW(nullptr);
        if (!instance) {
            fail("Cannot find the application module.");
            return false;
        }
        WNDCLASSEXW windowClass{sizeof(WNDCLASSEXW)};
        windowClass.style = CS_HREDRAW | CS_VREDRAW;
        windowClass.lpfnWndProc = &State::windowProc;
        windowClass.hInstance = instance;
        windowClass.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
        windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        windowClass.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
        windowClass.lpszClassName = kWindowClassName;
        windowClass.hIconSm = windowClass.hIcon;
        if (!RegisterClassExW(&windowClass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            fail("Cannot register the window class.");
            return false;
        }
        classRegistered = true;

        const DWORD style = WS_OVERLAPPEDWINDOW;
        const DWORD exStyle = WS_EX_APPWINDOW;
        const UINT dpi = GetDpiForSystem();
        const double ratio = dpi > 0 ? static_cast<double>(dpi) / 96.0 : 1.0;
        RECT rect{0, 0, static_cast<LONG>(std::lround(options.width * ratio)), static_cast<LONG>(std::lround(options.height * ratio))};
        AdjustWindowRectExForDpi(&rect, style, FALSE, exStyle, dpi > 0 ? dpi : 96);
        const int windowWidth = rect.right - rect.left;
        const int windowHeight = rect.bottom - rect.top;
        const int screenWidth = GetSystemMetrics(SM_CXSCREEN);
        const int screenHeight = GetSystemMetrics(SM_CYSCREEN);
        const int x = std::max(0, (screenWidth - windowWidth) / 2);
        const int y = std::max(0, (screenHeight - windowHeight) / 2);
        hwnd = CreateWindowExW(
            exStyle,
            kWindowClassName,
            options.windowTitle.c_str(),
            style,
            x,
            y,
            windowWidth,
            windowHeight,
            nullptr,
            nullptr,
            instance,
            this
        );
        if (!hwnd) {
            fail("Cannot create the window.");
            return false;
        }
        return true;
    }

    void shutdownGraphics() {
        stopTimer();
        frameLoop.stop();
        renderer.reset();
        output.reset();
        device.reset();
        request.reset();
    }
};

Win32Host::Win32Host() : state_(std::make_unique<State>()) {}

Win32Host::~Win32Host() {
    State &state = *state_;
    state.shutdownGraphics();
    if (state.pointerLocked) {
        ClipCursor(nullptr);
    }
    if (state.hwnd && IsWindow(state.hwnd)) {
        SetWindowLongPtrW(state.hwnd, GWLP_USERDATA, 0);
        DestroyWindow(state.hwnd);
    }
    state.hwnd = nullptr;
}

std::shared_ptr<Win32Host> Win32Host::start(
    const Options &options, std::function<std::shared_ptr<ViewController>()> makeRootViewController
) {
    enablePerMonitorDpiAwareness();
    auto host = std::shared_ptr<Win32Host>(new Win32Host());
    State &state = *host->state_;
    state.options = options;

    ipr::setDiagnosticSink([](const ipr::Diagnostic &diagnostic) {
        if (diagnostic.level == ipr::DiagnosticLevel::Trace) {
            return;
        }
        std::fprintf(
            stderr,
            "IPR [%s]: %.*s\n",
            diagnostic.category ? diagnostic.category : "WebGPU",
            static_cast<int>(diagnostic.message.size()),
            diagnostic.message.data()
        );
    });

    state.windowScene = std::make_shared<WindowScene>();
    // What no window covers shows black, matching the other platform hosts.
    state.windowScene->layer()->setBackgroundColor({0, 0, 0, 1});
    state.windowScene->setMediaTimeSource([] { return nowSeconds(); });
    state.contentWindow = std::make_shared<Window>();
    state.windowScene->addWindow(state.contentWindow);
    state.homeIndicatorWindow = std::make_shared<HomeIndicatorWindow>();
    state.homeGrabberView = std::make_shared<HomeGrabberView>();
    state.windowScene->addWindow(state.homeIndicatorWindow);
    state.homeIndicatorWindow->addSubview(state.homeGrabberView);

    State *raw = &state;
    state.windowScene->setPointerLockRequestHandler([raw](bool prefers) {
        if (raw->hwnd) {
            raw->requestPointerLock(prefers);
        }
    });
    state.windowScene->setDrawnPointerRequestHandler([raw](bool prefers) {
        raw->prefersDrawnPointer = prefers;
        raw->setDrawsPointer(prefers);
    });
    state.windowScene->setHomeIndicatorAutoHiddenHandler([raw] {
        if (raw->homeGrabberView) {
            raw->homeGrabberView->updateAutoHideState();
        }
        raw->wake();
    });

    // Start the asynchronous adapter request before building the view hierarchy so GPU discovery
    // overlaps CPU setup; the completion runs inside DeviceRequest::processEvents on the frame timer.
    state.request = ipr::webgpu::DeviceRequest::start([raw](std::unique_ptr<ipr::webgpu::Device> device) {
        raw->deviceDidArrive(std::move(device));
    });

    if (!state.createWindow()) {
        return host;
    }
    setDarkTitleBar(state.hwnd, false);

    // Apply the appearance, safe area and client size before building and attaching the root view
    // controller, so controllers and views configure once at their actual idiom, size class,
    // appearance and display scale.
    state.updateEnvironment();
    state.updateSize();

    if (makeRootViewController) {
        if (const auto rootViewController = makeRootViewController()) {
            state.contentWindow->setRootViewController(rootViewController);
            state.root = rootViewController->view();
        }
    }
    state.contentWindow->makeKeyAndVisible();
    if (state.windowScene->prefersHomeIndicatorAutoHidden()) {
        state.homeGrabberView->updateAutoHideState();
    }
    if (state.options.darkTitleBar) {
        setDarkTitleBar(state.hwnd, state.appearance == UserInterfaceStyle::Dark);
    }
    ShowWindow(state.hwnd, SW_SHOW);
    UpdateWindow(state.hwnd);
    SetFocus(state.hwnd);

    if (!state.request) {
        state.fail("WebGPU is not available on this system.");
        return host;
    }
    raw->wake();
    return host;
}

std::shared_ptr<Win32Host> Win32Host::start(const Options &options, std::shared_ptr<ViewController> rootViewController) {
    return start(options, [controller = std::move(rootViewController)]() mutable { return std::move(controller); });
}

std::shared_ptr<Win32Host> Win32Host::start(const Options &options, std::shared_ptr<View> rootView) {
    auto controller = std::make_shared<ViewController>();
    controller->setView(std::move(rootView));
    return start(options, std::move(controller));
}

const std::shared_ptr<WindowScene> &Win32Host::windowScene() const {
    return state_->windowScene;
}

const std::shared_ptr<Window> &Win32Host::contentWindow() const {
    return state_->contentWindow;
}

const std::shared_ptr<HomeGrabberView> &Win32Host::homeGrabberView() const {
    return state_->homeGrabberView;
}

WGPUDevice Win32Host::device() const {
    return state_->device ? state_->device->device() : nullptr;
}

void Win32Host::setDeviceHandler(std::function<void(WGPUDevice device)> handler) {
    state_->deviceHandler = std::move(handler);
    if (state_->deviceHandler && state_->device && state_->renderer) {
        state_->deviceHandler(state_->device->device());
        state_->renderer->setNeedsRedraw();
    }
}

void Win32Host::setDevicePreparationHandler(
    std::function<void(WGPUDevice device, std::function<void(bool)> completion)> handler
) {
    state_->devicePreparationHandler = std::move(handler);
    if (state_->devicePreparationHandler && state_->device && state_->renderer && !state_->failed) {
        State *raw = state_.get();
        ++raw->pendingPreparations;
        raw->devicePreparationHandler(raw->device->device(), [raw](bool succeeded) {
            raw->finishPreparation(succeeded);
        });
        raw->wake();
    }
}

int Win32Host::run() {
    State &state = *state_;
    if (!state.hwnd) {
        return 1;
    }
    state.running = true;
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    state.running = false;
    return static_cast<int>(message.wParam);
}

void Win32Host::close() {
    if (state_->hwnd) {
        PostMessageW(state_->hwnd, WM_CLOSE, 0, 0);
    }
}
} // namespace uiui
