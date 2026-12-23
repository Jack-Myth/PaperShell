#pragma once

#include <windows.h>
#include <functional>

namespace PaperShell {

inline constexpr UINT WM_PAPERSHELL_APPBAR = WM_APP + 101;

// Reserves the top work area cleanly in BOTH Dev/Soft mode (SHAppBarMessage)
// and Hard Shell mode (SPI_SETWORKAREA fallback when Explorer is absent).
class AppBarManager {
public:
    AppBarManager() = default;
    ~AppBarManager() { Unregister(); }

    bool RegisterTopBar(HWND hwnd, int pixelHeight, bool hardShellMode);
    void UpdateTopBar(int pixelHeight);
    void Unregister();

    // Call from TopBarWindow's WndProc on WM_PAPERSHELL_APPBAR
    void HandleAppBarNotification(WPARAM wParam, LPARAM lParam);

    // Fullscreen detection (checks both ABN_FULLSCREENAPP and active foreground window geometry)
    bool IsFullscreenAppActive(HWND excludeHwnd1 = nullptr, HWND excludeHwnd2 = nullptr) const;

    RECT GetAssignedRect() const { return assignedRect_; }

    void SetOnFullscreenChanged(std::function<void(bool)> cb) { onFullscreenChanged_ = std::move(cb); }
    void SetOnPositionChanged(std::function<void(const RECT&)> cb) { onPositionChanged_ = std::move(cb); }

private:
    void ApplyWorkAreaHardMode(int pixelHeight);
    void RestoreWorkAreaHardMode();

    HWND hwnd_ = nullptr;
    bool registered_ = false;
    bool hardMode_ = false;
    int pixelHeight_ = 36;
    RECT assignedRect_{};
    RECT savedWorkArea_{};
    bool hasSavedWorkArea_ = false;
    bool abnFullscreen_ = false;

    std::function<void(bool)> onFullscreenChanged_;
    std::function<void(const RECT&)> onPositionChanged_;
};

} // namespace PaperShell
