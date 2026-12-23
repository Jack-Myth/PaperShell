#include "core/StartPinsStore.h"
#include "render/PaperTheme.h"

#include <windows.h>
#include <knownfolders.h>
#include <shlobj.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <fstream>
#include <sstream>

namespace PaperShell {

namespace {

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string SanitizeTsvField(const std::wstring& w) {
    std::string s = WideToUtf8(w);
    for (char& ch : s) {
        if (ch == '\t' || ch == '\r' || ch == '\n') ch = ' ';
    }
    return s;
}

StickySize ParseStickySize(const std::string& s) {
    try {
        int v = std::stoi(s);
        switch (v) {
        case 2: return StickySize::Wide;
        case 3: return StickySize::SmallSquare;
        case 4: return StickySize::HalfWide;
        case 1:
        default: return StickySize::Square;
        }
    } catch (...) {
        return StickySize::Square;
    }
}

} // namespace

std::wstring StartPinsStore::GetConfigFilePath() {
    PWSTR appData = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, KF_FLAG_CREATE, nullptr, &appData)) && appData) {
        dir = std::wstring(appData) + L"\\PaperShell";
        CoTaskMemFree(appData);
        CreateDirectoryW(dir.c_str(), nullptr);
        return dir + L"\\start_pins.tsv";
    }
    return L"start_pins.tsv";
}

bool StartPinsStore::RectsOverlap(int x1, int y1, int w1, int h1, int x2, int y2, int w2, int h2) {
    return x1 < x2 + w2 && x1 + w1 > x2 && y1 < y2 + h2 && y1 + h1 > y2;
}

bool StartPinsStore::Load() {
    pins_.clear();
    loadedFromDisk_ = false;

    std::wstring path = GetConfigFilePath();
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) return false;

    loadedFromDisk_ = true;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;

        std::vector<std::string> cols;
        size_t start = 0;
        while (true) {
            size_t tab = line.find('\t', start);
            if (tab == std::string::npos) {
                cols.push_back(line.substr(start));
                break;
            }
            cols.push_back(line.substr(start, tab - start));
            start = tab + 1;
        }
        if (cols.empty() || cols[0].empty()) continue;

        auto colAt = [&](size_t idx) -> const std::string& {
            static const std::string kEmpty;
            return idx < cols.size() ? cols[idx] : kEmpty;
        };

        PinnedStickyItem item;
        item.appId = Utf8ToWide(colAt(0));
        item.size = ParseStickySize(colAt(1));

        int col = 0;
        try {
            col = colAt(2).empty() ? PaperTheme::DefaultStickyColorFor(item.appId) : std::stoi(colAt(2));
        } catch (...) {
            col = 0;
        }
        item.colorIndex = std::clamp(col, 0, static_cast<int>(PaperTheme::StickyPalette.size()) - 1);

        if (!colAt(3).empty() && !colAt(4).empty()) {
            try {
                item.gridX = std::max(0, std::stoi(colAt(3)));
                item.gridY = std::max(0, std::stoi(colAt(4)));
            } catch (...) {
                item.gridX = -1;
                item.gridY = -1;
            }
        }

        // Extended v5 columns (optional, backward-compatible with v4 5-column TSV)
        if (!colAt(5).empty()) {
            try {
                item.visualMode = (std::stoi(colAt(5)) == 1) ? StickyVisualMode::FullImage : StickyVisualMode::Icon;
            } catch (...) {}
        }
        if (!colAt(6).empty()) {
            item.customImagePath = Utf8ToWide(colAt(6));
        }
        if (!colAt(7).empty()) {
            try {
                item.showText = (std::stoi(colAt(7)) != 0);
            } catch (...) {}
        }
        if (!colAt(8).empty()) {
            item.customLabel = Utf8ToWide(colAt(8));
        }
        if (!colAt(9).empty()) {
            item.fontFamily = Utf8ToWide(colAt(9));
        }
        if (!colAt(10).empty()) {
            try {
                int fs = std::stoi(colAt(10));
                item.fontSizeDip = (fs <= 0) ? 0 : std::clamp(fs, 9, 32);
            } catch (...) {}
        }
        if (!colAt(11).empty()) {
            try {
                item.textPos = (std::stoi(colAt(11)) == 1) ? StickyTextPos::BottomLeft : StickyTextPos::Default;
            } catch (...) {}
        }

        if (!item.appId.empty() && !IsPinned(item.appId)) {
            pins_.push_back(std::move(item));
        }
    }
    return true;
}

