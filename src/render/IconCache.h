#pragma once

#include <d2d1_1.h>
#include <wincodec.h>
#include <windows.h>
#include <wrl/client.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace PaperShell {

using Microsoft::WRL::ComPtr;

// Thread-safe CPU pixel buffer (BGRA premultiplied) for transferring icons from background threads to D2D
struct IconPixels {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> bgra; // Premultiplied BGRA, stride = width * 4

    bool IsValid() const {
        return width > 0 && height > 0 && bgra.size() == static_cast<size_t>(width) * height * 4;
    }

    void Clear() {
        width = 0;
        height = 0;
        std::vector<uint8_t>().swap(bgra);
    }
};

using IconPixelsPtr = std::shared_ptr<const IconPixels>;

class IconConverter {
public:
    static bool HIconToPixels(IWICImagingFactory* wic, HICON hIcon, IconPixels& outPixels);
    static bool HBitmapToPixels(HBITMAP hBitmap, IconPixels& outPixels);
    // Crops legacy Windows Jumbo-icon top-left shrinkage (e.g. 48x48 drawn in corner of 256x256 canvas)
    static void TrimJumboCornerPadding(IconPixels& pixels);
    // Downscales an IconPixels buffer in-place if larger than maxDim (preserving aspect ratio)
    static void DownscalePixels(IWICImagingFactory* wic, IconPixels& pixels, uint32_t maxDim);
    // Extracts high-resolution shell/file icon (capped to targetSize) with crisp fallbacks
    static bool LoadHighResFileIcon(IWICImagingFactory* wic, const std::wstring& path, int targetSize, IconPixels& outPixels);
    static bool PixelsToD2DBitmap(ID2D1DeviceContext* ctx, const IconPixels& pixels, ComPtr<ID2D1Bitmap1>& outBitmap);
    static bool HIconToD2DBitmap(IWICImagingFactory* wic, ID2D1DeviceContext* ctx, HICON hIcon, ComPtr<ID2D1Bitmap1>& outBitmap);
    // Loads an image file via WIC, downscaling to fit within maxW x maxH before uploading to GPU
    static bool LoadScaledBitmapFromFile(IWICImagingFactory* wic, ID2D1RenderTarget* rt, const std::wstring& path, UINT maxW, UINT maxH, ComPtr<ID2D1Bitmap>& outBitmap);
    static bool LoadScaledBitmap1FromFile(IWICImagingFactory* wic, ID2D1DeviceContext* ctx, const std::wstring& path, UINT maxW, UINT maxH, ComPtr<ID2D1Bitmap1>& outBitmap);
};

} // namespace PaperShell
