#include "core/ShellApp.h"

#include <dwmapi.h>
#include <knownfolders.h>
#include <shellapi.h>
#include <shlobj.h>
#include <tlhelp32.h>

#include <string>
#include <vector>

namespace PaperShell {

namespace {

constexpr wchar_t kControlClass[] = L"PaperShellControl";
constexpr UINT WM_PAPERSHELL_CATALOG_READY = WM_APP + 301;
constexpr UINT_PTR kTimerTrayRebroadcast = 77;
constexpr UINT_PTR kTimerHardStartup     = 78;

// Track hidden explorer taskbars globally so emergency/atexit restore is always reliable
std::vector<HWND> gHiddenExplorerBars;

bool IsProcessRunningByName(const wchar_t* exeName) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    bool found = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, exeName) == 0) {
                found = true;
                break;
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

bool IsExplorerRunning() {
    return IsProcessRunningByName(L"explorer.exe");
}

bool LaunchSystemHelperIfNotRunning(const wchar_t* exeName, const wchar_t* system32RelPath) {
    if (IsProcessRunningByName(exeName)) return true;

    wchar_t sysDir[MAX_PATH]{};
    if (GetSystemDirectoryW(sysDir, ARRAYSIZE(sysDir)) == 0) return false;

    std::wstring fullPath = std::wstring(sysDir) + L"\\" + system32RelPath;
    if (GetFileAttributesW(fullPath.c_str()) == INVALID_FILE_ATTRIBUTES) return false;

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    std::wstring cmdLine = L"\"" + fullPath + L"\"";
    if (CreateProcessW(
            fullPath.c_str(),
            cmdLine.data(),
            nullptr,
            nullptr,
            FALSE,
            0,
            nullptr,
            sysDir,
            &si,
            &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return true;
    }
    return false;
}

void EnsureMinimizedWindowsHidden() {
    MINIMIZEDMETRICS mm{};
    mm.cbSize = sizeof(mm);
    if (SystemParametersInfoW(SPI_GETMINIMIZEDMETRICS, sizeof(mm), &mm, 0)) {
        if ((mm.iArrange & ARW_HIDE) == 0) {
            mm.iArrange = ARW_BOTTOMLEFT | ARW_HIDE;
            SystemParametersInfoW(SPI_SETMINIMIZEDMETRICS, sizeof(mm), &mm, SPIF_SENDCHANGE);
        }
    }
}

bool IsStartupItemDisabledByApproved(HKEY root, const wchar_t* approvedSubKey, const std::wstring& valueName) {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(root, approvedSubKey, 0, KEY_READ, &hKey) != ERROR_SUCCESS) {
        return false;
    }
    BYTE data[16]{};
    DWORD size = sizeof(data);
    DWORD type = 0;
    bool disabled = false;
    if (RegQueryValueExW(hKey, valueName.c_str(), nullptr, &type, data, &size) == ERROR_SUCCESS &&
        type == REG_BINARY && size >= 1) {
        // Windows StartupApproved: even first byte (0x02/0x06) = enabled, odd (0x03/0x07) = disabled
        disabled = ((data[0] & 1) != 0);
    }
    RegCloseKey(hKey);
    return disabled;
}

void LaunchCommandLineString(const std::wstring& rawCmd) {
    std::wstring cmd = rawCmd;
    while (!cmd.empty() && (cmd.front() == L' ' || cmd.front() == L'\t')) cmd.erase(cmd.begin());
    if (cmd.empty()) return;

    // Expand environment variables like %LOCALAPPDATA%
    wchar_t expanded[2048]{};
    if (ExpandEnvironmentStringsW(cmd.c_str(), expanded, ARRAYSIZE(expanded)) > 0) {
        cmd = expanded;
    }

    std::wstring file;
    std::wstring params;
    if (cmd.front() == L'"') {
        size_t closeQ = cmd.find(L'"', 1);
        if (closeQ != std::wstring::npos) {
            file = cmd.substr(1, closeQ - 1);
            if (closeQ + 1 < cmd.size()) {
                params = cmd.substr(closeQ + 1);
                while (!params.empty() && params.front() == L' ') params.erase(params.begin());
            }
        } else {
            file = cmd.substr(1);
        }
    } else {
        // Try splitting at first space if unquoted file exists, else keep whole string
        size_t sp = cmd.find(L' ');
        if (sp != std::wstring::npos) {
            std::wstring candidate = cmd.substr(0, sp);
            if (GetFileAttributesW(candidate.c_str()) != INVALID_FILE_ATTRIBUTES) {
                file = candidate;
                params = cmd.substr(sp + 1);
            } else {
                file = cmd;
            }
        } else {
            file = cmd;
        }
    }

    if (file.empty()) return;
    // Never launch another PaperShell instance from Run key
    if (file.find(L"PaperShell") != std::wstring::npos) return;

    // Skip if the executable is already running (prevents double-launch dialogs like ProxyBridge)
    size_t slash = file.find_last_of(L"\\/");
    std::wstring exeName = (slash != std::wstring::npos) ? file.substr(slash + 1) : file;
    if (!exeName.empty() && IsProcessRunningByName(exeName.c_str())) return;

    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.lpVerb = L"open";
    sei.lpFile = file.c_str();
    sei.lpParameters = params.empty() ? nullptr : params.c_str();
    sei.nShow = SW_SHOWNORMAL;
    sei.fMask = SEE_MASK_FLAG_NO_UI;
    ShellExecuteExW(&sei);
}

void RunStartupRegistryKey(HKEY root, const wchar_t* runSubKey, const wchar_t* approvedSubKey) {
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(root, runSubKey, 0, KEY_READ, &hKey) != ERROR_SUCCESS) return;

    wchar_t nameBuf[256]{};
    wchar_t valBuf[2048]{};
    for (DWORD idx = 0; ; ++idx) {
        DWORD nameLen = ARRAYSIZE(nameBuf);
        DWORD valBytes = sizeof(valBuf);
        DWORD type = 0;
        LONG rc = RegEnumValueW(hKey, idx, nameBuf, &nameLen, nullptr, &type, reinterpret_cast<LPBYTE>(valBuf), &valBytes);
        if (rc == ERROR_NO_MORE_ITEMS) break;
        if (rc != ERROR_SUCCESS) continue;
        if (type != REG_SZ && type != REG_EXPAND_SZ) continue;

        std::wstring valName(nameBuf, nameLen);
        if (IsStartupItemDisabledByApproved(root, approvedSubKey, valName)) continue;

        valBuf[ARRAYSIZE(valBuf) - 1] = L'\0';
        LaunchCommandLineString(valBuf);
    }
    RegCloseKey(hKey);
}

