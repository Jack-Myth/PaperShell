#include "ui/DockPreviewWindow.h"
#include "render/PaperTheme.h"

#include <windowsx.h>

#include <algorithm>
#include <cmath>

namespace PaperShell {

namespace {

constexpr wchar_t kPreviewClass[] = L"PaperShellDockPreview";
constexpr float kOuterPadDip = 10.0f;
constexpr float kCardGapDip = 10.0f;
constexpr float kCardDefaultW = 248.0f;
constexpr float kCardH = 180.0f;
constexpr float kHeaderH = 30.0f;
constexpr float kCardPad = 8.0f;
constexpr float kCloseBtnSize = 22.0f;
constexpr float kCardRadius = 10.0f;
constexpr float kThumbRadius = 6.0f;

// Win11 DWM attributes (compatible across older/newer Windows SDKs)
constexpr DWORD kDwmwaWindowCornerPreference = 33;
constexpr DWORD kDwmwaBorderColor = 34;
constexpr DWORD kDwmwcpRound = 2;

bool PointInRectF(const D2D1_RECT_F& r, float x, float y) {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

} // namespace

bool DockPreviewWindow::Initialize(HINSTANCE hInst, const D2DContext& d2d, const ShellSettings& settings) {
    Shutdown();
    d2d_ = &d2d;
    settings_ = settings;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &DockPreviewWindow::WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kPreviewClass;
    RegisterClassExW(&wc);

    hwnd_ = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        kPreviewClass,
        L"PaperShell Dock Preview",
        WS_POPUP,
        0, 0, 268, 200,
        nullptr, nullptr, hInst, this
    );
    if (!hwnd_) return false;

    // Enable crisp Windows 11 DWM rounded corners + warm hairline border + native drop shadow
    DWORD cornerPref = kDwmwcpRound;
    DwmSetWindowAttribute(hwnd_, kDwmwaWindowCornerPreference, &cornerPref, sizeof(cornerPref));
    COLORREF borderCol = RGB(0xD3, 0xCE, 0xC2);
    DwmSetWindowAttribute(hwnd_, kDwmwaBorderColor, &borderCol, sizeof(borderCol));

    dpi_ = static_cast<float>(GetDpiForWindow(hwnd_));

