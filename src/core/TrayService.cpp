#include "core/TrayService.h"

#include <windows.h>
#include <knownfolders.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <fstream>
#include <sstream>

namespace PaperShell {

namespace {

// Wire format sent by Windows Shell_NotifyIconW to Shell_TrayWnd via WM_COPYDATA (dwData == 1).
// Even on 64-bit Windows, handles in this IPC structure are always 32-bit sign-extended values.
#pragma pack(push, 1)
struct SHELLTRAYDATA_HDR {
    DWORD dwSignature; // 0x34753423
    DWORD dwMessage;   // NIM_ADD, NIM_MODIFY, NIM_DELETE, NIM_SETFOCUS, NIM_SETVERSION
};

struct NOTIFYICONDATA_WIRE {
    DWORD cbSize;
    UINT32 hWnd;
    UINT uID;
    UINT uFlags;
    UINT uCallbackMessage;
    UINT32 hIcon;
    WCHAR szTip[128];
    DWORD dwState;
    DWORD dwStateMask;
    WCHAR szInfo[256];
    union {
        UINT uTimeout;
        UINT uVersion;
    };
    WCHAR szInfoTitle[64];
    DWORD dwInfoFlags;
    GUID guidItem;
    UINT32 hBalloonIcon;
};

// Exact Windows Shell_NotifyIconGetRect wire format (dwData == 3, 40 bytes):
//   dwMessage == 1 -> return MAKELONG(left, top)
//   dwMessage == 2 -> return MAKELONG(width, height)
struct TRAY_RECT_QUERY {
    DWORD dwSignature; // offset 0:  0x34753423
    DWORD dwMessage;   // offset 4:  1 = (left, top), 2 = (width, height)
    DWORD cbSize;      // offset 8:  32 (0x20)
    DWORD dwPadding;   // offset 12: 0
    UINT32 hWnd;       // offset 16
    UINT uID;          // offset 20
    GUID guidItem;     // offset 24..39
};
#pragma pack(pop)

constexpr DWORD kTraySignature = 0x34753423;

inline HWND Handle32ToHwnd(UINT32 raw) {
    return reinterpret_cast<HWND>(static_cast<intptr_t>(static_cast<int32_t>(raw)));
}

inline HICON Handle32ToHicon(UINT32 raw) {
    return reinterpret_cast<HICON>(static_cast<intptr_t>(static_cast<int32_t>(raw)));
}

inline bool IsZeroGuid(const GUID& g) {
    static const GUID zero{};
    return std::memcmp(&g, &zero, sizeof(GUID)) == 0;
}

std::wstring FormatGuid(const GUID& g) {
    wchar_t buf[64]{};
    swprintf_s(
        buf, L"%08lX-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X",
        g.Data1, g.Data2, g.Data3,
        g.Data4[0], g.Data4[1], g.Data4[2], g.Data4[3],
        g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7]
    );
    return buf;
}

std::wstring ToLowerCopy(std::wstring s) {
    for (auto& ch : s) ch = static_cast<wchar_t>(towlower(ch));
    return s;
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

std::wstring QueryOwnerProcessPath(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return {};
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0) return {};

    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hProc) return {};

    wchar_t buf[MAX_PATH * 2]{};
    DWORD len = ARRAYSIZE(buf);
    std::wstring result;
    if (QueryFullProcessImageNameW(hProc, 0, buf, &len) && len > 0) {
        result.assign(buf, len);
    }
    CloseHandle(hProc);
    return result;
}

std::wstring ExtractBaseFileName(const std::wstring& fullPath) {
    if (fullPath.empty()) return {};
    size_t pos = fullPath.find_last_of(L"\\/");
    std::wstring name = (pos == std::wstring::npos) ? fullPath : fullPath.substr(pos + 1);
    return name;
}

} // namespace

std::wstring TrayService::GetPinPrefsPath() {
    PWSTR appData = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_RoamingAppData, KF_FLAG_CREATE, nullptr, &appData)) && appData) {
        std::wstring dir = std::wstring(appData) + L"\\PaperShell";
        CoTaskMemFree(appData);
        CreateDirectoryW(dir.c_str(), nullptr);
        return dir + L"\\tray_pins.txt";
    }
    return L"tray_pins.txt";
}

