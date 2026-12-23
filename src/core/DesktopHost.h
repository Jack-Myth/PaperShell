#pragma once

#include "render/D2DContext.h"
#include <windows.h>
#include <functional>

namespace PaperShell {

// Lightweight bottom-most wallpaper window used in Hard Shell Mode (when Explorer is not running).
class DesktopHost {
public:
    DesktopHost() = default;
    ~DesktopHost() { Shutdown(); }

    bool Initialize(HINSTANCE hInst, const D2DContext& d2d);
    void Shutdown();
    void ReloadWallpaper();
    HWND GetHwnd() const { return hwnd_; }

    std::function<void()> onOpenStart;
    std::function<void()> onOpenFileExplorer;
    std::function<void()> onOpenSettings;
    std::function<void()> onExitShell;

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam);
    void ShowContextMenu(POINT screenPt);
    void Render();

    const D2DContext* d2d_ = nullptr;
    HWND hwnd_ = nullptr;
    ComPtr<ID2D1HwndRenderTarget> renderTarget_;
    ComPtr<ID2D1Bitmap> wallpaperBitmap_;
    ComPtr<ID2D1BitmapBrush> paperGrain_;
};

} // namespace PaperShell
