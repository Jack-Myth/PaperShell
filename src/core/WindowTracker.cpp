#include "core/WindowTracker.h"
#include "core/AppCatalog.h"

#include <appmodel.h>
#include <dwmapi.h>
#include <propkey.h>
#include <propsys.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <winver.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdio>

namespace PaperShell {

using Microsoft::WRL::ComPtr;

namespace {

std::wstring ReadPropString(IPropertyStore* store, REFPROPERTYKEY key) {
    if (!store) return {};
    PROPVARIANT pv;
    PropVariantInit(&pv);
    std::wstring out;
    if (SUCCEEDED(store->GetValue(key, &pv))) {
        if (pv.vt == VT_LPWSTR && pv.pwszVal && pv.pwszVal[0] != L'\0') {
            out = pv.pwszVal;
        }
        PropVariantClear(&pv);
    }
    return out;
}

std::wstring ExpandEnvString(const std::wstring& in) {
    if (in.find(L'%') == std::wstring::npos) return in;
    wchar_t buf[MAX_PATH * 4]{};
    DWORD n = ExpandEnvironmentStringsW(in.c_str(), buf, ARRAYSIZE(buf));
    if (n > 0 && n < ARRAYSIZE(buf)) return std::wstring(buf);
    return in;
}

// Extracts an existing executable path from a PKEY_AppUserModel_RelaunchCommand string
// (e.g., `"D:\Steam\steam.exe" -silent` or `D:\Steam\steam.exe`).
std::wstring ExtractExeFromRelaunchCommand(const std::wstring& rawCmd) {
    std::wstring cmd = ExpandEnvString(rawCmd);
    while (!cmd.empty() && (cmd.front() == L' ' || cmd.front() == L'\t')) cmd.erase(cmd.begin());
    if (cmd.empty()) return {};

    auto isValidExeFile = [](const std::wstring& p) -> bool {
        if (p.empty()) return false;
        DWORD attrs = GetFileAttributesW(p.c_str());
        return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
    };

    if (cmd.front() == L'"') {
        size_t close = cmd.find(L'"', 1);
        if (close != std::wstring::npos) {
            std::wstring candidate = cmd.substr(1, close - 1);
            if (isValidExeFile(candidate)) return candidate;
        }
        return {};
    }

    if (isValidExeFile(cmd)) return cmd;

    // Unquoted path possibly containing spaces before arguments: try splitting at each space
    for (size_t pos = cmd.find(L' '); pos != std::wstring::npos; pos = cmd.find(L' ', pos + 1)) {
        std::wstring candidate = cmd.substr(0, pos);
        if (isValidExeFile(candidate)) return candidate;
    }
    return {};
}

std::wstring ResolveDisplayNameResource(const std::wstring& raw) {
    if (raw.empty()) return {};
    if (raw.front() == L'@') {
        wchar_t buf[256]{};
        if (SUCCEEDED(SHLoadIndirectString(raw.c_str(), buf, ARRAYSIZE(buf), nullptr)) && buf[0] != L'\0') {
            return std::wstring(buf);
        }
        return {};
    }
    return raw;
}

} // namespace

WindowTracker* WindowTracker::instance_ = nullptr;

bool WindowTracker::Initialize(HWND hostHwnd, IWICImagingFactory* wic) {
    Shutdown();
    hostHwnd_ = hostHwnd;
    wic_ = wic;
    instance_ = this;

    if (hostHwnd_) {
        shellHookRegistered_ = RegisterShellHookWindow(hostHwnd_) != FALSE;
    }

    eventHook1_ = SetWinEventHook(
        EVENT_SYSTEM_FOREGROUND,
        EVENT_SYSTEM_MINIMIZEEND,
        nullptr,
        &WindowTracker::WinEventProc,
        0,
        0,
        WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS
    );

    eventHookShowHide_ = SetWinEventHook(
        EVENT_OBJECT_DESTROY,
        EVENT_OBJECT_HIDE,
        nullptr,
        &WindowTracker::WinEventProc,
        0,
        0,
        WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS
    );

    eventHookName_ = SetWinEventHook(
        EVENT_OBJECT_NAMECHANGE,
        EVENT_OBJECT_NAMECHANGE,
        nullptr,
        &WindowTracker::WinEventProc,
        0,
        0,
        WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS
    );

    eventHookCloak_ = SetWinEventHook(
        EVENT_OBJECT_CLOAKED,
        EVENT_OBJECT_UNCLOAKED,
        nullptr,
        &WindowTracker::WinEventProc,
        0,
        0,
        WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS
    );

    RefreshAll();
    return true;
}

void WindowTracker::Shutdown() {
    if (eventHook1_) {
        UnhookWinEvent(eventHook1_);
        eventHook1_ = nullptr;
    }
    if (eventHookShowHide_) {
        UnhookWinEvent(eventHookShowHide_);
        eventHookShowHide_ = nullptr;
    }
    if (eventHookName_) {
        UnhookWinEvent(eventHookName_);
        eventHookName_ = nullptr;
    }
    if (eventHookCloak_) {
        UnhookWinEvent(eventHookCloak_);
        eventHookCloak_ = nullptr;
    }
    if (shellHookRegistered_ && hostHwnd_) {
        DeregisterShellHookWindow(hostHwnd_);
        shellHookRegistered_ = false;
    }
    if (instance_ == this) {
        instance_ = nullptr;
    }
    windows_.clear();
    mruOrder_.clear();
    exeIconCache_.clear();
}

bool WindowTracker::IsTaskbarWindow(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd) || !IsWindowVisible(hwnd)) return false;

    // Must be a true top-level window — NEVER a WS_CHILD (fixes Chromium/Electron
    // "Chrome Legacy Window" / Chrome_RenderWidgetHostHWND leaking via EVENT_OBJECT_SHOW!)
    LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    if (style & WS_CHILD) return false;
    if (GetAncestor(hwnd, GA_ROOT) != hwnd) return false;

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == GetCurrentProcessId()) return false;

    LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (exStyle & WS_EX_TOOLWINDOW) return false;
    if (exStyle & WS_EX_NOACTIVATE) {
        if (!(exStyle & WS_EX_APPWINDOW)) return false;
    }

    // Must be an unowned top-level window (unless explicitly marked WS_EX_APPWINDOW)
    HWND owner = GetWindow(hwnd, GW_OWNER);
    if (owner != nullptr && !(exStyle & WS_EX_APPWINDOW)) return false;
    HWND parent = GetParent(hwnd);
    if (parent != nullptr && parent != GetDesktopWindow() && !(exStyle & WS_EX_APPWINDOW)) return false;

    // Skip cloaked UWP/background windows
    BOOL cloaked = FALSE;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) {
        return false;
    }

    // Skip degenerate 0x0 or 1x1 invisible helper windows when not minimized
    if (!IsIconic(hwnd)) {
        RECT wr{};
        if (GetWindowRect(hwnd, &wr)) {
            if ((wr.right - wr.left) <= 1 && (wr.bottom - wr.top) <= 1) {
                return false;
            }
        }
    }

    // Must have non-empty title
    int len = GetWindowTextLengthW(hwnd);
    if (len <= 0) return false;

    // Filter out system shell overlays, Chromium internal render hosts, IME helpers, and empty UWP hosts
    wchar_t cls[128]{};
    GetClassNameW(hwnd, cls, ARRAYSIZE(cls));
    if (wcscmp(cls, L"Progman") == 0 ||
        wcscmp(cls, L"WorkerW") == 0 ||
        wcscmp(cls, L"Shell_TrayWnd") == 0 ||
        wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0 ||
        wcscmp(cls, L"Windows.UI.Core.CoreWindow") == 0 ||
        wcscmp(cls, L"ForegroundStaging") == 0 ||
        wcscmp(cls, L"ApplicationManager_DesktopShellWindow") == 0 ||
        wcscmp(cls, L"Chrome_RenderWidgetHostHWND") == 0 ||
        wcscmp(cls, L"Intermediate D3D Window") == 0 ||
        wcscmp(cls, L"IME") == 0 ||
        wcscmp(cls, L"MSCTFIME UI") == 0 ||
        wcscmp(cls, L"Shell_InputSwitchTopLevelWindow") == 0 ||
        wcscmp(cls, L"NarratorHelperWindow") == 0 ||
        wcscmp(cls, L"DummyDWMListenerWindow") == 0) {
        return false;
    }

    return true;
}

