#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <initguid.h>
#include <propsys.h>
#include <functiondiscoverykeys_devpkey.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <imm.h>
#include <iphlpapi.h>
#include <netioapi.h>
#include <shellapi.h>
#include <wlanapi.h>

#include "core/SystemStatusService.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace PaperShell {

namespace {

constexpr LPARAM kImcGetOpenStatus = 0x0005;
constexpr LPARAM kImcGetConversionMode = 0x0001;

// Dynamic WlanAPI loader so desktop machines without Wireless LAN service never fail to start
struct WlanLoader {
    using FnWlanOpenHandle = DWORD(WINAPI*)(DWORD, PVOID, PDWORD, PHANDLE);
    using FnWlanCloseHandle = DWORD(WINAPI*)(HANDLE, PVOID);
    using FnWlanEnumInterfaces = DWORD(WINAPI*)(HANDLE, PVOID, PWLAN_INTERFACE_INFO_LIST*);
    using FnWlanQueryInterface = DWORD(WINAPI*)(HANDLE, const GUID*, WLAN_INTF_OPCODE, PVOID, PDWORD, PVOID*, PWLAN_OPCODE_VALUE_TYPE);
    using FnWlanFreeMemory = VOID(WINAPI*)(PVOID);

    HMODULE dll = nullptr;
    FnWlanOpenHandle openHandle = nullptr;
    FnWlanCloseHandle closeHandle = nullptr;
    FnWlanEnumInterfaces enumInterfaces = nullptr;
    FnWlanQueryInterface queryInterface = nullptr;
    FnWlanFreeMemory freeMemory = nullptr;
    bool attempted = false;

    bool EnsureLoaded() {
        if (attempted) return dll != nullptr;
        attempted = true;
        dll = LoadLibraryW(L"wlanapi.dll");
        if (!dll) return false;
        openHandle = reinterpret_cast<FnWlanOpenHandle>(GetProcAddress(dll, "WlanOpenHandle"));
        closeHandle = reinterpret_cast<FnWlanCloseHandle>(GetProcAddress(dll, "WlanCloseHandle"));
        enumInterfaces = reinterpret_cast<FnWlanEnumInterfaces>(GetProcAddress(dll, "WlanEnumInterfaces"));
        queryInterface = reinterpret_cast<FnWlanQueryInterface>(GetProcAddress(dll, "WlanQueryInterface"));
        freeMemory = reinterpret_cast<FnWlanFreeMemory>(GetProcAddress(dll, "WlanFreeMemory"));
        if (!openHandle || !closeHandle || !enumInterfaces || !queryInterface || !freeMemory) {
            FreeLibrary(dll);
            dll = nullptr;
            return false;
        }
        return true;
    }
};

WlanLoader gWlan;

std::wstring SsidToWide(const DOT11_SSID& ssid) {
    if (ssid.uSSIDLength == 0) return {};
    int len = static_cast<int>(std::min<ULONG>(ssid.uSSIDLength, DOT11_SSID_MAX_LENGTH));
    const char* raw = reinterpret_cast<const char*>(ssid.ucSSID);
    int wlen = MultiByteToWideChar(CP_UTF8, 0, raw, len, nullptr, 0);
    if (wlen <= 0) return {};
    std::wstring out(wlen, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, raw, len, out.data(), wlen);
    return out;
}

} // namespace

SystemStatusService::SystemStatusService() = default;

SystemStatusService::~SystemStatusService() {
    Shutdown();
}

bool SystemStatusService::Initialize() {
    Shutdown();
    selfPid_ = GetCurrentProcessId();

    CoCreateInstance(
        __uuidof(MMDeviceEnumerator),
        nullptr,
        CLSCTX_ALL,
        __uuidof(IMMDeviceEnumerator),
        reinterpret_cast<void**>(deviceEnum_.GetAddressOf())
    );

    RebindDefaultAudioEndpoint();
    Refresh(true);
    return true;
}

