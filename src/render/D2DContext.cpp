#include "render/D2DContext.h"
#include "render/PaperTheme.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace PaperShell {

namespace {

inline uint32_t Hash2D(int x, int y, int period, uint32_t seed) {
    int wx = ((x % period) + period) % period;
    int wy = ((y % period) + period) % period;
    uint32_t h = static_cast<uint32_t>(wx) * 374761393u + static_cast<uint32_t>(wy) * 668265263u + seed * 1442695041u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}

inline float SmoothNoise(float x, float y, int period, uint32_t seed) {
    int xi = static_cast<int>(std::floor(x));
    int yi = static_cast<int>(std::floor(y));
    float xf = x - xi;
    float yf = y - yi;
    float u = xf * xf * (3.0f - 2.0f * xf);
    float v = yf * yf * (3.0f - 2.0f * yf);

    auto val = [&](int ix, int iy) {
        return (Hash2D(ix, iy, period, seed) & 0xFFFF) / 65535.0f;
    };

    float n00 = val(xi, yi);
    float n10 = val(xi + 1, yi);
    float n01 = val(xi, yi + 1);
    float n11 = val(xi + 1, yi + 1);

    float nx0 = n00 + (n10 - n00) * u;
    float nx1 = n01 + (n11 - n01) * u;
    return nx0 + (nx1 - nx0) * v;
}

inline uint32_t NextRand(uint32_t& state) {
    state = state * 1664525u + 1013904223u;
    return state;
}

inline float Rand01(uint32_t& state) {
    return (NextRand(state) >> 8) / 16777215.0f;
}

} // namespace

double D2DContext::NowMs() {
    static LARGE_INTEGER freq = []() {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return f;
    }();
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return (static_cast<double>(now.QuadPart) * 1000.0) / static_cast<double>(freq.QuadPart);
}

bool D2DContext::Initialize() {
    UINT creationFlags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    D3D_FEATURE_LEVEL featureLevels[] = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0
    };

    HRESULT hr = D3D11CreateDevice(
        nullptr,
        D3D_DRIVER_TYPE_HARDWARE,
        nullptr,
        creationFlags,
        featureLevels,
        ARRAYSIZE(featureLevels),
        D3D11_SDK_VERSION,
        &d3dDevice_,
        nullptr,
        &d3dContext_
    );
    if (FAILED(hr)) {
        hr = D3D11CreateDevice(
            nullptr,
            D3D_DRIVER_TYPE_WARP,
            nullptr,
            creationFlags,
            featureLevels,
            ARRAYSIZE(featureLevels),
            D3D11_SDK_VERSION,
            &d3dDevice_,
            nullptr,
            &d3dContext_
        );
        if (FAILED(hr)) return false;
    }

    if (FAILED(d3dDevice_.As(&dxgiDevice_))) return false;

    ComPtr<IDXGIAdapter> adapter;
    if (FAILED(dxgiDevice_->GetAdapter(&adapter))) return false;
    if (FAILED(adapter->GetParent(IID_PPV_ARGS(&dxgiFactory_)))) return false;

    D2D1_FACTORY_OPTIONS options{};
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1), &options, &d2dFactory_))) {
        return false;
    }

    if (FAILED(d2dFactory_->CreateDevice(dxgiDevice_.Get(), &d2dDevice_))) {
        return false;
    }

    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), &dwriteFactory_))) {
        return false;
    }

    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wicFactory_)))) {
        return false;
    }

    if (FAILED(DCompositionCreateDevice(dxgiDevice_.Get(), IID_PPV_ARGS(&dcompDevice_)))) {
        return false;
    }

    // Load real photographed paper & sticky-note PNG textures (gracefully falls back to procedural if missing)
    textures_.LoadFromDisk(wicFactory_.Get());

    ComPtr<IDWriteFontCollection> sysFonts;
    if (SUCCEEDED(dwriteFactory_->GetSystemFontCollection(&sysFonts))) {
        const wchar_t* candidates[] = {
            L"Segoe UI Variable Text",
            L"Segoe UI",
            L"Microsoft YaHei UI"
        };
        for (const wchar_t* cand : candidates) {
            UINT32 idx = 0;
            BOOL exists = FALSE;
            if (SUCCEEDED(sysFonts->FindFamilyName(cand, &idx, &exists)) && exists) {
                primaryFontFamily_ = cand;
                break;
            }
        }
    }

    return true;
}

