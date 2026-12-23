#include "ui/StartScreenWindow.h"
#include "render/PaperTheme.h"

#include <commctrl.h>
#include <powrprof.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace PaperShell {

namespace {

constexpr wchar_t kStartClass[] = L"PaperShellStart";
constexpr wchar_t kSearchHostClass[] = L"PaperShellSearchHost";
constexpr int kEditCtrlId = 3001;
constexpr float kHeaderBottomY = 122.0f;

enum StartPowerCmd : UINT {
    SP_LOCK = 4001,
    SP_SIGNOUT = 4006,
    SP_SLEEP = 4002,
    SP_RESTART = 4003,
    SP_SHUTDOWN = 4004,
    SP_EXIT_SHELL = 4005
};

enum PinMenuCmd : UINT {
    PM_LAUNCH = 4101,
    PM_EDIT_NOTE = 4102,
    PM_LAUNCH_ADMIN = 4103,
    PM_TOGGLE_EDIT = 4104,
    PM_SIZE_SMALL_SQ = 4111,
    PM_SIZE_HALF_WIDE = 4112,
    PM_SIZE_SQUARE = 4113,
    PM_SIZE_WIDE = 4114,
    PM_UNPIN = 4106,
    PM_PIN_SMALL_SQ = 4121,
    PM_PIN_HALF_WIDE = 4122,
    PM_PIN_SQUARE = 4123,
    PM_PIN_WIDE = 4124,
    PM_OPEN_FOLDER = 4109,
    PM_COLOR_BASE = 4200
};

std::wstring QueryCurrentUserName() {
    wchar_t buf[128]{};
    DWORD len = ARRAYSIZE(buf);
    if (GetUserNameW(buf, &len) && len > 0) {
        return std::wstring(buf);
    }
    return L"User";
}

} // namespace

