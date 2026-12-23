#include "core/DesktopHost.h"
#include "render/PaperTheme.h"

#include <commctrl.h>
#include <dwmapi.h>
#include <powrprof.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <string>

namespace PaperShell {

namespace {

constexpr wchar_t kDesktopClass[] = L"PaperShellDesktop";
constexpr UINT WM_DESKTOP_DIR_CHANGED = WM_APP + 401;
constexpr UINT_PTR kTimerDirRefresh = 61;
constexpr UINT_PTR kRenameSubclassId = 1;
constexpr float kDragThresholdDip = 6.0f;
constexpr float kMarqueeThresholdDip = 4.0f;

enum DesktopMenuCmd : UINT {
    // Background menu
    DM_PASTE            = 7000,
    DM_START            = 7001,
    DM_EXPLORER         = 7002,
    DM_SETTINGS         = 7003,
    DM_WALLPAPER        = 7004,
    DM_TASKMGR          = 7005,
    DM_EXIT_TO_EXPLORER = 7006,
    DM_NEW_FOLDER       = 7007,
    DM_NEW_TEXT         = 7008,
    DM_REFRESH          = 7009,
    DM_AUTO_ARRANGE     = 7010,
    DM_POWER_SLEEP      = 7011,
    DM_POWER_RESTART    = 7012,
    DM_POWER_SHUTDOWN   = 7013,
    DM_POWER_LOCK       = 7014,
    DM_POWER_SIGNOUT    = 7015,

    // Icon context menu
    DIM_OPEN            = 7101,
    DIM_RUN_ADMIN       = 7102,
    DIM_COPY            = 7103,
    DIM_CUT             = 7104,
    DIM_RENAME          = 7105,
    DIM_DELETE          = 7106,
    DIM_OPEN_LOCATION   = 7107,
    DIM_PROPERTIES      = 7108,
    DIM_EMPTY_BIN       = 7109
};

bool RectsIntersectF(const D2D1_RECT_F& a, const D2D1_RECT_F& b) {
    return a.left < b.right && a.right > b.left && a.top < b.bottom && a.bottom > b.top;
}

} // namespace

bool DesktopHost::Initialize(HINSTANCE hInst, const D2DContext& d2d, const ShellSettings& settings) {
    Shutdown();
    hInst_ = hInst;
    d2d_ = &d2d;
    settings_ = settings;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = &DesktopHost::WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kDesktopClass;
    RegisterClassExW(&wc);

    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);

    // Create hidden and cloaked so DWM never flashes an unrendered gray frame during logon.
    // No WS_EX_NOACTIVATE so clicking the desktop grants keyboard focus for Ctrl+C/V/X/A, F2, Delete, F5.
    // WM_WINDOWPOSCHANGING pins hwndInsertAfter = HWND_BOTTOM so it never covers normal windows.
    hwnd_ = CreateWindowExW(
        WS_EX_TOOLWINDOW,
        kDesktopClass,
        L"PaperShell Desktop",
        WS_POPUP | WS_CLIPSIBLINGS,
        vx, vy, vw, vh,
        nullptr, nullptr, hInst, this
    );
    if (!hwnd_) return false;

    dpi_ = static_cast<float>(GetDpiForWindow(hwnd_));
    BOOL cloak = TRUE;
    DwmSetWindowAttribute(hwnd_, DWMWA_CLOAK, &cloak, sizeof(cloak));
    SetWindowPos(hwnd_, HWND_BOTTOM, vx, vy, vw, vh, SWP_NOACTIVATE | SWP_SHOWWINDOW);

