#include "core/AppCatalog.h"

#include <knownfolders.h>
#include <propkey.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cwctype>
#include <unordered_set>

namespace PaperShell {

using Microsoft::WRL::ComPtr;

namespace {

std::wstring GetKnownFolderPath(REFKNOWNFOLDERID id) {
    PWSTR raw = nullptr;
    std::wstring res;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &raw)) && raw) {
        res = raw;
        CoTaskMemFree(raw);
    }
    return res;
}

bool EndsWithInsensitive(const std::wstring& str, const std::wstring& suffix) {
    if (str.size() < suffix.size()) return false;
    size_t offset = str.size() - suffix.size();
    for (size_t i = 0; i < suffix.size(); ++i) {
        if (std::towlower(str[offset + i]) != std::towlower(suffix[i])) return false;
    }
    return true;
}

bool LoadShellItemIcon(const std::wstring& path, IWICImagingFactory* wic, IconPixels& out) {
    return IconConverter::LoadHighResFileIcon(wic, path, 96, out);
}

} // namespace

std::wstring AppCatalog::ToLower(const std::wstring& s) {
    std::wstring out = s;
    for (auto& ch : out) {
        ch = static_cast<wchar_t>(std::towlower(ch));
    }
    return out;
}

void AppCatalog::StartAsyncScan(HWND notifyHwnd, UINT notifyMessage) {
    Shutdown();
    cancel_.store(false);
    ready_.store(false);
    worker_ = std::thread(&AppCatalog::ScanWorker, this, notifyHwnd, notifyMessage);
}

void AppCatalog::Shutdown() {
    cancel_.store(true);
    if (worker_.joinable()) {
        worker_.join();
    }
}

void AppCatalog::ScanStartMenuDir(
    const std::wstring& rootDir,
    const std::wstring& currentDir,
    const std::wstring& groupLabel,
    IWICImagingFactory* wic,
    std::vector<AppEntryPtr>& outApps,
    std::unordered_set<std::wstring>& seenNames
) {
    if (cancel_.load() || currentDir.empty()) return;

    std::wstring pattern = currentDir + L"\\*";
    WIN32_FIND_DATAW fd{};
    HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) return;

    do {
        if (cancel_.load()) break;
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;

        std::wstring fullPath = currentDir + L"\\" + fd.cFileName;

        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            // Skip Startup folder (not user-launched apps)
            if (_wcsicmp(fd.cFileName, L"Startup") == 0 || _wcsicmp(fd.cFileName, L"启动") == 0) {
                continue;
            }
            std::wstring subGroup = groupLabel.empty() ? std::wstring(fd.cFileName) : groupLabel;
            ScanStartMenuDir(rootDir, fullPath, subGroup, wic, outApps, seenNames);
        } else if (EndsWithInsensitive(fd.cFileName, L".lnk") || EndsWithInsensitive(fd.cFileName, L".url")) {
            std::wstring fileName(fd.cFileName);
            size_t dot = fileName.rfind(L'.');
            std::wstring displayName = (dot != std::wstring::npos) ? fileName.substr(0, dot) : fileName;

            // Skip noisy uninstaller / readme entries if they clutter Start Menu
            std::wstring lowerName = ToLower(displayName);
            if (lowerName.find(L"uninstall") != std::wstring::npos ||
                lowerName.find(L"卸载") != std::wstring::npos) {
                continue;
            }

            std::wstring grp = groupLabel.empty() ? L"常规快捷方式" : groupLabel;
            std::wstring dedupKey = grp + L"|" + lowerName;
            if (!seenNames.insert(dedupKey).second) {
                continue;
            }
            seenNames.insert(L"*|" + lowerName);

            std::wstring pathLower = ToLower(fullPath);
            auto entry = std::make_shared<AppEntry>();
            entry->id = L"lnk:" + pathLower;
            entry->name = displayName;
            entry->nameLower = std::move(lowerName);
            entry->groupName = grp;
            entry->groupNameLower = ToLower(grp);
            entry->shortcutPath = fullPath;
            entry->shortcutPathLower = std::move(pathLower);
            LoadShellItemIcon(fullPath, wic, entry->icon);

            outApps.push_back(std::move(entry));
        }
    } while (FindNextFileW(hFind, &fd));

    FindClose(hFind);
}