void D2DContext::Shutdown() {
    textures_.Clear();
    dcompDevice_.Reset();
    wicFactory_.Reset();
    dwriteFactory_.Reset();
    d2dDevice_.Reset();
    d2dFactory_.Reset();
    dxgiFactory_.Reset();
    dxgiDevice_.Reset();
    d3dContext_.Reset();
    d3dDevice_.Reset();
}

bool D2DContext::CreateDeviceContext(ComPtr<ID2D1DeviceContext>& outContext) const {
    if (!d2dDevice_) return false;
    HRESULT hr = d2dDevice_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &outContext);
    if (FAILED(hr)) return false;
    outContext->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    outContext->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    return true;
}

bool D2DContext::CreatePaperGrainBrush(ID2D1DeviceContext* ctx, ComPtr<ID2D1BitmapBrush>& outBrush) const {
    if (!ctx) return false;

    // 256x256 seamless tactile cold-press cotton paper texture:
    // 1. Multi-octave paper tooth (coarse undulation + medium pulp dimples + crisp fine grain)
    // 2. Subtle directional laid-paper lines
    // 3. Organic short cotton/plant fibers scattered cleanly with tile wraparound
    constexpr int size = 256;
    std::vector<float> heightField(size * size, 0.0f);

    for (int y = 0; y < size; ++y) {
        // Subtle horizontal laid-paper watermark rhythm (every 8px)
        float laid = std::sin(static_cast<float>(y) * 3.14159265f / 4.0f) * 0.045f;
        for (int x = 0; x < size; ++x) {
            float coarse = SmoothNoise(x * 0.0625f, y * 0.0625f, 16, 11u) - 0.5f;   // 16px soft paper wave
            float medium = SmoothNoise(x * 0.1875f, y * 0.1875f, 48, 37u) - 0.5f;   // 5px pulp tooth
            float fine   = SmoothNoise(x * 0.5f,    y * 0.5f,   128, 83u) - 0.5f;   // 2px cotton grain
            float micro  = ((Hash2D(x, y, size, 151u) & 0xFFFF) / 65535.0f) - 0.5f; // 1px crisp grit

            heightField[y * size + x] =
                coarse * 0.34f +
                medium * 0.30f +
                fine   * 0.24f +
                micro  * 0.16f +
                laid;
        }
    }

    // Scatter realistic short paper pulp fibers (both dark natural flecks & bright cotton threads)
    uint32_t rng = 0x50415045u;
    for (int f = 0; f < 160; ++f) {
        float fx = Rand01(rng) * size;
        float fy = Rand01(rng) * size;
        float angle = Rand01(rng) * 6.2831853f;
        float len = 4.0f + Rand01(rng) * 11.0f;
        float sign = (Rand01(rng) < 0.65f) ? -1.0f : 1.0f;
        float strength = (0.14f + Rand01(rng) * 0.18f) * sign;

        int steps = static_cast<int>(len * 1.5f);
        float dx = std::cos(angle) / 1.5f;
        float dy = std::sin(angle) / 1.5f;
        for (int s = 0; s < steps; ++s) {
            int px = (static_cast<int>(std::floor(fx + dx * s)) % size + size) % size;
            int py = (static_cast<int>(std::floor(fy + dy * s)) % size + size) % size;
            float taper = std::sin((static_cast<float>(s) / std::max(1, steps)) * 3.14159265f);
            heightField[py * size + px] += strength * taper;
        }
    }

    // Subtle directional lighting emboss (top-left studio light) so paper tooth looks genuinely 3D-tactile!
    std::vector<uint32_t> pixels(size * size);
    for (int y = 0; y < size; ++y) {
        int yUp = (y - 1 + size) % size;
        for (int x = 0; x < size; ++x) {
            int xLeft = (x - 1 + size) % size;
            float hC = heightField[y * size + x];
            float slope = (hC - heightField[y * size + xLeft]) * 0.55f +
                          (hC - heightField[yUp * size + x]) * 0.75f;

            float shade = hC * 0.65f + slope * 1.15f; // Signed [-0.6 .. +0.6]

            uint8_t r, g, b, a;
            if (shade < 0.0f) {
                float mag = std::clamp(-shade * 2.1f, 0.0f, 1.0f);
                a = static_cast<uint8_t>(mag * 255.0f);
                // Warm natural shadow pore (clean archival taupe-grey, never muddy)
                r = static_cast<uint8_t>((0x5A * a) / 255);
                g = static_cast<uint8_t>((0x53 * a) / 255);
                b = static_cast<uint8_t>((0x47 * a) / 255);
            } else {
                float mag = std::clamp(shade * 1.9f, 0.0f, 1.0f);
                a = static_cast<uint8_t>(mag * 255.0f);
                // Crisp sunlit cotton ridge highlight
                r = a;
                g = a;
                b = static_cast<uint8_t>((0xFB * a) / 255);
            }

            pixels[y * size + x] = (static_cast<uint32_t>(a) << 24) |
                                   (static_cast<uint32_t>(r) << 16) |
                                   (static_cast<uint32_t>(g) << 8) |
                                   static_cast<uint32_t>(b);
        }
    }

    D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_NONE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)
    );

    ComPtr<ID2D1Bitmap1> bitmap;
    HRESULT hr = ctx->CreateBitmap(D2D1::SizeU(size, size), pixels.data(), size * 4, &props, &bitmap);
    if (FAILED(hr)) return false;

    D2D1_BITMAP_BRUSH_PROPERTIES brushProps = D2D1::BitmapBrushProperties(
        D2D1_EXTEND_MODE_WRAP,
        D2D1_EXTEND_MODE_WRAP,
        D2D1_BITMAP_INTERPOLATION_MODE_LINEAR
    );

    hr = ctx->CreateBitmapBrush(bitmap.Get(), brushProps, &outBrush);
    return SUCCEEDED(hr);
}

