#include "ui/DockWindow.h"
#include "render/PaperTheme.h"

#include <dwmapi.h>
#include <knownfolders.h>
#include <shellapi.h>
#include <shlobj.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <sstream>
#include <unordered_set>

namespace PaperShell {

namespace {

constexpr wchar_t kDockClass[] = L"PaperShellDock";
constexpr wchar_t kDockMenuHostClass[] = L"PaperShellDockMenuHost";
constexpr UINT_PTR kTimerHideDelay = 11;
constexpr UINT_PTR kTimerPreviewShow = 12;
constexpr UINT_PTR kTimerPreviewHide = 13;
constexpr UINT_PTR kTimerOverlapCheck = 14;

constexpr float kTooltipBandDip = 36.0f;
constexpr float kDividerWidthDip = 14.0f;
constexpr float kDockPaddingX = 14.0f;
constexpr float kDragStartThresholdDip = 6.0f;

std::wstring ToLowerStr(std::wstring s) {
    for (auto& ch : s) {
        if (ch >= L'A' && ch <= L'Z') ch = static_cast<wchar_t>(ch - L'A' + L'a');
    }
    return s;
}

std::wstring FileNameLower(const std::wstring& path) {
    if (path.empty()) return {};
    size_t pos = path.find_last_of(L"\\/");
    std::wstring name = (pos != std::wstring::npos) ? path.substr(pos + 1) : path;
    return ToLowerStr(std::move(name));
}

// Normalizes launcher stubs to their real running executable name so pinned & running match seamlessly
std::wstring CanonicalExeKey(const std::wstring& path) {
    std::wstring f = FileNameLower(path);
    if (f == L"wt.exe") return L"windowsterminal.exe";
    return f;
}

bool IsExplorerExePath(const std::wstring& path) {
    return FileNameLower(path) == L"explorer.exe";
}

bool IsUwpFrameHost(const std::wstring& path) {
    return FileNameLower(path) == L"applicationframehost.exe";
}

std::wstring MakeAppKey(
    const std::wstring& exePath,
    const std::wstring& aumid,
    const std::wstring& title,
    HWND fallbackHwnd
) {
    if (!aumid.empty()) {
        return L"aumid:" + ToLowerStr(aumid);
    }
    if (!exePath.empty() && !IsUwpFrameHost(exePath)) {
        std::wstring canon = CanonicalExeKey(exePath);
        if (!canon.empty()) return L"exe:" + canon;
    }
    if (!title.empty()) {
        return L"uwp:" + ToLowerStr(title);
    }
    return L"hwnd:" + std::to_wstring(reinterpret_cast<uintptr_t>(fallbackHwnd));
}

enum DockMenuCmd : UINT {
    DOCK_CMD_ACTIVATE = 2001,
    DOCK_CMD_MINIMIZE = 2002,
    DOCK_CMD_MAX_RESTORE = 2003,
    DOCK_CMD_TOPMOST = 2004,
    DOCK_CMD_SNAP_LEFT = 2005,
    DOCK_CMD_SNAP_RIGHT = 2006,
    DOCK_CMD_SNAP_TOP = 2007,
    DOCK_CMD_SNAP_BOTTOM = 2008,
    DOCK_CMD_SNAP_CENTER = 2009,
    DOCK_CMD_SNAP_NEXT_MON = 2010,
    DOCK_CMD_NEW_WINDOW = 2011,
    DOCK_CMD_RUN_ADMIN = 2012,
    DOCK_CMD_OPEN_LOC = 2013,
    DOCK_CMD_PIN = 2014,
    DOCK_CMD_UNPIN = 2015,
    DOCK_CMD_MOVE_LEFT = 2016,
    DOCK_CMD_MOVE_RIGHT = 2017,
    DOCK_CMD_CLOSE = 2018,
    DOCK_CMD_CLOSE_ALL = 2019,
    DOCK_CMD_MINIMIZE_ALL = 2020,
    DOCK_CMD_TERMINATE = 2021,

    DOCK_CMD_FOCUS_WIN_BASE = 2200, // 2200..2231 for per-window focus submenu items

    DOCK_BG_SHOW_DESKTOP = 2102,
    DOCK_BG_RESTORE_ALL = 2103,
    DOCK_BG_SETTINGS = 2104
};

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::wstring SanitizeTsvField(std::wstring s) {
    for (auto& ch : s) {
        if (ch == L'\t' || ch == L'\r' || ch == L'\n') ch = L' ';
    }
    return s;
}

std::wstring GetDockPinsPath() {
    PWSTR appData = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, KF_FLAG_CREATE, nullptr, &appData)) && appData) {
        std::wstring dir = std::wstring(appData) + L"\\PaperShell";
        CoTaskMemFree(appData);
        CreateDirectoryW(dir.c_str(), nullptr);
        return dir + L"\\dock_pins.tsv";
    }
    return L"dock_pins.tsv";
}

bool LoadFileIconPixels(IWICImagingFactory* wic, const std::wstring& path, IconPixels& out) {
    if (path.empty()) return false;
    return IconConverter::LoadHighResFileIcon(wic, path, 128, out);
}

std::wstring ExpandEnv(const wchar_t* raw) {
    wchar_t buf[MAX_PATH * 2]{};
    DWORD n = ExpandEnvironmentStringsW(raw, buf, ARRAYSIZE(buf));
    if (n > 0 && n < ARRAYSIZE(buf)) return std::wstring(buf);
    return raw;
}

} // namespace

bool DockWindow::Initialize(
    HINSTANCE hInst,
    const D2DContext& d2d,
    AppBarManager& appBar,
    WindowTracker& tracker,
    AppCatalog& catalog,
    const ShellSettings& settings
) {
    Shutdown();
    d2d_ = &d2d;
    appBar_ = &appBar;
    tracker_ = &tracker;
    catalog_ = &catalog;
    settings_ = settings;
    displayMode_ = settings_.dockDisplayMode;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &DockWindow::WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kDockClass;
    RegisterClassExW(&wc);

    WNDCLASSEXW mhc{};
    mhc.cbSize = sizeof(mhc);
    mhc.lpfnWndProc = &DefWindowProcW;
    mhc.hInstance = hInst;
    mhc.lpszClassName = kDockMenuHostClass;
    RegisterClassExW(&mhc);

    // 1x1 fully transparent topmost non-NOACTIVATE owner window so Win32 popup menus (#32768)
    // and their submenus always stack strictly ABOVE the DirectComposition WS_EX_NOACTIVATE Dock!
    menuHostHwnd_ = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED,
        kDockMenuHostClass,
        L"PaperShell Dock Menu Host",
        WS_POPUP,
        0, 0, 1, 1,
        nullptr, nullptr, hInst, nullptr
    );
    if (menuHostHwnd_) {
        SetLayeredWindowAttributes(menuHostHwnd_, 0, 0, LWA_ALPHA);
    }

    hwnd_ = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_NOREDIRECTIONBITMAP,
        kDockClass,
        L"PaperShell Dock",
        WS_POPUP | WS_VISIBLE,
        0, 0, 400, 10,
        nullptr, nullptr, hInst, this
    );
    if (!hwnd_) return false;

    UINT dpi = GetDpiForWindow(hwnd_);
    if (!surface_.Initialize(*d2d_, hwnd_, 400, 10, static_cast<float>(dpi))) {
        return false;
    }
    surface_.GetContext()->CreateSolidColorBrush(PaperTheme::InkPrimary, &solidBrush_);
    float texStrength = static_cast<float>(settings_.textureStrengthPct) / 100.0f;
    d2d_->GetTextures().CreateTintedPaperBrush(surface_.GetContext(), PaperTheme::PaperCard, realPaperBrush_, texStrength);

    d2d_->CreateTextFormat(12.0f, DWRITE_FONT_WEIGHT_MEDIUM, fontTooltip_, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    d2d_->CreateTextFormat(15.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, fontFallbackGlyph_, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    preview_.Initialize(hInst, *d2d_, settings_);
    preview_.onActivateWindow = [this](HWND target) {
        WindowTracker::BringToFront(target);
        activePreviewIndex_ = -1;
        if (ShouldAutoHideNow()) {
            BeginHide();
        }
    };
    preview_.onCloseWindow = [](HWND target) {
        WindowTracker::CloseWindow(target);
    };
    preview_.onMouseLeft = [this]() {
        if (!hwnd_) return;
        SetTimer(hwnd_, kTimerPreviewHide, 180, nullptr);
        if (ShouldAutoHideNow() && !menuOpen_ && expandedWindow_) {
            SetTimer(hwnd_, kTimerHideDelay, static_cast<UINT>(settings_.dockHideDelayMs), nullptr);
        }
    };

    LoadPins();

    // Start hidden or visible according to Dock display mode
    bool startHidden = (displayMode_ == DockDisplayMode::AutoHide);
    revealProgress_ = startHidden ? 0.0f : 1.0f;
    revealTarget_ = revealProgress_;
    expandedWindow_ = !startHidden;

    RefreshItems();
    if (displayMode_ == DockDisplayMode::SmartHide) {
        EvaluateSmartHide();
    }
    return true;
}

void DockWindow::Shutdown() {
    animActive_ = false;
    animating_ = false;
    if (hwnd_) {
        KillTimer(hwnd_, kTimerHideDelay);
        KillTimer(hwnd_, kTimerPreviewShow);
        KillTimer(hwnd_, kTimerPreviewHide);
        KillTimer(hwnd_, kTimerOverlapCheck);
    }
    preview_.Shutdown();
    activePreviewIndex_ = -1;
    pendingPreviewIndex_ = -1;
    pressIndex_ = -1;
    dragging_ = false;
    items_.clear();
    pinnedDefs_.clear();
    unpinnedOrder_.clear();
    prevVisualRelX_.clear();
    iconBitmapCache_.clear();
    cachedTooltipLayout_.Reset();
    cachedTooltipText_.clear();
    cachedTooltipWidth_ = 0.0f;
    solidBrush_.Reset();
    realPaperBrush_.Reset();
    fontTooltip_.Reset();
    fontFallbackGlyph_.Reset();
    surface_.Shutdown();
    if (menuHostHwnd_) {
        DestroyWindow(menuHostHwnd_);
        menuHostHwnd_ = nullptr;
    }
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
}

void DockWindow::LoadPins() {
    pinnedDefs_.clear();
    std::wstring path = GetDockPinsPath();

    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        RebuildDefaultPins();
        SavePins();
        return;
    }

    auto* wic = d2d_ ? d2d_->GetWICFactory() : nullptr;
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) {
        RebuildDefaultPins();
        return;
    }

    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;

        std::vector<std::wstring> cols;
        size_t start = 0;
        while (true) {
            size_t tab = line.find('\t', start);
            if (tab == std::string::npos) {
                cols.push_back(Utf8ToWide(line.substr(start)));
                break;
            }
            cols.push_back(Utf8ToWide(line.substr(start, tab - start)));
            start = tab + 1;
        }
        if (cols.size() < 2) continue;

        PinnedDef def;
        def.title = cols[0];
        def.target = cols[1];
        if (cols.size() >= 3) def.aumid = cols[2];
        if (cols.size() >= 4) def.fallbackKeyword = cols[3];

        if (!def.target.empty()) {
            LoadFileIconPixels(wic, def.target, def.icon);
        }
        pinnedDefs_.push_back(std::move(def));
    }
}

void DockWindow::SavePins() const {
    std::wstring path = GetDockPinsPath();
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) return;

    for (const auto& def : pinnedDefs_) {
        std::wstring line = SanitizeTsvField(def.title) + L"\t" +
                            SanitizeTsvField(def.target) + L"\t" +
                            SanitizeTsvField(def.aumid) + L"\t" +
                            SanitizeTsvField(def.fallbackKeyword);
        out << WideToUtf8(line) << "\n";
    }
}

