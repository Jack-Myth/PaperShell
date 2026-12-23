#include "render/PaperTextures.h"
#include "render/ResourceIds.h"

#include <windows.h>
#include <knownfolders.h>
#include <shlobj.h>

#include <algorithm>
#include <cmath>

namespace PaperShell {

std::wstring PaperTextureLibrary::FindTexturePath(const wchar_t* filename) {
    // 1. Check user override folder: %APPDATA%\PaperShell\textures\ (works even when exe is in C:\Windows)
    PWSTR appData = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, 0, nullptr, &appData)) && appData) {
        std::wstring userTex = std::wstring(appData) + L"\\PaperShell\\textures\\" + filename;
        CoTaskMemFree(appData);
        if (GetFileAttributesW(userTex.c_str()) != INVALID_FILE_ATTRIBUTES) {
            return userTex;
        }
    }

    // 2. Check alongside executable (for development / portable overrides)
    wchar_t exePath[MAX_PATH * 2]{};
    GetModuleFileNameW(nullptr, exePath, ARRAYSIZE(exePath));
    std::wstring exeDir(exePath);
    size_t slash = exeDir.find_last_of(L"\\/");
    if (slash != std::wstring::npos) {
        exeDir.resize(slash);
    }

    const std::wstring candidates[] = {
        exeDir + L"\\textures\\" + filename,
        exeDir + L"\\resources\\textures\\" + filename,
        exeDir + L"\\..\\..\\resources\\textures\\" + filename
    };

    for (const auto& c : candidates) {
        if (GetFileAttributesW(c.c_str()) != INVALID_FILE_ATTRIBUTES) {
            return c;
        }
    }
    return {};
}

bool PaperTextureLibrary::DecodeAndResizeFromDecoder(
    IWICImagingFactory* wic,
    IWICBitmapDecoder* decoder,
    UINT maxW,
    UINT maxH,
    IconPixels& outPixels
) {
    if (!wic || !decoder) return false;

    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame))) return false;

    UINT origW = 0, origH = 0;
    if (FAILED(frame->GetSize(&origW, &origH)) || origW == 0 || origH == 0) return false;

    ComPtr<IWICBitmapSource> source = frame;

    if (origW > maxW || origH > maxH) {
        double scale = std::min(static_cast<double>(maxW) / origW, static_cast<double>(maxH) / origH);
        UINT dstW = std::max(1u, static_cast<UINT>(std::lround(origW * scale)));
        UINT dstH = std::max(1u, static_cast<UINT>(std::lround(origH * scale)));

        ComPtr<IWICBitmapScaler> scaler;
        if (SUCCEEDED(wic->CreateBitmapScaler(&scaler)) &&
            SUCCEEDED(scaler->Initialize(frame.Get(), dstW, dstH, WICBitmapInterpolationModeHighQualityCubic))) {
            source = scaler;
            origW = dstW;
            origH = dstH;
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

    outPixels.width = origW;
    outPixels.height = origH;
    outPixels.bgra.resize(static_cast<size_t>(origW) * origH * 4);

    if (FAILED(converter->CopyPixels(nullptr, origW * 4, static_cast<UINT>(outPixels.bgra.size()), outPixels.bgra.data()))) {
        outPixels = {};
        return false;
    }
    return true;
}

bool PaperTextureLibrary::LoadAndResizePng(
    IWICImagingFactory* wic,
    const std::wstring& path,
    UINT maxW,
    UINT maxH,
    IconPixels& outPixels
) {
    if (!wic || path.empty()) return false;

    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder))) {
        return false;
    }
    return DecodeAndResizeFromDecoder(wic, decoder.Get(), maxW, maxH, outPixels);
}

bool PaperTextureLibrary::LoadAndResizePngFromResource(
    IWICImagingFactory* wic,
    UINT resourceId,
    UINT maxW,
    UINT maxH,
    IconPixels& outPixels
) {
    if (!wic) return false;
    HMODULE hMod = GetModuleHandleW(nullptr);
    HRSRC hRes = FindResourceW(hMod, MAKEINTRESOURCEW(resourceId), RT_RCDATA);
    if (!hRes) return false;

    DWORD resSize = SizeofResource(hMod, hRes);
    HGLOBAL hMem = LoadResource(hMod, hRes);
    if (!hMem || resSize == 0) return false;

    void* data = LockResource(hMem);
    if (!data) return false;

    ComPtr<IWICStream> stream;
    if (FAILED(wic->CreateStream(&stream))) return false;
    if (FAILED(stream->InitializeFromMemory(reinterpret_cast<WICInProcPointer>(data), resSize))) {
        return false;
    }

    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder))) {
        return false;
    }
    return DecodeAndResizeFromDecoder(wic, decoder.Get(), maxW, maxH, outPixels);
}