void SystemStatusService::Shutdown() {
    if (wlanClient_ && gWlan.closeHandle) {
        gWlan.closeHandle(wlanClient_, nullptr);
        wlanClient_ = nullptr;
    }
    endpointVol_.Reset();
    deviceEnum_.Reset();
    audioDeviceId_.clear();
}

void SystemStatusService::RebindDefaultAudioEndpoint() {
    if (!deviceEnum_) return;

    ComPtr<IMMDevice> dev;
    if (FAILED(deviceEnum_->GetDefaultAudioEndpoint(eRender, eMultimedia, &dev)) || !dev) {
        endpointVol_.Reset();
        audioDeviceId_.clear();
        status_.hasAudio = false;
        status_.audioDeviceName = L"未检测到音频设备";
        return;
    }

    LPWSTR rawId = nullptr;
    std::wstring curId;
    if (SUCCEEDED(dev->GetId(&rawId)) && rawId) {
        curId = rawId;
        CoTaskMemFree(rawId);
    }

    if (endpointVol_ && !curId.empty() && curId == audioDeviceId_) {
        return;
    }

    endpointVol_.Reset();
    audioDeviceId_ = curId;

    if (SUCCEEDED(dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(endpointVol_.GetAddressOf()))) && endpointVol_) {
        status_.hasAudio = true;
    } else {
        status_.hasAudio = false;
    }

    ComPtr<IPropertyStore> props;
    if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &props)) && props) {
        PROPVARIANT pv{};
        PropVariantInit(&pv);
        if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal) {
            status_.audioDeviceName = pv.pwszVal;
        }
        PropVariantClear(&pv);
    }
    if (status_.audioDeviceName.empty()) {
        status_.audioDeviceName = L"系统默认扬声器";
    }
}

bool SystemStatusService::RefreshAudio(bool checkDeviceSwitch) {
    if (!endpointVol_ || checkDeviceSwitch) {
        RebindDefaultAudioEndpoint();
    }
    if (!endpointVol_) return false;

    float scalar = 0.0f;
    BOOL muted = FALSE;
    if (FAILED(endpointVol_->GetMasterVolumeLevelScalar(&scalar)) || FAILED(endpointVol_->GetMute(&muted))) {
        RebindDefaultAudioEndpoint();
        if (!endpointVol_) return false;
        endpointVol_->GetMasterVolumeLevelScalar(&scalar);
        endpointVol_->GetMute(&muted);
    }

    int pct = std::clamp(static_cast<int>(std::lround(scalar * 100.0f)), 0, 100);
    bool isMuted = (muted != FALSE);

    bool changed = (pct != status_.volumePct) || (isMuted != status_.muted) || !status_.hasAudio;
    status_.hasAudio = true;
    status_.volumePct = pct;
    status_.muted = isMuted;
    return changed;
}