void AppCatalog::ScanWorker(HWND notifyHwnd, UINT notifyMessage) {
    HRESULT hrCo = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool shouldUninit = SUCCEEDED(hrCo);

    ComPtr<IWICImagingFactory> wic;
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));

    std::vector<AppEntryPtr> found;
    std::unordered_set<std::wstring> seenNames;

    // 1. Scan real Start Menu folders & shortcuts (both User and All-Users), deduplicating before icon extraction
    std::wstring userPrograms = GetKnownFolderPath(FOLDERID_Programs);
    std::wstring commonPrograms = GetKnownFolderPath(FOLDERID_CommonPrograms);

    ScanStartMenuDir(userPrograms, userPrograms, L"", wic.Get(), found, seenNames);
    ScanStartMenuDir(commonPrograms, commonPrograms, L"", wic.Get(), found, seenNames);

    // 2. Supplement with UWP / MSIX & System apps from FOLDERID_AppsFolder
    ComPtr<IShellItem> appsFolder;
    if (!cancel_.load() && SUCCEEDED(SHGetKnownFolderItem(FOLDERID_AppsFolder, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(&appsFolder)))) {
        ComPtr<IEnumShellItems> enumerator;
        if (SUCCEEDED(appsFolder->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(&enumerator)))) {
            ComPtr<IShellItem> item;
            ULONG fetched = 0;

            while (!cancel_.load() && enumerator->Next(1, &item, &fetched) == S_OK && fetched == 1) {
                PWSTR nameRaw = nullptr;
                PWSTR parseRaw = nullptr;
                std::wstring displayName;
                std::wstring aumid;

                if (SUCCEEDED(item->GetDisplayName(SIGDN_NORMALDISPLAY, &nameRaw)) && nameRaw) {
                    displayName = nameRaw;
                    CoTaskMemFree(nameRaw);
                }

                ComPtr<IShellItem2> item2;
                if (SUCCEEDED(item.As(&item2))) {
                    PWSTR aumidProp = nullptr;
                    if (SUCCEEDED(item2->GetString(PKEY_AppUserModel_ID, &aumidProp)) && aumidProp) {
                        aumid = aumidProp;
                        CoTaskMemFree(aumidProp);
                    }
                }
                if (aumid.empty() && SUCCEEDED(item->GetDisplayName(SIGDN_DESKTOPABSOLUTEPARSING, &parseRaw)) && parseRaw) {
                    aumid = parseRaw;
                    CoTaskMemFree(parseRaw);
                }

                if (!displayName.empty() && !aumid.empty()) {
                    std::wstring lowerName = ToLower(displayName);
                    if (seenNames.find(L"*|" + lowerName) == seenNames.end()) {
                        seenNames.insert(L"*|" + lowerName);

                        auto entry = std::make_shared<AppEntry>();
                        entry->id = L"app:" + aumid;
                        entry->name = displayName;
                        entry->nameLower = lowerName;
                        entry->groupName = L"系统与应用";
                        entry->groupNameLower = L"系统与应用";
                        entry->aumid = aumid;
                        entry->aumidLower = ToLower(aumid);

                        ComPtr<IShellItemImageFactory> imgFactory;
                        if (SUCCEEDED(item.As(&imgFactory))) {
                            HBITMAP hBmp = nullptr;
                            SIZE sz{ 96, 96 };
                            if (SUCCEEDED(imgFactory->GetImage(sz, SIIGBF_ICONONLY | SIIGBF_BIGGERSIZEOK, &hBmp)) && hBmp) {
                                IconConverter::HBitmapToPixels(hBmp, entry->icon);
                                DeleteObject(hBmp);
                                IconConverter::TrimJumboCornerPadding(entry->icon);
                                IconConverter::DownscalePixels(wic.Get(), entry->icon, 96);
                            } else if (SUCCEEDED(imgFactory->GetImage(sz, SIIGBF_RESIZETOFIT, &hBmp)) && hBmp) {
                                IconConverter::HBitmapToPixels(hBmp, entry->icon);
                                DeleteObject(hBmp);
                                IconConverter::TrimJumboCornerPadding(entry->icon);
                                IconConverter::DownscalePixels(wic.Get(), entry->icon, 96);
                            }
                        }
                        found.push_back(std::move(entry));
                    }
                }
                item.Reset();
            }
        }
    }

    // Sort by groupName first (with "常规快捷方式" and "系统与应用" at the top), then by display name
    auto groupRank = [](const std::wstring& g) -> int {
        if (g == L"常规快捷方式") return 0;
        if (g == L"系统与应用") return 1;
        return 2;
    };

    std::sort(found.begin(), found.end(), [&](const AppEntryPtr& a, const AppEntryPtr& b) {
        int ra = groupRank(a->groupName);
        int rb = groupRank(b->groupName);
        if (ra != rb) return ra < rb;
        if (a->groupName != b->groupName) {
            return CompareStringEx(
                LOCALE_NAME_USER_DEFAULT,
                LINGUISTIC_IGNORECASE | SORT_DIGITSASNUMBERS,
                a->groupName.c_str(), -1,
                b->groupName.c_str(), -1,
                nullptr, nullptr, 0
            ) == CSTR_LESS_THAN;
        }
        return CompareStringEx(
            LOCALE_NAME_USER_DEFAULT,
            LINGUISTIC_IGNORECASE | SORT_DIGITSASNUMBERS,
            a->name.c_str(), -1,
            b->name.c_str(), -1,
            nullptr, nullptr, 0
        ) == CSTR_LESS_THAN;
    });

    if (!cancel_.load()) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            apps_ = std::move(found);
        }
        ready_.store(true);

        if (notifyHwnd && IsWindow(notifyHwnd)) {
            PostMessageW(notifyHwnd, notifyMessage, 0, 0);
        }
    }

    if (shouldUninit) {
        CoUninitialize();
    }
}

