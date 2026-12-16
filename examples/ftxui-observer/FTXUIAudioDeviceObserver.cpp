/* ==== Application Includes =============================================== */
#include "FTXUIAudioDeviceObserver.h"
#include "FTXUIHelpers.h"

/* ==== Open Source Includes =============================================== */
#include <ftxui/component/component.hpp>

/* ==== FTXUIAudioDeviceObserver Methods =================================== */
FTXUIAudioDeviceObserver::FTXUIAudioDeviceObserver
(
    const std::string &deviceId,
    std::weak_ptr<vmx::AudioDevice> pAudioDevice,
    std::function<void(void)> updateScreenFunc,
    std::function<void(std::function<void(void)>)> runOnUiThreadFunc,
    std::function<void(void)> onBecameDefaultFunc
)
  : m_updateScreenFunc(std::move(updateScreenFunc)),
    m_runOnUiThreadFunc(std::move(runOnUiThreadFunc)),
    m_onBecameDefaultFunc(std::move(onBecameDefaultFunc)),
    m_pAudioDevice(std::move(pAudioDevice)),
    m_deviceId(deviceId)
{
    auto cOption = ftxui::CheckboxOption::Simple();
    cOption.on_change = [this]()
    {
        if (auto ptr = m_pAudioDevice.lock())
        {
            ptr->changeMute(m_bMuted);
        }
    };

    m_mutedCheckbox = ftxui::Checkbox("", &m_bMuted, cOption);
    m_volumeControl = 0;
    m_volumeSlider = ftxui::Make<OnChangeSlider>(&m_volumeControl, [this](float newVolume)
    {
        if (auto ptr = m_pAudioDevice.lock())
        {
            ptr->changeVolume(newVolume);
        }
    });
    auto deviceComponents = ftxui::Container::Vertical({m_volumeSlider, m_mutedCheckbox});

    auto deviceRender = ftxui::Renderer(deviceComponents, [this]()
    {
        LOCK_GUARD(m_mutex);
        return ftxui::vbox(
            {
                ftxui::hbox({ftxui::text("Peak:   ["), ftxui::gauge(m_peak), ftxui::text("]  " + ftxuiPercentStr(m_peak))}),
                ftxui::hbox({ftxui::text("Volume: "), m_volumeSlider->Render(), ftxui::text("  " + ftxuiPercentStr(m_volumeControl))}),
                ftxui::hbox({ftxui::text("Mute:   "), m_mutedCheckbox->Render()}),
            });
    });

    m_allComponents = ftxui::Container::Vertical({deviceRender});

    m_renderer = ftxui::Renderer(m_allComponents, [this]
    {
        LOCK_GUARD(m_mutex);
        return ftxui::vbox(
            {
                ftxui::separatorDouble(),
                m_allComponents->Render()
            }) | ftxui::xflex;
    });

    ftxui::MenuEntryOption op = {};

    op.transform = [this](const ftxui::EntryState& state)
    {
        LOCK_GUARD(m_mutex);
        bool highlight = state.active || state.state || state.focused;
        std::string defaultStr = m_bIsDefaultDevice ? " (default)" : "";
        std::string label = (highlight ? " [" : "  ") + m_name + defaultStr + (highlight ? "] " : "  ");
        ftxui::Element e = ftxui::text(label);
        if (state.focused)
        {
            e = e | ftxui::inverted;
        }
        if (state.active)
        {
            e = e | ftxui::bold;
        }
        return e;
    };

    m_menuEntry = ftxui::MenuEntry("", op);
}

FTXUIAudioDeviceObserver::~FTXUIAudioDeviceObserver()
{
    m_renderer->Detach();
    m_renderer->DetachAllChildren();
    m_allComponents->Detach();
    m_allComponents->DetachAllChildren();
    m_menuEntry->Detach();
    m_menuEntry->DetachAllChildren();
    m_updateScreenFunc();
}

void FTXUIAudioDeviceObserver::onNameChange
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

void FTXUIAudioDeviceObserver::onIconPathChange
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

void FTXUIAudioDeviceObserver::onStateChange
(
    vmx::AudioDevice::State state
)
{
    {
        LOCK_GUARD(m_mutex);
        m_state = state;
    }
    m_updateScreenFunc();
}

void FTXUIAudioDeviceObserver::onDefaultChange
(
    bool bIsDefaultDevice
)
{
    {
        LOCK_GUARD(m_mutex);
        m_bIsDefaultDevice = bIsDefaultDevice;
    }
    if (bIsDefaultDevice && m_onBecameDefaultFunc)
    {
        m_onBecameDefaultFunc();
    }
    m_updateScreenFunc();
}

void FTXUIAudioDeviceObserver::onVolumeChange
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

void FTXUIAudioDeviceObserver::onMuteChange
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

void FTXUIAudioDeviceObserver::showPeak
(
    const std::string &audioSessionId,
    float peak
)
{
    if (!audioSessionId.empty())
    {
        auto it = m_audioSessionObservers.find(audioSessionId);
        if (it != m_audioSessionObservers.end())
        {
            it->second->showPeak(peak);
        }
        return;
    }
    {
        LOCK_GUARD(m_mutex);
        m_peak = peak;
    }
    m_updateScreenFunc();
}

void FTXUIAudioDeviceObserver::onAudioSessionAdded
(
    const std::string &audioSessionId,
    std::weak_ptr<vmx::AudioSession> pAudioSession
)
{
    auto weakSelf = weak_from_this();
    m_runOnUiThreadFunc([weakSelf, audioSessionId, pAudioSession]()
    {
        auto self = weakSelf.lock();
        if (!self)
        {
            return;
        }

        if (auto ptr = pAudioSession.lock())
        {
            auto pObserver = std::make_shared<FTXUIAudioSessionObserver>(
                audioSessionId,
                pAudioSession,
                self->m_updateScreenFunc,
                self->m_runOnUiThreadFunc
            );
            ptr->addObserver(pObserver, true);
            self->m_audioSessionObservers[audioSessionId] = pObserver;
            self->m_allComponents->Add(pObserver->getRenderer());
        }
    });
}

void FTXUIAudioDeviceObserver::onAudioSessionRemoved
(
    const std::string &audioSessionId
)
{
    auto weakSelf = weak_from_this();
    m_runOnUiThreadFunc([weakSelf, audioSessionId]()
    {
        auto self = weakSelf.lock();
        if (!self)
        {
            return;
        }

        self->m_audioSessionObservers.erase(audioSessionId);
    });
}