    d2d_->CreateTextFormat(12.0f, DWRITE_FONT_WEIGHT_NORMAL, fontLabel_, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    if (fontLabel_) {
        fontLabel_->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        DWRITE_TRIMMING trim{ DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
        ComPtr<IDWriteInlineObject> ellipsis;
        if (SUCCEEDED(d2d_->GetDWriteFactory()->CreateEllipsisTrimmingSign(fontLabel_.Get(), &ellipsis))) {
            fontLabel_->SetTrimming(&trim, ellipsis.Get());
        }
    }

    EnsureRenderTarget();
    ReloadWallpaper();
    Render();
    DwmFlush();

    cloak = FALSE;
    DwmSetWindowAttribute(hwnd_, DWMWA_CLOAK, &cloak, sizeof(cloak));

    // Load desktop icons asynchronously right after the first crisp wallpaper frame is visible
    model_.Initialize(d2d_->GetWICFactory(), hwnd_, WM_DESKTOP_DIR_CHANGED);
    model_.SetDesktopOptions(settings_.fileManagerAppPath, settings_.showDesktopThisPC, settings_.showDesktopRecycleBin);
    SetTimer(hwnd_, kTimerDirRefresh, 20, nullptr);
    return true;
}

void DesktopHost::Shutdown() {
    CommitInlineRename(false);
    if (hwnd_) {
        KillTimer(hwnd_, kTimerDirRefresh);
    }
    model_.Shutdown();
    iconBitmaps_.clear();
    wallpaperBitmap_.Reset();
    solidBrush_.Reset();
    fontLabel_.Reset();
    renderTarget_.Reset();
    if (renameFont_) {
        DeleteObject(renameFont_);
        renameFont_ = nullptr;
    }
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
}

void DesktopHost::ApplySettings(const ShellSettings& settings) {
    bool topBarChanged = (settings_.topBarHeightDip != settings.topBarHeightDip);
    bool desktopOptsChanged = (settings_.fileManagerAppPath != settings.fileManagerAppPath) ||
                              (settings_.showDesktopThisPC != settings.showDesktopThisPC) ||
                              (settings_.showDesktopRecycleBin != settings.showDesktopRecycleBin);
    settings_ = settings;
    if ((topBarChanged || desktopOptsChanged) && hwnd_) {
        model_.SetDesktopOptions(settings_.fileManagerAppPath, settings_.showDesktopThisPC, settings_.showDesktopRecycleBin);
        auto gm = ComputeGridMetrics();
        model_.Refresh(gm.maxRows);
        RebuildIconBitmaps();
        Render();
    }
}

DesktopHost::GridMetrics DesktopHost::ComputeGridMetrics() const {
    GridMetrics gm;
    POINT pt{ 0, 0 };
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);

    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    float scale = (dpi_ > 0.0f ? dpi_ : 96.0f) / 96.0f;

    float monLeftDip = static_cast<float>(mi.rcMonitor.left - vx) / scale;
    float monTopDip = static_cast<float>(mi.rcMonitor.top - vy) / scale;
    float monW = static_cast<float>(mi.rcMonitor.right - mi.rcMonitor.left) / scale;
    float monH = static_cast<float>(mi.rcMonitor.bottom - mi.rcMonitor.top) / scale;

    gm.originX = monLeftDip + 14.0f;
    gm.originY = monTopDip + static_cast<float>(settings_.topBarHeightDip) + 14.0f;
    gm.cellW = 86.0f;
    gm.cellH = 98.0f;
    gm.iconSize = 46.0f;

    float availW = std::max(gm.cellW, monW - 28.0f);
    float availH = std::max(gm.cellH, monH - static_cast<float>(settings_.topBarHeightDip) - 34.0f);
    gm.maxCols = std::max(1, static_cast<int>(std::floor(availW / gm.cellW)));
    gm.maxRows = std::max(1, static_cast<int>(std::floor(availH / gm.cellH)));
    return gm;
}

D2D1_RECT_F DesktopHost::GetCellRect(int col, int row, const GridMetrics& gm) const {
    float left = gm.originX + static_cast<float>(col) * gm.cellW;
    float top = gm.originY + static_cast<float>(row) * gm.cellH;
    return D2D1::RectF(left + 2.0f, top + 2.0f, left + gm.cellW - 2.0f, top + gm.cellH - 2.0f);
}

int DesktopHost::HitTestItem(float dipX, float dipY) const {
    auto gm = ComputeGridMetrics();
    const auto& items = model_.Items();
    for (size_t i = 0; i < items.size(); ++i) {
        D2D1_RECT_F rc = GetCellRect(items[i].gridCol, items[i].gridRow, gm);
        if (dipX >= rc.left && dipX <= rc.right && dipY >= rc.top && dipY <= rc.bottom) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void DesktopHost::ScreenToCell(float dipX, float dipY, int& outCol, int& outRow) const {
    auto gm = ComputeGridMetrics();
    int c = static_cast<int>(std::floor((dipX - gm.originX) / gm.cellW));
    int r = static_cast<int>(std::floor((dipY - gm.originY) / gm.cellH));
    outCol = std::clamp(c, 0, gm.maxCols - 1);
    outRow = std::clamp(r, 0, gm.maxRows - 1);
}

void DesktopHost::EnsureRenderTarget() {
    if (!d2d_ || !hwnd_ || renderTarget_) return;
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    D2D1_SIZE_U sz = D2D1::SizeU(
        static_cast<UINT32>(std::max<LONG>(1, rc.right - rc.left)),
        static_cast<UINT32>(std::max<LONG>(1, rc.bottom - rc.top))
    );
    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties();
    props.dpiX = dpi_;
    props.dpiY = dpi_;
    if (SUCCEEDED(d2d_->GetD2DFactory()->CreateHwndRenderTarget(
            props,
            D2D1::HwndRenderTargetProperties(hwnd_, sz),
            &renderTarget_))) {
        renderTarget_->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &solidBrush_);
    }
}

void DesktopHost::ReloadWallpaper() {
    wallpaperBitmap_.Reset();
    EnsureRenderTarget();
    if (!d2d_ || !renderTarget_) return;

    wchar_t path[MAX_PATH * 2]{};
    if (!SystemParametersInfoW(SPI_GETDESKWALLPAPER, ARRAYSIZE(path), path, 0) || path[0] == L'\0') {
        return;
    }

    auto* wic = d2d_->GetWICFactory();
    if (!wic) return;

    D2D1_SIZE_U pxSz = renderTarget_->GetPixelSize();
    UINT maxW = std::max(1u, pxSz.width);
    UINT maxH = std::max(1u, pxSz.height);
    IconConverter::LoadScaledBitmapFromFile(wic, renderTarget_.Get(), path, maxW, maxH, wallpaperBitmap_);
}

void DesktopHost::RebuildIconBitmaps() {
    if (!renderTarget_) {
        iconBitmaps_.clear();
        return;
    }

    D2D1_BITMAP_PROPERTIES bp = D2D1::BitmapProperties(
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)
    );

    std::unordered_map<std::wstring, CachedDesktopBitmap> nextBitmaps;
    nextBitmaps.reserve(model_.Items().size());

    for (const auto& it : model_.Items()) {
        if (!it.icon || !it.icon->IsValid()) continue;
        auto existing = iconBitmaps_.find(it.key);
        if (existing != iconBitmaps_.end() && existing->second.sourcePtr == it.icon.get() && existing->second.bitmap) {
            nextBitmaps.emplace(it.key, std::move(existing->second));
            continue;
        }
        ComPtr<ID2D1Bitmap> bmp;
        if (SUCCEEDED(renderTarget_->CreateBitmap(
                D2D1::SizeU(it.icon->width, it.icon->height),
                it.icon->bgra.data(),
                it.icon->width * 4,
                bp,
                &bmp))) {
            nextBitmaps.emplace(it.key, CachedDesktopBitmap{ it.icon.get(), std::move(bmp) });
        }
    }
    iconBitmaps_ = std::move(nextBitmaps);
}

void DesktopHost::RefreshIcons() {
    auto gm = ComputeGridMetrics();
    model_.Refresh(gm.maxRows);
    RebuildIconBitmaps();
    if (hoveredIndex_ >= static_cast<int>(model_.Items().size())) {
        hoveredIndex_ = -1;
    }
    Render();
}

void DesktopHost::Render() {
    EnsureRenderTarget();
    if (!renderTarget_ || !solidBrush_) return;

    renderTarget_->BeginDraw();
    renderTarget_->Clear(HexColor(0x141923));

    D2D1_SIZE_F rtSize = renderTarget_->GetSize();
    if (wallpaperBitmap_) {
        D2D1_SIZE_F bmpSize = wallpaperBitmap_->GetSize();
        if (bmpSize.width > 0.0f && bmpSize.height > 0.0f) {
            float scale = std::max(rtSize.width / bmpSize.width, rtSize.height / bmpSize.height);
            float drawW = bmpSize.width * scale;
            float drawH = bmpSize.height * scale;
            float x = (rtSize.width - drawW) * 0.5f;
            float y = (rtSize.height - drawH) * 0.5f;
            renderTarget_->DrawBitmap(
                wallpaperBitmap_.Get(),
                D2D1::RectF(x, y, x + drawW, y + drawH),
                1.0f,
                D2D1_BITMAP_INTERPOLATION_MODE_LINEAR
            );
        }
    }

    auto gm = ComputeGridMetrics();
    const auto& items = model_.Items();

    auto drawIconCell = [&](const DesktopItem& it, const D2D1_RECT_F& cell, bool hovered, bool ghost, bool showLabel = true) {
        if (!ghost && (it.selected || hovered)) {
            D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(cell, 8.0f, 8.0f);
            if (it.selected) {
                solidBrush_->SetColor(HexColor(0x2557D6, 0.36f));
                renderTarget_->FillRoundedRectangle(rr, solidBrush_.Get());
                solidBrush_->SetColor(HexColor(0x60A5FA, 0.85f));
                renderTarget_->DrawRoundedRectangle(rr, solidBrush_.Get(), 1.0f);
            } else {
                solidBrush_->SetColor(HexColor(0xFFFFFF, 0.16f));
                renderTarget_->FillRoundedRectangle(rr, solidBrush_.Get());
                solidBrush_->SetColor(HexColor(0xFFFFFF, 0.28f));
                renderTarget_->DrawRoundedRectangle(rr, solidBrush_.Get(), 1.0f);
            }
        }

        float cx = (cell.left + cell.right) * 0.5f;
        float iconTop = cell.top + 8.0f;
        D2D1_RECT_F iconRc = D2D1::RectF(cx - gm.iconSize * 0.5f, iconTop, cx + gm.iconSize * 0.5f, iconTop + gm.iconSize);
        float alpha = ghost ? 0.65f : (it.isCut ? 0.55f : 1.0f);

        auto bit = iconBitmaps_.find(it.key);
        if (bit != iconBitmaps_.end() && bit->second.bitmap) {
            renderTarget_->DrawBitmap(bit->second.bitmap.Get(), iconRc, alpha, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        } else {
            solidBrush_->SetColor(PaperTheme::TileAccentFor(it.displayName));
            solidBrush_->SetOpacity(alpha);
            renderTarget_->FillRoundedRectangle(D2D1::RoundedRect(iconRc, 9.0f, 9.0f), solidBrush_.Get());
            solidBrush_->SetOpacity(1.0f);
        }

        if (showLabel && fontLabel_ && !it.displayName.empty()) {
            D2D1_RECT_F textRc = D2D1::RectF(cell.left + 3.0f, iconRc.bottom + 4.0f, cell.right - 3.0f, cell.bottom - 2.0f);
            D2D1_RECT_F shadowRc = D2D1::RectF(textRc.left, textRc.top + 1.0f, textRc.right, textRc.bottom + 1.0f);

            solidBrush_->SetColor(HexColor(0x000000, ghost ? 0.45f : 0.78f));
            renderTarget_->DrawTextW(it.displayName.c_str(), static_cast<UINT32>(it.displayName.size()), fontLabel_.Get(), shadowRc, solidBrush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);

            solidBrush_->SetColor(HexColor(0xFFFFFF, ghost ? 0.72f : 1.0f));
            renderTarget_->DrawTextW(it.displayName.c_str(), static_cast<UINT32>(it.displayName.size()), fontLabel_.Get(), textRc, solidBrush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
    };

    // Draw resting icons
    for (size_t i = 0; i < items.size(); ++i) {
        if (renameIndex_ == static_cast<int>(i)) {
            // Still draw selection & icon behind the inline rename edit box (zero-copy)
            D2D1_RECT_F cell = GetCellRect(items[i].gridCol, items[i].gridRow, gm);
            drawIconCell(items[i], cell, false, false, false);
            continue;
        }
        D2D1_RECT_F cell = GetCellRect(items[i].gridCol, items[i].gridRow, gm);
        bool hov = (!draggingIcons_ && !marqueeActive_ && hoveredIndex_ == static_cast<int>(i));
        drawIconCell(items[i], cell, hov, false);
    }

    // Draw drag target slot outlines + translucent ghost icons following cursor
    if (draggingIcons_) {
        float dx = curDipX_ - pressDipX_;
        float dy = curDipY_ - pressDipY_;
        for (const auto& it : items) {
            if (!it.selected) continue;
            int tc = std::clamp(it.gridCol + dragDeltaCol_, 0, gm.maxCols - 1);
            int tr = std::clamp(it.gridRow + dragDeltaRow_, 0, gm.maxRows - 1);
            D2D1_RECT_F targetCell = GetCellRect(tc, tr, gm);
            solidBrush_->SetColor(HexColor(0x2557D6, 0.22f));
            renderTarget_->FillRoundedRectangle(D2D1::RoundedRect(targetCell, 8.0f, 8.0f), solidBrush_.Get());
            solidBrush_->SetColor(HexColor(0x60A5FA, 0.85f));
            renderTarget_->DrawRoundedRectangle(D2D1::RoundedRect(targetCell, 8.0f, 8.0f), solidBrush_.Get(), 1.25f);

            D2D1_RECT_F origCell = GetCellRect(it.gridCol, it.gridRow, gm);
            D2D1_RECT_F ghostCell = D2D1::RectF(origCell.left + dx, origCell.top + dy, origCell.right + dx, origCell.bottom + dy);
            drawIconCell(it, ghostCell, false, true);
        }
    }

    // Draw marquee multi-selection rectangle
    if (marqueeActive_) {
        D2D1_RECT_F mr = D2D1::RectF(
            std::min(pressDipX_, curDipX_),
            std::min(pressDipY_, curDipY_),
            std::max(pressDipX_, curDipX_),
            std::max(pressDipY_, curDipY_)
        );
        solidBrush_->SetColor(HexColor(0x2557D6, 0.22f));
        renderTarget_->FillRectangle(mr, solidBrush_.Get());
        solidBrush_->SetColor(HexColor(0x60A5FA, 0.90f));
        renderTarget_->DrawRectangle(mr, solidBrush_.Get(), 1.0f);
    }

    HRESULT hr = renderTarget_->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        iconBitmaps_.clear();
        wallpaperBitmap_.Reset();
        solidBrush_.Reset();
        renderTarget_.Reset();
        ReloadWallpaper();
        RebuildIconBitmaps();
        if (hwnd_) InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void DesktopHost::ShowIconContextMenu(POINT screenPt) {
    auto sel = model_.GetSelectedIndices();
    if (sel.empty()) return;

    const bool singleSel = (sel.size() == 1);
    const auto& first = model_.Items()[sel[0]];
    const bool isVirtual = (first.virtualKind != VirtualDesktopKind::None);

    bool anyReal = false;
    for (size_t idx : sel) {
        if (model_.Items()[idx].virtualKind == VirtualDesktopKind::None) {
            anyReal = true;
            break;
        }
    }

    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    AppendMenuW(menu, MF_STRING, DIM_OPEN, L"打开");
    SetMenuDefaultItem(menu, DIM_OPEN, FALSE);

    if (singleSel && first.virtualKind == VirtualDesktopKind::RecycleBin) {
        AppendMenuW(menu, MF_STRING, DIM_EMPTY_BIN, L"清空回收站");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, DIM_PROPERTIES, L"属性");
    } else if (singleSel && first.virtualKind == VirtualDesktopKind::ThisPC) {
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, DIM_PROPERTIES, L"属性");
    } else {
        if (singleSel && model_.CanRunAsAdmin(first)) {
            AppendMenuW(menu, MF_STRING, DIM_RUN_ADMIN, L"以管理员身份运行");
        }
        if (anyReal) {
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING, DIM_COPY, L"复制");
            AppendMenuW(menu, MF_STRING, DIM_CUT, L"剪切");
        }
        if (singleSel && !isVirtual) {
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING, DIM_RENAME, L"重命名");
        }
        if (anyReal) {
            AppendMenuW(menu, MF_STRING, DIM_DELETE, L"删除（移入回收站）");
        }
        if (singleSel && !isVirtual) {
            AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(menu, MF_STRING, DIM_OPEN_LOCATION, L"打开文件所在位置");
            AppendMenuW(menu, MF_STRING, DIM_PROPERTIES, L"属性");
        }
    }

    SetForegroundWindow(hwnd_);
    UINT cmd = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, screenPt.x, screenPt.y, hwnd_, nullptr);
    PostMessageW(hwnd_, WM_NULL, 0, 0);
    DestroyMenu(menu);

