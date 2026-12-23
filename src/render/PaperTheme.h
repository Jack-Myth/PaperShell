#pragma once

#include <d2d1.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>

namespace PaperShell {

inline constexpr D2D1_COLOR_F HexColor(uint32_t rgb, float alpha = 1.0f) {
    return D2D1_COLOR_F{
        ((rgb >> 16) & 0xFF) / 255.0f,
        ((rgb >> 8) & 0xFF) / 255.0f,
        (rgb & 0xFF) / 255.0f,
        alpha
    };
}

// Modern Stationery / Architectural Drafting Paper & Fountain Pen Palette
struct PaperTheme {
    // Opaque tactile paper surfaces
    static constexpr D2D1_COLOR_F PaperBase        = HexColor(0xF2EFE8); // Tactile natural drafting cotton paper
    static constexpr D2D1_COLOR_F PaperTopBar      = HexColor(0xF6F4EE); // Crisp header bond paper
    static constexpr D2D1_COLOR_F PaperCard        = HexColor(0xFCFBFA); // Bright archival cardstock
    static constexpr D2D1_COLOR_F PaperCardHover   = HexColor(0xFFFFFF);
    static constexpr D2D1_COLOR_F PaperSlot        = HexColor(0xE8E4DA); // Recessed stationery slot
    static constexpr D2D1_COLOR_F PaperHoverPill   = HexColor(0xE4E0D5);
    static constexpr D2D1_COLOR_F PaperActivePill  = HexColor(0xDCE8FA); // Modern fountain-pen blue wash
    static constexpr D2D1_COLOR_F DotGridColor     = HexColor(0xC5BFB1, 0.72f); // Modern dot-grid notebook dots

    // Cut edges, hairline rules & highlights
    static constexpr D2D1_COLOR_F EdgeHairline     = HexColor(0xD3CEC2); // Crisp physical cut edge
    static constexpr D2D1_COLOR_F EdgeStrong       = HexColor(0xB8B2A4); // Emphasized card border
    static constexpr D2D1_COLOR_F EdgeInnerLight   = HexColor(0xFFFFFF, 0.90f);
    static constexpr D2D1_COLOR_F DividerLine      = HexColor(0xDAD5C9);

    // Modern fountain-pen ink typography & accents
    static constexpr D2D1_COLOR_F InkPrimary       = HexColor(0x1B2432); // Deep blue-black fountain-pen ink
    static constexpr D2D1_COLOR_F InkSecondary     = HexColor(0x525D6E); // Muted slate pen
    static constexpr D2D1_COLOR_F InkMuted         = HexColor(0x808A99); // Pencil graphite
    static constexpr D2D1_COLOR_F AccentPen        = HexColor(0x2557D6); // Modern royal cobalt fountain ink
    static constexpr D2D1_COLOR_F AccentPenHover   = HexColor(0x1D47B5);
    static constexpr D2D1_COLOR_F AccentPenSoft    = HexColor(0x2557D6, 0.14f);
    static constexpr D2D1_COLOR_F DangerInk        = HexColor(0xC93B3B);

    // Soft physical paper drop shadow base
    static constexpr D2D1_COLOR_F ShadowTint       = HexColor(0x1E2430, 1.0f);

    // Modern stationery sticky-note paper colors (fill, fold crease, top accent pen color)
    struct StickyColorSpec {
        const wchar_t* label;
        D2D1_COLOR_F paperFill;
        D2D1_COLOR_F foldCorner;
        D2D1_COLOR_F borderColor;
        D2D1_COLOR_F accentBar;
    };

    static constexpr std::array<StickyColorSpec, 6> StickyPalette = {{
        { L"奶油黄便签", HexColor(0xFDF5D4), HexColor(0xEFE1A8), HexColor(0xE2D39A), HexColor(0xC98A1A) },
        { L"晴空蓝便签", HexColor(0xE6F0FD), HexColor(0xC8DCF8), HexColor(0xBBD1F0), HexColor(0x2557D6) },
        { L"薄荷绿便签", HexColor(0xE4F3EA), HexColor(0xC3E2D0), HexColor(0xB6D8C4), HexColor(0x1E7E5A) },
        { L"柔雾紫便签", HexColor(0xEFEAFD), HexColor(0xD8CDF6), HexColor(0xCBBFED), HexColor(0x6D48C7) },
        { L"浅杏桃便签", HexColor(0xFCECE2), HexColor(0xF2D1BE), HexColor(0xE6C3AF), HexColor(0xCC5B2B) },
        { L"纯棉白便签", HexColor(0xFDFCFA), HexColor(0xEAE6DC), HexColor(0xD5D0C4), HexColor(0x3B5998) }
    }};

    // Modern editorial stationery tab colors for slim all-apps strips
    static constexpr std::array<D2D1_COLOR_F, 8> TileAccents = {
        HexColor(0x2557D6), // Fountain Cobalt
        HexColor(0x0F766E), // Drafting Teal
        HexColor(0x2E7D5B), // Sage Index
        HexColor(0xD97706), // Ochre Tab
        HexColor(0x4F46E5), // Archival Indigo
        HexColor(0x0284C7), // Blueprint Cyan
        HexColor(0x7C3AED), // Violet Ink
        HexColor(0xC2485B), // Editorial Rose
    };

    static D2D1_COLOR_F TileAccentFor(const std::wstring& key) {
        uint32_t h = 2166136261u;
        for (wchar_t ch : key) {
            h ^= static_cast<uint32_t>(ch);
            h *= 16777619u;
        }
        return TileAccents[h % TileAccents.size()];
    }

    static int DefaultStickyColorFor(const std::wstring& key) {
        uint32_t h = 2166136261u;
        for (wchar_t ch : key) {
            h ^= static_cast<uint32_t>(ch);
            h *= 16777619u;
        }
        return static_cast<int>(h % StickyPalette.size());
    }

    // Metrics (DIPs)
    static constexpr float TopBarHeight        = 36.0f;
    static constexpr float DockIconSize        = 38.0f;
    static constexpr float DockItemStride      = 52.0f;
    static constexpr float DockHeight          = 60.0f;
    static constexpr float DockBottomMargin    = 10.0f;
    static constexpr float DockShadowPad       = 22.0f;
    static constexpr float DockRadius          = 14.0f;
    static constexpr float TriggerStripPx      = 4.0f;
};

inline float Clamp01(float t) {
    return std::clamp(t, 0.0f, 1.0f);
}

inline float EaseOutQuint(float t) {
    t = Clamp01(t);
    float inv = 1.0f - t;
    return 1.0f - inv * inv * inv * inv * inv;
}

inline float EaseOutCubic(float t) {
    t = Clamp01(t);
    float inv = 1.0f - t;
    return 1.0f - inv * inv * inv;
}

inline float EaseInCubic(float t) {
    t = Clamp01(t);
    return t * t * t;
}

inline float Lerp(float a, float b, float t) {
    return a + (b - a) * t;
}

} // namespace PaperShell
