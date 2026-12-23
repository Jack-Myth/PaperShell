#pragma once

#include "core/ShellSettings.h"
#include "core/WindowTracker.h"
#include "render/D2DContext.h"

#include <dwmapi.h>
#include <windows.h>

#include <functional>
#include <string>
#include <vector>

namespace PaperShell {

// Cotton-paper live DWM thumbnail preview flyout floating above hovered Dock icons.
// Uses a standard DWM-composed WS_POPUP window + ID2D1HwndRenderTarget so DwmRegisterThumbnail
// composites live 60fps hardware thumbnails directly inside tactile cardstock frames.
class DockPreviewWindow {
public:
    struct PreviewItem {
        HWND hwnd = nullptr;
        std::wstring title;
        bool isMinimized = false;
        bool isActive = false;
        IconPixelsPtr icon;
    };

    DockPreviewWindow() = default;
    ~DockPreviewWindow() { Shutdown(); }

    bool Initialize(HINSTANCE hInst, const D2DContext& d2d, const ShellSettings& settings);
    void Shutdown();
    void ApplySettings(const ShellSettings& settings, bool rebuildTextures);

    void ShowForWindows(const std::vector<PreviewItem>& items, int anchorCenterX, int anchorBottomY);
    void Hide();

    bool IsVisible() const { return visible_; }
    HWND GetHwnd() const { return hwnd_; }
    bool IsCursorInsideOrBridge(const RECT& dockCardScreenRect) const;
    bool ContainsWindow(HWND targetHwnd) const;
    void PruneInvalidWindows();

    std::function<void(HWND)> onActivateWindow;
    std::function<void(HWND)> onCloseWindow;
    std::function<void()> onMouseLeft;

private:
    struct CardState {
        PreviewItem item;
        HTHUMBNAIL thumb = nullptr;
        bool thumbValid = false;
        ComPtr<ID2D1Bitmap> iconBitmap;
        D2D1_RECT_F cardRect{};
        D2D1_RECT_F closeRect{};
        D2D1_RECT_F thumbFrameRect{};
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam);

    bool EnsureRenderTarget();
    void UnregisterAllThumbnails();
    void RebuildThumbnails();
    void UpdateThumbnailRects();
    void LayoutCards(float dipW, float dipH);
    void Render();

    int HitTestCard(float dipX, float dipY) const;
    bool HitTestClose(size_t cardIdx, float dipX, float dipY) const;

    const D2DContext* d2d_ = nullptr;
    ShellSettings settings_;
    HWND hwnd_ = nullptr;

    ComPtr<ID2D1HwndRenderTarget> rt_;
    ComPtr<ID2D1SolidColorBrush> solidBrush_;
    ComPtr<IDWriteTextFormat> fontTitle_;
    ComPtr<IDWriteTextFormat> fontFallback_;
    ComPtr<IDWriteTextFormat> fontClose_;

    std::vector<CardState> cards_;
    bool visible_ = false;
    bool trackingMouse_ = false;
    int hoveredCard_ = -1;
    bool hoveredClose_ = false;

    float dpi_ = 96.0f;
    float dipW_ = 0.0f;
    float dipH_ = 0.0f;
    int anchorX_ = 0;
    int anchorBottomY_ = 0;
};

} // namespace PaperShell
