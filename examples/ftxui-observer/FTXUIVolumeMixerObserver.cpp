/* ==== Application Includes =============================================== */
#include "FTXUIVolumeMixerObserver.h"

/* ==== Standard Library Includes ========================================== */
#include <chrono>
using namespace std::chrono_literals;

/* ==== Open Source Includes =============================================== */
#include <fmt/core.h>
#include <ftxui/component/component.hpp>

/* ==== Macros ============================================================= */
#define LOCK_GUARD(mutex_var) const std::lock_guard<decltype(mutex_var)> lock(mutex_var)

/* ==== Helper Functions =================================================== */
static unsigned int percent(float value)
{
    return std::max(0U, std::min(100U, (unsigned int)((value + 0.005f) * 100)));
}

static std::string percentStr(float value)
{
    return fmt::format("{:3}%", percent(value));
}

class OnChangeSlider : public ftxui::ComponentBase
{
public:
    OnChangeSlider(float *value, std::function<void(float)> onChange)
      : m_value(value),
        m_onChange(std::move(onChange)),
        m_slider(ftxui::Slider("", value, 0.0f, 1.0f, 0.01f))
    {
        Add(m_slider);
    }

    bool OnEvent(ftxui::Event event) override
    {
        const unsigned int before = percent(*m_value);
        const bool handled = ftxui::ComponentBase::OnEvent(event);
        if (handled && percent(*m_value) != before && m_onChange)
        {
            m_onChange(*m_value);
        }
        return handled;
    }

private:
    float *m_value;
    std::function<void(float)> m_onChange;
    ftxui::Component m_slider;
};

/* ==== FTXUIAudioSessionObserver Methods ================================== */
FTXUIAudioSessionObserver::FTXUIAudioSessionObserver
(
    const std::string &sessionId,
    std::weak_ptr<vmx::AudioSession> pAudioSession,
    std::function<void(void)> updateScreenFunc
)
  : m_sessionId(sessionId),
    m_pAudioSession(pAudioSession),
    m_updateScreenFunc(updateScreenFunc)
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
                ftxui::hbox({ftxui::text("Peak:   ["), ftxui::gauge(m_peak), ftxui::text("] " + percentStr(m_peak))}),
                ftxui::hbox({ftxui::text("Volume: "), m_volumeSlider->Render(), ftxui::text(" " + percentStr(m_volumeControl))}),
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
        m_name = name;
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
        m_iconPath = iconPath;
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
    bool bUpdateScreen;

    {
        LOCK_GUARD(m_mutex);
        m_volume = volume;
        if (percent(m_volumeControl) != percent(m_volume))
        {
            // Indicates that volume change did not come from TUI so we must update it
            m_volumeControl = m_volume;
            bUpdateScreen = true;
        }
        else
        {
            // TUI state already reflects updated volume, no need to update
            bUpdateScreen = false;
        }
    }
    if (bUpdateScreen)
    {
        m_updateScreenFunc();
    }
}

void
FTXUIAudioSessionObserver::onMuteChange
(
    bool bMuted
)
{
    {
        LOCK_GUARD(m_mutex);
        m_bMuted = bMuted;
    }
    m_updateScreenFunc();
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
    m_pAudioDevice(pAudioDevice),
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
                ftxui::hbox({ftxui::text("Peak:   ["), ftxui::gauge(m_peak), ftxui::text("]  " + percentStr(m_peak))}),
                ftxui::hbox({ftxui::text("Volume: "), m_volumeSlider->Render(), ftxui::text("  " + percentStr(m_volumeControl))}),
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
        m_name = name;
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
        m_iconPath = iconPath;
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
    bool bUpdateScreen;
    {
        LOCK_GUARD(m_mutex);
        m_volume = volume;
        if (percent(m_volumeControl) != percent(m_volume))
        {
            // Indicates that volume change did not come from TUI so we must update it
            m_volumeControl = m_volume;
            bUpdateScreen = true;
        }
        else
        {
            // TUI state already reflects updated volume, no need to update
            bUpdateScreen = false;
        }
    }
    if (bUpdateScreen)
    {
        m_updateScreenFunc();
    }
}

void FTXUIAudioDeviceObserver::onMuteChange
(
    bool bMuted
)
{
    {
        LOCK_GUARD(m_mutex);
        m_bMuted = bMuted;
    }
    m_updateScreenFunc();
}

void FTXUIAudioDeviceObserver::onPeakSample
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

