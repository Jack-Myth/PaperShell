#include "render/IconCache.h"

#include <shellapi.h>
#include <shobjidl.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace PaperShell {

bool IconConverter::HIconToPixels(IWICImagingFactory* wic, HICON hIcon, IconPixels& outPixels) {
    if (!wic || !hIcon) return false;

    ComPtr<IWICBitmap> wicBitmap;
    HRESULT hr = wic->CreateBitmapFromHICON(hIcon, &wicBitmap);
    if (FAILED(hr)) return false;

    ComPtr<IWICFormatConverter> converter;
    hr = wic->CreateFormatConverter(&converter);
    if (FAILED(hr)) return false;

    hr = converter->Initialize(
        wicBitmap.Get(),
        GUID_WICPixelFormat32bppPBGRA,
        WICBitmapDitherTypeNone,
        nullptr,
        0.0f,
        WICBitmapPaletteTypeCustom
    );
    if (FAILED(hr)) return false;

    UINT w = 0, h = 0;
    if (FAILED(converter->GetSize(&w, &h)) || w == 0 || h == 0) return false;

    outPixels.width = w;
    outPixels.height = h;
    outPixels.bgra.resize(static_cast<size_t>(w) * h * 4);

    hr = converter->CopyPixels(nullptr, w * 4, static_cast<UINT>(outPixels.bgra.size()), outPixels.bgra.data());
    if (FAILED(hr)) {
        outPixels = {};
        return false;
    }
    return true;
}

bool IconConverter::HBitmapToPixels(HBITMAP hBitmap, IconPixels& outPixels) {
    if (!hBitmap) return false;

    BITMAP bm{};
    if (!GetObjectW(hBitmap, sizeof(bm), &bm) || bm.bmWidth <= 0 || bm.bmHeight == 0) {
        return false;
    }

    int w = bm.bmWidth;
    int h = std::abs(bm.bmHeight);

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h; // Top-down DIB
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    std::vector<uint8_t> raw(static_cast<size_t>(w) * h * 4);
    HDC hdc = GetDC(nullptr);
    int rows = GetDIBits(hdc, hBitmap, 0, static_cast<UINT>(h), raw.data(), &bmi, DIB_RGB_COLORS);
    ReleaseDC(nullptr, hdc);
    if (rows == 0) return false;

    // Check if alpha channel is all-zero (legacy 24-bit/opaque icons)
    bool hasAnyAlpha = false;
    for (size_t i = 3; i < raw.size(); i += 4) {
        if (raw[i] != 0) {
            hasAnyAlpha = true;
            break;
        }
    }

    if (!hasAnyAlpha) {
        for (size_t i = 3; i < raw.size(); i += 4) {
            raw[i] = 255;
        }
    } else {
        // Premultiply alpha for Direct2D PBGRA
        // Note: IShellItemImageFactory returns straight or premultiplied depending on icon;
        // detect if any RGB > A -> definitely straight alpha, then premultiply safely.
        bool needsPremultiply = false;
        for (size_t i = 0; i < raw.size(); i += 4) {
            uint8_t a = raw[i + 3];
            if (raw[i] > a || raw[i + 1] > a || raw[i + 2] > a) {
                needsPremultiply = true;
                break;
            }
        }
        if (needsPremultiply) {
            for (size_t i = 0; i < raw.size(); i += 4) {
                uint32_t a = raw[i + 3];
                raw[i + 0] = static_cast<uint8_t>((raw[i + 0] * a + 127) / 255);
                raw[i + 1] = static_cast<uint8_t>((raw[i + 1] * a + 127) / 255);
                raw[i + 2] = static_cast<uint8_t>((raw[i + 2] * a + 127) / 255);
            }
        }
    }

    outPixels.width = static_cast<uint32_t>(w);
    outPixels.height = static_cast<uint32_t>(h);
    outPixels.bgra = std::move(raw);
    return true;
}

void IconConverter::TrimJumboCornerPadding(IconPixels& pixels) {
    if (!pixels.IsValid() || pixels.width < 96 || pixels.height < 96) return;

    const uint32_t w = pixels.width;
    const uint32_t h = pixels.height;
    uint32_t minX = w, minY = h, maxX = 0, maxY = 0;
    bool found = false;

    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t* row = pixels.bgra.data() + static_cast<size_t>(y) * w * 4;
        for (uint32_t x = 0; x < w; ++x) {
            if (row[x * 4 + 3] > 8) {
                if (x < minX) minX = x;
                if (y < minY) minY = y;
                if (x > maxX) maxX = x;
                if (y > maxY) maxY = y;
                found = true;
            }
        }
    }
    if (!found) return;

    // Windows IShellItemImageFactory / SHIL_JUMBO draws legacy 32x32 or 48x48 icons into the
    // top-left corner of a 256x256 canvas when no 256px PNG frame exists.
    // A centered icon always extends past the horizontal/vertical midpoint, so checking
    // maxX < w * 0.52 && maxY < h * 0.52 catches corner-shrunk icons with zero false positives.
    if (maxX < (w * 52) / 100 && maxY < (h * 52) / 100) {
        uint32_t side = std::max(maxX + minX + 1, maxY + minY + 1);
        side = std::clamp(side, 16u, std::min(w, h));
        if (side < w) {
            std::vector<uint8_t> cropped(static_cast<size_t>(side) * side * 4);
            for (uint32_t y = 0; y < side; ++y) {
                std::memcpy(
                    cropped.data() + static_cast<size_t>(y) * side * 4,
                    pixels.bgra.data() + static_cast<size_t>(y) * w * 4,
                    static_cast<size_t>(side) * 4
                );
            }
            pixels.width = side;
            pixels.height = side;
            pixels.bgra = std::move(cropped);
        }
    }
}

