#pragma once

#include "core/DesktopIconModel.h"
#include "core/ShellSettings.h"
#include "render/D2DContext.h"

#include <windows.h>

#include <functional>
#include <string>
#include <unordered_map>

namespace PaperShell {

// Bottom-most wallpaper + desktop icon surface used in Hard Shell Mode.
// Provides merged User + Public Desktop icons, This PC & Recycle Bin, live watching,
// click/Ctrl/Shift/marquee multi-select, in-desktop grid drag-rearrange, inline F2 rename,
// CF_HDROP copy/cut/paste, and a streamlined context menu.
class DesktopHost {
public:
    DesktopHost() = default;
    ~DesktopHost() { Shutdown(); }

    bool Initialize(HINSTANCE hInst, const D2DContext& d2d, const ShellSettings& settings);
    void Shutdown();
    void ReloadWallpaper();
    void ApplySettings(const ShellSettings& settings);
    HWND GetHwnd() const { return hwnd_; }

    std::function<void()> onOpenStart;
    std::function<void()> onOpenFileExplorer;
    std::function<void()> onOpenSettings;
    std::function<void()> onExitShell;

private:
    struct GridMetrics {
        float originX = 14.0f;
        float originY = 50.0f;
        float cellW = 86.0f;
        float cellH = 98.0f;
        float iconSize = 46.0f;
        int maxCols = 16;
        int maxRows = 8;
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK RenameEditProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, UINT_PTR subId, DWORD_PTR refData);
    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam);

    GridMetrics ComputeGridMetrics() const;
    D2D1_RECT_F GetCellRect(int col, int row, const GridMetrics& gm) const;
    int HitTestItem(float dipX, float dipY) const;
    void ScreenToCell(float dipX, float dipY, int& outCol, int& outRow) const;

    void EnsureRenderTarget();
    void RebuildIconBitmaps();
    void RefreshIcons();
    void Render();

    void ShowDesktopContextMenu(POINT screenPt, float dipX, float dipY);
    void ShowIconContextMenu(POINT screenPt);
    void BeginInlineRename(size_t idx);
    void CommitInlineRename(bool apply);

    const D2DContext* d2d_ = nullptr;
    HINSTANCE hInst_ = nullptr;
    ShellSettings settings_;
    HWND hwnd_ = nullptr;
    float dpi_ = 96.0f;

    ComPtr<ID2D1HwndRenderTarget> renderTarget_;
    ComPtr<ID2D1SolidColorBrush> solidBrush_;
    ComPtr<ID2D1Bitmap> wallpaperBitmap_;
    ComPtr<IDWriteTextFormat> fontLabel_;
    struct CachedDesktopBitmap {
        const IconPixels* sourcePtr = nullptr;
        ComPtr<ID2D1Bitmap> bitmap;
    };
    std::unordered_map<std::wstring, CachedDesktopBitmap> iconBitmaps_;

    DesktopIconModel model_;

    // Interaction state
    int hoveredIndex_ = -1;
    int anchorIndex_ = -1;

    bool leftPressed_ = false;
    bool pressedOnIcon_ = false;
    int pressIndex_ = -1;
    float pressDipX_ = 0.0f;
    float pressDipY_ = 0.0f;
    float curDipX_ = 0.0f;
    float curDipY_ = 0.0f;

    bool draggingIcons_ = false;
    int dragStartCol_ = 0;
    int dragStartRow_ = 0;
    int dragDeltaCol_ = 0;
    int dragDeltaRow_ = 0;

    bool marqueeActive_ = false;
    bool marqueeAdditive_ = false;

    // Inline F2 rename editor
    HWND renameEdit_ = nullptr;
    HFONT renameFont_ = nullptr;
    int renameIndex_ = -1;
    bool renameCommitting_ = false;
};

} // namespace PaperShell
