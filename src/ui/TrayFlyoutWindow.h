#pragma once

#include "core/ShellSettings.h"
#include "core/SystemStatusService.h"
#include "core/TrayService.h"
#include "render/D2DContext.h"
#include "render/LayeredSurface.h"

#include <windows.h>
#include <functional>
#include <string>
#include <vector>

namespace PaperShell {

// Minimal non-activating cotton-paper tooltip popup for TopBar tray & system icons
class PaperTooltipWindow {
public:
    PaperTooltipWindow() = default;
    ~PaperTooltipWindow() { Shutdown(); }

    bool Initialize(HINSTANCE hInst, const D2DContext& d2d, const ShellSettings& settings);
    void Shutdown();
    void ApplySettings(const ShellSettings& settings, bool rebuildTextures);

    void Show(const std::wstring& text, int anchorCenterX, int anchorTopY);
    void Hide();
    bool IsVisible() const { return visible_; }

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    void Render();

    const D2DContext* d2d_ = nullptr;
    ShellSettings settings_;
    HWND hwnd_ = nullptr;
    LayeredSurface surface_;
    ComPtr<ID2D1SolidColorBrush> solidBrush_;
    ComPtr<ID2D1BitmapBrush> paperBrush_;
    ComPtr<IDWriteTextFormat> font_;

    std::wstring text_;
    bool visible_ = false;
};

// Interactive cotton-paper flyout popup hosting:
// 1. Overflow Tray Drawer (with live icon interaction & Pin-to-TopBar management mode)
// 2. Native Core Audio Volume Slider & Mute Control
class TrayFlyoutWindow {
public:
    enum class Mode { None, Overflow, Volume };

    TrayFlyoutWindow() = default;
    ~TrayFlyoutWindow() { Shutdown(); }

    bool Initialize(
        HINSTANCE hInst,
        const D2DContext& d2d,
        TrayService& tray,
        SystemStatusService& sysStatus,
        const ShellSettings& settings
    );
    void Shutdown();
    void ApplySettings(const ShellSettings& settings, bool rebuildTextures);

    void ShowOverflow(int anchorCenterX, int anchorTopY);
    void ShowVolume(int anchorCenterX, int anchorTopY);
    void Hide();
    void RefreshIfVisible();

    bool IsVisible() const { return visible_; }
    Mode CurrentMode() const { return mode_; }
    HWND GetHwnd() const { return hwnd_; }

    std::function<void()> onVolumeChanged;

private:
    struct DrawerItem {
        size_t serviceIndex = 0;
        bool shownOnBar = false;
        std::wstring tooltip;
        ComPtr<ID2D1Bitmap1> bitmap;
        D2D1_RECT_F rect{};
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam);

    void RebuildOverflowLayout();
    void ResizeAndPlace(int anchorCenterX, int anchorTopY, float dipW, float dipH);
    void Render();
    void RenderOverflow(ID2D1DeviceContext* ctx, float w, float h);
    void RenderVolume(ID2D1DeviceContext* ctx, float w, float h);

    // Volume geometry helpers
    D2D1_RECT_F GetMuteBtnRect() const;
    D2D1_RECT_F GetSliderTrackRect() const;
    D2D1_RECT_F GetSoundSettingsBtnRect() const;
    D2D1_RECT_F GetVolumeMixerBtnRect() const;
    void SetVolumeFromDipX(float dipX);

    // Overflow geometry helpers
    D2D1_RECT_F GetManageBtnRect() const;
    int HitTestDrawerItem(float dipX, float dipY) const;
    static bool HitRect(const D2D1_RECT_F& r, float x, float y);

    const D2DContext* d2d_ = nullptr;
    TrayService* tray_ = nullptr;
    SystemStatusService* sysStatus_ = nullptr;
    ShellSettings settings_;

    HWND hwnd_ = nullptr;
    LayeredSurface surface_;
    ComPtr<ID2D1SolidColorBrush> solidBrush_;
    ComPtr<ID2D1BitmapBrush> paperBrush_;

    ComPtr<IDWriteTextFormat> fontTitle_;
    ComPtr<IDWriteTextFormat> fontBody_;
    ComPtr<IDWriteTextFormat> fontSmall_;
    ComPtr<IDWriteTextFormat> fontNum_;

    Mode mode_ = Mode::None;
    bool visible_ = false;
    bool managePins_ = false;
    int anchorX_ = 0;
    int anchorY_ = 0;

    std::vector<DrawerItem> drawerItems_;
    int hoveredItem_ = -1;
    int activePopupSvcIdx_ = -1;
    POINT lastHoverScreenPt_{};
    int hoveredBtn_ = 0; // 1=Manage / Mute, 2=SoundSettings, 3=VolumeMixer
    bool draggingSlider_ = false;
    bool trackingMouse_ = false;
};

} // namespace PaperShell
