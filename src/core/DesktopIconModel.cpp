#include "core/DesktopIconModel.h"
#include "core/AppCatalog.h"
#include "core/ShellSettings.h"

#include <knownfolders.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <algorithm>
#include <cstring>
#include <cwctype>
#include <fstream>
#include <unordered_set>

namespace PaperShell {

namespace {

std::wstring GetKnownFolder(REFKNOWNFOLDERID id) {
    PWSTR raw = nullptr;
    std::wstring out;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &raw)) && raw) {
        out = raw;
        CoTaskMemFree(raw);
    }
    return out;
}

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

bool EndsWithNoCase(const std::wstring& s, const wchar_t* suffix) {
    size_t slen = wcslen(suffix);
    if (s.size() < slen) return false;
    size_t off = s.size() - slen;
    for (size_t i = 0; i < slen; ++i) {
        if (std::towlower(s[off + i]) != std::towlower(suffix[i])) return false;
    }
    return true;
}

std::wstring StripExtension(const std::wstring& name) {
    size_t dot = name.rfind(L'.');
    if (dot != std::wstring::npos && dot > 0) return name.substr(0, dot);
    return name;
}

std::wstring GetExtension(const std::wstring& name) {
    size_t dot = name.rfind(L'.');
    if (dot != std::wstring::npos && dot > 0) return name.substr(dot);
    return {};
}

std::wstring GetParentDir(const std::wstring& path) {
    size_t pos = path.find_last_of(L"\\/");
    return (pos != std::wstring::npos) ? path.substr(0, pos) : std::wstring{};
}

} // namespace

std::wstring DesktopIconModel::ToLower(const std::wstring& s) {
    std::wstring out = s;
    for (auto& ch : out) ch = static_cast<wchar_t>(std::towlower(ch));
    return out;
}

bool DesktopIconModel::IsShortcutExt(const std::wstring& path) {
    return EndsWithNoCase(path, L".lnk") || EndsWithNoCase(path, L".url");
}

std::wstring DesktopIconModel::GetLayoutFilePath() {
    return ShellSettings::GetConfigDir() + L"\\desktop_layout.tsv";
}

bool DesktopIconModel::Initialize(IWICImagingFactory* wic, HWND notifyHwnd, UINT notifyMsg) {
    Shutdown();
    wic_ = wic;
    userDesktopDir_ = GetKnownFolder(FOLDERID_Desktop);
    publicDesktopDir_ = GetKnownFolder(FOLDERID_PublicDesktop);

    LoadLayout();

    stopping_.store(false);
    stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (stopEvent_ && notifyHwnd && (!userDesktopDir_.empty() || !publicDesktopDir_.empty())) {
        watcherThread_ = std::thread(&DesktopIconModel::WatcherThreadProc, this, notifyHwnd, notifyMsg);
    }
    return true;
}

void DesktopIconModel::Shutdown() {
    stopping_.store(true);
    if (stopEvent_) {
        SetEvent(stopEvent_);
    }
    if (watcherThread_.joinable()) {
        watcherThread_.join();
    }
    if (stopEvent_) {
        CloseHandle(stopEvent_);
        stopEvent_ = nullptr;
    }
    items_.clear();
    iconCache_.clear();
    cachedThisPcIcon_.reset();
    cachedThisPcPath_.clear();
    cachedRecycleBinIcon_.reset();
}