void RunStartupFolder(REFKNOWNFOLDERID folderId, HKEY approvedRoot) {
    PWSTR folderPath = nullptr;
    if (FAILED(SHGetKnownFolderPath(folderId, 0, nullptr, &folderPath)) || !folderPath) return;

    std::wstring dir(folderPath);
    CoTaskMemFree(folderPath);

    std::wstring pattern = dir + L"\\*";
    WIN32_FIND_DATAW fd{};
    HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) return;

    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        std::wstring fname(fd.cFileName);
        if (_wcsicmp(fname.c_str(), L"desktop.ini") == 0) continue;
        if (IsStartupItemDisabledByApproved(approvedRoot, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\StartupFolder", fname)) {
            continue;
        }
        if (fname.find(L"PaperShell") != std::wstring::npos) continue;
        std::wstring full = dir + L"\\" + fname;
        SHELLEXECUTEINFOW sei{};
        sei.cbSize = sizeof(sei);
        sei.lpVerb = L"open";
        sei.lpFile = full.c_str();
        sei.nShow = SW_SHOWNORMAL;
        sei.fMask = SEE_MASK_FLAG_NO_UI;
        ShellExecuteExW(&sei);
    } while (FindNextFileW(hFind, &fd));

    FindClose(hFind);
}

void SignalShellDesktopSwitchEvent() {
    HANDLE hSwitch = OpenEventW(EVENT_MODIFY_STATE, FALSE, L"ShellDesktopSwitchEvent");
    if (hSwitch) {
        SetEvent(hSwitch);
        CloseHandle(hSwitch);
    }
}

