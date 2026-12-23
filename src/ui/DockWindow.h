#pragma once

#include "core/AppBarManager.h"
#include "core/AppCatalog.h"
#include "core/ShellSettings.h"
#include "core/WindowTracker.h"
#include "render/D2DContext.h"
#include "render/LayeredSurface.h"
#include "ui/DockPreviewWindow.h"

#include <windows.h>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace PaperShell {

class DockWindow {
public:
    DockWindow() = default;
    ~DockWindow() { Shutdown(); }

    bool Initialize(
        HINSTANCE hInst,
        const D2DContext& d2d,
        AppBarManager& appBar,
        WindowTracker& tracker,
        AppCatalog& catalog,
        const ShellSettings& settings
    );
    void Shutdown();

    HWND GetHwnd() const { return hwnd_; }
    void RefreshItems();
    void OnWindowGeometryChanged();
    void ApplySettings(const ShellSettings& settings, bool rebuildTextures);

    void SetDisplayMode(DockDisplayMode mode);
    DockDisplayMode GetDisplayMode() const { return displayMode_; }
    void SetStartScreenVisible(bool visible);
    void ForceHide();
    bool IsAnimating() const { return animActive_; }
    void StepAnimationFrame(double nowMs);

    std::function<void()> onOpenSettings;

private:
    struct DockEntry {
        bool isPinned = false;
        std::wstring appKey;          // Stable canonical key shared across pinned & running states
        std::wstring title;           // Friendly app name (pinned) or primary window/app title
        std::wstring launchTarget;    // Exe path (empty for pure UWP AUMID entries)
        std::wstring aumid;
        std::vector<HWND> windows;    // All currently running windows grouped under this app icon
        HWND primaryHwnd = nullptr;   // Most relevant window (active or first)
        bool isActive = false;
        bool isMinimized = false;     // True only when running AND all windows are minimized
        bool isFlashing = false;
        ComPtr<ID2D1Bitmap1> bitmap;
        float hoverAnim = 0.0f;
        float visualCenterRelX = 0.0f; // Animated center X relative to Dock card center (DIPs)
        bool hasVisualPos = false;
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam);

    void LoadPins();
    void SavePins() const;
    void RebuildDefaultPins();
    int FindPinnedIndex(const std::wstring& exePath, const std::wstring& aumid, const std::wstring& appKey = L"") const;
    void PinAppToDockAt(const std::wstring& title, const std::wstring& exePath, const std::wstring& aumid, HWND sourceHwnd, int insertIdx);
    void UnpinAt(size_t pinIdx);
    void MovePin(size_t pinIdx, int delta);
    void UpdateWindowGeometry();
    void BeginReveal();
    void BeginHide();
    void RequestAnimFrame();
    void Render();

    D2D1_RECT_F GetCardRect() const;
    RECT GetCardScreenRect() const;
    RECT GetRestCardScreenRect() const;
    float GetEffectiveIconSizeDip() const;
    D2D1_RECT_F GetSlotRect(size_t slotIdx, size_t totalCount, size_t dividerAfterCount) const;
    D2D1_RECT_F GetItemRect(size_t idx) const;
    float GetItemTargetCenterRelX(size_t idx) const;
    int HitTestItem(float dipX, float dipY) const;
    void UpdateDragTarget(float dipX);
    void CommitDrag();
    void CancelDrag();
    UINT TrackMenuAboveDock(HMENU menu, POINT screenPt);
    void ShowItemContextMenu(size_t idx, POINT screenPt);
    void ShowDockBackgroundMenu(POINT screenPt);
    std::vector<DockPreviewWindow::PreviewItem> CollectPreviewItemsFor(size_t idx) const;
    void ShowPreviewForIndex(size_t idx);
    void HidePreview();
    bool IsCursorOverDockCard() const;
    bool ShouldAutoHideNow() const;
    bool HasOverlappingWindow() const;
    void EvaluateSmartHide();

    const D2DContext* d2d_ = nullptr;
    AppBarManager* appBar_ = nullptr;
    WindowTracker* tracker_ = nullptr;
    AppCatalog* catalog_ = nullptr;
    ShellSettings settings_;

    HWND hwnd_ = nullptr;
    HWND menuHostHwnd_ = nullptr;
    LayeredSurface surface_;
    DockPreviewWindow preview_;
    ComPtr<ID2D1SolidColorBrush> solidBrush_;
    ComPtr<ID2D1BitmapBrush> realPaperBrush_;
    ComPtr<IDWriteTextFormat> fontTooltip_;
    ComPtr<IDWriteTextFormat> fontFallbackGlyph_;
    std::wstring cachedTooltipText_;
    ComPtr<IDWriteTextLayout> cachedTooltipLayout_;
    float cachedTooltipWidth_ = 0.0f;
    std::unordered_map<std::wstring, ComPtr<ID2D1Bitmap1>> iconBitmapCache_;

    struct PinnedDef {
        std::wstring title;
        std::wstring target;
        std::wstring aumid;
        std::wstring fallbackKeyword;
        IconPixels icon;
    };
    std::vector<PinnedDef> pinnedDefs_;
    std::vector<std::wstring> unpinnedOrder_; // Preserves stable + user-dragged order of unpinned running apps
    std::vector<DockEntry> items_;
    size_t pinnedCount_ = 0;
    std::unordered_map<std::wstring, float> prevVisualRelX_;

    DockDisplayMode displayMode_ = DockDisplayMode::SmartHide;
    bool windowOverlapsDock_ = false;
    bool suppressedByStart_ = false;
    bool expandedWindow_ = false;
    bool menuOpen_ = false;
    bool trackingMouse_ = false;
    int hoveredIndex_ = -1;
    int pendingPreviewIndex_ = -1;
    int activePreviewIndex_ = -1;

    // Interactive drag-to-reorder & drag-to-pin state
    int pressIndex_ = -1;
    float pressDipX_ = 0.0f;
    float pressDipY_ = 0.0f;
    bool dragging_ = false;
    bool pendingRefreshAfterDrag_ = false;
    std::wstring dragAppKey_;
    bool dragFromPinned_ = false;
    int dragOriginIndex_ = -1;
    int dragTargetSlot_ = -1;
    bool dragWillPin_ = false;
    float dragGrabOffsetX_ = 0.0f;
    float dragCurrentCenterX_ = 0.0f;

    // Animation state (0.0 = hidden below bottom edge, 1.0 = fully visible)
    float revealProgress_ = 0.0f;
    float revealStart_ = 0.0f;
    float revealTarget_ = 0.0f;
    double animStartMs_ = 0.0;
    double lastAnimStepMs_ = 0.0;
    float animDurationMs_ = 200.0f;
    bool animating_ = false;
    bool animActive_ = false;
};

} // namespace PaperShell
