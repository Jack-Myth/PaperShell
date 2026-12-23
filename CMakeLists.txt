cmake_minimum_required(VERSION 3.24)
cmake_policy(SET CMP0091 NEW)
project(PaperShell LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# Static MSVC runtime (/MT) so PaperShell.exe is a true standalone single-file executable
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_executable(PaperShell WIN32
    src/main.cpp
    src/render/ResourceIds.h
    src/render/PaperTheme.h
    src/render/D2DContext.h
    src/render/D2DContext.cpp
    src/render/PaperTextures.h
    src/render/PaperTextures.cpp
    src/render/IconCache.h
    src/render/IconCache.cpp
    src/render/LayeredSurface.h
    src/render/LayeredSurface.cpp
    src/core/AppBarManager.h
    src/core/AppBarManager.cpp
    src/core/WindowTracker.h
    src/core/WindowTracker.cpp
    src/core/AppCatalog.h
    src/core/AppCatalog.cpp
    src/core/ShellSettings.h
    src/core/ShellSettings.cpp
    src/core/StartPinsStore.h
    src/core/StartPinsStore.cpp
    src/core/TrayService.h
    src/core/TrayService.cpp
    src/core/SystemStatusService.h
    src/core/SystemStatusService.cpp
    src/core/HotkeyManager.h
    src/core/HotkeyManager.cpp
    src/core/DesktopHost.h
    src/core/DesktopHost.cpp
    src/core/DesktopIconModel.h
    src/core/DesktopIconModel.cpp
    src/core/ShellApp.h
    src/core/ShellApp.cpp
    src/ui/TopBarWindow.h
    src/ui/TopBarWindow.cpp
    src/ui/TrayFlyoutWindow.h
    src/ui/TrayFlyoutWindow.cpp
    src/ui/DockPreviewWindow.h
    src/ui/DockPreviewWindow.cpp
    src/ui/DockWindow.h
    src/ui/DockWindow.cpp
    src/ui/HotCornerManager.h
    src/ui/HotCornerManager.cpp
    src/ui/TaskViewWindow.h
    src/ui/TaskViewWindow.cpp
    src/ui/ClipboardHistoryWindow.h
    src/ui/ClipboardHistoryWindow.cpp
    src/ui/StartScreenWindow.h
    src/ui/StartScreenWindow.cpp
    src/ui/SettingsWindow.h
    src/ui/SettingsWindow.cpp
    src/ui/StickyNoteEditorWindow.h
    src/ui/StickyNoteEditorWindow.cpp
    resources/PaperShell.rc
    resources/app.manifest
)

target_include_directories(PaperShell PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_definitions(PaperShell PRIVATE
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    _WIN32_WINNT=0x0A00
    NTDDI_VERSION=0x0A00000C
)

if (MSVC)
    target_compile_options(PaperShell PRIVATE
        /W4
        /utf-8
        /permissive-
        /Zc:__cplusplus
        /wd4100
        /wd4201
    )
    target_link_options(PaperShell PRIVATE
        /SUBSYSTEM:WINDOWS
        /MANIFEST:EMBED
        /MANIFESTUAC:NO
        /MANIFESTINPUT:${CMAKE_CURRENT_SOURCE_DIR}/resources/app.manifest
    )
endif()

target_link_libraries(PaperShell PRIVATE
    d2d1
    dwrite
    dcomp
    dwmapi
    dxgi
    d3d11
    windowscodecs
    shell32
    shlwapi
    ole32
    oleaut32
    propsys
    comctl32
    comdlg32
    uxtheme
    powrprof
    iphlpapi
    imm32
    advapi32
    user32
    gdi32
    version
    uiautomationcore
)

add_custom_command(TARGET PaperShell POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:PaperShell>/textures"
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_CURRENT_SOURCE_DIR}/resources/textures"
        "$<TARGET_FILE_DIR:PaperShell>/textures"
)

# Safe Winlogon\Shell trampoline (uiAccess="false") so userinit.exe CreateProcessW succeeds
# and ShellExecuteExW launches uiAccess="true" PaperShell.exe silently with Medium+UI integrity.
add_executable(PaperShellBoot WIN32
    src/boot/PaperShellBoot.cpp
    resources/boot.manifest
)

target_compile_definitions(PaperShellBoot PRIVATE
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    _WIN32_WINNT=0x0A00
)

if (MSVC)
    target_compile_options(PaperShellBoot PRIVATE /W4 /utf-8 /permissive-)
    target_link_options(PaperShellBoot PRIVATE
        /SUBSYSTEM:WINDOWS
        /MANIFEST:EMBED
        /MANIFESTUAC:NO
        /MANIFESTINPUT:${CMAKE_CURRENT_SOURCE_DIR}/resources/boot.manifest
    )
endif()

target_link_libraries(PaperShellBoot PRIVATE shell32 user32)