bool StartPinsStore::Save() const {
    std::wstring path = GetConfigFilePath();
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) return false;

    for (const auto& p : pins_) {
        out << SanitizeTsvField(p.appId) << '\t'
            << static_cast<int>(p.size) << '\t'
            << p.colorIndex << '\t'
            << p.gridX << '\t'
            << p.gridY << '\t'
            << static_cast<int>(p.visualMode) << '\t'
            << SanitizeTsvField(p.customImagePath) << '\t'
            << (p.showText ? 1 : 0) << '\t'
            << SanitizeTsvField(p.customLabel) << '\t'
            << SanitizeTsvField(p.fontFamily) << '\t'
            << p.fontSizeDip << '\t'
            << static_cast<int>(p.textPos) << '\n';
    }
    return true;
}

bool StartPinsStore::HasCollision(int x, int y, int spanW, int spanH, const std::wstring& excludeAppId) const {
    for (const auto& p : pins_) {
        if (p.appId == excludeAppId || p.gridX < 0 || p.gridY < 0) continue;
        if (RectsOverlap(x, y, spanW, spanH, p.gridX, p.gridY, p.SpanCols(), p.SpanRows())) {
            return true;
        }
    }
    return false;
}

bool StartPinsStore::FindNearestFreeSpot(
    int wantX,
    int wantY,
    int spanW,
    int spanH,
    int maxGridCols,
    int snapStep,
    const std::wstring& excludeAppId,
    int& outX,
    int& outY
) const {
    snapStep = std::max(1, snapStep);
    int maxX = std::max(0, maxGridCols - spanW);
    wantX = std::clamp((wantX / snapStep) * snapStep, 0, maxX);
    wantY = std::max(0, (wantY / snapStep) * snapStep);

    if (!HasCollision(wantX, wantY, spanW, spanH, excludeAppId)) {
        outX = wantX;
        outY = wantY;
        return true;
    }

    int bestX = wantX;
    int bestY = wantY;
    int bestDistSq = INT_MAX;
    bool found = false;

    int searchMaxY = wantY + 48;
    for (int y = 0; y <= searchMaxY; y += snapStep) {
        for (int x = 0; x <= maxX; x += snapStep) {
            if (!HasCollision(x, y, spanW, spanH, excludeAppId)) {
                int dx = x - wantX;
                int dy = y - wantY;
                int d2 = dx * dx + dy * dy;
                if (d2 < bestDistSq) {
                    bestDistSq = d2;
                    bestX = x;
                    bestY = y;
                    found = true;
                }
            }
        }
    }

    if (found) {
        outX = bestX;
        outY = bestY;
        return true;
    }
    outX = 0;
    outY = searchMaxY + 4;
    return true;
}

void StartPinsStore::AssignMissingPositions(int maxGridCols) {
    maxGridCols = std::max(8, maxGridCols);
    bool changed = false;

    for (auto& p : pins_) {
        if (p.gridX < 0 || p.gridY < 0) {
            int fx = 0, fy = 0;
            int step = std::min(p.SpanCols(), p.SpanRows());
            FindNearestFreeSpot(0, 0, p.SpanCols(), p.SpanRows(), maxGridCols, step, p.appId, fx, fy);
            p.gridX = fx;
            p.gridY = fy;
            changed = true;
        }
    }
    if (changed) {
        Save();
    }
}