    switch (cmd) {
    case DIM_OPEN:
        model_.OpenSelected();
        break;
    case DIM_RUN_ADMIN:
        if (singleSel) model_.RunAsAdmin(first);
        break;
    case DIM_COPY:
        model_.CopySelectedToClipboard(hwnd_, false);
        Render();
        break;
    case DIM_CUT:
        model_.CopySelectedToClipboard(hwnd_, true);
        Render();
        break;
    case DIM_RENAME:
        if (singleSel && !isVirtual) BeginInlineRename(sel[0]);
        break;
    case DIM_DELETE:
        if (model_.DeleteSelected(hwnd_, (GetKeyState(VK_SHIFT) & 0x8000) != 0)) {
            RefreshIcons();
        }
        break;
    case DIM_OPEN_LOCATION:
        if (singleSel) model_.OpenFileLocation(first);
        break;
    case DIM_PROPERTIES:
        if (singleSel) model_.ShowProperties(hwnd_, first);
        break;
    case DIM_EMPTY_BIN:
        model_.EmptyRecycleBin(hwnd_);
        RebuildIconBitmaps();
        Render();
        break;
    default:
        break;
    }
}

void DesktopHost::ShowDesktopContextMenu(POINT screenPt, float dipX, float dipY) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    UINT pasteFlags = MF_STRING | (model_.CanPasteFromClipboard() ? 0 : MF_GRAYED);
    AppendMenuW(menu, pasteFlags, DM_PASTE, L"粘贴");

    HMENU newMenu = CreatePopupMenu();
    if (newMenu) {
        AppendMenuW(newMenu, MF_STRING, DM_NEW_FOLDER, L"文件夹");
        AppendMenuW(newMenu, MF_STRING, DM_NEW_TEXT, L"文本文档 (.txt)");
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(newMenu), L"新建");
    }

    AppendMenuW(menu, MF_STRING, DM_REFRESH, L"刷新");
    AppendMenuW(menu, MF_STRING, DM_AUTO_ARRANGE, L"自动排列图标");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, DM_START, L"打开开始屏幕");
    AppendMenuW(menu, MF_STRING, DM_EXPLORER, L"打开文件管理器");
    AppendMenuW(menu, MF_STRING, DM_SETTINGS, L"PaperShell 设置…");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, DM_WALLPAPER, L"个性化与壁纸设置");
    AppendMenuW(menu, MF_STRING, DM_TASKMGR, L"任务管理器");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    HMENU powerMenu = CreatePopupMenu();
    if (powerMenu) {
        AppendMenuW(powerMenu, MF_STRING, DM_POWER_SLEEP, L"睡眠");
        AppendMenuW(powerMenu, MF_STRING, DM_POWER_RESTART, L"重启");
        AppendMenuW(powerMenu, MF_STRING, DM_POWER_SHUTDOWN, L"关机");
        AppendMenuW(powerMenu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(powerMenu, MF_STRING, DM_POWER_LOCK, L"锁定");
        AppendMenuW(powerMenu, MF_STRING, DM_POWER_SIGNOUT, L"注销");
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(powerMenu), L"电源");
    }

    if (onExitShell) {
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, DM_EXIT_TO_EXPLORER, L"退出 PaperShell 并启动 Explorer");
    }

    SetForegroundWindow(hwnd_);
    UINT cmd = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, screenPt.x, screenPt.y, hwnd_, nullptr);
    PostMessageW(hwnd_, WM_NULL, 0, 0);
    DestroyMenu(menu);

    auto gm = ComputeGridMetrics();
    int clickCol = 0, clickRow = 0;
    ScreenToCell(dipX, dipY, clickCol, clickRow);

    switch (cmd) {
    case DM_PASTE:
        if (model_.PasteFromClipboard(hwnd_)) {
            RefreshIcons();
        }
        break;
    case DM_NEW_FOLDER: {
        int newIdx = model_.CreateNewItem(true, clickCol, clickRow, gm.maxRows);
        RebuildIconBitmaps();
        Render();
        if (newIdx >= 0) BeginInlineRename(static_cast<size_t>(newIdx));
        break;
    }
    case DM_NEW_TEXT: {
        int newIdx = model_.CreateNewItem(false, clickCol, clickRow, gm.maxRows);
        RebuildIconBitmaps();
        Render();
        if (newIdx >= 0) BeginInlineRename(static_cast<size_t>(newIdx));
        break;
    }
    case DM_REFRESH:
        RefreshIcons();
        break;
    case DM_AUTO_ARRANGE:
        model_.AutoArrange(gm.maxRows);
        Render();
        break;
    case DM_START:
        if (onOpenStart) onOpenStart();
        break;
    case DM_EXPLORER:
        if (onOpenFileExplorer) onOpenFileExplorer();
        break;
    case DM_SETTINGS:
        if (onOpenSettings) onOpenSettings();
        break;
    case DM_WALLPAPER:
        ShellExecuteW(nullptr, L"open", L"ms-settings:personalization-background", nullptr, nullptr, SW_SHOWNORMAL);
        break;
    case DM_TASKMGR:
        ShellExecuteW(nullptr, L"open", L"taskmgr.exe", nullptr, nullptr, SW_SHOWNORMAL);
        break;
    case DM_POWER_SLEEP:
        SetSuspendState(FALSE, FALSE, FALSE);
        break;
    case DM_POWER_RESTART:
        ShellExecuteW(nullptr, L"open", L"shutdown.exe", L"/r /t 0", nullptr, SW_HIDE);
        break;
    case DM_POWER_SHUTDOWN:
        ShellExecuteW(nullptr, L"open", L"shutdown.exe", L"/s /t 0", nullptr, SW_HIDE);
        break;
    case DM_POWER_LOCK:
        LockWorkStation();
        break;
    case DM_POWER_SIGNOUT:
        ExitWindowsEx(EWX_LOGOFF, 0);
        break;
    case DM_EXIT_TO_EXPLORER:
        if (onExitShell) onExitShell();
        break;
    default:
        break;
    }
}

