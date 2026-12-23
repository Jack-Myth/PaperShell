#pragma once

#include <windows.h>

namespace PaperShell {

inline constexpr UINT WM_PAPERSHELL_TOGGLE_START = WM_APP + 201;
inline constexpr UINT WM_PAPERSHELL_EMERGENCY_EXIT = WM_APP + 202;

// Low-level keyboard hook that:
// 1. Intercepts a clean solo Win key tap to toggle the PaperShell Start Screen
//    while leaving all Win+X combinations (Win+E, Win+R, Win+D, Win+L, etc.) intact.
// 2. Provides Ctrl+Alt+Shift+E as an instant emergency restore/exit shortcut.
class HotkeyManager {
public:
    HotkeyManager() = default;
    ~HotkeyManager() { Shutdown(); }

    bool Initialize(HWND targetHwnd);
    void Shutdown();

private:
    static LRESULT CALLBACK LowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam);

    static HotkeyManager* instance_;

    HWND targetHwnd_ = nullptr;
    HHOOK kbHook_ = nullptr;
    bool winDown_ = false;
    bool winComboUsed_ = false;
    DWORD activeWinVk_ = 0;
};

} // namespace PaperShell
