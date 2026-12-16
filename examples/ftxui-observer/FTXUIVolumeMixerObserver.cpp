/* ==== Application Includes =============================================== */
#include "FTXUIVolumeMixerObserver.h"
#include "FTXUIHelpers.h"

/* ==== Standard Library Includes ========================================== */
#include <utility>

/* ==== Open Source Includes =============================================== */
#include <ftxui/component/component.hpp>

/* ==== FTXUIVolumeMixerObserver Methods =================================== */
FTXUIVolumeMixerObserver::FTXUIVolumeMixerObserver(ftxui::ScreenInteractive &screen)
  : m_uiThreadId(std::this_thread::get_id()),
    m_bCanUpdateScreen(false),
    m_screen(screen),
    m_logPanel([this]() { updateScreen(); })
{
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

        return ftxui::vbox(
            {
                ftxui::text("VolumeMixer") | ftxui::hcenter | ftxui::bold | ftxui::color(ftxui::Color::Blue),
                ftxui::separatorHeavy(),
                m_component->Render() | ftxui::yframe | ftxui::flex,
                m_logPanel.render()
            });
    });
}

void
FTXUIVolumeMixerObserver::appendLog(
    vmx::LogLevel level,
    const std::string &component,
    const std::string &message
)
{
    m_logPanel.append(level, component, message);
}

FTXUIVolumeMixerObserver::~FTXUIVolumeMixerObserver()
{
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
        int count = static_cast<int>(self->m_menu->ChildCount());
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

void
FTXUIVolumeMixerObserver::onPeakSample
(
    const std::string &audioDeviceId,
    const std::string &audioSessionId,
    float peak
)
{
    auto weakSelf = weak_from_this();
    runOnUiThread([weakSelf, audioDeviceId, audioSessionId, peak]()
    {
        auto self = weakSelf.lock();
        if (!self)
        {
            return;
        }
        auto it = self->m_audioDeviceObservers.find(audioDeviceId);
        if (it != self->m_audioDeviceObservers.end())
        {
            it->second->showPeak(audioSessionId, peak);
        }
    });
}
