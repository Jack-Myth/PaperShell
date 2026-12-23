#pragma once

#include "render/D2DContext.h"
#include <windows.h>

namespace PaperShell {

// DirectComposition + DXGI premultiplied alpha surface for crisp, zero-flicker high-DPI paper windows
class LayeredSurface {
public:
    LayeredSurface() = default;
    ~LayeredSurface() { Shutdown(); }

    bool Initialize(const D2DContext& d2d, HWND hwnd, UINT pixelWidth, UINT pixelHeight, float dpi);
    bool Resize(UINT pixelWidth, UINT pixelHeight, float dpi);
    void Shutdown();

    ID2D1DeviceContext* BeginDraw();
    bool EndDraw();

    ID2D1DeviceContext* GetContext() const { return d2dContext_.Get(); }
    ID2D1BitmapBrush* GetPaperGrain() const;
    bool IsInitialized() const { return d2dContext_ != nullptr && swapChain_ != nullptr; }

    UINT PixelWidth() const { return pixelWidth_; }
    UINT PixelHeight() const { return pixelHeight_; }
    float Dpi() const { return dpi_; }
    float DipWidth() const { return static_cast<float>(pixelWidth_) * 96.0f / dpi_; }
    float DipHeight() const { return static_cast<float>(pixelHeight_) * 96.0f / dpi_; }

private:
    bool BindBackBuffer();

    const D2DContext* shared_ = nullptr;
    HWND hwnd_ = nullptr;
    UINT pixelWidth_ = 0;
    UINT pixelHeight_ = 0;
    float dpi_ = 96.0f;

    ComPtr<ID2D1DeviceContext> d2dContext_;
    mutable ComPtr<ID2D1BitmapBrush> paperGrain_;
    ComPtr<IDXGISwapChain1> swapChain_;
    ComPtr<ID2D1Bitmap1> targetBitmap_;
    ComPtr<IDCompositionTarget> dcompTarget_;
    ComPtr<IDCompositionVisual> dcompVisual_;
};

} // namespace PaperShell