bool SystemStatusService::RefreshNetwork() {
    NetworkKind kind = NetworkKind::Disconnected;
    int signal = 0;
    std::wstring name = L"未连接到网络";

    // 1. Check active connected Ethernet or Wi-Fi via IP Helper GetIfTable2
    bool hasEth = false;
    bool hasWifiIf = false;
    std::wstring ethDesc;

    PMIB_IF_TABLE2 table = nullptr;
    if (GetIfTable2(&table) == NO_ERROR && table) {
        for (ULONG i = 0; i < table->NumEntries; ++i) {
            const MIB_IF_ROW2& row = table->Table[i];
            if (row.OperStatus != IfOperStatusUp) continue;
            if (row.InterfaceAndOperStatusFlags.FilterInterface) continue;
            if (row.InterfaceAndOperStatusFlags.HardwareInterface == 0) continue;

            if (row.Type == IF_TYPE_ETHERNET_CSMACD) {
                hasEth = true;
                if (row.Description[0] != L'\0') ethDesc = row.Description;
            } else if (row.Type == IF_TYPE_IEEE80211) {
                hasWifiIf = true;
            }
        }
        FreeMibTable(table);
    }

    // 2. Query Wi-Fi SSID & signal quality if wireless interface is present
    std::wstring wifiSsid;
    int wifiQual = 0;
    bool wifiConnected = false;

    if (hasWifiIf && gWlan.EnsureLoaded()) {
        if (!wlanClient_) {
            DWORD negotiated = 0;
            gWlan.openHandle(2, nullptr, &negotiated, &wlanClient_);
        }
        if (wlanClient_) {
            PWLAN_INTERFACE_INFO_LIST list = nullptr;
            DWORD enumRes = gWlan.enumInterfaces(wlanClient_, nullptr, &list);
            if (enumRes != ERROR_SUCCESS) {
                // Reopen handle once if WlanSvc restarted
                gWlan.closeHandle(wlanClient_, nullptr);
                wlanClient_ = nullptr;
                DWORD negotiated = 0;
                if (gWlan.openHandle(2, nullptr, &negotiated, &wlanClient_) == ERROR_SUCCESS && wlanClient_) {
                    enumRes = gWlan.enumInterfaces(wlanClient_, nullptr, &list);
                }
            }
            if (enumRes == ERROR_SUCCESS && list) {
                for (DWORD i = 0; i < list->dwNumberOfItems; ++i) {
                    const WLAN_INTERFACE_INFO& info = list->InterfaceInfo[i];
                    if (info.isState == wlan_interface_state_connected) {
                        DWORD dataSize = 0;
                        PWLAN_CONNECTION_ATTRIBUTES attrs = nullptr;
                        WLAN_OPCODE_VALUE_TYPE opType = wlan_opcode_value_type_invalid;
                        if (gWlan.queryInterface(wlanClient_, &info.InterfaceGuid, wlan_intf_opcode_current_connection, nullptr, &dataSize, reinterpret_cast<PVOID*>(&attrs), &opType) == ERROR_SUCCESS && attrs) {
                            wifiConnected = true;
                            wifiQual = static_cast<int>(std::clamp<ULONG>(attrs->wlanAssociationAttributes.wlanSignalQuality, 0, 100));
                            wifiSsid = SsidToWide(attrs->wlanAssociationAttributes.dot11Ssid);
                            gWlan.freeMemory(attrs);
                            break;
                        }
                    }
                }
                gWlan.freeMemory(list);
            }
        }
    }

    if (hasEth) {
        kind = NetworkKind::Ethernet;
        name = ethDesc.empty() ? L"以太网 · 已连接" : (L"以太网 · " + ethDesc);
    } else if (wifiConnected) {
        kind = NetworkKind::WiFi;
        signal = wifiQual;
        wchar_t buf[128]{};
        if (!wifiSsid.empty()) {
            swprintf_s(buf, L"Wi-Fi · %s (%d%%)", wifiSsid.c_str(), signal);
        } else {
            swprintf_s(buf, L"Wi-Fi · 已连接 (%d%%)", signal);
        }
        name = buf;
    } else if (hasWifiIf) {
        kind = NetworkKind::WiFi;
        signal = 75;
        name = L"Wi-Fi · 已连接";
    }

    bool changed = (kind != status_.netKind) || (signal != status_.wifiSignalPct) || (name != status_.networkName);
    status_.netKind = kind;
    status_.wifiSignalPct = signal;
    status_.networkName = std::move(name);
    return changed;
}