int DockWindow::FindPinnedIndex(const std::wstring& exePath, const std::wstring& aumid, const std::wstring& appKey) const {
    std::wstring canonExe = (!exePath.empty() && !IsUwpFrameHost(exePath)) ? CanonicalExeKey(exePath) : L"";
    std::wstring aumidLow = ToLowerStr(aumid);

    for (size_t i = 0; i < pinnedDefs_.size(); ++i) {
        const auto& p = pinnedDefs_[i];
        if (!aumidLow.empty() && !p.aumid.empty() && ToLowerStr(p.aumid) == aumidLow) {
            return static_cast<int>(i);
        }
        if (!canonExe.empty() && !p.target.empty() && !IsUwpFrameHost(p.target)) {
            if (CanonicalExeKey(p.target) == canonExe) {
                return static_cast<int>(i);
            }
        }
        if (!appKey.empty()) {
            std::wstring pKey = MakeAppKey(p.target, p.aumid, p.title, nullptr);
            if (pKey == appKey) return static_cast<int>(i);
        }
    }
    return -1;
}

void DockWindow::PinAppToDockAt(
    const std::wstring& title,
    const std::wstring& exePath,
    const std::wstring& aumid,
    HWND sourceHwnd,
    int insertIdx
) {
    std::wstring resolvedTarget = exePath;
    std::wstring resolvedAumid = aumid;
    std::wstring resolvedTitle = title;
    IconPixels resolvedIcon;

    // Resolve UWP apps hosted inside ApplicationFrameHost.exe to their real AUMID via AppCatalog
    if (IsUwpFrameHost(resolvedTarget)) {
        resolvedTarget.clear();
        if (catalog_ && catalog_->IsReady() && !title.empty()) {
            if (auto app = catalog_->FindByHint(title)) {
                resolvedAumid = app->aumid.empty() ? app->id : app->aumid;
                resolvedTitle = app->name;
                resolvedIcon = app->icon;
            }
        }
    }

    if (resolvedTarget.empty() && resolvedAumid.empty()) return;
    std::wstring newKey = MakeAppKey(resolvedTarget, resolvedAumid, resolvedTitle, sourceHwnd);
    if (FindPinnedIndex(resolvedTarget, resolvedAumid, newKey) >= 0) return;

    PinnedDef def;
    def.target = resolvedTarget;
    def.aumid = resolvedAumid;
    def.title = resolvedTarget.empty() ? resolvedTitle : WindowTracker::QueryFriendlyAppName(resolvedTarget, resolvedTitle);
    if (def.title.empty()) def.title = title;

    auto* wic = d2d_ ? d2d_->GetWICFactory() : nullptr;
    if (resolvedIcon.IsValid()) {
        def.icon = std::move(resolvedIcon);
    } else if (!resolvedTarget.empty()) {
        LoadFileIconPixels(wic, resolvedTarget, def.icon);
    }
    if (!def.icon.IsValid() && tracker_ && sourceHwnd) {
        for (const auto& w : tracker_->GetWindows()) {
            if (w.hwnd == sourceHwnd && w.icon && w.icon->IsValid()) {
                def.icon = *w.icon;
                break;
            }
        }
    }

    int clampedIdx = (insertIdx < 0 || insertIdx > static_cast<int>(pinnedDefs_.size()))
        ? static_cast<int>(pinnedDefs_.size())
        : insertIdx;
    pinnedDefs_.insert(pinnedDefs_.begin() + clampedIdx, std::move(def));

    // Remove from unpinned ordering if present
    unpinnedOrder_.erase(
        std::remove(unpinnedOrder_.begin(), unpinnedOrder_.end(), newKey),
        unpinnedOrder_.end()
    );

    SavePins();
    RefreshItems();
}

void DockWindow::UnpinAt(size_t pinIdx) {
    if (pinIdx >= pinnedDefs_.size()) return;
    pinnedDefs_.erase(pinnedDefs_.begin() + static_cast<ptrdiff_t>(pinIdx));
    SavePins();
    RefreshItems();
}

void DockWindow::MovePin(size_t pinIdx, int delta) {
    if (pinIdx >= pinnedDefs_.size()) return;
    int newIdx = static_cast<int>(pinIdx) + delta;
    if (newIdx < 0 || newIdx >= static_cast<int>(pinnedDefs_.size())) return;
    std::swap(pinnedDefs_[pinIdx], pinnedDefs_[static_cast<size_t>(newIdx)]);
    SavePins();
    RefreshItems();
}

void DockWindow::RebuildDefaultPins() {
    pinnedDefs_.clear();
    auto* wic = d2d_ ? d2d_->GetWICFactory() : nullptr;

    auto addPin = [&](const wchar_t* title, const std::wstring& exePath, const wchar_t* keyword) {
        PinnedDef def;
        def.title = title;
        def.target = exePath;
        def.fallbackKeyword = keyword;
        if (!exePath.empty()) {
            LoadFileIconPixels(wic, exePath, def.icon);
        }
        pinnedDefs_.push_back(std::move(def));
    };

    addPin(L"文件管理器", ExpandEnv(L"%WINDIR%\\explorer.exe"), L"explorer");
    addPin(L"终端", ExpandEnv(L"%LOCALAPPDATA%\\Microsoft\\WindowsApps\\wt.exe"), L"terminal");
    if (!pinnedDefs_.back().icon.IsValid()) {
        pinnedDefs_.back().target = ExpandEnv(L"%WINDIR%\\System32\\WindowsPowerShell\\v1.0\\powershell.exe");
        LoadFileIconPixels(wic, pinnedDefs_.back().target, pinnedDefs_.back().icon);
    }

    std::wstring edgePath = L"C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge.exe";
    if (GetFileAttributesW(edgePath.c_str()) != INVALID_FILE_ATTRIBUTES) {
        addPin(L"Edge 浏览器", edgePath, L"edge");
    }
    addPin(L"记事本", ExpandEnv(L"%WINDIR%\\System32\\notepad.exe"), L"notepad");
}

