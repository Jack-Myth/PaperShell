#pragma once

#include "render/IconCache.h"
#include <windows.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

namespace PaperShell {

struct AppEntry {
    std::wstring id;          // Stable unique key for pinning (aumid or normalized shortcut path)
    std::wstring name;
    std::wstring nameLower;
    std::wstring groupName;   // Start Menu folder name (e.g., "常规", "Visual Studio", "系统与应用")
    std::wstring groupNameLower;
    std::wstring aumid;       // Set for AppsFolder / UWP apps
    std::wstring aumidLower;
    std::wstring shortcutPath;// Set for Start Menu .lnk shortcuts
    std::wstring shortcutPathLower;
    IconPixels icon;
};

using AppEntryPtr = std::shared_ptr<const AppEntry>;

// Asynchronously scans BOTH Start Menu folders/shortcuts (CommonPrograms + User Programs)
// and installed UWP/MSIX apps (FOLDERID_AppsFolder), returning zero-copy shared pointers.
class AppCatalog {
public:
    AppCatalog() = default;
    ~AppCatalog() { Shutdown(); }

    void StartAsyncScan(HWND notifyHwnd, UINT notifyMessage);
    void Shutdown();

    std::vector<AppEntryPtr> GetAppsSnapshot() const;
    std::vector<AppEntryPtr> Search(const std::wstring& query) const;
    AppEntryPtr FindById(const std::wstring& id) const;
    AppEntryPtr FindByHint(const std::wstring& keyword) const;

    static void SetFileManagerOverride(const std::wstring& path);
    static const std::wstring& GetFileManagerOverride();
    static bool HasValidFileManagerOverride();

    static void LaunchApp(const AppEntry& app);
    static void LaunchApp(const std::wstring& aumid);
    static void LaunchAppAsAdmin(const AppEntry& app);
    static void OpenShortcutLocation(const AppEntry& app);
    static void OpenContainingFolder(const std::wstring& filePath);
    static void LaunchFileExplorer(const std::wstring& targetDir = L"");
    static void LaunchExecutable(const std::wstring& path, const std::wstring& args = L"");

    bool IsReady() const { return ready_.load(); }

private:
    void ScanWorker(HWND notifyHwnd, UINT notifyMessage);
    void ScanStartMenuDir(
        const std::wstring& rootDir,
        const std::wstring& currentDir,
        const std::wstring& groupLabel,
        IWICImagingFactory* wic,
        std::vector<AppEntryPtr>& outApps,
        std::unordered_set<std::wstring>& seenNames
    );
    static std::wstring ToLower(const std::wstring& s);

    mutable std::mutex mutex_;
    std::vector<AppEntryPtr> apps_;
    std::atomic<bool> ready_{ false };
    std::atomic<bool> cancel_{ false };
    std::thread worker_;
};

} // namespace PaperShell