void WindowTracker::RefreshAll() {
    windows_.clear();

    EnumWindows([](HWND hwnd, LPARAM lParam) -> BOOL {
        auto* self = reinterpret_cast<WindowTracker*>(lParam);
        if (IsTaskbarWindow(hwnd)) {
            self->UpsertWindow(hwnd);
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(this));

    // Prune stale entries from MRU list and append any newly discovered windows
    mruOrder_.erase(
        std::remove_if(mruOrder_.begin(), mruOrder_.end(), [this](HWND h) {
            if (!IsWindow(h)) return true;
            return std::none_of(windows_.begin(), windows_.end(), [h](const TrackedWindow& w) {
                return w.hwnd == h;
            });
        }),
        mruOrder_.end()
    );
    for (const auto& w : windows_) {
        if (std::find(mruOrder_.begin(), mruOrder_.end(), w.hwnd) == mruOrder_.end()) {
            mruOrder_.push_back(w.hwnd);
        }
    }

    UpdateForeground(GetForegroundWindow());
    NotifyChanged();
}

void WindowTracker::HandleShellHookMessage(WPARAM wParam, LPARAM lParam) {
    HWND target = reinterpret_cast<HWND>(lParam);
    UINT code = static_cast<UINT>(wParam & 0x7FFF);

    switch (code) {
    case HSHELL_WINDOWCREATED:
        if (IsTaskbarWindow(target)) {
            UpsertWindow(target);
            NotifyChanged();
        }
        break;
    case HSHELL_WINDOWDESTROYED:
        RemoveWindow(target);
        NotifyChanged();
        break;
    case HSHELL_WINDOWACTIVATED:
    case HSHELL_RUDEAPPACTIVATED:
        UpdateForeground(target);
        NotifyChanged();
        break;
    case HSHELL_REDRAW:
    case HSHELL_FLASH:
        if (IsTaskbarWindow(target)) {
            UpsertWindow(target);
            if (code == HSHELL_FLASH) {
                for (auto& w : windows_) {
                    if (w.hwnd == target && !w.isActive) w.isFlashing = true;
                }
            }
            NotifyChanged();
        }
        break;
    default:
        break;
    }
}

void CALLBACK WindowTracker::WinEventProc(
    HWINEVENTHOOK,
    DWORD event,
    HWND hwnd,
    LONG idObject,
    LONG idChild,
    DWORD,
    DWORD
) {
    if (!instance_ || !hwnd || idObject != OBJID_WINDOW || idChild != CHILDID_SELF) return;
    switch (event) {
    case EVENT_SYSTEM_FOREGROUND:
    case EVENT_SYSTEM_MOVESIZEEND:
    case EVENT_SYSTEM_MINIMIZESTART:
    case EVENT_SYSTEM_MINIMIZEEND:
    case EVENT_OBJECT_DESTROY:
    case EVENT_OBJECT_SHOW:
    case EVENT_OBJECT_HIDE:
    case EVENT_OBJECT_NAMECHANGE:
    case EVENT_OBJECT_CLOAKED:
    case EVENT_OBJECT_UNCLOAKED:
        break;
    default:
        return;
    }
    // Fast-path reject child windows before touching window tracking state
    if ((GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_CHILD) != 0) return;
    instance_->OnWinEvent(event, hwnd);
}

void WindowTracker::OnWinEvent(DWORD event, HWND hwnd) {
    switch (event) {
    case EVENT_SYSTEM_FOREGROUND:
        TrySuppressNativeShellWindow(hwnd);
        UpdateForeground(hwnd);
        NotifyChanged();
        if (onGeometryChanged_) onGeometryChanged_();
        break;
    case EVENT_OBJECT_SHOW:
    case EVENT_OBJECT_UNCLOAKED:
    case EVENT_SYSTEM_MINIMIZEEND:
        TrySuppressNativeShellWindow(hwnd);
        if (IsTaskbarWindow(hwnd)) {
            UpsertWindow(hwnd);
            NotifyChanged();
            if (onGeometryChanged_) onGeometryChanged_();
        }
        break;
    case EVENT_SYSTEM_MINIMIZESTART:
        for (auto& w : windows_) {
            if (w.hwnd == hwnd) {
                w.isMinimized = true;
                w.isActive = false;
                NotifyChanged();
                if (onGeometryChanged_) onGeometryChanged_();
                break;
            }
        }
        break;
    case EVENT_OBJECT_DESTROY:
    case EVENT_OBJECT_HIDE:
    case EVENT_OBJECT_CLOAKED: {
        size_t before = windows_.size();
        RemoveWindow(hwnd);
        if (windows_.size() != before) {
            NotifyChanged();
            if (onGeometryChanged_) onGeometryChanged_();
        }
        break;
    }
    case EVENT_OBJECT_NAMECHANGE:
        for (auto& w : windows_) {
            if (w.hwnd == hwnd) {
                int len = GetWindowTextLengthW(hwnd);
                if (len > 0) {
                    std::wstring newTitle(len + 1, L'\0');
                    GetWindowTextW(hwnd, newTitle.data(), len + 1);
                    newTitle.resize(wcslen(newTitle.c_str()));
                    if (newTitle != w.title) {
                        w.title = std::move(newTitle);
                        NotifyChanged();
                    }
                }
                break;
            }
        }
        break;
    case EVENT_SYSTEM_MOVESIZEEND:
        if (onGeometryChanged_) onGeometryChanged_();
        break;
    default:
        break;
    }
}

void WindowTracker::UpsertWindow(HWND hwnd) {
    if (!IsTaskbarWindow(hwnd)) return;

    int len = GetWindowTextLengthW(hwnd);
    std::wstring title(len + 1, L'\0');
    GetWindowTextW(hwnd, title.data(), len + 1);
    title.resize(wcslen(title.c_str()));

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);

    for (auto& w : windows_) {
        if (w.hwnd == hwnd) {
            w.title = std::move(title);
            w.isMinimized = IsIconic(hwnd) != FALSE;
            if (!w.propsQueried || (w.appUserModelId.empty() && w.relaunchExePath.empty())) {
                std::wstring prevRelaunch = w.relaunchExePath;
                QueryWindowAppProperties(hwnd, pid, w);
                if (!w.relaunchExePath.empty() && w.relaunchExePath != prevRelaunch) {
                    ExtractWindowIcon(hwnd, w.relaunchExePath, w.icon);
                }
            }
            if ((!w.icon || !w.icon->IsValid()) && !w.iconAttempted) {
                w.iconAttempted = true;
                const std::wstring& iconExe = !w.relaunchExePath.empty() ? w.relaunchExePath : w.exePath;
                ExtractWindowIcon(hwnd, iconExe, w.icon);
            }
            return;
        }
    }

    TrackedWindow item;
    item.hwnd = hwnd;
    item.pid = pid;
    item.title = std::move(title);
    item.exePath = QueryProcessPath(pid);
    QueryWindowAppProperties(hwnd, pid, item);
    item.isMinimized = IsIconic(hwnd) != FALSE;
    item.isActive = (GetForegroundWindow() == hwnd);
    item.iconAttempted = true;
    const std::wstring& iconExe = !item.relaunchExePath.empty() ? item.relaunchExePath : item.exePath;
    ExtractWindowIcon(hwnd, iconExe, item.icon);

    bool isActive = item.isActive;
    windows_.push_back(std::move(item));
    if (isActive) {
        TouchMru(hwnd);
    } else if (std::find(mruOrder_.begin(), mruOrder_.end(), hwnd) == mruOrder_.end()) {
        mruOrder_.push_back(hwnd);
    }
}

void WindowTracker::RemoveWindow(HWND hwnd) {
    auto it = std::remove_if(windows_.begin(), windows_.end(), [hwnd](const TrackedWindow& w) {
        return w.hwnd == hwnd || !IsWindow(w.hwnd);
    });
    windows_.erase(it, windows_.end());

    auto mit = std::remove_if(mruOrder_.begin(), mruOrder_.end(), [hwnd](HWND h) {
        return h == hwnd || !IsWindow(h);
    });
    mruOrder_.erase(mit, mruOrder_.end());
}

void WindowTracker::TouchMru(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;
    mruOrder_.erase(std::remove(mruOrder_.begin(), mruOrder_.end(), hwnd), mruOrder_.end());
    mruOrder_.insert(mruOrder_.begin(), hwnd);
}

std::vector<TrackedWindow> WindowTracker::GetWindowsMru() const {
    std::vector<TrackedWindow> out;
    out.reserve(windows_.size());

    for (HWND h : mruOrder_) {
        if (!IsWindow(h)) continue;
        for (const auto& w : windows_) {
            if (w.hwnd == h) {
                out.push_back(w);
                break;
            }
        }
    }
    for (const auto& w : windows_) {
        if (!IsWindow(w.hwnd)) continue;
        if (std::find(mruOrder_.begin(), mruOrder_.end(), w.hwnd) == mruOrder_.end()) {
            out.push_back(w);
        }
    }
    return out;
}

void WindowTracker::UpdateForeground(HWND fgHwnd) {
    if (fgHwnd && IsTaskbarWindow(fgHwnd)) {
        UpsertWindow(fgHwnd);
    }
    bool foundFg = false;
    for (auto& w : windows_) {
        w.isActive = (w.hwnd == fgHwnd);
        if (w.isActive) {
            w.isFlashing = false;
            w.isMinimized = false;
            foundFg = true;
        }
    }
    if (foundFg) {
        TouchMru(fgHwnd);
    }
}

void WindowTracker::QueryWindowAppProperties(HWND hwnd, DWORD pid, TrackedWindow& item) {
    item.propsQueried = true;

    ComPtr<IPropertyStore> store;
    if (hwnd && SUCCEEDED(SHGetPropertyStoreForWindow(hwnd, IID_PPV_ARGS(&store))) && store) {
        std::wstring aumid = ReadPropString(store.Get(), PKEY_AppUserModel_ID);
        if (!aumid.empty()) {
            item.appUserModelId = std::move(aumid);
        }
        std::wstring relaunchCmd = ReadPropString(store.Get(), PKEY_AppUserModel_RelaunchCommand);
        if (!relaunchCmd.empty()) {
            std::wstring exe = ExtractExeFromRelaunchCommand(relaunchCmd);
            if (!exe.empty()) {
                item.relaunchExePath = std::move(exe);
            }
        }
        std::wstring dispRes = ReadPropString(store.Get(), PKEY_AppUserModel_RelaunchDisplayNameResource);
        if (!dispRes.empty()) {
            std::wstring resolved = ResolveDisplayNameResource(dispRes);
            if (!resolved.empty()) {
                item.relaunchDisplayName = std::move(resolved);
            }
        }
    }

    // Fall back to MSIX / UWP process-level AppUserModelID if the window didn't set PKEY_AppUserModel_ID
    if (item.appUserModelId.empty() && pid != 0) {
        HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (hProc) {
            UINT32 len = 0;
            if (GetApplicationUserModelId(hProc, &len, nullptr) == ERROR_INSUFFICIENT_BUFFER && len > 1 && len <= 512) {
                std::wstring buf(len, L'\0');
                if (GetApplicationUserModelId(hProc, &len, buf.data()) == ERROR_SUCCESS) {
                    buf.resize(wcslen(buf.c_str()));
                    if (!buf.empty()) {
                        item.appUserModelId = std::move(buf);
                        item.isPackagedAumid = true;
                    }
                }
            }
            CloseHandle(hProc);
        }
    }
}

std::wstring WindowTracker::QueryProcessPath(DWORD pid) {
    if (!pid) return {};
    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hProc) return {};

    wchar_t buf[MAX_PATH * 2]{};
    DWORD size = ARRAYSIZE(buf);
    std::wstring result;
    if (QueryFullProcessImageNameW(hProc, 0, buf, &size)) {
        result.assign(buf, size);
    }
    CloseHandle(hProc);
    return result;
}