void DockWindow::RefreshItems() {
    if (!hwnd_ || !surface_.GetContext()) return;
    if (dragging_) {
        pendingRefreshAfterDrag_ = true;
        return;
    }

    // Snapshot previous horizontal positions & hover animations keyed by appKey
    // so pinning/unpinning/reordering glides smoothly instead of snapping!
    std::unordered_map<std::wstring, float> prevHover;
    for (const auto& old : items_) {
        if (!old.appKey.empty()) {
            if (old.hasVisualPos) {
                prevVisualRelX_[old.appKey] = old.visualCenterRelX;
            }
            prevHover[old.appKey] = old.hoverAnim;
        }
    }

    items_.clear();
    pinnedCount_ = 0;

    // 1. Left side: Pinned apps (each pinned app absorbs all its running windows)
    for (auto& def : pinnedDefs_) {
        DockEntry entry;
        entry.isPinned = true;
        entry.title = def.title;
        entry.launchTarget = def.target;
        entry.aumid = def.aumid;

        // Grab better/higher-res icon from AppCatalog for UWP / store pins once scan finishes
        if ((!def.icon.IsValid() || def.icon.width < 96) && catalog_ && catalog_->IsReady()) {
            AppEntryPtr app;
            if (!def.aumid.empty()) {
                app = catalog_->FindById(def.aumid);
            }
            if (!app && !def.fallbackKeyword.empty()) {
                app = catalog_->FindByHint(def.fallbackKeyword);
            }
            if (!app && !def.title.empty()) {
                app = catalog_->FindByHint(def.title);
            }
            if (app && app->icon.IsValid() && (!def.icon.IsValid() || app->icon.width > def.icon.width)) {
                def.icon = app->icon;
                if (def.aumid.empty() && !app->aumid.empty()) {
                    def.aumid = app->aumid;
                    entry.aumid = app->aumid;
                }
            }
        }

        entry.appKey = MakeAppKey(entry.launchTarget, entry.aumid, entry.title, nullptr);
        if (def.icon.IsValid()) {
            auto cit = iconBitmapCache_.find(entry.appKey);
            if (cit != iconBitmapCache_.end() && cit->second) {
                entry.bitmap = cit->second;
            } else if (IconConverter::PixelsToD2DBitmap(surface_.GetContext(), def.icon, entry.bitmap)) {
                iconBitmapCache_[entry.appKey] = entry.bitmap;
            }
        }
        items_.push_back(std::move(entry));
        ++pinnedCount_;
    }

    // 2. Group all running windows from WindowTracker by app:
    //    - If an app is pinned on the left, attach its windows to that pinned slot (NOT on the right!)
    //    - Otherwise group all windows of that unpinned app into ONE icon on the right!
    std::unordered_map<std::wstring, DockEntry> unpinnedBuckets;
    std::vector<std::wstring> seenUnpinnedKeys;
    std::unordered_set<std::wstring> seenUnpinnedSet;

    auto resolveCachedBitmap = [&](const std::wstring& key, const IconPixels* px, ComPtr<ID2D1Bitmap1>& outBmp) {
        auto cit = iconBitmapCache_.find(key);
        if (cit != iconBitmapCache_.end() && cit->second) {
            outBmp = cit->second;
            return;
        }
        if (px && px->IsValid() && IconConverter::PixelsToD2DBitmap(surface_.GetContext(), *px, outBmp)) {
            iconBitmapCache_[key] = outBmp;
        }
    };

    if (tracker_) {
        const auto& allWindows = tracker_->GetWindows();

        // Pass 1: Build a map from window AppUserModelID -> canonical exe key whenever any window
        // in that AUMID group specifies a RelaunchCommand exe (e.g., steamwebhelper.exe -> steam.exe).
        // This guarantees steam.exe (which may not set a window-level AUMID) and steamwebhelper.exe
        // (which sets AUMID + RelaunchCommand=steam.exe) always collapse into the exact same Dock icon!
        std::unordered_map<std::wstring, std::wstring> aumidToCanonicalExeKey;
        for (const auto& win : allWindows) {
            if (!win.appUserModelId.empty() && !win.relaunchExePath.empty()) {
                std::wstring canon = CanonicalExeKey(win.relaunchExePath);
                if (!canon.empty()) {
                    aumidToCanonicalExeKey[ToLowerStr(win.appUserModelId)] = L"exe:" + canon;
                }
            }
        }

        for (const auto& win : allWindows) {
            const bool isUwp = IsUwpFrameHost(win.exePath);
            const std::wstring effectiveExe = !win.relaunchExePath.empty()
                ? win.relaunchExePath
                : (isUwp ? L"" : win.exePath);

            // Only store launchable UWP/MSIX AUMIDs in launchAumid (never try to AppsFolder-launch a Win32 grouping AUMID)
            std::wstring launchAumid;
            std::wstring wFriendlyName = win.relaunchDisplayName;
            const IconPixels* uwpCatalogIcon = nullptr;
            if (win.isPackagedAumid && !win.appUserModelId.empty()) {
                launchAumid = win.appUserModelId;
            }
            if (isUwp && launchAumid.empty() && catalog_ && catalog_->IsReady() && !win.title.empty()) {
                if (auto app = catalog_->FindByHint(win.title)) {
                    launchAumid = app->aumid.empty() ? app->id : app->aumid;
                    if (wFriendlyName.empty()) wFriendlyName = app->name;
                    if (app->icon.IsValid()) {
                        uwpCatalogIcon = &app->icon;
                    }
                }
            }

            // Compute canonical grouping key honoring RelaunchCommand + AppUserModelID
            std::wstring wKey;
            if (!win.relaunchExePath.empty()) {
                std::wstring canon = CanonicalExeKey(win.relaunchExePath);
                if (!canon.empty()) wKey = L"exe:" + canon;
            }
            if (wKey.empty() && !win.appUserModelId.empty()) {
                std::wstring aumidLow = ToLowerStr(win.appUserModelId);
                auto mit = aumidToCanonicalExeKey.find(aumidLow);
                if (mit != aumidToCanonicalExeKey.end()) {
                    wKey = mit->second;
                } else {
                    wKey = L"aumid:" + aumidLow;
                }
            }
            if (wKey.empty()) {
                wKey = MakeAppKey(effectiveExe, launchAumid, win.title, win.hwnd);
            }

            const IconPixels* winPx = (win.icon && win.icon->IsValid()) ? win.icon.get() : nullptr;

            // Check if this running window belongs to an already-pinned icon on the left
            int pIdx = FindPinnedIndex(effectiveExe, launchAumid, wKey);
            if (pIdx < 0 && !win.appUserModelId.empty()) {
                pIdx = FindPinnedIndex(effectiveExe, win.appUserModelId, L"aumid:" + ToLowerStr(win.appUserModelId));
            }
            if (pIdx >= 0 && static_cast<size_t>(pIdx) < pinnedCount_) {
                auto& pe = items_[static_cast<size_t>(pIdx)];
                pe.windows.push_back(win.hwnd);
                if (win.isActive) {
                    pe.isActive = true;
                    pe.primaryHwnd = win.hwnd;
                } else if (!pe.primaryHwnd) {
                    pe.primaryHwnd = win.hwnd;
                }
                if (win.isFlashing) pe.isFlashing = true;
                // Fallback icon if pinned item didn't have one yet
                if (!pe.bitmap) {
                    const IconPixels* bestPx = uwpCatalogIcon ? uwpCatalogIcon : winPx;
                    resolveCachedBitmap(pe.appKey, bestPx, pe.bitmap);
                }
                continue;
            }

            // Otherwise group into unpinned app bucket on the right side
            auto it = unpinnedBuckets.find(wKey);
            if (it == unpinnedBuckets.end()) {
                DockEntry entry;
                entry.isPinned = false;
                entry.appKey = wKey;
                entry.launchTarget = effectiveExe;
                entry.aumid = launchAumid;
                entry.title = !wFriendlyName.empty() ? wFriendlyName : win.title;
                entry.primaryHwnd = win.hwnd;
                entry.isActive = win.isActive;
                entry.isFlashing = win.isFlashing;
                entry.windows.push_back(win.hwnd);
                const IconPixels* bestPx = (uwpCatalogIcon && (!winPx || uwpCatalogIcon->width >= winPx->width))
                    ? uwpCatalogIcon
                    : winPx;
                resolveCachedBitmap(wKey, bestPx, entry.bitmap);
                unpinnedBuckets.emplace(wKey, std::move(entry));
                if (seenUnpinnedSet.insert(wKey).second) {
                    seenUnpinnedKeys.push_back(wKey);
                }
            } else {
                auto& ue = it->second;
                ue.windows.push_back(win.hwnd);
                if (!win.relaunchExePath.empty()) {
                    ue.launchTarget = win.relaunchExePath;
                } else if (ue.launchTarget.empty() && !effectiveExe.empty()) {
                    ue.launchTarget = effectiveExe;
                }
                if (ue.title.empty() && !wFriendlyName.empty()) {
                    ue.title = wFriendlyName;
                }
                if (win.isActive) {
                    ue.isActive = true;
                    ue.primaryHwnd = win.hwnd;
                }
                if (win.isFlashing) ue.isFlashing = true;
                if (!ue.bitmap) {
                    const IconPixels* bestPx = uwpCatalogIcon ? uwpCatalogIcon : winPx;
                    resolveCachedBitmap(wKey, bestPx, ue.bitmap);
                }
            }
        }
    }

    // Finalize minimized status for pinned items that have running windows
    for (size_t i = 0; i < pinnedCount_; ++i) {
        auto& pe = items_[i];
        if (!pe.windows.empty()) {
            bool allMin = true;
            for (HWND h : pe.windows) {
                if (!IsIconic(h)) {
                    allMin = false;
                    break;
                }
            }
            pe.isMinimized = allMin;
        } else {
            pe.isMinimized = false;
        }
    }

    // Prune closed/pinned apps from unpinnedOrder_ and append newly seen unpinned apps
    unpinnedOrder_.erase(
        std::remove_if(unpinnedOrder_.begin(), unpinnedOrder_.end(), [&](const std::wstring& k) {
            return unpinnedBuckets.find(k) == unpinnedBuckets.end();
        }),
        unpinnedOrder_.end()
    );
    for (const auto& k : seenUnpinnedKeys) {
        if (std::find(unpinnedOrder_.begin(), unpinnedOrder_.end(), k) == unpinnedOrder_.end()) {
            unpinnedOrder_.push_back(k);
        }
    }

    // Append unpinned grouped apps in stable/user-dragged order
    for (const auto& k : unpinnedOrder_) {
        auto it = unpinnedBuckets.find(k);
        if (it == unpinnedBuckets.end()) continue;
        auto& ue = it->second;
        bool allMin = !ue.windows.empty();
        for (HWND h : ue.windows) {
            if (!IsIconic(h)) {
                allMin = false;
                break;
            }
        }
        ue.isMinimized = allMin;
        if (ue.windows.size() > 1) {
            std::wstring appName = WindowTracker::QueryFriendlyAppName(ue.launchTarget, ue.title);
            if (!appName.empty()) {
                ue.title = appName + L" (" + std::to_wstring(ue.windows.size()) + L" 个窗口)";
            }
        }
        items_.push_back(std::move(ue));
    }

    if (hoveredIndex_ >= static_cast<int>(items_.size())) {
        hoveredIndex_ = -1;
    }
    if (preview_.IsVisible()) {
        preview_.PruneInvalidWindows();
        if (!preview_.IsVisible()) {
            activePreviewIndex_ = -1;
        }
    }

    UpdateWindowGeometry();

    // Seed smooth horizontal slide animations from previous positions
    bool needSlideAnim = false;
    for (size_t i = 0; i < items_.size(); ++i) {
        auto& item = items_[i];
        float targetRelX = GetItemTargetCenterRelX(i);
        auto itH = prevHover.find(item.appKey);
        if (itH != prevHover.end()) {
            item.hoverAnim = itH->second;
        }
        auto itX = prevVisualRelX_.find(item.appKey);
        if (itX != prevVisualRelX_.end() && expandedWindow_ && revealProgress_ > 0.25f) {
            item.visualCenterRelX = itX->second;
            if (std::fabs(item.visualCenterRelX - targetRelX) > 0.6f) {
                needSlideAnim = true;
            }
        } else {
            item.visualCenterRelX = targetRelX;
        }
        item.hasVisualPos = true;
    }

    // Prune stale keys from prevVisualRelX_ and iconBitmapCache_ so caches never grow unbounded
    std::unordered_set<std::wstring> activeKeys;
    activeKeys.reserve(items_.size());
    for (const auto& it : items_) activeKeys.insert(it.appKey);
    for (auto it = prevVisualRelX_.begin(); it != prevVisualRelX_.end(); ) {
        if (activeKeys.find(it->first) == activeKeys.end()) {
            it = prevVisualRelX_.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = iconBitmapCache_.begin(); it != iconBitmapCache_.end(); ) {
        if (activeKeys.find(it->first) == activeKeys.end()) {
            it = iconBitmapCache_.erase(it);
        } else {
            ++it;
        }
    }

    if (needSlideAnim) {
        RequestAnimFrame();
    }

    Render();
    if (displayMode_ == DockDisplayMode::SmartHide) {
        EvaluateSmartHide();
    }
}

void DockWindow::OnWindowGeometryChanged() {
    if (!hwnd_ || displayMode_ != DockDisplayMode::SmartHide) return;
    SetTimer(hwnd_, kTimerOverlapCheck, 60, nullptr);
}

bool DockWindow::ShouldAutoHideNow() const {
    if (suppressedByStart_) return true;
    switch (displayMode_) {
    case DockDisplayMode::AlwaysVisible: return false;
    case DockDisplayMode::AutoHide:      return true;
    case DockDisplayMode::SmartHide:     return windowOverlapsDock_;
    }
    return true;
}

float DockWindow::GetEffectiveIconSizeDip() const {
    float iconSize = static_cast<float>(settings_.dockIconSizeDip);
    if (items_.empty()) return iconSize;

    POINT pt{ 0, 0 };
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);

    float dpi = hwnd_ ? static_cast<float>(GetDpiForWindow(hwnd_)) : 96.0f;
    float monDipW = (mi.rcMonitor.right - mi.rcMonitor.left) / (dpi / 96.0f);
    bool showDivider = (pinnedCount_ > 0 && items_.size() > pinnedCount_);
    float availForItems = (monDipW - 48.0f) - kDockPaddingX * 2.0f - (showDivider ? kDividerWidthDip : 0.0f);
    float maxStride = availForItems / static_cast<float>(items_.size());
    float maxIcon = std::max(24.0f, maxStride - 14.0f);
    return std::min(iconSize, maxIcon);
}

RECT DockWindow::GetRestCardScreenRect() const {
    POINT pt{ 0, 0 };
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);

    float dpi = hwnd_ ? static_cast<float>(GetDpiForWindow(hwnd_)) : 96.0f;
    float scale = dpi / 96.0f;
    float monDipW = (mi.rcMonitor.right - mi.rcMonitor.left) / scale;

    float iconSize = GetEffectiveIconSizeDip();
    float stride = iconSize + 14.0f;
    float cardH = iconSize + 22.0f;

    bool hasRunning = items_.size() > pinnedCount_;
    bool showDivider = (hasRunning && pinnedCount_ > 0);
    float cardW = kDockPaddingX * 2.0f +
                  static_cast<float>(items_.size()) * stride +
                  (showDivider ? kDividerWidthDip : 0.0f);
    cardW = std::clamp(cardW, 180.0f, monDipW - 48.0f);

    int cardPxW = static_cast<int>(std::lround(cardW * scale));
    int cardPxH = static_cast<int>(std::lround(cardH * scale));
    int bottomMarginPx = static_cast<int>(std::lround(PaperTheme::DockBottomMargin * scale));

    int left = mi.rcMonitor.left + ((mi.rcMonitor.right - mi.rcMonitor.left) - cardPxW) / 2;
    int bottom = mi.rcMonitor.bottom - bottomMarginPx;
    int top = bottom - cardPxH;
    return RECT{ left, top, left + cardPxW, bottom };
}