    d2d_->CreateTextFormat(12.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, fontTitle_, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    if (fontTitle_) {
        fontTitle_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        DWRITE_TRIMMING trim{ DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
        ComPtr<IDWriteInlineObject> ellipsis;
        if (SUCCEEDED(d2d_->GetDWriteFactory()->CreateEllipsisTrimmingSign(fontTitle_.Get(), &ellipsis))) {
            fontTitle_->SetTrimming(&trim, ellipsis.Get());
        }
    }
    d2d_->CreateTextFormat(11.5f, DWRITE_FONT_WEIGHT_NORMAL, fontFallback_, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    d2d_->CreateTextFormat(12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, fontClose_, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    return true;
}

void DockPreviewWindow::Shutdown() {
    UnregisterAllThumbnails();
    cards_.clear();
    solidBrush_.Reset();
    rt_.Reset();
    fontTitle_.Reset();
    fontFallback_.Reset();
    fontClose_.Reset();
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    visible_ = false;
    hoveredCard_ = -1;
    hoveredClose_ = false;
}

void DockPreviewWindow::ApplySettings(const ShellSettings& settings, bool /*rebuildTextures*/) {
    settings_ = settings;
    if (visible_ && hwnd_) {
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

bool DockPreviewWindow::EnsureRenderTarget() {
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
    return true;
}

void DockPreviewWindow::UnregisterAllThumbnails() {
    for (auto& c : cards_) {
        if (c.thumb) {
            DwmUnregisterThumbnail(c.thumb);
            c.thumb = nullptr;
        }
        c.thumbValid = false;
    }
}

void DockPreviewWindow::ShowForWindows(const std::vector<PreviewItem>& items, int anchorCenterX, int anchorBottomY) {
    if (!hwnd_ || items.empty()) {
        Hide();
        return;
    }

    UnregisterAllThumbnails();
    cards_.clear();
    hoveredCard_ = -1;
    hoveredClose_ = false;

    constexpr size_t kMaxCards = 6;
    size_t count = std::min(items.size(), kMaxCards);
    cards_.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        if (!items[i].hwnd || !IsWindow(items[i].hwnd)) continue;
        CardState cs;
        cs.item = items[i];
        cards_.push_back(std::move(cs));
    }
    if (cards_.empty()) {
        Hide();
        return;
    }

    anchorX_ = anchorCenterX;
    anchorBottomY_ = anchorBottomY;

    POINT anchorPt{ anchorCenterX, anchorBottomY };
    HMONITOR mon = MonitorFromPoint(anchorPt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);

    dpi_ = static_cast<float>(GetDpiForWindow(hwnd_));
    float scale = dpi_ / 96.0f;
    float monDipW = (mi.rcWork.right - mi.rcWork.left) / scale;
    float maxTrayDipW = std::max(280.0f, monDipW - 36.0f);

    size_t n = cards_.size();
    float desiredDipW = kOuterPadDip * 2.0f + n * kCardDefaultW + (n > 1 ? (n - 1) * kCardGapDip : 0.0f);
    dipW_ = std::min(desiredDipW, maxTrayDipW);
    dipH_ = kOuterPadDip * 2.0f + kCardH;

    int pxW = static_cast<int>(std::lround(dipW_ * scale));
    int pxH = static_cast<int>(std::lround(dipH_ * scale));

    int left = anchorCenterX - pxW / 2;
    int top = anchorBottomY - pxH;
    int minLeft = mi.rcMonitor.left + static_cast<int>(std::lround(12.0f * scale));
    int maxLeft = mi.rcMonitor.right - pxW - static_cast<int>(std::lround(12.0f * scale));
    left = std::clamp(left, minLeft, std::max(minLeft, maxLeft));
    if (top < mi.rcWork.top + 8) {
        top = mi.rcWork.top + 8;
    }

    LayoutCards(dipW_, dipH_);

    SetWindowPos(hwnd_, HWND_TOPMOST, left, top, pxW, pxH, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    visible_ = true;

    if (EnsureRenderTarget()) {
        rt_->SetDpi(dpi_, dpi_);
        rt_->Resize(D2D1::SizeU(static_cast<UINT32>(std::max(1, pxW)), static_cast<UINT32>(std::max(1, pxH))));

        // Upload icons to our HwndRenderTarget
        for (auto& c : cards_) {
            if (c.item.icon && c.item.icon->IsValid()) {
                D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(
                    D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)
                );
                rt_->CreateBitmap(
                    D2D1::SizeU(c.item.icon->width, c.item.icon->height),
                    c.item.icon->bgra.data(),
                    c.item.icon->width * 4,
                    bp,
                    &c.iconBitmap
                );
            }
        }
    }

    RebuildThumbnails();
    Render();
    ValidateRect(hwnd_, nullptr);
}

void DockPreviewWindow::Hide() {
    UnregisterAllThumbnails();
    cards_.clear();
    hoveredCard_ = -1;
    hoveredClose_ = false;
    trackingMouse_ = false;
    if (visible_ && hwnd_) {
        ShowWindow(hwnd_, SW_HIDE);
    }
    visible_ = false;
    // Release render target swapchain while hidden to save VRAM
    solidBrush_.Reset();
    rt_.Reset();
}

bool DockPreviewWindow::IsCursorInsideOrBridge(const RECT& dockCardScreenRect) const {
    if (!visible_ || !hwnd_) return false;

    POINT cursor{};
    if (!GetCursorPos(&cursor)) return false;

    RECT pr{};
    if (!GetWindowRect(hwnd_, &pr)) return false;

    // Inside preview window itself (with 4px tolerance)
    RECT expandedPr = { pr.left - 4, pr.top - 4, pr.right + 4, pr.bottom + 4 };
    if (PtInRect(&expandedPr, cursor)) return true;

    // Small vertical bridge corridor between preview bottom and dock card top
    int bridgeLeft = std::min(pr.left, dockCardScreenRect.left);
    int bridgeRight = std::max(pr.right, dockCardScreenRect.right);
    if (cursor.x >= bridgeLeft && cursor.x <= bridgeRight &&
        cursor.y >= pr.bottom - 2 && cursor.y <= dockCardScreenRect.top + 8) {
        return true;
    }

    return false;
}

bool DockPreviewWindow::ContainsWindow(HWND targetHwnd) const {
    if (!visible_ || !targetHwnd) return false;
    for (const auto& c : cards_) {
        if (c.item.hwnd == targetHwnd) return true;
    }
    return false;
}

void DockPreviewWindow::PruneInvalidWindows() {
    if (!visible_) return;
    bool anyRemoved = false;
    for (auto it = cards_.begin(); it != cards_.end(); ) {
        if (!it->item.hwnd || !IsWindow(it->item.hwnd)) {
            if (it->thumb) DwmUnregisterThumbnail(it->thumb);
            it = cards_.erase(it);
            anyRemoved = true;
        } else {
            ++it;
        }
    }
    if (cards_.empty()) {
        Hide();
    } else if (anyRemoved) {
        std::vector<PreviewItem> remaining;
        remaining.reserve(cards_.size());
        for (const auto& c : cards_) remaining.push_back(c.item);
        ShowForWindows(remaining, anchorX_, anchorBottomY_);
    }
}

void DockPreviewWindow::LayoutCards(float dipW, float dipH) {
    size_t n = cards_.size();
    if (n == 0) return;

    float availW = dipW - kOuterPadDip * 2.0f - (n > 1 ? (n - 1) * kCardGapDip : 0.0f);
    float cardW = availW / static_cast<float>(n);
    float cardTop = kOuterPadDip;
    float cardBottom = dipH - kOuterPadDip;

    for (size_t i = 0; i < n; ++i) {
        float left = kOuterPadDip + static_cast<float>(i) * (cardW + kCardGapDip);
        float right = left + cardW;
        cards_[i].cardRect = D2D1::RectF(left, cardTop, right, cardBottom);
        cards_[i].closeRect = D2D1::RectF(
            right - kCardPad - kCloseBtnSize,
            cardTop + (kHeaderH - kCloseBtnSize) * 0.5f + 2.0f,
            right - kCardPad,
            cardTop + (kHeaderH + kCloseBtnSize) * 0.5f + 2.0f
        );
        cards_[i].thumbFrameRect = D2D1::RectF(
            left + kCardPad,
            cardTop + kHeaderH + 2.0f,
            right - kCardPad,
            cardBottom - kCardPad
        );
    }
}

void DockPreviewWindow::RebuildThumbnails() {
    if (!hwnd_) return;
    for (auto& c : cards_) {
        c.thumb = nullptr;
        c.thumbValid = false;
        if (!c.item.hwnd || !IsWindow(c.item.hwnd)) continue;

        HTHUMBNAIL hThumb = nullptr;
        if (SUCCEEDED(DwmRegisterThumbnail(hwnd_, c.item.hwnd, &hThumb)) && hThumb) {
            c.thumb = hThumb;
        }
    }
    UpdateThumbnailRects();
}

void DockPreviewWindow::UpdateThumbnailRects() {
    float scale = dpi_ / 96.0f;

    for (auto& c : cards_) {
        if (!c.thumb) continue;

        SIZE srcSize{};
        if (FAILED(DwmQueryThumbnailSourceSize(c.thumb, &srcSize)) || srcSize.cx <= 0 || srcSize.cy <= 0) {
            c.thumbValid = false;
            continue;
        }

        // Inset 2 DIP inside the recessed frame so the cardstock hairline border stays crisp
        float fLeft = (c.thumbFrameRect.left + 2.0f) * scale;
        float fTop = (c.thumbFrameRect.top + 2.0f) * scale;
        float fRight = (c.thumbFrameRect.right - 2.0f) * scale;
        float fBottom = (c.thumbFrameRect.bottom - 2.0f) * scale;
        float availW = std::max(1.0f, fRight - fLeft);
        float availH = std::max(1.0f, fBottom - fTop);

        float ratio = std::min(availW / static_cast<float>(srcSize.cx), availH / static_cast<float>(srcSize.cy));
        // Don't upscale tiny windows wildly beyond 1.25x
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
        props.opacity = 255;
        props.fVisible = TRUE;
        props.fSourceClientAreaOnly = FALSE;

        c.thumbValid = SUCCEEDED(DwmUpdateThumbnailProperties(c.thumb, &props));
    }
}

int DockPreviewWindow::HitTestCard(float dipX, float dipY) const {
    for (size_t i = 0; i < cards_.size(); ++i) {
        if (PointInRectF(cards_[i].cardRect, dipX, dipY)) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

bool DockPreviewWindow::HitTestClose(size_t cardIdx, float dipX, float dipY) const {
    if (cardIdx >= cards_.size()) return false;
    return PointInRectF(cards_[cardIdx].closeRect, dipX, dipY);
}

void DockPreviewWindow::Render() {
    if (!EnsureRenderTarget() || !solidBrush_) return;

    rt_->BeginDraw();
    rt_->Clear(PaperTheme::PaperTopBar);

    D2D1_SIZE_F sz = rt_->GetSize();

    // Subtle cotton-paper outer border highlight
    solidBrush_->SetColor(PaperTheme::EdgeInnerLight);
    rt_->DrawRectangle(D2D1::RectF(1.0f, 1.0f, sz.width - 1.0f, sz.height - 1.0f), solidBrush_.Get(), 1.0f);

    for (size_t i = 0; i < cards_.size(); ++i) {
        const auto& c = cards_[i];
        bool isHov = (static_cast<int>(i) == hoveredCard_);
        bool isCloseHov = isHov && hoveredClose_;

        D2D1_ROUNDED_RECT cardRR = D2D1::RoundedRect(c.cardRect, kCardRadius, kCardRadius);

        // Cardstock fill
        solidBrush_->SetColor(isHov ? PaperTheme::PaperCardHover : PaperTheme::PaperCard);
        rt_->FillRoundedRectangle(cardRR, solidBrush_.Get());

        // Crisp hairline or cobalt hover border
        if (isHov) {
            solidBrush_->SetColor(PaperTheme::AccentPen);
            rt_->DrawRoundedRectangle(cardRR, solidBrush_.Get(), 1.5f);
        } else if (c.item.isActive) {
            solidBrush_->SetColor(HexColor(0x2557D6, 0.55f));
            rt_->DrawRoundedRectangle(cardRR, solidBrush_.Get(), 1.25f);
        } else {
            solidBrush_->SetColor(PaperTheme::EdgeHairline);
            rt_->DrawRoundedRectangle(cardRR, solidBrush_.Get(), 1.0f);
        }

        // Header: app icon
        float iconTop = c.cardRect.top + (kHeaderH - 16.0f) * 0.5f + 2.0f;
        float iconLeft = c.cardRect.left + kCardPad;
        if (c.iconBitmap) {
            rt_->DrawBitmap(
                c.iconBitmap.Get(),
                D2D1::RectF(iconLeft, iconTop, iconLeft + 16.0f, iconTop + 16.0f),
                1.0f,
                D2D1_BITMAP_INTERPOLATION_MODE_LINEAR
            );
        } else {
            solidBrush_->SetColor(PaperTheme::TileAccentFor(c.item.title));
            rt_->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(iconLeft, iconTop, iconLeft + 16.0f, iconTop + 16.0f), 4.0f, 4.0f),
                solidBrush_.Get()
            );
        }

        // Header: window title
        if (fontTitle_) {
            D2D1_RECT_F titleRc = D2D1::RectF(
                iconLeft + 22.0f,
                c.cardRect.top + 3.0f,
                c.closeRect.left - 6.0f,
                c.cardRect.top + kHeaderH + 1.0f
            );
            solidBrush_->SetColor(isHov ? PaperTheme::InkPrimary : PaperTheme::InkSecondary);
            rt_->DrawTextW(
                c.item.title.c_str(),
                static_cast<UINT32>(c.item.title.size()),
                fontTitle_.Get(),
                titleRc,
                solidBrush_.Get(),
                D2D1_DRAW_TEXT_OPTIONS_CLIP
            );
        }

        // Header: close button
        if (isCloseHov) {
            solidBrush_->SetColor(HexColor(0xC93B3B, 0.14f));
            rt_->FillRoundedRectangle(D2D1::RoundedRect(c.closeRect, 6.0f, 6.0f), solidBrush_.Get());
        } else if (isHov) {
            solidBrush_->SetColor(PaperTheme::PaperHoverPill);
            rt_->FillRoundedRectangle(D2D1::RoundedRect(c.closeRect, 6.0f, 6.0f), solidBrush_.Get());
        }
        if (fontClose_) {
            solidBrush_->SetColor(isCloseHov ? PaperTheme::DangerInk : PaperTheme::InkMuted);
            rt_->DrawTextW(L"×", 1, fontClose_.Get(), c.closeRect, solidBrush_.Get());
        }

        // Recessed thumbnail frame (DWM live thumbnail composites directly over this area)
        D2D1_ROUNDED_RECT frameRR = D2D1::RoundedRect(c.thumbFrameRect, kThumbRadius, kThumbRadius);
        solidBrush_->SetColor(PaperTheme::PaperSlot);
        rt_->FillRoundedRectangle(frameRR, solidBrush_.Get());
        solidBrush_->SetColor(PaperTheme::EdgeHairline);
        rt_->DrawRoundedRectangle(frameRR, solidBrush_.Get(), 1.0f);

        // Fallback if DWM thumbnail unavailable
        if (!c.thumbValid) {
            float cx = (c.thumbFrameRect.left + c.thumbFrameRect.right) * 0.5f;
            float cy = (c.thumbFrameRect.top + c.thumbFrameRect.bottom) * 0.5f;
            if (c.iconBitmap) {
                rt_->DrawBitmap(
                    c.iconBitmap.Get(),
                    D2D1::RectF(cx - 20.0f, cy - 28.0f, cx + 20.0f, cy + 12.0f),
                    0.9f,
                    D2D1_BITMAP_INTERPOLATION_MODE_LINEAR
                );
            }
            if (fontFallback_) {
                const wchar_t* msg = c.item.isMinimized ? L"已最小化 · 点击还原" : L"点击切换到此窗口";
                solidBrush_->SetColor(PaperTheme::InkMuted);
                rt_->DrawTextW(
                    msg,
                    static_cast<UINT32>(wcslen(msg)),
                    fontFallback_.Get(),
                    D2D1::RectF(c.thumbFrameRect.left + 8.0f, cy + 16.0f, c.thumbFrameRect.right - 8.0f, cy + 36.0f),
                    solidBrush_.Get()
                );
            }
        }
    }

    HRESULT hr = rt_->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        solidBrush_.Reset();
        rt_.Reset();
        for (auto& c : cards_) c.iconBitmap.Reset();
    }
}

LRESULT CALLBACK DockPreviewWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    DockPreviewWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<DockPreviewWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<DockPreviewWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) return self->HandleMessage(msg, wParam, lParam);
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT DockPreviewWindow::HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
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

    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;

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
        if (onMouseLeft) {
            onMouseLeft();
        }
        return 0;

    case WM_LBUTTONUP: {
        float invScale = 96.0f / dpi_;
        float dx = GET_X_LPARAM(lParam) * invScale;
        float dy = GET_Y_LPARAM(lParam) * invScale;
        int hit = HitTestCard(dx, dy);
        if (hit >= 0 && hit < static_cast<int>(cards_.size())) {
            HWND target = cards_[hit].item.hwnd;
            if (HitTestClose(static_cast<size_t>(hit), dx, dy)) {
                if (onCloseWindow) onCloseWindow(target);
                // Remove card optimistically for instant visual feedback
                if (cards_[hit].thumb) DwmUnregisterThumbnail(cards_[hit].thumb);
                cards_.erase(cards_.begin() + hit);
                if (cards_.empty()) {
                    Hide();
                } else {
                    std::vector<PreviewItem> remaining;
                    remaining.reserve(cards_.size());
                    for (const auto& c : cards_) remaining.push_back(c.item);
                    ShowForWindows(remaining, anchorX_, anchorBottomY_);
                }
            } else {
                Hide();
                if (onActivateWindow) onActivateWindow(target);
            }
        }
        return 0;
    }

    case WM_MBUTTONUP: {
        // Middle-click on preview card closes the window quickly
        float invScale = 96.0f / dpi_;
        float dx = GET_X_LPARAM(lParam) * invScale;
        float dy = GET_Y_LPARAM(lParam) * invScale;
        int hit = HitTestCard(dx, dy);
        if (hit >= 0 && hit < static_cast<int>(cards_.size())) {
            HWND target = cards_[hit].item.hwnd;
            if (onCloseWindow) onCloseWindow(target);
            if (cards_[hit].thumb) DwmUnregisterThumbnail(cards_[hit].thumb);
            cards_.erase(cards_.begin() + hit);
            if (cards_.empty()) {
                Hide();
            } else {
                std::vector<PreviewItem> remaining;
                remaining.reserve(cards_.size());
                for (const auto& c : cards_) remaining.push_back(c.item);
                ShowForWindows(remaining, anchorX_, anchorBottomY_);
            }
        }
        return 0;
    }

    default:
        break;
    }
    return DefWindowProcW(hwnd_, msg, wParam, lParam);
}

} // namespace PaperShell
