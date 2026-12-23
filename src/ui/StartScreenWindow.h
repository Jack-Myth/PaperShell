#pragma once

#include "core/AppCatalog.h"
#include "core/ShellSettings.h"
#include "core/StartPinsStore.h"
#include "render/D2DContext.h"
#include "render/LayeredSurface.h"

#include <windows.h>
#include <array>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace PaperShell {

// Two-layer Windows 8/10 inspired Modern Stationery Start Screen:
// - Layer 0 (Pinned): Free-grid fine-snapped Square (4x4) & Wide (8x4) photorealistic sticky notes
//   with Edit Mode drag-and-drop repositioning and snap preview
// - Layer 1 (AllApps): Start Menu folders & shortcuts + system apps rendered as slim cotton strips
// - Backdrop: Pure fade (no zoom), customizable opacity & tint; Paper cards: customizable slide direction
class StartScreenWindow {
public:
    StartScreenWindow() = default;
    ~StartScreenWindow() { Shutdown(); }

    bool Initialize(HINSTANCE hInst, const D2DContext& d2d, AppCatalog& catalog, const ShellSettings& settings);
    void Shutdown();

    HWND GetHwnd() const { return hwnd_; }
    bool IsOpen() const { return open_ || (animating_ && animTarget_ > 0.5f); }
    bool IsAnimating() const { return animActive_; }
    void StepAnimationFrame(double nowMs);

    void Open();
    void OpenInEditMode();
    void Close();
    void Toggle();
    void OnCatalogUpdated();
    void ApplySettings(const ShellSettings& settings, bool rebuildTextures);
    void ApplyUpdatedPin(const PinnedStickyItem& updated);

    std::function<void(bool)> onVisibilityChanged;
    std::function<void()> onOpenFileExplorer;
    std::function<void()> onOpenSettings;
    std::function<void(const PinnedStickyItem&, const std::wstring&)> onOpenNoteEditor;
    std::function<bool(HWND)> shouldKeepOpenOnActivate;
    std::function<void()> onExitShell;

private:
    enum class LayerMode { Pinned, AllApps };

    struct PinnedCardLayout {
        AppEntryPtr app;
        PinnedStickyItem pin;
        StickySize size = StickySize::Square;
        int colorIndex = 0;
        int gridX = 0;
        int gridY = 0;
        int spanW = 4;
        int spanH = 4;
        D2D1_RECT_F rect{};      // Unscrolled content coordinates
        D2D1_RECT_F unpinRect{}; // Top-right 'x' badge in Edit Mode
    };

    struct StripItemLayout {
        AppEntryPtr app;
        bool isPinned = false;
        D2D1_RECT_F rect{};
        D2D1_RECT_F pinBtnRect{};
    };

    struct GroupHeaderLayout {
        std::wstring title;
        float y = 0.0f;
        float left = 0.0f;
        float right = 0.0f;
    };

