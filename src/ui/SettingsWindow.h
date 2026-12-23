#pragma once

#include "core/ShellSettings.h"
#include <windows.h>
#include <functional>

namespace PaperShell {

// Clean native Win32 Settings window with DPI-aware Segoe UI controls and instant live hot-reload.
class SettingsWindow {
public:
    SettingsWindow() = default;
    ~SettingsWindow() { Shutdown(); }

    void Show(HINSTANCE hInst, const ShellSettings& currentSettings);
    void Shutdown();
    bool IsOpen() const { return hwnd_ != nullptr && IsWindow(hwnd_); }
    HWND GetHwnd() const { return hwnd_; }

    // Called live whenever user adjusts any setting: (newSettings, textureStrengthChanged)
    std::function<void(const ShellSettings&, bool)> onSettingsChanged;
    // Called when user clicks "进入布局编辑模式" inside Settings
    std::function<void()> onEnterEditMode;

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam);

    void CreateControls();
    void SyncControlsFromSettings();
    void UpdateValueLabels();
    void NotifyChanged(bool rebuildTextures);

    int S(int px) const; // DPI scale helper

    HINSTANCE hInst_ = nullptr;
    HWND hwnd_ = nullptr;
    UINT dpi_ = 96;
    HFONT fontMain_ = nullptr;
    HFONT fontBold_ = nullptr;
    HBRUSH bgBrush_ = nullptr;

    ShellSettings settings_;
    bool syncing_ = false;

    // Controls
    HWND slBackdropOpacity_ = nullptr, lbBackdropOpacity_ = nullptr;
    HWND cbBackdropStyle_ = nullptr;
    HWND cbSlideDir_ = nullptr;
    HWND slAnimDuration_ = nullptr, lbAnimDuration_ = nullptr;
    HWND slSlideDist_ = nullptr, lbSlideDist_ = nullptr;
    HWND cbDefaultLayer_ = nullptr;

    HWND slStickySize_ = nullptr, lbStickySize_ = nullptr;
    HWND slStickyGap_ = nullptr, lbStickyGap_ = nullptr;
    HWND cbGridSnap_ = nullptr;
    HWND slTexStrength_ = nullptr, lbTexStrength_ = nullptr;
    HWND chkHideEditEntry_ = nullptr;

    HWND slTopBarHeight_ = nullptr, lbTopBarHeight_ = nullptr;
    HWND cbDockMode_ = nullptr;
    HWND chkDockAvoidFs_ = nullptr;
    HWND slDockIconSize_ = nullptr, lbDockIconSize_ = nullptr;
    HWND slDockHideDelay_ = nullptr, lbDockHideDelay_ = nullptr;

    HWND cbHcTopLeft_ = nullptr;
    HWND cbHcTopRight_ = nullptr;
    HWND slHcDelay_ = nullptr, lbHcDelay_ = nullptr;
    HWND edFileManagerApp_ = nullptr;
    HWND chkShowDesktopThisPC_ = nullptr;
    HWND chkShowDesktopRecycleBin_ = nullptr;
};

} // namespace PaperShell
