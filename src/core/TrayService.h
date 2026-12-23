#pragma once

#include "render/IconCache.h"
#include <windows.h>

#include <functional>
#include <string>
#include <unordered_set>
#include <vector>

namespace PaperShell {

struct TrayIconEntry {
    HWND ownerHwnd = nullptr;
    UINT uID = 0;
    GUID guid{};
    bool hasGuid = false;
    UINT callbackMessage = 0;
    UINT version = 0;
    bool hidden = false;
    bool showStandardTip = true; // For v4 icons: true only if NIF_SHOWTIP is set; false means app draws its own hover popup (e.g., QQ message box)
    bool fallbackIconAttempted = false;
    uint64_t iconVersion = 0;    // Incremented only when icon pixels actually change
    std::wstring tooltip;
    std::wstring exeName;
    std::wstring stableKey; // Persistent key across restarts (GUID or exeName#uID)
    IconPixels icon;
    RECT lastScreenRect{};
};

// Native Windows System Tray Host (Shell_TrayWnd / TrayNotifyWnd) working in BOTH
// DevSoft coexistence mode (takes over above hidden Explorer tray and restores on exit)
// and Hard Shell mode (standalone Winlogon\Shell).
class TrayService {
public:
    TrayService() = default;
    ~TrayService() { Shutdown(); }

    bool Initialize(HINSTANCE hInst, IWICImagingFactory* wic, bool hostNativeTray);
    void Shutdown();

    bool IsHostingNativeTray() const { return trayHwnd_ != nullptr; }
    HWND GetTrayHwnd() const { return trayHwnd_; }
    const std::vector<TrayIconEntry>& GetIcons() const { return icons_; }

    // Trigger running applications to re-register their tray icons with PaperShell
    void RequestRebroadcast();

    // Ensure PaperShell's Shell_TrayWnd stays above hidden Explorer Shell_TrayWnd in Z-order
    void EnsureTopmostZOrder();

    // Update screen rect reported back to Shell_NotifyIconGetRect
    void UpdateIconScreenRect(size_t index, const RECT& screenRect);

    // Forward mouse events on a tray icon to its owning application
    void SendMouseEvent(size_t index, UINT mouseMsg, POINT screenPt);

    // Notify NOTIFYICON_VERSION_4 apps when hover popup should open/close (NIN_POPUPOPEN / NIN_POPUPCLOSE)
    void SendPopupEvent(size_t index, bool open, POINT screenPt);

    // Returns false if a v4 app handles its own rich hover popup (NIF_SHOWTIP not set)
    bool ShouldShowDefaultTooltip(size_t index) const;

    // Remove icons whose owner window no longer exists
    void PruneDeadIcons();

    // Pinning preference between TopBar and Overflow drawer (persisted in %APPDATA%\PaperShell\tray_pins.txt)
    bool IsShownOnTopBar(size_t index, int maxAutoVisible = 5) const;
    std::vector<size_t> GetTopBarVisibleIndices(int maxAutoVisible = 5) const;
    bool IsExplicitlyPinned(const std::wstring& stableKey) const;
    void SetPinnedToTopBar(const std::wstring& stableKey, bool pinned);
    void TogglePinnedToTopBar(size_t index, int maxAutoVisible = 5);

    void SetOnChanged(std::function<void()> cb) { onChanged_ = std::move(cb); }

private:
    static LRESULT CALLBACK TrayWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleTrayMessage(UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleCopyData(const COPYDATASTRUCT* cds);

    int FindIconIndex(HWND owner, UINT uID, const GUID* guid, bool useGuid) const;
    void EnsureIconMetadata(TrayIconEntry& entry);
    void LoadPinPreferences();
    void SavePinPreferences() const;
    static std::wstring GetPinPrefsPath();

    void BroadcastTaskbarCreated();
    void NotifyChanged();

    IWICImagingFactory* wic_ = nullptr;
    HWND trayHwnd_ = nullptr;
    HWND notifyHwnd_ = nullptr;
    HWND sysPagerHwnd_ = nullptr;
    UINT wmTaskbarCreated_ = 0;

    std::vector<TrayIconEntry> icons_;
    std::unordered_set<std::wstring> pinnedKeys_;   // Explicitly pinned to TopBar
    std::unordered_set<std::wstring> overflowKeys_; // Explicitly moved to Overflow drawer
    std::function<void()> onChanged_;
};

} // namespace PaperShell
