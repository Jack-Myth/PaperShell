#include "ui/TrayFlyoutWindow.h"
#include "render/PaperTheme.h"

#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace PaperShell {

namespace {

constexpr wchar_t kTooltipClass[] = L"PaperShellTooltip";
constexpr wchar_t kFlyoutClass[]  = L"PaperShellTrayFlyout";
constexpr float kShadowPad = 8.0f;

} // namespace

// ============================================================================
// PaperTooltipWindow
// ============================================================================

bool PaperTooltipWindow::Initialize(HINSTANCE hInst, const D2DContext& d2d, const ShellSettings& settings) {
    Shutdown();
    d2d_ = &d2d;
    settings_ = settings;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &PaperTooltipWindow::WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kTooltipClass;
    RegisterClassExW(&wc);

    hwnd_ = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT | WS_EX_NOREDIRECTIONBITMAP,
        kTooltipClass, L"", WS_POPUP,
        0, 0, 120, 32,
        nullptr, nullptr, hInst, this
    );
    if (!hwnd_) return false;

    UINT dpi = GetDpiForWindow(hwnd_);
    if (!surface_.Initialize(*d2d_, hwnd_, 120, 32, static_cast<float>(dpi))) return false;
    surface_.GetContext()->CreateSolidColorBrush(PaperTheme::InkPrimary, &solidBrush_);

    float strength = static_cast<float>(settings_.textureStrengthPct) / 100.0f;
    d2d_->GetTextures().CreateTintedPaperBrush(surface_.GetContext(), PaperTheme::PaperCard, paperBrush_, strength);
    d2d_->CreateTextFormat(12.0f, DWRITE_FONT_WEIGHT_NORMAL, font_, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    if (font_) {
        font_->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    }
    return true;
}

void PaperTooltipWindow::Shutdown() {
    visible_ = false;
    paperBrush_.Reset();
    solidBrush_.Reset();
    font_.Reset();
    surface_.Shutdown();
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
}

void PaperTooltipWindow::ApplySettings(const ShellSettings& settings, bool rebuildTextures) {
    settings_ = settings;
    if (rebuildTextures && d2d_ && surface_.GetContext()) {
        float strength = static_cast<float>(settings_.textureStrengthPct) / 100.0f;
        d2d_->GetTextures().CreateTintedPaperBrush(surface_.GetContext(), PaperTheme::PaperCard, paperBrush_, strength);
    }
    if (visible_) Render();
}

void PaperTooltipWindow::Show(const std::wstring& text, int anchorCenterX, int anchorTopY) {
    if (!hwnd_ || !d2d_ || !font_ || text.empty()) {
        Hide();
        return;
    }
    text_ = text;

    ComPtr<IDWriteTextLayout> layout;
    d2d_->GetDWriteFactory()->CreateTextLayout(
        text_.c_str(), static_cast<UINT32>(text_.size()),
        font_.Get(), 300.0f, 120.0f, &layout
    );
    DWRITE_TEXT_METRICS tm{};
    if (layout) layout->GetMetrics(&tm);

    float cardW = std::clamp(std::ceil(tm.widthIncludingTrailingWhitespace) + 22.0f, 52.0f, 324.0f);
    float cardH = std::clamp(std::ceil(tm.height) + 14.0f, 28.0f, 128.0f);
    float totalW = cardW + kShadowPad * 2.0f;
    float totalH = cardH + kShadowPad * 2.0f;

    UINT dpi = GetDpiForWindow(hwnd_);
    float scale = dpi / 96.0f;
    int pxW = std::max(1, static_cast<int>(std::lround(totalW * scale)));
    int pxH = std::max(1, static_cast<int>(std::lround(totalH * scale)));

    POINT pt{ anchorCenterX, anchorTopY };
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);

    int x = anchorCenterX - pxW / 2;
    int y = anchorTopY;
    x = std::clamp<int>(x, mi.rcMonitor.left + 4, std::max<int>(mi.rcMonitor.left + 4, mi.rcMonitor.right - pxW - 4));
    if (y + pxH > mi.rcMonitor.bottom - 4) {
        y = std::max<int>(mi.rcMonitor.top + 4, anchorTopY - pxH - 8);
    }

    SetWindowPos(hwnd_, HWND_TOPMOST, x, y, pxW, pxH, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    surface_.Resize(static_cast<UINT>(pxW), static_cast<UINT>(pxH), static_cast<float>(dpi));
    visible_ = true;
    Render();
}

void PaperTooltipWindow::Hide() {
    if (!visible_) return;
    visible_ = false;
    if (hwnd_) ShowWindow(hwnd_, SW_HIDE);
}

