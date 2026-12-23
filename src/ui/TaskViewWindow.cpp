#include "ui/TaskViewWindow.h"
#include "render/PaperTheme.h"

#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cwchar>

namespace PaperShell {

namespace {

constexpr wchar_t kTaskViewClass[] = L"PaperShellTaskView";
constexpr UINT_PTR kAnimTimerId = 41;
constexpr float kOpenAnimMs = 180.0f;
constexpr float kCloseAnimMs = 125.0f;
constexpr float kAnimMinScale = 0.94f;
constexpr float kAnimSlideY = 26.0f;
constexpr float kHeaderH = 68.0f;
constexpr float kGridPadX = 56.0f;
constexpr float kGridPadBottom = 36.0f;
constexpr float kCardGap = 24.0f;
constexpr float kCardHeaderH = 34.0f;
constexpr float kCardPad = 10.0f;
constexpr float kCloseBtnSize = 24.0f;
constexpr float kCardRadius = 12.0f;
constexpr float kThumbRadius = 6.0f;

bool PointInRectF(const D2D1_RECT_F& r, float x, float y) {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

} // namespace

bool TaskViewWindow::Initialize(HINSTANCE hInst, const D2DContext& d2d, WindowTracker& tracker, const ShellSettings& settings) {
    Shutdown();
    d2d_ = &d2d;
    tracker_ = &tracker;
    settings_ = settings;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &TaskViewWindow::WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kTaskViewClass;
    RegisterClassExW(&wc);

    // Activatable WS_POPUP with WS_EX_LAYERED (LWA_ALPHA, NOT WS_EX_NOREDIRECTIONBITMAP)
    // so keyboard navigation, smooth fade animations, and DwmRegisterThumbnail all composite cleanly.
    hwnd_ = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED,
        kTaskViewClass,
        L"PaperShell Task View",
        WS_POPUP,
        0, 0, 800, 600,
        nullptr, nullptr, hInst, this
    );
    if (!hwnd_) return false;
    SetLayeredWindowAttributes(hwnd_, 0, 0, LWA_ALPHA);

    dpi_ = static_cast<float>(GetDpiForWindow(hwnd_));

