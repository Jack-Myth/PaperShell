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

// Full-screen Task View displaying all open windows as tactile cotton-paper cards
// with live 60fps DWM thumbnails. Uses a standard DWM-composed WS_POPUP window +
// ID2D1HwndRenderTarget (NOT WS_EX_NOREDIRECTIONBITMAP) so DwmRegisterThumbnail composites cleanly.
class TaskViewWindow {
public:
    TaskViewWindow() = default;
    ~TaskViewWindow() { Shutdown(); }

    bool Initialize(HINSTANCE hInst, const D2DContext& d2d, WindowTracker& tracker, const ShellSettings& settings);
    void Shutdown();

    void Open();
    void Close(bool immediate = false);
    void Toggle();
    bool IsVisible() const { return visible_ && animMode_ != AnimMode::Closing; }
    bool IsAnimating() const { return visible_ && animMode_ != AnimMode::Idle; }
    void StepAnimationFrame(double nowMs);
    HWND GetHwnd() const { return hwnd_; }

    void ApplySettings(const ShellSettings& settings, bool rebuildTextures);
    void OnWindowsChanged();

    std::function<void(bool)> onVisibilityChanged;

private:
    struct CardState {
        TrackedWindow win;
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
    void LoadWallpaper();
    void UnregisterAllThumbnails();
    void RebuildCardsFromTracker();
    void RebuildThumbnails();
    void LayoutCards();
    void UpdateThumbnailRects();
    void EnsureSelectedVisible();
    void Render();

    void StartAnimation(bool opening);
    void FinishClose();
    D2D1_RECT_F ApplyAnimTransform(const D2D1_RECT_F& r) const;

    int HitTestCard(float dipX, float dipY) const;
    bool HitTestClose(size_t cardIdx, float dipX, float dipY) const;
    void CloseCardAt(size_t idx);
    void ActivateCardAt(size_t idx);

    const D2DContext* d2d_ = nullptr;
    WindowTracker* tracker_ = nullptr;
    ShellSettings settings_;
    HWND hwnd_ = nullptr;

    ComPtr<ID2D1HwndRenderTarget> rt_;
    ComPtr<ID2D1SolidColorBrush> solidBrush_;
    ComPtr<ID2D1Bitmap> wallpaperBitmap_;
    bool wallpaperLoaded_ = false;

    ComPtr<IDWriteTextFormat> fontHeader_;
    ComPtr<IDWriteTextFormat> fontSub_;
    ComPtr<IDWriteTextFormat> fontHint_;
    ComPtr<IDWriteTextFormat> fontCardTitle_;
    ComPtr<IDWriteTextFormat> fontClose_;
    ComPtr<IDWriteTextFormat> fontFallback_;
    ComPtr<IDWriteTextFormat> fontEmptyTitle_;

    std::vector<CardState> cards_;
    int cols_ = 1;
    int hoveredCard_ = -1;
    bool hoveredClose_ = false;
    int selectedIndex_ = 0;

    float dpi_ = 96.0f;
    float dipW_ = 1920.0f;
    float dipH_ = 1080.0f;
    float scrollY_ = 0.0f;
    float maxScrollY_ = 0.0f;

    enum class AnimMode { Idle, Opening, Closing };
    AnimMode animMode_ = AnimMode::Idle;
    float animProgress_ = 0.0f;
    float animFrom_ = 0.0f;
    float animTo_ = 0.0f;
    double animStartMs_ = 0.0;
    float animDurationMs_ = 180.0f;

    bool visible_ = false;
    bool trackingMouse_ = false;
    bool closing_ = false;
};

} // namespace PaperShell