void PaperTooltipWindow::Render() {
    ID2D1DeviceContext* ctx = surface_.BeginDraw();
    if (!ctx || !solidBrush_) return;

    float w = surface_.DipWidth();
    float h = surface_.DipHeight();
    D2D1_RECT_F card = D2D1::RectF(kShadowPad, kShadowPad - 2.0f, w - kShadowPad, h - kShadowPad - 2.0f);
    D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(card, 7.0f, 7.0f);

    D2DContext::DrawFastPaperShadow(ctx, solidBrush_.Get(), card, 7.0f, 5.0f, 0.95f);
    if (paperBrush_) {
        ctx->FillRoundedRectangle(rr, paperBrush_.Get());
    } else {
        solidBrush_->SetColor(PaperTheme::PaperCard);
        ctx->FillRoundedRectangle(rr, solidBrush_.Get());
    }
    solidBrush_->SetColor(PaperTheme::EdgeStrong);
    ctx->DrawRoundedRectangle(rr, solidBrush_.Get(), 1.0f);

    if (font_) {
        solidBrush_->SetColor(PaperTheme::InkPrimary);
        D2D1_RECT_F tr = D2D1::RectF(card.left + 10.0f, card.top + 5.0f, card.right - 10.0f, card.bottom - 5.0f);
        ctx->DrawTextW(text_.c_str(), static_cast<UINT32>(text_.size()), font_.Get(), tr, solidBrush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }

    surface_.EndDraw();
}

LRESULT CALLBACK PaperTooltipWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_ERASEBKGND) return 1;
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// ============================================================================
// TrayFlyoutWindow
// ============================================================================

