#include "ui/SettingsWindow.h"
#include "core/AppCatalog.h"

#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace PaperShell {

namespace {

constexpr wchar_t kSettingsClass[] = L"PaperShellSettings";

enum CtrlId : int {
    ID_SL_BACKDROP_OPACITY = 5001,
    ID_CB_BACKDROP_STYLE   = 5002,
    ID_CB_SLIDE_DIR        = 5003,
    ID_SL_ANIM_DURATION    = 5004,
    ID_SL_SLIDE_DIST       = 5005,
    ID_CB_DEFAULT_LAYER    = 5006,

    ID_SL_STICKY_SIZE      = 5011,
    ID_SL_STICKY_GAP       = 5012,
    ID_CB_GRID_SNAP        = 5013,
    ID_SL_TEX_STRENGTH     = 5014,
    ID_CHK_HIDE_EDIT_ENTRY = 5015,
    ID_BTN_ENTER_EDIT      = 5016,

    ID_SL_TOPBAR_HEIGHT    = 5021,
    ID_CB_DOCK_MODE        = 5022,
    ID_CHK_DOCK_AVOID_FS   = 5023,
    ID_SL_DOCK_ICON_SIZE   = 5024,
    ID_SL_DOCK_HIDE_DELAY  = 5025,

    ID_CB_HC_TOPLEFT       = 5031,
    ID_CB_HC_TOPRIGHT      = 5032,
    ID_SL_HC_DELAY         = 5033,
    ID_EDIT_FILE_MGR_APP   = 5034,
    ID_BTN_BROWSE_FILE_MGR = 5035,
    ID_BTN_RESET_FILE_MGR  = 5036,
    ID_CHK_SHOW_THISPC     = 5037,
    ID_CHK_SHOW_RECYCLEBIN = 5038,

    ID_BTN_RESET           = 5090,
    ID_BTN_OPEN_CFG_DIR    = 5091,
    ID_BTN_OPEN_TEX_DIR    = 5092,
    ID_BTN_CLOSE           = 5093
};

std::wstring GetUserTexturesDir() {
    std::wstring dir = ShellSettings::GetConfigDir() + L"\\textures";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

} // namespace

int SettingsWindow::S(int px) const {
    return MulDiv(px, static_cast<int>(dpi_), 96);
}

void SettingsWindow::Show(HINSTANCE hInst, const ShellSettings& currentSettings) {
    hInst_ = hInst;
    settings_ = currentSettings;

    if (hwnd_ && IsWindow(hwnd_)) {
        SyncControlsFromSettings();
        ShowWindow(hwnd_, SW_RESTORE);
        SetForegroundWindow(hwnd_);
        return;
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &SettingsWindow::WndProc;
    wc.hInstance = hInst_;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kSettingsClass;
    RegisterClassExW(&wc);

    dpi_ = GetDpiForSystem();
    bgBrush_ = CreateSolidBrush(RGB(246, 244, 238));

    int groupH = 182;
    int footerY = 648 + groupH + 14;

    int winW = S(590);
    int winH = S(footerY + 82);
    int sx = (GetSystemMetrics(SM_CXSCREEN) - winW) / 2;
    int sy = std::max(12, (GetSystemMetrics(SM_CYSCREEN) - winH) / 2);

    hwnd_ = CreateWindowExW(
        WS_EX_APPWINDOW,
        kSettingsClass,
        L"PaperShell 设置",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN,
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
    SyncControlsFromSettings();

    ShowWindow(hwnd_, SW_SHOW);
    UpdateWindow(hwnd_);
    SetForegroundWindow(hwnd_);
}

void SettingsWindow::Shutdown() {
    if (hwnd_ && IsWindow(hwnd_)) {
        DestroyWindow(hwnd_);
    }
    hwnd_ = nullptr;
    if (fontMain_) { DeleteObject(fontMain_); fontMain_ = nullptr; }
    if (fontBold_) { DeleteObject(fontBold_); fontBold_ = nullptr; }
    if (bgBrush_) { DeleteObject(bgBrush_); bgBrush_ = nullptr; }
}

void SettingsWindow::CreateControls() {
    auto makeCtrl = [&](const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id, bool bold = false) -> HWND {
        HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style,
                                 S(x), S(y), S(w), S(h), hwnd_,
                                 reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), hInst_, nullptr);
        SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(bold ? fontBold_ : fontMain_), TRUE);
        return c;
    };