std::vector<AppEntryPtr> AppCatalog::GetAppsSnapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return apps_;
}

std::vector<AppEntryPtr> AppCatalog::Search(const std::wstring& query) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (query.empty()) return apps_;

    std::wstring q = ToLower(query);
    std::vector<AppEntryPtr> prefixMatches;
    std::vector<AppEntryPtr> substrMatches;

    for (const auto& app : apps_) {
        size_t pos = app->nameLower.find(q);
        if (pos == 0) {
            prefixMatches.push_back(app);
        } else if (pos != std::wstring::npos) {
            substrMatches.push_back(app);
        } else if (app->groupNameLower.find(q) != std::wstring::npos) {
            substrMatches.push_back(app);
        }
    }

    prefixMatches.insert(prefixMatches.end(), substrMatches.begin(), substrMatches.end());
    return prefixMatches;
}

AppEntryPtr AppCatalog::FindById(const std::wstring& id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& app : apps_) {
        if (app->id == id) return app;
    }
    return nullptr;
}

AppEntryPtr AppCatalog::FindByHint(const std::wstring& keyword) const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::wstring q = ToLower(keyword);
    for (const auto& app : apps_) {
        if (app->nameLower.find(q) != std::wstring::npos ||
            app->aumidLower.find(q) != std::wstring::npos ||
            app->shortcutPathLower.find(q) != std::wstring::npos) {
            return app;
        }
    }
    return nullptr;
}

namespace {

std::wstring GetParentDir(const std::wstring& path) {
    size_t pos = path.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return {};
    return path.substr(0, pos);
}

std::wstring GetUserProfileDir() {
    wchar_t buf[MAX_PATH]{};
    if (GetEnvironmentVariableW(L"USERPROFILE", buf, ARRAYSIZE(buf)) > 0) {
        return std::wstring(buf);
    }
    return {};
}

// Reads the .lnk's configured "Start in" working directory (or falls back to target exe folder / USERPROFILE)
std::wstring ResolveShortcutWorkingDir(const std::wstring& lnkPath) {
    ComPtr<IShellLinkW> link;
    if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link)))) {
        ComPtr<IPersistFile> pf;
        if (SUCCEEDED(link.As(&pf)) && SUCCEEDED(pf->Load(lnkPath.c_str(), STGM_READ))) {
            wchar_t workDir[MAX_PATH * 2]{};
            if (SUCCEEDED(link->GetWorkingDirectory(workDir, ARRAYSIZE(workDir))) && workDir[0] != L'\0') {
                wchar_t expanded[MAX_PATH * 2]{};
                DWORD n = ExpandEnvironmentStringsW(workDir, expanded, ARRAYSIZE(expanded));
                if (n > 0 && n < ARRAYSIZE(expanded)) return std::wstring(expanded);
                return std::wstring(workDir);
            }
            wchar_t target[MAX_PATH * 2]{};
            if (SUCCEEDED(link->GetPath(target, ARRAYSIZE(target), nullptr, SLGP_RAWPATH)) && target[0] != L'\0') {
                std::wstring parent = GetParentDir(target);
                if (!parent.empty()) return parent;
            }
        }
    }
    return GetUserProfileDir();
}