bool TrayFlyoutWindow::Initialize(
    HINSTANCE hInst,
    const D2DContext& d2d,
    TrayService& tray,
    SystemStatusService& sysStatus,
    const ShellSettings& settings
) {
    Shutdown();
    d2d_ = &d2d;
    tray_ = &tray;
    sysStatus_ = &sysStatus;
    settings_ = settings;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = &TrayFlyoutWindow::WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kFlyoutClass;
    RegisterClassExW(&wc);

    hwnd_ = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP,
        kFlyoutClass,
        L"PaperShell Tray Flyout",
        WS_POPUP,
        0, 0, 260, 160,
        nullptr, nullptr, hInst, this
    );
    if (!hwnd_) return false;

    UINT dpi = GetDpiForWindow(hwnd_);
    if (!surface_.Initialize(*d2d_, hwnd_, 260, 160, static_cast<float>(dpi))) return false;
    surface_.GetContext()->CreateSolidColorBrush(PaperTheme::InkPrimary, &solidBrush_);

    float strength = static_cast<float>(settings_.textureStrengthPct) / 100.0f;
    d2d_->GetTextures().CreateTintedPaperBrush(surface_.GetContext(), PaperTheme::PaperCard, paperBrush_, strength);

    d2d_->CreateTextFormat(12.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, fontTitle_, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    d2d_->CreateTextFormat(12.0f, DWRITE_FONT_WEIGHT_NORMAL, fontBody_, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    d2d_->CreateTextFormat(11.0f, DWRITE_FONT_WEIGHT_MEDIUM, fontSmall_, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    d2d_->CreateTextFormat(18.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, fontNum_, DWRITE_TEXT_ALIGNMENT_TRAILING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    auto setNoWrapEllipsis = [&](IDWriteTextFormat* fmt) {
        if (!fmt) return;
        fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        DWRITE_TRIMMING trim{};
        trim.granularity = DWRITE_TRIMMING_GRANULARITY_CHARACTER;
        ComPtr<IDWriteInlineObject> ell;
        d2d_->GetDWriteFactory()->CreateEllipsisTrimmingSign(fmt, &ell);
        fmt->SetTrimming(&trim, ell.Get());
    };
    setNoWrapEllipsis(fontTitle_.Get());
    setNoWrapEllipsis(fontBody_.Get());
    return true;
}

void TrayFlyoutWindow::Shutdown() {
    Hide();
    drawerItems_.clear();
    paperBrush_.Reset();
    solidBrush_.Reset();
    fontTitle_.Reset();
    fontBody_.Reset();
    fontSmall_.Reset();
    fontNum_.Reset();
    surface_.Shutdown();
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
}

void TrayFlyoutWindow::ApplySettings(const ShellSettings& settings, bool rebuildTextures) {
    settings_ = settings;
    if (rebuildTextures && d2d_ && surface_.GetContext()) {
        float strength = static_cast<float>(settings_.textureStrengthPct) / 100.0f;
        d2d_->GetTextures().CreateTintedPaperBrush(surface_.GetContext(), PaperTheme::PaperCard, paperBrush_, strength);
    }
    if (visible_) Render();
}

void TrayFlyoutWindow::ResizeAndPlace(int anchorCenterX, int anchorTopY, float dipW, float dipH) {
    UINT dpi = GetDpiForWindow(hwnd_);
    float scale = dpi / 96.0f;
    float totalW = dipW + kShadowPad * 2.0f;
    float totalH = dipH + kShadowPad * 2.0f;
    int pxW = std::max(1, static_cast<int>(std::lround(totalW * scale)));
    int pxH = std::max(1, static_cast<int>(std::lround(totalH * scale)));

    POINT pt{ anchorCenterX, anchorTopY };
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);

    int x = anchorCenterX - pxW / 2;
    int y = anchorTopY;
    x = std::clamp<int>(x, mi.rcMonitor.left + 6, std::max<int>(mi.rcMonitor.left + 6, mi.rcMonitor.right - pxW - 6));
    y = std::clamp<int>(y, mi.rcMonitor.top + 4, std::max<int>(mi.rcMonitor.top + 4, mi.rcMonitor.bottom - pxH - 6));

    SetWindowPos(hwnd_, HWND_TOPMOST, x, y, pxW, pxH, SWP_SHOWWINDOW);
    surface_.Resize(static_cast<UINT>(pxW), static_cast<UINT>(pxH), static_cast<float>(dpi));
}

void TrayFlyoutWindow::RebuildOverflowLayout() {
    drawerItems_.clear();
    if (!tray_ || !surface_.GetContext()) return;

    const auto& icons = tray_->GetIcons();

    // First collect overflow icons; if managing pins (or if no overflow icons exist), show all icons so user can organize easily!
    bool hasOverflowOnly = false;
    for (size_t i = 0; i < icons.size(); ++i) {
        if (!icons[i].hidden && !tray_->IsShownOnTopBar(i)) {
            hasOverflowOnly = true;
            break;
        }
    }

    bool showAll = managePins_ || !hasOverflowOnly;
    for (size_t i = 0; i < icons.size(); ++i) {
        if (icons[i].hidden) continue;
        bool onBar = tray_->IsShownOnTopBar(i);
        if (!showAll && onBar) continue;

        DrawerItem item;
        item.serviceIndex = i;
        item.shownOnBar = onBar;
        item.tooltip = icons[i].tooltip;
        if (icons[i].icon.IsValid()) {
            IconConverter::PixelsToD2DBitmap(surface_.GetContext(), icons[i].icon, item.bitmap);
        }
        drawerItems_.push_back(std::move(item));
    }

    constexpr int cols = 5;
    constexpr float cellW = 42.0f;
    constexpr float cellH = 42.0f;
    constexpr float gap = 6.0f;
    constexpr float padX = 14.0f;
    constexpr float topHeaderH = 38.0f;
    constexpr float bottomTipH = 30.0f;

    int count = static_cast<int>(drawerItems_.size());
    int rows = std::max(1, (count + cols - 1) / cols);
    float cardW = padX * 2.0f + cols * cellW + (cols - 1) * gap;
    float gridH = rows * cellH + (rows - 1) * gap;
    float cardH = topHeaderH + gridH + 12.0f + bottomTipH;

    for (int i = 0; i < count; ++i) {
        int r = i / cols;
        int c = i % cols;
        float x = kShadowPad + padX + c * (cellW + gap);
        float y = kShadowPad + topHeaderH + r * (cellH + gap);
        drawerItems_[i].rect = D2D1::RectF(x, y, x + cellW, y + cellH);
    }

    ResizeAndPlace(anchorX_, anchorY_, cardW, cardH);
}

void TrayFlyoutWindow::ShowOverflow(int anchorCenterX, int anchorTopY) {
    if (!hwnd_) return;
    if (visible_ && mode_ == Mode::Overflow) {
        Hide();
        return;
    }

    anchorX_ = anchorCenterX;
    anchorY_ = anchorTopY;
    mode_ = Mode::Overflow;
    managePins_ = false;
    hoveredItem_ = -1;
    hoveredBtn_ = 0;
    draggingSlider_ = false;

    RebuildOverflowLayout();
    visible_ = true;
    SetForegroundWindow(hwnd_);
    Render();
}

void TrayFlyoutWindow::ShowVolume(int anchorCenterX, int anchorTopY) {
    if (!hwnd_) return;
    if (visible_ && mode_ == Mode::Volume) {
        Hide();
        return;
    }

    anchorX_ = anchorCenterX;
    anchorY_ = anchorTopY;
    mode_ = Mode::Volume;
    hoveredItem_ = -1;
    hoveredBtn_ = 0;
    draggingSlider_ = false;

    if (sysStatus_) sysStatus_->Refresh(false);
    ResizeAndPlace(anchorX_, anchorY_, 296.0f, 142.0f);
    visible_ = true;
    SetForegroundWindow(hwnd_);
    Render();
}

void TrayFlyoutWindow::Hide() {
    if (activePopupSvcIdx_ >= 0 && tray_) {
        tray_->SendPopupEvent(static_cast<size_t>(activePopupSvcIdx_), false, lastHoverScreenPt_);
        activePopupSvcIdx_ = -1;
    }
    if (draggingSlider_) {
        draggingSlider_ = false;
        ReleaseCapture();
    }
    visible_ = false;
    mode_ = Mode::None;
    managePins_ = false;
    drawerItems_.clear();
    if (hwnd_) ShowWindow(hwnd_, SW_HIDE);
}

void TrayFlyoutWindow::RefreshIfVisible() {
    if (!visible_) return;
    if (mode_ == Mode::Overflow) {
        RebuildOverflowLayout();
    } else if (mode_ == Mode::Volume && sysStatus_) {
        sysStatus_->Refresh(false);
    }
    Render();
}

bool TrayFlyoutWindow::HitRect(const D2D1_RECT_F& r, float x, float y) {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

D2D1_RECT_F TrayFlyoutWindow::GetManageBtnRect() const {
    float cardRight = surface_.DipWidth() - kShadowPad;
    return D2D1::RectF(cardRight - 82.0f, kShadowPad + 8.0f, cardRight - 12.0f, kShadowPad + 30.0f);
}

D2D1_RECT_F TrayFlyoutWindow::GetMuteBtnRect() const {
    return D2D1::RectF(kShadowPad + 14.0f, kShadowPad + 48.0f, kShadowPad + 48.0f, kShadowPad + 82.0f);
}

D2D1_RECT_F TrayFlyoutWindow::GetSliderTrackRect() const {
    float cardRight = surface_.DipWidth() - kShadowPad;
    return D2D1::RectF(kShadowPad + 58.0f, kShadowPad + 53.0f, cardRight - 18.0f, kShadowPad + 77.0f);
}

D2D1_RECT_F TrayFlyoutWindow::GetSoundSettingsBtnRect() const {
    float cardLeft = kShadowPad + 14.0f;
    float cardRight = surface_.DipWidth() - kShadowPad - 14.0f;
    float mid = (cardLeft + cardRight) * 0.5f;
    float y = surface_.DipHeight() - kShadowPad - 38.0f;
    return D2D1::RectF(cardLeft, y, mid - 5.0f, y + 26.0f);
}

D2D1_RECT_F TrayFlyoutWindow::GetVolumeMixerBtnRect() const {
    float cardLeft = kShadowPad + 14.0f;
    float cardRight = surface_.DipWidth() - kShadowPad - 14.0f;
    float mid = (cardLeft + cardRight) * 0.5f;
    float y = surface_.DipHeight() - kShadowPad - 38.0f;
    return D2D1::RectF(mid + 5.0f, y, cardRight, y + 26.0f);
}

int TrayFlyoutWindow::HitTestDrawerItem(float dipX, float dipY) const {
    for (int i = 0; i < static_cast<int>(drawerItems_.size()); ++i) {
        if (HitRect(drawerItems_[i].rect, dipX, dipY)) return i;
    }
    return -1;
}

void TrayFlyoutWindow::SetVolumeFromDipX(float dipX) {
    if (!sysStatus_) return;
    D2D1_RECT_F tr = GetSliderTrackRect();
    float trackW = std::max(1.0f, tr.right - tr.left);
    float ratio = std::clamp((dipX - tr.left) / trackW, 0.0f, 1.0f);
    int pct = static_cast<int>(std::lround(ratio * 100.0f));
    const auto& cur = sysStatus_->GetStatus();
    if (pct == cur.volumePct && !(pct > 0 && cur.muted)) {
        return;
    }
    sysStatus_->SetVolumePct(pct);
    if (onVolumeChanged) onVolumeChanged();
    Render();
}

void TrayFlyoutWindow::Render() {
    if (!visible_) return;
    ID2D1DeviceContext* ctx = surface_.BeginDraw();
    if (!ctx || !solidBrush_) return;

    float w = surface_.DipWidth();
    float h = surface_.DipHeight();
    D2D1_RECT_F card = D2D1::RectF(kShadowPad, kShadowPad, w - kShadowPad, h - kShadowPad);
    D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(card, 10.0f, 10.0f);

    D2DContext::DrawFastPaperShadow(ctx, solidBrush_.Get(), card, 10.0f, 8.0f, 1.15f);
    if (paperBrush_) {
        ctx->FillRoundedRectangle(rr, paperBrush_.Get());
    } else {
        solidBrush_->SetColor(PaperTheme::PaperCard);
        ctx->FillRoundedRectangle(rr, solidBrush_.Get());
    }
    solidBrush_->SetColor(PaperTheme::EdgeInnerLight);
    ctx->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(card.left + 1.0f, card.top + 1.0f, card.right - 1.0f, card.bottom - 1.0f), 9.0f, 9.0f), solidBrush_.Get(), 1.0f);
    solidBrush_->SetColor(PaperTheme::EdgeStrong);
    ctx->DrawRoundedRectangle(rr, solidBrush_.Get(), 1.0f);

    if (mode_ == Mode::Overflow) {
        RenderOverflow(ctx, w, h);
    } else if (mode_ == Mode::Volume) {
        RenderVolume(ctx, w, h);
    }

    surface_.EndDraw();
}

void TrayFlyoutWindow::RenderOverflow(ID2D1DeviceContext* ctx, float w, float h) {
    D2D1_RECT_F card = D2D1::RectF(kShadowPad, kShadowPad, w - kShadowPad, h - kShadowPad);

    // Header
    solidBrush_->SetColor(PaperTheme::InkPrimary);
    if (fontTitle_) {
        const wchar_t* title = managePins_ ? L"点击图标切换顶栏常驻 (★)" : L"托盘图标";
        ctx->DrawTextW(title, static_cast<UINT32>(wcslen(title)), fontTitle_.Get(),
                       D2D1::RectF(card.left + 14.0f, card.top + 8.0f, card.right - 88.0f, card.top + 30.0f), solidBrush_.Get());
    }

    // Manage / Done toggle button
    D2D1_RECT_F mb = GetManageBtnRect();
    bool mHov = (hoveredBtn_ == 1);
    solidBrush_->SetColor(managePins_ ? PaperTheme::AccentPen : (mHov ? PaperTheme::PaperHoverPill : PaperTheme::PaperSlot));
    ctx->FillRoundedRectangle(D2D1::RoundedRect(mb, 6.0f, 6.0f), solidBrush_.Get());
    solidBrush_->SetColor(managePins_ ? D2D1::ColorF(1, 1, 1, 1) : (mHov ? PaperTheme::AccentPen : PaperTheme::InkPrimary));
    if (fontSmall_) {
        const wchar_t* lbl = managePins_ ? L"✓ 完成" : L"管理常驻";
        ctx->DrawTextW(lbl, static_cast<UINT32>(wcslen(lbl)), fontSmall_.Get(), mb, solidBrush_.Get());
    }

    // Hairline separator
    solidBrush_->SetColor(PaperTheme::DividerLine);
    ctx->DrawLine(D2D1::Point2F(card.left + 12.0f, card.top + 35.0f), D2D1::Point2F(card.right - 12.0f, card.top + 35.0f), solidBrush_.Get(), 1.0f);

    RECT winRc{};
    GetWindowRect(hwnd_, &winRc);
    float scale = surface_.Dpi() / 96.0f;

    if (drawerItems_.empty()) {
        solidBrush_->SetColor(PaperTheme::InkMuted);
        if (fontBody_) {
            ctx->DrawTextW(L"暂无第三方托盘图标", 9, fontBody_.Get(),
                           D2D1::RectF(card.left + 14.0f, card.top + 42.0f, card.right - 14.0f, card.bottom - 32.0f), solidBrush_.Get());
        }
    } else {
        for (int i = 0; i < static_cast<int>(drawerItems_.size()); ++i) {
            const auto& item = drawerItems_[i];
            const D2D1_RECT_F& r = item.rect;
            bool hov = (hoveredItem_ == i);

            // Report drawer screen rect back to TrayService for Shell_NotifyIconGetRect
            if (tray_) {
                RECT screenRc{
                    winRc.left + static_cast<LONG>(std::lround(r.left * scale)),
                    winRc.top + static_cast<LONG>(std::lround(r.top * scale)),
                    winRc.left + static_cast<LONG>(std::lround(r.right * scale)),
                    winRc.top + static_cast<LONG>(std::lround(r.bottom * scale))
                };
                tray_->UpdateIconScreenRect(item.serviceIndex, screenRc);
            }

            if (hov || (managePins_ && item.shownOnBar)) {
                solidBrush_->SetColor(managePins_ && item.shownOnBar ? PaperTheme::PaperActivePill : PaperTheme::PaperHoverPill);
                ctx->FillRoundedRectangle(D2D1::RoundedRect(r, 7.0f, 7.0f), solidBrush_.Get());
                if (managePins_ && item.shownOnBar) {
                    solidBrush_->SetColor(HexColor(0x2557D6, 0.45f));
                    ctx->DrawRoundedRectangle(D2D1::RoundedRect(r, 7.0f, 7.0f), solidBrush_.Get(), 1.2f);
                }
            }

            float cx = (r.left + r.right) * 0.5f;
            float cy = (r.top + r.bottom) * 0.5f;
            if (item.bitmap) {
                D2D1_RECT_F ir = D2D1::RectF(cx - 10.0f, cy - 10.0f, cx + 10.0f, cy + 10.0f);
                ctx->DrawBitmap(item.bitmap.Get(), ir, 1.0f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
            } else {
                solidBrush_->SetColor(PaperTheme::AccentPen);
                ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 5.0f, 5.0f), solidBrush_.Get());
            }

            if (managePins_) {
                D2D1_RECT_F starRc = D2D1::RectF(r.right - 15.0f, r.top + 1.0f, r.right - 1.0f, r.top + 15.0f);
                solidBrush_->SetColor(item.shownOnBar ? PaperTheme::AccentPen : PaperTheme::InkMuted);
                if (fontSmall_) {
                    ctx->DrawTextW(item.shownOnBar ? L"★" : L"☆", 1, fontSmall_.Get(), starRc, solidBrush_.Get());
                }
            }
        }
    }

    // Bottom live tooltip / hint footer
    solidBrush_->SetColor(PaperTheme::DividerLine);
    ctx->DrawLine(D2D1::Point2F(card.left + 12.0f, card.bottom - 28.0f), D2D1::Point2F(card.right - 12.0f, card.bottom - 28.0f), solidBrush_.Get(), 1.0f);

    std::wstring footer;
    if (hoveredItem_ >= 0 && hoveredItem_ < static_cast<int>(drawerItems_.size())) {
        footer = drawerItems_[hoveredItem_].tooltip;
        if (managePins_) {
            footer += drawerItems_[hoveredItem_].shownOnBar ? L"（顶栏常驻）" : L"（抽屉收纳）";
        }
    } else if (managePins_) {
        footer = L"点击图标即可在顶栏与抽屉间切换";
    } else {
        footer = L"左/右键交互 · Ctrl+右键快速固定";
    }

    solidBrush_->SetColor(PaperTheme::InkSecondary);
    if (fontBody_) {
        ctx->DrawTextW(footer.c_str(), static_cast<UINT32>(footer.size()), fontBody_.Get(),
                       D2D1::RectF(card.left + 14.0f, card.bottom - 26.0f, card.right - 14.0f, card.bottom - 4.0f), solidBrush_.Get());
    }
}