void DesktopIconModel::WatcherThreadProc(HWND notifyHwnd, UINT notifyMsg) {
    constexpr DWORD kFilter = FILE_NOTIFY_CHANGE_FILE_NAME |
                              FILE_NOTIFY_CHANGE_DIR_NAME |
                              FILE_NOTIFY_CHANGE_ATTRIBUTES |
                              FILE_NOTIFY_CHANGE_LAST_WRITE;

    HANDLE handles[3]{};
    DWORD count = 0;
    handles[count++] = stopEvent_;

    HANDLE hUser = INVALID_HANDLE_VALUE;
    HANDLE hPublic = INVALID_HANDLE_VALUE;

    if (!userDesktopDir_.empty()) {
        hUser = FindFirstChangeNotificationW(userDesktopDir_.c_str(), FALSE, kFilter);
        if (hUser != INVALID_HANDLE_VALUE) handles[count++] = hUser;
    }
    if (!publicDesktopDir_.empty()) {
        hPublic = FindFirstChangeNotificationW(publicDesktopDir_.c_str(), FALSE, kFilter);
        if (hPublic != INVALID_HANDLE_VALUE) handles[count++] = hPublic;
    }

    while (!stopping_.load() && count > 1) {
        DWORD wr = WaitForMultipleObjects(count, handles, FALSE, INFINITE);
        if (wr == WAIT_OBJECT_0 || wr == WAIT_FAILED || stopping_.load()) {
            break;
        }
        DWORD idx = wr - WAIT_OBJECT_0;
        if (idx < count) {
            if (notifyHwnd && IsWindow(notifyHwnd)) {
                PostMessageW(notifyHwnd, notifyMsg, 0, 0);
            }
            if (!FindNextChangeNotification(handles[idx])) {
                break;
            }
        }
    }

    if (hUser != INVALID_HANDLE_VALUE) FindCloseChangeNotification(hUser);
    if (hPublic != INVALID_HANDLE_VALUE) FindCloseChangeNotification(hPublic);
}

void DesktopIconModel::LoadLayout() {
    savedLayout_.clear();
    std::ifstream in(GetLayoutFilePath(), std::ios::binary);
    if (!in.is_open()) return;

    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;

        size_t t1 = line.find('\t');
        if (t1 == std::string::npos) continue;
        size_t t2 = line.find('\t', t1 + 1);
        if (t2 == std::string::npos) continue;

        std::wstring key = Utf8ToWide(line.substr(0, t1));
        try {
            int col = std::stoi(line.substr(t1 + 1, t2 - t1 - 1));
            int row = std::stoi(line.substr(t2 + 1));
            if (!key.empty() && col >= 0 && row >= 0) {
                savedLayout_[key] = GridPos{ col, row };
            }
        } catch (...) {
        }
    }
}

void DesktopIconModel::SaveLayout() const {
    std::ofstream out(GetLayoutFilePath(), std::ios::binary | std::ios::trunc);
    if (!out.is_open()) return;

    for (const auto& it : items_) {
        std::wstring line = it.key + L"\t" + std::to_wstring(it.gridCol) + L"\t" + std::to_wstring(it.gridRow);
        out << WideToUtf8(line) << "\n";
    }
}

void DesktopIconModel::LoadVirtualItemIcon(VirtualDesktopKind kind, IconPixels& outPixels) {
    const wchar_t* parsingName = nullptr;
    SHSTOCKICONID fallbackSiid = SIID_DESKTOPPC;

    if (kind == VirtualDesktopKind::ThisPC) {
        parsingName = L"::{20D04FE0-3AEA-1069-A2D8-08002B30309D}";
        fallbackSiid = SIID_DESKTOPPC;
    } else if (kind == VirtualDesktopKind::RecycleBin) {
        parsingName = L"::{645FF040-5081-101B-9F08-00AA002F954E}";
        SHQUERYRBINFO rbi{};
        rbi.cbSize = sizeof(rbi);
        bool hasItems = (SUCCEEDED(SHQueryRecycleBinW(nullptr, &rbi)) && rbi.i64NumItems > 0);
        fallbackSiid = hasItems ? SIID_RECYCLERFULL : SIID_RECYCLER;
    }

    if (parsingName) {
        ComPtr<IShellItemImageFactory> imgFactory;
        if (SUCCEEDED(SHCreateItemFromParsingName(parsingName, nullptr, IID_PPV_ARGS(&imgFactory)))) {
            HBITMAP hBmp = nullptr;
            SIZE sz{ 96, 96 };
            if (SUCCEEDED(imgFactory->GetImage(sz, SIIGBF_ICONONLY | SIIGBF_BIGGERSIZEOK, &hBmp)) && hBmp) {
                bool ok = IconConverter::HBitmapToPixels(hBmp, outPixels);
                DeleteObject(hBmp);
                if (ok && outPixels.IsValid()) {
                    IconConverter::TrimJumboCornerPadding(outPixels);
                    IconConverter::DownscalePixels(wic_, outPixels, 96);
                    return;
                }
            }
        }
    }

    if (wic_) {
        SHSTOCKICONINFO sii{};
        sii.cbSize = sizeof(sii);
        if (SUCCEEDED(SHGetStockIconInfo(fallbackSiid, SHGSI_ICON | SHGSI_LARGEICON, &sii)) && sii.hIcon) {
            IconConverter::HIconToPixels(wic_, sii.hIcon, outPixels);
            DestroyIcon(sii.hIcon);
        }
    }
}

