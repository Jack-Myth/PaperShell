#pragma once

#include "render/IconCache.h"
#include <windows.h>

#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace PaperShell {

enum class WindowSnapMode {
    LeftHalf,
    RightHalf,
    TopHalf,
    BottomHalf,
    Center,
    NextMonitor
};

struct TrackedWindow {
    HWND hwnd = nullptr;
    DWORD pid = 0;
    std::wstring title;
    std::wstring exePath;
    std::wstring appUserModelId;      // Window PKEY_AppUserModel_ID or packaged process AUMID
    bool isPackagedAumid = false;     // True only for MSIX/UWP GetApplicationUserModelId (launchable via AppsFolder)
    std::wstring relaunchExePath;     // Parsed executable from PKEY_AppUserModel_RelaunchCommand (e.g., steam.exe for steamwebhelper)
    std::wstring relaunchDisplayName; // Parsed friendly name from PKEY_AppUserModel_RelaunchDisplayNameResource
    bool propsQueried = false;
    bool isActive = false;
    bool isMinimized = false;
    bool isFlashing = false;
    bool iconAttempted = false;
    IconPixelsPtr icon;
};

class WindowTracker {
public:
    WindowTracker() = default;
    ~WindowTracker() { Shutdown(); }

    bool Initialize(HWND hostHwnd, IWICImagingFactory* wic);
    void Shutdown();

    void RefreshAll();
    void HandleShellHookMessage(WPARAM wParam, LPARAM lParam);

    const std::vector<TrackedWindow>& GetWindows() const { return windows_; }
    std::vector<TrackedWindow> GetWindowsMru() const;

    static bool IsTaskbarWindow(HWND hwnd);
    static void ActivateOrToggleWindow(HWND hwnd);
    static void BringToFront(HWND hwnd);
    static void MinimizeWindow(HWND hwnd);
    static void MaximizeOrRestoreWindow(HWND hwnd);
    static bool IsWindowMaximized(HWND hwnd);
    static bool CanMaximizeWindow(HWND hwnd);
    static bool IsWindowTopMost(HWND hwnd);
    static void ToggleTopMost(HWND hwnd);
    static void SnapWindow(HWND hwnd, WindowSnapMode mode);
    static void CloseWindow(HWND hwnd);
    static bool TerminateWindowProcess(HWND hwnd);
    static void LaunchNewInstance(const std::wstring& exePath);
    static void RunAsAdmin(const std::wstring& exePath);
    static void OpenFileLocation(const std::wstring& exePath);
    static std::wstring QueryFriendlyAppName(const std::wstring& exePath, const std::wstring& fallbackTitle);

    void SetOnChanged(std::function<void()> cb) { onChanged_ = std::move(cb); }
    void SetOnGeometryChanged(std::function<void()> cb) { onGeometryChanged_ = std::move(cb); }
    void SetSuppressNativeShellUi(bool suppressStartMenu);

private:
    static void CALLBACK WinEventProc(
        HWINEVENTHOOK hook,
        DWORD event,
        HWND hwnd,
        LONG idObject,
        LONG idChild,
        DWORD idEventThread,
        DWORD dwmsEventTime
    );

    void OnWinEvent(DWORD event, HWND hwnd);
    void UpsertWindow(HWND hwnd);
    void RemoveWindow(HWND hwnd);
    void UpdateForeground(HWND fgHwnd);
    void TouchMru(HWND hwnd);
    void TrySuppressNativeShellWindow(HWND hwnd);
    bool ExtractWindowIcon(HWND hwnd, const std::wstring& exePath, IconPixelsPtr& outPixels);
    static void QueryWindowAppProperties(HWND hwnd, DWORD pid, TrackedWindow& item);
    static std::wstring QueryProcessPath(DWORD pid);
    void NotifyChanged();

    static WindowTracker* instance_;

    HWND hostHwnd_ = nullptr;
    IWICImagingFactory* wic_ = nullptr;
    bool shellHookRegistered_ = false;
    HWINEVENTHOOK eventHook1_ = nullptr;
    HWINEVENTHOOK eventHookShowHide_ = nullptr;
    HWINEVENTHOOK eventHookName_ = nullptr;
    HWINEVENTHOOK eventHookCloak_ = nullptr;

    std::vector<TrackedWindow> windows_;
    std::vector<HWND> mruOrder_;
    std::unordered_map<std::wstring, IconPixelsPtr> exeIconCache_;
    std::function<void()> onChanged_;
    std::function<void()> onGeometryChanged_;
    bool suppressStartMenu_ = false;
};

} // namespace PaperShell
