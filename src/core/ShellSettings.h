#pragma once

#include <algorithm>
#include <string>

namespace PaperShell {

enum class SlideDirection : int {
    FromBottom = 0, // Slide up from bottom
    FromTop    = 1, // Slide down from top
    FromLeft   = 2, // Slide right from left (Win8 swipe feel)
    FromRight  = 3, // Slide left from right
    None       = 4  // Pure fade only, no slide
};

enum class BackdropStyle : int {
    DarkSlate  = 0, // Cool dark blue-slate scrim
    PureDark   = 1, // Neutral charcoal scrim
    LightFrost = 2, // Warm off-white translucent scrim
    Wallpaper  = 3  // User desktop wallpaper (100% opacity = clean wallpaper desktop)
};

enum class GridSnapMode : int {
    FineQuarter = 1, // Snap to 1/4 of a square sticky note
    MediumHalf  = 2, // Snap to 1/2 of a square sticky note
    CoarseFull  = 4  // Snap to full square sticky note slots
};

enum class DockDisplayMode : int {
    AlwaysVisible = 0, // Always visible at bottom center
    AutoHide      = 1, // Always auto-hide, reveal on bottom edge touch
    SmartHide     = 2  // Intellihide: visible when no window overlaps Dock, auto-hide when overlapped
};

enum class HotCornerAction : int {
    None        = 0, // 关闭
    StartScreen = 1, // 打开开始屏幕
    TaskView    = 2, // 打开任务视图
    ShowDesktop = 3  // 显示桌面
};

struct ShellSettings {
    // Start Screen backdrop & animation
    int backdropOpacityPct    = 56;  // 0..100 (%)
    BackdropStyle backdropStyle = BackdropStyle::DarkSlate;
    SlideDirection slideDirection = SlideDirection::FromBottom;
    int animDurationMs        = 220; // 80..450 ms
    int slideDistanceDip      = 56;  // 16..180 DIPs
    int defaultStartLayer     = 0;   // 0 = Pinned Sticky Notes, 1 = All Apps

    // Sticky notes & free-grid layout
    int stickyBaseSizeDip     = 164; // 120..240 DIPs (Square note width/height)
    int stickyGapDip          = 16;  // 8..36 DIPs
    GridSnapMode gridSnap     = GridSnapMode::FineQuarter;
    int textureStrengthPct    = 145; // 0..200 (%)
    bool hideEditLayoutEntry  = false; // Lock layout: hide all edit-layout entry points on Start Screen

    // TopBar & Dock
    int topBarHeightDip       = 36;  // 30..48 DIPs
    DockDisplayMode dockDisplayMode = DockDisplayMode::SmartHide;
    bool dockAutoHide         = true; // Legacy mirror kept in sync with dockDisplayMode != AlwaysVisible
    int dockIconSizeDip       = 38;  // 28..96 DIPs
    int dockHideDelayMs       = 380; // 100..1200 ms
    bool dockAvoidFullscreen  = true;

    // Hot corners & Desktop
    HotCornerAction hotCornerTopLeft  = HotCornerAction::StartScreen;
    HotCornerAction hotCornerTopRight = HotCornerAction::TaskView;
    int hotCornerDelayMs              = 120; // 0..500 ms dwell delay to prevent accidental triggers
    std::wstring fileManagerAppPath;         // Empty = default Windows File Explorer; set to .exe/.lnk to replace file manager globally
    bool showDesktopThisPC            = true;
    bool showDesktopRecycleBin        = true;

    void ClampAll() {
        backdropOpacityPct = std::clamp(backdropOpacityPct, 0, 100);
        animDurationMs     = std::clamp(animDurationMs, 80, 450);
        slideDistanceDip   = std::clamp(slideDistanceDip, 16, 180);
        defaultStartLayer  = std::clamp(defaultStartLayer, 0, 1);
        stickyBaseSizeDip  = std::clamp(stickyBaseSizeDip, 120, 240);
        stickyGapDip       = std::clamp(stickyGapDip, 8, 36);
        textureStrengthPct = std::clamp(textureStrengthPct, 0, 200);
        topBarHeightDip    = std::clamp(topBarHeightDip, 30, 48);
        dockIconSizeDip    = std::clamp(dockIconSizeDip, 28, 96);
        dockHideDelayMs    = std::clamp(dockHideDelayMs, 100, 1200);
        hotCornerDelayMs   = std::clamp(hotCornerDelayMs, 0, 500);

        int sd = static_cast<int>(slideDirection);
        if (sd < 0 || sd > 4) slideDirection = SlideDirection::FromBottom;
        int bs = static_cast<int>(backdropStyle);
        if (bs < 0 || bs > 3) backdropStyle = BackdropStyle::DarkSlate;
        int gs = static_cast<int>(gridSnap);
        if (gs != 1 && gs != 2 && gs != 4) gridSnap = GridSnapMode::FineQuarter;
        int dm = static_cast<int>(dockDisplayMode);
        if (dm < 0 || dm > 2) dockDisplayMode = DockDisplayMode::SmartHide;
        dockAutoHide = (dockDisplayMode != DockDisplayMode::AlwaysVisible);
        int hcTL = static_cast<int>(hotCornerTopLeft);
        if (hcTL < 0 || hcTL > 3) hotCornerTopLeft = HotCornerAction::StartScreen;
        int hcTR = static_cast<int>(hotCornerTopRight);
        if (hcTR < 0 || hcTR > 3) hotCornerTopRight = HotCornerAction::TaskView;
    }

    static ShellSettings Defaults() { return ShellSettings{}; }
    static std::wstring GetConfigDir();
    static std::wstring GetSettingsFilePath();

    bool Load();
    bool Save() const;
};

} // namespace PaperShell