LRESULT CALLBACK DesktopHost::RenameEditProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, UINT_PTR, DWORD_PTR refData) {
    auto* self = reinterpret_cast<DesktopHost*>(refData);
    if (msg == WM_KEYDOWN) {
        if (wParam == VK_RETURN) {
            if (self) self->CommitInlineRename(true);
            return 0;
        }
        if (wParam == VK_ESCAPE) {
            if (self) self->CommitInlineRename(false);
            return 0;
        }
    } else if (msg == WM_KILLFOCUS) {
        if (self) self->CommitInlineRename(true);
        return 0;
    }
    return DefSubclassProc(hwnd, msg, wParam, lParam);
}

void DesktopHost::BeginInlineRename(size_t idx) {
    CommitInlineRename(false);
    if (idx >= model_.Items().size()) return;
    const auto& it = model_.Items()[idx];
    if (it.virtualKind != VirtualDesktopKind::None) return;

    auto gm = ComputeGridMetrics();
    D2D1_RECT_F cell = GetCellRect(it.gridCol, it.gridRow, gm);
    float scale = dpi_ / 96.0f;

    int x = static_cast<int>(std::lround((cell.left - 4.0f) * scale));
    int y = static_cast<int>(std::lround((cell.top + 8.0f + gm.iconSize + 3.0f) * scale));
    int w = static_cast<int>(std::lround(((cell.right - cell.left) + 8.0f) * scale));
    int h = static_cast<int>(std::lround(26.0f * scale));

    renameIndex_ = static_cast<int>(idx);
    renameEdit_ = CreateWindowExW(
        0,
        L"EDIT",
        it.displayName.c_str(),
        WS_CHILD | WS_VISIBLE | WS_BORDER | ES_CENTER | ES_AUTOHSCROLL,
        x, y, w, h,
        hwnd_,
        nullptr,
        hInst_,
        nullptr
    );
    if (!renameEdit_) {
        renameIndex_ = -1;
        return;
    }

    if (!renameFont_) {
        renameFont_ = CreateFontW(
            -MulDiv(9, static_cast<int>(dpi_), 72),
            0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH | FF_SWISS, L"Segoe UI"
        );
    }
    SendMessageW(renameEdit_, WM_SETFONT, reinterpret_cast<WPARAM>(renameFont_), TRUE);
    SetWindowSubclass(renameEdit_, &DesktopHost::RenameEditProc, kRenameSubclassId, reinterpret_cast<DWORD_PTR>(this));

    Render();
    SetFocus(renameEdit_);
    // Select stem without extension for non-folder, non-shortcut files
    int selEnd = static_cast<int>(it.displayName.size());
    if (!it.isDirectory) {
        size_t dot = it.displayName.rfind(L'.');
        if (dot != std::wstring::npos && dot > 0) selEnd = static_cast<int>(dot);
    }
    SendMessageW(renameEdit_, EM_SETSEL, 0, selEnd);
}