    d2d_->CreateTextFormat(22.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, fontHeader_, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    d2d_->CreateTextFormat(13.0f, DWRITE_FONT_WEIGHT_NORMAL, fontSub_, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    d2d_->CreateTextFormat(12.0f, DWRITE_FONT_WEIGHT_MEDIUM, fontHint_, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    d2d_->CreateTextFormat(12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, fontCardTitle_, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    if (fontCardTitle_) {
        fontCardTitle_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        DWRITE_TRIMMING trim{ DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
        ComPtr<IDWriteInlineObject> ellipsis;
        if (SUCCEEDED(d2d_->GetDWriteFactory()->CreateEllipsisTrimmingSign(fontCardTitle_.Get(), &ellipsis))) {
            fontCardTitle_->SetTrimming(&trim, ellipsis.Get());
        }
    }
    d2d_->CreateTextFormat(13.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, fontClose_, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    d2d_->CreateTextFormat(12.0f, DWRITE_FONT_WEIGHT_NORMAL, fontFallback_, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    d2d_->CreateTextFormat(18.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, fontEmptyTitle_, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    return true;
}

void TaskViewWindow::Shutdown() {
    if (hwnd_) {
        KillTimer(hwnd_, kAnimTimerId);
    }
    UnregisterAllThumbnails();
    cards_.clear();
    wallpaperBitmap_.Reset();
    wallpaperLoaded_ = false;
    solidBrush_.Reset();
    rt_.Reset();
    fontHeader_.Reset();
    fontSub_.Reset();
    fontHint_.Reset();
    fontCardTitle_.Reset();
    fontClose_.Reset();
    fontFallback_.Reset();
    fontEmptyTitle_.Reset();
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    visible_ = false;
    animMode_ = AnimMode::Idle;
    animProgress_ = 0.0f;
    hoveredCard_ = -1;
    hoveredClose_ = false;
    selectedIndex_ = 0;
}

void TaskViewWindow::ApplySettings(const ShellSettings& settings, bool /*rebuildTextures*/) {
    settings_ = settings;
    if (visible_ && hwnd_) {
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

bool TaskViewWindow::EnsureRenderTarget() {
    if (!hwnd_ || !d2d_) return false;
    if (rt_) return true;

    RECT rc{};
    GetClientRect(hwnd_, &rc);
    UINT32 pxW = static_cast<UINT32>(std::max<LONG>(1, rc.right - rc.left));
    UINT32 pxH = static_cast<UINT32>(std::max<LONG>(1, rc.bottom - rc.top));

    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties();
    props.dpiX = dpi_;
    props.dpiY = dpi_;
    D2D1_HWND_RENDER_TARGET_PROPERTIES hwndProps = D2D1::HwndRenderTargetProperties(
        hwnd_,
        D2D1::SizeU(pxW, pxH),
        D2D1_PRESENT_OPTIONS_NONE
    );

    if (FAILED(d2d_->GetD2DFactory()->CreateHwndRenderTarget(props, hwndProps, &rt_))) {
        return false;
    }
    rt_->CreateSolidColorBrush(PaperTheme::InkPrimary, &solidBrush_);
    wallpaperLoaded_ = false;
    return true;
}

void TaskViewWindow::LoadWallpaper() {
    if (wallpaperLoaded_ || !rt_ || !d2d_) return;
    wallpaperLoaded_ = true;
    wallpaperBitmap_.Reset();

    wchar_t path[MAX_PATH * 2]{};
    if (!SystemParametersInfoW(SPI_GETDESKWALLPAPER, ARRAYSIZE(path), path, 0) || path[0] == L'\0') {
        return;
    }

    auto* wic = d2d_->GetWICFactory();
    if (!wic) return;

    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(wic->CreateDecoderFromFilename(path, nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder))) {
        return;
    }
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame))) return;

    ComPtr<IWICFormatConverter> converter;
    if (FAILED(wic->CreateFormatConverter(&converter))) return;

    if (FAILED(converter->Initialize(
            frame.Get(),
            GUID_WICPixelFormat32bppPBGRA,
            WICBitmapDitherTypeNone,
            nullptr,
            0.0f,
            WICBitmapPaletteTypeCustom))) {
        return;
    }

    rt_->CreateBitmapFromWicBitmap(converter.Get(), nullptr, &wallpaperBitmap_);
}

void TaskViewWindow::UnregisterAllThumbnails() {
    for (auto& c : cards_) {
        if (c.thumb) {
            DwmUnregisterThumbnail(c.thumb);
            c.thumb = nullptr;
        }
        c.thumbValid = false;
    }
}

void TaskViewWindow::Open() {
    if (!hwnd_) return;
    if (visible_ && animMode_ != AnimMode::Closing) return;

    // If re-opened mid-close, smoothly reverse back to open
    if (visible_ && animMode_ == AnimMode::Closing) {
        AllowSetForegroundWindow(ASFW_ANY);
        SetForegroundWindow(hwnd_);
        SetFocus(hwnd_);
        StartAnimation(true);
        return;
    }

    POINT pt{ 0, 0 };
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) return;

    dpi_ = static_cast<float>(GetDpiForWindow(hwnd_));
    int pxW = mi.rcMonitor.right - mi.rcMonitor.left;
    int pxH = mi.rcMonitor.bottom - mi.rcMonitor.top;
    float scale = dpi_ / 96.0f;
    dipW_ = pxW / scale;
    dipH_ = pxH / scale;
    scrollY_ = 0.0f;
    hoveredCard_ = -1;
    hoveredClose_ = false;
    selectedIndex_ = 0;
    animProgress_ = 0.0f;

    SetLayeredWindowAttributes(hwnd_, 0, 0, LWA_ALPHA);
    SetWindowPos(hwnd_, HWND_TOPMOST, mi.rcMonitor.left, mi.rcMonitor.top, pxW, pxH, SWP_SHOWWINDOW);
    visible_ = true;

    if (EnsureRenderTarget()) {
        rt_->SetDpi(dpi_, dpi_);
        rt_->Resize(D2D1::SizeU(static_cast<UINT32>(std::max(1, pxW)), static_cast<UINT32>(std::max(1, pxH))));
        LoadWallpaper();
    }

    RebuildCardsFromTracker();

    // Bring Task View to foreground so Esc / arrows / Enter / Delete work immediately
    AllowSetForegroundWindow(ASFW_ANY);
    SetForegroundWindow(hwnd_);
    SetFocus(hwnd_);

    if (onVisibilityChanged) {
        onVisibilityChanged(true);
    }

    StartAnimation(true);
}

void TaskViewWindow::Close(bool immediate) {
    if (!visible_ || closing_) return;
    if (immediate) {
        FinishClose();
        return;
    }
    if (animMode_ == AnimMode::Closing) return;
    StartAnimation(false);
}

void TaskViewWindow::FinishClose() {
    if (!visible_ || closing_) return;
    closing_ = true;
    visible_ = false;
    animMode_ = AnimMode::Idle;
    animProgress_ = 0.0f;
    trackingMouse_ = false;
    hoveredCard_ = -1;
    hoveredClose_ = false;

    if (hwnd_) {
        KillTimer(hwnd_, kAnimTimerId);
    }
    UnregisterAllThumbnails();
    cards_.clear();

    if (hwnd_) {
        SetLayeredWindowAttributes(hwnd_, 0, 0, LWA_ALPHA);
        ShowWindow(hwnd_, SW_HIDE);
    }

    if (onVisibilityChanged) {
        onVisibilityChanged(false);
    }
    closing_ = false;
}

void TaskViewWindow::Toggle() {
    if (IsVisible()) {
        Close();
    } else {
        Open();
    }
}

void TaskViewWindow::StartAnimation(bool opening) {
    if (!hwnd_) return;
    animMode_ = opening ? AnimMode::Opening : AnimMode::Closing;
    animFrom_ = animProgress_;
    animTo_ = opening ? 1.0f : 0.0f;
    animStartMs_ = GetTickCount64();
    float fullDur = opening ? kOpenAnimMs : kCloseAnimMs;
    float dist = std::fabs(animTo_ - animFrom_);
    animDurationMs_ = std::max(45.0f, fullDur * std::clamp(dist, 0.2f, 1.0f));

    SetTimer(hwnd_, kAnimTimerId, 15, nullptr);
    StepAnimation();
}

void TaskViewWindow::StepAnimation() {
    if (!visible_ || animMode_ == AnimMode::Idle) return;

    float elapsed = static_cast<float>(GetTickCount64() - animStartMs_);
    float t = std::clamp(elapsed / animDurationMs_, 0.0f, 1.0f);
    // Ease-out cubic for snappy, tactile paper settle
    float inv = 1.0f - t;
    float eased = 1.0f - inv * inv * inv;
    animProgress_ = std::clamp(animFrom_ + (animTo_ - animFrom_) * eased, 0.0f, 1.0f);

    if (hwnd_) {
        BYTE alpha = static_cast<BYTE>(std::lround(animProgress_ * 255.0f));
        SetLayeredWindowAttributes(hwnd_, 0, alpha, LWA_ALPHA);
    }

    UpdateThumbnailRects();
    Render();

    if (t >= 1.0f) {
        if (hwnd_) {
            KillTimer(hwnd_, kAnimTimerId);
        }
        bool wasClosing = (animMode_ == AnimMode::Closing);
        animMode_ = AnimMode::Idle;
        if (wasClosing) {
            FinishClose();
        }
    }
}

D2D1_RECT_F TaskViewWindow::ApplyAnimTransform(const D2D1_RECT_F& r) const {
    float p = std::clamp(animProgress_, 0.0f, 1.0f);
    float s = kAnimMinScale + (1.0f - kAnimMinScale) * p;
    float dy = (1.0f - p) * kAnimSlideY;
    float cx = dipW_ * 0.5f;
    float cy = dipH_ * 0.5f;
    return D2D1::RectF(
        cx + (r.left - cx) * s,
        cy + (r.top - cy) * s + dy,
        cx + (r.right - cx) * s,
        cy + (r.bottom - cy) * s + dy
    );
}

void TaskViewWindow::OnWindowsChanged() {
    if (!visible_ || !hwnd_) return;

    bool anyRemoved = false;
    for (auto it = cards_.begin(); it != cards_.end(); ) {
        if (!it->win.hwnd || !IsWindow(it->win.hwnd) || !IsWindowVisible(it->win.hwnd)) {
            if (it->thumb) DwmUnregisterThumbnail(it->thumb);
            it = cards_.erase(it);
            anyRemoved = true;
        } else {
            ++it;
        }
    }

    if (anyRemoved) {
        if (selectedIndex_ >= static_cast<int>(cards_.size())) {
            selectedIndex_ = std::max(0, static_cast<int>(cards_.size()) - 1);
        }
        hoveredCard_ = -1;
        hoveredClose_ = false;
        LayoutCards();
        UpdateThumbnailRects();
        Render();
    }
}

void TaskViewWindow::RebuildCardsFromTracker() {
    UnregisterAllThumbnails();
    cards_.clear();

    if (!tracker_) return;
    auto list = tracker_->GetWindowsMru();
    cards_.reserve(list.size());

    for (auto& w : list) {
        if (!w.hwnd || !IsWindow(w.hwnd)) continue;
        CardState cs;
        cs.win = std::move(w);
        if (rt_ && cs.win.icon.IsValid()) {
            D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)
            );
            rt_->CreateBitmap(
                D2D1::SizeU(cs.win.icon.width, cs.win.icon.height),
                cs.win.icon.bgra.data(),
                cs.win.icon.width * 4,
                bp,
                &cs.iconBitmap
            );
        }
        cards_.push_back(std::move(cs));
    }

    if (selectedIndex_ >= static_cast<int>(cards_.size())) {
        selectedIndex_ = std::max(0, static_cast<int>(cards_.size()) - 1);
    }

    LayoutCards();
    RebuildThumbnails();
}

void TaskViewWindow::LayoutCards() {
    size_t n = cards_.size();
    if (n == 0) {
        cols_ = 1;
        maxScrollY_ = 0.0f;
        scrollY_ = 0.0f;
        return;
    }

    if (n == 1) cols_ = 1;
    else if (n <= 4) cols_ = 2;
    else if (n <= 9) cols_ = 3;
    else cols_ = 4;

    int rows = static_cast<int>((n + static_cast<size_t>(cols_) - 1) / static_cast<size_t>(cols_));
    float availW = std::max(260.0f, dipW_ - kGridPadX * 2.0f - static_cast<float>(cols_ - 1) * kCardGap);
    float cardW = availW / static_cast<float>(cols_);
    if (n == 1) {
        cardW = std::min(cardW, 640.0f);
    } else if (cols_ == 2) {
        cardW = std::min(cardW, 560.0f);
    }
    float cardH = std::clamp(cardW * 0.64f, 190.0f, 320.0f);

    float totalGridW = static_cast<float>(cols_) * cardW + static_cast<float>(cols_ - 1) * kCardGap;
    float totalGridH = static_cast<float>(rows) * cardH + static_cast<float>(rows - 1) * kCardGap;
    float viewH = std::max(100.0f, dipH_ - kHeaderH - kGridPadBottom);

    maxScrollY_ = std::max(0.0f, totalGridH - viewH);
    scrollY_ = std::clamp(scrollY_, 0.0f, maxScrollY_);

    float startX = (dipW_ - totalGridW) * 0.5f;
    float startY = (maxScrollY_ <= 0.0f)
        ? (kHeaderH + (viewH - totalGridH) * 0.5f)
        : (kHeaderH + 8.0f);

    for (size_t i = 0; i < n; ++i) {
        int r = static_cast<int>(i) / cols_;
        int c = static_cast<int>(i) % cols_;

        // Center the last row neatly if partially filled
        int itemsInRow = (r == rows - 1) ? static_cast<int>(n - static_cast<size_t>(r * cols_)) : cols_;
        float rowW = static_cast<float>(itemsInRow) * cardW + static_cast<float>(itemsInRow - 1) * kCardGap;
        float rowStartX = (itemsInRow == cols_) ? startX : ((dipW_ - rowW) * 0.5f);

        float left = rowStartX + static_cast<float>(c) * (cardW + kCardGap);
        float top = startY + static_cast<float>(r) * (cardH + kCardGap) - scrollY_;
        float right = left + cardW;
        float bottom = top + cardH;

        cards_[i].cardRect = D2D1::RectF(left, top, right, bottom);
        cards_[i].closeRect = D2D1::RectF(
            right - kCardPad - kCloseBtnSize,
            top + (kCardHeaderH - kCloseBtnSize) * 0.5f + 2.0f,
            right - kCardPad,
            top + (kCardHeaderH + kCloseBtnSize) * 0.5f + 2.0f
        );
        cards_[i].thumbFrameRect = D2D1::RectF(
            left + kCardPad,
            top + kCardHeaderH + 4.0f,
            right - kCardPad,
            bottom - kCardPad
        );
    }
}

void TaskViewWindow::RebuildThumbnails() {
    if (!hwnd_) return;
    for (auto& c : cards_) {
        c.thumb = nullptr;
        c.thumbValid = false;
        if (!c.win.hwnd || !IsWindow(c.win.hwnd)) continue;

        HTHUMBNAIL hThumb = nullptr;
        if (SUCCEEDED(DwmRegisterThumbnail(hwnd_, c.win.hwnd, &hThumb)) && hThumb) {
            c.thumb = hThumb;
        }
    }
    UpdateThumbnailRects();
}

void TaskViewWindow::UpdateThumbnailRects() {
    float scale = dpi_ / 96.0f;

    for (auto& c : cards_) {
        if (!c.thumb) continue;

        // Hide DWM thumbnail if card is scrolled past the header or below the viewport
        // so live thumbnails never bleed over the header bar.
        if (c.cardRect.top < kHeaderH || c.cardRect.bottom > dipH_ - 6.0f) {
            DWM_THUMBNAIL_PROPERTIES hideProps{};
            hideProps.dwFlags = DWM_TNP_VISIBLE;
            hideProps.fVisible = FALSE;
            DwmUpdateThumbnailProperties(c.thumb, &hideProps);
            c.thumbValid = false;
            continue;
        }

        SIZE srcSize{};
        if (FAILED(DwmQueryThumbnailSourceSize(c.thumb, &srcSize)) || srcSize.cx <= 0 || srcSize.cy <= 0) {
            DWM_THUMBNAIL_PROPERTIES hideProps{};
            hideProps.dwFlags = DWM_TNP_VISIBLE;
            hideProps.fVisible = FALSE;
            DwmUpdateThumbnailProperties(c.thumb, &hideProps);
            c.thumbValid = false;
            continue;
        }

        D2D1_RECT_F animFrame = ApplyAnimTransform(c.thumbFrameRect);
        float fLeft = (animFrame.left + 2.0f) * scale;
        float fTop = (animFrame.top + 2.0f) * scale;
        float fRight = (animFrame.right - 2.0f) * scale;
        float fBottom = (animFrame.bottom - 2.0f) * scale;
        float availW = std::max(1.0f, fRight - fLeft);
        float availH = std::max(1.0f, fBottom - fTop);

        float ratio = std::min(availW / static_cast<float>(srcSize.cx), availH / static_cast<float>(srcSize.cy));
        ratio = std::min(ratio, 1.25f);
        float dstW = std::max(1.0f, static_cast<float>(srcSize.cx) * ratio);
        float dstH = std::max(1.0f, static_cast<float>(srcSize.cy) * ratio);

        int dstLeft = static_cast<int>(std::lround(fLeft + (availW - dstW) * 0.5f));
        int dstTop = static_cast<int>(std::lround(fTop + (availH - dstH) * 0.5f));
        int dstRight = dstLeft + static_cast<int>(std::lround(dstW));
        int dstBottom = dstTop + static_cast<int>(std::lround(dstH));

        DWM_THUMBNAIL_PROPERTIES props{};
        props.dwFlags = DWM_TNP_RECTDESTINATION | DWM_TNP_VISIBLE | DWM_TNP_OPACITY | DWM_TNP_SOURCECLIENTAREAONLY;
        props.rcDestination = RECT{ dstLeft, dstTop, dstRight, dstBottom };
        props.opacity = static_cast<BYTE>(std::lround(std::clamp(animProgress_, 0.0f, 1.0f) * 255.0f));
        props.fVisible = (props.opacity > 0) ? TRUE : FALSE;
        props.fSourceClientAreaOnly = FALSE;

        c.thumbValid = SUCCEEDED(DwmUpdateThumbnailProperties(c.thumb, &props));
    }
}

void TaskViewWindow::EnsureSelectedVisible() {
    if (selectedIndex_ < 0 || selectedIndex_ >= static_cast<int>(cards_.size())) return;
    const auto& cr = cards_[selectedIndex_].cardRect;
    if (cr.top < kHeaderH + 4.0f) {
        scrollY_ = std::max(0.0f, scrollY_ - (kHeaderH + 8.0f - cr.top));
        LayoutCards();
        UpdateThumbnailRects();
    } else if (cr.bottom > dipH_ - kGridPadBottom) {
        scrollY_ = std::min(maxScrollY_, scrollY_ + (cr.bottom - (dipH_ - kGridPadBottom)));
        LayoutCards();
        UpdateThumbnailRects();
    }
}

int TaskViewWindow::HitTestCard(float dipX, float dipY) const {
    if (dipY < kHeaderH) return -1;
    for (size_t i = 0; i < cards_.size(); ++i) {
        if (cards_[i].cardRect.bottom < kHeaderH || cards_[i].cardRect.top > dipH_) continue;
        if (PointInRectF(cards_[i].cardRect, dipX, dipY)) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

bool TaskViewWindow::HitTestClose(size_t cardIdx, float dipX, float dipY) const {
    if (cardIdx >= cards_.size()) return false;
    return PointInRectF(cards_[cardIdx].closeRect, dipX, dipY);
}

void TaskViewWindow::CloseCardAt(size_t idx) {
    if (idx >= cards_.size()) return;
    HWND target = cards_[idx].win.hwnd;
    if (cards_[idx].thumb) {
        DwmUnregisterThumbnail(cards_[idx].thumb);
        cards_[idx].thumb = nullptr;
    }
    cards_.erase(cards_.begin() + static_cast<ptrdiff_t>(idx));
    if (selectedIndex_ >= static_cast<int>(cards_.size())) {
        selectedIndex_ = std::max(0, static_cast<int>(cards_.size()) - 1);
    }
    hoveredCard_ = -1;
    hoveredClose_ = false;
    LayoutCards();
    UpdateThumbnailRects();
    Render();

    WindowTracker::CloseWindow(target);
}

void TaskViewWindow::ActivateCardAt(size_t idx) {
    if (idx >= cards_.size()) return;
    HWND target = cards_[idx].win.hwnd;
    WindowTracker::BringToFront(target);
    Close();
}

void TaskViewWindow::Render() {
    if (!EnsureRenderTarget() || !solidBrush_) return;

    rt_->BeginDraw();
    rt_->Clear(HexColor(0x1E2533));

    // Wallpaper background + dark slate scrim so opaque cotton-paper cards pop cleanly
    if (wallpaperBitmap_) {
        D2D1_SIZE_F bmpSz = wallpaperBitmap_->GetSize();
        if (bmpSz.width > 0.0f && bmpSz.height > 0.0f) {
            float scale = std::max(dipW_ / bmpSz.width, dipH_ / bmpSz.height);
            float drawW = bmpSz.width * scale;
            float drawH = bmpSz.height * scale;
            float x = (dipW_ - drawW) * 0.5f;
            float y = (dipH_ - drawH) * 0.5f;
            rt_->DrawBitmap(
                wallpaperBitmap_.Get(),
                D2D1::RectF(x, y, x + drawW, y + drawH),
                1.0f,
                D2D1_BITMAP_INTERPOLATION_MODE_LINEAR
            );
        }
        solidBrush_->SetColor(HexColor(0x161D2A, 0.72f));
        rt_->FillRectangle(D2D1::RectF(0.0f, 0.0f, dipW_, dipH_), solidBrush_.Get());
    }

    // Header bar (subtle slide-down entry)
    float pAnim = std::clamp(animProgress_, 0.0f, 1.0f);
    float headerOffsetY = (1.0f - pAnim) * -10.0f;
    rt_->SetTransform(D2D1::Matrix3x2F::Translation(0.0f, headerOffsetY));
    if (fontHeader_) {
        solidBrush_->SetColor(PaperTheme::PaperCard);
        rt_->DrawTextW(L"任务视图", 4, fontHeader_.Get(), D2D1::RectF(42.0f, 12.0f, 180.0f, 56.0f), solidBrush_.Get());
    }
    if (fontSub_) {
        wchar_t countBuf[64]{};
        swprintf_s(countBuf, L"%zu 个打开的窗口", cards_.size());
        solidBrush_->SetColor(HexColor(0xCBD5E1));
        rt_->DrawTextW(countBuf, static_cast<UINT32>(wcslen(countBuf)), fontSub_.Get(), D2D1::RectF(152.0f, 15.0f, 360.0f, 56.0f), solidBrush_.Get());
    }
    if (fontHint_) {
        const wchar_t* hint = L"点击切换 · 中键或 × 关闭 · Esc 返回";
        D2D1_RECT_F pillRc = D2D1::RectF(dipW_ - 296.0f, 20.0f, dipW_ - 42.0f, 48.0f);
        solidBrush_->SetColor(HexColor(0x1E293B, 0.68f));
        rt_->FillRoundedRectangle(D2D1::RoundedRect(pillRc, 14.0f, 14.0f), solidBrush_.Get());
        solidBrush_->SetColor(HexColor(0xFFFFFF, 0.16f));
        rt_->DrawRoundedRectangle(D2D1::RoundedRect(pillRc, 14.0f, 14.0f), solidBrush_.Get(), 1.0f);
        solidBrush_->SetColor(HexColor(0xE2E8F0));
        rt_->DrawTextW(hint, static_cast<UINT32>(wcslen(hint)), fontHint_.Get(), pillRc, solidBrush_.Get());
    }

    // Empty state card
    float cardScale = kAnimMinScale + (1.0f - kAnimMinScale) * pAnim;
    float cardOffsetY = (1.0f - pAnim) * kAnimSlideY;
    D2D1::Matrix3x2F cardXform =
        D2D1::Matrix3x2F::Scale(cardScale, cardScale, D2D1::Point2F(dipW_ * 0.5f, dipH_ * 0.5f)) *
        D2D1::Matrix3x2F::Translation(0.0f, cardOffsetY);

    if (cards_.empty()) {
        rt_->SetTransform(cardXform);
        float cw = 360.0f;
        float ch = 128.0f;
        D2D1_RECT_F ec = D2D1::RectF((dipW_ - cw) * 0.5f, (dipH_ - ch) * 0.5f, (dipW_ + cw) * 0.5f, (dipH_ + ch) * 0.5f);
        solidBrush_->SetColor(HexColor(0x000000, 0.25f));
        rt_->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(ec.left + 2.0f, ec.top + 8.0f, ec.right + 2.0f, ec.bottom + 8.0f), 14.0f, 14.0f), solidBrush_.Get());
        solidBrush_->SetColor(PaperTheme::PaperCard);
        rt_->FillRoundedRectangle(D2D1::RoundedRect(ec, 14.0f, 14.0f), solidBrush_.Get());
        solidBrush_->SetColor(PaperTheme::EdgeHairline);
        rt_->DrawRoundedRectangle(D2D1::RoundedRect(ec, 14.0f, 14.0f), solidBrush_.Get(), 1.0f);

        if (fontEmptyTitle_) {
            const wchar_t* t1 = L"当前没有打开的窗口";
            solidBrush_->SetColor(PaperTheme::InkPrimary);
            rt_->DrawTextW(t1, static_cast<UINT32>(wcslen(t1)), fontEmptyTitle_.Get(), D2D1::RectF(ec.left, ec.top + 28.0f, ec.right, ec.top + 66.0f), solidBrush_.Get());
        }
        if (fontFallback_) {
            const wchar_t* t2 = L"按 Esc 或点击任意空白处返回";
            solidBrush_->SetColor(PaperTheme::InkMuted);
            rt_->DrawTextW(t2, static_cast<UINT32>(wcslen(t2)), fontFallback_.Get(), D2D1::RectF(ec.left, ec.top + 70.0f, ec.right, ec.top + 100.0f), solidBrush_.Get());
        }
    } else {
        // Clip cards below the header area
        rt_->SetTransform(D2D1::Matrix3x2F::Identity());
        rt_->PushAxisAlignedClip(D2D1::RectF(0.0f, kHeaderH, dipW_, dipH_), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        rt_->SetTransform(cardXform);

        for (size_t i = 0; i < cards_.size(); ++i) {
            const auto& c = cards_[i];
            if (c.cardRect.bottom < kHeaderH || c.cardRect.top > dipH_) continue;

            bool isHov = (static_cast<int>(i) == hoveredCard_);
            bool isSel = (static_cast<int>(i) == selectedIndex_);
            bool isCloseHov = isHov && hoveredClose_;
            bool emphasized = isHov || isSel;

            D2D1_ROUNDED_RECT cardRR = D2D1::RoundedRect(c.cardRect, kCardRadius, kCardRadius);

            // Soft elevation shadow
            D2D1_ROUNDED_RECT shadowRR = D2D1::RoundedRect(
                D2D1::RectF(c.cardRect.left + 2.0f, c.cardRect.top + (emphasized ? 10.0f : 6.0f),
                            c.cardRect.right + 2.0f, c.cardRect.bottom + (emphasized ? 12.0f : 8.0f)),
                kCardRadius, kCardRadius
            );
            solidBrush_->SetColor(HexColor(0x000000, emphasized ? 0.34f : 0.22f));
            rt_->FillRoundedRectangle(shadowRR, solidBrush_.Get());

            // Opaque cotton-paper card surface
            solidBrush_->SetColor(emphasized ? PaperTheme::PaperCardHover : PaperTheme::PaperCard);
            rt_->FillRoundedRectangle(cardRR, solidBrush_.Get());

            // Border highlight
            if (emphasized) {
                solidBrush_->SetColor(PaperTheme::AccentPen);
                rt_->DrawRoundedRectangle(cardRR, solidBrush_.Get(), 2.0f);
            } else if (c.win.isActive) {
                solidBrush_->SetColor(HexColor(0x2557D6, 0.55f));
                rt_->DrawRoundedRectangle(cardRR, solidBrush_.Get(), 1.5f);
            } else {
                solidBrush_->SetColor(PaperTheme::EdgeHairline);
                rt_->DrawRoundedRectangle(cardRR, solidBrush_.Get(), 1.0f);
            }

            // Header: icon
            float iconSize = 18.0f;
            float iconLeft = c.cardRect.left + kCardPad;
            float iconTop = c.cardRect.top + (kCardHeaderH - iconSize) * 0.5f + 2.0f;
            if (c.iconBitmap) {
                rt_->DrawBitmap(
                    c.iconBitmap.Get(),
                    D2D1::RectF(iconLeft, iconTop, iconLeft + iconSize, iconTop + iconSize),
                    1.0f,
                    D2D1_BITMAP_INTERPOLATION_MODE_LINEAR
                );
            } else {
                solidBrush_->SetColor(PaperTheme::TileAccentFor(c.win.title));
                rt_->FillRoundedRectangle(
                    D2D1::RoundedRect(D2D1::RectF(iconLeft, iconTop, iconLeft + iconSize, iconTop + iconSize), 4.0f, 4.0f),
                    solidBrush_.Get()
                );
            }

            // Header: window title
            if (fontCardTitle_) {
                D2D1_RECT_F titleRc = D2D1::RectF(
                    iconLeft + iconSize + 8.0f,
                    c.cardRect.top + 3.0f,
                    c.closeRect.left - 8.0f,
                    c.cardRect.top + kCardHeaderH + 1.0f
                );
                solidBrush_->SetColor(emphasized ? PaperTheme::InkPrimary : PaperTheme::InkSecondary);
                rt_->DrawTextW(
                    c.win.title.c_str(),
                    static_cast<UINT32>(c.win.title.size()),
                    fontCardTitle_.Get(),
                    titleRc,
                    solidBrush_.Get(),
                    D2D1_DRAW_TEXT_OPTIONS_CLIP
                );
            }

            // Header: close button
            if (isCloseHov) {
                solidBrush_->SetColor(HexColor(0xC93B3B, 0.16f));
                rt_->FillRoundedRectangle(D2D1::RoundedRect(c.closeRect, 6.0f, 6.0f), solidBrush_.Get());
            } else if (isHov) {
                solidBrush_->SetColor(PaperTheme::PaperHoverPill);
                rt_->FillRoundedRectangle(D2D1::RoundedRect(c.closeRect, 6.0f, 6.0f), solidBrush_.Get());
            }
            if (fontClose_) {
                solidBrush_->SetColor(isCloseHov ? PaperTheme::DangerInk : PaperTheme::InkMuted);
                rt_->DrawTextW(L"×", 1, fontClose_.Get(), c.closeRect, solidBrush_.Get());
            }

            // Recessed thumbnail slot (DWM composites live preview directly over this region)
            D2D1_ROUNDED_RECT frameRR = D2D1::RoundedRect(c.thumbFrameRect, kThumbRadius, kThumbRadius);
            solidBrush_->SetColor(PaperTheme::PaperSlot);
            rt_->FillRoundedRectangle(frameRR, solidBrush_.Get());
            solidBrush_->SetColor(PaperTheme::EdgeHairline);
            rt_->DrawRoundedRectangle(frameRR, solidBrush_.Get(), 1.0f);

            // Fallback when DWM thumbnail is unavailable
            if (!c.thumbValid) {
                float cx = (c.thumbFrameRect.left + c.thumbFrameRect.right) * 0.5f;
                float cy = (c.thumbFrameRect.top + c.thumbFrameRect.bottom) * 0.5f;
                if (c.iconBitmap) {
                    rt_->DrawBitmap(
                        c.iconBitmap.Get(),
                        D2D1::RectF(cx - 24.0f, cy - 34.0f, cx + 24.0f, cy + 14.0f),
                        0.92f,
                        D2D1_BITMAP_INTERPOLATION_MODE_LINEAR
                    );
                }
                if (fontFallback_) {
                    const wchar_t* msg = c.win.isMinimized ? L"已最小化 · 点击还原" : L"点击切换到此窗口";
                    solidBrush_->SetColor(PaperTheme::InkMuted);
                    rt_->DrawTextW(
                        msg,
                        static_cast<UINT32>(wcslen(msg)),
                        fontFallback_.Get(),
                        D2D1::RectF(c.thumbFrameRect.left + 8.0f, cy + 20.0f, c.thumbFrameRect.right - 8.0f, cy + 42.0f),
                        solidBrush_.Get()
                    );
                }
            }
        }

        rt_->SetTransform(D2D1::Matrix3x2F::Identity());
        rt_->PopAxisAlignedClip();
    }

    rt_->SetTransform(D2D1::Matrix3x2F::Identity());
    HRESULT hr = rt_->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        wallpaperBitmap_.Reset();
        wallpaperLoaded_ = false;
        solidBrush_.Reset();
        rt_.Reset();
        for (auto& c : cards_) c.iconBitmap.Reset();
    }
}

LRESULT CALLBACK TaskViewWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    TaskViewWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<TaskViewWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<TaskViewWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) return self->HandleMessage(msg, wParam, lParam);
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT TaskViewWindow::HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        BeginPaint(hwnd_, &ps);
        Render();
        EndPaint(hwnd_, &ps);
        return 0;
    }

