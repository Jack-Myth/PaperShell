#include "ui/ClipboardHistoryWindow.h"
#include "render/PaperTheme.h"

#include <shellapi.h>
#include <shlobj.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace PaperShell {

namespace {

constexpr wchar_t kClipboardClass[] = L"PaperShellClipboardHistory";
constexpr UINT_PTR kTimerAutoPaste  = 1;

constexpr float kPanelW       = 364.0f;
constexpr float kPanelH       = 476.0f;
constexpr float kHeaderH      = 48.0f;
constexpr float kSidePad      = 12.0f;
constexpr float kCardGap      = 8.0f;
constexpr size_t kMaxUnpinned = 40;

std::wstring CurrentTimeHHMM() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t buf[16]{};
    swprintf_s(buf, L"%02d:%02d", st.wHour, st.wMinute);
    return buf;
}

uint64_t HashBytes(const uint8_t* data, size_t len) {
    uint64_t h = 14695981039346656037ULL;
    size_t sample = std::min<size_t>(len, 16384);
    for (size_t i = 0; i < sample; ++i) {
        h ^= data[i];
        h *= 1099511628211ULL;
    }
    h ^= static_cast<uint64_t>(len);
    h *= 1099511628211ULL;
    return h;
}

std::wstring BuildTextPreview(const std::wstring& raw) {
    std::wstring out;
    out.reserve(std::min<size_t>(raw.size(), 240));
    int lineCount = 0;
    bool lastWasSpace = false;

    size_t start = 0;
    while (start < raw.size() && (raw[start] == L' ' || raw[start] == L'\t' || raw[start] == L'\r' || raw[start] == L'\n')) {
        ++start;
    }

    for (size_t i = start; i < raw.size() && out.size() < 220; ++i) {
        wchar_t ch = raw[i];
        if (ch == L'\r') continue;
        if (ch == L'\n') {
            if (lineCount >= 2) {
                out.append(L" …");
                break;
            }
            out.push_back(L'\n');
            ++lineCount;
            lastWasSpace = true;
            continue;
        }
        if (ch == L'\t') ch = L' ';
        if (ch == L' ') {
            if (!lastWasSpace) out.push_back(L' ');
            lastWasSpace = true;
        } else {
            out.push_back(ch);
            lastWasSpace = false;
        }
    }
    while (!out.empty() && (out.back() == L' ' || out.back() == L'\n')) out.pop_back();
    return out;
}

bool IsAllWhitespace(const std::wstring& s) {
    for (wchar_t ch : s) {
        if (ch != L' ' && ch != L'\t' && ch != L'\r' && ch != L'\n') return false;
    }
    return true;
}

std::wstring FileBaseName(const std::wstring& path) {
    size_t pos = path.find_last_of(L"\\/");
    return (pos != std::wstring::npos) ? path.substr(pos + 1) : path;
}

bool DibToThumbPixels(IWICImagingFactory* wic, const std::vector<uint8_t>& dibBytes, UINT& outW, UINT& outH, IconPixels& outPixels) {
    if (!wic || dibBytes.size() < sizeof(BITMAPINFOHEADER)) return false;
    const auto* bi = reinterpret_cast<const BITMAPINFO*>(dibBytes.data());
    const auto& hdr = bi->bmiHeader;
    if (hdr.biSize < sizeof(BITMAPINFOHEADER) || hdr.biWidth <= 0 || hdr.biHeight == 0) return false;

    outW = static_cast<UINT>(hdr.biWidth);
    outH = static_cast<UINT>(std::abs(hdr.biHeight));

    size_t paletteBytes = 0;
    if (hdr.biBitCount <= 8) {
        DWORD colors = hdr.biClrUsed ? hdr.biClrUsed : (1u << hdr.biBitCount);
        paletteBytes = static_cast<size_t>(colors) * sizeof(RGBQUAD);
    } else if (hdr.biCompression == BI_BITFIELDS && hdr.biSize == sizeof(BITMAPINFOHEADER)) {
        paletteBytes = 3 * sizeof(DWORD);
    }
    size_t pixelOffset = static_cast<size_t>(hdr.biSize) + paletteBytes;
    if (pixelOffset >= dibBytes.size()) return false;

    HDC hdc = GetDC(nullptr);
    if (!hdc) return false;
    HBITMAP hBmp = CreateDIBitmap(
        hdc,
        &hdr,
        CBM_INIT,
        dibBytes.data() + pixelOffset,
        bi,
        DIB_RGB_COLORS
    );
    ReleaseDC(nullptr, hdc);
    if (!hBmp) return false;

    bool ok = IconConverter::HBitmapToPixels(hBmp, outPixels);
    DeleteObject(hBmp);
    if (ok && outPixels.IsValid()) {
        IconConverter::DownscalePixels(wic, outPixels, 280);
        return true;
    }
    return false;
}

} // namespace