void TrayService::LoadPinPreferences() {
    pinnedKeys_.clear();
    overflowKeys_.clear();

    std::ifstream in(GetPinPrefsPath(), std::ios::binary);
    if (!in.is_open()) return;

    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.size() < 3) continue;
        char tag = line[0];
        if (line[1] != '\t') continue;
        std::wstring key = Utf8ToWide(line.substr(2));
        if (key.empty()) continue;
        if (tag == 'P') pinnedKeys_.insert(std::move(key));
        else if (tag == 'O') overflowKeys_.insert(std::move(key));
    }
}

void TrayService::SavePinPreferences() const {
    std::ofstream out(GetPinPrefsPath(), std::ios::binary | std::ios::trunc);
    if (!out.is_open()) return;

    for (const auto& k : pinnedKeys_) {
        out << "P\t" << WideToUtf8(k) << '\n';
    }
    for (const auto& k : overflowKeys_) {
        out << "O\t" << WideToUtf8(k) << '\n';
    }
}

bool TrayService::Initialize(HINSTANCE hInst, IWICImagingFactory* wic, bool hostNativeTray) {
    Shutdown();
    wic_ = wic;
    wmTaskbarCreated_ = RegisterWindowMessageW(L"TaskbarCreated");
    LoadPinPreferences();

    if (!hostNativeTray) {
        return true;
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &TrayService::TrayWndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = L"Shell_TrayWnd";
    RegisterClassExW(&wc);

    WNDCLASSEXW wcChild{};
    wcChild.cbSize = sizeof(wcChild);
    wcChild.lpfnWndProc = DefWindowProcW;
    wcChild.hInstance = hInst;
    wcChild.lpszClassName = L"TrayNotifyWnd";
    RegisterClassExW(&wcChild);

    wcChild.lpszClassName = L"SysPager";
    RegisterClassExW(&wcChild);

    // Create topmost Shell_TrayWnd so FindWindowW(L"Shell_TrayWnd", NULL) finds PaperShell first
    // in BOTH DevSoft coexistence mode and HardShell mode!
    trayHwnd_ = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        L"Shell_TrayWnd",
        L"",
        WS_POPUP,
        0, 0, GetSystemMetrics(SM_CXSCREEN), 36,
        nullptr, nullptr, hInst, this
    );
    if (!trayHwnd_) return false;

    SetWindowPos(trayHwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);

    // Classic child hierarchy so legacy apps probing Shell_TrayWnd -> TrayNotifyWnd succeed
    notifyHwnd_ = CreateWindowExW(0, L"TrayNotifyWnd", L"", WS_CHILD, 0, 0, 200, 36, trayHwnd_, nullptr, hInst, nullptr);
    if (notifyHwnd_) {
        sysPagerHwnd_ = CreateWindowExW(0, L"SysPager", L"", WS_CHILD, 0, 0, 200, 36, notifyHwnd_, nullptr, hInst, nullptr);
    }

    // Allow all integrity levels to deliver WM_COPYDATA notifications
    ChangeWindowMessageFilterEx(trayHwnd_, WM_COPYDATA, MSGFLT_ALLOW, nullptr);

    BroadcastTaskbarCreated();
    return true;
}

void TrayService::Shutdown() {
    bool wasHosting = (trayHwnd_ != nullptr);
    if (trayHwnd_) {
        DestroyWindow(trayHwnd_);
        trayHwnd_ = nullptr;
        notifyHwnd_ = nullptr;
        sysPagerHwnd_ = nullptr;
    }
    icons_.clear();
    pinnedKeys_.clear();
    overflowKeys_.clear();

    // Note: ShellApp restores Explorer's Shell_TrayWnd visibility & Z-order and broadcasts TaskbarCreated
    (void)wasHosting;
}