    case WM_ERASEBKGND:
        return 1;

    case WM_TIMER:
        if (wParam == kAnimTimerId) {
            StepAnimation();
            return 0;
        }
        break;

    case WM_ACTIVATE:
        if (LOWORD(wParam) == WA_INACTIVE && visible_ && animMode_ != AnimMode::Closing) {
            Close();
        }
        return 0;

    case WM_SETTINGCHANGE:
        if (wParam == SPI_SETDESKWALLPAPER) {
            wallpaperLoaded_ = false;
            wallpaperBitmap_.Reset();
            if (visible_) {
                LoadWallpaper();
                Render();
            }
        }
        return 0;

    case WM_KEYDOWN:
        if (!IsVisible()) return 0;
        switch (wParam) {
        case VK_ESCAPE:
            Close();
            return 0;
        case VK_RETURN:
            if (!cards_.empty() && selectedIndex_ >= 0 && selectedIndex_ < static_cast<int>(cards_.size())) {
                ActivateCardAt(static_cast<size_t>(selectedIndex_));
            } else {
                Close();
            }
            return 0;
        case VK_DELETE:
            if (!cards_.empty() && selectedIndex_ >= 0 && selectedIndex_ < static_cast<int>(cards_.size())) {
                CloseCardAt(static_cast<size_t>(selectedIndex_));
            }
            return 0;
        case VK_LEFT:
            if (!cards_.empty()) {
                selectedIndex_ = (selectedIndex_ + static_cast<int>(cards_.size()) - 1) % static_cast<int>(cards_.size());
                EnsureSelectedVisible();
                Render();
            }
            return 0;
        case VK_RIGHT:
            if (!cards_.empty()) {
                selectedIndex_ = (selectedIndex_ + 1) % static_cast<int>(cards_.size());
                EnsureSelectedVisible();
                Render();
            }
            return 0;
        case VK_UP:
            if (!cards_.empty() && selectedIndex_ - cols_ >= 0) {
                selectedIndex_ -= cols_;
                EnsureSelectedVisible();
                Render();
            }
            return 0;
        case VK_DOWN:
            if (!cards_.empty() && selectedIndex_ + cols_ < static_cast<int>(cards_.size())) {
                selectedIndex_ += cols_;
                EnsureSelectedVisible();
                Render();
            }
            return 0;
        default:
            break;
        }
        return 0;