// Resolves a .lnk target executable path when available (used when forwarding folder args to a custom file manager)
std::wstring ResolveShortcutTargetPath(const std::wstring& lnkPath) {
    if (!EndsWithInsensitive(lnkPath, L".lnk")) return {};
    ComPtr<IShellLinkW> link;
    if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link)))) {
        ComPtr<IPersistFile> pf;
        if (SUCCEEDED(link.As(&pf)) && SUCCEEDED(pf->Load(lnkPath.c_str(), STGM_READ))) {
            wchar_t target[MAX_PATH * 2]{};
            if (SUCCEEDED(link->GetPath(target, ARRAYSIZE(target), nullptr, SLGP_RAWPATH)) && target[0] != L'\0') {
                wchar_t expanded[MAX_PATH * 2]{};
                DWORD n = ExpandEnvironmentStringsW(target, expanded, ARRAYSIZE(expanded));
                if (n > 0 && n < ARRAYSIZE(expanded)) return std::wstring(expanded);
                return std::wstring(target);
            }
        }
    }
    return {};
}

std::wstring gFileManagerOverride;

} // namespace

void AppCatalog::SetFileManagerOverride(const std::wstring& path) {
    gFileManagerOverride = path;
}

const std::wstring& AppCatalog::GetFileManagerOverride() {
    return gFileManagerOverride;
}

bool AppCatalog::HasValidFileManagerOverride() {
    if (gFileManagerOverride.empty()) return false;
    return GetFileAttributesW(gFileManagerOverride.c_str()) != INVALID_FILE_ATTRIBUTES;
}

void AppCatalog::LaunchApp(const AppEntry& app) {
    // 1. Launch real Start Menu .lnk/.url shortcuts directly via ShellExecuteExW so arguments,
    //    profile flags, and "Start in" working directory match Explorer 100%.
    if (!app.shortcutPath.empty()) {
        std::wstring workDir = ResolveShortcutWorkingDir(app.shortcutPath);
        SHELLEXECUTEINFOW sei{};
        sei.cbSize = sizeof(sei);
        sei.fMask = SEE_MASK_FLAG_NO_UI;
        sei.lpVerb = L"open";
        sei.lpFile = app.shortcutPath.c_str();
        sei.lpDirectory = workDir.empty() ? nullptr : workDir.c_str();
        sei.nShow = SW_SHOWNORMAL;
        ShellExecuteExW(&sei);
        return;
    }

    // 2. UWP / MSIX / AppsFolder items
    if (!app.aumid.empty()) {
        LaunchApp(app.aumid);
    }
}

void AppCatalog::LaunchApp(const std::wstring& aumid) {
    if (aumid.empty()) return;

    // Launch via AppsFolder PIDL (exact same path Explorer uses!)
    ComPtr<IShellItem> appsFolder;
    if (SUCCEEDED(SHGetKnownFolderItem(FOLDERID_AppsFolder, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(&appsFolder)))) {
        ComPtr<IShellItem> targetItem;
        if (SUCCEEDED(SHCreateItemFromRelativeName(appsFolder.Get(), aumid.c_str(), nullptr, IID_PPV_ARGS(&targetItem)))) {
            PIDLIST_ABSOLUTE pidl = nullptr;
            if (SUCCEEDED(SHGetIDListFromObject(targetItem.Get(), &pidl)) && pidl) {
                std::wstring userDir = GetUserProfileDir();
                SHELLEXECUTEINFOW sei{};
                sei.cbSize = sizeof(sei);
                sei.fMask = SEE_MASK_IDLIST | SEE_MASK_FLAG_NO_UI;
                sei.lpIDList = pidl;
                sei.lpDirectory = userDir.empty() ? nullptr : userDir.c_str();
                sei.nShow = SW_SHOWNORMAL;
                BOOL ok = ShellExecuteExW(&sei);
                CoTaskMemFree(pidl);
                if (ok) return;
            }
        }
    }

    // Fallback to IApplicationActivationManager
    ComPtr<IApplicationActivationManager> aam;
    if (SUCCEEDED(CoCreateInstance(CLSID_ApplicationActivationManager, nullptr, CLSCTX_LOCAL_SERVER, IID_PPV_ARGS(&aam)))) {
        DWORD pid = 0;
        if (SUCCEEDED(aam->ActivateApplication(aumid.c_str(), nullptr, AO_NONE, &pid))) {
            return;
        }
    }

    std::wstring target = L"shell:AppsFolder\\" + aumid;
    ShellExecuteW(nullptr, L"open", L"explorer.exe", target.c_str(), nullptr, SW_SHOWNORMAL);
}