bool DockWindow::HasOverlappingWindow() const {
    if (!tracker_) return false;
    if (settings_.dockAvoidFullscreen && appBar_ && appBar_->IsFullscreenAppActive(hwnd_)) {
        return true;
    }

    RECT dockRest = GetRestCardScreenRect();
    float scale = (hwnd_ ? static_cast<float>(GetDpiForWindow(hwnd_)) : 96.0f) / 96.0f;
    int margin = static_cast<int>(std::lround(4.0f * scale));
    RECT probe{ dockRest.left - margin, dockRest.top - margin, dockRest.right + margin, dockRest.bottom + margin };

    for (const auto& w : tracker_->GetWindows()) {
        if (!w.hwnd || !IsWindow(w.hwnd) || !IsWindowVisible(w.hwnd) || IsIconic(w.hwnd)) continue;

        BOOL cloaked = FALSE;
        if (SUCCEEDED(DwmGetWindowAttribute(w.hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) {
            continue;
        }

        RECT wr{};
        if (FAILED(DwmGetWindowAttribute(w.hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &wr, sizeof(wr)))) {
            if (!GetWindowRect(w.hwnd, &wr)) continue;
        }
        if (wr.right <= wr.left || wr.bottom <= wr.top) continue;

        RECT inter{};
        if (IntersectRect(&inter, &wr, &probe)) {
            return true;
        }
    }
    return false;
}

void DockWindow::EvaluateSmartHide() {
    if (!hwnd_) return;
    if (displayMode_ != DockDisplayMode::SmartHide) {
        windowOverlapsDock_ = false;
        return;
    }

    windowOverlapsDock_ = HasOverlappingWindow();
    if (suppressedByStart_) {
        KillTimer(hwnd_, kTimerHideDelay);
        BeginHide();
        return;
    }

    if (!windowOverlapsDock_) {
        KillTimer(hwnd_, kTimerHideDelay);
        BeginReveal();
    } else {
        if (!menuOpen_ && !dragging_ && !IsCursorOverDockCard() && !preview_.IsCursorInsideOrBridge(GetCardScreenRect())) {
            KillTimer(hwnd_, kTimerHideDelay);
            BeginHide();
        }
    }
}

void DockWindow::SetDisplayMode(DockDisplayMode mode) {
    displayMode_ = mode;
    settings_.dockDisplayMode = mode;
    settings_.dockAutoHide = (mode != DockDisplayMode::AlwaysVisible);
    if (!hwnd_) return;

    KillTimer(hwnd_, kTimerOverlapCheck);
    if (displayMode_ == DockDisplayMode::AlwaysVisible) {
        windowOverlapsDock_ = false;
        KillTimer(hwnd_, kTimerHideDelay);
        if (!suppressedByStart_) BeginReveal();
    } else if (displayMode_ == DockDisplayMode::AutoHide) {
        windowOverlapsDock_ = false;
        if (!menuOpen_ && !dragging_ && !IsCursorOverDockCard() && !preview_.IsCursorInsideOrBridge(GetCardScreenRect())) {
            BeginHide();
        }
    } else {
        EvaluateSmartHide();
    }
}

void DockWindow::SetStartScreenVisible(bool visible) {
    suppressedByStart_ = visible;
    if (visible) {
        ForceHide();
    } else {
        if (displayMode_ == DockDisplayMode::AlwaysVisible) {
            BeginReveal();
        } else if (displayMode_ == DockDisplayMode::SmartHide) {
            EvaluateSmartHide();
        }
    }
}

void DockWindow::ApplySettings(const ShellSettings& settings, bool rebuildTextures) {
    bool modeChanged = (displayMode_ != settings.dockDisplayMode);
    bool iconSizeChanged = (settings_.dockIconSizeDip != settings.dockIconSizeDip);
    settings_ = settings;

    if (rebuildTextures && d2d_ && surface_.GetContext()) {
        float texStrength = static_cast<float>(settings_.textureStrengthPct) / 100.0f;
        d2d_->GetTextures().CreateTintedPaperBrush(surface_.GetContext(), PaperTheme::PaperCard, realPaperBrush_, texStrength);
    }

    if (modeChanged) {
        SetDisplayMode(settings_.dockDisplayMode);
    } else if (displayMode_ == DockDisplayMode::SmartHide) {
        EvaluateSmartHide();
    }
    preview_.ApplySettings(settings_, rebuildTextures);
    UpdateWindowGeometry();
    if (iconSizeChanged) {
        for (size_t i = 0; i < items_.size(); ++i) {
            items_[i].visualCenterRelX = GetItemTargetCenterRelX(i);
            items_[i].hasVisualPos = true;
        }
    }
    Render();
}

void DockWindow::ForceHide() {
    HidePreview();
    if (dragging_) CancelDrag();
    if (ShouldAutoHideNow() && revealTarget_ > 0.0f) {
        KillTimer(hwnd_, kTimerHideDelay);
        BeginHide();
    }
}

void DockWindow::UpdateWindowGeometry() {
    if (!hwnd_) return;

    POINT pt{ 0, 0 };
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);

    float dpi = static_cast<float>(GetDpiForWindow(hwnd_));
    float scale = dpi / 96.0f;
    float monDipW = (mi.rcMonitor.right - mi.rcMonitor.left) / scale;

    float iconSize = GetEffectiveIconSizeDip();
    float stride = iconSize + 14.0f;
    float dockH = iconSize + 22.0f;

    bool hasRunning = items_.size() > pinnedCount_;
    bool showDivider = (hasRunning && pinnedCount_ > 0);
    float contentDipW = kDockPaddingX * 2.0f +
                        static_cast<float>(items_.size()) * stride +
                        (showDivider ? kDividerWidthDip : 0.0f);
    contentDipW = std::clamp(contentDipW, 180.0f, monDipW - 48.0f);

    float fullDipW = contentDipW + PaperTheme::DockShadowPad * 2.0f;
    float fullDipH = kTooltipBandDip + dockH + PaperTheme::DockBottomMargin + PaperTheme::DockShadowPad;

    int winPxW = 0;
    int winPxH = 0;
    if (expandedWindow_) {
        winPxW = static_cast<int>(std::lround(fullDipW * scale));
        winPxH = static_cast<int>(std::lround(fullDipH * scale));
    } else {
        // Invisible thin trigger strip at bottom center of primary monitor (0% CPU wakeup)
        float triggerDipW = std::clamp(std::max(fullDipW, 560.0f), 420.0f, monDipW);
        winPxW = static_cast<int>(std::lround(triggerDipW * scale));
        winPxH = std::max(3, static_cast<int>(std::lround(PaperTheme::TriggerStripPx * scale)));
    }

    int left = mi.rcMonitor.left + ((mi.rcMonitor.right - mi.rcMonitor.left) - winPxW) / 2;
    int top = mi.rcMonitor.bottom - winPxH;

    // CRITICAL: While a context menu is open, never re-assert HWND_TOPMOST (which would push
    // the Dock in front of the active #32768 popup menu when foreground changes trigger RefreshItems!).
    if (menuOpen_) {
        SetWindowPos(hwnd_, nullptr, left, top, winPxW, winPxH, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    } else {
        SetWindowPos(hwnd_, HWND_TOPMOST, left, top, winPxW, winPxH, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }
    surface_.Resize(static_cast<UINT>(winPxW), static_cast<UINT>(winPxH), dpi);
}

void DockWindow::RequestAnimFrame() {
    if (!animActive_) {
        animActive_ = true;
        lastAnimStepMs_ = D2DContext::NowMs();
    }
}

void DockWindow::BeginReveal() {
    if (!hwnd_) return;
    KillTimer(hwnd_, kTimerHideDelay);

    if (!expandedWindow_) {
        expandedWindow_ = true;
        UpdateWindowGeometry();
        // Snap icons cleanly to resting slots when rising from collapsed trigger strip
        for (size_t i = 0; i < items_.size(); ++i) {
            items_[i].visualCenterRelX = GetItemTargetCenterRelX(i);
            items_[i].hasVisualPos = true;
        }
    }

    if (revealTarget_ >= 0.999f && revealProgress_ >= 0.999f) return;

    revealStart_ = revealProgress_;
    revealTarget_ = 1.0f;
    animStartMs_ = D2DContext::NowMs();
    animDurationMs_ = 200.0f;
    animating_ = true;
    RequestAnimFrame();
}

void DockWindow::BeginHide() {
    if (!hwnd_ || !ShouldAutoHideNow() || menuOpen_ || dragging_) return;
    HidePreview();
    if (revealTarget_ <= 0.001f && revealProgress_ <= 0.001f) return;

    revealStart_ = revealProgress_;
    revealTarget_ = 0.0f;
    animStartMs_ = D2DContext::NowMs();
    animDurationMs_ = 165.0f;
    animating_ = true;
    RequestAnimFrame();
}

void DockWindow::StepAnimationFrame(double nowMs) {
    if (!animActive_) return;
    double dtSec = std::clamp((nowMs - lastAnimStepMs_) / 1000.0, 0.001, 0.050);
    lastAnimStepMs_ = nowMs;

    bool needMore = false;

    if (animating_) {
        double elapsed = nowMs - animStartMs_;
        float t = Clamp01(static_cast<float>(elapsed / animDurationMs_));
        float eased = (revealTarget_ > revealStart_) ? EaseOutQuint(t) : EaseInCubic(t);
        revealProgress_ = Lerp(revealStart_, revealTarget_, eased);

        if (t >= 1.0f) {
            revealProgress_ = revealTarget_;
            animating_ = false;
            if (revealProgress_ <= 0.001f && ShouldAutoHideNow()) {
                hoveredIndex_ = -1;
                expandedWindow_ = false;
                UpdateWindowGeometry();
            }
        } else {
            needMore = true;
        }
    }

    // Frame-rate-independent exponential smoothing (identical feel across 60Hz..240Hz)
    const float hoverAlpha = 1.0f - std::exp(-21.4f * static_cast<float>(dtSec));
    const float slideAlpha = 1.0f - std::exp(-17.3f * static_cast<float>(dtSec));

    for (size_t i = 0; i < items_.size(); ++i) {
        float hoverTarget = (!dragging_ && static_cast<int>(i) == hoveredIndex_) ? 1.0f : 0.0f;
        float hDiff = hoverTarget - items_[i].hoverAnim;
        if (std::fabs(hDiff) > 0.008f) {
            items_[i].hoverAnim += hDiff * hoverAlpha;
            needMore = true;
        } else {
            items_[i].hoverAnim = hoverTarget;
        }

        if (!(dragging_ && static_cast<int>(i) == dragOriginIndex_)) {
            float xTarget = GetItemTargetCenterRelX(i);
            if (!items_[i].hasVisualPos) {
                items_[i].visualCenterRelX = xTarget;
                items_[i].hasVisualPos = true;
            } else {
                float xDiff = xTarget - items_[i].visualCenterRelX;
                if (std::fabs(xDiff) > 0.25f) {
                    items_[i].visualCenterRelX += xDiff * slideAlpha;
                    needMore = true;
                } else {
                    items_[i].visualCenterRelX = xTarget;
                }
            }
        }
    }

    Render();

    if (!needMore) {
        animActive_ = false;
    }
}

D2D1_RECT_F DockWindow::GetCardRect() const {
    float w = surface_.DipWidth();
    float h = surface_.DipHeight();

    float cardW = w - PaperTheme::DockShadowPad * 2.0f;
    float cardH = GetEffectiveIconSizeDip() + 22.0f;
    float restTop = h - PaperTheme::DockBottomMargin - cardH;
    float hiddenOffset = cardH + PaperTheme::DockBottomMargin + 16.0f;
    float y = restTop + (1.0f - revealProgress_) * hiddenOffset;

    return D2D1::RectF(PaperTheme::DockShadowPad, y, PaperTheme::DockShadowPad + cardW, y + cardH);
}

RECT DockWindow::GetCardScreenRect() const {
    RECT wr{};
    if (!hwnd_ || !GetWindowRect(hwnd_, &wr)) return wr;
    D2D1_RECT_F card = GetCardRect();
    float scale = surface_.Dpi() / 96.0f;
    return RECT{
        wr.left + static_cast<int>(std::lround(card.left * scale)),
        wr.top + static_cast<int>(std::lround(card.top * scale)),
        wr.left + static_cast<int>(std::lround(card.right * scale)),
        wr.top + static_cast<int>(std::lround(card.bottom * scale))
    };
}

bool DockWindow::IsCursorOverDockCard() const {
    if (!hwnd_ || !expandedWindow_) return false;
    POINT cursor{};
    if (!GetCursorPos(&cursor)) return false;
    RECT cardScr = GetCardScreenRect();
    RECT padded = { cardScr.left - 8, cardScr.top - 12, cardScr.right + 8, cardScr.bottom + 14 };
    return PtInRect(&padded, cursor) != FALSE;
}

D2D1_RECT_F DockWindow::GetSlotRect(size_t slotIdx, size_t totalCount, size_t dividerAfterCount) const {
    D2D1_RECT_F card = GetCardRect();
    float stride = GetEffectiveIconSizeDip() + 14.0f;
    bool showDivider = (dividerAfterCount > 0 && totalCount > dividerAfterCount);
    float totalItemsW = static_cast<float>(totalCount) * stride + (showDivider ? kDividerWidthDip : 0.0f);
    float startX = (card.left + card.right - totalItemsW) * 0.5f;
    float x = startX + static_cast<float>(slotIdx) * stride;
    if (showDivider && slotIdx >= dividerAfterCount) {
        x += kDividerWidthDip;
    }
    return D2D1::RectF(x + 2.0f, card.top + 6.0f, x + stride - 2.0f, card.bottom - 6.0f);
}

D2D1_RECT_F DockWindow::GetItemRect(size_t idx) const {
    return GetSlotRect(idx, items_.size(), pinnedCount_);
}

float DockWindow::GetItemTargetCenterRelX(size_t idx) const {
    D2D1_RECT_F card = GetCardRect();
    float cardCenterX = (card.left + card.right) * 0.5f;

    size_t visualSlot = idx;
    size_t visualDividerAfter = pinnedCount_;

    if (dragging_ && dragOriginIndex_ >= 0 && static_cast<int>(idx) != dragOriginIndex_) {
        int i = static_cast<int>(idx);
        if (dragFromPinned_) {
            if (i < static_cast<int>(pinnedCount_)) {
                if (dragTargetSlot_ > dragOriginIndex_ && i > dragOriginIndex_ && i <= dragTargetSlot_) {
                    visualSlot = static_cast<size_t>(i - 1);
                } else if (dragTargetSlot_ < dragOriginIndex_ && i >= dragTargetSlot_ && i < dragOriginIndex_) {
                    visualSlot = static_cast<size_t>(i + 1);
                }
            }
        } else if (dragWillPin_) {
            // Preview exact post-pin layout: divider shifts right by 1, dragged item opens gap at dragTargetSlot_
            visualDividerAfter = pinnedCount_ + 1;
            if (i < static_cast<int>(pinnedCount_)) {
                visualSlot = static_cast<size_t>((i >= dragTargetSlot_) ? (i + 1) : i);
            } else if (i < dragOriginIndex_) {
                visualSlot = static_cast<size_t>(i + 1);
            } else {
                visualSlot = static_cast<size_t>(i);
            }
        } else {
            // Reordering inside unpinned right-hand section
            if (i >= static_cast<int>(pinnedCount_)) {
                if (dragTargetSlot_ > dragOriginIndex_ && i > dragOriginIndex_ && i <= dragTargetSlot_) {
                    visualSlot = static_cast<size_t>(i - 1);
                } else if (dragTargetSlot_ < dragOriginIndex_ && i >= dragTargetSlot_ && i < dragOriginIndex_) {
                    visualSlot = static_cast<size_t>(i + 1);
                }
            }
        }
    }

    D2D1_RECT_F sr = GetSlotRect(visualSlot, items_.size(), visualDividerAfter);
    return ((sr.left + sr.right) * 0.5f) - cardCenterX;
}

void DockWindow::UpdateDragTarget(float centerX) {
    if (!dragging_ || dragOriginIndex_ < 0 || dragOriginIndex_ >= static_cast<int>(items_.size())) return;

    D2D1_RECT_F card = GetCardRect();
    float stride = GetEffectiveIconSizeDip() + 14.0f;
    bool hasUnpinned = (items_.size() > pinnedCount_);
    bool showDivider = (pinnedCount_ > 0 && hasUnpinned);
    float totalItemsW = static_cast<float>(items_.size()) * stride + (showDivider ? kDividerWidthDip : 0.0f);
    float startX = (card.left + card.right - totalItemsW) * 0.5f;

    if (dragFromPinned_) {
        dragWillPin_ = false;
        int maxSlot = std::max(0, static_cast<int>(pinnedCount_) - 1);
        int slot = static_cast<int>(std::floor((centerX - startX) / stride));
        dragTargetSlot_ = std::clamp(slot, 0, maxSlot);
    } else {
        // Check whether the user dragged this unpinned app across into the left pinned zone
        float pinThresholdX = (pinnedCount_ > 0)
            ? (startX + static_cast<float>(pinnedCount_) * stride + kDividerWidthDip * 0.5f + stride * 0.12f)
            : (startX + 4.0f);

        if (centerX < pinThresholdX) {
            dragWillPin_ = true;
            int ins = static_cast<int>(std::floor((centerX - startX) / stride + 0.5f));
            dragTargetSlot_ = std::clamp(ins, 0, static_cast<int>(pinnedCount_));
        } else {
            dragWillPin_ = false;
            float unpinnedStartX = startX + static_cast<float>(pinnedCount_) * stride + (showDivider ? kDividerWidthDip : 0.0f);
            int unpinnedCount = static_cast<int>(items_.size() - pinnedCount_);
            int rel = static_cast<int>(std::floor((centerX - unpinnedStartX) / stride));
            rel = std::clamp(rel, 0, std::max(0, unpinnedCount - 1));
            dragTargetSlot_ = static_cast<int>(pinnedCount_) + rel;
        }
    }
}

void DockWindow::CommitDrag() {
    if (!dragging_) return;

    D2D1_RECT_F card = GetCardRect();
    float cardCenterX = (card.left + card.right) * 0.5f;

    // Seed the dragged item's release position so it eases smoothly into its exact resting slot
    if (!dragAppKey_.empty()) {
        prevVisualRelX_[dragAppKey_] = dragCurrentCenterX_ - cardCenterX;
    }
    // Also preserve all other items' current animated positions
    for (size_t i = 0; i < items_.size(); ++i) {
        if (static_cast<int>(i) != dragOriginIndex_ && !items_[i].appKey.empty() && items_[i].hasVisualPos) {
            prevVisualRelX_[items_[i].appKey] = items_[i].visualCenterRelX;
        }
    }

    const int origin = dragOriginIndex_;
    const int target = dragTargetSlot_;
    const bool fromPinned = dragFromPinned_;
    const bool willPin = dragWillPin_;

    std::wstring pinTitle, pinTarget, pinAumid;
    HWND pinHwnd = nullptr;
    if (origin >= 0 && origin < static_cast<int>(items_.size())) {
        pinTitle = items_[origin].title;
        pinTarget = items_[origin].launchTarget;
        pinAumid = items_[origin].aumid;
        pinHwnd = items_[origin].primaryHwnd;
    }

    dragging_ = false;
    pressIndex_ = -1;
    dragOriginIndex_ = -1;
    dragTargetSlot_ = -1;
    dragWillPin_ = false;
    dragAppKey_.clear();

    bool changed = false;
    if (fromPinned && origin >= 0 && target >= 0 &&
        origin < static_cast<int>(pinnedDefs_.size()) &&
        target < static_cast<int>(pinnedDefs_.size()) &&
        origin != target) {
        auto moved = std::move(pinnedDefs_[origin]);
        pinnedDefs_.erase(pinnedDefs_.begin() + origin);
        pinnedDefs_.insert(pinnedDefs_.begin() + target, std::move(moved));
        SavePins();
        changed = true;
    } else if (!fromPinned && willPin) {
        PinAppToDockAt(pinTitle, pinTarget, pinAumid, pinHwnd, target);
        pendingRefreshAfterDrag_ = false;
        return; // PinAppToDockAt already called RefreshItems()
    } else if (!fromPinned && !willPin && origin >= static_cast<int>(pinnedCount_) && target >= static_cast<int>(pinnedCount_)) {
        int uOrigin = origin - static_cast<int>(pinnedCount_);
        int uTarget = target - static_cast<int>(pinnedCount_);
        if (uOrigin >= 0 && uTarget >= 0 &&
            uOrigin < static_cast<int>(unpinnedOrder_.size()) &&
            uTarget < static_cast<int>(unpinnedOrder_.size()) &&
            uOrigin != uTarget) {
            auto movedKey = std::move(unpinnedOrder_[uOrigin]);
            unpinnedOrder_.erase(unpinnedOrder_.begin() + uOrigin);
            unpinnedOrder_.insert(unpinnedOrder_.begin() + uTarget, std::move(movedKey));
            changed = true;
        }
    }

    if (changed || pendingRefreshAfterDrag_) {
        pendingRefreshAfterDrag_ = false;
        RefreshItems();
    } else {
        RequestAnimFrame();
    }
}

void DockWindow::CancelDrag() {
    if (!dragging_) return;
    dragging_ = false;
    pressIndex_ = -1;
    dragOriginIndex_ = -1;
    dragTargetSlot_ = -1;
    dragWillPin_ = false;
    dragAppKey_.clear();

    if (pendingRefreshAfterDrag_) {
        pendingRefreshAfterDrag_ = false;
        RefreshItems();
    } else {
        RequestAnimFrame();
    }
}

std::vector<DockPreviewWindow::PreviewItem> DockWindow::CollectPreviewItemsFor(size_t idx) const {
    std::vector<DockPreviewWindow::PreviewItem> out;
    if (!tracker_ || idx >= items_.size()) return out;

    const auto& entry = items_[idx];
    if (entry.windows.empty()) return out;

    const auto& tracked = tracker_->GetWindows();
    for (HWND h : entry.windows) {
        for (const auto& w : tracked) {
            if (w.hwnd == h) {
                DockPreviewWindow::PreviewItem pi;
                pi.hwnd = w.hwnd;
                pi.title = w.title;
                pi.isMinimized = w.isMinimized;
                pi.isActive = w.isActive;
                pi.icon = w.icon;
                out.push_back(std::move(pi));
                break;
            }
        }
    }
    return out;
}

void DockWindow::ShowPreviewForIndex(size_t idx) {
    if (!hwnd_ || !expandedWindow_ || menuOpen_ || dragging_ || idx >= items_.size()) {
        HidePreview();
        return;
    }
    if (revealProgress_ < 0.80f) {
        if (animating_ && revealTarget_ >= 0.99f) {
            pendingPreviewIndex_ = static_cast<int>(idx);
            SetTimer(hwnd_, kTimerPreviewShow, 80, nullptr);
        }
        return;
    }

    auto previews = CollectPreviewItemsFor(idx);
    if (previews.empty()) {
        HidePreview();
        return;
    }

    RECT wr{};
    if (!GetWindowRect(hwnd_, &wr)) return;
    float scale = surface_.Dpi() / 96.0f;
    D2D1_RECT_F card = GetCardRect();
    float cardCenterX = (card.left + card.right) * 0.5f;
    float itemCx = items_[idx].hasVisualPos ? (cardCenterX + items_[idx].visualCenterRelX)
                                            : ((GetItemRect(idx).left + GetItemRect(idx).right) * 0.5f);

    int anchorCenterX = wr.left + static_cast<int>(std::lround(itemCx * scale));
    int anchorBottomY = wr.top + static_cast<int>(std::lround((card.top - 8.0f) * scale));

    activePreviewIndex_ = static_cast<int>(idx);
    preview_.ShowForWindows(previews, anchorCenterX, anchorBottomY);
    Render();
}

void DockWindow::HidePreview() {
    if (hwnd_) {
        KillTimer(hwnd_, kTimerPreviewShow);
        KillTimer(hwnd_, kTimerPreviewHide);
    }
    pendingPreviewIndex_ = -1;
    bool wasVisible = preview_.IsVisible();
    activePreviewIndex_ = -1;
    preview_.Hide();
    if (wasVisible && hwnd_) {
        Render();
    }
}

int DockWindow::HitTestItem(float dipX, float dipY) const {
    if (!expandedWindow_ || revealProgress_ < 0.25f) return -1;
    D2D1_RECT_F card = GetCardRect();
    if (dipX < card.left || dipX > card.right || dipY < card.top - 10.0f || dipY > card.bottom + 8.0f) {
        return -1;
    }
    float cardCenterX = (card.left + card.right) * 0.5f;
    float halfStride = (GetEffectiveIconSizeDip() + 14.0f) * 0.5f - 2.0f;
    for (size_t i = 0; i < items_.size(); ++i) {
        float cx = items_[i].hasVisualPos ? (cardCenterX + items_[i].visualCenterRelX)
                                          : ((GetItemRect(i).left + GetItemRect(i).right) * 0.5f);
        if (dipX >= cx - halfStride && dipX <= cx + halfStride) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void DockWindow::Render() {
    ID2D1DeviceContext* ctx = surface_.BeginDraw();
    if (!ctx || !solidBrush_) return;

    if (!expandedWindow_ || revealProgress_ <= 0.005f) {
        // Keep a 1/255 alpha hit-test surface across the thin trigger strip so DWM always delivers WM_MOUSEMOVE
        float w = surface_.DipWidth();
        float h = surface_.DipHeight();
        solidBrush_->SetOpacity(1.0f);
        solidBrush_->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, 1.0f / 255.0f));
        ctx->FillRectangle(D2D1::RectF(0.0f, 0.0f, w, h), solidBrush_.Get());

        // Subtle tactile paper-edge grab cue centered at the very bottom edge
        solidBrush_->SetColor(HexColor(0x94A3B8, 0.45f));
        float cueW = 48.0f;
        ctx->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF((w - cueW) * 0.5f, h - 3.0f, (w + cueW) * 0.5f, h - 0.5f), 1.25f, 1.25f),
            solidBrush_.Get()
        );
        surface_.EndDraw();
        return;
    }

    D2D1_RECT_F card = GetCardRect();
    float cardCenterX = (card.left + card.right) * 0.5f;
    float iconSize = GetEffectiveIconSizeDip();
    float stride = iconSize + 14.0f;
    float dockRadius = std::clamp(iconSize * 0.28f, PaperTheme::DockRadius, 22.0f);

    // 1. Soft physical cardstock shadow (zero-allocation using cached solidBrush_)
    D2DContext::DrawFastPaperShadow(ctx, solidBrush_.Get(), card, dockRadius, 12.0f, revealProgress_);

    // 2. Elevated 100% opaque real cotton cardstock pill with precision cut edge
    D2D1_ROUNDED_RECT dockRRect = D2D1::RoundedRect(card, dockRadius, dockRadius);
    if (realPaperBrush_) {
        ctx->FillRoundedRectangle(dockRRect, realPaperBrush_.Get());
        solidBrush_->SetOpacity(1.0f);
        solidBrush_->SetColor(PaperTheme::EdgeInnerLight);
        D2D1_ROUNDED_RECT inner{ D2D1::RectF(card.left + 1, card.top + 1, card.right - 1, card.bottom - 1), dockRadius - 1, dockRadius - 1 };
        ctx->DrawRoundedRectangle(inner, solidBrush_.Get(), 1.0f);
        solidBrush_->SetColor(PaperTheme::EdgeHairline);
        D2D1_ROUNDED_RECT outer{ D2D1::RectF(card.left + 0.5f, card.top + 0.5f, card.right - 0.5f, card.bottom - 0.5f), dockRadius, dockRadius };
        ctx->DrawRoundedRectangle(outer, solidBrush_.Get(), 1.0f);
    } else {
        D2DContext::FillPaperSurface(ctx, solidBrush_.Get(), dockRRect, PaperTheme::PaperCard, surface_.GetPaperGrain(), 0.21f, true);
    }

    // 3. Divider between pinned apps (left) and unpinned running apps (right)
    size_t visualDividerAfter = (dragging_ && dragWillPin_) ? (pinnedCount_ + 1) : pinnedCount_;
    if (visualDividerAfter > 0 && items_.size() > visualDividerAfter) {
        float totalItemsW = static_cast<float>(items_.size()) * stride + kDividerWidthDip;
        float startX = (card.left + card.right - totalItemsW) * 0.5f;
        float divX = startX + static_cast<float>(visualDividerAfter) * stride + kDividerWidthDip * 0.5f;
        solidBrush_->SetOpacity(1.0f);
        solidBrush_->SetColor(PaperTheme::DividerLine);
        ctx->DrawLine(D2D1::Point2F(divX, card.top + 14.0f), D2D1::Point2F(divX, card.bottom - 14.0f), solidBrush_.Get(), 1.0f);
    }

    // 3b. Visual drop slot highlight when dragging an unpinned app into the left pinned zone
    if (dragging_ && dragWillPin_ && dragTargetSlot_ >= 0) {
        D2D1_RECT_F dropRc = GetSlotRect(static_cast<size_t>(dragTargetSlot_), items_.size(), visualDividerAfter);
        D2D1_RECT_F slotBox = D2D1::RectF(dropRc.left + 3.0f, dropRc.top + 2.0f, dropRc.right - 3.0f, dropRc.bottom - 4.0f);
        solidBrush_->SetOpacity(1.0f);
        solidBrush_->SetColor(PaperTheme::AccentPenSoft);
        ctx->FillRoundedRectangle(D2D1::RoundedRect(slotBox, 10.0f, 10.0f), solidBrush_.Get());
        solidBrush_->SetColor(HexColor(0x2557D6, 0.55f));
        ctx->DrawRoundedRectangle(D2D1::RoundedRect(slotBox, 10.0f, 10.0f), solidBrush_.Get(), 1.25f);
    }

    // Helper to draw a single Dock icon at a given horizontal center X
    auto drawDockItem = [&](size_t idx, float cx, bool isDragged) {
        const auto& item = items_[idx];
        float halfSlot = stride * 0.5f - 2.0f;
        D2D1_RECT_F ir = D2D1::RectF(cx - halfSlot, card.top + 6.0f, cx + halfSlot, card.bottom - 6.0f);

        float lift = isDragged ? 8.0f : (item.hoverAnim * 5.0f);
        float scaleBoost = isDragged ? 1.12f : (1.0f + item.hoverAnim * 0.10f);

        // Subtle paper slot background on hover, active window, or active drag
        if (isDragged || item.hoverAnim > 0.02f || item.isActive) {
            D2D1_COLOR_F pillCol = isDragged ? PaperTheme::PaperActivePill
                                             : (item.isActive ? PaperTheme::PaperActivePill : PaperTheme::PaperHoverPill);
            pillCol.a = isDragged ? 0.92f : (item.isActive ? 0.85f : (0.9f * item.hoverAnim));
            D2D1_RECT_F bgRc = D2D1::RectF(ir.left + 2.0f, ir.top + 1.0f - lift * 0.4f, ir.right - 2.0f, ir.bottom - 3.0f - lift * 0.4f);
            if (isDragged) {
                D2DContext::DrawFastPaperShadow(ctx, solidBrush_.Get(), bgRc, 10.0f, 8.0f, 0.85f);
            }
            solidBrush_->SetOpacity(1.0f);
            solidBrush_->SetColor(pillCol);
            ctx->FillRoundedRectangle(D2D1::RoundedRect(bgRc, 10.0f, 10.0f), solidBrush_.Get());
        }

        float cy = (ir.top + ir.bottom) * 0.5f - 2.0f - lift;
        float half = (iconSize * 0.5f) * scaleBoost;
        D2D1_RECT_F iconRc = D2D1::RectF(cx - half, cy - half, cx + half, cy + half);

        if (item.bitmap) {
            float alpha = (!item.windows.empty() && item.isMinimized) ? 0.68f : 1.0f;
            ctx->DrawBitmap(item.bitmap.Get(), iconRc, alpha, D2D1_INTERPOLATION_MODE_LINEAR);
        } else {
            solidBrush_->SetOpacity(1.0f);
            solidBrush_->SetColor(PaperTheme::TileAccentFor(item.title));
            ctx->FillRoundedRectangle(D2D1::RoundedRect(iconRc, 9.0f, 9.0f), solidBrush_.Get());
            if (!item.title.empty() && fontFallbackGlyph_) {
                solidBrush_->SetColor(PaperTheme::PaperCard);
                ctx->DrawTextW(item.title.c_str(), 1, fontFallbackGlyph_.Get(), iconRc, solidBrush_.Get());
            }
        }

        // Running window indicator (works for BOTH pinned running apps and unpinned running apps!)
        if (!item.windows.empty() && !isDragged) {
            D2D1_COLOR_F indCol = item.isActive ? PaperTheme::AccentPen
                                                : (item.isFlashing ? HexColor(0xD97706) : PaperTheme::InkMuted);
            float indY = card.bottom - 5.5f;
            solidBrush_->SetOpacity(1.0f);
            solidBrush_->SetColor(indCol);

            if (item.windows.size() == 1) {
                float indW = item.isActive ? 14.0f : 5.0f;
                ctx->FillRoundedRectangle(
                    D2D1::RoundedRect(D2D1::RectF(cx - indW * 0.5f, indY - 1.5f, cx + indW * 0.5f, indY + 1.5f), 1.5f, 1.5f),
                    solidBrush_.Get()
                );
            } else {
                // Multi-window cue: primary pill + flanking secondary dot(s)
                float mainW = item.isActive ? 12.0f : 6.0f;
                ctx->FillRoundedRectangle(
                    D2D1::RoundedRect(D2D1::RectF(cx - mainW * 0.5f - 2.5f, indY - 1.5f, cx + mainW * 0.5f - 2.5f, indY + 1.5f), 1.5f, 1.5f),
                    solidBrush_.Get()
                );
                float dotX = cx + mainW * 0.5f + 1.5f;
                ctx->FillRoundedRectangle(
                    D2D1::RoundedRect(D2D1::RectF(dotX - 1.75f, indY - 1.5f, dotX + 1.75f, indY + 1.5f), 1.5f, 1.5f),
                    solidBrush_.Get()
                );
            }
        }
    };

    // 4. Draw all non-dragged Dock icons first
    for (size_t i = 0; i < items_.size(); ++i) {
        if (dragging_ && static_cast<int>(i) == dragOriginIndex_) continue;
        float cx = items_[i].hasVisualPos ? (cardCenterX + items_[i].visualCenterRelX)
                                          : ((GetItemRect(i).left + GetItemRect(i).right) * 0.5f);
        drawDockItem(i, cx, false);
    }

    // 4b. Draw the dragged icon on top of everything
    if (dragging_ && dragOriginIndex_ >= 0 && dragOriginIndex_ < static_cast<int>(items_.size())) {
        drawDockItem(static_cast<size_t>(dragOriginIndex_), dragCurrentCenterX_, true);
    }

    // 5. Floating Paper Label Tooltip (cached TextLayout -> zero per-frame allocations during hover animation!)
    auto drawFloatingPill = [&](const std::wstring& label, float cx, float alpha, bool accent) {
        if (!fontTooltip_ || label.empty()) return;
        if (!cachedTooltipLayout_ || cachedTooltipText_ != label) {
            cachedTooltipLayout_.Reset();
            cachedTooltipText_ = label;
            cachedTooltipWidth_ = 52.0f;
            if (SUCCEEDED(d2d_->GetDWriteFactory()->CreateTextLayout(
                    label.c_str(), static_cast<UINT32>(label.size()), fontTooltip_.Get(), 260.0f, 24.0f, &cachedTooltipLayout_))) {
                DWRITE_TEXT_METRICS tm{};
                cachedTooltipLayout_->GetMetrics(&tm);
                cachedTooltipWidth_ = std::clamp(tm.width + 22.0f, 52.0f, 260.0f);
            }
        }
        if (cachedTooltipLayout_) {
            float tipW = cachedTooltipWidth_;
            float tipH = 26.0f;
            float left = std::clamp(cx - tipW * 0.5f, 8.0f, surface_.DipWidth() - tipW - 8.0f);
            float top = card.top - tipH - 8.0f;
            D2D1_RECT_F tipRc = D2D1::RectF(left, top, left + tipW, top + tipH);

            D2DContext::DrawFastPaperShadow(ctx, solidBrush_.Get(), tipRc, 7.0f, 5.0f, alpha);
            D2DContext::FillPaperSurface(
                ctx,
                solidBrush_.Get(),
                D2D1::RoundedRect(tipRc, 7.0f, 7.0f),
                accent ? PaperTheme::PaperActivePill : PaperTheme::PaperCard,
                realPaperBrush_ ? nullptr : surface_.GetPaperGrain(),
                0.15f,
                true
            );

            solidBrush_->SetOpacity(1.0f);
            solidBrush_->SetColor(accent ? PaperTheme::AccentPen : PaperTheme::InkPrimary);
            ctx->DrawTextLayout(D2D1::Point2F(tipRc.left + (tipW - 260.0f) * 0.5f, tipRc.top + (tipH - 24.0f) * 0.5f), cachedTooltipLayout_.Get(), solidBrush_.Get());
        }
    };

    if (dragging_ && dragWillPin_) {
        drawFloatingPill(L"松开固定到 Dock", dragCurrentCenterX_, 1.0f, true);
    } else if (!dragging_ && hoveredIndex_ >= 0 && hoveredIndex_ < static_cast<int>(items_.size()) &&
               revealProgress_ > 0.75f &&
               !(preview_.IsVisible() && activePreviewIndex_ == hoveredIndex_)) {
        const auto& hov = items_[hoveredIndex_];
        float cx = hov.hasVisualPos ? (cardCenterX + hov.visualCenterRelX)
                                    : ((GetItemRect(static_cast<size_t>(hoveredIndex_)).left + GetItemRect(static_cast<size_t>(hoveredIndex_)).right) * 0.5f);
        std::wstring label = hov.title;
        if (label.size() > 28) {
            label = label.substr(0, 27) + L"…";
        }
        drawFloatingPill(label, cx, hov.hoverAnim, false);
    }

    surface_.EndDraw();
}

UINT DockWindow::TrackMenuAboveDock(HMENU menu, POINT screenPt) {
    if (!menu) return 0;

    HWND owner = (menuHostHwnd_ && IsWindow(menuHostHwnd_)) ? menuHostHwnd_ : hwnd_;
    RECT cardScr = GetCardScreenRect();
    int anchorY = (cardScr.bottom > cardScr.top)
        ? std::min<LONG>(screenPt.y, cardScr.top - 4)
        : screenPt.y;

    menuOpen_ = true;
    HidePreview();
    KillTimer(hwnd_, kTimerHideDelay);

    if (owner != hwnd_) {
        // Show the 1x1 transparent owner at the top of the TOPMOST band and park DockWindow
        // directly beneath it (still TOPMOST over all normal apps!), so the #32768 popup
        // menu and all cascading submenus can NEVER be occluded behind the Dock.
        SetWindowPos(owner, HWND_TOPMOST, screenPt.x, anchorY, 1, 1, SWP_SHOWWINDOW);
        SetWindowPos(hwnd_, owner, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }

    AllowSetForegroundWindow(ASFW_ANY);
    SetForegroundWindow(owner);
    UINT cmd = TrackPopupMenuEx(
        menu,
        TPM_RETURNCMD | TPM_LEFTALIGN | TPM_BOTTOMALIGN,
        screenPt.x,
        anchorY,
        owner,
        nullptr
    );
    PostMessageW(owner, WM_NULL, 0, 0);
    if (owner != hwnd_) {
        ShowWindow(owner, SW_HIDE);
    }
    menuOpen_ = false;
    return cmd;
}

void DockWindow::ShowItemContextMenu(size_t idx, POINT screenPt) {
    if (idx >= items_.size()) return;

    // Snapshot fields by value so TrackPopupMenuEx re-entrancy / RefreshItems cannot invalidate them
    const bool isPinned = items_[idx].isPinned;
    const std::wstring appKey = items_[idx].appKey;
    const std::wstring title = items_[idx].title;
    const std::wstring launchTarget = items_[idx].launchTarget;
    const std::wstring aumid = items_[idx].aumid;
    const std::vector<HWND> windows = items_[idx].windows;
    const HWND primaryHwnd = items_[idx].primaryHwnd;
    const bool isActive = items_[idx].isActive;
    const bool isMinimized = items_[idx].isMinimized;

    const bool isUwpHost = IsUwpFrameHost(launchTarget);
    const std::wstring effectiveTarget = isUwpHost ? L"" : launchTarget;
    std::wstring effectiveAumid = aumid;
    if (isUwpHost && effectiveAumid.empty() && catalog_ && catalog_->IsReady() && !title.empty()) {
        if (auto app = catalog_->FindByHint(title)) {
            effectiveAumid = app->aumid.empty() ? app->id : app->aumid;
        }
    }
    const bool canLaunch = !effectiveAumid.empty() || !effectiveTarget.empty();
    const bool canRunAdmin = !effectiveTarget.empty() && !IsExplorerExePath(effectiveTarget);

    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    if (windows.size() == 1 && primaryHwnd && IsWindow(primaryHwnd)) {
        // Full single-window management options (available for BOTH pinned & unpinned running apps!)
        const bool isMax = WindowTracker::IsWindowMaximized(primaryHwnd);
        const bool canMax = WindowTracker::CanMaximizeWindow(primaryHwnd);
        const bool isTopMost = WindowTracker::IsWindowTopMost(primaryHwnd);

        if (isMinimized) {
            AppendMenuW(menu, MF_STRING, DOCK_CMD_ACTIVATE, L"还原窗口");
        } else {
            if (!isActive) {
                AppendMenuW(menu, MF_STRING, DOCK_CMD_ACTIVATE, L"切换到此窗口");
            }
            AppendMenuW(menu, MF_STRING, DOCK_CMD_MINIMIZE, L"最小化");
        }

        UINT maxFlags = MF_STRING | ((isMax || canMax) ? 0 : MF_GRAYED);
        AppendMenuW(menu, maxFlags, DOCK_CMD_MAX_RESTORE, isMax ? L"还原大小" : L"最大化");
        AppendMenuW(menu, MF_STRING | (isTopMost ? MF_CHECKED : 0), DOCK_CMD_TOPMOST, L"窗口置顶");

        HMENU snapMenu = CreatePopupMenu();
        if (snapMenu) {
            AppendMenuW(snapMenu, MF_STRING, DOCK_CMD_SNAP_LEFT, L"左半屏");
            AppendMenuW(snapMenu, MF_STRING, DOCK_CMD_SNAP_RIGHT, L"右半屏");
            AppendMenuW(snapMenu, MF_STRING, DOCK_CMD_SNAP_TOP, L"上半屏");
            AppendMenuW(snapMenu, MF_STRING, DOCK_CMD_SNAP_BOTTOM, L"下半屏");
            AppendMenuW(snapMenu, MF_SEPARATOR, 0, nullptr);
            AppendMenuW(snapMenu, MF_STRING, DOCK_CMD_SNAP_CENTER, L"居中显示");
            if (GetSystemMetrics(SM_CMONITORS) > 1) {
                AppendMenuW(snapMenu, MF_SEPARATOR, 0, nullptr);
                AppendMenuW(snapMenu, MF_STRING, DOCK_CMD_SNAP_NEXT_MON, L"移至下一个显示器");
            }
            AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(snapMenu), L"窗口布局");
        }
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    } else if (windows.size() > 1) {
        // Multi-window app management
        HMENU winListMenu = CreatePopupMenu();
        if (winListMenu) {
            size_t count = std::min<size_t>(windows.size(), 32);
            for (size_t wi = 0; wi < count; ++wi) {
                wchar_t wTitle[128]{};
                GetWindowTextW(windows[wi], wTitle, ARRAYSIZE(wTitle));
                std::wstring label = wTitle[0] ? std::wstring(wTitle) : (L"窗口 " + std::to_wstring(wi + 1));
                if (label.size() > 42) label = label.substr(0, 41) + L"…";
                UINT flags = MF_STRING | (GetForegroundWindow() == windows[wi] ? MF_CHECKED : 0);
                AppendMenuW(winListMenu, flags, DOCK_CMD_FOCUS_WIN_BASE + static_cast<UINT>(wi), label.c_str());
            }
            std::wstring subLabel = L"所有窗口 (" + std::to_wstring(windows.size()) + L")";
            AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(winListMenu), subLabel.c_str());
        }
        AppendMenuW(menu, MF_STRING, DOCK_CMD_MINIMIZE_ALL, L"最小化全部窗口");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    }

    // Launch / App actions
    if (canLaunch) {
        AppendMenuW(menu, MF_STRING, DOCK_CMD_NEW_WINDOW, windows.empty() ? L"打开应用" : L"打开新窗口");
    }
    if (canRunAdmin) {
        AppendMenuW(menu, MF_STRING, DOCK_CMD_RUN_ADMIN, L"以管理员身份运行");
    }
    if (!effectiveTarget.empty()) {
        AppendMenuW(menu, MF_STRING, DOCK_CMD_OPEN_LOC, L"打开文件所在位置");
    }

    // Pin / Unpin / Reorder
    if (isPinned) {
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        if (idx > 0) {
            AppendMenuW(menu, MF_STRING, DOCK_CMD_MOVE_LEFT, L"向左移动");
        }
        if (idx + 1 < pinnedCount_) {
            AppendMenuW(menu, MF_STRING, DOCK_CMD_MOVE_RIGHT, L"向右移动");
        }
        AppendMenuW(menu, MF_STRING, DOCK_CMD_UNPIN, L"从 Dock 解除固定");
    } else if (canLaunch) {
        AppendMenuW(menu, MF_STRING, DOCK_CMD_PIN, L"固定到 Dock");
    }

    // Close / Force Terminate (when running)
    if (!windows.empty()) {
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        if (windows.size() == 1) {
            AppendMenuW(menu, MF_STRING, DOCK_CMD_CLOSE, L"关闭窗口");
        } else {
            std::wstring closeAllTxt = L"关闭全部窗口 (" + std::to_wstring(windows.size()) + L")";
            AppendMenuW(menu, MF_STRING, DOCK_CMD_CLOSE_ALL, closeAllTxt.c_str());
        }
        AppendMenuW(menu, MF_STRING, DOCK_CMD_TERMINATE, L"强制结束进程…");
    }

    UINT cmd = TrackMenuAboveDock(menu, screenPt);
    DestroyMenu(menu);

    if (cmd >= DOCK_CMD_FOCUS_WIN_BASE && cmd < DOCK_CMD_FOCUS_WIN_BASE + 32) {
        size_t wi = static_cast<size_t>(cmd - DOCK_CMD_FOCUS_WIN_BASE);
        if (wi < windows.size()) {
            WindowTracker::BringToFront(windows[wi]);
        }
    } else {
        switch (cmd) {
        case DOCK_CMD_ACTIVATE:
            if (primaryHwnd) WindowTracker::BringToFront(primaryHwnd);
            break;
        case DOCK_CMD_MINIMIZE:
            if (primaryHwnd) WindowTracker::MinimizeWindow(primaryHwnd);
            break;
        case DOCK_CMD_MAX_RESTORE:
            if (primaryHwnd) WindowTracker::MaximizeOrRestoreWindow(primaryHwnd);
            break;
        case DOCK_CMD_TOPMOST:
            if (primaryHwnd) WindowTracker::ToggleTopMost(primaryHwnd);
            break;
        case DOCK_CMD_SNAP_LEFT:
            if (primaryHwnd) WindowTracker::SnapWindow(primaryHwnd, WindowSnapMode::LeftHalf);
            break;
        case DOCK_CMD_SNAP_RIGHT:
            if (primaryHwnd) WindowTracker::SnapWindow(primaryHwnd, WindowSnapMode::RightHalf);
            break;
        case DOCK_CMD_SNAP_TOP:
            if (primaryHwnd) WindowTracker::SnapWindow(primaryHwnd, WindowSnapMode::TopHalf);
            break;
        case DOCK_CMD_SNAP_BOTTOM:
            if (primaryHwnd) WindowTracker::SnapWindow(primaryHwnd, WindowSnapMode::BottomHalf);
            break;
        case DOCK_CMD_SNAP_CENTER:
            if (primaryHwnd) WindowTracker::SnapWindow(primaryHwnd, WindowSnapMode::Center);
            break;
        case DOCK_CMD_SNAP_NEXT_MON:
            if (primaryHwnd) WindowTracker::SnapWindow(primaryHwnd, WindowSnapMode::NextMonitor);
            break;
        case DOCK_CMD_NEW_WINDOW:
            if (!effectiveAumid.empty()) {
                AppCatalog::LaunchApp(effectiveAumid);
            } else if (!effectiveTarget.empty()) {
                if (IsExplorerExePath(effectiveTarget)) {
                    AppCatalog::LaunchFileExplorer();
                } else {
                    AppCatalog::LaunchExecutable(effectiveTarget);
                }
            }
            break;
        case DOCK_CMD_RUN_ADMIN:
            if (canRunAdmin) WindowTracker::RunAsAdmin(effectiveTarget);
            break;
        case DOCK_CMD_OPEN_LOC:
            if (!effectiveTarget.empty()) WindowTracker::OpenFileLocation(effectiveTarget);
            break;
        case DOCK_CMD_PIN:
            PinAppToDockAt(title, launchTarget, effectiveAumid, primaryHwnd, -1);
            break;
        case DOCK_CMD_UNPIN: {
            int curPin = isPinned ? static_cast<int>(idx) : FindPinnedIndex(effectiveTarget, effectiveAumid, appKey);
            if (curPin >= 0) UnpinAt(static_cast<size_t>(curPin));
            break;
        }
        case DOCK_CMD_MOVE_LEFT:
            if (isPinned) MovePin(idx, -1);
            break;
        case DOCK_CMD_MOVE_RIGHT:
            if (isPinned) MovePin(idx, +1);
            break;
        case DOCK_CMD_CLOSE:
            if (primaryHwnd) WindowTracker::CloseWindow(primaryHwnd);
            break;
        case DOCK_CMD_CLOSE_ALL:
            for (HWND h : windows) {
                WindowTracker::CloseWindow(h);
            }
            break;
        case DOCK_CMD_MINIMIZE_ALL:
            for (HWND h : windows) {
                WindowTracker::MinimizeWindow(h);
            }
            break;
        case DOCK_CMD_TERMINATE:
            if (primaryHwnd && IsWindow(primaryHwnd)) {
                std::wstring prompt = L"确定要强制结束「" + WindowTracker::QueryFriendlyAppName(launchTarget, title) +
                                      L"」的进程吗？\n未保存的内容可能会丢失。";
                if (MessageBoxW(nullptr, prompt.c_str(), L"PaperShell - 强制结束进程",
                                MB_YESNO | MB_ICONWARNING | MB_SETFOREGROUND | MB_TOPMOST) == IDYES) {
                    WindowTracker::TerminateWindowProcess(primaryHwnd);
                }
            }
            break;
        default:
            break;
        }
    }

    if (ShouldAutoHideNow()) {
        SetTimer(hwnd_, kTimerHideDelay, 400, nullptr);
    }
}