    auto addSliderRow = [&](int y, const wchar_t* label, int slId, int minV, int maxV, HWND& outSlider, HWND& outValLabel) {
        makeCtrl(L"STATIC", label, SS_LEFT | SS_CENTERIMAGE, 28, y, 165, 24, 0);
        outSlider = makeCtrl(TRACKBAR_CLASSW, L"", TBS_HORZ | TBS_NOTICKS | WS_TABSTOP, 198, y, 275, 26, slId);
        SendMessageW(outSlider, TBM_SETRANGE, TRUE, MAKELPARAM(minV, maxV));
        outValLabel = makeCtrl(L"STATIC", L"", SS_RIGHT | SS_CENTERIMAGE, 480, y, 68, 24, 0, true);
    };

    auto addComboRow = [&](int y, const wchar_t* label, int cbId, const std::initializer_list<const wchar_t*>& items, HWND& outCombo) {
        makeCtrl(L"STATIC", label, SS_LEFT | SS_CENTERIMAGE, 28, y, 165, 24, 0);
        outCombo = makeCtrl(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 198, y, 348, 200, cbId);
        for (const wchar_t* it : items) {
            SendMessageW(outCombo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(it));
        }
    };

    // --- Section 1: Start Screen Backdrop & Animation ---
    makeCtrl(L"BUTTON", L"开始屏幕：底板与滑动动画", BS_GROUPBOX, 14, 12, 548, 212, 0, true);
    addSliderRow(38,  L"底板不透明度 (100%全遮罩)", ID_SL_BACKDROP_OPACITY, 0, 100, slBackdropOpacity_, lbBackdropOpacity_);
    addComboRow (70,  L"底板色调风格",              ID_CB_BACKDROP_STYLE,   {
        L"深石板灰（推荐，便签更醒目）",
        L"纯净深黑遮罩",
        L"暖白磨砂遮罩",
        L"桌面壁纸（配 100% 不透明即纯净壁纸桌面）"
    }, cbBackdropStyle_);
    addComboRow (102, L"便签纸张滑动方向",          ID_CB_SLIDE_DIR,        { L"从下向上滑入", L"从上向下滑入", L"从左向右滑入（Win8 风格）", L"从右向左滑入", L"仅淡入（不滑动）" }, cbSlideDir_);
    addSliderRow(134, L"动画时长",                  ID_SL_ANIM_DURATION,    80, 450, slAnimDuration_, lbAnimDuration_);
    addSliderRow(164, L"纸张滑动距离",              ID_SL_SLIDE_DIST,       16, 180, slSlideDist_, lbSlideDist_);
    addComboRow (192, L"默认打开层级",              ID_CB_DEFAULT_LAYER,    { L"第一层：常用固定便签墙", L"第二层：全部软件（细长条）" }, cbDefaultLayer_);

    // --- Section 2: Sticky Notes, Grid & Layout Lock ---
    makeCtrl(L"BUTTON", L"便签尺寸、精细网格与布局控制", BS_GROUPBOX, 14, 234, 548, 214, 0, true);
    addSliderRow(258, L"标准 (1×1) 便签尺寸",       ID_SL_STICKY_SIZE,      120, 240, slStickySize_, lbStickySize_);
    addSliderRow(288, L"便签之间间距",              ID_SL_STICKY_GAP,       8, 36, slStickyGap_, lbStickyGap_);
    addComboRow (318, L"拖动对齐网格粒度",          ID_CB_GRID_SNAP,        { L"精细（1/4 便签步长）", L"标准（1/2 便签步长）", L"整格（1 便签步长）" }, cbGridSnap_);
    addSliderRow(350, L"纸张贴图肌理强度",          ID_SL_TEX_STRENGTH,     0, 200, slTexStrength_, lbTexStrength_);
    chkHideEditEntry_ = makeCtrl(L"BUTTON", L"隐藏编辑布局菜单（锁定布局：仅可从本设置窗口进入编辑）", BS_AUTOCHECKBOX | WS_TABSTOP, 28, 382, 518, 24, ID_CHK_HIDE_EDIT_ENTRY);
    makeCtrl(L"BUTTON", L"✎ 编辑开始屏幕布局",      BS_PUSHBUTTON | WS_TABSTOP, 28, 410, 176, 28, ID_BTN_ENTER_EDIT, true);
    makeCtrl(L"STATIC", L"直接打开开始屏幕并进入拖拽布局模式", SS_LEFT | SS_CENTERIMAGE, 214, 412, 330, 24, 0);