bool SystemStatusService::RefreshIme() {
    HWND fg = GetForegroundWindow();
    if (fg && IsWindow(fg)) {
        DWORD pid = 0;
        GetWindowThreadProcessId(fg, &pid);
        if (pid != 0 && pid != selfPid_) {
            lastUserFgHwnd_ = fg;
        }
    }

    HWND target = (lastUserFgHwnd_ && IsWindow(lastUserFgHwnd_)) ? lastUserFgHwnd_ : fg;
    DWORD tid = target ? GetWindowThreadProcessId(target, nullptr) : 0;
    HKL hkl = GetKeyboardLayout(tid);
    WORD langId = LOWORD(reinterpret_cast<UINT_PTR>(hkl));
    WORD primary = PRIMARYLANGID(langId);

    std::wstring badge = L"EN";
    std::wstring tip = L"输入法：英语 (EN)";

    if (primary == LANG_CHINESE) {
        bool chineseMode = true;
        if (target) {
            HWND imeWnd = ImmGetDefaultIMEWnd(target);
            if (imeWnd) {
                DWORD_PTR openStatus = 0;
                if (SendMessageTimeoutW(imeWnd, WM_IME_CONTROL, kImcGetOpenStatus, 0, SMTO_ABORTIFHUNG, 20, &openStatus)) {
                    if (openStatus == 0) {
                        chineseMode = false;
                    } else {
                        DWORD_PTR convMode = 0;
                        if (SendMessageTimeoutW(imeWnd, WM_IME_CONTROL, kImcGetConversionMode, 0, SMTO_ABORTIFHUNG, 20, &convMode)) {
                            chineseMode = ((convMode & IME_CMODE_NATIVE) != 0);
                        }
                    }
                }
            }
        }
        badge = chineseMode ? L"中" : L"英";
        tip = chineseMode ? L"输入法：中文（点击切换输入语言）" : L"输入法：中文键盘 · 英文模式（点击切换）";
    } else if (primary == LANG_JAPANESE) {
        badge = L"日";
        tip = L"输入法：日语（点击切换输入语言）";
    } else if (primary == LANG_KOREAN) {
        badge = L"한";
        tip = L"输入法：韩语（点击切换输入语言）";
    } else if (primary == LANG_ENGLISH) {
        badge = L"EN";
        tip = L"输入法：英语（点击切换输入语言）";
    } else {
        wchar_t iso[16]{};
        if (GetLocaleInfoW(MAKELCID(langId, SORT_DEFAULT), LOCALE_SISO639LANGNAME, iso, ARRAYSIZE(iso)) > 0) {
            for (wchar_t* p = iso; *p; ++p) *p = static_cast<wchar_t>(towupper(*p));
            badge = iso;
            if (badge.size() > 2) badge.resize(2);
            tip = L"输入语言：" + badge;
        }
    }

    bool changed = (badge != status_.imeBadge) || (tip != status_.imeTooltip);
    status_.imeBadge = std::move(badge);
    status_.imeTooltip = std::move(tip);
    return changed;
}

bool SystemStatusService::RefreshBattery() {
    SYSTEM_POWER_STATUS sps{};
    bool hasBat = false;
    int pct = 100;
    bool charging = false;
    std::wstring tip;

    if (GetSystemPowerStatus(&sps) && (sps.BatteryFlag & 128) == 0 && sps.BatteryLifePercent <= 100) {
        hasBat = true;
        pct = static_cast<int>(sps.BatteryLifePercent);
        charging = (sps.ACLineStatus == 1);

        wchar_t buf[128]{};
        if (charging) {
            if (pct >= 100) swprintf_s(buf, L"电源已接通 · 已充满 (100%%)");
            else swprintf_s(buf, L"正在充电 · %d%%", pct);
        } else if (sps.BatteryLifeTime != static_cast<DWORD>(-1) && sps.BatteryLifeTime > 60) {
            DWORD hrs = sps.BatteryLifeTime / 3600;
            DWORD mins = (sps.BatteryLifeTime % 3600) / 60;
            if (hrs > 0) swprintf_s(buf, L"电池供电 · 剩余 %d%%（约 %lu 小时 %lu 分钟）", pct, hrs, mins);
            else swprintf_s(buf, L"电池供电 · 剩余 %d%%（约 %lu 分钟）", pct, mins);
        } else {
            swprintf_s(buf, L"电池供电 · 剩余 %d%%", pct);
        }
        tip = buf;
    }

    bool changed = (hasBat != status_.hasBattery) || (pct != status_.batteryPct) || (charging != status_.batteryCharging) || (tip != status_.batteryTooltip);
    status_.hasBattery = hasBat;
    status_.batteryPct = pct;
    status_.batteryCharging = charging;
    status_.batteryTooltip = std::move(tip);
    return changed;
}