void DockWindow::ShowDockBackgroundMenu(POINT screenPt) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    AppendMenuW(menu, MF_STRING, DOCK_BG_SHOW_DESKTOP, L"全部最小化（显示桌面）");
    AppendMenuW(menu, MF_STRING, DOCK_BG_RESTORE_ALL, L"还原全部已最小化窗口");
    if (onOpenSettings) {
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, DOCK_BG_SETTINGS, L"PaperShell 设置…");
    }

    UINT cmd = TrackMenuAboveDock(menu, screenPt);
    DestroyMenu(menu);

    switch (cmd) {
    case DOCK_BG_SHOW_DESKTOP:
        if (tracker_) {
            for (const auto& w : tracker_->GetWindows()) {
                if (w.hwnd && !w.isMinimized) WindowTracker::MinimizeWindow(w.hwnd);
            }
        }
        break;
    case DOCK_BG_RESTORE_ALL:
        if (tracker_) {
            for (const auto& w : tracker_->GetWindows()) {
                if (w.hwnd && w.isMinimized) ShowWindowAsync(w.hwnd, SW_RESTORE);
            }
        }
        break;
    case DOCK_BG_SETTINGS:
        if (onOpenSettings) onOpenSettings();
        break;
    default:
        break;
    }

    if (ShouldAutoHideNow()) {
        SetTimer(hwnd_, kTimerHideDelay, 400, nullptr);
    }
}