void DesktopIconModel::SetDesktopOptions(const std::wstring& fileManagerPath, bool showThisPC, bool showRecycleBin) {
    if (fileManagerAppPath_ != fileManagerPath) {
        cachedThisPcIcon_.reset();
        cachedThisPcPath_.clear();
    }
    fileManagerAppPath_ = fileManagerPath;
    showThisPC_ = showThisPC;
    showRecycleBin_ = showRecycleBin;
}

void DesktopIconModel::RefreshRecycleBinIcon() {
    auto px = std::make_shared<IconPixels>();
    LoadVirtualItemIcon(VirtualDesktopKind::RecycleBin, *px);
    if (px->IsValid()) {
        cachedRecycleBinIcon_ = std::move(px);
    } else {
        cachedRecycleBinIcon_.reset();
    }
    for (auto& it : items_) {
        if (it.virtualKind == VirtualDesktopKind::RecycleBin) {
            it.icon = cachedRecycleBinIcon_;
            break;
        }
    }
}

void DesktopIconModel::ScanDirectory(const std::wstring& dir, bool isCommon, std::vector<DesktopItem>& outItems) {
    if (dir.empty()) return;

    std::wstring pattern = dir + L"\\*";
    WIN32_FIND_DATAW fd{};
    HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) return;

    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if (_wcsicmp(fd.cFileName, L"desktop.ini") == 0) continue;
        if (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) continue;

        std::wstring fileName(fd.cFileName);
        std::wstring fullPath = dir + L"\\" + fileName;

        DesktopItem item;
        item.key = L"file:" + ToLower(fullPath);
        item.fullPath = fullPath;
        item.isDirectory = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        item.isCommonDesktop = isCommon;
        item.displayName = (!item.isDirectory && IsShortcutExt(fileName)) ? StripExtension(fileName) : fileName;

        auto cit = iconCache_.find(item.key);
        if (cit != iconCache_.end() &&
            cit->second.writeTime.dwLowDateTime == fd.ftLastWriteTime.dwLowDateTime &&
            cit->second.writeTime.dwHighDateTime == fd.ftLastWriteTime.dwHighDateTime &&
            cit->second.pixels && cit->second.pixels->IsValid()) {
            item.icon = cit->second.pixels;
        } else {
            auto px = std::make_shared<IconPixels>();
            if (IconConverter::LoadHighResFileIcon(wic_, fullPath, 96, *px) && px->IsValid()) {
                item.icon = px;
                iconCache_[item.key] = CachedIcon{ fd.ftLastWriteTime, std::move(px) };
            }
        }

        outItems.push_back(std::move(item));
    } while (FindNextFileW(hFind, &fd));

    FindClose(hFind);
}

bool DesktopIconModel::IsSlotOccupied(const std::vector<DesktopItem>& items, int col, int row, int skipIdx) {
    for (size_t i = 0; i < items.size(); ++i) {
        if (static_cast<int>(i) == skipIdx) continue;
        if (items[i].gridCol == col && items[i].gridRow == row) return true;
    }
    return false;
}

DesktopIconModel::GridPos DesktopIconModel::FindFirstFreeSlot(const std::vector<DesktopItem>& items, int maxRows, int startCol, int startRow) {
    int rows = std::max(1, maxRows);
    int c = std::max(0, startCol);
    int r = std::clamp(startRow, 0, rows - 1);

    for (int step = 0; step < 4096; ++step) {
        if (!IsSlotOccupied(items, c, r)) {
            return GridPos{ c, r };
        }
        ++r;
        if (r >= rows) {
            r = 0;
            ++c;
        }
    }
    return GridPos{ c, r };
}

