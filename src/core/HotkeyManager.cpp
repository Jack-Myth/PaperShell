#include "core/HotkeyManager.h"

namespace PaperShell {

HotkeyManager* HotkeyManager::instance_ = nullptr;

bool HotkeyManager::Initialize(HWND targetHwnd) {
    Shutdown();
    targetHwnd_ = targetHwnd;
    instance_ = this;
    kbHook_ = SetWindowsHookExW(WH_KEYBOARD_LL, &HotkeyManager::LowLevelKeyboardProc, GetModuleHandleW(nullptr), 0);
    return kbHook_ != nullptr;
}

void HotkeyManager::Shutdown() {
    if (kbHook_) {
        UnhookWindowsHookEx(kbHook_);
        kbHook_ = nullptr;
    }
    if (instance_ == this) {
        instance_ = nullptr;
    }
    winDown_ = false;
    winComboUsed_ = false;
    winTabSwallowed_ = false;
    winVSwallowed_ = false;
    winChordMasked_ = false;
    activeWinVk_ = 0;
}

LRESULT CALLBACK HotkeyManager::LowLevelKeyboardProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode == HC_ACTION && instance_) {
        const auto* kb = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lParam);
        // Ignore our own synthetic keystrokes
        if (kb->flags & LLKHF_INJECTED) {
            return CallNextHookEx(instance_->kbHook_, nCode, wParam, lParam);
        }

        bool isKeyDown = (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN);
        bool isKeyUp = (wParam == WM_KEYUP || wParam == WM_SYSKEYUP);

        // Emergency escape shortcut: Ctrl + Alt + Shift + E
        if (isKeyDown && kb->vkCode == 'E') {
            bool ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
            bool alt = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
            bool shift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
            if (ctrl && alt && shift) {
                if (instance_->targetHwnd_) {
                    PostMessageW(instance_->targetHwnd_, WM_PAPERSHELL_EMERGENCY_EXIT, 0, 0);
                }
                return 1;
            }
        }

        // Swallow Tab / V release belonging to an intercepted Win+Tab / Win+V chord
        if (isKeyUp && kb->vkCode == VK_TAB && instance_->winTabSwallowed_) {
            instance_->winTabSwallowed_ = false;
            return 1;
        }
        if (isKeyUp && kb->vkCode == 'V' && instance_->winVSwallowed_) {
            instance_->winVSwallowed_ = false;
            return 1;
        }

        bool isWinKey = (kb->vkCode == VK_LWIN || kb->vkCode == VK_RWIN);
        if (isWinKey) {
            if (isKeyDown) {
                if (!instance_->winDown_) {
                    instance_->winDown_ = true;
                    instance_->winComboUsed_ = false;
                    instance_->winChordMasked_ = false;
                    instance_->activeWinVk_ = kb->vkCode;
                }
            } else if (isKeyUp && instance_->winDown_) {
                bool wasSolo = !instance_->winComboUsed_;
                bool hadMaskedChord = instance_->winChordMasked_;
                instance_->winDown_ = false;
                instance_->winComboUsed_ = false;
                instance_->winTabSwallowed_ = false;
                instance_->winVSwallowed_ = false;
                instance_->winChordMasked_ = false;
                instance_->activeWinVk_ = 0;

                if (wasSolo || hadMaskedChord) {
                    // Send a harmless masked virtual key (0xFF) before releasing Win so Windows
                    // does NOT treat the Win release as a solo Start trigger.
                    INPUT mask[2]{};
                    mask[0].type = INPUT_KEYBOARD;
                    mask[0].ki.wVk = 0xFF;
                    mask[1].type = INPUT_KEYBOARD;
                    mask[1].ki.wVk = 0xFF;
                    mask[1].ki.dwFlags = KEYEVENTF_KEYUP;
                    SendInput(2, mask, sizeof(INPUT));

                    if (wasSolo && instance_->targetHwnd_) {
                        PostMessageW(instance_->targetHwnd_, WM_PAPERSHELL_TOGGLE_START, 0, 0);
                    }
                }
            }
        } else if (isKeyDown && instance_->winDown_) {
            instance_->winComboUsed_ = true;
            if (kb->vkCode == VK_TAB) {
                // Always take over Win+Tab with PaperShell's Task View so native TaskView never
                // runs without explorer.exe and wedges ShellAppRuntime's native Alt+Tab.
                if (!instance_->winTabSwallowed_) {
                    instance_->winTabSwallowed_ = true;
                    instance_->winChordMasked_ = true;
                    if (instance_->targetHwnd_) {
                        PostMessageW(instance_->targetHwnd_, WM_PAPERSHELL_TOGGLE_TASKVIEW, 0, 0);
                    }
                }
                return 1;
            }
            if (kb->vkCode == 'V') {
                bool ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
                bool alt = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
                bool shift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
                if (!ctrl && !alt && !shift) {
                    if (!instance_->winVSwallowed_) {
                        instance_->winVSwallowed_ = true;
                        instance_->winChordMasked_ = true;
                        if (instance_->targetHwnd_) {
                            PostMessageW(instance_->targetHwnd_, WM_PAPERSHELL_TOGGLE_CLIPBOARD, 0, 0);
                        }
                    }
                    return 1;
                }
            }
        }
    }

    return CallNextHookEx(instance_ ? instance_->kbHook_ : nullptr, nCode, wParam, lParam);
}

} // namespace PaperShell
