#include "ui/TopBarWindow.h"
#include "render/PaperTheme.h"

#include <powrprof.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace PaperShell {

namespace {

constexpr wchar_t kTopBarClass[] = L"PaperShellTopBar";
constexpr UINT_PTR kTimerClock      = 1;
constexpr UINT_PTR kTimerFastStatus = 2;
constexpr UINT_PTR kTimerTooltip    = 3;

enum MenuCmd : UINT {
    CMD_SETTINGS = 1000,
    CMD_EXPLORER = 1001,
    CMD_REFRESH_APPS = 1002,
    CMD_REBROADCAST_TRAY = 1009,
    CMD_TOGGLE_AUTOHIDE = 1003,
    CMD_LOCK = 1004,
    CMD_SIGNOUT = 1010,
    CMD_SLEEP = 1005,
    CMD_RESTART = 1006,
    CMD_SHUTDOWN = 1007,
    CMD_EXIT_SHELL = 1008,

    CMD_VOL_MUTE = 1101,
    CMD_VOL_SETTINGS = 1102,
    CMD_VOL_MIXER = 1103,

    CMD_NET_SETTINGS = 1201,
    CMD_NET_WIFI = 1202
};

const wchar_t* WeekdayName(WORD dow) {
    static constexpr const wchar_t* kNames[7] = {
        L"周日", L"周一", L"周二", L"周三", L"周四", L"周五", L"周六"
    };
    return (dow < 7) ? kNames[dow] : L"";
}

void ExecutePowerCommand(UINT cmd) {
    switch (cmd) {
    case CMD_LOCK:
        LockWorkStation();
        break;
    case CMD_SIGNOUT:
        ExitWindowsEx(EWX_LOGOFF, 0);
        break;
    case CMD_SLEEP:
        SetSuspendState(FALSE, FALSE, FALSE);
        break;
    case CMD_RESTART:
        ShellExecuteW(nullptr, L"open", L"shutdown.exe", L"/r /t 0", nullptr, SW_HIDE);
        break;
    case CMD_SHUTDOWN:
        ShellExecuteW(nullptr, L"open", L"shutdown.exe", L"/s /t 0", nullptr, SW_HIDE);
        break;
    default:
        break;
    }
}

} // namespace

