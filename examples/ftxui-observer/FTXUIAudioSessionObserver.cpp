/* ==== Application Includes =============================================== */
#include "FTXUIAudioSessionObserver.h"
#include "FTXUIHelpers.h"

/* ==== Open Source Includes =============================================== */
#include <ftxui/component/component.hpp>

/* ==== FTXUIAudioSessionObserver Methods ================================== */
FTXUIAudioSessionObserver::FTXUIAudioSessionObserver
(
    const std::string &sessionId,
    std::weak_ptr<vmx::AudioSession> pAudioSession,
    std::function<void(void)> updateScreenFunc,
    std::function<void(std::function<void(void)>)> runOnUiThreadFunc
)
  : m_updateScreenFunc(std::move(updateScreenFunc)),
    m_runOnUiThreadFunc(std::move(runOnUiThreadFunc)),
    m_pAudioSession(std::move(pAudioSession)),
    m_sessionId(sessionId)
{
    auto cOption = ftxui::CheckboxOption::Simple();
    cOption.on_change = [this]()
    {
        if (auto ptr = m_pAudioSession.lock())
        {
            ptr->changeMute(m_bMuted);
        }
    };

    m_mutedCheckbox = ftxui::Checkbox("", &m_bMuted, cOption);
    m_volumeControl = 0;
    m_volumeSlider = ftxui::Make<OnChangeSlider>(&m_volumeControl, [this](float newVolume)
    {
        if (auto ptr = m_pAudioSession.lock())
        {
            ptr->changeVolume(newVolume);
        }
    });
    m_component = ftxui::Container::Vertical({m_volumeSlider, m_mutedCheckbox});

    m_renderer = ftxui::Renderer(m_component, [this]
    {
        LOCK_GUARD(m_mutex);

        std::string title = m_name;
        if (m_controlCapability == vmx::AudioSession::ControlCapability::PendingAuthorization)
        {
            title += " [awaiting audio permission]";
        }
        else if (m_controlCapability == vmx::AudioSession::ControlCapability::Unsupported)
        {
            title += " [read-only]";
        }

        return ftxui::window(ftxui::text(title) | ftxui::bold | ftxui::color(ftxui::Color::Green),
            ftxui::vbox(
            {
                ftxui::hbox({ftxui::text("Peak:   ["), ftxui::gauge(m_peak), ftxui::text("] " + ftxuiPercentStr(m_peak))}),
                ftxui::hbox({ftxui::text("Volume: "), m_volumeSlider->Render(), ftxui::text(" " + ftxuiPercentStr(m_volumeControl))}),
                ftxui::hbox({ftxui::text("Mute:   "), m_mutedCheckbox->Render()}),
            }) | ftxui::xflex);
    });
}

FTXUIAudioSessionObserver::~FTXUIAudioSessionObserver()
{
    m_renderer->Detach();
    m_renderer->DetachAllChildren();
    m_component->Detach();
    m_component->DetachAllChildren();
    m_updateScreenFunc();
}

void
FTXUIAudioSessionObserver::onNameChange
(
    std::string name
)
{
    {
        LOCK_GUARD(m_mutex);
        m_name = std::move(name);
    }
    m_updateScreenFunc();
}

void
FTXUIAudioSessionObserver::onIconPathChange
(
    std::string iconPath
)
{
    {
        LOCK_GUARD(m_mutex);
        m_iconPath = std::move(iconPath);
    }
    m_updateScreenFunc();
}

void
FTXUIAudioSessionObserver::onStateChange
(
    vmx::AudioSession::State state
)
{
    {
        LOCK_GUARD(m_mutex);
        m_state = state;
    }
    m_updateScreenFunc();
}

void
FTXUIAudioSessionObserver::onVolumeChange
(
    float volume
)
{
    auto weakSelf = weak_from_this();
    m_runOnUiThreadFunc([weakSelf, volume]()
    {
        auto self = weakSelf.lock();
        if (!self)
        {
            return;
        }
        self->m_volume = volume;
        if (ftxuiPercent(self->m_volumeControl) != ftxuiPercent(self->m_volume))
        {
            // Indicates that volume change did not come from TUI so we must update it
            self->m_volumeControl = self->m_volume;
        }
    });
}

void
FTXUIAudioSessionObserver::onMuteChange
(
    bool bMuted
)
{
    auto weakSelf = weak_from_this();
    m_runOnUiThreadFunc([weakSelf, bMuted]()
    {
        auto self = weakSelf.lock();
        if (!self)
        {
            return;
        }
        self->m_bMuted = bMuted;
    });
}

void
FTXUIAudioSessionObserver::onPeakSample
(
    float peak
)
{
    {
        LOCK_GUARD(m_mutex);
        m_peak = peak;
    }
    m_updateScreenFunc();
}

void
FTXUIAudioSessionObserver::onControlCapabilityChange
(
    vmx::AudioSession::ControlCapability capability
)
{
    {
        LOCK_GUARD(m_mutex);
        m_controlCapability = capability;
    }
    m_updateScreenFunc();
}