bool WindowTracker::ExtractWindowIcon(HWND hwnd, const std::wstring& exePath, IconPixelsPtr& outPixels) {
    if (!wic_) return false;

    HICON hIcon = nullptr;
    DWORD_PTR res = 0;

    if (SendMessageTimeoutW(hwnd, WM_GETICON, ICON_BIG, 0, SMTO_ABORTIFHUNG, 50, &res) && res) {
        hIcon = reinterpret_cast<HICON>(res);
    }
    if (!hIcon) {
        hIcon = reinterpret_cast<HICON>(GetClassLongPtrW(hwnd, GCLP_HICON));
    }
    if (!hIcon && SendMessageTimeoutW(hwnd, WM_GETICON, ICON_SMALL2, 0, SMTO_ABORTIFHUNG, 50, &res) && res) {
        hIcon = reinterpret_cast<HICON>(res);
    }
    if (!hIcon) {
        hIcon = reinterpret_cast<HICON>(GetClassLongPtrW(hwnd, GCLP_HICONSM));
    }

    auto winPixels = std::make_shared<IconPixels>();
    if (hIcon) {
        IconConverter::HIconToPixels(wic_, hIcon, *winPixels);
        if (winPixels->IsValid()) {
            IconConverter::DownscalePixels(wic_, *winPixels, 128);
        }
    }

    // If the window already supplies a genuinely high-res HICON (>= 96px), keep it as-is.
    if (winPixels->IsValid() && winPixels->width >= 96 && winPixels->height >= 96) {
        outPixels = std::move(winPixels);
        return true;
    }

    // Most Win32 windows only return a 32x32 ICON_BIG via WM_GETICON, which looks blurry when
    // rendered at large Dock sizes. Upgrade to the executable's 128x128 shell icon (skipping UWP host).
    if (!exePath.empty()) {
        size_t slash = exePath.find_last_of(L"\\/");
        const wchar_t* fileName = (slash != std::wstring::npos) ? (exePath.c_str() + slash + 1) : exePath.c_str();
        const bool isUwpHost = (_wcsicmp(fileName, L"ApplicationFrameHost.exe") == 0);

        if (!isUwpHost) {
            IconPixelsPtr exePixels;
            auto it = exeIconCache_.find(exePath);
            if (it != exeIconCache_.end()) {
                exePixels = it->second;
            } else {
                auto loaded = std::make_shared<IconPixels>();
                if (IconConverter::LoadHighResFileIcon(wic_, exePath, 128, *loaded) && loaded->IsValid()) {
                    if (exeIconCache_.size() >= 96) {
                        exeIconCache_.erase(exeIconCache_.begin());
                    }
                    exePixels = loaded;
                    exeIconCache_[exePath] = std::move(loaded);
                }
            }

            if (exePixels && exePixels->IsValid() && (!winPixels->IsValid() || exePixels->width > winPixels->width)) {
                outPixels = std::move(exePixels);
                return true;
            }
        }
    }

    if (winPixels->IsValid()) {
        outPixels = std::move(winPixels);
        return true;
    }

    return false;
}