LRESULT CALLBACK DockWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    DockWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<DockWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<DockWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self) return self->HandleMessage(msg, wParam, lParam);
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT DockWindow::HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_DISPLAYCHANGE:
    case WM_DPICHANGED:
        UpdateWindowGeometry();
        Render();
        return 0;

    case WM_LBUTTONDOWN: {
        if (!expandedWindow_) return 0;
        float scale = 96.0f / surface_.Dpi();
        float dx = GET_X_LPARAM(lParam) * scale;
        float dy = GET_Y_LPARAM(lParam) * scale;
        int idx = HitTestItem(dx, dy);
        if (idx >= 0 && idx < static_cast<int>(items_.size())) {
            pressIndex_ = idx;
            pressDipX_ = dx;
            pressDipY_ = dy;
            SetCapture(hwnd_);
        }
        return 0;
    }

    case WM_MOUSEMOVE: {
        if (!trackingMouse_) {
            TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd_, 0 };
            TrackMouseEvent(&tme);
            trackingMouse_ = true;
        }

        if (!expandedWindow_) {
            // Wake dock on bottom edge touch (unless a fullscreen game/video is active and avoidance is enabled)
            if (!settings_.dockAvoidFullscreen || !appBar_ || !appBar_->IsFullscreenAppActive(hwnd_)) {
                BeginReveal();
            }
            return 0;
        }

        float scale = 96.0f / surface_.Dpi();
        float dx = GET_X_LPARAM(lParam) * scale;
        float dy = GET_Y_LPARAM(lParam) * scale;

        // Check if user initiated a horizontal drag on a pressed Dock icon
        if (pressIndex_ >= 0 && pressIndex_ < static_cast<int>(items_.size()) && !dragging_) {
            if (std::fabs(dx - pressDipX_) >= kDragStartThresholdDip) {
                dragging_ = true;
                dragOriginIndex_ = pressIndex_;
                dragFromPinned_ = items_[pressIndex_].isPinned;
                dragAppKey_ = items_[pressIndex_].appKey;
                dragTargetSlot_ = pressIndex_;
                dragWillPin_ = false;

                D2D1_RECT_F card = GetCardRect();
                float cardCenterX = (card.left + card.right) * 0.5f;
                float origCx = items_[pressIndex_].hasVisualPos
                    ? (cardCenterX + items_[pressIndex_].visualCenterRelX)
                    : ((GetItemRect(static_cast<size_t>(pressIndex_)).left + GetItemRect(static_cast<size_t>(pressIndex_)).right) * 0.5f);
                dragGrabOffsetX_ = pressDipX_ - origCx;
                dragCurrentCenterX_ = dx - dragGrabOffsetX_;

                HidePreview();
                KillTimer(hwnd_, kTimerHideDelay);
                RequestAnimFrame();
            }
        }

        if (dragging_) {
            D2D1_RECT_F card = GetCardRect();
            float minX = card.left + kDockPaddingX;
            float maxX = card.right - kDockPaddingX;
            dragCurrentCenterX_ = std::clamp(dx - dragGrabOffsetX_, minX, std::max(minX, maxX));
            UpdateDragTarget(dragCurrentCenterX_);
            RequestAnimFrame();
            return 0;
        }

        D2D1_RECT_F card = GetCardRect();
        bool overCard = (dx >= card.left - 8.0f && dx <= card.right + 8.0f && dy >= card.top - 12.0f);

        if (overCard) {
            KillTimer(hwnd_, kTimerHideDelay);
            if (revealTarget_ < 1.0f) BeginReveal();
        } else if (ShouldAutoHideNow() && !menuOpen_) {
            SetTimer(hwnd_, kTimerHideDelay, static_cast<UINT>(settings_.dockHideDelayMs), nullptr);
        }

        int hit = HitTestItem(dx, dy);
        if (hit != hoveredIndex_) {
            hoveredIndex_ = hit;
            RequestAnimFrame();

            if (hit >= 0) {
                KillTimer(hwnd_, kTimerPreviewHide);
                auto previews = CollectPreviewItemsFor(static_cast<size_t>(hit));
                if (!previews.empty()) {
                    if (preview_.IsVisible()) {
                        KillTimer(hwnd_, kTimerPreviewShow);
                        ShowPreviewForIndex(static_cast<size_t>(hit));
                    } else {
                        pendingPreviewIndex_ = hit;
                        SetTimer(hwnd_, kTimerPreviewShow, 180, nullptr);
                    }
                } else {
                    HidePreview();
                }
            } else {
                KillTimer(hwnd_, kTimerPreviewShow);
                pendingPreviewIndex_ = -1;
                if (preview_.IsVisible()) {
                    SetTimer(hwnd_, kTimerPreviewHide, 200, nullptr);
                }
            }
        }
        return 0;
    }

    case WM_CAPTURECHANGED:
        if (dragging_) {
            CancelDrag();
        }
        pressIndex_ = -1;
        return 0;

    case WM_MOUSELEAVE:
        trackingMouse_ = false;
        if (dragging_) return 0;
        if (hoveredIndex_ != -1) {
            hoveredIndex_ = -1;
            RequestAnimFrame();
        }
        KillTimer(hwnd_, kTimerPreviewShow);
        pendingPreviewIndex_ = -1;
        if (preview_.IsVisible()) {
            SetTimer(hwnd_, kTimerPreviewHide, 220, nullptr);
        }
        if (ShouldAutoHideNow() && !menuOpen_ && expandedWindow_) {
            SetTimer(hwnd_, kTimerHideDelay, static_cast<UINT>(settings_.dockHideDelayMs), nullptr);
        }
        return 0;

    case WM_TIMER:
        if (wParam == kTimerOverlapCheck) {
            KillTimer(hwnd_, kTimerOverlapCheck);
            EvaluateSmartHide();
        } else if (wParam == kTimerPreviewShow) {
            KillTimer(hwnd_, kTimerPreviewShow);
            if (!dragging_ && pendingPreviewIndex_ >= 0 && pendingPreviewIndex_ == hoveredIndex_) {
                ShowPreviewForIndex(static_cast<size_t>(pendingPreviewIndex_));
            }
            pendingPreviewIndex_ = -1;
        } else if (wParam == kTimerPreviewHide) {
            KillTimer(hwnd_, kTimerPreviewHide);
            if (preview_.IsVisible() &&
                !preview_.IsCursorInsideOrBridge(GetCardScreenRect()) &&
                !IsCursorOverDockCard()) {
                HidePreview();
            }
        } else if (wParam == kTimerHideDelay) {
            KillTimer(hwnd_, kTimerHideDelay);
            // Keep dock open while dragging, or while cursor is on dock card / inside live preview flyout!
            if (dragging_ || IsCursorOverDockCard() || preview_.IsCursorInsideOrBridge(GetCardScreenRect())) {
                return 0;
            }
            BeginHide();
        }
        return 0;

    case WM_LBUTTONUP: {
        bool wasDragging = dragging_;
        if (GetCapture() == hwnd_) {
            // ReleaseCapture triggers WM_CAPTURECHANGED; handle commit BEFORE ReleaseCapture so it isn't canceled
            if (wasDragging) {
                CommitDrag();
            }
            ReleaseCapture();
        } else if (wasDragging) {
            CommitDrag();
        }
        pressIndex_ = -1;
        if (wasDragging) return 0;

        HidePreview();
        float scale = 96.0f / surface_.Dpi();
        int idx = HitTestItem(GET_X_LPARAM(lParam) * scale, GET_Y_LPARAM(lParam) * scale);
        if (idx >= 0 && idx < static_cast<int>(items_.size())) {
            const auto& item = items_[idx];
            if (item.windows.empty()) {
                // Pinned app with no open windows -> launch!
                if (!item.aumid.empty()) {
                    AppCatalog::LaunchApp(item.aumid);
                } else if (!item.launchTarget.empty()) {
                    if (IsExplorerExePath(item.launchTarget)) {
                        AppCatalog::LaunchFileExplorer();
                    } else {
                        AppCatalog::LaunchExecutable(item.launchTarget);
                    }
                }
            } else if (item.windows.size() == 1) {
                WindowTracker::ActivateOrToggleWindow(item.windows[0]);
            } else {
                // Multi-window app: cycle to next window if currently active, else focus most relevant window
                HWND fg = GetForegroundWindow();
                size_t nextIdx = 0;
                bool fgMatched = false;
                for (size_t wi = 0; wi < item.windows.size(); ++wi) {
                    if (item.windows[wi] == fg) {
                        nextIdx = (wi + 1) % item.windows.size();
                        fgMatched = true;
                        break;
                    }
                }
                if (!fgMatched) {
                    for (size_t wi = 0; wi < item.windows.size(); ++wi) {
                        if (!IsIconic(item.windows[wi])) {
                            nextIdx = wi;
                            break;
                        }
                    }
                }
                WindowTracker::BringToFront(item.windows[nextIdx]);
            }
            if (ShouldAutoHideNow()) {
                BeginHide();
            }
        }
        return 0;
    }

    case WM_RBUTTONUP: {
        if (dragging_) {
            CancelDrag();
            if (GetCapture() == hwnd_) ReleaseCapture();
            return 0;
        }
        float scale = 96.0f / surface_.Dpi();
        float dx = GET_X_LPARAM(lParam) * scale;
        float dy = GET_Y_LPARAM(lParam) * scale;
        int idx = HitTestItem(dx, dy);
        POINT screenPt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        ClientToScreen(hwnd_, &screenPt);
        if (idx >= 0 && idx < static_cast<int>(items_.size())) {
            ShowItemContextMenu(static_cast<size_t>(idx), screenPt);
        } else {
            D2D1_RECT_F card = GetCardRect();
            if (dx >= card.left && dx <= card.right && dy >= card.top && dy <= card.bottom) {
                ShowDockBackgroundMenu(screenPt);
            }
        }
        return 0;
    }

    case WM_NCHITTEST: {
        if (!expandedWindow_) {
            return HTCLIENT;
        }
        POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        ScreenToClient(hwnd_, &pt);
        float scale = 96.0f / surface_.Dpi();
        float dx = pt.x * scale;
        float dy = pt.y * scale;
        D2D1_RECT_F card = GetCardRect();
        // Only intercept mouse inside the cardstock pill (plus small hover cushion) or bottom edge
        if ((dx >= card.left - 6.0f && dx <= card.right + 6.0f && dy >= card.top - 8.0f) ||
            dy >= surface_.DipHeight() - PaperTheme::TriggerStripPx) {
            return HTCLIENT;
        }
        return HTTRANSPARENT;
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
