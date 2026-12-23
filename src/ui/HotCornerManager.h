#pragma once

#include "core/AppBarManager.h"
#include "core/ShellSettings.h"

#include <windows.h>
#include <functional>

namespace PaperShell {

// Monitors the primary monitor's top-left and top-right corners using a lightweight
// cursor-position polling timer on a hidden message-only window. Unlike tiny topmost
// capture windows, this can never be buried behind TopBar/Shell_TrayWnd/topmost apps
// and never steals clicks at screen corners.
class HotCornerManager {
public:
    HotCornerManager() = default;
    ~HotCornerManager() { Shutdown(); }

    bool Initialize(HINSTANCE hInst, AppBarManager& appBar, const ShellSettings& settings);
    void Shutdown();
    void ApplySettings(const ShellSettings& settings);
    void Reposition();

    std::function<void(HotCornerAction)> onTrigger;

private:
    enum class CornerId : int {
        TopLeft = 0,
        TopRight = 1
    };

    struct CornerState {
        CornerId id = CornerId::TopLeft;
        bool armed = true;
        bool dwelling = false;
        ULONGLONG dwellStartMs = 0;
    };

    static LRESULT CALLBACK PollWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    void PollCorners();
    HotCornerAction GetActionFor(CornerId id) const;

    AppBarManager* appBar_ = nullptr;
    ShellSettings settings_;
    HWND pollHwnd_ = nullptr;
    CornerState corners_[2]{};
    bool classRegistered_ = false;
};

} // namespace PaperShell