void DesktopIconModel::Refresh(int maxRows) {
    int rows = std::max(1, maxRows);

    // Remember current selections & cut states
    std::unordered_set<std::wstring> prevSelected;
    std::unordered_set<std::wstring> prevCut;
    for (const auto& it : items_) {
        savedLayout_[it.key] = GridPos{ it.gridCol, it.gridRow };
        if (it.selected) prevSelected.insert(it.key);
        if (it.isCut) prevCut.insert(it.key);
    }

    std::vector<DesktopItem> fresh;

    // 1. Virtual system icons: This PC (or user-configured file manager) & Recycle Bin
    if (showThisPC_) {
        DesktopItem thisPc;
        thisPc.key = L"virtual:thispc";
        thisPc.virtualKind = VirtualDesktopKind::ThisPC;

        bool useCustomFileMgr = !fileManagerAppPath_.empty() &&
                                GetFileAttributesW(fileManagerAppPath_.c_str()) != INVALID_FILE_ATTRIBUTES;
        std::wstring expectedPath = useCustomFileMgr ? fileManagerAppPath_ : std::wstring();
        if (!cachedThisPcIcon_ || cachedThisPcPath_ != expectedPath) {
            auto px = std::make_shared<IconPixels>();
            if (useCustomFileMgr) {
                if (!IconConverter::LoadHighResFileIcon(wic_, fileManagerAppPath_, 96, *px) || !px->IsValid()) {
                    LoadVirtualItemIcon(VirtualDesktopKind::ThisPC, *px);
                }
            } else {
                LoadVirtualItemIcon(VirtualDesktopKind::ThisPC, *px);
            }
            if (px->IsValid()) {
                cachedThisPcIcon_ = std::move(px);
                cachedThisPcPath_ = expectedPath;
            }
        }

        if (useCustomFileMgr) {
            thisPc.fullPath = fileManagerAppPath_;
            thisPc.isDirectory = (GetFileAttributesW(fileManagerAppPath_.c_str()) & FILE_ATTRIBUTE_DIRECTORY) != 0;
            size_t slash = fileManagerAppPath_.find_last_of(L"\\/");
            std::wstring base = (slash != std::wstring::npos) ? fileManagerAppPath_.substr(slash + 1) : fileManagerAppPath_;
            thisPc.displayName = thisPc.isDirectory ? base : StripExtension(base);
        } else {
            thisPc.displayName = L"此电脑";
            thisPc.isDirectory = true;
        }
        thisPc.icon = cachedThisPcIcon_;
        fresh.push_back(std::move(thisPc));
    }

    if (showRecycleBin_) {
        DesktopItem bin;
        bin.key = L"virtual:recyclebin";
        bin.displayName = L"回收站";
        bin.virtualKind = VirtualDesktopKind::RecycleBin;
        bin.isDirectory = true;
        if (!cachedRecycleBinIcon_) {
            auto px = std::make_shared<IconPixels>();
            LoadVirtualItemIcon(VirtualDesktopKind::RecycleBin, *px);
            if (px->IsValid()) {
                cachedRecycleBinIcon_ = std::move(px);
            }
        }
        bin.icon = cachedRecycleBinIcon_;
        fresh.push_back(std::move(bin));
    }

    const size_t virtualCount = fresh.size();

    // 2. Merged User Desktop + Public Desktop
    ScanDirectory(userDesktopDir_, false, fresh);
    ScanDirectory(publicDesktopDir_, true, fresh);

    // Sort unplaced items deterministically (virtual -> directories -> files)
    std::sort(fresh.begin() + static_cast<ptrdiff_t>(virtualCount), fresh.end(), [](const DesktopItem& a, const DesktopItem& b) {
        if (a.isDirectory != b.isDirectory) return a.isDirectory;
        return CompareStringEx(
            LOCALE_NAME_USER_DEFAULT,
            LINGUISTIC_IGNORECASE | SORT_DIGITSASNUMBERS,
            a.displayName.c_str(), -1,
            b.displayName.c_str(), -1,
            nullptr, nullptr, 0
        ) == CSTR_LESS_THAN;
    });

    // Mark all items temporarily unplaced (-1, -1)
    for (auto& it : fresh) {
        it.gridCol = -1;
        it.gridRow = -1;
        it.selected = (prevSelected.find(it.key) != prevSelected.end());
        it.isCut = (prevCut.find(it.key) != prevCut.end());
    }

    // Pass 1: Place items that have valid unoccupied saved positions
    bool layoutDirty = false;
    for (auto& it : fresh) {
        auto lit = savedLayout_.find(it.key);
        if (lit != savedLayout_.end()) {
            int col = std::max(0, lit->second.col);
            int row = std::clamp(lit->second.row, 0, rows - 1);
            if (!IsSlotOccupied(fresh, col, row)) {
                it.gridCol = col;
                it.gridRow = row;
            }
        }
    }

    // Pass 2: Place remaining items into first free column-first slot
    for (auto& it : fresh) {
        if (it.gridCol < 0 || it.gridRow < 0) {
            GridPos gp = FindFirstFreeSlot(fresh, rows, 0, 0);
            it.gridCol = gp.col;
            it.gridRow = gp.row;
            savedLayout_[it.key] = gp;
            layoutDirty = true;
        }
    }

    items_ = std::move(fresh);

    // Prune deleted desktop files from iconCache_ so RAM never leaks over time
    std::unordered_set<std::wstring> activeKeys;
    activeKeys.reserve(items_.size());
    for (const auto& it : items_) activeKeys.insert(it.key);
    for (auto it = iconCache_.begin(); it != iconCache_.end(); ) {
        if (activeKeys.find(it->first) == activeKeys.end()) {
            it = iconCache_.erase(it);
        } else {
            ++it;
        }
    }

    if (layoutDirty) {
        SaveLayout();
    }
}

