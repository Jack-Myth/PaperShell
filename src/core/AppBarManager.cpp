#include "core/AppBarManager.h"

#include <shellapi.h>

namespace PaperShell {

namespace {

RECT GetPrimaryMonitorRect() {
    POINT pt{ 0, 0 };
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(mon, &mi)) {
        return mi.rcMonitor;
    }
    return RECT{ 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
}

} // namespace

bool AppBarManager::RegisterTopBar(HWND hwnd, int pixelHeight, bool hardShellMode) {
    Unregister();

    hwnd_ = hwnd;
    pixelHeight_ = pixelHeight;
    hardMode_ = hardShellMode;

    RECT monRect = GetPrimaryMonitorRect();
    assignedRect_ = RECT{ monRect.left, monRect.top, monRect.right, monRect.top + pixelHeight };

    if (!hardMode_) {
        APPBARDATA abd{};
        abd.cbSize = sizeof(abd);
        abd.hWnd = hwnd_;
        abd.uCallbackMessage = WM_PAPERSHELL_APPBAR;
        if (SHAppBarMessage(ABM_NEW, &abd)) {
            registered_ = true;
            UpdateTopBar(pixelHeight_);
            return true;
        }
        // If SHAppBarMessage failed (Explorer wasn't running), fall back to direct work area
        hardMode_ = true;
    }

    ApplyWorkAreaHardMode(pixelHeight_);
    registered_ = true;
    return true;
}

void AppBarManager::UpdateTopBar(int pixelHeight) {
    if (!registered_ || !hwnd_) return;
    pixelHeight_ = pixelHeight;

    RECT monRect = GetPrimaryMonitorRect();

    if (!hardMode_) {
        APPBARDATA abd{};
        abd.cbSize = sizeof(abd);
        abd.hWnd = hwnd_;
        abd.uEdge = ABE_TOP;
        abd.rc = RECT{ monRect.left, monRect.top, monRect.right, monRect.top + pixelHeight_ };

        SHAppBarMessage(ABM_QUERYPOS, &abd);
        abd.rc.bottom = abd.rc.top + pixelHeight_;
        SHAppBarMessage(ABM_SETPOS, &abd);
        assignedRect_ = abd.rc;
    } else {
        ApplyWorkAreaHardMode(pixelHeight_);
    }

    SetWindowPos(
        hwnd_,
        HWND_TOPMOST,
        assignedRect_.left,
        assignedRect_.top,
        assignedRect_.right - assignedRect_.left,
        assignedRect_.bottom - assignedRect_.top,
        SWP_NOACTIVATE
    );

    if (onPositionChanged_) {
        onPositionChanged_(assignedRect_);
    }
}

void AppBarManager::Unregister() {
    if (!registered_) return;

    if (!hardMode_ && hwnd_) {
        APPBARDATA abd{};
        abd.cbSize = sizeof(abd);
        abd.hWnd = hwnd_;
        SHAppBarMessage(ABM_REMOVE, &abd);
    } else {
        RestoreWorkAreaHardMode();
    }

    registered_ = false;
    hwnd_ = nullptr;
}

void AppBarManager::HandleAppBarNotification(WPARAM wParam, LPARAM lParam) {
    switch (wParam) {
    case ABN_POSCHANGED:
        UpdateTopBar(pixelHeight_);
        break;
    case ABN_FULLSCREENAPP:
        abnFullscreen_ = (lParam != 0);
        if (onFullscreenChanged_) {
            onFullscreenChanged_(abnFullscreen_);
        }
        break;
    default:
        break;
    }
}

bool AppBarManager::IsFullscreenAppActive(HWND excludeHwnd1, HWND excludeHwnd2) const {
    if (abnFullscreen_) return true;

    HWND fg = GetForegroundWindow();
    if (!fg || fg == hwnd_ || fg == excludeHwnd1 || fg == excludeHwnd2) return false;
    if (!IsWindowVisible(fg) || IsIconic(fg)) return false;

    wchar_t cls[64]{};
    GetClassNameW(fg, cls, ARRAYSIZE(cls));
    if (wcscmp(cls, L"Progman") == 0 || wcscmp(cls, L"WorkerW") == 0 ||
        wcscmp(cls, L"PaperShellDesktop") == 0 || wcscmp(cls, L"PaperShellStart") == 0 ||
        wcscmp(cls, L"PaperShellTaskView") == 0 || wcscmp(cls, L"PaperShellClipboardHistory") == 0) {
        return false;
    }

    HMONITOR fgMon = MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST);
    POINT pt{ 0, 0 };
    HMONITOR priMon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
    if (fgMon != priMon) return false;

    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(priMon, &mi)) return false;

    RECT wr{};
    if (!GetWindowRect(fg, &wr)) return false;

    return wr.left <= mi.rcMonitor.left &&
           wr.top <= mi.rcMonitor.top &&
           wr.right >= mi.rcMonitor.right &&
           wr.bottom >= mi.rcMonitor.bottom;
}

void AppBarManager::ApplyWorkAreaHardMode(int pixelHeight) {
    RECT monRect = GetPrimaryMonitorRect();
    if (!hasSavedWorkArea_) {
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &savedWorkArea_, 0);
        hasSavedWorkArea_ = true;
    }

    assignedRect_ = RECT{ monRect.left, monRect.top, monRect.right, monRect.top + pixelHeight };
    RECT newWorkArea{ monRect.left, monRect.top + pixelHeight, monRect.right, monRect.bottom };
    SystemParametersInfoW(SPI_SETWORKAREA, 0, &newWorkArea, SPIF_SENDCHANGE);
}

void AppBarManager::RestoreWorkAreaHardMode() {
    if (!hasSavedWorkArea_) return;
    RECT monRect = GetPrimaryMonitorRect();
    SystemParametersInfoW(SPI_SETWORKAREA, 0, &monRect, SPIF_SENDCHANGE);
    hasSavedWorkArea_ = false;
}

} // namespace PaperShell