bool TopBarWindow::Initialize(
    HINSTANCE hInst,
    const D2DContext& d2d,
    AppBarManager& appBar,
    TrayService& tray,
    SystemStatusService& sysStatus,
    const ShellSettings& settings,
    bool hardShellMode
) {
    Shutdown();
    d2d_ = &d2d;
    appBar_ = &appBar;
    tray_ = &tray;
    sysStatus_ = &sysStatus;
    settings_ = settings;
    hardShellMode_ = hardShellMode;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_DBLCLKS; // Required so double-clicking tray icons works reliably!
    wc.lpfnWndProc = &TopBarWindow::WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kTopBarClass;
    RegisterClassExW(&wc);

    POINT pt{ 0, 0 };
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);

    UINT dpi = GetDpiForSystem();
    int barPxH = static_cast<int>(std::lround(settings_.topBarHeightDip * dpi / 96.0f));
    int monW = mi.rcMonitor.right - mi.rcMonitor.left;

    hwnd_ = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_NOREDIRECTIONBITMAP,
        kTopBarClass,
        L"PaperShell TopBar",
        WS_POPUP | WS_VISIBLE,
        mi.rcMonitor.left, mi.rcMonitor.top, monW, barPxH,
        nullptr, nullptr, hInst, this
    );
    if (!hwnd_) return false;

    dpi = GetDpiForWindow(hwnd_);
    barPxH = static_cast<int>(std::lround(settings_.topBarHeightDip * dpi / 96.0f));

    if (!surface_.Initialize(*d2d_, hwnd_, static_cast<UINT>(monW), static_cast<UINT>(barPxH), static_cast<float>(dpi))) {
        return false;
    }

    surface_.GetContext()->CreateSolidColorBrush(PaperTheme::InkPrimary, &solidBrush_);

    float texStrength = static_cast<float>(settings_.textureStrengthPct) / 100.0f;
    d2d_->GetTextures().CreateTintedPaperBrush(surface_.GetContext(), PaperTheme::PaperTopBar, realPaperBrush_, texStrength);

    d2d_->CreateTextFormat(13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, fontStart_, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    d2d_->CreateTextFormat(13.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, fontClock_, DWRITE_TEXT_ALIGNMENT_TRAILING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    d2d_->CreateTextFormat(12.0f, DWRITE_FONT_WEIGHT_NORMAL, fontDate_, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    d2d_->CreateTextFormat(11.0f, DWRITE_FONT_WEIGHT_MEDIUM, fontSmall_, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    d2d_->CreateTextFormat(11.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, fontIme_, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    appBar_->RegisterTopBar(hwnd_, barPxH, hardShellMode);
    RECT assigned = appBar_->GetAssignedRect();
    surface_.Resize(
        static_cast<UINT>(std::max<LONG>(1, assigned.right - assigned.left)),
        static_cast<UINT>(std::max<LONG>(1, assigned.bottom - assigned.top)),
        static_cast<float>(dpi)
    );

    tooltip_.Initialize(hInst, *d2d_, settings_);
    flyout_.Initialize(hInst, *d2d_, *tray_, *sysStatus_, settings_);
    flyout_.onVolumeChanged = [this]() {
        Invalidate();
    };

    UpdateClockText(false);
    RebuildTrayBitmaps();

    SetTimer(hwnd_, kTimerClock, 1000, nullptr);
    SetTimer(hwnd_, kTimerFastStatus, 450, nullptr);

    Render();
    return true;
}

void TopBarWindow::Shutdown() {
    if (hwnd_) {
        KillTimer(hwnd_, kTimerClock);
        KillTimer(hwnd_, kTimerFastStatus);
        KillTimer(hwnd_, kTimerTooltip);
    }
    tooltip_.Shutdown();
    flyout_.Shutdown();
    if (appBar_) {
        appBar_->Unregister();
        appBar_ = nullptr;
    }
    trayItems_.clear();
    realPaperBrush_.Reset();
    solidBrush_.Reset();
    fontStart_.Reset();
    fontClock_.Reset();
    fontDate_.Reset();
    fontSmall_.Reset();
    fontIme_.Reset();
    surface_.Shutdown();
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
}

void TopBarWindow::HideFlyouts() {
    tooltip_.Hide();
    flyout_.Hide();
}

void TopBarWindow::SetStartMenuOpen(bool open) {
    if (open) HideFlyouts();
    if (startOpen_ != open) {
        startOpen_ = open;
        UpdateFullscreenVisibility();
        Invalidate();
    }
}

void TopBarWindow::UpdateFullscreenVisibility() {
    if (!hwnd_ || !appBar_) return;
    bool shouldHide = !startOpen_ && appBar_->IsFullscreenAppActive(hwnd_);
    if (shouldHide == hiddenForFullscreen_) return;

    hiddenForFullscreen_ = shouldHide;
    if (hiddenForFullscreen_) {
        HideFlyouts();
        ShowWindow(hwnd_, SW_HIDE);
    } else {
        SetWindowPos(
            hwnd_,
            HWND_TOPMOST,
            0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW
        );
        Invalidate();
    }
}

void TopBarWindow::RefreshTrayIcons() {
    RebuildTrayBitmaps();
    flyout_.RefreshIfVisible();
    Invalidate();
}

void TopBarWindow::ApplySettings(const ShellSettings& settings, bool rebuildTextures) {
    bool heightChanged = (settings_.topBarHeightDip != settings.topBarHeightDip);
    settings_ = settings;

    if (rebuildTextures && d2d_ && surface_.GetContext()) {
        float texStrength = static_cast<float>(settings_.textureStrengthPct) / 100.0f;
        d2d_->GetTextures().CreateTintedPaperBrush(surface_.GetContext(), PaperTheme::PaperTopBar, realPaperBrush_, texStrength);
    }
    tooltip_.ApplySettings(settings_, rebuildTextures);
    flyout_.ApplySettings(settings_, rebuildTextures);

    if (heightChanged && hwnd_ && appBar_) {
        UINT dpi = GetDpiForWindow(hwnd_);
        int barPxH = static_cast<int>(std::lround(settings_.topBarHeightDip * dpi / 96.0f));
        appBar_->UpdateTopBar(barPxH);
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        surface_.Resize(
            static_cast<UINT>(std::max<LONG>(1, rc.right - rc.left)),
            static_cast<UINT>(std::max<LONG>(1, rc.bottom - rc.top)),
            static_cast<float>(dpi)
        );
    }
    Invalidate();
}

void TopBarWindow::Invalidate() {
    if (hwnd_ && !hiddenForFullscreen_) Render();
}

void TopBarWindow::UpdateClockText(bool forceRedraw) {
    SYSTEMTIME st{};
    GetLocalTime(&st);

    wchar_t tbuf[32]{};
    swprintf_s(tbuf, L"%02d:%02d", st.wHour, st.wMinute);

    wchar_t dbuf[64]{};
    swprintf_s(dbuf, L"%d月%d日 %s", st.wMonth, st.wDay, WeekdayName(st.wDayOfWeek));

    bool changed = (timeText_ != tbuf) || (dateText_ != dbuf);
    timeText_ = tbuf;
    dateText_ = dbuf;

    if (changed && forceRedraw) {
        Invalidate();
    }
}

void TopBarWindow::RebuildTrayBitmaps() {
    if (!tray_ || !surface_.GetContext()) {
        trayItems_.clear();
        overflowCount_ = 0;
        return;
    }

    // Preserve already-uploaded GPU bitmaps keyed by stableKey so tooltip/state updates don't re-upload textures
    std::unordered_map<std::wstring, std::pair<uint64_t, ComPtr<ID2D1Bitmap1>>> prevBitmaps;
    prevBitmaps.reserve(trayItems_.size());
    for (auto& old : trayItems_) {
        if (!old.stableKey.empty() && old.bitmap) {
            prevBitmaps.emplace(std::move(old.stableKey), std::make_pair(old.iconVersion, std::move(old.bitmap)));
        }
    }

    trayItems_.clear();
    overflowCount_ = 0;

    const auto& icons = tray_->GetIcons();
    const auto visibleIndices = tray_->GetTopBarVisibleIndices();
    std::vector<bool> isVisibleOnBar(icons.size(), false);
    for (size_t idx : visibleIndices) {
        if (idx < icons.size()) isVisibleOnBar[idx] = true;
    }

    for (size_t i = 0; i < icons.size(); ++i) {
        if (icons[i].hidden) continue;
        if (!isVisibleOnBar[i]) {
            ++overflowCount_;
            continue;
        }
        VisibleTrayItem item;
        item.serviceIndex = i;
        item.stableKey = icons[i].stableKey;
        item.iconVersion = icons[i].iconVersion;
        item.tooltip = icons[i].tooltip;

        auto pit = !item.stableKey.empty() ? prevBitmaps.find(item.stableKey) : prevBitmaps.end();
        if (pit != prevBitmaps.end() && pit->second.first == item.iconVersion && pit->second.second) {
            item.bitmap = pit->second.second;
        } else if (icons[i].icon.IsValid()) {
            IconConverter::PixelsToD2DBitmap(surface_.GetContext(), icons[i].icon, item.bitmap);
        }
        trayItems_.push_back(std::move(item));
    }

    // Immediately sync screen rects so Shell_NotifyIconGetRect is always up-to-date even before next Render
    if (hwnd_) {
        RECT winRect{};
        GetWindowRect(hwnd_, &winRect);
        float scale = surface_.Dpi() / 96.0f;
        auto toScreen = [&](const D2D1_RECT_F& r) -> RECT {
            return RECT{
                winRect.left + static_cast<LONG>(std::lround(r.left * scale)),
                winRect.top + static_cast<LONG>(std::lround(r.top * scale)),
                winRect.left + static_cast<LONG>(std::lround(r.right * scale)),
                winRect.top + static_cast<LONG>(std::lround(r.bottom * scale))
            };
        };
        for (size_t i = 0; i < trayItems_.size(); ++i) {
            tray_->UpdateIconScreenRect(trayItems_[i].serviceIndex, toScreen(GetTrayIconRect(i)));
        }
        RECT ovScreen = toScreen(GetOverflowButtonRect());
        for (size_t i = 0; i < icons.size(); ++i) {
            if (!icons[i].hidden && !isVisibleOnBar[i]) {
                tray_->UpdateIconScreenRect(i, ovScreen);
            }
        }
    }
}

// ============================================================================
// Right-to-left geometry layout for TopBar controls
// ============================================================================

D2D1_RECT_F TopBarWindow::GetStartButtonRect() const {
    return D2D1::RectF(8.0f, 5.0f, 84.0f, surface_.DipHeight() - 5.0f);
}

D2D1_RECT_F TopBarWindow::GetMenuButtonRect() const {
    float w = surface_.DipWidth();
    return D2D1::RectF(w - 36.0f, 5.0f, w - 8.0f, surface_.DipHeight() - 5.0f);
}

D2D1_RECT_F TopBarWindow::GetExplorerButtonRect() const {
    D2D1_RECT_F menu = GetMenuButtonRect();
    return D2D1::RectF(menu.left - 30.0f, 5.0f, menu.left - 2.0f, surface_.DipHeight() - 5.0f);
}

D2D1_RECT_F TopBarWindow::GetBatteryButtonRect() const {
    D2D1_RECT_F exp = GetExplorerButtonRect();
    bool hasBat = sysStatus_ && sysStatus_->GetStatus().hasBattery;
    if (!hasBat) {
        return D2D1::RectF(exp.left - 8.0f, 5.0f, exp.left - 8.0f, surface_.DipHeight() - 5.0f);
    }
    return D2D1::RectF(exp.left - 68.0f, 5.0f, exp.left - 10.0f, surface_.DipHeight() - 5.0f);
}

D2D1_RECT_F TopBarWindow::GetNetworkButtonRect() const {
    D2D1_RECT_F bat = GetBatteryButtonRect();
    float right = (bat.right > bat.left) ? (bat.left - 2.0f) : bat.left;
    return D2D1::RectF(right - 28.0f, 5.0f, right, surface_.DipHeight() - 5.0f);
}

D2D1_RECT_F TopBarWindow::GetVolumeButtonRect() const {
    D2D1_RECT_F net = GetNetworkButtonRect();
    return D2D1::RectF(net.left - 30.0f, 5.0f, net.left - 2.0f, surface_.DipHeight() - 5.0f);
}

D2D1_RECT_F TopBarWindow::GetImeButtonRect() const {
    D2D1_RECT_F vol = GetVolumeButtonRect();
    return D2D1::RectF(vol.left - 30.0f, 5.0f, vol.left - 2.0f, surface_.DipHeight() - 5.0f);
}

D2D1_RECT_F TopBarWindow::GetTrayIconRect(size_t visibleIdx) const {
    D2D1_RECT_F ime = GetImeButtonRect();
    float rightEdge = ime.left - 12.0f; // Leaves space for hairline separator
    constexpr float iconSlotW = 28.0f;
    float idxFromRight = static_cast<float>(trayItems_.size() - visibleIdx);
    float left = rightEdge - idxFromRight * iconSlotW;
    return D2D1::RectF(left, 5.0f, left + 26.0f, surface_.DipHeight() - 5.0f);
}

D2D1_RECT_F TopBarWindow::GetOverflowButtonRect() const {
    float rightEdge = trayItems_.empty()
        ? (GetImeButtonRect().left - 12.0f)
        : (GetTrayIconRect(0).left - 4.0f);
    return D2D1::RectF(rightEdge - 24.0f, 5.0f, rightEdge, surface_.DipHeight() - 5.0f);
}

TopBarWindow::HitResult TopBarWindow::HitTest(float dipX, float dipY) const {
    auto inRect = [&](const D2D1_RECT_F& r) {
        return r.right > r.left && dipX >= r.left && dipX <= r.right && dipY >= r.top && dipY <= r.bottom;
    };

    if (inRect(GetStartButtonRect())) return { HitKind::StartButton, 0 };
    if (inRect(GetMenuButtonRect())) return { HitKind::MenuButton, 0 };
    if (inRect(GetExplorerButtonRect())) return { HitKind::ExplorerButton, 0 };
    if (inRect(GetBatteryButtonRect())) return { HitKind::BatteryButton, 0 };
    if (inRect(GetNetworkButtonRect())) return { HitKind::NetworkButton, 0 };
    if (inRect(GetVolumeButtonRect())) return { HitKind::VolumeButton, 0 };
    if (inRect(GetImeButtonRect())) return { HitKind::ImeButton, 0 };
    if (inRect(GetOverflowButtonRect())) return { HitKind::OverflowButton, 0 };

    for (size_t i = 0; i < trayItems_.size(); ++i) {
        if (inRect(GetTrayIconRect(i))) {
            return { HitKind::TrayIcon, static_cast<int>(i) };
        }
    }
    return {};
}

D2D1_RECT_F TopBarWindow::GetRectForHit(const HitResult& hit) const {
    switch (hit.kind) {
    case HitKind::StartButton:    return GetStartButtonRect();
    case HitKind::OverflowButton: return GetOverflowButtonRect();
    case HitKind::TrayIcon:
        if (hit.index >= 0 && hit.index < static_cast<int>(trayItems_.size()))
            return GetTrayIconRect(static_cast<size_t>(hit.index));
        break;
    case HitKind::ImeButton:      return GetImeButtonRect();
    case HitKind::VolumeButton:   return GetVolumeButtonRect();
    case HitKind::NetworkButton:  return GetNetworkButtonRect();
    case HitKind::BatteryButton:  return GetBatteryButtonRect();
    case HitKind::ExplorerButton: return GetExplorerButtonRect();
    case HitKind::MenuButton:     return GetMenuButtonRect();
    default: break;
    }
    return {};
}

void TopBarWindow::GetAnchorForRect(const D2D1_RECT_F& r, int& outCenterX, int& outBottomY) const {
    RECT winRc{};
    GetWindowRect(hwnd_, &winRc);
    float scale = surface_.Dpi() / 96.0f;
    outCenterX = winRc.left + static_cast<int>(std::lround(((r.left + r.right) * 0.5f) * scale));
    outBottomY = winRc.bottom + static_cast<int>(std::lround(4.0f * scale));
}

std::wstring TopBarWindow::GetTooltipForHit(const HitResult& hit) const {
    const auto st = sysStatus_ ? sysStatus_->GetStatus() : SystemStatusSnapshot{};
    switch (hit.kind) {
    case HitKind::OverflowButton:
        if (overflowCount_ > 0) {
            wchar_t buf[64]{};
            swprintf_s(buf, L"折叠托盘（%d 个已收纳图标 · 点击展开）", overflowCount_);
            return buf;
        }
        return L"托盘抽屉（点击查看或管理常驻图标）";
    case HitKind::TrayIcon:
        if (hit.index >= 0 && hit.index < static_cast<int>(trayItems_.size())) {
            return trayItems_[hit.index].tooltip;
        }
        return {};
    case HitKind::ImeButton:
        return st.imeTooltip;
    case HitKind::VolumeButton: {
        wchar_t buf[128]{};
        if (!st.hasAudio) return L"未检测到音频输出设备";
        if (st.muted) swprintf_s(buf, L"%s · 已静音（滚轮调节 / 点击展开）", st.audioDeviceName.c_str());
        else swprintf_s(buf, L"%s · 音量 %d%%（滚轮调节 / 点击展开）", st.audioDeviceName.c_str(), st.volumePct);
        return buf;
    }
    case HitKind::NetworkButton:
        return st.networkName;
    case HitKind::BatteryButton:
        return st.batteryTooltip;
    case HitKind::ExplorerButton:
        return L"打开文件管理器";
    case HitKind::MenuButton:
        return L"PaperShell 菜单与设置";
    default:
        return {};
    }
}

void TopBarWindow::ShowHoverTooltip() {
    if (flyout_.IsVisible() || startOpen_ || hover_.kind == HitKind::None || hover_.kind == HitKind::StartButton) {
        tooltip_.Hide();
        return;
    }

    if (hover_.kind == HitKind::TrayIcon && tray_ && hover_.index >= 0 && hover_.index < static_cast<int>(trayItems_.size())) {
        size_t svcIdx = trayItems_[hover_.index].serviceIndex;
        if (activePopupSvcIdx_ != static_cast<int>(svcIdx)) {
            if (activePopupSvcIdx_ >= 0) {
                tray_->SendPopupEvent(static_cast<size_t>(activePopupSvcIdx_), false, lastHoverScreenPt_);
            }
            tray_->SendPopupEvent(svcIdx, true, lastHoverScreenPt_);
            activePopupSvcIdx_ = static_cast<int>(svcIdx);
        }
        // If this v4 icon draws its own rich popup (e.g. QQ message box), don't cover it with our tooltip
        if (!tray_->ShouldShowDefaultTooltip(svcIdx)) {
            tooltip_.Hide();
            return;
        }
    }

    std::wstring tip = GetTooltipForHit(hover_);
    if (tip.empty()) {
        tooltip_.Hide();
        return;
    }
    D2D1_RECT_F r = GetRectForHit(hover_);
    int cx = 0, by = 0;
    GetAnchorForRect(r, cx, by);
    tooltip_.Show(tip, cx, by);
}

// ============================================================================
// Rendering
// ============================================================================

void TopBarWindow::Render() {
    ID2D1DeviceContext* ctx = surface_.BeginDraw();
    if (!ctx || !solidBrush_) return;

    const float w = surface_.DipWidth();
    const float h = surface_.DipHeight();
    const auto st = sysStatus_ ? sysStatus_->GetStatus() : SystemStatusSnapshot{};

    auto drawHoverPill = [&](const D2D1_RECT_F& r, bool active, bool hovered) {
        if (!active && !hovered) return;
        solidBrush_->SetColor(active ? PaperTheme::PaperActivePill : PaperTheme::PaperHoverPill);
        ctx->FillRoundedRectangle(D2D1::RoundedRect(r, 6.0f, 6.0f), solidBrush_.Get());
        if (active) {
            solidBrush_->SetColor(HexColor(0x2557D6, 0.35f));
            ctx->DrawRoundedRectangle(D2D1::RoundedRect(r, 6.0f, 6.0f), solidBrush_.Get(), 1.0f);
        }
    };

    // 1. Opaque real photographed cotton bond paper surface
    if (realPaperBrush_) {
        ctx->FillRectangle(D2D1::RectF(0, 0, w, h), realPaperBrush_.Get());
    } else {
        D2DContext::FillPaperRect(ctx, solidBrush_.Get(), D2D1::RectF(0, 0, w, h), PaperTheme::PaperTopBar, surface_.GetPaperGrain(), 0.22f);
    }

    // Crisp bottom cut hairline
    solidBrush_->SetColor(PaperTheme::EdgeHairline);
    ctx->DrawLine(D2D1::Point2F(0.0f, h - 0.5f), D2D1::Point2F(w, h - 0.5f), solidBrush_.Get(), 1.0f);

    // 2. Left: Start Button (modern folded-paper grid icon + "开始")
    {
        D2D1_RECT_F sr = GetStartButtonRect();
        bool hovered = (hover_.kind == HitKind::StartButton);
        drawHoverPill(sr, startOpen_, hovered);

        D2D1_COLOR_F accent = (startOpen_ || hovered) ? PaperTheme::AccentPen : PaperTheme::InkPrimary;
        solidBrush_->SetColor(accent);

        float ix = sr.left + 11.0f;
        float iy = (sr.top + sr.bottom) * 0.5f - 6.0f;
        float sq = 5.0f;
        float gap = 2.0f;
        ctx->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(ix, iy, ix + sq, iy + sq), 1.2f, 1.2f), solidBrush_.Get());
        ctx->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(ix + sq + gap, iy, ix + sq * 2 + gap, iy + sq), 1.2f, 1.2f), solidBrush_.Get());
        ctx->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(ix, iy + sq + gap, ix + sq, iy + sq * 2 + gap), 1.2f, 1.2f), solidBrush_.Get());
        ctx->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(ix + sq + gap, iy + sq + gap, ix + sq * 2 + gap, iy + sq * 2 + gap), 1.2f, 1.2f), solidBrush_.Get());

        if (fontStart_) {
            D2D1_RECT_F textRc = D2D1::RectF(ix + 18.0f, sr.top, sr.right - 6.0f, sr.bottom);
            ctx->DrawTextW(L"开始", 2, fontStart_.Get(), textRc, solidBrush_.Get());
        }
    }

    // 3. Center: Crisp Editorial Clock & Date
    {
        if (fontClock_) {
            float mid = w * 0.5f - 14.0f;
            D2D1_RECT_F timeRc = D2D1::RectF(mid - 80.0f, 0.0f, mid - 6.0f, h - 1.0f);
            D2D1_RECT_F dateRc = D2D1::RectF(mid + 6.0f, 0.0f, mid + 130.0f, h - 1.0f);
            solidBrush_->SetColor(PaperTheme::InkPrimary);
            ctx->DrawTextW(timeText_.c_str(), static_cast<UINT32>(timeText_.size()), fontClock_.Get(), timeRc, solidBrush_.Get());
            solidBrush_->SetColor(PaperTheme::InkSecondary);
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(mid, (h - 1.0f) * 0.5f), 1.4f, 1.4f), solidBrush_.Get());
            if (fontDate_) {
                ctx->DrawTextW(dateText_.c_str(), static_cast<UINT32>(dateText_.size()), fontDate_.Get(), dateRc, solidBrush_.Get());
            }
        }
    }

    // 4. Right: Overflow Drawer Chevron + Live Third-Party Tray Icons
    {
        D2D1_RECT_F ov = GetOverflowButtonRect();
        bool ovOpen = flyout_.IsVisible() && flyout_.CurrentMode() == TrayFlyoutWindow::Mode::Overflow;
        bool ovHov = (hover_.kind == HitKind::OverflowButton);
        drawHoverPill(ov, ovOpen, ovHov);

        solidBrush_->SetColor((ovOpen || ovHov) ? PaperTheme::AccentPen : PaperTheme::InkSecondary);
        float cx = (ov.left + ov.right) * 0.5f;
        float cy = (ov.top + ov.bottom) * 0.5f;
        if (ovOpen) {
            ctx->DrawLine(D2D1::Point2F(cx - 4.0f, cy - 1.5f), D2D1::Point2F(cx, cy + 2.5f), solidBrush_.Get(), 1.6f);
            ctx->DrawLine(D2D1::Point2F(cx, cy + 2.5f), D2D1::Point2F(cx + 4.0f, cy - 1.5f), solidBrush_.Get(), 1.6f);
        } else {
            ctx->DrawLine(D2D1::Point2F(cx - 4.0f, cy + 1.8f), D2D1::Point2F(cx, cy - 2.2f), solidBrush_.Get(), 1.6f);
            ctx->DrawLine(D2D1::Point2F(cx, cy - 2.2f), D2D1::Point2F(cx + 4.0f, cy + 1.8f), solidBrush_.Get(), 1.6f);
        }
        // Subtle dot indicator when hidden icons sit in overflow drawer
        if (overflowCount_ > 0 && !ovOpen) {
            solidBrush_->SetColor(PaperTheme::AccentPen);
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(ov.right - 4.5f, ov.top + 4.5f), 2.0f, 2.0f), solidBrush_.Get());
        }
    }

    for (size_t i = 0; i < trayItems_.size(); ++i) {
        D2D1_RECT_F tr = GetTrayIconRect(i);

        drawHoverPill(tr, false, hover_.kind == HitKind::TrayIcon && hover_.index == static_cast<int>(i));

        if (trayItems_[i].bitmap) {
            float cx = (tr.left + tr.right) * 0.5f;
            float cy = (tr.top + tr.bottom) * 0.5f;
            D2D1_RECT_F iconRc = D2D1::RectF(cx - 8.5f, cy - 8.5f, cx + 8.5f, cy + 8.5f);
            ctx->DrawBitmap(trayItems_[i].bitmap.Get(), iconRc, 1.0f, D2D1_INTERPOLATION_MODE_LINEAR);
        } else {
            solidBrush_->SetColor(PaperTheme::AccentPen);
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F((tr.left + tr.right) * 0.5f, (tr.top + tr.bottom) * 0.5f), 4.0f, 4.0f), solidBrush_.Get());
        }
    }

    // Subtle divider between 3rd-party tray and system status cluster
    {
        float divX = GetImeButtonRect().left - 6.0f;
        solidBrush_->SetColor(PaperTheme::DividerLine);
        ctx->DrawLine(D2D1::Point2F(divX, 9.0f), D2D1::Point2F(divX, h - 9.0f), solidBrush_.Get(), 1.0f);
    }

    // 5. System Status Cluster: IME | Volume | Network | Battery
    // 5a. IME / Input Language Badge
    {
        D2D1_RECT_F ir = GetImeButtonRect();
        bool hov = (hover_.kind == HitKind::ImeButton);
        drawHoverPill(ir, false, hov);

        D2D1_RECT_F badge = D2D1::RectF(ir.left + 4.0f, ir.top + 3.0f, ir.right - 4.0f, ir.bottom - 3.0f);
        solidBrush_->SetColor(hov ? PaperTheme::AccentPen : PaperTheme::EdgeStrong);
        ctx->DrawRoundedRectangle(D2D1::RoundedRect(badge, 4.0f, 4.0f), solidBrush_.Get(), 1.1f);
        solidBrush_->SetColor(hov ? PaperTheme::AccentPen : PaperTheme::InkPrimary);
        if (fontIme_) {
            ctx->DrawTextW(st.imeBadge.c_str(), static_cast<UINT32>(st.imeBadge.size()), fontIme_.Get(), badge, solidBrush_.Get());
        }
    }

    // 5b. Volume Icon (fountain-pen vector speaker)
    {
        D2D1_RECT_F vr = GetVolumeButtonRect();
        bool volOpen = flyout_.IsVisible() && flyout_.CurrentMode() == TrayFlyoutWindow::Mode::Volume;
        bool hov = (hover_.kind == HitKind::VolumeButton);
        drawHoverPill(vr, volOpen, hov);

        float cx = (vr.left + vr.right) * 0.5f;
        float cy = (vr.top + vr.bottom) * 0.5f;
        D2D1_COLOR_F col = st.muted ? PaperTheme::DangerInk : ((volOpen || hov) ? PaperTheme::AccentPen : PaperTheme::InkPrimary);
        solidBrush_->SetColor(col);

        ctx->FillRectangle(D2D1::RectF(cx - 7.5f, cy - 2.5f, cx - 4.2f, cy + 2.5f), solidBrush_.Get());
        ctx->DrawLine(D2D1::Point2F(cx - 4.2f, cy - 2.5f), D2D1::Point2F(cx - 0.2f, cy - 5.5f), solidBrush_.Get(), 1.6f);
        ctx->DrawLine(D2D1::Point2F(cx - 0.2f, cy - 5.5f), D2D1::Point2F(cx - 0.2f, cy + 5.5f), solidBrush_.Get(), 1.6f);
        ctx->DrawLine(D2D1::Point2F(cx - 0.2f, cy + 5.5f), D2D1::Point2F(cx - 4.2f, cy + 2.5f), solidBrush_.Get(), 1.6f);

        if (st.muted || st.volumePct == 0) {
            ctx->DrawLine(D2D1::Point2F(cx + 2.5f, cy - 3.0f), D2D1::Point2F(cx + 7.5f, cy + 3.0f), solidBrush_.Get(), 1.5f);
            ctx->DrawLine(D2D1::Point2F(cx + 7.5f, cy - 3.0f), D2D1::Point2F(cx + 2.5f, cy + 3.0f), solidBrush_.Get(), 1.5f);
        } else {
            ctx->DrawLine(D2D1::Point2F(cx + 3.0f, cy - 2.4f), D2D1::Point2F(cx + 3.0f, cy + 2.4f), solidBrush_.Get(), 1.4f);
            if (st.volumePct >= 45) {
                ctx->DrawLine(D2D1::Point2F(cx + 5.8f, cy - 4.2f), D2D1::Point2F(cx + 5.8f, cy + 4.2f), solidBrush_.Get(), 1.4f);
            }
            if (st.volumePct >= 80) {
                ctx->DrawLine(D2D1::Point2F(cx + 8.4f, cy - 5.8f), D2D1::Point2F(cx + 8.4f, cy + 5.8f), solidBrush_.Get(), 1.4f);
            }
        }
    }

    // 5c. Network Status Icon (Ethernet / Wi-Fi / Disconnected)
    {
        D2D1_RECT_F nr = GetNetworkButtonRect();
        bool hov = (hover_.kind == HitKind::NetworkButton);
        drawHoverPill(nr, false, hov);

        float cx = (nr.left + nr.right) * 0.5f;
        float cy = (nr.top + nr.bottom) * 0.5f;
        D2D1_COLOR_F col = (st.netKind == NetworkKind::Disconnected)
            ? PaperTheme::DangerInk
            : (hov ? PaperTheme::AccentPen : PaperTheme::InkPrimary);
        solidBrush_->SetColor(col);

        if (st.netKind == NetworkKind::WiFi) {
            // Crisp Wi-Fi bars / concentric arcs
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy + 4.8f), 1.6f, 1.6f), solidBrush_.Get());
            bool bar2 = st.wifiSignalPct >= 30;
            bool bar3 = st.wifiSignalPct >= 65;

            solidBrush_->SetColor(bar2 ? col : PaperTheme::EdgeStrong);
            ctx->DrawLine(D2D1::Point2F(cx - 3.6f, cy + 1.8f), D2D1::Point2F(cx, cy + 0.2f), solidBrush_.Get(), 1.5f);
            ctx->DrawLine(D2D1::Point2F(cx, cy + 0.2f), D2D1::Point2F(cx + 3.6f, cy + 1.8f), solidBrush_.Get(), 1.5f);

            solidBrush_->SetColor(bar3 ? col : PaperTheme::EdgeStrong);
            ctx->DrawLine(D2D1::Point2F(cx - 6.6f, cy - 1.4f), D2D1::Point2F(cx, cy - 4.2f), solidBrush_.Get(), 1.5f);
            ctx->DrawLine(D2D1::Point2F(cx, cy - 4.2f), D2D1::Point2F(cx + 6.6f, cy - 1.4f), solidBrush_.Get(), 1.5f);
        } else {
            // Clean Ethernet monitor + jack glyph
            D2D1_ROUNDED_RECT screen{ D2D1::RectF(cx - 6.5f, cy - 5.5f, cx + 6.5f, cy + 2.5f), 1.6f, 1.6f };
            ctx->DrawRoundedRectangle(screen, solidBrush_.Get(), 1.4f);
            ctx->DrawLine(D2D1::Point2F(cx, cy + 2.5f), D2D1::Point2F(cx, cy + 5.5f), solidBrush_.Get(), 1.5f);
            ctx->DrawLine(D2D1::Point2F(cx - 4.2f, cy + 5.5f), D2D1::Point2F(cx + 4.2f, cy + 5.5f), solidBrush_.Get(), 1.5f);

            if (st.netKind == NetworkKind::Disconnected) {
                ctx->DrawLine(D2D1::Point2F(cx - 3.0f, cy - 3.5f), D2D1::Point2F(cx + 3.0f, cy + 0.5f), solidBrush_.Get(), 1.5f);
                ctx->DrawLine(D2D1::Point2F(cx + 3.0f, cy - 3.5f), D2D1::Point2F(cx - 3.0f, cy + 0.5f), solidBrush_.Get(), 1.5f);
            }
        }
    }

    // 5d. Optional Battery Icon + Percentage (only on battery-powered devices)
    if (st.hasBattery) {
        D2D1_RECT_F br = GetBatteryButtonRect();
        bool hov = (hover_.kind == HitKind::BatteryButton);
        drawHoverPill(br, false, hov);

        float cy = (br.top + br.bottom) * 0.5f;
        bool lowBat = (!st.batteryCharging && st.batteryPct <= 20);
        D2D1_COLOR_F batCol = lowBat ? PaperTheme::DangerInk : (st.batteryCharging ? HexColor(0x1E7E5A) : (hov ? PaperTheme::AccentPen : PaperTheme::InkPrimary));

        D2D1_RECT_F body = D2D1::RectF(br.left + 6.0f, cy - 5.0f, br.left + 23.0f, cy + 5.0f);
        solidBrush_->SetColor(batCol);
        ctx->DrawRoundedRectangle(D2D1::RoundedRect(body, 2.0f, 2.0f), solidBrush_.Get(), 1.3f);
        ctx->FillRectangle(D2D1::RectF(body.right, cy - 2.2f, body.right + 2.2f, cy + 2.2f), solidBrush_.Get());

        float fillMaxW = (body.right - body.left) - 4.0f;
        float fillW = std::max(1.5f, fillMaxW * (std::clamp(st.batteryPct, 0, 100) / 100.0f));
        ctx->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(body.left + 2.0f, body.top + 2.0f, body.left + 2.0f + fillW, body.bottom - 2.0f), 1.0f, 1.0f), solidBrush_.Get());

        if (fontSmall_) {
            wchar_t pbuf[16]{};
            swprintf_s(pbuf, L"%d%%", st.batteryPct);
            solidBrush_->SetColor(lowBat ? PaperTheme::DangerInk : PaperTheme::InkSecondary);
            ctx->DrawTextW(pbuf, static_cast<UINT32>(wcslen(pbuf)), fontSmall_.Get(),
                           D2D1::RectF(body.right + 3.0f, br.top, br.right - 2.0f, br.bottom), solidBrush_.Get());
        }
    }

    // Subtle divider before Explorer + Menu
    {
        float divX = GetExplorerButtonRect().left - 5.0f;
        solidBrush_->SetColor(PaperTheme::DividerLine);
        ctx->DrawLine(D2D1::Point2F(divX, 9.0f), D2D1::Point2F(divX, h - 9.0f), solidBrush_.Get(), 1.0f);
    }

    // 6. Quick File Explorer Button (clean vector folder icon)
    {
        D2D1_RECT_F er = GetExplorerButtonRect();
        bool hov = (hover_.kind == HitKind::ExplorerButton);
        drawHoverPill(er, false, hov);

        solidBrush_->SetColor(hov ? PaperTheme::AccentPen : PaperTheme::InkSecondary);
        float cx = (er.left + er.right) * 0.5f;
        float cy = (er.top + er.bottom) * 0.5f;
        D2D1_ROUNDED_RECT folderBody{ D2D1::RectF(cx - 7.0f, cy - 4.0f, cx + 7.0f, cy + 5.5f), 1.8f, 1.8f };
        ctx->DrawRoundedRectangle(folderBody, solidBrush_.Get(), 1.4f);
        ctx->DrawLine(D2D1::Point2F(cx - 7.0f, cy - 4.0f), D2D1::Point2F(cx - 5.5f, cy - 6.0f), solidBrush_.Get(), 1.4f);
        ctx->DrawLine(D2D1::Point2F(cx - 5.5f, cy - 6.0f), D2D1::Point2F(cx - 1.0f, cy - 6.0f), solidBrush_.Get(), 1.4f);
        ctx->DrawLine(D2D1::Point2F(cx - 1.0f, cy - 6.0f), D2D1::Point2F(cx + 0.5f, cy - 4.0f), solidBrush_.Get(), 1.4f);
    }

    // 7. PaperShell Menu Button (three minimalist ink dots)
    {
        D2D1_RECT_F mr = GetMenuButtonRect();
        bool hov = (hover_.kind == HitKind::MenuButton);
        drawHoverPill(mr, false, hov);

        solidBrush_->SetColor(hov ? PaperTheme::AccentPen : PaperTheme::InkSecondary);
        float cx = (mr.left + mr.right) * 0.5f;
        float cy = (mr.top + mr.bottom) * 0.5f;
        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx - 5.0f, cy), 1.6f, 1.6f), solidBrush_.Get());
        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 1.6f, 1.6f), solidBrush_.Get());
        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx + 5.0f, cy), 1.6f, 1.6f), solidBrush_.Get());
    }

    surface_.EndDraw();
}

