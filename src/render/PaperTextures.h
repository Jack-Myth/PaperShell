#pragma once

#include "render/IconCache.h"
#include "render/PaperTheme.h"

#include <d2d1_1.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <array>
#include <string>

namespace PaperShell {

using Microsoft::WRL::ComPtr;

// Loads real photographed paper & sticky-note PNG textures from textures\ (via WIC)
// and generates multiply-tinted opaque paper brushes and per-color sticky-note GPU bitmaps.
class PaperTextureLibrary {
public:
    bool LoadFromDisk(IWICImagingFactory* wic);
    void Clear();

    bool HasCottonTile() const { return cottonTile_.IsValid(); }
    bool HasSquareSticky() const { return squareSticky_.IsValid(); }
    bool HasWideSticky() const { return wideSticky_.IsValid(); }

    // Creates an opaque multiply-tinted wrap brush from cotton_paper_tile.png
    bool CreateTintedPaperBrush(
        ID2D1DeviceContext* ctx,
        const D2D1_COLOR_F& tintColor,
        ComPtr<ID2D1BitmapBrush>& outBrush,
        float textureStrength = 0.85f
    ) const;

    // Creates an opaque multiply-tinted sticky note bitmap (Square 1x1 or Wide 2x1)
    bool CreateTintedStickyBitmap(
        ID2D1DeviceContext* ctx,
        bool isWide,
        const D2D1_COLOR_F& tintColor,
        ComPtr<ID2D1Bitmap1>& outBitmap,
        float textureStrength = 0.90f
    ) const;

private:
    static std::wstring FindTexturePath(const wchar_t* filename);
    static bool DecodeAndResizeFromDecoder(IWICImagingFactory* wic, IWICBitmapDecoder* decoder, UINT maxW, UINT maxH, IconPixels& outPixels);
    static bool LoadAndResizePng(IWICImagingFactory* wic, const std::wstring& path, UINT maxW, UINT maxH, IconPixels& outPixels);
    static bool LoadAndResizePngFromResource(IWICImagingFactory* wic, UINT resourceId, UINT maxW, UINT maxH, IconPixels& outPixels);
    static bool BuildTintedPixels(const IconPixels& src, const D2D1_COLOR_F& tint, float strength, IconPixels& outPixels);

    IconPixels cottonTile_;
    IconPixels squareSticky_;
    IconPixels wideSticky_;
};

} // namespace PaperShell