void AppCatalog::LaunchAppAsAdmin(const AppEntry& app) {
    if (!app.shortcutPath.empty()) {
        std::wstring workDir = ResolveShortcutWorkingDir(app.shortcutPath);
        SHELLEXECUTEINFOW sei{};
        sei.cbSize = sizeof(sei);
        sei.fMask = SEE_MASK_FLAG_NO_UI;
        sei.lpVerb = L"runas";
        sei.lpFile = app.shortcutPath.c_str();
        sei.lpDirectory = workDir.empty() ? nullptr : workDir.c_str();
        sei.nShow = SW_SHOWNORMAL;
        ShellExecuteExW(&sei);
        return;
    }

    if (!app.aumid.empty()) {
        ComPtr<IShellItem> appsFolder;
        if (SUCCEEDED(SHGetKnownFolderItem(FOLDERID_AppsFolder, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(&appsFolder)))) {
            ComPtr<IShellItem> targetItem;
            if (SUCCEEDED(SHCreateItemFromRelativeName(appsFolder.Get(), app.aumid.c_str(), nullptr, IID_PPV_ARGS(&targetItem)))) {
                PIDLIST_ABSOLUTE pidl = nullptr;
                if (SUCCEEDED(SHGetIDListFromObject(targetItem.Get(), &pidl)) && pidl) {
                    std::wstring userDir = GetUserProfileDir();
                    SHELLEXECUTEINFOW sei{};
                    sei.cbSize = sizeof(sei);
                    sei.fMask = SEE_MASK_IDLIST | SEE_MASK_FLAG_NO_UI;
                    sei.lpVerb = L"runas";
                    sei.lpIDList = pidl;
                    sei.lpDirectory = userDir.empty() ? nullptr : userDir.c_str();
                    sei.nShow = SW_SHOWNORMAL;
                    BOOL ok = ShellExecuteExW(&sei);
                    CoTaskMemFree(pidl);
                    if (ok) return;
                }
            }
        }
        // Fallback to normal activation if app does not support elevation
        LaunchApp(app.aumid);
    }
}

void AppCatalog::OpenShortcutLocation(const AppEntry& app) {
    if (app.shortcutPath.empty()) return;
    OpenContainingFolder(app.shortcutPath);
}

void AppCatalog::OpenContainingFolder(const std::wstring& filePath) {
    if (filePath.empty()) return;
    if (HasValidFileManagerOverride()) {
        std::wstring parent = GetParentDir(filePath);
        if (!parent.empty()) {
            LaunchFileExplorer(parent);
            return;
        }
    }
    std::wstring args = L"/select,\"" + filePath + L"\"";
    ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
}

void AppCatalog::LaunchFileExplorer(const std::wstring& targetDir) {
    if (HasValidFileManagerOverride()) {
        std::wstring launchPath = gFileManagerOverride;
        std::wstring workDir;
        if (EndsWithInsensitive(launchPath, L".lnk")) {
            workDir = ResolveShortcutWorkingDir(launchPath);
            if (!targetDir.empty()) {
                std::wstring resolvedExe = ResolveShortcutTargetPath(launchPath);
                if (!resolvedExe.empty() && GetFileAttributesW(resolvedExe.c_str()) != INVALID_FILE_ATTRIBUTES) {
                    launchPath = resolvedExe;
                }
            }
        } else {
            workDir = GetParentDir(launchPath);
        }
        if (workDir.empty()) workDir = GetUserProfileDir();

        std::wstring args;
        if (!targetDir.empty()) {
            args = L"\"" + targetDir + L"\"";
        }
        ShellExecuteW(
            nullptr,
            L"open",
            launchPath.c_str(),
            args.empty() ? nullptr : args.c_str(),
            workDir.empty() ? nullptr : workDir.c_str(),
            SW_SHOWNORMAL
        );
        return;
    }

    if (!targetDir.empty()) {
        std::wstring args = L"\"" + targetDir + L"\"";
        ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), targetDir.c_str(), SW_SHOWNORMAL);
        return;
    }

    std::wstring userDir = GetUserProfileDir();
    ShellExecuteW(nullptr, L"open", L"explorer.exe", L"shell:MyComputerFolder", userDir.empty() ? nullptr : userDir.c_str(), SW_SHOWNORMAL);
}

void AppCatalog::LaunchExecutable(const std::wstring& path, const std::wstring& args) {
    std::wstring dir = GetParentDir(path);
    if (dir.empty()) dir = GetUserProfileDir();
    ShellExecuteW(
        nullptr,
        L"open",
        path.c_str(),
        args.empty() ? nullptr : args.c_str(),
        dir.empty() ? nullptr : dir.c_str(),
        SW_SHOWNORMAL
    );
}

} // namespace PaperShell