void TrayFlyoutWindow::RenderVolume(ID2D1DeviceContext* ctx, float w, float h) {
    D2D1_RECT_F card = D2D1::RectF(kShadowPad, kShadowPad, w - kShadowPad, h - kShadowPad);
    const auto st = sysStatus_ ? sysStatus_->GetStatus() : SystemStatusSnapshot{};

    // Device friendly name & big percentage readout
    solidBrush_->SetColor(PaperTheme::InkPrimary);
    if (fontTitle_) {
        ctx->DrawTextW(st.audioDeviceName.c_str(), static_cast<UINT32>(st.audioDeviceName.size()), fontTitle_.Get(),
                       D2D1::RectF(card.left + 14.0f, card.top + 12.0f, card.right - 74.0f, card.top + 38.0f), solidBrush_.Get());
    }

    wchar_t numBuf[24]{};
    if (!st.hasAudio) swprintf_s(numBuf, L"--");
    else if (st.muted) swprintf_s(numBuf, L"静音");
    else swprintf_s(numBuf, L"%d%%", st.volumePct);

    solidBrush_->SetColor(st.muted ? PaperTheme::DangerInk : PaperTheme::AccentPen);
    if (fontNum_) {
        ctx->DrawTextW(numBuf, static_cast<UINT32>(wcslen(numBuf)), fontNum_.Get(),
                       D2D1::RectF(card.right - 72.0f, card.top + 10.0f, card.right - 14.0f, card.top + 38.0f), solidBrush_.Get());
    }

    // Mute button
    D2D1_RECT_F mb = GetMuteBtnRect();
    bool mHov = (hoveredBtn_ == 1);
    solidBrush_->SetColor(st.muted ? HexColor(0xC93B3B, 0.14f) : (mHov ? PaperTheme::PaperHoverPill : PaperTheme::PaperSlot));
    ctx->FillRoundedRectangle(D2D1::RoundedRect(mb, 8.0f, 8.0f), solidBrush_.Get());

    // Crisp speaker glyph inside mute button
    float mx = (mb.left + mb.right) * 0.5f;
    float my = (mb.top + mb.bottom) * 0.5f;
    solidBrush_->SetColor(st.muted ? PaperTheme::DangerInk : (mHov ? PaperTheme::AccentPen : PaperTheme::InkPrimary));
    ctx->FillRectangle(D2D1::RectF(mx - 7.5f, my - 3.0f, mx - 3.5f, my + 3.0f), solidBrush_.Get());
    ctx->DrawLine(D2D1::Point2F(mx - 3.5f, my - 3.0f), D2D1::Point2F(mx + 1.5f, my - 6.5f), solidBrush_.Get(), 1.8f);
    ctx->DrawLine(D2D1::Point2F(mx + 1.5f, my - 6.5f), D2D1::Point2F(mx + 1.5f, my + 6.5f), solidBrush_.Get(), 1.8f);
    ctx->DrawLine(D2D1::Point2F(mx + 1.5f, my + 6.5f), D2D1::Point2F(mx - 3.5f, my + 3.0f), solidBrush_.Get(), 1.8f);
    if (st.muted || st.volumePct == 0) {
        ctx->DrawLine(D2D1::Point2F(mx + 4.0f, my - 3.5f), D2D1::Point2F(mx + 9.0f, my + 3.5f), solidBrush_.Get(), 1.6f);
        ctx->DrawLine(D2D1::Point2F(mx + 9.0f, my - 3.5f), D2D1::Point2F(mx + 4.0f, my + 3.5f), solidBrush_.Get(), 1.6f);
    } else {
        ctx->DrawLine(D2D1::Point2F(mx + 4.5f, my - 2.5f), D2D1::Point2F(mx + 4.5f, my + 2.5f), solidBrush_.Get(), 1.5f);
        if (st.volumePct >= 50) {
            ctx->DrawLine(D2D1::Point2F(mx + 7.5f, my - 4.5f), D2D1::Point2F(mx + 7.5f, my + 4.5f), solidBrush_.Get(), 1.5f);
        }
    }

    // Slider track + active fill + paper-knob thumb
    D2D1_RECT_F tr = GetSliderTrackRect();
    float cy = (tr.top + tr.bottom) * 0.5f;
    float trackH = 6.0f;
    D2D1_RECT_F barBg = D2D1::RectF(tr.left, cy - trackH * 0.5f, tr.right, cy + trackH * 0.5f);
    solidBrush_->SetColor(PaperTheme::PaperSlot);
    ctx->FillRoundedRectangle(D2D1::RoundedRect(barBg, 3.0f, 3.0f), solidBrush_.Get());

    float ratio = st.muted ? 0.0f : (std::clamp(st.volumePct, 0, 100) / 100.0f);
    float thumbX = tr.left + (tr.right - tr.left) * ratio;
    if (thumbX > tr.left + 1.0f) {
        solidBrush_->SetColor(PaperTheme::AccentPen);
        ctx->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(tr.left, barBg.top, thumbX, barBg.bottom), 3.0f, 3.0f), solidBrush_.Get());
    }

    // Thumb circle
    solidBrush_->SetColor(PaperTheme::PaperCard);
    ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(thumbX, cy), 8.0f, 8.0f), solidBrush_.Get());
    solidBrush_->SetColor(st.muted ? PaperTheme::InkMuted : PaperTheme::AccentPen);
    ctx->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(thumbX, cy), 8.0f, 8.0f), solidBrush_.Get(), 2.2f);

    // Bottom quick buttons
    auto drawFooterBtn = [&](const D2D1_RECT_F& r, const wchar_t* label, int id) {
        bool hov = (hoveredBtn_ == id);
        solidBrush_->SetColor(hov ? PaperTheme::PaperActivePill : PaperTheme::PaperSlot);
        ctx->FillRoundedRectangle(D2D1::RoundedRect(r, 6.0f, 6.0f), solidBrush_.Get());
        solidBrush_->SetColor(hov ? PaperTheme::AccentPen : PaperTheme::InkPrimary);
        if (fontSmall_) {
            ctx->DrawTextW(label, static_cast<UINT32>(wcslen(label)), fontSmall_.Get(), r, solidBrush_.Get());
        }
    };
    drawFooterBtn(GetSoundSettingsBtnRect(), L"声音设置", 2);
    drawFooterBtn(GetVolumeMixerBtnRect(), L"音量混音器", 3);
}

