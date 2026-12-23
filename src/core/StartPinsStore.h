#pragma once

#include "core/AppCatalog.h"

#include <string>
#include <vector>

namespace PaperShell {

enum class StickySize : int {
    Square      = 1, // 4x4 fine grid units (1x1 standard tile)
    Wide        = 2, // 8x4 fine grid units (2x1 wide tile)
    SmallSquare = 3, // 2x2 fine grid units (0.5x0.5 compact square tile)
    HalfWide    = 4  // 4x2 fine grid units (1x0.5 compact wide tile)
};

enum class StickyVisualMode : int {
    Icon      = 0, // Paper texture + application icon
    FullImage = 1  // User-selected image fills the entire sticky note
};

enum class StickyTextPos : int {
    Default    = 0, // Adaptive default layout based on sticky note size
    BottomLeft = 1  // Aligned to the bottom-left corner of the sticky note
};

inline const wchar_t* StickySizeBadgeText(StickySize sz) {
    switch (sz) {
    case StickySize::SmallSquare: return L"0.5×0.5";
    case StickySize::HalfWide:    return L"1×0.5";
    case StickySize::Wide:        return L"2×1";
    case StickySize::Square:
    default:                      return L"1×1";
    }
}

// Free-grid pinned sticky note item.
// Grid units are in 1/4-tile increments (fine grain):
//   0.5x0.5 = 2x2, 1x0.5 = 4x2, 1x1 = 4x4, 2x1 = 8x4.
//   gridX, gridY may be ANY non-negative coordinates (need not start at 0,0!).
struct PinnedStickyItem {
    std::wstring appId;
    StickySize size = StickySize::Square;
    int colorIndex = 0; // Index into PaperTheme::StickyPalette
    int gridX = -1;     // Fine quarter-tile X coordinate (-1 = unassigned, will auto-place)
    int gridY = -1;     // Fine quarter-tile Y coordinate (-1 = unassigned, will auto-place)

    // Per-note visual & typography customization
    StickyVisualMode visualMode = StickyVisualMode::Icon;
    std::wstring customImagePath; // Image file path for FullImage mode
    bool showText = true;
    std::wstring customLabel;     // Empty = use application's default display name
    std::wstring fontFamily;      // Empty = use theme default font family
    int fontSizeDip = 0;          // 0 = auto size based on note size; otherwise 9..32 DIPs
    StickyTextPos textPos = StickyTextPos::Default;

    int SpanCols() const {
        switch (size) {
        case StickySize::SmallSquare: return 2;
        case StickySize::HalfWide:    return 4;
        case StickySize::Wide:        return 8;
        case StickySize::Square:
        default:                      return 4;
        }
    }

    int SpanRows() const {
        switch (size) {
        case StickySize::SmallSquare:
        case StickySize::HalfWide:    return 2;
        case StickySize::Square:
        case StickySize::Wide:
        default:                      return 4;
        }
    }
};

// Persists pinned Start Screen sticky notes & their customization in %APPDATA%\PaperShell\start_pins.tsv
class StartPinsStore {
public:
    bool Load();
    bool Save() const;

    void EnsureDefaultsIfEmpty(const AppCatalog& catalog, int maxGridCols);
    void AssignMissingPositions(int maxGridCols);

    const std::vector<PinnedStickyItem>& GetPins() const { return pins_; }
    const PinnedStickyItem* FindPin(const std::wstring& appId) const;
    bool IsPinned(const std::wstring& appId) const;

    void PinApp(const std::wstring& appId, StickySize size, int colorIndex, int maxGridCols);
    void UnpinApp(const std::wstring& appId);
    void SetPinSize(const std::wstring& appId, StickySize size, int maxGridCols);
    void SetPinColor(const std::wstring& appId, int colorIndex);
    bool UpdatePin(const PinnedStickyItem& updated, int maxGridCols);

    // Moves a pinned note to desired fine-grid coordinates (targetX, targetY).
    // If overlapping another note, swaps if dropped near its center or snaps to nearest free cell.
    bool MovePinToGrid(const std::wstring& appId, int targetX, int targetY, int maxGridCols, int snapStep);

    bool HasCollision(int x, int y, int spanW, int spanH, const std::wstring& excludeAppId) const;
    bool FindNearestFreeSpot(int wantX, int wantY, int spanW, int spanH, int maxGridCols, int snapStep, const std::wstring& excludeAppId, int& outX, int& outY) const;

private:
    static std::wstring GetConfigFilePath();
    static bool RectsOverlap(int x1, int y1, int w1, int h1, int x2, int y2, int w2, int h2);

    std::vector<PinnedStickyItem> pins_;
    bool loadedFromDisk_ = false;
};

} // namespace PaperShell
