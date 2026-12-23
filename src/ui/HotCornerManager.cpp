#include "ui/HotCornerManager.h"

#include <algorithm>
#include <cmath>

namespace PaperShell {

namespace {

constexpr wchar_t kHotCornerClass[] = L"PaperShellHotCornerPoll";
constexpr UINT_PTR kTimerPoll = 31;
constexpr UINT kPollIntervalMs = 35;
constexpr float kTriggerRadiusDip = 8.0f;
constexpr float kRearmLeaveRadiusDip = 28.0f;

} // namespace

bool HotCornerManager::Initialize(HINSTANCE hInst, AppBarManager& appBar, const ShellSettings& settings) {
    Shutdown();
    appBar_ = &appBar;
    settings_ = settings;

    if (!classRegistered_) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = &HotCornerManager::PollWndProc;
        wc.hInstance = hInst;
        wc.lpszClassName = kHotCornerClass;
        RegisterClassExW(&wc);
        classRegistered_ = true;
    }

    corners_[0] = CornerState{ CornerId::TopLeft, true, false, 0 };
    corners_[1] = CornerState{ CornerId::TopRight, true, false, 0 };

    pollHwnd_ = CreateWindowExW(
        0,
        kHotCornerClass,
        L"PaperShell HotCorner Poll",
        0,
        0, 0, 0, 0,
        HWND_MESSAGE,
        nullptr,
        hInst,
        this
    );
    if (!pollHwnd_) {
        Shutdown();
        return false;
    }

    Reposition();
    return true;
}

void HotCornerManager::Shutdown() {
    if (pollHwnd_) {
        KillTimer(pollHwnd_, kTimerPoll);
        DestroyWindow(pollHwnd_);
        pollHwnd_ = nullptr;
    }
    for (auto& cs : corners_) {
        cs.armed = true;
        cs.dwelling = false;
        cs.dwellStartMs = 0;
    }
    appBar_ = nullptr;
}

void HotCornerManager::ApplySettings(const ShellSettings& settings) {
    settings_ = settings;
    Reposition();
}

void HotCornerManager::Reposition() {
    if (!pollHwnd_) return;
    bool anyEnabled = (settings_.hotCornerTopLeft != HotCornerAction::None) ||
                      (settings_.hotCornerTopRight != HotCornerAction::None);
    if (anyEnabled) {
        SetTimer(pollHwnd_, kTimerPoll, kPollIntervalMs, nullptr);
    } else {
        KillTimer(pollHwnd_, kTimerPoll);
        for (auto& cs : corners_) {
            cs.armed = true;
            cs.dwelling = false;
            cs.dwellStartMs = 0;
        }
    }
}

HotCornerAction HotCornerManager::GetActionFor(CornerId id) const {
    return (id == CornerId::TopLeft) ? settings_.hotCornerTopLeft : settings_.hotCornerTopRight;
}

LRESULT CALLBACK HotCornerManager::PollWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    HotCornerManager* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<HotCornerManager*>(create->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->pollHwnd_ = hwnd;
    } else {
        self = reinterpret_cast<HotCornerManager*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self && msg == WM_TIMER && wParam == kTimerPoll) {
        self->PollCorners();
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void HotCornerManager::PollCorners() {
    POINT cur{};
    if (!GetCursorPos(&cur)) return;

    // Fast path: if cursor didn't move and no corner is actively dwelling, skip all monitor/fullscreen queries
    static POINT sLastCursor{ -99999, -99999 };
    const bool anyDwelling = corners_[0].dwelling || corners_[1].dwelling;
    if (!anyDwelling && cur.x == sLastCursor.x && cur.y == sLastCursor.y) {
        return;
    }
    sLastCursor = cur;

    POINT origin{ 0, 0 };
    HMONITOR mon = MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) return;

    float dpi = static_cast<float>(GetDpiForSystem());
    float scale = dpi / 96.0f;
    float triggerPx = std::max(5.0f, kTriggerRadiusDip * scale);
    float rearmPx = std::max(18.0f, kRearmLeaveRadiusDip * scale);
    float triggerSq = triggerPx * triggerPx;
    float rearmSq = rearmPx * rearmPx;

    const POINT cornerOrigins[2] = {
        POINT{ mi.rcMonitor.left, mi.rcMonitor.top },
        POINT{ mi.rcMonitor.right - 1, mi.rcMonitor.top }
    };

    // Only query IsFullscreenAppActive() lazily when cursor is actually inside a hot corner!
    bool fsChecked = false;
    bool blockedByFs = false;
    ULONGLONG now = 0;
    ULONGLONG delayMs = static_cast<ULONGLONG>(std::max(0, settings_.hotCornerDelayMs));

    for (int i = 0; i < 2; ++i) {
        auto& cs = corners_[i];
        HotCornerAction action = GetActionFor(cs.id);
        if (action == HotCornerAction::None) {
            cs.armed = true;
            cs.dwelling = false;
            continue;
        }

        float dx = static_cast<float>(cur.x - cornerOrigins[i].x);
        float dy = static_cast<float>(cur.y - cornerOrigins[i].y);
        float distSq = dx * dx + dy * dy;

        if (!cs.armed) {
            if (distSq > rearmSq) {
                cs.armed = true;
                cs.dwelling = false;
            }
            continue;
        }

        if (distSq <= triggerSq) {
            if (!fsChecked) {
                fsChecked = true;
                blockedByFs = (settings_.dockAvoidFullscreen && appBar_ && appBar_->IsFullscreenAppActive());
            }
            if (blockedByFs) {
                cs.dwelling = false;
                continue;
            }
            if (now == 0) now = GetTickCount64();
            if (!cs.dwelling) {
                cs.dwelling = true;
                cs.dwellStartMs = now;
            }
            if (now - cs.dwellStartMs >= delayMs) {
                cs.armed = false;
                cs.dwelling = false;
                if (onTrigger) {
                    onTrigger(action);
                }
            }
        } else {
            cs.dwelling = false;
        }
    }
}

} // namespace PaperShell
