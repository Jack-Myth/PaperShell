#include "ui/StickyNoteEditorWindow.h"
#include "render/PaperTheme.h"

#include <commctrl.h>
#include <commdlg.h>

#include <algorithm>
#include <cstdio>
#include <set>

namespace PaperShell {

namespace {

constexpr wchar_t kNoteEditorClass[] = L"PaperShellNoteEditor";

enum NoteEditorCtrlId : int {
    ID_NE_SIZE        = 6001,
    ID_NE_COLOR       = 6002,
    ID_NE_VISUAL_MODE = 6003,
    ID_NE_IMG_PATH    = 6004,
    ID_NE_IMG_BROWSE  = 6005,
    ID_NE_IMG_CLEAR   = 6006,

    ID_NE_SHOW_TEXT   = 6011,
    ID_NE_LABEL       = 6012,
    ID_NE_FONT_FAMILY = 6013,
    ID_NE_FONT_SIZE   = 6014,
    ID_NE_TEXT_POS    = 6015,

    ID_NE_BTN_RESET   = 6090,
    ID_NE_BTN_CLOSE   = 6091
};

// Map combo index <-> StickySize
int StickySizeToComboIdx(StickySize sz) {
    switch (sz) {
    case StickySize::SmallSquare: return 0;
    case StickySize::HalfWide:    return 1;
    case StickySize::Square:      return 2;
    case StickySize::Wide:        return 3;
    default:                      return 2;
    }
}

StickySize ComboIdxToStickySize(int idx) {
    switch (idx) {
    case 0:  return StickySize::SmallSquare;
    case 1:  return StickySize::HalfWide;
    case 3:  return StickySize::Wide;
    case 2:
    default: return StickySize::Square;
    }
}

int CALLBACK EnumFontFamiliesProc(const LOGFONTW* lf, const TEXTMETRICW*, DWORD, LPARAM lParam) {
    if (!lf || !lParam) return 1;
    auto* fontSet = reinterpret_cast<std::set<std::wstring>*>(lParam);
    if (lf->lfFaceName[0] != L'\0' && lf->lfFaceName[0] != L'@') {
        fontSet->insert(lf->lfFaceName);
    }
    return 1;
}

} // namespace

int StickyNoteEditorWindow::S(int px) const {
    return MulDiv(px, static_cast<int>(dpi_), 96);
}

void StickyNoteEditorWindow::PopulateSystemFonts() {
    if (!systemFonts_.empty()) return;

    std::set<std::wstring> uniqueFonts;
    HDC hdc = GetDC(nullptr);
    if (hdc) {
        LOGFONTW lf{};
        lf.lfCharSet = DEFAULT_CHARSET;
        EnumFontFamiliesExW(hdc, &lf, &EnumFontFamiliesProc, reinterpret_cast<LPARAM>(&uniqueFonts), 0);
        ReleaseDC(nullptr, hdc);
    }
    systemFonts_.assign(uniqueFonts.begin(), uniqueFonts.end());
}

void StickyNoteEditorWindow::Show(HINSTANCE hInst, const PinnedStickyItem& pin, const std::wstring& defaultAppName) {
    hInst_ = hInst;
    pin_ = pin;
    defaultAppName_ = defaultAppName;
    PopulateSystemFonts();

    std::wstring title = L"便签编辑器 — " + (defaultAppName_.empty() ? L"便签" : defaultAppName_);

    if (hwnd_ && IsWindow(hwnd_)) {
        SetWindowTextW(hwnd_, title.c_str());
        SyncControlsFromPin();
        ShowWindow(hwnd_, SW_RESTORE);
        SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
        SetForegroundWindow(hwnd_);
        return;
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &StickyNoteEditorWindow::WndProc;
    wc.hInstance = hInst_;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kNoteEditorClass;
    RegisterClassExW(&wc);

    dpi_ = GetDpiForSystem();
    bgBrush_ = CreateSolidBrush(RGB(246, 244, 238));

    int winW = S(540);
    int winH = S(536);
    int screenW = GetSystemMetrics(SM_CXSCREEN);
    int screenH = GetSystemMetrics(SM_CYSCREEN);
    int sx = std::max(24, screenW - winW - S(64));
    int sy = std::max(48, (screenH - winH) / 2);

    hwnd_ = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_APPWINDOW,
        kNoteEditorClass,
        title.c_str(),
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN,
        sx, sy, winW, winH,
        nullptr, nullptr, hInst_, this
    );
    if (!hwnd_) return;

    dpi_ = GetDpiForWindow(hwnd_);
    fontMain_ = CreateFontW(-MulDiv(9, static_cast<int>(dpi_), 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
    fontBold_ = CreateFontW(-MulDiv(9, static_cast<int>(dpi_), 72), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");

    CreateControls();
    SyncControlsFromPin();

    ShowWindow(hwnd_, SW_SHOW);
    UpdateWindow(hwnd_);
    SetForegroundWindow(hwnd_);
}

void StickyNoteEditorWindow::Shutdown() {
    if (hwnd_ && IsWindow(hwnd_)) {
        DestroyWindow(hwnd_);
    }
    hwnd_ = nullptr;
    if (fontMain_) { DeleteObject(fontMain_); fontMain_ = nullptr; }
    if (fontBold_) { DeleteObject(fontBold_); fontBold_ = nullptr; }
    if (bgBrush_) { DeleteObject(bgBrush_); bgBrush_ = nullptr; }
}

void StickyNoteEditorWindow::CreateControls() {
    auto makeCtrl = [&](const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id, bool bold = false, DWORD exStyle = 0) -> HWND {
        HWND c = CreateWindowExW(exStyle, cls, text, WS_CHILD | WS_VISIBLE | style,
                                 S(x), S(y), S(w), S(h), hwnd_,
                                 reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hInst_, nullptr);
        SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(bold ? fontBold_ : fontMain_), TRUE);
        return c;
    };

    // --- Section 1: Basic Size & Paper Color ---
    makeCtrl(L"BUTTON", L"便签尺寸与纸色", BS_GROUPBOX, 14, 12, 496, 102, 0, true);
    makeCtrl(L"STATIC", L"便签尺寸", SS_LEFT | SS_CENTERIMAGE, 28, 38, 120, 24, 0);
    cbSize_ = makeCtrl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 152, 38, 340, 160, ID_NE_SIZE);
    SendMessageW(cbSize_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"0.5×0.5 小方便签（超紧凑）"));
    SendMessageW(cbSize_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"1×0.5 扁长便签（半高）"));
    SendMessageW(cbSize_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"1×1 正方形便签（标准）"));
    SendMessageW(cbSize_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"2×1 长方形宽便签（宽幅）"));

    makeCtrl(L"STATIC", L"便签纸色", SS_LEFT | SS_CENTERIMAGE, 28, 72, 120, 24, 0);
    cbColor_ = makeCtrl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 152, 72, 340, 200, ID_NE_COLOR);
    for (const auto& sp : PaperTheme::StickyPalette) {
        SendMessageW(cbColor_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(sp.label));
    }

    // --- Section 2: Layout Mode & Full Image ---
    makeCtrl(L"BUTTON", L"内容布局与自定义整图", BS_GROUPBOX, 14, 124, 496, 114, 0, true);
    makeCtrl(L"STATIC", L"显示布局模式", SS_LEFT | SS_CENTERIMAGE, 28, 150, 120, 24, 0);
    cbVisualMode_ = makeCtrl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 152, 150, 340, 140, ID_NE_VISUAL_MODE);
    SendMessageW(cbVisualMode_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"图标模式（纸张质感 + 应用图标）"));
    SendMessageW(cbVisualMode_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"整图填充模式（自定义图片铺满整个便签）"));

    makeCtrl(L"STATIC", L"自定义图片", SS_LEFT | SS_CENTERIMAGE, 28, 188, 120, 24, 0);
    edImagePath_ = makeCtrl(L"EDIT", L"", ES_LEFT | ES_AUTOHSCROLL | ES_READONLY | WS_TABSTOP, 152, 188, 198, 24, ID_NE_IMG_PATH, false, WS_EX_CLIENTEDGE);
    btnBrowseImg_ = makeCtrl(L"BUTTON", L"浏览图片…", BS_PUSHBUTTON | WS_TABSTOP, 356, 186, 80, 28, ID_NE_IMG_BROWSE);
    btnClearImg_  = makeCtrl(L"BUTTON", L"清除",      BS_PUSHBUTTON | WS_TABSTOP, 440, 186, 52, 28, ID_NE_IMG_CLEAR);

    // --- Section 3: Text & Typography ---
    makeCtrl(L"BUTTON", L"文字显示、字体与位置", BS_GROUPBOX, 14, 248, 496, 196, 0, true);
    chkShowText_ = makeCtrl(L"BUTTON", L"在便签上显示标题文字", BS_AUTOCHECKBOX | WS_TABSTOP, 28, 274, 300, 24, ID_NE_SHOW_TEXT);

    makeCtrl(L"STATIC", L"显示文字", SS_LEFT | SS_CENTERIMAGE, 28, 304, 120, 24, 0);
    edCustomLabel_ = makeCtrl(L"EDIT", L"", ES_LEFT | ES_AUTOHSCROLL | WS_TABSTOP, 152, 304, 340, 24, ID_NE_LABEL, false, WS_EX_CLIENTEDGE);
    SendMessageW(edCustomLabel_, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"留空则使用默认软件名称"));

    makeCtrl(L"STATIC", L"文字字体", SS_LEFT | SS_CENTERIMAGE, 28, 338, 120, 24, 0);
    cbFontFamily_ = makeCtrl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 152, 338, 340, 240, ID_NE_FONT_FAMILY);
    SendMessageW(cbFontFamily_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"（默认系统字体）"));
    for (const auto& fn : systemFonts_) {
        SendMessageW(cbFontFamily_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(fn.c_str()));
    }

    makeCtrl(L"STATIC", L"字体大小", SS_LEFT | SS_CENTERIMAGE, 28, 372, 120, 24, 0);
    slFontSize_ = makeCtrl(TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_NOTICKS | WS_TABSTOP, 152, 372, 276, 26, ID_NE_FONT_SIZE);
    // Position 8 represents 0 (Auto), 9..32 represent explicit DIP sizes
    SendMessageW(slFontSize_, TBM_SETRANGE, TRUE, MAKELPARAM(8, 32));
    lbFontSize_ = makeCtrl(L"STATIC", L"自动", SS_RIGHT | SS_CENTERIMAGE, 434, 372, 58, 24, 0, true);

    makeCtrl(L"STATIC", L"文字位置", SS_LEFT | SS_CENTERIMAGE, 28, 406, 120, 24, 0);
    cbTextPos_ = makeCtrl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 152, 406, 340, 140, ID_NE_TEXT_POS);
    SendMessageW(cbTextPos_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"默认位置（随尺寸自动排版）"));
    SendMessageW(cbTextPos_, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(L"左下角"));

    // --- Footer Buttons ---
    makeCtrl(L"BUTTON", L"恢复便签默认样式", BS_PUSHBUTTON | WS_TABSTOP, 16, 456, 140, 32, ID_NE_BTN_RESET);
    makeCtrl(L"BUTTON", L"完成",             BS_DEFPUSHBUTTON | WS_TABSTOP, 406, 456, 104, 32, ID_NE_BTN_CLOSE, true);
}