void IconConverter::DownscalePixels(IWICImagingFactory* wic, IconPixels& pixels, uint32_t maxDim) {
    if (!pixels.IsValid() || maxDim == 0) return;
    if (pixels.width <= maxDim && pixels.height <= maxDim) return;

    double scale = std::min(static_cast<double>(maxDim) / pixels.width, static_cast<double>(maxDim) / pixels.height);
    uint32_t dstW = std::max(1u, static_cast<uint32_t>(std::lround(pixels.width * scale)));
    uint32_t dstH = std::max(1u, static_cast<uint32_t>(std::lround(pixels.height * scale)));
    if (dstW >= pixels.width && dstH >= pixels.height) return;

    if (wic) {
        ComPtr<IWICBitmap> srcBmp;
        if (SUCCEEDED(wic->CreateBitmapFromMemory(
                pixels.width, pixels.height, GUID_WICPixelFormat32bppPBGRA,
                pixels.width * 4, static_cast<UINT>(pixels.bgra.size()), pixels.bgra.data(), &srcBmp))) {
            ComPtr<IWICBitmapScaler> scaler;
            if (SUCCEEDED(wic->CreateBitmapScaler(&scaler)) &&
                SUCCEEDED(scaler->Initialize(srcBmp.Get(), dstW, dstH, WICBitmapInterpolationModeFant))) {
                std::vector<uint8_t> scaled(static_cast<size_t>(dstW) * dstH * 4);
                if (SUCCEEDED(scaler->CopyPixels(nullptr, dstW * 4, static_cast<UINT>(scaled.size()), scaled.data()))) {
                    pixels.width = dstW;
                    pixels.height = dstH;
                    pixels.bgra = std::move(scaled);
                    return;
                }
            }
        }
    }

    // Lightweight bilinear fallback if WIC is unavailable
    std::vector<uint8_t> scaled(static_cast<size_t>(dstW) * dstH * 4);
    const float sx = static_cast<float>(pixels.width) / dstW;
    const float sy = static_cast<float>(pixels.height) / dstH;
    for (uint32_t y = 0; y < dstH; ++y) {
        uint32_t srcY = std::min(pixels.height - 1, static_cast<uint32_t>(y * sy));
        for (uint32_t x = 0; x < dstW; ++x) {
            uint32_t srcX = std::min(pixels.width - 1, static_cast<uint32_t>(x * sx));
            std::memcpy(
                &scaled[(static_cast<size_t>(y) * dstW + x) * 4],
                &pixels.bgra[(static_cast<size_t>(srcY) * pixels.width + srcX) * 4],
                4
            );
        }
    }
    pixels.width = dstW;
    pixels.height = dstH;
    pixels.bgra = std::move(scaled);
}

bool IconConverter::LoadHighResFileIcon(IWICImagingFactory* wic, const std::wstring& path, int targetSize, IconPixels& outPixels) {
    if (path.empty()) return false;
    int req = std::clamp(targetSize, 32, 256);

    // 1. Best path: IShellItemImageFactory retrieves native PNG icon frames for
    //    modern Win32 EXEs, .lnk shortcuts, folders, and WindowsApps execution aliases (e.g. wt.exe).
    ComPtr<IShellItemImageFactory> imgFactory;
    if (SUCCEEDED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&imgFactory)))) {
        HBITMAP hBmp = nullptr;
        SIZE sz{ req, req };
        if (SUCCEEDED(imgFactory->GetImage(sz, SIIGBF_ICONONLY | SIIGBF_BIGGERSIZEOK, &hBmp)) && hBmp) {
            bool ok = HBitmapToPixels(hBmp, outPixels);
            DeleteObject(hBmp);
            if (ok && outPixels.IsValid()) {
                TrimJumboCornerPadding(outPixels);
                DownscalePixels(wic, outPixels, static_cast<uint32_t>(req));
                return true;
            }
        }
    }

    // 2. Fallback: PrivateExtractIconsW reads high-res icon resources directly from EXE/DLL/ICO
    if (wic) {
        HICON hIcon = nullptr;
        UINT iconId = 0;
        UINT extracted = PrivateExtractIconsW(path.c_str(), 0, req, req, &hIcon, &iconId, 1, LR_DEFAULTCOLOR);
        if (extracted != 0 && extracted != 0xFFFFFFFF && hIcon) {
            bool ok = HIconToPixels(wic, hIcon, outPixels);
            DestroyIcon(hIcon);
            if (ok && outPixels.IsValid()) {
                DownscalePixels(wic, outPixels, static_cast<uint32_t>(req));
                return true;
            }
        }
    }

    // 3. Final fallback: standard shell large icon
    if (wic) {
        SHFILEINFOW sfi{};
        if (SHGetFileInfoW(path.c_str(), 0, &sfi, sizeof(sfi), SHGFI_ICON | SHGFI_LARGEICON) && sfi.hIcon) {
            bool ok = HIconToPixels(wic, sfi.hIcon, outPixels);
            DestroyIcon(sfi.hIcon);
            if (ok && outPixels.IsValid()) {
                DownscalePixels(wic, outPixels, static_cast<uint32_t>(req));
            }
            return ok;
        }
    }
    return false;
}

