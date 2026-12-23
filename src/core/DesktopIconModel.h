#pragma once

#include "render/IconCache.h"

#include <windows.h>

#include <atomic>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace PaperShell {

enum class VirtualDesktopKind {
    None = 0,
    ThisPC = 1,
    RecycleBin = 2
};

struct DesktopItem {
    std::wstring key;
    std::wstring displayName;
    std::wstring fullPath;
    VirtualDesktopKind virtualKind = VirtualDesktopKind::None;
    bool isDirectory = false;
    bool isCommonDesktop = false;
    int gridCol = 0;
    int gridRow = 0;
    bool selected = false;
    bool isCut = false;
    IconPixelsPtr icon;
};

// Manages merged User + Public desktop files, virtual This PC & Recycle Bin entries,
// live directory change watching, grid layout persistence, clipboard CF_HDROP ops, and file actions.
class DesktopIconModel {
public:
    DesktopIconModel() = default;
    ~DesktopIconModel() { Shutdown(); }

    bool Initialize(IWICImagingFactory* wic, HWND notifyHwnd, UINT notifyMsg);
    void Shutdown();

    void Refresh(int maxRows);
    void RefreshRecycleBinIcon();
    void SetDesktopOptions(const std::wstring& fileManagerPath, bool showThisPC, bool showRecycleBin);

    std::vector<DesktopItem>& Items() { return items_; }
    const std::vector<DesktopItem>& Items() const { return items_; }

    const std::wstring& UserDesktopDir() const { return userDesktopDir_; }
    const std::wstring& PublicDesktopDir() const { return publicDesktopDir_; }

    // Selection & layout
    void ClearSelection();
    std::vector<size_t> GetSelectedIndices() const;
    int FindByKey(const std::wstring& key) const;
    void MoveSelectedToDelta(int dCol, int dRow, int maxCols, int maxRows);
    void AutoArrange(int maxRows);
    void SaveLayout() const;

    // Clipboard & file operations
    bool CopySelectedToClipboard(HWND owner, bool cut);
    bool CanPasteFromClipboard() const;
    bool PasteFromClipboard(HWND owner);

    void OpenItem(const DesktopItem& item) const;
    void OpenSelected() const;
    bool CanRunAsAdmin(const DesktopItem& item) const;
    void RunAsAdmin(const DesktopItem& item) const;
    bool DeleteSelected(HWND owner, bool permanent);
    bool EmptyRecycleBin(HWND owner);
    int RenameItem(size_t idx, const std::wstring& newDisplayName, int maxRows);
    void ShowProperties(HWND owner, const DesktopItem& item) const;
    void OpenFileLocation(const DesktopItem& item) const;
    int CreateNewItem(bool isFolder, int prefCol, int prefRow, int maxRows);

private:
    struct GridPos {
        int col = 0;
        int row = 0;
    };

    struct CachedIcon {
        FILETIME writeTime{};
        IconPixelsPtr pixels;
    };

    void LoadLayout();
    void WatcherThreadProc(HWND notifyHwnd, UINT notifyMsg);
    void ScanDirectory(const std::wstring& dir, bool isCommon, std::vector<DesktopItem>& outItems);
    void LoadVirtualItemIcon(VirtualDesktopKind kind, IconPixels& outPixels);
    static std::wstring GetLayoutFilePath();
    static std::wstring ToLower(const std::wstring& s);
    static bool IsShortcutExt(const std::wstring& path);
    static bool IsSlotOccupied(const std::vector<DesktopItem>& items, int col, int row, int skipIdx = -1);
    static GridPos FindFirstFreeSlot(const std::vector<DesktopItem>& items, int maxRows, int startCol = 0, int startRow = 0);

    IWICImagingFactory* wic_ = nullptr;
    std::wstring userDesktopDir_;
    std::wstring publicDesktopDir_;
    std::wstring fileManagerAppPath_;
    bool showThisPC_ = true;
    bool showRecycleBin_ = true;

    std::vector<DesktopItem> items_;
    std::unordered_map<std::wstring, GridPos> savedLayout_;
    std::unordered_map<std::wstring, CachedIcon> iconCache_;
    IconPixelsPtr cachedThisPcIcon_;
    std::wstring cachedThisPcPath_;
    IconPixelsPtr cachedRecycleBinIcon_;

    HANDLE stopEvent_ = nullptr;
    std::thread watcherThread_;
    std::atomic<bool> stopping_{ false };
};

} // namespace PaperShell
