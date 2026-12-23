#include "core/DesktopHost.h"
#include "render/PaperTheme.h"

#include <powrprof.h>
#include <shellapi.h>
#include <windowsx.h>
#include <algorithm>
#include <string>

namespace PaperShell {

namespace {
constexpr wchar_t kDesktopClass[] = L"PaperShellDesktop";

enum DesktopMenuCmd : UINT {
    DM_START = 7001,
    DM_EXPLORER = 7002,
    DM_SETTINGS = 7003,
    DM_WALLPAPER = 7004,
    DM_TASKMGR = 7005,
    DM_EXIT_TO_EXPLORER = 7006,
    DM_POWER_SLEEP = 7011,
    DM_POWER_RESTART = 7012,
    DM_POWER_SHUTDOWN = 7013,
    DM_POWER_LOCK = 7014,
    DM_POWER_SIGNOUT = 7015
};
}

bool DesktopHost::Initialize(HINSTANCE hInst, const D2DContext& d2d) {
    Shutdown();
    d2d_ = &d2d;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &DesktopHost::WndProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kDesktopClass;
    RegisterClassExW(&wc);

    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);

    hwnd_ = CreateWindowExW(
        WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        kDesktopClass,
        L"PaperShell Desktop",
        WS_POPUP | WS_VISIBLE | WS_CLIPSIBLINGS,
        vx, vy, vw, vh,
        nullptr, nullptr, hInst, this
    );
    if (!hwnd_) return false;

    SetWindowPos(hwnd_, HWND_BOTTOM, vx, vy, vw, vh, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    ReloadWallpaper();
    Render();
    return true;
}

void DesktopHost::Shutdown() {
    wallpaperBitmap_.Reset();
    paperGrain_.Reset();
    renderTarget_.Reset();
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
}

void DesktopHost::ReloadWallpaper() {
    wallpaperBitmap_.Reset();
    if (!d2d_ || !hwnd_) return;

    if (!renderTarget_) {
        RECT rc{};
        GetClientRect(hwnd_, &rc);
        D2D1_SIZE_U sz = D2D1::SizeU(
            static_cast<UINT32>(std::max<LONG>(1, rc.right - rc.left)),
            static_cast<UINT32>(std::max<LONG>(1, rc.bottom - rc.top))
        );
        d2d_->GetD2DFactory()->CreateHwndRenderTarget(
            D2D1::RenderTargetProperties(),
            D2D1::HwndRenderTargetProperties(hwnd_, sz),
            &renderTarget_
        );
    }
    if (!renderTarget_) return;

    wchar_t path[MAX_PATH * 2]{};
    if (!SystemParametersInfoW(SPI_GETDESKWALLPAPER, ARRAYSIZE(path), path, 0) || path[0] == L'\0') {
        return;
    }

    auto* wic = d2d_->GetWICFactory();
    if (!wic) return;

    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(wic->CreateDecoderFromFilename(path, nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder))) {
        return;
    }

    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame))) return;

    ComPtr<IWICFormatConverter> converter;
    if (FAILED(wic->CreateFormatConverter(&converter))) return;

    if (FAILED(converter->Initialize(
            frame.Get(),
            GUID_WICPixelFormat32bppPBGRA,
            WICBitmapDitherTypeNone,
            nullptr,
            0.0f,
            WICBitmapPaletteTypeCustom))) {
        return;
    }

    renderTarget_->CreateBitmapFromWicBitmap(converter.Get(), nullptr, &wallpaperBitmap_);
}

void DesktopHost::Render() {
    if (!renderTarget_) return;

    renderTarget_->BeginDraw();
    renderTarget_->Clear(PaperTheme::PaperBase);

    if (wallpaperBitmap_) {
        D2D1_SIZE_F rtSize = renderTarget_->GetSize();
        D2D1_SIZE_F bmpSize = wallpaperBitmap_->GetSize();
        if (bmpSize.width > 0 && bmpSize.height > 0) {
            float scale = std::max(rtSize.width / bmpSize.width, rtSize.height / bmpSize.height);
            float drawW = bmpSize.width * scale;
            float drawH = bmpSize.height * scale;
            float x = (rtSize.width - drawW) * 0.5f;
            float y = (rtSize.height - drawH) * 0.5f;
            renderTarget_->DrawBitmap(
                wallpaperBitmap_.Get(),
                D2D1::RectF(x, y, x + drawW, y + drawH),
                1.0f,
                D2D1_BITMAP_INTERPOLATION_MODE_LINEAR
            );
        }
    }

    HRESULT hr = renderTarget_->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        wallpaperBitmap_.Reset();
        renderTarget_.Reset();
        ReloadWallpaper();
    }
}