bool D2DContext::CreateTextFormat(
    float fontSizeDip,
    DWRITE_FONT_WEIGHT weight,
    ComPtr<IDWriteTextFormat>& outFormat,
    DWRITE_TEXT_ALIGNMENT textAlign,
    DWRITE_PARAGRAPH_ALIGNMENT paraAlign,
    const wchar_t* fontFamily
) const {
    if (!dwriteFactory_) return false;
    const wchar_t* family = fontFamily ? fontFamily : primaryFontFamily_.c_str();
    HRESULT hr = dwriteFactory_->CreateTextFormat(
        family,
        nullptr,
        weight,
        DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL,
        fontSizeDip,
        L"zh-CN",
        &outFormat
    );
    if (FAILED(hr)) return false;
    outFormat->SetTextAlignment(textAlign);
    outFormat->SetParagraphAlignment(paraAlign);
    return true;
}

void D2DContext::DrawFastPaperShadow(
    ID2D1DeviceContext* ctx,
    ID2D1SolidColorBrush* solidBrush,
    const D2D1_RECT_F& rect,
    float radius,
    float elevation,
    float opacityScale
) {
    if (!ctx || !solidBrush || elevation <= 0.0f || opacityScale <= 0.001f) return;

    solidBrush->SetColor(PaperTheme::ShadowTint);

    // 2-layer crisp physical paper shadow: soft diffused drop + tight contact edge
    // Much faster than 7-layer blur while looking crisper like real stacked paper!
    float spread = elevation * 0.55f;
    float dropY = elevation * 0.58f;
    D2D1_ROUNDED_RECT soft{
        D2D1::RectF(rect.left - spread * 0.35f, rect.top + dropY * 0.55f, rect.right + spread * 0.45f, rect.bottom + dropY + spread * 0.35f),
        radius + 2.0f,
        radius + 2.0f
    };
    solidBrush->SetOpacity(0.085f * opacityScale);
    ctx->FillRoundedRectangle(soft, solidBrush);

    D2D1_ROUNDED_RECT contact{
        D2D1::RectF(rect.left + 0.5f, rect.top + 1.5f, rect.right + 1.0f, rect.bottom + 2.2f),
        radius,
        radius
    };
    solidBrush->SetOpacity(0.11f * opacityScale);
    ctx->FillRoundedRectangle(contact, solidBrush);
    solidBrush->SetOpacity(1.0f);
}