// ============================================================================
// Context Menus
// ============================================================================

void TopBarWindow::ShowPaperMenu(POINT screenPt) {
    HideFlyouts();
    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    AppendMenuW(menu, MF_STRING, CMD_SETTINGS, L"PaperShell 设置…");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, CMD_EXPLORER, L"打开文件管理器");
    AppendMenuW(menu, MF_STRING, CMD_REFRESH_APPS, L"重新扫描应用列表");
    AppendMenuW(menu, MF_STRING, CMD_REBROADCAST_TRAY, L"重新拉取托盘图标");

    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    HMENU powerMenu = CreatePopupMenu();
    AppendMenuW(powerMenu, MF_STRING, CMD_SLEEP, L"睡眠");
    AppendMenuW(powerMenu, MF_STRING, CMD_RESTART, L"重启");
    AppendMenuW(powerMenu, MF_STRING, CMD_SHUTDOWN, L"关机");
    AppendMenuW(powerMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(powerMenu, MF_STRING, CMD_LOCK, L"锁定");
    AppendMenuW(powerMenu, MF_STRING, CMD_SIGNOUT, L"注销");
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(powerMenu), L"电源");

    if (!hardShellMode_ && onExitShell) {
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, CMD_EXIT_SHELL, L"退出 PaperShell（恢复任务栏）");
    }

    SetForegroundWindow(hwnd_);
    UINT cmd = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTALIGN | TPM_TOPALIGN, screenPt.x, screenPt.y, hwnd_, nullptr);
    PostMessageW(hwnd_, WM_NULL, 0, 0);
    DestroyMenu(menu);

    switch (cmd) {
    case CMD_SETTINGS:
        if (onOpenSettings) onOpenSettings();
        break;
    case CMD_EXPLORER:
        if (onOpenFileExplorer) onOpenFileExplorer();
        break;
    case CMD_REFRESH_APPS:
        if (onRefreshApps) onRefreshApps();
        break;
    case CMD_REBROADCAST_TRAY:
        if (tray_) tray_->RequestRebroadcast();
        break;
    case CMD_TOGGLE_AUTOHIDE:
        if (onToggleDockAutoHide) onToggleDockAutoHide();
        break;
    case CMD_LOCK:
    case CMD_SIGNOUT:
    case CMD_SLEEP:
    case CMD_RESTART:
    case CMD_SHUTDOWN:
        ExecutePowerCommand(cmd);
        break;
    case CMD_EXIT_SHELL:
        if (onExitShell) onExitShell();
        break;
    default:
        break;
    }
}