    // --- Section 3: TopBar & Bottom Dock ---
    makeCtrl(L"BUTTON", L"顶部状态栏与底部 Dock 栏", BS_GROUPBOX, 14, 458, 548, 180, 0, true);
    addSliderRow(484, L"顶部状态栏高度",            ID_SL_TOPBAR_HEIGHT,    30, 48, slTopBarHeight_, lbTopBarHeight_);
    addComboRow (516, L"Dock 显示模式",             ID_CB_DOCK_MODE,        {
        L"常驻显示（始终显示在屏幕底部）",
        L"自动隐藏（鼠标移到屏幕底边唤出）",
        L"智能避让（有窗口重叠时隐藏，无重叠时显示）"
    }, cbDockMode_);
    chkDockAvoidFs_  = makeCtrl(L"BUTTON", L"全屏游戏 / 全屏视频时自动避让 Dock",            BS_AUTOCHECKBOX | WS_TABSTOP, 28, 548, 480, 24, ID_CHK_DOCK_AVOID_FS);
    addSliderRow(576, L"Dock 图标大小",             ID_SL_DOCK_ICON_SIZE,   28, 96, slDockIconSize_, lbDockIconSize_);
    addSliderRow(606, L"Dock 离开后隐藏延迟",       ID_SL_DOCK_HIDE_DELAY,  100, 1200, slDockHideDelay_, lbDockHideDelay_);

    // --- Section 4: Desktop & Hot Corners ---
    int groupH = 182;

    makeCtrl(L"BUTTON", L"桌面与屏幕触发角", BS_GROUPBOX, 14, 648, 548, groupH, 0, true);
    addComboRow (672, L"左上角触发动作",            ID_CB_HC_TOPLEFT,       {
        L"关闭",
        L"打开开始屏幕",
        L"打开任务视图（窗口平铺）",
        L"显示桌面（全部最小化）"
    }, cbHcTopLeft_);
    addComboRow (704, L"右上角触发动作",            ID_CB_HC_TOPRIGHT,      {
        L"关闭",
        L"打开开始屏幕",
        L"打开任务视图（窗口平铺）",
        L"显示桌面（全部最小化）"
    }, cbHcTopRight_);
    addSliderRow(736, L"防误触停留延迟",            ID_SL_HC_DELAY,         0, 500, slHcDelay_, lbHcDelay_);
    makeCtrl(L"STATIC", L"替换文件管理器", SS_LEFT | SS_CENTERIMAGE, 28, 768, 165, 24, 0);
    edFileManagerApp_ = makeCtrl(L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | ES_READONLY, 198, 768, 224, 24, ID_EDIT_FILE_MGR_APP);
    makeCtrl(L"BUTTON", L"浏览…", BS_PUSHBUTTON | WS_TABSTOP, 428, 767, 58, 26, ID_BTN_BROWSE_FILE_MGR);
    makeCtrl(L"BUTTON", L"默认",  BS_PUSHBUTTON | WS_TABSTOP, 490, 767, 56, 26, ID_BTN_RESET_FILE_MGR);
    chkShowDesktopThisPC_     = makeCtrl(L"BUTTON", L"显示桌面“此电脑”图标", BS_AUTOCHECKBOX | WS_TABSTOP, 28,  798, 210, 24, ID_CHK_SHOW_THISPC);
    chkShowDesktopRecycleBin_ = makeCtrl(L"BUTTON", L"显示桌面“回收站”图标", BS_AUTOCHECKBOX | WS_TABSTOP, 252, 798, 210, 24, ID_CHK_SHOW_RECYCLEBIN);