void WindowTracker::BringToFront(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;

    HWND fg = GetForegroundWindow();
    if (IsIconic(hwnd)) {
        ShowWindowAsync(hwnd, SW_RESTORE);
    }

    DWORD fgThread = fg ? GetWindowThreadProcessId(fg, nullptr) : 0;
    DWORD curThread = GetCurrentThreadId();
    if (fgThread && fgThread != curThread) {
        AttachThreadInput(curThread, fgThread, TRUE);
    }

    AllowSetForegroundWindow(ASFW_ANY);
    BringWindowToTop(hwnd);
    SetForegroundWindow(hwnd);

    if (fgThread && fgThread != curThread) {
        AttachThreadInput(curThread, fgThread, FALSE);
    }
}

void WindowTracker::ActivateOrToggleWindow(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;

    HWND fg = GetForegroundWindow();
    if (fg == hwnd && !IsIconic(hwnd)) {
        ShowWindowAsync(hwnd, SW_MINIMIZE);
        return;
    }

    BringToFront(hwnd);
}

void WindowTracker::MinimizeWindow(HWND hwnd) {
    if (hwnd && IsWindow(hwnd)) {
        ShowWindowAsync(hwnd, SW_MINIMIZE);
    }
}

bool WindowTracker::IsWindowMaximized(HWND hwnd) {
    return hwnd && IsWindow(hwnd) && IsZoomed(hwnd) != FALSE;
}

