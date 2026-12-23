#pragma once

#include "render/PaperTextures.h"
#include <d2d1_1.h>
#include <d3d11.h>
#include <dcomp.h>
#include <dwrite.h>
#include <dxgi1_2.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <string>

namespace PaperShell {

using Microsoft::WRL::ComPtr;

class D2DContext {
public:
    D2DContext() = default;
    ~D2DContext() = default;

    bool Initialize();
    void Shutdown();

    ID3D11Device* GetD3DDevice() const { return d3dDevice_.Get(); }
    IDXGIDevice* GetDXGIDevice() const { return dxgiDevice_.Get(); }
    IDXGIFactory2* GetDXGIFactory() const { return dxgiFactory_.Get(); }
    ID2D1Factory1* GetD2DFactory() const { return d2dFactory_.Get(); }
    ID2D1Device* GetD2DDevice() const { return d2dDevice_.Get(); }
    IDWriteFactory* GetDWriteFactory() const { return dwriteFactory_.Get(); }
    IWICImagingFactory* GetWICFactory() const { return wicFactory_.Get(); }
    IDCompositionDevice* GetDCompDevice() const { return dcompDevice_.Get(); }
    const PaperTextureLibrary& GetTextures() const { return textures_; }

    // Creates a D2D device context + vivid procedural cotton paper texture brush (256x256 seamless)
    bool CreateDeviceContext(ComPtr<ID2D1DeviceContext>& outContext) const;
    bool CreatePaperGrainBrush(ID2D1DeviceContext* ctx, ComPtr<ID2D1BitmapBrush>& outBrush) const;

    // Typography factory helper
    bool CreateTextFormat(
        float fontSizeDip,
        DWRITE_FONT_WEIGHT weight,
        ComPtr<IDWriteTextFormat>& outFormat,
        DWRITE_TEXT_ALIGNMENT textAlign = DWRITE_TEXT_ALIGNMENT_LEADING,
        DWRITE_PARAGRAPH_ALIGNMENT paraAlign = DWRITE_PARAGRAPH_ALIGNMENT_CENTER,
        const wchar_t* fontFamily = nullptr
    ) const;

    // High-precision monotonic clock in milliseconds (avoids 15.6ms GetTickCount64 stutter)
    static double NowMs();

    // Fast, zero-allocation tactile paper drawing primitives (reuses caller's solidBrush)
    static void DrawFastPaperShadow(
        ID2D1DeviceContext* ctx,
        ID2D1SolidColorBrush* solidBrush,
        const D2D1_RECT_F& rect,
        float radius,
        float elevation,
        float opacityScale = 1.0f
    );

    static void FillPaperSurface(
        ID2D1DeviceContext* ctx,
        ID2D1SolidColorBrush* solidBrush,
        const D2D1_ROUNDED_RECT& rrect,
        const D2D1_COLOR_F& baseColor,
        ID2D1BitmapBrush* grainBrush,
        float grainOpacity = 0.20f,
        bool drawCutEdge = true,
        const D2D1_COLOR_F* customBorderColor = nullptr
    );

    static void FillPaperRect(
        ID2D1DeviceContext* ctx,
        ID2D1SolidColorBrush* solidBrush,
        const D2D1_RECT_F& rect,
        const D2D1_COLOR_F& baseColor,
        ID2D1BitmapBrush* grainBrush,
        float grainOpacity = 0.22f
    );

    // Draws a tactile folded-corner sticky note (with optional folded dog-ear corner & crisp tape/accent strip)
    static void DrawStickyNote(
        ID2D1DeviceContext* ctx,
        ID2D1Factory1* factory,
        ID2D1SolidColorBrush* solidBrush,
        ID2D1BitmapBrush* grainBrush,
        const D2D1_RECT_F& rect,
        const D2D1_COLOR_F& paperFill,
        const D2D1_COLOR_F& foldColor,
        const D2D1_COLOR_F& borderColor,
        const D2D1_COLOR_F& accentColor,
        float foldSize,
        float elevation,
        bool emphasized
    );

    // Legacy overloads for callers without a cached brush (allocates 1 scratch brush)
    static void DrawSoftPaperShadow(
        ID2D1DeviceContext* ctx,
        const D2D1_RECT_F& rect,
        float radius,
        float elevation,
        float opacityScale = 1.0f
    );

    static void FillPaperSurface(
        ID2D1DeviceContext* ctx,
        const D2D1_ROUNDED_RECT& rrect,
        const D2D1_COLOR_F& baseColor,
        ID2D1BitmapBrush* grainBrush,
        float grainOpacity = 0.20f,
        bool drawCutEdge = true,
        const D2D1_COLOR_F* customBorderColor = nullptr
    );

    static void FillPaperRect(
        ID2D1DeviceContext* ctx,
        const D2D1_RECT_F& rect,
        const D2D1_COLOR_F& baseColor,
        ID2D1BitmapBrush* grainBrush,
        float grainOpacity = 0.22f
    );

private:
    ComPtr<ID3D11Device> d3dDevice_;
    ComPtr<ID3D11DeviceContext> d3dContext_;
    ComPtr<IDXGIDevice> dxgiDevice_;
    ComPtr<IDXGIFactory2> dxgiFactory_;
    ComPtr<ID2D1Factory1> d2dFactory_;
    ComPtr<ID2D1Device> d2dDevice_;
    ComPtr<IDWriteFactory> dwriteFactory_;
    ComPtr<IWICImagingFactory> wicFactory_;
    ComPtr<IDCompositionDevice> dcompDevice_;
    PaperTextureLibrary textures_;

    std::wstring primaryFontFamily_ = L"Segoe UI Variable Text";
};

} // namespace PaperShell
