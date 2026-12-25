# Created by ktiays on 2026/12/25.
# Copyright (c) 2026 ktiays. All rights reserved.

# The native Windows host and KitGallery: UiUi over IPR's WebGPU backend (Dawn over D3D12), built
# with MSVC or clang-cl against the Windows SDK (Platform/Win32, Typeset's DirectWrite engine, and
# Direct2D/WIC rasterization).
if(NOT TARGET IPRWebGPU)
    message(FATAL_ERROR "The Win32 build requires IPR's WebGPU backend: configure with -DIPR_WEBGPU=ON")
endif()

add_library(UiUiWin32 STATIC
    Platform/Win32/UiUiWin32Host.cpp
)
add_library(UiUi::Win32 ALIAS UiUiWin32)
target_include_directories(UiUiWin32
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/Platform/Win32/include"
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
)
target_link_libraries(UiUiWin32 PUBLIC UiUi::UiUi IPRWebGPU user32 gdi32 dwmapi)
target_compile_definitions(UiUiWin32
    PRIVATE
        NOMINMAX
        WIN32_LEAN_AND_MEAN
        UNICODE
        _UNICODE
        _WIN32_WINNT=0x0A00
        WINVER=0x0A00
)
set_target_properties(UiUiWin32 PROPERTIES
    CXX_EXTENSIONS OFF
)

# KitGallery.resources compiled directly into static storage so the gallery reads wallpapers without
# runtime files, as the browser and Android builds do.
set(UIUI_WIN32_GALLERY_RESOURCES_SOURCE "${CMAKE_CURRENT_BINARY_DIR}/Resources/KitGalleryWindowsResources.cpp")
add_custom_command(OUTPUT "${UIUI_WIN32_GALLERY_RESOURCES_SOURCE}"
    COMMAND "${Python3_EXECUTABLE}" "${UIUI_RESOURCE_COMPILER}" "${UIUI_GALLERY_RESOURCE_MANIFEST}"
        --allow-missing-images
        --symbol kitGalleryResourceArchive
        --embed "${UIUI_WIN32_GALLERY_RESOURCES_SOURCE}"
    DEPENDS "${UIUI_GALLERY_RESOURCE_MANIFEST}" ${UIUI_GALLERY_RESOURCE_INPUTS} "${UIUI_RESOURCE_COMPILER}"
    VERBATIM)