void D2DContext::FillPaperSurface(
    ID2D1DeviceContext* ctx,
    ID2D1SolidColorBrush* solidBrush,
    const D2D1_ROUNDED_RECT& rrect,
    const D2D1_COLOR_F& baseColor,
    ID2D1BitmapBrush* grainBrush,
    float grainOpacity,
    bool drawCutEdge,
    const D2D1_COLOR_F* customBorderColor
) {
    if (!ctx || !solidBrush) return;

    solidBrush->SetOpacity(1.0f);
    solidBrush->SetColor(baseColor);
    ctx->FillRoundedRectangle(rrect, solidBrush);

    if (grainBrush && grainOpacity > 0.001f) {
        grainBrush->SetOpacity(grainOpacity);
        ctx->FillRoundedRectangle(rrect, grainBrush);
    }

    if (drawCutEdge) {
        // Subtle top-edge paper thickness highlight
        D2D1_ROUNDED_RECT inner{
            D2D1::RectF(rrect.rect.left + 1.0f, rrect.rect.top + 1.0f, rrect.rect.right - 1.0f, rrect.rect.bottom - 1.0f),
            std::max(0.0f, rrect.radiusX - 1.0f),
            std::max(0.0f, rrect.radiusY - 1.0f)
        };
        solidBrush->SetColor(PaperTheme::EdgeInnerLight);
        ctx->DrawRoundedRectangle(inner, solidBrush, 1.0f);

        // Precision cut cardstock edge
        D2D1_COLOR_F borderCol = customBorderColor ? *customBorderColor : PaperTheme::EdgeHairline;
        D2D1_ROUNDED_RECT outer{
            D2D1::RectF(rrect.rect.left + 0.5f, rrect.rect.top + 0.5f, rrect.rect.right - 0.5f, rrect.rect.bottom - 0.5f),
            rrect.radiusX,
            rrect.radiusY
        };
        solidBrush->SetColor(borderCol);
        ctx->DrawRoundedRectangle(outer, solidBrush, 1.0f);
    }
}

void D2DContext::FillPaperRect(
    ID2D1DeviceContext* ctx,
    ID2D1SolidColorBrush* solidBrush,
    const D2D1_RECT_F& rect,
    const D2D1_COLOR_F& baseColor,
    ID2D1BitmapBrush* grainBrush,
    float grainOpacity
) {
    if (!ctx || !solidBrush) return;

    solidBrush->SetOpacity(1.0f);
    solidBrush->SetColor(baseColor);
    ctx->FillRectangle(rect, solidBrush);

    if (grainBrush && grainOpacity > 0.001f) {
        grainBrush->SetOpacity(grainOpacity);
        ctx->FillRectangle(rect, grainBrush);
    }
}

