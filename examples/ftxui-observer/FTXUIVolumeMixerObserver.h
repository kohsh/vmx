#pragma once

/* ==== Application Includes =============================================== */
#include "FTXUIAudioDeviceObserver.h"
#include "FTXUILogPanel.h"

/* ==== VMX Includes ======================================================= */
#include <vmx/VolumeMixer.h>

/* ==== Standard Library Includes ========================================== */
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <thread>

/* ==== Open Source Includes =============================================== */
#include <ftxui/component/screen_interactive.hpp>

/* ==== Classes ============================================================ */
class FTXUIVolumeMixerObserver : public vmx::VolumeMixer::Observer,
                                 public std::enable_shared_from_this<FTXUIVolumeMixerObserver>
{
public: /* Methods */
    FTXUIVolumeMixerObserver(ftxui::ScreenInteractive &screen);
    ftxui::Component getRenderer() { return m_renderer; }
    void appendLog(vmx::LogLevel level, const std::string &component, const std::string &message);

public: /* Virtual Methods */
    virtual ~FTXUIVolumeMixerObserver();
    virtual void onAudioDeviceAdded(const std::string &audioDeviceId, std::weak_ptr<vmx::AudioDevice> pAudioDevice) override;
    virtual void onAudioDeviceRemoved(const std::string &audioDeviceId) override;
    virtual void onPeakSample(const std::string &audioDeviceId, const std::string &audioSessionId, float peak) override;

private: /* Methods */
    void updateScreen() { if (m_bCanUpdateScreen) { m_screen.PostEvent(ftxui::Event::Custom); } }
    void runOnUiThread(std::function<void(void)> task);

private:
    std::thread::id m_uiThreadId;
    std::mutex m_pendingTasksMutex;
    std::queue<std::function<void(void)>> m_pendingTasks;
    std::atomic<bool> m_bCanUpdateScreen = false;
    ftxui::ScreenInteractive &m_screen;
    int m_menuSelection = 0;
    bool m_bSelectedInitialDefault = false;
    ftxui::Component m_menu;
    ftxui::Component m_component;
    ftxui::Component m_tabs;
    ftxui::Component m_renderer;
    FTXUILogPanel m_logPanel;
    std::map<std::string, std::shared_ptr<FTXUIAudioDeviceObserver>> m_audioDeviceObservers;
};