bool IconConverter::PixelsToD2DBitmap(ID2D1DeviceContext* ctx, const IconPixels& pixels, ComPtr<ID2D1Bitmap1>& outBitmap) {
    if (!ctx || !pixels.IsValid()) return false;

    D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_NONE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)
    );

    HRESULT hr = ctx->CreateBitmap(
        D2D1::SizeU(pixels.width, pixels.height),
        pixels.bgra.data(),
        pixels.width * 4,
        &props,
        &outBitmap
    );
    return SUCCEEDED(hr);
}

bool IconConverter::HIconToD2DBitmap(IWICImagingFactory* wic, ID2D1DeviceContext* ctx, HICON hIcon, ComPtr<ID2D1Bitmap1>& outBitmap) {
    IconPixels px;
    if (!HIconToPixels(wic, hIcon, px)) return false;
    return PixelsToD2DBitmap(ctx, px, outBitmap);
}

namespace {

bool DecodeAndScaleImageToConverter(
    IWICImagingFactory* wic,
    const std::wstring& path,
    UINT maxW,
    UINT maxH,
    ComPtr<IWICFormatConverter>& outConverter
) {
    if (!wic || path.empty()) return false;

    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder))) {
        return false;
    }
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame))) return false;

    UINT origW = 0, origH = 0;
    if (FAILED(frame->GetSize(&origW, &origH)) || origW == 0 || origH == 0) return false;

    ComPtr<IWICBitmapSource> source = frame;
    if (maxW > 0 && maxH > 0 && (origW > maxW || origH > maxH)) {
        double scale = std::min(static_cast<double>(maxW) / origW, static_cast<double>(maxH) / origH);
        UINT dstW = std::max(1u, static_cast<UINT>(std::lround(origW * scale)));
        UINT dstH = std::max(1u, static_cast<UINT>(std::lround(origH * scale)));
        ComPtr<IWICBitmapScaler> scaler;
        if (SUCCEEDED(wic->CreateBitmapScaler(&scaler)) &&
            SUCCEEDED(scaler->Initialize(frame.Get(), dstW, dstH, WICBitmapInterpolationModeHighQualityCubic))) {
            source = scaler;
        }
    }

    ComPtr<IWICFormatConverter> converter;
    if (FAILED(wic->CreateFormatConverter(&converter))) return false;
    if (FAILED(converter->Initialize(
            source.Get(),
            GUID_WICPixelFormat32bppPBGRA,
            WICBitmapDitherTypeNone,
            nullptr,
            0.0f,
            WICBitmapPaletteTypeCustom))) {
        return false;
    }
    outConverter = std::move(converter);
    return true;
}

} // namespace

bool IconConverter::LoadScaledBitmapFromFile(
    IWICImagingFactory* wic,
    ID2D1RenderTarget* rt,
    const std::wstring& path,
    UINT maxW,
    UINT maxH,
    ComPtr<ID2D1Bitmap>& outBitmap
) {
    if (!rt) return false;
    ComPtr<IWICFormatConverter> converter;
    if (!DecodeAndScaleImageToConverter(wic, path, maxW, maxH, converter)) return false;
    return SUCCEEDED(rt->CreateBitmapFromWicBitmap(converter.Get(), nullptr, &outBitmap));
}

bool IconConverter::LoadScaledBitmap1FromFile(
    IWICImagingFactory* wic,
    ID2D1DeviceContext* ctx,
    const std::wstring& path,
    UINT maxW,
    UINT maxH,
    ComPtr<ID2D1Bitmap1>& outBitmap
) {
    if (!ctx) return false;
    ComPtr<IWICFormatConverter> converter;
    if (!DecodeAndScaleImageToConverter(wic, path, maxW, maxH, converter)) return false;
    return SUCCEEDED(ctx->CreateBitmapFromWicBitmap(converter.Get(), nullptr, &outBitmap));
}

} // namespace PaperShell