void TopBarWindow::ShowVolumeContextMenu(POINT screenPt) {
    HideFlyouts();
    if (!sysStatus_) return;
    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    bool muted = sysStatus_->GetStatus().muted;
    AppendMenuW(menu, MF_STRING | (muted ? MF_CHECKED : 0), CMD_VOL_MUTE, muted ? L"取消静音" : L"静音");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, CMD_VOL_MIXER, L"打开音量混音器");
    AppendMenuW(menu, MF_STRING, CMD_VOL_SETTINGS, L"打开声音设置");

    SetForegroundWindow(hwnd_);
    UINT cmd = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTALIGN | TPM_TOPALIGN, screenPt.x, screenPt.y, hwnd_, nullptr);
    PostMessageW(hwnd_, WM_NULL, 0, 0);
    DestroyMenu(menu);

    if (cmd == CMD_VOL_MUTE) {
        sysStatus_->ToggleMute();
        Invalidate();
    } else if (cmd == CMD_VOL_MIXER) {
        SystemStatusService::OpenVolumeMixer();
    } else if (cmd == CMD_VOL_SETTINGS) {
        SystemStatusService::OpenSoundSettings();
    }
}

void TopBarWindow::ShowNetworkContextMenu(POINT screenPt) {
    HideFlyouts();
    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    AppendMenuW(menu, MF_STRING, CMD_NET_WIFI, L"Wi-Fi 与无线网络设置");
    AppendMenuW(menu, MF_STRING, CMD_NET_SETTINGS, L"网络和 Internet 设置");

    SetForegroundWindow(hwnd_);
    UINT cmd = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_RIGHTALIGN | TPM_TOPALIGN, screenPt.x, screenPt.y, hwnd_, nullptr);
    PostMessageW(hwnd_, WM_NULL, 0, 0);
    DestroyMenu(menu);

    if (cmd == CMD_NET_WIFI) {
        SystemStatusService::OpenNetworkSettings(true);
    } else if (cmd == CMD_NET_SETTINGS) {
        SystemStatusService::OpenNetworkSettings(false);
    }
}