void DesktopIconModel::ClearSelection() {
    for (auto& it : items_) it.selected = false;
}

std::vector<size_t> DesktopIconModel::GetSelectedIndices() const {
    std::vector<size_t> out;
    for (size_t i = 0; i < items_.size(); ++i) {
        if (items_[i].selected) out.push_back(i);
    }
    return out;
}

int DesktopIconModel::FindByKey(const std::wstring& key) const {
    for (size_t i = 0; i < items_.size(); ++i) {
        if (items_[i].key == key) return static_cast<int>(i);
    }
    return -1;
}

void DesktopIconModel::MoveSelectedToDelta(int dCol, int dRow, int maxCols, int maxRows) {
    if (dCol == 0 && dRow == 0) return;
    int cols = std::max(1, maxCols);
    int rows = std::max(1, maxRows);

    auto sel = GetSelectedIndices();
    if (sel.empty()) return;

    // Temporarily vacate selected slots so group moves never collide with themselves
    std::vector<GridPos> targets;
    targets.reserve(sel.size());
    for (size_t idx : sel) {
        int tc = std::clamp(items_[idx].gridCol + dCol, 0, cols - 1);
        int tr = std::clamp(items_[idx].gridRow + dRow, 0, rows - 1);
        targets.push_back(GridPos{ tc, tr });
        items_[idx].gridCol = -1;
        items_[idx].gridRow = -1;
    }

    for (size_t k = 0; k < sel.size(); ++k) {
        size_t idx = sel[k];
        GridPos t = targets[k];
        if (!IsSlotOccupied(items_, t.col, t.row)) {
            items_[idx].gridCol = t.col;
            items_[idx].gridRow = t.row;
        } else {
            GridPos freeSlot = FindFirstFreeSlot(items_, rows, t.col, t.row);
            items_[idx].gridCol = freeSlot.col;
            items_[idx].gridRow = freeSlot.row;
        }
        savedLayout_[items_[idx].key] = GridPos{ items_[idx].gridCol, items_[idx].gridRow };
    }

    SaveLayout();
}

void DesktopIconModel::AutoArrange(int maxRows) {
    int rows = std::max(1, maxRows);
    std::sort(items_.begin(), items_.end(), [](const DesktopItem& a, const DesktopItem& b) {
        int va = (a.virtualKind == VirtualDesktopKind::ThisPC) ? 0 : (a.virtualKind == VirtualDesktopKind::RecycleBin ? 1 : 2);
        int vb = (b.virtualKind == VirtualDesktopKind::ThisPC) ? 0 : (b.virtualKind == VirtualDesktopKind::RecycleBin ? 1 : 2);
        if (va != vb) return va < vb;
        if (a.isDirectory != b.isDirectory) return a.isDirectory;
        return CompareStringEx(
            LOCALE_NAME_USER_DEFAULT,
            LINGUISTIC_IGNORECASE | SORT_DIGITSASNUMBERS,
            a.displayName.c_str(), -1,
            b.displayName.c_str(), -1,
            nullptr, nullptr, 0
        ) == CSTR_LESS_THAN;
    });

    for (size_t i = 0; i < items_.size(); ++i) {
        items_[i].gridCol = static_cast<int>(i) / rows;
        items_[i].gridRow = static_cast<int>(i) % rows;
        savedLayout_[items_[i].key] = GridPos{ items_[i].gridCol, items_[i].gridRow };
    }
    SaveLayout();
}