bool PaperTextureLibrary::LoadFromDisk(IWICImagingFactory* wic) {
    Clear();
    if (!wic) return false;

    // Prefer user override file if present, otherwise seamlessly decode embedded RCDATA PNG asset!
    bool ok1 = LoadAndResizePng(wic, FindTexturePath(L"cotton_paper_tile.png"), 512, 512, cottonTile_) ||
               LoadAndResizePngFromResource(wic, IDR_TEX_COTTON_PAPER, 512, 512, cottonTile_);
    bool ok2 = LoadAndResizePng(wic, FindTexturePath(L"sticky_square_tex.png"), 384, 384, squareSticky_) ||
               LoadAndResizePngFromResource(wic, IDR_TEX_STICKY_SQUARE, 384, 384, squareSticky_);
    bool ok3 = LoadAndResizePng(wic, FindTexturePath(L"sticky_wide_tex.png"), 640, 384, wideSticky_) ||
               LoadAndResizePngFromResource(wic, IDR_TEX_STICKY_WIDE, 640, 384, wideSticky_);
    return ok1 || ok2 || ok3;
}

void PaperTextureLibrary::Clear() {
    cottonTile_ = {};
    squareSticky_ = {};
    wideSticky_ = {};
}

bool PaperTextureLibrary::BuildTintedPixels(
    const IconPixels& src,
    const D2D1_COLOR_F& tint,
    float strength,
    IconPixels& outPixels
) {
    if (!src.IsValid()) return false;

    double sumLum = 0.0;
    size_t pixelCount = static_cast<size_t>(src.width) * src.height;
    for (size_t i = 0; i < pixelCount; ++i) {
        size_t o = i * 4;
        float b = src.bgra[o + 0] / 255.0f;
        float g = src.bgra[o + 1] / 255.0f;
        float r = src.bgra[o + 2] / 255.0f;
        sumLum += (0.299f * r + 0.587f * g + 0.114f * b);
    }
    float avgLum = static_cast<float>(sumLum / std::max<size_t>(1, pixelCount));
    float normDiv = std::clamp(avgLum, 0.55f, 0.98f);

    outPixels.width = src.width;
    outPixels.height = src.height;
    outPixels.bgra.resize(src.bgra.size());

    for (size_t i = 0; i < pixelCount; ++i) {
        size_t o = i * 4;
        float sb = src.bgra[o + 0] / 255.0f;
        float sg = src.bgra[o + 1] / 255.0f;
        float sr = src.bgra[o + 2] / 255.0f;

        float rb = 1.0f + (sb / normDiv - 1.0f) * strength;
        float rg = 1.0f + (sg / normDiv - 1.0f) * strength;
        float rr = 1.0f + (sr / normDiv - 1.0f) * strength;

        float ob = std::clamp(tint.b * rb, 0.0f, 1.0f);
        float og = std::clamp(tint.g * rg, 0.0f, 1.0f);
        float or_ = std::clamp(tint.r * rr, 0.0f, 1.0f);

        outPixels.bgra[o + 0] = static_cast<uint8_t>(ob * 255.0f + 0.5f);
        outPixels.bgra[o + 1] = static_cast<uint8_t>(og * 255.0f + 0.5f);
        outPixels.bgra[o + 2] = static_cast<uint8_t>(or_ * 255.0f + 0.5f);
        outPixels.bgra[o + 3] = 255;
    }
    return true;
}

bool PaperTextureLibrary::CreateTintedPaperBrush(
    ID2D1DeviceContext* ctx,
    const D2D1_COLOR_F& tintColor,
    ComPtr<ID2D1BitmapBrush>& outBrush,
    float textureStrength
) const {
    if (!ctx || !cottonTile_.IsValid()) return false;

    IconPixels tinted;
    if (!BuildTintedPixels(cottonTile_, tintColor, textureStrength, tinted)) return false;

    ComPtr<ID2D1Bitmap1> bmp;
    if (!IconConverter::PixelsToD2DBitmap(ctx, tinted, bmp)) return false;

    D2D1_BITMAP_BRUSH_PROPERTIES bp = D2D1::BitmapBrushProperties(
        D2D1_EXTEND_MODE_WRAP,
        D2D1_EXTEND_MODE_WRAP,
        D2D1_BITMAP_INTERPOLATION_MODE_LINEAR
    );
    return SUCCEEDED(ctx->CreateBitmapBrush(bmp.Get(), bp, &outBrush));
}

bool PaperTextureLibrary::CreateTintedStickyBitmap(
    ID2D1DeviceContext* ctx,
    bool isWide,
    const D2D1_COLOR_F& tintColor,
    ComPtr<ID2D1Bitmap1>& outBitmap,
    float textureStrength
) const {
    if (!ctx) return false;
    const IconPixels& src = isWide
        ? (wideSticky_.IsValid() ? wideSticky_ : (squareSticky_.IsValid() ? squareSticky_ : cottonTile_))
        : (squareSticky_.IsValid() ? squareSticky_ : cottonTile_);
    if (!src.IsValid()) return false;

    IconPixels tinted;
    if (!BuildTintedPixels(src, tintColor, textureStrength, tinted)) return false;
    return IconConverter::PixelsToD2DBitmap(ctx, tinted, outBitmap);
}

} // namespace PaperShell
