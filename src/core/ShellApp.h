#pragma once

#include "core/AppBarManager.h"
#include "core/AppCatalog.h"
#include "core/DesktopHost.h"
#include "core/HotkeyManager.h"
#include "core/ShellSettings.h"
#include "core/SystemStatusService.h"
#include "core/TrayService.h"
#include "core/WindowTracker.h"
#include "render/D2DContext.h"
#include "ui/ClipboardHistoryWindow.h"
#include "ui/DockWindow.h"
#include "ui/HotCornerManager.h"
#include "ui/SettingsWindow.h"
#include "ui/StartScreenWindow.h"
#include "ui/StickyNoteEditorWindow.h"
#include "ui/TaskViewWindow.h"
#include "ui/TopBarWindow.h"

#include <windows.h>

namespace PaperShell {

enum class RunMode {
    Auto,
    DevSoft,   // Explorer is running: hide its taskbar safely & restore on exit
    HardShell  // Standalone Winlogon\Shell: host wallpaper + native Shell_TrayWnd tray
};

class ShellApp {
public:
    ShellApp() = default;
    ~ShellApp() { Shutdown(); }

    bool Initialize(HINSTANCE hInst, RunMode requestedMode);
    int RunMessageLoop();
    void Shutdown();

    // Emergency restore callable from crash / atexit handlers
    static void RestoreExplorerTaskbars();

private:
    static LRESULT CALLBACK ControlWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleControlMessage(UINT msg, WPARAM wParam, LPARAM lParam);

    void HideExplorerTaskbars();
    void InitializeHardShellEnvironment();
    void LaunchHardShellSystemHelpers();
    void CleanupHardShellEnvironment();
    void LaunchStartupAppsOnce(bool includeRegistryRun);
    void ApplyAllSettings(const ShellSettings& updated, bool rebuildTextures);
    void ExecuteHotCornerAction(HotCornerAction action);
    void ToggleDesktopWindows();
    bool HasActiveAnimation() const;

    HINSTANCE hInst_ = nullptr;
    HWND controlHwnd_ = nullptr;
    UINT wmShellHook_ = 0;
    bool hardShellMode_ = false;
    bool explorerHidden_ = false;
    bool endingSession_ = false;
    bool shutdownDone_ = false;
    bool hasSavedMinimizedMetrics_ = false;
    MINIMIZEDMETRICS savedMinimizedMetrics_{};

    ShellSettings settings_;
    D2DContext d2d_;
    AppBarManager appBar_;
    WindowTracker windowTracker_;
    AppCatalog appCatalog_;
    TrayService trayService_;
    SystemStatusService systemStatus_;
    HotkeyManager hotkeyManager_;
    DesktopHost desktopHost_;

    TopBarWindow topBar_;
    DockWindow dock_;
    HotCornerManager hotCorners_;
    TaskViewWindow taskView_;
    ClipboardHistoryWindow clipboardHistory_;
    StartScreenWindow startScreen_;
    SettingsWindow settingsWindow_;
    StickyNoteEditorWindow noteEditor_;
    bool startScreenVisible_ = false;
    bool taskViewVisible_ = false;
};

} // namespace PaperShell