bool DesktopIconModel::CopySelectedToClipboard(HWND owner, bool cut) {
    std::wstring multiSz;
    size_t count = 0;
    for (auto& it : items_) {
        it.isCut = false;
    }
    for (const auto& it : items_) {
        if (it.selected && it.virtualKind == VirtualDesktopKind::None && !it.fullPath.empty()) {
            multiSz.append(it.fullPath);
            multiSz.push_back(L'\0');
            ++count;
        }
    }
    if (count == 0) return false;
    multiSz.push_back(L'\0');

    size_t dropBytes = sizeof(DROPFILES) + multiSz.size() * sizeof(wchar_t);
    HGLOBAL hDrop = GlobalAlloc(GHND, dropBytes);
    if (!hDrop) return false;

    auto* df = static_cast<DROPFILES*>(GlobalLock(hDrop));
    df->pFiles = sizeof(DROPFILES);
    df->fWide = TRUE;
    std::memcpy(reinterpret_cast<uint8_t*>(df) + sizeof(DROPFILES), multiSz.data(), multiSz.size() * sizeof(wchar_t));
    GlobalUnlock(hDrop);

    HGLOBAL hEffect = GlobalAlloc(GHND, sizeof(DWORD));
    if (hEffect) {
        auto* eff = static_cast<DWORD*>(GlobalLock(hEffect));
        *eff = cut ? DROPEFFECT_MOVE : DROPEFFECT_COPY;
        GlobalUnlock(hEffect);
    }

    if (!OpenClipboard(owner)) {
        GlobalFree(hDrop);
        if (hEffect) GlobalFree(hEffect);
        return false;
    }

    EmptyClipboard();
    SetClipboardData(CF_HDROP, hDrop);
    if (hEffect) {
        UINT cfDropEffect = RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT);
        if (cfDropEffect) {
            SetClipboardData(cfDropEffect, hEffect);
        } else {
            GlobalFree(hEffect);
        }
    }
    CloseClipboard();

    if (cut) {
        for (auto& it : items_) {
            if (it.selected && it.virtualKind == VirtualDesktopKind::None) {
                it.isCut = true;
            }
        }
    }
    return true;
}

bool DesktopIconModel::CanPasteFromClipboard() const {
    return IsClipboardFormatAvailable(CF_HDROP) != FALSE;
}

bool DesktopIconModel::PasteFromClipboard(HWND owner) {
    if (userDesktopDir_.empty() || !CanPasteFromClipboard()) return false;
    if (!OpenClipboard(owner)) return false;

    bool isMove = false;
    UINT cfDropEffect = RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT);
    if (cfDropEffect && IsClipboardFormatAvailable(cfDropEffect)) {
        HANDLE hEff = GetClipboardData(cfDropEffect);
        if (hEff) {
            const auto* eff = static_cast<const DWORD*>(GlobalLock(hEff));
            if (eff && ((*eff & DROPEFFECT_MOVE) != 0) && ((*eff & DROPEFFECT_COPY) == 0)) {
                isMove = true;
            }
            GlobalUnlock(hEff);
        }
    }

    std::wstring srcMultiSz;
    HANDLE hDrop = GetClipboardData(CF_HDROP);
    if (hDrop) {
        auto hd = reinterpret_cast<HDROP>(hDrop);
        UINT count = DragQueryFileW(hd, 0xFFFFFFFF, nullptr, 0);
        for (UINT i = 0; i < count; ++i) {
            UINT len = DragQueryFileW(hd, i, nullptr, 0);
            std::wstring p(len + 1, L'\0');
            DragQueryFileW(hd, i, p.data(), len + 1);
            p.resize(wcslen(p.c_str()));
            if (!p.empty()) {
                srcMultiSz.append(p);
                srcMultiSz.push_back(L'\0');
            }
        }
    }
    CloseClipboard();

    if (srcMultiSz.empty()) return false;
    srcMultiSz.push_back(L'\0');

    std::wstring dstMultiSz = userDesktopDir_;
    dstMultiSz.push_back(L'\0');
    dstMultiSz.push_back(L'\0');

    SHFILEOPSTRUCTW op{};
    op.hwnd = owner;
    op.wFunc = isMove ? FO_MOVE : FO_COPY;
    op.pFrom = srcMultiSz.c_str();
    op.pTo = dstMultiSz.c_str();
    op.fFlags = FOF_RENAMEONCOLLISION | FOF_ALLOWUNDO;

    int rc = SHFileOperationW(&op);
    if (rc == 0 && !op.fAnyOperationsAborted && isMove) {
        for (auto& it : items_) it.isCut = false;
        if (OpenClipboard(owner)) {
            EmptyClipboard();
            CloseClipboard();
        }
    }
    return rc == 0;
}