    case WM_MOUSEWHEEL:
        if (visible_ && maxScrollY_ > 0.0f) {
            int delta = GET_WHEEL_DELTA_WPARAM(wParam);
            scrollY_ = std::clamp(scrollY_ - (static_cast<float>(delta) / 120.0f) * 84.0f, 0.0f, maxScrollY_);
            LayoutCards();
            UpdateThumbnailRects();
            Render();
        }
        return 0;

    case WM_MOUSEMOVE: {
        if (!trackingMouse_) {
            TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd_, 0 };
            TrackMouseEvent(&tme);
            trackingMouse_ = true;
        }
        float invScale = 96.0f / dpi_;
        float dx = GET_X_LPARAM(lParam) * invScale;
        float dy = GET_Y_LPARAM(lParam) * invScale;

        int hit = HitTestCard(dx, dy);
        bool hitClose = (hit >= 0) && HitTestClose(static_cast<size_t>(hit), dx, dy);
        if (hit != hoveredCard_ || hitClose != hoveredClose_) {
            hoveredCard_ = hit;
            hoveredClose_ = hitClose;
            if (hit >= 0) selectedIndex_ = hit;
            Render();
        }
        return 0;
    }

    case WM_MOUSELEAVE:
        trackingMouse_ = false;
        if (hoveredCard_ != -1 || hoveredClose_) {
            hoveredCard_ = -1;
            hoveredClose_ = false;
            Render();
        }
        return 0;

    case WM_LBUTTONUP: {
        if (!IsVisible()) return 0;
        float invScale = 96.0f / dpi_;
        float dx = GET_X_LPARAM(lParam) * invScale;
        float dy = GET_Y_LPARAM(lParam) * invScale;
        int hit = HitTestCard(dx, dy);
        if (hit >= 0 && hit < static_cast<int>(cards_.size())) {
            if (HitTestClose(static_cast<size_t>(hit), dx, dy)) {
                CloseCardAt(static_cast<size_t>(hit));
            } else {
                ActivateCardAt(static_cast<size_t>(hit));
            }
        } else {
            Close();
        }
        return 0;
    }

    case WM_MBUTTONUP: {
        if (!IsVisible()) return 0;
        float invScale = 96.0f / dpi_;
        float dx = GET_X_LPARAM(lParam) * invScale;
        float dy = GET_Y_LPARAM(lParam) * invScale;
        int hit = HitTestCard(dx, dy);
        if (hit >= 0 && hit < static_cast<int>(cards_.size())) {
            CloseCardAt(static_cast<size_t>(hit));
        }
        return 0;
    }

    default:
        break;
    }
    return DefWindowProcW(hwnd_, msg, wParam, lParam);
}

} // namespace PaperShell
