#include <windows.h>
#include <shellapi.h>

#include <string>

namespace {

void SignalShellDesktopSwitchEvent() {
    HANDLE hSwitch = OpenEventW(EVENT_MODIFY_STATE, FALSE, L"ShellDesktopSwitchEvent");
    if (hSwitch) {
        SetEvent(hSwitch);
        CloseHandle(hSwitch);
    }
}

} // namespace

// Safe Winlogon\Shell bootstrapper (uiAccess="false").
// Windows userinit.exe launches Shell using CreateProcessW, which fails with error 740
// when targeting a uiAccess="true" executable directly. This tiny trampoline launches
// PaperShell.exe via ShellExecuteExW so Windows AppInfo grants Medium+UI (TokenUIAccess=1)
// silently when signed and located in C:\Windows\, with an automatic Explorer fallback.
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR lpCmdLine, int) {
    wchar_t selfPath[MAX_PATH * 2]{};
    DWORD len = GetModuleFileNameW(nullptr, selfPath, ARRAYSIZE(selfPath));
    std::wstring target = L"C:\\Windows\\PaperShell.exe";
    std::wstring workDir = L"C:\\Windows";

    if (len > 0 && len < ARRAYSIZE(selfPath)) {
        std::wstring s(selfPath, len);
        size_t slash = s.find_last_of(L"\\/");
        if (slash != std::wstring::npos) {
            std::wstring dir = s.substr(0, slash);
            std::wstring candidate = dir + L"\\PaperShell.exe";
            if (GetFileAttributesW(candidate.c_str()) != INVALID_FILE_ATTRIBUTES) {
                target = candidate;
                workDir = dir;
            }
        }
    }

    std::wstring args = (lpCmdLine && lpCmdLine[0] != L'\0') ? lpCmdLine : L"--shell";

    HANDLE hReady = CreateEventW(nullptr, TRUE, FALSE, L"Local\\PaperShell_DesktopReady");
    if (hReady) {
        ResetEvent(hReady);
    }

    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = L"open";
    sei.lpFile = target.c_str();
    sei.lpParameters = args.c_str();
    sei.lpDirectory = workDir.c_str();
    sei.nShow = SW_SHOWNORMAL;

    if (!ShellExecuteExW(&sei)) {
        if (hReady) CloseHandle(hReady);
        SignalShellDesktopSwitchEvent();
        // Safety fallback: never leave the user on a black/welcome screen if signature/exe is missing
        ShellExecuteW(nullptr, L"open", L"explorer.exe", nullptr, nullptr, SW_SHOWNORMAL);
        return 1;
    }

    // Hold PaperShellBoot.exe alive briefly until PaperShell.exe signals that the first
    // wallpaper frame + TopBar + Dock are painted and ShellDesktopSwitchEvent is set.
    if (hReady) {
        if (WaitForSingleObject(hReady, 5000) != WAIT_OBJECT_0) {
            SignalShellDesktopSwitchEvent();
        }
        CloseHandle(hReady);
    } else {
        SignalShellDesktopSwitchEvent();
    }
    return 0;
}