void SignalDesktopReadyEvent() {
    HANDLE hReady = CreateEventW(nullptr, TRUE, FALSE, L"Local\\PaperShell_DesktopReady");
    if (hReady) {
        SetEvent(hReady);
        CloseHandle(hReady);
    }
}

} // namespace

void ShellApp::RestoreExplorerTaskbars() {
    bool restoredAny = false;
    for (HWND h : gHiddenExplorerBars) {
        if (h && IsWindow(h)) {
            SetWindowPos(h, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            ShowWindow(h, SW_SHOW);
            restoredAny = true;
        }
    }
    gHiddenExplorerBars.clear();

    if (HWND mainBar = FindWindowW(L"Shell_TrayWnd", nullptr)) {
        DWORD pid = 0;
        GetWindowThreadProcessId(mainBar, &pid);
        if (pid != GetCurrentProcessId()) {
            SetWindowPos(mainBar, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            ShowWindow(mainBar, SW_SHOW);
            restoredAny = true;
        }
    }

    if (restoredAny) {
        UINT wmTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
        if (wmTaskbarCreated) {
            SendNotifyMessageW(HWND_BROADCAST, wmTaskbarCreated, 0, 0);
        }
    }
}

void ShellApp::HideExplorerTaskbars() {
    gHiddenExplorerBars.clear();

    auto hideClass = [&](const wchar_t* cls) {
        HWND h = nullptr;
        while ((h = FindWindowExW(nullptr, h, cls, nullptr)) != nullptr) {
            DWORD pid = 0;
            GetWindowThreadProcessId(h, &pid);
            if (pid != GetCurrentProcessId()) {
                // Demote Explorer's Shell_TrayWnd out of TOPMOST so PaperShell's Shell_TrayWnd
                // sits above it in Z-order and receives Shell_NotifyIconW messages cleanly!
                SetWindowPos(h, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
                ShowWindow(h, SW_HIDE);
                gHiddenExplorerBars.push_back(h);
            }
        }
    };

    hideClass(L"Shell_TrayWnd");
    hideClass(L"Shell_SecondaryTrayWnd");
    explorerHidden_ = !gHiddenExplorerBars.empty();
}

bool ShellApp::Initialize(HINSTANCE hInst, RunMode requestedMode) {
    hInst_ = hInst;
    settings_.Load();
    AppCatalog::SetFileManagerOverride(settings_.fileManagerAppPath);

    // Detect whether Windows Explorer's taskbar is already running
    HWND existingTray = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (requestedMode == RunMode::HardShell) {
        hardShellMode_ = true;
    } else if (requestedMode == RunMode::DevSoft) {
        hardShellMode_ = false;
    } else {
        hardShellMode_ = (existingTray == nullptr);
    }

    // Guarantee logon can never hang on the Welcome screen if Initialize() returns false early
    struct LogonEventFailsafe {
        bool& hardShell;
        bool committed = false;
        ~LogonEventFailsafe() {
            if (!committed) {
                if (hardShell) {
                    SignalShellDesktopSwitchEvent();
                }
                SignalDesktopReadyEvent();
            }
        }
    } logonFailsafe{ hardShellMode_ };

    // Create hidden control window for global messages (ShellHook, Hotkeys, Catalog Ready)
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &ShellApp::ControlWndProc;
    wc.hInstance = hInst_;
    wc.lpszClassName = kControlClass;
    RegisterClassExW(&wc);

    controlHwnd_ = CreateWindowExW(
        0, kControlClass, L"PaperShell Control", WS_OVERLAPPED,
        0, 0, 0, 0, nullptr, nullptr, hInst_, this
    );
    if (!controlHwnd_) return false;

    wmShellHook_ = RegisterWindowMessageW(L"SHELLHOOK");

    if (!d2d_.Initialize()) {
        return false;
    }

    // If running in DevSoft mode alongside Explorer, hide Explorer's taskbar safely
    if (!hardShellMode_) {
        HideExplorerTaskbars();
    } else {
        // Hard Shell Mode: paint user wallpaper + desktop icons on bottom-most desktop host
        // and initialize core Windows Shell interfaces (ARW_HIDE, ShellAppRuntime/IME)
        desktopHost_.Initialize(hInst_, d2d_, settings_);
        InitializeHardShellEnvironment();
    }

    // Initialize System Status service (Core Audio, Network, IME, Battery)
    systemStatus_.Initialize();

    // Initialize System Tray service in BOTH DevSoft coexistence mode and HardShell mode!
    // (In DevSoft mode, Explorer's Shell_TrayWnd was demoted & hidden above; on exit we destroy ours and rebroadcast TaskbarCreated.)
    trayService_.Initialize(hInst_, d2d_.GetWICFactory(), true);
    trayService_.SetOnChanged([this]() {
        topBar_.RefreshTrayIcons();
    });

    // Initialize Window Tracker
    windowTracker_.Initialize(controlHwnd_, d2d_.GetWICFactory());
    windowTracker_.SetSuppressNativeShellUi(hardShellMode_);
    windowTracker_.SetOnChanged([this]() {
        topBar_.UpdateFullscreenVisibility();
        dock_.RefreshItems();
        taskView_.OnWindowsChanged();
    });
    windowTracker_.SetOnGeometryChanged([this]() {
        topBar_.UpdateFullscreenVisibility();
        dock_.OnWindowGeometryChanged();
    });
    appBar_.SetOnFullscreenChanged([this](bool) {
        topBar_.UpdateFullscreenVisibility();
    });

    // Initialize Top Status Bar (Left: Start | Center: Clock | Right: Tray + System Status)
    if (!topBar_.Initialize(hInst_, d2d_, appBar_, trayService_, systemStatus_, settings_, hardShellMode_)) {
        return false;
    }

    // Initialize Bottom Auto-Hide Cardstock Dock
    if (!dock_.Initialize(hInst_, d2d_, appBar_, windowTracker_, appCatalog_, settings_)) {
        return false;
    }

    // Initialize Win8-style Full-Screen Paper Start Screen
    if (!startScreen_.Initialize(hInst_, d2d_, appCatalog_, settings_)) {
        return false;
    }

    // Initialize Full-Screen Task View (live DWM window tiling)
    if (!taskView_.Initialize(hInst_, d2d_, windowTracker_, settings_)) {
        return false;
    }

    // Initialize In-Memory Win+V Clipboard History Popup
    clipboardHistory_.Initialize(hInst_, d2d_, settings_);

    // Initialize Top-Left / Top-Right Hot Corners AFTER TopBar so they sit above TopBar in Z-order
    hotCorners_.Initialize(hInst_, appBar_, settings_);
    hotCorners_.onTrigger = [this](HotCornerAction action) {
        ExecuteHotCornerAction(action);
    };

    settingsWindow_.onSettingsChanged = [this](const ShellSettings& updated, bool rebuildTextures) {
        ApplyAllSettings(updated, rebuildTextures);
    };
    settingsWindow_.onEnterEditMode = [this]() {
        dock_.ForceHide();
        startScreen_.OpenInEditMode();
    };
    noteEditor_.onPinChanged = [this](const PinnedStickyItem& updated) {
        startScreen_.ApplyUpdatedPin(updated);
    };

    auto openSettings = [this]() {
        settingsWindow_.Show(hInst_, settings_);
    };

    // Wire callbacks cleanly
    desktopHost_.onOpenStart = [this]() {
        taskView_.Close();
        dock_.ForceHide();
        startScreen_.Toggle();
    };
    desktopHost_.onOpenFileExplorer = []() {
        AppCatalog::LaunchFileExplorer();
    };
    desktopHost_.onOpenSettings = openSettings;
    if (!hardShellMode_) {
        desktopHost_.onExitShell = [this]() {
            PostQuitMessage(0);
        };
    }

    topBar_.onToggleStart = [this]() {
        taskView_.Close();
        dock_.ForceHide();
        startScreen_.Toggle();
    };
    topBar_.onOpenFileExplorer = []() {
        AppCatalog::LaunchFileExplorer();
    };
    topBar_.onOpenSettings = openSettings;
    topBar_.onRefreshApps = [this]() {
        appCatalog_.StartAsyncScan(controlHwnd_, WM_PAPERSHELL_CATALOG_READY);
    };
    topBar_.onToggleDockAutoHide = [this]() {
        // Cycle: AlwaysVisible -> AutoHide -> SmartHide -> AlwaysVisible
        int next = (static_cast<int>(settings_.dockDisplayMode) + 1) % 3;
        settings_.dockDisplayMode = static_cast<DockDisplayMode>(next);
        settings_.dockAutoHide = (settings_.dockDisplayMode != DockDisplayMode::AlwaysVisible);
        settings_.Save();
        dock_.SetDisplayMode(settings_.dockDisplayMode);
    };
    topBar_.isDockAutoHideEnabled = [this]() {
        return dock_.GetDisplayMode() != DockDisplayMode::AlwaysVisible;
    };
    if (!hardShellMode_) {
        topBar_.onExitShell = [this]() {
            PostQuitMessage(0);
        };
    }

    dock_.onOpenSettings = openSettings;

    startScreen_.onVisibilityChanged = [this](bool visible) {
        startScreenVisible_ = visible;
        if (visible) {
            taskView_.Close();
        }
        topBar_.SetStartMenuOpen(visible);
        dock_.SetStartScreenVisible(visible || taskViewVisible_);
    };
    taskView_.onVisibilityChanged = [this](bool visible) {
        taskViewVisible_ = visible;
        if (visible) {
            startScreen_.Close();
        }
        dock_.SetStartScreenVisible(visible || startScreenVisible_);
    };
    startScreen_.onOpenFileExplorer = []() {
        AppCatalog::LaunchFileExplorer();
    };
    startScreen_.onOpenSettings = openSettings;
    startScreen_.onOpenNoteEditor = [this](const PinnedStickyItem& pin, const std::wstring& appName) {
        noteEditor_.Show(hInst_, pin, appName);
    };
    startScreen_.shouldKeepOpenOnActivate = [this](HWND activated) -> bool {
        if (noteEditor_.IsBrowsingFile()) return true;
        HWND ne = noteEditor_.GetHwnd();
        HWND sw = settingsWindow_.GetHwnd();
        if (activated) {
            if (ne && (activated == ne || GetWindow(activated, GW_OWNER) == ne || IsChild(ne, activated))) return true;
            if (sw && (activated == sw || GetWindow(activated, GW_OWNER) == sw || IsChild(sw, activated))) return true;
        }
        return false;
    };
    if (!hardShellMode_) {
        startScreen_.onExitShell = [this]() {
            PostQuitMessage(0);
        };
    }

    // Start async scan of all Win32 & UWP apps via SHELL:AppsFolder
    appCatalog_.StartAsyncScan(controlHwnd_, WM_PAPERSHELL_CATALOG_READY);

    // Install low-level keyboard hook for solo Win key, Win+Tab Task View, & Ctrl+Alt+Shift+E emergency exit
    hotkeyManager_.Initialize(controlHwnd_);

    // Follow-up TaskbarCreated broadcast after TopBar is ready so late-responding tray apps register
    SetTimer(controlHwnd_, kTimerTrayRebroadcast, 650, nullptr);
    if (hardShellMode_) {
        SetTimer(controlHwnd_, kTimerHardStartup, 1400, nullptr);
    }

    // Flush DWM so DesktopHost (wallpaper), TopBar, and Dock first frames are already composited
    // behind the Welcome screen before ShellAppRuntime.exe starts or we switch desktops.
    DwmFlush();
    if (hardShellMode_) {
        LaunchHardShellSystemHelpers();
        // Wait briefly for ShellAppRuntime.exe to finish SetShellWindow(Progman) and push
        // its blank Progman underneath PaperShellDesktop while still behind the Welcome screen.
        const ULONGLONG deadline = GetTickCount64() + 600;
        while (GetShellWindow() == nullptr && GetTickCount64() < deadline) {
            Sleep(25);
        }
        DwmFlush();
        SignalShellDesktopSwitchEvent();
    }
    SignalDesktopReadyEvent();
    logonFailsafe.committed = true;

    return true;
}

void ShellApp::InitializeHardShellEnvironment() {
    // 1. Hide minimized windows off-screen instead of shrinking them into Win3.1 bottom-left titlebar boxes!
    savedMinimizedMetrics_.cbSize = sizeof(savedMinimizedMetrics_);
    if (SystemParametersInfoW(SPI_GETMINIMIZEDMETRICS, sizeof(savedMinimizedMetrics_), &savedMinimizedMetrics_, 0)) {
        hasSavedMinimizedMetrics_ = true;
    }
    EnsureMinimizedWindowsHidden();
}

void ShellApp::LaunchHardShellSystemHelpers() {
    // 2. Launch Windows 10/11 official custom-shell Immersive/UWP runtime (ShellAppRuntime.exe)
    // and ensure Text Services Framework (ctfmon.exe) is active.
    // CRITICAL: Do NOT call SetShellWindow() or SetTaskmanWindow() before ShellAppRuntime.exe starts!
    // ShellAppRuntime.exe inspects GetShellWindow()/GetTaskmanWindow() on startup and exits with code 2
    // if either is already occupied; when left clear, ShellAppRuntime.exe itself registers shell handles,
    // signals ShellReadyEvent, enables UWP apps (Settings/Store), and spawns TextInputHost.exe (modern IME candidate UI)!
    LaunchSystemHelperIfNotRunning(L"ctfmon.exe", L"ctfmon.exe");
    LaunchSystemHelperIfNotRunning(L"ShellAppRuntime.exe", L"ShellAppRuntime.exe");
}

void ShellApp::CleanupHardShellEnvironment() {
    // Intentionally keep ARW_HIDE and ShellAppRuntime intact when transitioning to Explorer
}

void ShellApp::LaunchStartupAppsOnce(bool includeRegistryRun) {
    // Only run startup items once per logon session (guard with a session-local kernel event)
    HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, L"Local\\PaperShell_HardShell_StartupDispatched");
    if (!ev) return;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(ev);
        return;
    }
    static HANDLE sSessionGuard = nullptr;
    sSessionGuard = ev;

    // Registry Run keys are normally dispatched by ShellAppRuntime.exe; only fall back if it isn't running.
    if (includeRegistryRun) {
        RunStartupRegistryKey(
            HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run"
        );
        RunStartupRegistryKey(
            HKEY_LOCAL_MACHINE,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run"
        );
    }

    // ShellAppRuntime.exe does NOT dispatch the Start Menu Startup folders (User / Common),
    // so PaperShell always dispatches them once per logon session!
    RunStartupFolder(FOLDERID_Startup, HKEY_CURRENT_USER);
    RunStartupFolder(FOLDERID_CommonStartup, HKEY_LOCAL_MACHINE);
}

bool ShellApp::HasActiveAnimation() const {
    return dock_.IsAnimating() || startScreen_.IsAnimating() || taskView_.IsAnimating();
}

int ShellApp::RunMessageLoop() {
    MSG msg{};
    for (;;) {
        // When no animation is active, block in GetMessageW for 0% idle CPU usage
        if (!HasActiveAnimation()) {
            BOOL ret = GetMessageW(&msg, nullptr, 0, 0);
            if (ret <= 0) {
                return (ret == 0) ? static_cast<int>(msg.wParam) : 0;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            continue;
        }

        // Drain all pending input/window messages before stepping the next VSync frame
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                return static_cast<int>(msg.wParam);
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        if (!HasActiveAnimation()) {
            continue;
        }

        const double nowMs = D2DContext::NowMs();
        if (dock_.IsAnimating()) {
            dock_.StepAnimationFrame(nowMs);
        }
        if (startScreen_.IsAnimating()) {
            startScreen_.StepAnimationFrame(nowMs);
        }
        if (taskView_.IsAnimating()) {
            taskView_.StepAnimationFrame(nowMs);
        }

        // Single DwmFlush() per frame locks all active animations to native monitor VSync
        // (60 / 120 / 144 / 165 / 240 Hz) without double-VSync stalling across windows.
        if (HasActiveAnimation()) {
            if (FAILED(DwmFlush())) {
                Sleep(8);
            }
        }
    }
}

void ShellApp::ApplyAllSettings(const ShellSettings& updated, bool rebuildTextures) {
    settings_ = updated;
    AppCatalog::SetFileManagerOverride(settings_.fileManagerAppPath);
    windowTracker_.SetSuppressNativeShellUi(hardShellMode_);
    desktopHost_.ApplySettings(settings_);
    topBar_.ApplySettings(settings_, rebuildTextures);
    dock_.ApplySettings(settings_, rebuildTextures);
    hotCorners_.ApplySettings(settings_);
    taskView_.ApplySettings(settings_, rebuildTextures);
    clipboardHistory_.ApplySettings(settings_, rebuildTextures);
    startScreen_.ApplySettings(settings_, rebuildTextures);
}

void ShellApp::ToggleDesktopWindows() {
    bool hasRestored = false;
    for (const auto& w : windowTracker_.GetWindows()) {
        if (w.hwnd && IsWindow(w.hwnd) && !IsIconic(w.hwnd)) {
            hasRestored = true;
            break;
        }
    }
    if (hasRestored) {
        for (const auto& w : windowTracker_.GetWindows()) {
            if (w.hwnd && IsWindow(w.hwnd) && !IsIconic(w.hwnd)) {
                WindowTracker::MinimizeWindow(w.hwnd);
            }
        }
    } else {
        for (const auto& w : windowTracker_.GetWindows()) {
            if (w.hwnd && IsWindow(w.hwnd) && IsIconic(w.hwnd)) {
                ShowWindowAsync(w.hwnd, SW_RESTORE);
            }
        }
    }
}

void ShellApp::ExecuteHotCornerAction(HotCornerAction action) {
    switch (action) {
    case HotCornerAction::StartScreen:
        taskView_.Close();
        dock_.ForceHide();
        startScreen_.Toggle();
        break;
    case HotCornerAction::TaskView:
        startScreen_.Close();
        dock_.ForceHide();
        taskView_.Toggle();
        break;
    case HotCornerAction::ShowDesktop:
        startScreen_.Close();
        taskView_.Close();
        ToggleDesktopWindows();
        break;
    case HotCornerAction::None:
    default:
        break;
    }
}

void ShellApp::Shutdown() {
    if (shutdownDone_) return;
    shutdownDone_ = true;
    SignalShellDesktopSwitchEvent();
    SignalDesktopReadyEvent();

    hotkeyManager_.Shutdown();
    appCatalog_.Shutdown();
    hotCorners_.Shutdown();
    clipboardHistory_.Shutdown();
    taskView_.Shutdown();
    noteEditor_.Shutdown();
    settingsWindow_.Shutdown();
    startScreen_.Shutdown();
    dock_.Shutdown();
    topBar_.Shutdown();
    windowTracker_.Shutdown();
    trayService_.Shutdown();
    systemStatus_.Shutdown();
    CleanupHardShellEnvironment();
    desktopHost_.Shutdown();
    appBar_.Unregister();
    d2d_.Shutdown();

    if (controlHwnd_) {
        DestroyWindow(controlHwnd_);
        controlHwnd_ = nullptr;
    }

    if (explorerHidden_) {
        RestoreExplorerTaskbars();
        explorerHidden_ = false;
    } else if (hardShellMode_ && !endingSession_ && !IsExplorerRunning()) {
        // Safety escape hatch in HardShell mode: if user exits PaperShell voluntarily, launch Explorer so desktop is never left empty!
        ShellExecuteW(nullptr, L"open", L"explorer.exe", nullptr, nullptr, SW_SHOWNORMAL);
    }
}

LRESULT CALLBACK ShellApp::ControlWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    ShellApp* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<ShellApp*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->controlHwnd_ = hwnd;
    } else {
        self = reinterpret_cast<ShellApp*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self) return self->HandleControlMessage(msg, wParam, lParam);
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT ShellApp::HandleControlMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    if (wmShellHook_ != 0 && msg == wmShellHook_) {
        windowTracker_.HandleShellHookMessage(wParam, lParam);
        return 0;
    }

    switch (msg) {
    case WM_TIMER:
        if (wParam == kTimerTrayRebroadcast) {
            KillTimer(controlHwnd_, kTimerTrayRebroadcast);
            trayService_.RequestRebroadcast();
            return 0;
        }
        if (wParam == kTimerHardStartup) {
            KillTimer(controlHwnd_, kTimerHardStartup);
            // Retry ShellAppRuntime/ctfmon if logon was still settling, re-assert ARW_HIDE & tray Z-order
            LaunchSystemHelperIfNotRunning(L"ctfmon.exe", L"ctfmon.exe");
            bool shellAppRuntimeRunning = LaunchSystemHelperIfNotRunning(L"ShellAppRuntime.exe", L"ShellAppRuntime.exe");
            EnsureMinimizedWindowsHidden();
            trayService_.RequestRebroadcast();
            // ShellAppRuntime.exe dispatches HKLM/HKCU\Run, but NOT the Startup folders (User/Common).
            // Always dispatch Startup folders once per logon session, and only fall back to Registry Run
            // when ShellAppRuntime.exe is unavailable.
            LaunchStartupAppsOnce(!shellAppRuntimeRunning);
            return 0;
        }
        break;

    case WM_PAPERSHELL_TOGGLE_START:
        taskView_.Close();
        dock_.ForceHide();
        startScreen_.Toggle();
        return 0;

    case WM_PAPERSHELL_TOGGLE_TASKVIEW:
        clipboardHistory_.Close();
        startScreen_.Close();
        dock_.ForceHide();
        taskView_.Toggle();
        return 0;

    case WM_PAPERSHELL_TOGGLE_CLIPBOARD:
        startScreen_.Close();
        taskView_.Close();
        clipboardHistory_.Toggle();
        return 0;

    case WM_PAPERSHELL_EMERGENCY_EXIT:
        PostQuitMessage(0);
        return 0;

    case WM_PAPERSHELL_CATALOG_READY:
        startScreen_.OnCatalogUpdated();
        dock_.RefreshItems();
        return 0;

    case WM_QUERYENDSESSION:
        return TRUE;

    case WM_ENDSESSION:
        if (wParam) {
            endingSession_ = true;
            Shutdown();
        }
        return 0;

    default:
        break;
    }
    return DefWindowProcW(controlHwnd_, msg, wParam, lParam);
}

} // namespace PaperShell