void FTXUIAudioDeviceObserver::onAudioSessionAdded
(
    const std::string &audioSessionId, std::weak_ptr<vmx::AudioSession> pAudioSession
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
            auto pObserver = std::make_shared<FTXUIAudioSessionObserver>(audioSessionId, pAudioSession, self->m_updateScreenFunc);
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

/* ==== FTXUIVolumeMixerObserver Methods =================================== */
FTXUIVolumeMixerObserver::FTXUIVolumeMixerObserver(ftxui::ScreenInteractive &screen)
  : m_uiThreadId(std::this_thread::get_id()),
    m_bCanUpdateScreen(false),
    m_screen(screen)
{
    std::vector<std::string> items = {};
    // m_menu = ftxui::Menu(&items, &m_menuSelection, ftxui::MenuOption::HorizontalAnimated());
    m_menu = ftxui::Container::Horizontal({}, &m_menuSelection);
    m_tabs = ftxui::Container::Tab({}, &m_menuSelection);
    m_component = ftxui::Container::Vertical({m_menu, m_tabs});
    m_renderer = ftxui::Renderer(m_component, [this]
    {
        std::queue<std::function<void(void)>> pending;
        {
            LOCK_GUARD(m_pendingTasksMutex);
            m_bCanUpdateScreen = true;
            std::swap(pending, m_pendingTasks);
        }
        while (!pending.empty())
        {
            pending.front()();
            pending.pop();
        }

        return ftxui::yframe(ftxui::vbox(
            {
                ftxui::text("VolumeMixer") | ftxui::hcenter | ftxui::bold | ftxui::color(ftxui::Color::Blue),
                ftxui::separatorHeavy(),
                m_component->Render()
            }));
    });
}

FTXUIVolumeMixerObserver::~FTXUIVolumeMixerObserver()
{
    // TODO: Check if these are really needed...
    m_renderer->Detach();
    m_renderer->DetachAllChildren();
    m_component->Detach();
    m_component->DetachAllChildren();
    m_tabs->Detach();
    m_tabs->DetachAllChildren();
    m_menu->Detach();
    m_menu->DetachAllChildren();
}

void
FTXUIVolumeMixerObserver::runOnUiThread
(
    std::function<void(void)> task
)
{
    if (std::this_thread::get_id() == m_uiThreadId)
    {
        task();
        updateScreen();
        return;
    }

    bool bCanPost = false;
    {
        LOCK_GUARD(m_pendingTasksMutex);
        if (m_bCanUpdateScreen)
        {
            bCanPost = true;
        }
        else
        {
            m_pendingTasks.push(std::move(task));
        }
    }

    if (bCanPost)
    {
        m_screen.Post(std::move(task));
        m_screen.PostEvent(ftxui::Event::Custom);
    }
}

void
FTXUIVolumeMixerObserver::onAudioDeviceAdded
(
    const std::string &audioDeviceId,
    std::weak_ptr<vmx::AudioDevice> pAudioDevice
)
{
    auto weakSelf = weak_from_this();
    runOnUiThread([weakSelf, audioDeviceId, pAudioDevice]()
    {
        auto self = weakSelf.lock();
        if (!self)
        {
            return;
        }

        if (auto ptr = pAudioDevice.lock())
        {
            auto updateFn = [weakSelf]()
            {
                if (auto s = weakSelf.lock())
                {
                    s->updateScreen();
                }
            };
            auto postFn = [weakSelf](std::function<void(void)> task)
            {
                if (auto s = weakSelf.lock())
                {
                    s->runOnUiThread(std::move(task));
                }
            };

            auto onDefaultFn = [weakSelf, audioDeviceId]()
            {
                if (auto s = weakSelf.lock())
                {
                    s->runOnUiThread([weakSelf, audioDeviceId]()
                    {
                        auto self2 = weakSelf.lock();
                        if (!self2 || self2->m_bSelectedInitialDefault)
                        {
                            return;
                        }
                        auto it = self2->m_audioDeviceObservers.find(audioDeviceId);
                        if (it == self2->m_audioDeviceObservers.end())
                        {
                            return;
                        }
                        auto targetEntry = it->second->getMenuEntry();
                        for (size_t i = 0; i < self2->m_menu->ChildCount(); ++i)
                        {
                            if (self2->m_menu->ChildAt(i) == targetEntry)
                            {
                                self2->m_menuSelection = static_cast<int>(i);
                                self2->m_bSelectedInitialDefault = true;
                                break;
                            }
                        }
                    });
                }
            };

            auto pObserver = std::make_shared<FTXUIAudioDeviceObserver>(
                audioDeviceId,
                pAudioDevice,
                std::move(updateFn),
                std::move(postFn),
                std::move(onDefaultFn)
            );
            self->m_audioDeviceObservers[audioDeviceId] = pObserver;
            self->m_tabs->Add(pObserver->getRenderer());
            self->m_menu->Add(pObserver->getMenuEntry());
            ptr->addObserver(pObserver, true);
        }
    });
}

void
FTXUIVolumeMixerObserver::onAudioDeviceRemoved
(
    const std::string &audioDeviceId
)
{
    auto weakSelf = weak_from_this();
    runOnUiThread([weakSelf, audioDeviceId]()
    {
        auto self = weakSelf.lock();
        if (!self)
        {
            return;
        }

        self->m_audioDeviceObservers.erase(audioDeviceId);
        int count = (int)self->m_menu->ChildCount();
        if (count <= 0)
        {
            self->m_menuSelection = 0;
        }
        else if (self->m_menuSelection >= count)
        {
            self->m_menuSelection = count - 1;
        }
    });
}