void StartPinsStore::EnsureDefaultsIfEmpty(const AppCatalog& catalog, int maxGridCols) {
    if (loadedFromDisk_ || !pins_.empty() || !catalog.IsReady()) return;

    struct DefaultSeed {
        const wchar_t* keyword;
        StickySize size;
        int colorIdx;
    };

    const DefaultSeed seeds[] = {
        { L"edge",        StickySize::Wide,   1 },
        { L"terminal",    StickySize::Wide,   2 },
        { L"explorer",    StickySize::Square, 0 },
        { L"文件资源管理器", StickySize::Square, 0 },
        { L"设置",        StickySize::Square, 3 },
        { L"settings",    StickySize::Square, 3 },
        { L"记事本",      StickySize::Square, 5 },
        { L"notepad",     StickySize::Square, 5 },
        { L"计算器",      StickySize::Square, 4 },
        { L"calculator",  StickySize::Square, 4 },
        { L"画图",        StickySize::Square, 0 },
        { L"paint",       StickySize::Square, 0 },
        { L"visual studio", StickySize::Wide, 3 },
        { L"code",        StickySize::Wide,   1 },
    };

    for (const auto& s : seeds) {
        if (pins_.size() >= 8) break;
        if (auto app = catalog.FindByHint(s.keyword)) {
            if (!IsPinned(app->id)) {
                PinnedStickyItem item;
                item.appId = app->id;
                item.size = s.size;
                item.colorIndex = s.colorIdx;
                pins_.push_back(std::move(item));
            }
        }
    }

    if (pins_.size() < 6) {
        auto all = catalog.GetAppsSnapshot();
        for (const auto& app : all) {
            if (pins_.size() >= 8) break;
            if (!IsPinned(app->id)) {
                PinnedStickyItem item;
                item.appId = app->id;
                item.size = (pins_.size() % 3 == 0) ? StickySize::Wide : StickySize::Square;
                item.colorIndex = static_cast<int>(pins_.size() % PaperTheme::StickyPalette.size());
                pins_.push_back(std::move(item));
            }
        }
    }

    if (!pins_.empty()) {
        AssignMissingPositions(maxGridCols);
        Save();
        loadedFromDisk_ = true;
    }
}

const PinnedStickyItem* StartPinsStore::FindPin(const std::wstring& appId) const {
    for (const auto& p : pins_) {
        if (p.appId == appId) return &p;
    }
    return nullptr;
}

bool StartPinsStore::IsPinned(const std::wstring& appId) const {
    return FindPin(appId) != nullptr;
}

void StartPinsStore::PinApp(const std::wstring& appId, StickySize size, int colorIndex, int maxGridCols) {
    if (appId.empty()) return;
    colorIndex = std::clamp(colorIndex, 0, static_cast<int>(PaperTheme::StickyPalette.size()) - 1);

    for (auto& p : pins_) {
        if (p.appId == appId) {
            p.size = size;
            p.colorIndex = colorIndex;
            int maxX = std::max(0, maxGridCols - p.SpanCols());
            p.gridX = std::clamp(p.gridX, 0, maxX);
            if (HasCollision(p.gridX, p.gridY, p.SpanCols(), p.SpanRows(), p.appId)) {
                int fx = p.gridX, fy = p.gridY;
                FindNearestFreeSpot(p.gridX, p.gridY, p.SpanCols(), p.SpanRows(), maxGridCols, 1, p.appId, fx, fy);
                p.gridX = fx;
                p.gridY = fy;
            }
            Save();
            return;
        }
    }

    PinnedStickyItem item;
    item.appId = appId;
    item.size = size;
    item.colorIndex = colorIndex;
    int fx = 0, fy = 0;
    int step = std::min(item.SpanCols(), item.SpanRows());
    FindNearestFreeSpot(0, 0, item.SpanCols(), item.SpanRows(), std::max(8, maxGridCols), step, appId, fx, fy);
    item.gridX = fx;
    item.gridY = fy;
    pins_.push_back(std::move(item));
    Save();
}

void StartPinsStore::UnpinApp(const std::wstring& appId) {
    auto it = std::remove_if(pins_.begin(), pins_.end(), [&](const PinnedStickyItem& p) {
        return p.appId == appId;
    });
    if (it != pins_.end()) {
        pins_.erase(it, pins_.end());
        Save();
    }
}

void StartPinsStore::SetPinSize(const std::wstring& appId, StickySize size, int maxGridCols) {
    for (auto& p : pins_) {
        if (p.appId == appId) {
            p.size = size;
            int maxX = std::max(0, maxGridCols - p.SpanCols());
            p.gridX = std::clamp(p.gridX, 0, maxX);
            if (HasCollision(p.gridX, p.gridY, p.SpanCols(), p.SpanRows(), p.appId)) {
                int fx = p.gridX, fy = p.gridY;
                FindNearestFreeSpot(p.gridX, p.gridY, p.SpanCols(), p.SpanRows(), maxGridCols, 1, p.appId, fx, fy);
                p.gridX = fx;
                p.gridY = fy;
            }
            Save();
            return;
        }
    }
}

void StartPinsStore::SetPinColor(const std::wstring& appId, int colorIndex) {
    colorIndex = std::clamp(colorIndex, 0, static_cast<int>(PaperTheme::StickyPalette.size()) - 1);
    for (auto& p : pins_) {
        if (p.appId == appId) {
            p.colorIndex = colorIndex;
            Save();
            return;
        }
    }
}