void StickyNoteEditorWindow::SyncControlsFromPin() {
    syncing_ = true;

    SendMessageW(cbSize_, CB_SETCURSEL, StickySizeToComboIdx(pin_.size), 0);
    SendMessageW(cbColor_, CB_SETCURSEL, std::clamp(pin_.colorIndex, 0, static_cast<int>(PaperTheme::StickyPalette.size()) - 1), 0);
    SendMessageW(cbVisualMode_, CB_SETCURSEL, (pin_.visualMode == StickyVisualMode::FullImage) ? 1 : 0, 0);
    SetWindowTextW(edImagePath_, pin_.customImagePath.c_str());

    SendMessageW(chkShowText_, BM_SETCHECK, pin_.showText ? BST_CHECKED : BST_UNCHECKED, 0);
    SetWindowTextW(edCustomLabel_, pin_.customLabel.c_str());

    int fontIdx = 0;
    if (!pin_.fontFamily.empty()) {
        for (size_t i = 0; i < systemFonts_.size(); ++i) {
            if (_wcsicmp(systemFonts_[i].c_str(), pin_.fontFamily.c_str()) == 0) {
                fontIdx = static_cast<int>(i) + 1;
                break;
            }
        }
    }
    SendMessageW(cbFontFamily_, CB_SETCURSEL, fontIdx, 0);

    int sliderPos = (pin_.fontSizeDip <= 0) ? 8 : std::clamp(pin_.fontSizeDip, 9, 32);
    SendMessageW(slFontSize_, TBM_SETPOS, TRUE, sliderPos);
    SendMessageW(cbTextPos_, CB_SETCURSEL, (pin_.textPos == StickyTextPos::BottomLeft) ? 1 : 0, 0);

    UpdateValueLabels();
    UpdateControlStates();
    syncing_ = false;
}