bool StartScreenWindow::Initialize(HINSTANCE hInst, const D2DContext& d2d, AppCatalog& catalog, const ShellSettings& settings) {
    Shutdown();
    hInst_ = hInst;
    d2d_ = &d2d;
    catalog_ = &catalog;
    settings_ = settings;
    userName_ = QueryCurrentUserName();
    pinsStore_.Load();

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &StartScreenWindow::WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kStartClass;
    RegisterClassExW(&wc);

    POINT pt{ 0, 0 };
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);

    int w = mi.rcMonitor.right - mi.rcMonitor.left;
    int h = mi.rcMonitor.bottom - mi.rcMonitor.top;

    hwnd_ = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP,
        kStartClass,
        L"PaperShell Start",
        WS_POPUP,
        mi.rcMonitor.left, mi.rcMonitor.top, w, h,
        nullptr, nullptr, hInst, this
    );
    if (!hwnd_) return false;

    D2D1_STROKE_STYLE_PROPERTIES dashProps = D2D1::StrokeStyleProperties(
        D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
        D2D1_LINE_JOIN_ROUND, 10.0f, D2D1_DASH_STYLE_DASH, 0.0f
    );
    d2d_->GetD2DFactory()->CreateStrokeStyle(dashProps, nullptr, 0, &dashedStroke_);

    d2d_->CreateTextFormat(28.0f, DWRITE_FONT_WEIGHT_SEMI_LIGHT, fontTitle_, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    d2d_->CreateTextFormat(12.5f, DWRITE_FONT_WEIGHT_NORMAL, fontSubtitle_, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    d2d_->CreateTextFormat(13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, fontTab_, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    d2d_->CreateTextFormat(13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, fontGroup_, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    d2d_->CreateTextFormat(14.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, fontStickyTitle_, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    d2d_->CreateTextFormat(11.5f, DWRITE_FONT_WEIGHT_NORMAL, fontStickySub_, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    d2d_->CreateTextFormat(13.0f, DWRITE_FONT_WEIGHT_MEDIUM, fontStrip_, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    d2d_->CreateTextFormat(12.5f, DWRITE_FONT_WEIGHT_MEDIUM, fontBtn_, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    d2d_->CreateTextFormat(10.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, fontSmallBadge_, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    d2d_->CreateTextFormat(19.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, fontMonogram_, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    auto setEllipsis = [&](IDWriteTextFormat* fmt, bool singleLine) {
        if (!fmt) return;
        fmt->SetWordWrapping(singleLine ? DWRITE_WORD_WRAPPING_NO_WRAP : DWRITE_WORD_WRAPPING_WRAP);
        DWRITE_TRIMMING trimming{};
        trimming.granularity = DWRITE_TRIMMING_GRANULARITY_CHARACTER;
        ComPtr<IDWriteInlineObject> ellipsis;
        d2d_->GetDWriteFactory()->CreateEllipsisTrimmingSign(fmt, &ellipsis);
        fmt->SetTrimming(&trimming, ellipsis.Get());
    };
    setEllipsis(fontStickyTitle_.Get(), false);
    setEllipsis(fontStickySub_.Get(), true);
    setEllipsis(fontStrip_.Get(), true);

    CreateSearchOverlay(hInst);
    return true;
}

bool StartScreenWindow::EnsureSurfaceReady(int w, int h, UINT dpi) {
    if (!hwnd_ || !d2d_) return false;
    if (!surface_.IsInitialized()) {
        if (!surface_.Initialize(*d2d_, hwnd_, static_cast<UINT>(std::max(1, w)), static_cast<UINT>(std::max(1, h)), static_cast<float>(dpi))) {
            return false;
        }
        surface_.GetContext()->CreateSolidColorBrush(PaperTheme::InkPrimary, &solidBrush_);
        InitRealPaperAssets();
    } else {
        surface_.Resize(static_cast<UINT>(std::max(1, w)), static_cast<UINT>(std::max(1, h)), static_cast<float>(dpi));
        if (!solidBrush_ && surface_.GetContext()) {
            surface_.GetContext()->CreateSolidColorBrush(PaperTheme::InkPrimary, &solidBrush_);
        }
    }
    return true;
}

void StartScreenWindow::ReleaseHiddenResources() {
    cardsSnapshot_.Reset();
    wallpaperBitmap_.Reset();
    loadedWallpaperPath_.clear();
    realCottonCardBrush_.Reset();
    realCottonHoverBrush_.Reset();
    realCottonSlotBrush_.Reset();
    for (auto& b : squareStickyBitmaps_) b.Reset();
    for (auto& b : wideStickyBitmaps_) b.Reset();
    iconBitmaps_.clear();
    customImageBitmaps_.clear();
    solidBrush_.Reset();
    surface_.Shutdown();
}

void StartScreenWindow::Shutdown() {
    animActive_ = false;
    animating_ = false;
    if (searchHostHwnd_) {
        DestroyWindow(searchHostHwnd_);
        searchHostHwnd_ = nullptr;
        searchEditHwnd_ = nullptr;
    }
    if (searchFont_) {
        DeleteObject(searchFont_);
        searchFont_ = nullptr;
    }
    if (searchBgBrush_) {
        DeleteObject(searchBgBrush_);
        searchBgBrush_ = nullptr;
    }
    cardsSnapshot_.Reset();
    wallpaperBitmap_.Reset();
    loadedWallpaperPath_.clear();
    realCottonCardBrush_.Reset();
    realCottonHoverBrush_.Reset();
    realCottonSlotBrush_.Reset();
    for (auto& b : squareStickyBitmaps_) b.Reset();
    for (auto& b : wideStickyBitmaps_) b.Reset();
    dashedStroke_.Reset();
    solidBrush_.Reset();
    iconBitmaps_.clear();
    customImageBitmaps_.clear();
    customTextFormats_.clear();
    pinnedCards_.clear();
    groupHeaders_.clear();
    stripItems_.clear();
    fontTitle_.Reset();
    fontSubtitle_.Reset();
    fontTab_.Reset();
    fontGroup_.Reset();
    fontStickyTitle_.Reset();
    fontStickySub_.Reset();
    fontStrip_.Reset();
    fontBtn_.Reset();
    fontSmallBadge_.Reset();
    fontMonogram_.Reset();
    surface_.Shutdown();
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
}

void StartScreenWindow::InitRealPaperAssets() {
    auto* ctx = surface_.GetContext();
    if (!ctx || !d2d_) return;

    float strength = static_cast<float>(settings_.textureStrengthPct) / 100.0f;
    const auto& tex = d2d_->GetTextures();
    tex.CreateTintedPaperBrush(ctx, PaperTheme::PaperCard, realCottonCardBrush_, strength);
    tex.CreateTintedPaperBrush(ctx, PaperTheme::PaperCardHover, realCottonHoverBrush_, strength * 0.9f);
    tex.CreateTintedPaperBrush(ctx, PaperTheme::PaperSlot, realCottonSlotBrush_, strength);

    // Sticky note textures are created lazily per color in GetOrCreateStickyBitmap()
    for (auto& b : squareStickyBitmaps_) b.Reset();
    for (auto& b : wideStickyBitmaps_) b.Reset();
}

ID2D1Bitmap1* StartScreenWindow::GetOrCreateStickyBitmap(int colorIndex, bool isWide) {
    if (!d2d_ || !surface_.GetContext()) return nullptr;
    int ci = std::clamp(colorIndex, 0, static_cast<int>(PaperTheme::StickyPalette.size()) - 1);
    auto& slot = isWide ? wideStickyBitmaps_[ci] : squareStickyBitmaps_[ci];
    if (!slot) {
        float strength = static_cast<float>(settings_.textureStrengthPct) / 100.0f;
        d2d_->GetTextures().CreateTintedStickyBitmap(
            surface_.GetContext(),
            isWide,
            PaperTheme::StickyPalette[ci].paperFill,
            slot,
            strength
        );
    }
    return slot.Get();
}

void StartScreenWindow::ApplySettings(const ShellSettings& settings, bool rebuildTextures) {
    bool styleToWallpaper = (settings.backdropStyle == BackdropStyle::Wallpaper);
    settings_ = settings;
    if (!surface_.IsInitialized()) {
        return;
    }
    if (rebuildTextures) {
        InitRealPaperAssets();
    }
    if (styleToWallpaper) {
        EnsureWallpaperLoaded(false);
    }
    RebuildLayout();
    if (open_ && !animating_) {
        PositionSearchOverlay();
        Render();
    }
}

void StartScreenWindow::ApplyUpdatedPin(const PinnedStickyItem& updated) {
    auto fg = ComputeFreeGridMetrics();
    pinsStore_.UpdatePin(updated, fg.maxGridCols);
    if (!updated.customImagePath.empty()) {
        // Reload bitmap if path changed or wasn't cached yet
        GetOrCreateCustomImageBitmap(updated.customImagePath);
    }
    RebuildLayout();
    if (open_ && !animating_) {
        Render();
    }
}

void StartScreenWindow::CreateSearchOverlay(HINSTANCE hInst) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &StartScreenWindow::SearchHostProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_IBEAM);
    wc.lpszClassName = kSearchHostClass;
    RegisterClassExW(&wc);

    searchBgBrush_ = CreateSolidBrush(RGB(252, 251, 250));

    searchHostHwnd_ = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
        kSearchHostClass,
        L"",
        WS_POPUP | WS_CLIPCHILDREN,
        0, 0, 300, 30,
        hwnd_, nullptr, hInst, this
    );

    if (searchHostHwnd_) {
        searchEditHwnd_ = CreateWindowExW(
            0,
            L"EDIT",
            L"",
            WS_CHILD | WS_VISIBLE | ES_LEFT | ES_AUTOHSCROLL,
            6, 4, 288, 22,
            searchHostHwnd_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(kEditCtrlId)),
            hInst,
            nullptr
        );

        UINT dpi = GetDpiForWindow(hwnd_);
        int fontH = -MulDiv(10, static_cast<int>(dpi), 72);
        searchFont_ = CreateFontW(
            fontH, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI"
        );
        if (searchEditHwnd_) {
            SendMessageW(searchEditHwnd_, WM_SETFONT, reinterpret_cast<WPARAM>(searchFont_), TRUE);
            SendMessageW(searchEditHwnd_, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"搜索所有软件… (Esc 关闭)"));
            SetWindowLongPtrW(searchEditHwnd_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
            origEditProc_ = reinterpret_cast<WNDPROC>(
                SetWindowLongPtrW(searchEditHwnd_, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&StartScreenWindow::SearchEditSubclassProc))
            );
        }
    }
}

void StartScreenWindow::PositionSearchOverlay() {
    if (!searchHostHwnd_ || !hwnd_) return;

    RECT wr{};
    GetWindowRect(hwnd_, &wr);
    float scale = surface_.Dpi() / 96.0f;
    D2D1_RECT_F sb = GetSearchBoxRect();

    int x = wr.left + static_cast<int>(std::lround((sb.left + 32.0f) * scale));
    int y = wr.top + static_cast<int>(std::lround((sb.top + 8.0f) * scale));
    int w = std::max(40, static_cast<int>(std::lround((sb.right - sb.left - 44.0f) * scale)));
    int h = std::max(18, static_cast<int>(std::lround((sb.bottom - sb.top - 14.0f) * scale)));

    SetWindowPos(searchHostHwnd_, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE);
    if (searchEditHwnd_) {
        MoveWindow(searchEditHwnd_, 0, 0, w, h, TRUE);
    }
}

void StartScreenWindow::ShowSearchOverlay(bool show) {
    if (!searchHostHwnd_) return;
    if (show && !editMode_) {
        PositionSearchOverlay();
        ShowWindow(searchHostHwnd_, SW_SHOWNOACTIVATE);
        if (searchEditHwnd_) {
            SetFocus(searchEditHwnd_);
        }
    } else {
        ShowWindow(searchHostHwnd_, SW_HIDE);
    }
}

void StartScreenWindow::PrewarmPinnedBitmaps() {
    if (!catalog_ || !surface_.GetContext()) return;
    for (const auto& p : pinsStore_.GetPins()) {
        if (auto app = catalog_->FindById(p.appId)) {
            GetOrCreateAppBitmap(*app);
        }
        if (p.visualMode == StickyVisualMode::FullImage && !p.customImagePath.empty()) {
            GetOrCreateCustomImageBitmap(p.customImagePath);
        }
    }
}

void StartScreenWindow::EnsureWallpaperLoaded(bool forceReload) {
    if (!d2d_ || !surface_.GetContext()) return;
    wchar_t path[MAX_PATH * 2]{};
    if (!SystemParametersInfoW(SPI_GETDESKWALLPAPER, ARRAYSIZE(path), path, 0) || path[0] == L'\0') {
        wallpaperBitmap_.Reset();
        loadedWallpaperPath_.clear();
        return;
    }

    std::wstring wpath(path);
    if (!forceReload && wallpaperBitmap_ && wpath == loadedWallpaperPath_) {
        return;
    }

    wallpaperBitmap_.Reset();
    loadedWallpaperPath_.clear();

    auto* wic = d2d_->GetWICFactory();
    if (!wic) return;

    UINT maxW = std::max(1u, surface_.PixelWidth());
    UINT maxH = std::max(1u, surface_.PixelHeight());
    if (IconConverter::LoadScaledBitmap1FromFile(wic, surface_.GetContext(), wpath, maxW, maxH, wallpaperBitmap_)) {
        loadedWallpaperPath_ = std::move(wpath);
    }
}

void StartScreenWindow::OnCatalogUpdated() {
    if (!surface_.IsInitialized()) {
        if (catalog_) {
            pinsStore_.EnsureDefaultsIfEmpty(*catalog_, 28);
            pinsStore_.AssignMissingPositions(28);
        }
        return;
    }
    if (catalog_) {
        auto fg = ComputeFreeGridMetrics();
        pinsStore_.EnsureDefaultsIfEmpty(*catalog_, fg.maxGridCols);
        pinsStore_.AssignMissingPositions(fg.maxGridCols);
    }
    PrewarmPinnedBitmaps();
    RebuildLayout();
    if (open_ && !animating_) {
        Render();
    }
}

bool StartScreenWindow::ShouldShowEditButton() const {
    if (activeLayer_ != LayerMode::Pinned || !searchQuery_.empty()) return false;
    return !settings_.hideEditLayoutEntry || editMode_;
}

void StartScreenWindow::SetEditMode(bool enabled) {
    if (editMode_ == enabled) return;
    editMode_ = enabled;
    if (dragging_) {
        dragging_ = false;
        dragCardIdx_ = -1;
        ReleaseCapture();
    }
    if (editMode_) {
        activeLayer_ = LayerMode::Pinned;
        if (!searchQuery_.empty()) {
            searchQuery_.clear();
            if (searchEditHwnd_) SetWindowTextW(searchEditHwnd_, L"");
        }
        ShowSearchOverlay(false);
        RebuildLayout();
    } else {
        if (open_) {
            PositionSearchOverlay();
            ShowSearchOverlay(true);
        }
    }
    Render();
}

void StartScreenWindow::SwitchLayer(LayerMode mode) {
    if (editMode_ && mode == LayerMode::AllApps) {
        editMode_ = false;
        if (open_) ShowSearchOverlay(true);
    }
    if (activeLayer_ == mode && searchQuery_.empty()) return;

    bool goingDown = (mode == LayerMode::AllApps);
    activeLayer_ = mode;
    if (!searchQuery_.empty()) {
        searchQuery_.clear();
        if (searchEditHwnd_) SetWindowTextW(searchEditHwnd_, L"");
    }
    scrollY_ = 0.0f;
    scrollTargetY_ = 0.0f;
    hoveredCard_ = -1;
    hoveredPinBtn_ = false;
    layerSlideOffset_ = goingDown ? 46.0f : -46.0f;
    RebuildLayout();
    RequestAnimFrame();
}

StartScreenWindow::FreeGridMetrics StartScreenWindow::ComputeFreeGridMetrics() const {
    FreeGridMetrics fg;
    const float w = surface_.DipWidth();
    fg.originX = GetMarginX();
    fg.originY = kHeaderBottomY + 26.0f;
    fg.gap = static_cast<float>(settings_.stickyGapDip);
    float baseSize = static_cast<float>(settings_.stickyBaseSizeDip);
    fg.pitch = (baseSize + fg.gap) / 4.0f; // 4 fine grid units = 1 square sticky note + 1 gap
    fg.snapStep = static_cast<int>(settings_.gridSnap);

    float usableW = std::max(baseSize, w - fg.originX * 2.0f);
    fg.maxGridCols = std::max(8, static_cast<int>(std::floor((usableW + fg.gap) / fg.pitch)));
    return fg;
}

D2D1_RECT_F StartScreenWindow::GridToRect(int gx, int gy, int spanW, int spanH, const FreeGridMetrics& fg) const {
    float x = fg.originX + gx * fg.pitch;
    float y = fg.originY + gy * fg.pitch;
    float w = spanW * fg.pitch - fg.gap;
    float h = spanH * fg.pitch - fg.gap;
    return D2D1::RectF(x, y, x + w, y + h);
}

void StartScreenWindow::RebuildLayout() {
    pinnedCards_.clear();
    groupHeaders_.clear();
    stripItems_.clear();
    contentBottomY_ = kHeaderBottomY + 40.0f;

    if (!catalog_) return;

    const float w = surface_.DipWidth();
    const float marginX = GetMarginX();
    const float usableW = std::max(320.0f, w - marginX * 2.0f);
    const float startY = kHeaderBottomY + 26.0f;

    bool isSearching = !searchQuery_.empty();

    if (activeLayer_ == LayerMode::Pinned && !isSearching) {
        // Layer 0: Free-grid fine-snapped sticky notes (can sit anywhere on grid, not forced to 0,0!)
        FreeGridMetrics fg = ComputeFreeGridMetrics();
        pinsStore_.AssignMissingPositions(fg.maxGridCols);

        float maxBottom = startY + 200.0f;
        for (const auto& pin : pinsStore_.GetPins()) {
            auto app = catalog_->FindById(pin.appId);
            if (!app) continue;

            int spanW = pin.SpanCols();
            int spanH = pin.SpanRows();
            int gx = std::clamp(pin.gridX, 0, std::max(0, fg.maxGridCols - spanW));
            int gy = std::max(0, pin.gridY);

            D2D1_RECT_F rc = GridToRect(gx, gy, spanW, spanH, fg);
            float cardW = rc.right - rc.left;
            float unpinSz = (cardW < 95.0f) ? 18.0f : 22.0f;
            float unpinPad = (cardW < 95.0f) ? 4.0f : 6.0f;
            D2D1_RECT_F unpinRc = D2D1::RectF(rc.right - unpinPad - unpinSz, rc.top + unpinPad + 2.0f, rc.right - unpinPad, rc.top + unpinPad + 2.0f + unpinSz);

            PinnedCardLayout card;
            card.app = std::move(app);
            card.pin = pin;
            card.size = pin.size;
            card.colorIndex = pin.colorIndex;
            card.gridX = gx;
            card.gridY = gy;
            card.spanW = spanW;
            card.spanH = spanH;
            card.rect = rc;
            card.unpinRect = unpinRc;
            pinnedCards_.push_back(std::move(card));

            maxBottom = std::max(maxBottom, rc.bottom);
        }
        contentBottomY_ = maxBottom + 100.0f;
    } else {
        // Layer 1 (AllApps) or Live Search: Slim Bookmark Sticky Strips grouped by Start Menu folder
        auto apps = isSearching ? catalog_->Search(searchQuery_) : catalog_->GetAppsSnapshot();

        constexpr float gapX = 14.0f;
        constexpr float gapY = 10.0f;
        constexpr float stripH = 44.0f;
        int cols = std::clamp(static_cast<int>((usableW + gapX) / (256.0f + gapX)), 2, 5);
        float stripW = (usableW - gapX * (cols - 1)) / cols;

        float cursorY = startY;
        if (!isSearching) {
            cursorY += 44.0f;
        }

        std::wstring currentGroup;
        int col = 0;

        for (const auto& app : apps) {
            std::wstring grp = isSearching ? L"搜索结果" : app->groupName;
            if (grp != currentGroup) {
                if (col > 0) {
                    cursorY += stripH + gapY;
                    col = 0;
                }
                if (!currentGroup.empty()) {
                    cursorY += 16.0f;
                }
                currentGroup = grp;
                groupHeaders_.push_back({ currentGroup, cursorY, marginX, w - marginX });
                cursorY += 32.0f;
            }

            float x = marginX + col * (stripW + gapX);
            D2D1_RECT_F rc = D2D1::RectF(x, cursorY, x + stripW, cursorY + stripH);
            D2D1_RECT_F pinRc = D2D1::RectF(rc.right - 34.0f, rc.top + 8.0f, rc.right - 6.0f, rc.bottom - 8.0f);

            StripItemLayout item;
            item.app = app;
            item.isPinned = pinsStore_.IsPinned(app->id);
            item.rect = rc;
            item.pinBtnRect = pinRc;
            stripItems_.push_back(std::move(item));

            ++col;
            if (col >= cols) {
                col = 0;
                cursorY += stripH + gapY;
            }
        }
        if (col > 0) {
            cursorY += stripH + gapY;
        }
        contentBottomY_ = cursorY + 48.0f;
    }
}

void StartScreenWindow::CaptureCardsSnapshot() {
    auto* ctx = surface_.GetContext();
    if (!ctx) return;

    UINT pw = surface_.PixelWidth();
    UINT ph = surface_.PixelHeight();
    float dpi = surface_.Dpi();
    if (pw == 0 || ph == 0) return;

    if (!cardsSnapshot_ ||
        cardsSnapshot_->GetPixelSize().width != pw ||
        cardsSnapshot_->GetPixelSize().height != ph) {
        cardsSnapshot_.Reset();
        D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_TARGET,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            dpi,
            dpi
        );
        if (FAILED(ctx->CreateBitmap(D2D1::SizeU(pw, ph), nullptr, 0, &props, &cardsSnapshot_))) {
            return;
        }
    }

    ComPtr<ID2D1Image> prevTarget;
    ctx->GetTarget(&prevTarget);

    ctx->SetTarget(cardsSnapshot_.Get());
    ctx->BeginDraw();
    ctx->SetTransform(D2D1::Matrix3x2F::Identity());
    ctx->Clear(D2D1::ColorF(0, 0, 0, 0));
    RenderForegroundPaper(ctx, 0.0f);
    ctx->EndDraw();

    ctx->SetTarget(prevTarget.Get());
}

void StartScreenWindow::Open() {
    if (!hwnd_) return;

    POINT pt{ 0, 0 };
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);

    int w = mi.rcMonitor.right - mi.rcMonitor.left;
    int h = mi.rcMonitor.bottom - mi.rcMonitor.top;
    UINT dpi = GetDpiForWindow(hwnd_);

    SetWindowPos(hwnd_, HWND_TOPMOST, mi.rcMonitor.left, mi.rcMonitor.top, w, h, SWP_SHOWWINDOW);
    if (!EnsureSurfaceReady(w, h, dpi)) return;

    activeLayer_ = (settings_.defaultStartLayer == 1) ? LayerMode::AllApps : LayerMode::Pinned;
    editMode_ = false;
    dragging_ = false;
    dragCardIdx_ = -1;
    searchQuery_.clear();
    if (searchEditHwnd_) {
        SetWindowTextW(searchEditHwnd_, L"");
    }
    scrollY_ = 0.0f;
    scrollTargetY_ = 0.0f;
    layerSlideOffset_ = 0.0f;
    hoveredCard_ = -1;
    hoveredPinBtn_ = false;
    hoveredHeaderBtn_ = 0;

    if (settings_.backdropStyle == BackdropStyle::Wallpaper) {
        EnsureWallpaperLoaded(false);
    }

    if (catalog_) {
        auto fg = ComputeFreeGridMetrics();
        pinsStore_.EnsureDefaultsIfEmpty(*catalog_, fg.maxGridCols);
        pinsStore_.AssignMissingPositions(fg.maxGridCols);
    }
    RebuildLayout();
    CaptureCardsSnapshot();

    open_ = true;
    animStart_ = animProgress_;
    animTarget_ = 1.0f;
    animStartMs_ = D2DContext::NowMs();
    animDurationMs_ = static_cast<float>(settings_.animDurationMs);
    animating_ = true;

    SetForegroundWindow(hwnd_);
    RequestAnimFrame();

    if (onVisibilityChanged) onVisibilityChanged(true);
}

void StartScreenWindow::OpenInEditMode() {
    if (!hwnd_) return;

    if (!IsOpen()) {
        Open();
    }
    // Jump immediately into Layer 0 Edit Mode
    animating_ = false;
    animActive_ = false;
    animProgress_ = 1.0f;
    animTarget_ = 1.0f;
    cardsSnapshot_.Reset();
    activeLayer_ = LayerMode::Pinned;
    SetEditMode(true);
    SetForegroundWindow(hwnd_);
}

void StartScreenWindow::Close() {
    if (!hwnd_ || (!open_ && animTarget_ <= 0.0f)) return;

    if (dragging_) {
        dragging_ = false;
        dragCardIdx_ = -1;
        ReleaseCapture();
    }
    editMode_ = false;
    ShowSearchOverlay(false);
    CaptureCardsSnapshot();

    open_ = false;
    animStart_ = animProgress_;
    animTarget_ = 0.0f;
    animStartMs_ = D2DContext::NowMs();
    animDurationMs_ = std::max(80.0f, static_cast<float>(settings_.animDurationMs) * 0.72f);
    animating_ = true;

    RequestAnimFrame();
    if (onVisibilityChanged) onVisibilityChanged(false);
}

void StartScreenWindow::Toggle() {
    if (IsOpen()) Close();
    else Open();
}

float StartScreenWindow::GetMarginX() const {
    return std::clamp(surface_.DipWidth() * 0.055f, 44.0f, 104.0f);
}

D2D1_RECT_F StartScreenWindow::GetTabPinnedRect() const {
    float mx = GetMarginX();
    return D2D1::RectF(mx + 96.0f, 54.0f, mx + 190.0f, 88.0f);
}

D2D1_RECT_F StartScreenWindow::GetTabAllAppsRect() const {
    D2D1_RECT_F p = GetTabPinnedRect();
    return D2D1::RectF(p.right + 8.0f, 54.0f, p.right + 102.0f, 88.0f);
}

D2D1_RECT_F StartScreenWindow::GetEditModeBtnRect() const {
    D2D1_RECT_F a = GetTabAllAppsRect();
    return D2D1::RectF(a.right + 10.0f, 54.0f, a.right + 106.0f, 88.0f);
}

D2D1_RECT_F StartScreenWindow::GetSearchBoxRect() const {
    float w = surface_.DipWidth();
    float leftBound = (ShouldShowEditButton() ? GetEditModeBtnRect().right : GetTabAllAppsRect().right) + 18.0f;
    float rightBound = GetSettingsBtnRect().left - 18.0f;
    float avail = std::max(180.0f, rightBound - leftBound);
    float sbW = std::min(avail, std::clamp(w * 0.26f, 220.0f, 380.0f));
    float left = leftBound + (avail - sbW) * 0.5f;
    return D2D1::RectF(left, 52.0f, left + sbW, 90.0f);
}

D2D1_RECT_F StartScreenWindow::GetCloseBtnRect() const {
    float w = surface_.DipWidth();
    float mx = GetMarginX();
    return D2D1::RectF(w - mx - 36.0f, 54.0f, w - mx, 88.0f);
}

D2D1_RECT_F StartScreenWindow::GetPowerBtnRect() const {
    D2D1_RECT_F cl = GetCloseBtnRect();
    return D2D1::RectF(cl.left - 66.0f, 54.0f, cl.left - 8.0f, 88.0f);
}

D2D1_RECT_F StartScreenWindow::GetExplorerBtnRect() const {
    D2D1_RECT_F pw = GetPowerBtnRect();
    return D2D1::RectF(pw.left - 96.0f, 54.0f, pw.left - 8.0f, 88.0f);
}

D2D1_RECT_F StartScreenWindow::GetSettingsBtnRect() const {
    D2D1_RECT_F ex = GetExplorerBtnRect();
    return D2D1::RectF(ex.left - 68.0f, 54.0f, ex.left - 8.0f, 88.0f);
}

D2D1_RECT_F StartScreenWindow::GetLayerFooterBtnRect() const {
    float w = surface_.DipWidth();
    float mx = GetMarginX();
    if (activeLayer_ == LayerMode::Pinned) {
        float y = std::max(surface_.DipHeight() - 62.0f, contentBottomY_ - 62.0f - scrollY_);
        float btnW = 240.0f;
        return D2D1::RectF((w - btnW) * 0.5f, y, (w + btnW) * 0.5f, y + 36.0f);
    } else {
        float y = kHeaderBottomY + 20.0f - scrollY_;
        return D2D1::RectF(mx, y, mx + 178.0f, y + 32.0f);
    }
}

bool StartScreenWindow::HitTestRect(const D2D1_RECT_F& r, float x, float y) {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

int StartScreenWindow::HitTestPinned(float dipX, float dipY, bool* outOnUnpin) const {
    if (outOnUnpin) *outOnUnpin = false;
    if (dipY < kHeaderBottomY) return -1;
    float cy = dipY + scrollY_;
    for (int i = static_cast<int>(pinnedCards_.size()) - 1; i >= 0; --i) {
        if (HitTestRect(pinnedCards_[i].rect, dipX, cy)) {
            if (outOnUnpin && editMode_ && HitTestRect(pinnedCards_[i].unpinRect, dipX, cy)) {
                *outOnUnpin = true;
            }
            return i;
        }
    }
    return -1;
}

int StartScreenWindow::HitTestStrip(float dipX, float dipY, bool* outOnPinBtn) const {
    if (outOnPinBtn) *outOnPinBtn = false;
    if (dipY < kHeaderBottomY) return -1;
    float cy = dipY + scrollY_;
    for (int i = 0; i < static_cast<int>(stripItems_.size()); ++i) {
        if (HitTestRect(stripItems_[i].rect, dipX, cy)) {
            if (outOnPinBtn && HitTestRect(stripItems_[i].pinBtnRect, dipX, cy)) {
                *outOnPinBtn = true;
            }
            return i;
        }
    }
    return -1;
}

ID2D1Bitmap1* StartScreenWindow::GetOrCreateAppBitmap(const AppEntry& app) {
    if (!app.icon.IsValid() || !surface_.GetContext()) return nullptr;
    auto it = iconBitmaps_.find(app.id);
    if (it != iconBitmaps_.end()) return it->second.Get();

    ComPtr<ID2D1Bitmap1> bmp;
    if (IconConverter::PixelsToD2DBitmap(surface_.GetContext(), app.icon, bmp)) {
        auto* raw = bmp.Get();
        iconBitmaps_[app.id] = std::move(bmp);
        return raw;
    }
    return nullptr;
}

ID2D1Bitmap1* StartScreenWindow::GetOrCreateCustomImageBitmap(const std::wstring& path) {
    if (path.empty() || !d2d_ || !surface_.GetContext()) return nullptr;
    auto it = customImageBitmaps_.find(path);
    if (it != customImageBitmaps_.end()) return it->second.Get();

    auto* wic = d2d_->GetWICFactory();
    if (!wic) return nullptr;

    ComPtr<ID2D1Bitmap1> bmp;
    if (IconConverter::LoadScaledBitmap1FromFile(wic, surface_.GetContext(), path, 640, 640, bmp)) {
        auto* raw = bmp.Get();
        customImageBitmaps_[path] = std::move(bmp);
        return raw;
    }
    return nullptr;
}

IDWriteTextFormat* StartScreenWindow::GetOrCreateCustomTextFormat(
    const std::wstring& fontFamily,
    float fontSizeDip,
    DWRITE_TEXT_ALIGNMENT hAlign,
    DWRITE_PARAGRAPH_ALIGNMENT vAlign,
    bool singleLine
) {
    if (!d2d_ || !d2d_->GetDWriteFactory()) return fontStickyTitle_.Get();

    std::wstring family = fontFamily.empty() ? std::wstring(L"Segoe UI") : fontFamily;
    int sizeTenths = static_cast<int>(std::lround(std::clamp(fontSizeDip, 8.0f, 40.0f) * 10.0f));
    wchar_t keyBuf[256]{};
    swprintf_s(
        keyBuf, L"%s|%d|%d|%d|%d",
        family.c_str(),
        sizeTenths,
        static_cast<int>(hAlign),
        static_cast<int>(vAlign),
        singleLine ? 1 : 0
    );

    std::wstring key(keyBuf);
    auto it = customTextFormats_.find(key);
    if (it != customTextFormats_.end()) return it->second.Get();

    ComPtr<IDWriteTextFormat> fmt;
    HRESULT hr = d2d_->GetDWriteFactory()->CreateTextFormat(
        family.c_str(),
        nullptr,
        DWRITE_FONT_WEIGHT_SEMI_BOLD,
        DWRITE_FONT_STYLE_NORMAL,
        DWRITE_FONT_STRETCH_NORMAL,
        sizeTenths / 10.0f,
        L"zh-CN",
        &fmt
    );
    if (FAILED(hr) || !fmt) {
        return fontStickyTitle_.Get();
    }

    fmt->SetTextAlignment(hAlign);
    fmt->SetParagraphAlignment(vAlign);
    fmt->SetWordWrapping(singleLine ? DWRITE_WORD_WRAPPING_NO_WRAP : DWRITE_WORD_WRAPPING_WRAP);
    DWRITE_TRIMMING trimming{};
    trimming.granularity = DWRITE_TRIMMING_GRANULARITY_CHARACTER;
    ComPtr<IDWriteInlineObject> ellipsis;
    d2d_->GetDWriteFactory()->CreateEllipsisTrimmingSign(fmt.Get(), &ellipsis);
    fmt->SetTrimming(&trimming, ellipsis.Get());

    auto* raw = fmt.Get();
    customTextFormats_[std::move(key)] = std::move(fmt);
    return raw;
}

void StartScreenWindow::RequestAnimFrame() {
    if (!animActive_) {
        animActive_ = true;
        lastAnimStepMs_ = D2DContext::NowMs();
    }
}

void StartScreenWindow::StepAnimationFrame(double nowMs) {
    if (!animActive_) return;
    double dtSec = std::clamp((nowMs - lastAnimStepMs_) / 1000.0, 0.001, 0.050);
    lastAnimStepMs_ = nowMs;

    bool needMore = false;

    if (animating_) {
        double elapsed = nowMs - animStartMs_;
        float t = Clamp01(static_cast<float>(elapsed / animDurationMs_));
        float eased = (animTarget_ > animStart_) ? EaseOutQuint(t) : EaseInCubic(t);
        animProgress_ = Lerp(animStart_, animTarget_, eased);

        if (t >= 1.0f) {
            animProgress_ = animTarget_;
            animating_ = false;
            if (animProgress_ <= 0.001f) {
                ShowWindow(hwnd_, SW_HIDE);
                animActive_ = false;
                ReleaseHiddenResources();
                return;
            } else {
                cardsSnapshot_.Reset();
                ShowSearchOverlay(true);
            }
        } else {
            needMore = true;
        }
    }

    // Frame-rate-independent exponential smoothing (identical feel across 60Hz..240Hz)
    const float slideDecay = std::exp(-19.7f * static_cast<float>(dtSec));
    const float scrollAlpha = 1.0f - std::exp(-21.4f * static_cast<float>(dtSec));

    if (std::fabs(layerSlideOffset_) > 0.4f) {
        layerSlideOffset_ *= slideDecay;
        needMore = true;
    } else {
        layerSlideOffset_ = 0.0f;
    }

    float scrollDiff = scrollTargetY_ - scrollY_;
    if (std::fabs(scrollDiff) > 0.3f) {
        scrollY_ += scrollDiff * scrollAlpha;
        needMore = true;
    } else {
        scrollY_ = scrollTargetY_;
    }

    Render();

    if (!needMore) {
        animActive_ = false;
    }
}

void StartScreenWindow::RenderBackdrop(ID2D1DeviceContext* ctx, float alpha) {
    if (!ctx || !solidBrush_ || alpha <= 0.002f) return;
    const float w = surface_.DipWidth();
    const float h = surface_.DipHeight();

    float baseOpacity = static_cast<float>(settings_.backdropOpacityPct) / 100.0f;

    if (settings_.backdropStyle == BackdropStyle::Wallpaper) {
        EnsureWallpaperLoaded(false);
        if (wallpaperBitmap_) {
            float op = Clamp01(baseOpacity * alpha);
            if (op <= 0.002f) return;
            D2D1_SIZE_F bmpSize = wallpaperBitmap_->GetSize();
            if (bmpSize.width > 0.0f && bmpSize.height > 0.0f) {
                float scale = std::max(w / bmpSize.width, h / bmpSize.height);
                float drawW = bmpSize.width * scale;
                float drawH = bmpSize.height * scale;
                float x = (w - drawW) * 0.5f;
                float y = (h - drawH) * 0.5f;
                ctx->PushAxisAlignedClip(D2D1::RectF(0.0f, 0.0f, w, h), D2D1_ANTIALIAS_MODE_ALIASED);
                ctx->DrawBitmap(
                    wallpaperBitmap_.Get(),
                    D2D1::RectF(x, y, x + drawW, y + drawH),
                    op,
                    D2D1_INTERPOLATION_MODE_LINEAR
                );
                ctx->PopAxisAlignedClip();
                return;
            }
        }
    }

    D2D1_COLOR_F col{};
    switch (settings_.backdropStyle) {
    case BackdropStyle::PureDark:
        col = D2D1::ColorF(0.05f, 0.05f, 0.06f, baseOpacity * alpha);
        break;
    case BackdropStyle::LightFrost:
        col = D2D1::ColorF(0.95f, 0.94f, 0.92f, baseOpacity * alpha);
        break;
    case BackdropStyle::DarkSlate:
    case BackdropStyle::Wallpaper:
    default:
        col = D2D1::ColorF(0.08f, 0.10f, 0.14f, baseOpacity * alpha);
        break;
    }

    solidBrush_->SetColor(col);
    solidBrush_->SetOpacity(1.0f);
    ctx->FillRectangle(D2D1::RectF(0.0f, 0.0f, w, h), solidBrush_.Get());
}

void StartScreenWindow::Render() {
    ID2D1DeviceContext* ctx = surface_.BeginDraw();
    if (!ctx) return;

    const float w = surface_.DipWidth();
    const float h = surface_.DipHeight();

    // Open/Close animation:
    // 1. Backdrop: pure fade-in/fade-out (NO zoom!)
    // 2. Opaque paper cards layer: customizable slide direction (locked 60/120fps via GPU snapshot!)
    if (animating_ && cardsSnapshot_) {
        float p = Clamp01(animProgress_);
        if (p > 0.002f) {
            RenderBackdrop(ctx, p);

            float dist = static_cast<float>(settings_.slideDistanceDip);
            float offset = (1.0f - p) * dist;
            float tx = 0.0f, ty = 0.0f;
            switch (settings_.slideDirection) {
            case SlideDirection::FromBottom: ty = +offset; break;
            case SlideDirection::FromTop:    ty = -offset; break;
            case SlideDirection::FromLeft:   tx = -offset; break;
            case SlideDirection::FromRight:  tx = +offset; break;
            case SlideDirection::None:       break;
            }

            ctx->SetTransform(D2D1::Matrix3x2F::Translation(tx, ty));
            ctx->DrawBitmap(
                cardsSnapshot_.Get(),
                D2D1::RectF(0.0f, 0.0f, w, h),
                Clamp01(p * 1.15f),
                D2D1_INTERPOLATION_MODE_LINEAR
            );
            ctx->SetTransform(D2D1::Matrix3x2F::Identity());
        }
        surface_.EndDraw();
        return;
    }

    if (open_) {
        RenderBackdrop(ctx, 1.0f);
        RenderForegroundPaper(ctx, layerSlideOffset_);
    }

    surface_.EndDraw();
}

void StartScreenWindow::RenderForegroundPaper(ID2D1DeviceContext* ctx, float verticalOffsetDip) {
    if (!ctx || !solidBrush_) return;

    const float w = surface_.DipWidth();
    const float h = surface_.DipHeight();
    const float mx = GetMarginX();
    auto* grain = surface_.GetPaperGrain();
    auto* factory = d2d_->GetD2DFactory();

    bool lightBackdrop = (settings_.backdropStyle == BackdropStyle::LightFrost && settings_.backdropOpacityPct >= 35);
    bool wallpaperBackdrop = (settings_.backdropStyle == BackdropStyle::Wallpaper);
    D2D1_COLOR_F headerInk = lightBackdrop ? PaperTheme::InkPrimary : D2D1::ColorF(0.98f, 0.98f, 0.96f, 1.0f);
    D2D1_COLOR_F headerSub = lightBackdrop ? PaperTheme::InkSecondary : D2D1::ColorF(0.90f, 0.93f, 0.97f, 0.94f);
    D2D1_COLOR_F ruleCol   = lightBackdrop ? D2D1::ColorF(0.15f, 0.18f, 0.22f, 0.16f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.20f);

    auto fillOpaquePaperCard = [&](const D2D1_ROUNDED_RECT& rr, ID2D1BitmapBrush* texBrush, const D2D1_COLOR_F& fallbackCol, const D2D1_COLOR_F& borderCol, float borderW = 1.0f) {
        if (texBrush) {
            texBrush->SetOpacity(1.0f);
            ctx->FillRoundedRectangle(rr, texBrush);
            solidBrush_->SetOpacity(1.0f);
            solidBrush_->SetColor(PaperTheme::EdgeInnerLight);
            D2D1_ROUNDED_RECT inner{ D2D1::RectF(rr.rect.left + 1.0f, rr.rect.top + 1.0f, rr.rect.right - 1.0f, rr.rect.bottom - 1.0f), std::max(0.0f, rr.radiusX - 1.0f), std::max(0.0f, rr.radiusY - 1.0f) };
            ctx->DrawRoundedRectangle(inner, solidBrush_.Get(), 1.0f);
            solidBrush_->SetColor(borderCol);
            D2D1_ROUNDED_RECT outer{ D2D1::RectF(rr.rect.left + 0.5f, rr.rect.top + 0.5f, rr.rect.right - 0.5f, rr.rect.bottom - 0.5f), rr.radiusX, rr.radiusY };
            ctx->DrawRoundedRectangle(outer, solidBrush_.Get(), borderW);
        } else {
            D2DContext::FillPaperSurface(ctx, solidBrush_.Get(), rr, fallbackCol, grain, 0.22f, true, &borderCol);
        }
    };

    // 1. Floating Opaque Paper Header Controls
    {
        solidBrush_->SetOpacity(1.0f);
        if (fontTitle_) {
            D2D1_RECT_F titleRc = D2D1::RectF(mx, 44.0f, mx + 92.0f, 88.0f);
            if (wallpaperBackdrop) {
                solidBrush_->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.55f));
                ctx->DrawTextW(L"开始", 2, fontTitle_.Get(), D2D1::RectF(titleRc.left + 1.0f, titleRc.top + 1.5f, titleRc.right + 1.0f, titleRc.bottom + 1.5f), solidBrush_.Get());
            }
            solidBrush_->SetColor(headerInk);
            ctx->DrawTextW(L"开始", 2, fontTitle_.Get(), titleRc, solidBrush_.Get());
        }
        if (fontSubtitle_) {
            wchar_t sub[192]{};
            if (editMode_) {
                swprintf_s(sub, L"编辑布局模式  ·  按住便签拖动到任意网格位置（按 Esc 或点「完成」保存退出）");
            } else if (catalog_ && !catalog_->IsReady()) {
                swprintf_s(sub, L"%s  ·  正在整理软件目录…", userName_.c_str());
            } else if (activeLayer_ == LayerMode::Pinned && searchQuery_.empty()) {
                swprintf_s(sub, L"%s  ·  %zu 张便签", userName_.c_str(), pinnedCards_.size());
            } else {
                swprintf_s(sub, L"%s  ·  共 %zu 个软件（右键或点 ★ 固定到第一层）", userName_.c_str(), stripItems_.size());
            }
            D2D1_RECT_F subRc = D2D1::RectF(mx + 2.0f, 92.0f, w - mx, 114.0f);
            if (wallpaperBackdrop) {
                solidBrush_->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.55f));
                ctx->DrawTextW(sub, static_cast<UINT32>(wcslen(sub)), fontSubtitle_.Get(), D2D1::RectF(subRc.left + 1.0f, subRc.top + 1.0f, subRc.right + 1.0f, subRc.bottom + 1.0f), solidBrush_.Get());
            }
            solidBrush_->SetColor(headerSub);
            ctx->DrawTextW(sub, static_cast<UINT32>(wcslen(sub)), fontSubtitle_.Get(), subRc, solidBrush_.Get());
        }

        auto drawTab = [&](const D2D1_RECT_F& r, const wchar_t* text, bool active, int hoverId) {
            bool hov = (hoveredHeaderBtn_ == hoverId);
            D2DContext::DrawFastPaperShadow(ctx, solidBrush_.Get(), r, 7.0f, active ? 5.0f : 3.0f, 0.9f);
            ID2D1BitmapBrush* tb = active ? realCottonCardBrush_.Get() : (hov ? realCottonHoverBrush_.Get() : realCottonSlotBrush_.Get());
            D2D1_COLOR_F fb = active ? PaperTheme::PaperCard : (hov ? PaperTheme::PaperHoverPill : PaperTheme::PaperSlot);
            D2D1_COLOR_F border = active ? PaperTheme::AccentPen : PaperTheme::EdgeHairline;
            fillOpaquePaperCard(D2D1::RoundedRect(r, 7.0f, 7.0f), tb, fb, border, active ? 1.5f : 1.0f);
            if (active) {
                solidBrush_->SetColor(PaperTheme::AccentPen);
                ctx->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left + 12.0f, r.bottom - 3.0f, r.right - 12.0f, r.bottom - 0.5f), 1.2f, 1.2f), solidBrush_.Get());
            }
            solidBrush_->SetColor(active ? PaperTheme::AccentPen : PaperTheme::InkPrimary);
            if (fontTab_) {
                ctx->DrawTextW(text, static_cast<UINT32>(wcslen(text)), fontTab_.Get(), r, solidBrush_.Get());
            }
        };
        drawTab(GetTabPinnedRect(), L"常用便签", activeLayer_ == LayerMode::Pinned && searchQuery_.empty(), 1);
        drawTab(GetTabAllAppsRect(), L"全部软件", activeLayer_ == LayerMode::AllApps || !searchQuery_.empty(), 2);

        // Edit Mode Toggle Button (hidden when layout is locked and not currently editing)
        if (ShouldShowEditButton()) {
            D2D1_RECT_F er = GetEditModeBtnRect();
            bool hov = (hoveredHeaderBtn_ == 3);
            D2DContext::DrawFastPaperShadow(ctx, solidBrush_.Get(), er, 7.0f, editMode_ ? 6.0f : 3.5f, 0.95f);
            if (editMode_) {
                solidBrush_->SetColor(PaperTheme::AccentPen);
                ctx->FillRoundedRectangle(D2D1::RoundedRect(er, 7.0f, 7.0f), solidBrush_.Get());
                solidBrush_->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f));
                if (fontTab_) ctx->DrawTextW(L"✓ 完成编辑", 6, fontTab_.Get(), er, solidBrush_.Get());
            } else {
                fillOpaquePaperCard(D2D1::RoundedRect(er, 7.0f, 7.0f), hov ? realCottonHoverBrush_.Get() : realCottonCardBrush_.Get(), PaperTheme::PaperCard, hov ? PaperTheme::AccentPen : PaperTheme::EdgeHairline);
                solidBrush_->SetColor(hov ? PaperTheme::AccentPen : PaperTheme::InkPrimary);
                if (fontBtn_) ctx->DrawTextW(L"✎ 编辑布局", 6, fontBtn_.Get(), er, solidBrush_.Get());
            }
        }

        // Center Opaque Paper Search Card Frame (hidden in Edit Mode to avoid distracting focus)
        if (!editMode_) {
            D2D1_RECT_F sb = GetSearchBoxRect();
            D2DContext::DrawFastPaperShadow(ctx, solidBrush_.Get(), sb, 8.0f, 5.0f, 0.95f);
            fillOpaquePaperCard(D2D1::RoundedRect(sb, 8.0f, 8.0f), realCottonCardBrush_.Get(), PaperTheme::PaperCard, PaperTheme::EdgeHairline);
            solidBrush_->SetColor(PaperTheme::AccentPen);
            ctx->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(sb.left + 12.0f, sb.bottom - 2.5f, sb.right - 12.0f, sb.bottom - 0.5f), 1.0f, 1.0f), solidBrush_.Get());

            solidBrush_->SetColor(PaperTheme::InkSecondary);
            float gx = sb.left + 17.0f;
            float gy = (sb.top + sb.bottom) * 0.5f - 1.0f;
            ctx->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(gx, gy), 5.0f, 5.0f), solidBrush_.Get(), 1.5f);
            ctx->DrawLine(D2D1::Point2F(gx + 3.6f, gy + 3.6f), D2D1::Point2F(gx + 7.0f, gy + 7.0f), solidBrush_.Get(), 1.6f);
        }

        // Right Action Buttons: Settings / Explorer / Power / Close
        auto drawHeaderBtn = [&](const D2D1_RECT_F& r, const wchar_t* label, int id, bool danger = false) {
            bool hov = (hoveredHeaderBtn_ == id);
            D2DContext::DrawFastPaperShadow(ctx, solidBrush_.Get(), r, 7.0f, 4.0f, 0.9f);
            D2D1_COLOR_F fb = hov ? PaperTheme::PaperCardHover : PaperTheme::PaperCard;
            D2D1_COLOR_F border = hov ? (danger ? PaperTheme::DangerInk : PaperTheme::AccentPen) : PaperTheme::EdgeHairline;
            fillOpaquePaperCard(D2D1::RoundedRect(r, 7.0f, 7.0f), hov ? realCottonHoverBrush_.Get() : realCottonCardBrush_.Get(), fb, border);
            solidBrush_->SetColor(hov ? (danger ? PaperTheme::DangerInk : PaperTheme::AccentPen) : PaperTheme::InkPrimary);
            if (fontBtn_) {
                ctx->DrawTextW(label, static_cast<UINT32>(wcslen(label)), fontBtn_.Get(), r, solidBrush_.Get());
            }
        };
        drawHeaderBtn(GetSettingsBtnRect(), L"设置", 4);
        drawHeaderBtn(GetExplorerBtnRect(), L"文件管理器", 5);
        drawHeaderBtn(GetPowerBtnRect(), L"电源", 6);
        drawHeaderBtn(GetCloseBtnRect(), L"✕", 7, true);

        solidBrush_->SetColor(ruleCol);
        ctx->DrawLine(D2D1::Point2F(mx, kHeaderBottomY - 0.5f), D2D1::Point2F(w - mx, kHeaderBottomY - 0.5f), solidBrush_.Get(), 1.0f);
    }

    // 2. Scrollable Two-Layer Content Area
    ctx->PushAxisAlignedClip(D2D1::RectF(0.0f, kHeaderBottomY + 1.0f, w, h), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

    bool isSearching = !searchQuery_.empty();

    if (activeLayer_ == LayerMode::Pinned && !isSearching) {
        FreeGridMetrics fg = ComputeFreeGridMetrics();

        // In Edit Mode: render crisp fine alignment grid points so user sees exact snapping slots!
        if (editMode_) {
            D2D1_COLOR_F dotCol = lightBackdrop ? D2D1::ColorF(0.15f, 0.25f, 0.45f, 0.35f) : D2D1::ColorF(0.85f, 0.91f, 1.0f, 0.35f);
            D2D1_COLOR_F majorCol = lightBackdrop ? D2D1::ColorF(0.15f, 0.35f, 0.85f, 0.48f) : D2D1::ColorF(0.55f, 0.78f, 1.0f, 0.55f);

            int maxRowsVisible = static_cast<int>(std::ceil((h + scrollY_ - fg.originY) / fg.pitch)) + 2;
            for (int gy = 0; gy <= maxRowsVisible; gy += fg.snapStep) {
                float py = fg.originY + gy * fg.pitch + verticalOffsetDip - scrollY_;
                if (py < kHeaderBottomY + 4.0f || py > h - 8.0f) continue;
                for (int gx = 0; gx <= fg.maxGridCols; gx += fg.snapStep) {
                    float px = fg.originX + gx * fg.pitch;
                    bool isMajor = (gx % 4 == 0 && gy % 4 == 0);
                    solidBrush_->SetColor(isMajor ? majorCol : dotCol);
                    float rad = isMajor ? 2.4f : 1.4f;
                    ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(px, py), rad, rad), solidBrush_.Get());
                }
            }
        }

        // Draw live snap ghost preview box while dragging a sticky note!
        if (dragging_ && dragCardIdx_ >= 0 && dragCardIdx_ < static_cast<int>(pinnedCards_.size())) {
            const auto& dc = pinnedCards_[dragCardIdx_];
            D2D1_RECT_F ghost = GridToRect(dragSnapGridX_, dragSnapGridY_, dc.spanW, dc.spanH, fg);
            ghost.top += verticalOffsetDip - scrollY_;
            ghost.bottom += verticalOffsetDip - scrollY_;

            solidBrush_->SetColor(D2D1::ColorF(0.20f, 0.48f, 0.96f, 0.22f));
            ctx->FillRoundedRectangle(D2D1::RoundedRect(ghost, 4.0f, 4.0f), solidBrush_.Get());
            solidBrush_->SetColor(D2D1::ColorF(0.45f, 0.72f, 1.0f, 0.95f));
            ctx->DrawRoundedRectangle(D2D1::RoundedRect(ghost, 4.0f, 4.0f), solidBrush_.Get(), 2.0f, dashedStroke_.Get());
        }

        if (pinnedCards_.empty() && fontSubtitle_) {
            solidBrush_->SetColor(headerSub);
            const wchar_t* msg = (catalog_ && !catalog_->IsReady())
                ? L"正在准备你的便签桌面…"
                : L"还没有固定常用软件哦～点下方「查看全部软件」，右键或点 ☆ 即可贴到这里";
            ctx->DrawTextW(msg, static_cast<UINT32>(wcslen(msg)), fontSubtitle_.Get(), D2D1::RectF(mx, kHeaderBottomY + 48.0f, w - mx, kHeaderBottomY + 90.0f), solidBrush_.Get());
        }

        auto drawStickyCard = [&](int i, bool isDraggedPass) {
            const auto& card = pinnedCards_[i];
            D2D1_RECT_F tr = card.rect;
            if (isDraggedPass) {
                float cw = card.rect.right - card.rect.left;
                float ch = card.rect.bottom - card.rect.top;
                tr = D2D1::RectF(dragCurLeft_, dragCurTop_, dragCurLeft_ + cw, dragCurTop_ + ch);
            } else {
                tr.top += verticalOffsetDip - scrollY_;
                tr.bottom += verticalOffsetDip - scrollY_;
                if (tr.bottom < kHeaderBottomY || tr.top > h + 24.0f) return;
            }

            bool hov = (!dragging_ && hoveredCard_ == i);
            if (hov && !isDraggedPass) {
                tr.top -= 4.0f;
                tr.bottom -= 4.0f;
            } else if (isDraggedPass) {
                tr.top -= 6.0f;
                tr.bottom -= 6.0f;
            }

            int ci = std::clamp(card.colorIndex, 0, static_cast<int>(PaperTheme::StickyPalette.size()) - 1);
            const auto& spec = PaperTheme::StickyPalette[ci];
            const bool isWide = (card.size == StickySize::Wide);
            const bool isSmallSq = (card.size == StickySize::SmallSquare);
            const bool isHalfWide = (card.size == StickySize::HalfWide);
            const bool isHorizontal = (isWide || isHalfWide);
            const float cardW = tr.right - tr.left;
            const float cardH = tr.bottom - tr.top;

            ID2D1Bitmap1* customImg = nullptr;
            if (card.pin.visualMode == StickyVisualMode::FullImage && !card.pin.customImagePath.empty()) {
                customImg = GetOrCreateCustomImageBitmap(card.pin.customImagePath);
            }
            const bool renderFullImage = (customImg != nullptr);

            // Drop shadow under every sticky note
            float elev = isDraggedPass ? 18.0f : (hov ? 12.0f : 7.0f);
            solidBrush_->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, 1.0f));
            solidBrush_->SetOpacity(isDraggedPass ? 0.34f : 0.24f);
            ctx->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(tr.left + 2.0f, tr.top + elev * 0.65f, tr.right + elev * 0.45f, tr.bottom + elev), 3.0f, 3.0f),
                solidBrush_.Get()
            );
            solidBrush_->SetOpacity(0.20f);
            ctx->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(tr.left + 1.0f, tr.top + 2.0f, tr.right + 2.0f, tr.bottom + 3.0f), 2.0f, 2.0f),
                solidBrush_.Get()
            );
            solidBrush_->SetOpacity(1.0f);

            if (renderFullImage) {
                // Full-Image Mode: aspect-fill image cleanly across entire sticky note!
                D2D1_SIZE_F imgSz = customImg->GetSize();
                ctx->PushAxisAlignedClip(tr, D2D1_ANTIALIAS_MODE_ALIASED);
                if (imgSz.width > 0.0f && imgSz.height > 0.0f) {
                    float scale = std::max(cardW / imgSz.width, cardH / imgSz.height);
                    float dw = imgSz.width * scale;
                    float dh = imgSz.height * scale;
                    float dx = tr.left + (cardW - dw) * 0.5f;
                    float dy = tr.top + (cardH - dh) * 0.5f;
                    ctx->DrawBitmap(customImg, D2D1::RectF(dx, dy, dx + dw, dy + dh), 1.0f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
                }
                ctx->PopAxisAlignedClip();

                // Crisp border around full-image sticky note
                D2D1_COLOR_F imgBorder = (isDraggedPass || hov || editMode_) ? spec.accentBar : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.24f);
                solidBrush_->SetColor(imgBorder);
                ctx->DrawRectangle(
                    D2D1::RectF(tr.left + 0.5f, tr.top + 0.5f, tr.right - 0.5f, tr.bottom - 0.5f),
                    solidBrush_.Get(),
                    (isDraggedPass || hov) ? 2.0f : (editMode_ ? 1.5f : 1.0f)
                );
            } else {
                // Icon / Paper Mode: photographed sticky paper texture + top accent tape
                ID2D1Bitmap1* noteTex = GetOrCreateStickyBitmap(ci, isHorizontal);
                if (noteTex) {
                    ctx->DrawBitmap(noteTex, tr, 1.0f, D2D1_INTERPOLATION_MODE_LINEAR);
                    float barH = (isSmallSq || isHalfWide) ? 2.5f : 3.5f;
                    solidBrush_->SetColor(spec.accentBar);
                    ctx->FillRectangle(D2D1::RectF(tr.left, tr.top, tr.right, tr.top + barH), solidBrush_.Get());

                    D2D1_COLOR_F edgeCol = (isDraggedPass || hov || editMode_) ? spec.accentBar : spec.borderColor;
                    solidBrush_->SetColor(edgeCol);
                    ctx->DrawRectangle(
                        D2D1::RectF(tr.left + 0.5f, tr.top + 0.5f, tr.right - 0.5f, tr.bottom - 0.5f),
                        solidBrush_.Get(),
                        (isDraggedPass || hov) ? 1.8f : (editMode_ ? 1.3f : 1.0f)
                    );
                } else {
                    D2DContext::DrawStickyNote(
                        ctx, factory, solidBrush_.Get(), grain, tr,
                        spec.paperFill, spec.foldCorner, spec.borderColor, spec.accentBar,
                        (isSmallSq || isHalfWide) ? 11.0f : 18.0f,
                        isDraggedPass ? 16.0f : (hov ? 10.0f : 5.5f),
                        hov || isDraggedPass
                    );
                }
            }

            // Prepare display text & resolved font size
            const std::wstring& displayText = card.pin.customLabel.empty() ? card.app->name : card.pin.customLabel;
            const bool showText = card.pin.showText && !displayText.empty();
            const bool bottomLeftText = (card.pin.textPos == StickyTextPos::BottomLeft);

            float defaultFontSize = isSmallSq ? 11.5f : (isHalfWide ? 13.0f : (isWide ? 14.5f : 14.0f));
            float resolvedFontSize = (card.pin.fontSizeDip > 0) ? static_cast<float>(card.pin.fontSizeDip) : defaultFontSize;

            auto drawAppIcon = [&](const D2D1_RECT_F& iconRc) {
                ID2D1Bitmap1* bmp = GetOrCreateAppBitmap(*card.app);
                if (bmp) {
                    ctx->DrawBitmap(bmp, iconRc, 1.0f, D2D1_INTERPOLATION_MODE_LINEAR);
                } else {
                    solidBrush_->SetColor(spec.accentBar);
                    ctx->FillRoundedRectangle(D2D1::RoundedRect(iconRc, 8.0f, 8.0f), solidBrush_.Get());
                    solidBrush_->SetColor(PaperTheme::PaperCard);
                    if (!card.app->name.empty() && fontMonogram_) {
                        ctx->DrawTextW(card.app->name.c_str(), 1, fontMonogram_.Get(), iconRc, solidBrush_.Get());
                    }
                }
            };

            auto drawNoteTitle = [&](const D2D1_RECT_F& textRc, DWRITE_TEXT_ALIGNMENT hAlign, DWRITE_PARAGRAPH_ALIGNMENT vAlign, bool singleLine) {
                IDWriteTextFormat* fmt = GetOrCreateCustomTextFormat(card.pin.fontFamily, resolvedFontSize, hAlign, vAlign, singleLine);
                if (!fmt) return;
                if (renderFullImage) {
                    // Subtle readability scrim behind text over full images
                    float padV = 5.0f;
                    float scrimH = std::min(cardH * 0.55f, std::max(resolvedFontSize * (singleLine ? 1.8f : 2.6f) + padV * 2.0f, 28.0f));
                    D2D1_RECT_F scrimRc = (vAlign == DWRITE_PARAGRAPH_ALIGNMENT_FAR)
                        ? D2D1::RectF(tr.left, std::max(tr.top, tr.bottom - scrimH), tr.right, tr.bottom)
                        : D2D1::RectF(tr.left, std::max(tr.top, textRc.top - 4.0f), tr.right, std::min(tr.bottom, textRc.bottom + 4.0f));
                    solidBrush_->SetColor(D2D1::ColorF(0.05f, 0.07f, 0.11f, 0.56f));
                    ctx->FillRectangle(scrimRc, solidBrush_.Get());

                    // Soft text shadow + crisp white title
                    solidBrush_->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.72f));
                    ctx->DrawTextW(displayText.c_str(), static_cast<UINT32>(displayText.size()), fmt,
                                   D2D1::RectF(textRc.left + 1.0f, textRc.top + 1.0f, textRc.right + 1.0f, textRc.bottom + 1.0f),
                                   solidBrush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
                    solidBrush_->SetColor(D2D1::ColorF(0.99f, 0.99f, 0.98f, 1.0f));
                    ctx->DrawTextW(displayText.c_str(), static_cast<UINT32>(displayText.size()), fmt, textRc, solidBrush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
                } else {
                    solidBrush_->SetColor(PaperTheme::InkPrimary);
                    ctx->DrawTextW(displayText.c_str(), static_cast<UINT32>(displayText.size()), fmt, textRc, solidBrush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
                }
            };

            if (renderFullImage) {
                // Full-Image Mode: only draw optional text (no icon clutter!)
                if (showText) {
                    float padX = isSmallSq ? 6.0f : 12.0f;
                    float padB = isSmallSq ? 5.0f : 9.0f;
                    if (bottomLeftText || isSmallSq || isHalfWide) {
                        D2D1_RECT_F textRc = D2D1::RectF(tr.left + padX, tr.top + 6.0f, tr.right - padX, tr.bottom - padB);
                        drawNoteTitle(textRc, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_FAR, isSmallSq || isHalfWide);
                    } else {
                        D2D1_RECT_F textRc = D2D1::RectF(tr.left + padX, tr.bottom - std::min(cardH * 0.42f, resolvedFontSize * 2.5f + 12.0f), tr.right - padX, tr.bottom - padB);
                        drawNoteTitle(textRc, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_FAR, false);
                    }
                }
            } else {
                // Icon Mode across all 4 sizes (0.5x0.5, 1x0.5, 1x1, 2x1) & both text positions
                if (!showText) {
                    // Clean icon-only layout: icon perfectly centered
                    float iconSize = std::clamp(std::min(cardW, cardH) * 0.50f, 26.0f, 68.0f);
                    float cx = (tr.left + tr.right) * 0.5f;
                    float cy = (tr.top + tr.bottom) * 0.5f + 1.0f;
                    drawAppIcon(D2D1::RectF(cx - iconSize * 0.5f, cy - iconSize * 0.5f, cx + iconSize * 0.5f, cy + iconSize * 0.5f));
                } else if (bottomLeftText) {
                    // Bottom-Left Text layout: icon centered above, text anchored at bottom-left
                    float padX = isSmallSq ? 6.0f : 12.0f;
                    float padB = isSmallSq ? 5.0f : 9.0f;
                    float textBandH = std::min(cardH * 0.42f, resolvedFontSize * (isSmallSq || isHalfWide ? 1.35f : 1.75f) + 6.0f);
                    float availIconH = std::max(20.0f, cardH - textBandH - 10.0f);
                    float iconSize = std::clamp(std::min(cardW * 0.46f, availIconH * 0.72f), 20.0f, 56.0f);
                    float cx = (tr.left + tr.right) * 0.5f;
                    float iconTop = tr.top + 5.0f + std::max(0.0f, (availIconH - iconSize) * 0.5f);
                    drawAppIcon(D2D1::RectF(cx - iconSize * 0.5f, iconTop, cx + iconSize * 0.5f, iconTop + iconSize));

                    D2D1_RECT_F textRc = D2D1::RectF(tr.left + padX, tr.bottom - padB - textBandH, tr.right - padX, tr.bottom - padB);
                    drawNoteTitle(textRc, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_FAR, isSmallSq || isHalfWide);
                } else if (isSmallSq) {
                    // 0.5x0.5 Compact Square default layout: centered icon + compact bottom centered label
                    float textBandH = std::min(cardH * 0.36f, resolvedFontSize * 1.35f + 4.0f);
                    float availH = std::max(20.0f, cardH - textBandH - 8.0f);
                    float iconSize = std::clamp(availH * 0.72f, 22.0f, 40.0f);
                    float cx = (tr.left + tr.right) * 0.5f;
                    float iconTop = tr.top + 6.0f + std::max(0.0f, (availH - iconSize) * 0.5f);
                    drawAppIcon(D2D1::RectF(cx - iconSize * 0.5f, iconTop, cx + iconSize * 0.5f, iconTop + iconSize));

                    D2D1_RECT_F textRc = D2D1::RectF(tr.left + 5.0f, tr.bottom - textBandH - 4.0f, tr.right - 5.0f, tr.bottom - 4.0f);
                    drawNoteTitle(textRc, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_FAR, true);
                } else if (isHalfWide) {
                    // 1x0.5 Compact Horizontal default layout: left icon + right vertically centered title
                    float iconSize = std::clamp(cardH * 0.52f, 24.0f, 42.0f);
                    float iconX = tr.left + 12.0f;
                    float iconY = tr.top + (cardH - iconSize) * 0.5f + 1.0f;
                    drawAppIcon(D2D1::RectF(iconX, iconY, iconX + iconSize, iconY + iconSize));

                    D2D1_RECT_F textRc = D2D1::RectF(iconX + iconSize + 10.0f, tr.top + 6.0f, tr.right - 10.0f, tr.bottom - 5.0f);
                    drawNoteTitle(textRc, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, true);
                } else if (isWide) {
                    // 2x1 Classic Wide default layout
                    float iconSize = std::clamp(cardH * 0.34f, 36.0f, 60.0f);
                    float iconY = tr.top + (cardH - iconSize) * 0.5f + 2.0f;
                    D2D1_RECT_F iconRc = D2D1::RectF(tr.left + 24.0f, iconY, tr.left + 24.0f + iconSize, iconY + iconSize);
                    drawAppIcon(iconRc);

                    float textLeft = iconRc.right + 18.0f;
                    float titleBottom = std::min(tr.bottom - 26.0f, iconY + std::max(40.0f, resolvedFontSize * 2.4f));
                    drawNoteTitle(D2D1::RectF(textLeft, iconY + 2.0f, tr.right - 22.0f, titleBottom),
                                  DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, false);
                    if (fontStickySub_ && titleBottom + 14.0f < tr.bottom - 8.0f) {
                        solidBrush_->SetColor(PaperTheme::InkSecondary);
                        const auto& sub = card.app->groupName;
                        ctx->DrawTextW(
                            sub.c_str(),
                            static_cast<UINT32>(sub.size()),
                            fontStickySub_.Get(),
                            D2D1::RectF(textLeft, titleBottom + 2.0f, tr.right - 24.0f, tr.bottom - 10.0f),
                            solidBrush_.Get(),
                            D2D1_DRAW_TEXT_OPTIONS_CLIP
                        );
                    }
                } else {
                    // 1x1 Classic Square default layout
                    float iconSize = std::clamp(cardH * 0.32f, 34.0f, 60.0f);
                    float cx = (tr.left + tr.right) * 0.5f;
                    float iconTop = tr.top + std::max(18.0f, cardH * 0.16f);
                    D2D1_RECT_F iconRc = D2D1::RectF(cx - iconSize * 0.5f, iconTop, cx + iconSize * 0.5f, iconTop + iconSize);
                    drawAppIcon(iconRc);

                    drawNoteTitle(D2D1::RectF(tr.left + 12.0f, iconRc.bottom + 10.0f, tr.right - 12.0f, tr.bottom - 10.0f),
                                  DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR, false);
                }
            }

            // Edit Mode badges: quick '×' unpin button + size indicator
            if (editMode_ && !isDraggedPass) {
                float unpinSz = (cardW < 95.0f) ? 18.0f : 22.0f;
                float unpinPad = (cardW < 95.0f) ? 4.0f : 6.0f;
                D2D1_RECT_F ur = D2D1::RectF(tr.right - unpinPad - unpinSz, tr.top + unpinPad + 2.0f, tr.right - unpinPad, tr.top + unpinPad + 2.0f + unpinSz);
                bool uHov = (hov && hoveredPinBtn_);
                solidBrush_->SetColor(uHov ? PaperTheme::DangerInk : D2D1::ColorF(0.10f, 0.13f, 0.18f, renderFullImage ? 0.62f : 0.22f));
                ctx->FillRoundedRectangle(D2D1::RoundedRect(ur, 5.0f, 5.0f), solidBrush_.Get());
                solidBrush_->SetColor((uHov || renderFullImage) ? D2D1::ColorF(1, 1, 1, 1) : PaperTheme::InkPrimary);
                if (fontSmallBadge_) {
                    ctx->DrawTextW(L"✕", 1, fontSmallBadge_.Get(), ur, solidBrush_.Get());
                }

                const wchar_t* szTag = StickySizeBadgeText(card.size);
                float badgeW = isSmallSq ? 46.0f : (isHalfWide ? 38.0f : 32.0f);
                float badgePad = (cardW < 95.0f) ? 4.0f : 8.0f;
                D2D1_RECT_F badgeRc = D2D1::RectF(tr.left + badgePad, tr.top + badgePad + 2.0f, tr.left + badgePad + badgeW, tr.top + badgePad + 18.0f);
                solidBrush_->SetColor(D2D1::ColorF(0.10f, 0.13f, 0.18f, renderFullImage ? 0.56f : 0.12f));
                ctx->FillRoundedRectangle(D2D1::RoundedRect(badgeRc, 4.0f, 4.0f), solidBrush_.Get());
                solidBrush_->SetColor(renderFullImage ? D2D1::ColorF(1, 1, 1, 0.96f) : PaperTheme::InkSecondary);
                if (fontSmallBadge_) {
                    ctx->DrawTextW(szTag, static_cast<UINT32>(wcslen(szTag)), fontSmallBadge_.Get(), badgeRc, solidBrush_.Get());
                }
            }
        };

        // Draw non-dragged notes first, then dragged note on top!
        for (int i = 0; i < static_cast<int>(pinnedCards_.size()); ++i) {
            if (dragging_ && i == dragCardIdx_) continue;
            drawStickyCard(i, false);
        }
        if (dragging_ && dragCardIdx_ >= 0 && dragCardIdx_ < static_cast<int>(pinnedCards_.size())) {
            drawStickyCard(dragCardIdx_, true);
        }

        // Win8.1-style bottom "↓ 查看全部软件与文件夹" button (hidden during drag)
        if (!editMode_) {
            D2D1_RECT_F fb = GetLayerFooterBtnRect();
            fb.top += verticalOffsetDip;
            fb.bottom += verticalOffsetDip;
            bool hov = (hoveredHeaderBtn_ == 8);
            D2DContext::DrawFastPaperShadow(ctx, solidBrush_.Get(), fb, 18.0f, 6.0f, 1.1f);
            fillOpaquePaperCard(
                D2D1::RoundedRect(fb, 18.0f, 18.0f),
                hov ? realCottonHoverBrush_.Get() : realCottonCardBrush_.Get(),
                hov ? PaperTheme::PaperActivePill : PaperTheme::PaperCard,
                hov ? PaperTheme::AccentPen : PaperTheme::EdgeStrong,
                hov ? 1.4f : 1.0f
            );
            solidBrush_->SetColor(hov ? PaperTheme::AccentPen : PaperTheme::InkPrimary);
            if (fontTab_) {
                ctx->DrawTextW(L"↓  查看全部软件与文件夹", 12, fontTab_.Get(), fb, solidBrush_.Get());
            }
        }
    } else {
        // --- LAYER 1 (AllApps) & Search Results: 100% Opaque Slim Paper Strips grouped by folder ---
        if (!isSearching) {
            D2D1_RECT_F backBtn = GetLayerFooterBtnRect();
            backBtn.top += verticalOffsetDip;
            backBtn.bottom += verticalOffsetDip;
            bool hov = (hoveredHeaderBtn_ == 8);
            D2DContext::DrawFastPaperShadow(ctx, solidBrush_.Get(), backBtn, 8.0f, 4.5f, 0.95f);
            fillOpaquePaperCard(
                D2D1::RoundedRect(backBtn, 8.0f, 8.0f),
                hov ? realCottonHoverBrush_.Get() : realCottonCardBrush_.Get(),
                hov ? PaperTheme::PaperActivePill : PaperTheme::PaperCard,
                hov ? PaperTheme::AccentPen : PaperTheme::EdgeStrong
            );
            solidBrush_->SetColor(hov ? PaperTheme::AccentPen : PaperTheme::InkPrimary);
            if (fontBtn_) {
                ctx->DrawTextW(L"↑  返回常用便签墙", 10, fontBtn_.Get(), backBtn, solidBrush_.Get());
            }
        }

        for (const auto& gh : groupHeaders_) {
            float y = gh.y + verticalOffsetDip - scrollY_;
            if (y + 32.0f < kHeaderBottomY || y > h + 20.0f) continue;

            solidBrush_->SetColor(lightBackdrop ? PaperTheme::AccentPen : HexColor(0x60A5FA));
            ctx->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(gh.left, y + 7.0f, gh.left + 4.0f, y + 21.0f), 2.0f, 2.0f), solidBrush_.Get());

            solidBrush_->SetColor(headerInk);
            if (fontGroup_) {
                ctx->DrawTextW(gh.title.c_str(), static_cast<UINT32>(gh.title.size()), fontGroup_.Get(), D2D1::RectF(gh.left + 12.0f, y, gh.right, y + 26.0f), solidBrush_.Get());
            }

            solidBrush_->SetColor(ruleCol);
            ctx->DrawLine(D2D1::Point2F(gh.left, y + 27.5f), D2D1::Point2F(gh.right, y + 27.5f), solidBrush_.Get(), 1.0f);
        }

        for (int i = 0; i < static_cast<int>(stripItems_.size()); ++i) {
            const auto& item = stripItems_[i];
            D2D1_RECT_F sr = item.rect;
            sr.top += verticalOffsetDip - scrollY_;
            sr.bottom += verticalOffsetDip - scrollY_;
            if (sr.bottom < kHeaderBottomY || sr.top > h + 16.0f) continue;

            bool hov = (hoveredCard_ == i);
            D2D1_COLOR_F accent = PaperTheme::TileAccentFor(item.app->groupName + item.app->name);

            if (hov) {
                sr.top -= 2.0f;
                sr.bottom -= 2.0f;
            }

            solidBrush_->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, 1.0f));
            solidBrush_->SetOpacity(hov ? 0.24f : 0.16f);
            ctx->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(sr.left + 1.0f, sr.top + (hov ? 4.0f : 2.5f), sr.right + 2.0f, sr.bottom + (hov ? 5.0f : 3.0f)), 5.0f, 5.0f),
                solidBrush_.Get()
            );
            solidBrush_->SetOpacity(1.0f);

            fillOpaquePaperCard(
                D2D1::RoundedRect(sr, 5.0f, 5.0f),
                hov ? realCottonHoverBrush_.Get() : realCottonCardBrush_.Get(),
                hov ? PaperTheme::PaperCardHover : PaperTheme::PaperCard,
                hov ? accent : PaperTheme::EdgeHairline,
                hov ? 1.4f : 1.0f
            );

            solidBrush_->SetColor(accent);
            ctx->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(sr.left + 0.5f, sr.top + 0.5f, sr.left + 6.0f, sr.bottom - 0.5f), 2.5f, 2.5f),
                solidBrush_.Get()
            );

            float cy = (sr.top + sr.bottom) * 0.5f;
            D2D1_RECT_F iconRc = D2D1::RectF(sr.left + 14.0f, cy - 12.0f, sr.left + 38.0f, cy + 12.0f);
            ID2D1Bitmap1* bmp = GetOrCreateAppBitmap(*item.app);
            if (bmp) {
                ctx->DrawBitmap(bmp, iconRc, 1.0f, D2D1_INTERPOLATION_MODE_LINEAR);
            } else {
                solidBrush_->SetColor(accent);
                ctx->FillRoundedRectangle(D2D1::RoundedRect(iconRc, 5.0f, 5.0f), solidBrush_.Get());
            }

            solidBrush_->SetColor(PaperTheme::InkPrimary);
            if (fontStrip_) {
                ctx->DrawTextW(
                    item.app->name.c_str(),
                    static_cast<UINT32>(item.app->name.size()),
                    fontStrip_.Get(),
                    D2D1::RectF(iconRc.right + 10.0f, sr.top, sr.right - 38.0f, sr.bottom),
                    solidBrush_.Get()
                );
            }

            if (item.isPinned || hov) {
                D2D1_RECT_F pr = item.pinBtnRect;
                pr.top += verticalOffsetDip - scrollY_ - (hov ? 2.0f : 0.0f);
                pr.bottom += verticalOffsetDip - scrollY_ - (hov ? 2.0f : 0.0f);

                bool pinHov = (hov && hoveredPinBtn_);
                if (pinHov) {
                    solidBrush_->SetColor(PaperTheme::PaperActivePill);
                    ctx->FillRoundedRectangle(D2D1::RoundedRect(pr, 5.0f, 5.0f), solidBrush_.Get());
                }

                solidBrush_->SetColor(item.isPinned ? PaperTheme::AccentPen : PaperTheme::InkMuted);
                const wchar_t* glyph = item.isPinned ? L"★" : L"☆";
                if (fontBtn_) {
                    ctx->DrawTextW(glyph, 1, fontBtn_.Get(), pr, solidBrush_.Get());
                }
            }
        }

        if (stripItems_.empty() && fontSubtitle_) {
            solidBrush_->SetColor(headerSub);
            ctx->DrawTextW(L"没有找到匹配的软件", 9, fontSubtitle_.Get(), D2D1::RectF(mx, kHeaderBottomY + 40.0f, w - mx, kHeaderBottomY + 80.0f), solidBrush_.Get());
        }
    }

    // Minimalist scrollbar thumb
    float viewH = h - kHeaderBottomY - 16.0f;
    float totalH = std::max(0.0f, contentBottomY_ - kHeaderBottomY);
    if (totalH > viewH && viewH > 40.0f) {
        float maxScroll = totalH - viewH;
        float thumbH = std::max(36.0f, viewH * (viewH / totalH));
        float thumbY = kHeaderBottomY + 8.0f + (scrollY_ / maxScroll) * (viewH - thumbH);
        float barX = w - std::max(14.0f, mx * 0.45f);
        solidBrush_->SetColor(lightBackdrop ? D2D1::ColorF(0.2f, 0.25f, 0.35f, 0.42f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.45f));
        ctx->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(barX, thumbY, barX + 5.0f, thumbY + thumbH), 2.5f, 2.5f), solidBrush_.Get());
    }

    ctx->PopAxisAlignedClip();
}

