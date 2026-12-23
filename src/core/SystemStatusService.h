#pragma once

#include <windows.h>
#include <wrl/client.h>

#include <string>

struct IMMDeviceEnumerator;
struct IAudioEndpointVolume;

namespace PaperShell {

using Microsoft::WRL::ComPtr;

enum class NetworkKind {
    Disconnected,
    Ethernet,
    WiFi
};

struct SystemStatusSnapshot {
    // Audio
    bool hasAudio = false;
    int volumePct = 0;        // 0..100
    bool muted = false;
    std::wstring audioDeviceName;

    // Network
    NetworkKind netKind = NetworkKind::Disconnected;
    int wifiSignalPct = 0;    // 0..100
    std::wstring networkName; // SSID or adapter friendly name

    // Input Method / Keyboard Layout
    std::wstring imeBadge = L"EN"; // Short 1-2 char badge: 中 / 英 / EN / 日 / 한
    std::wstring imeTooltip;

    // Battery
    bool hasBattery = false;
    int batteryPct = 100;
    bool batteryCharging = false;
    std::wstring batteryTooltip;
};

// Native Windows system status service (Core Audio, IP Helper + WlanAPI, IME, Battery)
// Requires zero Explorer dependency so it works identically in DevSoft and HardShell modes.
class SystemStatusService {
public:
    SystemStatusService();
    ~SystemStatusService();

    bool Initialize();
    void Shutdown();

    // Refresh all sensors; returns true if anything visibly changed
    bool Refresh(bool pollSlowSensors = true);
    const SystemStatusSnapshot& GetStatus() const { return status_; }

    // Audio controls
    void SetVolumePct(int pct);
    void AdjustVolume(int deltaPct);
    void ToggleMute();

    // Input language switch
    void SwitchInputLanguage();

    // Quick settings launchers
    static void OpenSoundSettings();
    static void OpenVolumeMixer();
    static void OpenNetworkSettings(bool wifiPreferred);
    static void OpenLanguageSettings();

private:
    void RebindDefaultAudioEndpoint();
    bool RefreshAudio(bool checkDeviceSwitch = false);
    bool RefreshNetwork();
    bool RefreshIme();
    bool RefreshBattery();

    ComPtr<IMMDeviceEnumerator> deviceEnum_;
    ComPtr<IAudioEndpointVolume> endpointVol_;
    std::wstring audioDeviceId_;
    HANDLE wlanClient_ = nullptr;

    HWND lastUserFgHwnd_ = nullptr;
    DWORD selfPid_ = 0;

    SystemStatusSnapshot status_;
};

} // namespace PaperShell
