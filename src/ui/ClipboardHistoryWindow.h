#pragma once

#include "core/ShellSettings.h"
#include "render/D2DContext.h"
#include "render/IconCache.h"
#include "render/LayeredSurface.h"

#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>

namespace PaperShell {

// In-memory Win+V clipboard history popup styled as cotton-paper cards.
// Supports text, bitmap/DIB screenshots, and file lists, with pinning, deletion,
// clear-unpinned, password-manager privacy exclusion, and instant Ctrl+V paste-back.
class ClipboardHistoryWindow {
public:
    ClipboardHistoryWindow() = default;
    ~ClipboardHistoryWindow() { Shutdown(); }

    bool Initialize(HINSTANCE hInst, const D2DContext& d2d, const ShellSettings& settings);
    void Shutdown();
    void ApplySettings(const ShellSettings& settings, bool rebuildTextures);

    void Toggle();
    void Open();
    void Close();
    bool IsVisible() const { return visible_; }
    HWND GetHwnd() const { return hwnd_; }

private:
    enum class ClipKind {
        Text,
        Image,
        Files
    };

    struct ClipEntry {
        uint64_t id = 0;
        ClipKind kind = ClipKind::Text;
        bool pinned = false;
        std::wstring timeLabel;

        // Text payload
        std::wstring text;
        std::wstring previewText;

        // Image payload (raw CF_DIB bytes for lossless restore + downscaled thumbnail)
        std::vector<uint8_t> dibBytes;
        uint64_t imageHash = 0;
        UINT imgWidth = 0;
        UINT imgHeight = 0;
        IconPixels thumbPixels;
        ComPtr<ID2D1Bitmap1> thumbBitmap;

        // File list payload
        std::vector<std::wstring> files;
        std::wstring filesSummary;
    };

    struct CardLayout {
        size_t entryIndex = 0;
        D2D1_RECT_F cardRect{};
        D2D1_RECT_F pinBtnRect{};
        D2D1_RECT_F delBtnRect{};
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam);

    void CaptureClipboard();
    bool IsClipboardExcluded() const;
    void TrimUnpinned();
    void SortEntriesByPin();
    void EnsureThumbBitmap(ClipEntry& entry);

    void PasteEntry(size_t entryIdx);
    bool WriteEntryToClipboard(const ClipEntry& entry);
    void SendPasteKeystroke();

    void TogglePin(size_t entryIdx);
    void DeleteEntry(size_t entryIdx);
    void ClearUnpinned();

    void RebuildLayout();
    void ClampScroll();
    void EnsureSelectedVisible();
    void PositionNearCursor();
    void Render();

    static bool HitRect(const D2D1_RECT_F& r, float x, float y);

    const D2DContext* d2d_ = nullptr;
    ShellSettings settings_;

    HWND hwnd_ = nullptr;
    HWND prevForegroundHwnd_ = nullptr;
    bool listenerInstalled_ = false;
    bool visible_ = false;
    bool ignoreNextUpdate_ = false;
    bool pendingPaste_ = false;
    DWORD lastClipboardSeq_ = 0;

    UINT cfExcludeMonitor_ = 0;
    UINT cfCanIncludeHistory_ = 0;

    LayeredSurface surface_;
    ComPtr<ID2D1SolidColorBrush> solidBrush_;
    ComPtr<ID2D1BitmapBrush> paperBrush_;

    ComPtr<IDWriteTextFormat> fontTitle_;
    ComPtr<IDWriteTextFormat> fontBody_;
    ComPtr<IDWriteTextFormat> fontSmall_;
    ComPtr<IDWriteTextFormat> fontBadge_;

    std::vector<ClipEntry> entries_;
    std::vector<CardLayout> cards_;
    uint64_t nextId_ = 1;

    float scrollY_ = 0.0f;
    float maxScrollY_ = 0.0f;
    int hoverCard_ = -1;
    bool hoverPinBtn_ = false;
    bool hoverDelBtn_ = false;
    bool hoverClearBtn_ = false;
    int selectedIdx_ = 0;
    bool trackingMouse_ = false;

    D2D1_RECT_F clearBtnRect_{};
};

} // namespace PaperShell