bool WindowTracker::CanMaximizeWindow(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return false;
    LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    return (style & WS_MAXIMIZEBOX) != 0;
}

void WindowTracker::MaximizeOrRestoreWindow(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;
    if (IsZoomed(hwnd) || IsIconic(hwnd)) {
        ShowWindowAsync(hwnd, SW_RESTORE);
    } else if (CanMaximizeWindow(hwnd)) {
        ShowWindowAsync(hwnd, SW_MAXIMIZE);
    }
    BringToFront(hwnd);
}

bool WindowTracker::IsWindowTopMost(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return false;
    return (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
}

void WindowTracker::ToggleTopMost(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;
    bool nowTopMost = !IsWindowTopMost(hwnd);
    SetWindowPos(
        hwnd,
        nowTopMost ? HWND_TOPMOST : HWND_NOTOPMOST,
        0, 0, 0, 0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE
    );
}

void WindowTracker::SnapWindow(HWND hwnd, WindowSnapMode mode) {
    if (!hwnd || !IsWindow(hwnd)) return;

    // Collect all monitors for NextMonitor support
    struct MonCollector {
        std::vector<HMONITOR> list;
        static BOOL CALLBACK Proc(HMONITOR hMon, HDC, LPRECT, LPARAM lParam) {
            reinterpret_cast<MonCollector*>(lParam)->list.push_back(hMon);
            return TRUE;
        }
    };

    HMONITOR curMon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO curMi{};
    curMi.cbSize = sizeof(curMi);
    if (!GetMonitorInfoW(curMon, &curMi)) return;

    if (IsIconic(hwnd) || IsZoomed(hwnd)) {
        ShowWindow(hwnd, SW_RESTORE);
    }

    // Measure invisible DWM shadow/resize frame margins so snapped windows sit flush with work area edges
    RECT winRc{}, extRc{};
    GetWindowRect(hwnd, &winRc);
    int padL = 0, padT = 0, padR = 0, padB = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &extRc, sizeof(extRc)))) {
        padL = extRc.left - winRc.left;
        padT = extRc.top - winRc.top;
        padR = winRc.right - extRc.right;
        padB = winRc.bottom - extRc.bottom;
    }

    RECT wa = curMi.rcWork;
    int waW = wa.right - wa.left;
    int waH = wa.bottom - wa.top;
    int targetX = winRc.left;
    int targetY = winRc.top;
    int targetW = winRc.right - winRc.left;
    int targetH = winRc.bottom - winRc.top;

    switch (mode) {
    case WindowSnapMode::LeftHalf:
        targetX = wa.left - padL;
        targetY = wa.top - padT;
        targetW = waW / 2 + padL + padR;
        targetH = waH + padT + padB;
        break;
    case WindowSnapMode::RightHalf:
        targetX = wa.left + waW / 2 - padL;
        targetY = wa.top - padT;
        targetW = (waW - waW / 2) + padL + padR;
        targetH = waH + padT + padB;
        break;
    case WindowSnapMode::TopHalf:
        targetX = wa.left - padL;
        targetY = wa.top - padT;
        targetW = waW + padL + padR;
        targetH = waH / 2 + padT + padB;
        break;
    case WindowSnapMode::BottomHalf:
        targetX = wa.left - padL;
        targetY = wa.top + waH / 2 - padT;
        targetW = waW + padL + padR;
        targetH = (waH - waH / 2) + padT + padB;
        break;
    case WindowSnapMode::Center: {
        int visW = std::min(waW - 40, std::max(320, targetW - padL - padR));
        int visH = std::min(waH - 40, std::max(240, targetH - padT - padB));
        targetW = visW + padL + padR;
        targetH = visH + padT + padB;
        targetX = wa.left + (waW - visW) / 2 - padL;
        targetY = wa.top + (waH - visH) / 2 - padT;
        break;
    }
    case WindowSnapMode::NextMonitor: {
        MonCollector mc;
        EnumDisplayMonitors(nullptr, nullptr, &MonCollector::Proc, reinterpret_cast<LPARAM>(&mc));
        if (mc.list.size() <= 1) return;
        size_t nextIdx = 0;
        for (size_t i = 0; i < mc.list.size(); ++i) {
            if (mc.list[i] == curMon) {
                nextIdx = (i + 1) % mc.list.size();
                break;
            }
        }
        MONITORINFO nextMi{};
        nextMi.cbSize = sizeof(nextMi);
        if (!GetMonitorInfoW(mc.list[nextIdx], &nextMi)) return;
        RECT nwa = nextMi.rcWork;
        int nwaW = nwa.right - nwa.left;
        int nwaH = nwa.bottom - nwa.top;
        int visW = std::min(nwaW - 24, std::max(320, targetW - padL - padR));
        int visH = std::min(nwaH - 24, std::max(240, targetH - padT - padB));
        targetW = visW + padL + padR;
        targetH = visH + padT + padB;
        targetX = nwa.left + (nwaW - visW) / 2 - padL;
        targetY = nwa.top + (nwaH - visH) / 2 - padT;
        break;
    }
    }

    SetWindowPos(hwnd, nullptr, targetX, targetY, targetW, targetH, SWP_NOZORDER | SWP_NOACTIVATE);
    BringToFront(hwnd);
}