void StartScreenWindow::ShowPinnedContextMenu(int idx, POINT screenPt) {
    if (idx < 0 || idx >= static_cast<int>(pinnedCards_.size())) return;
    const auto card = pinnedCards_[idx];

    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    AppendMenuW(menu, MF_STRING, PM_LAUNCH, L"启动");
    AppendMenuW(menu, MF_STRING, PM_LAUNCH_ADMIN, L"以管理员身份运行");
    AppendMenuW(menu, MF_STRING, PM_EDIT_NOTE, L"便签编辑器…（图片 / 字体 / 位置）");
    if (!settings_.hideEditLayoutEntry || editMode_) {
        AppendMenuW(menu, MF_STRING, PM_TOGGLE_EDIT, editMode_ ? L"退出编辑布局模式" : L"进入编辑布局模式（拖动换位）");
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    HMENU sizeMenu = CreatePopupMenu();
    AppendMenuW(sizeMenu, MF_STRING | (card.size == StickySize::SmallSquare ? MF_CHECKED : 0), PM_SIZE_SMALL_SQ,  L"0.5×0.5 小方便签");
    AppendMenuW(sizeMenu, MF_STRING | (card.size == StickySize::HalfWide    ? MF_CHECKED : 0), PM_SIZE_HALF_WIDE, L"1×0.5 扁长便签");
    AppendMenuW(sizeMenu, MF_STRING | (card.size == StickySize::Square      ? MF_CHECKED : 0), PM_SIZE_SQUARE,    L"1×1 正方形便签");
    AppendMenuW(sizeMenu, MF_STRING | (card.size == StickySize::Wide        ? MF_CHECKED : 0), PM_SIZE_WIDE,      L"2×1 长方形宽便签");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(sizeMenu), L"调整便签尺寸");

    HMENU colorMenu = CreatePopupMenu();
    for (int c = 0; c < static_cast<int>(PaperTheme::StickyPalette.size()); ++c) {
        UINT cf = MF_STRING | (card.colorIndex == c ? MF_CHECKED : 0);
        AppendMenuW(colorMenu, cf, PM_COLOR_BASE + c, PaperTheme::StickyPalette[c].label);
    }
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(colorMenu), L"更换便签纸色");

    if (!card.app->shortcutPath.empty()) {
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, PM_OPEN_FOLDER, L"打开快捷方式所在位置");
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, PM_UNPIN, L"从开始屏幕取消固定");

    menuOpen_ = true;
    UINT cmd = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, screenPt.x, screenPt.y, hwnd_, nullptr);
    DestroyMenu(menu);
    menuOpen_ = false;

    auto fg = ComputeFreeGridMetrics();
    if (cmd == PM_LAUNCH) {
        Close();
        AppCatalog::LaunchApp(*card.app);
    } else if (cmd == PM_LAUNCH_ADMIN) {
        Close();
        AppCatalog::LaunchAppAsAdmin(*card.app);
    } else if (cmd == PM_EDIT_NOTE) {
        if (onOpenNoteEditor) {
            const PinnedStickyItem* latest = pinsStore_.FindPin(card.app->id);
            onOpenNoteEditor(latest ? *latest : card.pin, card.app->name);
        }
    } else if (cmd == PM_TOGGLE_EDIT) {
        SetEditMode(!editMode_);
    } else if (cmd == PM_SIZE_SMALL_SQ) {
        pinsStore_.SetPinSize(card.app->id, StickySize::SmallSquare, fg.maxGridCols);
        RebuildLayout();
        Render();
    } else if (cmd == PM_SIZE_HALF_WIDE) {
        pinsStore_.SetPinSize(card.app->id, StickySize::HalfWide, fg.maxGridCols);
        RebuildLayout();
        Render();
    } else if (cmd == PM_SIZE_SQUARE) {
        pinsStore_.SetPinSize(card.app->id, StickySize::Square, fg.maxGridCols);
        RebuildLayout();
        Render();
    } else if (cmd == PM_SIZE_WIDE) {
        pinsStore_.SetPinSize(card.app->id, StickySize::Wide, fg.maxGridCols);
        RebuildLayout();
        Render();
    } else if (cmd >= PM_COLOR_BASE && cmd < PM_COLOR_BASE + PaperTheme::StickyPalette.size()) {
        pinsStore_.SetPinColor(card.app->id, static_cast<int>(cmd - PM_COLOR_BASE));
        RebuildLayout();
        Render();
    } else if (cmd == PM_OPEN_FOLDER) {
        Close();
        AppCatalog::OpenShortcutLocation(*card.app);
    } else if (cmd == PM_UNPIN) {
        pinsStore_.UnpinApp(card.app->id);
        hoveredCard_ = -1;
        RebuildLayout();
        Render();
    }
}

