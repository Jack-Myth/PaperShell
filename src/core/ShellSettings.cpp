#include "core/ShellSettings.h"

#include <windows.h>
#include <knownfolders.h>
#include <shlobj.h>

#include <fstream>
#include <sstream>
#include <string>

namespace PaperShell {

namespace {

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

} // namespace

std::wstring ShellSettings::GetConfigDir() {
    PWSTR appData = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, KF_FLAG_CREATE, nullptr, &appData)) && appData) {
        dir = std::wstring(appData) + L"\\PaperShell";
        CoTaskMemFree(appData);
        CreateDirectoryW(dir.c_str(), nullptr);
        return dir;
    }
    return L".";
}

std::wstring ShellSettings::GetSettingsFilePath() {
    return GetConfigDir() + L"\\settings.ini";
}

bool ShellSettings::Load() {
    *this = Defaults();
    std::ifstream in(GetSettingsFilePath(), std::ios::binary);
    if (!in.is_open()) return false;

    bool hasExplicitDockMode = false;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#' || line[0] == ';') continue;

        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = line.substr(0, eq);
        std::string val = line.substr(eq + 1);

        if (key == "fileManagerAppPath" || key == "desktopThisPcAppPath") {
            fileManagerAppPath = Utf8ToWide(val);
            continue;
        }

        try {
            int iv = std::stoi(val);
            if (key == "backdropOpacityPct") backdropOpacityPct = iv;
            else if (key == "backdropStyle") backdropStyle = static_cast<BackdropStyle>(iv);
            else if (key == "slideDirection") slideDirection = static_cast<SlideDirection>(iv);
            else if (key == "animDurationMs") animDurationMs = iv;
            else if (key == "slideDistanceDip") slideDistanceDip = iv;
            else if (key == "defaultStartLayer") defaultStartLayer = iv;
            else if (key == "stickyBaseSizeDip") stickyBaseSizeDip = iv;
            else if (key == "stickyGapDip") stickyGapDip = iv;
            else if (key == "gridSnap") gridSnap = static_cast<GridSnapMode>(iv);
            else if (key == "textureStrengthPct") textureStrengthPct = iv;
            else if (key == "hideEditLayoutEntry") hideEditLayoutEntry = (iv != 0);
            else if (key == "topBarHeightDip") topBarHeightDip = iv;
            else if (key == "dockDisplayMode") {
                dockDisplayMode = static_cast<DockDisplayMode>(iv);
                hasExplicitDockMode = true;
            }
            else if (key == "dockAutoHide") dockAutoHide = (iv != 0);
            else if (key == "dockIconSizeDip") dockIconSizeDip = iv;
            else if (key == "dockHideDelayMs") dockHideDelayMs = iv;
            else if (key == "dockAvoidFullscreen") dockAvoidFullscreen = (iv != 0);
            else if (key == "hotCornerTopLeft") hotCornerTopLeft = static_cast<HotCornerAction>(iv);
            else if (key == "hotCornerTopRight") hotCornerTopRight = static_cast<HotCornerAction>(iv);
            else if (key == "hotCornerDelayMs") hotCornerDelayMs = iv;
            else if (key == "showDesktopThisPC") showDesktopThisPC = (iv != 0);
            else if (key == "showDesktopRecycleBin") showDesktopRecycleBin = (iv != 0);
        } catch (...) {
        }
    }
    if (!hasExplicitDockMode) {
        dockDisplayMode = dockAutoHide ? DockDisplayMode::AutoHide : DockDisplayMode::AlwaysVisible;
    }
    ClampAll();
    return true;
}

bool ShellSettings::Save() const {
    ShellSettings clean = *this;
    clean.ClampAll();

    std::ofstream out(GetSettingsFilePath(), std::ios::binary | std::ios::trunc);
    if (!out.is_open()) return false;

    out << "# PaperShell Configuration\n";
    out << "backdropOpacityPct=" << clean.backdropOpacityPct << "\n";
    out << "backdropStyle=" << static_cast<int>(clean.backdropStyle) << "\n";
    out << "slideDirection=" << static_cast<int>(clean.slideDirection) << "\n";
    out << "animDurationMs=" << clean.animDurationMs << "\n";
    out << "slideDistanceDip=" << clean.slideDistanceDip << "\n";
    out << "defaultStartLayer=" << clean.defaultStartLayer << "\n";
    out << "stickyBaseSizeDip=" << clean.stickyBaseSizeDip << "\n";
    out << "stickyGapDip=" << clean.stickyGapDip << "\n";
    out << "gridSnap=" << static_cast<int>(clean.gridSnap) << "\n";
    out << "textureStrengthPct=" << clean.textureStrengthPct << "\n";
    out << "hideEditLayoutEntry=" << (clean.hideEditLayoutEntry ? 1 : 0) << "\n";
    out << "topBarHeightDip=" << clean.topBarHeightDip << "\n";
    out << "dockDisplayMode=" << static_cast<int>(clean.dockDisplayMode) << "\n";
    out << "dockAutoHide=" << (clean.dockDisplayMode != DockDisplayMode::AlwaysVisible ? 1 : 0) << "\n";
    out << "dockIconSizeDip=" << clean.dockIconSizeDip << "\n";
    out << "dockHideDelayMs=" << clean.dockHideDelayMs << "\n";
    out << "dockAvoidFullscreen=" << (clean.dockAvoidFullscreen ? 1 : 0) << "\n";
    out << "hotCornerTopLeft=" << static_cast<int>(clean.hotCornerTopLeft) << "\n";
    out << "hotCornerTopRight=" << static_cast<int>(clean.hotCornerTopRight) << "\n";
    out << "hotCornerDelayMs=" << clean.hotCornerDelayMs << "\n";
    out << "showDesktopThisPC=" << (clean.showDesktopThisPC ? 1 : 0) << "\n";
    out << "showDesktopRecycleBin=" << (clean.showDesktopRecycleBin ? 1 : 0) << "\n";
    if (!clean.fileManagerAppPath.empty()) {
        out << "fileManagerAppPath=" << WideToUtf8(clean.fileManagerAppPath) << "\n";
    }
    return true;
}

} // namespace PaperShell
