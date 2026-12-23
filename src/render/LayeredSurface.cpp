#include "render/LayeredSurface.h"

#include <algorithm>

namespace PaperShell {

bool LayeredSurface::Initialize(const D2DContext& d2d, HWND hwnd, UINT pixelWidth, UINT pixelHeight, float dpi) {
    Shutdown();

    shared_ = &d2d;
    hwnd_ = hwnd;
    pixelWidth_ = std::max(1u, pixelWidth);
    pixelHeight_ = std::max(1u, pixelHeight);
    dpi_ = std::max(96.0f, dpi);

    if (!shared_->CreateDeviceContext(d2dContext_)) return false;
    // paperGrain_ is created lazily in GetPaperGrain() only when a window falls back to procedural grain

    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = pixelWidth_;
    desc.Height = pixelHeight_;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.Stereo = FALSE;
    desc.SampleDesc.Count = 1;
    desc.SampleDesc.Quality = 0;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;

    HRESULT hr = shared_->GetDXGIFactory()->CreateSwapChainForComposition(
        shared_->GetD3DDevice(),
        &desc,
        nullptr,
        &swapChain_
    );
    if (FAILED(hr)) return false;

    hr = shared_->GetDCompDevice()->CreateTargetForHwnd(hwnd_, TRUE, &dcompTarget_);
    if (FAILED(hr)) return false;

    hr = shared_->GetDCompDevice()->CreateVisual(&dcompVisual_);
    if (FAILED(hr)) return false;

    hr = dcompVisual_->SetContent(swapChain_.Get());
    if (FAILED(hr)) return false;

    hr = dcompTarget_->SetRoot(dcompVisual_.Get());
    if (FAILED(hr)) return false;

    if (!BindBackBuffer()) return false;

    shared_->GetDCompDevice()->Commit();
    return true;
}

bool LayeredSurface::Resize(UINT pixelWidth, UINT pixelHeight, float dpi) {
    pixelWidth = std::max(1u, pixelWidth);
    pixelHeight = std::max(1u, pixelHeight);
    dpi_ = std::max(96.0f, dpi);

    if (!swapChain_ || !d2dContext_) {
        if (shared_ && hwnd_) {
            return Initialize(*shared_, hwnd_, pixelWidth, pixelHeight, dpi_);
        }
        return false;
    }

    if (pixelWidth == pixelWidth_ && pixelHeight == pixelHeight_) {
        d2dContext_->SetDpi(dpi_, dpi_);
        return true;
    }

    d2dContext_->SetTarget(nullptr);
    targetBitmap_.Reset();

    HRESULT hr = swapChain_->ResizeBuffers(0, pixelWidth, pixelHeight, DXGI_FORMAT_UNKNOWN, 0);
    if (FAILED(hr)) return false;

    pixelWidth_ = pixelWidth;
    pixelHeight_ = pixelHeight;
    if (!BindBackBuffer()) return false;

    if (shared_ && shared_->GetDCompDevice()) {
        shared_->GetDCompDevice()->Commit();
    }
    return true;
}

bool LayeredSurface::BindBackBuffer() {
    ComPtr<IDXGISurface> backBuffer;
    HRESULT hr = swapChain_->GetBuffer(0, IID_PPV_ARGS(&backBuffer));
    if (FAILED(hr)) return false;

    D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        dpi_,
        dpi_
    );

    hr = d2dContext_->CreateBitmapFromDxgiSurface(backBuffer.Get(), &props, &targetBitmap_);
    if (FAILED(hr)) return false;

    d2dContext_->SetTarget(targetBitmap_.Get());
    d2dContext_->SetDpi(dpi_, dpi_);
    return true;
}

ID2D1DeviceContext* LayeredSurface::BeginDraw() {
    if (!d2dContext_ || !targetBitmap_) return nullptr;
    d2dContext_->BeginDraw();
    d2dContext_->SetTransform(D2D1::Matrix3x2F::Identity());
    d2dContext_->Clear(D2D1::ColorF(0, 0, 0, 0));
    return d2dContext_.Get();
}

bool LayeredSurface::EndDraw() {
    if (!d2dContext_ || !swapChain_) return false;
    HRESULT hr = d2dContext_->EndDraw();
    if (FAILED(hr)) return false;

    // Non-blocking flip submission to DirectComposition; frame pacing is handled by a single
    // unified DwmFlush() per frame in ShellApp::RunMessageLoop() so multiple animating windows
    // never double-stall on VSync and always match native monitor refresh rate (60/120/144/240Hz).
    hr = swapChain_->Present(0, 0);
    if (shared_ && shared_->GetDCompDevice()) {
        shared_->GetDCompDevice()->Commit();
    }
    return SUCCEEDED(hr);
}

ID2D1BitmapBrush* LayeredSurface::GetPaperGrain() const {
    if (!paperGrain_ && shared_ && d2dContext_) {
        shared_->CreatePaperGrainBrush(d2dContext_.Get(), paperGrain_);
    }
    return paperGrain_.Get();
}

void LayeredSurface::Shutdown() {
    if (d2dContext_) {
        d2dContext_->SetTarget(nullptr);
    }
    targetBitmap_.Reset();
    dcompVisual_.Reset();
    dcompTarget_.Reset();
    swapChain_.Reset();
    paperGrain_.Reset();
    d2dContext_.Reset();
    hwnd_ = nullptr;
    pixelWidth_ = 0;
    pixelHeight_ = 0;
}

} // namespace PaperShell