LRESULT CALLBACK TrayFlyoutWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    TrayFlyoutWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<TrayFlyoutWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<TrayFlyoutWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self) return self->HandleMessage(msg, wParam, lParam);
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT TrayFlyoutWindow::HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_ACTIVATE:
        if (LOWORD(wParam) == WA_INACTIVE && visible_) {
            Hide();
        }
        return 0;

    case WM_KEYDOWN:
        if (wParam == VK_ESCAPE && visible_) {
            Hide();
            return 0;
        }
        break;

    case WM_MOUSEWHEEL: {
        if (mode_ == Mode::Volume && sysStatus_) {
            int delta = GET_WHEEL_DELTA_WPARAM(wParam);
            sysStatus_->AdjustVolume((delta > 0) ? 4 : -4);
            if (onVolumeChanged) onVolumeChanged();
            Render();
        }
        return 0;
    }

    case WM_MOUSEMOVE: {
        if (!trackingMouse_) {
            TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd_, 0 };
            TrackMouseEvent(&tme);
            trackingMouse_ = true;
        }
        float scale = 96.0f / surface_.Dpi();
        float x = GET_X_LPARAM(lParam) * scale;
        float y = GET_Y_LPARAM(lParam) * scale;

        if (draggingSlider_ && mode_ == Mode::Volume) {
            SetVolumeFromDipX(x);
            return 0;
        }

        POINT screenPt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        ClientToScreen(hwnd_, &screenPt);
        lastHoverScreenPt_ = screenPt;

        int newItem = -1;
        int newBtn = 0;
        if (mode_ == Mode::Overflow) {
            if (HitRect(GetManageBtnRect(), x, y)) newBtn = 1;
            else newItem = HitTestDrawerItem(x, y);

            if (!managePins_ && tray_ && newItem >= 0 && newItem < static_cast<int>(drawerItems_.size())) {
                tray_->SendMouseEvent(drawerItems_[newItem].serviceIndex, WM_MOUSEMOVE, screenPt);
            }
        } else if (mode_ == Mode::Volume) {
            if (HitRect(GetMuteBtnRect(), x, y)) newBtn = 1;
            else if (HitRect(GetSoundSettingsBtnRect(), x, y)) newBtn = 2;
            else if (HitRect(GetVolumeMixerBtnRect(), x, y)) newBtn = 3;
        }

        if (newItem != hoveredItem_ || newBtn != hoveredBtn_) {
            if (mode_ == Mode::Overflow && !managePins_ && tray_) {
                if (activePopupSvcIdx_ >= 0) {
                    tray_->SendPopupEvent(static_cast<size_t>(activePopupSvcIdx_), false, screenPt);
                    activePopupSvcIdx_ = -1;
                }
                if (newItem >= 0 && newItem < static_cast<int>(drawerItems_.size())) {
                    size_t svcIdx = drawerItems_[newItem].serviceIndex;
                    tray_->SendPopupEvent(svcIdx, true, screenPt);
                    activePopupSvcIdx_ = static_cast<int>(svcIdx);
                }
            }
            hoveredItem_ = newItem;
            hoveredBtn_ = newBtn;
            Render();
        }
        return 0;
    }

    case WM_MOUSELEAVE:
        trackingMouse_ = false;
        if (activePopupSvcIdx_ >= 0 && tray_) {
            tray_->SendPopupEvent(static_cast<size_t>(activePopupSvcIdx_), false, lastHoverScreenPt_);
            activePopupSvcIdx_ = -1;
        }
        if (!draggingSlider_ && (hoveredItem_ != -1 || hoveredBtn_ != 0)) {
            hoveredItem_ = -1;
            hoveredBtn_ = 0;
            Render();
        }
        return 0;

    case WM_LBUTTONDOWN: {
        float scale = 96.0f / surface_.Dpi();
        float x = GET_X_LPARAM(lParam) * scale;
        float y = GET_Y_LPARAM(lParam) * scale;

        if (mode_ == Mode::Volume && HitRect(GetSliderTrackRect(), x, y)) {
            draggingSlider_ = true;
            SetCapture(hwnd_);
            SetVolumeFromDipX(x);
            return 0;
        }

        if (mode_ == Mode::Overflow && !managePins_ && tray_) {
            int idx = HitTestDrawerItem(x, y);
            if (idx >= 0) {
                POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
                ClientToScreen(hwnd_, &pt);
                tray_->SendMouseEvent(drawerItems_[idx].serviceIndex, WM_LBUTTONDOWN, pt);
            }
        }
        return 0;
    }

    case WM_LBUTTONUP: {
        if (draggingSlider_) {
            draggingSlider_ = false;
            ReleaseCapture();
            return 0;
        }

        float scale = 96.0f / surface_.Dpi();
        float x = GET_X_LPARAM(lParam) * scale;
        float y = GET_Y_LPARAM(lParam) * scale;

        if (mode_ == Mode::Overflow) {
            if (HitRect(GetManageBtnRect(), x, y)) {
                managePins_ = !managePins_;
                hoveredItem_ = -1;
                RebuildOverflowLayout();
                Render();
                return 0;
            }
            int idx = HitTestDrawerItem(x, y);
            if (idx >= 0 && tray_) {
                size_t svcIdx = drawerItems_[idx].serviceIndex;
                if (managePins_) {
                    tray_->TogglePinnedToTopBar(svcIdx);
                    RebuildOverflowLayout();
                    Render();
                } else {
                    POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
                    ClientToScreen(hwnd_, &pt);
                    Hide();
                    tray_->SendMouseEvent(svcIdx, WM_LBUTTONUP, pt);
                }
            }
        } else if (mode_ == Mode::Volume && sysStatus_) {
            if (HitRect(GetMuteBtnRect(), x, y)) {
                sysStatus_->ToggleMute();
                if (onVolumeChanged) onVolumeChanged();
                Render();
            } else if (HitRect(GetSoundSettingsBtnRect(), x, y)) {
                Hide();
                SystemStatusService::OpenSoundSettings();
            } else if (HitRect(GetVolumeMixerBtnRect(), x, y)) {
                Hide();
                SystemStatusService::OpenVolumeMixer();
            }
        }
        return 0;
    }

    case WM_LBUTTONDBLCLK: {
        if (mode_ == Mode::Overflow && !managePins_ && tray_) {
            float scale = 96.0f / surface_.Dpi();
            int idx = HitTestDrawerItem(GET_X_LPARAM(lParam) * scale, GET_Y_LPARAM(lParam) * scale);
            if (idx >= 0) {
                size_t svcIdx = drawerItems_[idx].serviceIndex;
                POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
                ClientToScreen(hwnd_, &pt);
                Hide();
                tray_->SendMouseEvent(svcIdx, WM_LBUTTONDBLCLK, pt);
            }
        }
        return 0;
    }

    case WM_RBUTTONDOWN: {
        if (mode_ == Mode::Overflow && !managePins_ && tray_) {
            if ((GetKeyState(VK_CONTROL) & 0x8000) == 0) {
                float scale = 96.0f / surface_.Dpi();
                int idx = HitTestDrawerItem(GET_X_LPARAM(lParam) * scale, GET_Y_LPARAM(lParam) * scale);
                if (idx >= 0) {
                    POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
                    ClientToScreen(hwnd_, &pt);
                    tray_->SendMouseEvent(drawerItems_[idx].serviceIndex, WM_RBUTTONDOWN, pt);
                }
            }
        }
        return 0;
    }

    case WM_RBUTTONUP: {
        if (mode_ == Mode::Overflow && tray_) {
            float scale = 96.0f / surface_.Dpi();
            int idx = HitTestDrawerItem(GET_X_LPARAM(lParam) * scale, GET_Y_LPARAM(lParam) * scale);
            if (idx >= 0) {
                size_t svcIdx = drawerItems_[idx].serviceIndex;
                if (managePins_ || (GetKeyState(VK_CONTROL) & 0x8000) != 0) {
                    tray_->TogglePinnedToTopBar(svcIdx);
                    RebuildOverflowLayout();
                    Render();
                } else {
                    POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
                    ClientToScreen(hwnd_, &pt);
                    Hide();
                    tray_->SendMouseEvent(svcIdx, WM_RBUTTONUP, pt);
                }
            }
        }
        return 0;
    }

    case WM_MBUTTONUP: {
        if (mode_ == Mode::Overflow && tray_) {
            float scale = 96.0f / surface_.Dpi();
            int idx = HitTestDrawerItem(GET_X_LPARAM(lParam) * scale, GET_Y_LPARAM(lParam) * scale);
            if (idx >= 0) {
                POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
                ClientToScreen(hwnd_, &pt);
                tray_->SendMouseEvent(drawerItems_[idx].serviceIndex, WM_MBUTTONUP, pt);
            }
        }
        return 0;
    }

    case WM_ERASEBKGND:
        return 1;

    default:
        break;
    }
    return DefWindowProcW(hwnd_, msg, wParam, lParam);
}

} // namespace PaperShell
