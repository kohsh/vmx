#pragma once

/* ==== VMX Includes ======================================================= */
#include <vmx/AudioSession.h>

/* ==== Standard Library Includes ========================================== */
#include <functional>
#include <memory>
#include <mutex>
#include <string>

/* ==== Open Source Includes =============================================== */
#include <ftxui/component/screen_interactive.hpp>

/* ==== Classes ============================================================ */
class FTXUIAudioSessionObserver : public vmx::AudioSession::Observer,
                                  public std::enable_shared_from_this<FTXUIAudioSessionObserver>
{
public: /* Methods */
    FTXUIAudioSessionObserver(
        const std::string &sessionId,
        std::weak_ptr<vmx::AudioSession> pAudioSession,
        std::function<void(void)> updateScreenFunc,
        std::function<void(std::function<void(void)>)> runOnUiThreadFunc
    );
    ftxui::Component getRenderer() { return m_renderer; }
    /** @brief Shows @p peak, the session's latest level from the mixer (UI thread). */
    void showPeak(float peak);

public: /* Virtual Methods */
    virtual ~FTXUIAudioSessionObserver();
    virtual void onNameChange(std::string name) override;
    virtual void onIconPathChange(std::string iconPath) override;
    virtual void onStateChange(vmx::AudioSession::State state) override;
    virtual void onVolumeChange(float volume) override;
    virtual void onMuteChange(bool bMuted) override;

    virtual void onControlCapabilityChange(vmx::AudioSession::ControlCapability capability) override;

private:
    std::recursive_mutex m_mutex;
    std::function<void(void)> m_updateScreenFunc;
    std::function<void(std::function<void(void)>)> m_runOnUiThreadFunc;
    ftxui::Component m_component;
    ftxui::Component m_renderer;
    ftxui::Component m_volumeSlider;
    ftxui::Component m_mutedCheckbox;
    std::weak_ptr<vmx::AudioSession> m_pAudioSession;
    std::string m_sessionId = "";
    std::string m_name = "";
    std::string m_iconPath = "";
    vmx::AudioSession::State m_state = vmx::AudioSession::State::Unknown;
    vmx::AudioSession::ControlCapability m_controlCapability = vmx::AudioSession::ControlCapability::Full;
    float m_volume = 0.0f;
    float m_volumeControl = 0.0f;
    bool m_bMuted = false;
    float m_peak = 0.0f;
};