void WindowTracker::CloseWindow(HWND hwnd) {
    if (hwnd && IsWindow(hwnd)) {
        PostMessageW(hwnd, WM_CLOSE, 0, 0);
    }
}

bool WindowTracker::TerminateWindowProcess(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (!pid || pid == GetCurrentProcessId()) return false;
    HANDLE hProc = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
    if (!hProc) return false;
    BOOL ok = TerminateProcess(hProc, 1);
    CloseHandle(hProc);
    return ok != FALSE;
}

void WindowTracker::LaunchNewInstance(const std::wstring& exePath) {
    if (!exePath.empty()) {
        size_t pos = exePath.find_last_of(L"\\/");
        std::wstring dir = (pos != std::wstring::npos) ? exePath.substr(0, pos) : L"";
        ShellExecuteW(nullptr, L"open", exePath.c_str(), nullptr, dir.empty() ? nullptr : dir.c_str(), SW_SHOWNORMAL);
    }
}

void WindowTracker::RunAsAdmin(const std::wstring& exePath) {
    if (!exePath.empty()) {
        size_t pos = exePath.find_last_of(L"\\/");
        std::wstring dir = (pos != std::wstring::npos) ? exePath.substr(0, pos) : L"";
        ShellExecuteW(nullptr, L"runas", exePath.c_str(), nullptr, dir.empty() ? nullptr : dir.c_str(), SW_SHOWNORMAL);
    }
}