void DesktopIconModel::OpenItem(const DesktopItem& item) const {
    if (item.virtualKind == VirtualDesktopKind::ThisPC && item.fullPath.empty()) {
        AppCatalog::LaunchFileExplorer();
        return;
    }
    if (item.virtualKind == VirtualDesktopKind::RecycleBin) {
        ShellExecuteW(nullptr, L"open", L"explorer.exe", L"shell:RecycleBinFolder", nullptr, SW_SHOWNORMAL);
        return;
    }
    if (item.fullPath.empty()) return;

    if (item.virtualKind == VirtualDesktopKind::None && item.isDirectory && AppCatalog::HasValidFileManagerOverride()) {
        AppCatalog::LaunchFileExplorer(item.fullPath);
        return;
    }

    std::wstring dir = item.isDirectory ? item.fullPath : GetParentDir(item.fullPath);
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = L"open";
    sei.lpFile = item.fullPath.c_str();
    sei.lpDirectory = dir.empty() ? nullptr : dir.c_str();
    sei.nShow = SW_SHOWNORMAL;
    ShellExecuteExW(&sei);
}

void DesktopIconModel::OpenSelected() const {
    for (const auto& it : items_) {
        if (it.selected) {
            OpenItem(it);
        }
    }
}

bool DesktopIconModel::CanRunAsAdmin(const DesktopItem& item) const {
    if (item.isDirectory || item.fullPath.empty()) return false;
    if (item.virtualKind == VirtualDesktopKind::RecycleBin) return false;
    return EndsWithNoCase(item.fullPath, L".exe") ||
           EndsWithNoCase(item.fullPath, L".lnk") ||
           EndsWithNoCase(item.fullPath, L".bat") ||
           EndsWithNoCase(item.fullPath, L".cmd") ||
           EndsWithNoCase(item.fullPath, L".msi");
}

void DesktopIconModel::RunAsAdmin(const DesktopItem& item) const {
    if (!CanRunAsAdmin(item)) return;
    std::wstring dir = GetParentDir(item.fullPath);
    ShellExecuteW(nullptr, L"runas", item.fullPath.c_str(), nullptr, dir.empty() ? nullptr : dir.c_str(), SW_SHOWNORMAL);
}

bool DesktopIconModel::DeleteSelected(HWND owner, bool permanent) {
    std::wstring multiSz;
    for (const auto& it : items_) {
        if (it.selected && it.virtualKind == VirtualDesktopKind::None && !it.fullPath.empty()) {
            multiSz.append(it.fullPath);
            multiSz.push_back(L'\0');
        }
    }
    if (multiSz.empty()) return false;
    multiSz.push_back(L'\0');

    SHFILEOPSTRUCTW op{};
    op.hwnd = owner;
    op.wFunc = FO_DELETE;
    op.pFrom = multiSz.c_str();
    op.fFlags = permanent ? 0 : FOF_ALLOWUNDO;

    int rc = SHFileOperationW(&op);
    return rc == 0 && !op.fAnyOperationsAborted;
}

bool DesktopIconModel::EmptyRecycleBin(HWND owner) {
    HRESULT hr = SHEmptyRecycleBinW(owner, nullptr, 0);
    RefreshRecycleBinIcon();
    return SUCCEEDED(hr);
}