void StickyNoteEditorWindow::UpdateControlStates() {
    BOOL textOn = pin_.showText ? TRUE : FALSE;
    EnableWindow(edCustomLabel_, textOn);
    EnableWindow(cbFontFamily_, textOn);
    EnableWindow(slFontSize_, textOn);
    EnableWindow(cbTextPos_, textOn);
    EnableWindow(btnClearImg_, !pin_.customImagePath.empty() ? TRUE : FALSE);
}

void StickyNoteEditorWindow::UpdateValueLabels() {
    if (!lbFontSize_) return;
    if (pin_.fontSizeDip <= 0) {
        SetWindowTextW(lbFontSize_, L"自动");
    } else {
        wchar_t buf[24]{};
        swprintf_s(buf, L"%d px", pin_.fontSizeDip);
        SetWindowTextW(lbFontSize_, buf);
    }
}

void StickyNoteEditorWindow::NotifyChanged() {
    UpdateValueLabels();
    UpdateControlStates();
    if (onPinChanged) {
        onPinChanged(pin_);
    }
}

void StickyNoteEditorWindow::BrowseCustomImage() {
    wchar_t fileBuf[MAX_PATH * 4]{};
    if (!pin_.customImagePath.empty() && pin_.customImagePath.size() < ARRAYSIZE(fileBuf) - 1) {
        wcsncpy_s(fileBuf, pin_.customImagePath.c_str(), _TRUNCATE);
    }

    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd_;
    ofn.lpstrFilter = L"图片文件 (*.png;*.jpg;*.jpeg;*.bmp;*.webp)\0*.png;*.jpg;*.jpeg;*.bmp;*.webp\0所有文件 (*.*)\0*.*\0";
    ofn.lpstrFile = fileBuf;
    ofn.nMaxFile = ARRAYSIZE(fileBuf);
    ofn.lpstrTitle = L"选择便签整图图片";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

    browsingFile_ = true;
    BOOL ok = GetOpenFileNameW(&ofn);
    browsingFile_ = false;

    if (ok && fileBuf[0] != L'\0') {
        pin_.customImagePath = fileBuf;
        // Automatically switch to FullImage mode when user picks an image for convenience
        pin_.visualMode = StickyVisualMode::FullImage;
        SyncControlsFromPin();
        NotifyChanged();
    }
}