    struct FreeGridMetrics {
        float originX = 64.0f;
        float originY = 148.0f;
        float pitch = 45.0f;      // 1 fine quarter-tile unit in DIPs
        float gap = 16.0f;
        int maxGridCols = 28;     // Fine quarter-tile columns across usable width
        int snapStep = 1;         // 1 (quarter), 2 (half), or 4 (full)
    };

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK SearchHostProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    static LRESULT CALLBACK SearchEditSubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam);

    void CreateSearchOverlay(HINSTANCE hInst);
    bool EnsureSurfaceReady(int w, int h, UINT dpi);
    void ReleaseHiddenResources();
    void InitRealPaperAssets();
    ID2D1Bitmap1* GetOrCreateStickyBitmap(int colorIndex, bool isWide);
    void PositionSearchOverlay();
    void ShowSearchOverlay(bool show);

    void SwitchLayer(LayerMode mode);
    void SetEditMode(bool enabled);
    bool ShouldShowEditButton() const;
    FreeGridMetrics ComputeFreeGridMetrics() const;
    D2D1_RECT_F GridToRect(int gx, int gy, int spanW, int spanH, const FreeGridMetrics& fg) const;
    void RebuildLayout();
    void PrewarmPinnedBitmaps();
    void EnsureWallpaperLoaded(bool forceReload = false);

    void CaptureCardsSnapshot();
    void RequestAnimFrame();
    void Render();
    void RenderBackdrop(ID2D1DeviceContext* ctx, float alpha);
    void RenderForegroundPaper(ID2D1DeviceContext* ctx, float verticalOffsetDip);

    // Header hit rects
    float GetMarginX() const;
    D2D1_RECT_F GetTabPinnedRect() const;
    D2D1_RECT_F GetTabAllAppsRect() const;
    D2D1_RECT_F GetEditModeBtnRect() const;
    D2D1_RECT_F GetSearchBoxRect() const;
    D2D1_RECT_F GetSettingsBtnRect() const;
    D2D1_RECT_F GetExplorerBtnRect() const;
    D2D1_RECT_F GetPowerBtnRect() const;
    D2D1_RECT_F GetCloseBtnRect() const;
    D2D1_RECT_F GetLayerFooterBtnRect() const;

    static bool HitTestRect(const D2D1_RECT_F& r, float x, float y);
    int HitTestPinned(float dipX, float dipY, bool* outOnUnpin = nullptr) const;
    int HitTestStrip(float dipX, float dipY, bool* outOnPinBtn = nullptr) const;

    void ShowPinnedContextMenu(int idx, POINT screenPt);
    void ShowStripContextMenu(int idx, POINT screenPt);
    void ShowPowerMenu(POINT screenPt);

    ID2D1Bitmap1* GetOrCreateAppBitmap(const AppEntry& app);
    ID2D1Bitmap1* GetOrCreateCustomImageBitmap(const std::wstring& path);
    IDWriteTextFormat* GetOrCreateCustomTextFormat(
        const std::wstring& fontFamily,
        float fontSizeDip,
        DWRITE_TEXT_ALIGNMENT hAlign,
        DWRITE_PARAGRAPH_ALIGNMENT vAlign,
        bool singleLine
    );

    HINSTANCE hInst_ = nullptr;
    const D2DContext* d2d_ = nullptr;
    AppCatalog* catalog_ = nullptr;
    ShellSettings settings_;
    StartPinsStore pinsStore_;

    HWND hwnd_ = nullptr;
    HWND searchHostHwnd_ = nullptr;
    HWND searchEditHwnd_ = nullptr;
    WNDPROC origEditProc_ = nullptr;
    HFONT searchFont_ = nullptr;
    HBRUSH searchBgBrush_ = nullptr;

    LayeredSurface surface_;
    ComPtr<ID2D1SolidColorBrush> solidBrush_;
    ComPtr<ID2D1StrokeStyle> dashedStroke_;
    ComPtr<ID2D1BitmapBrush> realCottonCardBrush_;
    ComPtr<ID2D1BitmapBrush> realCottonHoverBrush_;
    ComPtr<ID2D1BitmapBrush> realCottonSlotBrush_;
    std::array<ComPtr<ID2D1Bitmap1>, 6> squareStickyBitmaps_;
    std::array<ComPtr<ID2D1Bitmap1>, 6> wideStickyBitmaps_;
    ComPtr<ID2D1Bitmap1> wallpaperBitmap_;
    std::wstring loadedWallpaperPath_;
    ComPtr<ID2D1Bitmap1> cardsSnapshot_;

    ComPtr<IDWriteTextFormat> fontTitle_;
    ComPtr<IDWriteTextFormat> fontSubtitle_;
    ComPtr<IDWriteTextFormat> fontTab_;
    ComPtr<IDWriteTextFormat> fontGroup_;
    ComPtr<IDWriteTextFormat> fontStickyTitle_;
    ComPtr<IDWriteTextFormat> fontStickySub_;
    ComPtr<IDWriteTextFormat> fontStrip_;
    ComPtr<IDWriteTextFormat> fontBtn_;
    ComPtr<IDWriteTextFormat> fontSmallBadge_;
    ComPtr<IDWriteTextFormat> fontMonogram_;

    std::wstring userName_;
    std::wstring searchQuery_;
    LayerMode activeLayer_ = LayerMode::Pinned;
    bool editMode_ = false;

    std::vector<PinnedCardLayout> pinnedCards_;
    std::vector<GroupHeaderLayout> groupHeaders_;
    std::vector<StripItemLayout> stripItems_;
    float contentBottomY_ = 0.0f;

    std::unordered_map<std::wstring, ComPtr<ID2D1Bitmap1>> iconBitmaps_;
    std::unordered_map<std::wstring, ComPtr<ID2D1Bitmap1>> customImageBitmaps_;
    std::unordered_map<std::wstring, ComPtr<IDWriteTextFormat>> customTextFormats_;

    // Drag-and-drop state in Edit Mode
    bool dragging_ = false;
    int dragCardIdx_ = -1;
    std::wstring dragAppId_;
    float dragGrabOffsetX_ = 0.0f;
    float dragGrabOffsetY_ = 0.0f;
    float dragCurLeft_ = 0.0f;
    float dragCurTop_ = 0.0f;
    int dragSnapGridX_ = 0;
    int dragSnapGridY_ = 0;

    bool open_ = false;
    bool menuOpen_ = false;
    bool animating_ = false;
    bool animActive_ = false;
    float animProgress_ = 0.0f;
    float animStart_ = 0.0f;
    float animTarget_ = 0.0f;
    double animStartMs_ = 0.0;
    double lastAnimStepMs_ = 0.0;
    float animDurationMs_ = 220.0f;

    float layerSlideOffset_ = 0.0f;

    float scrollY_ = 0.0f;
    float scrollTargetY_ = 0.0f;
    int hoveredCard_ = -1;
    bool hoveredPinBtn_ = false;
    int hoveredHeaderBtn_ = 0; // 1=TabPin, 2=TabAll, 3=Edit, 4=Settings, 5=Explorer, 6=Power, 7=Close, 8=FooterSwitch
};

} // namespace PaperShell