void D2DContext::DrawStickyNote(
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
) {
    if (!ctx || !factory || !solidBrush) return;

    // 1. Asymmetric realistic sticky-note shadow (slightly lifted at bottom-right curled corner)
    solidBrush->SetColor(PaperTheme::ShadowTint);
    D2D1_RECT_F sh1 = D2D1::RectF(
        rect.left + 1.5f,
        rect.top + elevation * 0.55f,
        rect.right + elevation * 0.45f,
        rect.bottom + elevation * 0.85f
    );
    solidBrush->SetOpacity(0.095f);
    ctx->FillRoundedRectangle(D2D1::RoundedRect(sh1, 4.0f, 4.0f), solidBrush);

    D2D1_RECT_F sh2 = D2D1::RectF(rect.left + 0.5f, rect.top + 1.5f, rect.right + 1.5f, rect.bottom + 2.5f);
    solidBrush->SetOpacity(0.11f);
    ctx->FillRoundedRectangle(D2D1::RoundedRect(sh2, 3.0f, 3.0f), solidBrush);
    solidBrush->SetOpacity(1.0f);

    // 2. Build sticky-note body polygon with dog-ear cut at bottom-right
    ComPtr<ID2D1PathGeometry> bodyGeo;
    if (SUCCEEDED(factory->CreatePathGeometry(&bodyGeo))) {
        ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(bodyGeo->Open(&sink))) {
            sink->BeginFigure(D2D1::Point2F(rect.left, rect.top), D2D1_FIGURE_BEGIN_FILLED);
            sink->AddLine(D2D1::Point2F(rect.right, rect.top));
            sink->AddLine(D2D1::Point2F(rect.right, rect.bottom - foldSize));
            sink->AddLine(D2D1::Point2F(rect.right - foldSize, rect.bottom));
            sink->AddLine(D2D1::Point2F(rect.left, rect.bottom));
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            sink->Close();
        }

        // Fill note paper + vivid cotton grain texture
        solidBrush->SetColor(paperFill);
        ctx->FillGeometry(bodyGeo.Get(), solidBrush);

        if (grainBrush) {
            grainBrush->SetOpacity(0.22f);
            ctx->FillGeometry(bodyGeo.Get(), grainBrush);
        }

        // Subtle adhesive glue strip band along the top edge (gives real sticky-note feel!)
        solidBrush->SetColor(D2D1::ColorF(accentColor.r, accentColor.g, accentColor.b, 0.14f));
        ctx->FillRectangle(D2D1::RectF(rect.left + 1.0f, rect.top + 1.0f, rect.right - 1.0f, rect.top + 8.0f), solidBrush);

        // Crisp fountain-pen color header line at top
        solidBrush->SetColor(accentColor);
        ctx->FillRectangle(D2D1::RectF(rect.left, rect.top, rect.right, rect.top + 3.0f), solidBrush);

        // Crisp paper cut border
        solidBrush->SetColor(emphasized ? accentColor : borderColor);
        ctx->DrawGeometry(bodyGeo.Get(), solidBrush, emphasized ? 1.5f : 1.0f);
    }

    // 3. Folded bottom-right dog-ear corner flap + tiny crease shadow
    ComPtr<ID2D1PathGeometry> foldGeo;
    if (SUCCEEDED(factory->CreatePathGeometry(&foldGeo))) {
        ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(foldGeo->Open(&sink))) {
            sink->BeginFigure(D2D1::Point2F(rect.right - foldSize, rect.bottom), D2D1_FIGURE_BEGIN_FILLED);
            sink->AddLine(D2D1::Point2F(rect.right - foldSize, rect.bottom - foldSize));
            sink->AddLine(D2D1::Point2F(rect.right, rect.bottom - foldSize));
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            sink->Close();
        }

        // Tiny underside shadow cast by the curled flap onto the note
        solidBrush->SetColor(PaperTheme::ShadowTint);
        solidBrush->SetOpacity(0.10f);
        ctx->DrawLine(
            D2D1::Point2F(rect.right - foldSize - 1.5f, rect.bottom - 1.0f),
            D2D1::Point2F(rect.right - 1.0f, rect.bottom - foldSize - 1.5f),
            solidBrush,
            2.5f
        );
        solidBrush->SetOpacity(1.0f);

        solidBrush->SetColor(foldColor);
        ctx->FillGeometry(foldGeo.Get(), solidBrush);

        if (grainBrush) {
            grainBrush->SetOpacity(0.16f);
            ctx->FillGeometry(foldGeo.Get(), grainBrush);
        }

        solidBrush->SetColor(borderColor);
        ctx->DrawGeometry(foldGeo.Get(), solidBrush, 0.9f);
    }
}

void D2DContext::DrawSoftPaperShadow(
    ID2D1DeviceContext* ctx,
    const D2D1_RECT_F& rect,
    float radius,
    float elevation,
    float opacityScale
) {
    if (!ctx) return;
    ComPtr<ID2D1SolidColorBrush> brush;
    if (SUCCEEDED(ctx->CreateSolidColorBrush(PaperTheme::ShadowTint, &brush))) {
        DrawFastPaperShadow(ctx, brush.Get(), rect, radius, elevation, opacityScale);
    }
}

void D2DContext::FillPaperSurface(
    ID2D1DeviceContext* ctx,
    const D2D1_ROUNDED_RECT& rrect,
    const D2D1_COLOR_F& baseColor,
    ID2D1BitmapBrush* grainBrush,
    float grainOpacity,
    bool drawCutEdge,
    const D2D1_COLOR_F* customBorderColor
) {
    if (!ctx) return;
    ComPtr<ID2D1SolidColorBrush> brush;
    if (SUCCEEDED(ctx->CreateSolidColorBrush(baseColor, &brush))) {
        FillPaperSurface(ctx, brush.Get(), rrect, baseColor, grainBrush, grainOpacity, drawCutEdge, customBorderColor);
    }
}

void D2DContext::FillPaperRect(
    ID2D1DeviceContext* ctx,
    const D2D1_RECT_F& rect,
    const D2D1_COLOR_F& baseColor,
    ID2D1BitmapBrush* grainBrush,
    float grainOpacity
) {
    if (!ctx) return;
    ComPtr<ID2D1SolidColorBrush> brush;
    if (SUCCEEDED(ctx->CreateSolidColorBrush(baseColor, &brush))) {
        FillPaperRect(ctx, brush.Get(), rect, baseColor, grainBrush, grainOpacity);
    }
}

} // namespace PaperShell
