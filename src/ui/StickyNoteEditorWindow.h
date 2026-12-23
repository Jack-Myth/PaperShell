#pragma once

#include "core/StartPinsStore.h"

#include <windows.h>
#include <functional>
#include <string>
#include <vector>

namespace PaperShell {

// Native Win32 per-sticky-note editor window with live preview:
// Supports size (0.5x0.5 / 1x0.5 / 1x1 / 2x1), paper color, layout mode (Icon vs Full Image),
// custom image picker, show/hide text, custom label, system font picker, font size, and text position.
class StickyNoteEditorWindow {
public:
    StickyNoteEditorWindow() = default;
    ~StickyNoteEditorWindow() { Shutdown(); }

    void Show(HINSTANCE hInst, const PinnedStickyItem& pin, const std::wstring& defaultAppName);
    void Shutdown();

    bool IsOpen() const { return hwnd_ != nullptr && IsWindow(hwnd_); }
    bool IsBrowsingFile() const { return browsingFile_; }
    HWND GetHwnd() const { return hwnd_; }

    // Called live whenever user modifies any property of this sticky note
    std::function<void(const PinnedStickyItem&)> onPinChanged;

private:
    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam);

    void PopulateSystemFonts();
    void CreateControls();
    void SyncControlsFromPin();
    void UpdateControlStates();
    void UpdateValueLabels();
    void NotifyChanged();
    void BrowseCustomImage();

    int S(int px) const;

    HINSTANCE hInst_ = nullptr;
    HWND hwnd_ = nullptr;
    UINT dpi_ = 96;
    HFONT fontMain_ = nullptr;
    HFONT fontBold_ = nullptr;
    HBRUSH bgBrush_ = nullptr;

    PinnedStickyItem pin_;
    std::wstring defaultAppName_;
    std::vector<std::wstring> systemFonts_;
    bool syncing_ = false;
    bool browsingFile_ = false;

    HWND cbSize_ = nullptr;
    HWND cbColor_ = nullptr;
    HWND cbVisualMode_ = nullptr;
    HWND edImagePath_ = nullptr;
    HWND btnBrowseImg_ = nullptr;
    HWND btnClearImg_ = nullptr;

    HWND chkShowText_ = nullptr;
    HWND edCustomLabel_ = nullptr;
    HWND cbFontFamily_ = nullptr;
    HWND slFontSize_ = nullptr;
    HWND lbFontSize_ = nullptr;
    HWND cbTextPos_ = nullptr;
};

} // namespace PaperShell