// ============================================================================
// Window Procedure & Event Handling
// ============================================================================

LRESULT CALLBACK TopBarWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    TopBarWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<TopBarWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<TopBarWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self) return self->HandleMessage(msg, wParam, lParam);
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT TopBarWindow::HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_PAPERSHELL_APPBAR:
        if (appBar_) appBar_->HandleAppBarNotification(wParam, lParam);
        return 0;

    case WM_DISPLAYCHANGE:
    case WM_DPICHANGED: {
        UINT dpi = GetDpiForWindow(hwnd_);
        int barPxH = static_cast<int>(std::lround(settings_.topBarHeightDip * dpi / 96.0f));
        if (appBar_) appBar_->UpdateTopBar(barPxH);
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        surface_.Resize(
            static_cast<UINT>(std::max<LONG>(1, rc.right - rc.left)),
            static_cast<UINT>(std::max<LONG>(1, rc.bottom - rc.top)),
            static_cast<float>(dpi)
        );
        Invalidate();
        return 0;
    }

    case WM_SIZE: {
        UINT w = LOWORD(lParam);
        UINT h = HIWORD(lParam);
        if (w > 0 && h > 0) {
            surface_.Resize(w, h, static_cast<float>(GetDpiForWindow(hwnd_)));
            Invalidate();
        }
        return 0;
    }

    case WM_TIMER:
        if (wParam == kTimerClock) {
            if (!hiddenForFullscreen_) {
                UpdateClockText(true);
                ++slowPollTick_;
                if (slowPollTick_ >= 3) {
                    slowPollTick_ = 0;
                    if (sysStatus_ && sysStatus_->Refresh(true)) {
                        Invalidate();
                    }
                    if (tray_) {
                        tray_->EnsureTopmostZOrder();
                        tray_->PruneDeadIcons();
                    }
                }
            }
        } else if (wParam == kTimerFastStatus) {
            UpdateFullscreenVisibility();
            if (!hiddenForFullscreen_ && sysStatus_ && sysStatus_->Refresh(false)) {
                if (flyout_.IsVisible() && flyout_.CurrentMode() == TrayFlyoutWindow::Mode::Volume) {
                    flyout_.RefreshIfVisible();
                }
                Invalidate();
            }
        } else if (wParam == kTimerTooltip) {
            KillTimer(hwnd_, kTimerTooltip);
            ShowHoverTooltip();
        }
        return 0;

    case WM_MOUSEWHEEL: {
        if (hover_.kind == HitKind::VolumeButton && sysStatus_) {
            int delta = GET_WHEEL_DELTA_WPARAM(wParam);
            sysStatus_->AdjustVolume((delta > 0) ? 4 : -4);
            Invalidate();
            if (flyout_.IsVisible() && flyout_.CurrentMode() == TrayFlyoutWindow::Mode::Volume) {
                flyout_.RefreshIfVisible();
            } else {
                ShowHoverTooltip();
            }
            return 0;
        }
        break;
    }

    case WM_MOUSEMOVE: {
        if (!trackingMouse_) {
            TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd_, 0 };
            TrackMouseEvent(&tme);
            trackingMouse_ = true;
        }
        POINT screenPt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        ClientToScreen(hwnd_, &screenPt);
        lastHoverScreenPt_ = screenPt;

        float scale = 96.0f / surface_.Dpi();
        HitResult hit = HitTest(GET_X_LPARAM(lParam) * scale, GET_Y_LPARAM(lParam) * scale);

        // Always forward live WM_MOUSEMOVE to hovered tray icons so apps like QQ/WeChat open their message box!
        if (hit.kind == HitKind::TrayIcon && tray_ && hit.index >= 0 && hit.index < static_cast<int>(trayItems_.size())) {
            tray_->SendMouseEvent(trayItems_[hit.index].serviceIndex, WM_MOUSEMOVE, screenPt);
        }

        if (hit != hover_) {
            if (activePopupSvcIdx_ >= 0 && tray_) {
                tray_->SendPopupEvent(static_cast<size_t>(activePopupSvcIdx_), false, screenPt);
                activePopupSvcIdx_ = -1;
            }
            hover_ = hit;
            tooltip_.Hide();
            KillTimer(hwnd_, kTimerTooltip);
            if (hover_.kind != HitKind::None && hover_.kind != HitKind::StartButton && !flyout_.IsVisible()) {
                SetTimer(hwnd_, kTimerTooltip, 280, nullptr);
            }
            Invalidate();
        }
        return 0;
    }

    case WM_MOUSELEAVE:
        trackingMouse_ = false;
        KillTimer(hwnd_, kTimerTooltip);
        tooltip_.Hide();
        if (activePopupSvcIdx_ >= 0 && tray_) {
            tray_->SendPopupEvent(static_cast<size_t>(activePopupSvcIdx_), false, lastHoverScreenPt_);
            activePopupSvcIdx_ = -1;
        }
        if (hover_.kind != HitKind::None) {
            hover_ = {};
            Invalidate();
        }
        return 0;

    case WM_LBUTTONDOWN: {
        tooltip_.Hide();
        KillTimer(hwnd_, kTimerTooltip);
        float scale = 96.0f / surface_.Dpi();
        HitResult hit = HitTest(GET_X_LPARAM(lParam) * scale, GET_Y_LPARAM(lParam) * scale);
        if (hit.kind == HitKind::TrayIcon && tray_ && hit.index >= 0 && hit.index < static_cast<int>(trayItems_.size())) {
            POINT screenPt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
            ClientToScreen(hwnd_, &screenPt);
            tray_->SendMouseEvent(trayItems_[hit.index].serviceIndex, WM_LBUTTONDOWN, screenPt);
        }
        return 0;
    }

    case WM_LBUTTONUP: {
        tooltip_.Hide();
        float scale = 96.0f / surface_.Dpi();
        HitResult hit = HitTest(GET_X_LPARAM(lParam) * scale, GET_Y_LPARAM(lParam) * scale);
        POINT screenPt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        ClientToScreen(hwnd_, &screenPt);

        if (hit.kind == HitKind::StartButton) {
            flyout_.Hide();
            if (onToggleStart) onToggleStart();
        } else if (hit.kind == HitKind::OverflowButton) {
            int cx = 0, by = 0;
            GetAnchorForRect(GetOverflowButtonRect(), cx, by);
            flyout_.ShowOverflow(cx, by);
            Invalidate();
        } else if (hit.kind == HitKind::VolumeButton) {
            int cx = 0, by = 0;
            GetAnchorForRect(GetVolumeButtonRect(), cx, by);
            flyout_.ShowVolume(cx, by);
            Invalidate();
        } else if (hit.kind == HitKind::NetworkButton) {
            flyout_.Hide();
            bool wifi = sysStatus_ && sysStatus_->GetStatus().netKind == NetworkKind::WiFi;
            SystemStatusService::OpenNetworkSettings(wifi);
        } else if (hit.kind == HitKind::ImeButton) {
            flyout_.Hide();
            if (sysStatus_) {
                sysStatus_->SwitchInputLanguage();
                sysStatus_->Refresh(false);
                Invalidate();
            }
        } else if (hit.kind == HitKind::BatteryButton) {
            flyout_.Hide();
            ShellExecuteW(nullptr, L"open", L"ms-settings:powersleep", nullptr, nullptr, SW_SHOWNORMAL);
        } else if (hit.kind == HitKind::ExplorerButton) {
            flyout_.Hide();
            if (onOpenFileExplorer) onOpenFileExplorer();
        } else if (hit.kind == HitKind::MenuButton) {
            ShowPaperMenu(screenPt);
        } else if (hit.kind == HitKind::TrayIcon && tray_ && hit.index >= 0 && hit.index < static_cast<int>(trayItems_.size())) {
            flyout_.Hide();
            tray_->SendMouseEvent(trayItems_[hit.index].serviceIndex, WM_LBUTTONUP, screenPt);
        }
        return 0;
    }

    case WM_LBUTTONDBLCLK: {
        tooltip_.Hide();
        float scale = 96.0f / surface_.Dpi();
        HitResult hit = HitTest(GET_X_LPARAM(lParam) * scale, GET_Y_LPARAM(lParam) * scale);
        POINT screenPt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        ClientToScreen(hwnd_, &screenPt);

        if (hit.kind == HitKind::TrayIcon && tray_ && hit.index >= 0 && hit.index < static_cast<int>(trayItems_.size())) {
            tray_->SendMouseEvent(trayItems_[hit.index].serviceIndex, WM_LBUTTONDBLCLK, screenPt);
        }
        return 0;
    }

    case WM_RBUTTONDOWN: {
        tooltip_.Hide();
        if ((GetKeyState(VK_CONTROL) & 0x8000) == 0) {
            float scale = 96.0f / surface_.Dpi();
            HitResult hit = HitTest(GET_X_LPARAM(lParam) * scale, GET_Y_LPARAM(lParam) * scale);
            if (hit.kind == HitKind::TrayIcon && tray_ && hit.index >= 0 && hit.index < static_cast<int>(trayItems_.size())) {
                POINT screenPt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
                ClientToScreen(hwnd_, &screenPt);
                tray_->SendMouseEvent(trayItems_[hit.index].serviceIndex, WM_RBUTTONDOWN, screenPt);
            }
        }
        return 0;
    }

    case WM_RBUTTONUP: {
        tooltip_.Hide();
        float scale = 96.0f / surface_.Dpi();
        HitResult hit = HitTest(GET_X_LPARAM(lParam) * scale, GET_Y_LPARAM(lParam) * scale);
        POINT screenPt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        ClientToScreen(hwnd_, &screenPt);

        if (hit.kind == HitKind::TrayIcon && tray_ && hit.index >= 0 && hit.index < static_cast<int>(trayItems_.size())) {
            if ((GetKeyState(VK_CONTROL) & 0x8000) != 0) {
                // Ctrl+Right-Click moves this icon cleanly into the Overflow drawer
                tray_->TogglePinnedToTopBar(trayItems_[hit.index].serviceIndex);
            } else {
                flyout_.Hide();
                tray_->SendMouseEvent(trayItems_[hit.index].serviceIndex, WM_RBUTTONUP, screenPt);
            }
        } else if (hit.kind == HitKind::VolumeButton) {
            ShowVolumeContextMenu(screenPt);
        } else if (hit.kind == HitKind::NetworkButton) {
            ShowNetworkContextMenu(screenPt);
        } else if (hit.kind == HitKind::ImeButton) {
            SystemStatusService::OpenLanguageSettings();
        } else {
            ShowPaperMenu(screenPt);
        }
        return 0;
    }

    case WM_MBUTTONUP: {
        tooltip_.Hide();
        float scale = 96.0f / surface_.Dpi();
        HitResult hit = HitTest(GET_X_LPARAM(lParam) * scale, GET_Y_LPARAM(lParam) * scale);
        POINT screenPt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        ClientToScreen(hwnd_, &screenPt);

        if (hit.kind == HitKind::TrayIcon && tray_ && hit.index >= 0 && hit.index < static_cast<int>(trayItems_.size())) {
            tray_->SendMouseEvent(trayItems_[hit.index].serviceIndex, WM_MBUTTONUP, screenPt);
        } else if (hit.kind == HitKind::VolumeButton && sysStatus_) {
            sysStatus_->ToggleMute();
            Invalidate();
        }
        return 0;
    }

    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;

    case WM_ERASEBKGND:
        return 1;

    default:
        break;
    }
    return DefWindowProcW(hwnd_, msg, wParam, lParam);
}

} // namespace PaperShell