void StartScreenWindow::ShowStripContextMenu(int idx, POINT screenPt) {
    if (idx < 0 || idx >= static_cast<int>(stripItems_.size())) return;
    const auto item = stripItems_[idx];

    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    AppendMenuW(menu, MF_STRING, PM_LAUNCH, L"启动");
    AppendMenuW(menu, MF_STRING, PM_LAUNCH_ADMIN, L"以管理员身份运行");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    if (item.isPinned) {
        AppendMenuW(menu, MF_STRING, PM_UNPIN, L"从第一层取消固定");
    } else {
        HMENU pinSub = CreatePopupMenu();
        AppendMenuW(pinSub, MF_STRING, PM_PIN_SMALL_SQ,  L"0.5×0.5 小方便签");
        AppendMenuW(pinSub, MF_STRING, PM_PIN_HALF_WIDE, L"1×0.5 扁长便签");
        AppendMenuW(pinSub, MF_STRING, PM_PIN_SQUARE,    L"1×1 正方形便签");
        AppendMenuW(pinSub, MF_STRING, PM_PIN_WIDE,      L"2×1 长方形宽便签");
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(pinSub), L"固定到第一层");
    }

    if (!item.app->shortcutPath.empty()) {
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, PM_OPEN_FOLDER, L"打开快捷方式所在位置");
    }

    menuOpen_ = true;
    UINT cmd = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, screenPt.x, screenPt.y, hwnd_, nullptr);
    DestroyMenu(menu);
    menuOpen_ = false;

    auto fg = ComputeFreeGridMetrics();
    if (cmd == PM_LAUNCH) {
        Close();
        AppCatalog::LaunchApp(*item.app);
    } else if (cmd == PM_LAUNCH_ADMIN) {
        Close();
        AppCatalog::LaunchAppAsAdmin(*item.app);
    } else if (cmd == PM_PIN_SMALL_SQ) {
        pinsStore_.PinApp(item.app->id, StickySize::SmallSquare, PaperTheme::DefaultStickyColorFor(item.app->name), fg.maxGridCols);
        RebuildLayout();
        Render();
    } else if (cmd == PM_PIN_HALF_WIDE) {
        pinsStore_.PinApp(item.app->id, StickySize::HalfWide, PaperTheme::DefaultStickyColorFor(item.app->name), fg.maxGridCols);
        RebuildLayout();
        Render();
    } else if (cmd == PM_PIN_SQUARE) {
        pinsStore_.PinApp(item.app->id, StickySize::Square, PaperTheme::DefaultStickyColorFor(item.app->name), fg.maxGridCols);
        RebuildLayout();
        Render();
    } else if (cmd == PM_PIN_WIDE) {
        pinsStore_.PinApp(item.app->id, StickySize::Wide, PaperTheme::DefaultStickyColorFor(item.app->name), fg.maxGridCols);
        RebuildLayout();
        Render();
    } else if (cmd == PM_UNPIN) {
        pinsStore_.UnpinApp(item.app->id);
        RebuildLayout();
        Render();
    } else if (cmd == PM_OPEN_FOLDER) {
        Close();
        AppCatalog::OpenShortcutLocation(*item.app);
    }
}

