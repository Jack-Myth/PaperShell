#include "core/ShellApp.h"

#include <commctrl.h>
#include <objbase.h>
#include <shellapi.h>
#include <windows.h>

#include <cstdlib>
#include <cstring>
#include <string>

namespace {

LONG WINAPI CrashRestoreFilter(EXCEPTION_POINTERS*) {
    PaperShell::ShellApp::RestoreExplorerTaskbars();
    return EXCEPTION_CONTINUE_SEARCH;
}

void ExitRestoreHandler() {
    PaperShell::ShellApp::RestoreExplorerTaskbars();
}

PaperShell::RunMode ParseRunMode(PWSTR cmdLine) {
    if (!cmdLine) return PaperShell::RunMode::Auto;
    std::wstring args(cmdLine);
    if (args.find(L"--shell") != std::wstring::npos) {
        return PaperShell::RunMode::HardShell;
    }
    if (args.find(L"--dev") != std::wstring::npos) {
        return PaperShell::RunMode::DevSoft;
    }
    return PaperShell::RunMode::Auto;
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR lpCmdLine, int) {
    // Ensure single running instance
    HANDLE singleMutex = CreateMutexW(nullptr, TRUE, L"Local\\PaperShell_SingleInstance_Mutex");
    if (singleMutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(singleMutex);
        return 0;
    }

    // Always restore Explorer's taskbar if anything terminates unexpectedly in Dev Mode
    SetUnhandledExceptionFilter(&CrashRestoreFilter);
    std::atexit(&ExitRestoreHandler);

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    // Ensure PaperShell's working directory is %USERPROFILE% (like Explorer), not the build folder
    wchar_t userProfile[MAX_PATH]{};
    if (GetEnvironmentVariableW(L"USERPROFILE", userProfile, ARRAYSIZE(userProfile)) > 0) {
        SetCurrentDirectoryW(userProfile);
    }

    INITCOMMONCONTROLSEX icc{ sizeof(icc), ICC_STANDARD_CLASSES | ICC_BAR_CLASSES };
    InitCommonControlsEx(&icc);

    HRESULT hrCo = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

    int exitCode = 0;
    {
        PaperShell::ShellApp app;
        if (app.Initialize(hInstance, ParseRunMode(lpCmdLine))) {
            exitCode = app.RunMessageLoop();
        } else {
            PaperShell::ShellApp::RestoreExplorerTaskbars();
            if (!FindWindowW(L"Shell_TrayWnd", nullptr)) {
                ShellExecuteW(nullptr, L"open", L"explorer.exe", nullptr, nullptr, SW_SHOWNORMAL);
            }
            MessageBoxW(
                nullptr,
                L"PaperShell 初始化失败，已自动恢复系统任务栏。",
                L"PaperShell",
                MB_OK | MB_ICONERROR
            );
            exitCode = 1;
        }
        app.Shutdown();
    }

    if (SUCCEEDED(hrCo)) {
        CoUninitialize();
    }
    if (singleMutex) {
        CloseHandle(singleMutex);
    }
    return exitCode;
}