LRESULT CALLBACK StickyNoteEditorWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    StickyNoteEditorWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<StickyNoteEditorWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<StickyNoteEditorWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self) return self->HandleMessage(msg, wParam, lParam);
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT StickyNoteEditorWindow::HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_ERASEBKGND: {
        HDC hdc = reinterpret_cast<HDC>(wParam);
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        FillRect(hdc, &rc, bgBrush_);
        return 1;
    }

    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLORBTN: {
        HDC hdc = reinterpret_cast<HDC>(wParam);
        SetTextColor(hdc, RGB(27, 36, 50));
        SetBkMode(hdc, TRANSPARENT);
        return reinterpret_cast<LRESULT>(bgBrush_);
    }

    case WM_HSCROLL: {
        if (syncing_) return 0;
        HWND src = reinterpret_cast<HWND>(lParam);
        if (src == slFontSize_) {
            int pos = static_cast<int>(SendMessageW(slFontSize_, TBM_GETPOS, 0, 0));
            pin_.fontSizeDip = (pos <= 8) ? 0 : std::clamp(pos, 9, 32);
            NotifyChanged();
        }
        return 0;
    }

    case WM_COMMAND: {
        if (syncing_) return 0;
        int id = LOWORD(wParam);
        int code = HIWORD(wParam);

        if (code == CBN_SELCHANGE) {
            int sel = static_cast<int>(SendMessageW(reinterpret_cast<HWND>(lParam), CB_GETCURSEL, 0, 0));
            if (sel < 0) return 0;
            if (id == ID_NE_SIZE) {
                pin_.size = ComboIdxToStickySize(sel);
                NotifyChanged();
            } else if (id == ID_NE_COLOR) {
                pin_.colorIndex = sel;
                NotifyChanged();
            } else if (id == ID_NE_VISUAL_MODE) {
                pin_.visualMode = (sel == 1) ? StickyVisualMode::FullImage : StickyVisualMode::Icon;
                NotifyChanged();
                if (pin_.visualMode == StickyVisualMode::FullImage && pin_.customImagePath.empty()) {
                    BrowseCustomImage();
                }
            } else if (id == ID_NE_FONT_FAMILY) {
                if (sel == 0) {
                    pin_.fontFamily.clear();
                } else if (sel - 1 < static_cast<int>(systemFonts_.size())) {
                    pin_.fontFamily = systemFonts_[sel - 1];
                }
                NotifyChanged();
            } else if (id == ID_NE_TEXT_POS) {
                pin_.textPos = (sel == 1) ? StickyTextPos::BottomLeft : StickyTextPos::Default;
                NotifyChanged();
            }
            return 0;
        }

        if (code == EN_CHANGE && id == ID_NE_LABEL) {
            int len = GetWindowTextLengthW(edCustomLabel_);
            std::wstring text(len + 1, L'\0');
            GetWindowTextW(edCustomLabel_, text.data(), len + 1);
            text.resize(wcslen(text.c_str()));
            if (text != pin_.customLabel) {
                pin_.customLabel = std::move(text);
                NotifyChanged();
            }
            return 0;
        }

        if (code == BN_CLICKED) {
            if (id == ID_NE_SHOW_TEXT) {
                pin_.showText = (SendMessageW(chkShowText_, BM_GETCHECK, 0, 0) == BST_CHECKED);
                NotifyChanged();
            } else if (id == ID_NE_IMG_BROWSE) {
                BrowseCustomImage();
            } else if (id == ID_NE_IMG_CLEAR) {
                pin_.customImagePath.clear();
                pin_.visualMode = StickyVisualMode::Icon;
                SyncControlsFromPin();
                NotifyChanged();
            } else if (id == ID_NE_BTN_RESET) {
                pin_.visualMode = StickyVisualMode::Icon;
                pin_.customImagePath.clear();
                pin_.showText = true;
                pin_.customLabel.clear();
                pin_.fontFamily.clear();
                pin_.fontSizeDip = 0;
                pin_.textPos = StickyTextPos::Default;
                SyncControlsFromPin();
                NotifyChanged();
            } else if (id == ID_NE_BTN_CLOSE) {
                DestroyWindow(hwnd_);
            }
            return 0;
        }
        break;
    }

    case WM_DESTROY:
        hwnd_ = nullptr;
        if (fontMain_) { DeleteObject(fontMain_); fontMain_ = nullptr; }
        if (fontBold_) { DeleteObject(fontBold_); fontBold_ = nullptr; }
        if (bgBrush_) { DeleteObject(bgBrush_); bgBrush_ = nullptr; }
        return 0;

    default:
        break;
    }
    return DefWindowProcW(hwnd_, msg, wParam, lParam);
}

} // namespace PaperShell
