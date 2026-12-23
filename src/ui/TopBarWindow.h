#pragma once

#include "core/AppBarManager.h"
#include "core/ShellSettings.h"
#include "core/SystemStatusService.h"
#include "core/TrayService.h"
#include "render/D2DContext.h"
#include "render/LayeredSurface.h"
#include "ui/TrayFlyoutWindow.h"

#include <windows.h>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace PaperShell {

class TopBarWindow {
public:
    TopBarWindow() = default;
    ~TopBarWindow() { Shutdown(); }

    bool Initialize(
        HINSTANCE hInst,
        const D2DContext& d2d,
        AppBarManager& appBar,
        TrayService& tray,
        SystemStatusService& sysStatus,
        const ShellSettings& settings,
        bool hardShellMode
    );
    void Shutdown();

    HWND GetHwnd() const { return hwnd_; }
    void SetStartMenuOpen(bool open);
    void RefreshTrayIcons();
    void ApplySettings(const ShellSettings& settings, bool rebuildTextures);
    void Invalidate();
    void HideFlyouts();
    void UpdateFullscreenVisibility();

    // Callbacks into ShellApp
    std::function<void()> onToggleStart;
    std::function<void()> onOpenFileExplorer;
    std::function<void()> onOpenSettings;
    std::function<void()> onRefreshApps;
    std::function<void()> onToggleDockAutoHide;
    std::function<bool()> isDockAutoHideEnabled;
    std::function<void()> onExitShell;

private:
    enum class HitKind {
        None,
        StartButton,
        OverflowButton,
        TrayIcon,
        ImeButton,
        VolumeButton,
        NetworkButton,
        BatteryButton,
        ExplorerButton,
        MenuButton
    };

    struct HitResult {
        HitKind kind = HitKind::None;
        int index = -1;
        bool operator==(const HitResult& o) const { return kind == o.kind && index == o.index; }
        bool operator!=(const HitResult& o) const { return !(*this == o); }
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam);

    void UpdateClockText(bool forceRedraw);
    void RebuildTrayBitmaps();
    void Render();
    void ShowPaperMenu(POINT screenPt);
    void ShowVolumeContextMenu(POINT screenPt);
    void ShowNetworkContextMenu(POINT screenPt);
    void ShowHoverTooltip();
    std::wstring GetTooltipForHit(const HitResult& hit) const;
    D2D1_RECT_F GetRectForHit(const HitResult& hit) const;
    void GetAnchorForRect(const D2D1_RECT_F& r, int& outCenterX, int& outBottomY) const;

    HitResult HitTest(float dipX, float dipY) const;
    D2D1_RECT_F GetStartButtonRect() const;
    D2D1_RECT_F GetMenuButtonRect() const;
    D2D1_RECT_F GetExplorerButtonRect() const;
    D2D1_RECT_F GetBatteryButtonRect() const;
    D2D1_RECT_F GetNetworkButtonRect() const;
    D2D1_RECT_F GetVolumeButtonRect() const;
    D2D1_RECT_F GetImeButtonRect() const;
    D2D1_RECT_F GetTrayIconRect(size_t visibleIdx) const;
    D2D1_RECT_F GetOverflowButtonRect() const;

    const D2DContext* d2d_ = nullptr;
    AppBarManager* appBar_ = nullptr;
    TrayService* tray_ = nullptr;
    SystemStatusService* sysStatus_ = nullptr;
    ShellSettings settings_;

    HWND hwnd_ = nullptr;
    LayeredSurface surface_;
    ComPtr<ID2D1SolidColorBrush> solidBrush_;
    ComPtr<ID2D1BitmapBrush> realPaperBrush_;

    ComPtr<IDWriteTextFormat> fontStart_;
    ComPtr<IDWriteTextFormat> fontClock_;
    ComPtr<IDWriteTextFormat> fontDate_;
    ComPtr<IDWriteTextFormat> fontSmall_;
    ComPtr<IDWriteTextFormat> fontIme_;

    PaperTooltipWindow tooltip_;
    TrayFlyoutWindow flyout_;

    std::wstring timeText_;
    std::wstring dateText_;
    bool hardShellMode_ = false;
    bool startOpen_ = false;
    bool hiddenForFullscreen_ = false;
    int slowPollTick_ = 0;

    struct VisibleTrayItem {
        size_t serviceIndex = 0;
        std::wstring stableKey;
        uint64_t iconVersion = 0;
        std::wstring tooltip;
        ComPtr<ID2D1Bitmap1> bitmap;
    };
    std::vector<VisibleTrayItem> trayItems_;
    int overflowCount_ = 0;

    HitResult hover_{};
    int activePopupSvcIdx_ = -1;
    POINT lastHoverScreenPt_{};
    bool trackingMouse_ = false;
};

} // namespace PaperShell