bool StartPinsStore::UpdatePin(const PinnedStickyItem& updated, int maxGridCols) {
    for (auto& p : pins_) {
        if (p.appId == updated.appId) {
            bool sizeChanged = (p.size != updated.size);
            p.size = updated.size;
            p.colorIndex = std::clamp(updated.colorIndex, 0, static_cast<int>(PaperTheme::StickyPalette.size()) - 1);
            p.visualMode = updated.visualMode;
            p.customImagePath = updated.customImagePath;
            p.showText = updated.showText;
            p.customLabel = updated.customLabel;
            p.fontFamily = updated.fontFamily;
            p.fontSizeDip = (updated.fontSizeDip <= 0) ? 0 : std::clamp(updated.fontSizeDip, 9, 32);
            p.textPos = updated.textPos;

            if (sizeChanged) {
                int maxX = std::max(0, maxGridCols - p.SpanCols());
                p.gridX = std::clamp(p.gridX, 0, maxX);
                if (HasCollision(p.gridX, p.gridY, p.SpanCols(), p.SpanRows(), p.appId)) {
                    int fx = p.gridX, fy = p.gridY;
                    FindNearestFreeSpot(p.gridX, p.gridY, p.SpanCols(), p.SpanRows(), maxGridCols, 1, p.appId, fx, fy);
                    p.gridX = fx;
                    p.gridY = fy;
                }
            }
            Save();
            return true;
        }
    }
    return false;
}

bool StartPinsStore::MovePinToGrid(const std::wstring& appId, int targetX, int targetY, int maxGridCols, int snapStep) {
    PinnedStickyItem* moved = nullptr;
    for (auto& p : pins_) {
        if (p.appId == appId) {
            moved = &p;
            break;
        }
    }
    if (!moved) return false;

    snapStep = std::max(1, snapStep);
    int maxX = std::max(0, maxGridCols - moved->SpanCols());
    int gx = std::clamp(targetX, 0, maxX);
    int gy = std::max(0, targetY);

    if (!HasCollision(gx, gy, moved->SpanCols(), moved->SpanRows(), moved->appId)) {
        moved->gridX = gx;
        moved->gridY = gy;
        Save();
        return true;
    }

    // Check if colliding with exactly one note of compatible swap -> swap smoothly!
    PinnedStickyItem* singleHit = nullptr;
    int hitCount = 0;
    for (auto& other : pins_) {
        if (other.appId == moved->appId || other.gridX < 0 || other.gridY < 0) continue;
        if (RectsOverlap(gx, gy, moved->SpanCols(), moved->SpanRows(), other.gridX, other.gridY, other.SpanCols(), other.SpanRows())) {
            singleHit = &other;
            ++hitCount;
        }
    }

    if (hitCount == 1 && singleHit) {
        int oldX = moved->gridX;
        int oldY = moved->gridY;
        int otherOldX = singleHit->gridX;
        int otherOldY = singleHit->gridY;

        int swapOtherX = std::clamp(oldX, 0, std::max(0, maxGridCols - singleHit->SpanCols()));
        int swapMovedX = std::clamp(otherOldX, 0, maxX);

        // Temporarily test clean swap
        moved->gridX = -1;
        singleHit->gridX = -1;
        bool okSwap = !HasCollision(swapMovedX, otherOldY, moved->SpanCols(), moved->SpanRows(), L"") &&
                      !HasCollision(swapOtherX, oldY, singleHit->SpanCols(), singleHit->SpanRows(), L"") &&
                      !RectsOverlap(swapMovedX, otherOldY, moved->SpanCols(), moved->SpanRows(),
                                    swapOtherX, oldY, singleHit->SpanCols(), singleHit->SpanRows());
        if (okSwap) {
            moved->gridX = swapMovedX;
            moved->gridY = otherOldY;
            singleHit->gridX = swapOtherX;
            singleHit->gridY = oldY;
            Save();
            return true;
        }
        moved->gridX = oldX;
        moved->gridY = oldY;
        singleHit->gridX = otherOldX;
        singleHit->gridY = otherOldY;
    }

    // Otherwise snap cleanly to the nearest non-overlapping fine-grid cell
    int fx = gx, fy = gy;
    FindNearestFreeSpot(gx, gy, moved->SpanCols(), moved->SpanRows(), maxGridCols, snapStep, moved->appId, fx, fy);
    moved->gridX = fx;
    moved->gridY = fy;
    Save();
    return true;
}

} // namespace PaperShell