void WindowTracker::OpenFileLocation(const std::wstring& exePath) {
    if (exePath.empty()) return;
    AppCatalog::OpenContainingFolder(exePath);
}

std::wstring WindowTracker::QueryFriendlyAppName(const std::wstring& exePath, const std::wstring& fallbackTitle) {
    if (!exePath.empty()) {
        DWORD dummy = 0;
        DWORD verSize = GetFileVersionInfoSizeW(exePath.c_str(), &dummy);
        if (verSize > 0) {
            std::vector<BYTE> buf(verSize);
            if (GetFileVersionInfoW(exePath.c_str(), 0, verSize, buf.data())) {
                struct LangCodePage { WORD lang; WORD codePage; };
                LangCodePage* trans = nullptr;
                UINT transLen = 0;
                if (VerQueryValueW(buf.data(), L"\\VarFileInfo\\Translation", reinterpret_cast<LPVOID*>(&trans), &transLen) &&
                    trans && transLen >= sizeof(LangCodePage)) {
                    const wchar_t* keys[] = { L"FileDescription", L"ProductName" };
                    for (const wchar_t* key : keys) {
                        wchar_t subBlock[128]{};
                        swprintf_s(subBlock, L"\\StringFileInfo\\%04x%04x\\%s", trans[0].lang, trans[0].codePage, key);
                        wchar_t* val = nullptr;
                        UINT valLen = 0;
                        if (VerQueryValueW(buf.data(), subBlock, reinterpret_cast<LPVOID*>(&val), &valLen) && val && valLen > 1) {
                            std::wstring s(val);
                            while (!s.empty() && (s.back() == L' ' || s.back() == L'\t' || s.back() == L'\r' || s.back() == L'\n')) s.pop_back();
                            if (!s.empty()) return s;
                        }
                    }
                }
            }
        }

        // Clean filename stem fallback (e.g. "firefox.exe" -> "firefox")
        size_t slash = exePath.find_last_of(L"\\/");
        std::wstring name = (slash != std::wstring::npos) ? exePath.substr(slash + 1) : exePath;
        size_t dot = name.find_last_of(L'.');
        if (dot != std::wstring::npos && dot > 0) {
            name = name.substr(0, dot);
        }
        if (!name.empty()) return name;
    }
    return fallbackTitle;
}