void StartScreenWindow::ShowPowerMenu(POINT screenPt) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    AppendMenuW(menu, MF_STRING, SP_SLEEP, L"睡眠");
    AppendMenuW(menu, MF_STRING, SP_RESTART, L"重启");
    AppendMenuW(menu, MF_STRING, SP_SHUTDOWN, L"关机");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, SP_LOCK, L"锁定");
    AppendMenuW(menu, MF_STRING, SP_SIGNOUT, L"注销");
    if (onExitShell) {
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, SP_EXIT_SHELL, L"退出 PaperShell（恢复任务栏）");
    }

    menuOpen_ = true;
    UINT cmd = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTALIGN | TPM_TOPALIGN, screenPt.x, screenPt.y, hwnd_, nullptr);
    DestroyMenu(menu);
    menuOpen_ = false;

    switch (cmd) {
    case SP_LOCK:
        Close();
        LockWorkStation();
        break;
    case SP_SIGNOUT:
        Close();
        ExitWindowsEx(EWX_LOGOFF, 0);
        break;
    case SP_SLEEP:
        Close();
        SetSuspendState(FALSE, FALSE, FALSE);
        break;
    case SP_RESTART:
        Close();
        ShellExecuteW(nullptr, L"open", L"shutdown.exe", L"/r /t 0", nullptr, SW_HIDE);
        break;
    case SP_SHUTDOWN:
        Close();
        ShellExecuteW(nullptr, L"open", L"shutdown.exe", L"/s /t 0", nullptr, SW_HIDE);
        break;
    case SP_EXIT_SHELL:
        Close();
        if (onExitShell) onExitShell();
        break;
    default:
        break;
    }
}