# The split-view gallery and the shared scenes its pages use; KitGallery/Windows supplies the window
# host and the software drawing surface for generated tab images.
add_executable(KitGalleryWin32 WIN32
    KitGallery/Windows/main.cpp
    "${UIUI_WIN32_GALLERY_RESOURCES_SOURCE}"
    Platform/Win32/MsvcStlShims.cpp
    KitGallery/Windows/Drawing/GalleryCanvas.cpp
    KitGallery/Darwin/KitGalleryIOS/Gallery/GalleryListViewController.cpp
    KitGallery/Darwin/KitGalleryIOS/Gallery/GalleryListPage.cpp
    KitGallery/Darwin/KitGalleryIOS/Gallery/GalleryPages.cpp
    KitGallery/Darwin/KitGallery/Gallery/GalleryScene.cpp
    KitGallery/Darwin/KitGallery/Gallery/Text/GalleryLabel.cpp
    KitGallery/Darwin/KitGallery/Gallery/Wallpaper/GalleryWallpaper.cpp
    KitGallery/Darwin/KitGallery/Components/Button/ButtonDemo.cpp
    KitGallery/Darwin/KitGallery/Components/CollectionView/CollectionViewDemo.cpp
    KitGallery/Darwin/KitGallery/Components/ContextMenu/ContextMenuDemo.cpp
    KitGallery/Darwin/KitGallery/Components/Alert/AlertDemo.cpp
    KitGallery/Darwin/KitGallery/Components/Foundation/FoundationDemo.cpp
    KitGallery/Darwin/KitGallery/Components/Navigation/NavigationDemo.cpp
    KitGallery/Darwin/KitGallery/Components/ScrollView/ScrollViewDemo.cpp
    KitGallery/Darwin/KitGallery/Components/Text/TextDemo.cpp
    KitGallery/Darwin/KitGallery/Components/TabBar/TabBarDemo.cpp
    KitGallery/Darwin/KitGallery/Components/Interactions/FlexDemo.cpp
    KitGallery/Darwin/KitGallery/Components/LiquidLens/LiquidLensDemo.cpp
    KitGallery/Darwin/KitGallery/Components/SegmentedControl/SegmentedControlDemo.cpp
    KitGallery/Darwin/KitGallery/Components/PickerView/PickerViewDemo.cpp
    KitGallery/Darwin/KitGallery/Components/Pointer/PointerDemo.cpp
)
target_include_directories(KitGalleryWin32 PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(KitGalleryWin32 PRIVATE UiUi::Win32 shell32)
target_compile_definitions(KitGalleryWin32
    PRIVATE
        NOMINMAX
        WIN32_LEAN_AND_MEAN
        UNICODE
        _UNICODE
        _WIN32_WINNT=0x0A00
        WINVER=0x0A00
)
set_target_properties(KitGalleryWin32 PROPERTIES
    OUTPUT_NAME "KitGallery"
    CXX_EXTENSIONS OFF
)

# Dawn loads its D3D shader compilers (dxcompiler.dll and d3dcompiler_47.dll, plus dxil.dll for
# signing) from beside the executable. Copy them from the Windows SDK's D3D redistributable.
set(UIUI_WIN32_D3D_REDIST_DIR "${WindowsSdkDir}Redist/D3D/x64")
if(NOT EXISTS "${UIUI_WIN32_D3D_REDIST_DIR}/dxcompiler.dll" AND DEFINED ENV{WindowsSdkDir})
    set(UIUI_WIN32_D3D_REDIST_DIR "$ENV{WindowsSdkDir}Redist/D3D/x64")
endif()
if(NOT EXISTS "${UIUI_WIN32_D3D_REDIST_DIR}/dxcompiler.dll")
    file(GLOB _uiui_dxcompiler_candidates
        "C:/Program Files (x86)/Windows Kits/10/Redist/D3D/x64/dxcompiler.dll"
        "C:/Program Files (x86)/Windows Kits/10/bin/*/x64/dxcompiler.dll"
    )
    if(_uiui_dxcompiler_candidates)
        list(SORT _uiui_dxcompiler_candidates)
        list(GET _uiui_dxcompiler_candidates -1 _uiui_dxcompiler_chosen)
        get_filename_component(UIUI_WIN32_D3D_REDIST_DIR "${_uiui_dxcompiler_chosen}" DIRECTORY)
    endif()
endif()
if(EXISTS "${UIUI_WIN32_D3D_REDIST_DIR}/dxcompiler.dll")
    add_custom_command(TARGET KitGalleryWin32 POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${UIUI_WIN32_D3D_REDIST_DIR}/dxcompiler.dll" "$<TARGET_FILE_DIR:KitGalleryWin32>"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${UIUI_WIN32_D3D_REDIST_DIR}/d3dcompiler_47.dll" "$<TARGET_FILE_DIR:KitGalleryWin32>"
        VERBATIM)
    if(EXISTS "${UIUI_WIN32_D3D_REDIST_DIR}/dxil.dll")
        add_custom_command(TARGET KitGalleryWin32 POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "${UIUI_WIN32_D3D_REDIST_DIR}/dxil.dll" "$<TARGET_FILE_DIR:KitGalleryWin32>"
            VERBATIM)
    endif()
else()
    message(WARNING
        "dxcompiler.dll was not found in the Windows SDK's Redist/D3D/x64 directory; copy it (and "
        "d3dcompiler_47.dll) beside KitGallery.exe or Dawn's D3D12 backend cannot create a device.")
endif()
