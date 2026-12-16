#pragma once

/* ==== Application Includes =============================================== */
#include "FTXUIAudioSessionObserver.h"

/* ==== VMX Includes ======================================================= */
#include <vmx/AudioDevice.h>

/* ==== Standard Library Includes ========================================== */
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>

/* ==== Open Source Includes =============================================== */
#include <ftxui/component/screen_interactive.hpp>

/* ==== Classes ============================================================ */
class FTXUIAudioDeviceObserver : public vmx::AudioDevice::Observer,
                                 public std::enable_shared_from_this<FTXUIAudioDeviceObserver>
{
public: /* Methods */
    FTXUIAudioDeviceObserver(
        const std::string &deviceId,
        std::weak_ptr<vmx::AudioDevice> pAudioDevice,
        std::function<void(void)> updateScreenFunc,
        std::function<void(std::function<void(void)>)> runOnUiThreadFunc,
        std::function<void(void)> onBecameDefaultFunc
    );
    ftxui::Component getRenderer() { return m_renderer; }
    /** @brief Shows a level from the mixer: the device's own (@p audioSessionId empty) or a session's (UI thread). */
    void showPeak(const std::string &audioSessionId, float peak);
    ftxui::Component getMenuEntry() { return m_menuEntry; }
    bool isDefaultDevice() const
    {
        const std::lock_guard<std::recursive_mutex> lock(m_mutex);
        return m_bIsDefaultDevice;
    }

public: /* Virtual Methods */
    virtual ~FTXUIAudioDeviceObserver();
    virtual void onNameChange(std::string name) override;
    virtual void onIconPathChange(std::string iconPath) override;
    virtual void onStateChange(vmx::AudioDevice::State state) override;
    virtual void onDefaultChange(bool bIsDefaultDevice) override;
    virtual void onVolumeChange(float volume) override;
    virtual void onMuteChange(bool bMuted) override;
    virtual void onAudioSessionAdded(const std::string &audioSessionId, std::weak_ptr<vmx::AudioSession> pAudioSession) override;
    virtual void onAudioSessionRemoved(const std::string &audioSessionId) override;

private:
    mutable std::recursive_mutex m_mutex;
    std::function<void(void)> m_updateScreenFunc;
    std::function<void(std::function<void(void)>)> m_runOnUiThreadFunc;
    std::function<void(void)> m_onBecameDefaultFunc;
    ftxui::Component m_allComponents;
    ftxui::Component m_renderer;
    ftxui::Component m_volumeSlider;
    ftxui::Component m_mutedCheckbox;
    ftxui::Component m_menuEntry;
    std::weak_ptr<vmx::AudioDevice> m_pAudioDevice;
    std::map<std::string, std::shared_ptr<FTXUIAudioSessionObserver>> m_audioSessionObservers;
    std::string m_deviceId = "";
    std::string m_name = "";
    std::string m_iconPath = "";
    vmx::AudioDevice::State m_state = vmx::AudioDevice::State::Unknown;
    bool m_bIsDefaultDevice = false;
    float m_volume = 0.f;
    float m_volumeControl = 0.f;
    bool m_bMuted = false;
    float m_peak = 0.f;
};