void WindowTracker::SetSuppressNativeShellUi(bool suppressStartMenu) {
    suppressStartMenu_ = suppressStartMenu;
}

void WindowTracker::TrySuppressNativeShellWindow(HWND hwnd) {
    if (!suppressStartMenu_ || !hwnd || !IsWindow(hwnd) || !IsWindowVisible(hwnd)) {
        return;
    }

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (!pid || pid == GetCurrentProcessId()) return;

    // Fast class pre-check before opening process handle
    wchar_t cls[128]{};
    GetClassNameW(hwnd, cls, ARRAYSIZE(cls));
    if (wcscmp(cls, L"Windows.UI.Core.CoreWindow") != 0 &&
        wcscmp(cls, L"XamlExplorerHostIslandWindow") != 0) {
        return;
    }

    std::wstring exePath = QueryProcessPath(pid);
    if (exePath.empty()) return;
    size_t slash = exePath.find_last_of(L"\\/");
    const wchar_t* exeName = (slash != std::wstring::npos) ? (exePath.c_str() + slash + 1) : exePath.c_str();

    if (_wcsicmp(exeName, L"StartMenuExperienceHost.exe") == 0) {
        ShowWindowAsync(hwnd, SW_HIDE);
    }
}

void WindowTracker::NotifyChanged() {
    if (onChanged_) onChanged_();
}

} // namespace PaperShell
