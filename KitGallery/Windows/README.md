# KitGallery for Windows

UiUi's native Windows host: the shared split-view gallery compiled into a Win32 window and rendered
by IPR's WebGPU backend (Dawn over D3D12) — no WebView, Electron or browser engine involved.

## What the Windows platform layer provides

| Piece | Where | Implementation |
| --- | --- | --- |
| Window, message loop, frame timer, input | `Platform/Win32/UiUiWin32Host.cpp` | Win32 `CreateWindowExW`, per-monitor DPI v2, WebGPU swapchain from the window's `HWND` (`WGPUSurfaceSourceWindowsHWND`), mouse / touch / pen / wheel / keyboard translation into UiUi events, hover, drawn pointer, pointer lock |
| Text engine (Typeset) | `Typeset/Platform/Windows/` | DirectWrite for fonts, layout measurement, grapheme and line-break segmentation; Direct2D + WIC for glyph rasterization into premultiplied BGRA8 bitmaps |
| Vector symbols | `Platform/Win32/Images/PathRasterizer.cpp` | The portable software scan-converter (4x4 supersampled), shared in spirit with Android's fallback |
| Image decoding | `Platform/Win32/Images/ImageDecoder.cpp` | WIC (PNG, JPEG, GIF, BMP, …) into premultiplied BGRA8 |
| Resources | `Platform/Win32/Resources/ResourceLocation.cpp` | `KitGallery.resources` compiled into static storage (like Web/Android); optional `UiUi.resources` beside the executable |
| Default writing direction | `Platform/Win32/Application/DefaultWritingDirection.cpp` | `GetLocaleInfoEx(LOCALE_IREADINGLAYOUT)` |
| Gallery drawing surface | `KitGallery/Windows/Drawing/GalleryCanvas.cpp` | Software 2D canvas (rects, ellipses, bilinear image scaling, premultiplied alpha) |
| Build | `cmake/Win32.cmake` | `UiUiWin32` static library and the `KitGallery` windowed executable |

## Requirements

- Windows 10 1703 or later (x64); Windows 11 recommended. D3D12 GPU drivers.
- Visual Studio 2022 or 2026 with the **Desktop development with C++** workload (MSVC v143/v145,
  Windows 10/11 SDK). Ninja and CMake 3.20+ (both ship with Visual Studio).
- Python 3 (used by IPR's Dawn fetch script and UiUi's resource compiler).
- No manual dependency download: the first CMake configure runs IPR's `Scripts/fetch-dawn.py`
  automatically when `External/IPR/External/Dawn` is missing (IPR itself is fetched by
  `script/fetch_ipr.py`).

> **IPR patches for MSVC.** IPR's portable core is built with Clang on Apple/Android/Web; the
> Windows build uses the local `External/IPR` checkout, which carries small MSVC compatibility
> patches: `Path/AtlasPolicy.cpp` (no `__builtin_mul_overflow`), `Path/PathValidity.cpp` and
> `Path/PathStroke.cpp` (128-bit predicates via `Path/WideInt.h` instead of GNU `__int128`), and
> `Scripts/embed-shaders.py` (shader literals chunked below MSVC's 16,380-byte limit). If you
> re-fetch IPR from upstream, restore those patches or configure a checkout that includes them.

## Build and run

From a **Developer Command Prompt / PowerShell** (so `cl`, `cmake` and `ninja` are on `PATH`), in
the UiUi root:

```powershell
python script/fetch_ipr.py
cmake -S . -B .build/win -G Ninja -DCMAKE_BUILD_TYPE=Release -DIPR_WEBGPU=ON -DUIUI_BUILD_TESTS=ON
cmake --build .build/win --target KitGalleryWin32
.\.build\win\KitGallery.exe
```

Or simply double-click `run_windows.bat` in the repository root: it locates Visual Studio's
`vcvars64.bat`, configures and builds when needed, and launches the gallery.

The build copies `dxcompiler.dll` from the Windows SDK's `Redist\D3D\x64` directory beside
`KitGallery.exe`; it is the one external file the D3D12 renderer needs — Dawn loads it from there to
compile its shaders. `d3dcompiler_47.dll` (Dawn's FXC fallback) is part of Windows 10/11 and needs
no copying, and `dxil.dll` is not required. `KitGallery.exe` links the MSVC runtime dynamically
(`/MD`): Visual Studio installs it system-wide; to run on a machine without the VC++ Redistributable,
ship `msvcp140.dll`, `msvcp140_atomic_wait.dll`, `vcruntime140.dll` and `vcruntime140_1.dll`
beside the executable.

### Command-line options

| Option | Effect |
| --- | --- |
| `--component=<name>` (or `--component <name>`) | Opens a component page directly; names are the gallery's component titles (`Slider`, `Switch`, `Text`, `Pointer`, `Tab Bar`, …) |
| `--appearance=dark` / `--appearance=light` | Overrides the system app theme |
| `--width=<points>` / `--height=<points>` | Initial client size in logical points (default 1280 × 800) |

Without `--component` the gallery opens its default page. The window title bar follows the system
light/dark app theme; the window is per-monitor DPI aware v2 and reflows between the pad (sidebar +
secondary column) and phone (navigation stack) layouts at 700 points wide.

### Tests

The platform-independent test suites run natively on Windows and the Typeset tests exercise the
DirectWrite engine:

```powershell
cmake --build .build/win
ctest --test-dir .build/win --output-on-failure
```

All 31 suites pass, including `TypesetTests` (layout, truncation, bidi, hit testing, caret offsets,
and pixel-exact region rasterization against the whole canvas) and `UiUiResourceBundleTests`.

## Controls

- **Mouse**: clicks and drags behave as in the browser gallery. A primary-button press while UiUi
  does not draw its pointer simulates a touch, so click-and-drag scrolls lists and drags sliders;
  the secondary button stays a pointer press (context menus, Control-click equivalents).
- **Wheel / precision touchpad**: notched wheels scroll discretely (with the same inertia heuristics
  as the browser host); fractional wheel deltas scroll continuously; Control+wheel pinches.
- **Keyboard**: Escape (also cancels active input), Return, Space, Tab, arrows and Backspace/Delete
  map to UiUi keys; typed characters are translated through the active keyboard layout.
- **Touch and pen**: Windows Pointer input (`WM_POINTER`) for touchscreens and pens, with pressure.
- **Drawn pointer / pointer lock**: the Pointer page's *Show Custom Pointer* hides the system cursor
  and lets UiUi draw its own pointer, and *Lock Pointer* captures and clips the cursor and feeds a
  virtual pointer clamped to the window.

## Known limitations

- Color emoji are rasterized through the legacy Direct2D render target as monochrome glyph outlines;
  they display in black rather than in color.
- No IME composition, text input caret or accessibility (UI Automation) bridge yet.
- Touchpad pinch/rotate gestures (`WM_GESTURE`) are not translated; pinch zoom works through
  Control+wheel.
- The window uses a standard DWM title bar (dark-aware) rather than custom-drawn caption buttons.

## MSVC toolset note

Dawn's prebuilt Windows static library is linked with the current MSVC toolset (VS 2026 / v145 in
the verified setup). Its STL expects three vectorized unsigned helpers that VS 2026's STL no longer
exports (`__std_min_element_4u`, `__std_min_element_8u`, `__std_max_element_4u`);
`Platform/Win32/MsvcStlShims.cpp` provides them with identical semantics so `webgpu_dawn.lib`
links cleanly.