bool SystemStatusService::Refresh(bool pollSlowSensors) {
    bool changed = false;
    changed |= RefreshAudio(pollSlowSensors);
    changed |= RefreshIme();
    if (pollSlowSensors) {
        changed |= RefreshNetwork();
        changed |= RefreshBattery();
    }
    return changed;
}

void SystemStatusService::SetVolumePct(int pct) {
    pct = std::clamp(pct, 0, 100);
    if (!endpointVol_) RebindDefaultAudioEndpoint();
    if (!endpointVol_) return;

    if (FAILED(endpointVol_->SetMasterVolumeLevelScalar(static_cast<float>(pct) / 100.0f, nullptr))) {
        RebindDefaultAudioEndpoint();
        if (!endpointVol_) return;
        endpointVol_->SetMasterVolumeLevelScalar(static_cast<float>(pct) / 100.0f, nullptr);
    }
    if (pct > 0 && status_.muted) {
        endpointVol_->SetMute(FALSE, nullptr);
    }
    RefreshAudio(false);
}

void SystemStatusService::AdjustVolume(int deltaPct) {
    RefreshAudio(false);
    SetVolumePct(status_.volumePct + deltaPct);
}

void SystemStatusService::ToggleMute() {
    if (!endpointVol_) RebindDefaultAudioEndpoint();
    if (!endpointVol_) return;
    endpointVol_->SetMute(status_.muted ? FALSE : TRUE, nullptr);
    RefreshAudio(false);
}

void SystemStatusService::SwitchInputLanguage() {
    if (lastUserFgHwnd_ && IsWindow(lastUserFgHwnd_)) {
        SetForegroundWindow(lastUserFgHwnd_);
        PostMessageW(lastUserFgHwnd_, WM_INPUTLANGCHANGEREQUEST, INPUTLANGCHANGE_FORWARD, 0);
    } else {
        // Fallback: synthesize Win+Space input language toggle
        INPUT inputs[4]{};
        inputs[0].type = INPUT_KEYBOARD; inputs[0].ki.wVk = VK_LWIN;
        inputs[1].type = INPUT_KEYBOARD; inputs[1].ki.wVk = VK_SPACE;
        inputs[2].type = INPUT_KEYBOARD; inputs[2].ki.wVk = VK_SPACE; inputs[2].ki.dwFlags = KEYEVENTF_KEYUP;
        inputs[3].type = INPUT_KEYBOARD; inputs[3].ki.wVk = VK_LWIN;  inputs[3].ki.dwFlags = KEYEVENTF_KEYUP;
        SendInput(4, inputs, sizeof(INPUT));
    }
}

void SystemStatusService::OpenSoundSettings() {
    ShellExecuteW(nullptr, L"open", L"ms-settings:sound", nullptr, nullptr, SW_SHOWNORMAL);
}

void SystemStatusService::OpenVolumeMixer() {
    ShellExecuteW(nullptr, L"open", L"ms-settings:apps-volume", nullptr, nullptr, SW_SHOWNORMAL);
}

void SystemStatusService::OpenNetworkSettings(bool wifiPreferred) {
    ShellExecuteW(nullptr, L"open", wifiPreferred ? L"ms-settings:network-wifi" : L"ms-settings:network-status", nullptr, nullptr, SW_SHOWNORMAL);
}

void SystemStatusService::OpenLanguageSettings() {
    ShellExecuteW(nullptr, L"open", L"ms-settings:regionlanguage", nullptr, nullptr, SW_SHOWNORMAL);
}

} // namespace PaperShell