LRESULT CALLBACK DesktopHost::WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    DesktopHost* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = reinterpret_cast<DesktopHost*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<DesktopHost*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self) return self->HandleMessage(msg, wParam, lParam);
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void DesktopHost::ShowContextMenu(POINT screenPt) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    AppendMenuW(menu, MF_STRING, DM_START, L"打开开始屏幕");
    AppendMenuW(menu, MF_STRING, DM_EXPLORER, L"打开文件管理器");
    AppendMenuW(menu, MF_STRING, DM_SETTINGS, L"PaperShell 设置…");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, DM_WALLPAPER, L"个性化与壁纸设置");
    AppendMenuW(menu, MF_STRING, DM_TASKMGR, L"任务管理器");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    HMENU powerMenu = CreatePopupMenu();
    if (powerMenu) {
        AppendMenuW(powerMenu, MF_STRING, DM_POWER_SLEEP, L"睡眠");
        AppendMenuW(powerMenu, MF_STRING, DM_POWER_RESTART, L"重启");
        AppendMenuW(powerMenu, MF_STRING, DM_POWER_SHUTDOWN, L"关机");
        AppendMenuW(powerMenu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(powerMenu, MF_STRING, DM_POWER_LOCK, L"锁定");
        AppendMenuW(powerMenu, MF_STRING, DM_POWER_SIGNOUT, L"注销");
        AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(powerMenu), L"电源");
    }

    if (onExitShell) {
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, DM_EXIT_TO_EXPLORER, L"退出 PaperShell 并启动 Explorer");
    }

    SetForegroundWindow(hwnd_);
    UINT cmd = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, screenPt.x, screenPt.y, hwnd_, nullptr);
    PostMessageW(hwnd_, WM_NULL, 0, 0);
    DestroyMenu(menu);

    switch (cmd) {
    case DM_START:
        if (onOpenStart) onOpenStart();
        break;
    case DM_EXPLORER:
        if (onOpenFileExplorer) onOpenFileExplorer();
        break;
    case DM_SETTINGS:
        if (onOpenSettings) onOpenSettings();
        break;
    case DM_WALLPAPER:
        ShellExecuteW(nullptr, L"open", L"ms-settings:personalization-background", nullptr, nullptr, SW_SHOWNORMAL);
        break;
    case DM_TASKMGR:
        ShellExecuteW(nullptr, L"open", L"taskmgr.exe", nullptr, nullptr, SW_SHOWNORMAL);
        break;
    case DM_POWER_SLEEP:
        SetSuspendState(FALSE, FALSE, FALSE);
        break;
    case DM_POWER_RESTART:
        ShellExecuteW(nullptr, L"open", L"shutdown.exe", L"/r /t 0", nullptr, SW_HIDE);
        break;
    case DM_POWER_SHUTDOWN:
        ShellExecuteW(nullptr, L"open", L"shutdown.exe", L"/s /t 0", nullptr, SW_HIDE);
        break;
    case DM_POWER_LOCK:
        LockWorkStation();
        break;
    case DM_POWER_SIGNOUT:
        ExitWindowsEx(EWX_LOGOFF, 0);
        break;
    case DM_EXIT_TO_EXPLORER:
        if (onExitShell) onExitShell();
        break;
    default:
        break;
    }
}

LRESULT DesktopHost::HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_WINDOWPOSCHANGING: {
        auto* pos = reinterpret_cast<WINDOWPOS*>(lParam);
        pos->hwndInsertAfter = HWND_BOTTOM;
        pos->flags |= SWP_NOACTIVATE;
        return 0;
    }
    case WM_RBUTTONUP: {
        POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        ClientToScreen(hwnd_, &pt);
        ShowContextMenu(pt);
        return 0;
    }
    case WM_DISPLAYCHANGE: {
        int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
        int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
        int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
        int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
        SetWindowPos(hwnd_, HWND_BOTTOM, vx, vy, vw, vh, SWP_NOACTIVATE);
        if (renderTarget_) {
            renderTarget_->Resize(D2D1::SizeU(static_cast<UINT32>(std::max(1, vw)), static_cast<UINT32>(std::max(1, vh))));
        }
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    }
    case WM_SETTINGCHANGE:
        if (wParam == SPI_SETDESKWALLPAPER) {
            ReloadWallpaper();
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(hwnd_, &ps);
        Render();
        EndPaint(hwnd_, &ps);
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