LRESULT CALLBACK StartScreenWindow::SearchHostProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    StartScreenWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<StartScreenWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<StartScreenWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self) {
        if (msg == WM_CTLCOLOREDIT) {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            SetTextColor(hdc, RGB(27, 36, 50));
            SetBkColor(hdc, RGB(252, 251, 250));
            return reinterpret_cast<LRESULT>(self->searchBgBrush_);
        }
        if (msg == WM_COMMAND && LOWORD(wParam) == kEditCtrlId && HIWORD(wParam) == EN_CHANGE) {
            int len = GetWindowTextLengthW(self->searchEditHwnd_);
            std::wstring text(len + 1, L'\0');
            GetWindowTextW(self->searchEditHwnd_, text.data(), len + 1);
            text.resize(wcslen(text.c_str()));
            if (text != self->searchQuery_) {
                self->searchQuery_ = std::move(text);
                self->scrollY_ = 0.0f;
                self->scrollTargetY_ = 0.0f;
                self->hoveredCard_ = -1;
                self->RebuildLayout();
                self->Render();
            }
            return 0;
        }
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK StartScreenWindow::SearchEditSubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* self = reinterpret_cast<StartScreenWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self && msg == WM_KEYDOWN) {
        if (wParam == VK_ESCAPE) {
            self->Close();
            return 0;
        }
        if (wParam == VK_RETURN) {
            if (!self->searchQuery_.empty() || self->activeLayer_ == LayerMode::AllApps) {
                if (!self->stripItems_.empty()) {
                    auto app = self->stripItems_[0].app;
                    self->Close();
                    AppCatalog::LaunchApp(*app);
                }
            } else if (!self->pinnedCards_.empty()) {
                auto app = self->pinnedCards_[0].app;
                self->Close();
                AppCatalog::LaunchApp(*app);
            }
            return 0;
        }
    }
    return self && self->origEditProc_
        ? CallWindowProcW(self->origEditProc_, hwnd, msg, wParam, lParam)
        : DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK StartScreenWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    StartScreenWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<StartScreenWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<StartScreenWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self) return self->HandleMessage(msg, wParam, lParam);
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT StartScreenWindow::HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_MOUSEWHEEL: {
        int delta = GET_WHEEL_DELTA_WPARAM(wParam);
        float viewH = surface_.DipHeight() - kHeaderBottomY - 16.0f;
        float totalH = std::max(0.0f, contentBottomY_ - kHeaderBottomY);
        float maxScroll = std::max(0.0f, totalH - viewH);
        scrollTargetY_ = std::clamp(scrollTargetY_ - (delta / 120.0f) * 110.0f, 0.0f, maxScroll);
        RequestAnimFrame();
        return 0;
    }

    case WM_SETCURSOR:
        if (LOWORD(lParam) == HTCLIENT && editMode_ && (dragging_ || (hoveredCard_ >= 0 && !hoveredPinBtn_))) {
            SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
            return TRUE;
        }
        break;

    case WM_LBUTTONDOWN: {
        if (animating_) return 0;
        if (editMode_ && activeLayer_ == LayerMode::Pinned && searchQuery_.empty()) {
            float scale = 96.0f / surface_.Dpi();
            float x = GET_X_LPARAM(lParam) * scale;
            float y = GET_Y_LPARAM(lParam) * scale;

            bool onUnpin = false;
            int idx = HitTestPinned(x, y, &onUnpin);
            if (idx >= 0 && !onUnpin) {
                const auto& card = pinnedCards_[idx];
                dragging_ = true;
                dragCardIdx_ = idx;
                dragAppId_ = card.app->id;
                dragCurLeft_ = card.rect.left;
                dragCurTop_ = card.rect.top - scrollY_;
                dragGrabOffsetX_ = x - dragCurLeft_;
                dragGrabOffsetY_ = y - dragCurTop_;
                dragSnapGridX_ = card.gridX;
                dragSnapGridY_ = card.gridY;
                SetCapture(hwnd_);
                Render();
                return 0;
            }
        }
        return 0;
    }

    case WM_MOUSEMOVE: {
        if (animating_) return 0;
        float scale = 96.0f / surface_.Dpi();
        float x = GET_X_LPARAM(lParam) * scale;
        float y = GET_Y_LPARAM(lParam) * scale;

        if (dragging_ && dragCardIdx_ >= 0 && dragCardIdx_ < static_cast<int>(pinnedCards_.size())) {
            const auto& card = pinnedCards_[dragCardIdx_];
            dragCurLeft_ = x - dragGrabOffsetX_;
            dragCurTop_ = y - dragGrabOffsetY_;

            // Compute snapped fine-grid target coordinates live
            FreeGridMetrics fg = ComputeFreeGridMetrics();
            float contentLeft = dragCurLeft_;
            float contentTop = dragCurTop_ + scrollY_;
            int rawGX = static_cast<int>(std::lround((contentLeft - fg.originX) / fg.pitch));
            int rawGY = static_cast<int>(std::lround((contentTop - fg.originY) / fg.pitch));

            int step = std::max(1, fg.snapStep);
            int snappedX = static_cast<int>(std::lround(static_cast<float>(rawGX) / step)) * step;
            int snappedY = static_cast<int>(std::lround(static_cast<float>(rawGY) / step)) * step;

            dragSnapGridX_ = std::clamp(snappedX, 0, std::max(0, fg.maxGridCols - card.spanW));
            dragSnapGridY_ = std::max(0, snappedY);

            Render();
            return 0;
        }

        int hBtn = 0;
        if (HitTestRect(GetTabPinnedRect(), x, y)) hBtn = 1;
        else if (HitTestRect(GetTabAllAppsRect(), x, y)) hBtn = 2;
        else if (ShouldShowEditButton() && HitTestRect(GetEditModeBtnRect(), x, y)) hBtn = 3;
        else if (HitTestRect(GetSettingsBtnRect(), x, y)) hBtn = 4;
        else if (HitTestRect(GetExplorerBtnRect(), x, y)) hBtn = 5;
        else if (HitTestRect(GetPowerBtnRect(), x, y)) hBtn = 6;
        else if (HitTestRect(GetCloseBtnRect(), x, y)) hBtn = 7;
        else if (!editMode_ && searchQuery_.empty() && HitTestRect(GetLayerFooterBtnRect(), x, y)) hBtn = 8;

        int card = -1;
        bool onPin = false;
        if (hBtn == 0) {
            if (activeLayer_ == LayerMode::Pinned && searchQuery_.empty()) {
                card = HitTestPinned(x, y, &onPin);
            } else {
                card = HitTestStrip(x, y, &onPin);
            }
        }

        if (hBtn != hoveredHeaderBtn_ || card != hoveredCard_ || onPin != hoveredPinBtn_) {
            hoveredHeaderBtn_ = hBtn;
            hoveredCard_ = card;
            hoveredPinBtn_ = onPin;
            Render();
        }
        return 0;
    }

    case WM_LBUTTONUP: {
        if (animating_) return 0;

        if (dragging_) {
            ReleaseCapture();
            std::wstring movedId = dragAppId_;
            int targetX = dragSnapGridX_;
            int targetY = dragSnapGridY_;
            dragging_ = false;
            dragCardIdx_ = -1;
            dragAppId_.clear();

            FreeGridMetrics fg = ComputeFreeGridMetrics();
            pinsStore_.MovePinToGrid(movedId, targetX, targetY, fg.maxGridCols, fg.snapStep);
            RebuildLayout();
            Render();
            return 0;
        }

        float scale = 96.0f / surface_.Dpi();
        float x = GET_X_LPARAM(lParam) * scale;
        float y = GET_Y_LPARAM(lParam) * scale;

        if (HitTestRect(GetTabPinnedRect(), x, y)) {
            SwitchLayer(LayerMode::Pinned);
            return 0;
        }
        if (HitTestRect(GetTabAllAppsRect(), x, y)) {
            SwitchLayer(LayerMode::AllApps);
            return 0;
        }
        if (ShouldShowEditButton() && HitTestRect(GetEditModeBtnRect(), x, y)) {
            SetEditMode(!editMode_);
            return 0;
        }
        if (HitTestRect(GetSettingsBtnRect(), x, y)) {
            Close();
            if (onOpenSettings) onOpenSettings();
            return 0;
        }
        if (HitTestRect(GetExplorerBtnRect(), x, y)) {
            Close();
            if (onOpenFileExplorer) onOpenFileExplorer();
            return 0;
        }
        if (HitTestRect(GetPowerBtnRect(), x, y)) {
            POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            ClientToScreen(hwnd_, &pt);
            ShowPowerMenu(pt);
            return 0;
        }
        if (HitTestRect(GetCloseBtnRect(), x, y)) {
            Close();
            return 0;
        }
        if (!editMode_ && HitTestRect(GetSearchBoxRect(), x, y)) {
            ShowSearchOverlay(true);
            return 0;
        }
        if (!editMode_ && searchQuery_.empty() && HitTestRect(GetLayerFooterBtnRect(), x, y)) {
            SwitchLayer(activeLayer_ == LayerMode::Pinned ? LayerMode::AllApps : LayerMode::Pinned);
            return 0;
        }

        if (activeLayer_ == LayerMode::Pinned && searchQuery_.empty()) {
            bool onUnpin = false;
            int idx = HitTestPinned(x, y, &onUnpin);
            if (idx >= 0) {
                if (editMode_ && onUnpin) {
                    pinsStore_.UnpinApp(pinnedCards_[idx].app->id);
                    hoveredCard_ = -1;
                    RebuildLayout();
                    Render();
                } else if (!editMode_) {
                    auto app = pinnedCards_[idx].app;
                    Close();
                    AppCatalog::LaunchApp(*app);
                }
                return 0;
            }
        } else {
            bool onPin = false;
            int idx = HitTestStrip(x, y, &onPin);
            if (idx >= 0) {
                auto app = stripItems_[idx].app;
                if (onPin) {
                    auto fg = ComputeFreeGridMetrics();
                    if (pinsStore_.IsPinned(app->id)) {
                        pinsStore_.UnpinApp(app->id);
                    } else {
                        pinsStore_.PinApp(app->id, StickySize::Square, PaperTheme::DefaultStickyColorFor(app->name), fg.maxGridCols);
                    }
                    RebuildLayout();
                    Render();
                } else {
                    Close();
                    AppCatalog::LaunchApp(*app);
                }
                return 0;
            }
        }

        if (y > kHeaderBottomY && !editMode_) {
            Close();
        }
        return 0;
    }

    case WM_RBUTTONUP: {
        if (animating_ || dragging_) return 0;
        float scale = 96.0f / surface_.Dpi();
        float x = GET_X_LPARAM(lParam) * scale;
        float y = GET_Y_LPARAM(lParam) * scale;
        POINT screenPt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        ClientToScreen(hwnd_, &screenPt);

        if (activeLayer_ == LayerMode::Pinned && searchQuery_.empty()) {
            int idx = HitTestPinned(x, y);
            if (idx >= 0) ShowPinnedContextMenu(idx, screenPt);
        } else {
            int idx = HitTestStrip(x, y);
            if (idx >= 0) ShowStripContextMenu(idx, screenPt);
        }
        return 0;
    }

    case WM_KEYDOWN:
        if (wParam == VK_ESCAPE) {
            if (editMode_) {
                SetEditMode(false);
            } else {
                Close();
            }
            return 0;
        }
        break;

    case WM_CHAR:
        if (open_ && !editMode_ && searchEditHwnd_ && wParam >= 0x20) {
            ShowSearchOverlay(true);
            SendMessageW(searchEditHwnd_, WM_CHAR, wParam, lParam);
            return 0;
        }
        break;

    case WM_SETTINGCHANGE:
        if (wParam == SPI_SETDESKWALLPAPER && settings_.backdropStyle == BackdropStyle::Wallpaper) {
            EnsureWallpaperLoaded(true);
            if (open_ && !animating_) Render();
        }
        return 0;

    case WM_ACTIVATE:
        if (LOWORD(wParam) == WA_INACTIVE && open_ && !menuOpen_ && !editMode_) {
            HWND activated = reinterpret_cast<HWND>(lParam);
            bool keepOpen = (activated == searchHostHwnd_ || activated == searchEditHwnd_);
            if (!keepOpen && shouldKeepOpenOnActivate && shouldKeepOpenOnActivate(activated)) {
                keepOpen = true;
            }
            if (!keepOpen) {
                Close();
            }
        }
        return 0;

    case WM_ERASEBKGND:
        return 1;

    default:
        break;
    }
    return DefWindowProcW(hwnd_, msg, wParam, lParam);
}

} // namespace PaperShell