bool ClipboardHistoryWindow::Initialize(HINSTANCE hInst, const D2DContext& d2d, const ShellSettings& settings) {
    Shutdown();
    d2d_ = &d2d;
    settings_ = settings;

    cfExcludeMonitor_ = RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
    cfCanIncludeHistory_ = RegisterClipboardFormatW(L"CanIncludeInClipboardHistory");

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &ClipboardHistoryWindow::WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kClipboardClass;
    RegisterClassExW(&wc);

    UINT dpi = GetDpiForSystem();
    UINT pxW = static_cast<UINT>(std::lround(kPanelW * dpi / 96.0f));
    UINT pxH = static_cast<UINT>(std::lround(kPanelH * dpi / 96.0f));

    hwnd_ = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP,
        kClipboardClass,
        L"PaperShell Clipboard",
        WS_POPUP,
        0, 0, static_cast<int>(pxW), static_cast<int>(pxH),
        nullptr, nullptr, hInst, this
    );
    if (!hwnd_) return false;

    dpi = GetDpiForWindow(hwnd_);
    pxW = static_cast<UINT>(std::lround(kPanelW * dpi / 96.0f));
    pxH = static_cast<UINT>(std::lround(kPanelH * dpi / 96.0f));

    if (!surface_.Initialize(*d2d_, hwnd_, pxW, pxH, static_cast<float>(dpi))) {
        Shutdown();
        return false;
    }

    surface_.GetContext()->CreateSolidColorBrush(PaperTheme::InkPrimary, &solidBrush_);
    float texStrength = static_cast<float>(settings_.textureStrengthPct) / 100.0f;
    d2d_->GetTextures().CreateTintedPaperBrush(surface_.GetContext(), PaperTheme::PaperBase, paperBrush_, texStrength);

    d2d_->CreateTextFormat(13.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, fontTitle_, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    d2d_->CreateTextFormat(12.0f, DWRITE_FONT_WEIGHT_NORMAL,    fontBody_,  DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    d2d_->CreateTextFormat(10.5f, DWRITE_FONT_WEIGHT_NORMAL,    fontSmall_, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    d2d_->CreateTextFormat(10.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, fontBadge_, DWRITE_TEXT_ALIGNMENT_CENTER,  DWRITE_PARAGRAPH_ALIGNMENT_CENTER);

    if (fontBody_) {
        fontBody_->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        DWRITE_TRIMMING trim{ DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
        ComPtr<IDWriteInlineObject> ellipsis;
        if (SUCCEEDED(d2d_->GetDWriteFactory()->CreateEllipsisTrimmingSign(fontBody_.Get(), &ellipsis))) {
            fontBody_->SetTrimming(&trim, ellipsis.Get());
        }
    }

    listenerInstalled_ = AddClipboardFormatListener(hwnd_) != FALSE;
    lastClipboardSeq_ = GetClipboardSequenceNumber();
    return true;
}

void ClipboardHistoryWindow::Shutdown() {
    if (hwnd_) {
        KillTimer(hwnd_, kTimerAutoPaste);
        if (listenerInstalled_) {
            RemoveClipboardFormatListener(hwnd_);
            listenerInstalled_ = false;
        }
    }
    entries_.clear();
    cards_.clear();
    paperBrush_.Reset();
    solidBrush_.Reset();
    fontTitle_.Reset();
    fontBody_.Reset();
    fontSmall_.Reset();
    fontBadge_.Reset();
    surface_.Shutdown();
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    visible_ = false;
    pendingPaste_ = false;
}

void ClipboardHistoryWindow::ApplySettings(const ShellSettings& settings, bool rebuildTextures) {
    settings_ = settings;
    if (rebuildTextures && d2d_ && surface_.GetContext()) {
        float texStrength = static_cast<float>(settings_.textureStrengthPct) / 100.0f;
        d2d_->GetTextures().CreateTintedPaperBrush(surface_.GetContext(), PaperTheme::PaperBase, paperBrush_, texStrength);
        if (visible_) Render();
    }
}

void ClipboardHistoryWindow::Toggle() {
    if (visible_) Close();
    else Open();
}

void ClipboardHistoryWindow::Open() {
    if (!hwnd_) return;

    HWND fg = GetForegroundWindow();
    if (fg && fg != hwnd_) {
        wchar_t cls[64]{};
        GetClassNameW(fg, cls, ARRAYSIZE(cls));
        if (wcscmp(cls, L"PaperShellStart") != 0 &&
            wcscmp(cls, L"PaperShellTaskView") != 0 &&
            wcscmp(cls, L"PaperShellTopBar") != 0 &&
            wcscmp(cls, L"PaperShellDock") != 0) {
            prevForegroundHwnd_ = fg;
        }
    }

    // Catch up if clipboard changed before listener was ready
    DWORD seq = GetClipboardSequenceNumber();
    if (seq != lastClipboardSeq_ && entries_.empty()) {
        CaptureClipboard();
    }

    scrollY_ = 0.0f;
    hoverCard_ = -1;
    hoverPinBtn_ = false;
    hoverDelBtn_ = false;
    hoverClearBtn_ = false;
    selectedIdx_ = entries_.empty() ? -1 : 0;

    PositionNearCursor();
    RebuildLayout();
    visible_ = true;
    Render();

    AllowSetForegroundWindow(ASFW_ANY);
    SetForegroundWindow(hwnd_);
}

void ClipboardHistoryWindow::Close() {
    if (!hwnd_ || !visible_) return;
    visible_ = false;
    ShowWindow(hwnd_, SW_HIDE);
}

bool ClipboardHistoryWindow::IsClipboardExcluded() const {
    if (cfExcludeMonitor_ && IsClipboardFormatAvailable(cfExcludeMonitor_)) {
        return true;
    }
    if (cfCanIncludeHistory_ && IsClipboardFormatAvailable(cfCanIncludeHistory_)) {
        HANDLE h = GetClipboardData(cfCanIncludeHistory_);
        if (h) {
            const auto* flag = static_cast<const DWORD*>(GlobalLock(h));
            bool disallow = (flag && *flag == 0);
            GlobalUnlock(h);
            if (disallow) return true;
        }
    }
    return false;
}

void ClipboardHistoryWindow::CaptureClipboard() {
    DWORD seq = GetClipboardSequenceNumber();
    lastClipboardSeq_ = seq;

    if (ignoreNextUpdate_) {
        ignoreNextUpdate_ = false;
        return;
    }

    // Briefly retry OpenClipboard if another app is still flushing its data
    bool opened = false;
    for (int attempt = 0; attempt < 4; ++attempt) {
        if (OpenClipboard(hwnd_)) {
            opened = true;
            break;
        }
        Sleep(12);
    }
    if (!opened) return;

    if (IsClipboardExcluded()) {
        CloseClipboard();
        return;
    }

    ClipEntry item;
    bool captured = false;

    // 1. File list (CF_HDROP)
    if (IsClipboardFormatAvailable(CF_HDROP)) {
        HANDLE hDrop = GetClipboardData(CF_HDROP);
        if (hDrop) {
            auto hd = reinterpret_cast<HDROP>(hDrop);
            UINT count = DragQueryFileW(hd, 0xFFFFFFFF, nullptr, 0);
            for (UINT i = 0; i < count; ++i) {
                UINT len = DragQueryFileW(hd, i, nullptr, 0);
                std::wstring path(len + 1, L'\0');
                DragQueryFileW(hd, i, path.data(), len + 1);
                path.resize(wcslen(path.c_str()));
                if (!path.empty()) item.files.push_back(std::move(path));
            }
            if (!item.files.empty()) {
                item.kind = ClipKind::Files;
                if (item.files.size() == 1) {
                    item.filesSummary = FileBaseName(item.files[0]);
                } else {
                    item.filesSummary = FileBaseName(item.files[0]) + L" 等 " + std::to_wstring(item.files.size()) + L" 个项目";
                }
                captured = true;
            }
        }
    }

    // 2. Unicode Text (CF_UNICODETEXT)
    if (!captured && IsClipboardFormatAvailable(CF_UNICODETEXT)) {
        HANDLE hText = GetClipboardData(CF_UNICODETEXT);
        if (hText) {
            const auto* ptr = static_cast<const wchar_t*>(GlobalLock(hText));
            if (ptr) {
                size_t maxChars = GlobalSize(hText) / sizeof(wchar_t);
                size_t len = wcsnlen(ptr, maxChars);
                std::wstring text(ptr, len);
                GlobalUnlock(hText);
                if (!text.empty() && !IsAllWhitespace(text)) {
                    item.kind = ClipKind::Text;
                    item.text = std::move(text);
                    item.previewText = BuildTextPreview(item.text);
                    captured = true;
                }
            } else {
                GlobalUnlock(hText);
            }
        }
    }

    // 3. Image / Screenshot (CF_DIB)
    if (!captured && IsClipboardFormatAvailable(CF_DIB)) {
        HANDLE hDib = GetClipboardData(CF_DIB);
        if (hDib) {
            SIZE_T bytes = GlobalSize(hDib);
            // Cap individual cached screenshot at 32 MB to keep memory footprint sensible
            if (bytes >= sizeof(BITMAPINFOHEADER) && bytes <= 32u * 1024u * 1024u) {
                const auto* raw = static_cast<const uint8_t*>(GlobalLock(hDib));
                if (raw) {
                    item.dibBytes.assign(raw, raw + bytes);
                    GlobalUnlock(hDib);
                    if (d2d_ && DibToThumbPixels(d2d_->GetWICFactory(), item.dibBytes, item.imgWidth, item.imgHeight, item.thumbPixels)) {
                        item.kind = ClipKind::Image;
                        item.imageHash = HashBytes(item.dibBytes.data(), item.dibBytes.size());
                        captured = true;
                    }
                } else {
                    GlobalUnlock(hDib);
                }
            }
        }
    }

    CloseClipboard();
    if (!captured) return;

    item.id = nextId_++;
    item.timeLabel = CurrentTimeHHMM();

    // Deduplicate against existing entries
    for (size_t i = 0; i < entries_.size(); ++i) {
        auto& existing = entries_[i];
        bool same = false;
        if (existing.kind == item.kind) {
            if (item.kind == ClipKind::Text) {
                same = (existing.text == item.text);
            } else if (item.kind == ClipKind::Image) {
                same = (existing.imageHash == item.imageHash &&
                        existing.imgWidth == item.imgWidth &&
                        existing.imgHeight == item.imgHeight &&
                        existing.dibBytes.size() == item.dibBytes.size());
            } else if (item.kind == ClipKind::Files) {
                same = (existing.files == item.files);
            }
        }
        if (same) {
            existing.timeLabel = item.timeLabel;
            if (!existing.pinned) {
                ClipEntry moved = std::move(existing);
                entries_.erase(entries_.begin() + static_cast<ptrdiff_t>(i));
                entries_.insert(entries_.begin(), std::move(moved));
                SortEntriesByPin();
            }
            if (visible_) {
                RebuildLayout();
                Render();
            }
            return;
        }
    }

    entries_.insert(entries_.begin(), std::move(item));
    SortEntriesByPin();
    TrimUnpinned();

    if (visible_) {
        if (selectedIdx_ < 0 && !entries_.empty()) selectedIdx_ = 0;
        RebuildLayout();
        Render();
    }
}

void ClipboardHistoryWindow::SortEntriesByPin() {
    std::stable_partition(entries_.begin(), entries_.end(), [](const ClipEntry& e) {
        return e.pinned;
    });
}

void ClipboardHistoryWindow::TrimUnpinned() {
    size_t unpinned = 0;
    for (size_t i = 0; i < entries_.size(); ) {
        if (!entries_[i].pinned) {
            ++unpinned;
            if (unpinned > kMaxUnpinned) {
                entries_.erase(entries_.begin() + static_cast<ptrdiff_t>(i));
                continue;
            }
        }
        ++i;
    }
}

void ClipboardHistoryWindow::EnsureThumbBitmap(ClipEntry& entry) {
    if (entry.kind != ClipKind::Image || entry.thumbBitmap || !entry.thumbPixels.IsValid() || !surface_.GetContext()) return;
    IconConverter::PixelsToD2DBitmap(surface_.GetContext(), entry.thumbPixels, entry.thumbBitmap);
}

bool ClipboardHistoryWindow::WriteEntryToClipboard(const ClipEntry& entry) {
    if (!OpenClipboard(hwnd_)) return false;
    ignoreNextUpdate_ = true;
    EmptyClipboard();

    bool ok = false;
    if (entry.kind == ClipKind::Text) {
        size_t bytes = (entry.text.size() + 1) * sizeof(wchar_t);
        HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
        if (hMem) {
            auto* dst = static_cast<wchar_t*>(GlobalLock(hMem));
            if (dst) {
                std::memcpy(dst, entry.text.c_str(), bytes);
                GlobalUnlock(hMem);
                ok = (SetClipboardData(CF_UNICODETEXT, hMem) != nullptr);
            }
            if (!ok) GlobalFree(hMem);
        }
    } else if (entry.kind == ClipKind::Image && !entry.dibBytes.empty()) {
        HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, entry.dibBytes.size());
        if (hMem) {
            auto* dst = GlobalLock(hMem);
            if (dst) {
                std::memcpy(dst, entry.dibBytes.data(), entry.dibBytes.size());
                GlobalUnlock(hMem);
                ok = (SetClipboardData(CF_DIB, hMem) != nullptr);
            }
            if (!ok) GlobalFree(hMem);
        }
    } else if (entry.kind == ClipKind::Files && !entry.files.empty()) {
        std::wstring multiSz;
        for (const auto& f : entry.files) {
            multiSz.append(f);
            multiSz.push_back(L'\0');
        }
        multiSz.push_back(L'\0');
        size_t dropBytes = sizeof(DROPFILES) + multiSz.size() * sizeof(wchar_t);
        HGLOBAL hDrop = GlobalAlloc(GHND, dropBytes);
        if (hDrop) {
            auto* df = static_cast<DROPFILES*>(GlobalLock(hDrop));
            if (df) {
                df->pFiles = sizeof(DROPFILES);
                df->fWide = TRUE;
                std::memcpy(reinterpret_cast<uint8_t*>(df) + sizeof(DROPFILES), multiSz.data(), multiSz.size() * sizeof(wchar_t));
                GlobalUnlock(hDrop);
                ok = (SetClipboardData(CF_HDROP, hDrop) != nullptr);
            }
            if (!ok) GlobalFree(hDrop);
        }
    }

    CloseClipboard();
    if (!ok) {
        ignoreNextUpdate_ = false;
    }
    return ok;
}

void ClipboardHistoryWindow::PasteEntry(size_t entryIdx) {
    if (entryIdx >= entries_.size()) return;
    if (!WriteEntryToClipboard(entries_[entryIdx])) {
        Close();
        return;
    }

    // Bubble non-pinned item to the top of unpinned list for convenience
    if (!entries_[entryIdx].pinned && entryIdx > 0) {
        ClipEntry moved = std::move(entries_[entryIdx]);
        entries_.erase(entries_.begin() + static_cast<ptrdiff_t>(entryIdx));
        entries_.insert(entries_.begin(), std::move(moved));
        SortEntriesByPin();
    }

    Close();
    if (prevForegroundHwnd_ && IsWindow(prevForegroundHwnd_)) {
        SetForegroundWindow(prevForegroundHwnd_);
        pendingPaste_ = true;
        SetTimer(hwnd_, kTimerAutoPaste, 45, nullptr);
    }
}

void ClipboardHistoryWindow::SendPasteKeystroke() {
    INPUT inputs[4]{};
    inputs[0].type = INPUT_KEYBOARD;
    inputs[0].ki.wVk = VK_CONTROL;
    inputs[1].type = INPUT_KEYBOARD;
    inputs[1].ki.wVk = 'V';
    inputs[2].type = INPUT_KEYBOARD;
    inputs[2].ki.wVk = 'V';
    inputs[2].ki.dwFlags = KEYEVENTF_KEYUP;
    inputs[3].type = INPUT_KEYBOARD;
    inputs[3].ki.wVk = VK_CONTROL;
    inputs[3].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(4, inputs, sizeof(INPUT));
}

void ClipboardHistoryWindow::TogglePin(size_t entryIdx) {
    if (entryIdx >= entries_.size()) return;
    uint64_t id = entries_[entryIdx].id;
    entries_[entryIdx].pinned = !entries_[entryIdx].pinned;
    SortEntriesByPin();
    TrimUnpinned();
    for (size_t i = 0; i < entries_.size(); ++i) {
        if (entries_[i].id == id) {
            selectedIdx_ = static_cast<int>(i);
            break;
        }
    }
    RebuildLayout();
    Render();
}

void ClipboardHistoryWindow::DeleteEntry(size_t entryIdx) {
    if (entryIdx >= entries_.size()) return;
    entries_.erase(entries_.begin() + static_cast<ptrdiff_t>(entryIdx));
    if (entries_.empty()) {
        selectedIdx_ = -1;
    } else if (selectedIdx_ >= static_cast<int>(entries_.size())) {
        selectedIdx_ = static_cast<int>(entries_.size()) - 1;
    }
    hoverCard_ = -1;
    RebuildLayout();
    Render();
}

void ClipboardHistoryWindow::ClearUnpinned() {
    entries_.erase(
        std::remove_if(entries_.begin(), entries_.end(), [](const ClipEntry& e) { return !e.pinned; }),
        entries_.end()
    );
    selectedIdx_ = entries_.empty() ? -1 : 0;
    scrollY_ = 0.0f;
    hoverCard_ = -1;
    RebuildLayout();
    Render();
}

void ClipboardHistoryWindow::PositionNearCursor() {
    POINT cursor{};
    GetCursorPos(&cursor);
    HMONITOR mon = MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) return;

    UINT dpi = GetDpiForWindow(hwnd_);
    float scale = static_cast<float>(dpi) / 96.0f;
    int pxW = static_cast<int>(std::lround(kPanelW * scale));
    int pxH = static_cast<int>(std::lround(kPanelH * scale));
    int margin = static_cast<int>(std::lround(12.0f * scale));

    int x = cursor.x + margin;
    int y = cursor.y + margin;

    RECT wa = mi.rcWork;
    if (x + pxW + margin > wa.right) x = cursor.x - pxW - margin;
    if (y + pxH + margin > wa.bottom) y = cursor.y - pxH - margin;
    x = std::clamp<int>(x, wa.left + margin, std::max<int>(wa.left + margin, wa.right - pxW - margin));
    y = std::clamp<int>(y, wa.top + margin, std::max<int>(wa.top + margin, wa.bottom - pxH - margin));

    surface_.Resize(static_cast<UINT>(pxW), static_cast<UINT>(pxH), static_cast<float>(dpi));
    SetWindowPos(hwnd_, HWND_TOPMOST, x, y, pxW, pxH, SWP_SHOWWINDOW);
}

void ClipboardHistoryWindow::RebuildLayout() {
    cards_.clear();
    float w = surface_.DipWidth();
    float h = surface_.DipHeight();

    clearBtnRect_ = D2D1::RectF(w - kSidePad - 72.0f, 11.0f, w - kSidePad, kHeaderH - 11.0f);

    float y = kHeaderH + 8.0f - scrollY_;
    float cardW = w - kSidePad * 2.0f;
    bool prevWasPinned = false;

    for (size_t i = 0; i < entries_.size(); ++i) {
        const auto& e = entries_[i];
        if (i > 0 && prevWasPinned && !e.pinned) {
            y += 10.0f; // Extra breathing room between pinned and recent sections
        }
        prevWasPinned = e.pinned;

        float cardH = 74.0f;
        if (e.kind == ClipKind::Image) {
            cardH = 104.0f;
        } else if (e.kind == ClipKind::Files) {
            cardH = 62.0f;
        } else {
            size_t nl = static_cast<size_t>(std::count(e.previewText.begin(), e.previewText.end(), L'\n'));
            if (nl == 0 && e.previewText.size() <= 32) cardH = 56.0f;
            else if (nl <= 1 && e.previewText.size() <= 72) cardH = 72.0f;
            else cardH = 88.0f;
        }

        CardLayout cl;
        cl.entryIndex = i;
        cl.cardRect = D2D1::RectF(kSidePad, y, kSidePad + cardW, y + cardH);
        cl.delBtnRect = D2D1::RectF(cl.cardRect.right - 28.0f, cl.cardRect.top + 8.0f, cl.cardRect.right - 6.0f, cl.cardRect.top + 30.0f);
        cl.pinBtnRect = D2D1::RectF(cl.delBtnRect.left - 26.0f, cl.cardRect.top + 8.0f, cl.delBtnRect.left - 4.0f, cl.cardRect.top + 30.0f);
        cards_.push_back(cl);
        y += cardH + kCardGap;
    }

    float contentBottom = y + scrollY_ + 8.0f;
    float viewH = h;
    maxScrollY_ = std::max(0.0f, contentBottom - viewH);
    ClampScroll();
}

void ClipboardHistoryWindow::ClampScroll() {
    float clamped = std::clamp(scrollY_, 0.0f, maxScrollY_);
    if (std::fabs(clamped - scrollY_) > 0.1f) {
        float delta = clamped - scrollY_;
        scrollY_ = clamped;
        for (auto& c : cards_) {
            c.cardRect.top -= delta;
            c.cardRect.bottom -= delta;
            c.pinBtnRect.top -= delta;
            c.pinBtnRect.bottom -= delta;
            c.delBtnRect.top -= delta;
            c.delBtnRect.bottom -= delta;
        }
    }
}

void ClipboardHistoryWindow::EnsureSelectedVisible() {
    if (selectedIdx_ < 0 || selectedIdx_ >= static_cast<int>(cards_.size())) return;
    const auto& r = cards_[static_cast<size_t>(selectedIdx_)].cardRect;
    float topLimit = kHeaderH + 8.0f;
    float bottomLimit = surface_.DipHeight() - 10.0f;
    if (r.top < topLimit) {
        scrollY_ -= (topLimit - r.top);
        RebuildLayout();
    } else if (r.bottom > bottomLimit) {
        scrollY_ += (r.bottom - bottomLimit);
        RebuildLayout();
    }
}

bool ClipboardHistoryWindow::HitRect(const D2D1_RECT_F& r, float x, float y) {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

void ClipboardHistoryWindow::Render() {
    if (!hwnd_ || !visible_ || !surface_.GetContext()) return;

    auto* ctx = surface_.BeginDraw();
    if (!ctx) return;

    float w = surface_.DipWidth();
    float h = surface_.DipHeight();

    ctx->Clear(D2D1::ColorF(0, 0, 0, 0));

    // Outer cotton-paper panel card
    D2D1_ROUNDED_RECT panelRr = D2D1::RoundedRect(D2D1::RectF(1.0f, 1.0f, w - 1.0f, h - 1.0f), 12.0f, 12.0f);
    if (paperBrush_) {
        ctx->FillRoundedRectangle(panelRr, paperBrush_.Get());
    } else {
        solidBrush_->SetColor(PaperTheme::PaperBase);
        ctx->FillRoundedRectangle(panelRr, solidBrush_.Get());
    }
    solidBrush_->SetColor(PaperTheme::EdgeStrong);
    ctx->DrawRoundedRectangle(panelRr, solidBrush_.Get(), 1.2f);

    // Header title + count badge
    solidBrush_->SetColor(PaperTheme::InkPrimary);
    std::wstring title = L"剪贴板";
    ctx->DrawTextW(title.c_str(), static_cast<UINT32>(title.size()), fontTitle_.Get(),
                   D2D1::RectF(kSidePad + 4.0f, 0.0f, 140.0f, kHeaderH), solidBrush_.Get());

    if (!entries_.empty()) {
        std::wstring cnt = std::to_wstring(entries_.size());
        D2D1_ROUNDED_RECT badgeRr = D2D1::RoundedRect(D2D1::RectF(72.0f, 14.0f, 102.0f, kHeaderH - 14.0f), 9.0f, 9.0f);
        solidBrush_->SetColor(PaperTheme::AccentPenSoft);
        ctx->FillRoundedRectangle(badgeRr, solidBrush_.Get());
        solidBrush_->SetColor(PaperTheme::AccentPen);
        ctx->DrawTextW(cnt.c_str(), static_cast<UINT32>(cnt.size()), fontBadge_.Get(), badgeRr.rect, solidBrush_.Get());
    }

    // Clear unpinned button
    bool hasUnpinned = false;
    for (const auto& e : entries_) {
        if (!e.pinned) { hasUnpinned = true; break; }
    }
    D2D1_ROUNDED_RECT clearRr = D2D1::RoundedRect(clearBtnRect_, 6.0f, 6.0f);
    if (hasUnpinned && hoverClearBtn_) {
        solidBrush_->SetColor(PaperTheme::AccentPenSoft);
        ctx->FillRoundedRectangle(clearRr, solidBrush_.Get());
    }
    solidBrush_->SetColor(hasUnpinned ? PaperTheme::InkSecondary : PaperTheme::InkMuted);
    const wchar_t* clearTxt = L"清空未置顶";
    ctx->DrawTextW(clearTxt, static_cast<UINT32>(wcslen(clearTxt)), fontBadge_.Get(), clearBtnRect_, solidBrush_.Get());

    // Header separator
    solidBrush_->SetColor(PaperTheme::EdgeHairline);
    ctx->DrawLine(D2D1::Point2F(kSidePad, kHeaderH), D2D1::Point2F(w - kSidePad, kHeaderH), solidBrush_.Get(), 1.0f);

    // Clipped scrollable content region
    ctx->PushAxisAlignedClip(D2D1::RectF(2.0f, kHeaderH + 1.0f, w - 2.0f, h - 2.0f), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

    if (entries_.empty()) {
        solidBrush_->SetColor(PaperTheme::InkMuted);
        const wchar_t* emptyMsg = L"剪贴板历史为空\n复制文字、图片或文件后会显示在这里";
        fontBody_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        ctx->DrawTextW(emptyMsg, static_cast<UINT32>(wcslen(emptyMsg)), fontBody_.Get(),
                       D2D1::RectF(24.0f, kHeaderH + 150.0f, w - 24.0f, kHeaderH + 240.0f), solidBrush_.Get());
        fontBody_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    } else {
        bool prevWasPinned = false;
        for (size_t i = 0; i < cards_.size(); ++i) {
            const auto& cl = cards_[i];
            auto& e = entries_[cl.entryIndex];

            if (i > 0 && prevWasPinned && !e.pinned) {
                float divY = cl.cardRect.top - 9.0f;
                if (divY > kHeaderH && divY < h) {
                    solidBrush_->SetColor(PaperTheme::EdgeStrong);
                    ctx->DrawLine(D2D1::Point2F(kSidePad + 8.0f, divY), D2D1::Point2F(w - kSidePad - 8.0f, divY), solidBrush_.Get(), 1.0f);
                }
            }
            prevWasPinned = e.pinned;

            if (cl.cardRect.bottom < kHeaderH || cl.cardRect.top > h) continue;

            bool isHover = (static_cast<int>(i) == hoverCard_);
            bool isSel = (static_cast<int>(i) == selectedIdx_);

            // Card background (slightly brighter warm paper card)
            D2D1_ROUNDED_RECT cRr = D2D1::RoundedRect(cl.cardRect, 8.0f, 8.0f);
            if (isHover) {
                solidBrush_->SetColor(D2D1::ColorF(0.995f, 0.990f, 0.975f, 1.0f));
            } else if (e.pinned) {
                solidBrush_->SetColor(D2D1::ColorF(0.985f, 0.968f, 0.922f, 1.0f));
            } else {
                solidBrush_->SetColor(PaperTheme::PaperCard);
            }
            ctx->FillRoundedRectangle(cRr, solidBrush_.Get());

            // Left accent strip for pinned items
            if (e.pinned) {
                D2D1_ROUNDED_RECT stripRr = D2D1::RoundedRect(
                    D2D1::RectF(cl.cardRect.left + 2.0f, cl.cardRect.top + 8.0f, cl.cardRect.left + 5.5f, cl.cardRect.bottom - 8.0f),
                    2.0f, 2.0f
                );
                solidBrush_->SetColor(PaperTheme::AccentPen);
                ctx->FillRoundedRectangle(stripRr, solidBrush_.Get());
            }

            // Card border
            if (isSel) {
                solidBrush_->SetColor(PaperTheme::AccentPen);
                ctx->DrawRoundedRectangle(cRr, solidBrush_.Get(), 1.5f);
            } else {
                solidBrush_->SetColor(isHover ? PaperTheme::EdgeStrong : PaperTheme::EdgeHairline);
                ctx->DrawRoundedRectangle(cRr, solidBrush_.Get(), 1.0f);
            }

            // Content area (leaving room on the right for pin/delete action icons)
            float contentLeft = cl.cardRect.left + (e.pinned ? 13.0f : 11.0f);
            float contentRight = cl.pinBtnRect.left - 8.0f;

            if (e.kind == ClipKind::Text) {
                solidBrush_->SetColor(PaperTheme::InkPrimary);
                D2D1_RECT_F txtRc = D2D1::RectF(contentLeft, cl.cardRect.top + 9.0f, contentRight, cl.cardRect.bottom - 20.0f);
                ctx->DrawTextW(e.previewText.c_str(), static_cast<UINT32>(e.previewText.size()), fontBody_.Get(), txtRc, solidBrush_.Get());
            } else if (e.kind == ClipKind::Image) {
                EnsureThumbBitmap(e);
                float imgBoxH = cl.cardRect.bottom - cl.cardRect.top - 28.0f;
                float imgBoxW = std::min(168.0f, contentRight - contentLeft);
                D2D1_RECT_F imgBox = D2D1::RectF(contentLeft, cl.cardRect.top + 8.0f, contentLeft + imgBoxW, cl.cardRect.top + 8.0f + imgBoxH);
                if (e.thumbBitmap) {
                    D2D1_SIZE_F bmpSz = e.thumbBitmap->GetSize();
                    float s = std::min(imgBoxW / std::max(1.0f, bmpSz.width), imgBoxH / std::max(1.0f, bmpSz.height));
                    float dw = bmpSz.width * s;
                    float dh = bmpSz.height * s;
                    D2D1_RECT_F dst = D2D1::RectF(imgBox.left, imgBox.top + (imgBoxH - dh) * 0.5f, imgBox.left + dw, imgBox.top + (imgBoxH + dh) * 0.5f);
                    ctx->DrawBitmap(e.thumbBitmap.Get(), dst, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                    solidBrush_->SetColor(PaperTheme::EdgeHairline);
                    ctx->DrawRectangle(dst, solidBrush_.Get(), 1.0f);
                }
                wchar_t dimBuf[64]{};
                swprintf_s(dimBuf, L"图片 · %u × %u", e.imgWidth, e.imgHeight);
                solidBrush_->SetColor(PaperTheme::InkSecondary);
                ctx->DrawTextW(dimBuf, static_cast<UINT32>(wcslen(dimBuf)), fontSmall_.Get(),
                               D2D1::RectF(contentLeft, cl.cardRect.bottom - 20.0f, contentRight, cl.cardRect.bottom - 4.0f), solidBrush_.Get());
            } else if (e.kind == ClipKind::Files) {
                D2D1_ROUNDED_RECT tagRr = D2D1::RoundedRect(D2D1::RectF(contentLeft, cl.cardRect.top + 10.0f, contentLeft + 36.0f, cl.cardRect.top + 28.0f), 4.0f, 4.0f);
                solidBrush_->SetColor(PaperTheme::AccentPenSoft);
                ctx->FillRoundedRectangle(tagRr, solidBrush_.Get());
                solidBrush_->SetColor(PaperTheme::AccentPen);
                ctx->DrawTextW(L"文件", 2, fontBadge_.Get(), tagRr.rect, solidBrush_.Get());

                solidBrush_->SetColor(PaperTheme::InkPrimary);
                ctx->DrawTextW(e.filesSummary.c_str(), static_cast<UINT32>(e.filesSummary.size()), fontBody_.Get(),
                               D2D1::RectF(contentLeft + 44.0f, cl.cardRect.top + 10.0f, contentRight, cl.cardRect.bottom - 20.0f), solidBrush_.Get());
            }

            // Timestamp footer (for Text & Files)
            if (e.kind != ClipKind::Image) {
                std::wstring meta = e.pinned ? (L"已置顶 · " + e.timeLabel) : e.timeLabel;
                solidBrush_->SetColor(e.pinned ? PaperTheme::AccentPen : PaperTheme::InkMuted);
                ctx->DrawTextW(meta.c_str(), static_cast<UINT32>(meta.size()), fontSmall_.Get(),
                               D2D1::RectF(contentLeft, cl.cardRect.bottom - 20.0f, contentRight, cl.cardRect.bottom - 4.0f), solidBrush_.Get());
            }

            // Pin button (always visible if pinned or hovered)
            if (e.pinned || isHover || isSel) {
                D2D1_ROUNDED_RECT pRr = D2D1::RoundedRect(cl.pinBtnRect, 5.0f, 5.0f);
                if (isHover && hoverPinBtn_) {
                    solidBrush_->SetColor(PaperTheme::AccentPenSoft);
                    ctx->FillRoundedRectangle(pRr, solidBrush_.Get());
                } else if (e.pinned) {
                    solidBrush_->SetColor(D2D1::ColorF(0.17f, 0.35f, 0.56f, 0.14f));
                    ctx->FillRoundedRectangle(pRr, solidBrush_.Get());
                }
                solidBrush_->SetColor(e.pinned ? PaperTheme::AccentPen : PaperTheme::InkMuted);
                const wchar_t* pinGlyph = e.pinned ? L"顶" : L"顶";
                ctx->DrawTextW(pinGlyph, 1, fontBadge_.Get(), cl.pinBtnRect, solidBrush_.Get());
            }

            // Delete button (visible on hover or selected)
            if (isHover || isSel) {
                D2D1_ROUNDED_RECT dRr = D2D1::RoundedRect(cl.delBtnRect, 5.0f, 5.0f);
                if (isHover && hoverDelBtn_) {
                    solidBrush_->SetColor(D2D1::ColorF(0.82f, 0.25f, 0.25f, 0.16f));
                    ctx->FillRoundedRectangle(dRr, solidBrush_.Get());
                    solidBrush_->SetColor(D2D1::ColorF(0.76f, 0.18f, 0.18f, 1.0f));
                } else {
                    solidBrush_->SetColor(PaperTheme::InkMuted);
                }
                ctx->DrawTextW(L"×", 1, fontBadge_.Get(), cl.delBtnRect, solidBrush_.Get());
            }
        }
    }

    // Subtle vertical scrollbar thumb when scrollable
    if (maxScrollY_ > 1.0f) {
        float trackTop = kHeaderH + 8.0f;
        float trackBottom = h - 8.0f;
        float trackH = trackBottom - trackTop;
        float totalH = h + maxScrollY_;
        float thumbH = std::max(28.0f, trackH * (h / totalH));
        float thumbY = trackTop + (scrollY_ / maxScrollY_) * (trackH - thumbH);
        D2D1_ROUNDED_RECT sbRr = D2D1::RoundedRect(D2D1::RectF(w - 6.0f, thumbY, w - 2.5f, thumbY + thumbH), 2.0f, 2.0f);
        solidBrush_->SetColor(D2D1::ColorF(0.15f, 0.19f, 0.25f, 0.26f));
        ctx->FillRoundedRectangle(sbRr, solidBrush_.Get());
    }

    ctx->PopAxisAlignedClip();
    surface_.EndDraw();
}

LRESULT CALLBACK ClipboardHistoryWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    ClipboardHistoryWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<ClipboardHistoryWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<ClipboardHistoryWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self) return self->HandleMessage(msg, wParam, lParam);
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT ClipboardHistoryWindow::HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CLIPBOARDUPDATE:
        CaptureClipboard();
        return 0;

    case WM_TIMER:
        if (wParam == kTimerAutoPaste) {
            KillTimer(hwnd_, kTimerAutoPaste);
            if (pendingPaste_) {
                pendingPaste_ = false;
                SendPasteKeystroke();
            }
        }
        return 0;

    case WM_ACTIVATE:
        if (LOWORD(wParam) == WA_INACTIVE && visible_) {
            Close();
        }
        return 0;

    case WM_KEYDOWN:
        if (wParam == VK_ESCAPE) {
            Close();
            return 0;
        }
        if (wParam == VK_DOWN && !entries_.empty()) {
            selectedIdx_ = std::min<int>(static_cast<int>(entries_.size()) - 1, selectedIdx_ + 1);
            EnsureSelectedVisible();
            Render();
            return 0;
        }
        if (wParam == VK_UP && !entries_.empty()) {
            selectedIdx_ = std::max<int>(0, selectedIdx_ - 1);
            EnsureSelectedVisible();
            Render();
            return 0;
        }
        if (wParam == VK_RETURN && selectedIdx_ >= 0 && selectedIdx_ < static_cast<int>(entries_.size())) {
            PasteEntry(static_cast<size_t>(selectedIdx_));
            return 0;
        }
        if (wParam == VK_DELETE && selectedIdx_ >= 0 && selectedIdx_ < static_cast<int>(entries_.size())) {
            DeleteEntry(static_cast<size_t>(selectedIdx_));
            return 0;
        }
        return 0;

    case WM_MOUSEWHEEL: {
        int delta = GET_WHEEL_DELTA_WPARAM(wParam);
        scrollY_ -= (static_cast<float>(delta) / 120.0f) * 48.0f;
        RebuildLayout();
        Render();
        return 0;
    }

    case WM_MOUSEMOVE: {
        if (!trackingMouse_) {
            TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd_, 0 };
            TrackMouseEvent(&tme);
            trackingMouse_ = true;
        }
        float scale = 96.0f / surface_.Dpi();
        float x = GET_X_LPARAM(lParam) * scale;
        float y = GET_Y_LPARAM(lParam) * scale;

        bool newClearHover = HitRect(clearBtnRect_, x, y);
        int newCard = -1;
        bool newPin = false;
        bool newDel = false;

        if (y > kHeaderH) {
            for (size_t i = 0; i < cards_.size(); ++i) {
                if (HitRect(cards_[i].cardRect, x, y)) {
                    newCard = static_cast<int>(i);
                    newPin = HitRect(cards_[i].pinBtnRect, x, y);
                    newDel = HitRect(cards_[i].delBtnRect, x, y);
                    break;
                }
            }
        }

        if (newClearHover != hoverClearBtn_ || newCard != hoverCard_ || newPin != hoverPinBtn_ || newDel != hoverDelBtn_) {
            hoverClearBtn_ = newClearHover;
            hoverCard_ = newCard;
            hoverPinBtn_ = newPin;
            hoverDelBtn_ = newDel;
            if (newCard >= 0) selectedIdx_ = newCard;
            Render();
        }
        return 0;
    }

    case WM_MOUSELEAVE:
        trackingMouse_ = false;
        if (hoverClearBtn_ || hoverCard_ != -1) {
            hoverClearBtn_ = false;
            hoverCard_ = -1;
            hoverPinBtn_ = false;
            hoverDelBtn_ = false;
            Render();
        }
        return 0;

    case WM_LBUTTONUP: {
        float scale = 96.0f / surface_.Dpi();
        float x = GET_X_LPARAM(lParam) * scale;
        float y = GET_Y_LPARAM(lParam) * scale;

        if (HitRect(clearBtnRect_, x, y)) {
            ClearUnpinned();
            return 0;
        }
        if (y > kHeaderH) {
            for (size_t i = 0; i < cards_.size(); ++i) {
                const auto& cl = cards_[i];
                if (HitRect(cl.cardRect, x, y)) {
                    if (HitRect(cl.pinBtnRect, x, y)) {
                        TogglePin(cl.entryIndex);
                    } else if (HitRect(cl.delBtnRect, x, y)) {
                        DeleteEntry(cl.entryIndex);
                    } else {
                        PasteEntry(cl.entryIndex);
                    }
                    return 0;
                }
            }
        }
        return 0;
    }

    case WM_ERASEBKGND:
        return 1;

    default:
        break;
    }
    return DefWindowProcW(hwnd_, msg, wParam, lParam);
}

} // namespace PaperShell