    // --- Footer Action Buttons ---
    int footerY = 648 + groupH + 14;
    makeCtrl(L"BUTTON", L"恢复默认",     BS_PUSHBUTTON | WS_TABSTOP, 16,  footerY, 96,  32, ID_BTN_RESET);
    makeCtrl(L"BUTTON", L"打开配置目录", BS_PUSHBUTTON | WS_TABSTOP, 122, footerY, 118, 32, ID_BTN_OPEN_CFG_DIR);
    makeCtrl(L"BUTTON", L"打开贴图目录", BS_PUSHBUTTON | WS_TABSTOP, 250, footerY, 118, 32, ID_BTN_OPEN_TEX_DIR);
    makeCtrl(L"BUTTON", L"完成并关闭",   BS_DEFPUSHBUTTON | WS_TABSTOP, 452, footerY, 110, 32, ID_BTN_CLOSE, true);
}

void SettingsWindow::SyncControlsFromSettings() {
    syncing_ = true;

    SendMessageW(slBackdropOpacity_, TBM_SETPOS, TRUE, settings_.backdropOpacityPct);
    SendMessageW(cbBackdropStyle_, CB_SETCURSEL, static_cast<WPARAM>(settings_.backdropStyle), 0);
    SendMessageW(cbSlideDir_, CB_SETCURSEL, static_cast<WPARAM>(settings_.slideDirection), 0);
    SendMessageW(slAnimDuration_, TBM_SETPOS, TRUE, settings_.animDurationMs);
    SendMessageW(slSlideDist_, TBM_SETPOS, TRUE, settings_.slideDistanceDip);
    SendMessageW(cbDefaultLayer_, CB_SETCURSEL, static_cast<WPARAM>(settings_.defaultStartLayer), 0);

    SendMessageW(slStickySize_, TBM_SETPOS, TRUE, settings_.stickyBaseSizeDip);
    SendMessageW(slStickyGap_, TBM_SETPOS, TRUE, settings_.stickyGapDip);
    int snapIdx = (settings_.gridSnap == GridSnapMode::FineQuarter) ? 0 :
                  (settings_.gridSnap == GridSnapMode::MediumHalf) ? 1 : 2;
    SendMessageW(cbGridSnap_, CB_SETCURSEL, snapIdx, 0);
    SendMessageW(slTexStrength_, TBM_SETPOS, TRUE, settings_.textureStrengthPct);
    SendMessageW(chkHideEditEntry_, BM_SETCHECK, settings_.hideEditLayoutEntry ? BST_CHECKED : BST_UNCHECKED, 0);

    SendMessageW(slTopBarHeight_, TBM_SETPOS, TRUE, settings_.topBarHeightDip);
    SendMessageW(cbDockMode_, CB_SETCURSEL, static_cast<WPARAM>(settings_.dockDisplayMode), 0);
    SendMessageW(chkDockAvoidFs_, BM_SETCHECK, settings_.dockAvoidFullscreen ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(slDockIconSize_, TBM_SETPOS, TRUE, settings_.dockIconSizeDip);
    SendMessageW(slDockHideDelay_, TBM_SETPOS, TRUE, settings_.dockHideDelayMs);

    SendMessageW(cbHcTopLeft_, CB_SETCURSEL, static_cast<WPARAM>(settings_.hotCornerTopLeft), 0);
    SendMessageW(cbHcTopRight_, CB_SETCURSEL, static_cast<WPARAM>(settings_.hotCornerTopRight), 0);
    SendMessageW(slHcDelay_, TBM_SETPOS, TRUE, settings_.hotCornerDelayMs);
    if (edFileManagerApp_) {
        SetWindowTextW(edFileManagerApp_, settings_.fileManagerAppPath.empty() ? L"默认（Windows 文件资源管理器）" : settings_.fileManagerAppPath.c_str());
    }
    SendMessageW(chkShowDesktopThisPC_, BM_SETCHECK, settings_.showDesktopThisPC ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(chkShowDesktopRecycleBin_, BM_SETCHECK, settings_.showDesktopRecycleBin ? BST_CHECKED : BST_UNCHECKED, 0);

    UpdateValueLabels();
    syncing_ = false;
}

void SettingsWindow::UpdateValueLabels() {
    wchar_t buf[32]{};
    auto setFmt = [&](HWND lb, const wchar_t* fmt, int val) {
        if (!lb) return;
        swprintf_s(buf, fmt, val);
        SetWindowTextW(lb, buf);
    };

    setFmt(lbBackdropOpacity_, L"%d%%",   settings_.backdropOpacityPct);
    setFmt(lbAnimDuration_,    L"%d ms",  settings_.animDurationMs);
    setFmt(lbSlideDist_,       L"%d px",  settings_.slideDistanceDip);
    setFmt(lbStickySize_,      L"%d px",  settings_.stickyBaseSizeDip);
    setFmt(lbStickyGap_,       L"%d px",  settings_.stickyGapDip);
    setFmt(lbTexStrength_,     L"%d%%",   settings_.textureStrengthPct);
    setFmt(lbTopBarHeight_,    L"%d px",  settings_.topBarHeightDip);
    setFmt(lbDockIconSize_,    L"%d px",  settings_.dockIconSizeDip);
    setFmt(lbDockHideDelay_,   L"%d ms",  settings_.dockHideDelayMs);
    setFmt(lbHcDelay_,         L"%d ms",  settings_.hotCornerDelayMs);
}

void SettingsWindow::NotifyChanged(bool rebuildTextures) {
    settings_.ClampAll();
    settings_.Save();
    UpdateValueLabels();
    if (onSettingsChanged) {
        onSettingsChanged(settings_, rebuildTextures);
    }
}

LRESULT CALLBACK SettingsWindow::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    SettingsWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<SettingsWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<SettingsWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self) return self->HandleMessage(msg, wParam, lParam);
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT SettingsWindow::HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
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
        int pos = static_cast<int>(SendMessageW(src, TBM_GETPOS, 0, 0));
        bool rebuildTex = false;

        if (src == slBackdropOpacity_) settings_.backdropOpacityPct = pos;
        else if (src == slAnimDuration_) settings_.animDurationMs = pos;
        else if (src == slSlideDist_) settings_.slideDistanceDip = pos;
        else if (src == slStickySize_) settings_.stickyBaseSizeDip = pos;
        else if (src == slStickyGap_) settings_.stickyGapDip = pos;
        else if (src == slTexStrength_) {
            settings_.textureStrengthPct = pos;
            UINT code = LOWORD(wParam);
            rebuildTex = (code == TB_ENDTRACK || code == TB_THUMBPOSITION || code == TB_LINEUP || code == TB_LINEDOWN || code == TB_PAGEUP || code == TB_PAGEDOWN);
        }
        else if (src == slTopBarHeight_) settings_.topBarHeightDip = pos;
        else if (src == slDockIconSize_) settings_.dockIconSizeDip = pos;
        else if (src == slDockHideDelay_) settings_.dockHideDelayMs = pos;
        else if (src == slHcDelay_) settings_.hotCornerDelayMs = pos;

        NotifyChanged(rebuildTex);
        return 0;
    }

    case WM_COMMAND: {
        if (syncing_) return 0;
        int id = LOWORD(wParam);
        int code = HIWORD(wParam);

        if (code == CBN_SELCHANGE) {
            int sel = static_cast<int>(SendMessageW(reinterpret_cast<HWND>(lParam), CB_GETCURSEL, 0, 0));
            if (sel < 0) return 0;
            if (id == ID_CB_BACKDROP_STYLE) settings_.backdropStyle = static_cast<BackdropStyle>(sel);
            else if (id == ID_CB_SLIDE_DIR) settings_.slideDirection = static_cast<SlideDirection>(sel);
            else if (id == ID_CB_DEFAULT_LAYER) settings_.defaultStartLayer = sel;
            else if (id == ID_CB_GRID_SNAP) {
                settings_.gridSnap = (sel == 0) ? GridSnapMode::FineQuarter
                                                : (sel == 1 ? GridSnapMode::MediumHalf : GridSnapMode::CoarseFull);
            }
            else if (id == ID_CB_DOCK_MODE) {
                settings_.dockDisplayMode = static_cast<DockDisplayMode>(sel);
                settings_.dockAutoHide = (settings_.dockDisplayMode != DockDisplayMode::AlwaysVisible);
            }
            else if (id == ID_CB_HC_TOPLEFT) settings_.hotCornerTopLeft = static_cast<HotCornerAction>(sel);
            else if (id == ID_CB_HC_TOPRIGHT) settings_.hotCornerTopRight = static_cast<HotCornerAction>(sel);
            NotifyChanged(false);
            return 0;
        }

        if (code == BN_CLICKED) {
            if (id == ID_CHK_HIDE_EDIT_ENTRY) {
                settings_.hideEditLayoutEntry = (SendMessageW(chkHideEditEntry_, BM_GETCHECK, 0, 0) == BST_CHECKED);
                NotifyChanged(false);
            } else if (id == ID_BTN_ENTER_EDIT) {
                ShowWindow(hwnd_, SW_MINIMIZE);
                if (onEnterEditMode) onEnterEditMode();
            } else if (id == ID_CHK_DOCK_AVOID_FS) {
                settings_.dockAvoidFullscreen = (SendMessageW(chkDockAvoidFs_, BM_GETCHECK, 0, 0) == BST_CHECKED);
                NotifyChanged(false);
            } else if (id == ID_BTN_BROWSE_FILE_MGR) {
                wchar_t fileBuf[MAX_PATH * 2]{};
                if (!settings_.fileManagerAppPath.empty()) {
                    wcsncpy_s(fileBuf, settings_.fileManagerAppPath.c_str(), _TRUNCATE);
                }
                OPENFILENAMEW ofn{};
                ofn.lStructSize = sizeof(ofn);
                ofn.hwndOwner = hwnd_;
                ofn.lpstrFilter = L"程序与快捷方式 (*.exe;*.lnk;*.bat;*.cmd)\0*.exe;*.lnk;*.bat;*.cmd\0所有文件 (*.*)\0*.*\0";
                ofn.lpstrFile = fileBuf;
                ofn.nMaxFile = ARRAYSIZE(fileBuf);
                ofn.lpstrTitle = L"选择用于替换文件管理器的程序";
                ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NODEREFERENCELINKS;
                if (GetOpenFileNameW(&ofn)) {
                    settings_.fileManagerAppPath = fileBuf;
                    if (edFileManagerApp_) {
                        SetWindowTextW(edFileManagerApp_, settings_.fileManagerAppPath.c_str());
                    }
                    NotifyChanged(false);
                }
            } else if (id == ID_BTN_RESET_FILE_MGR) {
                settings_.fileManagerAppPath.clear();
                if (edFileManagerApp_) {
                    SetWindowTextW(edFileManagerApp_, L"默认（Windows 文件资源管理器）");
                }
                NotifyChanged(false);
            } else if (id == ID_CHK_SHOW_THISPC) {
                settings_.showDesktopThisPC = (SendMessageW(chkShowDesktopThisPC_, BM_GETCHECK, 0, 0) == BST_CHECKED);
                NotifyChanged(false);
            } else if (id == ID_CHK_SHOW_RECYCLEBIN) {
                settings_.showDesktopRecycleBin = (SendMessageW(chkShowDesktopRecycleBin_, BM_GETCHECK, 0, 0) == BST_CHECKED);
                NotifyChanged(false);
            } else if (id == ID_BTN_RESET) {
                settings_ = ShellSettings::Defaults();
                SyncControlsFromSettings();
                NotifyChanged(true);
            } else if (id == ID_BTN_OPEN_CFG_DIR) {
                std::wstring dir = ShellSettings::GetConfigDir();
                AppCatalog::LaunchFileExplorer(dir);
            } else if (id == ID_BTN_OPEN_TEX_DIR) {
                std::wstring dir = GetUserTexturesDir();
                AppCatalog::LaunchFileExplorer(dir);
            } else if (id == ID_BTN_CLOSE) {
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