void TrayService::EnsureTopmostZOrder() {
    if (!trayHwnd_ || !IsWindow(trayHwnd_)) return;
    HWND topTray = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (topTray != trayHwnd_) {
        if (topTray && IsWindow(topTray)) {
            DWORD pid = 0;
            GetWindowThreadProcessId(topTray, &pid);
            if (pid != GetCurrentProcessId()) {
                SetWindowPos(topTray, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            }
        }
        SetWindowPos(trayHwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
}

void TrayService::RequestRebroadcast() {
    if (trayHwnd_) {
        EnsureTopmostZOrder();
        BroadcastTaskbarCreated();
    }
}

void TrayService::BroadcastTaskbarCreated() {
    if (wmTaskbarCreated_) {
        SendNotifyMessageW(HWND_BROADCAST, wmTaskbarCreated_, 0, 0);
    }
}

void TrayService::PruneDeadIcons() {
    size_t before = icons_.size();
    icons_.erase(
        std::remove_if(icons_.begin(), icons_.end(), [](const TrayIconEntry& e) {
            return e.ownerHwnd && !IsWindow(e.ownerHwnd);
        }),
        icons_.end()
    );
    if (icons_.size() != before) {
        NotifyChanged();
    }
}

void TrayService::UpdateIconScreenRect(size_t index, const RECT& screenRect) {
    if (index < icons_.size()) {
        icons_[index].lastScreenRect = screenRect;
    }
}

int TrayService::FindIconIndex(HWND owner, UINT uID, const GUID* guid, bool useGuid) const {
    for (size_t i = 0; i < icons_.size(); ++i) {
        const auto& e = icons_[i];
        if (useGuid && guid && !IsZeroGuid(*guid) && e.hasGuid) {
            if (std::memcmp(&e.guid, guid, sizeof(GUID)) == 0) {
                return static_cast<int>(i);
            }
        }
        if (e.ownerHwnd == owner && e.uID == uID) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void TrayService::EnsureIconMetadata(TrayIconEntry& entry) {
    std::wstring procPath;
    if (entry.exeName.empty() && entry.ownerHwnd && IsWindow(entry.ownerHwnd)) {
        procPath = QueryOwnerProcessPath(entry.ownerHwnd);
        entry.exeName = ExtractBaseFileName(procPath);
    }

    if (entry.stableKey.empty()) {
        if (entry.hasGuid && !IsZeroGuid(entry.guid)) {
            entry.stableKey = L"guid:" + FormatGuid(entry.guid);
        } else if (!entry.exeName.empty()) {
            entry.stableKey = L"exe:" + ToLowerCopy(entry.exeName) + L"#" + std::to_wstring(entry.uID);
        } else {
            wchar_t cls[128]{};
            if (entry.ownerHwnd && IsWindow(entry.ownerHwnd)) {
                GetClassNameW(entry.ownerHwnd, cls, ARRAYSIZE(cls));
            }
            entry.stableKey = L"cls:" + ToLowerCopy(cls) + L"#" + std::to_wstring(entry.uID);
        }
    }

    // Fallback icon from owner executable if Shell_NotifyIcon icon was unavailable (attempted once per icon)
    if (!entry.icon.IsValid() && !entry.fallbackIconAttempted && wic_) {
        entry.fallbackIconAttempted = true;
        if (procPath.empty() && entry.ownerHwnd && IsWindow(entry.ownerHwnd)) {
            procPath = QueryOwnerProcessPath(entry.ownerHwnd);
        }
        if (!procPath.empty()) {
            SHFILEINFOW sfi{};
            if (SHGetFileInfoW(procPath.c_str(), 0, &sfi, sizeof(sfi), SHGFI_ICON | SHGFI_SMALLICON) && sfi.hIcon) {
                if (IconConverter::HIconToPixels(wic_, sfi.hIcon, entry.icon)) {
                    ++entry.iconVersion;
                }
                DestroyIcon(sfi.hIcon);
            }
        }
    }

    if (entry.tooltip.empty() && !entry.exeName.empty()) {
        // Strip .exe suffix as clean default tooltip
        std::wstring base = entry.exeName;
        if (base.size() > 4 && _wcsicmp(base.c_str() + base.size() - 4, L".exe") == 0) {
            base.resize(base.size() - 4);
        }
        entry.tooltip = std::move(base);
    }
}

bool TrayService::IsExplicitlyPinned(const std::wstring& stableKey) const {
    return !stableKey.empty() && pinnedKeys_.count(stableKey) > 0;
}

bool TrayService::IsShownOnTopBar(size_t index, int maxAutoVisible) const {
    if (index >= icons_.size()) return false;
    const auto& entry = icons_[index];
    if (entry.hidden) return false;

    if (!entry.stableKey.empty()) {
        if (pinnedKeys_.count(entry.stableKey) > 0) return true;
        if (overflowKeys_.count(entry.stableKey) > 0) return false;
    }

    // Auto-show up to maxAutoVisible unconfigured icons on TopBar, put remaining into Overflow drawer
    int autoCount = 0;
    for (size_t i = 0; i < icons_.size(); ++i) {
        const auto& e = icons_[i];
        if (e.hidden) continue;
        bool expPin = !e.stableKey.empty() && pinnedKeys_.count(e.stableKey) > 0;
        bool expOvf = !e.stableKey.empty() && overflowKeys_.count(e.stableKey) > 0;
        if (expPin || expOvf) continue;
        if (i == index) {
            return autoCount < maxAutoVisible;
        }
        ++autoCount;
    }
    return false;
}

std::vector<size_t> TrayService::GetTopBarVisibleIndices(int maxAutoVisible) const {
    std::vector<size_t> out;
    out.reserve(icons_.size());
    int autoCount = 0;
    for (size_t i = 0; i < icons_.size(); ++i) {
        const auto& e = icons_[i];
        if (e.hidden) continue;
        if (!e.stableKey.empty()) {
            if (pinnedKeys_.count(e.stableKey) > 0) {
                out.push_back(i);
                continue;
            }
            if (overflowKeys_.count(e.stableKey) > 0) {
                continue;
            }
        }
        if (autoCount < maxAutoVisible) {
            out.push_back(i);
        }
        ++autoCount;
    }
    return out;
}

void TrayService::SetPinnedToTopBar(const std::wstring& stableKey, bool pinned) {
    if (stableKey.empty()) return;
    if (pinned) {
        pinnedKeys_.insert(stableKey);
        overflowKeys_.erase(stableKey);
    } else {
        pinnedKeys_.erase(stableKey);
        overflowKeys_.insert(stableKey);
    }
    SavePinPreferences();
    NotifyChanged();
}

void TrayService::TogglePinnedToTopBar(size_t index, int maxAutoVisible) {
    if (index >= icons_.size()) return;
    bool currentlyShown = IsShownOnTopBar(index, maxAutoVisible);
    SetPinnedToTopBar(icons_[index].stableKey, !currentlyShown);
}

void TrayService::SendMouseEvent(size_t index, UINT mouseMsg, POINT screenPt) {
    if (index >= icons_.size()) return;
    const auto& entry = icons_[index];
    if (!entry.ownerHwnd || !IsWindow(entry.ownerHwnd) || entry.callbackMessage == 0) return;

    if (mouseMsg != WM_MOUSEMOVE) {
        EnsureTopmostZOrder();
        DWORD ownerPid = 0;
        GetWindowThreadProcessId(entry.ownerHwnd, &ownerPid);
        if (ownerPid != 0) {
            AllowSetForegroundWindow(ownerPid);
        }
        AllowSetForegroundWindow(ASFW_ANY);
    }

    if (entry.version >= NOTIFYICON_VERSION_4) {
        WPARAM wp = MAKEWPARAM(static_cast<WORD>(screenPt.x), static_cast<WORD>(screenPt.y));
        LPARAM lp = MAKELPARAM(mouseMsg, entry.uID);
        PostMessageW(entry.ownerHwnd, entry.callbackMessage, wp, lp);

        if (mouseMsg == WM_LBUTTONUP) {
            PostMessageW(entry.ownerHwnd, entry.callbackMessage, wp, MAKELPARAM(NIN_SELECT, entry.uID));
        } else if (mouseMsg == WM_RBUTTONUP) {
            PostMessageW(entry.ownerHwnd, entry.callbackMessage, wp, MAKELPARAM(WM_CONTEXTMENU, entry.uID));
        }
    } else {
        PostMessageW(entry.ownerHwnd, entry.callbackMessage, entry.uID, mouseMsg);
        if (mouseMsg == WM_RBUTTONUP && entry.version >= NOTIFYICON_VERSION) {
            PostMessageW(entry.ownerHwnd, entry.callbackMessage, entry.uID, WM_CONTEXTMENU);
        }
    }
}

void TrayService::SendPopupEvent(size_t index, bool open, POINT screenPt) {
    if (index >= icons_.size()) return;
    const auto& entry = icons_[index];
    if (!entry.ownerHwnd || !IsWindow(entry.ownerHwnd) || entry.callbackMessage == 0) return;

    EnsureTopmostZOrder();

    if (entry.version >= NOTIFYICON_VERSION_4) {
        if (open) {
            DWORD ownerPid = 0;
            GetWindowThreadProcessId(entry.ownerHwnd, &ownerPid);
            if (ownerPid != 0) AllowSetForegroundWindow(ownerPid);
            AllowSetForegroundWindow(ASFW_ANY);
        }
        WPARAM wp = MAKEWPARAM(static_cast<WORD>(screenPt.x), static_cast<WORD>(screenPt.y));
        LPARAM lp = MAKELPARAM(open ? NIN_POPUPOPEN : NIN_POPUPCLOSE, entry.uID);
        PostMessageW(entry.ownerHwnd, entry.callbackMessage, wp, lp);
    }
}

bool TrayService::ShouldShowDefaultTooltip(size_t index) const {
    if (index >= icons_.size()) return false;
    const auto& entry = icons_[index];
    if (entry.version >= NOTIFYICON_VERSION_4 && !entry.showStandardTip) {
        return false;
    }
    return true;
}

LRESULT CALLBACK TrayService::TrayWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    TrayService* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<TrayService*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->trayHwnd_ = hwnd;
    } else {
        self = reinterpret_cast<TrayService*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self) return self->HandleTrayMessage(msg, wParam, lParam);
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT TrayService::HandleTrayMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_COPYDATA && lParam) {
        return HandleCopyData(reinterpret_cast<const COPYDATASTRUCT*>(lParam));
    }
    return DefWindowProcW(trayHwnd_, msg, wParam, lParam);
}

LRESULT TrayService::HandleCopyData(const COPYDATASTRUCT* cds) {
    if (!cds || !cds->lpData) return FALSE;

    // dwData == 1: Shell_NotifyIcon (NIM_ADD / NIM_MODIFY / NIM_DELETE / NIM_SETVERSION)
    if (cds->dwData == 1) {
        if (cds->cbData < sizeof(SHELLTRAYDATA_HDR) + 24) return FALSE;
        const auto* hdr = reinterpret_cast<const SHELLTRAYDATA_HDR*>(cds->lpData);
        if (hdr->dwSignature != kTraySignature) return FALSE;

        const BYTE* payload = reinterpret_cast<const BYTE*>(cds->lpData) + sizeof(SHELLTRAYDATA_HDR);
        size_t payloadSize = cds->cbData - sizeof(SHELLTRAYDATA_HDR);

        NOTIFYICONDATA_WIRE nid{};
        std::memcpy(&nid, payload, std::min(payloadSize, sizeof(NOTIFYICONDATA_WIRE)));

        HWND owner = Handle32ToHwnd(nid.hWnd);
        bool hasGuidField = (nid.cbSize >= offsetof(NOTIFYICONDATA_WIRE, guidItem) + sizeof(GUID)) &&
                            ((nid.uFlags & NIF_GUID) != 0) && !IsZeroGuid(nid.guidItem);

        int idx = FindIconIndex(owner, nid.uID, hasGuidField ? &nid.guidItem : nullptr, hasGuidField);

        switch (hdr->dwMessage) {
        case NIM_ADD:
        case NIM_MODIFY: {
            if (idx < 0) {
                if (hdr->dwMessage == NIM_MODIFY) {
                    if (!owner || !IsWindow(owner)) return FALSE;
                }
                TrayIconEntry entry;
                entry.ownerHwnd = owner;
                entry.uID = nid.uID;
                icons_.push_back(std::move(entry));
                idx = static_cast<int>(icons_.size() - 1);
            }

            auto& e = icons_[idx];
            e.ownerHwnd = owner;
            e.uID = nid.uID;
            if (hasGuidField) {
                e.guid = nid.guidItem;
                e.hasGuid = true;
            }
            if (nid.uFlags & NIF_MESSAGE) {
                e.callbackMessage = nid.uCallbackMessage;
            }
            if (nid.uFlags & NIF_TIP) {
                size_t maxTip = (nid.cbSize <= 152) ? 64 : 128;
                size_t len = wcsnlen(nid.szTip, maxTip);
                e.tooltip.assign(nid.szTip, len);
                if (e.version >= NOTIFYICON_VERSION_4) {
                    e.showStandardTip = ((nid.uFlags & NIF_SHOWTIP) != 0);
                }
            } else if (e.version >= NOTIFYICON_VERSION_4 && (nid.uFlags & NIF_SHOWTIP)) {
                e.showStandardTip = true;
            }
            if (nid.uFlags & NIF_STATE) {
                if (nid.dwStateMask & NIS_HIDDEN) {
                    e.hidden = (nid.dwState & NIS_HIDDEN) != 0;
                }
            }
            if (nid.uFlags & NIF_ICON) {
                HICON hIcon = Handle32ToHicon(nid.hIcon);
                if (hIcon && wic_) {
                    if (IconConverter::HIconToPixels(wic_, hIcon, e.icon)) {
                        ++e.iconVersion;
                    }
                }
            }
            EnsureIconMetadata(e);
            NotifyChanged();
            return TRUE;
        }
        case NIM_DELETE: {
            if (idx >= 0) {
                icons_.erase(icons_.begin() + idx);
                NotifyChanged();
                return TRUE;
            }
            return FALSE;
        }
        case NIM_SETVERSION: {
            if (idx >= 0 && nid.cbSize >= offsetof(NOTIFYICONDATA_WIRE, uVersion) + sizeof(UINT)) {
                icons_[idx].version = nid.uVersion;
                if (nid.uVersion >= NOTIFYICON_VERSION_4) {
                    icons_[idx].showStandardTip = ((nid.uFlags & NIF_SHOWTIP) != 0);
                } else {
                    icons_[idx].showStandardTip = true;
                }
                return TRUE;
            }
            return FALSE;
        }
        case NIM_SETFOCUS:
            return TRUE;
        default:
            return FALSE;
        }
    }

    // dwData == 3: Shell_NotifyIconGetRect query (exact 40-byte wire struct)
    if (cds->dwData == 3 && cds->cbData >= sizeof(TRAY_RECT_QUERY)) {
        const auto* q = reinterpret_cast<const TRAY_RECT_QUERY*>(cds->lpData);
        if (q->dwSignature != kTraySignature) return 0;

        HWND owner = Handle32ToHwnd(q->hWnd);
        bool useGuid = !IsZeroGuid(q->guidItem);
        int idx = FindIconIndex(owner, q->uID, &q->guidItem, useGuid);
        if (idx >= 0) {
            const RECT& r = icons_[idx].lastScreenRect;
            if (q->dwMessage == 1) {
                return MAKELONG(static_cast<SHORT>(r.left), static_cast<SHORT>(r.top));
            }
            if (q->dwMessage == 2) {
                LONG w = std::max<LONG>(1, r.right - r.left);
                LONG h = std::max<LONG>(1, r.bottom - r.top);
                return MAKELONG(static_cast<SHORT>(w), static_cast<SHORT>(h));
            }
        }
        return 0;
    }

    return FALSE;
}

void TrayService::NotifyChanged() {
    if (onChanged_) onChanged_();
}

} // namespace PaperShell