int DesktopIconModel::RenameItem(size_t idx, const std::wstring& newDisplayName, int maxRows) {
    if (idx >= items_.size()) return -1;
    auto& item = items_[idx];
    if (item.virtualKind != VirtualDesktopKind::None) return -1;

    std::wstring trimmed = newDisplayName;
    while (!trimmed.empty() && (trimmed.front() == L' ' || trimmed.front() == L'\t')) trimmed.erase(trimmed.begin());
    while (!trimmed.empty() && (trimmed.back() == L' ' || trimmed.back() == L'\t' || trimmed.back() == L'.')) trimmed.pop_back();
    if (trimmed.empty()) return -1;

    std::wstring oldFileName = item.fullPath.substr(item.fullPath.find_last_of(L"\\/") + 1);
    std::wstring newFileName = trimmed;
    if (!item.isDirectory && IsShortcutExt(oldFileName) && !IsShortcutExt(newFileName)) {
        newFileName += GetExtension(oldFileName);
    }

    std::wstring parent = GetParentDir(item.fullPath);
    std::wstring newFullPath = parent + L"\\" + newFileName;
    if (_wcsicmp(newFullPath.c_str(), item.fullPath.c_str()) == 0) {
        return static_cast<int>(idx);
    }

    if (!MoveFileW(item.fullPath.c_str(), newFullPath.c_str())) {
        return -1;
    }

    std::wstring newKey = L"file:" + ToLower(newFullPath);
    savedLayout_[newKey] = GridPos{ item.gridCol, item.gridRow };
    savedLayout_.erase(item.key);
    iconCache_.erase(item.key);

    Refresh(maxRows);
    int newIdx = FindByKey(newKey);
    if (newIdx >= 0) {
        ClearSelection();
        items_[newIdx].selected = true;
    }
    SaveLayout();
    return newIdx;
}

void DesktopIconModel::ShowProperties(HWND owner, const DesktopItem& item) const {
    if (item.virtualKind == VirtualDesktopKind::ThisPC && item.fullPath.empty()) {
        ShellExecuteW(owner, L"open", L"ms-settings:about", nullptr, nullptr, SW_SHOWNORMAL);
        return;
    }
    if (item.virtualKind == VirtualDesktopKind::RecycleBin) {
        SHELLEXECUTEINFOW sei{};
        sei.cbSize = sizeof(sei);
        sei.fMask = SEE_MASK_INVOKEIDLIST;
        sei.hwnd = owner;
        sei.lpVerb = L"properties";
        sei.lpFile = L"::{645FF040-5081-101B-9F08-00AA002F954E}";
        sei.nShow = SW_SHOW;
        ShellExecuteExW(&sei);
        return;
    }
    if (item.fullPath.empty()) return;

    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_INVOKEIDLIST;
    sei.hwnd = owner;
    sei.lpVerb = L"properties";
    sei.lpFile = item.fullPath.c_str();
    sei.nShow = SW_SHOW;
    ShellExecuteExW(&sei);
}

void DesktopIconModel::OpenFileLocation(const DesktopItem& item) const {
    if (item.virtualKind == VirtualDesktopKind::RecycleBin || item.fullPath.empty()) return;
    AppCatalog::OpenContainingFolder(item.fullPath);
}

int DesktopIconModel::CreateNewItem(bool isFolder, int prefCol, int prefRow, int maxRows) {
    if (userDesktopDir_.empty()) return -1;

    const std::wstring baseName = isFolder ? L"新建文件夹" : L"新建文本文档";
    const std::wstring ext = isFolder ? L"" : L".txt";

    std::wstring candidatePath;
    for (int n = 1; n <= 999; ++n) {
        std::wstring suffix = (n == 1) ? L"" : (L" (" + std::to_wstring(n) + L")");
        std::wstring test = userDesktopDir_ + L"\\" + baseName + suffix + ext;
        if (GetFileAttributesW(test.c_str()) == INVALID_FILE_ATTRIBUTES) {
            candidatePath = test;
            break;
        }
    }
    if (candidatePath.empty()) return -1;

    bool ok = false;
    if (isFolder) {
        ok = CreateDirectoryW(candidatePath.c_str(), nullptr) != FALSE;
    } else {
        HANDLE hFile = CreateFileW(candidatePath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hFile != INVALID_HANDLE_VALUE) {
            CloseHandle(hFile);
            ok = true;
        }
    }
    if (!ok) return -1;

    std::wstring newKey = L"file:" + ToLower(candidatePath);
    if (prefCol >= 0 && prefRow >= 0) {
        savedLayout_[newKey] = GridPos{ prefCol, prefRow };
    }

    Refresh(maxRows);
    int newIdx = FindByKey(newKey);
    if (newIdx >= 0) {
        ClearSelection();
        items_[newIdx].selected = true;
    }
    SaveLayout();
    return newIdx;
}

} // namespace PaperShell