void DesktopHost::CommitInlineRename(bool apply) {
    if (!renameEdit_ || renameCommitting_) return;
    renameCommitting_ = true;

    HWND edit = renameEdit_;
    int idx = renameIndex_;
    renameEdit_ = nullptr;
    renameIndex_ = -1;

    std::wstring newName;
    if (apply && idx >= 0) {
        int len = GetWindowTextLengthW(edit);
        newName.resize(static_cast<size_t>(len) + 1, L'\0');
        GetWindowTextW(edit, newName.data(), len + 1);
        newName.resize(wcslen(newName.c_str()));
    }

    RemoveWindowSubclass(edit, &DesktopHost::RenameEditProc, kRenameSubclassId);
    DestroyWindow(edit);
    renameCommitting_ = false;

    if (apply && idx >= 0 && !newName.empty()) {
        auto gm = ComputeGridMetrics();
        model_.RenameItem(static_cast<size_t>(idx), newName, gm.maxRows);
        RebuildIconBitmaps();
    }
    Render();
}

LRESULT CALLBACK DesktopHost::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    DesktopHost* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<DesktopHost*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<DesktopHost*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self) return self->HandleMessage(msg, wParam, lParam);
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT DesktopHost::HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_WINDOWPOSCHANGING: {
        auto* pos = reinterpret_cast<WINDOWPOS*>(lParam);
        pos->hwndInsertAfter = HWND_BOTTOM;
        return 0;
    }

    case WM_DESKTOP_DIR_CHANGED:
        SetTimer(hwnd_, kTimerDirRefresh, 250, nullptr);
        return 0;

    case WM_TIMER:
        if (wParam == kTimerDirRefresh) {
            KillTimer(hwnd_, kTimerDirRefresh);
            RefreshIcons();
        }
        return 0;

    case WM_LBUTTONDOWN: {
        CommitInlineRename(true);
        SetFocus(hwnd_);
        float invScale = 96.0f / dpi_;
        float dx = GET_X_LPARAM(lParam) * invScale;
        float dy = GET_Y_LPARAM(lParam) * invScale;

        pressDipX_ = dx;
        pressDipY_ = dy;
        curDipX_ = dx;
        curDipY_ = dy;
        leftPressed_ = true;
        draggingIcons_ = false;
        marqueeActive_ = false;

        int hit = HitTestItem(dx, dy);
        bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        auto& items = model_.Items();

        if (hit >= 0) {
            pressedOnIcon_ = true;
            pressIndex_ = hit;
            if (ctrl) {
                items[hit].selected = !items[hit].selected;
                anchorIndex_ = hit;
            } else if (shift && anchorIndex_ >= 0 && anchorIndex_ < static_cast<int>(items.size())) {
                int a = std::min(anchorIndex_, hit);
                int b = std::max(anchorIndex_, hit);
                model_.ClearSelection();
                for (int i = a; i <= b; ++i) items[i].selected = true;
            } else if (!items[hit].selected) {
                model_.ClearSelection();
                items[hit].selected = true;
                anchorIndex_ = hit;
            }
            ScreenToCell(dx, dy, dragStartCol_, dragStartRow_);
            dragDeltaCol_ = 0;
            dragDeltaRow_ = 0;
        } else {
            pressedOnIcon_ = false;
            pressIndex_ = -1;
            marqueeAdditive_ = ctrl;
            if (!ctrl) {
                model_.ClearSelection();
            }
        }
        SetCapture(hwnd_);
        Render();
        return 0;
    }

    case WM_MOUSEMOVE: {
        float invScale = 96.0f / dpi_;
        float dx = GET_X_LPARAM(lParam) * invScale;
        float dy = GET_Y_LPARAM(lParam) * invScale;
        curDipX_ = dx;
        curDipY_ = dy;

        if (leftPressed_) {
            float dist = std::hypot(dx - pressDipX_, dy - pressDipY_);
            if (pressedOnIcon_) {
                if (!draggingIcons_ && dist >= kDragThresholdDip) {
                    draggingIcons_ = true;
                }
                if (draggingIcons_) {
                    int curCol = 0, curRow = 0;
                    ScreenToCell(dx, dy, curCol, curRow);
                    dragDeltaCol_ = curCol - dragStartCol_;
                    dragDeltaRow_ = curRow - dragStartRow_;
                    InvalidateRect(hwnd_, nullptr, FALSE);
                    return 0;
                }
            } else {
                if (!marqueeActive_ && dist >= kMarqueeThresholdDip) {
                    marqueeActive_ = true;
                }
                if (marqueeActive_) {
                    D2D1_RECT_F mr = D2D1::RectF(
                        std::min(pressDipX_, curDipX_),
                        std::min(pressDipY_, curDipY_),
                        std::max(pressDipX_, curDipX_),
                        std::max(pressDipY_, curDipY_)
                    );
                    auto gm = ComputeGridMetrics();
                    auto& items = model_.Items();
                    for (auto& it : items) {
                        D2D1_RECT_F cell = GetCellRect(it.gridCol, it.gridRow, gm);
                        if (RectsIntersectF(cell, mr)) {
                            it.selected = true;
                        } else if (!marqueeAdditive_) {
                            it.selected = false;
                        }
                    }
                    InvalidateRect(hwnd_, nullptr, FALSE);
                    return 0;
                }
            }
        } else {
            int hit = HitTestItem(dx, dy);
            if (hit != hoveredIndex_) {
                hoveredIndex_ = hit;
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
        }
        return 0;
    }

    case WM_LBUTTONUP: {
        bool wasDragging = draggingIcons_;
        bool wasMarquee = marqueeActive_;
        int dc = dragDeltaCol_;
        int dr = dragDeltaRow_;
        int pressIdx = pressIndex_;
        bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;

        leftPressed_ = false;
        pressedOnIcon_ = false;
        draggingIcons_ = false;
        marqueeActive_ = false;
        if (GetCapture() == hwnd_) ReleaseCapture();

        if (wasDragging) {
            auto gm = ComputeGridMetrics();
            model_.MoveSelectedToDelta(dc, dr, gm.maxCols, gm.maxRows);
        } else if (!wasMarquee && pressIdx >= 0 && !ctrl && !shift && pressIdx < static_cast<int>(model_.Items().size())) {
            // Plain click on an already multi-selected item collapses selection to just that item
            model_.ClearSelection();
            model_.Items()[pressIdx].selected = true;
            anchorIndex_ = pressIdx;
        }
        Render();
        return 0;
    }

    case WM_LBUTTONDBLCLK: {
        float invScale = 96.0f / dpi_;
        float dx = GET_X_LPARAM(lParam) * invScale;
        float dy = GET_Y_LPARAM(lParam) * invScale;
        int hit = HitTestItem(dx, dy);
        if (hit >= 0 && hit < static_cast<int>(model_.Items().size())) {
            model_.OpenItem(model_.Items()[hit]);
        }
        return 0;
    }

    case WM_RBUTTONUP: {
        CommitInlineRename(true);
        float invScale = 96.0f / dpi_;
        float dx = GET_X_LPARAM(lParam) * invScale;
        float dy = GET_Y_LPARAM(lParam) * invScale;
        POINT screenPt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        ClientToScreen(hwnd_, &screenPt);

        int hit = HitTestItem(dx, dy);
        if (hit >= 0 && hit < static_cast<int>(model_.Items().size())) {
            if (!model_.Items()[hit].selected) {
                model_.ClearSelection();
                model_.Items()[hit].selected = true;
                anchorIndex_ = hit;
                Render();
            }
            ShowIconContextMenu(screenPt);
        } else {
            ShowDesktopContextMenu(screenPt, dx, dy);
        }
        return 0;
    }

    case WM_KEYDOWN: {
        if (renameEdit_) return 0;
        bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;

        if (ctrl && wParam == 'A') {
            for (auto& it : model_.Items()) it.selected = true;
            Render();
            return 0;
        }
        if (ctrl && wParam == 'C') {
            model_.CopySelectedToClipboard(hwnd_, false);
            Render();
            return 0;
        }
        if (ctrl && wParam == 'X') {
            model_.CopySelectedToClipboard(hwnd_, true);
            Render();
            return 0;
        }
        if (ctrl && wParam == 'V') {
            if (model_.PasteFromClipboard(hwnd_)) {
                RefreshIcons();
            }
            return 0;
        }
        if (wParam == VK_DELETE) {
            if (model_.DeleteSelected(hwnd_, shift)) {
                RefreshIcons();
            }
            return 0;
        }
        if (wParam == VK_F2) {
            auto sel = model_.GetSelectedIndices();
            if (sel.size() == 1) BeginInlineRename(sel[0]);
            return 0;
        }
        if (wParam == VK_F5) {
            RefreshIcons();
            return 0;
        }
        if (wParam == VK_RETURN) {
            model_.OpenSelected();
            return 0;
        }
        if (wParam == VK_ESCAPE) {
            model_.ClearSelection();
            Render();
            return 0;
        }
        break;
    }

    case WM_DISPLAYCHANGE:
    case WM_DPICHANGED: {
        int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
        int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
        int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
        int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
        dpi_ = static_cast<float>(GetDpiForWindow(hwnd_));
        SetWindowPos(hwnd_, HWND_BOTTOM, vx, vy, vw, vh, SWP_NOACTIVATE);
        if (renderTarget_) {
            renderTarget_->SetDpi(dpi_, dpi_);
            renderTarget_->Resize(D2D1::SizeU(static_cast<UINT32>(std::max(1, vw)), static_cast<UINT32>(std::max(1, vh))));
        }
        RefreshIcons();
        return 0;
    }

    case WM_SETTINGCHANGE:
        if (wParam == SPI_SETDESKWALLPAPER) {
            ReloadWallpaper();
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return 0;

    case WM_PAINT: {
        PAINTSTRUCT ps{};
        BeginPaint(hwnd_, &ps);
        Render();
        EndPaint(hwnd_, &ps);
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
